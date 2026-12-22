#include "pal-player.h"
#include "pal-env.h"
#include "pal-camera.h"
#include "pal-motion.h"
#include "pal-net.h"
#include "pal-platform.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PARTS = 3, PART_MASK = 7, TRANS_X = 12, STEP_MS = 50, MAX_RAMP_MS = 250,
    RESPONSE_MS = 16, SETTLE_MS = 5 * RESPONSE_MS, POSE_LEASE_MS = 5000, BASE_POSE_SIZE = 240,
    CAMERA_POSE_SIZE = 304, MOUNT_POSE_SIZE = 368, TRAVERSAL_POSE_SIZE = 388, ROCKET_POSE_SIZE = 400,
    DISPLAY_NAME_LIMIT = 24, TRAVERSAL_PIVOT_HEIGHT = 1200,
};
_Static_assert(sizeof(PalPlayerPart) == 72 && offsetof(PalPlayerPose, stamp) == 232 &&
               offsetof(PalPlayerPose, camera) == BASE_POSE_SIZE &&
               offsetof(PalPlayerPose, mount) == CAMERA_POSE_SIZE &&
               offsetof(PalPlayerPose, traversal) == MOUNT_POSE_SIZE &&
               offsetof(PalPlayerPose, mount_kind) == TRAVERSAL_POSE_SIZE &&
               offsetof(PalPlayerPose, mount_clip) == 392 && offsetof(PalPlayerPose, mount_fraction) == 396 &&
               sizeof(PalPlayerPose) == ROCKET_POSE_SIZE,
               "PAL pose wire layout");

typedef struct {
    char incoming[PATH_MAX], generation[PATH_MAX];
    char name[DISPLAY_NAME_LIMIT + 1];
    bool active;
    uint64_t owner, log_at, transition, name_poll_at;
    unsigned ramp_ms;
    PalPlayerPose shown, from, target;
} RemotePlayer;

static int configured = -1;
static bool trace, published, ready, multiseat;
static unsigned local_seat;
static char outgoing[PATH_MAX], temporary[PATH_MAX];
static uint16_t level, room, motion_epoch;
static uint32_t sequence;
static uint64_t next_send, local_log;
static RemotePlayer players[PAL_PLAYER_SEATS + 1];

static uint64_t generation(RemotePlayer *player);

/* XCP1 keeps its size and timestamp. Legacy readers only check sequence equality. */
static const uint32_t epoch_flag = UINT32_C(0x80000000);

void pal_player_mark_teleport(void)
{
    motion_epoch = (motion_epoch % 0x7fffu) + 1u;
}

uint16_t pal_player_motion_epoch(void) { return motion_epoch; }

static uint16_t pose_epoch(const PalPlayerPose *pose)
{
    return pose->sequence & epoch_flag ? (uint16_t)(pose->sequence >> 16) & 0x7fffu : 0;
}

static uint64_t milliseconds(void)
{
    return pal_monotonic_ms();
}

static uint64_t filetime(void)
{
    return pal_filetime_now();
}

static bool path(char out[PATH_MAX], const char *dir, const char *name)
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return n >= 0 && n < PATH_MAX;
}

