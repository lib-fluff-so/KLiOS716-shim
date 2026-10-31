/*
 * pan_desc - dump the exact Valhall (v9) descriptors used by the Panfrost/JM
 * driver for a single-render-target, no-depth, RGBA8 3D draw.
 *
 * The point is to stop hand-guessing bit layouts: this tool calls Mesa's own
 * packers (pan_pack, pan_pack_blend, pan_dithered_format_from_pipe_format) with
 * PAN_ARCH=9 and prints the resulting words, ready to be pasted into the shim's
 * job descriptors.
 *
 * Build: tools/build-pan_desc.sh
 */
#define PAN_ARCH 9

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "genxml/gen_macros.h"

#include "panfrost/lib/pan_blend.h"
#include "panfrost/lib/pan_format.h"

#include "util/format/u_format.h"

static void
dump_words(const char *label, const uint32_t *w, unsigned n)
{
   printf("%-28s", label);
   for (unsigned i = 0; i < n; i++)
      printf(" 0x%08x", w[i]);
   printf("\n");
}

static void
dump_blend(const char *label, const struct mali_blend_packed *p)
{
   dump_words(label, p->opaque, 4);
}

/* What panfrost_emit_blend() produces for a single RGBA8 RT with fixed-function
 * "replace" (blend disabled) blending, as a real GL draw would. */
static void
emit_blend_rgba8(struct mali_blend_packed *packed, uint32_t equation,
                 bool opaque)
{
   enum pipe_format format = PIPE_FORMAT_R8G8B8A8_UNORM;

   pan_pack(packed, BLEND, cfg) {
      cfg.srgb = util_format_is_srgb(format);
      cfg.load_destination = false;
      cfg.round_to_fb_precision = true;
      cfg.alpha_to_one = false;

      /* Word 1: Blend Equation (filled in below, as the driver does) */
      STATIC_ASSERT(pan_size(BLEND_EQUATION) == 4);
   }

   packed->opaque[1] = equation;

   struct mali_internal_blend_packed *internal =
      (struct mali_internal_blend_packed *)&packed->opaque[2];

   pan_pack(internal, INTERNAL_BLEND, cfg) {
      cfg.mode = opaque ? MALI_BLEND_MODE_OPAQUE : MALI_BLEND_MODE_FIXED_FUNCTION;
      cfg.fixed_function.num_comps = 4;
      cfg.fixed_function.conversion.memory_format =
         GENX(pan_dithered_format_from_pipe_format)(format, false);
      cfg.fixed_function.rt = 0;
   }
}

/* Shader program descriptor: what pan_cmdstream's prepare_shader() packs for a
 * v9 VS/FS. */
static void
dump_shader_program(const char *label, bool vs, uint32_t preload_hi,
                    uint64_t binary)
{
   struct mali_shader_program_packed p;
   memset(&p, 0, sizeof(p));

   pan_pack(&p, SHADER_PROGRAM, cfg) {
      cfg.stage = vs ? MALI_SHADER_STAGE_VERTEX : MALI_SHADER_STAGE_FRAGMENT;
      if (vs)
         cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
      else
         cfg.fragment_coverage_bitmask_type = MALI_COVERAGE_BITMASK_TYPE_GL;
      cfg.register_allocation = MALI_SHADER_REGISTER_ALLOCATION_32_PER_THREAD;
      cfg.binary = binary;
      cfg.preload.r48_r63 = preload_hi;
      cfg.flush_to_zero_mode = MALI_FLUSH_TO_ZERO_MODE_PRESERVE_SUBNORMALS;
   }

   dump_words(label, p.opaque, pan_size(SHADER_PROGRAM) / 4);
}

/* The DRAW half of a MALLOC_VERTEX_JOB / TILER_JOB. */
static void
dump_draw(void)
{
   struct mali_draw_packed d;
   memset(&d, 0, sizeof(d));

   pan_pack(&d, DRAW, cfg) {
      cfg.flags_0.allow_forward_pixel_to_kill = true;
      cfg.flags_0.allow_forward_pixel_to_be_killed = true;
      cfg.flags_0.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;
      cfg.flags_0.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;
      cfg.flags_0.overdraw_alpha0 = true;
      cfg.flags_0.overdraw_alpha1 = true;
      cfg.flags_0.aligned_line_ends = true;
      cfg.flags_0.occlusion_query = MALI_OCCLUSION_MODE_DISABLED;
      cfg.flags_0.front_face_ccw = false;
      cfg.flags_0.cull_front_face = false;
      cfg.flags_0.cull_back_face = false;
      cfg.flags_0.multisample_enable = false;
      cfg.flags_0.shader_modifies_coverage = false;

      cfg.flags_1.sample_mask = 0xffff;
      cfg.flags_1.render_target_mask = 1;

      cfg.vertex_array.packet = true;
      cfg.minimum_z = 0.0f;
      cfg.maximum_z = 1.0f;
      cfg.blend_count = 1;
      cfg.blend = 0x00400000ull; /* address >> 4, placeholder */

      cfg.shader.attribute_offset = 0;
      cfg.shader.fau_count = 0;
      cfg.shader.resources = 0;
      cfg.shader.shader = 0x00400800ull;
      cfg.shader.thread_storage = 0;
      cfg.shader.fau = 0;
   }

   dump_words("DRAW", d.opaque, pan_size(DRAW) / 4);
}

