/* SnowBridge compat: ONE GPU allocation per IOSurface, imported as a texture in every share group that binds it.
 *
 * Apple IOSurfaces alias one GPU allocation across processes; GL share groups on Linux cannot share objects, so without this the compat layer
 * keeps a texture per group in sync with CPU copies (cgl_iosurface.c).  Here the allocation is made by Vulkan (exportable opaque fd) and imported
 * through GL_EXT_memory_object_fd + glTexStorageMem2DEXT (the only mechanism that also accepts GL_TEXTURE_RECTANGLE; EGLImage cannot; see
 * tests/host-gl/share-probe.c and docs/executor.md).  No Vulkan queue work is ever submitted: Vulkan is only the allocator.
 *
 * Ordering between contexts of different groups uses EGL fence sync objects (display-wide):  the producer publishes a fence when it flushes
 * (sb_alias_publish), a consumer waits on it server-side before sampling (sb_alias_wait).  Never glFinish.
 *
 * Imported storage is immutable (TexStorage): redefining the texture (glTexImage2D) needs a fresh texture object under the same name
 * (sb_alias_unimport).
 * Environment: SNOWBRIDGE_GL_ALIAS=1 enables it (default off until guest acceptance; otherwise the CPU-copy path of cgl_iosurface.c is used).
 */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include "sb-alias.h"
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#ifdef SB_HAVE_VULKAN
#include <vulkan/vulkan.h>
/* GL_EXT_memory_object entry points are not exported by libOpenGL: resolve through EGL */
#define SB_GLFN(ret, name, args) static ret (*p_##name) args;
SB_GLFN(void, glCreateMemoryObjectsEXT, (GLsizei, GLuint *)) SB_GLFN(void, glDeleteMemoryObjectsEXT, (GLsizei, const GLuint *))
SB_GLFN(void, glMemoryObjectParameterivEXT, (GLuint, GLenum, const GLint *)) SB_GLFN(void, glImportMemoryFdEXT, (GLuint, GLuint64, GLenum, GLint))
SB_GLFN(void, glTexStorageMem2DEXT, (GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, GLuint64))
SB_GLFN(void, glGetUnsignedBytei_vEXT, (GLenum, GLuint, GLubyte *)) SB_GLFN(void, glGetUnsignedBytevEXT, (GLenum, GLubyte *))
#define glCreateMemoryObjectsEXT p_glCreateMemoryObjectsEXT
#define glDeleteMemoryObjectsEXT p_glDeleteMemoryObjectsEXT
#define glMemoryObjectParameterivEXT p_glMemoryObjectParameterivEXT
#define glImportMemoryFdEXT p_glImportMemoryFdEXT
#define glTexStorageMem2DEXT p_glTexStorageMem2DEXT
#define glGetUnsignedBytei_vEXT p_glGetUnsignedBytei_vEXT
#define glGetUnsignedBytevEXT p_glGetUnsignedBytevEXT
static int load_gl_entry_points(void)
{
#define L(n) if (!(p_##n = (void *)eglGetProcAddress(#n))) return -1;
    L(glCreateMemoryObjectsEXT) L(glDeleteMemoryObjectsEXT) L(glMemoryObjectParameterivEXT) L(glImportMemoryFdEXT) L(glTexStorageMem2DEXT)
    L(glGetUnsignedBytei_vEXT) L(glGetUnsignedBytevEXT)
#undef L
    return 0;
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_state;                       /* 0 = not tried, 1 = ready, -1 = unavailable */
static VkInstance g_inst; static VkPhysicalDevice g_pd; static VkDevice g_dev;
static PFN_vkGetMemoryFdKHR g_get_fd;
static unsigned long g_created, g_fallbacks, g_imports, g_live;
static EGLSyncKHR (*p_create_sync)(EGLDisplay, EGLenum, const EGLint *);
static EGLBoolean (*p_destroy_sync)(EGLDisplay, EGLSyncKHR);
static EGLint (*p_wait_sync)(EGLDisplay, EGLSyncKHR, EGLint);
static EGLint (*p_client_wait)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR);

struct sb_alias {
    int refs; int w, h; GLenum internal; VkFormat vkfmt;
    VkImage img; VkDeviceMemory mem; VkDeviceSize size; int fd;    /* fd kept open; each import dups it */
    pthread_mutex_t lock;
    EGLSyncKHR fence; uint64_t fence_serial;                       /* latest publish */
    int zeroed;
};

