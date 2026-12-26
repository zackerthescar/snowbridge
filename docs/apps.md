# Real applications (tests/guest-gl)

Only measured facts. Guest SL 10.6.3, 1024x768 screen, RTX 4090 (NVIDIA 620.85). KiloScale numbers are from its
emulated Radeon on the same host; where conditions differ it is said.

## How to measure
    nix develop -c tests/guest-gl/vm.sh snap            # freeze QEMU + executor built from HEAD (SNAP_TREE=work: working tree)
    nix develop -c tests/guest-gl/vm.sh run             # own overlay guest/work/apps/sl.qcow2 (copy of guest/work/cl/sl.qcow2: OpenCL + GL payload), ssh 2293
    nix develop -c tests/guest-gl/build.sh              # glprobe (32/64-bit)
    tests/guest-gl/{cifilters.py (runs in the guest), drv.py, tile.py}
Screenshots are QMP `screendump` (what a display would show); the guest's `screencapture` is the composited view.

## Renderer probe (glprobe, 32- and 64-bit, .so from e7f07c5)
* Accelerated context: `Intel HD Graphics 3000 (PassthroughOpenGL; NVIDIA GeForce RTX 4090/PCIe/SSE2)`, GL 2.1 / GLSL 1.20,
  rendererID 0x01036000, kCGLPFAAccelerated=1, GPU vertex+fragment processing=1, 99 extensions.
* Apple software renderer for comparison: rendererID 0x01020400, accelerated=0.
* Both pass clear/triangle/GLSL/texture readback. Shader-heavy fill: GPU 51-61 Gpixel/s, software 2 Mpixel/s;
  512x512 glReadPixels 1.1-1.6 ms (GPU).

## Games (.so from e7f07c5)
| app, 1024x640 window | result | note |
|---|---|---|
| OpenArena 0.8.8, oa_dm1, 9 bots, default com_maxfps 85 | renders correctly; 59-90 fps (samples 59,88,71,71,72,90) | KiloScale's recipe and command line; KiloScale: ~90 |
| same, com_maxfps 1000, r_swapInterval 0 | 97-190 fps (median ~119) | |
| Xonotic 0.8.2, afterslime, 3 bots, observer camera | renders correctly; 139-161 fps | showfps 1 (cl_showfps shows nothing) |
2560x1440 has not been measured.

## Core Image (cifilters.py: 41 filter runs, 512x512, CGL CIContext into an FBO vs CI's software renderer, device RGB)
KiloScale: "34 filters within 0.26 mean abs diff"; its script is not on disk, so this is a new, comparable one, not the same set.
* e7f07c5 / 95ea695 executor: **GPU CIContext output is entirely empty** ("ROI is not tilable"), because CGLQueryRendererInfo
  fails (bug 1), so CI sees no video memory.
* Working tree (23:02 and 23:16 builds, with executor's renderer-memory fix): 26 runs match (mean diff 0.031, worst 0.131;
  max single-pixel diff 124, CIColorPosterize, 0.05% of pixels), 15 differ (bug 2). Run one at a time, only CIBloom (14),
  CIGloom (58-88) and CIUnsharpMask (38.6) are wrong; the others fail only after earlier filters in the same process.
  Repro: `python cifilters.py o CIColorControls CIColorInvert CIGaussianBlur` -> blur all black.
* KiloScale's full-screen 5-filter chain (ci5.py unchanged, 1024x768, 23:16 build): animates on screen, 8.1-9.8 fps
  (KiloScale 6-9 fps, at its own screen size); on-screen vs software mean abs diff 61.5, vs off-screen GPU 4.1: not correct.

## Desktop effects (e7f07c5/95ea695 executor, screenshots looked at)
| effect | result |
|---|---|
| Expose (F9), Dashboard (F12; 23:02 build), genie minimise (mid-animation), Dock magnification | render correctly |
| Flurry screen saver | renders correctly |
| Arabesque, Shell (QC savers), e7f07c5/95ea695 | do not start: "QCScreenSaverView: Unsupported configuration" (bug 1) |
| Arabesque, Shell, Spectrum, 23:16 build | run (5-10% CPU) but **solid black**, also in guest screencapture (cause unproven; they use Core Image) |
| Dashboard ripple | not captured |

