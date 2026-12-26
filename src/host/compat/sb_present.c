/* SnowBridge compat: GPU presentation hand-off to the QEMU device (src/device/sb-present.h).
 *
 * The device registers a consumer (SBPresentRegister).  The executor's display path (snowbridge-display-sender.h) hands sealed surface versions to
 * sb_present_submit(); a worker thread with its own EGL context waits for the producer's completion (callback), copies the aliased IOSurface
 * storage (sb_alias.c) with ONE GPU blit into one of three exportable slot textures, waits for that blit and calls consumer->present().  No CPU copy
 * happens on this path.  Slots are dma-bufs exported once per slot (eglExportDMABUFImageMESA); a consumer holds at most two, the third is
 * written next; when all are busy new frames are coalesced (dropped, the newest pending frame replaces older ones).
 * Surfaces that are not aliased (alias off / unsupported format) take a CPU upload into the slot (counted).
 * Environment: SNOWBRIDGE_PRESENT_TRACE=1 logs every publication.
 */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include "sb-alias.h"
#include "sb-iosurface-internal.h"
#include "../../device/sb-present.h"
#include <GL/gl.h>
#include <GL/glext.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>

#define SLOTS 3
struct slot {
    GLuint tex, fbo; EGLImage image; int fd[SB_PRESENT_MAX_PLANES]; int planes; uint32_t offset[4], stride[4], fourcc; uint64_t modifier;
    uint64_t buffer_id; int state;              /* 0 free, 1 being written, 2 held by the consumer */
    uint64_t serial; int w, h;
};
struct job { struct __IOSurface *surface; void *token; int (*wait)(void *token); void (*done)(void *token); int w, h; uint64_t guest_offset; uint32_t guest_pitch; uint64_t ticket; struct job *next; };
struct imported { struct sb_alias *alias; GLuint tex; struct imported *next; };

static struct {
    pthread_mutex_t lock; pthread_cond_t cv;
    struct SBPresentConsumer consumer; int registered;
    pthread_t thread; int running, stop;
    EGLContext ctx; struct slot slots[SLOTS]; int slot_w, slot_h; uint64_t next_buffer_id, next_serial;
    struct job *head, *tail; int queued;
    struct imported *imports;
    GLuint src_fbo;
    unsigned long frames, coalesced, cpu_fallbacks, reads;
    struct read_req { uint64_t serial; void *dst; uint32_t pitch; void (*done)(void *, int); void *opaque; struct read_req *next; } *reads_q;
    int mirror;
} P = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

static PFNEGLEXPORTDMABUFIMAGEQUERYMESAPROC p_query; static PFNEGLEXPORTDMABUFIMAGEMESAPROC p_export;
static int trace(void) { static int v = -1; if (v < 0) v = getenv("SNOWBRIDGE_PRESENT_TRACE") != NULL; return v; }

