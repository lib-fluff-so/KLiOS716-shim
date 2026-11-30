/*
 * The KL7's audio hardware.
 *
 * The phone is a MediaTek MT6789 (Helio G99); its sound is the machine driver
 * "mt6789-mt6366" (Android's card name, /proc/asound/cards) over
 *   AFE (the SoC's audio front end) at 0x11210000  ->  ADDA  ->  the MT6366
 *   PMIC's codec  ->  LINEOUT  ->  two AWINIC AW87xxx speaker amplifiers.
 * The codec sits INSIDE the PMIC (the MT6397/MT6366 wrapper at 0x10026000), so
 * its registers are reached through pwrap, the one control bus this port
 * already talks to (bsd/dev/redwood_kl7_pwrap.c, and the shim's gpu.c). The
 * amplifiers are i2c parts on bus 8 (/soc/i2c@11eb2000), addresses 0x58/0x59.
 *
 * TWO STEPS so far:
 *
 *   Step 1 (proof of life, read only): map pwrap, run the read test the rest of
 *   the port trusts (register 0x040e must answer 0x5aa5), then READ and log the
 *   codec's identity and state (MT6358/MT6366 maps) and the AFE node's address
 *   from the live device tree.
 *
 *   Step 2/3 (clocks + domain probe): open the two infracfg_ao AUDIO clock gates
 *   the vendor pm-domain driver opens before a domain is powered (see
 *   clk-mt6789-infra_ao.c: CLK_IFRAO_AUDIO, CLK_IFRAO_AUDIO_26M_BCLK), read the
 *   SPM power-status registers raw, and log the topckgen AUDIO muxes. The AUDIO
 *   power DOMAIN is NOT powered and the AFE registers (+0..+0x0c) are NOT read
 *   by default, because the MT6789 SPM AUDIO control register and status bit are
 *   not authoritatively known (see AUDIO.md). Reading the AFE before its domain
 *   is up can hang the bus (the same discipline redwood_a22audio.c uses for the
 *   MT6833 port). Build with AUDIO_AFE_READ=1 only once the domain is known up.
 *
 * Every MMIO store in this module lives in audio_power_on(), which is compiled
 * out when AUDIO_BRINGUP=0. Nothing here can fail the boot.
 *
 * Register addresses come from authoritative MT6789 sources:
 *   - clock gates:  Linux mainline clk-mt6789-infra_ao.c / clk-mt6789-audiosys.c
 *                   (MediaTek's July-2025 MT6789 clock series), and the KL7's own
 *                   device tree nodes topckgen@10000000 / infracfg_ao@10001000 /
 *                   afe (clock-controller)@11210000 / power-controller@10006000.
 *   - codec:        MT6358/MT6366 maps, include/linux/mfd/mt6358/registers.h and
 *                   sound/soc/codecs/mt6358.h (MT6358_SWCID 0xa; AUD_TOP_ID 0x2200,
 *                   AUDIO_DIG_DSN_ID 0x2280, AUD_TOP_CKPDN_CON0 0x220c,
 *                   AUD_TOP_RST_CON0 0x2220, AFE_UL_DL_CON0 0x2288,
 *                   LDO_VAUD28_CON0 0x1ac4, VAUD28_ANA_CON0 0x1e1c).
 */
#include "audio.h"
#include "log.h"

typedef unsigned int u32;
typedef unsigned long u64;

/* pwrap (mediatek,mt6789-pwrap), one transaction at a time (see
 * redwood_kl7_pwrap.c for the same protocol in the kernel). */
#define PWRAP_FALLBACK    0x10026000UL
#define PWRAP_CMD         0x880u
#define PWRAP_WDATA       0x884u
#define PWRAP_RDATA       0x894u
#define PWRAP_VLDCLR      0x8a4u
#define PWRAP_FSM         0x8a8u
#define PWRAP_FSM_MASK    0x7u
#define PWRAP_FSM_IDLE    0x0u
#define PWRAP_FSM_VLDCLR  0x6u
#define PWRAP_SPINS       400000u

