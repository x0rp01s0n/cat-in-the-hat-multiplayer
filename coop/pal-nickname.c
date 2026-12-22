#ifdef CITH_TARGET_PS2
#include "../cith-recomp/ps2/cith_ps2_pal_bridge.h"
#else
#include "cith_va_map.h"
#endif
#include "pal-nickname.h"
#include "pal-menu-paint.h"
#include "pal-net.h"
#include "pal-player-tint.h"
#include "pal-profile-preview.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "hle_d3d8_record.h"
#include "input/input_bindings.h"
#endif
#include "pal-platform.h"

#ifndef CITH_TARGET_PS2
#include <SDL3/SDL.h>
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CITH_TARGET_PS2
enum { NAME_LIMIT = 24 };
#else
enum {
    NAME_LIMIT = 24, FONT_STYLE = CITH_VA_0024DC6C, BMPFONT = CITH_VA_00272F88,
    FONT_STRIDE = 20, FONT_ADVANCE = 16, FONT_SCALED = 8, FONT_SHADOW = 32,
};

typedef struct {
    int16_t x, y;
    uint16_t flags, depth;
    float scale;
    uint8_t rgba[4], wrap[20], font, reserved[3];
} TextStyle;
_Static_assert(sizeof(TextStyle) == 40, "PAL stock text style");

void __real_hle_CITH_MenuQueueText(void);
IDirect3DDevice8 *hle_d3d8_shadow_device(void);
void hle_d3d8_shadow_apply_states(IDirect3DDevice8 *dev);
void hle_d3d8_push_constants_sync(void);
#endif

static SDL_SpinLock lock;
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
void recomp_set_win32_text_hook(int (*hook)(uint32_t msg, uint32_t wp, uint32_t lp));
#else
static SDL_Window *window;
static SDL_WindowID window_id;
#endif
static char nickname[NAME_LIMIT + 1], draft[NAME_LIMIT + 1];
static unsigned cursor;
static unsigned draft_color, idle_preferred;
static bool selected, loaded, active, release_key, joining, palette_focus;
typedef enum { PENDING, SAVE, CANCEL } EditResult;
static EditResult result;

enum {
    ACTION_WIDTH = 105, ACTION_HEIGHT = 31, ACTION_Y = 114,
    ONLINE_CB_X = -205, ONLINE_CB_Y = 66, ONLINE_CB_W = 236, ONLINE_CB_H = 18,
    PROFILE_MASK = (1u << PAL_CAT_COLORS) - 1,
    PANEL_W = 462, PANEL_H = 294, NAME_X = -87, NAME_Y = -68,
    SWATCH_X = -205, SWATCH_Y = -11, SWATCH = 24, SWATCH_STEP = 27,
    PREVIEW_X = 119, PREVIEW_Y = 92, PREVIEW_HEIGHT = 165,
};
static const char *const color_names[PAL_CAT_COLORS + 1] = {
    "Automatic", "Original", "Ocean", "Emerald", "Magma", "Nebula", "Crystal", "Cartoon", "Metallic", "Material",
};
static const struct {
    int x;
    const char *label;
    EditResult result;
    uint32_t border;
} actions[] = {
    {-151, "OK",     SAVE,   0xFFDAB667},
    { -32, "Cancel", CANCEL, 0xFF98918A},
};

static bool profile_path(char path[PATH_MAX], const char *name)
{
    const char *dir = getenv("CITH_PAL_LOBBY_DIR");
    if (!dir || !*dir) return false;
    const int n = snprintf(path, PATH_MAX, "%s/%s", dir, name);
    return n > 0 && n < PATH_MAX;
}

bool pal_nickname_available(void)
{
    char path[PATH_MAX];
    return profile_path(path, "nickname");
}

static struct {
    bool picker;
    unsigned mask, color, preferred;
} profile = {.mask = PROFILE_MASK};
static uint64_t next_profile;

static bool available(unsigned color)
{
    return color && color <= PAL_CAT_COLORS && (profile.mask & (1u << (color - 1)));
}

static unsigned initial_color(void)
{
    if (available(profile.preferred)) return profile.preferred;
    if (available(profile.color)) return profile.color;
    for (unsigned i = 1; i <= PAL_CAT_COLORS; ++i)
        if (available(i)) return i;
    return 0;
}

