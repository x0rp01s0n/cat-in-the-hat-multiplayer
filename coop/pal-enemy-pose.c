#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-enemy-pose.h"
#include "pal-boss.h"
#include "pal-motion.h"
#include "pal-seat-inbox.h"
#include "pal-team.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#endif
#include "pal-platform.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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
static inline void write32(uint32_t address, uint32_t value)
{
    memcpy(HLE_PTR(address), &value, sizeof value);
}
#else
#define read32(address) HLE_MEM32(address)
#define write32(address, value) (HLE_MEM32(address) = (value))
#endif

enum {
#ifndef CITH_TARGET_PS2
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, PLAY_MODE = CITH_VA_00262BD8, TITLE_ATTRACT_DEMO = 3,
    EXIT_STATE = CITH_VA_002A0070, RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    LIVE_ENEMIES = CITH_VA_00318BA4, RETIRED_ENEMIES = CITH_VA_00318C24,
    DRAW_NORMAL = CITH_VA_0003D942, DRAW_SPECIAL = CITH_VA_0003DA99, DRAW_SPECIAL_ALT = CITH_VA_0003DAB1,
    MODEL_QUEUE_COUNT = CITH_VA_002C8BB4, QUEUE_CAPACITY = 256,
#endif
    NEXT = 0xFC, ACTOR_MODEL = 0x100, RESPAWN_TIMER = 0x1F0, SPAWNING = 2, ROAMING = 4, ATTACKING = 5,
    HOST = 1, GUEST = 2, MAX_ROWS = 128, MAX_LIVE_SCAN = 8 * 512,
    POLL_MS = 50, POSE_TTL_MS = 600, BOUNCER_TTL_MS = 1250, BOUNCER_OMISSION_MS = 150,
    COAST_AFTER_MS = 75, COAST_HISTORY_MS = 175,
    DINO_COAST_MS = 175, DINO_WALK_LIMIT = 4000, DINO_TURN_LIMIT = 5,
    ANIMATION_TRAILER = 1, SHOT_TRAILER = 2, MOVER_TRAILER = 4, ARENA_ATTEMPT_SHIFT = 3,
    MAX_MOVERS = 32, BOUNCER_SEED_TTL_MS = 1500,
    MAX_SHOTS = 12, SHOT_TTL_MS = 450, CANNON_YIELD_MS = 900, STOCK_CLIP = 0x108,
    ACTOR_ID = 0x54, PLAYER_SENSOR = 0x1DE, PLAYER_NEAR = 0x8000, ROOM_ACTORS = 512,
    MODEL_ROW = 0x1D0, BOUNCER_GRAVITY = 0x28, RADIUS = 0x70, CANNON_AIM = 5, CANNON_RELEASE = 6,
    MOTION_FLAGS = 0x56, USE_STOCK_MOVER = 0x100, VERTICAL_VELOCITY = 0x1A4,
    SPLINE_CONTROLLER = 0x1D4, SPLINE_FLAGS = 0x1C, SPLINE_RUNNING = 4,
    ACTOR_ACTION = 0x1D8, ACTOR_PHASE = 0x1DC, PLUNGER_READY = 5, PLUNGER_COOLDOWN = 0x38,
    DROPPER_ON_PATH = 6,
};
enum { ATTACK_NONE, ATTACK_LOCAL, ATTACK_YIELDED };

/* XEP1: stock PAL matrices, optional per-row clips, mover directory/rows, and recent launches. */
typedef struct {
    char tag[4];
    uint32_t visit, sequence;
    uint16_t level, room, count, reserved;
} PoseHeader;

typedef struct {
    uint32_t placement;
    uint16_t model, phase;
    float matrix[16];
} PoseRow;

typedef struct {
    PoseHeader header;
    PoseRow rows[MAX_ROWS];
    uint8_t clips[MAX_ROWS];
    PalEnemyBouncerSeed movers[MAX_MOVERS];
    PalEnemyShot shots[MAX_SHOTS];
    unsigned mover_count, shot_count;
} Snapshot;
typedef struct {
    PoseRow row;
    uint64_t received, omitted;
    uint32_t sequence;
    uint8_t clip;
    PalEnemyBouncerSeed seed;
    bool moving, airborne, floor_known;
    float speed[3], floor, sample_dt;
} BouncerPose;
typedef struct {
    float velocity[3], yaw_rate;
    bool walking;
} DinoMotion;
typedef struct {
    Snapshot pose;
    uint64_t generation, received;
    uint32_t played[MAX_SHOTS];
    unsigned next_played;
    BouncerPose bouncers[MAX_ROWS];
    unsigned bouncer_count, bouncer_room;
    DinoMotion dino[MAX_ROWS]; /* Indexed by the most recently accepted pose packet. */
} SeatPose;
typedef struct { uint32_t actor, placement; unsigned episode; uint64_t cannon_yield_until; } LocalAttack;
typedef struct { uint32_t placement; uint16_t model; uint8_t last_owner; } CannonTurn;
typedef struct {
    unsigned source;
    uint64_t received, generation;
    PalEnemyBouncerSeed mover;
    float matrix[16];
} BouncerHandoff;
typedef struct { PalEnemyShot shot; uint64_t at; } LocalShot;

_Static_assert(sizeof(PoseHeader) == 20 && sizeof(PoseRow) == 72 && sizeof(PalEnemyBouncerSeed) == 84 &&
               sizeof(PalEnemyShot) == 80, "PAL enemy pose wire layout");

static unsigned role, seat;
static bool configured, physics, legacy_draw, trace, active, multi;
#ifndef CITH_TARGET_PS2
static bool showed_draw;
static uint32_t matrices;
#endif
static bool idle, send_pending;
static uint32_t route_visit, route_level, route_room, last_sequence, send_sequence;
static uint64_t next_poll, frame_at, received_at, published_at, legacy_generation;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX], seat_inbox[PATH_MAX];
static Snapshot current, previous, published;
static SeatPose peers[PAL_LAST_GUEST + 1];
static SeatPose legacy_shots;
static LocalShot shots[MAX_SHOTS];
static unsigned shot_count;
static uint32_t shot_serial;
static LocalAttack attacks[ROOM_ACTORS];
static BouncerHandoff handoffs[ROOM_ACTORS];
static PalEnemyIdentity taken[MAX_ROWS];
static unsigned taken_count;
static CannonTurn cannon_turns[MAX_ROWS];
static unsigned cannon_turn_count;
static uint32_t arena_attempt, arena_spawn_epoch;
static bool arena_dog_started[ROOM_ACTORS];

static bool opted_in(const char *variable)
{
    const char *value = getenv(variable);
    return value && strcmp(value, "1") == 0;
}

static bool make_path(char out[PATH_MAX], const char *dir, const char *name, const char *suffix)
{
    int n = snprintf(out, PATH_MAX, "%s/%s%s", dir, name, suffix);
    return n >= 0 && n < PATH_MAX;
}

static void configure(void)
{
    const char *slot = getenv("CITH_SESSION_SLOT"), *dir = getenv("CITH_SESSION_DIR");
    if (!slot || !dir || !*dir) return;
    configured = true;
    physics = pal_enemy_physics_enabled();
    legacy_draw = !physics && opted_in("CITH_PAL_ENEMY_POSE");
    trace = opted_in("CITH_PAL_ENEMY_TRACE");
    if (!physics && !legacy_draw) return;
    if (strcmp(slot, "1") != 0 && strcmp(slot, "2") != 0) return;
    bool host = *slot == '1';
    const char *host_name = "xbox.enemy.pose", *guest_name = "xbox.enemy.pose.guest";
    const char *send_name = host ? host_name : guest_name;
    if (make_path(incoming, dir, host ? guest_name : host_name, "") &&
        make_path(outgoing, dir, send_name, "") && make_path(temporary, dir, send_name, ".tmp") &&
        make_path(seat_inbox, dir, host_name, "")) {
        role = host ? HOST : GUEST;
        seat = pal_session_seat(role);
        multi = pal_session_seat(0) != 0;
    }
}

