// Guest: queue a slow asynchronous GL command (run QEMU with SNOWBRIDGE_TEST_SLOW_OP=line_stipple:MS), flush, then give up
// the context without waiting.  closework exit|sleep|destroy
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>
static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec + t.tv_usec / 1e6; }
static double worst;
static void *churn(void *p) {
    double last = now(); (void)p;
    for (;;) {
        size_t n = 1 << 20; char *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        for (size_t k = 0; k < n; k += 4096) m[k] = 1;
        munmap(m, n);
        double t = now(); if (t - last > worst) { worst = t - last; fprintf(stderr, "stall %.2f\n", worst); } last = t;
    }
    return 0;
}
int main(int argc, char **argv) {
    CGLPixelFormatAttribute a[] = { kCGLPFAAccelerated, 0 }; CGLPixelFormatObj pf; GLint n; CGLContextObj c; pthread_t th;
    if (argc < 2 || CGLChoosePixelFormat(a, &pf, &n) || CGLCreateContext(pf, 0, &c) || CGLSetCurrentContext(c)) return 1;
    glFinish();
    pthread_create(&th, 0, churn, 0); usleep(200000); worst = 0;
    glLineStipple(1, 0xf0f0); glFlush();
    usleep(500000);
    double t = now();
    if (!strcmp(argv[1], "destroy")) {
        CGLSetCurrentContext(0); CGLDestroyContext(c);
        printf("DONE destroy returned after %.2f s, worst stall %.2f s\n", now() - t, worst);
    } else if (!strcmp(argv[1], "sleep")) { printf("queued\n"); fflush(stdout); pause(); }
    else printf("DONE exiting, worst stall %.2f s\n", worst);
    return 0;
}
