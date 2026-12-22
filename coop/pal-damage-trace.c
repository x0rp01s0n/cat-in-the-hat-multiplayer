#include "cith_va_map.h"
#include "pal-damage-trace.h"
#include "pal-env.h"
#include "pal-pause.h"
#include "hle.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90, PLAY_MODE = CITH_VA_00262BD8, ATTRACT_MODE = 3,
    LIVES = CITH_VA_002DD898, HP = CITH_VA_002DD89B, DAMAGE_PHASE = CITH_VA_002DD8A4,
    DEATH_PENDING = CITH_VA_00262EE0, BONUS_FAILED = CITH_VA_00262F14,
    FATAL_LIMIT_RETURN = CITH_VA_0007E32B, FATAL_CONTACT_RETURN = CITH_VA_0007E64D, FATAL_HAZARD_RETURN = CITH_VA_0010E914,
};

typedef struct {
    int8_t hp, lives;
    int32_t phase;
    uint32_t death_pending, bonus_failed;
} DamageState;

static RECOMP_TLS int enabled = -1;
static RECOMP_TLS bool tracing;

void __real_sub_00043960(void);
#ifndef CITH_COOP_DIRECT_HOOKS
void __real_sub_00043810(void);
void __real_sub_00043750(void);
#endif

static DamageState sample(void)
{
    return (DamageState){.hp = *(volatile int8_t *)HLE_PTR(HP),
                         .lives = *(volatile int8_t *)HLE_PTR(LIVES),
                         .phase = (int32_t)HLE_MEM32(DAMAGE_PHASE),
                         .death_pending = HLE_MEM32(DEATH_PENDING),
                         .bonus_failed = HLE_MEM32(BONUS_FAILED)};
}

static void report(const char *entry, uint32_t caller, uint32_t level, uint32_t room,
                   DamageState before, DamageState after)
{
    const char *event;
    if (before.lives > 0 && after.lives == before.lives - 1) {
        event = "life-spent";
    } else if (before.phase < 2 && after.phase == 2 && after.death_pending) {
        event = "death-no-debit";
    } else if (level >= 5 && level <= 32 && level % 3 == 2 && !before.bonus_failed && after.bonus_failed) {
        event = "bonus-loss";
    } else if (after.hp < before.hp) {
        /* Taking the last HP is still an ordinary stock hit. */
        event = after.hp == 0 ? "hp-zero" : "hp-hit";
    } else {
        return;
    }
    fprintf(stderr, "coop damage: %s entry=%s caller=0x%08x level=%u room=%u"
                    " hp=%d->%d lives=%d->%d phase=%d->%d death=%u->%u bonus=%u->%u\n",
            event, entry, caller, level, room, before.hp, after.hp, before.lives, after.lives,
            before.phase, after.phase, before.death_pending, after.death_pending,
            before.bonus_failed, after.bonus_failed);
}

void pal_damage_trace_run(void (*stock)(void), const char *entry)
{
    if (enabled < 0) {
        const char *flag = PAL_ENV(DAMAGE_TRACE);
        enabled = flag && strcmp(flag, "1") == 0;
    }
    if (!enabled || tracing || HLE_MEM32(PLAY_MODE) == ATTRACT_MODE) {
        stock();
        return;
    }

    uint32_t level = HLE_MEM32(CURRENT_LEVEL);
    if (level < 3 || level > 46) {
        stock();
        return;
    }
    uint32_t caller = HLE_MEM32(g_esp), room = HLE_MEM32(CURRENT_ROOM);
    if (!entry) {
        entry = (caller == FATAL_LIMIT_RETURN || caller == FATAL_CONTACT_RETURN || caller == FATAL_HAZARD_RETURN)
                    ? "forced-fatal" : "fatal-routine";
    }
    DamageState before = sample();
    /* GNU wrapping may see only the outer hit: all three routines share a stock translation unit. */
    tracing = true;
    stock();
    tracing = false;
    report(entry, caller, level, room, before, sample());
}

void __wrap_sub_00043960(void)
{
    if (pal_pause_cat_frozen()) {
        /* Accepted contact can also pop the traversal bubble before deducting HP. */
        g_eax = 0;
        g_esp += 4;
        return;
    }
    pal_damage_trace_run(__real_sub_00043960, "accepted-hit");
}
#ifndef CITH_COOP_DIRECT_HOOKS
void __wrap_sub_00043810(void) { pal_damage_trace_run(__real_sub_00043810, "ordinary-hit"); }
void __wrap_sub_00043750(void) { pal_damage_trace_run(__real_sub_00043750, NULL); }
#endif
