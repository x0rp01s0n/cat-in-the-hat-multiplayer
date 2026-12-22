#ifndef CITH_PAL_ENEMY_PROJECTILE_H
#define CITH_PAL_ENEMY_PROJECTILE_H

#include <stdbool.h>
#include <stdint.h>
#include "pal-enemy-pose.h"

#ifdef CITH_TARGET_PS2
enum {
    PAL_PROJ_LAUNCH_OTHER = 0,
    PAL_PROJ_LAUNCH_SPIKSHOT = 1,
    PAL_PROJ_LAUNCH_DROPPER = 2,
    PAL_PROJ_LAUNCH_CANNON = 3,
};

typedef struct {
    uint32_t actor;
    bool record;
    PalEnemyShot shot;
} PalEnemyLaunchState;

bool pal_enemy_projectile_fire_pre(uint32_t actor);
void pal_enemy_projectile_fire_post(void);
void pal_enemy_projectile_muzzle_burst(uint32_t axis_va);
bool pal_enemy_projectile_launch_pre(unsigned kind, uint32_t desc, uint32_t actor,
                                     uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3,
                                     PalEnemyLaunchState *st);
void pal_enemy_projectile_launch_post(const PalEnemyLaunchState *st, uint32_t launched);
bool pal_enemy_projectile_mute_audio_at(uint32_t pos_va);

/* Thin PS2 stock callbacks implemented in cith_ps2_stock_sync.cpp */
uint32_t pal_enemy_proj_stock_fire_cb(unsigned model);
uint32_t pal_enemy_proj_stock_launch(uint32_t desc, uint32_t actor,
                                     const float vectors[4][4], float speed, bool dropper);
void     pal_enemy_proj_stock_muzzle_burst(const float muzzle[4], const float axis[4]);
void     pal_enemy_proj_stock_play_sfx(uint16_t sound, uint32_t flag, const float pos[4]);
#endif

#endif
