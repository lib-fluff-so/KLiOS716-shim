#!/bin/sh
# Build the descriptor-dumping helper (pan_desc) standalone against a Mesa build
# tree, without modifying Mesa's own sources.
#
#   MESA_BUILD=/tmp/opencode/mesa-full-build ./build-pan_desc.sh [outdir]
#
# Produces $OUTDIR/pan_desc.
set -e

MESA_BUILD="${MESA_BUILD:-/tmp/opencode/mesa-full-build}"
SRC="$(cd "$(dirname "$0")" && pwd)/pan_desc.c"
OUTDIR="${1:-/tmp/opencode/pan_desc-out}"
mkdir -p "$OUTDIR"

cd "$MESA_BUILD"

# Reuse the exact include/define set Mesa uses for a v9 panfrost lib object
# (this already contains -DPAN_ARCH=9); only swap the output/source files.
FLAGS=$(ninja -t commands src/panfrost/lib/libpan-format-v9.a.p/pan_format.c.o |
        tail -1 | sed -e 's/^cc //' -e 's/ -MD .*$//' | tr -d "'")

cc $FLAGS -Isrc/compiler -Isrc/compiler/nir -Isrc/panfrost/compiler \
   -o "$OUTDIR/pan_desc.o" -c "$SRC"

c++ -o "$OUTDIR/pan_desc" "$OUTDIR/pan_desc.o" \
   -Wl,--as-needed -Wl,--no-undefined -Wl,--start-group \
   src/panfrost/compiler/libpanfrost_compiler.a \
   src/panfrost/compiler/midgard/libpanfrost_midgard.a \
   src/panfrost/compiler/midgard/libpanfrost_midgard_disasm.a \
   src/compiler/nir/libnir.a src/compiler/libcompiler.a \
   src/util/libmesa_util.a src/util/libmesa_util_clflush.a \
   src/util/libmesa_util_clflushopt.a src/util/libmesa_util_simd.a \
   src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a \
   src/panfrost/compiler/bifrost/libpanfrost_bifrost.a \
   src/panfrost/compiler/bifrost/libpanfrost_bifrost_disasm.a \
   src/panfrost/compiler/bifrost/valhall/libpanfrost_valhall_disasm.a \
   src/panfrost/model/libpanfrost_model_lib.a \
   src/compiler/spirv/libvtn.a \
   src/panfrost/lib/libpanfrost_lib.a \
   src/panfrost/lib/libpan-format-v5.a src/panfrost/lib/libpan-format-v6.a \
   src/panfrost/lib/libpan-format-v7.a src/panfrost/lib/libpan-format-v9.a \
   src/panfrost/lib/libpan-format-v10.a src/panfrost/lib/libpan-format-v11.a \
   src/panfrost/lib/libpan-format-v12.a src/panfrost/lib/libpan-format-v13.a \
   src/panfrost/lib/libpan-format-v14.a \
   src/panfrost/lib/libpan-arch-v4.a src/panfrost/lib/libpan-arch-v5.a \
   src/panfrost/lib/libpan-arch-v6.a src/panfrost/lib/libpan-arch-v7.a \
   src/panfrost/lib/libpan-arch-v9.a src/panfrost/lib/libpan-arch-v10.a \
   src/panfrost/lib/libpan-arch-v11.a src/panfrost/lib/libpan-arch-v12.a \
   src/panfrost/lib/libpan-arch-v13.a src/panfrost/lib/libpan-arch-v14.a \
   src/panfrost/lib/kmod/libpankmod_lib.a \
   src/panfrost/genxml/libpanfrost_decode.a \
   src/panfrost/genxml/libpandecode-arch-v4.a \
   src/panfrost/genxml/libpandecode-arch-v5.a \
   src/panfrost/genxml/libpandecode-arch-v6.a \
   src/panfrost/genxml/libpandecode-arch-v7.a \
   src/panfrost/genxml/libpandecode-arch-v9.a \
   src/panfrost/genxml/libpandecode-arch-v10.a \
   src/panfrost/genxml/libpandecode-arch-v11.a \
   src/panfrost/genxml/libpandecode-arch-v12.a \
   src/panfrost/genxml/libpandecode-arch-v13.a \
   src/panfrost/genxml/libpandecode-arch-v14.a \
   -Wl,--build-id=sha1 \
   /usr/lib/libSPIRV-Tools-opt.so /usr/lib/libSPIRV-Tools.so \
   /usr/lib/libSPIRV-Tools-link.so /usr/lib/libz.so \
   -pthread -lm /usr/lib/libzstd.so /usr/lib/libunwind.so /usr/lib/libdrm.so \
   -Wl,--end-group

echo "built $OUTDIR/pan_desc"
