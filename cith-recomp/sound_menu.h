#ifndef CITH_SOUND_MENU_H
#define CITH_SOUND_MENU_H

#include <stdint.h>

void cith_sound_slider_layout(uint32_t menu, unsigned row, float y, float height, const float x[4]);
void cith_sound_slider_draw_master(float x0, float x1, float y, float height, int selected);
void cith_sound_slider_flush_master(void);
void cith_sound_settings_tick(int editing);
uint32_t cith_sound_master_percent(void);
void cith_sound_master_set_percent(uint32_t pct);
void cith_sound_master_set_percent_live(uint32_t pct);
void cith_sound_master_step(int delta);
void cith_sound_reset_defaults(void);

int cith_display_menu_is_active(uint32_t menu);
int cith_display_panel_is_active(uint32_t menu);
int cith_display_menu_intercept_text(uint32_t text_addr);
void cith_display_menu_tick(uint32_t menu, int has_click, float click_x, float click_y, int wheel_delta);
void cith_display_menu_on_dir(int up, int down, int left, int right);
void cith_display_menu_on_confirm(void);
int cith_display_menu_on_cancel(void);
int cith_display_menu_want_return(void);
int cith_display_reopen_pending(void);
int cith_display_try_reopen(uint32_t table);

#endif