static bool stock_room(uint32_t level, uint32_t room)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(LEVEL) == level && HLE_MEM32(ROOM) == room &&
           HLE_MEM32(PLAY_MODE) != TITLE_ATTRACT_DEMO && !HLE_MEM32(EXIT_STATE) &&
           !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING);
#else
    return pal_enemy_pose_stock_room(level, room);
#endif
}

static uint32_t live_enemies_head(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(LIVE_ENEMIES);
#else
    return pal_enemy_pose_stock_live_head();
#endif
}

static uint32_t retired_enemies_head(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(RETIRED_ENEMIES);
#else
    return pal_enemy_pose_stock_retired_head();
#endif
}

static bool finite_matrix(const float m[16])
{
    for (unsigned i = 0; i < 16; ++i)
        if (!isfinite(m[i])) return false;
    return true;
}

static void clear_snapshots(void)
{
    current.header.count = previous.header.count = 0;
    if (multi) memset(peers, 0, sizeof peers);
#ifndef CITH_TARGET_PS2
    showed_draw = false;
#endif
}

static bool pose_phase(unsigned model, unsigned phase)
{
    if (model > PAL_ENEMY_LAST_STANDARD)
        return physics && pal_enemy_combat_model(model) && phase >= 3 && phase <= 8;
    return phase == ROAMING || (physics && phase == ATTACKING);
}

static bool arena_dog(unsigned level, unsigned room, unsigned model)
{
    return pal_boss_level(level) && room == 0 && model == 0;
}

static unsigned arena_attempt_tag(void)
{
    return arena_attempt ? 1 + (arena_attempt - 1) % (UINT16_MAX >> ARENA_ATTEMPT_SHIFT) : 0;
}

static bool spawn_row(const PoseHeader *header, const PoseRow *row)
{
    return (header->reserved >> ARENA_ATTEMPT_SHIFT) && row->phase <= SPAWNING &&
           arena_dog(header->level, header->room, row->model);
}

static const PoseRow *find_row(const Snapshot *snapshot, PalEnemyIdentity id, bool allow_spawn)
{
    if (snapshot->header.room != id.room) return NULL;
    const unsigned attempt = snapshot->header.reserved >> ARENA_ATTEMPT_SHIFT;
    if (attempt && attempt != arena_attempt_tag() && arena_dog(snapshot->header.level, id.room, id.model))
        return NULL;
    for (unsigned i = 0; i < snapshot->header.count; ++i) {
        const PoseRow *row = &snapshot->rows[i];
        /* Leaving patrol to attack does not change ownership or placement identity. */
        if (row->placement == id.placement && row->model == id.model &&
            (allow_spawn || !spawn_row(&snapshot->header, row)))
            return row;
    }
    return NULL;
}

static const PoseRow *find(const Snapshot *snapshot, PalEnemyIdentity id)
{
    return find_row(snapshot, id, false);
}

static unsigned actor_ordinal(uint32_t actor)
{
    uint16_t stock_id;
    memcpy(&stock_id, HLE_PTR(actor + ACTOR_ID), sizeof stock_id);
    return stock_id >> 4;
}

static bool initial_arena_dog(uint32_t actor, PalEnemyIdentity id)
{
    unsigned ordinal = actor_ordinal(actor);
    return arena_dog(route_level, id.room, id.model) && id.room == route_room &&
           ordinal && ordinal < ROOM_ACTORS && !arena_dog_started[ordinal];
}

void pal_enemy_pose_stock_spawned(uint32_t actor, PalEnemyIdentity id)
{
    if (arena_attempt && id.phase > SPAWNING && initial_arena_dog(actor, id))
        arena_dog_started[actor_ordinal(actor)] = true;
}

static void arena_spawn_follow(void)
{
    if (!arena_attempt || idle) return;
    uint32_t actor = live_enemies_head();
    for (unsigned n = 0; actor && n < MAX_LIVE_SCAN; ++n, actor = read32(actor + NEXT)) {
        PalEnemyIdentity id;
        if (pal_enemy_authored_combat(actor, &id)) pal_enemy_pose_stock_spawned(actor, id);
    }
    if (role != GUEST) return;
    const Snapshot *source = multi ? &peers[HOST].pose : &current;
    const uint64_t age = frame_at - (multi ? peers[HOST].received : received_at);
    if (age > POSE_TTL_MS || (source->header.reserved >> ARENA_ATTEMPT_SHIFT) != arena_attempt_tag()) return;

    actor = retired_enemies_head();
    for (unsigned n = 0; actor && n < MAX_LIVE_SCAN; ++n, actor = read32(actor + NEXT)) {
        PalEnemyIdentity id;
        if (!pal_enemy_authored_combat(actor, &id) || id.phase > SPAWNING || !initial_arena_dog(actor, id)) continue;
        const PoseRow *row = find_row(source, id, true);
        if (!row || row->phase < id.phase) continue;
        /* Drive the original countdown, not the list, clip or contact state. A late peer
           can hurry to the growth animation, but a live pose cannot skip that animation. */
        if (row->phase > id.phase && id.phase == SPAWNING && !spawn_row(&source->header, row)) continue;
        float remaining = row->phase == id.phase ? fmaxf(0.f, row->matrix[15] - age * .001f) : 0.f;
        memcpy(HLE_PTR(actor + RESPAWN_TIMER), &remaining, sizeof remaining);
    }
}

static bool attack_row(const PoseRow *row)
{
    if (!row) return false;
    if (pal_enemy_bouncer_model(row->model) || row->model == PAL_ENEMY_GOO_DROPPER)
        return row->phase == ATTACKING;
    return pal_enemy_attack_phase(row->model, row->phase);
}

static bool player_detected(uint32_t actor)
{
    uint16_t sensor;
    memcpy(&sensor, HLE_PTR(actor + PLAYER_SENSOR), sizeof sensor);
    return sensor == PLAYER_NEAR;
}

static bool cannon_target_down(PalEnemyIdentity id)
{
    return pal_enemy_cannon_model(id.model) && pal_team_hold_cat(route_level, route_room);
}

bool pal_enemy_bouncer_target_down(void)
{
    return physics && active && stock_room(route_level, route_room) && pal_team_hold_cat(route_level, route_room);
}

static bool native_attack(uint32_t actor, PalEnemyIdentity id)
{
    if (pal_enemy_bouncer_model(id.model) && id.phase == ROAMING)
        return player_detected(actor) && !pal_enemy_bouncer_target_down();
    /* A Dropper can be on its flight path without a Cat in its stock sensor. */
    if (id.model == PAL_ENEMY_GOO_DROPPER)
        return id.phase == DROPPER_ON_PATH && player_detected(actor);
    return pal_enemy_attack_phase(id.model, id.phase);
}

static bool rearm_plunger(uint32_t actor)
{
    const uint32_t controller = read32(actor + SPLINE_CONTROLLER);
    const uint32_t model = read32(actor + MODEL_ROW);
    if (!controller || !model) return false;

    /* A projected clip can block the losing native windup forever. Resume at the
       stock retract exit so the next strike needs a fresh target and floor test. */
    const uint16_t phase = PLUNGER_READY;
    uint16_t motion;
    memcpy(&motion, HLE_PTR(actor + MOTION_FLAGS), sizeof motion);
    motion |= USE_STOCK_MOVER;
    memcpy(HLE_PTR(actor + MOTION_FLAGS), &motion, sizeof motion);
    memcpy(HLE_PTR(actor + ACTOR_PHASE), &phase, sizeof phase);
    write32(controller + SPLINE_FLAGS, read32(controller + SPLINE_FLAGS) | SPLINE_RUNNING);
    write32(actor + ACTOR_ACTION, 0);
    write32(actor + VERTICAL_VELOCITY, 0);
    write32(actor + RESPAWN_TIMER, read32(model + PLUNGER_COOLDOWN));
    return true;
}

