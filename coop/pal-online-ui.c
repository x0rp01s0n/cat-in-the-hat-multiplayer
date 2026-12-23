#ifdef CITH_TARGET_PS2
#include "../cith-recomp/ps2/cith_ps2_pal_bridge.h"
#endif
#include "pal-online-ui.h"
#include "coopnet/coopnet.h"
#include "pal-coopnet-config.h"
#include "pal-lobby.h"
#include "pal-menu-paint.h"
#include "pal-net.h"
#include "pal-nickname.h"
#include "pal-platform.h"
#include "pal-player-tint.h"

#ifndef CITH_TARGET_PS2
#include <SDL3/SDL.h>
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float x, y, w, h; } Box;

enum {
    PANEL_CAP = 128,
    MAX_VERTS = PANEL_CAP * 6,
    LOBBY_NAME_MAX = 32,
    PASSWORD_MAX = 24,
    SEARCH_MAX = 32,
    BROWSER_MAX_ROWS = 32,
};

typedef struct {
    PalMenuVertex points[MAX_VERTS];
    unsigned count;
} UiPanel;

static const uint32_t kAccent  = 0xFFDAB667u;
static const uint32_t kWarn    = 0xFFE6B566u;
static const uint32_t kLine    = 0xFF6F6267u;
static const uint32_t kFill    = 0xFF201D24u;
static const uint32_t kSubFill = 0xFF1A171Eu;
static const uint32_t kField   = 0xFF28262Cu;
static const uint32_t kBtn     = 0xFF312B36u;
static const uint32_t kBtnHi   = 0xFF463A37u;
static const uint32_t kBtnOn   = 0xFF53432Du;
static const uint32_t kBorder  = 0xFF9A8874u;
static const uint32_t kCheck   = 0xFF28262Cu;
static const uint32_t kLight   = 0xFFEEE5D9u;
static const uint32_t kOk      = 0xFF69B578u;

/* ---- Drawing helpers (strictly bounded, zero text overflow) ----------------------------- */

static void solid(UiPanel *p, Box b, uint32_t color)
{
    if (p->count + 6 > MAX_VERTS || b.w <= 0.f || b.h <= 0.f) return;
    pal_menu_paint_rect(p->points + p->count, b.x, b.y, b.w, b.h, color);
    p->count += 6;
}

static void frame(UiPanel *p, Box b, uint32_t fill, uint32_t border)
{
    solid(p, b, border);
    solid(p, (Box){b.x + 1.f, b.y + 1.f, b.w - 2.f, b.h - 2.f}, fill);
}

static bool hit(Box b, float x, float y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

static void checkbox(UiPanel *p, float x, float y, bool checked, bool active)
{
    Box outer = {x, y, 14.f, 14.f};
    frame(p, outer, kCheck, active ? kAccent : kLine);
    if (checked)
        solid(p, (Box){x + 3.f, y + 3.f, 8.f, 8.f}, kAccent);
}

static void text_center_y(const char *s, int x, int cy, float scale, bool dim)
{
    pal_menu_paint_text(s, x, cy - 6 - (int)(scale * 12.f), scale, dim);
}

static void button_label(const char *s, Box b, float scale, bool dim)
{
    float w = pal_menu_paint_width(s, 64) * scale;
    text_center_y(s, (int)(b.x + (b.w - w) * 0.5f), (int)(b.y + b.h * 0.5f), scale, dim);
}

static void text_right(const char *s, int right_x, int cy, float scale, bool dim)
{
    float w = pal_menu_paint_width(s, 64) * scale;
    text_center_y(s, right_x - (int)w, cy, scale, dim);
}

static void flush(UiPanel *p)
{
    if (p->count) pal_menu_paint_draw(p->points, p->count);
}

static void truncate_to_width(const char *src, char *out, size_t out_cap, float max_w, float scale)
{
    if (!out || out_cap == 0) return;
    if (!src || !src[0]) { out[0] = '\0'; return; }
    unsigned len = (unsigned)strlen(src);
    if (len >= out_cap) len = (unsigned)out_cap - 1;
    if (pal_menu_paint_width(src, len) * scale <= max_w) {
        if (out != src) memmove(out, src, len);
        out[len] = '\0';
        return;
    }
    const float dots_w = pal_menu_paint_width("...", 3) * scale;
    unsigned fit = 0;
    while (fit < len && fit + 4 < out_cap) {
        if (pal_menu_paint_width(src, fit + 1) * scale + dots_w > max_w) break;
        ++fit;
    }
    if (out != src) memmove(out, src, fit);
    memcpy(out + fit, "...", 3);
    out[fit + 3] = '\0';
}

static const char *const kCoatNames[PAL_CAT_COLORS + 1] = {
    "Automatic", "Original", "Ocean", "Emerald", "Magma",
    "Nebula", "Crystal", "Cartoon", "Metallic", "Material",
};

static uint32_t coat_swatch_color(unsigned color)
{
    const PalPlayerTint tint = pal_player_tint(color == 1 ? PAL_CAT_COLORS : color, 0);
    return 0xFF000000u |
           ((uint32_t)(255.f * tint.accent[0]) << 16) |
           ((uint32_t)(255.f * tint.accent[1]) << 8) |
           (uint32_t)(255.f * tint.accent[2]);
}

static void draw_coat_swatch(UiPanel *p, float x, float y, float size, unsigned color)
{
    if (color == 1) {
        frame(p, (Box){x, y, size, size}, 0xFF25232Au, kLine);
        float sh = size * 0.30f;
        if (sh < 2.f) sh = 2.f;
        solid(p, (Box){x + 1.f, y + (size - sh) * 0.5f, size - 2.f, sh}, coat_swatch_color(1));
    } else if (color >= 2 && color <= PAL_CAT_COLORS) {
        frame(p, (Box){x, y, size, size}, coat_swatch_color(color), kLine);
    } else {
        frame(p, (Box){x, y, size, size}, 0xFF55505Cu, kLine);
    }
}

static unsigned collect_lobby_players(PalLobbyPlayer out[8])
{
    unsigned count = pal_net_list_lobby_players(out, 8);
    if (count == 0) {
        memset(&out[0], 0, sizeof out[0]);
        char local_nick[25] = {0};
        pal_net_local_name(local_nick, sizeof local_nick);
        int role = pal_net_role();
        int seat = pal_net_seat();
        out[0].seat = (seat >= 1 && seat <= 8) ? (uint8_t)seat : 1;
        out[0].color = pal_net_local_color();
        out[0].is_host = (role != 2);
        out[0].is_local = true;
        snprintf(out[0].name, sizeof out[0].name, "%s",
                 local_nick[0] ? local_nick : (role == 2 ? "Player" : "Host"));
        count = 1;
    }
    return count;
}

static void draw_player_grid_rects(UiPanel *p, float grid_top_y, const PalLobbyPlayer players[8], unsigned count)
{
    if (count > 8) count = 8;
    if (count > 4)
        solid(p, (Box){319.f, grid_top_y - 6.f, 1.f, 60.f}, kLine);
    for (unsigned i = 0; i < count; ++i) {
        float cx = (i < 4) ? 84.f : 326.f;
        float ry = grid_top_y + (float)(i % 4) * 15.f;
        draw_coat_swatch(p, cx, ry - 5.f, 10.f, players[i].color);
    }
}

static void draw_player_grid_text(float grid_top_y, const PalLobbyPlayer players[8], unsigned count)
{
    if (count > 8) count = 8;
    char cell[48];
    for (unsigned i = 0; i < count; ++i) {
        float cx = (i < 4) ? 84.f : 326.f;
        float ry = grid_top_y + (float)(i % 4) * 15.f;
        if (players[i].is_host)
            snprintf(cell, sizeof cell, "%s (Host)", players[i].name);
        else if (players[i].is_local)
            snprintf(cell, sizeof cell, "%s (You)", players[i].name);
        else
            snprintf(cell, sizeof cell, "%s", players[i].name);
        truncate_to_width(cell, cell, sizeof cell, 212.f, 0.45f);
        text_center_y(cell, (int)(cx + 15.f), (int)ry, 0.45f, !players[i].is_local);
    }
}

static int player_grid_hit(float grid_top_y, unsigned count, float x, float y)
{
    if (count > 8) count = 8;
    for (unsigned i = 0; i < count; ++i) {
        float cx = (i < 4) ? 84.f : 326.f;
        float ry = grid_top_y + (float)(i % 4) * 15.f;
        Box b = {cx - 2.f, ry - 7.f, 230.f, 15.f};
        if (hit(b, x, y)) return (int)i;
    }
    return -1;
}

/* Word-wrap text strictly inside max_w pixels, returning next Y coordinate. */
static float draw_wrapped_text(const char *s, float x, float y, float max_w, float line_h,
                               float scale, bool dim)
{
    if (!s || !s[0]) return y;
    const char *p = s;
    char line[160];
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        size_t len = 0;
        line[0] = '\0';
        while (*p) {
            const char *ws = p;
            while (*ws && *ws != ' ') ++ws;
            size_t wlen = (size_t)(ws - p);
            if (wlen == 0) break;
            if (len == 0) {
                size_t take = wlen < sizeof line - 1 ? wlen : sizeof line - 1;
                /* If single word exceeds max_w, hard-split it so it never overflows. */
                while (take > 1 && pal_menu_paint_width(p, (unsigned)take) * scale > max_w)
                    --take;
                memcpy(line, p, take);
                line[take] = '\0';
                len = take;
                p += take;
                if (take < wlen) break;
            } else {
                if (len + 1 + wlen >= sizeof line) break;
                char cand[160];
                memcpy(cand, line, len);
                cand[len] = ' ';
                memcpy(cand + len + 1, p, wlen);
                size_t clen = len + 1 + wlen;
                cand[clen] = '\0';
                if (pal_menu_paint_width(cand, (unsigned)clen) * scale > max_w)
                    break;
                memcpy(line, cand, clen + 1);
                len = clen;
                p = ws;
            }
            while (*p == ' ') ++p;
        }
        if (len > 0) {
            text_center_y(line, (int)x, (int)y, scale, dim);
            y += line_h;
        }
    }
    return y;
}

static void mask_password(const char *src, bool show, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (show) {
        if (n) memcpy(out, src, n);
    } else {
        for (size_t i = 0; i < n; ++i) out[i] = '*';
    }
    out[n] = '\0';
}

static bool ascii_allowed_name(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == ' ' || c == '_' || c == '-' || c == '#' || c == '?' || c == '=';
}

static bool ascii_allowed_pw(unsigned char c)
{
    return c >= 33 && c <= 126;
}

static void str_insert_char(char *buf, unsigned max_len, unsigned *cursor, char ch)
{
    unsigned n = (unsigned)strlen(buf);
    if (n >= max_len) return;
    if (*cursor > n) *cursor = n;
    memmove(buf + *cursor + 1, buf + *cursor, n - *cursor + 1);
    buf[(*cursor)++] = ch;
}

static void str_backspace(char *buf, unsigned *cursor)
{
    if (*cursor == 0) return;
    unsigned n = (unsigned)strlen(buf);
    if (*cursor > n) *cursor = n;
    memmove(buf + *cursor - 1, buf + *cursor, n - *cursor + 1);
    --(*cursor);
}

static void draw_field_with_caret(UiPanel *p, Box b, const char *display, bool focused,
                                  unsigned cursor, float scale)
{
    frame(p, b, kField, focused ? kAccent : kLine);
    if (focused) {
        unsigned n = (unsigned)strlen(display);
        unsigned c = cursor < n ? cursor : n;
        float cx = b.x + 8.f + pal_menu_paint_width(display, c) * scale;
        if (cx < b.x + b.w - 6.f)
            solid(p, (Box){cx, b.y + 5.f, 1.5f, b.h - 10.f}, kLight);
    }
}

