/* SnowBridge compat: CGLTexImageIOSurface2D and IOSurface <-> GL texture coherence.
 *
 * Apple textures bound to an IOSurface alias its memory.  OpenGL on Linux has no such object, so the
 * coherence is explicit and conservative.  Per surface:
 *   seq      bumped whenever contents may have changed (CPU unlock-after-write, or GPU write detected)
 *   mem_seq  seq that the CPU memory reflects
 * Per binding (texture <-> surface): seen_seq = the seq the texture holds.  `gpu_writer` is the binding
 * whose texture may hold data newer than memory (a texture that was attached to an FBO or written with
 * TexSubImage/CopyTexSubImage after the bind).  Rules:
 *   IOSurfaceLock          pulls the writer's texture into memory (glGetTexImage); memory then current.
 *   IOSurfaceUnlock(write) seq++ ; textures refresh from memory (immediately when a context of their
 *                          share group is current, else at the next make-current / glBindTexture / FBO attach).
 *   glBindTexture, glFramebufferTexture*  refresh a stale texture first (hooks below).
 *   glTexImage2D on the bound texture / glDeleteTextures: the binding is dropped.
 * The writer mark is sticky (an attached texture can be rendered again without any further call we see), so
 * every Lock of such a surface re-reads the texture; contents are compared first so seq only moves on change.
 */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include "sb-iosurface-internal.h"
#include <GL/gl.h>
#include <GL/glext.h>
#include <OpenGL/CGLIOSurface.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>

struct SBSurfaceBinding {
    struct SBSurfaceBinding *next_in_group, *next_in_surface;
    struct sb_group *group;
    struct __IOSurface *surface;       /* retained */
    GLuint texture;
    GLenum internal, format, type;
    GLsizei width, height;
    uint64_t seen_seq;
    int row_ok;                        /* bpr is a multiple of bpe: ROW_LENGTH usable */
    int ycbcr;                         /* GL_YCBCR_422_APPLE source: converted to RGBA8 on every upload */
    int dirty;                         /* GPU rendered into this texture since it was last pulled into memory */
    int pulled_once;                   /* at least one pull has completed (first pull is never skipped) */
    int aliased;                       /* texture storage IS the surface's shared GPU allocation (s->alias): no copies between groups */
    size_t bpp;
};

static void note_alias_written(struct __IOSurface *s);
static int one_alloc(const struct SBSurfaceBinding *a, const struct SBSurfaceBinding *b) { return a && b && a->surface == b->surface && a->aliased && b->aliased; }   /* one GPU allocation: no copy between them */
#include "sb-pixel.h"
#include "sb-rowbytes.h"
#include "sb-ycbcr.h"
#include "sb-alias.h"

/* ---- GL state that pixel transfers depend on: saved, neutralised, restored ---- */
struct pixstate { GLint pack[9], unpack[9], pbo_pack, pbo_unpack, tex_rect, client_storage; };
static const GLenum pack_keys[9] = { GL_PACK_SWAP_BYTES, GL_PACK_LSB_FIRST, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS,
    GL_PACK_SKIP_PIXELS, GL_PACK_ALIGNMENT, GL_PACK_IMAGE_HEIGHT, GL_PACK_SKIP_IMAGES, 0 };
static const GLenum unpack_keys[9] = { GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
    GL_UNPACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT, GL_UNPACK_IMAGE_HEIGHT, GL_UNPACK_SKIP_IMAGES, 0 };
#define GL_UNPACK_CLIENT_STORAGE_APPLE_SB 0x85B2
static void pix_save(struct pixstate *s, int compat)
{
    for (int i = 0; i < 8; ++i) { glGetIntegerv(pack_keys[i], &s->pack[i]); glGetIntegerv(unpack_keys[i], &s->unpack[i]); }
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &s->pbo_pack); glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &s->pbo_unpack);
    glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &s->tex_rect);
    (void)compat;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0); glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    for (int i = 0; i < 8; ++i) { glPixelStorei(pack_keys[i], i == 5 ? 1 : 0); glPixelStorei(unpack_keys[i], i == 5 ? 1 : 0); }
}
static void pix_restore(const struct pixstate *s)
{
    for (int i = 0; i < 8; ++i) { glPixelStorei(pack_keys[i], s->pack[i]); glPixelStorei(unpack_keys[i], s->unpack[i]); }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, s->pbo_pack); glBindBuffer(GL_PIXEL_UNPACK_BUFFER, s->pbo_unpack);
    glBindTexture(GL_TEXTURE_RECTANGLE, s->tex_rect);
}

/* ---- transfer between memory and the currently bound rectangle texture ---- */
static int upload_locked(const struct SBSurfaceBinding *b, int define)
{
    struct __IOSurface *s = b->surface;
    const unsigned char *base = s->base;
    size_t row = s->bpr, bpp = b->bpp;
    if (b->ycbcr) {
        uint8_t *rgba = malloc((size_t)b->width * (size_t)b->height * 4); if (!rgba) return -1;
        if (sb_ycbcr_to_rgba(base, row, b->width, b->height, b->type, rgba)) { free(rgba); return -1; }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        GLint internal = b->internal == 0x85B9 ? GL_RGB8 : (GLint)b->internal;
        if (define) glTexImage2D(GL_TEXTURE_RECTANGLE, 0, internal, b->width, b->height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        else glTexSubImage2D(GL_TEXTURE_RECTANGLE, 0, 0, 0, b->width, b->height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        free(rgba);
        return glGetError() ? -1 : 0;
    }
    if (b->row_ok) {
        glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(row / bpp));
        if (define) glTexImage2D(GL_TEXTURE_RECTANGLE, 0, (GLint)b->internal, b->width, b->height, 0, b->format, b->type, base);
        else glTexSubImage2D(GL_TEXTURE_RECTANGLE, 0, 0, 0, b->width, b->height, b->format, b->type, base);
    } else {                                  /* odd pitch: tight staging copy */
        size_t tight = (size_t)b->width * bpp;
        unsigned char *t = malloc(tight * (size_t)b->height); if (!t) return -1;
        for (GLsizei y = 0; y < b->height; ++y) memcpy(t + y * tight, base + y * row, tight);
        if (define) glTexImage2D(GL_TEXTURE_RECTANGLE, 0, (GLint)b->internal, b->width, b->height, 0, b->format, b->type, t);
        else glTexSubImage2D(GL_TEXTURE_RECTANGLE, 0, 0, 0, b->width, b->height, b->format, b->type, t);
        free(t);
    }
    return glGetError() ? -1 : 0;
}
/* Read the texture back into `dst` (rows at surface pitch).  Returns 0 or -1. */
static int download(const struct SBSurfaceBinding *b, unsigned char *dst)
{
    struct __IOSurface *s = b->surface; size_t row = s->bpr, bpp = b->bpp;
    if (b->row_ok) {
        glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)(row / bpp));
        glGetTexImage(GL_TEXTURE_RECTANGLE, 0, b->format, b->type, dst);
    } else {
        size_t tight = (size_t)b->width * bpp;
        unsigned char *t = malloc(tight * (size_t)b->height); if (!t) return -1;
        glGetTexImage(GL_TEXTURE_RECTANGLE, 0, b->format, b->type, t);
        for (GLsizei y = 0; y < b->height; ++y) memcpy(dst + y * row, t + y * tight, tight);
        free(t);
    }
    return glGetError() ? -1 : 0;
}

/* ---- running GL for a binding: the current context if it is in the group, else the group's service ctx ---- */
static int with_group_context(struct sb_group *g, int (*fn)(void *), void *arg)
{
    CGLContextObj cur = CGLGetCurrentContext();
    if (cur && SB_CTX(cur)->group == g) return fn(arg);
    EGLDisplay d = sb_egl_display();
    pthread_mutex_lock(&g->service_lock);
    int rc = -1;
    if (g->service == EGL_NO_CONTEXT) {
        eglBindAPI(EGL_OPENGL_API);
        g->service = sb_create_shared_egl_context(g->canonical);             /* same robustness/priority attributes as the group's contexts */
    }
    if (g->service != EGL_NO_CONTEXT) {
        EGLContext prev = eglGetCurrentContext();
        eglBindAPI(EGL_OPENGL_API);
        if (eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, g->service)) {
            rc = fn(arg);
            glFlush();
            eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, prev != EGL_NO_CONTEXT ? prev : EGL_NO_CONTEXT);
        }
    }
    pthread_mutex_unlock(&g->service_lock);
    return rc;
}

