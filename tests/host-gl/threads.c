/* Several streams (guest processes) and threads at once, streams closed mid-command / shut down while busy.
 * Afterwards no executor stream and no CGL/EGL context may remain. */
#include "pk.h"
#include <pthread.h>
int g_checks, g_fail;
static const char *g_lib;
#define MODE(i) (getenv("MODE") ? atoi(getenv("MODE")) : (i) % 4)
static int (*live_contexts)(void);
static void *worker(void *arg)
{
    long id = (long)arg;
    for (int iter = 0; iter < 12; ++iter) {
        if (getenv("VERBOSE")) { fprintf(stderr, "[t%ld iter %d mode %d]\n", id, iter, MODE(iter)); }
        struct W w; if (w_open(&w, g_lib)) { __atomic_add_fetch(&g_fail, 1, __ATOMIC_RELAXED); return NULL; }
        int ok = !w_hello(&w);
        uint32_t c = ok ? w_create(&w, 0, 24, 0, 0, 0) : 0;
        if (c && !w_resize(&w, c, 32, 32)) {
            float shade = (float)((id * 31 + iter) % 256) / 255.0f;
            w_op(&w, c, DG_OP_clear_color, A_f(shade), A_f(0.5f), A_f(0.25f), A_f(1));
            w_op(&w, c, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0);
            if (MODE(iter) == 3) {                       /* abandon: begin a primitive and vanish */
                const char *ab = getenv("ABANDON"); if (!ab) ab = "vertex";
                if (strcmp(ab, "none")) w_op(&w, c, DG_OP_begin, GL_TRIANGLES, 0, 0, 0);
                if (!strcmp(ab, "vertex")) w_op(&w, c, DG_OP_vertex2f, A_f(0), A_f(0), 0, 0);
            } else if (MODE(iter) == 2) {                /* shutdown from another thread while we are inside a call */
                w.api->shutdown(w.stream);
            } else {
                uint8_t px[32 * 32 * 4];
                if (w_read_drawable(&w, c, 32, 32, px) == 0) {
                    uint8_t want = (uint8_t)(shade * 255.0f + 0.5f);
                    if (abs(px[2] - want) > 1 || abs(px[1] - 128) > 1) { fprintf(stderr, "thread %ld wrong pixel\n", id); __atomic_add_fetch(&g_fail, 1, __ATOMIC_RELAXED); }
                } else __atomic_add_fetch(&g_fail, 1, __ATOMIC_RELAXED);
                if (iter % 2) w_send(&w, DG_DESTROY, c, 0, NULL, NULL, 0, NULL);
            }
        } else if (MODE(iter) != 2) __atomic_add_fetch(&g_fail, 1, __ATOMIC_RELAXED);
        w.api->close(w.stream); w.stream = NULL;
        dlclose(w.lib);
    }
    return NULL;
}
int main(int argc, char **argv)
{
    g_lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    void *lib = dlopen(g_lib, RTLD_NOW | RTLD_GLOBAL); if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    live_contexts = dlsym(lib, "SBCGLLiveContexts");
    int nthreads = getenv("THREADS") ? atoi(getenv("THREADS")) : 8; if (nthreads > 64) nthreads = 64;
    pthread_t t[64];
    for (long i = 0; i < nthreads; ++i) pthread_create(&t[i], NULL, worker, (void *)i);
    for (int i = 0; i < nthreads; ++i) pthread_join(t[i], NULL);
    const struct VIMGLInprocessAPI *api = ((VIMGLGetInprocessAPI)dlsym(lib, "VIMPassthroughOpenGLInprocessGetAPI"))(VIM_GL_INPROCESS_ABI, sizeof *api);
    unsigned streams = api->live_count();
    for (int i = 0; i < 200 && api->live_count(); ++i) usleep(10000);
    streams = api->live_count();
    int ctxs = live_contexts ? live_contexts() : -1;
    printf("failures=%d live streams=%u live CGL contexts=%d\n", g_fail, streams, ctxs);
    CHECK(streams == 0); CHECK(ctxs == 0);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
