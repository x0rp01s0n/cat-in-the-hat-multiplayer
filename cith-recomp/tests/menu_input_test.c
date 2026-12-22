#include "hle.h"
#include "input_bindings.h"
#include "platform/xbox_winnt.h"
#include "../dialogue_input.h"
#include "../sound_menu.h"

#include <stdio.h>
#include <stdlib.h>

HLE_EXPORT(CITH_MenuHandleInput);
HLE_EXPORT(CITH_MenuReadDirections);
HLE_EXPORT(CITH_PauseMenuHandleInput);
HLE_EXPORT(CITH_PauseMenuReadDirections);
HLE_EXPORT(CITH_PauseQuitConfirm);
HLE_EXPORT(CITH_PauseQuitSaveConfirm);
HLE_EXPORT(CITH_InputButtonQuery);
HLE_EXPORT(CITH_SaveMenuUpdate);
HLE_EXPORT(CITH_LoadMenuUpdate);
HLE_EXPORT(CITH_DialogueUpdate);

enum { TABLE = 0x10, PAUSE_TABLE = 0x18, SAVE = 0x20, LOAD = 0x60, MENU = 0x100,
       ROWS = 0x200, QUIT = 0x2a0, STACK = 0x300, UNITS = 0x400,
       LEVEL = 0x5F0, HOUSE = 0x600, PAUSE = 0x620, DIALOGUE = 0x780, SPEAKER = 0x784, FISH = 0x788,
       LANGUAGE_MENU = 0x800, LANGUAGE_ROWS = 0x840, DESKTOP_EXIT = 0x890 };
const uint32_t hle_var_CITH_FrontendMenuTable = TABLE;
const uint32_t hle_var_CITH_PauseMenuTable = PAUSE_TABLE;
const uint32_t hle_var_CITH_SaveMenuState = SAVE;
const uint32_t hle_var_CITH_LoadMenuState = LOAD;
const uint32_t hle_var_CITH_StorageMemoryUnits = UNITS;
const uint32_t hle_var_CITH_HouseMenuState = HOUSE;
const uint32_t hle_var_CITH_CurrentLevel = LEVEL;
const uint32_t hle_var_CITH_DialogueState = DIALOGUE;
const uint32_t hle_var_CITH_DialogueSpeaker = SPEAKER;
const uint32_t hle_var_CITH_FishCutscene = FISH;
ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS struct recomp_cpu g_cpu;
RECOMP_TLS int g_hle_original_depth;
RECOMP_TLS uint32_t g_hle_ltcg_nargs, g_hle_ltcg_esp, g_hle_ltcg_regs[6];

static uint32_t guest[0x240];
static ULONGLONG ticks;
static unsigned keys, stock, seen_a, seen_b, seen_y, seen_start;
static uint32_t click_menu;
static int click;
static float click_x, click_edge_x, click_y;
static uint32_t moved_cursor;
static unsigned stock_directions, seen_directions;
static uint32_t dialogue_key, dialogue_caller;
static unsigned seen_up, seen_unrelated_a;
static unsigned desktop_exits;
static uint32_t master_pct = 100;
static int drag_down;
static float drag_x, drag_y;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

