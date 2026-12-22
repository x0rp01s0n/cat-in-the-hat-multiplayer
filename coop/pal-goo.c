#include "pal-goo.h"
#include "pal-env.h"
#include "pal-goo-stock.h"
#include "pal-seat-inbox.h"
#include "pal-platform.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HOST = 1, GUEST = 2, MAX_ROWS = 512, ROOMS = 8, POLL_MS = 25, FREE_MS = 4000 };
enum { GUESTS = PAL_LAST_GUEST - GUEST + 1 };
enum { MAX_HOST_ROWS = MAX_ROWS + GUESTS };
enum { FREE = 0, LEGACY_EXPIRED = 3, EXPIRED = 255 };
enum { CLAIM_CYCLE = 1, CLAIM_OFFER = 2 };

typedef struct {
    char tag[4];
    uint32_t visit, sequence;
    uint16_t level, room, count, reserved;
} Header;

/* XGO1 guest report (and the original two-player host response). */
typedef struct {
    uint16_t id;
    uint8_t source, status;
    uint32_t cycle, offer, related, claim;
} Row;

typedef struct { uint32_t offer, related; } OfferAck;
/* XGO2 host response: latest world rows, then any older pickup receipts. */
typedef struct {
    uint16_t id;
    uint8_t source, status;
    uint32_t cycle;
    OfferAck acks[GUESTS];
} World;
typedef union { Row legacy[MAX_HOST_ROWS]; World modern[MAX_HOST_ROWS]; } Rows;

typedef struct {
    World world;
    uint32_t local_offer, offer_basis;
    uint32_t deposit_basis, pending_slot, pending_basis;
    uint32_t slot, slot_cycle;
    uint64_t free_until;
    bool deposited;
} Machine;

typedef struct {
    uint16_t id;
    uint32_t cycle;
    uint8_t winner;
} Carry;

_Static_assert(sizeof(Header) == 20 && sizeof(Row) == 20 && sizeof(World) == 64, "PAL Goo wire layout");

typedef struct { uint32_t cycle; uint16_t id; uint8_t winner; } PickupAward;
typedef struct { uint64_t generation; uint32_t sequence; PickupAward claim; } GuestInbox;

static Machine machines[MAX_ROWS];
static GuestInbox inboxes[GUESTS];
/* Host award ledger; guests use it for popped pickups still awaiting a receipt. */
static PickupAward *awards;
static size_t award_count, award_capacity;
static Carry carry;
static struct { uint16_t id; uint32_t slot; } pickup;
static uint16_t popping;
static unsigned size, seat;
static uint32_t visit, level, room = ROOMS, tx_sequence, rx_sequence;
static uint64_t next_poll;
static bool configured, enabled, trace, dirty, multiseat;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];

static bool make_path(char *out, const char *dir, unsigned owner, const char *suffix)
{
    const int n = snprintf(out, PATH_MAX, "%s/xbox.goo%s%s", dir, owner == GUEST ? ".guest" : "", suffix);
    return n >= 0 && n < PATH_MAX;
}

static unsigned machine_room(uint16_t id) { return id & 15u; }

static OfferAck *offer_ack(World *world, unsigned guest)
{
    return &world->acks[guest - GUEST];
}

static Machine *machine_for(uint16_t id, bool create)
{
    if (machine_room(id) >= ROOMS || !(id >> 4) || id >> 4 >= 512) return NULL;
    for (unsigned i = 0; i < size; ++i)
        if (machines[i].world.id == id) return &machines[i];
    if (!create || size == MAX_ROWS) return NULL;
    Machine *m = &machines[size++];
    *m = (Machine){.world.id = id};
    return m;
}

static void report(const char *action, const Machine *m, unsigned owner, uint32_t cycle)
{
    if (trace) fprintf(stderr, "coop goo sync: %s seat=%u level=%u room=%u machine=0x%04x cycle=%u\n",
                       action, owner, level, machine_room(m->world.id), (unsigned)m->world.id, cycle);
}

