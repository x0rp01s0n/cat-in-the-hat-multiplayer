#ifndef CITH_PAL_PAUSE_H
#define CITH_PAL_PAUSE_H

#include <stdbool.h>

bool pal_pause_menu_open(void);
bool pal_host_pause_visible(void);
/* Local Cat hold for a guest pause or a synchronized bonus start. */
bool pal_pause_cat_frozen(void);

#endif
