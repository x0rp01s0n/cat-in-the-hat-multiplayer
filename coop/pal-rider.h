#ifndef CITH_PAL_RIDER_H
#define CITH_PAL_RIDER_H

#include <stdbool.h>
#include <stdint.h>

enum { PAL_RIDER_KEY_BIT = 1u << 23 };

typedef struct {
    uint32_t visit;
    bool handled, pending;
} PalRiderStart;

typedef struct {
    uint32_t controller;
    bool real_contact;
    bool active;
} PalRiderFrame;

void pal_rider_pre(PalRiderStart *start, uint32_t actor, uint32_t visit, PalRiderFrame *frame);
void pal_rider_post(PalRiderStart *start, uint32_t actor, uint32_t key, uint32_t visit,
                    uint32_t now_ms, bool trace, const PalRiderFrame *frame);
void pal_rider_step(PalRiderStart *start, uint32_t actor, uint32_t key, uint32_t visit,
                    uint32_t now_ms, bool trace, void (*stock)(void));

#endif
