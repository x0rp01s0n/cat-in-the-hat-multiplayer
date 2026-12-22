#ifdef CITH_TARGET_PS2
#include "../cith-recomp/ps2/cith_ps2_pal_bridge.h"
#else
#include "cith_va_map.h"
#endif
#include "pal-world-text.h"
#include "pal-gpu-tint.h"
#include "pal-player-stock.h"
#include "pal-player-tint.h"
#include "pal-sprite.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif

#include <math.h>
#include <string.h>

enum {
#ifndef CITH_TARGET_PS2
    BMPFONT = CITH_VA_00272F88, FONT_TEXTURE = BMPFONT + 0x1400, FONT_READY = BMPFONT + 0x1404,
    FONT_HEIGHT = BMPFONT + 0x11,
    SPRITE_PROJECTION = CITH_VA_002C53E0,
#endif
    TEXT_CAP = 64, MAX_LINES = 2, MAX_QUADS = 1 + MAX_LINES * TEXT_CAP * 6,
    STOCK_CAT_ACCENT_COLOR = 9,
};

typedef struct { float uv[4]; uint8_t advance, height, reserved[2]; } Glyph;
_Static_assert(sizeof(Glyph) == 20, "PAL BMPFONT glyph");

#ifdef CITH_TARGET_PS2
static Glyph read_glyph(unsigned char ch)
{
    Glyph glyph = {0};
    cith_ps2_world_text_read_glyph(ch, glyph.uv, &glyph.advance, &glyph.height);
    return glyph;
}

static float glyph_scale(float height)
{
    const unsigned pixels = cith_ps2_world_text_font_height();
    return pixels && isfinite(height) && height > 0.f ? height / pixels : 0.f;
}
#else
static Glyph read_glyph(unsigned char ch)
{
    Glyph glyph;
    memcpy(&glyph, HLE_PTR(BMPFONT + ch * sizeof glyph), sizeof glyph);
    return glyph;
}

static float glyph_scale(float height)
{
    const unsigned pixels = *(const uint8_t *)HLE_PTR(FONT_HEIGHT);
    return pixels && isfinite(height) && height > 0.f ? height / pixels : 0.f;
}
#endif

float pal_world_text_width(const char *text, float height)
{
    unsigned width = 0;
    for (unsigned i = 0; i < TEXT_CAP && text[i]; ++i) width += read_glyph((unsigned char)text[i]).advance;
    return width * glyph_scale(height);
}

static PalSpriteQuad quad(float x, float y, float z, float w, float h, const float uv[4], uint32_t color)
{
    return (PalSpriteQuad){{
        {x,     y,     z, color, uv[0], uv[1], {0}},
        {x + w, y,     z, color, uv[2], uv[1], {0}},
        {x + w, y - h, z, color, uv[2], uv[3], {0}},
        {x,     y - h, z, color, uv[0], uv[3], {0}},
    }};
}

static unsigned draw_line(PalSpriteQuad *out, const float view[3], const PalWorldTextLine *line, float width,
                          float dx, float dy, uint32_t color, bool decorate)
{
    const float scale = glyph_scale(line->height);
    float x = view[0] - width * .5f + dx;
    const float y = view[1] + line->y + line->height * .5f + dy;
    unsigned n = 0;
    for (unsigned i = 0; i < TEXT_CAP && line->text[i]; ++i) {
        const unsigned char ch = (unsigned char)line->text[i];
        const Glyph glyph = read_glyph(ch);
        const float advance = glyph.advance * scale;
        /* BMPFONT's authored V coordinates differ between top-down and bottom-up atlases. */
        if (ch != ' ' && advance > 0.f && glyph.uv[2] > glyph.uv[0] && glyph.uv[1] != glyph.uv[3]) {
            /* Controller glyphs keep their stock color; letters take the requested ink. */
            const uint32_t ink = decorate && ch >= 0x87 && ch <= 0x8a ? 0xF5FFFFFFu : color;
            out[n] = quad(x, y, view[2], advance, line->height, glyph.uv, ink);
            if (decorate && line->badge_gradient) {
                /* The alpha lane selects the shader style; the atlas supplies opacity. */
                const uint32_t rgb = ink & 0xFFFFFFu;
                out[n].vertex[0].color = out[n].vertex[1].color = 0xEB000000u | rgb;
                out[n].vertex[2].color = out[n].vertex[3].color = 0xC3000000u | rgb;
            }
            ++n;
        }
        x += advance;
    }
    return n;
}

