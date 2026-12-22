#ifndef CITH_PAL_BOX_H
#define CITH_PAL_BOX_H

#include <stdbool.h>
#include <stdint.h>

/* A host visit stays the same as either Cat switches rooms in that level. */
void pal_box_poll(uint32_t visit, uint32_t level, uint64_t now_ms);
void pal_box_set_epoch(uint32_t epoch);

#ifdef CITH_TARGET_PS2
void pal_box_record_local(uint16_t id);
bool pal_box_is_claimed(uint16_t id);
bool pal_box_has_claims(uint32_t level);
#endif

#endif
