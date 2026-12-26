/* Stand-alone implementation of src/device/sb-present.h for testing the QEMU consumer without the executor or a guest
 * (SNOWBRIDGE_PRESENT_LIB=<this .so>).  NVIDIA/Mesa EGL device platform, 3 slots, 60 Hz.  Pattern, as seen on screen:
 * top-left red, top-right green, bottom-left blue, bottom-right white, black bar moving right.
 * env: SB_PRODUCER_DEVICE=<index into eglQueryDevicesEXT, default 0>, SB_PRODUCER_STOP_AFTER=<frames: then stopped()> */
#define EGL_EGLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sb-present.h"

#define W 1280
#define H 800
struct Slot { GLuint texture, fbo; int fd; EGLint stride, offset; uint64_t modifier; int fourcc; uint64_t serial; int held; int w, h; uint64_t id; };
static struct Slot slot[3];
static struct SBPresentConsumer consumer;
static pthread_t thread;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int running;
static uint64_t serial, coalesced;
static struct { uint64_t serial; void *dst; uint32_t pitch; void (*done)(void *, int); void *opaque; int pending; } request;

static EGLDisplay display;
static EGLContext context;
static uint64_t next_id = 100;
/* (re)create one slot's storage and export it; a new size is a new buffer_id */
static int make_slot(struct Slot *s, int w, int h)
{
    PFNEGLEXPORTDMABUFIMAGEQUERYMESAPROC info = (void *)eglGetProcAddress("eglExportDMABUFImageQueryMESA");
    PFNEGLEXPORTDMABUFIMAGEMESAPROC export = (void *)eglGetProcAddress("eglExportDMABUFImageMESA");
    PFNEGLCREATEIMAGEKHRPROC create = (void *)eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy = (void *)eglGetProcAddress("eglDestroyImageKHR");
    if (s->texture) { glDeleteFramebuffers(1, &s->fbo); glDeleteTextures(1, &s->texture); close(s->fd); }
    glGenTextures(1, &s->texture);
    glBindTexture(GL_TEXTURE_2D, s->texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &s->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, s->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->texture, 0);
    EGLImageKHR image = create(display, context, EGL_GL_TEXTURE_2D_KHR, (EGLClientBuffer)(uintptr_t)s->texture, NULL);
    int planes = 0;
    EGLuint64KHR modifier = 0;
    if (!image || !info(display, image, &s->fourcc, &planes, &modifier) || planes != 1 ||
        !export(display, image, &s->fd, &s->stride, &s->offset)) return ENOTSUP;
    destroy(display, image);
    s->modifier = modifier; s->w = w; s->h = h; s->id = next_id++;
    return 0;
}
static int setup(EGLDisplay *out)
{
    PFNEGLQUERYDEVICESEXTPROC query = (void *)eglGetProcAddress("eglQueryDevicesEXT");
    PFNEGLGETPLATFORMDISPLAYEXTPROC get = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDeviceEXT devices[8];
    EGLint count = 0, which = getenv("SB_PRODUCER_DEVICE") ? atoi(getenv("SB_PRODUCER_DEVICE")) : 0;
    if (!query || !get || !query(8, devices, &count) || which >= count) return ENODEV;
    display = get(EGL_PLATFORM_DEVICE_EXT, devices[which], NULL);
    if (!eglInitialize(display, NULL, NULL)) return ENOTSUP;
    eglBindAPI(EGL_OPENGL_API);
    context = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, NULL);
    if (!context || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) return ENOTSUP;
    for (int i = 0; i < 3; i++) if (make_slot(&slot[i], W, H)) return ENOTSUP;
    fprintf(stderr, "present-producer: %s fourcc %.4s modifier 0x%llx\n", eglQueryString(display, EGL_VENDOR),
            (char *)&slot[0].fourcc, (unsigned long long)slot[0].modifier);
    *out = display;
    return 0;
}
static void rect(int x, int y, int w, int h, float r, float g, float b)
{   /* y = 0 is the buffer's first row = top of the screen */
    glScissor(x, y, w, h); glClearColor(r, g, b, 0 /* guests leave junk alpha: a consumer must ignore it */); glClear(GL_COLOR_BUFFER_BIT);
}
static int setup_error = -1;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static void *run(void *unused)
{
    EGLDisplay d;
    int error = setup(&d);
    pthread_mutex_lock(&lock); setup_error = error; pthread_cond_signal(&ready); pthread_mutex_unlock(&lock);
    if (error) return unused;
    uint64_t stop_after = getenv("SB_PRODUCER_STOP_AFTER") ? strtoull(getenv("SB_PRODUCER_STOP_AFTER"), 0, 0) : 0;
    glEnable(GL_SCISSOR_TEST);
    for (uint64_t frame = 0; running; frame++) {
        pthread_mutex_lock(&lock);
        if (request.pending) {
            int i = 0; while (i < 3 && !(slot[i].held && slot[i].serial == request.serial)) i++;
            if (i < 3) {
                glBindFramebuffer(GL_FRAMEBUFFER, slot[i].fbo);
                glPixelStorei(GL_PACK_ROW_LENGTH, request.pitch / 4);
                glReadPixels(0, 0, slot[i].w, slot[i].h, GL_BGRA, GL_UNSIGNED_BYTE, request.dst);
                glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            }
            void (*done)(void *, int) = request.done; void *opaque = request.opaque; request.pending = 0;
            pthread_mutex_unlock(&lock);
            done(opaque, i < 3 && glGetError() == GL_NO_ERROR);
            pthread_mutex_lock(&lock);
        }
        int i = 0; while (i < 3 && slot[i].held) i++;
        pthread_mutex_unlock(&lock);
        if (stop_after && frame == stop_after) consumer.stopped(consumer.opaque);
        if (i < 3 && (!stop_after || frame < stop_after)) {
            struct Slot *s = &slot[i];
            /* SB_PRODUCER_RESIZE_AT=<frame>: a mode switch to 1024x768, as a guest would do */
            uint64_t resize_at = getenv("SB_PRODUCER_RESIZE_AT") ? strtoull(getenv("SB_PRODUCER_RESIZE_AT"), 0, 0) : 0;
            int w = resize_at && frame >= resize_at ? 1024 : W, h = resize_at && frame >= resize_at ? 768 : H;
            if ((s->w != w || s->h != h) && make_slot(s, w, h)) break;
            glBindFramebuffer(GL_FRAMEBUFFER, s->fbo);
            rect(0, 0, w / 2, h / 2, 1, 0, 0); rect(w / 2, 0, w / 2, h / 2, 0, 1, 0);
            rect(0, h / 2, w / 2, h / 2, 0, 0, 1); rect(w / 2, h / 2, w / 2, h / 2, 1, 1, 1);
            rect((int)(frame * 8 % (w - 16)), h / 2 - 40, 16, 80, 0, 0, 0);
            glFinish();
            pthread_mutex_lock(&lock); s->held = 1; s->serial = ++serial; pthread_mutex_unlock(&lock);
            struct SBFrame f = { .struct_size = sizeof(f), .y0_top = 1, .buffer_id = s->id, .serial = s->serial,
                .width = s->w, .height = s->h, .fourcc = s->fourcc, .num_planes = 1, .modifier = s->modifier,
                .fd = { s->fd }, .offset = { s->offset }, .stride = { s->stride }, .guest_pitch = s->w * 4 };
            consumer.present(consumer.opaque, &f);
        } else if (!stop_after || frame < stop_after) {
            coalesced++;
        }
        usleep(16667);
    }
    return unused;
}
__attribute__((visibility("default"))) int SBPresentRegister(const struct SBPresentConsumer *c)
{
    if (!c) {
        if (running) { running = 0; pthread_join(thread, NULL); }
        fprintf(stderr, "present-producer: published %llu, all slots held %llu times\n",
                (unsigned long long)serial, (unsigned long long)coalesced);
        return 0;
    }
    consumer = *c;
    running = 1;
    pthread_create(&thread, NULL, run, NULL);
    pthread_mutex_lock(&lock);
    while (setup_error < 0) pthread_cond_wait(&ready, &lock);
    pthread_mutex_unlock(&lock);
    if (setup_error) { running = 0; pthread_join(thread, NULL); }
    return setup_error;
}
__attribute__((visibility("default"))) void SBPresentRelease(uint64_t id)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; i < 3; i++) if (slot[i].held && slot[i].serial == id) slot[i].held = 0;
    pthread_mutex_unlock(&lock);
}
__attribute__((visibility("default"))) int SBPresentRead(uint64_t id, void *dst, uint32_t pitch,
                                                         void (*done)(void *, int), void *opaque)
{
    pthread_mutex_lock(&lock);
    if (request.pending) { pthread_mutex_unlock(&lock); return EBUSY; }
    request.serial = id; request.dst = dst; request.pitch = pitch; request.done = done; request.opaque = opaque;
    request.pending = 1;
    pthread_mutex_unlock(&lock);
    return 0;
}
