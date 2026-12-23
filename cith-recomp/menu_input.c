#include "cith_va_map.h"
#include "hle.h"
#include "input_bindings.h"
#include "platform/xbox_winnt.h"
#include "dialogue_input.h"
#include "sound_menu.h"
#include <math.h>

HLE_ORIGINAL(CITH_MenuHandleInput);
HLE_ORIGINAL(CITH_MenuReadDirections);
HLE_ORIGINAL(CITH_PauseMenuHandleInput);
HLE_ORIGINAL(CITH_PauseMenuReadDirections);
HLE_ORIGINAL(CITH_PauseQuitConfirm);
HLE_ORIGINAL(CITH_PauseQuitSaveConfirm);
HLE_ORIGINAL(CITH_InputButtonQuery);
HLE_ORIGINAL(CITH_SaveMenuUpdate);
HLE_ORIGINAL(CITH_LoadMenuUpdate);
HLE_ORIGINAL(CITH_DialogueUpdate);
HLE_IMPORT_VAR(CITH_FrontendMenuTable);
HLE_IMPORT_VAR(CITH_PauseMenuTable);
HLE_IMPORT_VAR(CITH_SaveMenuState);
HLE_IMPORT_VAR(CITH_LoadMenuState);
HLE_IMPORT_VAR(CITH_StorageMemoryUnits);
HLE_IMPORT_VAR(CITH_HouseMenuState);
HLE_IMPORT_VAR(CITH_CurrentLevel);
HLE_IMPORT_VAR(CITH_DialogueSpeaker);
HLE_IMPORT_VAR(CITH_DialogueState);
HLE_IMPORT_VAR(CITH_FishCutscene);

void recomp_menu_click_active(uint32_t menu_cookie);
int recomp_menu_take_click(float *x, float *y);
int recomp_menu_take_right_click(float *x, float *y);
int recomp_menu_take_click_edges(float *x, float *y);
int recomp_menu_pointer_drag(float *x, float *y);
int recomp_menu_take_wheel(void);
int cith_display_menu_is_active(uint32_t menu);
int cith_language_menu_is_active(uint32_t menu);
int cith_pause_exit_is_active(uint32_t menu);
int cith_pause_exit_submenu_is_active(uint32_t menu);
int cith_title_press_any(uint32_t return_pc);
void xbox_HostExit(const char *why);

enum { BUTTON_A = 1, BUTTON_B = 2, BUTTON_Y = 8, BUTTON_START = 0x1000, BUTTON_BACK = 0x2000 };

typedef struct {
    uint32_t menu;
    uint64_t time;
    unsigned held;
    unsigned pressed;
    unsigned mouse_button;
    uint32_t selection;
    int selected_row;
    int device;
    int cancel_wins;
    int sound_master_selected;
    int display_panel;
} DesktopMenuInput;

static RECOMP_TLS DesktopMenuInput input;

/* PAL COMMS shares its controls between the portrait and 3D fish scenes. */
enum {
    DIALOGUE_VISIBLE = 2, PORTRAIT_FISH = 1, SCENE_FISH = 0,
    DIALOGUE_SHOW_PAGE_RETURN = CITH_VA_0007A6AF,
    DIALOGUE_NEXT_PAGE_RETURN = CITH_VA_0007A74F,
    DIALOGUE_CONTINUE_RETURN = CITH_VA_0007A8B1,
};

static RECOMP_TLS struct {
    float x, y, width;
    uint64_t drawn_at;
    uint32_t last_key;
    int was_level_fish, advance_key, advance_click;
} dialogue;

int cith_house_fish_dialogue(void)
{
    return hle_var_CITH_FishCutscene && hle_var_CITH_DialogueSpeaker &&
        HLE_MEM32(hle_var_CITH_FishCutscene) == 0 &&
        HLE_MEM32(hle_var_CITH_DialogueSpeaker) == PORTRAIT_FISH;
}

int cith_level_fish_dialogue(void)
{
    return hle_var_CITH_FishCutscene && hle_var_CITH_DialogueSpeaker &&
        HLE_MEM32(hle_var_CITH_FishCutscene) != 0 &&
        HLE_MEM32(hle_var_CITH_DialogueSpeaker) == SCENE_FISH;
}

void cith_house_dialogue_continue_caption(float x, float y, float width)
{
    if (!(width > 0 && width < 640.0f)) return;
    dialogue.x = x;
    dialogue.y = y;
    dialogue.width = width;
    dialogue.drawn_at = GetTickCount64();
}