static int has_gl_ext(const char *n) { const char *e = (const char *)glGetString(GL_EXTENSIONS); return e && strstr(e, n) != NULL; }
static VkFormat map_format(GLenum internal)
{
    switch (internal) {
    case GL_RGBA8: return VK_FORMAT_B8G8R8A8_UNORM;
    case GL_RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case GL_RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}
static void vk_atexit(void)
{
    /* NVIDIA's EGL/GL teardown at process exit crashes while a Vulkan device is still alive in the same process (observed with imported memory
     * objects): drop the Vulkan device first (atexit handlers run in reverse order of registration; this one is registered after EGL's). */
    if (g_dev) { vkDeviceWaitIdle(g_dev); vkDestroyDevice(g_dev, NULL); g_dev = VK_NULL_HANDLE; }
    if (g_inst) { vkDestroyInstance(g_inst, NULL); g_inst = VK_NULL_HANDLE; }
}
static int init_locked(void)
{
    const char *e = getenv("SNOWBRIDGE_GL_ALIAS"); if (!e || strcmp(e, "1")) return -1;      /* opt-in until guest acceptance (DESIGN.md "Presentation redesign"): SNOWBRIDGE_GL_ALIAS=1 */
    if (!has_gl_ext("GL_EXT_memory_object_fd") || !has_gl_ext("GL_EXT_memory_object")) { SB_LOG("IOSurface aliasing: GL_EXT_memory_object_fd missing\n"); return -1; }
    if (load_gl_entry_points()) return -1;
    GLint nu = 0; glGetIntegerv(GL_NUM_DEVICE_UUIDS_EXT, &nu); GLubyte uuid[16] = { 0 }, duuid[16] = { 0 };
    if (!nu) return -1;
    glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, uuid); glGetUnsignedBytevEXT(GL_DRIVER_UUID_EXT, duuid); glGetError();
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "snowbridge", 1, "snowbridge", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &ai };
    if (vkCreateInstance(&ici, NULL, &g_inst)) { SB_LOG("IOSurface aliasing: no Vulkan instance\n"); return -1; }
    uint32_t n = 0; vkEnumeratePhysicalDevices(g_inst, &n, NULL); VkPhysicalDevice pds[16]; if (n > 16) n = 16; vkEnumeratePhysicalDevices(g_inst, &n, pds);
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceIDProperties id = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES }; VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
        vkGetPhysicalDeviceProperties2(pds[i], &p2);
        if (!memcmp(id.deviceUUID, uuid, 16) && !memcmp(id.driverUUID, duuid, 16)) { g_pd = pds[i]; SB_LOG("IOSurface aliasing: Vulkan device %s\n", p2.properties.deviceName); break; }
    }
    if (!g_pd) { SB_LOG("IOSurface aliasing: no Vulkan device matches the GL device/driver UUID: falling back to CPU copies\n"); return -1; }
    float prio = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    const char *ext[] = { "VK_KHR_external_memory", "VK_KHR_external_memory_fd" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qi, 0, 0, 2, ext };
    if (vkCreateDevice(g_pd, &dci, NULL, &g_dev)) { SB_LOG("IOSurface aliasing: vkCreateDevice failed\n"); return -1; }
    g_get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(g_dev, "vkGetMemoryFdKHR"); if (!g_get_fd) return -1;
    EGLDisplay d = sb_egl_display(); const char *ee = d ? eglQueryString(d, EGL_EXTENSIONS) : NULL;
    if (!ee || !strstr(ee, "EGL_KHR_fence_sync")) { SB_LOG("IOSurface aliasing: EGL_KHR_fence_sync missing\n"); return -1; }
    p_create_sync = (void *)eglGetProcAddress("eglCreateSyncKHR"); p_destroy_sync = (void *)eglGetProcAddress("eglDestroySyncKHR");
    p_wait_sync = (void *)eglGetProcAddress("eglWaitSyncKHR"); p_client_wait = (void *)eglGetProcAddress("eglClientWaitSyncKHR");
    if (!p_create_sync || !p_destroy_sync || !p_client_wait) return -1;
    if (!strstr(ee, "EGL_KHR_wait_sync")) p_wait_sync = NULL;                       /* fall back to a client wait */
    atexit(vk_atexit);
    fprintf(stderr, "snowbridge-gl: IOSurface aliasing: one GPU allocation per surface (Vulkan memory + GL_EXT_memory_object_fd), %s sync\n", p_wait_sync ? "server-side" : "client-side");
    return 0;
}
int sb_alias_available(void)
{
    pthread_mutex_lock(&g_lock);
    if (!g_state) g_state = init_locked() == 0 ? 1 : -1;
    int r = g_state > 0; pthread_mutex_unlock(&g_lock); return r;
}
struct sb_alias *sb_alias_create(int w, int h, GLenum internal)
{
    if (!sb_alias_available()) return NULL;
    VkFormat fmt = map_format(internal); if (fmt == VK_FORMAT_UNDEFINED || w <= 0 || h <= 0) { __atomic_add_fetch(&g_fallbacks, 1, __ATOMIC_RELAXED); return NULL; }
    VkPhysicalDeviceExternalImageFormatInfo efi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT };
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkPhysicalDeviceImageFormatInfo2 fi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &efi, fmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0 };
    VkExternalImageFormatProperties efp = { VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES }; VkImageFormatProperties2 fp = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &efp };
    if (vkGetPhysicalDeviceImageFormatProperties2(g_pd, &fi, &fp) || !(efp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) ||
        (uint32_t)w > fp.imageFormatProperties.maxExtent.width || (uint32_t)h > fp.imageFormatProperties.maxExtent.height) { __atomic_add_fetch(&g_fallbacks, 1, __ATOMIC_RELAXED); return NULL; }
    struct sb_alias *a = calloc(1, sizeof *a); if (!a) return NULL;
    a->refs = 1; a->w = w; a->h = h; a->internal = internal; a->vkfmt = fmt; a->fd = -1; pthread_mutex_init(&a->lock, NULL);
    VkExternalMemoryImageCreateInfo ex = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT };
    VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ex, 0, VK_IMAGE_TYPE_2D, fmt, { (uint32_t)w, (uint32_t)h, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0, 0, VK_IMAGE_LAYOUT_UNDEFINED };
    if (vkCreateImage(g_dev, &ic, NULL, &a->img)) goto fail;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(g_dev, a->img, &mr);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(g_pd, &mp); uint32_t type = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { type = i; break; }
    if (type == ~0u) goto fail;
    VkMemoryDedicatedAllocateInfo da = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, 0, a->img, 0 };
    VkExportMemoryAllocateInfo eai = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &da, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT };
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &eai, mr.size, type };
    if (vkAllocateMemory(g_dev, &mai, NULL, &a->mem)) goto fail;
    if (vkBindImageMemory(g_dev, a->img, a->mem, 0)) goto fail;
    VkMemoryGetFdInfoKHR gi = { VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, 0, a->mem, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT };
    if (g_get_fd(g_dev, &gi, &a->fd)) goto fail;
    a->size = mr.size;
    __atomic_add_fetch(&g_created, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_live, 1, __ATOMIC_RELAXED);
    return a;
