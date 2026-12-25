#ifndef SNOWBRIDGE_POLICY_H
#define SNOWBRIDGE_POLICY_H
#include <stdint.h>
/* Remove HELLO capability bits whose Linux path is not implemented/verified (see policy.c, docs/executor.md). */
void SBPolicyMaskCaps(uint64_t *caps);
void SBPolicyMaskFeatures(uint32_t *features, uint32_t *features2, uint32_t *features3);
#endif
