#include "cith_va_map.h"
#include "hle.h"
#include "input_bindings.h"
#include "dialogue_input.h"
#include "hud_layout.h"
#include "sound_menu.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

HLE_IMPORT_VAR(CITH_MenuFontIndex);
HLE_IMPORT_VAR(CITH_FrontendMenuTable);
HLE_IMPORT_VAR(CITH_PauseMenuTable);
HLE_ORIGINAL(CITH_MenuQueueText);
HLE_ORIGINAL(CITH_MenuMeasureText);

enum {
    PROMPT_CAPACITY = 512, KEY_CAPACITY = 32, BMPFONT = 1,
    FRONT_SLIDER_QUEUE_RETURN = CITH_VA_0014AC78, PAUSE_SLIDER_QUEUE_RETURN = CITH_VA_000BA83C,
    SOUND_BAR_COUNT = 10, MASTER_TRACK_SPACES = 14,
};

typedef struct {
    const char *text;
    size_t length;
    size_t start;
    const char *keyboard;
} TitlePrompt;

static const TitlePrompt *title_start_prompt(const unsigned char *text, size_t length)
{
    static const TitlePrompt starts[] = {
        {"Press START", sizeof("Press START") - 1, 6, "Press any key to continue"},
        {"START dr\374cken", sizeof("START dr\374cken") - 1, 0, "Beliebige Taste dr\374cken"},
        {"Appuyer sur START", sizeof("Appuyer sur START") - 1, 12, "Appuyez sur une touche"},
        {"Premi START", sizeof("Premi START") - 1, 6, "Premi un tasto per continuare"},
        {"Presiona START", sizeof("Presiona START") - 1, 9, "Pulsa una tecla para continuar"},
    };

    for (size_t i = 0; i < sizeof(starts) / sizeof(starts[0]); ++i) {
        if (length == starts[i].length && memcmp(text, starts[i].text, length) == 0)
            return &starts[i];
    }
    return NULL;
}

typedef enum {
    PROMPT_OTHER,
    PROMPT_TITLE,
    PROMPT_HOUSE_LEFT,
    PROMPT_HOUSE_RIGHT,
    PROMPT_HOUSE_MOVE,
    PROMPT_DIALOGUE_CONTINUE,
    PROMPT_STORAGE_SELECT,
    PROMPT_STORAGE_BACK,
    PROMPT_PAUSE_RESUME,
    PROMPT_SOUND_SLIDER,
    PROMPT_SOUND_MASTER_SLIDER,
} PromptContext;

static PromptContext storage_prompt_context(uint32_t footer_frame)
{
    const uint32_t wrapper = HLE_MEM32(footer_frame + 4);
    if (wrapper != CITH_VA_00047D9E && wrapper != CITH_VA_00047E1E) return PROMPT_OTHER;

    /* Continue and Cancel are shared with other screens, so match their four
     * PAL device/slot callers, not the common footer or string ID alone. */
    const uint32_t caller = HLE_MEM32(HLE_MEM32(footer_frame) + 4);
    if (wrapper == CITH_VA_00047D9E) {
        switch (caller) {
        case CITH_VA_0012730A: /* Save device */
        case CITH_VA_0012C645: /* Save slot */
        case CITH_VA_00103C38: /* Load device */
        case CITH_VA_00104A96: /* Load slot */
            return PROMPT_STORAGE_SELECT;
        }
    } else {
        switch (caller) {
        case CITH_VA_00127314:
        case CITH_VA_0012C64F:
        case CITH_VA_00103C42:
        case CITH_VA_00104AA0:
            return PROMPT_STORAGE_BACK;
        }
    }
    return PROMPT_OTHER;
}

