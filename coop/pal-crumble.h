#ifndef CITH_PAL_CRUMBLE_H
#define CITH_PAL_CRUMBLE_H

#include <stdint.h>

void pal_crumble_poll(unsigned role, uint32_t visit, uint32_t level, uint32_t now_ms, uint32_t cycle_ms);
void pal_crumble_start(uint32_t key, uint32_t at_ms);
uint32_t pal_crumble_latest(uint32_t key);

#endif
