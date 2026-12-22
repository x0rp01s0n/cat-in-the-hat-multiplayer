#include "pal-team.h"
#include "pal-boss.h"
#include "pal-env.h"
#include "pal-checkpoint.h"
#include "pal-seat-inbox.h"
#include "pal-platform.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HOST = 0, GUEST, PAIR_SIZE, ROOM_MISSING = 255, JOIN_GRACE_MS = 1250, PEER_GRACE_MS = 1500,
       REVIVE_RADIUS = 1850 };
enum { ALIVE, DOWN, REVIVED, WIPE };

typedef struct {
    char tag[4];
    uint32_t visit, instance, down, rescue;
    uint16_t level;
    uint8_t room, target_seat;
    float position[3];
} GuestTeam;

typedef struct {
    char tag[4];
    uint32_t visit, guest_instance, wipe, down[PAIR_SIZE];
    uint16_t level, lives;
    uint8_t room[PAIR_SIZE], decision[PAIR_SIZE];
    uint32_t checkpoint, checkpoint_room;
    float position[PAIR_SIZE][3];
} PairFrame;

_Static_assert(sizeof(GuestTeam) == 36 && sizeof(PairFrame) == 64 && sizeof(PalTeamFrame) == 216,
               "PAL team wire layout");

static int role = -2;
static unsigned self;
static bool multi;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX], connected[PATH_MAX];
static char follow_request[PATH_MAX], follow_rail[PATH_MAX], follow_temporary[PATH_MAX];
/* Local playtest only: with the native in-process transport the session lives in memory, so the
 * FollowBot reads the host roster and rail from CITH_FOLLOWBOT_DIR on disk instead. */
static char follow_roster[PATH_MAX], follow_roster_temporary[PATH_MAX];
static GuestTeam local;
static PalTeamFrame host;
static uint64_t generations[PAL_TEAM_SEATS], last_report[PAL_TEAM_SEATS];
static uint32_t sequence, solo_wipes;
/* Host: the wipe whose checkpoint it has loaded. Guest: the wipe it was told about. Both per visit. */
static uint32_t released_wipe, awaited_wipe;
static uint64_t next_poll, rescue_until, missing_since, last_peer_ready;
static bool peer_ready, peer_recent, attack;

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
        role = -2;
        multi = false;
        self = 0;
    }
    if (role == -2) {
        const char *dir = getenv("CITH_SESSION_DIR"), *slot = getenv("CITH_SESSION_SLOT");
        if (!slot || !dir || !*dir) return false;
        role = -1;
        if (strcmp(slot, "1") == 0 || strcmp(slot, "2") == 0) {
            const bool authority = *slot == '1';
            if (path(incoming, dir, authority ? "xbox.team.guest" : "xbox.team.host") &&
                path(outgoing, dir, authority ? "xbox.team.host" : "xbox.team.guest") &&
                path(temporary, dir, authority ? "xbox.team.host.tmp" : "xbox.team.guest.tmp") &&
                path(connected, dir, "peer-connected")) {
                role = authority ? HOST : GUEST;
                self = role;
                const char *bot = getenv("CITH_FOLLOWBOT_DIR");
                const char *follow = bot && *bot ? bot : dir;
                if (authority && !(path(follow_request, follow, "follow.rail.request") &&
                                   path(follow_rail, follow, "follow.rail") &&
                                   path(follow_temporary, follow, "follow.rail.tmp"))) follow_request[0] = 0;
                follow_roster[0] = 0;
                if (authority && bot && *bot && !(path(follow_roster, bot, "xbox.team.host") &&
                                                  path(follow_roster_temporary, bot, "xbox.team.host.tmp")))
                    follow_roster[0] = 0;
                const char *seat = PAL_ENV(SEAT);
                if (seat && seat[0] >= '1' && seat[0] <= '8' && !seat[1]) {
                    multi = true;
                    self = (unsigned)(seat[0] - '1');
                }
            }
        }
    }
    return role >= 0;
}

static bool team_level(uint32_t level)
{
    /* Bonus failures use an independent stock timer and do not spend a life. */
    return level >= 3 && level <= 46 && !(level >= 5 && level <= 32 && level % 3 == 2);
}

static bool finite_point(const float p[3])
{
    for (unsigned i = 0; i < 3; ++i)
        if (!(p[i] > -1e8f && p[i] < 1e8f)) return false;
    return true;
}

