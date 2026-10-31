#include "fdt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *what, int rc)
{
    fprintf(stderr, "FAIL: %s (rc=%d)\n", what, rc);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s fdt.dtb\n", argv[0]);
        return 2;
    }

    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("fopen"); return 2; }
    if (fseek(f, 0, SEEK_END) != 0) { perror("fseek"); return 2; }
    long length = ftell(f);
    if (length <= 0) { fprintf(stderr, "empty dtb\n"); return 2; }
    rewind(f);

    fdt_u8 *blob = malloc((size_t)length);
    if (!blob) { fprintf(stderr, "oom\n"); return 2; }
    if (fread(blob, 1, (size_t)length, f) != (size_t)length) {
        fprintf(stderr, "short read\n");
        return 2;
    }
    fclose(f);

    struct fdt_view view;
    int rc = fdt_open(&view, blob, (fdt_u32)length);
    if (rc) return fail("fdt_open", rc);
    printf("dtb: total=%u struct=%u+%u strings=%u+%u\n",
           view.size, view.off_struct, view.size_struct,
           view.off_strings, view.size_strings);

    struct fdt_node node;
    fdt_u64 base = 0, size = 0;

    rc = fdt_find_compatible(&view, "mediatek,mali", &node);
    if (rc) return fail("mediatek,mali", rc);
    rc = fdt_node_reg64(&view, &node, NULL, &base, &size);
    if (rc) return fail("mali reg", rc);
    printf("mali: %llx + %llx\n", base, size);
    if (base != 0x13000000ull || size < 0x4000ull) return fail("mali address", -1);

    rc = fdt_find_compatible(&view, "mediatek,gpufreq", &node);
    if (rc) return fail("mediatek,gpufreq", rc);
    static const char *const names[] = {
        "mfg_top_config", "sleep", "infracfg_ao", "topckgen"
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        rc = fdt_node_reg64(&view, &node, names[i], &base, &size);
        if (rc) return fail(names[i], rc);
        printf("gpufreq.%s: %llx + %llx\n", names[i], base, size);
        if (!base || (base & 0xfffull)) return fail("unaligned base", -1);
    }

    rc = fdt_find_compatible(&view, "mediatek,apmixed", &node);
    if (rc) return fail("mediatek,apmixed", rc);
    rc = fdt_node_reg64(&view, &node, NULL, &base, &size);
    if (rc) return fail("apmixed reg", rc);
    printf("apmixed: %llx + %llx\n", base, size);
    if (size < 0x278ull) return fail("apmixed size", -1);

    rc = fdt_find_compatible(&view, "mediatek,mt6789-pwrap", &node);
    if (rc) return fail("mediatek,mt6789-pwrap", rc);
    rc = fdt_node_reg64(&view, &node, NULL, &base, &size);
    if (rc) return fail("pwrap reg", rc);
    printf("pwrap: %llx + %llx\n", base, size);
    if (size < 0x1000ull) return fail("pwrap size", -1);

    rc = fdt_find_compatible(&view, "mediatek,not-present", &node);
    if (rc != -2) return fail("missing compatible", rc);
    printf("missing compatible: rc=%d\n", rc);

    free(blob);
    printf("fdt host test: OK\n");
    return 0;
}
