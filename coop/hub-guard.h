#ifndef CITH_HUB_GUARD_H
#define CITH_HUB_GUARD_H

#include <stdbool.h>
#include <windows.h>

bool hub_guard_init(HMODULE game, void (*log)(const char *));
void hub_guard_tick(void *level, void *hub_cat, const char *path);
bool hub_guard_follow(void *app, int level_id);

#endif
