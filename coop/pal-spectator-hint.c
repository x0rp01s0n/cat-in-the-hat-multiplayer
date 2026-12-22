#include "cith_va_map.h"
#include "hle.h"
#include "pal-boss.h"
#include "pal-dialogue.h"
#include "d3d/d3d8_xbox.h"
#include "pal-lobby-notice.h"
#include "pal-menu-paint.h"
#include "pal-object-qa.h"
#include "pal-pause.h"
#include "pal-platform.h"
#include "pal-spectator.h"
#include "pal-team.h"
#include "../cith-recomp/hud_layout.h"
#include "../cith-recomp/cith_version.h"

#include <stdio.h>
#include <string.h>

HLE_ORIGINAL(CITH_MenuQueueText);
HLE_IMPORT_VAR(CITH_DialogueState);

void __real_sub_00131400(void);

enum {
    GAMEPLAY_TEXT_RETURN = CITH_VA_000CFE3F, FONT_STYLE = CITH_VA_0024DC6C,
    CURRENT_LEVEL = CITH_VA_00262F90, PLAY_MODE = CITH_VA_00262BD8, ATTRACT_MODE = 3,
    ACTIVE_PAUSE = CITH_VA_00262F9C, EXIT_STATE = CITH_VA_002A0070,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    FONT_SCALED = 0x08, FONT_SHADOW = 0x20, BMPFONT = 1,
    BMPFONT_TABLE = CITH_VA_00271B80 + BMPFONT * 0x1408,
    BMPFONT_GLYPH_SIZE = 0x14, BMPFONT_GLYPH_ADVANCE = 0x10,
    QA_X = 15, QA_Y = 318, QA_WIDTH = 288, QA_HEIGHT = 107, QA_INSET = 10,
};

typedef struct {
    int16_t x, y;
    uint16_t flags, depth;
    float scale;
    uint8_t rgba[4];
    uint8_t wrap[20];
    uint8_t font, reserved[3];
} TextStyle;

_Static_assert(sizeof(TextStyle) == 40, "PAL stock text style");

static void queue_caption(const char *caption, const TextStyle *style, int side)
{
    const unsigned length = (unsigned)strlen(caption);
    const struct recomp_cpu cpu = g_cpu;
    g_esp -= 16 + ((length + 4) & ~3u);
    HLE_MEM32(g_esp) = GAMEPLAY_TEXT_RETURN;
    HLE_ARG(0) = g_esp + 16;
    HLE_ARG(1) = HLE_ARG(2) = length;
    memcpy(HLE_PTR(g_esp + 16), caption, length + 1);
    memcpy(HLE_PTR(FONT_STYLE), style, sizeof *style);
    cith_hud_tag_text(side);
    hle_original_CITH_MenuQueueText();
    g_cpu = cpu;
}

static unsigned caption_width(const char *caption)
{
    unsigned width = 0;
    for (const unsigned char *ch = (const unsigned char *)caption; *ch; ++ch)
        width += *(const uint8_t *)HLE_PTR(BMPFONT_TABLE + *ch * BMPFONT_GLYPH_SIZE + BMPFONT_GLYPH_ADVANCE);
    return width;
}

static void qa_line(const char *caption, int y, float scale, bool subdued)
{
    TextStyle style = {.x = QA_X + QA_INSET, .y = QA_Y + y, .flags = FONT_SCALED | FONT_SHADOW,
                       .depth = 1, .scale = scale, .rgba = {255, 255, 255, 255}, .font = BMPFONT};
    if (subdued) style.rgba[0] = style.rgba[1] = style.rgba[2] = 192;
    const unsigned width = caption_width(caption), max_width = QA_WIDTH - 2 * QA_INSET;
    if (width * scale > max_width) style.scale = (float)max_width / width;
    queue_caption(caption, &style, -1);
}

static void queue_qa_panel(const char *category)
{
    PalMenuVertex panel[18];
    pal_menu_paint_rect(panel, QA_X, QA_Y, QA_WIDTH, QA_HEIGHT, 0xFF545C60u);
    pal_menu_paint_rect(panel + 6, QA_X + 1, QA_Y + 1, QA_WIDTH - 2, QA_HEIGHT - 2, 0xFF202629u);
    pal_menu_paint_rect(panel + 12, QA_X, QA_Y, QA_WIDTH, 2, 0xFFDAB667u);
    /* Match the left-anchored font projection in both 4:3 and widescreen. */
    uint32_t tag;
    const int placement = xbox_D3D8GetTwoDPlacement(&tag);
    xbox_D3D8SetTwoDPlacement(XBOX_D3D8_2D_LEFT, GAMEPLAY_TEXT_RETURN);
    pal_menu_paint_draw(panel, sizeof panel / sizeof *panel);
    xbox_D3D8SetTwoDPlacement(placement, tag);

    char heading[72];
    snprintf(heading, sizeof heading, "Object QA: %s (%s)%s", category,
             pal_object_qa_instances() ? "Instances" : "Types",
             pal_object_qa_frozen() ? "  Frozen" : "");
    qa_line(heading, 8, .70f, false);
    const char *target = pal_object_qa_caption();
    qa_line(target && *target ? target : "No target selected", 35, .63f, false);
    qa_line("F6 Types/Instances   F7 Type   F9 Teleport", 63, .49f, true);
    qa_line("F10 Prev   F11 Next   F12 Freeze", 83, .49f, true);
}