bool pal_player_sync_enabled(void)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        configured = -1;
        local_seat = 0;
        memset(players, 0, sizeof players);
    }
    if (configured < 0) {
        const char *dir = getenv("CITH_SESSION_DIR"), *slot = getenv("CITH_SESSION_SLOT");
        if (!slot || !dir || !*dir) return false;
        const char *logging = PAL_ENV(PLAYER_TRACE), *actual = PAL_ENV(SEAT);
        configured = 0;
        trace = logging && strcmp(logging, "1") == 0;
        if (strcmp(slot, "1") == 0 || strcmp(slot, "2") == 0) {
            const bool host = *slot == '1';
            if (actual && (*actual < '1' || *actual > '0' + PAL_PLAYER_SEATS || actual[1])) return false;
            multiseat = actual != NULL;
            local_seat = (unsigned)((actual ? *actual : *slot) - '0');
            if (!path(outgoing, dir, host ? "p1.xboxpose" : "p2.xboxpose") ||
                !path(temporary, dir, host ? "p1.xboxpose.tmp" : "p2.xboxpose.tmp")) return false;
            if (multiseat) {
                for (unsigned seat = 1; seat <= PAL_PLAYER_SEATS; ++seat) {
                    if (seat == local_seat) continue;
                    char name[20];
                    snprintf(name, sizeof name, "xbox.pose.%u", seat);
                    if (!path(players[seat].incoming, dir, name)) return false;
                    snprintf(name, sizeof name, "xbox.seat.%u", seat);
                    if (!path(players[seat].generation, dir, name)) return false;
                }
            } else if (!path(players[host ? 2 : 1].incoming, dir, host ? "p2.xboxpose" : "p1.xboxpose")) {
                return false;
            }
            configured = 1;
        }
    }
    return configured != 0;
}

unsigned pal_player_local_seat(void)
{
    return pal_player_sync_enabled() ? local_seat : 0;
}

unsigned pal_player_legacy_peer_seat(void)
{
    const unsigned seat = pal_player_local_seat();
    return seat ? (seat == 1 ? 2 : 1) : 0;
}

const char *pal_player_display_name(unsigned seat)
{
    static const char *const fallback[PAL_PLAYER_SEATS + 1] = {
        "Player", "Player 1", "Player 2", "Player 3", "Player 4", "Player 5", "Player 6", "Player 7", "Player 8",
    };
    if (seat > PAL_PLAYER_SEATS) seat = 0;
    if (seat && seat == local_seat) {
        static PAL_TLS char local_name[32];
        pal_net_local_name(local_name, sizeof local_name);
        if (local_name[0]) return local_name;
    }
    RemotePlayer *player = &players[seat];
    if (!player->active && player->generation[0]) {
        /* In the House the mirrored Cat can render before gameplay pose packets exist. */
        const uint64_t now = milliseconds();
        if (now >= player->name_poll_at) {
            player->name_poll_at = now + 250;
            generation(player);
        }
    }
    return player->name[0] ? player->name : fallback[seat];
}

void pal_player_suspend(void)
{
    if (published) pal_unlink_file(outgoing);
    published = ready = false;
    next_send = local_log = 0;
    for (unsigned seat = 1; seat <= PAL_PLAYER_SEATS; ++seat) {
        players[seat].active = false;
        players[seat].log_at = 0;
    }
}

void pal_player_ready(uint32_t next_level, uint32_t next_room)
{
    if (next_level < 3 || next_level > 46 || next_room >= 8) {
        pal_player_suspend();
        return;
    }
    if (level != next_level || room != next_room) pal_player_suspend();
    level = (uint16_t)next_level;
    room = (uint16_t)next_room;
    ready = true;
}

static void report(unsigned seat, const char *origin, const PalPlayerPose *pose, uint64_t *next, uint64_t now)
{
    if (!trace || !(pose->visible & 1) || now < *next) return;
    const float *matrix = pose->parts[0].matrix;
    *next = now + 200;
    if (seat == local_seat || seat == pal_player_legacy_peer_seat())
        fprintf(stderr, "coop player: %s level=%u room=%u x=%.2f y=%.2f z=%.2f parts=%u\n",
                origin, pose->level, pose->room, matrix[12], matrix[13], matrix[14], pose->visible);
    if (multiseat)
        fprintf(stderr, "coop player seat %u: %s level=%u room=%u x=%.2f y=%.2f z=%.2f parts=%u\n",
                seat, origin, pose->level, pose->room, matrix[12], matrix[13], matrix[14], pose->visible);
}

