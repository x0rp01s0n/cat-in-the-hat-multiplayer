#ifndef CITH_SESSION_GAME_H
#define CITH_SESSION_GAME_H

#include <stdbool.h>
#include <windows.h>

#define CITH_SESSION_MARKER "Z:\\coop-pair\\session"

int session_game_level_id(const char *path);
bool session_game_init(HMODULE game, void (*log)(const char *));
bool session_game_request_finish(void *app, void *cat);

#endif
