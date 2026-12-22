#include "cith_va_map.h"
#include "pal-team.h"
#include "pal-avatar-fade.h"
#include "pal-boss.h"
#include "pal-gpu-tint.h"
#include "pal-player-stock.h"
#include "pal-player-tint.h"
#include "pal-sprite.h"
#include "pal-world-text.h"
#include "hle.h"
#include "input/input_bindings.h"
#include "recomp_types_simd.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum {
    GAMEPLAY_BUBBLE_RETURN = CITH_VA_000CFCB4,
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90,
    PLAY_MODE = CITH_VA_00262BD8, ATTRACT_MODE = 3, EXIT_STATE = CITH_VA_002A0070,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84, DEATH_PENDING = CITH_VA_00262EE0, DAMAGE_PHASE = CITH_VA_002DD8A4,
    GLOBAL_TEXTURES = CITH_VA_002672F8, BUBBLE_TEXTURE_NAME = CITH_VA_00217508,
    GAME_TIME = CITH_VA_002C4ED0, PAD_Y_GLYPH = 0x87,
};

typedef struct { float view[3]; unsigned seat; } RescueSprite;

static float revive_hint_view[3];
static bool revive_hint_pending;

void __real_sub_00123890(void);

static bool project_cat_center(const float position[3], float height, float view[3])
{
    const float center[] = {position[0], position[1] + height, position[2]};
    return pal_sprite_project(center, view);
}

static void project_rescue_direction(uint32_t level, uint32_t room, const float position[3], float direction[2])
{
    float target[3];
    const unsigned seat = pal_team_rescue_target(level, room, target);
    if (!seat) return;
    const int rail_direction = pal_team_stock_rail_direction(target);
    if (rail_direction) {
        direction[0] = (float)rail_direction;
        return;
    }

    float from[3], view[3] = {NAN, NAN, NAN};
    /* Use the same height on both Cats; the shell center is only the arrow's draw anchor. */
    if (!project_cat_center(position, 450.f, from)) return;
    pal_player_stock_render_seat_position(level, room, seat, target);
    project_cat_center(target, 450.f, view);
    if (!isfinite(view[2])) return;

    /* Compare projected points without dividing by the target's depth or flipping behind the camera. */
    const float scale = fmaxf(0.f, view[2]) / from[2];
    const float x = view[0] - from[0] * scale, y = view[1] - from[1] * scale;
    const float length = hypotf(x, y);
    if (!isfinite(length) || length < 20.f) return;
    direction[0] = x / length;
    direction[1] = y / length;
}

static unsigned project_shells(uint32_t level, uint32_t room, unsigned present,
                               float positions[PAL_TEAM_SEATS][3], RescueSprite shells[PAL_TEAM_SEATS],
                               float direction[2], unsigned *local_index)
{
    unsigned visible = 0;
    for (unsigned seat = 0; seat < PAL_TEAM_SEATS; ++seat) {
        if (!(present & (1u << seat))) continue;
        pal_player_stock_render_seat_position(level, room, seat + 1, positions[seat]);
        /* Center on the floating pose, leaving room for the tall hat. */
        RescueSprite *shell = &shells[visible];
        if (!project_cat_center(positions[seat], 1200.f, shell->view)) continue;
        shell->seat = seat + 1;
        if (seat + 1 == pal_team_local_seat()) {
            *local_index = visible;
            project_rescue_direction(level, room, positions[seat], direction);
        }
        ++visible;
    }
    return visible;
}

static void draw_pointer(PalSpriteQuad quads[2], const float view[3], const float direction[2])
{
    const float dx = direction[0], dy = direction[1];
    const float x = view[0] + dx * 1950.f, y = view[1] + dy * 1950.f;
    /* An opaque white highlight in the stock 128x128 bubble texture fills the pointer. */
    const float uv = 37.5f / 128.f;
    const float tips[] = {420.f, 300.f}, backs[] = {190.f, 130.f}, widths[] = {230.f, 150.f};
    const uint32_t colors[] = {0xFF271A22u, 0xFFF9E494u};
    for (unsigned i = 0; i < 2; ++i) {
        const float bx = x - dx * backs[i], by = y - dy * backs[i], z = view[2];
        const float px = -dy * widths[i], py = dx * widths[i];
        quads[i] = (PalSpriteQuad){{
            {x + dx * tips[i], y + dy * tips[i], z, colors[i], uv, uv, {0}},
            {bx - px, by - py, z, colors[i], uv, uv, {0}},
            {bx + px, by + py, z, colors[i], uv, uv, {0}},
            {bx + px, by + py, z, colors[i], uv, uv, {0}},
        }};
    }
}

static uint32_t rescue_glow(unsigned seat)
{
    /* Original has no tint; zero RGB selects the dark corona, regardless of seat. */
    const PalPlayerTint tint = pal_player_tint(pal_player_color(seat), 0);
    const uint32_t r = (uint32_t)(tint.accent[0] * 255.f + 0.5f);
    const uint32_t g = (uint32_t)(tint.accent[1] * 255.f + 0.5f);
    const uint32_t b = (uint32_t)(tint.accent[2] * 255.f + 0.5f);
    return 0x68000000u | r << 16 | g << 8 | b;
}