fail:
    if (a->mem) vkFreeMemory(g_dev, a->mem, NULL); if (a->img) vkDestroyImage(g_dev, a->img, NULL);
    if (a->fd >= 0) close(a->fd);
    pthread_mutex_destroy(&a->lock); free(a); __atomic_add_fetch(&g_fallbacks, 1, __ATOMIC_RELAXED); return NULL;
}
struct sb_alias *sb_alias_retain(struct sb_alias *a) { if (a) __atomic_add_fetch(&a->refs, 1, __ATOMIC_RELAXED); return a; }
void sb_alias_release(struct sb_alias *a)
{
    if (!a || __atomic_sub_fetch(&a->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (a->fence) { EGLDisplay d = sb_egl_display(); if (d != EGL_NO_DISPLAY) p_destroy_sync(d, a->fence); }
    vkDestroyImage(g_dev, a->img, NULL); vkFreeMemory(g_dev, a->mem, NULL); close(a->fd);
    pthread_mutex_destroy(&a->lock); free(a); __atomic_sub_fetch(&g_live, 1, __ATOMIC_RELAXED);
}
int sb_alias_matches(const struct sb_alias *a, int w, int h, GLenum internal) { return a && a->w == w && a->h == h && a->internal == internal; }

/* sampling state kept across re-creating a texture name */
struct texstate { GLint v[8]; GLfloat border[4]; };
static const GLenum tex_keys[8] = { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R, GL_TEXTURE_BASE_LEVEL, GL_TEXTURE_MAX_LEVEL, GL_DEPTH_TEXTURE_MODE };
static void save_state(GLenum target, struct texstate *s)
{ for (int i = 0; i < 7; ++i) glGetTexParameteriv(target, tex_keys[i], &s->v[i]); glGetTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, s->border); glGetError(); }
static void restore_state(GLenum target, const struct texstate *s)
{ for (int i = 0; i < 7; ++i) glTexParameteri(target, tex_keys[i], s->v[i]); glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, s->border); glGetError(); }

