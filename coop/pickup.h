#ifndef CITH_PICKUP_H
#define CITH_PICKUP_H

#include <stdbool.h>
#include <stdint.h>

void pickup_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *));
void pickup_tick(void *level, void *cat, const char *path, const char *area);
/* Locally credited Clock hearts: Area02 Pickup25, Area03 Heart, Area04 Pickup76 (bits 0-2). */
uint32_t pickup_heart_mask(void);
/* Host only: last accepted authored Clock checkpoint, with a zero-based room number. */
bool pickup_latest_checkpoint(unsigned *room, char key[32]);
bool pickup_latest_level_checkpoint(unsigned level_id, unsigned *room, char key[32]);
void pickup_register(void *level, void *item, const char *path, const char *room, const char *key);
void pickup_add_world(void *level, void *object, const char *path, const char *room, const char *key,
                      unsigned int kind, bool (*apply)(void *object, void *cat));
bool pickup_request_world(void *object, unsigned int kind);
void pickup_forget_world(void *object);
void pickup_leave(void *level);

#endif