void pal_goo_deposited(uint16_t id)
{
    if (room >= ROOMS || machine_room(id) != room) return;
    Machine *m = machine_for(id, true);
    if (!m) return;
    m->deposited = true;
    m->deposit_basis = m->world.cycle;
}

void pal_goo_dispensed(uint16_t id, uint32_t slot)
{
    if (room >= ROOMS || machine_room(id) != room || !slot) return;
    Machine *m = machine_for(id, true);
    if (!m) return;
    m->pending_slot = slot;
    m->pending_basis = m->deposited ? m->deposit_basis : m->world.cycle;
    m->deposited = false;
}

void pal_goo_picked(uint16_t id, uint32_t slot)
{
    if (room >= ROOMS || machine_room(id) != room || !slot) return;
    pickup.id = id;
    pickup.slot = slot;
}

void pal_goo_carry_popping(void)
{
    if (enabled && room < ROOMS) popping = pal_goo_stock_held();
}

static uint32_t commit(Machine *m, unsigned source, uint32_t basis, uint64_t now)
{
    if (basis < m->world.cycle) {
        report("merged", m, source, basis + 1);
        return basis + 1;
    }
    if (m->world.cycle == UINT32_MAX) return m->world.cycle;
    ++m->world.cycle;
    m->world.source = (uint8_t)source;
    m->world.status = FREE;
    m->free_until = now + FREE_MS;
    dirty = true;
    report("committed", m, source, m->world.cycle);
    return m->world.cycle;
}

static uint8_t awarded(const Machine *m, uint32_t cycle)
{
    for (size_t i = award_count; i; --i) {
        const PickupAward *result = &awards[i - 1];
        if (result->id == m->world.id && result->cycle == cycle) return result->winner;
    }
    return 0;
}

static bool remember_pickup(PickupAward receipt)
{
    if (award_count == award_capacity) {
        const size_t capacity = award_capacity ? award_capacity * 2 : 32;
        PickupAward *more = realloc(awards, capacity * sizeof *more);
        if (!more) return false;
        awards = more;
        award_capacity = capacity;
    }
    awards[award_count++] = receipt;
    return true;
}

static uint8_t award(Machine *m, unsigned claimant, uint32_t cycle)
{
    if (!cycle || cycle > m->world.cycle) return 0;
    const uint8_t winner = awarded(m, cycle);
    if (winner) return winner;
    /* Expiry removes the free actor, not the right to claim its cycle. */
    if (!remember_pickup((PickupAward){cycle, m->world.id, (uint8_t)claimant})) return 0;
    if (cycle == m->world.cycle) m->world.status = (uint8_t)claimant;
    dirty = true;
    report("pickup awarded", m, claimant, cycle);
    return (uint8_t)claimant;
}

static void local_outputs(uint64_t now)
{
    for (unsigned i = 0; i < size; ++i) {
        Machine *m = &machines[i];
        if (!m->pending_slot) continue;
        m->slot = m->pending_slot;
        m->pending_slot = 0;
        if (seat == HOST) {
            m->slot_cycle = commit(m, HOST, m->pending_basis, now);
        } else {
            if (m->local_offer != UINT32_MAX) ++m->local_offer;
            m->offer_basis = m->pending_basis;
            m->slot_cycle = 0;
            dirty = true;
        }
    }
}

static void observe_carry(uint16_t id)
{
    if (pickup.id || id != carry.id) {
        if (carry.id) dirty |= seat != HOST;
        carry = (Carry){0};
    }
    if (!pickup.id) return;
    const uint32_t slot = id == pickup.id ? pickup.slot : 0;
    pickup.id = 0;
    if (!slot) return;
    Machine *m = machine_for(id, false);
    if (!m || m->slot != slot) return;
    if (m->slot_cycle) carry = (Carry){.id = id, .cycle = m->slot_cycle};
    else if (seat != HOST && m->local_offer > offer_ack(&m->world, seat)->offer) {
        /* Even before its offer is acknowledged, this output belongs to the cycle after its deposit. */
        const uint32_t basis = m->offer_basis;
        carry = (Carry){.id = id, .cycle = basis < UINT32_MAX ? basis + 1 : basis};
    }
    if (!carry.id) return;
    report("picked", m, seat, carry.cycle);
    if (seat == HOST) carry.winner = award(m, HOST, carry.cycle);
    else dirty = true;
}

