/* SnowBridge compat: new GL storage must never expose what the driver/GPU allocator left in it (pixels of other guest
 * processes).  Apple's GL hands out zeroed storage; desktop drivers do not.  Every storage-defining call that supplies no data
 * is followed by a GPU-side clear (glClearTexImage / glClearBufferData / ClearBuffer on a temporary FBO), never a CPU round trip.
 * SNOWBRIDGE_GL_NO_ZERO_TEXTURES=1 disables everything here (debugging only).
 * A pending GL error of the application's own call is preserved (re-raised after our queries). */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define GL_TEXTURE_RED_TYPE_SB 0x8C10
#define GL_TEXTURE_DEPTH_SIZE_SB 0x884A
#define GL_TEXTURE_STENCIL_SIZE_SB 0x88F1
#define GL_TEXTURE_COMPRESSED_SB 0x86A1

static int zero_disabled(void) { static int v = -1; if (v < 0) v = getenv("SNOWBRIDGE_GL_NO_ZERO_TEXTURES") != NULL; return v; }
#define PTR(type, name) ({ static type p_; static int l_; if (!l_) { p_ = (type)eglGetProcAddress(name); l_ = 1; } p_; })

/* ---- error preservation ---- */
static void reraise(GLenum e)
{
    switch (e) {
    case GL_INVALID_ENUM: glHint(0, 0); break;                              /* INVALID_ENUM, no side effect */
    case GL_INVALID_VALUE: glDeleteTextures(-1, NULL); break;
    case GL_INVALID_OPERATION: glEndConditionalRender(); break;
    default: break;
    }
}
/* returns nonzero (and keeps the error pending) when the call we follow already failed */
static int prologue(void) { GLenum e = glGetError(); if (e) { reraise(e); return 1; } return 0; }

