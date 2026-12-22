#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-enemy-capture.h"
#include "pal-env.h"
#include "pal-enemy-capture-stock.h"
#include "pal-motion.h"
#include "pal-seat-inbox.h"
#include "pal-platform.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HOST = 1, GUEST = 2, MAX_ROWS = 128, ROOM_COUNT = 8, CAPTURED = 1,
#ifndef CITH_TARGET_PS2
       CAPTURE_RETURN = CITH_VA_00025BE2, LIVE = CITH_VA_00318BA4, RETIRED = CITH_VA_00318C24,
       LOOSE_CAPTURE_RETURN = CITH_VA_000C74E2, LOOSE_LIVE = CITH_VA_00262EB8, LOOSE_RETIRED = CITH_VA_00262EBC
#endif
};
enum { HELD = 3, RELEASED = 4 };
enum { FLOAT_VALID = 1, HOLDER_ACTIVE = 2, HOLDER_DEPARTED = 4 };

typedef struct {
    char tag[4];
    uint32_t visit, sequence;
    uint16_t level, room, count, reserved;
} Header;

typedef struct {
    uint32_t placement, generation, pickup_generation;
    uint16_t room, model;
    uint8_t status, owner, pickup_owner, flags;
    float position[4];
} Row;

typedef struct { Header header; Row rows[MAX_ROWS]; } Packet;
typedef struct { uint32_t generation; uint8_t status; } Receipt;
typedef struct { uint64_t connection; uint32_t sequence; } Inbox;
typedef struct {
    PalEnemyIdentity id;
    Receipt local, remote;
    uint32_t generation, observed_generation, observed_load;
    uint32_t retired_load, retired_generation;
    uint32_t pickup_request, pickup_generation, remote_holder_generation, popped_pickup;
    uint8_t pickup_owner, remote_holder;
    uint8_t capture_owner;
    unsigned merged_seats;
    bool mirrored_float, local_holder, remote_float;
    bool logged_carry;
    float local_position[4], remote_position[4];
    bool local_float;
} Entry;

_Static_assert(sizeof(Header) == 20 && sizeof(Row) == 36, "PAL XEC3 wire layout");

static Entry entries[MAX_ROWS];
static Inbox guest_inboxes[PAL_LAST_GUEST + 1];
static unsigned size, seat;
static uint32_t visit, level, room, load, tx_sequence, rx_sequence, remote_room;
static uint64_t motion_at;
static bool ready, enabled, trace, multiseat;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];

static bool make_path(char *out, const char *dir, unsigned owner, const char *suffix)
{
    int n = snprintf(out, PATH_MAX, "%s/xbox.enemy.capture%s%s", dir, owner == GUEST ? ".guest" : "", suffix);
    return n >= 0 && n < PATH_MAX;
}

static Entry *entry_for(PalEnemyIdentity id, bool create)
{
    for (unsigned i = 0; i < size; ++i) {
        Entry *entry = &entries[i];
        if (entry->id.placement == id.placement && entry->id.room == id.room && entry->id.model == id.model)
            return entry;
    }
    if (!create || size == MAX_ROWS) return NULL;
    Entry *entry = &entries[size++];
    *entry = (Entry){.id = id};
    return entry;
}

static void report(const char *action, const Entry *entry, unsigned owner, uint32_t generation)
{
    if (trace) fprintf(stderr, "coop enemy capture: %s owner=%u level=%u room=%u placement=0x%x model=%u "
                       "generation=%u\n", action, owner, level, (unsigned)entry->id.room,
                       entry->id.placement, (unsigned)entry->id.model, generation);
}

static unsigned pickup_winner(const Entry *entry)
{
    return entry->pickup_generation == entry->generation ? entry->pickup_owner : 0;
}

static bool pickup_popped_unacked(const Entry *entry)
{
    return entry->popped_pickup && entry->popped_pickup == entry->generation && !pickup_winner(entry);
}

static bool peer_capture(const Entry *entry)
{
    return entry->remote.status == HELD && entry->remote.generation == entry->generation;
}

