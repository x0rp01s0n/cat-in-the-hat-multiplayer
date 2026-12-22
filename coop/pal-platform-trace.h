#ifndef CITH_PAL_PLATFORM_TRACE_H
#define CITH_PAL_PLATFORM_TRACE_H

#include "pal-rider.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t actor, id;
    float speed, dt, applied;
    bool active;
} PalPlatformRotateState;

typedef struct {
    uint32_t actor, level, id, key, at, now, visit, flags;
    double game_time;
    float warning, before;
    bool active;
} PalPlatformCrumbleState;

typedef struct {
    uint32_t actor, key, visit, now;
    unsigned id;
    PalRiderFrame rider;
    bool active;
} PalPlatformRiderState;

typedef struct {
    uint32_t actor, controller, path;
    unsigned id, subtype;
    float dt, applied;
    double before;
    bool emitter, tracked, speed_track, active;
} PalPlatformSplineState;

void pal_platform_poll(unsigned role, uint32_t visit, uint32_t level, uint64_t now);
bool pal_platform_phase_clock(uint32_t level, uint32_t *visit, double *elapsed);
bool pal_platform_sim_clock(uint32_t level, uint32_t *visit, double *elapsed);
void pal_platform_register_emitter_spline(uint32_t actor, uint16_t id);

#ifndef CITH_TARGET_PS2
bool pal_platform_move_spline(void (*stock)(void));

void __wrap_sub_000C1C40(void);
void __wrap_sub_000C10D0(void);
void hle_CITH_PlatformRotate(void);
#else
void pal_platform_on_create(uint32_t actor, bool authored, bool direct_authored,
                            uint32_t row, uint32_t first_row);
void pal_platform_on_frame_pre(void);
void pal_platform_on_frame_post(void);
void pal_platform_rotate_pre(uint32_t actor, PalPlatformRotateState *st);
void pal_platform_rotate_post(const PalPlatformRotateState *st);
void pal_platform_crumble_pre(uint32_t actor, PalPlatformCrumbleState *st);
void pal_platform_crumble_post(const PalPlatformCrumbleState *st);
void pal_platform_rider_pre(uint32_t actor, PalPlatformRiderState *st);
void pal_platform_rider_post(const PalPlatformRiderState *st);
bool pal_platform_rider_steer_skip(uint32_t actor);
bool pal_platform_spline_pre(uint32_t actor, uint32_t controller, float dt, bool emitter,
                             PalPlatformSplineState *st, float *applied_out);
void pal_platform_spline_post(const PalPlatformSplineState *st);

uint32_t pal_platform_stock_level(void);
uint32_t pal_platform_stock_room(void);
uint32_t pal_platform_stock_live_list(void);
uint32_t pal_platform_stock_cat_support(void);
double   pal_platform_stock_game_time(void);
float    pal_platform_stock_game_dt(void);
uint32_t pal_platform_stock_placements(void);
uint32_t pal_platform_stock_emitter_node_cb(void);
float    pal_platform_stock_warning_time(void);
float    pal_platform_stock_fall_time(void);
float    pal_platform_stock_respawn_factor(void);
void     pal_platform_stock_crumble_anim(uint32_t model, bool set_clip, uint32_t clip);
#endif

#endif
