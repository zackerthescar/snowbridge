#include <unistd.h>
/* SnowBridge compat: the CGL subset the VIM executor uses, implemented on EGL.
 *
 *  - One process-wide EGLDisplay on a selected EGL device (EGL_EXT_platform_device), surfaceless contexts
 *    only: the executor renders into its own FBOs/IOSurface-backed textures and never needs a window.
 *  - Device choice: $SNOWBRIDGE_GL_DEVICE = nvidia | mesa | amd | software | <index> | /dev/dri/renderDNNN;
 *    default is the first initialisable hardware device.
 *  - Profiles: kCGLOGLPVersion_Legacy -> desktop compatibility profile (highest the driver gives),
 *    3_2_Core -> core 3.2+, GL4_Core -> core 4.1+.
 *  - Share groups are real EGL share groups.  One current context per thread, as CGL.
 *  - A single virtual screen: the selected GPU (hardware) - no software fallback renderer is faked.
 */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include "sb-alias.h"
#include <time.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dlfcn.h>
#include <ctype.h>

#ifndef EGL_CONTEXT_OPENGL_PROFILE_MASK
#define EGL_CONTEXT_OPENGL_PROFILE_MASK 0x30FD
#endif

int sb_debug_enabled(void)
{
    static int v = -1;
    if (v < 0) { const char *e = getenv("SNOWBRIDGE_GL_DEBUG"); v = e && *e && strcmp(e, "0"); }
    return v;
}

/* ------------------------------------------------------------------ device / display */
static pthread_once_t egl_once = PTHREAD_ONCE_INIT;
static EGLDisplay g_dpy = EGL_NO_DISPLAY;
static int g_software, g_renderer_id;
static char g_devname[256];
static EGLConfig g_config; static int g_noconfig;

static void bind_api(void) { eglBindAPI(EGL_OPENGL_API); }

static void egl_init_once(void)
{
    const char *logfile = getenv("SNOWBRIDGE_GL_LOG");           /* redirect executor/compat stderr (QEMU job pipes lose stderr) */
    if (logfile && *logfile) { if (!freopen(logfile, "a", stderr)) perror("SNOWBRIDGE_GL_LOG"); setvbuf(stderr, NULL, _IOLBF, 0); }
    PFNEGLQUERYDEVICESEXTPROC query_devices = (void *)eglGetProcAddress("eglQueryDevicesEXT");
    PFNEGLQUERYDEVICESTRINGEXTPROC query_string = (void *)eglGetProcAddress("eglQueryDeviceStringEXT");
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    const char *want = getenv("SNOWBRIDGE_GL_DEVICE");
    EGLDeviceEXT devs[16]; EGLint n = 0;
    if (query_devices && get_display && query_devices(16, devs, &n) && n > 0) {
        int chosen = -1; EGLDisplay chosen_dpy = EGL_NO_DISPLAY;
        for (int pass = 0; pass < 2 && chosen < 0; ++pass) {
            for (int i = 0; i < n && chosen < 0; ++i) {
                const char *ex = query_string ? query_string(devs[i], EGL_EXTENSIONS) : "";
                int sw = ex && strstr(ex, "EGL_MESA_device_software");
                const char *node = ex && strstr(ex, "EGL_EXT_device_drm_render_node") ?
                    query_string(devs[i], EGL_DRM_RENDER_NODE_FILE_EXT) : NULL;
                if (!want && sw) continue;                       /* default: hardware only */
                if (pass == 0 && want && *want && !(isdigit((unsigned char)*want))) {
                    if (!strcasecmp(want, "software")) { if (!sw) continue; }
                    else if (want[0] == '/') { if (!node || strcmp(node, want)) continue; }
                    else if (sw) continue;
                } else if (pass == 0 && want && isdigit((unsigned char)*want)) {
                    if (i != atoi(want)) continue;
                }
                if (pass == 1 && want) break;                    /* an explicit choice is never silently replaced */
                EGLDisplay d = get_display(EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
                EGLint maj, min;
                if (d == EGL_NO_DISPLAY || !eglInitialize(d, &maj, &min)) continue;
                const char *vendor = eglQueryString(d, EGL_VENDOR);
                int is_nv = vendor && strstr(vendor, "NVIDIA"), is_mesa = vendor && strstr(vendor, "Mesa");
                if (want && !isdigit((unsigned char)*want) && want[0] != '/' && strcasecmp(want, "software")) {
                    if (!strcasecmp(want, "nvidia") && !is_nv) continue;
                    if ((!strcasecmp(want, "mesa") || !strcasecmp(want, "amd")) && !is_mesa) continue;
                }
                chosen = i; chosen_dpy = d; g_software = sw;
                snprintf(g_devname, sizeof(g_devname), "%s %s", vendor ? vendor : "?", node ? node : (sw ? "(software)" : ""));
                g_renderer_id = sw ? 0x00020400 : is_nv ? 0x00022400 : 0x00021C00;
            }
            if (want) break;
        }
        g_dpy = chosen_dpy;
    }
    if (g_dpy == EGL_NO_DISPLAY && !want) {                     /* no device extension: default display */
        g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        EGLint maj, min;
        if (g_dpy != EGL_NO_DISPLAY && !eglInitialize(g_dpy, &maj, &min)) g_dpy = EGL_NO_DISPLAY;
        if (g_dpy != EGL_NO_DISPLAY) { g_renderer_id = 0x00021C00; snprintf(g_devname, sizeof(g_devname), "default display"); }
    }
    if (g_dpy == EGL_NO_DISPLAY) { fprintf(stderr, "snowbridge-gl: no usable EGL device%s%s\n", want ? " for SNOWBRIDGE_GL_DEVICE=" : "", want ? want : ""); return; }
    const char *dx = eglQueryString(g_dpy, EGL_EXTENSIONS);
    g_noconfig = dx && strstr(dx, "EGL_KHR_no_config_context");
    if (!(dx && strstr(dx, "EGL_KHR_surfaceless_context"))) {
        fprintf(stderr, "snowbridge-gl: EGL display lacks EGL_KHR_surfaceless_context\n"); eglTerminate(g_dpy); g_dpy = EGL_NO_DISPLAY; return;
    }
    bind_api();
    if (!g_noconfig) {
        EGLint attr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE }, cnt = 0;
        if (!eglChooseConfig(g_dpy, attr, &g_config, 1, &cnt) || cnt < 1) {
            fprintf(stderr, "snowbridge-gl: no EGL config\n"); eglTerminate(g_dpy); g_dpy = EGL_NO_DISPLAY; return;
        }
    }
    fprintf(stderr, "snowbridge-gl: EGL device: %s\n", g_devname);
}
EGLDisplay sb_egl_display(void) { pthread_once(&egl_once, egl_init_once); return g_dpy; }
int sb_egl_device_is_software(void) { sb_egl_display(); return g_software; }
int sb_egl_renderer_id(void) { sb_egl_display(); return g_renderer_id; }
const char *sb_egl_device_name(void) { sb_egl_display(); return g_devname; }

