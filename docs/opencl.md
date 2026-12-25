# OpenCL (agent "opencl")

Status: host executor, guest framework and GPU end-to-end done on SL 10.6.3 and Lion 10.7.5.

## Part A: host executor (`third_party/vim/PassthroughOpenCL/passthrough-opencl-host.c`)

Ported from macOS (Apple OpenCL.framework) to the Linux ICD loader. Compat headers: `src/host/compat/OpenCL/`.
Integration contract for the GL executor: `src/host/cl/snowbridge-cl.h`.

Run the standalone test (real guest wire over a socketpair, real host OpenCL driver):

    nix develop -c tests/host-cl/run.sh                                   # UBSan, 301 checks + fuzz
    FUZZ_SEED=7 FUZZ_ITERS=40000 .build/host-cl/host_cl_test             # longer fuzz
    LDLIBS=-lEGL nix develop -c tests/host-cl/run.sh -DSNOWBRIDGE_TEST_GL # exercises the GL-sharing probe

### Device/platform selection
One Apple-style platform is shown to the guest, backed by the GPU devices (max 8) of ONE host platform:
the first platform with a discrete GPU (else any GPU), only devices that are available, have a compiler
and report OpenCL >= 1.2. Overrides: `SNOWBRIDGE_CL_PLATFORM=<index|name substring>`,
`SNOWBRIDGE_CL_DEVICE=<index within the platform|name substring>`, `SNOWBRIDGE_CL_DISABLE=1` (0 devices:
the guest client falls back to its stock CPU OpenCL). The selection is logged once on stderr.

### What the guest sees
* `CL_DEVICE_VERSION` "OpenCL 1.2 <host suffix>", `CL_DEVICE_OPENCL_C_VERSION` "OpenCL C 1.2 ...": the wire is
  OpenCL 1.2 and an NVIDIA 3.0 device is a superset. (The guest client answers platform queries itself;
  with Apple's OpenCS present it reports Apple's 1.0/1.1 platform strings, apps use the device version.)
* Device extensions: allow-list of kernel-language `cl_khr_*` extensions that the host lists. Everything
  that needs API entry points the wire lacks (cl_khr_icd, cl_nv_*, cl_khr_gl_event, depth/msaa gl, ...) is dropped.
* 32-bit guests: `CL_DEVICE_ADDRESS_BITS` = 32, `MAX_MEM_ALLOC_SIZE` <= 512 MiB, `GLOBAL_MEM_SIZE` <= 1 GiB.
* **cl_APPLE_gl_sharing**: advertised only if the host driver really builds a `cl_khr_gl_sharing` context from
  the EGL display/context of the GL executor (probe via `SnowBridgeCLResolveGLShareGroup(NULL,..)`).
  Measured here: **NVIDIA 620.85 lists cl_khr_gl_sharing but rejects EGL** (`clGetGLContextInfoKHR` -> -59,
  `clCreateContext` -> -30; only GLX works), so on the RTX 4090 it is NOT advertised. A guest asking for a
  share-group context gets an ordinary context (no sharing; `clCreateFromGL*` on it returns CL_INVALID_CONTEXT). The probe passes untested on a Mesa
  OpenCL (rusticl/clover) device: none is installed here. GL objects of a non-shared context are never forwarded
  to the driver (NVIDIA segfaults in clCreateFromGLBuffer on an ordinary context; found by the test).

### Guest-controlled input: what is validated (all covered by tests/host-cl)
* Object ids are opaque per-stream hash-table keys (kind checked, 1M object cap); no host pointer is ever
  returned (CL_*_CONTEXT/DEVICE/PROGRAM/QUEUE/HOST_PTR/... info queries are refused; the guest client answers them).
* Payload sizes are proven before the driver reads them: image create/write data vs. region/pitches/element size
  (overflow-checked), buffer rect region products, empty program source, wait list counts, sub-device props.
* `clSetKernelArg`: argument class is looked up (`-cl-kernel-arg-info` is always added to builds); raw guest bytes
  are accepted only for private-value args (a pointer-sized value could otherwise be dereferenced by the driver
  as a cl_mem/cl_sampler); mem/sampler/local kinds must match the declared arg. Without arg info (never seen on
  NVIDIA, even for binary programs) 8-byte values are refused unless `SNOWBRIDGE_CL_UNSAFE_BINARY_ARGS=1`.