/* Serialises every walk/unlink/free of binding lists across streams (guest processes run on different threads). Recursive. */
static pthread_mutex_t g_bl = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static unsigned g_dirty_gen = 1;     /* bumped whenever a binding turns dirty or is pulled */
static int g_ndirty;                /* bindings with dirty==1 (GPU-rendered, not yet pulled) */
struct op { struct SBSurfaceBinding *b; int what; unsigned char *tmp; int changed; struct SBSurfaceBinding *src; };
#include <time.h>
static double sb_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }
/* cumulative cost of GPU->memory pulls, for tests/host-gl/bench.c */
static double g_pull_ms, g_pull_download_ms, g_pull_gl_ms; static unsigned long g_pulls, g_pull_bytes, g_refreshes, g_refresh_bytes, g_copies, g_rects, g_rect_bytes; static double g_rect_ms; static double g_refresh_ms;
void SBIOSurfaceCopyCounts(unsigned long *pulls, unsigned long *refreshes) { *pulls = g_pulls; *refreshes = g_refreshes; }   /* tests: CPU copies done so far */
void SBIOSurfaceStatsString(char *buf, size_t n)
{ snprintf(buf, n, "iosurface: pulls=%lu (%.1f ms, %.1f MB) refreshes=%lu (%.1f ms, %.1f MB) gpu-copies=%lu rects=%lu (%.1f ms, %.1f MB)", g_pulls, g_pull_download_ms, g_pull_bytes / 1e6, g_refreshes, g_refresh_ms, g_refresh_bytes / 1e6, g_copies, g_rects, g_rect_ms, g_rect_bytes / 1e6); }
void SBIOSurfaceStats(double *pull_ms, double *download_ms, unsigned long *pulls, unsigned long *bytes)
{ *pull_ms = g_pull_gl_ms; *download_ms = g_pull_download_ms; *pulls = g_pulls; *bytes = g_pull_bytes; }
static double nz_pct(const void *p, size_t n)
{ const unsigned char *c = p; size_t nz = 0, tot = 0; for (size_t i = 0; i < n; i += (n > 4096 ? 61 : 1)) { ++tot; nz += c[i] != 0; } return tot ? 100.0 * nz / tot : 0; }
enum { OP_REFRESH = 1, OP_PULL = 2, OP_COPY = 3 };
/* Textures of one surface in one share group are kept coherent with GPU copies; memory is then only brought up to date when it is
 * read (mem_seq < seq says it is behind the writer's texture).  SNOWBRIDGE_GL_GPU_COPY=0 restores the copies through memory. */
static int gpu_copy_on(void)
{
    static int v = -1;
    if (v < 0) { const char *e = getenv("SNOWBRIDGE_GL_GPU_COPY"); v = !(e && !strcmp(e, "0")) && sb_probe_has_extension("GL_ARB_copy_image"); }
    return v;
}
static int same_storage(const struct SBSurfaceBinding *a, const struct SBSurfaceBinding *b)
{ return a->group == b->group && a->width == b->width && a->height == b->height && a->internal == b->internal && a->format == b->format &&
         a->type == b->type && !a->ycbcr && !b->ycbcr; }
static int op_run(void *p)
{
    struct op *o = p; struct SBSurfaceBinding *b = o->b; struct __IOSurface *s = b->surface;
    struct pixstate st; pix_save(&st, 1);
    GLenum prior = glGetError(); (void)prior;
    glBindTexture(GL_TEXTURE_RECTANGLE, b->texture);
    int rc;
    if (o->what == OP_REFRESH) {
        double rt0 = sb_now(); g_refreshes++; g_refresh_bytes += s->bpr * s->height;
        if (sb_debug_enabled()) SB_LOG("IOSurface %u: REFRESH tex %u from memory nz=%.1f%%\n", s->id, b->texture, nz_pct(s->base, s->bpr * s->height));
        rc = upload_locked(b, 0); g_refresh_ms += sb_now() - rt0;
    } else if (o->what == OP_COPY) {                     /* writer's texture -> this texture, entirely on the GPU */
        sb_group_wait_handoff(b->group); ++g_copies;
        glCopyImageSubData(o->src->texture, GL_TEXTURE_RECTANGLE, 0, 0, 0, 0, b->texture, GL_TEXTURE_RECTANGLE, 0, 0, 0, 0, b->width, b->height, 1);
        rc = glGetError() ? -1 : 0;
    } else if (b->dirty && b->row_ok && gpu_copy_on()) { /* known to be rendered: read straight into the surface, nothing to compare */
        sb_group_wait_handoff(b->group);
        double t0 = sb_now();
        rc = download(b, s->base); o->changed = 1;
        g_pull_gl_ms += sb_now() - t0; g_pull_download_ms += sb_now() - t0; ++g_pulls; g_pull_bytes += s->bpr * s->height;
    } else {
        sb_group_wait_handoff(b->group);                 /* other contexts' completed-and-flushed rendering must be visible */
        size_t bytes = s->bpr * s->height;
        double t0 = sb_now();
        /* A 3 MB malloc/free per pull is an mmap + page-fault storm: use a per-thread scratch buffer.  The prefill from memory is only needed
         * when rows have padding beyond the texture width (the padding bytes must keep their content). */
        static __thread unsigned char *scratch; static __thread size_t scratch_n;
        if (scratch_n < bytes) { free(scratch); scratch = malloc(bytes); scratch_n = scratch ? bytes : 0; }
        unsigned char *tmp = scratch; if (!tmp) { pix_restore(&st); return -1; }
        if (s->bpr != (size_t)b->width * b->bpp || !b->row_ok) memcpy(tmp, s->base, bytes);
        double t1 = sb_now();
        rc = download(b, tmp);
        if (sb_debug_enabled()) SB_LOG("IOSurface %u: PULL tex %u content nz=%.1f%% memory-before nz=%.1f%%\n", s->id, b->texture, nz_pct(tmp, bytes), nz_pct(s->base, bytes));
        g_pull_gl_ms += sb_now() - t1;
        g_pull_download_ms += sb_now() - t0; ++g_pulls; g_pull_bytes += bytes;
        if (!rc) {
            /* compare only the bytes the texture covers */
            size_t tight = (size_t)b->width * b->bpp;
            for (GLsizei y = 0; y < b->height && !o->changed; ++y)
                if (memcmp(tmp + y * s->bpr, (unsigned char *)s->base + y * s->bpr, tight)) o->changed = 1;
            if (o->changed) memcpy(s->base, tmp, bytes);
        }
    }
    pix_restore(&st);
    return rc;
}
static void alias_sync_seen(struct __IOSurface *s)         /* every alias binding sees the shared storage's state */
{
    pthread_mutex_lock(&s->mutex);
    for (struct SBSurfaceBinding *x = s->bindings; x; x = x->next_in_surface) if (x->aliased) x->seen_seq = s->alias_seq;
    pthread_mutex_unlock(&s->mutex);
}
/* Make b equal to the writer's texture without touching memory.  0 = done, -1 = not possible (use memory). */
static int copy_from_writer(struct SBSurfaceBinding *b)
{
    struct __IOSurface *s = b->surface; struct SBSurfaceBinding *w = s->gpu_writer;
    if (!w || w == b || (!w->dirty && w->seen_seq < s->seq)) return -1;
    int shared = one_alloc(w, b);                                   /* one GPU allocation: b already IS the writer's storage, nothing to copy */
    if (!shared) {
        if (!gpu_copy_on() || !same_storage(w, b)) return -1;
        struct op o = { b, OP_COPY, NULL, 0, w };
        if (with_group_context(b->group, op_run, &o)) return -1;
    }
    pthread_mutex_lock(&s->mutex);
    if (w->dirty) { ++s->seq; w->seen_seq = s->seq; }              /* new content, not in memory yet: mem_seq stays behind */
    b->seen_seq = s->seq;
    if (w->aliased || b->aliased) s->alias_seq = s->seq;          /* the shared storage holds this content */
    pthread_mutex_unlock(&s->mutex);
    if (w->aliased) alias_sync_seen(s); else if (b->aliased) sb_alias_publish(s->alias);
    if (w->dirty) { w->dirty = 0; __atomic_sub_fetch(&g_ndirty, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_dirty_gen, 1, __ATOMIC_RELAXED); }
    return 0;
}
static int refresh_binding(struct SBSurfaceBinding *b)    /* newest contents -> texture */
{
    struct __IOSurface *s = b->surface;
    if (s->mem_seq < s->seq) {                                       /* memory is behind the writer's texture */
        if (s->gpu_writer == b) { b->seen_seq = s->seq; return 0; }
        if (!copy_from_writer(b)) return 0;
        if (sb_iosurface_before_lock(s)) return -1;
    }
    if (b->aliased && s->alias_seq >= s->seq) { b->seen_seq = s->alias_seq; return 0; }    /* shared storage already holds the newest contents */
    if (gpu_copy_on()) {                                             /* another texture already has this upload: copy it on the GPU */
        int done = 0;
        pthread_mutex_lock(&g_bl);
        for (struct SBSurfaceBinding *q = s->bindings; q && !done; q = q->next_in_surface)
            if (q != b && !q->dirty && q->seen_seq >= s->seq && same_storage(q, b)) {
                struct op c = { b, OP_COPY, NULL, 0, q };
                if (with_group_context(b->group, op_run, &c)) break;
                b->seen_seq = s->seq; done = 1;
                if (b->aliased) { pthread_mutex_lock(&s->mutex); s->alias_seq = s->seq; pthread_mutex_unlock(&s->mutex); sb_alias_publish(s->alias); alias_sync_seen(s); }
            }
        pthread_mutex_unlock(&g_bl);
        if (done) return 0;
    }
    struct op o = { b, OP_REFRESH, NULL, 0 };
    int rc = with_group_context(b->group, op_run, &o);
    if (!rc) {
        if (b->aliased) { pthread_mutex_lock(&s->mutex); s->alias_seq = s->seq; pthread_mutex_unlock(&s->mutex); sb_alias_publish(s->alias); alias_sync_seen(s); }
        else b->seen_seq = s->seq;
    }
    return rc;
}

