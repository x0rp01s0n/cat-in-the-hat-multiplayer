#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-box.h"
#ifndef CITH_TARGET_PS2
#include "pal-boss-supply.h"
#include "pal-enemy-lifecycle-stock.h"
#include "pal-enemy-capture.h"
#include "hle.h"
#include "recomp_types_simd.h"
#endif
#include "pal-env.h"
#include "pal-magic-stock.h"
#include "pal-seat-inbox.h"
#include "pal-platform.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    HOST = 1, GUEST = 2, MAX_ROWS = 8192,
#ifndef CITH_TARGET_PS2
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, PLAY_MODE = CITH_VA_00262BD8, TITLE_ATTRACT_DEMO = 3,
    EXIT_STATE = CITH_VA_002A0070, RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    ACTIVE_BOXES = CITH_VA_002C4AA0, RETIRED_BOXES = CITH_VA_002C4A80,
    TYPE = 0x50, SUBTYPE = 0x52, ID = 0x54, FLAGS = 0x5C, NEXT = 0xFC,
    CRATE = 1, BLOCK = 2, WOOD = 0, METAL = 1, RETIRE_WITHOUT_DROP = 0x80000,
    STOCK_BREAK_FLAGS = 0x20002000, UPDATE_RETURN = CITH_VA_000D95C8, UPDATE_BREAK_RETURN = CITH_VA_0007B5BB,
    SPLASH_BREAK_RETURN = CITH_VA_000715AE, SPLASH_MOVE_RETURN = CITH_VA_000715C4,
    SPLASH_UNLINK_RETURN = CITH_VA_000715D0, SPLASH_HIDE_RETURN = CITH_VA_000715DC,
#endif
};

typedef struct { char tag[4]; uint32_t visit; uint16_t level, count; } Header;
typedef struct {
    uint16_t count, ids[MAX_ROWS];
    uint8_t seen[MAX_ROWS / 8];
} Journal;

_Static_assert(sizeof(Header) == 12, "PAL box wire layout");

static int role = -1;
static bool trace, active, dirty;
static uint32_t current_visit, current_epoch, pending_epoch;
static uint16_t current_level;
static uint64_t next_poll;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];
static Journal shared, pending;
static uint16_t received[MAX_ROWS];

#ifndef CITH_TARGET_PS2
HLE_ORIGINAL(CITH_CollectibleBoxRetire);
void __real_sub_0007B4D0(void);
void CITH_SUB_0007B810(void);
void CITH_SUB_0003C240(void);
void CITH_SUB_0003B820(void);
#endif

static bool path(char result[PATH_MAX], const char *dir, const char *file)
{
    int n = snprintf(result, PATH_MAX, "%s/%s", dir, file);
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
        const char *slot = getenv("CITH_SESSION_SLOT"), *dir = getenv("CITH_SESSION_DIR");
        if (!slot || !dir || !*dir) return false;
        const char *verbose = PAL_ENV(BOX_TRACE);
        role = 0;
        trace = verbose && strcmp(verbose, "1") == 0;
        if (strcmp(slot, "1") == 0 || strcmp(slot, "2") == 0) {
            bool host = *slot == '1';
            if (path(incoming, dir, host ? "xbox.box.guest" : "xbox.box.host") &&
                path(outgoing, dir, host ? "xbox.box.host" : "xbox.box.guest") &&
                path(temporary, dir, host ? "xbox.box.host.tmp" : "xbox.box.guest.tmp"))
                role = host ? HOST : GUEST;
        }
    }
    return role != 0;
}

static bool supported_id(uint16_t id)
{
    return id >= 16 && id < MAX_ROWS && (id & 15u) < 8;
}

static bool has(const Journal *journal, uint16_t id)
{
    return (journal->seen[id / 8] & (1u << (id % 8))) != 0;
}

static bool append(Journal *journal, uint16_t id)
{
    if (!supported_id(id) || has(journal, id)) return false;
    journal->seen[id / 8] |= 1u << (id % 8);
    journal->ids[journal->count++] = id;
    return true;
}

static unsigned read16(uint32_t address);