static void observe_popped_carry(uint64_t now)
{
    /* A native dispense and pickup may both have preceded the pop this frame. */
    local_outputs(now);
    observe_carry(popping);
    popping = 0;
    if (seat != HOST && carry.id && !carry.winner)
        dirty |= remember_pickup((PickupAward){.id = carry.id, .cycle = carry.cycle});
    carry = (Carry){0};
}

static bool pickup_winner(uint8_t status)
{
    return status >= HOST && status <= PAL_LAST_GUEST;
}

static void resolve_carry(void)
{
    if (!carry.id || !carry.winner || carry.winner == seat) return;
    const Machine *m = machine_for(carry.id, false);
    if (pal_goo_stock_drop(carry.id)) report("pickup denied", m, seat, carry.cycle);
    carry = (Carry){0};
    dirty |= seat != HOST;
}

bool pal_goo_can_launch(void)
{
    /* A host without this optional channel cannot acknowledge a pickup. */
    if (room >= ROOMS || (seat != HOST && !rx_sequence)) return true;
    const uint16_t id = pal_goo_stock_held();
    if (!id) return true;
    Machine *m = machine_for(id, false);
    if (!m) return true;
    if (pickup.id == id && pickup.slot == m->pending_slot) return false;
    observe_carry(id);
    if (!carry.id) return true;
    resolve_carry();
    return carry.id == id && carry.winner == seat;
}

static bool receive_packet(PalFile *file, bool modern, unsigned limit, uint32_t previous, Header *h, Rows *rows)
{
    const size_t row_size = modern ? sizeof(World) : sizeof(Row);
    const bool valid = pal_fread(h, sizeof *h, 1, file) == 1 &&
        !memcmp(h->tag, modern ? "XGO2" : "XGO1", 4) && h->visit == visit && h->level == level &&
        !h->room && h->sequence && h->sequence != previous &&
        (h->sequence - previous < 0x80000000u || !previous) &&
        h->count <= limit && pal_fread(rows, row_size, h->count, file) == h->count &&
        pal_fgetc(file) == EOF;
    pal_fclose(file);
    return valid;
}

static void reset_guest(unsigned guest, GuestInbox *inbox, uint64_t generation)
{
    *inbox = (GuestInbox){.generation = generation};
    for (unsigned i = 0; i < size; ++i) {
        OfferAck *ack = offer_ack(&machines[i].world, guest);
        if (ack->offer) {
            *ack = (OfferAck){0};
            dirty = true;
        }
    }
}

static void receive_guest(unsigned peer, uint64_t now)
{
    const unsigned guest = peer ? peer : GUEST;
    GuestInbox *inbox = &inboxes[guest - GUEST];
    uint64_t generation;
    PalFile *file = pal_guest_inbox_open(incoming, peer, &generation);
    if (peer && inbox->generation != generation) reset_guest(guest, inbox, generation);
    if (!file) {
        if (!peer && errno == ENOENT && inbox->sequence) reset_guest(guest, inbox, 0);
        return;
    }

    Header header;
    Rows rows;
    if (!receive_packet(file, false, MAX_ROWS, inbox->sequence, &header, &rows)) return;
    inbox->sequence = header.sequence;
    inbox->claim = (PickupAward){0};
    for (unsigned i = 0; i < header.count; ++i) {
        const Row row = rows.legacy[i];
        Machine *m = machine_for(row.id, row.offer != 0);
        if (!m) continue;
        OfferAck *ack = offer_ack(&m->world, guest);
        if (row.offer > ack->offer && row.related <= m->world.cycle) {
            ack->offer = row.offer;
            ack->related = commit(m, guest, row.related, now);
            dirty = true;
        }
        uint32_t cycle = 0;
        if (row.status == CLAIM_CYCLE) cycle = row.claim;
        if (row.status == CLAIM_OFFER && row.claim == ack->offer) cycle = ack->related;
        const uint8_t winner = award(m, guest, cycle);
        if (winner) {
            inbox->claim = (PickupAward){cycle, row.id, winner};
            dirty = true;
        }
    }
}

