/* Host-side PassthroughOpenCL executor.
 * Included by passthrough-opengl-host.c and executed in-process inside the host library.
 *
 * Originally written for macOS (Apple's OpenCL.framework, CGL share groups). This copy is the
 * SnowBridge Linux port: it speaks to the host through the OpenCL ICD loader (libOpenCL),
 * exposes ONE Apple-style platform to the guest backed by the host GPU device(s) of a single
 * host platform, and treats every byte of a request as untrusted guest input.
 *
 * Environment (read once per process):
 *   SNOWBRIDGE_CL_DISABLE=1       advertise no devices (guest falls back to its stock CPU OpenCL)
 *   SNOWBRIDGE_CL_PLATFORM=<n|s>  host platform by index or case-insensitive name substring
 *   SNOWBRIDGE_CL_DEVICE=<n|s>    host GPU device (index within the platform, or name substring)
 *   SNOWBRIDGE_CL_UNSAFE_BINARY_ARGS=1  see VIMCLClassifyArg
 * Build with -DSNOWBRIDGE_CL_STANDALONE for tests/host-cl (supplies DGMessage/DGTransfer). */
#include <OpenCL/opencl.h>
#include <OpenCL/cl_gl_ext.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <pthread.h>
#include <time.h>
#include "../PassthroughOpenCL/passthrough-opencl-wire.h"
_Static_assert(sizeof(struct VIMCLHelloHeader) == sizeof(struct DGMessage),
               "VIMCLHelloHeader must match DGMessage layout");

#define VIM_CL_MAX_INFO_BYTES (16u * 1024u * 1024u) /* cap on any host-originated info payload */
#define VIM_CL_MAX_OBJECTS    (1u << 20)            /* per stream */
#define VIM_CL_MAX_DEVICES    8
#define VIM_CL_BIN_MAC_BYTES  8u                    /* tag appended to every program binary */

/* ---- GL sharing hook -------------------------------------------------------------------
 * The GL executor registers its share group objects (VIMCLRegisterShareGroup) and returns the
 * token to the guest. To build a cl_khr_gl_sharing context we must turn the object back into
 * the EGLDisplay/EGLContext of that share group. The executor provides this (weak: if absent,
 * cl_APPLE_gl_sharing is not advertised and GL-sharing contexts fail with
 * CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR). Returns 0 on success. */
extern int SnowBridgeCLResolveGLShareGroup(CGLShareGroupObj sg, void **egl_display,
                                           void **egl_context) __attribute__((weak));
/* sg == NULL: probe request (see VIMCLGLSharingAvailable). */

static pthread_mutex_t vim_cl_gl_sg_lock = PTHREAD_MUTEX_INITIALIZER;
struct VIMCLGLShareEntry {
    uint64_t token;
    CGLShareGroupObj sharegroup;
    uint32_t refs;
};
static struct VIMCLGLShareEntry *vim_cl_gl_sgs = NULL;
static size_t vim_cl_gl_sg_count = 0, vim_cl_gl_sg_cap = 0;
static uint64_t vim_cl_gl_sg_next = 1;

static uint64_t VIMCLRegisterShareGroup(CGLShareGroupObj sg)
{
    if (!sg) return 0;
    pthread_mutex_lock(&vim_cl_gl_sg_lock);
    for (size_t i = 0; i < vim_cl_gl_sg_count; ++i) {
        if (vim_cl_gl_sgs[i].sharegroup == sg) {
            vim_cl_gl_sgs[i].refs++;
            uint64_t tok = vim_cl_gl_sgs[i].token;
            pthread_mutex_unlock(&vim_cl_gl_sg_lock);
            return tok;
        }
    }
    if (vim_cl_gl_sg_count == vim_cl_gl_sg_cap) {
        size_t ncap = vim_cl_gl_sg_cap ? vim_cl_gl_sg_cap * 2 : 16;
        struct VIMCLGLShareEntry *p = realloc(vim_cl_gl_sgs, ncap * sizeof(*p));
        if (!p) { pthread_mutex_unlock(&vim_cl_gl_sg_lock); return 0; }
        vim_cl_gl_sgs = p; vim_cl_gl_sg_cap = ncap;
    }
    uint64_t tok = vim_cl_gl_sg_next++;
    vim_cl_gl_sgs[vim_cl_gl_sg_count++] = (struct VIMCLGLShareEntry){ tok, sg, 1 };
    pthread_mutex_unlock(&vim_cl_gl_sg_lock);
    return tok;
}

static void VIMCLUnregisterShareGroup(CGLShareGroupObj sg)
{
    if (!sg) return;
    pthread_mutex_lock(&vim_cl_gl_sg_lock);
    for (size_t i = 0; i < vim_cl_gl_sg_count; ++i) {
        if (vim_cl_gl_sgs[i].sharegroup == sg) {
            if (--vim_cl_gl_sgs[i].refs == 0) {
                vim_cl_gl_sgs[i] = vim_cl_gl_sgs[--vim_cl_gl_sg_count];
            }
            break;
        }
    }
    pthread_mutex_unlock(&vim_cl_gl_sg_lock);
}

static CGLShareGroupObj VIMCLLookupShareGroup(uint64_t token)
{
    if (!token) return NULL;
    pthread_mutex_lock(&vim_cl_gl_sg_lock);
    CGLShareGroupObj sg = NULL;
    for (size_t i = 0; i < vim_cl_gl_sg_count; ++i) {
        if (vim_cl_gl_sgs[i].token == token) { sg = vim_cl_gl_sgs[i].sharegroup; break; }
    }
    pthread_mutex_unlock(&vim_cl_gl_sg_lock);
    return sg;
}

/* ---- Host platform / device selection (once per process) ------------------------------- */
static struct {
    cl_platform_id platform;
    cl_device_id devs[VIM_CL_MAX_DEVICES];
    cl_uint count;
    int gl_sharing;                       /* 0 unknown/no, 1 probed OK (see VIMCLGLSharingAvailable) */
    int gl_sharing_final;                 /* the probe gave a definitive answer */
    int gl_dev_has_ext;                   /* host device lists cl_khr_gl_sharing */
    pthread_mutex_t gl_lock;
    clGetGLContextInfoKHR_fn get_gl_ctx_info;
    uint8_t mac_key[16];
} vim_cl_host;
static pthread_once_t vim_cl_host_once = PTHREAD_ONCE_INIT;

static char *VIMCLDevStr(cl_device_id d, cl_device_info p)
{
    size_t n = 0;
    if (clGetDeviceInfo(d, p, 0, NULL, &n) != CL_SUCCESS || n == 0 || n > 65536) return NULL;
    char *s = calloc(1, n + 1);
    if (s && clGetDeviceInfo(d, p, n, s, NULL) != CL_SUCCESS) { free(s); return NULL; }
    return s;
}
static char *VIMCLPlatStr(cl_platform_id pl, cl_platform_info p)
{
    size_t n = 0;
    if (clGetPlatformInfo(pl, p, 0, NULL, &n) != CL_SUCCESS || n == 0 || n > 65536) return NULL;
    char *s = calloc(1, n + 1);
    if (s && clGetPlatformInfo(pl, p, n, s, NULL) != CL_SUCCESS) { free(s); return NULL; }
    return s;
}
static int VIMCLHasToken(const char *list, const char *tok)
{
    size_t tl = strlen(tok);
    for (const char *p = list; p && *p;) {
        while (*p == ' ') p++;
        const char *e = p;
        while (*e && *e != ' ') e++;
        if ((size_t)(e - p) == tl && !memcmp(p, tok, tl)) return 1;
        p = e;
    }
    return 0;
}
static int VIMCLDeviceIs12(cl_device_id d)
{
    char *v = VIMCLDevStr(d, CL_DEVICE_VERSION); /* "OpenCL <maj>.<min> ..." */
    int ok = 0, maj = 0, min = 0;
    if (v && sscanf(v, "OpenCL %d.%d", &maj, &min) == 2) ok = (maj > 1 || (maj == 1 && min >= 2));
    free(v);
    return ok;
}
static int VIMCLEnvIsIndex(const char *e, unsigned long *out)
{
    char *end = NULL;
    if (!e || !*e) return 0;
    *out = strtoul(e, &end, 10);
    return *end == 0;
}
static int VIMCLContainsNoCase(const char *hay, const char *needle)
{
    return hay && needle && *needle && strcasestr(hay, needle) != NULL;
}

static void VIMCLSelectHost(void)
{
    memset(&vim_cl_host, 0, sizeof(vim_cl_host));
    FILE *rf = fopen("/dev/urandom", "rb");
    if (!rf || fread(vim_cl_host.mac_key, 1, sizeof(vim_cl_host.mac_key), rf) != sizeof(vim_cl_host.mac_key)) {
        /* No entropy: refuse to serve binaries rather than use a guessable key. */
        memset(vim_cl_host.mac_key, 0, sizeof(vim_cl_host.mac_key));
        if (rf) fclose(rf);
        fprintf(stderr, "snowbridge-cl: no entropy for binary MAC key; OpenCL disabled\n");
        return;
    }
    fclose(rf);
    const char *dis = getenv("SNOWBRIDGE_CL_DISABLE");
    if (dis && !strcmp(dis, "1")) { fprintf(stderr, "snowbridge-cl: disabled by environment\n"); return; }

    cl_uint np = 0;
    if (clGetPlatformIDs(0, NULL, &np) != CL_SUCCESS || np == 0) {
        fprintf(stderr, "snowbridge-cl: no OpenCL platform found by the ICD loader\n");
        return;
    }
    if (np > 16) np = 16;
    cl_platform_id plats[16];
    if (clGetPlatformIDs(np, plats, &np) != CL_SUCCESS) return;

    const char *penv = getenv("SNOWBRIDGE_CL_PLATFORM");
    const char *denv = getenv("SNOWBRIDGE_CL_DEVICE");
    unsigned long pidx = 0, didx = 0;
    int penv_idx = VIMCLEnvIsIndex(penv, &pidx), denv_idx = VIMCLEnvIsIndex(denv, &didx);

    int best_score = -1;
    for (cl_uint pi = 0; pi < np; ++pi) {
        if (penv && *penv) {
            if (penv_idx) { if (pi != pidx) continue; }
            else {
                char *n = VIMCLPlatStr(plats[pi], CL_PLATFORM_NAME);
                char *v = VIMCLPlatStr(plats[pi], CL_PLATFORM_VENDOR);
                int m = VIMCLContainsNoCase(n, penv) || VIMCLContainsNoCase(v, penv);
                free(n); free(v);
                if (!m) continue;
            }
        }
        cl_uint nd = 0;
        if (clGetDeviceIDs(plats[pi], CL_DEVICE_TYPE_GPU, 0, NULL, &nd) != CL_SUCCESS || nd == 0) continue;
        if (nd > 16) nd = 16;
        cl_device_id all[16];
        if (clGetDeviceIDs(plats[pi], CL_DEVICE_TYPE_GPU, nd, all, &nd) != CL_SUCCESS) continue;
        cl_device_id pick[VIM_CL_MAX_DEVICES];
        cl_uint npick = 0;
        int discrete = 0;
        for (cl_uint di = 0; di < nd && npick < VIM_CL_MAX_DEVICES; ++di) {
            cl_bool avail = CL_FALSE, comp = CL_FALSE;
            clGetDeviceInfo(all[di], CL_DEVICE_AVAILABLE, sizeof(avail), &avail, NULL);
            clGetDeviceInfo(all[di], CL_DEVICE_COMPILER_AVAILABLE, sizeof(comp), &comp, NULL);
            if (!avail || !comp || !VIMCLDeviceIs12(all[di])) continue;
            if (denv && *denv) {
                if (denv_idx) { if (di != didx) continue; }
                else {
                    char *dn = VIMCLDevStr(all[di], CL_DEVICE_NAME);
                    int m = VIMCLContainsNoCase(dn, denv);
                    free(dn);
                    if (!m) continue;
                }
            }
            cl_bool uni = CL_TRUE;
            clGetDeviceInfo(all[di], CL_DEVICE_HOST_UNIFIED_MEMORY, sizeof(uni), &uni, NULL);
            if (!uni) discrete = 1;
            pick[npick++] = all[di];
        }
        if (!npick) continue;
        /* Prefer a platform with a discrete GPU, then the first one that works. */
        int score = 1 + discrete;
        if (score > best_score) {
            best_score = score;
            vim_cl_host.platform = plats[pi];
            vim_cl_host.count = npick;
            memcpy(vim_cl_host.devs, pick, npick * sizeof(pick[0]));
        }
    }
    if (!vim_cl_host.count) {
        fprintf(stderr, "snowbridge-cl: no usable OpenCL >= 1.2 GPU device (platform filter '%s', device filter '%s')\n",
                penv ? penv : "", denv ? denv : "");
        return;
    }
    pthread_mutex_init(&vim_cl_host.gl_lock, NULL);
    vim_cl_host.get_gl_ctx_info = (clGetGLContextInfoKHR_fn)clGetExtensionFunctionAddressForPlatform(
        vim_cl_host.platform, "clGetGLContextInfoKHR");
    char *pn = VIMCLPlatStr(vim_cl_host.platform, CL_PLATFORM_NAME);
    for (cl_uint i = 0; i < vim_cl_host.count; ++i) {
        char *dn = VIMCLDevStr(vim_cl_host.devs[i], CL_DEVICE_NAME);
        char *ex = VIMCLDevStr(vim_cl_host.devs[i], CL_DEVICE_EXTENSIONS);
        if (i == 0 && ex && VIMCLHasToken(ex, "cl_khr_gl_sharing")) vim_cl_host.gl_dev_has_ext = 1;
        fprintf(stderr, "snowbridge-cl: host platform '%s' device[%u] '%s'\n",
                pn ? pn : "?", i, dn ? dn : "?");
        free(dn); free(ex);
    }
    free(pn);
}

/* cl_APPLE_gl_sharing is advertised only if the host driver really builds a cl_khr_gl_sharing
 * context from the EGL display/context the GL executor works with. NVIDIA's OpenCL, for one,
 * lists cl_khr_gl_sharing but only accepts GLX, so it fails this probe. The probe asks the
 * resolver for a live context with sg == NULL ("any context on the GL device you use for the
 * guest"); if none exists yet the answer stays open and is asked again on the next query. */
