#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#include "hle.h"
#endif
#include "pal-env.h"
#include "pal-bonus-session.h"
#include "pal-bonus-stock.h"
#include "pal-bonus-sync.h"
#include "pal-seat-inbox.h"
#include "pal-platform.h"

#include <string.h>

enum {
    HOST = 1, HOUSE = 1,
#ifndef CITH_TARGET_PS2
    CURRENT_LEVEL = CITH_VA_00262F90, REQUESTED_LEVEL = CITH_VA_00262F20,
    EXIT_STATE = CITH_VA_002A0070, BONUS_LOAD = 3, RETURN_LEVEL = CITH_VA_002CE280, GEM_LEDGER = CITH_VA_002CE28C,
#endif
    CHASE_PREDICT_MS = 500, CHASE_RATE_SAMPLE_MS = 175,
};

#define CHASE_RUNNING (1u << 30)
#define CHASE_RELEASED (1u << 31)
#define CHASE_AT_GATE (1u << 29)
#define CHASE_TIME_MASK (CHASE_AT_GATE - 1)

typedef struct { char tag[4]; PalBonusSnapshot attempt; } HostWire;
typedef struct { char tag[4]; uint32_t visit, attempt; } StartWire;
typedef struct { char tag[4]; uint32_t visit, attempt, clock; } ChaseWire;
typedef struct {
    char tag[4];
    uint32_t visit, attempt, serial;
    uint8_t parent, room, marker, bonus, event, reserved[3];
} GuestWire;

_Static_assert(sizeof(HostWire) == 20 && sizeof(StartWire) == 12 &&
               sizeof(ChaseWire) == 16 && sizeof(GuestWire) == 24, "bonus wire layout");

static PalBonusState host_state;
static PalBonusSnapshot remote;
static StartWire started, local_ready;
static ChaseWire chase;
static uint32_t sent_clock;
static uint8_t ready_seats;
static bool chase_sent, chase_advanced, chase_waiting_for_running;
static double chase_seconds;
static float chase_rate = 1.0f;
static uint64_t armed_scope, chase_received, chase_now;
static uint64_t generations[PAL_BONUS_SEATS], next_poll;
static unsigned role, seat, seen_visit, seen_level, serial;
static unsigned stock_attempt, stock_bonus, returned_attempt;
static bool local_failed, waiting_reload, saw_loading, dirty, enabled;
static char host_file[PATH_MAX], guest_file[PATH_MAX], start_file[PATH_MAX], temp_file[PATH_MAX];
static char chase_file[PATH_MAX], ready_file[PATH_MAX];
static GuestWire outgoing;

static unsigned base_level(unsigned level) { return level - level % 3; }

static bool make_path(char path[PATH_MAX], const char *dir, const char *name)
{
    int n = snprintf(path, PATH_MAX, "%s/%s", dir, name);
    return n > 0 && n < PATH_MAX;
}

static bool setup(unsigned mode)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        role = 0;
        enabled = false;
    }
    if (role) return enabled;
    if (!mode) return false;
    role = mode;
    const char *dir = getenv("CITH_SESSION_DIR");
    seat = pal_session_seat(0);
    enabled = dir && *dir && seat && !PAL_ENV(BONUS_REFERENCE) &&
        make_path(host_file, dir, "xbox.bonus.host") &&
        make_path(guest_file, dir, "xbox.bonus.guest") &&
        make_path(start_file, dir, "xbox.bonus.start") &&
        make_path(chase_file, dir, "xbox.bonus.clock") &&
        make_path(ready_file, dir, "xbox.bonus.ready") &&
        make_path(temp_file, dir, "xbox.bonus.tmp");
    return enabled;
}

static const PalBonusSnapshot *current(void)
{
    return role == HOST ? &host_state.snapshot : &remote;
}

static unsigned stock_level(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(CURRENT_LEVEL);
#else
    return pal_bonus_sync_stock_level();
#endif
}

static bool stock_gem(unsigned level)
{
#ifndef CITH_TARGET_PS2
    uint16_t value;
    memcpy(&value, HLE_PTR(GEM_LEDGER + 16 * level), sizeof value);
    return value != 0;
#else
    return pal_bonus_sync_stock_has_gem(level);
#endif
}

