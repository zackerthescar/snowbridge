/* share-probe: can ONE GPU allocation be seen by two GL contexts that are NOT in a share group, without CPU copies?
 *   (a) EGL_KHR_gl_texture_2D_image: eglCreateImage from group A's texture, glEGLImageTargetTexStorageEXT / Texture2DOES in group B
 *   (c) a single EGL share group for everything (names translated by the caller): baseline, always works
 *   (b) Vulkan-exported memory fd + GL_EXT_memory_object_fd (compiled separately with -DWITH_VULKAN, see share-probe-vk.c)
 * For each of GL_TEXTURE_2D / GL_TEXTURE_RECTANGLE x {RGBA8 (BGRA upload), RGBA16F}: A renders a pattern into the texture through an FBO, B samples it
 * (draw into its own FBO, read back and compare) and B renders into the shared storage, A reads it back (FBO colour target in both groups).
 * Prints PASS/FAIL/UNSUPPORTED per case and timing per hand-off.   Usage: share-probe [egl-device-index]
 * Build: see tests/host-gl/run-share-probe.sh */
#define EGL_EGLEXT_PROTOTYPES 1
#define GL_GLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#ifndef GL_TEXTURE_RECTANGLE
#define GL_TEXTURE_RECTANGLE 0x84F5
#endif
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec + t.tv_nsec*1e-9; }
static EGLDisplay dpy;
static const int W = 256, H = 128;
static int fails, unsupported, passes;
static EGLContext mkctx(EGLContext share) {
    eglBindAPI(EGL_OPENGL_API);
    EGLint a[] = { EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT, EGL_NONE };
    return eglCreateContext(dpy, EGL_NO_CONFIG_KHR, share, a);
}
static int has_gl_ext(const char *n) { const char *e = (const char *)glGetString(GL_EXTENSIONS); return e && strstr(e, n) != NULL; }
/* fill the currently bound FBO with a pattern depending on `seed` (flat colour + a gradient quad) */
static void paint(float r, float g, float b) {
    glViewport(0, 0, W, H); glDisable(GL_SCISSOR_TEST);
    glClearColor(r, g, b, 1); glClear(GL_COLOR_BUFFER_BIT);
}
static int read_center(GLenum target_fb, float out[4]) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, target_fb);
    glReadPixels(W/2, H/2, 1, 1, GL_RGBA, GL_FLOAT, out);
    return glGetError() == 0;
}
static int near3(const float *p, float r, float g, float b) { return fabsf(p[0]-r) < 0.02f && fabsf(p[1]-g) < 0.02f && fabsf(p[2]-b) < 0.02f; }
static GLuint mk_sampler_prog(GLenum target) {
    const char *vs = "#version 120\nvoid main(){gl_Position=gl_Vertex;gl_TexCoord[0]=gl_MultiTexCoord0;}";
    const char *fs_rect = "#version 120\n#extension GL_ARB_texture_rectangle : enable\nuniform sampler2DRect t;void main(){gl_FragColor=texture2DRect(t,vec2(100.5,60.5));}";
    const char *fs_2d = "#version 120\nuniform sampler2D t;void main(){gl_FragColor=texture2D(t,vec2(0.4,0.47));}";
    GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL); glCompileShader(v);
    const char *fs = target == GL_TEXTURE_RECTANGLE ? fs_rect : fs_2d; glShaderSource(f, 1, &fs, NULL); glCompileShader(f);
    glAttachShader(p, v); glAttachShader(p, f); glLinkProgram(p);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok); return ok ? p : 0;
}
/* sample `tex` (bound to unit 0) into the currently bound FBO (fullscreen quad) */
static void sample_into_fb(GLuint prog, GLenum target, GLuint tex) {
    glViewport(0, 0, W, H); glUseProgram(prog); glUniform1i(glGetUniformLocation(prog, "t"), 0);
    glActiveTexture(GL_TEXTURE0); glBindTexture(target, tex);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1); glEnd(); glUseProgram(0);
}

