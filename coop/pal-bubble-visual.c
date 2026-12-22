#include "pal-bubble-visual.h"
#include "pal-env.h"
#include "pal-motion.h"
#include "pal-player.h"
#include "pal-platform.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HOST = 1, GUEST = 2, FLOATING = 1, CARRIED = 2, MAX_ROWS = PAL_BUBBLE_VISUAL_ROWS,
       SEATS = PAL_BUBBLE_VISUAL_SEATS, POLL_MS = 25, LEASE_MS = 250, MAX_FRAME_MS = 50 };

typedef struct {
    char tag[4];
    uint32_t visit, sequence;
    uint16_t level, room, count, carry_epoch; /* Formerly reserved; old readers ignore it. */
} Header;

typedef struct { Header header; PalBubbleVisualRow rows[MAX_ROWS]; } Packet;

typedef struct {
    char incoming[PATH_MAX], marker[PATH_MAX];
    uint64_t generation, received_at;
    uint32_t sequence, draw_sequence, drawn_slots, payload_sequence;
    PalBubbleVisualRow displayed[MAX_ROWS], target[MAX_ROWS];
    unsigned count;
    uint16_t carry_epoch;
} Peer;

_Static_assert(sizeof(Header) == 20 && sizeof(PalBubbleVisualRow) == 20, "PAL XBL1 wire layout");

static bool configured, enabled, ready, trace, trace_frames, multiseat;
static char outgoing[PATH_MAX], temporary[PATH_MAX];
static uint32_t visit, level, room, tx_sequence;
static uint64_t next_poll, rendered_at;
static Peer peers[SEATS + 1];
static PalBubbleVisualRow local[MAX_ROWS];
static unsigned local_seat, local_count, sent_count;
static uint16_t local_carry_epoch;

static unsigned index_for(const PalBubbleVisualRow *row)
{
    if (row->kind == 0 && row->slot < PAL_BUBBLE_SHOT_SLOTS) return row->slot;
    if (row->kind == FLOATING && row->slot < PAL_BUBBLE_FLOAT_SLOTS) return PAL_BUBBLE_SHOT_SLOTS + row->slot;
    if (row->kind == CARRIED && !row->slot) return MAX_ROWS - 1;
    return MAX_ROWS;
}

static bool valid_row(const PalBubbleVisualRow *row)
{
    return index_for(row) < MAX_ROWS && isfinite(row->radius) && row->radius > 0.f && row->radius < 20000.f &&
           isfinite(row->xyz[0]) && isfinite(row->xyz[1]) && isfinite(row->xyz[2]);
}

static bool make_path(char *out, const char *dir, const char *name)
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return n >= 0 && n < PATH_MAX;
}

static void report(const char *action, const PalBubbleVisualRow *row, uint32_t sequence, const float xyz[3])
{
    if (trace) fprintf(stderr, "coop bubbles: %s kind=%u slot=%u level=%u room=%u sequence=%u"
                       " x=%.1f y=%.1f z=%.1f\n", action, row->kind, row->slot, level, room,
                       sequence, xyz[0], xyz[1], xyz[2]);
}

bool pal_bubble_visual_enabled(uint32_t stock_level, uint32_t stock_room)
{
    return ready && stock_level == level && stock_room == room;
}

void pal_bubble_visual_capture(const PalBubbleVisualRow *rows, unsigned count)
{
    local_count = 0;
    local_carry_epoch = pal_player_motion_epoch();
    for (unsigned i = 0; i < count && i < MAX_ROWS; ++i) {
        if (valid_row(&rows[i])) local[local_count++] = rows[i];
    }
}

static uint64_t sample_age(const Peer *peer, uint64_t now)
{
    return now >= peer->received_at ? now - peer->received_at : 0;
}

static bool is_near(const PalBubbleVisualRow *a, const PalBubbleVisualRow *b)
{
    return pal_motion_within(a->xyz, b->xyz, PAL_MOTION_WORLD_CUTOFF);
}

static const PalBubbleVisualRow *find_payload(uint16_t id, unsigned kind,
                                               const PalBubbleVisualRow *pool, unsigned count)
{
    if (!id) return NULL;
    for (unsigned i = 0; i < count; ++i)
        if (pool[i].kind == kind && pool[i].authored_id == id) return &pool[i];
    return NULL;
}

