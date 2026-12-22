#include "cith_va_map.h"
#include "pal-enemy-capture-stock.h"
#include "pal-bonus-sync.h"
#include "pal-enemy-capture.h"
#include "pal-goo.h"
#include "pal-pause.h"
#include "pal-player.h"
#include "pal-team.h"
#include "hle.h"
#include "recomp_types_simd.h"

#include <math.h>
#include <string.h>

HLE_ORIGINAL(CITH_CatCheckFloatingBubblePickup);

enum {
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, PLAY_MODE = CITH_VA_00262BD8, TITLE_ATTRACT_DEMO = 3,
    EXIT_STATE = CITH_VA_002A0070, RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    LIVE = CITH_VA_00318BA4, RETIRED = CITH_VA_00318C24,
    LOOSE_LIVE = CITH_VA_00262EB8, LOOSE_RETIRED = CITH_VA_00262EBC, LOOSE_KIND = 14,
    KIND = 0x50, SUBTYPE = 0x52, AUTHORED_ID = 0x54, NEXT = 0xFC, ACTOR_MOVEMENT = 0x1D4,
    LOOSE_SOUND = 0xF0, LOOSE_TIMER = 0x1A0, STOCK_LOOSE_TIMER = CITH_VA_00214F14,
    CARRIED = CITH_VA_00296DE0, CARRIED_TIME = CITH_VA_00296FB4, CARRIED_ORIGINAL = CITH_VA_00296FCC,
    FLOAT_BASE = CITH_VA_00293800, FLOAT_COUNT = 12, FLOAT_STRIDE = 0x230,
    BUBBLE_CENTER = 0x30, BUBBLE_SIZE = 0x1D0, BUBBLE_TIME = 0x1D4, BUBBLE_ORIGINAL = 0x1EC,
    BUBBLE_MODEL_CENTER = 0x1F0 + 0x30,
    MODEL_DONORS = CITH_VA_00318B40, ACTOR_MODEL = 0x100, IMPACT_SCRATCH = 0x1E0,
    THROW_SELECTOR = CITH_VA_00295FF0, SHOT_BRANCH_RETURN = CITH_VA_000C84A4,
    HOLDER_RETURN = CITH_VA_0001B64E, CAPTURE_RETURN = CITH_VA_000C72FE, CLEAR_EFFECT_RETURN = CITH_VA_000C59FC,
    POP_CARRY_RETURN = CITH_VA_000C5A23,
    ALLOC_FLOAT_RETURN = CITH_VA_000C72BE, CLEAR_FLOAT_RETURN = CITH_VA_000C5A6B,
    LOOSE_HOLDER_RETURN = CITH_VA_00092292, LOOSE_ALLOC_RETURN = CITH_VA_000C74B7, LOOSE_RETIRE_RETURN = CITH_VA_000C74E2,
    CAPTURED = 1, MAX_ENEMIES = 8 * 512,
};

typedef struct {
    struct recomp_cpu cpu;
    RecompXmm xmm[8];
} GuestState;

static PalEnemyCaptureHeld remote_holds_original, can_launch_payload;
static uint32_t replay_actor;

void __real_sub_000C7520(void);
void __real_sub_000A80A0(void);
void CITH_SUB_00025AC0(void);
void CITH_SUB_000C3DB0(void);
void CITH_SUB_000C5EF0(void);
void CITH_SUB_000C4F70(void);
void CITH_SUB_000134F0(void);
void CITH_SUB_0008D370(void);
void CITH_SUB_0003C240(void);
void CITH_SUB_0003B820(void);

void pal_enemy_capture_stock_hooks(PalEnemyCaptureHeld remote_holds, PalEnemyCaptureHeld can_launch)
{
    remote_holds_original = remote_holds;
    can_launch_payload = can_launch;
}

bool pal_enemy_capture_stock_replaying(uint32_t actor)
{
    return actor && actor == replay_actor;
}

static float read_float(uint32_t address)
{
    float value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static void write_float(uint32_t address, float value)
{
    memcpy(HLE_PTR(address), &value, sizeof value);
}

static bool stock_room(unsigned level, unsigned room)
{
    return level >= 3 && level <= 46 && room < 8 && HLE_MEM32(LEVEL) == level && HLE_MEM32(ROOM) == room &&
           HLE_MEM32(PLAY_MODE) != TITLE_ATTRACT_DEMO && !HLE_MEM32(EXIT_STATE) &&
           !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING);
}

