#pragma once

/*
 * Unified localization table, render resolution presets, and volume curve
 * shared across all CITH targets (Xbox PAL/NTSC and PS2 PAL/NTSC).
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CithRenderPreset {
    int code;
    int w16, h16;
    int w4, h4;
    const char *tag;
} CithRenderPreset;

enum {
    CITH_RENDER_PRESET_COUNT = 6,
    CITH_LANGUAGE_COUNT      = 5
};

typedef struct CithLanguageEntry {
    int game_index;       /* Internal engine table index (UK=0, FR=1, GE=2, SP=3, IT=4) */
    const char *code;     /* ISO code ("en", "de", "fr", "es", "it") */
    const char *native_name;
} CithLanguageEntry;

typedef struct CithLocaleStrings {
    const char *code;
    const char *display;
    const char *window;
    const char *windowed;
    const char *fullscreen;
    const char *aspect_ratio;
    const char *render;
    const char *apply;
    const char *defaults;
    const char *back;
    const char *confirm_title;
    const char *yes;
    const char *no;
    const char *master_label;
    const char *controls;
    const char *modern;
    const char *oldschool;
    const char *language;
    const char *active_tag;
    const char *press_any_key;
    const char *exit_game;
    const char *exit_game_confirm;
    const char *exit_to_menu;
    const char *return_to_house;
    const char *multiplayer;
    const char *return_label;
    const char *coming_soon;
    const char *restart_tag;
} CithLocaleStrings;

const CithRenderPreset *cith_render_presets(void);
int cith_preset_index_from_code(int code);

const CithLanguageEntry *cith_languages(void);
int cith_game_language_index_from_code(const char *code);
const char *cith_language_code_from_game_index(int game_idx);
const CithLocaleStrings *cith_locale_strings(const char *lang_code);

/* Smooth perceptual master volume curve (0..100% -> 0.0..1.0) */
float cith_master_percent_to_gain(int percent);

/* Stock 0..10 sound menu slider <-> guest 0..1024 volume register */
uint32_t cith_slider_to_guest_vol(int slider0to10);
int cith_guest_vol_to_slider(uint32_t guest_vol);

#ifdef __cplusplus
}
#endif
