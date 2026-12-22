#ifdef CITH_TARGET_PS2
#include "../cith-recomp/ps2/cith_ps2_pal_bridge.h"
#endif
#include "pal-join-address.h"
#include "pal-join-view.h"
#include "pal-env.h"
#include "pal-lobby.h"
#include "pal-net.h"
#include "pal-online-ui.h"
#ifndef CITH_TARGET_PS2
#include "input/input_bindings.h"
#endif
#include "pal-platform.h"

#ifndef CITH_TARGET_PS2
#include <SDL3/SDL.h>
#endif
#include <limits.h>
#include <stdio.h>
#include <string.h>

static SDL_SpinLock lock;
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
void recomp_set_win32_text_hook(int (*hook)(uint32_t msg, uint32_t wp, uint32_t lp));
static bool win32_text_active;
#else
static SDL_Window *window;
static SDL_WindowID window_id;
#endif
static PalJoinView editor;
static unsigned action;
static bool seed_pending, closing, exit_key, allow_status;
static uint64_t next_read;

static const unsigned NO_ACTION = UINT_MAX;

static void insert(const char *text)
{
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p < ' ' || *p > '~') continue;
        seed_pending = false;
        if (editor.selected) {
            editor.address[0] = '\0';
            editor.cursor = 0;
            editor.selected = false;
        }
        const unsigned n = (unsigned)strlen(editor.address);
        if (n == PAL_JOIN_ADDRESS_MAX) break;
        memmove(editor.address + editor.cursor + 1, editor.address + editor.cursor, n - editor.cursor + 1);
        editor.address[editor.cursor++] = (char)*p;
    }
}

static void erase(bool backward)
{
    seed_pending = false;
    if (editor.selected) {
        editor.address[0] = '\0';
        editor.cursor = 0;
        editor.selected = false;
        return;
    }
    if (backward && !editor.cursor) return;
    if (backward) --editor.cursor;
    const unsigned n = (unsigned)strlen(editor.address);
    if (editor.cursor < n)
        memmove(editor.address + editor.cursor, editor.address + editor.cursor + 1, n - editor.cursor);
}

