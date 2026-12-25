#ifndef SNOWBRIDGE_OPENGL_CGLIOSURFACE_H
#define SNOWBRIDGE_OPENGL_CGLIOSURFACE_H
#include <OpenGL/OpenGL.h>
#include <IOSurface/IOSurface.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Binds IOSurface plane contents as level 0 of the texture currently bound to `target`
 * (GL_TEXTURE_RECTANGLE only). Coherence rules: see src/host/compat/iosurface.c. */
CGLError CGLTexImageIOSurface2D(CGLContextObj ctx, GLenum target, GLenum internal_format,
    GLsizei width, GLsizei height, GLenum format, GLenum type, IOSurfaceRef ioSurface, GLuint plane);
#ifdef __cplusplus
}
#endif
#endif