static void award(unsigned bonus)
{
#ifndef CITH_TARGET_PS2
    const uint16_t collected = 1;
    if (!stock_gem(bonus))
        memcpy(HLE_PTR(GEM_LEDGER + 16 * bonus), &collected, sizeof collected);
#else
    pal_bonus_sync_stock_award_gem(bonus);
#endif
}

static bool valid_scope(unsigned bonus, unsigned parent, unsigned room)
{
    return pal_is_bonus_level(bonus) && parent >= 3 && parent % 3 != 2 &&
        base_level(parent) + 2 == bonus && room < 8;
}

static bool write_record(const char *target, const void *record, size_t size)
{
    PalFile *file = pal_fopen(temp_file, "wb");
    if (!file) return false;
    bool written = pal_fwrite(record, size, 1, file) == 1;
    return pal_fclose(file) == 0 && written && pal_replace_file(temp_file, target);
}

static bool read_record(PalFile *file, void *record, size_t size)
{
    if (!file) return false;
    bool read = pal_fread(record, size, 1, file) == 1;
    pal_fclose(file);
    return read;
}

static void submit(unsigned source, PalBonusReport report)
{
    if (!valid_scope(report.bonus_level, report.parent_level, report.parent_room)) return;
    if (report.event == PAL_BONUS_ENTER) {
        if (host_state.snapshot.phase == PAL_BONUS_PLAYING || report.visit != seen_visit ||
            base_level(report.parent_level) != base_level(seen_level) ||
            base_level(report.parent_level) != base_level(stock_level()) ||
            pal_is_bonus_level(stock_level())) return;
        if (host_state.snapshot.visit == report.visit && host_state.snapshot.phase != PAL_BONUS_IDLE)
            return;
        if (pal_bonus_scope(&host_state, report.visit, report.parent_level, stock_gem(report.bonus_level)))
            dirty = true;
        /* A fresh guest may not have received an earlier attempt's terminal snapshot. */
        report.attempt = host_state.snapshot.attempt;
    }
    if (pal_bonus_submit(&host_state, source, &report)) {
        dirty = true;
        fprintf(stderr, "coop bonus sync: seat=%u event=%u level=%u attempt=%u active=%u failed=%u phase=%u\n",
                source, report.event, report.bonus_level, host_state.snapshot.attempt,
                host_state.snapshot.active, host_state.snapshot.failed, host_state.snapshot.phase);
    }
}

static void send_event(unsigned event, unsigned bonus, unsigned parent, unsigned room, unsigned marker)
{
    const PalBonusSnapshot *attempt = current();
    const PalBonusReport report = {
        .visit = event == PAL_BONUS_ENTER ? seen_visit : attempt->visit,
        .attempt = attempt->attempt, .serial = ++serial,
        .parent_level = parent, .parent_room = room, .return_marker = marker, .bonus_level = bonus, .event = event,
    };
    if (role == HOST) submit(HOST, report);
    else {
        outgoing = (GuestWire){{'X','B','N','G'}, report.visit, report.attempt, report.serial,
                               parent, room, marker, bonus, event, {0}};
        dirty = true;
    }
}

static void event_for_current(unsigned event)
{
    const PalBonusSnapshot *a = current();
    send_event(event, a->bonus_level, a->parent_level, a->parent_room, a->return_marker);
}

void pal_bonus_world(unsigned mode, unsigned visit, unsigned level)
{
    if (setup(mode) && visit && level >= 3 && level <= 31 && !pal_is_bonus_level(level)) {
        seen_visit = visit;
        seen_level = level;
        if (mode == HOST && !host_state.snapshot.active)
            pal_bonus_members(&host_state, 1);
    }
}

void pal_bonus_entry(unsigned bonus, unsigned parent, unsigned room, unsigned marker)
{
    if (enabled && seen_visit && base_level(seen_level) == base_level(parent) && valid_scope(bonus, parent, room))
        send_event(PAL_BONUS_ENTER, bonus, parent, room, marker);
}

bool pal_bonus_active(void)
{
    const PalBonusSnapshot *a = current();
    return enabled && a->phase != PAL_BONUS_IDLE && stock_level() == a->bonus_level;
}

static bool intro_attempt_active(void)
{
    const PalBonusSnapshot *a = current();
    return pal_bonus_active() && a->phase == PAL_BONUS_PLAYING && stock_attempt == a->attempt && !waiting_reload;
}