static void free_slot(struct slot *s)
{
    EGLDisplay d = sb_egl_display();
    for (int i = 0; i < s->planes; ++i) if (s->fd[i] >= 0) close(s->fd[i]);
    if (s->image) eglDestroyImage(d, s->image);
    if (s->fbo) glDeleteFramebuffers(1, &s->fbo);
    if (s->tex) glDeleteTextures(1, &s->tex);
    memset(s, 0, sizeof *s);
}
static int make_slots(int w, int h)
{
    EGLDisplay d = sb_egl_display();
    for (int i = 0; i < SLOTS; ++i) {
        struct slot *s = &P.slots[i]; memset(s, 0, sizeof *s);
        for (int k = 0; k < 4; ++k) s->fd[k] = -1;
        glGenTextures(1, &s->tex); glBindTexture(GL_TEXTURE_2D, s->tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glClearTexImage(s->tex, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glGenFramebuffers(1, &s->fbo); glBindFramebuffer(GL_FRAMEBUFFER, s->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->tex, 0);
        EGLAttrib at[] = { EGL_GL_TEXTURE_LEVEL, 0, EGL_NONE };
        s->image = eglCreateImage(d, P.ctx, EGL_GL_TEXTURE_2D, (EGLClientBuffer)(uintptr_t)s->tex, at);
        EGLuint64KHR mod = 0; int fourcc = 0, np = 0; EGLint strides[4] = { 0 }, offs[4] = { 0 };
        if (!s->image || !p_query(d, s->image, &fourcc, &np, &mod) || np < 1 || np > SB_PRESENT_MAX_PLANES || !p_export(d, s->image, s->fd, strides, offs)) {
            fprintf(stderr, "snowbridge-gl: presentation: dma-buf export failed (image=%p)\n", (void *)s->image);
            for (int j = 0; j <= i; ++j) free_slot(&P.slots[j]); return -1;
        }
        s->planes = np; s->fourcc = (uint32_t)fourcc; s->modifier = mod; for (int k = 0; k < np; ++k) { s->stride[k] = (uint32_t)strides[k]; s->offset[k] = (uint32_t)offs[k]; }
        s->buffer_id = ++P.next_buffer_id; s->w = w; s->h = h;
    }
    glFinish(); P.slot_w = w; P.slot_h = h; return 0;
}
static GLuint import_alias(struct sb_alias *a)
{
    for (struct imported *i = P.imports; i; i = i->next) if (i->alias == a) return i->tex;
    GLuint t = 0; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_RECTANGLE, t);
    if (sb_alias_import(a, GL_TEXTURE_RECTANGLE, t) < 0) { glDeleteTextures(1, &t); return 0; }
    struct imported *i = calloc(1, sizeof *i); if (!i) { glDeleteTextures(1, &t); return 0; }
    i->alias = sb_alias_retain(a); i->tex = t; i->next = P.imports; P.imports = i; return t;
}
static void trim_imports(void)      /* keep the import cache bounded: surfaces come and go (drawables are recreated on resize) */
{
    int n = 0; for (struct imported *i = P.imports; i; i = i->next) ++n;
    while (n > 16) { struct imported **pp = &P.imports; while ((*pp)->next) pp = &(*pp)->next; struct imported *v = *pp; *pp = NULL;
        glDeleteTextures(1, &v->tex); sb_alias_release(v->alias); free(v); --n; }
}
static struct slot *find_slot_serial(uint64_t serial) { for (int i = 0; i < SLOTS; ++i) if (P.slots[i].state && P.slots[i].serial == serial) return &P.slots[i]; return NULL; }

static void run_job(struct job *j)
{
    int ok = j->wait ? j->wait(j->token) : 1;                   /* producer completion (GL sync in the producer's share group), bounded by the caller */
    if (!ok) { if (j->done) j->done(j->token); return; }
    eglMakeCurrent(sb_egl_display(), EGL_NO_SURFACE, EGL_NO_SURFACE, P.ctx);       /* the wait callback may have switched this thread's context */
    pthread_mutex_lock(&P.lock);
    if (!P.registered) { pthread_mutex_unlock(&P.lock); if (j->done) j->done(j->token); return; }
    if (P.slot_w != j->w || P.slot_h != j->h) {                  /* resolution change: new slot set once the consumer released the old ones */
        int busy = 0; for (int i = 0; i < SLOTS; ++i) if (P.slots[i].state) busy = 1;
        if (busy) { ++P.coalesced; pthread_mutex_unlock(&P.lock); if (j->done) j->done(j->token); return; }
        for (int i = 0; i < SLOTS; ++i) free_slot(&P.slots[i]); P.slot_w = P.slot_h = 0;
    }
    pthread_mutex_unlock(&P.lock);
    if (!P.slot_w && make_slots(j->w, j->h)) { if (j->done) j->done(j->token); return; }
    pthread_mutex_lock(&P.lock);
    struct slot *s = NULL; for (int i = 0; i < SLOTS && !s; ++i) if (!P.slots[i].state) s = &P.slots[i];
    if (!s) { ++P.coalesced; pthread_mutex_unlock(&P.lock); if (j->done) j->done(j->token); return; }          /* consumer holds everything: drop this frame */
    s->state = 1; pthread_mutex_unlock(&P.lock);
    struct sb_alias *al = j->surface ? j->surface->alias : NULL; GLuint src = 0;
    if (al && sb_alias_matches(al, j->w, j->h, GL_RGBA8)) src = import_alias(al);
    if (src) {
        sb_alias_wait(al, NULL);                                  /* server-side: the producer's published work precedes our read */
        if (!P.src_fbo) glGenFramebuffers(1, &P.src_fbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, P.src_fbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, src, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->fbo);
        glBlitFramebuffer(0, 0, j->w, j->h, 0, 0, j->w, j->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);       /* row 0 = top of the screen on both sides: no flip */
    } else if (j->surface) {                                      /* not aliased: one CPU upload (pull first so memory is current) */
        ++P.cpu_fallbacks;
        sb_iosurface_before_lock(j->surface);
        glBindTexture(GL_TEXTURE_2D, s->tex); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(j->surface->bpr / 4));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, j->w, j->h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, j->surface->base); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }
    glFinish();                                                   /* the consumer gets only finished frames */
    glGetError();
    trim_imports();
    pthread_mutex_lock(&P.lock);
    s->serial = ++P.next_serial; s->state = 2; ++P.frames;
    struct SBFrame f; memset(&f, 0, sizeof f);
    f.struct_size = sizeof f; f.y0_top = 1; f.buffer_id = s->buffer_id; f.serial = s->serial; f.width = (uint32_t)j->w; f.height = (uint32_t)j->h;
    f.fourcc = s->fourcc; f.num_planes = (uint32_t)s->planes; f.modifier = s->modifier; f.guest_offset = j->guest_offset; f.guest_pitch = j->guest_pitch;
    for (int i = 0; i < SB_PRESENT_MAX_PLANES; ++i) { f.fd[i] = i < s->planes ? s->fd[i] : -1; f.offset[i] = s->offset[i]; f.stride[i] = s->stride[i]; }
    struct SBPresentConsumer c = P.consumer; int reg = P.registered;
    pthread_mutex_unlock(&P.lock);
    if (trace()) fprintf(stderr, "snowbridge-gl: present serial %llu buffer %llu %dx%d (%s)\n", (unsigned long long)f.serial, (unsigned long long)f.buffer_id, j->w, j->h, src ? "GPU blit" : "CPU upload");
    if (reg && c.present) c.present(c.opaque, &f);               /* may call SBPresentRelease synchronously */
    if (j->done) j->done(j->token);
}
static void serve_reads(void)
{
    for (;;) {
        pthread_mutex_lock(&P.lock); struct read_req *r = P.reads_q; if (r) P.reads_q = r->next;
        struct slot *s = r ? find_slot_serial(r->serial) : NULL; pthread_mutex_unlock(&P.lock);
        if (!r) return;
        int ok = 0;
        if (s && s->state == 2) {
            uint8_t *tmp = malloc((size_t)s->w * s->h * 4);
            if (tmp) { glBindTexture(GL_TEXTURE_2D, s->tex); glPixelStorei(GL_PACK_ALIGNMENT, 1); glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_BYTE, tmp);
                for (int y = 0; y < s->h; ++y) memcpy((uint8_t *)r->dst + (size_t)y * r->pitch, tmp + (size_t)y * s->w * 4, (size_t)s->w * 4);
                free(tmp); ok = !glGetError(); }
            ++P.reads;
        }
        if (r->done) r->done(r->opaque, ok);
        free(r);
    }
}
static void *worker(void *arg)
{
    (void)arg; pthread_setname_np(pthread_self(), "sb-present");
    eglMakeCurrent(sb_egl_display(), EGL_NO_SURFACE, EGL_NO_SURFACE, P.ctx);
    pthread_mutex_lock(&P.lock);
    for (;;) {
        while (!P.stop && !P.head && !P.reads_q) pthread_cond_wait(&P.cv, &P.lock);
        if (P.stop) break;
        if (P.reads_q) { pthread_mutex_unlock(&P.lock); serve_reads(); pthread_mutex_lock(&P.lock); continue; }
        struct job *j = P.head; P.head = j->next; if (!P.head) P.tail = NULL; --P.queued;
        pthread_mutex_unlock(&P.lock); run_job(j); if (j->surface) CFRelease(j->surface); free(j); pthread_mutex_lock(&P.lock);
    }
    pthread_mutex_unlock(&P.lock);
    return NULL;
}

