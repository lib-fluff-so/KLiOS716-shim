#include "gpu.h"
#include "log.h"
#include "gpu_shaders.h"
#if PANEL_DEMO
#include "gpu_shaders_panel.h"
#endif

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* Panfrost register map, validated against upstream panfrost_regs.h. */
#define GPU_ID                  0x000u
#define GPU_L2_FEATURES         0x004u
#define GPU_CORE_FEATURES       0x008u
#define GPU_TILER_FEATURES      0x00cu
#define GPU_MEM_FEATURES        0x010u
#define GPU_MMU_FEATURES        0x014u
#define GPU_AS_PRESENT          0x018u
#define GPU_JS_PRESENT          0x01cu
#define GPU_INT_RAWSTAT         0x020u
#define GPU_INT_CLEAR           0x024u
#define GPU_INT_MASK            0x028u
#define GPU_CMD                 0x030u
#define GPU_STATUS              0x034u
#define GPU_FAULT_STATUS        0x03cu
#define GPU_FAULT_ADDRESS_LO    0x040u
#define GPU_FAULT_ADDRESS_HI    0x044u
#define GPU_THREAD_MAX_THREADS  0x0a0u
#define GPU_THREAD_MAX_WORKGROUP_SIZE 0x0a4u
#define GPU_THREAD_MAX_BARRIER_SIZE   0x0a8u
#define GPU_THREAD_FEATURES     0x0acu
#define GPU_TEXTURE_FEATURES(n) (0x0b0u + (n) * 4u)
#define GPU_JS_FEATURES(n)      (0x0c0u + (n) * 4u)
#define GPU_AFBC_FEATURES       0x04cu
#define GPU_SHADER_PRESENT_LO   0x100u
#define GPU_SHADER_PRESENT_HI   0x104u
#define GPU_TILER_PRESENT_LO    0x110u
#define GPU_TILER_PRESENT_HI    0x114u
#define GPU_L2_PRESENT_LO       0x120u
#define GPU_L2_PRESENT_HI       0x124u
#define GPU_COHERENCY_FEATURES  0x300u
#define GPU_THREAD_TLS_ALLOC    0x310u
#define GPU_STACK_PRESENT_LO    0xe00u
#define GPU_STACK_PRESENT_HI    0xe04u

#define SHADER_READY_LO         0x140u
#define SHADER_READY_HI         0x144u
#define TILER_READY_LO          0x150u
#define TILER_READY_HI          0x154u
#define L2_READY_LO             0x160u
#define L2_READY_HI             0x164u
#define SHADER_PWRON_LO         0x180u
#define SHADER_PWRON_HI         0x184u
#define TILER_PWRON_LO          0x190u
#define TILER_PWRON_HI          0x194u
#define L2_PWRON_LO             0x1a0u
#define L2_PWRON_HI             0x1a4u

#define GPU_JM_CONFIG           0xf00u
#define GPU_SHADER_CONFIG       0xf04u
#define GPU_TILER_CONFIG        0xf08u

#define GPU_IRQ_RESET_COMPLETED (1u << 8)
#define GPU_CMD_SOFT_RESET      0x01u
#define GPU_CMD_HARD_RESET      0x02u

#define SC_VAR_ALGORITHM        (1u << 29)
#define JM_DEFAULT_IDVS_GROUP_SIZE (0xfu << 16)

#define MMU_INT_RAWSTAT         0x2000u
#define MMU_INT_CLEAR           0x2004u
#define MMU_INT_MASK            0x2008u
#define MMU_INT_STAT            0x200cu
#define MMU_BASE                0x2400u
#define MMU_AS_SHIFT            6u
#define MMU_AS(as)              (MMU_BASE + ((as) << MMU_AS_SHIFT))
#define AS_TRANSTAB_LO(as)      (MMU_AS(as) + 0x00u)
#define AS_TRANSTAB_HI(as)      (MMU_AS(as) + 0x04u)
#define AS_MEMATTR_LO(as)       (MMU_AS(as) + 0x08u)
#define AS_MEMATTR_HI(as)       (MMU_AS(as) + 0x0cu)
#define AS_LOCKADDR_LO(as)      (MMU_AS(as) + 0x10u)
#define AS_LOCKADDR_HI(as)      (MMU_AS(as) + 0x14u)
#define AS_COMMAND(as)          (MMU_AS(as) + 0x18u)
#define AS_FAULTSTATUS(as)      (MMU_AS(as) + 0x1cu)
#define AS_FAULTADDRESS_LO(as)  (MMU_AS(as) + 0x20u)
#define AS_FAULTADDRESS_HI(as)  (MMU_AS(as) + 0x24u)
#define AS_STATUS(as)           (MMU_AS(as) + 0x28u)
#define AS_COMMAND_UPDATE       0x01u
#define AS_COMMAND_LOCK         0x02u
#define AS_COMMAND_FLUSH_MEM    0x05u
#define AS_STATUS_AS_ACTIVE     0x01u

#define AS_TRANSTAB_MODE_TABLE  0x03u
#define AS_TRANSTAB_READ_INNER  0x04u
/*
 * SHARE_OUTER is only set when cfg->coherent_walk is true; the Mali node in
 * the live DTB has no "dma-coherent", so upstream would program 0x...07.
 */
#define AS_TRANSTAB_SHARE_OUTER 0x10u
#define MALI_MEMATTR            0x888d88u

#define LPAE_TABLE_DESC         0x003u
#define LPAE_LEAF_DESC          0x001u
#define LPAE_ATTR_NC            0x000u
#define LPAE_SH_OS              0x200u
/*
 * Mali stage-2 style permissions: there is no AP[2:1]/nG; the hardware reads
 * the HAP bits directly.  Upstream io-pgtable (arm_lpae_prot_to_pte) emits
 * exactly SH_OS | HAP_READ [+ HAP_WRITE] for Mali and never sets AF.  The
 * MediaTek GPU has no IOMMU in the path, so these flags are what the GPU's
 * own MMU checks when walking its page tables.
 */
#define LPAE_HAP_READ           0x040u
#define LPAE_HAP_WRITE          0x080u

#define GPU_PAGE_SIZE           0x1000u

#define MFG0_PWR_CON            0x308u
#define MFG1_PWR_CON            0x30cu
#define MFG2_PWR_CON            0x310u
#define MFG3_PWR_CON            0x314u
#define PWR_STATUS              0x16cu
#define PWR_STATUS_2ND          0x170u

#define PWR_RST_B               (1u << 0)
#define PWR_ISO                 (1u << 1)
#define PWR_ON                  (1u << 2)
#define PWR_ON_2ND              (1u << 3)
#define PWR_CLK_DIS             (1u << 4)
#define SRAM_PDN                (1u << 8)
#define SRAM_PDN_ACK            (1u << 12)

#define MFG0_PWR_STA_MASK       (1u << 2)
#define MFG1_PWR_STA_MASK       (1u << 3)
#define MFG2_PWR_STA_MASK       (1u << 4)
#define MFG3_PWR_STA_MASK       (1u << 5)

#define INFRA_TOPAXI_PROTECTEN_SET  0x2a0u
#define INFRA_TOPAXI_PROTECTSTA1    0x228u
#define INFRA_TOPAXI_PROTECTEN_CLR  0x2a4u
#define INFRA_TOPAXI_PROTECTEN_1_SET 0x2a8u
#define INFRA_TOPAXI_PROTECTSTA1_1  0x258u
#define INFRA_TOPAXI_PROTECTEN_1_CLR 0x2acu
#define INFRA_TOPAXI_PROTECTEN_2_SET 0x714u
#define INFRA_TOPAXI_PROTECTSTA1_2  0x724u
#define INFRA_TOPAXI_PROTECTEN_2_CLR 0x718u

#define PROT_STEP1_0_MASK        (1u << 21)
#define PROT_STEP1_0_ACK_MASK    (1u << 21)
#define PROT_STEP1_1_MASK        ((1u << 5) | (1u << 6))
#define PROT_STEP1_1_ACK_MASK    ((1u << 5) | (1u << 6))
#define PROT_STEP2_0_MASK        ((1u << 21) | (1u << 22))
#define PROT_STEP2_0_ACK_MASK    ((1u << 21) | (1u << 22))
#define PROT_STEP2_1_MASK        (1u << 7)
#define PROT_STEP2_1_ACK_MASK    (1u << 7)

/*
 * INFRA_MFG_SLAVE_GALS_CTRL.  Bit 9 disables routing GPU traffic through the
 * ACP (Accelerator Coherency Port); the ACP path is broken and must be turned
 * off or the job manager reports DATA_INVALID_FAULT.
 */
#define INFRA_MFG_SLAVE_GALS_CTRL 0x290u
#define DIS_MFG2ACP_BIT          9u

#define TOPCK_CLK_CFG_4          0x050u
#define TOPCK_CLK_CFG_4_SET      0x054u
#define TOPCK_CLK_CFG_4_CLR      0x058u
#define TOPCK_CLK_CFG_UPDATE     0x004u
#define TOPCK_MFG_REF_SHIFT      16u
#define TOPCK_MFG_PLL_SEL        (1u << 18)
#define TOPCK_MFG_REF_GATE       (1u << 23)
#define TOPCK_MFG_UPDATE         (1u << 18)

/* mfgcfg setclr gate (clk-mt6789-mfgcfg.c mfgcfg_cg_regs, BG3D bit 0). */
#define MFGCFG_BG3D_STA          0x000u
#define MFGCFG_BG3D_SET          0x004u
#define MFGCFG_BG3D_CLR          0x008u
#define MFGCFG_BG3D_BIT          1u

#define MFGPLL_CON0              0x268u
#define MFGPLL_CON1              0x26cu
#define MFGPLL_CON2              0x270u
#define MFGPLL_CON3              0x274u
#define MFGPLL_PCW_CHG           (1u << 31)
#define MFGPLL_POSDIV_SHIFT      24u

#define PWRAP_CMD                0x880u
#define PWRAP_WDATA              0x884u
#define PWRAP_RDATA              0x894u
#define PWRAP_VLDCLR             0x8a4u
#define PWRAP_FSM                0x8a8u
#define PWRAP_FSM_MASK           0x00000007u
#define PWRAP_FSM_IDLE           0x00u
#define PWRAP_FSM_VLDCLR         0x06u

#define MT6358_BUCK_VGPU_CON0    0x1508u
#define MT6358_BUCK_VGPU_ELR0    0x1526u
#define MT6358_BUCK_VGPU_DBG1    0x1520u
#define MT6358_LDO_VSRAM_GPU_CON0 0x1bc8u
#define MT6358_LDO_VSRAM_CON3    0x1bf4u
#define MT6358_LDO_VSRAM_GPU_DBG1 0x1be4u
#define PMIC_READ_TEST           0x040eu

#define GPU_UV_MIN               500000u
#define GPU_UV_STEP              6250u
#define GPU_VOLTAGE_UV           750000u

#define GPU_CLOCK_KHZ            390000u
#define GPU_PLL_POSDIV           2u
#define GPU_PLL_PCW              983040u

#define TIMEOUT_STEPS            400000u
#define TIMEOUT_US               10u

struct gpu_device {
    u64 base;
    u64 mfg_top;
    u64 sleep;
    u64 infracfg_ao;
    u64 topckgen;
    u64 apmixed;
    u64 pwrap;
    u32 gpu_id;
    u32 revision;
    u32 l2_present;
    u32 shader_present;
    u32 tiler_present;
    u32 as_present;
    u32 js_present;
    u32 mmu_features;
    u32 mem_features;
    u32 thread_features;
    u32 coherency_features;
    u32 max_threads;
    u32 max_workgroup;
    u32 max_barrier;
};

static struct gpu_device gpu;
static int gpu_ready;
static u64 page_tables[4][512] __attribute__((aligned(GPU_PAGE_SIZE)));
static u64 gpu_scratch[512] __attribute__((aligned(GPU_PAGE_SIZE)));

/*
 * Render-target test arenas.  They sit above the shim image and below the
 * live DTB (0x47c80000); the DTB memory map lists no reservation in
 * 0x40000000..0x48000000, so this is plain free RAM.  Both ranges are
 * identity-mapped by mmu_init().
 */
/* The phone's real display: the console already draws to this framebuffer
 * (see console.c), so a GPU render here is visible on the panel itself. */
#define PANEL_FB_BASE      0xFDFFF000UL
#define PANEL_W            1080u
#define PANEL_H            2436u
#define PANEL_STRIDE       4352u
#define PANEL_BYTES        ((u64)PANEL_STRIDE * PANEL_H)

#define FB_TEST_BASE       0x40200000UL
#define FB_TEST_W          512u
#define FB_TEST_H          512u
#define FB_TEST_STRIDE     (FB_TEST_W * 4u)
#define FB_TEST_BYTES      ((u64)FB_TEST_STRIDE * FB_TEST_H)
#define FB_TEST_TILE_SHIFT 4u
#define FB_TEST_TILES_X    (FB_TEST_W >> FB_TEST_TILE_SHIFT)
#define FB_TEST_TILES_Y    (FB_TEST_H >> FB_TEST_TILE_SHIFT)
/* Shader-space RGBA; linear RGBA8 + BGRA swizzle stores 0xFF3366CC.
 * The RT clear field holds this single packed RGBA8 value replicated in all
 * four words (see pan_pack_color()/pan_pack_color_32()). */
#define FB_TEST_R          0x33u
#define FB_TEST_G          0x66u
#define FB_TEST_B          0xCCu
#define FB_TEST_A          0xFFu
#define FB_TEST_CLEAR      (FB_TEST_R | (FB_TEST_G << 8) | (FB_TEST_B << 16) | \
                            (FB_TEST_A << 24))

#define TILER_HEAP_BASE    0x40400000UL
/* The tiler allocates one 2 MiB chunk per hierarchy level it walks, so a heap
 * of exactly one chunk faults as soon as the tiler descends.  Panfrost gives
 * the tiler 128 MiB (GROWABLE); 32 MiB = 16 chunks is plenty for a 512x512 FB
 * and stays well inside RAM. */
#define TILER_HEAP_SIZE    0x02000000UL

/* Descriptor slots inside gpu_scratch (identity-mapped with the image). */
#define DESC_FRAG          0x000u   /* fragment job, 64 B, 128-aligned */
#define DESC_FBD           0x100u   /* framebuffer descriptor, 128 B */
#define DESC_RT            0x180u   /* render target, 64 B */
#define DESC_HEAP          0x200u   /* tiler heap descriptor, 32 B */
#define DESC_TCTX          0x240u   /* tiler context, 192 B, 64-aligned */
/* IDVS triangle test.  All of these are identity-mapped with the image. */
#define DESC_VSPD          0x300u   /* vertex shader program, 32 B */
#define DESC_FSPD          0x320u   /* fragment shader program, 32 B */
#define DESC_BLEND         0x340u   /* blend descriptor, 16 B */
#define DESC_VSCODE        0x400u   /* vertex shader binary, 128 B */
#define DESC_FSCODE        0x500u   /* fragment shader binary, 128 B */
#define DESC_VJOB          0x800u   /* malloc-vertex (IDVS) job, 384 B */
#define DESC_CFLUSH        0xc00u   /* shader/L2 cache flush job, 128 B */

static inline u32 rd32(u64 addr)
{
    u32 value = *(volatile u32 *)addr;
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
}

static inline void wr32(u64 addr, u32 value)
{
    *(volatile u32 *)addr = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void udelay(u32 us)
{
    u64 freq;
    u64 start;
    u64 ticks;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(start));
    if (!freq) {
        for (volatile u32 i = 0; i < us * 100u; i++) { }
        return;
    }
    ticks = (freq * (u64)us) / 1000000u;
    for (;;) {
        u64 now;
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
        if (now - start >= ticks) break;
    }
}

static int wait_for(u64 addr, u32 mask, u32 value)
{
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        if ((rd32(addr) & mask) == value) return 0;
        udelay(TIMEOUT_US);
    }
    return -1;
}

static int mtcmos_wait(u32 mask)
{
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        u32 s1 = rd32(gpu.sleep + PWR_STATUS) & mask;
        u32 s2 = rd32(gpu.sleep + PWR_STATUS_2ND) & mask;
        if (s1 == mask && s2 == mask) return 0;
        udelay(TIMEOUT_US);
    }
    return -1;
}

static int pwrap_wait_fsm(u32 state)
{
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        u32 fsm = (rd32(gpu.pwrap + PWRAP_FSM) >> 1) & PWRAP_FSM_MASK;
        if (fsm == state) return 0;
        if ((fsm == PWRAP_FSM_VLDCLR) && state != PWRAP_FSM_VLDCLR)
            wr32(gpu.pwrap + PWRAP_VLDCLR, 1);
        udelay(10);
    }
    return -1;
}

static int pwrap_read16(u32 reg, u32 *value)
{
    if (pwrap_wait_fsm(PWRAP_FSM_IDLE)) return -1;
    wr32(gpu.pwrap + PWRAP_CMD, reg);
    if (pwrap_wait_fsm(PWRAP_FSM_VLDCLR)) return -2;
    *value = rd32(gpu.pwrap + PWRAP_RDATA) & 0xffffu;
    wr32(gpu.pwrap + PWRAP_VLDCLR, 1);
    return 0;
}

