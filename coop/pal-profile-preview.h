#ifndef CITH_PAL_PROFILE_PREVIEW_H
#define CITH_PAL_PROFILE_PREVIEW_H

#include <stdbool.h>
#include <stdint.h>

/* Draw a private native Cat in logical 640x480 UI coordinates. */
bool pal_profile_preview_draw(float center_x, float bottom_y, float height, unsigned palette);
bool pal_profile_preview_part(uint32_t model, unsigned *part, unsigned *palette, float *viewport_height);
void pal_profile_preview_release(void);

#endif
