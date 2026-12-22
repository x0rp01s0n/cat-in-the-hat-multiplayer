#ifndef CITH_PAL_BONUS_CHASE_H
#define CITH_PAL_BONUS_CHASE_H

#include <stdbool.h>
#include <stdint.h>

enum {
    PAL_CHASE_CH_WATER = 0,
    PAL_CHASE_CH_GENERATED = 1,
    PAL_CHASE_CH_EMITTER = 2,
};

#ifdef CITH_TARGET_PS2
typedef struct {
    unsigned channel;
    uint64_t scope;
    int steps;
    float dt;
    uint32_t saved_dt_bits;
    bool managed;
    bool spectator_water;
} PalBonusChaseStep;

/* Returns true if the caller should execute stock update `step->steps` times and call post. */
bool pal_bonus_chase_pre(unsigned channel, PalBonusChaseStep *step);
void pal_bonus_chase_post(const PalBonusChaseStep *step);

uint32_t pal_bonus_chase_stock_water_speed_get(void);
void     pal_bonus_chase_stock_water_speed_set(uint32_t value);
uint32_t pal_bonus_chase_stock_dt_bits_get(void);
void     pal_bonus_chase_stock_dt_bits_set(uint32_t bits);
#endif

#endif
