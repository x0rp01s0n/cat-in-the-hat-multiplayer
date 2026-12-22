#ifndef CITH_PORTAL_HOOK_H
#define CITH_PORTAL_HOOK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Request only, before load. campaign_level uses the existing Co-op campaign IDs.
typedef void (*CithLevelEntryRequested)(uint32_t campaign_level);
void cith_observe_level_entry_requested(CithLevelEntryRequested observer);

#ifdef __cplusplus
}
#endif

#endif
