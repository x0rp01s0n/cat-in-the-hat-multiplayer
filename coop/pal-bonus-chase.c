#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#include "hle.h"
#include "recomp_types_simd.h"
#endif
#include "pal-bonus-chase.h"
#include "pal-bonus-sync.h"
#include "pal-pause.h"

#include <string.h>

enum {
#ifndef CITH_TARGET_PS2
    GAME_DT = CITH_VA_002C4EC8, WATER_SPEED = CITH_VA_00223D30,
#endif
    MAX_CATCHUP_STEPS = 8,
};
enum { WATER, GENERATED, EMITTER, CHANNELS };

typedef struct { uint64_t scope; float elapsed; } ChaseCursor;
static ChaseCursor cursors[CHANNELS];

#ifndef CITH_TARGET_PS2
HLE_ORIGINAL(CITH_BonusWaterRise);
HLE_ORIGINAL(CITH_WorldGeneratedMotion);
HLE_ORIGINAL(CITH_WorldEmitterMotion);
#endif

bool pal_bonus_chase_caught_up(uint64_t scope, float seconds)
{
    bool seen = false;
    for (unsigned i = 0; i < CHANNELS; ++i) {
        if (cursors[i].scope != scope) continue;
        seen = true;
        if (seconds - cursors[i].elapsed > 0.075f) return false;
    }
    return seen || seconds <= 0.075f;
}

#ifndef CITH_TARGET_PS2
static void advance(unsigned channel, void (*hle_original_update)(void))
{
    uint64_t scope;
    float target = 0;
    bool running = false, playing = false;
    const int mode = pal_bonus_chase_clock(&scope, &target, &running, &playing);
    if (mode == PAL_CHASE_STOCK) {
        HLE_CALL_ORIGINAL(update);
        return;
    }
    if (pal_host_pause_visible()) return;
    static uint32_t armed_water_speed = UINT32_MAX;
    static uint64_t water_scope;
    if (channel == WATER) {
        if (water_scope != scope) {
            water_scope = scope;
            armed_water_speed = UINT32_MAX;
        }
        const uint32_t speed = HLE_MEM32(WATER_SPEED);
        if (speed != UINT32_MAX) armed_water_speed = speed;
        /* Stock also disarms water when it contacts a Cat whose loss we suppressed. */
        else if (pal_pause_cat_frozen()) HLE_MEM32(WATER_SPEED) = armed_water_speed;
    }
    if (mode == PAL_CHASE_HOLD) return;
    ChaseCursor *cursor = &cursors[channel];
    if (cursor->scope != scope) *cursor = (ChaseCursor){.scope = scope};

    const uint32_t saved_dt = HLE_MEM32(GAME_DT);
    float frame_dt;
    memcpy(&frame_dt, &saved_dt, sizeof frame_dt);
    if (!(frame_dt > 0)) return;
    const float lag = target - cursor->elapsed;
    int steps = 1;
    float dt = frame_dt;
    if (mode == PAL_CHASE_LEAD) {
        /* Keep the native host at stock speed, including during the flyover. */
    } else if (!playing && lag > 0.075f) {
        /* While inputs are locked, bring the native hazard up to the authored start. */
        dt = PAL_BONUS_CHASE_DT;
        steps = (int)(lag / dt);
        if (steps > MAX_CATCHUP_STEPS) steps = MAX_CATCHUP_STEPS;
    } else if (running) {
        /* Correct against the estimated phase through native time, not a phase snap. */
        float speed = 1.0f + (lag + 0.025f) * 5.0f;
        if (speed < 0.55f) speed = 0.55f;
        if (speed > 1.50f) speed = 1.50f;
        dt *= speed;
        if (mode != PAL_CHASE_PREDICT && dt > lag + 0.085f) dt = lag + 0.085f;
    } else if (dt > lag) {
        dt = lag;
    }
    if (!(dt > 0.0001f)) return;

    const bool spectator_water = channel == WATER && HLE_MEM32(WATER_SPEED) == UINT32_MAX && pal_bonus_spectating();
    if (spectator_water) HLE_MEM32(WATER_SPEED) = armed_water_speed;
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    memcpy(HLE_PTR(GAME_DT), &dt, sizeof dt);
    HLE_CALL_ORIGINAL(update);
    for (int i = 1; i < steps; ++i) {
        g_cpu = cpu;
        g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
        g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
        HLE_CALL_ORIGINAL(update);
    }
    HLE_MEM32(GAME_DT) = saved_dt;
    if (spectator_water) HLE_MEM32(WATER_SPEED) = UINT32_MAX;
    cursor->elapsed += dt * steps;
}

