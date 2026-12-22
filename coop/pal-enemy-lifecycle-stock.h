#ifndef CITH_PAL_ENEMY_LIFECYCLE_STOCK_H
#define CITH_PAL_ENEMY_LIFECYCLE_STOCK_H

#include <stdint.h>

typedef enum {
    PAL_ENEMY_RETIRE = 1,
    PAL_ENEMY_REACTIVATE = 2,
} PalEnemyLifecycleKind;

typedef struct {
    uint32_t visit, placement, generation; /* Initial live generation is 0. */
    uint16_t level, room, model;
    PalEnemyLifecycleKind kind;
} PalEnemyLifecycleEvent;

typedef enum {
    PAL_ENEMY_LIFECYCLE_DONE, /* Already reflected in this stock instance. */
    PAL_ENEMY_LIFECYCLE_REPLAYED, /* The original retirement function moved the actor. */
    PAL_ENEMY_LIFECYCLE_WAIT, /* Retain the newest event and retry when this room is live. */
    PAL_ENEMY_LIFECYCLE_STALE,
} PalEnemyLifecycleResult;

typedef void (*PalEnemyLifecycleSink)(const PalEnemyLifecycleEvent *event);

void pal_enemy_lifecycle_stock_visit(uint32_t visit, PalEnemyLifecycleSink sink);
void pal_enemy_lifecycle_stock_moved(uint32_t pc, uint32_t frame, uint32_t actor, uint32_t from,
                                     uint32_t to, uint32_t result);
PalEnemyLifecycleResult pal_enemy_lifecycle_stock_apply(const PalEnemyLifecycleEvent *event);

#endif