static void report(const char *action, uint16_t id, uint32_t actor)
{
    if (!trace) return;
#ifndef CITH_TARGET_PS2
    if (actor) fprintf(stderr, "coop box: %s visit=%u level=%u id=0x%04x room=%u type=%u subtype=%u\n",
                       action, current_visit, current_level, id, id & 15u,
                       read16(actor + TYPE), read16(actor + SUBTYPE));
    else
#else
    (void)actor;
#endif
    fprintf(stderr, "coop box: %s visit=%u level=%u id=0x%04x room=%u\n",
            action, current_visit, current_level, id, id & 15u);
}

static bool claimed(uint16_t id)
{
    return has(&shared, id) || (role == GUEST && has(&pending, id));
}

static uint32_t wire_visit(void)
{
    if (!current_epoch) return current_visit;
    const uint32_t mixed = current_visit ^ (current_epoch * 0x9E3779B1u);
    return mixed ? mixed : 1u;
}

void pal_box_set_epoch(uint32_t epoch)
{
    pending_epoch = epoch;
}

static void receive_from(unsigned seat)
{
    PalFile *in = pal_guest_inbox_open(incoming, seat, NULL);
    if (!in) return;
    Header header;
    bool valid = pal_fread(&header, sizeof(header), 1, in) == 1 && header.count <= MAX_ROWS &&
                 header.visit == wire_visit() && header.level == current_level &&
                 memcmp(header.tag, role == HOST ? "XBXG" : "XBXH", sizeof(header.tag)) == 0 &&
                 pal_fread(received, sizeof(*received), header.count, in) == header.count &&
                 pal_fgetc(in) == EOF && !pal_ferror(in);
    pal_fclose(in);
    if (!valid) return;
    for (unsigned i = 0; i < header.count; ++i) {
        if (!append(&shared, received[i])) continue;
        if (role == HOST) dirty = true;
        report(role == HOST ? "host committed guest break" : "guest received host break", received[i], 0);
    }
}

static void publish(void)
{
    if (!dirty) return;
    const Journal *journal = role == HOST ? &shared : &pending;
    Header header = {.visit = wire_visit(), .level = current_level, .count = journal->count};
    memcpy(header.tag, role == HOST ? "XBXH" : "XBXG", sizeof(header.tag));
    PalFile *out = pal_fopen(temporary, "wb");
    if (!out) return;
    bool written = pal_fwrite(&header, sizeof(header), 1, out) == 1 &&
                   pal_fwrite(journal->ids, sizeof(*journal->ids), journal->count, out) == journal->count;
    if (pal_fclose(out) == 0 && written && pal_replace_file(temporary, outgoing)) dirty = false;
}

void pal_box_poll(uint32_t visit, uint32_t level, uint64_t now_ms)
{
    active = enabled() && visit && level >= 3 && level <= 46;
    if (!active) return;
    if (current_visit != visit || current_level != level || current_epoch != pending_epoch) {
        current_visit = visit;
        current_level = (uint16_t)level;
        current_epoch = pending_epoch;
        memset(&shared, 0, sizeof(shared));
        memset(&pending, 0, sizeof(pending));
        dirty = true;
        next_poll = now_ms;
    }
    if (now_ms >= next_poll) {
        next_poll = now_ms + 50;
        const unsigned first = pal_guest_inbox_first(role == HOST);
        for (unsigned seat = first; seat <= pal_guest_inbox_last(first); ++seat) receive_from(seat);
        publish();
    }
}

#ifndef CITH_TARGET_PS2
static bool current_room(void)
{
    return active && HLE_MEM32(LEVEL) == current_level && HLE_MEM32(ROOM) < 8 &&
           HLE_MEM32(PLAY_MODE) != TITLE_ATTRACT_DEMO && !HLE_MEM32(EXIT_STATE) &&
           !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING);
}

static unsigned read16(uint32_t address)
{
    return *(const volatile uint16_t *)HLE_PTR(address);
}

static uint16_t box_id(uint32_t actor)
{
    if (!actor || pal_boss_supply_crate(actor)) return 0;
    const unsigned type = read16(actor + TYPE), subtype = read16(actor + SUBTYPE);
    if ((type != CRATE && type != BLOCK) || subtype > METAL) return 0;
    uint16_t id = (uint16_t)read16(actor + ID);
    return supported_id(id) && (id & 15u) == HLE_MEM32(ROOM) ? id : 0;
}

