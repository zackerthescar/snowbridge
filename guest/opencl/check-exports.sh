#!/usr/bin/env bash
# Compare the exported symbols of our OpenCL binaries with Apple's own 10.6.3 / 10.7.5 OpenCL binaries.
# Apple's binaries are extracted read-only from the KiloScale guest HFS+ images (or any image with SB_*_HFS):
#   SB_SL_HFS   (default ~/Projects/KiloScale/.build/guest-mac/sl-hfs.img)
#   SB_LION_HFS (default ~/Projects/KiloScale/.build/guest-mac/lion-hfs.img)
# Fails if Apple exports a symbol (for that OS, any arch) that ours does not. Extra symbols (OpenCL 1.1/1.2 API
# and Apple's later extensions) are listed: they are intentional (the guest framework implements OpenCL 1.2).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${SB_OPENCL_OUT:-$ROOT/guest/work/opencl}
APPLE=$OUT/apple
SL=${SB_SL_HFS:-$HOME/Projects/KiloScale/.build/guest-mac/sl-hfs.img}
LION=${SB_LION_HFS:-$HOME/Projects/KiloScale/.build/guest-mac/lion-hfs.img}
F='Macintosh HD/System/Library/Frameworks/OpenCL.framework/Versions/A/OpenCL'
mkdir -p "$APPLE/sl" "$APPLE/lion"
[ -f "$APPLE/sl/$F" ]   || 7zz x -y -o"$APPLE/sl" "$SL" "$F" >/dev/null
[ -f "$APPLE/lion/$F" ] || 7zz x -y -o"$APPLE/lion" "$LION" "$F" >/dev/null
rc=0
for pair in "sl:OpenCL-10.6" "lion:OpenCL-10.7"; do
    os=${pair%%:*}; ours=$OUT/${pair##*:}
    for arch in x86_64 i386; do
        # llvm-nm prints re-exports as "_name (from OpenCS)": normalise to names
        symbols() { llvm-nm -g --defined-only --arch=$arch "$1" | awk 'NF>=2 {print $NF}' | sed 's/)$//' | sort -u; }
        symbols "$APPLE/$os/$F" >"$OUT/apple-$os-$arch.syms"
        symbols "$ours" >"$OUT/ours-$os-$arch.syms"
        missing=$(comm -23 "$OUT/apple-$os-$arch.syms" "$OUT/ours-$os-$arch.syms")
        extra=$(comm -13 "$OUT/apple-$os-$arch.syms" "$OUT/ours-$os-$arch.syms" | wc -l)
        echo "$os/$arch: apple exports $(wc -l <"$OUT/apple-$os-$arch.syms"), ours $(wc -l <"$OUT/ours-$os-$arch.syms"), missing $(echo -n "$missing" | grep -c . || true), extra $extra"
        [ -z "$missing" ] || { echo "  MISSING: $missing"; rc=1; }
    done
done
exit $rc