static bool bouncer_pose_recent(const BouncerPose *entry)
{
    return frame_at - entry->received <= BOUNCER_TTL_MS &&
           (!entry->omitted || frame_at - entry->omitted <= BOUNCER_OMISSION_MS);
}

static const BouncerPose *last_bouncer(const SeatPose *peer, PalEnemyIdentity id)
{
    if (peer->bouncer_room != id.room || !pal_enemy_bouncer_model(id.model)) return NULL;
    for (unsigned i = 0; i < peer->bouncer_count; ++i) {
        const BouncerPose *entry = &peer->bouncers[i];
        if (entry->row.placement == id.placement && entry->row.model == id.model &&
            bouncer_pose_recent(entry)) return entry;
    }
    return NULL;
}

static bool bouncer_arc(unsigned phase)
{
    return phase == ROAMING || phase == ATTACKING;
}

static bool bouncer_flight_clip(unsigned clip)
{
    return clip >= 5 && clip <= 7;
}

static void coast_bouncer(uint32_t actor, const BouncerPose *entry, float position[3], float velocity[3])
{
    const uint64_t age = frame_at - entry->received;
    if (!entry->moving) return;
    float radius;
    memcpy(&radius, HLE_PTR(actor + RADIUS), sizeof radius);
    if (!isfinite(radius) || radius <= 0.f) return;
    const float speed = hypotf(entry->speed[0], entry->speed[2]);
    if (speed > 40.f * radius || fabsf(entry->speed[1]) > 50.f * radius) return;

    float downward = 0.f;
    const uint32_t model_row = read32(actor + MODEL_ROW);
    if (model_row && entry->airborne)
        memcpy(&downward, HLE_PTR(model_row + BOUNCER_GRAVITY), sizeof downward);
    if (!isfinite(downward) || downward < 0.f || downward > 150.f * radius) downward = 0.f;
    /* A peer can first become visible midair. Only a grounded sample is a floor observation. */
    const float floor = downward <= 0.f ? position[1] - radius :
                        entry->floor_known ? fminf(entry->floor, position[1]) : position[1] - 6.f * radius;
    const float v[3] = {entry->speed[0], entry->speed[1] - .5f * downward * entry->sample_dt,
                        entry->speed[2]};
    const float elapsed = age > COAST_AFTER_MS ? (age - COAST_AFTER_MS) * .001f : 0.f;
    if (elapsed > 0.f)
        pal_motion_coast(position, v, elapsed, downward, floor, 8.f * radius, 10.f * radius);
    if (velocity) {
        const float dy = v[1] * elapsed - .5f * downward * elapsed * elapsed;
        if (speed * elapsed < 8.f * radius) {
            velocity[0] = v[0];
            velocity[2] = v[2];
        }
        if (position[1] > floor && fabsf(dy) < 10.f * radius)
            velocity[1] = v[1] - downward * elapsed;
    }
}

static unsigned cannon_last_owner(PalEnemyIdentity id)
{
    if (!pal_enemy_cannon_model(id.model)) return 0;
    for (unsigned i = 0; i < cannon_turn_count; ++i)
        if (cannon_turns[i].placement == id.placement && cannon_turns[i].model == id.model)
            return cannon_turns[i].last_owner;
    return 0;
}

static void record_cannon_owner(PalEnemyIdentity id, unsigned owner)
{
    if (!pal_enemy_cannon_model(id.model) || !owner || owner > PAL_LAST_GUEST) return;
    for (unsigned i = 0; i < cannon_turn_count; ++i) {
        if (cannon_turns[i].placement == id.placement && cannon_turns[i].model == id.model) {
            cannon_turns[i].last_owner = (uint8_t)owner;
            return;
        }
    }
    if (cannon_turn_count < MAX_ROWS)
        cannon_turns[cannon_turn_count++] = (CannonTurn){id.placement, id.model, (uint8_t)owner};
}

static unsigned cannon_rank(unsigned candidate, unsigned last_owner)
{
    /* Seats strictly after last_owner take priority (wrapping 8 -> 1); last_owner comes last. */
    return (candidate + PAL_LAST_GUEST - 1u - last_owner) % PAL_LAST_GUEST;
}

static bool cannon_yielding(const LocalAttack *attack, PalEnemyIdentity id)
{
    return attack && pal_enemy_cannon_model(id.model) &&
           attack->cannon_yield_until && frame_at < attack->cannon_yield_until;
}

static const PoseRow *fresh_peer(PalEnemyIdentity id, unsigned *source, uint32_t *sequence,
                                unsigned *clip)
{
    *source = 0;
    if (!multi) {
        if (frame_at - received_at > POSE_TTL_MS) return NULL;
        const PoseRow *row = find(&current, id);
        if (row) *source = role == HOST ? GUEST : HOST;
        if (row && clip) *clip = current.clips[row - current.rows];
        if (sequence) *sequence = current.header.sequence;
        return row;
    }
    const unsigned last_owner = cannon_last_owner(id);
    const PoseRow *best = NULL;
    for (unsigned i = 1; i <= PAL_LAST_GUEST; ++i) {
        const SeatPose *peer = &peers[i];
        if (i == seat || !peer->generation) continue;
        const PoseRow *row = frame_at - peer->received <= POSE_TTL_MS ? find(&peer->pose, id) : NULL;
        /* Don't hold a walking Dino until the generic timeout. Its stock cursor can
           continue the patrol once the short prediction window is exhausted. */
        if (row && id.model == PAL_ENEMY_DINO && peer->dino[row - peer->pose.rows].walking &&
            frame_at - peer->received > DINO_COAST_MS)
            row = NULL;
        const BouncerPose *held = row ? NULL : last_bouncer(peer, id);
        if (held) row = &held->row;
        if (!row) continue;
        if (best) {
            if (!attack_row(row)) continue;
            if (attack_row(best) &&
                (!last_owner || cannon_rank(i, last_owner) >= cannon_rank(*source, last_owner)))
                continue;
        }
        best = row;
        *source = i;
        if (clip) *clip = held ? held->clip : peer->pose.clips[row - peer->pose.rows];
        if (sequence) *sequence = held ? held->sequence : peer->pose.header.sequence;
        if (attack_row(row) && !last_owner) break;
    }
    return best;
}

static bool already_taken(PalEnemyIdentity id)
{
    for (unsigned i = 0; i < taken_count; ++i)
        if (taken[i].placement == id.placement && taken[i].model == id.model) return true;
    return false;
}

static bool waiting_for_seed(PalEnemyIdentity id)
{
    return !find(&published, id) && taken_count < MAX_ROWS && !already_taken(id);
}

static bool peer_keeps_owner(PalEnemyIdentity id, unsigned source, const PoseRow *peer,
                             bool local_attack, bool yield_cannon)
{
    if (attack_row(peer)) {
        if (yield_cannon) return true;
        if (!local_attack || !attack_row(find(&published, id))) return true;
        const unsigned last = cannon_last_owner(id);
        if (last) return cannon_rank(seat, last) > cannon_rank(source, last);
        return seat > source;
    }
    if (local_attack || yield_cannon) return false;
    /* Seat order breaks simultaneous claims, not a return to a live peer's room. */
    const bool lost_dino_patrol = id.model == PAL_ENEMY_DINO && frame_at - published_at > DINO_COAST_MS;
    return seat > source || (multi ? lost_dino_patrol || !find(&published, id) : waiting_for_seed(id));
}

