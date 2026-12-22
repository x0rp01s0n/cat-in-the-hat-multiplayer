#include "cith_va_map.h"
#include "pal-player-stock.h"
#include "pal-avatar-fade.h"
#include "pal-bonus-sync.h"
#include "pal-bubble-visual.h"
#include "pal-camera.h"
#include "pal-object-qa.h"
#include "pal-enemy-pose.h"
#include "pal-house-mirror.h"
#include "pal-motion.h"
#include "pal-team.h"
#include "pal-gpu-tint.h"
#include "pal-platform.h"
#include "pal-player-tint.h"
#include "pal-profile-preview.h"
#include "pal-seat-inbox.h"
#include "pal-world-text.h"
#include "hle.h"
#include "hle_d3d8_record.h"
#include "recomp_types_simd.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

enum {
    GAMEPLAY_DRAW_RETURN = CITH_VA_000CFC09,
    HOUSE_DRAW_RETURN = CITH_VA_0015174B,
    HOUSE_WORLD_EFFECTS_RETURN = CITH_VA_0015185D,
    MODEL_INDEXED_DRAW_RETURN = CITH_VA_000E85F2, STATIC_INDEXED_DRAW_RETURN = CITH_VA_0011D0EA,
    TRAVERSAL_DRAW = CITH_VA_00262BEC, TRAVERSAL_BUBBLE_FLAGS = CITH_VA_00292954, TRAVERSAL_BUBBLE_CENTER = CITH_VA_00292920,
    TRAVERSAL_BUBBLE_WIDTH = CITH_VA_00292944, TRAVERSAL_BUBBLE_HEIGHT = CITH_VA_00292948,
    CAT_STATES = CITH_VA_002C3AA0, CAT_STATE_COUNT = 0x04, CAT_STATE_CURRENT = 0x0C, ZIPLINE_STATE = 6,
    ACTIVE_HOOK = CITH_VA_00315570, HOOK_LIST = CITH_VA_00315574, HOOK_TYPE = 7,
    ACTIVE_ROCKET = CITH_VA_00262C50, ROCKET_LIST = CITH_VA_002DA5F4, ROCKET_TYPE = 12,
    ACTOR_TYPE = 0x50, ACTOR_MODEL = 0x100, ACTOR_DRAW_RETURN = CITH_VA_0003D942, HOOK_MODEL_SIZE = 0x9C,
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90,
    HOUSE_LEVEL = 1,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84, EXIT_STATE = CITH_VA_002A0070,
    COLOR_QUEUE_COUNT = CITH_VA_002C8BB4, CAMERA_VIEW = CITH_VA_002C52E0, CAMERA_WORLD = CITH_VA_002C54C0,
    MODEL_SIZE = 0xA0, MODEL_RESOURCE = 0x04, MODEL_CLIP = 0x08, MODEL_BLEND_FLAGS = 0x10,
    MODEL_OVERRIDE_COUNT = 0x48, MODEL_OVERRIDES = 0x4C, MODEL_FRACTION = 0x54, MODEL_FRAME = 0x5C,
    RESOURCE_CLIPS = 0x0C, RESOURCE_CLIP_COUNT = 0x10, CLIP_FRAME_COUNT = 0x24,
    BODY = 0, HAT, UMBRELLA, PARTS,
};

static const struct {
    uint32_t return_pc, model, matrix, traversal_return_pc, traversal_matrix;
} stock[PARTS] = {
    [BODY] = {CITH_VA_00042B4F, CITH_VA_002DD680, CITH_VA_002DD580, CITH_VA_00042B63, CITH_VA_002DD520},
    [HAT] = {CITH_VA_00042B3D, CITH_VA_002DD300, CITH_VA_002DD8C0, CITH_VA_00042B94, CITH_VA_002DD980},
    [UMBRELLA] = {CITH_VA_00042B07, CITH_VA_002DD3A0, CITH_VA_002DD940, CITH_VA_00042B82, CITH_VA_002DD940},
};

typedef struct {
    uint8_t model[MODEL_SIZE];
    float matrix[16];
} GuestPart;