static int pwrap_write16(u32 reg, u32 value)
{
    if (pwrap_wait_fsm(PWRAP_FSM_IDLE)) return -1;
    wr32(gpu.pwrap + PWRAP_WDATA, value & 0xffffu);
    wr32(gpu.pwrap + PWRAP_CMD, (1u << 29) | reg);
    if (pwrap_wait_fsm(PWRAP_FSM_IDLE)) return -2;
    return 0;
}

static int pmic_set_rail(u32 con0_reg, u32 elr_reg, u32 uv, const char *name)
{
    if (uv < GPU_UV_MIN) return -1;
    u32 selector = (uv - GPU_UV_MIN) / GPU_UV_STEP;
    if (selector > 0x7fu) return -2;

    u32 elr = 0, con = 0;
    int rc = pwrap_read16(elr_reg, &elr);
    if (rc) {
        shim_logf("GPU: %s voltage read failed (%d)", name, (u64)(-rc));
        return -10 + rc;
    }
    rc = pwrap_write16(elr_reg, (elr & ~0x7fu) | selector);
    if (rc) {
        shim_logf("GPU: %s voltage write failed (%d)", name, (u64)(-rc));
        return -20 + rc;
    }
    udelay(50);

    rc = pwrap_read16(con0_reg, &con);
    if (rc) {
        shim_logf("GPU: %s enable read failed (%d)", name, (u64)(-rc));
        return -30 + rc;
    }
    rc = pwrap_write16(con0_reg, con | 1u);
    if (rc) {
        shim_logf("GPU: %s enable write failed (%d)", name, (u64)(-rc));
        return -40 + rc;
    }
    udelay(200);

    u32 check = 0, status = 0;
    (void)pwrap_read16(elr_reg, &check);
    (void)pwrap_read16(con0_reg, &check);
    (void)pwrap_read16(con0_reg == MT6358_BUCK_VGPU_CON0 ?
                       MT6358_BUCK_VGPU_DBG1 : MT6358_LDO_VSRAM_GPU_DBG1, &status);
    shim_logf("GPU: %s %d uV sel=%d con=%x status=%x",
              name, (u64)uv, (u64)selector, (u64)check, (u64)status);
    return 0;
}

static int mtcmos_power_on(u32 con_reg, u32 status_mask, const char *name)
{
    u32 con = rd32(gpu.sleep + con_reg);
    wr32(gpu.sleep + con_reg, con | PWR_ON);
    con = rd32(gpu.sleep + con_reg);
    wr32(gpu.sleep + con_reg, con | PWR_ON_2ND);

    int rc = mtcmos_wait(status_mask);
    if (rc) {
        shim_logf("GPU: %s power status timeout (CON=%x STA=%x/%x)", name,
                  (u64)rd32(gpu.sleep + con_reg),
                  (u64)rd32(gpu.sleep + PWR_STATUS),
                  (u64)rd32(gpu.sleep + PWR_STATUS_2ND));
        return -1;
    }
    udelay(100);

    con = rd32(gpu.sleep + con_reg);
    wr32(gpu.sleep + con_reg, con & ~PWR_CLK_DIS);
    con = rd32(gpu.sleep + con_reg);
    wr32(gpu.sleep + con_reg, con & ~PWR_ISO);
    con = rd32(gpu.sleep + con_reg);
    wr32(gpu.sleep + con_reg, con | PWR_RST_B);
    con = rd32(gpu.sleep + con_reg);
    wr32(gpu.sleep + con_reg, con & ~SRAM_PDN);

    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        if (!(rd32(gpu.sleep + con_reg) & SRAM_PDN_ACK)) break;
        udelay(TIMEOUT_US);
    }
    shim_logf("GPU: %s on CON=%x STA=%x/%x", name,
              (u64)rd32(gpu.sleep + con_reg),
              (u64)rd32(gpu.sleep + PWR_STATUS),
              (u64)rd32(gpu.sleep + PWR_STATUS_2ND));
    return 0;
}

static void mfg1_clear_protection(void)
{
    wr32(gpu.infracfg_ao + INFRA_TOPAXI_PROTECTEN_2_CLR, PROT_STEP2_1_MASK);
    wr32(gpu.infracfg_ao + INFRA_TOPAXI_PROTECTEN_CLR, PROT_STEP2_0_MASK);
    wr32(gpu.infracfg_ao + INFRA_TOPAXI_PROTECTEN_2_CLR, PROT_STEP1_1_MASK);
    wr32(gpu.infracfg_ao + INFRA_TOPAXI_PROTECTEN_1_CLR, PROT_STEP1_0_MASK);
    shim_logf("GPU: mfg1 protection clear STA=%x/%x/%x",
              (u64)rd32(gpu.infracfg_ao + INFRA_TOPAXI_PROTECTSTA1),
              (u64)rd32(gpu.infracfg_ao + INFRA_TOPAXI_PROTECTSTA1_1),
              (u64)rd32(gpu.infracfg_ao + INFRA_TOPAXI_PROTECTSTA1_2));
}

/*
 * MediaTek routes GPU traffic through the "ACP" (Accelerator Coherency Port)
 * by default.  The ACP path is experimental and broken, so GPU memory traffic
 * comes back incoherent and the job manager faults with DATA_INVALID_FAULT
 * ("data received is not within spec") on every job, even a null job.
 *
 * The downstream MT6789 gpufreq driver (__gpufreq_init_acp) and the MT8192
 * ChromeOS kbase fix both set INFRA_MFG_SLAVE_GALS_CTRL bit 9 to disable it.
 * Same register (infracfg_ao + 0x290) and bit on MT6789.
 */
static void gpu_disable_acp(void)
{
    u32 val = rd32(gpu.infracfg_ao + INFRA_MFG_SLAVE_GALS_CTRL);
    wr32(gpu.infracfg_ao + INFRA_MFG_SLAVE_GALS_CTRL,
         val | (1u << DIS_MFG2ACP_BIT));
    shim_logf("GPU: ACP disabled INFRA_CTL=%x",
              (u64)rd32(gpu.infracfg_ao + INFRA_MFG_SLAVE_GALS_CTRL));
}

static int mfg_ref_clock_on(void)
{
    /*
     * MediaTek topckgen muxes are not written through the state register:
     * CLK_CFG_4 (0x50) reflects the current selection, while changes go to
     * the write-1-to-clear / write-1-to-set pair at +0x58 / +0x54, followed
     * by the update bit.  Match clk-mt6789.c MUX_GATE_CLR_SET_UPD.
     *   mfg_ref_sel = index 0 (tck_26m_mx9), pdn bit23 cleared (ungated).
     */
    wr32(gpu.topckgen + TOPCK_CLK_CFG_4_CLR,
         (0x3u << TOPCK_MFG_REF_SHIFT) | TOPCK_MFG_REF_GATE);
    wr32(gpu.topckgen + TOPCK_CLK_CFG_4_SET, 0u);
    wr32(gpu.topckgen + TOPCK_CLK_CFG_UPDATE, TOPCK_MFG_UPDATE);
    udelay(20);

    u32 cfg = rd32(gpu.topckgen + TOPCK_CLK_CFG_4);
    u32 ref = (cfg >> TOPCK_MFG_REF_SHIFT) & 0x3u;
    shim_logf("GPU: mfg_ref_sel=%d CFG4=%x", (u64)ref, (u64)cfg);
    if ((cfg & TOPCK_MFG_REF_GATE) || (ref != 0u)) return -1;
    return 0;
}

static int mfg_pll_on(void)
{
    u32 con3 = rd32(gpu.apmixed + MFGPLL_CON3);
    wr32(gpu.apmixed + MFGPLL_CON3, con3 | 1u);
    udelay(10);
    con3 = rd32(gpu.apmixed + MFGPLL_CON3);
    wr32(gpu.apmixed + MFGPLL_CON3, con3 & ~2u);
    udelay(10);

    u32 con0 = rd32(gpu.apmixed + MFGPLL_CON0);
    wr32(gpu.apmixed + MFGPLL_CON0, con0 | 1u);
    udelay(20);

    u64 pcw = (((GPU_CLOCK_KHZ / 100u) * (1u << GPU_PLL_POSDIV)) << 14) / 26u;
    pcw = (pcw + 5u) / 10u;
    wr32(gpu.apmixed + MFGPLL_CON1,
         MFGPLL_PCW_CHG | (GPU_PLL_POSDIV << MFGPLL_POSDIV_SHIFT) | (u32)pcw);
    udelay(50);

    con0 = rd32(gpu.apmixed + MFGPLL_CON0);
    u32 con1 = rd32(gpu.apmixed + MFGPLL_CON1);
    con3 = rd32(gpu.apmixed + MFGPLL_CON3);
    shim_logf("GPU: mfgpll %d kHz PCW=%x CON0=%x CON1=%x CON3=%x",
              (u64)GPU_CLOCK_KHZ, pcw, (u64)con0, (u64)con1, (u64)con3);
    return 0;
}

static void external_clock_gates_on(void)
{
    u32 val = rd32(gpu.mfg_top + 0x20u);
    wr32(gpu.mfg_top + 0x20u, val | (1u << 22) | (1u << 23) | (1u << 24) | (1u << 25));

    val = rd32(gpu.mfg_top + 0xb0u);
    wr32(gpu.mfg_top + 0xb0u, val & ~((1u << 10) | (1u << 9)));

    val = rd32(gpu.mfg_top + 0xb4u);
    wr32(gpu.mfg_top + 0xb4u, val | (1u << 4));

    val = rd32(gpu.mfg_top + 0xb0u);
    wr32(gpu.mfg_top + 0xb0u, (val | (1u << 19)) & ~(1u << 8));

    val = rd32(gpu.mfg_top + 0x24u);
    wr32(gpu.mfg_top + 0x24u, val | 1u);

    val = rd32(gpu.mfg_top + 0xf60u);
    wr32(gpu.mfg_top + 0xf60u, val | 1u);
}

static int mfg_main_clock_on(void)
{
    if (mfg_pll_on()) return -1;

    /*
     * mfg_pll_sel is a width-1 mux at bit 18 with no update bit
     * (INV_OFS/INV_BIT).  Use the clr/set pair: index 1 = mfgpll_ck.
     */
    wr32(gpu.topckgen + TOPCK_CLK_CFG_4_CLR, TOPCK_MFG_PLL_SEL);
    wr32(gpu.topckgen + TOPCK_CLK_CFG_4_SET, TOPCK_MFG_PLL_SEL);
    udelay(10);
    if (!(rd32(gpu.topckgen + TOPCK_CLK_CFG_4) & TOPCK_MFG_PLL_SEL)) {
        shim_logf("GPU: mfg_pll_sel did not latch (%x)",
                  (u64)rd32(gpu.topckgen + TOPCK_CLK_CFG_4));
        return -2;
    }

    /*
     * mfgcfg_bg3d is a setclr gate (set +0x4, clr +0x8, sta +0x0, bit 0).
     * Like every MediaTek setclr gate it is *enabled* by writing the clear
     * register, and "enabled" reads back as the status bit being 0.
     */
    u32 bg3d_before = rd32(gpu.mfg_top + MFGCFG_BG3D_STA);
    wr32(gpu.mfg_top + MFGCFG_BG3D_CLR, MFGCFG_BG3D_BIT);
    if (wait_for(gpu.mfg_top + MFGCFG_BG3D_STA, MFGCFG_BG3D_BIT, 0u)) {
        shim_logf("GPU: mfgcfg BG3D gate did not open (before=%x after=%x)",
                  (u64)bg3d_before, (u64)rd32(gpu.mfg_top + MFGCFG_BG3D_STA));
        return -3;
    }

    external_clock_gates_on();
    shim_logf("GPU: main clock on CFG4=%x MFG_STATUS=%x",
              (u64)rd32(gpu.topckgen + TOPCK_CLK_CFG_4),
              (u64)rd32(gpu.mfg_top + 0x00u));
    return 0;
}

static int gpu_soft_reset(void)
{
    wr32(gpu.base + GPU_INT_MASK, 0);
    wr32(gpu.base + GPU_INT_CLEAR, GPU_IRQ_RESET_COMPLETED);
    wr32(gpu.base + GPU_CMD, GPU_CMD_SOFT_RESET);
    int rc = wait_for(gpu.base + GPU_INT_RAWSTAT, GPU_IRQ_RESET_COMPLETED,
                      GPU_IRQ_RESET_COMPLETED);
    if (rc) {
        shim_logf("GPU: soft reset timeout, trying hard reset");
        wr32(gpu.base + GPU_CMD, GPU_CMD_HARD_RESET);
        rc = wait_for(gpu.base + GPU_INT_RAWSTAT, GPU_IRQ_RESET_COMPLETED,
                      GPU_IRQ_RESET_COMPLETED);
        if (rc) {
            shim_logf("GPU: hard reset timeout (RAWSTAT=%x STATUS=%x)",
                      (u64)rd32(gpu.base + GPU_INT_RAWSTAT),
                      (u64)rd32(gpu.base + GPU_STATUS));
            return -1;
        }
    }
    wr32(gpu.base + GPU_INT_CLEAR, 0xffffffffu);
    wr32(gpu.base + GPU_INT_MASK, 0);
    shim_logf("GPU: reset complete RAWSTAT=%x STATUS=%x",
              (u64)rd32(gpu.base + GPU_INT_RAWSTAT),
              (u64)rd32(gpu.base + GPU_STATUS));
    return 0;
}

static void gpu_read_features(void)
{
    u32 gpu_id = rd32(gpu.base + GPU_ID);
    gpu.gpu_id = gpu_id >> 16;
    gpu.revision = gpu_id & 0xffffu;
    gpu.l2_present = rd32(gpu.base + GPU_L2_PRESENT_LO);
    gpu.shader_present = rd32(gpu.base + GPU_SHADER_PRESENT_LO);
    gpu.tiler_present = rd32(gpu.base + GPU_TILER_PRESENT_LO);
    gpu.as_present = rd32(gpu.base + GPU_AS_PRESENT);
    gpu.js_present = rd32(gpu.base + GPU_JS_PRESENT);
    gpu.mmu_features = rd32(gpu.base + GPU_MMU_FEATURES);
    gpu.mem_features = rd32(gpu.base + GPU_MEM_FEATURES);
    gpu.thread_features = rd32(gpu.base + GPU_THREAD_FEATURES);
    gpu.coherency_features = rd32(gpu.base + GPU_COHERENCY_FEATURES);
    shim_logf("GPU: TILER_FEATURES=%x (bin log2=%x max_levels=%x)",
              (u64)rd32(gpu.base + GPU_TILER_FEATURES),
              (u64)(rd32(gpu.base + GPU_TILER_FEATURES) & 0x1fu),
              (u64)((rd32(gpu.base + GPU_TILER_FEATURES) >> 8) & 0xfu));
    gpu.max_threads = rd32(gpu.base + GPU_THREAD_MAX_THREADS);
    gpu.max_workgroup = rd32(gpu.base + GPU_THREAD_MAX_WORKGROUP_SIZE);
    gpu.max_barrier = rd32(gpu.base + GPU_THREAD_MAX_BARRIER_SIZE);

    shim_logf("GPU: ID=%x model=%x rev=%x", (u64)gpu_id,
              (u64)gpu.gpu_id, (u64)gpu.revision);
    shim_logf("GPU: L2=%x SHADER=%x TILER=%x STACK=%x",
              (u64)gpu.l2_present, (u64)gpu.shader_present,
              (u64)gpu.tiler_present,
              (u64)rd32(gpu.base + GPU_STACK_PRESENT_LO));
    shim_logf("GPU: AS=%x JS=%x MMU=%x MEM=%x",
              (u64)gpu.as_present, (u64)gpu.js_present,
              (u64)gpu.mmu_features, (u64)gpu.mem_features);
    shim_logf("GPU: threads=%d wg=%d barrier=%d feat=%x coh=%x",
              (u64)gpu.max_threads, (u64)gpu.max_workgroup,
              (u64)gpu.max_barrier, (u64)gpu.thread_features,
              (u64)gpu.coherency_features);
    shim_logf("GPU: L2_FEAT=%x CORE_FEAT=%x TILER_FEAT=%x AFBC=%x",
              (u64)rd32(gpu.base + GPU_L2_FEATURES),
              (u64)rd32(gpu.base + GPU_CORE_FEATURES),
              (u64)rd32(gpu.base + GPU_TILER_FEATURES),
              (u64)rd32(gpu.base + GPU_AFBC_FEATURES));
    shim_logf("GPU: texture=%x,%x,%x,%x JS_FEAT=%x,%x,%x,%x",
              (u64)rd32(gpu.base + GPU_TEXTURE_FEATURES(0)),
              (u64)rd32(gpu.base + GPU_TEXTURE_FEATURES(1)),
              (u64)rd32(gpu.base + GPU_TEXTURE_FEATURES(2)),
              (u64)rd32(gpu.base + GPU_TEXTURE_FEATURES(3)),
              (u64)rd32(gpu.base + GPU_JS_FEATURES(0)),
              (u64)rd32(gpu.base + GPU_JS_FEATURES(1)),
              (u64)rd32(gpu.base + GPU_JS_FEATURES(2)),
              (u64)rd32(gpu.base + GPU_JS_FEATURES(3)));
    shim_logf("GPU: TLS_ALLOC=%x", (u64)rd32(gpu.base + GPU_THREAD_TLS_ALLOC));
}

