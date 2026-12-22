#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-key.h"
#include "pal-env.h"
#include "pal-seat-inbox.h"
#include "pal-team.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif
#include "pal-platform.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CITH_TARGET_PS2
HLE_ORIGINAL(CITH_ThingDropKey);
HLE_ORIGINAL(CITH_ThingInit);
#endif

enum {
    HOST = 1, GUEST = 2,
    LEVEL_COUNT = 47, COLORS = 15,
    ACQUIRED = 0, INSERTED = 1, KEY_STATES = 2,
    ROOM_COUNT = 8,
#ifndef CITH_TARGET_PS2
    PLAY_MODE = CITH_VA_00262BD8, ATTRACT_MODE = 3, LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C,
    INSERT_RETURN = CITH_VA_0009EF34, COLLECT_RETURN = CITH_VA_000BDE3D,
    STOCK_ACQUIRED = CITH_VA_002CE290, STOCK_INSERTED = CITH_VA_002CE292,
    RECORD_SIZE = 16, IDS_PER_ROOM = 0x200, LEVEL_BITS = CITH_VA_002CE578,
    ENEMIES = CITH_VA_00318BA4, PICKUPS = CITH_VA_0029A328, RETIRED = CITH_VA_002985C0,
    KIND = 0x50, SUBTYPE = 0x52, PLACEMENT = 0x54, NEXT = 0xFC, ATTACHED = 0x1B8,
    THING_CHILD = 0x24C, MOVER = 0x1D4, PHASE = 0x1DC, THING_DISABLED = 5, THING_HIT_RETURN = CITH_VA_0001B153,
    DROP_ARCS = CITH_VA_00262FE0, ARC_PREV = 0x34, ARC_NEXT = 0x38,
    DOOR_LOCKS = CITH_VA_002ACB20, DOOR_KEYS = CITH_VA_002ACB30, ACTOR_FLAGS = 0x56,
#endif
};

/* visit/wipe: the host's checkpoint stamp (pal_team_checkpoint_mark); zero from guests. */
typedef struct {
    char tag[4];
    uint32_t visit, wipe;
    uint8_t key[KEY_STATES][LEVEL_COUNT], reserved[2];
} KeyWire;

typedef struct {
    uint32_t visit;
    uint8_t level, rooms[ROOM_COUNT], reserved[3];
} KeyDrops;

_Static_assert(sizeof(KeyWire) == 108, "PAL colored key wire layout");
_Static_assert(sizeof(KeyDrops) == 16, "PAL Thing key drop layout");

static int role = -1;
static bool trace;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];
static uint64_t next_poll;
static uint8_t pending[KEY_STATES][LEVEL_COUNT], sent[KEY_STATES][LEVEL_COUNT];
static KeyDrops drops, sent_drops;
static uint32_t sent_visit, sent_wipe;

void __real_sub_00048E10(void);
void __real_sub_00048E80(void);
void CITH_SUB_0008D370(void);
void CITH_SUB_0003C240(void);
void CITH_SUB_0003B820(void);
void CITH_SUB_0003C6C0(void);
void CITH_SUB_0003BCA0(void);

static bool path(char result[PATH_MAX], const char *dir, const char *name)
{
    const int n = snprintf(result, PATH_MAX, "%s/%s", dir, name);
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
        const char *verbose = PAL_ENV(KEY_TRACE);
        role = 0;
        trace = verbose && strcmp(verbose, "1") == 0;
        if (strcmp(slot, "1") == 0 || strcmp(slot, "2") == 0) {
            const bool host = *slot == '1';
            if (path(incoming, dir, host ? "xbox.key.guest" : "xbox.key.host") &&
                path(outgoing, dir, host ? "xbox.key.host" : "xbox.key.guest") &&
                path(temporary, dir, host ? "xbox.key.host.tmp" : "xbox.key.guest.tmp"))
                role = host ? HOST : GUEST;
        }
    }
    return role != 0
#ifndef CITH_TARGET_PS2
        && HLE_MEM32(PLAY_MODE) != ATTRACT_MODE;
#else
        && pal_key_stock_active(NULL, NULL);
#endif
}

static bool key_level(uint32_t level)
{
    /* Stock's gate queries the primary and continuation record, not the bonus record. */
    return level >= 3 && level < LEVEL_COUNT && level % 3 != 2;
}

#ifndef CITH_TARGET_PS2
static uint8_t stock_keys(unsigned state, uint32_t level)
{
    const uint32_t field = state == ACQUIRED ? STOCK_ACQUIRED : STOCK_INSERTED;
    return *(const uint8_t *)HLE_PTR(field + RECORD_SIZE * level) & COLORS;
}
#else
static uint8_t last_seen[KEY_STATES][LEVEL_COUNT];
static bool reseed_seen;

