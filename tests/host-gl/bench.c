/* rough throughput of the wire + executor (not a conformance test) */
#include "pk.h"
#include <time.h>
int g_checks, g_fail;
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec + t.tv_nsec*1e-9; }
int main(int argc, char **argv)
{
    struct W w; if (w_open(&w, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") || w_hello(&w)) return 2;
    uint32_t c = w_create(&w, 0, 24, 0, 0, 0); w_resize(&w, c, 256, 256);
    double t0 = now(); const int N = 20000;
    for (int i = 0; i < N; ++i) w_call(&w, c, DG_ERROR, 0, 0, 0, 0);
    double t1 = now(); printf("round trips (DG_ERROR): %.1f us each\n", (t1 - t0) / N * 1e6);
    t0 = now(); const int M = 200000;
    for (int i = 0; i < M; ++i) w_op(&w, c, DG_OP_color4f, A_f(1), A_f(0), A_f(0), A_f(1));
    w_call(&w, c, DG_ERROR, 0, 0, 0, 0);
    t1 = now(); printf("async scalar ops (color4f): %.2f Mops/s\n", M / (t1 - t0) / 1e6);
    uint8_t *px = malloc(256 * 256 * 4); t0 = now();
    for (int i = 0; i < 200; ++i) w_read_drawable(&w, c, 256, 256, px);
    t1 = now(); printf("256x256 drawable readback: %.1f us (%.0f MB/s)\n", (t1 - t0) / 200 * 1e6, 200 * 256 * 256 * 4 / (t1 - t0) / 1e6);
    w_close(&w); return 0;
}