#ifdef WITH_VULKAN
#include <vulkan/vulkan.h>
#include <unistd.h>
/* (b) Vulkan allocates ONE exportable image; every GL context imports the same opaque fd (GL_EXT_memory_object_fd). */
struct VkShared { VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkImage img; VkDeviceMemory mem; int fd; VkDeviceSize size; int dedicated; };
static struct VkShared g_vk;
static PFN_vkGetMemoryFdKHR p_getfd;
static int vk_init(const unsigned char *gl_uuid)
{
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "share-probe", 1, "x", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &ai };
    if (vkCreateInstance(&ici, NULL, &g_vk.inst)) return -1;
    uint32_t n = 0; vkEnumeratePhysicalDevices(g_vk.inst, &n, NULL); VkPhysicalDevice pds[8]; if (n > 8) n = 8; vkEnumeratePhysicalDevices(g_vk.inst, &n, pds);
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceIDProperties id = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES }; VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
        vkGetPhysicalDeviceProperties2(pds[i], &p2);
        if (!memcmp(id.deviceUUID, gl_uuid, 16)) { g_vk.pd = pds[i]; printf("vulkan device matching the GL renderer: %s\n", p2.properties.deviceName); break; }
    }
    if (!g_vk.pd) return -2;
    float prio = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    const char *ext[] = { "VK_KHR_external_memory", "VK_KHR_external_memory_fd" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qi, 0, 0, 2, ext };
    if (vkCreateDevice(g_vk.pd, &dci, NULL, &g_vk.dev)) return -3;
    p_getfd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryFdKHR"); return p_getfd ? 0 : -4;
}
static int vk_alloc(VkFormat fmt)
{
    if (g_vk.img) { vkDestroyImage(g_vk.dev, g_vk.img, NULL); vkFreeMemory(g_vk.dev, g_vk.mem, NULL); g_vk.img = 0; }
    VkExternalMemoryImageCreateInfo ex = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT };
    VkImageCreateInfo ic = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ex, 0, VK_IMAGE_TYPE_2D, fmt, { W, H, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0, VK_IMAGE_LAYOUT_UNDEFINED };
    if (vkCreateImage(g_vk.dev, &ic, NULL, &g_vk.img)) return -1;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(g_vk.dev, g_vk.img, &mr);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(g_vk.pd, &mp); uint32_t type = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { type = i; break; }
    if (type == ~0u) return -2;
    VkMemoryDedicatedAllocateInfo da = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, 0, g_vk.img, 0 };
    VkExportMemoryAllocateInfo eai = { VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &da, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT };
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &eai, mr.size, type };
    if (vkAllocateMemory(g_vk.dev, &mai, NULL, &g_vk.mem)) return -3;
    if (vkBindImageMemory(g_vk.dev, g_vk.img, g_vk.mem, 0)) return -4;
    g_vk.size = mr.size; g_vk.dedicated = 1; return 0;
}
/* import the Vulkan image into the CURRENT GL context as a texture of `target` */
static GLuint vk_import(GLenum target, GLenum ifmt, const char **why)
{
    int fd = -1; VkMemoryGetFdInfoKHR gi = { VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, 0, g_vk.mem, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT };
    if (p_getfd(g_vk.dev, &gi, &fd)) { *why = "vkGetMemoryFdKHR"; return 0; }
    GLuint mo = 0; glCreateMemoryObjectsEXT(1, &mo);
    GLint ded = 1; glMemoryObjectParameterivEXT(mo, GL_DEDICATED_MEMORY_OBJECT_EXT, &ded);
    glImportMemoryFdEXT(mo, g_vk.size, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd);
    GLuint tex; glGenTextures(1, &tex); glBindTexture(target, tex);
    glTexParameteri(target, GL_TEXTURE_TILING_EXT, GL_OPTIMAL_TILING_EXT);
    glGetError(); glTexStorageMem2DEXT(target, 1, ifmt, W, H, mo, 0);
    GLenum e = glGetError(); if (e) { static char b[64]; snprintf(b, sizeof b, "glTexStorageMem2DEXT error 0x%x", e); *why = b; return 0; }
    return tex;
}
#endif
typedef void (*TargetTexStorageFn)(GLenum, void *, const GLint *);
typedef void (*TargetTex2DFn)(GLenum, void *);
static void run_case2(const char *method, GLenum target, GLenum targetA, GLenum ifmt, const char *name, EGLContext A, EGLContext B);
static void run_case(const char *method, GLenum target, GLenum ifmt, const char *name, EGLContext A, EGLContext B){ run_case2(method, target, target, ifmt, name, A, B); }
static void run_case2(const char *method, GLenum target, GLenum targetA, GLenum ifmt, const char *name, EGLContext A, EGLContext B)
{
    char label[96]; snprintf(label, sizeof label, "%-10s %-9s %-7s", method, target == targetA ? (target == GL_TEXTURE_RECTANGLE ? "RECTANGLE" : "2D") : "2D->RECT", name);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A);
    GLuint texA, fboA;