## Display latency (cmd+1/cmd+2 on a Finder window until screendump changes; 0.53 s is the measurement floor)
| executor | result |
|---|---|
| HEAD 95ea695 | 0.53 s, 10/10 |
| working tree 23:02 | 0.5-3.9 s, once >40 s; screendump lacked windows that guest screencapture showed; WindowServer 89% CPU |
| working tree 23:16 | 0.53 s, 8/8 |

## Bugs filed (to executor)
1. CGLQueryRendererInfo -> kCGLBadRendererInfo (10003); Apple's GLEngine in the same guest returns it fine. Fixed in the working tree.
2. GPU Core Image state-dependent black output; Bloom/Gloom/UnsharpMask wrong. Open.
3. Slow compositor in intermediate working-tree builds. Not seen in the 23:16 build.

## Other observations
* QEMU uses ~195% host CPU while the SL guest is idle (top guest process ~2%).
* SL's sshd often does not listen after boot; the overlay retries the reload (com.kiloscale.sshfix loop).
* Once, on the first boot with 95ea695's QEMU, Finder showed "The disk you inserted was not readable".
* /Library/Logs/DiagnosticReports collects configd crash reports on boot.
* Not done in that round: Lion, 2560x1440, Dashboard ripple.

## Round 2: HEAD 311d0e8 (includes 7675d01), executor built from HEAD, QEMU sha 53dc7900
`vm.sh` now mirrors run.sh: `RES=WxH` (firmware mode + panel), `GPU_PRESENT=1`, ESP on NVMe (the "disk not readable" dialog is gone).
The default screen is now 1280x800.

### SL regression check (1280x800)
* Compositor latency (cmd+1/cmd+2 to screendump change), 10x: 0.59-0.64 s every time; no stalls. (That floor is mostly PNG
  encoding; raw PPM screendumps give 0.21 s.)
* glprobe passes, renderer list shows the GPU with 2047 MiB.
* CI set: unchanged, 26 match (mean 0.031) / 15 differ (bug 2 is still open).
* QC savers Arabesque/Shell/Spectrum: start, render solid black. Flurry correct.

### 2560x1440 (SL)
| what | result |
|---|---|
| desktop | correct |
| latency, 10x (PPM) | 0.28 s once, then 0.21 s |
| OpenArena full screen, default cap | 57-65 fps |
| OpenArena full screen, uncapped | 59-62 fps (game at 100% of a guest CPU). KiloScale: 75 (window mode unstated) |
| OpenArena 1024x640 window on that desktop, uncapped | 27-166 fps, median ~55 (WindowServer 48% CPU) |
| same two with GPU_PRESENT=1 | full screen 36-51; window 43-114, median ~76 |
Six samples each with a moving game, so treat them as ranges.

* **Quit hang**: `killall` (SIGTERM) on full-screen OpenArena left it alive and the screen frozen on its last frame. Sample:
  the signal arrived inside `DGReadDrawable` (frame readback in the replacement GL library, lock held); ioquake3's handler
  calls `glDeleteTextures`, which takes the same lock: self-deadlock. `kill -9` recovers the desktop. Seen once.

