#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-finish.h"
#include "pal-bonus-sync.h"
#include "pal-env.h"
#include "pal-seat-inbox.h"
#include "pal-team.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#endif
#include "pal-platform.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    HOST = 1, GUEST = 2,
    CUTSCENE = PAL_FINISH_CUTSCENE, DOOR = PAL_FINISH_DOOR, RETREAT = PAL_FINISH_RETREAT,
    CUTSCENE_RETURN = 4, DOOR_RETURN = 1,
    HOUSE = 1, STORY_LEVEL_COUNT = 14,
#ifndef CITH_TARGET_PS2
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90, PLAY_MODE = CITH_VA_00262BD8,
    ATTRACT_MODE = 3, RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    EXIT_STATE = CITH_VA_002A0070, EXIT_TO_TITLE = CITH_VA_00262F1C, POST_GAMEPLAY_RETURN = CITH_VA_000D9F9D,
    FINISHED_LEVEL = CITH_VA_002CE576,
    PAUSE_TABLE = CITH_VA_0029A8AC, RETURN_CONFIRM_OFFSET = 0x68,
    STORY = CITH_VA_002CE27C, STORY_LEVELS = CITH_VA_00223224,
    AUTO_SAVE_CHECK_RETURN = CITH_VA_000A2314, OPEN_AUTO_SAVE_OFFSET = 0x22C,
#endif
};

typedef struct {
    char tag[4];
    uint32_t visit;
    uint16_t level;
    uint8_t room, route, story_after;
} FinishWire;

enum { FINISH_BASE_SIZE = offsetof(FinishWire, story_after) };
_Static_assert(FINISH_BASE_SIZE == 12, "PAL finish wire layout");

static int role = -1;
static bool trace, dirty, visit_ready, applied, auto_save_skipped;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];
static uint32_t active_visit, active_level;
static uint8_t quinn_story_after;
static uint64_t next_poll;
static FinishWire request, committed;

#ifndef CITH_TARGET_PS2
void __real_sub_00147AB0(void);
void __real_sub_00058F30(void);
void __real_sub_0009D210(void);
void __real_sub_00048380(void);
HLE_ORIGINAL(CITH_QuinnAdvanceStory);
HLE_ORIGINAL(CITH_CommitLevelExit);
#ifdef CITH_UPSTREAM_PAUSE_CONFIRM
void __real_hle_CITH_PauseQuitConfirm(void);
#else
HLE_ORIGINAL(CITH_PauseQuitConfirm);
#endif
#endif

static bool path(char result[PATH_MAX], const char *dir, const char *name)
{
    int n = snprintf(result, PATH_MAX, "%s/%s", dir, name);
    return n > 0 && n < PATH_MAX;
}

static bool enabled(void)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        role = -1;
    }
    if (role < 0) {
        const char *dir = getenv("CITH_SESSION_DIR"), *slot = getenv("CITH_SESSION_SLOT");
        if (!slot || !dir || !*dir) return false;
        const char *verbose = PAL_ENV(FINISH_TRACE);
        role = 0;
        trace = verbose && strcmp(verbose, "1") == 0;
        if (strcmp(slot, "1") == 0 || strcmp(slot, "2") == 0) {
            bool host = *slot == '1';
            if (path(incoming, dir, host ? "xbox.finish.guest" : "xbox.finish.host") &&
                path(outgoing, dir, host ? "xbox.finish.host" : "xbox.finish.guest") &&
                path(temporary, dir, host ? "xbox.finish.host.tmp" : "xbox.finish.guest.tmp"))
                role = host ? HOST : GUEST;
        }
    }
    return role != 0;
}

static bool ordinary_level(uint32_t level)
{
    return level >= 3 && level <= 30 && level % 3 == 0;
}

static bool retreat_level(uint32_t level)
{
    return level >= 3 && level <= 46 && !pal_is_bonus_level(level);
}

static bool live_visit(void)
{
#ifndef CITH_TARGET_PS2
    return visit_ready && pal_team_level_scope(HLE_MEM32(CURRENT_LEVEL)) == active_level &&
           HLE_MEM32(CURRENT_ROOM) < 8 &&
           HLE_MEM32(PLAY_MODE) != ATTRACT_MODE && !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING);
