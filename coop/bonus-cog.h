#ifndef CITH_BONUS_COG_H
#define CITH_BONUS_COG_H

#include <stdbool.h>
#include <windows.h>

void bonus_cog_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *));
bool bonus_cog_tick(void *level, void *cat, float dt);
void bonus_cog_leave(void);

#endif