static PromptContext prompt_context(int queue)
{
    enum {
        TITLE_MEASURE_RETURN = CITH_VA_00147302,
        HOUSE_LEFT_MEASURE_RETURN = CITH_VA_00157739,
        HOUSE_RIGHT_MEASURE_RETURN = CITH_VA_00157A42,
        DIALOGUE_CONTINUE_MEASURE_RETURN = CITH_VA_00079A25,
        QUEUE_FULL_STRING_RETURN = CITH_VA_000D5EE6,
        QUEUE_STYLED_STRING_RETURN = CITH_VA_000D5FF2,
        TITLE_QUEUE_RETURN = CITH_VA_00147360,
        HOUSE_LEFT_QUEUE_RETURN = CITH_VA_00157783,
        HOUSE_RIGHT_QUEUE_RETURN = CITH_VA_00157AAB,
        HOUSE_MOVE_QUEUE_RETURN = CITH_VA_001579F0,
        DIALOGUE_CONTINUE_QUEUE_RETURN = CITH_VA_00079A91,
        FOOTER_MEASURE_RETURN = CITH_VA_00047CA1,
        FOOTER_QUEUE_RETURN = CITH_VA_00047D88,
        FRONT_SLIDER_MEASURE_RETURN = CITH_VA_0014AC1D,
        PAUSE_SLIDER_MEASURE_RETURN = CITH_VA_000BA7DD,
        PAUSE_BACK_MEASURE_RETURN = CITH_VA_000BADB7,
        PAUSE_BACK_QUEUE_RETURN = CITH_VA_000BAE1C,
        SOUND_MENU_OFFSET = 0xd0,
    };
    uint32_t caller = HLE_MEM32(g_esp);
    uint32_t frame = g_ebp;
    if (queue) {
        /* Styled labels pass through two framed text helpers. */
        if (caller != QUEUE_FULL_STRING_RETURN || HLE_MEM32(frame + 4) != QUEUE_STYLED_STRING_RETURN)
            return PROMPT_OTHER;
        frame = HLE_MEM32(frame);
        caller = HLE_MEM32(frame + 4);
    }
    if (caller == (queue ? FOOTER_QUEUE_RETURN : FOOTER_MEASURE_RETURN))
        return storage_prompt_context(queue ? HLE_MEM32(frame) : frame);
    if (caller == (queue ? PAUSE_BACK_QUEUE_RETURN : PAUSE_BACK_MEASURE_RETURN)) {
        const uint32_t root = hle_var_CITH_PauseMenuTable ? HLE_MEM32(hle_var_CITH_PauseMenuTable) : 0;
        if (root && HLE_MEM32((queue ? HLE_MEM32(frame) : frame) + 8) == root)
            return PROMPT_PAUSE_RESUME;
    }
    const int front_slider = caller == (queue ? FRONT_SLIDER_QUEUE_RETURN : FRONT_SLIDER_MEASURE_RETURN);
    if (front_slider || caller == (queue ? PAUSE_SLIDER_QUEUE_RETURN : PAUSE_SLIDER_MEASURE_RETURN)) {
        const uint32_t table_var = front_slider ? hle_var_CITH_FrontendMenuTable : hle_var_CITH_PauseMenuTable;
        const uint32_t table = table_var ? HLE_MEM32(table_var) : 0;
        const uint32_t menu_frame = queue ? HLE_MEM32(frame) : frame;
        if (table && HLE_MEM32(menu_frame + 8) == table + SOUND_MENU_OFFSET) {
            const unsigned row = HLE_MEM32(menu_frame - (front_slider ? CITH_FRONT_SLIDER_ROW_EBP_OFF : 0x90u));
            return row == 4u ? PROMPT_SOUND_MASTER_SLIDER : PROMPT_SOUND_SLIDER;
        }
    }
    if (caller == (queue ? TITLE_QUEUE_RETURN : TITLE_MEASURE_RETURN))
        return PROMPT_TITLE;
    if (caller == (queue ? HOUSE_LEFT_QUEUE_RETURN : HOUSE_LEFT_MEASURE_RETURN))
        return PROMPT_HOUSE_LEFT;
    if (caller == (queue ? HOUSE_RIGHT_QUEUE_RETURN : HOUSE_RIGHT_MEASURE_RETURN))
        return PROMPT_HOUSE_RIGHT;
    if (queue && caller == HOUSE_MOVE_QUEUE_RETURN)
        return PROMPT_HOUSE_MOVE;
    if (caller == (queue ? DIALOGUE_CONTINUE_QUEUE_RETURN : DIALOGUE_CONTINUE_MEASURE_RETURN))
        return PROMPT_DIALOGUE_CONTINUE;
    return PROMPT_OTHER;
}

static int delimiter(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '(' || c == ')' || c == ':' || c == '-' || c == '.' || c == ',';
}

