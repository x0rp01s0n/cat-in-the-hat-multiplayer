#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-platform-trace.h"
#include "pal-env.h"
#include "pal-crumble.h"
#include "pal-rider.h"
#include "pal-seat-inbox.h"
#include "pal-team.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#else
extern uint8_t *pal_ps2_rdram(void);
#endif
#include "pal-platform.h"

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
#ifndef CITH_TARGET_PS2
    AUTHORED_RETURN = CITH_VA_0007C4AB, CHILD_RETURN = CITH_VA_000D70D6, FRAME_RETURN = CITH_VA_000D9CEF,
    ROTATE_RETURN = CITH_VA_000C12E5, CRUMBLE_RETURN = CITH_VA_000C12AB, RIDER_RETURN = CITH_VA_000C12FC,
    RIDER_STEER_RETURN = CITH_VA_000C1308, SPLINE_MOVE_RETURN = CITH_VA_000C13BF,
    EMITTER_MOVE_RETURN = CITH_VA_000AF473, EMITTER_NODE_CALLBACK = CITH_VA_000AF480,
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, LIVE_PLATFORMS = CITH_VA_00262FF4, CAT_SUPPORT = CITH_VA_00297610,
    GAME_TIME = CITH_VA_002C4ED0, GAME_DT = CITH_VA_002C4EC8, PLACEMENTS = CITH_VA_002C4064,
    WARNING_TIME = CITH_VA_00224768, FALL_TIME = CITH_VA_00214EF8, RESPAWN_FACTOR = CITH_VA_0022476C,
#endif
    TYPE = 0x50, SUBTYPE = 0x52, ID = 0x54, STATE = 0x56, FLAGS = 0x5C,
    MODE = 0x58, NEXT = 0xFC,
    ANGULAR_SPEED = 0x1C0, SPLINE = 0x220, CRUMBLE_AT = 0x224, EMITTER_SPLINE = 0x224,
    SPLINE_PATH = 4, SPLINE_NODE = 8, SPLINE_SPEED_TRACK = 0x10, SPLINE_SPEED_KEY = 0x14, SPLINE_CALLBACK = 0x18,
    SPLINE_FLAGS = 0x1C, SPLINE_TUNING = 0x20,
    SPEED_KEY_POINT = 2, SPEED_KEY_VALUE = 8, SPEED_KEY_NEXT = 0x1C,
    SPLINE_RUNNING = 4, SPLINE_MOTION_FLAGS = 0xEF, SPLINE_SECONDARY_ROOT = 0x4000,
    PATH_MODE = 2, PATH_COUNT = 4, PATH_POINTS = 0x18, PATH_POINT_SIZE = 0x14, PATH_POINT_FLAGS = 0xC,
    ROOT_POSITION = 0x30, PREVIOUS_ROOT_POSITION = 0x40, HAS_PATH = 0x100, FREE_SPLINE_MODE = 4,
    PLATFORM = 8, FREE_SPLINE = 0, CRUMBLE = 2, ROTATE = 4, RIDER_SPLINE = 6,
    BOSS3_TOYS = 35,
    EMITTER = 17, EMITTER_TRAIN = 5, EMITTER_TRACK = 18,
    ROOMS = 8, PLACEMENTS_PER_ROOM = 0x200,
    HOST = 1, GUEST = 2, SEND_MS = 100, READ_MS = 25, MAX_SIM_AGE_MS = 350,
    POSE_MS = 65, POSE_ACTIVE_MS = 200, POSE_FRESH_MS = 650, POSE_ROWS = 120,
    POSE_PATH_POINTS = 128, POSE_OCCUPIED = 1,
};
static const uint32_t rider = 0x10000000;

static const double full_turn = 6.283185307179586;

typedef struct {
    uint32_t visit, indices, flags;
    unsigned path_id, speed_waypoint;
    bool speed_track;
    float root[16], tuning[12];
} SplineResume;

typedef struct {
    uint32_t visit, entered;
    uint64_t stepped_at;
    double phase, nominal_rate, wall_rate, scale, frame_s, error;
    unsigned owner;
    bool rider_path, occupied;
} SplineMotion;

typedef struct {
    uint32_t actor;
    uint32_t placement_offset;
    unsigned authored_subtype;
    bool stepped, direct_authored, routed_emitter, crumble_wobbling;
    uint32_t visit;
    uint32_t crumble_visit, crumble_start;
    PalRiderStart rider_start;
    SplineResume spline;
    SplineMotion motion;
    double phase, target, elapsed;
} Placement;

typedef struct {
    char tag[4];
    uint32_t visit, level, elapsed_ms;
} PhaseFrame;

typedef struct {
    char tag[4];
    uint32_t visit, sequence;
    uint16_t level, room, count, flags;
} PoseHeader;

typedef struct {
    uint16_t id, flags;
    uint32_t entered, sampled;
    float phase, rate;
} PoseRow;

_Static_assert(sizeof(PhaseFrame) == 16, "PAL platform clock wire layout");
_Static_assert(sizeof(PoseHeader) == 20 && sizeof(PoseRow) == 20, "PAL spline pose wire layout");

static struct {
    unsigned role, seat;
    uint32_t visit, level, last_elapsed, sim_sample;
    uint64_t now, next_poll, next_sim_poll, sim_received;
    uint64_t polled_time, polled_monotonic;
    double epoch, sim_time, sim_rate;
    bool configured, enabled, ready, sim_ready;
    char path[PATH_MAX], temporary[PATH_MAX], sim_path[PATH_MAX], sim_temp[PATH_MAX];
} clock_sync;

static struct {
    PoseHeader header;
    PoseRow rows[POSE_ROWS];
    uint64_t received, generation;
} peers[PAL_LAST_GUEST + 1];
static struct {
    char path[PATH_MAX], temporary[PATH_MAX];
    uint32_t sequence, visit;
    unsigned level, room;
    uint64_t next;
} pose_sync;

static Placement placements[ROOMS][PLACEMENTS_PER_ROOM];
static unsigned placement_level;
static double last_time, next_sample;

#ifndef CITH_TARGET_PS2
void __real_sub_000C1C40(void);
void __real_sub_000C10D0(void);
HLE_ORIGINAL(CITH_PlatformRotate);
HLE_ORIGINAL(CITH_PlatformCrumble);
HLE_ORIGINAL(CITH_PlatformRider);
HLE_ORIGINAL(CITH_PlatformRiderSteer);
void CITH_SUB_00053200(void);
void CITH_SUB_00053320(void);
#define PAL_PLAT_API static
#else
#define PAL_PLAT_API
#endif

static void *guest_ptr(uint32_t address)
{
#ifndef CITH_TARGET_PS2
    return HLE_PTR(address);
#else
    return pal_ps2_rdram() + (address & 0x01FFFFFFu);
#endif
}

