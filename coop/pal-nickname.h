#ifndef CITH_PAL_NICKNAME_H
#define CITH_PAL_NICKNAME_H

#include <stdbool.h>

enum { PAL_NICKNAME_WIDTH = 236, PAL_NICKNAME_HEIGHT = 31, PAL_PROFILE_X = 320, PAL_PROFILE_Y = 230 };
enum { PAL_LOAD_PROFILE_X = 478, PAL_LOAD_PROFILE_Y = 222,
       PAL_LOAD_PROFILE_WIDTH = 124, PAL_LOAD_PROFILE_HEIGHT = 174 };

bool pal_nickname_available(void);
void pal_nickname_begin(void);
bool pal_nickname_editing(void);
bool pal_nickname_join_pending(void);
bool pal_nickname_tick(void);
bool pal_nickname_tab(void);
void pal_nickname_cancel(void);
void pal_nickname_action_click(float dx, float dy);
void pal_nickname_draw(float x, float y, bool editor);
void pal_nickname_draw_host(void);

#endif