static void draw_shells(unsigned count, const RescueSprite shells[PAL_TEAM_SEATS], const float direction[2],
                        unsigned local_index, uint32_t texture)
{
    const bool pointer = direction[0] != 0.f || direction[1] != 0.f;
    PalSpriteQuad quads[PAL_TEAM_SEATS + 2];
    double seconds;
    memcpy(&seconds, HLE_PTR(GAME_TIME), sizeof seconds);
    const bool rainbow = pal_gpu_rescue_begin(isfinite(seconds) ? (float)seconds : 0.f);
    /* The shader starts the halo at 72% of its quad; keep the actual shell the same size. */
    const float radius = rainbow ? 1325.f / 0.72f : 1325.f;
    const unsigned local = pal_team_local_seat();
    for (unsigned i = 0; i < count; ++i) {
        const unsigned seat = shells[i].seat;
        uint32_t color = rainbow ? rescue_glow(seat) : 0x68FFD2E7u;
        if (seat != local) color = pal_avatar_fade_argb(color, pal_avatar_opacity(seat));
        quads[i] = pal_sprite_billboard(shells[i].view, radius, color);
    }
    if (pointer) draw_pointer(quads + count, shells[local_index].view, direction);
    pal_sprite_draw(texture, -20.f, quads, count + (pointer ? 2u : 0u));
    pal_gpu_rescue_end();
}

void pal_team_draw_revive_hint(void)
{
    if (!revive_hint_pending) return;
    revive_hint_pending = false;
    char key[32] = {(char)PAD_Y_GLYPH, '\0'};
    if (recomp_bindings_uses_keyboard(0)) {
        char bound[sizeof key];
        if (recomp_bindings_keyboard_label(0, "y", bound, sizeof bound)) memcpy(key, bound, strlen(bound) + 1);
    }
    char text[64];
    snprintf(text, sizeof text, "Press %s to revive", key);
    const PalWorldTextLine line = {.text = text, .y = -1580.f, .height = 180.f, .color = 0xFFF9F9F9u};
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    pal_world_text_draw(revive_hint_view, &line, 1, true);
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

static void draw_traversal(unsigned present, const PalTraversalShell shells[PAL_PLAYER_SEATS + 1],
                           uint32_t texture)
{
    PalSpriteQuad quads[PAL_PLAYER_SEATS];
    unsigned count = 0;
    for (unsigned seat = 1; seat <= PAL_PLAYER_SEATS; ++seat) {
        if (!(present & (1u << seat))) continue;
        const PalTraversalShell *shell = &shells[seat];
        float view[3];
        if (!pal_sprite_project(shell->center, view)) continue;
        const uint32_t color = pal_avatar_fade_argb(0x50FFFFFFu, pal_avatar_opacity(seat));
        PalSpriteQuad quad = pal_sprite_billboard(view, shell->half_width, color);
        for (unsigned i = 0; i < 4; ++i)
            quad.vertex[i].y = view[1] + (i < 2 ? shell->half_height : -shell->half_height);
        quads[count++] = quad;
    }
    if (count) pal_sprite_draw(texture, -20.f, quads, count);
}

void __wrap_sub_00123890(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_00123890();
    if (caller != GAMEPLAY_BUBBLE_RETURN) return;
    revive_hint_pending = false;
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    if (HLE_MEM32(PLAY_MODE) == ATTRACT_MODE ||
        HLE_MEM32(EXIT_STATE) || HLE_MEM32(RELOAD_PENDING) || HLE_MEM32(EXIT_PROCESSING) ||
        (HLE_MEM32(DEATH_PENDING) && (!pal_boss_level(level) || HLE_MEM32(DAMAGE_PHASE) >= 2))) return;

    if (level < 3 || level >= 47 || room >= 8) return;
    pal_player_tags_draw(level, room);
    float positions[PAL_TEAM_SEATS][3];
    const unsigned present = pal_team_shell_positions(level, room, positions);
    PalTraversalShell traversal[PAL_PLAYER_SEATS + 1];
    const unsigned flying = pal_player_stock_render_traversal(level, room, traversal);
    const uint32_t storage = HLE_MEM32(GLOBAL_TEXTURES);
    if ((!present && !flying) || !storage) return;

    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    RescueSprite shells[PAL_TEAM_SEATS];
    float direction[2] = {0};
    unsigned local_index = 0;
    const unsigned visible = project_shells(level, room, present, positions, shells, direction, &local_index);
    if (visible || flying) {
        const uint32_t texture = pal_sprite_texture(storage, BUBBLE_TEXTURE_NAME);
        if (texture) {
            if (flying) draw_traversal(flying, traversal, texture);
            if (visible) {
                draw_shells(visible, shells, direction, local_index, texture);
                const unsigned revive = pal_team_revive_target(level, room);
                for (unsigned i = 0; revive && i < visible; ++i) {
                    if (shells[i].seat != revive) continue;
                    memcpy(revive_hint_view, shells[i].view, sizeof revive_hint_view);
                    revive_hint_pending = true;
                    break;
                }
            }
        }
    }
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}
