#ifndef CITH_PAL_SPRITE_H
#define CITH_PAL_SPRITE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float x, y, z;
    uint32_t color;
    float u, v;
    uint32_t padding[2];
} PalSpriteVertex;

typedef struct {
    PalSpriteVertex vertex[4];
} PalSpriteQuad;

/* These stock rendering calls use guest registers; post-draw hooks restore them. */
bool pal_sprite_project(const float world[3], float view[3]);
uint32_t pal_sprite_texture(uint32_t storage, uint32_t name);
PalSpriteQuad pal_sprite_billboard(const float view[3], float radius, uint32_t color);
bool pal_sprite_draw(uint32_t texture, float depth_bias, const PalSpriteQuad *quads,
                          unsigned count);
bool pal_sprite_draw_text(uint32_t texture, const PalSpriteQuad *quads, unsigned count, bool overlay);

#endif
