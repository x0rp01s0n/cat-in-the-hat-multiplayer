#ifndef CITH_PAL_PLAYER_STOCK_H
#define CITH_PAL_PLAYER_STOCK_H

#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-player.h"

#ifndef CITH_TARGET_PS2
static inline bool pal_player_stock_is_cat_body_resource(uint32_t resource)
{
    /* House scenes can bind a different AnimEntry to the Player model. */
    return resource == CITH_VA_002DD4E0; /* TheCat */
}
#endif

/* PAL color-pass wrappers. No gameplay object is created for a peer. */
void __wrap_sub_000429A0(void);
void __wrap_sub_00055B40(void);
/* Existing team adapter uses 0=local and 1=its original paired peer. */
bool pal_player_stock_render_position(uint32_t level, uint32_t room, unsigned side, float out[3]);
bool pal_player_stock_render_seat_position(uint32_t level, uint32_t room, unsigned seat, float out[3]);
bool pal_player_stock_tag_anchor(uint32_t level, uint32_t room, unsigned seat, float out[3]);
unsigned pal_player_stock_render_traversal(uint32_t level, uint32_t room,
                                          PalTraversalShell out[PAL_PLAYER_SEATS + 1]);

#endif
