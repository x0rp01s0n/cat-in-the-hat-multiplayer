#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "cith_va_map.h"
#include "audio_output.h"
#include "hle.h"
#include "hle_d3d8_record.h"
#include "host_main.h"
#include "input_bindings.h"
#include "language.h"
#include "recomp_config.h"
#include "recomp_types_simd.h"
#include "sound_menu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

IDirect3DDevice8 *hle_d3d8_shadow_device(void);
void hle_d3d8_shadow_apply_states(IDirect3DDevice8 *dev);
void hle_d3d8_push_constants_sync(void);

HLE_ORIGINAL(CITH_FrontendMenuInit);
HLE_ORIGINAL(CITH_PauseMenuInit);
HLE_ORIGINAL(CITH_MenuQueueText);
HLE_IMPORT_VAR(CITH_FrontendMenuTable);
HLE_IMPORT_VAR(CITH_PauseMenuTable);
HLE_IMPORT_VAR(CITH_PauseRootRows);
HLE_IMPORT_VAR(CITH_ActivePad);
HLE_IMPORT_VAR(CITH_PadAwaitingStart);

int recomp_desktop_window_mode(int mode);
void cith_widescreen_set_live(int on);
static void display_settings_init(void);
void xbox_HostExit(const char *why);

enum {
    FRONT_EXIT_ROW = 2,
    FRONT_OPTIONS_OFFSET = 0x68,
    FRONT_SCREEN_ALIGN_ROW = 3,
    FRONT_DISPLAY_ROW = 4,
    FRONT_CONTROLS_ROW = 5,
    PAUSE_OPTIONS_OFFSET = 0x9c,
    PAUSE_OPTIONS_DISPLAY_ROW = 2,
    PAUSE_OPTIONS_CONTROLS_ROW = 3,
    PAUSE_RETURN_TO_HOUSE_CONFIRM_OFFSET = 0x68,
    PAUSE_RETURN_TO_HOUSE_ROW = 3,
    PAUSE_EXIT_TO_MENU_ROW = 6,
    PAUSE_EXIT_ROW = 7,
    MENU_OPEN_CHILD = 0,
    MENU_RETURN = 1,
    MENU_CALLBACK = 4,
    STOCK_MENU_CALLBACK = CITH_VA_0014B290,
    STOCK_ACTIVE_MENU = CITH_VA_00262F9C,
    LANGUAGE_COUNT = 5,
    FONT_STYLE_ADDR = CITH_VA_0024DC6C,
    BMPFONT_ADDR = CITH_VA_00272F88,
    BMPFONT_GLYPH_STRIDE = 20,
    BMPFONT_GLYPH_ADVANCE = 16,
    FONT_FLAG_SCALED = 8,
    FONT_FLAG_SHADOW = 32,
};

typedef struct {
    int16_t x, y;
    uint16_t flags, depth;
    float scale;
    uint8_t rgba[4], wrap[20], font, reserved[3];
} DisplayTextStyle;

typedef struct {
    uint32_t action, hidden, text, target;
} GuestMenuRow;

typedef struct {
    uint32_t menu[0x34 / 4];
    GuestMenuRow rows[4];
    char title[16];
    char exit_game[24];
    char window[48], aspect[48], scale[48];
} GuestDisplayMenu;

typedef struct {
    uint32_t menu[0x34 / 4];
    GuestMenuRow rows[1 + LANGUAGE_COUNT];
    char title[16];
    char labels[LANGUAGE_COUNT][48];
} GuestLanguageMenu;

typedef struct {
    GuestMenuRow rows[PAUSE_EXIT_ROW + 1];
    uint32_t confirm[0x34 / 4];
    uint32_t exit_menu[0x34 / 4];
    GuestMenuRow exit_rows[3];
    char exit_to_menu[24], return_to_house[24], exit_game[24], exit_prompt[32];
    char exit_label[24], return_label[24];
    char controls_label[48];
} GuestPauseMenu;

typedef struct {
    GuestMenuRow rows[6];
    char controls_label[48];
} GuestOptionsRows;

typedef struct {
    GuestMenuRow rows[6];
    char master_label[32];
    char defaults_label[32];
} GuestSoundRows;

typedef struct {
    const char *code, *language_title, *active, *restart;
    const char *display_title, *exit_game, *exit_to_menu, *return_to_house, *exit_prompt;
    const char *window, *fullscreen, *windowed, *aspect, *scale, *master_label;
    const char *apply, *defaults, *back, *confirm_title, *confirm_restart, *confirm_live;
    const char *yes, *no, *unsaved;
    const char *controls_prefix, *controls_modern, *controls_oldschool;
} MenuLocale;

static const MenuLocale languages[LANGUAGE_COUNT] = {
    {"en", "Language", " (active)", " (restart)", "Display", "Exit Game", "Exit to Menu", "Return to House", "Exit Game?",
     "Window", "Fullscreen", "Windowed", "Aspect Ratio", "Render", "Master",
     "Apply", "Defaults", "Back", "Apply changes?", "The game will restart.", "Apply display settings?",
     "Yes", "No", "Unsaved changes",
     "Controls", "Modern", "Oldschool"},
    {"de", "Sprache", " (aktiv)", " (Neustart)", "Anzeige", "Spiel beenden", "Zum Hauptmen\374", "Zur\374ck ins Haus", "Spiel beenden?",
     "Modus", "Vollbild", "Fenster", "Bildformat", "Aufl\366sung", "Gesamt",
     "Anwenden", "Standard", "Zur\374ck", "Anwenden?", "Spiel startet kurz neu.", "Anzeige anwenden?",
     "Ja", "Nein", "Nicht gespeichert",
     "Steuerung", "Modern", "Oldschool"},
    {"fr", "Langue", " (actif)", " (relancer)", "Affichage", "Quitter", "Retour au menu", "Retour \340 la maison", "Quitter le jeu ?",
     "Mode", "Plein \351cran", "Fen\352tre", "Format", "Rendu", "Global",
     "Appliquer", "D\351faut", "Retour", "Appliquer ?", "Le jeu va red\351marrer.", "Appliquer l'affichage ?",
     "Oui", "Non", "Non enregistr\351",
     "Commandes", "Moderne", "Oldschool"},
    {"es", "Idioma", " (activo)", " (reiniciar)", "Pantalla", "Salir", "Volver al men\372", "Volver a la casa", "\277Salir del juego?",
     "Modo", "Pant. comp.", "Ventana", "Formato", "Resol.", "General",
     "Aplicar", "Predet.", "Atr\341s", "\277Aplicar?", "El juego se reiniciar\341.", "\277Aplicar pantalla?",
     "S\355", "No", "Sin guardar",
     "Controles", "Moderno", "Oldschool"},
    {"it", "Lingua", " (attiva)", " (riavvio)", "Schermo", "Esci", "Torna al menu", "Torna a casa", "Uscire dal gioco?",
     "Schermo", "Intero", "Finestra", "Formato", "Risol.", "Generale",
     "Applica", "Predef.", "Indietro", "Applicare?", "Il gioco si riavvier\340.", "Applicare schermo?",
     "S\354", "No", "Non salvato",
     "Comandi", "Moderno", "Oldschool"},
};

static uint32_t display_menu;
/* The same panel as a child of Pause > Options (replaces the stock Vibration row). */
static uint32_t pause_display_menu;
static int pause_display_active;
static uint32_t language_menu;
static uint32_t pause_menu;
static uint32_t frontend_options_rows;
static uint32_t pause_controls_row_addr;
static uint32_t frontend_sound_rows;
static uint32_t pause_sound_rows;
static int controls_preset; /* 0 = Modern (default), 1 = Oldschool */
static int controls_preset_saved;
static char settings_path[1024];
static char sound_settings_path[1024];
static int sound_loaded;
static int sound_have_saved;
static int sound_seen_valid;
static uint32_t sound_saved[3]; /* speech, music, sfx (0..1024) */
static uint32_t sound_seen[3];
static uint32_t sound_master_pct = 60u; /* 0..100 */
static int sound_master_dirty;
static uint64_t sound_last_write_ms;
static int startup_scale, startup_aspect;
static int chosen_scale, chosen_aspect;
static unsigned startup_language, chosen_language;
static int window_mode = -1;

enum {
    STOCK_XACT_ENGINE    = CITH_VA_00267270,
    STOCK_VOL_SPEECH     = CITH_VA_00323750,
    STOCK_VOL_MUSIC      = CITH_VA_00323754,
    STOCK_VOL_SFX        = CITH_VA_00323758,
    STOCK_MIXER_SPEECH   = CITH_VA_00324EF0,
    STOCK_MIXER_MUSIC    = CITH_VA_00324EF4,
    STOCK_MIXER_SFX      = CITH_VA_00324EF8,
    STOCK_APPLY_VOLUMES  = CITH_VA_00012D10,
    STOCK_SAVE_MUSIC     = CITH_VA_002CE260,
    STOCK_SAVE_SFX       = CITH_VA_002CE262,
    STOCK_SAVE_SPEECH    = CITH_VA_002CE264,
    STOCK_DEFAULT_SPEECH = 0x300u,
    STOCK_DEFAULT_MUSIC  = 0x300u,
    STOCK_DEFAULT_SFX    = 0x400u,
    STOCK_VOL_MAX        = 1024u, /* stock uses 0x000..0x400 (defaults: 0x300, 0x300, 0x400) */
    STOCK_SLIDER_MAX     = 10u,
    SOUND_MASTER_MAX     = 100u,
    SOUND_MASTER_DEFAULT = 60u,
    RES_PRESET_COUNT     = 6,
    DROPDOWN_VISIBLE     = 4,
};

typedef struct {
    int code;
    int w16, h16;
    int w4,  h4;
    const char *tag;
} ResPreset;

static const ResPreset res_presets[RES_PRESET_COUNT] = {
    { 480,  854,  480,  640,  480, "SD"},
    { 720, 1280,  720,  960,  720, "HD"},
    {1080, 1920, 1080, 1440, 1080, "Full HD"},
    {1440, 2560, 1440, 1920, 1440, "2K"},
    {2160, 3840, 2160, 2880, 2160, "4K"},
    {4096, 4096, 2304, 3072, 2304, "True 4K"},
};

static int preset_index_from_config(int raw)
{
    for (int i = 0; i < RES_PRESET_COUNT; ++i)
        if (res_presets[i].code == raw)
            return i;
    /* Legacy 1..8 integer multipliers map cleanly onto the closest standard preset. */
    if (raw <= 1) return 0;
    if (raw == 2) return 2;
    if (raw == 3) return 3;
    return 4;
}

/* Custom Display Settings UI state */
enum {
    DISP_FOCUS_WINDOW = 0,
    DISP_FOCUS_ASPECT = 1,
    DISP_FOCUS_SCALE  = 2,
    DISP_FOCUS_APPLY  = 3,
    DISP_FOCUS_DEFAULTS = 4,
    DISP_FOCUS_BACK   = 5,
    DISP_FOCUS_COUNT  = 6,
};

static struct {
    int open;
    uint64_t last_tick_ms;
    int draft_window;
    int draft_aspect;
    int draft_scale;
    int focus;
    int dropdown_open;
    int dropdown_scroll; /* 0 .. RES_PRESET_COUNT - DROPDOWN_VISIBLE */
    int dropdown_sel;    /* 0 .. RES_PRESET_COUNT - 1 */
    int confirm_open;
    int confirm_yes;
    int want_return;
    int in_pause;        /* opened from Pause > Options: never relaunch the game */
} disp;

static int reopen_checked;
static int reopen_display_flag;

static void cith_setenv(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value && *value)
        setenv(name, value, 1);
    else
        unsetenv(name);
#endif
}

int cith_display_reopen_pending(void)
{
    if (!reopen_checked) {
        reopen_checked = 1;
        const char *env = getenv("CITH_REOPEN_MENU");
        if (env && strcmp(env, "display") == 0) {
            reopen_display_flag = 1;
            cith_setenv("CITH_REOPEN_MENU", NULL);
        }
    }
    return reopen_display_flag;
}

