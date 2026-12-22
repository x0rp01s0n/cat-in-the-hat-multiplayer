#include "hle.h"
#include "d3d/d3d8_display.h"
#include "d3d/d3d8_xbox.h"
#include "config/recomp_config.h"
#include "hud_layout.h"
#include "sound_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HLE_EXPORT(CITH_InitializeDisplay);
HLE_EXPORT(CITH_UpdateFrameCamera);
HLE_EXPORT(CITH_BuildPerspectiveFrustum);
HLE_EXPORT(CITH_BuildCameraProjection);
HLE_EXPORT(CITH_PresentFrame);
HLE_EXPORT(CITH_DrawHudModel);
HLE_EXPORT(CITH_DrawHudAlternative);
HLE_EXPORT(CITH_DrawHudPickupBurst);
HLE_EXPORT(CITH_QueueHudLabel);
HLE_EXPORT(CITH_DrawQueuedText);
HLE_EXPORT(CITH_DrawQueuedWrappedText);
HLE_EXPORT(CITH_DrawHudSprite);

enum { LEVEL = 0x40, COUNT = 0x44, ITEMS = 0x280, STACK = 0x100, RETURN_PC = 0xcfb4e };
const uint32_t hle_var_CITH_CurrentLevel = LEVEL;
const uint32_t hle_var_CITH_TextQueueCount = COUNT;
const uint32_t hle_var_CITH_HudItems = ITEMS;
ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS struct recomp_cpu g_cpu;
RECOMP_TLS int g_hle_original_depth;
RECOMP_TLS uint32_t g_hle_ltcg_nargs, g_hle_ltcg_esp, g_hle_ltcg_regs[6];

static uint32_t guest[0x180];
static int configured, wide_frame, expect_wide, presented;
static XboxD3D8ScreenSpaceTest screen_space_test;
static int placement, expect_placement;
static uint32_t placement_tag;
static uint32_t checked_y, expected_y;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

void cith_sound_settings_tick(int editing) { (void)editing; }
void cith_sound_slider_flush_master(void) {}

int recomp_config_bool(const char *env_name, const char *key, int fallback)
{
    CHECK(!strcmp(env_name, "RECOMP_WIDESCREEN") && !strcmp(key, "widescreen"));
    CHECK(fallback == 1);
    return configured;
}

float xbox_D3D8ClaimHorPlus(void)
{
    CHECK(configured);
    return 0.75f;
}

void xbox_D3D8SetWideFrames(BOOL wide) { wide_frame = wide; }
int d3d8_display_wide_now(void) { return wide_frame; }
void xbox_D3D8SetScreenSpaceTest(XboxD3D8ScreenSpaceTest test) { screen_space_test = test; }
int xbox_D3D8GetTwoDPlacement(uint32_t *tag) { *tag = placement_tag; return placement; }
void xbox_D3D8SetTwoDPlacement(int p, uint32_t tag) { placement = p; placement_tag = tag; }

