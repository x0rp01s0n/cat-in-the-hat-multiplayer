#include "cith_va_map.h"
#include "hle.h"
#include "pal-env.h"
#include "pal-join-address.h"
#include "pal-lobby.h"
#include "pal-menu.h"
#include "pal-net.h"
#include "pal-nickname.h"
#include "pal-online-ui.h"
#include "pal-campaign.h"
#include "pal-pause.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

HLE_IMPORT_VAR(CITH_FrontendMenuTable);
HLE_IMPORT_VAR(CITH_LoadMenuState);

void __real_hle_CITH_FrontendMenuInit(void);
void __real_hle_CITH_StockMenuCallback(void);
void __real_hle_CITH_MenuHandleInput(void);
void __real_hle_CITH_LoadMenuUpdate(void);
void __real_hle_D3DDevice_Swap(void);
void __real_sub_00131400(void);
void CITH_SUB_000D5E90(void);
void CITH_SUB_0014B280(void);
int __real_cith_display_menu_is_active(uint32_t menu);
int __real_recomp_menu_take_click(float *x, float *y);
int recomp_menu_take_right_click(float *x, float *y);
void recomp_menu_click_active(uint32_t menu_cookie);

enum {
    ROOT_ROWS = 3,
    START_OFFSET = 0x34, OPTIONS_OFFSET = 0x68,
    MENU_OPEN_CHILD = 0,
    MENU_RETURN = 1,
    MENU_CALLBACK = 4,
    ROW_HIDDEN = 3,
    PAL_STOCK_MENU_CALLBACK = CITH_VA_0014B290,
    PAL_STOCK_NEW_GAME = CITH_VA_0014B280, PAL_FRONTEND_LOAD_RESULT = CITH_VA_0014602B,
    PAL_ROW_CALLBACK_RETURN = CITH_VA_0014920A,
    STOCK_LOAD_SLOTS = 1,
    START_NEW_ROW = 0, START_LOAD_ROW = 1, START_RETURN_ROW = 4,
    LOBBY_HOST_ROW = 1,
    LOBBY_FIND_ROW = 2,
    LOBBY_DIRECT_ROW = 3,
    LOBBY_NAME_X = 420, LOBBY_NAME_Y = 366,
    PROFILE_CLICK_COOKIE = 2, ADDRESS_CLICK_COOKIE = 3, HOST_MODAL_COOKIE = 4, GUEST_LOBBY_COOKIE = 7,
    RESULTS = 3,
    FIRST_PREVIEW_LEVEL = 3, LAST_PREVIEW_LEVEL = 46, LOAD_REQUESTED_LEVEL = 5,
    REQUESTED_LEVEL = CITH_VA_00262F20, RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    CURRENT_LEVEL = CITH_VA_00262F90, EXIT_STATE = CITH_VA_002A0070,
};

typedef struct {
    uint32_t action, hidden, text, target;
} GuestMenuRow;

typedef struct {
    uint32_t menu[0x34 / 4];
    GuestMenuRow rows[4];
    char title[32];
} GuestMenuPanel;

typedef struct {
    GuestMenuRow root_rows[ROOT_ROWS + 1];
    GuestMenuPanel lobby, results, host_game;
    char title[sizeof "Multiplayer"];
    char host[sizeof "Host"], find[sizeof "Find LAN Games"], direct[sizeof "Join Code/IP"];
    char servers[RESULTS][24];
} GuestMultiplayerMenu;

static uint32_t storage, root_menu, previous_input_menu, stock_load_menu, profile_menu;
static uint32_t clickable_profile;
static bool join_editor, address_editor, load_profile_draw_pending, host_modal_is_load;
static enum { HOST_IDLE, HOST_WAIT_NEW, HOST_WAIT_LOAD, HOST_ACCEPT_LOAD } host_choice;

static uint32_t host_menu(void)
{
    return storage + offsetof(GuestMultiplayerMenu, host_game);
}

static uint32_t lobby_menu(void)
{
    return storage + offsetof(GuestMultiplayerMenu, lobby);
}

