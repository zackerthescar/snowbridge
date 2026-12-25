/* SnowBridge compat: Apple pixel-store state (ROW_BYTES, CLIENT_STORAGE) and the pixel-transfer wrappers
 * that honour it.  See sb-rowbytes.h. */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include "sb-rowbytes.h"
#include "sb-ycbcr.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

void sb_zero_after_teximage(GLenum target, GLint level, const void *pixels);
#define GL_PACK_ROW_BYTES_APPLE_SB 0x8A15
#define GL_UNPACK_ROW_BYTES_APPLE_SB 0x8A16
#define GL_UNPACK_CLIENT_STORAGE_APPLE_SB 0x85B2

static void raise_invalid_value(void) { glDeleteTextures(-1, NULL); }                   /* INVALID_VALUE, no side effect */
static void raise_invalid_operation(void) { glEndConditionalRender(); }                /* INVALID_OPERATION unless a conditional render is active */
static void raise_invalid_enum_or_value(void) { glDeleteTextures(-1, NULL); }

int sb_rb_begin(int pack, GLenum format, GLenum type, struct sb_rb *s)
{
    s->active = 0;
    CGLContextObj cur = CGLGetCurrentContext();
    if (!cur) return 0;
    int rb = SB_CTX(cur)->row_bytes[pack];
    if (!rb) return 0;
    size_t pb = sb_pixel_bytes(format, type);
    if (!pb || (size_t)rb % pb) {
        SB_LOG("ROW_BYTES %d not expressible for format 0x%x type 0x%x\n", rb, format, type);
        raise_invalid_operation();
        return -1;
    }
    s->active = 1; s->pack = pack;
    glGetIntegerv(pack ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, &s->length);
    glGetIntegerv(pack ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, &s->alignment);
    glPixelStorei(pack ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, (GLint)((size_t)rb / pb));
    glPixelStorei(pack ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, 1);
    return 0;
}
void sb_rb_end(const struct sb_rb *s)
{
    if (!s->active) return;
    glPixelStorei(s->pack ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, s->length);
    glPixelStorei(s->pack ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, s->alignment);
}

/* ---- state setters / getters ---- */
#define SB_TRANSFORM_HINT_APPLE 0x85B1
static int apple_pname(GLenum p) { return p == SB_TRANSFORM_HINT_APPLE || p == GL_PACK_ROW_BYTES_APPLE_SB || p == GL_UNPACK_ROW_BYTES_APPLE_SB || p == GL_UNPACK_CLIENT_STORAGE_APPLE_SB; }
static void set_apple(GLenum p, GLint v)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return;
    struct sb_ctx *c = SB_CTX(cur);
    if (p == GL_UNPACK_CLIENT_STORAGE_APPLE_SB) { c->client_storage = v != 0; return; }
    if (p == SB_TRANSFORM_HINT_APPLE) { c->transform_hint = v; return; }
    if (v < 0) { raise_invalid_value(); return; }
    c->row_bytes[p == GL_PACK_ROW_BYTES_APPLE_SB] = v;
}
static GLint get_apple(GLenum p)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return 0;
    struct sb_ctx *c = SB_CTX(cur);
    if (p == SB_TRANSFORM_HINT_APPLE) return c->transform_hint ? c->transform_hint : 0x1100;
    return p == GL_UNPACK_CLIENT_STORAGE_APPLE_SB ? c->client_storage : c->row_bytes[p == GL_PACK_ROW_BYTES_APPLE_SB];
}
void sb_hook_glPixelStorei(GLenum p, GLint v) { if (apple_pname(p)) set_apple(p, v); else glPixelStorei(p, v); }
void sb_hook_glPixelStoref(GLenum p, GLfloat v) { if (apple_pname(p)) set_apple(p, (GLint)v); else glPixelStoref(p, v); }
void sb_hook_glGetIntegerv(GLenum p, GLint *v) { if (apple_pname(p)) *v = get_apple(p); else glGetIntegerv(p, v); }
void sb_hook_glGetFloatv(GLenum p, GLfloat *v) { if (apple_pname(p)) *v = (GLfloat)get_apple(p); else glGetFloatv(p, v); }
void sb_hook_glGetDoublev(GLenum p, GLdouble *v) { if (apple_pname(p)) *v = (GLdouble)get_apple(p); else glGetDoublev(p, v); }
void sb_hook_glGetBooleanv(GLenum p, GLboolean *v) { if (apple_pname(p)) *v = get_apple(p) != 0; else glGetBooleanv(p, v); }