/* Tiler heap and tiler context: what jm_emit_tiler_desc() packs for v9. */
static void
dump_tiler(void)
{
   struct mali_tiler_heap_packed h;
   memset(&h, 0, sizeof(h));

   pan_pack(&h, TILER_HEAP, cfg) {
      cfg.size = 0x02000000;              /* 32 MiB, logical bytes */
      cfg.base = 0x0000000040400000ull;
      cfg.bottom = 0x0000000040400000ull;
      cfg.top = 0x0000000042400000ull;
   }
   dump_words("TILER_HEAP 32MiB@0x40400000", (const uint32_t *)&h,
              pan_size(TILER_HEAP) / 4);

   memset(&h, 0, sizeof(h));
   pan_pack(&h, TILER_HEAP, cfg) {
      cfg.size = 0x00200000;              /* 2 MiB, logical bytes */
      cfg.base = 0x0000000040400000ull;
      cfg.bottom = 0x0000000040400000ull;
      cfg.top = 0x0000000042400000ull;
   }
   dump_words("TILER_HEAP 2MiB@0x40400000", (const uint32_t *)&h,
              pan_size(TILER_HEAP) / 4);

   struct mali_tiler_context_packed t;
   memset(&t, 0, sizeof(t));
   pan_pack(&t, TILER_CONTEXT, cfg) {
      cfg.hierarchy_mask = 0xff;
      cfg.fb_width = 512;
      cfg.fb_height = 512;
      cfg.heap = 0x0000000040000300ull;
   }
   dump_words("TILER_CONTEXT 512x512 hier=ff", (const uint32_t *)&t,
              pan_size(TILER_CONTEXT) / 4);
}

/* A whole IDVS vertex job, as jm_emit_malloc_vertex_job() would build it. */
static void
dump_malloc_vertex_job(void)
{
   struct mali_malloc_vertex_job_packed job;
   memset(&job, 0, sizeof(job));

   pan_section_pack(&job, MALLOC_VERTEX_JOB, HEADER, header) {
      header.type = MALI_JOB_TYPE_MALLOC_VERTEX;
      header.index = 1;
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, PRIMITIVE, cfg) {
      cfg.draw_mode = MALI_DRAW_MODE_TRIANGLES;
      cfg.index_type = MALI_INDEX_TYPE_NONE;
      cfg.index_count = 3;
      cfg.allow_rotating_primitives = true;
      cfg.low_depth_cull = false;
      cfg.high_depth_cull = false;
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, INSTANCE_COUNT, cfg) {
      cfg.count = 1;
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, ALLOCATION, cfg) {
      cfg.vertex_packet_stride = 16;
      cfg.vertex_attribute_stride = 0;
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, TILER, cfg) {
      cfg.address = 0x0000000040000300ull; /* tiler context, placeholder */
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, SCISSOR, cfg) {
      cfg.scissor_minimum_x = 0;
      cfg.scissor_minimum_y = 0;
      cfg.scissor_maximum_x = 512;
      cfg.scissor_maximum_y = 512;
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, PRIMITIVE_SIZE, cfg) {
      cfg.fixed_sized = 0.0f;
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, INDICES, cfg) {
      cfg.address = 0;
   }

   /* The draw section embeds the fragment shader environment and blend. */
   pan_section_pack(&job, MALLOC_VERTEX_JOB, DRAW, cfg) {
      cfg.flags_0.allow_forward_pixel_to_kill = true;
      cfg.flags_0.allow_forward_pixel_to_be_killed = true;
      cfg.flags_0.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;
      cfg.flags_0.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;
      cfg.flags_0.overdraw_alpha0 = true;
      cfg.flags_0.overdraw_alpha1 = true;
      cfg.flags_0.aligned_line_ends = true;
      cfg.flags_0.occlusion_query = MALI_OCCLUSION_MODE_DISABLED;
      cfg.flags_0.multisample_enable = false;
      cfg.flags_1.sample_mask = 0xffff;
      cfg.flags_1.render_target_mask = 1;
      cfg.vertex_array.packet = true;
      cfg.minimum_z = 0.0f;
      cfg.maximum_z = 1.0f;
      cfg.blend_count = 1;
      cfg.blend = 0x0000f000ull;
      cfg.shader.attribute_offset = 0;
      cfg.shader.fau_count = 0;
      cfg.shader.resources = 0;
      cfg.shader.shader = 0x00400500ull;
   }

   pan_section_pack(&job, MALLOC_VERTEX_JOB, POSITION, cfg) {
      cfg.attribute_offset = 0;
      cfg.fau_count = 0;
      cfg.resources = 0;
      cfg.shader = 0x00400400ull;
      cfg.thread_storage = 0;
      cfg.fau = 0;
   }

   /* VARYING is left all-zero: there is no varying shader. */

   const uint32_t *w = (const uint32_t *)&job;
   unsigned n = pan_size(MALLOC_VERTEX_JOB) / 4;
   printf("\nMALLOC_VERTEX_JOB (%u words):\n", n);
   for (unsigned i = 0; i < n; i++) {
      if (i % 8 == 0)
         printf("  /* %3u */", i);
      printf(" 0x%08x", w[i]);
      if (i % 8 == 7)
         printf("\n");
   }
}