#if defined(_WIN32) || defined(CITH_TARGET_PS2)
static void paste_win32_clipboard(void)
{
#ifdef CITH_TARGET_PS2
    char clip[PAL_JOIN_ADDRESS_MAX + 2];
    if (cith_ps2_get_clipboard(clip, sizeof clip)) insert(clip);
#else
    if (!OpenClipboard(NULL)) return;
    HANDLE data = GetClipboardData(CF_TEXT);
    if (data) {
        const char *text = (const char *)GlobalLock(data);
        if (text) {
            insert(text);
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
#endif
}

static int win32_edit_event(uint32_t msg, uint32_t wp, uint32_t lp)
{
    const bool repeat = (lp & (1u << 30)) != 0;
    SDL_LockSpinlock(&lock);
    if (closing || action != NO_ACTION) {
        SDL_UnlockSpinlock(&lock);
        return 0;
    }
    if (msg == WM_CHAR) {
        if (!editor.busy && editor.focus == PAL_JOIN_FIELD && wp >= ' ' && wp <= '~') {
            char text[2] = {(char)wp, '\0'};
            insert(text);
        }
        SDL_UnlockSpinlock(&lock);
        return 1;
    }
    if (msg != WM_KEYDOWN) {
        SDL_UnlockSpinlock(&lock);
        return 0;
    }
    if (wp == VK_ESCAPE) {
        if (!repeat) {
            action = PAL_JOIN_BACK;
            exit_key = true;
        }
        SDL_UnlockSpinlock(&lock);
        return 1;
    }
    if (editor.busy) {
        SDL_UnlockSpinlock(&lock);
        return 1;
    }
    if (wp == VK_TAB) {
        const unsigned count = PAL_JOIN_FIRST_RECENT + 3 * editor.count;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        editor.focus = (editor.focus + (shift ? count - 1 : 1)) % count;
        SDL_UnlockSpinlock(&lock);
        return 1;
    }
    if (wp == VK_RETURN) {
        if (!repeat) {
            action = editor.focus == PAL_JOIN_FIELD ? PAL_JOIN_COMMIT : editor.focus;
            exit_key = action == PAL_JOIN_BACK;
        }
        SDL_UnlockSpinlock(&lock);
        return 1;
    }
    if (editor.focus == PAL_JOIN_FIELD) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        switch (wp) {
        case 'A': if (ctrl) editor.selected = true; break;
        case 'V': if (ctrl) paste_win32_clipboard(); break;
        case VK_HOME: editor.cursor = 0; editor.selected = false; break;
        case VK_END: editor.cursor = (unsigned)strlen(editor.address); editor.selected = false; break;
        case VK_LEFT:
            editor.cursor = editor.selected ? 0 : editor.cursor ? editor.cursor - 1 : 0;
            editor.selected = false;
            break;
        case VK_RIGHT:
            if (editor.selected) editor.cursor = (unsigned)strlen(editor.address);
            else if (editor.address[editor.cursor]) ++editor.cursor;
            editor.selected = false;
            break;
        case VK_BACK: erase(true); break;
        case VK_DELETE: erase(false); break;
        }
    }
    SDL_UnlockSpinlock(&lock);
    return 1;
}

static void text_hook_start(void)
{
    recomp_set_win32_text_hook(win32_edit_event);
    win32_text_active = true;
}

static void text_hook_stop(void)
{
    if (!win32_text_active) return;
    recomp_set_win32_text_hook(NULL);
    win32_text_active = false;
}
#else
static bool SDLCALL edit_event(void *unused, SDL_Event *event)
{
    (void)unused;
    if (event->type != SDL_EVENT_TEXT_INPUT && event->type != SDL_EVENT_KEY_DOWN) return true;
    if (event->type == SDL_EVENT_TEXT_INPUT && event->text.windowID != window_id) return true;
    if (event->type == SDL_EVENT_KEY_DOWN && event->key.windowID != window_id) return true;
    char *clipboard = NULL;
    if (event->type == SDL_EVENT_KEY_DOWN && event->key.key == SDLK_V &&
        (event->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) clipboard = SDL_GetClipboardText();
    SDL_LockSpinlock(&lock);
    if (closing || action != NO_ACTION) goto out;
    if (event->type == SDL_EVENT_TEXT_INPUT) {
        if (!editor.busy && editor.focus == PAL_JOIN_FIELD) insert(event->text.text);
        goto out;
    }
    const SDL_KeyboardEvent *key = &event->key;
    if (key->key == SDLK_ESCAPE) {
        if (!key->repeat) {
            action = PAL_JOIN_BACK;
            exit_key = true;
        }
        goto out;
    }
    if (editor.busy) goto out;
    if (key->key == SDLK_TAB) {
        const unsigned count = PAL_JOIN_FIRST_RECENT + 3 * editor.count;
        editor.focus = (editor.focus + (key->mod & SDL_KMOD_SHIFT ? count - 1 : 1)) % count;
        goto out;
    }
    if (key->key == SDLK_RETURN || key->key == SDLK_KP_ENTER) {
        if (!key->repeat) {
            action = editor.focus == PAL_JOIN_FIELD ? PAL_JOIN_COMMIT : editor.focus;
            exit_key = action == PAL_JOIN_BACK;
        }
        goto out;
    }
    if (editor.focus != PAL_JOIN_FIELD) goto out;
    switch (key->key) {
    case SDLK_A:
        if (key->mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) editor.selected = true;
        break;
    case SDLK_V: if (clipboard) insert(clipboard); break;
    case SDLK_HOME: editor.cursor = 0; editor.selected = false; break;
    case SDLK_END: editor.cursor = (unsigned)strlen(editor.address); editor.selected = false; break;
    case SDLK_LEFT:
        editor.cursor = editor.selected ? 0 : editor.cursor ? editor.cursor - 1 : 0;
        editor.selected = false;
        break;
    case SDLK_RIGHT:
        if (editor.selected) editor.cursor = (unsigned)strlen(editor.address);
        else if (editor.address[editor.cursor]) ++editor.cursor;
        editor.selected = false;
        break;
    case SDLK_BACKSPACE: erase(true); break;
    case SDLK_DELETE: erase(false); break;
    }
out:
    SDL_UnlockSpinlock(&lock);
    SDL_free(clipboard);
    return true;
}

static void SDLCALL text_start(void *unused)
{
    (void)unused;
    window = SDL_GetKeyboardFocus();
    if (!window) return;
    window_id = SDL_GetWindowID(window);
    if (!SDL_AddEventWatch(edit_event, NULL)) window = NULL;
    else if (!SDL_StartTextInput(window)) {
        SDL_RemoveEventWatch(edit_event, NULL);
        window = NULL;
    }
}

static void SDLCALL text_stop(void *unused)
{
    (void)unused;
    SDL_RemoveEventWatch(edit_event, NULL);
    if (window) SDL_StopTextInput(window);
    window = NULL;
}
#endif

static PalFile *open_view(const char *name)
{
    const char *directory = PAL_ENV(LOBBY_DIR);
    if (!directory || !*directory) return NULL;
    char path[PATH_MAX];
    const int n = snprintf(path, sizeof path, "%s/%s", directory, name);
    return n > 0 && n < (int)sizeof path ? pal_fopen(path, "r") : NULL;
}

static bool read_line(PalFile *file, char *line, size_t capacity)
{
    if (!pal_fgets(line, (int)capacity, file)) return false;
    char *end = strchr(line, '\n');
    if (!end) return false;
    *end = '\0';
    return true;
}

static void refresh(void)
{
    const uint64_t now = SDL_GetTicks();
    if (now < next_read) return;
    next_read = now + 90;
    PalJoinRecent recent[PAL_JOIN_RECENTS] = {0};
    unsigned count = 0;
    PalFile *file = open_view("join-history");
    if (file) {
        char line[PAL_JOIN_ADDRESS_MAX + 4];
        while (count < PAL_JOIN_RECENTS && read_line(file, line, sizeof line)) {
            if ((line[0] != '0' && line[0] != '1') || line[1] != '\t' || !line[2]) continue;
            strcpy(recent[count].address, line + 2);
            recent[count++].pinned = line[0] == '1';
        }
        pal_fclose(file);
    }
    char seed[PAL_JOIN_ADDRESS_MAX + 2] = {0};
    file = open_view("join-address");
    if (file) {
        if (!read_line(file, seed, sizeof seed)) seed[0] = '\0';
        pal_fclose(file);
    }
    SDL_LockSpinlock(&lock);
    if (seed_pending && *seed) {
        seed_pending = false;
        strcpy(editor.address, seed);
        editor.cursor = (unsigned)strlen(editor.address);
        editor.selected = true;
    }
    if (action == NO_ACTION) {
        memcpy(editor.recent, recent, count * sizeof(*recent));
        editor.count = count;
        if (editor.focus >= PAL_JOIN_FIRST_RECENT + 3 * count) editor.focus = PAL_JOIN_FIELD;
    }
    SDL_UnlockSpinlock(&lock);
}

void pal_join_address_open(void)
{
    editor = (PalJoinView){0};
    action = NO_ACTION;
    exit_key = closing = allow_status = false;
    seed_pending = true;
    next_read = 0;
    pal_lobby_request("show direct", "Join via IP");
    refresh();
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
    text_hook_start();
#else
    SDL_RunOnMainThread(text_start, NULL, true);
#endif
}

void pal_join_address_suspend(void)
{
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
    text_hook_stop();
#else
    if (window) SDL_RunOnMainThread(text_stop, NULL, true);
#endif
}

void pal_join_address_close(void)
{
    pal_join_address_suspend();
}

void pal_join_address_click(float x, float y)
{
    if (pal_online_pw_prompt_active()) {
        pal_online_pw_prompt_click(x, y);
        return;
    }
    SDL_LockSpinlock(&lock);
    const int hit = pal_join_view_hit(&editor, x, y);
    if (!closing && action == NO_ACTION && hit >= 0 && (!editor.busy || hit == PAL_JOIN_BACK)) {
        editor.focus = (unsigned)hit;
        if (hit == PAL_JOIN_FIELD) {
            editor.cursor = (unsigned)strlen(editor.address);
            editor.selected = false;
        } else if (hit == PAL_JOIN_OPTIN) {
            editor.optin_checked = !editor.optin_checked;
        } else {
            action = (unsigned)hit;
        }
    }
    SDL_UnlockSpinlock(&lock);
}

static bool joining(const char *status)
{
    return status && (!strcmp(status, "Joining...") || !strcmp(status, "Connected"));
}

bool pal_join_address_tick(void)
{
    if (pal_online_pw_prompt_active()) {
        int pr = pal_online_pw_prompt_tick();
        if (pr > 0) {
            closing = true;
            return false;
        }
        if (pr < 0) {
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
            text_hook_start();
#else
            SDL_RunOnMainThread(text_start, NULL, true);
#endif
        }
        return true;
    }
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
    if (!win32_text_active && !closing) text_hook_start();
#else
    if (!window && !closing) SDL_RunOnMainThread(text_start, NULL, true);
#endif
    refresh();
    const char *status = pal_lobby_status();
    SDL_LockSpinlock(&lock);
    unsigned take = action;
    action = NO_ACTION;
    const bool pending = allow_status && joining(status);
    editor.busy = pending;
    editor.needs_optin = pal_net_is_room_code_text(editor.address) && !pal_net_online_accepted();
    if (take == PAL_JOIN_BACK) closing = true;
    const bool back = closing;
    const bool wait_key = exit_key;
    char endpoint[PAL_JOIN_ADDRESS_MAX + 1] = {0};
    const char *verb = "connect";
    bool grant_optin = false;
    if (take == PAL_JOIN_COMMIT) {
        if (!editor.needs_optin || editor.optin_checked) {
            strcpy(endpoint, editor.address);
            grant_optin = editor.needs_optin && editor.optin_checked;
        }
    } else if (take >= PAL_JOIN_FIRST_RECENT && take < PAL_JOIN_FIRST_RECENT + 3 * editor.count) {
        const unsigned row = take - PAL_JOIN_FIRST_RECENT;
        strcpy(endpoint, editor.recent[row / 3].address);
        if (row % 3 == 1) verb = "pin";
        if (row % 3 == 2) verb = "forget";
    }
    SDL_UnlockSpinlock(&lock);
    if (back) {
        if (take == PAL_JOIN_BACK) pal_lobby_request("cancel", "Co-op");
        return wait_key && recomp_bindings_menu_keys();
    }
    if (!pending && *endpoint) {
        if (grant_optin)
            pal_net_set_online_accepted(true);
        const bool connect = !strcmp(verb, "connect");
        if (connect) {
            if (pal_net_connect_direct(endpoint, NULL)) {
                allow_status = true;
                SDL_LockSpinlock(&lock);
                editor.busy = true;
                SDL_UnlockSpinlock(&lock);
                closing = true;
                return false;
            }
            if (pal_net_last_join_error() == PAL_JOIN_ERR_PASSWORD_REQUIRED) {
                pal_join_address_suspend();
                pal_online_pw_prompt_open_direct(endpoint, endpoint);
                return true;
            }
            allow_status = true;
        } else {
            char command[PAL_JOIN_ADDRESS_MAX + 10];
            snprintf(command, sizeof command, "%s %s", verb, endpoint);
            (void)pal_lobby_request(command, NULL);
        }
    }
    return true;
}

void pal_join_address_draw(void)
{
    SDL_LockSpinlock(&lock);
    editor.needs_optin = pal_net_is_room_code_text(editor.address) && !pal_net_online_accepted();
    PalJoinView view = editor;
    SDL_UnlockSpinlock(&lock);
    if (allow_status) {
        const char *status = pal_lobby_status();
        if (status && strcmp(status, "Co-op")) view.status = status;
    }
    pal_join_view_draw(&view);
    if (pal_online_pw_prompt_active())
        pal_online_pw_prompt_draw();
}