/* ------------------------------------------------------------------ context creation */
enum { P_COMPAT = 0, P_CORE32 = 1, P_CORE41 = 2 };
static EGLContext create_egl(int profile, EGLContext share, int *maj_out, int *min_out)
{
    EGLDisplay d = sb_egl_display(); if (d == EGL_NO_DISPLAY) return EGL_NO_CONTEXT;
    bind_api();
    static const int compat_try[][2] = { {0, 0} }, core32[][2] = { {4,6},{4,5},{4,3},{4,1},{3,3},{3,2} },
        core41[][2] = { {4,6},{4,5},{4,3},{4,1} };
    const int (*try_list)[2] = profile == P_COMPAT ? compat_try : profile == P_CORE32 ? core32 : core41;
    int count = profile == P_COMPAT ? 1 : profile == P_CORE32 ? 6 : 4;
    for (int i = 0; i < count; ++i) {
        EGLint attr[16], k = 0;
        if (try_list[i][0]) { attr[k++] = EGL_CONTEXT_MAJOR_VERSION; attr[k++] = try_list[i][0];
                              attr[k++] = EGL_CONTEXT_MINOR_VERSION; attr[k++] = try_list[i][1]; }
        attr[k++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
        attr[k++] = profile == P_COMPAT ? EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT_KHR : EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR;
        /* Robustness (reset notification) + low context priority, with fallbacks: a GPU reset (e.g. NVRM Xid 109 on a very long guest
         * draw) must be visible to the executor (SBCGLResetStatus) instead of silently producing wrong pixels, and guest GL work should
         * not starve the host desktop.  SNOWBRIDGE_GL_ROBUST=0 / SNOWBRIDGE_GL_PRIORITY=medium turn them off. */
        int want_robust = !(getenv("SNOWBRIDGE_GL_ROBUST") && !strcmp(getenv("SNOWBRIDGE_GL_ROBUST"), "0"));
        int want_low = !(getenv("SNOWBRIDGE_GL_PRIORITY") && !strcmp(getenv("SNOWBRIDGE_GL_PRIORITY"), "medium"));
        EGLContext c = EGL_NO_CONTEXT;
        int combos[4][2] = { { want_robust, want_low }, { want_robust, 0 }, { 0, want_low }, { 0, 0 } };
        for (int v = 0; v < 4 && c == EGL_NO_CONTEXT; ++v) {
            int robust = combos[v][0], low = combos[v][1];
            if (v > 0 && robust == combos[v - 1][0] && low == combos[v - 1][1]) continue;          /* collapsed duplicate */
            EGLint a2[24]; int n = 0; for (int q = 0; q < k; ++q) a2[n++] = attr[q];
            if (robust) { a2[n++] = 0x31BD /* EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY */; a2[n++] = 0x31BF /* EGL_LOSE_CONTEXT_ON_RESET */; }
            if (low) { a2[n++] = 0x3100 /* EGL_CONTEXT_PRIORITY_LEVEL_IMG */; a2[n++] = 0x3103 /* EGL_CONTEXT_PRIORITY_LOW_IMG */; }
            a2[n++] = EGL_NONE;
            c = eglCreateContext(d, g_noconfig ? EGL_NO_CONFIG_KHR : g_config, share, a2);
            if (c != EGL_NO_CONTEXT) { static int logged; if (!logged++) fprintf(stderr, "snowbridge-gl: contexts created with reset notification %s, priority %s\n", robust ? "on" : "off", low ? "low" : "default"); }
        }
        if (c != EGL_NO_CONTEXT) { if (maj_out) { *maj_out = try_list[i][0]; *min_out = try_list[i][1]; } return c; }
    }
    return EGL_NO_CONTEXT;
}

/* a helper context sharing with `share` (service pulls etc.): must use the same attributes as the group's contexts */
EGLContext sb_create_shared_egl_context(EGLContext share)
{
    EGLContext c = create_egl(P_COMPAT, share, NULL, NULL);
    if (c == EGL_NO_CONTEXT) c = create_egl(P_CORE32, share, NULL, NULL);
    return c;
}

/* ------------------------------------------------------------------ probe */
static pthread_once_t probe_once = PTHREAD_ONCE_INIT;
static struct sb_probe g_probe;
static void probe_fill(void)
{
    const GLubyte *(*get_string)(GLenum) = glGetString;
    const GLubyte *(*get_stringi)(GLenum, GLuint) = (void *)eglGetProcAddress("glGetStringi");
    const char *v = (const char *)get_string(GL_VERSION);
    if (!v) return;
    snprintf(g_probe.version, sizeof g_probe.version, "%s", v);
    const char *s = (const char *)get_string(GL_VENDOR);   snprintf(g_probe.vendor, sizeof g_probe.vendor, "%s", s ? s : "");
    s = (const char *)get_string(GL_RENDERER);              snprintf(g_probe.renderer, sizeof g_probe.renderer, "%s", s ? s : "");
    sscanf(v, "%d.%d", &g_probe.major, &g_probe.minor);
    size_t cap = 1 << 16, len = 0; char *ext = malloc(cap); ext[0] = 0;
    GLint n = 0;
    if (g_probe.major >= 3 && get_stringi) {
        glGetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (GLint i = 0; i < n; ++i) {
            const char *e = (const char *)get_stringi(GL_EXTENSIONS, i);
            size_t l = e ? strlen(e) : 0;
            if (len + l + 2 > cap) { cap *= 2; ext = realloc(ext, cap); }
            if (l) { memcpy(ext + len, e, l); len += l; ext[len++] = ' '; ext[len] = 0; }
        }
    } else {
        const char *e = (const char *)get_string(GL_EXTENSIONS);
        if (e) { size_t l = strlen(e); if (l + 2 > cap) { cap = l + 2; ext = realloc(ext, cap); } memcpy(ext, e, l); len = l; ext[len++] = ' '; ext[len] = 0; }
    }
    g_probe.extensions = ext;
    g_probe.vram_mb = -1;
    if (strstr(ext, "GL_NVX_gpu_memory_info ")) {          /* GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX, in KB */
        GLint kb = 0; glGetError(); glGetIntegerv(0x9047, &kb);
        if (!glGetError() && kb > 0) g_probe.vram_mb = (int)(kb / 1024);
    }
    g_probe.ok = 1;
}
static void probe_once_fn(void)
{
    EGLDisplay d = sb_egl_display(); if (d == EGL_NO_DISPLAY) return;
    EGLContext prev_ctx = eglGetCurrentContext(); EGLSurface pd = eglGetCurrentSurface(EGL_DRAW), pr = eglGetCurrentSurface(EGL_READ);
    EGLDisplay prev_dpy = eglGetCurrentDisplay();
    int profile_order[] = { P_COMPAT, P_CORE32 };
    for (int i = 0; i < 2 && !g_probe.ok; ++i) {
        EGLContext c = create_egl(profile_order[i], EGL_NO_CONTEXT, NULL, NULL);
        if (c == EGL_NO_CONTEXT) continue;
        bind_api();
        if (eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) { probe_fill(); g_probe.is_core_only = profile_order[i] != P_COMPAT; }
        eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(d, c);
    }
    EGLContext c = create_egl(P_CORE41, EGL_NO_CONTEXT, NULL, NULL);     /* can this device give a 4.x core context? */
    if (c != EGL_NO_CONTEXT) { g_probe.gl4_core_ok = 1; eglDestroyContext(d, c); }
    if (prev_ctx != EGL_NO_CONTEXT) eglMakeCurrent(prev_dpy, pd, pr, prev_ctx);
    if (g_probe.ok)
        fprintf(stderr, "snowbridge-gl: host GL: %s | %s | %s%s\n", g_probe.vendor, g_probe.renderer, g_probe.version,
            g_probe.is_core_only ? " (core only: legacy-profile guests are refused)" : "");
    else fprintf(stderr, "snowbridge-gl: could not create a probe GL context\n");
}
const struct sb_probe *sb_gl_probe(void) { pthread_once(&probe_once, probe_once_fn); return &g_probe; }
int sb_probe_has_extension(const char *name)
{
    const struct sb_probe *p = sb_gl_probe(); if (!p->ok || !p->extensions) return 0;
    size_t n = strlen(name);
    for (const char *s = p->extensions; (s = strstr(s, name)); s += n)
        if ((s == p->extensions || s[-1] == ' ') && s[n] == ' ') return 1;
    return 0;
}

/* ------------------------------------------------------------------ pixel formats / renderers */
struct _CGLPixelFormatObject { struct sb_pixfmt pf; };
struct _CGLRendererInfoObject { int renderer, accelerated, vram_mb, tex_mb; };

static int vram_megabytes(void)
{
    /* Whatever the driver or kernel reports; no invented number. */
    FILE *f;
    const char *node = strstr(g_devname, "/dev/dri/");
    char path[256];
    if (node) {
        snprintf(path, sizeof path, "/sys/class/drm/%s/device/mem_info_vram_total", strrchr(node, '/') + 1);
        if ((f = fopen(path, "r"))) { unsigned long long b = 0; int ok = fscanf(f, "%llu", &b) == 1; fclose(f); if (ok && b) return (int)(b >> 20); }
    }
    return -1;
}
CGLError CGLChoosePixelFormat(const CGLPixelFormatAttribute *a, CGLPixelFormatObj *pix, GLint *npix)
{
    if (!a || !pix || !npix) return kCGLBadValue;
    *pix = NULL; *npix = 0;
    struct sb_pixfmt pf = { .profile = kCGLOGLPVersion_Legacy };
    int want_accel = 0, renderer = 0, no_recovery = 0;
    for (; *a; ++a) {
        switch (*a) {
        case kCGLPFAAccelerated: want_accel = 1; break;
        case kCGLPFANoRecovery: no_recovery = 1; break;
        case kCGLPFAAllowOfflineRenderers: case kCGLPFASupportsAutomaticGraphicsSwitching: case kCGLPFADoubleBuffer:
        case kCGLPFAAllRenderers: case kCGLPFAMinimumPolicy: case kCGLPFAMaximumPolicy:
        case kCGLPFAClosestPolicy: case kCGLPFABackingStore: case kCGLPFACompliant: case kCGLPFAColorFloat:
        case kCGLPFAAuxDepthStencil: case kCGLPFAStereo: case kCGLPFAOffScreen: case kCGLPFAFullScreen:
        case kCGLPFAWindow: case kCGLPFAPBuffer: case kCGLPFAMultisample: case kCGLPFASupersample:
        case kCGLPFASampleAlpha: case kCGLPFASingleRenderer: case kCGLPFARemotePBuffer: case kCGLPFAAcceleratedCompute:
            break;
        case kCGLPFADepthSize: pf.depth = *++a; break;
        case kCGLPFAStencilSize: pf.stencil = *++a; break;
        case kCGLPFARendererID: renderer = *++a; break;
        case kCGLPFAOpenGLProfile: pf.profile = *++a; break;
        case kCGLPFAColorSize: case kCGLPFAAlphaSize: case kCGLPFAAccumSize: case kCGLPFAAuxBuffers:
        case kCGLPFASampleBuffers: case kCGLPFASamples: case kCGLPFADisplayMask: ++a; break;
        default: return kCGLBadAttribute;
        }
    }
    if (pf.profile != kCGLOGLPVersion_Legacy && pf.profile != kCGLOGLPVersion_3_2_Core && pf.profile != kCGLOGLPVersion_GL4_Core)
        return kCGLBadValue;
    const struct sb_probe *p = sb_gl_probe();
    if (!p->ok) return kCGLNoError;                                       /* no GL at all: no format matches */
    pf.accelerated = !sb_egl_device_is_software();
    pf.renderer = sb_egl_renderer_id();
    /* Like CGL, a Legacy format without kCGLPFANoRecovery gets a second, non-accelerated "recovery" virtual screen (generic
     * software renderer) behind the accelerated one.  VIM's executor and Core Image count on it (DG_NATIVE_SOFTWARE: without it the
     * guest's CGL fills the missing recovery screen with Apple's stock engine, whose failure answers make Core Image fall back to
     * CPU bitmaps).  Selecting it keeps executing on the same host GPU context (an alias): only the renderer identity changes. */
    static int soft_screen = -1;
    if (soft_screen < 0) { const char *e = getenv("SNOWBRIDGE_GL_SOFTWARE_SCREEN"); soft_screen = !(e && !strcmp(e, "0"));
        SB_LOG("software recovery virtual screen (GPU-executed alias, renderer 0x20400): %s\n", soft_screen ? "on" : "off (SNOWBRIDGE_GL_SOFTWARE_SCREEN=0)");
        if (soft_screen) fprintf(stderr, "snowbridge-gl: Legacy pixel formats get a second 'generic software' virtual screen that executes on the host GPU (compat alias)\n"); }
    pf.screens = (soft_screen && pf.profile == kCGLOGLPVersion_Legacy && !no_recovery) ? 2 : 1;
    if (want_accel && !pf.accelerated && !getenv("SNOWBRIDGE_GL_DEVICE")) return kCGLNoError;
    if (renderer && renderer != pf.renderer) return kCGLNoError;          /* only our one renderer exists */
    if (pf.profile == kCGLOGLPVersion_Legacy && p->is_core_only) return kCGLNoError;
    if (pf.profile == kCGLOGLPVersion_GL4_Core && !p->gl4_core_ok) return kCGLNoError;
    struct _CGLPixelFormatObject *o = calloc(1, sizeof(*o)); if (!o) return kCGLBadAlloc;
    o->pf = pf; *pix = o; *npix = pf.screens;
    return kCGLNoError;
}
CGLError CGLDestroyPixelFormat(CGLPixelFormatObj pix) { free(pix); return kCGLNoError; }
CGLError CGLDescribePixelFormat(CGLPixelFormatObj pix, GLint n, CGLPixelFormatAttribute attrib, GLint *v)
{
    if (!pix || !v) return kCGLBadPixelFormat;
    if (n < 0 || n >= pix->pf.screens) return kCGLBadValue;
    switch (attrib) {
    case kCGLPFAAccelerated: *v = n == 0 ? pix->pf.accelerated : 0; break;
    case kCGLPFARendererID: *v = n == 0 ? pix->pf.renderer : 0x00020400 /* kCGLRendererGenericFloatID */; break;
    case kCGLPFAOpenGLProfile: *v = pix->pf.profile; break;
    case kCGLPFADepthSize: *v = pix->pf.depth; break;
    case kCGLPFAStencilSize: *v = pix->pf.stencil; break;
    case kCGLPFAVirtualScreenCount: *v = pix->pf.screens; break;
    default: return kCGLBadAttribute;
    }
    return kCGLNoError;
}
CGLError CGLQueryRendererInfo(GLuint mask, CGLRendererInfoObj *info, GLint *n)
{
    (void)mask; if (!info || !n) return kCGLBadValue;
    *info = NULL; *n = 0;
    const struct sb_probe *p = sb_gl_probe(); if (!p->ok) return kCGLNoError;
    struct _CGLRendererInfoObject *r = calloc(1, sizeof(*r)); if (!r) return kCGLBadAlloc;
    r->renderer = sb_egl_renderer_id(); r->accelerated = !sb_egl_device_is_software();
    r->vram_mb = vram_megabytes();
    if (r->vram_mb < 0) r->vram_mb = p->vram_mb;
    /* Integrated GPUs without a carve-out (Intel i915/xe) have no VRAM figure to report, and 10.12's WindowServer turns
     * acceleration off when this query fails.  Report shared system memory the way Apple's Intel drivers did: at most 1536 MB. */
    if (r->vram_mb < 0 && r->accelerated) {
        long long mb = (long long)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE) / (4 << 20);
        r->vram_mb = mb > 1536 ? 1536 : (int)mb;
        fprintf(stderr, "snowbridge-gl: no dedicated VRAM reported; telling the guest %d MB of shared memory\n", r->vram_mb);
    }
    /* 10.6's GLCompositor converts MB to a 32-bit byte count: never report 2048 MB or more to the guest. */
    int cap = 2047; const char *e = getenv("SNOWBRIDGE_GL_MAX_VRAM_MB");
    if (e && atoi(e) > 0) cap = atoi(e);
    if (r->vram_mb > cap) r->vram_mb = cap;
    r->tex_mb = r->vram_mb;
    *info = r; *n = 1; return kCGLNoError;
}
CGLError CGLDestroyRendererInfo(CGLRendererInfoObj r) { free(r); return kCGLNoError; }
CGLError CGLDescribeRenderer(CGLRendererInfoObj r, GLint i, CGLRendererProperty prop, GLint *v)
{
    if (!r || !v) return kCGLBadRendererInfo;
    if (i != 0 && prop != kCGLRPRendererCount) return kCGLBadValue;
    switch (prop) {
    case kCGLRPRendererID: *v = r->renderer; break;
    case kCGLRPAccelerated: *v = r->accelerated; break;
    case kCGLRPRendererCount: *v = 1; break;
    case kCGLRPOnline: *v = 1; break;
    case kCGLRPVideoMemoryMegabytes: case kCGLRPVideoMemory:
        if (r->vram_mb < 0) return kCGLBadValue;       /* unknown: report failure, never a made-up size */
        *v = prop == kCGLRPVideoMemory ? r->vram_mb << 20 : r->vram_mb; break;
    case kCGLRPTextureMemoryMegabytes: case kCGLRPTextureMemory:
        if (r->tex_mb < 0) return kCGLBadValue;
        *v = prop == kCGLRPTextureMemory ? r->tex_mb << 20 : r->tex_mb; break;
    default: return kCGLBadProperty;
    }
    return kCGLNoError;
}