static PAL_TLS PalPlayerPose *capturing;
static PAL_TLS bool mirroring_house_cat, collecting_house_tag, rescue_pose;
static PAL_TLS struct {
    uint32_t level, room;
    unsigned visible, hats, traversal_visible;
    float position[PAL_PLAYER_SEATS + 1][3];
    float hat[PAL_PLAYER_SEATS + 1][3];
    PalTraversalShell traversal[PAL_PLAYER_SEATS + 1];
} body_draws;
static PAL_TLS bool house_tag_visible;
static PAL_TLS float house_tag_anchor[3];
static PAL_TLS struct {
    bool active;
    unsigned visible;
    PalPlayerPart parts[PARTS];
} house_capture;
static PAL_TLS struct {
    unsigned valid;
    uint64_t epoch;
    float pos[PAL_PLAYER_SEATS + 1][3];
} house_squad;
static PAL_TLS unsigned house_companion_tags;
static PAL_TLS float house_companion_anchors[PAL_PLAYER_SEATS + 1][3];
static uint32_t guest_parts, guest_mounts, house_draw_matrices;

void __real_sub_000429A0(void);
void __real_sub_00055B40(void);
void __real_sub_000E5440(void);
void __real_hle_D3DDevice_DrawIndexedVertices(void);
void hle_d3d8_push_constants_sync(void);
IDirect3DDevice8 *hle_d3d8_shadow_device(void);
void hle_d3d8_shadow_apply_states(IDirect3DDevice8 *dev);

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

static bool finite_matrix(const float matrix[16])
{
    for (unsigned i = 0; i < 16; ++i)
        if (!isfinite(matrix[i])) return false;
    return true;
}

static float animation_fraction(float value)
{
    if (!isfinite(value) || value < 0.f) return 0.f;
    return value > 1.f ? 1.f : value;
}

static bool riding_zipline(void)
{
    const uint32_t states = HLE_MEM32(CAT_STATES);
    return states && HLE_MEM32(states + CAT_STATE_COUNT) > ZIPLINE_STATE &&
           HLE_MEM32(states + CAT_STATE_CURRENT) == ZIPLINE_STATE;
}

static void capture_mount(PalPlayerPose *local)
{
    const uint32_t rocket = HLE_MEM32(ACTIVE_ROCKET);
    if (rocket && read16(rocket + ACTOR_TYPE) == ROCKET_TYPE) {
        const uint32_t model = rocket + ACTOR_MODEL;
        memcpy(local->mount, HLE_PTR(rocket), sizeof local->mount);
        local->mount_kind = PAL_MOUNT_ROCKET;
        local->mount_clip = read16(model + MODEL_CLIP);
        local->mount_frame = read16(model + MODEL_FRAME);
        memcpy(&local->mount_fraction, HLE_PTR(model + MODEL_FRACTION), sizeof local->mount_fraction);
    } else if (riding_zipline()) {
        const uint32_t hook = HLE_MEM32(ACTIVE_HOOK);
        if (hook && read16(hook + ACTOR_TYPE) == HOOK_TYPE)
            memcpy(local->mount, HLE_PTR(hook), sizeof local->mount);
    }
}

static void remember_body_draw(unsigned seat, const float position[3])
{
    if (!seat || seat > PAL_PLAYER_SEATS ||
        !isfinite(position[0]) || !isfinite(position[1]) || !isfinite(position[2])) return;
    memcpy(body_draws.position[seat], position, sizeof body_draws.position[seat]);
    body_draws.visible |= 1u << seat;
}

bool pal_player_stock_render_seat_position(uint32_t level, uint32_t room, unsigned seat, float out[3])
{
    if (!seat || seat > PAL_PLAYER_SEATS || body_draws.level != level || body_draws.room != room ||
        !(body_draws.visible & (1u << seat))) return false;
    memcpy(out, body_draws.position[seat], sizeof body_draws.position[seat]);
    return true;
}

bool pal_player_stock_render_position(uint32_t level, uint32_t room, unsigned side, float out[3])
{
    if (side > 1) return false;
    return pal_player_stock_render_seat_position(level, room,
        side ? pal_player_legacy_peer_seat() : pal_player_local_seat(), out);
}

bool pal_player_stock_tag_anchor(uint32_t level, uint32_t room, unsigned seat, float out[3])
{
    if (!pal_player_stock_render_seat_position(level, room, seat, out)) return false;
    if (body_draws.hats & (1u << seat)) {
        memcpy(out, body_draws.hat[seat], sizeof body_draws.hat[seat]);
        out[1] += 440.f;
    } else out[1] += 2450.f;
    return true;
}

