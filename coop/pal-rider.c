#include "pal-rider.h"
#include "pal-crumble.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#else
extern uint8_t *pal_ps2_rdram(void);
#endif

#include <stdio.h>
#include <string.h>

enum {
    ID = 0x54, STATE = 0x56, MODE = 0x58, FLAGS = 0x5C,
    RIDER_ALTERNATE = 0x1F0, CONTROLLER = 0x220,
    PATH = 0x04, SEGMENTS = 0x08, MOTION = 0x1C,
    ENABLED = 0x100, DELAYED = 0x10, HAS_RIDER = 0x10000000, MOVING = 4,
};

static void *guest_ptr(uint32_t address)
{
#ifndef CITH_TARGET_PS2
    return HLE_PTR(address);
#else
    return pal_ps2_rdram() + (address & 0x01FFFFFFu);
#endif
}

static uint16_t read16(uint32_t address)
{
    uint16_t n;
    memcpy(&n, guest_ptr(address), sizeof n);
    return n;
}

static uint32_t read32(uint32_t address)
{
    uint32_t n;
    memcpy(&n, guest_ptr(address), sizeof n);
    return n;
}

static void write32(uint32_t address, uint32_t value)
{
    memcpy(guest_ptr(address), &value, sizeof value);
}

static uint32_t ready_controller(uint32_t actor)
{
    if (!(read16(actor + STATE) & ENABLED) || (read32(actor + MODE) & DELAYED) ||
        read32(actor + RIDER_ALTERNATE)) return 0;
    const uint32_t controller = read32(actor + CONTROLLER);
    return controller && read32(controller + PATH) && read32(controller + SEGMENTS)
        ? controller : 0;
}

void pal_rider_pre(PalRiderStart *start, uint32_t actor, uint32_t visit, PalRiderFrame *frame)
{
    *frame = (PalRiderFrame){0};
    if (visit && start->visit != visit) {
        if (start->visit) *start = (PalRiderStart){0};
        start->visit = visit;
    }
    if (start->handled) return;
    frame->active = true;
    frame->controller = ready_controller(actor);
    frame->real_contact = frame->controller && !(read32(frame->controller + MOTION) & MOVING) &&
                          (read32(actor + FLAGS) & HAS_RIDER);
}

void pal_rider_post(PalRiderStart *start, uint32_t actor, uint32_t key, uint32_t visit,
                    uint32_t now_ms, bool trace, const PalRiderFrame *frame)
{
    const uint32_t controller = frame->controller;
    if (!frame->active || !controller || ready_controller(actor) != controller) return;

    const uint32_t motion = read32(controller + MOTION);
    if (frame->real_contact && (motion & MOVING)) start->pending = true;
    if (!visit || !now_ms) return;

    const char *edge = NULL;
    if (pal_crumble_latest(key)) {
        if (!(motion & MOVING)) {
            /* C0280 sets this latch on a real rider. C0590 and the spline step still run stock. */
            write32(controller + MOTION, motion | MOVING);
            edge = "remote";
        }
        start->handled = true;
    } else if (start->pending && (motion & MOVING)) {
        pal_crumble_start(key, now_ms);
        start->handled = true;
        edge = "local";
    }
    start->pending = false;
    if (trace && edge)
        fprintf(stderr, "coop rider: %s room=%u id=0x%04x placement=0x%x visit=%u\n",
                edge, (key >> 24) - 1, (unsigned)read16(actor + ID), key & (PAL_RIDER_KEY_BIT - 1), visit);
}

void pal_rider_step(PalRiderStart *start, uint32_t actor, uint32_t key, uint32_t visit,
                    uint32_t now_ms, bool trace, void (*stock)(void))
{
    PalRiderFrame frame;
    pal_rider_pre(start, actor, visit, &frame);
    stock();
    pal_rider_post(start, actor, key, visit, now_ms, trace, &frame);
}
