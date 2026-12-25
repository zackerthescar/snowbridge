/* Minimal stand-ins for what passthrough-opengl-host.c provides to the included OpenCL executor. */
#ifndef DG_SHIM_H
#define DG_SHIM_H
#include <stdint.h>
#include <stddef.h>
#include <unistd.h>
#include <errno.h>
struct DGMessage { uint32_t op,context,bytes,flags;uint64_t args[16]; };
static int DGTransfer(int fd,void *buffer,size_t bytes,int writing)
{
    unsigned char *p=buffer;
    while(bytes) {
        ssize_t n=writing ? write(fd,p,bytes) : read(fd,p,bytes);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) return -1;
        p+=n;bytes-=(size_t)n;
    }
    return 0;
}
#endif
