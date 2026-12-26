/* Core-profile (3.2 and 4.1) behaviour a Sierra-type client relies on, through the real wire: what basic/render did not test
 * (they create one 3.2 context, clear it and link a program; nothing is drawn).  Every draw here is trivial.
 *
 * Covered:  version strings; VAO + VBO draw; element buffer with offset and base vertex; instancing with a divisor; uniform
 *   block from a buffer; fixed function refused without losing the stream; fence + client wait; multisample resolve blit;
 *   two render targets; IOSurface as a GLSL sampler2DRect source; drawing into an IOSurface through an FBO and reading its
 *   memory back; the same surface shared by two streams (two share groups) both ways without CPU copies.
 *
 * When written, three things failed here (NVIDIA 620.85.02, 2026-12-26).  Fixed since: uniform buffers could not be bound
 * (glBindBufferBaseEXT withheld, and NVIDIA's ignores GL_UNIFORM_BUFFER), and glBegin in a core context killed the stream.
 * Also fixed: glTransformFeedbackVaryingsEXT was a silent no-op on NVIDIA.
 * Still failing: a surface shared by two streams is refreshed from CPU memory (+2) in core contexts, not in legacy ones.
 *
 * NOT covered yet (the list; add as clients or the presenter need them):
 *   - IOSurface plane/format variants in core: BGRA8 is the only one here (L8, LA8, R8, RG8, YCbCr 422, RGB10_A2, half float)
 *   - sRGB framebuffers and GL_FRAMEBUFFER_SRGB, float render targets, depth/stencil textures, depth-only FBO
 *   - buffer mapping (MapBufferRange with explicit flush/unsynchronised), pixel pack/unpack buffers, CopyBufferSubData
 *   - sampler objects, texture storage, texture buffers, multisample textures, texture arrays, cube maps
 *   - queries (occlusion, timer), transform feedback, primitive restart, multi-draw, indirect draw (4.x)
 *   - 4.1: separate shader objects / program pipelines, program binaries, tessellation, fp64, viewport arrays
 *   - geometry shaders (3.2)
 *   - WindowServer/CoreAnimation shape: many contexts in ONE share group on several threads, IOSurface re-created at a new
 *     size under the same name, surface released by the producer while a consumer still samples it
 *   - presentation of a core-context drawable through the surface/present path (present.c covers the legacy one)
 */
#include "pk.h"
int g_checks, g_fail;
#define WID 64
#define HEI 48
static uint8_t img[WID * HEI * 4];
static const char *g_profile = "";
#define CHECK_PX(x, y, r, g, b, name) do { const uint8_t *p_ = img + ((size_t)(y) * WID + (x)) * 4; ++g_checks; \
    if (abs(p_[2] - (r)) > 2 || abs(p_[1] - (g)) > 2 || abs(p_[0] - (b)) > 2) { ++g_fail; fprintf(stderr, \
    "FAIL %s %s pixel(%d,%d)=R%u G%u B%u want %d %d %d (line %d)\n", g_profile, name, x, y, p_[2], p_[1], p_[0], r, g, b, __LINE__); } } while (0)
#define NO_ERROR_(w, c, what) do { uint32_t e_ = w_glerror(w, c); ++g_checks; if (e_) { ++g_fail; \
    fprintf(stderr, "FAIL %s %s: GL error 0x%x (line %d)\n", g_profile, what, e_, __LINE__); } } while (0)

static void clear(struct W *w, uint32_t c, float r, float g, float b)
{ w_op(w, c, DG_OP_clear_color, A_f(r), A_f(g), A_f(b), A_f(1)); w_op(w, c, DG_OP_clear, GL_COLOR_BUFFER_BIT, 0, 0, 0); }
static void read_back(struct W *w, uint32_t c) { memset(img, 0xEE, sizeof img); CHECK(w_read_drawable(w, c, WID, HEI, img) == 0); }

