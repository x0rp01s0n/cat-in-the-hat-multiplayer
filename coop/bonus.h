#ifndef CITH_BONUS_H
#define CITH_BONUS_H

#include <stdbool.h>
#include <windows.h>

bool bonus_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *));
bool bonus_is_room(const char *path, const char *area);
void bonus_tick(void *level, void *cat, const char *path, const char *area);
void bonus_leave(void *level);

#endif