static uint32_t results_menu(void)
{
    return storage + offsetof(GuestMultiplayerMenu, results);
}

bool pal_menu_name_caption(uint32_t text)
{
    if (!root_menu || HLE_MEM32(CURRENT_LEVEL) != 0) {
        if (pal_online_guest_lobby_active())
            pal_online_guest_lobby_close();
        return false;
    }
    const uint32_t nickname_panel = profile_menu != stock_load_menu && pal_nickname_editing() ? profile_menu : 0;
    const bool guest_modal = !nickname_panel && !address_editor &&
                             !pal_online_browser_active() && !pal_online_host_modal_active() &&
                             pal_online_guest_lobby_active();
    const uint32_t modal = nickname_panel ? nickname_panel : address_editor ? lobby_menu() :
                           pal_online_browser_active() ? lobby_menu() :
                           pal_online_host_modal_active() ? host_menu() : 0;
    if (guest_modal) {
        if (text == HLE_MEM32(lobby_menu() + 8) || text == HLE_MEM32(results_menu() + 8))
            pal_online_guest_lobby_draw();
        return true;
    } else if (modal) {
        if (text == HLE_MEM32(modal + 8)) {
            if (nickname_panel) pal_nickname_draw(PAL_PROFILE_X, PAL_PROFILE_Y, true);
            else if (address_editor) pal_join_address_draw();
            else if (pal_online_browser_active()) pal_online_browser_draw();
            else pal_online_host_modal_draw();
        }
        return true;
    } else if (pal_nickname_available() && text == HLE_MEM32(lobby_menu() + 8)) {
        pal_nickname_draw(LOBBY_NAME_X, LOBBY_NAME_Y, false);
    } else if (text == HLE_MEM32(host_menu() + 8) && !pal_online_host_modal_active()) {
        pal_online_room_bar_draw(370.f, 16.f);
    }
    return false;
}

static void open_profile(uint32_t menu, bool joining)
{
    pal_nickname_begin();
    if (!pal_nickname_editing()) return;
    profile_menu = menu;
    join_editor = joining;
    recomp_menu_click_active(PROFILE_CLICK_COOKIE);
}

static void close_profile(void)
{
    if (!profile_menu) return;
    pal_nickname_cancel();
    profile_menu = 0;
    join_editor = false;
    recomp_menu_click_active(0);
}

static void close_address(void)
{
    if (!address_editor) return;
    pal_join_address_close();
    address_editor = false;
    recomp_menu_click_active(0);
}

static bool profile_input(uint32_t menu, bool picker, bool manual)
{
    if (profile_menu && (profile_menu != menu || !pal_nickname_editing() || join_editor != picker)) close_profile();
    if (picker || manual) {
        const bool tab = pal_nickname_tab();
        if (!profile_menu && (picker || tab)) open_profile(menu, picker);
        if (profile_menu && pal_nickname_editing()) {
            recomp_menu_click_active(PROFILE_CLICK_COOKIE);
            float x, y;
            if (__real_recomp_menu_take_click(&x, &y))
                pal_nickname_action_click(x * 640.f - PAL_PROFILE_X, y * 480.f - PAL_PROFILE_Y);
        }
        if (pal_nickname_tick()) {
            if (profile_menu && !pal_nickname_editing()) close_profile();
            return true;
        }
    }
    return picker;
}