unsigned pal_enemy_pose_authority(PalEnemyIdentity id)
{
    if (!physics || !active || id.room != route_room) return 0;
    unsigned source;
    const PoseRow *peer = fresh_peer(id, &source, NULL, NULL);
    const PoseRow *local = idle ? NULL : find(&published, id);
    const bool local_attack = attack_row(local) &&
                              !(pal_enemy_bouncer_model(id.model) && pal_enemy_bouncer_target_down());
    if (local && (multi || role == HOST || local_attack) &&
        (!peer || !peer_keeps_owner(id, source, peer, local_attack, false))) return seat;
    return source;
}

static LocalAttack *attack_slot(uint32_t actor, PalEnemyIdentity id)
{
    const unsigned ordinal = actor_ordinal(actor);
    if (!ordinal || ordinal >= ROOM_ACTORS) return NULL;
    LocalAttack *slot = &attacks[ordinal];
    if (slot->actor != actor || slot->placement != id.placement) {
        *slot = (LocalAttack){.actor = actor, .placement = id.placement};
        handoffs[ordinal] = (BouncerHandoff){0};
    }
    return slot;
}

static bool physical_matrix(const float m[16])
{
    return finite_matrix(m) && fabsf(m[12]) < 1e8f && fabsf(m[13]) < 1e8f && fabsf(m[14]) < 1e8f;
}

static unsigned stock_clip(uint32_t actor)
{
    uint16_t clip;
    memcpy(&clip, HLE_PTR(actor + STOCK_CLIP), sizeof clip);
    return clip < PAL_ENEMY_CLIP_UNKNOWN ? clip : PAL_ENEMY_CLIP_UNKNOWN;
}

static bool valid_shot(const PalEnemyShot *shot)
{
    if (!shot->serial || !pal_enemy_projectile_model(shot->model) || shot->age_ms >= SHOT_TTL_MS ||
        !isfinite(shot->speed) || shot->speed <= 0.f) return false;
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j)
            if (!isfinite(shot->vectors[i][j])) return false;
    return true;
}

static bool valid_mover(const PalEnemyBouncerSeed *mover)
{
    if (!pal_enemy_bouncer_model(mover->model) || mover->clip > 8 || mover->reserved ||
        !isfinite(mover->time) || mover->time < 0.f || mover->time > 1024.f) return false;
    if (mover->events_rail == PAL_BOUNCER_ANIMATION_ONLY) return true;
    if (mover->rail > 1 || mover->action > 8 || mover->previous_clip > 8 || mover->enabled > 1 ||
        mover->events_rail > PAL_BOUNCER_NO_PREVIOUS_EVENTS) return false;
    for (unsigned i = 0; i < sizeof mover->mover / sizeof mover->mover[0]; ++i)
        if (!isfinite(mover->mover[i]) || fabsf(mover->mover[i]) >= 1e7f) return false;
    return true;
}

static const PalEnemyBouncerSeed *find_mover(const Snapshot *pose, const PoseRow *row)
{
    for (unsigned i = 0; i < pose->mover_count; ++i)
        if (pose->movers[i].placement == row->placement && pose->movers[i].model == row->model)
            return &pose->movers[i];
    return NULL;
}

bool pal_enemy_shot_follows(uint32_t actor)
{
    if (!physics || idle || !active || !stock_room(route_level, route_room)) return false;
    PalEnemyIdentity id;
    if (!pal_enemy_authored_combat(actor, &id) || id.room != route_room ||
        !pal_enemy_projectile_model(id.model)) return false;
    if (cannon_target_down(id)) return true;
    LocalAttack *attack = attack_slot(actor, id);
    if (attack && attack->episode == ATTACK_YIELDED)
        return true;
    unsigned source;
    const PoseRow *peer = fresh_peer(id, &source, NULL, NULL);
    if (!peer) return false;
    const bool yield_cannon = cannon_yielding(attack, id);
    const bool local_attack = native_attack(actor, id) && (!attack || attack->episode != ATTACK_YIELDED) && !yield_cannon;
    return peer_keeps_owner(id, source, peer, local_attack, yield_cannon);
}

void pal_enemy_shot_publish(uint32_t actor, PalEnemyShot shot)
{
    if (!physics || idle || !active || !stock_room(route_level, route_room)) return;
    PalEnemyIdentity id;
    if (!pal_enemy_authored_combat(actor, &id) || id.room != route_room ||
        !pal_enemy_projectile_model(id.model) || cannon_target_down(id)) return;
    shot.model = id.model;
    shot.placement = id.placement;
    if (++shot_serial == 0) ++shot_serial;
    shot.serial = shot_serial;
    shot.age_ms = 0;
    if (!valid_shot(&shot)) return;
    if (shot_count == MAX_SHOTS) {
        memmove(shots, shots + 1, sizeof shots - sizeof shots[0]);
        --shot_count;
    }
    shots[shot_count++] = (LocalShot){shot, frame_at};
    if (pal_enemy_cannon_model(id.model)) {
        record_cannon_owner(id, seat);
        LocalAttack *attack = attack_slot(actor, id);
        if (attack) attack->cannon_yield_until = frame_at + CANNON_YIELD_MS;
    }
    send_pending = true;
    if (trace)
        fprintf(stderr, "coop enemy shot: fired seat=%u placement=0x%x serial=%u speed=%.3f\n",
                seat, id.placement, shot.serial, shot.speed);
}

static void reset_cannon_cooldown(uint32_t actor, uint64_t age_ms)
{
    const uint32_t model = read32(actor + MODEL_ROW);
    if (!model) return;
    float cooldown;
    memcpy(&cooldown, HLE_PTR(model + PLUNGER_COOLDOWN), sizeof cooldown);
    if (!isfinite(cooldown) || cooldown <= 0.f || cooldown > 60.f) return;
    /* Keep the stock fire cadence across target handoffs instead of firing immediately on takeover. */
    const float remaining = fmaxf(0.f, cooldown - age_ms * .001f);
    memcpy(HLE_PTR(actor + RESPAWN_TIMER), &remaining, sizeof remaining);
    uint16_t phase;
    memcpy(&phase, HLE_PTR(actor + ACTOR_PHASE), sizeof phase);
    if (phase == CANNON_RELEASE) {
        phase = CANNON_AIM;
        memcpy(HLE_PTR(actor + ACTOR_PHASE), &phase, sizeof phase);
    }
}

static void apply_shots(SeatPose *peer, const PalEnemyIdentity *id, uint32_t actor, unsigned source,
                        void (*launch)(uint32_t, const PalEnemyShot *))
{
    if (peer->pose.header.room != route_room || frame_at - peer->received >= SHOT_TTL_MS) return;
    for (unsigned j = 0; j < peer->pose.shot_count; ++j) {
        const PalEnemyShot *shot = &peer->pose.shots[j];
        const uint64_t age_ms = shot->age_ms + (frame_at - peer->received);
        if (shot->placement != id->placement || shot->model != id->model || age_ms >= SHOT_TTL_MS) continue;
        bool seen = false;
        for (unsigned k = 0; k < MAX_SHOTS; ++k)
            if (peer->played[k] == shot->serial) { seen = true; break; }
        if (seen) continue;
        peer->played[peer->next_played++ % MAX_SHOTS] = shot->serial;
        if (pal_enemy_cannon_model(id->model)) {
            record_cannon_owner(*id, source);
            if (pal_enemy_attack_phase(id->model, id->phase))
                reset_cannon_cooldown(actor, age_ms);
        }
        launch(actor, shot);
        if (trace)
            fprintf(stderr, "coop enemy shot: applied owner=%u placement=0x%x serial=%u speed=%.3f\n",
                    source, id->placement, shot->serial, shot->speed);
    }
}

