#ifndef CITH_PAL_SEAT_INBOX_H
#define CITH_PAL_SEAT_INBOX_H

#include <inttypes.h>
#include "pal-env.h"
#include "pal-platform.h"
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

enum { PAL_FIRST_GUEST = 2, PAL_LAST_GUEST = 8 };

static inline unsigned pal_session_seat(unsigned fallback)
{
    const char *seat = PAL_ENV(SEAT);
    return seat && seat[0] >= '1' && seat[0] <= '8' && !seat[1] ? (unsigned)(seat[0] - '0') : fallback;
}

static inline unsigned pal_guest_inbox_first(bool host)
{
    return host && PAL_ENV(SEAT) ? PAL_FIRST_GUEST : 0;
}

static inline unsigned pal_guest_inbox_last(unsigned first)
{
    return first ? PAL_LAST_GUEST : 0;
}

static inline uint64_t pal_seat_generation(unsigned seat)
{
    const char *dir = getenv("CITH_SESSION_DIR");
    char name[PATH_MAX];
    const int n = dir ? snprintf(name, sizeof name, "%s/xbox.seat.%u", dir, seat) : -1;
    if (n < 0 || (size_t)n >= sizeof name) return 0;
    PalFile *marker = pal_fopen(name, "r");
    if (!marker) return 0;
    uint64_t connected = 0;
    const bool active = pal_fscanf(marker, "%" SCNu64, &connected) == 1;
    pal_fclose(marker);
    return active ? connected : 0;
}

static inline PalFile *pal_guest_inbox_open(const char *base, unsigned seat, uint64_t *generation)
{
    if (generation) *generation = 0;
    /* Seat zero is the unchanged single inbox used by guests and older launchers. */
    if (!seat) return pal_fopen(base, "rb");

    const uint64_t connected = pal_seat_generation(seat);
    if (generation) *generation = connected;
    if (!connected) return NULL;

    char name[PATH_MAX];
    const int n = snprintf(name, sizeof name, "%s.%u", base, seat);
    if (n < 0 || (size_t)n >= sizeof name) return NULL;
    PalFile *file = pal_fopen(name, "rb");
    if (file) {
        /* Don't read the replacement's report as the previous connection's. */
        const uint64_t current = pal_seat_generation(seat);
        if (current != connected) {
            if (generation) *generation = current;
            pal_fclose(file);
            return NULL;
        }
    }
    return file;
}

#endif