int __wrap_recomp_menu_take_click(float *x, float *y)
{
    if (!__real_recomp_menu_take_click(x, y)) return 0;
    const float px = *x * 640.f, py = *y * 480.f;
    if (clickable_profile == lobby_menu() && px >= LOBBY_NAME_X - PAL_NICKNAME_WIDTH / 2.f &&
        px < LOBBY_NAME_X + PAL_NICKNAME_WIDTH / 2.f && py >= LOBBY_NAME_Y - PAL_NICKNAME_HEIGHT / 2.f &&
        py < LOBBY_NAME_Y + 38.f) {
        open_profile(clickable_profile, false);
        return 0;
    }
    if (clickable_profile && clickable_profile != lobby_menu() &&
        px >= PAL_LOAD_PROFILE_X && px < PAL_LOAD_PROFILE_X + PAL_LOAD_PROFILE_WIDTH &&
        py >= PAL_LOAD_PROFILE_Y && py < PAL_LOAD_PROFILE_Y + PAL_LOAD_PROFILE_HEIGHT) {
        open_profile(clickable_profile, false);
        return 0;
    }
    if (HLE_MEM32(CURRENT_LEVEL) == 0 && previous_input_menu == host_menu() &&
        !pal_online_host_modal_active() && pal_online_room_bar_click(370.f, 16.f, px, py))
        return 0;
    if (HLE_MEM32(CURRENT_LEVEL) != 0 && pal_pause_menu_open() && !pal_nickname_editing() &&
        !pal_online_lobby_settings_active() && pal_net_role() == 1 &&
        pal_online_room_bar_click(370.f, 16.f, px, py))
        return 0;
    return 1;
}

static bool host_failed(void)
{
    const char *status = pal_lobby_status();
    return status && !strcmp(status, "Could not host");
}

static bool load_slots(void)
{
    return hle_var_CITH_LoadMenuState && HLE_MEM32(hle_var_CITH_LoadMenuState) == STOCK_LOAD_SLOTS;
}

void __wrap_hle_D3DDevice_Swap(void)
{
    if (load_profile_draw_pending) {
        load_profile_draw_pending = false;
        /* Stock's storage panel is already drawn. Submit the profile on top, before the flip. */
        const uint32_t caller = HLE_MEM32(g_esp);
        const struct recomp_cpu cpu = g_cpu;
        g_esp -= 4;
        HLE_MEM32(g_esp) = caller;
        CITH_SUB_000D5E90();
        g_cpu = cpu;
        if (pal_online_host_modal_active())
            pal_online_host_modal_draw();
        else if (profile_menu == stock_load_menu && pal_nickname_editing())
            pal_nickname_draw(PAL_PROFILE_X, PAL_PROFILE_Y, true);
        else
            pal_nickname_draw_host();
        g_esp -= 4;
        HLE_MEM32(g_esp) = caller;
        __real_sub_00131400();
        g_cpu = cpu;
    }
    __real_hle_D3DDevice_Swap();
}

void pal_menu_host_ready(void)
{
    if (host_choice == HOST_WAIT_LOAD) host_choice = HOST_ACCEPT_LOAD;
    if (host_choice != HOST_WAIT_NEW) return;
    host_choice = HOST_IDLE;

    /* Resume the verified stock New Game callback, not a synthetic menu confirm. */
    pal_session_publish_start(1u);
    const struct recomp_cpu saved = g_cpu;
    g_esp -= 4;
    HLE_MEM32(g_esp) = PAL_ROW_CALLBACK_RETURN;
    CITH_SUB_0014B280();
    g_cpu = saved;
}

static void init_panel(GuestMenuPanel *panel, uint32_t address, uint32_t options, uint32_t parent)
{
    // Reuse the stock draw and transition handlers without the Options rollback.
    memcpy(panel->menu, HLE_PTR(options), sizeof panel->menu);
    panel->menu[0] = address + offsetof(GuestMenuPanel, rows);
    panel->menu[1] = 4;  // count, variant and initial selection
    panel->menu[2] = address + offsetof(GuestMenuPanel, title);
    panel->menu[8] = 0;
    panel->menu[11] = 0;
    panel->menu[12] = parent;
    panel->rows[0] = (GuestMenuRow){MENU_RETURN, 0, HLE_MEM32(HLE_MEM32(options) + 8), parent};
}

static GuestMenuRow command_row(uint32_t text)
{
    return (GuestMenuRow){MENU_CALLBACK, 0, text, PAL_STOCK_MENU_CALLBACK};
}

static void write_label(char *label, size_t size, const char *text)
{
    size_t i = 0;
    for (; text && text[i] && i + 1 < size; ++i) {
        unsigned char ch = text[i];
        label[i] = ch >= ' ' && ch <= '~' ? (char)ch : ' ';
    }
    label[i] = '\0';
}

