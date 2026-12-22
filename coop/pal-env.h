#ifndef CITH_PAL_ENV_H
#define CITH_PAL_ENV_H

#include <stdlib.h>

static inline const char *pal_getenv(const char *current, const char *legacy)
{
    const char *value = getenv(current);
    return value ? value : getenv(legacy);
}

#define PAL_ENV(name) pal_getenv("CITH_PAL_" #name, "CITH_XBOX_" #name)

#endif
