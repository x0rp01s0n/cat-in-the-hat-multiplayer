#ifndef CITH_PAL_BOSS_H
#define CITH_PAL_BOSS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool pal_boss_level(uint32_t level)
{
    return level >= 33 && level <= 35;
}

void pal_boss_poll(int role, uint32_t level, uint32_t visit, uint64_t now, bool connected);
bool pal_boss_confirm_dialogue(void);
bool pal_boss_local_dialogue(void);
bool pal_boss_victory_dialogue_done(void);
uint32_t pal_boss_dialogue_attempt(void);
bool pal_boss_hold_cat(void);
uint32_t pal_boss_active_attempt(void);
void pal_boss_team_wipe(void);
bool pal_boss_wait_retry(void);
const char *pal_boss_wait_message(void);

#ifdef CITH_TARGET_PS2
typedef enum {
    PAL_BOSS_COMMS_NONE = 0,
    PAL_BOSS_COMMS_TUTORIAL = 1,
    PAL_BOSS_COMMS_OPENING = 2,
    PAL_BOSS_COMMS_LOSS = 3,
    PAL_BOSS_COMMS_VICTORY = 4,
} PalBossCommsKind;

typedef enum {
    PAL_BOSS_CALLER_OTHER = 0,
    PAL_BOSS_CALLER_CRABLOCK_HIT = 1,
    PAL_BOSS_CALLER_PALM1_START = 2,
    PAL_BOSS_CALLER_PALM3_START = 3,
    PAL_BOSS_CALLER_CLAP_START = 4,
    PAL_BOSS_CALLER_CLAP_IMPACT = 5,
    PAL_BOSS_CALLER_CLAP_REPEAT = 6,
    PAL_BOSS_CALLER_CLAP_END = 7,
} PalBossPhaseCaller;

typedef struct {
    uint32_t level, state_table, comms_state, comms_fade, comms_fade_duration;
    uint32_t comms_active, comms_queue;
    uint32_t arena_descriptor, phase_table, phase_count, phase_entry;
    uint32_t spin_angle, spin_direction, spin_dt, game_dt;
    uint32_t sweep_records, hit_count, hit_flash, claps_launched, random_seed;
    uint32_t hail_launched, hail_alternation, hail_variant, hail_rows;
    uint32_t hail_lane_seed, hail_lane_mode, hail_center;
    uint32_t funnel_rate;
    uint32_t finale_pickup_active, finale_pickup_collected, finale_pickup_draw;
    uint32_t finale_part, finale_part_attached, finale_source, finale_destination;
    uint32_t finale_spin, finale_remaining, finale_duration;
    uint32_t phase_time, phase_duration, root_position;
    uint32_t palm_lightning, palm_lightning_sound;
    uint32_t platform_list, crablock_owned;
} PalBossStockAddrs;

typedef struct {
    bool enabled, hold, manage_guest_reward, possible_pickup;
    uint32_t table, previous;
    uint8_t available_stage;
    uint32_t available_release;
    uint32_t available_visit, available_attempt;
    uint16_t available_level;
    float available_remaining, available_duration;
    float available_source[4], available_destination[4];
} PalBossStepFrame;

typedef struct {
    bool crablock_mode, palms, clap, clap_end;
    unsigned phase;
    uint32_t seed;
} PalBossPhaseFrame;

typedef struct {
    bool launch;
    uint32_t before;
} PalBossBarrageFrame;

typedef struct {
    uint32_t local_transition, window, before;
    bool report_damage;
} PalBossProjectileFrame;

uint8_t *pal_boss_stock_rdram(void);
const PalBossStockAddrs *pal_boss_stock_addrs(void);
bool pal_boss_stock_react_to_hit(bool crablock);
void pal_boss_stock_stop_palm_sound(uint32_t sound_ptr_va);
bool pal_boss_stock_request_phase(uint32_t phase);

void pal_boss_on_init(void);
void pal_boss_on_comms_enqueue(PalBossCommsKind kind, uint32_t text, uint32_t mode,
                               uint32_t portrait, uint32_t audio, bool accepted);
bool pal_boss_on_dialogue_update_pre(void);
void pal_boss_on_dialogue_update_post(bool closing);
void pal_boss_on_step_pre(PalBossStepFrame *st);
void pal_boss_on_step_post(const PalBossStepFrame *st);
void pal_boss_on_spin_advance_pre(float speed);
void pal_boss_on_spin_matrix_pre(void);
void pal_boss_on_sweep_update_pre(float delta, bool starting);
bool pal_boss_on_phase_pre(PalBossPhaseCaller caller, unsigned phase, PalBossPhaseFrame *st);
void pal_boss_on_phase_post(const PalBossPhaseFrame *st, bool accepted);
bool pal_boss_intercept_palm_windup(void);
void pal_boss_on_barrage_pre(PalBossBarrageFrame *st);
void pal_boss_on_barrage_post(const PalBossBarrageFrame *st);
void pal_boss_on_projectile_pre(PalBossProjectileFrame *st);
void pal_boss_on_projectile_post(const PalBossProjectileFrame *st);
#endif

#ifdef __cplusplus
}
#endif

#endif