### Lion 10.7.5 (1280x800, default publication, 1 vCPU)
| what | result |
|---|---|
| desktop | correct |
| glprobe 32/64 | GPU renderer, 2047 MiB, all PASS |
| cltest -g -b, x86_64 and i386 | 44/44 |
| latency, 10x (PPM) | 0.21-0.42 s; the first toggle had no visible change within 10 s (window was not yet active) |
| CI set | 25 match (mean 0.036) / 16 differ (SL's 15 + CIAffineTile) |
| CI full-screen chain | 7.5 fps, on-screen vs software 58 levels (wrong, as SL) |
| OpenArena 1024x640, default cap / uncapped | 48-62 / 40-70 fps (KiloScale Lion: 57 at 2560x1440) |
| Xonotic 1024x640 | 97-123 fps, correct |
| Flurry, **Arabesque** | both render correctly (so the black QC savers are SL-only) |
* Once on each OS a Finder icon view was blank (also in the guest's screencapture) after Core Image runs, until the view was
  toggled. Not reproduced when tried on purpose.

## Soak (soak.py 30, HEAD 311d0e8, SL 1280x800, SNOWBRIDGE_GL_DEBUG=1)
12 cycles, 31.6 min: OpenArena windowed + full screen, Xonotic, glprobe + cltest (GL sharing test; the first cycle's cltest
was missing on the overlay), CI set, TextEdit/Chess/Safari/System Preferences, Flurry, Dock restart. Sampled after every step (soak.csv).
| | start | cycle 1 | cycle 4 | cycle 8 | cycle 12 |
|---|---|---|---|---|---|
| QEMU RSS MiB (includes 4 GiB guest RAM) | 1310 | 2405 | 2920 | 3018 | 3081 |
| threads / fds | 11 / 72 | 12 / 78 | 11 / 80 | 11 / 78 | 10 / 78 |
| QEMU VRAM MiB | 38 | 44 | 44 | 47 | 48 |
| live CGL contexts / created | 4 / 6 | 4 / 40 | 4 / 148 | 4 / 292 | 4 / 436 |
| executor error lines | 0 | 0 | 0 | 0 | 0 |
No leak visible in contexts, threads, fds or VRAM; RSS growth slows as guest RAM gets touched (30 min cannot exclude a slow leak).
Afterwards no test app was left running and latency was 0.2 s. The soak's `display_alive` column is invalid (bug in the
check, since fixed). The guest wrote configd crash reports at every boot, and one loginwindow crash report around the
GPU_PRESENT=1 reboot (not investigated).

## Core Image bug 2: root cause (traced with DTrace in SL; fix proven on a private executor build, not in the tree)
1. CI renders into an FBO, later binds that buffer as a pbuffer texture with `CGLTexImagePBuffer`.
2. CGL sends selector 0x3e5 to every virtual screen. Screen 0 (the SnowBridge GLEngine) returns 0; screen 1, Apple's
   `GLEngineStock` software renderer, returns 10007 (kCGLBadState), so the call fails.
3. CI falls back to a CPU bitmap read through the old FBO texture from an unshared context: zeros.
4. Screen 1 is Apple's because the host never reports `DG_NATIVE_SOFTWARE` (our CGL layer has one virtual screen), so
   VIM's engine adds no recovery screen of its own.

Evidence (executor patched only to claim `DG_NATIVE_SOFTWARE`): CI set 41/41 match on SL and Lion (mean 0.053/0.054, was
26/15 and 25/16); full-screen chain off-screen GPU vs software 0.26 levels (was 58) and on screen 17.0, the same figures
KiloScale's own logs show for that script (0.26 / 18.6); 6.8-7.3 fps. `NSOpenGLPFANoRecovery` in the app also gives 41/41
on an unpatched build. The proper fix is a real second, non-accelerated virtual screen in the host CGL layer (executor);
an actual switch to that screen is untested. Not fixed by this: the three QC savers stay black on SL.
Lion only: cifilters.py ends with glGetError 0x502, with and without the recovery screen (not traced).
Tracing scripts: tests/guest-gl/ci_trace.d, ci_ctx.d, ci_qc.d (`CIWAIT=20 python cifilters.py ...` prints the PID).

## Acceptance on frozen builds (executor 1829443 = committed Core Image fix; HEAD = bcdac3e)
| check | SL | Lion |
|---|---|---|
| cifilters 41 (1829443) | 41/41, mean 0.053 | 41/41, mean 0.054 (ends with glGetError 0x502, untraced) |
| ci5 off-screen GPU vs software / on screen (1829443) | 0.26 / 17.0 (KiloScale 0.26 / 18.6), 9.3 fps | 0.26 / 17.0, 8.9 fps |
| glprobe, latency 10x (1829443) | PASS, 0.21 s (also at 2560x1440) | PASS, 0.21 s |
| cltest -g, 32/64 | 35/35 (1829443); -b 45/45 (HEAD) | 35/35 (1829443) |
| QC savers Arabesque/Shell/Spectrum | black on 1829443; **draw on HEAD** (share-group CL context) | draw |
| menu bar, 10 SL boots at 90/150/240 s (1829443) | 30/30 correct, never blue or missing | - |

Cause of the black SL savers: Quartz Composer creates an OpenCL context with the GL share group; NVIDIA cannot share
with EGL, the request was refused, and QC abandons rendering. It only queries the context, so an unshared one is enough.

## Frame rates: engine timedemos, 3 boots per cell, arm order alternating (tests/guest-gl/fpsab.py, medians)
Same camera and frame count in every run (OpenArena demo088-test1, 3398 frames; Xonotic the-big-keybench, 10510).
| test | 311d0e8 | bcdac3e | bcdac3e, NO_ZERO_TEXTURES=1 |
|---|---|---|---|
| SL OpenArena 1024x640 | 36.1 | 35.9 | 35.9 |
| SL Xonotic 1024x640 | 309.6 | 305.2 | 304.4 |
| SL OpenArena 2560x1440 full screen | 27.0 | 26.9 | 26.9 |
| Lion OpenArena 1024x640 | 23.7 | 23.2 | 23.3 |
| Lion Xonotic 1024x640 | 181.9 | **159.4 (-12%)** | 156.2 |
* Lion Xonotic is slower than 311d0e8 and zero-initialisation is not the cause. Not bisected.
* OpenArena's heavy demo (27-45 ms per frame) is far slower than the live small-room figures earlier in this file;
  `timedemo` is cheat-protected and must be given after `+demo`.
* A first Lion run was discarded: Lion's Resume relaunched Xonotic at login (ignoring the new arguments and running during
  OpenArena). The overlay now has Resume off and the script kills stray games.