static void update_panel(uint32_t menu)
{
    GuestMultiplayerMenu *data = HLE_PTR(storage);
    if (menu == host_menu()) {
        const bool failed = host_failed();
        if (host_choice == HOST_WAIT_NEW && failed) host_choice = HOST_IDLE;
        write_label(data->host_game.title, sizeof data->host_game.title,
                    host_choice == HOST_WAIT_NEW ? "Starting host..." : failed ? "Could not host" : "Host Game");
        return;
    }
    const uint32_t results = storage + offsetof(GuestMultiplayerMenu, results);
    bool searching = menu == results;
    if (searching && previous_input_menu != menu && pal_lobby_available())
        pal_lobby_action(PAL_LOBBY_REFRESH, 0);

    GuestMenuPanel *panel = searching ? &data->results : &data->lobby;
    const char *status = pal_lobby_status();
    write_label(panel->title, sizeof panel->title,
                status && *status ? status : searching ? "LAN Games" : "Multiplayer");
    if (!searching)
        return;

    int16_t *selected = HLE_PTR(menu + 6);
    for (unsigned i = 0; i < RESULTS; ++i) {
        const char *server = pal_lobby_server(i);
        write_label(data->servers[i], sizeof data->servers[i], server);
        panel->rows[i + 1].hidden = server && *server ? 0 : ROW_HIDDEN;
        if (*selected == (int16_t)(i + 1) && panel->rows[i + 1].hidden)
            *selected = 0;
    }
}

static bool has_multiplayer_row(uint32_t menu)
{
    return menu && menu == root_menu && HLE_MEM32(menu) == storage;
}

void __wrap_hle_CITH_FrontendMenuInit(void)
{
    close_profile();
    close_address();
    pal_online_guest_lobby_close();
    root_menu = previous_input_menu = stock_load_menu = 0;
    host_choice = HOST_IDLE;
    __real_hle_CITH_FrontendMenuInit();
    pal_lobby_on_frontend_menu();
    if (!pal_lobby_available())
        return;

    uint32_t table = hle_var_CITH_FrontendMenuTable ? HLE_MEM32(hle_var_CITH_FrontendMenuTable) : 0;
    if (!table || !HLE_MEM32(table))
        return;
    uint32_t start = table + START_OFFSET, options = table + OPTIONS_OFFSET;
    uint8_t *count = HLE_PTR(table + 4);
    if (*count != ROOT_ROWS || !HLE_MEM32(options) || !HLE_MEM32(start) ||
        *(const uint8_t *)HLE_PTR(start + 4) <= START_RETURN_ROW)
        return;

    const GuestMenuRow *start_rows = HLE_PTR(HLE_MEM32(start));
    if (start_rows[START_NEW_ROW].target != PAL_STOCK_NEW_GAME || !start_rows[START_LOAD_ROW].target)
        return;

    if (!storage)
        storage = xbox_HeapAlloc(sizeof(GuestMultiplayerMenu), 16);
    if (!storage)
        return;

    GuestMultiplayerMenu *data = HLE_PTR(storage);
    const uint32_t lobby = storage + offsetof(GuestMultiplayerMenu, lobby);
    const uint32_t results = storage + offsetof(GuestMultiplayerMenu, results);
    memcpy(data->root_rows, HLE_PTR(HLE_MEM32(table)), ROOT_ROWS * sizeof(GuestMenuRow));
    memcpy(data->title, "Multiplayer", sizeof data->title);
    memcpy(data->host, "Host", sizeof data->host);
    memcpy(data->find, "Find Games", sizeof "Find Games");
    memcpy(data->direct, "Join Code/IP", sizeof "Join Code/IP");
    init_panel(&data->lobby, lobby, options, table);
    init_panel(&data->results, results, options, lobby);
    init_panel(&data->host_game, host_menu(), options, lobby);
    data->host_game.menu[1] = 3;
    write_label(data->host_game.title, sizeof data->host_game.title, "Host Game");
    data->host_game.rows[0] = command_row(start_rows[START_NEW_ROW].text);
    data->host_game.rows[1] = start_rows[START_LOAD_ROW];
    data->host_game.rows[2] = start_rows[START_RETURN_ROW];
    data->host_game.rows[2].target = lobby;
    stock_load_menu = data->host_game.rows[1].target;
    write_label(data->lobby.title, sizeof data->lobby.title, "Multiplayer");
    write_label(data->results.title, sizeof data->results.title, "LAN Games");
    data->lobby.rows[LOBBY_HOST_ROW] = (GuestMenuRow){
        MENU_OPEN_CHILD, 0, storage + offsetof(GuestMultiplayerMenu, host), host_menu(),
    };
    data->lobby.rows[LOBBY_FIND_ROW] = command_row(storage + offsetof(GuestMultiplayerMenu, find));
    data->lobby.rows[LOBBY_DIRECT_ROW] = command_row(storage + offsetof(GuestMultiplayerMenu, direct));
    for (unsigned i = 0; i < RESULTS; ++i) {
        data->servers[i][0] = '\0';
        data->results.rows[i + 1] = command_row(storage + offsetof(GuestMultiplayerMenu, servers) +
                                               i * sizeof data->servers[0]);
        data->results.rows[i + 1].hidden = ROW_HIDDEN;
    }
    data->root_rows[ROOT_ROWS] = (GuestMenuRow){
        MENU_OPEN_CHILD, 0, storage + offsetof(GuestMultiplayerMenu, title), lobby,
    };
    HLE_MEM32(table) = storage;
    *count = ROOT_ROWS + 1;
    root_menu = table;
    fprintf(stderr, "CITH Co-op: Multiplayer menu installed\n");
}

