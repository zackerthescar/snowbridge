#ifndef SB_CF_INTERNAL_H
#define SB_CF_INTERNAL_H
#include <CoreFoundation/CoreFoundation.h>
struct SBCFObjectHeader { unsigned type; long refs; void (*destroy)(void *); };
void *SBCFObjectCreate(unsigned type, size_t size, void (*destroy)(void *)); /* type >= 64; first member must be struct SBCFObjectHeader */
#endif