static PalBubbleVisualRow interpolation_start(const Peer *peer, PalBubbleVisualRow row,
                                               uint64_t now, bool paired, uint16_t carry_epoch)
{
    const unsigned recent_count = sample_age(peer, now) < LEASE_MS ? peer->count : 0;
    if (row.kind == CARRIED && carry_epoch != peer->carry_epoch) return row;

    for (unsigned i = 0; i < recent_count; ++i) {
        if (index_for(&peer->target[i]) != index_for(&row) ||
            (row.kind != 0 && peer->target[i].authored_id != row.authored_id)) continue;
        /* Test for a teleport between source positions, not against a lagging render. */
        return is_near(&peer->target[i], &row) ? peer->displayed[i] : row;
    }

    if (row.kind != CARRIED || !paired) return row;
    /* Pickup changes pools, but the same payload can keep its last visible position. */
    PalBubbleVisualRow previous;
    const PalBubbleVisualRow *floating = find_payload(row.authored_id, FLOATING, local, local_count);
    if (floating) {
        previous = *floating;
    } else {
        floating = find_payload(row.authored_id, FLOATING, peer->target, recent_count);
        if (!floating) return row;
        previous = peer->displayed[floating - peer->target];
    }
    if (!is_near(&previous, &row)) return row;
    memcpy(row.xyz, previous.xyz, sizeof row.xyz);
    row.radius = previous.radius;
    return row;
}

static uint64_t read_generation(const Peer *peer)
{
    PalFile *file = pal_fopen(peer->marker, "r");
    if (!file) return 0;
    uint64_t generation = 0;
    (void)pal_fscanf(file, "%" SCNu64, &generation);
    pal_fclose(file);
    return generation;
}

static void reset_peer(Peer *peer)
{
    peer->sequence = peer->draw_sequence = peer->drawn_slots = peer->payload_sequence = 0;
    peer->count = 0;
    peer->carry_epoch = 0;
}

static void receive(unsigned seat, uint64_t now)
{
    Peer *peer = &peers[seat];
    if (!peer->incoming[0]) return;
    if (multiseat) {
        const uint64_t generation = read_generation(peer);
        if (peer->generation != generation) {
            reset_peer(peer);
            peer->generation = generation;
        }
        if (!generation) return;
    }
    PalFile *file = pal_fopen(peer->incoming, "rb");
    if (!file) return;
    Packet packet;
    const Header *header = &packet.header;
    const bool valid = pal_fread(&packet.header, sizeof packet.header, 1, file) == 1 &&
        !memcmp(header->tag, "XBL1", 4) && header->visit == visit && header->level == level &&
        header->room == room && header->sequence && header->sequence != peer->sequence &&
        header->count <= MAX_ROWS &&
        pal_fread(packet.rows, sizeof packet.rows[0], header->count, file) == header->count && pal_fgetc(file) == EOF;
    pal_fclose(file);
    if (!valid) return;
    peer->sequence = header->sequence;

    /* Extra seats render shots and carries, but do not replicate the pair's free stock payloads. */
    const bool paired = seat <= GUEST && local_seat <= GUEST;
    uint32_t mask = 0;
    PalBubbleVisualRow next_displayed[MAX_ROWS], next_target[MAX_ROWS];
    unsigned count = 0;
    for (unsigned i = 0; i < header->count; ++i) {
        const PalBubbleVisualRow row = packet.rows[i];
        if (!valid_row(&row) || (row.kind == FLOATING && !paired)) continue;
        const uint32_t bit = 1u << index_for(&row);
        if ((mask & bit) || (row.kind == FLOATING &&
            find_payload(row.authored_id, FLOATING, next_target, count))) continue;
        mask |= bit;
        next_displayed[count] = interpolation_start(peer, row, now, paired, header->carry_epoch);
        next_target[count++] = row;
    }
    memcpy(peer->displayed, next_displayed, count * sizeof peer->displayed[0]);
    memcpy(peer->target, next_target, count * sizeof peer->target[0]);
    peer->count = count;
    peer->carry_epoch = header->carry_epoch;
    peer->received_at = now;
}

static void publish(void)
{
    if (!local_count && !sent_count) return;
    if (++tx_sequence == 0) ++tx_sequence;
    const Header header = {{'X','B','L','1'}, visit, tx_sequence, (uint16_t)level, (uint16_t)room,
                           (uint16_t)local_count, local_carry_epoch};
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const bool written = pal_fwrite(&header, sizeof header, 1, file) == 1 &&
                         pal_fwrite(local, sizeof local[0], local_count, file) == local_count;
    if (pal_fclose(file) != 0 || !written || !pal_replace_file(temporary, outgoing)) return;
    sent_count = local_count;
    for (unsigned i = 0; i < local_count; ++i) report("sent", &local[i], tx_sequence, local[i].xyz);
}

