#include "pal-enemy-lifecycle.h"
#include "pal-env.h"
#include "pal-enemy-lifecycle-stock.h"
#include "pal-enemy-pose.h"
#include "pal-seat-inbox.h"
#include "pal-platform.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HOST = 1, GUEST = 2, LAST_SEAT = PAL_LAST_GUEST, ROOMS = 8, MAX_ROWS = 128, PEER_TTL_MS = 600 };

typedef struct {
    char tag[4];
    uint32_t visit, sequence;
    uint16_t level, room, count, reserved;
} Header;

typedef struct {
    uint32_t placement, transition;
    uint16_t model, phase;
    uint32_t reserved;
} Row;

typedef struct { Header header; Row rows[MAX_ROWS]; } Snapshot;
typedef struct { Row row; unsigned source; uint32_t load; } Entry;
typedef struct { unsigned count; Entry entries[MAX_ROWS]; } Room;
typedef struct {
    Snapshot snapshot;
    uint64_t generation, received_at;
} Peer;

_Static_assert(sizeof(Header) == 20 && sizeof(Row) == 16, "PAL XEL1 wire layout");

static Room history[ROOMS], received_kills[ROOMS];
static Peer peers[LAST_SEAT + 1];
static uint32_t visit, level, room, load, send_sequence, current_epoch, pending_epoch;
static uint64_t frame_at;
static unsigned seat, legacy_peer;
static bool configured, ready, enabled, trace, multiseat;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];

static bool make_path(char destination[PATH_MAX], const char *dir, unsigned owner, const char *tail)
{
    int n = snprintf(destination, PATH_MAX, "%s/xbox.enemy.lifecycle%s%s", dir, owner == GUEST ? ".guest" : "", tail);
    return n >= 0 && n < PATH_MAX;
}

static uint32_t wire_visit(void)
{
    /* Packets from before the other Cat's checkpoint restart must not retire the reloaded enemies. */
    if (!current_epoch) return visit;
    const uint32_t mixed = visit ^ (current_epoch * 0x9E3779B1u);
    return mixed ? mixed : 1u;
}

void pal_enemy_lifecycle_set_epoch(uint32_t epoch)
{
    pending_epoch = epoch;
}

static bool matches(Row a, Row b)
{
    return a.placement == b.placement && a.model == b.model;
}

static Entry *find_entry(Room *scope, Row row)
{
    for (unsigned i = 0; i < scope->count; ++i)
        if (matches(scope->entries[i].row, row)) return &scope->entries[i];
    return NULL;
}

static void keep_newest(Room *scope, Row row, unsigned source)
{
    Entry *entry = find_entry(scope, row);
    if (entry && entry->row.transition >= row.transition) return;
    if (!entry && scope->count < MAX_ROWS) entry = &scope->entries[scope->count++];
    if (entry) *entry = (Entry){.row = row, .source = source};
}

static void record(Row row, unsigned source)
{
    Room *local = &history[room];
    Entry *entry = find_entry(local, row);
    if (!entry && local->count < MAX_ROWS) entry = &local->entries[local->count++];
    if (entry) *entry = (Entry){row, source, load};
}

static unsigned movement_owner(Row row)
{
    return pal_enemy_pose_authority((PalEnemyIdentity){row.placement, (uint16_t)room, row.model, 4});
}

static bool peer_in_room(const Peer *peer)
{
    return peer->snapshot.header.room == room && frame_at - peer->received_at <= PEER_TTL_MS;
}

static bool peer_retired(Row row)
{
    const Peer *peer = &peers[legacy_peer];
    if (!peer_in_room(peer)) return false;
    for (unsigned i = 0; i < peer->snapshot.header.count; ++i)
        if (peer->snapshot.rows[i].phase == 0 && matches(peer->snapshot.rows[i], row)) return true;
    return false;
}

static void log_transition(const char *action, unsigned owner, Row row)
{
    if (trace) fprintf(stderr, "coop enemy lifecycle: %s owner=%u level=%u room=%u placement=0x%x model=%u "
                       "transition=%u phase=%u\n", action, owner, level, room, row.placement,
                       (unsigned)row.model, row.transition, (unsigned)row.phase);
}