void __wrap_hle_CITH_StockMenuCallback(void)
{
    uint32_t menu = HLE_ARG(0), row = HLE_ARG(1);
    if (root_menu && menu == host_menu()) {
        if (row == HLE_MEM32(menu) && host_choice == HOST_IDLE &&
            pal_lobby_available() && !pal_lobby_has_session() && !pal_online_host_modal_active()) {
            host_modal_is_load = false;
            pal_online_host_modal_open();
            recomp_menu_click_active(HOST_MODAL_COOKIE);
        }
    } else if (root_menu && menu == storage + offsetof(GuestMultiplayerMenu, lobby)) {
        if (row == HLE_MEM32(menu) + LOBBY_FIND_ROW * sizeof(GuestMenuRow) && pal_lobby_available() &&
            !address_editor && !profile_menu && !pal_online_browser_active()) {
            pal_online_browser_open();
            recomp_menu_click_active(6);
        } else if (row == HLE_MEM32(menu) + LOBBY_DIRECT_ROW * sizeof(GuestMenuRow) && pal_lobby_available() &&
            !address_editor && !profile_menu && !pal_online_browser_active()) {
            address_editor = true;
            pal_join_address_open();
            recomp_menu_click_active(ADDRESS_CLICK_COOKIE);
        }
    } else if (root_menu && menu == storage + offsetof(GuestMultiplayerMenu, results)) {
        uint32_t rows = HLE_MEM32(menu);
        for (unsigned i = 0; i < RESULTS; ++i) {
            if (row == rows + (i + 1) * sizeof(GuestMenuRow) && !HLE_MEM32(row + 4) &&
                pal_lobby_available()) {
                pal_lobby_action(PAL_LOBBY_JOIN, i);
                break;
            }
        }
    } else {
        __real_hle_CITH_StockMenuCallback();
    }
}

