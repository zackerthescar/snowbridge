#ifndef SB_IOSURFACE_INTERNAL_H
#define SB_IOSURFACE_INTERNAL_H
#include <IOSurface/IOSurface.h>
#include <pthread.h>
#include "sb-cf-internal.h"
#define SB_CF_IOSURFACE 64
struct SBSurfaceBinding;          /* a GL texture aliasing this surface (cgl_iosurface.c) */
struct __IOSurface {
    struct SBCFObjectHeader cf;
    IOSurfaceID id;
    size_t width, height, bpe, bpr, alloc;
    uint32_t pixel_format;
    void *base;
    int lock_depth;               /* nesting of IOSurfaceLock */
    int lock_writes;              /* any nested lock without ReadOnly */
    uint32_t seed;
    /* --- GL coherence state, owned by cgl_iosurface.c, guarded by `mutex` --- */
    pthread_mutex_t mutex;
    uint64_t seq;                 /* bumped on every content change (CPU unlock-with-write or GPU write mark) */
    uint64_t mem_seq;             /* seq the CPU memory reflects */
    struct SBSurfaceBinding *bindings;
    struct SBSurfaceBinding *gpu_writer;   /* binding whose texture holds data newer than memory */
    struct sb_alias *alias;       /* one GPU allocation shared by all alias bindings (sb_alias.c); NULL = CPU-copy mode */
    uint64_t alias_seq;           /* seq of the memory contents the alias storage holds (valid while no alias writer is dirty) */
};
/* Implemented in cgl_iosurface.c. Called with surface->mutex NOT held. */
int sb_iosurface_before_lock(struct __IOSurface *s);               /* pull GPU-newer data into memory */
/* Read one rectangle of GPU-newer contents, tightly packed, without bringing the whole surface into memory.  Returns the pixels
 * (valid until this thread's next call), or NULL when memory is current or the driver cannot: lock the surface instead. */
const void *sb_iosurface_read_rect(struct __IOSurface *s, int x, int y, int w, int h);
void sb_iosurface_after_unlock(struct __IOSurface *s, int wrote);  /* push CPU-newer data to textures */
void sb_iosurface_destroying(struct __IOSurface *s);               /* drop all bindings */
#endif
