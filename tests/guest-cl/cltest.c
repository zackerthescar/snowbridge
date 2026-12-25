/* Guest OpenCL test for Mac OS X 10.6/10.7 (32- and 64-bit). Built against the 10.6 SDK headers, i.e. it
 * is an ordinary OpenCL 1.0 application. Exit status 0 = all checks passed.
 *   cltest            list devices, test the first GPU device (fails if there is none)
 *   cltest -a         also test every other device
 *   cltest -q         one line per check only
 *   cltest -g         also a CGL share-group context (cl_APPLE_gl_sharing) on the GPU
 *   cltest -b         also 300 MiB buffer round trips on the GPU (prints bandwidth)
 * Prints "PASS"/"FAIL" per check and a final "RESULT" line. */
#include <OpenCL/opencl.h>
#include <OpenCL/cl_gl_ext.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/time.h>

static int g_fail, g_pass, g_quiet;
#define CHECK(c, ...) do { if (c) { g_pass++; if (!g_quiet) { printf("PASS "); printf(__VA_ARGS__); printf("\n"); } } else { g_fail++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static double now(void) { struct timeval tv; gettimeofday(&tv, NULL); return tv.tv_sec + tv.tv_usec * 1e-6; }

static const char *SRC =
    "__kernel void vadd(__global const float *a, __global const float *b, __global float *c, unsigned int n)\n"
    "{ size_t i = get_global_id(0); if (i < n) c[i] = a[i] + b[i]; }\n"
    "__kernel void sat(__global float *d, float k, unsigned int n)\n"
    "{ size_t i = get_global_id(0); if (i < n) d[i] = sqrt(d[i]) * k; }\n"
    "__constant sampler_t smp = CLK_NORMALIZED_COORDS_FALSE | CLK_ADDRESS_CLAMP_TO_EDGE | CLK_FILTER_NEAREST;\n"
    "__kernel void invert(__read_only image2d_t src, __write_only image2d_t dst)\n"
    "{ int2 p = (int2)(get_global_id(0), get_global_id(1)); float4 v = read_imagef(src, smp, p);\n"
    "  write_imagef(dst, p, (float4)(1.0f - v.x, 1.0f - v.y, 1.0f - v.z, v.w)); }\n"
    "__kernel void reduce(__global const float *in, __global float *out, __local float *tmp)\n"
    "{ size_t l = get_local_id(0); tmp[l] = in[get_global_id(0)]; barrier(CLK_LOCAL_MEM_FENCE);\n"
    "  for (size_t s = get_local_size(0) / 2; s > 0; s >>= 1) { if (l < s) tmp[l] += tmp[l + s]; barrier(CLK_LOCAL_MEM_FENCE); }\n"
    "  if (l == 0) out[get_group_id(0)] = tmp[0]; }\n";

static char *dstr(cl_device_id d, cl_device_info p)
{
    size_t n = 0; clGetDeviceInfo(d, p, 0, NULL, &n);
    char *s = calloc(1, n + 1); clGetDeviceInfo(d, p, n, s, NULL); return s;
}

