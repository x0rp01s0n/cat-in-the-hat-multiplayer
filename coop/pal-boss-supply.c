#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-boss-supply.h"
#include "pal-boss.h"
#include "pal-seat-inbox.h"
#include "pal-team.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif
#include "pal-platform.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef CITH_TARGET_PS2
static inline const PalBossSupplyStockAddrs *supply_addrs(void)
{
    return pal_boss_supply_stock_addrs();
}
static inline void *supply_ptr(uint32_t address)
{
    uint8_t *rdram = pal_boss_supply_stock_rdram();
    return (rdram && address >= 0x00100000u && address < 0x02000000u)
               ? (rdram + (address & 0x01FFFFFFu))
               : NULL;
}
static inline uint32_t read32(uint32_t address)
{
    const void *p = supply_ptr(address);
    uint32_t value = 0;
    if (p) memcpy(&value, p, sizeof value);
    return value;
}
static inline void write32(uint32_t address, uint32_t value)
{
    void *p = supply_ptr(address);
    if (p) memcpy(p, &value, sizeof value);
}
static inline uint8_t read8(uint32_t address)
{
    const uint8_t *p = (const uint8_t *)supply_ptr(address);
    return p ? *p : 0;
}
static inline void write8(uint32_t address, uint8_t value)
{
    uint8_t *p = (uint8_t *)supply_ptr(address);
    if (p) *p = value;
}
#else
#define read32(address) ((uint32_t)HLE_MEM32(address))
#define write32(address, value) (HLE_MEM32(address) = (uint32_t)(value))
#define read8(address) (*(const volatile uint8_t *)HLE_PTR(address))
#define write8(address, value) (*(volatile uint8_t *)HLE_PTR(address) = (uint8_t)(value))
#endif

enum {
    HOST = 1, GUEST = 2,
    MARKER_COUNT = 0x14, MARKER_STRIDE = 0x10, MARKER_ID = 0xC, MARKER_X = 0, MARKER_Z = 8,
    CRATE_MARKER_X = 0x40, CRATE_MARKER_Z = 0x48,
    NEXT = 0xFC, FLAGS = 0x5C, BREAK_FLAGS = 0x20002000, ATTACHMENT = 0x1B8,
#ifndef CITH_TARGET_PS2
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, SUPPLY_RETURN = CITH_VA_00061DC4,
    CRATE = CITH_VA_00262D30, DROP = CITH_VA_00262D34, SPAWN_TIMER = CITH_VA_002C6DC0,
    HP = CITH_VA_002DD89B, CAT_X = CITH_VA_002DD5B0, CAT_Z = CITH_VA_002DD5B8,
    LEVEL_INFO = CITH_VA_00291B5C, LEVEL_MARKERS = CITH_VA_0029F140,
    ACTIVE_BOXES = CITH_VA_002C4AA0, RETIRED_BOXES = CITH_VA_002C4A80,
    ACTIVE_ITEMS = CITH_VA_0029A328, RETIRED_ITEMS = CITH_VA_002985C0,
    PICKUP_RETURN = CITH_VA_000BC617, SWEEP_MOVE = CITH_VA_000BE7C9, SWEEP_UNLINK = CITH_VA_000BE7D5, SWEEP_HIDE = CITH_VA_000BE7E1,
#endif
};

#ifdef CITH_TARGET_PS2
#define LEVEL (supply_addrs()->level)
#define ROOM (supply_addrs()->room)
#define CRATE (supply_addrs()->crate)
#define DROP (supply_addrs()->drop)
#define SPAWN_TIMER (supply_addrs()->spawn_timer)
#define HP (supply_addrs()->hp)
#define CAT_X (supply_addrs()->cat_x)
#define CAT_Z (supply_addrs()->cat_z)
#define LEVEL_INFO (supply_addrs()->level_info)
#define LEVEL_MARKERS (supply_addrs()->level_markers)
#define ACTIVE_BOXES (supply_addrs()->active_boxes)
#define RETIRED_BOXES (supply_addrs()->retired_boxes)
#define ACTIVE_ITEMS (supply_addrs()->active_items)
#define RETIRED_ITEMS (supply_addrs()->retired_items)
#else
typedef struct {
    bool active, restore_hp_only, restore_cat, has_origin, want_drop, want_collect;
    uint8_t actual_hp;
    uint32_t crate, drop;
    float cat[2], origin[2], before;
} PalBossSupplyTickFrame;
#endif

enum { EMPTY, SPAWNING, INTACT, RELEASED, COLLECTED };

