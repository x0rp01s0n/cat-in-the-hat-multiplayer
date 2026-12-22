#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-enemy-stock.h"
#include "pal-enemy-pose.h"
#include "pal-boss.h"
#include "pal-motion.h"
#include "pal-platform-trace.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif

#include <math.h>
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
    MODEL_ADVANCE_CALLER = CITH_VA_0001B34A, ROAMER_CALLER = CITH_VA_0001B4AF, MOTION_CALLER = CITH_VA_0001B546, ACTION_CALLER = CITH_VA_0001B580,
    LEVEL = CITH_VA_00262F90, GAME_DT = CITH_VA_002C4EC8, STOCK_RATE_UNIT = CITH_VA_00214DAC,
#endif
    POSITION = 0x30, PREVIOUS = 0x40,
    MODEL_TYPE = 0x52, ID = 0x54, MOTION_FLAGS = 0x56, COLLISION_FLAGS = 0x5C, CAT_CONTACT = 0x10000,
    RADIUS = 0x70, PHASE = 0x1DC, PLACEMENT = 0x200, USE_STOCK_MOVER = 0x100,
    ORDINAL_LIMIT = 0x200, MODEL = 0x100, MODEL_RESOURCE = 0x104, CLIP = 0x108,
    CLIP_TABLE = 0xC, CLIP_COUNT = 0x10, KEYS = 0x18, KEY_COUNT = 0x24, KEY_SIZE = 0x14, KEY_TIME = 4,
    MODEL_BLEND_FLAGS = 0x110, MODEL_PENDING_CLIP = 0x130,
    MOVER_CONFIG = 0x1D0, MOVER = 0x1D4, ACTION = 0x1D8, PLAYER_SENSOR = 0x1DE,
    ROAMER_IDLE_TIMER = 0x1F0, CONFIG_IDLE_DELAY = 0x34,
    CLIP_TIME = 0x150, CLIP_FRACTION = 0x154,
    CLIP_DURATION = 0x158,
    CLIP_FRAME = 0x15C, CLIP_RATE = 0x168,
    MOVER_RAIL = 0x4, MOVER_NODE = 0x8, MOVER_RAILS = 0xC, MOVER_FLAGS = 0x1C,
    MOVER_SCALARS = 0x20, MOVER_EVENTS = 0x90, MOVING_BITS = 0x1EF,
    RAIL_COUNT = 0x4, RAIL_NODES = 0x18, RAIL_NEXT = 0x1C, NODE_SIZE = 0x14,
    NODE_FLAGS = 0xC, NODE_SECTORS = 0x10,
    REGULAR_CUTOFF_RADII = 20, LONG_CUTOFF_RADII = 200, BOUNCER_CATCH_UP_RADII = 2,
    DINO_CATCH_UP_RADII_PER_SECOND = 6, DINO_TURN_RADIANS_PER_SECOND = 7,
    MOVER_FORWARD = 1, MOVER_REVERSE = 2, MOVER_RUNNING = 4,
    MOVER_AIRBORNE = 8, MOVER_SPECIAL = 0x4000, RAIL_MODE = 2,
};

typedef struct {
    unsigned source;
    uint64_t generation;
    uint32_t track, sequence;
    float peer_time;
    bool wrap_seen, wrap_confirmed;
} Playback;

typedef struct {
    uint32_t actor, placement;
    uint16_t id, phase;
    float position[4], target[3], yaw, velocity[3];
    float native[16];
    Playback playback;
    bool recovering, followed;
} Projected;

typedef struct {
    uint32_t actor;
    uint16_t id, phase;
    bool follow;
    unsigned clip;
    float dt, matrix[16], velocity[3];
} Projection;

static Projected history[ORDINAL_LIMIT];
static Projection pending;
static uint32_t roamer_visual_actor;

#ifndef CITH_TARGET_PS2
HLE_ORIGINAL(CITH_EnemyApplyAction);
HLE_ORIGINAL(CITH_BouncerBeforeMove);
HLE_ORIGINAL(CITH_EnemyModelAdvance);
HLE_ORIGINAL(CITH_StockSplineMove);

void __real_sub_0001BFB0(void);
void CITH_SUB_00053200(void);
void CITH_SUB_00053220(void);
void CITH_SUB_00053320(void);
void CITH_SUB_000B5F10(void);
#endif

static uint16_t read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static void write16(uint32_t address, uint16_t value)
{
    memcpy(HLE_PTR(address), &value, sizeof value);
}

static bool bouncer_arc(unsigned phase)
{
    /* Phase 5 is the pose relay's label for the native phase-4 player-rail jump. */
    return phase == 4 || phase == 5;
}

static bool same_actor(const Projected *last, uint32_t actor, uint16_t id)
{
    return last->actor == actor && last->id == id && last->placement == read32(actor + PLACEMENT);
}

