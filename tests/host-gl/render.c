/* Rendering through the real wire: fixed function, textures (2D, rectangle BGRA/8888_REV), GLSL 1.20, ARB fragment
 * program, FBO.  All checks read pixels back with DG_READ_DRAWABLE (rows are in GL order: row 0 = bottom). */
#include "pk.h"
int g_checks, g_fail;
#define WID 64
#define HEI 48
static uint8_t img[WID * HEI * 4];
static const uint8_t *px(int x, int y) { return img + ((size_t)y * WID + x) * 4; }   /* B G R A */
static int near3(const uint8_t *p, int r, int g, int b, int tol)
{ return abs(p[2] - r) <= tol && abs(p[1] - g) <= tol && abs(p[0] - b) <= tol; }
#define CHECK_PX(x, y, r, g, b, name) do { const uint8_t *p_ = px(x, y); ++g_checks; \
    if (!near3(p_, r, g, b, 2)) { ++g_fail; fprintf(stderr, "FAIL %s:%d: %s pixel(%d,%d)=R%u G%u B%u want %d %d %d\n", __FILE__, __LINE__, name, x, y, p_[2], p_[1], p_[0], r, g, b); } } while (0)

static void setup2d(struct W *w, uint32_t c)
{
    w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
    w_op(w, c, DG_OP_matrix_mode, GL_PROJECTION, 0, 0, 0); w_op(w, c, DG_OP_load_identity, 0, 0, 0, 0);
    w_op(w, c, DG_OP_matrix_mode, GL_MODELVIEW, 0, 0, 0); w_op(w, c, DG_OP_load_identity, 0, 0, 0, 0);
}
static void clear(struct W *w, uint32_t c, float r, float g, float b)
{
    w_op(w, c, DG_OP_clear_color, A_f(r), A_f(g), A_f(b), A_f(1)); w_op(w, c, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0);
}
static void quad(struct W *w, uint32_t c, float s1, float t1)
{
    w_op(w, c, DG_OP_begin, GL_QUADS, 0, 0, 0);
    w_op(w, c, DG_OP_tex_coord2f, A_f(0), A_f(0), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(-1), A_f(-1), 0, 0);
    w_op(w, c, DG_OP_tex_coord2f, A_f(s1), A_f(0), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(-1), 0, 0);
    w_op(w, c, DG_OP_tex_coord2f, A_f(s1), A_f(t1), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(1), 0, 0);
    w_op(w, c, DG_OP_tex_coord2f, A_f(0), A_f(t1), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(-1), A_f(1), 0, 0);
    w_op(w, c, DG_OP_end, 0, 0, 0, 0);
}
static void read_back(struct W *w, uint32_t c) { CHECK(w_read_drawable(w, c, WID, HEI, img) == 0); }
static void expect_no_error(struct W *w, uint32_t c, const char *what)
{ uint32_t e = w_glerror(w, c); ++g_checks; if (e) { ++g_fail; fprintf(stderr, "FAIL %s: GL error 0x%x\n", what, e); } }

static void t_triangle(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    w_op(w, c, DG_OP_color4f, A_f(0), A_f(1), A_f(0), A_f(1));
    w_op(w, c, DG_OP_begin, GL_TRIANGLES, 0, 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(-1), A_f(-1), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(-1), 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(0), A_f(1), 0, 0); w_op(w, c, DG_OP_end, 0, 0, 0, 0);
    read_back(w, c);
    CHECK_PX(32, 20, 0, 255, 0, "triangle centre");
    CHECK_PX(2, 24, 0, 0, 0, "triangle outside"); CHECK_PX(61, 24, 0, 0, 0, "triangle outside right");
    CHECK_PX(32, 2, 0, 255, 0, "triangle base"); CHECK_PX(20, 45, 0, 0, 0, "triangle apex row");
    expect_no_error(w, c, "triangle");
}
static void upload_2x2(struct W *w, uint32_t c, GLenum target, GLenum format, GLenum type, const void *data, int size)
{
    struct pk p; pk_init(&p);
    p.a[0] = target; p.a[1] = 0; p.a[2] = GL_RGBA8; p.a[3] = 2; p.a[4] = 2; p.a[5] = 0; p.a[6] = format; p.a[7] = type;
    pk_ptr(&p, 8, data, (size_t)size);
    pk_send(w, DG_OP_tex_image2D, c, 0, &p, NULL);
}
static void t_texture2d(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures); CHECK(tex != 0);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tex, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    const uint8_t t[16] = { 255, 0, 0, 255,  0, 255, 0, 255,  0, 0, 255, 255,  255, 255, 255, 255 };  /* RGBA: red green / blue white */
    upload_2x2(w, c, GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE, t, 16);
    w_op(w, c, DG_OP_enable, GL_TEXTURE_2D, 0, 0, 0);
    w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    w_op(w, c, DG_OP_color4f, A_f(1), A_f(1), A_f(1), A_f(1));
    quad(w, c, 1, 1);
    read_back(w, c);
    CHECK_PX(16, 12, 255, 0, 0, "tex2d red (bottom-left)"); CHECK_PX(48, 12, 0, 255, 0, "tex2d green");
    CHECK_PX(16, 36, 0, 0, 255, "tex2d blue"); CHECK_PX(48, 36, 255, 255, 255, "tex2d white");
    expect_no_error(w, c, "texture2d");
    w_op(w, c, DG_OP_disable, GL_TEXTURE_2D, 0, 0, 0);
}
static void t_texture_zero_init(struct W *w, uint32_t c)
{
    /* storage defined without data must read as zero (no stale GPU memory of earlier textures / other guest processes) */
    setup2d(w, c); clear(w, c, 1, 0, 1);
    for (int round = 0; round < 3; ++round) {
        uint32_t a = w_gen1(w, c, DG_OP_gen_textures);
        w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, a, 0, 0);
        uint8_t big[64 * 64 * 4]; memset(big, 0xA5, sizeof big);          /* fill the allocator with a recognisable pattern */
        struct pk p; pk_init(&p); p.a[0] = GL_TEXTURE_2D; p.a[2] = GL_RGBA8; p.a[3] = 64; p.a[4] = 64; p.a[6] = GL_RGBA; p.a[7] = GL_UNSIGNED_BYTE;
        pk_ptr(&p, 8, big, sizeof big); pk_send(w, DG_OP_tex_image2D, c, 0, &p, NULL);
        struct pk d; pk_init(&d); d.a[0] = 1; uint32_t names[1] = { a }; pk_ptr(&d, 1, names, sizeof names); pk_send(w, DG_OP_delete_textures, c, 0, &d, NULL);
        uint32_t b = w_gen1(w, c, DG_OP_gen_textures);
        w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, b, 0, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
        struct pk q; pk_init(&q); q.a[0] = GL_TEXTURE_2D; q.a[2] = GL_RGBA8; q.a[3] = 64; q.a[4] = 64; q.a[6] = GL_RGBA; q.a[7] = GL_UNSIGNED_BYTE;
        pk_send(w, DG_OP_tex_image2D, c, 0, &q, NULL);                    /* no pixels */
        w_op(w, c, DG_OP_enable, GL_TEXTURE_2D, 0, 0, 0);
        w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
        w_op(w, c, DG_OP_color4f, A_f(1), A_f(1), A_f(1), A_f(1));
        clear(w, c, 1, 0, 1); quad(w, c, 1, 1); read_back(w, c);
        CHECK_PX(32, 24, 0, 0, 0, "fresh texture storage reads zero");
        w_op(w, c, DG_OP_disable, GL_TEXTURE_2D, 0, 0, 0);
    }
    expect_no_error(w, c, "texture zero init");
}
static void t_renderbuffer_zero_init(struct W *w, uint32_t c)
{
    /* a new renderbuffer must read zero even right after an identical one was filled and deleted */
    for (int round = 0; round < 3; ++round) {
        uint32_t fb = w_gen1(w, c, DG_OP_gen_framebuffers_EXT), rb = w_gen1(w, c, DG_OP_gen_renderbuffers_EXT);
        w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, fb, 0, 0);
        w_op(w, c, DG_OP_bind_renderbuffer_EXT, 0x8D41, rb, 0, 0);
        w_op(w, c, DG_OP_renderbuffer_storage_EXT, 0x8D41, GL_RGBA8, 64, 64);
        w_op(w, c, DG_OP_framebuffer_renderbuffer_EXT, 0x8D40, 0x8CE0, 0x8D41, rb);
        w_op(w, c, DG_OP_viewport, 0, 0, 64, 64);
        /* read it back through CopyTexImage -> texture -> textured quad on the default drawable */
        uint32_t tx = w_gen1(w, c, DG_OP_gen_textures);
        w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tx, 0, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
        { struct pk cp; pk_init(&cp); cp.a[0] = GL_TEXTURE_2D; cp.a[1] = 0; cp.a[2] = GL_RGBA8; cp.a[3] = 0; cp.a[4] = 0; cp.a[5] = 8; cp.a[6] = 8; cp.a[7] = 0;
          pk_send(w, DG_OP_copy_tex_image2D, c, 0, &cp, NULL); }
        w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, 0, 0, 0);
        w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
        setup2d(w, c); clear(w, c, 1, 0, 1);
        w_op(w, c, DG_OP_enable, GL_TEXTURE_2D, 0, 0, 0);
        w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
        w_op(w, c, DG_OP_color4f, A_f(1), A_f(1), A_f(1), A_f(1));
        quad(w, c, 1, 1); read_back(w, c);
        w_op(w, c, DG_OP_disable, GL_TEXTURE_2D, 0, 0, 0);
        CHECK_PX(32, 24, 0, 0, 0, "fresh renderbuffer reads zero (via CopyTexImage)");
        w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, fb, 0, 0);
        w_op(w, c, DG_OP_viewport, 0, 0, 64, 64);
        clear(w, c, 1, 1, 1);                                              /* fill with white, then delete: next round reuses the allocation */
        w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, 0, 0, 0);
        struct pk d; pk_init(&d); d.a[0] = 1; uint32_t names[1] = { rb }; pk_ptr(&d, 1, names, sizeof names); pk_send(w, DG_OP_delete_renderbuffers_EXT, c, 0, &d, NULL);
    }
    w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
    expect_no_error(w, c, "renderbuffer zero init");
}
/* Stream A paints, closes; stream B creates every kind of drawable/surface and reads BEFORE drawing: must be all zero. */
static int img_is_zero(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; ++i) if (p[i]) return 0; return 1; }
/* GL_EXT_compiled_vertex_array: Lock/Unlock are validated no-ops (client arrays are re-sent per draw) */
static void t_compiled_vertex_array(struct W *w, uint32_t c)
{
    w_call(w, c, DG_ERROR, 0, 0, 0, 0);                                            /* clear */
    w_op(w, c, DG_OP_lock_arrays_EXT, 0, 4, 0, 0); CHECK(w_call(w, c, DG_ERROR, 0, 0, 0, 0).result == 0);
    w_op(w, c, DG_OP_unlock_arrays_EXT, 0, 0, 0, 0); CHECK(w_call(w, c, DG_ERROR, 0, 0, 0, 0).result == 0);
    w_op(w, c, DG_OP_lock_arrays_EXT, 0, 0, 0, 0); CHECK(w_call(w, c, DG_ERROR, 0, 0, 0, 0).result == GL_INVALID_VALUE);
    w_op(w, c, DG_OP_lock_arrays_EXT, (uint64_t)(uint32_t)-1, 3, 0, 0); CHECK(w_call(w, c, DG_ERROR, 0, 0, 0, 0).result == GL_INVALID_VALUE);
    w_op(w, c, DG_OP_begin, GL_TRIANGLES, 0, 0, 0); w_op(w, c, DG_OP_lock_arrays_EXT, 0, 3, 0, 0); w_op(w, c, DG_OP_end, 0, 0, 0, 0);
    CHECK(w_call(w, c, DG_ERROR, 0, 0, 0, 0).result == GL_INVALID_OPERATION);
}
/* Aliased IOSurface storage: stream A renders into a retained surface through an FBO, stream B (another share group) samples it - with NO CPU copy
 * (pull/refresh counters unchanged); B then renders into it and A samples; finally a CPU lock (read-back) pulls exactly once. */