static void gpu_apply_g57_quirks(void)
{
    /*
     * Kernel panfrost_model_cmp() folds the arch revision nibble away:
     * when (id & 0xf000) is set it compares (id & 0xf00f).  MT6789 reports
     * 0x9093, which therefore matches the 0x9003 G57 entry, so apply the
     * same G57 quirks (SC_VAR_ALGORITHM + default IDVS group size).
     */
    u32 model = gpu.gpu_id;
    if (model & 0xf000u) model &= 0xf00fu;

    if ((model == 0x9001u) || (model == 0x9003u)) {
        u32 shader = rd32(gpu.base + GPU_SHADER_CONFIG);
        wr32(gpu.base + GPU_SHADER_CONFIG, SC_VAR_ALGORITHM);
        shim_logf("GPU: SHADER_CONFIG %x -> %x", (u64)shader,
                  (u64)rd32(gpu.base + GPU_SHADER_CONFIG));

        u32 jm = rd32(gpu.base + GPU_JM_CONFIG);
        wr32(gpu.base + GPU_JM_CONFIG, JM_DEFAULT_IDVS_GROUP_SIZE);
        shim_logf("GPU: JM_CONFIG %x -> %x", (u64)jm,
                  (u64)rd32(gpu.base + GPU_JM_CONFIG));
    }
}

static int gpu_power_units_on(void)
{
    if (!gpu.l2_present || !gpu.shader_present || !gpu.tiler_present) {
        shim_logf("GPU: impossible present map L2=%x SHADER=%x TILER=%x",
                  (u64)gpu.l2_present, (u64)gpu.shader_present,
                  (u64)gpu.tiler_present);
        return -1;
    }

    wr32(gpu.base + L2_PWRON_LO, gpu.l2_present);
    if (wait_for(gpu.base + L2_READY_LO, gpu.l2_present, gpu.l2_present)) {
        shim_logf("GPU: L2 power timeout READY=%x",
                  (u64)rd32(gpu.base + L2_READY_LO));
        return -2;
    }

    wr32(gpu.base + SHADER_PWRON_LO, gpu.shader_present);
    if (wait_for(gpu.base + SHADER_READY_LO, gpu.shader_present,
                 gpu.shader_present)) {
        shim_logf("GPU: shader power timeout READY=%x",
                  (u64)rd32(gpu.base + SHADER_READY_LO));
        return -3;
    }

    wr32(gpu.base + TILER_PWRON_LO, gpu.tiler_present);
    if (wait_for(gpu.base + TILER_READY_LO, gpu.tiler_present,
                 gpu.tiler_present)) {
        shim_logf("GPU: tiler power timeout READY=%x",
                  (u64)rd32(gpu.base + TILER_READY_LO));
        return -4;
    }

    shim_logf("GPU: ready L2=%x SHADER=%x TILER=%x",
              (u64)rd32(gpu.base + L2_READY_LO),
              (u64)rd32(gpu.base + SHADER_READY_LO),
              (u64)rd32(gpu.base + TILER_READY_LO));
    return 0;
}

#define MALI_BLOCK_2M 0x200000ull

static u64 page_table_desc(u64 pa)
{
    return (pa & ~0xfffu) | LPAE_TABLE_DESC;
}

/*
 * Mali LPAE encodes a leaf as a block descriptor at every level, including
 * the last one (upstream io-pgtable: iopte_leaf() returns BLOCK for
 * ARM_MALI_LPAE regardless of level).  A level-2 descriptor therefore maps a
 * naturally aligned 2 MiB block, which is enough to cover the whole shim
 * image and any static GPU buffer placed in it.
 */
static u64 page_block_desc(u64 pa, int writable)
{
    u64 flags = LPAE_LEAF_DESC | LPAE_SH_OS | LPAE_HAP_READ;
    if (writable) flags |= LPAE_HAP_WRITE;
    return (pa & ~(MALI_BLOCK_2M - 1u)) | flags;
}

/*
 * The CPU is entered from the bootloader with translation off, but the data
 * cache state is not guaranteed.  Clean+invalidate every line of a buffer the
 * GPU is about to read/write through its MMU so the copies in DRAM and in the
 * CPU caches agree.  Harmless (a no-op) when the caches are already off.
 */
static void cache_clean_invalidate(u64 addr, u64 size)
{
    const u64 line = 64u;
    u64 start = addr & ~(line - 1u);
    u64 end = (addr + size + line - 1u) & ~(line - 1u);

    for (u64 p = start; p < end; p += line)
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
}

static void mmu_clear(void)
{
    for (u32 i = 0; i < 4u; i++)
        for (u32 j = 0; j < 512u; j++) page_tables[i][j] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Identity-map one naturally aligned 2 MiB block (IOVA == physical). */
static void mmu_map_2m(u64 pa, int writable)
{
    u64 base = pa & ~(MALI_BLOCK_2M - 1u);
    u32 pgd_index = (u32)((base >> 39) & 0x1ffu);
    u32 pud_index = (u32)((base >> 30) & 0x1ffu);
    u32 pmd_index = (u32)((base >> 21) & 0x1ffu);

    page_tables[0][pgd_index] = page_table_desc((u64)page_tables[1]);
    page_tables[1][pud_index] = page_table_desc((u64)page_tables[2]);
    page_tables[2][pmd_index] = page_block_desc(base, writable);
}

static void mmu_map_range(u64 start, u64 end, int writable)
{
    for (u64 pa = start & ~(MALI_BLOCK_2M - 1u); pa < end; pa += MALI_BLOCK_2M)
        mmu_map_2m(pa, writable);
    __asm__ volatile("dsb sy" ::: "memory");
}

static int mmu_wait_ready(void)
{
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        if (!(rd32(gpu.base + AS_STATUS(0)) & AS_STATUS_AS_ACTIVE)) return 0;
        udelay(10);
    }
    return -1;
}

static int mmu_command(u32 command)
{
    if (mmu_wait_ready()) return -1;
    wr32(gpu.base + AS_COMMAND(0), command);
    return mmu_wait_ready();
}

static int mmu_configure_as0(u64 pgd)
{
    wr32(gpu.base + MMU_INT_MASK, 0);
    wr32(gpu.base + MMU_INT_CLEAR, 0xffffffffu);

    if (mmu_wait_ready()) return -3;

    /* Lock and flush the whole address space before programming the table,
     * matching Panfrost's mmu_hw_do_operation_locked(..., 0, ~0ULL,
     * AS_COMMAND_FLUSH_MEM): region_width for a full 64-bit range is 63. */
    wr32(gpu.base + AS_LOCKADDR_LO(0), 63u);
    wr32(gpu.base + AS_LOCKADDR_HI(0), 0);
    if (mmu_command(AS_COMMAND_LOCK)) return -4;
    if (mmu_command(AS_COMMAND_FLUSH_MEM)) return -5;

    u64 transtab = pgd | AS_TRANSTAB_MODE_TABLE | AS_TRANSTAB_READ_INNER;
    wr32(gpu.base + AS_TRANSTAB_LO(0), (u32)transtab);
    wr32(gpu.base + AS_TRANSTAB_HI(0), (u32)(transtab >> 32));
    wr32(gpu.base + AS_MEMATTR_LO(0), MALI_MEMATTR & 0xffffffffu);
    wr32(gpu.base + AS_MEMATTR_HI(0), (u32)((u64)MALI_MEMATTR >> 32));
    if (mmu_command(AS_COMMAND_UPDATE)) return -6;

    u32 tt_lo = rd32(gpu.base + AS_TRANSTAB_LO(0));
    u32 tt_hi = rd32(gpu.base + AS_TRANSTAB_HI(0));
    u32 status = rd32(gpu.base + AS_STATUS(0));
    shim_logf("GPU: MMU AS0 TT=%x%x STATUS=%x MEMATTR=%x",
              (u64)tt_hi, (u64)tt_lo, (u64)status,
              (u64)rd32(gpu.base + AS_MEMATTR_LO(0)));

    if (((((u64)tt_hi << 32) | tt_lo) & ~0xfffu) != (pgd & ~0xfffu)) return -1;
    if (status & AS_STATUS_AS_ACTIVE) return -2;
    return 0;
}

extern char _start[], _end[];

static int mmu_init(void)
{
    u64 image_base = (u64)_start;
    u64 image_size = (u64)(_end - _start);

    mmu_clear();
    mmu_map_range(image_base, image_base + image_size, 1);
    mmu_map_range(FB_TEST_BASE, FB_TEST_BASE + FB_TEST_BYTES, 1);
#if PANEL_DEMO
    mmu_map_range(PANEL_FB_BASE, PANEL_FB_BASE + PANEL_BYTES, 1);
#endif
    mmu_map_range(TILER_HEAP_BASE, TILER_HEAP_BASE + 0x08000000UL, 1);
    cache_clean_invalidate((u64)page_tables[0], sizeof(page_tables));

    shim_logf("GPU: page tables PGD=%x PUD=%x PMD=%x PTE=%x scratch=%x",
              (u64)page_tables[0], (u64)page_tables[1],
              (u64)page_tables[2], (u64)page_tables[3],
              (u64)gpu_scratch);
    shim_logf("GPU: PTE PGD0=%w PUD1=%w PMD0=%w",
              page_tables[0][0], page_tables[1][1], page_tables[2][0]);
    shim_logf("GPU: MMU identity image %x..%x (%d KiB)",
              image_base, image_base + image_size,
              (u64)(image_size / 1024u));

    int rc = mmu_configure_as0((u64)page_tables[0]);
    if (rc) {
        shim_logf("GPU: MMU AS0 setup failed rc=%d", (u64)(-rc));
        return rc;
    }
    shim_logf("GPU: MMU AS0 ready (identity 2 MiB blocks)");
    return 0;
}

/* ---- job scheduler experiment battery ---------------------------------- */

#define JOB_INT_RAWSTAT          0x1000u
#define JOB_INT_CLEAR            0x1004u
#define JOB_INT_MASK             0x1008u
#define JS_BASE                  0x1800u
#define JS_SLOT_STRIDE           0x80u
#define JS_HEAD_LO(js)           (JS_BASE + (js) * JS_SLOT_STRIDE + 0x00u)
#define JS_TAIL_LO(js)           (JS_BASE + (js) * JS_SLOT_STRIDE + 0x08u)
#define JS_CONFIG(js)            (JS_BASE + (js) * JS_SLOT_STRIDE + 0x18u)
#define JS_COMMAND(js)           (JS_BASE + (js) * JS_SLOT_STRIDE + 0x20u)
#define JS_STATUS(js)            (JS_BASE + (js) * JS_SLOT_STRIDE + 0x24u)
#define JS_HEAD_NEXT_LO(js)      (JS_BASE + (js) * JS_SLOT_STRIDE + 0x40u)
#define JS_HEAD_NEXT_HI(js)      (JS_BASE + (js) * JS_SLOT_STRIDE + 0x44u)
#define JS_AFFINITY_NEXT_LO(js)  (JS_BASE + (js) * JS_SLOT_STRIDE + 0x50u)
#define JS_AFFINITY_NEXT_HI(js)  (JS_BASE + (js) * JS_SLOT_STRIDE + 0x54u)
#define JS_CONFIG_NEXT(js)       (JS_BASE + (js) * JS_SLOT_STRIDE + 0x58u)
#define JS_COMMAND_NEXT(js)      (JS_BASE + (js) * JS_SLOT_STRIDE + 0x60u)
#define JS_FLUSH_ID_NEXT(js)     (JS_BASE + (js) * JS_SLOT_STRIDE + 0x70u)

#define JS_COMMAND_NOP           0x00u
#define JS_COMMAND_START         0x01u
#define JS_COMMAND_HARD_STOP     0x03u

#define JS_CONFIG_START_MMU      (1u << 10)
#define JS_CONFIG_FLUSH_RED      (1u << 14)
/* priority 8, clean+invalidate at both ends of the job chain */
#define JS_CONFIG_PRI_8          (8u << 16)
#define JS_CONFIG_FLUSH_BOTH     0x00003300u
#define JS_CONFIG_BASE           (JS_CONFIG_PRI_8 | JS_CONFIG_FLUSH_BOTH)

#define JOB_TYPE_NULL            1u
#define JOB_TYPE_WRITE_VALUE     2u
#define JOB_TYPE_CACHE_FLUSH     3u

#define WRITE_VALUE_ZERO         3u
#define WRITE_VALUE_IMM32        6u
#define WRITE_VALUE_IMM64        7u

/*
 * Valhall job descriptors are 128-byte aligned.  The 32-byte header is
 * followed by a 32-byte payload interpreted per job type (genxml v9 "Job
 * Header", "Write Value Job", "Cache Flush Job").
 */
struct job_blob {
    volatile u32 header[8];
    volatile u32 payload[8];
} __attribute__((aligned(128)));

static struct job_blob job;
static volatile u64 wv_target;

struct job_case {
    /* Inline storage: a const char * in .rodata would stay a link-time
     * offset (no runtime relocation), so %s printed an empty string. */
    char name[12];
    u32 type;
    u32 js;
    u32 index;
    u32 barrier;
    u32 cfg;          /* complete JS_CONFIG_NEXT value */
    u32 affinity;     /* 0 => gpu.shader_present */
    u32 wv_type;
    u32 flush0;
    u32 flush1;
    int wv;
};

struct job_result {
    int done;
    int err;
    u32 rawstat;
    u32 js_status;
    u32 mmu_rawstat;
    u32 fault_status;
    u32 fault_hi;
    u32 fault_lo;
    u64 readback;
};

static void job_zero(void)
{
    for (u32 i = 0; i < ARRAY_SIZE(job.header); i++) job.header[i] = 0;
    for (u32 i = 0; i < ARRAY_SIZE(job.payload); i++) job.payload[i] = 0;
}

static void job_set_header(u32 type, u32 index, u32 barrier)
{
    job.header[4] = ((type & 0x7fu) << 1) |
                    ((barrier & 1u) << 8) |
                    ((index & 0xffffu) << 16);
}

/* genxml v9 "Write Value Job Payload": address @0, type @8, immediate @16. */
static void job_set_write_value(u64 address, u32 type, u64 value)
{
    job.payload[0] = (u32)address;
    job.payload[1] = (u32)(address >> 32);
    job.payload[2] = type & 0x7u;
    job.payload[3] = 0;
    job.payload[4] = (u32)value;
    job.payload[5] = (u32)(value >> 32);
    job.payload[6] = 0;
    job.payload[7] = 0;
}

/* A job fault can leave the slot wedged, so restart cleanly between cases. */
static int gpu_reset_for_test(void)
{
    int rc = gpu_soft_reset();
    if (rc) return rc;
    gpu_apply_g57_quirks();
    rc = gpu_power_units_on();
    if (rc) return rc;
    return mmu_configure_as0((u64)page_tables[0]);
}

static void gpu_run_case(const struct job_case *c, struct job_result *r)
{
    r->done = 0;
    r->err = 0;
    r->rawstat = 0;
    r->js_status = 0;
    r->mmu_rawstat = 0;
    r->fault_status = 0;
    r->fault_hi = 0;
    r->fault_lo = 0;
    r->readback = 0;

    if (gpu_reset_for_test()) {
        r->err = 1;
        r->js_status = 0xdead;
        return;
    }

    job_zero();
    job_set_header(c->type, c->index, c->barrier);
    if (c->wv)
        job_set_write_value((u64)&wv_target, c->wv_type,
                            0xa5a5a5a55a5a5a5aull);
    else if (c->type == JOB_TYPE_CACHE_FLUSH) {
        job.payload[0] = c->flush0;
        job.payload[1] = c->flush1;
    }
    wv_target = 0x1111222233334444ull;
    cache_clean_invalidate((u64)&job, sizeof(job));
    cache_clean_invalidate((u64)&wv_target, sizeof(wv_target));

    u32 affinity = c->affinity ? c->affinity : gpu.shader_present;

    wr32(gpu.base + JOB_INT_MASK, 0);
    wr32(gpu.base + JOB_INT_CLEAR, 0xffffffffu);
    wr32(gpu.base + MMU_INT_CLEAR, 0xffffffffu);

    wr32(gpu.base + JS_HEAD_NEXT_LO(c->js), (u32)(u64)&job);
    wr32(gpu.base + JS_HEAD_NEXT_HI(c->js), (u32)((u64)&job >> 32));
    wr32(gpu.base + JS_AFFINITY_NEXT_LO(c->js), affinity);
    wr32(gpu.base + JS_AFFINITY_NEXT_HI(c->js), 0);
    wr32(gpu.base + JS_CONFIG_NEXT(c->js), c->cfg);
    if (c->cfg & JS_CONFIG_FLUSH_RED)
        wr32(gpu.base + JS_FLUSH_ID_NEXT(c->js), 0);
    wr32(gpu.base + JS_COMMAND_NEXT(c->js), JS_COMMAND_START);

    u32 status = 0;
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        status = rd32(gpu.base + JOB_INT_RAWSTAT);
        if (status & ((1u << c->js) | (1u << (16u + c->js)))) break;
        udelay(TIMEOUT_US);
    }
    r->rawstat = status;
    r->done = (status >> c->js) & 1u;
    r->err = (status >> (16u + c->js)) & 1u;
    r->js_status = rd32(gpu.base + JS_STATUS(c->js));
    r->mmu_rawstat = rd32(gpu.base + MMU_INT_RAWSTAT);
    if (r->mmu_rawstat) {
        r->fault_status = rd32(gpu.base + AS_FAULTSTATUS(0));
        r->fault_hi = rd32(gpu.base + AS_FAULTADDRESS_HI(0));
        r->fault_lo = rd32(gpu.base + AS_FAULTADDRESS_LO(0));
    }
    wr32(gpu.base + JOB_INT_CLEAR, status);
    wr32(gpu.base + MMU_INT_CLEAR, 0xffffffffu);
    cache_clean_invalidate((u64)&wv_target, sizeof(wv_target));
    r->readback = wv_target;
}

