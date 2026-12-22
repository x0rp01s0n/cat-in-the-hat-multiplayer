#include "shared/cith_locales.h"
#include "shared/cith_menu_core.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static uint8_t g_ram[0x40000];

static CithGuestMem make_test_mem(void)
{
    CithGuestMem m = {g_ram, 0x3FFFFu, 0x1000u, (uint32_t)sizeof(g_ram)};
    return m;
}

static void write_str(const CithGuestMem *m, uint32_t va, const char *s)
{
    memcpy(cith_mem_ptr(m, va), s, strlen(s) + 1u);
}

static void test_locales_and_volume(void)
{
    assert(cith_preset_index_from_code(480) == 0);
    assert(cith_preset_index_from_code(720) == 1);
    assert(cith_preset_index_from_code(1080) == 2);
    assert(cith_preset_index_from_code(4096) == 5);

    assert(cith_game_language_index_from_code("en") == 0);
    assert(cith_game_language_index_from_code("DE") == 2);
    assert(strcmp(cith_language_code_from_game_index(2), "de") == 0);
    assert(strcmp(cith_locale_strings("de")->master_label, "Gesamt") == 0);

    assert(cith_master_percent_to_gain(0) == 0.0f);
    assert(cith_master_percent_to_gain(100) == 1.0f);
    assert(cith_master_percent_to_gain(50) > 0.20f && cith_master_percent_to_gain(50) < 0.35f);
    assert(cith_guest_vol_to_slider(cith_slider_to_guest_vol(8)) == 8);
    assert(cith_guest_vol_to_slider(cith_slider_to_guest_vol(10)) == 10);
}

static void test_prompt_formatting(void)
{
    CithPromptResult r;

    /* PS2 gameplay tutorial with Square (0x81) & Circle (0x82) & Cross (0x80) */
    const unsigned char tut[] = "Jump (\x80), slam (\x82), blast (\x81), shield (\x7f)!";
    cith_menu_core_format_prompt(tut, sizeof(tut) - 1u, sizeof(tut) - 1u,
                                 true, true, false, false, 80, "Master", "Press any key", &r);
    assert(r.changed);
    assert(strcmp(r.text, "Jump (Space), slam (F), blast (J), shield (Shift)!") == 0);

    /* Oldschool bindings */
    cith_menu_core_format_prompt(tut, sizeof(tut) - 1u, sizeof(tut) - 1u,
                                 true, false, false, false, 80, "Master", "Press any key", &r);
    assert(r.changed);
    assert(strcmp(r.text, "Jump (A), slam (F), blast (S), shield (D)!") == 0);

    /* Menu footer gets Enter / Esc */
    const unsigned char ftr[] = "\x80 : Select   \x7f : Back";
    cith_menu_core_format_prompt(ftr, sizeof(ftr) - 1u, sizeof(ftr) - 1u,
                                 true, true, true, false, 80, "Master", "Press any key", &r);
    assert(r.changed);
    assert(strcmp(r.text, "Enter : Select   Esc : Back") == 0);

    /* Sound Master slider */
    const unsigned char ms[] = "Master  [^^^^^^^^^^]";
    cith_menu_core_format_prompt(ms, sizeof(ms) - 1u, sizeof(ms) - 1u,
                                 true, true, true, true, 42, "Master", "Press any key", &r);
    assert(r.changed && r.is_slider && r.is_master_slider);
    assert(strstr(r.text, " 42%") != NULL);
    assert(strstr(r.text, "Master  ]") != NULL);
}

