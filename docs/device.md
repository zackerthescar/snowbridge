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
  com.apple.iokit.IOGraphicsFamily not found" - not in the installed prelinked kernelcache), `slto_us=750000` on SL (see below).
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

## Update 2026-12-25 (later)
- ESP is an **NVMe** device now (OVMF has a driver, 10.6/10.7 have none): macOS never sees it, so no "disk not readable"
  dialog. virtio-blk was tried first and made boot fail ("Error exiting boot services"). `ESP_VIRTIO=0` = old ide-hd.
- Default resolution 1280x800 (OpenCore GOP + panel props); `RES=WxH` sets both (panel max 2560x1600). Verified 1280x800 on SL.
- SL desktop at 1280x800 has window shadows (QE-style compositing works; the earlier "not QE" screenshots were an older .so).
- **Menu-bar bug (executor side, see mails)**: 18 boots at 1280x800 (guest/work/menubar, t=130 s): AccelCaps 11: 7 blue /
  1 grey(correct) / 1 missing; AccelCaps 15: 8 blue / 1 grey. Reference-correct bar = mean RGB ~(200,183,204); bad = (175,202,240):
  the translucent bar blended over the flat login-blue backdrop. Does not self-heal: Finder menu click, moving a window under
  the bar, wallpaper change, killall Dock/Finder/SystemUIServer all leave it (toggling AppleEnableMenuBarTransparency off ->
  opaque grey, on -> blue again). Not our publication path (same at both AccelCaps).
- **Idle host CPU ~200% (2 vCPUs at 100%) is NOT ours**: identical with VIM=0 (stock VGA, stock QEMU 11.1.2).
  Guest reports 99.5% idle, LAPIC timer is a long one-shot, interrupt rates are low, vCPU threads almost never sleep
  (voluntary ctxt switches ~1/s) => the SL 10.6.3 idle loop does not HLT under KVM. Tried without effect: `-cpu ...,-monitor`
  (CPU_EXTRA env knob in run.sh), boot-arg `idlehalt=1`; `-hypervisor` panics AppleIntelCPUPowerManagement ("Unsupported CPU");
  OpenCore Kernel.Block of AppleIntelCPUPowerManagement does not work (SL loads an mkext, Strategy Exclude corrupts it ->
  panic). Untested remedy: remove AppleIntelCPUPowerManagement(+Client).kext from /System/Library/Extensions in the guest and
  rebuild the mkext (`kextcache -m`). Host-side halt_poll_ns is 200000 (default).
- Lion 10.7.5 with the current .so, default CPU-primary path: desktop at 1280x800 with translucent menu bar + shadows,
  `rendering error 500` count 0 (executor's glHint fix), glprobe renders on the RTX 4090, typing reaches the guest (one
  dropped key in "hello" at 0.1 s/key: guest input lag). `GPU_PRESENT=1` (VIM AccelCaps 15 + GPU presentation + the
  `SBDisplayRegister` hook): Lion still stays on the boot console after >3 min => the executor's present path is not
  delivering dirty() yet; default stays CPU-primary.
- `SBDisplayRegister` hook: unregisters on unrealize, validates pitch (DESIGN.md "Display presentation hook").

## Open / not working
- SL menu bar blue (see above; executor).
- GPU_PRESENT=1 path not functional yet (needs executor-side presentation).
- SL idle CPU (generic, see above).
- SL sshd race: wait ~100 s after boot; `/Library/LaunchDaemons/com.kiloscale.sshfix.plist` in my sl overlay does two
  unload/load passes (+25 s / +40 s).
- Phase 2 (zero-copy VRAM/RAM import, Mach export) not implemented; those caps are not advertised.

## Packaging and SMP (2026-12-25, later)
- Idle CPU: fixed by the lead (`Kernel.Emulate.DummyPowerManagement`, default in `oc_config.py`); supersedes the idle-CPU
  notes above.
