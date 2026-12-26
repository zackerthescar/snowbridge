/* GPU reset handling: a (faked) reset of one guest context closes that guest's stream with a clear log line and leaves other
 * streams working.  SNOWBRIDGE_TEST_FAKE_RESET=<n> makes the n-th reset poll report GUILTY (nothing is done to the GPU). */
#include "pk.h"
#include <unistd.h>
int g_checks, g_fail;
int main(int argc, char **argv)
{
    setenv("SNOWBRIDGE_TEST_FAKE_RESET", "12", 1);
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    struct W a; if (w_open(&a, lib) || w_hello(&a)) return 2;
    uint32_t ca = w_create(&a, 0, 24, 0, 0, 0); CHECK(ca != 0); CHECK(w_resize(&a, ca, 64, 48) == 0);
    int died_at = -1;
    for (int i = 0; i < 30 && died_at < 0; ++i) {
        usleep(15000);                                                    /* polls are rate limited to one per 10 ms */
        struct DGReply r = w_call(&a, ca, DG_ERROR, 0, 0, 0, 0); (void)r;
        w_op(&a, ca, DG_OP_flush, 0, 0, 0, 0);
        if (a.failed) died_at = i;
    }
    /* the stream may report failure one exchange later */
    if (died_at < 0) { struct DGReply r = w_call(&a, ca, DG_ERROR, 0, 0, 0, 0); (void)r; usleep(20000); r = w_call(&a, ca, DG_ERROR, 0, 0, 0, 0); if (a.failed) died_at = 99; }
    printf("stream A closed after reset: %s (iteration %d)\n", died_at >= 0 ? "yes" : "NO", died_at);
    CHECK(died_at >= 0);
    /* a second guest process (stream) is unaffected */
    struct W b; CHECK(!w_open(&b, lib) && !w_hello(&b));
    uint32_t cb = w_create(&b, 0, 24, 0, 0, 0); CHECK(cb != 0 && !w_resize(&b, cb, 64, 48));
    w_op(&b, cb, DG_OP_clear_color, A_f(0), A_f(1), A_f(0), A_f(1)); w_op(&b, cb, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0);
    for (int i = 0; i < 6; ++i) { usleep(15000); w_call(&b, cb, DG_ERROR, 0, 0, 0, 0); }
    uint8_t img[64 * 48 * 4]; CHECK(w_read_drawable(&b, cb, 64, 48, img) == 0);
    CHECK(!b.failed && img[1] == 255 && img[0] == 0 && img[2] == 0);
    w_close(&b); w_close(&a);
    printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail != 0;
}
