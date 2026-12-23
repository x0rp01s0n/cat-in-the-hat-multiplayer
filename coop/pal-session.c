/* Linux PAL pilot. Link into a private Co-op build, never into stock by default. */
#include "cith_va_map.h"
#include "hle.h"
#include "pal-env.h"
#include "input/input_bindings.h"
#include "pal-box.h"
#include "pal-boss.h"
#include "pal-boss-supply.h"
#include "pal-bonus-stock.h"
#include "pal-bonus-sync.h"
#include "pal-bubble-visual.h"
#include "pal-campaign.h"
#include "pal-camera.h"
#include "pal-checkpoint.h"
#include "pal-dialogue.h"
#include "pal-enemy-capture.h"
#include "pal-enemy-lifecycle.h"
#include "pal-enemy-pose.h"
#include "pal-finish.h"
#include "pal-goo.h"
#include "pal-house-mirror.h"
#include "pal-house-route.h"
#include "pal-key.h"
#include "pal-latejoin.h"
#include "pal-lobby.h"
#include "pal-lobby-notice.h"
#include "pal-magic-sync.h"
#include "pal-menu.h"
#include "pal-net.h"
#include "pal-object-qa.h"
#ifdef CITH_PAL_NATIVE_NET
#include "pal-online-ui.h"
#endif
#include "pal-pause-nickname.h"
#include "pal-platform-trace.h"
#include "pal-pause.h"
#include "pal-switch.h"
#include "pal-spectator.h"
#include "pal-seat-inbox.h"
#include "pal-player.h"
#include "pal-player-stock.h"
#include "pal-player-tint.h"
#include "pal-team.h"
#include "pal-platform.h"

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint32_t GAME_STATE_NONE = 0xFFFFFFFFu;

enum {
    PAL_HOUSE = 1, PAL_CLOCK = 6, PAL_LEVEL_MAX = 46, PAL_ROOM_COUNT = 8,
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90, CURRENT_NODE = CITH_VA_00269114, NEXT_HOUSE_NODE = CITH_VA_00269118,
    PLAY_MODE = CITH_VA_00262BD8, TITLE_ATTRACT_DEMO = 3,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84, EXIT_STATE = CITH_VA_002A0070, ACTIVE_PAUSE = CITH_VA_00262F9C,
    EXIT_TO_TITLE = CITH_VA_00262F1C,
    EXIT_TO_MENU = 6, HOUSE_PORTAL_EXIT = 3, LOAD_REQUESTED_LEVEL = 5, REQUESTED_LEVEL = CITH_VA_00262F20,
    GAME_STATE_TABLE = CITH_VA_002C2550, GAME_TIMER_STOP = CITH_VA_002C4EC0, GAME_DT = CITH_VA_002C4EC8,
    GAME_STATE_PENDING = 0x10, SAVED_PAUSE_ROW = CITH_VA_0029A8B4,
    COMMS_VOICE_ONLY = CITH_VA_00222844, COMMS_RETURN_ROW = CITH_VA_002C4AE8, COMMS_STATE = CITH_VA_002C4C00,
    GAMEPLAY_ROW = 1, PAUSE_ROW = 2, SCRIPT_ROW = 3, FISH_DIALOGUE_ROW = 6, SAVE_MENU_ROW = 7,
    ROW_RUN_CLOCK = 1, WORLD_SCRIPT_RETURN = CITH_VA_000D9C30,
    SCRIPT_STATE = CITH_VA_002C7AD8, SCRIPT_STATE_SIZE = 0xC0, SCRIPT_SLOTS = 10,
    SCRIPT_DATA_TABLE = CITH_VA_0028C2D0, SCRIPT_DATA_SIZE = 0x28, SCRIPT_ELAPSED = 0x18,
    ENTRY_SCRIPT_BEGIN = CITH_VA_00044090, ENTRY_SCRIPT_END = CITH_VA_00044180,
    SCRIPT_CAMERA_MODE = CITH_VA_002248F4, SCRIPT_CAMERA_START = CITH_VA_0028C678, SCRIPT_CAMERA_DURATION = CITH_VA_0028C698,
    GAME_TIME = CITH_VA_002C4ED0,
    MODAL_FADE_CHECK = CITH_VA_000A3A0F, MODAL_PAUSE_CHECK = CITH_VA_000A3A3D,
    REQUEST_MODAL = 3, REQUEST_OVERLAY = 2, MENU_TICK_RETURN = CITH_VA_000D98B8,
    FRAME_OVERLAY_RETURN = CITH_VA_000CFD8B, MENU_DRAW_RETURN = CITH_VA_000CFD86,
    PORTAL_OPEN = CITH_VA_00154565, PORTAL_YES = CITH_VA_00155689, PORTAL_NO = CITH_VA_00155659,
    HOUSE_STATE = CITH_VA_0026CC60, HOUSE_ENDING_SAVE = 7, HOUSE_WAITING = 10, HOUSE_WALKING = 11,
    HOUSE_CONFIRM = 12, HOUSE_ENTERING = 14,
    HOUSE_NODES = CITH_VA_0024E468, HOUSE_BLOCKS = CITH_VA_0024E308, HOUSE_WALK_DIRECTION = CITH_VA_0024E708,
    HOUSE_NODE_SIZE = 0x20, HOUSE_BLOCK_SIZE = 0x30,
    HOUSE_PORTALS = CITH_VA_0024E108, HOUSE_PORTAL_SIZE = 0x20, PORTAL_FLAGS = 0x18, PORTAL_LOCK_FLAGS = 7,
    PATH_STARTS = CITH_VA_00291B58, PATH_HEADER = CITH_VA_00291B5C, PATH_START_SIZE = 0x14,
    WAITING_STICK = CITH_VA_00153CD1, WALKING_STICK = CITH_VA_00154C05,
    FISH_SHOW_PAGE = CITH_VA_0007A6AF, FISH_NEXT_PAGE = CITH_VA_0007A74F, FISH_CONTINUE = CITH_VA_0007A8B1,
    DIALOGUE_VISIBLE = 2,
    CAT_ROOT = CITH_VA_002DD580, CAT_PREVIOUS = CITH_VA_002DD5C0, CAMERA_VIEW = CITH_VA_002C5000, CAMERA_WORLD = CITH_VA_002C54C0,
    HOUSE_PORTAL_CAPTION_VISIBLE = CITH_VA_0026C6B4, HOUSE_PORTAL_CAPTION = CITH_VA_0026C6BC,
    FRAME_CAMERA_RETURN = CITH_VA_000CFA1D, HUB_XBOX = 0x58425548,
    HOST = 1, GUEST = 2,
};

typedef float Matrix[16];

typedef struct {
    uint32_t level, room;
    Matrix cat;
    float previous[4];
} CatHold;

typedef struct {
    uint32_t panel, table, underlying, prev_pending;
    CatHold pose;
} OverlayStep;

typedef struct {
    uint32_t magic, visible, portal_visit, follow_node; /* Stock House node plus one; zero is a legacy pose. */
    Matrix cat, view, world;
} HouseFrame;

_Static_assert(sizeof(HouseFrame) == 208, "unexpected Co-op House frame layout");

static int slot = -1;
static uint32_t session_epoch_seen;
static char location[PATH_MAX], location_tmp[PATH_MAX], peer_connected[PATH_MAX];
static char house_pose[PATH_MAX], house_pose_tmp[PATH_MAX];
static unsigned sent, consumed, confirmed_portal_visit;
static uint32_t published_level, published_room;
static bool reported_block, reported_clock;
static bool host_location_seen, host_started_in_level, lobby_guest;
static bool entered_gameplay;
static char start_path[PATH_MAX], start_tmp[PATH_MAX];
static unsigned start_seq_sent, guest_start_seq, guest_start_mode;
static bool guest_frontend_entering;
static uint64_t poll_start_deadline;
static unsigned house_follow_node, reported_route;
static PalHouseDirection routing_direction;
static HouseFrame house_frame;
static Matrix guest_view, guest_world;
static bool house_draw, house_peer_frame, mirrored_camera, spectator_camera;
static bool reported_house, reported_house_follow;
static unsigned spectated_seat, spectator_targets;
static int spectator_direction;
static uint64_t next_publish, next_report;
static char pause_path[PATH_MAX], pause_tmp[PATH_MAX];
static int pause_published = -1;
static bool host_paused, bonus_start_held;
static uint32_t guest_overlay;
static uint64_t pause_since, pause_total, next_pause_read;
static uint64_t poll_next_read, poll_campaign_deadline, poll_title_retry_at;
static uint32_t loc_visit_last_level, playable_last_level, playable_last_room;
static uint64_t loc_visit_next_read;
static unsigned loc_visit_seq, loc_visit_level, loc_visit_room;
static unsigned qa_route_level, qa_route_node;
static unsigned qa_route_state_seen, qa_route_node_seen;
static PalHouseDirection qa_route_direction;
static uint64_t qa_route_until;

static PalHouseDirection route_direction(unsigned current, unsigned target);
static unsigned current_node(void);

HLE_ORIGINAL(CITH_PauseMenuTick);
HLE_ORIGINAL(CITH_GameFrame);
HLE_ORIGINAL(CITH_WorldStep);
HLE_ORIGINAL(CITH_WorldPostStep);
HLE_ORIGINAL(CITH_WorldCameraStep);
HLE_ORIGINAL(CITH_WorldScriptStep);
HLE_ORIGINAL(CITH_TriggerActionSwitch);
HLE_ORIGINAL(CITH_ScriptCameraUpdate);

void __real_hle_CITH_InputButtonQuery(void);
void __real_sub_00046070(void);
void __real_sub_000CFA80(void);
void __real_sub_0008AC30(void);
void __real_sub_000792E0(void);
void CITH_SUB_000A83B0(void);
void CITH_SUB_000A8660(void);
void __real_sub_00076860(void);
void __real_sub_00042BA0(void);
void __real_sub_00157320(void);
void __real_sub_00151120(void);
void __real_sub_0011EE30(void);
void __real_hle_HUB_UpdateStates(void);
HLE_IMPORT_VAR(CITH_DialogueState);
HLE_IMPORT_VAR(CITH_ActivePad);
#ifdef CITH_PAL_NATIVE_NET
HLE_IMPORT_VAR(CITH_PadAwaitingStart);
void CITH_SUB_0014B280(void);
#endif
int cith_house_fish_dialogue(void);
void cith_sound_settings_tick(int editing);
static uint64_t milliseconds(void);
static void poll_enemy_events(int role);
static uint32_t world_visit(uint32_t level, uint64_t now);
static uint32_t location_visit(uint32_t level, uint64_t now, bool linked);
static void publish_location(uint32_t level, uint32_t room);
static void publish_house(bool immediate);
static bool receive_house(HouseFrame *sample);