static bool peer_active(const Entry *entry)
{
    const unsigned winner = pickup_winner(entry);
    if (!winner) return peer_capture(entry) && (!multiseat || entry->capture_owner != seat);
    return winner != seat && entry->remote_holder_generation == entry->generation &&
           entry->remote_holder == HOLDER_ACTIVE;
}

static bool closed_episode(const Entry *entry)
{
    return multiseat && entry->remote.generation == entry->generation && entry->remote.status == RELEASED;
}

static bool pickup_closed(const Entry *entry)
{
    /* A loose Goo's free float may expire before an actual remote touch arrives. */
    return closed_episode(entry) && entry->id.model != PAL_CAPTURE_LOOSE_GOO;
}

static void set_capture_source(Entry *entry, unsigned owner, uint32_t generation)
{
    entry->remote = (Receipt){generation, HELD};
    entry->capture_owner = (uint8_t)owner;
    entry->remote_holder = 0;
    entry->remote_float = false;
    entry->merged_seats = 0;
    if (generation > entry->generation) {
        entry->generation = generation;
        entry->local_holder = false;
        entry->logged_carry = false;
    }
}

static void merge_capture(Entry *entry, unsigned owner)
{
    if (entry->merged_seats & (1u << owner)) return;
    entry->merged_seats |= 1u << owner;
    report("merged", entry, owner, entry->generation);
}

static void finish_episode(Entry *entry)
{
    entry->remote.status = RELEASED;
    entry->remote_float = false;
    if (pickup_winner(entry)) {
        entry->remote_holder = HOLDER_DEPARTED;
        entry->remote_holder_generation = entry->generation;
    }
}

static bool remote_holds(uint16_t stock_level, PalEnemyIdentity id)
{
    if (!ready || stock_level != level || id.room != room) return false;
    const Entry *entry = entry_for(id, false);
    return entry && peer_active(entry);
}

static void award_pickup(Entry *entry, unsigned owner, uint32_t generation)
{
    if (generation <= entry->pickup_generation) return;
    entry->pickup_generation = generation;
    entry->pickup_owner = (uint8_t)owner;
    report("pickup awarded", entry, owner, generation);
}

static void observe_pickup(Entry *entry)
{
    const uint32_t generation = entry->generation;
    entry->local_holder = true;
    if (entry->pickup_request == generation) return;
    entry->pickup_request = generation;
    report("picked", entry, seat, generation);
    if (seat == HOST) award_pickup(entry, HOST, generation);
}

void pal_enemy_capture_carry_popping(void)
{
    if (!ready) return;
    for (unsigned i = 0; i < size; ++i) {
        Entry *entry = &entries[i];
        if (entry->id.room != room || !entry->generation ||
            !pal_enemy_capture_stock_local_carries((uint16_t)level, entry->id)) continue;
        const unsigned winner = pickup_winner(entry);
        const bool stale_local = multiseat && entry->observed_load == load &&
                                 entry->observed_generation != entry->generation;
        if (stale_local || pickup_closed(entry) || (winner && winner != seat)) return;
        observe_pickup(entry);
        /* A real pickup can be followed by Down before either network poll. */
        entry->popped_pickup = entry->generation;
        entry->local_holder = false;
        return;
    }
}

static bool can_launch(uint16_t stock_level, PalEnemyIdentity id)
{
    if (!ready || stock_level != level || id.room != room) return true;
    Entry *entry = entry_for(id, false);
    if (!entry || !entry->generation) return true;
    if (pickup_closed(entry) || (multiseat && entry->observed_load == load &&
                                 entry->observed_generation != entry->generation)) return false;
    observe_pickup(entry);
    return pickup_winner(entry) == seat;
}

static bool resolve_local_capture(uint32_t actor, bool loose_goo, PalEnemyIdentity *out)
{
    if (loose_goo) {
        const uint16_t loose = pal_loose_goo_id(actor);
        if (!loose || (loose & 15u) != room) return false;
        *out = (PalEnemyIdentity){loose, (uint16_t)room, PAL_CAPTURE_LOOSE_GOO, CAPTURED};
        float sample[4];
        return pal_enemy_capture_stock_float_sample((uint16_t)level, *out, sample);
    }
    return pal_enemy_authored_combat(actor, out) && out->phase == CAPTURED && out->room == room;
}

