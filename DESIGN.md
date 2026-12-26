# SnowBridge

Paravirtual OpenGL + OpenCL for Mac OS X 10.6 / 10.7 guests in stock-ish QEMU/KVM on Linux.
Ported from Virtual Intel Mac (VIM, MIT, `third_party/vim`), whose host side only runs on macOS.

    guest app / WindowServer / Core Image
      -> replacement GLEngine (gli* ABI)  +  libVIMPassthroughOpenGL.dylib      [VIM prebuilt, unmodified]
      -> replacement OpenCL.framework (client)                                  [built by us, guest toolchain]
      -> VMsvga2.kext + VMsvga2Accel.kext (PCI 15ad:0405), requests in VRAM     [VIM prebuilt, unmodified]
      -> QEMU device `vmware-svga` + passthrough bridge                         [src/device, port of VIM's device]
      -> dlopen(libsnowbridge-host.so), VIMPassthroughOpenGLInprocessGetAPI     [ABI 2, byte stream]
      -> VIM executor compiled for Linux on a compat layer (CGL/IOSurface/CF/mach -> EGL/GL/POSIX)  [src/host]
           first message VIM_CL_HELLO => OpenCL executor over the host ICD      [src/host/cl + third_party/.../PassthroughOpenCL]

## Contracts
- The guest wire format is FIXED: guest binaries are prebuilt. Never change wire structs/opcodes on the host only.
- Device <-> executor: `third_party/vim/vendor/qemu/include/hw/display/vim-passthrough-opengl-inprocess.h`, unchanged.
  Library path comes from the device/env `VIM_PASSTHROUGH_OPENGL_INPROCESS_LIBRARY`; build output `.build/host/libsnowbridge-host.so`.
- Generated wire headers come from `third_party/vim/prebuilt/PassthroughOpenGL/common/host-wire.tar.xz`.
- Prefer a compat layer over editing third_party. Unavoidable edits there: minimal, `#ifdef __linux__` / `SNOWBRIDGE`.
- Host GL is vendor neutral: NVIDIA 4.6 compat via EGL surfaceless/device is primary, Mesa radeonsi must also work.
- GL errors must be reported, not hidden; do not fake capabilities the host lacks.
- Zero-copy (guest RAM/VRAM import by the executor) is phase 2. Phase 1 uses the bounded stream/scatter path.

## Images
`guest/images/base/*.qcow2` are READ-ONLY base images. Always work on a qcow2 overlay
(`qemu-img create -f qcow2 -b base/sl.qcow2 -F qcow2 X.qcow2`). ~/Projects/KiloScale is read-only reference: never write there.

## Display presentation hook (device <-> executor, optional)
After realize the device dlsym()s `SBDisplayRegister(void *vram, size_t bytes, void (*dirty)(void *opaque, uint64_t offset, uint32_t pitch, uint32_t w, uint32_t h), void *opaque)`
from the executor `.so` (absent => no hook). The library may write BGRA rows into guest VRAM itself and call `dirty()` from any
thread; `dirty()` only coalesces the rectangle and schedules a BH, which calls `vmsvga_update_rect` under the BQL (a pitch that
differs from the mode's pitch forces a full refresh). On unrealize the device calls `SBDisplayRegister(NULL,0,NULL,NULL)`; after
it returns the library must not call `dirty()` again or touch `vram`. Used for the VIM "GPU presentation" path (`GPU_PRESENT=1`).

## Asynchronous stream waits (device <-> our VMsvga2Accel, optional capability)
A stream op must not hold a vCPU while the host GPU works: a vCPU inside a PIO exit answers no IPIs, other CPUs stall, and XNU
panics (pmap_flush_tlbs / spinlock timeout, 750 ms on SL). Measured: one 1.0 s clFinish panics an SMP=2 SL guest.
- New read-only capability register (unused index) with its own magic. Absent or old kext => today's synchronous behaviour, so
  VIM's prebuilt kexts keep working and our kext keeps working on a device without it.
- Hybrid: the device waits for the reply synchronously for a short budget (default ~200 us, tunable property). Most round trips
  take 3-10 us, so the fast path is unchanged. When the budget expires the op returns PENDING (distinct result code, never a valid
  length) and the wait continues on a host thread that owns a reference to the stream, never on the vCPU.
- Completion: data is held in host memory, a completion record is queued and the device raises its (level) interrupt. The kext
  sleeps the calling thread (interruptible=false for in-flight data ownership, bounded re-check) and fetches the result with a
  second op. Results are only written to guest memory by that fetch, under the BQL, after re-validating ranges and epoch/token.
- One pending op per stream. Close, reset, process death and guest reboot cancel the host wait and must wake the sleeper.
- The kext must hold no lock that other clients or WindowServer need while it sleeps.

## Presentation redesign (2026-12-26): pixels stay on the GPU
### What VIM does (read from its source)
- Swap (cgs-drawable.c VIMTryDeferredPresent): publish + seal an immutable GPU version, tell the kext "GPU newer" (kIOVM2DDeferSurface).
  No pixels move. WindowServer binds that version as a texture (VIMImportCGSTexture / version textures).
- Pixels reach guest memory only for a real CPU read (kext ContentRead -> materializeGPU -> readGPUSurface = VIM_GL_SERVICE_READ).
- The composited primary is presented from the GPU: AccelCaps bit 4 + VIMDirectGLGPUPresentation -> kext gpuPresentationFlush ->
  VIM_GL_SERVICE_PRESENT(hold, epoch) -> direct-display-sender-host.c: worker thread, 3 in-flight versions, completion queue, back-pressure via
  VIM_GL_SERVICE_READY; an optional coalescing low-priority thread mirrors into guest VRAM for CPU readers.
- Guest-RAM/VRAM texture aliasing (direct-vram-*.c) is gated to Intel host GPUs: it is NOT what makes VIM fast on Apple Silicon.
### What we did wrong
1. AccelCaps 11 / no GPU presentation (there was no Linux display consumer). With that, every window flush goes through the kext's surface_flush ->
   ContentRead -> a full synchronous GPU->CPU->guest copy, every frame, by construction.
2. IOSurface is a malloc'ed block: textures of the same surface in different share groups (= processes) are synchronised by CPU copies.
   On macOS they alias one GPU allocation; all of VIM's host code relies on that.
3. Our presenter (GPU_PRESENT=1) still does glGetTexImage + memcpy on the presenting thread.
### Target
A. Storage: IOSurface = one GPU allocation, imported in every share group that uses it (mechanism decided by tests/host-gl/share-probe.c).
   CPU pages exist only while locked/mapped; IOSurfaceLock is the only place that copies. Cross-context order: fences/semaphores, not glFinish.
B. Presenter: port the structure of direct-display-sender-host.c (3 slots, worker, completion, READY back-pressure). Consumer = QEMU console:
   dma-buf or shared texture scanout (dpy_gl_scanout_*) for GL displays; asynchronous PBO readback into the console surface for VNC/none.
   Mirror into guest VRAM coalesced and off the presentation path.
C. Guest: AccelCaps 15 + VIMDirectGLGPUPresentation on 10.4-10.8, 5 on 10.9+ (VIM's values), once B works. CPU-primary stays as a fallback knob.
D. Metric: frames that reach the scanout, and swap-to-scanout latency (tests/guest-gl presentation meter). Rendered fps alone is not a result.

### Frame hand-off ABI (agreed device <-> executor; source of truth: src/device/sb-present.h)
Optional symbols of libsnowbridge-host.so, used with `-device vmware-svga,gl-present=on`.
```c
#define SB_PRESENT_MAX_PLANES 4
struct SBFrame {                 /* valid only during present(); the consumer dups the fds it keeps */
    uint32_t struct_size;
    uint32_t y0_top;             /* 1: the first row of the buffer is the top of the screen */
    uint64_t buffer_id;          /* same id => same storage and layout (import once); never reused */
    uint64_t serial;             /* this publication, for SBPresentRelease / SBPresentRead */
    uint32_t width, height;
    uint32_t fourcc;             /* DRM_FORMAT_* */
    uint32_t num_planes;
    uint64_t modifier;
    int fd[SB_PRESENT_MAX_PLANES];
    uint32_t offset[SB_PRESENT_MAX_PLANES], stride[SB_PRESENT_MAX_PLANES];
    uint64_t guest_offset;       /* where this image lives in the guest framebuffer */
    uint32_t guest_pitch;
};
struct SBPresentConsumer {
    uint32_t struct_size;
    void *opaque;
    /* executor thread, only after the GPU finished the frame.  Must not block. */
    void (*present)(void *opaque, const struct SBFrame *frame);
    /* guest presentation is gone (service closed, context lost): back to the 2D console */
    void (*stopped)(void *opaque);
};
/* 0, or an errno value if this GPU/driver cannot export.  NULL unregisters; no callback runs after it returns. */
typedef int (*SBPresentRegisterFn)(const struct SBPresentConsumer *consumer);
/* The consumer no longer reads that publication's storage.  It holds at most two (shown and newest). */
typedef void (*SBPresentReleaseFn)(uint64_t serial);
/* BGRA, top row first, into dst; done() runs on the executor thread.  For displays without GL. */
typedef int (*SBPresentReadFn)(uint64_t serial, void *dst, uint32_t dst_pitch,
                               void (*done)(void *opaque, int ok), void *opaque);
/* Keep copying presented frames into the guest framebuffer (coalesced, off the presentation path).  Default: off while
 * a consumer is registered. */
typedef void (*SBPresentSetMirrorFn)(int on);
```
Rules: callbacks never block and call back only Release. 3 slots; the consumer holds at most 2 (shown + newest) and
releases the previous one after switching. Executor: slot textures are 2D EGLImages exported once per buffer_id (cached
fds), present() only after its own fence wait, blit-flipped so y0_top=1, BGRA8; it coalesces when both held. If the
display's EGL cannot import the modifier (NVIDIA block-linear outside NVIDIA EGL) the device uses SBPresentRead.
The guest VRAM mirror is off while a consumer is registered (SBPresentSetMirror).

### Acceptance targets for the presentation redesign (tests/guest-gl/present.py; baseline in docs/apps.md)
| case | baseline | target |
|---|---|---|
| framemark full screen 2560x1440, displayed fps | ~30 | 60 |
| Finder window drag 1280x800 / 2560x1440 | SL 38-45 / 37-51, Lion 50-59 / 46-50 (3x15 s, one boot, window movement asserted; earlier '4 at 1440p' was a mis-aimed test pointer) | 60 / 60 (>= 45 acceptable) |
| swap-to-scanout p50 at 1440p | 26-28 ms | <= 17 ms |
| CPU copies per presented frame (iosurface/alias counters) | >= 1 full window | 0 |
| vsync=1 | does not throttle | guest swaps paced to VBL |
