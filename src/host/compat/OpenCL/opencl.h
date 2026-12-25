/* SnowBridge compat: Apple's <OpenCL/opencl.h> on a Linux host (ICD loader headers).
 * The PassthroughOpenCL executor targets OpenCL 1.2, the level of the guest wire. */
#ifndef SNOWBRIDGE_COMPAT_OPENCL_OPENCL_H
#define SNOWBRIDGE_COMPAT_OPENCL_OPENCL_H
#ifndef CL_TARGET_OPENCL_VERSION
#define CL_TARGET_OPENCL_VERSION 120
#endif
#ifndef CL_USE_DEPRECATED_OPENCL_1_1_APIS
#define CL_USE_DEPRECATED_OPENCL_1_1_APIS
#endif
#ifndef CL_USE_DEPRECATED_OPENCL_1_2_APIS
#define CL_USE_DEPRECATED_OPENCL_1_2_APIS
#endif
#include <CL/cl.h>
#include <CL/cl_ext.h>
#include <CL/cl_gl.h>
#endif
