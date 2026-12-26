#!/usr/bin/env bash
# Build and run the host-GL wire tests against .build/host/libsnowbridge-host.so (or $1 = alternative library).
set -euo pipefail
cd "$(dirname "$0")/../.."
if [ -z "${IN_NIX_SHELL:-}" ]; then exec nix develop -c "$0" "$@"; fi
LIB=${LIB:-.build/host/libsnowbridge-host.so}
OUT=.build/host/tests; mkdir -p $OUT
W=.build/host/wire
V=third_party/vim
SANFLAG=""; case "$LIB" in *asan*) SANFLAG="-fsanitize=address,undefined";; esac
TESTS=${TESTS:-basic render strings threads coherence timeout reset}
for t in $TESTS; do
  gcc -std=gnu11 -O1 -g -Wall -Wno-unused-function -Wno-unused-variable -I tests/host-gl -I $W -I $V/PassthroughOpenGL -I $V/vendor/qemu/include -I $V/vendor/source/VMsvga2/vminclude \
      -I src/host/compat/include -DGL_GLEXT_PROTOTYPES $SANFLAG tests/host-gl/$t.c -o $OUT/$t -ldl -lm -lpthread
  echo "== $t"; $OUT/$t "$LIB"
done
