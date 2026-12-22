#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-switch.h"
#include "pal-env.h"
#include "pal-platform-trace.h"
#include "pal-seat-inbox.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif
#include "pal-platform.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    HOST = 1, GUEST = 2, ROOMS = 8, ORDINALS = 0x200, CAPACITY = ROOMS * ORDINALS,
#ifndef CITH_TARGET_PS2
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, SWITCH_LISTS = CITH_VA_002866A0,
    PLAY_MODE = CITH_VA_00262BD8, TITLE_ATTRACT_DEMO = 3,
    EXIT_STATE = CITH_VA_002A0070, RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84,
    TYPE = 0x50, SUBTYPE = 0x52, ID = 0x54, PATH_FLAGS = 0x56, MODE = 0x58, FLAGS = 0x5C, NEXT = 0xFC,
    ELAPSED = 0x1A4, CHILDREN = 0x1AC, CHILD_COUNT = 0x1B0, CAMERA = 0x1B4,
    PLATFORM_PATH = 0x220, HAS_PATH = 0x100, STARTED = 2,
    CAMERA_ACTIVE = CITH_VA_002C5524, CAMERA_CHILD_COUNT = CITH_VA_002C5540,
    CAMERA_BEGIN = CITH_VA_002C554C, CAMERA_CHILDREN = CITH_VA_002C555C,
    SWITCH = 5, PLATFORM = 8, GOONAMITE = 16,
    CONTACT = 1, ONE_SHOT_CONTACT = 4, FIRST_SHOOT = 5, LAST_SHOOT = 7,
    RETIRED = 0x80000, AUTHORED_RETURN = CITH_VA_0007C451, UPDATE_RETURN = CITH_VA_000D95C3,
    IMMEDIATE_RETURN = CITH_VA_000D735B, CAMERA_RETURN = CITH_VA_00074D7C,
    RESTORE_CONTACT_RETURN = CITH_VA_000D790B, RESTORE_SHOOT_RETURN = CITH_VA_000D7A30,
#endif
};

typedef struct { char tag[4]; uint32_t visit; uint16_t level, count; } Header;
typedef struct { uint16_t id, value; uint32_t start_ms; } Row;
typedef struct { uint16_t value; uint32_t start_ms; } Edge;
#ifndef CITH_TARGET_PS2
typedef struct { uint32_t actor, children, count; bool applied, goonamite, spline; } Placement;
#else
typedef struct { uint16_t value; bool valid; } AppliedRow;
#endif

_Static_assert(sizeof(Header) == 12 && sizeof(Row) == 8, "PAL switch wire layout");

static int role = -1;
static unsigned seat, current_level;
static uint32_t current_visit, current_epoch, pending_epoch;
static uint64_t next_poll;
static bool trace, active, dirty, replaying;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];
#ifndef CITH_TARGET_PS2
static unsigned registered_level;
static Placement placements[CAPACITY];
#else
static AppliedRow applied_rows[CAPACITY];
#endif
static Edge shared[CAPACITY], pending[CAPACITY];
static Row rows[CAPACITY];

#ifndef CITH_TARGET_PS2
void __real_sub_000D6610(void);
void CITH_SUB_00014D90(void);
void CITH_SUB_00015510(void);
void CITH_SUB_000DCA90(void);
void CITH_SUB_000DCC00(void);
HLE_ORIGINAL(CITH_PlatformSwitchUpdate);
HLE_ORIGINAL(CITH_PlatformSwitchActivate);
HLE_ORIGINAL(CITH_PlatformSwitchDeactivate);
#endif

static bool path(char result[PATH_MAX], const char *dir, const char *file)
{
    const int n = snprintf(result, PATH_MAX, "%s/%s", dir, file);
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
        const char *verbose = PAL_ENV(SWITCH_TRACE);
        role = 0;
        trace = verbose && !strcmp(verbose, "1");
        if (!strcmp(slot, "1") || !strcmp(slot, "2")) {
            const bool host = *slot == '1';
            if (path(incoming, dir, host ? "xbox.switch.guest" : "xbox.switch.host") &&
                path(outgoing, dir, host ? "xbox.switch.host" : "xbox.switch.guest") &&
                path(temporary, dir, host ? "xbox.switch.host.tmp" : "xbox.switch.guest.tmp")) {
                role = host ? HOST : GUEST;
                seat = pal_session_seat((unsigned)role);
            }
        }
    }
    return role != 0;
}