/* ---- bookkeeping ---- */
static struct SBSurfaceBinding *find_binding(struct sb_group *g, GLuint tex)
{
    for (struct SBSurfaceBinding *b = g->bindings; b; b = b->next_in_group) if (b->texture == tex) return b;
    return NULL;
}
static int g_nbind;                 /* live bindings in the whole process: lets draw hooks return at once when no IOSurface texture exists */
static void unlink_binding(struct SBSurfaceBinding *b)     /* group->lock held */
{
    struct SBSurfaceBinding **p = &b->group->bindings;
    while (*p && *p != b) p = &(*p)->next_in_group;
    if (b->dirty) { b->dirty = 0; __atomic_sub_fetch(&g_ndirty, 1, __ATOMIC_RELAXED); }
    if (*p) { *p = b->next_in_group; __atomic_sub_fetch(&g_nbind, 1, __ATOMIC_RELAXED); }
    struct __IOSurface *s = b->surface;
    pthread_mutex_lock(&s->mutex);
    for (struct SBSurfaceBinding **q = &s->bindings; *q; q = &(*q)->next_in_surface) if (*q == b) { *q = b->next_in_surface; break; }
    if (s->gpu_writer == b) { s->gpu_writer = NULL; SB_LOG("IOSurface %u: writer texture %u UNLINKED without pull\n", s->id, b->texture); }
    pthread_mutex_unlock(&s->mutex);
}
static void drop_binding(struct SBSurfaceBinding *b)
{
    struct sb_group *g = b->group;
    pthread_mutex_lock(&g_bl);
    pthread_mutex_lock(&g->lock); unlink_binding(b); pthread_mutex_unlock(&g->lock);
    CFRelease(b->surface); free(b);
    pthread_mutex_unlock(&g_bl);
}
void sb_iosurface_group_released(struct sb_group *g)
{
    pthread_mutex_lock(&g_bl);
    while (g->bindings) { struct SBSurfaceBinding *b = g->bindings; unlink_binding(b); CFRelease(b->surface); free(b); }
    pthread_mutex_unlock(&g_bl);
}
/* The last context of a group is about to go, and its textures with it: rendering that exists only there must reach memory. */
void sb_iosurface_group_closing(struct sb_group *g)
{
    pthread_mutex_lock(&g_bl);
    for (struct SBSurfaceBinding *b = g->bindings; b; b = b->next_in_group)
        if (b->surface->gpu_writer == b) sb_iosurface_before_lock(b->surface);
    pthread_mutex_unlock(&g_bl);
}
void sb_iosurface_destroying(struct __IOSurface *s) { if (s->alias) { sb_alias_release(s->alias); s->alias = NULL; } /* bindings retain the surface: none can exist here */ }

/* seq/mem_seq after the writer's texture was found to differ from memory */
static void mark_changed(struct __IOSurface *s) { pthread_mutex_lock(&s->mutex); ++s->seq; s->mem_seq = s->seq; pthread_mutex_unlock(&s->mutex); }

