#ifndef CITH_PAL_WORLD_TEXT_H
#define CITH_PAL_WORLD_TEXT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const char *text;
    float y, height;
    uint32_t color, outline;
    bool badge_gradient;
} PalWorldTextLine;

/* Draws centered PAL BMPFONT glyphs at a previously projected world position. */
float pal_world_text_width(const char *text, float height);
bool pal_world_text_draw(const float view[3], const PalWorldTextLine *lines, unsigned count,
                         bool rounded_background);
void pal_player_tags_draw(uint32_t level, uint32_t room);
void pal_player_tag_draw(unsigned seat, const float anchor[3]);
void pal_player_tag_draw_seat(unsigned seat, const float anchor[3], bool allow_local);

#endif
