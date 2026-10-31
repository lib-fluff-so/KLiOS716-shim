# GPU bring-up notes (Mali-G57 MC2, MediaTek MT6789, bare metal)

Repo: `/home/fluff_/KLiOS716-shim`, branch `gpu-from-zero` (from `main` 32cfcb7).
Goal: bring the Mali GPU up from bare metal and render a triangle, no hacks.
Build: `make OUT=out-gpu GPU_BRINGUP=1 XNU_PAYLOAD=0 -j"$(nproc)"`.
Flash: only `boot_b`. `adb -s 13016374AF000229 reboot bootloader` → poll `fastboot devices`
→ `fastboot flash boot_b out-gpu/shim_b.img` → `fastboot --set-active=b` → `fastboot reboot`
→ wait for Android (`adb -s ... wait-for-device`, run in background) → read
`/sys/fs/pstore/console-ramoops-0` (su -c cat).

## Machine facts
- Shim linked at 0, loaded at `0x40000000`. `&symbol` in CODE is the runtime
  physical addr (PC-relative). BUT pointer values stored in .data/.rodata are
  link-time offsets (no runtime relocation) → pre-initialized pointers are BROKEN.
  (This is why `%s` of `job_cases[i].name` printed empty.)
- `SCTLR_EL1 = 0x30d00800`: MMU off, D-cache off, I-cache off.
- Page tables `page_tables[4][512]` at ~0x4000a000/b000/c000/d000; `gpu_scratch`
  ~0x4000e000. Runtime base 0x40000000, image size ~0x1f100.
- Log: `shim_logf`, line[160], cap 150. Format: `%x` `%w` (16-digit) `%d` `%s`.
- `link.ld`: .text, .rodata, .data(+.bss), .stack; `_end`=image size.
- Live DTB `fdt.dtb` is hardware source of truth. Nodes used: `mali@13000000`,
  `mediatek,gpufreq`, `mediatek,apmixed`, `mediatek,mt6789-pwrap`,
  `mediatek,mt6789-infracfg_ao`. mali reg 0x13000000+0x4000, no `iommus`,
  no `dma-coherent`.
- Register bases parsed: mali=0x13000000 mfg=0x13fbf000 sleep=0x10006000
  infra_ao=0x10001000 topckgen=0x10000000 apmixed=0x1000c000 pwrap=0x10026000.

## Hardware readings (were OK)
- ID=90930010 (model 0x9093 treated as G57 0x9003 via `id & 0xf00f`).
- L2=1 SHADER=5 TILER=1 STACK=5; AS=ff JS=7 (3 slots) MMU=2830 MEM=1; coh=0.
- feat=48000, SHADER_CONFIG 0→20000000 (SC_VAR_ALGORITHM),
  JM_CONFIG 0→f0000 (IDVS group size 0xf<<16).
- Power: VGPU+VSRAM_GPU 750mV, MFG0..3 MTCMOS, MFGPLL 390MHz, main clock,
  BG3D gate. pwrap 0x040e==0x5aa5.

## MMU (was fixed)
- Mali LPAE, identity map whole image with level-2 2MiB block descriptors.
- Leaf PTE = `0x2C1` (valid | HAP_READ(1<<6) | HAP_WRITE(2<<6) | SH_OS(2<<8)).
- Table desc = `...003` (valid|table).
- AS_TRANSTAB = pgd | ADRMODE_TABLE(3) | READ_INNER(4) = `0x4000a007`.
- AS_MEMATTR = `0x888D88`; block AttrIndx 0 (NC/IMP_DEF).
- LOCKADDR=63 + AS_COMMAND_LOCK; `dc civac` for maintenance.
- Log: PTE PGD0=4000b003 PUD1=4000c003 PMD0=400002c1; TT=04000a007 STATUS=0.
- No MMU fault now.

## ROOT CAUSE of js=0x58 DATA_INVALID_FAULT (SOLVED 2026-10-31)
Every job type (null, cache flush, write value) on every slot failed with
JS_STATUS `0x58` = `DRM_PANFROST_EXCEPTION_DATA_INVALID_FAULT`
("data received is not within spec"), NO MMU fault.