static bool supported_level(unsigned level)
{
    return level >= 3 && level <= 46;
}

static unsigned index_for(uint16_t id)
{
    const unsigned room = id & 15u, ordinal = id >> 4;
    /* Never use the stock overflow ordinal: multiple placements can share it. */
    return room < ROOMS && ordinal && ordinal < ORDINALS ? ordinal * ROOMS + room : CAPACITY;
}

static uint16_t id_for(unsigned index)
{
    return (uint16_t)(((index / ROOMS) << 4) | (index % ROOMS));
}

#ifndef CITH_TARGET_PS2
static unsigned read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static bool current_room(void)
{
    return active && HLE_MEM32(LEVEL) == current_level && HLE_MEM32(ROOM) < ROOMS &&
           HLE_MEM32(PLAY_MODE) != TITLE_ATTRACT_DEMO && !HLE_MEM32(EXIT_STATE) &&
           !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING);
}
#endif

static void report(const char *action, uint16_t id, uint16_t value, uint32_t actor, unsigned children)
{
    if (trace) fprintf(stderr, "coop switch: %s seat=%u visit=%u level=%u room=%u id=0x%04x "
                       "revision=%u active=%u actor=0x%x children=%u\n",
                       action, seat, current_visit, current_level, id & 15u, id,
                       value >> 1, value & 1u, actor, children);
}

static bool read_rows(PalFile *in, const Header *header)
{
    if (!memcmp(header->tag, "XSW2", 4)) return pal_fread(rows, sizeof *rows, header->count, in) == header->count;
    if (memcmp(header->tag, "XSW1", 4)) return false;
    for (unsigned i = 0; i < header->count; ++i) {
        uint16_t old[2];
        if (pal_fread(old, sizeof old, 1, in) != 1) return false;
        rows[i] = (Row){old[0], old[1], 0};
    }
    return true;
}

static uint32_t wire_visit(void)
{
    if (!current_epoch) return current_visit;
    const uint32_t mixed = current_visit ^ (current_epoch * 0x9E3779B1u);
    return mixed ? mixed : 1u;
}

void pal_switch_set_epoch(uint32_t epoch)
{
    pending_epoch = epoch;
}

static void receive_from(unsigned from)
{
    PalFile *in = pal_guest_inbox_open(incoming, from, NULL);
    if (!in) return;
    Header header;
    const bool valid = pal_fread(&header, sizeof header, 1, in) == 1 && header.count <= CAPACITY &&
                       header.visit == wire_visit() && header.level == current_level &&
                       read_rows(in, &header) && pal_fgetc(in) == EOF && !pal_ferror(in);
    pal_fclose(in);
    if (!valid) return;
    for (unsigned i = 0; i < header.count; ++i) {
        const Row row = rows[i];
        const unsigned index = index_for(row.id);
        if (index == CAPACITY || (row.value >> 1) <= (shared[index].value >> 1)) continue;
        shared[index] = (Edge){row.value, (row.value & 1u) ? row.start_ms : 0};
        if (role == HOST) dirty = true;
        report(role == HOST ? "host committed guest edge" : "received host edge", row.id, row.value, 0, 0);
    }
}

static void publish(void)
{
    if (!dirty) return;
    const Edge *values = role == HOST ? shared : pending;
    Header header = {{'X','S','W','2'}, wire_visit(), (uint16_t)current_level, 0};
    for (unsigned i = 0; i < CAPACITY; ++i)
        if (values[i].value) rows[header.count++] = (Row){id_for(i), values[i].value, values[i].start_ms};
    PalFile *out = pal_fopen(temporary, "wb");
    if (!out) return;
    const bool written = pal_fwrite(&header, sizeof header, 1, out) == 1 &&
                         pal_fwrite(rows, sizeof *rows, header.count, out) == header.count;
    if (pal_fclose(out) == 0 && written && pal_replace_file(temporary, outgoing)) dirty = false;
}

