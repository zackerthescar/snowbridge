/* GL_APPLE_row_bytes / GL_APPLE_client_storage pixel-store state, emulated per CGL context (pixelstore.c).
 * A nonzero ROW_BYTES overrides ROW_LENGTH and ALIGNMENT for one transfer: we translate it into
 * ROW_LENGTH=rowbytes/elementsize, ALIGNMENT=1 around the call.  A row stride that is not a multiple of the
 * element size cannot be expressed that way and is refused with GL_INVALID_OPERATION (never silently wrong). */
#ifndef SB_ROWBYTES_H
#define SB_ROWBYTES_H
#include "sb-pixel.h"
struct sb_rb { int active, pack; GLint length, alignment; };
int sb_rb_begin(int pack, GLenum format, GLenum type, struct sb_rb *s);   /* 0 ok (maybe inactive), -1: error raised */
void sb_rb_end(const struct sb_rb *s);
/* GL_APPLE_ycbcr_422 upload (converted to RGBA8 on the CPU); handles unpack state incl. ROW_BYTES. */
int sb_ycbcr_tex(int sub, GLenum target, GLint level, GLint internal, GLint xo, GLint yo, GLsizei w, GLsizei h,
                 GLint border, GLenum type, const void *pixels);
#endif
