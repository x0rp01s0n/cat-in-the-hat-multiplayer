#ifndef CITH_PAL_ENEMY_CAPTURE_STOCK_H
#define CITH_PAL_ENEMY_CAPTURE_STOCK_H

#include "pal-enemy-trace.h"

typedef bool (*PalEnemyCaptureHeld)(uint16_t level, PalEnemyIdentity id);
/* A loose Goo uses its packed placement ID, in a separate namespace from enemy model indices. */
enum { PAL_CAPTURE_LOOSE_GOO = 0x8000 };

void pal_enemy_capture_stock_hooks(PalEnemyCaptureHeld remote_holds, PalEnemyCaptureHeld can_launch);
uint16_t pal_loose_goo_id(uint32_t actor);
uint32_t pal_loose_goo_model(uint16_t id);
bool pal_enemy_capture_stock_replaying(uint32_t actor);
bool pal_enemy_capture_stock_replay(uint16_t level, PalEnemyIdentity id);
/* World center XYZ and the native, unscaled bubble size. */
bool pal_enemy_capture_stock_float_sample(uint16_t level, PalEnemyIdentity id, float position[4]);
bool pal_enemy_capture_stock_make_float(uint16_t level, PalEnemyIdentity id, const float position[4]);
void pal_enemy_capture_stock_move_float(uint16_t level, PalEnemyIdentity id, const float position[4], float alpha);
void pal_enemy_capture_stock_remove_float(uint16_t level, PalEnemyIdentity id);
/* Real stock possession/active capture only. Check room presence separately before reporting release. */
bool pal_enemy_capture_stock_local_holds(uint16_t level, PalEnemyIdentity id);
bool pal_enemy_capture_stock_local_carries(uint16_t level, PalEnemyIdentity id);
bool pal_enemy_capture_stock_drop_carry(uint16_t level, PalEnemyIdentity id);
/* Discard the local attack payload using the stock carry pop, leaving the other pools alone. */
bool pal_bubble_stock_pop_carry(void);

#endif