static int VIMCLGLSharingAvailable(void)
{
    if (!vim_cl_host.gl_dev_has_ext || !vim_cl_host.get_gl_ctx_info || !SnowBridgeCLResolveGLShareGroup) return 0;
    pthread_mutex_lock(&vim_cl_host.gl_lock);
    if (!vim_cl_host.gl_sharing_final) {
        cl_context_properties props[8];
        void *dpy = NULL, *ctx = NULL;
        if (SnowBridgeCLResolveGLShareGroup(NULL, &dpy, &ctx) == 0 && dpy && ctx) {
            props[0] = CL_CONTEXT_PLATFORM;  props[1] = (cl_context_properties)vim_cl_host.platform;
            props[2] = CL_GL_CONTEXT_KHR;    props[3] = (cl_context_properties)ctx;
            props[4] = CL_EGL_DISPLAY_KHR;   props[5] = (cl_context_properties)dpy;
            props[6] = 0; props[7] = 0;
            cl_device_id gd[VIM_CL_MAX_DEVICES * 2];
            size_t gb = 0;
            cl_int e = vim_cl_host.get_gl_ctx_info(props, CL_DEVICES_FOR_GL_CONTEXT_KHR, sizeof(gd), gd, &gb);
            int ok = 0;
            if (e == CL_SUCCESS && gb >= sizeof(gd[0])) {
                cl_context c = clCreateContext(props, 1, &gd[0], NULL, NULL, &e);
                if (c) { ok = 1; clReleaseContext(c); }
            }
            vim_cl_host.gl_sharing = ok;
            vim_cl_host.gl_sharing_final = 1;
            fprintf(stderr, "snowbridge-cl: cl_APPLE_gl_sharing %s (host cl_khr_gl_sharing over EGL probe: %s, err %d)\n",
                    ok ? "advertised" : "NOT advertised", ok ? "ok" : "failed", (int)e);
        }
    }
    int r = vim_cl_host.gl_sharing;
    pthread_mutex_unlock(&vim_cl_host.gl_lock);
    return r;
}

static int VIMCLIsRootDevice(cl_device_id d)
{
    for (cl_uint i = 0; i < vim_cl_host.count; ++i)
        if (vim_cl_host.devs[i] == d) return 1;
    return 0;
}

/* ---- SipHash-2-4 (program binary authentication) ---------------------------------------
 * Guests may only hand back binaries this host produced: the driver's binary loader is a
 * large attack surface that must not parse arbitrary guest bytes. */
static uint64_t VIMCLSipHash24(const uint8_t key[16], const uint8_t *m, size_t n)
{
#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND do { v0 += v1; v1 = ROTL(v1, 13); v1 ^= v0; v0 = ROTL(v0, 32); \
    v2 += v3; v3 = ROTL(v3, 16); v3 ^= v2; v0 += v3; v3 = ROTL(v3, 21); v3 ^= v0; \
    v2 += v1; v1 = ROTL(v1, 17); v1 ^= v2; v2 = ROTL(v2, 32); } while (0)
    uint64_t k0, k1;
    memcpy(&k0, key, 8); memcpy(&k1, key + 8, 8);
    uint64_t v0 = k0 ^ UINT64_C(0x736f6d6570736575), v1 = k1 ^ UINT64_C(0x646f72616e646f6d);
    uint64_t v2 = k0 ^ UINT64_C(0x6c7967656e657261), v3 = k1 ^ UINT64_C(0x7465646279746573);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w; memcpy(&w, m + i, 8);
        v3 ^= w; SIPROUND; SIPROUND; v0 ^= w;
    }
    uint64_t b = (uint64_t)n << 56;
    for (size_t j = 0; i + j < n; ++j) b |= (uint64_t)m[i + j] << (8 * j);
    v3 ^= b; SIPROUND; SIPROUND; v0 ^= b;
    v2 ^= 0xff; SIPROUND; SIPROUND; SIPROUND; SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
#undef SIPROUND
#undef ROTL
}

/* ---- Per-stream object table: opaque uint64 ids -> host cl_* handles (open addressing) --- */
enum VIMCLHostKind {
    VIM_CL_HK_NONE = 0,
    VIM_CL_HK_DEVICE,
    VIM_CL_HK_CONTEXT,
    VIM_CL_HK_QUEUE,
    VIM_CL_HK_MEM,
    VIM_CL_HK_SAMPLER,
    VIM_CL_HK_PROGRAM,
    VIM_CL_HK_KERNEL,
    VIM_CL_HK_EVENT,
};

struct VIMCLHostSlot {
    uint64_t id;               /* 0 = empty, UINT64_MAX = tombstone */
    enum VIMCLHostKind kind;
    void *ptr;
};
#define VIM_CL_TOMB UINT64_MAX

/* Kernel slots carry a lazily filled argument classification (see VIMCLClassifyArg). */
struct VIMCLKernel {
    cl_kernel k;
    cl_uint nargs;
    uint8_t *cls;              /* nargs entries, 0xff = not yet queried */
};

struct VIMCLHostState {
    uint32_t guest_ptr_size;
    uint64_t next_id;
    struct VIMCLHostSlot *slots;
    size_t cap, used, live;    /* cap is a power of two */
    uint64_t root_id[VIM_CL_MAX_DEVICES];
};

static size_t VIMCLHash(uint64_t id) { return (size_t)((id * UINT64_C(0x9E3779B97F4A7C15)) >> 20); }

static int VIMCLTableGrow(struct VIMCLHostState *st)
{
    size_t ncap = st->cap ? st->cap : 64;
    while (st->live * 2 + 2 > ncap) ncap *= 2;
    if (ncap == st->cap && st->used * 4 < ncap * 3) return 0;
    struct VIMCLHostSlot *n = calloc(ncap, sizeof(*n));
    if (!n) return -1;
    for (size_t i = 0; i < st->cap; ++i) {
        struct VIMCLHostSlot *s = &st->slots[i];
        if (s->id == 0 || s->id == VIM_CL_TOMB) continue;
        size_t h = VIMCLHash(s->id) & (ncap - 1);
        while (n[h].id) h = (h + 1) & (ncap - 1);
        n[h] = *s;
    }
    free(st->slots);
    st->slots = n; st->cap = ncap; st->used = st->live;
    return 0;
}

/* Ids with this bit mark GL-shared contexts and memory objects created from GL objects. Some
 * drivers (NVIDIA) crash when GL-interop entry points get an ordinary object, so the executor
 * must never forward such calls. */
#define VIM_CL_GL_ID (UINT64_C(1) << 63)

static uint64_t VIMCLSlotAddFlag(struct VIMCLHostState *st, enum VIMCLHostKind kind, void *ptr, uint64_t idbits)
{
    if (!ptr || st->live >= VIM_CL_MAX_OBJECTS) return 0;
    if (st->used * 4 >= st->cap * 3 || !st->cap) { if (VIMCLTableGrow(st)) return 0; }
    uint64_t id = st->next_id++ | idbits;
    size_t h = VIMCLHash(id) & (st->cap - 1);
    while (st->slots[h].id && st->slots[h].id != VIM_CL_TOMB) h = (h + 1) & (st->cap - 1);
    if (!st->slots[h].id) st->used++;
    st->slots[h] = (struct VIMCLHostSlot){ id, kind, ptr };
    st->live++;
    return id;
}
static uint64_t VIMCLSlotAdd(struct VIMCLHostState *st, enum VIMCLHostKind kind, void *ptr)
{
    return VIMCLSlotAddFlag(st, kind, ptr, 0);
}
static int VIMCLIsGLId(uint64_t id) { return id != VIM_CL_TOMB && (id & VIM_CL_GL_ID) != 0; }

static struct VIMCLHostSlot *VIMCLSlotFind(struct VIMCLHostState *st, enum VIMCLHostKind kind, uint64_t id)
{
    if (!id || id == VIM_CL_TOMB || !st->cap) return NULL;
    size_t h = VIMCLHash(id) & (st->cap - 1);
    for (size_t n = 0; n < st->cap && st->slots[h].id; ++n, h = (h + 1) & (st->cap - 1)) {
        if (st->slots[h].id == id) return st->slots[h].kind == kind ? &st->slots[h] : NULL;
    }
    return NULL;
}

static void *VIMCLSlotGet(struct VIMCLHostState *st, enum VIMCLHostKind kind, uint64_t id)
{
    struct VIMCLHostSlot *s = VIMCLSlotFind(st, kind, id);
    return s ? s->ptr : NULL;
}

static void *VIMCLSlotTake(struct VIMCLHostState *st, enum VIMCLHostKind kind, uint64_t id)
{
    struct VIMCLHostSlot *s = VIMCLSlotFind(st, kind, id);
    if (!s) return NULL;
    void *p = s->ptr;
    s->id = VIM_CL_TOMB; s->ptr = NULL; s->kind = VIM_CL_HK_NONE;
    st->live--;
    return p;
}

static uint64_t VIMCLKernelAdd(struct VIMCLHostState *st, cl_kernel k)
{
    struct VIMCLKernel *w = calloc(1, sizeof(*w));
    if (!w) { clReleaseKernel(k); return 0; }
    w->k = k;
    if (clGetKernelInfo(k, CL_KERNEL_NUM_ARGS, sizeof(w->nargs), &w->nargs, NULL) != CL_SUCCESS) w->nargs = 0;
    if (w->nargs > 4096) w->nargs = 4096;
    w->cls = malloc(w->nargs ? w->nargs : 1);
    if (!w->cls) { free(w); clReleaseKernel(k); return 0; }
    memset(w->cls, 0xff, w->nargs ? w->nargs : 1);
    uint64_t id = VIMCLSlotAdd(st, VIM_CL_HK_KERNEL, w);
    if (!id) { free(w->cls); free(w); clReleaseKernel(k); }
    return id;
}
static struct VIMCLKernel *VIMCLKernelWrap(struct VIMCLHostState *st, uint64_t id)
{
    return (struct VIMCLKernel *)VIMCLSlotGet(st, VIM_CL_HK_KERNEL, id);
}
static cl_kernel VIMCLKernelGet(struct VIMCLHostState *st, uint64_t id)
{
    struct VIMCLKernel *w = VIMCLKernelWrap(st, id);
    return w ? w->k : NULL;
}

static void VIMCLHostCleanup(struct VIMCLHostState *st)
{
    /* Drain queues first, then release in dependency order:
     * events -> kernels -> programs -> samplers -> mems -> queues -> contexts -> sub-devices */
    for (size_t i = 0; i < st->cap; ++i)
        if (st->slots[i].id && st->slots[i].id != VIM_CL_TOMB && st->slots[i].kind == VIM_CL_HK_QUEUE)
            clFinish((cl_command_queue)st->slots[i].ptr);
    const enum VIMCLHostKind order[] = {
        VIM_CL_HK_EVENT, VIM_CL_HK_KERNEL, VIM_CL_HK_PROGRAM,
        VIM_CL_HK_SAMPLER, VIM_CL_HK_MEM, VIM_CL_HK_QUEUE,
        VIM_CL_HK_CONTEXT, VIM_CL_HK_DEVICE
    };
    for (size_t k = 0; k < sizeof(order)/sizeof(order[0]); ++k) {
        for (size_t i = 0; i < st->cap; ++i) {
            struct VIMCLHostSlot *s = &st->slots[i];
            if (!s->id || s->id == VIM_CL_TOMB || s->kind != order[k] || !s->ptr) continue;
            switch (order[k]) {
            case VIM_CL_HK_EVENT: clReleaseEvent((cl_event)s->ptr); break;
            case VIM_CL_HK_KERNEL: {
                struct VIMCLKernel *w = s->ptr;
                clReleaseKernel(w->k); free(w->cls); free(w);
                break;
            }
            case VIM_CL_HK_PROGRAM: clReleaseProgram((cl_program)s->ptr); break;
            case VIM_CL_HK_SAMPLER: clReleaseSampler((cl_sampler)s->ptr); break;
            case VIM_CL_HK_MEM: clReleaseMemObject((cl_mem)s->ptr); break;
            case VIM_CL_HK_QUEUE: clReleaseCommandQueue((cl_command_queue)s->ptr); break;
            case VIM_CL_HK_CONTEXT: clReleaseContext((cl_context)s->ptr); break;
            case VIM_CL_HK_DEVICE:
                if (!VIMCLIsRootDevice((cl_device_id)s->ptr)) clReleaseDevice((cl_device_id)s->ptr);
                break;
            default: break;
            }
            s->ptr = NULL;
        }
    }
    free(st->slots);
    st->slots = NULL;
    st->cap = st->used = st->live = 0;
}

static int VIMCLReadWaitList(struct VIMCLHostState *st, const uint64_t *ids, uint32_t n,
                             cl_event *out_events, uint32_t cap)
{
    if (n > cap) return -1;
    for (uint32_t i = 0; i < n; ++i) {
        out_events[i] = (cl_event)VIMCLSlotGet(st, VIM_CL_HK_EVENT, ids[i]);
        if (!out_events[i]) return -1;
    }
    return 0;
}

/* Bytes per image element (OpenCL 1.2 table). Unknown types are over-estimated (4 channels *
 * 4 bytes) so that a bogus format can only make a size check stricter, never looser. */
static size_t VIMCLImageElementBytes(const cl_image_format *fmt)
{
    size_t ch = 4, dt = 4;
    switch (fmt->image_channel_order) {
    case CL_R: case CL_A: case CL_INTENSITY: case CL_LUMINANCE: case CL_DEPTH: ch = 1; break;
    case CL_RG: case CL_RA: case CL_Rx: ch = 2; break;
    case CL_RGB: case CL_RGx: ch = 3; break;
    case CL_RGBA: case CL_BGRA: case CL_ARGB: case CL_RGBx: ch = 4; break;
    default: ch = 4; break;
    }
    switch (fmt->image_channel_data_type) {
    case CL_SNORM_INT8: case CL_UNORM_INT8: case CL_SIGNED_INT8: case CL_UNSIGNED_INT8: dt = 1; break;
    case CL_SNORM_INT16: case CL_UNORM_INT16: case CL_SIGNED_INT16: case CL_UNSIGNED_INT16:
    case CL_HALF_FLOAT: dt = 2; break;
    case CL_UNORM_SHORT_565: case CL_UNORM_SHORT_555: return 2;
    case CL_UNORM_INT_101010: case CL_UNORM_INT24: return 4;
    case CL_SIGNED_INT32: case CL_UNSIGNED_INT32: case CL_FLOAT: dt = 4; break;
    default: return 16;
    }
    return ch * dt;
}

