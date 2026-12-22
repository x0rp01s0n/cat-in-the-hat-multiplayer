#include "cith_va_map.h"
#include "pal-team.h"
#include "pal-bonus-sync.h"
#include "pal-boss.h"
#include "pal-damage-trace.h"
#include "pal-enemy-capture-stock.h"
#include "pal-key.h"
#include "pal-magic-sync.h"
#include "pal-pause.h"
#include "pal-player.h"
#include "hle.h"
#include "recomp_types_simd.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

HLE_ORIGINAL(CITH_CatApplyDamage);
HLE_ORIGINAL(CITH_CatSpendLife);
HLE_ORIGINAL(CITH_CatRequestAction);
HLE_ORIGINAL(CITH_LevelDoorStep);
HLE_ORIGINAL(CITH_RailTeleporterUse);

enum {
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90, NEXT_ROOM = CITH_VA_00262F24,
    VISIBILITY_REGION = CITH_VA_00262F00, ROOM_COLLISION = CITH_VA_002A0080, ROOM_STRIDE = 0x40,
    COLLISION_TRIANGLES = 0x34, COLLISION_VERTICES = 0x38, COLLISION_NORMALS = 0x3C,
    COLLISION_TRIANGLE_COUNT = 0x4C, TRIANGLE_SIZE = 0x14, TRIANGLE_NORMAL = 0xC, TRIANGLE_TAG = 0xE,
    PLAY_MODE = CITH_VA_00262BD8, ATTRACT_MODE = 3, EXIT_STATE = CITH_VA_002A0070,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84, DEATH_PENDING = CITH_VA_00262EE0,
    CAT_POSITION = CITH_VA_002DD5B0, CAT_PREVIOUS = CITH_VA_002DD5C0, CAT_MODEL = CITH_VA_002DD680,
    RAIL_CURSOR = CITH_VA_002DD750, RAIL_PATH = CITH_VA_002DD760, RAIL_POINT = CITH_VA_002DD780,
    RAIL_FRACTION = RAIL_CURSOR + 0x18, RAIL_ID = RAIL_CURSOR + 0x2C,
    RAIL_STEP_Y = RAIL_CURSOR + 0x20, RAIL_START_Y = RAIL_CURSOR + 0x24,
    PCM = CITH_VA_00291B5C, PCM_PATH_COUNT = 4, PCM_PATHS = 0x20,
    PATH_KIND = 2, PATH_POINTS = 4, POINT_SIZE = 16, FALL_RAIL = 0xff,
    FALL_LIMIT = CITH_VA_00216488,
    TRAVERSAL_AXIS = CITH_VA_00222680, TRAVERSAL_DRAW = CITH_VA_00262BEC,
    TRAVERSAL_CLIP_IN = 35, TRAVERSAL_CLIP_OUT = 37,
    CAT_MATRIX = CITH_VA_002DD580, FLOAT_MATRIX = CITH_VA_002DD520, FLOAT_MATRIX_WORK = CITH_VA_002C3B80,
    CAT_STATES = CITH_VA_002C3AA0, CAT_STATE_COUNT = 4, CAT_STATE_CURRENT = 0xC, TRAVERSAL_STATE = 5,
    CAT_MOVEMENT_FLAGS = CITH_VA_002C3BE4, CAT_ON_GROUND = 0x10000000,
    TELEPORT_ACTIVE = CITH_VA_002CD94C, LEVEL_DOOR_PROMPT = CITH_VA_00262F40, LEVEL_EXIT_NEARBY = CITH_VA_00262F4C,
    GAME_DT = CITH_VA_002C4EC8, LOCKED_INPUT = CITH_VA_00262E18,
    PAD_SLOT = CITH_VA_0024D854, PAD_B = CITH_VA_00267A07, PAD_X = CITH_VA_00267A08, PAD_Y = CITH_VA_00267A09,
    PAD_STRIDE = 0x16, PREVIOUS_PAD = 0x58,
    LIVES = CITH_VA_002DD898, HUD_LIVES = CITH_VA_002DD899, SAVED_LIVES = CITH_VA_002CE1CA,
    HP = CITH_VA_002DD89B, HUD_HP = CITH_VA_002DD89A, DAMAGE_TIMER = CITH_VA_002DD8A0, DAMAGE_PHASE = CITH_VA_002DD8A4,
    HIT_TIMER_STOCK = CITH_VA_00214EF0, STOCK_MARKER = CITH_VA_002CE274,
    STOCK_RESTART = 11, PREPARE_RESTART_RETURN = CITH_VA_0009D9E3,
    AREA_GATEWAY_QUEUE_RETURN = CITH_VA_000CC63A, AREA_GATEWAY_COMPLETE = CITH_VA_00058F00,
    FALL_ACTION_RETURN = CITH_VA_0007E323,
    DEATH_ACTION = 12, CLEAR_CONTACTS_RETURN = CITH_VA_0002D9FF,
    TUBE_RELOCATED_RETURN = CITH_VA_0004BC83,
};

static unsigned wipe_level, wipe_marker, wipe_room;
static uint32_t float_level, float_room;
static float float_height, hover_height;
static float lateral_x, lateral_z;
static bool floating;
/* Free flight past a rail end without change-over: straight on along the end's direction. */
enum { FREE_SNAP_RADIUS = 1500 };
static const float FREE_FLIGHT_LIMIT = 4000.f;
static bool free_flight;
static float free_x, free_z, free_origin_x, free_origin_z, free_axis_x, free_axis_z;