/* ------------------------------------------------------------------ contexts */
static __thread struct sb_ctx *tls_current;
static int live_contexts;
/* Diagnostics for tests: number of CGL contexts that have been created and not finally released. */
int SBCGLLiveContexts(void) { return __atomic_load_n(&live_contexts, __ATOMIC_ACQUIRE); }

static void ctx_free(struct sb_ctx *c)
{
    SB_LOG("ctx_free %p (egl %p, group %p refs %d)\n", (void *)c, (void *)c->egl, (void *)c->group, c->group ? c->group->refs : 0);
    __atomic_sub_fetch(&live_contexts, 1, __ATOMIC_ACQ_REL);
    EGLDisplay d = sb_egl_display();
    if (c->group && __atomic_load_n(&c->group->refs, __ATOMIC_ACQUIRE) == 1) sb_iosurface_group_closing(c->group);
    for (int i = 0; i < c->n_alias_dirty; ++i) sb_alias_release(c->alias_dirty[i]);
    c->n_alias_dirty = 0;
    if (c->egl != EGL_NO_CONTEXT) { bind_api(); eglDestroyContext(d, c->egl); }
    struct sb_group *g = c->group;
    if (g && __atomic_sub_fetch(&g->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        sb_iosurface_group_released(g);
        sb_apple_group_released(g);
        sb_pixelstore_group_released(g);
        if (g->service != EGL_NO_CONTEXT) eglDestroyContext(d, g->service);
        pthread_mutex_destroy(&g->lock); pthread_mutex_destroy(&g->service_lock); free(g);
    }
    free(c->extension_string); free(c->pf); free(c);
}
CGLError CGLCreateContext(CGLPixelFormatObj pix, CGLContextObj share, CGLContextObj *out)
{
    if (!pix) return kCGLBadPixelFormat;
    if (!out) return kCGLBadValue;
    *out = NULL;
    struct sb_ctx *sh = share ? SB_CTX(share) : NULL;
    if (sh && sh->profile != pix->pf.profile) return kCGLBadMatch;
    int prof = pix->pf.profile == kCGLOGLPVersion_Legacy ? P_COMPAT : pix->pf.profile == kCGLOGLPVersion_3_2_Core ? P_CORE32 : P_CORE41;
    struct sb_ctx *c = calloc(1, sizeof(*c)); if (!c) return kCGLBadAlloc;
    c->pf = malloc(sizeof(*c->pf)); if (!c->pf) { free(c); return kCGLBadAlloc; }
    *c->pf = pix->pf; c->profile = pix->pf.profile; c->refs = 1;
    c->egl = create_egl(prof, sh ? sh->egl : EGL_NO_CONTEXT, NULL, NULL);
    if (c->egl == EGL_NO_CONTEXT) { free(c->pf); free(c); return kCGLBadAlloc; }
    if (sh) { c->group = sh->group; __atomic_add_fetch(&c->group->refs, 1, __ATOMIC_RELAXED); }
    else {
        c->group = calloc(1, sizeof(*c->group)); if (!c->group) { eglDestroyContext(sb_egl_display(), c->egl); free(c->pf); free(c); return kCGLBadAlloc; }
        c->group->refs = 1; c->group->canonical = c->egl;
        pthread_mutex_init(&c->group->lock, NULL); pthread_mutex_init(&c->group->service_lock, NULL);
        c->group->service = EGL_NO_CONTEXT;
    }
    SB_LOG("ctx_create %p egl %p group %p share %p\n", (void *)c, (void *)c->egl, (void *)c->group, (void *)sh);
    c->pub.impl = c;
    __atomic_add_fetch(&live_contexts, 1, __ATOMIC_ACQ_REL);
    *out = &c->pub;
    return kCGLNoError;
}
CGLContextObj CGLRetainContext(CGLContextObj ctx)
{ if (ctx) __atomic_add_fetch(&SB_CTX(ctx)->refs, 1, __ATOMIC_RELAXED); return ctx; }
void CGLReleaseContext(CGLContextObj ctx)
{
    if (!ctx) return; struct sb_ctx *c = SB_CTX(ctx);
    if (__atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        if (tls_current == c) { bind_api(); eglMakeCurrent(sb_egl_display(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); tls_current = NULL; }
        ctx_free(c);
    }
}
CGLError CGLDestroyContext(CGLContextObj ctx)
{
    if (!ctx) return kCGLBadContext;
    struct sb_ctx *c = SB_CTX(ctx);
    if (c->destroyed) return kCGLBadContext;
    c->destroyed = 1;
    if (tls_current == c) CGLSetCurrentContext(NULL);
    CGLReleaseContext(ctx);
    return kCGLNoError;
}
CGLPixelFormatObj CGLGetPixelFormat(CGLContextObj ctx)
{
    /* The executor passes this straight to CGLCreateContext/CGLDescribePixelFormat. */
    if (!ctx) return NULL;
    struct sb_ctx *c = SB_CTX(ctx);
    return (CGLPixelFormatObj)c->pf;                       /* struct sb_pixfmt is the first member of the object */
}
CGLShareGroupObj CGLGetShareGroup(CGLContextObj ctx) { return ctx ? (CGLShareGroupObj)SB_CTX(ctx)->group : NULL; }
CGLError CGLSetCurrentContext(CGLContextObj ctx)
{
    struct sb_ctx *c = ctx ? SB_CTX(ctx) : NULL;
    if (c == tls_current) return kCGLNoError;
    if (tls_current && tls_current->in_begin) {
        /* Leaving a context inside glBegin/glEnd breaks NVIDIA's EGL; refuse instead of corrupting the driver. */
        fprintf(stderr, "snowbridge-gl: refusing to switch GL contexts inside glBegin/glEnd (guest interleaves two contexts on one stream)\n");
        return kCGLBadState;
    }
    /* Work submitted by a context must be complete before another context of the share group reads what it rendered
     * (IOSurface pulls, glGetTexImage on a texture another context drew into).  Fence + flush when leaving; the readers
     * wait on that fence (sb_group_wait_handoff), and entering contexts wait server-side. */
    static int no_handoff = -1; if (no_handoff < 0) no_handoff = getenv("SNOWBRIDGE_NO_HANDOFF") != NULL;
    if (!no_handoff && tls_current && tls_current != c && tls_current->group) {
        struct sb_group *g = tls_current->group;
        pthread_mutex_lock(&g->lock);
        if (g->handoff) glDeleteSync(g->handoff);
        g->handoff = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0); g->last_ctx = tls_current;
        pthread_mutex_unlock(&g->lock);
        glFlush();
    }
    bind_api();
    EGLDisplay d = sb_egl_display();
    if (!eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c ? c->egl : EGL_NO_CONTEXT)) {
        SB_LOG("eglMakeCurrent failed 0x%x\n", eglGetError());
        return c ? kCGLBadContext : kCGLNoError;
    }
    tls_current = c;
    if (!no_handoff && c && c->group && c->group->handoff && c->group->last_ctx != c) {
        pthread_mutex_lock(&c->group->lock);
        if (c->group->handoff && c->group->last_ctx != c) glWaitSync(c->group->handoff, 0, GL_TIMEOUT_IGNORED);
        pthread_mutex_unlock(&c->group->lock);
    }
    if (c && c->group && __atomic_load_n(&c->group->refs, __ATOMIC_RELAXED) > 1 && getenv("SNOWBRIDGE_GL_REBIND")) {
        /* experiment: re-bind every bound texture / FBO attachment so this context re-reads changes made by other contexts */
        GLint unit = 0, units = 8; glGetIntegerv(GL_ACTIVE_TEXTURE, &unit); glGetIntegerv(GL_MAX_TEXTURE_UNITS, &units); if (units > 16) units = 16;
        for (GLint u = 0; u < units; ++u) {
            glActiveTexture(GL_TEXTURE0 + u);
            GLint r = 0, t = 0; glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &r); glGetIntegerv(GL_TEXTURE_BINDING_2D, &t);
            if (r) glBindTexture(GL_TEXTURE_RECTANGLE, (GLuint)r);
            if (t) glBindTexture(GL_TEXTURE_2D, (GLuint)t);
        }
        glActiveTexture((GLenum)unit);
        GLint fb = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
        if (fb) for (int a = 0; a < 4; ++a) {
            GLint type = 0, name = 0; glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + a, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
            if (type != GL_TEXTURE) continue;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + a, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + a, GL_TEXTURE_RECTANGLE, (GLuint)name, 0);
        }
        glGetError();
    }
    if (c && getenv("SNOWBRIDGE_GL_KHR_DEBUG")) {          /* driver diagnostics (incomplete textures, shader warnings...) */
        typedef void (*cbfn)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);
        void (*dmc)(cbfn, const void *) = (void (*)(cbfn, const void *))eglGetProcAddress("glDebugMessageCallback");
        extern void sb_khr_cb(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);
        if (dmc) { dmc(sb_khr_cb, NULL); glEnable(0x92E0 /* GL_DEBUG_OUTPUT */); }
    }
    if (c) sb_iosurface_context_current(c);
    return kCGLNoError;
}
CGLContextObj CGLGetCurrentContext(void) { return tls_current ? &tls_current->pub : NULL; }
CGLError CGLGetVirtualScreen(CGLContextObj ctx, GLint *s) { if (!ctx || !s) return kCGLBadContext; *s = SB_CTX(ctx)->screen; return kCGLNoError; }
CGLError CGLSetVirtualScreen(CGLContextObj ctx, GLint s)
{ if (!ctx) return kCGLBadContext; if (s < 0 || s >= SB_CTX(ctx)->pf->screens) return kCGLBadValue; SB_CTX(ctx)->screen = s; return kCGLNoError; }
CGLError CGLGetParameter(CGLContextObj ctx, CGLContextParameter p, GLint *v)
{
    if (!ctx || !v) return kCGLBadContext;
    switch (p) {
    case kCGLCPCurrentRendererID: *v = SB_CTX(ctx)->screen == 0 ? SB_CTX(ctx)->pf->renderer : 0x00020400; return kCGLNoError;
    case kCGLCPSwapInterval: *v = 0; return kCGLNoError;
    case kCGLCPHasDrawable: *v = 0; return kCGLNoError;
    case kCGLCPGPUVertexProcessing: case kCGLCPGPUFragmentProcessing: *v = !sb_egl_device_is_software(); return kCGLNoError;
    default: return kCGLBadEnumeration;
    }
}
CGLError CGLSetParameter(CGLContextObj ctx, CGLContextParameter p, const GLint *v)
{ (void)v; if (!ctx) return kCGLBadContext; return p == kCGLCPSwapInterval ? kCGLNoError : kCGLBadEnumeration; }
CGLError CGLFlushDrawable(CGLContextObj ctx) { if (!ctx) return kCGLBadContext; return kCGLBadDrawable; /* offscreen only: no drawable */ }
CGLError CGLSetFullScreen(CGLContextObj ctx) { (void)ctx; return kCGLBadFullScreen; }
CGLError CGLSetFullScreenOnDisplay(CGLContextObj ctx, GLuint m) { (void)ctx; (void)m; return kCGLBadFullScreen; }
CGLError CGLSetPBuffer(CGLContextObj ctx, CGLPBufferObj p, GLenum f, GLint l, GLint s) { (void)ctx; (void)p; (void)f; (void)l; (void)s; return kCGLBadDrawable; }
CGLError CGLCopyContext(CGLContextObj src, CGLContextObj dst, GLbitfield mask)
{
    /* The only user is the polygon-stipple query context.  Copying arbitrary attribute groups between EGL
     * contexts is not possible without glPushAttrib on the source; refuse everything else, loudly. */
    if (!src || !dst) return kCGLBadContext;
    if (mask != GL_POLYGON_STIPPLE_BIT) { SB_LOG("CGLCopyContext mask 0x%x unsupported\n", mask); return kCGLBadValue; }
    if (tls_current != SB_CTX(src)) return kCGLBadContext;
    GLubyte pattern[128]; GLubyte *p = pattern;
    GLint pb = 0; glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pb);
    if (pb) return kCGLBadState;
    glGetPolygonStipple(p);
    if (CGLSetCurrentContext(dst)) return kCGLBadContext;
    glPolygonStipple(p);
    return CGLSetCurrentContext(src);
}
const char *CGLErrorString(CGLError e)
{
    switch (e) { case kCGLNoError: return "no error"; case kCGLBadAttribute: return "invalid pixel format attribute";
    case kCGLBadContext: return "invalid context"; case kCGLBadPixelFormat: return "invalid pixel format";
    case kCGLBadValue: return "invalid numerical value"; case kCGLBadAlloc: return "out of memory";
    case kCGLBadMatch: return "invalid context/pixel format match"; case kCGLBadState: return "invalid state";
    case kCGLBadDrawable: return "invalid drawable"; default: return "CGL error"; }
}

