/*
 * pan_shad.c - host tool: compile minimal Valhall (v9) VS/FS shaders using
 * Mesa's panfrost compiler, and dump the binary plus pan_shader_info.
 *
 * The shaders are built directly as NIR (no GLSL/SPIR-V front-end) so the
 * lowerings stay under our control while bringing up a Mali-G57.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/compiler/bifrost/bifrost_compile.h"

#define ARCH 9

/* From libpanfrost_valhall_disasm. */
void disassemble_valhall(FILE *fp, const void *code, size_t size, bool verbose);

static unsigned
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* ------------------------------------------------------------------ */
/* Shader construction                                                 */
/* ------------------------------------------------------------------ */

/* Triangle in normalised device coordinates. The VS derives the vertex
 * position from the hardware raw vertex ID, so no attributes are needed. */
static nir_shader *
build_vs(void)
{
   const nir_shader_compiler_options *opts =
      pan_get_nir_shader_compiler_options(ARCH, MESA_SHADER_VERTEX, false);
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, opts,
                                                  "vs_triangle");
   nir_shader *s = b.shader;

   nir_variable *pos = nir_variable_create(s, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;

   nir_def *vid = nir_load_raw_vertex_id(&b);

   nir_def *is1 = nir_ieq_imm(&b, vid, 1);
   nir_def *is2 = nir_ieq_imm(&b, vid, 2);

   nir_def *x = nir_bcsel(&b, is2,
                          nir_imm_float(&b, 0.0f),
                          nir_bcsel(&b, is1,
                                    nir_imm_float(&b, 0.75f),
                                    nir_imm_float(&b, -0.75f)));
   nir_def *y = nir_bcsel(&b, is2,
                          nir_imm_float(&b, 0.75f),
                          nir_imm_float(&b, -0.75f));

   nir_def *p = nir_vec4(&b, x, y, nir_imm_float(&b, 0.0f),
                         nir_imm_float(&b, 1.0f));

   nir_store_var(&b, pos, p, 0xf);

   return s;
}

/* Fragment shader: constant colour to render target 0. */
static nir_shader *
build_fs_colour(const char *name, float r, float g, float bl)
{
   const nir_shader_compiler_options *opts =
      pan_get_nir_shader_compiler_options(ARCH, MESA_SHADER_FRAGMENT, false);
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, opts,
                                                  "%s", name);
   nir_shader *s = b.shader;

   nir_variable *out = nir_variable_create(s, nir_var_shader_out,
                                           glsl_vec4_type(), "frag_color");
   out->data.location = FRAG_RESULT_DATA0;

   nir_def *color = nir_imm_vec4(&b, r, g, bl, 1.0f);
   nir_store_var(&b, out, color, 0xf);

   return s;
}

static nir_shader *
build_fs(void)
{
   return build_fs_colour("fs_const", 1.0f, 0.30f, 0.10f);
}

/* C1: a colour nothing else in the kernel writes, so reading a pixel back
 * names the fragment shader that produced it (ARGB32 0xff0000ff). */
static nir_shader *
build_fs_blue(void)
{
   return build_fs_colour("fs_blue", 0.0f, 0.0f, 1.0f);
}

/* C1: the same raw-vertex-id triangle trick as build_vs(), moved so that it
 * covers a *different* part of the panel.  With the panel viewport that is
 * baked into these shaders (scale 540,-1218, offset 540,1218, i.e. a
 * 1080x2436 framebuffer) the three vertices land on window coordinates
 * (col,row) (0,2314) (270,2314) (135,1949), so the pixel pattern the kernel
 * probes -- nothing at row 1000/1900, blue at row 2300 col 60 -- is a
 * statement about which vertex shader ran. */
static nir_shader *
build_vs_off(void)
{
   const nir_shader_compiler_options *opts =
      pan_get_nir_shader_compiler_options(ARCH, MESA_SHADER_VERTEX, false);
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, opts,
                                                  "vs_off");
   nir_shader *s = b.shader;

   nir_variable *pos = nir_variable_create(s, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;

   nir_def *vid = nir_load_raw_vertex_id(&b);

   nir_def *is1 = nir_ieq_imm(&b, vid, 1);
   nir_def *is2 = nir_ieq_imm(&b, vid, 2);

   nir_def *x = nir_bcsel(&b, is2,
                          nir_imm_float(&b, -0.75f),
                          nir_bcsel(&b, is1,
                                    nir_imm_float(&b, -0.5f),
                                    nir_imm_float(&b, -1.0f)));
   nir_def *y = nir_bcsel(&b, is2,
                          nir_imm_float(&b, -0.6f),
                          nir_imm_float(&b, -0.9f));

   nir_def *p = nir_vec4(&b, x, y, nir_imm_float(&b, 0.0f),
                         nir_imm_float(&b, 1.0f));

   nir_store_var(&b, pos, p, 0xf);

   return s;
}

