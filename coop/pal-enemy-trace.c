#include "cith_va_map.h"
#include "pal-enemy-trace.h"
#include "pal-env.h"
#include "hle.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    AUTHORED_RETURN = CITH_VA_0007C4DE, FRAME_RETURN = CITH_VA_000D9582,
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, PLACEMENTS = CITH_VA_002C4064, GAME_TIME = CITH_VA_002C4ED0,
    LIVE_ENEMIES = CITH_VA_00318BA4, RETIRED_ENEMIES = CITH_VA_00318C24,
    TYPE = 0x50, MODEL = 0x52, ID = 0x54, FLAGS = 0x5C, NEXT = 0xFC,
    MODEL_ROW = 0x1D0, ACTION = 0x1D8, PHASE = 0x1DC, PLACEMENT = 0x200,
    MODEL_UPDATE = 0x44,
    ENEMY = 10, ROOMS = 8, PLACEMENTS_PER_ROOM = 0x200,
};

typedef struct { uint32_t actor, record, offset; } Placement;

static Placement placements[ROOMS][PLACEMENTS_PER_ROOM];
static unsigned placement_level, last_room = ROOMS;
static double last_time, next_sample;

void __real_sub_0001A270(void);
void __real_sub_0001AF90(void);

static bool trace_enabled(void)
{
    const char *enabled = PAL_ENV(ENEMY_TRACE);
    return enabled && strcmp(enabled, "1") == 0;
}

bool pal_enemy_physics_enabled(void)
{
    const char *physics = PAL_ENV(ENEMY_PHYSICS);
    if (physics) return !strcmp(physics, "1");
    const char *legacy = PAL_ENV(ENEMY_POSE), *dir = getenv("CITH_SESSION_DIR"),
               *seat = getenv("CITH_SESSION_SLOT");
    return dir && *dir && seat && (!strcmp(seat, "1") || !strcmp(seat, "2")) &&
           (!legacy || strcmp(legacy, "1"));
}

static bool track_enabled(void)
{
    const char *legacy = PAL_ENV(ENEMY_POSE);
    return trace_enabled() || (legacy && !strcmp(legacy, "1")) || pal_enemy_physics_enabled();
}

static unsigned read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static bool current_level(unsigned level)
{
    if (level != placement_level) {
        memset(placements, 0, sizeof placements);
        placement_level = level;
        last_room = ROOMS;
    }
    return level >= 3 && level <= 46;
}

static Placement *placement(unsigned id)
{
    unsigned room = id & 15u, ordinal = id >> 4;
    /* Stock's saturated ordinal 0x200 is no longer unique. */
    return room < ROOMS && ordinal > 0 && ordinal < PLACEMENTS_PER_ROOM
        ? &placements[room][ordinal] : NULL;
}

static bool combat_actor(uint32_t actor)
{
    if (!actor || read16(actor + TYPE) != ENEMY || !pal_enemy_combat_model(read16(actor + MODEL)))
        return false;
    uint32_t row = HLE_MEM32(actor + MODEL_ROW);
    return row && HLE_MEM32(row + MODEL_UPDATE);
}

bool pal_enemy_authored_combat(uint32_t actor, PalEnemyIdentity *out)
{
    if (placement_level != HLE_MEM32(LEVEL) || !combat_actor(actor)) return false;
    unsigned id = read16(actor + ID);
    const Placement *entry = placement(id);
    if (!entry || entry->actor != actor || entry->record != HLE_MEM32(actor + PLACEMENT)) return false;
    *out = (PalEnemyIdentity){entry->offset, (uint16_t)(id & 15u),
                               (uint16_t)read16(actor + MODEL), (uint16_t)read16(actor + PHASE)};
    return true;
}

void __wrap_sub_0001A270(void)
{
    bool enabled = track_enabled();
    bool authored = enabled && HLE_MEM32(g_esp) == AUTHORED_RETURN;
    uint32_t record = authored ? HLE_ARG(1) : 0;
    uint32_t first_record = authored ? HLE_MEM32(PLACEMENTS) : 0;
    __real_sub_0001A270();
    if (!enabled || !current_level(HLE_MEM32(LEVEL)) || !combat_actor(g_eax)) return;

    uint32_t actor = g_eax;
    Placement *entry = placement(read16(actor + ID));
    if (!entry) return;
    if (authored && first_record && record >= first_record && HLE_MEM32(actor + PLACEMENT) == record)
        *entry = (Placement){actor, record, record - first_record};
    else if (entry->actor == actor)
        *entry = (Placement){0};
}

static void report(unsigned level, unsigned room, double time, uint32_t list, const char *presence)
{
    uint32_t actor = HLE_MEM32(list);
    for (unsigned n = 0; actor && n < ROOMS * PLACEMENTS_PER_ROOM;
         ++n, actor = HLE_MEM32(actor + NEXT)) {
        PalEnemyIdentity identity;
        if (!pal_enemy_authored_combat(actor, &identity)) continue;
        unsigned id = read16(actor + ID);

        float m[16];
        memcpy(m, HLE_PTR(actor), sizeof m);
        fprintf(stderr, "coop enemy: sample level=%u room=%u current_room=%u id=0x%04x "
                "placement=0x%x model=%u list=%s phase=%u action=%u flags=0x%08x time=%.3f "
                "x=%.3f y=%.3f z=%.3f basis=[%.6f %.6f %.6f; %.6f %.6f %.6f; %.6f %.6f %.6f]\n",
                level, identity.room, room, id, identity.placement, identity.model,
                presence, identity.phase, HLE_MEM32(actor + ACTION), HLE_MEM32(actor + FLAGS),
                time, m[12], m[13], m[14], m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]);
    }
}

void __wrap_sub_0001AF90(void)
{
    bool frame = trace_enabled() && HLE_MEM32(g_esp) == FRAME_RETURN;
    __real_sub_0001AF90();
    if (!frame) return;

    unsigned level = HLE_MEM32(LEVEL), room = HLE_MEM32(ROOM);
    if (!current_level(level) || room >= ROOMS) return;
    double time;
    memcpy(&time, HLE_PTR(GAME_TIME), sizeof time);
    if (!isfinite(time)) return;
    if (time < last_time || room != last_room) next_sample = time;
    last_time = time;
    last_room = room;
    if (time < next_sample) return;
    next_sample = time + 0.25;
    report(level, room, time, LIVE_ENEMIES, "live");
    report(level, room, time, RETIRED_ENEMIES, "retired");
}
