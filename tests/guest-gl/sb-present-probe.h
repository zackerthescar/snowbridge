/* SPDX-License-Identifier: GPL-2.0-or-later
 * Presentation meter, device side (tests/guest-gl/present.py).  Off unless SNOWBRIDGE_PRESENT_PROBE=<log file> is set.
 *
 * Call once for every rectangle published to the console, after the pixels are in the scanout surface:
 *     sb_present_probe(surface_data(s), surface_stride(s), surface_width(s), surface_height(s), x, y, w, h);
 * (32 bpp surfaces; anything else is ignored.)  It only reads pixels.
 *
 * "<log>.conf" (re-read when it changes) holds "x y_top y_bottom cell": screen position of the frame-number codes
 * drawn by framemark.m; x < 0 or no file = no codes, only the frame hash.
 * One text line per call:  t_ns x y w h code_top code_bottom hash
 *   t_ns  CLOCK_MONOTONIC;  code_* = frame number, -1 if no valid code there;  hash over a 256x144 pixel grid.
 */
#ifndef SB_PRESENT_PROBE_H
#define SB_PRESENT_PROBE_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

#define SB_CODE_CELLS 25 /* marker W B W W, 20 bits of frame number (MSB first), even parity */

struct sb_probe {
    int state;                  /* 0 not looked, 1 on, -1 off */
    FILE *log;
    char conf[4096];
    int x, y0, y1, cell;
    int64_t conf_checked, flushed, conf_mtime;
};

static inline int64_t sb_probe_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static inline long sb_probe_code(const uint8_t *data, int stride, int width, int height, int x, int y, int cell)
{
    if (cell < 1 || x < 0 || y < 0 || x + SB_CODE_CELLS * cell > width || y + cell > height) {
        return -1;
    }
    const uint8_t *row = data + (size_t)(y + cell / 2) * stride;
    uint32_t bits = 0;
    for (int i = 0; i < SB_CODE_CELLS; i++) {
        bits = bits << 1 | (row[(x + i * cell + cell / 2) * 4 + 1] > 128);  /* green of B8G8R8x8 */
    }
    if (bits >> 21 != 0xb) {    /* 1011 */
        return -1;
    }
    uint32_t n = bits >> 1 & 0xfffff;
    return (__builtin_parity(n) ^ (bits & 1)) ? -1 : (long)n;
}

static inline void sb_present_probe(const void *pixels, int stride, int width, int height, int x, int y, int w, int h)
{
    static struct sb_probe p;
    if (p.state < 0) {
        return;
    }
    if (!p.state) {
        const char *path = getenv("SNOWBRIDGE_PRESENT_PROBE");
        p.log = path && *path ? fopen(path, "a") : NULL;
        p.state = p.log ? 1 : -1;
        if (!p.log) {
            return;
        }
        setvbuf(p.log, NULL, _IOFBF, 1 << 16);
        snprintf(p.conf, sizeof(p.conf), "%s.conf", path);
        p.x = -1;
    }
    int64_t now = sb_probe_now();
    if (now - p.conf_checked > 100000000) {
        struct stat st;
        p.conf_checked = now;
        int64_t m = stat(p.conf, &st) ? 0 : (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
        if (m != p.conf_mtime) {
            p.conf_mtime = m;
            FILE *f = m ? fopen(p.conf, "r") : NULL;
            if (!f || fscanf(f, "%d %d %d %d", &p.x, &p.y0, &p.y1, &p.cell) != 4) {
                p.x = -1;
            }
            if (f) {
                fclose(f);
            }
        }
    }
    if (width < 256 || height < 144 || stride < width * 4) {
        return;
    }
    const uint8_t *data = pixels;
    uint64_t hash = 1469598103934665603ull;     /* FNV-1a over a grid of the whole surface */
    for (int gy = 0; gy < 144; gy++) {
        const uint32_t *row = (const uint32_t *)(data + (size_t)(gy * height / 144 + height / 288) * stride);
        for (int gx = 0; gx < 256; gx++) {
            hash = (hash ^ (row[gx * width / 256 + width / 512] & 0xffffff)) * 1099511628211ull;
        }
    }
    long top = p.x < 0 ? -1 : sb_probe_code(data, stride, width, height, p.x, p.y0, p.cell);
    long bottom = p.x < 0 ? -1 : sb_probe_code(data, stride, width, height, p.x, p.y1, p.cell);
    fprintf(p.log, "%lld %d %d %d %d %ld %ld %llx\n", (long long)now, x, y, w, h, top, bottom, (unsigned long long)hash);
    if (now - p.flushed > 100000000) {
        fflush(p.log);
        p.flushed = now;
    }
}
#endif