static bool is_near(const float a[3], const float b[3])
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x*x + y*y + z*z <= REVIVE_RADIUS * REVIVE_RADIUS;
}

static bool read_file(PalFile *file, void *record, size_t size)
{
    if (!file) return false;
    const bool read = pal_fread(record, size, 1, file) == 1 && pal_fgetc(file) == EOF;
    pal_fclose(file);
    return read;
}

static void publish(const void *record, size_t size)
{
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const bool written = pal_fwrite(record, size, 1, file) == 1;
    if (pal_fclose(file) == 0 && written) pal_replace_file(temporary, outgoing);
    if (role == HOST && follow_roster[0] && (file = pal_fopen(follow_roster_temporary, "wb"))) {
        const bool copied = pal_fwrite(record, size, 1, file) == 1;
        if (pal_fclose(file) == 0 && copied) pal_replace_file(follow_roster_temporary, follow_roster);
    }
}

static void enter(uint32_t visit, uint32_t level, uint64_t now)
{
    if (local.visit) pal_unlink_file(outgoing);
    const uint32_t instance = local.instance ? local.instance : ((uint32_t)now ^ pal_pid());
    local = (GuestTeam){.tag = {'X','T','L','G'}, .visit = visit, .level = level,
                        .instance = instance ? instance : 1};
    host = (PalTeamFrame){.tag = {'X','T','M','H'}, .visit = visit, .level = level};
    for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i) host.seats[i].room = ROOM_MISSING;
    memset(generations, 0, sizeof generations);
    memset(last_report, 0, sizeof last_report);
    next_poll = rescue_until = missing_since = last_peer_ready = 0;
    solo_wipes = released_wipe = awaited_wipe = 0;
    peer_ready = peer_recent = attack = false;
    pal_team_stock_clear_wipe();
}

bool pal_team_hold_cat(uint32_t level, uint32_t room)
{
    return local.down && room < 8 && pal_team_level_scope(local.level) == pal_team_level_scope(level);
}

unsigned pal_team_local_seat(void) { return self + 1; }

unsigned pal_team_shell_positions(uint32_t level, uint32_t room, float out[PAL_TEAM_SEATS][3])
{
    if (!local.visit || local.level != level || local.room != room) return 0;
    unsigned visible = 0;
    if (local.down) {
        memcpy(out[self], local.position, sizeof local.position);
        visible |= 1u << self;
    }
    if (peer_ready) for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i) {
        if (i == self || host.seats[i].room != room || host.seats[i].decision != DOWN) continue;
        memcpy(out[i], host.seats[i].position, sizeof host.seats[i].position);
        visible |= 1u << i;
    }
    return visible;
}

static float distance_sq(const float a[3], const float b[3])
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x*x + y*y + z*z;
}

static unsigned nearest(unsigned room, uint8_t decision, float max_distance_sq)
{
    unsigned best = 0;
    for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i) {
        const PalTeamSeat *seat = &host.seats[i];
        if (i == self || seat->room != room || seat->decision != decision) continue;
        const float distance = distance_sq(seat->position, local.position);
        if (distance > max_distance_sq) continue;
        best = i + 1;
        max_distance_sq = distance;
    }
    return best;
}

unsigned pal_team_rescue_target(uint32_t level, uint32_t room, float out[3])
{
    if (!peer_ready || local.room != room || local.level != level || !pal_team_hold_cat(level, room)) return 0;
    const unsigned other = nearest(room, ALIVE, 1e17f);
    if (other) memcpy(out, host.seats[other - 1].position, sizeof host.seats[0].position);
    return other;
}

unsigned pal_team_revive_target(uint32_t level, uint32_t room)
{
    if (!peer_ready || !local.visit || local.level != level || local.room != room || local.down) return 0;
    return nearest(room, DOWN, REVIVE_RADIUS * REVIVE_RADIUS);
}

static void next_down_token(void)
{
    if (!++sequence) ++sequence;
    local.down = sequence;
    next_poll = 0;
}