static void test_device(cl_device_id dev, int idx)
{
    cl_int err;
    char *name = dstr(dev, CL_DEVICE_NAME);
    printf("== testing device %d: %s (%d-bit process)\n", idx, name, (int)(sizeof(void *) * 8));
    free(name);
    cl_context ctx = clCreateContext(NULL, 1, &dev, NULL, NULL, &err);
    CHECK(ctx && err == CL_SUCCESS, "clCreateContext (%d)", err);
    if (!ctx) return;
    cl_command_queue q = clCreateCommandQueue(ctx, dev, 0, &err);
    CHECK(q && err == CL_SUCCESS, "clCreateCommandQueue (%d)", err);
    if (!q) { clReleaseContext(ctx); return; }

    /* vector add */
    enum { N = 1 << 20 };
    float *a = malloc(N * 4), *b = malloc(N * 4), *c = malloc(N * 4);
    for (int i = 0; i < N; ++i) { a[i] = (float)i; b[i] = (float)(N - i); c[i] = -1.f; }
    cl_program prog = clCreateProgramWithSource(ctx, 1, &SRC, NULL, &err);
    CHECK(prog && err == CL_SUCCESS, "clCreateProgramWithSource (%d)", err);
    err = clBuildProgram(prog, 1, &dev, NULL, NULL, NULL);
    if (err != CL_SUCCESS) {
        size_t n = 0; clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, 0, NULL, &n);
        char *log = calloc(1, n + 1); clGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, n, log, NULL);
        printf("build log: %s\n", log); free(log);
    }
    CHECK(err == CL_SUCCESS, "clBuildProgram (%d)", err);
    if (err != CL_SUCCESS) goto out;
    cl_kernel k = clCreateKernel(prog, "vadd", &err);
    CHECK(k && err == CL_SUCCESS, "clCreateKernel vadd (%d)", err);
    cl_mem ba = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, N * 4, a, &err);
    CHECK(err == CL_SUCCESS, "clCreateBuffer COPY_HOST_PTR (%d)", err);
    cl_mem bb = clCreateBuffer(ctx, CL_MEM_READ_ONLY, N * 4, NULL, &err);
    cl_mem bc = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, N * 4, NULL, &err);
    CHECK(err == CL_SUCCESS, "clCreateBuffer (%d)", err);
    err = clEnqueueWriteBuffer(q, bb, CL_TRUE, 0, N * 4, b, 0, NULL, NULL);
    CHECK(err == CL_SUCCESS, "clEnqueueWriteBuffer 4 MiB (%d)", err);
    cl_uint n = N;
    err = clSetKernelArg(k, 0, sizeof(cl_mem), &ba); err |= clSetKernelArg(k, 1, sizeof(cl_mem), &bb);
    err |= clSetKernelArg(k, 2, sizeof(cl_mem), &bc); err |= clSetKernelArg(k, 3, sizeof(cl_uint), &n);
    CHECK(err == CL_SUCCESS, "clSetKernelArg x4 (%d)", err);
    size_t wg = 0; clGetKernelWorkGroupInfo(k, dev, CL_KERNEL_WORK_GROUP_SIZE, sizeof(wg), &wg, NULL);
    CHECK(wg >= 1, "CL_KERNEL_WORK_GROUP_SIZE = %lu", (unsigned long)wg);
    size_t global = N, local = wg > 64 ? 64 : wg;
    cl_event ev;
    double t0 = now();
    err = clEnqueueNDRangeKernel(q, k, 1, NULL, &global, &local, 0, NULL, &ev);
    CHECK(err == CL_SUCCESS, "clEnqueueNDRangeKernel (%d)", err);
    err = clWaitForEvents(1, &ev);
    CHECK(err == CL_SUCCESS, "clWaitForEvents (%d)", err);
    cl_int st = 0; clGetEventInfo(ev, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(st), &st, NULL);
    CHECK(st == CL_COMPLETE, "event complete (%d)", st);
    err = clEnqueueReadBuffer(q, bc, CL_TRUE, 0, N * 4, c, 0, NULL, NULL);
    double t1 = now();
    CHECK(err == CL_SUCCESS, "clEnqueueReadBuffer 4 MiB (%d)", err);
    int bad = 0; for (int i = 0; i < N; ++i) if (c[i] != (float)N) { if (bad++ < 3) printf("  c[%d] = %g\n", i, c[i]); }
    CHECK(bad == 0, "vector add of %d floats, %d wrong (%.1f ms round trip)", N, bad, (t1 - t0) * 1e3);

    /* in-place math kernel + read-back of a sub range */
    cl_kernel k2 = clCreateKernel(prog, "sat", &err);
    cl_float kf = 2.0f;
    clSetKernelArg(k2, 0, sizeof(cl_mem), &bc); clSetKernelArg(k2, 1, sizeof(cl_float), &kf); clSetKernelArg(k2, 2, sizeof(cl_uint), &n);
    err = clEnqueueNDRangeKernel(q, k2, 1, NULL, &global, &local, 0, NULL, NULL);
    CHECK(err == CL_SUCCESS, "second kernel (%d)", err);
    float part[16];
    err = clEnqueueReadBuffer(q, bc, CL_TRUE, 1000 * 4, sizeof(part), part, 0, NULL, NULL);
    CHECK(err == CL_SUCCESS && fabsf(part[0] - 2.0f * sqrtf((float)N)) < 1e-3f, "sub-range read after in-place kernel (%d, %g)", err, part[0]);

    /* local memory reduction */
    cl_kernel k3 = clCreateKernel(prog, "reduce", &err);
    CHECK(err == CL_SUCCESS, "clCreateKernel reduce (%d)", err);
    {
        enum { M = 4096 };
        size_t kwg = 1; clGetKernelWorkGroupInfo(k3, dev, CL_KERNEL_WORK_GROUP_SIZE, sizeof(kwg), &kwg, NULL);
        size_t WG = 64; while (WG > kwg) WG >>= 1;
        float *in = malloc(M * 4), outv[M];
        for (int i = 0; i < M; ++i) in[i] = 1.0f;
        cl_mem mi = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, M * 4, in, &err);
        cl_mem mo = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, M * 4 / WG, NULL, &err);
        clSetKernelArg(k3, 0, sizeof(cl_mem), &mi); clSetKernelArg(k3, 1, sizeof(cl_mem), &mo);
        clSetKernelArg(k3, 2, WG * sizeof(float), NULL);
        size_t g = M, l = WG;
        err = clEnqueueNDRangeKernel(q, k3, 1, NULL, &g, &l, 0, NULL, NULL);
        CHECK(err == CL_SUCCESS, "reduce NDRange with __local arg (%d)", err);
        clEnqueueReadBuffer(q, mo, CL_TRUE, 0, M * 4 / WG, outv, 0, NULL, NULL);
        int rb = 0; for (size_t i = 0; i < M / WG; ++i) rb += outv[i] != (float)WG;
        CHECK(rb == 0, "work-group reduction (wg %lu): %d of %lu groups wrong", (unsigned long)WG, rb, (unsigned long)(M / WG));
        clReleaseMemObject(mi); clReleaseMemObject(mo); free(in);
    }

    /* image */
    {
        cl_image_format fmt = { CL_RGBA, CL_UNORM_INT8 };
        enum { W = 32, H = 16 };
        unsigned char px[W * H * 4], res[W * H * 4];
        for (int i = 0; i < W * H; ++i) { px[4*i] = (unsigned char)(i & 255); px[4*i+1] = 255 - (i & 255); px[4*i+2] = 0; px[4*i+3] = 255; }
        cl_mem src = clCreateImage2D(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, &fmt, W, H, 0, px, &err);
        CHECK(err == CL_SUCCESS && src, "clCreateImage2D COPY_HOST_PTR (%d)", err);
        cl_mem dst = clCreateImage2D(ctx, CL_MEM_WRITE_ONLY, &fmt, W, H, 0, NULL, &err);
        CHECK(err == CL_SUCCESS && dst, "clCreateImage2D (%d)", err);
        cl_kernel ki = clCreateKernel(prog, "invert", &err);
        CHECK(err == CL_SUCCESS, "clCreateKernel invert (%d)", err);
        clSetKernelArg(ki, 0, sizeof(cl_mem), &src); clSetKernelArg(ki, 1, sizeof(cl_mem), &dst);
        size_t g2[2] = { W, H };
        err = clEnqueueNDRangeKernel(q, ki, 2, NULL, g2, NULL, 0, NULL, NULL);
        CHECK(err == CL_SUCCESS, "2D NDRange on images (%d)", err);
        size_t org[3] = { 0, 0, 0 }, reg[3] = { W, H, 1 };
        err = clEnqueueReadImage(q, dst, CL_TRUE, org, reg, 0, 0, res, 0, NULL, NULL);
        CHECK(err == CL_SUCCESS, "clEnqueueReadImage (%d)", err);
        int ib = 0; for (int i = 0; i < W * H; ++i) {
            if (abs((int)res[4*i] - (255 - px[4*i])) > 1 || abs((int)res[4*i+1] - (255 - px[4*i+1])) > 1 || abs((int)res[4*i+2] - 255) > 1 || res[4*i+3] != 255) ib++; }
        CHECK(ib == 0, "image invert: %d of %d pixels wrong", ib, W * H);
        size_t w = 0, h = 0; clGetImageInfo(src, CL_IMAGE_WIDTH, sizeof(w), &w, NULL); clGetImageInfo(src, CL_IMAGE_HEIGHT, sizeof(h), &h, NULL);
        CHECK(w == W && h == H, "clGetImageInfo size_t results %lux%lu", (unsigned long)w, (unsigned long)h);
        clReleaseKernel(ki); clReleaseMemObject(src); clReleaseMemObject(dst);
    }

    /* errors must come back as errors */
    err = clEnqueueReadBuffer(q, bc, CL_TRUE, N * 4 - 8, 64, part, 0, NULL, NULL);
    CHECK(err == CL_INVALID_VALUE, "out-of-range read -> CL_INVALID_VALUE (%d)", err);
    { cl_program bp = clCreateProgramWithSource(ctx, 1, (const char *[]){ "__kernel void x( { }" }, NULL, &err);
      err = clBuildProgram(bp, 1, &dev, NULL, NULL, NULL);
      CHECK(err == CL_BUILD_PROGRAM_FAILURE, "bad source -> CL_BUILD_PROGRAM_FAILURE (%d)", err);
      size_t n2 = 0; clGetProgramBuildInfo(bp, dev, CL_PROGRAM_BUILD_LOG, 0, NULL, &n2);
      CHECK(n2 > 1, "build log is not empty (%lu bytes)", (unsigned long)n2);
      clReleaseProgram(bp); }
    clReleaseKernel(k); clReleaseKernel(k2); clReleaseKernel(k3);
    clReleaseMemObject(ba); clReleaseMemObject(bb); clReleaseMemObject(bc); clReleaseEvent(ev);
    clFinish(q);