static bool stock_break_call(uint32_t return_pc)
{
    /* These callers ran 0x7B810(actor, 1) before retiring the box. */
    switch (return_pc) {
    case CITH_VA_00061B3A: case SPLASH_MOVE_RETURN: case CITH_VA_00071F92: case CITH_VA_00072742:
    case CITH_VA_00073781: case UPDATE_BREAK_RETURN: case CITH_VA_00094270:
        return true;
    default:
        return false;
    }
}

HLE_EXPORT(CITH_CollectibleBoxRetire)
{
    uint32_t pc = HLE_MEM32(g_esp), frame = g_ebp;
    uint32_t actor = HLE_ARG(0), from = HLE_ARG(1), to = HLE_ARG(2);
    uint16_t id = 0;
    if (stock_break_call(pc) && current_room() && from == ACTIVE_BOXES && to == RETIRED_BOXES)
        id = box_id(actor);
    HLE_CALL_ORIGINAL(CITH_CollectibleBoxRetire);
    pal_enemy_lifecycle_stock_moved(pc, frame, actor, from, to, g_eax);
    if (!g_eax && actor && to && HLE_MEM32(to) == actor) {
        pal_enemy_capture_moved(pc, actor, from, to, g_eax);
        pal_boss_supply_moved(pc, actor, from, to);
    }
    if (!id || g_eax || HLE_MEM32(to) != actor) return;
    pal_magic_stock_sweep_box_children();

    if (claimed(id)) {
        if (pc == UPDATE_BREAK_RETURN) report("stock replay broke wood", id, actor);
    } else if (append(role == HOST ? &shared : &pending, id)) {
        dirty = true;
        report(role == HOST ? "host committed local break" : "guest requested break", id, actor);
    }
}

static uint32_t call_stock(void (*function)(void), uint32_t pc, const uint32_t *args, unsigned count)
{
    const uint32_t stack = g_esp;
    g_esp -= 4 * (count + 1);
    HLE_MEM32(g_esp) = pc;
    for (unsigned i = 0; i < count; ++i) HLE_MEM32(g_esp + 4 * (i + 1)) = args[i];
    function();
    g_esp = stack;
    return g_eax;
}

static void replay_metal(uint32_t actor, uint16_t id)
{
    /* Metal ignores the wood hit bits. Replay only this box's native splash tail, not the Goo blast. */
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t shatter[] = {actor, 1};
    const uint32_t move[] = {actor, ACTIVE_BOXES, RETIRED_BOXES};
    call_stock(CITH_SUB_0007B810, SPLASH_BREAK_RETURN, shatter, 2);
    if (!call_stock(hle_original_CITH_CollectibleBoxRetire, SPLASH_MOVE_RETURN, move, 3)) {
        call_stock(CITH_SUB_0003C240, SPLASH_UNLINK_RETURN, &actor, 1);
        call_stock(CITH_SUB_0003B820, SPLASH_HIDE_RETURN, &actor, 1);
        pal_magic_stock_sweep_box_children();
        report("stock replay broke metal", id, actor);
    }
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

void __wrap_sub_0007B4D0(void)
{
    if (HLE_MEM32(g_esp) == UPDATE_RETURN && current_room() && (shared.count || pending.count)) {
        /* The normal update releases the prebuilt children and retires the box. Never spawn another set. */
        for (uint32_t actor = HLE_MEM32(ACTIVE_BOXES), next; actor; actor = next) {
            next = HLE_MEM32(actor + NEXT);
            const uint16_t id = box_id(actor);
            if (!id || !claimed(id) || (HLE_MEM32(actor + FLAGS) & RETIRE_WITHOUT_DROP)) continue;
            if (read16(actor + SUBTYPE) == WOOD) HLE_MEM32(actor + FLAGS) |= STOCK_BREAK_FLAGS;
            else replay_metal(actor, id);
        }
    }
    __real_sub_0007B4D0();
}
#else
void pal_box_record_local(uint16_t id)
{
    if (!active || !supported_id(id) || claimed(id)) return;
    if (append(role == HOST ? &shared : &pending, id)) {
        dirty = true;
        report(role == HOST ? "host committed local break" : "guest requested break", id, 0);
    }
}

bool pal_box_is_claimed(uint16_t id)
{
    return active && supported_id(id) && claimed(id);
}

bool pal_box_has_claims(uint32_t level)
{
    /* The __wrap_sub_0007B4D0 gate: only while this level's ledger is live and names a box. */
    return active && level == current_level && (shared.count || (role == GUEST && pending.count));
}
#endif
