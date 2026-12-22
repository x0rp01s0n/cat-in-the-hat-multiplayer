#ifndef CITH_PAL_BONUS_STOCK_H
#define CITH_PAL_BONUS_STOCK_H

#include <stdbool.h>
#include <stdint.h>

void pal_bonus_stock_bind(unsigned level, unsigned return_level, unsigned return_room,
                             unsigned return_marker, bool host);
void pal_bonus_stock_clear(void);
bool pal_bonus_stock_retry(void);
bool pal_bonus_stock_leave(void);
bool pal_bonus_stock_complete(void);
bool pal_bonus_stock_take_leave_request(void);
bool pal_bonus_stock_button(uint32_t caller, int *pressed);
void pal_bonus_button_result(uint32_t caller, bool pressed);

/* Session decisions called from accepted stock gameplay callbacks. */
void pal_bonus_entry(unsigned bonus, unsigned parent_level, unsigned room, unsigned marker);
bool pal_bonus_fail(unsigned bonus);
bool pal_bonus_gem(unsigned bonus);

#endif