void pal_bubble_visual_poll(unsigned role, uint32_t next_visit, uint32_t next_level, uint32_t next_room, uint64_t now)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        configured = false;
        local_seat = 0;
    }
    if (!configured) {
        if (role != HOST && role != GUEST) return;
        const char *dir = getenv("CITH_SESSION_DIR"), *opt = PAL_ENV(BUBBLE_VISUAL),
                   *logging = PAL_ENV(BUBBLE_TRACE), *actual = PAL_ENV(SEAT);
        trace_frames = logging && !strcmp(logging, "frames");
        trace = trace_frames || (logging && !strcmp(logging, "1"));
        configured = true;
        if ((opt && strcmp(opt, "1")) || !dir || !*dir ||
            (actual && (*actual < '1' || *actual > '0' + SEATS || actual[1]))) return;
        multiseat = actual != NULL;
        local_seat = actual ? (unsigned)(*actual - '0') : role;
        if (!make_path(outgoing, dir, role == HOST ? "xbox.bubbles" : "xbox.bubbles.guest") ||
            !make_path(temporary, dir, role == HOST ? "xbox.bubbles.tmp" : "xbox.bubbles.guest.tmp")) return;
        if (multiseat) {
            for (unsigned seat = 1; seat <= SEATS; ++seat) {
                if (seat == local_seat) continue;
                char name[32];
                snprintf(name, sizeof name, "xbox.bubbles.seat%u", seat);
                if (!make_path(peers[seat].incoming, dir, name)) return;
                snprintf(name, sizeof name, "xbox.seat.%u", seat);
                if (!make_path(peers[seat].marker, dir, name)) return;
            }
        } else if (!make_path(peers[3 - role].incoming, dir, role == HOST ? "xbox.bubbles.guest" : "xbox.bubbles")) {
            return;
        }
        enabled = true;
    }
    if (!enabled) return;
    if (!next_visit || next_level < 3 || next_level > 46 || next_room >= 8) {
        ready = false;
        return;
    }
    if (!ready || next_visit != visit || next_level != level || next_room != room) {
        const bool changed = next_visit != visit || next_level != level || next_room != room;
        for (unsigned seat = 1; seat <= SEATS; ++seat) {
            if (changed) reset_peer(&peers[seat]);
            else peers[seat].count = 0;
        }
        local_count = sent_count = 0;
        visit = next_visit;
        level = next_level;
        room = next_room;
        next_poll = now;
        rendered_at = now;
        ready = true;
    }
    if (now < next_poll) return;
    next_poll = now + POLL_MS;
    for (unsigned seat = 1; seat <= SEATS; ++seat) receive(seat, now);
    publish();
}

unsigned pal_bubble_visual_replicas(uint32_t stock_level, uint32_t stock_room,
                                    PalBubbleVisualReplica rows[PAL_BUBBLE_VISUAL_REPLICAS], uint64_t now)
{
    if (!pal_bubble_visual_enabled(stock_level, stock_room)) return 0;
    const uint64_t elapsed = now > rendered_at ? now - rendered_at : 0;
    if (elapsed) rendered_at = now;
    /* A delayed frame should ease from what was actually shown, not spend the entire stall at once. */
    const float dt = elapsed < MAX_FRAME_MS ? (float)elapsed : MAX_FRAME_MS;
    const float weight = pal_motion_weight(dt, 30.f), carry_weight = pal_motion_weight(dt, 70.f);
    unsigned count = 0;
    for (unsigned seat = 1; seat <= SEATS; ++seat) {
        Peer *peer = &peers[seat];
        if (sample_age(peer, now) >= LEASE_MS) continue;
        for (unsigned i = 0; i < peer->count; ++i) {
            PalBubbleVisualRow *pose = &peer->displayed[i];
            const PalBubbleVisualRow *target = &peer->target[i];
            const float blend = pose->kind == CARRIED ? carry_weight : weight;
            pal_motion_blend_xyz(pose->xyz, target->xyz, blend);
            pose->radius += blend * (target->radius - pose->radius);
            const uint16_t id = target->authored_id;
            /* The paired native shell or carry takes precedence over its free fallback. */
            if (target->kind == FLOATING &&
                (find_payload(id, FLOATING, local, local_count) ||
                 find_payload(id, CARRIED, local, local_count) ||
                 find_payload(id, CARRIED, peer->target, peer->count))) continue;
            rows[count++] = (PalBubbleVisualReplica){*pose, peer->sequence, seat};
        }
    }
    return count;
}

void pal_bubble_visual_drawn(const PalBubbleVisualReplica *replica)
{
    const uint32_t sequence = replica->sequence;
    if (!trace || !sequence) return;
    Peer *peer = &peers[replica->seat];
    if (sequence != peer->draw_sequence) {
        peer->draw_sequence = sequence;
        peer->drawn_slots = 0;
    }
    const PalBubbleVisualRow *row = &replica->row;
    const uint32_t bit = 1u << index_for(row);
    if (!(peer->drawn_slots & bit) || (trace_frames && row->kind == CARRIED)) report("drew", row, sequence, row->xyz);
    peer->drawn_slots |= bit;
}

void pal_bubble_visual_payload_drawn(const PalBubbleVisualReplica *replica, unsigned model)
{
    const uint32_t sequence = replica->sequence;
    Peer *peer = &peers[replica->seat];
    if (!trace || !sequence || sequence == peer->payload_sequence) return;
    peer->payload_sequence = sequence;
    fprintf(stderr, "coop bubbles: queued carry model id=0x%04x model=%u level=%u room=%u sequence=%u\n",
            (unsigned)replica->row.authored_id, model, level, room, sequence);
}
