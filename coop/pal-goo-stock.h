#ifndef CITH_PAL_GOO_STOCK_H
#define CITH_PAL_GOO_STOCK_H

#include <stdbool.h>
#include <stdint.h>

/* Session-only stock hooks; CITH_PAL_GOO_TRACE=1 enables logging. */
void __wrap_sub_000B4730(void);
void __wrap_sub_000C51A0(void);
void __wrap_sub_000EE9B0(void);

/* Slots are native addresses, valid only for the current load and never sent to peers. */
void pal_goo_deposited(uint16_t machine);
void pal_goo_dispensed(uint16_t machine, uint32_t slot);
/* C5750 has selected the slot but still needs to finish the stock carry transfer. */
void pal_goo_picked(uint16_t machine, uint32_t slot);
uint32_t pal_goo_stock_spawn(uint16_t machine);
bool pal_goo_stock_free(uint16_t machine, uint32_t slot);
bool pal_goo_stock_remove(uint16_t machine, uint32_t slot);
uint16_t pal_goo_stock_source(uint32_t state);
uint16_t pal_goo_stock_held(void);
bool pal_goo_stock_drop(uint16_t machine);

#endif
