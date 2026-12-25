#ifndef SB_GLPROC_INTERNAL_H
#define SB_GLPROC_INTERNAL_H
struct sb_glproc {
    const char *name;
    void **slot;                  /* NULL: exported by libOpenGL (or emulated/unavailable), no pointer */
    void *emul;                   /* non-NULL: compat-layer implementation (src/host/compat/apple_emul.c) */
    unsigned ntokens;             /* GL_VERSION_x_y / GL_xxx tokens that declare this function; none => core 1.x */
    const char *const *tokens;
};
extern const struct sb_glproc sb_glproc_table[];
extern const unsigned sb_glproc_count;
#endif