/*
 * First 3D-pipeline job: a fragment job with no geometry.  The tiler heap is
 * empty, so no polygon is rasterised; the render target is still cleared from
 * the descriptor's clear colour and written back to memory.  This exercises
 * the fragment job, the framebuffer descriptor, the render-target descriptor
 * and a linear BGRA8 target - everything the tiler+shader triangle needs.
 */
static void gpu_fragment_clear(void)
{
    u32 *const frag = (u32 *)((u8 *)gpu_scratch + DESC_FRAG);
    u32 *const fbd = (u32 *)((u8 *)gpu_scratch + DESC_FBD);
    u32 *const rt = (u32 *)((u8 *)gpu_scratch + DESC_RT);
    u32 *const heap = (u32 *)((u8 *)gpu_scratch + DESC_HEAP);
    u32 *const tctx = (u32 *)((u8 *)gpu_scratch + DESC_TCTX);
    const u64 frag_a = (u64)frag;
    const u64 fbd_a = (u64)fbd | 1u;   /* bit 0: FBD present */
    const u64 heap_a = (u64)heap;
    const u64 tctx_a = (u64)tctx;

    if (gpu_reset_for_test()) {
        shim_logf("GPU: FBCLEAR reset failed");
        return;
    }

    for (u32 i = 0; i < 16u; i++) frag[i] = 0;
    for (u32 i = 0; i < 32u; i++) fbd[i] = 0;
    for (u32 i = 0; i < 16u; i++) rt[i] = 0;
    for (u32 i = 0; i < 8u; i++) heap[i] = 0;
    for (u32 i = 0; i < 48u; i++) tctx[i] = 0;

    /* Fragment job header + payload (genxml v9 "Fragment Job"). */
    frag[4] = (9u << 1) | (1u << 16);                 /* type 9, index 1 */
    frag[8] = 0;                                      /* bound min 0,0 */
    frag[9] = (FB_TEST_TILES_X - 1u) |
              ((FB_TEST_TILES_Y - 1u) << 16);         /* bound max, tiles */
    frag[10] = (u32)fbd_a;
    frag[11] = (u32)(fbd_a >> 32);

    /* Tiler heap: empty (bottom == base), 2 MiB chunk. */
    heap[0] = 9u | (2u << 4) | (3u << 8);             /* Buffer/tiler/2M */
    heap[1] = TILER_HEAP_SIZE;
    heap[2] = (u32)TILER_HEAP_BASE;
    heap[3] = (u32)(TILER_HEAP_BASE >> 32);
    heap[4] = (u32)TILER_HEAP_BASE;
    heap[5] = (u32)(TILER_HEAP_BASE >> 32);
    heap[6] = (u32)(TILER_HEAP_BASE + TILER_HEAP_SIZE);
    heap[7] = (u32)((TILER_HEAP_BASE + TILER_HEAP_SIZE) >> 32);

    /* Tiler context: all hierarchy levels, 512x512, heap descriptor. */
    tctx[2] = 0xffu;
    tctx[3] = (FB_TEST_W - 1u) | ((FB_TEST_H - 1u) << 16);
    tctx[6] = (u32)heap_a;
    tctx[7] = (u32)(heap_a >> 32);

    /* Framebuffer descriptor parameters (128 B). */
    fbd[8] = (FB_TEST_W - 1u) | ((FB_TEST_H - 1u) << 16);
    fbd[9] = 0;                                       /* bound min 0,0 */
    fbd[10] = (FB_TEST_W - 1u) | ((FB_TEST_H - 1u) << 16);
    /* tile 16x16 (log2 4), tie-break 2, 1 sample, 1 RT, 1 KiB tile buffer. */
    fbd[11] = (4u << 9) | (2u << 6) | (1u << 15) | (1u << 24);
    fbd[12] = 1u << 16;                               /* Z internal D24 */
    fbd[14] = (u32)tctx_a;
    fbd[15] = (u32)(tctx_a >> 32);

    /* Render target: linear RGBA8, BGRA byte order, clear colour, writeback. */
    rt[0] = 1u << 26;                                 /* internal RGBA8 */
    rt[1] = 1u | (19u << 3) | (2u << 8) | (1u << 15) | (0x60au << 16) |
            (1u << 31);                               /* clean tile write */
    rt[8] = (u32)FB_TEST_BASE;
    rt[9] = (u32)(FB_TEST_BASE >> 32);
    rt[10] = FB_TEST_STRIDE;
    rt[11] = 0;
    rt[12] = FB_TEST_CLEAR;
    rt[13] = FB_TEST_CLEAR;
    rt[14] = FB_TEST_CLEAR;
    rt[15] = FB_TEST_CLEAR;

    /* Poison the first pixels so a missing writeback is obvious. */
    volatile u32 *fb = (volatile u32 *)FB_TEST_BASE;
    for (u32 i = 0; i < 16u; i++) fb[i] = 0xdeadbeefu;
    cache_clean_invalidate(FB_TEST_BASE, 64u);
    cache_clean_invalidate((u64)gpu_scratch, 0x400u);

    wr32(gpu.base + JOB_INT_MASK, 0);
    wr32(gpu.base + JOB_INT_CLEAR, 0xffffffffu);
    wr32(gpu.base + MMU_INT_CLEAR, 0xffffffffu);

    wr32(gpu.base + JS_HEAD_NEXT_LO(0), (u32)frag_a);
    wr32(gpu.base + JS_HEAD_NEXT_HI(0), (u32)(frag_a >> 32));
    wr32(gpu.base + JS_AFFINITY_NEXT_LO(0), gpu.shader_present);
    wr32(gpu.base + JS_AFFINITY_NEXT_HI(0), 0);
    wr32(gpu.base + JS_CONFIG_NEXT(0),
         JS_CONFIG_BASE | JS_CONFIG_START_MMU);
    wr32(gpu.base + JS_COMMAND_NEXT(0), JS_COMMAND_START);

    u32 status = 0;
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        status = rd32(gpu.base + JOB_INT_RAWSTAT);
        if (status & 1u) break;
        udelay(TIMEOUT_US);
    }
    wr32(gpu.base + JOB_INT_CLEAR, status);

    const u32 mmu = rd32(gpu.base + MMU_INT_RAWSTAT);
    shim_logf("GPU: FBCLEAR rawstat=%x js=%x mmu=%x", (u64)status,
              (u64)rd32(gpu.base + JS_STATUS(0)), (u64)mmu);
    if (mmu)
        shim_logf("GPU: FBCLEAR fault=%x addr=%x:%x",
                  (u64)rd32(gpu.base + AS_FAULTSTATUS(0)),
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_HI(0)),
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_LO(0)));

    __asm__ volatile("dsb sy" ::: "memory");
    const u32 p0 = fb[0];
    const u32 p1 = fb[1];
    const u32 pl = fb[FB_TEST_W * FB_TEST_H - 1u];
    shim_logf("GPU: FBCLEAR px %x %x %x want %x", (u64)p0, (u64)p1, (u64)pl,
              (u64)0xFF3366CCu);
    shim_logf("GPU: FBCLEAR %s",
              (p0 == 0xFF3366CCu && p1 == 0xFF3366CCu &&
               pl == 0xFF3366CCu) ? "PASS" : "FAIL");
}

/* JOB_INT_RAWSTAT bit pair for a slot (kingdom: MK_JS_MASK(j) = 0x10001 << j):
 * bit j = "job done", bit j+16 = "job error". */
static u32 job_int_mask(u32 slot)
{
    return (1u << slot) | (1u << (slot + 16u));
}

/* Submit one job on a JS slot and wait for the slot to complete.
 *
 * The slot is not cosmetic: the hardware advertises which job types each slot
 * accepts in GPU_JS_FEATURES(n), and the G57 reports
 *   slot 0 = 0x20e  (null, write value, cache flush, fragment)
 *   slot 1 = 0x1c9e (null, write value, cache flush, compute, tiler)
 *   slot 2 = 0x1e   (null, write value, cache flush, compute)
 * i.e. exactly panfrost's "JS0: fragment, JS1: vertex/tiler, JS2: compute".
 * An IDVS vertex job submitted to slot 0 is answered with
 * JS_STATUS=0x58 (DATA_INVALID_FAULT) no matter what it contains.
 */
static u32 gpu_submit_wait(u64 job_addr, u32 slot)
{
    wr32(gpu.base + JOB_INT_MASK, 0);
    wr32(gpu.base + JOB_INT_CLEAR, 0xffffffffu);
    wr32(gpu.base + MMU_INT_CLEAR, 0xffffffffu);

    wr32(gpu.base + JS_HEAD_NEXT_LO(slot), (u32)job_addr);
    wr32(gpu.base + JS_HEAD_NEXT_HI(slot), (u32)(job_addr >> 32));
    wr32(gpu.base + JS_AFFINITY_NEXT_LO(slot), gpu.shader_present);
    wr32(gpu.base + JS_AFFINITY_NEXT_HI(slot), 0);
    wr32(gpu.base + JS_CONFIG_NEXT(slot), JS_CONFIG_BASE | JS_CONFIG_START_MMU);
    wr32(gpu.base + JS_COMMAND_NEXT(slot), JS_COMMAND_START);

    u32 status = 0;
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        status = rd32(gpu.base + JOB_INT_RAWSTAT);
        if (status & job_int_mask(slot)) break;
        udelay(TIMEOUT_US);
    }
    wr32(gpu.base + JOB_INT_CLEAR, status);
    return status;
}

/* DEPTH_STENCIL descriptor (depth and stencil disabled), generated by
 * tools/pan_desc.c through Mesa's pan_pack(DEPTH_STENCIL).  The DCD always
 * carries a valid one: the fragment pass fetches it even when no depth buffer
 * is bound, and a zero pointer makes it read address 0. */
static const u32 ds_null[8] = {
    0x00070077u, 0xffffffffu, 0x00000000u, 0x00000000u,
    0xe4c00000u, 0x00000000u, 0x00000000u, 0x00000000u,
};

/* Address (in gpu_scratch) of the depth/stencil descriptor; 32-byte aligned. */
#define TRI_DS_OFF  0x0fc0u

/*
 * Second 3D-pipeline test: a real IDVS draw.
 *
 * The vertex job (MALLOC_VERTEX, type 11) runs the position shader on three
 * vertices, the hardware allocates the IDVS vertex buffer from the tiler heap
 * and builds the polygon list; the fragment job then rasterises the tiles with
 * the constant-colour fragment shader and a fixed-function (replace) blend.
 *
 * Every descriptor value here was generated with Mesa's own packers - see
 * tools/pan_desc.c and tools/pan_shad.c.
 */
