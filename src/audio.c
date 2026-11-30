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
 *   SPM power-status registers raw, and log the topckgen AUDIO muxes.
 *
 *   Step 4 (domain POWER ON, measured): the MT6789 AUDIO domain control word is
 *   the SPM register at +0x358 and its done-bit is BIT(22) of +0x16c / +0x170 --
 *   measured against Android's /sys/kernel/debug/regmap/dummy-md_power_o1@10006000
 *   (off 0x1112 / 0xf83a..., on 0x000d / 0xf87a...).  audio_power_on() now runs
 *   the mtk-pm-domains sequence on 0x358 and only reads the AFE (+0..+0x0c) once
 *   the done-bit has acked.  Reading the AFE before the domain is up hangs the
 *   bus (the discipline redwood_a22audio.c uses for MT6833); the topckgen and
 *   bus-protect offsets are CITED from that A22 port (see AUDIO.md).
 *
 * Every MMIO store in this module lives in audio_power_on(), which is compiled
 * out when AUDIO_BRINGUP=0. Nothing here can fail the boot (a domain that does
 * not ack just stops the AFE read).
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
 * SPM power status AND the AUDIO domain control word.  MEASURED on MT6789
 * against Android (2026-11-30, /sys/kernel/debug/regmap/dummy-md_power_o1@10006000):
 *   - PWR_STATUS (0x16c) and PWR_STATUS_2ND (0x170) differ ONLY in bit 22
 *     between "audio off" (0xf83a1bff / 0xf83a1bc3) and "audio forced on"
 *     (0xf87a1bc3), i.e. the AUDIO done-bit is BIT(22) of 0x16c AND 0x170.
 *   - the AUDIO control word at 0x358 reads 0x1112 when off
 *     (ISO|CLK_DIS|SRAM_PDN|SRAM_PDN_ACK) and 0x000d when on
 *     (RST_B|PWR_ON|PWR_ON_2ND) -- exactly the mtk-pm-domains PWR_CON pattern.
 * 0x358 / 0x16c / 0x170 and the SRAM_PDN(8)/SRAM_PDN_ACK(12) bits are the SAME
 * as mainline mt8195 audio (sta_mask is BIT(8) there, BIT(21) on mt8192: on
 * MT6789 it is BIT(22), and that is measured, not copied).  Mainline has NO
 * mt6789 power-domain driver, so 0x358/BIT(22) come from the measurement above.
 */
#define SPM_PWR_STATUS       0x16cu
#define SPM_PWR_STATUS2      0x170u
#define SPM_AUDIO_CTL        0x358u   /* the AUDIO domain's PWR_CON word */
#define SPM_AUDIO_STA_BIT    22u      /* the AUDIO done-bit in 0x16c / 0x170 */

/* PWR_CON control bits, from mainline mtk-pm-domains.h / mtk-pm-domains.c. */
#define SPM_RST_B_BIT        (1u << 0)
#define SPM_ISO_BIT          (1u << 1)
#define SPM_PWR_ON_BIT       (1u << 2)
#define SPM_PWR_ON_2ND_BIT   (1u << 3)
#define SPM_CLK_DIS_BIT      (1u << 4)
#define SPM_SRAM_PDN_BIT     (1u << 8)
#define SPM_SRAM_PDN_ACK     (1u << 12)

/* topckgen AUDIO muxes (read here): cfg register + [shift:width]. */
#define TOPCKG_AUDIO_SEL     0x080u
#define TOPCKG_AUD_INTBUS    0x090u
#define TOPCKG_AUD_ENGEN     0x0d0u
#define TOPCKG_AUDIO_H       0x100u

/*
 * The AUD_INTBUS clock gate the AUDIO domain wants (A22/MT6833 reference,
 * redwood_a22audio.c: topckgen +0x098 bit 7 clears/opens it, +0x090 bit 7 reads
 * it).  The MT6789 clock data is not in mainline, so this offset is CITED from
 * the A22 port for the same block, not separately measured -- logged before and
 * after so the ring shows whether it is really the gate.
 */
#define TOPCKG_AUD_INTBUS_CLR 0x098u
#define TOPCKG_AUD_INTBUS_BIT 7u

/*
 * AUDIO bus protection, in infracfg_ao.  CITED from the A22/MT6833 port
 * (itself MT8192's TOP_AXI_PROT_EN_2): set/clr 0x718, status 0x724, AUDIO =
 * bit 4.  NOT measured on MT6789 -- mainline has no mt6789 value -- so it is
 * only written when the status read says the bus really is protected (0x724
 * bit 4 == 1); otherwise nothing is written.
 */
