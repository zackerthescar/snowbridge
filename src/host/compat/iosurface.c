/* SnowBridge compat: IOSurface (memory backed).  Lock/Unlock carry the coherence protocol:
 * Lock pulls GPU-newer texture data into the memory block; Unlock after a write marks the
 * memory newer and pushes it to every bound texture (see cgl_iosurface.c). */
#include "sb-iosurface-internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <sys/mman.h>


static uint32_t next_id = 1;
#define SB_IOSURFACE_MAX_BYTES (1ull << 31)

static void iosurface_destroy(void *opaque)
{
    struct __IOSurface *s = opaque;
    sb_iosurface_destroying(s);
    if (s->base) munmap(s->base, s->alloc);
    pthread_mutex_destroy(&s->mutex);
}
static int get_size(CFDictionaryRef d, CFStringRef key, size_t *out)
{
    CFTypeRef v = CFDictionaryGetValue(d, key);
    int64_t n;
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID() || !CFNumberGetValue(v, kCFNumberSInt64Type, &n) || n < 0) return 0;
    *out = (size_t)n; return 1;
}
IOSurfaceRef IOSurfaceCreate(CFDictionaryRef p)
{
    size_t w, h, bpe, bpr = 0, pf = 0, alloc = 0;
    if (!p || !get_size(p, kIOSurfaceWidth, &w) || !get_size(p, kIOSurfaceHeight, &h) ||
        !get_size(p, kIOSurfaceBytesPerElement, &bpe) || !w || !h || !bpe || bpe > 64 || w > 65536 || h > 65536)
        return NULL;
    get_size(p, kIOSurfacePixelFormat, &pf);
    size_t minrow = w * bpe;
    if (!get_size(p, kIOSurfaceBytesPerRow, &bpr) || bpr < minrow) bpr = (minrow + 63) & ~(size_t)63;  /* Apple aligns rows to 64 */
    if (get_size(p, kIOSurfaceAllocSize, &alloc) && alloc < bpr * h) alloc = 0;
    if (!alloc) alloc = bpr * h;
    alloc = (alloc + 4095) & ~(size_t)4095;
    if (alloc > SB_IOSURFACE_MAX_BYTES) return NULL;
    struct __IOSurface *s = SBCFObjectCreate(SB_CF_IOSURFACE, sizeof(*s), iosurface_destroy);
    if (!s) return NULL;
    s->base = mmap(NULL, alloc, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);  /* zero filled */
    if (s->base == MAP_FAILED) { s->base = NULL; free(s); return NULL; }
    pthread_mutex_init(&s->mutex, NULL);
    s->id = __atomic_fetch_add(&next_id, 1, __ATOMIC_RELAXED);
    s->width = w; s->height = h; s->bpe = bpe; s->bpr = bpr; s->alloc = alloc; s->pixel_format = (uint32_t)pf;
    return s;
}
IOSurfaceID IOSurfaceGetID(IOSurfaceRef s) { return s ? s->id : 0; }
size_t IOSurfaceGetWidth(IOSurfaceRef s) { return s ? s->width : 0; }
size_t IOSurfaceGetHeight(IOSurfaceRef s) { return s ? s->height : 0; }
size_t IOSurfaceGetBytesPerRow(IOSurfaceRef s) { return s ? s->bpr : 0; }
size_t IOSurfaceGetBytesPerElement(IOSurfaceRef s) { return s ? s->bpe : 0; }
size_t IOSurfaceGetElementWidth(IOSurfaceRef s) { return s ? 1 : 0; }
size_t IOSurfaceGetElementHeight(IOSurfaceRef s) { return s ? 1 : 0; }
size_t IOSurfaceGetAllocSize(IOSurfaceRef s) { return s ? s->alloc : 0; }
uint32_t IOSurfaceGetPixelFormat(IOSurfaceRef s) { return s ? s->pixel_format : 0; }
void *IOSurfaceGetBaseAddress(IOSurfaceRef s) { return s ? s->base : NULL; }
size_t IOSurfaceGetPlaneCount(IOSurfaceRef s) { (void)s; return 0; }
size_t IOSurfaceGetWidthOfPlane(IOSurfaceRef s, size_t p) { (void)s; (void)p; return 0; }
size_t IOSurfaceGetHeightOfPlane(IOSurfaceRef s, size_t p) { (void)s; (void)p; return 0; }
size_t IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef s, size_t p) { (void)s; (void)p; return 0; }
size_t IOSurfaceGetBytesPerElementOfPlane(IOSurfaceRef s, size_t p) { (void)s; (void)p; return 0; }
void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef s, size_t p) { (void)s; (void)p; return NULL; }

IOReturn IOSurfaceLock(IOSurfaceRef s, IOOptionBits options, uint32_t *seed)
{
    if (!s) return kIOReturnBadArgument;
    if (!(options & kIOSurfaceLockAvoidSync) && sb_iosurface_before_lock(s)) return kIOReturnError;
    pthread_mutex_lock(&s->mutex);
    ++s->lock_depth;
    if (!(options & kIOSurfaceLockReadOnly)) s->lock_writes = 1;
    if (seed) *seed = s->seed;
    pthread_mutex_unlock(&s->mutex);
    return kIOReturnSuccess;
}
IOReturn IOSurfaceUnlock(IOSurfaceRef s, IOOptionBits options, uint32_t *seed)
{
    if (!s) return kIOReturnBadArgument;
    pthread_mutex_lock(&s->mutex);
    if (s->lock_depth <= 0) { pthread_mutex_unlock(&s->mutex); return kIOReturnError; }
    int last = --s->lock_depth == 0, wrote = last && s->lock_writes && !(options & kIOSurfaceLockReadOnly);
    if (last) s->lock_writes = 0;
    if (wrote) ++s->seed;
    if (seed) *seed = s->seed;
    pthread_mutex_unlock(&s->mutex);
    if (wrote) sb_iosurface_after_unlock(s, 1);
    return kIOReturnSuccess;
}