static uint8_t stock_keys(unsigned state, uint32_t level)
{
    uint8_t bits[KEY_STATES][LEVEL_COUNT];
    pal_key_stock_read_bits(bits);
    return bits[state][level] & COLORS;
}
#endif

static uint8_t collected_colors(unsigned level)
{
    const unsigned base = level - level % 3;
    return stock_keys(ACQUIRED, base) | stock_keys(ACQUIRED, base + 1) |
           stock_keys(INSERTED, base) | stock_keys(INSERTED, base + 1);
}

#ifndef CITH_TARGET_PS2
static uint16_t *actor_word(uint32_t actor, unsigned field) { return HLE_PTR(actor + field); }

static bool is_thing(uint32_t actor)
{
    return actor && *actor_word(actor, KIND) == 10 &&
           (*actor_word(actor, SUBTYPE) == 18 || *actor_word(actor, SUBTYPE) == 19);
}

static unsigned color(uint32_t actor, unsigned kind, unsigned first_subtype, unsigned room)
{
    const unsigned id = *actor_word(actor, PLACEMENT), subtype = *actor_word(actor, SUBTYPE);
    if (*actor_word(actor, KIND) != kind || (id & 15u) != room || id < 16 ||
        (id >> 4) >= IDS_PER_ROOM || subtype < first_subtype || subtype >= first_subtype + 4) return 0;
    return 1u << (subtype - first_subtype);
}

static unsigned held_colors(uint32_t thing, unsigned room)
{
    unsigned mask = 0;
    for (uint32_t key = HLE_MEM32(thing + THING_CHILD); key; key = HLE_MEM32(key + NEXT))
        mask |= color(key, 10, 26, room);
    return mask;
}

HLE_EXPORT(CITH_ThingDropKey)
{
    const uint32_t thing = HLE_ARG(0), level = HLE_MEM32(LEVEL), room = HLE_MEM32(ROOM);
    unsigned before = 0;
    if (HLE_MEM32(g_esp) == THING_HIT_RETURN && drops.visit && drops.level == level && room < ROOM_COUNT &&
        enabled() && is_thing(thing) && *actor_word(thing, PHASE) != THING_DISABLED)
        before = held_colors(thing, room);
    HLE_CALL_ORIGINAL(CITH_ThingDropKey);
    if (!before) return;
    const uint8_t released = before & ~held_colors(thing, room);
    drops.rooms[room] |= released;
    if (released && trace)
        fprintf(stderr, "coop key: local drop level=%u room=%u mask=0x%x\n", level, room, released);
}

static void call_cdecl(void (*fn)(void), unsigned count, const uint32_t args[])
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= 4 * (count + 1);
    HLE_MEM32(g_esp) = 0;
    for (unsigned i = 0; i < count; ++i) HLE_MEM32(g_esp + 4 * (i + 1)) = args[i];
    fn();
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
}

static void mark_placement(unsigned level, uint32_t key)
{
    const unsigned id = *actor_word(key, PLACEMENT), slot = (id & 15u) * IDS_PER_ROOM + (id >> 4);
    uint8_t *saved = HLE_PTR(LEVEL_BITS + level * 0x400 + slot / 4u);
    *saved |= 1u << (2u * (slot % 4u));
}

HLE_EXPORT(CITH_ThingInit)
{
    const uint32_t thing = HLE_ARG(0), level = HLE_MEM32(LEVEL), room = HLE_MEM32(ROOM);
    if (thing && key_level(level) && room < ROOM_COUNT && enabled()) {
        const unsigned collected = collected_colors(level);
        for (uint32_t key = HLE_MEM32(thing + THING_CHILD); key; key = HLE_MEM32(key + NEXT))
            if (color(key, 0, 8, room) & collected) mark_placement(level, key);
    }
    HLE_CALL_ORIGINAL(CITH_ThingInit);
}

static void cancel_drop_arc(uint32_t key)
{
    /* A recently dropped key can still be in the separate stock ballistic list. */
    for (uint32_t arc = HLE_MEM32(DROP_ARCS); arc; arc = HLE_MEM32(arc + ARC_NEXT)) {
        if (HLE_MEM32(arc) != key) continue;
        const uint32_t previous = HLE_MEM32(arc + ARC_PREV), next = HLE_MEM32(arc + ARC_NEXT);
        if (previous) HLE_MEM32(previous + ARC_NEXT) = next;
        else HLE_MEM32(DROP_ARCS) = next;
        if (next) HLE_MEM32(next + ARC_PREV) = previous;
        HLE_MEM32(arc) = HLE_MEM32(arc + ARC_PREV) = HLE_MEM32(arc + ARC_NEXT) = 0;
        return;
    }
}

