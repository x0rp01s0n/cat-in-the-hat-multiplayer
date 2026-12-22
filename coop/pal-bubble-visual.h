#ifndef CITH_PAL_BUBBLE_VISUAL_H
#define CITH_PAL_BUBBLE_VISUAL_H

#include <stdbool.h>
#include <stdint.h>

enum {
    PAL_BUBBLE_EMPTY_SLOTS = 6, PAL_BUBBLE_SHOT_SLOTS = 12,
    PAL_BUBBLE_FLOAT_SLOTS = 12, PAL_BUBBLE_VISUAL_ROWS = PAL_BUBBLE_SHOT_SLOTS + PAL_BUBBLE_FLOAT_SLOTS + 1,
    PAL_BUBBLE_VISUAL_SEATS = 8, PAL_BUBBLE_GOO_TAG = 0x8000,
    PAL_BUBBLE_LOOSE_GOO_TAG = 0x4000,
    PAL_BUBBLE_VISUAL_REPLICAS = PAL_BUBBLE_VISUAL_ROWS * (PAL_BUBBLE_VISUAL_SEATS - 1),
};

typedef struct {
    uint8_t kind, slot;
    uint16_t authored_id; /* Packed enemy, loose Goo, or Goo machine ID. */
    float xyz[3], radius;
} PalBubbleVisualRow;

typedef struct {
    PalBubbleVisualRow row;
    uint32_t sequence;
    unsigned seat;
} PalBubbleVisualReplica;

void pal_bubble_visual_poll(unsigned role, uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms);
bool pal_bubble_visual_enabled(uint32_t level, uint32_t room);
void pal_bubble_visual_capture(const PalBubbleVisualRow *rows, unsigned count);
/* Sample once per render frame, using the same monotonic clock as poll. */
unsigned pal_bubble_visual_replicas(uint32_t level, uint32_t room,
                                    PalBubbleVisualReplica rows[PAL_BUBBLE_VISUAL_REPLICAS], uint64_t now_ms);
void pal_bubble_visual_drawn(const PalBubbleVisualReplica *replica);
void pal_bubble_visual_payload_drawn(const PalBubbleVisualReplica *replica, unsigned model);
/* Recognize only the private replica model, never its original actor or resource. */
unsigned pal_bubble_stock_carrier_seat(uint32_t model);

#endif