void pal_player_trace_remote(unsigned seat, const PalPlayerPose *remote)
{
    if (trace && seat >= 1 && seat <= PAL_PLAYER_SEATS)
        report(seat, "remote", remote, &players[seat].log_at, milliseconds());
}

static void clean_parts(PalPlayerPose *pose)
{
    for (unsigned i = 0; i < PARTS; ++i) {
        if (!(pose->visible & (1u << i))) continue;
        PalPlayerPart *part = &pose->parts[i];
        bool finite = isfinite(part->fraction);
        for (unsigned j = 0; j < 16; ++j) finite = finite && isfinite(part->matrix[j]);
        if (!finite) pose->visible &= ~(1u << i);
        else if (part->fraction < 0) part->fraction = 0;
        else if (part->fraction > 1) part->fraction = 1;
    }
    bool mount = (pose->visible & 1u) && pose->mount[15] != 0.f &&
        (pose->mount_kind == PAL_MOUNT_HOOK || pose->mount_kind == PAL_MOUNT_ROCKET);
    for (unsigned i = 0; mount && i < 16; ++i) mount = isfinite(pose->mount[i]);
    if (!mount) {
        memset(pose->mount, 0, sizeof pose->mount);
        pose->mount_kind = PAL_MOUNT_HOOK;
    }
    if (pose->mount_kind == PAL_MOUNT_HOOK) {
        pose->mount_clip = pose->mount_frame = 0;
        pose->mount_fraction = 0.f;
    } else if (!isfinite(pose->mount_fraction) || pose->mount_fraction < 0.f) {
        pose->mount_fraction = 0.f;
    } else if (pose->mount_fraction > 1.f) {
        pose->mount_fraction = 1.f;
    }
    PalTraversalShell *shell = &pose->traversal;
    if (!(pose->visible & 1u) || !(shell->half_width > 0.f) || !(shell->half_height > 0.f) ||
        !isfinite(shell->half_width) || !isfinite(shell->half_height) ||
        !isfinite(shell->center[0]) || !isfinite(shell->center[1]) || !isfinite(shell->center[2]))
        *shell = (PalTraversalShell){0};
}

static void publish(const PalPlayerPose *local, uint64_t now)
{
    if (now < next_send) return;
    next_send = now + STEP_MS;
    PalPlayerPose pose = *local;
    memcpy(pose.tag, "XCP1", sizeof pose.tag);
    ++sequence;
    pose.sequence = motion_epoch ? epoch_flag | (uint32_t)motion_epoch << 16 | (sequence & 0xffffu) :
                                     sequence & ~epoch_flag;
    pose.stamp = filetime();
    pose.visible &= PART_MASK;
    clean_parts(&pose);
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const size_t size = pose.mount_kind == PAL_MOUNT_ROCKET ? ROCKET_POSE_SIZE :
        pose.traversal.half_width ? TRAVERSAL_POSE_SIZE : pose.mount[15] ? MOUNT_POSE_SIZE :
        pal_camera_valid(pose.camera) ? CAMERA_POSE_SIZE : BASE_POSE_SIZE;
    bool written = pal_fwrite(&pose, size, 1, file) == 1;
    if (pal_fclose(file) != 0 || !written || !pal_replace_file(temporary, outgoing)) return;
    published = true;
    report(local_seat, "local", &pose, &local_log, now);
}

