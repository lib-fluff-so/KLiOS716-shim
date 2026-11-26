/* The Apple device tree for the KL7, assembled at boot.
 *
 * Ported from HakiOS mtkloader's build_device_tree() (xnu on MT6768), which is
 * what the HakiOS kernel expects: the root identity, /chosen with the DRAM
 * window and the NVRAM bank, /options (mandatory), /pram, /cpus and /arm-io
 * with the GIC. Values are the KL7's own; the GIC/SoC-base group is the one the
 * A22 port and the old KL7 ADT agree on (GICD 0x0C000000, GICR 0x0C040000). */
#include "dtbuild.h"
#include "dt_identity.h"

#define KL7_SOC_BASE       0x0c000000ULL
#define KL7_SOC_SIZE       0x14000000ULL
#define KL7_GICD_OFF       0x00000000ULL
#define KL7_GICD_SIZE      0x00010000ULL
#define KL7_GICR_OFF       0x00040000ULL
#define KL7_GICR_SIZE      0x00100000ULL
#define KL7_UFS            0x11270000ULL
#define KL7_UFS_SIZE       0x2300ULL
/* The panel's framebuffer, which the boot loader leaves running; the kernel's
 * framebuffer console (pexpert/arm/pe_serial.c) draws kprintf straight into it.
 * Same node as v0129.adt's kl7-fbcon. */
#define KL7_FB             0xFDFFF000ULL
#define KL7_FB_SIZE        0x1FF8000ULL
#define KL7_FB_WIDTH       1080u
#define KL7_FB_HEIGHT      2436u
#define KL7_FB_STRIDE      4352u

#define KL7_CORES          8
#define KL7_SMALL_CORES    6                   /* cpu0..cpu5 are the Cortex-A55s */
#define KL7_CLOCK_A55      1800000000ULL
#define KL7_CLOCK_A76      2304000000ULL
#define KL7_BUS_FREQ       100000000ULL
#define KL7_MEM_FREQ       1866000000ULL

#define PANIC_LOG_SIZE     0x00100000u          /* the last MiB below mem_top */

#define NVRAM_BANK_SIZE    0x2000u
#define DT_MAX_DEPTH       16

struct dt_writer {
    unsigned char *base;
    unsigned char *cur;
    unsigned char *end;
    unsigned int *counts[DT_MAX_DEPTH];
    int depth;
    int overflow;
};