The Collabora blog "Writing an open source GPU driver without the hardware"
documents this exact symptom on Mali-G57 + MediaTek MT8192 for a *valid null
job*: `js fault, js=1, status=DATA_INVALID_FAULT`. Root cause: MediaTek routes
GPU traffic through the **ACP (Accelerator Coherency Port)** which is
experimental/broken → GPU reads incoherent data. Fix: **disable ACP**.

MT8192 ChromeOS fix (chromium-review 2781271, Nick Fan/MediaTek):
```
/* INFRA_MFG_SLAVE_GALS_CTRL (INFRA_CTL) */
#define INFRA_CTL 0x290
#define DIS_MFG2ACP_BIT 0x9
val = readl(infracfg + INFRA_CTL) | BIT(DIS_MFG2ACP_BIT);
writel(val, infracfg + INFRA_CTL);
```
MT6789 downstream confirms same register/bit
(`drivers/gpu/mediatek/gpufreq/v2/gpufreq_mt6789.c` `__gpufreq_init_acp()`):
```
val = readl(g_infracfg_ao_base + 0x290) | (0x1 << 9);
writel(val, g_infracfg_ao_base + 0x290);
```
IMPLEMENTED in `src/gpu.c`:
- defines `INFRA_MFG_SLAVE_GALS_CTRL 0x290u`, `DIS_MFG2ACP_BIT 9u`.
- `gpu_disable_acp()` called in `gpu_bringup()` right after
  `gpu_power_and_clock()` and before `gpu_soft_reset()`.
- logs `GPU: ACP disabled INFRA_CTL=%x`.

CONFIRMED ON HARDWARE 2026-10-31 19:07 (image flashed to boot_b):
`out-gpu/shim_b.img` 28672 bytes, sha256
`01697758ea26cc770ba6802aee67ed7c15a036a9a744fdf32e8a8db8fa0f83fc`.
The bootloader retried slot B 7 times; every attempt logged
`GPU: ACP disabled INFRA_CTL=20f` (bit 9 = 0x200 set; pre-fix value 0x0f)
and `GPU: test summary 16/16 completed`. Zero `js=58` in the ring; all 16
cases `done=1 err=0 js=0 mmu=0`. Per case (last attempt, in battery order):
null s0/s1/s2 raw=1/2/4; flush0/flushall raw=1; wv_imm64 s0/s1/s2
rb=a5a5a5a55a5a5a5a; wv_zero rb=0; wv_imm32 rb=111122225a5a5a5a
(high half preserved); idx0/barrier/fred/smmu/aff1/nopri all
rb=a5a5a5a55a5a5a5a. Names printed empty in this run because the image
predates the inline-name fix.
Capture: `/tmp/opencode/ramoops-gpu-acp1.txt`, 262132 bytes, sha256
`0c9b890fa607c0acf662d9aeee63d26018172d5101f47674ba9509579f9bd371`.
That tested image predates the inline-name fix; rebuilding the same source
gives a different sha (the names shrink .rodata) - do not compare shas
across the name-fix commit.

Current HEAD build (ACP + wrap-around console + inline names), identical
for `out-gpu/` and `out-console/`: `shim_b.img` 28672 bytes, sha256
`2d7bfb7cfd618f204012474f29f0c06ec4cbfc58df22968c635fe32c41530b19`.

Secondary note from the same blog: Valhall needs larger data-structure alignment
than Bifrost (job descriptors are 128-byte aligned here; may need more).

## Job submission encoding (genxml v9)
- Job Header: word0 Exception Status, word1 First Incomplete Task, words2-3
  Fault Pointer, word4 = type@1(7b)/barrier@8/suppress@11/relax1@14/relax2@15/
  index@16(16b), word5 = dep1@0/dep2@16, words6-7 Next.
- Types: NotStarted=0, Null=1, WriteValue=2, CacheFlush=3, Compute=4, Tiler=7,
  Fragment=9, IndexedVertex=10.