static void read_profile(void)
{
    const uint64_t now = SDL_GetTicks();
    if (now < next_profile) return;
    next_profile = now + 65;
    char path[PATH_MAX];
    PalFile *file = profile_path(path, "profile-colors") ? pal_fopen(path, "r") : NULL;
    unsigned picker = 0, mask = PROFILE_MASK, color = 0, preferred = idle_preferred;
    if (file) {
        const int count = pal_fscanf(file, "%u %u %u %u", &picker, &mask, &color, &preferred);
        pal_fclose(file);
        if (count != 4) return;
    }
    SDL_LockSpinlock(&lock);
    profile.picker = picker != 0;
    profile.mask = mask & PROFILE_MASK;
    profile.color = color <= PAL_CAT_COLORS ? color : 0;
    profile.preferred = preferred <= PAL_CAT_COLORS ? preferred : 0;
    if (active && !available(draft_color)) draft_color = initial_color();
    SDL_UnlockSpinlock(&lock);
}

bool pal_nickname_join_pending(void)
{
    read_profile();
    return profile.picker;
}

static void step_color(int direction)
{
    unsigned color = draft_color ? draft_color : 1;
    for (unsigned i = 0; i < PAL_CAT_COLORS; ++i) {
        color = direction > 0 ? (color % PAL_CAT_COLORS) + 1 : color > 1 ? color - 1 : PAL_CAT_COLORS;
        if (available(color)) {
            draft_color = color;
            return;
        }
    }
}

static bool has_name(const char *text) { return text[strspn(text, " ")] != '\0'; }

static void insert(const char *text)
{
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p < ' ' || *p > '~') continue;
        if (selected) {
            draft[0] = '\0';
            cursor = 0;
            selected = false;
        }
        const unsigned n = (unsigned)strlen(draft);
        if (n == NAME_LIMIT) break;
        memmove(draft + cursor + 1, draft + cursor, n - cursor + 1);
        draft[cursor++] = (char)*p;
    }
}

static void erase(bool backward)
{
    if (selected) {
        draft[0] = '\0';
        cursor = 0;
        selected = false;
        return;
    }
    const unsigned n = (unsigned)strlen(draft);
    if (backward && cursor) --cursor;
    else if (backward) return;
    if (cursor < n) memmove(draft + cursor, draft + cursor + 1, n - cursor);
}

