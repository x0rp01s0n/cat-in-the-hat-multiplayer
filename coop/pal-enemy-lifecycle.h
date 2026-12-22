#ifndef CITH_PAL_ENEMY_LIFECYCLE_H
#define CITH_PAL_ENEMY_LIFECYCLE_H

#include <stdint.h>

void pal_enemy_lifecycle_poll(unsigned seat, uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms);
void pal_enemy_lifecycle_suspend(void);
/* The world epoch (team wipes, bonus retries): a new one forgets every journaled kill. */
void pal_enemy_lifecycle_set_epoch(uint32_t epoch);

#endif