static void observed(const PalEnemyLifecycleEvent *event)
{
    if (!ready || event->visit != visit || event->level != level || event->room != room ||
        event->generation > UINT32_MAX / 2) return;
    const bool retire = event->kind == PAL_ENEMY_RETIRE;
    Row row = {event->placement, event->generation * 2 + retire, event->model, retire ? 0 : 3, 0};
    if (!row.transition) return;
    if (!retire) {
        const unsigned owner = movement_owner(row);
        if ((owner && owner != seat) || (!multiseat && seat == GUEST && peer_retired(row))) return;
    }
    const Entry *entry = find_entry(&history[room], row);
    if (entry && entry->row.transition >= row.transition) return;
    record(row, seat);
    log_transition("observed", seat, row);
}

static void receive(unsigned owner)
{
    Peer *peer = &peers[owner];
    uint64_t generation;
    PalFile *file = pal_guest_inbox_open(incoming, multiseat ? owner : 0, &generation);
    if (multiseat && generation != peer->generation) {
        peer->generation = generation;
        peer->snapshot.header = (Header){0};
    }
    if (!file) {
        if (errno == ENOENT) peer->snapshot.header = (Header){0};
        return;
    }
    Snapshot packet = {0};
    Header header;
    uint32_t prior = peer->snapshot.header.sequence;
    bool valid = pal_fread(&header, sizeof header, 1, file) == 1 && memcmp(header.tag, "XEL1", 4) == 0 &&
                 header.visit == wire_visit() && header.level == level && header.room < ROOMS && header.count <= MAX_ROWS &&
                 header.sequence && (!prior || (header.sequence != prior && header.sequence - prior < 0x80000000u)) &&
                 pal_fread(packet.rows, sizeof packet.rows[0], header.count, file) == header.count && pal_fgetc(file) == EOF;
    pal_fclose(file);
    if (!valid) return;
    packet.header = header;
    unsigned count = 0;
    for (unsigned i = 0; i < header.count; ++i) {
        Row row = packet.rows[i];
        if (!row.transition || row.phase != (row.transition & 1u ? 0 : 3)) continue;
        packet.rows[count++] = row;
        if (row.phase == 0) keep_newest(&received_kills[header.room], row, owner);
    }
    packet.header.count = (uint16_t)count;
    peer->snapshot = packet;
    peer->received_at = frame_at;
}

static void apply_row(Row row, unsigned owner)
{
    const PalEnemyLifecycleEvent event = {visit, row.placement, row.transition / 2,
        (uint16_t)level, (uint16_t)room, row.model, row.phase == 0 ? PAL_ENEMY_RETIRE : PAL_ENEMY_REACTIVATE};
    const PalEnemyLifecycleResult result = pal_enemy_lifecycle_stock_apply(&event);
    if (result != PAL_ENEMY_LIFECYCLE_DONE && result != PAL_ENEMY_LIFECYCLE_REPLAYED) return;
    record(row, owner);
    log_transition(result == PAL_ENEMY_LIFECYCLE_REPLAYED ? "replayed" : "accepted", owner, row);
}

static void apply_live_room(void)
{
    /* A received kill remains available even when its sender leaves the room or disconnects. */
    Room candidates = received_kills[room];
    for (unsigned owner = HOST; owner <= LAST_SEAT; ++owner) {
        const Peer *peer = &peers[owner];
        if (owner == seat || !peer_in_room(peer)) continue;
        for (unsigned i = 0; i < peer->snapshot.header.count; ++i) {
            const Row row = peer->snapshot.rows[i];
            if (row.phase != 3) continue;
            const unsigned authority = movement_owner(row);
            if (authority && (multiseat ? authority != owner : seat == HOST && authority == HOST)) continue;
            keep_newest(&candidates, row, owner);
        }
    }
    for (unsigned i = 0; i < candidates.count; ++i) {
        const Entry candidate = candidates.entries[i];
        const Entry *committed = find_entry(&history[room], candidate.row);
        if (committed && (committed->row.transition > candidate.row.transition ||
            (committed->load == load && committed->row.transition == candidate.row.transition))) continue;
        apply_row(candidate.row, candidate.source);
    }
}