static void test_web_ui_click_and_slider_for_target(uint32_t font_stride, uint32_t glyph_stride, uint32_t adv_off)
{
    memset(g_ram, 0, sizeof(g_ram));
    const CithGuestMem mem = make_test_mem();
    const uint32_t font_va  = 0x2000u;
    const uint32_t style_va = 0x8000u;
    const uint32_t menu_va  = 0x9000u;
    const uint32_t items_va = 0x9100u;
    const uint32_t str0_va  = 0x9400u;
    const uint32_t str1_va  = 0x9440u;
    const uint32_t str2_va  = 0x9480u;
    const uint32_t combo_va = 0x9500u;

    /* Populate uniform 10px advance for all ASCII glyphs in BMPFONT (font 1) */
    for (uint32_t ch = 0u; ch < 128u; ++ch)
        cith_mem_w8(&mem, font_va + font_stride + ch * glyph_stride + adv_off, 10u);

    write_str(&mem, str0_va, "Start Game");
    write_str(&mem, str1_va, "Controls");
    write_str(&mem, str2_va, "Master");

    /* Menu with 3 rows: Start Game (action=0), Controls (combo=3), Master (slider=2) */
    cith_mem_w32(&mem, menu_va + CITH_MENU_OFF_ITEMS, items_va);
    cith_mem_w8(&mem,  menu_va + CITH_MENU_OFF_COUNT, 3u);
    cith_mem_w16(&mem, menu_va + CITH_MENU_OFF_SELECTED, 0u);
    cith_mem_w32(&mem, menu_va + CITH_MENU_OFF_STATE, CITH_MENU_STATE_ACTIVE);

    cith_mem_w32(&mem, items_va + 0u * CITH_MENU_ITEM_SIZE + CITH_ITEM_OFF_ACTION, CITH_MENU_ACT_OPEN_CHILD);
    cith_mem_w32(&mem, items_va + 0u * CITH_MENU_ITEM_SIZE + CITH_ITEM_OFF_TEXT, str0_va);

    cith_mem_w8(&mem, combo_va + 4u, 2u); /* 2 choices */
    cith_mem_w8(&mem, combo_va + 5u, 0u); /* Modern */
    cith_mem_w32(&mem, items_va + 1u * CITH_MENU_ITEM_SIZE + CITH_ITEM_OFF_ACTION, CITH_MENU_ACT_COMBO);
    cith_mem_w32(&mem, items_va + 1u * CITH_MENU_ITEM_SIZE + CITH_ITEM_OFF_TEXT, str1_va);
    cith_mem_w32(&mem, items_va + 1u * CITH_MENU_ITEM_SIZE + CITH_ITEM_OFF_TARGET, combo_va);

    cith_mem_w32(&mem, items_va + 2u * CITH_MENU_ITEM_SIZE + CITH_ITEM_OFF_ACTION, CITH_MENU_ACT_SLIDER);
    cith_mem_w32(&mem, items_va + 2u * CITH_MENU_ITEM_SIZE + CITH_ITEM_OFF_TEXT, str2_va);

    const CithFontMetricsCfg fcfg = {font_va, font_stride, glyph_stride, adv_off};
    CithMenuCoreState st;
    cith_menu_core_init(&st);

    /* Record row 0 at (200, 120) */
    cith_mem_w8(&mem, style_va + CITH_STYLE_OFF_FONT, CITH_FONT_BMPFONT);
    cith_mem_w16(&mem, style_va + CITH_STYLE_OFF_X, 200u);
    cith_mem_w16(&mem, style_va + CITH_STYLE_OFF_Y, 120u);
    cith_menu_core_record_draw(&st, &mem, &fcfg, style_va, menu_va, false, false, "Start Game", 10u, NULL);

    /* Record row 1 at (200, 160) */
    cith_mem_w16(&mem, style_va + CITH_STYLE_OFF_Y, 160u);
    cith_menu_core_record_draw(&st, &mem, &fcfg, style_va, menu_va, false, false, "Controls : Modern", 17u, NULL);

    /* Record row 2 (Master slider) at (200, 200) */
    CithPromptResult mr;
    const unsigned char raw_ms[] = "Master  [^^^^^^^^^^]";
    cith_menu_core_format_prompt(raw_ms, sizeof(raw_ms) - 1u, sizeof(raw_ms) - 1u,
                                 true, true, true, true, 50, "Master", "Press any key", &mr);
    cith_mem_w16(&mem, style_va + CITH_STYLE_OFF_Y, 200u);
    cith_menu_core_record_draw(&st, &mem, &fcfg, style_va, menu_va, false, false, mr.text, mr.len, &mr);

    /* Record Back footer at (420, 420) */
    cith_mem_w16(&mem, style_va + CITH_STYLE_OFF_X, 420u);
    cith_mem_w16(&mem, style_va + CITH_STYLE_OFF_Y, 420u);
    cith_menu_core_record_draw(&st, &mem, &fcfg, style_va, menu_va, false, false, "Esc : Cancel", 12u, NULL);

    /* 1. Passive hover over row 1 MUST NOT steal selection from row 0! */
    CithMouseSnapshot m = {240.0f, 172.0f, true, false, 0u, 0u};
    bool hov = false;
    CithMouseAction a = cith_menu_core_process_mouse(&st, &mem, menu_va, true, 50, &m, &hov);
    assert(hov && a.kind == CITH_MOUSE_ACTION_NONE);
    assert(cith_mem_r16(&mem, menu_va + CITH_MENU_OFF_SELECTED) == 0u);

    /* 2. Direct click on row 1 (Controls combo) selects row 1 AND toggles to Oldschool (1)! */
    m.left_down = true;
    m.left_click_gen = 1u;
    a = cith_menu_core_process_mouse(&st, &mem, menu_va, true, 50, &m, &hov);
    assert(a.kind == CITH_MOUSE_ACTION_COMBO_TOGGLED && a.new_value == 1);
    assert(cith_mem_r16(&mem, menu_va + CITH_MENU_OFF_SELECTED) == 1u);

    /* 3. Click on Master slider track midpoint (~50%) starts drag */
    const float mid_x = 0.5f * (st.master_slider.x0 + st.master_slider.x1);
    m.x = mid_x;
    m.y = 212.0f;
    m.left_click_gen = 2u;
    a = cith_menu_core_process_mouse(&st, &mem, menu_va, true, 50, &m, &hov);
    assert(a.kind == CITH_MOUSE_ACTION_MASTER_CHANGED && a.new_value >= 49 && a.new_value <= 51);
    assert(st.dragging_master);

    /* 4. Drag right to ~100% updates live, release flushes save */
    m.x = st.master_slider.x1;
    a = cith_menu_core_process_mouse(&st, &mem, menu_va, true, 50, &m, &hov);
    assert(a.kind == CITH_MOUSE_ACTION_MASTER_CHANGED && a.new_value == 100 && !a.should_save);
    m.left_down = false;
    a = cith_menu_core_process_mouse(&st, &mem, menu_va, true, 100, &m, &hov);
    assert(a.kind == CITH_MOUSE_ACTION_MASTER_CHANGED && a.new_value == 100 && a.should_save);

    /* 5. Click on row 0 ("Start Game") selects row 0 and confirms */
    m.x = 240.0f;
    m.y = 132.0f;
    m.left_down = true;
    m.left_click_gen = 3u;
    a = cith_menu_core_process_mouse(&st, &mem, menu_va, true, 100, &m, &hov);
    assert(a.kind == CITH_MOUSE_ACTION_CONFIRM && a.row_index == 0);
    assert(cith_mem_r16(&mem, menu_va + CITH_MENU_OFF_SELECTED) == 0u);

    /* 6. Click on Back footer ("Esc : Cancel") returns BACK */
    m.x = 460.0f;
    m.y = 430.0f;
    m.left_click_gen = 4u;
    a = cith_menu_core_process_mouse(&st, &mem, menu_va, true, 100, &m, &hov);
    assert(a.kind == CITH_MOUSE_ACTION_BACK);
}

