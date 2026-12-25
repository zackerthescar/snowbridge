/* Minimal raw-wire client for libsnowbridge-host.so (ABI 2 in-process stream) used by tests/host-gl.
 * Speaks the same DGMessage/DGReply framing as the guest's libVIMPassthroughOpenGL. */
#ifndef TEST_WIRE_H
#define TEST_WIRE_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dlfcn.h>
#include <errno.h>
#include <sys/uio.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include "hw/display/vim-passthrough-opengl-inprocess.h"
#include "passthrough-opengl-wire.h"
#include "direct-layout.h"
#include "direct-opcodes.h"

struct W { const struct VIMGLInprocessAPI *api; void *stream; void *lib; uint32_t ctx; uint64_t caps;
           uint64_t features, features2, features3; int failed; };
extern int g_checks, g_fail;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fail; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static inline int w_open(struct W *w, const char *lib)
{
    memset(w, 0, sizeof *w);
    w->lib = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!w->lib) { fprintf(stderr, "dlopen %s: %s\n", lib, dlerror()); return -1; }
    VIMGLGetInprocessAPI get = (VIMGLGetInprocessAPI)dlsym(w->lib, "VIMPassthroughOpenGLInprocessGetAPI");
    if (!get) return -1;
    w->api = get(VIM_GL_INPROCESS_ABI, sizeof(struct VIMGLInprocessAPI));
    if (!w->api) return -1;
    w->stream = w->api->open();
    return w->stream ? 0 : -1;
}
static inline int w_write(struct W *w, const void *p, size_t n)
{
    const char *c = p;
    while (n) { ssize_t k = w->api->write(w->stream, c, n); if (k <= 0) { w->failed = 1; return -1; } c += k; n -= (size_t)k; }
    return 0;
}
static inline int w_read(struct W *w, void *p, size_t n)
{
    ssize_t k = VIMGLInprocessReadExpected(w->api, w->stream, p, n);
    if (k != (ssize_t)n) { w->failed = 1; return -1; }
    return 0;
}
/* Send a message; payload (may be NULL) is `bytes` long.  If flags has DG_REPLY, read the reply; the reply payload
 * (same length as the request payload) is copied to `out` when non-NULL. */