bool pal_team_down(uint32_t level, uint32_t room, const float anchor[3])
{
    if (pal_team_hold_cat(level, room)) return true;
    if ((!peer_ready && !peer_recent) || !local.visit || room >= 8 ||
        pal_team_level_scope(local.level) != pal_team_level_scope(level) ||
        !finite_point(anchor)) {
        if (role == HOST && local.visit && !peer_ready && !peer_recent && room < 8 &&
            pal_team_level_scope(local.level) == pal_team_level_scope(level))
            ++solo_wipes;
        return false;
    }
    next_down_token();
    local.rescue = 0;
    local.target_seat = 0;
    local.level = level;
    local.room = room;
    attack = false;
    memcpy(local.position, anchor, sizeof local.position);
    fprintf(stderr, "coop team: down level=%u room=%u visit=%u token=%u\n",
            level, room, local.visit, local.down);
    return true;
}

bool pal_team_would_down(uint32_t level, uint32_t room)
{
    /* Side-effect free twin of pal_team_down's acceptance test, for engines (PS2) that
       commit to the stock death state before their kill hook runs. */
    if (pal_team_hold_cat(level, room)) return true;
    return (peer_ready || peer_recent) && local.visit && room < 8 &&
           pal_team_level_scope(local.level) == pal_team_level_scope(level);
}

void pal_team_attack(void)
{
    if (peer_ready && !local.down) {
        attack = true;
        next_poll = 0;
    }
}

static void local_decision(uint8_t decision, int lives, unsigned marker, unsigned room)
{
    local.down = 0;
    if (decision == REVIVED) {
        pal_team_stock_revive();
        fprintf(stderr, "coop team: revived level=%u room=%u visit=%u\n", local.level, local.room, local.visit);
    } else {
        pal_team_stock_wipe(lives, marker, room);
        fprintf(stderr, "coop team: stock death level=%u room=%u visit=%u lives=%u checkpoint=%u:%u\n",
                local.level, local.room, local.visit, pal_team_stock_lives(), room, marker);
    }
}

static void observe(unsigned seat, const GuestTeam *report)
{
    PalTeamSeat *state = &host.seats[seat];
    /* A revive from the departure room cannot follow an unconsumed Down token. */
    if (state->decision == REVIVED && state->room != report->room) state->decision = DOWN;
    state->room = report->room;
    memcpy(state->position, report->position, sizeof state->position);
    if (state->instance != report->instance || state->down != report->down) {
        state->instance = report->instance;
        state->down = report->down;
        state->decision = report->down ? DOWN : ALIVE;
    }
}

static void rescue_request(uint64_t now)
{
    const PalTeamSeat *target = local.target_seat ? &host.seats[local.target_seat - 1] : NULL;
    if (!target || target->decision != DOWN || target->room != local.room || target->down != local.rescue ||
        !is_near(local.position, target->position) || now >= rescue_until) local.rescue = local.target_seat = 0;
    const unsigned other = attack ? pal_team_revive_target(local.level, local.room) : 0;
    if (other) {
        local.target_seat = other;
        local.rescue = host.seats[other - 1].down;
        rescue_until = now + 350;
        fprintf(stderr, "coop team: rescue attack seat=%u level=%u room=%u visit=%u target=%u\n",
                self + 1, local.level, local.room, local.visit, local.rescue);
    }
    attack = false;
}

static void send_frame(void)
{
    if (multi) {
        publish(&host, sizeof host);
        return;
    }
    PairFrame pair = {.tag = {'X','T','L','H'}, .visit = host.visit, .wipe = host.wipe,
                      .guest_instance = host.seats[GUEST].instance, .level = host.level, .lives = host.lives,
                      .checkpoint = host.checkpoint, .checkpoint_room = host.checkpoint_room};
    for (unsigned i = 0; i < PAIR_SIZE; ++i) {
        pair.room[i] = host.seats[i].room;
        pair.decision[i] = host.seats[i].decision;
        pair.down[i] = host.seats[i].down;
        memcpy(pair.position[i], host.seats[i].position, sizeof pair.position[i]);
    }
    publish(&pair, sizeof pair);
}

static void publish_follow_rail(void)
{
    if (!follow_request[0] || !pal_file_exists(follow_request)) return;
    const PalTeamSeat *guest = &host.seats[GUEST];
    PalTeamRailProgress progress;
    /* Local playtest telemetry, never part of the team wire frame. */
    if (!guest->instance || guest->room != local.room || guest->decision > DOWN ||
        !pal_team_stock_rail_progress(guest->position, &progress)) {
        pal_unlink_file(follow_rail);
        return;
    }
    PalFile *file = pal_fopen(follow_temporary, "wb");
    if (!file) return;
    const int written = pal_fprintf(file, "%u %u %u %u %.2f %.2f %d\n", local.visit, local.level, local.room,
                                progress.path, progress.local, progress.target, progress.input_sign);
    if (pal_fclose(file) == 0 && written > 0) pal_replace_file(follow_temporary, follow_rail);
}

