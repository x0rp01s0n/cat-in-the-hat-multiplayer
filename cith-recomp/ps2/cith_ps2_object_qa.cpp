#include "cith_ps2_object_qa.h"

#include "cith_ps2_addrs.h"
#include "cith_ps2_stock_sync.h"
#include "ps2_runtime.h"

#include <cstdio>
#include <cstring>

extern "C" {
#include "pal-bonus-sync.h"
#include "pal-lobby-notice.h"
#include "pal-net.h"
#include "pal-object-qa.h"
#include "pal-pause.h"
#include "pal-platform.h"
#include "pal-player.h"
#include "pal-team.h"
}

using namespace cith_ps2_addrs;

namespace
{
    constexpr uint32_t kHouseLevel = 1u;
    constexpr uint32_t kLevelMax = 46u;
    constexpr uint32_t kRoomLimit = 16u;
    constexpr uint32_t kLoadRequestedLevel = 5u; // LEVELEXIT_eExitState LOAD_REQUESTED_LEVEL
    constexpr uint64_t kRouteTimeoutMs = 35000u;

    // PS2 twins of the Xbox globals coop/pal-object-qa.c reads. Room catalog: LEVEL_Level, 16 sections of
    // 0x40 bytes (+4 player path data, +0x10 start points, +0x1C placements). Live room: PLAYERPATH_pData and
    // PLAYERPATH_pStartPoints. Camera presets: CAMERA_data, 0x20 per preset (CAMERA_SetCamera).
    const PalObjectQAMap kMap = {
        kVa_MAIN_uCurLevel, kVa_LEVEL_nActiveSection, kVa_LEVELEXIT_eExitState,
        kVa_CAMERA_WorldToCameraMatrix, kVa_CAMERA_Camera, kVa_CAMERA_data, kVa_LEVEL_bAllRegionsOn,
        kVa_PLAYERPATH_pData, kVa_PLAYERPATH_pStartPoints, kVa_LEVEL_Level,
    };

    uint8_t *g_rdram = nullptr;
    PS2Runtime *g_runtime = nullptr;
    cith::StockCallGuest4Fn g_callGuest4 = nullptr;

    uint32_t g_routeLevel = 0u;
    uint64_t g_routeUntil = 0u;
    bool g_wasFrozen = false;

    uint32_t r32(uint32_t va)
    {
        uint32_t v;
        std::memcpy(&v, g_rdram + (va & PS2_RAM_MASK), sizeof v);
        return v;
    }

    void w32(uint32_t va, uint32_t v)
    {
        std::memcpy(g_rdram + (va & PS2_RAM_MASK), &v, sizeof v);
    }

    void loadLevel(uint32_t level)
    {
        w32(kVa_LEVELEXIT_uRequestedLevel, level);
        w32(kVa_LEVELEXIT_eExitState, kLoadRequestedLevel);
    }

    // Xbox qa_start_route (coop/pal-session.c). The House walk to an open portal is not ported: a level
    // request loads the level directly, like the Xbox's locked/missing-portal and level-direct entries.
    // Neither path touches the House's campaign or portal flags.
    const char *startRoute(bool house, unsigned level, bool check, bool direct)
    {
        const uint32_t current = r32(kVa_MAIN_uCurLevel);
        const int role = pal_net_role();
        if (!house && role == 2)
            return "not-host";
        if (pal_object_qa_frozen())
            return "blocked-frozen";
        if (!cith::stockSyncLevelReady(g_rdram) || pal_pause_menu_open() || cith::stockSyncHostPaused())
            return "blocked";
        if (house)
        {
            if (current == kHouseLevel)
                return check ? "ready" : "returned";
            if (pal_is_bonus_level(current))
                return "leave-bonus-in-menu";
            if (current < 3u || current > kLevelMax)
                return "blocked";
            if (check)
                return "ready";
            level = kHouseLevel;
        }
        else
        {
            if (current == level)
                return "entered";
            if (current != kHouseLevel)
                return "needs-house";
            if (level < 3u || level > kLevelMax)
                return "no-portal";
            std::fprintf(stderr, "coop object QA: direct entry to level=%u%s\n", level, direct ? "" : " (no House walk)");
        }
        loadLevel(level);
        g_routeLevel = level;
        g_routeUntil = pal_monotonic_ms() + kRouteTimeoutMs;
        std::fprintf(stderr, "coop object QA: route start level=%u from=%u\n", level, current);
        return nullptr;
    }