static uint8_t read8(uint32_t address)
{
    uint8_t value;
    memcpy(&value, guest_ptr(address), sizeof value);
    return value;
}

static unsigned read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, guest_ptr(address), sizeof value);
    return value;
}

static uint32_t read32(uint32_t address)
{
    uint32_t value;
    memcpy(&value, guest_ptr(address), sizeof value);
    return value;
}

static float read_float(uint32_t address)
{
    float value;
    memcpy(&value, guest_ptr(address), sizeof value);
    return value;
}

static void write_float(uint32_t address, float value)
{
    memcpy(guest_ptr(address), &value, sizeof value);
}

static uint32_t stock_level(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(LEVEL);
#else
    return pal_platform_stock_level();
#endif
}

static uint32_t stock_room(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(ROOM);
#else
    return pal_platform_stock_room();
#endif
}

static uint32_t stock_live_list(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(LIVE_PLATFORMS);
#else
    return pal_platform_stock_live_list();
#endif
}

static uint32_t stock_cat_support(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(CAT_SUPPORT);
#else
    return pal_platform_stock_cat_support();
#endif
}

static double stock_game_time(void)
{
#ifndef CITH_TARGET_PS2
    double value;
    memcpy(&value, HLE_PTR(GAME_TIME), sizeof value);
    return value;
#else
    return pal_platform_stock_game_time();
#endif
}

static float stock_game_dt(void)
{
#ifndef CITH_TARGET_PS2
    return read_float(GAME_DT);
#else
    return pal_platform_stock_game_dt();
#endif
}

static uint32_t stock_emitter_node_cb(void)
{
#ifndef CITH_TARGET_PS2
    return EMITTER_NODE_CALLBACK;
#else
    return pal_platform_stock_emitter_node_cb();
#endif
}

static float stock_warning_time(void)
{
#ifndef CITH_TARGET_PS2
    return read_float(WARNING_TIME);
#else
    return pal_platform_stock_warning_time();
#endif
}

static float stock_fall_time(void)
{
#ifndef CITH_TARGET_PS2
    return read_float(FALL_TIME);
#else
    return pal_platform_stock_fall_time();
#endif
}

static float stock_respawn_factor(void)
{
#ifndef CITH_TARGET_PS2
    return read_float(RESPAWN_FACTOR);
#else
    return pal_platform_stock_respawn_factor();
#endif
}

#ifndef CITH_TARGET_PS2
static void call_crumble_anim(void (*fn)(void), uint32_t model, bool has_clip, uint32_t clip)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= has_clip ? 12u : 8u;
    HLE_MEM32(g_esp) = 0;
    HLE_MEM32(g_esp + 4u) = model;
    if (has_clip) HLE_MEM32(g_esp + 8u) = clip;
    fn();
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}
#endif

static void stock_crumble_anim(uint32_t model, bool set_clip, uint32_t clip)
{
#ifndef CITH_TARGET_PS2
    call_crumble_anim(set_clip ? CITH_SUB_00053200 : CITH_SUB_00053320, model, set_clip, clip);
#else
    pal_platform_stock_crumble_anim(model, set_clip, clip);
#endif
}

static float crumble_cycle(void)
{
    const float seconds = stock_warning_time() +
        stock_fall_time() * (1.f + stock_respawn_factor());
    return seconds > 0 && seconds < 60 ? seconds : 0;
}

static uint32_t as_ms(double elapsed)
{
    /* Zero denotes no event. The shared clock itself is milliseconds since entering the level. */
    return 1u + (uint32_t)fmin(elapsed * 1000., UINT32_MAX - 1001.);
}

static void poll_crumble(unsigned role)
{
    uint32_t visit;
    double elapsed;
    const float cycle = crumble_cycle();
    if (cycle > 0 && pal_platform_phase_clock(clock_sync.level, &visit, &elapsed))
        pal_crumble_poll(role, visit, clock_sync.level, as_ms(elapsed), as_ms(cycle));
    else pal_crumble_poll(role, 0, clock_sync.level, 0, 0);
}

static bool sync_enabled(void)
{
    const char *dir = getenv("CITH_SESSION_DIR");
    return dir && *dir;
}

static bool make_path(char *out, const char *dir, const char *suffix)
{
    const int n = snprintf(out, PATH_MAX, "%s/xbox.platform%s", dir, suffix);
    return n >= 0 && n < PATH_MAX;
}

static void publish_frame(const char *path, const char *temporary, uint32_t elapsed)
{
    const PhaseFrame frame = {{'X','P','R','1'}, clock_sync.visit, clock_sync.level, elapsed};
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const bool ok = pal_fwrite(&frame, sizeof frame, 1, file) == 1;
    if (pal_fclose(file) == 0 && ok) pal_replace_file(temporary, path);
}

static bool read_frame(const char *path, PhaseFrame *frame)
{
    PalFile *file = pal_fopen(path, "rb");
    if (!file) return false;
    const bool ok = pal_fread(frame, sizeof *frame, 1, file) == 1 && pal_fgetc(file) == EOF;
    pal_fclose(file);
    return ok && !memcmp(frame->tag, "XPR1", 4) && frame->visit == clock_sync.visit &&
           pal_team_level_scope(frame->level) == pal_team_level_scope(clock_sync.level);
}

static void read_sim_clock(uint64_t now)
{
    PhaseFrame frame;
    if (!read_frame(clock_sync.sim_path, &frame) || (clock_sync.sim_ready && frame.elapsed_ms <= clock_sync.sim_sample))
        return;
    if (clock_sync.sim_ready && now > clock_sync.sim_received) {
        const double rate = (double)(frame.elapsed_ms - clock_sync.sim_sample) / (now - clock_sync.sim_received);
        clock_sync.sim_rate += .25 * (fmin(2., rate) - clock_sync.sim_rate);
    }
    clock_sync.sim_sample = frame.elapsed_ms;
    clock_sync.sim_received = now;
    clock_sync.sim_ready = true;
}

static void poll_sim_clock(uint64_t now)
{
    if (now < clock_sync.next_sim_poll) return;
    clock_sync.next_sim_poll = now + (clock_sync.role == HOST ? SEND_MS : READ_MS);
    if (clock_sync.role == HOST)
        publish_frame(clock_sync.sim_path, clock_sync.sim_temp, as_ms(clock_sync.sim_time) - 1);
    else
        read_sim_clock(now);
}

static uint64_t monotonic_ms(void)
{
    return pal_monotonic_ms();
}

