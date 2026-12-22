#ifndef CITH_PAL_AVATAR_FADE_H
#define CITH_PAL_AVATAR_FADE_H

#include <stdint.h>

/* Render-frame state only. Positions are the smoothed replicas, not network snapshots. */
void pal_avatar_fade_begin(uint32_t level, uint32_t room, const float camera[16],
                           const float local[3], uint64_t now_ms);
void pal_avatar_fade_peer(unsigned seat, const float position[3]);
void pal_avatar_fade_carry(unsigned seat, const float view[3], float radius);
float pal_avatar_opacity(unsigned seat);
float pal_avatar_carry_opacity(unsigned seat);
uint32_t pal_avatar_fade_argb(uint32_t color, float opacity);

#endif
