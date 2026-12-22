#ifndef CITH_PAL_KEY_H
#define CITH_PAL_KEY_H

#include <stdbool.h>
#include <stdint.h>

void pal_key_poll(uint32_t visit, uint64_t now_ms);
/* Team wipe on a guest: drop its reports, then take the host's ledger only from its loaded checkpoint. */
void pal_key_team_wipe(void);
/* Right before stock copies the restart snapshot back after a team wipe (every seat). */
void pal_key_checkpoint_loaded(void);

#ifdef CITH_TARGET_PS2
bool pal_key_stock_active(uint32_t *out_level, uint32_t *out_room);
void pal_key_stock_read_bits(uint8_t out_key[2][47]);
void pal_key_stock_write_bits(const uint8_t key[2][47]);
void pal_key_stock_project_scene(uint32_t level, uint32_t room, uint8_t acquired, uint8_t inserted, uint8_t thing_dropped);
void pal_key_record_local_change(void);
void pal_key_record_thing_drop(uint32_t level, uint32_t room, uint8_t released);
/* Colors taken or inserted in this level (0 when co-op is off or the level has no keys). */
uint8_t pal_key_collected_colors(uint32_t level);
#endif

#endif
