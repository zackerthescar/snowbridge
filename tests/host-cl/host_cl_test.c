/* tests/host-cl: drives the real PassthroughOpenCL host executor over a socketpair with the real
 * guest wire (passthrough-opencl-wire.h), against the host's OpenCL ICD. Run:
 *   tests/host-cl/run.sh        (exit status 0 = every check passed; prints each check) */
#define _GNU_SOURCE
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include "dg_shim.h"
#include "../../third_party/vim/PassthroughOpenCL/passthrough-opencl-wire.h"

void snowbridge_test_serve(int fd);

static int g_fd, g_fail, g_pass;
#define CHECK(c, ...) do { if (c) { g_pass++; } else { g_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define OK(r, what) CHECK((r).status == CL_SUCCESS, "%s: status %d", what, (r).status)

static void *serve_thread(void *p) { snowbridge_test_serve((int)(intptr_t)p); return NULL; }

struct R { struct VIMCLResp r; void *out; int32_t status; uint64_t res[4]; uint32_t n; };

static int call(struct R *R, uint32_t op, const uint64_t *args, int nargs, const void *payload, size_t plen)
{
    struct VIMCLReq q; memset(&q, 0, sizeof(q));
    q.op = op; q.payload_bytes = (uint32_t)plen;
    for (int i = 0; i < nargs; ++i) q.args[i] = args[i];
    memset(R, 0, sizeof(*R));
    if (DGTransfer(g_fd, &q, sizeof(q), 1)) { R->status = -9999; return -1; }
    if (plen && DGTransfer(g_fd, (void *)payload, plen, 1)) { R->status = -9999; return -1; }
    if (DGTransfer(g_fd, &R->r, sizeof(R->r), 0)) { R->status = -9999; return -1; }
    R->status = R->r.status; R->n = R->r.payload_bytes; memcpy(R->res, R->r.results, sizeof(R->res));
    if (R->n) { R->out = malloc(R->n); if (DGTransfer(g_fd, R->out, R->n, 0)) { R->status = -9999; return -1; } }
    return 0;
}
#define A(...) ((const uint64_t[]){__VA_ARGS__})
#define CALL(R, op, ...) call(&(R), op, A(__VA_ARGS__), (int)(sizeof(A(__VA_ARGS__)) / 8), NULL, 0)
#define CALLP(R, op, pl, pln, ...) call(&(R), op, A(__VA_ARGS__), (int)(sizeof(A(__VA_ARGS__)) / 8), pl, pln)
#define CALL0(R, op) call(&(R), op, A(0), 1, NULL, 0)
static void rfree(struct R *r) { free(r->out); r->out = NULL; }

static char *devstr(uint64_t dev, uint32_t param)
{
    struct R r; CALL(r, VIM_CL_OP_GET_DEVICE_INFO, dev, param);
    if (r.status != CL_SUCCESS) { rfree(&r); return NULL; }
    char *s = calloc(1, r.n + 1); memcpy(s, r.out, r.n); rfree(&r); return s;
}

static const char *VADD =
    "__kernel void vadd(__global const float *a, __global const float *b, __global float *c, uint n, float k)\n"
    "{ uint i = get_global_id(0); if (i < n) c[i] = a[i] + b[i] * k; }\n"
    "__kernel void fillimg(__write_only image2d_t im, uint4 v)\n"
    "{ write_imageui(im, (int2)(get_global_id(0), get_global_id(1)), v); }\n"
    "__kernel void rdimg(__read_only image2d_t im, sampler_t s, __global uint *o)\n"
    "{ int2 p = (int2)(get_global_id(0), get_global_id(1)); o[p.y*4+p.x] = read_imageui(im, s, p).x; }\n"
    "__kernel void loc(__global float *o, __local float *tmp)\n"
    "{ uint l = get_local_id(0); tmp[l] = l; barrier(CLK_LOCAL_MEM_FENCE); o[get_global_id(0)] = tmp[get_local_size(0)-1-l]; }\n";

