/* SnowBridge compat: GL entry-point resolution and capability gating.
 *
 * The executor probes optional GL features with dlsym(RTLD_DEFAULT,"glXxx") (macro-redirected to sb_dlsym)
 * and treats NULL as "host has no such function".  Under libglvnd every GL name resolves, so presence of a
 * pointer proves nothing; sb_gl_lookup() answers from the real host driver's advertised version and
 * extension list (the probe context) using the declaring blocks extracted from glext.h.
 */
#define _GNU_SOURCE 1
#include "sb-egl.h"
#include "glproc.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_once_t init_once = PTHREAD_ONCE_INIT;
static void missing_entry(void)
{
    static int warned;
    if (!__atomic_exchange_n(&warned, 1, __ATOMIC_RELAXED))
        fprintf(stderr, "snowbridge-gl: call through a GL entry point the host driver does not provide\n");
}
static int cmp(const void *k, const void *e) { return strcmp((const char *)k, ((const struct sb_glproc *)e)->name); }
static const struct sb_glproc *find(const char *name)
{
    return bsearch(name, sb_glproc_table, sb_glproc_count, sizeof(sb_glproc_table[0]), cmp);
}
static int token_ok(const struct sb_probe *p, const char *t)
{
    int a, b;
    if (!strcmp(t, "SB_UNAVAILABLE")) return 0;
    if (sscanf(t, "GL_VERSION_%d_%d", &a, &b) == 2) return p->major > a || (p->major == a && p->minor >= b);
    return sb_probe_has_extension(t);
}
static int entry_supported(const struct sb_glproc *e)
{
    const struct sb_probe *p = sb_gl_probe();
    if (!p->ok) return 0;
    if (!e->ntokens || !e->tokens[0]) return 1;                    /* GL 1.0-1.3 (gl.h): in every compat context */
    for (unsigned i = 0; i < e->ntokens; ++i) if (token_ok(p, e->tokens[i])) return 1;
    return 0;
}
static void do_init(void)
{
    const struct sb_probe *p = sb_gl_probe();
    for (unsigned i = 0; i < sb_glproc_count; ++i) {
        const struct sb_glproc *e = &sb_glproc_table[i];
        if (!e->slot) continue;
        void *fn = p->ok && entry_supported(e) ? (void *)eglGetProcAddress(e->name) : NULL;
        *e->slot = fn ? fn : (void *)missing_entry;
    }
}
void sb_glproc_init(void) { pthread_once(&init_once, do_init); }

int sb_gl_name_known(const char *name) { return find(name) != NULL; }
void *sb_gl_lookup(const char *name)
{
    sb_glproc_init();
    const struct sb_glproc *e = find(name);
    if (!e || !entry_supported(e)) return NULL;
    if (e->emul) return e->emul;
    if (e->slot) return *e->slot;
    return dlsym(RTLD_DEFAULT, name);                              /* exported by libOpenGL */
}
/* what the executor's dlsym(h,name) macro calls */
void *sb_dlsym(void *handle, const char *name)
{
    if (handle == RTLD_DEFAULT && name && name[0] == 'g' && name[1] == 'l' && name[2] >= 'A' && name[2] <= 'Z')
        return sb_gl_lookup(name);
    return dlsym(handle, name);
}
