#ifndef PAL_HOUSE_MIRROR_H
#define PAL_HOUSE_MIRROR_H

#include <stdbool.h>

bool pal_house_draws_host(void);
bool pal_house_draw_cat_begin(float saved[16]);
void pal_house_draw_cat_end(const float saved[16]);

#endif
