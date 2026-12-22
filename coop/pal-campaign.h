#ifndef CITH_PAL_CAMPAIGN_H
#define CITH_PAL_CAMPAIGN_H

#include <stdbool.h>
#include <stdint.h>

void pal_campaign_publish(void);
/* Apply only in the title or House, never over the live visit ledger. */
bool pal_campaign_receive(void);
void pal_campaign_reset(void);
#ifdef CITH_TARGET_PS2
uint8_t *pal_campaign_stock_savegame_base(void);
#endif

#endif