HLE_EXPORT(CITH_CatCheckFloatingBubblePickup)
{
    if (pal_pause_cat_frozen() || pal_bonus_spectating() ||
        pal_team_hold_cat(HLE_MEM32(LEVEL), HLE_MEM32(ROOM))) return;
    /* Stock's scan can replace the carry, regardless of which bubble supplied it. */
    if (read_float(CARRIED_TIME) > 0.f && pal_player_sync_enabled() &&
        stock_room(HLE_MEM32(LEVEL), HLE_MEM32(ROOM))) return;
    HLE_CALL_ORIGINAL(CITH_CatCheckFloatingBubblePickup);
}

static bool current_identity(uint32_t actor, unsigned level, uint16_t phase, PalEnemyIdentity *id)
{
    return actor && pal_enemy_authored_combat(actor, id) && id->phase == phase && stock_room(level, id->room);
}

static unsigned read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

uint16_t pal_loose_goo_id(uint32_t actor)
{
    if (!actor || read16(actor + KIND) != LOOSE_KIND || read16(actor + SUBTYPE) != 0) return 0;
    const unsigned id = read16(actor + AUTHORED_ID);
    return id >= 16 && id < 0x2000 && (id & 15u) == HLE_MEM32(ROOM) ? (uint16_t)id : 0;
}

static uint32_t find_loose(uint32_t list, uint32_t id)
{
    if (!id) return 0;
    uint32_t actor = HLE_MEM32(list);
    for (unsigned i = 0; actor && i < MAX_ENEMIES; ++i, actor = HLE_MEM32(actor + NEXT))
        if (pal_loose_goo_id(actor) == id) return actor;
    return 0;
}

uint32_t pal_loose_goo_model(uint16_t id)
{
    uint32_t actor = find_loose(LOOSE_RETIRED, id);
    if (!actor) actor = find_loose(LOOSE_LIVE, id);
    return actor ? actor + ACTOR_MODEL : 0;
}

static bool capturable_identity(uint32_t actor, unsigned level, PalEnemyIdentity *id)
{
    const uint16_t loose = pal_loose_goo_id(actor);
    if (!loose) return current_identity(actor, level, CAPTURED, id);
    *id = (PalEnemyIdentity){loose, loose & 15u, PAL_CAPTURE_LOOSE_GOO, CAPTURED};
    return stock_room(level, id->room);
}

static uint32_t find_actor(uint32_t list, PalEnemyIdentity key, PalEnemyIdentity *matched)
{
    uint32_t actor = HLE_MEM32(list);
    for (unsigned i = 0; actor && i < MAX_ENEMIES; ++i, actor = HLE_MEM32(actor + NEXT)) {
        PalEnemyIdentity id;
        if (pal_enemy_authored_combat(actor, &id) && id.room == key.room && id.model == key.model &&
            id.placement == key.placement) {
            *matched = id;
            return actor;
        }
    }
    return 0;
}

static uint32_t captured_actor(uint16_t level, PalEnemyIdentity key)
{
    if (!stock_room(level, key.room)) return 0;
    if (key.model == PAL_CAPTURE_LOOSE_GOO) return find_loose(LOOSE_RETIRED, key.placement);
    PalEnemyIdentity id;
    const uint32_t actor = find_actor(RETIRED, key, &id);
    return actor && id.phase == CAPTURED ? actor : 0;
}

static uint32_t find_float(uint32_t actor)
{
    if (!actor) return 0;
    for (unsigned i = 0; i < FLOAT_COUNT; ++i) {
        const uint32_t bubble = FLOAT_BASE + i * FLOAT_STRIDE;
        if (HLE_MEM32(bubble + BUBBLE_ORIGINAL) == actor && read_float(bubble + BUBBLE_TIME) > 0.f)
            return bubble;
    }
    return 0;
}

void __wrap_sub_000C7520(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    const bool capture = remote_holds_original && (caller == HOLDER_RETURN || caller == LOOSE_HOLDER_RETURN);
    const uint32_t actor = capture ? HLE_ARG(0) : 0;
    __real_sub_000C7520();
    if (!actor || g_eax) return;
    PalEnemyIdentity id;
    const unsigned level = HLE_MEM32(LEVEL);
    if (capturable_identity(actor, level, &id) && remote_holds_original((uint16_t)level, id))
        g_eax = 1;
}

