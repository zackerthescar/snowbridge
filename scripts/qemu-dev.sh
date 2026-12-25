#!/usr/bin/env bash
# Incremental developer build of the SnowBridge QEMU (run inside `nix develop`).
#   scripts/qemu-dev.sh          -> unpack (first time) + integrate src/device + configure + ninja
# Output binary: .build/qemu-build/qemu-system-x86_64
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/.build/qemu-src
BLD=$ROOT/.build/qemu-build
if [ ! -d "$SRC" ]; then
  mkdir -p "$ROOT/.build/unpack"
  tar xf "${QEMU_SRC_TARBALL:?run inside nix develop}" -C "$ROOT/.build/unpack"
  mv "$ROOT/.build/unpack"/qemu-* "$SRC"
  rmdir "$ROOT/.build/unpack"
fi
bash "$ROOT/scripts/integrate-qemu.sh" "$SRC" "$ROOT/src" symlink
if [ ! -f "$BLD/build.ninja" ]; then
  mkdir -p "$BLD"
  (cd "$BLD" && "$SRC/configure" --target-list=x86_64-softmmu \
      --enable-kvm --disable-docs --disable-werror --enable-debug-info \
      --enable-gtk --disable-sdl --enable-vnc --enable-slirp \
      --disable-jack --disable-pipewire --disable-pa)
fi
nice ninja -C "$BLD" qemu-system-x86_64 qemu-img "$@"
