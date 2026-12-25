/* SnowBridge compat: Apple's <OpenCL/cl_gl_ext.h>.
 * Apple's cl_APPLE_gl_sharing is mapped by the executor to cl_khr_gl_sharing with the
 * EGL display/context of the matching GL share group (see src/host/cl/snowbridge-cl.h). */
#ifndef SNOWBRIDGE_COMPAT_OPENCL_CL_GL_EXT_H
#define SNOWBRIDGE_COMPAT_OPENCL_CL_GL_EXT_H
#include <OpenCL/opencl.h>
#ifndef CL_EGL_DISPLAY_KHR
#define CL_EGL_DISPLAY_KHR 0x2009
#endif
/* Opaque GL share group handle used by the executor's registry (Apple: CGLShareGroupObj). */
typedef void *CGLShareGroupObj;
#endif