static bool file_path(char path[PATH_MAX], const char *dir, const char *name)
{
    int count = snprintf(path, PATH_MAX, "%s/%s", dir, name);
    return count > 0 && count < PATH_MAX;
}

static void reset_session_state(void)
{
    slot = -1;
    location[0] = location_tmp[0] = peer_connected[0] = 0;
    house_pose[0] = house_pose_tmp[0] = 0;
    start_path[0] = start_tmp[0] = 0;
    start_seq_sent = guest_start_seq = guest_start_mode = 0;
    guest_frontend_entering = entered_gameplay = false;
    poll_start_deadline = 0;
    pause_path[0] = pause_tmp[0] = 0;
    pause_published = -1;
    sent = consumed = confirmed_portal_visit = 0;
    published_level = published_room = 0;
    reported_block = reported_clock = false;
    host_location_seen = host_started_in_level = lobby_guest = false;
    house_follow_node = reported_route = 0;
    routing_direction = PAL_HOUSE_NO_DIRECTION;
    memset(&house_frame, 0, sizeof house_frame);
    house_draw = house_peer_frame = mirrored_camera = spectator_camera = false;
    reported_house = reported_house_follow = false;
    spectated_seat = spectator_targets = 0;
    spectator_direction = 0;
    next_publish = next_report = 0;
    host_paused = bonus_start_held = false;
    guest_overlay = 0;
    pause_since = pause_total = next_pause_read = 0;
    poll_next_read = poll_campaign_deadline = poll_title_retry_at = 0;
    loc_visit_last_level = playable_last_level = playable_last_room = 0;
    loc_visit_next_read = 0;
    loc_visit_seq = loc_visit_level = loc_visit_room = 0;
    pal_campaign_reset();
}

static int session_slot(void)
{
    const uint32_t epoch = pal_session_epoch();
    if (session_epoch_seen != epoch) {
        session_epoch_seen = epoch;
        reset_session_state();
    }
    if (slot < 0) {
        const char *role = getenv("CITH_SESSION_SLOT");
        const char *dir = getenv("CITH_SESSION_DIR");
        if (!role || !dir || !*dir) return 0;
        if ((strcmp(role, "1") == 0 || strcmp(role, "2") == 0) &&
            file_path(location, dir, "p1.location") && file_path(location_tmp, dir, "p1.location.xbox") &&
            file_path(peer_connected, dir, "peer-connected") && file_path(house_pose, dir, "hub.pose") &&
            file_path(house_pose_tmp, dir, "hub.pose.xbox") &&
            file_path(start_path, dir, "xbox.start") && file_path(start_tmp, dir, "xbox.start.xbox"))
            slot = role[0] - '0';
        else slot = 0;
    }
    return slot;
}

static bool level_ready(void)
{
    return HLE_MEM32(PLAY_MODE) != TITLE_ATTRACT_DEMO && !HLE_MEM32(EXIT_STATE) &&
           !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING);
}

bool pal_pause_menu_open(void)
{
    return guest_overlay || HLE_MEM32(ACTIVE_PAUSE);
}

bool pal_host_pause_visible(void)
{
    return host_paused && session_slot() == GUEST && HLE_MEM32(CURRENT_LEVEL) && level_ready();
}

static bool read_host_pause(void)
{
    if (!pal_file_exists(peer_connected)) return false;
    PalFile *file = pal_fopen(pause_path, "r");
    if (!file) return false;
    char record[16];
    bool paused = pal_fgets(record, sizeof record, file) && !strcmp(record, "CITHXPAUSE1 1\n");
    pal_fclose(file);
    return paused;
}

static void publish_pause(bool paused)
{
    if (pause_published == (int)paused) return;
    PalFile *file = pal_fopen(pause_tmp, "wb");
    if (!file) return;
    const bool ok = pal_fprintf(file, "CITHXPAUSE1 %d\n", paused) > 0;
    if (pal_fclose(file) == 0 && ok && pal_replace_file(pause_tmp, pause_path)) pause_published = paused;
}

static bool pause_paths(void)
{
    if (pause_path[0]) return true;
    const char *dir = getenv("CITH_SESSION_DIR");
    if (file_path(pause_path, dir, "xbox.pause") && file_path(pause_tmp, dir, "xbox.pause.tmp")) return true;
    pause_path[0] = 0;
    return false;
}

static void set_host_paused(bool paused, uint64_t now)
{
    if (paused == host_paused) return;
    if (paused) pause_since = now;
    else pause_total += now - pause_since;
    host_paused = paused;
    const char *trace = PAL_ENV(BONUS_TRACE);
    if (trace && !strcmp(trace, "1"))
        fprintf(stderr, "coop pause: role=%d level=%u active=%u\n",
                session_slot(), HLE_MEM32(CURRENT_LEVEL), (unsigned)paused);
}

static bool uses_local_pause_menu(void)
{
    return session_slot() == GUEST && HLE_MEM32(CURRENT_LEVEL) && level_ready() && pal_pause_menu_open();
}

void __wrap_sub_0008AC30(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_0008AC30();
    /* Skip the stock white fade and blocking menu, not its input or HUD. */
    if (((caller == MODAL_FADE_CHECK && !g_eax) || (caller == MODAL_PAUSE_CHECK && g_eax == REQUEST_MODAL)) &&
        uses_local_pause_menu()) g_eax = REQUEST_OVERLAY;
}

void cith_hud_dialogue_begin(void);
void cith_hud_dialogue_end(void);

void __wrap_sub_000792E0(void)
{
    const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
    if (HLE_MEM32(g_esp) == FRAME_OVERLAY_RETURN && table && HLE_MEM32(table + 0x0C) == PAUSE_ROW &&
        uses_local_pause_menu() && HLE_MEM32(ACTIVE_PAUSE)) {
        /* In row 2 the stock frame skips this draw because the modal loop normally owns it. */
        const struct recomp_cpu cpu = g_cpu;
        g_esp -= 4;
        HLE_MEM32(g_esp) = MENU_DRAW_RETURN;
        CITH_SUB_000A8660();
        g_cpu = cpu;
    }
    const uint32_t row = table ? HLE_MEM32(table + 0xC) : 0;
    cith_hud_dialogue_begin();
    if (HLE_MEM32(g_esp) == FRAME_OVERLAY_RETURN && level_ready() && !host_paused &&
        !pal_pause_menu_open() && row != 4 && row != 11 &&
        pal_dialogue_draw(__real_sub_000792E0, pal_boss_local_dialogue() || HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE)) {
        cith_hud_dialogue_end();
        g_esp += 4; /* The direct-call wrapper still owns the original return word. */
        return;
    }
    __real_sub_000792E0();
    cith_hud_dialogue_end();
}

#ifdef CITH_PAL_NATIVE_NET
static bool host_disconnect_exit_pending;

static uint32_t seat_notice_accent(unsigned seat)
{
    const unsigned color = pal_player_color(seat);
    const PalPlayerTint tint = pal_player_tint(color == 1 ? PAL_CAT_COLORS : color, 0);
    const uint32_t r = (uint32_t)(tint.accent[0] * 255.f + 0.5f);
    const uint32_t g = (uint32_t)(tint.accent[1] * 255.f + 0.5f);
    const uint32_t b = (uint32_t)(tint.accent[2] * 255.f + 0.5f);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static void poll_host_disconnect(void)
{
    char reason[96];
    if (pal_net_take_host_disconnect(reason, sizeof reason)) {
        const char *msg = reason[0] ? reason : "Host closed the session";
        pal_lobby_notice_push(msg, 0xFFE85C4Au, 7000u);
        if (HLE_MEM32(CURRENT_LEVEL) != 0) {
            host_disconnect_exit_pending = true;
            if (HLE_MEM32(ACTIVE_PAUSE)) {
                HLE_MEM32(ACTIVE_PAUSE) = 0;
                pal_pause_nickname_cancel();
            }
            fprintf(stderr, "CITH Co-op: %s; returning to Main Menu\n", msg);
        }
    }
    if (!host_disconnect_exit_pending) return;
    if (HLE_MEM32(CURRENT_LEVEL) == 0) {
        host_disconnect_exit_pending = false;
        return;
    }
    if (!HLE_MEM32(EXIT_STATE) && !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING)) {
        if (HLE_MEM32(ACTIVE_PAUSE)) {
            HLE_MEM32(ACTIVE_PAUSE) = 0;
            pal_pause_nickname_cancel();
        }
        HLE_MEM32(EXIT_TO_TITLE) = 0;
        HLE_MEM32(EXIT_STATE) = EXIT_TO_MENU;
    }
}

static void poll_lobby_roster_notices(int active_role)
{
    static uint64_t tracked_epoch;
    static bool primed;
    static uint64_t next_poll_ms;
    static uint64_t quiet_until_ms;
    static uint64_t known_gen[PAL_PLAYER_SEATS + 1];
    static char known_name[PAL_PLAYER_SEATS + 1][32];
    static uint32_t known_accent[PAL_PLAYER_SEATS + 1];
    static uint64_t pending_gen[PAL_PLAYER_SEATS + 1];
    static uint64_t pending_since[PAL_PLAYER_SEATS + 1];

    if (!active_role) {
        primed = false;
        memset(known_gen, 0, sizeof known_gen);
        memset(pending_gen, 0, sizeof pending_gen);
        return;
    }
    const uint64_t now = milliseconds();
    if (now < next_poll_ms) return;
    next_poll_ms = now + 80;

    const uint64_t epoch = pal_session_epoch();
    const unsigned local = pal_player_local_seat();
    if (!primed || epoch != tracked_epoch) {
        tracked_epoch = epoch;
        primed = true;
        /* Grace window on join so late-joiners aren't spammed with existing peers. */
        quiet_until_ms = now + (active_role == GUEST ? 1400 : 250);
        memset(known_gen, 0, sizeof known_gen);
        memset(pending_gen, 0, sizeof pending_gen);
        for (unsigned s = 1; s <= PAL_PLAYER_SEATS; ++s) {
            if (s == local) continue;
            uint64_t g = pal_seat_generation(s);
            if (g) {
                known_gen[s] = g;
                snprintf(known_name[s], sizeof known_name[s], "%s", pal_player_display_name(s));
                known_accent[s] = seat_notice_accent(s);
            }
        }
        return;
    }

    for (unsigned s = 1; s <= PAL_PLAYER_SEATS; ++s) {
        if (s == local) continue;
        const uint64_t gen = pal_seat_generation(s);
        if (gen && gen != known_gen[s]) {
            if (now < quiet_until_ms) {
                known_gen[s] = gen;
                snprintf(known_name[s], sizeof known_name[s], "%s", pal_player_display_name(s));
                known_accent[s] = seat_notice_accent(s);
                pending_gen[s] = 0;
                continue;
            }
            if (pending_gen[s] != gen) {
                pending_gen[s] = gen;
                pending_since[s] = now;
            }
            const char *name = pal_player_display_name(s);
            char fallback[16];
            snprintf(fallback, sizeof fallback, "Player %u", s);
            const bool named = name && *name && strcmp(name, fallback) != 0;
            if (named || now - pending_since[s] >= 280) {
                known_gen[s] = gen;
                snprintf(known_name[s], sizeof known_name[s], "%s", name && *name ? name : fallback);
                known_accent[s] = seat_notice_accent(s);
                pending_gen[s] = 0;
                if (s != 1) {
                    char msg[72];
                    snprintf(msg, sizeof msg, "%s joined the lobby", known_name[s]);
                    pal_lobby_notice_push(msg, known_accent[s], 4200u);
                }
            }
        } else if (!gen && known_gen[s]) {
            if (s != 1 && now >= quiet_until_ms) {
                char msg[72];
                snprintf(msg, sizeof msg, "%s left the lobby",
                         known_name[s][0] ? known_name[s] : "A player");
                pal_lobby_notice_push(msg, known_accent[s], 4200u);
            }
            known_gen[s] = 0;
            pending_gen[s] = 0;
            known_name[s][0] = '\0';
        } else if (gen && gen == known_gen[s]) {
            snprintf(known_name[s], sizeof known_name[s], "%s", pal_player_display_name(s));
            known_accent[s] = seat_notice_accent(s);
        }
    }
}
#else
static void poll_host_disconnect(void) {}
static void poll_lobby_roster_notices(int active_role) { (void)active_role; }
#endif

