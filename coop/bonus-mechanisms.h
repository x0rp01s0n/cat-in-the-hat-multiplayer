#ifndef CITH_BONUS_MECHANISMS_H
#define CITH_BONUS_MECHANISMS_H

#include <stdbool.h>
#include <windows.h>

bool bonus_mechanisms_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *));
unsigned bonus_mechanisms_spawn(void *level, unsigned level_id);
bool bonus_mechanisms_create(void *level, const char *type, const float position[3],
                             const float minimum[3], const float maximum[3], const char *description);
bool bonus_mechanisms_create_crumbling_platform(void *level, const float position[3],
                                                float disappear_seconds, float shrink_seconds, float respawn_seconds);
bool bonus_mechanisms_create_moving_platform(void *level, const float from[3], const float to[3], float speed);
void bonus_mechanisms_leave(void);

#endif
