/* Prints (and sanity-checks) what the guest is told about the host GL: vendor/renderer/version/extensions. */
#include "pk.h"
int g_checks, g_fail;
static int has(const char *list, const char *ext)
{ size_t n = strlen(ext); for (const char *s = list; (s = strstr(s, ext)); s += n) if ((s == list || s[-1] == ' ') && (s[n] == ' ' || !s[n])) return 1; return 0; }
int main(int argc, char **argv)
{
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    struct W w; if (w_open(&w, lib) || w_hello(&w)) return 2;
    for (int profile = 0; profile < 3; ++profile) {
        uint32_t prof = profile == 0 ? 0 : profile == 1 ? 0x3200 : 0x4100;
        uint32_t c = w_create(&w, 0, 24, 8, 0, prof);
        printf("== profile 0x%x -> context %u\n", prof, c);
        if (!c) { if (profile == 0) CHECK(c); continue; }
        w_resize(&w, c, 16, 16);
        const GLenum keys[] = { GL_VENDOR, GL_RENDERER, GL_VERSION, GL_SHADING_LANGUAGE_VERSION, GL_EXTENSIONS };
        static char ext[4096];
        for (int k = 0; k < 5; ++k) {
            struct pk p; pk_init(&p); p.a[0] = keys[k];
            /* args[2]=caps the guest can decode, [3]=dispatch revision 9, [4]=features, [5]=features2, [6]=frontend blit */
            p.a[2] = w.caps; p.a[3] = 9; p.a[4] = w.features; p.a[5] = w.features2; p.a[6] = 1;
            pk_ptr(&p, 1, NULL, 4096);
            uint8_t out[4096 + 64]; memset(out, 0, sizeof out);
            struct DGReply r = pk_send(&w, DG_STRING, c, DG_REPLY, &p, out);
            const char *s = (const char *)out + (p.a[1] - 1);
            if (k == 4) { snprintf(ext, sizeof ext, "%s", s); printf("GL_EXTENSIONS (%zu chars): %s\n", strlen(s), s); }
            else printf("%s: %s%s\n", k == 0 ? "GL_VENDOR" : k == 1 ? "GL_RENDERER" : k == 2 ? "GL_VERSION" : "GLSL", r.error ? "(error) " : "", s);
            if (profile == 0 && k == 4) {
                CHECK(has(s, "GL_ARB_texture_rectangle")); CHECK(has(s, "GL_EXT_framebuffer_object"));
                CHECK(!has(s, "GL_APPLE_ycbcr_422") || w.caps & (1ull << 58));
                CHECK(!has(s, "GL_APPLE_vertex_array_range"));
                CHECK(!has(s, "GL_APPLE_object_purgeable"));
                CHECK(has(s, "GL_EXT_compiled_vertex_array"));
            }
        }
        w_send(&w, DG_DESTROY, c, 0, NULL, NULL, 0, NULL);
    }
    w_close(&w);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
