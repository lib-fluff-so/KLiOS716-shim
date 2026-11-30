/*
 * The KL7's audio hardware, as far as it can be seen without turning anything on.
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
 * This module is the first step, proof of life: it maps pwrap, runs the
 * read test the rest of the port trusts (register 0x040e must answer 0x5aa5),
 * then READS and logs the codec's identity and state and the AFE node's
 * address from the live device tree. Nothing is written, so a failure here
 * only costs log lines, never the boot.
 *
 * Why READ only, and why the AFE's own registers are NOT read yet: the AFE
 * block hangs the bus while its power domain is off (a22aud's note for the
 * MT6833 port, ~/KliosNew/kl7-port/tools/redwood_a22audio.c). Powering it up
 * needs the MT6789's own clock-gate and SPM bits, which are NOT the MT6833's
 * and have not been measured yet; reading it in the dark could hang the shim.
 * The next step gets those bits from the MT6789 device tree and only then
 * touches 0x11210000.
 *
 * Register addresses: the MT6358/MT6366 maps, include/linux/mfd/mt6358/
 * registers.h (MT6358_SWCID 0xa) and sound/soc/codecs/mt6358.h (the codec
 * block, MT6358_AUD_TOP_ID 0x2200, MT6358_AUDIO_DIG_DSN_ID 0x2280,
 * MT6358_AUD_TOP_CKPDN_CON0 0x220c, MT6358_AUD_TOP_RST_CON0 0x2220,
 * MT6358_AFE_UL_DL_CON0 0x2288, MT6358_LDO_VAUD28_CON0 0x1ac4,
 * MT6358_VAUD28_ANA_CON0 0x1e1c). MT6366 uses the MT6358 codec driver
 * (Android's dmesg: "mt6358-sound mt6358-sound", "mt6358_codec_dai_hw_params");
 * the kernel's own registers.h says MT6366 is the MT6358 map with the camera
 * rails swapped for others.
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

/* PMIC registers, from the phone's own device tree (the AFE's reg) and the
 * MT6358/MT6366 register maps. */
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

/* AFE SoC block, from the device tree; logged but not touched this round. */
#define AFE_FALLBACK_BASE    0x11210000UL

static inline u32 rd32(u64 addr)
{
    u32 value = *(volatile u32 *)addr;
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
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

int audio_bringup(const fdt_u8 *dtb, u32 dtb_size)
{
    struct fdt_view fdt;
    struct fdt_node node;

    shim_logf("AUDIO: start (MT6789 AFE + MT6366 codec + AW87xxx amps)");

    if (fdt_open(&fdt, dtb, dtb_size)) {
        shim_logf("AUDIO: FDT open failed, nothing read");
        return -1;
    }

    /* The pwrap base is the one thing every other reader of it uses; take it
     * from the same node so the two can never disagree. */
    pwrap_base = PWRAP_FALLBACK;
    if (fdt_find_compatible(&fdt, "mediatek,mt6789-pwrap", &node) == 0) {
        fdt_u64 base = 0, size = 0;
        if (fdt_node_reg64(&fdt, &node, 0, &base, &size) == 0 && size >= 0x1000u) {
            pwrap_base = base;
        }
    }
    shim_logf("AUDIO: pwrap at %x", pwrap_base);

    /* read test first: nothing below it means anything otherwise */
    u32 test = 0;
    if (pwrap_read16(PMIC_READ_TEST, &test) || test != 0x5aa5u) {
        shim_logf("AUDIO: pwrap read test failed (value %x), PMIC not read", (u64)test);
        return -2;
    }
    shim_logf("AUDIO: pwrap read test ok (%x)", (u64)test);

    /* the PMIC and the codec's identity */
    say_pmic("SWCID", PMIC_SWCID);
    say_pmic("LDO_VAUD28_CON0", PMIC_LDO_VAUD28_CON0);
    say_pmic("VAUD28_ANA_CON0", PMIC_VAUD28_ANA_CON0);
    say_pmic("AUD_TOP_ID", PMIC_AUD_TOP_ID);
    say_pmic("AUD_TOP_REV0", PMIC_AUD_TOP_REV0);
    say_pmic("AUD_TOP_DBI", PMIC_AUD_TOP_DBI);
    say_pmic("AUD_TOP_DXI", PMIC_AUD_TOP_DXI);
    say_pmic("AUDIO_DIG_DSN_ID", PMIC_AUDIO_DIG_DSN_ID);
    say_pmic("AUDIO_DIG_DSN_REV0", PMIC_AUDIO_DIG_DSN_REV0);
    /* the codec's clock/reset state as it is right now (read, not changed) */
    say_pmic("AUD_TOP_CKPDN_CON0", PMIC_AUD_TOP_CKPDN);
    say_pmic("AUD_TOP_RST_CON0", PMIC_AUD_TOP_RST);
    say_pmic("AFE_UL_DL_CON0", PMIC_AFE_UL_DL_CON0);

    /* the AFE node: its address and interrupt, from the live tree (NOT read:
     * the block hangs while its domain is off -- see the header comment). */
    u64 afe_base = AFE_FALLBACK_BASE, afe_size = 0;
    if (fdt_find_compatible(&fdt, "mediatek,mt6789-sound", &node) == 0) {
        fdt_u64 rb = 0, rs = 0;
        if (fdt_node_reg64(&fdt, &node, 0, &rb, &rs) != 0) {
            rs = 0;
        }
        afe_base = rb != 0 ? rb : AFE_FALLBACK_BASE;
        afe_size = rs;
        fdt_u32 ilen = 0;
        const fdt_u8 *ip = fdt_node_prop(&fdt, &node, "interrupts", &ilen);
        if (ip && ilen >= 12u) {
            shim_logf("AUDIO: AFE at %x size %x, IRQ (type %d) %d flags %d (NOT read: domain off)",
                      afe_base, afe_size, (u64)be32(ip), (u64)be32(ip + 4), (u64)be32(ip + 8));
        } else {
            shim_logf("AUDIO: AFE at %x size %x (NOT read: domain off)", afe_base, afe_size);
        }
    } else {
        shim_logf("AUDIO: AFE node not found");
    }

    struct fdt_node snd;
    if (fdt_find_compatible(&fdt, "mediatek,mt6789-mt6366-sound", &snd) == 0) {
        shim_logf("AUDIO: sound node %s present", "mt6789-mt6366-sound");
    }

    shim_logf("AUDIO: amps AW87xxx on i2c bus 8 (%x) at %x/%x (not touched this round)",
              (u64)AMP_I2C_BUS8_BASE, (u64)AMP_I2C_ADDR_0, (u64)AMP_I2C_ADDR_1);
    shim_logf("AUDIO: done");
    return 0;
}
