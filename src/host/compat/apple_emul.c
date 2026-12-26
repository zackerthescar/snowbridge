/* SnowBridge compat: APPLE-extension entry points emulated on ARB/core equivalents.
 * Every emulation here is a faithful mapping, not a no-op: anything that cannot be mapped faithfully is left
 * unavailable (see sb-gl-apple.h) and therefore never advertised to the guest. */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include <unistd.h>
#include <time.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

/* GL_APPLE_vertex_array_object == GL_ARB_vertex_array_object (names, bind-creates, state set). */
void sb_emul_glBindVertexArrayAPPLE(GLuint a) { glBindVertexArray(a); }
/* EXT entry points with a core twin (see sb-gl-apple.h) */
void sb_emul_glBindBufferBaseEXT(GLenum t, GLuint i, GLuint b) { glBindBufferBase(t, i, b); }
void sb_emul_glTransformFeedbackVaryingsEXT(GLuint p, GLsizei n, const char *const *v, GLenum mode) { glTransformFeedbackVaryings(p, n, v, mode); }
void sb_emul_glBindBufferOffsetEXT(GLenum t, GLuint i, GLuint b, GLintptr offset)
{
    GLint size = 0;
    if (!b) { glBindBufferBase(t, i, 0); return; }
    glBindBuffer(t, b); glGetBufferParameteriv(t, GL_BUFFER_SIZE, &size);        /* the call binds the generic point too */
    glBindBufferRange(t, i, b, offset, size > offset ? (size - offset) & ~(GLsizeiptr)3 : 0);
}
void sb_emul_glFramebufferTextureFaceEXT(GLenum t, GLenum att, GLuint tex, GLint level, GLenum face) { glFramebufferTexture2D(t, att, face, tex, level); }
void sb_emul_glStencilFuncSeparateATI(GLenum front, GLenum back, GLint ref, GLuint mask)
{ glStencilFuncSeparate(GL_FRONT, front, ref, mask); glStencilFuncSeparate(GL_BACK, back, ref, mask); }
void sb_emul_glStencilOpSeparateATI(GLenum face, GLenum sf, GLenum dpf, GLenum dpp) { glStencilOpSeparate(face, sf, dpf, dpp); }
void sb_emul_glBindBufferRangeEXT(GLenum t, GLuint i, GLuint b, GLintptr o, GLsizeiptr n) { glBindBufferRange(t, i, b, o, n); }
void sb_emul_glBeginTransformFeedbackEXT(GLenum mode) { glBeginTransformFeedback(mode); }
void sb_emul_glEndTransformFeedbackEXT(void) { glEndTransformFeedback(); }
void sb_emul_glGetTransformFeedbackVaryingEXT(GLuint p, GLuint i, GLsizei bs, GLsizei *len, GLsizei *size, GLenum *type, char *name)
{ glGetTransformFeedbackVarying(p, i, bs, len, size, type, name); }
void sb_emul_glFramebufferTextureEXT(GLenum t, GLenum att, GLuint tex, GLint level) { glFramebufferTexture(t, att, tex, level); }
void sb_emul_glDeleteVertexArraysAPPLE(GLsizei n, const GLuint *a) { glDeleteVertexArrays(n, a); }
void sb_emul_glGenVertexArraysAPPLE(GLsizei n, GLuint *a) { glGenVertexArrays(n, a); }
GLboolean sb_emul_glIsVertexArrayAPPLE(GLuint a) { return glIsVertexArray(a); }
/* GL_APPLE_flush_buffer_range's FlushMappedBufferRangeAPPLE == glFlushMappedBufferRange(target, offset, length)
 * for buffers mapped with MAP_FLUSH_EXPLICIT. */
void sb_emul_glFlushMappedBufferRangeAPPLE(GLenum t, GLintptr o, GLsizeiptr s)
{
    /* The APPLE call is legal on an ordinary mapping (glMapBuffer); core only accepts an explicit-flush one.  An ordinary
     * mapping is uploaded whole at unmap, which covers the range. */
    GLint mapped = 0, access = 0;
    glGetBufferParameteriv(t, GL_BUFFER_MAPPED, &mapped);
    if (mapped) { glGetBufferParameteriv(t, GL_BUFFER_ACCESS_FLAGS, &access); if (!(access & GL_MAP_FLUSH_EXPLICIT_BIT)) return; }
    glFlushMappedBufferRange(t, o, s);
}
/* GL_APPLE_flush_buffer_range's two hints (serialized modify, flushing unmap) only permit the driver to do LESS work:
 * ignoring them (serialized, whole buffer at unmap) is correct. */
