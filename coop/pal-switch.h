#ifndef CITH_PAL_SWITCH_H
#define CITH_PAL_SWITCH_H

#include <stdbool.h>
#include <stdint.h>

void pal_switch_poll(uint32_t visit, uint32_t level, uint64_t now_ms);
void pal_switch_set_epoch(uint32_t epoch);
void pal_switch_apply_goonamite(void);
uint32_t pal_switch_start_ms(uint16_t id);

#ifdef CITH_TARGET_PS2
bool pal_switch_stock_ready(uint32_t level);
bool pal_switch_stock_apply(uint16_t id, uint16_t value, uint32_t start_ms);
void pal_switch_record_local(uint16_t id, bool active);
bool pal_switch_record_edge(uint16_t id, bool active, bool spline, bool stock_restore);
bool pal_switch_is_replaying(void);
void pal_switch_reset_room_applied(void);
#endif

#endif
