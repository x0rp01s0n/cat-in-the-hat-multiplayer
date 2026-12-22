#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-enemy-projectile.h"
#include "pal-enemy-pose.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif

#include <string.h>

#ifdef CITH_TARGET_PS2
extern uint8_t *pal_ps2_rdram(void);
static inline void *ps2_guest_ptr(uint32_t address)
{
    return pal_ps2_rdram() + (address & 0x01FFFFFFu);
}
#define HLE_PTR(address) ps2_guest_ptr((uint32_t)(address))
static inline uint32_t read32(uint32_t address)
{
    uint32_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}
#else
#define read32(address) HLE_MEM32(address)
#endif

enum {
#ifndef CITH_TARGET_PS2
    CANNON_FIRE = CITH_VA_00020130, SPIKSHOT_FIRE = CITH_VA_0001FE00, SPIKSHOT_LAUNCH = CITH_VA_0001FEE4,
    SNAIL_RELEASE = CITH_VA_0001F9B4, CANNON_RELEASE = CITH_VA_0001EADF,
    SNAIL_SMOKE = CITH_VA_000202AA, PROJECTILE_LAUNCH = CITH_VA_0002044B,
    SNAIL_SOUND = CITH_VA_0001F9DB, CANNON_SOUND = CITH_VA_0001EB06,
    DROPPER_FIRE = CITH_VA_0001FEF0, DROPPER_LAUNCH = CITH_VA_00020013, DROPPER_SOUND = CITH_VA_0002003A,
    SOUND = 0x19A,
#else
    SOUND = 0x198,
#endif
    SPIKSHOT_MODEL = 14,
    MODEL = 0x52, ROW = 0x1D0, FIRE_CALLBACK = 0x50, DESCRIPTOR = 0x54,
    PROJECTILE_SPEED = 0x14,
};

static uint32_t firing_actor, muted_actor;
static float smoke_axis[4];

#ifndef CITH_TARGET_PS2
HLE_ORIGINAL(CITH_EnemyProjectileFire);
HLE_ORIGINAL(CITH_EnemyProjectileLaunch);
HLE_ORIGINAL(CITH_EnemyMuzzleBurst);
void __real_sub_000EE9B0(void);
#endif

static unsigned read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

#ifndef CITH_TARGET_PS2
HLE_EXPORT(CITH_EnemyProjectileFire)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    const uint32_t actor = HLE_ARG(0);
    if ((caller != SNAIL_RELEASE && caller != CANNON_RELEASE) || !actor ||
        !pal_enemy_cannon_model(read16(actor + MODEL))) {
        HLE_CALL_ORIGINAL(CITH_EnemyProjectileFire);
        return;
    }
    if (pal_enemy_shot_follows(actor)) {
        /* This callback and its caller's sound are both replaced by the owner's release. */
        muted_actor = actor;
        return;
    }
    firing_actor = actor;
    memset(smoke_axis, 0, sizeof smoke_axis);
    HLE_CALL_ORIGINAL(CITH_EnemyProjectileFire);
    firing_actor = 0;
}

HLE_EXPORT(CITH_EnemyMuzzleBurst)
{
    if (firing_actor && HLE_MEM32(g_esp) == SNAIL_SMOKE)
        memcpy(smoke_axis, HLE_PTR(HLE_ARG(1)), sizeof smoke_axis);
    HLE_CALL_ORIGINAL(CITH_EnemyMuzzleBurst);
}

