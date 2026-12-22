/* Xbox side of the object QA (pal-object-qa-core.c): guest map, F6-F12 shortcuts, stock spawn and gateway. */
#include "cith_va_map.h"
#include "pal-object-qa.h"
#include "hle.h"

#include <SDL3/SDL.h>
#include <string.h>

enum {
    NEXT_ROOM = CITH_VA_00262F24, SPAWN_ID = CITH_VA_00263020,
    STOCK_ROOM_SPAWN = CITH_VA_0009B250, STOCK_RAIL_SPAWN = CITH_VA_000CD0DB, STOCK_GATEWAY_END = CITH_VA_00058F00,
};

static const PalObjectQAMap map = {
    .level = CITH_VA_00262F90, .room = CITH_VA_00262F0C, .exit_state = CITH_VA_002A0070,
    .camera_view = CITH_VA_002C5000, .camera_world = CITH_VA_002C54C0,
    .camera_presets = CITH_VA_0021E340, .draw_all_regions = CITH_VA_00262F04,
    .live_pcm = CITH_VA_00291B5C, .live_markers = CITH_VA_00291B58, .room_catalog = CITH_VA_002A0080,
};

static bool filtering;
static SDL_EventFilter inherited_filter;
static void *inherited_filter_data;

HLE_ORIGINAL(CITH_PalObjectQASpawn);
void CITH_SUB_00058F00(void);

const PalObjectQAMap *pal_object_qa_platform_map(void) { return &map; }

void *pal_object_qa_platform_ptr(uint32_t address) { return HLE_PTR(address); }

static bool SDLCALL filter_shortcuts(void *unused, SDL_Event *event)
{
    (void)unused;
    if ((event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_KEY_UP) && event->key.windowID &&
        !(event->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
        unsigned key = 0;
        switch (event->key.scancode) {
        case SDL_SCANCODE_F6: key = PAL_OBJECT_QA_SCOPE; break;
        case SDL_SCANCODE_F7: key = PAL_OBJECT_QA_FILTER; break;
        case SDL_SCANCODE_F9: key = PAL_OBJECT_QA_CONFIRM; break;
        case SDL_SCANCODE_F10: key = PAL_OBJECT_QA_PREVIOUS; break;
        case SDL_SCANCODE_F11: key = PAL_OBJECT_QA_NEXT; break;
        case SDL_SCANCODE_F12: key = PAL_OBJECT_QA_FREEZE; break;
        default: break;
        }
        /* In QA, the Recomp must not change its FPS cap or capture a frame here. */
        if (key) {
            if (event->type == SDL_EVENT_KEY_DOWN && !event->key.repeat) pal_object_qa_press(key);
            return false;
        }
    }
    return !inherited_filter || inherited_filter(inherited_filter_data, event);
}

void pal_object_qa_platform_input(void)
{
    if (filtering) return;
    SDL_GetEventFilter(&inherited_filter, &inherited_filter_data);
    SDL_SetEventFilter(filter_shortcuts, NULL);
    filtering = true;
}

HLE_EXPORT(CITH_PalObjectQASpawn)
{
    PalObjectQARoomSpawn spawn = {0};
    const bool room_spawn = HLE_MEM32(g_esp) == STOCK_ROOM_SPAWN;
    if (room_spawn) pal_object_qa_room_spawn_begin(&spawn, HLE_ARG(0));
    HLE_CALL_ORIGINAL(CITH_PalObjectQASpawn);
    if (room_spawn) pal_object_qa_room_spawn_end(&spawn, g_eax != 0);
}

bool pal_object_qa_platform_spawn(unsigned marker_id)
{
    const struct recomp_cpu cpu = g_cpu;
    g_esp -= 16;
    HLE_MEM32(g_esp) = STOCK_RAIL_SPAWN;
    HLE_ARG(0) = marker_id;
    HLE_ARG(1) = 0;
    HLE_ARG(2) = 1;
    hle_original_CITH_PalObjectQASpawn();
    const bool success = g_eax != 0;
    g_cpu = cpu;
    return success;
}

void pal_object_qa_platform_leave_room(unsigned room)
{
    HLE_MEM32(NEXT_ROOM) = room;
    HLE_MEM32(SPAWN_ID) = 0;
    const struct recomp_cpu cpu = g_cpu;
    g_esp -= 4;
    HLE_MEM32(g_esp) = STOCK_GATEWAY_END;
    CITH_SUB_00058F00();
    g_cpu = cpu;
}