static float read_float(uint32_t address)
{
    float value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static uint32_t clip_resource(uint32_t actor, unsigned clip)
{
    const uint32_t resource = read32(actor + MODEL_RESOURCE);
    if (!resource || clip >= read16(resource + CLIP_COUNT)) return 0;
    const uint32_t table = read32(resource + CLIP_TABLE);
    return table ? read32(table + 4 * clip) : 0;
}

static bool seek_stock_clip(uint32_t actor, unsigned clip, const PalEnemyBouncerClock *sample)
{
    const uint32_t resource = clip_resource(actor, clip);
    const float duration = read_float(actor + CLIP_DURATION);
    if (!resource || !sample->sequence || !isfinite(sample->time) || sample->time < 0.f ||
        !(sample->time < duration) || sample->frame >= read16(resource + KEY_COUNT))
        return false;
    const uint32_t keys = read32(resource + KEYS);
    if (!keys) return false;
    const float start = read_float(keys + sample->frame * KEY_SIZE + KEY_TIME);
    const float end = sample->frame + 1 < read16(resource + KEY_COUNT) ?
                      read_float(keys + (sample->frame + 1) * KEY_SIZE + KEY_TIME) : duration;
    const float fraction = end > start ? fminf(1.f, fmaxf(0.f, (sample->time - start) / (end - start))) : 0.f;
    /* A received cut runs after stock advance; populate its render fraction this frame too. */
    memcpy(HLE_PTR(actor + CLIP_TIME), &sample->time, sizeof sample->time);
    memcpy(HLE_PTR(actor + CLIP_FRACTION), &fraction, sizeof fraction);
    write16(actor + CLIP_FRAME, sample->frame);
    write16(actor + CLIP_FRAME + 2, sample->frame);
    return true;
}

static Projected *bouncer_history(uint32_t actor)
{
    const uint16_t id = read16(actor + ID);
    const unsigned ordinal = id >> 4;
    if (!ordinal || ordinal >= ORDINAL_LIMIT || !bouncer_arc(read16(actor + PHASE))) return NULL;
    Projected *last = &history[ordinal];
    return same_actor(last, actor, id) && bouncer_arc(last->phase) &&
           !memcmp(HLE_PTR(actor + POSITION), last->position, sizeof last->position) ? last : NULL;
}

static float bouncer_playback_step(uint32_t actor, Projected *last, float step)
{
    Playback *play = &last->playback;
    const unsigned clip = read16(actor + CLIP);
    PalEnemyBouncerClock sample;
    const unsigned source = pal_enemy_bouncer_clock(actor, clip, &sample);
    const float clock = read_float(actor + CLIP_TIME);
    const float duration = read_float(actor + CLIP_DURATION);
#ifndef CITH_TARGET_PS2
    const float rate = read_float(actor + CLIP_RATE) * read_float(STOCK_RATE_UNIT);
#else
    const float rate = read_float(actor + CLIP_RATE) * 1000.0f;
#endif
    if (!source || !isfinite(step) || step <= 0.f || !isfinite(clock) || clock < 0.f ||
        !isfinite(duration) || duration <= 0.f || !isfinite(rate) || rate <= 0.f) {
        *play = (Playback){0};
        return step;
    }

    const uint32_t track = clip_resource(actor, clip);
    if (play->source != source || play->generation != sample.generation || play->track != track)
        *play = (Playback){.source = source, .generation = sample.generation, .track = track};

    const bool sampled = sample.sequence && isfinite(sample.time) && sample.time >= 0.f && sample.time < duration;
    if (sampled && sample.sequence != play->sequence) {
        /* A lone low cursor may be the tail of a clip the sender has already left. */
        if (play->sequence && sample.time < play->peer_time - .5f * duration) {
            play->wrap_seen = true;
            play->wrap_confirmed = false;
        } else if (play->wrap_seen && sample.time > play->peer_time) {
            play->wrap_seen = false;
            play->wrap_confirmed = true;
        }
        play->sequence = sample.sequence;
        play->peer_time = sample.time;
    }

    const float current = sample.time + sample.age * rate;
    if (sampled && current >= duration) play->wrap_confirmed = false;
    if (sampled && sample.age <= .12f && !play->wrap_seen) {
        const float target = fminf(duration, current) + (play->wrap_confirmed ? duration : 0.f);
        step *= fminf(2.f, fmaxf(.6f, 1.f + (target - clock) / (.12f * rate)));
    }
    const float edge = duration * (1.f - 1e-6f);
    if (clock + step * rate >= edge && sampled && play->wrap_confirmed && sample.age <= .12f &&
        seek_stock_clip(actor, clip, &sample)) {
        play->wrap_confirmed = false;
        return 0.f;
    }
    return fminf(step, fmaxf(0.f, (edge - clock) / rate));
}

#ifndef CITH_TARGET_PS2
HLE_EXPORT(CITH_EnemyModelAdvance)
{
    const uint32_t stack = g_esp;
    if (HLE_MEM32(stack) != MODEL_ADVANCE_CALLER || HLE_ARG(0) < MODEL) {
        HLE_CALL_ORIGINAL(CITH_EnemyModelAdvance);
        return;
    }
    const uint32_t actor = HLE_ARG(0) - MODEL;
    Projected *last = pal_enemy_bouncer_model(read16(actor + MODEL_TYPE)) ? bouncer_history(actor) : NULL;
    if (!last || !last->followed) {
        if (last) last->playback = (Playback){0};
        HLE_CALL_ORIGINAL(CITH_EnemyModelAdvance);
        return;
    }
    const uint32_t saved = HLE_ARG(1);
    const float step = bouncer_playback_step(actor, last, read_float(stack + 8));
    memcpy(HLE_PTR(stack + 8), &step, sizeof step);
    HLE_CALL_ORIGINAL(CITH_EnemyModelAdvance);
    HLE_MEM32(stack + 8) = saved;
}
#else
float pal_enemy_model_advance_dt(uint32_t actor, float dt)
{
    Projected *last = (actor && pal_enemy_bouncer_model(read16(actor + MODEL_TYPE))) ? bouncer_history(actor) : NULL;
    if (!last || !last->followed) {
        if (last) last->playback = (Playback){0};
        return dt;
    }
    return bouncer_playback_step(actor, last, dt);
}
#endif

bool pal_enemy_bouncer_native_matrix(uint32_t actor, float matrix[16])
{
    const Projected *last = bouncer_history(actor);
    if (!last || !last->recovering) return false;
    memcpy(matrix, last->native, sizeof last->native);
    return true;
}

static bool project_clip(uint32_t actor, unsigned clip, bool blend)
{
    const unsigned current = read16(actor + CLIP);
    if (clip == PAL_ENEMY_CLIP_UNKNOWN) return false;
    if (clip == current) return true;
    const uint32_t target = clip_resource(actor, clip), outgoing = clip_resource(actor, current);
    if (!target || !outgoing) return false;
    if (!blend && target == outgoing) {
        write16(actor + CLIP, clip);
        return true;
    }

    /* Commit via the stock model player, without touching AI, phase or contact state. */
#ifndef CITH_TARGET_PS2
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t stack = g_esp;
    g_esp -= 12;
    HLE_MEM32(g_esp) = CITH_VA_00053543;
    HLE_ARG(0) = actor + MODEL;
    HLE_ARG(1) = clip;
    if (blend) CITH_SUB_00053220();
    else CITH_SUB_00053200();
    g_esp = stack - 8;
    HLE_MEM32(g_esp) = CITH_VA_0005354F;
    HLE_ARG(0) = actor + MODEL;
    CITH_SUB_00053320();
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
#else
    pal_enemy_stock_set_clip(actor + MODEL, clip, blend);
#endif
    return true;
}

static bool project_bouncer_clip(uint32_t actor, unsigned clip)
{
    const unsigned current = read16(actor + CLIP);
    const bool new_track = clip != current && clip_resource(actor, clip) != clip_resource(actor, current);
    if (!project_clip(actor, clip, false)) return false;

    /* The owner picks the action; the follower uses the Bouncer's authored no-blend cuts. */
    write16(actor + MODEL_PENDING_CLIP, UINT16_MAX);
    write16(actor + MODEL_BLEND_FLAGS, read16(actor + MODEL_BLEND_FLAGS) & ~3u);
    if (new_track) {
        PalEnemyBouncerClock sample;
        if (pal_enemy_bouncer_clock(actor, clip, &sample)) seek_stock_clip(actor, clip, &sample);
    }
    return true;
}

static uint32_t bouncer_rail(uint32_t mover, unsigned id)
{
    uint32_t rail = read32(mover + MOVER_RAILS);
    for (unsigned i = 0; rail && i < 2; ++i, rail = read32(rail + RAIL_NEXT))
        if (*(const uint8_t *)HLE_PTR(rail) == id) return rail;
    return 0;
}

static uint32_t bouncer_node(uint32_t rail, unsigned index)
{
    if (!rail || index >= read32(rail + RAIL_COUNT)) return 0;
    const uint32_t nodes = read32(rail + RAIL_NODES);
    return nodes ? nodes + index * NODE_SIZE : 0;
}

static bool matching_bouncer_events(uint32_t mover, uint32_t first, uint32_t second)
{
    unsigned n = 0;
    const uint32_t sources[] = {first, second};
    for (unsigned from = 0; from < 2; ++from) {
        const uint32_t events = sources[from] ? read32(sources[from] + NODE_SECTORS) : 0;
        if (sources[from] && !events) return false;
        for (unsigned i = 0; events && i < 7; ++i) {
            const uint16_t word = read16(events + 2 * i);
            if (word == UINT16_MAX) break;
            if (word != read16(mover + MOVER_EVENTS + 2 * n++)) return false;
        }
    }
    return read16(mover + MOVER_EVENTS + 2 * n) == UINT16_MAX;
}

static bool capture_bouncer_rail(uint32_t actor, PalEnemyBouncerSeed *seed)
{
    const uint32_t mover = read32(actor + MOVER);
    if (!mover) return false;
    const uint32_t rail = read32(mover + MOVER_RAIL);
    if (!rail) return false;
    seed->rail = *(const uint8_t *)HLE_PTR(rail);
    seed->target = read16(mover);
    const uint32_t target = bouncer_node(rail, seed->target);
    if (!target || bouncer_rail(mover, seed->rail) != rail || target != read32(mover + MOVER_NODE))
        return false;
    seed->previous = read16(mover + 2);
    seed->flags = read32(mover + MOVER_FLAGS) & MOVING_BITS;
    const unsigned preferred = seed->rail ^ !!(seed->flags & 0x40);
    const uint32_t from = bouncer_node(bouncer_rail(mover, preferred), seed->previous);
    const uint32_t alternate = bouncer_node(bouncer_rail(mover, preferred ^ 1), seed->previous);
    /* A cross-rail target's previous index belongs to the old rail. Match the native
       combined queue so a later normal edge can also be restored unambiguously. */
    if (from && matching_bouncer_events(mover, from, target))
        seed->events_rail = preferred;
    else if (alternate && matching_bouncer_events(mover, alternate, target))
        seed->events_rail = preferred ^ 1;
    else if (matching_bouncer_events(mover, 0, target))
        seed->events_rail = PAL_BOUNCER_NO_PREVIOUS_EVENTS;
    else
        return false;
    seed->enabled = !!(read16(actor + MOTION_FLAGS) & USE_STOCK_MOVER);
    seed->action = read32(actor + ACTION);
    memcpy(seed->mover, HLE_PTR(mover + MOVER_SCALARS), sizeof seed->mover);
    return true;
}

void pal_enemy_bouncer_capture(uint32_t actor, PalEnemyBouncerSeed *seed)
{
    const PalEnemyBouncerSeed clip = {
        .placement = seed->placement, .model = seed->model, .events_rail = PAL_BOUNCER_ANIMATION_ONLY,
        .clip = read16(actor + CLIP), .previous_clip = read16(actor + CLIP + 2),
        .frame = read16(actor + CLIP_FRAME), .prior_frame = read16(actor + CLIP_FRAME + 2),
        .time = read_float(actor + CLIP_TIME),
    };
    *seed = clip;
    if (!capture_bouncer_rail(actor, seed)) *seed = clip;
}

static void reset_spline_target(uint32_t mover, uint32_t rail, unsigned target, uint32_t previous_events)
{
    /* Rebind local stock pointers and the visibility sectors for this segment. */
#ifndef CITH_TARGET_PS2
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= 24;
    HLE_MEM32(g_esp) = CITH_VA_0001D3E8;
    HLE_ARG(0) = mover;
    HLE_ARG(1) = rail;
    HLE_ARG(2) = target;
    write16(g_esp + 20, UINT16_MAX);
    HLE_ARG(3) = previous_events ? previous_events : g_esp + 20;
    CITH_SUB_000B5F10();
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
#else
    pal_enemy_stock_reset_spline_target(mover, rail, target, previous_events);
#endif
}

static bool bouncer_restore(uint32_t actor, const PalEnemyBouncerSeed *seed,
                            const float matrix[16], bool continuous)
{
    const uint32_t mover = read32(actor + MOVER);
    if (!mover || seed->events_rail == PAL_BOUNCER_ANIMATION_ONLY) return false;
    const uint32_t rail = bouncer_rail(mover, seed->rail);
    const uint32_t node = bouncer_node(rail, seed->target);
    if (!node || !read32(node + NODE_SECTORS)) return false;
    const bool has_previous_events = seed->events_rail != PAL_BOUNCER_NO_PREVIOUS_EVENTS;
    const uint32_t source_node = has_previous_events ?
                                 bouncer_node(bouncer_rail(mover, seed->events_rail), seed->previous) : 0;
    const uint32_t previous_events = source_node ? read32(source_node + NODE_SECTORS) : 0;
    if (has_previous_events ? !previous_events :
                             !(bouncer_node(rail, seed->previous) ||
                               bouncer_node(bouncer_rail(mover, seed->rail ^ 1), seed->previous))) return false;

    const uint32_t resource = read32(actor + MODEL_RESOURCE);
    const unsigned clips = resource ? read16(resource + CLIP_COUNT) : 0;
    const uint32_t table = clips ? read32(resource + CLIP_TABLE) : 0;
    const bool keep_playback = continuous && read16(actor + CLIP) == seed->clip;
    if (!table || seed->previous_clip >= clips || !read32(table + 4 * seed->previous_clip) ||
        !project_clip(actor, seed->clip, false)) return false;

    reset_spline_target(mover, rail, seed->target, previous_events);

    write16(mover + 2, seed->previous);
    write32(mover + MOVER_FLAGS,
            (read32(mover + MOVER_FLAGS) & ~MOVING_BITS) | (seed->flags & MOVING_BITS));
    memcpy(HLE_PTR(mover + MOVER_SCALARS), seed->mover, sizeof seed->mover);
    const uint16_t flags = read16(actor + MOTION_FLAGS) & ~USE_STOCK_MOVER;
    write16(actor + MOTION_FLAGS, flags | (seed->enabled ? USE_STOCK_MOVER : 0));
    write32(actor + ACTION, seed->action);
    if (!keep_playback) {
        write16(actor + CLIP + 2, seed->previous_clip);
        write16(actor + CLIP_FRAME, seed->frame);
        write16(actor + CLIP_FRAME + 2, seed->prior_frame);
        memcpy(HLE_PTR(actor + CLIP_TIME), &seed->time, sizeof seed->time);
    }
    memcpy(HLE_PTR(actor + PREVIOUS), matrix + 12, 4 * sizeof *matrix);
    memcpy(HLE_PTR(actor), matrix, 16 * sizeof *matrix);
    return true;
}

static void bouncer_prepare_before_move(uint32_t actor)
{
    if (!actor) return;
    /* Rescue bypasses stock death, so stock may still have detected a Down Cat. */
    if (pal_enemy_bouncer_model(read16(actor + MODEL_TYPE)) && pal_enemy_bouncer_target_down())
        write16(actor + PLAYER_SENSOR, 0);
    Projected *last = bouncer_history(actor);
    PalEnemyBouncerSeed seed;
    float matrix[16];
    if (pal_enemy_bouncer_takeover(actor, &seed, matrix) && bouncer_restore(actor, &seed, matrix, last != NULL)) {
        if (last) {
            memcpy(last->native, matrix, sizeof last->native);
            last->recovering = true;
        }
    } else if (last && last->recovering) {
        /* Run the real rail cursor from its own transform, not the corrected contact pose. */
        memcpy(HLE_PTR(actor), last->native, sizeof last->native);
        memcpy(HLE_PTR(actor + PREVIOUS), last->native + 12, sizeof last->position);
    } else if (!last && (read16(actor + ID) >> 4) < ORDINAL_LIMIT) {
        history[read16(actor + ID) >> 4].recovering = false;
    }
}

#ifndef CITH_TARGET_PS2
HLE_EXPORT(CITH_BouncerBeforeMove)
{
    const uint32_t actor = HLE_MEM32(g_esp) == ROAMER_CALLER ? HLE_ARG(0) : 0;
    bouncer_prepare_before_move(actor);
    HLE_CALL_ORIGINAL(CITH_BouncerBeforeMove);
}
#else
void pal_enemy_bouncer_before_move(uint32_t actor)
{
    bouncer_prepare_before_move(actor);
}
#endif

static void damp_yaw(float matrix[16], float previous, float weight)
{
    const float offset = remainderf(previous - pal_motion_yaw(matrix), 6.283185307f) * (1.f - weight);
    pal_motion_rotate_yaw(matrix, offset);
}
static bool near_enough(uint32_t actor, const float from[3], const float to[3], float radii)
{
    float radius;
    memcpy(&radius, HLE_PTR(actor + RADIUS), sizeof radius);
    return isfinite(radius) && radius > 0.f && pal_motion_within(from, to, radii * radius);
}

static float length3(const float v[3])
{
    return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

static void dino_resume_patrol(uint32_t actor, const Projected *last, bool keep_walking)
{
    const uint32_t mover = read32(actor + MOVER);
    if (!mover || last->phase != PAL_DINO_PATROL || !last->followed || length3(last->velocity) < 1.f) return;
    const uint32_t rail = read32(mover + MOVER_RAIL);
    const uint32_t flags = read32(mover + MOVER_FLAGS);
    if (!rail || rail != read32(mover + MOVER_RAILS) || read32(rail + RAIL_NEXT) ||
        (read16(rail + RAIL_MODE) & 3) || (flags & (MOVER_AIRBORNE | MOVER_SPECIAL))) return;
    const unsigned count = read32(rail + RAIL_COUNT);
    if (count < 2 || count > 256) return;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t node = bouncer_node(rail, i);
        if (!node || *(const uint8_t *)HLE_PTR(node + NODE_FLAGS)) return;
        const uint32_t sectors = read32(node + NODE_SECTORS);
        if (!sectors) return;
        unsigned word = 0;
        while (word < 4 && read16(sectors + 2 * word) != UINT16_MAX) ++word;
        if (word == 4) return;
    }

    /* On a plain patrol, install the local segment the visible Dino was traversing.
       Keep the physical XYZ unchanged, including at the native turnaround endpoints. */
    float best = read_float(actor + RADIUS), along = 0.f;
    unsigned segment = 0;
    for (unsigned i = 0; i + 1 < count; ++i) {
        float a[3], b[3], edge[3], offset[3], delta[3];
        memcpy(a, HLE_PTR(bouncer_node(rail, i)), sizeof a);
        memcpy(b, HLE_PTR(bouncer_node(rail, i + 1)), sizeof b);
        float edge_sq = 0.f, dot = 0.f, direction = 0.f;
        for (unsigned axis = 0; axis < 3; ++axis) {
            edge[axis] = b[axis] - a[axis];
            offset[axis] = last->position[axis] - a[axis];
            edge_sq += edge[axis] * edge[axis];
            dot += offset[axis] * edge[axis];
            direction += last->velocity[axis] * edge[axis];
        }
        if (!(edge_sq > 1.f)) continue;
        const float fraction = fminf(1.f, fmaxf(0.f, dot / edge_sq));
        for (unsigned axis = 0; axis < 3; ++axis) delta[axis] = offset[axis] - fraction * edge[axis];
        const float distance = length3(delta);
        if (distance < best) {
            best = distance;
            segment = i;
            along = direction / sqrtf(edge_sq);
        }
    }
    if (fabsf(along) < 1.f) return;
    const bool forward = along > 0.f;
    const unsigned source = segment + !forward;
    reset_spline_target(mover, rail, segment + forward, read32(bouncer_node(rail, source) + NODE_SECTORS));
    write16(mover + 2, source);
    write32(mover + MOVER_FLAGS, (flags & ~(MOVER_FORWARD | MOVER_REVERSE)) |
                                 (forward ? MOVER_FORWARD : MOVER_REVERSE) | MOVER_RUNNING);
    if (keep_walking && read16(actor + CLIP) == PAL_DINO_WALK_CLIP && read_float(actor + ROAMER_IDLE_TIMER) == 0.f) {
        /* Following copies don't roll stock's idle timer. Don't interrupt an in-progress walk with a new idle. */
        const uint32_t config = read32(actor + MOVER_CONFIG);
        const float delay = config ? read_float(config + CONFIG_IDLE_DELAY) : 0.f;
        if (isfinite(delay) && delay > 0.f)
            memcpy(HLE_PTR(actor + ROAMER_IDLE_TIMER), &delay, sizeof delay);
    }
}

static float bouncer_seek(uint32_t actor, Projected *last, float center[3],
                          const float path_velocity[3], float dt, float response)
{
    float radius;
    memcpy(&radius, HLE_PTR(actor + RADIUS), sizeof radius);
    dt = isfinite(dt) ? fminf(.065f, fmaxf(0.f, dt)) : 0.f;
    if (!dt || !isfinite(radius) || radius <= 0.f) {
        memcpy(center, last->position, 3 * sizeof *center);
        return 0.f;
    }
    const float speed = length3(path_velocity);
    float correction[3];
    for (unsigned i = 0; i < 3; ++i)
        correction[i] = (center[i] - last->position[i] - path_velocity[i] * dt) / response;
    /* The path tangent gives an ahead copy room to brake, rather than backtracking a lap. */
    const float max_correction = fmaxf(16.f * radius, speed);
    const float correction_length = length3(correction);
    const float scale = correction_length > max_correction ? max_correction / correction_length : 1.f;
    float wanted[3];
    for (unsigned i = 0; i < 3; ++i) wanted[i] = path_velocity[i] + correction[i] * scale;
    if (speed > 0.f) {
        const float along = (wanted[0] * path_velocity[0] + wanted[1] * path_velocity[1] +
                             wanted[2] * path_velocity[2]) / speed;
        if (along < 0.f)
            for (unsigned i = 0; i < 3; ++i) wanted[i] -= along / speed * path_velocity[i];
    }
    const float weight = pal_motion_weight(dt, .045f);
    pal_motion_blend_xyz(last->velocity, wanted, weight);
    const float movement = length3(last->velocity);
    const float limit = 60.f * radius;
    if (movement > limit)
        for (unsigned i = 0; i < 3; ++i) last->velocity[i] *= limit / movement;
    for (unsigned i = 0; i < 3; ++i) center[i] = last->position[i] + last->velocity[i] * dt;
    return pal_motion_weight(dt, response);
}

static void remember_pose(Projected *last, uint32_t actor, uint16_t id, uint16_t phase,
                          const float matrix[16], const float target[3])
{
    last->actor = actor;
    last->id = id;
    last->phase = phase;
    last->placement = read32(actor + PLACEMENT);
    last->yaw = pal_motion_yaw(matrix);
    memcpy(last->position, matrix + 12, sizeof last->position);
    memcpy(last->target, target, sizeof last->target);
}

static void project_bouncer_native(uint32_t actor, uint16_t id, uint16_t phase)
{
    Projected *last = &history[id >> 4];
    float native[16], dt;
    memcpy(native, HLE_PTR(actor), sizeof native);
#ifndef CITH_TARGET_PS2
    memcpy(&dt, HLE_PTR(GAME_DT), sizeof dt);
#else
    dt = pal_enemy_stock_dt();
#endif
    float velocity[3] = {0};
    const bool continuous = same_actor(last, actor, id) && bouncer_arc(last->phase);
    if (continuous && (last->recovering || !last->followed) && isfinite(dt) && dt > 0.f) {
        const float *from = last->recovering ? last->native + 12 : last->position;
        pal_motion_velocity(velocity, from, native + 12, dt);
    }
    if (continuous && (last->recovering || last->followed) &&
        near_enough(actor, last->position, native + 12, LONG_CUTOFF_RADII)) {
        /* Even without a usable seed, don't treat the switch to stock as one frame of velocity. */
        last->recovering = true;
        float projected[16];
        memcpy(projected, native, sizeof projected);
        damp_yaw(projected, last->yaw, bouncer_seek(actor, last, projected + 12, velocity, dt, .085f));
        memcpy(HLE_PTR(actor + PREVIOUS), last->position, sizeof last->position);
        if (pal_motion_within(projected + 12, native + 12, 1.f) &&
            fabsf(remainderf(pal_motion_yaw(projected) - pal_motion_yaw(native), 6.283185307f)) < .005f) {
            last->recovering = false;
            memcpy(projected, native, sizeof projected);
        }
        memcpy(HLE_PTR(actor), projected, sizeof projected);
        memcpy(last->native, native, sizeof native);
        remember_pose(last, actor, id, phase, projected, native + 12);
        pal_enemy_pose_physical_trace(actor, projected);
    } else {
        last->recovering = false;
        memcpy(last->velocity, velocity, sizeof velocity);
        remember_pose(last, actor, id, phase, native, native + 12);
    }
    last->followed = false;
}

static void project_pose(Projection *pose, bool stock_roamer)
{
    const uint32_t actor = pose->actor;
    const uint16_t id = pose->id;
    Projected *last = &history[id >> 4];
    float *center = pose->matrix + 12;
    const float target[3] = {center[0], center[1], center[2]};
    const unsigned model = read16(actor + MODEL_TYPE);
    const bool bouncer = !stock_roamer && pal_enemy_bouncer_model(model);
    const bool long_arc = bouncer && bouncer_arc(last->phase) && bouncer_arc(pose->phase);
    const bool plunger = !stock_roamer && model == PAL_ENEMY_PLUNGER;
    const bool dino = stock_roamer && model == PAL_ENEMY_DINO;
#ifndef CITH_TARGET_PS2
    const bool arena_dog = stock_roamer && pose->follow && model == 0 &&
                           pal_boss_level(HLE_MEM32(LEVEL));
#else
    const bool arena_dog = stock_roamer && pose->follow && model == 0 &&
                           pal_boss_level(pal_enemy_stock_level());
#endif
    const bool bounded = arena_dog || plunger || dino;
    if ((arena_dog || (dino && pose->follow)) && !same_actor(last, actor, id)) {
        /* Catch a new owner from the native pose already visible in this frame. */
        float local[16];
        memcpy(local, HLE_PTR(actor), sizeof local);
        memset(last->velocity, 0, sizeof last->velocity);
        remember_pose(last, actor, id, read16(actor + PHASE), local, local + 12);
    }
    const bool continuous = same_actor(last, actor, id) &&
                            (!bouncer || long_arc) &&
                            (!stock_roamer || !memcmp(HLE_PTR(actor + PREVIOUS), last->position, sizeof last->position)) &&
                            near_enough(actor, last->target, target,
                                        long_arc || arena_dog || dino ? LONG_CUTOFF_RADII : REGULAR_CUTOFF_RADII);
    if (long_arc && continuous && pose->follow) {
        const bool catch_up = !near_enough(actor, last->position, center, BOUNCER_CATCH_UP_RADII);
        damp_yaw(pose->matrix, last->yaw,
                 bouncer_seek(actor, last, center, pose->velocity, pose->dt, catch_up ? .085f : .065f));
    } else if (continuous && pose->follow && pose->dt >= 0.f && (bounded || pose->dt < .2f)) {
        /* Missing packets can hide part of a long jump without implying a relocation. */
        const float dt = bounded ? fminf(pose->dt, dino ? .0333333f : .05f) : pose->dt;
        float weight = pal_motion_weight(dt, .045f);
        float damped[3];
        memcpy(damped, last->position, sizeof damped);
        if (arena_dog || dino) {
            float radius, delta[3];
            memcpy(&radius, HLE_PTR(actor + RADIUS), sizeof radius);
            for (unsigned i = 0; i < 3; ++i) delta[i] = center[i] - damped[i];
            const float distance = length3(delta);
            const float cap = dino ? DINO_CATCH_UP_RADII_PER_SECOND : 22.f;
            if (isfinite(radius) && radius > 0.f && distance > 0.f) weight = fminf(weight, cap * radius * dt / distance);
        }
        pal_motion_blend_xyz(damped, center, weight);
        if (plunger) {
            /* A missed strike must not rewind the collider faster than a stock dive or retraction. */
            damped[1] = fmaxf(last->position[1] - 40000.f * dt, fminf(last->position[1] + 20000.f * dt, damped[1]));
        }
        memcpy(center, damped, sizeof damped);
        float turn_weight = weight;
        if (dino) {
            /* An old facing catches up independently, without a sudden half-turn on resume. */
            const float angle = fabsf(remainderf(pal_motion_yaw(pose->matrix) - last->yaw, 6.283185307f));
            turn_weight = pal_motion_weight(dt, .03f);
            if (angle > 0.f) turn_weight = fminf(turn_weight, DINO_TURN_RADIANS_PER_SECOND * dt / angle);
        }
        damp_yaw(pose->matrix, last->yaw, turn_weight);
    } else memset(last->velocity, 0, sizeof last->velocity);
    /* Never sweep from the overridden mover's unsynced location. */
    if (!continuous || !pose->follow)
        memcpy(HLE_PTR(actor + PREVIOUS), center, sizeof last->position);
    else if (!stock_roamer)
        memcpy(HLE_PTR(actor + PREVIOUS), last->position, sizeof last->position);
    memcpy(HLE_PTR(actor), pose->matrix, sizeof pose->matrix);
    if (stock_roamer && !dino)
        memcpy(HLE_PTR(actor + PHASE), &pose->phase, sizeof pose->phase);
    if (stock_roamer && project_clip(actor, pose->clip, true) && dino)
        roamer_visual_actor = actor;
    if (dino && continuous && pose->follow && last->phase == PAL_DINO_PATROL && pose->phase == PAL_DINO_PATROL) {
        if (length3(pose->velocity) > 0.f) memcpy(last->velocity, pose->velocity, sizeof last->velocity);
        else if (!pal_motion_within(last->target, target, 1.f))
            for (unsigned i = 0; i < 3; ++i) last->velocity[i] = target[i] - last->target[i];
    }
    if (bouncer && (!continuous || !pose->follow)) last->playback = (Playback){0};
    remember_pose(last, actor, id, pose->phase, pose->matrix, target);
    last->recovering = false;
    last->followed = (bouncer || dino) && pose->follow;
    pal_enemy_pose_physical_trace(actor, pose->matrix);
}

#ifndef CITH_TARGET_PS2
void __wrap_sub_0001BFB0(void)
{
    if (HLE_MEM32(g_esp) == ROAMER_CALLER) {
        const uint32_t actor = HLE_ARG(0);
        pending.actor = 0;
        roamer_visual_actor = 0;
        if (actor) {
            const uint16_t id = read16(actor + ID);
            const unsigned ordinal = id >> 4;
            if (ordinal && ordinal < ORDINAL_LIMIT) {
                const uint32_t timestep = HLE_ARG(1);
                const bool dino = read16(actor + MODEL_TYPE) == PAL_ENEMY_DINO;
                const unsigned phase = read16(actor + PHASE);
                Projected *last = &history[ordinal];
                const bool dino_handoff = dino && phase == PAL_DINO_PATROL && same_actor(last, actor, id) &&
                    !memcmp(HLE_PTR(actor + POSITION), last->position, sizeof last->position);
                const bool contact = dino && phase == PAL_DINO_PATROL && (HLE_MEM32(actor + COLLISION_FLAGS) & CAT_CONTACT);
                const bool local_contact = contact || (dino && phase == PAL_DINO_CONTACT);
                /* Let the original Dino consume a local hit or finish its own attack before arbitration. */
                if (dino_handoff && contact) dino_resume_patrol(actor, last, false);
                if (local_contact) __real_sub_0001BFB0();
                if ((read16(actor + MOTION_FLAGS) & USE_STOCK_MOVER) &&
                    pal_enemy_pose_replica_motion(actor, pending.matrix, &pending.follow, &pending.clip, &pending.phase,
                                                  dino ? pending.velocity : NULL)) {
                    /* The mover consumes this sample once, including a one-shot handoff seed. */
                    pending.actor = actor;
                    pending.id = id;
                    memcpy(&pending.dt, &timestep, sizeof pending.dt);
                    if (!local_contact) g_esp += 4;
                    return;
                }
                if (dino_handoff && !contact) dino_resume_patrol(actor, last, true);
                if (last->actor == actor) last->actor = 0;
                if (local_contact) return;
            }
        }
    }
    __real_sub_0001BFB0();
}

static void stock_spline_move(void)
{
    HLE_CALL_ORIGINAL(CITH_StockSplineMove);
}

HLE_EXPORT(CITH_StockSplineMove)
{
    if (pal_platform_move_spline(stock_spline_move)) return;
    if (HLE_MEM32(g_esp) != MOTION_CALLER || !pending.actor) {
        stock_spline_move();
        return;
    }

    const uint32_t actor = HLE_ARG(0);
    if (actor != pending.actor || read16(actor + ID) != pending.id) {
        pending.actor = 0;
        stock_spline_move();
        return;
    }
    project_pose(&pending, true);
    pending.actor = 0;
}

HLE_EXPORT(CITH_EnemyApplyAction)
{
    const uint32_t actor = HLE_MEM32(g_esp) == ACTION_CALLER ? HLE_ARG(0) : 0;
    if (actor && actor == roamer_visual_actor) {
        roamer_visual_actor = 0;
        return;
    }
    if (!actor || read16(actor + MODEL_TYPE) <= PAL_ENEMY_LAST_STANDARD) {
        HLE_CALL_ORIGINAL(CITH_EnemyApplyAction);
        return;
    }

    /* All specialized callbacks reach this tail after their native mover. */
    const uint16_t id = read16(actor + ID);
    const unsigned ordinal = id >> 4;
    if (!ordinal || ordinal >= ORDINAL_LIMIT) {
        HLE_CALL_ORIGINAL(CITH_EnemyApplyAction);
        return;
    }
    Projection pose = {.actor = actor, .id = id};
    const bool bouncer = pal_enemy_bouncer_model(read16(actor + MODEL_TYPE));
    if (pal_enemy_pose_replica_motion(actor, pose.matrix, &pose.follow, &pose.clip,
                                      &pose.phase, bouncer ? pose.velocity : NULL)) {
        if (!pose.follow || !(bouncer ? project_bouncer_clip(actor, pose.clip) : project_clip(actor, pose.clip, true)))
            HLE_CALL_ORIGINAL(CITH_EnemyApplyAction);
        memcpy(&pose.dt, HLE_PTR(GAME_DT), sizeof pose.dt);
        project_pose(&pose, false);
    } else {
        HLE_CALL_ORIGINAL(CITH_EnemyApplyAction);
        const uint16_t phase = read16(actor + PHASE);
        if (bouncer && bouncer_arc(phase)) {
            project_bouncer_native(actor, id, phase);
        } else if (history[ordinal].actor == actor) history[ordinal].actor = 0;
    }
    if (pal_enemy_projectile_model(read16(actor + MODEL_TYPE)))
        pal_enemy_shots_apply(actor, pal_enemy_projectile_replay);
}
#else
int pal_enemy_roamer_pre(uint32_t actor, float dt, PalEnemyRoamerState *st)
{
    pending.actor = 0;
    roamer_visual_actor = 0;
    if (st) memset(st, 0, sizeof *st);
    if (!actor) return PAL_ROAMER_RUN_STOCK;
    const uint16_t id = read16(actor + ID);
    const unsigned ordinal = id >> 4;
    if (!ordinal || ordinal >= ORDINAL_LIMIT) return PAL_ROAMER_RUN_STOCK;

    const bool dino = read16(actor + MODEL_TYPE) == PAL_ENEMY_DINO;
    const unsigned phase = read16(actor + PHASE);
    Projected *last = &history[ordinal];
    const bool dino_handoff = dino && phase == PAL_DINO_PATROL && same_actor(last, actor, id) &&
        !memcmp(HLE_PTR(actor + POSITION), last->position, sizeof last->position);
    const bool contact = dino && phase == PAL_DINO_PATROL && (read32(actor + COLLISION_FLAGS) & CAT_CONTACT);
    const bool local_contact = contact || (dino && phase == PAL_DINO_CONTACT);
    /* Let the original Dino consume a local hit or finish its own attack before arbitration. */
    if (dino_handoff && contact) dino_resume_patrol(actor, last, false);
    if (local_contact) {
        if (st) {
            st->actor = actor;
            st->id = id;
            st->ordinal = ordinal;
            st->dt = dt;
            st->dino = dino;
            st->active = true;
        }
        return PAL_ROAMER_RUN_LOCAL_CONTACT;
    }
    if ((read16(actor + MOTION_FLAGS) & USE_STOCK_MOVER) &&
        pal_enemy_pose_replica_motion(actor, pending.matrix, &pending.follow, &pending.clip, &pending.phase,
                                      dino ? pending.velocity : NULL)) {
        /* The mover consumes this sample once, including a one-shot handoff seed. */
        pending.actor = actor;
        pending.id = id;
        pending.dt = dt;
        return PAL_ROAMER_SKIP_STOCK;
    }
    if (dino_handoff && !contact) dino_resume_patrol(actor, last, true);
    if (last->actor == actor) last->actor = 0;
    return PAL_ROAMER_RUN_STOCK;
}

void pal_enemy_roamer_post_contact(const PalEnemyRoamerState *st)
{
    if (!st || !st->active) return;
    Projected *last = &history[st->ordinal];
    if ((read16(st->actor + MOTION_FLAGS) & USE_STOCK_MOVER) &&
        pal_enemy_pose_replica_motion(st->actor, pending.matrix, &pending.follow, &pending.clip, &pending.phase,
                                      st->dino ? pending.velocity : NULL)) {
        pending.actor = st->actor;
        pending.id = st->id;
        pending.dt = st->dt;
        return;
    }
    if (last->actor == st->actor) last->actor = 0;
}

bool pal_enemy_spline_move(uint32_t actor)
{
    if (!pending.actor) return false;
    if (actor != pending.actor || read16(actor + ID) != pending.id) {
        pending.actor = 0;
        return false;
    }
    project_pose(&pending, true);
    pending.actor = 0;
    return true;
}

bool pal_enemy_apply_action_pre(uint32_t actor, PalEnemyActionState *st)
{
    if (st) memset(st, 0, sizeof *st);
    if (actor && actor == roamer_visual_actor) {
        roamer_visual_actor = 0;
        return false;
    }
    if (!actor || read16(actor + MODEL_TYPE) <= PAL_ENEMY_LAST_STANDARD) return true;

    const uint16_t id = read16(actor + ID);
    const unsigned ordinal = id >> 4;
    if (!ordinal || ordinal >= ORDINAL_LIMIT) return true;

    PalEnemyActionState local = {.actor = actor, .id = id, .ordinal = ordinal,
                                 .bouncer = pal_enemy_bouncer_model(read16(actor + MODEL_TYPE)),
                                 .active = true};
    if (pal_enemy_pose_replica_motion(actor, local.matrix, &local.follow, &local.clip,
                                      &local.phase, local.bouncer ? local.velocity : NULL)) {
        local.has_replica = true;
        if (st) *st = local;
        return !local.follow ||
               !(local.bouncer ? project_bouncer_clip(actor, local.clip) : project_clip(actor, local.clip, true));
    }
    if (st) *st = local;
    return true;
}

void pal_enemy_apply_action_post(const PalEnemyActionState *st)
{
    if (!st || !st->active) return;
    const uint32_t actor = st->actor;
    if (st->has_replica) {
        Projection pose = {.actor = actor, .id = st->id, .follow = st->follow,
                           .clip = st->clip, .phase = st->phase, .dt = pal_enemy_stock_dt()};
        memcpy(pose.matrix, st->matrix, sizeof pose.matrix);
        memcpy(pose.velocity, st->velocity, sizeof pose.velocity);
        project_pose(&pose, false);
    } else {
        const uint16_t phase = read16(actor + PHASE);
        if (st->bouncer && bouncer_arc(phase)) {
            project_bouncer_native(actor, st->id, phase);
        } else if (history[st->ordinal].actor == actor) history[st->ordinal].actor = 0;
    }
    if (pal_enemy_projectile_model(read16(actor + MODEL_TYPE)))
        pal_enemy_shots_apply(actor, pal_enemy_projectile_replay);
}
#endif
