/* packet builder for wire commands that carry pointer payloads (args[i] = payload offset + 1) */
#ifndef TEST_PK_H
#define TEST_PK_H
#include "wire.h"
struct pk { uint64_t a[16]; uint32_t n; uint8_t d[1 << 16]; };
static inline void pk_init(struct pk *p) { memset(p->a, 0, sizeof p->a); p->n = 0; }
static inline void pk_ptr(struct pk *p, int idx, const void *data, size_t bytes)
{
    size_t off = (p->n + 7) & ~(size_t)7;
    if (off + bytes > sizeof p->d) abort();
    if (data) memcpy(p->d + off, data, bytes); else memset(p->d + off, 0, bytes);
    p->a[idx] = off + 1; p->n = (uint32_t)(off + bytes);
}
static inline struct DGReply pk_send(struct W *w, uint32_t op, uint32_t ctx, uint32_t flags, struct pk *p, void *out)
{ return w_send(w, op, ctx, flags, p->a, p->d, p->n, out); }
/* gen names via glGen* style op: n at args[0], names at args[1] */
static inline uint32_t w_gen1(struct W *w, uint32_t ctx, uint32_t op)
{
    struct pk p; pk_init(&p); p.a[0] = 1; uint32_t id = 0; pk_ptr(&p, 1, &id, 4);
    uint32_t out[2] = { 0, 0 };
    struct DGReply r = pk_send(w, op, ctx, DG_REPLY, &p, out);
    return r.error ? 0 : out[0];
}
static inline uint32_t w_glerror(struct W *w, uint32_t ctx) { return (uint32_t)w_call(w, ctx, DG_ERROR, 0, 0, 0, 0).result; }
#endif
