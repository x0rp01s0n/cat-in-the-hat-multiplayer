#include "cith_menu_core.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static float clamp_f(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static bool ascii_contains_ci(const char *hay, size_t hay_len, const char *needle)
{
    const size_t nlen = strlen(needle);
    if (nlen == 0u || nlen > hay_len)
        return false;
    for (size_t i = 0u; i + nlen <= hay_len; ++i) {
        size_t j = 0u;
        while (j < nlen && tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j]))
            ++j;
        if (j == nlen)
            return true;
    }
    return false;
}

static float map_x_wide(float x, bool compress_x)
{
    return compress_x ? (320.0f + (x - 320.0f) * 0.75f) : x;
}

void cith_menu_core_init(CithMenuCoreState *st)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    st->master_row_index = -1;
}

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
                                  CithPromptResult *out)
{
    memset(out, 0, sizeof(*out));
    if (!raw || len == 0u || len >= CITH_MENU_PROMPT_CAP)
        return;

    /* 1. Sound menu sliders: detect stock "  [^^^^^^^^^^]" / "  [||||||||||]" pattern. */
    const size_t slider_suffix = 3u + 10u + 1u;
    if (len > slider_suffix &&
        memcmp(raw + (len - slider_suffix), "  [", 3u) == 0 &&
        raw[len - 1u] == ']') {
        bool all_bars = true;
        for (size_t i = 0u; i < 10u; ++i) {
            const unsigned char ch = raw[len - slider_suffix + 3u + i];
            if (ch != '^' && ch != '|') {
                all_bars = false;
                break;
            }
        }
        if (all_bars) {
            const size_t prefix_len = len - slider_suffix;
            const bool is_master =
                in_sound_menu &&
                ((master_label && prefix_len == strlen(master_label) &&
                  memcmp(raw, master_label, prefix_len) == 0) ||
                 (prefix_len == 6u && (memcmp(raw, "Master", 6u) == 0 || memcmp(raw, "Gesamt", 6u) == 0 ||
                                       memcmp(raw, "Global", 6u) == 0)) ||
                 (prefix_len == 7u && memcmp(raw, "General", 7u) == 0) ||
                 (prefix_len == 8u && memcmp(raw, "Generale", 8u) == 0));

            if (is_master) {
                char prefix[96];
                const size_t cp = prefix_len < sizeof(prefix) - 1u ? prefix_len : sizeof(prefix) - 1u;
                memcpy(prefix, raw, cp);
                prefix[cp] = '\0';

                char gap[CITH_MENU_MASTER_GAP_SPACES + 1];
                memset(gap, ' ', CITH_MENU_MASTER_GAP_SPACES);
                gap[CITH_MENU_MASTER_GAP_SPACES] = '\0';

                const int pct = clamp_int(master_volume_pct, 0, 100);
                const int written = snprintf(out->text, sizeof(out->text), "%s  ]%s[ %3d%%", prefix, gap, pct);
                if (written > 0) {
                    out->changed = true;
                    out->is_slider = true;
                    out->is_master_slider = true;
                    out->len = (size_t)written < sizeof(out->text) ? (size_t)written : sizeof(out->text) - 1u;
                    out->visible = out->len;
                }
                return;
            }

            /* Fix stock BMPFONT arrow direction: '[' points right, ']' points left! */
            memcpy(out->text, raw, len);
            out->text[len] = '\0';
            out->text[prefix_len + 2u] = ']';
            out->text[len - 1u] = '[';
            out->changed = true;
            out->is_slider = true;
            out->len = len;
            out->visible = len;
            return;
        }
    }

    /* 2. Keyboard/mouse prompt translation (keeps gamepad icons automatically when gamepad is active). */
    if (!uses_keyboard)
        return;

    const char *src = (const char *)raw;
    if (press_any_key_label && press_any_key_label[0] &&
        (ascii_contains_ci(src, len, "PRESS START") ||
         ascii_contains_ci(src, len, "START DR") ||
         ascii_contains_ci(src, len, "APPUYER SUR START") ||
         ascii_contains_ci(src, len, "PRESIONA START") ||
         ascii_contains_ci(src, len, "PREMI START"))) {
        const size_t n = strlen(press_any_key_label);
        const size_t cp = n < sizeof(out->text) - 1u ? n : sizeof(out->text) - 1u;
        memcpy(out->text, press_any_key_label, cp);
        out->text[cp] = '\0';
        out->changed = true;
        out->len = cp;
        out->visible = cp;
        return;
    }

    char src_z[CITH_MENU_PROMPT_CAP];
    memcpy(src_z, raw, len);
    src_z[len] = '\0';
    const bool is_menu_prompt = cith_prompt_is_menu_context(src_z, len, menu_open);

    size_t dst_len = 0u;
    size_t new_vis = visible;
    bool any_changed = false;
    for (size_t i = 0u; i < len; ++i) {
        const unsigned char c = raw[i];
        const bool is_face_btn = (c >= CITH_GLYPH_PS2_TRIANGLE && c <= CITH_GLYPH_PS2_CIRCLE) ||
                                 (c >= CITH_GLYPH_XBOX_Y && c <= CITH_GLYPH_XBOX_A);
        const bool standalone = (i == 0u || cith_prompt_is_delim(raw[i - 1u])) &&
                                (i + 1u == len || cith_prompt_is_delim(raw[i + 1u]));
        const char *key = (standalone || is_face_btn)
                              ? cith_keyboard_label_for_glyph(c, modern_controls, is_menu_prompt)
                              : NULL;
        if (key) {
            const size_t klen = strlen(key);
            const bool need_space = is_face_btn && i + 1u < len && !cith_prompt_is_delim(raw[i + 1u]);
            const size_t add_len = klen + (need_space ? 1u : 0u);
            if (dst_len + add_len < sizeof(out->text) - 1u) {
                memcpy(out->text + dst_len, key, klen);
                dst_len += klen;
                if (need_space)
                    out->text[dst_len++] = ' ';
                if (i < visible)
                    new_vis = new_vis - 1u + add_len;
                any_changed = true;
            }
        } else if (dst_len + 1u < sizeof(out->text) - 1u) {
            out->text[dst_len++] = (char)c;
        }
    }
    if (any_changed) {
        out->text[dst_len] = '\0';
        out->changed = true;
        out->len = dst_len;
        out->visible = new_vis < dst_len ? new_vis : dst_len;
    }
}

