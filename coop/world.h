#ifndef CITH_WORLD_H
#define CITH_WORLD_H

#include <windows.h>
#include <stdbool.h>

void world_init(HMODULE game, HMODULE engine, HMODULE core, bool session_pair,
                void (*log)(const char *));
void world_register(void *level, void *object, const char *path, const char *area, const char *key);

#endif