- Write Value payload @+32: address@0(64), type@8(32), immediate@16(64).
  types: CycleCounter=1, SystemTimestamp=2, Zero=3, Imm8=4, Imm16=5, Imm32=6,
  Imm64=7.
- Cache Flush payload @+32: word0 = CleanShaderCoreLS@0, InvalShaderCoreLS@1,
  InvalShaderCoreOther@2, JobManagerClean@16, JobManagerInval@17, TilerClean@24,
  TilerInval@25; word1 = L2Clean@0, L2Inval@1.
- JS regs (slot stride 0x80, base 0x1800): HEAD_LO 0x00, TAIL_LO 0x08,
  CONFIG 0x18, COMMAND 0x20, STATUS 0x24, HEAD_NEXT_LO 0x40, HEAD_NEXT_HI 0x44,
  AFFINITY_NEXT_LO 0x50, AFFINITY_NEXT_HI 0x54, CONFIG_NEXT 0x58,
  COMMAND_NEXT 0x60, FLUSH_ID_NEXT 0x70.
- JOB_INT_RAWSTAT 0x1000, CLEAR 0x1004, MASK 0x1008.
- COMMAND: NOP=0, START=1, HARD_STOP=3.
- CONFIG: START_MMU=1<<10, FLUSH_REDUCTION=1<<14, THREAD_PRI(n)=n<<16,
  START/END_FLUSH_CLEAN_INVALIDATE = 0x3300. BASE = pri8|0x3300 = 0x83300.
- Affinity = `shader_present` = 0x5. First job index = 1.

## Test battery (current, in src/gpu.c)
16 cases, each preceded by a full soft reset + quirks + power units + MMU AS0
re-enable (`gpu_reset_for_test`). Cases: null_s0/s1/s2, flush0_s0, flushall_s0,
wv_imm64_s0/s1/s2, wv_zero_s1, wv_imm32_s1, wv_idx0_s1, wv_barr_s1, wv_fred_s1
(flush reduction), wv_smmu_s1 (START_MMU), wv_aff1_s1, wv_nopri_s1.
Each logs `GPU: T <name> done/err raw js mmu rb`; ends with
`GPU: test summary N/16` then `return -30` (fail → warm PSCI reset → ramoops).

## Fragment clear (DONE 2026-10-31)

`gpu_fragment_clear()` in `src/gpu.c` runs after the battery: one fragment job
(type 9, index 1) with an **empty tiler heap**, so no geometry is rasterised,
but the render target is still cleared and written back.  It validates the
whole 3D descriptor set before shaders:

- FBD 128 B: `parameters[16]` (width/height minus 1, bounds, tile 16x16 log2=4,
  tie-break 2, 1 sample, RT count minus 1 = 0, colour-buffer allocation 1 KiB
  `>> 10`, Z internal D24) + 64 B padding; the RT array starts at
  `FBD + pan_size(FRAMEBUFFER)` (128), 64 B per RT.
- RT 64 B: word0 internal format RGBA8 `1 << 26`; word1 write enable |
  writeback format 19 (`R8G8B8A8`) `<< 3` | block format 2 (linear) `<< 8` |
  dithering `1 << 15` | swizzle `0x60A << 16` (stores BGRA) | clean tile write
  `1 << 31`; base/row stride at words 8/10; clear colour at words 12..15.
- The clear colour is **one packed RGBA8 dword replicated in all four words**
  (`pan_pack_color()` -> `pan_pack_color_32()`), not one channel per word.
  A channel-per-word first attempt produced `0x00330000`.
- Tiler heap 32 B: type 9 | buffer type 2 << 4 | chunk 2 MiB << 8, size
  `0x200000`, base = bottom = `0x40400000`, top = base + size.
- Tiler context 192 B: hierarchy mask `0xFF`, fb width/height minus 1,
  heap descriptor pointer at words 6-7; polygon list stays 0.
- Fragment job payload: bound min/max in **tiles** (`>> 4`), framebuffer =
  `FBD | 1` (bit 0 = FBD present), no tile enable map.

