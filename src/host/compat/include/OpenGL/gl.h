/* SnowBridge compat: Apple <OpenGL/gl.h> on Linux = Mesa/libglvnd GL headers (all of GL 4.6 incl. compat
 * and the ARB/EXT registry), plus
 *  - sb-gl-apple.h: enums/prototypes Apple adds that the registry headers lack
 *  - sb-glproc.h (generated at build time): extension entry points that libOpenGL.so does not export are
 *    reached through eglGetProcAddress-loaded pointers (see glproc.c), never through a stub that
 *    silently succeeds. */
#ifndef SNOWBRIDGE_OPENGL_GL_H
#define SNOWBRIDGE_OPENGL_GL_H
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <GL/gl.h>
#include <GL/glext.h>
#include "sb-gl-apple.h"
#include "sb-gl-hooks.h"
#ifndef SB_COMPAT_INTERNAL   /* the compat layer itself calls the real GL entry points */
#include "sb-glproc.h"
#endif
#endif