static const char *glyph_control(unsigned char c)
{
    /* Verified sprites in the PAL BMPFONT atlas, not character-set aliases. */
    switch (c) {
    case 0x87: return "y";
    case 0x88: return "b";
    case 0x89: return "x";
    case 0x8a: return "a";
    default: return NULL;
    }
}

static size_t read_key(const char *control, char key[KEY_CAPACITY])
{
    if (!recomp_bindings_keyboard_label(0, control, key, KEY_CAPACITY)) return 0;
    size_t key_length = 0;
    while (key_length < KEY_CAPACITY && key[key_length]) {
        /* BMPFONT's byte-oriented repertoire does not accept UTF-8 labels. */
        if ((unsigned char)key[key_length] < ' ' || (unsigned char)key[key_length] > '~') return 0;
        ++key_length;
    }
    return key_length == KEY_CAPACITY ? 0 : key_length;
}

static size_t caption_prefix(const unsigned char *text, size_t length, unsigned char glyph)
{
    if (length < 3 || text[0] != glyph) return 0;
    size_t i = 1;
    if (text[i] == ' ') ++i;
    if (text[i++] != ':') return 0;
    if (i < length && text[i] == ' ') ++i;
    return i;
}

static int caption_equals(const unsigned char *text, size_t length, const char *caption)
{
    while (length && text[length - 1] == ' ') --length;
    return length == strlen(caption) && memcmp(text, caption, length) == 0;
}

static const char *house_caption(const unsigned char *text, size_t length, PromptContext context)
{
    static const struct { const char *select, *enter, *yes, *no; } labels[] = {
        {"Select", "Enter Level", "Yes", "No"},
        {"W\344hlen", "Level betreten", "Ja", "Nein"},
        {"S\351lectionner", "Entrer dans le niveau", "Oui", "Non"},
        {"Seleziona", "Entra nel livello", "S\354", "No"},
        {"Seleccionar", "Entrar en el nivel", "S\355", "No"},
    };
    const size_t i = caption_prefix(text, length, context == PROMPT_HOUSE_LEFT ? 0x8a : 0x88);
    if (!i) return NULL;
    for (size_t j = 0; j < sizeof(labels) / sizeof(labels[0]); ++j) {
        const char *answer = context == PROMPT_HOUSE_LEFT ? labels[j].yes : labels[j].no;
        if (caption_equals(text + i, length - i, answer))
            return answer;
        if (context == PROMPT_HOUSE_LEFT && caption_equals(text + i, length - i, labels[j].select))
            return labels[j].enter;
    }
    return NULL;
}

static const char *storage_caption(const unsigned char *text, size_t length, int select)
{
    static const struct { const char *proceed, *select, *cancel, *back; } labels[] = {
        {"Continue", "Select", "Cancel", "Back"},
        {"Weiter", "W\344hlen", "Abbrechen", "Zur\374ck"},
        {"Continuer", "S\351lectionner", "Annuler", "Retour"},
        {"Continua", "Seleziona", "Annulla", "Indietro"},
        {"Continuar", "Seleccionar", "Cancelar", "Atr\341s"},
    };
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i) {
        if (caption_equals(text, length, select ? labels[i].proceed : labels[i].cancel))
            return select ? labels[i].select : labels[i].back;
    }
    return NULL;
}

static const char *dialogue_caption(const unsigned char *text, size_t length)
{
    static const struct { const char *proceed, *keyboard; } labels[] = {
        {"Continue", "Press any key to continue"},
        {"Weiter", "Beliebige Taste dr\374cken"},
        {"Continuer", "Appuyez sur une touche"},
        {"Continua", "Premi un tasto per continuare"},
        {"Continuar", "Pulsa una tecla para continuar"},
    };
    const size_t prefix = caption_prefix(text, length, 0x8a);
    if (!prefix) return NULL;
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i)
        if (caption_equals(text + prefix, length - prefix, labels[i].proceed))
            return cith_level_fish_dialogue() ? labels[i].keyboard : labels[i].proceed;
    return NULL;
}

