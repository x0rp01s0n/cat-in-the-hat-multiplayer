#ifndef CITH_PAL_GOO_H
#define CITH_PAL_GOO_H

#include <stdbool.h>
#include <stdint.h>

void pal_goo_poll(unsigned seat, uint32_t visit, uint32_t level, uint32_t room, uint64_t now);
void pal_goo_deposited(uint16_t machine);
void pal_goo_dispensed(uint16_t machine, uint32_t slot);
void pal_goo_picked(uint16_t machine, uint32_t slot);
void pal_goo_carry_popping(void);
bool pal_goo_can_launch(void);

#endif
