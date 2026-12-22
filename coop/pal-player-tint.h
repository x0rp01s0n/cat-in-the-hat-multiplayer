#ifndef CITH_PAL_PLAYER_TINT_H
#define CITH_PAL_PLAYER_TINT_H

typedef struct {
    float fur[4];
    float accent[4];
} PalPlayerTint;

enum { PAL_CAT_COLORS = 9 };

/* UI and rescue accent colors, independent of the Cat's procedural material.
 * Palette IDs are 1-9; parts are body (0), hat (1), and umbrella (2). */
PalPlayerTint pal_player_tint(unsigned color, unsigned part);
/* Returns the allowed material channels for a stock indexed mesh section. */
unsigned pal_player_material_mask(unsigned color, unsigned part, unsigned section);
unsigned pal_player_color(unsigned seat);

#endif