/* Triangle whose vertex positions come from vertex attribute 0 (vec4).
 * This is the first shader that actually fetches vertex data through the
 * attribute table instead of inventing coordinates from VERTEX_ID. */
static nir_shader *
build_vs_attr(void)
{
   const nir_shader_compiler_options *opts =
      pan_get_nir_shader_compiler_options(ARCH, MESA_SHADER_VERTEX, false);
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, opts,
                                                  "vs_attr");
   nir_shader *s = b.shader;

   nir_variable *in = nir_variable_create(s, nir_var_shader_in,
                                          glsl_vec4_type(), "position");
   in->data.location = VERT_ATTRIB_GENERIC0;

   nir_variable *pos = nir_variable_create(s, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;

   nir_def *p = nir_load_var(&b, in);
   nir_store_var(&b, pos, p, 0xf);

   return s;
}

/* ------------------------------------------------------------------ */
/* Sysval inlining                                                     */
/* ------------------------------------------------------------------ */

struct vp_consts {
   float scale[4];
   float offset[4];
};

static bool
inline_vp_sysval(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct vp_consts *vp = data;
   const float *src = NULL;

   if (intr->intrinsic == nir_intrinsic_load_viewport_scale)
      src = vp->scale;
   else if (intr->intrinsic == nir_intrinsic_load_viewport_offset)
      src = vp->offset;
   else
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *v = nir_imm_vec4(b, src[0], src[1], src[2], src[3]);
   if (intr->def.num_components < 4)
      v = nir_trim_vector(b, v, intr->def.num_components);
   nir_def_replace(&intr->def, v);
   return true;
}

/* ------------------------------------------------------------------ */
/* Dumping                                                             */
/* ------------------------------------------------------------------ */

static void
dump_binary(const char *name, const struct util_dynarray *bin)
{
   const uint8_t *p = bin->data;
   unsigned n = bin->size;

   printf("\n/* %s: %u bytes */\n", name, n);
   printf("static const uint32_t %s[] = {\n", name);
   for (unsigned i = 0; i < n; i += 4) {
      uint32_t w = 0;
      unsigned c = (n - i) < 4 ? (n - i) : 4;
      memcpy(&w, p + i, c);
      printf("   0x%08x, /* %3u: %08x */\n", w, i / 4, w);
   }
   printf("};\n");
}

static void
dump_varying_layout(const struct pan_varying_layout *l)
{
   printf("varyings: count=%u known=%u generic_size_B=%u\n", l->count,
          (unsigned)l->known, l->generic_size_B);
   for (unsigned i = 0; i < l->count; i++) {
      const struct pan_varying_slot *s = &l->slots[i];
      printf("  [%2u] loc=%-3d type=%d ncomp=%u section=%u off=%d%s\n", i,
             (int)s->location, (int)s->alu_type, s->ncomps, (unsigned)s->section,
             s->offset, pan_varying_slot_is_empty(s) ? " (empty)" : "");
   }
}

static void
dump_info(const struct pan_shader_info *info)
{
   printf("info: stage=%d work_reg_count=%u tls_size=%u wls_size=%u\n",
          (int)info->stage, info->work_reg_count, info->tls_size,
          info->wls_size);
   printf("info: fau.count=%u fau.reserved=%u\n", info->fau.count,
          info->fau.reserved);
   printf("info: outputs_written=0x%llx writes_global=%d\n",
          (unsigned long long)info->outputs_written, info->writes_global);
   printf("info: preload=0x%llx ftz_fp16=%d ftz_fp32=%d contains_barrier=%d\n",
          (unsigned long long)info->preload, info->ftz_fp16, info->ftz_fp32,
          info->contains_barrier);
   printf("info: ubo_count=%u attribute_count=%u attributes_read=0x%x\n",
          info->ubo_count, info->attribute_count, info->attributes_read);
   printf("info: vs.idvs=%d vs.secondary_enable=%d vs.needs_extended_fifo=%d"
          " vs.secondary_offset=%u\n",
          info->vs.idvs, info->vs.secondary_enable,
          info->vs.needs_extended_fifo, info->vs.secondary_offset);
   printf("info: fs.outputs_read=0x%x fs.can_discard=%d fs.writes_depth=%d\n",
          info->fs.outputs_read, info->fs.can_discard, info->fs.writes_depth);
   dump_varying_layout(&info->varyings.formats);
}

/* ------------------------------------------------------------------ */
/* Compile driver                                                      */
/* ------------------------------------------------------------------ */

static void
assemble(struct util_dynarray *bin, const char *name)
{
   FILE *f = fopen(name, "wb");
   if (!f) {
      perror(name);
      return;
   }
   fwrite(bin->data, 1, bin->size, f);
   fclose(f);
}

/* Matches pan_nir_lower_res_indices.c (va_lower_input_intrin) in the gallium
 * driver: vertex inputs are resolved through PAN_TABLE_ATTRIBUTE, so the
 * handle baked into the shader is (table << 24) | attribute_index. */
