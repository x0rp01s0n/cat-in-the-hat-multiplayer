#ifndef CITH_PAL_BOSS_SUPPLY_H
#define CITH_PAL_BOSS_SUPPLY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void pal_boss_supply_poll(int role, uint32_t visit, uint32_t level, uint64_t now);
bool pal_boss_supply_crate(uint32_t actor);
void pal_boss_supply_moved(uint32_t pc, uint32_t actor, uint32_t from, uint32_t to);

#ifdef CITH_TARGET_PS2
typedef struct {
    uint32_t level, room, crate, drop, spawn_timer;
    uint32_t hp, cat_x, cat_z, level_info, level_markers;
    uint32_t active_boxes, retired_boxes, active_items, retired_items;
} PalBossSupplyStockAddrs;

typedef struct {
    bool active, restore_hp_only, restore_cat, has_origin, want_drop, want_collect;
    uint8_t actual_hp;
    uint32_t crate, drop;
    float cat[2], origin[2], before;
} PalBossSupplyTickFrame;

uint8_t *pal_boss_supply_stock_rdram(void);
const PalBossSupplyStockAddrs *pal_boss_supply_stock_addrs(void);
void pal_boss_supply_stock_retire_drop(uint32_t actor);

void pal_boss_supply_tick_pre(PalBossSupplyTickFrame *st);
void pal_boss_supply_tick_post(const PalBossSupplyTickFrame *st);
#endif

#ifdef __cplusplus
}
#endif

#endif
