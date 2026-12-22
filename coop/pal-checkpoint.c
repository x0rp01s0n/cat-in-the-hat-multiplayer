#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-checkpoint.h"
#include "pal-env.h"
#include "pal-seat-inbox.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif
#include "pal-platform.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    HOST = 1, GUEST = 2,
#ifndef CITH_TARGET_PS2
    CURRENT_ROOM = CITH_VA_00262F0C, CURRENT_LEVEL = CITH_VA_00262F90, PLAY_MODE = CITH_VA_00262BD8,
    ATTRACT_MODE = 3, PICKUP_RETURN = CITH_VA_000BD444, STOCK_MARKER = CITH_VA_002CE274,
    EXIT_STATE = CITH_VA_002A0070, CAMERA_SWITCH = CITH_VA_002C51B0, PATH_TAG = CITH_VA_00262F00,
    START_CAMERA = 0x0E, START_PATH_TAG = 0x10, SNAPSHOT_RETURN = CITH_VA_000BD4BD, START_RETURN = CITH_VA_000BD457,
#endif
};

typedef struct {
    char tag[4];
    PalCheckpoint mark;
} CheckpointWire;

_Static_assert(sizeof(CheckpointWire) == 16, "PAL checkpoint wire layout");

static int role = -1;
static bool trace, dirty;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];
static uint32_t active_visit, active_level, received_sequence[PAL_LAST_GUEST + 1];
static uint64_t received_generation[PAL_LAST_GUEST + 1];
static uint64_t next_poll;
static PalCheckpoint pending, request, selected;
static uint32_t snapshot_sequence;  /* the team checkpoint this game took its restart snapshot for */
static int local_point = -1;        /* (marker << 8 | room) this game collected itself */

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
        const char *verbose = PAL_ENV(CHECKPOINT_TRACE);
        role = 0;
        trace = verbose && strcmp(verbose, "1") == 0;
        if (strcmp(slot, "1") == 0 || strcmp(slot, "2") == 0) {
            bool host = *slot == '1';
            if (path(incoming, dir, host ? "xbox.checkpoint.guest" : "xbox.checkpoint.host") &&
                path(outgoing, dir, host ? "xbox.checkpoint.host" : "xbox.checkpoint.guest") &&
                path(temporary, dir, host ? "xbox.checkpoint.host.tmp" : "xbox.checkpoint.guest.tmp"))
                role = host ? HOST : GUEST;
        }
    }
    return role != 0;
}

static bool game_level(uint32_t level)
{
    return level >= 3 && level <= 46;
}

static void report(const char *origin, PalCheckpoint mark)
{
    if (trace)
        fprintf(stderr, "coop checkpoint: %s level=%u room=%u marker=%u visit=%u sequence=%u\n",
                origin, mark.level, mark.room, mark.marker, mark.visit, mark.sequence);
}

void pal_checkpoint_record_local(uint32_t level, uint32_t room, uint8_t marker)
{
    if (!enabled()) return;
    if (game_level(level) && room < 8)
        pending = (PalCheckpoint){.visit = active_level == level ? active_visit : 0,
                                  .level = (uint16_t)level, .room = (uint8_t)room, .marker = marker};
}

#ifndef CITH_TARGET_PS2
void __real_sub_00048DB0(void);

void __wrap_sub_00048DB0(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    const uint16_t marker = (uint16_t)HLE_ARG(0);
    __real_sub_00048DB0();
    /* The other callers restore/reset a marker, rather than touching a RestartCam. */
    if (caller != PICKUP_RETURN || marker > UINT8_MAX || !enabled() ||
        HLE_MEM32(PLAY_MODE) == ATTRACT_MODE || *(uint16_t *)HLE_PTR(STOCK_MARKER) != marker)
        return;
    pal_checkpoint_record_local(HLE_MEM32(CURRENT_LEVEL), HLE_MEM32(CURRENT_ROOM), (uint8_t)marker);
    local_point = (int)(marker << 8 | (HLE_MEM32(CURRENT_ROOM) & 0xFFu));
}

void CITH_SUB_000487B0(void);  /* SAVEGAME_CreateRestartPointSnapshot */
void CITH_SUB_000CB360(void);  /* PLAYERPATH_GetStartPoint(point) */

/* A checkpoint the partner touched: leave the state the checkpoint pickup (sub_000BD420) leaves, so a team
 * wipe rewinds this game to that moment. Crates, switches and pickups after it come back as in the stock game. */