static bool
set_attr_base(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   nir_intrinsic_set_base(intr, (1u << 24) | nir_intrinsic_base(intr));
   return true;
}

static bool g_attr_inputs;

static void
compile_one(nir_shader *s, const struct pan_compile_inputs *inputs,
            const char *name, const char *binpath, bool is_vs)
{
   struct pan_compile_inputs in = *inputs;
   struct pan_shader_info info;

   nir_shader_gather_info(s, nir_shader_get_entrypoint(s));

   /* Assign driver locations and lower IO to intrinsics. */
   if (is_vs)
      nir_assign_io_var_locations(s, nir_var_shader_out);
   else
      nir_assign_io_var_locations(s, nir_var_shader_out);

   if (is_vs && g_attr_inputs)
      nir_assign_io_var_locations(s, nir_var_shader_in);

   NIR_PASS(_, s, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
            glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);

   if (is_vs && g_attr_inputs)
      NIR_PASS(_, s, nir_shader_intrinsics_pass, set_attr_base,
               nir_metadata_control_flow, NULL);

   /* Build the VS varying layout from the lowered NIR (required by the
    * compiler for vertex shaders). */
   struct pan_varying_layout layout;
   if (is_vs) {
      pan_varying_collect_formats(&layout, s, ARCH);
      pan_build_varying_layout_compact(&layout, s, ARCH);
      in.varying_layout = &layout;
      printf("\n=== %s varying layout (built) ===\n", name);
      dump_varying_layout(&layout);
   }

   pan_preprocess_nir(s, ARCH);

   pan_postprocess_nir(s, &in, &info);

   /* Inline the viewport sysvals introduced by the viewport transform.
    * The framebuffer size is a build-time choice because the transform is
    * baked in as immediates; override it with
    *   PAN_VP="scale_x,scale_y,offset_x,offset_y"
    * (Y is flipped for a top-left-origin framebuffer, so scale_y < 0.  The
    * defaults describe a 512x512 framebuffer.) */
   if (is_vs) {
      struct vp_consts vp = {
         /* st_update_viewport() flips Y for a top-left-origin framebuffer:
          * scale.y is negative and translate.y is fb_height - translate.y. */
         .scale = {256.0f, -256.0f, 1.0f, 1.0f},
         .offset = {256.0f, 256.0f, 0.0f, 0.0f},
      };
      const char *vp_env = getenv("PAN_VP");
      if (vp_env) {
         float a, b, c, d;
         if (sscanf(vp_env, "%f,%f,%f,%f", &a, &b, &c, &d) == 4) {
            vp.scale[0] = a;
            vp.scale[1] = b;
            vp.offset[0] = c;
            vp.offset[1] = d;
         }
         printf("info: viewport scale=(%g,%g) offset=(%g,%g)\n", vp.scale[0],
                vp.scale[1], vp.offset[0], vp.offset[1]);
      }
      NIR_PASS(_, s, nir_shader_intrinsics_pass, inline_vp_sysval,
               nir_metadata_control_flow, &vp);
   }

   struct util_dynarray bin = UTIL_DYNARRAY_INIT;
   pan_shader_compile(s, &in, &bin, &info);

   printf("\n=== %s ===\n", name);
   dump_info(&info);
   dump_binary(name, &bin);

   printf("\n/* %s disassembly */\n", name);
   disassemble_valhall(stdout, bin.data, bin.size, true);

   if (binpath)
      assemble(&bin, binpath);

   util_dynarray_fini(&bin);
}

int
main(int argc, char **argv)
{
   void *mem_ctx = ralloc_context(NULL);

   glsl_type_singleton_init_or_ref();

   struct pan_compile_inputs inputs = {
      .arch = ARCH,
      .no_idvs = false,
   };

   nir_shader *fs = build_fs();
   compile_one(fs, &inputs, "fs_code", argc > 1 ? argv[1] : NULL, false);

   nir_shader *vs = build_vs();
   compile_one(vs, &inputs, "vs_code",
               argc > 2 ? argv[2] : NULL, true);

   nir_shader *vs_attr = build_vs_attr();
   g_attr_inputs = true;
   compile_one(vs_attr, &inputs, "vs_attr_code",
               argc > 3 ? argv[3] : NULL, true);
   g_attr_inputs = false;

   /* C1: shaders the kernel never had before. */
   nir_shader *fs_blue = build_fs_blue();
   compile_one(fs_blue, &inputs, "fs_blue_code",
               argc > 4 ? argv[4] : NULL, false);

   nir_shader *vs_off = build_vs_off();
   compile_one(vs_off, &inputs, "vs_off_code",
               argc > 5 ? argv[5] : NULL, true);

   glsl_type_singleton_decref();
   ralloc_free(mem_ctx);
   return 0;
}