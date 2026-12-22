/* Target-neutral VA & lifted-subroutine map dispatcher.
 *
 * Default target is Xbox PAL (`va_map_xbox_pal.h`, identity macros with zero
 * runtime overhead). Define `CITH_TARGET_XBOX_NTSC` to compile the exact same
 * runtime + Co-op sources against Xbox NTSC (`va_map_xbox_ntsc.h`).
 */
#ifndef CITH_VA_MAP_H
#define CITH_VA_MAP_H

#ifdef CITH_TARGET_XBOX_NTSC
#include "va_map_xbox_ntsc.h"
#define CITH_IS_XBOX_NTSC 1
#else
#include "va_map_xbox_pal.h"
#define CITH_IS_XBOX_NTSC 0
#endif

#endif /* CITH_VA_MAP_H */
