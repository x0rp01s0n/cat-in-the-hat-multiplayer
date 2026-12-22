#ifndef CITH_BONUS_RAIL_H
#define CITH_BONUS_RAIL_H

#include <stdbool.h>
#include <windows.h>

bool bonus_rail_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *));
void bonus_rail_tick(void *level, void *cat, const char *path, const char *area);
void bonus_rail_leave(void *level);
bool bonus_rail_project_washer_pickup(void *level, unsigned subtype, const float authored[3], float projected[3]);

#endif
