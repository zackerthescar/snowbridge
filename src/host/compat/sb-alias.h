#ifndef SB_ALIAS_H
#define SB_ALIAS_H
#include <GL/gl.h>
#include <stdint.h>
#include <stddef.h>
struct sb_alias;
int sb_alias_available(void);
struct sb_alias *sb_alias_create(int w, int h, GLenum internal);     /* NULL: unsupported format/driver -> caller falls back */
struct sb_alias *sb_alias_retain(struct sb_alias *a);
void sb_alias_release(struct sb_alias *a);
int sb_alias_matches(const struct sb_alias *a, int w, int h, GLenum internal);
int sb_alias_import(struct sb_alias *a, GLenum target, GLuint tex);   /* current context; -1 fail, 0 in place, 1 name re-created */
void sb_alias_unimport(GLenum target, GLuint tex);                    /* back to an ordinary empty (mutable) texture of the same name */
void sb_alias_publish(struct sb_alias *a);                            /* producer: fence after this context's work */
void sb_alias_wait(struct sb_alias *a, uint64_t *seen);               /* consumer: server-side wait */
void sb_alias_stats(char *buf, size_t n);
#endif
