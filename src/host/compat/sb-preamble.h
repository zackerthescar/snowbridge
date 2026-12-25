/* Force-included into the executor translation unit (-include). */
#ifndef SB_PREAMBLE_H
#define SB_PREAMBLE_H
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <dlfcn.h>
#include <stdint.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>
/* The executor feature-probes GL entry points with dlsym(RTLD_DEFAULT,"glFoo"): answer from the host driver. */
void *sb_dlsym(void *handle, const char *name);
#define dlsym(h, n) sb_dlsym((h), (n))
#endif