HLE_EXPORT(CITH_PauseMenuTick)
{
    pal_net_lobby_tick();
    poll_host_disconnect();
    const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
    const bool local = table && HLE_MEM32(table + 0x0C) == PAUSE_ROW && uses_local_pause_menu();
    HLE_CALL_ORIGINAL(CITH_PauseMenuTick);
    if (local && uses_local_pause_menu()) {
        /* Row 2 leaves input to the stock modal loop; tick the same menu in the game loop instead. */
        const uint32_t stack = g_esp;
        g_esp -= 4;
        HLE_MEM32(g_esp) = MENU_TICK_RETURN;
        CITH_SUB_000A83B0();
        g_esp = stack;
    }
    const int active_role = session_slot();
    if (active_role != 0 && HLE_MEM32(CURRENT_LEVEL) != 0) entered_gameplay = true;
    if (active_role != 0 && HLE_MEM32(CURRENT_LEVEL) != 0 && HLE_MEM32(EXIT_STATE) == EXIT_TO_MENU) {
        /* Stock committed Exit to Menu. Leave the round without closing the title. */
        const char *dir = getenv("CITH_SESSION_DIR");
        char path[PATH_MAX];
        if (dir && *dir && file_path(path, dir, "xbox.leave")) {
            PalFile *marker = pal_fopen(path, "w");
            if (marker) pal_fclose(marker);
        }
#ifdef CITH_PAL_NATIVE_NET
        entered_gameplay = false;
        lobby_guest = false;
        guest_frontend_entering = false;
        guest_start_mode = 0;
        consumed = 0;
        host_paused = false;
        pal_lobby_on_frontend_menu();
#endif
    }
    if (active_role != HOST || !pause_paths()) return;
    const bool paused = HLE_MEM32(CURRENT_LEVEL) && level_ready() && pal_pause_menu_open();
    set_host_paused(paused, milliseconds());
    publish_pause(paused);
}

static uint32_t state_row(uint32_t table, unsigned index)
{
    const uint32_t rows = table ? HLE_MEM32(table + 0x14) : 0;
    return rows && index < HLE_MEM32(table + 4) ? HLE_MEM32(rows + 4 * index) : 0;
}

static uint32_t entry_script(void)
{
    /* The room loader alone registers lvl_in.scr with these two callbacks. */
    for (unsigned i = 0; i < SCRIPT_SLOTS; ++i) {
        const uint32_t record = SCRIPT_STATE + i * SCRIPT_STATE_SIZE;
        if (HLE_MEM32(record + 0x6C) && HLE_MEM32(record + 8) == ENTRY_SCRIPT_BEGIN &&
            HLE_MEM32(record + 0xC) == ENTRY_SCRIPT_END) return record;
    }
    return 0;
}

static unsigned bonus_ready_row(void)
{
    const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
    if (!level_ready() || !table || HLE_MEM32(table + 0x10) == SCRIPT_ROW || entry_script()) return 0;
    return HLE_MEM32(table + 0x0C);
}

static bool bonus_cat_waiting(void)
{
    if (!pal_bonus_waiting_to_start()) return false;
    const unsigned row = bonus_ready_row();
    return row == GAMEPLAY_ROW || row == PAUSE_ROW;
}

bool pal_pause_cat_frozen(void)
{
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL);
    if (level < 3 || level > PAL_LEVEL_MAX || !level_ready()) return false;
    if (pal_is_bonus_level(level)) return bonus_start_held || bonus_cat_waiting();
    return pal_boss_hold_cat() || (session_slot() == GUEST && pal_pause_menu_open());
}

static void save_cat_pose(CatHold *hold)
{
    hold->level = HLE_MEM32(CURRENT_LEVEL);
    hold->room = HLE_MEM32(CURRENT_ROOM);
    memcpy(hold->cat, HLE_PTR(CAT_ROOT), sizeof hold->cat);
    memcpy(hold->previous, HLE_PTR(CAT_PREVIOUS), sizeof hold->previous);
}

static void restore_cat_pose(const CatHold *hold)
{
    if (hold->level && hold->level == HLE_MEM32(CURRENT_LEVEL) && hold->room == HLE_MEM32(CURRENT_ROOM) && level_ready()) {
        memcpy(HLE_PTR(CAT_ROOT), hold->cat, sizeof hold->cat);
        memcpy(HLE_PTR(CAT_PREVIOUS), hold->previous, sizeof hold->previous);
    }
}

static void stock_game_frame(int role)
{
    const bool enemy_physics = role && !host_paused && pal_enemy_physics_enabled();
    const uint32_t current_level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    const uint64_t now = role ? milliseconds() : 0;
    const bool ready = role && room < PAL_ROOM_COUNT && level_ready();
    const bool boss = ready && pal_boss_level(current_level);
    const bool connected = role == GUEST && pal_file_exists(peer_connected);
    if (role == HOST && boss && !host_paused) publish_location(current_level, room);
    const uint32_t visit = ready ? world_visit(current_level, now) : 0;
    if (ready && current_level >= 3) {
        /* A host return must arrive even when a pause or dialogue skips the Cat tick. */
        pal_finish_poll(visit ? visit : location_visit(current_level, now, true), current_level, now);
    }
    const uint32_t dialogue_visit = !ready ? 0 : current_level == PAL_HOUSE ? location_visit(current_level, now, false) : boss ? visit : 0;
    if (!role || !host_paused) pal_boss_poll(role, current_level, boss ? visit : 0, now, connected);
    pal_dialogue_poll(role, current_level, dialogue_visit, boss ? pal_boss_dialogue_attempt() : 0, now, connected);
    if (role == HOST) pal_dialogue_publish(pal_boss_victory_dialogue_done());
    if (role && !host_paused) {
        if (boss && visit) pal_team_poll(visit, current_level, room, now);
        pal_boss_supply_poll(role, visit, current_level, now);
        /* The native row still holds the world while a dialogue page closes. */
        const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
        const unsigned row = table ? HLE_MEM32(table + 0xC) : 0;
        const unsigned next = table ? HLE_MEM32(table + 0x10) : 0;
        const bool fish = next == FISH_DIALOGUE_ROW || (row == FISH_DIALOGUE_ROW && next != GAMEPLAY_ROW);
        if (fish && visit) {
            /* A local Fish dialogue skips the normal switch tick, not permanent world changes. */
            pal_switch_poll(visit, current_level, now);
            pal_switch_apply_goonamite();
        }
        if (enemy_physics) pal_enemy_pose_begin(visit, current_level, room, now - pause_total, fish);
    }
    CatHold pose = {0};
    /* A clock receipt during this frame cannot unlock the Cat after the hazard step already ran. */
    bonus_start_held = bonus_cat_waiting();
    if (bonus_start_held) save_cat_pose(&pose);
    HLE_CALL_ORIGINAL(CITH_GameFrame);
    cith_sound_settings_tick(0);
    restore_cat_pose(&pose);
    bonus_start_held = false;
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL);
    if (role && level && level_ready() && !host_paused) {
        const uint64_t now = milliseconds();
        pal_magic_sync_poll(now);
        if (level != PAL_HOUSE) pal_key_poll(world_visit(level, now), now);
    }
    poll_enemy_events(role);
    if (enemy_physics) pal_enemy_pose_end();
}

static void bonus_frame(int role)
{
    if (!role || !pal_is_bonus_level(HLE_MEM32(CURRENT_LEVEL))) return;
    const bool playable = bonus_ready_row() == GAMEPLAY_ROW;
    if (role == HOST && playable) pal_bonus_intro_finished();
    float dt;
    memcpy(&dt, HLE_PTR(GAME_DT), sizeof dt);
    pal_bonus_chase_frame(playable, host_paused, dt);
    /* The stock intro can skip the player update that normally polls bonus packets. */
    if (!playable) pal_bonus_tick(role, level_ready(), milliseconds());
}

static uint32_t qa_portal(unsigned level)
{
    for (unsigned i = 0; i < PAL_HOUSE_NODE_COUNT; ++i) {
        const uint32_t row = HOUSE_PORTALS + i * HOUSE_PORTAL_SIZE;
        if (HLE_MEM32(row + 4) == level) return row;
    }
    return 0;
}

static bool qa_portal_locked(uint32_t row)
{
    const unsigned flags = HLE_MEM32(row + PORTAL_FLAGS);
    return (flags & 2) || (flags & 12) == 12;
}

static void qa_load_level(unsigned level)
{
    HLE_MEM32(REQUESTED_LEVEL) = level;
    HLE_MEM32(EXIT_STATE) = LOAD_REQUESTED_LEVEL;
}

static void qa_bypass_portal(unsigned level)
{
    /* Load the level without changing the House's campaign or portal flags. */
    qa_load_level(level);
    publish_location(level, 0);
    fprintf(stderr, "coop object QA: direct entry to PAL level=%u\n", level);
}

