/* Linux replacement for direct-display-sender-host.c (macOS display-agent presenter over Mach ports).
 * "No destination" is the original code's own result when no agent endpoint exists: DisplaySenderReady
 * is 0 and submissions fail with GL_INVALID_OPERATION; the executor never advertises
 * DG_CAP_SURFACE_PRESENT_VERSION without VIM_OPENGL_DISPLAY_ENDPOINT. */
static void DGDisplaySenderStop(const void *owner){(void)owner;}
static GLenum DGDisplaySubmitSealedMirror(const void *owner,struct DGSurfaceSnapshot *v,uint64_t *ticket,
    int mirror,uint64_t mirror_offset,uint32_t mirror_pitch)
{(void)owner;(void)v;(void)ticket;(void)mirror;(void)mirror_offset;(void)mirror_pitch;return GL_INVALID_OPERATION;}
static GLenum DGDisplaySubmitSealed(const void *owner,struct DGSurfaceSnapshot *v,uint64_t *ticket)
{(void)owner;(void)v;(void)ticket;return GL_INVALID_OPERATION;}
static GLenum DGDisplaySubmitVersion(struct DGHostContext *c,struct DGSurfaceSnapshot *v,uint64_t *ticket)
{(void)c;(void)v;(void)ticket;return GL_INVALID_OPERATION;}
static int DGDisplaySenderReady(const void *owner){(void)owner;return 0;}
