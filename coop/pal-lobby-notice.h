#ifndef CITH_PAL_LOBBY_NOTICE_H
#define CITH_PAL_LOBBY_NOTICE_H

#include <stdint.h>

/* Enqueue a sleek temporary HUD/menu notification toast (e.g. player joined/left,
 * host closed session). Safe to call from game frames in Frontend, House, or Levels. */
void pal_lobby_notice_push(const char *message, uint32_t accent_argb, uint32_t duration_ms);

#endif
