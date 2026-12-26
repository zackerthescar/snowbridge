/* SPDX-License-Identifier: GPL-2.0-or-later
 * SnowBridge presentation consumer (gl-present=on; DESIGN.md "Presentation redesign", ABI in sb-present.h).
 * The executor hands over GPU-complete frames as dma-bufs on its own thread.  A BH (BQL, never waits for the GPU):
 *  - GL display: imports the dma-buf and scans it out; the previous frame is released after the switch;
 *  - other displays (VNC, none, screendump): the newest frame is read back only when somebody asks for an update.
 * The 2D console comes back when the executor says stopped(), on reset / SVGA disable, or when the guest writes the
 * framebuffer itself after a second without frames (panic screen, console). */
#define SB_GL_CACHE 8
#define SB_GL_IDLE_NS (1000 * SCALE_MS)

struct SBGlFrame {
    uint64_t serial, buffer_id, modifier;
    uint32_t width, height, fourcc, num_planes, y0_top, offset[SB_PRESENT_MAX_PLANES], stride[SB_PRESENT_MAX_PLANES];
    int fd[SB_PRESENT_MAX_PLANES];
};
struct SBGl {
    struct vmsvga_state_s *s;
    SBPresentRegisterFn reg;
    SBPresentReleaseFn release;
    SBPresentReadFn read;
    QEMUBH *bh;
    QemuMutex lock;
    /* under lock: written by executor threads */
    struct SBGlFrame next;
    bool have_next, stop, read_done, read_ok;
    /* BQL only */
    bool active, was_enabled, reading, have_shown, dirty_armed;
    uint64_t shown, reading_serial;
    int64_t last_frame_ns, armed_ns;
    struct { uint64_t id; QemuDmaBuf *dmabuf; uint64_t used; } cache[SB_GL_CACHE];
    uint64_t clock;
    void *staging;
    uint32_t staging_width, staging_height;
    uint64_t import_ok_id;                 /* last buffer proven importable */
    bool import_failed, read_deferred;     /* import_failed: GL display that cannot use our buffers => readback */
    uint64_t frames, dropped, fallbacks;   /* statistics (QOM) */
};

#ifdef CONFIG_GBM
/* Can the EGL display QEMU draws with import this buffer (NVIDIA's block-linear modifiers import only into NVIDIA)?
 * Also the meter's eyes: with SNOWBRIDGE_PRESENT_PROBE the presented buffer is read back through this import. */
static bool sb_gl_import_probe(struct SBGl *g, const struct SBGlFrame *f)
{
    static EGLContext context = EGL_NO_CONTEXT;
    static uint8_t *pixels;
    static size_t pixels_size;
    const char *probe = getenv("SNOWBRIDGE_PRESENT_PROBE");
    if (!qemu_egl_display || f->num_planes != 1) {
        return f->num_planes == 1 ? false : true;
    }
    EGLint attributes[] = {
        EGL_WIDTH, f->width, EGL_HEIGHT, f->height, EGL_LINUX_DRM_FOURCC_EXT, f->fourcc,
        EGL_DMA_BUF_PLANE0_FD_EXT, f->fd[0], EGL_DMA_BUF_PLANE0_OFFSET_EXT, f->offset[0],
        EGL_DMA_BUF_PLANE0_PITCH_EXT, f->stride[0],
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (EGLint)(uint32_t)f->modifier,
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (EGLint)(f->modifier >> 32), EGL_NONE,
    };
    if (f->modifier == 0x00ffffffffffffffull) {   /* DRM_FORMAT_MOD_INVALID: implicit layout */
        attributes[12] = EGL_NONE;
    }
    EGLImageKHR image = eglCreateImageKHR(qemu_egl_display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attributes);
    if (image == EGL_NO_IMAGE_KHR) {
        return false;
    }
    if (probe && *probe) {
        EGLContext previous = eglGetCurrentContext();
        EGLSurface draw = eglGetCurrentSurface(EGL_DRAW), read = eglGetCurrentSurface(EGL_READ);
        if (context == EGL_NO_CONTEXT) {
            static const EGLint desktop[] = { EGL_NONE };
            eglBindAPI(EGL_OPENGL_API);
            context = eglCreateContext(qemu_egl_display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, desktop);
        }
        if (context != EGL_NO_CONTEXT && eglMakeCurrent(qemu_egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
            size_t size = (size_t)f->width * f->height * 4;
            if (size > pixels_size) {
                g_free(pixels);
                pixels = g_malloc(size);
                pixels_size = size;
            }
            GLuint texture, fbo;
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, image);
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            glReadPixels(0, 0, f->width, f->height, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
            if (glGetError() == GL_NO_ERROR && f->y0_top) {
                sb_present_probe(pixels, f->width * 4, f->width, f->height, 0, 0, f->width, f->height);
            }
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &texture);
        }
        eglMakeCurrent(qemu_egl_display, draw, read, previous);
    }
    eglDestroyImageKHR(qemu_egl_display, image);
    return true;
}
#else
static bool sb_gl_import_probe(struct SBGl *g, const struct SBGlFrame *f) { return false; }
#endif

