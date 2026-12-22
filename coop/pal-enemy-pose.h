#ifndef CITH_PAL_ENEMY_POSE_H
#define CITH_PAL_ENEMY_POSE_H

#include <stdbool.h>
#include <stdint.h>
#include "pal-enemy-trace.h"

/* PHYSICS uses the stock actor; POSE alone preserves the render-only pilot. */
void pal_enemy_pose_poll(uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms);
void pal_enemy_pose_begin(uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms, bool idle);
void pal_enemy_pose_end(void);
unsigned pal_enemy_pose_authority(PalEnemyIdentity id); /* 0 if no current movement owner is known. */
void pal_enemy_pose_stock_spawned(uint32_t actor, PalEnemyIdentity id);
enum { PAL_ENEMY_CLIP_UNKNOWN = 255 };
enum { PAL_ENEMY_DINO = 2, PAL_DINO_WALK_CLIP = 2, PAL_DINO_PATROL = 4, PAL_DINO_CONTACT = 5 };
typedef struct {
    uint32_t placement, flags;
    uint16_t model, rail, target, previous, clip, previous_clip, action, enabled;
    uint16_t frame, prior_frame, events_rail, reserved;
    float time, mover[12];
} PalEnemyBouncerSeed;
enum { PAL_BOUNCER_NO_PREVIOUS_EVENTS = 2, PAL_BOUNCER_ANIMATION_ONLY = 3 };

void pal_enemy_bouncer_capture(uint32_t actor, PalEnemyBouncerSeed *seed);
bool pal_enemy_bouncer_takeover(uint32_t actor, PalEnemyBouncerSeed *seed, float matrix[16]);
bool pal_enemy_bouncer_native_matrix(uint32_t actor, float matrix[16]);
bool pal_enemy_bouncer_target_down(void);
typedef struct {
    uint64_t generation;
    uint32_t sequence;
    float time, age;
    uint16_t frame;
} PalEnemyBouncerClock;

/* The followed seat, or 0. No sequence means it has no clock for this clip. */
unsigned pal_enemy_bouncer_clock(uint32_t actor, unsigned clip, PalEnemyBouncerClock *clock);
typedef struct {
    uint32_t placement, serial;
    uint16_t model, age_ms;
    float speed, vectors[4][4]; /* Muzzle, aim, aim basis, and smoke axis or Goo-Dropper up vector. */
} PalEnemyShot;

static inline bool pal_enemy_cannon_model(unsigned model)
{
    /* Spikshot, Snail and Hurler share the aim/fire pose and shot contract. */
    return model >= 14 && model <= 16;
}

static inline bool pal_enemy_projectile_model(unsigned model)
{
    return pal_enemy_cannon_model(model) || model == PAL_ENEMY_GOO_DROPPER;
}

static inline bool pal_enemy_bouncer_model(unsigned model)
{
    return model == 7 || model == 8;
}

static inline bool pal_enemy_attack_phase(unsigned model, unsigned phase)
{
    if (model == PAL_ENEMY_DINO) return phase == PAL_DINO_CONTACT;
    /* The PAL charge variants share one native state machine. */
    if (model >= 9 && model <= 11) return phase == 6 || phase == 5;
    if (model == PAL_ENEMY_PLUNGER) return phase >= 6 && phase <= 8;
    if (pal_enemy_cannon_model(model)) return phase == 5 || phase == 6;
    return false;
}
/* A native peer follows the live owner; the older pair path also has a one-time takeover seed. */
bool pal_enemy_pose_replica(uint32_t actor, float matrix[16], bool *follow, unsigned *clip, uint16_t *phase);
bool pal_enemy_pose_replica_motion(uint32_t actor, float matrix[16], bool *follow,
                                  unsigned *clip, uint16_t *phase, float velocity[3]);
void pal_enemy_pose_physical_trace(uint32_t actor, const float matrix[16]);
bool pal_enemy_shot_follows(uint32_t actor);
void pal_enemy_shot_publish(uint32_t actor, PalEnemyShot shot);
void pal_enemy_shots_apply(uint32_t actor, void (*launch)(uint32_t actor, const PalEnemyShot *shot));
void pal_enemy_projectile_replay(uint32_t actor, const PalEnemyShot *shot);
bool pal_enemy_projectile_mute_audio(void);

/* Called at stock model submission. True means stock_draw was already called. */
bool pal_enemy_pose_draw(void (*stock_draw)(void));

#ifdef CITH_TARGET_PS2
bool pal_enemy_pose_stock_room(uint32_t level, uint32_t room);
uint32_t pal_enemy_pose_stock_live_head(void);
uint32_t pal_enemy_pose_stock_retired_head(void);
#endif

#endif
