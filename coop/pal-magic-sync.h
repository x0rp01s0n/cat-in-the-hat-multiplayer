#ifndef CITH_PAL_MAGIC_SYNC_H
#define CITH_PAL_MAGIC_SYNC_H

#include "pal-magic-stock.h"

bool pal_magic_sync_enabled(void);
void pal_magic_sync_local(PalMagicKey key);
void pal_magic_sync_poll(uint64_t now);
void pal_magic_sync_before_room_sweep(void);
/* Team wipe on a guest: drop its reports and the host's old state, then wait for the host's checkpoint. */
void pal_magic_sync_team_wipe(void);
/* Host, right before stock copies its restart snapshot back after a team wipe. */
void pal_magic_sync_checkpoint_loaded(void);
#ifdef CITH_TARGET_PS2
bool pal_magic_stock_allow_life_mirror(void);
#endif

#endif