void pal_enemy_shots_apply(uint32_t actor, void (*launch)(uint32_t, const PalEnemyShot *))
{
    if (!physics || idle || !active || !stock_room(route_level, route_room)) return;
    PalEnemyIdentity id;
    if (!pal_enemy_authored_combat(actor, &id) || id.room != route_room ||
        !pal_enemy_projectile_model(id.model) || !pose_phase(id.model, id.phase)) return;
    if (!multi) {
        apply_shots(&legacy_shots, &id, actor, role == HOST ? GUEST : HOST, launch);
        return;
    }
    for (unsigned i = 1; i <= PAL_LAST_GUEST; ++i)
        if (i != seat) apply_shots(&peers[i], &id, actor, i, launch);
}

static void publish(void)
{
    Snapshot snapshot = {0};
    if (++send_sequence == 0) ++send_sequence;
    snapshot.header = (PoseHeader){{'X', 'E', 'P', '1'}, route_visit, send_sequence,
                                   (uint16_t)route_level, (uint16_t)route_room, 0,
                                   physics ? ANIMATION_TRAILER | (arena_attempt_tag() << ARENA_ATTEMPT_SHIFT) : 0};
    uint32_t actor = idle ? 0 : live_enemies_head();
    for (unsigned n = 0; actor && n < MAX_LIVE_SCAN && snapshot.header.count < MAX_ROWS;
         ++n, actor = read32(actor + NEXT)) {
        PalEnemyIdentity id;
        if (!pal_enemy_authored_combat(actor, &id) || id.room != route_room || !pose_phase(id.model, id.phase))
            continue;
        const bool attacking = physics && native_attack(actor, id);
        if (attacking && cannon_target_down(id)) continue;
        if (physics) {
            unsigned source;
            LocalAttack *attack = attack_slot(actor, id);
            const bool yield_cannon = cannon_yielding(attack, id);
            if (attacking && ((attack && attack->episode == ATTACK_YIELDED) || yield_cannon)) continue;
            const PoseRow *peer = fresh_peer(id, &source, NULL, NULL);
            if (peer && peer_keeps_owner(id, source, peer, attacking, yield_cannon)) continue;
        }
        PoseRow *row = &snapshot.rows[snapshot.header.count];
        row->placement = id.placement;
        row->model = id.model;
        /* These classes need the stock sensor to distinguish attacking from patrol. */
        const bool sensor_attack = pal_enemy_bouncer_model(id.model) || id.model == PAL_ENEMY_GOO_DROPPER;
        row->phase = attacking && sensor_attack ? ATTACKING : id.phase;
        if (!pal_enemy_bouncer_model(id.model) || !pal_enemy_bouncer_native_matrix(actor, row->matrix))
            memcpy(row->matrix, HLE_PTR(actor), sizeof row->matrix);
        if (physics ? physical_matrix(row->matrix) : finite_matrix(row->matrix)) {
            snapshot.clips[snapshot.header.count++] = stock_clip(actor);
            if (physics && id.phase == ROAMING && pal_enemy_bouncer_model(id.model) &&
                snapshot.mover_count < MAX_MOVERS) {
                PalEnemyBouncerSeed seed = {.placement = id.placement, .model = id.model};
                pal_enemy_bouncer_capture(actor, &seed);
                if (valid_mover(&seed)) snapshot.movers[snapshot.mover_count++] = seed;
            }
        }
    }
    if (arena_attempt && role == HOST && !idle) {
        actor = retired_enemies_head();
        for (unsigned n = 0; actor && n < MAX_LIVE_SCAN && snapshot.header.count < MAX_ROWS;
             ++n, actor = read32(actor + NEXT)) {
            PalEnemyIdentity id;
            if (!pal_enemy_authored_combat(actor, &id) || id.phase > SPAWNING || !initial_arena_dog(actor, id)) continue;
            float timer;
            memcpy(&timer, HLE_PTR(actor + RESPAWN_TIMER), sizeof timer);
            if (!isfinite(timer) || fabsf(timer) > 120.f) continue;
            unsigned index = snapshot.header.count++;
            snapshot.rows[index] = (PoseRow){.placement = id.placement, .model = id.model, .phase = id.phase};
            /* A retired arena row carries a countdown in place of its affine transform. */
            snapshot.rows[index].matrix[15] = timer;
            snapshot.clips[index] = PAL_ENEMY_CLIP_UNKNOWN;
        }
    }
    unsigned retained = 0;
    if (physics) for (unsigned i = 0; i < shot_count; ++i) {
        const uint64_t age = frame_at - shots[i].at;
        if (age >= SHOT_TTL_MS) continue;
        shots[retained++] = shots[i];
        PalEnemyShot *row = &snapshot.shots[snapshot.shot_count++];
        *row = shots[i].shot;
        row->age_ms = (uint16_t)age;
    }
    shot_count = retained;
    if (snapshot.shot_count) snapshot.header.reserved |= SHOT_TRAILER;
    const uint16_t directory[] = {snapshot.mover_count, snapshot.shot_count};
    if (snapshot.mover_count) snapshot.header.reserved |= MOVER_TRAILER;

    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    size_t count = snapshot.header.count;
    bool written = pal_fwrite(&snapshot.header, sizeof snapshot.header, 1, file) == 1 &&
                   pal_fwrite(snapshot.rows, sizeof snapshot.rows[0], count, file) == count &&
                   (!physics || pal_fwrite(snapshot.clips, 1, count, file) == count) &&
                   (!snapshot.mover_count ||
                       (pal_fwrite(directory, sizeof directory, 1, file) == 1 &&
                        pal_fwrite(snapshot.movers, sizeof snapshot.movers[0], snapshot.mover_count, file) ==
                            snapshot.mover_count)) &&
                   pal_fwrite(snapshot.shots, sizeof snapshot.shots[0], snapshot.shot_count, file) ==
                       snapshot.shot_count;
    if (pal_fclose(file) != 0 || !written || !pal_replace_file(temporary, outgoing)) return;
    if (!physics) return;
    published = snapshot;
    published_at = frame_at;
    taken_count = 0;
    if (trace) for (unsigned i = 0; i < count; ++i) {
        const PoseRow *row = &snapshot.rows[i];
        if (spawn_row(&snapshot.header, row)) {
            fprintf(stderr, "coop enemy spawn: level=%u attempt=%u placement=0x%x phase=%u remaining=%.3f\n",
                    route_level, arena_attempt, row->placement, row->phase, row->matrix[15]);
            continue;
        }
        fprintf(stderr, "coop enemy physics: owner seat=%u level=%u room=%u placement=0x%x model=%u "
                "sequence=%u x=%.3f y=%.3f z=%.3f clip=%u phase=%u\n", seat, route_level, route_room, row->placement,
                row->model, send_sequence, row->matrix[12], row->matrix[13], row->matrix[14],
                snapshot.clips[i], row->phase);
    }
}

