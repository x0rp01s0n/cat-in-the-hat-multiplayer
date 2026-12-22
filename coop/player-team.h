#ifndef CITH_PLAYER_TEAM_H
#define CITH_PLAYER_TEAM_H

#include <windows.h>
#include "visual.h"

void player_team_init(HMODULE game, void (*log)(const char *));
void player_team_tick(void *level, void *cat, const char *path, const char *area, const Vec3 *position);
void player_team_leave(void *level);

#endif