static void gpu_triangle(void)
{
    u32 *const frag = (u32 *)((u8 *)gpu_scratch + DESC_FRAG);
    u32 *const fbd = (u32 *)((u8 *)gpu_scratch + DESC_FBD);
    u32 *const rt = (u32 *)((u8 *)gpu_scratch + DESC_RT);
    u32 *const heap = (u32 *)((u8 *)gpu_scratch + DESC_HEAP);
    u32 *const tctx = (u32 *)((u8 *)gpu_scratch + DESC_TCTX);
    u32 *const vspd = (u32 *)((u8 *)gpu_scratch + DESC_VSPD);
    u32 *const fspd = (u32 *)((u8 *)gpu_scratch + DESC_FSPD);
    u32 *const blnd = (u32 *)((u8 *)gpu_scratch + DESC_BLEND);
    u32 *const vcode = (u32 *)((u8 *)gpu_scratch + DESC_VSCODE);
    u32 *const fcode = (u32 *)((u8 *)gpu_scratch + DESC_FSCODE);
    u32 *const vjob = (u32 *)((u8 *)gpu_scratch + DESC_VJOB);
    u32 *const cflush = (u32 *)((u8 *)gpu_scratch + DESC_CFLUSH);

    const u64 vcode_a = (u64)vcode;
    const u64 fcode_a = (u64)fcode;
    const u64 vspd_a = (u64)vspd;
    const u64 fspd_a = (u64)fspd;
    const u64 blnd_a = (u64)blnd;
    const u64 vjob_a = (u64)vjob;
    const u64 cflush_a = (u64)cflush;
    const u64 fbd_a = (u64)fbd | 1u;   /* bit 0: FBD present */
    const u64 heap_a = (u64)heap;
    const u64 tctx_a = (u64)tctx;

    if (gpu_reset_for_test()) {
        shim_logf("GPU: TRI reset failed");
        return;
    }

    for (u32 i = 0; i < 16u; i++) frag[i] = 0;
    for (u32 i = 0; i < 32u; i++) fbd[i] = 0;
    for (u32 i = 0; i < 16u; i++) rt[i] = 0;
    for (u32 i = 0; i < 8u; i++) heap[i] = 0;
    for (u32 i = 0; i < 48u; i++) tctx[i] = 0;
    for (u32 i = 0; i < 8u; i++) vspd[i] = 0;
    for (u32 i = 0; i < 8u; i++) fspd[i] = 0;
    for (u32 i = 0; i < 4u; i++) blnd[i] = 0;
    for (u32 i = 0; i < ARRAY_SIZE(vs_code); i++) vcode[i] = vs_code[i];
    for (u32 i = 0; i < ARRAY_SIZE(fs_code); i++) fcode[i] = fs_code[i];
    for (u32 i = 0; i < 96u; i++) vjob[i] = 0;
    for (u32 i = 0; i < 32u; i++) cflush[i] = 0;

    /* Shader program descriptors (32 B each; see pan_cmdstream prepare_shader).
     * Type=8 (Shader), stage 3/2, warp limit Half / coverage GL,
     * 32 registers per thread, preload r59:r60 / r60:r61, then the binary. */
    vspd[0] = 0x80000138u;
    vspd[1] = 0x00001800u;
    vspd[2] = (u32)vcode_a;
    vspd[3] = (u32)(vcode_a >> 32);
    fspd[0] = 0x80000128u;
    fspd[1] = 0x00003000u;
    fspd[2] = (u32)fcode_a;
    fspd[3] = (u32)(fcode_a >> 32);

    /* Blend descriptor: fixed-function "replace" on RGBA8 render target 0. */
    blnd[0] = 0x00000a00u;
    blnd[1] = 0xf0122122u;
    blnd[2] = 0x0000001au;
    blnd[3] = 0x000ed000u;

    /* Fragment job header + payload (identical to the fragment clear). */
    frag[4] = (9u << 1) | (1u << 16);                 /* type 9, index 1 */
    frag[8] = 0;                                      /* bound min 0,0 */
    frag[9] = (FB_TEST_TILES_X - 1u) | ((FB_TEST_TILES_Y - 1u) << 16);
    frag[10] = (u32)fbd_a;
    frag[11] = (u32)(fbd_a >> 32);

    /* Tiler heap: empty, 2 MiB chunk. */
    heap[0] = 9u | (2u << 4) | (3u << 8);
    heap[1] = TILER_HEAP_SIZE;
    heap[2] = (u32)TILER_HEAP_BASE;
    heap[3] = (u32)(TILER_HEAP_BASE >> 32);
    heap[4] = (u32)TILER_HEAP_BASE;
    heap[5] = (u32)(TILER_HEAP_BASE >> 32);
    heap[6] = (u32)(TILER_HEAP_BASE + TILER_HEAP_SIZE);
    heap[7] = (u32)((TILER_HEAP_BASE + TILER_HEAP_SIZE) >> 32);

    /* Tiler context: all hierarchy levels, 512x512, heap descriptor. */
    tctx[2] = 0xffu;
    tctx[3] = (FB_TEST_W - 1u) | ((FB_TEST_H - 1u) << 16);
    tctx[6] = (u32)heap_a;
    tctx[7] = (u32)(heap_a >> 32);

    /* Framebuffer descriptor. */
    fbd[8] = (FB_TEST_W - 1u) | ((FB_TEST_H - 1u) << 16);
    fbd[9] = 0;
    fbd[10] = (FB_TEST_W - 1u) | ((FB_TEST_H - 1u) << 16);
    fbd[11] = (4u << 9) | (2u << 6) | (1u << 15) | (1u << 24);
    fbd[12] = 1u << 16;
    fbd[14] = (u32)tctx_a;
    fbd[15] = (u32)(tctx_a >> 32);

    /* Render target: linear RGBA8, opaque black clear, writeback. */
    rt[0] = 1u << 26;
    rt[1] = 1u | (19u << 3) | (2u << 8) | (1u << 15) | (0x60au << 16) |
            (1u << 31);
    rt[8] = (u32)FB_TEST_BASE;
    rt[9] = (u32)(FB_TEST_BASE >> 32);
    rt[10] = FB_TEST_STRIDE;
    rt[11] = 0;
    rt[12] = 0xFF000000u;
    rt[13] = 0xFF000000u;
    rt[14] = 0xFF000000u;
    rt[15] = 0xFF000000u;

    /* IDVS vertex job (genxml v9 "Malloc Vertex Job", 384 B). */
    /* Valhall resource tables: the Resources field is "address | table count"
     * (Mesa: T.gpu | nr_tables, nr_tables = 8) and must not be zero. */
    const u64 rtab_a = (((u64)gpu_scratch + 0xf00u) | 8u);
    /* The vertex shader environment's Thread storage pointer must not be zero:
     * with tls_size 0 the hardware still reads the TLS descriptor and answers
     * DATA_INVALID_FAULT (access READ, fault pointer 0) when it is NULL. */
    const u64 tls_a = (u64)gpu_scratch + 0xf80u;
    vjob[4] = (11u << 1) | (1u << 16);       /* type 11, index 1 */
    vjob[8] = 8u | (1u << 15);               /* Triangles, allow rotating */
    vjob[11] = 3u;                           /* index count */
    vjob[12] = 1u;                           /* instance count */
    vjob[13] = 16u;                          /* packet stride 16, attr stride 0 */
    vjob[14] = (u32)tctx_a;                  /* tiler context */
    vjob[15] = (u32)(tctx_a >> 32);
    vjob[27] = (FB_TEST_W - 1u) | ((FB_TEST_H - 1u) << 16);   /* scissor */
    vjob[32] = 1u | (1u << 1) | (1u << 7) | (1u << 8) | (1u << 13);
    vjob[33] = 0xffffu | (1u << 16);         /* sample mask, RT mask */
    vjob[34] = 1u;                           /* vertex_array.packet */
    vjob[39] = 0x3f800000u;                  /* maximum_z = 1.0 */
    {
        /* Depth/stencil descriptor: the fragment pass fetches it as soon as
         * it runs a pixel, and a zero pointer means "read address 0". */
        u32 *const ds = (u32 *)((u8 *)gpu_scratch + TRI_DS_OFF);
        const u64 ds_a = (u64)ds;
        for (u32 k = 0; k < 8u; k++) ds[k] = ds_null[k];
        vjob[42] = (u32)ds_a;
        vjob[43] = (u32)(ds_a >> 32);
    }
    vjob[44] = 1u | ((u32)(blnd_a >> 4) << 4);  /* blend count 1 + pointer */
    vjob[45] = (u32)((blnd_a >> 4) >> 28);
    vjob[58] = (u32)fspd_a;                  /* fragment shader env */
    vjob[59] = (u32)(fspd_a >> 32);
    vjob[74] = (u32)vspd_a;                  /* position (vertex) shader env */
    vjob[75] = (u32)(vspd_a >> 32);
    vjob[76] = (u32)tls_a;                   /* thread storage (must be non-NULL) */
    vjob[77] = (u32)(tls_a >> 32);
    vjob[56] = (u32)rtab_a;                  /* DRAW (fragment) resources */
    vjob[57] = (u32)(rtab_a >> 32);
    vjob[72] = (u32)rtab_a;                  /* POSITION resources */
    vjob[73] = (u32)(rtab_a >> 32);
    /* VARYING environment stays zero: there is no varying shader. */

    /* Cache flush job: invalidate the shader core instruction cache and the L2
     * before the fresh binaries run.  Submitted on its own so a fault can be
     * attributed to the vertex job alone. */
    cflush[4] = (3u << 1) | (1u << 16);      /* type 3, index 1 */
    cflush[8] = 0x03030007u;
    cflush[9] = 0x00000003u;

    /* Poison a few pixels so a missing writeback is obvious. */
    volatile u32 *fb = (volatile u32 *)FB_TEST_BASE;
    for (u32 i = 0; i < 16u; i++) fb[i] = 0xdeadbeefu;
    /* The driver always hands the tiler freshly zeroed heap memory; stale
     * garbage in the first chunks can be read as a chunk header. */
    volatile u32 *th = (volatile u32 *)TILER_HEAP_BASE;
    for (u32 i = 0; i < (8u << 20) / 4u; i++) th[i] = 0;
    cache_clean_invalidate(FB_TEST_BASE, 64u);
    cache_clean_invalidate(TILER_HEAP_BASE, 8u << 20);
    cache_clean_invalidate((u64)gpu_scratch, 0x1000u);

    /* Cache flush on JS0, then the IDVS vertex job on JS1 (the only slot whose
     * JS_FEATURES advertises a tiler), then the fragment job on JS0. */
    const u32 cst = gpu_submit_wait(cflush_a, 0);
    shim_logf("GPU: TRI cflush rawstat=%x js=%x", (u64)cst,
              (u64)rd32(gpu.base + JS_STATUS(0)));

    u32 st = gpu_submit_wait(vjob_a, 1);
    const u32 mmu = rd32(gpu.base + MMU_INT_RAWSTAT);
    const u32 vjs1 = rd32(gpu.base + JS_STATUS(1));
    shim_logf("GPU: TRI vertex rawstat=%x js=%x mmu=%x", (u64)st, (u64)vjs1,
              (u64)mmu);
    if (vjs1)
        shim_logf("GPU: TRI vjob exc=%x task=%x ptr=%x:%x", (u64)vjob[0],
                  (u64)vjob[1], (u64)vjob[3], (u64)vjob[2]);
    if (vjs1)
        shim_logf("GPU: TRI vjob va=%x:%x:%x:%x head=%x tail=%x",
                  (u64)vjob[34], (u64)vjob[35], (u64)vjob[36], (u64)vjob[37],
                  (u64)rd32(gpu.base + JS_HEAD_LO(1)),
                  (u64)rd32(gpu.base + JS_TAIL_LO(1)));
    if (mmu)
        shim_logf("GPU: TRI fault=%x addr=%x:%x",
                  (u64)rd32(gpu.base + AS_FAULTSTATUS(0)),
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_HI(0)),
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_LO(0)));

    st = gpu_submit_wait((u64)frag, 0);
    const u32 mmu2 = rd32(gpu.base + MMU_INT_RAWSTAT);
    shim_logf("GPU: TRI frag rawstat=%x js=%x mmu=%x", (u64)st,
              (u64)rd32(gpu.base + JS_STATUS(0)), (u64)mmu2);
    if (mmu2)
        shim_logf("GPU: TRI fault=%x addr=%x:%x",
                  (u64)rd32(gpu.base + AS_FAULTSTATUS(0)),
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_HI(0)),
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_LO(0)));

    __asm__ volatile("dsb sy" ::: "memory");
    const u32 px_t = fb[100u * FB_TEST_W + 256u];   /* apex half */
    const u32 px_c = fb[256u * FB_TEST_W + 256u];   /* centre */
    const u32 px_b = fb[420u * FB_TEST_W + 256u];   /* base half */
    const u32 px_o = fb[2u * FB_TEST_W + 2u];       /* outside */
    shim_logf("GPU: TRI px apex=%x centre=%x base=%x outside=%x", (u64)px_t,
              (u64)px_c, (u64)px_b, (u64)px_o);

    const int hit = ((px_t >> 24) == 0xffu && (px_t & 0xffu) == 0xffu &&
                     px_t != 0xdeadbeefu);
    shim_logf("GPU: TRI looks=%x want ~ff1a4cff", (u64)px_c);
    shim_logf("GPU: TRI %s", hit ? "PASS" : "FAIL");
}

/* ---- IDVS triangle matrix ----------------------------------------------
 *
 * One boot, many answers.  Every case gets a fresh soft reset and a freshly
 * built descriptor set, so a single flash discriminates several hypotheses
 * about the vertex-job DATA_INVALID_FAULT at once:
 *
 *   - a section ladder: the smallest vertex-job section set that faults;
 *   - descriptor placement: compact vs 128-byte aligned vs one descriptor per
 *     4 KiB page, on the usual base and on a 64 KiB-aligned base;
 *   - device/config knobs: hierarchy mask, heap chunk size, job chaining,
 *     JS_CONFIG flush/MMU/chain bits, affinity, header index, suppress
 *     prefetch, PRIMITIVE_SIZE, the resource table and the primitive flags.
 *
 * Log lines per case:  GPU: M <name> v=<vjob js> f=<frag js> h=<head>
 *                      t=<tail> px=<centre pixel>
 */

/* 64 KiB-aligned descriptor block: a 64 KiB-aligned physical base is
 * something gpu_scratch (0x4000f000) cannot offer. */
static u8 tri_buf[0x10000] __attribute__((aligned(0x10000)));

/* Vertex-job section bits (genxml v9 "Malloc Vertex Job"). */
#define TRI_S_PRIM    (1u << 0)   /* Primitive        @ word 8  */
#define TRI_S_INST    (1u << 1)   /* Instance count   @ word 12 */
#define TRI_S_TILER   (1u << 2)   /* Tiler pointer    @ word 14 */
#define TRI_S_SCISSOR (1u << 3)   /* Scissor          @ word 26 */
#define TRI_S_PSIZE   (1u << 4)   /* Primitive size   @ word 28 */
#define TRI_S_INDICES (1u << 5)   /* Indices          @ word 30 */
#define TRI_S_DRAW    (1u << 6)   /* Draw             @ word 32 */
#define TRI_S_POS     (1u << 7)   /* Position env     @ word 64 */
#define TRI_S_ALL     0xffu

enum {
    TRI_FRAG, TRI_FBD, TRI_RT, TRI_HEAP, TRI_TCTX, TRI_VSPD, TRI_FSPD,
    TRI_BLEND, TRI_VSCODE, TRI_FSCODE, TRI_VJOB, TRI_CFLUSH, TRI_RES,
    TRI_DESC_N
};

static const u16 tri_layout[5][TRI_DESC_N] = {
    /* 0: the current compact layout inside gpu_scratch */
    { 0x000u, 0x100u, 0x180u, 0x200u, 0x240u, 0x300u, 0x320u, 0x340u,
      0x400u, 0x500u, 0x800u, 0xc00u, 0x040u },
    /* 1: every descriptor 128-byte aligned, same base */
    { 0x000u, 0x380u, 0x480u, 0x500u, 0x580u, 0x680u, 0x700u, 0x780u,
      0x800u, 0x900u, 0x200u, 0x100u, 0x980u },
    /* 2: compact offsets on the 64 KiB-aligned base */
    { 0x000u, 0x100u, 0x180u, 0x200u, 0x240u, 0x300u, 0x320u, 0x340u,
      0x400u, 0x500u, 0x800u, 0xc00u, 0x040u },
    /* 3: 128-byte aligned on the 64 KiB-aligned base */
    { 0x000u, 0x380u, 0x480u, 0x500u, 0x580u, 0x680u, 0x700u, 0x780u,
      0x800u, 0x900u, 0x200u, 0x100u, 0x980u },
    /* 4: one descriptor per 4 KiB page on the 64 KiB-aligned base */
    { 0x0000u, 0x1000u, 0x2000u, 0x3000u, 0x4000u, 0x5000u, 0x6000u,
      0x7000u, 0x8000u, 0x9000u, 0xa000u, 0xb000u, 0xc000u },
};

/* Dump n words at addr when it lies inside the mapped tiler heap. */
static void tri_dump(const char *tag, const char *name, u64 addr, u32 n)
{
    const u64 lo = (u64)TILER_HEAP_BASE;
    const u64 hi = (u64)TILER_HEAP_BASE + 0x08000000UL;

    if (addr < lo || addr + 4u * (u64)n > hi) {
        shim_logf("GPU: %s %s %x: outside heap", tag, name, addr);
        return;
    }
    const volatile u32 *p = (const volatile u32 *)addr;
    for (u32 i = 0; i < n; i += 4)
        shim_logf("GPU: %s %s %x: %x %x %x %x", tag, name, addr + (u64)i * 4u,
                  (u64)p[i], (u64)p[i + 1], (u64)p[i + 2], (u64)p[i + 3]);
}

struct tri_var {
    char name[12];
    u16 sections;
    u8 layout;
    u8 hier;      /* 0 => 0xff */
    u8 index;     /* 0 => 1 */
    u8 cfg;       /* 0 default, 1 no START_MMU, 2 no flush, 3 kbase, 4 chain */
    u8 aff0;      /* 1 => affinity 0 */
    u8 chain;     /* 1 => vertex job's Next points at the fragment job */
    u8 chunk;     /* 0 => 3 (2 MiB) */
    u8 res;       /* 1 => point both shader envs at a zeroed resource table */
    u8 tweak;     /* 1 => tiler context pointer 0, 2 => tctx heap pointer 0 */
    u16 xhdr;     /* extra job-header word 4 bits */
    u32 prim;     /* 0 => 0x8008 */
    u32 psize;    /* PRIMITIVE_SIZE word */
    u8 slot;      /* JS slot for the vertex job (0 = old default, 1 = tiler) */
    u8 skip_cf;   /* 1 => do not submit the cache-flush job first */
    u8 aff1;      /* 1 => affinity = shader core 0 only */
    u8 sc;        /* SHADER_CONFIG override: 1=0, 2=SC_VAR, 3=TLS, 4=attr bits */
    u8 jmc;       /* JM_CONFIG override: 1=0, 2=IDVS group size 0x3f */
    u8 have_inst; /* 1 => write vjob[12] = inst */
    u32 inst;
    u8 have_alloc;/* 1 => write vjob[13] = alloc */
    u32 alloc;
    u32 heap_size;/* 0 => TILER_HEAP_SIZE */
    u8 envbits;   /* shader-env pointers: bit0 POS resources, bit1 DRAW(F/S)
                   * resources, bit2 POS thread storage, bit3 F/S thread
                   * storage, bit4 POS FAU, bit5 F/S FAU */
    u8 resflags;  /* bit0 = omit the table-count low bits, bit1 = fill the
                   * SAMPLER table entry */
    u8 fbound;    /* 1 => use the f* tile bounds below for the fragment job */
    u8 fminx, fminy, fmaxx, fmaxy;
    u8 nofrag;    /* 1 => do not submit the fragment job at all */
    u8 pldump;    /* 1 => dump the polygon list the tiler produced */
    u8 vdump;     /* 1 => dump the shader-environment words */
    u8 pl0;       /* 1 => zero the tiler context polygon list before frag */
    u8 fbdtil0;   /* 1 => zero the FBD tiler pointer before the frag job */
    u8 fs0;       /* 1 => zero the DRAW fragment shader pointer */
    u8 blnd0;     /* 1 => zero the DRAW blend pointer */
    u8 ds;        /* 1 => supply a valid depth/stencil descriptor in the DCD */
    u8 hdump;     /* 1 => dump the tiler context and the heap */
    u8 panel;     /* 1 => render to the phone panel instead of the test RT */
};

/* Submit one job on an explicit JS slot with an explicit JS_CONFIG/affinity. */
static u32 gpu_submit_ex(u64 job_addr, u32 cfg, u32 affinity, int write_flush_id,
                         u32 slot)
{
    wr32(gpu.base + JOB_INT_MASK, 0);
    wr32(gpu.base + JOB_INT_CLEAR, 0xffffffffu);
    wr32(gpu.base + MMU_INT_CLEAR, 0xffffffffu);

    wr32(gpu.base + JS_HEAD_NEXT_LO(slot), (u32)job_addr);
    wr32(gpu.base + JS_HEAD_NEXT_HI(slot), (u32)(job_addr >> 32));
    wr32(gpu.base + JS_AFFINITY_NEXT_LO(slot), affinity);
    wr32(gpu.base + JS_AFFINITY_NEXT_HI(slot), 0);
    wr32(gpu.base + JS_CONFIG_NEXT(slot), cfg);
    if (write_flush_id)
        wr32(gpu.base + JS_FLUSH_ID_NEXT(slot), 0);
    wr32(gpu.base + JS_COMMAND_NEXT(slot), JS_COMMAND_START);

    u32 status = 0;
    for (u32 i = 0; i < TIMEOUT_STEPS; i++) {
        status = rd32(gpu.base + JOB_INT_RAWSTAT);
        if (status & job_int_mask(slot)) break;
        udelay(TIMEOUT_US);
    }
    wr32(gpu.base + JOB_INT_CLEAR, status);
    return status;
}