static bool qa_house_dialogue(void)
{
    return hle_var_CITH_DialogueState && HLE_MEM32(hle_var_CITH_DialogueState) && cith_house_fish_dialogue();
}

static const char *qa_start_route(bool house, unsigned level, bool check, bool direct)
{
    const unsigned current = HLE_MEM32(CURRENT_LEVEL);
    if (!session_slot()) return "blocked";
    if (!house && session_slot() != HOST) return "not-host";
    if (pal_object_qa_frozen()) return "blocked-frozen";
    if (!level_ready() || pal_pause_menu_open() || host_paused) return "blocked";
    if (current == PAL_HOUSE && !house && qa_house_dialogue()) return "house-dialogue";
    if (house) {
        if (current == PAL_HOUSE) return check ? "ready" : "returned";
        if (pal_is_bonus_level(current)) return "leave-bonus-in-menu";
        if (current < 3 || current > PAL_LEVEL_MAX) return "blocked";
        if (check) return "ready";
        /* QA retreat runs the normal loader, not the campaign's finish/save callback. */
        level = PAL_HOUSE;
        qa_load_level(level);
    } else {
        if (current == level) return "entered";
        if (current != PAL_HOUSE) return "needs-house";
        if (HLE_MEM32(HOUSE_STATE) != HOUSE_WAITING) return "house-busy";
        const uint32_t portal = level >= 3 ? qa_portal(level) : 0;
        if (!portal) {
            if (!direct) return "no-portal";
            qa_bypass_portal(level);
        } else {
            qa_route_node = HLE_MEM32(portal);
            if (qa_route_node >= PAL_HOUSE_NODE_COUNT) return "no-portal";
            if (direct || qa_portal_locked(portal)) qa_bypass_portal(level);
        }
    }
    qa_route_level = level;
    qa_route_until = milliseconds() + 35000;
    qa_route_state_seen = qa_route_node_seen = UINT32_MAX;
    fprintf(stderr, "coop object QA: route start level=%u from=%u destination-node=%u\n", level, current, qa_route_node);
    return NULL;
}

static void qa_route_tick(bool ready)
{
    qa_route_direction = PAL_HOUSE_NO_DIRECTION;
    if (!qa_route_level) return;
    const unsigned level = HLE_MEM32(CURRENT_LEVEL);
    const char *result = NULL;
    if (ready && level == qa_route_level) result = level == PAL_HOUSE ? "returned" : "entered";
    else if (milliseconds() >= qa_route_until) result = "route-timeout";
    else if (ready && level == PAL_HOUSE) {
        const unsigned state = HLE_MEM32(HOUSE_STATE);
        const unsigned node = current_node();
        if (state == HOUSE_WAITING && qa_house_dialogue()) result = "house-dialogue";
        else if (state == HOUSE_WAITING && node != qa_route_node) {
            qa_route_direction = route_direction(node, qa_route_node);
            if (qa_route_direction == PAL_HOUSE_NO_DIRECTION) qa_bypass_portal(qa_route_level);
        }
        if (state != qa_route_state_seen || node != qa_route_node_seen) {
            qa_route_state_seen = state;
            qa_route_node_seen = node;
            fprintf(stderr, "coop object QA: route state=%u node=%u direction=%d\n",
                    state, node, (int)qa_route_direction);
        }
    }
    if (result) {
        qa_route_level = 0;
        pal_object_qa_route_done(result);
    }
}

HLE_EXPORT(CITH_GameFrame)
{
    const int role = session_slot();
    if (role && PAL_ENV(OBJECT_QA)) {
        const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
        const bool ready = level_ready();
        const bool playable = level >= 3 && level <= PAL_LEVEL_MAX && ready;
        const bool can_warp = playable && room < PAL_ROOM_COUNT && !pal_pause_cat_frozen() &&
            bonus_ready_row() == GAMEPLAY_ROW && !pal_pause_menu_open() &&
            !host_paused && !pal_team_hold_cat(level, room);
        qa_route_tick(ready);
        if (pal_object_qa_frame(ready, can_warp, pal_session_seat((unsigned)role), qa_start_route)) HLE_RETURN(0);
    }
    if (role != GUEST || !HLE_MEM32(CURRENT_LEVEL) || !level_ready() || !pause_paths()) {
        stock_game_frame(role);
        bonus_frame(role);
        return;
    }
    /* Never allow a guest to get stuck in an idle FISH_DIALOGUE_ROW (row 6 freezes the clock,
     * which makes pause appear inverted because PAUSE_ROW runs the clock while row 6 stops it). */
    {
        const uint32_t tbl = HLE_MEM32(GAME_STATE_TABLE);
        const bool comms_idle = !HLE_MEM32(COMMS_STATE) && !HLE_MEM32(COMMS_VOICE_ONLY);
        if (tbl && comms_idle) {
            const uint32_t cur = HLE_MEM32(tbl + 0x0C);
            if (cur == FISH_DIALOGUE_ROW) {
                const uint32_t ret = HLE_MEM32(COMMS_RETURN_ROW);
                if (!ret || ret == PAUSE_ROW || ret == FISH_DIALOGUE_ROW || ret == SAVE_MENU_ROW)
                    HLE_MEM32(COMMS_RETURN_ROW) = GAMEPLAY_ROW;
            }
            if (cur == PAUSE_ROW && HLE_MEM32(SAVED_PAUSE_ROW) == FISH_DIALOGUE_ROW)
                HLE_MEM32(SAVED_PAUSE_ROW) = GAMEPLAY_ROW;
        }
    }
    const uint64_t now = milliseconds();
    if (now >= next_pause_read) {
        set_host_paused(read_host_pause(), now);
        next_pause_read = now + 25;
    }
    /* Stock can change rows before checking whether the early world update may run. */
    const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
    const uint32_t current = table ? HLE_MEM32(table + 0x0C) : 0;
    const unsigned indices[] = {current, table ? HLE_MEM32(table + 0x10) : 0, GAMEPLAY_ROW, SCRIPT_ROW, PAUSE_ROW};
    uint32_t rows[sizeof indices / sizeof *indices] = {0}, flags[sizeof indices / sizeof *indices] = {0};
    for (unsigned i = 0; i < sizeof indices / sizeof *indices; ++i) {
        if (host_paused || (i == 0 && current == PAUSE_ROW)) rows[i] = state_row(table, indices[i]);
        if (rows[i]) flags[i] = HLE_MEM32(rows[i]);
    }
    for (unsigned i = 0; i < sizeof indices / sizeof *indices; ++i)
        if (rows[i]) HLE_MEM32(rows[i]) = (flags[i] & ~ROW_RUN_CLOCK) | !host_paused;
    if (host_paused || current == GAMEPLAY_ROW || current == PAUSE_ROW)
        HLE_MEM32(GAME_TIMER_STOP) = host_paused;
    stock_game_frame(role);
    if (HLE_MEM32(GAME_STATE_TABLE) == table)
        for (unsigned i = 0; i < sizeof indices / sizeof *indices; ++i)
            if (rows[i] && state_row(table, indices[i]) == rows[i])
                HLE_MEM32(rows[i]) = (HLE_MEM32(rows[i]) & ~ROW_RUN_CLOCK) | (flags[i] & ROW_RUN_CLOCK);
    bonus_frame(role);
}

HLE_EXPORT(CITH_WorldScriptStep)
{
    bool catching_up = false;
    if (HLE_MEM32(g_esp) == WORLD_SCRIPT_RETURN && session_slot() == GUEST && level_ready()) {
        if (host_paused) HLE_RETURN(0);
        if (pal_bonus_host_started()) {
            const uint32_t record = entry_script(), table = HLE_MEM32(SCRIPT_DATA_TABLE);
            if (record && table && HLE_MEM32(record + 4)) {
                /* Advance only the entry script. Stock still executes its camera and switch commands. */
                const uint32_t address = table + HLE_MEM32(record) * SCRIPT_DATA_SIZE + SCRIPT_ELAPSED;
                float elapsed;
                memcpy(&elapsed, HLE_PTR(address), sizeof elapsed);
                elapsed += 1.0f;
                memcpy(HLE_PTR(address), &elapsed, sizeof elapsed);
                catching_up = true;
            }
        }
    }
    HLE_CALL_ORIGINAL(CITH_WorldScriptStep);
    if (catching_up && !entry_script())
        fprintf(stderr, "coop bonus sync: guest finished entry level=%u\n", HLE_MEM32(CURRENT_LEVEL));
}

HLE_EXPORT(CITH_TriggerActionSwitch)
{
    /* All retail bonus entry scripts arm their chase through this script opcode. */
    const bool bonus_entry = HLE_MEM32(g_esp) == CITH_VA_0005F27B && pal_bonus_active() && entry_script();
    HLE_CALL_ORIGINAL(CITH_TriggerActionSwitch);
    if (bonus_entry) pal_bonus_chase_arm();
}

HLE_EXPORT(CITH_ScriptCameraUpdate)
{
    const unsigned mode = HLE_MEM32(SCRIPT_CAMERA_MODE);
    if (mode >= 3 && mode <= 5 && session_slot() == GUEST && !host_paused && level_ready() &&
        pal_bonus_host_started() && entry_script()) {
        /* waitcam uses a separate clock. Let stock finish each authored segment in order. */
        double now;
        float start, duration;
        memcpy(&now, HLE_PTR(GAME_TIME), sizeof now);
        memcpy(&start, HLE_PTR(SCRIPT_CAMERA_START), sizeof start);
        memcpy(&duration, HLE_PTR(SCRIPT_CAMERA_DURATION), sizeof duration);
        const float end_this_frame = (float)(now - duration - (mode == 4 ? 0.0 : 0.02));
        if (duration > 0 && isfinite(end_this_frame) && start > end_this_frame)
            memcpy(HLE_PTR(SCRIPT_CAMERA_START), &end_this_frame, sizeof end_this_frame);
    }
    HLE_CALL_ORIGINAL(CITH_ScriptCameraUpdate);
}

