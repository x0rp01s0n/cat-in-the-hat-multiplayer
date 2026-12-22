#ifndef CITH_PAL_ENEMY_CAPTURE_H
#define CITH_PAL_ENEMY_CAPTURE_H

#include <stdint.h>
#include <stdbool.h>

void pal_enemy_capture_poll(unsigned seat, uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms);
void pal_enemy_capture_frame(uint64_t now_ms);
void pal_enemy_capture_suspend(void);
void pal_enemy_capture_moved(uint32_t pc, uint32_t actor, uint32_t from, uint32_t to, uint32_t result);
void pal_enemy_capture_local_captured(uint32_t actor, bool loose_goo);
void pal_enemy_capture_carry_popping(void);

#endif