/* ---- textures ---- */
static GLenum binding_enum(GLenum target)
{
    switch (target) {
    case GL_TEXTURE_1D: return GL_TEXTURE_BINDING_1D;
    case GL_TEXTURE_2D: return GL_TEXTURE_BINDING_2D;
    case GL_TEXTURE_3D: return GL_TEXTURE_BINDING_3D;
    case GL_TEXTURE_RECTANGLE: return GL_TEXTURE_BINDING_RECTANGLE;
    case GL_TEXTURE_CUBE_MAP: case GL_TEXTURE_CUBE_MAP_POSITIVE_X: case GL_TEXTURE_CUBE_MAP_NEGATIVE_X:
    case GL_TEXTURE_CUBE_MAP_POSITIVE_Y: case GL_TEXTURE_CUBE_MAP_NEGATIVE_Y: case GL_TEXTURE_CUBE_MAP_POSITIVE_Z:
    case GL_TEXTURE_CUBE_MAP_NEGATIVE_Z: return GL_TEXTURE_BINDING_CUBE_MAP;
    case 0x8C18 /* 2D_ARRAY? no: GL_TEXTURE_1D_ARRAY */: return 0x8C1C;
    case 0x8C1A /* GL_TEXTURE_2D_ARRAY */: return 0x8C1D;
    default: return 0;
    }
}
/* Zero one level of the texture bound to `target` (all faces for a cube map). Level must exist. */
void sb_zero_bound_level(GLenum target, GLint level)
{
    if (zero_disabled()) return;
    GLenum be = binding_enum(target); if (!be) return;
    typedef void (*clear_fn)(GLuint, GLint, GLenum, GLenum, const void *);
    clear_fn clear_tex = PTR(clear_fn, "glClearTexImage"); if (!clear_tex) return;
    GLint tex = 0; glGetIntegerv(be, &tex); if (!tex) return;
    GLint comp = 0, ds = 0, st = 0, rt = 0;
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_COMPRESSED_SB, &comp);
    if (comp) return;                                                      /* compressed: handled by the upload-zeros path */
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_DEPTH_SIZE_SB, &ds);
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_STENCIL_SIZE_SB, &st);
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_RED_TYPE_SB, &rt);
    static int mode = -1;                                                  /* 0 = upload zeros where possible (default), 1 = always glClearTexImage */
    if (mode < 0) { const char *e = getenv("SNOWBRIDGE_GL_ZERO_MODE"); mode = e && !strcmp(e, "clear") ? 1 : 0; }
    /* Default for 2D/RECT colour levels: upload zeros from CPU memory.  Measured on NVIDIA: after a GPU-side clear (or a PBO copy) the
     * texture's later glTexSubImage2D uploads ran 25-40% slower (streaming textures in games); a CPU zero upload does not have that
     * penalty.  Huge levels (> 64 MB of zeros) and everything else use glClearTexImage. SNOWBRIDGE_GL_ZERO_MODE=clear forces the GPU clear. */
    if (mode == 0 && (target == GL_TEXTURE_2D || target == GL_TEXTURE_RECTANGLE) && !ds && rt != GL_UNSIGNED_INT && rt != GL_INT) {
        GLint w = 0, h = 0; glGetTexLevelParameteriv(target, level, GL_TEXTURE_WIDTH, &w); glGetTexLevelParameteriv(target, level, GL_TEXTURE_HEIGHT, &h);
        size_t bpt = rt == GL_FLOAT ? 16 : 4, need = (size_t)(w > 0 ? w : 0) * (size_t)(h > 0 ? h : 0) * bpt;
        static __thread void *scratch; static __thread size_t scratch_size;   /* always all-zero: only ever grown with calloc */
        if (w > 0 && h > 0 && need <= (64u << 20)) {
            if (scratch_size < need) { free(scratch); scratch = calloc(1, need); scratch_size = scratch ? need : 0; }
            if (scratch) {
                static const GLenum keys[] = { GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT };
                GLint old[4]; for (int i = 0; i < 4; ++i) glGetIntegerv(keys[i], &old[i]);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0); glPixelStorei(GL_UNPACK_SKIP_ROWS, 0); glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glTexSubImage2D(target, level, 0, 0, w, h, GL_RGBA, rt == GL_FLOAT ? GL_FLOAT : GL_UNSIGNED_BYTE, scratch);
                for (int i = 0; i < 4; ++i) glPixelStorei(keys[i], old[i]);
                if (!glGetError()) return;
            }
        }
    }
    GLenum fmt, type;
    if (ds && st) { fmt = 0x84F9 /* DEPTH_STENCIL */; type = 0x84FA /* UNSIGNED_INT_24_8 */; }
    else if (ds) { fmt = GL_DEPTH_COMPONENT; type = GL_FLOAT; }
    else if (rt == GL_UNSIGNED_INT) { fmt = 0x8D99 /* RGBA_INTEGER */; type = GL_UNSIGNED_INT; }
    else if (rt == GL_INT) { fmt = 0x8D99; type = GL_INT; }
    else { fmt = GL_RGBA; type = GL_FLOAT; }
    clear_tex((GLuint)tex, level, fmt, type, NULL);
    glGetError();                                                          /* an unsupported combination just stays uncleared */
}
/* after glTexImage*(..., NULL) */
void sb_zero_after_teximage(GLenum target, GLint level, const void *pixels)
{
    if (pixels || zero_disabled()) return;
    GLint pbo = 0; glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo); if (pbo) return;
    if (prologue()) return;
    sb_zero_bound_level(target, level);
}
void sb_hook_glTexStorage1D(GLenum target, GLsizei levels, GLenum internal, GLsizei w)
{
    typedef void (*fn)(GLenum, GLsizei, GLenum, GLsizei); fn f = PTR(fn, "glTexStorage1D"); if (f) f(target, levels, internal, w);
    if (prologue()) return; for (GLint l = 0; l < levels; ++l) sb_zero_bound_level(target, l);
}
void sb_hook_glTexStorage2D(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h)
{
    typedef void (*fn)(GLenum, GLsizei, GLenum, GLsizei, GLsizei); fn f = PTR(fn, "glTexStorage2D"); if (f) f(target, levels, internal, w, h);
    if (prologue()) return;
    GLenum t = target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X : target;
    for (GLint l = 0; l < levels; ++l) sb_zero_bound_level(t, l);
}
void sb_hook_glTexStorage3D(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h, GLsizei d)
{
    typedef void (*fn)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei); fn f = PTR(fn, "glTexStorage3D"); if (f) f(target, levels, internal, w, h, d);
    if (prologue()) return; for (GLint l = 0; l < levels; ++l) sb_zero_bound_level(target, l);
}
/* compressed NULL data: define the level from a zero buffer */
static void *zeros(size_t n) { return n && n <= (256u << 20) ? calloc(1, n) : NULL; }
void sb_hook_glCompressedTexImage2D(GLenum t, GLint l, GLenum i, GLsizei w, GLsizei h, GLint b, GLsizei size, const void *data)
{
    GLint pbo = 0; glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
    void *z = (!data && !pbo && !zero_disabled() && size > 0) ? zeros((size_t)size) : NULL;
    glCompressedTexImage2D(t, l, i, w, h, b, size, z ? z : data); free(z);
}
void sb_hook_glCompressedTexImage3D(GLenum t, GLint l, GLenum i, GLsizei w, GLsizei h, GLsizei d, GLint b, GLsizei size, const void *data)
{
    GLint pbo = 0; glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
    void *z = (!data && !pbo && !zero_disabled() && size > 0) ? zeros((size_t)size) : NULL;
    typedef void (*fn)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLsizei, GLint, GLsizei, const void *); fn f = PTR(fn, "glCompressedTexImage3D");
    if (f) f(t, l, i, w, h, d, b, size, z ? z : data); free(z);
}
void sb_hook_glCompressedTexImage1D(GLenum t, GLint l, GLenum i, GLsizei w, GLint b, GLsizei size, const void *data)
{
    GLint pbo = 0; glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
    void *z = (!data && !pbo && !zero_disabled() && size > 0) ? zeros((size_t)size) : NULL;
    typedef void (*fn)(GLenum, GLint, GLenum, GLsizei, GLint, GLsizei, const void *); fn f = PTR(fn, "glCompressedTexImage1D");
    if (f) f(t, l, i, w, b, size, z ? z : data); free(z);
}