void pal_platform_poll(unsigned role, uint32_t visit, uint32_t level, uint64_t now)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        clock_sync.configured = false;
        clock_sync.enabled = false;
        pose_sync.path[0] = 0;
    }
    if (!clock_sync.configured) {
        if (role != HOST && role != GUEST) return;
        const char *dir = getenv("CITH_SESSION_DIR"), *seat = PAL_ENV(SEAT);
        clock_sync.role = role;
        clock_sync.seat = pal_session_seat(role);
        clock_sync.enabled = sync_enabled() && make_path(clock_sync.path, dir, "") &&
                             make_path(clock_sync.temporary, dir, ".tmp") &&
                             make_path(clock_sync.sim_path, dir, ".sim") && make_path(clock_sync.sim_temp, dir, ".sim.tmp");
        clock_sync.configured = true;
        if (clock_sync.enabled && seat && make_path(pose_sync.path, dir, ".pose") &&
            !make_path(pose_sync.temporary, dir, ".pose.tmp")) pose_sync.path[0] = 0;
    }
    if (!clock_sync.enabled) return;
    if (!visit || level < 3 || level > 46) {
        clock_sync.visit = 0;
        clock_sync.ready = clock_sync.sim_ready = false;
        poll_crumble(role);
        return;
    }
    /* A fresh Cat poll can rebase world-frame extrapolation after a pause. */
    if (now < clock_sync.now) clock_sync.next_sim_poll = now;
    clock_sync.now = now;
    clock_sync.polled_time = now;
    clock_sync.polled_monotonic = monotonic_ms();
    /* Archive gateways keep the campaign clock, but not any object identities. */
    if (visit != clock_sync.visit || pal_team_level_scope(level) != pal_team_level_scope(clock_sync.level)) {
        clock_sync.visit = visit;
        clock_sync.ready = role == HOST;
        clock_sync.epoch = (double)now;
        clock_sync.next_poll = clock_sync.next_sim_poll = now;
        clock_sync.sim_time = clock_sync.sim_rate = 0;
        clock_sync.sim_ready = false;
    }
    clock_sync.level = level;
    poll_crumble(role);
    poll_sim_clock(now);
    if (now < clock_sync.next_poll) return;
    clock_sync.next_poll = now + (role == HOST ? SEND_MS : READ_MS);

    if (role == HOST) {
        publish_frame(clock_sync.path, clock_sync.temporary, (uint32_t)(now - (uint64_t)clock_sync.epoch));
    } else {
        PhaseFrame frame;
        if (!read_frame(clock_sync.path, &frame) || (clock_sync.ready && frame.elapsed_ms <= clock_sync.last_elapsed)) return;

        const bool first_frame = !clock_sync.ready;
        const double received_epoch = (double)now - frame.elapsed_ms;
        if (first_frame) clock_sync.epoch = received_epoch;
        else {
            /* Late packets are noisier than early ones. A small correction avoids importing relay jitter. */
            const double error = received_epoch - clock_sync.epoch;
            clock_sync.epoch += fmax(-35., fmin(35., error * (error < 0 ? .35 : .02)));
        }
        clock_sync.last_elapsed = frame.elapsed_ms;
        clock_sync.ready = true;
        if (first_frame) poll_crumble(role);
    }
}

bool pal_platform_sim_clock(uint32_t level, uint32_t *visit, double *elapsed)
{
    if (!clock_sync.visit || clock_sync.level != level) return false;
    *visit = clock_sync.visit;
    if (clock_sync.role == HOST) {
        *elapsed = clock_sync.sim_time;
        return true;
    }
    if (!clock_sync.sim_ready || clock_sync.now < clock_sync.sim_received) return false;
    const uint64_t age = clock_sync.now - clock_sync.sim_received;
    if (age > MAX_SIM_AGE_MS) return false;
    *elapsed = (clock_sync.sim_sample + fmin(age, SEND_MS) * clock_sync.sim_rate) / 1000.;
    return true;
}

bool pal_platform_phase_clock(uint32_t level, uint32_t *visit, double *elapsed)
{
    if (!clock_sync.ready || clock_sync.level != level) return false;
    *visit = clock_sync.visit;
    *elapsed = fmax(0., ((double)clock_sync.now - clock_sync.epoch) / 1000.);
    return true;
}

static bool trace_enabled(void)
{
    const char *enabled = PAL_ENV(PLATFORM_TRACE);
    return enabled && strcmp(enabled, "1") == 0;
}

static bool current_level(unsigned level)
{
    if (level != placement_level) {
        memset(placements, 0, sizeof placements);
        placement_level = level;
    }
    return level >= 3 && level <= 46;
}

static Placement *placement(unsigned id)
{
    unsigned room = id & 15u, ordinal = id >> 4;
    /* Stock's saturated ordinal 0x200 can be shared by multiple placements. */
    return room < ROOMS && ordinal > 0 && ordinal < PLACEMENTS_PER_ROOM
        ? &placements[room][ordinal] : NULL;
}

/* A speed key belongs to a waypoint, not to the lifetime of the loaded room. */
static bool spline_speed_track(uint32_t path, uint32_t head, uint32_t current, unsigned *waypoint,
                               uint32_t *binding)
{
    const unsigned count = read32(path + PATH_COUNT);
    if (count < 2 || count > POSE_PATH_POINTS) return false;
    unsigned next_point = 0;
    bool found = binding ? *waypoint == UINT16_MAX : current == 0;
    if (binding) *binding = 0;
    else *waypoint = UINT16_MAX;
    for (uint32_t key = head; key;) {
        const unsigned point = read16(key + SPEED_KEY_POINT);
        const float speed = read_float(key + SPEED_KEY_VALUE);
        if (point >= count || (!next_point ? point != 0 : point < next_point) ||
            !isfinite(speed) || !(speed > 0.f)) return false;
        next_point = point + 1;
        if (binding ? point == *waypoint : key == current) {
            found = true;
            if (binding) *binding = key;
            else *waypoint = point;
        }
        key = read32(key + SPEED_KEY_NEXT);
        /* Stock closes the key list at the head on looped (not ping-pong) routes. */
        if (key == head && (read16(path + PATH_MODE) & 3) == 1) break;
    }
    return found && next_point == count;
}

static uint32_t platform_spline_path(uint32_t controller, unsigned *speed_waypoint)
{
    if (!controller || (read32(controller + SPLINE_FLAGS) & SPLINE_SECONDARY_ROOT)) return 0;
    const uint32_t path = read32(controller + SPLINE_PATH);
    const uint32_t track = read32(controller + SPLINE_SPEED_TRACK);
    if (!track || !path) return path;
    return !read32(controller + SPLINE_CALLBACK) &&
           spline_speed_track(path, track, read32(controller + SPLINE_SPEED_KEY), speed_waypoint, NULL) ? path : 0;
}

static unsigned emitter_spline_id(uint32_t actor, unsigned room)
{
    if (room >= ROOMS) return 0;
    for (unsigned ordinal = 1; ordinal < PLACEMENTS_PER_ROOM; ++ordinal) {
        const Placement *entry = &placements[room][ordinal];
        if (entry->routed_emitter && entry->actor == actor) return ordinal << 4 | room;
    }
    return 0;
}

