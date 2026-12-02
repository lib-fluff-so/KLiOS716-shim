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

typedef unsigned char u8;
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
/* 20000 spins x 10 us = 200 ms: a PMIC transaction is microseconds, so a wait
 * this long means the wrapper stopped answering.  Bounded on purpose -- an
 * unbounded wait (or 400000 spins x 10 us = 4 s per op, as it used to be) turns
 * a dead wrapper into minutes of hang and the watchdog resets the SoC before
 * the shim can PSCI-reset, which loses the ramoops log. */
#define PWRAP_SPINS       20000u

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

/* Step 4 (AUDIO.md §8.4): every register the codec's own power-up sequence
 * touches, named as in sound/soc/codecs/mt6358.h. MT6366 is register-compatible
 * with MT6358, so the sequence is the one mt6358.c runs for LINEOUT. */
#define PMIC_DCXO_CW14           0x07acu  /* bit 13: audio clock buffer enable */
#define PMIC_AUDNCP_CLKDIV_CON0  0x223au
#define PMIC_AUDNCP_CLKDIV_CON1  0x223cu
#define PMIC_AUDNCP_CLKDIV_CON2  0x223eu
#define PMIC_AUDNCP_CLKDIV_CON3  0x2240u
#define PMIC_AUDNCP_CLKDIV_CON4  0x2242u
#define PMIC_AUDIO_TOP_CON0      0x2292u  /* PDN_AFE/DAC/I2S/PWR_CLK, 0 = all on */
#define PMIC_AFUNC_AUD_CON0      0x2296u  /* DL scrambler */
#define PMIC_AFUNC_AUD_CON2      0x229au  /* SDM fifo/clock */
#define PMIC_AFE_ADDA_MTKAIF_CFG0 0x22b4u /* MTKAIF TX format */
#define PMIC_AFE_AUD_PAD_TOP     0x22ccu  /* MTKAIF pad TX fifos */
#define PMIC_AUDENC_ANA_CON6     0x2394u  /* CLKSQ enable + source select */
#define PMIC_AUDDEC_ANA_CON0     0x2408u  /* HP short-ckt, DAC R power */
#define PMIC_AUDDEC_ANA_CON2     0x240cu  /* AU_REFN ESD resistance */
#define PMIC_AUDDEC_ANA_CON6     0x2414u  /* HS short-ckt protection */
#define PMIC_AUDDEC_ANA_CON7     0x2416u  /* LO short-ckt, bias/core/mux */
#define PMIC_AUDDEC_ANA_CON9     0x241au  /* CMFB loops, low-noise DAC mode */
#define PMIC_AUDDEC_ANA_CON10    0x241cu  /* CMFB resistor bulk / cap size */
#define PMIC_AUDDEC_ANA_CON11    0x241eu  /* ZCD device mux + bias currents */
#define PMIC_AUDDEC_ANA_CON12    0x2420u  /* IBIST / bias optimisation */
#define PMIC_AUDDEC_ANA_CON13    0x2422u  /* bit 4 AUDGLB (0 = on), bit 0 AUD_CLK */
#define PMIC_AUDDEC_ANA_CON14    0x2424u  /* cap-less LDOs, 0x1055 */
#define PMIC_AUDDEC_ANA_CON15    0x2426u  /* NV regulator, 1 = on */
#define PMIC_ZCD_CON0            0x2488u  /* zero-cross detect timing */
#define PMIC_ZCD_CON1            0x248au  /* LO gain, 0 dB = 0x0408 */

#define AUDIO_ZCD_LO_EN          0x010bu  /* zcd_enable(DEVICE_LO) result */
#define AUDIO_LO_GAIN_0DB        0x0408u  /* DL_GAIN_0DB_REG */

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

/* ---- Step 3 (AUDIO.md §8.1): AFE DL3, the memory-interface ring ----------
 * The map is MT8192's, the one the A22 port ran; the phone's own AFE dump taken
 * in Android with the AUDIO domain on (ring-audiotest/spm/afe_on.txt) agrees
 * with it at every offset used here: +0x84 DL3_CON0 = 0x00313020, +0x9c
 * DL3_END = 0xf, +0x108 ADDA_DL_SRC2_CON0 = 0x0f000000, +0x124
 * ADDA_UL_DL_CON0 = 0x70006000, +0x3b4 IRQ_MCU_EN = 0xffffffff.
 * The ring is the AFE's own SRAM at 0x11212000, which Android hands to DL3.
 * Nothing here touches the codec or the amplifiers: it only proves that the
 * memory interface reads the ring, by DL3_CUR moving.
 */
#define AFE_SRAM_PHYS        0x11212000UL
/* 32768 B, the value Android itself runs DL3 with: playing a track, its
 * AFE_DL3_END reads 0x11219fff (afe_play1.txt), i.e. base + 0x8000 - 1. The A22
 * reference used 32640 (170 whole 48-frame periods); a memif END that is not the
 * real end of the ring is the kind of thing that keeps it from starting. */
#define AFE_RING_BYTES       32768u    /* 8192 frames of S16 stereo */
#define AFE_DAC_CON0         0x10u
/* AFE_AGENT_ON: one ON bit per agent. Bit 6 is DL3_ON (mt6789-reg.h, "AFE_AGENT_ON"
 * block), i.e. the enable of this very memif. Android playing a track reads 0x40
 * there; this shim read 0. */
#define AFE_AGENT_ON         0x1b00u
#define AFE_AGENT_ON_DL3_BIT 6u
#define AFE_CONN3            0x2cu
#define AFE_CONN4            0x30u
#define AFE_DL3_CON0         0x84u
#define AFE_DL3_BASE_MSB     0x88u
#define AFE_DL3_BASE         0x8cu
#define AFE_DL3_CUR          0x94u
#define AFE_DL3_END          0x9cu
#define AFE_ADDA_DL_SRC2_CON0   0x108u
#define AFE_ADDA_DL_SRC2_CON1   0x10cu
#define AFE_ADDA_UL_DL_CON0     0x124u
#define AFE_ADDA_PREDIS_CON0    0x260u
#define AFE_ADDA_PREDIS_CON1    0x264u
#define AFE_ADDA_DL_SDM_DCCOMP_CON     0xc50u
#define AFE_ADDA_DL_SDM_AUTO_RESET_CON 0xc74u
#define AFE_AUD_PAD_TOP      0xe40u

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

