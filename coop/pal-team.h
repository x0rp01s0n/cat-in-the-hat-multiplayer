#ifndef CITH_PAL_TEAM_H
#define CITH_PAL_TEAM_H

#include <stdbool.h>
#include <stdint.h>

enum { PAL_TEAM_SEATS = 8 };

static inline uint32_t pal_team_level_scope(uint32_t level)
{
    /* Stock's room gateway swaps to these second archives without leaving the campaign level. */
    switch (level) {
    case 10: case 16: case 22: case 25: case 31: return level - 1;
    default: return level;
    }
}

typedef struct {
    uint32_t instance, down;
    uint8_t room, decision;
    uint16_t reserved;
    float position[3];
} PalTeamSeat;

typedef struct {
    char tag[4];
    uint32_t visit, wipe;
    uint16_t level, lives;
    uint32_t checkpoint, checkpoint_room;
    PalTeamSeat seats[PAL_TEAM_SEATS];
} PalTeamFrame;

void pal_team_poll(uint32_t visit, uint32_t level, uint32_t room, uint64_t now_ms);
bool pal_team_hold_cat(uint32_t level, uint32_t room);
bool pal_team_down(uint32_t level, uint32_t room, const float anchor[3]);
/* True when pal_team_down would accept a Down here right now (no state change). */
bool pal_team_would_down(uint32_t level, uint32_t room);
void pal_team_attack(void);
/* Low bit is seat 1. The rescue target uses the same one-based seats, or 0 if absent. */
unsigned pal_team_shell_positions(uint32_t level, uint32_t room, float out[PAL_TEAM_SEATS][3]);
unsigned pal_team_rescue_target(uint32_t level, uint32_t room, float out[3]);
unsigned pal_team_revive_target(uint32_t level, uint32_t room);
void pal_team_draw_revive_hint(void);
unsigned pal_team_local_seat(void);
uint32_t pal_team_wipe_count(void);
/* After a team wipe the host's checkpoint is everyone's state. The host calls pal_team_checkpoint_loaded right
   before stock copies its restart snapshot back and stamps its later Magic and key state with
   pal_team_checkpoint_mark. A guest takes host state only once pal_team_host_checkpoint_ready accepts that stamp
   for the wipe it was told about; a new visit ends the wait. */
void pal_team_checkpoint_loaded(void);
void pal_team_checkpoint_mark(uint32_t *visit, uint32_t *wipe);
bool pal_team_host_checkpoint_ready(uint32_t visit, uint32_t wipe);
bool pal_team_guest_checkpoint_stale(uint32_t visit, uint32_t wipe);

void pal_team_stock_position(float position[3]);
unsigned pal_team_stock_lives(void);
bool pal_team_stock_can_revive(void);
bool pal_team_stock_float_pose(void);
typedef struct {
    uint32_t path;
    float local, target;
    int input_sign;
} PalTeamRailProgress;
bool pal_team_stock_rail_progress(const float target[3], PalTeamRailProgress *out);
/* Left/right input toward a teammate on the current rail, or zero without a clear match. */
int pal_team_stock_rail_direction(const float target[3]);
void pal_team_stock_revive(void);
void pal_team_stock_wipe(int lives_after, unsigned marker, unsigned room);
void pal_team_stock_clear_wipe(void);

#endif