void pal_platform_register_emitter_spline(uint32_t actor, uint16_t id)
{
    if (!sync_enabled() || !actor || !current_level(stock_level())) return;
    const unsigned old = emitter_spline_id(actor, id & 15u);
    if (old) *placement(old) = (Placement){0};
    Placement *entry = placement(id);
    if (!entry || read16(actor + TYPE) != EMITTER) return;
    const unsigned subtype = read16(actor + SUBTYPE);
    if (subtype != EMITTER_TRAIN && subtype != EMITTER_TRACK) return;
    const uint32_t controller = read32(actor + EMITTER_SPLINE);
    if (!controller || read32(controller + SPLINE_CALLBACK) != stock_emitter_node_cb()) return;
    *entry = (Placement){.actor = actor, .authored_subtype = subtype, .routed_emitter = true};
}

static uint32_t emitter_spline_path(uint32_t controller)
{
    if (read32(controller + SPLINE_CALLBACK) != stock_emitter_node_cb() ||
        (read32(controller + SPLINE_FLAGS) & SPLINE_SECONDARY_ROOT)) return 0;
    const uint32_t path = read32(controller + SPLINE_PATH), track = read32(controller + SPLINE_SPEED_TRACK);
    unsigned key;
    return path && (!track || spline_speed_track(path, track, read32(controller + SPLINE_SPEED_KEY), &key, NULL))
        ? path : 0;
}

static bool resume_spline(Placement *entry, uint32_t actor)
{
    const SplineResume *saved = &entry->spline;
    if (!saved->visit || clock_sync.visit != saved->visit || clock_sync.level != placement_level) return false;
    const uint32_t controller = read32(actor + SPLINE);
    unsigned speed_waypoint;
    const uint32_t path = platform_spline_path(controller, &speed_waypoint);
    const unsigned index = saved->indices & UINT16_MAX;
    if (!path || read8(path) != saved->path_id || index >= read32(path + PATH_COUNT)) return false;
    const uint32_t points = read32(path + PATH_POINTS);
    if (!points) return false;
    const uint32_t track = read32(controller + SPLINE_SPEED_TRACK);
    if (!!track != saved->speed_track) return false;
    uint32_t speed_key = 0;
    speed_waypoint = saved->speed_waypoint;
    if (track && !spline_speed_track(path, track, 0, &speed_waypoint, &speed_key)) return false;

    /* Rebind the saved cursor to this room's freshly loaded path. No old pointers or rider state. */
    memcpy(guest_ptr(controller), &saved->indices, sizeof saved->indices);
    const uint32_t node = points + index * PATH_POINT_SIZE;
    memcpy(guest_ptr(controller + SPLINE_NODE), &node, sizeof node);
    if (track) memcpy(guest_ptr(controller + SPLINE_SPEED_KEY), &speed_key, sizeof speed_key);
    const uint32_t new_flags = (read32(controller + SPLINE_FLAGS) & ~SPLINE_MOTION_FLAGS) | saved->flags;
    memcpy(guest_ptr(controller + SPLINE_FLAGS), &new_flags, sizeof new_flags);
    memcpy(guest_ptr(controller + SPLINE_TUNING), saved->tuning, sizeof saved->tuning);
    memcpy(guest_ptr(actor), saved->root, sizeof saved->root);
    memcpy(guest_ptr(actor + PREVIOUS_ROOT_POSITION), guest_ptr(actor + ROOT_POSITION), 4 * sizeof(float));
    if (trace_enabled())
        fprintf(stderr, "coop spline: resumed level=%u id=0x%04x visit=%u phase=%.6f\n",
                placement_level, read16(actor + ID), saved->visit, entry->motion.phase);
    return true;
}

PAL_PLAT_API void pal_platform_on_create(uint32_t actor, bool authored, bool direct_authored,
                                         uint32_t row, uint32_t first_row)
{
    const bool enabled = trace_enabled() || sync_enabled();
    if (!enabled || !actor || !current_level(stock_level())) return;

    if (read16(actor + TYPE) != PLATFORM) return;
    Placement *entry = placement(read16(actor + ID));
    if (!entry) return;
    if (authored && first_row && row >= first_row && (direct_authored || read16(actor + SUBTYPE) != ROTATE)) {
        const unsigned subtype = read16(actor + SUBTYPE);
        const uint32_t offset = row - first_row;
        if (direct_authored && subtype == FREE_SPLINE && entry->direct_authored &&
            entry->authored_subtype == subtype && entry->placement_offset == offset && resume_spline(entry, actor)) {
            entry->actor = actor;
            entry->motion = (SplineMotion){0};
        } else {
            *entry = (Placement){.actor = actor, .placement_offset = offset,
                                 .authored_subtype = subtype, .direct_authored = direct_authored};
        }
    } else if (entry->actor == actor) {
        /* A dynamic actor reusing the old address/key is not an authored placement. */
        entry->actor = 0;
    }
}

PAL_PLAT_API void pal_platform_rotate_pre(uint32_t actor, PalPlatformRotateState *st)
{
    *st = (PalPlatformRotateState){0};
    if (!actor || stock_level() != placement_level) return;
    const unsigned id = read16(actor + ID);
    Placement *entry = placement(id);
    if (!entry || entry->actor != actor || entry->authored_subtype != ROTATE ||
        read16(actor + TYPE) != PLATFORM || read16(actor + SUBTYPE) != ROTATE) return;
    const float speed = read_float(actor + ANGULAR_SPEED), dt = stock_game_dt();
    if (speed == 0 || !isfinite(speed) || !(dt > 0) || !isfinite(dt)) return;

    const float nominal = speed * dt;
    float applied = speed;
    if (pal_platform_phase_clock(placement_level, &entry->visit, &entry->elapsed)) {
        entry->target = remainder(speed * entry->elapsed, full_turn);
        const double error = remainder(entry->target - entry->phase - nominal, full_turn);
        const bool occupied = read32(actor + FLAGS) & rider;
        const double limit = fabs(nominal) * (occupied ? .15 : .75);
        const double correction = entry->stepped || occupied
            ? fmax(-limit, fmin(limit, error * -expm1(-10. * dt))) : error;
        applied = (float)((nominal + correction) / dt);
    } else entry->visit = 0;

    /* Feed only the step angle to stock. The native axis, root, contacts and authored speed stay native. */
    if (applied != speed) write_float(actor + ANGULAR_SPEED, applied);
    *st = (PalPlatformRotateState){.actor = actor, .id = id, .speed = speed, .dt = dt,
                                   .applied = applied, .active = true};
}

PAL_PLAT_API void pal_platform_rotate_post(const PalPlatformRotateState *st)
{
    if (!st || !st->active) return;
    if (st->applied != st->speed) write_float(st->actor + ANGULAR_SPEED, st->speed);
    Placement *entry = placement(st->id);
    if (!entry || entry->actor != st->actor) return;
    entry->phase = remainder(entry->phase + st->applied * st->dt, full_turn);
    entry->stepped = true;
}