int sb_iosurface_before_lock(struct __IOSurface *s)
{
    pthread_mutex_lock(&s->mutex);
    struct SBSurfaceBinding *w = s->gpu_writer;
    pthread_mutex_unlock(&s->mutex);
    SB_LOG("IOSurface %u: lock, writer=%u\n", s->id, w ? w->texture : 0);
    if (!w) return 0;
    /* A CPU write newer than the writer's texture (and no GPU rendering since) must flow memory -> texture, never the reverse:
     * pulling the older texture would overwrite the CPU's newer data. */
    if (!w->dirty && w->seen_seq < s->seq) { refresh_binding(w); return 0; }
    /* Nothing was drawn/cleared/copied into the writer since its last pull (per-call hooks + the dispatcher write-set net), and memory is not
     * newer: memory is already current.  Skipping saves a full GPU->CPU read per CPU lock (~1.2 ms for a 1024x640 window).
     * SNOWBRIDGE_PULL_ALWAYS=1 restores the old always-pull behaviour (A/B, or if an unhooked write path is suspected). */
    static int always = -1; if (always < 0) { const char *nn = getenv("SNOWBRIDGE_NO_NOTE"); always = getenv("SNOWBRIDGE_PULL_ALWAYS") != NULL || (nn && !strcmp(nn, "aw")); }
    if (!always && !w->dirty && w->seen_seq >= s->seq && w->pulled_once && s->mem_seq >= s->seq) return 0;   /* mem_seq: a GPU copy may have left memory behind */
    struct op o = { w, OP_PULL, NULL, 0 };
    int rc = with_group_context(w->group, op_run, &o);
    SB_LOG("IOSurface %u: pull rc=%d changed=%d\n", s->id, rc, o.changed);
    if (rc) { SB_LOG("IOSurface %u: pulling GPU data failed\n", s->id); return -1; }
    if (o.changed && (w->dirty || s->mem_seq >= s->seq)) { mark_changed(s); w->seen_seq = s->seq; }
    else { pthread_mutex_lock(&s->mutex); s->mem_seq = s->seq; pthread_mutex_unlock(&s->mutex); }   /* only memory was behind */
    if (w->aliased) { pthread_mutex_lock(&s->mutex); s->alias_seq = s->seq; pthread_mutex_unlock(&s->mutex); alias_sync_seen(s); }   /* memory == shared storage now */
    w->pulled_once = 1;
    if (w->dirty) { w->dirty = 0; __atomic_sub_fetch(&g_ndirty, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_dirty_gen, 1, __ATOMIC_RELAXED); }
    return 0;
}
typedef void (*sb_subimage_fn)(GLuint, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, GLsizei, void *);
struct rect_read { struct SBSurfaceBinding *b; sb_subimage_fn fn; int x, y, w, h; unsigned char *dst; size_t bytes; };
static int rect_run(void *p)
{
    struct rect_read *r = p; struct pixstate st; pix_save(&st, 1);
    while (glGetError()) {}
    sb_group_wait_handoff(r->b->group);
    r->fn(r->b->texture, 0, r->x, r->y, 0, r->w, r->h, 1, r->b->format, r->b->type, (GLsizei)r->bytes, r->dst);
    int rc = glGetError() ? -1 : 0;
    pix_restore(&st); return rc;
}
const void *sb_iosurface_read_rect(struct __IOSurface *s, int x, int y, int w, int h)
{
    static sb_subimage_fn fn; static int state = -1;
    static __thread unsigned char *buf; static __thread size_t cap;
    if (state < 0) {
        const char *e = getenv("SNOWBRIDGE_GL_RECT_READ");
        if (gpu_copy_on() && !(e && !strcmp(e, "0")) && sb_probe_has_extension("GL_ARB_get_texture_sub_image"))
            fn = (sb_subimage_fn)eglGetProcAddress("glGetTextureSubImage");
        state = fn != NULL;
    }
    if (!state || x < 0 || y < 0 || w <= 0 || h <= 0) return NULL;
    const void *out = NULL;
    pthread_mutex_lock(&g_bl);
    struct SBSurfaceBinding *b = s->gpu_writer;
    if (b && !b->ycbcr && (b->dirty || s->mem_seq < s->seq) && (b->dirty || b->seen_seq >= s->seq) &&
        x + w <= b->width && y + h <= b->height && (size_t)w * h < (size_t)b->width * b->height) {
        size_t need = (size_t)w * h * b->bpp;
        if (need > cap) { free(buf); buf = malloc(need); cap = buf ? need : 0; }
        struct rect_read r = { b, fn, x, y, w, h, buf, need };
        double t0 = sb_now();
        if (buf && !with_group_context(b->group, rect_run, &r)) { out = buf; ++g_rects; g_rect_bytes += need; g_rect_ms += sb_now() - t0; }
    }
    pthread_mutex_unlock(&g_bl);
    return out;
}
void sb_iosurface_after_unlock(struct __IOSurface *s, int wrote)
{
    if (sb_debug_enabled()) SB_LOG("IOSurface %u: UNLOCK wrote=%d memory nz=%.1f%%\n", s->id, wrote, nz_pct(s->base, s->bpr * s->height));
    if (!wrote) return;
    pthread_mutex_lock(&s->mutex); ++s->seq; s->mem_seq = s->seq; pthread_mutex_unlock(&s->mutex);
    CGLContextObj cur = CGLGetCurrentContext();
    struct sb_group *cg = cur ? SB_CTX(cur)->group : NULL;
    pthread_mutex_lock(&g_bl);
    for (struct SBSurfaceBinding *b = s->bindings; b; b = b->next_in_surface) {
        if (b->group == cg) refresh_binding(b);
        else { pthread_mutex_lock(&b->group->lock); b->group->pending = 1; pthread_mutex_unlock(&b->group->lock); }
    }
    pthread_mutex_unlock(&g_bl);
}
void sb_iosurface_context_current(struct sb_ctx *c)
{
    struct sb_group *g = c->group;
    if (!__atomic_load_n(&g->pending, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g->lock); g->pending = 0; pthread_mutex_unlock(&g->lock);
    pthread_mutex_lock(&g_bl);
    for (struct SBSurfaceBinding *b = g->bindings; b; b = b->next_in_group)
        if (b->seen_seq < b->surface->seq && (b->surface->gpu_writer != b || !b->dirty)) refresh_binding(b);
    pthread_mutex_unlock(&g_bl);
}

static void reattach_fbos(GLuint tex);
static void detach_binding(struct SBSurfaceBinding *b, int redefine);
static void refresh_if_stale(struct SBSurfaceBinding *b);
/* ---- CGLTexImageIOSurface2D ---- */
CGLError CGLTexImageIOSurface2D(CGLContextObj ctx, GLenum target, GLenum internal, GLsizei width, GLsizei height,
    GLenum format, GLenum type, IOSurfaceRef surface, GLuint plane)
{
    if (!ctx || ctx != CGLGetCurrentContext()) return kCGLBadContext;
    if (!surface || target != GL_TEXTURE_RECTANGLE || plane != 0 || width <= 0 || height <= 0) return kCGLBadValue;
    struct sb_group *g = SB_CTX(ctx)->group;
    int ycbcr = format == 0x85B9 && (type == 0x85BA || type == 0x85BB);
    size_t bpp = ycbcr ? 2 : sb_pixel_bytes(format, type);
    if (!bpp || bpp != surface->bpe || (size_t)width > surface->bpr / bpp || (size_t)height > surface->height) return kCGLBadValue;
    GLint tex = 0; glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &tex);
    if (!tex) return kCGLBadValue;
    /* The compositor renders through GL_RGBA8 and samples through unsized GL_RGBA: the same 8-bit storage.  Name it once, so that
     * the two textures can be copied on the GPU. */
    if (gpu_copy_on() && internal == GL_RGBA && format == GL_BGRA && (type == GL_UNSIGNED_INT_8_8_8_8_REV || type == GL_UNSIGNED_BYTE)) internal = GL_RGBA8;
    /* Re-importing the same surface into the same texture with the same layout is an alias no-op on Apple (one memory).  Here it
     * must not redefine the storage: FBOs in other contexts keep rendering into the texture, and a redefinition from (possibly
     * stale) memory would discard GPU-rendered content and detach the writer.  Keep the binding (and its writer state). */
    {
        pthread_mutex_lock(&g->lock);
        struct SBSurfaceBinding *same = find_binding(g, (GLuint)tex);
        int keep = same && same->surface == (struct __IOSurface *)surface && same->internal == (GLenum)internal && same->format == format &&
                   same->type == type && same->width == width && same->height == height && !same->ycbcr == !ycbcr;
        pthread_mutex_unlock(&g->lock);
        if (keep) { SB_LOG("CGLTexImageIOSurface2D tex=%d surf=%u: identical re-import, keeping storage\n", tex, surface->id);
            pthread_mutex_lock(&g_bl); if (surface->gpu_writer != same) refresh_if_stale(same); pthread_mutex_unlock(&g_bl);   /* an import shows the surface as it is now */
            return kCGLNoError; }
    }
    /* One GPU allocation per surface shared by every group (sb_alias.c): RGBA8 / RGBA16F / RGBA32F rectangle textures only; anything else,
     * or a binding whose size/format differs from the surface's first aliased binding, takes the texture-per-binding path below. */
    GLenum afmt = internal == GL_RGBA ? GL_RGBA8 : (GLenum)internal;
    int will_alias = !ycbcr && (afmt == GL_RGBA8 || afmt == GL_RGBA16F || afmt == GL_RGBA32F) && sb_alias_available();
    /* The texture may hold the only copy of ANOTHER surface's rendering: save that before its storage is redefined.  (An immutable,
     * previously aliased name is re-created by the import, or made mutable below.) */
    {
        pthread_mutex_lock(&g_bl);
        pthread_mutex_lock(&g->lock); struct SBSurfaceBinding *was = find_binding(g, (GLuint)tex); pthread_mutex_unlock(&g->lock);
        if (was) detach_binding(was, 0);
        pthread_mutex_unlock(&g_bl);
    }
    /* Surface contents must be current in memory before they are copied into the new storage - unless the GPU can supply them. */
    int from_gpu = 0;
    if (!will_alias) {
        if (gpu_copy_on() && !ycbcr) {
            struct SBSurfaceBinding probe = { .group = g, .width = width, .height = height, .internal = internal, .format = format, .type = type };
            pthread_mutex_lock(&g_bl);
            struct SBSurfaceBinding *w = surface->gpu_writer;
            from_gpu = w && w->texture != (GLuint)tex && same_storage(w, &probe) && (w->dirty || w->seen_seq >= surface->seq);
            pthread_mutex_unlock(&g_bl);
        }
        if (!from_gpu && sb_iosurface_before_lock(surface)) return kCGLBadValue;
    }
    struct SBSurfaceBinding *b = calloc(1, sizeof(*b)); if (!b) return kCGLBadAlloc;
    b->group = g; b->surface = (struct __IOSurface *)CFRetain(surface); b->texture = (GLuint)tex;
    b->internal = internal; b->format = format; b->type = type; b->width = width; b->height = height;
    b->bpp = bpp; b->row_ok = surface->bpr % bpp == 0; b->ycbcr = ycbcr;
    pthread_mutex_lock(&surface->mutex);
    b->seen_seq = surface->seq;
    pthread_mutex_unlock(&surface->mutex);
    struct pixstate st; pix_save(&st, 1);
    GLenum prior = glGetError();
    int rc = 0, aliased = 0;
    if (will_alias) {
        int created = 0;
        pthread_mutex_lock(&surface->mutex);
        if (!surface->alias) { pthread_mutex_unlock(&surface->mutex); struct sb_alias *na = sb_alias_create(width, height, afmt);
            pthread_mutex_lock(&surface->mutex); if (na && !surface->alias) { surface->alias = na; surface->alias_seq = 0; na = NULL; created = 1; } if (na) sb_alias_release(na); }
        struct sb_alias *al = surface->alias; int ok = al && sb_alias_matches(al, width, height, afmt);
        pthread_mutex_unlock(&surface->mutex);
        if (ok) sb_alias_wait(al, NULL);                              /* before the import binds the storage */
        int imported = ok ? sb_alias_import(al, GL_TEXTURE_RECTANGLE, (GLuint)tex) : -1;
        if (imported >= 0) {
            aliased = 1; b->aliased = 1; if (imported == 1) reattach_fbos((GLuint)tex);
            /* Contents: a newer writer (its storage may be this very allocation) or newer memory; else what the storage holds is current. */
            pthread_mutex_lock(&g_bl);
            struct SBSurfaceBinding *w = surface->gpu_writer;
            if (w && (w->dirty || surface->mem_seq < surface->seq) && !copy_from_writer(b)) { /* done on the GPU / shared */ }
            else {
                if (w && (w->dirty || surface->mem_seq < surface->seq)) rc = sb_iosurface_before_lock(surface);
                if (!rc && (created || surface->alias_seq < surface->seq)) {
                    rc = upload_locked(b, 0);
                    if (!rc) { pthread_mutex_lock(&surface->mutex); surface->alias_seq = surface->seq; pthread_mutex_unlock(&surface->mutex); sb_alias_publish(al); }
                }
            }
            pthread_mutex_unlock(&g_bl);
            b->seen_seq = surface->seq;
        } else if (surface->alias && ok) SB_LOG("IOSurface %u: alias import failed, using per-texture storage\n", surface->id);
    }
    if (!aliased) {
        GLint immutable = 0; glGetTexParameteriv(GL_TEXTURE_RECTANGLE, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable);
        if (immutable) { sb_alias_unimport(GL_TEXTURE_RECTANGLE, (GLuint)tex); reattach_fbos((GLuint)tex); }
        if (will_alias && sb_iosurface_before_lock(surface)) rc = -1;
        else if (from_gpu) {
            glTexImage2D(GL_TEXTURE_RECTANGLE, 0, (GLint)internal, width, height, 0, format, type, NULL);
            rc = glGetError() ? -1 : 0;
            if (!rc && copy_from_writer(b)) { from_gpu = 0; rc = sb_iosurface_before_lock(surface); b->seen_seq = surface->seq; if (!rc) { glBindTexture(GL_TEXTURE_RECTANGLE, (GLuint)tex); rc = upload_locked(b, 1); } }
        } else rc = upload_locked(b, 1);
    }
    GLenum err = glGetError();
    pix_restore(&st);
    if (prior) { /* keep the application's earlier error visible */ }
    SB_LOG("CGLTexImageIOSurface2D tex=%d surf=%u %dx%d rc=%d err=0x%x\n", tex, surface->id, width, height, rc, err);
    if (rc || err) { CFRelease(b->surface); free(b); return kCGLBadValue; }
    pthread_mutex_lock(&g_bl);
    pthread_mutex_lock(&g->lock);
    struct SBSurfaceBinding *old = find_binding(g, (GLuint)tex);
    if (old) unlink_binding(old);
    b->next_in_group = g->bindings; g->bindings = b; __atomic_add_fetch(&g_nbind, 1, __ATOMIC_RELAXED);
    pthread_mutex_lock(&surface->mutex); b->next_in_surface = surface->bindings; surface->bindings = b; pthread_mutex_unlock(&surface->mutex);
    pthread_mutex_unlock(&g->lock);
    if (old) { CFRelease(old->surface); free(old); }
    pthread_mutex_unlock(&g_bl);
    return kCGLNoError;
}