static void tri_case(const struct tri_var *v)
{
    u8 *const base = (v->layout >= 2u) ? tri_buf : (u8 *)gpu_scratch;
    const u16 *const o = tri_layout[v->layout];
    u32 *const frag = (u32 *)(base + o[TRI_FRAG]);
    u32 *const fbd = (u32 *)(base + o[TRI_FBD]);
    u32 *const rt = (u32 *)(base + o[TRI_RT]);
    u32 *const heap = (u32 *)(base + o[TRI_HEAP]);
    u32 *const tctx = (u32 *)(base + o[TRI_TCTX]);
    u32 *const vspd = (u32 *)(base + o[TRI_VSPD]);
    u32 *const fspd = (u32 *)(base + o[TRI_FSPD]);
    u32 *const blnd = (u32 *)(base + o[TRI_BLEND]);
    u32 *const vcode = (u32 *)(base + o[TRI_VSCODE]);
    u32 *const fcode = (u32 *)(base + o[TRI_FSCODE]);
    u32 *const vjob = (u32 *)(base + o[TRI_VJOB]);
    u32 *const cflush = (u32 *)(base + o[TRI_CFLUSH]);
    u32 *const res = (u32 *)(base + o[TRI_RES]);

    /* Framebuffer under test: the 512x512 scratch RT or the real panel. */
    const u64 fb_base = v->panel ? (u64)PANEL_FB_BASE : (u64)FB_TEST_BASE;
    const u32 fb_w = v->panel ? PANEL_W : FB_TEST_W;
    const u32 fb_h = v->panel ? PANEL_H : FB_TEST_H;
    const u32 fb_stride = v->panel ? PANEL_STRIDE : FB_TEST_STRIDE;
    const u32 fb_tiles_x = (fb_w + 15u) >> 4;
    const u32 fb_tiles_y = (fb_h + 15u) >> 4;

    const u64 frag_a = (u64)frag;
    const u64 fbd_a = (u64)fbd | 1u;
    const u64 heap_a = (u64)heap;
    u64 tctx_a = (u64)tctx;
    const u64 vspd_a = (u64)vspd;
    const u64 fspd_a = (u64)fspd;
    const u64 blnd_a = (u64)blnd;
    const u64 vjob_a = (u64)vjob;
    const u64 cflush_a = (u64)cflush;
    const u64 res_a = (u64)res;
    /* Zeroed scratch bytes for thread storage / FAU pointers (never used by
     * these shaders, but the fields must not be 0 if the hardware reads them). */
    const u64 tls_a = (u64)gpu_scratch + 0xf00u;

    if (gpu_reset_for_test()) {
        shim_logf("GPU: M %s reset failed", v->name);
        return;
    }

    for (u32 i = 0; i < 16u; i++) frag[i] = 0;
    for (u32 i = 0; i < 32u; i++) fbd[i] = 0;
    for (u32 i = 0; i < 16u; i++) rt[i] = 0;
    for (u32 i = 0; i < 8u; i++) heap[i] = 0;
    for (u32 i = 0; i < 48u; i++) tctx[i] = 0;
    for (u32 i = 0; i < 8u; i++) vspd[i] = 0;
    for (u32 i = 0; i < 8u; i++) fspd[i] = 0;
    for (u32 i = 0; i < 4u; i++) blnd[i] = 0;
#if PANEL_DEMO
    const u32 *const vsrc = v->panel ? panel_vs_code : vs_code;
    const u32 *const fsrc = v->panel ? panel_fs_code : fs_code;
    const u32 vsn = v->panel ? (u32)ARRAY_SIZE(panel_vs_code)
                             : (u32)ARRAY_SIZE(vs_code);
    const u32 fsn = v->panel ? (u32)ARRAY_SIZE(panel_fs_code)
                             : (u32)ARRAY_SIZE(fs_code);
#else
    const u32 *const vsrc = vs_code;
    const u32 *const fsrc = fs_code;
    const u32 vsn = (u32)ARRAY_SIZE(vs_code);
    const u32 fsn = (u32)ARRAY_SIZE(fs_code);
#endif
    for (u32 i = 0; i < vsn; i++) vcode[i] = vsrc[i];
    for (u32 i = 0; i < fsn; i++) fcode[i] = fsrc[i];
    for (u32 i = 0; i < 96u; i++) vjob[i] = 0;
    for (u32 i = 0; i < 32u; i++) cflush[i] = 0;
    for (u32 i = 0; i < 32u; i++) res[i] = 0;

    /* Shader programs, blend, render target, framebuffer descriptor. */
    vspd[0] = 0x80000138u;
    vspd[1] = 0x00001800u;
    vspd[2] = (u32)(u64)vcode;
    vspd[3] = 0;
    fspd[0] = 0x80000128u;
    fspd[1] = 0x00003000u;
    fspd[2] = (u32)(u64)fcode;
    fspd[3] = 0;

    blnd[0] = 0x00000a00u;
    blnd[1] = 0xf0122122u;
    blnd[2] = 0x0000001au;
    blnd[3] = 0x000ed000u;

    /* Fragment job header + payload. */
    frag[4] = (9u << 1) | (1u << 16);
    frag[8] = v->fbound ? ((u32)v->fminx | ((u32)v->fminy << 16)) : 0u;
    frag[9] = v->fbound
              ? ((u32)v->fmaxx | ((u32)v->fmaxy << 16))
              : ((fb_tiles_x - 1u) | ((fb_tiles_y - 1u) << 16));
    frag[10] = (u32)fbd_a;
    frag[11] = (u32)(fbd_a >> 32);

    /* Tiler heap: empty, chunk size per variant (field stores enum + 1 so that 0
     * keeps the default; enum: 0=256K 1=512K 2=1M 3=2M). */
    heap[0] = 9u | (2u << 4) | ((u32)(v->chunk ? v->chunk - 1u : 3u) << 8);
    heap[1] = v->heap_size ? v->heap_size : TILER_HEAP_SIZE;
    heap[2] = (u32)TILER_HEAP_BASE;
    heap[3] = (u32)(TILER_HEAP_BASE >> 32);
    heap[4] = (u32)TILER_HEAP_BASE;
    heap[5] = (u32)(TILER_HEAP_BASE >> 32);
    heap[6] = (u32)(TILER_HEAP_BASE + heap[1]);
    heap[7] = (u32)((TILER_HEAP_BASE + heap[1]) >> 32);

    /* Tiler context. */
    tctx[2] = v->hier ? (u32)v->hier : 0xffu;
    tctx[3] = (fb_w - 1u) | ((fb_h - 1u) << 16);
    tctx[6] = (u32)heap_a;
    tctx[7] = (u32)(heap_a >> 32);
    if (v->tweak == 2) {
        tctx[6] = 0;
        tctx[7] = 0;
    }

    /* Framebuffer descriptor. */
    fbd[8] = (fb_w - 1u) | ((fb_h - 1u) << 16);
    fbd[9] = 0;
    fbd[10] = (fb_w - 1u) | ((fb_h - 1u) << 16);
    fbd[11] = (4u << 9) | (2u << 6) | (1u << 15) | (1u << 24);
    fbd[12] = 1u << 16;
    fbd[14] = (u32)tctx_a;
    fbd[15] = (u32)(tctx_a >> 32);

    /* Render target: linear RGBA8, opaque black clear, writeback. */
    rt[0] = 1u << 26;
    rt[1] = 1u | (19u << 3) | (2u << 8) | (1u << 15) | (0x60au << 16) |
            (1u << 31);
    rt[8] = (u32)fb_base;
    rt[9] = (u32)(fb_base >> 32);
    rt[10] = fb_stride;
    rt[12] = 0xFF000000u;
    rt[13] = 0xFF000000u;
    rt[14] = 0xFF000000u;
    rt[15] = 0xFF000000u;

    /* IDVS vertex job, section by section. */
    vjob[4] = (11u << 1) | ((u32)(v->index ? v->index : 1u) << 16) |
              (u32)v->xhdr;
    if (v->chain) {
        vjob[6] = (u32)frag_a;
        vjob[7] = (u32)(frag_a >> 32);
    }
    if (v->sections & TRI_S_PRIM) {
        vjob[8] = v->prim ? v->prim : (8u | (1u << 15));
        vjob[11] = 3u;
    }
    if (v->sections & TRI_S_INST) {
        vjob[12] = 1u;
        vjob[13] = 16u;
    }
    if (v->have_inst)
        vjob[12] = v->inst;
    if (v->have_alloc)
        vjob[13] = v->alloc;
    if (v->sections & TRI_S_TILER) {
        vjob[14] = (u32)tctx_a;
        vjob[15] = (u32)(tctx_a >> 32);
        if (v->tweak == 1) {
            vjob[14] = 0;
            vjob[15] = 0;
        }
    }
    if (v->sections & TRI_S_SCISSOR) {
        vjob[26] = 0;
        vjob[27] = (fb_w - 1u) | ((fb_h - 1u) << 16);
    }
    if (v->sections & TRI_S_PSIZE)
        vjob[28] = v->psize ? v->psize : 0x3f800000u;  /* Mesa: line_width 1.0 */
    if (v->sections & TRI_S_DRAW) {
        vjob[32] = 1u | (1u << 1) | (1u << 7) | (1u << 8) | (1u << 13);
        vjob[33] = 0xffffu | (1u << 16);
        vjob[34] = 1u;                      /* vertex_array.packet */
        vjob[39] = 0x3f800000u;             /* maximum_z */
        if (v->ds) {
            u32 *const ds = (u32 *)((u8 *)gpu_scratch + TRI_DS_OFF);
            const u64 ds_a = (u64)ds;
            for (u32 i = 0; i < 8u; i++) ds[i] = ds_null[i];
            vjob[42] = (u32)ds_a;
            vjob[43] = (u32)(ds_a >> 32);
        }
        vjob[44] = 1u | ((u32)(blnd_a >> 4) << 4);
        vjob[45] = (u32)((blnd_a >> 4) >> 28);
        vjob[58] = (u32)fspd_a;             /* fragment shader env */
        vjob[59] = (u32)(fspd_a >> 32);
        if (v->res) {
            vjob[56] = (u32)res_a;
            vjob[57] = (u32)(res_a >> 32);
        }
    }
    if (v->sections & TRI_S_POS) {
        if (v->res) {
            vjob[72] = (u32)res_a;
            vjob[73] = (u32)(res_a >> 32);
        }
        vjob[74] = (u32)vspd_a;
        vjob[75] = (u32)(vspd_a >> 32);
    }

    /*
     * Valhall resource tables.  The "Resources" field of a Shader Environment
     * is not a plain pointer: the low bits carry the number of resource tables
     * (Mesa: `return T.gpu | nr_tables;`, nr_tables = ALIGN_POT(7, 4) = 8) and
     * the table itself is an array of 64-byte-aligned RESOURCE descriptors
     * (address/size per table).  A zero Resources field makes the hardware
     * read address 0 and answer DATA_INVALID_FAULT with access type READ.
     */
    const u64 rtab = res_a | (u64)((v->resflags & 1u) ? 0u : 8u);
    if (v->envbits & 0x01) { vjob[72] = (u32)rtab; vjob[73] = (u32)(rtab >> 32); }
    if (v->envbits & 0x02) { vjob[56] = (u32)rtab; vjob[57] = (u32)(rtab >> 32); }
    if (v->envbits & 0x04) { vjob[76] = (u32)tls_a; vjob[77] = (u32)(tls_a >> 32); }
    if (v->envbits & 0x08) { vjob[60] = (u32)tls_a; vjob[61] = (u32)(tls_a >> 32); }
    if (v->envbits & 0x10) { vjob[78] = (u32)tls_a; vjob[79] = (u32)(tls_a >> 32); }
    if (v->envbits & 0x20) { vjob[62] = (u32)tls_a; vjob[63] = (u32)(tls_a >> 32); }
    if (v->envbits && (v->resflags & 2u)) {
        /* SAMPLER table (index 3): a buffer of one 32-byte descriptor. */
        res[3 * 4 + 0] = 0;
        res[3 * 4 + 1] = 0;
        res[3 * 4 + 2] = 32u;
        res[3 * 4 + 3] = 0;
    }

    /* Cache flush job: invalidate shader core LS + L2. */
    cflush[4] = (3u << 1) | (1u << 16);
    cflush[8] = 0x03030007u;
    cflush[9] = 0x00000003u;

    /* Poison the render target, refresh the tiler heap. */
    volatile u32 *fb = (volatile u32 *)fb_base;
    for (u32 i = 0; i < 16u; i++) fb[i] = 0xdeadbeefu;
    volatile u32 *th = (volatile u32 *)TILER_HEAP_BASE;
    for (u32 i = 0; i < (4u << 20) / 4u; i++) th[i] = 0;

    cache_clean_invalidate((u64)base, (v->layout >= 4u) ? 0x10000u : 0x1000u);
    cache_clean_invalidate(fb_base, 64u);
    cache_clean_invalidate(TILER_HEAP_BASE, 4u << 20);

    u32 cfg = JS_CONFIG_BASE | JS_CONFIG_START_MMU;
    int flush_id = 0;
    switch (v->cfg) {
    case 1: cfg = JS_CONFIG_BASE; break;                        /* no START_MMU */
    case 2: cfg = JS_CONFIG_PRI_8 | JS_CONFIG_START_MMU; break; /* no flush bits */
    case 3: /* kbase: as_nr | start/end clean+invalidate | chain | reduction */
        cfg = JS_CONFIG_PRI_8 | 0x00000300u | 0x00003000u | 0x00000800u |
              JS_CONFIG_FLUSH_RED;
        flush_id = 1;
        break;
    case 4: cfg |= 0x00000800u; break;                          /* JOB_CHAIN_FLAG */
    default: break;
    }
    const u32 affinity = v->aff0 ? 0u : (v->aff1 ? 1u : gpu.shader_present);

    /* Register-level overrides, applied after the per-case quirks so a case
     * sees exactly the value it asks for. */
    if (v->sc) {
        u32 val = 0;
        if (v->sc == 2) val = SC_VAR_ALGORITHM;
        else if (v->sc == 3) val = (1u << 17);                  /* TLS hashing */
        else if (v->sc == 4) val = (1u << 16) | (1u << 18);     /* attr checks */
        wr32(gpu.base + GPU_SHADER_CONFIG, val);
    }
    if (v->jmc)
        wr32(gpu.base + GPU_JM_CONFIG, (v->jmc == 2) ? 0x003f0000u : 0u);

    const u32 vslot = v->slot;

    if (!v->skip_cf) {
        gpu_submit_ex(cflush_a, JS_CONFIG_BASE | JS_CONFIG_START_MMU,
                      gpu.shader_present, 0, 0);
    }

    const u32 vst = gpu_submit_ex(vjob_a, cfg, affinity, flush_id, vslot);
    const u32 vjs = rd32(gpu.base + JS_STATUS(vslot));
    const u32 mmu = rd32(gpu.base + MMU_INT_RAWSTAT);
    const u32 head = rd32(gpu.base + JS_HEAD_LO(vslot));
    const u32 tail = rd32(gpu.base + JS_TAIL_LO(vslot));

    if (!vjs) {
        const volatile u32 *th = (const volatile u32 *)TILER_HEAP_BASE;
        if (v->pldump) {
            const volatile u32 *pl = (const volatile u32 *)(u64)tctx[0];
            shim_logf("GPU: PL %s %x:%x:%x:%x %x:%x:%x:%x", v->name,
                      (u64)pl[0], (u64)pl[1], (u64)pl[2], (u64)pl[3],
                      (u64)pl[4], (u64)pl[5], (u64)pl[6], (u64)pl[7]);
            shim_logf("GPU: PL %s +20 %x:%x:%x:%x %x:%x:%x:%x", v->name,
                      (u64)pl[8], (u64)pl[9], (u64)pl[10], (u64)pl[11],
                      (u64)pl[12], (u64)pl[13], (u64)pl[14], (u64)pl[15]);
        }
        if (v->vdump)
            shim_logf("GPU: ENV %s 56=%x:%x:%x:%x:%x:%x:%x:%x 72=%x:%x:%x:%x:%x:%x:%x:%x",
                      v->name, (u64)vjob[56], (u64)vjob[57], (u64)vjob[58],
                      (u64)vjob[59], (u64)vjob[60], (u64)vjob[61], (u64)vjob[62],
                      (u64)vjob[63], (u64)vjob[72], (u64)vjob[73], (u64)vjob[74],
                      (u64)vjob[75], (u64)vjob[76], (u64)vjob[77], (u64)vjob[78],
                      (u64)vjob[79]);
        if (v->pl0) {
            tctx[0] = 0;
            tctx[1] = 0;
        }
        if (v->fbdtil0) {
            fbd[14] = 0;
            fbd[15] = 0;
        }
        if (v->fs0) {
            vjob[58] = 0;
            vjob[59] = 0;
        }
        if (v->blnd0) {
            vjob[44] = 1u;
            vjob[45] = 0;
        }
        if (v->hdump) {
            const u64 va = (((u64)(vjob[34] >> 6)) |
                            ((u64)vjob[35] << 26)) << 6;
            const u64 pl = ((u64)tctx[1] << 32) | tctx[0];
            const u64 bot = ((u64)heap[5] << 32) | heap[4];
            const u64 top = ((u64)heap[7] << 32) | heap[6];
            shim_logf("GPU: TC %s %x:%x:%x:%x %x:%x:%x:%x", v->name,
                      (u64)tctx[0], (u64)tctx[1], (u64)tctx[2], (u64)tctx[3],
                      (u64)tctx[4], (u64)tctx[5], (u64)tctx[6], (u64)tctx[7]);
            shim_logf("GPU: TC %s +8 %x:%x:%x:%x %x:%x:%x:%x", v->name,
                      (u64)tctx[8], (u64)tctx[9], (u64)tctx[10], (u64)tctx[11],
                      (u64)tctx[12], (u64)tctx[13], (u64)tctx[14],
                      (u64)tctx[15]);
            shim_logf("GPU: HP %s %x:%x:%x:%x | %x:%x:%x:%x", v->name,
                      (u64)heap[0], (u64)heap[1], (u64)heap[2], (u64)heap[3],
                      (u64)heap[4], (u64)heap[5], (u64)heap[6], (u64)heap[7]);
            tri_dump("H", "base", (u64)TILER_HEAP_BASE, 8);
            tri_dump("H", "idvs", va, 8);
            tri_dump("H", "bot", bot, 8);
            tri_dump("H", "top", top - 32u, 8);
            tri_dump("H", "pl", pl, 16);
        }
        shim_logf("GPU: M %s ok tctx=%x:%x hb=%x:%x va=%x:%x:%x:%x "
                  "pl=%x:%x:%x:%x",
                  v->name, (u64)tctx[0], (u64)tctx[1], (u64)heap[4],
                  (u64)heap[6], (u64)vjob[34], (u64)vjob[35], (u64)vjob[36],
                  (u64)vjob[37], (u64)th[0], (u64)th[1], (u64)th[2],
                  (u64)th[3]);
    }

    u32 fjs = 0xdeadbeefu;
    if (!v->nofrag && !(vst & (1u << (vslot + 16u)))) {
        gpu_submit_ex(frag_a, JS_CONFIG_BASE | JS_CONFIG_START_MMU,
                      gpu.shader_present, 0, 0);
        fjs = rd32(gpu.base + JS_STATUS(0));
    }

    __asm__ volatile("dsb sy" ::: "memory");
    /* 512x512 RT: apex, centre, outside.  Panel: inside the big triangle
     * (which spans x 135..945, y 304..2131) and outside it. */
    const u32 fbp = fb_stride / 4u;
    const u32 pxc = v->panel ? fb[1000u * fbp + 540u]
                             : fb[256u * fbp + 256u];
    const u32 pxa = v->panel ? fb[1900u * fbp + 540u]
                             : fb[100u * fbp + 256u];
    const u32 pxk = v->panel ? fb[2300u * fbp + 60u]
                             : fb[8u * fbp + 8u];

    shim_logf("GPU: M %s v=%x f=%x h=%x t=%x px=%x/%x/%x", v->name, (u64)vjs,
              (u64)fjs, (u64)head, (u64)tail, (u64)pxc, (u64)pxa, (u64)pxk);
    if (vjs)
        shim_logf("GPU: M %s ex=%x tk=%x fp=%x ic=%x al=%x", v->name,
                  (u64)vjob[0], (u64)vjob[1], (u64)vjob[2], (u64)vjob[12],
                  (u64)vjob[13]);
    if (mmu)
        shim_logf("GPU: M %s mmu=%x addr=%x:%x", v->name, (u64)mmu,
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_HI(0)),
                  (u64)rd32(gpu.base + AS_FAULTADDRESS_LO(0)));
}