ULONGLONG GetTickCount64(void) { return ticks; }
unsigned recomp_bindings_menu_keys(void) { return keys; }
uint32_t recomp_bindings_dialogue_key_generation(void) { return dialogue_key; }
int cith_display_menu_is_active(uint32_t menu) { return menu == MENU + 0x9c; }
int cith_display_panel_is_active(uint32_t menu) { (void)menu; return 0; }
void cith_display_menu_tick(uint32_t menu, int has_click, float cx, float cy, int wheel)
{
    (void)menu; (void)has_click; (void)cx; (void)cy; (void)wheel;
}
void cith_display_menu_on_dir(int up, int down, int left, int right)
{
    (void)up; (void)down; (void)left; (void)right;
}
void cith_display_menu_on_confirm(void) {}
int cith_display_menu_on_cancel(void) { return 1; }
int cith_display_menu_want_return(void) { return 0; }
int cith_display_reopen_pending(void) { return 0; }
int cith_display_try_reopen(uint32_t table) { (void)table; return 0; }
int recomp_menu_take_wheel(void) { return 0; }
unsigned recomp_bindings_present_mask(void) { return 1u; }
void cith_sound_settings_tick(int editing) { (void)editing; }
uint32_t cith_sound_master_percent(void) { return master_pct; }
void cith_sound_master_set_percent(uint32_t pct) { master_pct = pct > 100u ? 100u : pct; }
void cith_sound_master_set_percent_live(uint32_t pct) { master_pct = pct > 100u ? 100u : pct; }
void cith_sound_master_step(int delta)
{
    int next = (int)master_pct + delta;
    if (next < 0) next = 0;
    if (next > 100) next = 100;
    master_pct = (uint32_t)next;
}
int recomp_menu_pointer_drag(float *x, float *y)
{
    if (!drag_down)
        return 0;
    *x = drag_x;
    *y = drag_y;
    return 1;
}
int cith_language_menu_is_active(uint32_t menu) { return menu == LANGUAGE_MENU; }
int cith_pause_exit_is_active(uint32_t menu) { return menu == DESKTOP_EXIT; }
int cith_title_press_any(uint32_t return_pc) { return return_pc == 123; }
void xbox_HostExit(const char *why) { CHECK(why != NULL); ++desktop_exits; }

void recomp_menu_click_active(uint32_t menu)
{
    if (!menu || menu != click_menu)
        click = 0;
    click_menu = menu;
}

static void queue_click(int x, int y)
{
    click = 1;
    click_x = x / 640.0f;
    click_edge_x = click_x;
    click_y = y / 480.0f;
}

int recomp_menu_take_click(float *x, float *y)
{
    if (!click)
        return 0;
    click = 0;
    *x = click_x;
    *y = click_y;
    return 1;
}

int recomp_menu_take_right_click(float *x, float *y)
{
    (void)x;
    (void)y;
    return 0;
}

int recomp_menu_take_click_edges(float *x, float *y)
{
    if (!recomp_menu_take_click(x, y))
        return 0;
    *x = click_edge_x;
    return click_edge_x >= 0.0f && click_edge_x < 1.0f;
}

static void stock_query(void)
{
    g_eax = (HLE_ARG(1) & stock) ? 2 : 0;
    g_esp += 4;
}

void (*const hle_original_CITH_InputButtonQuery)(void) = stock_query;

static unsigned query_at(unsigned mask, uint32_t return_pc)
{
    uint32_t stack = g_esp;
    g_esp -= 16;
    HLE_MEM32(g_esp) = return_pc;
    HLE_ARG(0) = 0;
    HLE_ARG(1) = mask;
    HLE_ARG(2) = 2;
    hle_CITH_InputButtonQuery();
    CHECK(g_esp == stack - 16);
    g_esp = stack;
    return g_eax;
}

static unsigned query(unsigned mask) { return query_at(mask, 0); }

static void stock_dialogue(void)
{
    seen_up = query_at(0x100, 0x0007A869);
    seen_a = query_at(1, dialogue_caller);
    seen_unrelated_a = query_at(1, 0x148f2d);
    g_esp += 4;
}

void (*const hle_original_CITH_DialogueUpdate)(void) = stock_dialogue;

static void dialogue_frame(uint32_t caller, unsigned a)
{
    ticks += 16;
    dialogue_caller = caller;
    hle_CITH_DialogueUpdate();
    CHECK(g_esp == STACK && g_hle_original_depth == 0);
    CHECK(seen_a == a && seen_unrelated_a == ((stock & 1u) ? 2u : 0u));
}