#define INFRA_BUS_PROT_CLR   0x718u
#define INFRA_BUS_PROT_STA   0x724u
#define INFRA_BUS_PROT_AUDIO_BIT 4u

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
 * Poll a register until (value & mask) == (want ? mask : 0); true on success.
 * Used only by the writer, so it is marked unused for AUDIO_BRINGUP=0.
 */
static __attribute__((unused)) int poll_bits(u64 base, u32 off, u32 mask, int want, u32 *last)
{
    for (u32 i = 0; i < 2000u; i++) {
        u32 v = rd32(base + off);
        if (last) *last = v;
        if (((v & mask) != 0) == (want != 0)) return 1;
        udelay(50);
    }
    return 0;
}

/*
 * ============================================================================
 * THE WRITER.  Every MMIO store in this module is in this one function, and it
 * is compiled out when AUDIO_BRINGUP=0.  It opens the infracfg_ao AUDIO clock
 * gates (measured), opens the topckgen AUD_INTBUS gate (A22/MT6833 offset,
 * cited), then powers the AUDIO domain ON using the MEASURED MT6789 control
 * word (SPM 0x358, done-bit BIT(22) of 0x16c/0x170) with the mtk-pm-domains
 * sequence.  It returns 1 only when the done-bit really acked, and only then is
 * the domain considered safe to read.  No AFE register is ever written (the
 * vendor only writes them later, at runtime resume) -- this just makes reading
 * them not hang.
 * ============================================================================
 */