unsigned pal_player_stock_render_traversal(uint32_t level, uint32_t room,
                                          PalTraversalShell out[PAL_PLAYER_SEATS + 1])
{
    if (body_draws.level != level || body_draws.room != room || !body_draws.traversal_visible) return 0;
    memcpy(out, body_draws.traversal, sizeof body_draws.traversal);
    return body_draws.traversal_visible;
}

void __wrap_sub_00055B40(void)
{
    if (!capturing && !mirroring_house_cat && !collecting_house_tag && !house_capture.active) {
        if (!pal_enemy_pose_draw(__real_sub_00055B40)) __real_sub_00055B40();
        return;
    }

    const uint32_t caller = HLE_MEM32(g_esp);
    const uint32_t model = HLE_ARG(0), matrix = HLE_ARG(1);
    for (unsigned part = 0; part < PARTS; ++part) {
        if (model != stock[part].model) continue;
        const bool normal = caller == stock[part].return_pc && matrix == stock[part].matrix;
        const bool alternate = caller == stock[part].traversal_return_pc && matrix == stock[part].traversal_matrix;
        if (!normal && !alternate) continue;
        if (mirroring_house_cat || collecting_house_tag || house_capture.active) {
            uint32_t draw_matrix = matrix;
            const uint32_t arg = g_esp + 8;
            if (mirroring_house_cat) {
                draw_matrix = house_draw_matrices + part * 16 * sizeof(float);
                const uint32_t local_body = normal ? stock[BODY].matrix : stock[BODY].traversal_matrix;
                if (part != BODY)
                    pal_motion_rebase_rigid(HLE_PTR(draw_matrix), HLE_PTR(matrix),
                                           HLE_PTR(local_body), HLE_PTR(house_draw_matrices));
                /* The color queue keeps the matrix pointer until the House draw flush. */
                HLE_MEM32(arg) = draw_matrix;
            }
            const uint32_t before = HLE_MEM32(COLOR_QUEUE_COUNT);
            __real_sub_00055B40();
            if (mirroring_house_cat) HLE_MEM32(arg) = matrix;
            if (before != HLE_MEM32(COLOR_QUEUE_COUNT)) {
                if (collecting_house_tag && (part == HAT || (part == BODY && !house_tag_visible))) {
                    memcpy(house_tag_anchor, HLE_PTR(draw_matrix + 0x30), sizeof house_tag_anchor);
                    house_tag_anchor[1] += part == HAT ? 440.f : 2450.f;
                    house_tag_visible = true;
                }
                if (house_capture.active) {
                    PalPlayerPart *sample = &house_capture.parts[part];
                    memcpy(sample->matrix, HLE_PTR(draw_matrix), sizeof sample->matrix);
                    sample->clip = read16(model + MODEL_CLIP);
                    sample->frame = read16(model + MODEL_FRAME);
                    memcpy(&sample->fraction, HLE_PTR(model + MODEL_FRACTION), sizeof sample->fraction);
                    sample->fraction = animation_fraction(sample->fraction);
                    if (finite_matrix(sample->matrix))
                        house_capture.visible |= 1u << part;
                }
            }
            return;
        }
        if (pal_bonus_spectating()) {
            /* Leave peer draws and all unrelated stock submissions alone. */
            g_eax = 0;
            g_esp += 4;
            return;
        }
        const uint32_t before = HLE_MEM32(COLOR_QUEUE_COUNT);
        __real_sub_00055B40();
        if (before == HLE_MEM32(COLOR_QUEUE_COUNT)) return;
        if (alternate && !rescue_pose && !(HLE_MEM32(TRAVERSAL_BUBBLE_FLAGS) & 1u) && !riding_zipline()) {
            /* The alternate body can also be submitted by effects that are local only. */
            if (part == BODY) remember_body_draw(pal_player_local_seat(), HLE_PTR(matrix + 0x30));
            return;
        }
        PalPlayerPart *sample = &capturing->parts[part];
        memcpy(sample->matrix, HLE_PTR(matrix), sizeof sample->matrix);
        sample->clip = read16(model + MODEL_CLIP);
        sample->frame = read16(model + MODEL_FRAME);
        memcpy(&sample->fraction, HLE_PTR(model + MODEL_FRACTION), sizeof sample->fraction);
        sample->fraction = animation_fraction(sample->fraction);
        if (finite_matrix(sample->matrix)) {
            capturing->visible |= 1u << part;
            if (part == BODY) remember_body_draw(pal_player_local_seat(), &sample->matrix[12]);
        } else memset(sample, 0, sizeof *sample);
        return;
    }
    __real_sub_00055B40();
}

