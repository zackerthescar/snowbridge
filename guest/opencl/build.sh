#!/usr/bin/env bash
# Build the guest OpenCL.framework replacement binaries (x86_64 + i386 fat) and the guest test program.
# Inside `nix develop`. Needs guest/toolchain/build.sh (run automatically).
#   guest/opencl/build.sh            -> guest/work/opencl/{OpenCL-10.6,OpenCL-10.7,cltest}
#   guest/opencl/build.sh check      -> also compare exported symbols with Apple's own binaries (see below)
# OpenCL-10.6 : for Mac OS X 10.6  (no re-exports; Apple's original is kept as .../Versions/A/OpenCS)
# OpenCL-10.7 : for Mac OS X 10.7+ (re-exports Apple's _gcl* API from OpenCS, like Apple's 10.7 OpenCL binary)
# Both: install name /System/Library/Frameworks/OpenCL.framework/Versions/A/OpenCL, compat 1.0.0, current 2.3.19,
# LC_SEGMENT_SPLIT_INFO (so update_dyld_shared_cache can keep it in the shared cache).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
"$ROOT/guest/toolchain/build.sh" all >/dev/null
. "${SB_TOOLCHAIN:-$ROOT/.build/toolchain}/env.sh"
CL=$ROOT/third_party/vim/PassthroughOpenCL
OUT=${SB_OPENCL_OUT:-$ROOT/guest/work/opencl}
TMP=$OUT/tmp
KH=$(pkg-config --variable=includedir OpenCL-Headers)   # Khronos OpenCL 1.2+ headers (the 10.6 SDK has 1.0 only)
mkdir -p "$TMP"
INSTALL_NAME=/System/Library/Frameworks/OpenCL.framework/Versions/A
cc_for() { [ "$1" = i386 ] && echo sb-cc32 || echo sb-cc; }

# Stand-in for Apple's OpenCS, only to link against: defines the _gcl* names we re-export.
{ grep -v '^#' "$CL/gcl_reexports.txt" | sed -e '/^$/d' -e 's/^_\(.*\)$/void \1(void) {}/'; } >"$TMP/opencs-stub.c"

for arch in x86_64 i386; do
    cc=$(cc_for $arch)
    SB_MIN=10.7 $cc -w -dynamiclib "$TMP/opencs-stub.c" \
        -Wl,-install_name,$INSTALL_NAME/OpenCS -Wl,-compatibility_version,1.0.0 -Wl,-current_version,2.3.19 \
        -o "$TMP/OpenCS-$arch.dylib"
    for variant in 10.6 10.7; do
        extra=()
        [ $variant = 10.7 ] && extra=("$TMP/OpenCS-$arch.dylib" "-Wl,-reexported_symbols_list,$CL/gcl_reexports.txt")
        SB_MIN=$variant $cc -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -Wno-unused-function \
            -fvisibility=hidden -dynamiclib -isystem "$KH" -I"$ROOT/guest/opencl/include" -I"$CL" \
            "$CL/passthrough-opencl-client.c" -framework IOKit -framework CoreFoundation -framework IOSurface \
            -Wl,-install_name,$INSTALL_NAME/OpenCL -Wl,-compatibility_version,1.0.0 -Wl,-current_version,2.3.19 \
            "${extra[@]}" -o "$TMP/OpenCL-$variant-$arch"
    done
    $cc -O1 -Wall -Wextra -Wno-deprecated-declarations "$ROOT/tests/guest-cl/cltest.c" -framework OpenCL -framework OpenGL -o "$TMP/cltest-$arch"
done
for variant in 10.6 10.7; do
    sb-lipo -create "$TMP/OpenCL-$variant-x86_64" "$TMP/OpenCL-$variant-i386" -output "$OUT/OpenCL-$variant"
done
sb-lipo -create "$TMP/cltest-x86_64" "$TMP/cltest-i386" -output "$OUT/cltest"
# 32-bit and 64-bit tests as separate files too: the fat one runs as the native arch, `arch -i386` forces 32-bit
cp "$TMP/cltest-i386" "$OUT/cltest-i386"; cp "$TMP/cltest-x86_64" "$OUT/cltest-x86_64"
( cd "$OUT" && sha256sum OpenCL-10.6 OpenCL-10.7 cltest | tee SHA256SUMS )
echo "built into $OUT"

if [ "${1:-}" = check ]; then exec "$ROOT/guest/opencl/check-exports.sh"; fi