static void suite(unsigned ptrsz)
{
    printf("== guest pointer size %u\n", ptrsz);
    int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    g_fd = sv[0];
    pthread_t th; pthread_create(&th, NULL, serve_thread, (void *)(intptr_t)sv[1]);
    struct VIMCLHelloHeader h; memset(&h, 0, sizeof(h));
    h.op = VIM_CL_HELLO; h.args[0] = VIM_CL_WIRE_MAGIC; h.args[1] = VIM_CL_WIRE_VERSION; h.args[2] = ptrsz;
    struct R r;
    DGTransfer(g_fd, &h, sizeof(h), 1);
    DGTransfer(g_fd, &r.r, sizeof(r.r), 0);
    CHECK(r.r.status == CL_SUCCESS && r.r.results[0] == VIM_CL_WIRE_MAGIC && r.r.results[1] == VIM_CL_WIRE_VERSION,
          "hello status %d", r.r.status);
    uint32_t ndev = (uint32_t)r.r.results[2];
    CHECK(ndev >= 1, "host gpu count %u", ndev);
    if (ndev < 1) { close(g_fd); pthread_join(th, NULL); return; }

    CALL0(r, VIM_CL_OP_GET_DEVICES); OK(r, "get devices");
    CHECK(r.n == ndev * 8 && r.res[0] == ndev, "devices payload %u", r.n);
    uint64_t dev = ((uint64_t *)r.out)[0]; rfree(&r);
    char *nm = devstr(dev, CL_DEVICE_NAME), *ver = devstr(dev, CL_DEVICE_VERSION),
         *cver = devstr(dev, CL_DEVICE_OPENCL_C_VERSION), *ext = devstr(dev, CL_DEVICE_EXTENSIONS);
    printf("  device '%s' version '%s' C '%s'\n  extensions: %s\n", nm, ver, cver, ext);
    CHECK(nm && *nm, "name"); CHECK(ver && !strncmp(ver, "OpenCL 1.2 ", 11), "version string %s", ver);
    CHECK(cver && !strncmp(cver, "OpenCL C 1.2 ", 13), "c version");
    CHECK(ext && !strstr(ext, "cl_nv_") && !strstr(ext, "cl_khr_icd") && !strstr(ext, "cl_khr_gl_event"), "extension filter");
    struct R ab; CALL(ab, VIM_CL_OP_GET_DEVICE_INFO, dev, CL_DEVICE_ADDRESS_BITS); OK(ab, "address bits");
    CHECK(ab.n == 4 && *(uint32_t *)ab.out == (ptrsz == 4 ? 32u : 64u), "address bits %u", ab.n == 4 ? *(uint32_t *)ab.out : 0);
    rfree(&ab);
    CALL(r, VIM_CL_OP_GET_DEVICE_INFO, dev, CL_DEVICE_PLATFORM); CHECK(r.status == CL_INVALID_VALUE, "platform pointer hidden: %d", r.status); rfree(&r);
    CALL(r, VIM_CL_OP_GET_DEVICE_INFO, dev, 0xdead); CHECK(r.status == CL_INVALID_VALUE, "bad param %d", r.status); rfree(&r);
    CALL(r, VIM_CL_OP_GET_DEVICE_INFO, 0x1234, CL_DEVICE_NAME); CHECK(r.status == CL_INVALID_DEVICE, "bad device %d", r.status); rfree(&r);
    free(nm); free(ver); free(cver); free(ext);

    /* context / queue */
    uint64_t ctx_devs[1] = { dev };
    CALLP(r, VIM_CL_OP_CREATE_CONTEXT, ctx_devs, 8, 1, 0); OK(r, "create context"); uint64_t ctx = r.res[0]; rfree(&r);
    CHECK(ctx != 0, "ctx id");
    CALLP(r, VIM_CL_OP_CREATE_CONTEXT, ctx_devs, 8, 9, 0); CHECK(r.status == CL_INVALID_VALUE, "9 devices: %d", r.status); rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_CONTEXT, 0, 77); CHECK(r.status != CL_SUCCESS, "unknown GL token rejected: %d", r.status); rfree(&r);
    CALL(r, VIM_CL_OP_GET_CONTEXT_INFO, ctx, CL_CONTEXT_DEVICES); CHECK(r.status == CL_INVALID_VALUE, "ctx devices hidden"); rfree(&r);
    CALL(r, VIM_CL_OP_GET_CONTEXT_INFO, ctx, CL_CONTEXT_NUM_DEVICES); OK(r, "ctx num devices"); CHECK(*(uint32_t *)r.out == 1, "num dev"); rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_QUEUE, ctx, dev, CL_QUEUE_PROFILING_ENABLE); OK(r, "queue"); uint64_t q = r.res[0]; rfree(&r);

    /* buffers: write, read, copy, fill, rect */
    enum { N = 1024 };
    float a[N], b[N], c[N];
    for (int i = 0; i < N; ++i) { a[i] = (float)i; b[i] = 2.0f * i; }
    CALLP(r, VIM_CL_OP_CREATE_BUFFER, a, sizeof(a), ctx, CL_MEM_READ_ONLY, sizeof(a)); OK(r, "buffer with init"); uint64_t ba = r.res[0]; rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, CL_MEM_READ_ONLY, sizeof(b)); OK(r, "buffer"); uint64_t bb = r.res[0]; rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, CL_MEM_WRITE_ONLY, sizeof(c)); OK(r, "buffer out"); uint64_t bc = r.res[0]; rfree(&r);
    CALLP(r, VIM_CL_OP_CREATE_BUFFER, a, 16, ctx, 0, sizeof(a)); CHECK(r.status == CL_INVALID_VALUE, "init size mismatch %d", r.status); rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, 0, 0); CHECK(r.status == CL_INVALID_BUFFER_SIZE, "zero buffer %d", r.status); rfree(&r);
    { /* write buffer: payload = wait list(0) + data */
      CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_BUFFER, b, sizeof(b), q, bb, 0, sizeof(b), 0, 0); OK(r, "write buffer"); rfree(&r);
      CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_BUFFER, b, 8, q, bb, 0, sizeof(b), 0, 0); CHECK(r.status == CL_INVALID_VALUE, "short write %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, ba, 0, sizeof(a), 0, 0); OK(r, "read buffer"); CHECK(r.n == sizeof(a) && !memcmp(r.out, a, sizeof(a)), "read back init data"); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, ba, 4000, 2000, 0, 0); CHECK(r.status != CL_SUCCESS && r.n == 0, "oob read %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, ba, 0, (uint64_t)1 << 40, 0, 0); CHECK(r.status != CL_SUCCESS && r.n == 0, "huge read %d", r.status); rfree(&r);
    }
    { uint32_t pat = 0x3f800000u; /* 1.0f */
      CALLP(r, VIM_CL_OP_ENQUEUE_FILL_BUFFER, &pat, 4, q, bc, 4, 0, sizeof(c), 0, 0); OK(r, "fill buffer"); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, bc, 0, sizeof(c), 0, 0); OK(r, "read filled");
      int ok = r.n == sizeof(c); for (int i = 0; ok && i < N; ++i) ok = ((float *)r.out)[i] == 1.0f;
      CHECK(ok, "fill pattern"); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_COPY_BUFFER, q, ba, bc, 0, 0, sizeof(a), 0, 0); OK(r, "copy buffer"); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, bc, 0, sizeof(c), 0, 0); CHECK(r.n == sizeof(c) && !memcmp(r.out, a, sizeof(a)), "copied data"); rfree(&r);
    }
    { /* rect write/read: 3x2 region out of a 8-byte row pitch buffer */
      struct VIMCLBufferRectWire rw; memset(&rw, 0, sizeof(rw));
      rw.region[0] = 3; rw.region[1] = 2; rw.region[2] = 1; rw.buffer_row_pitch = 8; rw.buffer_slice_pitch = 16;
      unsigned char pl[sizeof(rw) + 6]; memcpy(pl, &rw, sizeof(rw)); memcpy(pl + sizeof(rw), "abcdef", 6);
      CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, 0, 64); uint64_t bm = r.res[0]; rfree(&r);
      CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_BUFFER_RECT, pl, sizeof(pl), q, bm, 0, 0); OK(r, "write rect"); rfree(&r);
      CALLP(r, VIM_CL_OP_ENQUEUE_READ_BUFFER_RECT, &rw, sizeof(rw), q, bm, 0, 0); OK(r, "read rect"); CHECK(r.n == 6 && !memcmp(r.out, "abcdef", 6), "rect data"); rfree(&r);
      /* hostile: region product overflows size_t so the tight size wraps to a tiny value */
      struct VIMCLBufferRectWire ev = rw; ev.region[0] = (uint64_t)1 << 33; ev.region[1] = (uint64_t)1 << 31; ev.region[2] = (uint64_t)1 << 0;
      ev.region[2] = (uint64_t)1 << 0;
      unsigned char pl2[sizeof(ev)]; memcpy(pl2, &ev, sizeof(ev));
      CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_BUFFER_RECT, pl2, sizeof(pl2), q, bm, 0, 0); CHECK(r.status != CL_SUCCESS, "rect write overflow %d", r.status); rfree(&r);
      ev.region[0] = (uint64_t)1 << 32; ev.region[1] = (uint64_t)1 << 32; ev.region[2] = (uint64_t)1 << 32;
      memcpy(pl2, &ev, sizeof(ev));
      CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_BUFFER_RECT, pl2, sizeof(pl2), q, bm, 0, 0); CHECK(r.status == CL_INVALID_VALUE, "rect write wrap-to-zero %d", r.status); rfree(&r);
      CALLP(r, VIM_CL_OP_ENQUEUE_READ_BUFFER_RECT, pl2, sizeof(pl2), q, bm, 0, 0); CHECK(r.status == CL_INVALID_VALUE && r.n == 0, "rect read wrap %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_MEM, bm); OK(r, "release"); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_MEM, bm); CHECK(r.status == CL_INVALID_MEM_OBJECT, "double release %d", r.status); rfree(&r);
    }

    /* program: source, bad build, build log, kernels */
    size_t vl = strlen(VADD);
    CALLP(r, VIM_CL_OP_CREATE_PROGRAM_SOURCE, VADD, vl, ctx); OK(r, "program source"); uint64_t prog = r.res[0]; rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_PROGRAM_SOURCE, ctx); CHECK(r.status == CL_INVALID_VALUE, "empty source %d", r.status); rfree(&r);
    { const char *bad = "__kernel void k(__global int *p){ p[0] = no_such_symbol_xyz; }";
      CALLP(r, VIM_CL_OP_CREATE_PROGRAM_SOURCE, bad, strlen(bad), ctx); OK(r, "bad program"); uint64_t bp = r.res[0]; rfree(&r);
      uint64_t pl[1] = { dev };
      CALLP(r, VIM_CL_OP_BUILD_PROGRAM, pl, 8, bp, 1); CHECK(r.status == CL_BUILD_PROGRAM_FAILURE, "bad build status %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_GET_PROGRAM_BUILD_INFO, bp, dev, CL_PROGRAM_BUILD_LOG); OK(r, "build log");
      CHECK(r.n > 1 && strstr((char *)r.out, "no_such_symbol_xyz") != NULL, "log mentions the error: '%.*s'", r.n > 200 ? 200 : r.n, (char *)r.out); rfree(&r);
      CALL(r, VIM_CL_OP_GET_PROGRAM_BUILD_INFO, bp, dev, CL_PROGRAM_BUILD_STATUS); OK(r, "build status"); CHECK(*(int32_t *)r.out == CL_BUILD_ERROR, "status ERROR"); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_PROGRAM, bp); OK(r, "release bad prog"); rfree(&r);
    }
    { /* hostile sources / options */
      const char *inc = "#include \"/etc/passwd\"\n__kernel void k(){}";
      CALLP(r, VIM_CL_OP_CREATE_PROGRAM_SOURCE, inc, strlen(inc), ctx); OK(r, "include program"); uint64_t ip = r.res[0]; rfree(&r);
      uint64_t pl[1] = { dev };
      CALLP(r, VIM_CL_OP_BUILD_PROGRAM, pl, 8, ip, 1); CHECK(r.status == CL_BUILD_PROGRAM_FAILURE, "#include refused: %d", r.status); rfree(&r);
      const char *inc2 = "# \\\n include <stdio.h>\n__kernel void k(){}";
      CALLP(r, VIM_CL_OP_CREATE_PROGRAM_SOURCE, inc2, strlen(inc2), ctx); uint64_t ip2 = r.res[0]; rfree(&r);
      CALLP(r, VIM_CL_OP_BUILD_PROGRAM, pl, 8, ip2, 1); CHECK(r.status == CL_BUILD_PROGRAM_FAILURE, "spliced #include refused: %d", r.status); rfree(&r);
      unsigned char opt[8 + 32]; memset(opt, 0, sizeof(opt)); memcpy(opt, pl, 8); memcpy(opt + 8, "-I /etc -cl-fast-relaxed-math", 29);
      CALLP(r, VIM_CL_OP_BUILD_PROGRAM, opt, 8 + 29, prog, 1); CHECK(r.status == CL_INVALID_BUILD_OPTIONS, "-I refused: %d", r.status); rfree(&r);
      memcpy(opt + 8, "-cl-std=CL3.0", 13);
      CALLP(r, VIM_CL_OP_BUILD_PROGRAM, opt, 8 + 13, prog, 1); CHECK(r.status == CL_INVALID_BUILD_OPTIONS, "-cl-std=CL3.0 refused: %d", r.status); rfree(&r);
    }
    { uint64_t pl[1] = { dev }; unsigned char opt[8 + 128]; memcpy(opt, pl, 8);
      const char *o = "-cl-mad-enable -DFOO=1 -g -cl-auto-vectorize-enable -cl-std=CL1.1"; memcpy(opt + 8, o, strlen(o));
      CALLP(r, VIM_CL_OP_BUILD_PROGRAM, opt, 8 + strlen(o), prog, 1); OK(r, "build (apple options)"); rfree(&r); }
    CALL(r, VIM_CL_OP_CREATE_KERNEL, prog); CHECK(r.status != CL_SUCCESS, "kernel without name %d", r.status); rfree(&r);
    CALLP(r, VIM_CL_OP_CREATE_KERNEL, "vadd", 4, prog); OK(r, "create kernel"); uint64_t kv = r.res[0]; rfree(&r);
    CALLP(r, VIM_CL_OP_CREATE_KERNEL, "nope", 4, prog); CHECK(r.status == CL_INVALID_KERNEL_NAME, "unknown kernel %d", r.status); rfree(&r);
    CALL(r, VIM_CL_OP_GET_KERNEL_INFO, kv, CL_KERNEL_FUNCTION_NAME); OK(r, "kernel name"); CHECK(!strcmp(r.out, "vadd"), "name"); rfree(&r);
    CALL(r, VIM_CL_OP_GET_KERNEL_INFO, kv, CL_KERNEL_PROGRAM); CHECK(r.status == CL_INVALID_VALUE, "kernel program ptr hidden"); rfree(&r);
    CALL(r, VIM_CL_OP_GET_KERNEL_ARG_INFO, kv, 0, CL_KERNEL_ARG_TYPE_NAME); OK(r, "arg info"); rfree(&r);
    CALL(r, VIM_CL_OP_GET_KERNEL_WG_INFO, kv, dev, CL_KERNEL_WORK_GROUP_SIZE); OK(r, "wg info"); CHECK(r.n == 8 && *(uint64_t *)r.out >= 32, "wg size"); rfree(&r);
    CALLP(r, VIM_CL_OP_GET_PROGRAM_INFO, NULL, 0, prog, CL_PROGRAM_DEVICES); CHECK(r.status == CL_INVALID_VALUE, "program devices ptr hidden"); rfree(&r);
    CALL(r, VIM_CL_OP_GET_PROGRAM_INFO, prog, CL_PROGRAM_NUM_KERNELS); OK(r, "num kernels"); CHECK(*(uint64_t *)r.out == 4, "4 kernels"); rfree(&r);

    /* set args: mem, value, hostile values */
    CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kv, 0, VIM_CL_ARG_MEM, 8, ba); OK(r, "arg0"); rfree(&r);
    CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kv, 1, VIM_CL_ARG_MEM, 8, bb); OK(r, "arg1"); rfree(&r);
    CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kv, 2, VIM_CL_ARG_MEM, 8, bc); OK(r, "arg2"); rfree(&r);
    { uint32_t n = N; CALLP(r, VIM_CL_OP_SET_KERNEL_ARG, &n, 4, kv, 3, VIM_CL_ARG_VALUE, 4); OK(r, "arg3"); rfree(&r); }
    { float k = 1.0f; CALLP(r, VIM_CL_OP_SET_KERNEL_ARG, &k, 4, kv, 4, VIM_CL_ARG_VALUE, 4); OK(r, "arg4"); rfree(&r); }
    { uint64_t evil = 0x4141414141414141ull; /* would be dereferenced as a cl_mem by the driver */
      CALLP(r, VIM_CL_OP_SET_KERNEL_ARG, &evil, 8, kv, 0, VIM_CL_ARG_VALUE, 8); CHECK(r.status == CL_INVALID_ARG_VALUE, "forged mem pointer refused: %d", r.status); rfree(&r);
      CALLP(r, VIM_CL_OP_SET_KERNEL_ARG, &evil, 8, kv, 3, VIM_CL_ARG_VALUE, 8); CHECK(r.status == CL_INVALID_ARG_SIZE, "wrong value size: %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kv, 0, VIM_CL_ARG_SAMPLER, 8, 12345); CHECK(r.status == CL_INVALID_ARG_VALUE, "sampler into buffer arg: %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kv, 3, VIM_CL_ARG_MEM, 8, ba); CHECK(r.status == CL_INVALID_ARG_VALUE, "mem into uint arg: %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kv, 99, VIM_CL_ARG_MEM, 8, ba); CHECK(r.status == CL_INVALID_ARG_INDEX, "arg index: %d", r.status); rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kv, 0, VIM_CL_ARG_MEM, 8, 0xabcdef); CHECK(r.status == CL_INVALID_MEM_OBJECT, "unknown mem id: %d", r.status); rfree(&r);
    }
    { struct VIMCLNDRangeWire nd; memset(&nd, 0, sizeof(nd)); nd.work_dim = 1; nd.global_size[0] = N; nd.local_size[0] = 64; nd.has_local = 1;
      CALLP(r, VIM_CL_OP_ENQUEUE_NDRANGE, &nd, sizeof(nd), q, kv, 1); OK(r, "ndrange"); uint64_t ev = r.res[0]; rfree(&r);
      CHECK(ev != 0, "event id");
      CALL(r, VIM_CL_OP_FINISH, q); OK(r, "finish"); rfree(&r);
      CALL(r, VIM_CL_OP_GET_EVENT_INFO, ev, CL_EVENT_COMMAND_EXECUTION_STATUS); OK(r, "event status"); CHECK(*(int32_t *)r.out == CL_COMPLETE, "complete"); rfree(&r);
      CALL(r, VIM_CL_OP_GET_EVENT_INFO, ev, CL_EVENT_COMMAND_QUEUE); CHECK(r.status == CL_INVALID_VALUE, "event queue ptr hidden"); rfree(&r);
      CALL(r, VIM_CL_OP_GET_EVENT_PROFILING_INFO, ev, CL_PROFILING_COMMAND_END); OK(r, "profiling"); uint64_t te = r.res[0]; rfree(&r);
      CALL(r, VIM_CL_OP_GET_EVENT_PROFILING_INFO, ev, CL_PROFILING_COMMAND_START); uint64_t ts = r.res[0]; rfree(&r);
      CHECK(te > ts, "profiling end %llu > start %llu", (unsigned long long)te, (unsigned long long)ts);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, bc, 0, sizeof(c), 0, 0); OK(r, "read result");
      int ok = r.n == sizeof(c); for (int i = 0; ok && i < N; ++i) ok = ((float *)r.out)[i] == a[i] + b[i];
      CHECK(ok, "vector add result"); memcpy(c, r.out, r.n < sizeof(c) ? r.n : sizeof(c)); rfree(&r);
      printf("  vadd c[7]=%g c[1023]=%g\n", c[7], c[1023]);
      CALL(r, VIM_CL_OP_RELEASE_EVENT, ev); OK(r, "release event"); rfree(&r);
      /* wait list with unknown event id */
      uint64_t bad[1] = { 999999 };
      unsigned char pl[sizeof(nd) + 8]; memcpy(pl, &nd, sizeof(nd)); memcpy(pl + sizeof(nd), bad, 8);
      struct VIMCLNDRangeWire nd2 = nd; nd2.num_wait_events = 1; memcpy(pl, &nd2, sizeof(nd2));
      CALLP(r, VIM_CL_OP_ENQUEUE_NDRANGE, pl, sizeof(pl), q, kv, 0); CHECK(r.status == CL_INVALID_EVENT_WAIT_LIST, "bad wait list %d", r.status); rfree(&r);
      nd2.num_wait_events = 0x20000001u; memcpy(pl, &nd2, sizeof(nd2));
      CALLP(r, VIM_CL_OP_ENQUEUE_NDRANGE, pl, sizeof(pl), q, kv, 0); CHECK(r.status != CL_SUCCESS, "huge wait list count %d", r.status); rfree(&r);
    }
    { /* local memory arg kernel */
      CALLP(r, VIM_CL_OP_CREATE_KERNEL, "loc", 3, prog); OK(r, "kernel loc"); uint64_t kl = r.res[0]; rfree(&r);
      CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, 0, 64 * 4); uint64_t bo = r.res[0]; rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kl, 0, VIM_CL_ARG_MEM, 8, bo); OK(r, "loc arg0"); rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kl, 1, VIM_CL_ARG_LOCAL, 64 * 4); OK(r, "loc arg1 local"); rfree(&r);
      struct VIMCLNDRangeWire nd; memset(&nd, 0, sizeof(nd)); nd.work_dim = 1; nd.global_size[0] = 64; nd.local_size[0] = 64; nd.has_local = 1;
      CALLP(r, VIM_CL_OP_ENQUEUE_NDRANGE, &nd, sizeof(nd), q, kl, 0); OK(r, "ndrange local"); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, bo, 0, 256, 0, 0); OK(r, "read loc");
      int ok = r.n == 256; for (int i = 0; ok && i < 64; ++i) ok = ((float *)r.out)[i] == (float)(63 - i);
      CHECK(ok, "local memory reversal"); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_KERNEL, kl); OK(r, "release kernel"); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_MEM, bo); rfree(&r);
    }

    /* images */
    { struct { struct VIMCLImageFormatWire f; struct VIMCLImageDescWire d; unsigned char px[4 * 4 * 4]; } ci;
      memset(&ci, 0, sizeof(ci));
      ci.f.channel_order = CL_RGBA; ci.f.channel_data_type = CL_UNSIGNED_INT8;
      ci.d.image_type = CL_MEM_OBJECT_IMAGE2D; ci.d.image_width = 4; ci.d.image_height = 4;
      for (int i = 0; i < 64; ++i) ci.px[i] = (unsigned char)i;
      CALL(r, VIM_CL_OP_GET_SUPPORTED_IMAGE_FORMATS, ctx, CL_MEM_READ_WRITE, CL_MEM_OBJECT_IMAGE2D); OK(r, "image formats"); CHECK(r.res[0] > 4, "formats: %llu", (unsigned long long)r.res[0]); rfree(&r);
      CALLP(r, VIM_CL_OP_CREATE_IMAGE, &ci, sizeof(ci), ctx, CL_MEM_READ_WRITE); OK(r, "create image w/ data"); uint64_t im = r.res[0]; rfree(&r);
      struct VIMCLImageTransferWire tw; memset(&tw, 0, sizeof(tw)); tw.region[0] = 4; tw.region[1] = 4; tw.region[2] = 1;
      CALLP(r, VIM_CL_OP_ENQUEUE_READ_IMAGE, &tw, sizeof(tw), q, im, 0, 0); OK(r, "read image");
      CHECK(r.n == 64 && !memcmp(r.out, ci.px, 64) && r.res[1] == 4, "image roundtrip (n=%u elem=%llu)", r.n, (unsigned long long)r.res[1]); rfree(&r);
      /* objects created without host data must not expose what an earlier owner left in device memory
       * (all guest processes are one host process, so the driver's between-process clearing does not help) */
      { enum { ZN = 8 << 20, ZW = 1024, ZK = 16 };
        unsigned char *dirty = malloc(ZN); memset(dirty, 0xA5, ZN);
        for (size_t size = 256; size <= ZN; size *= 8) {
            uint64_t ids[ZK]; size_t nzb = 0;
            for (int k = 0; k < ZK; ++k) {
                CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, 0, size); ids[k] = r.res[0]; rfree(&r);
                /* write on the device, or the driver may never place it in video memory */
                CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_BUFFER, dirty, size, q, ids[k], 0, size, 0, 0); rfree(&r);
            }
            CALL(r, VIM_CL_OP_FINISH, q); rfree(&r);
            for (int k = 0; k < ZK; ++k) { CALL(r, VIM_CL_OP_RELEASE_MEM, ids[k]); rfree(&r); }
            for (int k = 0; k < ZK; ++k) {
                CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, 0, size); ids[k] = r.res[0]; rfree(&r);
                uint32_t zero4 = 0; CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_BUFFER, &zero4, 4, q, ids[k], 0, 4, 0, 0); rfree(&r);   /* forces placement */
                CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, ids[k], 0, size, 0, 0);
                for (size_t i = 0; i < r.n; ++i) nzb += ((unsigned char *)r.out)[i] != 0;
                rfree(&r);
            }
            for (int k = 0; k < ZK; ++k) { CALL(r, VIM_CL_OP_RELEASE_MEM, ids[k]); rfree(&r); }
            CHECK(!nzb, "new %zu-byte buffers are zero (%zu non-zero bytes)", size, nzb);
        }
        struct { struct VIMCLImageFormatWire f; struct VIMCLImageDescWire d; } zi; memset(&zi, 0, sizeof(zi));
        zi.f.channel_order = CL_RGBA; zi.f.channel_data_type = CL_UNSIGNED_INT8;
        zi.d.image_type = CL_MEM_OBJECT_IMAGE2D; zi.d.image_width = ZW; zi.d.image_height = ZW;
        CALLP(r, VIM_CL_OP_CREATE_IMAGE, &zi, sizeof(zi), ctx, CL_MEM_READ_WRITE); OK(r, "image without data"); uint64_t zm = r.res[0]; rfree(&r);
        struct VIMCLImageTransferWire zt; memset(&zt, 0, sizeof(zt)); zt.region[0] = ZW; zt.region[1] = ZW; zt.region[2] = 1;
        CALLP(r, VIM_CL_OP_ENQUEUE_READ_IMAGE, &zt, sizeof(zt), q, zm, 0, 0); OK(r, "read new image");
        size_t nzb = 0; for (size_t i = 0; i < r.n; ++i) nzb += ((unsigned char *)r.out)[i] != 0;
        CHECK(r.n == (size_t)ZW * ZW * 4 && !nzb, "new image is zero (%zu non-zero bytes)", nzb); rfree(&r); CALL(r, VIM_CL_OP_RELEASE_MEM, zm); rfree(&r);
        free(dirty); }
      /* short pixel data must be rejected, not read past the request */
      struct { struct VIMCLImageFormatWire f; struct VIMCLImageDescWire d; unsigned char px[8]; } sh;
      memcpy(&sh, &ci, sizeof(sh));
      CALLP(r, VIM_CL_OP_CREATE_IMAGE, &sh, sizeof(sh), ctx, CL_MEM_READ_WRITE); CHECK(r.status == CL_INVALID_HOST_PTR, "short image data %d", r.status); rfree(&r);
      struct VIMCLImageDescWire dd = ci.d; (void)dd;
      struct { struct VIMCLImageFormatWire f; struct VIMCLImageDescWire d; unsigned char px[8]; } hug; memcpy(&hug, &sh, sizeof(hug));
      hug.d.image_width = (uint64_t)1 << 62; hug.d.image_height = 4;
      CALLP(r, VIM_CL_OP_CREATE_IMAGE, &hug, sizeof(hug), ctx, CL_MEM_READ_WRITE); CHECK(r.status != CL_SUCCESS, "overflowing image dims %d", r.status); rfree(&r);
      /* write image with too little data */
      unsigned char wp[sizeof(tw) + 8]; memcpy(wp, &tw, sizeof(tw));
      struct VIMCLImageTransferWire t2 = tw; t2.row_pitch = 1 << 20; t2.slice_pitch = 0; memcpy(wp, &t2, sizeof(t2));
      CALLP(r, VIM_CL_OP_ENQUEUE_WRITE_IMAGE, wp, sizeof(wp), q, im, 0, 0); CHECK(r.status == CL_INVALID_VALUE, "short write image %d", r.status); rfree(&r);
      /* kernel writes the image, kernel reads it back with a sampler */
      CALLP(r, VIM_CL_OP_CREATE_KERNEL, "fillimg", 7, prog); OK(r, "fillimg"); uint64_t kf = r.res[0]; rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kf, 0, VIM_CL_ARG_MEM, 8, im); OK(r, "img arg"); rfree(&r);
      uint32_t v4[4] = { 77, 0, 0, 0 };
      CALLP(r, VIM_CL_OP_SET_KERNEL_ARG, v4, 16, kf, 1, VIM_CL_ARG_VALUE, 16); OK(r, "uint4 arg"); rfree(&r);
      struct VIMCLNDRangeWire nd; memset(&nd, 0, sizeof(nd)); nd.work_dim = 2; nd.global_size[0] = 4; nd.global_size[1] = 4;
      CALLP(r, VIM_CL_OP_ENQUEUE_NDRANGE, &nd, sizeof(nd), q, kf, 0); OK(r, "fill image kernel"); rfree(&r);
      CALL(r, VIM_CL_OP_CREATE_SAMPLER, ctx, CL_FALSE, CL_ADDRESS_CLAMP_TO_EDGE, CL_FILTER_NEAREST); OK(r, "sampler"); uint64_t sm = r.res[0]; rfree(&r);
      CALLP(r, VIM_CL_OP_CREATE_KERNEL, "rdimg", 5, prog); OK(r, "rdimg"); uint64_t kr = r.res[0]; rfree(&r);
      CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, 0, 64); uint64_t bo = r.res[0]; rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kr, 0, VIM_CL_ARG_MEM, 8, im); OK(r, "rd arg0"); rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kr, 1, VIM_CL_ARG_SAMPLER, 8, sm); OK(r, "rd sampler"); rfree(&r);
      CALL(r, VIM_CL_OP_SET_KERNEL_ARG, kr, 2, VIM_CL_ARG_MEM, 8, bo); OK(r, "rd out"); rfree(&r);
      CALLP(r, VIM_CL_OP_ENQUEUE_NDRANGE, &nd, sizeof(nd), q, kr, 0); OK(r, "read image kernel"); rfree(&r);
      CALL(r, VIM_CL_OP_ENQUEUE_READ_BUFFER, q, bo, 0, 64, 0, 0); OK(r, "read out");
      int ok = r.n == 64; for (int i = 0; ok && i < 16; ++i) ok = ((uint32_t *)r.out)[i] == 77; CHECK(ok, "image kernel round trip"); rfree(&r);
      /* clEnqueueFillImage + copy image to buffer */
      uint32_t col[4] = { 0x10, 0x20, 0x30, 0x40 }; (void)col;
      CALL(r, VIM_CL_OP_GET_SAMPLER_INFO, sm, CL_SAMPLER_ADDRESSING_MODE); OK(r, "sampler info"); CHECK(*(uint32_t *)r.out == CL_ADDRESS_CLAMP_TO_EDGE, "mode"); rfree(&r);
      CALL(r, VIM_CL_OP_GET_IMAGE_INFO, im, CL_IMAGE_WIDTH); OK(r, "image width"); CHECK(*(uint64_t *)r.out == 4, "width"); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_SAMPLER, sm); OK(r, "rel sampler"); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_KERNEL, kf); rfree(&r); CALL(r, VIM_CL_OP_RELEASE_KERNEL, kr); rfree(&r);
      CALL(r, VIM_CL_OP_RELEASE_MEM, im); OK(r, "rel image"); rfree(&r); CALL(r, VIM_CL_OP_RELEASE_MEM, bo); rfree(&r);
    }

    /* binaries: round trip is accepted, forged/modified ones are not */
    CALL(r, VIM_CL_OP_GET_PROGRAM_INFO, prog, CL_PROGRAM_BINARY_SIZES); OK(r, "binary sizes"); uint64_t bsz = *(uint64_t *)r.out; rfree(&r);
    CALL(r, VIM_CL_OP_GET_PROGRAM_INFO, prog, CL_PROGRAM_BINARIES); OK(r, "binary");
    CHECK(r.n == bsz && bsz > 8, "binary payload %u vs sizes %llu", r.n, (unsigned long long)bsz);
    { unsigned char *bin = r.out; size_t bn = r.n;
      struct R r2; CALLP(r2, VIM_CL_OP_CREATE_PROGRAM_BINARY, bin, bn, ctx, dev); OK(r2, "program from own binary"); uint64_t pb = r2.res[0]; rfree(&r2);
      uint64_t pl[1] = { dev };
      CALLP(r2, VIM_CL_OP_BUILD_PROGRAM, pl, 8, pb, 1); OK(r2, "build binary program"); rfree(&r2);
      CALLP(r2, VIM_CL_OP_CREATE_KERNEL, "vadd", 4, pb); OK(r2, "kernel from binary"); uint64_t kb = r2.res[0]; rfree(&r2);
      uint64_t evil = 0x4141414141414141ull;
      CALLP(r2, VIM_CL_OP_SET_KERNEL_ARG, &evil, 8, kb, 0, VIM_CL_ARG_VALUE, 8);
      printf("  binary-program kernel arg 0 as VALUE(8): %d (arg info %s)\n", r2.status, r2.status == CL_INVALID_ARG_VALUE ? "available" : "not available");
      CHECK(r2.status == CL_INVALID_ARG_VALUE || r2.status == CL_INVALID_ARG_SIZE, "forged pointer into binary kernel refused: %d", r2.status); rfree(&r2);
      bin[bn / 2] ^= 1;
      CALLP(r2, VIM_CL_OP_CREATE_PROGRAM_BINARY, bin, bn, ctx, dev); CHECK(r2.status == CL_INVALID_BINARY, "tampered binary refused %d", r2.status); rfree(&r2);
      CALLP(r2, VIM_CL_OP_CREATE_PROGRAM_BINARY, "garbage-garbage", 15, ctx, dev); CHECK(r2.status == CL_INVALID_BINARY, "garbage binary refused %d", r2.status); rfree(&r2);
    }
    rfree(&r);

    /* events: user event gating */
    CALL(r, VIM_CL_OP_CREATE_USER_EVENT, ctx); OK(r, "user event"); uint64_t ue = r.res[0]; rfree(&r);
    CALL(r, VIM_CL_OP_SET_USER_EVENT_STATUS, ue, CL_COMPLETE); OK(r, "set user event"); rfree(&r);
    CALLP(r, VIM_CL_OP_ENQUEUE_MARKER, &ue, 8, q, 1, 1); OK(r, "marker with wait"); uint64_t me = r.res[0]; rfree(&r);
    CALLP(r, VIM_CL_OP_WAIT_FOR_EVENTS, &me, 8, 1); OK(r, "wait for events"); rfree(&r);
    CALL(r, VIM_CL_OP_WAIT_FOR_EVENTS, 0); CHECK(r.status == CL_INVALID_EVENT, "wait for zero events %d", r.status); rfree(&r);

    /* GL sharing objects must not work without a share group */
    CALL(r, VIM_CL_OP_CREATE_FROM_GL_BUFFER, ctx, CL_MEM_READ_WRITE, 1); CHECK(r.status != CL_SUCCESS, "GL buffer w/o sharing rejected: %d", r.status); rfree(&r);
    CALL(r, 9999); CHECK(r.status == CL_INVALID_OPERATION, "unknown op %d", r.status); rfree(&r);

    CALL(r, VIM_CL_OP_RELEASE_QUEUE, q); OK(r, "release queue"); rfree(&r);
    CALL(r, VIM_CL_OP_RELEASE_PROGRAM, prog); OK(r, "release prog"); rfree(&r);
    CALL(r, VIM_CL_OP_RELEASE_CONTEXT, ctx); OK(r, "release ctx"); rfree(&r);
    /* leave some objects alive: stream teardown must release them */
    CALLP(r, VIM_CL_OP_CREATE_CONTEXT, ctx_devs, 8, 1, 0); rfree(&r);
    close(g_fd);
    pthread_join(th, NULL);
}


