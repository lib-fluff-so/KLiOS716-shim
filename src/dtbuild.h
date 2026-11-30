/* Apple device tree built in C at boot, the way HakiOS mtkloader builds it.
 * No prebuilt ADT blob: the dynamic parts (seed, timebase, memory map, NVRAM,
 * panic region) are generated from the live board state. */
#ifndef IOS_KL7_DT_BUILD_H
#define IOS_KL7_DT_BUILD_H

#include "loader.h"

/* Upper bound for the tree; the old hand-built KL7 ADT was 19 KB. */
#define DT_BUILD_MAX 0x10000u

struct dt_build_params {
    loader_u64 dt_pa;               /* where to write the tree */
    loader_u32 span;                /* bytes available at dt_pa */
    loader_u64 phys_base;           /* XNU-managed DRAM base */
    loader_u64 mem_size;            /* XNU-managed DRAM size (pram is above it) */
    loader_u64 ramdisk_pa;          /* payload ramdisk, 0 if none */
    loader_u64 ramdisk_size;
    loader_u64 system_pa;           /* separate system image, 0 if none */
    loader_u64 system_size;
    loader_u64 scanout_pa;          /* low (< 4 GiB) display-engine buffer, 0 if none: /kl7-scanout */
    loader_u64 scanout_size;
    loader_u64 timebase;            /* CNTFRQ_EL0, Hz */
    const loader_u8 *seed;          /* 64 bytes */
    int clear_pram;                 /* zero the panic region before boot */
};

/* Builds the tree at p->dt_pa. Returns its length, or 0 if it would not fit. */
loader_u32 dtbuild_build(const struct dt_build_params *p);

#endif