float cith_menu_core_measure_text(const CithGuestMem *mem,
                                  const CithFontMetricsCfg *font_cfg,
                                  uint8_t font_idx,
                                  const char *str,
                                  size_t len,
                                  float scale)
{
    if (!mem || !font_cfg || font_cfg->font_table_va == 0u || !str || len == 0u)
        return 0.0f;
    const uint32_t font_base = font_cfg->font_table_va + (uint32_t)font_idx * font_cfg->font_stride;
    float total_w = 0.0f;
    for (size_t i = 0u; i < len; ++i) {
        const uint8_t ch = (uint8_t)str[i];
        const uint8_t adv = cith_mem_r8(mem, font_base + (uint32_t)ch * font_cfg->glyph_stride + font_cfg->advance_off);
        total_w += (float)adv * scale;
    }
    return total_w;
}

void cith_menu_core_record_draw(CithMenuCoreState *st,
                                const CithGuestMem *mem,
                                const CithFontMetricsCfg *font_cfg,
                                uint32_t style_va,
                                uint32_t active_menu_va,
                                bool dialogue_active,
                                bool widescreen_compress_x,
                                const char *str,
                                size_t len,
                                const CithPromptResult *tr)
{
    if (!st || !mem || !font_cfg || style_va == 0u || !str || len == 0u)
        return;

    const uint8_t font_idx = cith_mem_r8(mem, style_va + CITH_STYLE_OFF_FONT);
    if (font_idx != CITH_FONT_BMPFONT)
        return;

    const uint16_t flags = cith_mem_r16(mem, style_va + CITH_STYLE_OFF_FLAGS);
    const float scale = (flags & CITH_FONT_FLAG_SCALED) ? cith_mem_rf32(mem, style_va + CITH_STYLE_OFF_SCALE) : 1.0f;
    const float start_x = (float)(int16_t)cith_mem_r16(mem, style_va + CITH_STYLE_OFF_X);
    const float start_y = (float)(int16_t)cith_mem_r16(mem, style_va + CITH_STYLE_OFF_Y);

    const bool is_slider = tr && tr->is_slider;
    const bool is_master = tr && tr->is_master_slider;

    size_t left_idx = (size_t)-1;
    size_t right_idx = (size_t)-1;
    if (is_slider) {
        for (size_t i = 0u; i < len; ++i) {
            if (str[i] == ']' && left_idx == (size_t)-1)
                left_idx = i;
            else if (str[i] == '[')
                right_idx = i;
        }
    }

    const uint32_t font_base = font_cfg->font_table_va + (uint32_t)font_idx * font_cfg->font_stride;
    float total_w = 0.0f;
    float left_arr_x0 = 0.0f, left_arr_x1 = 0.0f;
    float right_arr_x0 = 0.0f, right_arr_x1 = 0.0f;
    for (size_t i = 0u; i < len; ++i) {
        const uint8_t ch = (uint8_t)str[i];
        const uint8_t adv = cith_mem_r8(mem, font_base + (uint32_t)ch * font_cfg->glyph_stride + font_cfg->advance_off);
        const float cur_x = start_x + total_w;
        const float next_x = cur_x + (float)adv * scale;
        if (i == left_idx) {
            left_arr_x0 = cur_x;
            left_arr_x1 = next_x;
        }
        if (i == right_idx) {
            right_arr_x0 = cur_x;
            right_arr_x1 = next_x;
        }
        total_w += (float)adv * scale;
    }

    const uint8_t glyph_h = cith_mem_r8(mem, font_base + font_cfg->advance_off + 1u);
    const float base_h = (glyph_h >= 16u && glyph_h <= 64u) ? (float)glyph_h : 26.0f;
    const float row_h = (base_h * scale > 18.0f) ? (base_h * scale) : 18.0f;
    const uint64_t stamp = ++st->frame_stamp;

    /* Clickable dialogue continue prompt (mirrors Xbox menu_input.c:87-94). */
    if (dialogue_active && total_w > 0.0f && total_w < 640.0f &&
        (ascii_contains_ci(str, len, "Continue") || ascii_contains_ci(str, len, "Weiter") ||
         ascii_contains_ci(str, len, "Continuer") || ascii_contains_ci(str, len, "Continuar") ||
         ascii_contains_ci(str, len, "Continua"))) {
        st->dialogue_continue.valid = true;
        st->dialogue_continue.x0 = map_x_wide(start_x - 8.0f, widescreen_compress_x);
        st->dialogue_continue.y0 = start_y - 5.0f;
        st->dialogue_continue.x1 = map_x_wide(start_x + total_w + 8.0f, widescreen_compress_x);
        st->dialogue_continue.y1 = start_y + row_h + 6.0f;
        st->dialogue_continue.stamp = stamp;
    }

    if (!cith_mem_valid(mem, active_menu_va, CITH_MENU_STRUCT_SIZE))
        return;

    if (active_menu_va != st->hitbox_menu_va) {
        st->hitbox_menu_va = active_menu_va;
        memset(st->rows, 0, sizeof(st->rows));
        st->footer_select.valid = false;
        st->footer_back.valid = false;
        st->master_row_index = -1;
    }

    /* Record clickable bottom footer prompts ("Enter : Select", "Esc : Back" / "Space : Select", "F : Back"). */
    if (start_y >= 340.0f && (ascii_contains_ci(str, len, ": ") || ascii_contains_ci(str, len, " :"))) {
        if (ascii_contains_ci(str, len, "Esc") ||
            ascii_contains_ci(str, len, "F :") ||
            ascii_contains_ci(str, len, "F:")) {
            st->footer_back.valid = true;
            st->footer_back.x0 = map_x_wide(start_x - 10.0f, widescreen_compress_x);
            st->footer_back.y0 = start_y - 4.0f;
            st->footer_back.x1 = map_x_wide(start_x + total_w + 10.0f, widescreen_compress_x);
            st->footer_back.y1 = start_y + row_h + 4.0f;
            st->footer_back.stamp = stamp;
        } else if (ascii_contains_ci(str, len, "Enter") ||
                   ascii_contains_ci(str, len, "Space") ||
                   ascii_contains_ci(str, len, "Leertaste") ||
                   ascii_contains_ci(str, len, "Espace") ||
                   ascii_contains_ci(str, len, "Espacio") ||
                   ascii_contains_ci(str, len, "Spazio")) {
            st->footer_select.valid = true;
            st->footer_select.x0 = map_x_wide(start_x - 10.0f, widescreen_compress_x);
            st->footer_select.y0 = start_y - 4.0f;
            st->footer_select.x1 = map_x_wide(start_x + total_w + 10.0f, widescreen_compress_x);
            st->footer_select.y1 = start_y + row_h + 4.0f;
            st->footer_select.stamp = stamp;
        }
    }

    const uint32_t items_va = cith_mem_r32(mem, active_menu_va + CITH_MENU_OFF_ITEMS);
    const uint8_t item_count = cith_mem_r8(mem, active_menu_va + CITH_MENU_OFF_COUNT);
    const uint16_t selected = cith_mem_r16(mem, active_menu_va + CITH_MENU_OFF_SELECTED);
    if (!cith_mem_valid(mem, items_va, CITH_MENU_ITEM_SIZE))
        return;

    for (int i = 0; i < (int)item_count && i < CITH_MENU_MAX_ROWS; ++i) {
        const uint32_t item_va = items_va + (uint32_t)i * CITH_MENU_ITEM_SIZE;
        const uint32_t cap_ptr = cith_mem_r32(mem, item_va + CITH_ITEM_OFF_TEXT);
        char cap[96];
        const size_t cap_len = cith_mem_read_cstr(mem, cap_ptr, cap, sizeof(cap));
        if (cap_len == 0u)
            continue;

        const bool exact = (len == cap_len && memcmp(str, cap, cap_len) == 0);
        const bool prefix = (len > cap_len && memcmp(str, cap, cap_len) == 0 && str[cap_len] == ' ');
        if (!exact && !prefix)
            continue;

        CithRowHitbox *hb = &st->rows[i];
        hb->valid = true;
        hb->x0 = map_x_wide(start_x - 14.0f, widescreen_compress_x);
        /* STRING_RenderString / CITH_MenuQueueText draws glyphs from y0=start_y down to y1=start_y+row_h. */
        hb->y0 = start_y - 3.0f;
        hb->x1 = map_x_wide(start_x + total_w + 14.0f, widescreen_compress_x);
        hb->y1 = start_y + row_h + 3.0f;
        hb->is_slider = is_slider;
        hb->is_master = is_master;
        /* Generous arrow hitboxes matching Xbox menu_input.c:304 (-12..+4 and -4..+12). */
        hb->left_arr_x0 = map_x_wide(left_arr_x0 - 12.0f, widescreen_compress_x);
        hb->left_arr_x1 = map_x_wide(left_arr_x1 + 4.0f, widescreen_compress_x);
        hb->right_arr_x0 = map_x_wide(right_arr_x0 - 4.0f, widescreen_compress_x);
        hb->right_arr_x1 = map_x_wide(right_arr_x1 + 12.0f, widescreen_compress_x);
        hb->track_x0 = map_x_wide(left_arr_x1 + 5.0f, widescreen_compress_x);
        hb->track_x1 = map_x_wide(right_arr_x0 - 5.0f, widescreen_compress_x);

        if (is_master && right_arr_x0 > left_arr_x1 + 8.0f) {
            st->master_row_index = i;
            st->master_slider.visible = true;
            st->master_slider.selected = (selected == (uint16_t)i);
            st->master_slider.x0 = hb->track_x0;
            st->master_slider.x1 = hb->track_x1;
            st->master_slider.y = start_y;
            st->master_slider.h = row_h;
            st->master_slider.left_arr_x0 = map_x_wide(left_arr_x0, widescreen_compress_x);
            st->master_slider.left_arr_x1 = map_x_wide(left_arr_x1, widescreen_compress_x);
            st->master_slider.right_arr_x0 = map_x_wide(right_arr_x0, widescreen_compress_x);
            st->master_slider.right_arr_x1 = map_x_wide(right_arr_x1, widescreen_compress_x);
            st->master_slider.stamp = stamp;
        }
        break;
    }
}