static uint16_t clip_frames(uint32_t resource, uint16_t clip)
{
    if (!resource || clip >= read16(resource + RESOURCE_CLIP_COUNT)) return 0;
    const uint32_t clips = HLE_MEM32(resource + RESOURCE_CLIPS);
    const uint32_t entry = clips ? HLE_MEM32(clips + 4u * clip) : 0;
    return entry ? read16(entry + CLIP_FRAME_COUNT) : 0;
}

static bool queue_peer_part(unsigned seat, unsigned index, const PalPlayerPart *part)
{
    if (!finite_matrix(part->matrix)) return false;

    const uint32_t source = stock[index].model;
    const uint32_t resource = HLE_MEM32(source + MODEL_RESOURCE);
    if (index == BODY && !pal_player_stock_is_cat_body_resource(resource)) return false;
    uint16_t clip = part->clip, frame = part->frame;
    float fraction = animation_fraction(part->fraction);
    uint16_t frames = clip_frames(resource, clip);
    if (!frames) {
        clip = 0;
        frame = 0;
        fraction = 0.f;
        frames = clip_frames(resource, clip);
    }
    if (!frames) return false;
    if (frame >= frames) {
        frame = frames - 1u;
        fraction = 0.f;
    }

    if (!guest_parts) guest_parts = xbox_HeapAlloc(PAL_PLAYER_SEATS * PARTS * sizeof(GuestPart), 16);
    if (!guest_parts) return false;
    const uint32_t model = guest_parts + ((seat - 1) * PARTS + index) * sizeof(GuestPart);
    const uint32_t matrix = model + offsetof(GuestPart, matrix);
    /* Stock queues these addresses, so each part has its own retained storage. */
    memcpy(HLE_PTR(model), HLE_PTR(source), MODEL_SIZE);
    memcpy(HLE_PTR(matrix), part->matrix, sizeof part->matrix);
    write16(model + MODEL_CLIP, clip);
    write16(model + MODEL_FRAME, frame);
    memcpy(HLE_PTR(model + MODEL_FRACTION), &fraction, sizeof fraction);
    write16(model + MODEL_BLEND_FLAGS, read16(model + MODEL_BLEND_FLAGS) & ~1u);
    HLE_MEM32(model + MODEL_OVERRIDE_COUNT) = 0;
    HLE_MEM32(model + MODEL_OVERRIDES) = 0;

    const uint32_t before = HLE_MEM32(COLOR_QUEUE_COUNT), stack = g_esp;
    g_esp -= 12;
    HLE_MEM32(g_esp) = stock[index].return_pc;
    HLE_MEM32(g_esp + 4) = model;
    HLE_MEM32(g_esp + 8) = matrix;
    __real_sub_00055B40();
    g_esp = stack;
    return HLE_MEM32(COLOR_QUEUE_COUNT) != before;
}

