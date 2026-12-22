#include "pal-bonus-session.h"

#include <string.h>

static uint8_t seat_bit(unsigned seat)
{
    return (uint8_t)(seat && seat <= PAL_BONUS_SEATS ? 1u << (seat - 1) : 0u);
}

static void next_attempt(PalBonusSnapshot *snapshot)
{
    if (++snapshot->attempt == 0)
        ++snapshot->attempt;
    snapshot->failed = 0;
    snapshot->phase = PAL_BONUS_PLAYING;
}

static void retry_if_wiped(PalBonusSnapshot *snapshot)
{
    if (snapshot->phase == PAL_BONUS_PLAYING && snapshot->active && snapshot->failed == snapshot->active)
        next_attempt(snapshot);
}

bool pal_bonus_scope(PalBonusState *state, uint32_t parent_visit, uint8_t parent_level, bool stock_gem)
{
    PalBonusSnapshot *snapshot = &state->snapshot;
    if (snapshot->visit == parent_visit && snapshot->parent_level == parent_level) {
        if (!stock_gem || snapshot->gem)
            return false;
        snapshot->gem = 1;
        return true;
    }

    *snapshot = (PalBonusSnapshot){
        .visit = parent_visit, .attempt = snapshot->attempt, .parent_level = parent_level,
        .active = snapshot->active, .gem = stock_gem,
    };
    memset(state->last_serial, 0, sizeof state->last_serial);
    return true;
}

bool pal_bonus_forget_seat(PalBonusState *state, unsigned seat)
{
    const uint8_t bit = seat_bit(seat);
    if (!bit)
        return false;
    state->last_serial[seat - 1] = 0;
    if (!(state->snapshot.failed & bit))
        return false;
    state->snapshot.failed &= (uint8_t)~bit;
    return true;
}

bool pal_bonus_members(PalBonusState *state, uint8_t active)
{
    PalBonusSnapshot *snapshot = &state->snapshot;
    if (snapshot->active == active)
        return false;
    const uint8_t removed = snapshot->active & (uint8_t)~active;
    for (unsigned seat = 1; seat <= PAL_BONUS_SEATS; ++seat)
        if (removed & seat_bit(seat))
            pal_bonus_forget_seat(state, seat);
    snapshot->active = active;
    retry_if_wiped(snapshot);
    return true;
}

static bool new_serial(uint32_t serial, uint32_t last)
{
    return serial && (!last || (serial != last && serial - last < UINT32_C(0x80000000)));
}

bool pal_bonus_submit(PalBonusState *state, unsigned seat, const PalBonusReport *report)
{
    PalBonusSnapshot *snapshot = &state->snapshot;
    const uint8_t bit = seat_bit(seat);
    if (!(snapshot->active & bit) || !snapshot->visit || report->visit != snapshot->visit ||
        report->attempt != snapshot->attempt || !new_serial(report->serial, state->last_serial[seat - 1]))
        return false;

    if (report->event == PAL_BONUS_ENTER) {
        if (snapshot->phase == PAL_BONUS_PLAYING || report->parent_level != snapshot->parent_level || !report->bonus_level)
            return false;
        snapshot->parent_room = report->parent_room;
        snapshot->return_marker = report->return_marker;
        snapshot->bonus_level = report->bonus_level;
        next_attempt(snapshot);
    } else {
        if (snapshot->phase != PAL_BONUS_PLAYING)
            return false;
        switch (report->event) {
        case PAL_BONUS_FAIL:
            if (snapshot->failed & bit)
                return false;
            snapshot->failed |= bit;
            retry_if_wiped(snapshot);
            break;
        case PAL_BONUS_CLEAR:
            if (snapshot->failed & bit)
                return false;
            snapshot->gem = 1;
            snapshot->phase = PAL_BONUS_CLEARED;
            break;
        case PAL_BONUS_LEAVE:
            if (seat != 1)
                return false;
            snapshot->phase = PAL_BONUS_LEFT;
            break;
        default:
            return false;
        }
    }
    state->last_serial[seat - 1] = report->serial;
    return true;
}