static bool pause_world_enter(OverlayStep *overlay)
{
    *overlay = (OverlayStep){0};
    if (session_slot() != GUEST || !HLE_MEM32(CURRENT_LEVEL) || !level_ready()) return true;
    if (host_paused) return false;
    overlay->panel = HLE_MEM32(ACTIVE_PAUSE);
    if (overlay->panel) {
        /* World-side motion, such as a carrying platform, cannot move a paused Cat. */
        if (pal_pause_cat_frozen()) save_cat_pose(&overlay->pose);
        /* Stock couples world updates to menu presence. Keep the menu between simulation steps,
         * and expose the underlying world row (not PAUSE_ROW) so boss/dialogue transitions
         * never enter FISH_DIALOGUE_ROW from PAUSE_ROW (which skips COMMS init and inverts pause). */
        const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
        if (table && HLE_MEM32(table + 0x0C) == PAUSE_ROW) {
            uint32_t underlying = HLE_MEM32(SAVED_PAUSE_ROW);
            const uint32_t count = HLE_MEM32(table + 4);
            if (!underlying || underlying == PAUSE_ROW || underlying == SAVE_MENU_ROW ||
                (count && underlying >= count))
                underlying = GAMEPLAY_ROW;
            overlay->table = table;
            overlay->underlying = underlying;
            overlay->prev_pending = HLE_MEM32(table + GAME_STATE_PENDING);
            HLE_MEM32(table + 0x0C) = underlying;
        }
        guest_overlay = overlay->panel;
        HLE_MEM32(ACTIVE_PAUSE) = 0;
    }
    return true;
}

static void pause_world_leave(const OverlayStep *overlay)
{
    if (!overlay->panel) return;
    const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
    bool keep_pause = level_ready();
    if (overlay->table && table == overlay->table) {
        const uint32_t now_row = HLE_MEM32(table + 0x0C);
        const uint32_t now_pending = HLE_MEM32(table + GAME_STATE_PENDING);
        if (!keep_pause || now_row == 4 || now_row == 11 || now_row == SAVE_MENU_ROW ||
            now_pending == 4 || now_pending == 11) {
            keep_pause = false;
            pal_pause_nickname_cancel();
        } else {
            if (now_row != overlay->underlying && now_row && now_row != PAUSE_ROW && now_row != SAVE_MENU_ROW)
                HLE_MEM32(SAVED_PAUSE_ROW) = now_row;
            if (now_pending != overlay->prev_pending && now_pending != 0xFFFFFFFFu &&
                now_pending != PAUSE_ROW) {
                if (now_pending == GAMEPLAY_ROW || now_pending == SCRIPT_ROW)
                    HLE_MEM32(SAVED_PAUSE_ROW) = now_pending;
                if (now_pending == GAMEPLAY_ROW || now_pending == SCRIPT_ROW ||
                    now_pending == FISH_DIALOGUE_ROW)
                    HLE_MEM32(table + GAME_STATE_PENDING) = overlay->prev_pending;
            }
            HLE_MEM32(table + 0x0C) = PAUSE_ROW;
        }
    } else if (keep_pause && table && HLE_MEM32(table + 0x0C) != PAUSE_ROW) {
        keep_pause = false;
        pal_pause_nickname_cancel();
    }
    if (keep_pause) {
        restore_cat_pose(&overlay->pose);
        if (!HLE_MEM32(ACTIVE_PAUSE)) HLE_MEM32(ACTIVE_PAUSE) = overlay->panel;
    }
    guest_overlay = 0;
}

HLE_EXPORT(CITH_WorldStep)
{
    OverlayStep overlay;
    if (!pause_world_enter(&overlay)) HLE_RETURN(0);
    HLE_CALL_ORIGINAL(CITH_WorldStep);
    pause_world_leave(&overlay);
}

HLE_EXPORT(CITH_WorldPostStep)
{
    OverlayStep overlay;
    if (!pause_world_enter(&overlay)) HLE_RETURN(0);
    HLE_CALL_ORIGINAL(CITH_WorldPostStep);
    pause_world_leave(&overlay);
}

HLE_EXPORT(CITH_WorldCameraStep)
{
    OverlayStep overlay;
    if (!pause_world_enter(&overlay)) HLE_RETURN(0);
    HLE_CALL_ORIGINAL(CITH_WorldCameraStep);
    pause_world_leave(&overlay);
}

/* The House runs its hub, Cat and camera block from the level callback in CITH_GameFrame, not
 * CITH_WorldStep, and skips that block while ACTIVE_PAUSE is set. Give it the same overlay step. */
void __wrap_sub_00151120(void)
{
    OverlayStep overlay;
    if (HLE_MEM32(CURRENT_LEVEL) != PAL_HOUSE || !pause_world_enter(&overlay)) {
        __real_sub_00151120();
        return;
    }
    __real_sub_00151120();
    pause_world_leave(&overlay);
}

static void publish_location(uint32_t level, uint32_t room)
{
    if (published_level == level && published_room == room) return;
    PalFile *file = pal_fopen(location_tmp, "wb");
    if (!file) return;
    /* A room change, including a linked archive load, is not a new visit. */
    unsigned seq = sent + (pal_team_level_scope(published_level) != pal_team_level_scope(level));
    bool written = pal_fprintf(file, "CITHXLOC1 %u %u %u\n", seq, level, room) > 0;
    if (pal_fclose(file) != 0 || !written || !pal_replace_file(location_tmp, location)) return;
    published_level = level;
    published_room = room;
    sent = seq;
    if (level != PAL_HOUSE) {
        confirmed_portal_visit = 0;
        pal_unlink_file(house_pose);
        if (start_path[0]) pal_unlink_file(start_path);
        reported_house = false;
    }
}

typedef struct { unsigned sequence, level, room; } HostLocation;
typedef struct { unsigned sequence, entered_level, room, node; uint32_t descriptor; } PortalRequest;

static HostLocation read_host_location(void)
{
    if (!pal_file_exists(peer_connected)) return (HostLocation){0};
    PalFile *file = pal_fopen(location, "r");
    if (!file) return (HostLocation){0};
    char record[41];
    bool read = pal_fgets(record, sizeof(record), file) != NULL;
    pal_fclose(file);
    if (!read) return (HostLocation){0};
    unsigned seq, level, room;
    if (sscanf(record, "CITHXLOC1 %u %u %u", &seq, &level, &room) != 3) {
        /* The first PAL pilot used the PC record for Clock only. */
        if (sscanf(record, "CITHLOC1 %u %u %u", &seq, &level, &room) != 3 || level != 1 || room != 0)
            return (HostLocation){0};
        level = PAL_CLOCK;
    }
    if (!seq || (level != PAL_HOUSE && level < 3) || level > PAL_LEVEL_MAX || room >= PAL_ROOM_COUNT)
        return (HostLocation){0};
    if (!host_location_seen) {
        host_location_seen = true;
        host_started_in_level = level != PAL_HOUSE;
    }
    return (HostLocation){seq, level, room};
}

void pal_session_publish_start(unsigned mode)
{
    if (session_slot() != HOST || !start_path[0] || !start_tmp[0] || (mode != 1u && mode != 2u))
        return;
    const unsigned seq = ++start_seq_sent;
    PalFile *file = pal_fopen(start_tmp, "wb");
    if (!file) return;
    const bool ok = pal_fprintf(file, "CITHXSTART1 %u %u\n", seq, mode) > 0;
    if (pal_fclose(file) == 0 && ok)
        (void)pal_replace_file(start_tmp, start_path);
}

bool pal_session_guest_frontend_entering(void)
{
    return guest_frontend_entering;
}

unsigned pal_session_guest_start_mode(void)
{
    return guest_start_mode;
}

static bool read_frontend_start(unsigned *out_seq, unsigned *out_mode)
{
    if (!start_path[0] || !pal_file_exists(peer_connected)) return false;
    PalFile *file = pal_fopen(start_path, "r");
    if (!file) return false;
    char buf[32];
    const bool read = pal_fgets(buf, sizeof buf, file) != NULL;
    pal_fclose(file);
    if (!read) return false;
    unsigned seq = 0, mode = 0;
    if (sscanf(buf, "CITHXSTART1 %u %u", &seq, &mode) != 2 || !seq || (mode != 1u && mode != 2u))
        return false;
    *out_seq = seq;
    *out_mode = mode;
    return true;
}

void pal_session_poll_attachment(void)
{
    if (HLE_MEM32(CURRENT_LEVEL) == 0 && entered_gameplay) {
        entered_gameplay = false;
        lobby_guest = false;
        guest_frontend_entering = false;
        guest_start_mode = 0;
        consumed = 0;
        host_paused = false;
#ifdef CITH_PAL_NATIVE_NET
        pal_lobby_on_frontend_menu();
#endif
        return;
    }
    int role = pal_lobby_poll_session();
    poll_host_disconnect();
    const int current_slot = session_slot();
    if (current_slot != 0 && HLE_MEM32(CURRENT_LEVEL) != 0) {
        entered_gameplay = true;
        guest_frontend_entering = false;
        if (guest_start_mode != 0u &&
            (HLE_MEM32(CURRENT_LEVEL) >= 3u || HLE_MEM32(HOUSE_STATE) >= HOUSE_WAITING))
            guest_start_mode = 0u;
    }
    poll_lobby_roster_notices(current_slot);
    if (role == HOST) pal_menu_host_ready();
    if (role == GUEST) lobby_guest = true;
    if (!lobby_guest || current_slot != GUEST) return;
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL);
    if ((level && level != PAL_HOUSE) || !level_ready()) return;
    if (!level && guest_frontend_entering) {
        if (guest_start_mode == 2u) pal_campaign_receive();
        return;
    }
    const uint64_t now = milliseconds();
    if (now && now < poll_next_read) return;
    poll_next_read = now + 50;
    const bool campaign_ready = (!level || guest_start_mode != 1u) ? pal_campaign_receive() : false;
    if (!level) {
        unsigned start_seq = 0, start_mode = 0;
        if (read_frontend_start(&start_seq, &start_mode) && start_seq > guest_start_seq) {
            if (start_mode == 2u && !campaign_ready && now) {
                if (!poll_start_deadline) poll_start_deadline = now + 750;
                if (now < poll_start_deadline) return;
            }
#ifdef CITH_PAL_NATIVE_NET
            if (*(int8_t *)HLE_PTR(hle_var_CITH_ActivePad) == -1) {
                *(int8_t *)HLE_PTR(hle_var_CITH_ActivePad) = 0;
                HLE_MEM32(hle_var_CITH_PadAwaitingStart) = 0;
            }
            pal_online_guest_lobby_close();
            guest_start_seq = start_seq;
            guest_start_mode = start_mode;
            guest_frontend_entering = true;
            poll_start_deadline = 0;
            const struct recomp_cpu saved = g_cpu;
            g_esp -= 4;
            HLE_MEM32(g_esp) = CITH_VA_0014920A;
            CITH_SUB_0014B280();
            g_cpu = saved;
            return;
#endif
        }
    }
    const HostLocation host = read_host_location();
    if (!level && host.sequence && !campaign_ready && now) {
        /* An older host can still be joined without the optional campaign record. */
        if (!poll_campaign_deadline) poll_campaign_deadline = now + 750;
        if (now < poll_campaign_deadline) return;
    }
    if (level) poll_title_retry_at = 0;
    const bool title_retry = !level && host.sequence && host.level != 0 &&
        (host.sequence != consumed || (now && (!poll_title_retry_at || now >= poll_title_retry_at)));
    if ((host.sequence > consumed || title_retry) && host.level != level &&
        pal_latejoin_enter(host.level, host.room)) {
        consumed = host.sequence;
        poll_title_retry_at = !level && now ? now + 750 : 0;
    }
}

