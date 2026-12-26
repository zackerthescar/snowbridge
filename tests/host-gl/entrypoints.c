/* Which host GL entry points does the executor's resolver withhold on this GPU?  A withheld name is silent trouble: an opcode
 * answers GL_INVALID_OPERATION, hand-written code calls a no-op.  Reads the names from the generated codec (every opcode that
 * goes through dlsym) and from the pointer-called list, asks sb_gl_lookup, prints what is withheld, and FAILS for any name
 * without a reason below.  The resolver decides once from its probe context: the list is the same for every guest profile.
 * usage: entrypoints <lib.so>   (run from the repository root, after scripts/build-host.sh) */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* reasons a withheld name is acceptable: no core function does the same thing */
static const struct { const char *pattern, *why; } OK[] = {
    /* the executor advertises these features to the guest only when the entry points exist, so no client calls them */
    { "glSamplePass", "sample pass: feature not offered when absent (host.c)" },
    { "glPointSizePointerAPPLE", "APPLE_vertex_point_size: feature not offered when absent (host.c)" },
    { "GroupMarkerEXT", "EXT_debug_marker: not offered" }, { "EventMarkerEXT", "EXT_debug_marker: not offered" },
    { "LabelEXT", "EXT_debug_label: feature not offered when absent (host.c)" }, { "LabelObjectEXT", "EXT_debug_label: as above" },
    { "glSwapAPPLE", "swapping goes through CGL, not this dispatch slot" },
    { "PNTriangles", "ATI_pn_triangles: no equivalent" },
    { "glVertexBlendARB", "ARB_vertex_blend: fixed-function vertex blending, no equivalent" },
    { "glWeight", "ARB_vertex_blend" },
    { "glVertexPointSizefAPPLE", "APPLE_vertex_point_size: handled by the executor's own point-size path" },
    { "VertexAttribAPPLE", "APPLE_vertex_program_evaluators: no equivalent" },
    { "glIsVertexAttribEnabledAPPLE", "APPLE_vertex_program_evaluators" },
    { "glMapVertexAttrib", "APPLE_vertex_program_evaluators" },
    { "urgeableAPPLE", "APPLE_object_purgeable: feature not offered when absent (host.c)" },
    { "glGetObjectParameterivAPPLE", "APPLE_object_purgeable" },
    { "Combiner", "NV_register_combiners: absent on this driver" },
    { "ColorSubTable", "ARB_imaging absent" }, { "SeparableFilter", "ARB_imaging absent" }, { "ColorTable", "ARB_imaging absent" }, { "Convolution", "ARB_imaging absent" },
    { "Histogram", "ARB_imaging absent" }, { "Minmax", "ARB_imaging absent" },
    { "glUniformBufferEXT", "EXT_bindable_uniform absent" }, { "glGetUniformBufferSizeEXT", "EXT_bindable_uniform absent" },
    { "glGetUniformOffsetEXT", "EXT_bindable_uniform absent" },
    { "glProgramParameteriEXT", "EXT_geometry_shader4 parameters: core has no geometry in/out parameters" },
};
static const char *reason(const char *n)
{
    for (size_t i = 0; i < sizeof OK / sizeof *OK; ++i) if (strstr(n, OK[i].pattern)) return OK[i].why;
    return NULL;
}
static char names[4096][96]; static int n_names;
static void add(const char *p, size_t len)
{
    if (len >= sizeof names[0]) return;
    for (int i = 0; i < n_names; ++i) if (!strncmp(names[i], p, len) && !names[i][len]) return;
    if (n_names < 4096) { memcpy(names[n_names], p, len); names[n_names][len] = 0; ++n_names; }
}
static void scan(const char *path, const char *before)
{
    FILE *f = fopen(path, "r"); if (!f) { perror(path); exit(2); }
    char line[65536];
    while (fgets(line, sizeof line, f))
        for (char *p = line; (p = strstr(p, before)); ) {
            p += strlen(before);
            size_t len = 0; while (p[len] == '_' || (p[len] >= '0' && p[len] <= '9') || (p[len] | 32) - 'a' < 26u) ++len;
            if (len > 2 && p[0] == 'g' && p[1] == 'l') add(p, len);
        }
    fclose(f);
}
int main(int argc, char **argv)
{
    const char *lib = argc > 1 ? argv[1] : ".build/host/libsnowbridge-host.so";
    void *h = dlopen(lib, RTLD_NOW | RTLD_GLOBAL); if (!h) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    void *(*lookup)(const char *) = dlsym(h, "sb_gl_lookup"); if (!lookup) { fprintf(stderr, "no sb_gl_lookup\n"); return 2; }
    scan(".build/host/wire/direct-host-generated.inc", "dlsym(RTLD_DEFAULT,\"");
    int codec = n_names;
    scan(".build/host/gen/sb-glproc.h", "(*sb_glp_");
    if (codec < 500) { fprintf(stderr, "FAIL only %d codec names found: the scan is broken\n", codec); return 1; }
    int withheld = 0, unexplained = 0;
    for (int i = 0; i < n_names; ++i) {
        if (lookup(names[i])) continue;
        const char *why = reason(names[i]);
        ++withheld; unexplained += !why;
        printf("%s withheld: %-44s %s\n", why ? "  " : "FAIL", names[i], why ? why : "no accepted reason: give it a core twin in sb-gl-apple.h");
    }
    printf("%d names (%d from the codec), %d withheld\n", n_names, codec, withheld);
    printf("%d checks, %d failed\n", n_names, unexplained);
    return unexplained ? 1 : 0;
}
