/* SnowBridge capability policy.  The executor derives most HELLO bits from the host driver (dlsym probes, which
 * sb_dlsym answers from the real driver's version/extensions).  This file removes the bits whose guest-visible behaviour
 * depends on an Apple path that has no Linux implementation (yet).  Each entry says why; docs/executor.md
 * carries the full audit table.  $SNOWBRIDGE_GL_UNMASK=1 disables the mask for bring-up experiments only. */
#include "snowbridge-policy.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* wire.h constants repeated here (the wire is fixed; a static assert in the executor TU is not possible from this file) */
#define CAP_APPLE_VIDEO_TEXTURES (UINT64_C(1) << 58)
#define F1_IOSURFACE_PACKED_422 32u
#define F2_APPLE_ARRAYS (1u << 16)
#define F3_CL_SHAREGROUP 32u
#define F3_VIDEO_IOSURFACE 64u

static int unmasked(void) { const char *e = getenv("SNOWBRIDGE_GL_UNMASK"); return e && *e && strcmp(e, "0"); }

void SBPolicyMaskCaps(uint64_t *caps)
{
    if (unmasked()) return;
    /* ycbcr_422 / client_storage / texture_range are APPLE-only: advertised only once emulated (wire test pending) */
    *caps &= ~CAP_APPLE_VIDEO_TEXTURES;
}
void SBPolicyMaskFeatures(uint32_t *f1, uint32_t *f2, uint32_t *f3)
{
    if (unmasked()) return;
    *f1 &= ~F1_IOSURFACE_PACKED_422;   /* packed 4:2:2 IOSurfaces need GL_APPLE_ycbcr_422 sampling */
    *f2 &= ~F2_APPLE_ARRAYS;           /* APPLE_vertex_array_range / element_array: no host equivalent wired yet */
    *f3 &= ~F3_VIDEO_IOSURFACE;        /* VideoToolbox IOSurface import is macOS-only */
#ifdef SNOWBRIDGE_NO_OPENCL
    *f3 &= ~F3_CL_SHAREGROUP;
#endif
}
