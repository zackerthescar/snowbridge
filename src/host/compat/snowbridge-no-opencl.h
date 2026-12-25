/* Used when SNOWBRIDGE_NO_OPENCL is defined: the OpenCL executor is not built.  A guest that sends
 * VIM_CL_HELLO gets its connection closed before any reply, which the guest OpenCL client reports as
 * "no OpenCL platforms" - the protocol's own failure path.  No other GL behaviour changes. */
#include "passthrough-opencl-wire.h"
struct VIMCLHostState { int unused; };
static uint64_t VIMCLRegisterShareGroup(CGLShareGroupObj sg){(void)sg;return 0;}
static void VIMCLUnregisterShareGroup(CGLShareGroupObj sg){(void)sg;}
static void VIMCLHostCleanup(struct VIMCLHostState *st){(void)st;}
static int VIMOpenCLHostInit(struct VIMCLHostState *st,int fd,const struct DGMessage *hello){(void)st;(void)fd;(void)hello;return -1;}
static void VIMOpenCLHostHandle_unused(void){}
static void VIMCLHostHandle(struct VIMCLHostState *st,int fd,const struct VIMCLReq *req,const void *payload)
{(void)st;(void)fd;(void)req;(void)payload;}
static void VIMOpenCLHostServe(int fd,const struct DGMessage *hello){(void)fd;(void)hello;}