void __wrap_sub_000A80A0(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_000A80A0();
    if (caller != SHOT_BRANCH_RETURN || HLE_MEM32(THROW_SELECTOR) ||
        !(read_float(CARRIED_TIME) > 0.f)) return;
    const uint32_t level = HLE_MEM32(LEVEL), actor = HLE_MEM32(CARRIED_ORIGINAL);
    PalEnemyIdentity id;
    /* Right before stock chooses its launch, use an ordinary shot if only the carry is pending. */
    if (!pal_goo_can_launch() || (can_launch_payload && capturable_identity(actor, level, &id) &&
                                  !can_launch_payload((uint16_t)level, id)))
        HLE_MEM32(THROW_SELECTOR) = 1;
}

static GuestState save_guest(void)
{
    return (GuestState){g_cpu, {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7}};
}

static void restore_guest(const GuestState *state)
{
    g_cpu = state->cpu;
    g_xmm0 = state->xmm[0]; g_xmm1 = state->xmm[1]; g_xmm2 = state->xmm[2]; g_xmm3 = state->xmm[3];
    g_xmm4 = state->xmm[4]; g_xmm5 = state->xmm[5]; g_xmm6 = state->xmm[6]; g_xmm7 = state->xmm[7];
}

static uint32_t guest_call(void (*stock)(void), uint32_t pc, const uint32_t *args, unsigned count)
{
    const uint32_t stack = g_esp;
    g_esp -= (count + 1) * 4;
    HLE_MEM32(g_esp) = pc;
    for (unsigned i = 0; i < count; ++i) HLE_MEM32(g_esp + (i + 1) * 4) = args[i];
    stock();
    g_esp = stack;
    return g_eax;
}

static bool capture_original(uint32_t actor, bool loose)
{
    if (loose) {
        const uint32_t sound = actor + LOOSE_SOUND;
        guest_call(CITH_SUB_000134F0, CITH_VA_000C74CC, &sound, 1);
        const uint32_t move[] = {actor, LOOSE_LIVE, LOOSE_RETIRED};
        if (guest_call(CITH_SUB_0008D370, LOOSE_RETIRE_RETURN, move, 3)) return false;
        guest_call(CITH_SUB_0003C240, CITH_VA_000C74EE, &actor, 1);
        guest_call(CITH_SUB_0003B820, CITH_VA_000C74FA, &actor, 1);
        HLE_MEM32(actor + LOOSE_TIMER) = HLE_MEM32(STOCK_LOOSE_TIMER);
        return true;
    }
    guest_call(CITH_SUB_00025AC0, CAPTURE_RETURN, &actor, 1);
    return HLE_MEM32(RETIRED) == actor;
}

static void clear_float(uint32_t bubble)
{
    guest_call(CITH_SUB_000C3DB0, CLEAR_FLOAT_RETURN, &bubble, 1);
    HLE_MEM32(bubble + BUBBLE_TIME) = 0;
    HLE_MEM32(bubble + BUBBLE_ORIGINAL) = 0;
}

static bool finite_center(const float position[4])
{
    return isfinite(position[0]) && isfinite(position[1]) && isfinite(position[2]);
}

bool pal_enemy_capture_stock_float_sample(uint16_t level, PalEnemyIdentity key, float position[4])
{
    const uint32_t bubble = find_float(captured_actor(level, key));
    if (!bubble) return false;
    memcpy(position, HLE_PTR(bubble + BUBBLE_CENTER), 3 * sizeof *position);
    position[3] = read_float(bubble + BUBBLE_SIZE);
    return finite_center(position) && isfinite(position[3]) && position[3] >= 0.f;
}

bool pal_enemy_capture_stock_make_float(uint16_t level, PalEnemyIdentity key, const float position[4])
{
    if (replay_actor || !stock_room(level, key.room) || !finite_center(position) ||
        !isfinite(position[3]) || position[3] < 0.f) return false;

    PalEnemyIdentity id;
    const bool loose = key.model == PAL_CAPTURE_LOOSE_GOO;
    const uint32_t live = loose ? find_loose(LOOSE_LIVE, key.placement) : find_actor(LIVE, key, &id);
    const uint32_t actor = live ? live : captured_actor(level, key);
    if (!actor || (!loose && live && !HLE_MEM32(actor + ACTOR_MOVEMENT))) return false;
    if (find_float(actor)) return true;

    const GuestState saved = save_guest();
    /* A late float must not replace the exact actor in a local carry or rethrow. */
    if (!live && guest_call(__real_sub_000C7520, HOLDER_RETURN, &actor, 1)) {
        restore_guest(&saved);
        return false;
    }

    /* Stock C4F70 reads only these words, then owns a real float (not a projectile). */
    const uint32_t stack = g_esp, scratch = (stack - IMPACT_SCRATCH) & ~15u;
    memcpy(HLE_PTR(scratch + BUBBLE_CENTER), position, 3 * sizeof *position);
    write_float(scratch + BUBBLE_CENTER + 12, 1.f);
    write_float(scratch + BUBBLE_SIZE, position[3]);
    const uint32_t donor = loose ? 0 : HLE_MEM32(MODEL_DONORS + key.model * 4);
    const uint32_t args[] = {actor, donor ? donor : actor + ACTOR_MODEL, scratch, loose};
    g_esp = scratch;
    const uint32_t bubble = guest_call(CITH_SUB_000C4F70, loose ? LOOSE_ALLOC_RETURN : ALLOC_FLOAT_RETURN, args, 4);
    g_esp = stack;

    bool done = bubble != 0;
    if (done && live) {
        replay_actor = actor;
        done = capture_original(actor, loose);
        replay_actor = 0;
        if (!done) clear_float(bubble);
    }
    restore_guest(&saved);
    return done;
}