* The 2560x1440 live figures earlier are not comparable with KiloScale's 75/57 fps: its camera and mode are unknown.

## Open
* **Stale pixels across processes (HEAD bcdac3e, SL):** after a game is killed, a new GL window that only calls
  flushBuffer shows earlier processes' frames, up to a complete readable full-screen frame
  (tests/guest-gl/nodraw.py; guest/work/apps/leak-nodraw-*.png). Zero-initialised textures/buffers do not cover it.
* OpenArena SIGTERM self-deadlock: fixed by a binary patch that is proposed below, not yet installed by anything.
* SL 10.6.3 panicked once at boot (spinlock timeout); `device` traced it to the slto_us boot-arg (fixed in 9b58698).

## OpenArena SIGTERM deadlock: proposed guest patch (guest/toolchain/patch-gl-reentrant-lock.py)
A handler calling GL while the same thread is inside a GL call relocks the client's connection lock and hangs; Apple's
software GL survives it (tests/guest-gl/sigreent.c, `./sigreent gpu quit`).
* Rebuilding VIM's client is not practical: its generators need the 10.9 SDK's 974-slot gliDispatch.h, and the shipped
  wire archive holds only the host-side generated files.
* **A recursive lock is wrong:** the nested request went onto the busy connection and the SL guest kernel panicked
  (pmap_flush_tlbs timeout, thread sigreent; guest/work/apps/sl-panic-recursive-lock.png). That a guest process can get
  there is a robustness question for the kext/device path, not only for this patch.
* The patch makes connection->lock error-checking and, on EDEADLK, marks the connection dead so the nested calls are
  dropped. 30 call sites + 1 init per slice, stubs in unused padding, SHA-256 guard for the SL and Lion dylibs.
| check (patched library) | SL | Lion |
|---|---|---|
| handler calls GL inside glReadPixels and exits, x86_64 + i386 | pass (unpatched: hang) | pass (unpatched: hang) |
| handler returns, 20 nested calls (x86_64) | returns | returns |
| glprobe, cltest -g 32/64, cifilters | pass, 36/36, 41/41 | pass, 36/36, 41/41 |
| `kill -TERM` full-screen OpenArena, 10x | 9 clean, 1 hang | not run |
| OpenArena timedemo, patched/original/patched/original | 25.1/25.1/25.1/25.1 fps | not run |
The one remaining OpenArena hang is the game's own: the signal interrupted malloc and its handler called free
(speex_encoder_destroy). No patch of the GL library fixes that; only kill -9 (or the game) does.
To adopt: install-payload.py (device) runs the script on libVIMPassthroughOpenGL.dylib before installing it. Not tried:
code-signature enforcement beyond loading it (both guests load the patched, now mis-signed, file).

## Long GPU work on SMP=2 guests: BEFORE baseline for the asynchronous waits (HEAD 66ff416)
    nix develop -c tests/guest-gl/vm.sh snap; nix develop -c tests/guest-gl/build.sh
    nix develop -c python3 tests/guest-gl/longwork.py sl      # and lion: CSV + "SUMMARY" line, exit status 0 = all pass
