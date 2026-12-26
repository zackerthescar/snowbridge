/* Internal interface between cgl_egl.c, cgl_iosurface.c, glproc.c and apple_emul.c. */
#ifndef SB_EGL_H
#define SB_EGL_H
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <pthread.h>
#include <stdint.h>
#include <OpenGL/OpenGL.h>
#include <IOSurface/IOSurface.h>

struct sb_group {
    int refs;                       /* contexts in the group (+ pending services) */
    EGLContext canonical;           /* first context created in the group; stays valid while refs>0 */
    pthread_mutex_t lock;           /* guards `bindings`, `pending` */
    struct SBSurfaceBinding *bindings;   /* IOSurface textures of this group (cgl_iosurface.c) */
    int pending;                    /* some binding may be stale vs its surface */
    struct sb_texattr *texattr; unsigned ntexattr, captexattr;   /* APPLE texture_range/storage hint state (pixelstore.c) */
    struct sb_fence *fences; unsigned next_fence;    /* GL_APPLE_fence emulation (apple_emul.c) */
    EGLContext service;             /* lazily created context used to pull GPU data when no group context is current */
    pthread_mutex_t service_lock;
    struct sb_ctx *last_ctx; GLsync handoff;   /* cross-context ordering: fence from the context that last left (see CGLSetCurrentContext) */
};
struct sb_pixfmt { int profile, accelerated, depth, stencil, renderer, screens; };
struct sb_ctx {
    struct _CGLContextObject pub;   /* first member: CGLContextObj == struct sb_ctx * */
    EGLContext egl;
    struct sb_group *group;
    struct sb_pixfmt *pf;           /* owned copy */
    int refs, profile, screen;
    int gl_major, gl_minor;
    int row_bytes[2];               /* GL_UNPACK/PACK_ROW_BYTES_APPLE (pixelstore.c) */
    int client_storage;             /* GL_UNPACK_CLIENT_STORAGE_APPLE */
    int transform_hint;             /* GL_TRANSFORM_HINT_APPLE (0 = GL_DONT_CARE default) */
    int draw_fbo;                   /* currently bound DRAW framebuffer as seen by the bind hooks (cgl_iosurface.c) */
    struct sb_fbo_att { GLint fbo; GLuint tex[8]; unsigned epoch; } fbos[16]; int nfbos;   /* colour attachments per FBO name (kept by the attach hooks) */
    unsigned reset_status, reset_calls; uint64_t reset_polled;   /* GPU reset detection (SBCGLResetStatus) */
    struct sb_alias *alias_dirty[8]; int n_alias_dirty; unsigned reader_gen; int reader_fbo;   /* aliased surfaces this context has drawn into since its last publish */
    int in_begin;                   /* between glBegin and glEnd as seen through the hooks */
    char version_string[160], glsl_string[32];
    char *extension_string;         /* guest-facing host extensions + emulated APPLE ones (apple_emul.c) */   /* guest-visible GL_VERSION / GLSL version (apple_emul.c) */
    int destroyed;
    pthread_t bound_thread; int bound;
};
#define SB_CTX(c) ((struct sb_ctx *)(c))

/* device / display */
EGLDisplay sb_egl_display(void);               /* initialises on first use; EGL_NO_DISPLAY on failure */
int sb_egl_device_is_software(void);
int sb_egl_renderer_id(void);
const char *sb_egl_device_name(void);
/* probe: what the host GL driver advertises (compat profile preferred) */
struct sb_probe { int ok; int major, minor, is_core_only; char *extensions; /* space separated, with trailing space */
    char vendor[128], renderer[256], version[128]; int gl4_core_ok; int vram_mb; /* -1 unknown */ };
const struct sb_probe *sb_gl_probe(void);
int sb_probe_has_extension(const char *name);
void sb_apple_group_released(struct sb_group *g);   /* apple_emul.c */
void sb_apple_texture_deleted(unsigned name);       /* apple_emul.c: glDeleteTextures hook */
void sb_pixelstore_group_released(struct sb_group *g);  /* pixelstore.c */
void sb_texattr_forget(GLuint tex);                      /* pixelstore.c: glDeleteTextures hook */
/* IOSurface hooks (cgl_iosurface.c) */
void sb_iosurface_group_released(struct sb_group *g);
void sb_iosurface_group_closing(struct sb_group *g);     /* before the last context is destroyed */
void sb_iosurface_context_current(struct sb_ctx *c);     /* after eglMakeCurrent: apply deferred uploads */
/* glproc.c */
void sb_glproc_init(void);
void *sb_gl_lookup(const char *name);            /* supported function or NULL; for dlsym(RTLD_DEFAULT,"gl...") */
int sb_gl_name_known(const char *name);
/* diagnostics */
int sb_debug_enabled(void);
#define SB_LOG(...) do { if (sb_debug_enabled()) fprintf(stderr, "snowbridge-gl: " __VA_ARGS__); } while (0)
#endif

void sb_group_wait_handoff(struct sb_group *g);

EGLContext sb_create_shared_egl_context(EGLContext share);

void sb_iosurface_publish_current(void);   /* cgl_iosurface.c: fence-publish the aliased surfaces the current context wrote (call at flush/finish/reply points) */

/* sb_present.c (GPU presentation hand-off, see src/device/sb-present.h) */
int sb_present_active(void);
int sb_present_mirror_wanted(void);
int sb_present_ready(void);
void sb_present_stopped(void);
uint64_t sb_present_submit(struct __IOSurface *surface, int w, int h, uint64_t guest_offset, uint32_t guest_pitch, void *token, int (*wait)(void *), void (*done)(void *));