void sb_emul_glBufferParameteriAPPLE(GLenum target, GLenum pname, GLint param)
{
    (void)target; (void)param;
    if (pname != 0x8A12 && pname != 0x8A13) glHint(pname, GL_DONT_CARE);     /* raises GL_INVALID_ENUM */
}
/* GL_APPLE_flush_render: flush/finish the render without a swap. */
void sb_emul_glFlushRenderAPPLE(void) { glFlush(); }
void sb_emul_glFinishRenderAPPLE(void) { glFinish(); }

/* ---- GL_APPLE_fence on ARB_sync (GL 3.2): per share group name table; Set inserts a sync object into the
 * command stream, Test = zero-timeout client wait, Finish = blocking client wait. ---- */
struct sb_fence { GLuint name; GLsync sync; };      /* sync == 0: generated but not set */
static struct sb_group *cur_group(void) { CGLContextObj c = CGLGetCurrentContext(); return c ? SB_CTX(c)->group : NULL; }
static void gl_invalid_operation(void) { glEndConditionalRender(); }
static struct sb_fence *fence_find(struct sb_group *g, GLuint name)
{
    for (struct sb_fence *f = g->fences; f && f->name; ++f) if (f->name == name) return f;   /* NULL-name terminated */
    return NULL;
}
static void obj_pending_forget(struct sb_group *g);
void sb_apple_group_released(struct sb_group *g) { free(g->fences); g->fences = NULL; obj_pending_forget(g); }
void sb_emul_glGenFencesAPPLE(GLsizei n, GLuint *names)
{
    struct sb_group *g = cur_group(); if (!g) return;
    if (n < 0) { glDeleteTextures(-1, NULL); return; }
    pthread_mutex_lock(&g->lock);
    unsigned have = 0; while (g->fences && g->fences[have].name) ++have;
    struct sb_fence *t = realloc(g->fences, (have + (unsigned)n + 1) * sizeof(*t));
    if (!t) { pthread_mutex_unlock(&g->lock); return; }
    g->fences = t;
    for (GLsizei i = 0; i < n; ++i) { GLuint id = ++g->next_fence; t[have + i] = (struct sb_fence){ id, 0 }; names[i] = id; }
    t[have + n] = (struct sb_fence){ 0, 0 };
    pthread_mutex_unlock(&g->lock);
}
void sb_emul_glDeleteFencesAPPLE(GLsizei n, const GLuint *names)
{
    struct sb_group *g = cur_group(); if (!g) return;
    if (n < 0) { glDeleteTextures(-1, NULL); return; }
    pthread_mutex_lock(&g->lock);
    for (GLsizei i = 0; i < n; ++i) {
        struct sb_fence *f = fence_find(g, names[i]); if (!f) continue;
        if (f->sync) glDeleteSync(f->sync);
        struct sb_fence *e = f; while (e->name) ++e;           /* e = terminator */
        *f = *(e - 1); *(e - 1) = *e;                           /* swap-remove, keep terminator */
    }
    pthread_mutex_unlock(&g->lock);
}
void sb_emul_glSetFenceAPPLE(GLuint name)
{
    struct sb_group *g = cur_group(); if (!g) return;
    pthread_mutex_lock(&g->lock);
    struct sb_fence *f = fence_find(g, name);
    if (!f) { pthread_mutex_unlock(&g->lock); gl_invalid_operation(); return; }
    if (f->sync) glDeleteSync(f->sync);
    f->sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    pthread_mutex_unlock(&g->lock);
    glFlush();                                                  /* a fence that never reaches the GPU can never signal */
}
GLboolean sb_emul_glIsFenceAPPLE(GLuint name)
{
    struct sb_group *g = cur_group(); if (!g) return GL_FALSE;
    pthread_mutex_lock(&g->lock); GLboolean r = fence_find(g, name) != NULL; pthread_mutex_unlock(&g->lock); return r;
}
static GLboolean fence_wait(GLuint name, GLuint64 timeout)
{
    struct sb_group *g = cur_group(); if (!g) return GL_FALSE;
    pthread_mutex_lock(&g->lock);
    struct sb_fence *f = fence_find(g, name);
    GLsync s = f ? f->sync : 0;
    pthread_mutex_unlock(&g->lock);
    if (!f || !s) { gl_invalid_operation(); return GL_FALSE; }  /* unknown or never set */
    GLenum r = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, timeout);
    return r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
}
GLboolean sb_emul_glTestFenceAPPLE(GLuint name) { return fence_wait(name, 0); }
void sb_emul_glFinishFenceAPPLE(GLuint name) { fence_wait(name, ~(GLuint64)0 >> 1); }
#define SB_GL_FENCE_APPLE 0x8A0B
/* TestObject for non-fence objects: true once all commands issued before the *first* poll have completed. A fresh fence per
 * poll would never be signalled by the time it is tested (poll interval < GPU latency): a guest polling until TRUE would spin
 * forever.  So one pending sync per (object,name) is kept until it signals. */
