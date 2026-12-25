# device agent notes (QEMU device, boot, guest payload)

## What was built
- `src/device/`: VIM's modified `vmware-svga` (PCI 15ad:0405, register interface unchanged) ported to QEMU 11.1.2
  (`vmware_vga.c`, `vmware_passthrough_opengl{,_notify}.inc`, `..._transport.h`, `vim-vram-memory.h`, `include/hw/display/vim-*.h`).
  VIM's tree is QEMU 11.1.50; `vmware_vga.c` differs from stock 11.1.2 only by VIM's changes. Needed beyond that file: the
  trace event `vmware_cursor_define` (added by `scripts/integrate-qemu.sh`). Not ported (Apple-only / not needed):
  `ui/vim-display.c`, `QemuUIInfo.logical_scale` (we pass scale 0), `vim-gl-headless.c`, ICH9 `x-apic-pirq-f-native-only`
  (our slot layout works without it), Mach VRAM/RAM export.
- Linux changes: the `#ifdef __APPLE__` dlopen transport is now `VIM_GL_INPROCESS` (Apple or Linux). New qdev props
  `gl-library=<abs path of .so>` (falls back to `$VIM_PASSTHROUGH_OPENGL_INPROCESS_LIBRARY`) and `event-scanout=on|off`
  (property form of `VIM_DISPLAY_EVENT_DRIVEN`; default off, display works without it). The library is loaded at realize
  time; a bad path/ABI fails device creation (no silent socket fallback when a library is configured; without a library the
  original loopback-TCP comparison path :18091 remains, as in VIM).
- Capabilities: every VIM_GL_* cap the device advertises is backed by guest-RAM/VRAM scatter via `address_space_map` and the
  executor byte stream; nothing in them needs Mach. `VIM_GL_NOTIFY` is advertised only if the library exports
  `VIMPassthroughOpenGLBackingNotifyGetAPI`. `DRAINED_CLOSE` is returned for ABI-2 libraries (as VIM).
- BQL: the existing protocol (wait_begin/wait_end drops the BQL around native I/O, epoch/token checks, memory_region_ref of
  VRAM, reentrancy-guard handling) is kept as-is; it ran under KVM with `-smp 2` (SL) without incident in all tests.
- **Display fix (ours)**: `SVGA_REG_WIDTH/HEIGHT` reads while SVGA is not enabled now run `gfx_update` first. VMsvga2 claims
  "the firmware mode" from these registers; with no display client attached (headless `-display none`) QEMU never refreshed
  the console from the VBE framebuffer and the registers returned the stale 640x480, shearing the whole desktop.
  `run.sh` additionally always attaches a (client-less) VNC unix socket as display listener.

## Build / run
```
nix develop -c bash scripts/qemu-dev.sh          # -> .build/qemu-build/qemu-system-x86_64 (symlinks src/device into .build/qemu-src)
# always run that binary inside `nix develop -c` (host libs); jack/pipewire/pa/sdl are disabled in the dev build
nix develop -c env OSNAME=sl SSH_PORT=2299 QMP=$PWD/guest/work/dev.qmp EPHEMERAL=0 bash guest/mac/run.sh    # or OSNAME=lion
nix develop -c python3 guest/mac/install-payload.py --port 2299            # once per guest disk (idempotent; --uninstall)
nix develop -c bash tests/device/stub-stream-test.sh                      # guest -> executor boundary proof with a logging stub
```
`run.sh` knobs: `VIM=1|0` (0 = stock VGA control), `GL_LIB` (default `.build/host/libsnowbridge-host.so`; `GL_LIB=` none),
`SVGA_ADDR` (0x4), `VGAMEM_MB` (512), `PANEL_W/H`, `EVENT_SCANOUT=1`, `GPU_PRESENT=1`, `VNC=` (empty: no listener),
plus the old `EPHEMERAL MEM SMP BOOT_ARGS EXTRA ...`. SL gets `VIM_PASSTHROUGH_OPENGL_MAX_VRAM_MB=2047` like VIM (set it empty to unset).
`collect.sh sl|lion [1|0]` automates boot + diagnostics (mode 1 = SnowBridge device).

## Guest boot / kexts (how the guests are wired)
- OVMF's own QemuVideoDxe drives the vmware-svga as boot GOP (no custom option ROM needed): OpenCore picker + boot
  logo work; macOS framebuffer then takes over. `vgamem_mb=512` -> BAR1 512 MB below 4 GB (fits with 4G RAM).