static bool receive(const RemotePlayer *player, PalPlayerPose *pose, uint64_t wall)
{
    if (!player->incoming[0]) return false;
    PalFile *file = pal_fopen(player->incoming, "rb");
    if (!file) return false;
    uint64_t receipt_stamp = 0;
    *pose = (PalPlayerPose){0};
    const size_t size = pal_fread(pose, 1, sizeof *pose, file);
    bool read = (size == BASE_POSE_SIZE || size == CAMERA_POSE_SIZE || size == MOUNT_POSE_SIZE ||
                 size == TRAVERSAL_POSE_SIZE || size == ROCKET_POSE_SIZE) &&
        pal_fgetc(file) == EOF && !pal_ferror(file);
    if (multiseat && !pal_stream_filetime(file, &receipt_stamp)) read = false;
    pal_fclose(file);
    if (!read || memcmp(pose->tag, "XCP1", 4) || pose->level != level || pose->room != room ||
        pose->visible & ~PART_MASK || !pose->stamp) return false;
    /* The bridge writes incoming files on this machine; remote wall clocks need not agree. */
    const uint64_t stamp = multiseat ? receipt_stamp : pose->stamp;
    uint64_t age = stamp > wall ? stamp - wall : wall - stamp;
    if (age > POSE_LEASE_MS * 10000u) return false;
    clean_parts(pose);
    if (!pal_camera_valid(pose->camera)) memset(pose->camera, 0, sizeof pose->camera);
    return true;
}

static uint64_t generation(RemotePlayer *player)
{
    player->name[0] = '\0';
    if (!player->generation[0]) return 0;
    PalFile *file = pal_fopen(player->generation, "r");
    if (!file) return 0;
    uint64_t value = 0;
    if (pal_fscanf(file, "%" SCNu64, &value) == 1 && value && pal_fgetc(file) == '\n') {
        char name[DISPLAY_NAME_LIMIT + 2];
        if (pal_fgets(name, sizeof name, file)) {
            const size_t count = strcspn(name, "\n");
            size_t printable = 0;
            while (printable < count && name[printable] >= ' ' && name[printable] <= '~') ++printable;
            if (printable == count && count <= DISPLAY_NAME_LIMIT) {
                memcpy(player->name, name, count);
                player->name[count] = '\0';
            }
        }
    }
    pal_fclose(file);
    return value;
}

typedef struct { float from, target; } PoseWeight;

static PoseWeight pose_weight(const RemotePlayer *player, uint64_t now, bool damp)
{
    const uint64_t age = now - player->transition;
    const unsigned ramp = player->ramp_ms;
    if (!ramp || age >= ramp + SETTLE_MS) return (PoseWeight){0, 1};
    const float advance = age < ramp ? (float)age : (float)ramp;
    const float phase = advance / ramp;
    if (!damp) return (PoseWeight){1 - phase, phase};

    /* A damped moving target, not a new ease-out toward each packet. */
    const float response = pal_motion_weight(advance, RESPONSE_MS);
    const float ramp_target = phase - response * RESPONSE_MS / ramp;
    const float tail = expf(-(float)(age - (uint64_t)advance) / RESPONSE_MS);
    const float from = (response - ramp_target) * tail;
    return (PoseWeight){from, 1 - from - (1 - response) * tail};
}

static float sample_scalar(PoseWeight weight, float shown, float from, float target)
{
    return shown + weight.from * (from - shown) + weight.target * (target - shown);
}

static void sample_camera(const RemotePlayer *player, PoseWeight weight, float out[16])
{
    const float *target = player->target.camera;
    if ((!weight.from && weight.target == 1) || !pal_camera_valid(target) ||
        !pal_camera_valid(player->from.camera) || !pal_camera_valid(player->shown.camera)) {
        memcpy(out, target, sizeof player->target.camera);
        return;
    }
    const float pull = weight.from + weight.target;
    if (pull <= 0) {
        memcpy(out, player->shown.camera, sizeof player->shown.camera);
        return;
    }
    float along_ramp[16];
    pal_camera_blend(along_ramp, player->from.camera, target, weight.target / pull);
    pal_camera_blend(out, player->shown.camera, along_ramp, pull);
}

static bool has_traversal_body(const PalPlayerPose *pose)
{
    return pose->traversal.half_width > 0 && !pose->mount[15] &&
           pal_camera_valid(pose->parts[0].matrix);
}

static float traversal_pivot(const float body[16], unsigned axis)
{
    return body[TRANS_X + axis] + TRAVERSAL_PIVOT_HEIGHT * body[4 + axis];
}