static const char *g_varying;      /* captured by transform feedback by the next program() */
static uint32_t program(struct W *w, uint32_t c, const char *vs, const char *fs)
{
    uint32_t prog = (uint32_t)w_call(w, c, DG_OP_create_program_object_ARB, 0, 0, 0, 0).result;
    const char *src[2] = { vs, fs }; const GLenum type[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
    for (int i = 0; i < 2; ++i) {
        uint32_t sh = (uint32_t)w_call(w, c, DG_OP_create_shader_object_ARB, type[i], 0, 0, 0).result;
        struct pk p; pk_init(&p); p.a[0] = sh; p.a[1] = strlen(src[i]); pk_ptr(&p, 2, src[i], strlen(src[i]) + 1);
        pk_send(w, DG_OP_shader_source_ARB, c, 0, &p, NULL);
        w_op(w, c, DG_OP_compile_shader_ARB, sh, 0, 0, 0);
        w_op(w, c, DG_OP_attach_object_ARB, prog, sh, 0, 0);
    }
    if (g_varying) { uint64_t a[16] = { prog, 1, GL_INTERLEAVED_ATTRIBS };
        w_send(w, DG_OP_transform_feedback_varyings_EXT, c, 0, a, g_varying, (uint32_t)strlen(g_varying) + 1, NULL); g_varying = NULL; }
    w_op(w, c, DG_OP_link_program_ARB, prog, 0, 0, 0);
    struct pk q; pk_init(&q); q.a[0] = prog; q.a[1] = GL_LINK_STATUS; int ok = 0; pk_ptr(&q, 2, &ok, 4); int out[2] = { 0, 0 };
    pk_send(w, DG_OP_get_programiv, c, DG_REPLY, &q, out);
    ++g_checks; if (out[0] != 1) { ++g_fail; fprintf(stderr, "FAIL %s program did not link: %.60s...\n", g_profile, vs); }
    return prog;
}
static uint32_t buffer(struct W *w, uint32_t c, GLenum target, const void *data, size_t bytes)
{
    uint32_t b = w_gen1(w, c, DG_OP_gen_buffers);
    w_op(w, c, DG_OP_bind_buffer, target, b, 0, 0);
    struct pk p; pk_init(&p); p.a[0] = target; p.a[1] = bytes; pk_ptr(&p, 2, data, bytes); p.a[3] = GL_STATIC_DRAW;
    pk_send(w, DG_OP_buffer_data, c, 0, &p, NULL);
    return b;
}
/* glDraw*: the guest library sends one DG_DRAW carrying the enabled arrays; generic attribute i is slot 16 + i */
struct draw { GLenum mode, type; uint32_t first, count, elements; uint64_t offset; int base, instances; };
static void draw(struct W *w, uint32_t c, struct draw d, const struct DGVertexArray *a, const uint32_t *divisors, int n)
{
    struct pk p; pk_init(&p);
    p.a[0] = d.mode; p.a[1] = d.first; p.a[2] = d.count; p.a[3] = d.type; p.a[4] = d.elements; p.a[5] = d.offset; p.a[8] = (uint64_t)n;
    pk_ptr(&p, 6, a, (size_t)n * sizeof *a);
    uint32_t op = DG_DRAW;
    if (d.instances) { op = DG_DRAW_INSTANCED_ARRAYS; pk_ptr(&p, 10, divisors, (size_t)n * 4); p.a[11] = (uint64_t)d.instances; p.a[12] = 1; }
    if (d.base) { op = DG_DRAW_INSTANCED_ARRAYS; uint32_t none[DG_VERTEX_SLOTS] = { 0 }; pk_ptr(&p, 10, none, (size_t)n * 4);
                  p.a[11] = 1; p.a[14] = DG_BASE_ELEMENTS; p.a[15] = (uint64_t)(int64_t)d.base; }
    pk_send(w, op, c, 0, &p, NULL);
}
static struct DGVertexArray attrib(uint32_t index, uint32_t size, uint32_t vbo)
{ return (struct DGVertexArray){ .slot = 16 + index, .size = size, .type = GL_FLOAT, .buffer = vbo }; }

static const char *VS = "#version 150\nin vec2 pos;\nvoid main(){ gl_Position = vec4(pos, 0.0, 1.0); }\n";
static const char *ORANGE = "#version 150\nout vec4 colour;\nvoid main(){ colour = vec4(1.0, 0.5, 0.0, 1.0); }\n";

static void t_strings(struct W *w, uint32_t c, int major)
{
    struct pk p; pk_init(&p); p.a[0] = GL_MAJOR_VERSION; int v[4] = { -1 }; pk_ptr(&p, 1, v, sizeof v); int out[4] = { -1 };
    struct DGReply r = pk_send(w, DG_OP_get_integerv, c, DG_REPLY, &p, out);
    ++g_checks; if (r.error || out[0] < major) { ++g_fail; fprintf(stderr, "FAIL %s GL_MAJOR_VERSION %d (error %u)\n", g_profile, out[0], r.error); }
}
/* clip-space left half / right half as two triangles each */
static const float QUADS[] = { -1,-1,  0,-1,  0,1,  -1,1,      0,-1,  1,-1,  1,1,  0,1 };
static const uint16_t IDX[] = { 0,1,2, 0,2,3 };

static void t_draws(struct W *w, uint32_t c, uint32_t vbo, uint32_t ibo)
{
    uint32_t prog = program(w, c, VS, ORANGE);
    w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    struct DGVertexArray a = attrib(0, 2, vbo);
    clear(w, c, 0, 0, 0);
    draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4 }, &a, NULL, 1);
    NO_ERROR_(w, c, "VBO draw"); read_back(w, c);
    CHECK_PX(10, 24, 255, 128, 0, "VBO draw left"); CHECK_PX(50, 24, 0, 0, 0, "VBO draw right untouched");
    clear(w, c, 0, 0, 0);
    draw(w, c, (struct draw){ .mode = GL_TRIANGLES, .count = 6, .type = GL_UNSIGNED_SHORT, .elements = ibo }, &a, NULL, 1);
    NO_ERROR_(w, c, "element draw"); read_back(w, c); CHECK_PX(10, 24, 255, 128, 0, "element draw");
    clear(w, c, 0, 0, 0);
    draw(w, c, (struct draw){ .mode = GL_TRIANGLES, .count = 3, .type = GL_UNSIGNED_SHORT, .elements = ibo, .offset = 6, .base = 4 }, &a, NULL, 1);
    NO_ERROR_(w, c, "base vertex draw"); read_back(w, c);
    CHECK_PX(36, 40, 255, 128, 0, "offset + base vertex: right half, upper-left triangle"); CHECK_PX(10, 24, 0, 0, 0, "left untouched");
}
static void t_instanced(struct W *w, uint32_t c, uint32_t vbo)
{
    static const float shift[] = { 0, 1 };      /* second instance moved to the right half */
    uint32_t off = buffer(w, c, GL_ARRAY_BUFFER, shift, sizeof shift);
    uint32_t prog = program(w, c, "#version 150\nin vec2 pos;\nin float dx;\nvoid main(){ gl_Position = vec4(pos.x + dx, pos.y, 0.0, 1.0); }\n", ORANGE);
    int pos = -1, dx = -1;
    for (int i = 0; i < 2; ++i) { const char *n = i ? "dx" : "pos"; struct pk p; pk_init(&p); p.a[0] = prog; pk_ptr(&p, 1, n, strlen(n) + 1);
        *(i ? &dx : &pos) = (int)pk_send(w, DG_OP_get_attrib_location_ARB, c, DG_REPLY, &p, NULL).result; }
    CHECK(pos >= 0 && dx >= 0); if (pos < 0 || dx < 0) return;
    w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    struct DGVertexArray a[2] = { attrib((uint32_t)pos, 2, vbo), attrib((uint32_t)dx, 1, off) };
    const uint32_t div[2] = { 0, 1 };
    clear(w, c, 0, 0, 0);
    draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4, .instances = 2 }, a, div, 2);
    NO_ERROR_(w, c, "instanced draw"); read_back(w, c);
    CHECK_PX(10, 24, 255, 128, 0, "instance 0"); CHECK_PX(50, 24, 255, 128, 0, "instance 1");
}
static void t_uniform_block(struct W *w, uint32_t c, uint32_t vbo)
{
    uint32_t prog = program(w, c, VS, "#version 150\nlayout(std140) uniform Tint { vec4 tint; };\nout vec4 colour;\nvoid main(){ colour = tint; }\n");
    struct pk p; pk_init(&p); p.a[0] = prog; pk_ptr(&p, 1, "Tint", 5);
    uint32_t idx = (uint32_t)pk_send(w, DG_OP_get_uniform_block_index, c, DG_REPLY, &p, NULL).result;
    CHECK(idx != GL_INVALID_INDEX);
    w_op(w, c, DG_OP_uniform_block_binding, prog, idx, 3, 0);
    const float green[4] = { 0, 1, 0, 1 };
    uint32_t ubo = buffer(w, c, GL_UNIFORM_BUFFER, green, sizeof green);
    w_op(w, c, DG_OP_bind_buffer_base_EXT, GL_UNIFORM_BUFFER, 3, ubo, 0); NO_ERROR_(w, c, "glBindBufferBase(GL_UNIFORM_BUFFER)");
    w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    struct DGVertexArray a = attrib(0, 2, vbo);
    clear(w, c, 0, 0, 0);
    draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4 }, &a, NULL, 1);
    NO_ERROR_(w, c, "uniform block"); read_back(w, c); CHECK_PX(10, 24, 0, 255, 0, "uniform block colour");
    /* glBindBufferRange at an offset (256 satisfies every driver's alignment) */
    float two[68] = { 0 }; two[64 + 2] = two[64 + 3] = 1;                        /* offset 256: blue */
    uint32_t ranged = buffer(w, c, GL_UNIFORM_BUFFER, two, sizeof two);
    { uint64_t a5[16] = { GL_UNIFORM_BUFFER, 3, ranged, 256, 16 }; w_send(w, DG_OP_bind_buffer_range_EXT, c, 0, a5, NULL, 0, NULL); }
    NO_ERROR_(w, c, "glBindBufferRange(GL_UNIFORM_BUFFER)");
    clear(w, c, 0, 0, 0);
    draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4 }, &a, NULL, 1);
    read_back(w, c); CHECK_PX(10, 24, 0, 0, 255, "uniform block from a buffer range");
}
static void t_fixed_function_refused(struct W *w, uint32_t c)
{
    w_op(w, c, DG_OP_begin, GL_TRIANGLES, 0, 0, 0);
    uint32_t e = w_glerror(w, c); ++g_checks;
    if (e != GL_INVALID_OPERATION) { ++g_fail; fprintf(stderr, "FAIL %s glBegin in a core context: error 0x%x\n", g_profile, e); }
    clear(w, c, 0, 0, 1); read_back(w, c); CHECK_PX(10, 10, 0, 0, 255, "stream alive after refusal");
}
static void t_fence(struct W *w, uint32_t c)
{
    struct DGReply r = w_call(w, c, DG_SYNC_FENCE, GL_SYNC_GPU_COMMANDS_COMPLETE, 0, 0, 0); CHECK(!r.error && r.result);
    uint64_t name = r.result;
    r = w_call(w, c, DG_SYNC_CLIENT_WAIT, name, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000u, 0);
    CHECK(!r.error && (r.result == GL_ALREADY_SIGNALED || r.result == GL_CONDITION_SATISFIED));
    r = w_call(w, c, DG_SYNC_DELETE, name, 0, 0, 0); CHECK(!r.error);
}
static void t_msaa_resolve(struct W *w, uint32_t c, uint32_t vbo)
{
    uint32_t ms = w_gen1(w, c, DG_OP_gen_framebuffers_EXT), rb = w_gen1(w, c, DG_OP_gen_renderbuffers_EXT);
    w_op(w, c, DG_OP_bind_renderbuffer_EXT, GL_RENDERBUFFER, rb, 0, 0);
    w_op(w, c, DG_OP_renderbuffer_storage_multisample_EXT, GL_RENDERBUFFER, 4, GL_RGBA8, WID);
    /* the fifth argument (height) does not fit w_op */
    { uint64_t a[16] = { GL_RENDERBUFFER, 4, GL_RGBA8, WID, HEI }; w_send(w, DG_OP_renderbuffer_storage_multisample_EXT, c, 0, a, NULL, 0, NULL); }
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, ms, 0, 0);
    w_op(w, c, DG_OP_framebuffer_renderbuffer_EXT, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    CHECK((uint32_t)w_call(w, c, DG_OP_check_framebuffer_status_EXT, GL_FRAMEBUFFER, 0, 0, 0).result == GL_FRAMEBUFFER_COMPLETE);
    w_glerror(w, c);    /* the deliberately short first storage call may have raised one */
    uint32_t prog = program(w, c, VS, ORANGE); w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    struct DGVertexArray a = attrib(0, 2, vbo);
    clear(w, c, 0, 0, 0); draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4 }, &a, NULL, 1);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_READ_FRAMEBUFFER, ms, 0, 0);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_DRAW_FRAMEBUFFER, 0, 0, 0);
    { uint64_t b[16] = { 0, 0, WID, HEI, 0, 0, WID, HEI, GL_COLOR_BUFFER_BIT, GL_NEAREST }; w_send(w, DG_OP_blit_framebuffer_EXT, c, 0, b, NULL, 0, NULL); }
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, 0, 0, 0);
    NO_ERROR_(w, c, "multisample resolve"); read_back(w, c);
    CHECK_PX(10, 24, 255, 128, 0, "resolved left"); CHECK_PX(50, 24, 0, 0, 0, "resolved right");
}
static uint32_t rect_texture(struct W *w, uint32_t c)
{
    uint32_t t = w_gen1(w, c, DG_OP_gen_textures);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, t, 0, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MIN_FILTER, GL_NEAREST, 0);
    w_op(w, c, DG_OP_tex_parameteri, GL_TEXTURE_RECTANGLE, GL_TEXTURE_MAG_FILTER, GL_NEAREST, 0);
    return t;
}
static const char *SAMPLE = "#version 150\nuniform sampler2DRect s;\nout vec4 colour;\nvoid main(){ colour = texture(s, vec2(1.5, 1.5)); }\n";
static void sample(struct W *w, uint32_t c, uint32_t vbo, uint32_t tex)
{
    uint32_t prog = program(w, c, VS, SAMPLE); w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    w_op(w, c, DG_OP_bind_texture, GL_TEXTURE_RECTANGLE, tex, 0, 0);
    struct DGVertexArray a = attrib(0, 2, vbo);
    clear(w, c, 0, 0, 0); draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4 }, &a, NULL, 1);
}
/* an FBO on a rectangle texture, cleared to one colour */
static void paint(struct W *w, uint32_t c, uint32_t tex, int width, int height, float r, float g, float b)
{
    uint32_t f = w_gen1(w, c, DG_OP_gen_framebuffers_EXT);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, f, 0, 0);
    w_op(w, c, DG_OP_framebuffer_texture2D_EXT, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, tex);
    w_op(w, c, DG_OP_viewport, 0, 0, width, height);
    clear(w, c, r, g, b);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, 0, 0, 0);
    w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
}
static void t_two_targets(struct W *w, uint32_t c, uint32_t vbo)
{
    uint32_t t0 = rect_texture(w, c), t1;
    { uint64_t a[16] = { GL_TEXTURE_RECTANGLE, 0, GL_RGBA8, 4, 4, 0, GL_BGRA, GL_UNSIGNED_BYTE };
      w_send(w, DG_OP_tex_image2D, c, 0, a, NULL, 0, NULL); }
    t1 = rect_texture(w, c);
    { uint64_t a[16] = { GL_TEXTURE_RECTANGLE, 0, GL_RGBA8, 4, 4, 0, GL_BGRA, GL_UNSIGNED_BYTE };
      w_send(w, DG_OP_tex_image2D, c, 0, a, NULL, 0, NULL); }
    uint32_t f = w_gen1(w, c, DG_OP_gen_framebuffers_EXT);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, f, 0, 0);
    w_op(w, c, DG_OP_framebuffer_texture2D_EXT, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, t0);
    w_op(w, c, DG_OP_framebuffer_texture2D_EXT, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + 1, GL_TEXTURE_RECTANGLE, t1);
    { const GLenum bufs[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1 }; struct pk p; pk_init(&p); p.a[0] = 2; pk_ptr(&p, 1, bufs, sizeof bufs);
      pk_send(w, DG_OP_draw_buffers_ARB, c, 0, &p, NULL); }
    uint32_t prog = program(w, c, VS, "#version 150\nout vec4 first;\nout vec4 second;\nvoid main(){ first = vec4(0.0, 1.0, 0.0, 1.0); second = vec4(1.0, 0.0, 1.0, 1.0); }\n");
    w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    /* out names get their locations in declaration order on the host driver */
    struct DGVertexArray a = attrib(0, 2, vbo);
    w_op(w, c, DG_OP_viewport, 0, 0, 4, 4);
    draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4 }, &a, NULL, 1);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, 0, 0, 0);
    w_op(w, c, DG_OP_viewport, 0, 0, WID, HEI);
    NO_ERROR_(w, c, "two render targets");
    sample(w, c, vbo, t0); read_back(w, c); CHECK_PX(10, 24, 0, 255, 0, "target 0");
    sample(w, c, vbo, t1); read_back(w, c); CHECK_PX(10, 24, 255, 0, 255, "target 1");
}
/* glFramebufferTexture (no texture target) */
static void t_framebuffer_texture(struct W *w, uint32_t c, uint32_t vbo)
{
    uint32_t tex = rect_texture(w, c);
    { uint64_t a[16] = { GL_TEXTURE_RECTANGLE, 0, GL_RGBA8, 4, 4, 0, GL_BGRA, GL_UNSIGNED_BYTE }; w_send(w, DG_OP_tex_image2D, c, 0, a, NULL, 0, NULL); }
    uint32_t f = w_gen1(w, c, DG_OP_gen_framebuffers_EXT);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, f, 0, 0);
    w_op(w, c, DG_OP_framebuffer_texture_EXT, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
    NO_ERROR_(w, c, "glFramebufferTexture");
    CHECK((uint32_t)w_call(w, c, DG_OP_check_framebuffer_status_EXT, GL_FRAMEBUFFER, 0, 0, 0).result == GL_FRAMEBUFFER_COMPLETE);
    clear(w, c, 1, 1, 0);
    w_op(w, c, DG_OP_bind_framebuffer_EXT, GL_FRAMEBUFFER, 0, 0, 0);
    sample(w, c, vbo, tex); read_back(w, c); CHECK_PX(10, 24, 255, 255, 0, "drawn through glFramebufferTexture");
}
/* capture the left quad moved to the right half, then draw from the captured buffer */
static void t_transform_feedback(struct W *w, uint32_t c, uint32_t vbo)
{
    static const float zero[8];
    uint32_t captured = buffer(w, c, GL_ARRAY_BUFFER, zero, sizeof zero);
    g_varying = "moved";
    uint32_t prog = program(w, c, "#version 150\nin vec2 pos;\nout vec2 moved;\nvoid main(){ moved = pos + vec2(1.0, 0.0); gl_Position = vec4(0.0); }\n", ORANGE);
    w_op(w, c, DG_OP_use_program_object_ARB, prog, 0, 0, 0);
    w_op(w, c, DG_OP_bind_buffer_base_EXT, GL_TRANSFORM_FEEDBACK_BUFFER, 0, captured, 0);
    struct DGVertexArray a = attrib(0, 2, vbo);
    w_op(w, c, DG_OP_enable, GL_RASTERIZER_DISCARD, 0, 0, 0);
    w_op(w, c, DG_OP_begin_transform_feedback_EXT, GL_POINTS, 0, 0, 0);
    draw(w, c, (struct draw){ .mode = GL_POINTS, .count = 4 }, &a, NULL, 1);
    w_op(w, c, DG_OP_end_transform_feedback_EXT, 0, 0, 0, 0);
    w_op(w, c, DG_OP_disable, GL_RASTERIZER_DISCARD, 0, 0, 0);
    w_op(w, c, DG_OP_bind_buffer_base_EXT, GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0, 0);
    NO_ERROR_(w, c, "transform feedback");
    uint32_t plain = program(w, c, VS, ORANGE); w_op(w, c, DG_OP_use_program_object_ARB, plain, 0, 0, 0);
    struct DGVertexArray b = attrib(0, 2, captured);
    clear(w, c, 0, 0, 0); draw(w, c, (struct draw){ .mode = GL_TRIANGLE_FAN, .count = 4 }, &b, NULL, 1); read_back(w, c);
    CHECK_PX(50, 24, 255, 128, 0, "captured vertices drawn"); CHECK_PX(10, 24, 0, 0, 0, "left half untouched");
}
static int integer(struct W *w, uint32_t c, GLenum pname)
{
    struct pk p; pk_init(&p); p.a[0] = pname; int v[4] = { -1 }; pk_ptr(&p, 1, v, sizeof v); int out[4] = { -1 };
    pk_send(w, DG_OP_get_integerv, c, DG_REPLY, &p, out); return out[0];
}
/* APPLE/ATI names that are core functions */
static void t_apple_twins(struct W *w, uint32_t c, uint32_t vbo)
{
    w_op(w, c, DG_OP_stencil_func_separate_ATI, GL_NEVER, GL_GEQUAL, 1, 0xff);
    NO_ERROR_(w, c, "glStencilFuncSeparateATI");
    CHECK(integer(w, c, GL_STENCIL_FUNC) == GL_NEVER && integer(w, c, GL_STENCIL_BACK_FUNC) == GL_GEQUAL);
    w_op(w, c, DG_OP_bind_buffer, GL_ARRAY_BUFFER, vbo, 0, 0);
    w_op(w, c, DG_OP_buffer_parameteri_APPLE, GL_ARRAY_BUFFER, 0x8A13 /* FLUSHING_UNMAP */, 0, 0);
    NO_ERROR_(w, c, "glBufferParameteriAPPLE");
}
static void t_iosurface(struct W *w, uint32_t c, uint32_t vbo)
{
    uint32_t tex = rect_texture(w, c);
    uint32_t red[16]; for (int i = 0; i < 16; ++i) red[i] = 0xFFFF0000u;          /* BGRA words */
    uint64_t a2[16] = { GL_RGBA8, 4, 4, 16 };
    struct DGReply r = w_send(w, DG_IOSURFACE_TEXTURE, c, DG_REPLY | DG_INPUT_ONLY, a2, red, sizeof red, NULL);
    CHECK(!r.error && r.result == 1);
    sample(w, c, vbo, tex); NO_ERROR_(w, c, "sample IOSurface"); read_back(w, c); CHECK_PX(10, 24, 255, 0, 0, "IOSurface as sampler2DRect");
    paint(w, c, tex, 4, 4, 0, 1, 0);
    struct DGIosurfaceWrite wr[8]; memset(wr, 0, sizeof wr);
    uint64_t fa[16] = { 0, 0, 8 }; struct pk f; pk_init(&f); memcpy(f.a, fa, sizeof fa); pk_ptr(&f, 1, wr, sizeof wr);
    uint8_t fo[sizeof wr + 8]; r = pk_send(w, DG_FLUSH_IOSURFACE_STATE, c, DG_REPLY | DG_OUTPUT_ONLY, &f, fo);
    unsigned count = (unsigned)(r.result >> 32); memcpy(wr, fo + (f.a[1] - 1), sizeof wr);
    uint64_t serial = 0; for (unsigned i = 0; i < count && i < 8; ++i) if (wr[i].texture == tex) serial = wr[i].serial;
    CHECK(serial != 0);
    uint8_t back[64]; memset(back, 0xEE, sizeof back);
    uint64_t ra[16] = { tex, serial, 4, 4, 16, 1, 4 };
    r = w_send(w, DG_READ_IOSURFACE_TEXTURE, c, DG_REPLY | DG_OUTPUT_ONLY, ra, NULL, 64, back);
    ++g_checks; if (r.error || r.result != 1 || back[0] || back[1] != 255 || back[2]) { ++g_fail;
        fprintf(stderr, "FAIL %s IOSurface memory after GPU write: error %u first pixel %02x %02x %02x\n", g_profile, r.error, back[0], back[1], back[2]); }
}
/* two streams = two processes: each renders into the shared surface and the other samples it */
static void t_shared_surface(const char *lib, struct W *wa, uint32_t ca, uint32_t vboa, uint32_t profile, uint32_t key)
{
    void (*counts)(unsigned long *, unsigned long *) = dlsym(wa->lib, "SBIOSurfaceCopyCounts");
    struct W wb; if (w_open(&wb, lib) || w_hello(&wb)) { CHECK(0); return; }
    uint32_t cb = w_create(&wb, 0, 24, 0, 0, profile); CHECK(cb != 0);
    if (!cb || w_resize(&wb, cb, WID, HEI)) { w_close(&wb); return; }
    w_op(&wb, cb, DG_OP_viewport, 0, 0, WID, HEI);
    uint32_t vao = w_gen1(&wb, cb, DG_OP_gen_vertex_arrays_EXT); w_op(&wb, cb, DG_OP_bind_vertex_array_EXT, vao, 0, 0, 0);
    uint32_t vbob = buffer(&wb, cb, GL_ARRAY_BUFFER, QUADS, sizeof QUADS);
    struct DGReply r = w_call(wa, ca, DG_SURFACE_ACQUIRE, key, 1, WID, HEI); uint32_t la = (uint32_t)r.result;
    r = w_call(&wb, cb, DG_SURFACE_ACQUIRE, key, 1, WID, HEI); uint32_t lb = (uint32_t)r.result;
    CHECK(la && lb); if (!la || !lb) { w_close(&wb); return; }
    uint32_t ta = rect_texture(wa, ca); r = w_call(wa, ca, DG_SURFACE_BIND, la, GL_RGBA8, 0, 0); CHECK(!r.error);
    uint32_t tb = rect_texture(&wb, cb); r = w_call(&wb, cb, DG_SURFACE_BIND, lb, GL_RGBA8, 0, 0); CHECK(!r.error);
    unsigned long p0 = 0, r0 = 0, p1 = 0, r1 = 0; if (counts) counts(&p0, &r0);
    paint(wa, ca, ta, WID, HEI, 0, 1, 0); { uint64_t fl[16] = { 1 }; w_send(wa, DG_FLUSH_DRAWABLE_STATE, ca, DG_REPLY, fl, NULL, 0, NULL); } NO_ERROR_(wa, ca, "producer");
    sample(&wb, cb, vbob, tb); read_back(&wb, cb); CHECK_PX(10, 24, 0, 255, 0, "B samples what A drew");
    paint(&wb, cb, tb, WID, HEI, 0, 0, 1); { uint64_t fl[16] = { 0 }; w_send(&wb, DG_FLUSH_DRAWABLE_STATE, cb, DG_REPLY, fl, NULL, 0, NULL); } NO_ERROR_(&wb, cb, "consumer draws");
    sample(wa, ca, vboa, ta); read_back(wa, ca); CHECK_PX(10, 24, 0, 0, 255, "A samples what B drew");
    if (counts) counts(&p1, &r1);
    /* as render.c: pulls are the test's own drawable read-backs; a refresh means memory -> GPU copies between the groups */
    ++g_checks; if (getenv("SNOWBRIDGE_GL_ALIAS") && !strcmp(getenv("SNOWBRIDGE_GL_ALIAS"), "1") && r1 != r0) {
        ++g_fail; fprintf(stderr, "FAIL %s aliased surface refreshed from memory: +%lu (pulls +%lu)\n", g_profile, r1 - r0, p1 - p0); }
    w_call(&wb, cb, DG_SURFACE_RELEASE, lb, 0, 0, 0); w_call(wa, ca, DG_SURFACE_RELEASE, la, 0, 0, 0);
    w_close(&wb);
}
int main(int argc, char **argv)
{
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    const struct { uint32_t profile; int major; const char *name; } P[] = { { 0x3200, 3, "3.2" }, { 0x4100, 4, "4.1" } };
    for (int i = 0; i < 2; ++i) {
        g_profile = P[i].name;
        struct W w; if (w_open(&w, lib) || w_hello(&w)) return 2;
        uint32_t c = w_create(&w, 0, 24, 0, 0, P[i].profile);
        CHECK(c); if (!c || w_resize(&w, c, WID, HEI)) { w_close(&w); continue; }
        int before = g_fail;
        w_op(&w, c, DG_OP_viewport, 0, 0, WID, HEI);
        uint32_t vao = w_gen1(&w, c, DG_OP_gen_vertex_arrays_EXT); CHECK(vao);
        w_op(&w, c, DG_OP_bind_vertex_array_EXT, vao, 0, 0, 0);
        uint32_t vbo = buffer(&w, c, GL_ARRAY_BUFFER, QUADS, sizeof QUADS), ibo = buffer(&w, c, GL_ELEMENT_ARRAY_BUFFER, IDX, sizeof IDX);
        NO_ERROR_(&w, c, "setup");
        t_strings(&w, c, P[i].major);
        t_draws(&w, c, vbo, ibo);
        t_instanced(&w, c, vbo);
        t_uniform_block(&w, c, vbo);
        t_fence(&w, c);
        t_msaa_resolve(&w, c, vbo);
        t_two_targets(&w, c, vbo);
        t_framebuffer_texture(&w, c, vbo);
        t_transform_feedback(&w, c, vbo);
        t_apple_twins(&w, c, vbo);
        t_iosurface(&w, c, vbo);
        t_shared_surface(lib, &w, c, vbo, P[i].profile, 7000 + (uint32_t)i);
        t_fixed_function_refused(&w, c);      /* last: a regression here takes the stream down */
        printf("core %s: %d failed\n", P[i].name, g_fail - before);
        w_close(&w);
    }
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