static void check_fish_dialogue(void)
{
    /* House fish button follows the last drawn caption, not the viewport edge. */
    HLE_MEM32(DIALOGUE) = 2;
    HLE_MEM32(SPEAKER) = 1;
    cith_house_dialogue_continue_caption(105, 375, 95);
    dialogue_frame(0x0007A8B1, 0);
    queue_click(300, 385);
    dialogue_frame(0x0007A8B1, 0);
    queue_click(135, 385);
    click_edge_x = -1.0f;
    dialogue_frame(0x0007A8B1, 2);
    queue_click(135, 385);
    dialogue_frame(0x0007A74F, 0);
    dialogue_frame(0x0007A8B1, 0);
    ++dialogue_key;
    dialogue_frame(0x0007A8B1, 0);

    /* Opening a level's fish panel doesn't reuse the preceding key or click. */
    HLE_MEM32(SPEAKER) = 0;
    HLE_MEM32(FISH) = 1;
    ++dialogue_key;
    queue_click(135, 385);
    dialogue_frame(0x0007A8B1, 0);
    dialogue_frame(0x0007A8B1, 0);
    ++dialogue_key;
    dialogue_frame(0x0007A6AF, 2);
    dialogue_frame(0x0007A6AF, 0);
    ++dialogue_key;
    dialogue_frame(0x0007A74F, 2);
    stock = 0x100; /* Up remains the original back action, not an advance event. */
    dialogue_frame(0x0007A8B1, 0);
    CHECK(seen_up == 2);
    stock = 1;
    dialogue_frame(0x0007A8B1, 2);
    stock = 0;
    ++dialogue_key;
    dialogue_frame(0x0007A8B1, 2);
    HLE_MEM32(DIALOGUE) = 0;
    dialogue_frame(0x0007A8B1, 0);
    recomp_menu_click_active(0);
}

static void stock_menu(void)
{
    if (moved_cursor)
        ++*(int16_t *)HLE_PTR(moved_cursor);
    seen_y = query(8);
    /* Destructive stock modals poll A even after B. */
    seen_b = query(2);
    seen_a = query(1);
    seen_start = query(0x1000);
    g_esp += 4;
}

static void stock_menu_read_directions(void)
{
    for (unsigned i = 0; i < 4; ++i)
        HLE_MEM32(HLE_ARG(i)) = !!(stock_directions & (1u << i));
    g_esp += 4;
}

static void stock_menu_with_directions(void (*read_directions)(void))
{
    uint32_t stack = g_esp;
    g_esp -= 24;
    HLE_MEM32(g_esp) = 0x148f2d;
    for (unsigned i = 0; i < 4; ++i)
        HLE_ARG(i) = 0x560 + 4 * i;
    HLE_ARG(4) = 0;
    read_directions();
    CHECK(g_esp == stack - 24);
    g_esp = stack;
    seen_directions = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (HLE_MEM32(0x560 + 4 * i))
            seen_directions |= 1u << i;
    stock_menu();
}

static void stock_frontend(void) { stock_menu_with_directions(hle_CITH_MenuReadDirections); }
static void stock_pause(void) { stock_menu_with_directions(hle_CITH_PauseMenuReadDirections); }
static void stock_quit(void)
{
    uint32_t menu = HLE_ARG(0);
    stock_menu();
    if (HLE_MEM32(menu + 0x14) == 1 && (seen_a || seen_b))
        HLE_MEM32(menu + 0x14) = seen_b ? 3 : 4;
}
void (*const hle_original_CITH_MenuReadDirections)(void) = stock_menu_read_directions;
void (*const hle_original_CITH_PauseMenuReadDirections)(void) = stock_menu_read_directions;
void (*const hle_original_CITH_MenuHandleInput)(void) = stock_frontend;
void (*const hle_original_CITH_PauseMenuHandleInput)(void) = stock_pause;
void (*const hle_original_CITH_PauseQuitConfirm)(void) = stock_quit;
void (*const hle_original_CITH_PauseQuitSaveConfirm)(void) = stock_menu;
void (*const hle_original_CITH_SaveMenuUpdate)(void) = stock_menu;
void (*const hle_original_CITH_LoadMenuUpdate)(void) = stock_menu;

static void frame(void (*wrapper)(void), unsigned held, unsigned a, unsigned b)
{
    ticks += 16;
    keys = held;
    seen_a = seen_b = 99;
    wrapper();
    CHECK(g_esp == STACK && g_hle_original_depth == 0);
    CHECK(seen_a == a && seen_b == b);
}