/* ---- Forward declarations of modal states ----------------------------------------------- */

typedef enum {
    HOST_STEP_CONFIG = 0,
    HOST_STEP_READY  = 1,
} HostStep;

static bool s_host_open;
static bool s_host_editing_profile;
static HostStep s_host_step;
static int  s_host_result; /* 0=open, 1=start, -1=cancel */
static bool s_host_result_online;
static bool s_host_accept_draft;
static int  s_host_mode; /* 0=Online Public, 1=Online Private, 2=LAN Only */
static PalLobbySettings s_host_draft;
static bool s_host_show_pw;
static int  s_host_focus; /* 0=name, 1=password, -1=none */
static unsigned s_host_name_cur, s_host_pw_cur;
static bool s_host_escape_req, s_host_enter_req, s_host_tab_req;

static bool s_guest_open;
static bool s_guest_editing_profile;
static bool s_guest_escape_req;

static bool s_lset_open;
static PalLobbySettings s_lset_draft;
static bool s_lset_show_pw;
static int  s_lset_focus; /* 0=name, 1=password, -1=none */
static unsigned s_lset_name_cur, s_lset_pw_cur;
static uint64_t s_lset_saved_until_ms;
static bool s_lset_escape_req, s_lset_enter_req, s_lset_tab_req;

static bool s_browser_open;
static char s_browser_search[SEARCH_MAX + 1];
static unsigned s_browser_search_cur;
static bool s_browser_search_focus;
static int  s_browser_filter; /* 0=All, 1=Online, 2=LAN, 3=Open */
static int  s_browser_sort;   /* 0=Players desc, 1=Name asc, 2=LAN first */
static unsigned s_browser_page;
static bool s_browser_sel_valid;
static unsigned s_browser_sel_raw;
static unsigned s_browser_last_click_raw;
static uint64_t s_browser_last_click_ms;
static char s_browser_err[64];
static uint64_t s_browser_err_until_ms;
static uint64_t s_browser_refresh_until_ms;
static bool s_browser_escape_req, s_browser_enter_req;

static bool s_pw_open;
static bool s_pw_is_direct;
static unsigned s_pw_raw_index;
static char s_pw_target[264];
static char s_pw_label[64];
static char s_pw_text[PASSWORD_MAX + 1];
static unsigned s_pw_cur;
static bool s_pw_show;
static char s_pw_err[64];
static int  s_pw_result; /* 0=open, 1=joined, -1=cancel */
static bool s_pw_submit_req, s_pw_escape_req;

static uint64_t s_copied_until_ms;

/* ---- Right-click player kick context menu (Host Lobby Created & Pause Lobby Settings) --- */

static bool s_kick_open;
static uint8_t s_kick_seat;
static char s_kick_name[25];
static Box s_kick_box;

static void kick_menu_close(void)
{
    s_kick_open = false;
    s_kick_seat = 0;
    s_kick_name[0] = '\0';
}

static void kick_menu_validate(const PalLobbyPlayer players[8], unsigned pcount)
{
    if (!s_kick_open) return;
    for (unsigned i = 0; i < pcount; ++i) {
        if (players[i].seat == s_kick_seat && !players[i].is_host && !players[i].is_local)
            return;
    }
    kick_menu_close();
}

static void kick_menu_open_at(uint8_t seat, const char *name, float x, float y)
{
    const float w = 172.f, h = 28.f;
    float bx = x, by = y;
    if (bx + w > 568.f) bx = 568.f - w;
    if (bx < 64.f) bx = 64.f;
    if (by + h > 426.f) by = 426.f - h;
    if (by < 88.f) by = 88.f;
    s_kick_open = true;
    s_kick_seat = seat;
    snprintf(s_kick_name, sizeof s_kick_name, "%s", name ? name : "Player");
    s_kick_box = (Box){bx, by, w, h};
}

static void kick_menu_draw(void)
{
    if (!s_kick_open) return;
    UiPanel p = {0};
    frame(&p, s_kick_box, kFill, kWarn);
    flush(&p);
    char lbl[48];
    snprintf(lbl, sizeof lbl, "Kick %s", s_kick_name);
    truncate_to_width(lbl, lbl, sizeof lbl, s_kick_box.w - 16.f, 0.48f);
    button_label(lbl, s_kick_box, 0.48f, false);
}

static bool kick_menu_handle_left_click(float x, float y)
{
    if (!s_kick_open) return false;
    if (hit(s_kick_box, x, y))
        (void)pal_net_kick_player(s_kick_seat);
    kick_menu_close();
    return true;
}

static bool kick_menu_handle_right_click(float grid_top_y, float x, float y)
{
    PalLobbyPlayer players[8];
    unsigned pcount = collect_lobby_players(players);
    int idx = player_grid_hit(grid_top_y, pcount, x, y);
    if (idx >= 0 && !players[idx].is_host && !players[idx].is_local && players[idx].seat >= 2) {
        kick_menu_open_at(players[idx].seat, players[idx].name, x, y);
        return true;
    }
    kick_menu_close();
    return false;
}

/* ---- Cross-platform text input hook ----------------------------------------------------- */

static SDL_SpinLock s_lock;
static bool s_hook_active;
#if !defined(_WIN32) && !defined(CITH_TARGET_PS2)
static SDL_Window *s_sdl_win;
static SDL_WindowID s_sdl_win_id;
#else
void recomp_set_win32_text_hook(int (*hook)(uint32_t msg, uint32_t wp, uint32_t lp));
#endif

static bool any_modal_open(void)
{
    return s_pw_open || (s_host_open && !s_host_editing_profile) ||
           (s_guest_open && !s_guest_editing_profile) || s_lset_open || s_browser_open;
}

static void handle_text_char(unsigned char ch)
{
    if (s_pw_open) {
        if (ascii_allowed_pw(ch))
            str_insert_char(s_pw_text, PASSWORD_MAX, &s_pw_cur, (char)ch);
    } else if (s_lset_open) {
        if (s_lset_focus == 0 && ascii_allowed_name(ch))
            str_insert_char(s_lset_draft.lobby_name, LOBBY_NAME_MAX, &s_lset_name_cur, (char)ch);
        else if (s_lset_focus == 1 && ascii_allowed_pw(ch))
            str_insert_char(s_lset_draft.password, PASSWORD_MAX, &s_lset_pw_cur, (char)ch);
    } else if (s_host_open && s_host_step == HOST_STEP_CONFIG) {
        if (s_host_focus == 0 && ascii_allowed_name(ch))
            str_insert_char(s_host_draft.lobby_name, LOBBY_NAME_MAX, &s_host_name_cur, (char)ch);
        else if (s_host_focus == 1 && ascii_allowed_pw(ch))
            str_insert_char(s_host_draft.password, PASSWORD_MAX, &s_host_pw_cur, (char)ch);
    } else if (s_browser_open && s_browser_search_focus) {
        if (ch >= ' ' && ch <= '~')
            str_insert_char(s_browser_search, SEARCH_MAX, &s_browser_search_cur, (char)ch);
        s_browser_page = 0;
    }
}

static void handle_backspace(void)
{
    if (s_pw_open) {
        str_backspace(s_pw_text, &s_pw_cur);
    } else if (s_lset_open) {
        if (s_lset_focus == 0) str_backspace(s_lset_draft.lobby_name, &s_lset_name_cur);
        else if (s_lset_focus == 1) str_backspace(s_lset_draft.password, &s_lset_pw_cur);
    } else if (s_host_open && s_host_step == HOST_STEP_CONFIG) {
        if (s_host_focus == 0) str_backspace(s_host_draft.lobby_name, &s_host_name_cur);
        else if (s_host_focus == 1) str_backspace(s_host_draft.password, &s_host_pw_cur);
    } else if (s_browser_open && s_browser_search_focus) {
        str_backspace(s_browser_search, &s_browser_search_cur);
        s_browser_page = 0;
    }
}

static void handle_special_key(int kind /* 1=esc, 2=enter, 3=tab, 4=left, 5=right */)
{
    if (s_pw_open) {
        if (kind == 1) s_pw_escape_req = true;
        else if (kind == 2) s_pw_submit_req = true;
        else if (kind == 4 && s_pw_cur > 0) --s_pw_cur;
        else if (kind == 5 && s_pw_text[s_pw_cur]) ++s_pw_cur;
    } else if (s_lset_open) {
        if (kind == 1) s_lset_escape_req = true;
        else if (kind == 2) s_lset_enter_req = true;
        else if (kind == 3) s_lset_tab_req = true;
        else if (kind == 4) {
            if (s_lset_focus == 0 && s_lset_name_cur > 0) --s_lset_name_cur;
            else if (s_lset_focus == 1 && s_lset_pw_cur > 0) --s_lset_pw_cur;
        } else if (kind == 5) {
            if (s_lset_focus == 0 && s_lset_draft.lobby_name[s_lset_name_cur]) ++s_lset_name_cur;
            else if (s_lset_focus == 1 && s_lset_draft.password[s_lset_pw_cur]) ++s_lset_pw_cur;
        }
    } else if (s_host_open) {
        if (kind == 1) s_host_escape_req = true;
        else if (kind == 2) s_host_enter_req = true;
        else if (kind == 3) s_host_tab_req = true;
        else if (kind == 4 && s_host_step == HOST_STEP_CONFIG) {
            if (s_host_focus == 0 && s_host_name_cur > 0) --s_host_name_cur;
            else if (s_host_focus == 1 && s_host_pw_cur > 0) --s_host_pw_cur;
        } else if (kind == 5 && s_host_step == HOST_STEP_CONFIG) {
            if (s_host_focus == 0 && s_host_draft.lobby_name[s_host_name_cur]) ++s_host_name_cur;
            else if (s_host_focus == 1 && s_host_draft.password[s_host_pw_cur]) ++s_host_pw_cur;
        }
    } else if (s_guest_open && !s_guest_editing_profile) {
        if (kind == 1) s_guest_escape_req = true;
    } else if (s_browser_open) {
        if (kind == 1) s_browser_escape_req = true;
        else if (kind == 2) s_browser_enter_req = true;
        else if (kind == 4 && s_browser_search_focus && s_browser_search_cur > 0) --s_browser_search_cur;
        else if (kind == 5 && s_browser_search_focus && s_browser_search[s_browser_search_cur]) ++s_browser_search_cur;
    }
}

#if defined(_WIN32) || defined(CITH_TARGET_PS2)
static int win32_ui_text_hook(uint32_t msg, uint32_t wp, uint32_t lp)
{
    const bool repeat = (lp & (1u << 30)) != 0;
    SDL_LockSpinlock(&s_lock);
    if (!any_modal_open()) {
        SDL_UnlockSpinlock(&s_lock);
        return 0;
    }
    if (msg == WM_CHAR) {
        if (wp >= ' ' && wp <= '~') handle_text_char((unsigned char)wp);
        SDL_UnlockSpinlock(&s_lock);
        return 1;
    }
    if (msg == WM_KEYDOWN) {
        if (wp == VK_ESCAPE && !repeat) handle_special_key(1);
        else if (wp == VK_RETURN && !repeat) handle_special_key(2);
        else if (wp == VK_TAB) handle_special_key(3);
        else if (wp == VK_BACK) handle_backspace();
        else if (wp == VK_LEFT) handle_special_key(4);
        else if (wp == VK_RIGHT) handle_special_key(5);
        else if (wp == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
#ifdef CITH_TARGET_PS2
            char clip[64];
            if (cith_ps2_get_clipboard(clip, sizeof clip))
                for (unsigned i = 0; clip[i]; ++i) handle_text_char((unsigned char)clip[i]);
#else
            if (OpenClipboard(NULL)) {
                HANDLE h = GetClipboardData(CF_TEXT);
                if (h) {
                    const char *t = (const char *)GlobalLock(h);
                    if (t) {
                        for (unsigned i = 0; t[i]; ++i) handle_text_char((unsigned char)t[i]);
                        GlobalUnlock(h);
                    }
                }
                CloseClipboard();
            }
#endif
        }
        SDL_UnlockSpinlock(&s_lock);
        return 1;
    }
    SDL_UnlockSpinlock(&s_lock);
    return 0;
}