static void make_parent_dirs(const char *path)
{
    char buf[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof buf)
        return;
    memcpy(buf, path, n + 1);
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            if (p == buf + 2 && buf[1] == ':')
                continue;
            *p = '\0';
#ifdef _WIN32
            (void)_mkdir(buf);
#else
            (void)mkdir(buf, 0755);
#endif
            *p = saved;
        }
    }
}

static void init_sound_path(void)
{
    if (sound_settings_path[0])
        return;
    char base[1024];
    if (!recomp_settings_path(recomp_config_title_id(), base, sizeof base))
        return;
    size_t len = strlen(base);
    if (len >= 5 && strcmp(base + len - 5, ".conf") == 0 && len + 6 < sizeof sound_settings_path) {
        memcpy(sound_settings_path, base, len - 5);
        strcpy(sound_settings_path + len - 5, "_sound.conf");
    } else if (len + 11 < sizeof sound_settings_path) {
        snprintf(sound_settings_path, sizeof sound_settings_path, "%s_sound.conf", base);
    }
}

/* Perceptual loudness taper across 0..100%:
 *   0%   -> 0.0    (hard mute)
 *   1%   -> 0.005  (-46.0 dB, barely audible)
 *   30%  -> 0.145  (-16.8 dB, clearly audible low volume)
 *   50%  -> 0.328  ( -9.7 dB, perceptual half loudness)
 *   100% -> 1.0    (  0.0 dB) */
static float master_gain_for_percent(uint32_t pct)
{
    if (pct == 0u)
        return 0.0f;
    if (pct >= SOUND_MASTER_MAX)
        return 1.0f;
    float t = (float)(pct - 1u) / (float)(SOUND_MASTER_MAX - 1u);
    return 0.005f + 0.995f * powf(t, 1.6f);
}

static uint32_t master_sentinel_for_pct(uint32_t pct)
{
    if (pct == 0u)
        return 0u;
    if (pct >= SOUND_MASTER_MAX)
        return STOCK_SLIDER_MAX;
    return 5u;
}

static uint32_t vol_to_step(uint32_t v)
{
    uint32_t step = v / 102u;
    return step > STOCK_SLIDER_MAX ? STOCK_SLIDER_MAX : step;
}

static void sync_sound_menu_rows(uint32_t slot_addr)
{
    if (!slot_addr)
        return;
    GuestSoundRows *data = HLE_PTR(slot_addr);
    if (sound_have_saved) {
        data->rows[1].target = vol_to_step(sound_saved[1]); /* Music */
        data->rows[2].target = vol_to_step(sound_saved[2]); /* SFX */
        data->rows[3].target = vol_to_step(sound_saved[0]); /* Speech */
    }
    data->rows[4].target = master_sentinel_for_pct(sound_master_pct);
}

static void install_sound_master_row(uint32_t sound_menu, uint32_t *slot_addr)
{
    uint32_t orig_rows = HLE_MEM32(sound_menu);
    uint8_t orig_count = *(const uint8_t *)HLE_PTR(sound_menu + 4);
    if (!orig_rows || orig_count < 4u)
        return;
    if (!*slot_addr) {
        *slot_addr = xbox_HeapAlloc(sizeof(GuestSoundRows), 16);
        if (!*slot_addr)
            return;
    }
    GuestSoundRows *data = HLE_PTR(*slot_addr);
    uint32_t our_rows = *slot_addr + offsetof(GuestSoundRows, rows);
    if (orig_rows != our_rows)
        memcpy(data->rows, HLE_PTR(orig_rows), 4u * sizeof(GuestMenuRow));
    snprintf(data->master_label, sizeof data->master_label, "%s",
             languages[startup_language].master_label);
    snprintf(data->defaults_label, sizeof data->defaults_label, "%s",
             languages[startup_language].defaults);
    data->rows[4] = (GuestMenuRow){
        2u, 0u, *slot_addr + offsetof(GuestSoundRows, master_label),
        master_sentinel_for_pct(sound_master_pct),
    };
    data->rows[5] = (GuestMenuRow){
        MENU_CALLBACK, 0u, *slot_addr + offsetof(GuestSoundRows, defaults_label),
        STOCK_MENU_CALLBACK,
    };
    sync_sound_menu_rows(*slot_addr);
    HLE_MEM32(sound_menu) = our_rows;
    *(uint8_t *)HLE_PTR(sound_menu + 4) = 6u;
}

static void apply_sound_to_guest(const uint32_t v[3])
{
    HLE_MEM32(STOCK_VOL_SPEECH) = v[0];
    HLE_MEM32(STOCK_VOL_MUSIC)  = v[1];
    HLE_MEM32(STOCK_VOL_SFX)    = v[2];
    uint16_t music = (uint16_t)v[1], sfx = (uint16_t)v[2], speech = (uint16_t)v[0];
    memcpy(HLE_PTR(STOCK_SAVE_MUSIC),  &music,  sizeof music);
    memcpy(HLE_PTR(STOCK_SAVE_SFX),    &sfx,    sizeof sfx);
    memcpy(HLE_PTR(STOCK_SAVE_SPEECH), &speech, sizeof speech);
    if (HLE_MEM32(STOCK_XACT_ENGINE) != 0u &&
        (HLE_MEM32(STOCK_MIXER_SPEECH) != v[0] ||
         HLE_MEM32(STOCK_MIXER_MUSIC)  != v[1] ||
         HLE_MEM32(STOCK_MIXER_SFX)    != v[2])) {
        recomp_func_t fn = recomp_lookup(STOCK_APPLY_VOLUMES);
        if (fn) {
            const struct recomp_cpu cpu = g_cpu;
            const RecompXmm xmm0 = g_xmm0;
            g_esp -= 8u;
            HLE_MEM32(g_esp) = 0u;
            HLE_MEM32(g_esp + 4u) = 0u; /* fade = 0.0f -> immediate sub_000ECF00 */
            fn();
            g_cpu = cpu;
            g_xmm0 = xmm0;
        }
    }
}