/* Deleting a texture detaches it from the framebuffers bound at that moment: remember those attachments (queried from GL, so private
 * executor attachments that bypass our hooks are covered too) and restore them after the name is recreated. */
struct fbo_att { GLenum which; GLint fbo; GLenum att; GLint level; };
static int scan_bound_fbos(GLuint tex, struct fbo_att *out)
{
    int n = 0;
    for (int w = 0; w < 2; ++w) {
        GLenum bind = w ? GL_READ_FRAMEBUFFER : GL_DRAW_FRAMEBUFFER; GLint fbo = 0; glGetIntegerv(w ? GL_READ_FRAMEBUFFER_BINDING : GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
        if (!fbo) continue;
        for (int a = 0; a < 8 && n < 16; ++a) {
            GLint type = 0, name = 0, level = 0;
            glGetFramebufferAttachmentParameteriv(bind, GL_COLOR_ATTACHMENT0 + a, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
            if (type != GL_TEXTURE) continue;
            glGetFramebufferAttachmentParameteriv(bind, GL_COLOR_ATTACHMENT0 + a, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
            if ((GLuint)name != tex) continue;
            glGetFramebufferAttachmentParameteriv(bind, GL_COLOR_ATTACHMENT0 + a, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL, &level);
            out[n++] = (struct fbo_att){ bind, fbo, GL_COLOR_ATTACHMENT0 + a, level };
        }
    }
    glGetError(); return n;
}
static void restore_fbo_atts(GLenum target, GLuint tex, const struct fbo_att *at, int n)
{
    GLint d = 0, r = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &d); glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &r);
    for (int i = 0; i < n; ++i) { glBindFramebuffer(at[i].which, (GLuint)at[i].fbo); glFramebufferTexture2D(at[i].which, at[i].att, target, tex, at[i].level); }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)d); glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)r);
}
/* Give texture `tex` (bound to `target` in the current context) the aliased storage.  The name is recreated (immutable storage cannot replace
 * an existing image); sampling parameters are carried over.  Returns -1 on failure, 0 = done in place, 1 = the name was re-created. */
