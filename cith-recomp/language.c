#include "cith_va_map.h"
#include "language.h"
#include "recomp_config.h"

#include <SDL3/SDL.h>
#ifdef _WIN32
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32) && !defined(CITH_NO_LANGUAGE_SCREEN)
#include "host.h"
#endif

enum { TITLE_ID = 0x56550028 };

static const struct {
    const char *code, *guest_name, *screen_name, *title, *system;
} languages[] = {
    {"en", "English", "English", "Language", "System"},
    {"de", "Deutsch", "Deutsch", "Sprache", "System"},
    {"fr", "Fran\347ais", "Francais", "Langue", "Systeme"},
    {"es", "Espa\361ol", "Espanol", "Idioma", "Sistema"},
    {"it", "Italiano", "Italiano", "Lingua", "Sistema"},
};
enum { LANGUAGE_COUNT = sizeof languages / sizeof languages[0] };

static int language_index(const char *code)
{
    if (code) {
        for (int i = 0; i < LANGUAGE_COUNT; ++i)
            if (!SDL_strcasecmp(code, languages[i].code))
                return i;
    }
    return -1;
}

const char *cith_language_active(void)
{
#if CITH_IS_XBOX_NTSC
    return "en";
#else
    int i = language_index(recomp_config_lookup("RECOMP_LANGUAGE", "language"));
    return languages[i < 0 ? 0 : i].code;
#endif
}

const char *cith_language_name(const char *code)
{
    int i = language_index(code);
    return languages[i < 0 ? 0 : i].guest_name;
}

#ifndef CITH_NO_LANGUAGE_SCREEN
enum {
    WIDTH = 640, HEIGHT = 480, LEFT = 154, RIGHT = 486, TOP = 172,
    STEP = 45, ROW_HEIGHT = 40, UNAVAILABLE = -1, CLOSED = -2,
};

static int system_language(void)
{
    int count = 0, preferred = -1;
    SDL_Locale **locales = SDL_GetPreferredLocales(&count);
    for (int i = 0; locales && i < count && preferred < 0; ++i)
        preferred = language_index(locales[i]->language);
    SDL_free(locales);
    return preferred;
}

static void draw_centered(SDL_Renderer *renderer, int y, const char *text, int scale)
{
    SDL_SetRenderScale(renderer, (float)scale, (float)scale);
    SDL_RenderDebugText(renderer, WIDTH / (2.0f * scale) - 4.0f * strlen(text), y / (float)scale, text);
    SDL_SetRenderScale(renderer, 1, 1);
}

static bool draw_screen(SDL_Renderer *renderer, int current, int preferred)
{
    int locale = preferred < 0 ? 0 : preferred;
    SDL_SetRenderDrawColor(renderer, 248, 243, 230, 255);
    SDL_RenderClear(renderer);
    SDL_SetRenderDrawColor(renderer, 161, 29, 42, 255);
    SDL_RenderFillRect(renderer, &(SDL_FRect){0, 0, WIDTH, 10});
    draw_centered(renderer, 56, "THE CAT IN THE HAT", 2);
    SDL_SetRenderDrawColor(renderer, 34, 30, 40, 255);
    draw_centered(renderer, 107, languages[locale].title, 4);

    for (int i = 0; i < LANGUAGE_COUNT; ++i) {
        const float y = TOP + i * STEP;
        if (i == current)
            SDL_SetRenderDrawColor(renderer, 161, 29, 42, 255);
        else
            SDL_SetRenderDrawColor(renderer, 233, 227, 215, 255);
        SDL_RenderFillRect(renderer, &(SDL_FRect){LEFT, y, RIGHT - LEFT, ROW_HEIGHT});
        if (i == current)
            SDL_SetRenderDrawColor(renderer, 255, 249, 235, 255);
        else
            SDL_SetRenderDrawColor(renderer, 34, 30, 40, 255);

        SDL_SetRenderScale(renderer, 2, 2);
        SDL_RenderDebugText(renderer, (LEFT + 16) / 2, y / 2 + 6, languages[i].screen_name);
        SDL_SetRenderScale(renderer, 1, 1);
        /* This SDL font cannot draw these two accented glyphs. */
        if (i == 2)
            SDL_RenderLines(renderer, (SDL_FPoint[]){{240, y + 26}, {239, y + 29}, {236, y + 29}}, 3);
        if (i == 3)
            SDL_RenderLines(renderer, (SDL_FPoint[]){{236, y + 13}, {239, y + 11}, {241, y + 13}, {244, y + 11}}, 4);
        if (i == preferred) {
            const char *badge = languages[i].system;
            SDL_RenderDebugText(renderer, RIGHT - 16.0f - 8.0f * strlen(badge), y + 16, badge);
        }
    }
    return SDL_RenderPresent(renderer);
}

static int language_row_at(SDL_Renderer *renderer, float x, float y)
{
    /* Pointer events use window coordinates, not drawable pixels. */
    if (!SDL_RenderCoordinatesFromWindow(renderer, x, y, &x, &y) ||
        !(x >= LEFT && x < RIGHT && y >= TOP && y < TOP + LANGUAGE_COUNT * STEP))
        return -1;
    const int offset = (int)(y - TOP);
    return offset % STEP < ROW_HEIGHT ? offset / STEP : -1;
}

static SDL_Gamepad *open_pad(void)
{
    SDL_Gamepad *pad = NULL;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count && !pad; ++i)
        pad = SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
    return pad;
}