- ESP images are hash-stamped (`<img>.hash`) and written atomically; `run.sh` rebuilds whenever the content differs
  (`REBUILD_ESP=0` refuses a stale one). Non-default options (GPU_PRESENT, BOOT_ARGS, RES, ARCH, INSTALL, PICKER_TIMEOUT)
  go to `opencore-<os>-vim-custom.img`, so the default path never holds an experiment.
- Lion SMP=2 (now default except for INSTALL=1): `tests/device/smp-test.py lion 2 3` -> 3/3 boots, `hw.ncpu=2`, no panic
  reports, idle host CPU 3-4%, 201% with two busy loops, glprobe OK on the RTX 4090.
- `nix run .#sl` / `.#lion` / `.#install-payload`: flake packages QEMU (nixpkgs qemu + `integrate-qemu.sh`, x86_64 only),
  the executor `.so`, pinned OpenCore/HfsPlus downloads and the guest scripts/payload (`guest/mac/launch.sh`). State dirs
  are writable and separate from the store (`SNOWBRIDGE_STATE`, `SNOWBRIDGE_CACHE`). Window: `gtk,zoom-to-fit=off`
  (with zoom-to-fit, QEMU's default for devices taking size hints, the guest was shown at half size in a 640 px window).
- `tests/device/window-test.py`: runs the packaged launcher on a private Xvfb in a clean environment with a fresh state
  directory, types and clicks through X, verifies in the guest, shuts the guest down (QEMU exits).
- Launch checks must use the real session environment (NixOS exports a pipewire-jack `LD_LIBRARY_PATH` that broke QEMU;
  a clean `env -i` test hid it). `window-test.py` now inherits `systemctl --user show-environment` (X11 on a private Xvfb),
  `wayland-smoke.py` boots the launcher on a headless weston (the GTK Wayland backend). Audio (if added): pipewire/pa,
  tested the same way.

## SL spinlock panics: `slto_us` overflow (2026-12-25)
VIM's `slto_us=1000000` wraps XNU 1504's 32-bit `LockTimeOutTSC` when the guest TSC is >= 4.3 GHz. Measured in the guest
(`sudo dtrace -qn 'BEGIN{printf("%u",*(uint32_t*)&\`LockTimeOutTSC);exit(0);}'`): 1000000 -> 105026708 cycles (24 ms at
4.4 GHz, a tenth of Apple's default); 750000 -> 3299995503 (750 ms). Now 750000. Likely cause of the rare
"Spinlock acquisition timed out" panic in `_pmap_enter` (1 in ~40 boots); the rate after the fix has not been measured.
Lion sets no `slto_us` (default 250 ms fits).

## OpenCL on the default disks (2026-12-25)
`tests/device/opencl-install.py sl|lion` installed guest/opencl into `guest/images/{sl,lion}.qcow2` (rollback copies of
disk + NVRAM: `guest/work/rollback/*.pre-opencl`) and verified on the SnowBridge device: `cltest -g -b` 45/45 in x86_64
and i386 on both; Chess renders on both; screen saver Arabesque (Quartz Composer) renders on both, Flurry on SL (on Lion
the saver switch did not take effect, the shot still showed Arabesque); clean shutdown. Evidence:
`guest/work/ocl-default/`. The SL disk holds one panic report dated Dec 12 (predates SnowBridge; same
"Spinlock acquisition timed out" class, without any `slto_us`), none new.
SL panic-rate measurement with `slto_us=750000`: see "40-boot run" below.

## Zeroing accelerator kext + GL lock patch (2026-12-25)
Repro (`tests/device/kext-smoke.py sl|lion vim|<dir>`): Chess, `kill -9`, then `tests/guest-gl/nodraw.py` (presents without
drawing); non-black pixels of that window. VIM prebuilt: stale 10/10 (SL 36 % of the screen, Lion 100 %); unmodified
rebuild: same; zeroing build: 0 (SL 9/9 valid, Lion 10/10; the SL first iteration screenshots before the window is up).
glprobe + cltest 45/45 on all five boots, no new panics.
Comparison VIM vs zeroing kext (`tests/device/kext-accept.py`, SL, same executor, both with the patched GL library):
latency 0.05-0.09 s both; cifilters 41/41 within 1 level both (mean 0.053); OpenArena 1024x640 timedemo 35.9/35.8 vs
34.9/35.1 fps (-2.5 %, two runs per arm: cause not separated between bzero and compiler); full-screen OpenArena SIGTERM 3/3
clean exits; Chess and menu bar correct.
`install-payload.py` now patches `libVIMPassthroughOpenGL.dylib` with `guest/toolchain/patch-gl-reentrant-lock.py`
(`--no-patch` to opt out; unknown input => VIM's original + warning). Default disks updated (rollback:
`guest/work/rollback/*.pre-gllockpatch`); `tests/device/disk-update.py`: glprobe, `sigreent gpu quit` survives (SL, Lion).
Lesson: the kext's version variable also names its required `VMsvga2` version; change only `CFBundleVersion`.

## Asynchronous stream waits (DESIGN.md)
A stream op that waits for the GPU no longer holds a vCPU. Pieces:
* Capability: register 0x101A reads 0x53424153 when the device (`gl-async=on`, default) and the executor
  (`SBStreamWait`) support it. VIM's prebuilt kext ignores it (synchronous as before).
* Opt-in per op: our kext sets 0x40000000 in the packet's action for stream ops (2,3,5,6,7,8,10,11,13). The device waits
  on the vCPU for `gl-sync-budget-us` (default 2000), then stages the rest in host memory, finishes it on its own thread
  and answers PENDING (0x80000001). That thread only touches its job and the stream.
* The kext sleeps 1 ms (up to 4 ms after ~50 ms) holding only its client's packet lock, then resubmits with FETCH
  (0x20000000); the device answers immediately and, when done, copies to guest memory under the BQL after revalidating.
  A closing client or a pending SIGKILL adds ABORT (0x10000000): the host wait is cancelled and the stream dropped.
  No interrupt (VIM's framebuffer kext only wires it for backing notifications, which Linux lacks).
* Stats: QOM `x-gl-async-pending` on the device. Kext: `guest/kext/async-wait.patch`.
Test: `tests/device/async-test.py sl|lion` (SMP=2, tests/guest-gl/longwork with a munmap/fork thread, `kill -9` during a
20 s kernel). A/B and budget: `tests/device/async-ab.py`, `tests/device/glbench.c`.

Review fixes and results (2026-12-25): close (action 4) is also asynchronous (PENDING until the executor drained; an
aborted wait turns into this drained close); no stream is ever closed on a vCPU or under the BQL (a reaper thread does it;
kexts that do not poll wait with the BQL released). Caps: 256 MB staged, 64 streams awaiting close. The kext spin-polls
(`IODelay(100)`, interrupts and preemption on) for the first 8 ms before sleeping, so frame-sized ops do not pay the
1 ms sleep granularity. SL+Lion: longwork 0.5-20 s no stall, kill -9 0.2 s; `tests/device/close-test.py` (20 s delayed
void op, destroy / exit / kill -9 / reboot) VM stays live, no panic. A/B before (1.2.7) vs budget 2000, 3 rounds:
latency median 23 us both; OpenArena 1024x640 35.3 -> 34.8 fps (-1.4 %), 2560x1440 26.7 -> 26.5 (-0.8 %). Sleep-only
polling had cost -4 % at 1440p; budget 200 us was worse (-4 % at 1024), 4000 equal to 2000.

## 40-boot run (2026-12-25)
`tests/device/panic-rate.py 40` on the final build (kext 1.2.8, async device, SMP=2, `slto_us=750000`, otherwise idle host):
40/40 boots reached ssh with uptime >= 150 s, no panic, no new panic report. That bounds the boot panic rate below about
7 % (95 % confidence); it does not show zero. Results: `guest/work/panic-rate/results.tsv`. Boot only, no GL load.

## Zero-copy presentation consumer (gl-present=on, default off; ABI in DESIGN.md / src/device/sb-present.h)
`src/device/sb_present_gl.inc`: executor frames (dma-buf) -> GL scanout on GL displays; on others (VNC, none) the newest
frame is read back only when a client asks. Back to the 2D console on stopped(), reset / SVGA disable, or guest writes to
the framebuffer after 1 s without frames. QEMU has no 2D surface during a GL scanout (the device keeps its own pointer);
QMP screendump therefore fails under gtk/egl-headless, as with virtio-gpu-gl.
Tested with the stand-alone producer `tests/device/present-producer.c` (NVIDIA block-linear dma-bufs, no guest):
* headless: `-display none` readback; egl-headless + VNC; GTK in nested headless weston: upright, no fallbacks.
* real GNOME/Wayland desktop (`tests/device/desktop-window-test.py`): 56 and 57 frames/s of a 60 Hz producer, compositor
  frame callbacks p50 17 ms / p99 25 ms, window follows a mode switch; one run had 11 gaps > 50 ms in the 20 s after
  the switch, the other none. No new Xid.
* X11 (`GDK_BACKEND=x11`): `-display gtk,gl=on` aborts in QEMU's gtk-egl.c (eglCreateWindowSurface) with stock
  `-vga std` too: a QEMU/NVIDIA limitation on this host, independent of this device.
* Not tested: HiDPI (GDK_SCALE has no effect on Wayland; monitors are scale 1), minimise/restore and moving monitors
  (needs input or the user), presentation timestamps (GTK requests none), real guest frames, the framebuffer-write fallback.

### Upstream issue: QEMU `-display gtk,gl=on` aborts on X11 with NVIDIA
Seen with QEMU 11.1.2, NVIDIA 620.85, GNOME (Xwayland), no SnowBridge device involved. Minimal repro:
```
GDK_BACKEND=x11 qemu-system-x86_64 -S -nodefaults -m 64 -vga std -display gtk,gl=on
  -> qemu: egl: eglCreateWindowSurface failed
  -> ui/gtk-egl.c:63: gd_egl_init: Assertion `vc->gfx.esurface' failed.   (abort, core)
```
Wayland (`GtkGLArea` path) works. Not analysed further (likely the X visual of the GTK drawing area does not match the
EGL config). `guest/mac/launch.sh` therefore never selects `gl=on` outside a Wayland session (only relevant with
`SB_GL_PRESENT=1`). `sdl,gl=on` is untested: QEMU is built without SDL here.

### Swap interval: what the guest side offers today
The framebuffer kext has a virtual 60 Hz VBL (`FB/VMsvga2VBL.inc`), a free-running guest timer consumed by
IOGraphics/WindowServer; it is not tied to host presentation. The accelerator's `set_swap_interval` is a no-op and
`set_surface_vsync_options` returns unsupported; the host CGL drops `kCGLCPSwapInterval`. Nothing blocks a swap.

## Pointer position (usb-tablet)
Apple's IOHIDEventDriver removes `AbsoluteAxisBoundsRemovalPercentage` (default 15) percent of the logical range of an absolute
axis, meant for joysticks. For QEMU's `usb-tablet` that stretches the pointer by 1/0.85 about the screen centre: a click lands
up to 91 px (1280x800) or 181 px (2560x1440) from the host pointer. Every ESP built by `guest/mac/build-esp.py` injects the
codeless `SnowBridgeTablet.kext` (`guest/mac/config/oc_config.py`), which matches the tablet (0627:0001, mouse usage) with the
same Apple driver and the value 0. `SB_TABLET_FIX=0` leaves Apple's trimming in place; scripts that send positions over QMP to
such a guest pass `q.cal = qmp.tablet_cal_unfixed(w, h)`.

Check: `tests/device/pointer-test.py sl|lion WxH` (QEMU GTK window on a private Xvfb, host pointer moved by xdotool, guest
`CGEventGetLocation`). Measured: SL at 1280x800 and 2560x1440 and Lion at 1280x800: worst error 1 px with the fix, 91/181 px
(stretch 1.177) without; clicks, wheel and keys arrive as before. Not measured: Sierra (the same driver property exists in
later IOHIDFamily sources; unverified), the installer boot.
