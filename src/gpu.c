#include "gpu.h"
#include "log.h"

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
#define AS_COMMAND_FLUSH_MEM    0x05u
#define AS_STATUS_AS_ACTIVE     0x01u

#define AS_TRANSTAB_MODE_TABLE  0x03u
#define AS_TRANSTAB_READ_INNER  0x04u
#define AS_TRANSTAB_SHARE_OUTER 0x10u
#define MALI_MEMATTR            0x888d88u

#define LPAE_TABLE_DESC         0x003u
#define LPAE_LEAF_DESC          0x001u
#define LPAE_ATTR_NC            0x000u
#define LPAE_SH_OS              0x200u
#define LPAE_nG                 0x800u
#define LPAE_AP_UNPRIV          0x040u
#define LPAE_AP_RDONLY          0x080u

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

#define TIMEOUT_STEPS            2000u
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
    u64 flags = LPAE_LEAF_DESC | LPAE_SH_OS | LPAE_nG | LPAE_AP_UNPRIV;
    if (!writable) flags |= LPAE_AP_RDONLY;
    return (pa & ~(MALI_BLOCK_2M - 1u)) | flags;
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

    wr32(gpu.base + AS_LOCKADDR_LO(0), 27u);
    wr32(gpu.base + AS_LOCKADDR_HI(0), 0);
    if (mmu_command(AS_COMMAND_FLUSH_MEM)) return -4;

    u64 transtab = pgd | AS_TRANSTAB_MODE_TABLE |
                   AS_TRANSTAB_READ_INNER | AS_TRANSTAB_SHARE_OUTER;
    wr32(gpu.base + AS_TRANSTAB_LO(0), (u32)transtab);
    wr32(gpu.base + AS_TRANSTAB_HI(0), (u32)(transtab >> 32));
    wr32(gpu.base + AS_MEMATTR_LO(0), MALI_MEMATTR & 0xffffffffu);
    wr32(gpu.base + AS_MEMATTR_HI(0), (u32)((u64)MALI_MEMATTR >> 32));
    if (mmu_command(AS_COMMAND_UPDATE)) return -5;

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

    shim_logf("GPU: page tables PGD=%x PUD=%x PMD=%x PTE=%x scratch=%x",
              (u64)page_tables[0], (u64)page_tables[1],
              (u64)page_tables[2], (u64)page_tables[3],
              (u64)gpu_scratch);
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

    rc = gpu_soft_reset();
    if (rc) return rc;
    gpu_read_features();
    gpu_apply_g57_quirks();
    rc = gpu_power_units_on();
    if (rc) return rc;
    rc = mmu_init();
    if (rc) return rc;

    gpu_ready = 1;
    shim_logf("GPU: bring-up complete");
    return 0;
}