void __real_sub_0007E810(void);
void __real_sub_0002C520(void);
void __real_sub_0002D6D0(void);
void __real_sub_0002D9F0(void);
void __real_sub_00038FA0(void);
void __real_sub_00091830(void);
void __real_sub_00047F80(void);
void __real_sub_00042710(void);
void __real_sub_00058960(void);
void CITH_SUB_00016590(void);
void CITH_SUB_00058F00(void);
void CITH_SUB_00053220(void);
void CITH_SUB_00053320(void);
void CITH_SUB_00080780(void);
void CITH_SUB_00087310(void);
void CITH_SUB_00080D90(void);
void CITH_SUB_00080DE0(void);
void CITH_SUB_00080EB0(void);
void CITH_SUB_000C9E50(void);
void CITH_SUB_000CB980(void);
void CITH_SUB_000CBFA0(void);
void CITH_SUB_000CCBC0(void);

static float read_float(uint32_t address)
{
    float value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static uint32_t float_argument(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static void call_stock(void (*function)(void), uint32_t pc, uint32_t first, uint32_t second, uint32_t third)
{
    const uint32_t stack = g_esp;
    g_esp -= 20;
    HLE_MEM32(g_esp) = pc;
    HLE_MEM32(g_esp + 4) = first;
    HLE_MEM32(g_esp + 8) = second;
    HLE_MEM32(g_esp + 12) = third;
    HLE_MEM32(g_esp + 16) = 0;
    function();
    g_esp = stack;
}

static void set_cat_clip(uint32_t clip)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    call_stock(CITH_SUB_00053220, CITH_VA_00053543, CAT_MODEL, clip, 0);
    call_stock(CITH_SUB_00053320, CITH_VA_0005354F, CAT_MODEL, 0, 0);
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

static void release_float_pose(void)
{
    const unsigned clip = HLE_MEM32(CAT_MODEL + 8) & 0xFFFF;
    if (floating && clip >= TRAVERSAL_CLIP_IN && clip <= TRAVERSAL_CLIP_OUT) set_cat_clip(0);
    floating = false;
}

static int read8(uint32_t address)
{
    return *(const int8_t *)HLE_PTR(address);
}

static void write8(uint32_t address, unsigned value)
{
    *(uint8_t *)HLE_PTR(address) = (uint8_t)value;
}

void pal_team_stock_position(float position[3])
{
    memcpy(position, HLE_PTR(CAT_POSITION), 3 * sizeof(float));
}

unsigned pal_team_stock_lives(void)
{
    const int value = read8(LIVES);
    return value > 0 ? (unsigned)value : 0;
}

static bool gameplay(void)
{
    /* The arena's stock setup sets this flag before anyone has taken damage. */
    const bool boss = pal_boss_level(HLE_MEM32(CURRENT_LEVEL));
    return HLE_MEM32(PLAY_MODE) != ATTRACT_MODE && !HLE_MEM32(EXIT_STATE) &&
           !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING) &&
           (!HLE_MEM32(DEATH_PENDING) || (boss && HLE_MEM32(DAMAGE_PHASE) < 2));
}

static bool held(uint32_t caller)
{
    return HLE_MEM32(g_esp) == caller && gameplay() &&
           pal_team_hold_cat(HLE_MEM32(CURRENT_LEVEL), HLE_MEM32(CURRENT_ROOM));
}

static bool down_here(void)
{
    return pal_team_hold_cat(HLE_MEM32(CURRENT_LEVEL), HLE_MEM32(CURRENT_ROOM));
}

bool pal_team_stock_float_pose(void)
{
    return floating && gameplay() && !HLE_MEM32(LOCKED_INPUT) && !HLE_MEM32(TELEPORT_ACTIVE) && down_here();
}

static bool cat_inactive(void)
{
    return pal_bonus_spectating() || pal_pause_cat_frozen();
}

static bool inactive_at(uint32_t caller)
{
    return HLE_MEM32(g_esp) == caller && cat_inactive();
}

static bool go_down(void)
{
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    if (pal_team_hold_cat(level, room)) return true;
    if (!gameplay() || HLE_MEM32(DAMAGE_PHASE) >= 2) return false;
    float position[3];
    pal_team_stock_position(position);
    if (!pal_team_down(level, room, position)) return false;
    pal_bubble_stock_pop_carry();
    floating = false;
    lateral_x = lateral_z = 0.f;
    return true;
}

static bool has_cursor(void)
{
    return HLE_MEM32(RAIL_PATH) && HLE_MEM32(RAIL_CURSOR) && HLE_MEM32(RAIL_CURSOR + 4);
}

static float square(float x) { return x * x; }

static int traversal_axis(void) { return read8(TRAVERSAL_AXIS) ? 1 : -1; }

bool pal_team_stock_can_revive(void)
{
    /* Allow popping the rescue bubble anywhere in active gameplay (including over pits or
       off-rail). Revive rebinds to the nearest non-fall rail, clears stale fatal flags, and
       any subsequent abyss fall re-enters the rescue bubble instead of triggering native death. */
    return gameplay() && !HLE_MEM32(LOCKED_INPUT) && !HLE_MEM32(TELEPORT_ACTIVE);
}

static float fraction_xz(const float point[3], const float a[3], const float b[3], float length_sq)
{
    const float dot = (point[0] - a[0]) * (b[0] - a[0]) + (point[2] - a[2]) * (b[2] - a[2]);
    return fmaxf(0.f, fminf(1.f, dot / length_sq));
}

bool pal_team_stock_rail_progress(const float target[3], PalTeamRailProgress *out)
{
    if (!has_cursor() || !isfinite(target[0]) || !isfinite(target[1]) || !isfinite(target[2])) return false;
    const uint32_t path = HLE_MEM32(RAIL_PATH), base = path + PATH_POINTS;
    if (*(const uint8_t *)HLE_PTR(path + PATH_KIND) == FALL_RAIL) return false;
    const unsigned count = HLE_MEM32(path) & 0xFFFFu;
    const uint32_t first = HLE_MEM32(RAIL_CURSOR);
    if (first < base || (first - base) % POINT_SIZE || HLE_MEM32(RAIL_CURSOR + 4) != first + POINT_SIZE)
        return false;
    const unsigned current = (first - base) / POINT_SIZE;
    const float fraction = read_float(RAIL_FRACTION);
    if (current + 1 >= count || !(fraction >= 0.f && fraction <= 1.f)) return false;

    float walked = 0.f, local = 0.f, best = 0.f, best_error = INFINITY;
    for (unsigned i = 0; i + 1 < count; ++i) {
        float a[3], b[3];
        memcpy(a, HLE_PTR(base + i * POINT_SIZE), sizeof a);
        memcpy(b, HLE_PTR(base + (i + 1) * POINT_SIZE), sizeof b);
        const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
        const float xz = square(dx) + square(dz), length = sqrtf(xz + square(dy));
        if (!isfinite(length)) return false;
        if (i == current) local = walked + fraction * length;
        if (xz > 1.f) {
            const float t = fraction_xz(target, a, b, xz);
            const float lateral = square(target[0] - a[0] - t * dx) + square(target[2] - a[2] - t * dz);
            const float height = target[1] - a[1] - t * dy;
            /* A target above a different floor should use the camera bearing, not this rail. */
            const float error = lateral + square(height);
            if (lateral <= square(750.f) && height >= -500.f && height <= 1900.f && error < best_error) {
                best = walked + t * length;
                best_error = error;
            }
        }
        walked += length;
    }
    if (!isfinite(best_error)) return false;
    *out = (PalTeamRailProgress){HLE_MEM32(RAIL_ID), local, best, traversal_axis()};
    return true;
}

int pal_team_stock_rail_direction(const float target[3])
{
    PalTeamRailProgress progress;
    if (!pal_team_stock_rail_progress(target, &progress)) return 0;
    const float delta = progress.target - progress.local;
    if (fabsf(delta) < 400.f) return 0;
    return (delta > 0.f ? 1 : -1) * progress.input_sign;
}

static bool bind_crossed_rail(const float from[3], const float to[3])
{
    const uint32_t pcm = HLE_MEM32(PCM);
    if (!pcm) return false;
    const unsigned count = HLE_MEM32(pcm + PCM_PATH_COUNT);
    const unsigned current = HLE_MEM32(RAIL_ID);
    if (current >= count || HLE_MEM32(pcm + PCM_PATHS + current * 4) != HLE_MEM32(RAIL_PATH)) return false;

    unsigned best = count, node = 0;
    float fraction = 0.f, best_time = 1.f;
    /* Clock's stacked author rails pass 4361 units apart in XZ. Require a real height crossing too. */
    const float radius_sq = square(4500.f);
    float best_distance = radius_sq;
    for (unsigned i = 0; i < count; ++i) {
        if (i == current) continue;
        const uint32_t path = HLE_MEM32(pcm + PCM_PATHS + i * 4);
        if (!path || *(const uint8_t *)HLE_PTR(path + PATH_KIND) == FALL_RAIL) continue;
        const unsigned points = HLE_MEM32(path) & 0xffffu;
        for (unsigned j = 0; j + 1 < points; ++j) {
            float a[3], b[3];
            memcpy(a, HLE_PTR(path + PATH_POINTS + j * POINT_SIZE), sizeof a);
            memcpy(b, HLE_PTR(path + PATH_POINTS + (j + 1) * POINT_SIZE), sizeof b);
            const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
            const float length_sq = dx * dx + dz * dz;
            if (!(length_sq > 1.f)) continue; /* A vertical segment cannot guide the Cat sideways. */
            const float at_start = fraction_xz(from, a, b, length_sq);
            const float at_end = fraction_xz(to, a, b, length_sq);
            const float before = from[1] - (a[1] + dy * at_start);
            const float after = to[1] - (a[1] + dy * at_end);
            if (!((before < -0.01f && after >= 0.f) || (before > 0.01f && after <= 0.f))) continue;
            const float time = before / (before - after);
            const float x = from[0] + (to[0] - from[0]) * time;
            const float z = from[2] + (to[2] - from[2]) * time;
            const float contact = fraction_xz((float[3]){x, 0.f, z}, a, b, length_sq);
            const float distance = square(x - a[0] - dx * contact) + square(z - a[2] - dz * contact);
            if (!(distance <= radius_sq) || time > best_time || (time == best_time && distance >= best_distance)) continue;
            best = i;
            node = j;
            fraction = contact;
            best_time = time;
            best_distance = distance;
        }
    }
    if (best == count) return false;

    call_stock(CITH_SUB_000CBFA0, CITH_VA_000CB64F, RAIL_CURSOR, best, node);
    HLE_MEM32(RAIL_FRACTION) = float_argument(fraction);
    HLE_MEM32(RAIL_STEP_Y) = 0;
    HLE_MEM32(RAIL_START_Y) = float_argument(to[1]);
    return true;
}

/* Free flight snap: the nearest authored rail within reach in XZ catches a Cat flying past a
   rail end. A rail end is skipped while flying away from it (that is the end just left). */
static bool snap_free_rail(const float at[3], float motion_x, float motion_z)
{
    const uint32_t pcm = HLE_MEM32(PCM);
    if (!pcm) return false;
    const unsigned count = HLE_MEM32(pcm + PCM_PATH_COUNT);
    unsigned best = count, node = 0;
    float fraction = 0.f, best_distance = square(FREE_SNAP_RADIUS);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t path = HLE_MEM32(pcm + PCM_PATHS + i * 4);
        if (!path || *(const uint8_t *)HLE_PTR(path + PATH_KIND) == FALL_RAIL) continue;
        const unsigned points = HLE_MEM32(path) & 0xffffu;
        for (unsigned j = 0; j + 1 < points; ++j) {
            float a[3], b[3];
            memcpy(a, HLE_PTR(path + PATH_POINTS + j * POINT_SIZE), sizeof a);
            memcpy(b, HLE_PTR(path + PATH_POINTS + (j + 1) * POINT_SIZE), sizeof b);
            const float dx = b[0] - a[0], dz = b[2] - a[2];
            const float length_sq = dx * dx + dz * dz;
            if (!(length_sq > 1.f)) continue;
            const float t = fraction_xz(at, a, b, length_sq);
            const float distance = square(at[0] - a[0] - dx * t) + square(at[2] - a[2] - dz * t);
            if (!(distance < best_distance)) continue;
            if ((j == 0 && t <= 0.0001f && -(dx * motion_x + dz * motion_z) > 0.f) ||
                (j + 2 == points && t >= 0.9999f && dx * motion_x + dz * motion_z > 0.f)) continue;
            best = i;
            node = j;
            fraction = t;
            best_distance = distance;
        }
    }
    if (best == count) return false;
    call_stock(CITH_SUB_000CBFA0, CITH_VA_000CB64F, RAIL_CURSOR, best, node);
    HLE_MEM32(RAIL_FRACTION) = float_argument(fraction);
    HLE_MEM32(RAIL_STEP_Y) = 0;
    HLE_MEM32(RAIL_START_Y) = float_argument(at[1]);
    return true;
}