static double clamp(double value, double lower, double upper)
{
    return fmin(upper, fmax(lower, value));
}

static bool spline_phase(uint32_t actor, uint32_t controller, uint32_t path, double *phase)
{
    if (!path) return false;
    const unsigned mode = read16(path + PATH_MODE) & 3u;
    const uint32_t count = read32(path + PATH_COUNT), points = read32(path + PATH_POINTS);
    const unsigned index = read16(controller), direction = read32(controller + SPLINE_FLAGS) & 3u;
    if (mode > 1 || !points || count < 2 || count > POSE_PATH_POINTS || index >= count ||
        read32(controller + SPLINE_NODE) != points + index * PATH_POINT_SIZE ||
        (direction != 1 && direction != 2)) return false;

    /* Stock's cursor points to the destination waypoint. A ping-pong pass needs
       direction as well as position: the same position occurs twice per cycle. */
    const bool forward = direction == 1;
    const unsigned segment = forward ? (index + count - 1) % count : index;
    const unsigned segments = mode == 1 ? count : count - 1;
    double length = 0., distance = 0.;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t a = points + i * PATH_POINT_SIZE;
        if (read8(a + PATH_POINT_FLAGS) & 0xC) return false;
        if (i == segments) continue;
        const uint32_t b = points + (i + 1) % count * PATH_POINT_SIZE;
        double squared = 0., dot = 0.;
        for (unsigned axis = 0; axis < 12; axis += 4) {
            const double start = read_float(a + axis);
            const double edge = read_float(b + axis) - start;
            squared += edge * edge;
            if (i == segment) dot += (read_float(actor + ROOT_POSITION + axis) - start) * edge;
        }
        const double size = sqrt(squared);
        if (i < segment) distance += size;
        else if (i == segment && size > 0.) distance += size * clamp(dot / squared, 0., 1.);
        length += size;
    }
    if (!isfinite(length) || length < 1.) return false;
    if (mode == 0 && forward && !index) distance = 0.;
    if (!forward) distance = (mode == 0 ? 2. : 1.) * length - distance;
    const double fraction = distance / (mode == 0 ? length * 2. : length);
    *phase = fraction - floor(fraction);
    return true;
}

static uint32_t pose_time(uint64_t now)
{
    return as_ms(fmax(0., ((double)now - clock_sync.epoch) / 1000.));
}

static void poll_spline_poses(unsigned room)
{
    const uint64_t now = clock_sync.now;
    if (!pose_sync.path[0] || !clock_sync.ready || room >= ROOMS) return;
    if (pose_sync.visit != clock_sync.visit || pose_sync.level != clock_sync.level || pose_sync.room != room) {
        memset(peers, 0, sizeof peers);
        for (unsigned i = 1; i < PLACEMENTS_PER_ROOM; ++i) placements[room][i].motion.entered = 0;
        pose_sync.next = 0;
        pose_sync.visit = clock_sync.visit;
        pose_sync.level = clock_sync.level;
        pose_sync.room = room;
    }
    if (now < pose_sync.next) return;
    pose_sync.next = now + POSE_MS;
    for (unsigned seat = 1; seat <= PAL_LAST_GUEST; ++seat) {
        if (seat == clock_sync.seat) continue;
        uint64_t generation;
        PalFile *file = pal_guest_inbox_open(pose_sync.path, seat, &generation);
        if (generation != peers[seat].generation) {
            peers[seat].header = (PoseHeader){0};
            peers[seat].generation = generation;
        }
        if (!file) continue;
        PoseHeader header;
        PoseRow rows[POSE_ROWS];
        const bool ok = pal_fread(&header, sizeof header, 1, file) == 1 &&
            !memcmp(header.tag, "XPS1", 4) && !header.flags && header.count <= POSE_ROWS &&
            header.visit == pose_sync.visit && header.level == clock_sync.level && header.room < ROOMS &&
            (peers[seat].header.visit != header.visit ||
             (int32_t)(header.sequence - peers[seat].header.sequence) > 0) &&
            pal_fread(rows, sizeof *rows, header.count, file) == header.count && pal_fgetc(file) == EOF;
        pal_fclose(file);
        if (!ok) continue;
        peers[seat].header = header;
        peers[seat].received = now;
        memcpy(peers[seat].rows, rows, header.count * sizeof *rows);
    }

    PoseHeader header = {{'X','P','S','1'}, pose_sync.visit, ++pose_sync.sequence,
                         clock_sync.level, room, 0, 0};
    PoseRow rows[POSE_ROWS];
    for (unsigned i = 1; i < PLACEMENTS_PER_ROOM && header.count < POSE_ROWS; ++i) {
        const SplineMotion *motion = &placements[room][i].motion;
        if (motion->visit != header.visit || !motion->entered || motion->stepped_at > now ||
            now - motion->stepped_at > POSE_ACTIVE_MS) continue;
        rows[header.count++] = (PoseRow){(i << 4) | room,
            motion->rider_path && motion->occupied ? POSE_OCCUPIED : 0,
            motion->entered, pose_time(motion->stepped_at), motion->phase, motion->wall_rate};
    }
    PalFile *file = pal_fopen(pose_sync.temporary, "wb");
    if (!file) return;
    const bool ok = pal_fwrite(&header, sizeof header, 1, file) == 1 &&
        pal_fwrite(rows, sizeof *rows, header.count, file) == header.count;
    if (pal_fclose(file) == 0 && ok) pal_replace_file(pose_sync.temporary, pose_sync.path);
}

static const PoseRow *spline_authority(unsigned id, SplineMotion *motion)
{
    const PoseRow *selected = NULL;
    unsigned owner = clock_sync.seat;
    uint32_t entered = motion->entered;
    const uint32_t shared_now = pose_time(clock_sync.now);
    for (unsigned seat = 1; seat <= PAL_LAST_GUEST; ++seat) {
        const PoseHeader *header = &peers[seat].header;
        if (seat == clock_sync.seat || header->visit != motion->visit || header->level != clock_sync.level ||
            header->room != (id & 15u) ||
            clock_sync.now - peers[seat].received > POSE_FRESH_MS) continue;
        for (unsigned i = 0; i < header->count; ++i) {
            const PoseRow *row = &peers[seat].rows[i];
            const double age = motion->rider_path ? clock_sync.now - peers[seat].received :
                (double)shared_now - row->sampled;
            if (row->id != id || !row->entered || (row->flags & ~(motion->rider_path ? POSE_OCCUPIED : 0)) ||
                row->entered > row->sampled || age > POSE_FRESH_MS ||
                !(row->phase >= 0. && row->phase <= 1.) || !(row->rate >= 0. && row->rate <= 4.)) continue;
            if (row->entered < entered || (row->entered == entered && seat < owner)) {
                selected = row;
                owner = seat;
                entered = row->entered;
            }
            break;
        }
    }
    motion->owner = owner;
    return selected;
}

