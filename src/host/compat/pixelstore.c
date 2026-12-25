/* SnowBridge compat: Apple pixel-store state (ROW_BYTES, CLIENT_STORAGE) and the pixel-transfer wrappers
 * that honour it.  See sb-rowbytes.h. */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include "sb-rowbytes.h"
#include <stdio.h>

#define GL_PACK_ROW_BYTES_APPLE_SB 0x8A15
#define GL_UNPACK_ROW_BYTES_APPLE_SB 0x8A16
#define GL_UNPACK_CLIENT_STORAGE_APPLE_SB 0x85B2

static void raise_invalid_value(void) { glDeleteTextures(-1, NULL); }                   /* INVALID_VALUE, no side effect */
static void raise_invalid_operation(void) { glEndConditionalRender(); }                /* INVALID_OPERATION unless a conditional render is active */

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
static int apple_pname(GLenum p) { return p == GL_PACK_ROW_BYTES_APPLE_SB || p == GL_UNPACK_ROW_BYTES_APPLE_SB || p == GL_UNPACK_CLIENT_STORAGE_APPLE_SB; }
static void set_apple(GLenum p, GLint v)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return;
    struct sb_ctx *c = SB_CTX(cur);
    if (p == GL_UNPACK_CLIENT_STORAGE_APPLE_SB) { c->client_storage = v != 0; return; }
    if (v < 0) { raise_invalid_value(); return; }
    c->row_bytes[p == GL_PACK_ROW_BYTES_APPLE_SB] = v;
}
static GLint get_apple(GLenum p)
{
    CGLContextObj cur = CGLGetCurrentContext(); if (!cur) return 0;
    struct sb_ctx *c = SB_CTX(cur);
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
{ RB(0, f, ty, glTexImage1D(t, l, i, w, b, f, ty, p)); }
void sb_hook_glTexImage3D(GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLsizei d, GLint b, GLenum f, GLenum ty, const void *p)
{ RB(0, f, ty, glTexImage3D(t, l, i, w, h, d, b, f, ty, p)); }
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
