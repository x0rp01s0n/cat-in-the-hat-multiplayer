/* Filter local pickup contact and observe accepted PAL stock awards. */
#include "cith_va_map.h"
#include "hle.h"
#include "pal-env.h"
#include "pal-bonus-sync.h"
#include "pal-magic-sync.h"
#include "pal-pause.h"
#include "pal-team.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HLE_ORIGINAL(CITH_CollectibleContact);

enum {
    AWARD_RETURN = CITH_VA_000BC5F9,
    MAGIC_AWARD = CITH_VA_000BD4F0, CAKE_AWARD = CITH_VA_000BD0B0, HEART_AWARD = CITH_VA_000BCE70, CLAPPER_AWARD = CITH_VA_000BDFF0,
    ROOM = CITH_VA_00262F0C, LEVEL = CITH_VA_00262F90, LEVEL_COUNT = 0x2F,
    PICKUP_SUBTYPE = 0x52, PICKUP_ID = 0x54,
    MAGIC = CITH_VA_002CE284, MAGIC_LEVEL_STRIDE = 0x10,
    LIVES = CITH_VA_002DD898, LIVES_TARGET = CITH_VA_002DD899, HP = CITH_VA_002DD89A, HP_TARGET = CITH_VA_002DD89B,
};

typedef void (*StockFunction)(void);

typedef struct {
    unsigned magic, lives, lives_target, hp, hp_target;
} Counters;

StockFunction __real_recomp_lookup_manual(uint32_t address);
void CITH_SUB_000BD4F0(void);
void CITH_SUB_000BD0B0(void);
void CITH_SUB_000BCE70(void);
void CITH_SUB_000BDFF0(void);

static unsigned read8(uint32_t address)
{
    return *(const volatile uint8_t *)HLE_PTR(address);
}

static unsigned read16(uint32_t address)
{
    return *(const volatile uint16_t *)HLE_PTR(address);
}

static Counters read_counters(unsigned level)
{
    return (Counters){
        read16(MAGIC + MAGIC_LEVEL_STRIDE * level),
        read8(LIVES), read8(LIVES_TARGET), read8(HP), read8(HP_TARGET),
    };
}

static bool trace_enabled(void)
{
    const char *enabled = PAL_ENV(PICKUP_TRACE);
    return enabled && strcmp(enabled, "1") == 0;
}

HLE_EXPORT(CITH_CollectibleContact)
{
    if (pal_pause_cat_frozen() || pal_bonus_spectating() ||
        pal_team_hold_cat(HLE_MEM32(LEVEL), HLE_MEM32(ROOM))) HLE_RETURN(0);
    HLE_CALL_ORIGINAL(CITH_CollectibleContact);
}

static void observe(StockFunction stock)
{
    uint32_t actor = HLE_ARG(0);
    unsigned level = HLE_MEM32(LEVEL);
    if (!actor || level >= LEVEL_COUNT) {
        stock();
        return;
    }

    PalMagicKey key;
    bool heart = stock == CITH_SUB_000BCE70;
    bool clapper = stock == CITH_SUB_000BDFF0;
    bool shared = (stock == CITH_SUB_000BD4F0 || heart || clapper) &&
                  pal_magic_sync_enabled() && pal_magic_live_actor(actor, &key);
    if (shared && pal_magic_stock_has(key)) {
        /* Keep the award, but let stock finish removing this local copy. */
        g_eax = 1;
        g_esp += 4;
        return;
    }
    if (!shared && !trace_enabled()) {
        stock();
        return;
    }

    unsigned room = HLE_MEM32(ROOM);
    unsigned subtype = read16(actor + PICKUP_SUBTYPE), id = read16(actor + PICKUP_ID);
    Counters before = read_counters(level);
    /* This is an indirect call delegate, not an HLE thunk. Stock pops its own return. */
    stock();
    if (!g_eax) return;

    Counters after = read_counters(level);
    if (shared && (clapper || (heart ? before.lives_target != after.lives_target : before.magic != after.magic)))
        pal_magic_sync_local(key);
    if (!trace_enabled()) return;
    if (before.magic == after.magic && before.lives == after.lives &&
        before.lives_target == after.lives_target && before.hp == after.hp &&
        before.hp_target == after.hp_target)
        return;

    fprintf(stderr, "coop pickup: accepted subtype=%u level=%u room=%u id=0x%04x "
            "magic=%u->%u lives=%u->%u lives_target=%u->%u hp=%u->%u hp_target=%u->%u\n",
            subtype, level, room, id, before.magic, after.magic, before.lives, after.lives,
            before.lives_target, after.lives_target, before.hp, after.hp,
            before.hp_target, after.hp_target);
}

static void observe_magic(void) { observe(CITH_SUB_000BD4F0); }
static void observe_cake(void) { observe(CITH_SUB_000BD0B0); }
static void observe_heart(void) { observe(CITH_SUB_000BCE70); }
static void observe_clapper(void) { observe(CITH_SUB_000BDFF0); }

StockFunction __wrap_recomp_lookup_manual(uint32_t address)
{
    StockFunction manual = __real_recomp_lookup_manual(address);
    if (manual) return manual;

    StockFunction observer;
    switch (address) {
    case MAGIC_AWARD: observer = observe_magic; break;
    case CAKE_AWARD: observer = observe_cake; break;
    case HEART_AWARD: observer = observe_heart; break;
    case CLAPPER_AWARD: observer = observe_clapper; break;
    default: return NULL;
    }

    /* Match only the pickup dispatcher, not every indirect use of these functions. */
    if (HLE_MEM32(g_esp) != AWARD_RETURN ||
        (!trace_enabled() && (address == CAKE_AWARD || !pal_magic_sync_enabled())))
        return NULL;
    return observer;
}