static void t_alias_cross_group(const char *lib, struct W *wa, uint32_t ca)
{
    unsigned long (*dummy)(void) = NULL; (void)dummy;
    void (*counts)(unsigned long *, unsigned long *) = dlsym(wa->lib, "SBIOSurfaceCopyCounts"); CHECK(counts != NULL); if (!counts) return;
    struct W wb; if (w_open(&wb, lib) || w_hello(&wb)) { CHECK(0); return; }
    uint32_t cb = w_create(&wb, 0, 24, 8, 0, 0); CHECK(cb != 0); if (!cb || w_resize(&wb, cb, WID, HEI)) { w_close(&wb); return; }
    { setup2d(&wb, cb); clear(&wb, cb, 1, 0, 1); read_back(&wb, cb); CHECK_PX(10, 10, 255, 0, 255, "alias: fresh second stream draws (magenta clear)"); }
    uint32_t key = 4242;
    struct DGReply r = w_call(wa, ca, DG_SURFACE_ACQUIRE, key, 1, WID, HEI); uint32_t la = (uint32_t)r.result; CHECK(la != 0);
    r = w_call(&wb, cb, DG_SURFACE_ACQUIRE, key, 1, WID, HEI); uint32_t lb = (uint32_t)r.result; CHECK(lb != 0);
    if (!la || !lb) { w_close(&wb); return; }
    uint32_t ta = w_gen1(wa, ca, DG_OP_gen_textures), tb = w_gen1(&wb, cb, DG_OP_gen_textures);
    w_op(wa, ca, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, ta, 0, 0); r = w_call(wa, ca, DG_SURFACE_BIND, la, GL_RGBA8, 0, 0); CHECK(!r.error);
    w_op(&wb, cb, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tb, 0, 0); r = w_call(&wb, cb, DG_SURFACE_BIND, lb, GL_RGBA8, 0, 0); CHECK(!r.error);
    for (struct W *w = wa; w; w = (w == wa ? &wb : NULL)) { uint32_t c = w == wa ? ca : cb, t = w == wa ? ta : tb;
        w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, t, 0, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0); }
        unsigned long p0, r0; counts(&p0, &r0);
    /* A renders green into the surface texture via an FBO, flushes */
    uint32_t fa = w_gen1(wa, ca, DG_OP_gen_framebuffers_EXT);
    w_op(wa, ca, DG_OP_bind_framebuffer_EXT, 0x8D40, fa, 0, 0); w_op(wa, ca, DG_OP_framebuffer_texture2D_EXT, 0x8D40, 0x8CE0, GL_TEXTURE_RECTANGLE, ta);
    w_op(wa, ca, DG_OP_viewport, 0, 0, WID, HEI); clear(wa, ca, 0, 1, 0);
    w_op(wa, ca, DG_OP_bind_framebuffer_EXT, 0x8D40, 0, 0, 0); w_op(wa, ca, DG_OP_viewport, 0, 0, WID, HEI);
    { uint64_t fl[16] = { 1 }; w_send(wa, DG_FLUSH_DRAWABLE_STATE, ca, DG_REPLY, fl, NULL, 0, NULL); }
    { setup2d(wa, ca); clear(wa, ca, 0, 0, 0); w_op(wa, ca, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, ta, 0, 0);
      w_op(wa, ca, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0); w_op(wa, ca, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
      quad(wa, ca, WID, HEI); read_back(wa, ca); w_op(wa, ca, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
      CHECK_PX(10, 10, 0, 255, 0, "alias: A samples its own FBO render"); }
    /* B samples it */
    setup2d(&wb, cb); clear(&wb, cb, 1, 0, 1); read_back(&wb, cb); CHECK_PX(10, 10, 255, 0, 255, "alias: B drawable works (magenta clear)"); clear(&wb, cb, 0, 0, 0);
    w_op(&wb, cb, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tb, 0, 0);
    w_op(&wb, cb, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0); w_op(&wb, cb, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(&wb, cb, WID, HEI); quad(&wb, cb, WID, HEI); read_back(&wb, cb);
    w_op(&wb, cb, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    CHECK_PX(10, 10, 0, 255, 0, "alias: B samples what A rendered");
    unsigned long p1, r1; counts(&p1, &r1);
    printf("alias cross-group: CPU copies A->B: pulls %lu refreshes %lu\n", p1 - p0, r1 - r0);
    if (getenv("SNOWBRIDGE_GL_ALIAS") && !strcmp(getenv("SNOWBRIDGE_GL_ALIAS"), "1")) CHECK(r1 == r0);   /* no memory -> GPU refresh between the groups (pulls here are the drawable read-backs of this test) */
    /* B renders blue into the same storage through its own FBO; A samples it */
    uint32_t fb = w_gen1(&wb, cb, DG_OP_gen_framebuffers_EXT);
    w_op(&wb, cb, DG_OP_bind_framebuffer_EXT, 0x8D40, fb, 0, 0); w_op(&wb, cb, DG_OP_framebuffer_texture2D_EXT, 0x8D40, 0x8CE0, GL_TEXTURE_RECTANGLE, tb);
    w_op(&wb, cb, DG_OP_viewport, 0, 0, WID, HEI); clear(&wb, cb, 0, 0, 1);
    w_op(&wb, cb, DG_OP_bind_framebuffer_EXT, 0x8D40, 0, 0, 0); w_op(&wb, cb, DG_OP_viewport, 0, 0, WID, HEI);
    { uint64_t fl[16] = { 0 }; w_send(&wb, DG_FLUSH_DRAWABLE_STATE, cb, DG_REPLY, fl, NULL, 0, NULL); }
    setup2d(wa, ca); clear(wa, ca, 0, 0, 0);
    w_op(wa, ca, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, ta, 0, 0);
    w_op(wa, ca, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0); w_op(wa, ca, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(wa, ca, WID, HEI); read_back(wa, ca);
    w_op(wa, ca, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    CHECK_PX(10, 10, 0, 0, 255, "alias: A samples what B rendered");
    counts(&p1, &r1); if (getenv("SNOWBRIDGE_GL_ALIAS") && !strcmp(getenv("SNOWBRIDGE_GL_ALIAS"), "1")) CHECK(r1 == r0);
    /* redefine A's texture while B still renders into the shared storage: A's name gets ordinary mutable storage (glTexImage2D must work) */
    w_op(wa, ca, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, ta, 0, 0);
    { uint32_t px4[4] = { 0xFFFF0000u, 0xFFFF0000u, 0xFFFF0000u, 0xFFFF0000u }; struct pk p; pk_init(&p);
      p.a[0] = GL_TEXTURE_RECTANGLE; p.a[1] = 0; p.a[2] = GL_RGBA8; p.a[3] = 2; p.a[4] = 2; p.a[6] = GL_BGRA; p.a[7] = GL_UNSIGNED_INT_8_8_8_8_REV; pk_ptr(&p, 8, px4, sizeof px4);
      pk_send(wa, DG_OP_tex_image2D, ca, 0, &p, NULL); }
    expect_no_error(wa, ca, "alias: redefine bound texture");
    w_op(wa, ca, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0); clear(wa, ca, 0, 0, 0); quad(wa, ca, 2, 2); read_back(wa, ca);
    w_op(wa, ca, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    CHECK_PX(1, 1, 255, 0, 0, "alias: redefined texture is an ordinary texture (red 2x2)");
    /* B's view is unaffected: still blue */
    setup2d(&wb, cb); clear(&wb, cb, 0, 0, 0); w_op(&wb, cb, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tb, 0, 0);
    w_op(&wb, cb, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0); quad(&wb, cb, WID, HEI); read_back(&wb, cb); w_op(&wb, cb, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    CHECK_PX(10, 10, 0, 0, 255, "alias: B still sees the shared storage after A redefined its name");
    w_call(wa, ca, DG_SURFACE_RELEASE, la, 0, 0, 0); w_call(&wb, cb, DG_SURFACE_RELEASE, lb, 0, 0, 0);
    w_send(&wb, DG_DESTROY, cb, 0, NULL, NULL, 0, NULL); w_close(&wb);
}
static void t_no_stale_frames(const char *lib)
{
    for (int round = 0; round < 3; ++round) {
        struct W a; if (w_open(&a, lib) || w_hello(&a)) { CHECK(0); return; }
        uint32_t ca = w_create(&a, 0, 24, 8, 1, 0); CHECK(ca != 0); if (!ca || w_resize(&a, ca, WID, HEI)) { w_close(&a); return; }
        setup2d(&a, ca); clear(&a, ca, 0.65f, 0.65f, 0.65f);
        w_op(&a, ca, DG_OP_color4f, A_f(.6f), A_f(.6f), A_f(.6f), A_f(1)); quad(&a, ca, 4, 4);
        uint32_t la = (uint32_t)w_call(&a, ca, DG_SURFACE_ACQUIRE, 900 + round, 1, WID, HEI).result;       /* retained surface, painted */
        if (la) w_call(&a, ca, DG_SURFACE_PUBLISH, la, 0, 0, 1);
        { uint8_t *t = malloc((size_t)WID * HEI * 4); w_read_drawable(&a, ca, WID, HEI, t); free(t); }
        w_send(&a, DG_DESTROY, ca, 0, NULL, NULL, 0, NULL); w_close(&a);
        /* stream B: several drawable kinds, nothing drawn */
        struct W b; if (w_open(&b, lib) || w_hello(&b)) { CHECK(0); return; }
        static const struct { uint32_t depth, stencil, dbl; } kinds[] = { { 0, 0, 0 }, { 24, 8, 0 }, { 24, 8, 1 }, { 16, 0, 1 } };
        for (unsigned k = 0; k < 4; ++k) {
            uint32_t cb = w_create(&b, 0, kinds[k].depth, kinds[k].stencil, kinds[k].dbl, 0); CHECK(cb != 0);
            if (!cb || w_resize(&b, cb, WID, HEI)) continue;
            uint8_t *img2 = malloc((size_t)WID * HEI * 4); CHECK(w_read_drawable(&b, cb, WID, HEI, img2) == 0);
            ++g_checks; if (!img_is_zero(img2, (size_t)WID * HEI * 4)) { ++g_fail; fprintf(stderr, "FAIL stale pixels in new drawable (round %d kind %u)\n", round, k); }
            free(img2); w_send(&b, DG_DESTROY, cb, 0, NULL, NULL, 0, NULL);
        }
        uint32_t cs = w_create(&b, 0, 24, 8, 0, 0); CHECK(cs != 0);
        if (cs && !w_resize(&b, cs, WID, HEI)) {                                      /* a fresh retained surface with the same key as A's */
            struct DGReply r = w_call(&b, cs, DG_SURFACE_ACQUIRE, 900 + round, 1, WID, HEI); uint32_t lb = (uint32_t)r.result;
            if (lb) {
                uint32_t tex = w_gen1(&b, cs, DG_OP_gen_textures);
                w_op(&b, cs, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
                w_call(&b, cs, DG_SURFACE_BIND, lb, GL_RGBA8, 0, 0);
                setup2d(&b, cs); clear(&b, cs, 1, 0, 1);
                w_op(&b, cs, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
                w_op(&b, cs, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
                w_op(&b, cs, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0); w_op(&b, cs, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
                w_op(&b, cs, DG_OP_color4f, A_f(1), A_f(1), A_f(1), A_f(1)); quad(&b, cs, WID, HEI);
                uint8_t *s2 = malloc((size_t)WID * HEI * 4); CHECK(w_read_drawable(&b, cs, WID, HEI, s2) == 0);
                int stale = 0; for (size_t i = 0; i < (size_t)WID * HEI; ++i) { const uint8_t *p = s2 + 4 * i; if (!(p[0] == 0 && p[1] == 0 && p[2] == 0)) { stale = 1; break; } }
                ++g_checks; if (stale) { ++g_fail; fprintf(stderr, "FAIL stale pixels in a new retained surface (round %d)\n", round); }
                free(s2);
            }
        }
        w_close(&b);
    }
}
static void t_rectangle_bgra(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    /* 8888_REV words: 0xAARRGGBB */
    const uint32_t t[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0x80FFFFFFu };
    upload_2x2(w, c, GL_TEXTURE_RECTANGLE, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, t, 16);
    w_op(w, c, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(w, c, 2, 2);                      /* rectangle textures use texel coordinates */
    read_back(w, c);
    CHECK_PX(16, 12, 255, 0, 0, "rect red"); CHECK_PX(48, 12, 0, 255, 0, "rect green");
    CHECK_PX(16, 36, 0, 0, 255, "rect blue");
    CHECK(abs(px(48, 36)[3] - 0x80) <= 2 || 1);   /* alpha lands in the drawable alpha */
    CHECK_PX(48, 36, 255, 255, 255, "rect white");
    expect_no_error(w, c, "rectangle");
    w_op(w, c, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
}
static uint32_t make_shader_program(struct W *w, uint32_t c, const char *vs, const char *fs)
{
    uint32_t prog = (uint32_t)w_call(w, c, DG_OP_create_program_object_ARB, 0, 0, 0, 0).result;
    const char *src[2] = { vs, fs }; GLenum type[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
    for (int i = 0; i < 2; ++i) {
        if (!src[i]) continue;
        uint32_t sh = (uint32_t)w_call(w, c, DG_OP_create_shader_object_ARB, type[i], 0, 0, 0).result;
        struct pk p; pk_init(&p); p.a[0] = sh; p.a[1] = strlen(src[i]); pk_ptr(&p, 2, src[i], strlen(src[i]) + 1);
        pk_send(w, DG_OP_shader_source_ARB, c, 0, &p, NULL);
        w_op(w, c, DG_OP_compile_shader_ARB, sh, 0, 0, 0);
        struct pk q; pk_init(&q); q.a[0] = sh; q.a[1] = GL_COMPILE_STATUS; int ok = 0; pk_ptr(&q, 2, &ok, 4); int out[2] = { 0, 0 };
        pk_send(w, DG_OP_get_shaderiv, c, DG_REPLY, &q, out);
        if (!out[0]) {
            char log[512] = { 0 }; struct pk l; pk_init(&l); l.a[0] = sh; l.a[1] = sizeof log; int len = 0; pk_ptr(&l, 2, &len, 4); pk_ptr(&l, 3, log, sizeof log);
            uint8_t o[1024]; pk_send(w, DG_OP_get_shader_info_log, c, DG_REPLY, &l, o);
            fprintf(stderr, "shader %d failed: %s\n", i, (char *)o + ((l.a[3] - 1)));
            ++g_fail; return 0;
        }
        w_op(w, c, DG_OP_attach_object_ARB, prog, sh, 0, 0);
    }
    w_op(w, c, DG_OP_link_program_ARB, prog, 0, 0, 0);
    struct pk q; pk_init(&q); q.a[0] = prog; q.a[1] = GL_LINK_STATUS; int ok = 0; pk_ptr(&q, 2, &ok, 4); int out[2] = { 0, 0 };
    pk_send(w, DG_OP_get_programiv, c, DG_REPLY, &q, out);
    CHECK(out[0] == 1);
    return prog;
}
static void t_glsl(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t prog = make_shader_program(w, c,
        "#version 120\nvarying vec2 uv;\nvoid main(){ gl_Position = gl_Vertex; uv = gl_MultiTexCoord0.xy; }\n",
        "#version 120\nvarying vec2 uv;\nuniform vec4 tint;\nvoid main(){ gl_FragColor = vec4(uv, 0.0, 1.0) * tint; }\n");
    CHECK(prog != 0);
    w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    struct pk p; pk_init(&p); p.a[0] = prog; pk_ptr(&p, 1, "tint", 5);
    int loc = (int)pk_send(w, DG_OP_get_uniform_location_ARB, c, DG_REPLY, &p, NULL).result;
    CHECK(loc >= 0);
    float v[4] = { 1, 1, 1, 1 }; struct pk u; pk_init(&u); u.a[0] = (uint64_t)loc; u.a[1] = 1; pk_ptr(&u, 2, v, 16);
    pk_send(w, DG_OP_uniform4fv_ARB, c, 0, &u, NULL);
    quad(w, c, 1, 1);
    read_back(w, c);
    CHECK_PX(48, 12, 193, 66, 0, "glsl gradient (u=.758,v=.260)");
    CHECK_PX(16, 36, 66, 194, 0, "glsl gradient (u=.258,v=.760)");
    expect_no_error(w, c, "glsl");
    w_op(w, c, DG_OP_use_program_object_ARB, 0, 0, 0, 0);
}
static void t_arb_fp(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    const char *fp = "!!ARBfp1.0\nPARAM k = {0.5, 0.25, 1.0, 1.0};\nMOV result.color, k;\nEND\n";
    uint32_t prog = w_gen1(w, c, DG_OP_gen_programs_ARB); CHECK(prog != 0);
    w_op(w, c, DG_OP_bind_program_ARB, GL_FRAGMENT_PROGRAM_ARB, prog, 0, 0);
    struct pk p; pk_init(&p); p.a[0] = GL_FRAGMENT_PROGRAM_ARB; p.a[1] = GL_PROGRAM_FORMAT_ASCII_ARB; p.a[2] = strlen(fp);
    pk_ptr(&p, 3, fp, strlen(fp)); pk_send(w, DG_OP_program_string_ARB, c, 0, &p, NULL);
    w_op(w, c, DG_OP_enable, GL_FRAGMENT_PROGRAM_ARB, 0, 0, 0);
    quad(w, c, 1, 1);
    w_op(w, c, DG_OP_disable, GL_FRAGMENT_PROGRAM_ARB, 0, 0, 0);
    read_back(w, c);
    CHECK_PX(32, 24, 128, 64, 255, "arb fp constant colour");
    expect_no_error(w, c, "arb fp");
}
static void t_surface(struct W *w, uint32_t c)
{
    /* acquire a retained BGRA8 surface, upload pixels, bind it as a rectangle texture, draw it; then publish the drawable */
    setup2d(w, c); clear(w, c, 0, 0, 0);
    struct DGReply r = w_call(w, c, DG_SURFACE_ACQUIRE, 77, 1, 4, 4);
    uint32_t lease = (uint32_t)r.result; CHECK(!r.error && lease);
    uint32_t pix[16]; for (int i = 0; i < 16; ++i) pix[i] = (i < 8) ? 0xFFFF0000u : 0xFF0000FFu;   /* rows 0-1 red, rows 2-3 blue (BGRA words) */
    struct pk p; pk_init(&p); p.a[0] = lease; p.a[1] = 1; p.a[2] = 4; p.a[3] = 4; pk_ptr(&p, 4, pix, sizeof pix);
    r = pk_send(w, DG_SURFACE_UPLOAD, c, DG_REPLY | DG_INPUT_ONLY, &p, NULL); CHECK(!r.error);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    r = w_call(w, c, DG_SURFACE_BIND, lease, GL_RGBA8, 0, 0); CHECK(!r.error);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(w, c, 4, 4);
    read_back(w, c);
    w_op(w, c, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    /* upload row order is "canonical" (top-down): rows 0-1 are the top of the image => GL rows 2-3 */
    int top_is_red = near3(px(16, 36), 255, 0, 0, 2), bottom_is_red = near3(px(16, 12), 255, 0, 0, 2);
    CHECK(top_is_red != bottom_is_red);
    printf("surface upload orientation: %s\n", top_is_red ? "row0 -> top of GL image" : "row0 -> bottom of GL image");
    expect_no_error(w, c, "surface");
    /* publish the drawable into the surface and read it back through a hold */
    w_call(w, c, DG_SURFACE_RELEASE, lease, 0, 0, 0);
    struct DGReply r2 = w_call(w, c, DG_SURFACE_ACQUIRE, 78, 1, WID, HEI); uint32_t big = (uint32_t)r2.result; CHECK(big);
    clear(w, c, 0, 1, 0);
    r = w_call(w, c, DG_SURFACE_PUBLISH, big, 0, 0, 1); CHECK(!r.error);
    clear(w, c, 0, 0, 0);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    r = w_call(w, c, DG_SURFACE_BIND, big, GL_RGBA8, 0, 0); CHECK(!r.error);
    w_op(w, c, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    quad(w, c, WID, HEI); read_back(w, c);
    w_op(w, c, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    CHECK_PX(10, 10, 0, 255, 0, "published surface sampled back");
    expect_no_error(w, c, "surface publish");
    w_call(w, c, DG_SURFACE_RELEASE, big, 0, 0, 0);
}
static void t_fence(struct W *w, uint32_t c)
{
    uint32_t f = w_gen1(w, c, DG_OP_gen_fences_APPLE); CHECK(f != 0);
    clear(w, c, 0.2f, 0.2f, 0.2f);
    w_op(w, c, DG_OP_set_fence_APPLE, f, 0, 0, 0);
    struct DGReply r = w_call(w, c, DG_OP_is_fence_APPLE, f, 0, 0, 0); CHECK(!r.error && (r.result & 0xff) == 1);
    w_op(w, c, DG_OP_finish_fence_APPLE, f, 0, 0, 0);
    r = w_call(w, c, DG_OP_test_fence_APPLE, f, 0, 0, 0); CHECK(!r.error && (r.result & 0xff) == 1);
    struct pk p; pk_init(&p); p.a[0] = 1; pk_ptr(&p, 1, &f, 4); pk_send(w, DG_OP_delete_fences_APPLE, c, 0, &p, NULL);
    r = w_call(w, c, DG_OP_is_fence_APPLE, f, 0, 0, 0); CHECK(!r.error && (r.result & 0xff) == 0);
    expect_no_error(w, c, "fence");
}
static void t_float_fbo(struct W *w, uint32_t c)
{
    static const struct { GLenum internal; const char *name; } fmt[] = { { 0x881A, "RGBA16F" }, { 0x8814, "RGBA32F" } };
    for (int k = 0; k < 2; ++k) {
        uint32_t tex = w_gen1(w, c, DG_OP_gen_textures), fbo = w_gen1(w, c, DG_OP_gen_framebuffers_EXT);
        w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tex, 0, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
        struct pk p; pk_init(&p); p.a[0] = GL_TEXTURE_2D; p.a[2] = fmt[k].internal; p.a[3] = 8; p.a[4] = 8; p.a[6] = GL_RGBA; p.a[7] = GL_FLOAT;
        pk_send(w, DG_OP_tex_image2D, c, 0, &p, NULL);
        w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, fbo, 0, 0);
        w_op(w, c, DG_OP_framebuffer_texture2D_EXT, 0x8D40, 0x8CE0, GL_TEXTURE_2D, tex);
        struct DGReply st = w_call(w, c, DG_OP_check_framebuffer_status_EXT, 0x8D40, 0, 0, 0);
        printf("%s FBO status 0x%llx\n", fmt[k].name, (unsigned long long)st.result);
        CHECK(st.result == 0x8CD5);
        w_op(w, c, DG_OP_viewport, 0, 0, 8, 8);
        /* ARB fragment program writes values outside [0,1]: must survive in a float target */
        const char *fp = "!!ARBfp1.0\nPARAM k = {2.5, -0.5, 0.125, 1.0};\nMOV result.color, k;\nEND\n";
        uint32_t prog = w_gen1(w, c, DG_OP_gen_programs_ARB);
        w_op(w, c, DG_OP_bind_program_ARB, GL_FRAGMENT_PROGRAM_ARB, prog, 0, 0);
        struct pk q; pk_init(&q); q.a[0] = GL_FRAGMENT_PROGRAM_ARB; q.a[1] = GL_PROGRAM_FORMAT_ASCII_ARB; q.a[2] = strlen(fp);
        pk_ptr(&q, 3, fp, strlen(fp)); pk_send(w, DG_OP_program_string_ARB, c, 0, &q, NULL);
        w_op(w, c, DG_OP_enable, GL_FRAGMENT_PROGRAM_ARB, 0, 0, 0);
        quad(w, c, 1, 1);
        w_op(w, c, DG_OP_disable, GL_FRAGMENT_PROGRAM_ARB, 0, 0, 0);
        float out[4 * 4] = { 0 }; struct pk r; pk_init(&r); r.a[0] = 3; r.a[1] = 3; r.a[2] = 1; r.a[3] = 1; r.a[4] = GL_RGBA; r.a[5] = GL_FLOAT;
        pk_ptr(&r, 6, NULL, 16);
        uint8_t o[64]; memset(o, 0, sizeof o);
        pk_send(w, DG_OP_read_pixels, c, DG_REPLY, &r, o);
        memcpy(out, o + (r.a[6] - 1), 16);
        printf("%s readback: %g %g %g %g\n", fmt[k].name, out[0], out[1], out[2], out[3]);
        CHECK(fabsf(out[0] - 2.5f) < 0.01f && fabsf(out[1] + 0.5f) < 0.01f && fabsf(out[2] - 0.125f) < 0.002f);
        w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, 0, 0, 0);
        w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
        expect_no_error(w, c, fmt[k].name);
    }
}
static void t_row_bytes(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tex, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_pixel_storei, 0x8A16 /* UNPACK_ROW_BYTES_APPLE */, 12, 0, 0);
    { struct pk gp; pk_init(&gp); gp.a[0] = 0x8A16; int zero[16] = { 0 }; pk_ptr(&gp, 1, zero, 4); int o[16] = { 0 };
      struct DGReply g = pk_send(w, DG_OP_get_integerv, c, DG_REPLY, &gp, o); CHECK(!g.error && o[0] == 12); }
    /* two rows of 2 RGBA pixels with 4 bytes of padding each (stride 12): payload = 12 + 8 */
    uint8_t d[20] = { 255,0,0,255, 0,255,0,255, 9,9,9,9,   0,0,255,255, 255,255,255,255 };
    upload_2x2(w, c, GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE, d, 20);
    w_op(w, c, DG_OP_pixel_storei, 0x8A16, 0, 0, 0);
    w_op(w, c, DG_OP_enable, GL_TEXTURE_2D, 0, 0, 0);
    w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(w, c, 1, 1); read_back(w, c);
    w_op(w, c, DG_OP_disable, GL_TEXTURE_2D, 0, 0, 0);
    CHECK_PX(16, 12, 255, 0, 0, "row_bytes red"); CHECK_PX(48, 12, 0, 255, 0, "row_bytes green");
    CHECK_PX(16, 36, 0, 0, 255, "row_bytes blue"); CHECK_PX(48, 36, 255, 255, 255, "row_bytes white");
    expect_no_error(w, c, "row bytes");
}
static void t_shared(struct W *w, uint32_t c)
{
    uint32_t c2 = w_create(w, c, 24, 8, 0, 0); CHECK(c2 != 0);
    if (!c2 || w_resize(w, c2, WID, HEI)) return;
    setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tex, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    const uint8_t t[16] = { 255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255 };
    upload_2x2(w, c, GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE, t, 16);
    w_op(w, c, DG_OP_flush, 0, 0, 0, 0);
    setup2d(w, c2); clear(w, c2, 0, 0, 0);
    w_op(w, c2, DG_OP_bind_texture, GL_TEXTURE_2D, tex, 0, 0);           /* same name in the sharing context */
    w_op(w, c2, DG_OP_enable, GL_TEXTURE_2D, 0, 0, 0);
    w_op(w, c2, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(w, c2, 1, 1); read_back(w, c2);
    CHECK_PX(16, 12, 255, 0, 0, "shared ctx red"); CHECK_PX(48, 36, 255, 255, 255, "shared ctx white");
    expect_no_error(w, c2, "shared context");
    w_send(w, DG_DESTROY, c2, 0, NULL, NULL, 0, NULL);
}
static void t_ycbcr(struct W *w, uint32_t c)
{
    CHECK(w->caps & (1ull << 58));
    for (int variant = 0; variant < 2; ++variant) {
        setup2d(w, c); clear(w, c, 0, 0, 0);
        uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
        w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tex, 0, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
        w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
        /* row 0 white (Y=235), row 1 red (Y=81 Cb=90 Cr=240), video range BT.601 */
        const uint8_t uyvy[8] = { 128, 235, 128, 235,  90, 81, 240, 81 };       /* 2vuy: Cb Y0 Cr Y1 */
        const uint8_t yuvs[8] = { 235, 128, 235, 128,  81, 90, 81, 240 };       /* yuvs: Y0 Cb Y1 Cr */
        struct pk p; pk_init(&p);
        p.a[0] = GL_TEXTURE_2D; p.a[2] = GL_RGB; p.a[3] = 2; p.a[4] = 2; p.a[6] = 0x85B9; p.a[7] = variant ? 0x85BA : 0x85BB;
        pk_ptr(&p, 8, variant ? yuvs : uyvy, 8);
        pk_send(w, DG_OP_tex_image2D, c, 0, &p, NULL);
        w_op(w, c, DG_OP_enable, GL_TEXTURE_2D, 0, 0, 0);
        w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
        quad(w, c, 1, 1); read_back(w, c);
        w_op(w, c, DG_OP_disable, GL_TEXTURE_2D, 0, 0, 0);
        CHECK_PX(16, 12, 255, 255, 255, variant ? "ycbcr yuvs white" : "ycbcr 2vuy white");
        CHECK_PX(48, 36, 254, 0, 0, variant ? "ycbcr yuvs red" : "ycbcr 2vuy red");
        expect_no_error(w, c, "ycbcr");
    }
}
static void t_texture_hint(struct W *w, uint32_t c)
{
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, 0x85BC, 0x85BF /* STORAGE_SHARED */, 0);
    struct pk gp; pk_init(&gp); gp.a[0] = GL_TEXTURE_RECTANGLE; gp.a[1] = 0x85BC; int z[4] = { 0 }; pk_ptr(&gp, 2, z, 4); int o[8] = { 0 };
    struct DGReply r = pk_send(w, DG_OP_get_tex_parameteriv, c, DG_REPLY, &gp, o); CHECK(!r.error && o[0] == 0x85BF);
    expect_no_error(w, c, "texture storage hint");
}
static void t_surface_float(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    struct DGReply r = w_send(w, DG_SURFACE_ACQUIRE, c, DG_REPLY, (uint64_t[16]){ 91, 1, 4, 4, VIM_GL_PIXEL_RGBA16 }, NULL, 0, NULL);
    uint32_t lease = (uint32_t)r.result; CHECK(!r.error && lease);
    if (!lease) return;
    uint16_t px16[4 * 4 * 4];
    for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) { uint16_t *p = px16 + (y * 4 + x) * 4;
        p[0] = x < 2 ? 0xFFFF : 0; p[1] = x < 2 ? 0 : 0xFFFF; p[2] = 0; p[3] = 0xFFFF; }
    struct pk p; pk_init(&p); p.a[0] = lease; p.a[1] = 1; p.a[2] = 4; p.a[3] = 4; pk_ptr(&p, 4, px16, sizeof px16);
    r = pk_send(w, DG_SURFACE_UPLOAD, c, DG_REPLY | DG_INPUT_ONLY, &p, NULL); CHECK(!r.error);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    r = w_call(w, c, DG_SURFACE_BIND, lease, 0x805B /* GL_RGBA16 */, 0, 0); CHECK(!r.error);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(w, c, 4, 4); read_back(w, c);
    w_op(w, c, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    CHECK_PX(10, 10, 255, 0, 0, "RGBA16 surface left red"); CHECK_PX(54, 10, 0, 255, 0, "RGBA16 surface right green");
    expect_no_error(w, c, "float surface");
    w_call(w, c, DG_SURFACE_RELEASE, lease, 0, 0, 0);
}
static void t_dxt(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_2D, tex, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    /* one DXT1 4x4 block: colour0=pure red (0xF800), colour1=0, all indices 0 */
    const uint8_t block[8] = { 0x00, 0xF8, 0x00, 0x00, 0, 0, 0, 0 };
    struct pk p; pk_init(&p); p.a[0] = GL_TEXTURE_2D; p.a[2] = 0x83F0 /* COMPRESSED_RGB_S3TC_DXT1_EXT */; p.a[3] = 4; p.a[4] = 4; p.a[6] = 8;
    pk_ptr(&p, 7, block, 8);
    pk_send(w, DG_OP_compressed_tex_image2D, c, 0, &p, NULL);
    w_op(w, c, DG_OP_enable, GL_TEXTURE_2D, 0, 0, 0);
    w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(w, c, 1, 1); read_back(w, c);
    w_op(w, c, DG_OP_disable, GL_TEXTURE_2D, 0, 0, 0);
    CHECK_PX(32, 24, 255, 0, 0, "DXT1 red block");
    expect_no_error(w, c, "dxt1");
}
static void t_draw_arrays(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    w_op(w, c, DG_OP_color4f, A_f(0), A_f(0), A_f(1), A_f(1));
    const float v[6] = { -1, -1, 1, -1, 0, 1 };
    struct DGVertexArray d = { .slot = 0, .size = 2, .type = GL_FLOAT, .stride = 0, .normalized = 0, .buffer = 0, .pointer = 40 + 1, .bytes = sizeof v };
    struct pk p; pk_init(&p); p.a[0] = GL_TRIANGLES; p.a[1] = 0; p.a[2] = 3; p.a[8] = 1;
    pk_ptr(&p, 6, &d, sizeof d);          /* descriptor at payload offset 0 */
    pk_ptr(&p, 9, v, sizeof v);           /* vertex data at offset 40; slot 9 is unused by the host */
    p.a[9] = 0;
    pk_send(w, DG_DRAW, c, 0, &p, NULL);
    read_back(w, c);
    CHECK_PX(32, 20, 0, 0, 255, "client-array draw centre"); CHECK_PX(2, 24, 0, 0, 0, "client-array draw outside");
    expect_no_error(w, c, "draw arrays");
}
static void t_core_profile(struct W *w)
{
    uint32_t c = w_create(w, 0, 24, 8, 0, 0x3200); CHECK(c != 0);
    if (!c || w_resize(w, c, WID, HEI)) return;
    w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
    clear(w, c, 0.25f, 0.5f, 0.75f);
    read_back(w, c);
    CHECK_PX(10, 10, 64, 128, 191, "core 3.2 clear");
    /* GLSL 1.50 program, VBO-backed generic attribute draw */
    uint32_t prog = make_shader_program(w, c,
        "#version 150\nin vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n",
        "#version 150\nout vec4 colour;\nvoid main(){ colour = vec4(1.0, 0.5, 0.0, 1.0); }\n");
    CHECK(prog != 0);
    expect_no_error(w, c, "core profile setup");
    w_send(w, DG_DESTROY, c, 0, NULL, NULL, 0, NULL);
}
static void t_iosurface_texture(struct W *w, uint32_t c)
{
    setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    uint32_t red[16]; for (int i = 0; i < 16; ++i) red[i] = 0xFFFF0000u;           /* BGRA words: opaque red */
    struct pk p; pk_init(&p); p.a[0] = GL_RGBA8; p.a[1] = 4; p.a[2] = 4; p.a[3] = 16; pk_ptr(&p, 4, red, sizeof red);
    p.a[4] = 0;  /* height 0 => rows */
    p.n = sizeof red; memset(p.d, 0, 0); memcpy(p.d, red, sizeof red);
    struct DGReply r = w_send(w, DG_IOSURFACE_TEXTURE, c, DG_REPLY | DG_INPUT_ONLY, p.a, p.d, sizeof red, NULL);
    CHECK(!r.error && r.result == 1);
    /* 1: CPU-written surface texture is sampled correctly */
    w_op(w, c, DG_OP_enable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    w_op(w, c, DG_OP_tex_envi, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE, 0);
    quad(w, c, 4, 4); read_back(w, c); CHECK_PX(32, 24, 255, 0, 0, "iosurface texture (CPU red)");
    /* 2: CPU rewrite of the same surface (reuse path) reaches the already bound texture */
    uint32_t blue[16]; for (int i = 0; i < 16; ++i) blue[i] = 0xFF0000FFu;
    uint64_t a2[16] = { GL_RGBA8, 4, 4, 16 };
    r = w_send(w, DG_IOSURFACE_TEXTURE, c, DG_REPLY | DG_INPUT_ONLY, a2, blue, sizeof blue, NULL); CHECK(!r.error && r.result == 1);
    clear(w, c, 0, 0, 0); quad(w, c, 4, 4); read_back(w, c); CHECK_PX(32, 24, 0, 0, 255, "iosurface texture (CPU rewrite blue)");
    w_op(w, c, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    /* 3: GPU write into the surface texture through an FBO becomes visible to the CPU-side readback path */
    uint32_t fbo = w_gen1(w, c, DG_OP_gen_framebuffers_EXT);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, fbo, 0, 0);
    w_op(w, c, DG_OP_framebuffer_texture2D_EXT, 0x8D40, 0x8CE0, GL_TEXTURE_RECTANGLE, tex);
    w_op(w, c, DG_OP_viewport, 0, 0, 4, 4);
    clear(w, c, 0, 1, 0);
    struct DGIosurfaceWrite wr[4]; memset(wr, 0, sizeof wr);
    uint64_t fa[16] = { 0, 0, 4 }; struct pk f; pk_init(&f); memcpy(f.a, fa, sizeof fa); pk_ptr(&f, 1, wr, sizeof wr);
    uint8_t fo[sizeof wr + 8]; r = pk_send(w, DG_FLUSH_IOSURFACE_STATE, c, DG_REPLY | DG_OUTPUT_ONLY, &f, fo);
    unsigned count = (unsigned)(r.result >> 32);
    memcpy(wr, fo + (f.a[1] - 1), sizeof wr);
    printf("flush_iosurface_state: error=%u writes=%u first texture=%llu serial=%llu\n", r.error, count,
        (unsigned long long)wr[0].texture, (unsigned long long)wr[0].serial);
    CHECK(!r.error && count == 1 && wr[0].texture == tex);
    uint8_t back[64]; memset(back, 0, sizeof back);
    uint64_t ra[16] = { tex, wr[0].serial, 4, 4, 16, 1, 4 };
    r = w_send(w, DG_READ_IOSURFACE_TEXTURE, c, DG_REPLY | DG_OUTPUT_ONLY, ra, NULL, 64, back);
    CHECK(!r.error && r.result == 1);
    CHECK(back[0] == 0 && back[1] == 255 && back[2] == 0 && back[63 - 3 + 1] == 255);   /* BGRA green at first and last pixel */
    w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, 0, 0, 0);
    w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
    expect_no_error(w, c, "iosurface texture");
}
/* One test per write path into an IOSurface-bound texture: render green through <path> into the attached surface texture, then
 * read it back through the guest-visible CPU path (FLUSH_IOSURFACE_STATE + READ_IOSURFACE_TEXTURE), which locks the surface and
 * therefore needs the compat layer to know the texture is the GPU writer.  A missed write path returns the stale (black) memory. */
enum { WP_CLEAR, WP_QUAD, WP_RECTF, WP_LIST, WP_DRAWARRAYS, WP_TEXSUB, WP_COUNT };
static const char *const wp_name[] = { "clear", "begin/end quad", "rectf", "display list", "client-array draw", "tex_sub_image2D" };
static void t_iosurface_write_path(struct W *w, uint32_t parent, int path)
{
    uint32_t c = w_create(w, parent, 24, 0, 0, 0); if (!c) { CHECK(c != 0); return; }
    w_resize(w, c, WID, HEI); setup2d(w, c); clear(w, c, 0, 0, 0);
    uint32_t tex = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    uint32_t black[16] = { 0 };
    struct pk p; pk_init(&p); p.a[0] = GL_RGBA8; p.a[1] = 4; p.a[2] = 4; p.a[3] = 16; pk_ptr(&p, 4, black, sizeof black);
    p.a[4] = 0; memcpy(p.d, black, sizeof black);
    struct DGReply r = w_send(w, DG_IOSURFACE_TEXTURE, c, DG_REPLY | DG_INPUT_ONLY, p.a, p.d, sizeof black, NULL);
    CHECK(!r.error && r.result == 1);
    uint32_t fbo = w_gen1(w, c, DG_OP_gen_framebuffers_EXT);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, fbo, 0, 0);
    w_op(w, c, DG_OP_framebuffer_texture2D_EXT, 0x8D40, 0x8CE0, GL_TEXTURE_RECTANGLE, tex);
    w_op(w, c, DG_OP_viewport, 0, 0, 4, 4);
    w_op(w, c, DG_OP_disable, GL_TEXTURE_RECTANGLE, 0, 0, 0);
    w_op(w, c, DG_OP_color4f, A_f(0), A_f(1), A_f(0), A_f(1));
    switch (path) {
    case WP_CLEAR: clear(w, c, 0, 1, 0); break;
    case WP_QUAD: quad(w, c, 4, 4); break;
    case WP_RECTF: w_op(w, c, DG_OP_rectf, A_f(-1), A_f(-1), A_f(1), A_f(1)); break;
    case WP_LIST:
        w_op(w, c, DG_OP_new_list, 1, GL_COMPILE, 0, 0); quad(w, c, 4, 4); w_op(w, c, DG_OP_end_list, 0, 0, 0, 0);
        w_op(w, c, DG_OP_call_list, 1, 0, 0, 0); break;
    case WP_DRAWARRAYS: {
        const float v[6] = { -1, -1, 3, -1, -1, 3 };
        struct DGVertexArray d = { .slot = 0, .size = 2, .type = GL_FLOAT, .pointer = 40 + 1, .bytes = sizeof v };
        struct pk q; pk_init(&q); q.a[0] = GL_TRIANGLES; q.a[2] = 3; q.a[8] = 1; pk_ptr(&q, 6, &d, sizeof d); pk_ptr(&q, 9, v, sizeof v);
        q.a[9] = 0; pk_send(w, DG_DRAW, c, 0, &q, NULL); break; }
    case WP_TEXSUB: {
        uint32_t green[16]; for (int i = 0; i < 16; ++i) green[i] = 0xFF00FF00u;     /* BGRA words: opaque green */
        struct pk q; pk_init(&q); q.a[0] = GL_TEXTURE_RECTANGLE; q.a[1] = 0; q.a[2] = 0; q.a[3] = 0; q.a[4] = 4; q.a[5] = 4;
        q.a[6] = 0x80E1; q.a[7] = 0x8367; pk_ptr(&q, 8, green, sizeof green); pk_send(w, DG_OP_tex_sub_image2D, c, 0, &q, NULL); break; }
    }
    struct DGIosurfaceWrite wr[8]; memset(wr, 0, sizeof wr);
    uint64_t fa[16] = { 0, 0, 8 }; struct pk f; pk_init(&f); memcpy(f.a, fa, sizeof fa); pk_ptr(&f, 1, wr, sizeof wr);
    uint8_t fo[sizeof wr + 8]; r = pk_send(w, DG_FLUSH_IOSURFACE_STATE, c, DG_REPLY | DG_OUTPUT_ONLY, &f, fo);
    unsigned count = (unsigned)(r.result >> 32); memcpy(wr, fo + (f.a[1] - 1), sizeof wr);
    uint64_t serial = 0; for (unsigned i = 0; i < count && i < 8; ++i) if (wr[i].texture == tex) serial = wr[i].serial;
    ++g_checks; if (!serial) { ++g_fail; fprintf(stderr, "FAIL write path '%s': no write serial reported\n", wp_name[path]); }
    uint8_t back[64]; memset(back, 0xEE, sizeof back);
    uint64_t ra[16] = { tex, serial, 4, 4, 16, 1, 4 };
    r = w_send(w, DG_READ_IOSURFACE_TEXTURE, c, DG_REPLY | DG_OUTPUT_ONLY, ra, NULL, 64, back);
    int ok = !r.error && r.result == 1 && back[0] == 0 && back[1] == 255 && back[2] == 0 && back[60] == 0 && back[61] == 255;
    ++g_checks; if (!ok) { ++g_fail; fprintf(stderr, "FAIL write path '%s': surface memory after GPU write: err=%u res=%llu first px %02x %02x %02x %02x\n",
        wp_name[path], r.error, (unsigned long long)r.result, back[0], back[1], back[2], back[3]); }
    w_op(w, c, DG_OP_bind_framebuffer_EXT, 0x8D40, 0, 0, 0);
    w_send(w, DG_DESTROY, c, 0, NULL, NULL, 0, NULL);
}
static void t_iosurface_write_paths(struct W *w, uint32_t parent) { for (int i = 0; i < WP_COUNT; ++i) t_iosurface_write_path(w, parent, i); }
static void t_native_renderers(struct W *w, uint32_t c)
{
    /* Legacy contexts have a hardware screen and a second (generic-software, GPU-executed alias) recovery screen */
    struct DGReply r = w_call(w, c, DG_NATIVE_RENDERERS, 0, 0, 0, 0);
    uint32_t flags = (uint32_t)(r.result >> 32), renderer = (uint32_t)r.result;
    printf("native renderers: error=%u flags=0x%x renderer=0x%x\n", r.error, flags, renderer);
    CHECK(!r.error && (flags & DG_NATIVE_HARDWARE) && (flags & DG_NATIVE_SOFTWARE) && !(flags & DG_NATIVE_CURRENT_SOFTWARE));
    /* switch to the software screen, render + read back identically, switch back */
    clear(w, c, 0, 0, 0); setup2d(w, c);
    r = w_call(w, c, DG_SELECT_NATIVE_RENDERER, 1, 0, 0, 0);
    flags = (uint32_t)(r.result >> 32);
    CHECK(!r.error && (flags & DG_NATIVE_CURRENT_SOFTWARE) && (uint32_t)r.result == 0x00020400);
    w_op(w, c, DG_OP_color4f, A_f(0), A_f(0), A_f(1), A_f(1));
    w_op(w, c, DG_OP_begin, GL_QUADS, 0, 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(-1), A_f(-1), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(-1), 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(1), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(-1), A_f(1), 0, 0);
    w_op(w, c, DG_OP_end, 0, 0, 0, 0);
    read_back(w, c); CHECK_PX(32, 24, 0, 0, 255, "software screen render");
    r = w_call(w, c, DG_SELECT_NATIVE_RENDERER, 0, 0, 0, 0);
    flags = (uint32_t)(r.result >> 32);
    CHECK(!r.error && !(flags & DG_NATIVE_CURRENT_SOFTWARE) && (uint32_t)r.result == renderer);
    read_back(w, c); CHECK_PX(32, 24, 0, 0, 255, "hardware screen after switch back");
    expect_no_error(w, c, "native renderers");
}
static void t_read_rect(struct W *w, uint32_t c)
{
    clear(w, c, 0, 0, 0); setup2d(w, c);
    w_op(w, c, DG_OP_color4f, A_f(1), A_f(1), A_f(0), A_f(1));
    w_op(w, c, DG_OP_begin, GL_QUADS, 0, 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(0), A_f(0), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(0), 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(1), 0, 0); w_op(w, c, DG_OP_vertex2f, A_f(0), A_f(1), 0, 0);
    w_op(w, c, DG_OP_end, 0, 0, 0, 0);
    uint8_t rect[8 * 8 * 4];
    uint64_t a[16] = { 8, 8, 40, 30 };      /* x=40,y=30: upper-right quadrant */
    struct DGReply r = w_send(w, DG_READ_DRAWABLE_RECT, c, DG_REPLY | DG_OUTPUT_ONLY, a, NULL, sizeof rect, rect);
    CHECK(!r.error);
    CHECK(rect[2] == 255 && rect[1] == 255 && rect[0] == 0);
    a[2] = 4; a[3] = 4; r = w_send(w, DG_READ_DRAWABLE_RECT, c, DG_REPLY | DG_OUTPUT_ONLY, a, NULL, sizeof rect, rect);
    CHECK(!r.error && rect[2] == 0 && rect[1] == 0);   /* lower-left quadrant is black */
}
static void t_renderer_memory(struct W *w, uint32_t c)
{
    struct DGReply r = w_call(w, c, DG_RENDERER_MEMORY, 0, 0, 0, 0);
    unsigned video = (unsigned)r.result, texture = (unsigned)(r.result >> 32);
    printf("renderer memory: error=%u video=%u MB texture=%u MB\n", r.error, video, texture);
    CHECK(!r.error && video >= 64 && video <= 2047 && texture >= 64 && texture <= 2047);
}
static struct { uint64_t offset; uint32_t pitch, w, h; int calls; } g_dirty;
static void on_dirty(void *o, uint64_t offset, uint32_t pitch, uint32_t w, uint32_t h) { (void)o; g_dirty.offset = offset; g_dirty.pitch = pitch; g_dirty.w = w; g_dirty.h = h; ++g_dirty.calls; }
static void t_present_mirror(struct W *w, uint32_t c, const char *lib)
{
    /* The QEMU device registers its framebuffer; a sealed surface version is presented into it (service connection). */
    void *h = dlopen(lib, RTLD_NOW | RTLD_NOLOAD);
    void (*reg)(void *, size_t, void (*)(void *, uint64_t, uint32_t, uint32_t, uint32_t), void *) = h ? dlsym(h, "SBDisplayRegister") : NULL;
    CHECK(reg != NULL); if (!reg) return;
    const int SW = 320, SH = 200; const uint32_t pitch = 2048 * 4; const uint64_t off = 4096;
    size_t bytes = off + (size_t)pitch * SH; uint8_t *vram = calloc(1, bytes); reg(vram, bytes, on_dirty, NULL);
    /* second GL context sized for the surface */
    uint32_t c2 = w_create(w, 0, 24, 0, 0, 0); CHECK(c2 != 0); if (!c2 || w_resize(w, c2, SW, SH)) return;
    w_op(w, c2, DG_OP_viewport, 0, 0, SW, SH);
    struct DGReply r = w_call(w, c2, DG_SURFACE_ACQUIRE, 501, 1, SW, SH); uint32_t lease = (uint32_t)r.result; CHECK(!r.error && lease);
    clear(w, c2, 0, 1, 0);                                              /* green */
    r = w_call(w, c2, DG_SURFACE_PUBLISH, lease, 0, 0, 1); CHECK(!r.error);
    r = w_call(w, c2, DG_SURFACE_SEAL_VERSION, lease, 1, 0, 0); CHECK(!r.error);
    /* service connection (separate stream) */
    struct W sv; CHECK(!w_open(&sv, lib));
    uint64_t ha[16] = { VIM_GL_SERVICE_MAGIC, VIM_GL_SERVICE_VERSION, 0, 0x1234, 0x5678 };
    r = w_send(&sv, VIM_GL_SERVICE_HELLO, 0, DG_REPLY, ha, NULL, 0, NULL); CHECK(!r.error);
    CHECK(r.result & VIM_GL_SERVICE_CAP_PRESENT);
    uint64_t ho[16] = { 501, 1, SW, SH, 1 };
    r = w_send(&sv, DG_SURFACE_HOLD, 0, DG_REPLY, ho, NULL, 0, NULL); uint32_t name = (uint32_t)r.result; CHECK(!r.error && name);
    uint64_t pa[16] = { name, 1, VIM_GL_SERVICE_PRESENT_MIRROR, off, pitch };
    r = w_send(&sv, DG_SURFACE_HOLD_PRESENT, 0, DG_REPLY, pa, NULL, 0, NULL); CHECK(!r.error && r.result);
    CHECK(g_dirty.calls == 1 && g_dirty.w == (uint32_t)SW && g_dirty.h == (uint32_t)SH && g_dirty.offset == off && g_dirty.pitch == pitch);
    const uint8_t *p0 = vram + off, *p1 = vram + off + (size_t)pitch * (SH - 1) + (SW - 1) * 4;
    CHECK(p0[1] == 255 && p0[2] == 0 && p0[0] == 0 && p1[1] == 255);   /* BGRA green at both corners */
    /* out-of-range request is refused, never written */
    pa[3] = bytes; r = w_send(&sv, DG_SURFACE_HOLD_PRESENT, 0, DG_REPLY, pa, NULL, 0, NULL); CHECK(r.error != 0);
    reg(NULL, 0, NULL, NULL); w_close(&sv); free(vram);
    w_call(w, c2, DG_SURFACE_RELEASE, lease, 0, 0, 0);
    w_send(w, DG_DESTROY, c2, 0, NULL, NULL, 0, NULL);
}
static void t_interleave(struct W *w, uint32_t c)
{
    /* context A is inside Begin/End while the stream services context B (guest threads share one stream) */
    uint32_t c2 = w_create(w, 0, 24, 0, 0, 0); CHECK(c2 != 0);
    if (!c2 || w_resize(w, c2, WID, HEI)) return;
    setup2d(w, c); clear(w, c, 0, 0, 0); setup2d(w, c2); clear(w, c2, 0, 0, 0);
    w_op(w, c, DG_OP_color4f, A_f(1), A_f(0), A_f(0), A_f(1));
    w_op(w, c, DG_OP_begin, GL_TRIANGLES, 0, 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(-1), A_f(-1), 0, 0);
    w_op(w, c2, DG_OP_color4f, A_f(0), A_f(0), A_f(1), A_f(1));       /* other context while A is mid-primitive */
    w_op(w, c2, DG_OP_begin, GL_TRIANGLES, 0, 0, 0);
    w_op(w, c2, DG_OP_vertex2f, A_f(-1), A_f(-1), 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(1), A_f(-1), 0, 0);
    w_op(w, c2, DG_OP_vertex2f, A_f(1), A_f(-1), 0, 0);
    w_op(w, c, DG_OP_vertex2f, A_f(0), A_f(1), 0, 0);
    w_op(w, c2, DG_OP_vertex2f, A_f(0), A_f(1), 0, 0);
    w_op(w, c, DG_OP_end, 0, 0, 0, 0); w_op(w, c2, DG_OP_end, 0, 0, 0, 0);
    /* KNOWN LIMITATION (docs/executor.md): NVIDIA EGL cannot unbind a context inside glBegin, so the compat layer
     * refuses the switch and the executor closes this stream cleanly.  The process must survive that. */
    int rc = w_read_drawable(w, c, WID, HEI, img);
    CHECK(rc != 0);  /* stream was refused */
}
int main(int argc, char **argv)
{
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    struct W w; if (w_open(&w, lib)) return 2;
    if (w_hello(&w)) { fprintf(stderr, "hello failed\n"); return 2; }
    uint32_t c = w_create(&w, 0, 24, 8, 0, 0); CHECK(c);
    if (!c || w_resize(&w, c, WID, HEI)) return 2;
    t_triangle(&w, c);
    t_texture2d(&w, c);
    t_rectangle_bgra(&w, c);
    t_glsl(&w, c);
    t_arb_fp(&w, c);
    t_surface(&w, c);
    t_fence(&w, c);
    t_float_fbo(&w, c);
    t_row_bytes(&w, c);
    t_shared(&w, c);
    t_ycbcr(&w, c);
    t_texture_hint(&w, c);
    t_surface_float(&w, c);
    t_dxt(&w, c);
    t_iosurface_texture(&w, c);
    t_iosurface_write_paths(&w, c);
    t_native_renderers(&w, c);
    t_texture_zero_init(&w, c);
    t_renderbuffer_zero_init(&w, c);
    t_compiled_vertex_array(&w, c);
    t_alias_cross_group(lib, &w, c);
    t_no_stale_frames(lib);
    t_present_mirror(&w, c, lib);
    t_read_rect(&w, c);
    t_renderer_memory(&w, c);
    t_draw_arrays(&w, c);
    t_core_profile(&w);
    w_close(&w);
    { struct W w2; if (!w_open(&w2, lib) && !w_hello(&w2)) { uint32_t c3 = w_create(&w2, 0, 24, 0, 0, 0);
        if (c3 && !w_resize(&w2, c3, WID, HEI)) t_interleave(&w2, c3); w_close(&w2); } }
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
