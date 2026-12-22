#ifndef CITH_PAL_JOIN_VIEW_H
#define CITH_PAL_JOIN_VIEW_H

#include <stdbool.h>

enum {
    PAL_JOIN_ADDRESS_MAX = 260, PAL_JOIN_RECENTS = 8,
    PAL_JOIN_FIELD = 0, PAL_JOIN_COMMIT = 1, PAL_JOIN_BACK = 2, PAL_JOIN_OPTIN = 3,
    PAL_JOIN_FIRST_RECENT = 4,
};

typedef struct {
    char address[PAL_JOIN_ADDRESS_MAX + 1];
    bool pinned;
} PalJoinRecent;

typedef struct {
    char address[PAL_JOIN_ADDRESS_MAX + 1];
    unsigned cursor, focus, count;
    bool selected, busy;
    bool needs_optin, optin_checked;
    const char *status;
    PalJoinRecent recent[PAL_JOIN_RECENTS];
} PalJoinView;

void pal_join_view_draw(const PalJoinView *view);
int pal_join_view_hit(const PalJoinView *view, float x, float y);

#endif