static void test_key_routing(void)
{
    /* Live gameplay */
    CithUiContext gp = {false, false, false, false, false, false, false};
    CithKeyRouting r = cith_menu_core_route_keys(&gp);
    assert(r.enter_confirms && !r.esc_goes_back && r.esc_toggles_pause && r.allow_mouse_gameplay);

    /* Pause root: Esc goes Back (Triangle) cleanly closing Pause Root */
    CithUiContext pr = {false, true, true, false, false, false, false};
    r = cith_menu_core_route_keys(&pr);
    assert(r.enter_confirms && r.esc_goes_back && !r.esc_toggles_pause && !r.allow_mouse_gameplay);

    /* Pause submenu: Esc goes Back */
    CithUiContext ps = {false, true, false, false, false, false, false};
    r = cith_menu_core_route_keys(&ps);
    assert(r.enter_confirms && r.esc_goes_back && !r.esc_toggles_pause && !r.allow_mouse_gameplay);

    /* House Portal Confirm: Esc cancels portal, never opens Pause */
    CithUiContext hc = {false, false, false, false, true, false, false};
    r = cith_menu_core_route_keys(&hc);
    assert(r.enter_confirms && r.esc_goes_back && !r.esc_toggles_pause && !r.allow_mouse_gameplay);

    /* Save/Load screen: Esc goes Back (Triangle), never opens Pause */
    CithUiContext sv = {false, false, false, false, false, false, true};
    r = cith_menu_core_route_keys(&sv);
    assert(r.enter_confirms && r.esc_goes_back && !r.esc_toggles_pause && !r.allow_mouse_gameplay);
}

int main(void)
{
    test_locales_and_volume();
    test_prompt_formatting();
    /* Verify identical behavior on BOTH Xbox (stride=20, adv=16) and PS2 (stride=10, adv=8) layouts! */
    test_web_ui_click_and_slider_for_target(0x1408u, 20u, 16u);
    test_web_ui_click_and_slider_for_target(0x0A08u, 10u, 8u);
    test_key_routing();
    printf("shared_menu_core_test: ALL PASSED\n");
    return 0;
}