static void commit_local_capture(PalEnemyIdentity id)
{
    Entry *entry = entry_for(id, true);
    if (!entry || entry->local.status == HELD) return;

    /* A real local hit already happened. A peer holding this episode can overlap it. */
    const bool same_episode = multiseat ? peer_capture(entry) &&
        (pickup_winner(entry) || entry->capture_owner != seat) :
        peer_active(entry) && entry->local.generation != entry->generation;
    if (!same_episode && entry->generation != UINT32_MAX) {
        ++entry->generation;
        entry->local_holder = false;
    }
    entry->local = (Receipt){entry->generation, HELD};
    entry->observed_load = load;
    entry->observed_generation = entry->generation;
    entry->mirrored_float = false;
    entry->logged_carry = false;
    report("committed", entry, seat, entry->generation);
    if (multiseat) {
        if (seat == HOST && entry->remote.generation < entry->generation)
            set_capture_source(entry, seat, entry->generation);
        else if (peer_active(entry)) merge_capture(entry, entry->capture_owner);
    } else if (peer_active(entry)) report("merged", entry, 3 - seat, entry->generation);
}

void pal_enemy_capture_local_captured(uint32_t actor, bool loose_goo)
{
    if (!ready || pal_enemy_capture_stock_replaying(actor)) return;
    PalEnemyIdentity id;
    if (!resolve_local_capture(actor, loose_goo, &id)) return;
    commit_local_capture(id);
}

void pal_enemy_capture_moved(uint32_t pc, uint32_t actor, uint32_t from, uint32_t to, uint32_t result)
{
#ifndef CITH_TARGET_PS2
    if (!ready || result || pal_enemy_capture_stock_replaying(actor)) return;
    const bool loose_goo = (pc == LOOSE_CAPTURE_RETURN && from == LOOSE_LIVE && to == LOOSE_RETIRED);
    if (!loose_goo && (pc != CAPTURE_RETURN || from != LIVE || to != RETIRED)) return;
    PalEnemyIdentity id;
    if (!resolve_local_capture(actor, loose_goo, &id)) return;
    commit_local_capture(id);
#else
    (void)pc;
    (void)actor;
    (void)from;
    (void)to;
    (void)result;
#endif
}

static bool valid_position(const float position[4])
{
    return fabsf(position[0]) < 1e8f && fabsf(position[1]) < 1e8f && fabsf(position[2]) < 1e8f &&
           position[3] >= 0 && position[3] < 1e6f;
}

static bool read_packet(PalFile *file, Packet *packet, uint32_t *sequence)
{
    Header *header = &packet->header;
    bool valid = pal_fread(header, sizeof *header, 1, file) == 1 && memcmp(header->tag, "XEC3", 4) == 0 &&
                 header->visit == visit && header->level == level && header->room < ROOM_COUNT &&
                 header->count <= MAX_ROWS && header->sequence && (!*sequence ||
                 (header->sequence != *sequence && header->sequence - *sequence < 0x80000000u)) &&
                 pal_fread(packet->rows, sizeof packet->rows[0], header->count, file) == header->count && pal_fgetc(file) == EOF;
    pal_fclose(file);
    if (valid) *sequence = header->sequence;
    return valid;
}

