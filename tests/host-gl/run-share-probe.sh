#!/usr/bin/env bash
# Build and run the cross-share-group probe. Run inside `nix develop`. Vulkan headers/loader come from nixpkgs (not in the dev shell):
#   VULKAN_HEADERS=/nix/store/...-vulkan-headers  VULKAN_LOADER=/nix/store/...-vulkan-loader  [device index: 0 = NVIDIA, 1 = Mesa]
set -euo pipefail
cd "$(dirname "$0")/../.."; mkdir -p .build/host/tests
CF="$(pkg-config --cflags --libs egl gl)"
gcc -O1 -g -o .build/host/tests/share-probe tests/host-gl/share-probe.c $CF -lm
if [ -n "${VULKAN_HEADERS:-}" ] && [ -n "${VULKAN_LOADER:-}" ]; then
  gcc -O1 -g -DWITH_VULKAN -I"$VULKAN_HEADERS/include" -o .build/host/tests/share-probe-vk tests/host-gl/share-probe.c $CF -L"$VULKAN_LOADER/lib" -lvulkan -lm
  LD_LIBRARY_PATH="$VULKAN_LOADER/lib" .build/host/tests/share-probe-vk "${1:-0}"
else .build/host/tests/share-probe "${1:-0}"; fi
