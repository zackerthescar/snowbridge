/* HELLO + context + clear + drawable readback through the real wire. */
#include "wire.h"
int g_checks, g_fail;
int main(int argc, char **argv)
{
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    struct W w;
    if (w_open(&w, lib)) { fprintf(stderr, "cannot open executor\n"); return 2; }
    CHECK(w_hello(&w) == 0);
    printf("caps=0x%llx features=0x%llx features2=0x%llx features3=0x%llx\n", (unsigned long long)w.caps,
        (unsigned long long)w.features, (unsigned long long)w.features2, (unsigned long long)w.features3);
    uint32_t c = w_create(&w, 0, 24, 8, 0, 0);
    CHECK(c != 0);
    if (!c) { w_close(&w); return 1; }
    CHECK(w_resize(&w, c, 64, 48) == 0);
    w_op(&w, c, DG_OP_clear_color, A_f(1.0f), A_f(0.5f), A_f(0.0f), A_f(1.0f));
    w_op(&w, c, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0);
    struct DGReply e = w_call(&w, c, DG_ERROR, 0, 0, 0, 0);
    CHECK(e.result == 0);
    uint8_t *px = malloc(64 * 48 * 4);
    CHECK(w_read_drawable(&w, c, 64, 48, px) == 0);
    /* BGRA order */
    printf("pixel0 = B%u G%u R%u A%u\n", px[0], px[1], px[2], px[3]);
    CHECK(px[2] == 255 && abs(px[1] - 128) <= 1 && px[0] == 0 && px[3] == 255);
    free(px);
    w_close(&w);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
