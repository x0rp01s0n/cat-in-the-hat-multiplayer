#include "portal_hook.h"
#include "hle.h"

HLE_IMPORT_VAR(LEVELEXIT_eExitState);
HLE_IMPORT_VAR(LEVELEXIT_uRequestedLevel);
HLE_ORIGINAL(HUB_UpdateStates);

static CithLevelEntryRequested on_level_entry_requested;

void cith_observe_level_entry_requested(CithLevelEntryRequested observer)
{
    on_level_entry_requested = observer;
}

static uint32_t campaign_id(uint32_t pal_level)
{
    switch (pal_level) {
    case 6: return 1;    // Grandfather Clock
    case 18: return 11;  // Trouble Bath
    default: return 0;   // Not mapped by the pilot.
    }
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_HUB_UpdateStates(void);
void __real_hle_HUB_UpdateStates(void);
HLE_EXPORT(HUB_UpdateStates) { __wrap_hle_HUB_UpdateStates(); }
void __real_hle_HUB_UpdateStates(void)
#else
HLE_EXPORT(HUB_UpdateStates)
#endif
{
    enum { EXIT_NONE = 0, EXIT_HUB_TO_LEVEL = 3 };
    const uint32_t state = hle_var_LEVELEXIT_eExitState;
    const uint32_t level = hle_var_LEVELEXIT_uRequestedLevel;
    const CithLevelEntryRequested observer = on_level_entry_requested;
    const int watching = observer && state && level && HLE_MEM32(state) == EXIT_NONE;

    HLE_CALL_ORIGINAL(HUB_UpdateStates);

    if (watching && HLE_MEM32(state) == EXIT_HUB_TO_LEVEL) {
        const uint32_t id = campaign_id(HLE_MEM32(level));
        if (id) observer(id);
    }
}