static void project_door_keys(unsigned level)
{
    const unsigned base = level - level % 3;
    const unsigned inserted = stock_keys(INSERTED, base) | stock_keys(INSERTED, base + 1);
    if (!inserted) return;
    /* Mirror sub_0009EDD0: show inserted door key actors and hide empty lock actors
     * when a peer inserted keys while we were already standing in the bonus-door room. */
    for (unsigned k = 0; k < 4; ++k) {
        if (!(inserted & (1u << k))) continue;
        const uint32_t key_in_door = HLE_MEM32(DOOR_KEYS + 4u * k);
        const uint32_t lock = HLE_MEM32(DOOR_LOCKS + 4u * k);
        if (key_in_door && (*actor_word(key_in_door, ACTOR_FLAGS) & 1u)) {
            *actor_word(key_in_door, ACTOR_FLAGS) &= (uint16_t)~1u;
            if (lock) memcpy(HLE_PTR(key_in_door + 0x40), HLE_PTR(lock + 0x40), 16);
            call_cdecl(CITH_SUB_0003C6C0, 1, &key_in_door);
            call_cdecl(CITH_SUB_0003BCA0, 1, &key_in_door);
        }
        if (lock && !(*actor_word(lock, ACTOR_FLAGS) & 1u)) {
            *actor_word(lock, ACTOR_FLAGS) |= 1u;
            HLE_MEM32(lock + 0x1A0) = 0;
            HLE_MEM32(lock + 0x1A4) = 0;
        }
    }
}

static void project_keys(unsigned level, unsigned room)
{
    const unsigned collected = collected_colors(level), dropped = drops.rooms[room] & ~collected;
    if (!collected && !dropped) return;
    project_door_keys(level);
    for (uint32_t thing = HLE_MEM32(ENEMIES); thing; thing = HLE_MEM32(thing + NEXT)) {
        if (!is_thing(thing) || !HLE_MEM32(thing + MOVER)) continue;
        const unsigned held = held_colors(thing, room);
        if (held & collected) {
            /* On a loaded Thing, restore the original child type so stock init can retire it. */
            for (uint32_t key = HLE_MEM32(thing + THING_CHILD); key; key = HLE_MEM32(key + NEXT)) {
                if (!(color(key, 10, 26, room) & collected)) continue;
                mark_placement(level, key);
                call_cdecl(CITH_SUB_0003C240, 1, &key);
                call_cdecl(CITH_SUB_0003B820, 1, &key);
                *actor_word(key, KIND) = 0;
                *actor_word(key, SUBTYPE) -= 18;
            }
            call_cdecl(hle_CITH_ThingInit, 1, &thing);
        }
        if ((held & dropped) && *actor_word(thing, PHASE) != THING_DISABLED) {
            call_cdecl(hle_CITH_ThingDropKey, 1, &thing);
            if (trace && !(dropped & held_colors(thing, room)))
                fprintf(stderr, "coop key: mirrored drop level=%u room=%u mask=0x%x\n", level, room, held & dropped);
        }
    }
    for (uint32_t key = HLE_MEM32(PICKUPS), next; key; key = next) {
        next = HLE_MEM32(key + NEXT);
        if (!(color(key, 0, 8, room) & collected)) continue;
        mark_placement(level, key);
        cancel_drop_arc(key);
        const uint32_t attached = HLE_MEM32(key + ATTACHED);
        if (attached) HLE_MEM32(attached + 0x1C) &= ~8u;
        call_cdecl(CITH_SUB_0008D370, 3, (const uint32_t[]){key, PICKUPS, RETIRED});
        call_cdecl(CITH_SUB_0003C240, 1, &key);
        call_cdecl(CITH_SUB_0003B820, 1, &key);
    }
}
#endif

static void report(const char *event, unsigned state, unsigned seat, uint32_t level, uint8_t mask)
{
    if (trace)
        fprintf(stderr, "coop key: %s seat=%u level=%u mask=0x%x state=%s\n", event, seat, level, mask,
                state == ACQUIRED ? "acquired" : "inserted");
}

#ifndef CITH_TARGET_PS2
static void stock_mutate(unsigned state)
{
    if (state == ACQUIRED) __real_sub_00048E80();
    else __real_sub_00048E10();
}