#else
    return visit_ready && pal_finish_stock_live(active_level);
#endif
}

static void report(const char *event, FinishWire wire)
{
    if (trace)
        fprintf(stderr, "coop finish: %s level=%u room=%u visit=%u route=%s story=%u\n",
                event, (unsigned)wire.level, (unsigned)wire.room, wire.visit,
                wire.route == RETREAT ? "retreat" : wire.route == DOOR ? "door" : "cutscene",
                (unsigned)wire.story_after);
}

static void publish(void)
{
    if (!dirty) return;
    const FinishWire *wire = role == HOST ? &committed : &request;
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const size_t size = FINISH_BASE_SIZE + (wire->story_after != 0);
    bool written = pal_fwrite(wire, size, 1, file) == 1;
    if (pal_fclose(file) == 0 && written && pal_replace_file(temporary, outgoing)) dirty = false;
}

static void commit(FinishWire wire, const char *origin)
{
    if (committed.visit) return;
    memcpy(wire.tag, "XFNH", sizeof(wire.tag));
    committed = wire;
    dirty = true;
    report(origin, committed);
}

static bool story_advance_matches(unsigned before, unsigned after, unsigned level)
{
#ifdef CITH_TARGET_PS2
    const uint32_t story_level = before < STORY_LEVEL_COUNT ? pal_finish_stock_story_level(before) : 0;
#else
    const uint32_t story_level = before < STORY_LEVEL_COUNT ? HLE_MEM32(STORY_LEVELS + before * 4) : 0;
#endif
    return after == before + 1 && after < STORY_LEVEL_COUNT && story_level == level;
}

#ifndef CITH_TARGET_PS2
static void observe_finish(void (*original)(void), uint8_t route, unsigned exit_state)
{
    const bool observe = enabled() && ordinary_level(active_level) && live_visit() && !HLE_MEM32(EXIT_STATE);
    original();
    /* A pause exit can also write state 1, but never through the authored door callback. */
    if (!observe || HLE_MEM32(EXIT_STATE) != exit_state) return;
    applied = true;

    FinishWire wire = {.visit = active_visit, .level = (uint16_t)active_level,
                       .room = HLE_MEM32(CURRENT_ROOM), .route = route,
                       .story_after = quinn_story_after};
    if (role == HOST) {
        commit(wire, "host committed local");
    } else if (!request.visit && !committed.visit) {
        memcpy(wire.tag, "XFNG", sizeof(wire.tag));
        request = wire;
        dirty = true;
        report("guest requested", request);
    }
    publish();
}



HLE_EXPORT(CITH_QuinnAdvanceStory)
{
    const bool coop = enabled();
    const unsigned raw_level = HLE_MEM32(CURRENT_LEVEL);
    /* Quinn checks Cat proximity separately from the exit door. Block before the scene starts. */
    if (coop && ordinary_level(pal_team_level_scope(raw_level)) &&
        pal_team_hold_cat(raw_level, HLE_MEM32(CURRENT_ROOM))) return;
    const bool observe = coop && ordinary_level(active_level) && live_visit();
    const unsigned before = observe ? *(const uint16_t *)HLE_PTR(STORY) : 0;
    HLE_CALL_ORIGINAL(CITH_QuinnAdvanceStory);
    if (!observe) return;
    const unsigned after = *(const uint16_t *)HLE_PTR(STORY);
    if (story_advance_matches(before, after, active_level))
        quinn_story_after = (uint8_t)after;
}

void __wrap_sub_00147AB0(void)
{
    observe_finish(__real_sub_00147AB0, CUTSCENE, CUTSCENE_RETURN);
}

void __wrap_sub_00058F30(void)
{
    observe_finish(__real_sub_00058F30, DOOR, DOOR_RETURN);
}

