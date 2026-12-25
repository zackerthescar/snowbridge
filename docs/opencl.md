# OpenCL (agent "opencl")

Status: Part A (host executor) done and tested; Part B (guest framework) in progress.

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
  `clCreateContext` -> -30; only GLX works), so on the RTX 4090 it is NOT advertised and a guest asking for a
  share-group context gets CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR. The probe passes untested on a Mesa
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