/* ---- GL call hooks (installed as macros in <OpenGL/gl.h>, and returned by dlsym lookups) ---- */
static struct SBSurfaceBinding *current_binding(GLuint tex)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur || !tex) return NULL;
    struct sb_group *g = SB_CTX(cur)->group;
    if (!__atomic_load_n(&g->bindings, __ATOMIC_RELAXED)) return NULL;
    pthread_mutex_lock(&g->lock); struct SBSurfaceBinding *b = find_binding(g, tex); pthread_mutex_unlock(&g->lock);
    return b;
}
static int coherence_off(void) { static int v = -1; if (v < 0) { const char *e = getenv("SNOWBRIDGE_GL_COHERENCE"); v = e && !strcmp(e, "0"); } return v; }
static void refresh_if_stale(struct SBSurfaceBinding *b)
{
    if (!b || coherence_off()) return;
    struct __IOSurface *s = b->surface;
    /* A reader re-binding a texture of a surface another texture (maybe in another context) rendered into must see that
     * rendering: pull the dirty writer first (this bumps s->seq), then compare. */
    if (s->gpu_writer && s->gpu_writer != b && s->gpu_writer->dirty && copy_from_writer(b)) sb_iosurface_before_lock(s);
    if (b->seen_seq >= s->seq) return;
    if (s->gpu_writer && s->gpu_writer != b && copy_from_writer(b)) sb_iosurface_before_lock(s);   /* writer's newer data -> memory */
    if (b->seen_seq >= s->seq) return;
    GLint save = 0; glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &save);
    refresh_binding(b);
    glBindTexture(GL_TEXTURE_RECTANGLE, (GLuint)save);
}
static void note_alias_written(struct __IOSurface *s)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur || !s->alias) return;
    struct sb_ctx *c = SB_CTX(cur);
    for (int i = 0; i < c->n_alias_dirty; ++i) if (c->alias_dirty[i] == s->alias) return;
    if (c->n_alias_dirty < 8) c->alias_dirty[c->n_alias_dirty++] = sb_alias_retain(s->alias);
    else { for (int i = 0; i < 8; ++i) { sb_alias_publish(c->alias_dirty[i]); sb_alias_release(c->alias_dirty[i]); } c->n_alias_dirty = 0; c->alias_dirty[c->n_alias_dirty++] = sb_alias_retain(s->alias); }
}
/* producer side of the cross-group ordering: called at flush/finish/reply points of the executor with the producing context current */
void sb_iosurface_publish_current(void)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return;
    struct sb_ctx *c = SB_CTX(cur); if (!c->n_alias_dirty) return;
    for (int i = 0; i < c->n_alias_dirty; ++i) { sb_alias_publish(c->alias_dirty[i]); sb_alias_release(c->alias_dirty[i]); }
    c->n_alias_dirty = 0; __atomic_add_fetch(&g_dirty_gen, 1, __ATOMIC_RELAXED);      /* consumers re-check their sampled textures */
}
static void mark_writer(struct SBSurfaceBinding *b)
{
    if (!b || b->ycbcr || coherence_off()) return;           /* a converted YCbCr texture is read-only */
    struct __IOSurface *s = b->surface;
    if (!b->dirty) { b->dirty = 1; __atomic_add_fetch(&g_ndirty, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_dirty_gen, 1, __ATOMIC_RELAXED); }
    if (b->aliased) note_alias_written(s);
    if (s->gpu_writer == b) return;                           /* already the writer: nothing changes */
    if (b->seen_seq < s->seq) refresh_if_stale(b);
    SB_LOG("IOSurface %u: texture %u is now the GPU writer\n", s->id, b->texture);
    struct SBSurfaceBinding *old;
    pthread_mutex_lock(&s->mutex); old = s->gpu_writer; pthread_mutex_unlock(&s->mutex);
    /* bring the new writer up to date from the previous one before it takes over (through memory if the GPU cannot) */
    if (old && old != b && copy_from_writer(b)) sb_iosurface_before_lock(s);
    pthread_mutex_lock(&s->mutex); s->gpu_writer = b; pthread_mutex_unlock(&s->mutex);
}
static struct SBSurfaceBinding *bound_rect_binding(void)
{
    GLint t = 0; glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &t);
    return current_binding((GLuint)t);
}