    void routeTick(bool ready)
    {
        if (!g_routeLevel)
            return;
        const uint32_t level = r32(kVa_MAIN_uCurLevel);
        const char *result = nullptr;
        if (ready && level == g_routeLevel)
            result = level == kHouseLevel ? "returned" : "entered";
        else if (pal_monotonic_ms() >= g_routeUntil)
            result = "route-timeout";
        if (result)
        {
            g_routeLevel = 0u;
            pal_object_qa_route_done(result);
        }
    }
} // namespace

extern "C" const PalObjectQAMap *pal_object_qa_platform_map(void)
{
    return &kMap;
}

extern "C" void *pal_object_qa_platform_ptr(uint32_t address)
{
    return g_rdram + (address & PS2_RAM_MASK);
}

// The shortcut keys come from cith_ps2_main.cpp (pollInteractiveControls).
extern "C" void pal_object_qa_platform_input(void) {}

// Xbox 0xCB580 with (id, 0, 1): PLAYERPATH_InitialiseAtStartOfPath(start point, use end node, set camera).
extern "C" bool pal_object_qa_platform_spawn(unsigned marker_id)
{
    if (!g_runtime || !g_callGuest4)
        return false;
    return g_callGuest4(*g_runtime, kVa_PLAYERPATH_InitialiseAtStartOfPath, marker_id, 0u, 1u, 0u) != 0u;
}

// Xbox NEXT_ROOM / SPAWN_ID / gateway end 0x58F00: LVLEXIT_nRequestedLevelSection, PLAYERPATH_nStartPoint and
// SCRIPTS_GatewayLeaveSection (exit state 2; LEVEL_Init then spawns at the start point's end node).
extern "C" void pal_object_qa_platform_leave_room(unsigned room)
{
    w32(kVa_LVLEXIT_nRequestedLevelSection, room);
    w32(kVa_PLAYERPATH_nStartPoint, 0u);
    if (g_runtime && g_callGuest4)
        g_callGuest4(*g_runtime, kVa_SCRIPTS_GatewayLeaveSection, 0u, 0u, 0u, 0u);
}

namespace cith
{
    void objectQaInit(uint8_t *rdram, PS2Runtime *runtime, StockCallGuest4Fn callGuest4Fn)
    {
        g_rdram = rdram;
        g_runtime = runtime;
        g_callGuest4 = callGuest4Fn;
    }

    bool objectQaFrame(uint8_t *rdram, PS2Runtime &runtime)
    {
        if (!stockSyncQaEnabled() || !rdram)
            return false;
        g_rdram = rdram;
        g_runtime = &runtime;
        const uint32_t level = r32(kVa_MAIN_uCurLevel), room = r32(kVa_LEVEL_nActiveSection);
        const bool ready = stockSyncLevelReady(rdram);
        const bool playable = level >= 3u && level <= kLevelMax && ready;
        const bool canWarp = playable && room < kRoomLimit && !pal_pause_cat_frozen() && !pal_pause_menu_open() &&
                             !stockSyncHostPaused() && !pal_team_hold_cat(level, room);
        // A solo game is seat 1, as the tour expects.
        const unsigned seat = pal_player_local_seat() ? pal_player_local_seat() : 1u;
        routeTick(ready);
        const bool frozen = pal_object_qa_frame(ready, canWarp, seat, startRoute);
        if (frozen != g_wasFrozen)
        {
            g_wasFrozen = frozen;
            pal_lobby_notice_push(frozen ? "QA: Frozen" : "QA: Running", 0xFFDAB667u, 2400u);
        }
        return frozen;
    }
} // namespace cith