#ifdef CITH_UPSTREAM_PAUSE_CONFIRM
void __wrap_hle_CITH_PauseQuitConfirm(void)
#else
HLE_EXPORT(CITH_PauseQuitConfirm)
#endif
{
    const uint32_t pause = HLE_MEM32(PAUSE_TABLE);
    /* Exit Game uses the same callback on a separate confirmation page. */
    const bool observe = pause && HLE_ARG(0) == pause + RETURN_CONFIRM_OFFSET &&
        enabled() && role == HOST && live_visit() && !HLE_MEM32(EXIT_STATE);
#ifdef CITH_UPSTREAM_PAUSE_CONFIRM
    __real_hle_CITH_PauseQuitConfirm();
#else
    HLE_CALL_ORIGINAL(CITH_PauseQuitConfirm);
#endif
    if (!observe || HLE_MEM32(EXIT_STATE) != DOOR_RETURN) return;
    applied = true;
    commit((FinishWire){.visit = active_visit, .level = (uint16_t)active_level,
                        .room = HLE_MEM32(CURRENT_ROOM), .route = RETREAT}, "host confirmed return");
    publish();
}
#endif

static void receive_from(unsigned seat)
{
    PalFile *file = pal_guest_inbox_open(incoming, seat, NULL);
    if (!file) return;
    FinishWire wire = {0};
    bool read = pal_fread(&wire, FINISH_BASE_SIZE, 1, file) == 1;
    int story = pal_fgetc(file);
    if (story != EOF) {
        wire.story_after = (uint8_t)story;
        read = read && pal_fgetc(file) == EOF;
    }
    pal_fclose(file);
    const bool route_valid = wire.route == RETREAT ? role == GUEST && story == EOF :
        wire.route <= DOOR && ordinary_level(active_level);
    if (!read || !route_valid || memcmp(wire.tag, role == HOST ? "XFNG" : "XFNH", sizeof(wire.tag)) ||
        wire.visit != active_visit || wire.level != active_level || wire.room >= 8)
        return;
    if (role == HOST) commit(wire, "host committed guest");
    else {
        committed = wire;
        report("guest received host", committed);
    }
}

void pal_finish_poll(uint32_t visit, uint32_t raw_level, uint64_t now_ms)
{
    if (!enabled()) return;
    /* Finish receipts name the campaign level, not the current room archive. */
    const uint32_t level = pal_team_level_scope(raw_level);
    /* A slow peer can still be here after the host advertises House. */
    visit_ready = retreat_level(level) && (visit || (visit_ready && level == active_level));
    if (visit_ready) {
        if (visit && (visit != active_visit || level != active_level)) {
            if (active_visit) pal_unlink_file(outgoing);
            active_visit = visit;
            active_level = level;
            request = committed = (FinishWire){0};
            quinn_story_after = 0;
            dirty = applied = auto_save_skipped = false;
            next_poll = 0;
        }
        if (now_ms >= next_poll && (role == GUEST || ordinary_level(level))) {
            const unsigned first = pal_guest_inbox_first(role == HOST);
            for (unsigned seat = first; !committed.visit && seat <= pal_guest_inbox_last(first); ++seat)
                receive_from(seat);
            next_poll = now_ms + 50;
        }
    }
    /* Keep the request/receipt available across the stock fade and House load. */
    publish();
}

#ifndef CITH_TARGET_PS2
void __wrap_sub_0009D210(void)
{
    if (HLE_MEM32(g_esp) == POST_GAMEPLAY_RETURN && enabled() && live_visit() &&
        committed.visit && !applied && !(role == HOST && dirty) && !HLE_MEM32(EXIT_STATE)) {
        if (committed.route != CUTSCENE) {
            HLE_MEM32(EXIT_TO_TITLE) = 0;
            HLE_MEM32(EXIT_STATE) = DOOR_RETURN;
        } else {
            HLE_MEM32(EXIT_STATE) = CUTSCENE_RETURN;
        }
        applied = true;
        report("applied shared return", committed);
    }
    __real_sub_0009D210();
}