/* A texture that is detached from its surface (deleted, or given new storage) may hold the only copy of GPU-rendered data:
 * the surface's memory is what every later CPU lock / re-import / other texture sees.  Pull it into memory first. */
/* glDeleteTextures + glBindTexture (what recreating an aliased/immutable texture name does) detaches it from the CURRENT framebuffers only;
 * re-attach it wherever this context's FBO table says it was attached (other contexts' FBOs keep the old object, as with any delete). */
static void reattach_fbos(GLuint tex)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return;
    struct sb_ctx *c = SB_CTX(cur); GLint draw = 0, read = 0; int any = 0;
    for (int i = 0; i < c->nfbos && !any; ++i) for (int a = 0; a < 8; ++a) if (c->fbos[i].tex[a] == tex) any = 1;
    if (!any) return;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw); glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    for (int i = 0; i < c->nfbos; ++i) for (int a = 0; a < 8; ++a) if (c->fbos[i].tex[a] == tex) {
        if (!glIsFramebuffer((GLuint)c->fbos[i].fbo)) continue;
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)c->fbos[i].fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + a, GL_TEXTURE_RECTANGLE, tex, 0);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw); glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    glGetError();
}
static void detach_binding(struct SBSurfaceBinding *b, int redefine)
{
    struct __IOSurface *s = b->surface;
    if (!coherence_off() && s->gpu_writer == b) {
        struct SBSurfaceBinding *heir = NULL;               /* another texture that already holds the same contents keeps them alive */
        if (gpu_copy_on() && !b->dirty) for (struct SBSurfaceBinding *o = s->bindings; o; o = o->next_in_surface)
            if (o != b && same_storage(o, b) && o->seen_seq >= s->seq) { heir = o; break; }
        if (!heir) for (struct SBSurfaceBinding *o = s->bindings; o; o = o->next_in_surface)
            if (o != b && one_alloc(o, b)) { heir = o; if (b->dirty && !o->dirty) { o->dirty = 1; __atomic_add_fetch(&g_ndirty, 1, __ATOMIC_RELAXED); } break; }
        if (heir) { pthread_mutex_lock(&s->mutex); s->gpu_writer = heir; pthread_mutex_unlock(&s->mutex); }
        else sb_iosurface_before_lock(s);
    }
    int aliased = b->aliased; GLuint tex = b->texture;
    drop_binding(b);
    if (aliased && redefine) { sb_alias_unimport(GL_TEXTURE_RECTANGLE, tex); reattach_fbos(tex); }   /* immutable storage -> ordinary texture object */
}
void sb_hook_glBindTexture(GLenum target, GLuint texture)
{
    /* Shared storage written by another group: wait for its published fence BEFORE the bind (GL only guarantees visibility for objects
     * bound or attached after the wait). */
    struct SBSurfaceBinding *bb = target == GL_TEXTURE_RECTANGLE && texture ? current_binding(texture) : NULL;
    if (bb && bb->aliased) sb_alias_wait(bb->surface->alias, NULL);
    glBindTexture(target, texture);
    if (bb) refresh_if_stale(bb);
}
void sb_hook_glDeleteTextures(GLsizei n, const GLuint *names)
{
    if (n > 0 && names) for (GLsizei i = 0; i < n; ++i) { struct SBSurfaceBinding *b = current_binding(names[i]); if (b) detach_binding(b, 0); sb_texattr_forget(names[i]); sb_apple_texture_deleted(names[i]); }
    glDeleteTextures(n, names);
}
void sb_hook_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border,
    GLenum format, GLenum type, const void *pixels)
{
    if (target == GL_TEXTURE_RECTANGLE) { struct SBSurfaceBinding *b = bound_rect_binding(); if (b) detach_binding(b, 1); }  /* new storage detaches */
    if (format == 0x85B9 /* GL_YCBCR_422_APPLE */) { sb_ycbcr_tex(0, target, level, internal, 0, 0, w, h, border, type, pixels); return; }
    struct sb_rb rb; if (sb_rb_begin(0, format, type, &rb)) return;
    glTexImage2D(target, level, internal, w, h, border, format, type, pixels);
    sb_rb_end(&rb);
    sb_zero_after_teximage(target, level, pixels);
}
void sb_hook_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
    GLenum format, GLenum type, const void *pixels)
{
    /* Take over as the writer BEFORE uploading: that brings the texture up to date from the previous writer, which would otherwise
     * overwrite the pixels uploaded here (tests/host-gl/coherence.c). */
    if (target == GL_TEXTURE_RECTANGLE) mark_writer(bound_rect_binding());
    if (format == 0x85B9) { sb_ycbcr_tex(1, target, level, 0, x, y, w, h, 0, type, pixels); return; }
    struct sb_rb rb; if (sb_rb_begin(0, format, type, &rb)) return;
    glTexSubImage2D(target, level, x, y, w, h, format, type, pixels);
    sb_rb_end(&rb);
}
void sb_hook_glCopyTexImage2D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h, GLint border)
{
    if (target == GL_TEXTURE_RECTANGLE) { struct SBSurfaceBinding *b = bound_rect_binding(); if (b) detach_binding(b, 1); }
    int depthish = internal == GL_DEPTH_COMPONENT || (internal >= 0x81A5 && internal <= 0x81A7) || internal == 0x8CAC || internal == 0x88F0 || internal == 0x8058 + 0x10000;
    /* Source pixels outside the read framebuffer are undefined for CopyTexImage: define zeroed storage, then copy only what exists. */
    if (!border && !depthish && w > 0 && h > 0 && (target == GL_TEXTURE_2D || target == GL_TEXTURE_RECTANGLE) && !getenv("SNOWBRIDGE_GL_NO_ZERO_TEXTURES")) {
        glTexImage2D(target, level, internal, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        sb_zero_after_teximage(target, level, NULL);
        glCopyTexSubImage2D(target, level, 0, 0, x, y, w, h);
        return;
    }
    glCopyTexImage2D(target, level, internal, x, y, w, h, border);
}
void sb_hook_glCopyTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (target == GL_TEXTURE_RECTANGLE) mark_writer(bound_rect_binding());       /* before the copy, as in glTexSubImage2D */
    glCopyTexSubImage2D(target, level, xo, yo, x, y, w, h);
}
/* Apple's GL creates the texture object when a name that was only glGenTextures'ed is attached to an FBO; desktop GL
 * (NVIDIA: strictly) raises GL_INVALID_OPERATION because a generated name is not yet an object.  Core Image attaches such names
 * (the failed attachment makes its blur pass render nothing).  Create the object with the target the attachment implies. */