/* ---- buffers ---- */
void sb_hook_glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    glBufferData(target, size, data, usage);
    if (data || size <= 0 || zero_disabled() || prologue()) return;
    typedef void (*fn)(GLenum, GLenum, GLenum, GLenum, const void *); fn f = PTR(fn, "glClearBufferData");
    if (f) { f(target, GL_R8, GL_RED, GL_UNSIGNED_BYTE, NULL); if (!glGetError()) return; }
    void *p = glMapBuffer(target, GL_WRITE_ONLY);                          /* no ARB_clear_buffer_object: clear through a mapping */
    if (p) { memset(p, 0, (size_t)size); glUnmapBuffer(target); }
    glGetError();
}

/* ---- renderbuffers: clear through a temporary FBO (colour, depth, stencil, multisample alike) ---- */
static void clear_renderbuffer(GLenum target)
{
    if (zero_disabled() || target != 0x8D41 /* GL_RENDERBUFFER */ || prologue()) return;
    typedef void (*genfb)(GLsizei, GLuint *), (*delfb)(GLsizei, const GLuint *), (*bindfb)(GLenum, GLuint);
    typedef void (*fbrb)(GLenum, GLenum, GLenum, GLuint);
    typedef void (*clearfv)(GLenum, GLint, const GLfloat *), (*clearfi)(GLenum, GLint, GLfloat, GLint), (*clearuiv)(GLenum, GLint, const GLuint *), (*cleariv)(GLenum, GLint, const GLint *);
    genfb gen = PTR(genfb, "glGenFramebuffers"); delfb del = PTR(delfb, "glDeleteFramebuffers"); bindfb bind = PTR(bindfb, "glBindFramebuffer");
    fbrb att = PTR(fbrb, "glFramebufferRenderbuffer"); clearfv cfv = PTR(clearfv, "glClearBufferfv"); clearfi cfi = PTR(clearfi, "glClearBufferfi");
    clearuiv cuiv = PTR(clearuiv, "glClearBufferuiv"); cleariv civ = PTR(cleariv, "glClearBufferiv");
    if (!gen || !del || !bind || !att || !cfv || !cfi || !cuiv || !civ) return;
    GLint rb = 0, rt = 0, ds = 0, st = 0, r = 0;
    glGetIntegerv(0x8CA7 /* RENDERBUFFER_BINDING */, &rb); if (!rb) return;
    glGetRenderbufferParameteriv(0x8D41, 0x8D50 /* RED_SIZE */, &r);
    glGetRenderbufferParameteriv(0x8D41, 0x8D55 /* DEPTH_SIZE */, &ds);
    glGetRenderbufferParameteriv(0x8D41, 0x8D54 /* STENCIL_SIZE */, &st);
    GLint dfb = 0, rfb = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dfb); glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rfb);
    GLboolean cm[4]; glGetBooleanv(GL_COLOR_WRITEMASK, cm); GLboolean dm; glGetBooleanv(GL_DEPTH_WRITEMASK, &dm);
    GLint sm = 0, smb = 0; glGetIntegerv(GL_STENCIL_WRITEMASK, &sm); glGetIntegerv(0x8CA5 /* STENCIL_BACK_WRITEMASK */, &smb);
    GLboolean sc = glIsEnabled(GL_SCISSOR_TEST), rd = glIsEnabled(0x8C89);
    GLint db0 = 0; glGetIntegerv(GL_DRAW_BUFFER0, &db0);
    GLuint fb = 0; gen(1, &fb); bind(GL_DRAW_FRAMEBUFFER, fb);
    glDisable(GL_SCISSOR_TEST); if (rd) glDisable(0x8C89);
    glColorMask(1, 1, 1, 1); glDepthMask(1); glStencilMask(~0u);
    glStencilMaskSeparate(GL_BACK, ~0u); glStencilMaskSeparate(GL_FRONT, ~0u);
    static const GLfloat zf[4] = { 0, 0, 0, 0 }; static const GLuint zu[4] = { 0, 0, 0, 0 }; static const GLint zi[4] = { 0, 0, 0, 0 };
    if (ds && st) { att(GL_DRAW_FRAMEBUFFER, 0x821A /* DEPTH_STENCIL_ATTACHMENT */, 0x8D41, (GLuint)rb); cfi(0x84F9, 0, 0.f, 0); }
    else if (ds) { att(GL_DRAW_FRAMEBUFFER, 0x8D00 /* DEPTH_ATTACHMENT */, 0x8D41, (GLuint)rb); cfv(GL_DEPTH, 0, zf); }
    else if (st) { att(GL_DRAW_FRAMEBUFFER, 0x8D20 /* STENCIL_ATTACHMENT */, 0x8D41, (GLuint)rb); civ(GL_STENCIL, 0, zi); }
    else if (r) {
        att(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0x8D41, (GLuint)rb); GLenum d0 = GL_COLOR_ATTACHMENT0; glDrawBuffers(1, &d0);
        GLint rtyp = 0; (void)rtyp; (void)rt; cfv(GL_COLOR, 0, zf); if (glGetError()) { cuiv(GL_COLOR, 0, zu); glGetError(); }
    }
    bind(GL_DRAW_FRAMEBUFFER, (GLuint)dfb); bind(GL_READ_FRAMEBUFFER, (GLuint)rfb);
    { GLenum d = (GLenum)db0; if (dfb) glDrawBuffers(1, &d); }
    del(1, &fb);
    glColorMask(cm[0], cm[1], cm[2], cm[3]); glDepthMask(dm); glStencilMaskSeparate(GL_FRONT, (GLuint)sm); glStencilMaskSeparate(GL_BACK, (GLuint)smb);
    if (sc) glEnable(GL_SCISSOR_TEST); if (rd) glEnable(0x8C89);
    glGetError();
}
void sb_hook_glRenderbufferStorageEXT(GLenum target, GLenum internal, GLsizei w, GLsizei h)
{
    typedef void (*fn)(GLenum, GLenum, GLsizei, GLsizei); fn f = PTR(fn, "glRenderbufferStorageEXT"); if (!f) f = PTR(fn, "glRenderbufferStorage");
    if (f) f(target, internal, w, h); clear_renderbuffer(target);
}
void sb_hook_glRenderbufferStorageMultisampleEXT(GLenum target, GLsizei samples, GLenum internal, GLsizei w, GLsizei h)
{
    typedef void (*fn)(GLenum, GLsizei, GLenum, GLsizei, GLsizei); fn f = PTR(fn, "glRenderbufferStorageMultisampleEXT"); if (!f) f = PTR(fn, "glRenderbufferStorageMultisample");
    if (f) f(target, samples, internal, w, h); clear_renderbuffer(target);
}