static const struct tri_var tri_cases[] = {
    /* Section ladder: add one vertex-job section at a time. */
    { .name = "lad0_hdr",   .sections = 0 },
    { .name = "lad1_prim",  .sections = TRI_S_PRIM },
    { .name = "lad2_inst",  .sections = TRI_S_PRIM | TRI_S_INST },
    { .name = "lad3_tiler", .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER },
    { .name = "lad4_scis",  .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER |
                                        TRI_S_SCISSOR },
    { .name = "lad5_psiz",  .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER |
                                        TRI_S_SCISSOR | TRI_S_PSIZE },
    { .name = "lad6_inds",  .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER |
                                        TRI_S_SCISSOR | TRI_S_PSIZE |
                                        TRI_S_INDICES },
    { .name = "lad7_draw",  .sections = TRI_S_ALL & ~TRI_S_POS },
    { .name = "lad8_full",  .sections = TRI_S_ALL },

    /* Tiler context contents. */
    { .name = "tk_tctx0",   .sections = TRI_S_ALL, .tweak = 1 },
    { .name = "tk_heap0",   .sections = TRI_S_ALL, .tweak = 2 },

    /* Descriptor placement. */
    { .name = "al_128",     .sections = TRI_S_ALL, .layout = 1 },
    { .name = "al_64k",     .sections = TRI_S_ALL, .layout = 2 },
    { .name = "al_64k128",  .sections = TRI_S_ALL, .layout = 3 },
    { .name = "al_4k",      .sections = TRI_S_ALL, .layout = 4 },

    /* Descriptor-level and device-level knobs. */
    { .name = "cf_res",     .sections = TRI_S_ALL, .res = 1 },
    { .name = "cf_psize1",  .sections = TRI_S_ALL, .psize = 0x3f800000u },
    { .name = "cf_hier80",  .sections = TRI_S_ALL, .hier = 0x80 },
    { .name = "cf_prim38",  .sections = TRI_S_ALL, .prim = 0x00038008u },
    { .name = "cf_idx0",    .sections = TRI_S_ALL, .index = 0 },
    { .name = "cf_suppf",   .sections = TRI_S_ALL, .xhdr = 0x00000800u },
    { .name = "cf_chunk1m", .sections = TRI_S_ALL, .chunk = 2 },
    { .name = "cf_chain",   .sections = TRI_S_ALL, .chain = 1 },
    { .name = "cf_jobch",   .sections = TRI_S_ALL, .cfg = 4 },
    { .name = "cf_nofl",    .sections = TRI_S_ALL, .cfg = 2 },
    { .name = "cf_nommu",   .sections = TRI_S_ALL, .cfg = 1 },
    { .name = "cf_aff0",    .sections = TRI_S_ALL, .aff0 = 1 },
    { .name = "cf_kbase",   .sections = TRI_S_ALL, .cfg = 3 },
};

static void gpu_triangle_matrix(void) __attribute__((unused));

static void gpu_triangle_matrix(void)
{
    shim_logf("GPU: MX start %d cases", (u64)ARRAY_SIZE(tri_cases));
    for (u32 i = 0; i < ARRAY_SIZE(tri_cases); i++)
        tri_case(&tri_cases[i]);
    shim_logf("GPU: MX done");
}

/*
 * Matrix #2, built on the finding that the G57's JS_FEATURES(0) (0x20e) does
 * not advertise a tiler while JS_FEATURES(1) (0x1c9e) does, and that mainline
 * panfrost routes vertex/tiler jobs to JS1 and fragment jobs to JS0.
 *
 * The reference case submissions all went to slot 0.  This matrix sweeps the
 * slot, then re-runs the section ladder and the device/descriptor knobs on the
 * tiler slot so a failure there can be attributed properly.
 */
static const struct tri_var tri_cases2[] = {
    /* Which slot accepts a type-11 (IDVS) job? */
    { .name = "s0_full",   .sections = TRI_S_ALL, .slot = 0 },
    { .name = "s1_full",   .sections = TRI_S_ALL, .slot = 1 },
    { .name = "s2_full",   .sections = TRI_S_ALL, .slot = 2 },

    /* Section ladder on the tiler slot. */
    { .name = "s1_hdr",    .sections = 0, .slot = 1 },
    { .name = "s1_prim",   .sections = TRI_S_PRIM, .slot = 1 },
    { .name = "s1_inst",   .sections = TRI_S_PRIM | TRI_S_INST, .slot = 1 },
    { .name = "s1_tiler",  .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER,
      .slot = 1 },
    { .name = "s1_scis",   .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER |
                                      TRI_S_SCISSOR, .slot = 1 },
    { .name = "s1_draw",   .sections = TRI_S_ALL & ~TRI_S_POS, .slot = 1 },

    /* One knob at a time on the tiler slot. */
    { .name = "s1_noclf",  .sections = TRI_S_ALL, .slot = 1, .skip_cf = 1 },
    { .name = "s1_aff1",   .sections = TRI_S_ALL, .slot = 1, .aff1 = 1 },
    { .name = "s1_sc0",    .sections = TRI_S_ALL, .slot = 1, .sc = 1 },
    { .name = "s1_scvar",  .sections = TRI_S_ALL, .slot = 1, .sc = 2 },
    { .name = "s1_sctls",  .sections = TRI_S_ALL, .slot = 1, .sc = 3 },
    { .name = "s1_scattr", .sections = TRI_S_ALL, .slot = 1, .sc = 4 },
    { .name = "s1_jm0",    .sections = TRI_S_ALL, .slot = 1, .jmc = 1 },
    { .name = "s1_jm3f",   .sections = TRI_S_ALL, .slot = 1, .jmc = 2 },
    { .name = "s1_res",    .sections = TRI_S_ALL, .slot = 1, .res = 1 },
    { .name = "s1_64k",    .sections = TRI_S_ALL, .slot = 1, .layout = 2 },
    { .name = "s1_psiz",   .sections = TRI_S_ALL, .slot = 1,
      .psize = 0x3f800000u },
    { .name = "s1_chain",  .sections = TRI_S_ALL, .slot = 1, .chain = 1 },
};

/*
 * Matrix #3: delta-debug the complete, still-failing IDVS job on slot 1.
 *
 * Matrix #2 showed slot 1 accepts type 11 (header-only and PRIMITIVE-only
 * complete) and that the fault appears as soon as the job becomes "real"
 * (instance count + allocation, which makes the hardware launch vertex
 * threads).  Adding more sections never cured it, so at least one section of
 * the *complete* job is invalid.  This matrix therefore starts from the full
 * job and removes one piece at a time, then splits the instance count from
 * the allocation word, and finally sweeps the allocation encoding and the
 * tiler heap geometry.
 */
static const struct tri_var tri_cases3[] = {
    /* Control: the complete job, now with the fault pointer logged. */
    { .name = "a_all",     .sections = TRI_S_ALL, .slot = 1 },

    /* Descope the complete job: which removal cures it? */
    { .name = "a_nopos",   .sections = TRI_S_ALL & ~TRI_S_POS, .slot = 1 },
    { .name = "a_nodraw",  .sections = TRI_S_ALL & ~TRI_S_DRAW, .slot = 1 },
    { .name = "a_nosc",    .sections = TRI_S_ALL & ~TRI_S_SCISSOR, .slot = 1 },
    { .name = "a_nops",    .sections = TRI_S_ALL & ~TRI_S_PSIZE, .slot = 1 },
    { .name = "a_ntil",    .sections = TRI_S_ALL & ~TRI_S_TILER, .slot = 1 },
    { .name = "a_ni",      .sections = TRI_S_ALL & ~TRI_S_INST, .slot = 1 },

    /* Climb back up, keeping the job "real" (instance count present). */
    { .name = "b_pos_i",   .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_POS,
      .slot = 1 },
    { .name = "b_pos_it",  .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER |
                                     TRI_S_POS, .slot = 1 },
    { .name = "b_pos_its", .sections = TRI_S_PRIM | TRI_S_INST | TRI_S_TILER |
                                     TRI_S_POS | TRI_S_SCISSOR, .slot = 1 },

    /* Instance count vs allocation word. */
    { .name = "c_inst",    .sections = TRI_S_PRIM | TRI_S_POS, .slot = 1,
      .have_inst = 1, .inst = 1, .have_alloc = 1, .alloc = 0 },
    { .name = "c_alloc",   .sections = TRI_S_PRIM | TRI_S_POS, .slot = 1,
      .have_inst = 1, .inst = 0, .have_alloc = 1, .alloc = 16 },

    /* Allocation encoding sweep on the complete job. */
    { .name = "d_a0",      .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 0 },
    { .name = "d_a1",      .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 1 },
    { .name = "d_a4",      .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 4 },
    { .name = "d_a8",      .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 8 },
    { .name = "d_a32",     .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 32 },
    { .name = "d_a64",     .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 64 },
    { .name = "d_attr16",  .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 0x00100000u },
    { .name = "d_both16",  .sections = TRI_S_ALL, .slot = 1,
      .have_alloc = 1, .alloc = 0x00100010u },

    /* Tiler heap size sweep on the complete job. */
    { .name = "e_h2m",     .sections = TRI_S_ALL, .slot = 1,
      .heap_size = 2u << 20 },
    { .name = "e_h4m",     .sections = TRI_S_ALL, .slot = 1,
      .heap_size = 4u << 20 },
    { .name = "e_h16m",    .sections = TRI_S_ALL, .slot = 1,
      .heap_size = 16u << 20 },
    { .name = "e_h128m",   .sections = TRI_S_ALL, .slot = 1,
      .heap_size = 128u << 20 },

    /* Tiler heap chunk size sweep on the complete job (enum 0..3). */
    { .name = "f_ch256k",  .sections = TRI_S_ALL, .slot = 1, .chunk = 1 },
    { .name = "f_ch512k",  .sections = TRI_S_ALL, .slot = 1, .chunk = 2 },
    { .name = "f_ch1m",    .sections = TRI_S_ALL, .slot = 1, .chunk = 3 },
    { .name = "f_ch2m",    .sections = TRI_S_ALL, .slot = 1, .chunk = 4 },
};

/*
 * Matrix #4: hunt the all-zero descriptor the hardware reads.
 *
 * Matrix #3 showed the complete job passes with a zero ALLOCATION word and
 * faults (access type READ, fault pointer 0) as soon as an IDVS buffer must be
 * allocated, i.e. the vertex shader really runs.  Mesa documents this fault
 * class as "an all-zero descriptor is not valid and raises DATA_INVALID_FAULT",
 * and our shader environments leave Resources / Thread storage / FAU at 0.
 * This matrix fills them in one at a time.
 */
static const struct tri_var tri_cases4[] = {
    { .name = "g_base",    .sections = TRI_S_ALL, .slot = 1 },
    { .name = "g_pres",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x01 },
    { .name = "g_fres",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x02 },
    { .name = "g_bres",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x03 },
    { .name = "g_presnc",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x01,
      .resflags = 1 },
    { .name = "g_pressm",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x01,
      .resflags = 2 },
    { .name = "g_ptls",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04 },
    { .name = "g_ftls",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x08 },
    { .name = "g_pfau",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x10 },
    { .name = "g_ffau",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x20 },
    { .name = "g_all",     .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f },
    { .name = "g_allnc",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
      .resflags = 1 },
    { .name = "g_allsm",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
      .resflags = 2 },
    { .name = "g_phres",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3e },
};

/*
 * Matrix #5: the vertex job completes, so the tiler heap hand-off to the
 * fragment job is now the question.  Every case logs the hardware-written
 * tiler context (polygon list), the heap descriptor bottom and the first
 * words of the tiler heap, then exercises fragment-job variants.
 */
static const struct tri_var tri_cases5[] = {
    /* Control: vertex job passes, fragment job hangs (JS_STATUS=ACTIVE). */
    { .name = "i_ptls",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04 },
    /* Same job, no fragment submission: shows what the tiler left behind. */
    { .name = "i_nofrag", .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .nofrag = 1 },
    /* All env pointers (resources / thread storage / FAU, both stages). */
    { .name = "i_all",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f },
    { .name = "i_allnf",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
      .nofrag = 1 },
    /* Restrict the fragment job to a single tile (256,256 is tile 16,16). */
    { .name = "i_1tile",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .fbound = 1, .fminx = 16, .fminy = 16, .fmaxx = 16, .fmaxy = 16 },
    /* Restrict it to the tiles the triangle actually covers. */
    { .name = "i_tri",    .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .fbound = 1, .fminx = 4, .fminy = 6, .fmaxx = 28, .fmaxy = 28 },
    /* kbase-style JS_CONFIG (AS + flush reduction + chain). */
    { .name = "i_cfg3",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .cfg = 3 },
    /* No pre-job cache flush. */
    { .name = "i_noclf",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .skip_cf = 1 },
    /* Job chain flag set on both jobs. */
    { .name = "i_chain",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .cfg = 4 },
    /* All pointers plus a single-tile fragment bound. */
    { .name = "i_all1",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
      .fbound = 1, .fminx = 16, .fminy = 16, .fmaxx = 16, .fmaxy = 16 },
};

/*
 * Matrix #6: the tiler heap hand-off.  The vertex job completes and the tiler
 * writes a polygon list (visible in the tctx dump), but the fragment job then
 * raises an MMU translation fault (AS_FAULTSTATUS=0x7002c1: read, level 0) at
 * address 0.  Dump the polygon list and clear one candidate pointer at a time.
 */
static const struct tri_var tri_cases6[] = {
    /* Control plus polygon-list dump. */
    { .name = "j_dump",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .pldump = 1 },
    /* Do the shader-env writes land where we think they do? */
    { .name = "j_env",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
      .vdump = 1 },
    /* Zero the tiler context polygon list right before the frag job. */
    { .name = "j_pl0",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .pl0 = 1 },
    /* Zero the FBD tiler pointer: does the frag job still reach the heap? */
    { .name = "j_til0",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .fbdtil0 = 1 },
    /* Zero the DRAW fragment shader pointer. */
    { .name = "j_fs0",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .fs0 = 1 },
    /* Zero the DRAW blend pointer (count stays 1). */
    { .name = "j_bl0",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .blnd0 = 1 },
    /* All pointers plus polygon-list dump. */
    { .name = "j_all",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
      .pldump = 1, .vdump = 1 },
};