static void receive_legacy(void)
{
    PalFile *file = pal_fopen(incoming, "rb");
    if (!file) {
        if (errno == ENOENT && rx_sequence) {
            rx_sequence = 0;
            for (unsigned i = 0; i < size; ++i) {
                entries[i].remote = (Receipt){0};
                entries[i].remote_float = false;
                entries[i].remote_holder = 0;
            }
        }
        return;
    }
    Packet packet;
    Header *header = &packet.header;
    if (!read_packet(file, &packet, &rx_sequence)) return;
    remote_room = header->room;
    for (unsigned i = 0; i < header->count; ++i) {
        const Row row = packet.rows[i];
        const bool capture = row.generation && (row.status == HELD || row.status == RELEASED);
        const bool pickup = row.pickup_generation && (row.pickup_owner == HOST || row.pickup_owner == GUEST);
        const unsigned holder = row.flags & HOLDER_DEPARTED ? HOLDER_DEPARTED : row.flags & HOLDER_ACTIVE;
        if (row.room >= ROOM_COUNT || row.owner != 3 - seat || (!capture && !pickup && !holder)) continue;
        const PalEnemyIdentity id = {.placement = row.placement, .room = row.room, .model = row.model};
        Entry *entry = entry_for(id, true);
        if (!entry) continue;
        if (capture && (row.generation > entry->remote.generation ||
                        (row.generation == entry->remote.generation && row.status > entry->remote.status))) {
            entry->remote = (Receipt){row.generation, row.status};
            if (row.generation > entry->generation) {
                entry->generation = row.generation;
                entry->local_holder = false;
                entry->logged_carry = false;
            }
            if (peer_capture(entry) && entry->local.generation == row.generation)
                report("merged", entry, row.owner, row.generation);
        }
        if (capture && row.generation == entry->remote.generation) {
            entry->remote_float = entry->remote.status == HELD && row.status == HELD &&
                                  (row.flags & FLOAT_VALID) && valid_position(row.position);
            if (entry->remote_float) memcpy(entry->remote_position, row.position, sizeof row.position);
        }
        if (holder && row.generation && (row.generation > entry->remote_holder_generation ||
            (row.generation == entry->remote_holder_generation && entry->remote_holder != HOLDER_DEPARTED))) {
            entry->remote_holder_generation = row.generation;
            entry->remote_holder = (uint8_t)holder;
        }
        if (!pickup) continue;
        if (seat == HOST) {
            if (row.pickup_owner == GUEST && holder &&
                row.generation == row.pickup_generation && row.pickup_generation == entry->generation &&
                (entry->local.generation == row.generation || entry->remote.generation == row.generation))
                award_pickup(entry, GUEST, row.pickup_generation);
        } else if (row.pickup_generation > entry->pickup_generation) {
            entry->pickup_generation = row.pickup_generation;
            entry->pickup_owner = (uint8_t)row.pickup_owner;
        }
    }
}

static unsigned row_holder(const Row *row)
{
    return row->flags & HOLDER_DEPARTED ? HOLDER_DEPARTED : row->flags & HOLDER_ACTIVE;
}

static void read_float_sample(Entry *entry, const Row *row)
{
    entry->remote_float = row->status == HELD && (row->flags & FLOAT_VALID) && valid_position(row->position);
    if (entry->remote_float) memcpy(entry->remote_position, row->position, sizeof row->position);
}

static void receive_guest_row(const Row *row, unsigned sender)
{
    if (!row->generation || row->room >= ROOM_COUNT || row->owner != sender) return;
    const unsigned holder = row_holder(row);
    const bool claiming = holder && row->pickup_owner == sender && row->pickup_generation == row->generation;
    const bool source = row->status == HELD || (row->status == RELEASED && claiming && holder == HOLDER_DEPARTED);
    const PalEnemyIdentity id = {.placement = row->placement, .room = row->room, .model = row->model};
    Entry *entry = entry_for(id, source);
    if (!entry) return;

    if (source && row->generation > entry->remote.generation) {
        /* Only the free bubble's source can reach its next episode before we read the expiration. */
        if (entry->remote.status == HELD && (pickup_winner(entry) || entry->capture_owner != sender)) return;
        set_capture_source(entry, sender, row->generation);
    }
    if (row->generation != entry->remote.generation || row->generation != entry->generation ||
        (entry->remote.status != HELD && entry->id.model != PAL_CAPTURE_LOOSE_GOO)) return;

    if (row->status == HELD && entry->capture_owner != sender) merge_capture(entry, sender);
    if (claiming) award_pickup(entry, sender, row->generation);

    const unsigned winner = pickup_winner(entry);
    if (winner) {
        entry->remote_float = false;
        if (winner == sender && holder == HOLDER_DEPARTED) finish_episode(entry);
        else if (winner == sender && holder == HOLDER_ACTIVE) {
            entry->remote_holder = HOLDER_ACTIVE;
            entry->remote_holder_generation = entry->generation;
        }
    } else if (entry->capture_owner == sender) {
        if (row->status == RELEASED) finish_episode(entry);
        else if (row->status == HELD) read_float_sample(entry, row);
    }
}