#ifdef CITH_COOP_DIRECT_HOOKS
#include "pal-dialogue.h"
void __wrap_hle_CITH_DialogueUpdate(void);
void __real_hle_CITH_DialogueUpdate(void);
HLE_EXPORT(CITH_DialogueUpdate) { __wrap_hle_CITH_DialogueUpdate(); }
void __real_hle_CITH_DialogueUpdate(void)
#else
HLE_EXPORT(CITH_DialogueUpdate)
#endif
{
    dialogue.advance_key = dialogue.advance_click = 0;
    const int visible = hle_var_CITH_DialogueState &&
        HLE_MEM32(hle_var_CITH_DialogueState) == DIALOGUE_VISIBLE;
    const int level_fish = visible && cith_level_fish_dialogue();
    const uint32_t key = recomp_bindings_dialogue_key_generation();
    /* Don't reuse a key that entered the cutscene, or steps between pages. */
    dialogue.advance_key = level_fish && dialogue.was_level_fish && key != dialogue.last_key;
    dialogue.was_level_fish = level_fish;
    dialogue.last_key = key;

    if (!visible || !cith_house_fish_dialogue()) {
        dialogue.width = 0;
    } else if (dialogue.width > 0 && GetTickCount64() - dialogue.drawn_at < 150u
#ifdef CITH_COOP_DIRECT_HOOKS
               && !pal_dialogue_host_active()
#endif
    ) {
        float x, y;
        recomp_menu_click_active(hle_var_CITH_DialogueState);
        if (recomp_menu_take_click(&x, &y)) {
            x *= 640.0f;
            y *= 480.0f;
            dialogue.advance_click = x >= dialogue.x - 6.0f && x < dialogue.x + dialogue.width + 6.0f &&
                y >= dialogue.y - 5.0f && y < dialogue.y + 35.0f;
        }
    }
    HLE_CALL_ORIGINAL(CITH_DialogueUpdate);
    dialogue.advance_key = dialogue.advance_click = 0;
}

static DesktopMenuInput menu_keys(uint32_t menu, DesktopMenuInput *previous)
{
    DesktopMenuInput current = {.menu = menu, .time = GetTickCount64(), .held = recomp_bindings_menu_keys()};
    /* A held key that opened this panel must not also select its first row. */
    if (menu == previous->menu && current.time - previous->time < 250u)
        current.pressed = current.held & ~previous->held;
    if (current.pressed & RECOMP_MENU_ESCAPE)
        current.pressed = RECOMP_MENU_ESCAPE;
    *previous = current;
    return current;
}

static int house_portal_button(uint32_t caller, unsigned mask)
{
    enum {
        PORTAL_ENTER = CITH_VA_00154565, PORTAL_NO = CITH_VA_00155659, PORTAL_YES = CITH_VA_00155689,
        OPEN_PAUSE = CITH_VA_000A83F5, HOUSE_LEVEL = 1,
        CHOOSE_PORTAL = 0xA, OPENING_CONFIRM = 0xC, CONFIRM_PORTAL = 0xD,
    };
    static RECOMP_TLS DesktopMenuInput previous;
    static RECOMP_TLS unsigned choice;
    static RECOMP_TLS uint64_t cancelled_at;

    if (caller == OPEN_PAUSE && mask == BUTTON_START) {
        if (HLE_MEM32(hle_var_CITH_CurrentLevel) != HOUSE_LEVEL)
            return -1;
        unsigned state = hle_var_CITH_HouseMenuState ? HLE_MEM32(hle_var_CITH_HouseMenuState) : 0;
        /* Gameplay asks for Start separately, even in the middle of a House prompt. */
        if ((state == OPENING_CONFIRM || state == CONFIRM_PORTAL ||
             (state == CHOOSE_PORTAL && cancelled_at && GetTickCount64() - cancelled_at < 150u)) &&
            (recomp_bindings_menu_keys() & RECOMP_MENU_ESCAPE))
            return 0;
        return -1;
    }

    int choose = caller == PORTAL_ENTER && mask == BUTTON_A;
    int no = caller == PORTAL_NO && mask == BUTTON_B;
    if (caller == PORTAL_YES && mask == BUTTON_A)
        return choice == BUTTON_A ? 2 : -1;
    if (!choose && !no)
        return -1;

    uint32_t cookie = hle_var_CITH_HouseMenuState + (choose ? CHOOSE_PORTAL : CONFIRM_PORTAL);
    DesktopMenuInput current = menu_keys(cookie, &previous);
    recomp_menu_click_active(cookie);
    choice = 0;
    if (no && (current.pressed & RECOMP_MENU_ESCAPE)) {
        choice = BUTTON_B;
        cancelled_at = current.time;
    } else if (current.pressed & RECOMP_MENU_ENTER) {
        choice = BUTTON_A;
    }

    /* House captions follow the viewport edges; hit ranges stay at stock scale. */
    float x, y;
    if (!choice && recomp_menu_take_click_edges(&x, &y) && y >= 400.0f / 480.0f && y < 446.0f / 480.0f) {
        if (x >= 24.0f / 640.0f && x < 178.0f / 640.0f)
            choice = BUTTON_A;
        else if (no && x >= 500.0f / 640.0f && x < 617.0f / 640.0f)
            choice = BUTTON_B;
    }
    return choice == mask ? 2 : -1;
}

static int footer_click(float x, float y, int select, int back_left);

/* The House gallery (clip grid and clip viewer) polls the pad outside every menu wrapper, so Escape and
 * Enter never reached it. Browsing asks B (leave) then A (open); the viewer asks A then B (close). */
