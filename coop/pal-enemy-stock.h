#ifndef CITH_PAL_ENEMY_STOCK_H
#define CITH_PAL_ENEMY_STOCK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef CITH_TARGET_PS2
enum {
    PAL_ROAMER_RUN_STOCK = 0,
    PAL_ROAMER_SKIP_STOCK = 1,
    PAL_ROAMER_RUN_LOCAL_CONTACT = 2,
};

typedef struct {
    uint32_t actor;
    uint16_t id;
    unsigned ordinal;
    float dt;
    bool dino;
    bool active;
} PalEnemyRoamerState;

typedef struct {
    uint32_t actor;
    uint16_t id;
    unsigned ordinal;
    bool bouncer;
    bool has_replica;
    bool active;
    bool follow;
    unsigned clip;
    uint16_t phase;
    float matrix[16];
    float velocity[3];
} PalEnemyActionState;

float pal_enemy_model_advance_dt(uint32_t actor, float dt);
void  pal_enemy_bouncer_before_move(uint32_t actor);
int   pal_enemy_roamer_pre(uint32_t actor, float dt, PalEnemyRoamerState *st);
void  pal_enemy_roamer_post_contact(const PalEnemyRoamerState *st);
bool  pal_enemy_spline_move(uint32_t actor);
bool  pal_enemy_apply_action_pre(uint32_t actor, PalEnemyActionState *st);
void  pal_enemy_apply_action_post(const PalEnemyActionState *st);

/* Thin PS2 stock callbacks implemented in cith_ps2_stock_sync.cpp */
uint32_t pal_enemy_stock_level(void);
float    pal_enemy_stock_dt(void);
void     pal_enemy_stock_set_clip(uint32_t model, unsigned clip, bool blend);
void     pal_enemy_stock_reset_spline_target(uint32_t mover, uint32_t rail,
                                             unsigned target, uint32_t previous_events);
#endif

#endif