static uint32_t word(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static void check_original(void)
{
    CHECK(wide_frame == expect_wide);
    CHECK(HLE_MEM32(g_esp) == RETURN_PC && g_hle_original_depth > 0);
}

static void init_original(void)
{
    check_original();
    g_esp += 4;
}

static void frustum_original(void)
{
    check_original();
    CHECK(HLE_ARG(0) == word(expect_wide ? -13.0f : -10.0f));
    CHECK(HLE_ARG(1) == word(expect_wide ? 11.0f : 8.0f));
    CHECK(HLE_ARG(2) == word(-6.0f) && HLE_ARG(3) == word(6.0f));
    CHECK(HLE_ARG(4) == word(10.0f) && HLE_ARG(5) == word(20000.0f));
    CHECK(HLE_ARG(6) == word(24.0f) && HLE_ARG(7) == 0x220);
    g_esp += 4;
}

static void projection_original(void)
{
    check_original();
    CHECK(HLE_ARG(0) == 0x220 && HLE_ARG(1) == word(0.9f));
    CHECK(HLE_ARG(2) == word(expect_wide ? 16.0f / 9.0f : 4.0f / 3.0f));
    CHECK(HLE_ARG(3) == word(10.0f) && HLE_ARG(4) == word(20000.0f));
    g_eax = HLE_ARG(0);
    g_esp += 24;
}

static void call_cameras(void)
{
    const uint32_t frustum[] = {word(-10.0f), word(8.0f), word(-6.0f), word(6.0f),
                                word(10.0f), word(20000.0f), word(24.0f), 0x220};
    const uint32_t projection[] = {0x220, word(0.9f), word(4.0f / 3.0f),
                                   word(10.0f), word(20000.0f)};
    g_esp -= 0x40;
    HLE_MEM32(g_esp) = RETURN_PC;
    memcpy(HLE_PTR(g_esp + 4), frustum, sizeof frustum);
    hle_CITH_BuildPerspectiveFrustum();
    CHECK(memcmp(HLE_PTR(g_esp + 4), frustum, sizeof frustum) == 0);
    memcpy(HLE_PTR(g_esp + 4), projection, sizeof projection);
    hle_CITH_BuildCameraProjection();
    CHECK(memcmp(HLE_PTR(g_esp + 4), projection, sizeof projection) == 0);
    CHECK(g_eax == 0x220);
    g_esp += 0x40;
}

static void update_original(void)
{
    CHECK(!wide_frame);
    CHECK(HLE_MEM32(g_esp) == RETURN_PC && g_hle_original_depth > 0);
    call_cameras();
    CHECK(wide_frame == expect_wide);
    g_esp += 4;
}

static void present_original(void)
{
    check_original();
    presented = wide_frame;
    g_esp += 4;
}

void (*const hle_original_CITH_InitializeDisplay)(void) = init_original;
void (*const hle_original_CITH_UpdateFrameCamera)(void) = update_original;
void (*const hle_original_CITH_BuildPerspectiveFrustum)(void) = frustum_original;
void (*const hle_original_CITH_BuildCameraProjection)(void) = projection_original;
void (*const hle_original_CITH_PresentFrame)(void) = present_original;

static void draw_original(void)
{
    CHECK(placement == expect_placement && g_hle_original_depth > 0);
    if (placement != XBOX_D3D8_2D_AUTO) CHECK(placement_tag == HLE_MEM32(g_esp));
    if (checked_y) CHECK(HLE_MEM32(checked_y) == expected_y);
    g_esp += 4;
}

static void queue_original(void)
{
    if (checked_y) CHECK(HLE_MEM32(checked_y) == expected_y);
    cith_hud_tag_text(0);
    ++HLE_MEM32(COUNT);
    g_esp += 4;
}

void (*const hle_original_CITH_DrawHudModel)(void) = draw_original;
void (*const hle_original_CITH_DrawHudAlternative)(void) = draw_original;
void (*const hle_original_CITH_DrawHudPickupBurst)(void) = draw_original;
void (*const hle_original_CITH_QueueHudLabel)(void) = queue_original;
void (*const hle_original_CITH_DrawQueuedText)(void) = draw_original;
void (*const hle_original_CITH_DrawQueuedWrappedText)(void) = draw_original;
void (*const hle_original_CITH_DrawHudSprite)(void) = draw_original;

static void check_layout(void)
{
    enum { L = XBOX_D3D8_2D_LEFT, R = XBOX_D3D8_2D_RIGHT, C = XBOX_D3D8_2D_CENTRE };
    HLE_ARG(0) = ITEMS;
    expect_placement = L;
    hle_CITH_DrawHudModel();
    CHECK(placement == XBOX_D3D8_2D_AUTO);
    hle_CITH_QueueHudLabel();

    HLE_ARG(0) = ITEMS + 2 * 0x4c;
    expect_placement = R;
    hle_CITH_DrawHudAlternative();
    hle_CITH_QueueHudLabel();
    HLE_ARG(0) = ITEMS + 5 * 0x4c;
    expect_placement = C;
    hle_CITH_DrawHudModel();

    g_ebp = 0x200;
    HLE_MEM32(g_esp) = 0x00131602;
    HLE_MEM32(g_ebp - 0x1c) = 0;
    expect_placement = L;
    hle_CITH_DrawQueuedText();
    hle_CITH_DrawQueuedText(); /* same queue entry for shadow and color */
    HLE_MEM32(g_esp) = 0x001315E4;
    HLE_MEM32(g_ebp - 0x1c) = 1;
    expect_placement = R;
    hle_CITH_DrawQueuedWrappedText();
    HLE_MEM32(COUNT) = 1;
    cith_hud_tag_text(0);
    expect_placement = XBOX_D3D8_2D_AUTO;
    hle_CITH_DrawQueuedWrappedText();

    HLE_MEM32(g_esp) = RETURN_PC;
}

/* A later frame's menu text in a previously anchored queue record stays centred. */
static void check_anchor_frame_reset(void)
{
    HLE_MEM32(COUNT) = 3;
    cith_hud_tag_text(-1);
    HLE_MEM32(g_esp) = RETURN_PC;
    hle_CITH_PresentFrame();
    g_ebp = 0x200;
    HLE_MEM32(g_esp) = 0x00131602;
    HLE_MEM32(g_ebp - 0x1c) = 3;
    expect_placement = XBOX_D3D8_2D_AUTO;
    hle_CITH_DrawQueuedText();
    HLE_MEM32(COUNT) = 0;
    HLE_MEM32(g_esp) = RETURN_PC;
}

static void check_portrait_layout(int wide)
{
    static const uint32_t portrait_returns[] = {0x00079D11, 0x00079D70};
    expect_placement = wide ? XBOX_D3D8_2D_LEFT : XBOX_D3D8_2D_AUTO;
    for (unsigned i = 0; i < sizeof portrait_returns / sizeof *portrait_returns; ++i) {
        HLE_MEM32(g_esp) = portrait_returns[i];
        hle_CITH_DrawHudSprite();
        CHECK(placement == XBOX_D3D8_2D_AUTO);
    }
    HLE_MEM32(g_esp) = RETURN_PC;
    expect_placement = XBOX_D3D8_2D_AUTO;
    hle_CITH_DrawHudSprite();
}

static void check_boss_bar_layout(int wide)
{
    g_ebp = 0x200;
    HLE_MEM32(g_ebp + 8) = ITEMS + 10 * 0x4c;
    HLE_MEM32(g_esp) = 0x000F4309;
    cith_hud_boss_bar_begin();
    CHECK(placement == (wide ? XBOX_D3D8_2D_RIGHT : XBOX_D3D8_2D_AUTO));
    HLE_MEM32(g_esp) = 0x0009812A;
    expect_placement = wide ? XBOX_D3D8_2D_RIGHT : XBOX_D3D8_2D_AUTO;
    hle_CITH_DrawHudSprite();
    CHECK(placement == XBOX_D3D8_2D_AUTO);
    HLE_MEM32(g_esp) = RETURN_PC;
}

static void check_pickup_layout(int wide)
{
    static const uint32_t burst_returns[] = {0x00102537, 0x0010254C, 0x00102560};
    expect_placement = wide ? XBOX_D3D8_2D_LEFT : XBOX_D3D8_2D_AUTO;
    for (unsigned i = 0; i < sizeof burst_returns / sizeof *burst_returns; ++i) {
        HLE_MEM32(g_esp) = burst_returns[i];
        hle_CITH_DrawHudPickupBurst();
        CHECK(placement == XBOX_D3D8_2D_AUTO);
    }
    HLE_MEM32(g_esp) = RETURN_PC;
}

static void check_collectible_layout(unsigned level, int wide)
{
    const struct { unsigned item; float y, lift; int anchor; void (*render)(void); } cases[] = {
        {4, 161.0f, 0.0f, XBOX_D3D8_2D_LEFT, hle_CITH_DrawHudModel},
        {5, 464.0f, 22.5f, XBOX_D3D8_2D_CENTRE, hle_CITH_DrawHudModel},
        {5, 484.0f, 22.5f, XBOX_D3D8_2D_CENTRE, hle_CITH_DrawHudAlternative},
        {6, 490.0f, 30.0f, XBOX_D3D8_2D_RIGHT, hle_CITH_DrawHudModel},
        {7, 404.0f, 30.0f, XBOX_D3D8_2D_RIGHT, hle_CITH_QueueHudLabel},
    };
    HLE_MEM32(LEVEL) = level;
    wide_frame = wide;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const uint32_t item = ITEMS + cases[i].item * 0x4c;
        HLE_MEM32(g_esp) = RETURN_PC;
        HLE_ARG(0) = item;
        checked_y = item + 0x0c;
        HLE_MEM32(checked_y) = word(cases[i].y);
        expected_y = word(cases[i].y - (wide && level > 1 ? cases[i].lift : 0.0f));
        expect_placement = cases[i].anchor;
        cases[i].render();
        CHECK(HLE_MEM32(checked_y) == word(cases[i].y));
        CHECK(placement == XBOX_D3D8_2D_AUTO);
    }
    HLE_MEM32(g_esp) = RETURN_PC;
    checked_y = 0;
    wide_frame = 0;
}

