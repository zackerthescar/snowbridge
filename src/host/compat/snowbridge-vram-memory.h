/* Linux replacement for vim-vram-memory.h (Mach shared-memory import).  Phase 1: the shared VRAM/RAM
 * mappings are never available, so the executor does not advertise DG_CAP_VRAM_DRAWABLES /
 * DG_CAP_RAM_DRAWABLES and guests use the bounded stream/scatter path.  Phase 2 would import a
 * memfd/shm region here. */
#ifndef SNOWBRIDGE_VRAM_MEMORY_H
#define SNOWBRIDGE_VRAM_MEMORY_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <pthread.h>
#include <sys/types.h>
#include <IOSurface/IOSurface.h>
#define VIM_VRAM_MEMORY_LIMIT (16ull*1024*1024*1024)
#define VIM_SHARED_RAM_MEMORY_LIMIT (1ull<<40)
#define VIMSharedMemoryLimit(region_count) ((region_count)?VIM_SHARED_RAM_MEMORY_LIMIT:VIM_VRAM_MEMORY_LIMIT)
#define VIM_SHARED_RAM_REGIONS 16
#define BOOTSTRAP_MAX_NAME_LEN 128
typedef uint32_t mach_msg_timeout_t;
typedef uint64_t mach_vm_address_t;
typedef uint64_t mach_vm_size_t;
struct VIMSharedRAMRange { uint64_t guest,offset,bytes; };
struct VIMVRAMMemoryMapping {
    mach_vm_address_t address;mach_vm_size_t bytes;
    uint32_t region_count;
    struct VIMSharedRAMRange regions[VIM_SHARED_RAM_REGIONS];
};
static inline int VIMSharedRAMRangesValid(const struct VIMSharedRAMRange *ranges,unsigned count,uint64_t bytes)
{
    if(count>VIM_SHARED_RAM_REGIONS)return 0;
    for(unsigned i=0;i<count;++i){
        const struct VIMSharedRAMRange *r=&ranges[i];
        if(!r->bytes || ((r->guest|r->offset|r->bytes)&4095) || r->guest>UINT64_MAX-r->bytes ||
           r->offset>bytes || r->bytes>bytes-r->offset ||
           (i && r->guest<ranges[i-1].guest+ranges[i-1].bytes))return 0;
    }
    return 1;
}
static inline kern_return_t VIMVRAMMemoryImport(const char *service,pid_t producer,
    struct VIMVRAMMemoryMapping *out,mach_msg_timeout_t timeout)
{(void)service;(void)producer;(void)out;(void)timeout;return KERN_FAILURE;}
static inline void VIMVRAMMemoryUnmap(struct VIMVRAMMemoryMapping *mapping){memset(mapping,0,sizeof(*mapping));}
static inline kern_return_t VIMSharedRAMMapPages(const struct VIMVRAMMemoryMapping *ram,
    const uint64_t *pages,unsigned count,struct VIMVRAMMemoryMapping *out)
{(void)ram;(void)pages;(void)count;(void)out;return KERN_FAILURE;}
#endif