static size_t pause_resume_prompt(const unsigned char *text, size_t length, char out[PROMPT_CAPACITY])
{
    const size_t prefix = caption_prefix(text, length, 0x88);
    if (!prefix) return 0;
    const uint32_t root = HLE_MEM32(hle_var_CITH_PauseMenuTable);
    const char *resume = HLE_PTR(HLE_MEM32(HLE_MEM32(root) + 8)); /* Stock Continue row. */
    char key[KEY_CAPACITY] = {0};
    const size_t key_length = recomp_bindings_uses_keyboard(0) ? read_key("b", key) : 0;
    const size_t kept = key_length ? key_length : 1;
    const size_t resume_length = strlen(resume);
    const size_t count = kept + prefix - 1 + resume_length;
    if (count >= PROMPT_CAPACITY) return 0;
    if (key_length) memcpy(out, key, key_length);
    else out[0] = (char)text[0];
    memcpy(out + kept, text + 1, prefix - 1);
    memcpy(out + kept + prefix - 1, resume, resume_length + 1);
    return count;
}

static size_t fix_sound_arrows(const unsigned char *text, size_t length, char out[PROMPT_CAPACITY])
{
    enum { SUFFIX = 3 + SOUND_BAR_COUNT + 1 };
    if (length <= SUFFIX) return 0;
    const size_t start = length - SUFFIX;
    if (memcmp(text + start, "  [", 3) || text[length - 1] != ']') return 0;
    for (size_t i = 0; i < SOUND_BAR_COUNT; ++i)
        if (text[start + 3 + i] != '^' && text[start + 3 + i] != '|') return 0;

    /* BMPFONT '[' points right and ']' points left; keep the ten stock bars. */
    memcpy(out, text, length);
    out[start + 2] = ']';
    out[length - 1] = '[';
    out[length] = '\0';
    return length;
}

static size_t fix_master_slider(const unsigned char *text, size_t length, char out[PROMPT_CAPACITY])
{
    enum { SUFFIX = 3 + SOUND_BAR_COUNT + 1 };
    if (length <= SUFFIX) return 0;
    const size_t start = length - SUFFIX;
    if (memcmp(text + start, "  [", 3) || text[length - 1] != ']') return 0;
    for (size_t i = 0; i < SOUND_BAR_COUNT; ++i)
        if (text[start + 3 + i] != '^' && text[start + 3 + i] != '|') return 0;

    unsigned pct = cith_sound_master_percent();
    if (pct > 100u) pct = 100u;
    /* Reserve clean horizontal space between '<' (']') and '>' ('[') for the
     * graphical slider line + vertical thumb, followed by exact 0..100%. */
    char gap[MASTER_TRACK_SPACES];
    memset(gap, ' ', sizeof gap);
    int n = snprintf(out, PROMPT_CAPACITY, "%.*s  ]%.*s[ %3u%%",
                     (int)start, (const char *)text, MASTER_TRACK_SPACES, gap, pct);
    if (n <= 0 || (size_t)n >= PROMPT_CAPACITY)
        return 0;
    return (size_t)n;
}