/* size_t arithmetic with overflow detection; returns nonzero on overflow. */
static int VIMCLMul(size_t a, size_t b, size_t *out) { return __builtin_mul_overflow(a, b, out); }
static int VIMCLAdd(size_t a, size_t b, size_t *out) { return __builtin_add_overflow(a, b, out); }

/* Bytes a host-memory image transfer occupies for the given region/pitches and image type.
 * pitches of 0 mean tightly packed. Returns 0 on success. */
static int VIMCLImageSpan(cl_mem_object_type type, size_t elem, const size_t reg[3],
                          size_t row_pitch, size_t slice_pitch, size_t *total)
{
    size_t row = 0;
    if (VIMCLMul(reg[0], elem, &row)) return -1;
    size_t rp = row_pitch ? row_pitch : row;
    size_t images = 1, rows = 1, sp;
    switch (type) {
    case CL_MEM_OBJECT_IMAGE1D: case CL_MEM_OBJECT_IMAGE1D_BUFFER:
        *total = row; return 0;
    case CL_MEM_OBJECT_IMAGE1D_ARRAY:
        images = reg[1]; sp = slice_pitch ? slice_pitch : row; break;
    case CL_MEM_OBJECT_IMAGE2D:
        rows = reg[1]; sp = 0; break;
    case CL_MEM_OBJECT_IMAGE2D_ARRAY: case CL_MEM_OBJECT_IMAGE3D:
        rows = reg[1]; images = reg[2];
        if (VIMCLMul(rp, rows, &sp)) return -1;
        if (slice_pitch) sp = slice_pitch;
        break;
    default: return -1;
    }
    if (!images || !rows) { *total = 0; return 0; }
    size_t t = 0, a = 0, b = 0;
    if (type == CL_MEM_OBJECT_IMAGE1D_ARRAY) {
        if (VIMCLMul(images - 1, sp, &a) || VIMCLAdd(a, row, &t)) return -1;
    } else {
        if (VIMCLMul(images - 1, sp, &a) || VIMCLMul(rows - 1, rp, &b) ||
            VIMCLAdd(a, b, &a) || VIMCLAdd(a, row, &t)) return -1;
    }
    *total = t;
    return 0;
}

/* ---- Build option / source screening ---------------------------------------------------
 * The guest must not make the host compiler read host files (#include, -I) nor select
 * compiler modes this executor does not advertise. Options are validated against an allow list;
 * a few Apple-only options that mean nothing to other compilers are dropped. On success *out is a
 * malloc'ed string that always contains -cl-kernel-arg-info (needed by VIMCLClassifyArg). */
static int VIMCLScreenOptions(const char *in, size_t len, char **out)
{
    static const char *const allow[] = {
        "-cl-single-precision-constant", "-cl-denorms-are-zero", "-cl-opt-disable", "-cl-mad-enable",
        "-cl-no-signed-zeros", "-cl-unsafe-math-optimizations", "-cl-finite-math-only",
        "-cl-fast-relaxed-math", "-cl-strict-aliasing", "-cl-kernel-arg-info", "-w", "-Werror",
        "-create-library", "-enable-link-options", "-cl-uniform-work-group-size", NULL };
    static const char *const drop[] = {
        "-g", "-cl-auto-vectorize-enable", "-cl-auto-vectorize-disable", "-cl-nv-verbose", NULL };
    size_t cap = len + 64;
    char *res = calloc(1, cap);
    if (!res) return CL_OUT_OF_HOST_MEMORY;
    size_t rl = 0;
    int have_arginfo = 0;
    size_t i = 0;
    while (i < len) {
        while (i < len && (in[i] == ' ' || in[i] == '\t' || in[i] == '\n' || in[i] == '\r')) i++;
        if (i >= len || in[i] == 0) break;
        size_t s = i;
        int q = 0;
        while (i < len && in[i] && (q || !(in[i] == ' ' || in[i] == '\t' || in[i] == '\n' || in[i] == '\r'))) {
            if (in[i] == '"') q = !q;
            i++;
        }
        size_t tl = i - s;
        const char *t = in + s;
        int ok = 0, keep = 1;
        for (int a = 0; allow[a]; ++a)
            if (strlen(allow[a]) == tl && !memcmp(t, allow[a], tl)) { ok = 1; if (a == 9) have_arginfo = 1; }
        for (int a = 0; drop[a]; ++a)
            if (strlen(drop[a]) == tl && !memcmp(t, drop[a], tl)) { ok = 1; keep = 0; }
        if (!ok && tl >= 2 && t[0] == '-' && t[1] == 'D') {
            /* -DNAME[=value] or -D NAME[=value]; the macro body cannot start a directive. */
            if (tl == 2) {
                /* separate form: join with the next token */
                while (i < len && (in[i] == ' ' || in[i] == '\t')) i++;
                size_t s2 = i;
                while (i < len && in[i] && !(in[i] == ' ' || in[i] == '\t')) i++;
                if (i == s2) { free(res); return CL_INVALID_BUILD_OPTIONS; }
                tl = i - s;
            }
            ok = 1;
        }
        if (!ok && tl > 8 && !strncmp(t, "-cl-std=", 8)) {
            ok = (tl == 13 && !strncmp(t + 8, "CL1.", 4) && (t[12] == '0' || t[12] == '1' || t[12] == '2'));
        }
        if (!ok) { free(res); return CL_INVALID_BUILD_OPTIONS; }
        if (keep) {
            if (rl + tl + 2 > cap) { free(res); return CL_INVALID_BUILD_OPTIONS; }
            if (rl) res[rl++] = ' ';
            memcpy(res + rl, t, tl); rl += tl;
        }
    }
    if (!have_arginfo) {
        const char *ai = "-cl-kernel-arg-info";
        if (rl + strlen(ai) + 2 > cap) { free(res); return CL_INVALID_BUILD_OPTIONS; }
        if (rl) res[rl++] = ' ';
        memcpy(res + rl, ai, strlen(ai)); rl += strlen(ai);
    }
    res[rl] = 0;
    *out = res;
    return CL_SUCCESS;
}

/* Reject preprocessor includes (and imports) in guest source, except `#include "name"` where name
 * is exactly one of the embedded header names passed to clCompileProgram. Handles '#', '%:' and
 * '??=' hashes and line splices between '#' and the keyword. Returns 1 if the source is refused. */
static int VIMCLSourceHasIncludes(const char *src, size_t n, const char *const *names, uint32_t nnames)
{
    for (size_t i = 0; i < n; ++i) {
        size_t j;
        if (src[i] == '#') j = i + 1;
        else if (src[i] == '%' && i + 1 < n && src[i + 1] == ':') j = i + 2;
        else if (src[i] == '?' && i + 2 < n && src[i + 1] == '?' && src[i + 2] == '=') j = i + 3;
        else continue;
        while (j < n) {
            if (src[j] == ' ' || src[j] == '\t') j++;
            else if (src[j] == '\\' && j + 1 < n && (src[j + 1] == '\n' || src[j + 1] == '\r')) j += 2;
            else break;
        }
        static const char *const kw[] = { "include_next", "include", "import", NULL };
        for (int k = 0; kw[k]; ++k) {
            size_t kl = strlen(kw[k]);
            if (j + kl > n || memcmp(src + j, kw[k], kl)) continue;
            if (k != 1 || !nnames) return 1; /* include_next / import, or no headers supplied */
            size_t p = j + kl;
            while (p < n && (src[p] == ' ' || src[p] == '\t')) p++;
            if (p >= n || src[p] != '"') return 1;
            p++;
            size_t e = p;
            while (e < n && src[e] != '"' && src[e] != '\n') e++;
            if (e >= n || src[e] != '"') return 1;
            int found = 0;
            for (uint32_t h = 0; h < nnames && !found; ++h)
                found = names[h] && strlen(names[h]) == e - p && !memcmp(names[h], src + p, e - p);
            if (!found) return 1;
            break;
        }
    }
    return 0;
}

/* Fetch the program's source and apply VIMCLSourceHasIncludes. Programs without source
 * (binaries) pass. */
static int VIMCLProgramRefused(cl_program p, const char *const *names, uint32_t nnames)
{
    size_t n = 0;
    if (clGetProgramInfo(p, CL_PROGRAM_SOURCE, 0, NULL, &n) != CL_SUCCESS || n <= 1) return 0;
    if (n > VIM_CL_MAX_PAYLOAD + 1) return 1;
    char *src = malloc(n);
    if (!src) return 1;
    int r = 1;
    if (clGetProgramInfo(p, CL_PROGRAM_SOURCE, n, src, NULL) == CL_SUCCESS)
        r = VIMCLSourceHasIncludes(src, n - 1, names, nnames);
    free(src);
    return r;
}

/* Classify kernel argument idx: 1 private value, 2 mem object (buffer/image), 3 local pointer,
 * 4 sampler, 0 unknown (no -cl-kernel-arg-info: e.g. programs created from binaries).
 * Needed because clSetKernelArg(kernel, i, sizeof(void *), guest_bytes) would make the driver
 * dereference guest-chosen bytes as a cl_mem/cl_sampler. */
static int VIMCLClassifyArg(struct VIMCLKernel *w, cl_uint idx)
{
    if (idx >= w->nargs) return -1;
    if (w->cls[idx] != 0xff) return w->cls[idx];
    int c = 0;
    cl_kernel_arg_address_qualifier aq = 0;
    cl_kernel_arg_access_qualifier acq = 0;
    char tn[256] = {0};
    if (clGetKernelArgInfo(w->k, idx, CL_KERNEL_ARG_ADDRESS_QUALIFIER, sizeof(aq), &aq, NULL) == CL_SUCCESS &&
        clGetKernelArgInfo(w->k, idx, CL_KERNEL_ARG_ACCESS_QUALIFIER, sizeof(acq), &acq, NULL) == CL_SUCCESS &&
        clGetKernelArgInfo(w->k, idx, CL_KERNEL_ARG_TYPE_NAME, sizeof(tn) - 1, tn, NULL) == CL_SUCCESS) {
        if (strstr(tn, "sampler_t")) c = 4;
        else if (aq == CL_KERNEL_ARG_ADDRESS_LOCAL) c = 3;
        else if (aq == CL_KERNEL_ARG_ADDRESS_GLOBAL || aq == CL_KERNEL_ARG_ADDRESS_CONSTANT) c = 2;
        else if (acq != CL_KERNEL_ARG_ACCESS_NONE || strstr(tn, "image")) c = 2;
        else c = 1;
    }
    w->cls[idx] = (uint8_t)c;
    return c;
}

/* Which host-originated info queries return host pointers (never expose them to the guest;
 * the guest client answers these locally). */
static int VIMCLInfoLeaksPointer(enum VIMCLHostKind kind, uint32_t param)
{
    switch (kind) {
    case VIM_CL_HK_DEVICE: return param == CL_DEVICE_PLATFORM || param == CL_DEVICE_PARENT_DEVICE;
    case VIM_CL_HK_CONTEXT: return param == CL_CONTEXT_DEVICES || param == CL_CONTEXT_PROPERTIES;
    case VIM_CL_HK_QUEUE: return param == CL_QUEUE_CONTEXT || param == CL_QUEUE_DEVICE;
    case VIM_CL_HK_MEM:
        return param == CL_MEM_HOST_PTR || param == CL_MEM_CONTEXT || param == CL_MEM_ASSOCIATED_MEMOBJECT;
    case VIM_CL_HK_SAMPLER: return param == CL_SAMPLER_CONTEXT;
    case VIM_CL_HK_PROGRAM: return param == CL_PROGRAM_CONTEXT || param == CL_PROGRAM_DEVICES;
    case VIM_CL_HK_KERNEL: return param == CL_KERNEL_CONTEXT || param == CL_KERNEL_PROGRAM;
    case VIM_CL_HK_EVENT: return param == CL_EVENT_COMMAND_QUEUE || param == CL_EVENT_CONTEXT;
    default: return 0;
    }
}

/* Map the host device's extension string to what an Apple guest should see: only extensions that
 * are pure kernel-language features (no extra API entry points the wire lacks), plus
 * cl_APPLE_gl_sharing when the GL bridge exists. */
static char *VIMCLFilterExtensions(const char *host_ext)
{
    static const char *const keep[] = {
        "cl_khr_byte_addressable_store", "cl_khr_global_int32_base_atomics",
        "cl_khr_global_int32_extended_atomics", "cl_khr_local_int32_base_atomics",
        "cl_khr_local_int32_extended_atomics", "cl_khr_int64_base_atomics",
        "cl_khr_int64_extended_atomics", "cl_khr_fp64", "cl_khr_fp16", "cl_khr_3d_image_writes",
        "cl_khr_select_fprounding", "cl_khr_initialize_memory", NULL };
    size_t cap = strlen(host_ext) + 64;
    char *o = calloc(1, cap);
    if (!o) return NULL;
    for (int i = 0; keep[i]; ++i) {
        if (!VIMCLHasToken(host_ext, keep[i])) continue;
        if (*o) strcat(o, " ");
        strcat(o, keep[i]);
    }
    if (VIMCLHasToken(host_ext, "cl_khr_gl_sharing") && VIMCLGLSharingAvailable()) {
        if (*o) strcat(o, " ");
        strcat(o, "cl_APPLE_gl_sharing");
    }
    return o;
}

static int VIMCLSendResp(int fd, const struct VIMCLResp *resp, const void *payload)
{
    if (DGTransfer(fd, (void *)resp, sizeof(*resp), 1)) return -1;
    if (resp->payload_bytes && payload) {
        if (DGTransfer(fd, (void *)payload, resp->payload_bytes, 1)) return -1;
    }
    return 0;
}

/* Two-call info query into out_buf with a size cap; EXPR must use vsz/vptr/vret as its last three
 * arguments. Sets resp.status and resp.payload_bytes. */
