#ifndef CITH_PAL_PAUSE_NICKNAME_H
#define CITH_PAL_PAUSE_NICKNAME_H

#include <stdbool.h>
#include <stdint.h>

void pal_pause_nickname_install(uint32_t root);
void pal_pause_nickname_cancel(void);
bool pal_pause_nickname_button(uint32_t caller, int *pressed);

#endif
