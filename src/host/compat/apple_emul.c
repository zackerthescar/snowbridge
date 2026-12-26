/* SnowBridge compat: APPLE-extension entry points emulated on ARB/core equivalents.
 * Every emulation here is a faithful mapping, not a no-op: anything that cannot be mapped faithfully is left
 * unavailable (see sb-gl-apple.h) and therefore never advertised to the guest. */
#define _GNU_SOURCE 1
#include "sb-egl.h"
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
#define SB_OBJ_SLOTS 16
static struct { struct sb_group *g; GLenum object; GLuint name; GLsync sync; } sb_obj_pending[SB_OBJ_SLOTS];
static pthread_mutex_t sb_obj_lock = PTHREAD_MUTEX_INITIALIZER;
GLboolean sb_emul_glTestObjectAPPLE(GLenum object, GLuint name)
{
    if (object == SB_GL_FENCE_APPLE) return fence_wait(name, 0);
    struct sb_group *g = cur_group(); if (!g) return GL_TRUE;
    pthread_mutex_lock(&sb_obj_lock);
    int slot = -1, free_slot = -1;
    for (int i = 0; i < SB_OBJ_SLOTS; ++i) {
        if (sb_obj_pending[i].sync && sb_obj_pending[i].g == g && sb_obj_pending[i].object == object && sb_obj_pending[i].name == name) { slot = i; break; }
        if (!sb_obj_pending[i].sync && free_slot < 0) free_slot = i;
    }
    GLboolean done;
    if (slot < 0) {
        GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        GLenum r = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 0);
        done = r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
        if (done || free_slot < 0) glDeleteSync(s);            /* (no slot: degrade to the old per-call fence) */
        else sb_obj_pending[free_slot] = (typeof(sb_obj_pending[0])){ g, object, name, s };
    } else {
        GLenum r = glClientWaitSync(sb_obj_pending[slot].sync, 0, 0);
        done = r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
        if (done) { glDeleteSync(sb_obj_pending[slot].sync); sb_obj_pending[slot].sync = 0; }
    }
    pthread_mutex_unlock(&sb_obj_lock);
    return done;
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
    for (int i = 0; i < SB_OBJ_SLOTS; ++i) if (sb_obj_pending[i].g == g) sb_obj_pending[i].sync = 0;   /* syncs die with the share group */
    pthread_mutex_unlock(&sb_obj_lock);
}
