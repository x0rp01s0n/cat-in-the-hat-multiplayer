#ifndef CITH_PAL_ENEMY_TRACE_H
#define CITH_PAL_ENEMY_TRACE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t placement;
    uint16_t room, model, phase;
} PalEnemyIdentity;

enum { PAL_ENEMY_LAST_STANDARD = 6, PAL_ENEMY_PLUNGER = 12, PAL_ENEMY_LAST_COMBAT = 17, PAL_ENEMY_GOO_DROPPER = 23 };

static inline bool pal_enemy_combat_model(unsigned model)
{
    /* Skip scripted Things, NPCs and Quinn while admitting the authored Goo-Dropper. */
    return model <= PAL_ENEMY_LAST_COMBAT || model == PAL_ENEMY_GOO_DROPPER;
}

bool pal_enemy_authored_combat(uint32_t actor, PalEnemyIdentity *out);
bool pal_enemy_physics_enabled(void);

/* Link-time PAL wrappers. CITH_PAL_ENEMY_TRACE=1 enables read-only logging. */
void __wrap_sub_0001A270(void);
void __wrap_sub_0001AF90(void);

#endif
