#!/usr/bin/env bash
# Build and run the host-GL wire tests against .build/host/libsnowbridge-host.so (or $1 = alternative library).
set -euo pipefail
cd "$(dirname "$0")/../.."
if [ -z "${IN_NIX_SHELL:-}" ]; then exec nix develop -c "$0" "$@"; fi
LIB=${LIB:-.build/host/libsnowbridge-host.so}
# aliased IOSurface storage is opt-in in the product until guest acceptance; the tests exercise it (SNOWBRIDGE_GL_ALIAS=0 tests/host-gl/run.sh = CPU-copy path)
export SNOWBRIDGE_GL_ALIAS=${SNOWBRIDGE_GL_ALIAS:-1}
OUT=.build/host/tests; mkdir -p $OUT
W=.build/host/wire
V=third_party/vim
SANFLAG=""; case "$LIB" in *asan*) SANFLAG="-fsanitize=address,undefined";; esac
TESTS=${TESTS:-basic render strings threads coherence timeout reset present objects entrypoints}
for t in $TESTS; do
  # coherence calls the compat layer (CGL, IOSurface, hooked GL) directly instead of the wire protocol
  EXTRA=(); [ "$t" = coherence ] && EXTRA=(-I .build/host/gen "$(realpath "$LIB")" -lOpenGL "-Wl,-rpath,$(dirname "$(realpath "$LIB")")")
  gcc -std=gnu11 -O1 -g -Wall -Wno-unused-function -Wno-unused-variable -I tests/host-gl -I $W -I $V/PassthroughOpenGL -I $V/vendor/qemu/include -I $V/vendor/source/VMsvga2/vminclude \
      -I src/host/compat/include -DGL_GLEXT_PROTOTYPES $SANFLAG tests/host-gl/$t.c "${EXTRA[@]}" -o $OUT/$t -ldl -lm -lpthread
  echo "== $t"; $OUT/$t "$LIB"
done