static void receive_host(void)
{
    PalFile *file = pal_fopen(incoming, "rb");
    if (!file) {
        if (errno == ENOENT) rx_sequence = 0;
        return;
    }
    Header header;
    Rows rows;
    if (!receive_packet(file, multiseat, multiseat ? MAX_HOST_ROWS : MAX_ROWS + 1,
                        rx_sequence, &header, &rows)) return;
    rx_sequence = header.sequence;
    for (unsigned i = 0; i < header.count; ++i) {
        World world;
        if (multiseat) {
            world = rows.modern[i];
        } else {
            const Row row = rows.legacy[i];
            if (row.source > GUEST || row.status > LEGACY_EXPIRED) continue;
            world = (World){.id = row.id, .source = row.source,
                .status = row.status == LEGACY_EXPIRED ? EXPIRED : row.status,
                .cycle = row.cycle, .acks = {{row.offer, row.related}}};
        }
        if (!world.cycle || world.source < HOST || world.source > PAL_LAST_GUEST ||
            (world.status > PAL_LAST_GUEST && world.status != EXPIRED)) continue;
        Machine *m = machine_for(world.id, true);
        if (!m) continue;
        if (world.cycle >= m->world.cycle) {
            const OfferAck ack = *offer_ack(&world, seat);
            if (m->slot && !m->slot_cycle && ack.offer && ack.offer == m->local_offer)
                m->slot_cycle = ack.related;
            m->world = world;
        }
        if (carry.id == world.id && carry.cycle == world.cycle && !carry.winner && pickup_winner(world.status)) {
            carry.winner = world.status;
            dirty = true;
        }
        if (award_count && awards[0].id == world.id && awards[0].cycle == world.cycle &&
            pickup_winner(world.status)) {
            --award_count;
            memmove(awards, awards + 1, award_count * sizeof *awards);
            dirty = true;
        }
    }
}

static void update_outputs(uint64_t now)
{
    for (unsigned i = 0; i < size; ++i) {
        Machine *m = &machines[i];
        const uint16_t id = m->world.id;
        const uint32_t cycle = m->world.cycle;
        if (!cycle) continue;
        if (seat == HOST && m->world.status == FREE && now >= m->free_until) {
            m->world.status = EXPIRED;
            dirty = true;
            report("expired", m, m->world.source, cycle);
        }
        if (machine_room(id) != room || (seat != HOST && m->local_offer > offer_ack(&m->world, seat)->offer)) continue;
        if (m->slot && (m->world.status != FREE || m->slot_cycle != cycle)) {
            const bool removed = pal_goo_stock_free(id, m->slot) && pal_goo_stock_remove(id, m->slot);
            if (removed && pickup_winner(m->world.status))
                report("free removed", m, m->world.status, m->slot_cycle);
            m->slot = 0;
        }
        if (m->world.status != FREE || m->slot_cycle == cycle) continue;
        m->slot = pal_goo_stock_spawn(id);
        if (!m->slot) continue;
        m->slot_cycle = cycle;
        report("replayed", m, seat, cycle);
    }
}

static void publish_world(Rows *rows, Header *header, const World *world, bool modern)
{
    if (modern) rows->modern[header->count++] = *world;
    else rows->legacy[header->count++] = (Row){.id = world->id, .source = world->source,
        .status = world->status == EXPIRED ? LEGACY_EXPIRED : world->status,
        .cycle = world->cycle, .offer = world->acks[0].offer, .related = world->acks[0].related};
}

