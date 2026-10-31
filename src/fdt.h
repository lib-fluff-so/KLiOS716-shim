#ifndef IOS_KL7_FDT_H
#define IOS_KL7_FDT_H

typedef unsigned char fdt_u8;
typedef unsigned int fdt_u32;
typedef unsigned long long fdt_u64;

struct fdt_view {
    const fdt_u8 *blob;
    fdt_u32 size;
    fdt_u32 off_struct;
    fdt_u32 size_struct;
    fdt_u32 off_strings;
    fdt_u32 size_strings;
};

struct fdt_node {
    fdt_u32 props_off;
};

int fdt_open(struct fdt_view *view, const fdt_u8 *blob, fdt_u32 size);
int fdt_find_compatible(const struct fdt_view *view, const char *compatible,
                        struct fdt_node *node);
const fdt_u8 *fdt_node_prop(const struct fdt_view *view,
                            const struct fdt_node *node, const char *name,
                            fdt_u32 *length);
int fdt_node_u32(const struct fdt_view *view, const struct fdt_node *node,
                 const char *name, fdt_u32 *value);
/* This platform's /soc uses two address cells and two size cells. */
int fdt_node_reg64(const struct fdt_view *view, const struct fdt_node *node,
                   const char *name, fdt_u64 *base, fdt_u64 *size);

#endif
