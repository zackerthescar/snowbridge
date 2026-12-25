# VMsvga2Accel built by us

`prebuilt/{snowleopard,lion}/Kernel/VMsvga2Accel.kext` is what `build-esp.py` injects by default: VIM's vendored source
(`third_party/vim/vendor/source/VMsvga2`, Zenith432's VMsvga2 with VIM's changes; licences as there) plus
`zero-on-alloc.patch` and `async-wait.patch` (long GPU waits sleep in the guest; docs/device.md), cross-built on Linux. `BuildReceipt.plist` records compiler, patch and source hashes.
`SB_ACCEL_KEXT=vim` uses VIM's prebuilt instead; `SB_ACCEL_KEXT=<dir>` a `build.py` output. VMsvga2.kext (framebuffer)
is still VIM's prebuilt. `kextstat` version: 1.2.5 VIM, 1.2.6 unmodified rebuild, 1.2.8 patched (1.2.7 = zeroing only).

    nix develop -c guest/toolchain/build.sh          # 10.6 SDK (from your DVD image) + ld64
    nix develop -c guest/kext/build.py               # -> guest/work/kext  (--pristine: unmodified)
    nix develop -c guest/kext/compare.sh guest/work/kext   # imports/sections vs VIM's prebuilt

Why: memory the accelerator maps into user tasks (window/surface backings in kernel memory or VRAM, GL command buffer,
context page, fence buffers) was not zeroed, so a new process saw earlier processes' pixels (or kernel memory).
