#pragma once

/*
 * Target-neutral Guest UI, Input & Prompt ABI shared across Xbox (PAL/NTSC)
 * and PS2 (PAL/NTSC) CITH recompilation targets.
 *
 * Centralizes button-glyph translation, prompt context classification, and
 * cross-target UI state flags so keyboard/mouse/gamepad behavior stays 1:1
 * identical regardless of which console disc image built the game.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CithGlyphCode {
    /* PS2 bitmap font button glyphs */
    CITH_GLYPH_PS2_TRIANGLE = 0x7Fu,
    CITH_GLYPH_PS2_CROSS    = 0x80u,
    CITH_GLYPH_PS2_SQUARE   = 0x81u,
    CITH_GLYPH_PS2_CIRCLE   = 0x82u,

    /* Xbox / shared bitmap font button glyphs */
    CITH_GLYPH_XBOX_Y       = 0x87u,
    CITH_GLYPH_XBOX_B       = 0x88u,
    CITH_GLYPH_XBOX_X       = 0x89u,
    CITH_GLYPH_XBOX_A       = 0x8Au,

    /* Directional glyphs */
    CITH_GLYPH_DPAD_UP      = 0x83u,
    CITH_GLYPH_DPAD_RIGHT   = 0x86u,
    CITH_GLYPH_DPAD_DOWN    = 0x9Bu,
    CITH_GLYPH_DPAD_LEFT    = 0xA2u
} CithGlyphCode;

static inline bool cith_prompt_is_delim(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '(' || c == ')' || c == '[' || c == ']' ||
           c == ':' || c == ';' || c == '-' || c == '.' ||
           c == ',' || c == '!' || c == '?' || c == '/' ||
           c == '\'' || c == '"';
}

/*
 * Returns the desktop keyboard key label for an embedded controller glyph,
 * or NULL if the byte is ordinary text.
 *
 * modern: true = Modern WASD/Space/J/E/F bindings (Shift is an alias of E), false = Oldschool A/S/D/F.
 * in_menu: true = menu/footer confirm-cancel context (Enter / Esc),
 *          false = gameplay tutorial/action context.
 */
static inline const char *cith_keyboard_label_for_glyph(unsigned char c,
                                                        bool modern,
                                                        bool in_menu)
{
    switch (c) {
    case CITH_GLYPH_PS2_TRIANGLE:
    case CITH_GLYPH_XBOX_Y:
        return in_menu ? "Esc" : (modern ? "E" : "D");
    case CITH_GLYPH_PS2_CROSS:
    case CITH_GLYPH_XBOX_A:
        return in_menu ? "Enter" : (modern ? "Space" : "A");
    case CITH_GLYPH_PS2_SQUARE:
    case CITH_GLYPH_XBOX_X:
        return modern ? "J" : "S";
    case CITH_GLYPH_PS2_CIRCLE:
    case CITH_GLYPH_XBOX_B:
        return in_menu ? "Esc" : "F";
    case CITH_GLYPH_DPAD_LEFT:
        return modern ? "A" : "Left";
    case CITH_GLYPH_DPAD_RIGHT:
        return modern ? "D" : "Right";
    case CITH_GLYPH_DPAD_UP:
        return modern ? "W" : "Up";
    case CITH_GLYPH_DPAD_DOWN:
        return modern ? "S" : "Down";
    default:
        return NULL;
    }
}

/*
 * Heuristic distinguishing menu/dialog navigation footers ("<X> : Select",
 * "<Tri> : Back", "Press <X> to continue") from gameplay tutorial prompts
 * ("Jump (<X>)", "bubble blast (<Sq>)", "slam (<X> then <Cir>)").
 */
static inline bool cith_prompt_is_menu_context(const char *text,
                                               size_t len,
                                               bool menu_active)
{
    if (!text || len == 0u)
        return false;
    /* Menu footers in all languages use " : " or ": " and never mention gameplay verbs. */
    if (menu_active) {
        if (strstr(text, ": ") != NULL || strstr(text, " :") != NULL) {
            if (strstr(text, "Move") == NULL && strstr(text, "Beweg") == NULL)
                return true;
        }
        /* Short single-action prompts shown while a menu is open */
        if (len <= 32u)
            return true;
    }
    /* Dialogue / screen continue prompts (EN/DE/FR/ES/IT) */
    if (len <= 64u &&
        (strstr(text, "Continue") != NULL || strstr(text, "continue") != NULL ||
         strstr(text, "Weiter") != NULL || strstr(text, "weiter") != NULL ||
         strstr(text, "Continuer") != NULL || strstr(text, "continuer") != NULL ||
         strstr(text, "Continuar") != NULL || strstr(text, "continuar") != NULL ||
         strstr(text, "Continua") != NULL || strstr(text, "continua") != NULL))
        return true;
    return false;
}

#ifdef __cplusplus
}
#endif