static PortalRequest pending_portal(void)
{
    const HostLocation host = read_host_location();
    if (!host.sequence) return (PortalRequest){0};
    unsigned visit = host.sequence, target_node = PAL_HOUSE_NODE_COUNT;
    if (lobby_guest) {
        HouseFrame intent;
        if (host.level != PAL_HOUSE || !receive_house(&intent) ||
            intent.portal_visit != host.sequence + 1 || !intent.follow_node || intent.follow_node > PAL_HOUSE_NODE_COUNT)
            return (PortalRequest){0};
        visit = intent.portal_visit;
        target_node = intent.follow_node - 1;
    } else if (host.level == PAL_HOUSE) {
        return (PortalRequest){0};
    }
    if (visit <= consumed) return (PortalRequest){0};
    for (unsigned i = 0; i < PAL_HOUSE_NODE_COUNT; ++i) {
        const uint32_t row = HOUSE_PORTALS + i * HOUSE_PORTAL_SIZE;
        const unsigned node = HLE_MEM32(row), level = HLE_MEM32(row + 4);
        if (node < PAL_HOUSE_NODE_COUNT && level >= 3 && level <= PAL_LEVEL_MAX &&
            (lobby_guest ? node == target_node : level == host.level))
            return (PortalRequest){visit, level, host.room, node, row};
    }
    return (PortalRequest){0};
}

static unsigned node_id(uint32_t node)
{
    if (node < HOUSE_NODES || node >= HOUSE_NODES + HOUSE_NODE_SIZE * PAL_HOUSE_NODE_COUNT ||
        (node - HOUSE_NODES) % HOUSE_NODE_SIZE != 0) return PAL_HOUSE_NODE_COUNT;
    return HLE_MEM32(node);
}

static unsigned current_node(void)
{
    return node_id(HLE_MEM32(CURRENT_NODE));
}

static uint32_t location_visit(uint32_t level, uint64_t now, bool linked)
{
    if ((level != PAL_HOUSE && level < 3) || level > PAL_LEVEL_MAX) return 0;
    if (slot == HOST) return published_level == level ? sent : 0;
    if (loc_visit_last_level != level || now >= loc_visit_next_read) {
        const HostLocation host = read_host_location();
        loc_visit_seq = host.sequence;
        loc_visit_level = host.level;
        loc_visit_room = host.room;
        loc_visit_last_level = level;
        loc_visit_next_read = now + 50;
    }
    const bool match = linked ? pal_team_level_scope(loc_visit_level) == pal_team_level_scope(level)
                              : loc_visit_level == level;
    return match ? loc_visit_seq : 0;
}

static uint32_t world_visit(uint32_t level, uint64_t now)
{
    if (level < 3) return 0;
    const uint32_t visit = location_visit(level, now, false);
    /* An already-playable guest has entered this visit, even without a House door. */
    if (slot == GUEST && visit > consumed) consumed = visit;
    return visit;
}

static uint32_t world_epoch(uint32_t level)
{
    /* A bonus level retry or a team wipe reloads the world: shared ledgers start fresh, as the stock game does. */
    const uint32_t bonus_retry = pal_is_bonus_level(level) && pal_bonus_attempt() > 1 ? pal_bonus_attempt() - 1 : 0;
    return (bonus_retry << 16) ^ pal_team_wipe_count();
}

static void poll_enemy_events(int role)
{
    if (!role || !pal_enemy_physics_enabled()) return;
    static uint32_t last_visit, last_level, last_room;
    static uint64_t next_poll;
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    const uint64_t now = milliseconds();
    const uint32_t visit = room < PAL_ROOM_COUNT && level_ready() ? world_visit(level, now) : 0;
    if (!visit) {
        if (last_visit) {
            pal_enemy_capture_suspend();
            pal_enemy_lifecycle_suspend();
        }
        last_visit = 0;
        return;
    }
    if (host_paused) return;
    /* A Fish dialogue can skip the Cat's contact step while enemy events still arrive. */
    if (visit != last_visit || level != last_level || room != last_room || now >= next_poll) {
        last_visit = visit;
        last_level = level;
        last_room = room;
        next_poll = now + 50;
        pal_enemy_capture_poll(role, visit, level, room, now);
        pal_enemy_lifecycle_set_epoch(world_epoch(level));
        pal_enemy_lifecycle_poll(role, visit, level, room, now);
    }
    pal_enemy_capture_frame(now);
}

static void poll_shared_world(uint32_t level, uint64_t now)
{
    const uint32_t visit = world_visit(level, now);
    const uint32_t linked_visit = !visit && level >= 3 ? location_visit(level, now, true) : visit;
    pal_bonus_world(slot, visit, level);
    const uint32_t epoch = world_epoch(level);
    pal_box_set_epoch(epoch);
    pal_switch_set_epoch(epoch);
    pal_box_poll(visit, level, now);
    pal_checkpoint_poll(visit, level, now);
    if (level == PAL_HOUSE) {
        pal_key_poll(0, now);
        pal_magic_sync_poll(now);
    }
    pal_finish_poll(linked_visit, level, now);
    pal_platform_poll(slot, linked_visit, level, now - pause_total);
    pal_switch_poll(visit, level, now);
    const uint32_t room = HLE_MEM32(CURRENT_ROOM);
    pal_goo_poll(slot, visit, level, room, now);
    pal_bubble_visual_poll(slot, visit, level, room, now);
    if (!pal_enemy_physics_enabled()) pal_enemy_pose_poll(visit, level, room, now);
    pal_team_poll(linked_visit, level, room, now);
}

void __wrap_hle_HUB_UpdateStates(void)
{
    const int role = session_slot();
    if (role == GUEST && host_paused) HLE_RETURN(0);
    uint32_t flags = 0, locked = 0;
    uint32_t state = HLE_MEM32(HOUSE_STATE);
    const bool in_house = HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE && level_ready();
    const uint32_t table = HLE_MEM32(GAME_STATE_TABLE);
    const bool guard_ending_save = role == GUEST && in_house && table &&
        state == HOUSE_ENDING_SAVE && HLE_MEM32(table + GAME_STATE_PENDING) != SAVE_MENU_ROW;
    uint32_t saved_in_tick = 0;
    if (guard_ending_save) {
        /* Force sub_00152860(table, 7) inside HUB_UpdateStates to defer into pending, then cancel it. */
        saved_in_tick = HLE_MEM32(table);
        HLE_MEM32(table) = 1;
    }
    if (role == GUEST && in_house &&
        state >= HOUSE_WAITING && state <= HOUSE_CONFIRM) {
        const PortalRequest request = pending_portal();
        if (request.sequence && current_node() == request.node) {
            /* Authorize only this portal during the guest's stock tick, not in the save. */
            flags = request.descriptor + PORTAL_FLAGS;
            locked = HLE_MEM32(flags) & PORTAL_LOCK_FLAGS;
            HLE_MEM32(flags) &= ~PORTAL_LOCK_FLAGS;
        }
    }
    __real_hle_HUB_UpdateStates();
    if (guard_ending_save) {
        HLE_MEM32(table) = saved_in_tick;
        if (HLE_MEM32(table + GAME_STATE_PENDING) == SAVE_MENU_ROW) {
            HLE_MEM32(table + GAME_STATE_PENDING) = GAME_STATE_NONE;
            fprintf(stderr, "coop finish: guest skipped post-ending save\n");
        }
    }
    if (flags) HLE_MEM32(flags) = (HLE_MEM32(flags) & ~PORTAL_LOCK_FLAGS) | locked;
    if (role == HOST && in_house && state == HOUSE_CONFIRM && HLE_MEM32(HOUSE_STATE) == HOUSE_ENTERING &&
        published_level == PAL_HOUSE) {
        /* Authorize the animation on the Yes edge; the location still describes the House. */
        confirmed_portal_visit = sent + 1;
        publish_house(true);
    }
    if (role == HOST && in_house && HLE_MEM32(EXIT_STATE) == HOUSE_PORTAL_EXIT) {
        /* Stock committed the door. Start the guest's load alongside the host's. */
        const uint32_t level = HLE_MEM32(REQUESTED_LEVEL);
        if (level >= 3 && level <= PAL_LEVEL_MAX) publish_location(level, 0);
    }
}

static bool edge_blocked(unsigned node, unsigned edge)
{
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t block = HOUSE_BLOCKS + i * HOUSE_BLOCK_SIZE;
        if (HLE_MEM32(block) == node && HLE_MEM32(block + 4) == edge && HLE_MEM32(block + 8)) return true;
    }
    return false;
}

static PalHouseDirection route_direction(unsigned current, unsigned target)
{
    if (current >= PAL_HOUSE_NODE_COUNT || current == target) return PAL_HOUSE_NO_DIRECTION;
    uint32_t starts = HLE_MEM32(PATH_STARTS), header = HLE_MEM32(PATH_HEADER);
    if (!starts || !header) return PAL_HOUSE_NO_DIRECTION;
    uint32_t count = HLE_MEM32(header + 0x10);
    if (count > 256) return PAL_HOUSE_NO_DIRECTION;

    PalHouseNode nodes[PAL_HOUSE_NODE_COUNT] = {0};
    uint16_t path_by_start[256];
    memset(path_by_start, 0xff, sizeof(path_by_start));
    for (unsigned i = 0; i < count; ++i) {
        uint32_t start = starts + i * PATH_START_SIZE;
        const uint8_t *entry = HLE_PTR(start);
        path_by_start[entry[0xf]] = (uint16_t)(entry[0] | (entry[1] << 8));
    }

    /* Each stock House path has two starts. The opposite start's node is the destination. */
    struct Endpoint { unsigned node, edge, start, path; } endpoints[PAL_HOUSE_NODE_COUNT * PAL_HOUSE_EDGE_COUNT];
    unsigned endpoint_count = 0;
    for (unsigned i = 0; i < PAL_HOUSE_NODE_COUNT; ++i) {
        uint32_t node = HOUSE_NODES + i * HOUSE_NODE_SIZE;
        unsigned id = HLE_MEM32(node), edges = HLE_MEM32(node + 0x1c);
        if (id >= PAL_HOUSE_NODE_COUNT || edges > PAL_HOUSE_EDGE_COUNT) continue;
        for (unsigned j = 0; j < edges; ++j) {
            uint32_t link = node + 4 + 8 * j;
            unsigned start = HLE_MEM32(link), direction = HLE_MEM32(link + 4);
            if (start >= 256 || path_by_start[start] == UINT16_MAX || direction > PAL_HOUSE_DOWN) continue;
            unsigned edge = nodes[id].edge_count;
            if (edge >= PAL_HOUSE_EDGE_COUNT) continue;
            nodes[id].edge_count++;
            nodes[id].edges[edge] = (PalHouseEdge){PAL_HOUSE_NODE_COUNT, direction, edge_blocked(id, j)};
            endpoints[endpoint_count++] = (struct Endpoint){id, edge, start, path_by_start[start]};
        }
    }
    for (unsigned i = 0; i < endpoint_count; ++i) {
        struct Endpoint a = endpoints[i];
        for (unsigned j = i + 1; j < endpoint_count; ++j) {
            struct Endpoint b = endpoints[j];
            if (a.path != b.path || a.start == b.start || a.node == b.node) continue;
            nodes[a.node].edges[a.edge].destination = b.node;
            nodes[b.node].edges[b.edge].destination = a.node;
            break;
        }
    }
    return pal_house_next_direction(nodes, current, target);
}

