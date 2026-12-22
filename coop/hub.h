#ifndef CITH_HUB_H
#define CITH_HUB_H

#include <stdbool.h>
#include <windows.h>

#define CITH_HOUSE_MARKER "Z:\\coop-pair\\house"
#define CITH_SESSION_MARKER "Z:\\coop-pair\\session"

bool hub_init(HMODULE game, HMODULE engine, void (*log)(const char *));
void hub_before_update(void *level, void *cat, const char *path);
void hub_after_update(void *level, void *cat);
void hub_leave(void *level);

#endif