void pal_switch_poll(uint32_t visit, uint32_t level, uint64_t now_ms)
{
    active = enabled() && visit && supported_level(level);
    if (!active) return;
    if (current_visit != visit || current_level != level || current_epoch != pending_epoch) {
        current_visit = visit;
        current_level = level;
        current_epoch = pending_epoch;
        memset(shared, 0, sizeof shared);
        memset(pending, 0, sizeof pending);
#ifndef CITH_TARGET_PS2
        for (unsigned i = 0; i < CAPACITY; ++i) placements[i].applied = false;
#else
        memset(applied_rows, 0, sizeof applied_rows);
#endif
        dirty = true;
        next_poll = now_ms;
    }
    if (now_ms >= next_poll) {
        next_poll = now_ms + 25;
        const unsigned first = pal_guest_inbox_first(role == HOST);
        for (unsigned from = first; from <= pal_guest_inbox_last(first); ++from) receive_from(from);
        publish();
    }
#ifdef CITH_TARGET_PS2
    if (pal_switch_stock_ready(current_level)) {
        for (unsigned i = 0; i < CAPACITY; ++i) {
            const Edge edge = (pending[i].value >> 1) > (shared[i].value >> 1) ? pending[i] : shared[i];
            if (!edge.value) continue;
            if (applied_rows[i].valid && applied_rows[i].value == edge.value) continue;
            replaying = true;
            const bool ok = pal_switch_stock_apply(id_for(i), edge.value, edge.start_ms);
            replaying = false;
            if (ok) {
                applied_rows[i].value = edge.value;
                applied_rows[i].valid = true;
                report("native remote edge", id_for(i), edge.value, 0, 0);
            }
        }
    }
#endif
}

static Edge desired(unsigned index)
{
    return (pending[index].value >> 1) > (shared[index].value >> 1) ? pending[index] : shared[index];
}

uint32_t pal_switch_start_ms(uint16_t id)
{
    const unsigned index = index_for(id);
    if (!active || index == CAPACITY) return 0;
    const Edge edge = desired(index);
    return (edge.value & 1u) ? edge.start_ms : 0;
}

static uint32_t activation_time(void)
{
    uint32_t visit;
    double elapsed;
    if (!pal_platform_phase_clock(current_level, &visit, &elapsed) || visit != current_visit || !(elapsed >= 0.)) return 0;
    const double millis = elapsed * 1000.;
    return millis >= UINT32_MAX - 1. ? UINT32_MAX : 1u + (uint32_t)millis;
}

#ifndef CITH_TARGET_PS2
static bool supported_subtype(unsigned subtype)
{
    /* Subtype zero enters the normal Cat bubble; two/three are toggle variants. */
    return subtype == CONTACT || subtype == ONE_SHOT_CONTACT || (subtype >= FIRST_SHOOT && subtype <= LAST_SHOOT);
}

void __wrap_sub_000D6610(void)
{
    const bool authored = enabled() && HLE_MEM32(g_esp) == AUTHORED_RETURN;
    __real_sub_000D6610();
    if (!authored || !g_eax) return;
    const unsigned level = HLE_MEM32(LEVEL);
    if (!supported_level(level)) return;
    if (registered_level != level) {
        registered_level = level;
        memset(placements, 0, sizeof placements);
    }
    const uint32_t actor = g_eax;
    const uint16_t id = (uint16_t)read16(actor + ID);
    const unsigned index = index_for(id);
    if (index == CAPACITY) return;
    placements[index] = (Placement){0};
    const unsigned subtype = read16(actor + SUBTYPE);
    if (read16(actor + TYPE) != SWITCH || !supported_subtype(subtype)) return;
    const uint32_t children = HLE_MEM32(actor + CHILDREN), count = HLE_MEM32(actor + CHILD_COUNT);
    if (!children || !count || count > ORDINALS) return;
    bool platform = false, goonamite = false, spline = true;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t child = HLE_MEM32(children + 4 * i);
        if (!child) continue;
        const unsigned kind = read16(child + TYPE);
        /* These are the two child kinds handled by the stock activation dispatcher. */
        if (kind == PLATFORM) {
            platform = true;
            spline &= read16(child + SUBTYPE) == 0 && HLE_MEM32(child + PLATFORM_PATH) != 0;
        }
        else if (kind == GOONAMITE && subtype == ONE_SHOT_CONTACT) goonamite = true;
        else return;
    }
    if (!platform && !goonamite) return;
    placements[index] = (Placement){.actor = actor, .children = children, .count = count,
                                    .goonamite = goonamite, .spline = platform && spline && !goonamite};
}