static float spline_step(SplineMotion *motion, unsigned id, double before, float dt, bool occupied,
                         bool rider_path, bool emitter)
{
    const uint64_t now = clock_sync.now;
    const uint64_t since_step = now - motion->stepped_at;
    if (motion->visit != clock_sync.visit || !motion->entered || since_step > POSE_FRESH_MS) {
        *motion = (SplineMotion){.visit = clock_sync.visit, .entered = pose_time(now),
                                 .stepped_at = now, .frame_s = dt, .scale = 1.};
    }
    const double frame = now > motion->stepped_at ? clamp((now - motion->stepped_at) / 1000., .008, .08) : dt;
    motion->frame_s += (frame - motion->frame_s) * -expm1(-10. * frame);
    motion->rider_path = rider_path;
    motion->occupied = occupied;
    const unsigned previous_owner = motion->owner;
    const double previous_error = motion->error;
    const PoseRow *reference = spline_authority(id, motion);
    double wanted = 1.;
    motion->error = 0.;
    if (reference) {
        const double nominal = motion->nominal_rate > .001 ? motion->nominal_rate : reference->rate;
        /* Accepted sequences are fresh on the receiver even when level-load clocks disagree. */
        const double age_ms = rider_path ? now - peers[motion->owner].received :
            (double)pose_time(now) - reference->sampled;
        const double age = clamp(age_ms / 1000., 0., .20);
        const double target = reference->phase + reference->rate * age;
        const double delta = target - before;
        double error = remainder(delta, 1.);
        if (!emitter) {
            /* Keep catching up around the authored cycle, even past the half-cycle boundary.
               A small overshoot or packet jitter still gets a signed rate correction. */
            if (motion->owner == previous_owner && since_step <= POSE_ACTIVE_MS)
                error = previous_error + remainder(delta - previous_error, 1.);
            else if (error <= -.125)
                error += 1.;
        }
        motion->error = error;
        if (nominal > .001) {
            /* A damped phase lock: measured peer speed plus a bounded correction.
               Change the rate, never the pose, including when a Cat is aboard. */
            const double deadband = .0015;
            const double correction = copysign(fmax(0., fabs(error) - deadband), error) * 2.6;
            wanted = clamp((reference->rate + correction) / nominal * (motion->frame_s / dt),
                           .12, occupied ? 2.25 : 2.75);
        }
    }
    motion->scale += (wanted - motion->scale) * -expm1(-8. * frame);
    return (float)(dt * clamp(motion->scale, .12, fmax(1., (occupied ? .075 : .09) / dt)));
}

static bool platform_occupied(uint32_t actor)
{
    return (read32(actor + FLAGS) & rider) || stock_cat_support() == actor;
}

PAL_PLAT_API bool pal_platform_rider_steer_skip(uint32_t actor)
{
    if (!actor || !pose_sync.path[0] || !clock_sync.visit ||
        stock_level() != placement_level || clock_sync.level != placement_level)
        return false;
    const unsigned id = read16(actor + ID);
    Placement *entry = placement(id);
    const uint32_t controller = read32(actor + SPLINE);
    unsigned speed_waypoint;
    double phase;
    return entry && entry->actor == actor && stock_room() == (id & 15u) && controller &&
           (read16(actor + STATE) & HAS_PATH) &&
           (read32(controller + SPLINE_FLAGS) & SPLINE_RUNNING) &&
           !read32(controller + SPLINE_CALLBACK) &&
           spline_phase(actor, controller, platform_spline_path(controller, &speed_waypoint), &phase);
}

PAL_PLAT_API bool pal_platform_spline_pre(uint32_t actor, uint32_t controller, float dt, bool emitter,
                                          PalPlatformSplineState *st, float *applied_out)
{
    *st = (PalPlatformSplineState){0};
    if (applied_out) *applied_out = dt;
    if (stock_level() != placement_level || !actor || !controller) return false;
    const uint32_t room = stock_room();
    const unsigned id = emitter ? emitter_spline_id(actor, room) : read16(actor + ID);
    Placement *entry = placement(id);
    if (!entry || entry->actor != actor || entry->routed_emitter != emitter ||
        !(read16(actor + STATE) & HAS_PATH) ||
        read32(actor + (emitter ? EMITTER_SPLINE : SPLINE)) != controller ||
        !(read32(controller + SPLINE_FLAGS) & SPLINE_RUNNING)) return false;
    const unsigned subtype = read16(actor + SUBTYPE);
    if (emitter ? read16(actor + TYPE) != EMITTER || subtype != entry->authored_subtype
                : read16(actor + TYPE) != PLATFORM) return false;
    unsigned speed_waypoint = UINT16_MAX;
    const uint32_t path = emitter ? emitter_spline_path(controller) :
        platform_spline_path(controller, &speed_waypoint);
    if (!path || (read16(path + PATH_MODE) & 3u) > 1) return false;
    if (!(dt > 0) || !isfinite(dt)) return false;

    const bool rider_path = !emitter && subtype == RIDER_SPLINE;
    const bool speed_track = read32(controller + SPLINE_SPEED_TRACK) != 0;
    float applied = dt;
    const bool occupied = !emitter && platform_occupied(actor);
    SplineMotion *motion = &entry->motion;
    double before = 0.;
    const bool tracked = pose_sync.path[0] && clock_sync.ready && clock_sync.level == placement_level &&
        room == (id & 15u) && dt < .25f &&
        (emitter || !read32(controller + SPLINE_CALLBACK)) && spline_phase(actor, controller, path, &before);
    if (tracked) applied = spline_step(motion, id, before, dt, occupied, rider_path, emitter);
    else motion->entered = 0;

    *st = (PalPlatformSplineState){
        .actor = actor, .controller = controller, .path = path, .id = id, .subtype = subtype,
        .dt = dt, .applied = applied, .before = before, .emitter = emitter, .tracked = tracked,
        .speed_track = speed_track, .active = true
    };
    if (applied_out) *applied_out = applied;
    return true;
}

