#ifndef CITH_PAL_OBJECT_QA_H
#define CITH_PAL_OBJECT_QA_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef const char *(*PalQATourRoute)(bool house, unsigned level, bool check, bool direct);

bool pal_object_qa_frame(bool ready, bool can_warp, unsigned seat, PalQATourRoute route);
void pal_object_qa_route_done(const char *result);
void pal_object_qa_camera_begin(void);
void pal_object_qa_camera_end(void);
const float *pal_object_qa_game_camera(void);
const char *pal_object_qa_caption(void);
const char *pal_object_qa_category(void);
bool pal_object_qa_instances(void);
bool pal_object_qa_frozen(void);

/* Shared core (pal-object-qa-core.c), built into both the Xbox and the PS2 game. */
enum {
    PAL_OBJECT_QA_CONFIRM = 1,   /* F9: teleport to the selection */
    PAL_OBJECT_QA_PREVIOUS = 2,  /* F10 */
    PAL_OBJECT_QA_NEXT = 4,      /* F11 */
    PAL_OBJECT_QA_FREEZE = 8,    /* F12 */
    PAL_OBJECT_QA_FILTER = 16,   /* F7: category */
    PAL_OBJECT_QA_SCOPE = 32,    /* F6: types or instances */
    PAL_OBJECT_QA_MARKER_SIZE = 0x14,
};

bool pal_object_qa_enabled(void);
/* Queue shortcut keys from any thread; the next pal_object_qa_frame takes them. */
void pal_object_qa_press(unsigned keys);

/* The stock room loader places the Cat at a start point; an arriving QA warp lands on its target instead. */
typedef struct {
    bool arriving;
    uint32_t marker;
    uint8_t saved[PAL_OBJECT_QA_MARKER_SIZE];
} PalObjectQARoomSpawn;
void pal_object_qa_room_spawn_begin(PalObjectQARoomSpawn *spawn, unsigned marker_id);
void pal_object_qa_room_spawn_end(const PalObjectQARoomSpawn *spawn, bool spawned);

/* Platform side, one per build: coop/pal-object-qa.c (Xbox), cith-recomp/ps2/cith_ps2_object_qa.cpp (PS2). */
typedef struct {
    uint32_t level, room, exit_state;
    uint32_t camera_view, camera_world, camera_presets, draw_all_regions;
    uint32_t live_pcm, live_markers, room_catalog;
} PalObjectQAMap;

const PalObjectQAMap *pal_object_qa_platform_map(void);
void *pal_object_qa_platform_ptr(uint32_t address);
/* Once per QA frame, before the shortcut keys are taken. */
void pal_object_qa_platform_input(void);
/* Stock rail spawn at a live start point of the current room; true when the Cat was placed. */
bool pal_object_qa_platform_spawn(unsigned marker_id);
/* Stock gateway into another room of the current level, entering at start point 0. */
void pal_object_qa_platform_leave_room(unsigned room);

#ifdef __cplusplus
}
#endif

#endif