static bool read_snapshot(PalFile *file, Snapshot *packet, uint32_t prior)
{
    PoseHeader *header = &packet->header;
    bool valid = pal_fread(header, sizeof *header, 1, file) == 1 &&
                 memcmp(header->tag, "XEP1", 4) == 0 && header->visit == route_visit &&
                 header->level == route_level && header->room < 8 && header->count <= MAX_ROWS &&
                 header->sequence && (prior == 0 ||
                     (header->sequence != prior && header->sequence - prior < 0x80000000u)) &&
                 pal_fread(packet->rows, sizeof packet->rows[0], header->count, file) == header->count;
    memset(packet->clips, PAL_ENEMY_CLIP_UNKNOWN, sizeof packet->clips);
    if (valid && (header->reserved & ANIMATION_TRAILER)) {
        size_t clips = pal_fread(packet->clips, 1, header->count, file);
        if (clips == header->count && (header->reserved & MOVER_TRAILER)) {
            uint16_t directory[2];
            if (pal_fread(directory, sizeof directory, 1, file) == 1 && directory[0] &&
                directory[0] <= MAX_MOVERS && directory[0] <= header->count &&
                directory[1] <= MAX_SHOTS && !!directory[1] == !!(header->reserved & SHOT_TRAILER)) {
                PalEnemyBouncerSeed seed;
                PalEnemyShot shot;
                bool complete = true;
                for (unsigned i = 0; complete && i < directory[0]; ++i) {
                    complete = pal_fread(&seed, sizeof seed, 1, file) == 1;
                    if (complete && valid_mover(&seed))
                        packet->movers[packet->mover_count++] = seed;
                }
                for (unsigned i = 0; complete && i < directory[1]; ++i) {
                    complete = pal_fread(&shot, sizeof shot, 1, file) == 1;
                    if (complete && valid_shot(&shot)) packet->shots[packet->shot_count++] = shot;
                }
                if (!complete || pal_fgetc(file) != EOF) packet->mover_count = packet->shot_count = 0;
            }
        } else if (clips == header->count && (header->reserved & SHOT_TRAILER)) {
            PalEnemyShot shot;
            for (unsigned i = 0; i < MAX_SHOTS && pal_fread(&shot, sizeof shot, 1, file) == 1; ++i)
                if (valid_shot(&shot)) packet->shots[packet->shot_count++] = shot;
        }
    }
    pal_fclose(file);
    if (!valid) return false;

    /* A bad row does not spoil other enemies or prolong the older snapshot. */
    unsigned valid_rows = 0;
    for (unsigned i = 0; i < header->count; ++i) {
        const PoseRow *row = &packet->rows[i];
        if ((physics && spawn_row(header, row) && isfinite(row->matrix[15]) && fabsf(row->matrix[15]) <= 120.f) ||
            (pose_phase(row->model, row->phase) &&
             (physics ? physical_matrix(row->matrix) : finite_matrix(row->matrix)))) {
            packet->rows[valid_rows] = *row;
            packet->clips[valid_rows++] = packet->clips[i];
        }
    }
    header->count = (uint16_t)valid_rows;
    return true;
}

static void receive_legacy(void)
{
    uint64_t generation = 0;
    PalFile *file = multi ? pal_guest_inbox_open(seat_inbox, HOST, &generation) : pal_fopen(incoming, "rb");
    if (generation != legacy_generation) {
        legacy_generation = generation;
        clear_snapshots();
        legacy_shots = (SeatPose){0};
        last_sequence = 0;
    }
    if (!file) {
        if (physics && !pal_file_exists(incoming)) {
            clear_snapshots();
            last_sequence = 0;
        }
        return;
    }
    Snapshot packet = {0};
    if (!read_snapshot(file, &packet, last_sequence)) return;
    const PoseHeader *header = &packet.header;
    last_sequence = header->sequence;
    if (!physics && header->room != route_room) {
        clear_snapshots();
        return;
    }
    previous = current;
    if (frame_at - received_at > POSE_TTL_MS || header->room != current.header.room) previous.header.count = 0;
    current = packet;
    received_at = frame_at;
    legacy_shots.pose = packet;
    legacy_shots.received = frame_at;
}

static void remember_bouncers(SeatPose *peer, const Snapshot *packet)
{
    /* A short gap must not put a following Bouncer back on its independent native rail. */
    if (peer->bouncer_room != packet->header.room) {
        peer->bouncer_count = 0;
        peer->bouncer_room = packet->header.room;
    }
    unsigned retained = 0;
    for (unsigned i = 0; i < peer->bouncer_count; ++i) {
        BouncerPose entry = peer->bouncers[i];
        if (!bouncer_pose_recent(&entry)) continue;
        if (!entry.omitted) entry.omitted = frame_at; /* Not renewed unless this packet has the row. */
        peer->bouncers[retained++] = entry;
    }
    peer->bouncer_count = retained;

    for (unsigned i = 0; i < packet->header.count; ++i) {
        const PoseRow *row = &packet->rows[i];
        if (!pal_enemy_bouncer_model(row->model)) continue;
        unsigned j = 0;
        for (; j < peer->bouncer_count; ++j)
            if (peer->bouncers[j].row.placement == row->placement && peer->bouncers[j].row.model == row->model) break;
        if (j == MAX_ROWS) continue;
        BouncerPose next = {.row = *row, .received = frame_at, .sequence = packet->header.sequence,
                            .clip = packet->clips[i], .floor = row->matrix[13], .floor_known = packet->clips[i] == 4};
        const PalEnemyBouncerSeed *seed = find_mover(packet, row);
        if (seed) next.seed = *seed;
        if (j == peer->bouncer_count) {
            ++peer->bouncer_count;
        } else {
            const BouncerPose *old = &peer->bouncers[j];
            const uint64_t dt = frame_at - old->received;
            const uint32_t ticks = next.sequence - old->sequence - (next.sequence < old->sequence);
            if (!next.floor_known && old->floor_known && dt <= COAST_HISTORY_MS) {
                next.floor_known = true;
                next.floor = fminf(old->floor, row->matrix[13]);
            }
            if (bouncer_arc(row->phase) && row->phase == old->row.phase &&
                dt > 0 && dt <= COAST_HISTORY_MS && ticks > 0 && ticks <= COAST_HISTORY_MS / POLL_MS) {
                /* The inbox can coalesce packets; their travel still took at least this many ticks. */
                next.sample_dt = fmaxf(dt, ticks * POLL_MS) * .001f;
                pal_motion_velocity(next.speed, old->row.matrix + 12, row->matrix + 12, next.sample_dt);
                next.moving = true;
                next.airborne = bouncer_flight_clip(next.clip) &&
                                (bouncer_flight_clip(old->clip) || (old->clip == 4 && next.speed[1] > 0.f));
            }
        }
        peer->bouncers[j] = next;
    }
}

static void measure_dino_motion(SeatPose *peer, const Snapshot *packet)
{
    memset(peer->dino, 0, sizeof peer->dino);
    const uint64_t dt = frame_at - peer->received;
    const uint32_t seq = packet->header.sequence, prior = peer->pose.header.sequence;
    const uint32_t ticks = seq - prior - (seq < prior);
    if (!dt || dt > COAST_HISTORY_MS || !ticks || ticks > COAST_HISTORY_MS / POLL_MS ||
        packet->header.room != peer->pose.header.room) return;
    const float seconds = fmaxf(dt, ticks * POLL_MS) * .001f;
    for (unsigned i = 0; i < packet->header.count; ++i) {
        const PoseRow *row = &packet->rows[i];
        if (row->model != PAL_ENEMY_DINO || row->phase != PAL_DINO_PATROL) continue;
        const PalEnemyIdentity id = {.room = packet->header.room, .placement = row->placement, .model = row->model};
        const PoseRow *previous = find(&peer->pose, id);
        const unsigned clip = packet->clips[i];
        if (!previous || previous->phase != row->phase || clip == PAL_ENEMY_CLIP_UNKNOWN ||
            clip != peer->pose.clips[previous - peer->pose.rows]) continue;
        DinoMotion *motion = &peer->dino[i];
        const float turn = remainderf(pal_motion_yaw(row->matrix) - pal_motion_yaw(previous->matrix), 6.283185307f);
        if (fabsf(turn) <= DINO_TURN_LIMIT * seconds) motion->yaw_rate = turn / seconds;
        if (clip == PAL_DINO_WALK_CLIP && !pal_motion_within(previous->matrix + 12, row->matrix + 12, 1.f) &&
            pal_motion_within(previous->matrix + 12, row->matrix + 12, DINO_WALK_LIMIT * seconds)) {
            pal_motion_velocity(motion->velocity, previous->matrix + 12, row->matrix + 12, seconds);
            motion->walking = true;
        }
    }
}

