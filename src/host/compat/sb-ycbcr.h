#ifndef SB_YCBCR_H
#define SB_YCBCR_H
#include <stddef.h>
#include <stdint.h>
#define SB_YCBCR_422_APPLE 0x85B9
#define SB_UNSIGNED_SHORT_8_8_APPLE 0x85BA
#define SB_UNSIGNED_SHORT_8_8_REV_APPLE 0x85BB
int sb_ycbcr_to_rgba(const uint8_t *src, size_t src_stride, int w, int h, unsigned type, uint8_t *dst);
#endif