/* ---- transfer wrappers ---- */
#define RB(pack, fmt, type, call) do { struct sb_rb rb; if (sb_rb_begin(pack, fmt, type, &rb)) return; call; sb_rb_end(&rb); } while (0)
void sb_hook_glTexImage1D(GLenum t, GLint l, GLint i, GLsizei w, GLint b, GLenum f, GLenum ty, const void *p)
{ RB(0, f, ty, glTexImage1D(t, l, i, w, b, f, ty, p)); sb_zero_after_teximage(t, l, p); }
void sb_hook_glTexImage3D(GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLsizei d, GLint b, GLenum f, GLenum ty, const void *p)
{ RB(0, f, ty, glTexImage3D(t, l, i, w, h, d, b, f, ty, p)); sb_zero_after_teximage(t, l, p); }
void sb_hook_glTexSubImage1D(GLenum t, GLint l, GLint x, GLsizei w, GLenum f, GLenum ty, const void *p)
{ RB(0, f, ty, glTexSubImage1D(t, l, x, w, f, ty, p)); }
void sb_hook_glTexSubImage3D(GLenum t, GLint l, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum f, GLenum ty, const void *p)
{ RB(0, f, ty, glTexSubImage3D(t, l, x, y, z, w, h, d, f, ty, p)); }
void sb_hook_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, void *p)
{ RB(1, f, ty, glReadPixels(x, y, w, h, f, ty, p)); }
void sb_hook_glDrawPixels(GLsizei w, GLsizei h, GLenum f, GLenum ty, const void *p)
{ RB(0, f, ty, glDrawPixels(w, h, f, ty, p)); }
void sb_hook_glGetTexImage(GLenum t, GLint l, GLenum f, GLenum ty, void *p)
{ RB(1, f, ty, glGetTexImage(t, l, f, ty, p)); }

