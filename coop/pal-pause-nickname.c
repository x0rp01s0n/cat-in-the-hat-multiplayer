#include "cith_va_map.h"
#include "pal-pause-nickname.h"

#ifdef CITH_UPSTREAM_PAUSE_MENU
#include "hle.h"
#include "pal-net.h"
#include "pal-nickname.h"
#include "pal-online-ui.h"

#include <stdlib.h>
#include <string.h>

void __real_hle_CITH_PauseMenuHandleInput(void);
void __real_sub_000B99E0(void);
void recomp_menu_click_active(uint32_t menu_cookie);
int recomp_menu_take_click(float *x, float *y);
int recomp_menu_take_right_click(float *x, float *y);

enum {
    ACTIVE_PAUSE = CITH_VA_00262F9C, SELECT_PAUSE_ROW = CITH_VA_000B8611,
    ROW_ACTION = 4, ROW_HIDDEN = 3, NICKNAME_ROW = 1, LOBBY_SETTINGS_ROW = 6,
    MENU_COUNT = 4, MENU_SELECTED = 6, MENU_TRANSITION = 0x14, MENU_READY = 1,
    EDIT_CLICK_COOKIE = 1, LOBBY_CLICK_COOKIE = 5,
};

typedef struct {
    uint32_t action, hidden, text, target;
} GuestPauseRow;

static uint32_t root_menu, label, lobby_label;
static bool owns_editor, owns_lobby_settings;

void pal_pause_nickname_cancel(void)
{
    if (owns_editor) {
        recomp_menu_click_active(0);
        pal_nickname_cancel();
    }
    if (owns_lobby_settings) {
        recomp_menu_click_active(0);
        pal_online_lobby_settings_close();
    }
    owns_editor = false;
    owns_lobby_settings = false;
}

void pal_pause_nickname_install(uint32_t root)
{
    pal_pause_nickname_cancel();
    root_menu = 0;
    const char *role = getenv("CITH_SESSION_SLOT"), *dir = getenv("CITH_SESSION_DIR");
    if (!role || (strcmp(role, "1") && strcmp(role, "2")) || !dir || !*dir || !root ||
        !pal_nickname_available()) return;
    const uint32_t rows = HLE_MEM32(root);
    const uint8_t count = *(const uint8_t *)HLE_PTR(root + MENU_COUNT);
    if (!rows || count <= NICKNAME_ROW) return;
    GuestPauseRow *row = (GuestPauseRow *)HLE_PTR(rows) + NICKNAME_ROW;
    /* Stock always hides row 1. Reusing it keeps the exit rows and mouse layout intact. */
    if (row->hidden != ROW_HIDDEN) return;
    static const char name[] = "Edit Profile";
    if (!label) label = xbox_HeapAlloc(sizeof name, 16);
    if (!label) return;
    memcpy(HLE_PTR(label), name, sizeof name);
    *row = (GuestPauseRow){ROW_ACTION, 0, label, 0};

    /* Row 6 was freed by consolidating Exit to Menu + Exit Game into Exit submenu. */
    if (count > LOBBY_SETTINGS_ROW) {
        static const char lset_name[] = "Lobby Settings";
        if (!lobby_label) lobby_label = xbox_HeapAlloc(sizeof lset_name, 16);
        if (lobby_label) {
            memcpy(HLE_PTR(lobby_label), lset_name, sizeof lset_name);
            GuestPauseRow *lrow = (GuestPauseRow *)HLE_PTR(rows) + LOBBY_SETTINGS_ROW;
            *lrow = (GuestPauseRow){ROW_ACTION, pal_net_role() == 1 ? 0u : ROW_HIDDEN, lobby_label, 0};
        }
    }
    root_menu = root;
}

static bool active(void)
{
    return root_menu && HLE_MEM32(ACTIVE_PAUSE) == root_menu;
}

bool pal_pause_nickname_button(uint32_t caller, int *pressed)
{
    if ((owns_editor || owns_lobby_settings) && !active()) pal_pause_nickname_cancel();
    if (caller != SELECT_PAUSE_ROW || !*pressed || !active()) return false;
    const int16_t sel = *(const int16_t *)HLE_PTR(root_menu + MENU_SELECTED);
    if (sel == NICKNAME_ROW) {
        pal_nickname_begin();
        owns_editor = pal_nickname_editing();
        if (owns_editor) recomp_menu_click_active(EDIT_CLICK_COOKIE);
        *pressed = 0;
        return true;
    }
    if (sel == LOBBY_SETTINGS_ROW && pal_net_role() == 1) {
        pal_online_lobby_settings_open();
        owns_lobby_settings = pal_online_lobby_settings_active();
        if (owns_lobby_settings) recomp_menu_click_active(LOBBY_CLICK_COOKIE);
        *pressed = 0;
        return true;
    }
    return false;
}

