#include "cith_va_map.h"
#include "pal-enemy-lifecycle-stock.h"
#include "pal-enemy-pose.h"
#include "pal-enemy-trace.h"
#include "hle.h"
#include "recomp_types_simd.h"

#include <stdbool.h>
#include <string.h>

enum {
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, PLAY_MODE = CITH_VA_00262BD8, TITLE_ATTRACT_DEMO = 3,
    EXIT_STATE = CITH_VA_002A0070, RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    LIVE = CITH_VA_00318BA4, RETIRED = CITH_VA_00318C24, NEXT = 0xFC, RESPAWN_TIMER = 0x1F0,
    RETIRE_RETURN = CITH_VA_00025A5D, REACTIVATE_RETURN = CITH_VA_0001BB58, STOCK_RETIRE_CALLER = CITH_VA_0001B179, MASS_RETIRE_CALLER = CITH_VA_00064C4D,
    ROOMS = 8, MAX_PLACEMENTS = 0x200, MAX_GENERATION = UINT32_MAX / 2,
};

typedef struct {
    uint32_t placement, generation, retirement_actor;
    uint16_t level, model;
    bool retired;
} Entry;

static Entry entries[ROOMS][MAX_PLACEMENTS];
static unsigned counts[ROOMS];
static uint32_t active_visit, replay_actor;
static PalEnemyLifecycleSink emit;

void CITH_SUB_00025990(void);

void pal_enemy_lifecycle_stock_visit(uint32_t visit, PalEnemyLifecycleSink sink)
{
    if (visit != active_visit) {
        memset(counts, 0, sizeof counts);
        active_visit = visit;
    }
    emit = sink;
}

static bool stock_room(unsigned level, unsigned room)
{
    return level >= 3 && level <= 46 && room < ROOMS && HLE_MEM32(LEVEL) == level &&
           HLE_MEM32(ROOM) == room && HLE_MEM32(PLAY_MODE) != TITLE_ATTRACT_DEMO &&
           !HLE_MEM32(EXIT_STATE) && !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING);
}

static Entry *entry_for(const PalEnemyLifecycleEvent *event, bool create)
{
    Entry *entries_for_room = entries[event->room];
    unsigned *count = &counts[event->room];
    for (unsigned i = 0; i < *count; ++i) {
        Entry *entry = &entries_for_room[i];
        if (entry->placement == event->placement && entry->level == event->level && entry->model == event->model)
            return entry;
    }
    if (!create || *count >= MAX_PLACEMENTS) return NULL;
    Entry *entry = &entries_for_room[(*count)++];
    *entry = (Entry){.placement = event->placement, .level = event->level, .model = event->model};
    return entry;
}

void pal_enemy_lifecycle_stock_moved(uint32_t pc, uint32_t frame, uint32_t actor, uint32_t from,
                                     uint32_t to, uint32_t result)
{
    if (!active_visit || !emit || !actor || result || actor == replay_actor) return;
    const bool retiring = from == LIVE && to == RETIRED;
    const bool reactivated = pc == REACTIVATE_RETURN && from == RETIRED && to == LIVE;
    if ((!retiring && !reactivated) || HLE_MEM32(to) != actor) return;
    const unsigned level = HLE_MEM32(LEVEL), room = HLE_MEM32(ROOM);
    if (!stock_room(level, room)) return;
    PalEnemyIdentity id;
    if (!pal_enemy_authored_combat(actor, &id) || id.room != room) return;
    if (reactivated) pal_enemy_pose_stock_spawned(actor, id);

    // At 25A5D the parent is the stock retirement frame. Its bulk setup caller is not a local hit.
    const bool ordinary_retirement = retiring && pc == RETIRE_RETURN && id.phase == 0 &&
                                     frame && HLE_MEM32(frame + 4) != MASS_RETIRE_CALLER;
    PalEnemyLifecycleEvent event = {
        .visit = active_visit, .placement = id.placement, .level = (uint16_t)level,
        .room = id.room, .model = id.model,
        .kind = retiring ? PAL_ENEMY_RETIRE : PAL_ENEMY_REACTIVATE,
    };
    Entry *entry = entry_for(&event, ordinary_retirement);
    if (!entry) return;
    if (ordinary_retirement) {
        if (entry->retirement_actor == actor) return;
        entry->retired = true;
        entry->retirement_actor = actor;
    } else if (retiring) {
        /* Capture or a model-specific retirement is not an ordinary generation change. */
        if (entry->retirement_actor == actor) entry->retirement_actor = 0;
        return;
    } else {
        if (id.phase != 3 || entry->retirement_actor != actor || entry->generation == MAX_GENERATION) return;
        ++entry->generation;
        entry->retired = false;
        entry->retirement_actor = 0;
    }
    event.generation = entry->generation;
    emit(&event);
}