static void sb_gl_close_fds(struct SBGlFrame *f)
{
    for (unsigned i = 0; i < f->num_planes; i++) {
        if (f->fd[i] >= 0) {
            close(f->fd[i]);
            f->fd[i] = -1;
        }
    }
}
/* executor thread */
static void sb_gl_present(void *opaque, const struct SBFrame *frame)
{
    struct SBGl *g = opaque;
    struct SBGlFrame f = {
        .serial = frame->serial, .buffer_id = frame->buffer_id, .modifier = frame->modifier,
        .width = frame->width, .height = frame->height,
        /* A screen is opaque. The guest leaves arbitrary alpha in its composited frames (the Dock turns black or
         * see-through if it is honoured): import as the X-channel twin of the format. */
        .fourcc = frame->fourcc == 0x34325241 /* AR24 */ ? 0x34325258 /* XR24 */ :
                  frame->fourcc == 0x34324241 /* AB24 */ ? 0x34324258 /* XB24 */ : frame->fourcc,
        .num_planes = frame->num_planes, .y0_top = frame->y0_top,
    };
    bool ok = frame->struct_size >= sizeof(*frame) && f.width && f.height && f.width <= 16384 && f.height <= 16384 &&
              f.num_planes >= 1 && f.num_planes <= SB_PRESENT_MAX_PLANES;
    for (unsigned i = 0; ok && i < f.num_planes; i++) {
        f.offset[i] = frame->offset[i];
        f.stride[i] = frame->stride[i];
        f.fd[i] = fcntl(frame->fd[i], F_DUPFD_CLOEXEC, 3);
        if (f.fd[i] < 0) {
            f.num_planes = i;
            ok = false;
        }
    }
    if (!ok) {
        sb_gl_close_fds(&f);
        g->release(f.serial);
        return;
    }
    qemu_mutex_lock(&g->lock);
    uint64_t replaced = 0;
    bool drop = g->have_next;
    if (drop) {
        replaced = g->next.serial;
        sb_gl_close_fds(&g->next);
        g->dropped++;
    }
    g->next = f;
    g->have_next = true;
    g->stop = false;
    qemu_mutex_unlock(&g->lock);
    if (drop) {
        g->release(replaced);
    }
    qemu_bh_schedule(g->bh);
}
static void sb_gl_stopped(void *opaque)
{
    struct SBGl *g = opaque;
    qemu_mutex_lock(&g->lock);
    g->stop = true;
    qemu_mutex_unlock(&g->lock);
    qemu_bh_schedule(g->bh);
}
static void sb_gl_read_done(void *opaque, int ok)
{
    struct SBGl *g = opaque;
    qemu_mutex_lock(&g->lock);
    g->read_done = true;
    g->read_ok = ok;
    qemu_mutex_unlock(&g->lock);
    qemu_bh_schedule(g->bh);
}
static void sb_gl_evict(struct SBGl *g, unsigned i)
{
    if (g->cache[i].dmabuf) {
        qemu_console_gl_release_dmabuf(g->s->vga.con, g->cache[i].dmabuf);
        qemu_dmabuf_close(g->cache[i].dmabuf);
        qemu_dmabuf_free(g->cache[i].dmabuf);
        g->cache[i].dmabuf = NULL;
    }
}
/* back to the 2D console: the guest framebuffer is what is shown again */
static void sb_gl_disable(struct SBGl *g)
{
    if (!g) {
        return;
    }
    qemu_mutex_lock(&g->lock);
    bool drop = g->have_next;
    uint64_t serial = g->next.serial;
    if (drop) {
        sb_gl_close_fds(&g->next);
        g->have_next = false;
    }
    qemu_mutex_unlock(&g->lock);
    if (drop) {
        g->release(serial);
    }
    if (!g->active) {
        return;
    }
    g->active = false;
    g->fallbacks++;
    if (qemu_console_has_gl(g->s->vga.con)) {
        qemu_console_gl_scanout_disable(g->s->vga.con);
    }
    for (unsigned i = 0; i < SB_GL_CACHE; i++) {
        sb_gl_evict(g, i);
    }
    if (g->have_shown) {
        g->release(g->shown);
        g->have_shown = false;
    }
    g->s->invalidated = 1;
    g->s->scanout_pitch = 0;
    /* a fresh surface: the console has none after a scanout (and std VGA needs one), and it is repainted from scratch */
    DisplaySurface *surface = vmsvga_surface(g->s);
    if (surface) {
        qemu_console_set_surface(g->s->vga.con, qemu_create_displaysurface(surface_width(surface),
                                                                          surface_height(surface)));
    }
    g->s->sb_shadow = NULL;
    g->s->vga.hw_ops->invalidate(&g->s->vga);
}
static void sb_gl_show(struct SBGl *g, struct SBGlFrame *f)
{
    QemuConsole *con = g->s->vga.con;
    unsigned i, victim = 0;
    for (i = 0; i < SB_GL_CACHE; i++) {
        if (g->cache[i].dmabuf && g->cache[i].id == f->buffer_id) {
            break;
        }
        if (!g->cache[i].dmabuf || (g->cache[victim].dmabuf && g->cache[i].used < g->cache[victim].used)) {
            victim = i;
        }
    }
    if (i == SB_GL_CACHE) {
        sb_gl_evict(g, victim);
        i = victim;
        g->cache[i].id = f->buffer_id;
        g->cache[i].dmabuf = qemu_dmabuf_new(f->width, f->height, f->offset, f->stride, 0, 0, f->width, f->height,
                                             f->fourcc, f->modifier, f->fd, f->num_planes, false,
                                             !f->y0_top /* QEMU's flag means "flip relative to a plain dma-buf" */);
        /* the dma-buf object owns the descriptors now */
    } else {
        sb_gl_close_fds(f);
    }
    g->cache[i].used = ++g->clock;
    DisplaySurface *surface = vmsvga_surface(g->s);
    if (!surface || surface_width(surface) != f->width || surface_height(surface) != f->height) {
        /* the window size, and what egl-headless reads frames into */
        qemu_console_set_surface(con, qemu_create_displaysurface(f->width, f->height));
        surface = qemu_console_surface(con);
    }
    g->s->sb_shadow = surface;
    qemu_console_gl_scanout_dmabuf(con, g->cache[i].dmabuf);
    qemu_console_gl_update(con, 0, 0, f->width, f->height);
    if (g->have_shown && g->shown != f->serial) {
        g->release(g->shown);
    }
    g->shown = f->serial;
    g->have_shown = true;
}
static int sb_gl_start_read(struct SBGl *g, const struct SBGlFrame *f, bool deferred)
{
    if (!g->read) {
        g->release(f->serial);
        return 1;
    }
    if (g->staging_width != f->width || g->staging_height != f->height) {
        g_free(g->staging);
        g->staging = g_malloc((size_t)f->width * f->height * 4);
        g->staging_width = f->width;
        g->staging_height = f->height;
    }
    g->reading = true;
    g->read_deferred = deferred;
    g->reading_serial = f->serial;
    if (g->read(f->serial, g->staging, f->width * 4, sb_gl_read_done, g)) {
        g->reading = false;
        g->release(f->serial);
        return 1;
    }
    return 0;
}
static void sb_gl_finish_read(struct SBGl *g, bool ok)
{
    QemuConsole *con = g->s->vga.con;
    g->reading = false;
    if (ok && g->active) {
        DisplaySurface *surface = vmsvga_surface(g->s);
        if (!surface || surface_width(surface) != g->staging_width || surface_height(surface) != g->staging_height ||
            surface_bits_per_pixel(surface) != 32 || !(surface->flags & QEMU_ALLOCATED_FLAG)) {
            qemu_console_set_surface(con, qemu_create_displaysurface(g->staging_width, g->staging_height));
            surface = qemu_console_surface(con);
        }
        for (uint32_t y = 0; y < g->staging_height; y++) {
            memcpy((uint8_t *)surface_data(surface) + (size_t)y * surface_stride(surface),
                   (uint8_t *)g->staging + (size_t)y * g->staging_width * 4, g->staging_width * 4);
        }
        qemu_console_update(con, 0, 0, g->staging_width, g->staging_height);
        sb_present_probe(surface_data(surface), surface_stride(surface), surface_width(surface),
                         surface_height(surface), 0, 0, g->staging_width, g->staging_height);
    }
    g->release(g->reading_serial);
    if (g->read_deferred) {
        qemu_console_hw_update_done(con);
    } else if (g->import_failed) {
        qemu_bh_schedule(g->bh);       /* a newer frame may be waiting for this read to end */
    }
}
static void sb_gl_bh(void *opaque)
{
    struct SBGl *g = opaque;
    struct SBGlFrame f;
    bool gl = qemu_console_has_gl(g->s->vga.con);
    qemu_mutex_lock(&g->lock);
    bool stop = g->stop, done = g->read_done, ok = g->read_ok, have = g->have_next;
    g->stop = g->read_done = false;
    bool take = have && gl && !stop && !qemu_console_is_gl_blocked(g->s->vga.con) && !(g->import_failed && g->reading);
    if (take) {
        f = g->next;
        g->have_next = false;
    }
    qemu_mutex_unlock(&g->lock);
    if (done) {
        sb_gl_finish_read(g, ok);
    }
    if (stop) {
        sb_gl_disable(g);
        return;
    }
    if (have) {
        g->active = true;
        g->dirty_armed = false;
        g->last_frame_ns = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
        g->frames++;
    }
    if (take) {
        if (!g->import_failed && (f.buffer_id != g->import_ok_id || getenv("SNOWBRIDGE_PRESENT_PROBE"))) {
            if (sb_gl_import_probe(g, &f)) {
                g->import_ok_id = f.buffer_id;
            } else {
                g->import_failed = true;
                warn_report("gl-present: this display cannot import the executor's buffers (modifier 0x%" PRIx64
                            "); reading frames back instead", f.modifier);
            }
        }
        if (g->import_failed) {
            sb_gl_close_fds(&f);
            sb_gl_start_read(g, &f, false);
        } else {
            sb_gl_show(g, &f);
        }
    }
}
/* From gfx_update.  -1: not presenting, do the 2D update.  0: deferred, hw_update_done follows.  1: up to date. */
static int sb_gl_update_display(struct SBGl *g)
{
    if (!g) {
        return -1;
    }
    struct vmsvga_state_s *s = g->s;
    bool enabled = s->enable && s->config;
    if (g->was_enabled && !enabled) {
        sb_gl_disable(g);
    }
    g->was_enabled = enabled;
    if (!g->active) {
        return -1;
    }
    if (enabled && qemu_clock_get_ns(QEMU_CLOCK_REALTIME) - g->last_frame_ns > SB_GL_IDLE_NS) {
        /* Idle presentation: is the guest drawing into the framebuffer itself? */
        uint64_t length = (uint64_t)vmsvga_framebuffer_pitch(s) * s->new_height;
        DirtyBitmapSnapshot *snap = memory_region_snapshot_and_clear_dirty(&s->vga.vram, 0, length, DIRTY_MEMORY_VGA);
        bool dirty = memory_region_snapshot_get_dirty(&s->vga.vram, snap, 0, length);
        g_free(snap);
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
        if (g->dirty_armed && dirty && now - g->armed_ns > 100 * SCALE_MS) {
            sb_gl_disable(g);
            return -1;
        }
        if (!g->dirty_armed) {
            g->dirty_armed = true;
            g->armed_ns = now;
        }
    }
    if (enabled) {
        vmsvga_fifo_run(s, true);          /* guest commands keep completing; their rectangles are not published */
        s->redraw_fifo_last = 0;
    }
    if (qemu_console_has_gl(s->vga.con)) {
        qemu_bh_schedule(g->bh);           /* a frame held back while the display was blocked */
        return 1;
    }
    if (g->reading) {
        return 0;
    }
    struct SBGlFrame f;
    qemu_mutex_lock(&g->lock);
    bool have = g->have_next;
    if (have) {
        f = g->next;
        g->have_next = false;
    }
    qemu_mutex_unlock(&g->lock);
    if (!have) {
        return 1;
    }
    sb_gl_close_fds(&f);
    return sb_gl_start_read(g, &f, true);
}
static bool sb_gl_presenting(struct SBGl *g)
{
    return g && g->active;
}
/* QEMU does not unrealize devices when it quits, and GPU drivers tear themselves down with atexit handlers installed
 * when the producer initialised them.  Ours is installed afterwards, so it runs first and stops the producer's thread.
 * (A QEMU exit notifier runs too late: the producer is then inside a half-destroyed driver.) */