/* ---------------------------------------------------------------- exported ABI */
__attribute__((visibility("default")))
int SBPresentRegister(const struct SBPresentConsumer *consumer)
{
    pthread_mutex_lock(&P.lock);
    if (!consumer) {                                              /* unregister: stop the worker, drop jobs, release slots; synchronous */
        int was = P.running; P.registered = 0; P.stop = 1; pthread_cond_broadcast(&P.cv); pthread_mutex_unlock(&P.lock);
        if (was) {
            pthread_join(P.thread, NULL);
            eglMakeCurrent(sb_egl_display(), EGL_NO_SURFACE, EGL_NO_SURFACE, P.ctx);
            while (P.head) { struct job *j = P.head; P.head = j->next; if (j->done) j->done(j->token); if (j->surface) CFRelease(j->surface); free(j); }
            while (P.reads_q) { struct read_req *r = P.reads_q; P.reads_q = r->next; if (r->done) r->done(r->opaque, 0); free(r); }
            while (P.imports) { struct imported *i = P.imports; P.imports = i->next; glDeleteTextures(1, &i->tex); sb_alias_release(i->alias); free(i); }
            for (int i = 0; i < SLOTS; ++i) free_slot(&P.slots[i]);
            if (P.src_fbo) glDeleteFramebuffers(1, &P.src_fbo), P.src_fbo = 0;
            glFinish(); eglMakeCurrent(sb_egl_display(), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(sb_egl_display(), P.ctx); P.ctx = EGL_NO_CONTEXT; P.running = 0; P.stop = 0; P.slot_w = P.slot_h = 0; P.queued = 0;
        }
        return 0;
    }
    if (P.running) { pthread_mutex_unlock(&P.lock); return EBUSY; }
    EGLDisplay d = sb_egl_display();
    if (d == EGL_NO_DISPLAY) { pthread_mutex_unlock(&P.lock); return ENODEV; }
    const char *ee = eglQueryString(d, EGL_EXTENSIONS);
    if (!ee || !strstr(ee, "EGL_MESA_image_dma_buf_export")) { pthread_mutex_unlock(&P.lock); return ENOTSUP; }
    p_query = (void *)eglGetProcAddress("eglExportDMABUFImageQueryMESA"); p_export = (void *)eglGetProcAddress("eglExportDMABUFImageMESA");
    if (!p_query || !p_export) { pthread_mutex_unlock(&P.lock); return ENOTSUP; }
    /* the presenter's context and its first dma-buf export are created HERE, before returning (the device's atexit teardown order depends on it) */
    P.ctx = sb_create_shared_egl_context(EGL_NO_CONTEXT);
    if (P.ctx == EGL_NO_CONTEXT) { pthread_mutex_unlock(&P.lock); return ENODEV; }
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, P.ctx);
    GLuint t = 0; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
    EGLAttrib at[] = { EGL_GL_TEXTURE_LEVEL, 0, EGL_NONE };
    EGLImage im = eglCreateImage(d, P.ctx, EGL_GL_TEXTURE_2D, (EGLClientBuffer)(uintptr_t)t, at);
    int fourcc = 0, np = 0; EGLuint64KHR mod = 0; int ok = im && p_query(d, im, &fourcc, &np, &mod);
    if (im) eglDestroyImage(d, im); glDeleteTextures(1, &t); glFinish();
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (!ok) { eglDestroyContext(d, P.ctx); P.ctx = EGL_NO_CONTEXT; pthread_mutex_unlock(&P.lock); return ENOTSUP; }
    P.consumer = *consumer; P.registered = 1; P.stop = 0; P.running = 1; P.slot_w = P.slot_h = 0;
    if (pthread_create(&P.thread, NULL, worker, NULL)) { P.running = 0; P.registered = 0; eglDestroyContext(d, P.ctx); P.ctx = EGL_NO_CONTEXT; pthread_mutex_unlock(&P.lock); return EAGAIN; }
    pthread_mutex_unlock(&P.lock);
    fprintf(stderr, "snowbridge-gl: GPU presentation consumer registered (dma-buf fourcc 0x%x modifier 0x%llx)\n", fourcc, (unsigned long long)mod);
    return 0;
}
__attribute__((visibility("default")))
void SBPresentRelease(uint64_t serial)
{
    pthread_mutex_lock(&P.lock); struct slot *s = find_slot_serial(serial); if (s && s->state == 2) s->state = 0; pthread_cond_broadcast(&P.cv); pthread_mutex_unlock(&P.lock);
}
__attribute__((visibility("default")))
int SBPresentRead(uint64_t serial, void *dst, uint32_t dst_pitch, void (*done)(void *opaque, int ok), void *opaque)
{
    pthread_mutex_lock(&P.lock);
    struct slot *s = find_slot_serial(serial);
    if (!P.running || !s || s->state != 2 || dst_pitch < (uint32_t)s->w * 4) { pthread_mutex_unlock(&P.lock); return EINVAL; }
    struct read_req *r = calloc(1, sizeof *r); if (!r) { pthread_mutex_unlock(&P.lock); return ENOMEM; }
    r->serial = serial; r->dst = dst; r->pitch = dst_pitch; r->done = done; r->opaque = opaque;
    struct read_req **pp = &P.reads_q; while (*pp) pp = &(*pp)->next; *pp = r;
    pthread_cond_signal(&P.cv); pthread_mutex_unlock(&P.lock); return 0;
}
__attribute__((visibility("default")))
void SBPresentSetMirror(int on) { __atomic_store_n(&P.mirror, !!on, __ATOMIC_RELAXED); }