#define VIMCL_QUERY(EXPR) do { \
    size_t vq_ = 0, vsz = 0; void *vptr = NULL; size_t *vret = &vq_; \
    cl_int e_ = (EXPR); \
    if (e_ == CL_SUCCESS && vq_ > VIM_CL_MAX_INFO_BYTES) e_ = CL_OUT_OF_RESOURCES; \
    if (e_ == CL_SUCCESS) { out_buf = calloc(1, vq_ ? vq_ : 1); if (!out_buf) e_ = CL_OUT_OF_HOST_MEMORY; } \
    if (e_ == CL_SUCCESS) { size_t vq3_ = vq_; vsz = vq_; vptr = out_buf; vret = &vq3_; e_ = (EXPR); \
        if (vq3_ < vq_) vq_ = vq3_; } \
    resp.status = e_; \
    if (e_ == CL_SUCCESS) resp.payload_bytes = (uint32_t)vq_; else { free(out_buf); out_buf = NULL; } \
} while (0)

#define VIMCL_NO_PTR_INFO(KIND, PARAM) \
    if (VIMCLInfoLeaksPointer((KIND), (uint32_t)(PARAM))) { resp.status = CL_INVALID_VALUE; break; }

/* Build the property list for a context that shares with the GL share group `sg`.
 * Returns CL_SUCCESS and fills props[7]. */
static cl_int VIMCLGLContextProps(CGLShareGroupObj sg, cl_context_properties props[8])
{
    void *dpy = NULL, *ctx = NULL;
    if (!VIMCLGLSharingAvailable() || !SnowBridgeCLResolveGLShareGroup ||
        SnowBridgeCLResolveGLShareGroup(sg, &dpy, &ctx) != 0 || !dpy || !ctx)
        return CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR;
    props[0] = CL_CONTEXT_PLATFORM;  props[1] = (cl_context_properties)vim_cl_host.platform;
    props[2] = CL_GL_CONTEXT_KHR;    props[3] = (cl_context_properties)ctx;
    props[4] = CL_EGL_DISPLAY_KHR;   props[5] = (cl_context_properties)dpy;
    props[6] = 0; props[7] = 0;
    return CL_SUCCESS;
}

/* A new memory object must not show what an earlier owner left in device memory: every guest process is the one
 * host process to the driver, so it clears nothing in between, and Apple's CL hands out zeroed memory. Objects
 * created without host data are therefore created from zeros. calloc'd pages stay untouched until the driver
 * reads them. `bytes` over the limit (or 0) is left to the driver to reject. */
static void *VIMCLZeros(cl_context ctx, size_t bytes, int *oom)
{
    cl_device_id devs[VIM_CL_MAX_DEVICES];
    size_t n = 0; cl_ulong max = 0;
    *oom = 0;
    if (!bytes || clGetContextInfo(ctx, CL_CONTEXT_DEVICES, sizeof(devs), devs, &n) != CL_SUCCESS || n < sizeof(devs[0]) ||
        clGetDeviceInfo(devs[0], CL_DEVICE_MAX_MEM_ALLOC_SIZE, sizeof(max), &max, NULL) != CL_SUCCESS || bytes > max)
        return NULL;
    void *p = calloc(1, bytes);
    if (!p) *oom = 1;
    return p;
}

