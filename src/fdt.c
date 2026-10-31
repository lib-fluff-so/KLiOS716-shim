#include "fdt.h"

#define FDT_MAGIC       0xd00dfeedu
#define FDT_BEGIN_NODE  1u
#define FDT_END_NODE    2u
#define FDT_PROP        3u
#define FDT_NOP         4u
#define FDT_END         9u
#define FDT_HDR_SIZE    40u

static fdt_u32 be32(const fdt_u8 *p)
{
    return ((fdt_u32)p[0] << 24) | ((fdt_u32)p[1] << 16) |
           ((fdt_u32)p[2] << 8) | (fdt_u32)p[3];
}

static fdt_u64 be64(const fdt_u8 *p)
{
    return ((fdt_u64)be32(p) << 32) | be32(p + 4u);
}

static fdt_u32 align4(fdt_u32 value)
{
    return (value + 3u) & ~3u;
}

static int within(fdt_u32 off, fdt_u32 len, fdt_u32 limit)
{
    return off <= limit && len <= limit - off;
}

static fdt_u32 cstr_len(const char *s)
{
    fdt_u32 n = 0;
    while (s[n]) n++;
    return n;
}

static int string_is(const fdt_u8 *s, fdt_u32 len, const char *want)
{
    fdt_u32 i = 0;
    while (want[i] && i < len && s[i] == (fdt_u8)want[i]) i++;
    return want[i] == 0 && i < len && s[i] == 0;
}

static const char *fdt_string(const struct fdt_view *view, fdt_u32 off)
{
    if (off >= view->size_strings) return 0;
    const fdt_u8 *s = view->blob + view->off_strings + off;
    fdt_u32 limit = view->size_strings - off;
    for (fdt_u32 i = 0; i < limit; i++)
        if (s[i] == 0) return (const char *)s;
    return 0;
}

static int node_has_compatible(const struct fdt_view *view, fdt_u32 off,
                               const char *compatible)
{
    fdt_u32 end = view->off_struct + view->size_struct;
    while (within(off, 4u, end)) {
        fdt_u32 token = be32(view->blob + off);
        off += 4u;
        if (token == FDT_PROP) {
            if (!within(off, 8u, end)) return 0;
            fdt_u32 length = be32(view->blob + off);
            fdt_u32 name_off = be32(view->blob + off + 4u);
            off += 8u;
            if (!within(off, length, end)) return 0;
            const char *name = fdt_string(view, name_off);
            if (name && string_is((const fdt_u8 *)name,
                                  cstr_len(name) + 1u, "compatible")) {
                const fdt_u8 *value = view->blob + off;
                fdt_u32 pos = 0;
                while (pos < length) {
                    fdt_u32 remaining = length - pos;
                    const fdt_u8 *item = value + pos;
                    fdt_u32 item_len = 0;
                    while (item_len < remaining && item[item_len]) item_len++;
                    if (item_len == remaining) return 0;
                    if (string_is(item, item_len + 1u, compatible)) return 1;
                    pos += item_len + 1u;
                }
            }
            off = align4(off + length);
        } else if (token == FDT_NOP) {
            continue;
        } else {
            return 0;
        }
    }
    return 0;
}

int fdt_open(struct fdt_view *view, const fdt_u8 *blob, fdt_u32 size)
{
    if (!view || !blob || size < FDT_HDR_SIZE) return -1;
    if (be32(blob) != FDT_MAGIC) return -2;
    fdt_u32 total = be32(blob + 4u);
    if (total < FDT_HDR_SIZE || total > size) return -3;
    fdt_u32 off_struct = be32(blob + 8u);
    fdt_u32 off_strings = be32(blob + 12u);
    fdt_u32 size_strings = be32(blob + 32u);
    fdt_u32 size_struct = be32(blob + 36u);
    if (!within(off_struct, size_struct, total)) return -4;
    if (!within(off_strings, size_strings, total)) return -5;
    view->blob = blob;
    view->size = total;
    view->off_struct = off_struct;
    view->size_struct = size_struct;
    view->off_strings = off_strings;
    view->size_strings = size_strings;
    return 0;
}