static void authority(uint64_t now)
{
    GuestTeam reports[PAL_TEAM_SEATS] = {0};
    unsigned active = 1u, reported = 1u;
    observe(HOST, &local);
    for (unsigned i = GUEST; i < (multi ? PAL_TEAM_SEATS : PAIR_SIZE); ++i) {
        GuestTeam *guest = &reports[i];
        uint64_t generation = 0;
        PalFile *file = pal_guest_inbox_open(incoming, multi ? i + 1 : 0, &generation);
        if (generation != generations[i]) {
            generations[i] = generation;
            last_report[i] = now;
            host.seats[i] = (PalTeamSeat){.room = ROOM_MISSING};
        }
        if (read_file(file, guest, sizeof *guest) && !memcmp(guest->tag, "XTLG", 4) &&
            guest->visit == local.visit && guest->instance &&
            pal_team_level_scope(guest->level) == pal_team_level_scope(local.level) &&
            guest->room < 8 && finite_point(guest->position)) {
            observe(i, guest);
            reported |= 1u << i;
            last_report[i] = now;
        } else {
            host.seats[i].room = ROOM_MISSING;
            if (!multi) host.seats[i].instance = 0;
        }
        /* Don't end a fight during a brief load, or wait forever for someone not in it. */
        if (generation && now - last_report[i] < JOIN_GRACE_MS) active |= 1u << i;
    }
    if (!multi) active = reported;
    peer_ready = reported != 1u;
    rescue_request(now);
    reports[HOST] = local;

    unsigned down = 0;
    for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i)
        if ((reported & (1u << i)) && host.seats[i].decision == DOWN) down |= 1u << i;
    if (peer_ready && down == active) {
        PalCheckpoint mark;
        host.checkpoint = host.checkpoint_room = 0;
        if (pal_checkpoint_selected(&mark) && mark.visit == local.visit && mark.level == local.level) {
            host.checkpoint = (unsigned)mark.marker + 1;
            host.checkpoint_room = mark.room;
        }
        ++host.wipe;
        for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i)
            if (down & (1u << i)) host.seats[i].decision = WIPE;
        if (pal_boss_level(local.level)) pal_boss_team_wipe();
        local_decision(WIPE, -1, host.checkpoint, host.checkpoint_room);
    } else {
        for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i) {
            const GuestTeam *report = &reports[i];
            if (!(reported & (1u << i)) || report->down || !report->rescue) continue;
            const unsigned target = multi ? report->target_seat : (i == HOST ? GUEST + 1 : HOST + 1);
            if (!target || target > PAL_TEAM_SEATS || !(down & (1u << (target - 1)))) continue;
            PalTeamSeat *state = &host.seats[target - 1];
            if (state->decision != DOWN || state->down != report->rescue || state->room != report->room ||
                !is_near(report->position, state->position)) continue;
            if (target == HOST + 1 && !pal_team_stock_can_revive()) continue;
            state->decision = REVIVED;
            if (target == HOST + 1) local_decision(REVIVED, -1, 0, 0);
        }
    }
    host.lives = pal_team_stock_lives();
    send_frame();
    publish_follow_rail();
}

static bool receive_frame(PalTeamFrame *frame)
{
    if (!pal_file_exists(connected)) return false;
    PalFile *file = pal_fopen(incoming, "rb");
    if (multi) return read_file(file, frame, sizeof *frame) && !memcmp(frame->tag, "XTMH", 4);
    PairFrame pair;
    if (!read_file(file, &pair, sizeof pair) || memcmp(pair.tag, "XTLH", 4)) return false;
    *frame = (PalTeamFrame){.visit = pair.visit, .wipe = pair.wipe, .level = pair.level, .lives = pair.lives,
                              .checkpoint = pair.checkpoint, .checkpoint_room = pair.checkpoint_room};
    for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i) frame->seats[i].room = ROOM_MISSING;
    for (unsigned i = 0; i < PAIR_SIZE; ++i) {
        frame->seats[i] = (PalTeamSeat){.instance = i == HOST ? 1 : pair.guest_instance, .down = pair.down[i],
                                        .room = pair.room[i], .decision = pair.decision[i]};
        memcpy(frame->seats[i].position, pair.position[i], sizeof pair.position[i]);
    }
    return true;
}