HLE_EXPORT(CITH_CommitLevelExit)
{
    /* A local Quinn can still run during the exit fade. Merge only once it is over. */
    if (applied && committed.story_after &&
        pal_team_level_scope(HLE_MEM32(CURRENT_LEVEL)) == committed.level &&
        HLE_MEM32(EXIT_STATE) == (committed.route == DOOR ? DOOR_RETURN : CUTSCENE_RETURN)) {
        uint16_t *story = (uint16_t *)HLE_PTR(STORY);
        if (story_advance_matches(*story, committed.story_after, committed.level))
            *story = committed.story_after; /* Keep the previous chapter for the House animation. */
    }
    HLE_CALL_ORIGINAL(CITH_CommitLevelExit);
}

void __wrap_sub_00048380(void)
{
    if (HLE_MEM32(g_esp) == AUTO_SAVE_CHECK_RETURN && enabled() && role == GUEST &&
        HLE_MEM32(CURRENT_LEVEL) == HOUSE && HLE_MEM32(EXIT_STATE) == DOOR_RETURN) {
        const bool shared_return = applied && !auto_save_skipped && (committed.visit || request.visit) &&
            pal_team_level_scope(*(const uint16_t *)HLE_PTR(FINISHED_LEVEL)) == active_level;
        if (shared_return || PAL_ENV(LOBBY_DIR)) {
            /* The live title keeps its local storage mounted, including after a join. */
            HLE_MEM32(g_ebp - OPEN_AUTO_SAVE_OFFSET) = 0;
            if (shared_return) {
                auto_save_skipped = true;
                report("guest skipped autosave", committed.visit ? committed : request);
            }
        }
    }
    __real_sub_00048380();
}
#else
void pal_finish_record_quinn_story(uint16_t before, uint16_t after, uint32_t level)
{
    if (!enabled() || !ordinary_level(active_level) || !live_visit()) return;
    if (pal_team_level_scope(level) == active_level && story_advance_matches(before, after, active_level))
        quinn_story_after = (uint8_t)after;
}

void pal_finish_record_local(uint32_t room, uint8_t route)
{
    if (!enabled() || !visit_ready || !active_visit || room >= 8) return;
    if (route == RETREAT && role != HOST) return;
    if (route != RETREAT && !ordinary_level(active_level)) return;
    if (applied || !live_visit()) return;
    applied = true;
    FinishWire wire = {.visit = active_visit, .level = (uint16_t)active_level,
                       .room = (uint8_t)room, .route = route,
                       .story_after = route == RETREAT ? 0u : quinn_story_after};
    if (role == HOST) {
        commit(wire, route == RETREAT ? "host confirmed return" : "host committed local");
    } else if (!request.visit && !committed.visit) {
        memcpy(wire.tag, "XFNG", sizeof(wire.tag));
        request = wire;
        dirty = true;
        report("guest requested", request);
    }
    publish();
}

bool pal_finish_take_pending_exit(uint8_t *out_route)
{
    if (!enabled() || !live_visit() || !committed.visit || applied || (role == HOST && dirty))
        return false;
    applied = true;
    report("applied shared return", committed);
    if (out_route) *out_route = committed.route;
    return true;
}

void pal_finish_commit_exit_story(uint32_t raw_level, uint32_t exit_state)
{
    if (!applied || !committed.story_after || pal_team_level_scope(raw_level) != committed.level) return;
    if (exit_state != (committed.route == DOOR ? DOOR_RETURN : CUTSCENE_RETURN)) return;
    const uint16_t cur = pal_finish_stock_story();
    if (story_advance_matches(cur, committed.story_after, committed.level))
        pal_finish_stock_set_story(committed.story_after); /* Keep the previous chapter for the House animation. */
}

bool pal_finish_should_skip_guest_autosave(uint32_t current_level, uint32_t exit_state, uint16_t finished_level)
{
    if (!enabled() || role != GUEST || current_level != HOUSE || exit_state != DOOR_RETURN) return false;
    const bool shared_return = applied && !auto_save_skipped && (committed.visit || request.visit) &&
        pal_team_level_scope(finished_level) == active_level;
    if (shared_return) {
        auto_save_skipped = true;
        report("guest skipped autosave", committed.visit ? committed : request);
    }
    return shared_return || PAL_ENV(LOBBY_DIR) != NULL;
}
#endif
