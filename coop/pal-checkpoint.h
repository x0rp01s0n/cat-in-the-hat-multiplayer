#ifndef CITH_PAL_CHECKPOINT_H
#define CITH_PAL_CHECKPOINT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t visit, sequence;
    uint16_t level;
    uint8_t room, marker;
} PalCheckpoint;

/* The visit is the host's session location sequence, unchanged by a room load. */
void pal_checkpoint_poll(uint32_t visit, uint32_t level, uint64_t now_ms);
void pal_checkpoint_record_local(uint32_t level, uint32_t room, uint8_t marker);
bool pal_checkpoint_selected(PalCheckpoint *out);

#endif
