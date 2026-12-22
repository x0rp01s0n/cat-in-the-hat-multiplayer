#include "pal-house-route.h"

PalHouseDirection pal_house_next_direction(
    const PalHouseNode nodes[PAL_HOUSE_NODE_COUNT], unsigned current, unsigned target)
{
    if (current >= PAL_HOUSE_NODE_COUNT || target >= PAL_HOUSE_NODE_COUNT || current == target)
        return PAL_HOUSE_NO_DIRECTION;

    unsigned queue[PAL_HOUSE_NODE_COUNT] = {current};
    bool visited[PAL_HOUSE_NODE_COUNT] = {false};
    PalHouseDirection first_direction[PAL_HOUSE_NODE_COUNT];
    visited[current] = true;
    first_direction[current] = PAL_HOUSE_NO_DIRECTION;
    unsigned tail = 1;

    for (unsigned head = 0; head < tail; ++head) {
        const unsigned node = queue[head];
        for (unsigned i = 0; i < nodes[node].edge_count && i < PAL_HOUSE_EDGE_COUNT; ++i) {
            const PalHouseEdge edge = nodes[node].edges[i];
            if (edge.blocked || edge.destination >= PAL_HOUSE_NODE_COUNT ||
                edge.direction < PAL_HOUSE_LEFT || edge.direction > PAL_HOUSE_DOWN ||
                visited[edge.destination]) continue;

            const PalHouseDirection direction = node == current ? edge.direction : first_direction[node];
            if (edge.destination == target) return direction;
            visited[edge.destination] = true;
            first_direction[edge.destination] = direction;
            queue[tail++] = edge.destination;
        }
    }
    return PAL_HOUSE_NO_DIRECTION;
}