#ifdef WITH_VULKAN
    if (!strcmp(method, "vk-mem")) {
        const char *why = ""; if (vk_alloc(ifmt == GL_RGBA16F ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_B8G8R8A8_UNORM) < 0) { printf("%s UNSUPPORTED (vkAllocate)\n", label); ++unsupported; return; }
        texA = vk_import(targetA, ifmt, &why); if (!texA) { printf("%s UNSUPPORTED (A import: %s)\n", label, why); ++unsupported; return; }
        glBindTexture(targetA, texA);
    } else
#endif
    { glGenTextures(1, &texA); glBindTexture(targetA, texA);
    glTexImage2D(targetA, 0, ifmt, W, H, 0, GL_RGBA, GL_FLOAT, NULL); }
    glTexParameteri(targetA, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(targetA, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fboA); glBindFramebuffer(GL_FRAMEBUFFER, fboA);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetA, texA, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { printf("%s UNSUPPORTED (A FBO incomplete)\n", label); ++unsupported; return; }
    paint(0.25f, 0.5f, 0.75f); glFinish();
    /* ---- create the image in A ---- */
    EGLImage img = EGL_NO_IMAGE;
    if (!strcmp(method, "egl-image")) {
        EGLAttrib attr[] = { EGL_GL_TEXTURE_LEVEL, 0, EGL_NONE };
        img = eglCreateImage(dpy, A, EGL_GL_TEXTURE_2D, (EGLClientBuffer)(uintptr_t)texA, attr);
        if (img == EGL_NO_IMAGE) { printf("%s UNSUPPORTED (eglCreateImage 0x%x%s)\n", label, eglGetError(), targetA == GL_TEXTURE_RECTANGLE ? ": EGL_GL_TEXTURE_2D from a RECTANGLE texture is not defined" : ""); ++unsupported; return; }
    }
    /* ---- B: bind it ---- */
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, B);
    GLuint texB; glGenTextures(1, &texB); glBindTexture(target, texB);
    double t0 = now();
    if (!strcmp(method, "egl-image")) {
        TargetTexStorageFn st = (TargetTexStorageFn)eglGetProcAddress("glEGLImageTargetTexStorageEXT");
        TargetTex2DFn t2 = (TargetTex2DFn)eglGetProcAddress("glEGLImageTargetTexture2DOES");
        GLenum e; glGetError();
        if (st) { st(target, img, NULL); e = glGetError(); if (e) { printf("%s   (glEGLImageTargetTexStorageEXT -> 0x%x)\n", label, e); st = NULL; } }
        if (!st) { if (!t2) { printf("%s UNSUPPORTED (no EGLImageTarget entry point)\n", label); ++unsupported; return; }
            glBindTexture(target, texB); t2(target, img); e = glGetError(); if (e) { printf("%s UNSUPPORTED (glEGLImageTargetTexture2DOES -> 0x%x)\n", label, e); ++unsupported; return; } }
#ifdef WITH_VULKAN
    } else if (!strcmp(method, "vk-mem")) {
        const char *why = ""; GLuint tb = vk_import(target, ifmt, &why); if (!tb) { printf("%s UNSUPPORTED (B import: %s)\n", label, why); ++unsupported; return; }
        texB = tb; glBindTexture(target, texB);
#endif
    } else {   /* single share group: B IS in A's group, same name */
        texB = texA; glBindTexture(target, texB);
    }
    double t_bind = now() - t0;
    GLuint fboB, prog = mk_sampler_prog(target), fbo_s; GLuint outtex; glGenTextures(1, &outtex);
    glBindTexture(GL_TEXTURE_2D, outtex); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, W, H, 0, GL_RGBA, GL_FLOAT, NULL);
    glGenFramebuffers(1, &fbo_s); glBindFramebuffer(GL_FRAMEBUFFER, fbo_s); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outtex, 0);
    /* 1. B samples what A painted */
    glClearColor(0,0,0,0); glClear(GL_COLOR_BUFFER_BIT);
    sample_into_fb(prog, target, texB);
    float px[4] = {0}; glFinish(); read_center(fbo_s, px);
    int ok_sample = near3(px, 0.25f, 0.5f, 0.75f);
    /* 2. B renders into the shared storage (as FBO colour target), A samples/reads it */
    glGenFramebuffers(1, &fboB); glBindFramebuffer(GL_FRAMEBUFFER, fboB);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, texB, 0);
    int fb_ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    int ok_target = 0; double t_hand = 0;
    if (fb_ok) {
        t0 = now(); paint(0.9f, 0.1f, 0.4f); glFinish(); t_hand = now() - t0;
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A);
        glBindFramebuffer(GL_FRAMEBUFFER, fboA); float p2[4] = {0}; read_center(fboA, p2); ok_target = near3(p2, 0.9f, 0.1f, 0.4f);
        /* A's own sampling of the data B wrote */
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, B);
    }
    /* 3. repeated hand-off timing: A paints, finish, B samples, finish (what a swap+composite costs) */
    double per = 0;
    { enum { N = 200 }; double ts = now();
      for (int i = 0; i < N; ++i) {
          eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A); glBindFramebuffer(GL_FRAMEBUFFER, fboA); paint(0.1f + 0.002f * i, 0.5f, 0.75f); glFlush();
          eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, B); glBindFramebuffer(GL_FRAMEBUFFER, fbo_s); sample_into_fb(prog, target, texB); glFlush();
      }
      glFinish(); per = (now() - ts) / N * 1e6; }
    /* 3b. ordering without glFinish on the producer: A paints + glFlush only, B samples + reads back; count stale reads */
    int stale = 0;
    { for (int i = 0; i < 300; ++i) {
          float v = 0.05f + 0.003f * i;
          eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A); glBindFramebuffer(GL_FRAMEBUFFER, fboA);
          for (int k = 0; k < 4; ++k) paint(v, 0.5f, 0.75f);          /* a little work so A is still busy when B starts */
          glFlush();
          eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, B); glBindFramebuffer(GL_FRAMEBUFFER, fbo_s); glClear(GL_COLOR_BUFFER_BIT); sample_into_fb(prog, target, texB);
          float q[4] = {0}; read_center(fbo_s, q); if (!near3(q, v, 0.5f, 0.75f)) ++stale;
      } }
    /* 4. liveness: A paints AFTER B bound; B must see the new content (alias, not snapshot) */
    int ok_live = 0;
    { eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A); glBindFramebuffer(GL_FRAMEBUFFER, fboA); paint(0.6f, 0.3f, 0.1f); glFinish();
      eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, B); glBindFramebuffer(GL_FRAMEBUFFER, fbo_s); glClear(GL_COLOR_BUFFER_BIT); sample_into_fb(prog, target, texB); glFinish();
      float p3[4] = {0}; read_center(fbo_s, p3); ok_live = near3(p3, 0.6f, 0.3f, 0.1f); }
    int pass = ok_sample && fb_ok && ok_target && ok_live;
    printf("%s %s  live=%s B-samples-A=%s B-target->A-reads=%s  bind %.0f us, paint+finish %.0f us, A->B hand-off loop %.1f us/iter\n", label, pass ? "PASS" : "FAIL", ok_live ? "ok" : "STALE",
           ok_sample ? "ok" : "WRONG", fb_ok ? (ok_target ? "ok" : "WRONG") : "FBO-incomplete", t_bind * 1e6, t_hand * 1e6, per);
    printf("           ordering with only glFlush on the producer: %d/300 stale reads\n", stale);
    if (pass) ++passes; else ++fails;
}
#ifdef WITH_VULKAN
/* byte-order check: BGRA upload into an imported RGBA8 texture, read back as RGBA and via sampling */
static void bgra_check(EGLContext A, VkFormat vf)
{
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A);
    if (vk_alloc(vf) < 0) { printf("bgra-check vk alloc failed\n"); return; }
    const char *why = ""; GLuint t = vk_import(GL_TEXTURE_RECTANGLE, GL_RGBA8, &why); if (!t) { printf("bgra-check import failed %s\n", why); return; }
    glBindTexture(GL_TEXTURE_RECTANGLE, t);
    static uint8_t px[256 * 128 * 4]; for (int i = 0; i < W * H; ++i) { px[4*i] = 0; px[4*i+1] = 0; px[4*i+2] = 255; px[4*i+3] = 255; }   /* BGRA bytes: red */
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glTexSubImage2D(GL_TEXTURE_RECTANGLE, 0, 0, 0, W, H, GL_BGRA, GL_UNSIGNED_BYTE, px);
    { static uint32_t w32[256 * 128]; for (int i = 0; i < W * H; ++i) w32[i] = 0xFFFF0000u;   /* BGRA packed REV: opaque red */
      glTexSubImage2D(GL_TEXTURE_RECTANGLE, 0, 0, 0, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, w32); }
    static uint8_t back[256 * 128 * 4]; glGetTexImage(GL_TEXTURE_RECTANGLE, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    printf("bgra-check vk fmt %d: uploaded BGRA red; GetTexImage RGBA -> %u,%u,%u,%u (want 255,0,0,255) err=0x%x\n", (int)vf, back[0], back[1], back[2], back[3], glGetError());
    GLuint fb; glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, t, 0);
    glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, back); printf("   via FBO ReadPixels RGBA -> %u,%u,%u,%u\n", back[0], back[1], back[2], back[3]);
}
#endif
int main(int argc, char **argv)
{
    PFNEGLQUERYDEVICESEXTPROC qd = (void *)eglGetProcAddress("eglQueryDevicesEXT");
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDeviceEXT devs[8]; EGLint n = 0; qd(8, devs, &n);
    int di = argc > 1 ? atoi(argv[1]) : 0; dpy = gpd(EGL_PLATFORM_DEVICE_EXT, devs[di], NULL);
    EGLint a, b; if (!eglInitialize(dpy, &a, &b)) { printf("eglInitialize failed\n"); return 2; }
    const char *e = eglQueryString(dpy, EGL_EXTENSIONS);
    printf("EGL %d.%d  KHR_gl_texture_2D_image=%d KHR_image_base=%d EXT_image_dma_buf_import=%d\n", a, b, !!strstr(e, "EGL_KHR_gl_texture_2D_image"), !!strstr(e, "EGL_KHR_image_base"), !!strstr(e, "EGL_EXT_image_dma_buf_import"));
    EGLContext A = mkctx(EGL_NO_CONTEXT), B = mkctx(EGL_NO_CONTEXT), Bshared = mkctx(A);
    if (!A || !B || !Bshared) { printf("context creation failed\n"); return 2; }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A);
    printf("GL: %s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    printf("EGLImageTargetTexStorageEXT=%p EGLImageTargetTexture2DOES=%p GL_OES_EGL_image=%d GL_EXT_EGL_image_storage=%d GL_EXT_memory_object_fd=%d GL_EXT_semaphore_fd=%d\n",
        (void *)eglGetProcAddress("glEGLImageTargetTexStorageEXT"), (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES"), has_gl_ext("GL_OES_EGL_image"),
        has_gl_ext("GL_EXT_EGL_image_storage"), has_gl_ext("GL_EXT_memory_object_fd"), has_gl_ext("GL_EXT_semaphore_fd"));
    static const struct { GLenum f; const char *n; } fmts[] = { { GL_RGBA8, "RGBA8" }, { GL_RGBA16F, "RGBA16F" } };
    static const GLenum targets[] = { GL_TEXTURE_2D, GL_TEXTURE_RECTANGLE };
    for (int t = 0; t < 2; ++t) for (int f = 0; f < 2; ++f) run_case("egl-image", targets[t], fmts[f].f, fmts[f].n, A, B);
#ifdef WITH_VULKAN
    {   GLint nu = 0; glGetIntegerv(GL_NUM_DEVICE_UUIDS_EXT, &nu); GLubyte uuid[16] = { 0 }; if (nu) glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, uuid);
        int vr = vk_init(uuid); printf("vulkan init: %d\n", vr);
        if (vr == 0) { bgra_check(A, VK_FORMAT_R8G8B8A8_UNORM); bgra_check(A, VK_FORMAT_B8G8R8A8_UNORM); }
        if (vr == 0) for (int t = 0; t < 2; ++t) for (int f = 0; f < 2; ++f) run_case("vk-mem", targets[t], fmts[f].f, fmts[f].n, A, B); }