static void ensure_texture_object(GLenum textarget, GLuint texture)
{
    if (!texture || glIsTexture(texture)) return;
    GLenum bind_target = textarget == GL_TEXTURE_RECTANGLE ? GL_TEXTURE_RECTANGLE : textarget == GL_TEXTURE_2D ? GL_TEXTURE_2D :
        (textarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) ? GL_TEXTURE_CUBE_MAP : 0;
    GLenum be = bind_target == GL_TEXTURE_RECTANGLE ? GL_TEXTURE_BINDING_RECTANGLE : bind_target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_CUBE_MAP;
    if (!bind_target) return;
    GLint prev = 0; glGetIntegerv(be, &prev);
    glBindTexture(bind_target, texture); glBindTexture(bind_target, (GLuint)prev);
}
static unsigned g_attach_gen = 1;          /* bumped by every FBO attachment change: invalidates the draw-target caches */
static void fbo_note_attach(GLenum target, GLenum attachment, GLuint texture);
static struct SBSurfaceBinding *current_binding(GLuint tex);
static void attach_hook(GLenum target, GLenum attachment, GLenum textarget, GLuint texture)
{
    if (textarget == GL_TEXTURE_RECTANGLE && texture) { struct SBSurfaceBinding *wb = current_binding(texture); if (wb && wb->aliased) sb_alias_wait(wb->surface->alias, NULL); }   /* before the attach */
    fbo_note_attach(target, attachment, texture);
    ensure_texture_object(textarget, texture);
    __atomic_add_fetch(&g_attach_gen, 1, __ATOMIC_RELAXED);
    /* attach != write: the texture becomes the surface's GPU writer only when something is drawn/cleared/copied into it */
    static int aw = -1; if (aw < 0) { const char *nn = getenv("SNOWBRIDGE_NO_NOTE"); aw = getenv("SNOWBRIDGE_ATTACH_WRITER") != NULL || (nn && !strcmp(nn, "aw")); }
    if (aw && texture && textarget == GL_TEXTURE_RECTANGLE) mark_writer(current_binding(texture));
}
/* Called (before) every draw/clear/copy: the IOSurface textures attached to the bound draw FBO become the writers. */
static void check_sampled_readers(void);
/* Per-context table fbo name -> colour-attachment textures, maintained by the attach/gen hooks (no GL queries on the draw path).
 * epoch = value of g_dirty_gen when the attached textures were last marked dirty/writer. */
static struct sb_fbo_att *fbo_entry(struct sb_ctx *c, GLint fbo, int create)
{
    for (int i = 0; i < c->nfbos; ++i) if (c->fbos[i].fbo == fbo) return &c->fbos[i];
    if (!create) return NULL;
    struct sb_fbo_att *e;
    if (c->nfbos < 16) e = &c->fbos[c->nfbos++];
    else { e = &c->fbos[(unsigned)(fbo) % 16]; }                             /* table full: evict by hash */
    memset(e, 0, sizeof *e); e->fbo = fbo; return e;
}
static void fbo_note_attach(GLenum target, GLenum attachment, GLuint texture)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return;
    struct sb_ctx *c = SB_CTX(cur);
    if (target == 0x8CA8 /* READ_FRAMEBUFFER */ || !c->draw_fbo) return;
    if (attachment < GL_COLOR_ATTACHMENT0 || attachment >= GL_COLOR_ATTACHMENT0 + 8) return;
    struct sb_fbo_att *e = fbo_entry(c, c->draw_fbo, texture != 0);
    if (!e) return;
    e->tex[attachment - GL_COLOR_ATTACHMENT0] = texture; e->epoch = 0;
}
static void bind_hook_record(GLenum target, GLuint fbo)
{
    if (target != 0x8D40 && target != 0x8CA9) return;                       /* GL_FRAMEBUFFER / GL_DRAW_FRAMEBUFFER */
    CGLContextObj cur = CGLGetCurrentContext(); if (cur) SB_CTX(cur)->draw_fbo = (int)fbo;
}
void sb_hook_glBindFramebufferEXT(GLenum target, GLuint fbo)
{
    typedef void (*fn)(GLenum, GLuint); static fn f; if (!f) { f = (fn)eglGetProcAddress("glBindFramebufferEXT"); if (!f) f = (fn)eglGetProcAddress("glBindFramebuffer"); }
    if (f) f(target, fbo); bind_hook_record(target, fbo);
}
void sb_hook_glBindFramebuffer(GLenum target, GLuint fbo)
{
    typedef void (*fn)(GLenum, GLuint); static fn f; if (!f) { f = (fn)eglGetProcAddress("glBindFramebuffer"); if (!f) f = (fn)eglGetProcAddress("glBindFramebufferEXT"); }
    if (f) f(target, fbo); bind_hook_record(target, fbo);
}
/* new framebuffer names start without attachments; a renderbuffer attachment replaces a texture one */
static void fbo_forget(struct sb_ctx *c, GLuint name) { for (int i = 0; i < c->nfbos; ++i) if (c->fbos[i].fbo == (GLint)name) memset(&c->fbos[i].tex, 0, sizeof c->fbos[i].tex), c->fbos[i].epoch = 0; }
static void gen_fbo_common(GLsizei n, GLuint *names)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur || n <= 0 || !names) return;
    for (GLsizei i = 0; i < n; ++i) fbo_forget(SB_CTX(cur), names[i]);
}
void sb_hook_glGenFramebuffersEXT(GLsizei n, GLuint *names)
{
    typedef void (*fn)(GLsizei, GLuint *); static fn f; if (!f) { f = (fn)eglGetProcAddress("glGenFramebuffersEXT"); if (!f) f = (fn)eglGetProcAddress("glGenFramebuffers"); }
    if (f) f(n, names); gen_fbo_common(n, names);
}
void sb_hook_glGenFramebuffers(GLsizei n, GLuint *names)
{
    typedef void (*fn)(GLsizei, GLuint *); static fn f; if (!f) { f = (fn)eglGetProcAddress("glGenFramebuffers"); if (!f) f = (fn)eglGetProcAddress("glGenFramebuffersEXT"); }
    if (f) f(n, names); gen_fbo_common(n, names);
}
void sb_hook_glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum rbtarget, GLuint rb)
{
    typedef void (*fn)(GLenum, GLenum, GLenum, GLuint); static fn f; if (!f) { f = (fn)eglGetProcAddress("glFramebufferRenderbufferEXT"); if (!f) f = (fn)eglGetProcAddress("glFramebufferRenderbuffer"); }
    if (f) f(target, attachment, rbtarget, rb); fbo_note_attach(target, attachment, 0);
    __atomic_add_fetch(&g_attach_gen, 1, __ATOMIC_RELAXED);
}
void sb_hook_glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum rbtarget, GLuint rb)
{
    typedef void (*fn)(GLenum, GLenum, GLenum, GLuint); static fn f; if (!f) { f = (fn)eglGetProcAddress("glFramebufferRenderbuffer"); if (!f) f = (fn)eglGetProcAddress("glFramebufferRenderbufferEXT"); }
    if (f) f(target, attachment, rbtarget, rb); fbo_note_attach(target, attachment, 0);
    __atomic_add_fetch(&g_attach_gen, 1, __ATOMIC_RELAXED);
}
void sb_hook_glFramebufferTexture(GLenum target, GLenum attachment, GLuint texture, GLint level)
{
    typedef void (*fn)(GLenum, GLenum, GLuint, GLint); static fn f; if (!f) f = (fn)eglGetProcAddress("glFramebufferTexture");
    if (f) f(target, attachment, texture, level); fbo_note_attach(target, attachment, texture);
    __atomic_add_fetch(&g_attach_gen, 1, __ATOMIC_RELAXED);
}
static int resolve_targets(struct sb_ctx *c, struct sb_fbo_att **out)
{
    *out = NULL; if (!c->draw_fbo) return 0;
    struct sb_fbo_att *e = fbo_entry(c, c->draw_fbo, 0);
    if (!e) return 0;
    *out = e;
    return e->epoch != __atomic_load_n(&g_dirty_gen, __ATOMIC_RELAXED);        /* 1 = attached textures need (re)marking */
}
void sb_iosurface_note_draw(void)
{
    static int off = -1; if (off < 0) off = getenv("SNOWBRIDGE_NO_NOTE") != NULL; if (off) return;
    if (!__atomic_load_n(&g_nbind, __ATOMIC_RELAXED)) return;
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur || coherence_off()) return;
    struct sb_ctx *c = SB_CTX(cur); struct sb_group *g = c->group;
    if (!__atomic_load_n(&g->bindings, __ATOMIC_RELAXED)) return;      /* no IOSurface textures in this group */
    struct sb_fbo_att *e;
    if (resolve_targets(c, &e)) {
        for (int i = 0; i < 8; ++i) if (e->tex[i]) { struct SBSurfaceBinding *b = current_binding(e->tex[i]); if (b) mark_writer(b); }
        e->epoch = __atomic_load_n(&g_dirty_gen, __ATOMIC_RELAXED);
    }
    check_sampled_readers();
}
/* Same marking after the fact (generic dispatcher safety net): the draw already happened, so never refresh b from memory here. */
void sb_iosurface_note_draw_after(void)
{
    static int off = -1; if (off < 0) off = getenv("SNOWBRIDGE_NO_NOTE") != NULL; if (off) return;
    if (!__atomic_load_n(&g_nbind, __ATOMIC_RELAXED)) return;
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur || coherence_off() || SB_CTX(cur)->in_begin) return;
    struct sb_ctx *c = SB_CTX(cur); struct sb_group *g = c->group;
    if (!__atomic_load_n(&g->bindings, __ATOMIC_RELAXED)) return;
    struct sb_fbo_att *e;
    if (!resolve_targets(c, &e)) return;
    for (int i = 0; i < 8; ++i) {
        if (!e->tex[i]) continue;
        struct SBSurfaceBinding *b = current_binding(e->tex[i]);
        if (!b || b->ycbcr) continue;
        struct __IOSurface *s = b->surface; if (!b->dirty) { b->dirty = 1; __atomic_add_fetch(&g_ndirty, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_dirty_gen, 1, __ATOMIC_RELAXED); }
        if (b->aliased) note_alias_written(s);                 /* producer fence at the next flush/finish/reply (the dispatcher net is the only marker for private attachments) */
        if (s->gpu_writer == b) continue;
        if (s->gpu_writer && one_alloc(s->gpu_writer, b)) { if (s->gpu_writer->dirty) { s->gpu_writer->dirty = 0; __atomic_sub_fetch(&g_ndirty, 1, __ATOMIC_RELAXED); } }
        else if (s->gpu_writer) sb_iosurface_before_lock(s);     /* previous writer's data -> memory before this one takes over */
        pthread_mutex_lock(&s->mutex); s->gpu_writer = b; pthread_mutex_unlock(&s->mutex);
        SB_LOG("IOSurface %u: texture %u is now the GPU writer (dispatcher safety net)\n", s->id, b->texture);
    }
    e->epoch = __atomic_load_n(&g_dirty_gen, __ATOMIC_RELAXED);
}
/* A reader that never re-binds: before a draw, sampled rect textures (units 0-3) whose surface has a dirty writer other than the
 * sampled texture are brought up to date (pull the writer, refresh the reader).  Runs only when some binding became dirty or was
 * pulled since this thread last looked (generation counter), not on every draw. */