static void record_sound_slider(uint32_t caller_ebp, const unsigned char *text, size_t length)
{
    enum {
        PAL_TEXT_X = CITH_VA_0024DC6C, PAL_TEXT_Y = CITH_VA_0024DC6E, PAL_TEXT_SCALE = CITH_VA_0024DC74,
        PAL_FONT_METRICS = CITH_VA_00271B80, FONT_STRIDE = 0x1408,
        GLYPH_STRIDE = 20, GLYPH_ADVANCE = 16, FONT_HEIGHT = 17,
    };
    const uint32_t styled_frame = HLE_MEM32(caller_ebp);
    const uint32_t menu_frame = HLE_MEM32(styled_frame);
    const int front = HLE_MEM32(styled_frame + 4) == FRONT_SLIDER_QUEUE_RETURN;
    const unsigned row = HLE_MEM32(menu_frame - (front ? CITH_FRONT_SLIDER_ROW_EBP_OFF : 0x90u));
    const uint8_t *font = HLE_PTR(PAL_FONT_METRICS + BMPFONT * FONT_STRIDE);
    float scale;
    memcpy(&scale, HLE_PTR(PAL_TEXT_SCALE), sizeof(scale));
    float pen = *(const int16_t *)HLE_PTR(PAL_TEXT_X);
    float positions[4] = {0};

    /* These two menus queue scaled BMPFONT from the already centered stock
     * origin. The draw's glyph advances include the actual translated text. */
    size_t right = length - 1, left = length - SOUND_BAR_COUNT - 2;
    int is_master = 0;
    if (text[right] != '[') {
        size_t found = length;
        for (size_t i = length; i > 0; --i) {
            if (text[i - 1] == '[') {
                found = i - 1;
                break;
            }
        }
        if (found == length || found < MASTER_TRACK_SPACES + 1u ||
            text[found - MASTER_TRACK_SPACES - 1u] != ']')
            return;
        right = found;
        left = found - MASTER_TRACK_SPACES - 1u;
        is_master = 1;
    }
    for (size_t i = 0; i < length; ++i) {
        const float next = pen + font[text[i] * GLYPH_STRIDE + GLYPH_ADVANCE] * scale;
        if (i == left) {
            positions[0] = pen;
            positions[1] = next;
        } else if (i == right) {
            positions[2] = pen;
            positions[3] = next;
        }
        pen = next;
    }
    const uint32_t menu = HLE_MEM32(menu_frame + 8);
    const float y = *(const int16_t *)HLE_PTR(PAL_TEXT_Y);
    const float height = font[FONT_HEIGHT] * scale;
    cith_sound_slider_layout(menu, row, y, height, positions);
    if (is_master && positions[2] > positions[1] + 10.0f) {
        int selected = *(const int16_t *)HLE_PTR(menu + 6) == (int16_t)row;
        cith_sound_slider_draw_master(positions[1] + 5.0f, positions[2] - 5.0f, y, height, selected);
    }
}

static size_t replace_prompt(const unsigned char *text, size_t length,
                             char out[PROMPT_CAPACITY], size_t *visible, PromptContext context)
{
    if (context == PROMPT_SOUND_SLIDER && *visible == length)
        return fix_sound_arrows(text, length, out);
    if (context == PROMPT_SOUND_MASTER_SLIDER && *visible == length) {
        const size_t count = fix_master_slider(text, length, out);
        if (count) {
            *visible = count;
            return count;
        }
    }
    if (context == PROMPT_PAUSE_RESUME && *visible == length) {
        const size_t count = pause_resume_prompt(text, length, out);
        if (count) {
            *visible = count;
            return count;
        }
    }
    const TitlePrompt *prompt = title_start_prompt(text, length);
    const char *caption = NULL;
    size_t prefix = 0;
    if (context == PROMPT_TITLE && prompt)
        caption = prompt->keyboard;
    if (context == PROMPT_HOUSE_LEFT || context == PROMPT_HOUSE_RIGHT)
        caption = house_caption(text, length, context);
    if (context == PROMPT_DIALOGUE_CONTINUE &&
        (cith_house_fish_dialogue() || cith_level_fish_dialogue()))
        caption = dialogue_caption(text, length);
    if (context == PROMPT_STORAGE_SELECT || context == PROMPT_STORAGE_BACK) {
        const int select = context == PROMPT_STORAGE_SELECT;
        prefix = caption_prefix(text, length, select ? 0x8a : 0x88);
        if (prefix) caption = storage_caption(text + prefix, length - prefix, select);
    }
    if (caption && *visible == length) {
        const int keyboard = recomp_bindings_uses_keyboard(0);
        const size_t kept = keyboard ? 0 : prefix;
        if (keyboard || kept) {
            const size_t count = kept + strlen(caption);
            memcpy(out, text, kept);
            memcpy(out + kept, caption, count - kept + 1);
            *visible = count;
            return count;
        }
    }
    const size_t start = prompt ? prompt->start : length;
    const size_t reveal = *visible;
    size_t written = 0;
    int keyboard = 0, changed = 0;
    for (size_t i = 0; i < length;) {
        const char *control = NULL;
        size_t token_length = 1;
        if (i == start) {
            token_length = sizeof("START") - 1;
            if (i + token_length <= reveal || i >= reveal)
                control = "start";
        } else if ((!i || delimiter(text[i - 1])) &&
                   (i + 1 == length || delimiter(text[i + 1]))) {
            control = glyph_control(text[i]);
        }
        if (control) {
            if (!keyboard && !(keyboard = recomp_bindings_uses_keyboard(0))) return 0;
            char key[KEY_CAPACITY] = {0};
            const size_t size = read_key(control, key);
            if (size) {
                if (written + size >= PROMPT_CAPACITY) return 0;
                memcpy(out + written, key, size);
                written += size;
                if (i + token_length <= reveal)
                    *visible = *visible - token_length + size;
                i += token_length;
                changed = 1;
                continue;
            }
        }
        if (written + 1 >= PROMPT_CAPACITY) return 0;
        out[written++] = (char)text[i++];
    }
    out[written] = '\0';
    return changed ? written : 0;
}

