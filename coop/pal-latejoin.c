#include "cith_va_map.h"
#include "pal-latejoin.h"
#include "pal-bonus-sync.h"
#include "pal-campaign.h"
#include "pal-lobby.h"
#include "hle.h"

#include <stdbool.h>
#include <stdio.h>

HLE_ORIGINAL(CITH_PalLoadRoom);
HLE_ORIGINAL(CITH_PalLoadCatalog);
HLE_IMPORT_VAR(CITH_ActivePad);
HLE_IMPORT_VAR(CITH_PadAwaitingStart);

enum {
    CURRENT_LEVEL = CITH_VA_00262F90, CURRENT_ROOM = CITH_VA_00262F0C,
    NEXT_LEVEL = CITH_VA_00262F20, NEXT_ROOM = CITH_VA_00262F24, SPAWN_MARKER = CITH_VA_00263020,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84, PLAY_MODE = CITH_VA_00262BD8,
    EXIT_STATE = CITH_VA_002A0070, HOUSE_PORTAL_EXIT = 3, LOAD_REQUESTED_LEVEL = 5,
    LOAD_ROOM_RETURN = CITH_VA_000A383A, LOAD_CATALOG_RETURN = CITH_VA_0009FE83,
    HOUSE = 1, FIRST_LEVEL = 3, LAST_LEVEL = 46,
    ROOM_CATALOG = CITH_VA_002A0080, ROOM_STRIDE = 0x40, ROOM_LIMIT = 16,
    PCM_HEADER = 4, PCM_SPAWNS = 0x10, SPAWN_COUNT = 0x10,
    SPAWN_STRIDE = 0x14, SPAWN_ID = 0xF, ROOM_ENTRY_MARKER = 0,
};

static unsigned pending_level, pending_room;
static unsigned direct_level, direct_room;

bool pal_latejoin_enter(unsigned level, unsigned room)
{
    const unsigned current = HLE_MEM32(CURRENT_LEVEL);
    if ((level != HOUSE && level < FIRST_LEVEL) || level > LAST_LEVEL ||
        (current && (current != HOUSE || level == HOUSE)) || HLE_MEM32(PLAY_MODE) || HLE_MEM32(EXIT_STATE) ||
        HLE_MEM32(RELOAD_PENDING) || HLE_MEM32(EXIT_PROCESSING))
        return false;

    /* Confirming the stock title claims input pad 0. Claim it without sending a button. */
    if (*(int8_t *)HLE_PTR(hle_var_CITH_ActivePad) == -1) {
        *(int8_t *)HLE_PTR(hle_var_CITH_ActivePad) = 0;
        HLE_MEM32(hle_var_CITH_PadAwaitingStart) = 0;
    }
    direct_level = level;
    direct_room = level != HOUSE && room < ROOM_LIMIT ? room : 0;
    HLE_MEM32(NEXT_LEVEL) = level;
    HLE_MEM32(EXIT_STATE) = LOAD_REQUESTED_LEVEL;
    fprintf(stderr, "CITH Co-op: guest requested direct PAL level %u room %u\n", direct_level, direct_room);
    return true;
}

void pal_latejoin_arm(unsigned level, unsigned room)
{
    pending_level = level;
    pending_room = room < ROOM_LIMIT ? room : 0;
}

static bool has_room_entry(unsigned room)
{
    const uint32_t entry = ROOM_CATALOG + room * ROOM_STRIDE;
    if (!HLE_MEM32(entry))
        return false;

    /* The archive has already populated the same PCM pointers the loader will use. */
    const uint32_t header = HLE_MEM32(entry + PCM_HEADER);
    const uint32_t spawns = HLE_MEM32(entry + PCM_SPAWNS);
    if (!header || !spawns)
        return false;

    const int32_t count = (int32_t)HLE_MEM32(header + SPAWN_COUNT);
    for (int32_t i = 0; i < count; ++i)
        if (*(const uint8_t *)HLE_PTR(spawns + (uint32_t)i * SPAWN_STRIDE + SPAWN_ID) == ROOM_ENTRY_MARKER)
            return true;
    return false;
}

HLE_EXPORT(CITH_PalLoadCatalog)
{
    HLE_CALL_ORIGINAL(CITH_PalLoadCatalog);
    if (HLE_MEM32(g_esp) == LOAD_CATALOG_RETURN && HLE_MEM32(CURRENT_LEVEL) == HOUSE &&
        pal_session_guest_start_mode() != 1u)
        pal_campaign_receive();
    if (!direct_level || HLE_MEM32(g_esp) != LOAD_CATALOG_RETURN || HLE_MEM32(EXIT_STATE) != LOAD_REQUESTED_LEVEL)
        return;

    const unsigned level = direct_level, room = direct_room;
    direct_level = direct_room = 0;
    /* Stock archive mounting sets its first room. Select another only after its PCM is present. */
    if (room && HLE_MEM32(CURRENT_LEVEL) == level && has_room_entry(room)) {
        HLE_MEM32(CURRENT_ROOM) = HLE_MEM32(NEXT_ROOM) = room;
        HLE_MEM32(SPAWN_MARKER) = ROOM_ENTRY_MARKER;
        fprintf(stderr, "[CITH Co-op] late join PAL level=%u stock room=%u marker=%u\n",
                level, room, (unsigned)ROOM_ENTRY_MARKER);
    }
}

HLE_EXPORT(CITH_PalLoadRoom)
{
    if (pending_room && HLE_MEM32(g_esp) == LOAD_ROOM_RETURN && HLE_MEM32(EXIT_STATE) == HOUSE_PORTAL_EXIT) {
        const unsigned room = pending_room;
        pending_room = 0;
        if (HLE_MEM32(CURRENT_LEVEL) == pending_level && has_room_entry(room)) {
            HLE_MEM32(NEXT_ROOM) = room;
            HLE_MEM32(SPAWN_MARKER) = ROOM_ENTRY_MARKER;
            fprintf(stderr, "[CITH Co-op] late join PAL level=%u stock room=%u marker=%u\n",
                    pending_level, room, (unsigned)ROOM_ENTRY_MARKER);
        }
    }
    HLE_CALL_ORIGINAL(CITH_PalLoadRoom);
    pal_bonus_room_loaded();
}