* Build options: allow list (`-D`, `-cl-*` math flags, `-w`, `-Werror`, `-cl-std=CL1.0..1.2`); Apple-only
  `-g`, `-cl-auto-vectorize-*` dropped; `-I` and everything else -> CL_INVALID_BUILD_OPTIONS.
  `#include`/`#import` in program source is refused (host file disclosure through build logs) except
  `#include "name"` of an embedded header passed to clCompileProgram.
* Program binaries carry an 8-byte SipHash-2-4 tag with a per-process random key: the driver's binary loader
  only sees binaries this host process produced. `CL_PROGRAM_BINARY_SIZES` includes the tag.
  Consequence: binaries cached by a guest app across a host restart are rejected (CL_INVALID_BINARY) and the
  app must rebuild from source, like any driver-version change.
* `clEnqueueFillBuffer` is native (the Apple-Silicon workaround in the original is dropped).

### Known limits
* Blocking calls run on the connection thread: waiting on a user event that the same guest process would set
  later over the same stream deadlocks that stream (original design, same on macOS).
* `clCreateFromGL*` take GL object names as the guest sent them; correct only if the GL executor keeps guest
  names as host names (or the executor translates before calling). Moot until GL sharing is available.
* ASAN cannot be used with the NVIDIA driver (use `SAN=-fsanitize=address` with Mesa/pocl only).

## Part B: guest framework