void __wrap_hle_CITH_LoadMenuUpdate(void)
{
    load_profile_draw_pending = false;
    /* Stock open-child sets the shared Load panel's parent on entry. */
    if (!stock_load_menu || HLE_MEM32(g_esp) != PAL_FRONTEND_LOAD_RESULT ||
        HLE_MEM32(stock_load_menu + 0x30) != host_menu()) {
        __real_hle_CITH_LoadMenuUpdate();
        return;
    }
    if (pal_online_host_modal_active()) {
        recomp_menu_click_active(HOST_MODAL_COOKIE);
        pal_online_host_modal_tick();
        float x, y;
        if (__real_recomp_menu_take_click(&x, &y))
            pal_online_host_modal_click(x * 640.f, y * 480.f);
        if (recomp_menu_take_right_click(&x, &y))
            pal_online_host_modal_right_click(x * 640.f, y * 480.f);
        bool online = false;
        int res = pal_online_host_modal_take_result(&online);
        if (res != 0) {
            recomp_menu_click_active(0);
            if (res > 0) {
                pal_net_set_host_online_enabled(online);
                if (pal_lobby_has_session()) {
                    if (host_modal_is_load) {
                        host_choice = HOST_IDLE;
                        pal_campaign_publish();
                        pal_session_publish_start(2u);
                        g_eax = 1;
                        return;
                    }
                    host_choice = HOST_WAIT_NEW;
                    pal_menu_host_ready();
                } else {
                    host_choice = host_modal_is_load ? HOST_WAIT_LOAD : HOST_WAIT_NEW;
                    if (pal_net_role() != 1) pal_lobby_action(PAL_LOBBY_HOST, 0);
                }
                g_eax = 0;
                return;
            }
            host_choice = HOST_IDLE;
            g_eax = 2;
            return;
        }
        load_profile_draw_pending = true;
        g_eax = 0;
        return;
    }
    if (host_choice == HOST_WAIT_LOAD) pal_session_poll_attachment();
    if (host_choice == HOST_ACCEPT_LOAD) {
        host_choice = HOST_IDLE;
        pal_campaign_publish();
        pal_session_publish_start(2u);
        g_eax = 1;
    } else if (host_choice == HOST_WAIT_LOAD) {
        /* Result 0 keeps the stock front end in its Load state. */
        g_eax = 0;
        if (host_failed()) {
            host_choice = HOST_IDLE;
            g_eax = 2;
        }
    } else {
        const bool slots = load_slots() && pal_nickname_available();
        if (!slots && profile_menu == stock_load_menu) close_profile();
        if (slots && profile_input(stock_load_menu, false, true)) {
            load_profile_draw_pending = true;
            g_eax = 0;
            return;
        }
        clickable_profile = slots ? stock_load_menu : 0;
        __real_hle_CITH_LoadMenuUpdate();
        clickable_profile = 0;
        if (g_eax == 1) {
            if (!pal_online_host_modal_active()) {
                host_modal_is_load = true;
                pal_online_host_modal_open();
                recomp_menu_click_active(HOST_MODAL_COOKIE);
                load_profile_draw_pending = true;
            }
            g_eax = 0;
        } else if (g_eax == 0 && load_slots() && pal_nickname_available()) {
            load_profile_draw_pending = true;
        }
    }
}