static void check_house_portal(void)
{
    HLE_MEM32(LEVEL) = 1;
    HLE_MEM32(HOUSE) = 0xA;
    CHECK(query_at(1, 0x154565) == 0);
    queue_click(310, 221);
    CHECK(query_at(1, 0x154565) == 0);
    queue_click(75, 422); /* A centered-only click in a blank wide gap stays inert. */
    click_edge_x = -1.0f;
    CHECK(query_at(1, 0x154565) == 0 && !click);
    queue_click(75, 422);
    CHECK(query_at(1, 0x154565) == 2);
    queue_click(-30, 422);
    click_edge_x = 75.0f / 640.0f; /* Wide left caption lies outside the centered pane. */
    CHECK(query_at(1, 0x154565) == 2);
    keys = RECOMP_MENU_ENTER;
    CHECK(query(1) == 0);
    CHECK(query_at(1, 0x154565) == 2);
    CHECK(query_at(1, 0x154565) == 0);

    HLE_MEM32(HOUSE) = 0xD;
    CHECK(query_at(2, 0x155659) == 0);
    CHECK(query_at(1, 0x155689) == 0);
    keys = 0;
    CHECK(query_at(2, 0x155659) == 0);
    queue_click(592, 422);
    CHECK(query_at(2, 0x155659) == 2);
    queue_click(697, 422);
    click_edge_x = 592.0f / 640.0f;
    CHECK(query_at(2, 0x155659) == 2);
    queue_click(53, 422);
    CHECK(query_at(2, 0x155659) == 0);
    CHECK(query_at(1, 0x155689) == 2);

    keys = RECOMP_MENU_ENTER;
    CHECK(query_at(2, 0x155659) == 0);
    CHECK(query_at(1, 0x155689) == 2);
    keys = RECOMP_MENU_ESCAPE;
    stock = 0x1000;
    CHECK(query_at(0x1000, 0xA83F5) == 0);
    HLE_MEM32(LEVEL) = 6;
    CHECK(query_at(0x1000, 0xA83F5) == 2); /* A stale House prompt cannot eat Start in Clock. */
    HLE_MEM32(LEVEL) = 1;
    CHECK(query_at(2, 0x155659) == 2);
    HLE_MEM32(HOUSE) = 0xA;
    CHECK(query_at(0x1000, 0xA83F5) == 0);
    keys = 0;
    CHECK(query_at(0x1000, 0xA83F5) == 2);
    HLE_MEM32(LEVEL) = 0;
    stock = 0;
    recomp_menu_click_active(0);
}