HLE_EXPORT(CITH_EnemyProjectileLaunch)
{
    const uint32_t pc = HLE_MEM32(g_esp), actor = HLE_ARG(1);
    const bool spikshot = pc == SPIKSHOT_LAUNCH && actor && read16(actor + MODEL) == SPIKSHOT_MODEL;
    const bool dropper = pc == DROPPER_LAUNCH && actor && read16(actor + MODEL) == PAL_ENEMY_GOO_DROPPER;
    /* These releases use dedicated callbacks without a muzzle burst. */
    if ((spikshot || dropper) && pal_enemy_shot_follows(actor)) {
        muted_actor = actor;
        HLE_RETURN(0);
    }
    const bool record = spikshot || dropper || (firing_actor && pc == PROJECTILE_LAUNCH && actor == firing_actor);
    PalEnemyShot shot;
    if (record) {
        memcpy(&shot.speed, HLE_PTR(HLE_ARG(0) + PROJECTILE_SPEED), sizeof shot.speed);
        for (unsigned i = 0; i < 3; ++i)
            memcpy(shot.vectors[i], HLE_PTR(HLE_ARG(i + 3)), sizeof shot.vectors[i]);
        if (dropper) memcpy(shot.vectors[3], HLE_PTR(HLE_ARG(6)), sizeof shot.vectors[3]);
        else if (spikshot) memset(shot.vectors[3], 0, sizeof shot.vectors[3]);
        else memcpy(shot.vectors[3], smoke_axis, sizeof smoke_axis);
    }
    HLE_CALL_ORIGINAL(CITH_EnemyProjectileLaunch);
    if (record && g_eax) {
        shot.placement = shot.serial = shot.model = shot.age_ms = 0;
        pal_enemy_shot_publish(actor, shot);
    }
}

bool pal_enemy_projectile_mute_audio(void)
{
    const unsigned caller = HLE_MEM32(g_esp);
    if (!muted_actor || (caller != SNAIL_SOUND && caller != CANNON_SOUND && caller != DROPPER_SOUND) ||
        HLE_ARG(5) != muted_actor + 0x30) return false;
    muted_actor = 0;
    return true;
}

void pal_enemy_projectile_replay(uint32_t actor, const PalEnemyShot *shot)
{
    const uint32_t row = HLE_MEM32(actor + ROW);
    const bool spikshot = shot->model == SPIKSHOT_MODEL;
    const bool dropper = shot->model == PAL_ENEMY_GOO_DROPPER;
    const uint32_t fire = dropper ? DROPPER_FIRE : spikshot ? SPIKSHOT_FIRE : CANNON_FIRE;
    if (shot->model != read16(actor + MODEL) || !row || HLE_MEM32(row + FIRE_CALLBACK) != fire) return;
    const uint32_t desc = HLE_MEM32(row + DESCRIPTOR);
    if (!desc) return;

    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t vectors = (g_esp - sizeof shot->vectors) & ~15u;
    memcpy(HLE_PTR(vectors), shot->vectors, sizeof shot->vectors);
    g_esp = vectors - 32;
    HLE_MEM32(g_esp) = dropper ? DROPPER_LAUNCH : spikshot ? SPIKSHOT_LAUNCH : PROJECTILE_LAUNCH;
    HLE_ARG(0) = desc;
    HLE_ARG(1) = actor;
    HLE_ARG(2) = 0;
    for (unsigned i = 0; i < 3; ++i) HLE_ARG(3 + i) = vectors + 16 * i;
    /* The downward Dropper shot supplies its own up vector, not the actor's axis. */
    HLE_ARG(6) = dropper ? vectors + 48 : actor + 0x10;
    /* The projectile retains this local descriptor pointer, just as a stock shot does. */
    const uint32_t speed = HLE_MEM32(desc + PROJECTILE_SPEED);
    memcpy(HLE_PTR(desc + PROJECTILE_SPEED), &shot->speed, sizeof shot->speed);
    HLE_CALL_ORIGINAL(CITH_EnemyProjectileLaunch);
    HLE_MEM32(desc + PROJECTILE_SPEED) = speed;
    if (g_eax) {
        const bool snail = shot->model == 15;
        if (snail && (shot->vectors[3][0] || shot->vectors[3][1] || shot->vectors[3][2])) {
            HLE_MEM32(g_esp) = SNAIL_SMOKE;
            HLE_ARG(0) = vectors;
            HLE_ARG(1) = vectors + 48;
            HLE_CALL_ORIGINAL(CITH_EnemyMuzzleBurst);
        }
        HLE_MEM32(g_esp) = dropper ? DROPPER_SOUND : snail ? SNAIL_SOUND : CANNON_SOUND;
        HLE_ARG(0) = 0;
        HLE_ARG(1) = 4;
        HLE_ARG(2) = read16(actor + SOUND);
        HLE_ARG(3) = 0;
        HLE_ARG(4) = snail ? 0xFF : 0x400;
        HLE_ARG(5) = vectors;
        HLE_ARG(6) = 0;
        __real_sub_000EE9B0();
    }
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}
#else
bool pal_enemy_projectile_fire_pre(uint32_t actor)
{
    if (!actor || !pal_enemy_cannon_model(read16(actor + MODEL))) return true;
    if (pal_enemy_shot_follows(actor)) {
        muted_actor = actor;
        return false;
    }
    firing_actor = actor;
    memset(smoke_axis, 0, sizeof smoke_axis);
    return true;
}