/* After a rail advance: at a rail end without an authored change-over, return the rail's
   direction there (in increasing node order) so the Cat can fly on freely instead of stopping. */
static bool rail_end_axis(float distance, float axis[2])
{
    const uint32_t path = HLE_MEM32(RAIL_PATH);
    const unsigned points = path ? HLE_MEM32(path) & 0xffffu : 0;
    const unsigned node = HLE_MEM32(RAIL_CURSOR + 0x14) & 0xffffu;
    const float fraction = read_float(RAIL_FRACTION);
    const bool forward = distance > 0.f;
    if (points < 2 || !(forward ? node + 2 >= points && fraction >= 0.999f : node == 0 && fraction <= 0.001f))
        return false;
    const unsigned first = forward ? points - 2 : 0;
    float a[3], b[3];
    memcpy(a, HLE_PTR(path + PATH_POINTS + first * POINT_SIZE), sizeof a);
    memcpy(b, HLE_PTR(path + PATH_POINTS + (first + 1) * POINT_SIZE), sizeof b);
    const float ax = b[0] - a[0], az = b[2] - a[2], length = sqrtf(ax * ax + az * az);
    if (!(length > 1.f)) return false;
    axis[0] = ax / length;
    axis[1] = az / length;
    return true;
}

static bool bind_nearest_rail(const float position[3])
{
    const uint32_t pcm = HLE_MEM32(PCM);
    if (!pcm || !isfinite(position[0]) || !isfinite(position[1]) || !isfinite(position[2])) return false;
    const unsigned count = HLE_MEM32(pcm + PCM_PATH_COUNT);
    if (!count) return false;

    unsigned best = count, node = 0;
    float best_fraction = 0.f, best_score = INFINITY;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t path = HLE_MEM32(pcm + PCM_PATHS + i * 4);
        if (!path || *(const uint8_t *)HLE_PTR(path + PATH_KIND) == FALL_RAIL) continue;
        const unsigned points = HLE_MEM32(path) & 0xffffu;
        for (unsigned j = 0; j + 1 < points; ++j) {
            float a[3], b[3];
            memcpy(a, HLE_PTR(path + PATH_POINTS + j * POINT_SIZE), sizeof a);
            memcpy(b, HLE_PTR(path + PATH_POINTS + (j + 1) * POINT_SIZE), sizeof b);
            const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
            const float length_sq = dx * dx + dz * dz;
            if (!(length_sq > 1.f)) continue;
            const float t = fraction_xz(position, a, b, length_sq);
            const float score = square(position[0] - (a[0] + dx * t)) +
                                square(position[1] - (a[1] + dy * t)) +
                                square(position[2] - (a[2] + dz * t));
            if (score < best_score) {
                best = i;
                node = j;
                best_fraction = t;
                best_score = score;
            }
        }
    }
    if (best == count) return false;
    call_stock(CITH_SUB_000CBFA0, CITH_VA_000CB64F, RAIL_CURSOR, best, node);
    HLE_MEM32(RAIL_FRACTION) = float_argument(best_fraction);
    HLE_MEM32(RAIL_STEP_Y) = 0;
    HLE_MEM32(RAIL_START_Y) = float_argument(position[1]);
    return true;
}