/* ------------------------------------------------------------------ OpenCL interop */
int SBCGLCurrentContextInBegin(void) { int r = tls_current && tls_current->in_begin; if (r) SB_LOG("batch ended inside glBegin on ctx %p: leaving it current\n", (void *)tls_current); return r; }
int SBCGLShareGroupGetEGL(CGLShareGroupObj group, void **dpy, void **ctx)
{
    struct sb_group *g = (struct sb_group *)group;
    if (!g || !dpy || !ctx) return -1;
    *dpy = sb_egl_display(); *ctx = g->canonical;
    return *dpy && *ctx ? 0 : -1;
}

/* Weak hook the OpenCL executor looks for (src/host/cl/snowbridge-cl.h). */
int SnowBridgeCLResolveGLShareGroup(CGLShareGroupObj sg, void **egl_display, void **egl_context)
{
    if (!sg) { EGLDisplay d = sb_egl_display(); if (d == EGL_NO_DISPLAY) return -1; if (egl_display) *egl_display = d; if (egl_context) *egl_context = NULL; return tls_current ? 0 : -1; }
    return SBCGLShareGroupGetEGL(sg, egl_display, egl_context);
}

void sb_khr_cb(GLenum src, GLenum type, GLuint id, GLenum sev, GLsizei len, const GLchar *msg, const void *u)
{ (void)u; (void)len; fprintf(stderr, "KHR src=0x%x type=0x%x id=%u sev=0x%x: %s\n", src, type, id, sev, msg); }

