#pragma once

/*
 * Shared C11 Menu, Prompt, Hitbox, Direct Web-UI Mouse, and Key-Routing Core
 * for The Cat in the Hat (Xbox PAL/NTSC + PS2 PAL/NTSC).
 *
 * Replaces duplicated per-console prompt/mouse/slider/routing logic with a
 * single target-neutral implementation modeled directly on the verified Xbox
 * menu_prompts.c + menu_input.c behavior.
 */

#include "cith_guest_abi.h"
#include "cith_guest_mem.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CITH_MENU_MAX_ROWS          = 12,
    CITH_MENU_PROMPT_CAP        = 320,
    CITH_MENU_MASTER_GAP_SPACES = 14
};

typedef struct CithPromptResult {
    bool changed;
    bool is_slider;
    bool is_master_slider;
    char text[CITH_MENU_PROMPT_CAP];
    size_t len;
    size_t visible;
} CithPromptResult;

typedef struct CithRowHitbox {
    bool valid;
    float x0, y0, x1, y1;
    bool is_slider;
    bool is_master;
    float left_arr_x0, left_arr_x1;
    float right_arr_x0, right_arr_x1;
    float track_x0, track_x1;
} CithRowHitbox;

typedef struct CithMasterSliderRect {
    bool visible;
    bool selected;
    float x0, x1;
    float y, h;
    float left_arr_x0, left_arr_x1;
    float right_arr_x0, right_arr_x1;
    uint64_t stamp;
} CithMasterSliderRect;

typedef struct CithRectBox {
    bool valid;
    float x0, y0, x1, y1;
    uint64_t stamp;
} CithRectBox;

typedef struct CithMenuCoreState {
    uint32_t hitbox_menu_va;
    CithRowHitbox rows[CITH_MENU_MAX_ROWS];
    CithRectBox footer_select;
    CithRectBox footer_back;
    CithRectBox dialogue_continue;
    CithMasterSliderRect master_slider;

    uint64_t frame_stamp;
    uint32_t last_left_gen;
    uint32_t last_right_gen;
    uint32_t last_menu_va;
    bool dragging_master;
    int master_row_index;
} CithMenuCoreState;

typedef struct CithMouseSnapshot {
    float x;            /* GS / virtual 640px X */
    float y;            /* GS / virtual display-height Y */
    bool in_viewport;
    bool left_down;
    uint32_t left_click_gen;
    uint32_t right_click_gen;
} CithMouseSnapshot;

typedef enum CithMouseActionKind {
    CITH_MOUSE_ACTION_NONE = 0,
    CITH_MOUSE_ACTION_CONFIRM,        /* Row clicked (already selected in guest RAM) -> pulse Confirm */
    CITH_MOUSE_ACTION_BACK,           /* Right-click or Back footer clicked -> pulse Back */
    CITH_MOUSE_ACTION_MASTER_CHANGED, /* Master slider clicked/dragged -> new_value = 0..100 */
    CITH_MOUSE_ACTION_SLIDER_CHANGED, /* Stock 0..10 slider clicked -> row_index (1..3), new_value (0..10) */
    CITH_MOUSE_ACTION_COMBO_TOGGLED,  /* Combo row clicked -> combo_va, new_value = new index */
    CITH_MOUSE_ACTION_DIALOGUE_NEXT   /* Dialogue continue clicked -> pulse Confirm */
} CithMouseActionKind;

typedef struct CithMouseAction {
    CithMouseActionKind kind;
    int row_index;
    int new_value;
    uint32_t combo_va;
    bool should_save; /* False during live drag, true on click or drag release */
} CithMouseAction;

typedef struct CithUiContext {
    bool in_frontend;
    bool menu_active;
    bool pause_root_active;
    bool dialogue_active;
    bool house_confirm_active;
    bool sound_menu_active;
    bool save_screen_active;
} CithUiContext;

typedef struct CithKeyRouting {
    bool enter_confirms;       /* Enter -> Cross / A (always true; never triggers Pause!) */
    bool esc_goes_back;        /* Esc -> Triangle / B (Frontend, Pause submenus, House Confirm) */
    bool esc_toggles_pause;    /* Esc -> Start (Gameplay or Pause root only) */
    bool allow_mouse_gameplay; /* True only in live gameplay outside all menus/dialogues */
} CithKeyRouting;

void cith_menu_core_init(CithMenuCoreState *st);

/*
 * Formats stock sound sliders (fixing inverted '[' / ']' BMPFONT arrows and
 * rendering the 0..100% Master slider gap), localized Title Screen prompts,
 * and keyboard button labels for all PS2/Xbox glyphs.
 */
void cith_menu_core_format_prompt(const unsigned char *raw,
                                  size_t len,
                                  size_t visible,
                                  bool uses_keyboard,
                                  bool modern_controls,
                                  bool menu_open,
                                  bool in_sound_menu,
                                  int master_volume_pct,
                                  const char *master_label,
                                  const char *press_any_key_label,
                                  CithPromptResult *out);

/*
 * Measures string advance width in virtual pixels using the target's BMPFONT table.
 */
float cith_menu_core_measure_text(const CithGuestMem *mem,
                                  const CithFontMetricsCfg *font_cfg,
                                  uint8_t font_idx,
                                  const char *str,
                                  size_t len,
                                  float scale);

/*
 * Records exact row hitboxes, slider arrow/track bounds, clickable footer
 * prompts, and dialogue continue hitboxes during STRING_AddStringEx /
 * CITH_MenuQueueText.
 */
void cith_menu_core_record_draw(CithMenuCoreState *st,
                                const CithGuestMem *mem,
                                const CithFontMetricsCfg *font_cfg,
                                uint32_t style_va,
                                uint32_t active_menu_va,
                                bool dialogue_active,
                                bool widescreen_compress_x,
                                const char *str,
                                size_t len,
                                const CithPromptResult *tr);

/*
 * Keeps click generation counters aligned while menus are inactive so gameplay
 * clicks cannot fire on the first frame a menu opens.
 */
void cith_menu_core_sync_mouse_gens(CithMenuCoreState *st, uint32_t left_gen, uint32_t right_gen);

/*
 * Processes direct Web-UI mouse clicks & Master slider drags against the
 * currently active menu (matching Xbox menu_input.c: passive hover never
 * steals focus; clicking selects and acts immediately).
 */
CithMouseAction cith_menu_core_process_mouse(CithMenuCoreState *st,
                                             const CithGuestMem *mem,
                                             uint32_t menu_va,
                                             bool is_sound_menu,
                                             int current_master_pct,
                                             const CithMouseSnapshot *mouse,
                                             bool *out_hovering_any);

/*
 * Computes unified Enter / Esc / mouse-gameplay routing for the current UI context.
 */
CithKeyRouting cith_menu_core_route_keys(const CithUiContext *ctx);

#ifdef __cplusplus
}
#endif
