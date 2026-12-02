/* The Apple device tree for the KL7, built in C at boot.
 *
 * Ported 1:1 from HakiOS's loader (arch/arm64/boot/src): devicetree.c is its
 * Apple-format writer, identity_given.c its identity choice, identity.h the
 * identity mkidentity.py made from this port's own IPSW (iPhone12,1,
 * DeviceTree.n104ap.im4p), unit.c its per-unit serial/ECID/addresses and
 * nvram.c its CHRP NVRAM image.  The tree itself is the run.c section, with
 * the KL7's own nodes (kl7-ufs, kl7-fbcon, kl7-ramoops, kl7-scanout, wlan,
 * disp0, wdt) added the way the working v0129.adt has them.
 */
#include <stdint.h>
#include "dtbuild.h"

/* main.c's freestanding memory routines */
void *memset(void *d, int c, unsigned long n);
void *memcpy(void *d, const void *s, unsigned long n);

static unsigned long
str_len(const char *s)
{
	unsigned long n = 0;

	while (s[n]) {
		n++;
	}
	return n;
}

static int
str_eq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

/* the loader's conventions.h */
#define NVRAM_BANK_SIZE 0x2000u

/* (the loader's print goes to its log partition; this shim has no console here) */
static void
print(const char *fmt, ...)
{
	(void)fmt;
}

#include "identity.h"
#include "devicetree.c"
#include "identity_given.c"
#include "unit.c"
#include "nvram.c"

/* The panic region: the last MiB of the window, kept out of XNU's memory. */
#define KL7_PANIC_LOG_SIZE 0x00100000u

struct kl7_platform {
	/*
	 * Inline, not a pointer: the shim is position-independent, so a pointer
	 * in .rodata would stay the link-time address and point at nothing once
	 * LK has loaded the image at its own address.
	 */
	char name[16];
	uint64_t io_base, io_size;       /* one window covering the SoC peripherals */
	uint64_t gic_dist, gic_redist;   /* GICv3 */
	uint64_t gic_redist_size;
	int psci_hvc;
	int cores;
	int core_shift;
	uint32_t small_cores;
};

/* MT6789 (KL7): GIC at 0x0c000000, redistributors 0x40000 above it; the
 * cores are numbered in MPIDR's second affinity field; 6x A55, 2x A76. */
static const struct kl7_platform kl7_plat = {
	.name = "kl7",
	.io_base = 0x0c000000,
	.io_size = 0x14000000,
	.gic_dist = 0x0c000000,
	.gic_redist = 0x0c040000,
	.gic_redist_size = 0x100000,
	.psci_hvc = 0,
	.cores = 8,
	.core_shift = 8,
	.small_cores = 0x3f,
};

