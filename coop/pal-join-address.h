#ifndef CITH_PAL_JOIN_ADDRESS_H
#define CITH_PAL_JOIN_ADDRESS_H

#include <stdbool.h>

void pal_join_address_open(void);
void pal_join_address_suspend(void);
void pal_join_address_close(void);
void pal_join_address_click(float x, float y);
/* Returns false when Back or Escape has closed the dialog. */
bool pal_join_address_tick(void);
void pal_join_address_draw(void);

#endif
