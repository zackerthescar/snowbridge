/* Standalone translation unit: the real OpenCL executor + the DG shim, as in the GL executor TU. */
#include <pthread.h>
#include "dg_shim.h"
#include "../../third_party/vim/PassthroughOpenCL/passthrough-opencl-host.c"

/* GL resolver stub: the standalone test has no GL executor. Define SNOWBRIDGE_TEST_GL to enable. */
#ifdef SNOWBRIDGE_TEST_GL
#include <EGL/egl.h>
#include <EGL/eglext.h>
/* Resolver backed by a real EGL desktop-GL context on an EGL device (what the GL executor will do):
 * the first EGL device whose vendor matches SNOWBRIDGE_TEST_EGL_VENDOR (default: any that works). */
int SnowBridgeCLResolveGLShareGroup(CGLShareGroupObj sg, void **d, void **c)
{
    static EGLDisplay dpy; static EGLContext ctx;
    if (!ctx) {
        PFNEGLQUERYDEVICESEXTPROC qd = (void *)eglGetProcAddress("eglQueryDevicesEXT");
        PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
        const char *want = getenv("SNOWBRIDGE_TEST_EGL_VENDOR");
        EGLDeviceEXT devs[8]; EGLint n = 0;
        if (!qd || !gpd || !qd(8, devs, &n)) return -1;
        for (int i = 0; i < n && !ctx; ++i) {
            EGLDisplay x = gpd(EGL_PLATFORM_DEVICE_EXT, devs[i], NULL); EGLint ma, mi;
            if (!eglInitialize(x, &ma, &mi)) continue;
            if (want && !strstr(eglQueryString(x, EGL_VENDOR), want)) continue;
            eglBindAPI(EGL_OPENGL_API);
            EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
            EGLConfig cfg; EGLint nc;
            if (!eglChooseConfig(x, ca, &cfg, 1, &nc) || !nc) continue;
            EGLContext cx = eglCreateContext(x, cfg, EGL_NO_CONTEXT, NULL);
            if (cx) { dpy = x; ctx = cx; }
        }
        if (!ctx) return -1;
    }
    *d = dpy; *c = ctx; return 0;
}
#endif

void snowbridge_test_serve(int fd)
{
    struct DGMessage hello;
    if (DGTransfer(fd, &hello, sizeof(hello), 0)) return;
    if (hello.op != VIM_CL_HELLO || hello.bytes || hello.context) return;
    VIMOpenCLHostServe(fd, &hello);
}
uint64_t snowbridge_test_register_sg(void *sg) { return VIMCLRegisterShareGroup(sg); }