/* ---- GL_APPLE_ycbcr_422 ---- */
int sb_ycbcr_tex(int sub, GLenum target, GLint level, GLint internal, GLint xo, GLint yo, GLsizei w, GLsizei h,
                 GLint border, GLenum type, const void *pixels)
{
    CGLContextObj cur = CGLGetCurrentContext();
    if (!cur || w < 0 || h < 0 || (w & 1)) { raise_invalid_value(); return -1; }
    GLint pbo = 0; glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
    if (pbo) { raise_invalid_operation(); return -1; }         /* converting from a buffer object is not supported */
    uint8_t *rgba = NULL;
    if (pixels && w && h) {
        GLint rl = 0, al = 4, sr = 0, sp = 0;
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rl); glGetIntegerv(GL_UNPACK_ALIGNMENT, &al);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &sr); glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &sp);
        size_t stride = SB_CTX(cur)->row_bytes[0];
        if (!stride) { stride = (size_t)(rl ? rl : w) * 2; stride = (stride + (size_t)al - 1) / (size_t)al * (size_t)al; }
        const uint8_t *src = (const uint8_t *)pixels + (size_t)sr * stride + (size_t)sp * 2;
        rgba = malloc((size_t)w * (size_t)h * 4);
        if (!rgba || sb_ycbcr_to_rgba(src, stride, w, h, type, rgba)) { free(rgba); raise_invalid_enum_or_value(); return -1; }
    }
    GLint save[8]; static const GLenum keys[8] = { GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
        GL_UNPACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT, GL_UNPACK_IMAGE_HEIGHT, GL_UNPACK_SKIP_IMAGES };
    for (int i = 0; i < 8; ++i) { glGetIntegerv(keys[i], &save[i]); glPixelStorei(keys[i], i == 5 ? 1 : 0); }
    if (internal == SB_YCBCR_422_APPLE) internal = GL_RGB8;
    if (sub) glTexSubImage2D(target, level, xo, yo, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    else glTexImage2D(target, level, internal, w, h, border, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    for (int i = 0; i < 8; ++i) glPixelStorei(keys[i], save[i]);
    free(rgba);
    return 0;
}

/* ---- texture-attached APPLE state: TEXTURE_STORAGE_HINT_APPLE and the texture-range length/pointer.
 * Both are hints with no effect on a host that copies at upload time; they are stored so queries return what was set. ---- */
#define SB_TEXTURE_STORAGE_HINT_APPLE 0x85BC
#define SB_TEXTURE_RANGE_LENGTH_APPLE 0x85B7
#define SB_TEXTURE_RANGE_POINTER_APPLE 0x85B8
#define SB_STORAGE_PRIVATE_APPLE 0x85BD
struct sb_texattr { GLuint tex; GLint hint; GLsizei range_len; const void *range_ptr; };
static GLenum binding_enum(GLenum t)
{
    switch (t) {
    case GL_TEXTURE_1D: return GL_TEXTURE_BINDING_1D; case GL_TEXTURE_2D: return GL_TEXTURE_BINDING_2D;
    case GL_TEXTURE_3D: return GL_TEXTURE_BINDING_3D; case GL_TEXTURE_CUBE_MAP: return GL_TEXTURE_BINDING_CUBE_MAP;
    case GL_TEXTURE_RECTANGLE: return GL_TEXTURE_BINDING_RECTANGLE;
    case GL_TEXTURE_1D_ARRAY: return GL_TEXTURE_BINDING_1D_ARRAY; case GL_TEXTURE_2D_ARRAY: return GL_TEXTURE_BINDING_2D_ARRAY;
    default: return 0;
    }
}
static struct sb_texattr *texattr(GLenum target, int create)
{
    CGLContextObj cur = CGLGetCurrentContext(); GLenum be = binding_enum(target);
    if (!cur || !be) return NULL;
    GLint tex = 0; glGetIntegerv(be, &tex); if (!tex) return NULL;
    struct sb_group *g = SB_CTX(cur)->group;
    for (unsigned i = 0; i < g->ntexattr; ++i) if (g->texattr[i].tex == (GLuint)tex) return &g->texattr[i];
    if (!create) return NULL;
    if (g->ntexattr == g->captexattr) {
        unsigned cap = g->captexattr ? g->captexattr * 2 : 64;
        struct sb_texattr *n = realloc(g->texattr, cap * sizeof *n); if (!n) return NULL;
        g->texattr = n; g->captexattr = cap;
    }
    g->texattr[g->ntexattr] = (struct sb_texattr){ (GLuint)tex, SB_STORAGE_PRIVATE_APPLE, 0, NULL };
    return &g->texattr[g->ntexattr++];
}
void sb_texattr_forget(GLuint tex)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return;
    struct sb_group *g = SB_CTX(cur)->group;
    for (unsigned i = 0; i < g->ntexattr; ++i) if (g->texattr[i].tex == tex) { g->texattr[i] = g->texattr[--g->ntexattr]; return; }
}
void sb_pixelstore_group_released(struct sb_group *g) { free(g->texattr); g->texattr = NULL; }
static int storage_hint_valid(GLint v) { return v >= SB_STORAGE_PRIVATE_APPLE && v <= SB_STORAGE_PRIVATE_APPLE + 2; }
static int tex_param_apple(GLenum target, GLenum pname, GLint v)
{
    if (pname != SB_TEXTURE_STORAGE_HINT_APPLE) return 0;
    if (!storage_hint_valid(v)) { glDeleteTextures(-1, NULL); return 1; }
    struct sb_texattr *a = texattr(target, 1);
    if (!a) raise_invalid_operation(); else a->hint = v;
    return 1;
}
void sb_hook_glTexParameteri(GLenum t, GLenum p, GLint v) { if (!tex_param_apple(t, p, v)) glTexParameteri(t, p, v); }
void sb_hook_glTexParameterf(GLenum t, GLenum p, GLfloat v) { if (!tex_param_apple(t, p, (GLint)v)) glTexParameterf(t, p, v); }
void sb_hook_glTexParameteriv(GLenum t, GLenum p, const GLint *v) { if (!tex_param_apple(t, p, v[0])) glTexParameteriv(t, p, v); }
void sb_hook_glTexParameterfv(GLenum t, GLenum p, const GLfloat *v) { if (!tex_param_apple(t, p, (GLint)v[0])) glTexParameterfv(t, p, v); }
static int get_param_apple(GLenum target, GLenum pname, GLint *out)
{
    if (pname != SB_TEXTURE_STORAGE_HINT_APPLE && pname != SB_TEXTURE_RANGE_LENGTH_APPLE) return 0;
    struct sb_texattr *a = texattr(target, 0);
    *out = !a ? (pname == SB_TEXTURE_STORAGE_HINT_APPLE ? SB_STORAGE_PRIVATE_APPLE : 0) : pname == SB_TEXTURE_STORAGE_HINT_APPLE ? a->hint : a->range_len;
    return 1;
}
void sb_hook_glGetTexParameteriv(GLenum t, GLenum p, GLint *v) { if (!get_param_apple(t, p, v)) glGetTexParameteriv(t, p, v); }
void sb_hook_glGetTexParameterfv(GLenum t, GLenum p, GLfloat *v) { GLint i; if (get_param_apple(t, p, &i)) *v = (GLfloat)i; else glGetTexParameterfv(t, p, v); }
void sb_emul_glTextureRangeAPPLE(GLenum target, GLsizei length, const void *pointer)
{
    struct sb_texattr *a = texattr(target, 1);
    if (!a || length < 0) { raise_invalid_operation(); return; }
    a->range_len = length; a->range_ptr = pointer;
}
void sb_emul_glGetTexParameterPointervAPPLE(GLenum target, GLenum pname, void **params)
{
    if (pname != SB_TEXTURE_RANGE_POINTER_APPLE) { glDeleteTextures(-1, NULL); return; }
    struct sb_texattr *a = texattr(target, 0);
    *params = a ? (void *)a->range_ptr : NULL;
}

/* GL_APPLE_transform_hint: a hint with no effect on a host that always transforms the same way; stored for queries. */
void sb_hook_glHint(GLenum target, GLenum mode)
{
    if (target != SB_TRANSFORM_HINT_APPLE) { glHint(target, mode); return; }
    if (mode != 0x1100 && mode != 0x1101 && mode != 0x1102) { glEnable(0xFFFFFFFFu); return; }   /* INVALID_ENUM */
    set_apple(SB_TRANSFORM_HINT_APPLE, (GLint)mode);
}