The device runs each exchange on the vCPU thread, so that CPU takes no interrupts until the host answers. One long
operation with a tiny footprint (64 work-items, 8x8 viewport), with and without a second thread of the same process doing
mmap/munmap/fork:
| | SL 10.6.3 | Lion 10.7.5 |
|---|---|---|
| with second thread, 0.5 s (CL finish/events, GL finish/readpixels) | survives; that thread frozen 0.5 s | survives, same |
| with second thread, 1 s (all four) | **kernel panic** (pmap_flush_tlbs) | survives; thread frozen 1 s |
| with second thread, CL 2/5/20 s | panics (1 s already) | survives; thread frozen for the whole operation |
| no second thread, CL 5 s | **panic**; ssh 10 s, screen frozen | survives; screen updates only when it ends |
| no second thread, CL 20 s | - (5 s panics) | survives; **no screen update for > 8 s**, ssh 5 s |
| no second thread, GL (killed by the host at ~4.5 s) | **panic** in WindowServer (VMsvga2Accel IOFree) | survives |
* So on SL any application's GPU wait over about 0.75 s (slto_us) can take the whole system down.
* **Host side:** a GLSL draw of ~4.5 s is killed by the NVIDIA driver (`Xid 109 CTX SWITCH TIMEOUT`, 14 in this
  session, all from these runs) on the GPU driving the desktop, and the guest gets **no GL error**. GL results nominally
  longer than that in the longwork-*.csv files of this session are invalid; longwork.py now stops GL at 2 s and fails
  a case that causes an Xid. A guest can therefore disturb the host's display GPU.