### Toolchain (`guest/toolchain/build.sh`, also usable for rebuilding GL guest pieces)
`nix develop -c guest/toolchain/build.sh` (about 30 s, reproducible from scratch, tested into a fresh dir):
1. extracts `MacOSX10.6.sdk` from the user's 10.6.3 DVD image (`SB_SL_DVD`, default KiloScale `sl-install.img`) with 7zz + xar + cpio (MacOSX10.6.pkg is enough; DevSDK/OpenGLSDK are not needed);
2. builds Apple ld64-253.9 + lipo/nm/strip/install_name_tool/ar from tpoechtrager/cctools-port (pinned commit; git clone needs network once). i386 and x86_64, emits LC_SEGMENT_SPLIT_INFO. otool is not built (needs libobjc2); use `llvm-objdump --macho --private-headers`, `llvm-nm`;
3. wrappers `.build/toolchain/bin/sb-cc` (x86_64) / `sb-cc32` (i386): dev-shell clang `-target <arch>-apple-macosx${SB_MIN:-10.6} -isysroot SDK --ld-path=ld64`. `. .build/toolchain/env.sh` puts them in PATH. Plain clang driver link works (`-framework`, `-dynamiclib`, `-Wl,-reexported_symbols_list`).
Apple's own gcc-4.2/ld cannot run on Linux; the Linux clang + ld64 route needs no VM.
OpenCL headers: the 10.6 SDK only has OpenCL 1.0, the client needs 1.2 + Apple extensions, so `guest/opencl/include/OpenCL/` shims Khronos headers (from the dev shell's opencl-headers) plus the Apple names. `CL_IOSURFACE_REF_APPLE`'s value is a guess (only used by an export that Apple's 10.6/10.7 do not have).

### Framework (`guest/opencl/build.sh [check]`) -> `guest/work/opencl/`
`OpenCL-10.6`, `OpenCL-10.7` (fat x86_64+i386, install name .../OpenCL.framework/Versions/A/OpenCL, split-seg), `cltest` (+`-i386`,`-x86_64`). 10.7 variant re-exports the 41 `_gcl*` symbols from OpenCS.
`check-exports.sh`: exports vs Apple's own binaries extracted from KiloScale `sl-hfs.img`/`lion-hfs.img`: SL 79/79 and Lion 131/131 present for both archs (ours: 116 / 157 exports; extras are the OpenCL 1.1/1.2 API and Apple's later extensions). Note Apple 10.6/10.7 have no separate OpenCS file: our install creates it (below).

### Install (`guest/opencl/install.sh install|uninstall|status`, over ssh)
Keeps `OpenCL.apple` (pristine), creates `OpenCS` = Apple's binary with LC_ID_DYLIB patched to .../OpenCS (same length, avoids two images with one install name), puts ours at `OpenCL`, then `update_dyld_shared_cache -force` (OpenCL stays in the cache: it is listed in the new .map for both archs; no eject of AppKit/QuartzCore). Takes ~10 s for SL, ~10 s Lion here.

### Test VM / program
`guest/opencl/run-vm.sh` (own overlay `guest/work/cl/<os>.qcow2`, own OVMF vars/ESP/QMP, ssh 2290 sl / 2291 lion, 8G scope), `guest/opencl/ssh.sh`. `tests/guest-cl/cltest.c` is a plain OpenCL 1.0 app built with the 10.6 SDK headers: device listing, 4 MiB vector add, in-place kernel, sub-range read, __local reduction, 2D image kernels + readback, error codes, build log.

### Results (end-to-end on the RTX 4090, `VIM=1` VM with device's QEMU, `libsnowbridge-host.so`, `install-payload.py`)
| guest | process | `cltest -g -b` |
|---|---|---|
| SL 10.6.3 | x86_64, i386 | all pass (33 base; 42 with `-b`; 35 with `-g`) |
| Lion 10.7.5 | x86_64, i386 | 44/44 |
* 4 MiB vector add round trip 7.5 ms (SL x86_64); 300 MiB COPY_HOST_PTR/write ~2.6-2.9 GiB/s, read ~0.85 GiB/s.
* 7 concurrent processes (6x64-bit + 1x32-bit) and 40 sequential runs all pass (SL).
* Stock VGA VM (no passthrough): only Apple's CPU device, every check passes; `uninstall` restores a byte-identical Apple binary (checked on Lion).
* Open (not OpenCL, reported to device/executor): on Lion with VIM=1 the screen stays on the verbose boot console although WindowServer/Finder run (`CoreAnimation: rendering error 500`); same with Apple's OpenCL. SL desktop is fine.

### Run it
    nix develop -c guest/opencl/build.sh check                  # build framework + cltest, check exports
    nix develop -c bash scripts/qemu-dev.sh                     # device's QEMU
    nix develop -c env OS=sl VIM=1 guest/opencl/run-vm.sh       # needs guest/images/opencore-sl-vim.img (guest/mac/run.sh builds it)
    nix develop -c env OS=sl guest/opencl/install.sh install    # in another shell
    nix develop -c python3 guest/mac/install-payload.py --os sl --port 2290   # device's GL payload, then reboot
    nix develop -c guest/opencl/ssh.sh scp guest/work/opencl/cltest kiloscale@127.0.0.1:/tmp/
    nix develop -c guest/opencl/ssh.sh /tmp/cltest -g -b

### Behaviour notes / limits
* Buffer create/read/write/map larger than 64 MiB are split into several requests by the guest framework (a request
  carries at most 256 MiB). Event profiling of such a transfer covers only its last chunk. Image and rect transfers
  are NOT split: over 256 MiB they return CL_OUT_OF_HOST_MEMORY.
* A share-group context request whose share group the GL library registered succeeds even when sharing is
  unavailable (NVIDIA), without sharing: Snow Leopard's Quartz Composer creates such a context for every renderer and
  draws nothing if that fails (black Arabesque/Shell/Spectrum savers), but only queries it. An app that really does
  interop gets the error at `clCreateFromGL*` instead. An unregistered share group still fails with -1000.
* Platform name/version strings come from Apple's library (1.0 on SL, 1.1 on Lion) while the GPU device reports 1.2.
  Device 0 is the host GPU, device 1 Apple's CPU device.
* Buffers and images created without host data are created from zeros (as Apple's CL hands them out). Measured on
  NVIDIA 620.85 before the change: a new 256 B..1 MiB buffer showed a released buffer's bytes; all guest processes are
  one host process, so the driver clears nothing between them. Images are zeroed the same way (no leak was reproduced
  for them). Not covered: `__local` and private kernel memory, which OpenCL leaves undefined.
* `SNOWBRIDGE_TEST_SLOW_CL_MS` (test only): delays every clFinish / clWaitForEvents on the host by that long, for the
  long-operation tests (tests/guest-gl/longwork.py) without loading the GPU.
* SL's sshd sometimes does not listen after boot (launchd race, see docs/kiloscale/guest-mac-notes.md): reload ssh.plist in Terminal.
