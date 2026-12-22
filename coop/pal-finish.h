#ifndef CITH_PAL_FINISH_H
#define CITH_PAL_FINISH_H

#include <stdbool.h>
#include <stdint.h>

enum {
    PAL_FINISH_CUTSCENE = 0,
    PAL_FINISH_DOOR = 1,
    PAL_FINISH_RETREAT = 2,
};

/* A visit is the host's playthrough of a level, not a room-load sequence. */
void pal_finish_poll(uint32_t visit, uint32_t raw_level, uint64_t now_ms);

#ifdef CITH_TARGET_PS2
bool pal_finish_stock_live(uint32_t active_level);
uint16_t pal_finish_stock_story(void);
void pal_finish_stock_set_story(uint16_t story);
/* The stock story table (Xbox STORY_LEVELS, PS2 LVLDATA_uLevelProgression): the level of story step `index`. */
uint32_t pal_finish_stock_story_level(unsigned index);
void pal_finish_record_quinn_story(uint16_t before, uint16_t after, uint32_t level);
void pal_finish_record_local(uint32_t room, uint8_t route);
bool pal_finish_take_pending_exit(uint8_t *out_route);
void pal_finish_commit_exit_story(uint32_t raw_level, uint32_t exit_state);
bool pal_finish_should_skip_guest_autosave(uint32_t current_level, uint32_t exit_state, uint16_t finished_level);
#endif

#endif