/* Set once the wrapper misses a state: from then on every transaction fails at
 * once instead of burning another 200 ms.  The audio probe runs before the
 * handoff, so its total time has to stay bounded no matter what the PMIC does. */
static int pwrap_dead;

static int pwrap_wait(u32 state)
{
    if (pwrap_dead) return -1;
    for (u32 i = 0; i < PWRAP_SPINS; i++) {
        u32 fsm = (rd32(pwrap_base + PWRAP_FSM) >> 1) & PWRAP_FSM_MASK;
        if (fsm == state) return 0;
        if (fsm == PWRAP_FSM_VLDCLR && state != PWRAP_FSM_VLDCLR) {
            *(volatile u32 *)(pwrap_base + PWRAP_VLDCLR) = 1;
        }
        udelay(10);
    }
    pwrap_dead = 1;
    shim_logf("AUDIO: pwrap stopped answering (state %x); the rest of the codec sequence is skipped",
              (u64)state);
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
 * One PMIC register write through pwrap. Same protocol as gpu.c and the
 * kernel's redwood_kl7_pwrap.c: bit 29 in CMD marks a write, WDATA carries the
 * value, and the wrapper is idle again when the transaction is done.
 */
static __attribute__((unused)) int pwrap_write16(u32 reg, u32 value)
{
    if (pwrap_wait(PWRAP_FSM_IDLE)) return -1;
    *(volatile u32 *)(pwrap_base + PWRAP_WDATA) = value & 0xffffu;
    *(volatile u32 *)(pwrap_base + PWRAP_CMD) = (1u << 29) | (reg & 0xffffu);
    if (pwrap_wait(PWRAP_FSM_IDLE)) return -2;
    return 0;
}

/* Write one codec register and log it; a failed write is said out loud. */
static __attribute__((unused)) void pmic_wr(const char *name, u32 reg, u32 value)
{
    int rc = pwrap_write16(reg, value);
    if (rc == 0) {
        shim_logf("AUDIO: PMIC write %s (%x) = %x", name, (u64)reg, (u64)value);
    } else {
        shim_logf("AUDIO: PMIC write %s (%x) = %x FAILED (%d)", name, (u64)reg,
                  (u64)value, (u64)(-rc));
    }
}

/* Read-modify-write of the named bits; logs old -> new. */
static __attribute__((unused)) void pmic_rmw(const char *name, u32 reg, u32 mask, u32 value)
{
    u32 old = 0, nv;
    if (pwrap_read16(reg, &old) != 0) {
        shim_logf("AUDIO: PMIC rmw %s (%x): read failed", name, (u64)reg);
        return;
    }
    nv = (old & ~mask) | (value & mask);
    if (pwrap_write16(reg, nv) != 0) {
        shim_logf("AUDIO: PMIC rmw %s (%x) = %x FAILED (was %x)", name, (u64)reg,
                  (u64)nv, (u64)old);
    } else {
        shim_logf("AUDIO: PMIC rmw %s (%x) %x -> %x", name, (u64)reg, (u64)old, (u64)nv);
    }
}

/* One line of eight codec registers, the same shape as the AFE dump. */
static __attribute__((unused)) void codec_dump_line(u32 base)
{
    u32 v[8];
    for (u32 i = 0; i < 8u; i++) {
        v[i] = 0;
        if (pwrap_read16(base + i * 2u, &v[i]) != 0) v[i] = 0xffffffffu;
    }
    shim_logf("AUDIO: CODEC %x: %x %x %x %x %x %x %x %x", (u64)base,
              (u64)v[0], (u64)v[1], (u64)v[2], (u64)v[3],
              (u64)v[4], (u64)v[5], (u64)v[6], (u64)v[7]);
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

/* How long the tone keeps playing after it starts. The ring loops by itself, so the
 * AFE keeps reading it for as long as this shim stays alive; a hold is the only way
 * to hear it, because the shim resets within seconds of getting here. */
#ifndef AUDIO_TONE_HOLD_MS
#define AUDIO_TONE_HOLD_MS 0
#endif

/* ---- Step 3: the DL3 ring and ADDA, the way the A22 port ran it ---------- */
#if AUDIO_TONE
/* a 1 kHz sine at 48 kHz: 48 points, about -20 dBFS */
static const int audio_sine48[48] = {
    0, 783, 1553, 2298, 3006, 3667, 4271, 4811, 5278, 5667, 5973, 6190,
    6200, 6190, 5973, 5667, 5278, 4811, 4271, 3667, 3006, 2298, 1553, 783,
    0, -783, -1553, -2298, -3006, -3667, -4271, -4811, -5278, -5667, -5973, -6190,
    -6200, -6190, -5973, -5667, -5278, -4811, -4271, -3667, -3006, -2298, -1553, -783
};

/* MUX_GATE_CLR_SET_UPD (clk-mt6789-topckgen.c): cfg at X, set at X+4, clear at X+8,
 * update at X+0xc. A cleared bit selects, so this is the only way to change a mux
 * without read-modify-writing a register whose other fields belong to other clocks. */
static void topckgen_mux_set(u64 top, u32 cfg, u32 shift, u32 width, u32 value)
{
    u32 mask = ((1u << width) - 1u) << shift;
    u32 v = (value << shift) & mask;

    wr32(top + cfg + 0x8u, mask);
    if (v)
        wr32(top + cfg + 0x4u, v);
    wr32(top + cfg + 0xcu, 1u);
}

static void audio_tone(u64 afe, u64 top)
{
    u32 i, v, c0, c1, c2;

    /* THE AFE'S OWN CLOCK GATES. clk-mt6789-audiosys.c puts afe0 on AUDIO_TOP_CON0
     * and afe1 on +0x04, and a CLEARED bit ungates. Until this point the shim only
     * opened the infra gates, so the AFE block itself had no clock: the memory
     * interface cannot fetch and DL3_CUR cannot move. Android's own dump with the
     * domain on (ring-audiotest/spm/afe_on.txt) has these bits clear.
     */
    shim_logf("AUDIO: AFE AUDIO_TOP_CON0..3 before = %x %x %x %x",
              (u64)rd32(afe + AFE_CKG0), (u64)rd32(afe + AFE_CKG1),
              (u64)rd32(afe + 0x08u), (u64)rd32(afe + 0x0cu));
    v = rd32(afe + AFE_CKG0);
    v &= ~((1u << AFE_CKG0_AFE_BIT) | (1u << AFE_CKG0_22M_BIT) | (1u << AFE_CKG0_24M_BIT) |
           (1u << AFE_CKG0_DAC_BIT) | (1u << AFE_CKG0_DAC_PRE_BIT));
    wr32(afe + AFE_CKG0, v);
    v = rd32(afe + AFE_CKG1);
    v &= ~(1u << AFE_CKG1_I2S1_BIT);
    wr32(afe + AFE_CKG1, v);
    shim_logf("AUDIO: AFE AUDIO_TOP_CON0..3 after  = %x %x %x %x",
              (u64)rd32(afe + AFE_CKG0), (u64)rd32(afe + AFE_CKG1),
              (u64)rd32(afe + 0x08u), (u64)rd32(afe + 0x0cu));

    /* the ring: the same sample in both channels, one 1 kHz period over 48 frames */
    for (i = 0; i < AFE_RING_BYTES / 4u; i++) {
        u32 s = (u32)(unsigned short)audio_sine48[i % 48u];
        wr32(AFE_SRAM_PHYS + 4u * i, (s << 16) | s);
    }
    shim_logf("AUDIO: DL3 ring filled (%x words), first word %x",
              (u64)(AFE_RING_BYTES / 4u), (u64)rd32(AFE_SRAM_PHYS));

    /* ADDA DL: SRC2 at 48 kHz (rate code 8), unmuted, gain 0xf74f; SDM 2nd order */
    wr32(afe + AFE_ADDA_PREDIS_CON0, 0);
    wr32(afe + AFE_ADDA_PREDIS_CON1, 0);
    wr32(afe + AFE_ADDA_DL_SRC2_CON1, 0xf74fu << 16);
    wr32(afe + AFE_ADDA_DL_SRC2_CON0, (8u << 28) | (3u << 24) | (1u << 12) | (1u << 11) | (1u << 1));
    wr32(afe + AFE_ADDA_DL_SDM_DCCOMP_CON, 0x0700701du);
    wr32(afe + 0xc54u, 0x7010u);
    wr32(afe + AFE_ADDA_DL_SDM_AUTO_RESET_CON, 0x80190000u);
    wr32(afe + AFE_AUD_PAD_TOP, 0x30);

    /* DL3 memory interface: the ring, S16 stereo, 48 kHz (rate code 10) */
    wr32(afe + AFE_DL3_BASE_MSB, 0);
    wr32(afe + AFE_DL3_BASE, (u32)AFE_SRAM_PHYS);
    wr32(afe + AFE_DL3_END, (u32)(AFE_SRAM_PHYS + AFE_RING_BYTES - 1u));
    v = rd32(afe + AFE_DL3_CON0);
    v &= ~((3u << 0) | (1u << 4) | (1u << 8) | (0xfu << 24));
    v |= (10u << 24);
    /* bit 0 is DL3's own ON, and Android playing has it set together with the rest
     * (0x0a313021), not written afterwards. */
    v |= 1u;
    wr32(afe + AFE_DL3_CON0, v);

    /* the interconnect: DL3 CH1 -> ADDA_DL_CH1, CH2 -> ADDA_DL_CH2 */
    wr32(afe + AFE_CONN3, rd32(afe + AFE_CONN3) | (1u << 23));
    wr32(afe + AFE_CONN4, rd32(afe + AFE_CONN4) | (1u << 24));

    /* THE AGENT BIT. Every DL3 register above can be byte-identical to Android's
     * while the memif still reads nothing, and that is exactly what happened: a full
     * 0x0000..0x1b1f diff against afe_play1.txt left AFE_AGENT_ON (0x1b00) as the
     * only enable-shaped difference -- Android 0x40, this shim 0. Bit 6 of that
     * register is DL3_ON, the per-memif agent enable.
     */
    wr32(afe + AFE_AGENT_ON, rd32(afe + AFE_AGENT_ON) | (1u << AFE_AGENT_ON_DL3_BIT));

    /* run: ADDA first, then the memory interface, then the AFE.
     * Bit 28 of UL_DL_CON0 is the one bit the whole 0x00..0x1c0 register file
     * disagreed on: Android reads 0x70006000 idle and 0x70006001 playing, this
     * shim read 0x60006001, i.e. bit 28 clear (ring-audiotest/spm/afe_play1.txt
     * against this dump). It is the DL side of the ADDA path being on; with it
     * clear nothing downstream ever asks the memif for a frame, which is exactly
     * the shape of DL3_CUR staying at 0 while every other DL3 register matches.
     */
    wr32(afe + AFE_ADDA_DL_SRC2_CON0, rd32(afe + AFE_ADDA_DL_SRC2_CON0) | 1u);
    wr32(afe + AFE_ADDA_UL_DL_CON0,
         rd32(afe + AFE_ADDA_UL_DL_CON0) | (1u << 28) | 1u);
    /* AFE ON. Bit 6 was set here too by the first version, but Android playing a
     * track reads back 0x00000001 from this register (afe_play1.txt), so bit 6 is
     * not part of a working DL3 and is left alone. */
    wr32(afe + AFE_DAC_CON0, rd32(afe + AFE_DAC_CON0) | 1u);

    udelay(2000);
    c0 = rd32(afe + AFE_DL3_CUR);
    udelay(2000);
    c1 = rd32(afe + AFE_DL3_CUR);
    udelay(5000);
    c2 = rd32(afe + AFE_DL3_CUR);
    shim_logf("AUDIO: DL3 CON0 %x BASE %x END %x CONN3 %x CONN4 %x SRC2_CON0 %x UL_DL_CON0 %x DAC_CON0 %x",
              (u64)rd32(afe + AFE_DL3_CON0), (u64)rd32(afe + AFE_DL3_BASE), (u64)rd32(afe + AFE_DL3_END),
              (u64)rd32(afe + AFE_CONN3), (u64)rd32(afe + AFE_CONN4), (u64)rd32(afe + AFE_ADDA_DL_SRC2_CON0),
              (u64)rd32(afe + AFE_ADDA_UL_DL_CON0), (u64)rd32(afe + AFE_DAC_CON0));
    shim_logf("AUDIO: DL3_CUR %x -> %x -> %x (%s)", (u64)c0, (u64)c1, (u64)c2,
              (c0 != c1 || c1 != c2) ? "MOVING: the memif reads the ring" : "STUCK");

    /* SECOND ATTEMPT, only if the first stayed still: the DL3 memory interface's own
     * ON bit (bit 0 of DL3_CON0). The A22 reference this sequence came from never set
     * it, and there is no log anywhere of that port printing MOVING, so it is a
     * candidate for what is missing rather than a known-good step. The three reads
     * above are already logged, so one boot tells us which of the two it was.
     */
    if (c0 == c1 && c1 == c2) {
        wr32(afe + AFE_DL3_CON0, rd32(afe + AFE_DL3_CON0) | 1u);
        udelay(3000);
        c0 = rd32(afe + AFE_DL3_CUR);
        udelay(3000);
        c1 = rd32(afe + AFE_DL3_CUR);
        shim_logf("AUDIO: DL3_CON0 bit0 set -> CON0 %x CUR %x -> %x (%s)",
                  (u64)rd32(afe + AFE_DL3_CON0), (u64)c0, (u64)c1,
                  c0 != c1 ? "MOVING" : "still STUCK");
    }

    /* THIRD ATTEMPT: the muxes select PLL-derived clocks. audio_sel reads 1
     * (mainpll_d5_d8), aud_engen1/2 read 3 (apll1_d8 / apll2_d8) and audio_h 3
     * (apll2), and this shim never enables a PLL: if the parent is off the AFE has
     * no clock and nothing advances. clk26m is index 0 in every one of those muxes
     * and is always running, so switching to it is the one experiment that tells a
     * dead PLL from a dead engine. The engine's own rate stays as programmed; only
     * the source changes.
     */
    if (c0 == c1) {
        topckgen_mux_set(top, TOPCKG_AUDIO_SEL, 24, 2, 0);
        topckgen_mux_set(top, TOPCKG_AUD_ENGEN, 0, 2, 0);
        topckgen_mux_set(top, TOPCKG_AUD_ENGEN, 8, 2, 0);
        topckgen_mux_set(top, TOPCKG_AUDIO_H, 0, 2, 0);
        shim_logf("AUDIO: topckgen after clk26m 080=%x 0d0=%x 100=%x",
                  (u64)rd32(top + TOPCKG_AUDIO_SEL), (u64)rd32(top + TOPCKG_AUD_ENGEN),
                  (u64)rd32(top + TOPCKG_AUDIO_H));
        udelay(3000);
        c0 = rd32(afe + AFE_DL3_CUR);
        udelay(4000);
        c1 = rd32(afe + AFE_DL3_CUR);
        shim_logf("AUDIO: DL3_CUR on clk26m %x -> %x (%s)", (u64)c0, (u64)c1,
                  c0 != c1 ? "MOVING: the engine was starved of its PLL" : "still STUCK");
    }

    /* FULL DUMP 0x0000..0x1b1f, eight words a line -- the same register file
     * Android's own regmap dump covers (afe_play1.txt, 1731 registers). Comparing
     * all of it at once is what found 0xc50 and AFE_AGENT_ON; a range at a time
     * only finds what it happens to cover.
     */
    for (v = 0; v < 0x1b20u; v += 0x20u) {
        shim_logf("AUDIO: AFE %x: %x %x %x %x %x %x %x %x", (u64)v,
                  (u64)rd32(afe + v + 0x00u), (u64)rd32(afe + v + 0x04u),
                  (u64)rd32(afe + v + 0x08u), (u64)rd32(afe + v + 0x0cu),
                  (u64)rd32(afe + v + 0x10u), (u64)rd32(afe + v + 0x14u),
                  (u64)rd32(afe + v + 0x18u), (u64)rd32(afe + v + 0x1cu));
    }

#if AUDIO_TONE_HOLD_MS
    /* The ring loops by itself, so the AFE keeps playing for as long as this shim
     * stays alive. Holding here is the only way to hear the tone: without it the
     * shim resets a couple of seconds after the tone starts. */
    shim_logf("AUDIO: holding the tone %x ms", (u64)AUDIO_TONE_HOLD_MS);
    udelay((u32)AUDIO_TONE_HOLD_MS * 1000u);
    shim_logf("AUDIO: hold over, DL3_CUR now %x (it kept looping)",
              (u64)rd32(afe + AFE_DL3_CUR));
#endif
}
#endif

/*
 * ============================================================================
 * Step 4: the MT6366 codec itself. Everything above only ever READ it.
 *
 * The 1 kHz tone of step 3 is audible on this phone only because the PMIC and
 * the AW87xxx amps still hold Android's configuration across a warm reset; a
 * cold boot has none of it. So the shim must program the codec the way
 * sound/soc/codecs/mt6358.c does for LINEOUT (MT6366 is register-compatible):
 *
 *   analog  : clock buffer (DCXO_CW14[13]), AUDGLB (AUDDEC_ANA_CON13[4]=0),
 *             CLKSQ (AUDENC_ANA_CON6[0]=1), clock gates (AUD_TOP_CKPDN_CON0),
 *             NCP 604 kHz, cap-less LDOs, ZCD, LO driver bias/core, DAC R.
 *   digital : AFE_ON (AFE_UL_DL_CON0[0]), SDM fifo + DL scrambler
 *             (AFUNC_AUD_CON0/2), MTKAIF protocol 1 (CFG0 = 0, pad TX fifo on).
 *
 * The order is the driver's: mt6358_codec_init_reg -> DAPM supplies ->
 * mt_lo_event(PRE_PMU) -> mt_aif_in_event/mt_sgen_event -> mtkaif_tx_enable.
 * ============================================================================
 */
#if AUDIO_CODEC
static void audio_codec_on(void)
{
    /* --- init_reg: clock buffer and the short-circuit protections off ---- */
    pmic_rmw("DCXO_CW14 clk-buf", PMIC_DCXO_CW14, 1u << 13, 1u << 13);
    pmic_rmw("AUDDEC_ANA_CON0 hp-sc", PMIC_AUDDEC_ANA_CON0, 3u << 12, 3u << 12);
    pmic_rmw("AUDDEC_ANA_CON6 hs-sc", PMIC_AUDDEC_ANA_CON6, 1u << 4, 1u << 4);
    pmic_rmw("AUDDEC_ANA_CON7 lo-sc", PMIC_AUDDEC_ANA_CON7, 1u << 4, 1u << 4);

    /* --- DAPM supplies: AUDGLB, CLKSQ, and the clock gates --------------- */
    pmic_rmw("AUDDEC_ANA_CON13 audglb", PMIC_AUDDEC_ANA_CON13, 1u << 4, 0u);
    pmic_rmw("AUDENC_ANA_CON6 clksq-sel", PMIC_AUDENC_ANA_CON6, 1u << 1, 0u);
    pmic_rmw("AUDENC_ANA_CON6 clksq-on", PMIC_AUDENC_ANA_CON6, 1u, 1u);
    /* bits 6 (AUDNCP), 5 (ZCD13M), 2 (AUDIF), 1 (AUD_CK): clear = running */
    pmic_rmw("AUD_TOP_CKPDN_CON0", PMIC_AUD_TOP_CKPDN, 0x66u, 0x00u);

    /* --- mt_lo_event PRE_PMU: NCP, cap-less LDOs, ZCD, LO driver -------- */
    pmic_wr("AUDNCP_CLKDIV_CON1", PMIC_AUDNCP_CLKDIV_CON1, 0x0001u);
    pmic_wr("AUDNCP_CLKDIV_CON2", PMIC_AUDNCP_CLKDIV_CON2, 0x002cu);   /* 26M/43 = 604k */
    pmic_wr("AUDNCP_CLKDIV_CON0", PMIC_AUDNCP_CLKDIV_CON0, 0x0001u);   /* toggle divcks */
    pmic_wr("AUDNCP_CLKDIV_CON4", PMIC_AUDNCP_CLKDIV_CON4, 0x0003u);   /* 100 us soft start */
    pmic_wr("AUDNCP_CLKDIV_CON3", PMIC_AUDNCP_CLKDIV_CON3, 0x0000u);   /* NCP on */
    udelay(300);
    pmic_wr("AUDDEC_ANA_CON2 esd", PMIC_AUDDEC_ANA_CON2, 0x4000u);
    pmic_rmw("AUDDEC_ANA_CON14 ldo", PMIC_AUDDEC_ANA_CON14, 0x1055u, 0x1055u);
    pmic_wr("AUDDEC_ANA_CON15 nv", PMIC_AUDDEC_ANA_CON15, 0x0001u);
    udelay(150);

    pmic_rmw("AUDDEC_ANA_CON11 zcd-mux", PMIC_AUDDEC_ANA_CON11, 0x7u, 0x0u);
    pmic_wr("ZCD_CON0", PMIC_ZCD_CON0, AUDIO_ZCD_LO_EN);
    pmic_wr("ZCD_CON1 gain", PMIC_ZCD_CON1, AUDIO_LO_GAIN_0DB);
    pmic_wr("AUDDEC_ANA_CON12 ibist", PMIC_AUDDEC_ANA_CON12, 0x0055u);
    pmic_rmw("AUDDEC_ANA_CON11 bias", PMIC_AUDDEC_ANA_CON11, 0xff80u, 0x4900u);
    pmic_rmw("AUDDEC_ANA_CON7 stb", PMIC_AUDDEC_ANA_CON7, 1u << 8, 1u << 8);
    pmic_wr("AUDDEC_ANA_CON9 cmfb", PMIC_AUDDEC_ANA_CON9, 0x0000u);
    pmic_wr("AUDDEC_ANA_CON10 bulk", PMIC_AUDDEC_ANA_CON10, 0x0000u);
    pmic_rmw("AUDDEC_ANA_CON7 bias-on", PMIC_AUDDEC_ANA_CON7, 1u << 1, 1u << 1);
    pmic_rmw("AUDDEC_ANA_CON7 core-on", PMIC_AUDDEC_ANA_CON7, 1u, 1u);
    pmic_rmw("AUDDEC_ANA_CON13 aud-clk", PMIC_AUDDEC_ANA_CON13, 1u, 1u);
    pmic_rmw("AUDDEC_ANA_CON0 dac-r", PMIC_AUDDEC_ANA_CON0, 0x0006u, 0x0006u);
    pmic_wr("AUDDEC_ANA_CON9 lownoise", PMIC_AUDDEC_ANA_CON9, 0x0001u);
    pmic_rmw("AUDDEC_ANA_CON7 lo-mux", PMIC_AUDDEC_ANA_CON7, 3u << 2, 1u << 2);

    /* --- digital: AFE on, SDM/scrambler, MTKAIF protocol 1 --------------- */
    pmic_wr("AUDIO_TOP_CON0", PMIC_AUDIO_TOP_CON0, 0x0000u);
    pmic_rmw("AFE_UL_DL_CON0 afe-on", PMIC_AFE_UL_DL_CON0, 1u, 1u);
    pmic_wr("AFUNC_AUD_CON2 fifo", PMIC_AFUNC_AUD_CON2, 0x0006u);
    pmic_wr("AFUNC_AUD_CON0 scrambler", PMIC_AFUNC_AUD_CON0, 0xcba1u);
    pmic_wr("AFUNC_AUD_CON2 sdm-on", PMIC_AFUNC_AUD_CON2, 0x0003u);
    pmic_wr("AFUNC_AUD_CON2 fifo-en", PMIC_AFUNC_AUD_CON2, 0x000bu);
    pmic_wr("AFE_ADDA_MTKAIF_CFG0", PMIC_AFE_ADDA_MTKAIF_CFG0, 0x0000u);
    pmic_rmw("AFE_AUD_PAD_TOP tx-fifo", PMIC_AFE_AUD_PAD_TOP, 0xff00u, 0x3100u);

    /* What matters after the sequence, read back in the same ring. */
    say_pmic("AUD_TOP_CKPDN_CON0", PMIC_AUD_TOP_CKPDN);
    say_pmic("AUDIO_TOP_CON0", PMIC_AUDIO_TOP_CON0);
    say_pmic("AFE_UL_DL_CON0", PMIC_AFE_UL_DL_CON0);
    say_pmic("AUDDEC_ANA_CON13", PMIC_AUDDEC_ANA_CON13);
    say_pmic("AUDDEC_ANA_CON7", PMIC_AUDDEC_ANA_CON7);
    say_pmic("ZCD_CON1", PMIC_ZCD_CON1);
    say_pmic("AFE_AUD_PAD_TOP", PMIC_AFE_AUD_PAD_TOP);
}
#endif

/*
 * ============================================================================
 * Step 5: the AW87xxx speaker amplifiers on i2c bus 8.
 *
 * The codec's LINEOUT alone is not audible: the speakers hang off two AWINIC
 * amplifiers at 0x58 and 0x59 on /soc/i2c@11eb2000.  Android leaves them in the
 * "Off" profile (SYSCTRL 0x01 = 0x06, bit 0 clear); the "Music" profile we read
 * back from the live chips (ring-audiotest/amp/music-0058.txt) sets bit 0 and
 * nine more registers.  The register list is the profile the driver wrote on
 * the phone; the write order is the driver's: soft reset 0x00 = 0xaa first,
 * then the profile registers, SYSCTRL last (it is the enable).
 *
 * The bus is the MTK i2c controller (mt6983 = i2c-mt65xx "regs v2"), 400 kHz,
 * open drain.  Its clock gate is bit 2 of imp_iic_wrap_en (0x11eb4000,
 * setclr: +0xe08 sets, +0xe00 reads), and the pins (GPIO146/147) are already
 * muxed to SCL8/SDA8 by LK -- Android's own pinctrl shows them UNCLAIMED, i.e.
 * it never touches them either.  The controller keeps its timing registers
 * across a warm reset, so they are read first and only computed from scratch
 * (26 MHz / 400 kHz) if the live ones are empty, which is what a cold boot
 * with no LK configuration would look like.
 * ============================================================================
 */
#define I2C8_BASE          0x11eb2000UL
#define I2C8_GATE_BASE     0x11eb4000UL  /* imp_iic_wrap_en */
#define I2C8_GATE_CLR      0x0e04u
#define I2C8_GATE_STA      0x0e00u
#define I2C8_GATE_BIT      2u            /* CLK_IMP_IIC_WRAP_EN_I2C8 */

/* mt_i2c_regs_v2 (i2c-mt65xx.c, mt6983_compat: slave_addr_ver 1). */
#define I2C_DATA           0x00u
#define I2C_SLAVE_ADDR     0x04u
#define I2C_INTR_MASK      0x08u
#define I2C_INTR_STAT      0x0cu
#define I2C_CONTROL        0x10u
#define I2C_XFER_LEN       0x14u
#define I2C_TRANSAC_LEN    0x18u
#define I2C_DELAY_LEN      0x1cu
#define I2C_TIMING         0x20u
#define I2C_START          0x24u
#define I2C_EXT_CONF       0x28u
#define I2C_LTIMING        0x2cu
#define I2C_IO_CONFIG      0x34u
#define I2C_FIFO_CLR       0x38u
#define I2C_SDA_TIMING     0x3cu
#define I2C_XFER_LEN_AUX   0x44u
#define I2C_CLOCK_DIV      0x48u
#define I2C_SOFTRESET      0x50u
#define I2C_SLAVE_ADDR1    0x94u

#define I2C_STAT_COMP      (1u << 0)
#define I2C_STAT_ACKERR    (1u << 1)
#define I2C_STAT_HS_NACK   (1u << 2)
#define I2C_STAT_ARB_LOST  (1u << 3)
#define I2C_STAT_ALL       0x1fu
#define I2C_CTRL_RS        (1u << 1)
#define I2C_CTRL_CLK_EXT   (1u << 3)
#define I2C_CTRL_DIR_CHG   (1u << 4)
#define I2C_CTRL_ACKERR    (1u << 5)
#define I2C_START_GO       (1u << 0)
#define I2C_START_RS_TRIG  (1u << 14)

static inline void wr8(u64 addr, u8 value)
{
    *(volatile u8 *)addr = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline u8 rd8(u64 addr)
{
    u8 value = *(volatile u8 *)addr;
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
}

/* The timing registers Android runs i2c8 with; kept for the transaction. */
static int i2c8_ready;

static int i2c8_wait(u32 *stat)
{
    for (u32 i = 0; i < 1000u; i++) {
        u32 s = rd32(I2C8_BASE + I2C_INTR_STAT);
        if (s & (I2C_STAT_COMP | I2C_STAT_ACKERR | I2C_STAT_HS_NACK |
                 I2C_STAT_ARB_LOST)) {
            *stat = s;
            return 0;
        }
        udelay(50);
    }
    return -1;
}

/* The vendor clock gates are mtk_clk_gate_ops_setclr of the MTK Android tree,
 * which is the OPPOSITE of mainline: a gate is ENABLED when its status bit is
 * CLEARED, enabling means writing the CLR register and disabling means writing
 * the SET register (clk-gate.c: mtk_cg_enable -> mtk_cg_clr_bit,
 * mtk_cg_bit_is_cleared).  Writing SET "to turn it on" closes the gate and the
 * controller then reads back all zeroes -- measured on 2026-12-02, first try. */
static void gate_open(u64 base, u32 sta_ofs, u32 clr_ofs, u32 bit, const char *what)
{
    u32 sta = rd32(base + sta_ofs);
    shim_logf("AUDIO: %s sta %x (bit%x %s)", what, (u64)sta, (u64)bit,
              (sta & (1u << bit)) ? "closed" : "open");
    if (sta & (1u << bit)) {
        wr32(base + clr_ofs, 1u << bit);
        udelay(100);
        shim_logf("AUDIO: %s opened, sta now %x", what,
                  (u64)rd32(base + sta_ofs));
    }
}

static void i2c8_init(u64 infra)
{
    u64 b = I2C8_BASE;
    u32 t, lt, ex, cd, sd;

    /* The i2c8 module clock: imp_iic_wrap_en bit 2 (its own gate), whose parent
     * is ifrao_i2c_pseudo (infracfg_ao IFRAO0 bit 11, parent i2c_ck = topckgen
     * i2c_sel), plus the controller's "dma" clock ifrao_ap_dma (IFRAO5 bit 31).
     * Sources: clk-mt6789-impen.c, clk-mt6789-bus.c, the phone's i2c8 node
     * (clocks = <&imp_iic_wrap_en 2>, <&infracfg_ao 61>). */
    gate_open(infra, 0x90u, 0x84u, 11u, "i2c8 ifrao_i2c_pseudo");
    gate_open(infra, 0xd8u, 0xd4u, 31u, "i2c8 ifrao_ap_dma");
    gate_open(I2C8_GATE_BASE, I2C8_GATE_STA, I2C8_GATE_CLR, I2C8_GATE_BIT,
              "i2c8 imp gate");

    /* What the controller holds right now (Android's, on a warm reset). */
    t  = rd32(b + I2C_TIMING);
    lt = rd32(b + I2C_LTIMING);
    ex = rd32(b + I2C_EXT_CONF);
    cd = rd32(b + I2C_CLOCK_DIV);
    sd = rd32(b + I2C_SDA_TIMING);
    shim_logf("AUDIO: i2c8 live timing %x ltiming %x ext %x clkdiv %x sda %x",
              (u64)t, (u64)lt, (u64)ex, (u64)cd, (u64)sd);

    wr32(b + I2C_SOFTRESET, 1u);
    udelay(20);
    wr32(b + I2C_SOFTRESET, 0u);

    if (!t || !ex) {
        /* 26 MHz source / 400 kHz, from mtk_i2c_calculate_speed():
         * opt_div 33 -> sample_cnt 0, step_cnt 32; high 25, low 39,
         * su_sta 20, sda (1<<12)|9.  Only used when nothing is configured. */
        t = 0x0019u; lt = 0x0027u; ex = 0x1401u; cd = 0x0000u; sd = 0x1009u;
        shim_logf("AUDIO: i2c8 had no timing, programmed 26 MHz/400 kHz");
    }
    wr32(b + I2C_TIMING, t);
    wr32(b + I2C_LTIMING, lt);
    wr32(b + I2C_EXT_CONF, ex);
    wr32(b + I2C_CLOCK_DIV, cd);
    wr32(b + I2C_SDA_TIMING, sd);
    wr32(b + I2C_IO_CONFIG, 3u);          /* open drain */
    wr32(b + I2C_DELAY_LEN, 2u);
    wr32(b + I2C_INTR_MASK, I2C_STAT_ALL);
    wr32(b + I2C_CONTROL, I2C_CTRL_ACKERR | I2C_CTRL_CLK_EXT);
    i2c8_ready = 1;
}

/* One write transaction: [reg, value...] to a chip address. */
static int i2c8_write(u8 addr, const u8 *buf, u32 len)
{
    u64 b = I2C8_BASE;
    u32 stat = 0;

    if (!i2c8_ready) return -3;
    wr32(b + I2C_CONTROL, I2C_CTRL_ACKERR | I2C_CTRL_CLK_EXT);
    wr32(b + I2C_SLAVE_ADDR1, (u32)addr << 1);
    wr32(b + I2C_INTR_STAT, I2C_STAT_ALL);
    wr32(b + I2C_INTR_MASK, I2C_STAT_ALL);
    wr32(b + I2C_FIFO_CLR, 1u);
    wr32(b + I2C_XFER_LEN, len);
    wr32(b + I2C_TRANSAC_LEN, 1u);
    for (u32 i = 0; i < len; i++) wr8(b + I2C_DATA, buf[i]);
    wr32(b + I2C_START, I2C_START_GO | I2C_START_RS_TRIG);
    if (i2c8_wait(&stat)) return -1;
    if (stat & (I2C_STAT_ACKERR | I2C_STAT_HS_NACK | I2C_STAT_ARB_LOST)) return -2;
    return 0;
}

/* One register read: write the register number, repeated start, read N bytes. */
static int i2c8_read(u8 addr, u8 reg, u8 *out, u32 len)
{
    u64 b = I2C8_BASE;
    u32 stat = 0;

    if (!i2c8_ready) return -3;
    wr32(b + I2C_CONTROL, I2C_CTRL_ACKERR | I2C_CTRL_CLK_EXT |
                           I2C_CTRL_DIR_CHG | I2C_CTRL_RS);
    wr32(b + I2C_SLAVE_ADDR1, (u32)addr << 1);
    wr32(b + I2C_INTR_STAT, I2C_STAT_ALL);
    wr32(b + I2C_INTR_MASK, I2C_STAT_ALL);
    wr32(b + I2C_FIFO_CLR, 1u);
    wr32(b + I2C_XFER_LEN, 1u);
    wr32(b + I2C_XFER_LEN_AUX, len);
    wr32(b + I2C_TRANSAC_LEN, 2u);
    wr8(b + I2C_DATA, reg);
    wr32(b + I2C_START, I2C_START_GO);
    if (i2c8_wait(&stat)) return -1;
    if (stat & (I2C_STAT_ACKERR | I2C_STAT_HS_NACK | I2C_STAT_ARB_LOST)) return -2;
    for (u32 i = 0; i < len; i++) out[i] = rd8(b + I2C_DATA);
    return 0;
}

/* The "Music" profile as read back from both live chips: reg, value.  SYSCTRL
 * (0x01) goes last because its bit 0 is the amplifier enable. */
static const u8 amp_music[][2] = {
    { 0x02, 0x1c },   /* MDCRTL   */
    { 0x03, 0x07 },   /* CPOVP    */
    { 0x04, 0x05 },   /* CPP      */
    { 0x05, 0x0c },   /* PAG      */
    { 0x06, 0x0c },   /* AGC3PO   */
    { 0x07, 0x56 },   /* AGC3PA   */
    { 0x08, 0x09 },   /* AGC2PO   */
    { 0x09, 0x00 },   /* AGC2PA   */
    { 0x0a, 0x43 },   /* AGC1PA   */
    { 0x01, 0x07 },   /* SYSCTRL: enable */
};

static void amp_on_one(u8 addr)
{
    u8 buf[2];
    u8 rb = 0;
    int rc;

    buf[0] = 0x00; buf[1] = 0xaa;       /* pid_59_3x9 soft reset */
    rc = i2c8_write(addr, buf, 2);
    shim_logf("AUDIO: amp %x soft reset -> %d", (u64)addr, (u64)rc);
    if (rc) return;
    udelay(2000);

    for (u32 i = 0; i < sizeof(amp_music) / sizeof(amp_music[0]); i++) {
        buf[0] = amp_music[i][0];
        buf[1] = amp_music[i][1];
        rc = i2c8_write(addr, buf, 2);
        if (rc) {
            shim_logf("AUDIO: amp %x write %x = %x FAILED (%d)", (u64)addr,
                      (u64)buf[0], (u64)buf[1], (u64)(-rc));
            return;
        }
    }
    udelay(10000);

    /* Readback is the proof the chip is on the bus and took the profile. */
    if (i2c8_read(addr, 0x01, &rb, 1) == 0) {
        shim_logf("AUDIO: amp %x SYSCTRL reads %x (want 7)", (u64)addr, (u64)rb);
    } else {
        shim_logf("AUDIO: amp %x SYSCTRL readback FAILED", (u64)addr);
    }
    if (i2c8_read(addr, 0x59, &rb, 1) == 0) {
        shim_logf("AUDIO: amp %x SYSST reads %x", (u64)addr, (u64)rb);
    }
}

static void audio_amp_on(u64 infra)
{
    i2c8_init(infra);
    amp_on_one(AMP_I2C_ADDR_0);
    amp_on_one(AMP_I2C_ADDR_1);
}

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
        /* The names above printed empty on 2026-12-02 while every other %s in the same
         * boot printed (DL3_CUR's "STUCK"), so the strings are not trusted until this
         * numeric line says which index each mux holds. Offsets: AUDIO.md 4c.
         */
        shim_logf("AUDIO: topckgen raw 080=%x 090=%x 0d0=%x 100=%x (audio_sel %x, engen1 %x, engen2 %x)",
                  (u64)a, (u64)ib, (u64)eg, (u64)ah,
                  (u64)bits_of(a, 24, 2), (u64)bits_of(eg, 0, 2), (u64)bits_of(eg, 8, 2));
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

    /* ---- Step 4: MT6366 codec power-up over pwrap ----------------------- */
#if AUDIO_CODEC
    if (test == 0x5aa5u) {
        audio_codec_on();
        /* The whole codec block, so the next Android dump can be diffed
         * against it the same way afe_play1.txt diffs the AFE. */
        for (u32 r = 0x2200u; r < 0x2500u; r += 0x20u) {
            codec_dump_line(r);
        }
    } else {
        shim_logf("AUDIO: codec power-up skipped (pwrap did not answer)");
    }
#else
    shim_logf("AUDIO: codec power-up disabled (AUDIO_CODEC=0)");
#endif

    /* ---- Step 5: the speaker amplifiers on i2c8 -------------------------- */
#if AUDIO_AMP
    audio_amp_on(infra);
#else
    shim_logf("AUDIO: amplifier power-up disabled (AUDIO_AMP=0)");
#endif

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

    /* ---- Step 3: the DL3 ring, only once the domain really acked -------- */
#if AUDIO_TONE
    if (up) {
        audio_tone(afe_base, top);
    } else {
        shim_logf("AUDIO: DL3 tone NOT run (AUDIO domain did not come up)");
    }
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