int fdt_find_compatible(const struct fdt_view *view, const char *compatible,
                        struct fdt_node *node)
{
    if (!view || !compatible || !node) return -1;
    fdt_u32 off = view->off_struct;
    fdt_u32 end = view->off_struct + view->size_struct;
    while (within(off, 4u, end)) {
        fdt_u32 token = be32(view->blob + off);
        off += 4u;
        if (token == FDT_BEGIN_NODE) {
            while (within(off, 1u, end) && view->blob[off]) off++;
            if (!within(off, 1u, end)) return -1;
            off = align4(off + 1u);
            if (!within(off, 4u, end)) return -1;
            if (node_has_compatible(view, off, compatible)) {
                node->props_off = off;
                return 0;
            }
        } else if (token == FDT_PROP) {
            if (!within(off, 8u, end)) return -1;
            fdt_u32 length = be32(view->blob + off);
            off += 8u;
            if (!within(off, length, end)) return -1;
            off = align4(off + length);
        } else if (token == FDT_NOP || token == FDT_END_NODE) {
            continue;
        } else if (token == FDT_END) {
            break;
        } else {
            return -1;
        }
    }
    return -2;
}

const fdt_u8 *fdt_node_prop(const struct fdt_view *view,
                            const struct fdt_node *node, const char *name,
                            fdt_u32 *length)
{
    if (!view || !node || !name) return 0;
    fdt_u32 off = node->props_off;
    fdt_u32 end = view->off_struct + view->size_struct;
    while (within(off, 4u, end)) {
        fdt_u32 token = be32(view->blob + off);
        off += 4u;
        if (token == FDT_PROP) {
            if (!within(off, 8u, end)) return 0;
            fdt_u32 prop_len = be32(view->blob + off);
            fdt_u32 name_off = be32(view->blob + off + 4u);
            off += 8u;
            if (!within(off, prop_len, end)) return 0;
            const char *prop_name = fdt_string(view, name_off);
            if (prop_name && string_is((const fdt_u8 *)prop_name,
                                       cstr_len(prop_name) + 1u, name)) {
                if (length) *length = prop_len;
                return view->blob + off;
            }
            off = align4(off + prop_len);
        } else if (token == FDT_NOP) {
            continue;
        } else {
            return 0;
        }
    }
    return 0;
}

int fdt_node_u32(const struct fdt_view *view, const struct fdt_node *node,
                 const char *name, fdt_u32 *value)
{
    fdt_u32 length = 0;
    const fdt_u8 *prop = fdt_node_prop(view, node, name, &length);
    if (!prop || length < 4u || !value) return -1;
    *value = be32(prop);
    return 0;
}

int fdt_node_reg64(const struct fdt_view *view, const struct fdt_node *node,
                   const char *name, fdt_u64 *base, fdt_u64 *size)
{
    fdt_u32 reg_len = 0, names_len = 0;
    const fdt_u8 *reg = fdt_node_prop(view, node, "reg", &reg_len);
    if (!reg || !base || !size || (reg_len & 15u)) return -1;
    fdt_u32 count = reg_len / 16u;
    if (!count) return -2;

    fdt_u32 index = 0;
    if (name) {
        const fdt_u8 *names = fdt_node_prop(view, node, "reg-names", &names_len);
        if (!names) return -3;
        fdt_u32 pos = 0;
        int matched = 0;
        while (pos < names_len) {
            const fdt_u8 *item = names + pos;
            fdt_u32 item_len = 0;
            while (item_len < names_len - pos && item[item_len]) item_len++;
            if (pos + item_len >= names_len) return -4;
            if (string_is(item, item_len + 1u, name)) {
                matched = 1;
                break;
            }
            pos += item_len + 1u;
            index++;
        }
        if (!matched) return -5;
        if (index >= count) return -5;
    }

    const fdt_u8 *entry = reg + index * 16u;
    *base = be64(entry);
    *size = be64(entry + 8u);
    return 0;
}
