#ifndef CITH_PAL_BONUS_SYNC_H
#define CITH_PAL_BONUS_SYNC_H

#include <stdbool.h>

static inline bool pal_is_bonus_level(unsigned level)
{
    return level >= 5 && level <= 32 && level % 3 == 2;
}
#include <stdint.h>

#define PAL_BONUS_CHASE_DT (1.0f / 30.0f)
enum { PAL_CHASE_STOCK, PAL_CHASE_HOLD, PAL_CHASE_LEAD, PAL_CHASE_FOLLOW, PAL_CHASE_PREDICT };

void pal_bonus_world(unsigned role, unsigned visit, unsigned level);
void pal_bonus_tick(unsigned role, bool ready, uint64_t now);
void pal_bonus_room_loaded(void);
void pal_bonus_entry(unsigned bonus, unsigned parent, unsigned room, unsigned marker);
void pal_bonus_intro_finished(void);
bool pal_bonus_host_started(void);
void pal_bonus_chase_arm(void);
void pal_bonus_chase_frame(bool playable, bool paused, float dt);
int pal_bonus_chase_clock(uint64_t *scope, float *seconds, bool *running, bool *playing);
bool pal_bonus_chase_caught_up(uint64_t scope, float seconds);
bool pal_bonus_waiting_to_start(void);
bool pal_bonus_fail(unsigned bonus);
bool pal_bonus_gem(unsigned bonus);
bool pal_bonus_active(void);
bool pal_bonus_spectating(void);
unsigned pal_bonus_survivors(void);
uint32_t pal_bonus_attempt(void);

#ifdef CITH_TARGET_PS2
uint32_t pal_bonus_sync_stock_level(void);
bool     pal_bonus_sync_stock_has_gem(unsigned level);
void     pal_bonus_sync_stock_award_gem(unsigned bonus);
void     pal_bonus_sync_stock_enter(unsigned bonus, unsigned parent, unsigned room, unsigned marker);
#endif

#endif