static void receive_host_row(const Row *row)
{
    if (!row->generation || row->room >= ROOM_COUNT || !row->owner || row->owner > PAL_LAST_GUEST ||
        (row->status != HELD && row->status != RELEASED)) return;
    const PalEnemyIdentity id = {.placement = row->placement, .room = row->room, .model = row->model};
    Entry *entry = entry_for(id, true);
    if (!entry || row->generation < entry->remote.generation || row->generation < entry->generation) return;
    if (row->generation == entry->remote.generation &&
        (entry->capture_owner != row->owner || entry->remote.status > row->status)) return;
    if (row->generation > entry->remote.generation) {
        set_capture_source(entry, row->owner, row->generation);
        if (row->status == HELD && row->owner != seat && entry->local.generation == row->generation)
            merge_capture(entry, row->owner);
    }
    if (row->pickup_generation == row->generation && row->pickup_generation > entry->pickup_generation &&
        row->pickup_owner && row->pickup_owner <= PAL_LAST_GUEST) {
        entry->pickup_generation = row->pickup_generation;
        entry->pickup_owner = row->pickup_owner;
    }
    if (row->status == RELEASED &&
        !(id.model == PAL_CAPTURE_LOOSE_GOO && pickup_winner(entry) && row_holder(row) == HOLDER_ACTIVE))
        finish_episode(entry);
    else {
        read_float_sample(entry, row);
        entry->remote_holder = (uint8_t)row_holder(row);
        entry->remote_holder_generation = row->generation;
    }
}

static void receive_multiseat(void)
{
    Packet packet;
    if (seat != HOST) {
        PalFile *file = pal_fopen(incoming, "rb");
        if (!file || !read_packet(file, &packet, &rx_sequence)) return;
        for (unsigned i = 0; i < packet.header.count; ++i) receive_host_row(&packet.rows[i]);
        return;
    }
    for (unsigned sender = PAL_FIRST_GUEST; sender <= PAL_LAST_GUEST; ++sender) {
        Inbox *inbox = &guest_inboxes[sender];
        uint64_t connection;
        PalFile *file = pal_guest_inbox_open(incoming, sender, &connection);
        if (connection != inbox->connection) {
            if (inbox->connection) {
                for (unsigned i = 0; i < size; ++i) {
                    Entry *entry = &entries[i];
                    const unsigned winner = pickup_winner(entry);
                    if ((peer_capture(entry) || (winner && peer_active(entry))) &&
                        (winner ? winner : entry->capture_owner) == sender)
                        finish_episode(entry);
                }
            }
            *inbox = (Inbox){.connection = connection};
        }
        if (!file || !read_packet(file, &packet, &inbox->sequence)) continue;
        for (unsigned i = 0; i < packet.header.count; ++i) receive_guest_row(&packet.rows[i], sender);
    }
}

static void update_host_episode(Entry *entry)
{
    if (!multiseat || seat != HOST) return;
    const unsigned winner = pickup_winner(entry);
    if (!peer_capture(entry) && !(entry->id.model == PAL_CAPTURE_LOOSE_GOO && winner == HOST)) return;
    if (winner == HOST) {
        if (!entry->local_holder) finish_episode(entry);
        else {
            entry->remote_holder = HOLDER_ACTIVE;
            entry->remote_holder_generation = entry->generation;
            entry->remote_float = false;
        }
    } else if (!winner && entry->capture_owner == HOST) {
        if (entry->local.status == RELEASED) finish_episode(entry);
        else {
            entry->remote_float = entry->local_float && valid_position(entry->local_position);
            if (entry->remote_float) memcpy(entry->remote_position, entry->local_position, sizeof entry->remote_position);
        }
    }
}