out:
    clReleaseProgram(prog); clReleaseCommandQueue(q); clReleaseContext(ctx);
    free(a); free(b); free(c);
}

/* Buffers larger than one wire request (the framework splits them): 300 MiB round trips with verification. */
static void test_big(cl_device_id dev)
{
    cl_int err;
    const size_t N = (size_t)300 << 18, bytes = N * 4; /* 300 MiB of uints */
    cl_context ctx = clCreateContext(NULL, 1, &dev, NULL, NULL, &err);
    cl_command_queue q = clCreateCommandQueue(ctx, dev, 0, &err);
    cl_uint *h = malloc(bytes);
    CHECK(h != NULL, "host malloc 300 MiB");
    if (!h) return;
    for (size_t i = 0; i < N; ++i) h[i] = (cl_uint)(i * 2654435761u);
    double t0 = now();
    cl_mem b = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR, bytes, h, &err);
    double t1 = now();
    CHECK(err == CL_SUCCESS && b, "clCreateBuffer 300 MiB COPY_HOST_PTR (%d), %.0f MiB/s", err, 300 / (t1 - t0));
    if (!b) goto out;
    const char *src = "__kernel void inc(__global unsigned int *p) { p[get_global_id(0)] += 1u; }";
    cl_program prog = clCreateProgramWithSource(ctx, 1, &src, NULL, &err);
    clBuildProgram(prog, 1, &dev, NULL, NULL, NULL);
    cl_kernel k = clCreateKernel(prog, "inc", &err);
    clSetKernelArg(k, 0, sizeof(cl_mem), &b);
    size_t g = N;
    err = clEnqueueNDRangeKernel(q, k, 1, NULL, &g, NULL, 0, NULL, NULL);
    CHECK(err == CL_SUCCESS, "kernel over %lu items (%d)", (unsigned long)N, err);
    memset(h, 0, bytes);
    t0 = now();
    err = clEnqueueReadBuffer(q, b, CL_TRUE, 0, bytes, h, 0, NULL, NULL);
    t1 = now();
    size_t bad = 0; for (size_t i = 0; i < N; ++i) bad += h[i] != (cl_uint)(i * 2654435761u) + 1u;
    CHECK(err == CL_SUCCESS && bad == 0, "read 300 MiB (%d), %lu wrong, %.0f MiB/s", err, (unsigned long)bad, 300 / (t1 - t0));
    for (size_t i = 0; i < N; ++i) h[i] = (cl_uint)~i;
    cl_event ev = NULL;
    t0 = now();
    err = clEnqueueWriteBuffer(q, b, CL_TRUE, 0, bytes, h, 0, NULL, &ev);
    t1 = now();
    CHECK(err == CL_SUCCESS && ev && clWaitForEvents(1, &ev) == CL_SUCCESS, "write 300 MiB with event (%d), %.0f MiB/s", err, 300 / (t1 - t0));
    cl_uint *m = clEnqueueMapBuffer(q, b, CL_TRUE, CL_MAP_READ | CL_MAP_WRITE, 0, bytes, 0, NULL, NULL, &err);
    CHECK(err == CL_SUCCESS && m, "map 300 MiB (%d)", err);
    if (m) {
        bad = 0; for (size_t i = 0; i < N; ++i) bad += m[i] != (cl_uint)~i;
        CHECK(bad == 0, "mapped contents, %lu wrong", (unsigned long)bad);
        m[N - 1] = 12345;
        err = clEnqueueUnmapMemObject(q, b, m, 0, NULL, NULL);
        cl_uint last = 0; clEnqueueReadBuffer(q, b, CL_TRUE, bytes - 4, 4, &last, 0, NULL, NULL);
        CHECK(err == CL_SUCCESS && last == 12345, "unmap wrote back (%d, %u)", err, last);
    }
    err = clEnqueueReadBuffer(q, b, CL_TRUE, 4, bytes, h, 0, NULL, NULL);
    CHECK(err == CL_INVALID_VALUE, "large out-of-range read -> CL_INVALID_VALUE (%d)", err);
    if (ev) clReleaseEvent(ev);
    clReleaseKernel(k); clReleaseProgram(prog); clReleaseMemObject(b);