#if defined(_WIN32) || defined(CITH_TARGET_PS2)
static int win32_edit_event(uint32_t msg, uint32_t wp, uint32_t lp)
{
    const bool repeat = (lp & (1u << 30)) != 0;
    SDL_LockSpinlock(&lock);
    if (result != PENDING) {
        SDL_UnlockSpinlock(&lock);
        return 0;
    }
    if (msg == WM_CHAR) {
        if (!palette_focus && wp >= ' ' && wp <= '~') {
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
    if (palette_focus && (wp == VK_LEFT || wp == VK_RIGHT)) {
        step_color(wp == VK_RIGHT ? 1 : -1);
        SDL_UnlockSpinlock(&lock);
        return 1;
    }
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    switch (wp) {
    case 'A': if (ctrl) selected = true; break;
    case VK_HOME: cursor = 0; selected = false; break;
    case VK_END: cursor = (unsigned)strlen(draft); selected = false; break;
    case VK_LEFT: cursor = selected ? 0 : cursor ? cursor - 1 : 0; selected = false; break;
    case VK_RIGHT:
        if (selected) cursor = (unsigned)strlen(draft);
        else if (draft[cursor]) ++cursor;
        selected = false;
        break;
    case VK_BACK: erase(true); break;
    case VK_DELETE: erase(false); break;
    case VK_TAB: if (!repeat) palette_focus = !palette_focus; break;
    case VK_UP: palette_focus = false; break;
    case VK_DOWN: palette_focus = true; break;
    case VK_RETURN:
        if (!repeat && available(draft_color) && (!joining || has_name(draft))) result = SAVE;
        break;
    case VK_ESCAPE: result = CANCEL; break;
    }
    SDL_UnlockSpinlock(&lock);
    return 1;
}
#else
static bool SDLCALL edit_event(void *unused, SDL_Event *event)
{
    (void)unused;
    SDL_LockSpinlock(&lock);
    if (result == PENDING && !palette_focus && event->type == SDL_EVENT_TEXT_INPUT && event->text.windowID == window_id) {
        insert(event->text.text);
    } else if (result == PENDING && event->type == SDL_EVENT_KEY_DOWN && event->key.windowID == window_id) {
        if (palette_focus && (event->key.key == SDLK_LEFT || event->key.key == SDLK_RIGHT)) {
            step_color(event->key.key == SDLK_RIGHT ? 1 : -1);
            SDL_UnlockSpinlock(&lock);
            return true;
        }
        switch (event->key.key) {
        case SDLK_A:
            if (event->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) selected = true;
            break;
        case SDLK_HOME: cursor = 0; selected = false; break;
        case SDLK_END: cursor = (unsigned)strlen(draft); selected = false; break;
        case SDLK_LEFT: cursor = selected ? 0 : cursor ? cursor - 1 : 0; selected = false; break;
        case SDLK_RIGHT:
            if (selected) cursor = (unsigned)strlen(draft);
            else if (draft[cursor]) ++cursor;
            selected = false;
            break;
        case SDLK_BACKSPACE: erase(true); break;
        case SDLK_DELETE: erase(false); break;
        case SDLK_TAB: if (!event->key.repeat) palette_focus = !palette_focus; break;
        case SDLK_UP: palette_focus = false; break;
        case SDLK_DOWN: palette_focus = true; break;
        case SDLK_RETURN: case SDLK_KP_ENTER:
            if (!event->key.repeat && available(draft_color) && (!joining || has_name(draft))) result = SAVE;
            break;
        case SDLK_ESCAPE: result = CANCEL; break;
        }
    }
    SDL_UnlockSpinlock(&lock);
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

static void load_name(void)
{
    if (loaded) return;
    char path[PATH_MAX], line[NAME_LIMIT + 2] = {0};
    if (!profile_path(path, "nickname")) return;
    loaded = true;
    PalFile *file = pal_fopen(path, "r");
    if (!file) return;
    if (pal_fgets(line, sizeof line, file)) {
        unsigned n = 0;
        for (const unsigned char *p = (const unsigned char *)line; *p && n < NAME_LIMIT; ++p)
            if (*p >= ' ' && *p <= '~') nickname[n++] = (char)*p;
        nickname[n] = '\0';
    }
    pal_fclose(file);
}

void pal_nickname_begin(void)
{
    if (active || !pal_nickname_available()) return;
    load_name();
    read_profile();
    memcpy(draft, nickname, sizeof draft);
    cursor = (unsigned)strlen(draft);
    selected = true;
    joining = profile.picker;
    palette_focus = joining && *draft;
    draft_color = joining ? initial_color() : available(profile.color) ? profile.color : initial_color();
    result = PENDING;
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
    recomp_set_win32_text_hook(win32_edit_event);
    active = true;
#else
    active = SDL_RunOnMainThread(text_start, NULL, true) && window;
#endif
}

bool pal_nickname_editing(void) { return active; }

bool pal_nickname_tab(void)
{
    static bool held;
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
    const bool down = (GetAsyncKeyState(VK_TAB) & 0x8000) != 0;
#else
    int count;
    const bool *keys = SDL_GetKeyboardState(&count);
    const bool down = keys && count > SDL_SCANCODE_TAB && keys[SDL_SCANCODE_TAB];
#endif
    const bool pressed = down && !held;
    held = down;
    return pressed;
}

void pal_nickname_cancel(void)
{
    if (!active) return;
#if defined(_WIN32) || defined(CITH_TARGET_PS2)
    recomp_set_win32_text_hook(NULL);
#else
    SDL_RunOnMainThread(text_stop, NULL, true);
#endif
    active = false;
}

void pal_nickname_action_click(float dx, float dy)
{
    if (!active) return;
    SDL_LockSpinlock(&lock);
    if (result == PENDING) {
        if (dy >= NAME_Y - PAL_NICKNAME_HEIGHT / 2.f && dy < NAME_Y + PAL_NICKNAME_HEIGHT / 2.f &&
            dx >= NAME_X - PAL_NICKNAME_WIDTH / 2.f && dx < NAME_X + PAL_NICKNAME_WIDTH / 2.f) {
            palette_focus = false;
        } else if (dy >= SWATCH_Y && dy < SWATCH_Y + SWATCH) {
            for (unsigned i = 0; i < PAL_CAT_COLORS; ++i) {
                const int start = SWATCH_X + (int)i * SWATCH_STEP;
                if (dx >= start && dx < start + SWATCH && available(i + 1)) {
                    draft_color = i + 1;
                    palette_focus = true;
                }
            }
        } else if (dy >= ONLINE_CB_Y && dy < ONLINE_CB_Y + ONLINE_CB_H &&
                   dx >= ONLINE_CB_X && dx < ONLINE_CB_X + ONLINE_CB_W) {
            pal_net_set_online_accepted(!pal_net_online_accepted());
        } else if (dy >= ACTION_Y - ACTION_HEIGHT / 2.f && dy < ACTION_Y + ACTION_HEIGHT / 2.f) {
            for (unsigned i = 0; i < sizeof actions / sizeof actions[0]; ++i)
                if (dx >= actions[i].x - ACTION_WIDTH / 2.f && dx < actions[i].x + ACTION_WIDTH / 2.f &&
                    (actions[i].result != SAVE || (available(draft_color) && (!joining || has_name(draft)))))
                    result = actions[i].result;
        }
    }
    SDL_UnlockSpinlock(&lock);
}

static bool write_profile(const char *file, const char *line)
{
    char path[PATH_MAX], temporary[PATH_MAX];
    if (!profile_path(path, file)) return false;
    const int n = snprintf(temporary, sizeof temporary, "%s.game-tmp", path);
    if (n <= 0 || n >= (int)sizeof temporary) return false;
    PalFile *out = pal_fopen(temporary, "wb");
    if (!out) return false;
    const bool written = pal_fprintf(out, "%s\n", line) >= 0;
    return pal_fclose(out) == 0 && written && pal_replace_file(temporary, path);
}

bool pal_nickname_tick(void)
{
    if (!active) {
        if (!recomp_bindings_menu_keys()) release_key = false;
        return release_key;
    }
    read_profile();
    SDL_LockSpinlock(&lock);
    const EditResult action = result;
    const unsigned color = draft_color;
    const bool can_save = available(color);
    char edited[sizeof draft];
    memcpy(edited, draft, sizeof edited);
    SDL_UnlockSpinlock(&lock);
    if (action == SAVE && can_save) {
        char *name = edited + strspn(edited, " ");
        unsigned n = (unsigned)strlen(name);
        while (n && name[n - 1] == ' ') --n;
        name[n] = '\0';
        char choice[12];
        snprintf(choice, sizeof choice, "%u", color);
        if (write_profile("nickname", name)) {
            memcpy(nickname, name, n + 1);
            if (write_profile("profile-choice", choice) && !joining) {
                if (!profile.color) idle_preferred = profile.preferred = color;
                pal_nickname_cancel();
                release_key = true;
                return true;
            }
        }
    } else if (action == CANCEL && joining) {
        write_profile("request", "cancel");
    } else if (action == CANCEL) {
        pal_nickname_cancel();
        release_key = true;
        return true;
    }
    if (action != PENDING) {
        SDL_LockSpinlock(&lock);
        result = PENDING;
        SDL_UnlockSpinlock(&lock);
    }
    return true;
}

#ifndef CITH_TARGET_PS2
void pal_menu_paint_text(const char *text, int x, int y, float scale, bool dim)
{
    const unsigned n = (unsigned)strlen(text);
    if (!n) return;
    const struct recomp_cpu cpu = g_cpu;
    TextStyle old, style = {.x = x, .y = y, .flags = FONT_SCALED | FONT_SHADOW, .depth = 1,
                           .scale = scale, .rgba = {255, 255, 255, 255}, .font = 1};
    if (dim) style.rgba[0] = style.rgba[1] = style.rgba[2] = 184;
    memcpy(&old, HLE_PTR(FONT_STYLE), sizeof old);
    memcpy(HLE_PTR(FONT_STYLE), &style, sizeof style);
    g_esp -= 16 + ((n + 4) & ~3u);
    HLE_MEM32(g_esp) = CITH_VA_000CFE3F;
    HLE_ARG(0) = g_esp + 16;
    HLE_ARG(1) = HLE_ARG(2) = n;
    memcpy(HLE_PTR(g_esp + 16), text, n + 1);
    __real_hle_CITH_MenuQueueText();
    g_cpu = cpu;
    memcpy(HLE_PTR(FONT_STYLE), &old, sizeof old);
}

unsigned pal_menu_paint_width(const char *text, unsigned limit)
{
    unsigned width = 0;
    for (unsigned i = 0; text[i] && i < limit; ++i)
        width += *(const uint8_t *)HLE_PTR(BMPFONT + (unsigned char)text[i] * FONT_STRIDE + FONT_ADVANCE);
    return width;
}
#endif

void pal_menu_paint_rect(PalMenuVertex *out, float x, float y, float w, float h, uint32_t color)
{
    const PalMenuVertex a = {x, y, 0.f, 1.f, color}, b = {x + w, y, 0.f, 1.f, color};
    const PalMenuVertex c = {x, y + h, 0.f, 1.f, color}, d = {x + w, y + h, 0.f, 1.f, color};
    const PalMenuVertex vertices[] = {a, b, c, b, d, c};
    memcpy(out, vertices, sizeof vertices);
}

typedef struct { PalMenuVertex points[6 * 34]; unsigned count; } Panel;

static void solid(Panel *panel, float x, float y, float w, float h, uint32_t color)
{
    pal_menu_paint_rect(panel->points + panel->count, x, y, w, h, color);
    panel->count += 6;
}

static void frame(Panel *panel, float x, float y, float w, float h, uint32_t fill, uint32_t border)
{
    solid(panel, x, y, w, h, border);
    solid(panel, x + 1.f, y + 1.f, w - 2.f, h - 2.f, fill);
}

#ifndef CITH_TARGET_PS2
void pal_menu_paint_draw(PalMenuVertex *points, unsigned count)
{
    IDirect3DDevice8 *dev = hle_d3d8_shadow_device();
    if (!dev || hle_d3d8_interp_rec || hle_d3d8_defer_on()) return;
    hle_d3d8_push_constants_sync();
    hle_d3d8_shadow_apply_states(dev);
    const IDirect3DDevice8Vtbl *ops = dev->lpVtbl;
    D3DVIEWPORT8 vp;
    DWORD vs, ps;
    if (FAILED(ops->GetViewport(dev, &vp)) || FAILED(ops->GetVertexShader(dev, &vs)) ||
        FAILED(ops->GetPixelShader(dev, &ps))) return;
    struct { DWORD state, value, old; } render[] = {
        {D3DRS_ZENABLE, 0, 0}, {D3DRS_ALPHATESTENABLE, 0, 0},
        {D3DRS_ALPHABLENDENABLE, 0, 0}, {D3DRS_CULLMODE, D3DCULL_NONE, 0},
    }, texture[] = {
        {D3DTSS_COLOROP, D3DTOP_SELECTARG1, 0}, {D3DTSS_COLORARG1, D3DTA_DIFFUSE, 0},
        {D3DTSS_ALPHAOP, D3DTOP_SELECTARG1, 0}, {D3DTSS_ALPHAARG1, D3DTA_DIFFUSE, 0},
    };
    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        if (FAILED(ops->GetRenderState(dev, render[i].state, &render[i].old))) return;
    for (unsigned i = 0; i < sizeof texture / sizeof texture[0]; ++i)
        if (FAILED(ops->GetTextureStageState(dev, 0, texture[i].state, &texture[i].old))) return;
    DWORD stage1;
    if (FAILED(ops->GetTextureStageState(dev, 1, D3DTSS_COLOROP, &stage1))) return;
    const float sy = (float)vp.Height / 480.f;
    const float sx = (float)vp.Width / 640.f;
    for (unsigned i = 0; i < count; ++i) {
        points[i].x = vp.X + points[i].x * sx;
        points[i].y = vp.Y + points[i].y * sy;
    }
    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        ops->SetRenderState(dev, render[i].state, render[i].value);
    for (unsigned i = 0; i < sizeof texture / sizeof texture[0]; ++i)
        ops->SetTextureStageState(dev, 0, texture[i].state, texture[i].value);
    ops->SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    ops->SetPixelShader(dev, 0);
    ops->SetVertexShader(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    ops->DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, count / 3, points, sizeof(PalMenuVertex));
    ops->SetVertexShader(dev, vs);
    ops->SetPixelShader(dev, ps);
    ops->SetTextureStageState(dev, 1, D3DTSS_COLOROP, stage1);
    for (unsigned i = 0; i < sizeof texture / sizeof texture[0]; ++i)
        ops->SetTextureStageState(dev, 0, texture[i].state, texture[i].old);
    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        ops->SetRenderState(dev, render[i].state, render[i].old);
}
#endif

static void draw_panel(Panel *panel) { pal_menu_paint_draw(panel->points, panel->count); }

static uint32_t swatch_color(unsigned color, bool usable)
{
    const PalPlayerTint tint = pal_player_tint(color == 1 ? PAL_CAT_COLORS : color, 0);
    const float value = usable ? 255.f : 90.f;
    return 0xFF000000u | ((uint32_t)(value * tint.accent[0]) << 16) |
           ((uint32_t)(value * tint.accent[1]) << 8) | (uint32_t)(value * tint.accent[2]);
}

static void label_to_width(const char *text, int x, int center_y, float width, float scale, bool dim)
{
    const unsigned pixels = pal_menu_paint_width(text, NAME_LIMIT);
    if (pixels * scale > width) scale = width / pixels;
    pal_menu_paint_text(text, x, center_y - 6 - (int)(scale * 12), scale, dim);
}

static void draw_summary(float x, float y)
{
    load_name();
    read_profile();
    const unsigned color = profile.color ? profile.color : profile.preferred;
    const float w = PAL_NICKNAME_WIDTH, left = x - w / 2.f;
    Panel panel = {0};
    frame(&panel, left, y - PAL_NICKNAME_HEIGHT / 2.f, w, PAL_NICKNAME_HEIGHT, 0xFF28262C, 0xFF98918A);
    solid(&panel, left + 5.f, y + 21.f, 12.f, 12.f, swatch_color(color ? color : 1, true));
    draw_panel(&panel);
    pal_menu_paint_text("Co-op Nickname", (int)left, (int)y - 43, .7f, false);
    label_to_width(*nickname ? nickname : "Player", (int)left + 9, (int)y, w - 18.f, .8f, !*nickname);
    label_to_width(color_names[color], (int)left + 23, (int)y + 27, w - 38.f, .65f, true);
}

void pal_nickname_draw_host(void)
{
    load_name();
    read_profile();
    const unsigned color = profile.color ? profile.color : profile.preferred;
    const float x = PAL_LOAD_PROFILE_X, y = PAL_LOAD_PROFILE_Y, w = PAL_LOAD_PROFILE_WIDTH;
    Panel panel = {0};
    frame(&panel, x, y, w, PAL_LOAD_PROFILE_HEIGHT, 0xFF201D24, 0xFF9A8874);
    frame(&panel, x + 7.f, y + 23.f, w - 14.f, 104.f, 0xFF302A33, 0xFF5C505C);
    frame(&panel, x + 7.f, y + 131.f, w - 14.f, 22.f, 0xFF28262C, 0xFF98918A);
    solid(&panel, x + 11.f, y + 158.f, 10.f, 10.f, swatch_color(color ? color : 1, true));
    draw_panel(&panel);
    pal_profile_preview_draw(x + w / 2.f, y + 126.f, 104.f, color ? color : 1);
    label_to_width("Co-op Profile", (int)x + 10, (int)y + 14, w - 20.f, .59f, false);
    label_to_width(*nickname ? nickname : "Player", (int)x + 12, (int)y + 143, w - 24.f, .65f, !*nickname);
    label_to_width(color_names[color], (int)x + 27, (int)y + 163, w - 34.f, .56f, true);
}

void pal_nickname_draw(float x, float y, bool editor)
{
    if (!editor) {
        draw_summary(x, y);
        return;
    }
    read_profile();
    char text[sizeof draft];
    SDL_LockSpinlock(&lock);
    memcpy(text, draft, sizeof text);
    const unsigned caret_at = cursor, color = draft_color, mask = profile.mask;
    const bool in_name = !palette_focus;
    const bool marked = in_name && selected && text[0];
    SDL_UnlockSpinlock(&lock);

    const float left = x + NAME_X - PAL_NICKNAME_WIDTH / 2.f;
    const float top = y + NAME_Y - PAL_NICKNAME_HEIGHT / 2.f;
    const unsigned width = pal_menu_paint_width(text, NAME_LIMIT);
    const float max_width = PAL_NICKNAME_WIDTH - 18.f;
    const float scale = width * .8f > max_width ? max_width / width : .8f;
    Panel panel = {0};
    frame(&panel, x - PANEL_W / 2.f, y - PANEL_H / 2.f, PANEL_W, PANEL_H, 0xFF201D24, 0xFF9A8874);
    frame(&panel, x + PREVIEW_X - 79.f, y - 83.f, 158.f, 183.f, 0xFF302A33, 0xFF5C505C);
    frame(&panel, left, top, PAL_NICKNAME_WIDTH, PAL_NICKNAME_HEIGHT,
          marked ? 0xFF465974 : 0xFF28262C, in_name ? 0xFFDAB667 : 0xFF98918A);
    if (in_name && !marked)
        solid(&panel, left + 9.f + pal_menu_paint_width(text, caret_at) * scale, top + 6.f,
              1.f, PAL_NICKNAME_HEIGHT - 12.f, 0xFFFAF8EF);
    for (unsigned i = 0; i < PAL_CAT_COLORS; ++i) {
        const bool usable = mask & (1u << i);
        const float swatch_x = x + SWATCH_X + i * SWATCH_STEP;
        frame(&panel, swatch_x, y + SWATCH_Y, SWATCH, SWATCH,
              i ? swatch_color(i + 1, usable) : 0xFF25232A,
              i + 1 == color ? 0xFFFFEFBB : usable ? 0xFF777079 : 0xFF4A464C);
        if (!i) solid(&panel, swatch_x + 1.f, y + SWATCH_Y + 5.f, SWATCH - 2.f, 7.f, swatch_color(1, usable));
    }
    const bool online_on = pal_net_online_accepted();
    frame(&panel, x + ONLINE_CB_X, y + ONLINE_CB_Y + 2.f, 14.f, 14.f,
          0xFF28262C, online_on ? 0xFFDAB667 : 0xFF6F6267);
    if (online_on)
        solid(&panel, x + ONLINE_CB_X + 3.f, y + ONLINE_CB_Y + 5.f, 8.f, 8.f, 0xFFDAB667);
    for (unsigned i = 0; i < sizeof actions / sizeof actions[0]; ++i) {
        frame(&panel, x + actions[i].x - ACTION_WIDTH / 2.f, y + ACTION_Y - ACTION_HEIGHT / 2.f,
              ACTION_WIDTH, ACTION_HEIGHT, 0xFF312B36, actions[i].border);
    }
    draw_panel(&panel);
    pal_profile_preview_draw(x + PREVIEW_X, y + PREVIEW_Y, PREVIEW_HEIGHT, color ? color : 1);
    pal_menu_paint_text(joining ? "Join Co-op" : "Edit Profile", (int)left, (int)y - 138, .88f, false);
    pal_menu_paint_text("Nickname", (int)left, (int)y - 104, .68f, false);
    label_to_width(*text ? text : "Your nickname", (int)left + 9, (int)(y + NAME_Y), max_width, scale, !*text);
    pal_menu_paint_text("Cat Color", (int)left, (int)y - 36, .68f, in_name);
    pal_menu_paint_text(color ? color_names[color] : "No color available", (int)left, (int)y + 24, .68f, !color);
    pal_menu_paint_text(online_on ? "Online Co-op (enabled)" : "Online Co-op (disabled)",
                        (int)(x + ONLINE_CB_X + 20.f), (int)(y + ONLINE_CB_Y + 1.f), .54f, !online_on);
    const float button_scale = .68f;
    for (unsigned i = 0; i < sizeof actions / sizeof actions[0]; ++i) {
        const char *label = joining && actions[i].result == SAVE ? "Join" : actions[i].label;
        const int label_x = (int)(x + actions[i].x - pal_menu_paint_width(label, NAME_LIMIT) * button_scale / 2.f);
        label_to_width(label, label_x, (int)y + ACTION_Y, ACTION_WIDTH - 14.f, button_scale,
                       (!color || (joining && !has_name(text))) && actions[i].result == SAVE);
    }
}