static unsigned long dt_strlen(const char *s)
{
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static int dt_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static void dt_copy(void *dst, const void *src, unsigned long n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
}

static void dt_zero(void *dst, unsigned long n)
{
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = 0;
}

static void dt_prop(struct dt_writer *w, const char *name, const void *data, unsigned int len)
{
    unsigned int need = 36u + ((len + 3u) & ~3u);

    if (w->overflow || (unsigned long)(w->end - w->cur) < need) {
        w->overflow = 1;
        return;
    }
    dt_zero(w->cur, 32);
    dt_copy(w->cur, name, dt_strlen(name));
    *(unsigned int *)(w->cur + 32) = len;
    dt_zero(w->cur + 36, (len + 3u) & ~3u);
    if (len) dt_copy(w->cur + 36, data, len);
    w->cur += need;
    if (w->depth > 0) w->counts[w->depth - 1][0]++;
}

static void dt_prop_str(struct dt_writer *w, const char *name, const char *value)
{
    dt_prop(w, name, value, (unsigned int)dt_strlen(value) + 1u);
}

static void dt_prop_u32(struct dt_writer *w, const char *name, unsigned int value)
{
    dt_prop(w, name, &value, sizeof(value));
}

static void dt_prop_u64(struct dt_writer *w, const char *name, unsigned long value)
{
    dt_prop(w, name, &value, sizeof(value));
}

static void dt_prop_padded(struct dt_writer *w, const char *name, const char *value, unsigned int size)
{
    unsigned char field[64];

    if (size > sizeof(field)) size = sizeof(field);
    dt_zero(field, sizeof(field));
    dt_copy(field, value, dt_strlen(value));
    dt_prop(w, name, field, size);
}

static void dt_begin(struct dt_writer *w, const char *name)
{
    if (w->overflow || w->depth >= DT_MAX_DEPTH ||
        (unsigned long)(w->end - w->cur) < 8u) {
        w->overflow = 1;
        return;
    }
    if (w->depth > 0) w->counts[w->depth - 1][1]++;
    w->counts[w->depth++] = (unsigned int *)w->cur;
    dt_zero(w->cur, 8);
    w->cur += 8;
    dt_prop_str(w, "name", name);
}

static void dt_end(struct dt_writer *w)
{
    if (w->depth > 0) w->depth--;
}

/* Identity of the iPhone the user space believes it runs on (iPhone10,3, D22AP). */
static void dt_identity(struct dt_writer *w, const struct identity_prop *props,
                        unsigned int count, const unsigned char *data)
{
    for (unsigned int i = 0; i < count; i++) {
        if (dt_strcmp(props[i].name, "artwork-display-gamut") == 0) {
            dt_prop(w, props[i].name, "sRGB", 5);
            continue;
        }
        /* The KL7 panel is 1080 x 2436, the iPhone X class. */
        if (dt_strcmp(props[i].name, "artwork-device-subtype") == 0) {
            static const unsigned int subtype = 2436;
            dt_prop(w, props[i].name, &subtype, sizeof(subtype));
            continue;
        }
        dt_prop(w, props[i].name, data + props[i].offset, props[i].length);
    }
}

/* An empty NVRAM image in CHRP format (iokit/Kernel/IONVRAMCHRPHandler.cpp). */
static unsigned char nvram_image[NVRAM_BANK_SIZE];

static void nvram_chrp_header(unsigned char *h, unsigned char sig, unsigned int bytes, const char *name)
{
    unsigned short blocks = (unsigned short)(bytes / 16), sum;

    dt_zero(h, 16);
    h[0] = sig;
    h[2] = (unsigned char)blocks;
    h[3] = (unsigned char)(blocks >> 8);
    dt_copy(h + 4, name, dt_strlen(name));
    sum = h[0];
    for (int i = 2; i < 16; i++) sum = (unsigned short)(sum + h[i]);
    while (sum > 0xff) sum = (unsigned short)((sum & 0xff) + (sum >> 8));
    h[1] = (unsigned char)sum;
}

static void build_nvram_image(unsigned char *image)
{
    unsigned int lo = 1, hi = 0, generation = 1;

    dt_zero(image, NVRAM_BANK_SIZE);
    nvram_chrp_header(image, 0x5a, 0x20, "nvram");
    nvram_chrp_header(image + 0x20, 0x70, NVRAM_BANK_SIZE - 0x20, "common");
    dt_copy(image + 20, &generation, 4);
    for (unsigned int i = 20; i < NVRAM_BANK_SIZE; i++) {
        lo = (lo + image[i]) % 65521u;
        hi = (hi + lo) % 65521u;
    }
    unsigned int adler = (hi << 16) | lo;
    dt_copy(image + 16, &adler, 4);
}

loader_u32 dtbuild_build(const struct dt_build_params *p)
{
    struct dt_writer w;
    unsigned long mem_top;

    if (!p || !p->dt_pa || !p->span || p->span > DT_BUILD_MAX || !p->seed ||
        !p->phys_base || !p->mem_size || !p->timebase)
        return 0;

    w.base = (unsigned char *)(unsigned long)p->dt_pa;
    w.cur = w.base;
    w.end = w.base + p->span;
    w.depth = 0;
    w.overflow = 0;
    for (int i = 0; i < DT_MAX_DEPTH; i++) w.counts[i] = 0;

    mem_top = (unsigned long)(p->phys_base + p->mem_size);

    dt_begin(&w, "device-tree");
    dt_identity(&w, identity_root, sizeof(identity_root) / sizeof(identity_root[0]), identity_root_data);
    dt_prop_str(&w, "platform-name", "t8015");
    dt_prop_padded(&w, "serial-number", "KL7000000000000", 32);
    dt_prop_padded(&w, "mlb-serial-number", "KL7000000000000MLB", 32);
    dt_prop_padded(&w, "model-number", "MQAC2", 32);
    dt_prop_padded(&w, "region-info", "LL/A", 32);
    dt_prop_padded(&w, "regulatory-model-number", "A1865", 32);
    dt_prop_u32(&w, "#address-cells", 2);
    dt_prop_u32(&w, "#size-cells", 2);

    dt_begin(&w, "chosen");
    dt_prop_str(&w, "darwin-board", "kl7");
    dt_prop(&w, "random-seed", p->seed, 64);
    dt_prop_u64(&w, "dram-base", p->phys_base);
    dt_prop_u64(&w, "dram-size", p->mem_size);
    dt_prop_u32(&w, "debug-enabled", 1);
    dt_prop_u32(&w, "display-scale", 3);
    dt_prop_u32(&w, "display-rotation", 0);
    dt_prop_str(&w, "psci-method", "smc");
    /* The radio's fixed address (cs_wlan_mac[]), and the next one for BT. */
    static const unsigned char wifi_address[6] = { 0x00, 0x08, 0x22, 0x4b, 0x4c, 0x4d };
    static const unsigned char bluetooth_address[6] = { 0x00, 0x08, 0x22, 0x4b, 0x4c, 0x4e };
    static const unsigned char manifest_hash[48] = { 'k', 'l', '7' };
    static const unsigned char no_behavior[16];
    dt_prop_u64(&w, "unique-chip-id", 0x4B4C375F00000001ULL);
    dt_prop_u32(&w, "chip-id", 0x8015);
    dt_prop_u32(&w, "board-id", 0x06);
    dt_prop(&w, "mac-address-wifi0", wifi_address, sizeof(wifi_address));
    dt_prop(&w, "mac-address-bluetooth0", bluetooth_address, sizeof(bluetooth_address));
    dt_prop(&w, "boot-manifest-hash", manifest_hash, sizeof(manifest_hash));
    dt_prop(&w, "software-behavior", no_behavior, sizeof(no_behavior));
    dt_prop_str(&w, "firmware-version", "iBoot-8422.100.650");
    dt_prop_u32(&w, "certificate-production-status", 1);
    dt_prop_u32(&w, "certificate-security-mode", 1);
    dt_prop_u32(&w, "effective-production-status-ap", 1);
    dt_prop_u32(&w, "effective-security-mode-ap", 1);
    dt_prop_u32(&w, "secure-boot", 1);
    dt_prop_u32(&w, "production-cert", 1);
    dt_prop_u32(&w, "development-cert", 0);
    dt_prop_u32(&w, "embedded-panic-log-size", PANIC_LOG_SIZE);
    build_nvram_image(nvram_image);
    dt_prop_u32(&w, "nvram-bank-size", NVRAM_BANK_SIZE);
    dt_prop_u32(&w, "nvram-bank-count", 1);
    dt_prop_u32(&w, "nvram-current-bank", 0);
    dt_prop(&w, "nvram-proxy-data", nvram_image, sizeof(nvram_image));
    /* RAMDisk becomes /dev/md0, the root (boot with rd=md0). */
    dt_begin(&w, "memory-map");
    if (p->system_size != 0) {
        unsigned long sys_reg[2] = { (unsigned long)p->system_pa, (unsigned long)p->system_size };
        dt_prop(&w, "RAMDisk", sys_reg, sizeof(sys_reg));
        if (p->ramdisk_size != 0) {
            unsigned long rd_reg[2] = { (unsigned long)p->ramdisk_pa, (unsigned long)p->ramdisk_size };
            dt_prop(&w, "RAMDisk1", rd_reg, sizeof(rd_reg));
        }
    } else if (p->ramdisk_size != 0) {
        unsigned long rd_reg[2] = { (unsigned long)p->ramdisk_pa, (unsigned long)p->ramdisk_size };
        dt_prop(&w, "RAMDisk", rd_reg, sizeof(rd_reg));
    }
    dt_end(&w);
    dt_end(&w);

    dt_begin(&w, "defaults");
    dt_prop_u32(&w, "kern.vm_compressor", 2);
    dt_end(&w);

    dt_begin(&w, "product");
    dt_identity(&w, identity_product, sizeof(identity_product) / sizeof(identity_product[0]), identity_product_data);
    dt_begin(&w, "haptics");
    dt_identity(&w, identity_haptics, sizeof(identity_haptics) / sizeof(identity_haptics[0]), identity_haptics_data);
    dt_end(&w);
    dt_end(&w);

    /* The platform expert refuses a tree without it (IOPlatformExpert.cpp:1695). */
    dt_begin(&w, "options");
    dt_end(&w);

    if (p->clear_pram) {
        unsigned char *pram = (unsigned char *)mem_top;
        for (unsigned int i = 0; i < PANIC_LOG_SIZE; i++) pram[i] = 0;
    }
    unsigned long pram_reg[2] = { mem_top, PANIC_LOG_SIZE };
    dt_begin(&w, "pram");
    dt_prop(&w, "reg", pram_reg, sizeof(pram_reg));
    dt_end(&w);

    /* The physical buttons, exactly as the A22 port's v0129.adt has them. */
    dt_begin(&w, "buttons");
    dt_prop_u32(&w, "AAPL,phandle", 0x15);
    static const char button_names[] = "volup\0voldown\0hold";
    dt_prop(&w, "button-names", button_names, sizeof(button_names));
    dt_prop_u32(&w, "home-button-type", 2);
    dt_prop_u32(&w, "opposed-power-vol-buttons", 1);
    dt_end(&w);

    /* The MT6789 UFS host, absolute (bsd/dev/redwood_kl7_ufs.c ml_io_map()s it). */
    dt_begin(&w, "kl7-ufs");
    dt_prop_str(&w, "compatible", "mediatek,mt8183-ufshci");
    unsigned long ufs_reg[2] = { KL7_UFS, KL7_UFS_SIZE };
    dt_prop(&w, "reg", ufs_reg, sizeof(ufs_reg));
    dt_end(&w);

    /* The panel's framebuffer: the kernel's console from serial_init() on. */
    dt_begin(&w, "kl7-fbcon");
    dt_prop_str(&w, "compatible", "tecno,kl7-framebuffer");
    unsigned long fbcon_reg[2] = { KL7_FB, KL7_FB_SIZE };
    dt_prop(&w, "reg", fbcon_reg, sizeof(fbcon_reg));
    dt_prop_u32(&w, "width", KL7_FB_WIDTH);
    dt_prop_u32(&w, "height", KL7_FB_HEIGHT);
    dt_prop_u32(&w, "stride", KL7_FB_STRIDE);
    dt_end(&w);

    /*
     * /cpus exactly as the A22 port's v0129.adt has it (2 Cortex-A76 at cpu6/cpu7,
     * 6 Cortex-A55 at cpu0..cpu5).  No "small-core": with it the kernel marks
     * those six cores as slow (l2-access-penalty) and GenericARMPE holds them
     * back for small_cores_after=28 s, so only cpu0/cpu6/cpu7 run at first.
     * The A22 ADT has no such property and starts all eight at once.
     */
    dt_begin(&w, "cpus");
    dt_prop_u32(&w, "#address-cells", 1);
    dt_prop_u32(&w, "#size-cells", 0);
    static const char cpu_a55_compat[] = "arm,cortex-a55\0ARM,v8";
    static const char cpu_a76_compat[] = "arm,cortex-a76\0ARM,v8";
    for (int i = 0; i < KL7_CORES; i++) {
        char name[5] = { 'c', 'p', 'u', (char)('0' + i), 0 };
        int small = i < KL7_SMALL_CORES;

        dt_begin(&w, name);
        dt_prop_str(&w, "device_type", "cpu");
        dt_prop(&w, "compatible", small ? cpu_a55_compat : cpu_a76_compat,
                small ? sizeof(cpu_a55_compat) : sizeof(cpu_a76_compat));
        dt_prop_u32(&w, "reg", (unsigned int)(i << 8));
        dt_prop_u32(&w, "cpu-id", (unsigned int)i);
        dt_prop_u32(&w, "cluster-id", 0);
        dt_prop_u32(&w, "cluster-type", 0);
        dt_prop_u32(&w, "die-cluster-id", 0);
        dt_prop_u32(&w, "cluster-core-id", (unsigned int)i);
        dt_prop_u32(&w, "l2-cache-id", (unsigned int)i);
        dt_prop_u32(&w, "l3-cache-id", 0);
        dt_prop_str(&w, "state", i == 0 ? "running" : "stopped");
        dt_prop_u32(&w, "timebase-frequency", (unsigned int)p->timebase);
        dt_prop_u32(&w, "clock-frequency", (unsigned int)(small ? KL7_CLOCK_A55 : KL7_CLOCK_A76));
        dt_prop_u32(&w, "bus-frequency", (unsigned int)KL7_BUS_FREQ);
        dt_prop_u32(&w, "memory-frequency", (unsigned int)KL7_MEM_FREQ);
        dt_prop_u32(&w, "peripheral-frequency", (unsigned int)p->timebase);
        dt_prop_u32(&w, "fixed-frequency", (unsigned int)p->timebase);
        dt_end(&w);
    }
    dt_end(&w);

    dt_begin(&w, "arm-io");
    dt_prop_str(&w, "device_type", "kl7-io");
    /* Exactly the A22 port's v0129.adt value.  The platform expert's provider is this
     * node, and hw.target (IODTPlatformExpert::getModelName) reads its "compatible":
     * without it sysctlbyname("hw.target") is EINVAL and iOS's dyld aborts launchd. */
    static const char arm_io_compatible[] = "tecno,kl7-io\0arm-io";
    dt_prop(&w, "compatible", arm_io_compatible, sizeof(arm_io_compatible));
    unsigned long ranges[3] = { 0, KL7_SOC_BASE, KL7_SOC_SIZE };
    dt_prop(&w, "ranges", ranges, sizeof(ranges));
    dt_prop_u32(&w, "#address-cells", 2);
    dt_prop_u32(&w, "#size-cells", 2);

    dt_begin(&w, "gic");
    dt_prop_str(&w, "device_type", "interrupt-controller");
    dt_prop_str(&w, "compatible", "arm,gic-v3");
    unsigned long gic_reg[4] = { KL7_GICD_OFF, KL7_GICD_SIZE, KL7_GICR_OFF, KL7_GICR_SIZE };
    dt_prop(&w, "reg", gic_reg, sizeof(gic_reg));
    dt_end(&w);

    /* No /arm-io/uart0: exactly like the A22 port's v0129.adt.  With that node
     * the VMAPPLE_UART probe registers a PL011 driver on the clock-gated MTK
     * UART at 0x11002000, and its transmit_ready() never comes true -- the
     * first kprintf character after serial_init() spins in serial_poll() for
     * ever (the screen has just been cleared by fbcon_init()). */

    dt_end(&w);
    dt_end(&w);

    if (w.overflow || w.depth != 0) return 0;
    return (loader_u32)(w.cur - w.base);
}