static void frame(unsigned level, int wide)
{
    expect_wide = wide;
    HLE_MEM32(LEVEL) = level;
    hle_CITH_UpdateFrameCamera();
    hle_CITH_PresentFrame();
    CHECK(presented == wide && !wide_frame);
    CHECK(g_esp == STACK && g_hle_original_depth == 0);
}

/* A loading, continue or pause screen builds the stock camera in a loop of
 * its own, without CITH_UpdateFrameCamera. */
static void loop_frame(int wide)
{
    expect_wide = wide;
    call_cameras();
    CHECK(wide_frame == wide);
    hle_CITH_PresentFrame();
    CHECK(presented == wide && !wide_frame);
    CHECK(g_esp == STACK && g_hle_original_depth == 0);
}

/* A frame with no camera at all: a movie or a 2D logo screen. */
static void flat_frame(void)
{
    expect_wide = 0;
    hle_CITH_PresentFrame();
    CHECK(!presented && !wide_frame);
    CHECK(g_esp == STACK && g_hle_original_depth == 0);
}

int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    g_esp = STACK;
    HLE_MEM32(g_esp) = RETURN_PC;

    hle_CITH_InitializeDisplay();
    CHECK(!screen_space_test);
    check_portrait_layout(0);
    check_boss_bar_layout(0);
    check_pickup_layout(0);
    frame(0, 0);
    frame(1, 0);
    loop_frame(0);

    configured = 1;
    hle_CITH_InitializeDisplay();
    CHECK(screen_space_test);
    check_layout();
    check_anchor_frame_reset();
    check_portrait_layout(1);
    cith_hud_dialogue_begin();
    CHECK(placement == XBOX_D3D8_2D_CENTRE);
    cith_hud_dialogue_end();
    CHECK(placement == XBOX_D3D8_2D_AUTO);
    check_boss_bar_layout(1);
    check_pickup_layout(1);
    check_collectible_layout(2, 1);
    check_collectible_layout(1, 1);
    check_collectible_layout(2, 0);
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float ortho[16] = {2.0f / 640, 0, 0, 0, 0, 2.0f / 480, 0, 0,
                       0, 0, 0.001f, 0, -1, 1, -0.001f, 1};
    const float glyph[4][5] = {{117, -119, 2, 0, 0}, {103, -119, 2, 1, 0},
                               {117, -86, 2, 0, 1}, {103, -86, 2, 1, 1}};
    float lo = 0, hi = 0;
    CHECK(screen_space_test(D3DFVF_XYZ | D3DFVF_TEX1, glyph, sizeof glyph[0], 4,
                            identity, identity, ortho, &lo, &hi));
    CHECK(lo == 103 && hi == 117);
    ortho[11] = 1;
    ortho[15] = 0;
    CHECK(!screen_space_test(D3DFVF_XYZ | D3DFVF_TEX1, glyph, sizeof glyph[0], 4,
                             identity, identity, ortho, &lo, &hi));
    frame(0, 1); /* The front end: title, Press Start and menus. */
    frame(1, 1);
    loop_frame(1);
    flat_frame();
    frame(0, 1);
    return 0;
}