void __wrap_sub_0011EE30(void)
{
    if (guest_overlay) {
        const uint32_t x = HLE_ARG(2), y = HLE_ARG(3);
        __real_sub_0011EE30();
        if (x) HLE_MEM32(x) = 0;
        if (y) HLE_MEM32(y) = 0;
        return;
    }
    uint32_t pc = HLE_MEM32(g_esp);
    bool waiting = pc == WAITING_STICK, walking = pc == WALKING_STICK;
    const int role = session_slot();
    const bool qa_host_portal = role == HOST && qa_route_level >= 3;
    if ((!waiting && !walking) || HLE_ARG(0) || HLE_ARG(1) || HLE_MEM32(CURRENT_LEVEL) != PAL_HOUSE ||
        (role != GUEST && !qa_host_portal)) {
        __real_sub_0011EE30();
        return;
    }
    const PortalRequest request = qa_host_portal ? (PortalRequest){0} : pending_portal();
    routing_direction = PAL_HOUSE_NO_DIRECTION;
    uint32_t x = HLE_ARG(2), y = HLE_ARG(3);
    __real_sub_0011EE30();

    /* A guest follows via stock House paths, never via local input or a position write. */
    HLE_MEM32(x) = HLE_MEM32(y) = 0;
    if (qa_host_portal) return;
    if (!waiting || HLE_MEM32(HOUSE_STATE) != HOUSE_WAITING) return;
    if (request.sequence || house_follow_node)
        routing_direction = route_direction(current_node(), request.sequence ? request.node : house_follow_node - 1);
    if (routing_direction != PAL_HOUSE_NO_DIRECTION && request.sequence && reported_route != request.sequence) {
        reported_route = request.sequence;
        fprintf(stderr, "CITH Co-op: guest following House route to portal\n");
    }
}

static bool house_route_button(uint32_t pc, unsigned button, int *pressed)
{
    static const uint32_t waiting[] = {CITH_VA_00153CE2, CITH_VA_00153D14, CITH_VA_00153D43, CITH_VA_00153D72};
    static const uint32_t walking[] = {CITH_VA_00154C16, CITH_VA_00154C48, CITH_VA_00154C77, CITH_VA_00154CA6};
    static const unsigned masks[] = {0x400, 0x800, 0x100, 0x200};
    for (unsigned i = 0; i < sizeof(masks) / sizeof(*masks); ++i) {
        if (masks[i] != button || (pc != waiting[i] && pc != walking[i])) continue;
        const PalHouseDirection direction = qa_route_level ? qa_route_direction : routing_direction;
        *pressed = pc == waiting[i] && direction == (PalHouseDirection)i ? 2 : 0;
        return true;
    }
    return false;
}

void __wrap_hle_CITH_InputButtonQuery(void)
{
    if (guest_overlay) HLE_RETURN(0);
    pal_session_poll_attachment();
    /* These are guest return PCs, not native executable addresses. */
    uint32_t pc = HLE_MEM32(g_esp);
    if ((pc == FISH_SHOW_PAGE || pc == FISH_NEXT_PAGE || pc == FISH_CONTINUE) &&
        HLE_ARG(0) == 0 && HLE_ARG(1) == 1 && HLE_ARG(2) == 2 &&
        pal_boss_confirm_dialogue()) HLE_RETURN(2);
    /* Includes stock skip/previous controls, but only for the guest's hidden boss pages. */
    if (pc >= CITH_VA_0007A69A && pc <= FISH_CONTINUE && HLE_ARG(0) == 0 && HLE_ARG(2) == 2 &&
        pal_dialogue_synced() && pal_boss_local_dialogue()) HLE_RETURN(0);
    /* House Fish dialogue is host-authoritative: suppress guest advance/skip while the
     * host's dialogue is active, and auto-close the guest's hidden local pages once the
     * host finishes the dialogue or enters a level. */
    if (session_slot() == GUEST && HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE && level_ready() &&
        hle_var_CITH_DialogueState && HLE_MEM32(hle_var_CITH_DialogueState) == DIALOGUE_VISIBLE &&
        cith_house_fish_dialogue()) {
        if ((pc == FISH_SHOW_PAGE || pc == FISH_NEXT_PAGE || pc == FISH_CONTINUE) &&
            HLE_ARG(0) == 0 && HLE_ARG(1) == 1 && HLE_ARG(2) == 2 &&
            ((pal_dialogue_synced() && !pal_dialogue_host_active()) || pending_portal().sequence))
            HLE_RETURN(2);
        if (pc >= CITH_VA_0007A69A && pc <= FISH_CONTINUE && HLE_ARG(0) == 0 && HLE_ARG(2) == 2 &&
            pal_dialogue_host_active())
            HLE_RETURN(0);
    }
    int pressed;
    const int role = session_slot();
    const bool qa_host_portal = role == HOST && qa_route_level >= 3 && HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE;
    if ((role == GUEST || qa_host_portal) && HLE_ARG(0) == 0 && HLE_ARG(2) == 6 &&
        HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE &&
        house_route_button(pc, HLE_ARG(1), &pressed)) HLE_RETURN(pressed);
    bool open = pc == PORTAL_OPEN, yes = pc == PORTAL_YES, no = pc == PORTAL_NO;
    if ((open || yes || no) && HLE_ARG(0) == 0 && HLE_ARG(2) == 2 &&
        HLE_ARG(1) == (no ? 2 : 1) && HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE) {
        if (role) reported_clock = false;
        if (qa_host_portal && current_node() == qa_route_node && !no &&
            ((open && HLE_MEM32(HOUSE_STATE) == HOUSE_WAITING) ||
             (yes && HLE_MEM32(HOUSE_STATE) == HOUSE_CONFIRM))) HLE_RETURN(2);
        if (role == GUEST) {
            const PortalRequest request = pending_portal();
            unsigned seq = current_node() == request.node ? request.sequence : 0;
            if (no && seq) HLE_RETURN(0);
            if (!no) {
                if (!seq) {
                    __real_hle_CITH_InputButtonQuery();
                    if ((g_eax & 0xffu) && !reported_block) {
                        reported_block = true;
                        fprintf(stderr, "CITH Co-op: blocked local guest portal input\n");
                    }
                    HLE_RETURN(0);
                }
                if (yes) {
                    if (!consumed && host_started_in_level && request.room)
                        pal_latejoin_arm(request.entered_level, request.room);
                    consumed = seq;
                    if (request.entered_level == PAL_CLOCK)
                        fprintf(stderr, "CITH Co-op: guest accepted Clock sequence %u\n", seq);
                    else
                        fprintf(stderr, "CITH Co-op: guest accepted PAL level %u sequence %u\n",
                                request.entered_level, seq);
                }
                HLE_RETURN(2);
            }
        }
    }
    __real_hle_CITH_InputButtonQuery();
    pressed = g_eax & 0xffu;
    if (pal_bonus_stock_button(pc, &pressed)) HLE_RETURN(pressed);
    pal_bonus_button_result(pc, pressed != 0);
}

void __wrap_sub_00046070(void)
{
    if (HLE_MEM32(g_esp) == CITH_VA_000D9EA5 &&
        (pal_pause_cat_frozen() || pal_bonus_spectating() ||
         pal_team_hold_cat(HLE_MEM32(CURRENT_LEVEL), HLE_MEM32(CURRENT_ROOM))))
        g_esp += 4;
    else __real_sub_00046070();
    /* Observe only the normal player step after collision, not the loader or portal request. */
    int role = session_slot();
    if (!role) return;
    if (!level_ready()) {
        pal_bonus_tick(role, false, milliseconds());
        pal_goo_poll(role, 0, 0, 0, 0);
        pal_bubble_visual_poll(role, 0, 0, 0, 0);
        return;
    }
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    pal_player_ready(level, room);
    const uint64_t now = milliseconds();
    if (level >= 3 && level <= PAL_LEVEL_MAX && room < PAL_ROOM_COUNT) {
        if (role == HOST) publish_location(level, room);
        if (playable_last_level != level || playable_last_room != room) {
            playable_last_level = level;
            playable_last_room = room;
            fprintf(stderr, "CITH Co-op: playable PAL level %u room %u\n", level, room);
        }
    }
    poll_shared_world(level, now);
    pal_bonus_tick(role, true, now);
    if (level != PAL_CLOCK || room != 0) return;
    if (!reported_clock) {
        reported_clock = true;
        fprintf(stderr, "CITH Co-op: playable Clock room 0\n");
    }
}

static uint64_t milliseconds(void)
{
    return pal_monotonic_ms();
}

static bool valid_matrix(const Matrix matrix)
{
    for (unsigned i = 0; i < 16; ++i)
        if (!(matrix[i] > -1e8f && matrix[i] < 1e8f)) return false;
    return true;
}

static bool valid_house_frame(const HouseFrame *sample)
{
    return sample->magic == HUB_XBOX && sample->visible == 1 &&
           valid_matrix(sample->cat) && valid_matrix(sample->view) && valid_matrix(sample->world);
}