Test ranges are plain free RAM (DTB has no reservation in
`0x40000000..0x48000000` beyond the shim/DTB): RT `0x40200000` (512x512x4) and
tiler heap `0x40400000`; `mmu_init()` identity-maps both with 2 MiB blocks.
Result: 7/7 attempts `rawstat=1 js=0 mmu=0`, `ff3366cc` throughout -> PASS.

Note: a test build that loses its ramoops log (only the usual Android panic
record survives) means the PSCI SYSTEM_RESET did not take and the bootloader
watchdog did a **cold** reset.  The test build has no cpu1 reset timer (it is
`#if XNU_PAYLOAD`), so the direct `psci_system_reset()` is the only warm path.

## Kernel facts used
- `DRM_PANFROST_EXCEPTION_DATA_INVALID_FAULT = 0x58`.
- G57 hw features include FLUSH_REDUCTION, JOBCHAIN_DISAMBIGUATION, XAFFINITY.
- Affinity write = `shader_present`. Per-job reset: soft reset + power on +
  mmu_reset + enable JS interrupts.
- `panfrost_exception_needs_reset` = false for 0x58 (slot recovers; we soft-reset
  between cases anyway).

## Reference paths
- `/home/fluff_/mesa-ref` (READ-ONLY; AGENTS.md forbids AI edits under src/panfrost):
  `src/panfrost/genxml/v9.xml` (Job Header @1444, Write Value @1477/1487,
  Cache Flush @1493, Job Type @37), `src/panfrost/lib/pan_jc.h`.
- `/home/fluff_/mt6789-mainline/drivers/gpu/drm/panfrost/` (job.c, mmu.c,
  gpu.c, device.c, device.h).
- `/home/fluff_/kl7/opencode-archive/mt6789-src/` = downstream MT6789 kernel:
  `drivers/gpu/mediatek/gpufreq/v2/gpufreq_mt6789.c` (`__gpufreq_init_acp` @3688),
  `drivers/gpu/mediatek/{gpu_mali,gpufreq,gpueb,gpu_bm}`.
- `/home/fluff_/kl7/RECOVERY-NOTES.txt`: flashing/warm-reset/ramoops ONLY
  (do NOT use its GPU facts).
- Latest ramoops: `/tmp/opencode/ramoops-gpuzero7.txt` (all 16 cases js=58).

## Side tasks / user requests
- DONE: framebuffer console is now wrap-around, no scroll (`src/console.c`):
  `newline()` wraps `cursor_y` to 0 instead of copying the whole framebuffer,
  `clear_row()` wipes the row just before its first glyph.  A full screen now
  costs ~76 single-row clears instead of ~76 x 10.6 MB copies.
- Use `adb wait-for-device` in background, not fixed sleeps.
- Batch multiple tests (2..20) per binary to save flash cycles.

## Job slots are functional, not cosmetic (SOLVED 2026-10-31)

`GPU_JS_FEATURES(n)` on this G57 reports different capabilities per slot:

```
slot 0 = 0x20e  -> null(1), write value(2), cache flush(3), FRAGMENT(9)
slot 1 = 0x1c9e -> null, write value, cache flush, compute(4), TILER(7)
slot 2 = 0x1e   -> null, write value, cache flush, compute(4)
slot 3 = 0
```

Bit map from the vendor DDK `kbase_gpuprops_parse_js_features()`
(`mali_kbase_r54/mali_kbase_gpuprops.c:163`): null@1, write_value@2,
cache_flush@3, compute_shader@4, tiler@7, fragment_shader@9.

This matches mainline `panfrost_job_get_slot()` exactly:
```
JS0: fragment jobs.  JS1: vertex/tiler jobs.  JS2: compute jobs.
```
So **a MALLOC_VERTEX (type 11) IDVS job must be submitted on JS slot 1**, and
a fragment job on slot 0. Matrix #1 and the first reference tests all used
slot 0, which is why every type-11 job (even header-only) answered
`JS_STATUS=0x58 DATA_INVALID_FAULT` regardless of its contents: the slot
rejects the type before reading the payload.