void pal_bonus_intro_finished(void)
{
    const PalBonusSnapshot *a = current();
    if (role != HOST || !intro_attempt_active() || (a->visit == started.visit && a->attempt == started.attempt)) return;
    const StartWire start = {{'X','B','S','T'}, a->visit, a->attempt};
    if (write_record(start_file, &start, sizeof start)) {
        started = start;
        fprintf(stderr, "coop bonus sync: host started level=%u attempt=%u\n", a->bonus_level, a->attempt);
    }
}

bool pal_bonus_host_started(void)
{
    return role != HOST && intro_attempt_active() && started.visit == remote.visit && started.attempt == remote.attempt;
}

static bool ready_for(const PalBonusSnapshot *a)
{
    return local_ready.visit == a->visit && local_ready.attempt == a->attempt;
}

static bool chase_for(const PalBonusSnapshot *a)
{
    return chase.visit == a->visit && chase.attempt == a->attempt;
}

static uint64_t attempt_scope(const PalBonusSnapshot *a)
{
    return (uint64_t)a->visit << 32 | a->attempt;
}

void pal_bonus_chase_arm(void)
{
    if (intro_attempt_active()) armed_scope = attempt_scope(current());
}

void pal_bonus_chase_frame(bool playable, bool paused, float dt)
{
    if (!intro_attempt_active()) return;
    const PalBonusSnapshot *a = current();
    if (role != HOST && paused) chase_waiting_for_running = true;
    if (role == HOST && !chase_for(a)) {
        chase = (ChaseWire){{'X','B','C','K'}, a->visit, a->attempt, 0};
        chase_sent = false;
        chase_seconds = 0;
    }
    unsigned flags = chase.clock & CHASE_RELEASED;
    if (chase_advanced && !paused && dt > 0) chase_seconds += dt;
    chase_advanced = false;

    if (playable && !ready_for(a) && (role == HOST ||
        (chase_for(a) && (chase.clock & CHASE_AT_GATE) &&
         pal_bonus_chase_caught_up(attempt_scope(a), (chase.clock & CHASE_TIME_MASK) * 0.001f)))) {
        const StartWire ready = {{'X','B','R','D'}, a->visit, a->attempt};
        if (role == HOST || write_record(ready_file, &ready, sizeof ready)) local_ready = ready;
    }
    if (role != HOST) return;
    if (ready_for(a)) flags |= CHASE_AT_GATE;
    if (!paused && ready_for(a) && !(flags & CHASE_RELEASED) && dt > 0) {
        const unsigned needed = a->active & ~a->failed;
        /* Loading can outlast the intro. Only a ready seat or a roster departure opens the gate. */
        if (((ready_seats | 1u) & needed) == needed) {
            flags |= CHASE_RELEASED;
            fprintf(stderr, "coop bonus sync: chase released level=%u attempt=%u ready=%u active=%u\n",
                    a->bonus_level, a->attempt, ready_seats | 1u, needed);
        }
    }
    if (!paused && armed_scope == attempt_scope(a) && (!ready_for(a) || (flags & CHASE_RELEASED))) flags |= CHASE_RUNNING;
    chase.clock = flags | (uint32_t)(chase_seconds * 1000.0);
}

int pal_bonus_chase_clock(uint64_t *scope, float *seconds, bool *running, bool *playing)
{
    if (!intro_attempt_active()) return PAL_CHASE_STOCK;
    const PalBonusSnapshot *a = current();
    const unsigned clock = chase_for(a) ? chase.clock : 0;
    *scope = attempt_scope(a);
    if (role == HOST) {
        if (ready_for(a) && !(clock & CHASE_RELEASED)) return PAL_CHASE_HOLD;
        chase_advanced = armed_scope == *scope;
        return chase_advanced ? PAL_CHASE_LEAD : PAL_CHASE_STOCK;
    }
    if (armed_scope != *scope) return PAL_CHASE_STOCK;
    *seconds = (clock & CHASE_TIME_MASK) * 0.001f;
    *running = (clock & CHASE_RUNNING) != 0;
    *playing = ready_for(a) && (clock & CHASE_RELEASED);
    if (*playing) {
        if (!*running || chase_waiting_for_running) {
            *running = false;
            return PAL_CHASE_HOLD;
        }
        /* Readiness is still measured against the received phase, never this estimate. */
        const uint64_t age = chase_now >= chase_received ? chase_now - chase_received : 0;
        *seconds += (age < CHASE_PREDICT_MS ? age : CHASE_PREDICT_MS) * 0.001f * chase_rate;
        if (age < CHASE_PREDICT_MS) return PAL_CHASE_PREDICT;
    }
    return PAL_CHASE_FOLLOW;
}