enum {
    MAX_NOTICES = 3,
    NOTICE_TEXT_CAP = 72,
    NOTICE_TOP_Y = 20,
    NOTICE_HEIGHT = 28,
    NOTICE_STEP = 34,
    NOTICE_PAD_X = 16,
};

typedef struct {
    char text[NOTICE_TEXT_CAP];
    uint32_t accent;
    uint64_t expires_ms;
} LobbyNotice;

static LobbyNotice notices[MAX_NOTICES];
static unsigned notice_count;

void pal_lobby_notice_push(const char *message, uint32_t accent_argb, uint32_t duration_ms)
{
    if (!message || !*message) return;
    const uint64_t now = pal_monotonic_ms();
    const uint64_t exp = now + (duration_ms ? (uint64_t)duration_ms : 4000u);
    /* Deduplicate identical active message by refreshing its timer. */
    for (unsigned i = 0; i < notice_count; ++i) {
        if (strcmp(notices[i].text, message) == 0) {
            notices[i].accent = accent_argb ? accent_argb : 0xFFDAB667u;
            notices[i].expires_ms = exp;
            return;
        }
    }
    if (notice_count >= MAX_NOTICES) {
        memmove(&notices[0], &notices[1], (MAX_NOTICES - 1) * sizeof notices[0]);
        notice_count = MAX_NOTICES - 1;
    }
    snprintf(notices[notice_count].text, sizeof notices[notice_count].text, "%s", message);
    notices[notice_count].accent = accent_argb ? accent_argb : 0xFFDAB667u;
    notices[notice_count].expires_ms = exp;
    ++notice_count;
}

static void queue_lobby_notices(void)
{
    if (!notice_count) return;
    const uint64_t now = pal_monotonic_ms();
    unsigned kept = 0;
    for (unsigned i = 0; i < notice_count; ++i) {
        if (notices[i].expires_ms > now) {
            if (kept != i) notices[kept] = notices[i];
            ++kept;
        }
    }
    notice_count = kept;
    if (!notice_count) return;

    PalMenuVertex verts[MAX_NOTICES * 18];
    unsigned vcount = 0;
    float xs[MAX_NOTICES], ws[MAX_NOTICES], scales[MAX_NOTICES];
    for (unsigned i = 0; i < notice_count; ++i) {
        float scale = 0.60f;
        unsigned px = caption_width(notices[i].text);
        float text_w = (float)px * scale;
        if (text_w > 390.f && px) {
            scale = 390.f / (float)px;
            text_w = 390.f;
        }
        float w = text_w + 2.f * NOTICE_PAD_X + 6.f;
        if (w < 190.f) w = 190.f;
        float x = 320.f - w * 0.5f;
        float y = (float)(NOTICE_TOP_Y + (int)i * NOTICE_STEP);
        xs[i] = x;
        ws[i] = w;
        scales[i] = scale;
        pal_menu_paint_rect(verts + vcount, x, y, w, NOTICE_HEIGHT, 0xFF8C8074u);
        vcount += 6;
        pal_menu_paint_rect(verts + vcount, x + 1.f, y + 1.f, w - 2.f, NOTICE_HEIGHT - 2.f, 0xFF1F1C23u);
        vcount += 6;
        pal_menu_paint_rect(verts + vcount, x + 1.f, y + 1.f, 4.f, NOTICE_HEIGHT - 2.f, notices[i].accent);
        vcount += 6;
    }

    uint32_t tag;
    const int placement = xbox_D3D8GetTwoDPlacement(&tag);
    xbox_D3D8SetTwoDPlacement(XBOX_D3D8_2D_CENTRE, GAMEPLAY_TEXT_RETURN);
    pal_menu_paint_draw(verts, vcount);
    xbox_D3D8SetTwoDPlacement(placement, tag);

    for (unsigned i = 0; i < notice_count; ++i) {
        const float y = (float)(NOTICE_TOP_Y + (int)i * NOTICE_STEP);
        const float scale = scales[i];
        const unsigned px = caption_width(notices[i].text);
        const float text_w = (float)px * scale;
        TextStyle style = {
            .x = (int16_t)(xs[i] + 4.f + (ws[i] - 4.f - text_w) * 0.5f),
            .y = (int16_t)(y + NOTICE_HEIGHT * 0.5f - 6.f - scale * 12.f),
            .flags = FONT_SCALED | FONT_SHADOW,
            .depth = 1,
            .scale = scale,
            .rgba = {255, 245, 215, 255},
            .font = BMPFONT,
        };
        queue_caption(notices[i].text, &style, 0);
    }
}