/* ---------------------------------------------------------------- executor side */
int sb_present_active(void) { return __atomic_load_n(&P.registered, __ATOMIC_ACQUIRE); }
int sb_present_mirror_wanted(void) { return __atomic_load_n(&P.mirror, __ATOMIC_RELAXED); }
/* the guest's presentation service went away (connection closed / context lost): tell the consumer once */
void sb_present_stopped(void)
{
    pthread_mutex_lock(&P.lock); struct SBPresentConsumer c = P.consumer; int reg = P.registered; pthread_mutex_unlock(&P.lock);
    if (reg && c.stopped) c.stopped(c.opaque);
}
/* 1 when a new frame can be accepted without waiting (READY back-pressure): a slot is free and nothing is queued */
int sb_present_ready(void)
{
    pthread_mutex_lock(&P.lock); int free = 0; for (int i = 0; i < SLOTS; ++i) if (!P.slots[i].state) ++free;
    int ready = P.registered && (!P.slot_w || free > 0) && P.queued < 2; pthread_mutex_unlock(&P.lock); return ready;
}
/* Queue a frame; ownership of `surface` (retained here) and `token` passes to the worker, which calls done(token) when finished or dropped.
 * Returns the ticket, or 0 when no consumer is registered. */
uint64_t sb_present_submit(struct __IOSurface *surface, int w, int h, uint64_t guest_offset, uint32_t guest_pitch, void *token, int (*wait)(void *), void (*done)(void *))
{
    static uint64_t ticket;
    struct job *j = calloc(1, sizeof *j); if (!j) return 0;
    j->surface = surface ? (struct __IOSurface *)CFRetain(surface) : NULL; j->token = token; j->wait = wait; j->done = done; j->w = w; j->h = h;
    j->guest_offset = guest_offset; j->guest_pitch = guest_pitch;
    pthread_mutex_lock(&P.lock);
    if (!P.registered) { pthread_mutex_unlock(&P.lock); if (j->surface) CFRelease(j->surface); free(j); return 0; }
    if (P.queued >= 2) {                                           /* coalesce: the newest frame replaces the oldest queued one */
        struct job *old = P.head; P.head = old->next; if (!P.head) P.tail = NULL; --P.queued; ++P.coalesced;
        pthread_mutex_unlock(&P.lock); if (old->done) old->done(old->token); if (old->surface) CFRelease(old->surface); free(old); pthread_mutex_lock(&P.lock);
    }
    j->ticket = ++ticket; if (P.tail) P.tail->next = j; else P.head = j; P.tail = j; ++P.queued;
    pthread_cond_signal(&P.cv); uint64_t t = j->ticket; pthread_mutex_unlock(&P.lock); return t;
}
void sb_present_stats(char *buf, size_t n)
{ snprintf(buf, n, "present: frames=%lu coalesced=%lu cpu_fallbacks=%lu reads=%lu", P.frames, P.coalesced, P.cpu_fallbacks, P.reads); }
