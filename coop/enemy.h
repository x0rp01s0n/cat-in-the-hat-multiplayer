#ifndef CITH_ENEMY_H
#define CITH_ENEMY_H

void enemy_init(HMODULE game, HMODULE core, void (*log)(const char *));
void enemy_register(void *level, void *object, const char *path, const char *area, const char *key);
void enemy_leave(void *level);
void enemy_before_update(void *level, void *cat, const char *path, const char *area);
void enemy_after_update(void *level);

#endif