bool pal_bonus_waiting_to_start(void)
{
    if (!intro_attempt_active()) return false;
    const PalBonusSnapshot *a = current();
    return !chase_for(a) || !(chase.clock & CHASE_RELEASED) || !ready_for(a);
}

bool pal_bonus_spectating(void)
{
    return pal_bonus_active() && (local_failed || waiting_reload || current()->phase != PAL_BONUS_PLAYING);
}

unsigned pal_bonus_survivors(void)
{
    const PalBonusSnapshot *a = current();
    return pal_bonus_spectating() && !waiting_reload && a->phase == PAL_BONUS_PLAYING ?
           a->active & ~a->failed & ~(1u << (seat - 1)) : 0;
}

bool pal_bonus_fail(unsigned bonus)
{
    if (!pal_bonus_active() || bonus != current()->bonus_level) return false;
    if (current()->phase == PAL_BONUS_PLAYING && stock_attempt == current()->attempt && !local_failed && !waiting_reload) {
        local_failed = true;
        event_for_current(PAL_BONUS_FAIL);
    }
    return true;
}

bool pal_bonus_gem(unsigned bonus)
{
    if (!pal_bonus_active() || bonus != current()->bonus_level) return false;
    if (!pal_bonus_spectating() && stock_attempt == current()->attempt) {
        local_failed = true;
        event_for_current(PAL_BONUS_CLEAR);
    }
    return true;
}

static void host_receive(void)
{
    uint8_t active = 1;
    for (unsigned source = 2; source <= PAL_BONUS_SEATS; ++source) {
        const uint64_t generation = pal_seat_generation(source);
        if (generation) active |= 1u << (source - 1);
        if (generations[source - 1] != generation) {
            generations[source - 1] = generation;
            if (pal_bonus_forget_seat(&host_state, source)) dirty = true;
        }
    }
    if (pal_bonus_members(&host_state, active) && host_state.snapshot.visit) dirty = true;

    ready_seats = 0;
    for (unsigned source = 2; source <= PAL_BONUS_SEATS; ++source) {
        StartWire ready;
        if ((active & (1u << (source - 1))) &&
            read_record(pal_guest_inbox_open(ready_file, source, NULL), &ready, sizeof ready) &&
            !memcmp(ready.tag, "XBRD", 4) && ready.visit == current()->visit && ready.attempt == current()->attempt)
            ready_seats |= 1u << (source - 1);
        GuestWire wire;
        if (!read_record(pal_guest_inbox_open(guest_file, source, NULL), &wire, sizeof wire) ||
            memcmp(wire.tag, "XBNG", 4)) continue;
        submit(source, (PalBonusReport){wire.visit, wire.attempt, wire.serial, wire.parent, wire.room,
                                        wire.marker, wire.bonus, wire.event});
    }
}

static void guest_receive(uint64_t now)
{
    HostWire wire;
    if (read_record(pal_fopen(host_file, "rb"), &wire, sizeof wire) && !memcmp(wire.tag, "XBNH", 4) &&
        wire.attempt.visit && wire.attempt.attempt && wire.attempt.phase <= PAL_BONUS_CLEARED &&
        valid_scope(wire.attempt.bonus_level, wire.attempt.parent_level, wire.attempt.parent_room))
        remote = wire.attempt;
    StartWire start;
    if (read_record(pal_fopen(start_file, "rb"), &start, sizeof start) && !memcmp(start.tag, "XBST", 4))
        started = start;
    ChaseWire incoming;
    if (!read_record(pal_fopen(chase_file, "rb"), &incoming, sizeof incoming) || memcmp(incoming.tag, "XBCK", 4) ||
        incoming.visit != remote.visit || incoming.attempt != remote.attempt) return;
    const bool same = chase_for(&remote);
    const uint32_t previous_ms = chase.clock & CHASE_TIME_MASK;
    const uint32_t incoming_ms = incoming.clock & CHASE_TIME_MASK;
    /* A file can be polled many times after delivery. Only a changed record is new. */
    if (same && (incoming_ms < previous_ms || incoming.clock == chase.clock)) return;
    const unsigned released_running = CHASE_RELEASED | CHASE_RUNNING;
    if (!same || (chase.clock & incoming.clock & released_running) != released_running) chase_rate = 1.0f;
    else if (now > chase_received && now - chase_received <= CHASE_RATE_SAMPLE_MS && incoming_ms > previous_ms) {
        float rate = (float)(incoming_ms - previous_ms) / (float)(now - chase_received);
        if (rate < 0.5f) rate = 0.5f;
        if (rate > 1.5f) rate = 1.5f;
        chase_rate += (rate - chase_rate) * 0.25f;
    }
    if (incoming.clock & CHASE_RUNNING) chase_waiting_for_running = false;
    chase = incoming;
    chase_received = now;
}

