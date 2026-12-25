/* longwork cl|gl SECONDS finish|events|readpixels stress|none [delay]
 * One long GPU operation (tiny footprint: 64 CL work-items / an 8x8 viewport) while another thread of the SAME process
 * (shared address space: its munmap must interrupt the CPU that runs the waiting thread) mmaps, touches and unmaps,
 * and forks. Reports the wait, and the longest stall seen by the other thread. */
#include <OpenCL/opencl.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec + t.tv_usec / 1e6; }
static volatile int stop;
static volatile long unmaps, forks;
static volatile double worst;

static void *churn(void *p)
{
    (void)p; double last = now(); long i = 0;
    while (!stop) {
        size_t n = 1 << 20; char *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (m == MAP_FAILED) break;
        for (size_t k = 0; k < n; k += 4096) m[k] = 1;
        munmap(m, n); ++unmaps;
        if (++i % 16 == 0) { pid_t c = fork(); if (!c) _exit(0); if (c > 0) { waitpid(c, 0, 0); ++forks; } }
        double t = now(); if (t - last > worst) worst = t - last; last = t;
    }
    return 0;
}

#define CK(x) do { cl_int e_ = (x); if (e_) { fprintf(stderr, "CL error %d at line %d\n", e_, __LINE__); exit(2); } } while (0)
static cl_command_queue q; static cl_kernel k; static cl_mem buf;
static const char *SRC = "__kernel void spin(__global float *o, uint outer) { float x = get_global_id(0);"
    " for (uint i = 0; i < outer; ++i) for (uint j = 0; j < 100000; ++j) x = x * 1.0000001f + 1e-7f; o[get_global_id(0)] = x; }";

static void cl_setup(void)
{
    cl_platform_id p; cl_device_id d; cl_int e;
    CK(clGetPlatformIDs(1, &p, 0)); CK(clGetDeviceIDs(p, CL_DEVICE_TYPE_GPU, 1, &d, 0));
    cl_context c = clCreateContext(0, 1, &d, 0, 0, &e); CK(e); q = clCreateCommandQueue(c, d, 0, &e); CK(e);
    cl_program pr = clCreateProgramWithSource(c, 1, &SRC, 0, &e); CK(e); CK(clBuildProgram(pr, 1, &d, "", 0, 0));
    k = clCreateKernel(pr, "spin", &e); CK(e); buf = clCreateBuffer(c, CL_MEM_WRITE_ONLY, 64 * 4, 0, &e); CK(e);
    CK(clSetKernelArg(k, 0, sizeof buf, &buf));
}

static double cl_run(cl_uint outer, int events)
{
    size_t g = 64; cl_event ev; double t = now();
    CK(clSetKernelArg(k, 1, sizeof outer, &outer));
    CK(clEnqueueNDRangeKernel(q, k, 1, 0, &g, 0, 0, 0, &ev));
    if (events) { CK(clFlush(q)); CK(clWaitForEvents(1, &ev)); } else CK(clFinish(q));
    clReleaseEvent(ev); return now() - t;
}

static GLint uloop;
static void gl_setup(void)
{
    CGLPixelFormatAttribute a[] = { kCGLPFAAccelerated, 0 }; CGLPixelFormatObj pf; GLint n; CGLContextObj c; CGLPBufferObj pb;
    if (CGLChoosePixelFormat(a, &pf, &n) || CGLCreateContext(pf, 0, &c) || CGLSetCurrentContext(c) ||
        CGLCreatePBuffer(64, 64, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA, 0, &pb) || CGLSetPBuffer(c, pb, 0, 0, 0)) { fprintf(stderr, "no GL\n"); exit(2); }
    const char *fs = "uniform int outer; void main() { float x = gl_FragCoord.x; for (int i = 0; i < outer; ++i)"
        " for (int j = 0; j < 32768   /* NVIDIA caps a GLSL loop near 65535 iterations: keep the outer count below it */; ++j) x = x * 1.0000001 + 0.0000001; gl_FragColor = vec4(fract(x), 1.0, 0.0, 1.0); }";
    GLuint s = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram(); GLint ok = 0;
    glShaderSource(s, 1, &fs, 0); glCompileShader(s); glAttachShader(p, s); glLinkProgram(p); glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { fprintf(stderr, "GLSL link failed\n"); exit(2); }
    glUseProgram(p); uloop = glGetUniformLocation(p, "outer"); glViewport(0, 0, 8, 8);
}

static double gl_run(int outer, int readback)
{
    unsigned char px[8 * 8 * 4] = { 0 }; double t = now();
    glUniform1i(uloop, outer); glRectf(-1, -1, 1, 1);
    if (readback) glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, px); else glFinish();
    double d = now() - t; GLenum e = glGetError(); if (e) fprintf(stderr, "GL error 0x%x\n", e);
    return d;
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage\n"); return 2; }
    int gl = !strcmp(argv[1], "gl"), alt = !strcmp(argv[3], "events") || !strcmp(argv[3], "readpixels");
    double want = atof(argv[2]); int stress = argc > 4 && !strcmp(argv[4], "stress");
    /* delay: the host makes the wait long by itself (SNOWBRIDGE_TEST_SLOW_*_MS); do one trivial item of work and NEVER scale
     * it: a missing delay hook must show up as a short wait, not as a long draw on the host's display GPU. */
    int delayed = argc > 5 && !strcmp(argv[5], "delay");
    if (gl && !delayed && want > 1.0) { fprintf(stderr, "refusing a GL draw over 1 s: this GPU drives the host desktop\n"); return 2; }
    if (gl) gl_setup(); else cl_setup();
    unsigned outer = 1, target = 1; double d = 0;
    if (!delayed) {
        /* calibrate with short runs: grow until a run is long enough for full GPU clocks, then scale; GL stays under 1 s */
        double enough = gl ? 0.2 : 0.4;
        for (;;) { d = gl ? gl_run(outer, alt) : cl_run(outer, alt); d = gl ? gl_run(outer, alt) : cl_run(outer, alt); if (d >= enough || outer > (1u << 26)) break; outer *= 2; }
        target = (unsigned)(outer * want / d); if (!target) target = 1;
        fprintf(stderr, "calibrated: outer=%u took %.3f s -> outer=%u\n", outer, d, target);
    }
    pthread_t th; if (stress) pthread_create(&th, 0, churn, 0);
    usleep(300000); worst = 0; long u0 = unmaps;
    double took = gl ? gl_run(target, alt) : cl_run(target, alt);
    long during = unmaps - u0; double w = worst; stop = 1; if (stress) pthread_join(th, 0);
    printf("DONE %s %s want=%.1f took=%.2f s; other thread: %ld unmaps during the wait, longest stall %.2f s\n", argv[1], argv[3], want, took, during, w);
    return 0;
}