static uint32_t find_actor(const PalEnemyLifecycleEvent *event, uint32_t list)
{
    uint32_t actor = HLE_MEM32(list);
    for (unsigned i = 0; actor && i < ROOMS * MAX_PLACEMENTS; ++i, actor = HLE_MEM32(actor + NEXT)) {
        PalEnemyIdentity id;
        if (pal_enemy_authored_combat(actor, &id) && id.placement == event->placement &&
            id.room == event->room && id.model == event->model)
            return actor;
    }
    return 0;
}

static bool stock_retire(uint32_t actor)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    replay_actor = actor;
    g_esp -= 8;
    HLE_MEM32(g_esp) = STOCK_RETIRE_CALLER;
    HLE_MEM32(g_esp + 4) = actor;
    CITH_SUB_00025990();
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    replay_actor = 0;
    return HLE_MEM32(RETIRED) == actor;
}

PalEnemyLifecycleResult pal_enemy_lifecycle_stock_apply(const PalEnemyLifecycleEvent *event)
{
    if (!active_visit || event->visit != active_visit || event->room >= ROOMS ||
        event->level < 3 || event->level > 46 || event->generation > MAX_GENERATION ||
        (event->kind != PAL_ENEMY_RETIRE && (event->kind != PAL_ENEMY_REACTIVATE || !event->generation)))
        return PAL_ENEMY_LIFECYCLE_STALE;

    Entry *entry = entry_for(event, false);
    if (entry && (event->generation < entry->generation ||
        (event->kind == PAL_ENEMY_REACTIVATE && event->generation == entry->generation && entry->retired)))
        return PAL_ENEMY_LIFECYCLE_STALE;
    if (!stock_room(event->level, event->room)) return PAL_ENEMY_LIFECYCLE_WAIT;

    const uint32_t actor = find_actor(event, LIVE);
    if (!actor) {
        if (entry && entry->retired && entry->retirement_actor &&
            find_actor(event, RETIRED) == entry->retirement_actor) {
            if (event->kind == PAL_ENEMY_RETIRE && entry->generation == event->generation)
                return PAL_ENEMY_LIFECYCLE_DONE;
            if (event->kind == PAL_ENEMY_REACTIVATE && event->generation > entry->generation) {
                PalEnemyIdentity id;
                if (pal_enemy_authored_combat(entry->retirement_actor, &id) && id.phase < 2) {
                    /* A paused peer missed the countdown; keep stock spawn animation and callbacks. */
                    HLE_MEM32(entry->retirement_actor + RESPAWN_TIMER) = 0;
                }
            }
        }
        return PAL_ENEMY_LIFECYCLE_WAIT;
    }
    if (!entry) entry = entry_for(event, true);
    if (!entry) return PAL_ENEMY_LIFECYCLE_WAIT;

    /* A later receipt can be the first observed generation after loading this original placement. */
    if (event->kind == PAL_ENEMY_RETIRE && !stock_retire(actor)) return PAL_ENEMY_LIFECYCLE_WAIT;
    entry->generation = event->generation;
    entry->retired = event->kind == PAL_ENEMY_RETIRE;
    entry->retirement_actor = entry->retired ? actor : 0;
    return entry->retired ? PAL_ENEMY_LIFECYCLE_REPLAYED : PAL_ENEMY_LIFECYCLE_DONE;
}
