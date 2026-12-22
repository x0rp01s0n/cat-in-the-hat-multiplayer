#ifndef CITH_PLAYER_BUBBLE_H
#define CITH_PLAYER_BUBBLE_H

#include <windows.h>

void player_bubble_init(HMODULE game, HMODULE core, void (*log)(const char *));
void player_bubble_tick(void *level, void *cat, const char *path, const char *area);
void player_bubble_leave(void *level);
/* Caller owns the render-only shell and releases it before unloading its level. */
void *player_bubble_shell(void *level, float size);
void player_bubble_shell_move(void *level, void *object, const float position[3]);
void player_bubble_shell_free(void *object);

#endif