static Placement *live_placement(uint32_t actor, bool current_only)
{
    if (!actor || HLE_MEM32(LEVEL) != registered_level || (HLE_MEM32(actor + FLAGS) & RETIRED) ||
        read16(actor + TYPE) != SWITCH || !supported_subtype(read16(actor + SUBTYPE))) return NULL;
    const uint16_t id = (uint16_t)read16(actor + ID);
    const unsigned index = index_for(id);
    if (index == CAPACITY || (current_only && (id & 15u) != HLE_MEM32(ROOM))) return NULL;
    Placement *placement = &placements[index];
    return placement->actor == actor && placement->children == HLE_MEM32(actor + CHILDREN) &&
           placement->count == HLE_MEM32(actor + CHILD_COUNT) ? placement : NULL;
}

static bool splines_started(const Placement *placement)
{
    for (uint32_t i = 0; i < placement->count; ++i) {
        const uint32_t child = HLE_MEM32(placement->children + 4 * i);
        if (child && (!(read16(child + PATH_FLAGS) & HAS_PATH) || !(HLE_MEM32(child + MODE) & STARTED)))
            return false;
    }
    return true;
}

static bool camera_pending(const Placement *placement)
{
    return HLE_MEM32(CAMERA_ACTIVE) && HLE_MEM32(CAMERA_BEGIN) == HLE_MEM32(placement->actor + CAMERA) &&
           HLE_MEM32(CAMERA_CHILDREN) == placement->children && HLE_MEM32(CAMERA_CHILD_COUNT) == placement->count;
}

static void observe(Placement *placement, bool value, bool stock_restore)
{
    if (placement->applied == value) return;
    const uint16_t id = (uint16_t)read16(placement->actor + ID);
    const unsigned index = index_for(id);
    const uint16_t old = desired(index).value;
    if (replaying || stock_restore) {
        placement->applied = value;
        report(replaying ? "native remote edge" : "native restore edge", id, old, placement->actor, placement->count);
        return;
    }
    if ((old & 1u) == (unsigned)value || old >= 0xfffe) {
        placement->applied = value;
        return;
    }
    const uint32_t start = value ? activation_time() : 0;
    /* A native spline can start before the shared clock, then be observed on the first update. */
    if (value && placement->spline && !start) return;
    placement->applied = value;
    const uint16_t revision = (uint16_t)(((old & ~1u) + 2u) | (unsigned)value);
    (role == HOST ? shared : pending)[index] = (Edge){revision, start};
    dirty = true;
    report("native local edge", id, revision, placement->actor, placement->count);
}

HLE_EXPORT(CITH_PlatformSwitchActivate)
{
    const uint32_t pc = HLE_MEM32(g_esp), children = HLE_ARG(0), count = HLE_ARG(1);
    Placement *activation = NULL;
    const bool restoring = pc == RESTORE_CONTACT_RETURN || pc == RESTORE_SHOOT_RETURN;
    if (children && registered_level && (restoring || (current_room() && (pc == IMMEDIATE_RETURN || pc == CAMERA_RETURN)))) {
        /* The delayed camera callback carries the child list, not the switch pointer. */
        for (unsigned subtype = 0; subtype <= LAST_SHOOT && !activation; ++subtype) {
            for (uint32_t actor = HLE_MEM32(SWITCH_LISTS + 4 * subtype); actor;
                 actor = HLE_MEM32(actor + NEXT)) {
                Placement *candidate = live_placement(actor, !restoring);
                if (candidate && candidate->children == children && candidate->count == count) {
                    activation = candidate;
                    break;
                }
            }
        }
    }
    HLE_CALL_ORIGINAL(CITH_PlatformSwitchActivate);
    if (activation) observe(activation, true, restoring);
}

HLE_EXPORT(CITH_PlatformSwitchDeactivate)
{
    Placement *placement = current_room() ? live_placement(HLE_ARG(0), true) : NULL;
    HLE_CALL_ORIGINAL(CITH_PlatformSwitchDeactivate);
    if (placement) observe(placement, false, false);
}