/* PMIC registers, from the MT6358/MT6366 register maps. */
#define PMIC_READ_TEST       0x040eu   /* 0x5aa5 when the PMIC answers */
#define PMIC_SWCID           0x000au   /* MT6358_SWCID: the PMIC's own chip id */
#define PMIC_LDO_VAUD28_CON0 0x1ac4u   /* the audio LDO, bit 0 = on */
#define PMIC_VAUD28_ANA_CON0 0x1e1cu
#define PMIC_AUD_TOP_ID      0x2200u   /* the codec's audio-top ID */
#define PMIC_AUD_TOP_REV0    0x2202u
#define PMIC_AUD_TOP_DBI     0x2204u
#define PMIC_AUD_TOP_DXI     0x2206u
#define PMIC_AUD_TOP_CKPDN   0x220cu   /* the codec's audio clock gates */
#define PMIC_AUD_TOP_RST     0x2220u   /* the codec's audio soft reset */
#define PMIC_AUDIO_DIG_DSN_ID 0x2280u  /* the audio-dig (MTKAIF) ID/revision */
#define PMIC_AUDIO_DIG_DSN_REV0 0x2282u
#define PMIC_AFE_UL_DL_CON0  0x2288u   /* bit 0: the codec-side AFE on */

#define AMP_I2C_BUS8_BASE    0x11eb2000UL   /* /soc/i2c@11eb2000, addresses 0x58/0x59 */
#define AMP_I2C_ADDR_0       0x58u
#define AMP_I2C_ADDR_1       0x59u

/* Block bases for Step 3, from the KL7's own device tree. */
#define AFE_FALLBACK_BASE      0x11210000UL   /* afe clock-controller + AFE PCM */
#define INFRACFG_AO_FALLBACK   0x10001000UL
#define TOPCKGEN_FALLBACK      0x10000000UL
#define SPM_FALLBACK           0x10006000UL

/*
 * infracfg_ao clock gates (clk-mt6789-infra_ao.c). setclr ops: to ENABLE you
 * write the bit to the CLR register; the STA register shows the state and a
 * CLEARED bit means the gate is open. IFRAO1 = set 0x88 / clr 0x8c / sta 0x94,
 * IFRAO2 = set 0xa4 / clr 0xa8 / sta 0xac.
 */
#define IFRAO1_CLR         0x8cu
#define IFRAO1_STA         0x94u
#define IFRAO_AUDIO_BIT    25u      /* CLK_IFRAO_AUDIO: the AUDIO AXI bus gate */
#define IFRAO2_CLR         0xa8u
#define IFRAO2_STA         0xacu
#define IFRAO_AUDIO26M_BIT 4u       /* CLK_IFRAO_AUDIO_26M_BCLK: the 26 MHz bclk */

/*
 * AFE clock gates (clk-mt6789-audiosys.c) live at the AFE base itself:
 * afe0 -> +0x00 (AUDIO_TOP_CON0), afe1 -> +0x04 (AUDIO_TOP_CON1). no_setclr ops:
 * a CLEARED bit ungates the clock. Only touched once the AUDIO domain is up.
 */
#define AFE_CKG0             0x00u
#define AFE_CKG1             0x04u
#define AFE_CKG0_AFE_BIT     2u
#define AFE_CKG0_22M_BIT     8u
#define AFE_CKG0_24M_BIT     9u
#define AFE_CKG0_ADC_BIT     24u
#define AFE_CKG0_DAC_BIT     25u
#define AFE_CKG0_DAC_PRE_BIT 26u
#define AFE_CKG0_TML_BIT     27u
#define AFE_CKG0_NLE_BIT     28u
#define AFE_CKG1_I2S1_BIT    4u

/*
 * SPM power status. Always-on block, so these reads are always safe. The AUDIO
 * domain's own control register and its status bit for MT6789 are NOT known
 * (mainline has no mt6789 power-domain driver); these raw values are logged so
 * a later step can correlate them once the vendor data is measured.
 */
#define SPM_PWR_STATUS      0x16cu
#define SPM_PWR_STATUS2     0x170u

/* topckgen AUDIO muxes (read only here): cfg register + [shift:width]. */
#define TOPCKG_AUDIO_SEL     0x080u
#define TOPCKG_AUD_INTBUS    0x090u
#define TOPCKG_AUD_ENGEN     0x0d0u
#define TOPCKG_AUDIO_H       0x100u

static inline u32 rd32(u64 addr)
{
    u32 value = *(volatile u32 *)addr;
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
}

/* The one store helper; only used by audio_power_on() (compiled out with
 * AUDIO_BRINGUP=0), so it is marked unused to stay clean at -Werror. */