static int house_gallery_button(uint32_t caller, unsigned mask)
{
    enum {
        GALLERY_BACK = CITH_VA_0014D92C, GALLERY_OPEN = CITH_VA_0014D978,
        VIEWER_CLOSE_A = CITH_VA_0014DD75, VIEWER_CLOSE_B = CITH_VA_0014DD8A,
    };
    static RECOMP_TLS DesktopMenuInput previous;
    static RECOMP_TLS unsigned pressed;
    static RECOMP_TLS unsigned mouse_btn;
    if (caller == GALLERY_BACK || caller == VIEWER_CLOSE_A) {
        /* Distinct cookies: the key that opened the viewer or the grid must not act again. */
        pressed = menu_keys(caller, &previous).pressed;
        mouse_btn = 0;
        recomp_menu_click_active(caller);
        float x = 0.0f, y = 0.0f;
        if (!(pressed & (RECOMP_MENU_ESCAPE | RECOMP_MENU_ENTER))) {
            if (caller == GALLERY_BACK) {
                if (recomp_menu_take_click(&x, &y)) {
                    const float px = x * 640.0f;
                    const float py = y * 480.0f;
                    int best = -1;
                    float best_d2 = 1e30f;
                    for (unsigned i = 0; i < 40u; ++i) {
                        float gx = 0.0f, gy = 0.0f;
                        memcpy(&gx, HLE_PTR(CITH_VA_0026C7C0 + i * 12u), sizeof gx);
                        memcpy(&gy, HLE_PTR(CITH_VA_0026C7C0 + i * 12u + 4u), sizeof gy);
                        const float dx = px - gx;
                        const float dy = py - gy;
                        if (fabsf(dx) <= 30.0f && fabsf(dy) <= 30.0f) {
                            const float d2 = dx * dx + dy * dy;
                            if (d2 < best_d2) {
                                best_d2 = d2;
                                best = (int)i;
                            }
                        }
                    }
                    if (best >= 0) {
                        HLE_MEM32(CITH_VA_00269154) = (uint32_t)best;
                        mouse_btn = BUTTON_A;
                    } else {
                        mouse_btn = (unsigned)footer_click(x, y, 1, 420);
                    }
                } else if (recomp_menu_take_right_click(&x, &y)) {
                    mouse_btn = BUTTON_B;
                }
            } else {
                if (recomp_menu_take_click(&x, &y) || recomp_menu_take_right_click(&x, &y))
                    mouse_btn = BUTTON_B;
            }
        }
    } else if (caller != GALLERY_OPEN && caller != VIEWER_CLOSE_B) {
        return -1;
    }
    if (mask == BUTTON_B && (caller == GALLERY_BACK || caller == VIEWER_CLOSE_B))
        return ((pressed & RECOMP_MENU_ESCAPE) || mouse_btn == BUTTON_B) ? 2 : -1;
    if (mask == BUTTON_A && (caller == GALLERY_OPEN || caller == VIEWER_CLOSE_A))
        return ((pressed & RECOMP_MENU_ENTER) || mouse_btn == BUTTON_A) ? 2 : -1;
    return -1;
}

static int select_menu_row(uint32_t menu, unsigned row)
{
    if (row >= *(const uint8_t *)HLE_PTR(menu + 4))
        return 0;
    const uint32_t state = HLE_MEM32(HLE_MEM32(menu) + row * 16 + 4);
    if (state == 2 || state == 3)
        return 0;
    *(int16_t *)HLE_PTR(menu + 6) = (int16_t)row;
    return 1;
}

static int select_visible_row(uint32_t menu, int hit)
{
    uint32_t rows = HLE_MEM32(menu);
    unsigned count = *(const uint8_t *)HLE_PTR(menu + 4);
    for (unsigned row = 0; row < count; ++row) {
        uint32_t state = HLE_MEM32(rows + row * 16 + 4);
        if (state == 3) /* Hidden by the stock renderer. */
            continue;
        if (hit-- == 0)
            return select_menu_row(menu, row);
    }
    return 0;
}

enum { MOUSE_MENU_LEFT = 0x400, MOUSE_MENU_RIGHT = 0x800, MOUSE_MENU_CONSUMED = 0x10000 };

static int footer_click(float x, float y, int select, int back_left)
{
    if (y < 400.0f / 480.0f || y >= 448.0f / 480.0f)
        return 0;
    if (select && x >= 30.0f / 640.0f && x < 175.0f / 640.0f)
        return BUTTON_A;
    if (back_left && x >= back_left / 640.0f && x < 619.0f / 640.0f)
        return BUTTON_B;
    return 0;
}

static RECOMP_TLS struct {
    uint32_t menu;
    uint64_t drawn_at;
    float y, height, arrows[4];
} sound_sliders[4];
static RECOMP_TLS uint32_t master_drag_menu;

static uint32_t master_pct_from_x(float x, const float arrows[4])
{
    const float x0 = arrows[1] + 5.0f;
    const float x1 = arrows[2] - 5.0f;
    const float span = x1 - x0;
    float t = span > 0.0f ? (x - x0) / span : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    int pct = (int)(t * 100.0f + 0.5f);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return (uint32_t)pct;
}

static void update_master_drag(uint32_t menu, int sound)
{
    if (!sound || !master_drag_menu || master_drag_menu != menu) {
        if (master_drag_menu && (!sound || master_drag_menu != menu))
            master_drag_menu = 0;
        return;
    }
    const uint64_t now = GetTickCount64();
    if (sound_sliders[3].menu != menu || now - sound_sliders[3].drawn_at >= 250u ||
        !(sound_sliders[3].arrows[2] > sound_sliders[3].arrows[1] + 10.0f)) {
        master_drag_menu = 0;
        return;
    }
    float dx = 0.0f, dy = 0.0f;
    if (!recomp_menu_pointer_drag(&dx, &dy)) {
        master_drag_menu = 0;
        /* Flush final dragged value to disk immediately on release. */
        cith_sound_master_set_percent(cith_sound_master_percent());
        return;
    }
    (void)dy;
    select_menu_row(menu, 4);
    cith_sound_master_set_percent_live(master_pct_from_x(dx * 640.0f, sound_sliders[3].arrows));
}