out:
    free(h); clReleaseCommandQueue(q); clReleaseContext(ctx);
}

/* cl_APPLE_gl_sharing: either the device advertises it and a GL buffer round trip works, or it does not and a
 * share-group context is an ordinary one (Quartz Composer needs it) on which clCreateFromGL* fails. */
static void test_gl(cl_device_id dev)
{
    CGLPixelFormatAttribute attr[] = { kCGLPFAAccelerated, (CGLPixelFormatAttribute)0 };
    CGLPixelFormatObj pf = NULL; CGLContextObj gl = NULL; GLint npf = 0;
    CGLError ce = CGLChoosePixelFormat(attr, &pf, &npf);
    if (!ce && pf) ce = CGLCreateContext(pf, NULL, &gl);
    CHECK(!ce && gl, "CGLCreateContext (%d)", (int)ce);
    if (!gl) return;
    CGLSetCurrentContext(gl);
    printf("GL_RENDERER: %s\n", (const char *)glGetString(GL_RENDERER));
    GLuint vbo = 0; float v[4] = { 1, 2, 3, 4 };
    glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo); glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STATIC_DRAW); glFinish();
    char *ex = dstr(dev, CL_DEVICE_EXTENSIONS);
    int adv = strstr(ex, "cl_APPLE_gl_sharing") != NULL;
    cl_context_properties props[] = { CL_CONTEXT_PROPERTY_USE_CGL_SHAREGROUP_APPLE, (cl_context_properties)CGLGetShareGroup(gl), 0 };
    cl_int err = 0;
    cl_context ctx = clCreateContext(props, 1, &dev, NULL, NULL, &err);
    printf("cl_APPLE_gl_sharing advertised: %s, share-group context: %d\n", adv ? "yes" : "no", err);
    if (!adv) {
        CHECK(ctx && err == CL_SUCCESS, "share-group context without GL sharing is created (%d)", err);
        cl_mem m = ctx ? clCreateFromGLBuffer(ctx, CL_MEM_READ_WRITE, vbo, &err) : NULL;
        CHECK(!m && err != CL_SUCCESS, "GL sharing not advertised -> clCreateFromGLBuffer refused (%d)", err);
    } else {
        CHECK(ctx && err == CL_SUCCESS, "share-group context (%d)", err);
        cl_mem m = ctx ? clCreateFromGLBuffer(ctx, CL_MEM_READ_WRITE, vbo, &err) : NULL;
        CHECK(m && err == CL_SUCCESS, "clCreateFromGLBuffer (%d)", err);
        if (m) {
            float out[4] = { 0 };
            cl_command_queue q = clCreateCommandQueue(ctx, dev, 0, &err);
            clEnqueueAcquireGLObjects(q, 1, &m, 0, NULL, NULL);
            err = clEnqueueReadBuffer(q, m, CL_TRUE, 0, sizeof out, out, 0, NULL, NULL);
            clEnqueueReleaseGLObjects(q, 1, &m, 0, NULL, NULL); clFinish(q);
            CHECK(err == CL_SUCCESS && out[0] == 1 && out[3] == 4, "read GL buffer through CL (%d, %g %g)", err, out[0], out[3]);
            clReleaseCommandQueue(q); clReleaseMemObject(m);
        }
    }
    if (ctx) clReleaseContext(ctx);
    free(ex);
    CGLSetCurrentContext(NULL); CGLDestroyContext(gl);
}

