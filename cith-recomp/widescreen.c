#include "cith_va_map.h"
#include "hle.h"
#include "d3d/d3d8_display.h"
#include "d3d/d3d8_xbox.h"
#include "config/recomp_config.h"
#include "hud_layout.h"
#include "sound_menu.h"

#include <string.h>

HLE_IMPORT_VAR(CITH_CurrentLevel);
HLE_IMPORT_VAR(CITH_HudItems);
HLE_IMPORT_VAR(CITH_TextQueueCount);
HLE_ORIGINAL(CITH_InitializeDisplay);
HLE_ORIGINAL(CITH_UpdateFrameCamera);
HLE_ORIGINAL(CITH_BuildPerspectiveFrustum);
HLE_ORIGINAL(CITH_BuildCameraProjection);
HLE_ORIGINAL(CITH_PresentFrame);
HLE_ORIGINAL(CITH_DrawHudModel);
HLE_ORIGINAL(CITH_DrawHudAlternative);
HLE_ORIGINAL(CITH_DrawHudPickupBurst);
HLE_ORIGINAL(CITH_QueueHudLabel);
HLE_ORIGINAL(CITH_DrawQueuedText);
HLE_ORIGINAL(CITH_DrawQueuedWrappedText);
HLE_ORIGINAL(CITH_DrawHudSprite);

/* The console still renders 640x480. Every frame that builds the stock
 * screen camera is widened (Hor+), as the PS2 port widens every screen
 * MTRX_C_MakeFrustum. Levels and the whole front end (title fly-in, Press
 * Start, menus) build it through CITH_UpdateFrameCamera; the floating-Cat
 * loading screen and the other stock loader screens (PS2 LVLLOAD_*) run loops
 * of their own (sub_000A0380, sub_000A0EA0, sub_000A1540, sub_000A1870,
 * sub_000A20C0) that call its two halves, sub_000CF610 and sub_000CF800,
 * directly. Movies keep their own 4:3 picture, and the 2D-only logo and
 * legal screens stay 4:3 pictures (CENTRE_2D). */
static float wide_factor = 1.0f;
static RECOMP_TLS int label_placement;
static RECOMP_TLS unsigned char text_placement[150]; /* stock font queue capacity */

