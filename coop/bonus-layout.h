#ifndef CITH_BONUS_LAYOUT_H
#define CITH_BONUS_LAYOUT_H

#include <stdbool.h>
#include <windows.h>

struct PalBonusPickup;

void bonus_layout_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *));
void bonus_layout_register(void *level, void *object, const char *path, const char *area, const char *key);
void bonus_layout_tick(void *level, const char *path, const char *area);
bool bonus_layout_reconcile(void *level, unsigned level_id,
                            const struct PalBonusPickup *pickups, unsigned count);
bool bonus_layout_reward_position(unsigned level_id, unsigned subtype, const float authored[3], float projected[3]);
void bonus_layout_leave(void *level);

#endif