/* ---- fuzz: random requests over valid and invalid ids; the executor must neither crash nor desync. */
static uint64_t rng_s = 88172645463325252ull;
static uint64_t rnd(void) { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17; return rng_s; }
static uint64_t pickval(const uint64_t *pool, int np)
{
    static const uint64_t special[] = { 0, 1, 2, 3, 4, 5, 7, 8, 16, 64, 255, 256, 1024, 4096, 1u << 20,
        0x7fffffffull, 0x80000000ull, 0xffffffffull, 0x100000000ull, (uint64_t)1 << 62, (uint64_t)1 << 63, ~0ull };
    switch (rnd() % 6) {
    case 0: case 1: return pool[rnd() % np];
    case 2: return special[rnd() % (sizeof(special) / 8)];
    case 3: return rnd() % 40;
    case 4: return rnd();
    default: return pool[rnd() % np] + (rnd() % 3) - 1;
    }
}
static void fuzz(unsigned ptrsz, int iters)
{
    printf("== fuzz (%d requests, ptr %u, seed %llu)\n", iters, ptrsz, (unsigned long long)rng_s);
    int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv); g_fd = sv[0];
    pthread_t th; pthread_create(&th, NULL, serve_thread, (void *)(intptr_t)sv[1]);
    struct VIMCLHelloHeader h; memset(&h, 0, sizeof(h));
    h.op = VIM_CL_HELLO; h.args[0] = VIM_CL_WIRE_MAGIC; h.args[1] = VIM_CL_WIRE_VERSION; h.args[2] = ptrsz;
    struct R r; DGTransfer(g_fd, &h, sizeof(h), 1); DGTransfer(g_fd, &r.r, sizeof(r.r), 0);
    if (r.r.status || !r.r.results[2]) { g_fail++; printf("  FAIL fuzz hello\n"); return; }
    uint64_t pool[24]; int np = 0;
    CALL0(r, VIM_CL_OP_GET_DEVICES); uint64_t dev = ((uint64_t *)r.out)[0]; rfree(&r); pool[np++] = dev;
    uint64_t cd[1] = { dev };
    CALLP(r, VIM_CL_OP_CREATE_CONTEXT, cd, 8, 1, 0); uint64_t ctx = r.res[0]; pool[np++] = ctx; rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_QUEUE, ctx, dev, 0); pool[np++] = r.res[0]; rfree(&r);
    for (int i = 0; i < 3; ++i) { CALL(r, VIM_CL_OP_CREATE_BUFFER, ctx, 0, 4096); pool[np++] = r.res[0]; rfree(&r); }
    { struct { struct VIMCLImageFormatWire f; struct VIMCLImageDescWire d; } ci; memset(&ci, 0, sizeof(ci));
      ci.f.channel_order = CL_RGBA; ci.f.channel_data_type = CL_UNORM_INT8; ci.d.image_type = CL_MEM_OBJECT_IMAGE2D; ci.d.image_width = 16; ci.d.image_height = 16;
      CALLP(r, VIM_CL_OP_CREATE_IMAGE, &ci, sizeof(ci), ctx, 0); pool[np++] = r.res[0]; rfree(&r); }
    CALLP(r, VIM_CL_OP_CREATE_PROGRAM_SOURCE, VADD, strlen(VADD), ctx); uint64_t prog = r.res[0]; pool[np++] = prog; rfree(&r);
    { uint64_t pl[1] = { dev }; CALLP(r, VIM_CL_OP_BUILD_PROGRAM, pl, 8, prog, 1); rfree(&r); }
    CALLP(r, VIM_CL_OP_CREATE_KERNEL, "vadd", 4, prog); pool[np++] = r.res[0]; rfree(&r);
    CALLP(r, VIM_CL_OP_CREATE_KERNEL, "rdimg", 5, prog); pool[np++] = r.res[0]; rfree(&r);
    CALL(r, VIM_CL_OP_CREATE_SAMPLER, ctx, 0, CL_ADDRESS_CLAMP, CL_FILTER_NEAREST); pool[np++] = r.res[0]; rfree(&r);
    CALL(r, VIM_CL_OP_ENQUEUE_MARKER, pool[2], 1, 0); pool[np++] = r.res[0]; rfree(&r);
    static const uint32_t skip[] = { VIM_CL_OP_ENQUEUE_NDRANGE, VIM_CL_OP_ENQUEUE_TASK, VIM_CL_OP_CREATE_USER_EVENT,
        VIM_CL_OP_WAIT_FOR_EVENTS, VIM_CL_OP_FINISH, VIM_CL_OP_RELEASE_QUEUE, VIM_CL_OP_RELEASE_CONTEXT,
        VIM_CL_OP_RELEASE_DEVICE, VIM_CL_OP_RELEASE_PROGRAM, VIM_CL_OP_RELEASE_KERNEL, VIM_CL_OP_RELEASE_MEM,
        VIM_CL_OP_RELEASE_SAMPLER, VIM_CL_OP_RELEASE_EVENT };
    int bad = 0; unsigned long ok_n = 0;
    for (int it = 0; it < iters && !bad; ++it) {
        uint32_t op = 1 + (uint32_t)(rnd() % 110);
        int sk = 0; for (size_t k = 0; k < sizeof(skip) / 4; ++k) sk |= skip[k] == op;
        if (sk) continue;
        uint64_t args[8]; for (int a = 0; a < 8; ++a) args[a] = pickval(pool, np);
        /* keep sizes sane so a lucky valid call does not allocate/enqueue absurd work */
        size_t plen = rnd() % 4 ? rnd() % 200 : rnd() % 3000;
        unsigned char *pl = malloc(plen + 1);
        for (size_t k = 0; k < plen; ++k) pl[k] = (unsigned char)((rnd() & 3) ? 0 : rnd());
        if (plen >= 8 && (rnd() & 1)) { uint64_t v = pool[rnd() % np]; memcpy(pl, &v, 8); }
        if (op == VIM_CL_OP_CREATE_PROGRAM_SOURCE && plen && (rnd() & 1)) { memcpy(pl, "__kernel void z(){}", plen < 19 ? plen : 19); }
        if (call(&r, op, args, 8, pl, plen)) { bad = 1; g_fail++; printf("  FAIL fuzz: connection lost at it=%d op=%u\n", it, op); }
        else if (r.n && r.status != CL_SUCCESS && op != VIM_CL_OP_ENQUEUE_READ_BUFFER) { bad = 1; g_fail++; printf("  FAIL fuzz: error reply with payload op=%u\n", op); }
        else if (r.status == CL_SUCCESS) ok_n++;
        free(pl); rfree(&r);
    }
    CHECK(!bad, "fuzz survived %d requests (%lu returned success)", iters, ok_n);
    close(g_fd); pthread_join(th, NULL);
}

