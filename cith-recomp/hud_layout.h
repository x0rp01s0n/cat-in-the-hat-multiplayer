#ifndef CITH_HUD_LAYOUT_H
#define CITH_HUD_LAYOUT_H

/* Tag the next stock font queue record: left (-1), right (+1), or the
 * current HUD item (0, which leaves ordinary menus at stock placement). */
void cith_hud_tag_text(int side);

/* Pin the boss health bar (slot 10 fill + frame) to the 16:9 right HUD edge. */
void cith_hud_boss_bar_begin(void);
void cith_hud_boss_bar_end(void);

/* Keep the 9-slice dialogue panel (sub_000F55D0) inside the centred 4:3 box so
 * its middle strip (>75% width) does not escape 2D squeeze past the 4 corners. */
void cith_hud_dialogue_begin(void);
void cith_hud_dialogue_end(void);

#endif