/* CPU-side wait for the work of the context that most recently left the group (used before reading a texture back). */
void sb_group_wait_handoff(struct sb_group *g)
{
    pthread_mutex_lock(&g->lock);
    GLsync f = g->handoff;
    if (f && glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull) == GL_WAIT_FAILED) f = 0;
    pthread_mutex_unlock(&g->lock);
}

/* ---- GPU reset detection (EGL/GL robustness) ----
 * Returns 0 when fine, else the GL reset status of the CURRENT context (GL_GUILTY_CONTEXT_RESET 0x8253, INNOCENT 0x8254, UNKNOWN 0x8255).
 * Cheap: at most one glGetGraphicsResetStatus per `min_interval_ms` per context.  SNOWBRIDGE_TEST_FAKE_RESET=<n> makes the n-th
 * poll report GUILTY (test hook; nothing is touched on the GPU). */
unsigned SBCGLResetStatus(unsigned min_interval_ms)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return 0;
    struct sb_ctx *c = SB_CTX(cur);
    if (c->reset_status) return c->reset_status;                           /* sticky */
    static int fake = -1; static int polls;
    if (fake < 0) { const char *e = getenv("SNOWBRIDGE_TEST_FAKE_RESET"); fake = e ? atoi(e) : 0; }
    if (fake > 0 && ++polls == fake) { c->reset_status = 0x8253; return c->reset_status; }
    /* clock_gettime was 22% of the executor thread on Xonotic (tens of thousands of reply commands per second): only look at the clock on every
     * 64th call; a reset is then noticed within 64 commands or 64 * (time between commands), which is far below any meaningful latency. */
    if ((++c->reset_calls & 63) != 1) return 0;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    uint64_t now = (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
    if (c->reset_polled && now - c->reset_polled < min_interval_ms) return 0;
    c->reset_polled = now ? now : 1;
    typedef unsigned (*fn)(void); static fn f; static int looked;
    if (!looked) { looked = 1; f = (fn)eglGetProcAddress("glGetGraphicsResetStatus"); if (!f) f = (fn)eglGetProcAddress("glGetGraphicsResetStatusARB");
                   if (!f) f = (fn)eglGetProcAddress("glGetGraphicsResetStatusKHR"); }
    if (!f) return 0;
    unsigned st = f(); if (st) c->reset_status = st;
    return st;
}