static void sync_text_hook(void)
{
    const bool want = any_modal_open();
    if (want && !s_hook_active) {
        recomp_set_win32_text_hook(win32_ui_text_hook);
        s_hook_active = true;
    } else if (!want && s_hook_active) {
        recomp_set_win32_text_hook(NULL);
        s_hook_active = false;
    }
}
#else
static bool SDLCALL sdl_ui_event(void *unused, SDL_Event *ev)
{
    (void)unused;
    if (ev->type != SDL_EVENT_TEXT_INPUT && ev->type != SDL_EVENT_KEY_DOWN) return true;
    if (ev->type == SDL_EVENT_TEXT_INPUT && ev->text.windowID != s_sdl_win_id) return true;
    if (ev->type == SDL_EVENT_KEY_DOWN && ev->key.windowID != s_sdl_win_id) return true;
    char *clip = NULL;
    if (ev->type == SDL_EVENT_KEY_DOWN && ev->key.key == SDLK_V &&
        (ev->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)))
        clip = SDL_GetClipboardText();
    SDL_LockSpinlock(&s_lock);
    if (!any_modal_open()) {
        SDL_UnlockSpinlock(&s_lock);
        SDL_free(clip);
        return true;
    }
    if (ev->type == SDL_EVENT_TEXT_INPUT) {
        for (const unsigned char *q = (const unsigned char *)ev->text.text; *q; ++q)
            handle_text_char(*q);
    } else {
        const SDL_KeyboardEvent *k = &ev->key;
        if (k->key == SDLK_ESCAPE && !k->repeat) handle_special_key(1);
        else if ((k->key == SDLK_RETURN || k->key == SDLK_KP_ENTER) && !k->repeat) handle_special_key(2);
        else if (k->key == SDLK_TAB) handle_special_key(3);
        else if (k->key == SDLK_BACKSPACE) handle_backspace();
        else if (k->key == SDLK_LEFT) handle_special_key(4);
        else if (k->key == SDLK_RIGHT) handle_special_key(5);
        else if (clip) {
            for (const unsigned char *q = (const unsigned char *)clip; *q; ++q)
                handle_text_char(*q);
        }
    }
    SDL_UnlockSpinlock(&s_lock);
    SDL_free(clip);
    return true;
}

static void SDLCALL sdl_hook_start(void *unused)
{
    (void)unused;
    s_sdl_win = SDL_GetKeyboardFocus();
    if (!s_sdl_win) return;
    s_sdl_win_id = SDL_GetWindowID(s_sdl_win);
    if (!SDL_AddEventWatch(sdl_ui_event, NULL)) { s_sdl_win = NULL; return; }
    if (!SDL_StartTextInput(s_sdl_win)) {
        SDL_RemoveEventWatch(sdl_ui_event, NULL);
        s_sdl_win = NULL;
    }
}

static void SDLCALL sdl_hook_stop(void *unused)
{
    (void)unused;
    if (!s_sdl_win) return;
    SDL_StopTextInput(s_sdl_win);
    SDL_RemoveEventWatch(sdl_ui_event, NULL);
    s_sdl_win = NULL;
}

static void sync_text_hook(void)
{
    const bool want = any_modal_open();
    if (want && !s_hook_active) {
        SDL_RunOnMainThread(sdl_hook_start, NULL, true);
        s_hook_active = (s_sdl_win != NULL);
    } else if (!want && s_hook_active) {
        SDL_RunOnMainThread(sdl_hook_stop, NULL, true);
        s_hook_active = false;
    }
}
#endif

static const char *join_err_text(int err)
{
    switch (err) {
    case PAL_JOIN_ERR_FULL:              return "Lobby is full";
    case PAL_JOIN_ERR_VERSION:           return "Version mismatch";
    case PAL_JOIN_ERR_PASSWORD_REQUIRED: return "Password required";
    case PAL_JOIN_ERR_WRONG_PASSWORD:    return "Wrong password";
    default:                             return "Could not join";
    }
}

/* ---- 1. Compact Room-Code Bar (Host Menu & Pause Menu only!) ---------------------------- */

static void room_bar_boxes(float x, float y, Box *panel, Box *copy_btn, Box *censor_box)
{
    *panel      = (Box){x, y, 250.f, 54.f};
    *copy_btn   = (Box){x + 178.f, y + 8.f, 62.f, 22.f};
    *censor_box = (Box){x + 10.f, y + 34.f, 160.f, 16.f};
}

void pal_online_room_bar_draw(float x, float y)
{
    if (pal_net_role() != 1) return;
    char code[COOPNET_ROOM_CODE_LEN + 1];
    if (!pal_net_get_room_code(code, sizeof code)) return;

    const bool censor = pal_net_censor_code();
    const bool copied = pal_monotonic_ms() < s_copied_until_ms;
    Box panel, copy_btn, censor_box;
    room_bar_boxes(x, y, &panel, &copy_btn, &censor_box);

    UiPanel p = {0};
    frame(&p, panel, kFill, kBorder);
    frame(&p, copy_btn, copied ? kBtnHi : kBtn, copied ? kAccent : kLine);
    checkbox(&p, censor_box.x, censor_box.y + 1.f, censor, censor);
    flush(&p);

    char label[32];
    snprintf(label, sizeof label, "Code: %s", censor ? "******" : code);
    text_center_y(label, (int)x + 10, (int)y + 19, 0.62f, false);
    button_label(copied ? "Copied!" : "Copy", copy_btn, 0.50f, false);
    text_center_y("Censor code", (int)censor_box.x + 20, (int)censor_box.y + 8, 0.48f, false);
}

bool pal_online_room_bar_click(float x, float y, float click_x, float click_y)
{
    if (pal_net_role() != 1) return false;
    char code[COOPNET_ROOM_CODE_LEN + 1];
    if (!pal_net_get_room_code(code, sizeof code)) return false;

    Box panel, copy_btn, censor_box;
    room_bar_boxes(x, y, &panel, &copy_btn, &censor_box);

    if (hit(copy_btn, click_x, click_y)) {
        if (pal_net_copy_to_clipboard(code))
            s_copied_until_ms = pal_monotonic_ms() + 2000;
        return true;
    }
    if (hit(censor_box, click_x, click_y)) {
        pal_net_set_censor_code(!pal_net_censor_code());
        return true;
    }
    return false;
}

/* ---- 2. Host Multiplayer + Lobby Created Modal (2-step) --------------------------------- */

static const Box kHostModal    = {52.f, 42.f, 536.f, 396.f};
static const Box kHostNameBox  = {186.f, 90.f, 380.f, 26.f};
static const Box kHostMaxDec   = {186.f, 124.f, 30.f, 26.f};
static const Box kHostMaxVal   = {220.f, 124.f, 46.f, 26.f};
static const Box kHostMaxInc   = {270.f, 124.f, 30.f, 26.f};
static const Box kHostPwBox    = {186.f, 158.f, 306.f, 26.f};
static const Box kHostPwShow   = {498.f, 158.f, 68.f, 26.f};
static const Box kHostModePub  = {186.f, 194.f, 128.f, 26.f};
static const Box kHostModePriv = {320.f, 194.f, 134.f, 26.f};
static const Box kHostModeLan  = {460.f, 194.f, 106.f, 26.f};
static const Box kHostInfoBox  = {72.f, 232.f, 496.f, 146.f};
static const Box kHostAcceptCb = {84.f, 350.f, 470.f, 20.f};
static const Box kHostCreate   = {72.f, 392.f, 174.f, 30.f};
static const Box kHostBack     = {468.f, 392.f, 100.f, 30.f};

static const Box kReadySummary    = {72.f, 86.f, 496.f, 140.f};
static const Box kReadyCodeBox    = {72.f, 234.f, 496.f, 102.f};
static const Box kReadyCopy       = {436.f, 248.f, 114.f, 28.f};
static const Box kReadyCensor     = {88.f, 286.f, 320.f, 18.f};
static const Box kReadyProfile    = {72.f, 346.f, 146.f, 28.f};
static const Box kReadyStart      = {72.f, 390.f, 150.f, 30.f};
static const Box kReadyEdit       = {232.f, 390.f, 150.f, 30.f};
static const Box kReadyCancel     = {468.f, 390.f, 100.f, 30.f};
static const Box kGuestDisconnect = {72.f, 390.f, 168.f, 30.f};

static void host_sync_draft_flags(void)
{
    s_host_draft.online_enabled = (s_host_mode != 2);
    s_host_draft.is_public = (s_host_mode == 0);
}