static void queue_peer_mount(unsigned seat, const PalPlayerPose *remote)
{
    const float *transform = remote->mount;
    if (!transform[15] || !finite_matrix(transform)) return;
    uint32_t source;
    size_t model_size;
    uint16_t clip, frame = 0;
    float fraction = 0.f;
    if (remote->mount_kind == PAL_MOUNT_ROCKET) {
        /* Idle and active RocketRiders share the same local resource. */
        const uint32_t rocket = HLE_MEM32(ROCKET_LIST);
        if (!rocket || read16(rocket + ACTOR_TYPE) != ROCKET_TYPE) return;
        source = rocket + ACTOR_MODEL;
        model_size = MODEL_SIZE;
        clip = remote->mount_clip;
        frame = remote->mount_frame;
        fraction = remote->mount_fraction;
    } else {
        const uint32_t hook = HLE_MEM32(HOOK_LIST);
        if (!hook || read16(hook + ACTOR_TYPE) != HOOK_TYPE) return;
        source = hook + ACTOR_MODEL;
        model_size = HOOK_MODEL_SIZE;
        /* Both frames of the native riding clip have the same transform. */
        clip = 1;
    }
    const uint32_t resource = HLE_MEM32(source + MODEL_RESOURCE);
    if (!resource) return;
    if (!guest_mounts) guest_mounts = xbox_HeapAlloc(PAL_PLAYER_SEATS * sizeof(GuestPart), 16);
    if (!guest_mounts) return;
    const uint32_t model = guest_mounts + (seat - 1) * sizeof(GuestPart);
    const uint32_t matrix = model + offsetof(GuestPart, matrix);
    memset(HLE_PTR(model), 0, MODEL_SIZE);
    memcpy(HLE_PTR(model), HLE_PTR(source), model_size);
    memcpy(HLE_PTR(matrix), transform, sizeof(float) * 16);
    const uint16_t frames = clip_frames(resource, clip);
    if (frames) {
        if (frame >= frames) {
            frame = frames - 1u;
            fraction = 0.f;
        }
        write16(model + MODEL_CLIP, clip);
        write16(model + MODEL_FRAME, frame);
        memcpy(HLE_PTR(model + MODEL_FRACTION), &fraction, sizeof fraction);
        write16(model + MODEL_BLEND_FLAGS, read16(model + MODEL_BLEND_FLAGS) & ~1u);
    }
    HLE_MEM32(model + MODEL_OVERRIDE_COUNT) = 0;
    HLE_MEM32(model + MODEL_OVERRIDES) = 0;
    const uint32_t stack = g_esp;
    g_esp -= 12;
    HLE_MEM32(g_esp) = ACTOR_DRAW_RETURN;
    HLE_ARG(0) = model;
    HLE_ARG(1) = matrix;
    __real_sub_00055B40();
    g_esp = stack;
}

static void draw_peer(unsigned seat, PalPlayerPose *remote)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    uint32_t drawn = 0;
    if ((remote->visible & (1u << BODY)) && queue_peer_part(seat, BODY, &remote->parts[BODY])) {
        drawn |= 1u << BODY;
        remember_body_draw(seat, &remote->parts[BODY].matrix[12]);
        pal_avatar_fade_peer(seat, body_draws.position[seat]);
        if (remote->traversal.half_width > 0.f) {
            body_draws.traversal[seat] = remote->traversal;
            body_draws.traversal_visible |= 1u << seat;
        }
        for (unsigned i = HAT; i < PARTS; ++i) {
            if ((remote->visible & (1u << i)) && queue_peer_part(seat, i, &remote->parts[i])) {
                drawn |= 1u << i;
                if (i == HAT) {
                    memcpy(body_draws.hat[seat], &remote->parts[i].matrix[12], sizeof body_draws.hat[seat]);
                    body_draws.hats |= 1u << seat;
                }
            }
        }
        queue_peer_mount(seat, remote);
    }
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    if (drawn) {
        remote->visible = drawn;
        pal_player_trace_remote(seat, remote);
    }
}

