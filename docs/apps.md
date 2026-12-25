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
* Not done: Lion (desktop not showing when last checked), 2560x1440, Dashboard ripple.
