/* SnowBridge OpenCL executor: contract with the GL executor TU.
 *
 * third_party/vim/PassthroughOpenCL/passthrough-opencl-host.c is #included by the GL executor TU
 * (as in VIM). To enable it in libsnowbridge-host.so:
 *   - add  -I<repo>/src/host/compat  (provides <OpenCL/opencl.h>, <OpenCL/cl_gl_ext.h>, CGLShareGroupObj)
 *   - link -lOpenCL (the ICD loader)
 *   - before the include, `struct DGMessage` and `DGTransfer()` must be visible (already so in
 *     passthrough-opengl-host.c: the include comes after passthrough-opengl-wire.h)
 *   - on the first message (op == VIM_CL_HELLO, bytes == 0, context == 0) call
 *       VIMOpenCLHostServe(fd, &header);     (runs the whole OpenCL connection, returns at close)
 *   - GL context lifecycle: VIMCLRegisterShareGroup(sg) -> token returned to the guest GL client,
 *     VIMCLUnregisterShareGroup(sg) on context destroy; `sg` is any unique pointer the executor
 *     chooses for a GL share group (e.g. its share-group record).
 *
 * Optional GL sharing (cl_APPLE_gl_sharing -> cl_khr_gl_sharing). Define, in the same TU or any
 * other object of the .so, with C linkage:
 *
 *   int SnowBridgeCLResolveGLShareGroup(CGLShareGroupObj sg, void **egl_display, void **egl_context);
 *
 *   sg != NULL : the share group object that was registered; return 0 and the EGLDisplay and an
 *                EGLContext (desktop GL, any context of that share group) it was created with.
 *   sg == NULL : capability probe. Return 0 with any live EGLDisplay/EGLContext that is on the same
 *                GPU as the OpenCL device; nonzero while no GL context exists yet (asked again later).
 *
 * The symbol is weak in the OpenCL executor: when absent, or when the host OpenCL driver does not
 * build a context from that EGL display/context (NVIDIA only supports GLX), cl_APPLE_gl_sharing is
 * NOT advertised and GL-sharing context creation fails with CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR.
 * The resolver may be called from any OpenCL stream thread.
 */
#ifndef SNOWBRIDGE_CL_H
#define SNOWBRIDGE_CL_H
#endif