loader_u32
dtbuild_build(const struct dt_build_params *p)
{
	const struct kl7_platform *plat = &kl7_plat;
	struct dt_writer w;
	struct identity_view id;
	struct unit_identity unit;
	uint64_t phys_base, win_size, cntfrq, unit_seed = 0;
	uint8_t seed[64];
	uint64_t ranges[3];

	if (!p || !p->dt_pa || !p->span) {
		return 0;
	}

	w.base = (uint8_t *)(unsigned long)p->dt_pa;
	w.cur = w.base;
	w.end = w.base + p->span;
	w.depth = 0;
	w.overflow = 0;
	for (int i = 0; i < 16; i++) {
		w.counts[i] = 0;
	}

	phys_base = p->phys_base;
	win_size = p->mem_size;
	cntfrq = p->timebase ? p->timebase : 13000000;

	for (unsigned i = 0; i < sizeof(seed); i++) {
		seed[i] = p->seed ? p->seed[i] : (uint8_t)(i * 37);
	}
	for (unsigned i = 0; i < 8; i++) {
		unit_seed |= (uint64_t)seed[i] << (8 * i);
	}
	(void)unit_seed_from_args;
	(void)dt_identity_one;
	unit_from_seed(unit_seed, &unit);
	identity_choose(0, 0, &id);

	if (p->clear_pram && phys_base && win_size > KL7_PANIC_LOG_SIZE) {
		memset((void *)(unsigned long)(phys_base + win_size - KL7_PANIC_LOG_SIZE), 0,
		    KL7_PANIC_LOG_SIZE);
	}

	ranges[0] = 0;
	ranges[1] = plat->io_base;
	ranges[2] = plat->io_size;

	dt_begin(&w, "device-tree");
	dt_prop_u32(&w, "AAPL,phandle", 0x18);
	/*
	 * The identity is the iPhone's (model, compatible, target-type ...): Darwin user space looks
	 * its device up by these, and its files -- the dyld shared cache to begin with -- are
	 * those of that phone. XNU itself does not care; the hardware is described further down.
	 */
	dt_identity(&w, id.root.props, id.root.count, id.root.data);
	dt_prop_str(&w, "platform-name", id.platform);
	/* what iBoot takes from the factory configuration of a real phone; fixed size fields */
	dt_prop_padded(&w, "serial-number", unit.serial, 32);
	dt_prop_padded(&w, "mlb-serial-number", unit.mlb, 32);
	dt_prop_padded(&w, "model-number", "MQAC2", 32);
	dt_prop_padded(&w, "region-info", "LL/A", 32);
	dt_prop_padded(&w, "regulatory-model-number", "A1865", 32);
	dt_prop_u32(&w, "#address-cells", 2);
	dt_prop_u32(&w, "#size-cells", 2);

	dt_begin(&w, "chosen");
	dt_prop_u32(&w, "AAPL,phandle", 0x01);
	dt_prop(&w, "random-seed", seed, sizeof(seed));
	dt_prop_u64(&w, "dram-base", phys_base);
	dt_prop_u64(&w, "dram-size", win_size);
	dt_prop_u32(&w, "debug-enabled", 1);
	dt_prop_u32(&w, "display-scale", id.scale);
	{
		uint32_t size[2] = { id.width, id.height };
		dt_prop(&w, "display-size", size, sizeof(size));
	}
	dt_prop_u32(&w, "display-rotation", 0);
	dt_prop_str(&w, "psci-method", plat->psci_hvc ? "hvc" : "smc");
	dt_prop_str(&w, "darwin-board", plat->name);
	dt_prop_u64(&w, "unique-chip-id", unit.ecid);
	dt_prop_u32(&w, "chip-id", 0x8015);
	dt_prop_u32(&w, "board-id", 0x06);
	dt_prop(&w, "mac-address-wifi0", unit.wifi_address, sizeof(unit.wifi_address));
	dt_prop(&w, "mac-address-bluetooth0", unit.bluetooth_address, sizeof(unit.bluetooth_address));
	dt_prop(&w, "boot-manifest-hash", unit.manifest_hash, sizeof(unit.manifest_hash));
	{
		static const uint8_t no_behavior[16];
		dt_prop(&w, "software-behavior", no_behavior, sizeof(no_behavior));
	}
	dt_prop_str(&w, "firmware-version", "iBoot-15391");    /* 24B119's */
	dt_prop_str(&w, "crypto-hash-method", "sha2-384");
	dt_prop_u32(&w, "certificate-production-status", 1);
	dt_prop_u32(&w, "certificate-security-mode", 1);
	dt_prop_u32(&w, "effective-production-status-ap", 1);
	dt_prop_u32(&w, "effective-security-mode-ap", 1);
	dt_prop_u32(&w, "secure-boot", 1);
	dt_prop_u32(&w, "production-cert", 1);
	dt_prop_u32(&w, "development-cert", 0);
	dt_prop_u32(&w, "embedded-panic-log-size", KL7_PANIC_LOG_SIZE);
	dt_prop_str(&w, "system-firmware-version", "kl7-shim");
	dt_prop_u32(&w, "effective-security-mode-sep", 1);
	/* An empty but well-formed NVRAM image: IOKit refuses to start without it. */
	{
		static uint8_t nvram_image[NVRAM_BANK_SIZE];
		build_nvram_image(nvram_image);
		dt_prop_u32(&w, "nvram-bank-size", NVRAM_BANK_SIZE);
		dt_prop_u32(&w, "nvram-bank-count", 1);
		dt_prop_u32(&w, "nvram-current-bank", 0);
		dt_prop(&w, "nvram-proxy-data", nvram_image, sizeof(nvram_image));
	}
	dt_begin(&w, "memory-map");
	dt_prop_u32(&w, "AAPL,phandle", 0x02);
	if (p->ramdisk_pa != 0 && p->ramdisk_size != 0) {
		uint64_t ramdisk[2] = { p->ramdisk_pa, p->ramdisk_size };
		dt_prop(&w, "RAMDisk", ramdisk, sizeof(ramdisk));
	}
	dt_end(&w);
	/* The v0129 tree's asmb node: the local policy's SIP bits. */
	dt_begin(&w, "asmb");
	dt_prop_u32(&w, "AAPL,phandle", 0x03);
	dt_prop_u64(&w, "lp-sip0", 0x6f);
	dt_prop_u32(&w, "lp-sip1", 1);
	dt_end(&w);
	dt_end(&w);

	dt_begin(&w, "defaults");
	dt_prop_u32(&w, "AAPL,phandle", 0x14);
	dt_prop_u32(&w, "kern.vm_compressor", 2);
	dt_prop_u32(&w, "no-effaceable-storage", 1);
	dt_end(&w);

	/* the product: screen class, artwork scale, name ... as on the real phone */
	dt_begin(&w, "product");
	dt_prop_u32(&w, "AAPL,phandle", 0x16);
	dt_identity(&w, id.product.props, id.product.count, id.product.data);
	dt_prop_u32(&w, "certificate-production-status", 0);
	dt_prop_u32(&w, "effective-production-status-ap", 0);
	dt_prop_u32(&w, "effective-security-mode-sep", 1);
	dt_begin(&w, "haptics");
	dt_prop_u32(&w, "AAPL,phandle", 0x1b);
	dt_identity(&w, id.haptics.props, id.haptics.count, id.haptics.data);
	dt_end(&w);
	dt_end(&w);

	/* the iPhone 17 Pro's buttons: no home button, the gesture instead */
	dt_begin(&w, "buttons");
	dt_prop_u32(&w, "AAPL,phandle", 0x15);
	dt_prop(&w, "button-names", "volup\0voldown\0hold\0", 19);
	dt_prop_u32(&w, "home-button-type", 2);
	dt_prop_u32(&w, "opposed-power-vol-buttons", 1);
	dt_end(&w);

	/* IOKit publishes its NVRAM object on this node; without it IOKit asserts. */
	dt_begin(&w, "options");
	dt_end(&w);

	/* Panic log region: the last MiB of the window, kept out of XNU's memory. */
	{
		/* Inside the window: PE_create_console() maps this with ml_io_map_wcomb()
		 * and xnu-12377's pmap panics when a boot mapping crosses the DRAM end. */
		uint64_t pram_reg[2] = { phys_base + win_size - KL7_PANIC_LOG_SIZE,
			                 KL7_PANIC_LOG_SIZE };
		dt_begin(&w, "pram");
		dt_prop_u32(&w, "AAPL,phandle", 0x17);
		dt_prop(&w, "reg", pram_reg, sizeof(pram_reg));
		dt_end(&w);
	}

	/* The processors, the eight v0129.adt lists: cpu0 is the core the boot
	 * loader runs on (state "running"), 0..5 are the A55 cluster (E), 6..7
	 * the A76 cluster (P).  reg is the MPIDR PSCI CPU_ON uses to start them.
	 * xnu-12377 is built __AMP__: the cluster-type names must be present or
	 * processor_bootstrap() creates no pset and panics, and both kinds must
	 * be present or recount's per-kind track index runs off its array. */
	dt_begin(&w, "cpus");
	dt_prop_u32(&w, "AAPL,phandle", 0x0c);
	dt_prop_u32(&w, "#address-cells", 1);
	dt_prop_u32(&w, "#size-cells", 0);
	for (unsigned int i = 0; i < 8; i++) {
		static const char cpu_names[8][5] = {
			"cpu0", "cpu1", "cpu2", "cpu3", "cpu4", "cpu5", "cpu6", "cpu7"
		};
		static const char cpu_a55[] = "arm,cortex-a55\0ARM,v8\0";
		static const char cpu_a76[] = "arm,cortex-a76\0ARM,v8\0";
		const int big = i >= 6;

		dt_begin(&w, cpu_names[i]);
		dt_prop_u32(&w, "AAPL,phandle", 0x04 + i);
		dt_prop_str(&w, "device_type", "cpu");
		dt_prop(&w, "compatible", big ? cpu_a76 : cpu_a55,
		    big ? sizeof(cpu_a76) - 1 : sizeof(cpu_a55) - 1);
		dt_prop_u32(&w, "reg", i << 8);
		dt_prop_u32(&w, "cpu-id", i);
		dt_prop_u32(&w, "cluster-id", 0);
		dt_prop_u32(&w, "cluster-type", big ? 'P' : 'E');
		dt_prop_u32(&w, "die-cluster-id", 0);
		dt_prop_u32(&w, "cluster-core-id", i);
		dt_prop_u32(&w, "l2-cache-id", i);
		dt_prop_u32(&w, "l3-cache-id", 0);
		dt_prop_str(&w, "state", i == 0 ? "running" : "stopped");
		dt_prop_u64(&w, "timebase-frequency", cntfrq);
		dt_prop_u64(&w, "fixed-frequency", cntfrq);
		dt_prop_u64(&w, "clock-frequency", big ? 2300000000ULL : 1800000000ULL);
		dt_prop_u64(&w, "bus-frequency", 100000000ULL);
		dt_prop_u64(&w, "memory-frequency", 100000000ULL);
		dt_prop_u64(&w, "peripheral-frequency", cntfrq);
		dt_end(&w);
	}
	dt_end(&w);

	dt_begin(&w, "arm-io");
	dt_prop_u32(&w, "AAPL,phandle", 0x0d);
	dt_prop_str(&w, "device_type", "kl7-io");
	dt_prop(&w, "compatible", "tecno,kl7-io\0arm-io\0", 20);
	dt_prop_u32(&w, "#address-cells", 2);
	dt_prop_u32(&w, "#size-cells", 2);
	dt_prop(&w, "ranges", ranges, sizeof(ranges));
	{
		dt_begin(&w, "gic");
		dt_prop_u32(&w, "AAPL,phandle", 0x0e);
		dt_prop_str(&w, "device_type", "interrupt-controller");
		dt_prop_str(&w, "compatible", "arm,gic-v3");
		dt_prop(&w, "interrupt-controller", "", 0);
		dt_prop_u32(&w, "virtual-timer-intid", 0x1b);
		{
			uint64_t gic_reg[4] = {
				plat->gic_dist - plat->io_base, 0x10000,
				plat->gic_redist - plat->io_base, plat->gic_redist_size
			};
			dt_prop(&w, "reg", gic_reg, sizeof(gic_reg));
		}
		dt_end(&w);

		dt_begin(&w, "wdt");
		dt_prop_u32(&w, "AAPL,phandle", 0x0f);
		dt_prop_u32(&w, "no-pmu", 1);
		dt_end(&w);

		dt_begin(&w, "disp0");
		dt_prop_u32(&w, "AAPL,phandle", 0x10);
		dt_prop_str(&w, "device_type", "display-subsystem");
		dt_prop_str(&w, "compatible", "tecno,kl7-display");
		dt_prop_u32(&w, "canvas-width", 0x438);
		dt_prop_u32(&w, "canvas-height", 0x984);
		dt_end(&w);

		dt_begin(&w, "wlan");
		dt_prop_u32(&w, "AAPL,phandle", 0x19);
		dt_prop_str(&w, "device_type", "wlan");
		dt_prop(&w, "compatible", "apple,wlan\0sweet,wlan\0", 22);
		{
			static const uint8_t wifi_mac[6] = { 0x00, 0x08, 0x22, 0x4b, 0x4c, 0x4d };
			dt_prop(&w, "local-mac-address", wifi_mac, sizeof(wifi_mac));
		}
		dt_prop_u32(&w, "built-in", 1);
		dt_end(&w);
	}
	dt_end(&w);

	/* KL7's own nodes (the working v0129.adt): the UFS controller, the
	 * framebuffer console, the ramoops ring and the low scanout buffer. */
	dt_begin(&w, "kl7-ufs");
	dt_prop_u32(&w, "AAPL,phandle", 0x13);
	dt_prop_str(&w, "compatible", "mediatek,mt8183-ufshci");
	{
		uint64_t ufs_reg[4] = { 0x11270000, 0x2300, 0x10001000, 0x1000 };
		dt_prop(&w, "reg", ufs_reg, sizeof(ufs_reg));
	}
	dt_end(&w);

	dt_begin(&w, "kl7-fbcon");
	dt_prop_u32(&w, "AAPL,phandle", 0x11);
	dt_prop_str(&w, "compatible", "tecno,kl7-framebuffer");
	{
		uint64_t fb_reg[2] = { 0xFDFFF000, 0x1FF8000 };
		dt_prop(&w, "reg", fb_reg, sizeof(fb_reg));
	}
	dt_prop_u32(&w, "width", 0x438);
	dt_prop_u32(&w, "height", 0x984);
	dt_prop_u32(&w, "stride", 0x1100);
	dt_end(&w);

	dt_begin(&w, "kl7-ramoops");
	dt_prop_u32(&w, "AAPL,phandle", 0x12);
	dt_prop_str(&w, "compatible", "tecno,kl7-ramoops");
	{
		uint64_t ramoops_reg[2] = { 0x480ef000, 0x40000 };
		dt_prop(&w, "reg", ramoops_reg, sizeof(ramoops_reg));
	}
	dt_end(&w);

	if (p->scanout_pa != 0) {
		dt_begin(&w, "kl7-scanout");
		dt_prop_u32(&w, "AAPL,phandle", 0x1a);
		dt_prop_str(&w, "compatible", "tecnokl7,scanout");
		dt_prop_str(&w, "device_type", "scanout");
		{
			uint64_t scanout_reg[2] = { p->scanout_pa, p->scanout_size };
			dt_prop(&w, "reg", scanout_reg, sizeof(scanout_reg));
		}
		dt_end(&w);
	}

	dt_end(&w);

	if (w.overflow || w.depth != 0) {
		return 0;
	}
	return (loader_u32)(w.cur - w.base);
}
