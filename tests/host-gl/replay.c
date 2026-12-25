/* Replay a stream captured with SNOWBRIDGE_GL_CAPTURE=<prefix> (file <prefix>.N) through the in-process API without a VM.
 * usage: replay <lib.so> <capture-file>
 * Prints, for every reply of >= 4096 bytes (pixel readbacks), the fraction of non-zero bytes: a black result shows up as 0. */
#include "wire.h"
int g_checks, g_fail;
int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s lib.so capture\n", argv[0]); return 2; }
    struct W w; memset(&w, 0, sizeof w);
    w.lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL); if (!w.lib) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    VIMGLGetInprocessAPI get = (VIMGLGetInprocessAPI)dlsym(w.lib, "VIMPassthroughOpenGLInprocessGetAPI");
    w.api = get(VIM_GL_INPROCESS_ABI, sizeof(struct VIMGLInprocessAPI)); w.stream = w.api->open();
    FILE *f = fopen(argv[2], "rb"); if (!f || !w.stream) { perror("open"); return 2; }
    uint32_t head[2]; unsigned long writes = 0, reads = 0, big = 0; int bad = 0;
    unsigned char *buf = malloc(1 << 26); size_t cap = 1 << 26;
    while (fread(head, 4, 2, f) == 2) {
        if (head[1] > cap) { cap = head[1]; buf = realloc(buf, cap); }
        if (head[0] == 1) {
            if (fread(buf, 1, head[1], f) != head[1]) break;
            if (w_write(&w, buf, head[1])) { fprintf(stderr, "write failed at record %lu\n", writes); bad = 1; break; }
            ++writes;
        } else {
            if (w_read(&w, buf, head[1])) { fprintf(stderr, "read failed at record %lu\n", reads); bad = 1; break; }
            ++reads;
            if (head[1] >= 4096) {
                size_t nz = 0; for (size_t i = 0; i < head[1]; ++i) nz += buf[i] != 0;
                printf("reply #%lu: %u bytes, %.1f%% non-zero\n", reads, head[1], 100.0 * nz / head[1]); ++big;
            }
        }
    }
    printf("replayed %lu writes, %lu reads (%lu large)%s\n", writes, reads, big, bad ? " - STREAM BROKE" : "");
    w.api->shutdown(w.stream); w.api->close(w.stream); return bad;
}