static int choose_language(SDL_Window *window, SDL_Renderer *renderer, int preferred)
{
    const SDL_WindowID id = SDL_GetWindowID(window);
    int current = preferred < 0 ? 0 : preferred, chosen = UNAVAILABLE;
    int pressed_row = -1;
    /* Wayland may discard the press that gives a window focus. Let that
     * click reach the picker, without changing focus behavior in the game. */
    const bool reset_clickthrough = !SDL_GetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH) &&
                                   SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    bool pads_ready = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    SDL_Gamepad *pad = pads_ready ? open_pad() : NULL;
    SDL_Event event;

    while (draw_screen(renderer, current, preferred) && SDL_WaitEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT ||
            (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == id)) {
            chosen = CLOSED;
            break;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.windowID == id) {
            int step = event.key.key == SDLK_UP ? -1 : event.key.key == SDLK_DOWN ? 1 : 0;
            if (event.key.key == SDLK_TAB)
                step = event.key.mod & SDL_KMOD_SHIFT ? -1 : 1;
            current = (current + LANGUAGE_COUNT + step) % LANGUAGE_COUNT;
        } else if (event.type == SDL_EVENT_KEY_UP && event.key.windowID == id) {
            if (!(event.key.mod & (SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
                (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_SPACE)) {
                chosen = current;
                break;
            }
            if (event.key.key == SDLK_ESCAPE) {
                chosen = CLOSED;
                break;
            }
        } else if ((event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) &&
                   event.window.windowID == id) {
            pressed_row = -1;
        } else if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
                   event.button.windowID == id &&
                   event.button.button == SDL_BUTTON_LEFT) {
            int row = language_row_at(renderer, event.button.x, event.button.y);
            if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                pressed_row = row;
            } else {
                if (row >= 0 && row == pressed_row) {
                    if (row == current) {
                        chosen = current;
                        break;
                    }
                    current = row;
                }
                pressed_row = -1;
            }
        } else if (event.type == SDL_EVENT_GAMEPAD_ADDED && !pad) {
            pad = SDL_OpenGamepad(event.gdevice.which);
        } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED && pad && event.gdevice.which == SDL_GetGamepadID(pad)) {
            SDL_CloseGamepad(pad);
            pad = open_pad();
        } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            if (event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_UP)
                current = (current + LANGUAGE_COUNT - 1) % LANGUAGE_COUNT;
            else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_DOWN)
                current = (current + 1) % LANGUAGE_COUNT;
        } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_UP && event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) {
            chosen = current;
            break;
        }
    }
    if (pad)
        SDL_CloseGamepad(pad);
    if (pads_ready)
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    if (reset_clickthrough)
        SDL_ResetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH);
    return chosen;
}

static int startup_screen(void)
{
    int chosen = UNAVAILABLE;
#ifdef _WIN32
    /* The Windows renderer owns a separate Win32 window. */
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
        return chosen;
    SDL_Window *window = SDL_CreateWindow("Cat In The Hat", WIDTH, HEIGHT,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
#else
    host_window *host = host_window_open(WIDTH, HEIGHT, "Cat In The Hat", NULL);
    SDL_Window *window = host_window_sdl(host);
#endif
    const char *driver = SDL_GetCurrentVideoDriver();
    if (window && driver && strcmp(driver, "offscreen") && strcmp(driver, "dummy")) {
#ifdef __APPLE__
        /* SDL's Metal renderer retains its view after destruction. Own the
         * picker view explicitly so MoltenVK can attach a fresh layer. */
        SDL_MetalView view = SDL_Metal_CreateView(window);
        SDL_Renderer *renderer = view ? SDL_CreateRenderer(window, "metal") : NULL;
#else
        /* On Wayland a software window renderer can use EGL internally,
         * keeping explicit-sync state alive when the game switches to Vulkan. */
        SDL_Renderer *renderer = SDL_CreateRenderer(window, !strcmp(driver, "wayland") ? "vulkan" : "software");
#endif
        if (renderer && SDL_SetRenderLogicalPresentation(renderer, WIDTH, HEIGHT, SDL_LOGICAL_PRESENTATION_LETTERBOX))
            chosen = choose_language(window, renderer, system_language());
        if (renderer)
            SDL_DestroyRenderer(renderer);
#ifdef __APPLE__
        if (view)
            SDL_Metal_DestroyView(view);
#endif
    }
#ifdef _WIN32
    if (window)
        SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
#else
    if (chosen < 0)
        host_window_close(host);
#endif
    return chosen;
}
#endif

int cith_language_startup(void)
{
#if !defined(CITH_NO_LANGUAGE_SCREEN) && !CITH_IS_XBOX_NTSC
    const char *override = getenv("RECOMP_LANGUAGE");
    const char *prompt = getenv("RECOMP_LANGUAGE_PROMPT");
    const char *background = getenv("RECOMP_WINDOW_BACKGROUND");
    const char *graphics = getenv("RECOMP_HLE_D3D8");
    const char *reopen = getenv("CITH_REOPEN_MENU");
    if ((override && *override) || (prompt && !strcmp(prompt, "0")) ||
        (background && *background && strcmp(background, "0")) || (graphics && strcmp(graphics, "shadow")) ||
        (reopen && *reopen))
        return 1;

    char path[1024];
    if (!recomp_settings_path(TITLE_ID, path, sizeof path))
        return 1;
    RecompSettings settings;
    recomp_settings_read(path, &settings);
    if (language_index(settings.language) >= 0)
        return 1;

    int chosen = startup_screen();
    if (chosen == CLOSED)
        return 0;
    if (chosen >= 0 && !recomp_settings_write_language(path, languages[chosen].code))
        fprintf(stderr, "[CITH] could not save the selected language; using English\n");
#endif
    return 1;
}
