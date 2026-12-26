/* glTestObjectAPPLE bookkeeping: abandoned names must never exhaust anything, a reused name must not be answered by an old fence, deletes and
 * group teardown drop entries, and a new name always reaches TRUE.  SNOWBRIDGE_TEST_OBJECT_PENDING makes each NEW fence answer FALSE once. */
#include "pk.h"
#include <unistd.h>
#include <time.h>
#include <pthread.h>
int g_checks, g_fail;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static int test_obj(struct W *w, uint32_t c, uint32_t name) { struct DGReply r = w_call(w, c, DG_OP_test_object_APPLE, GL_TEXTURE, name, 0, 0); CHECK(!r.error); return (int)(r.result & 0xff); }
struct slowp { struct W *w; uint32_t c; int result; double secs; };
static void *slow_poll(void *q) { struct slowp *p = q; double t = now(); p->result = test_obj(p->w, p->c, 7777); p->secs = now() - t; return NULL; }
int main(int argc, char **argv)
{
    setenv("SNOWBRIDGE_TEST_OBJECT_PENDING", "1", 1);
    setenv("SNOWBRIDGE_TEST_OBJECT_STUCK_NAME", "7777", 1); setenv("SNOWBRIDGE_TEST_OBJECT_CAP_MS", "2500", 1); setenv("SNOWBRIDGE_TEST_OBJECT_FINISH_MS", "1500", 1);
    struct W w; if (w_open(&w, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") || w_hello(&w)) return 2;
    void (*stats)(unsigned *, unsigned long *, unsigned long *, unsigned long *) = dlsym(w.lib, "SBTestObjectStats"); CHECK(stats != NULL); if (!stats) return 1;
    unsigned n = 0; unsigned long rearms = 0, reaped = 0, forced = 0;
    uint32_t c[3]; for (int i = 0; i < 3; ++i) { c[i] = w_create(&w, 0, 24, 8, 0, 0); CHECK(c[i] != 0); CHECK(w_resize(&w, c[i], 16, 16) == 0); }
    /* 40 names polled once and abandoned, across 3 share groups (the old 16-slot table was full after 16) */
    for (int i = 0; i < 40; ++i) CHECK(test_obj(&w, c[i % 3], 1000 + i) == 0);
    stats(&n, &rearms, &reaped, &forced); CHECK(n == 40);
    /* a new name still converges */
    CHECK(test_obj(&w, c[0], 5000) == 0);
    double t0 = now(); int done = 0; while (!done && now() - t0 < 1.0) { done = test_obj(&w, c[0], 5000); if (!done) usleep(2000); }
    CHECK(done); stats(&n, &rearms, &reaped, &forced); CHECK(n == 40 && forced == 0);
    /* an abandoned name reused after new work: its old fence must be replaced, and polling still converges */
    w_op(&w, c[0], DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0); usleep(200000);
    unsigned long r0 = rearms; done = test_obj(&w, c[0], 1000); stats(&n, &rearms, &reaped, &forced); CHECK(rearms == r0 + 1);
    t0 = now(); while (!done && now() - t0 < 1.0) done = test_obj(&w, c[0], 1000); CHECK(done);
    /* deleting the texture drops its entry */
    stats(&n, &rearms, &reaped, &forced); unsigned before = n;
    { struct pk p; pk_init(&p); p.a[0] = 1; uint32_t id = 1001; pk_ptr(&p, 1, &id, 4); pk_send(&w, DG_OP_delete_textures, c[1], 0, &p, NULL); }
    w_call(&w, c[1], DG_ERROR, 0, 0, 0, 0); stats(&n, &rearms, &reaped, &forced); CHECK(n == before - 1);
    /* signaled entries nobody asked about for 2 s are reaped when a group needs a new one */
    usleep(2100000); CHECK(test_obj(&w, c[2], 6000) == 0); stats(&n, &rearms, &reaped, &forced); CHECK(reaped >= 10);
    /* stream A's fence never signals: after the cap it falls back to a (here 1.5 s long) glFinish - stream B's polls must not wait for it */
    { struct W a2, b2; CHECK(!w_open(&a2, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") && !w_hello(&a2)); CHECK(!w_open(&b2, argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so") && !w_hello(&b2));
      uint32_t ca = w_create(&a2, 0, 24, 8, 0, 0), cb = w_create(&b2, 0, 24, 8, 0, 0); CHECK(ca && cb); w_resize(&a2, ca, 16, 16); w_resize(&b2, cb, 16, 16);
      CHECK(test_obj(&a2, ca, 7777) == 0); usleep(2600000);                          /* older than the cap */
      struct slowp p = { &a2, ca, 0, 0 }; pthread_t th; pthread_create(&th, NULL, slow_poll, &p); usleep(100000);      /* A is now inside the slow finish */
      double worst = 0, until = now() + 1.0; int k = 0;
      while (now() < until) { double t1 = now(); test_obj(&b2, cb, 8000 + (k++ % 8)); double d = now() - t1; if (d > worst) worst = d; usleep(2000); }
      pthread_join(th, NULL); printf("A's capped poll took %.2f s (returned %d); B's worst poll meanwhile %.1f ms over %d polls\n", p.secs, p.result, worst * 1e3, k);
      CHECK(p.result == 1 && p.secs > 1.3); CHECK(worst < 0.05);
      w_send(&a2, DG_DESTROY, ca, 0, NULL, NULL, 0, NULL); w_send(&b2, DG_DESTROY, cb, 0, NULL, NULL, 0, NULL); w_call(&a2, 0, DG_ERROR, 0, 0, 0, 0); w_call(&b2, 0, DG_ERROR, 0, 0, 0, 0); }
    for (int i = 0; i < 3; ++i) w_send(&w, DG_DESTROY, c[i], 0, NULL, NULL, 0, NULL);
    w_call(&w, 0, DG_ERROR, 0, 0, 0, 0); stats(&n, &rearms, &reaped, &forced); printf("after teardown: %u entries, rearms %lu reaped %lu forced %lu\n", n, rearms, reaped, forced); CHECK(n == 0);
    w_close(&w);
    printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail != 0;
}