static void take_team_snapshot(uint32_t level)
{
    if (!selected.sequence || selected.sequence == snapshot_sequence || selected.level != level ||
        HLE_MEM32(CURRENT_LEVEL) != level || HLE_MEM32(EXIT_STATE) || HLE_MEM32(PLAY_MODE) == ATTRACT_MODE)
        return;
    snapshot_sequence = selected.sequence;
    const int point = (int)((unsigned)selected.marker << 8 | selected.room);
    if (point == local_point) return;  /* collected here: the pickup already took it */
    local_point = point;
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t stack = g_esp;
    *(uint16_t *)HLE_PTR(STOCK_MARKER) = selected.marker;
    g_esp -= 4;
    HLE_MEM32(g_esp) = SNAPSHOT_RETURN;
    CITH_SUB_000487B0();
    g_esp = stack;
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    report("team snapshot", selected);
}
#endif

static void select_mark(PalCheckpoint mark, const char *origin)
{
    if (selected.sequence && selected.room == mark.room && selected.marker == mark.marker) return;
    mark.sequence = selected.sequence + 1;
    selected = mark;
    dirty = true;
    report(origin, mark);
}

static void receive_from(unsigned seat)
{
    uint64_t generation;
    PalFile *file = pal_guest_inbox_open(incoming, seat, &generation);
    uint32_t *sequence = &received_sequence[seat];
    if (seat && generation != received_generation[seat]) {
        received_generation[seat] = generation;
        *sequence = 0;
    }
    if (!file) {
        if (!seat && role == HOST && errno == ENOENT) *sequence = 0;
        return;
    }
    CheckpointWire wire;
    bool read = pal_fread(&wire, sizeof(wire), 1, file) == 1;
    pal_fclose(file);
    if (!read || memcmp(wire.tag, role == HOST ? "XCKG" : "XCKH", sizeof(wire.tag))) return;
    PalCheckpoint mark = wire.mark;
    if (mark.visit != active_visit || mark.level != active_level || mark.room >= 8 ||
        mark.sequence <= *sequence)
        return;
    *sequence = mark.sequence;
    if (role == HOST) select_mark(mark, "host accepted guest");
    else {
        selected = mark;
        report("guest received host", mark);
    }
}

static void publish(void)
{
    if (!dirty) return;
    CheckpointWire wire = {.mark = role == HOST ? selected : request};
    memcpy(wire.tag, role == HOST ? "XCKH" : "XCKG", sizeof(wire.tag));
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    bool written = pal_fwrite(&wire, sizeof(wire), 1, file) == 1;
    if (pal_fclose(file) == 0 && written && pal_replace_file(temporary, outgoing)) dirty = false;
}

static void enter_visit(uint32_t visit, uint32_t level)
{
    if (active_visit) pal_unlink_file(outgoing);
#ifndef CITH_TARGET_PS2
    snapshot_sequence = 0;
    local_point = -1;
#endif
    active_visit = visit;
    active_level = level;
    selected = request = (PalCheckpoint){0};
    dirty = false;
    memset(received_sequence, 0, sizeof received_sequence);
    memset(received_generation, 0, sizeof received_generation);
    next_poll = 0;
}

void pal_checkpoint_poll(uint32_t visit, uint32_t level, uint64_t now_ms)
{
    if (!enabled()) return;
    if (!game_level(level)) {
        if (active_visit) enter_visit(0, 0);
        pending = (PalCheckpoint){0};
        return;
    }
    if (!visit) return;
    if (visit != active_visit || level != active_level) enter_visit(visit, level);
    if (now_ms < next_poll && !pending.level) return;
    next_poll = now_ms + 50;

    const unsigned first = pal_guest_inbox_first(role == HOST);
    for (unsigned seat = first; seat <= pal_guest_inbox_last(first); ++seat) receive_from(seat);
    if (pending.level == level && (!pending.visit || pending.visit == visit)) {
        pending.visit = visit;
        if (role == HOST) select_mark(pending, "local");
        else {
            pending.sequence = request.sequence + 1;
            request = pending;
            dirty = true;
            report("local", request);
        }
    }
    pending = (PalCheckpoint){0};
    publish();
#ifndef CITH_TARGET_PS2
    take_team_snapshot(level);
#endif
}

bool pal_checkpoint_selected(PalCheckpoint *out)
{
    if (!selected.sequence) return false;
    if (out) *out = selected;
    return true;
}