HLE_EXPORT(CITH_BonusWaterRise)
{
    advance(WATER, hle_original_CITH_BonusWaterRise);
}

HLE_EXPORT(CITH_WorldGeneratedMotion)
{
    advance(GENERATED, hle_original_CITH_WorldGeneratedMotion);
}

HLE_EXPORT(CITH_WorldEmitterMotion)
{
    advance(EMITTER, hle_original_CITH_WorldEmitterMotion);
}
#else
bool pal_bonus_chase_pre(unsigned channel, PalBonusChaseStep *step)
{
    if (!step || channel >= CHANNELS) return false;
    memset(step, 0, sizeof *step);
    step->channel = channel;

    uint64_t scope;
    float target = 0;
    bool running = false, playing = false;
    const int mode = pal_bonus_chase_clock(&scope, &target, &running, &playing);
    if (mode == PAL_CHASE_STOCK) {
        step->steps = 1;
        return true;
    }
    if (pal_host_pause_visible()) return false;
    static uint32_t armed_water_speed = UINT32_MAX;
    static uint64_t water_scope;
    if (channel == WATER) {
        if (water_scope != scope) {
            water_scope = scope;
            armed_water_speed = UINT32_MAX;
        }
        const uint32_t speed = pal_bonus_chase_stock_water_speed_get();
        if (speed != UINT32_MAX) armed_water_speed = speed;
        /* Stock also disarms water when it contacts a Cat whose loss we suppressed. */
        else if (pal_pause_cat_frozen()) pal_bonus_chase_stock_water_speed_set(armed_water_speed);
    }
    if (mode == PAL_CHASE_HOLD) return false;
    ChaseCursor *cursor = &cursors[channel];
    if (cursor->scope != scope) *cursor = (ChaseCursor){.scope = scope};

    const uint32_t saved_dt = pal_bonus_chase_stock_dt_bits_get();
    float frame_dt;
    memcpy(&frame_dt, &saved_dt, sizeof frame_dt);
    if (!(frame_dt > 0)) return false;
    const float lag = target - cursor->elapsed;
    int steps = 1;
    float dt = frame_dt;
    if (mode == PAL_CHASE_LEAD) {
        /* Keep the native host at stock speed, including during the flyover. */
    } else if (!playing && lag > 0.075f) {
        /* While inputs are locked, bring the native hazard up to the authored start. */
        dt = PAL_BONUS_CHASE_DT;
        steps = (int)(lag / dt);
        if (steps > MAX_CATCHUP_STEPS) steps = MAX_CATCHUP_STEPS;
    } else if (running) {
        /* Correct against the estimated phase through native time, not a phase snap. */
        float speed = 1.0f + (lag + 0.025f) * 5.0f;
        if (speed < 0.55f) speed = 0.55f;
        if (speed > 1.50f) speed = 1.50f;
        dt *= speed;
        if (mode != PAL_CHASE_PREDICT && dt > lag + 0.085f) dt = lag + 0.085f;
    } else if (dt > lag) {
        dt = lag;
    }
    if (!(dt > 0.0001f)) return false;

    const bool spectator_water = channel == WATER && pal_bonus_chase_stock_water_speed_get() == UINT32_MAX &&
                                 pal_bonus_spectating();
    if (spectator_water) pal_bonus_chase_stock_water_speed_set(armed_water_speed);
    uint32_t dt_bits;
    memcpy(&dt_bits, &dt, sizeof dt_bits);
    pal_bonus_chase_stock_dt_bits_set(dt_bits);

    step->scope = scope;
    step->steps = steps;
    step->dt = dt;
    step->saved_dt_bits = saved_dt;
    step->managed = true;
    step->spectator_water = spectator_water;
    return true;
}

void pal_bonus_chase_post(const PalBonusChaseStep *step)
{
    if (!step || !step->managed) return;
    pal_bonus_chase_stock_dt_bits_set(step->saved_dt_bits);
    if (step->spectator_water) pal_bonus_chase_stock_water_speed_set(UINT32_MAX);
    cursors[step->channel].elapsed += step->dt * step->steps;
}
#endif
