/* Linux replacement for direct-display-sender-host.c.
 *
 * The macOS original forwards sealed surface versions to a display-agent window over Mach ports and, with
 * VIM_GL_SERVICE_PRESENT_MIRROR, copies them into the guest framebuffer aperture so QEMU's own display shows them.
 * Here the embedding QEMU device registers its framebuffer (guest VRAM host pointer) with SBDisplayRegister();
 * a HOLD_PRESENT submission with MIRROR waits for the version's GPU completion, copies the BGRA rows into the
 * framebuffer at the guest-given offset/pitch (bounds checked against the registered size) and tells the device which
 * rectangle changed.  Without a registered framebuffer the executor behaves as "no display endpoint":
 * DisplaySenderReady==0, submissions fail with GL_INVALID_OPERATION, no PRESENT capability is advertised.
 * Guest-initiated presentation (DG_CAP_SURFACE_PRESENT_VERSION) stays unavailable: it needs a window system. */
#include <pthread.h>
typedef void (*SBDisplayDirtyFn)(void *opaque, uint64_t offset, uint32_t pitch, uint32_t width, uint32_t height);
static struct { pthread_mutex_t lock; unsigned char *vram; size_t bytes; SBDisplayDirtyFn dirty; void *opaque; uint64_t ticket; } sb_scanout
    = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, NULL, NULL, 0 };
__attribute__((visibility("default")))
void SBDisplayRegister(void *vram, size_t bytes, SBDisplayDirtyFn dirty, void *opaque)
{
    pthread_mutex_lock(&sb_scanout.lock);
    sb_scanout.vram = vram; sb_scanout.bytes = vram ? bytes : 0; sb_scanout.dirty = dirty; sb_scanout.opaque = opaque;
    pthread_mutex_unlock(&sb_scanout.lock);
}
static int SBDisplayAvailable(void) { return __atomic_load_n(&sb_scanout.vram, __ATOMIC_ACQUIRE)!=NULL; }
static void DGDisplaySenderStop(const void *owner){(void)owner;}
static GLenum DGDisplaySubmitSealedMirror(const void *owner,struct DGSurfaceSnapshot *v,uint64_t *ticket,
    int mirror,uint64_t mirror_offset,uint32_t mirror_pitch)
{
    if(!SBDisplayAvailable())return GL_INVALID_OPERATION;
    if(!owner || !v || !v->completion || !v->completion_queue || !ticket || v->width<320 || v->height<200)return GL_INVALID_VALUE;
    for(;;){                                   /* producer completion of this exact version */
        GLenum ready=DGCompletionQueueWait(v->completion_queue,v->completion);
        if(ready==GL_ALREADY_SIGNALED || ready==GL_CONDITION_SATISFIED)break;
        if(ready!=GL_TIMEOUT_EXPIRED)return GL_INVALID_OPERATION;
    }
    pthread_mutex_lock(&sb_scanout.lock);
    GLenum error=GL_NO_ERROR;
    if(mirror && sb_scanout.vram){
        uint32_t w=v->width,h=v->height;
        if(!v->storage || mirror_pitch<(uint64_t)w*4 || mirror_offset>sb_scanout.bytes ||
           (uint64_t)(h-1)*mirror_pitch+(uint64_t)w*4>sb_scanout.bytes-mirror_offset)error=GL_INVALID_VALUE;
        else if(IOSurfaceLock(v->storage,kIOSurfaceLockReadOnly,NULL)!=kIOReturnSuccess)error=GL_INVALID_OPERATION;
        else{
            const unsigned char *base=IOSurfaceGetBaseAddress(v->storage);
            size_t pitch=IOSurfaceGetBytesPerRow(v->storage),allocation=IOSurfaceGetAllocSize(v->storage);
            if(base && pitch>=(size_t)w*4 && (size_t)(h-1)*pitch+(size_t)w*4<=allocation){
                for(uint32_t row=0;row<h;++row)
                    memcpy(sb_scanout.vram+mirror_offset+(size_t)row*mirror_pitch,base+(size_t)row*pitch,(size_t)w*4);
                if(sb_scanout.dirty)sb_scanout.dirty(sb_scanout.opaque,mirror_offset,mirror_pitch,w,h);
            }else error=GL_INVALID_OPERATION;
            IOSurfaceUnlock(v->storage,kIOSurfaceLockReadOnly,NULL);
        }
    }
    if(!error)*ticket=++sb_scanout.ticket;
    pthread_mutex_unlock(&sb_scanout.lock);
    return error;
}
static GLenum DGDisplaySubmitSealed(const void *owner,struct DGSurfaceSnapshot *v,uint64_t *ticket)
{(void)owner;(void)v;(void)ticket;return GL_INVALID_OPERATION;}      /* guest-initiated presentation: no window system */
static GLenum DGDisplaySubmitVersion(struct DGHostContext *c,struct DGSurfaceSnapshot *v,uint64_t *ticket)
{(void)c;(void)v;(void)ticket;return GL_INVALID_OPERATION;}
static int DGDisplaySenderReady(const void *owner){(void)owner;return SBDisplayAvailable();}
