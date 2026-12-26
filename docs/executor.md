# Executor (host GL) — src/host, third_party/vim/PassthroughOpenGL

`scripts/build-host.sh` builds `.build/host/libsnowbridge-host.so` (ASan/UBSan: `SANITIZE=asan` -> `.build/host-asan/`).
It compiles VIM's unmodified executor translation unit (`passthrough-opengl-host.c` + everything it `#include`s) for
Linux x86_64 against a compat layer (`src/host/compat`) that supplies the macOS APIs the executor was written against.
Exports: `VIMPassthroughOpenGLInprocessGetAPI` (ABI 2). `VIMPassthroughOpenGLBackingNotifyGetAPI` is not provided (its
code path `VIM_BACKING_ASYNC_EXPERIMENT` is a research mode that needs the zero-copy RAM mapping, see below).

Run the tests: `tests/host-gl/run.sh` (env `TESTS="basic render strings threads"`, `LIB=...` for another build,
`SNOWBRIDGE_GL_DEVICE=mesa`). They speak the real wire (HELLO/CREATE/RESIZE/ops/READ_DRAWABLE/surface ops) through the
in-process API and compare pixels. NVIDIA: all pass; Mesa radeonsi: all pass; ASan+UBSan(+LSan) on Mesa: clean
(NVIDIA's EGL does not run under ASan).

## Environment
| variable | meaning |
|---|---|
| `SNOWBRIDGE_GL_DEVICE` | `nvidia`, `mesa`/`amd`, `software` (llvmpipe), device index, or `/dev/dri/renderDNNN`. Default: first initialisable hardware EGL device. An explicit choice is never silently replaced. |
| `SNOWBRIDGE_GL_DEBUG=1` | compat-layer log lines (`snowbridge-gl: ...`): device, IOSurface pulls, context lifecycle |
| `SNOWBRIDGE_GL_UNMASK=1` | disable the capability mask below (bring-up experiments only) |
| `SNOWBRIDGE_OPENCL=0` (build) | build without the OpenCL executor |
| `VIM_PASSTHROUGH_OPENGL_*` | VIM's own diagnostics switches (unchanged) |

## Compat layer (src/host/compat)
* `cgl_egl.c` — CGL on EGL: one EGLDisplay on a chosen EGL device (EGL_EXT_platform_device), surfaceless contexts, EGL share
  groups = CGL share groups, one current context per thread. Legacy profile = desktop **compatibility** profile (highest the
  driver gives), 3_2_Core -> core 3.2+, GL4_Core -> core 4.1+. One virtual screen (the real GPU; (see 'Software recovery virtual screen' below)).
  Renderer IDs: NVIDIA 0x22400, Mesa 0x21C00, software 0x20400; VRAM size only if the kernel reports it (never invented).
  `SBCGLShareGroupGetEGL` / `SnowBridgeCLResolveGLShareGroup` give OpenCL the EGLDisplay/EGLContext of a share group.
* `cgl_iosurface.c`, `iosurface.c` — IOSurface = refcounted mmap block (stride aligned to 64 B like Apple), bound to
  `GL_TEXTURE_RECTANGLE` by `CGLTexImageIOSurface2D` with **explicit coherence** (see the header comment of
  cgl_iosurface.c): Lock pulls GPU-newer data into memory (glGetTexImage of the writer texture, compared first), Unlock after
  write refreshes bound textures (immediately if a context of their group is current, else at next make-current /
  glBindTexture / FBO attach). The "GPU writer" mark is set when a bound texture is attached to an FBO or written with
  Tex(Sub)Image/CopyTexSubImage and stays set (sticky) so every Lock re-reads it. Designed so the memory block can later
  become a dmabuf/EXT_memory_object import.
* `glproc.c` + generated `glproc-table.c`/`sb-glproc.h` (`src/host/gen-glproc.py`): the executor probes GL features with
  `dlsym(RTLD_DEFAULT,"glFoo")` (857 sites in the generated dispatcher, NULL => GL_INVALID_OPERATION). Under libglvnd every
  name resolves, so `dlsym` is macro-redirected to `sb_dlsym`, which answers from the host driver's real version/extension list
  (a probe context) using the declaring `#ifndef GL_xxx` block of glext.h for each function. Extension entry points are called
  through `eglGetProcAddress` pointers; APPLE-only functions are emulated (below) or reported unavailable.
* `pixelstore.c` — `GL_PACK/UNPACK_ROW_BYTES_APPLE` and `GL_UNPACK_CLIENT_STORAGE_APPLE` are emulated per CGL context
  (set/get hooks) and translated to ROW_LENGTH/ALIGNMENT around every pixel transfer (Tex*Image1/2/3D, ReadPixels, DrawPixels,
  GetTexImage). A row stride that is not a multiple of the element size is refused with GL_INVALID_OPERATION.
* `ycbcr.c` — YCbCr->RGBA conversion. `apple_emul.c` — GL_APPLE_vertex_array_object (-> ARB VAO), GL_APPLE_flush_buffer_range's FlushMappedBufferRangeAPPLE,
  GL_APPLE_flush_render (Flush/FinishRenderAPPLE), GL_APPLE_fence (-> ARB_sync, per share group name table),
  Test/FinishObjectAPPLE; guest-visible `GL_VERSION`/`GLSL` strings (see below); Begin/End bracket tracking.
* `cf.c`, `dispatch.c`, `snowbridge-*.h` — CoreFoundation subset, serial dispatch queues, stubs for the compiled-out pieces.

### Compiled out (and what the protocol says instead)
| piece | result |
|---|---|
| Mach executor / Mach streams | not built; only the in-process ABI exists |
| VRAM / RAM shared-memory drawables (`vim-vram-memory.h`, Mach ports) | `DGVRAMAvailable()==0` => `DG_CAP_VRAM_*`, `RAM_DRAWABLES`, scoped/prepared/backing-* bits are **not** advertised; guests use the bounded stream/scatter path (phase 2: memfd import) |
| display agent presenter (`direct-display-sender-host.c`) | no endpoint => `DG_CAP_SURFACE_PRESENT_VERSION` not advertised |
| VideoToolbox bridge | `VIM_VIDEO_HELLO` closes the stream; `DG_FEATURE3_VIDEO_IOSURFACE` masked |
| OpenCL | built in (links the ICD loader); `VIM_CL_HELLO` is served by src/host/cl |

## Guest-visible strings
`GL_VENDOR`/`GL_RENDERER` are the host's (the guest frontend relabels them as the period Intel GPU). `GL_VERSION` is the
profile's API level, not the host's: Legacy `2.1 <host driver suffix>`, 3_2_Core `3.2 ...`, GL4_Core `4.1 ...` (never above
what the host context has); `GL_SHADING_LANGUAGE_VERSION` 1.20 / 1.50 / 4.10. Extensions: the executor's own filter against
the host's real extension string, plus emulations only where the capability bit is advertised.

## HELLO capability audit
The executor derives most `features*` bits from `dlsym` probes (=> host driver truth, see above). `policy.c` additionally
removes bits whose Apple-specific path is not implemented/verified on Linux:

| bit | state | evidence / reason |
|---|---|---|
| `DG_CAP_APPLE_VIDEO_TEXTURES`, `DG_FEATURE_IOSURFACE_PACKED_422` | advertised | GL_APPLE_ycbcr_422 = CPU BT.601 video-range conversion to RGBA8 at upload (TexImage2D/TexSubImage2D and CGLTexImageIOSurface2D with YCBCR format); client_storage = no-op (indirect renderer); texture_range / TEXTURE_STORAGE_HINT_APPLE = stored hint state. Test: render.c `t_ycbcr`, `t_texture_hint` (2vuy and yuvs). The host-visible extension string gains GL_APPLE_ycbcr_422 / client_storage / texture_range / vertex_array_object for Legacy contexts only. IOSurface-bound packed 4:2:2 is implemented but not yet wire-tested |
| `DG_FEATURE2_APPLE_ARRAYS` | **masked** | would advertise GL_APPLE_vertex_array_range/element_array; no host equivalent wired |
| `DG_FEATURE3_VIDEO_IOSURFACE` | **masked** | VideoToolbox is macOS-only |
| `DG_FEATURE3_CL_SHAREGROUP` | masked only when built without OpenCL | |
| `OBJECT_PURGEABLE`, `APPLE_EVALUATORS`, `POINT_SIZE_ARRAY`, `LEGACY_SAMPLE_PASS`, `VERTEX_BLEND` | derived: absent | probes fail (no host driver provides APPLE_object_purgeable, APPLE_vertex_point_size, SamplePass, ARB_vertex_blend) |
| `LEGACY_COMBINERS` | derived: NVIDIA present / Mesa absent | NV_register_combiners really exists on NVIDIA compat contexts |
| surface/IOSurface/drawable protocol bits (RETAINED_SURFACES ... SEALED_REGIONS, IOSURFACE_TEXTURE/FLOAT/ROWS/L8/LA8, TYPED_SURFACES) | advertised | tests/host-gl/render.c: acquire/upload/bind/publish round trip, RGBA16F/32F FBO with ARB fp |
| ARB_PROGRAMS | advertised | ARB fp test (constant colour; float target) |
| core/GL4 profile | advertised when the device gives a core 4.1 context | `gl4_core_ok` from the probe |

Add a wire test before removing an entry from the mask.

## Known limitations
* **Two contexts interleaved inside glBegin on one stream**: NVIDIA's EGL corrupts the driver when a context is unbound inside
  glBegin/glEnd (macOS tolerates it). The compat layer tracks the bracket and *refuses* the switch (stream closes cleanly,
  message `refusing to switch GL contexts inside glBegin/glEnd`) instead of crashing. The executor's own stream teardown
  closes an open primitive first (patch in `DGInterpreterDestroy`).
* IOSurface sampling coherence is by explicit sync points (bind/attach/lock/make-current), not hardware aliasing: a texture
  that keeps sampling an IOSurface while another context writes it sees the update at its next glBindTexture.
* Only single-plane IOSurfaces; no zero-copy guest RAM/VRAM yet.

## Edits to third_party/vim (all `#ifdef __linux__`/`SNOWBRIDGE`)
`passthrough-opengl-host.c` (OpenCL/Video stub switches, policy hook calls in HELLO, teardown Begin fix),
`direct-vram-drawable-host.c` (Linux vram-memory shim), `passthrough-opengl-surfaces-host.c` (display-sender stub).

## Test inventory (tests/host-gl, run with `tests/host-gl/run.sh`)
basic (HELLO/create/clear/readback), render (101 checks: fixed function, 2D, rectangle BGRA 8888_REV, GLSL 1.20, ARB fp,
retained surfaces incl. RGBA16, APPLE_fence, RGBA16F/32F FBO + ARB fp, ROW_BYTES, shared contexts, ycbcr, storage hint,
DXT1, client-array DG_DRAW, core 3.2 context + GLSL 1.50, known-limitation interleave), strings (version/extension audit),
threads (8 streams x 12 open/abandon-in-Begin/shutdown cycles; 0 live streams and 0 live CGL contexts afterwards), bench
(~3 us round trip, 4-8 M async ops/s, 3 GB/s 256x256 readback in-process). NVIDIA 4090 and Mesa radeonsi pass;
`SANITIZE=asan` on Mesa clean (NVIDIA's driver cannot run under ASan).

## Renderer memory
`DG_RENDERER_MEMORY` (CGLDescribeRenderer VideoMemoryMegabytes/TextureMemoryMegabytes) comes from sysfs `mem_info_vram_total` (amdgpu)
or GL_NVX_gpu_memory_info (NVIDIA), and is **capped to 2047 MB** (10.6's GLCompositor turns MB into a 32-bit byte count;
`SNOWBRIDGE_GL_MAX_VRAM_MB` / VIM's `VIM_PASSTHROUGH_OPENGL_MAX_VRAM_MB` override). Unknown VRAM => the query fails, never a made-up size.
NVIDIA 4090 -> 2047, Mesa iGPU -> 512 (real carve-out).

## Inline vs worker-thread stream mode
`VIM_PASSTHROUGH_OPENGL_INLINE=1` executes each guest write on the *writer's* thread. Both modes pass all tests. Inline restores the
previously current context after every write batch; a primitive that spans batches therefore keeps its context current
(NVIDIA cannot unbind inside glBegin) - safe only while the same thread continues the stream. Moving a stream with an open Begin
between threads (vCPU migration) is not possible on NVIDIA EGL; the default worker-thread mode has no such restriction.

## Throughput (tests/host-gl/bench.c, RTX 4090 / radeonsi iGPU, single stream, in-process)
| | worker thread | inline |
|---|---|---|
| sync round trip (DG_ERROR) | 3.3 / 3.9 us | 7 us (make-current churn per write) |
| async state calls, 1 message/write | 8.3 M/s | 0.14 M/s |
| async state calls, 60 KB batches | 11-12 M/s | 21 M/s |
| immediate triangles (5 msgs) 1 msg/write / batched | 1.5 M/s / 2.1 M/s | 0.1 M/s / 5.8 M/s |
| client-array DG_DRAW (3 vertices) | 2.4 M/s (NVIDIA) 2.2 M/s (Mesa) | |
| readback 256x256 | 0.10 ms | 0.11 ms |
| readback 1024x768 | 0.82 ms (NV) 0.54 (Mesa) | 0.89 |
| readback 2560x1440 | 4.6 ms (NV) 3.2 (Mesa) | 5.0 |
Readback breakdown at 2560x1440 on NVIDIA: 3.3 ms glGetTexImage (GPU->host, ~4.4 GB/s), ~0.4 ms surface copy/compare, ~0.9 ms
stream copy (writev into the stream + client read). On Mesa 1.85 / 0.45 / 0.9. The GL transfer dominates; the wire copy is the second cost.

Phase 2 notes (measured availability): GL_ARB_buffer_storage, GL_ARB_pixel_buffer_object, GL_ARB_sync, GL_EXT_memory_object(+_fd),
EGL_EXT_image_dma_buf_import are present on both drivers; GL_AMD_pinned_memory (import an arbitrary host pointer) only on Mesa/radeonsi,
**not** on NVIDIA, and neither driver has an EXT_external_memory_host GL import. So on NVIDIA a guest-RAM readback needs
GPU -> persistent-mapped PBO (async, fence-polled) -> one memcpy into guest RAM; true zero copy would need a udmabuf-backed
EGLImage (untested; NVIDIA dma-buf import of system memory for *rendering* is doubtful).

## Presentation into QEMU's framebuffer (Lion)
Lion's WindowServer renders only through GL (CoreAnimation); nothing reaches the vmware-svga framebuffer unless the host *presents* the
sealed surface versions (on macOS: VIM's display agent window + a VRAM mirror). The Linux presenter is `snowbridge-display-sender.h`:
the QEMU device calls `SBDisplayRegister(vram_ptr, bytes, dirty_cb, opaque)` (exported by the .so, call with NULL to unregister).
Then a service connection (VIM_GL_SERVICE_HELLO) is told `VIM_GL_SERVICE_CAP_PRESENT`, and `DG_SURFACE_HOLD_PRESENT` with
`args = {hold, epoch, VIM_GL_SERVICE_PRESENT_MIRROR, vram_offset, pitch}` waits for the version's GPU completion, copies its BGRA rows into the
registered framebuffer (bounds-checked; refused otherwise), and calls `dirty(opaque, offset, pitch, w, h)`. Tested in render.c `t_present_mirror`.
`DG_CAP_SURFACE_PRESENT_VERSION` (guest-initiated window presentation) stays unavailable.

## Other guest-driven fixes
* `glHint(GL_TRANSFORM_HINT_APPLE)` (0x85B1; sent by Lion's WindowServer) raised GL_INVALID_ENUM on Linux, which made WindowServer log
  "Error 0x500 stringing program" and "CoreAnimation: rendering error 500". It is now a stored hint (GL_APPLE_transform_hint is advertised
  to Legacy contexts).
* `CGLQueryRendererInfo` from the guest failed (kCGLBadRendererInfo) while `DG_RENDERER_MEMORY` failed; fixed with the VRAM query above.
* `SNOWBRIDGE_GL_LOG=path` redirects the executor's stderr (QEMU stderr is easily lost in launchers).

## IOSurface coherence model (cgl_iosurface.c) - current rules
* A *binding* = (share group, texture name) <-> IOSurface. `s->base` (host memory) is the surface's CPU view; the texture is the GPU view.
* Writers: a texture becomes the surface's GPU writer (and `dirty`) when a draw/clear/copy/blit/TexSubImage renders into it
  (per-call hooks: glBegin, glClear, glDrawArrays/Elements/RangeElements, glCopyPixels, glRectf/i, glBlitFramebufferEXT, glTexSubImage*,
  glCopyTexSubImage*), and - safety net - after ANY dispatched opcode listed in the generated `sb-writeops.h` (display lists, instanced
  draws, clear-buffer, imaging, VIM-internal copies...) for the textures attached to the bound draw FBO. **Attach is not a write.**
* IOSurfaceLock pulls the writer (glGetTexImage) into memory, after waiting for other contexts' flushed work (fence handoff at every
  context switch of a share group). A writer that is older than a newer CPU write is refreshed from memory instead of pulled.
* A reader that re-binds a texture first pulls the dirty writer of its surface, then refreshes itself if memory is newer.
* Detaching a writer (delete / new storage) pulls it first; re-importing the identical surface into the same texture keeps the storage.
* All binding-list walks/unlinks are serialised by one recursive mutex (`g_bl`).
* Hook-bypass guard: `passthrough-opengl-mipmap-host.h` used to `#undef` the compat hook macros for the rest of the executor TU;
  fixed, and build-host.sh now generates `sb-hookcheck.h` (an `#error` if any hooked name is no longer macro-mapped at the end of the TU).
## Debug knobs added while hunting the Core Image bug
SNOWBRIDGE_GL_OPLOG (every op + reply), SNOWBRIDGE_GL_DUMP=<trigger file> (per-draw framebuffer/texture non-zero% dump while the file
exists), SNOWBRIDGE_GL_UPLOADLOG, SNOWBRIDGE_GL_KHR_DEBUG, SNOWBRIDGE_GL_REBIND, SNOWBRIDGE_ARB_PLAIN, SNOWBRIDGE_ATTACH_WRITER (old model),
SNOWBRIDGE_GL_CAPTURE=<prefix> (+ tests/host-gl/replay.c, partial), SNOWBRIDGE_PRESENT_TIMEOUT_MS.

## Software recovery virtual screen (compat alias)
Legacy-profile pixel formats without `kCGLPFANoRecovery` now report TWO virtual screens, like CGL: screen 0 = the host GPU (accelerated,
real renderer id), screen 1 = "generic software" (kCGLRendererGenericFloatID 0x00020400, `kCGLPFAAccelerated` = 0).  **Screen 1 executes
on the same host GPU context** (a compatibility alias, not a software rasterizer: a real llvmpipe context cannot share objects with the
NVIDIA/Mesa GPU context, and VIM needs one context whose virtual screens share all objects); every operation really works, only the
renderer identity and the accelerated flag differ.  `CGLSetVirtualScreen`, `CGLGetParameter(kCGLCPCurrentRendererID)`, `CGLDescribePixelFormat`
and `DG_NATIVE_RENDERERS` / `DG_SELECT_NATIVE_RENDERER` are consistent for both (tests/host-gl/render.c `t_native_renderers`).
GL_RENDERER/GL_VENDOR strings stay the honest host strings.  `SNOWBRIDGE_GL_SOFTWARE_SCREEN=0` removes the second screen; it is logged once.
Why it exists: without DG_NATIVE_SOFTWARE the guest's CGL fills the missing recovery screen with Apple's stock GLEngine, which answers
`kCGLBadState` to CGLTexImagePBuffer's per-screen gliSetInteger; Core Image then fell back to CPU bitmaps from a stale FBO texture
(root cause found by the opencl agent with DTrace).  With the alias screen cifilters.py matches the software renderer on 41/41 filters (mean 0.053).

## Zero-initialised storage (src/host/compat/zero_init.c)
Apple's GL hands out zeroed storage; desktop drivers hand out whatever the allocator held (measured: a new 64x64 texture read 0xA5 =
the contents of a texture deleted just before; across guest processes this is an information leak).  Hooks therefore clear, on the GPU:
glTexImage1D/2D/3D(NULL), glTexStorage1/2/3D (all levels), glCompressedTexImage*(NULL) (zero upload), glBufferData(NULL)
(glClearBufferData, else map+memset), glRenderbufferStorage[Multisample]EXT (temporary FBO + glClearBuffer*: colour, depth, stencil, multisample),
glCopyTexImage2D (zeroed level, then CopyTexSubImage of the in-bounds part).  A pending GL error of the application's own call is preserved.
`SNOWBRIDGE_GL_NO_ZERO_TEXTURES=1` disables all of it (debug).  Cost (bench.c): +0.7 us CPU per 1024x768 glTexImage2D(NULL) on NVIDIA, GPU clear
is queued asynchronously.  Not covered: multisample textures, glTexBuffer, immutable glBufferStorage, OpenCL buffers/images (opencl executor),
and VIM's retained-surface pool, whose contents are retained by design within a boot namespace.
Tests: render.c `t_texture_zero_init` (fails with the pattern 0xA5 when disabled), `t_renderbuffer_zero_init`.

### Zero-init method and cost (measured, NVIDIA RTX 4090)
2D/RECT colour levels are zeroed by uploading zeros from a persistent all-zero thread-local scratch buffer (`SNOWBRIDGE_GL_ZERO_MODE=clear`
forces glClearTexImage).  Reason: after a GPU-side clear (or a PBO copy) NVIDIA ran later glTexSubImage2D uploads into the texture 25-40% slower
(bench.c "tex_sub_image2D 32x32": 1.2 M/s without, 0.87 M/s with glClearTexImage, 0.72 M/s with a zero PBO, 1.2 M/s with the CPU zero upload).
Define cost with the CPU upload: 4.3 us (256x256), 116 us (1024x768).  glBufferData(NULL) orphaning adds 0.7 us (4 KB), 1.5 us (64 KB), 11.7 us (1 MB) CPU
(tests/host-gl/bufbench.c); the clear itself is queued on the GPU.
### Cross-process stale frames
Host side is clean (render.c `t_no_stale_frames`: new connection's drawables of 4 kinds and a same-key retained surface read zero after another
stream painted and closed).  Frames seen by a fresh guest window that only calls flushBuffer come from guest-side window backing memory recycled by the
kext/IOSurface allocator without zeroing (the device has no GMR/surface-define command to hook).

## Client-wait bounds (vCPU wedge protection)
The in-process client of a stream is a QEMU vCPU thread.  `passthrough-opengl-memory-stream.c`: a client wait is cancelled **only** when it is a
provable deadlock - the client waits for reply bytes while the executor is idle waiting for request bytes and nothing is in flight, or both
sides are blocked writing - and the deadlock persisted for `SNOWBRIDGE_GL_IO_TIMEOUT_MS` (default 2000; 0 = never cancel).  While the executor is
*executing* a complete command (glFinish, shader compile, clFinish ...) the client waits as long as it takes (logged once after 1 s).  On cancel the
stream is cancelled (worker exits) and the call fails with ETIMEDOUT; the device then closes the stream.  Tests: tests/host-gl/timeout.c (a 3.5 s executing
command with a 0.7 s timeout completes; a half request + read is cancelled after ~1.4 s; the dead stream fails fast; a new stream works;
`SNOWBRIDGE_TEST_SLOW_FINISH_MS` is a test-only delay for DG_OP_finish).
Inline mode (`VIM_PASSTHROUGH_OPENGL_INLINE=1`) is **ignored** on Linux unless `SNOWBRIDGE_ALLOW_INLINE=1` (it runs the executor on the vCPU thread, has unbounded
waits, and cannot move an open glBegin between vCPUs).

## SBStreamWait (optional helper for the embedding device)
`int SBStreamWait(void *stream, int for_write, size_t bytes, uint64_t timeout_ns)` (exported, dlsym it like SBDisplayRegister): 1 when the next
read()/write() would not block - read: a reply byte, EOF or error is available; write: `bytes` fit the request ring, or (larger) the executor is idle
and can consume it, i.e. no long-running command is in the way - else 0 after timeout_ns (0 = poll).  A concurrent shutdown() wakes waiters (returns 1).
Inline streams: always 1.  Test: timeout.c (poll, timeout, executing command, large write, shutdown wake).

## GPU reset handling and context priority
Contexts are created with `EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY = EGL_LOSE_CONTEXT_ON_RESET` and `EGL_IMG_context_priority = LOW`
(both available on NVIDIA 620.x and Mesa; fallbacks without either; `SNOWBRIDGE_GL_ROBUST=0`, `SNOWBRIDGE_GL_PRIORITY=medium` disable).  All helper
contexts of a share group (completion queues, IOSurface service context) use the same attributes (a robust and a non-robust context cannot
share objects).  `glGetError`-style cost is avoided: `SBCGLResetStatus` polls `glGetGraphicsResetStatus` at most every 10 ms per context, after commands that wait for
the GPU (replies, finish/flush) and every 256th command.  On GUILTY/INNOCENT/UNKNOWN the executor logs "GPU RESET detected ..." and closes that guest's stream
(the guest process loses its GL connection; the device closes the exchange).  What is possible: the guilty context's GL objects are gone with the
context, so a transparent recovery of that process is impossible; processes whose contexts the driver did not reset (NVIDIA Xid 109 kills the offending
channel only) keep running, WindowServer included; if the driver reports INNOCENT resets for other contexts those streams are closed too.
Not possible: splitting a single long draw (the TDR-style watchdog is per submission).  Priority LOW is requested and reads back as LOW
(eglQueryContext) on both drivers; whether the scheduler honours it was not measured (no long draws on the display GPU).
Test: tests/host-gl/reset.c with `SNOWBRIDGE_TEST_FAKE_RESET=n` (the n-th poll reports GUILTY): stream A is closed with the log line, stream B keeps working.

## Lion Xonotic timedemo bisect (tests/guest-gl/fpsab.py, Lion, 1 boot per arm, frozen QEMU; fps)
| arm | fps |
|---|---|
| 7675d01 (= 311d0e8 executor) | 181 / 177 (179) |
| fc8da70 | 140 |
| cf07bcd | 132 |
| 1829443 | 145 |
| HEAD 0238540 (before this round) | 129 / 129 |
| HEAD + SNOWBRIDGE_GL_PRIORITY=medium | 128 / 128 (LOW priority costs nothing) |
| HEAD + NO_HANDOFF / NO_ZERO_TEXTURES / SOFTWARE_SCREEN=0 | 132 / 127 / 127 (no effect) |
| HEAD + SNOWBRIDGE_GL_ROBUST=0 | 140 (robust contexts cost ~5-7%) |
| HEAD + NO_NOTE (no writers => no pulls: invalid as a correctness arm) | 216 |
| **new: pull only when the writer is dirty (SNOWBRIDGE_PULL_ALWAYS=1 = old)** | **147** (129 with PULL_ALWAYS) |
| new + ROBUST=0 | 155 |
Cause: the window drawable is pulled GPU->CPU (3 MB glGetTexImage, ~1.2 ms) on EVERY guest IOSurfaceLock even when nothing was rendered since the last pull;
`dirty` tracking now skips those.  The write-marking machinery itself is not the cost (NO_NOTE=aw: attach-time writer + always-pull = 129 = same as HEAD).
Remaining gap to 7675d01 (~14% with robust off): not isolated - candidates are the hooks that became active after the mipmap #undef fix (bind/param/sub-image),
the dispatcher wrapper and the reset polls.

## Cross-share-group storage probe (tests/host-gl/share-probe.c, run-share-probe.sh) - measured 2026-12-26, NVIDIA 620.85 (RTX 4090) and Mesa 26.3.2 (radeonsi)
Cases: texture target {2D, RECTANGLE} x {RGBA8, RGBA16F}; A and B are contexts of the SAME EGL display that are NOT in a share group. Per case: B samples what A
painted; B renders into the shared storage as FBO colour target and A reads it; A repaints after B bound (liveness: alias, not snapshot); 300 hand-offs with
only glFlush on the producer (stale reads counted).
| mechanism | 2D | RECTANGLE | notes |
|---|---|---|---|
| (a) EGL_KHR_gl_texture_2D_image + glEGLImageTargetTexStorageEXT/Texture2DOES | PASS both GPUs, both formats; live; 0/300 stale; bind 6-12 us | **UNSUPPORTED**: eglCreateImage(EGL_GL_TEXTURE_2D) refuses a RECTANGLE texture (0x300c); importing a 2D image as RECTANGLE fails (GL_INVALID_ENUM/OPERATION) | cheapest, no Vulkan |
| (b) Vulkan memory (opaque fd) + GL_EXT_memory_object_fd, glTexStorageMem2DEXT | PASS both GPUs, both formats; live; 0/300 stale; bind 4-136 us (import per context) | **PASS** (RECTANGLE accepted by glTexStorageMem2DEXT on both) | needs a Vulkan device matched by GL_DEVICE_UUID_EXT; dedicated allocation; GL_TILING_TYPE optimal |
| (c) one EGL share group for everything (caller translates names) | PASS | PASS | no aliasing work at all; per-guest name translation + isolation by convention only |
Hand-off cost (A paints 256x128, flush; B samples; per iteration): 25-45 us for all mechanisms (same as one share group).
Ordering: with only glFlush on the producer there were 0/300 stale reads on both drivers (implicit same-GPU sync); this is empirical, not guaranteed - use
GL_EXT_semaphore_fd or a fence+client-wait hand-off (the existing fence handoff) for correctness.
dma-buf export of an EGLImage (EGL_MESA_image_dma_buf_export, for the presentation consumer): works on both; NVIDIA gives fourcc AB24 with modifier
0x300000000e08014 (NVIDIA block-linear), Mesa gives fourcc AB24 modifier DRM_FORMAT_MOD_INVALID (implicit) - a consumer EGLDisplay on another GPU/driver can only import NVIDIA
modifiers through NVIDIA's own EGL.
Conclusion: IOSurface RECTANGLE textures (what Apple clients bind) can only alias via (b) or (c); (a) works for 2D textures and for the presenter's dma-buf export.

## Aliased IOSurface storage (SNOWBRIDGE_GL_ALIAS=1 enables; default OFF until guest acceptance; tests/host-gl/run.sh sets it to 1) - src/host/compat/sb_alias.c, cgl_iosurface.c
One GPU allocation per IOSurface: Vulkan allocates an exportable image (opaque fd; the VkDevice is chosen by GL_DEVICE_UUID + GL_DRIVER_UUID; no queue work is
ever submitted - Vulkan is only the allocator), every binding (CGLTexImageIOSurface2D) imports it as a GL_TEXTURE_RECTANGLE via GL_EXT_memory_object_fd +
glTexStorageMem2DEXT.  Supported: RGBA8, RGBA16F, RGBA32F in COMPAT-profile contexts; everything else (other formats, YCbCr, core contexts, a binding whose size/format
differs from the surface's first aliased binding, driver without the extensions/UUID match) keeps the CPU-copy path (counted in `alias: ... fallbacks`, one log line).
- Cross-group visibility needs no copy: refresh/pull between two aliased bindings of one surface is skipped (`same_storage`); writer dirtiness moves between bindings.
  CPU copies remain only at IOSurfaceLock (pull when the GPU wrote since the last pull) and at an unlocked CPU write (one upload into the shared storage, published by fence).
- Ordering: EGL fence sync objects (display-wide): the producing context publishes at flush/finish/reply ops (`sb_iosurface_publish_current`), a consuming context waits
  server-side (eglWaitSyncKHR) at glBindTexture / before a draw that samples the texture (`SNOWBRIDGE_ALIAS_NOSYNC=1` disables, debug).  No glFinish.
- New storage is zero (glClearTexImage on the first import; memory contents are then uploaded once if the surface already had CPU data).
- Immutable storage: glTexImage2D/CopyTexImage2D on an aliased name drops the binding (pull first) and re-creates the name as an ordinary mutable texture (params restored,
  attachments to the currently bound framebuffers and to this context's tracked framebuffers restored).  Framebuffers of OTHER contexts that had the old name attached keep the old object.
- Process exit: the Vulkan device is destroyed from an atexit handler registered after EGL's (NVIDIA's EGL teardown crashed with a live Vulkan device); streams must be closed before exit.
- Tests: render.c t_alias_cross_group (two share groups, FBO render in A sampled by B and vice versa, redefinition of A's name, refresh counter unchanged); all earlier tests pass with aliasing on.
- Not done yet: guest validation (SL/Lion), VRAM budget/trim measurement with 200 windows, semaphore_fd (fences are EGL sync objects), presenter (B).

## GPU presentation hand-off (B) - src/host/compat/sb_present.c, snowbridge-display-sender.h, ABI in src/device/sb-present.h
Exports `SBPresentRegister / SBPresentRelease / SBPresentRead / SBPresentSetMirror`.  Register creates the presenter's EGL context and probes dma-buf export BEFORE it
returns (device atexit-order requirement), then starts the `sb-present` worker.  A guest HOLD_PRESENT on a service connection (DGDisplaySubmitSealedMirror) retains the sealed
version and queues a job (never blocks the interpreter thread; at most 2 queued, newest replaces the oldest = coalescing); the worker waits for the producer's completion sync, imports the
version's aliased IOSurface allocation (cached per surface, <=16) and does ONE glBlitFramebuffer into one of three exportable 2D RGBA8 slots (dma-bufs exported once per slot with
EGL_MESA_image_dma_buf_export; buffer_id per slot, fourcc/modifier as the driver reports: NVIDIA block-linear, Mesa implicit), glFinish, then `consumer->present()`.
y0_top=1 (the guest publishes flipped: first row = top of the screen).  The consumer holds at most two slots; all busy => the frame is dropped; READY (PRESENT_READY) reports 0 while no slot is free or 2 jobs
are queued.  Not aliased (ALIAS off, other formats): one CPU upload into the slot (counted `cpu_fallbacks`).  `stopped()` fires when the owning service connection closes.  SBPresentRead reads
a held serial back (BGRA, top row first) on the worker.  The guest-VRAM mirror copy is skipped unless SBPresentSetMirror(1) (then the old IOSurface-lock copy runs as before).
Resolution change: new slot set once the consumer released the old ones (frames meanwhile coalesce).
Test: tests/host-gl/present.c (12 frames, orientation marker, pixels via SBPresentRead, 0 pulls/refreshes with alias on, 12 pulls with alias off, stopped(), unregister).

### Fixed: screen stopped advancing with Chess open (ALIAS=1) - an unsubmitted TestObject fence
WindowServer polls glTestObjectAPPLE(texture) (host: one glFenceSync per group/object/name, apple_emul.c).  The fence was created and then only polled with
zero timeout; a polling context issues nothing else, and on NVIDIA the zero-timeout wait with GL_SYNC_FLUSH_COMMANDS_BIT did not get it submitted: it stayed
GL_UNSIGNALED for up to 45 s while a blocking wait from the same context returned at once, a second context saw it signaled and there was no reset or GL error.
The copy path's CPU pulls had been flushing it by accident.  Fix: glFlush after creating the fence, flush bit on later polls.  With ALIAS=1: SL 10/10
(before: 1/4 and 0/4).  Lesson for any emulated non-blocking fence test: submit the fence when it is created.
The pending-fence table (apple_emul.c) is per (group, object, name) and growable; entries are dropped on glDeleteTextures / group release, signaled ones nobody
polled for 2 s are reaped, a stale entry is re-armed once after new work, and FALSE cannot repeat for ever (after 5 s: the entry is detached and glFinish runs
WITHOUT the table lock, so other processes' polls are not held up).  Test: tests/host-gl/objects.c.  The guest 2x10 trials ran the build before the
unlocked-glFinish edit (final2.so, sha256 eb9f382d2cedfb3a); that edit only changes the two fallback paths, not the common poll.
### Screen-advance acceptance (tests/guest-gl/advance.py OS LIB TRIALS TAG)
Chess open; menu-bar clock region must change over 64 s, menu bar present.  2026-12-26: 427864f 10/10 SL + 10/10 Lion; 7b7798a 10/10 + 10/10; this tree with alias off
10/10 + 10/10.  On Lion the menu bar is absent ~50 s after boot in all three builds and appears once Chess is up.