static void coast_dino(const SeatPose *peer, const PoseRow *row, float matrix[16], float velocity[3])
{
    const DinoMotion *motion = &peer->dino[row - peer->pose.rows];
    const float age = (frame_at - peer->received) * .001f;
    if (motion->walking) {
        /* Use two actual packet poses, not the damped output, as the motion sample. */
        for (unsigned i = 0; i < 3; ++i) matrix[12 + i] += age * motion->velocity[i];
        if (velocity) memcpy(velocity, motion->velocity, sizeof motion->velocity);
    }
    /* A small turn lead compensates for the 20 Hz sample without predicting a reversal. */
    pal_motion_rotate_yaw(matrix, motion->yaw_rate * fminf(age + .02f, .067f));
}

static void receive(void)
{
    if (!multi || !physics) {
        receive_legacy();
        return;
    }
    for (unsigned i = 1; i <= PAL_LAST_GUEST; ++i) {
        if (i == seat) continue;
        SeatPose *peer = &peers[i];
        uint64_t generation;
        PalFile *file = pal_guest_inbox_open(seat_inbox, i, &generation);
        if (generation != peer->generation) {
            *peer = (SeatPose){.generation = generation};
        }
        if (!file) {
            peer->pose.header.count = 0;
            peer->pose.shot_count = 0;
            continue;
        }
        Snapshot packet = {0};
        if (!read_snapshot(file, &packet, peer->pose.header.sequence)) continue;
        remember_bouncers(peer, &packet);
        measure_dino_motion(peer, &packet);
        peer->pose = packet;
        peer->received = frame_at;
    }
}

void pal_enemy_pose_begin(uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms, bool inactive_locally)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        configured = false;
        active = false;
        idle = false;
        role = 0;
        seat = 0;
        route_visit = route_level = route_room = 0;
        last_sequence = send_sequence = 0;
        received_at = published_at = legacy_generation = 0;
        clear_snapshots();
        memset(&published, 0, sizeof published);
        memset(&legacy_shots, 0, sizeof legacy_shots);
        memset(peers, 0, sizeof peers);
        shot_count = taken_count = cannon_turn_count = 0;
        arena_attempt = arena_spawn_epoch = 0;
        memset(attacks, 0, sizeof attacks);
        memset(handoffs, 0, sizeof handoffs);
    }
    if (!configured) configure();
    send_pending = false;
    if (!role) return;
    frame_at = now_ms;
    if (!visit || level < 3 || level > 46 || room >= 8 || !stock_room(level, room)) {
        if (active) {
            active = false;
            if (!multi || !physics) clear_snapshots();
            published.header.count = taken_count = cannon_turn_count = 0;
            shot_count = 0;
            memset(attacks, 0, sizeof attacks);
            memset(handoffs, 0, sizeof handoffs);
            for (unsigned i = 1; i <= PAL_LAST_GUEST; ++i) peers[i].bouncer_count = 0;
            if (multi) pal_unlink_file(outgoing);
        }
        return;
    }
    if (!active || visit != route_visit || level != route_level || room != route_room) {
        bool new_route = visit != route_visit || level != route_level;
        if (new_route) {
            last_sequence = 0;
            legacy_shots = (SeatPose){0};
            arena_attempt = arena_spawn_epoch = 0;
        }
        if (!physics || new_route) clear_snapshots();
        else for (unsigned i = 1; i <= PAL_LAST_GUEST; ++i) peers[i].bouncer_count = 0;
        active = true;
        route_visit = visit;
        route_level = level;
        route_room = room;
        next_poll = now_ms;
        published.header.count = taken_count = cannon_turn_count = 0;
        shot_count = 0;
        memset(attacks, 0, sizeof attacks);
        memset(handoffs, 0, sizeof handoffs);
    }
    if (idle != inactive_locally) {
        idle = inactive_locally;
        next_poll = now_ms;
    }
    const uint32_t attempt = physics && pal_boss_level(level) && room == 0 ? pal_boss_active_attempt() : 0;
    if (attempt != arena_attempt) {
        arena_attempt = attempt;
        if (attempt && attempt != arena_spawn_epoch) {
            arena_spawn_epoch = attempt;
            memset(arena_dog_started, 0, sizeof arena_dog_started);
        }
        next_poll = now_ms;
    }
    if (now_ms < next_poll) return;
    next_poll = now_ms + POLL_MS;
    if (physics || role == GUEST) receive();
    arena_spawn_follow();
    send_pending = (physics || role == HOST) && (!idle || published.header.count || shot_count);
}

void pal_enemy_pose_end(void)
{
    if (send_pending && stock_room(route_level, route_room)) publish();
    send_pending = false;
}

void pal_enemy_pose_poll(uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms)
{
    pal_enemy_pose_begin(visit, level, room, now_ms, false);
    pal_enemy_pose_end();
}

bool pal_enemy_pose_replica_motion(uint32_t actor, float matrix[16], bool *follow,
                                  unsigned *clip, uint16_t *phase, float velocity[3])
{
    if (velocity) memset(velocity, 0, 3 * sizeof *velocity);
    if (!physics || idle || !active || !stock_room(route_level, route_room)) return false;
    PalEnemyIdentity id;
    if (!pal_enemy_authored_combat(actor, &id) || id.room != route_room) return false;
    LocalAttack *attack = attack_slot(actor, id);
    bool attacking = native_attack(actor, id);
    const bool target_down = attacking && cannon_target_down(id);
    if (attack) {
        if (target_down) attack->episode = ATTACK_YIELDED;
        else if (!attacking) attack->episode = ATTACK_NONE;
    }
    if (!pose_phase(id.model, id.phase)) return false;
    unsigned source;
    const PoseRow *peer = fresh_peer(id, &source, NULL, clip);
    if (attack && attack->episode == ATTACK_YIELDED && !attack_row(peer)) {
        if (pal_enemy_cannon_model(id.model)) {
            /* Don't project idle over the aim clip. A committed losing release may drain, but stays muted. */
            if (target_down || id.phase != CANNON_AIM || !player_detected(actor)) return false;
            attack->episode = ATTACK_NONE;
        } else if (id.model == PAL_ENEMY_GOO_DROPPER) {
            /* Rearm once the Dropper is passive on its firing path or the peer left,
               not when the winning peer merely reached the spline turnaround (phase 4). */
            if (!target_down && attacking && (!peer || peer->phase == DROPPER_ON_PATH))
                attack->episode = ATTACK_NONE;
        } else if (id.model == PAL_ENEMY_PLUNGER && rearm_plunger(actor)) {
            attack->episode = ATTACK_NONE;
            attacking = false;
        }
    }
    const bool yield_cannon = cannon_yielding(attack, id);
    const bool local_attack = attacking && !target_down && (!attack || attack->episode != ATTACK_YIELDED) && !yield_cannon;
    const bool use_peer = peer && peer_keeps_owner(id, source, peer, local_attack, yield_cannon);
    if (attack && attacking && !target_down) {
        /* A losing overlapping attack cannot take over halfway through after the winner ends. */
        if (use_peer && attack_row(peer))
            attack->episode = pal_enemy_bouncer_model(id.model) ? ATTACK_NONE : ATTACK_YIELDED;
        else if (!use_peer && attack->episode == ATTACK_NONE) {
            attack->episode = ATTACK_LOCAL;
            send_pending = true;
        }
    }
    if (!use_peer) return false;
    *follow = attack_row(peer) || multi || seat > source;
    if (!*follow) taken[taken_count++] = id;
    memcpy(matrix, peer->matrix, sizeof peer->matrix);
    if (attack && pal_enemy_bouncer_model(id.model)) {
        BouncerHandoff *handoff = &handoffs[attack - attacks];
        const BouncerPose *held = multi ? last_bouncer(&peers[source], id) : NULL;
        const PalEnemyBouncerSeed *seed = multi ? (held ? &held->seed : NULL) : find_mover(&current, peer);
        const uint64_t generation = multi ? peers[source].generation : legacy_generation;
        if (*follow && seed && seed->model == id.model && seed->events_rail != PAL_BOUNCER_ANIMATION_ONLY) {
            handoff->source = source;
            handoff->received = held ? held->received : received_at;
            handoff->generation = generation;
            handoff->mover = *seed;
            memcpy(handoff->matrix, held ? held->row.matrix : peer->matrix, sizeof handoff->matrix);
        } else if (!*follow || handoff->source != source || handoff->generation != generation) {
            *handoff = (BouncerHandoff){0};
        }
        /* A pose-only row from the same owner does not replace a usable rail cursor. */
    }
    if (multi && *follow) {
        const SeatPose *writer = &peers[source];
        const BouncerPose *entry = last_bouncer(writer, id);
        if (entry && entry->row.phase == peer->phase) coast_bouncer(actor, entry, matrix + 12, velocity);
        if (id.model == PAL_ENEMY_DINO) coast_dino(writer, peer, matrix, velocity);
    }
    if (phase) *phase = peer->phase;
    return true;
}