static void sample_traversal_rotation(float out[16], PoseWeight weight, const float shown[16],
                                      const float from[16], const float target[16])
{
    const float pull = weight.from + weight.target;
    if (pull <= 0.f) {
        memcpy(out, shown, 16 * sizeof(float));
        return;
    }

    /* Pick quaternion signs once per pose triple, not from a moving intermediate. */
    float a[4], b[4], c[4];
    pal_camera_quat(a, shown);
    pal_camera_quat(b, from);
    pal_camera_quat(c, target);
    const float from_sign = pal_camera_quat_dot(a, b) < 0.f ? -1.f : 1.f;
    const float target_sign = pal_camera_quat_dot(b, c) < 0.f ? -from_sign : from_sign;
    for (unsigned i = 0; i < 4; ++i)
        a[i] = (1.f - pull) * a[i] + weight.from * from_sign * b[i] + weight.target * target_sign * c[i];
    pal_camera_quat_matrix(out, a);
}

static void sample_traversal(const RemotePlayer *player, PoseWeight weight, PalPlayerPose *pose)
{
    const PalPlayerPose *shown = &player->shown, *from = &player->from, *target = &player->target;
    const float *shown_body = shown->parts[0].matrix, *from_body = from->parts[0].matrix;
    const float *target_body = target->parts[0].matrix;
    float *body = pose->parts[0].matrix;
    sample_traversal_rotation(body, weight, shown_body, from_body, target_body);

    /* Stock flight rotates the Cat around a point 1200 units up its local Y axis.
       The billboard has its own center, especially as it emerges from the pad. */
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float pivot = sample_scalar(weight, traversal_pivot(shown_body, axis),
                                          traversal_pivot(from_body, axis), traversal_pivot(target_body, axis));
        body[TRANS_X + axis] = pivot - TRAVERSAL_PIVOT_HEIGHT * body[4 + axis];
        pose->traversal.center[axis] = sample_scalar(weight, shown->traversal.center[axis],
                                                    from->traversal.center[axis], target->traversal.center[axis]);
    }
    pose->traversal.half_width = sample_scalar(weight, shown->traversal.half_width,
                                              from->traversal.half_width, target->traversal.half_width);
    pose->traversal.half_height = sample_scalar(weight, shown->traversal.half_height,
                                               from->traversal.half_height, target->traversal.half_height);
    for (unsigned part = 1; part < PARTS; ++part)
        if (pose->visible & (1u << part))
            pal_motion_rebase_rigid(pose->parts[part].matrix, target->parts[part].matrix, target_body, body);
}

static PalPlayerPose sample(const RemotePlayer *player, PoseWeight weight)
{
    PalPlayerPose pose = player->target;
    if (!weight.from && weight.target == 1) return pose;
    if (!(player->shown.visible & player->from.visible & pose.visible & 1u)) return pose;
    if (has_traversal_body(&player->shown) && has_traversal_body(&player->from) && has_traversal_body(&pose)) {
        sample_traversal(player, weight, &pose);
        return pose;
    }

    /* Animation and attachments share the latest pose; damp only the Cat's root motion. */
    for (unsigned axis = 0; axis < 3; ++axis) {
        const unsigned j = TRANS_X + axis;
        const float target = pose.parts[0].matrix[j];
        const float from = player->from.parts[0].matrix[j];
        const float shown = player->shown.parts[0].matrix[j];
        const float center = sample_scalar(weight, shown, from, target);
        const float delta = center - target;
        pose.parts[0].matrix[j] = center;
        for (unsigned part = 1; part < PARTS; ++part)
            if (pose.visible & (1u << part)) pose.parts[part].matrix[j] += delta;
        if (pose.mount[15]) pose.mount[j] += delta;
        if (pose.traversal.half_width) pose.traversal.center[axis] += delta;
    }
    return pose;
}