static struct SBGl *sb_gl_at_exit;
static void sb_gl_exit(void)
{
    if (sb_gl_at_exit) {
        sb_gl_at_exit->reg(NULL);
        sb_gl_at_exit = NULL;
    }
}
static struct SBGl *sb_gl_register(struct vmsvga_state_s *s, void *library)
{
#if defined(VIM_GL_INPROCESS)
    /* test hook: a stand-alone producer instead of the executor (tests/device/present-producer.c) */
    const char *override = getenv("SNOWBRIDGE_PRESENT_LIB");
    if (override) {
        library = dlopen(override, RTLD_NOW | RTLD_LOCAL);
    }
    SBPresentRegisterFn reg = library ? (SBPresentRegisterFn)dlsym(library, "SBPresentRegister") : NULL;
    SBPresentReleaseFn release = library ? (SBPresentReleaseFn)dlsym(library, "SBPresentRelease") : NULL;
    if (!reg || !release) {
        warn_report("gl-present: the executor has no SBPresentRegister; using the framebuffer path");
        return NULL;
    }
    struct SBGl *g = g_new0(struct SBGl, 1);
    g->s = s;
    g->reg = reg;
    g->release = release;
    g->read = (SBPresentReadFn)dlsym(library, "SBPresentRead");
    qemu_mutex_init(&g->lock);
    g->bh = qemu_bh_new(sb_gl_bh, g);
    struct SBPresentConsumer consumer = {
        .struct_size = sizeof(consumer), .opaque = g, .present = sb_gl_present, .stopped = sb_gl_stopped,
    };
    int error = reg(&consumer);
    if (error) {
        warn_report("gl-present: not available: %s; using the framebuffer path", strerror(error));
        qemu_bh_delete(g->bh);
        qemu_mutex_destroy(&g->lock);
        g_free(g);
        return NULL;
    }
    SBPresentSetMirrorFn mirror = (SBPresentSetMirrorFn)dlsym(library, "SBPresentSetMirror");
    if (mirror) {
        mirror(0);
    }
    sb_gl_at_exit = g;
    atexit(sb_gl_exit);
    return g;
#else
    return NULL;
#endif
}