static const char BINDINGS_MODERN[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:SPACE\", \"key:H\"],\n"
    "      \"x\": [\"pad:x\", \"key:Q\", \"key:J\", \"mouse:left\"],\n"
    "      \"y\": [\"pad:y\", \"key:E\", \"key:SHIFT\", \"key:CTRL\", \"key:K\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:L\", \"mouse:right\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"ltrigger\": [\"pad:lt\", \"key:TAB\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:W\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:S\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:A\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:D\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

/* Modern preset before E became the shown action key (no ltrigger); rewritten once when untouched. */
static const char BINDINGS_MODERN_LEGACY[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:SPACE\", \"key:H\"],\n"
    "      \"x\": [\"pad:x\", \"key:Q\", \"key:J\", \"mouse:left\"],\n"
    "      \"y\": [\"pad:y\", \"key:SHIFT\", \"key:CTRL\", \"key:E\", \"key:K\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:L\", \"mouse:right\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:W\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:S\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:A\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:D\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

/* Pre-Tab E-first variant emitted by earlier first_run_setup. */
static const char BINDINGS_MODERN_LEGACY_PRE_TAB[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:SPACE\", \"key:H\"],\n"
    "      \"x\": [\"pad:x\", \"key:Q\", \"key:J\", \"mouse:left\"],\n"
    "      \"y\": [\"pad:y\", \"key:E\", \"key:SHIFT\", \"key:CTRL\", \"key:K\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:L\", \"mouse:right\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:W\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:S\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:A\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:D\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

/* Pre-E variant that already had ltrigger. */
static const char BINDINGS_MODERN_LEGACY_TAB[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:SPACE\", \"key:H\"],\n"
    "      \"x\": [\"pad:x\", \"key:Q\", \"key:J\", \"mouse:left\"],\n"
    "      \"y\": [\"pad:y\", \"key:SHIFT\", \"key:CTRL\", \"key:E\", \"key:K\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:L\", \"mouse:right\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"ltrigger\": [\"pad:lt\", \"key:TAB\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:W\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:S\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:A\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:D\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

static const char BINDINGS_OLDSCHOOL[] =
    "{\n"
    "  \"controllers\": [{\n"
    "    \"port\": 1,\n"
    "    \"bindings\": {\n"
    "      \"a\": [\"pad:a\", \"key:A\", \"key:SPACE\", \"key:Z\"],\n"
    "      \"x\": [\"pad:x\", \"key:S\", \"key:ALT\"],\n"
    "      \"y\": [\"pad:y\", \"key:D\", \"key:SHIFT\"],\n"
    "      \"b\": [\"pad:b\", \"key:F\", \"key:CTRL\", \"key:X\"],\n"
    "      \"start\": [\"pad:start\", \"key:ESCAPE\"],\n"
    "      \"lstick_up\": [\"pad:ly+\", \"key:UP\"],\n"
    "      \"lstick_down\": [\"pad:ly-\", \"key:DOWN\"],\n"
    "      \"lstick_left\": [\"pad:lx-\", \"key:LEFT\"],\n"
    "      \"lstick_right\": [\"pad:lx+\", \"key:RIGHT\"]\n"
    "    }\n"
    "  }]\n"
    "}\n";

static void controls_labels_refresh(void)
{
    const MenuLocale *loc = &languages[startup_language];
    const char *mode = controls_preset ? loc->controls_oldschool : loc->controls_modern;
    if (frontend_options_rows) {
        GuestOptionsRows *opt = HLE_PTR(frontend_options_rows);
        snprintf(opt->controls_label, sizeof opt->controls_label, "%s: %s",
                 loc->controls_prefix, mode);
    }
    if (pause_menu) {
        GuestPauseMenu *pm = HLE_PTR(pause_menu);
        snprintf(pm->controls_label, sizeof pm->controls_label, "%s: %s",
                 loc->controls_prefix, mode);
    }
}

static int controls_bindings_path(char *target, size_t size)
{
    const char *env = getenv("RECOMP_INPUT_CONFIG");
    if (env && *env) {
        snprintf(target, size, "%s", env);
        return 1;
    }
    char user_dir[600];
    if (!recomp_config_user_dir(user_dir, sizeof user_dir) || !user_dir[0])
        return 0;
#ifdef _WIN32
    snprintf(target, size, "%s\\input_bindings.json", user_dir);
#else
    snprintf(target, size, "%s/input_bindings.json", user_dir);
#endif
    return 1;
}

static int controls_bindings_exists(void)
{
    char target[1024];
    if (!controls_bindings_path(target, sizeof target))
        return 0;
    FILE *f = fopen(target, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

static int controls_file_is_legacy_modern(void)
{
    char target[1024], data[sizeof BINDINGS_MODERN_LEGACY_TAB + 1];
    if (!controls_bindings_path(target, sizeof target))
        return 0;
    FILE *f = fopen(target, "rb");
    if (!f)
        return 0;
    const size_t n = fread(data, 1, sizeof data, f);
    fclose(f);
    return (n == sizeof BINDINGS_MODERN_LEGACY - 1 && memcmp(data, BINDINGS_MODERN_LEGACY, n) == 0) ||
           (n == sizeof BINDINGS_MODERN_LEGACY_PRE_TAB - 1 && memcmp(data, BINDINGS_MODERN_LEGACY_PRE_TAB, n) == 0) ||
           (n == sizeof BINDINGS_MODERN_LEGACY_TAB - 1 && memcmp(data, BINDINGS_MODERN_LEGACY_TAB, n) == 0);
}

static int write_controls_bindings(int preset)
{
    char target[1024];
    if (!controls_bindings_path(target, sizeof target))
        return 0;
    make_parent_dirs(target);
    FILE *f = fopen(target, "wb");
    if (!f)
        return 0;
    const char *json = preset ? BINDINGS_OLDSCHOOL : BINDINGS_MODERN;
    size_t len = strlen(json);
    int ok = fwrite(json, 1, len, f) == len;
    if (fclose(f) != 0)
        ok = 0;
    return ok;
}

static void write_sound_settings(int include_stock, const uint32_t v[3], uint32_t master_pct)
{
    init_sound_path();
    if (!sound_settings_path[0])
        return;
    make_parent_dirs(sound_settings_path);
    FILE *f = fopen(sound_settings_path, "wb");
    if (!f)
        return;
    if (include_stock)
        fprintf(f, "speech = %u\nmusic = %u\nsfx = %u\n", v[0], v[1], v[2]);
    fprintf(f, "master_pct = %u\n", master_pct);
    fprintf(f, "controls = %s\n", controls_preset ? "oldschool" : "modern");
    fclose(f);
    controls_preset_saved = 1;
    sound_master_dirty = 0;
    sound_last_write_ms = GetTickCount64();
}

static void toggle_controls_preset(void)
{
    controls_preset = controls_preset ? 0 : 1;
    if (write_controls_bindings(controls_preset))
        recomp_bindings_reload();
    controls_labels_refresh();
    write_sound_settings(sound_have_saved, sound_saved, sound_master_pct);
}

static void load_sound_settings_once(void)
{
    if (sound_loaded)
        return;
    sound_loaded = 1;
    init_sound_path();
    if (!sound_settings_path[0]) {
        recomp_audio_output_set_master_gain(master_gain_for_percent(sound_master_pct));
        return;
    }
    FILE *f = fopen(sound_settings_path, "rb");
    if (!f) {
        recomp_audio_output_set_master_gain(master_gain_for_percent(sound_master_pct));
        /* First launch with Controls preset support: default to Modern unless RECOMP_INPUT_CONFIG overrides. */
        const char *env = getenv("RECOMP_INPUT_CONFIG");
        if (!env || !*env) {
            if (write_controls_bindings(0))
                recomp_bindings_reload();
        }
        return;
    }
    uint32_t v[3] = {STOCK_DEFAULT_SPEECH, STOCK_DEFAULT_MUSIC, STOCK_DEFAULT_SFX};
    uint32_t master_pct = SOUND_MASTER_DEFAULT;
    int got_pct = 0;
    int got = 0;
    int got_controls = 0;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        unsigned val = 0;
        char mode_str[32];
        if (sscanf(line, "speech = %u", &val) == 1 && val <= STOCK_VOL_MAX) {
            v[0] = val;
            got |= 1;
        } else if (sscanf(line, "music = %u", &val) == 1 && val <= STOCK_VOL_MAX) {
            v[1] = val;
            got |= 2;
        } else if (sscanf(line, "sfx = %u", &val) == 1 && val <= STOCK_VOL_MAX) {
            v[2] = val;
            got |= 4;
        } else if (sscanf(line, "master_pct = %u", &val) == 1 && val <= SOUND_MASTER_MAX) {
            master_pct = val;
            got_pct = 1;
        } else if (!got_pct && sscanf(line, "master = %u", &val) == 1 && val <= STOCK_SLIDER_MAX) {
            master_pct = val * 10u;
        } else if (sscanf(line, "controls = %31s", mode_str) == 1) {
            controls_preset = (strcmp(mode_str, "oldschool") == 0) ? 1 : 0;
            got_controls = 1;
        }
    }
    fclose(f);
    controls_preset_saved = got_controls;
    sound_master_pct = master_pct;
    recomp_audio_output_set_master_gain(master_gain_for_percent(sound_master_pct));
    if (got == 7) {
        memcpy(sound_saved, v, sizeof sound_saved);
        sound_have_saved = 1;
        apply_sound_to_guest(sound_saved);
    }
    const char *env = getenv("RECOMP_INPUT_CONFIG");
    if (!env || !*env) {
        /* Never clobber customized bindings; write only when missing or matching an untouched legacy preset. */
        if (!controls_bindings_exists() || (!controls_preset && controls_file_is_legacy_modern())) {
            if (write_controls_bindings(controls_preset))
                recomp_bindings_reload();
        }
        if (!got_controls)
            write_sound_settings(sound_have_saved, sound_saved, sound_master_pct);
    } else if (!controls_preset && controls_file_is_legacy_modern()) {
        /* An explicit config file keeps user edits; only the untouched old Modern preset moves to E. */
        if (write_controls_bindings(0))
            recomp_bindings_reload();
    }
}

static void apply_master_percent(uint32_t pct, int flush_now)
{
    if (pct > SOUND_MASTER_MAX)
        pct = SOUND_MASTER_MAX;
    sound_master_pct = pct;
    recomp_audio_output_set_master_gain(master_gain_for_percent(sound_master_pct));
    sync_sound_menu_rows(frontend_sound_rows);
    sync_sound_menu_rows(pause_sound_rows);
    sound_master_dirty = 1;
    if (flush_now || GetTickCount64() - sound_last_write_ms >= 150u)
        write_sound_settings(sound_have_saved, sound_saved, sound_master_pct);
}

void cith_sound_reset_defaults(void)
{
    load_sound_settings_once();
    sound_saved[0] = STOCK_DEFAULT_SPEECH;
    sound_saved[1] = STOCK_DEFAULT_MUSIC;
    sound_saved[2] = STOCK_DEFAULT_SFX;
    sound_have_saved = 1;
    memcpy(sound_seen, sound_saved, sizeof sound_seen);
    sound_seen_valid = 1;
    sound_master_pct = SOUND_MASTER_DEFAULT;
    recomp_audio_output_set_master_gain(master_gain_for_percent(sound_master_pct));
    apply_sound_to_guest(sound_saved);
    sync_sound_menu_rows(frontend_sound_rows);
    sync_sound_menu_rows(pause_sound_rows);
    write_sound_settings(1, sound_saved, sound_master_pct);
}

uint32_t cith_sound_master_percent(void)
{
    load_sound_settings_once();
    return sound_master_pct;
}

void cith_sound_master_set_percent(uint32_t pct)
{
    load_sound_settings_once();
    apply_master_percent(pct, 1);
}

void cith_sound_master_set_percent_live(uint32_t pct)
{
    load_sound_settings_once();
    if (pct > SOUND_MASTER_MAX)
        pct = SOUND_MASTER_MAX;
    if (pct != sound_master_pct)
        apply_master_percent(pct, 0);
}

/* ---- 2D Vector UI Primitives (shared by Master slider & Display menu) ---- */

typedef struct {
    float x, y, z, rhw;
    uint32_t color;
} UiVertex;

static void ui_push_rect(UiVertex *verts, unsigned *count, unsigned cap,
                         float x, float y, float w, float h, uint32_t color)
{
    if (w <= 0.0f || h <= 0.0f || *count + 6 > cap)
        return;
    const UiVertex a = {x, y, 0.0f, 1.0f, color};
    const UiVertex b = {x + w, y, 0.0f, 1.0f, color};
    const UiVertex c = {x, y + h, 0.0f, 1.0f, color};
    const UiVertex d = {x + w, y + h, 0.0f, 1.0f, color};
    UiVertex *out = verts + *count;
    out[0] = a; out[1] = b; out[2] = c;
    out[3] = b; out[4] = d; out[5] = c;
    *count += 6;
}

static void ui_push_tri(UiVertex *verts, unsigned *count, unsigned cap,
                        float x0, float y0, float x1, float y1, float x2, float y2, uint32_t color)
{
    if (*count + 3 > cap)
        return;
    UiVertex *out = verts + *count;
    out[0] = (UiVertex){x0, y0, 0.0f, 1.0f, color};
    out[1] = (UiVertex){x1, y1, 0.0f, 1.0f, color};
    out[2] = (UiVertex){x2, y2, 0.0f, 1.0f, color};
    *count += 3;
}

static void ui_push_frame(UiVertex *verts, unsigned *count, unsigned cap,
                          float x, float y, float w, float h, float border_w,
                          uint32_t fill, uint32_t border)
{
    ui_push_rect(verts, count, cap, x, y, w, h, border);
    ui_push_rect(verts, count, cap, x + border_w, y + border_w,
                 w - 2.0f * border_w, h - 2.0f * border_w, fill);
}

static void ui_draw_verts(UiVertex *verts, unsigned count)
{
    if (!count)
        return;
    IDirect3DDevice8 *dev = hle_d3d8_shadow_device();
    if (!dev || hle_d3d8_interp_rec || hle_d3d8_defer_on())
        return;
    hle_d3d8_push_constants_sync();
    hle_d3d8_shadow_apply_states(dev);
    const IDirect3DDevice8Vtbl *ops = dev->lpVtbl;
    D3DVIEWPORT8 vp;
    DWORD vs, ps;
    if (FAILED(ops->GetViewport(dev, &vp)) ||
        FAILED(ops->GetVertexShader(dev, &vs)) ||
        FAILED(ops->GetPixelShader(dev, &ps)))
        return;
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

    const float sx = (float)vp.Width / 640.0f;
    const float sy = (float)vp.Height / 480.0f;
    for (unsigned i = 0; i < count; ++i) {
        verts[i].x = vp.X + verts[i].x * sx;
        verts[i].y = vp.Y + verts[i].y * sy;
    }

    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        ops->SetRenderState(dev, render[i].state, render[i].value);
    for (unsigned i = 0; i < sizeof texture / sizeof texture[0]; ++i)
        ops->SetTextureStageState(dev, 0, texture[i].state, texture[i].value);
    ops->SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    ops->SetPixelShader(dev, 0);
    ops->SetVertexShader(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    ops->DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, count / 3, verts, sizeof(UiVertex));
    ops->SetVertexShader(dev, vs);
    ops->SetPixelShader(dev, ps);
    ops->SetTextureStageState(dev, 1, D3DTSS_COLOROP, stage1);
    for (unsigned i = 0; i < sizeof texture / sizeof texture[0]; ++i)
        ops->SetTextureStageState(dev, 0, texture[i].state, texture[i].old);
    for (unsigned i = 0; i < sizeof render / sizeof render[0]; ++i)
        ops->SetRenderState(dev, render[i].state, render[i].old);
}

static unsigned ui_text_width(const char *text)
{
    unsigned width = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p)
        width += *(const uint8_t *)HLE_PTR(BMPFONT_ADDR + *p * BMPFONT_GLYPH_STRIDE + BMPFONT_GLYPH_ADVANCE);
    return width;
}

static void ui_queue_text(const char *text, int x, int y, float scale,
                          uint8_t r, uint8_t g, uint8_t b)
{
    const unsigned n = (unsigned)strlen(text);
    if (!n)
        return;
    const struct recomp_cpu cpu = g_cpu;
    DisplayTextStyle old;
    DisplayTextStyle style = {
        .x = (int16_t)x,
        .y = (int16_t)y,
        .flags = FONT_FLAG_SCALED | FONT_FLAG_SHADOW,
        .depth = 1,
        .scale = scale,
        .rgba = {r, g, b, 255},
        .font = 1,
    };
    memcpy(&old, HLE_PTR(FONT_STYLE_ADDR), sizeof old);
    memcpy(HLE_PTR(FONT_STYLE_ADDR), &style, sizeof style);
    g_esp -= 16u + ((n + 4u) & ~3u);
    HLE_MEM32(g_esp) = CITH_VA_000CFE3F;
    HLE_ARG(0) = g_esp + 16u;
    HLE_ARG(1) = n;
    HLE_ARG(2) = n;
    memcpy(HLE_PTR(g_esp + 16u), text, n + 1u);
    hle_original_CITH_MenuQueueText();
    g_cpu = cpu;
    memcpy(HLE_PTR(FONT_STYLE_ADDR), &old, sizeof old);
}

static void ui_queue_text_centered(const char *text, float cx, float cy,
                                   float max_w, float scale,
                                   uint8_t r, uint8_t g, uint8_t b)
{
    unsigned px = ui_text_width(text);
    if (px && (float)px * scale > max_w)
        scale = max_w / (float)px;
    int x = (int)(cx - (float)px * scale * 0.5f);
    int y = (int)(cy - 6.0f - scale * 12.0f);
    ui_queue_text(text, x, y, scale, r, g, b);
}

static void ui_queue_text_left(const char *text, float lx, float cy,
                               float max_w, float scale,
                               uint8_t r, uint8_t g, uint8_t b)
{
    unsigned px = ui_text_width(text);
    if (px && (float)px * scale > max_w)
        scale = max_w / (float)px;
    int y = (int)(cy - 6.0f - scale * 12.0f);
    ui_queue_text(text, (int)lx, y, scale, r, g, b);
}

static struct {
    int active;
    float x0, x1, y, height;
    int selected;
} pending_master_slider;

void cith_sound_slider_draw_master(float x0, float x1, float y, float height, int selected)
{
    if (!(x1 > x0) || !(height > 0.0f))
        return;
    pending_master_slider.active = 1;
    pending_master_slider.x0 = x0;
    pending_master_slider.x1 = x1;
    pending_master_slider.y = y;
    pending_master_slider.height = height;
    pending_master_slider.selected = selected;
}

void cith_sound_slider_flush_master(void)
{
    if (!pending_master_slider.active)
        return;
    pending_master_slider.active = 0;
    const float x0 = pending_master_slider.x0;
    const float x1 = pending_master_slider.x1;
    const float y = pending_master_slider.y;
    const float height = pending_master_slider.height;
    const int selected = pending_master_slider.selected;

    const float cy = y + height * 0.52f;
    const float span = x1 - x0;
    const float frac = (float)sound_master_pct / (float)SOUND_MASTER_MAX;
    const float knob_x = x0 + span * frac;
    float knob_h = height * 0.72f;
    if (knob_h < 12.0f) knob_h = 12.0f;
    if (knob_h > 20.0f) knob_h = 20.0f;

    const uint32_t border_col = 0xFF141218u;
    const uint32_t track_col  = 0xFF423C36u;
    const uint32_t fill_col   = selected ? 0xFFFFD83Bu : 0xFFD4A22Au;
    const uint32_t knob_col   = selected ? 0xFFFFF8DCu : 0xFFFFD040u;

    UiVertex verts[6 * 5];
    unsigned count = 0;
    ui_push_rect(verts, &count, 30, x0 - 1.0f, cy - 3.0f, span + 2.0f, 6.0f, border_col);
    ui_push_rect(verts, &count, 30, x0,        cy - 2.0f, span,        4.0f, track_col);
    if (knob_x > x0)
        ui_push_rect(verts, &count, 30, x0,    cy - 2.0f, knob_x - x0, 4.0f, fill_col);
    ui_push_rect(verts, &count, 30, knob_x - 3.0f, cy - knob_h * 0.5f - 1.0f, 6.0f, knob_h + 2.0f, border_col);
    ui_push_rect(verts, &count, 30, knob_x - 2.0f, cy - knob_h * 0.5f,        4.0f, knob_h,        knob_col);
    ui_draw_verts(verts, count);
}

void cith_sound_master_step(int delta)
{
    load_sound_settings_once();
    int next = (int)sound_master_pct + delta;
    if (next < 0)
        next = 0;
    if (next > (int)SOUND_MASTER_MAX)
        next = (int)SOUND_MASTER_MAX;
    if ((uint32_t)next != sound_master_pct)
        apply_master_percent((uint32_t)next, 0);
}

void cith_sound_settings_tick(int editing)
{
    load_sound_settings_once();
    int have_xact = HLE_MEM32(STOCK_XACT_ENGINE) != 0u;
    uint32_t cur[3] = {
        HLE_MEM32(have_xact ? STOCK_MIXER_SPEECH : STOCK_VOL_SPEECH),
        HLE_MEM32(have_xact ? STOCK_MIXER_MUSIC  : STOCK_VOL_MUSIC),
        HLE_MEM32(have_xact ? STOCK_MIXER_SFX    : STOCK_VOL_SFX),
    };
    int cur_valid = (cur[0] <= STOCK_VOL_MAX && cur[1] <= STOCK_VOL_MAX && cur[2] <= STOCK_VOL_MAX);
    if (editing) {
        const uint32_t sentinel = master_sentinel_for_pct(sound_master_pct);
        uint32_t slots[2] = {frontend_sound_rows, pause_sound_rows};
        for (int i = 0; i < 2; ++i) {
            if (!slots[i])
                continue;
            GuestSoundRows *data = HLE_PTR(slots[i]);
            uint32_t target = data->rows[4].target;
            if (target <= STOCK_SLIDER_MAX && target != sentinel) {
                int delta = (int)target - (int)sentinel;
                int next = (int)sound_master_pct + delta;
                if (next < 0) next = 0;
                if (next > (int)SOUND_MASTER_MAX) next = (int)SOUND_MASTER_MAX;
                apply_master_percent((uint32_t)next, 1);
                break;
            }
        }
        int stock_changed = 0;
        if (cur_valid) {
            if (!sound_seen_valid) {
                memcpy(sound_seen, cur, sizeof sound_seen);
                sound_seen_valid = 1;
            } else if (cur[0] != sound_seen[0] || cur[1] != sound_seen[1] || cur[2] != sound_seen[2]) {
                memcpy(sound_seen, cur, sizeof sound_seen);
                memcpy(sound_saved, cur, sizeof sound_saved);
                sound_have_saved = 1;
                apply_sound_to_guest(sound_saved);
                stock_changed = 1;
            }
        }
        if (stock_changed) {
            write_sound_settings(1, sound_saved, sound_master_pct);
        } else if (sound_master_dirty && GetTickCount64() - sound_last_write_ms >= 150u) {
            write_sound_settings(sound_have_saved, sound_saved, sound_master_pct);
        }
        return;
    }
    if (sound_master_dirty)
        write_sound_settings(sound_have_saved, sound_saved, sound_master_pct);
    if (sound_have_saved) {
        int drift = (HLE_MEM32(STOCK_VOL_SPEECH) != sound_saved[0] ||
                     HLE_MEM32(STOCK_VOL_MUSIC)  != sound_saved[1] ||
                     HLE_MEM32(STOCK_VOL_SFX)    != sound_saved[2] ||
                     (have_xact && (HLE_MEM32(STOCK_MIXER_SPEECH) != sound_saved[0] ||
                                    HLE_MEM32(STOCK_MIXER_MUSIC)  != sound_saved[1] ||
                                    HLE_MEM32(STOCK_MIXER_SFX)    != sound_saved[2])));
        if (drift) {
            apply_sound_to_guest(sound_saved);
            memcpy(sound_seen, sound_saved, sizeof sound_seen);
            sound_seen_valid = 1;
        }
    } else if (!sound_seen_valid && cur_valid) {
        memcpy(sound_seen, cur, sizeof sound_seen);
        sound_seen_valid = 1;
    }
    sync_sound_menu_rows(frontend_sound_rows);
    sync_sound_menu_rows(pause_sound_rows);
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_PauseMenuInit(void);
void __real_hle_CITH_PauseMenuInit(void);
HLE_EXPORT(CITH_PauseMenuInit) { __wrap_hle_CITH_PauseMenuInit(); }
void __real_hle_CITH_PauseMenuInit(void)
#else
HLE_EXPORT(CITH_PauseMenuInit)
#endif
{
    cith_sound_settings_tick(0);
    HLE_CALL_ORIGINAL(CITH_PauseMenuInit);

    uint32_t root = HLE_MEM32(hle_var_CITH_PauseMenuTable);
    uint32_t rows = HLE_MEM32(hle_var_CITH_PauseRootRows);
    if (!root || !rows || HLE_MEM32(root) != rows)
        return;
    if (!pause_menu)
        pause_menu = xbox_HeapAlloc(sizeof(GuestPauseMenu), 16);
    if (!pause_menu)
        return;

    GuestPauseMenu *data = HLE_PTR(pause_menu);
    const MenuLocale *locale = &languages[startup_language];
    snprintf(data->exit_to_menu, sizeof data->exit_to_menu, "%s", locale->exit_to_menu);
    snprintf(data->return_to_house, sizeof data->return_to_house, "%s", locale->return_to_house);
    snprintf(data->exit_game, sizeof data->exit_game, "%s", locale->exit_game);
    snprintf(data->exit_prompt, sizeof data->exit_prompt, "%s", locale->exit_prompt);
    snprintf(data->exit_label, sizeof data->exit_label, "Exit");
    const char *ret_str = "Return";
    uint32_t opt_rows_tmp = HLE_MEM32(root + PAUSE_OPTIONS_OFFSET);
    if (opt_rows_tmp && HLE_MEM32(opt_rows_tmp + 8))
        ret_str = (const char *)HLE_PTR(HLE_MEM32(opt_rows_tmp + 8));
    snprintf(data->return_label, sizeof data->return_label, "%s", ret_str);
    memcpy(data->rows, HLE_PTR(rows), PAUSE_EXIT_ROW * sizeof(GuestMenuRow));
    uint32_t stock_exit_menu_target = data->rows[PAUSE_EXIT_TO_MENU_ROW].target;
    memcpy(data->confirm, HLE_PTR(root + PAUSE_RETURN_TO_HOUSE_CONFIRM_OFFSET), sizeof data->confirm);
    data->confirm[2] = pause_menu + offsetof(GuestPauseMenu, exit_prompt);
    data->rows[PAUSE_RETURN_TO_HOUSE_ROW].text = pause_menu + offsetof(GuestPauseMenu, return_to_house);
    HLE_MEM32(data->rows[PAUSE_RETURN_TO_HOUSE_ROW].target + 8) = data->rows[PAUSE_RETURN_TO_HOUSE_ROW].text;
    if (stock_exit_menu_target)
        HLE_MEM32(stock_exit_menu_target + 8) = pause_menu + offsetof(GuestPauseMenu, exit_to_menu);

    /* Consolidate Exit to Menu & Exit Game into an "Exit" submenu so Row 6 is free for "Lobby Settings". */
    uint32_t exit_menu_va = pause_menu + offsetof(GuestPauseMenu, exit_menu);
    uint32_t exit_rows_va = pause_menu + offsetof(GuestPauseMenu, exit_rows);
    uint32_t confirm_va = pause_menu + offsetof(GuestPauseMenu, confirm);
    memcpy(data->exit_menu, HLE_PTR(root), sizeof data->exit_menu);
    data->exit_menu[0] = exit_rows_va;
    data->exit_menu[1] = 3;
    data->exit_menu[2] = pause_menu + offsetof(GuestPauseMenu, exit_label);
    data->exit_menu[8] = 0;
    data->exit_menu[11] = 0;
    data->exit_menu[12] = root;
    data->exit_rows[0] = (GuestMenuRow){MENU_RETURN, 0,
        pause_menu + offsetof(GuestPauseMenu, return_label), root};
    data->exit_rows[1] = (GuestMenuRow){MENU_OPEN_CHILD, 0,
        pause_menu + offsetof(GuestPauseMenu, exit_to_menu), stock_exit_menu_target};
    data->exit_rows[2] = (GuestMenuRow){MENU_OPEN_CHILD, 0,
        pause_menu + offsetof(GuestPauseMenu, exit_game), confirm_va};
    if (stock_exit_menu_target)
        HLE_MEM32(stock_exit_menu_target + 0x30) = exit_menu_va;
    data->confirm[12] = exit_menu_va;

    data->rows[PAUSE_EXIT_TO_MENU_ROW] = (GuestMenuRow){MENU_CALLBACK, 3, 0, 0};
    data->rows[PAUSE_EXIT_ROW] = (GuestMenuRow){MENU_OPEN_CHILD, 0,
        pause_menu + offsetof(GuestPauseMenu, exit_label), exit_menu_va};

    /* Stock pause callbacks also access the row array via its global alias. */
    HLE_MEM32(root) = HLE_MEM32(hle_var_CITH_PauseRootRows) = pause_menu + offsetof(GuestPauseMenu, rows);
    *(uint8_t *)HLE_PTR(root + 4) = PAUSE_EXIT_ROW + 1;
    install_sound_master_row(root + 0xd0, &pause_sound_rows);

    /* Replace Pause Options row 3 (unused stock Screen Align) with Controls preset toggle. */
    uint32_t pause_options = root + PAUSE_OPTIONS_OFFSET;
    uint32_t opt_rows = HLE_MEM32(pause_options);
    uint8_t opt_count = *(const uint8_t *)HLE_PTR(pause_options + 4);
    if (opt_rows && opt_count > PAUSE_OPTIONS_CONTROLS_ROW) {
        GuestMenuRow *prows = HLE_PTR(opt_rows);
        prows[PAUSE_OPTIONS_CONTROLS_ROW] = (GuestMenuRow){
            MENU_CALLBACK, 0u,
            pause_menu + offsetof(GuestPauseMenu, controls_label),
            STOCK_MENU_CALLBACK,
        };
        pause_controls_row_addr = opt_rows + PAUSE_OPTIONS_CONTROLS_ROW * sizeof(GuestMenuRow);
    }
    /* Pause > Options reads Return, Sound Options, Display, Controls on both platforms: the stock
     * Vibration row opens the Display panel, built on the pause Options menu's own handlers. */
    if (opt_rows && opt_count > PAUSE_OPTIONS_DISPLAY_ROW) {
        display_settings_init();
        if (!pause_display_menu)
            pause_display_menu = xbox_HeapAlloc(sizeof(GuestDisplayMenu), 16);
        if (pause_display_menu) {
            GuestMenuRow *prows = HLE_PTR(opt_rows);
            GuestDisplayMenu *panel = HLE_PTR(pause_display_menu);
            memcpy(panel->menu, HLE_PTR(pause_options), sizeof panel->menu);
            panel->menu[0] = pause_display_menu + offsetof(GuestDisplayMenu, rows);
            panel->menu[1] = 1;        /* single Return row; the panel draws its own controls */
            panel->menu[2] = pause_display_menu + offsetof(GuestDisplayMenu, title);
            panel->menu[8] = 0;
            panel->menu[11] = 0;
            panel->menu[12] = pause_options;
            snprintf(panel->title, sizeof panel->title, "%s", languages[startup_language].display_title);
            panel->rows[0] = prows[0];
            panel->rows[0].action = MENU_RETURN;
            panel->rows[0].target = pause_options;
            prows[PAUSE_OPTIONS_DISPLAY_ROW] = (GuestMenuRow){MENU_OPEN_CHILD, 0, panel->menu[2], pause_display_menu};
        }
    }
    controls_labels_refresh();
}

int cith_pause_exit_is_active(uint32_t menu)
{
    return pause_menu && menu == pause_menu + offsetof(GuestPauseMenu, confirm);
}

int cith_pause_exit_submenu_is_active(uint32_t menu)
{
    return pause_menu && menu == pause_menu + offsetof(GuestPauseMenu, exit_menu);
}

static void read_settings(RecompSettings *settings)
{
    if (settings_path[0])
        recomp_settings_read(settings_path, settings);
    else
        recomp_settings_defaults(settings);
}

static void language_labels(void)
{
    GuestLanguageMenu *data = HLE_PTR(language_menu);
    for (unsigned i = 0; i < LANGUAGE_COUNT; ++i) {
        const char *status = i == startup_language ? languages[startup_language].active :
                             i == chosen_language ? languages[startup_language].restart : "";
        snprintf(data->labels[i], sizeof data->labels[i], "%s%s", cith_language_name(languages[i].code), status);
    }
}

static void init_language_menu(uint32_t options, GuestMenuRow *rows)
{
#if CITH_IS_XBOX_NTSC
    (void)options;
    rows[FRONT_SCREEN_ALIGN_ROW].hidden = 1u;
    return;
#endif
    if (!language_menu) {
        language_menu = xbox_HeapAlloc(sizeof(GuestLanguageMenu), 16);
        if (!language_menu)
            return;
    }

    GuestLanguageMenu *data = HLE_PTR(language_menu);
    memcpy(data->menu, HLE_PTR(options), sizeof data->menu);
    data->menu[0] = language_menu + offsetof(GuestLanguageMenu, rows);
    data->menu[1] = 1 + LANGUAGE_COUNT;
    data->menu[2] = language_menu + offsetof(GuestLanguageMenu, title);
    data->menu[8] = 0;                 /* no stock option rollback on exit */
    data->menu[11] = 0;
    data->menu[12] = options;
    snprintf(data->title, sizeof data->title, "%s", languages[startup_language].language_title);
    data->rows[0] = rows[0];           /* localized stock Return action */
    data->rows[0].action = MENU_RETURN;
    data->rows[0].target = options;
    for (unsigned i = 0; i < LANGUAGE_COUNT; ++i) {
        uint32_t label = language_menu + offsetof(GuestLanguageMenu, labels) + i * sizeof data->labels[0];
        data->rows[i + 1] = (GuestMenuRow){MENU_CALLBACK, 0, label, STOCK_MENU_CALLBACK};
    }
    language_labels();
    rows[FRONT_SCREEN_ALIGN_ROW] = (GuestMenuRow){MENU_OPEN_CHILD, 0, data->menu[2], language_menu};
}

int cith_language_menu_is_active(uint32_t menu)
{
    return language_menu && menu == language_menu;
}

/* ---- Display Settings Custom UI ---- */

static void format_resolution(int aspect_wide, int idx, char *out, size_t cap)
{
    if (idx < 0) idx = 0;
    if (idx >= RES_PRESET_COUNT) idx = RES_PRESET_COUNT - 1;
    const ResPreset *p = &res_presets[idx];
    snprintf(out, cap, "%dx%d (%s)", aspect_wide ? p->w16 : p->w4,
             aspect_wide ? p->h16 : p->h4, p->tag);
}

static int display_has_changes(void)
{
    int cur_win = window_mode > 0 ? 1 : 0;
    return disp.draft_window != cur_win ||
           disp.draft_aspect != chosen_aspect ||
           disp.draft_scale != chosen_scale;
}

static int display_needs_restart(void)
{
    if (disp.in_pause)
        return 0;
    return disp.draft_aspect != startup_aspect ||
           disp.draft_scale != startup_scale;
}

static void display_sync_draft(void)
{
    int cur = recomp_desktop_window_mode(-1);
    if (cur >= 0)
        window_mode = cur;
    disp.draft_window = window_mode > 0 ? 1 : 0;
    disp.draft_aspect = chosen_aspect ? 1 : 0;
    disp.draft_scale = (chosen_scale >= 0 && chosen_scale < RES_PRESET_COUNT) ? chosen_scale : 2;
    disp.focus = DISP_FOCUS_ASPECT;
    disp.dropdown_open = 0;
    disp.dropdown_sel = disp.draft_scale;
    disp.dropdown_scroll = disp.draft_scale;
    if (disp.dropdown_scroll > RES_PRESET_COUNT - DROPDOWN_VISIBLE)
        disp.dropdown_scroll = RES_PRESET_COUNT - DROPDOWN_VISIBLE;
    if (disp.dropdown_scroll < 0)
        disp.dropdown_scroll = 0;
    disp.confirm_open = 0;
    disp.confirm_yes = 1;
    disp.want_return = 0;
    disp.open = 1;
}

static void display_ensure_scroll_visible(void)
{
    int idx = disp.dropdown_sel;
    if (idx < disp.dropdown_scroll)
        disp.dropdown_scroll = idx;
    if (idx >= disp.dropdown_scroll + DROPDOWN_VISIBLE)
        disp.dropdown_scroll = idx - DROPDOWN_VISIBLE + 1;
    if (disp.dropdown_scroll < 0)
        disp.dropdown_scroll = 0;
    if (disp.dropdown_scroll > RES_PRESET_COUNT - DROPDOWN_VISIBLE)
        disp.dropdown_scroll = RES_PRESET_COUNT - DROPDOWN_VISIBLE;
}

static void display_apply_confirmed(void)
{
    RecompSettings next;
    read_settings(&next);
    next.fullscreen = disp.draft_window ? 1 : 0;
    recomp_settings_set_widescreen(&next, disp.draft_aspect ? 1 : 0);
    int idx = disp.draft_scale;
    if (idx < 0 || idx >= RES_PRESET_COUNT) idx = 2;
    next.resolution_scale = res_presets[idx].code;

    int needs_restart = display_needs_restart();
    if (settings_path[0] && !recomp_settings_write(settings_path, &next)) {
        fprintf(stderr, "[CITH] could not save display options\n");
    } else {
        chosen_aspect = next.widescreen;
        chosen_scale = idx;
    }

    if (!needs_restart) {
        /* In game (Pause > Options) the aspect ratio changes in place, like the window mode. The render
         * size is saved for the next start: the device creates its scene and depth targets once and
         * hands them to the game as its back buffer and depth surface. */
        if (disp.draft_aspect != startup_aspect) {
            cith_setenv("RECOMP_WIDESCREEN", disp.draft_aspect ? "1" : "0");
            cith_widescreen_set_live(disp.draft_aspect);
            startup_aspect = disp.draft_aspect;
        }
        int cur = recomp_desktop_window_mode(-1);
        if (cur >= 0 && cur != disp.draft_window) {
            int res = recomp_desktop_window_mode(disp.draft_window);
            if (res >= 0)
                window_mode = res;
        }
        disp.confirm_open = 0;
        return;
    }

    /* Flush sound config before restarting so nothing is lost. */
    if (sound_master_dirty)
        write_sound_settings(sound_have_saved, sound_saved, sound_master_pct);

    /* Clear any launch-time env overrides so the new process reads the saved file
     * and starts a fresh embedded co-op lobby instead of inheriting mem:// paths. */
    cith_setenv("RECOMP_WIDESCREEN", NULL);
    cith_setenv("RECOMP_RES_SCALE", NULL);
    if (getenv("CITH_PAL_LOBBY_DIR") && strncmp(getenv("CITH_PAL_LOBBY_DIR"), "mem://", 6) == 0)
        cith_setenv("CITH_PAL_LOBBY_DIR", NULL);
    if (getenv("CITH_XBOX_LOBBY_DIR") && strncmp(getenv("CITH_XBOX_LOBBY_DIR"), "mem://", 6) == 0)
        cith_setenv("CITH_XBOX_LOBBY_DIR", NULL);
    if (getenv("CITH_SESSION_DIR") && strncmp(getenv("CITH_SESSION_DIR"), "mem://", 6) == 0) {
        cith_setenv("CITH_SESSION_DIR", NULL);
        cith_setenv("CITH_SESSION_SLOT", NULL);
        cith_setenv("CITH_PAL_SEAT", NULL);
    }
    cith_setenv("CITH_REOPEN_MENU", "display");
    if (!host_relaunch_self()) {
        fprintf(stderr, "[CITH] host_relaunch_self failed; restart manually to apply display changes\n");
        disp.confirm_open = 0;
    }
}

static void display_stage_defaults(void)
{
    RecompSettings def;
    recomp_settings_defaults(&def);
    disp.draft_window = def.fullscreen ? 1 : 0;
    disp.draft_aspect = def.widescreen ? 1 : 0;
    disp.draft_scale = preset_index_from_config(def.resolution_scale);
    disp.dropdown_sel = disp.draft_scale;
    display_ensure_scroll_visible();
    disp.dropdown_open = 0;
    disp.confirm_open = 0;
}

static int display_settings_ready;

static void display_settings_init(void)
{
    if (display_settings_ready)
        return;
    display_settings_ready = 1;
    if (!recomp_settings_path(recomp_config_title_id(), settings_path, sizeof settings_path))
        settings_path[0] = '\0';
    int raw_scale = recomp_config_int("RECOMP_RES_SCALE", "resolution_scale", 1080);
    startup_scale = preset_index_from_config(raw_scale);
    startup_aspect = recomp_config_bool("RECOMP_WIDESCREEN", "widescreen", 1);
    chosen_scale = startup_scale;
    chosen_aspect = startup_aspect;
    const char *active = cith_language_active();
    for (unsigned i = 0; i < LANGUAGE_COUNT; ++i) {
        if (strcmp(active, languages[i].code) == 0) {
            startup_language = chosen_language = i;
            break;
        }
    }
}

static int is_display_menu(uint32_t menu)
{
    return menu && (menu == display_menu || menu == pause_display_menu);
}

static void display_labels(void)
{
    GuestDisplayMenu *data = HLE_PTR(display_menu);
    const MenuLocale *locale = &languages[startup_language];
    snprintf(data->window, sizeof data->window, "%s", locale->window);
    snprintf(data->aspect, sizeof data->aspect, "%s", locale->aspect);
    snprintf(data->scale, sizeof data->scale, "%s", locale->scale);
}

/* Display panel geometry in 640x480 virtual space */
enum {
    DP_X = 104, DP_Y = 72, DP_W = 432, DP_H = 316,
    DP_LBL_X = 124,
    DP_CTRL_X = 286, DP_CTRL_W = 230,
    DP_WIN_Y = 132, DP_WIN_H = 32,
    DP_ASP_Y = 182, DP_ASP_H = 34,
    DP_RES_Y = 234, DP_RES_H = 32,
    DP_DD_Y = 268, DP_DD_ITEM_H = 26, DP_DD_H = 108, DP_DD_SB_W = 20,
    DP_BTN_Y = 330, DP_BTN_H = 34, DP_BTN_W = 122, DP_BTN_GAP = 10,
    DP_APPLY_X = 124,
    DP_DEF_X   = 259,
    DP_BACK_X  = 394,
    /* Confirmation popup */
    CP_X = 148, CP_Y = 144, CP_W = 344, CP_H = 166,
    CP_BTN_Y = 256, CP_BTN_H = 34, CP_BTN_W = 124,
    CP_YES_X = 184, CP_NO_X = 332,
};

static int pt_in(float px, float py, float x, float y, float w, float h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void draw_display_panel(void)
{
    const MenuLocale *loc = &languages[startup_language];
    UiVertex verts[6 * 64];
    unsigned count = 0;
    const unsigned cap = sizeof verts / sizeof verts[0];

    const uint32_t col_panel_bg   = 0xFF1E1B22u;
    const uint32_t col_panel_rim  = 0xFFDAB667u;
    const uint32_t col_accent     = 0xFFFFD83Bu;
    const uint32_t col_box_bg     = 0xFF28252Du;
    const uint32_t col_box_rim    = 0xFF8C847Du;
    const uint32_t col_focus_rim  = 0xFFFFE570u;
    const uint32_t col_pill_on    = 0xFFD49E2Au;
    const uint32_t col_pill_rim   = 0xFFFFF0A8u;
    const uint32_t col_btn_bg     = 0xFF2E2934u;
    const uint32_t col_dd_bg      = 0xFF231F28u;
    const uint32_t col_dd_hl      = 0xFF5A4722u;
    const uint32_t col_sb_track   = 0xFF18151Cu;
    const uint32_t col_sb_thumb   = 0xFFD49E2Au;

    /* Main panel frame + top golden stripe */
    ui_push_frame(verts, &count, cap, DP_X, DP_Y, DP_W, DP_H, 2.0f, col_panel_bg, col_panel_rim);
    ui_push_rect(verts, &count, cap, DP_X + 2.0f, DP_Y + 2.0f, DP_W - 4.0f, 3.0f, col_accent);

    if (disp.confirm_open) {
        /* Confirmation modal on top (cleanly replaces inner panel content so zero text overlaps) */
        ui_push_frame(verts, &count, cap, CP_X, CP_Y, CP_W, CP_H, 2.0f, 0xFF18151Du, col_accent);
        ui_push_rect(verts, &count, cap, CP_X + 2.0f, CP_Y + 2.0f, CP_W - 4.0f, 3.0f, col_accent);
        /* Yes / No buttons */
        ui_push_frame(verts, &count, cap, CP_YES_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H, 1.5f,
                      disp.confirm_yes ? col_pill_on : col_btn_bg,
                      disp.confirm_yes ? col_pill_rim : col_box_rim);
        ui_push_frame(verts, &count, cap, CP_NO_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H, 1.5f,
                      !disp.confirm_yes ? col_pill_on : col_btn_bg,
                      !disp.confirm_yes ? col_pill_rim : col_box_rim);
        ui_draw_verts(verts, count);

        ui_queue_text_centered(loc->display_title, DP_X + DP_W * 0.5f, DP_Y + 28.0f, 360.0f, 0.88f, 255, 224, 96);
        ui_queue_text_centered(loc->confirm_title, CP_X + CP_W * 0.5f, CP_Y + 40.0f, CP_W - 24.0f, 0.82f, 255, 232, 128);
        const char *sub = display_needs_restart() ? loc->confirm_restart : loc->confirm_live;
        ui_queue_text_centered(sub, CP_X + CP_W * 0.5f, CP_Y + 80.0f, CP_W - 24.0f, 0.62f, 228, 222, 210);
        ui_queue_text_centered(loc->yes, CP_YES_X + CP_BTN_W * 0.5f, CP_BTN_Y + CP_BTN_H * 0.5f,
                               CP_BTN_W - 12.0f, 0.72f, 255, 255, 255);
        ui_queue_text_centered(loc->no, CP_NO_X + CP_BTN_W * 0.5f, CP_BTN_Y + CP_BTN_H * 0.5f,
                               CP_BTN_W - 12.0f, 0.72f, 255, 255, 255);
        return;
    }

    /* Row 0: Window Mode segmented pill [ Windowed | Fullscreen ] */
    const float half_w = (DP_CTRL_W - 6.0f) * 0.5f;
    ui_push_frame(verts, &count, cap, DP_CTRL_X, DP_WIN_Y, DP_CTRL_W, DP_WIN_H, 1.5f,
                  col_box_bg, disp.focus == DISP_FOCUS_WINDOW ? col_focus_rim : col_box_rim);
    if (!disp.draft_window) {
        ui_push_frame(verts, &count, cap, DP_CTRL_X + 3.0f, DP_WIN_Y + 3.0f,
                      half_w, DP_WIN_H - 6.0f, 1.0f, col_pill_on, col_pill_rim);
    } else {
        ui_push_frame(verts, &count, cap, DP_CTRL_X + 3.0f + half_w, DP_WIN_Y + 3.0f,
                      half_w, DP_WIN_H - 6.0f, 1.0f, col_pill_on, col_pill_rim);
    }

    /* Row 1: Aspect Ratio segmented pill [ 16:9 | 4:3 ] */
    ui_push_frame(verts, &count, cap, DP_CTRL_X, DP_ASP_Y, DP_CTRL_W, DP_ASP_H, 1.5f,
                  col_box_bg, disp.focus == DISP_FOCUS_ASPECT ? col_focus_rim : col_box_rim);
    if (disp.draft_aspect) {
        ui_push_frame(verts, &count, cap, DP_CTRL_X + 3.0f, DP_ASP_Y + 3.0f,
                      half_w, DP_ASP_H - 6.0f, 1.0f, col_pill_on, col_pill_rim);
    } else {
        ui_push_frame(verts, &count, cap, DP_CTRL_X + 3.0f + half_w, DP_ASP_Y + 3.0f,
                      half_w, DP_ASP_H - 6.0f, 1.0f, col_pill_on, col_pill_rim);
    }

    /* Row 2: Render Resolution dropdown box + chevron */
    ui_push_frame(verts, &count, cap, DP_CTRL_X, DP_RES_Y, DP_CTRL_W, DP_RES_H, 1.5f,
                  col_box_bg, (disp.focus == DISP_FOCUS_SCALE || disp.dropdown_open) ? col_focus_rim : col_box_rim);
    ui_push_rect(verts, &count, cap, DP_CTRL_X + DP_CTRL_W - 24.0f, DP_RES_Y + 2.0f,
                 1.0f, DP_RES_H - 4.0f, col_box_rim);
    const float chev_cx = DP_CTRL_X + DP_CTRL_W - 12.0f;
    const float chev_cy = DP_RES_Y + DP_RES_H * 0.5f;
    if (disp.dropdown_open) {
        ui_push_tri(verts, &count, cap,
                    chev_cx, chev_cy - 4.0f, chev_cx - 5.0f, chev_cy + 4.0f, chev_cx + 5.0f, chev_cy + 4.0f, col_accent);
    } else {
        ui_push_tri(verts, &count, cap,
                    chev_cx - 5.0f, chev_cy - 3.0f, chev_cx + 5.0f, chev_cy - 3.0f, chev_cx, chev_cy + 5.0f, col_accent);
    }

    const int dirty = display_has_changes();
    if (disp.dropdown_open) {
        /* Scrollable dropdown list right below the Render selector */
        ui_push_frame(verts, &count, cap, DP_CTRL_X, DP_DD_Y, DP_CTRL_W, DP_DD_H, 1.5f, col_dd_bg, col_focus_rim);
        const float list_w = DP_CTRL_W - DP_DD_SB_W - 2.0f;
        for (int i = 0; i < DROPDOWN_VISIBLE; ++i) {
            int sc = disp.dropdown_scroll + i;
            if (sc >= RES_PRESET_COUNT) break;
            float iy = DP_DD_Y + 2.0f + i * DP_DD_ITEM_H;
            if (sc == disp.dropdown_sel) {
                ui_push_frame(verts, &count, cap, DP_CTRL_X + 2.0f, iy, list_w, DP_DD_ITEM_H,
                              1.0f, col_dd_hl, col_accent);
            } else if (sc == disp.draft_scale) {
                ui_push_rect(verts, &count, cap, DP_CTRL_X + 2.0f, iy, list_w, DP_DD_ITEM_H, 0xFF342D3Bu);
            }
        }
        /* Scrollbar track, up/down arrows, and thumb */
        const float sb_x = DP_CTRL_X + DP_CTRL_W - DP_DD_SB_W;
        ui_push_rect(verts, &count, cap, sb_x, DP_DD_Y + 2.0f, DP_DD_SB_W - 2.0f, DP_DD_H - 4.0f, col_sb_track);
        const uint32_t up_col = disp.dropdown_scroll > 0 ? col_accent : 0xFF56505Au;
        const uint32_t dn_col = disp.dropdown_scroll < RES_PRESET_COUNT - DROPDOWN_VISIBLE ? col_accent : 0xFF56505Au;
        ui_push_tri(verts, &count, cap,
                    sb_x + 9.0f, DP_DD_Y + 6.0f, sb_x + 4.0f, DP_DD_Y + 14.0f, sb_x + 14.0f, DP_DD_Y + 14.0f, up_col);
        ui_push_tri(verts, &count, cap,
                    sb_x + 4.0f, DP_DD_Y + DP_DD_H - 14.0f, sb_x + 14.0f, DP_DD_Y + DP_DD_H - 14.0f,
                    sb_x + 9.0f, DP_DD_Y + DP_DD_H - 6.0f, dn_col);
        const float track_y = DP_DD_Y + 18.0f;
        const float track_h = DP_DD_H - 36.0f;
        const float thumb_h = track_h * ((float)DROPDOWN_VISIBLE / (float)RES_PRESET_COUNT);
        const float max_scroll = (float)(RES_PRESET_COUNT - DROPDOWN_VISIBLE);
        const float thumb_y = track_y + (max_scroll > 0.0f ? (track_h - thumb_h) * ((float)disp.dropdown_scroll / max_scroll) : 0.0f);
        ui_push_rect(verts, &count, cap, sb_x + 3.0f, thumb_y, DP_DD_SB_W - 8.0f, thumb_h, col_sb_thumb);
    } else {
        /* Bottom action buttons: Apply | Defaults | Back */
        ui_push_frame(verts, &count, cap, DP_APPLY_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H, 1.5f,
                      dirty ? (disp.focus == DISP_FOCUS_APPLY ? col_pill_on : 0xFF56431Eu) : 0xFF25222Au,
                      disp.focus == DISP_FOCUS_APPLY ? col_focus_rim : (dirty ? col_panel_rim : 0xFF5C565Eu));
        ui_push_frame(verts, &count, cap, DP_DEF_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H, 1.5f,
                      disp.focus == DISP_FOCUS_DEFAULTS ? col_pill_on : col_btn_bg,
                      disp.focus == DISP_FOCUS_DEFAULTS ? col_focus_rim : col_box_rim);
        ui_push_frame(verts, &count, cap, DP_BACK_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H, 1.5f,
                      disp.focus == DISP_FOCUS_BACK ? col_pill_on : col_btn_bg,
                      disp.focus == DISP_FOCUS_BACK ? col_focus_rim : col_box_rim);
    }

    ui_draw_verts(verts, count);

    /* Text layer (queued right after DrawPrimitiveUP so text always renders crisp on top!) */
    ui_queue_text_centered(loc->display_title, DP_X + DP_W * 0.5f, DP_Y + 28.0f, 360.0f, 0.88f, 255, 224, 96);

    /* Row labels */
    ui_queue_text_left(loc->window, DP_LBL_X, DP_WIN_Y + DP_WIN_H * 0.5f, 154.0f, 0.68f,
                       255, disp.focus == DISP_FOCUS_WINDOW ? 245 : 220, disp.focus == DISP_FOCUS_WINDOW ? 160 : 120);
    ui_queue_text_left(loc->aspect, DP_LBL_X, DP_ASP_Y + DP_ASP_H * 0.5f, 154.0f, 0.68f,
                       255, disp.focus == DISP_FOCUS_ASPECT ? 245 : 220, disp.focus == DISP_FOCUS_ASPECT ? 160 : 120);
    ui_queue_text_left(loc->scale,  DP_LBL_X, DP_RES_Y + DP_RES_H * 0.5f, 154.0f, 0.68f,
                       255, disp.focus == DISP_FOCUS_SCALE  ? 245 : 220, disp.focus == DISP_FOCUS_SCALE  ? 160 : 120);

    /* Window segmented pill labels */
    ui_queue_text_centered(loc->windowed, DP_CTRL_X + 3.0f + half_w * 0.5f, DP_WIN_Y + DP_WIN_H * 0.5f,
                           half_w - 8.0f, 0.60f,
                           !disp.draft_window ? 255 : 175, !disp.draft_window ? 255 : 170, !disp.draft_window ? 255 : 165);
    ui_queue_text_centered(loc->fullscreen, DP_CTRL_X + 3.0f + half_w * 1.5f, DP_WIN_Y + DP_WIN_H * 0.5f,
                           half_w - 8.0f, 0.60f,
                           disp.draft_window ? 255 : 175, disp.draft_window ? 255 : 170, disp.draft_window ? 255 : 165);

    /* Aspect Ratio segmented pill labels: 16:9 | 4:3 */
    ui_queue_text_centered("16:9", DP_CTRL_X + 3.0f + half_w * 0.5f, DP_ASP_Y + DP_ASP_H * 0.5f,
                           half_w - 8.0f, 0.72f,
                           disp.draft_aspect ? 255 : 175, disp.draft_aspect ? 255 : 170, disp.draft_aspect ? 255 : 165);
    ui_queue_text_centered("4:3", DP_CTRL_X + 3.0f + half_w * 1.5f, DP_ASP_Y + DP_ASP_H * 0.5f,
                           half_w - 8.0f, 0.72f,
                           !disp.draft_aspect ? 255 : 175, !disp.draft_aspect ? 255 : 170, !disp.draft_aspect ? 255 : 165);

    /* Selected resolution label */
    char res_buf[32];
    format_resolution(disp.draft_aspect, disp.draft_scale, res_buf, sizeof res_buf);
    ui_queue_text_left(res_buf, DP_CTRL_X + 10.0f, DP_RES_Y + DP_RES_H * 0.5f,
                       DP_CTRL_W - 38.0f, 0.60f, 255, 255, 255);

    if (disp.dropdown_open) {
        for (int i = 0; i < DROPDOWN_VISIBLE; ++i) {
            int sc = disp.dropdown_scroll + i;
            if (sc >= RES_PRESET_COUNT) break;
            format_resolution(disp.draft_aspect, sc, res_buf, sizeof res_buf);
            float iy = DP_DD_Y + 2.0f + i * DP_DD_ITEM_H + DP_DD_ITEM_H * 0.5f;
            int hi = (sc == disp.dropdown_sel || sc == disp.draft_scale);
            ui_queue_text_left(res_buf, DP_CTRL_X + 10.0f, iy,
                               DP_CTRL_W - DP_DD_SB_W - 14.0f, 0.58f,
                               hi ? 255 : 210, hi ? 245 : 205, hi ? 185 : 200);
        }
    } else {
        if (dirty) {
            ui_queue_text_centered(loc->unsaved, DP_X + DP_W * 0.5f, 300.0f,
                                   DP_W - 32.0f, 0.56f, 255, 214, 96);
        }
        ui_queue_text_centered(loc->apply, DP_APPLY_X + DP_BTN_W * 0.5f, DP_BTN_Y + DP_BTN_H * 0.5f,
                               DP_BTN_W - 10.0f, 0.66f,
                               dirty ? 255 : 140, dirty ? 255 : 138, dirty ? 255 : 138);
        ui_queue_text_centered(loc->defaults, DP_DEF_X + DP_BTN_W * 0.5f, DP_BTN_Y + DP_BTN_H * 0.5f,
                               DP_BTN_W - 10.0f, 0.66f, 255, 245, 220);
        ui_queue_text_centered(loc->back, DP_BACK_X + DP_BTN_W * 0.5f, DP_BTN_Y + DP_BTN_H * 0.5f,
                               DP_BTN_W - 10.0f, 0.66f, 255, 245, 220);
    }
}

int cith_display_menu_intercept_text(uint32_t text_addr)
{
    if (!text_addr)
        return 0;
    uint32_t panel = 0;
    if (display_menu && HLE_MEM32(STOCK_ACTIVE_MENU) == display_menu)
        panel = display_menu;
    else if (pause_display_menu && pause_display_active)
        panel = pause_display_menu; /* the pause handler ticked the panel */
    if (!panel)
        return 0;
    if (text_addr == panel + offsetof(GuestDisplayMenu, title)) {
        if (!disp.open)
            display_sync_draft();
        draw_display_panel();
        return 1;
    }
    uint32_t rows = HLE_MEM32(panel);
    unsigned count = *(const uint8_t *)HLE_PTR(panel + 4);
    for (unsigned i = 0; i < count; ++i) {
        if (text_addr == HLE_MEM32(rows + i * sizeof(GuestMenuRow) + 8))
            return 1;
    }
    return 0;
}

int cith_display_panel_is_active(uint32_t menu)
{
    const int active = is_display_menu(menu);
    pause_display_active = active && menu == pause_display_menu;
    return active;
}

void cith_display_menu_tick(uint32_t menu, int has_click, float click_x, float click_y, int wheel_delta)
{
    if (!cith_display_panel_is_active(menu)) {
        disp.open = 0;
        pause_display_active = 0;
        return;
    }
    const uint64_t now = GetTickCount64();
    const int in_pause = menu == pause_display_menu;
    if (in_pause)
        pause_display_active = 1;
    if (!disp.open || disp.in_pause != in_pause || (disp.last_tick_ms && now - disp.last_tick_ms > 350u)) {
        disp.in_pause = in_pause;
        display_sync_draft();
    }
    disp.last_tick_ms = now;
    disp.want_return = 0;

    if (wheel_delta != 0 && disp.dropdown_open && !disp.confirm_open) {
        disp.dropdown_scroll -= wheel_delta;
        if (disp.dropdown_scroll < 0) disp.dropdown_scroll = 0;
        if (disp.dropdown_scroll > RES_PRESET_COUNT - DROPDOWN_VISIBLE)
            disp.dropdown_scroll = RES_PRESET_COUNT - DROPDOWN_VISIBLE;
    }

    if (!has_click)
        return;

    const float x = click_x * 640.0f;
    const float y = click_y * 480.0f;

    /* Footer Back button click works in all states */
    if (y >= 400.0f && y < 448.0f && x >= 478.0f && x < 619.0f) {
        (void)cith_display_menu_on_cancel();
        return;
    }

    if (disp.confirm_open) {
        if (pt_in(x, y, CP_YES_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H)) {
            disp.confirm_yes = 1;
            display_apply_confirmed();
        } else if (pt_in(x, y, CP_NO_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H)) {
            disp.confirm_open = 0;
        }
        return;
    }

    if (disp.dropdown_open) {
        const float sb_x = DP_CTRL_X + DP_CTRL_W - DP_DD_SB_W;
        if (pt_in(x, y, sb_x, DP_DD_Y, DP_DD_SB_W, 20.0f)) {
            if (disp.dropdown_scroll > 0) --disp.dropdown_scroll;
            return;
        }
        if (pt_in(x, y, sb_x, DP_DD_Y + DP_DD_H - 20.0f, DP_DD_SB_W, 20.0f)) {
            if (disp.dropdown_scroll < RES_PRESET_COUNT - DROPDOWN_VISIBLE) ++disp.dropdown_scroll;
            return;
        }
        if (pt_in(x, y, DP_CTRL_X, DP_DD_Y, DP_CTRL_W - DP_DD_SB_W, DP_DD_H)) {
            int row = (int)((y - (DP_DD_Y + 2.0f)) / DP_DD_ITEM_H);
            if (row >= 0 && row < DROPDOWN_VISIBLE) {
                int sc = disp.dropdown_scroll + row;
                if (sc >= 0 && sc < RES_PRESET_COUNT) {
                    disp.draft_scale = sc;
                    disp.dropdown_sel = sc;
                }
            }
            disp.dropdown_open = 0;
            return;
        }
        /* Click outside dropdown (or on header) closes it */
        disp.dropdown_open = 0;
        if (pt_in(x, y, DP_CTRL_X, DP_RES_Y, DP_CTRL_W, DP_RES_H))
            return;
    }

    const float half_w = DP_CTRL_W * 0.5f;
    if (pt_in(x, y, DP_CTRL_X, DP_WIN_Y, half_w, DP_WIN_H)) {
        disp.focus = DISP_FOCUS_WINDOW;
        disp.draft_window = 0;
    } else if (pt_in(x, y, DP_CTRL_X + half_w, DP_WIN_Y, half_w, DP_WIN_H)) {
        disp.focus = DISP_FOCUS_WINDOW;
        disp.draft_window = 1;
    } else if (pt_in(x, y, DP_CTRL_X, DP_ASP_Y, half_w, DP_ASP_H)) {
        disp.focus = DISP_FOCUS_ASPECT;
        disp.draft_aspect = 1;
    } else if (pt_in(x, y, DP_CTRL_X + half_w, DP_ASP_Y, half_w, DP_ASP_H)) {
        disp.focus = DISP_FOCUS_ASPECT;
        disp.draft_aspect = 0;
    } else if (pt_in(x, y, DP_CTRL_X, DP_RES_Y, DP_CTRL_W, DP_RES_H)) {
        disp.focus = DISP_FOCUS_SCALE;
        disp.dropdown_open = 1;
        disp.dropdown_sel = disp.draft_scale;
        display_ensure_scroll_visible();
    } else if (pt_in(x, y, DP_APPLY_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H)) {
        disp.focus = DISP_FOCUS_APPLY;
        if (display_has_changes()) {
            disp.confirm_open = 1;
            disp.confirm_yes = 1;
        }
    } else if (pt_in(x, y, DP_DEF_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H)) {
        disp.focus = DISP_FOCUS_DEFAULTS;
        display_stage_defaults();
    } else if (pt_in(x, y, DP_BACK_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H)) {
        disp.focus = DISP_FOCUS_BACK;
        disp.open = 0;
        pause_display_active = 0;
        disp.want_return = 1;
    }
}

void cith_display_menu_on_dir(int up, int down, int left, int right)
{
    if (!disp.open)
        return;
    if (disp.confirm_open) {
        if (left || right)
            disp.confirm_yes = !disp.confirm_yes;
        return;
    }
    if (disp.dropdown_open) {
        if (up && disp.dropdown_sel > 0) {
            --disp.dropdown_sel;
            display_ensure_scroll_visible();
        } else if (down && disp.dropdown_sel < RES_PRESET_COUNT - 1) {
            ++disp.dropdown_sel;
            display_ensure_scroll_visible();
        }
        return;
    }
    if (up) {
        if (disp.focus >= DISP_FOCUS_APPLY)
            disp.focus = DISP_FOCUS_SCALE;
        else if (disp.focus > 0)
            --disp.focus;
        else
            disp.focus = DISP_FOCUS_BACK;
    } else if (down) {
        if (disp.focus < DISP_FOCUS_APPLY)
            ++disp.focus;
        else
            disp.focus = DISP_FOCUS_WINDOW;
    } else if (left) {
        if (disp.focus == DISP_FOCUS_WINDOW)
            disp.draft_window = 0;
        else if (disp.focus == DISP_FOCUS_ASPECT)
            disp.draft_aspect = 1;
        else if (disp.focus == DISP_FOCUS_SCALE && disp.draft_scale > 0)
            --disp.draft_scale;
        else if (disp.focus == DISP_FOCUS_DEFAULTS)
            disp.focus = DISP_FOCUS_APPLY;
        else if (disp.focus == DISP_FOCUS_BACK)
            disp.focus = DISP_FOCUS_DEFAULTS;
    } else if (right) {
        if (disp.focus == DISP_FOCUS_WINDOW)
            disp.draft_window = 1;
        else if (disp.focus == DISP_FOCUS_ASPECT)
            disp.draft_aspect = 0;
        else if (disp.focus == DISP_FOCUS_SCALE && disp.draft_scale < RES_PRESET_COUNT - 1)
            ++disp.draft_scale;
        else if (disp.focus == DISP_FOCUS_APPLY)
            disp.focus = DISP_FOCUS_DEFAULTS;
        else if (disp.focus == DISP_FOCUS_DEFAULTS)
            disp.focus = DISP_FOCUS_BACK;
    }
}

void cith_display_menu_on_confirm(void)
{
    if (!disp.open)
        return;
    if (disp.confirm_open) {
        if (disp.confirm_yes)
            display_apply_confirmed();
        else
            disp.confirm_open = 0;
        return;
    }
    if (disp.dropdown_open) {
        disp.draft_scale = disp.dropdown_sel;
        disp.dropdown_open = 0;
        return;
    }
    switch (disp.focus) {
    case DISP_FOCUS_WINDOW:
        disp.draft_window = !disp.draft_window;
        break;
    case DISP_FOCUS_ASPECT:
        disp.draft_aspect = !disp.draft_aspect;
        break;
    case DISP_FOCUS_SCALE:
        disp.dropdown_open = 1;
        disp.dropdown_sel = disp.draft_scale;
        display_ensure_scroll_visible();
        break;
    case DISP_FOCUS_APPLY:
        if (display_has_changes()) {
            disp.confirm_open = 1;
            disp.confirm_yes = 1;
        }
        break;
    case DISP_FOCUS_DEFAULTS:
        display_stage_defaults();
        break;
    case DISP_FOCUS_BACK:
        disp.open = 0;
        pause_display_active = 0;
        disp.want_return = 1;
        break;
    }
}

int cith_display_menu_on_cancel(void)
{
    if (!disp.open)
        return 1;
    if (disp.confirm_open) {
        disp.confirm_open = 0;
        return 0;
    }
    if (disp.dropdown_open) {
        disp.dropdown_open = 0;
        return 0;
    }
    /* Discard unsaved draft and return to Options */
    disp.open = 0;
    pause_display_active = 0;
    disp.want_return = 1;
    return 1;
}

int cith_display_menu_want_return(void)
{
    return disp.want_return;
}

int cith_display_try_reopen(uint32_t table)
{
    if (!cith_display_reopen_pending() || !display_menu || !table)
        return 0;
    reopen_display_flag = 0;
    if (hle_var_CITH_ActivePad) {
        int8_t *active_pad = HLE_PTR(hle_var_CITH_ActivePad);
        if (*active_pad < 0)
            *active_pad = 0;
    }
    if (hle_var_CITH_PadAwaitingStart)
        HLE_MEM32(hle_var_CITH_PadAwaitingStart) = 0;
    display_sync_draft();
    HLE_MEM32(STOCK_ACTIVE_MENU) = display_menu;
    uint32_t on_enter = HLE_MEM32(display_menu + 0x1Cu);
    recomp_func_t fn = on_enter ? recomp_lookup(on_enter) : NULL;
    if (fn) {
        const struct recomp_cpu cpu = g_cpu;
        const RecompXmm xmm0 = g_xmm0;
        g_esp -= 8u;
        HLE_MEM32(g_esp) = 0u;
        HLE_MEM32(g_esp + 4u) = display_menu;
        fn();
        g_cpu = cpu;
        g_xmm0 = xmm0;
    }
    return 1;
}

#ifdef CITH_COOP_DIRECT_HOOKS
int __wrap_cith_display_menu_is_active(uint32_t menu);
int __real_cith_display_menu_is_active(uint32_t menu);
int cith_display_menu_is_active(uint32_t menu) { return __wrap_cith_display_menu_is_active(menu); }
int __real_cith_display_menu_is_active(uint32_t menu)
#else
int cith_display_menu_is_active(uint32_t menu)
#endif
{
    static uint64_t checked_at;
    if (!is_display_menu(menu))
        return 0;
    uint64_t now = GetTickCount64();
    if (now - checked_at >= 200) {
        checked_at = now;
        int current = recomp_desktop_window_mode(-1);
        if (window_mode != current)
            window_mode = current;
    }
    return 1;
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_FrontendMenuInit(void);
void __real_hle_CITH_FrontendMenuInit(void);
HLE_EXPORT(CITH_FrontendMenuInit) { __wrap_hle_CITH_FrontendMenuInit(); }
void __real_hle_CITH_FrontendMenuInit(void)
#else
HLE_EXPORT(CITH_FrontendMenuInit)
#endif
{
    cith_sound_settings_tick(0);
    HLE_CALL_ORIGINAL(CITH_FrontendMenuInit);

    uint32_t table = hle_var_CITH_FrontendMenuTable ? HLE_MEM32(hle_var_CITH_FrontendMenuTable) : 0;
    if (!table)
        return;
    uint32_t root_rows = HLE_MEM32(table);
    if (root_rows)
        ((GuestMenuRow *)HLE_PTR(root_rows))[FRONT_EXIT_ROW].hidden = 3; /* Play Movie Trailer. */
    uint32_t options = table + FRONT_OPTIONS_OFFSET;
    uint32_t rows_address = HLE_MEM32(options);
    if (!rows_address)
        return;
    GuestMenuRow *rows = HLE_PTR(rows_address);
    rows[FRONT_SCREEN_ALIGN_ROW].hidden = 3;

    if (!display_menu) {
        display_menu = xbox_HeapAlloc(sizeof(GuestDisplayMenu), 16);
        if (!display_menu)
            return;
    }
    display_settings_init();

    /* Reuse the stock option menu's draw/input/transition handlers. */
    GuestDisplayMenu *data = HLE_PTR(display_menu);
    memcpy(data->menu, HLE_PTR(options), sizeof data->menu);
    data->menu[0] = display_menu + offsetof(GuestDisplayMenu, rows);
    data->menu[1] = 1;                 /* single stock Return row; custom UI renders controls */
    data->menu[2] = display_menu + offsetof(GuestDisplayMenu, title);
    data->menu[8] = 0;                 /* no stock option rollback on exit */
    data->menu[11] = 0;
    data->menu[12] = options;
    const MenuLocale *locale = &languages[startup_language];
    snprintf(data->title, sizeof data->title, "%s", locale->display_title);
    snprintf(data->exit_game, sizeof data->exit_game, "%s", locale->exit_game);
    if (root_rows) {
        GuestMenuRow *root = HLE_PTR(root_rows);
        root[FRONT_EXIT_ROW] = (GuestMenuRow){
            MENU_CALLBACK, 0, display_menu + offsetof(GuestDisplayMenu, exit_game), STOCK_MENU_CALLBACK,
        };
    }
    data->rows[0] = rows[0];           /* localized stock Return action */
    data->rows[0].action = MENU_RETURN;
    data->rows[0].target = options;
    window_mode = recomp_desktop_window_mode(-1);
    display_labels();
    rows[FRONT_DISPLAY_ROW] = (GuestMenuRow){MENU_OPEN_CHILD, 0, data->menu[2], display_menu};
    init_language_menu(options, rows);
    /* Expand Frontend Options from 5 rows to 6 rows to add Controls preset toggle. */
    if (!frontend_options_rows)
        frontend_options_rows = xbox_HeapAlloc(sizeof(GuestOptionsRows), 16);
    if (frontend_options_rows) {
        GuestOptionsRows *opt = HLE_PTR(frontend_options_rows);
        uint32_t our_rows = frontend_options_rows + offsetof(GuestOptionsRows, rows);
        if (rows_address != our_rows)
            memcpy(opt->rows, rows, 5u * sizeof(GuestMenuRow));
        opt->rows[FRONT_CONTROLS_ROW] = (GuestMenuRow){
            MENU_CALLBACK, 0u,
            frontend_options_rows + offsetof(GuestOptionsRows, controls_label),
            STOCK_MENU_CALLBACK,
        };
        HLE_MEM32(options) = our_rows;
        *(uint8_t *)HLE_PTR(options + 4) = 6u;
    }
    controls_labels_refresh();
    install_sound_master_row(table + 0xd0, &frontend_sound_rows);
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_StockMenuCallback(void);
void __real_hle_CITH_StockMenuCallback(void);
HLE_EXPORT(CITH_StockMenuCallback) { __wrap_hle_CITH_StockMenuCallback(); }
void __real_hle_CITH_StockMenuCallback(void)
#else
HLE_EXPORT(CITH_StockMenuCallback)
#endif
{
    uint32_t menu = HLE_ARG(0);
    uint32_t row = HLE_ARG(1);
    /* Controls preset toggle (Frontend Options row 5 / Pause Options row 3). */
    if ((frontend_options_rows &&
         row == frontend_options_rows + offsetof(GuestOptionsRows, rows) + FRONT_CONTROLS_ROW * sizeof(GuestMenuRow)) ||
        (pause_controls_row_addr && row == pause_controls_row_addr)) {
        toggle_controls_preset();
        return;
    }
    /* Sound Defaults button (row 5 in both Frontend and Pause Sound menus). */
    if ((frontend_sound_rows &&
         row == frontend_sound_rows + offsetof(GuestSoundRows, rows) + 5u * sizeof(GuestMenuRow)) ||
        (pause_sound_rows &&
         row == pause_sound_rows + offsetof(GuestSoundRows, rows) + 5u * sizeof(GuestMenuRow))) {
        cith_sound_reset_defaults();
        return;
    }
    if (!display_menu)
        return;                        /* The PAL callback is otherwise a no-op. */
    if (cith_language_menu_is_active(menu)) {
        uint32_t first = language_menu + offsetof(GuestLanguageMenu, rows);
        for (unsigned i = 0; i < LANGUAGE_COUNT; ++i) {
            if (row != first + (i + 1) * sizeof(GuestMenuRow))
                continue;
            if (settings_path[0] && recomp_settings_write_language(settings_path, languages[i].code)) {
                chosen_language = i;
                language_labels();
            } else {
                fprintf(stderr, "[CITH] could not save language option\n");
            }
            break;
        }
        return;
    }
    if (menu != display_menu) {
        uint32_t table = hle_var_CITH_FrontendMenuTable ? HLE_MEM32(hle_var_CITH_FrontendMenuTable) : 0;
        if (table && menu == table && row == HLE_MEM32(table) + FRONT_EXIT_ROW * sizeof(GuestMenuRow))
            xbox_HostExit("Exit Game");
        return;
    }
}
