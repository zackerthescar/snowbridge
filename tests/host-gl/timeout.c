/* A guest that leaves an exchange half-finished must not wedge the (vCPU) client thread for ever:
 * client-side stream waits are bounded (SNOWBRIDGE_GL_IO_TIMEOUT_MS) and the stream is then cancelled. */
#include "wire.h"
#include <time.h>
int g_checks, g_fail;
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec + t.tv_nsec*1e-9; }
int main(int argc, char **argv)
{
    setenv("SNOWBRIDGE_GL_IO_TIMEOUT_MS", "700", 1);
    setenv("SNOWBRIDGE_TEST_SLOW_FINISH_MS", "3500", 1);
    struct W w; if (w_open(&w, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") || w_hello(&w)) return 2;
    /* 0. a legitimately LONG executing command (3.5 s, 5x the timeout) must complete, never be cancelled */
    uint32_t c = w_create(&w, 0, 24, 0, 0, 0); CHECK(c != 0); CHECK(w_resize(&w, c, 64, 48) == 0);
    double t00 = now(); struct DGReply fr = w_send(&w, DG_OP_finish, c, DG_REPLY, NULL, NULL, 0, NULL); double d0 = now() - t00;
    printf("slow executing command: error=%u after %.2f s\n", fr.error, d0);
    CHECK(!w.failed && fr.error != 0xdeadbeef && d0 > 3.0 && d0 < 8.0);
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
    printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail != 0;
}
