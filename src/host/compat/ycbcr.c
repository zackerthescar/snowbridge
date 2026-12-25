/* SnowBridge compat: GL_APPLE_ycbcr_422 as a CPU conversion to RGBA8.
 * Sampling a YCBCR_422_APPLE texture returns ITU-R BT.601 video-range RGB (the conversion QuickTime's 2vuy/yuvs
 * data is defined with).  The conversion is done at upload; the texture itself is an ordinary RGBA8 texture. */
#include "sb-ycbcr.h"
#include <stdint.h>

static inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
static inline void put(uint8_t *d, int y, int cb, int cr)
{
    int c = y - 16, u = cb - 128, v = cr - 128;
    int r = (298 * c + 409 * v + 128) >> 8;
    int g = (298 * c - 100 * u - 208 * v + 128) >> 8;
    int b = (298 * c + 516 * u + 128) >> 8;
    d[0] = clamp8(r); d[1] = clamp8(g); d[2] = clamp8(b); d[3] = 255;
}
/* GL_UNSIGNED_SHORT_8_8_REV_APPLE on a little-endian host: bytes Cb Y0 Cr Y1 ("2vuy").
 * GL_UNSIGNED_SHORT_8_8_APPLE: bytes Y0 Cb Y1 Cr ("yuvs"). */
int sb_ycbcr_to_rgba(const uint8_t *src, size_t src_stride, int w, int h, unsigned type, uint8_t *dst)
{
    if (w <= 0 || h <= 0 || (w & 1) || (type != SB_UNSIGNED_SHORT_8_8_APPLE && type != SB_UNSIGNED_SHORT_8_8_REV_APPLE)) return -1;
    for (int y = 0; y < h; ++y) {
        const uint8_t *s = src + (size_t)y * src_stride; uint8_t *d = dst + (size_t)y * w * 4;
        for (int x = 0; x < w; x += 2, s += 4, d += 8) {
            int y0, y1, cb, cr;
            if (type == SB_UNSIGNED_SHORT_8_8_REV_APPLE) { cb = s[0]; y0 = s[1]; cr = s[2]; y1 = s[3]; }
            else { y0 = s[0]; cb = s[1]; y1 = s[2]; cr = s[3]; }
            put(d, y0, cb, cr); put(d + 4, y1, cb, cr);
        }
    }
    return 0;
}