static void check_sampled_readers(void)
{
    unsigned dg = __atomic_load_n(&g_dirty_gen, __ATOMIC_RELAXED);
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return;
    struct sb_ctx *x = SB_CTX(cur);
    /* A writer that is already dirty does not bump the generation when it is drawn into again; what has changed when its texture
     * is sampled next is the draw target, so look again then too.  Per context.  With shared storage a publish (which bumps the
     * generation) needs a wait even when nothing is dirty. */
    if ((dg == x->reader_gen && x->draw_fbo == x->reader_fbo) || (!__atomic_load_n(&g_ndirty, __ATOMIC_RELAXED) && !sb_alias_available())) return;
    x->reader_gen = dg; x->reader_fbo = x->draw_fbo;
    GLint unit = 0; glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    for (int u = 0; u < 4; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        GLint t = 0; glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &t);
        if (!t) continue;
        struct SBSurfaceBinding *b = current_binding((GLuint)t);
        if (!b || b->ycbcr) continue;
        struct __IOSurface *s = b->surface;
        if (b->aliased) { sb_alias_wait(s->alias, NULL); glBindTexture(GL_TEXTURE_RECTANGLE, (GLuint)t); }     /* re-bind after the wait */
        struct SBSurfaceBinding *w = s->gpu_writer;
        if (w && w != b && w->dirty && copy_from_writer(b)) sb_iosurface_before_lock(s);
        if (b->seen_seq < s->seq && s->gpu_writer != b) refresh_if_stale(b);
    }
    glActiveTexture((GLenum)unit);
}
void sb_hook_glClear(GLbitfield mask) { sb_iosurface_note_draw(); glClear(mask); }
void sb_hook_glDrawArrays(GLenum m, GLint f, GLsizei c) { sb_iosurface_note_draw(); glDrawArrays(m, f, c); }
void sb_hook_glDrawElements(GLenum m, GLsizei c, GLenum t, const void *i) { sb_iosurface_note_draw(); glDrawElements(m, c, t, i); }
void sb_hook_glDrawRangeElements(GLenum m, GLuint s_, GLuint e, GLsizei c, GLenum t, const void *i) { sb_iosurface_note_draw(); glDrawRangeElements(m, s_, e, c, t, i); }
void sb_hook_glCopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum t) { sb_iosurface_note_draw(); glCopyPixels(x, y, w, h, t); }
void sb_hook_glBlitFramebufferEXT(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter)
{
    sb_iosurface_note_draw();
    typedef void (*blit_fn)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    static blit_fn blit; if (!blit) { blit = (blit_fn)eglGetProcAddress("glBlitFramebufferEXT"); if (!blit) blit = (blit_fn)eglGetProcAddress("glBlitFramebuffer"); }
    if (blit) blit(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
}
void sb_hook_glRectf(GLfloat a, GLfloat b, GLfloat c, GLfloat d) { sb_iosurface_note_draw(); glRectf(a, b, c, d); }
void sb_hook_glRecti(GLint a, GLint b, GLint c, GLint d) { sb_iosurface_note_draw(); glRecti(a, b, c, d); }
void sb_hook_glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{ attach_hook(target, attachment, textarget, texture); glFramebufferTexture2D(target, attachment, textarget, texture, level); }
extern void *sb_glp_glFramebufferTexture2DEXT;
void sb_hook_glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    attach_hook(target, attachment, textarget, texture);
    if (sb_glp_glFramebufferTexture2DEXT) ((void (*)(GLenum, GLenum, GLenum, GLuint, GLint))sb_glp_glFramebufferTexture2DEXT)(target, attachment, textarget, texture, level);
    else glFramebufferTexture2D(target, attachment, textarget, texture, level);
    if (sb_debug_enabled()) {
        GLenum e = glGetError();
        if (e) { GLint fb = 0, r = 0, t2 = 0; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb); glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &r); glGetIntegerv(GL_TEXTURE_BINDING_2D, &t2);
            fprintf(stderr, "snowbridge-gl: FramebufferTexture2D(0x%x,0x%x,0x%x,tex=%u,level=%d) -> error 0x%x; fbo=%d isTexture=%d rect-bound=%d 2d-bound=%d\n", target, attachment, textarget, texture, level, e, fb, glIsTexture(texture), r, t2); glGetError(); }
    }
}