static void VIMCLHostHandle(struct VIMCLHostState *st, int fd, const struct VIMCLReq *req,
                            const unsigned char *in)
{
    struct VIMCLResp resp = { .status = CL_SUCCESS, .payload_bytes = 0, .results = {0,0,0,0} };
    void *out_buf = NULL;
    cl_int err = CL_SUCCESS;
    cl_event wait_stack[64];

    /* test only: an exact, GPU-free long operation for the asynchronous-wait acceptance (tests/guest-gl/longwork.py) */
    if (req->op == VIM_CL_OP_FINISH || req->op == VIM_CL_OP_WAIT_FOR_EVENTS) {
        const char *e = getenv("SNOWBRIDGE_TEST_SLOW_CL_MS");
        long ms = e ? atol(e) : 0;
        if (ms > 0) { struct timespec d = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&d, NULL); }
    }

    switch (req->op) {
    case VIM_CL_OP_GET_DEVICES: {
        uint32_t count = vim_cl_host.count;
        uint64_t *ids = calloc(count ? count : 1, sizeof(uint64_t));
        if (!ids) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        for (uint32_t i = 0; i < count; ++i) {
            if (!st->root_id[i]) st->root_id[i] = VIMCLSlotAdd(st, VIM_CL_HK_DEVICE, vim_cl_host.devs[i]);
            ids[i] = st->root_id[i];
            if (!ids[i]) { free(ids); resp.status = CL_OUT_OF_HOST_MEMORY; goto done; }
        }
        out_buf = ids;
        resp.results[0] = count;
        resp.payload_bytes = count * sizeof(uint64_t);
        break;
    }

    case VIM_CL_OP_GET_DEVICE_INFO: {
        cl_device_id dev = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[0]);
        cl_device_info param = (cl_device_info)req->args[1];
        if (!dev) { resp.status = CL_INVALID_DEVICE; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_DEVICE, param);
        VIMCL_QUERY(clGetDeviceInfo(dev, param, vsz, vptr, vret));
        if (resp.status != CL_SUCCESS) break;
        size_t sz = resp.payload_bytes;
        /* Present the host GPU as an OpenCL 1.2 device (all that the guest wire carries) with the
         * extension set that is actually usable through it. */
        if (param == CL_DEVICE_VERSION || param == CL_DEVICE_OPENCL_C_VERSION) {
            const char *host = (const char *)out_buf;
            const char *rest = "";
            if (param == CL_DEVICE_VERSION) {
                /* "OpenCL <maj>.<min> <vendor specific>" */
                const char *p = strchr(host, ' ');
                p = p ? strchr(p + 1, ' ') : NULL;
                rest = p ? p + 1 : "";
            } else {
                /* "OpenCL C <maj>.<min> <vendor specific>" */
                const char *p = strchr(host, ' ');
                p = p ? strchr(p + 1, ' ') : NULL;
                p = p ? strchr(p + 1, ' ') : NULL;
                rest = p ? p + 1 : "";
            }
            size_t nl = strlen(rest) + 32;
            char *nv = calloc(1, nl);
            if (!nv) { resp.status = CL_OUT_OF_HOST_MEMORY; free(out_buf); out_buf = NULL; resp.payload_bytes = 0; break; }
            snprintf(nv, nl, param == CL_DEVICE_VERSION ? "OpenCL 1.2 %s" : "OpenCL C 1.2 %s", rest);
            free(out_buf); out_buf = nv; resp.payload_bytes = (uint32_t)strlen(nv) + 1;
        } else if (param == CL_DEVICE_EXTENSIONS) {
            char *nv = VIMCLFilterExtensions((const char *)out_buf);
            if (!nv) { resp.status = CL_OUT_OF_HOST_MEMORY; free(out_buf); out_buf = NULL; resp.payload_bytes = 0; break; }
            free(out_buf); out_buf = nv; resp.payload_bytes = (uint32_t)strlen(nv) + 1;
        } else if (st->guest_ptr_size == 4) {
            /* A 32-bit guest cannot address more than 32 bits worth of objects. */
            if (param == CL_DEVICE_ADDRESS_BITS && sz == sizeof(cl_uint)) {
                *(cl_uint *)out_buf = 32;
            } else if (param == CL_DEVICE_MAX_MEM_ALLOC_SIZE && sz == sizeof(cl_ulong)) {
                cl_ulong v = *(cl_ulong *)out_buf;
                if (v > 512ULL * 1024ULL * 1024ULL) *(cl_ulong *)out_buf = 512ULL * 1024ULL * 1024ULL;
            } else if (param == CL_DEVICE_GLOBAL_MEM_SIZE && sz == sizeof(cl_ulong)) {
                cl_ulong v = *(cl_ulong *)out_buf;
                if (v > 1024ULL * 1024ULL * 1024ULL) *(cl_ulong *)out_buf = 1024ULL * 1024ULL * 1024ULL;
            }
        }
        break;
    }

    case VIM_CL_OP_CREATE_SUB_DEVICES: {
        cl_device_id dev = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[0]);
        if (!dev) { resp.status = CL_INVALID_DEVICE; break; }
        uint32_t prop_count = req->payload_bytes / sizeof(uint64_t);
        if (req->payload_bytes % sizeof(uint64_t) || prop_count == 0 || prop_count > 32) {
            resp.status = CL_INVALID_VALUE; break;
        }
        cl_device_partition_property *props = calloc(prop_count + 1, sizeof(*props));
        if (!props) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        const uint64_t *raw = (const uint64_t *)in;
        for (uint32_t i = 0; i < prop_count; ++i) props[i] = (cl_device_partition_property)raw[i];
        cl_uint num = 0;
        err = clCreateSubDevices(dev, props, 0, NULL, &num);
        if (err == CL_SUCCESS && num > VIM_CL_MAX_DEVICES) err = CL_OUT_OF_RESOURCES;
        if (err == CL_SUCCESS && num > 0 && req->args[1]) {
            cl_device_id subs[VIM_CL_MAX_DEVICES];
            err = clCreateSubDevices(dev, props, num, subs, &num);
            if (err == CL_SUCCESS) {
                uint64_t *ids = calloc(num, sizeof(uint64_t));
                if (!ids) err = CL_OUT_OF_HOST_MEMORY;
                for (cl_uint i = 0; ids && i < num; ++i) ids[i] = VIMCLSlotAdd(st, VIM_CL_HK_DEVICE, subs[i]);
                out_buf = ids;
                if (ids) resp.payload_bytes = num * sizeof(uint64_t);
            }
        }
        free(props);
        resp.status = err;
        resp.results[0] = num;
        break;
    }

    case VIM_CL_OP_RELEASE_DEVICE: {
        cl_device_id dev = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[0]);
        if (!dev) { resp.status = CL_INVALID_DEVICE; break; }
        if (!VIMCLIsRootDevice(dev)) {
            VIMCLSlotTake(st, VIM_CL_HK_DEVICE, req->args[0]);
            resp.status = clReleaseDevice(dev);
        }
        break;
    }

    case VIM_CL_OP_CREATE_CONTEXT: {
        uint64_t num_devs64 = req->args[0];
        uint64_t gl_sg_token = req->args[1];
        CGLShareGroupObj sg = VIMCLLookupShareGroup(gl_sg_token);
        if (num_devs64 > VIM_CL_MAX_DEVICES || req->payload_bytes < num_devs64 * sizeof(uint64_t) ||
            (num_devs64 == 0 && !gl_sg_token)) {
            resp.status = CL_INVALID_VALUE; break;
        }
        uint32_t num_devs = (uint32_t)num_devs64;
        if (gl_sg_token && !sg) { resp.status = CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR; break; }
        cl_device_id devs[VIM_CL_MAX_DEVICES];
        const uint64_t *dids = (const uint64_t *)in;
        for (uint32_t i = 0; i < num_devs; ++i) {
            devs[i] = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, dids[i]);
            if (!devs[i]) { resp.status = CL_INVALID_DEVICE; break; }
        }
        if (resp.status != CL_SUCCESS) break;
        cl_context_properties props[8] = { CL_CONTEXT_PLATFORM, (cl_context_properties)vim_cl_host.platform, 0 };
        /* A share-group request the host cannot honour (NVIDIA only shares with GLX, not EGL) still
         * gets an ordinary context: Snow Leopard's Quartz Composer creates one for every renderer and
         * draws nothing if that fails, but never makes CL objects from GL. It is not marked as GL, so
         * clCreateFromGL* on it fails with CL_INVALID_CONTEXT, and cl_APPLE_gl_sharing stays unadvertised. */
        int shared = sg && VIMCLGLSharingAvailable();
        if (sg && !shared) {
            fprintf(stderr, "snowbridge-cl: GL share group requested but GL sharing is unavailable: context created without it\n");
            if (num_devs == 0) {
                for (uint32_t i = 0; i < vim_cl_host.count && num_devs < VIM_CL_MAX_DEVICES; ++i) devs[num_devs++] = vim_cl_host.devs[i];
                if (!num_devs) { resp.status = CL_DEVICE_NOT_FOUND; break; }
            }
        }
        if (shared) {
            resp.status = VIMCLGLContextProps(sg, props);
            if (resp.status != CL_SUCCESS) break;
            if (num_devs == 0) {
                /* "the devices of this GL share group": ask the host driver which of ours it is. */
                cl_device_id gd[VIM_CL_MAX_DEVICES * 2];
                size_t gb = 0;
                err = vim_cl_host.get_gl_ctx_info(props, CL_DEVICES_FOR_GL_CONTEXT_KHR, sizeof(gd), gd, &gb);
                if (err != CL_SUCCESS) { resp.status = err; break; }
                for (size_t g = 0; g < gb / sizeof(gd[0]) && num_devs < VIM_CL_MAX_DEVICES; ++g)
                    if (VIMCLIsRootDevice(gd[g])) devs[num_devs++] = gd[g];
                if (!num_devs) { resp.status = CL_INVALID_GL_SHAREGROUP_REFERENCE_KHR; break; }
            }
        }
        cl_context ctx = clCreateContext(props, num_devs, devs, NULL, NULL, &err);
        resp.status = err;
        if (err == CL_SUCCESS && ctx) {
            resp.results[0] = VIMCLSlotAddFlag(st, VIM_CL_HK_CONTEXT, ctx, shared ? VIM_CL_GL_ID : 0);
            if (!resp.results[0]) { clReleaseContext(ctx); resp.status = CL_OUT_OF_HOST_MEMORY; }
        }
        break;
    }

    case VIM_CL_OP_GET_CONTEXT_INFO: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        cl_context_info param = (cl_context_info)req->args[1];
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_CONTEXT, param);
        VIMCL_QUERY(clGetContextInfo(ctx, param, vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_GET_SUPPORTED_IMAGE_FORMATS: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        cl_mem_flags flags = (cl_mem_flags)req->args[1];
        cl_mem_object_type type = (cl_mem_object_type)req->args[2];
        cl_uint num = 0;
        err = clGetSupportedImageFormats(ctx, flags, type, 0, NULL, &num);
        if (err == CL_SUCCESS && num > 0) {
            cl_image_format *fmts = calloc(num, sizeof(*fmts));
            err = clGetSupportedImageFormats(ctx, flags, type, num, fmts, &num);
            if (err == CL_SUCCESS) {
                struct VIMCLImageFormatWire *w = calloc(num, sizeof(*w));
                for (cl_uint i = 0; i < num; ++i) {
                    w[i].channel_order = fmts[i].image_channel_order;
                    w[i].channel_data_type = fmts[i].image_channel_data_type;
                }
                out_buf = w;
                resp.payload_bytes = num * sizeof(*w);
            }
            free(fmts);
        }
        resp.status = err;
        resp.results[0] = num;
        break;
    }

    case VIM_CL_OP_RELEASE_CONTEXT: {
        cl_context ctx = (cl_context)VIMCLSlotTake(st, VIM_CL_HK_CONTEXT, req->args[0]);
        resp.status = ctx ? clReleaseContext(ctx) : CL_INVALID_CONTEXT;
        break;
    }

    case VIM_CL_OP_CREATE_QUEUE: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        cl_device_id dev = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[1]);
        cl_command_queue_properties props = (cl_command_queue_properties)req->args[2];
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        if (!dev) { resp.status = CL_INVALID_DEVICE; break; }
        cl_command_queue q = clCreateCommandQueue(ctx, dev, props, &err);
        resp.status = err;
        if (err == CL_SUCCESS && q) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_QUEUE, q);
        break;
    }

    case VIM_CL_OP_GET_QUEUE_INFO: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_command_queue_info param = (cl_command_queue_info)req->args[1];
        if (!q) { resp.status = CL_INVALID_COMMAND_QUEUE; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_QUEUE, param);
        VIMCL_QUERY(clGetCommandQueueInfo(q, param, vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_FLUSH: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        resp.status = q ? clFlush(q) : CL_INVALID_COMMAND_QUEUE;
        break;
    }

    case VIM_CL_OP_FINISH: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        resp.status = q ? clFinish(q) : CL_INVALID_COMMAND_QUEUE;
        break;
    }

    case VIM_CL_OP_RELEASE_QUEUE: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotTake(st, VIM_CL_HK_QUEUE, req->args[0]);
        if (q) { clFinish(q); resp.status = clReleaseCommandQueue(q); }
        else resp.status = CL_INVALID_COMMAND_QUEUE;
        break;
    }

    case VIM_CL_OP_CREATE_BUFFER: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        cl_mem_flags flags = (cl_mem_flags)req->args[1];
        size_t size = (size_t)req->args[2];
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        /* Guest sends initial bytes if COPY_HOST_PTR or USE_HOST_PTR was passed */
        cl_mem_flags host_flags = flags & ~(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR);
        void *init_ptr = NULL;
        if (req->payload_bytes) {
            if (req->payload_bytes != size) { resp.status = CL_INVALID_VALUE; break; }
            host_flags |= CL_MEM_COPY_HOST_PTR;
            init_ptr = (void *)in;
        }
        void *zeros = NULL;
        if (!init_ptr) {
            int oom;
            zeros = VIMCLZeros(ctx, size, &oom);
            if (oom) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
            if (zeros) { host_flags |= CL_MEM_COPY_HOST_PTR; init_ptr = zeros; }
        }
        cl_mem mem = clCreateBuffer(ctx, host_flags, size, init_ptr, &err);
        free(zeros);
        resp.status = err;
        if (err == CL_SUCCESS && mem) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_MEM, mem);
        break;
    }

    case VIM_CL_OP_CREATE_SUB_BUFFER: {
        cl_mem parent = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[0]);
        if (!parent) { resp.status = CL_INVALID_MEM_OBJECT; break; }
        cl_mem_flags flags = (cl_mem_flags)req->args[1] & ~(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR);
        cl_buffer_create_type btype = (cl_buffer_create_type)req->args[2];
        cl_buffer_region reg = { (size_t)req->args[3], (size_t)req->args[4] };
        cl_mem sub = clCreateSubBuffer(parent, flags, btype, &reg, &err);
        resp.status = err;
        if (err == CL_SUCCESS && sub) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_MEM, sub);
        break;
    }

    case VIM_CL_OP_CREATE_IMAGE: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        cl_mem_flags flags = (cl_mem_flags)req->args[1];
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        if (req->payload_bytes < sizeof(struct VIMCLImageFormatWire) + sizeof(struct VIMCLImageDescWire)) {
            resp.status = CL_INVALID_VALUE; break;
        }
        struct VIMCLImageFormatWire fw;
        struct VIMCLImageDescWire dw;
        memcpy(&fw, in, sizeof(fw));
        memcpy(&dw, in + sizeof(fw), sizeof(dw));
        cl_image_format fmt = { fw.channel_order, fw.channel_data_type };
        cl_image_desc desc;
        memset(&desc, 0, sizeof(desc));
        desc.image_type = dw.image_type;
        desc.image_width = (size_t)dw.image_width;
        desc.image_height = (size_t)dw.image_height;
        desc.image_depth = (size_t)dw.image_depth;
        desc.image_array_size = (size_t)dw.image_array_size;
        desc.image_row_pitch = (size_t)dw.image_row_pitch;
        desc.image_slice_pitch = (size_t)dw.image_slice_pitch;
        desc.num_mip_levels = dw.num_mip_levels;
        desc.num_samples = dw.num_samples;
        if (dw.buffer_id) {
            desc.buffer = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, dw.buffer_id);
            if (!desc.buffer) { resp.status = CL_INVALID_MEM_OBJECT; break; }
        }
        size_t hdr_sz = sizeof(fw) + sizeof(dw);
        size_t data_sz = req->payload_bytes - hdr_sz;
        cl_mem_flags host_flags = flags & ~(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR);
        void *init_ptr = NULL;
        if (data_sz > 0) {
            /* The driver will read the whole image from init_ptr: prove the guest sent that much. */
            size_t need = 0, reg[3] = { desc.image_width, 1, 1 };
            switch (desc.image_type) {
            case CL_MEM_OBJECT_IMAGE1D_ARRAY: reg[1] = desc.image_array_size; break;
            case CL_MEM_OBJECT_IMAGE2D: reg[1] = desc.image_height; break;
            case CL_MEM_OBJECT_IMAGE2D_ARRAY: reg[1] = desc.image_height; reg[2] = desc.image_array_size; break;
            case CL_MEM_OBJECT_IMAGE3D: reg[1] = desc.image_height; reg[2] = desc.image_depth; break;
            default: break;
            }
            if (desc.image_type == CL_MEM_OBJECT_IMAGE1D_BUFFER ||
                VIMCLImageSpan(desc.image_type, VIMCLImageElementBytes(&fmt), reg,
                               desc.image_row_pitch, desc.image_slice_pitch, &need) ||
                need > data_sz) {
                resp.status = CL_INVALID_HOST_PTR; break;
            }
            host_flags |= CL_MEM_COPY_HOST_PTR;
            init_ptr = (void *)(in + hdr_sz);
        } else {
            desc.image_row_pitch = 0;
            desc.image_slice_pitch = 0;
        }
        void *zeros = NULL;
        if (!init_ptr && desc.image_type != CL_MEM_OBJECT_IMAGE1D_BUFFER) {   /* that one shows its (zeroed) buffer */
            size_t need = 0, reg[3] = { desc.image_width, 1, 1 };
            switch (desc.image_type) {
            case CL_MEM_OBJECT_IMAGE1D_ARRAY: reg[1] = desc.image_array_size; break;
            case CL_MEM_OBJECT_IMAGE2D: reg[1] = desc.image_height; break;
            case CL_MEM_OBJECT_IMAGE2D_ARRAY: reg[1] = desc.image_height; reg[2] = desc.image_array_size; break;
            case CL_MEM_OBJECT_IMAGE3D: reg[1] = desc.image_height; reg[2] = desc.image_depth; break;
            default: break;
            }
            int oom = 0;
            if (!VIMCLImageSpan(desc.image_type, VIMCLImageElementBytes(&fmt), reg, 0, 0, &need))
                zeros = VIMCLZeros(ctx, need, &oom);
            if (oom) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
            if (zeros) { host_flags |= CL_MEM_COPY_HOST_PTR; init_ptr = zeros; }
        }
        cl_mem img = clCreateImage(ctx, host_flags, &fmt, &desc, init_ptr, &err);
        free(zeros);
        resp.status = err;
        if (err == CL_SUCCESS && img) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_MEM, img);
        break;
    }

    case VIM_CL_OP_GET_MEM_INFO: {
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[0]);
        cl_mem_info param = (cl_mem_info)req->args[1];
        if (!mem) { resp.status = CL_INVALID_MEM_OBJECT; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_MEM, param);
        VIMCL_QUERY(clGetMemObjectInfo(mem, param, vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_GET_IMAGE_INFO: {
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[0]);
        cl_image_info param = (cl_image_info)req->args[1];
        if (!mem) { resp.status = CL_INVALID_MEM_OBJECT; break; }
        VIMCL_QUERY(clGetImageInfo(mem, param, vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_RELEASE_MEM: {
        cl_mem mem = (cl_mem)VIMCLSlotTake(st, VIM_CL_HK_MEM, req->args[0]);
        resp.status = mem ? clReleaseMemObject(mem) : CL_INVALID_MEM_OBJECT;
        break;
    }

    case VIM_CL_OP_CREATE_SAMPLER: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        cl_sampler smp = clCreateSampler(ctx, (cl_bool)req->args[1],
            (cl_addressing_mode)req->args[2], (cl_filter_mode)req->args[3], &err);
        resp.status = err;
        if (err == CL_SUCCESS && smp) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_SAMPLER, smp);
        break;
    }

    case VIM_CL_OP_GET_SAMPLER_INFO: {
        cl_sampler smp = (cl_sampler)VIMCLSlotGet(st, VIM_CL_HK_SAMPLER, req->args[0]);
        if (!smp) { resp.status = CL_INVALID_SAMPLER; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_SAMPLER, (uint32_t)req->args[1]);
        VIMCL_QUERY(clGetSamplerInfo(smp, (cl_sampler_info)req->args[1], vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_RELEASE_SAMPLER: {
        cl_sampler smp = (cl_sampler)VIMCLSlotTake(st, VIM_CL_HK_SAMPLER, req->args[0]);
        resp.status = smp ? clReleaseSampler(smp) : CL_INVALID_SAMPLER;
        break;
    }

    case VIM_CL_OP_CREATE_PROGRAM_SOURCE: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        if (req->payload_bytes == 0) { resp.status = CL_INVALID_VALUE; break; }
        /* Always hand the driver a private NUL-terminated copy (its parser may read to the NUL). */
        char *src = malloc((size_t)req->payload_bytes + 1);
        if (!src) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        memcpy(src, in, req->payload_bytes);
        src[req->payload_bytes] = 0;
        const char *srcp = src;
        size_t len = req->payload_bytes;
        cl_program prog = clCreateProgramWithSource(ctx, 1, &srcp, &len, &err);
        free(src);
        resp.status = err;
        if (err == CL_SUCCESS && prog) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_PROGRAM, prog);
        break;
    }

    case VIM_CL_OP_CREATE_PROGRAM_BINARY: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        cl_device_id dev = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[1]);
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        if (!dev) { resp.status = CL_INVALID_DEVICE; break; }
        /* Only binaries this host produced in this process (tag verified) reach the driver. */
        if (req->payload_bytes <= VIM_CL_BIN_MAC_BYTES) { resp.status = CL_INVALID_VALUE; resp.results[1] = (uint64_t)(int64_t)CL_INVALID_BINARY; break; }
        size_t len = req->payload_bytes - VIM_CL_BIN_MAC_BYTES;
        uint64_t want = VIMCLSipHash24(vim_cl_host.mac_key, in, len), have;
        memcpy(&have, in + len, sizeof(have));
        if (want != have) { resp.status = CL_INVALID_BINARY; resp.results[1] = (uint64_t)(int64_t)CL_INVALID_BINARY; break; }
        const unsigned char *bin = in;
        cl_int bin_status = CL_SUCCESS;
        cl_program prog = clCreateProgramWithBinary(ctx, 1, &dev, &len, &bin, &bin_status, &err);
        resp.status = err;
        resp.results[1] = (uint64_t)(int64_t)bin_status;
        if (err == CL_SUCCESS && prog) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_PROGRAM, prog);
        break;
    }

    case VIM_CL_OP_CREATE_PROGRAM_BUILTINS: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        cl_device_id dev = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[1]);
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        if (!dev) { resp.status = CL_INVALID_DEVICE; break; }
        char *names = calloc(1, (size_t)req->payload_bytes + 1);
        if (!names) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        if (req->payload_bytes) memcpy(names, in, req->payload_bytes);
        cl_program prog = clCreateProgramWithBuiltInKernels(ctx, 1, &dev, names, &err);
        free(names);
        resp.status = err;
        if (err == CL_SUCCESS && prog) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_PROGRAM, prog);
        break;
    }

    case VIM_CL_OP_BUILD_PROGRAM: {
        cl_program prog = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, req->args[0]);
        uint64_t num_devs64 = req->args[1];
        if (!prog) { resp.status = CL_INVALID_PROGRAM; break; }
        cl_device_id devs[VIM_CL_MAX_DEVICES];
        if (num_devs64 > VIM_CL_MAX_DEVICES || req->payload_bytes < num_devs64 * sizeof(uint64_t)) {
            resp.status = CL_INVALID_VALUE; break;
        }
        uint32_t num_devs = (uint32_t)num_devs64;
        const uint64_t *dids = (const uint64_t *)in;
        for (uint32_t i = 0; i < num_devs; ++i) {
            devs[i] = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, dids[i]);
            if (!devs[i]) { resp.status = CL_INVALID_DEVICE; break; }
        }
        if (resp.status != CL_SUCCESS) break;
        size_t off = num_devs * sizeof(uint64_t);
        char *opts = NULL;
        resp.status = VIMCLScreenOptions((const char *)in + off, req->payload_bytes - off, &opts);
        if (resp.status != CL_SUCCESS) break;
        if (VIMCLProgramRefused(prog, NULL, 0)) resp.status = CL_BUILD_PROGRAM_FAILURE;
        else resp.status = clBuildProgram(prog, num_devs, num_devs ? devs : NULL, opts, NULL, NULL);
        free(opts);
        break;
    }

    case VIM_CL_OP_COMPILE_PROGRAM: {
        cl_program prog = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, req->args[0]);
        uint64_t num_devs64 = req->args[1], num_hdrs64 = req->args[2], opt_len64 = req->args[3];
        if (!prog) { resp.status = CL_INVALID_PROGRAM; break; }
        if (num_devs64 > VIM_CL_MAX_DEVICES || num_hdrs64 > 64 || opt_len64 > req->payload_bytes) {
            resp.status = CL_INVALID_VALUE; break;
        }
        uint32_t num_devs = (uint32_t)num_devs64, num_hdrs = (uint32_t)num_hdrs64;
        size_t opt_len = (size_t)opt_len64, pos = 0;
        cl_device_id devs[VIM_CL_MAX_DEVICES];
        if (num_devs * sizeof(uint64_t) > req->payload_bytes) { resp.status = CL_INVALID_VALUE; break; }
        for (uint32_t i = 0; i < num_devs; ++i) {
            uint64_t did; memcpy(&did, in + pos, 8); pos += 8;
            devs[i] = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, did);
            if (!devs[i]) { resp.status = CL_INVALID_DEVICE; break; }
        }
        if (resp.status != CL_SUCCESS) break;
        if (opt_len > req->payload_bytes - pos) { resp.status = CL_INVALID_VALUE; break; }
        char *opts = NULL;
        resp.status = VIMCLScreenOptions((const char *)in + pos, opt_len, &opts);
        if (resp.status != CL_SUCCESS) break;
        pos += opt_len;
        cl_program hdr_progs[64];
        const char *hdr_names[64];
        char *hdr_name_bufs[64] = {0};
        for (uint32_t i = 0; i < num_hdrs; ++i) {
            if (req->payload_bytes - pos < 12) { resp.status = CL_INVALID_VALUE; break; }
            uint64_t pid; uint32_t nlen;
            memcpy(&pid, in + pos, 8); pos += 8;
            memcpy(&nlen, in + pos, 4); pos += 4;
            if (nlen > req->payload_bytes - pos) { resp.status = CL_INVALID_VALUE; break; }
            hdr_progs[i] = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, pid);
            if (!hdr_progs[i]) { resp.status = CL_INVALID_PROGRAM; break; }
            hdr_name_bufs[i] = calloc(1, (size_t)nlen + 1);
            if (!hdr_name_bufs[i]) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
            memcpy(hdr_name_bufs[i], in + pos, nlen); pos += nlen;
            hdr_names[i] = hdr_name_bufs[i];
        }
        if (resp.status == CL_SUCCESS) {
            int refused = VIMCLProgramRefused(prog, hdr_names, num_hdrs);
            for (uint32_t i = 0; i < num_hdrs && !refused; ++i)
                refused = VIMCLProgramRefused(hdr_progs[i], hdr_names, num_hdrs);
            resp.status = refused ? CL_COMPILE_PROGRAM_FAILURE
                : clCompileProgram(prog, num_devs, num_devs ? devs : NULL, opts,
                      num_hdrs, num_hdrs ? hdr_progs : NULL, num_hdrs ? hdr_names : NULL, NULL, NULL);
        }
        free(opts);
        for (uint32_t i = 0; i < num_hdrs; ++i) free(hdr_name_bufs[i]);
        break;
    }

    case VIM_CL_OP_LINK_PROGRAM: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        uint64_t num_devs64 = req->args[1], num_progs64 = req->args[2], opt_len64 = req->args[3];
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        if (num_devs64 > VIM_CL_MAX_DEVICES || num_progs64 == 0 || num_progs64 > 64 ||
            opt_len64 > req->payload_bytes) { resp.status = CL_INVALID_VALUE; break; }
        uint32_t num_devs = (uint32_t)num_devs64, num_progs = (uint32_t)num_progs64;
        size_t opt_len = (size_t)opt_len64, pos = 0;
        if ((num_devs + num_progs) * (size_t)8 + opt_len > req->payload_bytes) {
            resp.status = CL_INVALID_VALUE; break;
        }
        cl_device_id devs[VIM_CL_MAX_DEVICES];
        for (uint32_t i = 0; i < num_devs; ++i) {
            uint64_t did; memcpy(&did, in + pos, 8); pos += 8;
            devs[i] = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, did);
            if (!devs[i]) { resp.status = CL_INVALID_DEVICE; break; }
        }
        cl_program progs[64];
        for (uint32_t i = 0; i < num_progs && resp.status == CL_SUCCESS; ++i) {
            uint64_t pid; memcpy(&pid, in + pos, 8); pos += 8;
            progs[i] = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, pid);
            if (!progs[i]) { resp.status = CL_INVALID_PROGRAM; break; }
        }
        if (resp.status != CL_SUCCESS) break;
        char *opts = NULL;
        resp.status = VIMCLScreenOptions((const char *)in + pos, opt_len, &opts);
        if (resp.status != CL_SUCCESS) break;
        cl_program outp = clLinkProgram(ctx, num_devs, num_devs ? devs : NULL, opts,
            num_progs, progs, NULL, NULL, &err);
        free(opts);
        resp.status = err;
        if (err == CL_SUCCESS && outp) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_PROGRAM, outp);
        break;
    }

    case VIM_CL_OP_GET_PROGRAM_INFO: {
        cl_program prog = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, req->args[0]);
        cl_program_info param = (cl_program_info)req->args[1];
        if (!prog) { resp.status = CL_INVALID_PROGRAM; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_PROGRAM, param);
        if (param == CL_PROGRAM_BINARIES) {
            /* Return the first device's binary followed by its authentication tag. */
            size_t bsz[VIM_CL_MAX_DEVICES] = {0};
            cl_uint nd = 0;
            err = clGetProgramInfo(prog, CL_PROGRAM_NUM_DEVICES, sizeof(nd), &nd, NULL);
            if (err != CL_SUCCESS || nd == 0 || nd > VIM_CL_MAX_DEVICES) { resp.status = err ? err : CL_INVALID_PROGRAM; break; }
            err = clGetProgramInfo(prog, CL_PROGRAM_BINARY_SIZES, nd * sizeof(size_t), bsz, NULL);
            if (err != CL_SUCCESS) { resp.status = err; break; }
            if (bsz[0] == 0 || bsz[0] > VIM_CL_MAX_INFO_BYTES) { resp.status = CL_INVALID_PROGRAM_EXECUTABLE; break; }
            unsigned char *ptrs[VIM_CL_MAX_DEVICES] = {0};
            size_t total = bsz[0];
            out_buf = calloc(1, total + VIM_CL_BIN_MAC_BYTES);
            if (!out_buf) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
            ptrs[0] = (unsigned char *)out_buf;
            int alloc_fail = 0;
            for (cl_uint i = 1; i < nd; ++i) {
                ptrs[i] = bsz[i] ? calloc(1, bsz[i]) : NULL;
                if (bsz[i] && !ptrs[i]) alloc_fail = 1;
            }
            err = alloc_fail ? CL_OUT_OF_HOST_MEMORY
                  : clGetProgramInfo(prog, CL_PROGRAM_BINARIES, nd * sizeof(unsigned char *), ptrs, NULL);
            for (cl_uint i = 1; i < nd; ++i) free(ptrs[i]);
            resp.status = err;
            if (err == CL_SUCCESS) {
                uint64_t tag = VIMCLSipHash24(vim_cl_host.mac_key, out_buf, total);
                memcpy((unsigned char *)out_buf + total, &tag, sizeof(tag));
                resp.payload_bytes = (uint32_t)(total + VIM_CL_BIN_MAC_BYTES);
            }
            break;
        }
        VIMCL_QUERY(clGetProgramInfo(prog, param, vsz, vptr, vret));
        if (resp.status == CL_SUCCESS && param == CL_PROGRAM_BINARY_SIZES) {
            /* sizes as seen by the guest include the tag */
            size_t *p = out_buf;
            for (size_t k = 0; k < resp.payload_bytes / sizeof(size_t); ++k) p[k] += VIM_CL_BIN_MAC_BYTES;
        }
        break;
    }

    case VIM_CL_OP_GET_PROGRAM_BUILD_INFO: {
        cl_program prog = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, req->args[0]);
        cl_device_id dev = (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[1]);
        cl_program_build_info param = (cl_program_build_info)req->args[2];
        if (!prog) { resp.status = CL_INVALID_PROGRAM; break; }
        if (!dev) { resp.status = CL_INVALID_DEVICE; break; }
        VIMCL_QUERY(clGetProgramBuildInfo(prog, dev, param, vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_RELEASE_PROGRAM: {
        cl_program prog = (cl_program)VIMCLSlotTake(st, VIM_CL_HK_PROGRAM, req->args[0]);
        resp.status = prog ? clReleaseProgram(prog) : CL_INVALID_PROGRAM;
        break;
    }

    case VIM_CL_OP_CREATE_KERNEL: {
        cl_program prog = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, req->args[0]);
        if (!prog) { resp.status = CL_INVALID_PROGRAM; break; }
        char *name = calloc(1, (size_t)req->payload_bytes + 1);
        if (!name) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        if (req->payload_bytes) memcpy(name, in, req->payload_bytes);
        cl_kernel kern = clCreateKernel(prog, name, &err);
        free(name);
        resp.status = err;
        if (err == CL_SUCCESS && kern) {
            resp.results[0] = VIMCLKernelAdd(st, kern);
            if (!resp.results[0]) resp.status = CL_OUT_OF_HOST_MEMORY;
        }
        break;
    }

    case VIM_CL_OP_CREATE_KERNELS_IN_PROGRAM: {
        cl_program prog = (cl_program)VIMCLSlotGet(st, VIM_CL_HK_PROGRAM, req->args[0]);
        if (!prog) { resp.status = CL_INVALID_PROGRAM; break; }
        cl_uint num = 0;
        err = clCreateKernelsInProgram(prog, 0, NULL, &num);
        if (err == CL_SUCCESS && num > 4096) err = CL_OUT_OF_RESOURCES;
        if (err == CL_SUCCESS && num > 0 && req->args[1]) {
            cl_kernel *ks = calloc(num, sizeof(*ks));
            uint64_t *ids = calloc(num, sizeof(uint64_t));
            if (!ks || !ids) err = CL_OUT_OF_HOST_MEMORY;
            else err = clCreateKernelsInProgram(prog, num, ks, &num);
            if (err == CL_SUCCESS) {
                for (cl_uint i = 0; i < num; ++i) ids[i] = VIMCLKernelAdd(st, ks[i]);
                out_buf = ids; ids = NULL;
                resp.payload_bytes = num * sizeof(uint64_t);
            }
            free(ids);
            free(ks);
        }
        resp.status = err;
        resp.results[0] = num;
        break;
    }

    case VIM_CL_OP_SET_KERNEL_ARG: {
        struct VIMCLKernel *kw = VIMCLKernelWrap(st, req->args[0]);
        uint64_t idx64 = req->args[1];
        uint32_t kind = (uint32_t)req->args[2];
        size_t arg_size = (size_t)req->args[3];
        if (!kw) { resp.status = CL_INVALID_KERNEL; break; }
        cl_kernel kern = kw->k;
        if (idx64 >= kw->nargs) { resp.status = CL_INVALID_ARG_INDEX; break; }
        cl_uint idx = (cl_uint)idx64;
        int cls = VIMCLClassifyArg(kw, idx); /* 0 = unknown (no arg info), 1 value, 2 mem, 3 local, 4 sampler */
        if (kind == VIM_CL_ARG_LOCAL) {
            if (cls != 0 && cls != 3) { resp.status = CL_INVALID_ARG_VALUE; break; }
            resp.status = clSetKernelArg(kern, idx, arg_size, NULL);
        } else if (kind == VIM_CL_ARG_NULL_MEM) {
            if (cls != 0 && cls != 2) { resp.status = CL_INVALID_ARG_VALUE; break; }
            cl_mem null_mem = NULL;
            resp.status = clSetKernelArg(kern, idx, sizeof(cl_mem), &null_mem);
        } else if (kind == VIM_CL_ARG_MEM) {
            if (cls != 0 && cls != 2) { resp.status = CL_INVALID_ARG_VALUE; break; }
            cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[4]);
            if (!mem) { resp.status = CL_INVALID_MEM_OBJECT; break; }
            resp.status = clSetKernelArg(kern, idx, sizeof(cl_mem), &mem);
        } else if (kind == VIM_CL_ARG_SAMPLER) {
            if (cls != 0 && cls != 4) { resp.status = CL_INVALID_ARG_VALUE; break; }
            cl_sampler smp = (cl_sampler)VIMCLSlotGet(st, VIM_CL_HK_SAMPLER, req->args[4]);
            if (!smp) { resp.status = CL_INVALID_SAMPLER; break; }
            resp.status = clSetKernelArg(kern, idx, sizeof(cl_sampler), &smp);
        } else if (kind == VIM_CL_ARG_VALUE) {
            if (req->payload_bytes != arg_size || arg_size == 0 || arg_size > 4096) { resp.status = CL_INVALID_ARG_SIZE; break; }
            int all_zero = 1;
            for (size_t b = 0; b < arg_size; ++b) if (in[b]) { all_zero = 0; break; }
            if (cls == 2) {
                /* Guest-supplied bytes are never a host handle: only the NULL pointer is allowed. */
                if (!all_zero) { resp.status = CL_INVALID_ARG_VALUE; break; }
                cl_mem null_mem = NULL;
                resp.status = clSetKernelArg(kern, idx, sizeof(cl_mem), &null_mem);
            } else if (cls == 1) {
                resp.status = clSetKernelArg(kern, idx, arg_size, in);
            } else if (cls == 0) {
                /* No argument info (binary program): a pointer-sized value could be a cl_mem or
                 * cl_sampler that the driver would dereference. Refuse unless explicitly allowed. */
                static int unsafe = -1;
                if (unsafe < 0) { const char *e = getenv("SNOWBRIDGE_CL_UNSAFE_BINARY_ARGS"); unsafe = e && !strcmp(e, "1"); }
                if (arg_size == sizeof(void *) && !unsafe) { resp.status = CL_INVALID_ARG_SIZE; break; }
                resp.status = clSetKernelArg(kern, idx, arg_size, in);
            } else {
                resp.status = CL_INVALID_ARG_VALUE;
            }
        } else {
            resp.status = CL_INVALID_ARG_VALUE;
        }
        break;
    }

    case VIM_CL_OP_GET_KERNEL_INFO: {
        cl_kernel kern = VIMCLKernelGet(st, req->args[0]);
        if (!kern) { resp.status = CL_INVALID_KERNEL; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_KERNEL, (uint32_t)req->args[1]);
        VIMCL_QUERY(clGetKernelInfo(kern, (cl_kernel_info)req->args[1], vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_GET_KERNEL_ARG_INFO: {
        cl_kernel kern = VIMCLKernelGet(st, req->args[0]);
        if (!kern) { resp.status = CL_INVALID_KERNEL; break; }
        VIMCL_QUERY(clGetKernelArgInfo(kern, (cl_uint)req->args[1], (cl_kernel_arg_info)req->args[2], vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_GET_KERNEL_WG_INFO: {
        cl_kernel kern = VIMCLKernelGet(st, req->args[0]);
        cl_device_id dev = req->args[1] ? (cl_device_id)VIMCLSlotGet(st, VIM_CL_HK_DEVICE, req->args[1]) : NULL;
        if (!kern) { resp.status = CL_INVALID_KERNEL; break; }
        VIMCL_QUERY(clGetKernelWorkGroupInfo(kern, dev, (cl_kernel_work_group_info)req->args[2], vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_RELEASE_KERNEL: {
        struct VIMCLKernel *kw = (struct VIMCLKernel *)VIMCLSlotTake(st, VIM_CL_HK_KERNEL, req->args[0]);
        resp.status = kw ? clReleaseKernel(kw->k) : CL_INVALID_KERNEL;
        if (kw) { free(kw->cls); free(kw); }
        break;
    }

    case VIM_CL_OP_ENQUEUE_NDRANGE: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_kernel kern = VIMCLKernelGet(st, req->args[1]);
        int want_ev = (int)req->args[2];
        if (!q) { resp.status = CL_INVALID_COMMAND_QUEUE; break; }
        if (!kern) { resp.status = CL_INVALID_KERNEL; break; }
        if (req->payload_bytes < sizeof(struct VIMCLNDRangeWire)) { resp.status = CL_INVALID_VALUE; break; }
        struct VIMCLNDRangeWire nd;
        memcpy(&nd, in, sizeof(nd));
        if (req->payload_bytes < sizeof(nd) + nd.num_wait_events * sizeof(uint64_t)) {
            resp.status = CL_INVALID_VALUE; break;
        }
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + sizeof(nd)), nd.num_wait_events, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t goff[3] = { (size_t)nd.global_offset[0], (size_t)nd.global_offset[1], (size_t)nd.global_offset[2] };
        size_t gsz[3] = { (size_t)nd.global_size[0], (size_t)nd.global_size[1], (size_t)nd.global_size[2] };
        size_t lsz[3] = { (size_t)nd.local_size[0], (size_t)nd.local_size[1], (size_t)nd.local_size[2] };
        cl_event ev = NULL;
        resp.status = clEnqueueNDRangeKernel(q, kern, nd.work_dim,
            nd.has_offset ? goff : NULL, gsz, nd.has_local ? lsz : NULL,
            nd.num_wait_events, nd.num_wait_events ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_TASK: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_kernel kern = VIMCLKernelGet(st, req->args[1]);
        int want_ev = (int)req->args[2];
        uint32_t nw = (uint32_t)req->args[3];
        if (!q || !kern) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_KERNEL; break; }
        if (req->payload_bytes < nw * 8 || VIMCLReadWaitList(st, (const uint64_t *)in, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        cl_event ev = NULL;
        resp.status = clEnqueueTask(q, kern, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_READ_BUFFER: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        size_t offset = (size_t)req->args[2], size = (size_t)req->args[3];
        int want_ev = (int)req->args[4];
        uint32_t nw = (uint32_t)req->args[5];
        if (!q || !mem) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (size > VIM_CL_MAX_PAYLOAD) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        if (req->payload_bytes < nw * 8 || VIMCLReadWaitList(st, (const uint64_t *)in, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        out_buf = malloc(size ? size : 1);
        if (!out_buf) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        cl_event ev = NULL;
        /* Always blocking on host so out_buf is complete before sending over wire */
        resp.status = clEnqueueReadBuffer(q, mem, CL_TRUE, offset, size, out_buf,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS) {
            resp.payload_bytes = (uint32_t)size;
            if (ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        }
        break;
    }

    case VIM_CL_OP_ENQUEUE_WRITE_BUFFER: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        size_t offset = (size_t)req->args[2], size = (size_t)req->args[3];
        int want_ev = (int)req->args[4];
        uint32_t nw = (uint32_t)req->args[5];
        if (!q || !mem) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes != nw * 8 + size) { resp.status = CL_INVALID_VALUE; break; }
        if (VIMCLReadWaitList(st, (const uint64_t *)in, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        cl_event ev = NULL;
        /* Blocking on host ensures buffer `in` is consumed before returning */
        resp.status = clEnqueueWriteBuffer(q, mem, CL_TRUE, offset, size, in + nw * 8,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_COPY_BUFFER: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem src = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        cl_mem dst = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[2]);
        size_t soff = (size_t)req->args[3], doff = (size_t)req->args[4], size = (size_t)req->args[5];
        int want_ev = (int)req->args[6];
        uint32_t nw = (uint32_t)req->args[7];
        if (!q || !src || !dst) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < nw * 8 || VIMCLReadWaitList(st, (const uint64_t *)in, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        cl_event ev = NULL;
        resp.status = clEnqueueCopyBuffer(q, src, dst, soff, doff, size,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_READ_BUFFER_RECT: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        int want_ev = (int)req->args[2];
        uint32_t nw = (uint32_t)req->args[3];
        if (!q || !mem) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < sizeof(struct VIMCLBufferRectWire) + nw * 8) {
            resp.status = CL_INVALID_VALUE; break;
        }
        struct VIMCLBufferRectWire r; memcpy(&r, in, sizeof(r));
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + sizeof(r)), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t bo[3] = { (size_t)r.buffer_origin[0], (size_t)r.buffer_origin[1], (size_t)r.buffer_origin[2] };
        size_t ho[3] = { 0, 0, 0 };
        size_t reg[3] = { (size_t)r.region[0], (size_t)r.region[1], (size_t)r.region[2] };
        size_t tight = 0;
        if (VIMCLMul(reg[0], reg[1], &tight) || VIMCLMul(tight, reg[2], &tight) || tight > VIM_CL_MAX_PAYLOAD) {
            resp.status = CL_INVALID_VALUE; break;
        }
        out_buf = malloc(tight ? tight : 1);
        if (!out_buf) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        cl_event ev = NULL;
        resp.status = clEnqueueReadBufferRect(q, mem, CL_TRUE, bo, ho, reg,
            (size_t)r.buffer_row_pitch, (size_t)r.buffer_slice_pitch,
            reg[0], reg[0] * reg[1], out_buf, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS) {
            resp.payload_bytes = (uint32_t)tight;
            if (ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        }
        break;
    }

    case VIM_CL_OP_ENQUEUE_WRITE_BUFFER_RECT: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        int want_ev = (int)req->args[2];
        uint32_t nw = (uint32_t)req->args[3];
        if (!q || !mem) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < sizeof(struct VIMCLBufferRectWire) + nw * 8) {
            resp.status = CL_INVALID_VALUE; break;
        }
        struct VIMCLBufferRectWire r; memcpy(&r, in, sizeof(r));
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + sizeof(r)), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t bo[3] = { (size_t)r.buffer_origin[0], (size_t)r.buffer_origin[1], (size_t)r.buffer_origin[2] };
        size_t ho[3] = { 0, 0, 0 };
        size_t reg[3] = { (size_t)r.region[0], (size_t)r.region[1], (size_t)r.region[2] };
        size_t hdr = sizeof(r) + (size_t)nw * 8;
        size_t tight = 0;
        if (VIMCLMul(reg[0], reg[1], &tight) || VIMCLMul(tight, reg[2], &tight) ||
            tight > VIM_CL_MAX_PAYLOAD || req->payload_bytes != hdr + tight) {
            resp.status = CL_INVALID_VALUE; break;
        }
        cl_event ev = NULL;
        resp.status = clEnqueueWriteBufferRect(q, mem, CL_TRUE, bo, ho, reg,
            (size_t)r.buffer_row_pitch, (size_t)r.buffer_slice_pitch,
            reg[0], reg[0] * reg[1], in + hdr, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_COPY_BUFFER_RECT: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem src = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        cl_mem dst = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[2]);
        int want_ev = (int)req->args[3];
        uint32_t nw = (uint32_t)req->args[4];
        if (!q || !src || !dst) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < sizeof(struct VIMCLCopyBufferRectWire) + nw * 8) {
            resp.status = CL_INVALID_VALUE; break;
        }
        struct VIMCLCopyBufferRectWire r; memcpy(&r, in, sizeof(r));
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + sizeof(r)), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t so[3] = { (size_t)r.src_origin[0], (size_t)r.src_origin[1], (size_t)r.src_origin[2] };
        size_t do_[3] = { (size_t)r.dst_origin[0], (size_t)r.dst_origin[1], (size_t)r.dst_origin[2] };
        size_t reg[3] = { (size_t)r.region[0], (size_t)r.region[1], (size_t)r.region[2] };
        cl_event ev = NULL;
        resp.status = clEnqueueCopyBufferRect(q, src, dst, so, do_, reg,
            (size_t)r.src_row_pitch, (size_t)r.src_slice_pitch,
            (size_t)r.dst_row_pitch, (size_t)r.dst_slice_pitch,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_FILL_BUFFER: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        size_t pat_sz = (size_t)req->args[2], offset = (size_t)req->args[3], size = (size_t)req->args[4];
        int want_ev = (int)req->args[5];
        uint32_t nw = (uint32_t)req->args[6];
        if (!q || !mem) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (pat_sz == 0 || pat_sz > 128 || (size % pat_sz) != 0 || (offset % pat_sz) != 0 ||
            req->payload_bytes != (size_t)nw * 8 + pat_sz) { resp.status = CL_INVALID_VALUE; break; }
        if (VIMCLReadWaitList(st, (const uint64_t *)in, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        const unsigned char *pat = in + nw * 8;
        cl_event ev = NULL;
        resp.status = clEnqueueFillBuffer(q, mem, pat, pat_sz, offset, size,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_READ_IMAGE: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem img = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        int want_ev = (int)req->args[2];
        uint32_t nw = (uint32_t)req->args[3];
        if (!q || !img) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < sizeof(struct VIMCLImageTransferWire) + (size_t)nw * 8) {
            resp.status = CL_INVALID_VALUE; break;
        }
        struct VIMCLImageTransferWire tr; memcpy(&tr, in, sizeof(tr));
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + sizeof(tr)), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t elem = 0;
        cl_mem_object_type mtype = 0;
        err = clGetImageInfo(img, CL_IMAGE_ELEMENT_SIZE, sizeof(elem), &elem, NULL);
        if (err == CL_SUCCESS) err = clGetMemObjectInfo(img, CL_MEM_TYPE, sizeof(mtype), &mtype, NULL);
        if (err != CL_SUCCESS) { resp.status = err; break; }
        size_t org[3] = { (size_t)tr.origin[0], (size_t)tr.origin[1], (size_t)tr.origin[2] };
        size_t reg[3] = { (size_t)tr.region[0], (size_t)tr.region[1], (size_t)tr.region[2] };
        size_t total = 0;
        if (VIMCLImageSpan(mtype, elem, reg, 0, 0, &total) || total > VIM_CL_MAX_PAYLOAD) {
            resp.status = CL_INVALID_VALUE; break;
        }
        out_buf = malloc(total ? total : 1);
        if (!out_buf) { resp.status = CL_OUT_OF_HOST_MEMORY; break; }
        cl_event ev = NULL;
        resp.status = clEnqueueReadImage(q, img, CL_TRUE, org, reg, 0, 0,
            out_buf, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS) {
            resp.payload_bytes = (uint32_t)total;
            resp.results[1] = elem;
            if (ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        }
        break;
    }

    case VIM_CL_OP_ENQUEUE_WRITE_IMAGE: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem img = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        int want_ev = (int)req->args[2];
        uint32_t nw = (uint32_t)req->args[3];
        if (!q || !img) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < sizeof(struct VIMCLImageTransferWire) + (size_t)nw * 8) {
            resp.status = CL_INVALID_VALUE; break;
        }
        struct VIMCLImageTransferWire tr; memcpy(&tr, in, sizeof(tr));
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + sizeof(tr)), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t org[3] = { (size_t)tr.origin[0], (size_t)tr.origin[1], (size_t)tr.origin[2] };
        size_t reg[3] = { (size_t)tr.region[0], (size_t)tr.region[1], (size_t)tr.region[2] };
        size_t hdr = sizeof(tr) + (size_t)nw * 8;
        size_t elem = 0, need = 0;
        cl_mem_object_type mtype = 0;
        err = clGetImageInfo(img, CL_IMAGE_ELEMENT_SIZE, sizeof(elem), &elem, NULL);
        if (err == CL_SUCCESS) err = clGetMemObjectInfo(img, CL_MEM_TYPE, sizeof(mtype), &mtype, NULL);
        if (err != CL_SUCCESS) { resp.status = err; break; }
        /* The driver reads `need` bytes from the host pointer: they must all be in this request. */
        if (VIMCLImageSpan(mtype, elem, reg, (size_t)tr.row_pitch, (size_t)tr.slice_pitch, &need) ||
            need > req->payload_bytes - hdr) {
            resp.status = CL_INVALID_VALUE; break;
        }
        cl_event ev = NULL;
        resp.status = clEnqueueWriteImage(q, img, CL_TRUE, org, reg,
            (size_t)tr.row_pitch, (size_t)tr.slice_pitch, in + hdr,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_COPY_IMAGE: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem src = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        cl_mem dst = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[2]);
        int want_ev = (int)req->args[3];
        uint32_t nw = (uint32_t)req->args[4];
        if (!q || !src || !dst) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < sizeof(struct VIMCLImageCopyWire) + nw * 8) {
            resp.status = CL_INVALID_VALUE; break;
        }
        struct VIMCLImageCopyWire cp; memcpy(&cp, in, sizeof(cp));
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + sizeof(cp)), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t so[3] = { (size_t)cp.src_origin[0], (size_t)cp.src_origin[1], (size_t)cp.src_origin[2] };
        size_t do_[3] = { (size_t)cp.dst_origin[0], (size_t)cp.dst_origin[1], (size_t)cp.dst_origin[2] };
        size_t reg[3] = { (size_t)cp.region[0], (size_t)cp.region[1], (size_t)cp.region[2] };
        cl_event ev = NULL;
        resp.status = clEnqueueCopyImage(q, src, dst, so, do_, reg,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_COPY_IMAGE_TO_BUFFER: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem src = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        cl_mem dst = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[2]);
        size_t doff = (size_t)req->args[3];
        int want_ev = (int)req->args[4];
        uint32_t nw = (uint32_t)req->args[5];
        if (!q || !src || !dst) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < 48 + nw * 8) { resp.status = CL_INVALID_VALUE; break; }
        uint64_t oreg[6]; memcpy(oreg, in, 48);
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + 48), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t so[3] = { (size_t)oreg[0], (size_t)oreg[1], (size_t)oreg[2] };
        size_t reg[3] = { (size_t)oreg[3], (size_t)oreg[4], (size_t)oreg[5] };
        cl_event ev = NULL;
        resp.status = clEnqueueCopyImageToBuffer(q, src, dst, so, reg, doff,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_COPY_BUFFER_TO_IMAGE: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem src = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        cl_mem dst = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[2]);
        size_t soff = (size_t)req->args[3];
        int want_ev = (int)req->args[4];
        uint32_t nw = (uint32_t)req->args[5];
        if (!q || !src || !dst) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < 48 + nw * 8) { resp.status = CL_INVALID_VALUE; break; }
        uint64_t oreg[6]; memcpy(oreg, in, 48);
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + 48), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t do_[3] = { (size_t)oreg[0], (size_t)oreg[1], (size_t)oreg[2] };
        size_t reg[3] = { (size_t)oreg[3], (size_t)oreg[4], (size_t)oreg[5] };
        cl_event ev = NULL;
        resp.status = clEnqueueCopyBufferToImage(q, src, dst, soff, do_, reg,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_FILL_IMAGE: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        cl_mem img = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[1]);
        int want_ev = (int)req->args[2];
        uint32_t nw = (uint32_t)req->args[3];
        if (!q || !img) { resp.status = !q ? CL_INVALID_COMMAND_QUEUE : CL_INVALID_MEM_OBJECT; break; }
        if (req->payload_bytes < 64 + nw * 8) { resp.status = CL_INVALID_VALUE; break; }
        unsigned char fill_color[16]; memcpy(fill_color, in, 16);
        uint64_t oreg[6]; memcpy(oreg, in + 16, 48);
        if (VIMCLReadWaitList(st, (const uint64_t *)(in + 64), nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        size_t org[3] = { (size_t)oreg[0], (size_t)oreg[1], (size_t)oreg[2] };
        size_t reg[3] = { (size_t)oreg[3], (size_t)oreg[4], (size_t)oreg[5] };
        cl_event ev = NULL;
        resp.status = clEnqueueFillImage(q, img, fill_color, org, reg,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_MIGRATE_MEM: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        uint32_t nm = (uint32_t)req->args[1];
        cl_mem_migration_flags mflags = (cl_mem_migration_flags)req->args[2];
        int want_ev = (int)req->args[3];
        uint32_t nw = (uint32_t)req->args[4];
        if (!q) { resp.status = CL_INVALID_COMMAND_QUEUE; break; }
        if (nm == 0 || nm > 64 || req->payload_bytes < (nm + nw) * 8) { resp.status = CL_INVALID_VALUE; break; }
        cl_mem mems[64];
        const uint64_t *raw = (const uint64_t *)in;
        for (uint32_t i = 0; i < nm; ++i) {
            mems[i] = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, raw[i]);
            if (!mems[i]) { resp.status = CL_INVALID_MEM_OBJECT; break; }
        }
        if (resp.status != CL_SUCCESS) break;
        if (VIMCLReadWaitList(st, raw + nm, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        cl_event ev = NULL;
        resp.status = clEnqueueMigrateMemObjects(q, nm, mems, mflags,
            nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_ENQUEUE_MARKER:
    case VIM_CL_OP_ENQUEUE_BARRIER: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        int want_ev = (int)req->args[1];
        uint32_t nw = (uint32_t)req->args[2];
        if (!q) { resp.status = CL_INVALID_COMMAND_QUEUE; break; }
        if (req->payload_bytes < nw * 8 || VIMCLReadWaitList(st, (const uint64_t *)in, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        cl_event ev = NULL;
        if (req->op == VIM_CL_OP_ENQUEUE_MARKER)
            resp.status = clEnqueueMarkerWithWaitList(q, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        else
            resp.status = clEnqueueBarrierWithWaitList(q, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_WAIT_FOR_EVENTS: {
        uint32_t nw = (uint32_t)req->args[0];
        if (nw == 0 || req->payload_bytes < nw * 8 || VIMCLReadWaitList(st, (const uint64_t *)in, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT; break;
        }
        resp.status = clWaitForEvents(nw, wait_stack);
        break;
    }

    case VIM_CL_OP_GET_EVENT_INFO: {
        cl_event ev = (cl_event)VIMCLSlotGet(st, VIM_CL_HK_EVENT, req->args[0]);
        if (!ev) { resp.status = CL_INVALID_EVENT; break; }
        VIMCL_NO_PTR_INFO(VIM_CL_HK_EVENT, (uint32_t)req->args[1]);
        VIMCL_QUERY(clGetEventInfo(ev, (cl_event_info)req->args[1], vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_GET_EVENT_PROFILING_INFO: {
        cl_event ev = (cl_event)VIMCLSlotGet(st, VIM_CL_HK_EVENT, req->args[0]);
        if (!ev) { resp.status = CL_INVALID_EVENT; break; }
        cl_ulong ts = 0;
        resp.status = clGetEventProfilingInfo(ev, (cl_profiling_info)req->args[1], sizeof(ts), &ts, NULL);
        resp.results[0] = ts;
        break;
    }

    case VIM_CL_OP_CREATE_USER_EVENT: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        if (!ctx) { resp.status = CL_INVALID_CONTEXT; break; }
        cl_event ev = clCreateUserEvent(ctx, &err);
        resp.status = err;
        if (err == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_SET_USER_EVENT_STATUS: {
        cl_event ev = (cl_event)VIMCLSlotGet(st, VIM_CL_HK_EVENT, req->args[0]);
        resp.status = ev ? clSetUserEventStatus(ev, (cl_int)req->args[1]) : CL_INVALID_EVENT;
        break;
    }

    case VIM_CL_OP_RELEASE_EVENT: {
        cl_event ev = (cl_event)VIMCLSlotTake(st, VIM_CL_HK_EVENT, req->args[0]);
        resp.status = ev ? clReleaseEvent(ev) : CL_INVALID_EVENT;
        break;
    }

    /* GL Interop */
    case VIM_CL_OP_CREATE_FROM_GL_BUFFER: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        if (!ctx || !VIMCLIsGLId(req->args[0])) { resp.status = CL_INVALID_CONTEXT; break; }
        cl_mem mem = clCreateFromGLBuffer(ctx, (cl_mem_flags)req->args[1] & ~(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR | CL_MEM_ALLOC_HOST_PTR), (cl_GLuint)req->args[2], &err);
        resp.status = err;
        if (err == CL_SUCCESS && mem) resp.results[0] = VIMCLSlotAddFlag(st, VIM_CL_HK_MEM, mem, VIM_CL_GL_ID);
        break;
    }

    case VIM_CL_OP_CREATE_FROM_GL_TEXTURE: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        if (!ctx || !VIMCLIsGLId(req->args[0])) { resp.status = CL_INVALID_CONTEXT; break; }
        cl_mem mem = clCreateFromGLTexture(ctx, (cl_mem_flags)req->args[1] & ~(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR | CL_MEM_ALLOC_HOST_PTR),
            (cl_GLenum)req->args[2], (cl_GLint)req->args[3], (cl_GLuint)req->args[4], &err);
        resp.status = err;
        if (err == CL_SUCCESS && mem) resp.results[0] = VIMCLSlotAddFlag(st, VIM_CL_HK_MEM, mem, VIM_CL_GL_ID);
        break;
    }

    case VIM_CL_OP_CREATE_FROM_GL_RENDERBUFFER: {
        cl_context ctx = (cl_context)VIMCLSlotGet(st, VIM_CL_HK_CONTEXT, req->args[0]);
        if (!ctx || !VIMCLIsGLId(req->args[0])) { resp.status = CL_INVALID_CONTEXT; break; }
        cl_mem mem = clCreateFromGLRenderbuffer(ctx, (cl_mem_flags)req->args[1] & ~(CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR | CL_MEM_ALLOC_HOST_PTR), (cl_GLuint)req->args[2], &err);
        resp.status = err;
        if (err == CL_SUCCESS && mem) resp.results[0] = VIMCLSlotAddFlag(st, VIM_CL_HK_MEM, mem, VIM_CL_GL_ID);
        break;
    }

    case VIM_CL_OP_GET_GL_OBJECT_INFO: {
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[0]);
        if (!mem || !VIMCLIsGLId(req->args[0])) { resp.status = CL_INVALID_GL_OBJECT; break; }
        cl_gl_object_type otype = 0; cl_GLuint oname = 0;
        resp.status = clGetGLObjectInfo(mem, &otype, &oname);
        resp.results[0] = otype;
        resp.results[1] = oname;
        break;
    }

    case VIM_CL_OP_GET_GL_TEXTURE_INFO: {
        cl_mem mem = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, req->args[0]);
        if (!mem || !VIMCLIsGLId(req->args[0])) { resp.status = CL_INVALID_GL_OBJECT; break; }
        VIMCL_QUERY(clGetGLTextureInfo(mem, (cl_gl_texture_info)req->args[1], vsz, vptr, vret));
        break;
    }

    case VIM_CL_OP_ENQUEUE_ACQUIRE_GL:
    case VIM_CL_OP_ENQUEUE_RELEASE_GL: {
        cl_command_queue q = (cl_command_queue)VIMCLSlotGet(st, VIM_CL_HK_QUEUE, req->args[0]);
        uint32_t nm = (uint32_t)req->args[1];
        int want_ev = (int)req->args[2];
        uint32_t nw = (uint32_t)req->args[3];
        if (!q) { resp.status = CL_INVALID_COMMAND_QUEUE; break; }
        if (nm == 0 || nm > 64 || req->payload_bytes < (nm + nw) * 8) { resp.status = CL_INVALID_VALUE; break; }
        cl_mem mems[64];
        const uint64_t *raw = (const uint64_t *)in;
        for (uint32_t i = 0; i < nm; ++i) {
            mems[i] = (cl_mem)VIMCLSlotGet(st, VIM_CL_HK_MEM, raw[i]);
            if (!mems[i] || !VIMCLIsGLId(raw[i])) { resp.status = CL_INVALID_MEM_OBJECT; break; }
        }
        if (resp.status != CL_SUCCESS) break;
        if (VIMCLReadWaitList(st, raw + nm, nw, wait_stack, 64)) {
            resp.status = CL_INVALID_EVENT_WAIT_LIST; break;
        }
        cl_event ev = NULL;
        if (req->op == VIM_CL_OP_ENQUEUE_ACQUIRE_GL)
            resp.status = clEnqueueAcquireGLObjects(q, nm, mems, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        else
            resp.status = clEnqueueReleaseGLObjects(q, nm, mems, nw, nw ? wait_stack : NULL, want_ev ? &ev : NULL);
        if (resp.status == CL_SUCCESS && ev) resp.results[0] = VIMCLSlotAdd(st, VIM_CL_HK_EVENT, ev);
        break;
    }

    case VIM_CL_OP_UNLOAD_COMPILER:
        resp.status = clUnloadCompiler();
        break;

    default:
        resp.status = CL_INVALID_OPERATION;
        break;
    }

done:
    /* A reply that announces payload bytes must carry them, and errors carry none. */
    if (resp.payload_bytes && (!out_buf || resp.status != CL_SUCCESS)) {
        if (resp.status == CL_SUCCESS) resp.status = CL_OUT_OF_HOST_MEMORY;
        resp.payload_bytes = 0;
    }
    VIMCLSendResp(fd, &resp, out_buf);
    free(out_buf);
}

static int VIMOpenCLHostInit(struct VIMCLHostState *st, int fd, const struct DGMessage *hello)
{
    memset(st, 0, sizeof(*st));
    st->next_id = 1;
    pthread_once(&vim_cl_host_once, VIMCLSelectHost);
    st->guest_ptr_size = (hello->args[2] == 4) ? 4u : 8u;

    struct VIMCLResp hresp = {
        .status = (hello->args[0] == VIM_CL_WIRE_MAGIC && hello->args[1] == VIM_CL_WIRE_VERSION &&
                   (hello->args[2] == 4 || hello->args[2] == 8))
                  ? CL_SUCCESS : CL_INVALID_VALUE,
        .payload_bytes = 0,
        .results = { VIM_CL_WIRE_MAGIC, VIM_CL_WIRE_VERSION, vim_cl_host.count, 0 },
    };
    if (VIMCLSendResp(fd, &hresp, NULL) || hresp.status != CL_SUCCESS) {
        VIMCLHostCleanup(st);
        return -1;
    }
    return 0;
}

static void VIMOpenCLHostServe(int fd, const struct DGMessage *hello)
{
    struct VIMCLHostState st;
    if (VIMOpenCLHostInit(&st, fd, hello) != 0) return;

    for (;;) {
        struct VIMCLReq req;
        if (DGTransfer(fd, &req, sizeof(req), 0)) break;
        if (req.payload_bytes > VIM_CL_MAX_PAYLOAD) break;
        unsigned char *in_buf = NULL;
        if (req.payload_bytes > 0) {
            /* zero tail: parsers may peek a few bytes past a short request */
            in_buf = malloc((size_t)req.payload_bytes + 16);
            if (!in_buf) break;
            memset(in_buf + req.payload_bytes, 0, 16);
            if (DGTransfer(fd, in_buf, req.payload_bytes, 0)) { free(in_buf); break; }
        }
        VIMCLHostHandle(&st, fd, &req, in_buf);
        free(in_buf);
    }

    VIMCLHostCleanup(&st);
}
