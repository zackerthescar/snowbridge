/* SPDX-License-Identifier: GPL-2.0-or-later
 * SnowBridge presentation hand-off between the GL executor (libsnowbridge-host.so) and the QEMU device (DESIGN.md
 * "Presentation redesign").  All symbols are optional: without them the device uses the framebuffer-mirror path. */
#ifndef SB_PRESENT_H
#define SB_PRESENT_H
#include <stdint.h>

#define SB_PRESENT_MAX_PLANES 4
struct SBFrame {                 /* valid only during present(); the consumer dups the fds it keeps */
    uint32_t struct_size;
    uint32_t y0_top;             /* 1: the first row of the buffer is the top of the screen */
    uint64_t buffer_id;          /* same id => same storage and layout (import once); never reused */
    uint64_t serial;             /* this publication, for SBPresentRelease / SBPresentRead */
    uint32_t width, height;
    uint32_t fourcc;             /* DRM_FORMAT_* */
    uint32_t num_planes;
    uint64_t modifier;
    int fd[SB_PRESENT_MAX_PLANES];
    uint32_t offset[SB_PRESENT_MAX_PLANES], stride[SB_PRESENT_MAX_PLANES];
    uint64_t guest_offset;       /* where this image lives in the guest framebuffer */
    uint32_t guest_pitch;
};
struct SBPresentConsumer {
    uint32_t struct_size;
    void *opaque;
    /* executor thread, only after the GPU finished the frame.  Must not block. */
    void (*present)(void *opaque, const struct SBFrame *frame);
    /* guest presentation is gone (service closed, context lost): back to the 2D console */
    void (*stopped)(void *opaque);
};
/* 0, or an errno value if this GPU/driver cannot export.  NULL unregisters; no callback runs after it returns. */
typedef int (*SBPresentRegisterFn)(const struct SBPresentConsumer *consumer);
/* The consumer no longer reads that publication's storage.  It holds at most two (shown and newest). */
typedef void (*SBPresentReleaseFn)(uint64_t serial);
/* BGRA, top row first, into dst; done() runs on the executor thread.  For displays without GL. */
typedef int (*SBPresentReadFn)(uint64_t serial, void *dst, uint32_t dst_pitch,
                               void (*done)(void *opaque, int ok), void *opaque);
/* Keep copying presented frames into the guest framebuffer (coalesced, off the presentation path).  Default: off while
 * a consumer is registered. */
typedef void (*SBPresentSetMirrorFn)(int on);
#endif
