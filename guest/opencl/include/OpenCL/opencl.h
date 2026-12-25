/* SnowBridge guest build: stand-in for Apple's <OpenCL/opencl.h> of the 10.9 SDK (OpenCL 1.2).
 * The 10.6 SDK only has OpenCL 1.0 headers; the client implements the 1.2 API, so the Khronos
 * 1.2 headers (from the dev shell's opencl-headers) are used with Apple's extensions added in cl_ext.h. */
#ifndef SB_OPENCL_OPENCL_H
#define SB_OPENCL_OPENCL_H
#ifndef CL_TARGET_OPENCL_VERSION
#define CL_TARGET_OPENCL_VERSION 120
#endif
#define CL_USE_DEPRECATED_OPENCL_1_0_APIS
#define CL_USE_DEPRECATED_OPENCL_1_1_APIS
#define CL_USE_DEPRECATED_OPENCL_1_2_APIS
#include <CL/cl.h>
#include <CL/cl_platform.h>
#endif