static uint32_t prepare_prompt_call(int queue, PromptContext context)
{
    const uint32_t esp = g_esp;
    /* SYSTEM uses the same byte values for accented letters. */
    if (!hle_var_CITH_MenuFontIndex ||
        *(const uint8_t *)HLE_PTR(hle_var_CITH_MenuFontIndex) != BMPFONT) return esp;
    const uint32_t string = HLE_ARG(0);
    const uint32_t length = queue ? (uint16_t)HLE_ARG(1) : HLE_ARG(1);
    size_t visible = queue ? (uint16_t)HLE_ARG(2) : length;
    if (!string || !length || length >= PROMPT_CAPACITY || visible > length) return esp;

    char replacement[PROMPT_CAPACITY];
    /* A typewriter dialog reveals original bytes; keep each visible key label whole. */
    const size_t count = replace_prompt(HLE_PTR(string), length, replacement, &visible, context);
    if (!count) return esp;

    /* The renderer consumes bytes synchronously. A temporary guest cdecl frame
     * gives the original both a translated pointer and its matching length. */
    const uint32_t frame_size = (uint32_t)((16 + count + 1 + 15) & ~(size_t)15);
    g_esp = esp - frame_size;
    HLE_MEM32(g_esp) = HLE_MEM32(esp);
    HLE_MEM32(g_esp + 4) = g_esp + 16;
    HLE_MEM32(g_esp + 8) = (uint32_t)count;
    if (queue) HLE_MEM32(g_esp + 12) = (uint32_t)visible;
    memcpy(HLE_PTR(g_esp + 16), replacement, count + 1);
    return esp;
}

#ifdef CITH_COOP_DIRECT_HOOKS
void __wrap_hle_CITH_MenuQueueText(void);
void __real_hle_CITH_MenuQueueText(void);
HLE_EXPORT(CITH_MenuQueueText) { __wrap_hle_CITH_MenuQueueText(); }
void __real_hle_CITH_MenuQueueText(void)
#else
HLE_EXPORT(CITH_MenuQueueText)
#endif
{
    if (cith_display_menu_intercept_text(HLE_ARG(0)))
        HLE_RETURN(0);
    const PromptContext context = prompt_context(1);
    cith_hud_tag_text(context == PROMPT_HOUSE_LEFT ? -1 :
                     (context == PROMPT_HOUSE_RIGHT || context == PROMPT_HOUSE_MOVE) ? 1 : 0);
    if (context == PROMPT_DIALOGUE_CONTINUE && cith_house_fish_dialogue()) {
        /* Match the exact stock text bounds, including localized widths. */
        const uint32_t frame = HLE_MEM32(HLE_MEM32(g_ebp));
        float xy[2], width;
        memcpy(&width, HLE_PTR(frame - 120u), sizeof(width));
        memcpy(xy, HLE_PTR(frame - 112u), sizeof(xy));
        cith_house_dialogue_continue_caption(xy[0], xy[1], width);
    }
    const uint32_t saved_ebp = g_ebp;
    const uint32_t esp = prepare_prompt_call(1, context);
    const uint32_t queue_frame = g_esp;
    HLE_CALL_ORIGINAL(CITH_MenuQueueText);
    g_ebp = saved_ebp;
    if ((context == PROMPT_SOUND_SLIDER || context == PROMPT_SOUND_MASTER_SLIDER) &&
        queue_frame != esp && g_eax)
        record_sound_slider(saved_ebp, HLE_PTR(HLE_MEM32(queue_frame + 4)), HLE_MEM32(queue_frame + 8));
    g_esp = esp;
}

HLE_EXPORT(CITH_MenuMeasureText)
{
    const uint32_t esp = prepare_prompt_call(0, prompt_context(0));
    HLE_CALL_ORIGINAL(CITH_MenuMeasureText);
    g_esp = esp;
}