static int screen_space_text(DWORD fvf, const void *vertices, UINT stride, UINT count,
                             const float *world, const float *view, const float *projection,
                             float *x_lo, float *x_hi)
{
    static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const unsigned char *vertex = vertices;

    /* PAL text uses XYZ and a 640x480 pixel-space orthographic projection,
     * not XYZRHW like a conventional HUD. It must follow the matching art. */
    if ((fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZ || stride < 3 * sizeof(float) || !count ||
        memcmp(world, identity, sizeof identity) || memcmp(view, identity, sizeof identity) ||
        projection[0] != 2.0f / 640.0f || projection[5] != 2.0f / 480.0f ||
        projection[4] != 0.0f || projection[8] != 0.0f || projection[12] != -1.0f ||
        projection[3] != 0.0f || projection[7] != 0.0f || projection[11] != 0.0f ||
        projection[15] != 1.0f)
        return 0;

    memcpy(x_lo, vertex, sizeof *x_lo);
    *x_hi = *x_lo;
    for (UINT i = 1; i < count; ++i) {
        float x;
        vertex += stride;
        memcpy(&x, vertex, sizeof x);
        if (x < *x_lo) *x_lo = x;
        if (x > *x_hi) *x_hi = x;
    }
    return 1;
}

static float float_from_word(uint32_t word)
{
    float value;
    memcpy(&value, &word, sizeof value);
    return value;
}

static uint32_t float_word(float value)
{
    uint32_t word;
    memcpy(&word, &value, sizeof word);
    return word;
}

enum { HUD_ITEM_STRIDE = 0x4c, HUD_DIAMOND = 5, HUD_CLAPPER, HUD_CLAPPER_COUNT, HUD_BOSS_HEALTH = 10 };

static int hud_item_placement(uint32_t item)
{
    enum { L = XBOX_D3D8_2D_LEFT, R = XBOX_D3D8_2D_RIGHT, C = XBOX_D3D8_2D_CENTRE };
    /* Heart, cake, magic + label, keys, diamond, film + label, two House items, boss HP bar. */
    static const unsigned char anchors[] = {L, L, R, R, L, C, R, R, C, C, R};
    const uint32_t offset = item - hle_var_CITH_HudItems;
    if (wide_factor == 1.0f || offset % HUD_ITEM_STRIDE || offset / HUD_ITEM_STRIDE >= sizeof anchors)
        return XBOX_D3D8_2D_AUTO;
    return anchors[offset / HUD_ITEM_STRIDE];
}

void cith_hud_tag_text(int side)
{
    if (wide_factor == 1.0f) return;
    const uint32_t index = HLE_MEM32(hle_var_CITH_TextQueueCount);
    if (index >= sizeof text_placement) return;
    text_placement[index] = (unsigned char)(side < 0 ? XBOX_D3D8_2D_LEFT :
                                            side > 0 ? XBOX_D3D8_2D_RIGHT : label_placement);
}

typedef struct { int placement; uint32_t tag; } TextLayout;

static TextLayout begin_layout(int placement)
{
    TextLayout old = {0};
    if (placement) {
        old.placement = xbox_D3D8GetTwoDPlacement(&old.tag);
        xbox_D3D8SetTwoDPlacement(placement, HLE_MEM32(g_esp));
    }
    return old;
}

static void end_layout(int placement, TextLayout old)
{
    if (placement) xbox_D3D8SetTwoDPlacement(old.placement, old.tag);
}

static RECOMP_TLS int boss_bar_active;
static RECOMP_TLS TextLayout boss_bar_saved;

void cith_hud_boss_bar_begin(void)
{
    if (wide_factor == 1.0f || boss_bar_active)
        return;
    boss_bar_saved = begin_layout(XBOX_D3D8_2D_RIGHT);
    boss_bar_active = 1;
}

void cith_hud_boss_bar_end(void)
{
    if (!boss_bar_active)
        return;
    boss_bar_active = 0;
    end_layout(XBOX_D3D8_2D_RIGHT, boss_bar_saved);
}

static RECOMP_TLS int dialogue_panel_active;
static RECOMP_TLS TextLayout dialogue_panel_saved;

void cith_hud_dialogue_begin(void)
{
    if (wide_factor == 1.0f || dialogue_panel_active)
        return;
    dialogue_panel_saved = begin_layout(XBOX_D3D8_2D_CENTRE);
    dialogue_panel_active = 1;
}

void cith_hud_dialogue_end(void)
{
    if (!dialogue_panel_active)
        return;
    dialogue_panel_active = 0;
    end_layout(XBOX_D3D8_2D_CENTRE, dialogue_panel_saved);
}

typedef struct { uint32_t address, original; } HudLift;

static HudLift raise_level_collectible(uint32_t item)
{
    const uint32_t offset = item - hle_var_CITH_HudItems;
    float lift;
    switch (offset) {
    case HUD_DIAMOND * HUD_ITEM_STRIDE: lift = 22.5f; break;
    case HUD_CLAPPER * HUD_ITEM_STRIDE:
    case HUD_CLAPPER_COUNT * HUD_ITEM_STRIDE: lift = 30.0f; break;
    default: return (HudLift){0};
    }
    if (wide_factor == 1.0f || !d3d8_display_wide_now() || HLE_MEM32(hle_var_CITH_CurrentLevel) <= 1)
        return (HudLift){0};

    /* Use the stock House height without changing animation state. */
    HudLift old = {item + 0x0c, HLE_MEM32(item + 0x0c)};
    HLE_MEM32(old.address) = float_word(float_from_word(old.original) - lift);
    return old;
}

static void restore_level_collectible(HudLift old)
{
    if (old.address) HLE_MEM32(old.address) = old.original;
}

HLE_EXPORT(CITH_DrawHudModel)
{
    cith_hud_boss_bar_end();
    const uint32_t item = HLE_ARG(0);
    const int placement = hud_item_placement(item);
    const TextLayout old = begin_layout(placement);
    const HudLift lift = raise_level_collectible(item);
    HLE_CALL_ORIGINAL(CITH_DrawHudModel);
    restore_level_collectible(lift);
    end_layout(placement, old);
}

HLE_EXPORT(CITH_DrawHudAlternative)
{
    cith_hud_boss_bar_end();
    const uint32_t item = HLE_ARG(0);
    const int placement = hud_item_placement(item);
    const TextLayout old = begin_layout(placement);
    const HudLift lift = raise_level_collectible(item);
    HLE_CALL_ORIGINAL(CITH_DrawHudAlternative);
    restore_level_collectible(lift);
    end_layout(placement, old);
}

HLE_EXPORT(CITH_DrawHudPickupBurst)
{
    cith_hud_boss_bar_end();
    /* All three callers draw heart/cake rings at the stock left HUD. */
    const int placement = wide_factor != 1.0f ? XBOX_D3D8_2D_LEFT : XBOX_D3D8_2D_AUTO;
    const TextLayout old = begin_layout(placement);
    HLE_CALL_ORIGINAL(CITH_DrawHudPickupBurst);
    end_layout(placement, old);
}

HLE_EXPORT(CITH_QueueHudLabel)
{
    cith_hud_boss_bar_end();
    const uint32_t item = HLE_ARG(0);
    const int previous = label_placement;
    label_placement = hud_item_placement(item);
    const HudLift lift = raise_level_collectible(item);
    HLE_CALL_ORIGINAL(CITH_QueueHudLabel);
    restore_level_collectible(lift);
    label_placement = previous;
}

static int queued_text_placement(uint32_t caller)
{
    /* The two emitters are also used for immediate text. Only the stock
     * queue flush has the record index in its frame, shared by both layers. */
    const uint32_t ret = HLE_MEM32(g_esp);
    if (wide_factor == 1.0f || ret != caller) return XBOX_D3D8_2D_AUTO;
    const uint32_t index = HLE_MEM32(g_ebp - 0x1c);
    return index < sizeof text_placement ? text_placement[index] : XBOX_D3D8_2D_AUTO;
}

HLE_EXPORT(CITH_DrawQueuedText)
{
    cith_hud_boss_bar_end();
    const int placement = queued_text_placement(CITH_VA_00131602);
    const TextLayout old = begin_layout(placement);
    HLE_CALL_ORIGINAL(CITH_DrawQueuedText);
    if (placement == XBOX_D3D8_2D_AUTO)
        cith_sound_slider_flush_master();
    end_layout(placement, old);
}

HLE_EXPORT(CITH_DrawQueuedWrappedText)
{
    cith_hud_boss_bar_end();
    const int placement = queued_text_placement(CITH_VA_001315E4);
    const TextLayout old = begin_layout(placement);
    HLE_CALL_ORIGINAL(CITH_DrawQueuedWrappedText);
    end_layout(placement, old);
}

HLE_EXPORT(CITH_DrawHudSprite)
{
    /* The dialogue renderer uses these two calls for the speaker portrait
     * and its optional second sprite. Boss HUD slot 10 draws its frame here
     * right after sub_000F4290 draws the colored HP segments. */
    enum {
        PORTRAIT_RETURN = CITH_VA_00079D11,
        PORTRAIT_EXTRA_RETURN = CITH_VA_00079D70,
        HUD_ITEM_SPRITE_RETURN = CITH_VA_0009812A,
    };
    const uint32_t caller = HLE_MEM32(g_esp);
    const int portrait = caller == PORTRAIT_RETURN || caller == PORTRAIT_EXTRA_RETURN;
    const int boss_sprite = caller == HUD_ITEM_SPRITE_RETURN && hle_var_CITH_HudItems &&
        HLE_MEM32(g_ebp + 8) == hle_var_CITH_HudItems + HUD_BOSS_HEALTH * HUD_ITEM_STRIDE;
    if (!boss_sprite)
        cith_hud_boss_bar_end();
    const int placement = wide_factor != 1.0f
        ? (portrait ? XBOX_D3D8_2D_LEFT : boss_sprite ? XBOX_D3D8_2D_RIGHT : XBOX_D3D8_2D_AUTO)
        : XBOX_D3D8_2D_AUTO;
    const TextLayout old = begin_layout(placement);
    HLE_CALL_ORIGINAL(CITH_DrawHudSprite);
    end_layout(placement, old);
    if (boss_sprite)
        cith_hud_boss_bar_end();
}

HLE_EXPORT(CITH_InitializeDisplay)
{
    cith_sound_settings_tick(0);
    if (recomp_config_bool("RECOMP_WIDESCREEN", "widescreen", 1)) {
        wide_factor = xbox_D3D8ClaimHorPlus();
        if (wide_factor != 1.0f)
            xbox_D3D8SetScreenSpaceTest(screen_space_text);
        xbox_D3D8SetWideFrames(FALSE);
    }
    HLE_CALL_ORIGINAL(CITH_InitializeDisplay);
}

/* Pause > Options > Display: widescreen switched on or off in game. */
void cith_widescreen_set_live(int on)
{
    xbox_D3D8SetWidescreenLive(on ? TRUE : FALSE);
    if (on) {
        wide_factor = xbox_D3D8ClaimHorPlus();
        if (wide_factor != 1.0f)
            xbox_D3D8SetScreenSpaceTest(screen_space_text);
    } else {
        wide_factor = 1.0f;
        xbox_D3D8SetWideFrames(FALSE);
    }
}

/* The stock camera's two halves below decide; a frame is called 4:3 again
 * once it has been presented (CITH_PresentFrame). */
HLE_EXPORT(CITH_UpdateFrameCamera)
{
    HLE_CALL_ORIGINAL(CITH_UpdateFrameCamera);
}

/* The frame in hand draws the stock screen camera: show it at 16:9 and
 * widen the camera by the factor returned, or 0 for neither. */
static float stock_camera_factor(void)
{
    if (wide_factor == 1.0f)
        return 0.0f;
    xbox_D3D8SetWideFrames(TRUE);
    return wide_factor;
}

HLE_EXPORT(CITH_BuildPerspectiveFrustum)
{
    const float factor = stock_camera_factor();
    if (!factor) {
        HLE_CALL_ORIGINAL(CITH_BuildPerspectiveFrustum);
        return;
    }

    /* The three off-center frusta also feed the stock culling planes.
     * Expand their horizontal extent about the original optical center. */
    const uint32_t left_bits = HLE_ARG(0), right_bits = HLE_ARG(1);
    const float left = float_from_word(left_bits), right = float_from_word(right_bits);
    const float delta = (right - left) * (1.0f / factor - 1.0f) * 0.5f;
    HLE_ARG(0) = float_word(left - delta);
    HLE_ARG(1) = float_word(right + delta);
    HLE_CALL_ORIGINAL(CITH_BuildPerspectiveFrustum);
    HLE_ARG(0) = left_bits;
    HLE_ARG(1) = right_bits;
}

HLE_EXPORT(CITH_BuildCameraProjection)
{
    const float factor = stock_camera_factor();
    if (!factor) {
        HLE_CALL_ORIGINAL(CITH_BuildCameraProjection);
        return;
    }

    /* The D3DX projection used for the fixed function path takes aspect. */
    const uint32_t aspect_bits = HLE_ARG(2);
    HLE_ARG(2) = float_word(float_from_word(aspect_bits) / factor);
    HLE_CALL_ORIGINAL(CITH_BuildCameraProjection);
    HLE_ARG(2) = aspect_bits;
}

HLE_EXPORT(CITH_PresentFrame)
{
    cith_hud_boss_bar_end();
    cith_hud_dialogue_end();
    HLE_CALL_ORIGINAL(CITH_PresentFrame);
    /* Edge anchors belong to one frame's queue records: the next frame reuses
     * the indices for other text, such as the Display menu's labels. */
    memset(text_placement, XBOX_D3D8_2D_AUTO, sizeof text_placement);
    if (wide_factor != 1.0f)
        xbox_D3D8SetWideFrames(FALSE);
}
