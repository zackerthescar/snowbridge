/* rough throughput of the wire + executor (not a conformance test): numbers for the phase-2 design */
#include "pk.h"
#include <time.h>
int g_checks, g_fail;
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec + t.tv_nsec*1e-9; }
static void (*stats)(double *, double *, unsigned long *, unsigned long *);
/* guest-style batching: many async messages in one 60 KB write */
static uint8_t batch[60 * 1024]; static size_t blen;
static void bflush(struct W *w) { if (blen) { w_write(w, batch, blen); blen = 0; } }
static void bop(struct W *w, uint32_t ctx, uint32_t op, uint64_t a0, uint64_t a1)
{
    struct DGMessage m; memset(&m, 0, sizeof m); m.op = op; m.context = ctx; m.args[0] = a0; m.args[1] = a1;
    if (blen + sizeof m > sizeof batch) bflush(w);
    memcpy(batch + blen, &m, sizeof m); blen += sizeof m;
}
static void readback(struct W *w, int W_, int H_)
{
    uint32_t c = w_create(w, 0, 24, 0, 0, 0); w_resize(w, c, W_, H_);
    w_op(w, c, DG_OP_clear_color, A_f(.2f), A_f(.4f), A_f(.6f), A_f(1)); w_op(w, c, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0);
    uint8_t *px = malloc((size_t)W_ * H_ * 4); const int N = 40;
    double d0, p0; unsigned long n0, b0; stats(&p0, &d0, &n0, &b0);
    double t0 = now();
    for (int i = 0; i < N; ++i) { w_op(w, c, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0); w_read_drawable(w, c, W_, H_, px); }
    double t1 = now(); double d1, p1; unsigned long n1, b1; stats(&p1, &d1, &n1, &b1);
    printf("%dx%d readback: %.2f ms each (%.0f MB/s); GL texture->memory pull %.2f ms each of which glGetTexImage %.2f ms (%lu pulls)\n", W_, H_,
        (t1 - t0) / N * 1e3, (double)N * W_ * H_ * 4 / (t1 - t0) / 1e6, (d1 - d0) / N, (p1 - p0) / N, n1 - n0);
    free(px); w_send(w, DG_DESTROY, c, 0, NULL, NULL, 0, NULL);
}
int main(int argc, char **argv)
{
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    struct W w; if (w_open(&w, lib) || w_hello(&w)) return 2;
    void *h = dlopen(lib, RTLD_NOW); stats = dlsym(h, "SBIOSurfaceStats");
    printf("mode: %s\n", getenv("VIM_PASSTHROUGH_OPENGL_INLINE") ? "inline" : "memory-stream worker thread");
    uint32_t c = w_create(&w, 0, 24, 0, 0, 0); w_resize(&w, c, 256, 256);
    w_op(&w, c, DG_OP_viewport, 0, 0, 256, 256);
    double t0 = now(); const int N = 50000;
    for (int i = 0; i < N; ++i) w_call(&w, c, DG_ERROR, 0, 0, 0, 0);
    double t1 = now(); printf("sync round trip (DG_ERROR): %.2f us\n", (t1 - t0) / N * 1e6);
    t0 = now(); const int M = 500000;
    for (int i = 0; i < M; ++i) w_op(&w, c, (i & 1) ? DG_OP_enable : DG_OP_disable, GL_DEPTH_TEST, 0, 0, 0);
    w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now();
    printf("async state calls (enable/disable): %.2f M/s\n", M / (t1 - t0) / 1e6);
    t0 = now(); const int D = 100000;
    for (int i = 0; i < D; ++i) { w_op(&w, c, DG_OP_begin, GL_TRIANGLES, 0, 0, 0);
        w_op(&w, c, DG_OP_vertex2f, A_f(-1), A_f(-1), 0, 0); w_op(&w, c, DG_OP_vertex2f, A_f(1), A_f(-1), 0, 0);
        w_op(&w, c, DG_OP_vertex2f, A_f(0), A_f(1), 0, 0); w_op(&w, c, DG_OP_end, 0, 0, 0, 0); }
    w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now();
    printf("immediate-mode triangles (5 messages each): %.0f k tris/s\n", D / (t1 - t0) / 1e3);
    const float v[6] = { -1, -1, 1, -1, 0, 1 };
    struct DGVertexArray d = { .slot = 0, .size = 2, .type = GL_FLOAT, .pointer = 41, .bytes = sizeof v };
    t0 = now(); const int A = 100000;
    for (int i = 0; i < A; ++i) { struct pk p; pk_init(&p); p.a[0] = GL_TRIANGLES; p.a[2] = 3; p.a[8] = 1; pk_ptr(&p, 6, &d, sizeof d); pk_ptr(&p, 9, v, sizeof v); p.a[9] = 0; pk_send(&w, DG_DRAW, c, 0, &p, NULL); }
    w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now();
    printf("client-array draws (DG_DRAW, 3 vertices): %.0f k draws/s\n", A / (t1 - t0) / 1e3);
    t0 = now();
    for (int i = 0; i < M; ++i) bop(&w, c, (i & 1) ? DG_OP_enable : DG_OP_disable, GL_DEPTH_TEST, 0);
    bflush(&w); w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now();
    printf("batched (60 KB writes) state calls: %.2f M/s\n", M / (t1 - t0) / 1e6);
    t0 = now();
    for (int i = 0; i < D; ++i) { bop(&w, c, DG_OP_begin, GL_TRIANGLES, 0); bop(&w, c, DG_OP_vertex2f, A_f(-1), A_f(-1));
        { struct DGMessage m = { 0 }; (void)m; } bop(&w, c, DG_OP_vertex2f, A_f(1), A_f(-1)); bop(&w, c, DG_OP_vertex2f, A_f(0), A_f(1)); bop(&w, c, DG_OP_end, 0, 0); }
    bflush(&w); w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now();
    printf("batched immediate-mode triangles: %.0f k tris/s\n", D / (t1 - t0) / 1e3);
    { /* texture-state traffic as a game produces it: bind / parameter / sub-image upload */
        uint32_t tx[8]; for (int i = 0; i < 8; ++i) { tx[i] = w_gen1(&w, c, DG_OP_gen_textures); w_op(&w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tx[i], 0, 0);
            struct pk q; pk_init(&q); q.a[0] = GL_TEXTURE_2D; q.a[2] = GL_RGBA8; q.a[3] = 64; q.a[4] = 64; q.a[6] = GL_RGBA; q.a[7] = GL_UNSIGNED_BYTE; pk_send(&w, DG_OP_tex_image2D, c, 0, &q, NULL); }
        const int T = 300000; t0 = now();
        for (int i = 0; i < T; ++i) w_op(&w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tx[i & 7], 0, 0);
        w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now(); printf("bind_texture: %.2f M/s\n", T / (t1 - t0) / 1e6);
        t0 = now(); for (int i = 0; i < T; ++i) w_op(&w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (i & 1) ? GL_NEAREST : GL_LINEAR, 0);
        w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now(); printf("tex_parameteri: %.2f M/s\n", T / (t1 - t0) / 1e6);
        static uint8_t px[32 * 32 * 4]; const int U = 20000; t0 = now();
        for (int i = 0; i < U; ++i) { struct pk q; pk_init(&q); q.a[0] = GL_TEXTURE_2D; q.a[4] = 32; q.a[5] = 32; q.a[6] = GL_RGBA; q.a[7] = GL_UNSIGNED_BYTE; pk_ptr(&q, 8, px, sizeof px); pk_send(&w, DG_OP_tex_sub_image2D, c, 0, &q, NULL); }
        w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now(); printf("tex_sub_image2D 32x32: %.0f k/s\n", U / (t1 - t0) / 1e3);
    }
    { /* cost of zero-initialised new storage: 1024x768 RGBA8 and 256x256 textures defined without data */
        uint32_t tx = w_gen1(&w, c, DG_OP_gen_textures); w_op(&w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tx, 0, 0);
        static const int dims[][2] = { { 1024, 768 }, { 256, 256 } };
        for (int k = 0; k < 2; ++k) {
            const int R = 200; t0 = now();
            for (int i = 0; i < R; ++i) { struct pk q; pk_init(&q); q.a[0] = GL_TEXTURE_2D; q.a[2] = GL_RGBA8; q.a[3] = dims[k][0]; q.a[4] = dims[k][1]; q.a[6] = GL_RGBA; q.a[7] = GL_UNSIGNED_BYTE; pk_send(&w, DG_OP_tex_image2D, c, 0, &q, NULL); }
            w_call(&w, c, DG_ERROR, 0, 0, 0, 0); t1 = now();
            printf("glTexImage2D(NULL) %dx%d: %.1f us each\n", dims[k][0], dims[k][1], (t1 - t0) / R * 1e6);
        }
    }
    w_send(&w, DG_DESTROY, c, 0, NULL, NULL, 0, NULL);
    readback(&w, 256, 256); readback(&w, 1024, 768); readback(&w, 2560, 1440);
    w_close(&w); return 0;
}