static void enter(const PalBonusSnapshot *a)
{
#ifndef CITH_TARGET_PS2
    uint8_t *saved = HLE_PTR(RETURN_LEVEL);
    saved[0] = a->parent_level;
    saved[1] = a->parent_room;
    saved[2] = a->return_marker;
    /* The original door's accepted callback sets precisely these two fields. */
    HLE_MEM32(REQUESTED_LEVEL) = a->bonus_level;
    HLE_MEM32(EXIT_STATE) = BONUS_LOAD;
#else
    pal_bonus_sync_stock_enter(a->bonus_level, a->parent_level, a->parent_room, a->return_marker);
#endif
}

void pal_bonus_room_loaded(void)
{
    if (waiting_reload) saw_loading = true;
}

static void apply(const PalBonusSnapshot *a, bool ready)
{
    const unsigned level = stock_level();
    if (!a->attempt || !valid_scope(a->bonus_level, a->parent_level, a->parent_room)) return;
    if (a->gem && (level == a->bonus_level || base_level(level) == base_level(a->parent_level)))
        award(a->bonus_level);
    if (a->phase != PAL_BONUS_PLAYING) {
        if (ready && level == a->bonus_level && returned_attempt != a->attempt) {
            bool returning = a->phase == PAL_BONUS_CLEARED ? pal_bonus_stock_complete() :
                                                              pal_bonus_stock_leave();
            if (returning) returned_attempt = a->attempt;
        }
        if (ready && level != a->bonus_level) {
            stock_attempt = stock_bonus = 0;
            local_failed = waiting_reload = saw_loading = false;
            pal_bonus_stock_clear();
        }
        return;
    }
    pal_bonus_stock_bind(a->bonus_level, a->parent_level, a->parent_room, a->return_marker, role == HOST);
    if (waiting_reload) {
        if (!ready) saw_loading = true;
        if (!saw_loading || !ready || level != a->bonus_level) return;
        local_failed = waiting_reload = saw_loading = false;
    }
    if (!ready) return;
    if (level != a->bonus_level) {
        if (base_level(level) == base_level(a->parent_level) || level == HOUSE) {
            enter(a);
            stock_attempt = a->attempt;
            stock_bonus = a->bonus_level;
        }
        return;
    }
    if (stock_bonus == a->bonus_level && stock_attempt && stock_attempt != a->attempt) {
        if (!pal_bonus_stock_retry()) return;
        waiting_reload = true;
    }
    stock_bonus = a->bonus_level;
    stock_attempt = a->attempt;
}

void pal_bonus_tick(unsigned mode, bool ready, uint64_t now)
{
    if (!setup(mode)) return;
    chase_now = now;
    if (now >= next_poll) {
        next_poll = now + 50;
        if (mode == HOST) {
            host_receive();
            if (pal_bonus_stock_take_leave_request() && current()->phase == PAL_BONUS_PLAYING)
                event_for_current(PAL_BONUS_LEAVE);
            if (intro_attempt_active() && chase_for(current()) && (!chase_sent || sent_clock != chase.clock) &&
                write_record(chase_file, &chase, sizeof chase)) {
                sent_clock = chase.clock;
                chase_sent = true;
            }
        } else guest_receive(now);
        if (dirty) {
            if (mode == HOST) {
                const HostWire wire = {{'X','B','N','H'}, host_state.snapshot};
                if (wire.attempt.bonus_level) dirty = !write_record(host_file, &wire, sizeof wire);
            } else dirty = !write_record(guest_file, &outgoing, sizeof outgoing);
        }
    }
    apply(current(), ready);
}

uint32_t pal_bonus_attempt(void)
{
    return pal_bonus_active() ? current()->attempt : 0;
}