static void publish(void)
{
    if (++tx_sequence == 0) ++tx_sequence;
    const bool modern = seat == HOST && multiseat;
    Header header = {{'X','G','O', modern ? '2' : '1'}, visit, tx_sequence, (uint16_t)level, 0, 0, 0};
    Rows rows;
    /* The host keeps one historical receipt per guest. Settle popped pickups in order. */
    const PickupAward claim = seat != HOST && award_count ? awards[0] :
        (PickupAward){.id = carry.id, .cycle = carry.cycle, .winner = carry.winner};
    for (unsigned i = 0; i < size; ++i) {
        const Machine *m = &machines[i];
        if (seat == HOST) {
            if (m->world.cycle) publish_world(&rows, &header, &m->world, modern);
        } else {
            const bool claiming = claim.id == m->world.id && !claim.winner;
            if (!m->local_offer && !claiming) continue;
            rows.legacy[header.count++] = (Row){
                .id = m->world.id, .status = claiming ? CLAIM_CYCLE : 0,
                .offer = m->local_offer, .related = m->offer_basis,
                .claim = claiming ? claim.cycle : 0};
        }
    }
    if (seat == HOST) {
        for (unsigned i = 0; i < (modern ? GUESTS : 1); ++i) {
            const PickupAward claim = inboxes[i].claim;
            if (!claim.winner) continue;
            const Machine *m = machine_for(claim.id, false);
            if (claim.cycle == m->world.cycle) continue;
            const World receipt = {.id = claim.id, .source = claim.winner,
                                   .status = claim.winner, .cycle = claim.cycle};
            publish_world(&rows, &header, &receipt, modern);
        }
    }
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const size_t count = header.count, row_size = modern ? sizeof(World) : sizeof(Row);
    const bool written = pal_fwrite(&header, sizeof header, 1, file) == 1 && pal_fwrite(&rows, row_size, count, file) == count;
    if (pal_fclose(file) == 0 && written && pal_replace_file(temporary, outgoing)) dirty = false;
}

static void change_room(uint32_t next_room)
{
    if (next_room == room) return;
    room = next_room;
    for (unsigned i = 0; i < size; ++i) {
        machines[i].slot = machines[i].slot_cycle = machines[i].pending_slot = 0;
        machines[i].deposited = false;
    }
    if (carry.id) dirty |= seat != HOST;
    carry = (Carry){0};
    pickup.id = 0;
    popping = 0;
}

void pal_goo_poll(unsigned owner, uint32_t next_visit, uint32_t next_level, uint32_t next_room, uint64_t now)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        configured = false;
        enabled = false;
        seat = 0;
    }
    if (!configured) {
        if (owner != HOST && owner != GUEST) return;
        const char *dir = getenv("CITH_SESSION_DIR"), *opt = PAL_ENV(GOO),
                   *logging = PAL_ENV(GOO_TRACE), *actual = PAL_ENV(SEAT);
        seat = actual && *actual >= '1' && *actual <= '0' + PAL_LAST_GUEST && !actual[1]
            ? (unsigned)(*actual - '0') : actual ? 0 : owner;
        multiseat = actual != NULL;
        enabled = dir && *dir && (!opt || strcmp(opt, "0")) &&
                  (owner == HOST ? seat == HOST : seat >= GUEST) &&
                  make_path(incoming, dir, 3 - owner, "") && make_path(outgoing, dir, owner, "") &&
                  make_path(temporary, dir, owner, ".tmp");
        trace = logging && !strcmp(logging, "1");
        configured = true;
    }
    if (!enabled) return;
    if (popping && next_visit == visit && next_level == level) observe_popped_carry(now);
    if (!next_visit || next_level < 3 || next_level > 46 || next_room >= ROOMS) {
        change_room(ROOMS);
        return;
    }
    if (visit != next_visit || level != next_level) {
        change_room(ROOMS);
        visit = next_visit;
        level = next_level;
        size = rx_sequence = 0;
        award_count = 0;
        memset(inboxes, 0, sizeof inboxes);
        dirty = true;
        next_poll = now;
    }
    change_room(next_room);
    local_outputs(now);
    observe_carry(pal_goo_stock_held());
    if (now < next_poll) return;
    next_poll = now + POLL_MS;
    if (seat == HOST) {
        const unsigned first = pal_guest_inbox_first(true), last = pal_guest_inbox_last(first);
        for (unsigned guest = first; guest <= last; ++guest) receive_guest(guest, now);
    } else receive_host();
    resolve_carry();
    update_outputs(now);
    if (dirty) publish();
}