Hardware confirmation (matrix #2, one boot, 20 cases, fresh reset per case):

| case | slots/sections | result |
|---|---|---|
| `s0_full` | full job, slot 0 | `v=58` |
| `s2_full` | full job, slot 2 | `v=58` |
| `s1_hdr`  | header only, slot 1 | **`v=0` PASS** |
| `s1_prim` | + PRIMITIVE, slot 1 | **`v=0` PASS** |
| `s1_inst` | + INSTANCE/ALLOCATION | `v=58` |
| `s1_tiler`/`s1_draw`/`s1_full` | complete, slot 1 | `v=58` |

Descriptor alignment, JS_CONFIG, affinity, flush reduction, SHADER_CONFIG
(0 / SC_VAR_ALGORITHM / TLS hash / attribute bits) and JM_CONFIG (0 /
IDVS group size 0x3f) make no difference once the type is on slot 1.

Gotcha found while instrumenting: `JOB_INT_RAWSTAT` uses bit pairs
`MK_JS_MASK(j) = 0x10001 << j` (bit j = done, bit j+16 = error).  Waiting on
`0x10001` for a slot-1 job never fires, so the first slot-1 matrix "timed
out" and the fault pointer was never printed.

## The vertex shader environment's Thread storage must be non-NULL (SOLVED)

Matrix #3 (28 cases, one boot) delta-debugged the complete slot-1 job:

| case | change | result |
|---|---|---|
| `a_all` | complete job, allocation = 16 | `v=58 ex=160258 fp=0` |
| `a_ni` | minus INSTANCE/ALLOCATION | **`v=0`** (instance count 0: nothing to run) |
| `b_pos_i` | PRIM+INST+POS | `v=58 ex=58 fp=<job>` |
| `d_a0` | complete job, ALLOCATION **word = 0** | **`v=0`** |
| `d_a1..d_a64` | allocation 1/4/8/16/32/64 | `v=58` |
| `d_attr16`, `d_both16` | attribute stride 16 | `v=58` |

So the job is structurally fine and any nonzero allocation stride makes the
hardware launch the position shader; the fault is then "DATA_INVALID (0x58),
access type READ (bits 8-9 = 2), fault pointer 0" -> a descriptor at address 0.

Matrix #4 (14 cases) filled the Shader Environment pointers one at a time:

| case | field made non-zero | result |
|---|---|---|
| `g_base`, `g_pres`, `g_fres`, `g_bres`, `g_presnc`, `g_pressm`, `g_ftls`, `g_pfau`, `g_ffau` | one pointer each | `v=58 ex=160258` |
| **`g_ptls`** | **POSITION Thread storage** | **`v=0`** |
| `g_all`, `g_allnc`, `g_allsm`, `g_phres` | everything | `v=0` |

`Thread storage` is the one that matters; Resources/FAU are irrelevant for
these shaders (although Mesa always passes `T.gpu | nr_tables`, so the shim
now does too).  The vertex job then completes and the tiler runs.

Note the `ex` bit fields: low byte = JS_STATUS code (0x58 DATA_INVALID),
bits 8-9 = access type (2 = READ), and the fault pointer is the offending
address.  `ex=58 fp=<job address>` is the "the job as a whole is rejected"
signature (e.g. no tiler pointer / no DRAW while an allocation is requested).

## The DCD depth/stencil descriptor is mandatory (SOLVED: the triangle renders)

Matrix #6 showed the fragment job completing only when the tiler context's
polygon list was zeroed (`j_pl0`) or the FBD tiler pointer was zeroed
(`j_til0`) -- i.e. whenever the fragment pass had no tiles, and therefore no
fragment shader, to run.  Every case that actually executed the FS hung
(`JS_STATUS=8`, ACTIVE) after raising an MMU fault `0x7002c1`
(translation fault level 0, access type READ, address 0).

The missing descriptor is the **Depth/stencil** pointer in the DCD
(Draw words 10-11, job words 42-43).  It was always zero in the shim.  Mesa
always emits one (`panfrost_emit_depth_stencil`), even when no depth buffer is
bound, and the fragment pass fetches it as soon as it runs a pixel; a zero
pointer makes it read address 0.

`tools/pan_desc.c` now dumps it through Mesa's own packer:

```
pan_pack(&p, DEPTH_STENCIL, cfg) { ... zsa defaults, depth/stencil disabled ... }
= 00070077 ffffffff 00000000 00000000 e4c00000 00000000 00000000 00000000
```

(32 bytes, 32-byte aligned: type 7, front/back func = Always, write/value
masks 0xff, word 4 = depth cull + clamp [0,1] + source fixed-function +
depth function Always.)

Matrix #7 (8 cases, one boot):

| case | change | result |
|---|---|---|
| `m_ctl` | no D/S descriptor | `v=0 f=8` (hangs, as before) |
| **`m_ds`** | **D/S descriptor added** | **`v=0 f=0 px=ffff4d1a/ffff4d1a/ff000000`** |
| `m_dsall` | plus every env pointer | `v=0 f=0`, same pixels |
| `m_dstri` | frag bounds = the triangle's tiles | renders |
| `m_ds1t` | frag bounds = one tile | completes |
| `m_env`, `m_h128`, `m_c256` | dumps / 128 MiB heap / 256 KiB chunks | all render |

`px=ffff4d1a` is exactly the fragment shader's (1.0, 0.30, 0.10, 1.0) in
ARGB32 memory order (R=0xff G=0x4d B=0x1a), and `ff000000` is the clear
colour outside the triangle.  **The tiler + fragment triangle works.**

Also settled by the dumps: the polygon list at `tctx[0]` is *not* garbage --
its first tile descriptor is simply zero (tile 0,0 contains no polygons),
which is why dumping 32 words there showed zeros.  The tiler output was
correct all along; the fault was entirely the missing D/S descriptor.

## Panel (real display) path

`PANEL_DEMO=1` adds a final demo case that renders the same job into the
console's own framebuffer:

* base `0xFDFFF000`, 1080x2436, stride 4352, ARGB32 in memory
  (the RT descriptor already produces that layout);
* `mmu_map_range(0xFDFFF000, +4352*2436)` identity-mapped (14 MiB);
* shaders regenerated with `PAN_VP="540,-1218,540,1218"` (full-framebuffer
  viewport) into `src/gpu_shaders_panel.h`; the VS grows to 256 bytes, which
  is why the shader copy loops now use `ARRAY_SIZE`;
* the triangle spans x 135..945, y 304..2131 on the panel;
* console output is suppressed (`log_console_enabled = 0`) before the draw so
  no text lands on top, and the image is held for `PANEL_HOLD` seconds (1 by
  default, `make PANEL_HOLD=<n>` to override) with the watchdog petted;
* a `PANEL_DEMO=1` build skips the job battery, the matrix and the 512x512
  probes (`if (!PANEL_DEMO)` in `gpu_bringup`), so the image appears within
  about a second of boot instead of after ~10 s of tests.  The skipped code is
  discarded at compile time, which is why the panel `shim_b.img` is ~28 KiB
  (kernel 18,982 B) against ~32 KiB for the full battery build.

## NEXT
1. DONE: ACP fix built, flashed and verified — 16/16 jobs complete, no 0x58.
2. DONE: `%s` name printing fixed — `struct job_case.name` is now
   `char name[12]` (inline bytes in .rodata) instead of `const char *`
   (link-time offset, printed empty).
3. DONE: fragment clear (no geometry) — see "Fragment clear" above.
4. Triangle: tiler job (Tiler Job 256 B, Draw @128, Position/Varying shader
   environments) + fragment job with a tile enable map.  Needs real Valhall
   vertex + fragment programs; the compute store shader in
   `/home/fluff_/kl7/ios-kl7-v0.10.0/src/gpu_test.c` (`compute_shader_code`)
   is the only known-good encoding template.  Prefer generating the programs
   with Mesa's Valhall compiler (build a host tool from `mesa-ref`, do not
   edit it) over hand-encoding.
5. DONE: panel demo renders the triangle on the real display
   (`0xFDFFF000`, stride 4352, 1080x2436); the image is now held 1 s.
6. NEXT: XNU SweetMali kext (panel demo is the last shim-only milestone).
