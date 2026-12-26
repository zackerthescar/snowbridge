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
#include <time.h>
int sb_present_active(void); int sb_present_mirror_wanted(void); int sb_present_ready(void); void sb_present_stopped(void);
uint64_t sb_present_submit(void *surface,int w,int h,uint64_t guest_offset,uint32_t guest_pitch,void *token,int (*wait)(void *),void (*done)(void *));
typedef void (*SBDisplayDirtyFn)(void *opaque, uint64_t offset, uint32_t pitch, uint32_t width, uint32_t height);
static struct { pthread_mutex_t lock; unsigned char *vram; size_t bytes; SBDisplayDirtyFn dirty; void *opaque; uint64_t ticket; } sb_scanout
    = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, NULL, NULL, 0 };
__attribute__((visibility("default")))
/* Synchronous: takes the scanout lock, so when this returns (also for vram==NULL) no presenter is copying into the old
 * framebuffer or calling the old dirty callback any more, and none will. */
void SBDisplayRegister(void *vram, size_t bytes, SBDisplayDirtyFn dirty, void *opaque)
{
    pthread_mutex_lock(&sb_scanout.lock);
    sb_scanout.vram = vram; sb_scanout.bytes = vram ? bytes : 0; sb_scanout.dirty = dirty; sb_scanout.opaque = opaque;
    pthread_mutex_unlock(&sb_scanout.lock);
}
static int SBDisplayAvailable(void) { return __atomic_load_n(&sb_scanout.vram, __ATOMIC_ACQUIRE)!=NULL || sb_present_active(); }
static const void *sb_present_owner;
static void DGDisplaySenderStop(const void *owner){if(owner && owner==__atomic_load_n(&sb_present_owner,__ATOMIC_ACQUIRE)){__atomic_store_n(&sb_present_owner,NULL,__ATOMIC_RELEASE);sb_present_stopped();}}
/* GPU presentation (sb_present.c): the worker waits for the producer here, then blits.  v is retained for the job. */
static int SBPresentWait(void *token)
{
    struct DGSurfaceSnapshot *v=token;
    if(!v->completion || !v->completion_queue)return 1;
    struct timespec t0;clock_gettime(CLOCK_MONOTONIC,&t0);
    long limit_ms=3000;{const char *e=getenv("SNOWBRIDGE_PRESENT_TIMEOUT_MS");if(e&&atol(e)>0)limit_ms=atol(e);}
    for(;;){
        GLenum ready=DGCompletionQueueWait(v->completion_queue,v->completion);
        if(ready==GL_ALREADY_SIGNALED || ready==GL_CONDITION_SATISFIED)return 1;
        if(ready!=GL_TIMEOUT_EXPIRED)return 0;
        struct timespec t1;clock_gettime(CLOCK_MONOTONIC,&t1);
        if(!sb_present_active() || (t1.tv_sec-t0.tv_sec)*1000L+(t1.tv_nsec-t0.tv_nsec)/1000000L>limit_ms)return 0;
    }
}
static void SBPresentDone(void *token){DGSurfaceSnapshotDestroy((struct DGSurfaceSnapshot *)token);}
static GLenum DGDisplaySubmitSealedMirror(const void *owner,struct DGSurfaceSnapshot *v,uint64_t *ticket,
    int mirror,uint64_t mirror_offset,uint32_t mirror_pitch)
{
    if(!SBDisplayAvailable())return GL_INVALID_OPERATION;
    if(sb_present_active() && owner && v && ticket && v->width>=320 && v->height>=200){
        __sync_add_and_fetch(&v->refs,1);
        uint64_t t=sb_present_submit((void *)v->storage,v->width,v->height,mirror?mirror_offset:0,mirror?mirror_pitch:0,v,SBPresentWait,SBPresentDone);
        if(t){__atomic_store_n(&sb_present_owner,owner,__ATOMIC_RELEASE);*ticket=t;if(!(mirror && sb_present_mirror_wanted()))return GL_NO_ERROR;mirror=1;}
        else DGSurfaceSnapshotDestroy(v);
    }
    if(!owner || !v || !v->completion || !v->completion_queue || !ticket || v->width<320 || v->height<200)return GL_INVALID_VALUE;
    /* Producer completion of this exact version.  Bounded (SNOWBRIDGE_PRESENT_TIMEOUT_MS, default 3000) so a lost GPU cannot hang
     * the guest, and abandoned as soon as the device unregisters its framebuffer (shutdown). */
    struct timespec t0;clock_gettime(CLOCK_MONOTONIC,&t0);
    long limit_ms=3000;{const char *e=getenv("SNOWBRIDGE_PRESENT_TIMEOUT_MS");if(e&&atol(e)>0)limit_ms=atol(e);}
    for(;;){
        GLenum ready=DGCompletionQueueWait(v->completion_queue,v->completion);
        if(ready==GL_ALREADY_SIGNALED || ready==GL_CONDITION_SATISFIED)break;
        if(ready!=GL_TIMEOUT_EXPIRED)return GL_INVALID_OPERATION;
        struct timespec t1;clock_gettime(CLOCK_MONOTONIC,&t1);
        if(!SBDisplayAvailable() || (t1.tv_sec-t0.tv_sec)*1000L+(t1.tv_nsec-t0.tv_nsec)/1000000L>limit_ms)return GL_INVALID_OPERATION;
    }
    /* Lion and later present the whole primary without MIRROR: on macOS hosts the display agent's own window shows it.  Here the
     * framebuffer is the only display, so such a version goes to its start (the drivers keep the framebuffer at offset 0, rows
     * packed).  Accepting it without copying left the guest on its boot console. */
    if(!mirror){mirror_offset=0;mirror_pitch=(uint32_t)v->width*4;}
    pthread_mutex_lock(&sb_scanout.lock);
    GLenum error=GL_NO_ERROR;
    if(sb_scanout.vram){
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
static int DGDisplaySenderReady(const void *owner){(void)owner;return sb_present_active()?sb_present_ready():SBDisplayAvailable();}
