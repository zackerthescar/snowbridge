/* CGL probe for Mac OS X 10.6/10.7 guests (32/64-bit): which renderer answers, is it accelerated, and does a
 * pbuffer-less FBO readback give correct pixels. Runs the default accelerated renderer AND Apple's software
 * renderer (kCGLRendererGenericFloatID) so the two cannot be confused.   glprobe [-e (print extensions)] */
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/CGLRenderers.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/time.h>

static double now(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec * 1e-6; }
static int fails;
static void expect(int ok, const char *what) { printf("  %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; }
static int near3(const unsigned char *p, int r, int g, int b) { return abs(p[0] - r) <= 2 && abs(p[1] - g) <= 2 && abs(p[2] - b) <= 2; }

static void list_mask(const char *what, GLuint mask)
{
    CGLRendererInfoObj ri = NULL; GLint n = 0;
    CGLError e = CGLQueryRendererInfo(mask, &ri, &n);
    printf("CGLQueryRendererInfo(%s = 0x%x): error %d, %d renderers\n", what, mask, (int)e, (int)n);
    if (e) return;
    for (GLint i = 0; i < n; ++i) {
        GLint id = 0, acc = 0, vm = 0;
        CGLDescribeRenderer(ri, i, kCGLRPRendererID, &id); CGLDescribeRenderer(ri, i, kCGLRPAccelerated, &acc);
        CGLDescribeRenderer(ri, i, kCGLRPVideoMemory, &vm);
        printf("  renderer %d: id 0x%08x accelerated=%d video memory %u MiB\n", i, id, acc, (unsigned)vm >> 20);
    }
    CGLDestroyRendererInfo(ri);
}
static void list_renderers(void)
{
    list_mask("main display", CGDisplayIDToOpenGLDisplayMask(CGMainDisplayID()));
    list_mask("display bit 0", 1);
    list_mask("all displays", 0xffffffffu);
}

static void run(const char *label, int software, int ext)
{
    CGLPixelFormatAttribute a[8]; int k = 0;
    if (software) { a[k++] = kCGLPFARendererID; a[k++] = (CGLPixelFormatAttribute)kCGLRendererGenericFloatID; }
    else a[k++] = kCGLPFAAccelerated;
    a[k++] = kCGLPFAColorSize; a[k++] = (CGLPixelFormatAttribute)24; a[k] = (CGLPixelFormatAttribute)0;
    CGLPixelFormatObj pf = NULL; CGLContextObj c = NULL; GLint npf = 0;
    printf("== %s\n", label);
    CGLError e = CGLChoosePixelFormat(a, &pf, &npf);
    if (e || !pf) { printf("  no pixel format (%d)\n", (int)e); if (!software) fails++; return; }
    e = CGLCreateContext(pf, NULL, &c);
    if (e || !c) { printf("  CGLCreateContext failed (%d)\n", (int)e); fails++; return; }
    CGLSetCurrentContext(c);
    GLint acc = -1, rid = 0; CGLDescribePixelFormat(pf, 0, kCGLPFAAccelerated, &acc); CGLDescribePixelFormat(pf, 0, kCGLPFARendererID, &rid);
    GLint gpu_v = -1, gpu_f = -1;
    CGLGetParameter(c, kCGLCPGPUVertexProcessing, &gpu_v); CGLGetParameter(c, kCGLCPGPUFragmentProcessing, &gpu_f);
    printf("  GL_VENDOR   %s\n  GL_RENDERER %s\n  GL_VERSION  %s\n  GLSL        %s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER),
           glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION));
    printf("  pixel format accelerated=%d rendererID=0x%08x GPU vertex=%d fragment=%d\n", acc, rid, gpu_v, gpu_f);
    const char *x = (const char *)glGetString(GL_EXTENSIONS);
    int nx = 0; for (const char *p = x; p && *p; ++p) nx += *p == ' ';
    printf("  %d extensions\n", nx); if (ext) printf("  %s\n", x);

    enum { W = 512, H = 512 };
    GLuint fbo, rb;
    glGenFramebuffersEXT(1, &fbo); glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glGenRenderbuffersEXT(1, &rb); glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, W, H);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, rb);
    expect(glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT, "FBO complete");
    glViewport(0, 0, W, H);
    static unsigned char px[W * H * 4];
    glClearColor(0.2f, 0.4f, 0.6f, 1); glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    expect(near3(px, 51, 102, 153) && near3(px + (W * H - 1) * 4, 51, 102, 153), "clear + readback");
    /* fixed function triangle covering the lower-left half */
    glColor3f(1, 0, 0); glBegin(GL_TRIANGLES); glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(-1, 1); glEnd();
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    expect(near3(px + (64 * W + 64) * 4, 255, 0, 0) && near3(px + (448 * W + 448) * 4, 51, 102, 153), "immediate-mode triangle");
    /* GLSL: colour from gl_FragCoord */
    const char *vs = "void main(){ gl_Position = gl_Vertex; }";
    const char *fs = "uniform float k; void main(){ gl_FragColor = vec4(gl_FragCoord.x/512.0, gl_FragCoord.y/512.0, k, 1.0); }";
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(v, 1, &vs, NULL); glShaderSource(f, 1, &fs, NULL); glCompileShader(v); glCompileShader(f);
    glAttachShader(p, v); glAttachShader(p, f); glLinkProgram(p);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok); expect(ok == 1, "GLSL program links");
    glUseProgram(p); glUniform1f(glGetUniformLocation(p, "k"), 0.5f);
    glBegin(GL_QUADS); glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(1, 1); glVertex2f(-1, 1); glEnd();
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    expect(near3(px + (100 * W + 300) * 4, (int)(300.5 / 512 * 255 + .5), (int)(100.5 / 512 * 255 + .5), 128), "GLSL fragment output");
    /* texture round trip */
    glUseProgram(0);
    static unsigned char tex[64 * 64 * 4], back[64 * 64 * 4];
    for (int i = 0; i < 64 * 64 * 4; ++i) tex[i] = (unsigned char)(i * 7 + (i >> 8));
    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    expect(!memcmp(tex, back, sizeof tex), "texture upload/download identical");
    /* speed: fragment-heavy quads, then readback */
    const char *fs2 = "uniform float k; void main(){ vec2 z = gl_FragCoord.xy/512.0; float s = k; for (int i = 0; i < 64; ++i) s = sin(s + z.x*float(i)) + z.y; gl_FragColor = vec4(fract(s), z, 1.0); }";
    glShaderSource(f, 1, &fs2, NULL); glCompileShader(f); glLinkProgram(p); glUseProgram(p);
    int frames = software ? 4 : 200;
    glFinish(); double t0 = now();
    for (int i = 0; i < frames; ++i) { glUniform1f(glGetUniformLocation(p, "k"), i * 0.01f);
        glBegin(GL_QUADS); glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(1, 1); glVertex2f(-1, 1); glEnd(); }
    glFinish(); double t1 = now();
    for (int i = 0; i < 20; ++i) glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    double t2 = now();
    printf("  shader fill %.0f Mpixel/s (64 sin() per pixel), 512x512 glReadPixels %.2f ms\n",
           (double)W * H * frames / (t1 - t0) / 1e6, (t2 - t1) / 20 * 1000);
    GLenum ge = glGetError(); printf("  glGetError 0x%x\n", ge); expect(ge == GL_NO_ERROR, "no GL errors");
    CGLSetCurrentContext(NULL); CGLDestroyContext(c); CGLDestroyPixelFormat(pf);
}

int main(int argc, char **argv)
{
    int ext = argc > 1 && !strcmp(argv[1], "-e");
    printf("glprobe: %d-bit\n", (int)sizeof(void *) * 8);
    list_renderers();
    run("accelerated (kCGLPFAAccelerated)", 0, ext);
    run("Apple software renderer (GenericFloat), for comparison", 1, 0);
    printf("RESULT %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
