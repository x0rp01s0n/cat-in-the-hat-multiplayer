#ifndef CITH_PAL_BONUS_SESSION_H
#define CITH_PAL_BONUS_SESSION_H

#include <stdbool.h>
#include <stdint.h>

enum { PAL_BONUS_SEATS = 8 };

typedef enum {
    PAL_BONUS_IDLE, PAL_BONUS_PLAYING, PAL_BONUS_LEFT, PAL_BONUS_CLEARED,
} PalBonusPhase;

typedef enum {
    PAL_BONUS_ENTER = 1, PAL_BONUS_FAIL, PAL_BONUS_CLEAR, PAL_BONUS_LEAVE,
} PalBonusEvent;

typedef struct {
    uint32_t visit, attempt;
    uint8_t parent_level, parent_room, return_marker, bonus_level;
    uint8_t active, failed, phase, gem;
} PalBonusSnapshot;

typedef struct {
    uint32_t visit, attempt, serial;
    uint8_t parent_level, parent_room, return_marker, bonus_level, event;
} PalBonusReport;

typedef struct {
    PalBonusSnapshot snapshot;
    uint32_t last_serial[PAL_BONUS_SEATS];
} PalBonusState;

/* Keep the parent visit fixed while playing its bonus. Each function reports a snapshot change. */
bool pal_bonus_scope(PalBonusState *state, uint32_t parent_visit, uint8_t parent_level, bool stock_gem);
/* Low bit is seat 1. Removing a seat also removes its failure and serial. */
bool pal_bonus_members(PalBonusState *state, uint8_t active);
/* Use on a same-seat generation change without an intervening roster removal. */
bool pal_bonus_forget_seat(PalBonusState *state, unsigned seat);
/* ENTER echoes the last known attempt (zero initially); all other events echo the active attempt. */
bool pal_bonus_submit(PalBonusState *state, unsigned seat, const PalBonusReport *report);

#endif