static void update_entries(void)
{
    const uint16_t stock_level = (uint16_t)level;
    for (unsigned i = 0; i < size; ++i) {
        Entry *entry = &entries[i];
        const bool here = entry->id.room == room;
        const bool observed = entry->observed_load == load && entry->observed_generation == entry->generation;
        const bool stale_local = multiseat && entry->observed_load == load && !observed;
        bool holds = here && pal_enemy_capture_stock_local_holds(stock_level, entry->id);
        entry->local_float = holds && pal_enemy_capture_stock_float_sample(stock_level, entry->id,
                                                                            entry->local_position);
        if (holds && pal_enemy_capture_stock_local_carries(stock_level, entry->id)) {
            if (!stale_local && !pickup_closed(entry)) observe_pickup(entry);
            if (!stale_local && !pickup_closed(entry) && pickup_winner(entry) == seat) {
                if (!entry->logged_carry) report("held", entry, seat, entry->generation);
                entry->logged_carry = true;
            } else if ((pickup_winner(entry) || stale_local || pickup_closed(entry)) &&
                       pal_enemy_capture_stock_drop_carry(stock_level, entry->id)) {
                report("pickup denied", entry, seat, entry->generation);
                holds = entry->local_float;
            }
        }
        const unsigned winner = pickup_winner(entry);
        const bool remote_active = peer_active(entry);
        const bool popped_unacked = pickup_popped_unacked(entry);
        const bool remote_expired = multiseat ? stale_local || closed_episode(entry) :
                                    observed && entry->mirrored_float && remote_room == room &&
                                    entry->remote.generation == entry->generation && entry->remote.status == RELEASED;
        if (entry->local_float && ((winner && winner != seat) ||
                                  remote_expired || popped_unacked)) {
            pal_enemy_capture_stock_remove_float(stock_level, entry->id);
            if (winner && winner != seat) report("free removed", entry, winner, entry->generation);
            entry->local_float = false;
            holds = pal_enemy_capture_stock_local_holds(stock_level, entry->id);
        }
        if (!holds) entry->local_holder = false;
        if (entry->local.status == HELD && (!holds || entry->local.generation != entry->generation)) {
            /* The stock loader also clears the bubble pools before the next room is ready. */
            entry->local.status = RELEASED;
            report("released", entry, seat, entry->local.generation);
        }
        update_host_episode(entry);
        if (!here || !remote_active || popped_unacked) continue;
        if (!winner && entry->remote_float) {
            if (!holds && !observed &&
                pal_enemy_capture_stock_make_float(stock_level, entry->id, entry->remote_position)) {
                entry->observed_load = load;
                entry->observed_generation = entry->generation;
                entry->mirrored_float = entry->local_float = true;
                report("replayed", entry, multiseat ? entry->capture_owner : 3 - seat, entry->generation);
            }
        } else if (!holds && !observed &&
                   (entry->retired_load != load || entry->retired_generation != entry->generation) &&
                   pal_enemy_capture_stock_replay(stock_level, entry->id)) {
            /* A peer already carrying has no free pickup to create here. */
            entry->retired_load = load;
            entry->retired_generation = entry->generation;
        }
    }
}

static void publish(void)
{
    if (++tx_sequence == 0) ++tx_sequence;
    Packet packet = {.header = {{'X','E','C','3'}, visit, tx_sequence, (uint16_t)level, (uint16_t)room, 0, 0}};
    for (unsigned i = 0; i < size; ++i) {
        const Entry *entry = &entries[i];
        const unsigned winner = pickup_winner(entry);
        if (multiseat && seat == HOST) {
            if (!entry->remote.status) continue;
            const bool free = !winner && entry->remote_float;
            Row *row = &packet.rows[packet.header.count++];
            *row = (Row){
                .placement = entry->id.placement, .generation = entry->remote.generation,
                .pickup_generation = winner ? entry->pickup_generation : 0,
                .room = entry->id.room, .model = entry->id.model,
                .status = entry->remote.status, .owner = entry->capture_owner, .pickup_owner = (uint8_t)winner,
                .flags = winner ? entry->remote_holder : free ? FLOAT_VALID : 0};
            if (free) memcpy(row->position, entry->remote_position, sizeof row->position);
            continue;
        }
        const bool touched = entry->pickup_request && entry->pickup_request == entry->generation;
        const bool proposing = seat != HOST && touched && (!winner || winner == seat) &&
                               (entry->local_holder || pickup_popped_unacked(entry));
        const uint32_t pickup_generation = seat == HOST ? entry->pickup_generation :
                                           proposing ? entry->pickup_request : 0;
        const unsigned holder = touched && (!winner || winner == seat) ?
                                (entry->local_holder ? HOLDER_ACTIVE : HOLDER_DEPARTED) : 0;
        if (!entry->local.status && !pickup_generation && !holder) continue;
        const uint32_t generation = holder ? entry->generation : entry->local.generation;
        const bool own_float = entry->local_float && !winner && !entry->mirrored_float &&
                               entry->local.status == HELD && valid_position(entry->local_position);
        Row *row = &packet.rows[packet.header.count++];
        *row = (Row){
            .placement = entry->id.placement, .generation = generation,
            .pickup_generation = pickup_generation, .room = entry->id.room, .model = entry->id.model,
            .status = generation == entry->local.generation ? entry->local.status : 0, .owner = (uint8_t)seat,
            .pickup_owner = seat == HOST ? entry->pickup_owner : proposing ? (uint8_t)seat : 0,
            .flags = (uint8_t)(holder | (own_float ? FLOAT_VALID : 0))};
        if (own_float) memcpy(row->position, entry->local_position, sizeof row->position);
    }
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const size_t count = packet.header.count;
    const bool written = pal_fwrite(&packet.header, sizeof packet.header, 1, file) == 1 &&
                         pal_fwrite(packet.rows, sizeof packet.rows[0], count, file) == count;
    if (pal_fclose(file) == 0 && written) pal_replace_file(temporary, outgoing);
}

