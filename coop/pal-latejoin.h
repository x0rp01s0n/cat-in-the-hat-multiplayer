#ifndef CITH_PAL_LATEJOIN_H
#define CITH_PAL_LATEJOIN_H

#include <stdbool.h>

/* Queue the native load from the title or ready House for an attached guest. */
bool pal_latejoin_enter(unsigned level, unsigned room);

/* Call only when accepting the guest's first portal into an in-progress visit. */
void pal_latejoin_arm(unsigned level, unsigned room);

#endif