- VIM injects the kernel side through OpenCore, nothing is written to the guest disk: `build-esp.py --vim` copies
  `third_party/vim/prebuilt/PassthroughOpenGL/{snowleopard,lion}/Kernel/{VMsvga2,VMsvga2Accel}.kext` into the ESP and applies
  VIM's plist edits (IOHardwareModel "Intel HD Graphics 3000", AGPM-enabler claim, AccelCaps). Extra OpenCore bits:
  `Kernel.Force` of the guest's own flat `IOGraphicsFamily.kext` (VMsvga2 otherwise fails: "library kext
  com.apple.iokit.IOGraphicsFamily not found" - not in the installed prelinked kernelcache), `slto_us=1000000` on SL (VIM).
- AccelCaps: VIM ships 15 + `VIMDirectGLGPUPresentation=true` (the macOS host app scans the GPU primary out). Without
  that consumer Lion stays on the stale boot console (measured). Default here: AccelCaps 11, no GPU presentation => the
  compositor frame is read back (DG_READ_DRAWABLE) and published with UPDATE. `GPU_PRESENT=1` restores VIM's values.
- Userland (`install-payload.py`): mirrors VIM's `opengl-install-bootstrap.m Installed()`: replacement `GLEngine` +
  `libVIMPassthroughOpenGL.dylib` in `OpenGL.framework/.../GLEngine.bundle`, Apple's engine kept as `GLEngineStock.bundle`
  and in `/Library/Application Support/SnowBridge/OriginalGraphics/<build>/`, `VMsvga2GA.plugin` in /System/Library/Extensions.
  No dyld-cache / kext-cache step is needed (kexts come from OpenCore; the engine is a bundle). VIM's helper agents
  (opengl-guest-agent, display-agent, clipboard, SMB ...) are deliberately not installed: they talk to VIM's macOS host app.

## SL 10.6.3 (10D575) vs payload built for 10K549 / 10A432
`native-cgl-recovery.c` patches Apple's `CGLCreateContext` by exact byte pattern ("snow" = 10K549 layout, "snow_retail" =
10A432) and declines otherwise. I extracted 10D575's `OpenGL.framework/OpenGL` from the guest and searched the patterns:
the "snow" pattern matches exactly once in both the x86_64 and i386 slices (retail pattern 0), so the guard accepts 10.6.3
and **no 10.6.8 update was needed**. Verified live: CGL context creation and rendering work on 10.6.3 (see below).

## Verified (evidence in guest/work/mac-results/ unless noted)
- SL 10.6.3 desktop on the SnowBridge device with VMsvga2/VMsvga2Accel loaded (`kextstat`), `sl-vmsvga2-desktop.png`.
- Streams reach the executor boundary: logging stub shows `DLG1` HELLO (209 bytes) per client (`tests/device/stub-stream-test.sh`).
- With the real executor (RTX 4090, NVIDIA 620.85): Chess renders its 3D board (`sl-chess-gl.png`);
  `tests/device/glprobe.c` run in the guest (SL and Lion): `GL_RENDERER=Intel HD Graphics 3000 (PassthroughOpenGL; NVIDIA GeForce RTX 4090/PCIe/SSE2)`,
  FBO clear + triangle read back correct pixels, `CGDisplayUsesOpenGLAcceleration(main)=1` (SL).
- Lion 10.7.5 desktop with GL engine on the host GPU (`lion-gl-desktop.png`, window shadows present), glprobe as above.

## Open / not working
- **Quartz Extreme on SL is NOT confirmed**: desktop has opaque menu bar and no window shadows (unlike
  KiloScale/docs/screenshots/snow-leopard-desktop.jpg), `system_profiler` shows no QE line; apps (Chess, glprobe) are
  GPU-accelerated and CG says the display uses GL acceleration. opencl's VM reported shadows with the same payload; not
  reproduced on this overlay (tried AccelCaps 11/15, with/without MAX_VRAM env). Needs WindowServer-side tracing.
- Lion logs one `CoreAnimation: rendering error 500` at login; desktop works.
- Resolution stays 1024x768 (OpenCore `Resolution`; the device panel properties are 1280x800).
- "The disk you inserted was not readable" dialog at login = the OpenCore ESP disk (GPT/FAT32) seen by macOS; harmless.
- SL sshd race (launchd does not bind :22 for ~1-2 min): `/Library/LaunchDaemons/com.kiloscale.sshfix.plist` in my
  `guest/images/sl.qcow2` overlay was improved (two unload/load passes at +25 s/+40 s). Wait ~100 s after boot before ssh.
- Phase 2 (zero-copy VRAM/RAM import, Mach export) is not implemented; those caps are not advertised.