static void observe_stock(unsigned state, bool accepted)
{
    const uint32_t level = HLE_ARG(0);
    const bool earned = accepted && key_level(level) && enabled();
    const uint8_t before = earned ? stock_keys(state, level) : 0;
    stock_mutate(state);
    if (!earned) return;
    const uint8_t added = stock_keys(state, level) & ~before;
    if (!added) return;
    if (role == GUEST) pending[state][level] |= added;
    report("local", state, pal_session_seat((unsigned)role), level, added);
}

void __wrap_sub_00048E10(void)
{
    observe_stock(INSERTED, HLE_MEM32(g_esp) == INSERT_RETURN);
}

void __wrap_sub_00048E80(void)
{
    const uint32_t caller = HLE_MEM32(g_esp);
    const bool key_color = caller == CITH_VA_000BDBD9 || caller == CITH_VA_000BDC0A || caller == CITH_VA_000BDC39 || caller == CITH_VA_000BDC67;
    /* The other owner of this award routine is the stock give-all-keys helper. */
    observe_stock(ACQUIRED, key_color && HLE_MEM32(g_ebp + 4) == COLLECT_RETURN);
}

static void stock_add(unsigned state, uint32_t level, uint8_t mask)
{
    const struct recomp_cpu cpu = g_cpu;
    g_esp -= 12;
    HLE_MEM32(g_esp) = 0;
    HLE_MEM32(g_esp + 4) = level;
    HLE_MEM32(g_esp + 8) = mask;
    stock_mutate(state);
    g_cpu = cpu;
}
#else
static void stock_add(unsigned state, uint32_t level, uint8_t mask)
{
    uint8_t delta[KEY_STATES][LEVEL_COUNT];
    memset(delta, 0, sizeof delta);
    delta[state][level] = mask & COLORS;
    pal_key_stock_write_bits(delta);
    last_seen[state][level] |= mask & COLORS;
}
#endif

static void receive(unsigned seat)
{
    PalFile *file = pal_guest_inbox_open(incoming, seat, NULL);
    if (!file) return;
    KeyWire wire;
    const bool read = pal_fread(&wire, sizeof(wire), 1, file) == 1;
    KeyDrops reported;
    const bool has_drops = read && pal_fread(&reported, sizeof reported, 1, file) == 1;
    pal_fclose(file);
    if (!read || memcmp(wire.tag, role == HOST ? "XKG2" : "XKH2", sizeof(wire.tag))) return;
    /* After a team wipe the host's ledger counts only once it comes from the host's loaded checkpoint.
       On the host, drop delayed pre-wipe guest reports so they cannot resurrect keys. */
    if (role == HOST) {
        if (pal_team_guest_checkpoint_stale(wire.visit, wire.wipe)) return;
    } else if (!pal_team_host_checkpoint_ready(wire.visit, wire.wipe)) {
        return;
    }

    for (unsigned state = 0; state < KEY_STATES; ++state) {
        for (unsigned level = 3; level < LEVEL_COUNT; ++level) {
            if (!wire.key[state][level] || !key_level(level)) continue;
            const unsigned base = level - level % 3;
            const uint8_t mask = wire.key[state][level] & COLORS;
            if (role == GUEST) {
                /* The host may already hold this color in the other stock variant. */
                pending[state][base] &= ~mask;
                pending[state][base + 1] &= ~mask;
            }
            const uint8_t added = mask & ~(stock_keys(state, base) | stock_keys(state, base + 1));
            if (!added) continue;
            stock_add(state, level, added);
            report(role == HOST ? "host accepted guest" : "guest received host", state,
                   seat ? seat : (role == HOST ? GUEST : HOST), level, added);
        }
    }
    if (has_drops && drops.visit && reported.visit == drops.visit && reported.level == drops.level)
        for (unsigned room = 0; room < ROOM_COUNT; ++room) drops.rooms[room] |= reported.rooms[room] & COLORS;
}

static void publish(void)
{
    KeyWire wire = {0};
    if (role == HOST) {
        /* Read the real host save ledger so late joiners also see previously saved keys. */
        for (unsigned state = 0; state < KEY_STATES; ++state)
            for (unsigned level = 3; level < LEVEL_COUNT; ++level)
                if (key_level(level)) wire.key[state][level] = stock_keys(state, level);
    } else memcpy(wire.key, pending, sizeof(wire.key));
    pal_team_checkpoint_mark(&wire.visit, &wire.wipe);
    if (!memcmp(sent, wire.key, sizeof(sent)) && !memcmp(&sent_drops, &drops, sizeof drops) &&
        sent_visit == wire.visit && sent_wipe == wire.wipe) return;

    memcpy(wire.tag, role == HOST ? "XKH2" : "XKG2", sizeof(wire.tag));
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const bool written = pal_fwrite(&wire, sizeof(wire), 1, file) == 1 && pal_fwrite(&drops, sizeof drops, 1, file) == 1;
    if (pal_fclose(file) == 0 && written && pal_replace_file(temporary, outgoing)) {
        memcpy(sent, wire.key, sizeof(sent));
        sent_drops = drops;
        sent_visit = wire.visit;
        sent_wipe = wire.wipe;
    }
}