void __wrap_hle_CITH_MenuHandleInput(void)
{
    const uint32_t menu = HLE_ARG(0);
    const bool waiting_for_new = root_menu && host_choice == HOST_WAIT_NEW && menu == host_menu();
    if (root_menu) pal_session_poll_attachment();
    if (HLE_MEM32(EXIT_STATE) != 0 && pal_online_guest_lobby_active()) {
        pal_online_guest_lobby_close();
        recomp_menu_click_active(0);
    }
    if (waiting_for_new) {
        update_panel(menu);
        return;
    }
    const char *role = getenv("CITH_SESSION_SLOT");
    if (root_menu && role && !strcmp(role, "2") && pal_lobby_has_session() &&
        HLE_MEM32(EXIT_STATE) == 0 && !pal_session_guest_frontend_entering()) {
        close_profile();
        close_address();
        if (pal_online_browser_active()) pal_online_browser_close();
        if (!pal_online_guest_lobby_active()) pal_online_guest_lobby_open();
        recomp_menu_click_active(GUEST_LOBBY_COOKIE);
        float x, y;
        if (__real_recomp_menu_take_click(&x, &y))
            pal_online_guest_lobby_click(x * 640.f, y * 480.f);
        if (!pal_online_guest_lobby_tick())
            recomp_menu_click_active(0);
        return;
    }
    if (pal_online_guest_lobby_active()) {
        pal_online_guest_lobby_close();
        recomp_menu_click_active(0);
    }
    const bool profile_panel = root_menu && pal_nickname_available();
    const bool field = profile_panel && menu == lobby_menu();
    const bool picker = profile_panel && (menu == lobby_menu() || menu == results_menu()) &&
                        pal_nickname_join_pending();
    if (address_editor && menu != lobby_menu()) close_address();
    if (picker && address_editor) pal_join_address_suspend();
    if (profile_input(menu, picker,
                      field && !address_editor && !pal_online_browser_active() && !pal_online_host_modal_active()))
        return;
    if (pal_online_host_modal_active()) {
        recomp_menu_click_active(HOST_MODAL_COOKIE);
        pal_online_host_modal_tick();
        float x, y;
        if (__real_recomp_menu_take_click(&x, &y))
            pal_online_host_modal_click(x * 640.f, y * 480.f);
        if (recomp_menu_take_right_click(&x, &y))
            pal_online_host_modal_right_click(x * 640.f, y * 480.f);
        bool online = false;
        int res = pal_online_host_modal_take_result(&online);
        if (res != 0) {
            recomp_menu_click_active(0);
            if (res > 0) {
                pal_net_set_host_online_enabled(online);
                if (pal_lobby_has_session()) {
                    if (host_modal_is_load) host_choice = HOST_ACCEPT_LOAD;
                    else { host_choice = HOST_WAIT_NEW; pal_menu_host_ready(); }
                } else {
                    host_choice = host_modal_is_load ? HOST_WAIT_LOAD : HOST_WAIT_NEW;
                    if (pal_net_role() != 1) pal_lobby_action(PAL_LOBBY_HOST, 0);
                }
            } else {
                host_choice = HOST_IDLE;
            }
        }
        return;
    }
    if (pal_online_browser_active()) {
        recomp_menu_click_active(6);
        float x, y;
        if (__real_recomp_menu_take_click(&x, &y))
            pal_online_browser_click(x * 640.f, y * 480.f);
        if (!pal_online_browser_tick()) recomp_menu_click_active(0);
        return;
    }
    if (address_editor) {
        recomp_menu_click_active(ADDRESS_CLICK_COOKIE);
        float x, y;
        if (__real_recomp_menu_take_click(&x, &y)) pal_join_address_click(x * 640.f, y * 480.f);
        if (!pal_join_address_tick()) close_address();
        return;
    }
    clickable_profile = field ? menu : 0;
    __real_hle_CITH_MenuHandleInput();
    clickable_profile = 0;
}

int __wrap_cith_display_menu_is_active(uint32_t menu)
{
    static int preview = -1;
    if (preview < 0) {
        const char *opt = PAL_ENV(PREVIEW_LEVEL);
        preview = 0;
        if (opt && getenv("CITH_SESSION_DIR")) {
            char *tail;
            long level = strtol(opt, &tail, 10);
            if (!*tail && level >= FIRST_PREVIEW_LEVEL && level <= LAST_PREVIEW_LEVEL)
                preview = (int)level;
        }
    }
    if (preview && menu && hle_var_CITH_FrontendMenuTable &&
        menu == HLE_MEM32(hle_var_CITH_FrontendMenuTable) && HLE_MEM32(CURRENT_LEVEL) == 0 &&
        !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING) && !HLE_MEM32(EXIT_STATE)) {
        /* Use the same stock title-to-level load as the bonus selector, only in the preview. */
        HLE_MEM32(REQUESTED_LEVEL) = (uint32_t)preview;
        HLE_MEM32(EXIT_STATE) = LOAD_REQUESTED_LEVEL;
        fprintf(stderr, "CITH Co-op: requested direct PAL level %d\n", preview);
        preview = 0;
    }
    bool panel = root_menu && (menu == storage + offsetof(GuestMultiplayerMenu, lobby) ||
                               menu == storage + offsetof(GuestMultiplayerMenu, results) || menu == host_menu());
    if (panel)
        update_panel(menu);
    previous_input_menu = menu;
    // Stock frontend_click uses the Display panel's bounds for a fourth mouse row.
    return panel || has_multiplayer_row(menu) || __real_cith_display_menu_is_active(menu);
}