bool pal_world_text_draw(const float anchor[3], const PalWorldTextLine *lines, unsigned count, bool rounded_background)
{
#ifdef CITH_TARGET_PS2
    uint32_t texture = 0;
    if (!count || count > MAX_LINES || !isfinite(anchor[2]) || anchor[2] <= 0.f ||
        !cith_ps2_world_text_font_ready(&texture) || !texture) return false;
#else
    if (!count || count > MAX_LINES || !isfinite(anchor[2]) || anchor[2] <= 0.f || !HLE_MEM32(FONT_READY)) return false;
    const uint32_t texture = HLE_MEM32(FONT_TEXTURE);
    if (!texture) return false;
#endif
    float view[3], half_screen[2] = {0.f, 0.f};
    memcpy(view, anchor, sizeof view);
    PalWorldTextLine overlay_line;
    if (rounded_background && count == 1) {
        /* Use the same view-space projection that the stock sprite pass uploads. */
        float proj[16];
#ifdef CITH_TARGET_PS2
        cith_ps2_world_text_projection(proj);
#else
        memcpy(proj, HLE_PTR(SPRITE_PROJECTION), sizeof proj);
#endif
        const float clip_w = view[2] * proj[11] + proj[15];
        if (clip_w > 0.f && fabsf(proj[0]) > 0.f && fabsf(proj[5]) > 0.f) {
            half_screen[0] = clip_w / fabsf(proj[0]);
            half_screen[1] = clip_w / fabsf(proj[5]);
            overlay_line = lines[0];
            const float width_per_height = pal_world_text_width(overlay_line.text, 1.f);
            overlay_line.height = fminf(fmaxf(overlay_line.height, half_screen[1] * .063f),
                                        half_screen[0] * 1.8f / (width_per_height + .64f));
            lines = &overlay_line;
        }
    }
    float widths[MAX_LINES], width = 0.f, top = -INFINITY, bottom = INFINITY;
    for (unsigned i = 0; i < count; ++i) {
        widths[i] = pal_world_text_width(lines[i].text, lines[i].height);
        width = fmaxf(width, widths[i]);
        top = fmaxf(top, lines[i].y + lines[i].height * .5f);
        bottom = fminf(bottom, lines[i].y - lines[i].height * .5f);
    }
    if (width <= 0.f) return false;
    const float pad = (top - bottom) * .32f;
    if (half_screen[0] > 0.f) {
        const float x = half_screen[0] * .96f - width * .5f - pad;
        const float y = half_screen[1] * .94f - pad;
        view[0] = fmaxf(-x, fminf(view[0], x));
        view[1] = fmaxf(-y - bottom, fminf(view[1], y - top));
    }

    const bool styled = pal_gpu_world_text_begin();
    PalSpriteQuad quads[MAX_QUADS];
    unsigned n = 0;
    if (styled && rounded_background) {
        const float uv[] = {0.f, 0.f, 1.f, 1.f};
        quads[n++] = quad(view[0] - width * .5f - pad, view[1] + top + pad, view[2],
                          width + 2 * pad, top - bottom + 2 * pad, uv, 0xA03C3D40u);
    }
    for (unsigned i = 0; i < count; ++i) {
        const PalWorldTextLine *line = &lines[i];
        if (styled && line->badge_gradient)
            n += draw_line(quads + n, view, line, widths[i], line->height * .07f, -line->height * .1f, 0x60000000u, false);
        if (styled && line->outline) {
            const float edge = line->height * (line->badge_gradient ? .045f : .052f);
            const float offsets[][2] = {{edge, 0}, {-edge, 0}, {0, edge}, {0, -edge}};
            for (unsigned j = 0; j < 4; ++j)
                n += draw_line(quads + n, view, line, widths[i], offsets[j][0], offsets[j][1], line->outline, false);
        }
        n += draw_line(quads + n, view, line, widths[i], 0.f, 0.f, line->color, styled);
    }
    const bool drawn = n && pal_sprite_draw_text(texture, quads, n, rounded_background);
    if (styled) pal_gpu_world_text_end();
    return drawn;
}

static uint32_t seat_color(unsigned seat)
{
    const unsigned color = pal_player_color(seat);
    const PalPlayerTint tint = pal_player_tint(color == 1 ? STOCK_CAT_ACCENT_COLOR : color, 0);
    const uint32_t r = (uint32_t)(tint.accent[0] * 255.f + .5f);
    const uint32_t g = (uint32_t)(tint.accent[1] * 255.f + .5f);
    const uint32_t b = (uint32_t)(tint.accent[2] * 255.f + .5f);
    return 0xFF000000u | r << 16 | g << 8 | b;
}

void pal_player_tag_draw_seat(unsigned seat, const float anchor[3], bool allow_local)
{
    if (!seat || seat > PAL_PLAYER_SEATS || (!allow_local && seat == pal_player_local_seat())) return;

#ifndef CITH_TARGET_PS2
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
#endif
    float view[3];
    if (pal_sprite_project(anchor, view)) {
        const char badge[] = {'P', '0' + (char)seat, '\0'};
        PalWorldTextLine lines[] = {
            {pal_player_display_name(seat), 190.f, 216.f, 0xFFFFFFFFu, 0x5016161Au, false},
            {badge, 0.f, 165.f, seat_color(seat), 0xFFF8F8F8u, true},
        };
        const float width = pal_world_text_width(lines[0].text, lines[0].height);
        if (width > 2450.f) lines[0].height *= 2450.f / width;
        pal_world_text_draw(view, lines, sizeof lines / sizeof lines[0], false);
    }
#ifndef CITH_TARGET_PS2
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
#endif
}

void pal_player_tag_draw(unsigned seat, const float anchor[3])
{
    pal_player_tag_draw_seat(seat, anchor, false);
}

void pal_player_tags_draw(uint32_t level, uint32_t room)
{
    const unsigned local = pal_player_local_seat();
    if (!local || !pal_player_sync_enabled()) return;
    for (unsigned seat = 1; seat <= PAL_PLAYER_SEATS; ++seat) {
        float anchor[3];
        if (seat != local && pal_player_stock_tag_anchor(level, room, seat, anchor))
            pal_player_tag_draw(seat, anchor);
    }
}
