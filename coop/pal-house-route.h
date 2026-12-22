#ifndef CITH_PAL_HOUSE_ROUTE_H
#define CITH_PAL_HOUSE_ROUTE_H

#include <stdbool.h>

enum { PAL_HOUSE_NODE_COUNT = 16, PAL_HOUSE_EDGE_COUNT = 3 };

typedef enum {
    PAL_HOUSE_NO_DIRECTION = -1,
    PAL_HOUSE_LEFT = 0,
    PAL_HOUSE_RIGHT,
    PAL_HOUSE_UP,
    PAL_HOUSE_DOWN,
} PalHouseDirection;

typedef struct {
    unsigned destination;
    PalHouseDirection direction;
    bool blocked;
} PalHouseEdge;

typedef struct {
    unsigned edge_count;
    PalHouseEdge edges[PAL_HOUSE_EDGE_COUNT];
} PalHouseNode;

/* No direction is needed at the target, or when no legal route is known. */
PalHouseDirection pal_house_next_direction(
    const PalHouseNode nodes[PAL_HOUSE_NODE_COUNT], unsigned current, unsigned target);

#endif