void pal_enemy_capture_frame(uint64_t now_ms)
{
    if (!ready || now_ms <= motion_at) return;
    const uint64_t elapsed = motion_at ? now_ms - motion_at : 0;
    motion_at = now_ms;
    if (!elapsed) return;
    const float weight = pal_motion_weight(elapsed < 50 ? (float)elapsed : 50.f, 70.f);
    for (unsigned i = 0; i < size; ++i) {
        const Entry *entry = &entries[i];
        if (entry->id.room == room && entry->local_float && entry->remote_float &&
            (entry->mirrored_float || (multiseat ? entry->capture_owner != seat : seat == GUEST)) &&
            !pickup_winner(entry) && peer_capture(entry))
            pal_enemy_capture_stock_move_float((uint16_t)level, entry->id, entry->remote_position, weight);
    }
}

void pal_enemy_capture_suspend(void)
{
    ready = false;
    motion_at = 0;
}

void pal_enemy_capture_poll(unsigned next_seat, uint32_t next_visit, uint32_t next_level, uint32_t next_room,
                             uint64_t now_ms)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        seat = 0;
        ready = false;
        enabled = false;
        visit = level = room = 0;
        size = rx_sequence = tx_sequence = remote_room = 0;
        motion_at = 0;
        memset(guest_inboxes, 0, sizeof guest_inboxes);
        memset(entries, 0, sizeof entries);
    }
    if (!seat) {
        const char *dir = getenv("CITH_SESSION_DIR"), *logging = PAL_ENV(ENEMY_TRACE);
        const char *opt = PAL_ENV(ENEMY_CAPTURE), *actual = PAL_ENV(SEAT);
        if (next_seat != HOST && next_seat != GUEST) return;
        if (actual && (*actual < '1' || *actual > '0' + PAL_LAST_GUEST || actual[1])) return;
        multiseat = actual != NULL;
        seat = actual ? (unsigned)(*actual - '0') : next_seat;
        enabled = (!opt || strcmp(opt, "1") == 0) && dir && *dir &&
                  make_path(incoming, dir, 3 - next_seat, "") && make_path(outgoing, dir, next_seat, "") &&
                  make_path(temporary, dir, next_seat, ".tmp");
        if (enabled) pal_enemy_capture_stock_hooks(remote_holds, can_launch);
        trace = logging && strcmp(logging, "1") == 0;
    }
    if (!enabled || next_room >= ROOM_COUNT) return;
    if (!ready || next_room != room || next_visit != visit || next_level != level) {
        ++load;
        motion_at = now_ms;
    }
    if (next_visit != visit || next_level != level) {
        size = rx_sequence = 0;
        memset(guest_inboxes, 0, sizeof guest_inboxes);
    }
    visit = next_visit;
    level = next_level;
    room = next_room;
    ready = true;
    if (multiseat) receive_multiseat();
    else receive_legacy();
    update_entries();
    publish();
}