static void gpu_triangle_matrix6(void) __attribute__((unused));

static void gpu_triangle_matrix6(void)
{
    shim_logf("GPU: MX6 start %d cases", (u64)ARRAY_SIZE(tri_cases6));
    for (u32 i = 0; i < ARRAY_SIZE(tri_cases6); i++)
        tri_case(&tri_cases6[i]);
    shim_logf("GPU: MX6 done");
}

/*
 * Matrix #7: the fragment pass fetches the DCD's depth/stencil descriptor even
 * when no depth buffer is bound (Mesa always emits one).  Everything else in
 * the DCD is already valid, so supply it and see whether the triangle finally
 * rasterises.  The hdump cases map the tiler heap output.
 */
static const struct tri_var tri_cases7[] = {
    { .name = "m_ctl",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04 },
    { .name = "m_ds",   .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .ds = 1 },
    { .name = "m_dsall",.sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
      .ds = 1 },
    { .name = "m_dstri",.sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .ds = 1, .fbound = 1, .fminx = 4, .fminy = 6, .fmaxx = 28, .fmaxy = 28 },
    { .name = "m_ds1t", .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .ds = 1, .fbound = 1, .fminx = 16, .fminy = 16, .fmaxx = 16,
      .fmaxy = 16 },
    { .name = "m_env",  .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .ds = 1, .vdump = 1, .hdump = 1 },
    { .name = "m_h128", .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .ds = 1, .heap_size = 0x08000000u, .hdump = 1 },
    { .name = "m_c256", .sections = TRI_S_ALL, .slot = 1, .envbits = 0x04,
      .ds = 1, .chunk = 1, .hdump = 1 },
};

static void gpu_triangle_matrix7(void)
{
    shim_logf("GPU: MX7 start %d cases", (u64)ARRAY_SIZE(tri_cases7));
    for (u32 i = 0; i < ARRAY_SIZE(tri_cases7); i++)
        tri_case(&tri_cases7[i]);
    shim_logf("GPU: MX7 done");
}

static void gpu_triangle_matrix5(void) __attribute__((unused));

static void gpu_triangle_matrix5(void)
{
    shim_logf("GPU: MX5 start %d cases", (u64)ARRAY_SIZE(tri_cases5));
    for (u32 i = 0; i < ARRAY_SIZE(tri_cases5); i++)
        tri_case(&tri_cases5[i]);
    shim_logf("GPU: MX5 done");
}

static void gpu_triangle_matrix4(void) __attribute__((unused));

static void gpu_triangle_matrix4(void)
{
    shim_logf("GPU: MX4 start %d cases", (u64)ARRAY_SIZE(tri_cases4));
    for (u32 i = 0; i < ARRAY_SIZE(tri_cases4); i++)
        tri_case(&tri_cases4[i]);
    shim_logf("GPU: MX4 done");
}

static void gpu_triangle_matrix3(void) __attribute__((unused));

static void gpu_triangle_matrix3(void)
{
    shim_logf("GPU: MX3 start %d cases", (u64)ARRAY_SIZE(tri_cases3));
    for (u32 i = 0; i < ARRAY_SIZE(tri_cases3); i++)
        tri_case(&tri_cases3[i]);
    shim_logf("GPU: MX3 done");
}

static void gpu_triangle_matrix2(void) __attribute__((unused));

static void gpu_triangle_matrix2(void)
{
    shim_logf("GPU: MX2 start %d cases", (u64)ARRAY_SIZE(tri_cases2));
    for (u32 i = 0; i < ARRAY_SIZE(tri_cases2); i++)
        tri_case(&tri_cases2[i]);
    shim_logf("GPU: MX2 done");
}

static const struct job_case job_cases[] = {
    { "null_s0",     JOB_TYPE_NULL,        0, 1, 0, JS_CONFIG_BASE, 0, 0, 0, 0, 0 },
    { "null_s1",     JOB_TYPE_NULL,        1, 1, 0, JS_CONFIG_BASE, 0, 0, 0, 0, 0 },
    { "null_s2",     JOB_TYPE_NULL,        2, 1, 0, JS_CONFIG_BASE, 0, 0, 0, 0, 0 },
    { "flush0_s0",   JOB_TYPE_CACHE_FLUSH, 0, 1, 0, JS_CONFIG_BASE, 0, 0,
      0x00000000u, 0x00000000u, 0 },
    { "flushall_s0", JOB_TYPE_CACHE_FLUSH, 0, 1, 0, JS_CONFIG_BASE, 0, 0,
      0x03030007u, 0x00000003u, 0 },
    { "wv_imm64_s0", JOB_TYPE_WRITE_VALUE, 0, 1, 0, JS_CONFIG_BASE, 0,
      WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_imm64_s1", JOB_TYPE_WRITE_VALUE, 1, 1, 0, JS_CONFIG_BASE, 0,
      WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_imm64_s2", JOB_TYPE_WRITE_VALUE, 2, 1, 0, JS_CONFIG_BASE, 0,
      WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_zero_s1",  JOB_TYPE_WRITE_VALUE, 1, 1, 0, JS_CONFIG_BASE, 0,
      WRITE_VALUE_ZERO, 0, 0, 1 },
    { "wv_imm32_s1", JOB_TYPE_WRITE_VALUE, 1, 1, 0, JS_CONFIG_BASE, 0,
      WRITE_VALUE_IMM32, 0, 0, 1 },
    { "wv_idx0_s1",  JOB_TYPE_WRITE_VALUE, 1, 0, 0, JS_CONFIG_BASE, 0,
      WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_barr_s1",  JOB_TYPE_WRITE_VALUE, 1, 1, 1, JS_CONFIG_BASE, 0,
      WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_fred_s1",  JOB_TYPE_WRITE_VALUE, 1, 1, 0,
      JS_CONFIG_BASE | JS_CONFIG_FLUSH_RED, 0, WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_smmu_s1",  JOB_TYPE_WRITE_VALUE, 1, 1, 0,
      JS_CONFIG_BASE | JS_CONFIG_START_MMU, 0, WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_aff1_s1",  JOB_TYPE_WRITE_VALUE, 1, 1, 0, JS_CONFIG_BASE, 1,
      WRITE_VALUE_IMM64, 0, 0, 1 },
    { "wv_nopri_s1", JOB_TYPE_WRITE_VALUE, 1, 1, 0, JS_CONFIG_FLUSH_BOTH, 0,
      WRITE_VALUE_IMM64, 0, 0, 1 },
};

static int gpu_power_and_clock(void)
{
    u32 pwr_before = rd32(gpu.sleep + PWR_STATUS);
    u32 pwr2_before = rd32(gpu.sleep + PWR_STATUS_2ND);
    shim_logf("GPU: power before STA=%x/%x CON=%x,%x,%x,%x",
              (u64)pwr_before, (u64)pwr2_before,
              (u64)rd32(gpu.sleep + MFG0_PWR_CON),
              (u64)rd32(gpu.sleep + MFG1_PWR_CON),
              (u64)rd32(gpu.sleep + MFG2_PWR_CON),
              (u64)rd32(gpu.sleep + MFG3_PWR_CON));

    u32 test = 0;
    int rc = pwrap_read16(PMIC_READ_TEST, &test);
    if (rc || test != 0x5aa5u) {
        shim_logf("GPU: pwrap read test failed rc=%d value=%x",
                  (u64)(rc < 0 ? -rc : rc), (u64)test);
        return -1;
    }
    shim_logf("GPU: pwrap read test ok (%x)", (u64)test);

    rc = pmic_set_rail(MT6358_BUCK_VGPU_CON0, MT6358_BUCK_VGPU_ELR0,
                       GPU_VOLTAGE_UV, "vgpu");
    if (rc) return rc;
    rc = pmic_set_rail(MT6358_LDO_VSRAM_GPU_CON0, MT6358_LDO_VSRAM_CON3,
                       GPU_VOLTAGE_UV, "vsram_gpu");
    if (rc) return rc;

    rc = mtcmos_power_on(MFG0_PWR_CON, MFG0_PWR_STA_MASK, "mfg0");
    if (rc) return -3;
    rc = mtcmos_power_on(MFG1_PWR_CON, MFG1_PWR_STA_MASK, "mfg1");
    if (rc) return -4;
    mfg1_clear_protection();
    if (mfg_ref_clock_on()) {
        shim_logf("GPU: mfg_ref clock is gated");
        return -2;
    }
    rc = mtcmos_power_on(MFG2_PWR_CON, MFG2_PWR_STA_MASK, "mfg2");
    if (rc) return -5;
    rc = mtcmos_power_on(MFG3_PWR_CON, MFG3_PWR_STA_MASK, "mfg3");
    if (rc) return -6;

    rc = mfg_main_clock_on();
    if (rc) return rc;
    shim_logf("GPU: power after STA=%x/%x",
              (u64)rd32(gpu.sleep + PWR_STATUS),
              (u64)rd32(gpu.sleep + PWR_STATUS_2ND));
    return 0;
}

static int parse_platform(const fdt_u8 *dtb, u32 dtb_size)
{
    struct fdt_view fdt;
    struct fdt_node node;
    fdt_u64 base = 0, size = 0;
    int rc = fdt_open(&fdt, dtb, dtb_size);
    if (rc) {
        shim_logf("GPU: FDT open failed rc=%d", (u64)(-rc));
        return rc;
    }

    rc = fdt_find_compatible(&fdt, "mediatek,mali", &node);
    if (rc) { shim_logf("GPU: mali node not found"); return -10; }
    rc = fdt_node_reg64(&fdt, &node, 0, &base, &size);
    if (rc || size < 0x4000u) { shim_logf("GPU: mali reg invalid rc=%d", (u64)(-rc)); return -11; }
    gpu.base = base;

    rc = fdt_find_compatible(&fdt, "mediatek,gpufreq", &node);
    if (rc) { shim_logf("GPU: gpufreq node not found"); return -12; }
    rc = fdt_node_reg64(&fdt, &node, "mfg_top_config", &base, &size);
    if (rc) return -13;
    gpu.mfg_top = base;
    rc = fdt_node_reg64(&fdt, &node, "sleep", &base, &size);
    if (rc) return -14;
    gpu.sleep = base;
    rc = fdt_node_reg64(&fdt, &node, "infracfg_ao", &base, &size);
    if (rc) return -15;
    gpu.infracfg_ao = base;
    rc = fdt_node_reg64(&fdt, &node, "topckgen", &base, &size);
    if (rc) return -16;
    gpu.topckgen = base;

    rc = fdt_find_compatible(&fdt, "mediatek,apmixed", &node);
    if (rc) { shim_logf("GPU: apmixed node not found"); return -17; }
    rc = fdt_node_reg64(&fdt, &node, 0, &base, &size);
    if (rc || size < 0x278u) return -18;
    gpu.apmixed = base;

    rc = fdt_find_compatible(&fdt, "mediatek,mt6789-pwrap", &node);
    if (rc) { shim_logf("GPU: pwrap node not found"); return -19; }
    rc = fdt_node_reg64(&fdt, &node, 0, &base, &size);
    if (rc || size < 0x1000u) return -20;
    gpu.pwrap = base;

    struct fdt_node pmic;
    if (!fdt_find_compatible(&fdt, "mediatek,mt6366", &pmic))
        shim_logf("GPU: PMIC MT6366 node present");
    else
        shim_logf("GPU: PMIC node not found, assuming MT6358 register layout");

    shim_logf("GPU: DT mali=%x mfg=%x sleep=%x infra_ao=%x topckgen=%x",
              gpu.base, gpu.mfg_top, gpu.sleep, gpu.infracfg_ao, gpu.topckgen);
    shim_logf("GPU: DT apmixed=%x pwrap=%x", gpu.apmixed, gpu.pwrap);
    return 0;
}

int gpu_bringup(const fdt_u8 *dtb, u32 dtb_size)
{
    if (gpu_ready) return 0;
    shim_logf("GPU: bring-up start");

    u64 sctlr;
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    shim_logf("GPU: SCTLR_EL1=%w", sctlr);

    int rc = parse_platform(dtb, dtb_size);
    if (rc) {
        shim_logf("GPU: platform parse failed rc=%d", (u64)(-rc));
        return rc;
    }

    rc = gpu_power_and_clock();
    if (rc) {
        shim_logf("GPU: power/clock sequence failed rc=%d", (u64)(-rc));
        return rc;
    }

    gpu_disable_acp();

    rc = gpu_soft_reset();
    if (rc) return rc;
    gpu_read_features();
    gpu_apply_g57_quirks();
    rc = gpu_power_units_on();
    if (rc) return rc;
    rc = mmu_init();
    if (rc) return rc;

    /*
     * Run a battery of job configurations so one boot yields many data
     * points: job type, JS slot, index/barrier, flush-reduction, START_MMU,
     * affinity and priority.  Every case logs done/err, JS_STATUS, the MMU
     * fault (if any) and the write-value readback.
     */
    /* The job battery and the 512x512 probes cost several seconds.  A panel
     * build skips them entirely: the image has to appear within about a
     * second of boot.  `!PANEL_DEMO` is a compile-time constant, so the whole
     * block below is discarded in that build. */
    int wins = 0;
    if (!PANEL_DEMO) {
        for (u32 i = 0; i < ARRAY_SIZE(job_cases); i++) {
            struct job_result r;
            gpu_run_case(&job_cases[i], &r);
            shim_logf("GPU: T %s done=%d err=%d raw=%x js=%x mmu=%x rb=%x",
                      job_cases[i].name, (u64)r.done, (u64)r.err,
                      (u64)r.rawstat, (u64)r.js_status,
                      (u64)r.mmu_rawstat, r.readback);
            if (r.mmu_rawstat)
                shim_logf("GPU: T %s fault=%x addr=%x:%x tail=%x",
                          job_cases[i].name, (u64)r.fault_status,
                          (u64)r.fault_hi, (u64)r.fault_lo,
                          (u64)rd32(gpu.base + JS_TAIL_LO(job_cases[i].js)));
            if (r.done && !r.err) wins++;
        }
        shim_logf("GPU: test summary %d/%d completed", (u64)wins,
                  (u64)ARRAY_SIZE(job_cases));

        /* The matrix starts with the plain baseline (s1_full), so it subsumes
         * the single triangle test; run it first so its lines are logged even
         * if the pstore ring is later overrun.  The two single tests follow as
         * a reference against the previous boots. */
        gpu_triangle_matrix7();
        gpu_fragment_clear();
        gpu_triangle();
    }

#if PANEL_DEMO
    /* Real-display milestone: the same job that the matrix validated, but
     * pointed at the panel framebuffer the console already owns. */
    gpu_panel_demo();
#endif
    return -30;
}

#if PANEL_DEMO
/*
 * Draw the triangle on the phone's real display and keep it there briefly.
 *
 * The hold is short (PANEL_HOLD seconds, one by default) so a bring-up boot
 * does not sit on the image: the bootloader retries slot B several times and
 * every retry would otherwise hold the panel for the full timeout.
 *
 * The panel framebuffer is the console's: 1080x2436, stride 4352, ARGB32 in
 * memory (the render-target descriptor already produces that layout, which is
 * why the 512x512 probes read back 0xff4d1a -> R=0xff G=0x4d B=0x1a).
 * Console output is switched off before the draw so no text lands on top.
 */
#define PANEL_WDT_BASE        0x10007000UL
#define PANEL_WDT_RESTART_REG 0x08u
#define PANEL_WDT_RESTART_KEY 0x1971u

/* Seconds the image stays on the panel before the PSCI warm reset.  Override
 * with `make PANEL_HOLD=<n>` when a longer look is needed. */
#ifndef PANEL_HOLD
#define PANEL_HOLD 1u
#endif

static void panel_hold(u32 seconds)
{
    volatile u32 *w = (volatile u32 *)PANEL_WDT_BASE;
    u64 freq, now;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
    const u64 deadline = now + freq * (u64)seconds;

    for (;;) {
        w[PANEL_WDT_RESTART_REG / 4] = PANEL_WDT_RESTART_KEY;
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
        if (now >= deadline) break;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void gpu_panel_demo(void)
{
    static const struct tri_var demo = {
        .name = "panel", .sections = TRI_S_ALL, .slot = 1, .envbits = 0x3f,
        .ds = 1, .panel = 1, .hdump = 1,
    };

    log_console_enabled = 0;
    shim_logf("GPU: PANEL demo %dx%d stride=%d base=%x bytes=%d",
              (u64)PANEL_W, (u64)PANEL_H, (u64)PANEL_STRIDE,
              (u64)PANEL_FB_BASE, PANEL_BYTES);
    tri_case(&demo);
    shim_logf("GPU: PANEL demo done, holding %d s", (u64)PANEL_HOLD);
    panel_hold(PANEL_HOLD);
    shim_logf("GPU: PANEL hold over");
}
#endif