static uint16_t read_u16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static float dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void cross3(float out[3], const float a[3], const float b[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static bool sweep_visibility(uint32_t room, const float from[3], const float to[3], bool along_rail)
{
    const float delta[] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    if (!delta[0] && !delta[1] && !delta[2]) return false;
    const uint32_t mesh = HLE_MEM32(ROOM_COLLISION + room * ROOM_STRIDE);
    if (!mesh) return false;
    const uint32_t triangles = HLE_MEM32(mesh + COLLISION_TRIANGLES);
    const uint32_t vertices = HLE_MEM32(mesh + COLLISION_VERTICES);
    const uint32_t normals = HLE_MEM32(mesh + COLLISION_NORMALS);
    if (!triangles || !vertices || !normals) return false;
    const unsigned count = read_u16(mesh + COLLISION_TRIANGLE_COUNT);
    float last = -1.f;
    unsigned region = HLE_MEM32(VISIBILITY_REGION);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t tri = triangles + i * TRIANGLE_SIZE;
        const unsigned tag = read_u16(tri + TRIANGLE_TAG);
        /* Stock tags above 255 are gameplay triggers, not visibility regions. */
        if (tag > 255) continue;
        float n[3];
        memcpy(n, HLE_PTR(normals + read_u16(tri + TRIANGLE_NORMAL) * POINT_SIZE), sizeof n);
        if (dot3(delta, n) >= 0.f || (along_rail && fabsf(n[1]) > 0.1f)) continue;

        float a[3], b[3], c[3];
        memcpy(a, HLE_PTR(vertices + read_u16(tri) * POINT_SIZE), sizeof a);
        memcpy(b, HLE_PTR(vertices + read_u16(tri + 2) * POINT_SIZE), sizeof b);
        memcpy(c, HLE_PTR(vertices + read_u16(tri + 4) * POINT_SIZE), sizeof c);
        for (unsigned axis = 0; axis < 3; ++axis) {
            b[axis] -= a[axis];
            c[axis] -= a[axis];
            a[axis] = from[axis] - a[axis];
        }
        float p[3], q[3];
        cross3(p, delta, c);
        const float det = dot3(b, p);
        if (fabsf(det) < 1.f) continue;
        const float u = dot3(a, p) / det;
        if (!(u >= 0.f && u <= 1.f)) continue;
        cross3(q, a, b);
        const float v = dot3(delta, q) / det;
        if (!(v >= 0.f && u + v <= 1.f)) continue;
        const float t = dot3(c, q) / det;
        if (!(t > last && t >= 0.f && t <= 1.f)) continue;
        last = t;
        region = tag;
    }
    if (last < 0.f) return false;
    HLE_MEM32(VISIBILITY_REGION) = region;
    return true;
}

static void float_cat(void)
{
    if (HLE_MEM32(LOCKED_INPUT) || HLE_MEM32(TELEPORT_ACTIVE)) {
        release_float_pose();
        return;
    }
    const float dt = read_float(GAME_DT);
    if (!(dt > 0.f && dt < 1.f)) return;
    const float step = fminf(dt, 0.05f);
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    if (float_level != level || float_room != room) floating = false;
    const bool continuing = floating;
    if (!floating && HLE_MEM32(TRAVERSAL_DRAW)) {
        /* Leaving a traversal bubble must not leave the original shell over the rescue one. */
        call_stock(CITH_SUB_00080D90, CITH_VA_000461CE, 0, 0, 0);
        call_stock(CITH_SUB_000C9E50, CITH_VA_000461D3, 0, 0, 0);
    }
    const bool rail_ready = has_cursor();
    g_esp -= 16;
    const uint32_t scratch = g_esp;
    HLE_MEM32(scratch) = HLE_MEM32(scratch + 4) = 0;
    float rail[4], position[3], delta_y = 0.f;
    bool steered_y = false, switched_rail = false, snapped = false, enter_free = false;
    float end_axis[2] = {0.f, 0.f};
    if (!floating) free_flight = false;
    if (rail_ready) {
        pal_team_stock_position(position);
        call_stock(CITH_SUB_00087310, CITH_VA_00087563, scratch, scratch + 4, 0);
        const float horizontal = read_float(scratch) * traversal_axis();
        const float vertical = read_float(scratch + 4);
        steered_y = isfinite(vertical) && vertical != 0.f;
        delta_y = steered_y ? vertical * step * 8000.f :
                  fminf(step * 1400.f, floating ? hover_height - float_height : 450.f);
        const float distance = isfinite(horizontal) ? horizontal * step * 14000.f : 0.f;
        if (free_flight) {
            /* Past a rail end there is no wall: fly straight on until a rail comes within reach. */
            float nx = free_x + free_axis_x * distance;
            float nz = free_z + free_axis_z * distance;
            const float dx = nx - free_origin_x, dz = nz - free_origin_z;
            const float dist2 = square(dx) + square(dz);
            if (dist2 > square(FREE_FLIGHT_LIMIT)) {
                const float scale = FREE_FLIGHT_LIMIT / sqrtf(dist2);
                nx = free_origin_x + dx * scale;
                nz = free_origin_z + dz * scale;
            }
            free_x = nx;
            free_z = nz;
            const float sign = distance > 0.f ? 1.f : -1.f;
            snapped = distance && snap_free_rail((float[3]){free_x, position[1], free_z},
                                                 free_axis_x * sign, free_axis_z * sign);
        } else if (isfinite(horizontal) && horizontal) {
            const uint32_t path = HLE_MEM32(RAIL_PATH);
            HLE_MEM32(RAIL_START_Y) = float_argument(position[1]);
            HLE_MEM32(RAIL_STEP_Y) = float_argument(delta_y);
            /* Mode zero includes the authored room gateway; doors use a separate scan. */
            call_stock(CITH_SUB_000CCBC0, CITH_VA_0002DBCB, RAIL_CURSOR, float_argument(horizontal * step * 14000.f), 0);
            if (HLE_MEM32(EXIT_STATE) || HLE_MEM32(LOCKED_INPUT)) {
                release_float_pose();
                goto restore;
            }
            switched_rail = HLE_MEM32(RAIL_PATH) != path;
            enter_free = !switched_rail && rail_end_axis(distance, end_axis);
        }
        call_stock(CITH_SUB_000CB980, CITH_VA_0002DBDC, RAIL_CURSOR, scratch, 0);
        memcpy(rail, HLE_PTR(scratch), sizeof rail);
    }
    if (!rail_ready || !isfinite(rail[0]) || !isfinite(rail[1]) || !isfinite(rail[2])) goto restore;

    if (!floating) {
        /* Idle has no traversal transition. Seed the stock stomp-to-float clip. */
        set_cat_clip(TRAVERSAL_CLIP_IN);
        float_level = level;
        float_room = room;
        lateral_x = lateral_z = 0.f;
        float_height = position[1] - rail[1];
        hover_height = float_height + 450.f;
        floating = true;
    } else if (snapped) {
        /* Caught by a rail: keep the Cat where it is and glide onto it. */
        const float previous_height = float_height;
        float_height = position[1] - rail[1];
        hover_height += float_height - previous_height;
        lateral_x = free_x - rail[0];
        lateral_z = free_z - rail[2];
        free_flight = false;
    } else if (switched_rail) {
        const float previous_height = float_height;
        float_height = position[1] - rail[1];
        hover_height += float_height - previous_height;
    }
    const bool was_free = free_flight;
    if (enter_free) {
        free_flight = true;
        free_x = free_origin_x = rail[0] + lateral_x;
        free_z = free_origin_z = rail[2] + lateral_z;
        free_axis_x = end_axis[0];
        free_axis_z = end_axis[1];
        lateral_x = lateral_z = 0.f;
    }
    call_stock(CITH_SUB_00080780, CITH_VA_00080B2F, CAT_MODEL, 0x12, 0);
    float_height += delta_y;
    if (steered_y) hover_height = float_height;
    /* Advance along the authored rail, not through the normal Cat collision passes. */
    float next[] = {rail[0] + lateral_x, rail[1] + float_height, rail[2] + lateral_z};
    if (free_flight) {
        next[0] = free_x;
        next[2] = free_z;
    }
    const bool crossed = steered_y && !switched_rail && !snapped && !lateral_x && !lateral_z &&
                         bind_crossed_rail(position, next);
    if (crossed) {
        free_flight = false;
        call_stock(CITH_SUB_000CB980, CITH_VA_0002DBDC, RAIL_CURSOR, scratch, 0);
        memcpy(rail, HLE_PTR(scratch), sizeof rail);
        float_height = hover_height = next[1] - rail[1];
        lateral_x = next[0] - rail[0];
        lateral_z = next[2] - rail[2];
    } else if (lateral_x || lateral_z) {
        const float amount = expf(-step * 14.f);
        lateral_x *= amount;
        lateral_z *= amount;
        if (square(lateral_x) + square(lateral_z) < 1.f) lateral_x = lateral_z = 0.f;
    }
    if (!free_flight) {
        next[0] = rail[0] + lateral_x;
        next[2] = rail[2] + lateral_z;
    }
    if (!sweep_visibility(room, position, next, false) && continuing && !switched_rail && !snapped && !crossed &&
        !was_free) {
        /* At extreme heights follow vertical visibility gates along the current rail. */
        float previous_rail[3];
        memcpy(previous_rail, HLE_PTR(RAIL_POINT), sizeof previous_rail);
        if (previous_rail[0] != rail[0] || previous_rail[2] != rail[2])
            sweep_visibility(room, previous_rail, rail, true);
    }
    memcpy(HLE_PTR(RAIL_POINT), rail, sizeof rail);
    memcpy(HLE_PTR(CAT_PREVIOUS), position, sizeof position);
    memcpy(HLE_PTR(CAT_POSITION), next, sizeof next);
restore:
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

void __wrap_sub_00042710(void)
{
    const uint32_t states = HLE_MEM32(CAT_STATES);
    if (HLE_MEM32(g_esp) != CITH_VA_000D9ED6 || !pal_team_stock_float_pose() ||
        !states || HLE_MEM32(states + CAT_STATE_COUNT) <= TRAVERSAL_STATE) {
        __real_sub_00042710();
        return;
    }
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    float scratch[16];
    memcpy(scratch, HLE_PTR(FLOAT_MATRIX_WORK), sizeof scratch);
    memcpy(HLE_PTR(FLOAT_MATRIX), HLE_PTR(CAT_MATRIX), sizeof scratch);
    const uint32_t action = HLE_MEM32(states + CAT_STATE_CURRENT);
    /* Prepare the stock traversal basis before building its render matrix, without entering its FSM. */
    HLE_MEM32(states + CAT_STATE_CURRENT) = TRAVERSAL_STATE;
    call_stock(CITH_SUB_00080DE0, CITH_VA_0007E8DD, 0, 0, 0);
    call_stock(CITH_SUB_00080EB0, CITH_VA_000D9EDB, 0, 0, 0);
    HLE_MEM32(states + CAT_STATE_CURRENT) = action;
    memcpy(HLE_PTR(FLOAT_MATRIX_WORK), scratch, sizeof scratch);
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    const uint32_t draw = HLE_MEM32(TRAVERSAL_DRAW);
    HLE_MEM32(TRAVERSAL_DRAW) = 1;
    __real_sub_00042710();
    HLE_MEM32(TRAVERSAL_DRAW) = draw;
}

HLE_EXPORT(CITH_LevelDoorStep)
{
    if (gameplay() && down_here()) {
        /* This pass only handles finish and bonus doors, not room gateways. */
        HLE_MEM32(LEVEL_DOOR_PROMPT) = HLE_MEM32(LEVEL_EXIT_NEARBY) = 0;
        return;
    }
    HLE_CALL_ORIGINAL(CITH_LevelDoorStep);
}

void __wrap_sub_00058960(void)
{
    if (HLE_MEM32(g_esp) != AREA_GATEWAY_QUEUE_RETURN ||
        HLE_MEM32(g_esp + 16) != AREA_GATEWAY_COMPLETE || !gameplay() || !down_here()) {
        __real_sub_00058960();
        return;
    }
    /* The authored rail crossing has already set the destination. Its walk-out
       cutscene can't drive a floating Cat; use the normal room loader directly. */
    call_stock(CITH_SUB_00058F00, AREA_GATEWAY_QUEUE_RETURN, 0, 0, 0);
    g_esp += 4;
}

HLE_EXPORT(CITH_RailTeleporterUse)
{
    if (!gameplay() || !down_here()) {
        HLE_CALL_ORIGINAL(CITH_RailTeleporterUse);
        return;
    }
    if (cat_inactive() || HLE_MEM32(LOCKED_INPUT) || HLE_MEM32(TELEPORT_ACTIVE)) return;
    /* Stock already checked tube proximity. Waive only its grounded check, not D. */
    const uint32_t ground = HLE_MEM32(CAT_MOVEMENT_FLAGS) & CAT_ON_GROUND;
    HLE_MEM32(CAT_MOVEMENT_FLAGS) |= CAT_ON_GROUND;
    HLE_CALL_ORIGINAL(CITH_RailTeleporterUse);
    HLE_MEM32(CAT_MOVEMENT_FLAGS) = (HLE_MEM32(CAT_MOVEMENT_FLAGS) & ~CAT_ON_GROUND) | ground;
    if (HLE_MEM32(TELEPORT_ACTIVE)) release_float_pose();
}

static void team_cat_apply_damage(void)
{
    if (cat_inactive()) return;
    if (pal_bonus_active()) {
        HLE_CALL_ORIGINAL(CITH_CatApplyDamage);
        return;
    }
    if (gameplay() && pal_team_hold_cat(HLE_MEM32(CURRENT_LEVEL), HLE_MEM32(CURRENT_ROOM))) return;
    HLE_CALL_ORIGINAL(CITH_CatApplyDamage);
}

HLE_EXPORT(CITH_CatApplyDamage)
{
#ifdef CITH_COOP_DIRECT_HOOKS
    pal_damage_trace_run(team_cat_apply_damage, "ordinary-hit");
#else
    team_cat_apply_damage();
#endif
}

static void team_cat_spend_life(void)
{
    if (cat_inactive()) return;
    if (pal_bonus_active()) {
        HLE_CALL_ORIGINAL(CITH_CatSpendLife);
        return;
    }
    if (go_down()) {
        write8(HP, 0);
        write8(HUD_HP, 0);
        return;
    }
    HLE_CALL_ORIGINAL(CITH_CatSpendLife);
}

HLE_EXPORT(CITH_CatSpendLife)
{
#ifdef CITH_COOP_DIRECT_HOOKS
    pal_damage_trace_run(team_cat_spend_life, NULL);
#else
    team_cat_spend_life();
#endif
}

HLE_EXPORT(CITH_CatRequestAction)
{
    /* A rail fall requests the terminal death action before SpendLife. Keep
       the normal movement state if Co-op accepts the fall as Down. */
    if (HLE_MEM32(g_esp) == FALL_ACTION_RETURN && HLE_ARG(1) == DEATH_ACTION &&
        !pal_bonus_active() && !cat_inactive() && go_down())
        HLE_RETURN(1);
    HLE_CALL_ORIGINAL(CITH_CatRequestAction);
}

void pal_team_stock_revive(void)
{
    release_float_pose();
    /* Stock reads last frame's contacts before it runs collision again. The
       rescue flight skipped those updates, so the list can still hold the fatal hit.
       Also rebind onto the nearest non-fall rail so a bubble popped off-rail or from
       a fall-rail does not stay glued to a stale rail cursor. */
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    call_stock(CITH_SUB_00016590, CLEAR_CONTACTS_RETURN, 0, 0, 0);
    float position[3];
    pal_team_stock_position(position);
    bind_nearest_rail(position);
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    HLE_MEM32(CAT_MOVEMENT_FLAGS) &= ~8u;
    const uint32_t states = HLE_MEM32(CAT_STATES);
    if (states && HLE_MEM32(states + CAT_STATE_CURRENT) == DEATH_ACTION)
        HLE_MEM32(states + CAT_STATE_CURRENT) = 0;
    if (!pal_boss_level(HLE_MEM32(CURRENT_LEVEL))) HLE_MEM32(DEATH_PENDING) = 0;
    write8(HP, 0);
    write8(HUD_HP, 0);
    HLE_MEM32(DAMAGE_PHASE) = 1;
    HLE_MEM32(DAMAGE_TIMER) = HLE_MEM32(HIT_TIMER_STOCK);
}

void pal_team_stock_clear_wipe(void)
{
    wipe_level = wipe_marker = wipe_room = 0;
}

void pal_team_stock_wipe(int lives_after, unsigned marker, unsigned room)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    pal_magic_stock_finish_heart_flights();
    pal_magic_sync_team_wipe();
    pal_key_team_wipe();
    /* Each game runs the stock death animation; the host supplies the final shared count. */
    if (lives_after >= 0) {
        const unsigned before = lives_after < INT8_MAX ? (unsigned)lives_after + 1 : INT8_MAX;
        write8(LIVES, before);
        write8(HUD_LIVES, before);
    }
    g_esp -= 4;
    HLE_MEM32(g_esp) = CITH_VA_00043951;
    HLE_CALL_ORIGINAL(CITH_CatSpendLife);
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    if (lives_after >= 0) {
        write8(LIVES, (unsigned)lives_after);
        write8(HUD_LIVES, (unsigned)lives_after);
    }
    if (marker && room < 8 && pal_team_stock_lives() && HLE_MEM32(DEATH_PENDING)) {
        wipe_level = HLE_MEM32(CURRENT_LEVEL);
        wipe_marker = marker;
        wipe_room = room;
    }
}

void __wrap_sub_0007E810(void)
{
    if (inactive_at(CITH_VA_000D9CE5) || held(CITH_VA_000D9CE5)) {
        g_esp += 4;
        return;
    }
    if (HLE_MEM32(g_esp) == CITH_VA_000D9CE5 && gameplay() && !HLE_MEM32(LOCKED_INPUT)) {
        const unsigned pad = *(uint8_t *)HLE_PTR(PAD_SLOT);
        if (pad < 4) {
            /* Stomp, fire and shield keep their normal action; only a new press can rescue. */
            const uint32_t buttons[] = {PAD_B, PAD_X, PAD_Y};
            for (unsigned i = 0; i < sizeof buttons / sizeof *buttons; ++i) {
                const uint32_t input = buttons[i] + pad * PAD_STRIDE;
                if (read8(input) && !read8(input + PREVIOUS_PAD)) {
                    pal_team_attack();
                    break;
                }
            }
        }
    }
    __real_sub_0007E810();
}

void __wrap_sub_0002D6D0(void)
{
    if (HLE_MEM32(g_esp) == TUBE_RELOCATED_RETURN) pal_player_mark_teleport();
    if (inactive_at(CITH_VA_000D9E82)) g_esp += 4;
    else if (held(CITH_VA_000D9E82)) { float_cat(); g_esp += 4; }
    else __real_sub_0002D6D0();
}

void __wrap_sub_0002D9F0(void)
{
    if (inactive_at(CITH_VA_000D9E89)) g_esp += 4;
    else if (held(CITH_VA_000D9E89)) { float_cat(); g_esp += 4; }
    else __real_sub_0002D9F0();
}

void __wrap_sub_00038FA0(void)
{
    if (inactive_at(CITH_VA_000D9EA0) || held(CITH_VA_000D9EA0)) {
        /* Do not pick up a new stock traversal bubble through its contact scan. */
        HLE_MEM32(CITH_VA_002C3B10) = HLE_MEM32(CITH_VA_00262BCC) = 0;
        g_esp += 4;
    } else __real_sub_00038FA0();
}

void __wrap_sub_0002C520(void)
{
    /* Do not grab a zipline while paused, spectating, or downed in a rescue bubble. */
    if (inactive_at(CITH_VA_000D9EAA) || held(CITH_VA_000D9EAA)) g_esp += 4;
    else __real_sub_0002C520();
}

void __wrap_sub_00091830(void)
{
    /* Do not proximity-trigger a Goo Balloon from GOOBALLOON_Update while paused,
       spectating, or downed in a rescue bubble; chain explosions and weapon hits keep working. */
    if (inactive_at(CITH_VA_0009175C) || held(CITH_VA_0009175C)) g_esp += 4;
    else __real_sub_00091830();
}

void __wrap_sub_00047F80(void)
{
    if (wipe_marker && wipe_level == HLE_MEM32(CURRENT_LEVEL) && HLE_MEM32(EXIT_STATE) == STOCK_RESTART &&
        HLE_MEM32(g_esp) == PREPARE_RESTART_RETURN) {
        HLE_MEM32(NEXT_ROOM) = wipe_room;
        *(uint16_t *)HLE_PTR(STOCK_MARKER) = (uint16_t)(wipe_marker - 1);
        fprintf(stderr, "coop team: stock checkpoint restart level=%u room=%u marker=%u\n",
                wipe_level, wipe_room, wipe_marker - 1);
        pal_team_stock_clear_wipe();
    }
    /* In co-op only a team wipe ends in the stock death restart, which copies the restart snapshot back right
       after this call. */
    if (HLE_MEM32(EXIT_STATE) == STOCK_RESTART && HLE_MEM32(g_esp) == PREPARE_RESTART_RETURN) {
        pal_team_checkpoint_loaded();
        pal_magic_sync_checkpoint_loaded();
        pal_key_checkpoint_loaded();
    }
    __real_sub_00047F80();
    /* Opening an area clears HUD flights. Save the already credited life even mid-flight. */
    if (pal_magic_sync_enabled()) write8(SAVED_LIVES, pal_magic_stock_lives());
}
