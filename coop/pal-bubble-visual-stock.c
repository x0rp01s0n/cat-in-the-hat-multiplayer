#include "cith_va_map.h"
#include "pal-avatar-fade.h"
#include "pal-boss.h"
#include "pal-bubble-visual.h"
#include "pal-env.h"
#include "pal-enemy-capture-stock.h"
#include "pal-goo-stock.h"
#include "pal-platform.h"
#include "pal-sprite.h"
#include "hle.h"
#include "recomp_types_simd.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    UPDATE_RETURN = CITH_VA_000D9EE5, BOSS_ONE_UPDATE_RETURN = CITH_VA_000701C1,
    BOSS_TWO_UPDATE_RETURN = CITH_VA_00069761, BOSS_THREE_UPDATE_RETURN = CITH_VA_0006C874,
    DRAW_RETURN = CITH_VA_000CFCBE, CARRY_DRAW_RETURN = CITH_VA_000CFC0E,
    CARRY_MODEL_RETURN = CITH_VA_000C887C, MODEL_QUEUE_COUNT = CITH_VA_002C8BB4,
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90,
    PLAY_MODE = CITH_VA_00262BD8, ATTRACT_MODE = 3, EXIT_STATE = CITH_VA_002A0070,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84, DEATH_PENDING = CITH_VA_00262EE0,
    BUBBLE_TEXTURE = CITH_VA_0026300C, OFFSET_X = CITH_VA_00295FD8, OFFSET_Y = CITH_VA_00296010,
    FLOATING_BOB = CITH_VA_00295FF4,
    SHOT = 0, FLOATING = 1, CARRIED = 2,
    SHOT_BASE = CITH_VA_00295360, SHOT_STRIDE = 0x214,
    LOADED_BASE = CITH_VA_00292980, LOADED_STRIDE = 0x264, LOADED_PROXY = 0x1D4,
    FLOAT_BASE = CITH_VA_00293800, FLOAT_STRIDE = 0x230,
    CARRY_BASE = CITH_VA_00296DE0, CARRY_PAYLOAD = CITH_VA_00296FCC,
    CENTER = 0x30, WIDTH = 0x1D0, LIFE = 0x1D4, FLOAT_PAYLOAD = 0x1EC, AUTHORED_ID = 0x54,
    LIVE_ENEMIES = CITH_VA_00318BA4, RETIRED_ENEMIES = CITH_VA_00318C24, ENEMY_MODEL_TEMPLATES = CITH_VA_00318B40, ENEMY_MODEL_COUNT = 25,
    NEXT_ACTOR = 0xFC, ACTOR_MODEL = 0x100, CAPTURED_PHASE = 1, MAX_ENEMIES = 8 * 512,
    MODEL_SIZE = 0xA0, STATIC_MODEL = 2, MODEL_RESOURCE = 0x04, MODEL_CLIP = 0x08, MODEL_BLEND_FLAGS = 0x10,
    MODEL_OVERRIDE_COUNT = 0x48, MODEL_OVERRIDES = 0x4C, MODEL_FRACTION = 0x54, MODEL_FRAME = 0x5C,
    MODEL_RADIUS = 0x80, MODEL_SCALE_PTR = 0x90,
    RESOURCE_CLIPS = 0x0C, RESOURCE_CLIP_COUNT = 0x10, CLIP_FRAME_COUNT = 0x24,
};

void __real_sub_000C7EB0(void);
void __real_sub_00123F50(void);
void __real_sub_000C85A0(void);
void __real_sub_00055B40(void);

typedef struct {
    struct recomp_cpu cpu;
    RecompXmm xmm[8];
} GuestState;

static uint32_t carried_render[PAL_BUBBLE_VISUAL_SEATS + 1];

unsigned pal_bubble_stock_carrier_seat(uint32_t model)
{
    if (model)
        for (unsigned seat = 1; seat <= PAL_BUBBLE_VISUAL_SEATS; ++seat)
            if (carried_render[seat] == model) return seat;
    return 0;
}

static struct {
    PalBubbleVisualReplica replicas[PAL_BUBBLE_VISUAL_REPLICAS];
    uint32_t level, room;
    unsigned count;
    bool ready;
} draw_frame;

