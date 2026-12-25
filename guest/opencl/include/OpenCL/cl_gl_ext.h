/* Apple GL sharing extension (10.6 SDK cl_gl_ext.h values). */
#ifndef SB_OPENCL_CL_GL_EXT_H
#define SB_OPENCL_CL_GL_EXT_H
#include <OpenCL/opencl.h>
#include <CL/cl_gl.h>
#define CL_CONTEXT_PROPERTY_USE_CGL_SHAREGROUP_APPLE        0x10000000
#define CL_CGL_DEVICE_FOR_CURRENT_VIRTUAL_SCREEN_APPLE      0x10000002
#define CL_CGL_DEVICES_FOR_SUPPORTED_VIRTUAL_SCREENS_APPLE  0x10000003
#define CL_INVALID_GL_CONTEXT_APPLE                         -1000
extern cl_int clGetGLContextInfoAPPLE(cl_context, void *, cl_gl_platform_info, size_t, void *, size_t *);
#endif
