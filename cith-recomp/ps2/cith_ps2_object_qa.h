#pragma once

#include <cstdint>

#include "cith_ps2_stock_sync.h"

class PS2Runtime;

// PS2 side of the shared object QA (coop/pal-object-qa-core.c, CITH_PAL_OBJECT_QA=1), 1:1 with the Xbox:
// F6 Types/Instances, F7 Category, F10/F11 browse the level's objects, F9 teleports the Cat, F12 freezes,
// plus the QA tour command files (CITH_PAL_QA_TOUR_DIR, coop/qa-tour.py).
namespace cith
{
    void objectQaInit(uint8_t *rdram, PS2Runtime *runtime, StockCallGuest4Fn callGuest4Fn);
    // At UPDATE_Part2 entry (the Xbox game frame): runs QA input, the tour and warps.
    // True while the QA freeze holds this game's update.
    bool objectQaFrame(uint8_t *rdram, PS2Runtime &runtime);
} // namespace cith