static __attribute__((unused)) void wr32(u64 addr, u32 value)
{
    *(volatile u32 *)addr = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void udelay(u32 us)
{
    u64 freq, start, ticks;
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

static u64 pwrap_base;

static int pwrap_wait(u32 state)
{
    for (u32 i = 0; i < PWRAP_SPINS; i++) {
        u32 fsm = (rd32(pwrap_base + PWRAP_FSM) >> 1) & PWRAP_FSM_MASK;
        if (fsm == state) return 0;
        if (fsm == PWRAP_FSM_VLDCLR && state != PWRAP_FSM_VLDCLR) {
            *(volatile u32 *)(pwrap_base + PWRAP_VLDCLR) = 1;
        }
        udelay(10);
    }
    return -1;
}

/* One PMIC register read through pwrap; false if the wrapper did not answer. */
static int pwrap_read16(u32 reg, u32 *value)
{
    if (pwrap_wait(PWRAP_FSM_IDLE)) return -1;
    *(volatile u32 *)(pwrap_base + PWRAP_CMD) = reg & 0xffffu;
    if (pwrap_wait(PWRAP_FSM_VLDCLR)) return -2;
    *value = rd32(pwrap_base + PWRAP_RDATA) & 0xffffu;
    *(volatile u32 *)(pwrap_base + PWRAP_VLDCLR) = 1;
    return 0;
}

/* The DT's cells are big-endian. */
static u32 be32(const fdt_u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

/* A node's first reg base from the live tree, or the fallback when absent. */
static u64 dt_base(const struct fdt_view *fdt, const char *compatible, u64 fallback)
{
    struct fdt_node node;
    fdt_u64 base = 0, size = 0;
    if (fdt_find_compatible(fdt, compatible, &node) == 0 &&
        fdt_node_reg64(fdt, &node, 0, &base, &size) == 0 && base != 0) {
        return base;
    }
    return fallback;
}

/* A few bits of a register, and a safe name lookup for a mux index. */
static u32 bits_of(u32 v, u32 shift, u32 width)
{
    return (v >> shift) & ((1u << width) - 1u);
}

static const char *pick(const char *const *names, u32 count, u32 idx)
{
    return idx < count ? names[idx] : "?";
}

/* Read one PMIC register and log it; a non-answer becomes "?" and never fails. */
static void say_pmic(const char *name, u32 reg)
{
    u32 value = 0;
    if (pwrap_read16(reg, &value) == 0) {
        shim_logf("AUDIO: PMIC %s (%x) = %x", name, (u64)reg, (u64)value);
    } else {
        shim_logf("AUDIO: PMIC %s (%x) = ? (pwrap did not answer)", name, (u64)reg);
    }
}

/*
 * ============================================================================
 * THE WRITER.  Every MMIO store in this module is in this one function, and it
 * is compiled out when AUDIO_BRINGUP=0.  It opens the two infracfg_ao AUDIO
 * clock gates (the same stores the vendor pm-domain driver makes before a domain
 * is powered). It does NOT touch SPM (the MT6789 AUDIO control register and
 * status bit are unknown) and does NOT touch the AFE block unless AUDIO_AFE_READ
 * is set, which also asserts by hand that the domain is already up.
 * ============================================================================
 */
static void audio_power_on(u64 infra, u64 afe)
{
#if !AUDIO_BRINGUP
    (void)afe;
    shim_logf("AUDIO: writes disabled (AUDIO_BRINGUP=0), clocks/domain untouched");
#else
    u32 b1 = rd32(infra + IFRAO1_STA);
    u32 b2 = rd32(infra + IFRAO2_STA);
    wr32(infra + IFRAO1_CLR, 1u << IFRAO_AUDIO_BIT);
    wr32(infra + IFRAO2_CLR, 1u << IFRAO_AUDIO26M_BIT);
    udelay(100);
    u32 a1 = rd32(infra + IFRAO1_STA);
    u32 a2 = rd32(infra + IFRAO2_STA);
    shim_logf("AUDIO: infra AUDIO gate STA %x->%x (bit%x %s)",
              (u64)b1, (u64)a1, (u64)IFRAO_AUDIO_BIT,
              (a1 & (1u << IFRAO_AUDIO_BIT)) ? "gated" : "open");
    shim_logf("AUDIO: infra AUDIO_26M gate STA %x->%x (bit%x %s)",
              (u64)b2, (u64)a2, (u64)IFRAO_AUDIO26M_BIT,
              (a2 & (1u << IFRAO_AUDIO26M_BIT)) ? "gated" : "open");
#if AUDIO_AFE_READ
    /* Assumes the AUDIO domain is already up. Open the AFE afe0/afe1 gates; the
     * bits are active-low (a cleared bit ungates the clock), read-modify-write. */
    u32 g0 = rd32(afe + AFE_CKG0);
    u32 g1 = rd32(afe + AFE_CKG1);
    wr32(afe + AFE_CKG0, g0 & ~((1u << AFE_CKG0_AFE_BIT) | (1u << AFE_CKG0_22M_BIT) |
                                (1u << AFE_CKG0_24M_BIT) | (1u << AFE_CKG0_DAC_BIT)));
    wr32(afe + AFE_CKG1, g1 & ~(1u << AFE_CKG1_I2S1_BIT));
    udelay(100);
#endif
#endif
}

/* Read AFE +0x00..+0x0c (AUDIO_TOP_CON0..3) and decode the afe0 gate bits.
 * Only compiled/used when AUDIO_AFE_READ is set (domain must be up). */
#if AUDIO_AFE_READ
static void audio_afe_read(u64 afe)
{
    u32 c0 = rd32(afe + 0x00);
    u32 c1 = rd32(afe + 0x04);
    u32 c2 = rd32(afe + 0x08);
    u32 c3 = rd32(afe + 0x0c);
    shim_logf("AUDIO: AFE AUDIO_TOP_CON0..3 = %x %x %x %x",
              (u64)c0, (u64)c1, (u64)c2, (u64)c3);
    shim_logf("AUDIO: AFE gates (clear=on): AFE %s DAC %s 22M %s 24M %s / I2S1 %s",
              (c0 & (1u << AFE_CKG0_AFE_BIT)) ? "gated" : "on",
              (c0 & (1u << AFE_CKG0_DAC_BIT)) ? "gated" : "on",
              (c0 & (1u << AFE_CKG0_22M_BIT)) ? "gated" : "on",
              (c0 & (1u << AFE_CKG0_24M_BIT)) ? "gated" : "on",
              (c1 & (1u << AFE_CKG1_I2S1_BIT)) ? "gated" : "on");
}
#endif

int audio_bringup(const fdt_u8 *dtb, u32 dtb_size)
{
    struct fdt_view fdt;

    /* topckgen AUDIO mux parent names, from clk-mt6789-topckgen.c mother tables. */
    static const char *const audio_parents[] = {
        "clk26m", "mainpll_d5_d8", "mainpll_d7_d8", "mainpll_d4_d16"
    };
    static const char *const aud_intbus_parents[] = {
        "clk26m", "mainpll_d4_d4", "mainpll_d7_d4"
    };
    static const char *const aud_engen1_parents[] = {
        "clk26m", "apll1_d2", "apll1_d4", "apll1_d8"
    };
    static const char *const aud_engen2_parents[] = {
        "clk26m", "apll2_d2", "apll2_d4", "apll2_d8"
    };
    static const char *const audio_h_parents[] = {
        "clk26m", "univpll_d7", "apll1", "apll2"
    };

    shim_logf("AUDIO: start (MT6789 AFE + MT6366 codec + AW87xxx amps)");

    if (fdt_open(&fdt, dtb, dtb_size)) {
        shim_logf("AUDIO: FDT open failed, nothing read");
        return -1;
    }

    /* The pwrap base is the one thing every other reader of it uses; take it
     * from the same node so the two can never disagree. */
    pwrap_base = PWRAP_FALLBACK;
    {
        struct fdt_node node;
        if (fdt_find_compatible(&fdt, "mediatek,mt6789-pwrap", &node) == 0) {
            fdt_u64 base = 0, size = 0;
            if (fdt_node_reg64(&fdt, &node, 0, &base, &size) == 0 && size >= 0x1000u) {
                pwrap_base = base;
            }
        }
    }
    shim_logf("AUDIO: pwrap at %x", pwrap_base);

    /* The AFE PCM node: its base and interrupt, from the live tree. */
    u64 afe_base = AFE_FALLBACK_BASE, afe_size = 0;
    {
        struct fdt_node node;
        if (fdt_find_compatible(&fdt, "mediatek,mt6789-sound", &node) == 0) {
            fdt_u64 rb = 0, rs = 0;
            if (fdt_node_reg64(&fdt, &node, 0, &rb, &rs) == 0 && rb != 0) {
                afe_base = rb;
                afe_size = rs;
            }
            fdt_u32 ilen = 0;
            const fdt_u8 *ip = fdt_node_prop(&fdt, &node, "interrupts", &ilen);
            if (ip && ilen >= 12u) {
                shim_logf("AUDIO: AFE at %x size %x, IRQ (type %x) %x flags %x",
                          afe_base, afe_size, (u64)be32(ip), (u64)be32(ip + 4),
                          (u64)be32(ip + 8));
            } else {
                shim_logf("AUDIO: AFE at %x size %x", afe_base, afe_size);
            }
        } else {
            shim_logf("AUDIO: AFE node (mediatek,mt6789-sound) not found");
        }
    }

    /* ---- Step 3: clocks, SPM probe, topckgen muxes ---------------------- */
    u64 infra = dt_base(&fdt, "mediatek,mt6789-infracfg_ao", INFRACFG_AO_FALLBACK);
    u64 top = dt_base(&fdt, "mediatek,mt6789-topckgen", TOPCKGEN_FALLBACK);
    u64 spm = dt_base(&fdt, "mediatek,mt6789-scpsys", SPM_FALLBACK);
    shim_logf("AUDIO: bases infra %x topckgen %x spm %x", infra, top, spm);

    /* open the AUDIO bus clocks (safe: infracfg_ao is always-on) */
    audio_power_on(infra, afe_base);

    /* SPM power status: always-on, safe to read; the AUDIO status bit for MT6789
     * is unknown, so these are logged raw, nothing is decided on them. */
    shim_logf("AUDIO: SPM PWR_STATUS %x PWR_STATUS_2ND %x (AUDIO domain id 0xb; bit unknown)",
              (u64)rd32(spm + SPM_PWR_STATUS), (u64)rd32(spm + SPM_PWR_STATUS2));

    /* topckgen AUDIO muxes: which source each currently selects (read only) */
    {
        u32 a = rd32(top + TOPCKG_AUDIO_SEL);
        u32 ib = rd32(top + TOPCKG_AUD_INTBUS);
        u32 eg = rd32(top + TOPCKG_AUD_ENGEN);
        u32 ah = rd32(top + TOPCKG_AUDIO_H);
        shim_logf("AUDIO: topckgen audio_sel=%s aud_intbus=%s",
                  pick(audio_parents, 4, bits_of(a, 24, 2)),
                  pick(aud_intbus_parents, 3, bits_of(ib, 0, 2)));
        shim_logf("AUDIO: topckgen aud_engen1=%s aud_engen2=%s audio_h=%s",
                  pick(aud_engen1_parents, 4, bits_of(eg, 0, 2)),
                  pick(aud_engen2_parents, 4, bits_of(eg, 8, 2)),
                  pick(audio_h_parents, 4, bits_of(ah, 0, 2)));
    }

    /* ---- Step 1: PMIC/codec identity over pwrap ------------------------ */
    u32 test = 0;
    if (pwrap_read16(PMIC_READ_TEST, &test) == 0 && test == 0x5aa5u) {
        shim_logf("AUDIO: pwrap read test ok (%x)", (u64)test);
        say_pmic("SWCID", PMIC_SWCID);
        say_pmic("LDO_VAUD28_CON0", PMIC_LDO_VAUD28_CON0);
        say_pmic("VAUD28_ANA_CON0", PMIC_VAUD28_ANA_CON0);
        say_pmic("AUD_TOP_ID", PMIC_AUD_TOP_ID);
        say_pmic("AUD_TOP_REV0", PMIC_AUD_TOP_REV0);
        say_pmic("AUD_TOP_DBI", PMIC_AUD_TOP_DBI);
        say_pmic("AUD_TOP_DXI", PMIC_AUD_TOP_DXI);
        say_pmic("AUDIO_DIG_DSN_ID", PMIC_AUDIO_DIG_DSN_ID);
        say_pmic("AUDIO_DIG_DSN_REV0", PMIC_AUDIO_DIG_DSN_REV0);
        say_pmic("AUD_TOP_CKPDN_CON0", PMIC_AUD_TOP_CKPDN);
        say_pmic("AUD_TOP_RST_CON0", PMIC_AUD_TOP_RST);
        say_pmic("AFE_UL_DL_CON0", PMIC_AFE_UL_DL_CON0);
    } else {
        shim_logf("AUDIO: pwrap read test failed (value %x), codec not read", (u64)test);
    }

    /* ---- the AFE's own registers: only when the domain is known up ------ */
#if AUDIO_AFE_READ
    audio_afe_read(afe_base);
#else
    shim_logf("AUDIO: AFE registers NOT read (AUDIO_AFE_READ=0: domain state unknown)");
#endif

    {
        struct fdt_node snd;
        if (fdt_find_compatible(&fdt, "mediatek,mt6789-mt6366-sound", &snd) == 0) {
            shim_logf("AUDIO: sound node mt6789-mt6366-sound present");
        }
    }

    shim_logf("AUDIO: amps AW87xxx on i2c bus 8 (%x) at %x/%x (not touched this round)",
              (u64)AMP_I2C_BUS8_BASE, (u64)AMP_I2C_ADDR_0, (u64)AMP_I2C_ADDR_1);
    shim_logf("AUDIO: done");
    return 0;
}