void pal_key_poll(uint32_t visit, uint64_t now_ms)
{
    if (!enabled()) return;
#ifndef CITH_TARGET_PS2
    const uint32_t level = HLE_MEM32(LEVEL), room = HLE_MEM32(ROOM);
#else
    uint32_t level = 0, room = 0;
    if (!pal_key_stock_active(&level, &room)) return;
#endif
    if (visit && key_level(level) && (drops.visit != visit || drops.level != level)) {
        drops = (KeyDrops){.visit = visit, .level = (uint8_t)level};
#ifdef CITH_TARGET_PS2
        pal_key_stock_read_bits(last_seen);
#endif
        next_poll = 0;
    }
#ifdef CITH_TARGET_PS2
    if (reseed_seen) {
        /* A checkpoint restore shrank the ledger; later pickups must count as new again. */
        pal_key_stock_read_bits(last_seen);
        reseed_seen = false;
    }
#endif
    if (now_ms < next_poll) return;
    next_poll = now_ms + 50;
    const unsigned first = pal_guest_inbox_first(role == HOST);
    for (unsigned seat = first; seat <= pal_guest_inbox_last(first); ++seat) receive(seat);
    if (visit && visit == drops.visit && level == drops.level && room < ROOM_COUNT) {
#ifndef CITH_TARGET_PS2
        project_keys(level, room);
#else
        const unsigned base = level - level % 3;
        const uint8_t collected = collected_colors(level);
        const uint8_t inserted = stock_keys(INSERTED, base) | stock_keys(INSERTED, base + 1);
        const uint8_t dropped = drops.rooms[room] & (uint8_t)~collected;
        pal_key_stock_project_scene(level, room, collected, inserted, dropped);
#endif
    }
    publish();
}

#ifdef CITH_TARGET_PS2
void pal_key_record_local_change(void)
{
    if (!enabled()) return;
    uint8_t cur[KEY_STATES][LEVEL_COUNT];
    pal_key_stock_read_bits(cur);
    bool changed = false;
    for (unsigned state = 0; state < KEY_STATES; ++state) {
        for (uint32_t level = 3; level < LEVEL_COUNT; ++level) {
            if (!key_level(level)) continue;
            const uint8_t added = cur[state][level] & (uint8_t)~last_seen[state][level];
            if (!added) continue;
            if (role == GUEST) pending[state][level] |= added;
            report("local", state, pal_session_seat((unsigned)role), level, added);
            last_seen[state][level] = cur[state][level];
            changed = true;
        }
    }
    if (changed) publish();
}

void pal_key_record_thing_drop(uint32_t level, uint32_t room, uint8_t released)
{
    /* PS2 THING_Hit is the Xbox hit path and ThingDropKey in one: only the colors it really released count. */
    released &= COLORS;
    if (!enabled() || !released || !drops.visit || drops.level != level || room >= ROOM_COUNT) return;
    drops.rooms[room] |= released;
    if (trace) fprintf(stderr, "coop key: local drop level=%u room=%u mask=0x%x\n", level, room, released);
}

uint8_t pal_key_collected_colors(uint32_t level)
{
    return enabled() && key_level(level) ? collected_colors(level) : 0;
}
#endif

void pal_key_team_wipe(void)
{
    /* A guest's reports and its copy of the host's ledger are from before the wipe; the host's checkpoint
       replaces both. */
    if (!enabled() || role != GUEST) return;
    memset(pending, 0, sizeof pending);
    memset(drops.rooms, 0, sizeof drops.rooms);
    fprintf(stderr, "coop key: team wipe, waiting for the host's checkpoint\n");
}

void pal_key_checkpoint_loaded(void)
{
    /* Stock copies the restart snapshot back right after this, so the original game forgets every key taken or
       inserted after the checkpoint, and Things hold their keys again. On the host that ledger, stamped by the
       next publish, is everyone's. */
    if (!enabled()) return;
    memset(drops.rooms, 0, sizeof drops.rooms);
#ifdef CITH_TARGET_PS2
    reseed_seen = true; /* The next poll runs after the copy. */
#endif
    if (role == HOST) fprintf(stderr, "coop key: host checkpoint loaded\n");
}