/* panfrost_emit_depth_stencil() with the default (depth/stencil disabled) CSO:
 * the descriptor is always emitted and its address always goes into the DCD,
 * even when no depth buffer is bound. */
static void
dump_depth_stencil(void)
{
   struct mali_depth_stencil_packed p;

   memset(&p, 0, sizeof(p));
   pan_pack(&p, DEPTH_STENCIL, cfg) {
      cfg.front_reference_value = 0;
      cfg.back_reference_value = 0;
      cfg.stencil_from_shader = false;
      cfg.depth_bias_enable = false;
      cfg.depth_units = 0.0f;
      cfg.depth_factor = 0.0f;
      cfg.depth_bias_clamp = 0.0f;

      cfg.front_compare_function = MALI_FUNC_ALWAYS;
      cfg.front_stencil_fail = MALI_STENCIL_OP_KEEP;
      cfg.front_depth_fail = MALI_STENCIL_OP_KEEP;
      cfg.front_depth_pass = MALI_STENCIL_OP_KEEP;
      cfg.back_compare_function = MALI_FUNC_ALWAYS;
      cfg.back_stencil_fail = MALI_STENCIL_OP_KEEP;
      cfg.back_depth_fail = MALI_STENCIL_OP_KEEP;
      cfg.back_depth_pass = MALI_STENCIL_OP_KEEP;
      cfg.stencil_test_enable = false;
      cfg.front_write_mask = 0xff;
      cfg.back_write_mask = 0xff;
      cfg.front_value_mask = 0xff;
      cfg.back_value_mask = 0xff;
      cfg.depth_write_enable = false;
      cfg.depth_function = MALI_FUNC_ALWAYS;
   }

   dump_words("DEPTH_STENCIL depth-off", p.opaque, pan_size(DEPTH_STENCIL));
}

int
main(void)
{
   printf("PAN_ARCH=%d  pan_size(BLEND)=%u pan_size(SHADER_PROGRAM)=%u\n\n",
          PAN_ARCH, (unsigned)pan_size(BLEND), (unsigned)pan_size(SHADER_PROGRAM));

   mali_pixel_format conv =
      GENX(pan_dithered_format_from_pipe_format)(PIPE_FORMAT_R8G8B8A8_UNORM, false);
   printf("RGBA8 conversion (memory_format)     = 0x%08x\n", (unsigned)conv);
   printf("RGBA8 conversion dithered            = 0x%08x\n",
          (unsigned)GENX(pan_dithered_format_from_pipe_format)(PIPE_FORMAT_R8G8B8A8_UNORM, true));
   printf("MALI_BLEND_MODE_OPAQUE=%d FIXED_FUNCTION=%d OFF=%d SHADER=%d\n\n",
          MALI_BLEND_MODE_OPAQUE, MALI_BLEND_MODE_FIXED_FUNCTION,
          MALI_BLEND_MODE_OFF, MALI_BLEND_MODE_SHADER);

   struct pan_blend_equation eq = {
      .blend_enable = false,
      .color_mask = 0xf,
   };
   uint32_t equation = pan_pack_blend(eq);
   printf("equation (replace, mask=0xf)         = 0x%08x\n", equation);

   uint32_t equation_zero_mask = pan_pack_blend((struct pan_blend_equation){
      .blend_enable = false, .color_mask = 0x0 });
   printf("equation (replace, mask=0x0)         = 0x%08x\n\n", equation_zero_mask);

   struct mali_blend_packed p;

   memset(&p, 0, sizeof(p));
   emit_blend_rgba8(&p, equation, false);
   dump_blend("BLEND ff replace rt0 rgba8", &p);

   memset(&p, 0, sizeof(p));
   emit_blend_rgba8(&p, equation, true);
   dump_blend("BLEND opaque rt0 rgba8", &p);

   memset(&p, 0, sizeof(p));
   pan_pack(&p, BLEND, cfg) {
      cfg.enable = false;
      cfg.internal.mode = MALI_BLEND_MODE_OFF;
   }
   dump_blend("BLEND disabled (mode=OFF)", &p);

   /* Blend constant packing helper, for completeness. */
   printf("\nblend_constant(1.0) rgba8          = 0x%04x\n",
          pan_pack_blend_constant(PIPE_FORMAT_R8G8B8A8_UNORM, 1.0f));

   printf("\n");
   dump_shader_program("SHADER_PROGRAM vs (preload 0x1800)",
                       true, 0x1800, 0x00400400ull);
   dump_shader_program("SHADER_PROGRAM fs (preload 0x3000)",
                       false, 0x3000, 0x00400500ull);

   dump_draw();
   dump_tiler();
   dump_malloc_vertex_job();
   dump_depth_stencil();

   return 0;
}