void pal_enemy_capture_stock_move_float(uint16_t level, PalEnemyIdentity key, const float position[4], float alpha)
{
    const uint32_t bubble = find_float(captured_actor(level, key));
    if (!bubble || !(alpha > 0.f) || !finite_center(position)) return;
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t address = bubble + BUBBLE_CENTER + i * 4;
        const double current = read_float(address);
        const float next = alpha < 1.f && isfinite(current) ?
            (float)(current + ((double)position[i] - current) * alpha) : position[i];
        write_float(address, next);
        /* Stock draws the captive from a separate matrix, not the shell center. */
        write_float(bubble + BUBBLE_MODEL_CENTER + i * 4, next);
    }
}

void pal_enemy_capture_stock_remove_float(uint16_t level, PalEnemyIdentity key)
{
    const uint32_t bubble = find_float(captured_actor(level, key));
    if (!bubble) return;
    const GuestState saved = save_guest();
    clear_float(bubble);
    restore_guest(&saved);
}

bool pal_enemy_capture_stock_replay(uint16_t level, PalEnemyIdentity key)
{
    if (replay_actor || !stock_room(level, key.room)) return false;
    PalEnemyIdentity id;
    const bool loose = key.model == PAL_CAPTURE_LOOSE_GOO;
    const uint32_t actor = loose ? find_loose(LOOSE_LIVE, key.placement) : find_actor(LIVE, key, &id);
    if (!actor) return captured_actor(level, key) != 0;
    if (!loose && !HLE_MEM32(actor + ACTOR_MOVEMENT)) return false;

    const GuestState saved = save_guest();
    replay_actor = actor;
    const bool done = capture_original(actor, loose);
    replay_actor = 0;
    restore_guest(&saved);
    return done;
}

bool pal_enemy_capture_stock_local_holds(uint16_t level, PalEnemyIdentity key)
{
    const uint32_t actor = captured_actor(level, key);
    if (!actor) return false;

    const GuestState saved = save_guest();
    const bool held = guest_call(__real_sub_000C7520, HOLDER_RETURN, &actor, 1) != 0;
    restore_guest(&saved);
    return held;
}

bool pal_enemy_capture_stock_local_carries(uint16_t level, PalEnemyIdentity key)
{
    if (!(read_float(CARRIED_TIME) > 0.f)) return false;
    const uint32_t actor = captured_actor(level, key);
    return actor && HLE_MEM32(CARRIED_ORIGINAL) == actor;
}

static void clear_carry(bool burst)
{
    const GuestState saved = save_guest();
    guest_call(CITH_SUB_000C3DB0, CLEAR_EFFECT_RETURN, (uint32_t[]){CARRIED}, 1);
    HLE_MEM32(CARRIED_TIME) = 0;
    HLE_MEM32(CARRIED_ORIGINAL) = 0;
    if (burst) guest_call(CITH_SUB_000C5EF0, POP_CARRY_RETURN, (uint32_t[]){CARRIED}, 1);
    HLE_MEM32(THROW_SELECTOR) = 1;
    restore_guest(&saved);
}

bool pal_enemy_capture_stock_drop_carry(uint16_t level, PalEnemyIdentity key)
{
    if (!pal_enemy_capture_stock_local_carries(level, key)) return false;
    clear_carry(false);
    return true;
}

bool pal_bubble_stock_pop_carry(void)
{
    if (!(read_float(CARRIED_TIME) > 0.f)) return false;
    pal_enemy_capture_carry_popping();
    pal_goo_carry_popping();
    clear_carry(true);
    return true;
}
