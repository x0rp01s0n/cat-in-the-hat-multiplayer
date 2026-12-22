#ifndef CITH_PAL_MAGIC_STOCK_H
#define CITH_PAL_MAGIC_STOCK_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t level, id;
    uint32_t subtype;
} PalMagicKey;

enum { PAL_PICKUP_HEART = 6, PAL_PICKUP_CLAPPER = 15, PAL_TEAM_LIVES_MAX = 99 };

static inline bool pal_pickup_shared_subtype(unsigned subtype)
{
    return subtype < 4 || subtype == PAL_PICKUP_HEART || subtype == PAL_PICKUP_CLAPPER;
}

/* Shared authored pickups; dynamic drops never produce a live key. */
bool pal_magic_live_actor(uint32_t actor, PalMagicKey *out);
bool pal_magic_stock_has(PalMagicKey key);
/* Mark the current stock ledger once. Local stock awards pass award=false. */
bool pal_magic_stock_apply(PalMagicKey key, bool award);
unsigned pal_magic_stock_score(unsigned level);
void pal_magic_stock_set_score(unsigned level, unsigned total);
unsigned pal_magic_stock_value(PalMagicKey key);
unsigned pal_magic_stock_clappers(unsigned level);
void pal_magic_stock_set_clappers(unsigned level, unsigned total);
unsigned pal_magic_stock_lives(void);
void pal_magic_stock_set_lives(unsigned lives);
void pal_magic_stock_finish_heart_flights(void);
/* Retire one marked, loaded actor without awarding, outside stock iteration. */
bool pal_magic_stock_remove(PalMagicKey key);
/* Recheck authored crate contents after stock has detached/released them. */
void pal_magic_stock_sweep_box_children(void);

#endif
