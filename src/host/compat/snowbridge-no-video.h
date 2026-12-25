/* VideoToolbox / CoreMedia bridge is macOS-only.  VIM_VIDEO_HELLO closes the connection; imported video
 * IOSurface tokens never resolve (VIMVideoHostCopyIOSurface -> NULL, reported to the guest as 0). */
#include "passthrough-video-wire.h"
struct VIMVideoHostState { int unused; };
static IOSurfaceRef VIMVideoHostCopyIOSurface(uint64_t token){(void)token;return NULL;}
static void VIMVideoHostCleanup(struct VIMVideoHostState *st){(void)st;}
static int VIMVideoHostInit(struct VIMVideoHostState *st,int fd,const struct DGMessage *hello){(void)st;(void)fd;(void)hello;return -1;}
static void VIMVideoHostHandle(struct VIMVideoHostState *st,int fd,const struct VIMVideoReq *req,const void *payload)
{(void)st;(void)fd;(void)req;(void)payload;}
static void VIMVideoHostServe(int fd,const struct DGMessage *hello){(void)fd;(void)hello;}