#endif
    /* canonical storage = 2D texture; B imports it as RECTANGLE (what an IOSurface binding needs) */
    for (int f = 0; f < 2; ++f) run_case2("egl-image", GL_TEXTURE_RECTANGLE, GL_TEXTURE_2D, fmts[f].f, fmts[f].n, A, B);
    /* dma-buf export of an EGLImage (presentation hand-off to another EGLDisplay) */
    {   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, A);
        GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        EGLAttrib at[] = { EGL_GL_TEXTURE_LEVEL, 0, EGL_NONE };
        EGLImage im = eglCreateImage(dpy, A, EGL_GL_TEXTURE_2D, (EGLClientBuffer)(uintptr_t)t, at);
        PFNEGLEXPORTDMABUFIMAGEQUERYMESAPROC q = (void *)eglGetProcAddress("eglExportDMABUFImageQueryMESA");
        PFNEGLEXPORTDMABUFIMAGEMESAPROC ex = (void *)eglGetProcAddress("eglExportDMABUFImageMESA");
        if (!im || !q || !ex) printf("dma-buf export: UNSUPPORTED (image=%p query=%p export=%p, EGL_MESA_image_dma_buf_export=%d)\n", (void *)im, (void *)q, (void *)ex, !!strstr(e, "EGL_MESA_image_dma_buf_export"));
        else { int fourcc = 0, np = 0; EGLuint64KHR mod = 0; EGLBoolean okq = q(dpy, im, &fourcc, &np, &mod);
            int fds[4] = { -1, -1, -1, -1 }; EGLint strides[4] = { 0 }, offs[4] = { 0 }; EGLBoolean oke = okq && ex(dpy, im, fds, strides, offs);
            printf("dma-buf export: query=%d fourcc=0x%x planes=%d modifier=0x%llx export=%d fd0=%d stride0=%d off0=%d\n", okq, fourcc, np, (unsigned long long)mod, oke, fds[0], strides[0], offs[0]); } }
    /* single share group: contexts A and Bshared */
    for (int t = 0; t < 2; ++t) for (int f = 0; f < 2; ++f) run_case("one-group", targets[t], fmts[f].f, fmts[f].n, A, Bshared);
    printf("summary: %d pass, %d fail, %d unsupported\n", passes, fails, unsupported);
    return fails ? 1 : 0;
}