static void bad_hello(uint64_t magic, uint64_t ver, uint64_t ptr, const char *what)
{
    int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    pthread_t th; pthread_create(&th, NULL, serve_thread, (void *)(intptr_t)sv[1]);
    struct VIMCLHelloHeader h; memset(&h, 0, sizeof(h));
    h.op = VIM_CL_HELLO; h.args[0] = magic; h.args[1] = ver; h.args[2] = ptr;
    struct VIMCLResp resp; memset(&resp, 0, sizeof(resp));
    DGTransfer(sv[0], &h, sizeof(h), 1);
    int rc = DGTransfer(sv[0], &resp, sizeof(resp), 0);
    CHECK(rc == 0 && resp.status != CL_SUCCESS, "%s rejected (status %d)", what, resp.status);
    close(sv[0]); pthread_join(th, NULL);
}

int main(void)
{
    printf("== hello validation\n");
    bad_hello(1, VIM_CL_WIRE_VERSION, 8, "bad magic");
    bad_hello(VIM_CL_WIRE_MAGIC, 2, 8, "bad version");
    bad_hello(VIM_CL_WIRE_MAGIC, VIM_CL_WIRE_VERSION, 3, "bad pointer size");
    suite(8);
    suite(4);
    { const char *s = getenv("FUZZ_SEED"); if (s) rng_s = strtoull(s, NULL, 0) | 1;
      const char *n = getenv("FUZZ_ITERS"); int it = n ? atoi(n) : 4000; fuzz(8, it); fuzz(4, it); }
    printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
