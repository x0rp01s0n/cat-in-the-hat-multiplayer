#ifndef CITH_PAL_MENU_PAINT_H
#define CITH_PAL_MENU_PAINT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct { float x, y, z, rhw; uint32_t color; } PalMenuVertex;

void pal_menu_paint_text(const char *text, int x, int y, float scale, bool dim);
unsigned pal_menu_paint_width(const char *text, unsigned limit);
void pal_menu_paint_rect(PalMenuVertex *out, float x, float y, float w, float h, uint32_t color);
void pal_menu_paint_draw(PalMenuVertex *points, unsigned count);

#endif
