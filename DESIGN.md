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
