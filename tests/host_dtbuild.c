/* Host test for the runtime device-tree builder (src/dtbuild.c).
 * Builds the KL7 tree exactly as the shim does and writes it out for
 * tests/test_dtbuild.py to check node by node. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../src/dtbuild.h"

int main(int argc, char **argv)
{
    static unsigned char tree[DT_BUILD_MAX];
    unsigned char seed[64];
    struct dt_build_params p;

    if (argc != 2) {
        fprintf(stderr, "usage: %s OUT.adt\n", argv[0]);
        return 2;
    }
    for (unsigned int i = 0; i < sizeof(seed); i++) seed[i] = (unsigned char)(i * 37 + 11);

    memset(&p, 0, sizeof(p));
    p.dt_pa = (loader_u64)(uintptr_t)tree;
    p.span = sizeof(tree);
    p.phys_base = 0x140000000ULL;
    p.mem_size = 0xffeff000ULL;
    p.ramdisk_pa = 0x147000000ULL;
    p.ramdisk_size = 0x2000ULL;
    p.scanout_pa = 0x42400000ULL;   /* below 4 GiB: the display engine can only reach that far */
    p.scanout_size = 0x1000000ULL;
    p.timebase = 13000000ULL;
    p.seed = seed;
    p.clear_pram = 0;               /* 0x23feff000 is not mapped on the host */

    loader_u32 n = dtbuild_build(&p);
    if (!n || n > sizeof(tree)) {
        fprintf(stderr, "FAIL: dtbuild_build returned %u\n", n);
        return 1;
    }
    FILE *f = fopen(argv[1], "wb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    if (fwrite(tree, 1, n, f) != n || fclose(f) != 0) {
        fprintf(stderr, "FAIL: short write\n");
        return 1;
    }
    printf("RESULT: device tree built, %u bytes\n", n);
    return 0;
}