static bool pt_in_rect(float x, float y, float x0, float y0, float x1, float y1)
{
    return x >= x0 && x <= x1 && y >= y0 && y <= y1;
}

CithMouseAction cith_menu_core_process_mouse(CithMenuCoreState *st,
                                             const CithGuestMem *mem,
                                             uint32_t menu_va,
                                             bool is_sound_menu,
                                             int current_master_pct,
                                             const CithMouseSnapshot *mouse,
                                             bool *out_hovering_any)
{
    CithMouseAction act;
    memset(&act, 0, sizeof(act));
    if (out_hovering_any)
        *out_hovering_any = false;

    if (!st || !mem || !mouse || !mouse->in_viewport ||
        !cith_mem_valid(mem, menu_va, CITH_MENU_STRUCT_SIZE) ||
        menu_va != st->hitbox_menu_va) {
        if (st) {
            if (mouse) {
                st->last_left_gen = mouse->left_click_gen;
                st->last_right_gen = mouse->right_click_gen;
            }
            if (!mem || !cith_mem_valid(mem, menu_va, CITH_MENU_STRUCT_SIZE))
                st->last_menu_va = 0u;
            if (st->dragging_master) {
                st->dragging_master = false;
                act.kind = CITH_MOUSE_ACTION_MASTER_CHANGED;
                act.new_value = clamp_int(current_master_pct, 0, 100);
                act.should_save = true;
            }
        }
        return act;
    }

    const uint32_t state = cith_mem_r32(mem, menu_va + CITH_MENU_OFF_STATE);
    if (state != CITH_MENU_STATE_IDLE && state != CITH_MENU_STATE_ACTIVE) {
        st->last_left_gen = mouse->left_click_gen;
        st->last_right_gen = mouse->right_click_gen;
        return act;
    }

    const bool menu_changed = (menu_va != st->last_menu_va);
    st->last_menu_va = menu_va;
    const bool l_click = (!menu_changed && mouse->left_click_gen != st->last_left_gen);
    const bool r_click = (!menu_changed && mouse->right_click_gen != st->last_right_gen);
    st->last_left_gen = mouse->left_click_gen;
    st->last_right_gen = mouse->right_click_gen;

    /* Flush dragged Master volume to disk immediately on mouse release (matches Xbox menu_input.c:268-272). */
    if (!mouse->left_down && st->dragging_master) {
        st->dragging_master = false;
        act.kind = CITH_MOUSE_ACTION_MASTER_CHANGED;
        act.new_value = clamp_int(current_master_pct, 0, 100);
        act.should_save = true;
        return act;
    }

    const uint8_t item_count = cith_mem_r8(mem, menu_va + CITH_MENU_OFF_COUNT);
    const uint32_t items_va = cith_mem_r32(mem, menu_va + CITH_MENU_OFF_ITEMS);
    if (!cith_mem_valid(mem, items_va, CITH_MENU_ITEM_SIZE))
        return act;

    /* Continuous Master slider track drag */
    if (is_sound_menu && st->dragging_master &&
        st->master_row_index >= 0 && st->master_row_index < CITH_MENU_MAX_ROWS) {
        const CithRowHitbox *hb = &st->rows[st->master_row_index];
        if (hb->valid && hb->is_master && hb->track_x1 > hb->track_x0 + 2.0f) {
            cith_mem_w16(mem, menu_va + CITH_MENU_OFF_SELECTED, (uint16_t)st->master_row_index);
            const float t = clamp_f((mouse->x - hb->track_x0) / (hb->track_x1 - hb->track_x0), 0.0f, 1.0f);
            const int pct = (int)(t * 100.0f + 0.5f);
            if (pct != current_master_pct) {
                act.kind = CITH_MOUSE_ACTION_MASTER_CHANGED;
                act.row_index = st->master_row_index;
                act.new_value = clamp_int(pct, 0, 100);
                act.should_save = false;
            }
            if (out_hovering_any)
                *out_hovering_any = true;
            return act;
        }
    }

    int hovered_row = -1;
    for (int i = 0; i < (int)item_count && i < CITH_MENU_MAX_ROWS; ++i) {
        const CithRowHitbox *hb = &st->rows[i];
        if (hb->valid && pt_in_rect(mouse->x, mouse->y, hb->x0, hb->y0, hb->x1, hb->y1)) {
            hovered_row = i;
            break;
        }
    }
    if (out_hovering_any)
        *out_hovering_any = (hovered_row >= 0);

    /* Right-click anywhere in a menu backs out cleanly. */
    if (r_click) {
        act.kind = CITH_MOUSE_ACTION_BACK;
        return act;
    }

    if (!l_click)
        return act;

    /* Click on Back / Select footer buttons */
    if (hovered_row < 0) {
        if (st->footer_back.valid &&
            pt_in_rect(mouse->x, mouse->y, st->footer_back.x0, st->footer_back.y0,
                       st->footer_back.x1, st->footer_back.y1)) {
            act.kind = CITH_MOUSE_ACTION_BACK;
            return act;
        }
        if (st->footer_select.valid &&
            pt_in_rect(mouse->x, mouse->y, st->footer_select.x0, st->footer_select.y0,
                       st->footer_select.x1, st->footer_select.y1)) {
            act.kind = CITH_MOUSE_ACTION_CONFIRM;
            return act;
        }
        return act;
    }

    const uint32_t item_va = items_va + (uint32_t)hovered_row * CITH_MENU_ITEM_SIZE;
    const uint32_t item_action = cith_mem_r32(mem, item_va + CITH_ITEM_OFF_ACTION);
    const uint32_t item_flags = cith_mem_r32(mem, item_va + CITH_ITEM_OFF_FLAGS);
    if (item_flags == 2u || item_flags == 3u)
        return act;

    /* Web-UI direct click: select clicked row right now without waiting for hover. */
    cith_mem_w16(mem, menu_va + CITH_MENU_OFF_SELECTED, (uint16_t)hovered_row);
    const CithRowHitbox *hb = &st->rows[hovered_row];

    if (item_action == CITH_MENU_ACT_SLIDER && hb->is_slider) {
        if (hb->is_master) {
            int pct = current_master_pct;
            if (mouse->x >= hb->left_arr_x0 && mouse->x <= hb->left_arr_x1) {
                pct = clamp_int(current_master_pct - 1, 0, 100);
            } else if (mouse->x >= hb->right_arr_x0 && mouse->x <= hb->right_arr_x1) {
                pct = clamp_int(current_master_pct + 1, 0, 100);
            } else if (mouse->x >= hb->track_x0 - 4.0f && mouse->x <= hb->track_x1 + 4.0f &&
                       hb->track_x1 > hb->track_x0 + 2.0f) {
                st->dragging_master = true;
                const float t = clamp_f((mouse->x - hb->track_x0) / (hb->track_x1 - hb->track_x0), 0.0f, 1.0f);
                pct = clamp_int((int)(t * 100.0f + 0.5f), 0, 100);
            } else {
                return act;
            }
            act.kind = CITH_MOUSE_ACTION_MASTER_CHANGED;
            act.row_index = hovered_row;
            act.new_value = pct;
            act.should_save = true;
            return act;
        } else {
            const int cur_val = (int)cith_mem_r32(mem, item_va + CITH_ITEM_OFF_TARGET);
            int new_val = cur_val;
            if (mouse->x >= hb->left_arr_x0 && mouse->x <= hb->left_arr_x1) {
                new_val = clamp_int(cur_val - 1, 0, 10);
            } else if (mouse->x >= hb->right_arr_x0 && mouse->x <= hb->right_arr_x1) {
                new_val = clamp_int(cur_val + 1, 0, 10);
            } else if (mouse->x >= hb->track_x0 - 2.0f && mouse->x <= hb->track_x1 + 2.0f &&
                       hb->track_x1 > hb->track_x0 + 2.0f) {
                const float t = clamp_f((mouse->x - hb->track_x0) / (hb->track_x1 - hb->track_x0), 0.0f, 1.0f);
                new_val = clamp_int((int)(t * 10.0f + 0.5f), 0, 10);
            }
            if (new_val != cur_val) {
                cith_mem_w32(mem, item_va + CITH_ITEM_OFF_TARGET, (uint32_t)new_val);
                act.kind = CITH_MOUSE_ACTION_SLIDER_CHANGED;
                act.row_index = hovered_row;
                act.new_value = new_val;
                act.should_save = true;
            }
            return act;
        }
    }

    if (item_action == CITH_MENU_ACT_COMBO) {
        const uint32_t combo_va = cith_mem_r32(mem, item_va + CITH_ITEM_OFF_TARGET);
        if (cith_mem_valid(mem, combo_va, 8u)) {
            const uint8_t cnt = cith_mem_r8(mem, combo_va + 4u);
            const uint8_t cur = cith_mem_r8(mem, combo_va + 5u);
            if (cnt > 0u) {
                const uint8_t next = (uint8_t)((cur + 1u) % cnt);
                cith_mem_w8(mem, combo_va + 5u, next);
                act.kind = CITH_MOUSE_ACTION_COMBO_TOGGLED;
                act.row_index = hovered_row;
                act.combo_va = combo_va;
                act.new_value = (int)next;
                act.should_save = true;
            }
        }
        return act;
    }

    /* Normal submenu / callback / return row: confirm immediately! */
    act.kind = CITH_MOUSE_ACTION_CONFIRM;
    act.row_index = hovered_row;
    return act;
}

void cith_menu_core_sync_mouse_gens(CithMenuCoreState *st, uint32_t left_gen, uint32_t right_gen)
{
    if (!st)
        return;
    st->last_left_gen = left_gen;
    st->last_right_gen = right_gen;
    st->last_menu_va = 0u;
    st->dragging_master = false;
}

CithKeyRouting cith_menu_core_route_keys(const CithUiContext *ctx)
{
    CithKeyRouting r;
    r.enter_confirms = true; /* Enter always confirms (Cross/A), never triggers Pause */
    const bool back_ctx = ctx && (ctx->in_frontend ||
                                  ctx->menu_active ||
                                  ctx->house_confirm_active ||
                                  ctx->save_screen_active);
    r.esc_goes_back = back_ctx;
    r.esc_toggles_pause = !back_ctx;
    r.allow_mouse_gameplay = ctx ? (!ctx->in_frontend && !ctx->menu_active &&
                                    !ctx->dialogue_active && !ctx->house_confirm_active &&
                                    !ctx->sound_menu_active && !ctx->save_screen_active)
                                 : true;
    return r;
}