static void publish(void)
{
    if (++send_sequence == 0) ++send_sequence;
    Snapshot packet = {.header = {{'X','E','L','1'}, wire_visit(), send_sequence, (uint16_t)level, (uint16_t)room, 0, 0}};
    const Room *local = &history[room];
    for (unsigned i = 0; i < local->count; ++i) {
        const Entry *entry = &local->entries[i];
        if (entry->source != seat || (entry->row.phase == 3 && !multiseat && seat == GUEST &&
            (movement_owner(entry->row) == HOST || peer_retired(entry->row)))) continue;
        packet.rows[packet.header.count++] = entry->row;
    }
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    size_t count = packet.header.count;
    bool written = pal_fwrite(&packet.header, sizeof packet.header, 1, file) == 1 &&
                   pal_fwrite(packet.rows, sizeof packet.rows[0], count, file) == count;
    if (pal_fclose(file) == 0 && written) pal_replace_file(temporary, outgoing);
}

void pal_enemy_lifecycle_suspend(void)
{
    ready = false;
    if (enabled) pal_enemy_lifecycle_stock_visit(visit, NULL);
}

void pal_enemy_lifecycle_poll(unsigned role, uint32_t next_visit, uint32_t next_level, uint32_t next_room,
                               uint64_t now_ms)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        configured = false;
        ready = false;
        enabled = false;
        seat = 0;
        visit = level = room = send_sequence = current_epoch = 0;
        memset(history, 0, sizeof history);
        memset(received_kills, 0, sizeof received_kills);
        memset(peers, 0, sizeof peers);
    }
    if (!configured) {
        if (role != HOST && role != GUEST) return;
        const char *dir = getenv("CITH_SESSION_DIR"), *logging = PAL_ENV(ENEMY_TRACE);
        const char *opt = PAL_ENV(ENEMY_LIFECYCLE), *actual = PAL_ENV(SEAT);
        seat = actual && *actual >= '1' && *actual <= '0' + LAST_SEAT && !actual[1]
            ? (unsigned)(*actual - '0') : actual ? 0 : role;
        multiseat = actual != NULL;
        legacy_peer = role == HOST ? GUEST : HOST;
        configured = true;
        enabled = (!opt || strcmp(opt, "0") != 0) && dir && *dir &&
                  (role == HOST ? seat == HOST : seat >= GUEST) &&
                  make_path(incoming, dir, multiseat ? HOST : legacy_peer, "") &&
                  make_path(outgoing, dir, role, "") && make_path(temporary, dir, role, ".tmp");
        trace = logging && strcmp(logging, "1") == 0;
    }
    if (!enabled || next_room >= ROOMS) return;
    const bool restarted = current_epoch != pending_epoch;
    if (!ready || next_room != room || next_visit != visit || next_level != level || restarted) ++load;
    if (next_visit != visit || next_level != level || restarted) {
        /* A team wipe reloads the checkpoint: as in the original game, every enemy there is fresh again. */
        memset(history, 0, sizeof history);
        memset(received_kills, 0, sizeof received_kills);
        for (unsigned owner = HOST; owner <= LAST_SEAT; ++owner)
            peers[owner].snapshot.header = (Header){0};
    }
    visit = next_visit;
    level = next_level;
    current_epoch = pending_epoch;
    room = next_room;
    frame_at = now_ms;
    ready = true;
    pal_enemy_lifecycle_stock_visit(visit, observed);
    if (multiseat) {
        for (unsigned owner = HOST; owner <= LAST_SEAT; ++owner)
            if (owner != seat) receive(owner);
    } else {
        receive(legacy_peer);
    }
    apply_live_room();
    publish();
}
