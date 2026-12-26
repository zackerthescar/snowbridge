/* GPU presentation hand-off (src/device/sb-present.h): a guest presents a sealed version through a service connection; the executor blits it on the
 * GPU into an exportable slot and calls the registered consumer with a dma-buf.  Checks: frame delivered with valid fds/geometry, pixels correct (read
 * back through SBPresentRead), no CPU copies (pull/refresh counters unchanged) when aliasing is on, slot recycling over many frames with a slow
 * consumer (coalescing, never blocks), stopped() when the service connection closes, and unregistering is clean. */
#include "pk.h"
#include <unistd.h>
#include <sys/stat.h>
#include <pthread.h>
#include "../../src/device/sb-present.h"
#include "../../third_party/vim/vendor/source/VMsvga2/vminclude/vim_gl_surface_service.h"
int g_checks, g_fail;
static void clear(struct W *w, uint32_t c, float r, float g, float b)
{ w_op(w, c, DG_OP_clear_color, A_f(r), A_f(g), A_f(b), A_f(1)); w_op(w, c, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0); }
static void setup2d(struct W *w, uint32_t c, int ww, int hh)
{ w_op(w, c, DG_OP_viewport, 0, 0, (uint64_t)ww, (uint64_t)hh); }
static struct { pthread_mutex_t m; pthread_cond_t cv; int frames, stopped; struct SBFrame last; int bad_fd; uint64_t held[8]; int nheld; } C
    = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };
static void (*p_release)(uint64_t); static int (*p_read)(uint64_t, void *, uint32_t, void (*)(void *, int), void *);
static int g_hold_release;               /* 1 = release immediately (inside present), 0 = hold up to two */
static void on_present(void *o, const struct SBFrame *f)
{
    (void)o; pthread_mutex_lock(&C.m);
    ++C.frames; C.last = *f;
    for (uint32_t i = 0; i < f->num_planes; ++i) { struct stat st; if (f->fd[i] < 0 || fstat(f->fd[i], &st)) C.bad_fd = 1; }
    if (g_hold_release) { pthread_mutex_unlock(&C.m); p_release(f->serial); pthread_mutex_lock(&C.m); }
    else { C.held[C.nheld++ % 8] = f->serial; if (C.nheld > 2) { uint64_t old = C.held[(C.nheld - 3) % 8]; pthread_mutex_unlock(&C.m); p_release(old); pthread_mutex_lock(&C.m); } }
    pthread_cond_broadcast(&C.cv); pthread_mutex_unlock(&C.m);
}
static void on_stopped(void *o) { (void)o; pthread_mutex_lock(&C.m); ++C.stopped; pthread_cond_broadcast(&C.cv); pthread_mutex_unlock(&C.m); }
static int wait_frames(int n, double secs)
{
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += (time_t)secs; t.tv_nsec += (long)((secs - (time_t)secs) * 1e9); if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&C.m); int ok = 1; while (C.frames < n && ok) ok = pthread_cond_timedwait(&C.cv, &C.m, &t) == 0; int r = C.frames >= n; pthread_mutex_unlock(&C.m); return r;
}
struct rd { pthread_mutex_t m; pthread_cond_t cv; int done, ok; };
static void on_read(void *o, int ok) { struct rd *r = o; pthread_mutex_lock(&r->m); r->done = 1; r->ok = ok; pthread_cond_broadcast(&r->cv); pthread_mutex_unlock(&r->m); }
static int service_hello(struct W *s)
{
    uint64_t a[16] = { VIM_GL_SERVICE_MAGIC, VIM_GL_SERVICE_VERSION, 0, 0x1234, 0x5678 };
    struct DGReply r = w_send(s, VIM_GL_SERVICE_HELLO, 0, DG_REPLY, a, NULL, 0, NULL); s->caps = r.result; return r.error || s->failed ? -1 : 0;
}
int main(int argc, char **argv)
{
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    struct W a; if (w_open(&a, lib) || w_hello(&a)) return 2;
    int (*reg)(const struct SBPresentConsumer *) = dlsym(a.lib, "SBPresentRegister"); p_release = dlsym(a.lib, "SBPresentRelease"); p_read = dlsym(a.lib, "SBPresentRead");
    void (*counts)(unsigned long *, unsigned long *) = dlsym(a.lib, "SBIOSurfaceCopyCounts");
    CHECK(reg && p_release && p_read && counts); if (!reg || !p_release || !p_read) return 2;
    struct SBPresentConsumer cons = { sizeof cons, NULL, on_present, on_stopped };
    int rr = reg(&cons); printf("SBPresentRegister -> %d\n", rr); CHECK(rr == 0); if (rr) { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail != 0; }
    const int W_ = 640, H_ = 400;
    uint32_t c = w_create(&a, 0, 24, 8, 0, 0); CHECK(c != 0); if (!c || w_resize(&a, c, W_, H_)) return 2;
    struct DGReply r = w_call(&a, c, DG_SURFACE_ACQUIRE, 99, 1, W_, H_); uint32_t lease = (uint32_t)r.result; CHECK(lease != 0);
    struct W s; CHECK(!w_open(&s, lib)); CHECK(!service_hello(&s)); printf("service caps 0x%llx (PRESENT bit %d)\n", (unsigned long long)s.caps, !!(s.caps & VIM_GL_SERVICE_CAP_PRESENT));
    CHECK(s.caps & VIM_GL_SERVICE_CAP_PRESENT);
    unsigned long p0, r0; counts(&p0, &r0);
    int nframes = 12; uint64_t epoch = 0; g_hold_release = 1;
    for (int i = 0; i < nframes; ++i) {
        float g = (float)(i + 1) / nframes;
        setup2d(&a, c, W_, H_); clear(&a, c, 0, g, 0);
        /* a marker in the GL bottom-left corner (screen bottom-left): 100x50 red */
        w_op(&a, c, DG_OP_scissor, 0, 0, 100, 50); w_op(&a, c, DG_OP_enable, GL_SCISSOR_TEST, 0, 0, 0); clear(&a, c, 1, 0, 0); w_op(&a, c, DG_OP_disable, GL_SCISSOR_TEST, 0, 0, 0);                 /* green ramp: frame i has green = (i+1)/12 */
        epoch = (uint64_t)i + 1;
        r = w_call(&a, c, DG_SURFACE_PUBLISH, lease, 1, 0, epoch); CHECK(!r.error);          /* flip: first buffer row = top of the screen (what the guest compositor asks for) */
        r = w_call(&a, c, DG_SURFACE_SEAL_VERSION, lease, epoch, 0, 0); CHECK(!r.error);
        uint64_t ha[16] = { 99, 1, (uint64_t)W_, (uint64_t)H_, epoch };
        r = w_send(&s, DG_SURFACE_HOLD, 0, DG_REPLY, ha, NULL, 0, NULL); uint32_t hold = (uint32_t)r.result; CHECK(!r.error && hold);
        for (int tries = 0; tries < 200; ++tries) { r = w_call(&s, 0, DG_SURFACE_PRESENT_READY, 0, 0, 0, 0); if (r.result) break; usleep(5000); }
        uint64_t pa[16] = { hold, epoch, 0, 0, 0 };
        r = w_send(&s, DG_SURFACE_HOLD_PRESENT, 0, DG_REPLY, pa, NULL, 0, NULL); CHECK(!r.error);
        w_call(&s, 0, DG_SURFACE_UNHOLD, hold, 0, 0, 0);
        if (i == 0) {
            CHECK(wait_frames(1, 5.0));
            pthread_mutex_lock(&C.m); struct SBFrame f = C.last; int badfd = C.bad_fd; pthread_mutex_unlock(&C.m);
            printf("first frame: %ux%u fourcc 0x%x planes %u modifier 0x%llx stride %u offset %u y0_top %u buffer %llu serial %llu fd0 %d\n", f.width, f.height, f.fourcc, f.num_planes,
                (unsigned long long)f.modifier, f.stride[0], f.offset[0], f.y0_top, (unsigned long long)f.buffer_id, (unsigned long long)f.serial, f.fd[0]);
            CHECK(f.struct_size == sizeof f && f.width == (uint32_t)W_ && f.height == (uint32_t)H_ && f.num_planes >= 1 && f.y0_top == 1 && f.buffer_id && f.serial && !badfd && f.stride[0] >= (uint32_t)W_ * 4);
            /* pixel check through SBPresentRead needs the frame unreleased: present the next one while holding this */
            g_hold_release = 0;
        }
    }
    CHECK(wait_frames(nframes / 2, 5.0));
    usleep(300000);
    pthread_mutex_lock(&C.m); printf("frames delivered %d of %d (coalescing allowed)\n", C.frames, nframes); int got = C.frames; pthread_mutex_unlock(&C.m);
    CHECK(got >= 3);
    unsigned long p1, r1; counts(&p1, &r1);
    int aliased = getenv("SNOWBRIDGE_GL_ALIAS") && !strcmp(getenv("SNOWBRIDGE_GL_ALIAS"), "1");
    printf("CPU copies during presentation: pulls %lu refreshes %lu (alias %s)\n", p1 - p0, r1 - r0, aliased ? "on" : "off");
    if (aliased) CHECK(p1 == p0 && r1 == r0);
    /* newest held frame: read it back and compare (green ramp: last published green = 1.0) */
    pthread_mutex_lock(&C.m); struct SBFrame last = C.last; pthread_mutex_unlock(&C.m);
    static uint8_t px[640 * 400 * 4]; struct rd rd = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0 };
    int rc = p_read(last.serial, px, 640 * 4, on_read, &rd); printf("SBPresentRead(serial %llu) -> %d\n", (unsigned long long)last.serial, rc); CHECK(rc == 0);
    if (rc == 0) { pthread_mutex_lock(&rd.m); while (!rd.done) pthread_cond_wait(&rd.cv, &rd.m); pthread_mutex_unlock(&rd.m); CHECK(rd.ok);
        const uint8_t *p = px + ((size_t)200 * 640 + 320) * 4; printf("center pixel BGRA %u,%u,%u,%u of the newest delivered frame\n", p[0], p[1], p[2], p[3]);
        CHECK(p[1] > 20 && p[0] == 0 && p[2] == 0);
        const uint8_t *bl = px + ((size_t)(H_ - 10) * 640 + 10) * 4, *tl = px + ((size_t)10 * 640 + 10) * 4;
        printf("marker: bottom-left (buffer row %d) BGRA %u,%u,%u,%u; top-left %u,%u,%u,%u\n", H_ - 10, bl[0], bl[1], bl[2], bl[3], tl[0], tl[1], tl[2], tl[3]);
        CHECK(bl[2] == 255 && bl[1] == 0 && !(tl[2] == 255 && tl[1] == 0)); }
    /* closing the guest's service connection tells the consumer */
    w_close(&s); int stopped = 0; for (int i = 0; i < 100 && !stopped; ++i) { usleep(20000); pthread_mutex_lock(&C.m); stopped = C.stopped; pthread_mutex_unlock(&C.m); }
    CHECK(stopped >= 1);
    w_send(&a, DG_DESTROY, c, 0, NULL, NULL, 0, NULL);
    CHECK(reg(NULL) == 0);                                        /* unregister: synchronous */
    int after = C.frames; usleep(100000); CHECK(C.frames == after);
    w_close(&a);
    printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail != 0;
}