PAL_PLAT_API void pal_platform_spline_post(const PalPlatformSplineState *st)
{
    if (!st || !st->active) return;
    Placement *entry = placement(st->id);
    if (!entry || entry->actor != st->actor) return;
    entry->stepped = true;
    unsigned speed_waypoint = UINT16_MAX;
    const uint32_t current_path = st->emitter ? emitter_spline_path(st->controller) :
        platform_spline_path(st->controller, &speed_waypoint);
    const uint32_t flags = read32(st->controller + SPLINE_FLAGS);
    SplineMotion *motion = &entry->motion;
    double after = 0.;
    if (st->tracked && current_path == st->path && (flags & SPLINE_RUNNING) &&
        spline_phase(st->actor, st->controller, st->path, &after)) {
        const double displacement = remainder(after - st->before, 1.);
        const double wall_dt = clock_sync.now > motion->stepped_at
            ? clamp((clock_sync.now - motion->stepped_at) / 1000., .008, .08) : st->dt;
        if (displacement > 0. && displacement / st->applied <= 4.) {
            const double measured = displacement / st->applied;
            motion->nominal_rate += (measured - motion->nominal_rate) *
                (motion->nominal_rate ? -expm1(-5. * st->dt) : 1.);
        }
        motion->wall_rate += (clamp(displacement / wall_dt, 0., 4.) - motion->wall_rate) * -expm1(-9. * wall_dt);
        motion->phase = after;
        motion->stepped_at = clock_sync.now;
    } else motion->entered = 0;
    if (!st->emitter && entry->direct_authored && entry->authored_subtype == FREE_SPLINE && st->subtype == FREE_SPLINE &&
        ((read32(st->actor + MODE) & 0xC) == FREE_SPLINE_MODE || st->speed_track) &&
        current_path && clock_sync.visit && clock_sync.level == placement_level &&
        (flags & SPLINE_RUNNING) && (!st->speed_track || spline_phase(st->actor, st->controller, current_path, &after))) {
        SplineResume *saved = &entry->spline;
        saved->visit = clock_sync.visit;
        saved->indices = read32(st->controller);
        saved->path_id = read8(current_path);
        saved->speed_track = st->speed_track;
        saved->speed_waypoint = speed_waypoint;
        saved->flags = flags & SPLINE_MOTION_FLAGS;
        /* AC730 returns the underlying spline root, before stock applies local rider bob. */
        memcpy(saved->root, guest_ptr(st->actor), sizeof saved->root);
        memcpy(saved->tuning, guest_ptr(st->controller + SPLINE_TUNING), sizeof saved->tuning);
    }
}

PAL_PLAT_API void pal_platform_rider_pre(uint32_t actor, PalPlatformRiderState *st)
{
    *st = (PalPlatformRiderState){0};
    const uint32_t level = stock_level();
    if (!actor || level != placement_level) return;
    const unsigned id = read16(actor + ID);
    Placement *entry = placement(id);
    if (!entry || entry->actor != actor || !entry->direct_authored || entry->authored_subtype != RIDER_SPLINE ||
        read16(actor + SUBTYPE) != RIDER_SPLINE || entry->placement_offset >= PAL_RIDER_KEY_BIT)
        return;
    uint32_t visit = 0, now = 0;
    double elapsed;
    if (pal_platform_phase_clock(level, &visit, &elapsed)) now = as_ms(elapsed);
    const uint32_t key = ((id & 15u) + 1) << 24 | PAL_RIDER_KEY_BIT | entry->placement_offset;
    st->actor = actor;
    st->id = id;
    st->key = key;
    st->visit = visit;
    st->now = now;
    st->active = true;
    pal_rider_pre(&entry->rider_start, actor, visit, &st->rider);
}

PAL_PLAT_API void pal_platform_rider_post(const PalPlatformRiderState *st)
{
    if (!st || !st->active) return;
    Placement *entry = placement(st->id);
    if (!entry || entry->actor != st->actor) return;
    pal_rider_post(&entry->rider_start, st->actor, st->key, st->visit, st->now,
                   trace_enabled(), &st->rider);
}

PAL_PLAT_API void pal_platform_crumble_pre(uint32_t actor, PalPlatformCrumbleState *st)
{
    *st = (PalPlatformCrumbleState){0};
    const uint32_t level = stock_level();
    if (!actor || level != placement_level) return;
    const unsigned id = read16(actor + ID);
    Placement *entry = placement(id);
    uint32_t visit;
    double elapsed;
    const double game_time = stock_game_time();
    if (!entry || entry->actor != actor || entry->authored_subtype != CRUMBLE || read16(actor + SUBTYPE) != CRUMBLE ||
        (read32(actor + MODE) & 0x20) || !isfinite(game_time) ||
        entry->placement_offset >= PAL_RIDER_KEY_BIT || !pal_platform_phase_clock(level, &visit, &elapsed))
        return;

    /* Crumble collapse is always client-sided across all levels so 2-8 players cannot
     * collapse platforms out from under each other; remote steps only trigger the visual wobble. */
    const uint32_t key = ((id & 15u) + 1) << 24 | entry->placement_offset;
    st->actor = actor;
    st->level = level;
    st->id = id;
    st->key = key;
    st->at = pal_crumble_latest(key);
    st->now = as_ms(elapsed);
    st->visit = visit;
    st->game_time = game_time;
    st->warning = stock_warning_time();
    st->before = read_float(actor + CRUMBLE_AT);
    st->flags = read32(actor + FLAGS);
    st->active = true;
}

PAL_PLAT_API void pal_platform_crumble_post(const PalPlatformCrumbleState *st)
{
    if (!st || !st->active) return;
    Placement *entry = placement(st->id);
    if (!entry || entry->actor != st->actor) return;
    const float after = read_float(st->actor + CRUMBLE_AT);

    bool local = false, remote = false;
    if (after > 0) {
        /* Local player armed this platform; clear remote-wobble state and notify peers so they see it shake. */
        entry->crumble_wobbling = false;
        const double since_start = st->game_time - (after - st->warning);
        const bool early = entry->crumble_visit != st->visit && since_start < crumble_cycle();
        if (early || (!st->before && (st->flags & rider))) {
            const uint32_t started = since_start > 0 ? st->now - (uint32_t)fmin(since_start * 1000., st->now - 1.) : st->now;
            pal_crumble_start(st->key, started);
            entry->crumble_start = started;
            entry->crumble_visit = st->visit;
            local = true;
        }
    } else {
        const double age = st->at && st->at < st->now ? (st->now - st->at) / 1000. : 0.;
        const bool remote_active = st->at != 0 && st->warning > 0.f && age < st->warning;
        if (remote_active) {
            if (entry->crumble_visit != st->visit || entry->crumble_start != st->at) {
                entry->crumble_start = st->at;
                entry->crumble_visit = st->visit;
                remote = true;
            }
            stock_crumble_anim(st->actor + 0x100u, true, 2u);
            entry->crumble_wobbling = true;
        } else if (entry->crumble_wobbling) {
            stock_crumble_anim(st->actor + 0x100u, true, 0u);
            stock_crumble_anim(st->actor + 0x100u, false, 0u);
            entry->crumble_wobbling = false;
        }
    }
    if ((remote || local) && trace_enabled())
        fprintf(stderr, "coop crumble: %s level=%u room=%u id=0x%04x placement=0x%x visit=%u\n",
                remote ? "remote-wobble" : "local", st->level, st->id & 15u, st->id, entry->placement_offset, st->visit);
}