static void sample_draw_frame(uint32_t level, uint32_t room)
{
    draw_frame.count = 0;
    draw_frame.level = level;
    draw_frame.room = room;
    draw_frame.ready = true;
    const uint64_t now = pal_monotonic_ms();
    if (!now) return;
    draw_frame.count = pal_bubble_visual_replicas(level, room, draw_frame.replicas, now);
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

static uint16_t guest_u16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static void guest_put_u16(uint32_t address, uint16_t value)
{
    memcpy(HLE_PTR(address), &value, sizeof value);
}

static float guest_float(uint32_t address)
{
    float value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static bool project_shell(const PalBubbleVisualRow *row, const float offsets[2], float bob, float view[3])
{
    if (!(row->radius > 0.f) || !isfinite(row->radius)) return false;
    float center[] = {row->xyz[0], row->xyz[1], row->xyz[2]};
    if (row->kind == FLOATING) center[1] += bob;
    if (!pal_sprite_project(center, view)) return false;
    view[0] += offsets[0];
    view[1] += offsets[1];
    return isfinite(view[0]) && isfinite(view[1]);
}

static bool gameplay(uint32_t *level, uint32_t *room)
{
    if (HLE_MEM32(PLAY_MODE) == ATTRACT_MODE || HLE_MEM32(EXIT_STATE) ||
        HLE_MEM32(RELOAD_PENDING) || HLE_MEM32(EXIT_PROCESSING))
        return false;
    *level = HLE_MEM32(CURRENT_LEVEL);
    *room = HLE_MEM32(CURRENT_ROOM);
    /* Stock arena initialization sets this flag even while both Cats are alive. */
    if (HLE_MEM32(DEATH_PENDING) && !pal_boss_level(*level)) return false;
    return *level >= 3 && *level < 47 && *room < 8 && pal_bubble_visual_enabled(*level, *room);
}

static unsigned sample_pool(PalBubbleVisualRow *out, unsigned kind, uint32_t base,
                            unsigned count, unsigned stride, uint32_t room)
{
    const bool loaded = base == LOADED_BASE;
    unsigned n = 0;
    for (unsigned slot = 0; slot < count; ++slot) {
        const uint32_t object = base + slot * stride;
        /* Loaded shots own a proxy, not the float lifetime used by the other pools. */
        if (loaded ? !HLE_MEM32(object + LOADED_PROXY) : !(guest_float(object + LIFE) > 0.f)) continue;
        PalBubbleVisualRow row = {.kind = kind, .slot = slot + (loaded ? PAL_BUBBLE_EMPTY_SLOTS : 0)};
        memcpy(row.xyz, HLE_PTR(object + CENTER), sizeof row.xyz);
        row.radius = 1.5f * guest_float(object + WIDTH);
        if (kind == FLOATING || kind == CARRIED) {
            const uint32_t actor = HLE_MEM32(kind == CARRIED ? CARRY_PAYLOAD : object + FLOAT_PAYLOAD);
            const uint16_t machine = pal_goo_stock_source(actor);
            const uint16_t loose = machine ? 0 : pal_loose_goo_id(actor);
            PalEnemyIdentity identity;
            if (machine) row.authored_id = PAL_BUBBLE_GOO_TAG | machine;
            else if (loose) row.authored_id = PAL_BUBBLE_LOOSE_GOO_TAG | loose;
            else if (actor && pal_enemy_authored_combat(actor, &identity) && identity.room == room)
                row.authored_id = guest_u16(actor + AUTHORED_ID);
        }
        if (row.radius > 0.f && isfinite(row.radius) && isfinite(row.xyz[0]) &&
            isfinite(row.xyz[1]) && isfinite(row.xyz[2]))
            out[n++] = row;
    }
    return n;
}

void __wrap_sub_000C7EB0(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_000C7EB0();
    /* Campaign rooms and the three arena loops update the same bubble pools. */
    switch (caller) {
    case UPDATE_RETURN:
    case BOSS_ONE_UPDATE_RETURN:
    case BOSS_TWO_UPDATE_RETURN:
    case BOSS_THREE_UPDATE_RETURN:
        break;
    default:
        return;
    }
    uint32_t level, room;
    if (!gameplay(&level, &room)) return;

    PalBubbleVisualRow rows[PAL_BUBBLE_VISUAL_ROWS];
    unsigned count = sample_pool(rows, SHOT, SHOT_BASE, PAL_BUBBLE_EMPTY_SLOTS, SHOT_STRIDE, room);
    count += sample_pool(rows + count, SHOT, LOADED_BASE,
                         PAL_BUBBLE_SHOT_SLOTS - PAL_BUBBLE_EMPTY_SLOTS, LOADED_STRIDE, room);
    count += sample_pool(rows + count, FLOATING, FLOAT_BASE, PAL_BUBBLE_FLOAT_SLOTS, FLOAT_STRIDE, room);
    count += sample_pool(rows + count, CARRIED, CARRY_BASE, 1, 0, room);
    pal_bubble_visual_capture(rows, count);
}

static uint32_t carry_model(uint16_t authored_id, uint32_t room, unsigned *model)
{
    /* A visual-only spectator may still have the original Roamer in its live list. */
    const uint32_t lists[] = {RETIRED_ENEMIES, LIVE_ENEMIES};
    for (unsigned list = 0; list < sizeof lists / sizeof *lists; ++list) {
        uint32_t actor = HLE_MEM32(lists[list]);
        for (unsigned i = 0; actor && i < MAX_ENEMIES; ++i, actor = HLE_MEM32(actor + NEXT_ACTOR)) {
            PalEnemyIdentity identity;
            if (guest_u16(actor + AUTHORED_ID) != authored_id || !pal_enemy_authored_combat(actor, &identity) ||
                identity.room != room || (!list && identity.phase != CAPTURED_PHASE)) continue;
            *model = identity.model;
            const uint32_t template = *model < ENEMY_MODEL_COUNT ? HLE_MEM32(ENEMY_MODEL_TEMPLATES + 4 * *model) : 0;
            return template ? template : actor + ACTOR_MODEL;
        }
    }
    return 0;
}

static bool has_clip(uint32_t resource, unsigned clip)
{
    if (!resource || clip >= guest_u16(resource + RESOURCE_CLIP_COUNT)) return false;
    const uint32_t clips = HLE_MEM32(resource + RESOURCE_CLIPS);
    const uint32_t entry = clips ? HLE_MEM32(clips + 4 * clip) : 0;
    return entry && guest_u16(entry + CLIP_FRAME_COUNT);
}

static const char *queue_carry_model(uint32_t source, const PalBubbleVisualReplica *replica)
{
    const PalBubbleVisualRow *row = &replica->row;
    if (!source) return "no-local-payload";
    const uint32_t resource = HLE_MEM32(source + MODEL_RESOURCE);
    if (!resource) return "no-model-resource";
    const bool animated = HLE_MEM32(source) != STATIC_MODEL;
    uint16_t clip = 0;
    if (animated) {
        clip = has_clip(resource, 3) ? 3 : 0;
        if (!clip && !has_clip(resource, clip)) return "no-model-clip";
    }

    const float radius = guest_float(source + MODEL_RADIUS);
    const float scale = radius > 0.f ? 400.f / radius : 0.5f;
    const float bob = guest_float(FLOATING_BOB);
    const float matrix[] = {scale, 0, 0, 0, 0, scale, 0, 0, 0, 0, scale, 0,
                            row->xyz[0], row->xyz[1] + bob, row->xyz[2], 1};
    if (!isfinite(scale) || !(scale > 0.f) || !isfinite(matrix[13])) return "invalid-transform";

    uint32_t *storage = &carried_render[replica->seat];
    if (!*storage) *storage = xbox_HeapAlloc(MODEL_SIZE + sizeof matrix, 16);
    const uint32_t render = *storage;
    if (!render) return "no-render-storage";
    const uint32_t transform = render + MODEL_SIZE;
    /* The queue retains both addresses. Give each visible carrier its own copy. */
    memcpy(HLE_PTR(render), HLE_PTR(source), MODEL_SIZE);
    memcpy(HLE_PTR(transform), matrix, sizeof matrix);
    /* Stock's type-2 bubble models do not have a skeletal clip table. */
    if (animated) {
        guest_put_u16(render + MODEL_CLIP, clip);
        guest_put_u16(render + MODEL_FRAME, 0);
        guest_put_u16(render + MODEL_BLEND_FLAGS, guest_u16(render + MODEL_BLEND_FLAGS) & ~1u);
        HLE_MEM32(render + MODEL_FRACTION) = 0;
    }
    HLE_MEM32(render + MODEL_OVERRIDE_COUNT) = 0;
    HLE_MEM32(render + MODEL_OVERRIDES) = 0;
    HLE_MEM32(render + MODEL_SCALE_PTR) = 0; /* Scale already in the private matrix. */

    const uint32_t before = HLE_MEM32(MODEL_QUEUE_COUNT), stack = g_esp;
    g_esp -= 12;
    HLE_MEM32(g_esp) = CARRY_MODEL_RETURN;
    HLE_ARG(0) = render;
    HLE_ARG(1) = transform;
    __real_sub_00055B40();
    g_esp = stack;
    return HLE_MEM32(MODEL_QUEUE_COUNT) != before ? NULL : "not-enqueued";
}

static void report_carry_fallback(const char *reason, uint32_t level, uint32_t room,
                                  const PalBubbleVisualReplica *replica)
{
    typedef struct { const char *reason; uint32_t level, room; unsigned id; } Fallback;
    static Fallback previous[PAL_BUBBLE_VISUAL_SEATS + 1];
    Fallback *last = &previous[replica->seat];
    const unsigned id = replica->row.authored_id;
    if (reason == last->reason && level == last->level && room == last->room && id == last->id)
        return;
    *last = (Fallback){reason, level, room, id};
    const char *trace = reason ? PAL_ENV(BUBBLE_TRACE) : NULL;
    if (trace && !strcmp(trace, "1"))
        fprintf(stderr, "coop bubbles: shell-only carry reason=%s id=0x%04x level=%u room=%u sequence=%u\n",
                reason, id, level, room, replica->sequence);
}

void __wrap_sub_000C85A0(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_000C85A0();
    uint32_t level, room;
    if (caller != CARRY_DRAW_RETURN) return;
    draw_frame.ready = false;
    if (!gameplay(&level, &room)) return;

    /* The later shell pass uses the exact same interpolated position. */
    sample_draw_frame(level, room);
    const float offsets[] = {50.f * guest_float(OFFSET_X), 50.f * guest_float(OFFSET_Y)};
    for (unsigned i = 0; i < draw_frame.count; ++i) {
        const PalBubbleVisualReplica *replica = &draw_frame.replicas[i];
        const PalBubbleVisualRow *row = &replica->row;
        if (row->kind != CARRIED) continue;

        /* Shell-only carries still participate in the fade. */
        const GuestState projected_from = save_guest();
        float view[3];
        if (project_shell(row, offsets, 0.f, view))
            pal_avatar_fade_carry(replica->seat, view, row->radius);
        restore_guest(&projected_from);

        if (row->authored_id & PAL_BUBBLE_GOO_TAG) continue;
        if (!row->authored_id) {
            report_carry_fallback("no-authored-tag", level, room, replica);
            continue;
        }
        unsigned model = 0;
        const uint32_t source = row->authored_id & PAL_BUBBLE_LOOSE_GOO_TAG
            ? pal_loose_goo_model(row->authored_id & ~PAL_BUBBLE_LOOSE_GOO_TAG)
            : carry_model(row->authored_id, room, &model);
        const GuestState saved = save_guest();
        const char *reason = queue_carry_model(source, replica);
        restore_guest(&saved);
        report_carry_fallback(reason, level, room, replica);
        if (!reason) pal_bubble_visual_payload_drawn(replica, model);
    }
}

static void draw_replicas(uint32_t texture, const PalBubbleVisualReplica *replicas, unsigned count)
{
    const float offsets[] = {50.f * guest_float(OFFSET_X), 50.f * guest_float(OFFSET_Y)};
    const float bob = guest_float(FLOATING_BOB);
    PalSpriteQuad quads[PAL_BUBBLE_VISUAL_REPLICAS];
    unsigned source[PAL_BUBBLE_VISUAL_REPLICAS], visible = 0;
    for (unsigned i = 0; i < count; ++i) {
        const PalBubbleVisualRow *row = &replicas[i].row;
        float view[3];
        if (row->kind > CARRIED || !project_shell(row, offsets, bob, view)) continue;
        source[visible] = i;
        uint32_t color = row->kind == SHOT && row->slot >= PAL_BUBBLE_EMPTY_SLOTS ? 0x7FFFFFFFu : 0x5FFFFFFFu;
        if (row->kind == CARRIED)
            color = pal_avatar_fade_argb(color, pal_avatar_carry_opacity(replicas[i].seat));
        quads[visible++] = pal_sprite_billboard(view, row->radius, color);
    }
    /* Stock sets the depth bias after the ordinary shells and flushes once for all three pools. */
    if (pal_sprite_draw(texture, -60.f, quads, visible))
        for (unsigned i = 0; i < visible; ++i)
            pal_bubble_visual_drawn(&replicas[source[i]]);
}

void __wrap_sub_00123F50(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_00123F50();
    uint32_t level, room;
    if (caller != DRAW_RETURN) return;
    const bool reusable = draw_frame.ready;
    draw_frame.ready = false;
    if (!gameplay(&level, &room)) return;
    const uint32_t texture = HLE_MEM32(BUBBLE_TEXTURE);
    if (!texture) return;
    if (!reusable || draw_frame.level != level || draw_frame.room != room) sample_draw_frame(level, room);
    draw_frame.ready = false;
    if (!draw_frame.count) return;

    const GuestState saved = save_guest();
    draw_replicas(texture, draw_frame.replicas, draw_frame.count);
    restore_guest(&saved);
}