int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    g_esp = STACK;
    ticks = 1;
    check_house_portal();
    check_fish_dialogue();
    uint8_t *save = HLE_PTR(SAVE);
    HLE_MEM32(TABLE) = MENU;
    HLE_MEM32(MENU) = ROWS;
    *(uint8_t *)HLE_PTR(MENU + 4) = 2;
    HLE_MEM32(ROWS + 4) = 3; /* Hidden stock row before the visible one. */
    HLE_ARG(0) = MENU;

    frame(hle_CITH_MenuHandleInput, RECOMP_MENU_ENTER, 0, 0);
    CHECK(click_menu == MENU);
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    queue_click(420, 140);
    click_edge_x = -1.0f; /* Frontend rows continue to use their centered coordinates. */
    frame(hle_CITH_MenuHandleInput, 0, 2, 0);
    CHECK(*(const int16_t *)HLE_PTR(MENU + 6) == 1 && click == 0);
    queue_click(80, 426);
    frame(hle_CITH_MenuHandleInput, 0, 2, 0);
    queue_click(561, 425); /* The main screen does not draw a Back label. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);

    *(uint8_t *)HLE_PTR(MENU + 4) = 3;
    HLE_MEM32(ROWS + 4) = 0;
    *(int16_t *)HLE_PTR(MENU + 6) = 0;
    queue_click(420, 216); /* The desktop Exit Game action occupies the third visible row. */
    frame(hle_CITH_MenuHandleInput, 0, 2, 0);
    CHECK(*(const int16_t *)HLE_PTR(MENU + 6) == 2);
    queue_click(80, 426); /* Select acts on the current row without changing it. */
    frame(hle_CITH_MenuHandleInput, 0, 2, 0);
    CHECK(*(const int16_t *)HLE_PTR(MENU + 6) == 2);
    queue_click(420, 254); /* Empty space below Exit must not activate it. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    HLE_MEM32(ROWS + 4) = 3;

    HLE_ARG(0) = MENU + 0x68;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    queue_click(561, 425);
    stock = 1;
    frame(hle_CITH_MenuHandleInput, 0, 0, 2);
    stock = 0;

    uint32_t display = MENU + 0x9c;
    HLE_ARG(0) = display;
    HLE_MEM32(display) = ROWS;
    *(uint8_t *)HLE_PTR(display + 4) = 5;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    queue_click(420, 254);
    frame(hle_CITH_MenuHandleInput, 0, 2, 0);
    CHECK(*(const int16_t *)HLE_PTR(display + 6) == 4);

    uint32_t sound = MENU + 0xd0;
    HLE_ARG(0) = sound;
    HLE_MEM32(sound) = ROWS + 0x70;
    *(uint8_t *)HLE_PTR(sound + 4) = 5;
    stock_directions = 1u << 3;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == (1u << 3));
    cith_sound_slider_layout(sound, 1, 165, 25, (const float[]){484, 492, 589, 600});
    queue_click(489, 177); /* The localized, unselected slider is farther right. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(*(const int16_t *)HLE_PTR(sound + 6) == 1 && seen_directions == (1u << 2));
    stock_directions = 1u << 2;
    cith_sound_slider_layout(sound, 1, 161, 30, (const float[]){503, 513, 608, 620});
    queue_click(614, 177); /* The selected glyph may extend past the old label hit zone. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == (1u << 3));
    stock_directions = 0;
    queue_click(568, 177); /* Direct bar click jumps target and steps right onto the chosen bar. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == (1u << 3) && HLE_MEM32(ROWS + 0x70 + 1 * 16 + 12) == 5);
    queue_click(470, 177); /* Clicking left of the slider arrow does not adjust it. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == 0);
    cith_sound_slider_layout(sound, 3, 244, 22, (const float[]){455, 464, 562, 574});
    queue_click(460, 254);
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(*(const int16_t *)HLE_PTR(sound + 6) == 3 && seen_directions == (1u << 2));
    cith_sound_slider_layout(sound, 4, 282, 22, (const float[]){455, 464, 562, 574});
    queue_click(568, 292); /* Row 4 (Master Volume) arrow click adjusts row 4. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(*(const int16_t *)HLE_PTR(sound + 6) == 4 && seen_directions == (1u << 3));
    /* Track spans [469, 557] (88 px) -> maps smoothly to 0..100% on click and drag. */
    queue_click(513, 292);
    drag_down = 1;
    drag_x = 513.0f / 640.0f;
    drag_y = 292.0f / 480.0f;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == 0 && master_pct == 50);
    /* Dragging smoothly left to 0% and right to 100% updates master_pct continuously. */
    drag_x = 460.0f / 640.0f;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(master_pct == 0);
    drag_x = 470.0f / 640.0f;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(master_pct == 1);
    drag_x = 570.0f / 640.0f;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(master_pct == 100);
    drag_down = 0;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    /* Holding Left/Right on Row 4 steps once immediately, then smoothly after 320 ms. */
    master_pct = 50;
    stock_directions = 1u << 3;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == (1u << 3) && master_pct == 50);
    ticks += 100;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == 0 && master_pct == 50);
    ticks += 250;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == 0 && master_pct == 51);
    ticks += 40;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == 0 && master_pct == 52);
    stock_directions = 0;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    queue_click(333, 216); /* Clicking a volume label selects but does not change it. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(*(const int16_t *)HLE_PTR(sound + 6) == 2 && seen_directions == 0);
    ticks += 250;
    queue_click(460, 254); /* An expired draw cannot change a volume. */
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == 0);
    queue_click(420, 138);
    frame(hle_CITH_MenuHandleInput, 0, 2, 0);

    HLE_ARG(0) = LANGUAGE_MENU;
    HLE_MEM32(LANGUAGE_MENU) = LANGUAGE_ROWS;
    *(uint8_t *)HLE_PTR(LANGUAGE_MENU + 4) = 6;
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    queue_click(420, 332);
    frame(hle_CITH_MenuHandleInput, 0, 2, 0);
    CHECK(*(const int16_t *)HLE_PTR(LANGUAGE_MENU + 6) == 5);
    queue_click(420, 370);
    frame(hle_CITH_MenuHandleInput, 0, 0, 0);
    queue_click(552, 424);
    frame(hle_CITH_MenuHandleInput, 0, 0, 2);

    HLE_MEM32(PAUSE_TABLE) = PAUSE;
    HLE_MEM32(PAUSE) = ROWS;
    *(uint8_t *)HLE_PTR(PAUSE + 4) = 6;
    HLE_ARG(0) = PAUSE;
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 0);
    queue_click(320, 188);
    frame(hle_CITH_PauseMenuHandleInput, 0, 2, 0);
    CHECK(*(const int16_t *)HLE_PTR(PAUSE + 6) == 2);
    queue_click(95, 424);
    frame(hle_CITH_PauseMenuHandleInput, 0, 2, 0);
    queue_click(445, 424); /* The Continue caption is wider than the old Exit. */
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 2);

    uint32_t pause_options = PAUSE + 0x9c;
    HLE_ARG(0) = pause_options;
    HLE_MEM32(pause_options) = 0x740;
    *(uint8_t *)HLE_PTR(pause_options + 4) = 4;
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 0);
    CHECK(HLE_MEM32(0x740 + 3 * 16 + 4) == 3);
    queue_click(320, 190);
    frame(hle_CITH_PauseMenuHandleInput, 0, 2, 0);
    CHECK(*(const int16_t *)HLE_PTR(pause_options + 6) == 1);

    uint32_t pause_sound = PAUSE + 0xd0;
    HLE_ARG(0) = pause_sound;
    HLE_MEM32(pause_sound) = ROWS + 0x70;
    *(uint8_t *)HLE_PTR(pause_sound + 4) = 4;
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 0);
    cith_sound_slider_layout(pause_sound, 1, 171, 33, (const float[]){350, 362, 463, 475});
    queue_click(355, 190);
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 0);
    CHECK(*(const int16_t *)HLE_PTR(pause_sound + 6) == 1 && seen_directions == (1u << 2));
    queue_click(469, 190);
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 0);
    CHECK(seen_directions == (1u << 3));
    queue_click(95, 424); /* A volume row shows Adjust, not Select. */
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 0);
    queue_click(552, 424);
    frame(hle_CITH_PauseMenuHandleInput, 0, 0, 2);
    queue_click(320, 144);
    frame(hle_CITH_PauseMenuHandleInput, 0, 2, 0);

    queue_click(520, 421);
    HLE_ARG(0) = QUIT;
    HLE_MEM32(QUIT + 0x14) = 1;
    frame(hle_CITH_PauseQuitConfirm, 0, 0, 0);
    CHECK(click == 0);
    queue_click(520, 421);
    frame(hle_CITH_PauseQuitConfirm, 0, 0, 2);
    HLE_MEM32(QUIT + 0x14) = 1;
    queue_click(85, 421);
    frame(hle_CITH_PauseQuitConfirm, 0, 2, 0);
    CHECK(HLE_MEM32(QUIT + 0x14) == 4 && desktop_exits == 0);
    HLE_MEM32(QUIT + 0x14) = 1;
    frame(hle_CITH_PauseQuitSaveConfirm, RECOMP_MENU_ENTER, 0, 0);
    frame(hle_CITH_PauseQuitSaveConfirm, 0, 0, 0);
    frame(hle_CITH_PauseQuitSaveConfirm, RECOMP_MENU_ENTER | RECOMP_MENU_ESCAPE, 0, 2);

    HLE_ARG(0) = DESKTOP_EXIT;
    HLE_MEM32(DESKTOP_EXIT + 0x14) = 1;
    frame(hle_CITH_PauseQuitConfirm, 0, 0, 0);
    frame(hle_CITH_PauseQuitConfirm, RECOMP_MENU_ESCAPE, 0, 2);
    CHECK(HLE_MEM32(DESKTOP_EXIT + 0x14) == 3 && desktop_exits == 0);
    HLE_MEM32(DESKTOP_EXIT + 0x14) = 1;
    frame(hle_CITH_PauseQuitConfirm, 0, 0, 0);
    queue_click(85, 421);
    frame(hle_CITH_PauseQuitConfirm, 0, 2, 0);
    CHECK(HLE_MEM32(DESKTOP_EXIT + 0x14) == 4 && desktop_exits == 1);
    frame(hle_CITH_PauseQuitConfirm, 0, 0, 0);
    CHECK(desktop_exits == 1);

    int8_t *save_device = HLE_PTR(SAVE + 0x2a);
    int16_t *save_slot = HLE_PTR(SAVE + 0x2c);
    *(uint8_t *)HLE_PTR(UNITS) = 1; /* Hidden. */
    *(uint8_t *)HLE_PTR(UNITS + 0x22) = 2; /* Visible but disabled. */
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    queue_click(86, 145);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    CHECK(*save_device == 0);
    queue_click(86, 165);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    CHECK(*save_device == 3);
    queue_click(90, 420);
    frame(hle_CITH_SaveMenuUpdate, 0, 2, 0);

    for (unsigned unit = 0; unit < 8; ++unit)
        *(uint8_t *)HLE_PTR(UNITS + unit * 0x22) = 1;
    queue_click(91, 128);
    frame(hle_CITH_SaveMenuUpdate, 0, 2, 0);
    CHECK(*save_device == 0);

    *save = 1;
    save_slot[0] = 4;
    save_slot[2] = 4;
    save_slot[4] = 7;
    /* A click queued by the device screen cannot commit on the next panel. */
    queue_click(90, 420);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    CHECK(click == 0);
    queue_click(90, 198);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    CHECK(*save_slot == 4);
    queue_click(90, 162);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    CHECK(*save_slot == 5);
    queue_click(90, 162);
    frame(hle_CITH_SaveMenuUpdate, 0, 2, 0);
    CHECK(*save_slot == 5 && seen_y == 0);
    queue_click(90, 162);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    queue_click(300, 420);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    CHECK(seen_y == 2);
    moved_cursor = SAVE + 0x2c;
    queue_click(90, 420);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    CHECK(*save_slot == 6);
    moved_cursor = 0;

    /* The load screen has its own cursor and scroll state. */
    int16_t *load_slot = HLE_PTR(LOAD + 0xc);
    frame(hle_CITH_LoadMenuUpdate, 0, 0, 0);
    queue_click(90, 420);
    frame(hle_CITH_LoadMenuUpdate, 0, 2, 0);
    HLE_MEM32(LOAD) = 1;
    load_slot[0] = 9;
    load_slot[2] = 9;
    load_slot[4] = 11;
    frame(hle_CITH_LoadMenuUpdate, 0, 0, 0);
    queue_click(100, 160);
    frame(hle_CITH_LoadMenuUpdate, 0, 0, 0);
    CHECK(*load_slot == 10 && *save_slot == 6);
    queue_click(100, 145); /* Clicking a different row does not commit it. */
    frame(hle_CITH_LoadMenuUpdate, 0, 0, 0);
    CHECK(*load_slot == 9);
    queue_click(100, 145);
    frame(hle_CITH_LoadMenuUpdate, 0, 2, 0);
    CHECK(seen_y == 0);
    queue_click(90, 420);
    frame(hle_CITH_LoadMenuUpdate, 0, 2, 0);

    *save = 4; /* Overwrite confirmation. */
    frame(hle_CITH_SaveMenuUpdate, RECOMP_MENU_ENTER, 0, 0);
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    frame(hle_CITH_SaveMenuUpdate, RECOMP_MENU_ENTER | RECOMP_MENU_ESCAPE, 0, 2);
    queue_click(520, 421);
    stock = 1 | 0x1000; /* Controller A/Start cannot override the mouse cancel. */
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 2);
    CHECK(seen_start == 0);
    stock = 0;
    queue_click(320, 217); /* Modal body is not an implicit confirm button. */
    frame(hle_CITH_SaveMenuUpdate, 0, 0, 0);
    queue_click(95, 420);
    frame(hle_CITH_SaveMenuUpdate, 0, 2, 0);

    HLE_MEM32(LOAD) = 2; /* Delete confirmation. */
    frame(hle_CITH_LoadMenuUpdate, RECOMP_MENU_ENTER, 0, 0);
    frame(hle_CITH_LoadMenuUpdate, 0, 0, 0);
    frame(hle_CITH_LoadMenuUpdate, RECOMP_MENU_ENTER | RECOMP_MENU_ESCAPE, 0, 2);

    stock = 1;
    CHECK(query(1) == 2 && query(2) == 0);
    stock = 2;
    CHECK(query(1) == 0 && query(2) == 2);
    stock = 0;
    CHECK(query(1) == 0 && query(2) == 0);
    return 0;
}