static void draw_house_companions(void)
{
    house_companion_tags = 0;
    const char *dir = getenv("CITH_SESSION_DIR");
    if (!dir || !*dir || !(house_capture.visible & (1u << BODY))) return;
    if (HLE_MEM32(CURRENT_LEVEL) != HOUSE_LEVEL || HLE_MEM32(EXIT_STATE) ||
        HLE_MEM32(RELOAD_PENDING) || HLE_MEM32(EXIT_PROCESSING)) return;
    if (!pal_player_stock_is_cat_body_resource(HLE_MEM32(stock[BODY].model + MODEL_RESOURCE))) return;

    const unsigned local = pal_player_local_seat();
    if (!local || local > PAL_PLAYER_SEATS) return;

    const uint64_t epoch = pal_session_epoch();
    if (house_squad.epoch != epoch) {
        house_squad.epoch = epoch;
        house_squad.valid = 0;
    }

    unsigned seats[PAL_PLAYER_SEATS];
    unsigned count = 0;
    for (unsigned s = 2; s <= PAL_PLAYER_SEATS; ++s) {
        if (s == local || pal_seat_generation(s) != 0)
            seats[count++] = s;
    }
    if (!count) {
        house_squad.valid = 0;
        return;
    }

    /* Camera-relative horizontal basis so companions always fan out in a Fortnite-lobby
     * V-formation behind the lead Cat and never block the camera or the Host Cat. */
    const float *lead = house_capture.parts[BODY].matrix;
    const float *cam = HLE_PTR(CAMERA_WORLD);
    float away_x = lead[12] - cam[12], away_z = lead[14] - cam[14];
    float away_len = sqrtf(away_x * away_x + away_z * away_z);
    if (away_len > 1.f && isfinite(away_len)) {
        away_x /= away_len;
        away_z /= away_len;
    } else {
        away_x = -lead[8];
        away_z = -lead[10];
        away_len = sqrtf(away_x * away_x + away_z * away_z);
        if (away_len > 1e-4f && isfinite(away_len)) { away_x /= away_len; away_z /= away_len; }
        else { away_x = 0.f; away_z = 1.f; }
    }
    float right_x = cam[0], right_z = cam[2];
    float right_len = sqrtf(right_x * right_x + right_z * right_z);
    if (right_len > 1e-4f && isfinite(right_len)) {
        right_x /= right_len;
        right_z /= right_len;
    } else {
        right_x = -away_z;
        right_z = away_x;
    }

    static const float slot_offsets[7][2] = {
        { -900.f,  650.f},
        {  900.f,  650.f},
        {-1700.f, 1200.f},
        { 1700.f, 1200.f},
        {    0.f, 1350.f},
        { -950.f, 1850.f},
        {  950.f, 1850.f},
    };

    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    unsigned still_valid = 0;

    for (unsigned k = 0; k < count && k < 7; ++k) {
        const unsigned seat = seats[k];
        const float target[3] = {
            lead[12] + right_x * slot_offsets[k][0] + away_x * slot_offsets[k][1],
            lead[13],
            lead[14] + right_z * slot_offsets[k][0] + away_z * slot_offsets[k][1],
        };
        float *pos = house_squad.pos[seat];
        const bool had = (house_squad.valid & (1u << seat)) != 0;
        const float dx = target[0] - pos[0], dy = target[1] - pos[1], dz = target[2] - pos[2];
        const float dist2 = dx * dx + dy * dy + dz * dz;
        if (!had || !isfinite(dist2) || dist2 > 4500.f * 4500.f) {
            memcpy(pos, target, sizeof target);
        } else {
            pos[0] += dx * 0.14f;
            pos[1] += dy * 0.35f;
            pos[2] += dz * 0.14f;
        }
        still_valid |= 1u << seat;

        PalPlayerPart body_part = house_capture.parts[BODY];
        body_part.matrix[12] = pos[0];
        body_part.matrix[13] = pos[1];
        body_part.matrix[14] = pos[2];
        if (!queue_peer_part(seat, BODY, &body_part)) continue;

        bool has_hat = false;
        for (unsigned p = HAT; p < PARTS; ++p) {
            if (!(house_capture.visible & (1u << p))) continue;
            PalPlayerPart sub = house_capture.parts[p];
            pal_motion_rebase_rigid(sub.matrix, house_capture.parts[p].matrix,
                                    lead, body_part.matrix);
            if (queue_peer_part(seat, p, &sub) && p == HAT) {
                memcpy(house_companion_anchors[seat], &sub.matrix[12], sizeof house_companion_anchors[seat]);
                house_companion_anchors[seat][1] += 440.f;
                has_hat = true;
            }
        }
        if (!has_hat) {
            memcpy(house_companion_anchors[seat], pos, sizeof house_companion_anchors[seat]);
            house_companion_anchors[seat][1] += 2450.f;
        }
        house_companion_tags |= 1u << seat;
    }

    house_squad.valid = still_valid;
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

void __wrap_sub_000429A0(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    if (caller == HOUSE_DRAW_RETURN) {
        house_tag_visible = false;
        house_companion_tags = 0;
        collecting_house_tag = pal_house_draws_host() || (pal_player_sync_enabled() && pal_player_local_seat() == 1);
        house_capture.active = pal_player_sync_enabled();
        house_capture.visible = 0;
        float local_cat[16];
        if (pal_house_draw_cat_begin(local_cat)) {
            if (!house_draw_matrices) house_draw_matrices = xbox_HeapAlloc(PARTS * sizeof local_cat, 16);
            if (house_draw_matrices)
                memcpy(HLE_PTR(house_draw_matrices), HLE_PTR(stock[BODY].matrix), sizeof local_cat);
            pal_house_draw_cat_end(local_cat);
            mirroring_house_cat = house_draw_matrices != 0;
        }
        __real_sub_000429A0();
        mirroring_house_cat = collecting_house_tag = false;
        house_capture.active = false;
        if (pal_player_sync_enabled())
            draw_house_companions();
        return;
    }
    if (caller != GAMEPLAY_DRAW_RETURN) {
        __real_sub_000429A0();
        return;
    }
    body_draws.visible = 0;
    body_draws.hats = 0;
    body_draws.traversal_visible = 0;
    if (!pal_player_sync_enabled()) {
        pal_avatar_fade_begin(0, 0, NULL, NULL, 0);
        __real_sub_000429A0();
        return;
    }

    const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    if (level < 3 || level >= 47 || room >= 8 ||
        HLE_MEM32(EXIT_STATE) || HLE_MEM32(RELOAD_PENDING) || HLE_MEM32(EXIT_PROCESSING)) {
        pal_avatar_fade_begin(0, 0, NULL, NULL, 0);
        pal_player_suspend();
        __real_sub_000429A0();
        return;
    }

    body_draws.level = level;
    body_draws.room = room;
    PalPlayerPose local = {.level = level, .room = room}, remote[PAL_PLAYER_SEATS + 1];
    capturing = &local;
    rescue_pose = pal_team_stock_float_pose();
    const uint32_t draw = HLE_MEM32(TRAVERSAL_DRAW);
    if (rescue_pose) HLE_MEM32(TRAVERSAL_DRAW) = 1;
    __real_sub_000429A0();
    if ((local.visible & (1u << BODY)) && !rescue_pose) capture_mount(&local);
    if (rescue_pose) HLE_MEM32(TRAVERSAL_DRAW) = draw;
    rescue_pose = false;
    capturing = NULL;
    if (!(local.visible & (1u << BODY))) local.visible = 0;
    const float *game_camera = pal_object_qa_game_camera();
    if (local.visible && pal_camera_valid(game_camera))
        memcpy(local.camera, game_camera, sizeof local.camera);
    if (local.visible && (HLE_MEM32(TRAVERSAL_BUBBLE_FLAGS) & 1u)) {
        memcpy(local.traversal.center, HLE_PTR(TRAVERSAL_BUBBLE_CENTER), sizeof local.traversal.center);
        memcpy(&local.traversal.half_width, HLE_PTR(TRAVERSAL_BUBBLE_WIDTH), sizeof(float));
        memcpy(&local.traversal.half_height, HLE_PTR(TRAVERSAL_BUBBLE_HEIGHT), sizeof(float));
    }
    const uint64_t now = pal_monotonic_ms();
    pal_avatar_fade_begin(level, room, HLE_PTR(CAMERA_VIEW),
                          local.visible ? body_draws.position[pal_player_local_seat()] : NULL, now);
    const unsigned visible = pal_player_sync_all(&local, remote);
    for (unsigned seat = 1; seat <= PAL_PLAYER_SEATS; ++seat)
        if (visible & (1u << seat)) draw_peer(seat, &remote[seat]);
}

static unsigned model_seat(uint32_t model, unsigned *part, bool *is_stock)
{
    if (is_stock) *is_stock = false;
    for (unsigned i = 0; i < PARTS; ++i) {
        if (model == stock[i].model) {
            *part = i;
            if (is_stock) *is_stock = true;
            return pal_player_local_seat();
        }
    }
    if (guest_parts && model >= guest_parts) {
        const uint32_t offset = model - guest_parts;
        if (offset >= PAL_PLAYER_SEATS * PARTS * sizeof(GuestPart) || offset % sizeof(GuestPart)) return 0;
        const unsigned index = offset / sizeof(GuestPart);
        *part = index % PARTS;
        return index / PARTS + 1;
    }
    return 0;
}

void __wrap_sub_000E5440(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_000E5440();
    if (caller == HOUSE_WORLD_EFFECTS_RETURN) {
        if (house_tag_visible) {
            house_tag_visible = false;
            pal_player_tag_draw_seat(1, house_tag_anchor, true);
        }
        if (house_companion_tags) {
            const unsigned tags = house_companion_tags;
            house_companion_tags = 0;
            for (unsigned seat = 2; seat <= PAL_PLAYER_SEATS; ++seat) {
                if (tags & (1u << seat))
                    pal_player_tag_draw_seat(seat, house_companion_anchors[seat], true);
            }
        }
    }
}

void __wrap_hle_D3DDevice_DrawIndexedVertices(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL);
    const bool model_draw = caller == MODEL_INDEXED_DRAW_RETURN;
    if ((model_draw || caller == STATIC_INDEXED_DRAW_RETURN) && !hle_d3d8_interp_rec && !hle_d3d8_defer_on()) {
        const uint32_t model = HLE_MEM32(g_ebp + 8);
        unsigned part = 0, palette = 0;
        bool is_stock_model = false;
        float height = 0.f;
        const bool preview = model_draw && pal_profile_preview_part(model, &part, &palette, &height);
        const bool gameplay = !preview && (level >= 3 || level == HOUSE_LEVEL) && pal_player_sync_enabled();
        const unsigned seat = gameplay && model_draw ? model_seat(model, &part, &is_stock_model) : 0;
        if (seat && (part != BODY || pal_player_stock_is_cat_body_resource(HLE_MEM32(model + MODEL_RESOURCE))))
            palette = pal_player_color((level == HOUSE_LEVEL && is_stock_model) ? 1 : seat);
        const unsigned mask = palette ? pal_player_material_mask(palette, part, read16(g_ebp - 436)) : 0;
        const unsigned carrier = gameplay && !seat ? pal_bubble_stock_carrier_seat(model) : 0;
        float opacity = level == HOUSE_LEVEL ? 1.f
            : carrier ? pal_avatar_carry_opacity(carrier) : seat ? pal_avatar_opacity(seat) : 1.f;
        if (gameplay && !seat && !carrier && guest_mounts && model >= guest_mounts) {
            const uint32_t offset = model - guest_mounts;
            if (offset < PAL_PLAYER_SEATS * sizeof(GuestPart) && !(offset % sizeof(GuestPart)))
                opacity = pal_avatar_opacity(offset / sizeof(GuestPart) + 1);
        }
        if (mask || opacity < 1.f) {
            /* Flush earlier guest draws before binding the Cat's material or fade. */
            hle_d3d8_push_constants_sync();
            IDirect3DDevice8 *dev = hle_d3d8_shadow_device();
            if (mask) {
                const float *matrix = HLE_PTR(HLE_MEM32(g_ebp + 12));
                const float *camera = HLE_PTR(CAMERA_WORLD);
                float eye[4] = {0, 0, 1, preview ? 0.f : 1.f};
                const float ray[3] = {preview ? 0.f : camera[12] - matrix[12],
                    preview ? 0.f : camera[13] - matrix[13], preview ? 1.f : camera[14] - matrix[14]};
                for (unsigned i = 0; i < 3; ++i)
                    eye[i] = matrix[4*i] * ray[0] + matrix[4*i+1] * ray[1] + matrix[4*i+2] * ray[2];
                D3DVIEWPORT8 vp;
                if (!preview && dev && SUCCEEDED(dev->lpVtbl->GetViewport(dev, &vp))) height = (float)vp.Height;
                pal_gpu_material_set(palette, mask, eye, height);
            }
            DWORD depth_write = 0;
            bool fading = false;
            if (opacity < 1.f && dev && pal_gpu_avatar_fade_begin(opacity)) {
                fading = true;
                hle_d3d8_shadow_apply_states(dev);
                if (FAILED(dev->lpVtbl->GetRenderState(dev, D3DRS_ZWRITEENABLE, &depth_write)) ||
                    (depth_write && FAILED(host_SetRenderState(dev, D3DRS_ZWRITEENABLE, 0)))) depth_write = 0;
            }
            __real_hle_D3DDevice_DrawIndexedVertices();
            if (fading) pal_gpu_avatar_fade_end();
            if (depth_write) host_SetRenderState(dev, D3DRS_ZWRITEENABLE, depth_write);
            if (mask) pal_gpu_material_set(0, 0, NULL, 0.f);
            return;
        }
    }
    __real_hle_D3DDevice_DrawIndexedVertices();
}