static bool near_body(const PalPlayerPose *a, const PalPlayerPose *b)
{
    if (!(a->visible & b->visible & 1u)) return false;
    const float *p = a->parts[0].matrix, *q = b->parts[0].matrix;
    if (!has_traversal_body(a) || !has_traversal_body(b))
        return pal_motion_within(p + TRANS_X, q + TRANS_X, PAL_MOTION_WORLD_CUTOFF);
    float from[3], to[3];
    for (unsigned axis = 0; axis < 3; ++axis) {
        from[axis] = traversal_pivot(p, axis);
        to[axis] = traversal_pivot(q, axis);
    }
    return pal_motion_within(from, to, PAL_MOTION_WORLD_CUTOFF);
}

static bool sample_remote(RemotePlayer *player, PalPlayerPose *remote, uint64_t now, uint64_t wall)
{
    PalPlayerPose fresh;
    if (!receive(player, &fresh, wall)) {
        player->active = false;
        return false;
    }
    const uint64_t owner = generation(player);
    if (owner != player->owner) {
        player->owner = owner;
        player->active = false;
        player->log_at = 0;
    }
    if (!player->active || fresh.stamp != player->target.stamp || fresh.sequence != player->target.sequence) {
        const PoseWeight draw_weight = pose_weight(player, now, true);
        PalPlayerPose shown = player->active ? sample(player, draw_weight) : fresh;
        /* A lagging draw is a correction, not evidence that the sender teleported. */
        if (player->active && pose_epoch(&player->target) == pose_epoch(&fresh) &&
            near_body(&player->target, &fresh)) {
            const PoseWeight ramp_weight = pose_weight(player, now, false);
            PalPlayerPose from = sample(player, ramp_weight);
            sample_camera(player, draw_weight, shown.camera);
            sample_camera(player, ramp_weight, from.camera);
            player->shown = shown;
            player->from = from;
            const uint64_t gap = now - player->transition;
            const unsigned cadence = gap < STEP_MS ? STEP_MS : (gap > MAX_RAMP_MS ? MAX_RAMP_MS : (unsigned)gap);
            player->ramp_ms = player->ramp_ms ? (player->ramp_ms + cadence) / 2 : cadence;
        } else {
            player->ramp_ms = 0;
        }
        player->target = fresh;
        player->transition = now;
        player->active = true;
    }
    *remote = sample(player, pose_weight(player, now, true));
    return remote->visible != 0;
}

bool pal_player_remote_camera(unsigned seat, float world[16])
{
    if (!ready || !seat || seat > PAL_PLAYER_SEATS) return false;
    const RemotePlayer *player = &players[seat];
    const uint64_t now = milliseconds();
    if (!player->active || now - player->transition > POSE_LEASE_MS ||
        !pal_camera_valid(player->target.camera)) return false;
    sample_camera(player, pose_weight(player, now, true), world);
    return true;
}

unsigned pal_player_sync_all(const PalPlayerPose *local, PalPlayerPose remote[PAL_PLAYER_SEATS + 1])
{
    if (!pal_player_sync_enabled() || !ready || local->level != level || local->room != room) return 0;
    const uint64_t now = milliseconds(), wall = filetime();
    publish(local, now);
    unsigned visible = 0;
    for (unsigned seat = 1; seat <= PAL_PLAYER_SEATS; ++seat)
        if (sample_remote(&players[seat], &remote[seat], now, wall)) visible |= 1u << seat;
    return visible;
}

bool pal_player_sync(const PalPlayerPose *local, PalPlayerPose *remote)
{
    PalPlayerPose seats[PAL_PLAYER_SEATS + 1];
    const unsigned visible = pal_player_sync_all(local, seats);
    const unsigned seat = pal_player_legacy_peer_seat();
    if (!(visible & (1u << seat))) return false;
    *remote = seats[seat];
    return true;
}