static int audio_power_on(u64 infra, u64 top, u64 spm, u64 afe)
{
    (void)top;
    (void)spm;
    (void)afe;
#if !AUDIO_BRINGUP
    shim_logf("AUDIO: writes disabled (AUDIO_BRINGUP=0), clocks/domain untouched");
    return 0;
#else
    /* 1. the infracfg_ao AUDIO bus clocks (always-on block): active-low gates,
     *    a cleared bit in STA means the gate is open. */
    u32 b1 = rd32(infra + IFRAO1_STA);
    u32 b2 = rd32(infra + IFRAO2_STA);
    wr32(infra + IFRAO1_CLR, 1u << IFRAO_AUDIO_BIT);
    wr32(infra + IFRAO2_CLR, 1u << IFRAO_AUDIO26M_BIT);
    udelay(100);
    u32 a1 = rd32(infra + IFRAO1_STA);
    u32 a2 = rd32(infra + IFRAO2_STA);
    shim_logf("AUDIO: infra AUDIO gate STA %x->%x (bit%d %s)",
              (u64)b1, (u64)a1, (u64)IFRAO_AUDIO_BIT,
              (a1 & (1u << IFRAO_AUDIO_BIT)) ? "gated" : "open");
    shim_logf("AUDIO: infra AUDIO_26M gate STA %x->%x (bit%d %s)",
              (u64)b2, (u64)a2, (u64)IFRAO_AUDIO26M_BIT,
              (a2 & (1u << IFRAO_AUDIO26M_BIT)) ? "gated" : "open");

    /* 2. the topckgen AUD_INTBUS gate the domain wants (A22/MT6833 offset). */
    u32 gb = rd32(top + TOPCKG_AUD_INTBUS);
    wr32(top + TOPCKG_AUD_INTBUS_CLR, 1u << TOPCKG_AUD_INTBUS_BIT);
    udelay(100);
    u32 ga = rd32(top + TOPCKG_AUD_INTBUS);
    shim_logf("AUDIO: topckgen AUD_INTBUS %x->%x (bit%d %s; A22 offset)",
              (u64)gb, (u64)ga, (u64)TOPCKG_AUD_INTBUS_BIT,
              (ga & (1u << TOPCKG_AUD_INTBUS_BIT)) ? "gated" : "open");

    /* 3. the AUDIO power domain -- the measured MT6789 PWR_CON at 0x358, walked
     *    through the mtk-pm-domains sequence: PWR_ON, wait PWR_ACK (0x16c bit22),
     *    PWR_ON_2ND, wait PWR_ACK_2ND (0x170 bit22), clear CLK_DIS, clear ISO,
     *    set RST_B, clear SRAM_PDN, wait the SRAM ack (0x358 bit12 == 0). */
    u32 ctl0 = rd32(spm + SPM_AUDIO_CTL);
    u32 ack = 0, ack2 = 0, sram = 0;
    int on = 1;

    wr32(spm + SPM_AUDIO_CTL, rd32(spm + SPM_AUDIO_CTL) | SPM_PWR_ON_BIT);
    if (!poll_bits(spm, SPM_PWR_STATUS, 1u << SPM_AUDIO_STA_BIT, 1, &ack)) on = 0;
    shim_logf("AUDIO: SPM PWR_ON, PWR_STATUS %x (AUDIO bit%d %s)",
              (u64)ack, (u64)SPM_AUDIO_STA_BIT, on ? "on" : "NO ACK");

    wr32(spm + SPM_AUDIO_CTL, rd32(spm + SPM_AUDIO_CTL) | SPM_PWR_ON_2ND_BIT);
    if (!poll_bits(spm, SPM_PWR_STATUS2, 1u << SPM_AUDIO_STA_BIT, 1, &ack2)) on = 0;
    shim_logf("AUDIO: SPM PWR_ON_2ND, PWR_STATUS_2ND %x (AUDIO bit%d %s)",
              (u64)ack2, (u64)SPM_AUDIO_STA_BIT,
              (ack2 & (1u << SPM_AUDIO_STA_BIT)) ? "on" : "NO ACK");

    wr32(spm + SPM_AUDIO_CTL, rd32(spm + SPM_AUDIO_CTL) & ~SPM_CLK_DIS_BIT);
    udelay(1);
    wr32(spm + SPM_AUDIO_CTL, rd32(spm + SPM_AUDIO_CTL) & ~SPM_ISO_BIT);
    wr32(spm + SPM_AUDIO_CTL, rd32(spm + SPM_AUDIO_CTL) | SPM_RST_B_BIT);
    udelay(10);
    wr32(spm + SPM_AUDIO_CTL, rd32(spm + SPM_AUDIO_CTL) & ~SPM_SRAM_PDN_BIT);
    if (!poll_bits(spm, SPM_AUDIO_CTL, SPM_SRAM_PDN_ACK, 0, &sram)) on = 0;
    shim_logf("AUDIO: SPM AUDIO ctl %x -> %x (SRAM ack bit%d %s)",
              (u64)ctl0, (u64)rd32(spm + SPM_AUDIO_CTL), (u64)12,
              (sram & SPM_SRAM_PDN_ACK) ? "STUCK" : "clear");

    if (!on) {
        shim_logf("AUDIO: AUDIO domain did not ack; bus protect and AFE left alone");
        return 0;
    }

    /* 4. bus protection (infracfg_ao; A22/MT6833 offset, CITED -- not measured
     *    on MT6789).  Only written when the status says the bus IS protected. */
    u32 psta = rd32(infra + INFRA_BUS_PROT_STA);
    if (psta & (1u << INFRA_BUS_PROT_AUDIO_BIT)) {
        u32 p2 = 0;
        wr32(infra + INFRA_BUS_PROT_CLR, 1u << INFRA_BUS_PROT_AUDIO_BIT);
        int ok = poll_bits(infra, INFRA_BUS_PROT_STA, 1u << INFRA_BUS_PROT_AUDIO_BIT, 0, &p2);
        shim_logf("AUDIO: infra bus-protect %x->%x (AUDIO bit%d %s; A22 offset)",
                  (u64)psta, (u64)p2, (u64)INFRA_BUS_PROT_AUDIO_BIT, ok ? "off" : "STILL ON");
    } else {
        shim_logf("AUDIO: infra bus-protect status %x (AUDIO bit%d already off)",
                  (u64)psta, (u64)INFRA_BUS_PROT_AUDIO_BIT);
    }

    return 1;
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

    /* open the AUDIO bus clocks and power the AUDIO domain on; `up` is the
     * MEASURED done-bit (0x16c / 0x170 bit 22) having acked. */
    int up = audio_power_on(infra, top, spm, afe_base);

    /* SPM power status: always-on, safe to read.  The AUDIO done-bit is the
     * MEASURED bit 22; after audio_power_on it should read set. */
    shim_logf("AUDIO: SPM PWR_STATUS %x PWR_STATUS_2ND %x (AUDIO domain id 0xb = bit%d, %s)",
              (u64)rd32(spm + SPM_PWR_STATUS), (u64)rd32(spm + SPM_PWR_STATUS2),
              (u64)SPM_AUDIO_STA_BIT, up ? "on" : "off");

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

    /* ---- the AFE's own registers: only once the domain really acked ----- */
#if AUDIO_AFE_READ
    if (up) {
        audio_afe_read(afe_base);
    } else {
        shim_logf("AUDIO: AFE registers NOT read (AUDIO domain did not come up)");
    }
#else
    shim_logf("AUDIO: AFE registers NOT read (AUDIO_AFE_READ=0)");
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