static void replay(Placement *placement, bool value)
{
    const uint32_t actor = placement->actor;
    const unsigned subtype = read16(actor + SUBTYPE);
    const bool shot = subtype >= FIRST_SHOOT;
    if (value == placement->applied || (!value && subtype == ONE_SHOT_CONTACT)) return;
    const unsigned latch = value ? HLE_MEM32(actor + MODE) & 3u : 0;
    if (latch) {
        if (latch != STARTED || !placement->spline || camera_pending(placement)) return;
        if (splines_started(placement)) {
            placement->applied = true;
            return;
        }
    }
    void (*stock)(void) = value ? (shot ? CITH_SUB_000DCA90 : CITH_SUB_00014D90) : (shot ? CITH_SUB_000DCC00 : CITH_SUB_00015510);
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t camera = HLE_MEM32(actor + CAMERA);
    replaying = true;
    if (latch) {
        /* Native feedback already latched; only finish the abandoned child dispatch. */
        g_esp -= 16;
        HLE_MEM32(g_esp) = IMMEDIATE_RETURN;
        HLE_MEM32(g_esp + 4) = placement->children;
        HLE_MEM32(g_esp + 8) = placement->count;
        HLE_MEM32(g_esp + 12) = 0;
        HLE_CALL_ORIGINAL(CITH_PlatformSwitchActivate);
        if (splines_started(placement)) observe(placement, true, false);
    } else {
        /* Run native switch feedback without starting the shooter's camera on this peer. */
        HLE_MEM32(actor + CAMERA) = 0;
        g_esp -= 8;
        HLE_MEM32(g_esp) = value ? (shot ? CITH_VA_000D6D7B : CITH_VA_000D6D5F) : (shot ? CITH_VA_000D6BE8 : CITH_VA_000D6BAD);
        HLE_MEM32(g_esp + 4) = actor;
        stock();
    }
    replaying = false;
    if (value && shot && placement->applied) HLE_MEM32(actor + ELAPSED) = 0;
    HLE_MEM32(actor + CAMERA) = camera;
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

static void apply_switches(bool goonamite_only)
{
    if (!current_room()) return;
    const unsigned first = goonamite_only ? ONE_SHOT_CONTACT : CONTACT;
    const unsigned last = goonamite_only ? ONE_SHOT_CONTACT : LAST_SHOOT;
    for (unsigned subtype = first; subtype <= last; ++subtype) {
        if (!supported_subtype(subtype)) continue;
        for (uint32_t actor = HLE_MEM32(SWITCH_LISTS + 4 * subtype); actor;
             actor = HLE_MEM32(actor + NEXT)) {
            Placement *placement = live_placement(actor, true);
            if (!placement || (goonamite_only && !placement->goonamite)) continue;
            const uint16_t row = desired(index_for((uint16_t)read16(actor + ID))).value;
            if (row) replay(placement, (row & 1u) != 0);
            else if (!placement->applied && placement->spline && (HLE_MEM32(actor + MODE) & 3u) == STARTED &&
                     splines_started(placement)) observe(placement, true, false);
        }
    }
}

void pal_switch_apply_goonamite(void)
{
    apply_switches(true);
}

HLE_EXPORT(CITH_PlatformSwitchUpdate)
{
    if (HLE_MEM32(g_esp) == UPDATE_RETURN) apply_switches(false);
    HLE_CALL_ORIGINAL(CITH_PlatformSwitchUpdate);
}
#else
void pal_switch_apply_goonamite(void)
{
    pal_switch_poll(current_visit, current_level, next_poll);
}

bool pal_switch_record_edge(uint16_t id, bool active_val, bool spline, bool stock_restore)
{
    if (!active) return false;
    const unsigned index = index_for(id);
    if (index == CAPACITY) return false;
    const uint16_t old = desired(index).value;
    if (replaying || stock_restore) {
        applied_rows[index].value = old;
        applied_rows[index].valid = true;
        report(replaying ? "native remote edge" : "native restore edge", id, old, 0, 0);
        return true;
    }
    if ((old & 1u) == (unsigned)active_val || old >= 0xfffe) {
        applied_rows[index].value = old;
        applied_rows[index].valid = true;
        return true;
    }
    const uint32_t start = active_val ? activation_time() : 0;
    /* A native spline can start before the shared clock, then be observed on the first update. */
    if (active_val && spline && !start) return false;
    const uint16_t revision = (uint16_t)(((old & ~1u) + 2u) | (unsigned)active_val);
    (role == HOST ? shared : pending)[index] = (Edge){revision, start};
    applied_rows[index].value = revision;
    applied_rows[index].valid = true;
    dirty = true;
    report("native local edge", id, revision, 0, 0);
    return true;
}

void pal_switch_record_local(uint16_t id, bool active_val)
{
    (void)pal_switch_record_edge(id, active_val, false, false);
}

bool pal_switch_is_replaying(void)
{
    return replaying;
}

void pal_switch_reset_room_applied(void)
{
    memset(applied_rows, 0, sizeof applied_rows);
}
#endif