/* One pending fence per (group, object, name), in a growable table.  Guests abandon entries (poll once, then delete/reuse/forget the object),
 * so: entries are dropped on glDeleteTextures and group release; signaled entries nobody has polled for a while are reaped; a stale entry
 * whose context did new work since its fence is re-armed ONCE (an old signaled fence must not answer TRUE for later work, yet polling must
 * converge); and FALSE can never repeat for ever: after 5 s, or if no entry/fence can be made, glFinish and answer TRUE. */
struct sb_obj { struct sb_group *g; GLenum object; GLuint name; GLsync sync; unsigned serial; int rearmed; double born, polled; };
static struct sb_obj *sb_objs; static unsigned sb_nobjs, sb_capobjs;
static pthread_mutex_t sb_obj_lock = PTHREAD_MUTEX_INITIALIZER;
unsigned sb_gl_work_serial;                      /* bumped by the executor for every command that can write (passthrough-opengl-host.c) */
static unsigned long sb_obj_rearms, sb_obj_reaped, sb_obj_forced;
static double sb_obj_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }
static int sb_obj_signaled(GLsync s) { GLenum r = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 0); return r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED; }
static int sb_obj_test_pending(void) { static int v = -1; if (v < 0) v = getenv("SNOWBRIDGE_TEST_OBJECT_PENDING") != NULL; return v; }  /* test: a new fence answers FALSE once */
/* test hooks (tests/host-gl/objects.c): the 5 s cap, a name whose fence never signals, and an artificially long glFinish */
static double sb_obj_cap_ms(void) { static double v = -1; if (v < 0) { const char *e = getenv("SNOWBRIDGE_TEST_OBJECT_CAP_MS"); v = e ? atof(e) : 5000; } return v; }
static unsigned sb_obj_test_stuck(void) { static long v = -1; if (v < 0) { const char *e = getenv("SNOWBRIDGE_TEST_OBJECT_STUCK_NAME"); v = e ? atol(e) : 0; } return (unsigned)v; }
static void sb_obj_test_finish_delay(void) { static int v = -1; if (v < 0) { const char *e = getenv("SNOWBRIDGE_TEST_OBJECT_FINISH_MS"); v = e ? atoi(e) : 0; } if (v > 0) usleep((useconds_t)v * 1000); }
static GLsync sb_obj_fence(void)
{
    GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    /* Submit it NOW.  A polling guest issues nothing else on this context, and on NVIDIA a zero-timeout wait with GL_SYNC_FLUSH_COMMANDS_BIT
     * did not get it submitted: WindowServer polled one such fence for 45 s while the screen stood still (a blocking wait returned at once). */
    if (s) glFlush();
    return s;
}
static void sb_obj_remove(unsigned i, int delete_sync) { if (delete_sync) glDeleteSync(sb_objs[i].sync); sb_objs[i] = sb_objs[--sb_nobjs]; }
/* test/diagnostic: table size and counters */
__attribute__((visibility("default"))) void SBTestObjectStats(unsigned *entries, unsigned long *rearms, unsigned long *reaped, unsigned long *forced)
{ pthread_mutex_lock(&sb_obj_lock); *entries = sb_nobjs; *rearms = sb_obj_rearms; *reaped = sb_obj_reaped; *forced = sb_obj_forced; pthread_mutex_unlock(&sb_obj_lock); }
GLboolean sb_emul_glTestObjectAPPLE(GLenum object, GLuint name)
{
    if (object == SB_GL_FENCE_APPLE) return fence_wait(name, 0);
    struct sb_group *g = cur_group(); if (!g) return GL_TRUE;
    double now = sb_obj_now(); unsigned serial = __atomic_load_n(&sb_gl_work_serial, __ATOMIC_RELAXED);
    int finish = 0;
    pthread_mutex_lock(&sb_obj_lock);
    unsigned i = 0; while (i < sb_nobjs && !(sb_objs[i].g == g && sb_objs[i].object == object && sb_objs[i].name == name)) ++i;
    GLboolean done = GL_FALSE;
    if (i < sb_nobjs) {
        struct sb_obj *e = &sb_objs[i];
        if (!e->rearmed && now - e->polled > 100 && serial != e->serial) {          /* abandoned and reused: the old fence does not cover the new work */
            GLsync s = sb_obj_fence();
            if (s) { glDeleteSync(e->sync); e->sync = s; e->serial = serial; e->rearmed = 1; e->born = now; ++sb_obj_rearms; }
        }
        e->polled = now;
        done = sb_obj_signaled(e->sync) && !(name && name == sb_obj_test_stuck());
        if (!done && now - e->born > sb_obj_cap_ms()) { finish = 1; done = GL_TRUE; ++sb_obj_forced; }
        if (done) sb_obj_remove(i, 1);
    } else {
        GLsync s = sb_obj_fence();
        done = s && !sb_obj_test_pending() && sb_obj_signaled(s);
        if (!done && s) {
            /* reap this group's signaled entries that nobody asked about for 2 s (only this group's syncs are valid in this context) */
            for (unsigned k = 0; k < sb_nobjs; ) if (sb_objs[k].g == g && now - sb_objs[k].polled > 2000 && sb_obj_signaled(sb_objs[k].sync)) { sb_obj_remove(k, 1); ++sb_obj_reaped; } else ++k;
            if (sb_nobjs == sb_capobjs) { unsigned nc = sb_capobjs ? sb_capobjs * 2 : 32; struct sb_obj *t = nc <= 65536 ? realloc(sb_objs, nc * sizeof(*t)) : NULL; if (t) { sb_objs = t; sb_capobjs = nc; } }
            if (sb_nobjs < sb_capobjs) sb_objs[sb_nobjs++] = (struct sb_obj){ g, object, name, s, serial, 0, now, now };
            else { glDeleteSync(s); finish = 1; done = GL_TRUE; ++sb_obj_forced; }
        } else if (s) glDeleteSync(s);
        else { finish = 1; done = GL_TRUE; ++sb_obj_forced; }
    }
    pthread_mutex_unlock(&sb_obj_lock);
    /* The entry is detached; wait for the GPU WITHOUT the lock: every guest process polls through this table, and one app's long job must
     * not stall the others (WindowServer). */
    if (finish) { sb_obj_test_finish_delay(); glFinish(); }
    return done;
}
/* the texture is gone: whatever was pending on its name must not answer for a later object with the same name */
void sb_apple_texture_deleted(GLuint name)
{
    if (!__atomic_load_n(&sb_nobjs, __ATOMIC_RELAXED)) return;
    struct sb_group *g = cur_group(); if (!g) return;
    pthread_mutex_lock(&sb_obj_lock);
    for (unsigned k = 0; k < sb_nobjs; ) if (sb_objs[k].g == g && sb_objs[k].object == GL_TEXTURE && sb_objs[k].name == name) sb_obj_remove(k, 1); else ++k;
    pthread_mutex_unlock(&sb_obj_lock);
}
void sb_emul_glFinishObjectAPPLE(GLenum object, GLint name)
{
    if (object == SB_GL_FENCE_APPLE) fence_wait((GLuint)name, ~(GLuint64)0 >> 1); else glFinish();
}