void cith_sound_slider_layout(uint32_t menu, unsigned row, float y, float height, const float x[4])
{
    if (row < 1 || row > 4)
        return;
    --row;
    sound_sliders[row].menu = menu;
    sound_sliders[row].drawn_at = GetTickCount64();
    sound_sliders[row].y = y;
    sound_sliders[row].height = height;
    for (unsigned i = 0; i < 4; ++i)
        sound_sliders[row].arrows[i] = x[i];
}

static int sound_arrow(uint32_t menu, float x, float y)
{
    const uint64_t now = GetTickCount64();
    x *= 640.0f;
    y *= 480.0f;
    for (unsigned i = 0; i < 4; ++i) {
        if (sound_sliders[i].menu != menu || now - sound_sliders[i].drawn_at >= 250u ||
            !(sound_sliders[i].height > 0) || y < sound_sliders[i].y - 6.0f ||
            y >= sound_sliders[i].y + sound_sliders[i].height + 6.0f)
            continue;
        const float *arrows = sound_sliders[i].arrows;
        /* Generous hitboxes on the '<' and '>' arrows. */
        if (arrows[1] > arrows[0] && x >= arrows[0] - 12.0f && x < arrows[1] + 4.0f &&
            select_menu_row(menu, i + 1))
            return MOUSE_MENU_LEFT;
        if (arrows[3] > arrows[2] && x >= arrows[2] - 4.0f && x < arrows[3] + 12.0f &&
            select_menu_row(menu, i + 1))
            return MOUSE_MENU_RIGHT;
        /* Direct click on the slider bar between the arrows. */
        if (arrows[2] > arrows[1] && x >= arrows[1] + 4.0f && x < arrows[2] - 4.0f &&
            select_menu_row(menu, i + 1)) {
            if (i == 3) {
                cith_sound_master_set_percent(master_pct_from_x(x, arrows));
                master_drag_menu = menu;
                return MOUSE_MENU_CONSUMED;
            }
            int desired = 1 + (int)((x - arrows[1]) / (arrows[2] - arrows[1]) * 10.0f);
            if (desired < 1) desired = 1;
            if (desired > 10) desired = 10;
            uint32_t rows_ptr = HLE_MEM32(menu);
            if (rows_ptr) {
                HLE_MEM32(rows_ptr + (i + 1u) * 16u + 12u) = (uint32_t)(desired - 1);
                return MOUSE_MENU_RIGHT;
            }
        }
    }
    return 0;
}

static int frontend_click(uint32_t menu)
{
    uint32_t table = hle_var_CITH_FrontendMenuTable ? HLE_MEM32(hle_var_CITH_FrontendMenuTable) : 0;
    int main_menu = table && menu == table;
    int start = table && menu == table + 0x34;
    int options = table && menu == table + 0x68;
    if (hle_var_CITH_CurrentLevel && HLE_MEM32(hle_var_CITH_CurrentLevel) == 0)
        HLE_MEM32(CITH_VA_00262BD8 + 4u) = 0u;
    int sound = table && menu == table + 0xd0;
    int display = cith_display_menu_is_active(menu);
    int language = cith_language_menu_is_active(menu);
    int clickable = main_menu || start || options || sound || display || language;
    recomp_menu_click_active(clickable ? menu : 0);
    float x, y;
    if (!clickable || !recomp_menu_take_click(&x, &y) || (input.pressed & RECOMP_MENU_ESCAPE))
        return 0;

    int selected = *(const int16_t *)HLE_PTR(menu + 6);
    int footer = footer_click(x, y, !sound || !selected || selected == 5, main_menu ? 0 : 478);
    if (footer)
        return footer;
    int arrow = sound ? sound_arrow(menu, x, y) : 0;
    if (arrow)
        return arrow == MOUSE_MENU_CONSUMED ? 0 : arrow;

    /* PAL front-end rows centered at x=420 in the stock 640x480 layout. */
    float bottom = (language || sound || options) ? 352.0f : display ? 273.0f : 233.0f;
    if (x < (sound ? 240.0f : 295.0f) / 640.0f || x >= (sound ? 608.0f : 555.0f) / 640.0f ||
        y < 118.0f / 480.0f || y >= bottom / 480.0f)
        return 0;
    int hit = y < 157.0f / 480.0f ? 0 : y < 195.0f / 480.0f ? 1 : y < 234.0f / 480.0f ? 2 :
              y < 273.0f / 480.0f ? 3 : y < 313.0f / 480.0f ? 4 : 5;
    if (!select_visible_row(menu, hit))
        return 0;
    int row = *(const int16_t *)HLE_PTR(menu + 6);
    return (sound && row >= 1 && row <= 4) ? 0 : BUTTON_A;
}

static int storage_selected(uint32_t cursor, int device)
{
    return device ? *(const int8_t *)HLE_PTR(cursor) : *(const int16_t *)HLE_PTR(cursor);
}