typedef struct {
    char tag[4];
    uint32_t visit, attempt, generation;
    uint16_t level;
    uint8_t stage, need;
    float origin[2];
} SupplyFrame;

_Static_assert(sizeof(SupplyFrame) == 28, "PAL Quinn supply wire layout");

static int role;
static uint64_t next_poll;
static uint32_t visit, attempt;
static uint16_t level;
static bool trace, remote_need, remote_break, remote_collect;
static float remote_origin[2];
static SupplyFrame local, authority, sent;
static char inbox[PATH_MAX], outbox[PATH_MAX], scratch[PATH_MAX];

#ifndef CITH_TARGET_PS2
HLE_ORIGINAL(CITH_BossSupplyTick);
HLE_ORIGINAL(CITH_CollectibleBoxRetire);
void CITH_SUB_0003C240(void);
void CITH_SUB_0003B820(void);
#endif

static bool paths(void)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        outbox[0] = 0;
    }
    if (outbox[0]) return true;
    const char *dir = getenv("CITH_SESSION_DIR");
    if (!dir || strlen(dir) + sizeof "/xbox.boss.crate.guest.tmp" > sizeof outbox) return false;
    const char *in = role == HOST ? "xbox.boss.crate.guest" : "xbox.boss.crate";
    const char *out = role == HOST ? "xbox.boss.crate" : "xbox.boss.crate.guest";
    snprintf(inbox, sizeof inbox, "%s/%s", dir, in);
    snprintf(outbox, sizeof outbox, "%s/%s", dir, out);
    snprintf(scratch, sizeof scratch, "%s/%s.tmp", dir, out);
    const char *verbose = PAL_ENV(BOX_TRACE);
    trace = verbose && !strcmp(verbose, "1");
    return true;
}

static bool stock_scope(void)
{
    return role && visit && attempt && level == read32(LEVEL) && !read32(ROOM) &&
           attempt == pal_boss_active_attempt();
}