void __wrap_hle_CITH_PauseMenuHandleInput(void)
{
    if (root_menu) {
        pal_net_lobby_tick();
        const uint32_t rows = HLE_MEM32(root_menu);
        if (rows && *(const uint8_t *)HLE_PTR(root_menu + MENU_COUNT) > LOBBY_SETTINGS_ROW && lobby_label) {
            GuestPauseRow *lrow = (GuestPauseRow *)HLE_PTR(rows) + LOBBY_SETTINGS_ROW;
            if (lrow->text == lobby_label)
                lrow->hidden = pal_net_role() == 1 ? 0u : ROW_HIDDEN;
        }
    }
    if (owns_lobby_settings && HLE_ARG(0) == root_menu && active()) {
        if (pal_online_lobby_settings_active()) {
            recomp_menu_click_active(LOBBY_CLICK_COOKIE);
            float x, y;
            if (recomp_menu_take_click(&x, &y))
                pal_online_lobby_settings_click(x * 640.f, y * 480.f);
            if (recomp_menu_take_right_click(&x, &y))
                pal_online_lobby_settings_right_click(x * 640.f, y * 480.f);
        }
        if (pal_online_lobby_settings_tick()) return;
        owns_lobby_settings = false;
        recomp_menu_click_active(0);
        return;
    }
    if (owns_editor && HLE_ARG(0) == root_menu && active()) {
        if (pal_nickname_editing()) {
            recomp_menu_click_active(EDIT_CLICK_COOKIE);
            float x, y;
            if (recomp_menu_take_click(&x, &y))
                pal_nickname_action_click(x * 640.f - PAL_PROFILE_X, y * 480.f - PAL_PROFILE_Y);
        }
        /* Keep Enter or Escape inside the editor until the key is released. */
        const bool consumed = pal_nickname_tick();
        if (!pal_nickname_editing()) recomp_menu_click_active(0);
        if (consumed) return;
        owns_editor = false;
    }
    if (HLE_ARG(0) == root_menu && active() && !owns_editor && !owns_lobby_settings && pal_net_role() == 1) {
        float x, y;
        if (recomp_menu_take_click(&x, &y) && pal_online_room_bar_click(370.f, 16.f, x * 640.f, y * 480.f))
            return;
    }
    __real_hle_CITH_PauseMenuHandleInput();
}

void __wrap_sub_000B99E0(void)
{
    const uint32_t menu = HLE_ARG(0);
    if (menu == root_menu && active() && HLE_MEM32(menu + MENU_TRANSITION) == MENU_READY) {
        if (owns_lobby_settings && pal_online_lobby_settings_active()) {
            uint8_t *count = HLE_PTR(menu + MENU_COUNT);
            const uint8_t saved_count = *count;
            *count = 0;
            HLE_MEM32(menu + MENU_TRANSITION) = 0;
            __real_sub_000B99E0();
            HLE_MEM32(menu + MENU_TRANSITION) = MENU_READY;
            *count = saved_count;
            pal_online_lobby_settings_draw();
            return;
        }
        if (owns_editor && pal_nickname_editing()) {
            /* Keep the native pause title, but replace its rows and footer while editing. */
            uint8_t *count = HLE_PTR(menu + MENU_COUNT);
            const uint8_t saved_count = *count;
            *count = 0;
            HLE_MEM32(menu + MENU_TRANSITION) = 0;
            __real_sub_000B99E0();
            HLE_MEM32(menu + MENU_TRANSITION) = MENU_READY;
            *count = saved_count;
            pal_nickname_draw(PAL_PROFILE_X, PAL_PROFILE_Y, true);
            return;
        }
        __real_sub_000B99E0();
        if (pal_net_role() == 1)
            pal_online_room_bar_draw(370.f, 16.f);
        return;
    }
    __real_sub_000B99E0();
}
#else
void pal_pause_nickname_install(uint32_t root) { (void)root; }
void pal_pause_nickname_cancel(void) {}
bool pal_pause_nickname_button(uint32_t caller, int *pressed) { (void)caller; (void)pressed; return false; }
#endif