void pal_enemy_projectile_fire_post(void)
{
    firing_actor = 0;
}

void pal_enemy_projectile_muzzle_burst(uint32_t axis_va)
{
    if (firing_actor && axis_va) {
        memcpy(smoke_axis, HLE_PTR(axis_va), 3 * sizeof(float));
        smoke_axis[3] = 0.0f;
    }
}

bool pal_enemy_projectile_launch_pre(unsigned kind, uint32_t desc, uint32_t actor,
                                     uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3,
                                     PalEnemyLaunchState *st)
{
    if (st) memset(st, 0, sizeof *st);
    const bool spikshot = kind == PAL_PROJ_LAUNCH_SPIKSHOT && actor && read16(actor + MODEL) == SPIKSHOT_MODEL;
    const bool dropper = kind == PAL_PROJ_LAUNCH_DROPPER && actor && read16(actor + MODEL) == PAL_ENEMY_GOO_DROPPER;
    if ((spikshot || dropper) && pal_enemy_shot_follows(actor)) {
        muted_actor = actor;
        return false;
    }
    const bool record = spikshot || dropper || (firing_actor && kind == PAL_PROJ_LAUNCH_CANNON && actor == firing_actor);
    if (record && st && desc) {
        st->actor = actor;
        st->record = true;
        memcpy(&st->shot.speed, HLE_PTR(desc + PROJECTILE_SPEED), sizeof st->shot.speed);
        const uint32_t vs[3] = {v0, v1, v2};
        for (unsigned i = 0; i < 3; ++i)
            if (vs[i]) memcpy(st->shot.vectors[i], HLE_PTR(vs[i]), sizeof st->shot.vectors[i]);
        if (dropper && v3) memcpy(st->shot.vectors[3], HLE_PTR(v3), sizeof st->shot.vectors[3]);
        else if (spikshot) memset(st->shot.vectors[3], 0, sizeof st->shot.vectors[3]);
        else memcpy(st->shot.vectors[3], smoke_axis, sizeof smoke_axis);
    }
    return true;
}

void pal_enemy_projectile_launch_post(const PalEnemyLaunchState *st, uint32_t launched)
{
    if (!st || !st->record || !launched) return;
    PalEnemyShot shot = st->shot;
    shot.placement = shot.serial = shot.model = shot.age_ms = 0;
    pal_enemy_shot_publish(st->actor, shot);
}

bool pal_enemy_projectile_mute_audio_at(uint32_t pos_va)
{
    if (!muted_actor || pos_va != muted_actor + 0x30u) return false;
    muted_actor = 0;
    return true;
}

void pal_enemy_projectile_replay(uint32_t actor, const PalEnemyShot *shot)
{
    const uint32_t row = read32(actor + ROW);
    const bool dropper = shot->model == PAL_ENEMY_GOO_DROPPER;
    const uint32_t fire = pal_enemy_proj_stock_fire_cb(shot->model);
    if (shot->model != read16(actor + MODEL) || !row || !fire || read32(row + FIRE_CALLBACK) != fire) return;
    const uint32_t desc = read32(row + DESCRIPTOR);
    if (!desc) return;

    if (pal_enemy_proj_stock_launch(desc, actor, shot->vectors, shot->speed, dropper)) {
        const bool snail = shot->model == 15;
        if (snail && (shot->vectors[3][0] || shot->vectors[3][1] || shot->vectors[3][2]))
            pal_enemy_proj_stock_muzzle_burst(shot->vectors[0], shot->vectors[3]);
        pal_enemy_proj_stock_play_sfx((uint16_t)read16(actor + SOUND), snail ? 0xFFu : 0x400u, shot->vectors[0]);
    }
}
#endif