static float reader(uint32_t address)
{
    const uint32_t bits = read32(address);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static void writer(uint32_t address, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    write32(address, bits);
}

static bool contains(uint32_t head, uint32_t actor)
{
    for (uint32_t p = read32(head); p; p = read32(p + NEXT))
        if (p == actor) return true;
    return false;
}

bool pal_boss_supply_crate(uint32_t actor)
{
    return actor && pal_boss_level(read32(LEVEL)) && actor == read32(CRATE);
}

static void transition(uint8_t stage)
{
    if (local.stage == stage) return;
    local.stage = stage;
    if (trace)
        fprintf(stderr, "coop boss crate: level=%u attempt=%u generation=%u stage=%u\n",
                level, attempt, local.generation, stage);
}

static uint8_t stock_supply_stage(uint32_t crate, uint32_t drop, float timer)
{
    if (contains(ACTIVE_ITEMS, drop)) return RELEASED;
    if (contains(ACTIVE_BOXES, crate)) return INTACT;
    return timer > 0.f ? SPAWNING : EMPTY;
}

static void stock_supply_origin(uint32_t crate, const float cat[2])
{
    memcpy(local.origin, cat, sizeof local.origin);
    const uint32_t info = read32(LEVEL_INFO), table = read32(LEVEL_MARKERS);
    if (!info || !table) return;
    const uint32_t count = read32(info + MARKER_COUNT);
    uint32_t marker[2] = {0};
    for (uint32_t i = 0; i < count && (!marker[0] || !marker[1]); ++i) {
        const uint32_t row = table + i * MARKER_STRIDE;
        const uint32_t id = read32(row + MARKER_ID);
        if (id == 1 || id == 2) marker[id - 1] = row;
    }
    if (!marker[0] || !marker[1]) return;
    /* Stock spawns at the farther of markers 1 and 2. Feed it the opposite
       marker as the Cat position to reproduce the host's choice exactly. */
    for (int i = 0; i < 2; ++i) {
        if (read32(marker[i] + MARKER_X) != read32(crate + CRATE_MARKER_X) ||
            read32(marker[i] + MARKER_Z) != read32(crate + CRATE_MARKER_Z)) continue;
        local.origin[0] = reader(marker[1 - i] + MARKER_X);
        local.origin[1] = reader(marker[1 - i] + MARKER_Z);
        break;
    }
}

void pal_boss_supply_moved(uint32_t pc, uint32_t actor, uint32_t from, uint32_t to)
{
    if (!stock_scope() || !actor) return;
#ifdef CITH_TARGET_PS2
    const bool from_pickup_collect = pc != 0u;
#else
    const bool from_pickup_collect = pc == PICKUP_RETURN;
#endif
    if (actor == read32(CRATE) && from == ACTIVE_BOXES && to == RETIRED_BOXES &&
        local.stage == INTACT && contains(ACTIVE_ITEMS, read32(DROP)))
        transition(RELEASED);
    if (actor == read32(DROP) && from == ACTIVE_ITEMS && to == RETIRED_ITEMS &&
        from_pickup_collect && local.stage == RELEASED)
        transition(COLLECTED);
}

static bool received(PalFile *file, SupplyFrame *frame)
{
    if (!file) return false;
    const bool read = pal_fread(frame, sizeof *frame, 1, file) == 1 && pal_fgetc(file) == EOF;
    pal_fclose(file);
    return read && frame->visit == visit && frame->attempt == attempt && frame->level == level &&
           frame->stage <= COLLECTED && ((frame->generation == 0) == (frame->stage == EMPTY)) &&
           isfinite(frame->origin[0]) && fabsf(frame->origin[0]) <= 1000000.f &&
           isfinite(frame->origin[1]) && fabsf(frame->origin[1]) <= 1000000.f;
}

void pal_boss_supply_poll(int seat_role, uint32_t next_visit, uint32_t next_level, uint64_t now)
{
    role = seat_role;
    const uint32_t next_attempt = pal_boss_active_attempt();
    if (!role || !next_visit || !next_attempt || !pal_boss_level(next_level) || !paths()) return;
    if (visit != next_visit || level != next_level || attempt != next_attempt) {
        visit = next_visit;
        level = (uint16_t)next_level;
        attempt = next_attempt;
        local = (SupplyFrame){.visit = visit, .attempt = attempt, .level = level};
        memcpy(local.tag, role == HOST ? "XCS1" : "XCQ1", 4);
        authority = (SupplyFrame){0};
        next_poll = now;
    }
    if (now < next_poll) return;
    next_poll = now + 35;
    SupplyFrame frame;
    if (role == HOST) {
        remote_need = remote_break = remote_collect = false;
        const unsigned first = pal_guest_inbox_first(true);
        for (unsigned seat = first; seat <= pal_guest_inbox_last(first); ++seat) {
            if (!received(pal_guest_inbox_open(inbox, seat, NULL), &frame) ||
                memcmp(frame.tag, "XCQ1", 4) || frame.need > 1 || frame.generation != local.generation)
                continue;
            if (frame.need && !remote_need && (local.stage != COLLECTED || frame.stage == COLLECTED)) {
                remote_need = true;
                memcpy(remote_origin, frame.origin, sizeof remote_origin);
            }
            if (frame.stage >= RELEASED) remote_break = true;
            if (frame.stage == COLLECTED) remote_collect = true;
        }
    } else {
        if (received(pal_fopen(inbox, "rb"), &frame) && !memcmp(frame.tag, "XCS1", 4) && !frame.need &&
            (frame.generation > authority.generation ||
             (frame.generation == authority.generation && frame.stage >= authority.stage)))
            authority = frame;
        local.need = !read8(HP) && !pal_team_hold_cat(level, 0);
        local.origin[0] = local.need ? reader(CAT_X) : 0.f;
        local.origin[1] = local.need ? reader(CAT_Z) : 0.f;
    }
    if (!memcmp(&local, &sent, sizeof local)) return;
    PalFile *file = pal_fopen(scratch, "wb");
    if (!file) return;
    const bool written = pal_fwrite(&local, sizeof local, 1, file) == 1;
    if (pal_fclose(file) == 0 && written && pal_replace_file(scratch, outbox)) sent = local;
}

#ifndef CITH_TARGET_PS2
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

static void retire_drop(uint32_t actor)
{
    /* Retire the existing stock pickup without giving this peer a second heal. */
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t move[] = {actor, ACTIVE_ITEMS, RETIRED_ITEMS};
    if (!call_stock(hle_original_CITH_CollectibleBoxRetire, SWEEP_MOVE, move, 3)) {
        const uint32_t attachment = HLE_MEM32(actor + ATTACHMENT);
        if (attachment) HLE_MEM32(attachment + 0x1C) &= ~8u;
        call_stock(CITH_SUB_0003C240, SWEEP_UNLINK, &actor, 1);
        call_stock(CITH_SUB_0003B820, SWEEP_HIDE, &actor, 1);
    }
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}
#else
static void retire_drop(uint32_t actor)
{
    pal_boss_supply_stock_retire_drop(actor);
}
#endif

static void supply_tick_pre(PalBossSupplyTickFrame *st)
{
    memset(st, 0, sizeof *st);
    const uint32_t crate = read32(CRATE), drop = read32(DROP);
    if (!crate || !drop) return;

    const uint8_t actual_hp = read8(HP);
    st->actual_hp = actual_hp;
    st->crate = crate;
    st->drop = drop;
    if (!stock_scope()) {
        /* Guests must not select a different marker on the opening frame. */
        if (role == GUEST && !actual_hp && pal_boss_level(read32(LEVEL)) && !read32(ROOM)) {
            write8(HP, 1);
            st->restore_hp_only = true;
        }
        return;
    }

    st->active = true;
    const float cat[] = {reader(CAT_X), reader(CAT_Z)};
    memcpy(st->cat, cat, sizeof st->cat);
    const float *origin = NULL;
    const float before = reader(SPAWN_TIMER);
    st->before = before;
    bool want_drop, want_collect;
    if (role == HOST) {
        /* Stock can start a refill on the last intro frame, before the next
           Co-op poll marks the attempt active. Reuse its selected marker. */
        if (local.stage == EMPTY) {
            const uint8_t stock = stock_supply_stage(crate, drop, before);
            if (stock != EMPTY) {
                ++local.generation;
                stock_supply_origin(crate, cat);
                transition(stock);
            }
        }
        if (!actual_hp && !pal_team_hold_cat(level, 0)) origin = cat;
        else if (remote_need) origin = remote_origin;
        want_drop = remote_break;
        want_collect = remote_collect;
    } else {
        const bool newer = authority.generation > local.generation;
        const bool draining_old = newer && local.stage != EMPTY && local.stage != COLLECTED;
        if (newer && (local.stage == EMPTY || local.stage == COLLECTED)) {
            if (authority.stage == COLLECTED) {
                local.generation = authority.generation;
                transition(COLLECTED);
            }
            else origin = authority.origin;
        }
        want_drop = draining_old || authority.stage >= RELEASED;
        want_collect = draining_old || authority.stage == COLLECTED;
        if (local.stage == SPAWNING && before > 0.f && (newer || authority.stage >= INTACT))
            writer(SPAWN_TIMER, .000001f);
    }

    /* Supply reads health and position to choose a marker. Restore both before
       the next stock call, so remote supply requests do not move or heal the Cat. */
    write8(HP, origin ? 0 : (actual_hp ? actual_hp : 1));
    if (origin && origin != cat && before <= 0.f) {
        writer(CAT_X, origin[0]);
        writer(CAT_Z, origin[1]);
        st->restore_cat = true;
    }
    if (origin) {
        st->has_origin = true;
        memcpy(st->origin, origin, sizeof st->origin);
    }
    st->want_drop = want_drop;
    st->want_collect = want_collect;
}

static void supply_tick_post(const PalBossSupplyTickFrame *st)
{
    if (st->restore_hp_only) {
        write8(HP, st->actual_hp);
        return;
    }
    if (!st->active) return;

    write8(HP, st->actual_hp);
    if (st->restore_cat) {
        writer(CAT_X, st->cat[0]);
        writer(CAT_Z, st->cat[1]);
    }

    bool want_drop = st->want_drop, want_collect = st->want_collect;
    if (st->has_origin && st->before <= 0.f && reader(SPAWN_TIMER) > 0.f) {
        if (role == HOST) {
            ++local.generation;
            memcpy(local.origin, st->origin, sizeof local.origin);
            want_drop = want_collect = false;
        } else local.generation = authority.generation;
        transition(SPAWNING);
    }
    const uint32_t crate = st->crate, drop = st->drop;
    if (local.stage == SPAWNING && contains(ACTIVE_BOXES, crate)) transition(INTACT);
    if (want_drop && local.stage == INTACT) write32(crate + FLAGS, read32(crate + FLAGS) | BREAK_FLAGS);
    if (want_collect && local.stage == RELEASED && contains(ACTIVE_ITEMS, drop)) {
        retire_drop(drop);
        if (contains(RETIRED_ITEMS, drop)) transition(COLLECTED);
    }
}

#ifndef CITH_TARGET_PS2
HLE_EXPORT(CITH_BossSupplyTick)
{
    if (read32(g_esp) != SUPPLY_RETURN) {
        HLE_CALL_ORIGINAL(CITH_BossSupplyTick);
        return;
    }
    PalBossSupplyTickFrame st;
    supply_tick_pre(&st);
    HLE_CALL_ORIGINAL(CITH_BossSupplyTick);
    supply_tick_post(&st);
}
#else
void pal_boss_supply_tick_pre(PalBossSupplyTickFrame *st) { supply_tick_pre(st); }
void pal_boss_supply_tick_post(const PalBossSupplyTickFrame *st) { supply_tick_post(st); }
#endif