/* ---- version strings shown to the guest ----
 * The guest's GL frontend implements the OpenGL 2.1 (Legacy), 3.2 Core or 4.1 Core API surface that Apple's
 * drivers exposed; a legacy guest app that sees "4.6.0 NVIDIA" would believe entry points exist that its
 * framework cannot export.  The advertised version is therefore the profile's API level (never above what
 * the host context really provides), keeping the host driver's identification as suffix. */
#include <stdio.h>
#include <string.h>
const GLubyte *sb_hook_glGetString(GLenum name)
{
    const GLubyte *real = glGetString(name);
    if (!real || (name != GL_VERSION && name != GL_SHADING_LANGUAGE_VERSION && name != GL_EXTENSIONS)) return real;
    CGLContextObj cur = CGLGetCurrentContext();
    if (!cur) return real;
    struct sb_ctx *c = SB_CTX(cur);
    if (name == GL_EXTENSIONS) {
        /* Legacy-profile guests: the host's extensions plus the APPLE extensions this layer implements (and tests):
         * ycbcr_422 (CPU conversion), client_storage (no-op by definition for an indirect renderer),
         * texture_range (hint state), vertex_array_object (ARB VAO). */
        if (c->profile != kCGLOGLPVersion_Legacy) return real;
        if (!c->extension_string) {
            static const char extra[] = " GL_APPLE_ycbcr_422 GL_APPLE_client_storage GL_APPLE_texture_range GL_APPLE_vertex_array_object GL_APPLE_transform_hint";
            size_t n = strlen((const char *)real);
            c->extension_string = malloc(n + sizeof extra);
            if (!c->extension_string) return real;
            memcpy(c->extension_string, real, n);
            memcpy(c->extension_string + n, extra, sizeof extra);
        }
        return (const GLubyte *)c->extension_string;
    }
    int major = 0, minor = 0;
    const char *rv = (const char *)(name == GL_VERSION ? real : glGetString(GL_VERSION));
    if (rv) sscanf(rv, "%d.%d", &major, &minor);
    int profile = c->profile;
    int api_major = profile == kCGLOGLPVersion_Legacy ? 2 : profile == kCGLOGLPVersion_3_2_Core ? 3 : 4;
    int api_minor = profile == kCGLOGLPVersion_Legacy ? 1 : profile == kCGLOGLPVersion_3_2_Core ? 2 : 1;
    if (major * 10 + minor < api_major * 10 + api_minor) { api_major = major; api_minor = minor; }   /* never claim more than the host has */
    char *dst = name == GL_VERSION ? c->version_string : c->glsl_string;
    size_t cap = name == GL_VERSION ? sizeof c->version_string : sizeof c->glsl_string;
    if (name == GL_VERSION) {
        const char *suffix = rv ? strchr(rv, ' ') : NULL;
        char tail[128] = ""; if (suffix) snprintf(tail, sizeof tail, "%s", suffix + 1);
        for (char *p; (p = strstr(tail, "(Compatibility Profile) ")) || (p = strstr(tail, "(Core Profile) ")); )
            memmove(p, strchr(p, ')') + 2, strlen(strchr(p, ')') + 2) + 1);
        snprintf(dst, cap, "%d.%d %s", api_major, api_minor, tail);
    } else {
        /* GLSL: 2.1 -> 1.20, 3.2 -> 1.50, 4.1 -> 4.10 */
        int gm = api_major == 2 ? 1 : api_major == 3 ? 1 : 4, gn = api_major == 2 ? 20 : api_major == 3 ? 50 : 10;
        if (api_major == 2 && api_minor == 0) gn = 10;
        snprintf(dst, cap, "%d.%02d", gm, gn);
    }
    return (const GLubyte *)dst;
}

/* ---- Begin/End tracking: NVIDIA's EGL corrupts (and later crashes in eglDestroyContext) when a context is
 * unbound inside glBegin/glEnd, which macOS tolerates.  Track the bracket so CGLSetCurrentContext can refuse. */
void sb_iosurface_note_draw(void);
void sb_hook_glBegin(GLenum mode)
{ sb_iosurface_note_draw(); glBegin(mode); CGLContextObj c = CGLGetCurrentContext(); if (c) SB_CTX(c)->in_begin = 1; }
void sb_iosurface_note_draw(void);
void sb_hook_glEnd(void)
{ glEnd(); CGLContextObj c = CGLGetCurrentContext(); if (c) SB_CTX(c)->in_begin = 0; }

static void obj_pending_forget(struct sb_group *g)
{
    pthread_mutex_lock(&sb_obj_lock);
    for (unsigned k = 0; k < sb_nobjs; ) if (sb_objs[k].g == g) sb_obj_remove(k, 0); else ++k;   /* syncs die with the share group */
    pthread_mutex_unlock(&sb_obj_lock);
}