void pal_online_host_modal_open(void)
{
    SDL_LockSpinlock(&s_lock);
    s_host_open = true;
    s_host_editing_profile = false;
    s_host_step = (pal_net_role() == 1) ? HOST_STEP_READY : HOST_STEP_CONFIG;
    s_host_result = 0;
    s_host_result_online = false;
    s_host_accept_draft = pal_net_online_accepted();
    pal_net_get_lobby_settings(&s_host_draft);
    if (!s_host_draft.online_enabled) s_host_mode = 2;
    else s_host_mode = s_host_draft.is_public ? 0 : 1;
    s_host_show_pw = false;
    s_host_focus = 0;
    s_host_name_cur = (unsigned)strlen(s_host_draft.lobby_name);
    s_host_pw_cur = (unsigned)strlen(s_host_draft.password);
    s_host_escape_req = s_host_enter_req = s_host_tab_req = false;
    kick_menu_close();
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

void pal_online_host_modal_cancel(void)
{
    SDL_LockSpinlock(&s_lock);
    if (!s_host_open) {
        SDL_UnlockSpinlock(&s_lock);
        return;
    }
    const bool was_editing_profile = s_host_editing_profile;
    const bool tear_down = (s_host_step == HOST_STEP_READY || pal_net_role() == 1);
    s_host_editing_profile = false;
    s_host_open = false;
    s_host_result = -1;
    kick_menu_close();
    SDL_UnlockSpinlock(&s_lock);
    if (was_editing_profile)
        pal_nickname_cancel();
    if (tear_down)
        pal_lobby_on_frontend_menu();
    sync_text_hook();
}

bool pal_online_host_modal_active(void)
{
    return s_host_open;
}

int pal_online_host_modal_take_result(bool *out_online)
{
    int r = s_host_result;
    if (r != 0) {
        if (out_online) *out_online = s_host_result_online;
        s_host_result = 0;
    }
    return r;
}

static void host_commit_create(void)
{
    const bool is_online = (s_host_mode != 2);
    if (is_online && !pal_net_online_accepted() && !s_host_accept_draft)
        return;
    host_sync_draft_flags();
    if (is_online)
        pal_net_set_online_accepted(true);
    pal_net_apply_lobby_settings(&s_host_draft);
    if (pal_net_role() != 1) {
        pal_lobby_action(PAL_LOBBY_HOST, 0);
        pal_net_lobby_tick();
    }
    s_host_step = HOST_STEP_READY;
    s_host_focus = -1;
}

void pal_online_host_modal_tick(void)
{
    if (!s_host_open) return;
    pal_net_lobby_tick();
    if (s_host_editing_profile) {
        if (!pal_nickname_tick() || !pal_nickname_editing()) {
            s_host_editing_profile = false;
            sync_text_hook();
        }
        return;
    }
    SDL_LockSpinlock(&s_lock);
    bool esc = s_host_escape_req; s_host_escape_req = false;
    bool ent = s_host_enter_req;  s_host_enter_req = false;
    bool tab = s_host_tab_req;    s_host_tab_req = false;
    if (tab && s_host_step == HOST_STEP_CONFIG)
        s_host_focus = (s_host_focus == 0) ? 1 : 0;
    SDL_UnlockSpinlock(&s_lock);

    if (esc) {
        if (s_kick_open) {
            kick_menu_close();
            return;
        }
        pal_online_host_modal_cancel();
        return;
    }
    if (ent) {
        if (s_host_step == HOST_STEP_CONFIG) host_commit_create();
        else {
            s_host_result_online = (s_host_mode != 2);
            s_host_open = false;
            s_host_result = 1;
            sync_text_hook();
        }
    }
    sync_text_hook();
}

void pal_online_host_modal_draw(void)
{
    if (!s_host_open) return;
    if (s_host_editing_profile && pal_nickname_editing()) {
        pal_nickname_draw(PAL_PROFILE_X, PAL_PROFILE_Y, true);
        return;
    }

    const bool accepted_now = pal_net_online_accepted();
    const bool is_online = (s_host_mode != 2);
    const bool can_create = !is_online || accepted_now || s_host_accept_draft;
    char pw_disp[PASSWORD_MAX + 1];
    char code[COOPNET_ROOM_CODE_LEN + 1] = {0};
    char line[96];

    UiPanel p = {0};
    frame(&p, kHostModal, kFill, kBorder);
    solid(&p, (Box){kHostModal.x + 20.f, kHostModal.y + 38.f, kHostModal.w - 40.f, 1.f}, kLine);
    solid(&p, (Box){kHostModal.x + 20.f, kHostModal.y + 38.f, 52.f, 1.f}, kAccent);

    if (s_host_step == HOST_STEP_CONFIG) {
        mask_password(s_host_draft.password, s_host_show_pw, pw_disp, sizeof pw_disp);
        draw_field_with_caret(&p, kHostNameBox, s_host_draft.lobby_name, s_host_focus == 0, s_host_name_cur, 0.56f);
        frame(&p, kHostMaxDec, kBtn, kLine);
        frame(&p, kHostMaxVal, kField, kLine);
        frame(&p, kHostMaxInc, kBtn, kLine);
        draw_field_with_caret(&p, kHostPwBox, pw_disp, s_host_focus == 1, s_host_pw_cur, 0.56f);
        frame(&p, kHostPwShow, s_host_show_pw ? kBtnOn : kBtn, s_host_show_pw ? kAccent : kLine);
        frame(&p, kHostModePub,  s_host_mode == 0 ? kBtnOn : kBtn, s_host_mode == 0 ? kAccent : kLine);
        frame(&p, kHostModePriv, s_host_mode == 1 ? kBtnOn : kBtn, s_host_mode == 1 ? kAccent : kLine);
        frame(&p, kHostModeLan,  s_host_mode == 2 ? kBtnOn : kBtn, s_host_mode == 2 ? kAccent : kLine);
        frame(&p, kHostInfoBox, kSubFill, (is_online && !accepted_now) ? kWarn : kLine);
        if (is_online && !accepted_now)
            checkbox(&p, kHostAcceptCb.x, kHostAcceptCb.y + 3.f, s_host_accept_draft, s_host_accept_draft);
        frame(&p, kHostCreate, can_create ? kBtnHi : kBtn, can_create ? kAccent : kLine);
        frame(&p, kHostBack, kBtn, kLine);
        flush(&p);

        text_center_y("Host Multiplayer", (int)kHostModal.x + 20, (int)kHostModal.y + 22, 0.80f, false);
        text_center_y("Lobby Name", (int)kHostModal.x + 20, (int)(kHostNameBox.y + 13.f), 0.54f, false);
        truncate_to_width(s_host_draft.lobby_name, line, sizeof line, kHostNameBox.w - 16.f, 0.56f);
        text_center_y(line[0] ? line : "(default)", (int)kHostNameBox.x + 8, (int)(kHostNameBox.y + 13.f), 0.56f, !line[0]);

        text_center_y("Max Players", (int)kHostModal.x + 20, (int)(kHostMaxVal.y + 13.f), 0.54f, false);
        button_label("<", kHostMaxDec, 0.58f, s_host_draft.max_players <= 2);
        snprintf(line, sizeof line, "%u", (unsigned)s_host_draft.max_players);
        button_label(line, kHostMaxVal, 0.62f, false);
        button_label(">", kHostMaxInc, 0.58f, s_host_draft.max_players >= 8);

        text_center_y("Password", (int)kHostModal.x + 20, (int)(kHostPwBox.y + 13.f), 0.54f, false);
        truncate_to_width(pw_disp, line, sizeof line, kHostPwBox.w - 16.f, 0.56f);
        text_center_y(line[0] ? line : "(optional)", (int)kHostPwBox.x + 8, (int)(kHostPwBox.y + 13.f), 0.56f, !line[0]);
        button_label(s_host_show_pw ? "Hide" : "Show", kHostPwShow, 0.50f, false);

        text_center_y("Mode", (int)kHostModal.x + 20, (int)(kHostModePub.y + 13.f), 0.54f, false);
        button_label("Online: Public", kHostModePub, 0.48f, s_host_mode != 0);
        button_label("Online: Private", kHostModePriv, 0.48f, s_host_mode != 1);
        button_label("LAN Only", kHostModeLan, 0.48f, s_host_mode != 2);

        const float iw = kHostInfoBox.w - 24.f;
        const float ix = kHostInfoBox.x + 12.f;
        float iy = kHostInfoBox.y + 18.f;
        if (s_host_mode == 0) {
            iy = draw_wrapped_text("Public: listed in the online server browser. Friends can also join via 6-char room code.",
                                   ix, iy, iw, 14.f, 0.44f, false);
        } else if (s_host_mode == 1) {
            iy = draw_wrapped_text("Private (Unlisted): hidden from the server browser. Uses online sync/relay; friends join via room code.",
                                   ix, iy, iw, 14.f, 0.44f, false);
        } else {
            iy = draw_wrapped_text("LAN Only: local network only. No online rendezvous or relay server is used.",
                                   ix, iy, iw, 14.f, 0.44f, false);
        }
        if (is_online && !accepted_now) {
            iy += 6.f;
            draw_wrapped_text("Online Co-op uses a community rendezvous/relay server and direct P2P; your IP may be visible to players in the same lobby. Only join lobbies you trust.",
                              ix, iy, iw, 13.f, 0.42f, false);
            text_center_y("I accept Online Co-op (saved)", (int)kHostAcceptCb.x + 22,
                          (int)(kHostAcceptCb.y + 10.f), 0.50f, false);
        } else if (is_online) {
            iy += 8.f;
            draw_wrapped_text("Online Co-op enabled (can be disabled anytime in Server Browser or Edit Profile).",
                              ix, iy, iw, 14.f, 0.43f, true);
        }

        const bool editing_live = (pal_net_role() == 1);
        button_label(editing_live ? "Save & Return" : "Create Lobby", kHostCreate, 0.54f, !can_create);
        button_label("Back", kHostBack, 0.54f, false);
        return;
    }

    /* HOST_STEP_READY ("Lobby Created") */
    const bool has_code = pal_net_get_room_code(code, sizeof code);
    const bool censor = pal_net_censor_code();
    const bool copied = pal_monotonic_ms() < s_copied_until_ms;
    const bool has_profile = pal_nickname_available();
    const unsigned local_col = pal_net_local_color();
    PalLobbyPlayer players[8];
    const unsigned pcount = collect_lobby_players(players);

    frame(&p, kReadySummary, kSubFill, kLine);
    solid(&p, (Box){84.f, 134.f, 472.f, 1.f}, kLine);
    draw_player_grid_rects(&p, 162.f, players, pcount);
    if (is_online) {
        frame(&p, kReadyCodeBox, kSubFill, has_code ? kAccent : kLine);
        if (has_code) {
            frame(&p, kReadyCopy, copied ? kBtnHi : kBtn, copied ? kAccent : kLine);
            checkbox(&p, kReadyCensor.x, kReadyCensor.y + 2.f, censor, censor);
        }
    }
    if (has_profile) {
        frame(&p, kReadyProfile, kBtn, kLine);
        draw_coat_swatch(&p, kReadyProfile.x + kReadyProfile.w + 14.f, kReadyProfile.y + 7.f, 14.f, local_col);
    }
    frame(&p, kReadyStart, kBtnHi, kAccent);
    frame(&p, kReadyEdit, kBtn, kLine);
    frame(&p, kReadyCancel, kBtn, kLine);
    flush(&p);

    text_center_y("Lobby Created", (int)kHostModal.x + 20, (int)kHostModal.y + 22, 0.80f, false);
    const char *mode_txt = (s_host_mode == 0) ? "Online: Public (listed)"
                         : (s_host_mode == 1) ? "Online: Private (code only)"
                         : "LAN Only";
    snprintf(line, sizeof line, "Name: %s", s_host_draft.lobby_name);
    truncate_to_width(line, line, sizeof line, kReadySummary.w - 24.f, 0.52f);
    text_center_y(line, (int)kReadySummary.x + 12, 101, 0.52f, false);
    snprintf(line, sizeof line, "Mode: %s", mode_txt);
    truncate_to_width(line, line, sizeof line, 300.f, 0.48f);
    text_center_y(line, (int)kReadySummary.x + 12, 121, 0.48f, false);
    snprintf(line, sizeof line, "Password: %s", s_host_draft.password[0] ? "Protected" : "None");
    text_right(line, 556, 121, 0.48f, false);

    snprintf(line, sizeof line, "Players (%u / %u):",
             pcount, (unsigned)s_host_draft.max_players);
    text_center_y(line, 84, 145, 0.46f, false);
    if (pcount > 1)
        text_right("Right-click player to kick", 556, 145, 0.42f, true);
    draw_player_grid_text(162.f, players, pcount);

    if (is_online) {
        if (has_code) {
            snprintf(line, sizeof line, "Room Code: %s", censor ? "******" : code);
            text_center_y(line, (int)kReadyCodeBox.x + 14, (int)kReadyCodeBox.y + 28, 0.72f, false);
            button_label(copied ? "Copied!" : "Copy Code", kReadyCopy, 0.50f, false);
            text_center_y("Censor code (for streams/videos)", (int)kReadyCensor.x + 22,
                          (int)kReadyCensor.y + 9, 0.48f, false);
            draw_wrapped_text(s_host_mode == 0
                                  ? "Visible in Server Browser. Friends can also join using this code."
                                  : "Hidden from Server Browser. Share this code with friends to join.",
                              kReadyCodeBox.x + 14.f, kReadyCodeBox.y + 82.f,
                              kReadyCodeBox.w - 28.f, 13.f, 0.44f, true);
        } else {
            text_center_y("Generating room code...", (int)kReadyCodeBox.x + 14,
                          (int)kReadyCodeBox.y + 42, 0.60f, true);
        }
    } else {
        draw_wrapped_text("Hosting on local network (LAN). Players on your network can join from Server Browser or by IP.",
                          kHostModal.x + 24.f, 268.f, kHostModal.w - 48.f, 16.f, 0.48f, true);
    }

    if (has_profile) {
        button_label("Edit Profile", kReadyProfile, 0.52f, false);
        char local_nick[25] = {0};
        pal_net_local_name(local_nick, sizeof local_nick);
        const char *coat_name = (local_col <= PAL_CAT_COLORS) ? kCoatNames[local_col] : "Original";
        snprintf(line, sizeof line, "%s - %s", local_nick[0] ? local_nick : "Host", coat_name);
        truncate_to_width(line, line, sizeof line, 300.f, 0.48f);
        text_center_y(line, (int)(kReadyProfile.x + kReadyProfile.w + 34.f),
                      (int)(kReadyProfile.y + 14.f), 0.48f, true);
    }

    button_label("Start Game", kReadyStart, 0.56f, false);
    button_label("Edit Settings", kReadyEdit, 0.54f, false);
    button_label("Cancel", kReadyCancel, 0.54f, false);
    kick_menu_validate(players, pcount);
    kick_menu_draw();
}

bool pal_online_host_modal_click(float x, float y)
{
    if (!s_host_open) return false;
    if (s_host_editing_profile && pal_nickname_editing()) {
        pal_nickname_action_click(x - (float)PAL_PROFILE_X, y - (float)PAL_PROFILE_Y);
        return true;
    }
    if (s_host_step == HOST_STEP_CONFIG) {
        if (hit(kHostNameBox, x, y)) {
            s_host_focus = 0;
            s_host_name_cur = (unsigned)strlen(s_host_draft.lobby_name);
        } else if (hit(kHostPwBox, x, y)) {
            s_host_focus = 1;
            s_host_pw_cur = (unsigned)strlen(s_host_draft.password);
        } else if (hit(kHostPwShow, x, y)) {
            s_host_show_pw = !s_host_show_pw;
        } else if (hit(kHostMaxDec, x, y)) {
            if (s_host_draft.max_players > 2) --s_host_draft.max_players;
        } else if (hit(kHostMaxInc, x, y)) {
            if (s_host_draft.max_players < 8) ++s_host_draft.max_players;
        } else if (hit(kHostModePub, x, y)) {
            s_host_mode = 0; host_sync_draft_flags();
        } else if (hit(kHostModePriv, x, y)) {
            s_host_mode = 1; host_sync_draft_flags();
        } else if (hit(kHostModeLan, x, y)) {
            s_host_mode = 2; host_sync_draft_flags();
        } else if (s_host_mode != 2 && !pal_net_online_accepted() && hit(kHostAcceptCb, x, y)) {
            s_host_accept_draft = !s_host_accept_draft;
        } else if (hit(kHostCreate, x, y)) {
            host_commit_create();
        } else if (hit(kHostBack, x, y)) {
            if (pal_net_role() == 1) {
                s_host_step = HOST_STEP_READY;
                s_host_focus = -1;
            } else {
                pal_online_host_modal_cancel();
            }
        }
        return true;
    }

    /* HOST_STEP_READY */
    if (kick_menu_handle_left_click(x, y))
        return true;
    char code[COOPNET_ROOM_CODE_LEN + 1];
    if (s_host_mode != 2 && pal_net_get_room_code(code, sizeof code)) {
        if (hit(kReadyCopy, x, y)) {
            if (pal_net_copy_to_clipboard(code))
                s_copied_until_ms = pal_monotonic_ms() + 2000;
            return true;
        }
        if (hit(kReadyCensor, x, y)) {
            pal_net_set_censor_code(!pal_net_censor_code());
            return true;
        }
    }
    if (pal_nickname_available() && hit(kReadyProfile, x, y)) {
        kick_menu_close();
        s_host_editing_profile = true;
        sync_text_hook();
        pal_nickname_begin();
        if (!pal_nickname_editing()) {
            s_host_editing_profile = false;
            sync_text_hook();
        }
        return true;
    }
    if (hit(kReadyStart, x, y)) {
        s_host_result_online = (s_host_mode != 2);
        s_host_open = false;
        s_host_result = 1;
        sync_text_hook();
        return true;
    }
    if (hit(kReadyEdit, x, y)) {
        kick_menu_close();
        s_host_step = HOST_STEP_CONFIG;
        s_host_focus = 0;
        s_host_name_cur = (unsigned)strlen(s_host_draft.lobby_name);
        s_host_pw_cur = (unsigned)strlen(s_host_draft.password);
        return true;
    }
    if (hit(kReadyCancel, x, y)) {
        pal_online_host_modal_cancel();
        return true;
    }
    return true;
}

bool pal_online_host_modal_right_click(float x, float y)
{
    if (!s_host_open || s_host_editing_profile || s_host_step != HOST_STEP_READY)
        return false;
    return kick_menu_handle_right_click(162.f, x, y);
}

/* ---- 2b. Guest Connected / Waiting Lobby Modal ----------------------------------------- */

void pal_online_guest_lobby_open(void)
{
    SDL_LockSpinlock(&s_lock);
    s_guest_open = true;
    s_guest_editing_profile = false;
    s_guest_escape_req = false;
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

void pal_online_guest_lobby_close(void)
{
    SDL_LockSpinlock(&s_lock);
    const bool was_editing = s_guest_editing_profile;
    s_guest_editing_profile = false;
    s_guest_open = false;
    s_guest_escape_req = false;
    SDL_UnlockSpinlock(&s_lock);
    if (was_editing)
        pal_nickname_cancel();
    sync_text_hook();
}

bool pal_online_guest_lobby_active(void)
{
    return s_guest_open;
}

bool pal_online_guest_lobby_tick(void)
{
    if (!s_guest_open) return false;
    pal_net_lobby_tick();
    (void)pal_lobby_available();
    if (pal_net_role() != 2 || !pal_lobby_has_session()) {
        pal_online_guest_lobby_close();
        return false;
    }
    if (s_guest_editing_profile) {
        if (!pal_nickname_tick() || !pal_nickname_editing()) {
            s_guest_editing_profile = false;
            sync_text_hook();
        }
        return true;
    }
    SDL_LockSpinlock(&s_lock);
    bool esc = s_guest_escape_req;
    s_guest_escape_req = false;
    SDL_UnlockSpinlock(&s_lock);
    if (esc) {
        pal_online_guest_lobby_close();
        pal_lobby_on_frontend_menu();
        return false;
    }
    sync_text_hook();
    return true;
}

void pal_online_guest_lobby_draw(void)
{
    if (!s_guest_open) return;
    if (s_guest_editing_profile && pal_nickname_editing()) {
        pal_nickname_draw(PAL_PROFILE_X, PAL_PROFILE_Y, true);
        return;
    }

    char code[COOPNET_ROOM_CODE_LEN + 1] = {0};
    char room_name[64] = {0};
    char line[96];
    const bool has_code = pal_net_get_room_code(code, sizeof code);
    const bool censor = pal_net_censor_code();
    const bool copied = pal_monotonic_ms() < s_copied_until_ms;
    const bool has_profile = pal_nickname_available();
    const unsigned local_col = pal_net_local_color();
    const int seat = pal_net_seat();
    PalLobbyPlayer players[8];
    const unsigned pcount = collect_lobby_players(players);

    if (!pal_net_get_connected_lobby_name(room_name, sizeof room_name))
        snprintf(room_name, sizeof room_name, "Multiplayer Lobby");

    UiPanel p = {0};
    frame(&p, kHostModal, kFill, kBorder);
    solid(&p, (Box){kHostModal.x + 20.f, kHostModal.y + 38.f, kHostModal.w - 40.f, 1.f}, kLine);
    solid(&p, (Box){kHostModal.x + 20.f, kHostModal.y + 38.f, 52.f, 1.f}, kAccent);
    frame(&p, kReadySummary, kSubFill, kLine);
    solid(&p, (Box){84.f, 134.f, 472.f, 1.f}, kLine);
    draw_player_grid_rects(&p, 162.f, players, pcount);
    frame(&p, kReadyCodeBox, kSubFill, has_code ? kAccent : kLine);
    if (has_code) {
        frame(&p, kReadyCopy, copied ? kBtnHi : kBtn, copied ? kAccent : kLine);
        checkbox(&p, kReadyCensor.x, kReadyCensor.y + 2.f, censor, censor);
    }
    if (has_profile) {
        frame(&p, kReadyProfile, kBtn, kLine);
        draw_coat_swatch(&p, kReadyProfile.x + kReadyProfile.w + 14.f, kReadyProfile.y + 7.f, 14.f, local_col);
    }
    frame(&p, kGuestDisconnect, kBtn, kWarn);
    flush(&p);

    text_center_y("Connected Lobby", (int)kHostModal.x + 20, (int)kHostModal.y + 22, 0.80f, false);
    snprintf(line, sizeof line, "Name: %s", room_name);
    truncate_to_width(line, line, sizeof line, 360.f, 0.52f);
    text_center_y(line, (int)kReadySummary.x + 12, 101, 0.52f, false);
    snprintf(line, sizeof line, "Seat: P%d", seat > 0 ? seat : 2);
    text_right(line, 556, 101, 0.50f, false);

    snprintf(line, sizeof line, "Mode: %s", has_code ? "Online Room" : "LAN / Direct IP");
    truncate_to_width(line, line, sizeof line, 300.f, 0.48f);
    text_center_y(line, (int)kReadySummary.x + 12, 121, 0.48f, false);
    text_right("Waiting for host", 556, 121, 0.46f, true);

    snprintf(line, sizeof line, "Players (%u):", pcount);
    text_center_y(line, 84, 145, 0.46f, false);
    draw_player_grid_text(162.f, players, pcount);

    if (has_code) {
        snprintf(line, sizeof line, "Room Code: %s", censor ? "******" : code);
        text_center_y(line, (int)kReadyCodeBox.x + 14, (int)kReadyCodeBox.y + 28, 0.72f, false);
        button_label(copied ? "Copied!" : "Copy Code", kReadyCopy, 0.50f, false);
        text_center_y("Censor code (for streams/videos)", (int)kReadyCensor.x + 22,
                      (int)kReadyCensor.y + 9, 0.48f, false);
        draw_wrapped_text("Waiting for the host to start the game...",
                          kReadyCodeBox.x + 14.f, kReadyCodeBox.y + 82.f,
                          kReadyCodeBox.w - 28.f, 13.f, 0.44f, true);
    } else {
        text_center_y("Connected via LAN / Direct IP", (int)kReadyCodeBox.x + 14,
                      (int)kReadyCodeBox.y + 34, 0.60f, false);
        draw_wrapped_text("Waiting for the host to start the game...",
                          kReadyCodeBox.x + 14.f, kReadyCodeBox.y + 68.f,
                          kReadyCodeBox.w - 28.f, 14.f, 0.46f, true);
    }

    if (has_profile) {
        button_label("Edit Profile", kReadyProfile, 0.52f, false);
        char local_nick[25] = {0};
        pal_net_local_name(local_nick, sizeof local_nick);
        const char *coat_name = (local_col <= PAL_CAT_COLORS) ? kCoatNames[local_col] : "Original";
        snprintf(line, sizeof line, "%s - %s", local_nick[0] ? local_nick : "Player", coat_name);
        truncate_to_width(line, line, sizeof line, 300.f, 0.48f);
        text_center_y(line, (int)(kReadyProfile.x + kReadyProfile.w + 34.f),
                      (int)(kReadyProfile.y + 14.f), 0.48f, true);
    }

    button_label("Disconnect", kGuestDisconnect, 0.54f, false);
}

bool pal_online_guest_lobby_click(float x, float y)
{
    if (!s_guest_open) return false;
    if (s_guest_editing_profile && pal_nickname_editing()) {
        pal_nickname_action_click(x - (float)PAL_PROFILE_X, y - (float)PAL_PROFILE_Y);
        return true;
    }
    char code[COOPNET_ROOM_CODE_LEN + 1];
    if (pal_net_get_room_code(code, sizeof code)) {
        if (hit(kReadyCopy, x, y)) {
            if (pal_net_copy_to_clipboard(code))
                s_copied_until_ms = pal_monotonic_ms() + 2000;
            return true;
        }
        if (hit(kReadyCensor, x, y)) {
            pal_net_set_censor_code(!pal_net_censor_code());
            return true;
        }
    }
    if (pal_nickname_available() && hit(kReadyProfile, x, y)) {
        s_guest_editing_profile = true;
        sync_text_hook();
        pal_nickname_begin();
        if (!pal_nickname_editing()) {
            s_guest_editing_profile = false;
            sync_text_hook();
        }
        return true;
    }
    if (hit(kGuestDisconnect, x, y)) {
        pal_online_guest_lobby_close();
        pal_lobby_on_frontend_menu();
        return true;
    }
    return true;
}

/* ---- 3. In-Game Host Lobby Settings Modal (Pause Menu) ---------------------------------- */

static const Box kLsetModal      = {52.f, 42.f, 536.f, 396.f};
static const Box kLsetCodeBar    = {72.f, 84.f, 496.f, 44.f};
static const Box kLsetCopyBtn    = {438.f, 92.f, 118.f, 22.f};
static const Box kLsetCensor     = {84.f, 112.f, 210.f, 16.f};
static const Box kLsetNameBox    = {186.f, 136.f, 380.f, 24.f};
static const Box kLsetMaxDec     = {186.f, 168.f, 30.f, 24.f};
static const Box kLsetMaxVal     = {220.f, 168.f, 46.f, 24.f};
static const Box kLsetMaxInc     = {270.f, 168.f, 30.f, 24.f};
static const Box kLsetPwBox      = {186.f, 200.f, 306.f, 24.f};
static const Box kLsetPwShow     = {498.f, 200.f, 68.f, 24.f};
static const Box kLsetVisPub     = {186.f, 232.f, 166.f, 24.f};
static const Box kLsetVisPriv    = {362.f, 232.f, 204.f, 24.f};
static const Box kLsetPlayersBox = {72.f, 264.f, 496.f, 102.f};
static const Box kLsetApply      = {72.f, 394.f, 156.f, 30.f};
static const Box kLsetClose      = {468.f, 394.f, 100.f, 30.f};

void pal_online_lobby_settings_open(void)
{
    SDL_LockSpinlock(&s_lock);
    s_lset_open = true;
    pal_net_get_lobby_settings(&s_lset_draft);
    s_lset_show_pw = false;
    s_lset_focus = 0;
    s_lset_name_cur = (unsigned)strlen(s_lset_draft.lobby_name);
    s_lset_pw_cur = (unsigned)strlen(s_lset_draft.password);
    s_lset_saved_until_ms = 0;
    s_lset_escape_req = s_lset_enter_req = s_lset_tab_req = false;
    kick_menu_close();
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

void pal_online_lobby_settings_close(void)
{
    SDL_LockSpinlock(&s_lock);
    s_lset_open = false;
    kick_menu_close();
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

bool pal_online_lobby_settings_active(void)
{
    return s_lset_open;
}

bool pal_online_lobby_settings_tick(void)
{
    if (!s_lset_open) return false;
    SDL_LockSpinlock(&s_lock);
    bool esc = s_lset_escape_req; s_lset_escape_req = false;
    bool ent = s_lset_enter_req;  s_lset_enter_req = false;
    bool tab = s_lset_tab_req;    s_lset_tab_req = false;
    if (tab) s_lset_focus = (s_lset_focus == 0) ? 1 : 0;
    SDL_UnlockSpinlock(&s_lock);
    if (esc) {
        if (s_kick_open) {
            kick_menu_close();
            return true;
        }
        pal_online_lobby_settings_close();
        return false;
    }
    if (ent) {
        pal_net_apply_lobby_settings(&s_lset_draft);
        s_lset_saved_until_ms = pal_monotonic_ms() + 2000;
    }
    sync_text_hook();
    return true;
}

void pal_online_lobby_settings_draw(void)
{
    if (!s_lset_open) return;

    char code[COOPNET_ROOM_CODE_LEN + 1] = {0};
    const bool has_code = pal_net_get_room_code(code, sizeof code);
    const bool censor = pal_net_censor_code();
    const bool copied = pal_monotonic_ms() < s_copied_until_ms;
    const uint8_t active_p = pal_net_active_player_count();
    const uint8_t min_p = active_p > 2 ? active_p : 2;
    PalLobbyPlayer players[8];
    const unsigned pcount = collect_lobby_players(players);
    char pw_disp[PASSWORD_MAX + 1];
    char line[96];

    mask_password(s_lset_draft.password, s_lset_show_pw, pw_disp, sizeof pw_disp);

    UiPanel p = {0};
    frame(&p, kLsetModal, kFill, kBorder);
    solid(&p, (Box){kLsetModal.x + 20.f, kLsetModal.y + 38.f, kLsetModal.w - 40.f, 1.f}, kLine);
    solid(&p, (Box){kLsetModal.x + 20.f, kLsetModal.y + 38.f, 52.f, 1.f}, kAccent);
    frame(&p, kLsetCodeBar, kSubFill, has_code ? kAccent : kLine);
    if (has_code) {
        frame(&p, kLsetCopyBtn, copied ? kBtnHi : kBtn, copied ? kAccent : kLine);
        checkbox(&p, kLsetCensor.x, kLsetCensor.y + 1.f, censor, censor);
    }
    draw_field_with_caret(&p, kLsetNameBox, s_lset_draft.lobby_name, s_lset_focus == 0, s_lset_name_cur, 0.54f);
    frame(&p, kLsetMaxDec, kBtn, kLine);
    frame(&p, kLsetMaxVal, kField, kLine);
    frame(&p, kLsetMaxInc, kBtn, kLine);
    draw_field_with_caret(&p, kLsetPwBox, pw_disp, s_lset_focus == 1, s_lset_pw_cur, 0.54f);
    frame(&p, kLsetPwShow, s_lset_show_pw ? kBtnOn : kBtn, s_lset_show_pw ? kAccent : kLine);
    if (has_code || s_lset_draft.online_enabled) {
        frame(&p, kLsetVisPub,  s_lset_draft.is_public ? kBtnOn : kBtn, s_lset_draft.is_public ? kAccent : kLine);
        frame(&p, kLsetVisPriv, !s_lset_draft.is_public ? kBtnOn : kBtn, !s_lset_draft.is_public ? kAccent : kLine);
    }
    frame(&p, kLsetPlayersBox, kSubFill, kLine);
    solid(&p, (Box){84.f, 287.f, 472.f, 1.f}, kLine);
    draw_player_grid_rects(&p, 301.f, players, pcount);
    frame(&p, kLsetApply, kBtnHi, kAccent);
    frame(&p, kLsetClose, kBtn, kLine);
    flush(&p);

    text_center_y("Lobby Settings", (int)kLsetModal.x + 20, (int)kLsetModal.y + 22, 0.80f, false);
    if (has_code) {
        snprintf(line, sizeof line, "Room Code: %s  (%s)",
                 censor ? "******" : code, s_lset_draft.is_public ? "Public" : "Private");
        text_center_y(line, (int)kLsetCodeBar.x + 12, (int)kLsetCodeBar.y + 15, 0.54f, false);
        button_label(copied ? "Copied!" : "Copy Code", kLsetCopyBtn, 0.46f, false);
        text_center_y("Censor code", (int)kLsetCensor.x + 20, (int)kLsetCensor.y + 7, 0.44f, false);
    } else {
        text_center_y("Mode: LAN Only (no online room code)",
                      (int)kLsetCodeBar.x + 12, (int)kLsetCodeBar.y + 22, 0.52f, true);
    }

    text_center_y("Lobby Name", (int)kLsetModal.x + 20, (int)(kLsetNameBox.y + 12.f), 0.52f, false);
    truncate_to_width(s_lset_draft.lobby_name, line, sizeof line, kLsetNameBox.w - 16.f, 0.54f);
    text_center_y(line, (int)kLsetNameBox.x + 8, (int)(kLsetNameBox.y + 12.f), 0.54f, false);

    text_center_y("Max Players", (int)kLsetModal.x + 20, (int)(kLsetMaxVal.y + 12.f), 0.52f, false);
    button_label("<", kLsetMaxDec, 0.56f, s_lset_draft.max_players <= min_p);
    snprintf(line, sizeof line, "%u", (unsigned)s_lset_draft.max_players);
    button_label(line, kLsetMaxVal, 0.60f, false);
    button_label(">", kLsetMaxInc, 0.56f, s_lset_draft.max_players >= 8);
    snprintf(line, sizeof line, "(%u connected)", (unsigned)active_p);
    text_center_y(line, (int)(kLsetMaxInc.x + kLsetMaxInc.w + 14.f), (int)(kLsetMaxVal.y + 12.f), 0.46f, true);

    text_center_y("Password", (int)kLsetModal.x + 20, (int)(kLsetPwBox.y + 12.f), 0.52f, false);
    truncate_to_width(pw_disp, line, sizeof line, kLsetPwBox.w - 16.f, 0.54f);
    text_center_y(line[0] ? line : "(none)", (int)kLsetPwBox.x + 8, (int)(kLsetPwBox.y + 12.f), 0.54f, !line[0]);
    button_label(s_lset_show_pw ? "Hide" : "Show", kLsetPwShow, 0.48f, false);

    if (has_code || s_lset_draft.online_enabled) {
        text_center_y("Visibility", (int)kLsetModal.x + 20, (int)(kLsetVisPub.y + 12.f), 0.52f, false);
        button_label("Public (Listed)", kLsetVisPub, 0.46f, !s_lset_draft.is_public);
        button_label("Private (Code Only)", kLsetVisPriv, 0.46f, s_lset_draft.is_public);
    }

    snprintf(line, sizeof line, "Players (%u / %u):", pcount, (unsigned)s_lset_draft.max_players);
    text_center_y(line, 84, 276, 0.46f, false);
    if (pcount > 1)
        text_right("Right-click player to kick", 556, 276, 0.42f, true);
    draw_player_grid_text(301.f, players, pcount);

    if (pal_monotonic_ms() < s_lset_saved_until_ms)
        text_center_y("Settings updated!", (int)kLsetModal.x + 20, 378, 0.48f, false);
    else
        text_center_y("Changes apply immediately to new players and the online server list.",
                      (int)kLsetModal.x + 20, 378, 0.42f, true);

    button_label("Apply", kLsetApply, 0.56f, false);
    button_label("Close", kLsetClose, 0.56f, false);
    kick_menu_validate(players, pcount);
    kick_menu_draw();
}

bool pal_online_lobby_settings_click(float x, float y)
{
    if (!s_lset_open) return false;
    if (kick_menu_handle_left_click(x, y))
        return true;
    char code[COOPNET_ROOM_CODE_LEN + 1];
    if (pal_net_get_room_code(code, sizeof code)) {
        if (hit(kLsetCopyBtn, x, y)) {
            if (pal_net_copy_to_clipboard(code))
                s_copied_until_ms = pal_monotonic_ms() + 2000;
            return true;
        }
        if (hit(kLsetCensor, x, y)) {
            pal_net_set_censor_code(!pal_net_censor_code());
            return true;
        }
    }
    const uint8_t active_p = pal_net_active_player_count();
    const uint8_t min_p = active_p > 2 ? active_p : 2;
    if (hit(kLsetNameBox, x, y)) {
        s_lset_focus = 0;
        s_lset_name_cur = (unsigned)strlen(s_lset_draft.lobby_name);
    } else if (hit(kLsetPwBox, x, y)) {
        s_lset_focus = 1;
        s_lset_pw_cur = (unsigned)strlen(s_lset_draft.password);
    } else if (hit(kLsetPwShow, x, y)) {
        s_lset_show_pw = !s_lset_show_pw;
    } else if (hit(kLsetMaxDec, x, y)) {
        if (s_lset_draft.max_players > min_p) --s_lset_draft.max_players;
    } else if (hit(kLsetMaxInc, x, y)) {
        if (s_lset_draft.max_players < 8) ++s_lset_draft.max_players;
    } else if (hit(kLsetVisPub, x, y)) {
        s_lset_draft.is_public = true;
    } else if (hit(kLsetVisPriv, x, y)) {
        s_lset_draft.is_public = false;
    } else if (hit(kLsetApply, x, y)) {
        pal_net_apply_lobby_settings(&s_lset_draft);
        s_lset_saved_until_ms = pal_monotonic_ms() + 2000;
    } else if (hit(kLsetClose, x, y)) {
        pal_online_lobby_settings_close();
    }
    return true;
}

bool pal_online_lobby_settings_right_click(float x, float y)
{
    if (!s_lset_open) return false;
    return kick_menu_handle_right_click(301.f, x, y);
}

/* ---- 4. Shared Password Prompt Modal ---------------------------------------------------- */

static const Box kPwModal  = {130.f, 148.f, 380.f, 174.f};
static const Box kPwField  = {150.f, 222.f, 274.f, 26.f};
static const Box kPwShow   = {430.f, 222.f, 60.f, 26.f};
static const Box kPwJoin   = {150.f, 278.f, 120.f, 28.f};
static const Box kPwCancel = {370.f, 278.f, 120.f, 28.f};

void pal_online_pw_prompt_open_browser(unsigned raw_index, const char *label)
{
    SDL_LockSpinlock(&s_lock);
    s_pw_open = true;
    s_pw_is_direct = false;
    s_pw_raw_index = raw_index;
    s_pw_target[0] = '\0';
    snprintf(s_pw_label, sizeof s_pw_label, "%s", label ? label : "Password Protected Lobby");
    s_pw_text[0] = '\0';
    s_pw_cur = 0;
    s_pw_show = false;
    s_pw_err[0] = '\0';
    s_pw_result = 0;
    s_pw_submit_req = s_pw_escape_req = false;
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

void pal_online_pw_prompt_open_direct(const char *target, const char *label)
{
    SDL_LockSpinlock(&s_lock);
    s_pw_open = true;
    s_pw_is_direct = true;
    s_pw_raw_index = 0;
    snprintf(s_pw_target, sizeof s_pw_target, "%s", target ? target : "");
    snprintf(s_pw_label, sizeof s_pw_label, "%s", label ? label : "Password Protected Lobby");
    s_pw_text[0] = '\0';
    s_pw_cur = 0;
    s_pw_show = false;
    s_pw_err[0] = '\0';
    s_pw_result = 0;
    s_pw_submit_req = s_pw_escape_req = false;
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

void pal_online_pw_prompt_close(void)
{
    SDL_LockSpinlock(&s_lock);
    s_pw_open = false;
    s_pw_result = -1;
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

bool pal_online_pw_prompt_active(void)
{
    return s_pw_open;
}

static void pw_submit(void)
{
    bool ok = false;
    if (s_pw_is_direct)
        ok = pal_net_connect_direct(s_pw_target, s_pw_text);
    else
        ok = pal_net_browser_join(s_pw_raw_index, s_pw_text);
    if (ok) {
        s_pw_open = false;
        s_pw_result = 1;
        s_browser_open = false;
        sync_text_hook();
    } else {
        snprintf(s_pw_err, sizeof s_pw_err, "%s", join_err_text(pal_net_last_join_error()));
    }
}

int pal_online_pw_prompt_tick(void)
{
    if (!s_pw_open) {
        int r = s_pw_result;
        s_pw_result = 0;
        return r;
    }
    SDL_LockSpinlock(&s_lock);
    bool esc = s_pw_escape_req; s_pw_escape_req = false;
    bool sub = s_pw_submit_req; s_pw_submit_req = false;
    SDL_UnlockSpinlock(&s_lock);
    if (esc) {
        pal_online_pw_prompt_close();
        int r = s_pw_result; s_pw_result = 0; return r;
    }
    if (sub) {
        pw_submit();
        if (!s_pw_open) { int r = s_pw_result; s_pw_result = 0; return r; }
    }
    sync_text_hook();
    return 0;
}

void pal_online_pw_prompt_draw(void)
{
    if (!s_pw_open) return;
    char disp[PASSWORD_MAX + 1], lbl[80];
    mask_password(s_pw_text, s_pw_show, disp, sizeof disp);

    UiPanel p = {0};
    frame(&p, kPwModal, kFill, kAccent);
    solid(&p, (Box){kPwModal.x + 18.f, kPwModal.y + 36.f, kPwModal.w - 36.f, 1.f}, kLine);
    draw_field_with_caret(&p, kPwField, disp, true, s_pw_cur, 0.56f);
    frame(&p, kPwShow, s_pw_show ? kBtnOn : kBtn, s_pw_show ? kAccent : kLine);
    frame(&p, kPwJoin, kBtnHi, kAccent);
    frame(&p, kPwCancel, kBtn, kLine);
    flush(&p);

    text_center_y("Enter Lobby Password", (int)kPwModal.x + 18, (int)kPwModal.y + 20, 0.68f, false);
    truncate_to_width(s_pw_label, lbl, sizeof lbl, kPwModal.w - 36.f, 0.50f);
    text_center_y(lbl, (int)kPwModal.x + 18, (int)kPwModal.y + 54, 0.50f, true);
    truncate_to_width(disp, lbl, sizeof lbl, kPwField.w - 16.f, 0.56f);
    text_center_y(lbl[0] ? lbl : "(password)", (int)kPwField.x + 8, (int)(kPwField.y + 13.f), 0.56f, !lbl[0]);
    button_label(s_pw_show ? "Hide" : "Show", kPwShow, 0.48f, false);
    if (s_pw_err[0])
        text_center_y(s_pw_err, (int)kPwModal.x + 18, 260, 0.48f, false);
    button_label("Join", kPwJoin, 0.54f, false);
    button_label("Cancel", kPwCancel, 0.54f, false);
}

bool pal_online_pw_prompt_click(float x, float y)
{
    if (!s_pw_open) return false;
    if (hit(kPwShow, x, y)) { s_pw_show = !s_pw_show; return true; }
    if (hit(kPwJoin, x, y)) { pw_submit(); return true; }
    if (hit(kPwCancel, x, y)) { pal_online_pw_prompt_close(); return true; }
    return true;
}

/* ---- 5. Overhauled Server Browser Modal ------------------------------------------------- */

static const Box kBrModal      = {42.f, 30.f, 556.f, 418.f};
static const Box kBrRefreshOn  = {374.f, 40.f, 88.f, 24.f};
static const Box kBrRefreshOff = {494.f, 40.f, 88.f, 24.f};
static const Box kBrDisable    = {468.f, 40.f, 114.f, 24.f};
static const Box kBrSearch     = {58.f, 78.f, 274.f, 26.f};
static const Box kBrFilter     = {338.f, 78.f, 118.f, 26.f};
static const Box kBrSort       = {462.f, 78.f, 120.f, 26.f};
static const Box kBrOptBox     = {58.f, 112.f, 524.f, 92.f};
static const Box kBrOptBtn     = {196.f, 174.f, 248.f, 24.f};
static const Box kBrPrev       = {392.f, 376.f, 64.f, 22.f};
static const Box kBrNext       = {518.f, 376.f, 64.f, 22.f};
static const Box kBrConnect    = {58.f, 412.f, 146.f, 30.f};
static const Box kBrBack       = {482.f, 412.f, 100.f, 30.f};

typedef struct {
    unsigned raw_index;
    PalBrowserEntry entry;
} BrowserItem;

static bool ci_contains(const char *hay, const char *needle)
{
    if (!needle || !needle[0]) return true;
    if (!hay) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == nlen) return true;
    }
    return false;
}

static int cmp_browser_item(const void *a, const void *b)
{
    const BrowserItem *ia = (const BrowserItem *)a;
    const BrowserItem *ib = (const BrowserItem *)b;
    if (s_browser_sort == 0) {
        if (ia->entry.players != ib->entry.players)
            return (int)ib->entry.players - (int)ia->entry.players;
    } else if (s_browser_sort == 2) {
        if (ia->entry.is_online != ib->entry.is_online)
            return ia->entry.is_online ? 1 : -1;
    }
    return strcmp(ia->entry.name, ib->entry.name);
}

static unsigned build_browser_items(BrowserItem out[BROWSER_MAX_ROWS])
{
    unsigned total = pal_net_browser_count();
    unsigned n = 0;
    for (unsigned i = 0; i < total && n < BROWSER_MAX_ROWS; ++i) {
        PalBrowserEntry e;
        if (!pal_net_browser_get(i, &e)) continue;
        if (s_browser_filter == 1 && !e.is_online) continue;
        if (s_browser_filter == 2 && e.is_online) continue;
        if (s_browser_filter == 3 && (e.has_password || e.players >= e.capacity)) continue;
        if (s_browser_search[0]) {
            if (!ci_contains(e.name, s_browser_search) &&
                !ci_contains(e.room_code, s_browser_search) &&
                !ci_contains(e.description, s_browser_search))
                continue;
        }
        out[n].raw_index = i;
        out[n].entry = e;
        ++n;
    }
    if (n > 1) qsort(out, n, sizeof out[0], cmp_browser_item);
    return n;
}

static void browser_row_layout(bool show_optin, float *list_y, unsigned *per_page)
{
    if (show_optin) {
        *list_y = 212.f;
        *per_page = 5u;
    } else {
        *list_y = 114.f;
        *per_page = 8u;
    }
}

static int browser_find_selected(const BrowserItem items[], unsigned count)
{
    if (!s_browser_sel_valid) return -1;
    for (unsigned i = 0; i < count; ++i)
        if (items[i].raw_index == s_browser_sel_raw)
            return (int)i;
    return -1;
}

static void browser_join_item(const BrowserItem *it)
{
    if (!it) return;
    if (it->entry.has_password) {
        pal_online_pw_prompt_open_browser(it->raw_index, it->entry.name);
    } else if (pal_net_browser_join(it->raw_index, NULL)) {
        pal_online_browser_close();
    } else {
        int err = pal_net_last_join_error();
        if (err == PAL_JOIN_ERR_PASSWORD_REQUIRED) {
            pal_online_pw_prompt_open_browser(it->raw_index, it->entry.name);
        } else {
            snprintf(s_browser_err, sizeof s_browser_err, "%s", join_err_text(err));
            s_browser_err_until_ms = pal_monotonic_ms() + 3000;
        }
    }
}

void pal_online_browser_open(void)
{
    SDL_LockSpinlock(&s_lock);
    s_browser_open = true;
    s_browser_search_focus = false;
    s_browser_page = 0;
    s_browser_sel_valid = false;
    s_browser_last_click_ms = 0;
    s_browser_err[0] = '\0';
    s_browser_refresh_until_ms = 0;
    s_browser_escape_req = s_browser_enter_req = false;
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
    pal_net_browser_refresh();
}

void pal_online_browser_close(void)
{
    SDL_LockSpinlock(&s_lock);
    s_browser_open = false;
    s_browser_refresh_until_ms = 0;
    SDL_UnlockSpinlock(&s_lock);
    sync_text_hook();
}

bool pal_online_browser_active(void)
{
    return s_browser_open;
}

bool pal_online_browser_tick(void)
{
    if (!s_browser_open) return false;
    if (s_pw_open) {
        (void)pal_online_pw_prompt_tick();
        return s_browser_open;
    }
    SDL_LockSpinlock(&s_lock);
    bool esc = s_browser_escape_req; s_browser_escape_req = false;
    bool ent = s_browser_enter_req;  s_browser_enter_req = false;
    SDL_UnlockSpinlock(&s_lock);
    if (esc) {
        pal_online_browser_close();
        return false;
    }
    if (ent) {
        BrowserItem items[BROWSER_MAX_ROWS];
        unsigned count = build_browser_items(items);
        int sel_idx = browser_find_selected(items, count);
        if (sel_idx >= 0) {
            browser_join_item(&items[sel_idx]);
            return s_browser_open;
        }
    }
    sync_text_hook();
    return true;
}

void pal_online_browser_draw(void)
{
    if (!s_browser_open) return;

    const bool accepted = pal_net_online_accepted();
    const bool show_optin = !accepted;
    float list_y = 0.f;
    unsigned per_page = 0;
    browser_row_layout(show_optin, &list_y, &per_page);

    BrowserItem items[BROWSER_MAX_ROWS];
    unsigned count = build_browser_items(items);
    int sel_idx = browser_find_selected(items, count);
    if (sel_idx < 0) s_browser_sel_valid = false;
    unsigned pages = (count + per_page - 1u) / per_page;
    if (pages == 0) pages = 1;
    if (s_browser_page >= pages) s_browser_page = pages - 1u;
    unsigned start = s_browser_page * per_page;

    const Box refresh_box = accepted ? kBrRefreshOn : kBrRefreshOff;
    const bool busy = pal_net_browser_busy();
    const bool refreshed = pal_monotonic_ms() < s_browser_refresh_until_ms;
    const char *filter_lbl = s_browser_filter == 0 ? "Filter: All"
                           : s_browser_filter == 1 ? "Filter: Online"
                           : s_browser_filter == 2 ? "Filter: LAN"
                           : "Filter: Open";
    const char *sort_lbl = s_browser_sort == 0 ? "Sort: Players"
                         : s_browser_sort == 1 ? "Sort: Name"
                         : "Sort: LAN 1st";

    UiPanel p = {0};
    frame(&p, kBrModal, kFill, kBorder);
    solid(&p, (Box){kBrModal.x + 16.f, 70.f, kBrModal.w - 32.f, 1.f}, kLine);
    solid(&p, (Box){kBrModal.x + 16.f, 70.f, 48.f, 1.f}, kAccent);
    frame(&p, refresh_box, (busy || refreshed) ? kBtnHi : kBtn, (busy || refreshed) ? kAccent : kLine);
    if (accepted) frame(&p, kBrDisable, kBtn, kWarn);
    draw_field_with_caret(&p, kBrSearch, s_browser_search, s_browser_search_focus, s_browser_search_cur, 0.50f);
    frame(&p, kBrFilter, kBtn, kLine);
    frame(&p, kBrSort, kBtn, kLine);

    if (show_optin) {
        frame(&p, kBrOptBox, kSubFill, kWarn);
        solid(&p, (Box){kBrOptBox.x + 1.f, kBrOptBox.y + 1.f, kBrOptBox.w - 2.f, 2.f}, kWarn);
        frame(&p, kBrOptBtn, kBtnHi, kAccent);
    }

    const float row_h = 28.f;
    const float row_gap = 4.f;
    for (unsigned r = 0; r < per_page && start + r < count; ++r) {
        const bool is_sel = ((int)(start + r) == sel_idx);
        Box rb = {58.f, list_y + r * (row_h + row_gap), 524.f, row_h};
        frame(&p, rb, is_sel ? kBtnOn : kField,
              (is_sel || items[start + r].entry.is_online) ? kAccent : kLine);
    }

    if (pages > 1) {
        frame(&p, kBrPrev, kBtn, s_browser_page > 0 ? kAccent : kLine);
        frame(&p, kBrNext, kBtn, s_browser_page + 1u < pages ? kAccent : kLine);
    }
    solid(&p, (Box){58.f, 404.f, 524.f, 1.f}, kLine);
    frame(&p, kBrConnect, sel_idx >= 0 ? kBtnHi : kBtn, sel_idx >= 0 ? kAccent : kLine);
    frame(&p, kBrBack, kBtn, kLine);
    flush(&p);

    text_center_y("Server Browser", (int)kBrModal.x + 16, 51, 0.72f, false);
    button_label(busy ? "Scanning..." : refreshed ? "Refreshed!" : "Refresh",
                 refresh_box, (busy || refreshed) ? 0.44f : 0.48f, false);
    if (accepted) button_label("Disable Online", kBrDisable, 0.44f, false);

    char tmp[128];
    truncate_to_width(s_browser_search, tmp, sizeof tmp, kBrSearch.w - 16.f, 0.50f);
    text_center_y(tmp[0] ? tmp : "Search name / code...", (int)kBrSearch.x + 8,
                  (int)(kBrSearch.y + 13.f), 0.50f, !tmp[0]);
    button_label(filter_lbl, kBrFilter, 0.46f, false);
    button_label(sort_lbl, kBrSort, 0.46f, false);

    if (show_optin) {
        draw_wrapped_text("Online Co-op uses a community rendezvous/relay server and direct P2P; your IP may be visible to players in the same lobby. Only join lobbies you trust.",
                          kBrOptBox.x + 12.f, kBrOptBox.y + 16.f,
                          kBrOptBox.w - 24.f, 13.f, 0.42f, false);
        button_label("Enable Online Server List", kBrOptBtn, 0.50f, false);
    }

    if (count == 0) {
        const char *st = pal_net_browser_status();
        text_center_y(st && st[0] ? st : "No matching games found",
                      (int)kBrModal.x + 22, (int)list_y + 18, 0.54f, true);
    } else {
        for (unsigned r = 0; r < per_page && start + r < count; ++r) {
            const PalBrowserEntry *e = &items[start + r].entry;
            int cy = (int)(list_y + r * (row_h + row_gap) + row_h * 0.5f);
            char row_lbl[128];
            if (e->description[0])
                snprintf(row_lbl, sizeof row_lbl, "[%s]%s %s - %s",
                         e->is_online ? "ONL" : "LAN",
                         e->has_password ? " [PW]" : "",
                         e->name, e->description);
            else
                snprintf(row_lbl, sizeof row_lbl, "[%s]%s %s",
                         e->is_online ? "ONL" : "LAN",
                         e->has_password ? " [PW]" : "",
                         e->name);
            truncate_to_width(row_lbl, tmp, sizeof tmp, 444.f, 0.48f);
            text_center_y(tmp, 68, cy, 0.48f, false);
            snprintf(tmp, sizeof tmp, "%u/%u", (unsigned)e->players, (unsigned)e->capacity);
            text_right(tmp, 572, cy, 0.50f, e->players >= e->capacity);
        }
    }

    if (pal_monotonic_ms() < s_browser_err_until_ms && s_browser_err[0]) {
        truncate_to_width(s_browser_err, tmp, sizeof tmp, 320.f, 0.46f);
        text_center_y(tmp, 58, 387, 0.46f, false);
    } else if (busy) {
        text_center_y("Refreshing server list...", 58, 387, 0.44f, false);
    } else if (refreshed) {
        char msg[96];
        snprintf(msg, sizeof msg, "Refreshed - %u game(s) found", count);
        truncate_to_width(msg, tmp, sizeof tmp, 320.f, 0.44f);
        text_center_y(tmp, 58, 387, 0.44f, false);
    } else if (count > 0) {
        snprintf(tmp, sizeof tmp, "%u game(s) - double-click or Connect", count);
        truncate_to_width(tmp, tmp, sizeof tmp, 320.f, 0.44f);
        text_center_y(tmp, 58, 387, 0.44f, true);
    } else {
        text_center_y("0 games shown", 58, 387, 0.44f, true);
    }
    if (pages > 1) {
        snprintf(tmp, sizeof tmp, "%u/%u", s_browser_page + 1u, pages);
        float tw = pal_menu_paint_width(tmp, 16) * 0.46f;
        text_center_y(tmp, (int)(486.f - tw * 0.5f), 387, 0.46f, true);
        button_label("< Prev", kBrPrev, 0.44f, s_browser_page == 0);
        button_label("Next >", kBrNext, 0.44f, s_browser_page + 1u >= pages);
    }
    button_label("Connect", kBrConnect, 0.54f, sel_idx < 0);
    button_label("Back", kBrBack, 0.54f, false);

    if (s_pw_open)
        pal_online_pw_prompt_draw();
}

bool pal_online_browser_click(float x, float y)
{
    if (!s_browser_open) return false;
    if (s_pw_open) return pal_online_pw_prompt_click(x, y);

    const bool accepted = pal_net_online_accepted();
    const Box refresh_box = accepted ? kBrRefreshOn : kBrRefreshOff;
    if (hit(refresh_box, x, y)) {
        pal_net_browser_refresh();
        s_browser_refresh_until_ms = pal_monotonic_ms() + 1000u;
        s_browser_page = 0;
        return true;
    }
    if (accepted && hit(kBrDisable, x, y)) {
        pal_net_set_online_accepted(false);
        s_browser_page = 0;
        s_browser_sel_valid = false;
        return true;
    }
    if (hit(kBrBack, x, y)) {
        pal_online_browser_close();
        return true;
    }

    float list_y = 0.f;
    unsigned per_page = 0;
    browser_row_layout(!accepted, &list_y, &per_page);
    BrowserItem items[BROWSER_MAX_ROWS];
    unsigned count = build_browser_items(items);
    int sel_idx = browser_find_selected(items, count);

    if (hit(kBrConnect, x, y)) {
        if (sel_idx >= 0) browser_join_item(&items[sel_idx]);
        return true;
    }
    if (hit(kBrSearch, x, y)) {
        s_browser_search_focus = true;
        s_browser_search_cur = (unsigned)strlen(s_browser_search);
        return true;
    }
    s_browser_search_focus = false;
    if (hit(kBrFilter, x, y)) {
        s_browser_filter = (s_browser_filter + 1) % 4;
        s_browser_page = 0;
        return true;
    }
    if (hit(kBrSort, x, y)) {
        s_browser_sort = (s_browser_sort + 1) % 3;
        s_browser_page = 0;
        return true;
    }
    if (!accepted && hit(kBrOptBtn, x, y)) {
        pal_net_set_online_accepted(true);
        pal_net_browser_refresh();
        s_browser_refresh_until_ms = pal_monotonic_ms() + 1000u;
        s_browser_page = 0;
        return true;
    }

    unsigned pages = (count + per_page - 1u) / per_page;
    if (pages == 0) pages = 1;
    if (s_browser_page >= pages) s_browser_page = pages - 1u;
    unsigned start = s_browser_page * per_page;

    if (pages > 1) {
        if (hit(kBrPrev, x, y) && s_browser_page > 0) { --s_browser_page; return true; }
        if (hit(kBrNext, x, y) && s_browser_page + 1u < pages) { ++s_browser_page; return true; }
    }

    const float row_h = 28.f;
    const float row_gap = 4.f;
    const uint64_t now = pal_monotonic_ms();
    for (unsigned r = 0; r < per_page && start + r < count; ++r) {
        Box rb = {58.f, list_y + r * (row_h + row_gap), 524.f, row_h};
        if (hit(rb, x, y)) {
            const BrowserItem *it = &items[start + r];
            const bool is_double = s_browser_sel_valid &&
                                   it->raw_index == s_browser_last_click_raw &&
                                   now >= s_browser_last_click_ms &&
                                   (now - s_browser_last_click_ms) <= 450;
            s_browser_sel_valid = true;
            s_browser_sel_raw = it->raw_index;
            if (is_double) {
                s_browser_last_click_ms = 0;
                browser_join_item(it);
            } else {
                s_browser_last_click_raw = it->raw_index;
                s_browser_last_click_ms = now;
            }
            return true;
        }
    }
    return true;
}