static void follower(uint64_t now)
{
    PalTeamFrame frame;
    peer_ready = receive_frame(&frame) && frame.visit == local.visit &&
                 pal_team_level_scope(frame.level) == pal_team_level_scope(local.level) &&
                 frame.seats[self].instance == local.instance;
    if (peer_ready) {
        for (unsigned i = 0; i < PAL_TEAM_SEATS; ++i) {
            PalTeamSeat *seat = &frame.seats[i];
            if (seat->room >= 8 || seat->decision > WIPE || !finite_point(seat->position))
                *seat = (PalTeamSeat){.room = ROOM_MISSING};
        }
        host = frame;
        if (local.down && frame.seats[self].down == local.down) {
            uint8_t result = frame.seats[self].decision;
            if (result == REVIVED && frame.seats[self].room != local.room) result = DOWN;
            if (result == REVIVED && !pal_team_stock_can_revive()) {
                /* Remain down, but do not consume the same approval again. */
                next_down_token();
            } else if (result == REVIVED || (result == WIPE && !pal_boss_wait_retry())) {
                const unsigned marker = frame.checkpoint <= 256 && frame.checkpoint_room < 8 ? frame.checkpoint : 0;
                if (result == WIPE) awaited_wipe = frame.wipe;
                if (result == WIPE && pal_boss_level(local.level)) pal_boss_team_wipe();
                local_decision(result, frame.lives <= INT8_MAX ? frame.lives : -1, marker, frame.checkpoint_room);
            }
        }
    }
    rescue_request(now);
    publish(&local, sizeof local);
}

void pal_team_poll(uint32_t visit, uint32_t level, uint32_t room, uint64_t now)
{
    if (!enabled()) return;
    if (!team_level(level)) {
        if (local.visit) enter(0, 0, now);
        return;
    }
    if (room >= 8) return;
    if (!visit) {
        /* The guest loses location authority on disconnect, but still has to thaw. */
        peer_ready = peer_recent = false;
        last_peer_ready = 0;
        if (!local.visit || !pal_team_hold_cat(level, room)) return;
        visit = local.visit;
    }
    if (local.visit != visit || pal_team_level_scope(local.level) != pal_team_level_scope(level))
        enter(visit, level, now);
    if (local.level != level || local.room != room) {
        if (local.level != level && local.down)
            fprintf(stderr, "coop team: carried down across archive level=%u->%u room=%u->%u visit=%u token=%u\n",
                    local.level, level, local.room, room, local.visit, local.down);
        local.level = level;
        local.room = room;
        next_poll = 0;
    }
    if (role == HOST) host.level = local.level;
    if (now < next_poll) return;
    next_poll = now + 50;
    float position[3];
    pal_team_stock_position(position);
    if (finite_point(position)) memcpy(local.position, position, sizeof local.position);
    if (role == HOST) authority(now);
    else follower(now);

    if (peer_ready) last_peer_ready = now;
    peer_recent = last_peer_ready && now - last_peer_ready < PEER_GRACE_MS;
    if (!local.down || peer_ready) missing_since = 0;
    else if (!missing_since) missing_since = now;
    else if (now - missing_since >= PEER_GRACE_MS) {
        /* A lost peer must not leave the local Cat frozen forever. */
        local_decision(WIPE, -1, 0, 0);
        fprintf(stderr, "coop team: resumed stock death without a peer\n");
    }
}

void pal_team_checkpoint_loaded(void)
{
    if (enabled() && role == HOST && local.visit) released_wipe = host.wipe;
}

void pal_team_checkpoint_mark(uint32_t *visit, uint32_t *wipe)
{
    if (!enabled()) {
        *visit = *wipe = 0;
        return;
    }
    *visit = local.visit;
    *wipe = role == HOST ? released_wipe : host.wipe;
}

bool pal_team_host_checkpoint_ready(uint32_t visit, uint32_t wipe)
{
    if (!enabled() || role == HOST || !awaited_wipe) return true;
    return visit == local.visit && wipe >= awaited_wipe;
}

bool pal_team_guest_checkpoint_stale(uint32_t visit, uint32_t wipe)
{
    if (!enabled() || role != HOST || !released_wipe) return false;
    return visit != local.visit || wipe < released_wipe;
}

uint32_t pal_team_wipe_count(void)
{
    return local.visit ? host.wipe + solo_wipes : 0;
}
