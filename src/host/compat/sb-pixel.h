/* Pixel element sizes as glTexImage and glReadPixels read them (shared by the IOSurface and row-bytes code). */
#ifndef SB_PIXEL_H
#define SB_PIXEL_H
#include <GL/gl.h>
#include <GL/glext.h>
#include <stddef.h>
/* bytes per pixel of a (format,type) pair as glTexImage2D reads it */
static inline size_t sb_type_bytes(GLenum t, int *packed)
{
    *packed = 0;
    switch (t) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    case GL_UNSIGNED_BYTE_3_3_2: case GL_UNSIGNED_BYTE_2_3_3_REV: *packed = 1; return 1;
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_5_6_5_REV: case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_5_5_5_1: case GL_UNSIGNED_SHORT_1_5_5_5_REV: *packed = 1; return 2;
    case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV: case GL_UNSIGNED_INT_10_10_10_2:
    case GL_UNSIGNED_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_10F_11F_11F_REV: case GL_UNSIGNED_INT_5_9_9_9_REV: *packed = 1; return 4;
    default: return 0;
    }
}
static inline size_t sb_format_components(GLenum f)
{
    switch (f) {
    case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: case GL_DEPTH_COMPONENT:
    case GL_RED_INTEGER: return 1;
    case GL_LUMINANCE_ALPHA: case GL_RG: case GL_RG_INTEGER: return 2;
    case GL_RGB: case GL_BGR: case GL_RGB_INTEGER: return 3;
    case GL_RGBA: case GL_BGRA: case GL_RGBA_INTEGER: return 4;
    default: return 0;
    }
}
static inline size_t sb_pixel_bytes(GLenum f, GLenum t)
{
    int packed; size_t tb = sb_type_bytes(t, &packed), nc = sb_format_components(f);
    if (!tb || !nc) return 0;
    return packed ? tb : tb * nc;
}

#endif