## Long GPU work AFTER the asynchronous waits: acceptance (tests/guest-gl/longwork.py, delay mode)
QEMU and kext: device's async build before it was committed (QEMU sha 803ff940..., gl-async, sync budget 2000 us; kext
1.2.8 via SB_ACCEL_KEXT=guest/work/kext); executor built from b5c0dff. The long wait is an artificial host-side delay
(exact, no GPU load) on clFinish/clWaitForEvents or on what a guest glFinish/glReadPixels sends.
| SMP=2 | SL 10.6.3 | Lion 10.7.5 |
|---|---|---|
| with second thread, CL and GL, requested 0.5 to 20 s (GL waits are twice that: two delayed commands) | no panic; that thread never stalls (0.00 s) | no panic; stall at most 0.01 s |
| no second thread, CL 5 and 20 s | Apple menu opens in 0.10-0.11 s, ssh 0.09 s | same |
| no second thread, GL 10 and 40 s waits | complete | complete |
Before: SL panicked at 1 s with a second thread, Lion froze for the whole operation. No host Xid during these runs.
Not covered: GL UI liveness (the GL delay also holds back WindowServer), real GPU kernels (only device's smoke test),
cancellation by killing a waiting process (device reported it; not run here), Lion's sleep/wake or guest reboot with a wait
pending. Three faults of the test itself were fixed on the way (a focus-dependent UI probe, a global delay that froze the
compositor, a probe that landed in the delayed GL setup), so earlier "ui-frozen" / "probe missed" rows are not results.

### Rerun on the final async build (close action, 8 ms spin-poll; kext 1.2.8 from guest/kext/prebuilt, no override)
QEMU sha d3f1e8bb..., executor from the working tree of 992892d (uncommitted at the time). `longwork.py sl` and `lion`:
**28/28 pass on each**, no panic, no skip, no host Xid. Second-thread stall at most 0.04 s; UI live during CL waits up
to 20 s (Apple menu 0.10-0.15 s); GL waits now last the requested time (one delayed command, was two).

## Frames that reach the screen (tests/guest-gl/present.py)
**RETRACTED 2026-12-26: every window-drag number in this section.** The test pointer was not calibrated and often missed the title bar, so the window
was not moving. Full-screen, latency and game numbers do not use the pointer and stand.
Valid re-measurement (device, 2026-12-26; default path, 60 pointer moves/s injected, window moved 57-60/s; composited changes/s, 3 x 15 s):
SL 1280x800 45/38/44, 1080p 59/53/57, 1440p 37/51/49; Lion 1280x800 59/50/50, 1080p 55/49/50, 1440p 47/46/50.
How measured: `framemark` draws a frame number as a bar code and reports each swap over UDP; a probe in the device
(sb-present-probe.h, `SNOWBRIDGE_PRESENT_PROBE`) reads the codes in every rectangle published to QEMU's console surface.
QEMU ran `-display gtk,zoom-to-fit=off` on a private headless Weston (with `-display none` nothing is published). QEMU sha
496ee8b4..., executor from e6e8278, one VM, one run per cell, x86_64 and i386, vsync 0 and 1 (ranges cover all four).
Not measured: what the host UI and compositor do with the surface afterwards.

| framemark | displayed of rendered fps | latency ms p50 / p95 | torn / backwards |
|---|---|---|---|
| SL default, 1024x640 window | 58-60 of 750-848 | 16-16 / 23 | 0% / 0 |
| SL default, 1280x800 full | 60-60 of 1082-1210 | 13-14 / 21 | 0% / 0 |
| SL default, 2560x1440 full | 30-30 of 483-670 | 26-28 / 36 | 0% / 0 |
| SL GPU_PRESENT=1, 1024x640 window | 59-59 of 775-866 | 16-16 / 23 | 0% / 0 |
| SL GPU_PRESENT=1, 1280x800 full | 60-60 of 1078-1209 | 14-14 / 21 | 0% / 0 |
| SL GPU_PRESENT=1, 2560x1440 full | 30-30 of 470-506 | 27-28 / 38 | 0% / 0 |
| Lion default, 1024x640 window | 59-60 of 823-875 | 16-16 / 23 | 0% / 0 |
| Lion default, 1280x800 full | 59-59 of 1134-1273 | 14-14 / 21 | 0% / 0 |
| Lion default, 2560x1440 full | 30-30 of 531-581 | 28-28 / 36 | 0% / 0 |
| Lion GPU_PRESENT=1, any | **nothing reaches the screen**: frozen boot console while the guest desktop runs | - | - |

Displayed distinct pictures per second; for games the engine's timedemo average in brackets:

| | SL default | SL GPU_PRESENT=1 | Lion default |
|---|---|---|---|
| Finder window drag, 1280x800 (60 pointer moves/s) | 22 | 22 | 24 |
| same, 2560x1440 | 4 | 4 | 4 |
| OpenArena 1024x640 window | 34 (34) | 34 (34) | 22 (23) |
| OpenArena 1280x800 full | 36 (34) | 36 (34) | 36 (33) |
| OpenArena 2560x1440 full | 26 (24) | 26 (25) | 25 (24) |
| Xonotic 1024x640 window | 60 (281) | 60 (279) | 58 (141) |
| Xonotic 1280x800 full | 62 (97) | 62 (96) | 60 (209) |
| Xonotic 2560x1440 full | 34 (36) | 35 (35) | 30 (65) |

* The screen gets about **60 pictures a second at 1024x640 and 1280x800, and 30 at 2560x1440**, however fast the guest
  renders (92-96% of framemark's frames are never shown). Ordinary windows are published from QEMU's UI refresh. Why it is
  half that rate at 1440p I did not investigate.
* vsync=1 does not throttle the guest at all.
* No torn or out-of-order publication was seen.
* **Window drag at 2560x1440 is about 4 pictures a second** (8 publications/s) against about 22 (58) at 1280x800. The drag
  numbers come from a 64x36-pixel hash of the screen and can miss small changes; the publication rate does not.
* Full-screen Xonotic at 1280x800 on SL publishes faster than 60/s (presumably through the executor's dirty callback rather than the refresh timer; not traced).
* GPU_PRESENT=1 makes no measurable difference on SL and does not work on Lion (as oc_config.py already notes).

## Lion: menu bar missing after boot (cause found, no fix applied)
`com.apple.dock.extra` (the Dock's XPC helper; no menus, no windows) is the **active application** after login. Finder
still owns the menu bar but is not active, and the WindowServer keeps the `Menubar` window and SystemUIServer's items
ordered off screen. Nothing changes this by itself (10 min watch). Guest `screencapture` shows no bar either, so it is
window state in the guest, not drawing or publication. `tell application "Finder" to activate` (or opening any app)
brings it back at once. Evidence: guest/work/apps/menubar/; advance.py boot shots: Lion 5/5 without bar, SL 0/5.
**Discriminating test** (tests/guest-gl/menubar.py, 9 boots, arms alternating, throwaway overlays, bar judged at 60/80/100 s):
| arm | boots without menu bar |
|---|---|
| our device, nothing talks to the guest | 2 of 3 |
| our device, ssh polled from power-on | 1 of 3 |
| stock VGA, no VIM kexts, ssh polled | 1 of 3 |
So it is neither caused by ssh polling nor by our device: **closed, no workaround**. Caveats: small numbers; the stock arm
still boots our app-test disk (our GL/CL libraries installed, a Finder window restored at login), so it is not a pristine
Lion. Not run: GPU_PRESENT=1, a pristine disk. Test scripts that need the bar should activate Finder first.