static void publish_house(bool immediate)
{
    uint64_t now = milliseconds();
    if (!immediate && now < next_publish) return;
    next_publish = now + 50;
    HouseFrame sample = {.magic = HUB_XBOX, .visible = 1, .portal_visit = confirmed_portal_visit};
    unsigned node = current_node();
    if (HLE_MEM32(HOUSE_STATE) == HOUSE_WALKING && (int32_t)HLE_MEM32(HOUSE_WALK_DIRECTION) >= 0) {
        const unsigned destination = node_id(HLE_MEM32(NEXT_HOUSE_NODE));
        if (destination < PAL_HOUSE_NODE_COUNT) node = destination;
    }
    if (node < PAL_HOUSE_NODE_COUNT) sample.follow_node = node + 1;
    memcpy(sample.cat, HLE_PTR(CAT_ROOT), sizeof(Matrix));
    memcpy(sample.view, HLE_PTR(CAMERA_VIEW), sizeof(Matrix));
    memcpy(sample.world, HLE_PTR(CAMERA_WORLD), sizeof(Matrix));
    if (!valid_house_frame(&sample)) return;
    PalFile *file = pal_fopen(house_pose_tmp, "wb");
    if (!file) return;
    bool written = pal_fwrite(&sample, sizeof(sample), 1, file) == 1;
    if (pal_fclose(file) != 0 || !written || !pal_replace_file(house_pose_tmp, house_pose)) return;
    if (!reported_house) {
        reported_house = true;
        fprintf(stderr, "CITH Co-op: published House Cat and camera\n");
    }
}

static bool receive_house(HouseFrame *sample)
{
    if (!pal_file_exists(peer_connected)) return false;
    PalFile *file = pal_fopen(house_pose, "rb");
    if (!file) return false;
    bool read = pal_fread(sample, sizeof(*sample), 1, file) == 1;
    pal_fclose(file);
    return read && valid_house_frame(sample);
}

void __wrap_sub_000CFA80(void)
{
    spectator_targets = 0;
    if (HLE_MEM32(CURRENT_LEVEL) == 0)
        HLE_MEM32(PLAY_MODE + 4u) = 0u;
    pal_session_poll_attachment();
    const unsigned role = session_slot();
    if (role) pal_bonus_tick(role, level_ready(), milliseconds());
    uint32_t state = HLE_MEM32(HOUSE_STATE);
    const bool in_house_ready = role && HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE && level_ready();
    house_draw = in_house_ready && state >= HOUSE_WAITING && state <= HOUSE_CONFIRM;
    house_peer_frame = house_draw && role == GUEST && receive_house(&house_frame);
    house_follow_node = house_peer_frame && house_frame.follow_node <= PAL_HOUSE_NODE_COUNT ?
                        house_frame.follow_node : 0;
    if (house_follow_node && !reported_house_follow)
        fprintf(stderr, "CITH Co-op: following native House route\n");
    reported_house_follow = house_follow_node != 0;
    if (in_house_ready && slot == HOST) {
        if (state >= HOUSE_WAITING && start_path[0])
            pal_unlink_file(start_path);
        static uint64_t next_campaign;
        const uint64_t now = milliseconds();
        if (house_draw && (!now || now >= next_campaign || published_level != PAL_HOUSE)) {
            /* Keep this settled baseline separate from the live pickup and bonus journals. */
            pal_campaign_publish();
            next_campaign = now + 250;
        }
        publish_location(PAL_HOUSE, 0);
    }
    if (house_draw) {
        poll_shared_world(PAL_HOUSE, milliseconds());
    } else if (role && HLE_MEM32(CURRENT_LEVEL) == PAL_HOUSE && level_ready()) {
        /* Sync team lives even during the House intro cutscene / Fish dialogue (#121). */
        pal_magic_sync_poll(milliseconds());
    }
    __real_sub_000CFA80();
    pal_object_qa_camera_end();
    if (mirrored_camera || spectator_camera) {
        memcpy(HLE_PTR(CAMERA_VIEW), guest_view, sizeof(Matrix));
        memcpy(HLE_PTR(CAMERA_WORLD), guest_world, sizeof(Matrix));
        mirrored_camera = spectator_camera = false;
    }
    house_draw = false;
    house_peer_frame = false;
}

unsigned pal_bonus_spectator_target(unsigned *targets)
{
    if (targets) *targets = spectator_targets;
    return spectator_targets ? spectated_seat : 0;
}

static int spectator_move(void)
{
    XBOX_GAMEPAD pad;
    const unsigned port = hle_var_CITH_ActivePad ? *(const uint8_t *)HLE_PTR(hle_var_CITH_ActivePad) : 0;
    if (!recomp_bindings_sample(port, &pad)) return 0;
    const bool left = pad.sThumbLX < -16384 || (pad.wButtons & XBOX_GAMEPAD_DPAD_LEFT);
    const bool right = pad.sThumbLX > 16384 || (pad.wButtons & XBOX_GAMEPAD_DPAD_RIGHT);
    return (int)right - (int)left;
}

static unsigned next_spectator_seat(unsigned targets, unsigned seat, int direction)
{
    for (unsigned i = 0; i < PAL_PLAYER_SEATS; ++i) {
        if (direction < 0) seat = seat <= 1 ? PAL_PLAYER_SEATS : seat - 1;
        else seat = seat == PAL_PLAYER_SEATS ? 1 : seat + 1;
        if (targets & (1u << (seat - 1))) return seat;
    }
    return 0;
}

static void follow_bonus_survivor(void)
{
    const unsigned survivors = pal_bonus_survivors();
    if (!survivors) {
        spectated_seat = 0;
        spectator_direction = 0;
        return;
    }
    const uint32_t level = HLE_MEM32(CURRENT_LEVEL), room = HLE_MEM32(CURRENT_ROOM);
    float positions[PAL_PLAYER_SEATS + 1][3];
    unsigned visible = 0;
    for (unsigned seat = 1; seat <= PAL_PLAYER_SEATS; ++seat) {
        const unsigned bit = 1u << (seat - 1);
        if ((survivors & bit) && pal_player_stock_render_seat_position(level, room, seat, positions[seat]))
            visible |= bit;
    }
    const int move = spectator_move();
    const bool change = move && move != spectator_direction && !pal_pause_menu_open();
    spectator_direction = move;
    if (!visible) return;
    if (!spectated_seat || !(visible & (1u << (spectated_seat - 1))))
        spectated_seat = next_spectator_seat(visible, spectated_seat, 1);
    else if (change)
        spectated_seat = next_spectator_seat(visible, spectated_seat, move);

    float *view = HLE_PTR(CAMERA_VIEW), *world = HLE_PTR(CAMERA_WORLD);
    Matrix peer_world;
    if (pal_player_remote_camera(spectated_seat, peer_world)) {
        memcpy(guest_view, view, sizeof(Matrix));
        memcpy(guest_world, world, sizeof(Matrix));
        memcpy(world, peer_world, sizeof(Matrix));
        pal_camera_view(view, world);
        spectator_camera = true;
        spectator_targets = visible;
        return;
    }
    /* Older peers only send the Cat transform. Keep the positional fallback. */
    const float *target = positions[spectated_seat];

    const float *cat = HLE_PTR(CAT_ROOT + 12 * sizeof(float));
    float offset[3];
    for (unsigned i = 0; i < 3; ++i) {
        offset[i] = target[i] - cat[i];
        if (!isfinite(offset[i])) return;
    }
    memcpy(guest_view, view, sizeof(Matrix));
    memcpy(guest_world, world, sizeof(Matrix));
    /* Translate the stock draw camera without moving the Cat or changing its rail state. */
    for (unsigned i = 0; i < 3; ++i) {
        world[12 + i] += offset[i];
        view[12 + i] -= offset[0] * view[i] + offset[1] * view[4 + i] + offset[2] * view[8 + i];
    }
    spectator_camera = true;
    spectator_targets = visible;
}

void __wrap_sub_00076860(void)
{
    uint32_t pc = HLE_MEM32(g_esp);
    __real_sub_00076860();
    if (pc != FRAME_CAMERA_RETURN) return;
    if (!house_draw) {
        follow_bonus_survivor();
        if (!spectator_camera) pal_object_qa_camera_begin();
        return;
    }
    if (slot == HOST) {
        publish_house(false);
    } else if (house_peer_frame && !house_follow_node) {
        /* Legacy hosts send only a pose, without a stock path destination. */
        memcpy(guest_view, HLE_PTR(CAMERA_VIEW), sizeof(Matrix));
        memcpy(guest_world, HLE_PTR(CAMERA_WORLD), sizeof(Matrix));
        memcpy(HLE_PTR(CAMERA_VIEW), house_frame.view, sizeof(Matrix));
        memcpy(HLE_PTR(CAMERA_WORLD), house_frame.world, sizeof(Matrix));
        mirrored_camera = true;
    }
}

bool pal_house_draws_host(void)
{
    return house_peer_frame;
}

bool pal_house_draw_cat_begin(float saved[16])
{
    if (!mirrored_camera) return false;
    memcpy(saved, HLE_PTR(CAT_ROOT), sizeof(Matrix));
    memcpy(HLE_PTR(CAT_ROOT), house_frame.cat, sizeof(Matrix));
    return true;
}

void pal_house_draw_cat_end(const float saved[16])
{
    memcpy(HLE_PTR(CAT_ROOT), saved, sizeof(Matrix));
    uint64_t now = milliseconds();
    if (now >= next_report) {
        next_report = now + 250;
        fprintf(stderr, "CITH Co-op: drew House mirror cat=%.2f,%.2f,%.2f camera=%.2f,%.2f,%.2f\n",
                house_frame.cat[12], house_frame.cat[13], house_frame.cat[14],
                house_frame.world[12], house_frame.world[13], house_frame.world[14]);
    }
}

void __wrap_sub_00042BA0(void)
{
    Matrix local_cat;
    bool mirror = pal_house_draw_cat_begin(local_cat);
    __real_sub_00042BA0();
    if (mirror) pal_house_draw_cat_end(local_cat);
}

void __wrap_sub_00157320(void)
{
    if (!house_peer_frame) {
        __real_sub_00157320();
        return;
    }
    /* A settled guest has the localised caption for the same door, but no action prompts. */
    const uint32_t caption = HLE_MEM32(HOUSE_PORTAL_CAPTION);
    const uint32_t visible = HLE_MEM32(HOUSE_PORTAL_CAPTION_VISIBLE);
    const bool shared_door = house_follow_node && current_node() + 1 == house_follow_node &&
                             HLE_MEM32(HOUSE_STATE) == HOUSE_WAITING;
    if (!shared_door) HLE_MEM32(HOUSE_PORTAL_CAPTION) = 0;
    HLE_MEM32(HOUSE_PORTAL_CAPTION_VISIBLE) = 0;
    __real_sub_00157320();
    HLE_MEM32(HOUSE_PORTAL_CAPTION) = caption;
    HLE_MEM32(HOUSE_PORTAL_CAPTION_VISIBLE) = visible;
}