int sb_alias_import(struct sb_alias *a, GLenum target, GLuint tex)
{
    /* Re-creating a texture NAME needs glBindTexture to create objects for arbitrary names, which core profiles forbid: compat contexts only. */
    { GLint mask = 0; glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask); if (mask & GL_CONTEXT_CORE_PROFILE_BIT) { __atomic_add_fetch(&g_fallbacks, 1, __ATOMIC_RELAXED); return -1; } }
    GLenum prior = glGetError(); (void)prior;
    struct texstate st; memset(&st, 0, sizeof st); st.v[0] = GL_LINEAR; st.v[1] = GL_LINEAR; st.v[2] = st.v[3] = st.v[4] = GL_CLAMP_TO_EDGE; st.v[6] = 1000;
    /* A MUTABLE texture can be given immutable storage in place: the object (parameters, FBO attachments in every framebuffer) stays.  Only a
     * name that already has immutable storage (an earlier import) has to be deleted and re-created. */
    int had = glIsTexture(tex), recreated = 0; struct fbo_att atts[16]; int natt = 0;
    if (had) { glBindTexture(target, tex); GLint imm = 0; glGetTexParameteriv(target, GL_TEXTURE_IMMUTABLE_FORMAT, &imm);
        if (imm) { save_state(target, &st); natt = scan_bound_fbos(tex, atts); glDeleteTextures(1, &tex); recreated = 1; } }
    glBindTexture(target, tex);
    int fd = dup(a->fd); if (fd < 0) return -1;
    GLuint mo = 0; glCreateMemoryObjectsEXT(1, &mo); GLint ded = 1; glMemoryObjectParameterivEXT(mo, GL_DEDICATED_MEMORY_OBJECT_EXT, &ded);
    glImportMemoryFdEXT(mo, a->size, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);          /* takes the fd */
    glTexParameteri(target, GL_TEXTURE_TILING_EXT, GL_OPTIMAL_TILING_EXT);
    glTexStorageMem2DEXT(target, 1, a->internal, a->w, a->h, mo, 0);
    glDeleteMemoryObjectsEXT(1, &mo);
    GLenum err = glGetError();
    if (err) { SB_LOG("IOSurface alias import failed: GL error 0x%x\n", err); glDeleteTextures(1, &tex); glBindTexture(target, tex); return -1; }
    if (recreated) restore_state(target, &st);
    if (natt) restore_fbo_atts(target, tex, atts, natt);
    glBindTexture(target, tex);
    if (!a->zeroed) { glClearTexImage(tex, 0, GL_RGBA, GL_FLOAT, NULL); a->zeroed = 1; glGetError(); }   /* new allocations start zeroed */
    __atomic_add_fetch(&g_imports, 1, __ATOMIC_RELAXED);
    SB_LOG("IOSurface alias: tex %u now imports allocation %p (%dx%d fmt 0x%x)\n", tex, (void *)a, a->w, a->h, a->internal);
    return recreated;
}
/* Turn an aliased (immutable) texture back into an ordinary empty texture object of the same name (before glTexImage2D redefines it). */
void sb_alias_unimport(GLenum target, GLuint tex)
{
    SB_LOG("IOSurface alias: tex %u UNIMPORTED (redefined)\n", tex);
    struct texstate st; memset(&st, 0, sizeof st); save_state(target, &st);
    struct fbo_att atts[16]; int natt = scan_bound_fbos(tex, atts);
    glDeleteTextures(1, &tex); glBindTexture(target, tex); restore_state(target, &st);
    if (natt) { restore_fbo_atts(target, tex, atts, natt); glBindTexture(target, tex); }
}
/* Producer: everything this context has submitted so far must be visible to later waiters. */
void sb_alias_publish(struct sb_alias *a)
{
    static int nosync = -1; if (nosync < 0) nosync = getenv("SNOWBRIDGE_ALIAS_NOSYNC") != NULL;
    EGLDisplay d = sb_egl_display(); if (!a || d == EGL_NO_DISPLAY || nosync) return;
    /* The new fence replaces the old one, so it must also cover it: make this context wait (server side) for the previous publisher first,
     * otherwise a consumer of the newest fence would not be ordered after that producer. */
    pthread_mutex_lock(&a->lock);
    EGLSyncKHR old = a->fence;
    if (old) { if (p_wait_sync) p_wait_sync(d, old, 0); else p_client_wait(d, old, 0, 1000000000ull); }
    a->fence = p_create_sync(d, EGL_SYNC_FENCE_KHR, NULL); glFlush(); ++a->fence_serial;
    if (old) p_destroy_sync(d, old);
    pthread_mutex_unlock(&a->lock);
}
/* Consumer: server-side wait for the latest published fence unless this context already saw it. `seen` is per (context, alias). */
void sb_alias_wait(struct sb_alias *a, uint64_t *seen)
{
    static int nosync = -1; if (nosync < 0) nosync = getenv("SNOWBRIDGE_ALIAS_NOSYNC") != NULL;
    EGLDisplay d = sb_egl_display(); if (!a || d == EGL_NO_DISPLAY || nosync) return;
    /* The fence must stay alive while the wait is issued: a producer on another thread replaces (and destroys) it under the same lock. */
    pthread_mutex_lock(&a->lock);
    EGLSyncKHR f = a->fence; uint64_t serial = a->fence_serial;
    if (f && !(seen && *seen >= serial)) {
        if (p_wait_sync) p_wait_sync(d, f, 0); else p_client_wait(d, f, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, 1000000000ull);   /* bounded: never hold the lock for ever */
        if (seen) *seen = serial;
    }
    pthread_mutex_unlock(&a->lock);
}
void sb_alias_stats(char *buf, size_t n)
{ snprintf(buf, n, "alias: created=%lu live=%lu imports=%lu fallbacks=%lu", g_created, g_live, g_imports, g_fallbacks); }
#else   /* no Vulkan: aliasing unavailable, everything falls back to CPU copies */
int sb_alias_available(void) { return 0; }
struct sb_alias *sb_alias_create(int w, int h, GLenum internal) { (void)w; (void)h; (void)internal; return NULL; }
struct sb_alias *sb_alias_retain(struct sb_alias *a) { return a; }
void sb_alias_release(struct sb_alias *a) { (void)a; }
int sb_alias_matches(const struct sb_alias *a, int w, int h, GLenum internal) { (void)a; (void)w; (void)h; (void)internal; return 0; }
int sb_alias_import(struct sb_alias *a, GLenum target, GLuint tex) { (void)a; (void)target; (void)tex; return -1; }
void sb_alias_unimport(GLenum target, GLuint tex) { (void)target; (void)tex; }
void sb_alias_publish(struct sb_alias *a) { (void)a; }
void sb_alias_wait(struct sb_alias *a, uint64_t *seen) { (void)a; (void)seen; }
void sb_alias_stats(char *buf, size_t n) { snprintf(buf, n, "alias: unavailable (built without Vulkan)"); }
#endif