#ifdef CITH_COOP_DIRECT_HOOKS
static void queue_corner_watermark(void)
{
    const float scale = 0.44f;
    TextStyle left = {
        .x = 12,
        .y = 462,
        .flags = FONT_SCALED | FONT_SHADOW,
        .depth = 1,
        .scale = scale,
        .rgba = {210, 205, 198, 105},
        .font = BMPFONT,
    };
    queue_caption(CITH_AUTHOR_STRING, &left, -1);

    const unsigned rw = caption_width(CITH_VERSION_STRING);
    int rx = 640 - 12 - (int)((float)rw * scale + 0.5f);
    if (rx < 320) rx = 320;
    TextStyle right = {
        .x = (int16_t)rx,
        .y = 462,
        .flags = FONT_SCALED | FONT_SHADOW,
        .depth = 1,
        .scale = scale,
        .rgba = {210, 205, 198, 105},
        .font = BMPFONT,
    };
    queue_caption(CITH_VERSION_STRING, &right, 1);
}
#endif

void __wrap_sub_00131400(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    if (caller != GAMEPLAY_TEXT_RETURN || HLE_MEM32(RELOAD_PENDING) || HLE_MEM32(EXIT_PROCESSING)) {
        __real_sub_00131400();
        return;
    }
    TextStyle old;
    memcpy(&old, HLE_PTR(FONT_STYLE), sizeof old);
#ifdef CITH_COOP_DIRECT_HOOKS
    if (HLE_MEM32(CURRENT_LEVEL) == 0 && HLE_MEM32(PLAY_MODE) != ATTRACT_MODE) {
        queue_corner_watermark();
        memcpy(HLE_PTR(FONT_STYLE), &old, sizeof old);
    }
#endif
    if (notice_count) {
        queue_lobby_notices();
        memcpy(HLE_PTR(FONT_STYLE), &old, sizeof old);
    }
    if (HLE_MEM32(EXIT_STATE)) {
        __real_sub_00131400();
        return;
    }
    /* A world-anchored rescue hint is foreground UI, drawn after the last level effects. */
    const bool host_paused = pal_host_pause_visible();
    if (!HLE_MEM32(ACTIVE_PAUSE) && !host_paused) pal_team_draw_revive_hint();
    const bool dialogue = pal_dialogue_visible() ||
                          (hle_var_CITH_DialogueState && HLE_MEM32(hle_var_CITH_DialogueState));
    const char *category = pal_object_qa_category();
    if (category && !HLE_MEM32(ACTIVE_PAUSE) && !host_paused && !dialogue) {
        queue_qa_panel(category);
        memcpy(HLE_PTR(FONT_STYLE), &old, sizeof old);
    }
    char caption[64];
    const char *boss_wait = !dialogue ? pal_boss_wait_message() : NULL;
    int side;
    TextStyle style = {.flags = FONT_SCALED | FONT_SHADOW, .depth = 1,
                       .rgba = {255, 255, 255, 255}, .font = BMPFONT};
    if (host_paused || boss_wait) {
        strcpy(caption, host_paused ? "Host paused the game" : boss_wait);
        style.x = (640 - (int)caption_width(caption)) / 2;
        /* The guest's own menu uses the middle of the same text layer. */
        style.y = HLE_MEM32(ACTIVE_PAUSE) ? 346 : 228;
        style.scale = 1.f;
        side = 0;
    } else {
        unsigned targets = 0;
        const unsigned seat = pal_bonus_spectator_target(&targets);
        if (!seat || seat > 8 || HLE_MEM32(ACTIVE_PAUSE) || dialogue) {
            __real_sub_00131400();
            return;
        }
        /* BMPFONT uses ']' for left and '[' for right. */
        snprintf(caption, sizeof caption, "Spectating Player %u%s", seat,
                 (targets & (targets - 1)) ? "    ] [  Switch player" : "");
        style.x = 24;
        style.y = 440;
        style.scale = .76f;
        side = -1;
    }
    queue_caption(caption, &style, side);
    __real_sub_00131400();
    memcpy(HLE_PTR(FONT_STYLE), &old, sizeof old);
}
