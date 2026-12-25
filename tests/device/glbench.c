// Guest: round-trip latency of synchronous GL stream ops, and full-frame readback time.  glbench [W H]
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec * 1e6 + t.tv_usec; }
static int cmp(const void *a, const void *b) { double d = *(const double *)a - *(const double *)b; return d < 0 ? -1 : d > 0; }
#define RUN(name, n, body) do { static double s[5000]; for (int i = -20; i < n; i++) { double t = now(); body; if (i >= 0) s[i] = now() - t; } \
    qsort(s, n, sizeof *s, cmp); printf("%s median %.0f us p99 %.0f us\n", name, s[n / 2], s[n * 99 / 100]); } while (0)
int main(int argc, char **argv) {
    int w = argc > 2 ? atoi(argv[1]) : 2560, h = argc > 2 ? atoi(argv[2]) : 1440;
    CGLPixelFormatAttribute a[] = { kCGLPFAAccelerated, 0 }; CGLPixelFormatObj pf; GLint n; CGLContextObj c; GLuint fb, rb;
    if (CGLChoosePixelFormat(a, &pf, &n) || CGLCreateContext(pf, 0, &c) || CGLSetCurrentContext(c)) return 1;
    glGenFramebuffersEXT(1, &fb); glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glGenRenderbuffersEXT(1, &rb); glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb); glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, w, h);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, rb); glViewport(0, 0, w, h);
    unsigned char *px = malloc((size_t)w * h * 4), one[4];
    RUN("clear+finish", 2000, (glClear(GL_COLOR_BUFFER_BIT), glFinish()));
    RUN("clear+read1px", 2000, (glClear(GL_COLOR_BUFFER_BIT), glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one)));
    RUN("clear+readframe", 200, (glClear(GL_COLOR_BUFFER_BIT), glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, px)));
    printf("size %dx%d glError 0x%x\n", w, h, glGetError());
    return 0;
}
