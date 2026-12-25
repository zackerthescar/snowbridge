/* A guest that leaves an exchange half-finished must not wedge the (vCPU) client thread for ever:
 * client-side stream waits are bounded (SNOWBRIDGE_GL_IO_TIMEOUT_MS) and the stream is then cancelled. */
#include "wire.h"
#include <time.h>
#include <pthread.h>
#include <unistd.h>
int g_checks, g_fail;
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec + t.tv_nsec*1e-9; }
int main(int argc, char **argv)
{
    setenv("SNOWBRIDGE_GL_IO_TIMEOUT_MS", "700", 1);
    setenv("SNOWBRIDGE_TEST_SLOW_FINISH_MS", "3500", 1);
    setenv("SNOWBRIDGE_TEST_SLOW_OP", "clear:1500", 1);
    struct W w; if (w_open(&w, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") || w_hello(&w)) return 2;
    /* 0. a legitimately LONG executing command (3.5 s, 5x the timeout) must complete, never be cancelled */
    uint32_t c = w_create(&w, 0, 24, 0, 0, 0); CHECK(c != 0); CHECK(w_resize(&w, c, 64, 48) == 0);
    double t00 = now(); struct DGReply fr = w_send(&w, DG_OP_finish, c, DG_REPLY, NULL, NULL, 0, NULL); double d0 = now() - t00;
    printf("slow executing command: error=%u after %.2f s\n", fr.error, d0);
    CHECK(!w.failed && fr.error != 0xdeadbeef && d0 > 3.0 && d0 < 8.0);
    /* 0b. what a guest glFinish really sends (flush_drawable_state with args[0]=1) and a drawable readback are slow too */
    { uint64_t fa[16] = { 1 }; t00 = now(); fr = w_send(&w, DG_FLUSH_DRAWABLE_STATE, c, DG_REPLY, fa, NULL, 0, NULL); d0 = now() - t00;
      printf("slow flush_drawable_state(finish): error=%u after %.2f s\n", fr.error, d0); CHECK(!w.failed && d0 > 3.0 && d0 < 8.0);
      uint8_t *img = malloc(64 * 48 * 4); t00 = now(); int rr = w_read_drawable(&w, c, 64, 48, img); d0 = now() - t00; free(img);
      printf("slow drawable readback: rc=%d after %.2f s\n", rr, d0); CHECK(rr == 0 && !w.failed && d0 > 3.0 && d0 < 8.0); }
    /* 1. half a message header, then wait for a reply that can never come */
    struct DGMessage m; memset(&m, 0, sizeof m); m.op = DG_ERROR; m.flags = DG_REPLY;
    CHECK(w_write(&w, &m, sizeof m / 2) == 0);
    char reply[64]; double t0 = now();
    ssize_t k = w.api->read(w.stream, reply, sizeof reply);
    double dt = now() - t0;
    printf("blocked read returned %zd errno=%d after %.2f s\n", k, k < 0 ? errno : 0, dt);
    CHECK(k < 0 && errno == ETIMEDOUT && dt > 0.5 && dt < 4.0);
    /* 2. the stream is dead afterwards (cancelled): further I/O fails fast instead of blocking */
    t0 = now(); k = w.api->read(w.stream, reply, sizeof reply); dt = now() - t0;
    CHECK(k <= 0 && dt < 1.0);
    w.api->shutdown(w.stream); w.api->close(w.stream);
    /* 3. a fresh stream still works */
    struct W v; CHECK(!w_open(&v, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") && !w_hello(&v));
    w_close(&v);
    /* 3b. an ordinary async command that runs long (clear delayed 1.5 s) while the guest closes the stream: close completes, nothing hangs */
    { struct W z; CHECK(!w_open(&z, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") && !w_hello(&z));
      uint32_t cz = w_create(&z, 0, 24, 0, 0, 0); CHECK(cz != 0 && !w_resize(&z, cz, 64, 48));
      w_op(&z, cz, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0); usleep(100000);                      /* executor now sleeps inside the clear */
      double tc = now(); w_close(&z); tc = now() - tc; printf("close while a command runs: %.2f s\n", tc); CHECK(tc < 5.0); }
    /* 4. SBStreamWait (optional device helper) */
    int (*sbwait)(void *, int, size_t, uint64_t) = dlsym(w.lib, "SBStreamWait"); CHECK(sbwait != NULL);
    if (sbwait) {
        struct W x; CHECK(!w_open(&x, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") && !w_hello(&x));
        uint32_t cx = w_create(&x, 0, 24, 0, 0, 0); CHECK(cx != 0 && !w_resize(&x, cx, 64, 48));
        double a = now(); int r0 = sbwait(x.stream, 0, 1, 150000000ull); double da = now() - a;       /* nothing to read: times out */
        CHECK(r0 == 0 && da > 0.1 && da < 1.0); CHECK(sbwait(x.stream, 0, 1, 0) == 0);
        CHECK(sbwait(x.stream, 1, 64, 0) == 1);                                                        /* small write fits */
        struct DGMessage mm; memset(&mm, 0, sizeof mm); mm.op = DG_OP_finish; mm.context = cx; mm.flags = DG_REPLY;
        CHECK(w_write(&x, &mm, sizeof mm) == 0);                                                      /* executor now sleeps 3.5 s inside finish */
        a = now(); int r1 = sbwait(x.stream, 0, 1, 300000000ull); da = now() - a;
        CHECK(r1 == 0 && da < 1.0);                                                                    /* executing: not ready */
        CHECK(sbwait(x.stream, 1, 1u << 20, 200000000ull) == 0);                                       /* large write would wait on the running command */
        a = now(); int r2 = sbwait(x.stream, 0, 1, 8000000000ull); da = now() - a;
        printf("SBStreamWait read after executing command: %d after %.2f s\n", r2, da);
        CHECK(r2 == 1 && da > 2.0 && da < 6.0);
        struct DGReply rep; CHECK(w_read(&x, &rep, sizeof rep) == 0);
        /* shutdown wakes a waiter */
        struct W y; CHECK(!w_open(&y, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") && !w_hello(&y));
        struct { int (*f)(void *, int, size_t, uint64_t); void *s; int r; double dt; } arg = { sbwait, y.stream, -1, 0 };
        pthread_t th; void *thr(void *p_) { typeof(arg) *q = p_; double t = now(); q->r = q->f(q->s, 0, 1, 10000000000ull); q->dt = now() - t; return NULL; }
        pthread_create(&th, NULL, thr, &arg); usleep(200000); y.api->shutdown(y.stream); pthread_join(th, NULL);
        printf("SBStreamWait woken by shutdown: %d after %.2f s\n", arg.r, arg.dt);
        CHECK(arg.r == 1 && arg.dt < 2.0);
        w_close(&y); w_close(&x);
    }
    printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail != 0;
}
