/* Logging stub of the VIM in-process executor ABI 2 (hw/display/vim-passthrough-opengl-inprocess.h).
 * NOT a renderer: it records the guest byte stream and replies with EOF, to prove that guest GL traffic
 * reaches the executor boundary of the SnowBridge QEMU device.  Log: $SNOWBRIDGE_STUB_LOG (default stderr).
 * Build: cc -shared -fPIC -o .build/stub-executor.so tests/device/stub-executor.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <sys/uio.h>
#include "../../third_party/vim/vendor/qemu/include/hw/display/vim-passthrough-opengl-inprocess.h"
#include "../../third_party/vim/vendor/qemu/include/hw/display/vim-passthrough-opengl-backing-notify.h"

static FILE *lg; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned live, opened, nwrites; static unsigned long long total;
struct S { unsigned id; unsigned long long bytes; };
static void L(const char *f, ...) { __builtin_va_list a; __builtin_va_start(a, f);
  pthread_mutex_lock(&mu); if (!lg) { const char *p = getenv("SNOWBRIDGE_STUB_LOG"); lg = p ? fopen(p, "a") : stderr; if (!lg) lg = stderr; }
  vfprintf(lg, f, a); fflush(lg); pthread_mutex_unlock(&mu); __builtin_va_end(a); }
static void *op(void) { struct S *s = calloc(1, sizeof *s); pthread_mutex_lock(&mu); s->id = ++opened; live++; pthread_mutex_unlock(&mu);
  L("[stub] open stream %u (live=%u)\n", s->id, live); return s; }
static void dump(struct S *s, const void *p, size_t n) { const unsigned char *b = p; char h[100] = ""; for (size_t i = 0; i < n && i < 32; i++) sprintf(h + strlen(h), "%02x", b[i]);
  s->bytes += n; total += n; nwrites++; L("[stub] stream %u write %zu bytes (total stream %llu): %s%s\n", s->id, n, s->bytes, h, n > 32 ? "..." : ""); }
static ssize_t rd(void *st, void *b, size_t n) { (void)b; (void)n; L("[stub] stream %u read -> EOF\n", ((struct S *)st)->id); return 0; }
static ssize_t wr(void *st, const void *b, size_t n) { dump(st, b, n); return n; }
static ssize_t rdv(void *st, const struct iovec *v, int c) { (void)v; (void)c; return rd(st, 0, 0); }
static ssize_t wrv(void *st, const struct iovec *v, int c) { ssize_t t = 0; for (int i = 0; i < c; i++) { dump(st, v[i].iov_base, v[i].iov_len); t += v[i].iov_len; } return t; }
static int sd(void *st) { L("[stub] stream %u shutdown\n", ((struct S *)st)->id); return 0; }
static int cl(void *st) { L("[stub] stream %u close (%llu bytes)\n", ((struct S *)st)->id, ((struct S *)st)->bytes); pthread_mutex_lock(&mu); live--; pthread_mutex_unlock(&mu); free(st); return 0; }
static unsigned lc(void) { return live; }
static const struct VIMGLInprocessAPI api = { VIM_GL_INPROCESS_ABI, sizeof(api), op, rd, wr, rdv, wrv, sd, cl, lc };
const struct VIMGLInprocessAPI *VIMPassthroughOpenGLInprocessGetAPI(uint32_t abi, uint32_t bytes) {
  if (abi != VIM_GL_INPROCESS_ABI || bytes != sizeof(api)) return NULL; L("[stub] loaded, ABI %u\n", abi); return &api; }