bool pal_enemy_pose_replica(uint32_t actor, float matrix[16], bool *follow, unsigned *clip, uint16_t *phase)
{
    return pal_enemy_pose_replica_motion(actor, matrix, follow, clip, phase, NULL);
}

unsigned pal_enemy_bouncer_clock(uint32_t actor, unsigned clip, PalEnemyBouncerClock *clock)
{
    *clock = (PalEnemyBouncerClock){0};
    PalEnemyIdentity id;
    if (!physics || idle || !active || !stock_room(route_level, route_room) ||
        !pal_enemy_authored_combat(actor, &id) || id.room != route_room ||
        id.phase != ROAMING || !pal_enemy_bouncer_model(id.model)) return 0;
    unsigned source, wanted;
    const PoseRow *peer = fresh_peer(id, &source, NULL, &wanted);
    if (!peer || !peer_keeps_owner(id, source, peer, native_attack(actor, id), false) ||
        (!multi && seat < source && !attack_row(peer))) return 0;
    const BouncerPose *held = multi ? last_bouncer(&peers[source], id) : NULL;
    const PalEnemyBouncerSeed *seed = multi ? (held ? &held->seed : NULL) : find_mover(&current, peer);
    clock->generation = multi ? peers[source].generation : legacy_generation;
    if (wanted == clip && seed && seed->model == id.model && seed->clip == clip) {
        clock->sequence = held ? held->sequence : current.header.sequence;
        clock->time = seed->time;
        clock->age = (frame_at - (held ? held->received : received_at)) * .001f;
        clock->frame = seed->frame;
    }
    return source;
}

bool pal_enemy_bouncer_takeover(uint32_t actor, PalEnemyBouncerSeed *seed, float matrix[16])
{
    if (!physics || idle || !active || !stock_room(route_level, route_room)) return false;
    PalEnemyIdentity id;
    if (!pal_enemy_authored_combat(actor, &id) || id.room != route_room ||
        id.phase != ROAMING || !pal_enemy_bouncer_model(id.model)) return false;
    LocalAttack *attack = attack_slot(actor, id);
    if (!attack) return false;
    BouncerHandoff *handoff = &handoffs[attack - attacks];
    if (!handoff->source) return false;
    unsigned source;
    const PoseRow *peer = fresh_peer(id, &source, NULL, NULL);
    if (peer && peer_keeps_owner(id, source, peer, native_attack(actor, id), false)) return false;
    const bool fresh = frame_at - handoff->received <= BOUNCER_SEED_TTL_MS;
    if (fresh) {
        *seed = handoff->mover;
        memcpy(matrix, handoff->matrix, sizeof handoff->matrix);
        send_pending = true;
        if (trace)
            fprintf(stderr, "coop enemy bouncer handoff: seat=%u source=%u placement=0x%x age=%llu rail=%u "
                    "target=%u previous=%u clip=%u phase=%u\n", seat, handoff->source, id.placement,
                    (unsigned long long)(frame_at - handoff->received), seed->rail, seed->target,
                    seed->previous, seed->clip, id.phase);
    }
    *handoff = (BouncerHandoff){0};
    return fresh;
}

void pal_enemy_pose_physical_trace(uint32_t actor, const float matrix[16])
{
    PalEnemyIdentity id;
    if (!trace || !pal_enemy_authored_combat(actor, &id)) return;
    unsigned source;
    uint32_t sequence = 0;
    unsigned desired = PAL_ENEMY_CLIP_UNKNOWN;
    fresh_peer(id, &source, &sequence, &desired);
    if (!source) return;
    fprintf(stderr, "coop enemy physics: applied owner=%u level=%u room=%u placement=0x%x model=%u "
            "sequence=%u x=%.3f y=%.3f z=%.3f clip=%u wanted=%u phase=%u\n", source, route_level, route_room,
            id.placement, id.model, sequence, matrix[12], matrix[13], matrix[14],
            stock_clip(actor), desired, id.phase);
}

#ifndef CITH_TARGET_PS2
static bool live(uint32_t target)
{
    uint32_t actor = HLE_MEM32(LIVE_ENEMIES);
    for (unsigned n = 0; actor && n < MAX_LIVE_SCAN; ++n, actor = HLE_MEM32(actor + NEXT))
        if (actor == target) return true;
    return false;
}
#endif

bool pal_enemy_pose_draw(void (*stock_draw)(void))
{
#ifndef CITH_TARGET_PS2
    if (!legacy_draw || role != GUEST || !active || !current.header.count || frame_at - received_at > POSE_TTL_MS ||
        !stock_room(route_level, route_room)) return false;

    uint32_t caller = HLE_MEM32(g_esp);
    if (caller != DRAW_NORMAL && caller != DRAW_SPECIAL && caller != DRAW_SPECIAL_ALT) return false;
    uint32_t model = HLE_ARG(0), actor = HLE_ARG(1);
    PalEnemyIdentity id;
    if (!actor || model != actor + ACTOR_MODEL || !pal_enemy_authored_combat(actor, &id) ||
        id.room != route_room || id.phase != ROAMING) return false;
    const PoseRow *row = find(&current, id);
    if (!row || !live(actor)) return false;

    uint32_t queue_index = HLE_MEM32(MODEL_QUEUE_COUNT);
    if (queue_index >= QUEUE_CAPACITY) return false;
    if (!matrices) matrices = xbox_HeapAlloc(QUEUE_CAPACITY * sizeof row->matrix, 16);
    if (!matrices) return false;

    float m[16];
    memcpy(m, row->matrix, sizeof m);
    const PoseRow *old = find(&previous, id);
    if (old && frame_at - received_at < POLL_MS) {
        float fraction = (float)(frame_at - received_at) / POLL_MS;
        for (unsigned i = 12; i <= 14; ++i)
            m[i] = old->matrix[i] * (1.0f - fraction) + m[i] * fraction;
    }

    // Stock queues may retain the argument pointer until the pass is consumed.
    uint32_t matrix = matrices + queue_index * sizeof m, arg = g_esp + 8;
    memcpy(HLE_PTR(matrix), m, sizeof m);
    HLE_MEM32(arg) = matrix;
    stock_draw();
    HLE_MEM32(arg) = actor;
    if (!showed_draw) {
        showed_draw = true;
        fprintf(stderr, "coop enemy pose: drew host level=%u room=%u placement=0x%x model=%u sequence=%u\n",
                route_level, route_room, id.placement, (unsigned)id.model, last_sequence);
    }
    return true;
#else
    (void)stock_draw;
    return false;
#endif
}