int main(int argc, char **argv)
{
    int all = 0, large = 0, glt = 0;
    for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-a")) all = 1; if (!strcmp(argv[i], "-q")) g_quiet = 1; if (!strcmp(argv[i], "-b")) large = 1; if (!strcmp(argv[i], "-g")) glt = 1; }
    printf("cltest: %d-bit process\n", (int)(sizeof(void *) * 8));
    cl_uint np = 0; cl_platform_id plats[4];
    cl_int err = clGetPlatformIDs(4, plats, &np);
    CHECK(err == CL_SUCCESS && np >= 1, "clGetPlatformIDs (%d, %u platform)", err, np);
    if (np < 1) { printf("RESULT FAIL\n"); return 1; }
    char buf[256];
    clGetPlatformInfo(plats[0], CL_PLATFORM_NAME, sizeof buf, buf, NULL); printf("platform name: %s\n", buf);
    clGetPlatformInfo(plats[0], CL_PLATFORM_VERSION, sizeof buf, buf, NULL); printf("platform version: %s\n", buf);
    cl_device_id devs[8]; cl_uint nd = 0;
    err = clGetDeviceIDs(plats[0], CL_DEVICE_TYPE_ALL, 8, devs, &nd);
    CHECK(err == CL_SUCCESS && nd >= 1, "clGetDeviceIDs ALL (%d, %u devices)", err, nd);
    int gpu = -1;
    for (cl_uint i = 0; i < nd; ++i) {
        cl_device_type t = 0; clGetDeviceInfo(devs[i], CL_DEVICE_TYPE, sizeof t, &t, NULL);
        char *nm = dstr(devs[i], CL_DEVICE_NAME), *vn = dstr(devs[i], CL_DEVICE_VENDOR), *vs = dstr(devs[i], CL_DEVICE_VERSION), *ex = dstr(devs[i], CL_DEVICE_EXTENSIONS);
        cl_uint cu = 0, ab = 0; cl_ulong gm = 0, ma = 0; size_t wgs = 0, i2w = 0;
        clGetDeviceInfo(devs[i], CL_DEVICE_MAX_COMPUTE_UNITS, sizeof cu, &cu, NULL);
        clGetDeviceInfo(devs[i], CL_DEVICE_ADDRESS_BITS, sizeof ab, &ab, NULL);
        clGetDeviceInfo(devs[i], CL_DEVICE_GLOBAL_MEM_SIZE, sizeof gm, &gm, NULL);
        clGetDeviceInfo(devs[i], CL_DEVICE_MAX_MEM_ALLOC_SIZE, sizeof ma, &ma, NULL);
        clGetDeviceInfo(devs[i], CL_DEVICE_MAX_WORK_GROUP_SIZE, sizeof wgs, &wgs, NULL);
        clGetDeviceInfo(devs[i], CL_DEVICE_IMAGE2D_MAX_WIDTH, sizeof i2w, &i2w, NULL);
        printf("device %u: %s | %s | %s | type %s%s | %u CU | %u-bit | global %llu MiB, max alloc %llu MiB | wg %lu | img2d %lu\n  extensions: %s\n",
               i, nm, vn, vs, (t & CL_DEVICE_TYPE_GPU) ? "GPU" : "", (t & CL_DEVICE_TYPE_CPU) ? "CPU" : "", cu, ab,
               (unsigned long long)(gm >> 20), (unsigned long long)(ma >> 20), (unsigned long)wgs, (unsigned long)i2w, ex);
        if ((t & CL_DEVICE_TYPE_GPU) && gpu < 0) gpu = (int)i;
        free(nm); free(vn); free(vs); free(ex);
    }
    CHECK(gpu >= 0, "a GPU device is present");
    if (gpu >= 0) test_device(devs[gpu], gpu);
    if (all) for (cl_uint i = 0; i < nd; ++i) if ((int)i != gpu) test_device(devs[i], (int)i);
    if (large && gpu >= 0) test_big(devs[gpu]);
    if (glt && gpu >= 0) test_gl(devs[gpu]);
    printf("RESULT %s (%d passed, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass, g_fail);
    return g_fail != 0;
}