static void storage_click_action(unsigned button, uint32_t cursor, int device, int row)
{
    input.mouse_button = button;
    input.selection = cursor;
    input.selected_row = row;
    input.device = device;
}

static void storage_click(uint32_t base, unsigned state, int save)
{
    static RECOMP_TLS struct {
        uint32_t cookie;
        uint64_t time;
        int row;
    } selected_by_mouse;
    int list = state <= 1;
    int cancel = list || (save ? state == 4 || state == 6 : state == 2);
    int acknowledge = save ? state == 9 || state == 10 : state == 5;
    int device = state == 0;
    uint32_t cursor = base + (save ? (device ? 0x2a : 0x2c) : (device ? 4 : 0xc));
    uint32_t slot_cookie = state == 1 ? base + state : 0;
    if (!slot_cookie || selected_by_mouse.cookie != slot_cookie || input.time - selected_by_mouse.time >= 250u ||
        selected_by_mouse.row != storage_selected(cursor, 0) || input.pressed)
        selected_by_mouse.row = -1;
    selected_by_mouse.cookie = slot_cookie;
    selected_by_mouse.time = input.time;

    input.cancel_wins = 1;
    /* A click queued on the previous screen cannot confirm a new dialog. */
    recomp_menu_click_active(cancel || acknowledge ? base + state : 0);
    float x, y;
    if (!(cancel || acknowledge) || !recomp_menu_take_click(&x, &y) || input.pressed)
        return;
    x *= 640.0f;
    y *= 480.0f;

    /* The PAL pickers store separate 8-bit device and 16-bit slot cursors.
     * The slot renderer has already published the visible [first, end) range. */
    int first = list && !device ? *(const int16_t *)HLE_PTR(cursor + 4) : 0;
    int end = list && !device ? *(const int16_t *)HLE_PTR(cursor + 8) : 0;

    if (list && x >= 54.0f && x < 320.0f) {
        if (device && y >= 118.0f && y < 298.0f) {
            int hit = (int)(y - 118.0f) / 20;
            if (hit == 0) {
                *(int8_t *)HLE_PTR(cursor) = 0;
                if (hle_var_CITH_StorageMemoryUnits) {
                    int units_visible = 0;
                    for (int unit = 0; unit < 8; ++unit)
                        units_visible |= *(const uint8_t *)HLE_PTR(hle_var_CITH_StorageMemoryUnits + unit * 0x22) != 1;
                    if (!units_visible) {
                        storage_click_action(BUTTON_A, cursor, 1, 0);
                        return;
                    }
                }
            } else if (hle_var_CITH_StorageMemoryUnits) {
                for (int unit = 0; unit < 8; ++unit) {
                    unsigned status = *(const uint8_t *)HLE_PTR(hle_var_CITH_StorageMemoryUnits + unit * 0x22);
                    if (status != 1 && --hit == 0) {
                        if (status == 0)
                            *(int8_t *)HLE_PTR(cursor) = (int8_t)(unit + 1);
                        break;
                    }
                }
            }
        } else if (!device && first >= 0 && y >= 134.0f && y < 340.0f) {
            int row = first + (int)(y - 134.0f) / 20;
            if (row < end) {
                *(int16_t *)HLE_PTR(cursor) = (int16_t)row;
                /* The first click selects, even if this row was already selected. */
                if (row == selected_by_mouse.row) {
                    selected_by_mouse.row = -1;
                    storage_click_action(BUTTON_A, cursor, 0, row);
                } else {
                    selected_by_mouse.row = row;
                }
                return;
            }
        }
    }

    selected_by_mouse.row = -1;
    /* Explicit footer actions remain available after selecting a row. */
    if (!(y >= 400.0f && y < 443.0f))
        return;
    if (cancel && x >= 464.0f && x < 617.0f) {
        input.mouse_button = BUTTON_B;
        return;
    }
    int selected = list ? storage_selected(cursor, device) : 0;
    if (list && (device ? selected < 0 || selected > 8 : selected < first || selected >= end))
        return;
    unsigned button = 0;
    if (x >= 30.0f && x < 218.0f)
        button = BUTTON_A;
    else if (list && !device && (!save || selected > 0) && x >= 245.0f && x < 396.0f)
        button = BUTTON_Y;
    if (button)
        storage_click_action(button, list ? cursor : 0, device, selected);
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_MenuHandleInput(void);
void __real_hle_CITH_MenuHandleInput(void);
HLE_EXPORT(CITH_MenuHandleInput) { __wrap_hle_CITH_MenuHandleInput(); }
void __real_hle_CITH_MenuHandleInput(void)
#else
HLE_EXPORT(CITH_MenuHandleInput)
#endif
{
    static RECOMP_TLS DesktopMenuInput previous;
    DesktopMenuInput saved = input;
    uint32_t menu = HLE_ARG(0);
    uint32_t table = hle_var_CITH_FrontendMenuTable ? HLE_MEM32(hle_var_CITH_FrontendMenuTable) : 0;
    if (table && menu == table && cith_display_try_reopen(table)) {
        input = saved;
        return;
    }
    if (hle_var_CITH_CurrentLevel && HLE_MEM32(hle_var_CITH_CurrentLevel) == 0)
        HLE_MEM32(CITH_VA_00262BD8 + 4u) = 0u;
    int sound = table && menu == table + 0xd0;
    int display_panel = cith_display_panel_is_active(menu);
    input = menu_keys(menu, &previous);
    if (display_panel) {
        recomp_menu_click_active(menu);
        float cx = 0.0f, cy = 0.0f;
        int has_click = !(input.pressed & RECOMP_MENU_ESCAPE) && recomp_menu_take_click(&cx, &cy);
        int wheel = recomp_menu_take_wheel();
        cith_display_menu_tick(menu, has_click, cx, cy, wheel);
        input.display_panel = 1;
        input.mouse_button = cith_display_menu_want_return() ? BUTTON_B : 0;
    } else {
        input.mouse_button = frontend_click(menu);
    }
    update_master_drag(menu, sound);
    input.sound_master_selected = sound && *(const int16_t *)HLE_PTR(menu + 6) == 4;
    HLE_CALL_ORIGINAL(CITH_MenuHandleInput);
    cith_sound_settings_tick(sound);
    input = saved;
}

static void mouse_menu_directions(const uint32_t directions[4])
{
    static RECOMP_TLS struct {
        int dir;
        uint64_t start_ms;
        uint64_t last_ms;
    } master_hold;

    if (input.display_panel) {
        int up = HLE_MEM32(directions[0]) != 0;
        int down = HLE_MEM32(directions[1]) != 0;
        int left = HLE_MEM32(directions[2]) != 0;
        int right = HLE_MEM32(directions[3]) != 0;
        if (up || down || left || right)
            cith_display_menu_on_dir(up, down, left, right);
        for (unsigned i = 0; i < 4; ++i)
            HLE_MEM32(directions[i]) = 0;
        master_hold.dir = 0;
        return;
    }

    if (input.mouse_button == MOUSE_MENU_LEFT || input.mouse_button == MOUSE_MENU_RIGHT) {
        /* Don't combine hardware navigation with a click targeted at one specific row. */
        unsigned direction = input.mouse_button == MOUSE_MENU_LEFT ? 2 : 3;
        for (unsigned i = 0; i < 4; ++i)
            HLE_MEM32(directions[i]) = i == direction;
        master_hold.dir = 0;
        return;
    }

    if (!input.sound_master_selected) {
        master_hold.dir = 0;
        return;
    }

    int left = HLE_MEM32(directions[2]) != 0;
    int right = HLE_MEM32(directions[3]) != 0;
    int dir = (right ? 1 : 0) - (left ? 1 : 0);
    if (dir == 0) {
        master_hold.dir = 0;
        return;
    }

    uint64_t now = GetTickCount64();
    if (dir != master_hold.dir) {
        master_hold.dir = dir;
        master_hold.start_ms = now;
        master_hold.last_ms = now;
        return;
    }

    /* Smooth continuous 1% stepping after a brief hold delay. */
    HLE_MEM32(directions[2]) = 0;
    HLE_MEM32(directions[3]) = 0;
    if (now - master_hold.start_ms >= 320u && now - master_hold.last_ms >= 30u) {
        cith_sound_master_step(dir);
        master_hold.last_ms = now;
    }
}

HLE_EXPORT(CITH_MenuReadDirections)
{
    uint32_t directions[4] = {HLE_ARG(0), HLE_ARG(1), HLE_ARG(2), HLE_ARG(3)};
    HLE_CALL_ORIGINAL(CITH_MenuReadDirections);
    mouse_menu_directions(directions);
}

HLE_EXPORT(CITH_PauseMenuReadDirections)
{
    uint32_t directions[4] = {HLE_ARG(0), HLE_ARG(1), HLE_ARG(2), HLE_ARG(3)};
    HLE_CALL_ORIGINAL(CITH_PauseMenuReadDirections);
    mouse_menu_directions(directions);
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_PauseMenuHandleInput(void);
void __real_hle_CITH_PauseMenuHandleInput(void);
HLE_EXPORT(CITH_PauseMenuHandleInput) { __wrap_hle_CITH_PauseMenuHandleInput(); }
void __real_hle_CITH_PauseMenuHandleInput(void)
#else
HLE_EXPORT(CITH_PauseMenuHandleInput)
#endif
{
    static RECOMP_TLS DesktopMenuInput previous;
    DesktopMenuInput saved = input;
    uint32_t menu = HLE_ARG(0);
    input = menu_keys(menu, &previous);
    uint32_t table = hle_var_CITH_PauseMenuTable ? HLE_MEM32(hle_var_CITH_PauseMenuTable) : 0;
    int options = table && menu == table + 0x9c;
    if (hle_var_CITH_CurrentLevel && HLE_MEM32(hle_var_CITH_CurrentLevel) == 0)
        HLE_MEM32(CITH_VA_00262BD8 + 4u) = 0u;
    int sound = table && menu == table + 0xd0;
    if (options && *(const uint8_t *)HLE_PTR(menu + 4) == 4) {
        uint32_t rows = HLE_MEM32(menu);
        /* Hide stock Screen Align unless replaced with our Controls preset row. */
        if (HLE_MEM32(rows + 3 * 16 + 12) != CITH_VA_0014B290)
            HLE_MEM32(rows + 3 * 16 + 4) = 3;
    }
    int main_pause = table && menu == table;
    int exit_submenu = cith_pause_exit_submenu_is_active(menu);
    int display_panel = cith_display_panel_is_active(menu);
    int clickable = main_pause || options || sound || exit_submenu;
    recomp_menu_click_active(clickable || display_panel ? menu : 0);
    float x, y;
    if (display_panel) {
        /* Pause > Options > Display: the same panel and input as in the main menu. */
        float cx = 0.0f, cy = 0.0f;
        int has_click = !(input.pressed & RECOMP_MENU_ESCAPE) && recomp_menu_take_click(&cx, &cy);
        cith_display_menu_tick(menu, has_click, cx, cy, recomp_menu_take_wheel());
        input.display_panel = 1;
        input.mouse_button = cith_display_menu_want_return() ? BUTTON_B : 0;
    } else if (clickable && recomp_menu_take_click(&x, &y) && !(input.pressed & RECOMP_MENU_ESCAPE)) {
        int selected = *(const int16_t *)HLE_PTR(menu + 6);
        input.mouse_button = footer_click(x, y, !sound || !selected || selected == 5, main_pause ? 424 : 478);
        if (!input.mouse_button && sound)
            input.mouse_button = sound_arrow(menu, x, y);
        if (!input.mouse_button && x >= (sound ? 135.0f : 210.0f) / 640.0f && x < (sound ? 508.0f : 430.0f) / 640.0f &&
            y >= 122.0f / 480.0f && y < 437.0f / 480.0f && select_visible_row(menu, (int)((y * 480.0f - 122.0f) / 44.5f))) {
            int row = *(const int16_t *)HLE_PTR(menu + 6);
            input.mouse_button = (sound && row >= 1 && row <= 4) ? 0 : BUTTON_A;
        }
        if (input.mouse_button == MOUSE_MENU_CONSUMED)
            input.mouse_button = 0;
    }
    update_master_drag(menu, sound);
    input.sound_master_selected = sound && *(const int16_t *)HLE_PTR(menu + 6) == 4;
    HLE_CALL_ORIGINAL(CITH_PauseMenuHandleInput);
    cith_sound_settings_tick(sound);
    input = saved;
}

static void pause_confirmation(uint32_t menu, DesktopMenuInput *previous)
{
    uint32_t st = menu ? HLE_MEM32(menu + 0x14) : 0;
    int active = (st == 1 || st == 2);
    input = menu_keys(active ? menu : 0, previous);
    input.cancel_wins = 1;
    recomp_menu_click_active(active ? menu : 0);
    if (!active || (input.pressed & RECOMP_MENU_ESCAPE))
        return;
    float x, y;
    if (recomp_menu_take_right_click(&x, &y)) {
        input.mouse_button = BUTTON_B;
        return;
    }
    if (!recomp_menu_take_click(&x, &y) ||
        y < 380.0f / 480.0f || y > 470.0f / 480.0f)
        return;
    if (x >= 16.0f / 640.0f && x < 260.0f / 640.0f)
        input.mouse_button = BUTTON_A;
    else if (x >= 380.0f / 640.0f && x < 630.0f / 640.0f)
        input.mouse_button = BUTTON_B;
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_PauseQuitConfirm(void);
void __real_hle_CITH_PauseQuitConfirm(void);
HLE_EXPORT(CITH_PauseQuitConfirm) { __wrap_hle_CITH_PauseQuitConfirm(); }
void __real_hle_CITH_PauseQuitConfirm(void)
#else
HLE_EXPORT(CITH_PauseQuitConfirm)
#endif
{
    static RECOMP_TLS DesktopMenuInput previous;
    DesktopMenuInput saved = input;
    uint32_t menu = HLE_ARG(0);
    int desktop_exit = cith_pause_exit_is_active(menu) && HLE_MEM32(menu + 0x14) == 1;
    pause_confirmation(menu, &previous);
    HLE_CALL_ORIGINAL(CITH_PauseQuitConfirm);
    input = saved;
    /* Stock Yes changes the active prompt from 1 to 4; No returns to pause. */
    if (desktop_exit && HLE_MEM32(menu + 0x14) == 4)
        xbox_HostExit("Exit Game");
}

HLE_EXPORT(CITH_PauseQuitSaveConfirm)
{
    static RECOMP_TLS DesktopMenuInput previous;
    DesktopMenuInput saved = input;
    pause_confirmation(HLE_ARG(0), &previous);
    HLE_CALL_ORIGINAL(CITH_PauseQuitSaveConfirm);
    input = saved;
}

HLE_EXPORT(CITH_SaveMenuUpdate)
{
    static RECOMP_TLS DesktopMenuInput previous;
    DesktopMenuInput saved = input;
    unsigned state = hle_var_CITH_SaveMenuState ? *(const uint8_t *)HLE_PTR(hle_var_CITH_SaveMenuState) : UINT32_MAX;
    input = menu_keys(state, &previous);
    /* Confirm and cancel also exist on overwrite (4) and delete (6). */
    if (state == 9 || state == 10)
        input.pressed &= RECOMP_MENU_ENTER;
    else if (state > 1 && state != 4 && state != 6)
        input.pressed = 0;
    storage_click(hle_var_CITH_SaveMenuState, state, 1);
    HLE_CALL_ORIGINAL(CITH_SaveMenuUpdate);
    input = saved;
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_LoadMenuUpdate(void);
void __real_hle_CITH_LoadMenuUpdate(void);
HLE_EXPORT(CITH_LoadMenuUpdate) { __wrap_hle_CITH_LoadMenuUpdate(); }
void __real_hle_CITH_LoadMenuUpdate(void)
#else
HLE_EXPORT(CITH_LoadMenuUpdate)
#endif
{
    static RECOMP_TLS DesktopMenuInput previous;
    DesktopMenuInput saved = input;
    unsigned state = hle_var_CITH_LoadMenuState ? HLE_MEM32(hle_var_CITH_LoadMenuState) : UINT32_MAX;
    input = menu_keys(state, &previous);
    if (state == 5)
        input.pressed &= RECOMP_MENU_ENTER;
    else if (state > 2) /* State 2 is the load screen's delete confirmation. */
        input.pressed = 0;
    storage_click(hle_var_CITH_LoadMenuState, state, 0);
    HLE_CALL_ORIGINAL(CITH_LoadMenuUpdate);
    input = saved;
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_InputButtonQuery(void);
void __real_hle_CITH_InputButtonQuery(void);
HLE_EXPORT(CITH_InputButtonQuery) { __wrap_hle_CITH_InputButtonQuery(); }
void __real_hle_CITH_InputButtonQuery(void)
#else
HLE_EXPORT(CITH_InputButtonQuery)
#endif
{
    if (hle_var_CITH_CurrentLevel && HLE_MEM32(hle_var_CITH_CurrentLevel) == 0)
        HLE_MEM32(CITH_VA_00262BD8 + 4u) = 0u;
    if (HLE_ARG(0) == 0 && HLE_ARG(2) == 2) {
        uint32_t mask = HLE_ARG(1);
        uint32_t caller = HLE_MEM32(g_esp);
        if (input.display_panel) {
            if (mask == BUTTON_A) {
                int pressed = (input.pressed & RECOMP_MENU_ENTER) != 0;
                if (!pressed) {
                    HLE_CALL_ORIGINAL(CITH_InputButtonQuery);
                    pressed = g_eax != 0;
                }
                if (pressed)
                    cith_display_menu_on_confirm();
                HLE_RETURN(0);
            }
            if (mask == BUTTON_B) {
                if (input.mouse_button == BUTTON_B)
                    HLE_RETURN(2);
                int pressed = (input.pressed & RECOMP_MENU_ESCAPE) != 0;
                if (!pressed) {
                    HLE_CALL_ORIGINAL(CITH_InputButtonQuery);
                    pressed = g_eax != 0;
                }
                if (pressed && cith_display_menu_on_cancel())
                    HLE_RETURN(2);
                HLE_RETURN(0);
            }
            if (mask == BUTTON_START)
                HLE_RETURN(0);
            HLE_RETURN(0);
        }
        if ((mask == BUTTON_START || mask == BUTTON_A) && cith_title_press_any(caller))
            HLE_RETURN(2);
        /* Auto-skip intro movies on Display-Apply restart, but NEVER block the
         * Title Screen's release-latch queries (0x146F01 / 0x146F29) so
         * cith_title_press_any can cleanly claim CITH_ActivePad = 0! */
        if ((mask == BUTTON_START || mask == BUTTON_A) &&
            caller != CITH_VA_00146F01 && caller != CITH_VA_00146F29 &&
            cith_display_reopen_pending() &&
            (recomp_bindings_present_mask() & 1u) &&
            hle_var_CITH_CurrentLevel &&
            HLE_MEM32(hle_var_CITH_CurrentLevel) == 0 && !input.menu)
            HLE_RETURN(2);
        if (mask == BUTTON_A &&
            ((dialogue.advance_click && caller == DIALOGUE_CONTINUE_RETURN) ||
             (dialogue.advance_key && (caller == DIALOGUE_SHOW_PAGE_RETURN ||
               caller == DIALOGUE_NEXT_PAGE_RETURN || caller == DIALOGUE_CONTINUE_RETURN))))
            HLE_RETURN(2);
        int portal_button = house_portal_button(caller, mask);
        if (portal_button >= 0)
            HLE_RETURN(portal_button);
        int gallery_button = house_gallery_button(caller, mask);
        if (gallery_button >= 0)
            HLE_RETURN(gallery_button);
        if (input.mouse_button && (mask == BUTTON_A || mask == BUTTON_B || mask == BUTTON_Y ||
                                   mask == BUTTON_START || mask == BUTTON_BACK)) {
            /* Don't act on a different row if the controller also moved this frame. */
            HLE_RETURN(mask == input.mouse_button && (!input.selection ||
                       storage_selected(input.selection, input.device) == input.selected_row) ? 2 : 0);
        }
        /* Storage confirmations poll A even after processing B. */
        if (input.cancel_wins && (input.pressed & RECOMP_MENU_ESCAPE) &&
            (mask == BUTTON_A || mask == BUTTON_Y))
            HLE_RETURN(0);
        /* Ask the stock menu to dispatch the same action as an A/B press. */
        if ((mask == BUTTON_A && (input.pressed & RECOMP_MENU_ENTER)) ||
            (mask == BUTTON_B && (input.pressed & RECOMP_MENU_ESCAPE)))
            HLE_RETURN(2);
        /* Escape and Enter can also be bound to Start outside of menus. */
        if (mask == BUTTON_START && input.held)
            HLE_RETURN(0);
    }
    HLE_CALL_ORIGINAL(CITH_InputButtonQuery);
}
