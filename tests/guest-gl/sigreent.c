// Does Apple's software GL survive a signal handler that calls GL while GL is executing on the same thread?
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>
static volatile int inside, hits, hits_inside;
static GLuint tex;
static int quit_in_handler;
static void handler(int s) {
    (void)s; if (!inside) return; hits_inside++; glDeleteTextures(1, &tex); glFlush(); glFinish(); hits++;
    if (quit_in_handler) { write(1, "survived: GL calls from the handler returned; exiting in the handler\n", 68); _exit(0); }   /* ioquake3's shape */
}
int main(int argc, char **argv) {
    int gpu = argc > 1 && !strcmp(argv[1], "gpu");
    quit_in_handler = argc > 2 && !strcmp(argv[2], "quit");
    CGLPixelFormatAttribute a[] = { kCGLPFAAccelerated, 0 }, sw[] = { kCGLPFARendererID, 0x00020400, 0 };
    CGLPixelFormatObj pf; GLint n; CGLContextObj c;
    if (CGLChoosePixelFormat(gpu ? a : sw, &pf, &n) || CGLCreateContext(pf, 0, &c) || CGLSetCurrentContext(c)) return 2;
    CGLPBufferObj pb; CGLCreatePBuffer(1024, 1024, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA, 0, &pb); CGLSetPBuffer(c, pb, 0, 0, 0);
    printf("%s: %s\n", gpu ? "gpu" : "stock software", glGetString(GL_RENDERER)); fflush(stdout);
    signal(SIGALRM, handler);
    struct itimerval it = { { 0, 3000 }, { 0, 3000 } }; setitimer(ITIMER_REAL, &it, 0);
    void *px = malloc(1024 * 1024 * 4);
    alarm(0); setitimer(ITIMER_REAL, &it, 0);
    for (int i = 0; i < 400 && hits < 20; i++) {
        glClear(GL_COLOR_BUFFER_BIT);
        inside = 1; glReadPixels(0, 0, 1024, 1024, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, px); inside = 0;
    }
    struct itimerval off = { { 0, 0 }, { 0, 0 } }; setitimer(ITIMER_REAL, &off, 0);
    printf("survived: handler ran GL %d times while glReadPixels was on the stack (%d entered)\n", hits, hits_inside);
    return 0;
}