static void report(unsigned level, unsigned room, double time)
{
    uint32_t actor = stock_live_list();
    /* Stock clears the contact flags before returning, but keeps this frame's supporting platform. */
    const uint32_t support = stock_cat_support();
    for (unsigned n = 0; actor && n < ROOMS * PLACEMENTS_PER_ROOM;
         ++n, actor = read32(actor + NEXT)) {
        if (read16(actor + TYPE) != PLATFORM) continue;
        unsigned id = read16(actor + ID), subtype = read16(actor + SUBTYPE);
        const Placement *entry = placement(id);
        if (!entry || entry->actor != actor) continue;

        /* 55B40 draws model +0x100 with this root; AA7C0 uses the same root for collision. */
        float m[16];
        memcpy(m, guest_ptr(actor), sizeof m);
        float crumble_at = subtype == CRUMBLE ? read_float(actor + CRUMBLE_AT) : 0;
        fprintf(stderr, "coop platform: sample level=%u room=%u current_room=%u id=0x%04x "
                "placement=0x%x authored_subtype=%u subtype=%u time=%.3f x=%.3f y=%.3f z=%.3f "
                "basis=[%.6f %.6f %.6f; %.6f %.6f %.6f; %.6f %.6f %.6f] "
                "state=0x%04x flags=0x%08x mode=0x%08x timer=%.3f crumble_armed=%u crumble_after=%.3f rider=%u\n",
                level, id & 15u, room, id, entry->placement_offset, entry->authored_subtype, subtype,
                time, m[12], m[13], m[14], m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10],
                read16(actor + STATE), read32(actor + FLAGS), read32(actor + MODE),
                read_float(actor + 0x214), (unsigned)(crumble_at != 0),
                crumble_at != 0 ? crumble_at - time : 0, (unsigned)(actor == support));
        if (subtype == ROTATE && clock_sync.ready && entry->visit == clock_sync.visit)
            fprintf(stderr, "coop platform sync: seat=%u level=%u room=%u id=0x%04x visit=%u "
                    "elapsed=%.3f phase=%.6f target=%.6f\n", clock_sync.seat, level, id & 15u, id,
                    entry->visit, entry->elapsed, entry->phase, entry->target);
        if (entry->motion.entered)
            fprintf(stderr, "coop spline sync: seat=%u level=%u room=%u id=0x%04x visit=%u "
                    "owner=%u phase=%.6f error=%.6f rate=%.6f scale=%.4f rider=%u\n",
                    clock_sync.seat, level, id & 15u, id, entry->motion.visit, entry->motion.owner,
                    entry->motion.phase, entry->motion.error, entry->motion.wall_rate,
                    entry->motion.scale, (unsigned)(actor == support));
    }
}

PAL_PLAT_API void pal_platform_on_frame_pre(void)
{
    if (clock_sync.visit && stock_level() == clock_sync.level) {
        /* Platforms still tick in frames that skip the player update and its session poll. */
        const uint64_t now = monotonic_ms();
        if (clock_sync.polled_monotonic && now >= clock_sync.polled_monotonic)
            clock_sync.now = clock_sync.polled_time + (now - clock_sync.polled_monotonic);
        const float dt = stock_game_dt();
        if (clock_sync.role == HOST && dt > 0 && isfinite(dt))
            clock_sync.sim_time += dt;
        poll_sim_clock(clock_sync.now);
        if (clock_sync.ready && placement_level == clock_sync.level)
            poll_spline_poses(stock_room());
    }
}

PAL_PLAT_API void pal_platform_on_frame_post(void)
{
    if (!trace_enabled()) return;
    unsigned level = stock_level(), room = stock_room();
    if (!current_level(level) || room >= ROOMS) return;
    const double time = stock_game_time();
    if (!isfinite(time)) return;
    if (time < last_time) next_sample = time;
    last_time = time;
    if (time < next_sample) return;
    next_sample = time + 0.25;
    report(level, room, time);
}

#ifndef CITH_TARGET_PS2
void __wrap_sub_000C1C40(void)
{
    bool enabled = trace_enabled() || sync_enabled();
    const uint32_t caller = HLE_MEM32(g_esp);
    bool authored = enabled && (caller == AUTHORED_RETURN || caller == CHILD_RETURN);
    uint32_t row = authored ? HLE_MEM32(g_esp + 8) : 0;
    uint32_t first_row = authored ? HLE_MEM32(PLACEMENTS) : 0;
    __real_sub_000C1C40();
    pal_platform_on_create(g_eax, authored, caller == AUTHORED_RETURN, row, first_row);
}

HLE_EXPORT(CITH_PlatformRotate)
{
    PalPlatformRotateState st = {0};
    if (HLE_MEM32(g_esp) == ROTATE_RETURN)
        pal_platform_rotate_pre(HLE_ARG(0), &st);
    HLE_CALL_ORIGINAL(CITH_PlatformRotate);
    pal_platform_rotate_post(&st);
}

HLE_EXPORT(CITH_PlatformRiderSteer)
{
    if (HLE_MEM32(g_esp) == RIDER_STEER_RETURN && pal_platform_rider_steer_skip(HLE_ARG(0)))
        return; /* Only the spline mover may turn a running cycle at an endpoint. */
    HLE_CALL_ORIGINAL(CITH_PlatformRiderSteer);
}

bool pal_platform_move_spline(void (*stock)(void))
{
    const uint32_t caller = HLE_MEM32(g_esp);
    if (caller != SPLINE_MOVE_RETURN && caller != EMITTER_MOVE_RETURN) return false;
    const uint32_t slot = g_esp + 16;
    const float dt = read_float(slot);
    PalPlatformSplineState st;
    float applied = dt;
    if (!pal_platform_spline_pre(HLE_ARG(0), HLE_ARG(1), dt, caller == EMITTER_MOVE_RETURN, &st, &applied))
        return false;
    /* Correct the native step, preserving riders and the emitter node callbacks. */
    write_float(slot, applied);
    stock();
    write_float(slot, dt);
    pal_platform_spline_post(&st);
    return true;
}

HLE_EXPORT(CITH_PlatformRider)
{
    PalPlatformRiderState st = {0};
    if (HLE_MEM32(g_esp) == RIDER_RETURN)
        pal_platform_rider_pre(HLE_ARG(0), &st);
    HLE_CALL_ORIGINAL(CITH_PlatformRider);
    pal_platform_rider_post(&st);
}

HLE_EXPORT(CITH_PlatformCrumble)
{
    PalPlatformCrumbleState st = {0};
    if (HLE_MEM32(g_esp) == CRUMBLE_RETURN)
        pal_platform_crumble_pre(HLE_ARG(0), &st);
    HLE_CALL_ORIGINAL(CITH_PlatformCrumble);
    pal_platform_crumble_post(&st);
}

void __wrap_sub_000C10D0(void)
{
    const bool frame = HLE_MEM32(g_esp) == FRAME_RETURN;
    if (frame) pal_platform_on_frame_pre();
    __real_sub_000C10D0();
    if (frame) pal_platform_on_frame_post();
}
#endif
