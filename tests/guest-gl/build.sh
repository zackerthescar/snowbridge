#!/usr/bin/env bash
# Build glprobe (x86_64 + i386 fat) into guest/work/apps/bin/ with guest/toolchain (inside nix develop).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
"$ROOT/guest/toolchain/build.sh" wrappers >/dev/null
. "$ROOT/.build/toolchain/env.sh"
OUT=$ROOT/guest/work/apps/bin; mkdir -p "$OUT"
sb-cc   -O2 -Wall -Wno-deprecated-declarations "$ROOT/tests/guest-gl/glprobe.c" -framework OpenGL -framework ApplicationServices -o "$OUT/glprobe-x86_64"
sb-cc32 -O2 -Wall -Wno-deprecated-declarations "$ROOT/tests/guest-gl/glprobe.c" -framework OpenGL -framework ApplicationServices -o "$OUT/glprobe-i386"
sb-lipo -create "$OUT/glprobe-x86_64" "$OUT/glprobe-i386" -output "$OUT/glprobe"
sb-cc   -O2 -Wall -Wno-deprecated-declarations "$ROOT/tests/guest-gl/sigreent.c" -framework OpenGL -o "$OUT/sigreent"
sb-cc32 -O2 -Wall -Wno-deprecated-declarations "$ROOT/tests/guest-gl/sigreent.c" -framework OpenGL -o "$OUT/sigreent32"
sb-cc   -O2 -std=gnu99 -Wall -Wno-deprecated-declarations "$ROOT/tests/guest-gl/longwork.c" -framework OpenCL -framework OpenGL -o "$OUT/longwork"
sb-cc   -O2 -Wall -Wno-deprecated-declarations "$ROOT/tests/guest-gl/framemark.m" -framework Cocoa -framework OpenGL -o "$OUT/framemark-x86_64"
sb-cc32 -O2 -Wall -Wno-deprecated-declarations "$ROOT/tests/guest-gl/framemark.m" -framework Cocoa -framework OpenGL -o "$OUT/framemark-i386"
sb-lipo -create "$OUT/framemark-x86_64" "$OUT/framemark-i386" -output "$OUT/framemark"
