/* Apple extension declarations from the 10.6-10.9 SDK OpenCL headers (not in Khronos headers). */
#ifndef SB_OPENCL_CL_EXT_H
#define SB_OPENCL_CL_EXT_H
#include <OpenCL/opencl.h>
#include <CL/cl_ext.h>
#include <stdarg.h>
#include <stdint.h>
#include <IOSurface/IOSurface.h>

/* cl_APPLE_SetMemObjectDestructor, cl_APPLE_ContextLoggingFunctions (declared in the 10.6 SDK too) */
extern cl_int clSetMemObjectDestructorAPPLE(cl_mem, void (*)(cl_mem, void *), void *);
extern void clLogMessagesToSystemLogAPPLE(const char *, const void *, size_t, void *);
extern void clLogMessagesToStdoutAPPLE(const char *, const void *, size_t, void *);
extern void clLogMessagesToStderrAPPLE(const char *, const void *, size_t, void *);

/* cl_APPLE_query_queue properties / IOSurface sharing (10.7+ SDKs) */
typedef intptr_t cl_queue_properties_APPLE;
#define CL_IOSURFACE_REF_APPLE 0x10000000 /* UNVERIFIED value: no 10.6/10.7 export uses it */
typedef intptr_t cl_iosurface_properties_APPLE;
#endif