static inline struct DGReply w_send(struct W *w, uint32_t op, uint32_t ctx, uint32_t flags, const uint64_t *args,
                                    const void *payload, uint32_t bytes, void *out)
{
    struct DGMessage m; memset(&m, 0, sizeof m);
    m.op = op; m.context = ctx; m.flags = flags; m.bytes = bytes;
    if (args) for (int i = 0; i < 16; ++i) m.args[i] = args[i];
    struct DGReply r = { 0, 0xdeadbeef, 0 };
    if (bytes && !(flags & DG_OUTPUT_ONLY)) {          /* header + payload in one writev, as the guest transport does */
        struct iovec v[2] = { { &m, sizeof m }, { (void *)payload, bytes } };
        size_t total = sizeof m + bytes, done = 0;
        while (done < total) {
            struct iovec t[2]; int n = 0; size_t skip = done;
            for (int i = 0; i < 2; ++i) { if (skip >= v[i].iov_len) { skip -= v[i].iov_len; continue; }
                t[n].iov_base = (char *)v[i].iov_base + skip; t[n].iov_len = v[i].iov_len - skip; skip = 0; ++n; }
            ssize_t k = w->api->writev(w->stream, t, n); if (k <= 0) { w->failed = 1; return r; } done += (size_t)k;
        }
    } else if (w_write(w, &m, sizeof m)) return r;
    if (bytes && (flags & DG_OUTPUT_ONLY) == DG_OUTPUT_ONLY) { /* output-only: no payload sent */ }
    if (flags & DG_REPLY) {
        if (w_read(w, &r, sizeof r)) { r.error = 0xdeadbeef; return r; }
        if (r.bytes) {
            void *tmp = out ? out : malloc(r.bytes);
            if (w_read(w, tmp, r.bytes)) r.error = 0xdeadbeef;
            if (!out) free(tmp);
        }
    }
    return r;
}
/* helpers for generated-op argument packing: float / int into a slot's low bytes */
static inline uint64_t A_f(float f) { uint64_t v = 0; memcpy(&v, &f, 4); return v; }
static inline uint64_t A_u(uint32_t u) { return u; }
static inline uint64_t A_d(double d) { uint64_t v; memcpy(&v, &d, 8); return v; }
/* an op with scalar args only, no reply */
static inline void w_op(struct W *w, uint32_t ctx, uint32_t op, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    uint64_t a[16] = { a0, a1, a2, a3 };
    w_send(w, op, ctx, 0, a, NULL, 0, NULL);
}
/* an op with a reply and no payload: returns the result */
static inline struct DGReply w_call(struct W *w, uint32_t ctx, uint32_t op, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    uint64_t a[16] = { a0, a1, a2, a3 };
    return w_send(w, op, ctx, DG_REPLY, a, NULL, 0, NULL);
}
static inline int w_hello(struct W *w)
{
    uint64_t a[16] = { 0 };
    a[0] = DG_MAGIC; a[1] = DG_VERSION; a[2] = 1; a[3] = 0x1234; a[4] = 0x5678;
    a[5] = DG_HELLO_FEATURES_MAGIC; a[6] = DG_FEATURE_LARGE_IOSURFACE_WRITES;
    char layout[sizeof(DG_LAYOUT) + 64]; memset(layout, 0, sizeof layout); memcpy(layout, DG_LAYOUT, sizeof(DG_LAYOUT));
    uint32_t n = sizeof(DG_LAYOUT);
    struct DGHelloFeatures f;
    char out[sizeof layout]; memset(out, 0, sizeof out);
    char body[sizeof layout]; memcpy(body, layout, n);
    uint32_t len = (n + 7) & ~7u; if (len < sizeof(struct DGHelloFeatures)) len = sizeof(struct DGHelloFeatures);
    memset(body + n, 0, sizeof body - n);
    struct DGReply r = w_send(w, DG_HELLO, 0, DG_REPLY, a, body, len, out);
    if (r.error == 0xdeadbeef || w->failed) return -1;
    memcpy(&f, out, sizeof f);
    w->caps = r.result;
    if (f.magic == DG_HELLO_FEATURES_MAGIC) { w->features = f.features;
        if (f.magic2 == DG_HELLO_FEATURES2_MAGIC) w->features2 = f.features2;
        if (f.magic3 == DG_HELLO_FEATURES3_MAGIC) w->features3 = f.features3; }
    return 0;
}
static inline uint32_t w_create(struct W *w, uint32_t share, uint32_t depth, uint32_t stencil, uint32_t dbl, uint32_t profile)
{
    uint64_t a[16] = { share, depth, stencil, dbl, 0, profile };
    struct DGReply r = w_send(w, DG_CREATE, 0, DG_REPLY, a, NULL, 0, NULL);
    if (r.error) return 0;
    return (uint32_t)r.result;
}
static inline int w_resize(struct W *w, uint32_t ctx, int width, int height)
{
    uint64_t a[16] = { (uint64_t)width, (uint64_t)height, 1 /* drawable name */ };
    struct DGReply r = w_send(w, DG_RESIZE, ctx, DG_REPLY, a, NULL, 0, NULL);
    return r.error ? -1 : 0;
}
/* read the whole drawable as BGRA8 */
static inline int w_read_drawable(struct W *w, uint32_t ctx, int width, int height, uint8_t *bgra)
{
    uint64_t a[16] = { (uint64_t)width, (uint64_t)height, VIM_GL_PIXEL_BGRA8 };
    struct DGReply r = w_send(w, DG_READ_DRAWABLE, ctx, DG_REPLY | DG_OUTPUT_ONLY, a, NULL, (uint32_t)(width * height * 4), bgra);
    return r.error ? -1 : 0;
}
static inline void w_close(struct W *w)
{
    if (w->stream) { w->api->shutdown(w->stream); w->api->close(w->stream); }
    if (w->lib) dlclose(w->lib);
}
#endif
