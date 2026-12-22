#ifndef CITH_HUB_CAMERA_H
#define CITH_HUB_CAMERA_H

#include <stdbool.h>
#include <windows.h>
#include "visual.h"

typedef struct { Matrix view, projection; } HubCameraFrame;

bool hub_camera_init(HMODULE game, HMODULE engine, void (*log)(const char *));
/* Scope is set by the house controller: 0 = off, 1 = host, 2 = guest. */
void hub_camera_scope(void *level, int role);
bool hub_camera_read(HubCameraFrame *out);
void hub_camera_set(const HubCameraFrame *target);

#endif
