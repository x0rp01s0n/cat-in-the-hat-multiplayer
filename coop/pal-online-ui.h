#ifndef CITH_PAL_ONLINE_UI_H
#define CITH_PAL_ONLINE_UI_H

#include <stdbool.h>

/* Shared 640x480 opt-in, privacy warning, host modal, lobby settings,
 * server browser, password prompt, and room-code UI rendered identically
 * on both Xbox and PS2 via pal_menu_paint_*. */

/* ---- Server Browser Modal (Filter, Search, Sort, Online Opt-in/Opt-out) ---- */
void pal_online_browser_open(void);
void pal_online_browser_close(void);
bool pal_online_browser_active(void);
bool pal_online_browser_tick(void);
void pal_online_browser_draw(void);
bool pal_online_browser_click(float x, float y);

/* ---- Host Multiplayer + Lobby Created Modal (2-step) ---- */
void pal_online_host_modal_open(void);
void pal_online_host_modal_cancel(void);
bool pal_online_host_modal_active(void);
void pal_online_host_modal_tick(void);
void pal_online_host_modal_draw(void);
bool pal_online_host_modal_click(float x, float y);
bool pal_online_host_modal_right_click(float x, float y);
/* Returns 0=still open, 1=start game (*out_online set), -1=cancelled. */
int  pal_online_host_modal_take_result(bool *out_online);

/* ---- Guest Connected / Waiting Lobby Modal ---- */
void pal_online_guest_lobby_open(void);
void pal_online_guest_lobby_close(void);
bool pal_online_guest_lobby_active(void);
bool pal_online_guest_lobby_tick(void);
void pal_online_guest_lobby_draw(void);
bool pal_online_guest_lobby_click(float x, float y);

/* ---- In-Game Host Lobby Settings Modal (Pause Menu) ---- */
void pal_online_lobby_settings_open(void);
void pal_online_lobby_settings_close(void);
bool pal_online_lobby_settings_active(void);
bool pal_online_lobby_settings_tick(void);
void pal_online_lobby_settings_draw(void);
bool pal_online_lobby_settings_click(float x, float y);
bool pal_online_lobby_settings_right_click(float x, float y);

/* ---- Shared Password Prompt Modal (Browser & Direct Code/IP) ---- */
void pal_online_pw_prompt_open_browser(unsigned raw_index, const char *label);
void pal_online_pw_prompt_open_direct(const char *target, const char *label);
void pal_online_pw_prompt_close(void);
bool pal_online_pw_prompt_active(void);
/* Returns 0=still open, 1=joined successfully, -1=cancelled. */
int  pal_online_pw_prompt_tick(void);
void pal_online_pw_prompt_draw(void);
bool pal_online_pw_prompt_click(float x, float y);

/* ---- Compact Room-Code Bar (Host Menu & Pause Menu only!) ---- */
void pal_online_room_bar_draw(float x, float y);
bool pal_online_room_bar_click(float x, float y, float click_x, float click_y);

#endif
