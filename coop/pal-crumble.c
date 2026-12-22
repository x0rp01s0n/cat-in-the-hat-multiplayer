#include "pal-crumble.h"
#include "pal-seat-inbox.h"
#include "pal-platform.h"

#include <string.h>

enum { CAPACITY = 128, HOST = 1, GUEST = 2, POLL_MS = 50 };
typedef struct { uint32_t key, at; } Entry;
typedef struct { char tag[4]; uint32_t visit; uint16_t level, count; } Header;
typedef struct { unsigned count; Entry entries[CAPACITY]; } Journal;
_Static_assert(sizeof(Header) == 12 && sizeof(Entry) == 8, "PAL crumble wire layout");

static Journal local, shared;
static uint32_t visit, level, now, cycle, next_poll;
static unsigned role;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];

static bool path(char out[PATH_MAX], const char *dir, const char *leaf)
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, leaf);
    return n > 0 && n < PATH_MAX;
}

static bool recent(Entry event)
{
    return event.key >> 24 >= 1 && event.key >> 24 <= 8 && event.at &&
           (event.at <= now ? now - event.at < cycle : event.at - now <= 500);
}

static void expire(Journal *journal)
{
    unsigned n = 0;
    for (unsigned i = 0; i < journal->count; ++i)
        if (recent(journal->entries[i])) journal->entries[n++] = journal->entries[i];
    journal->count = n;
}

static void add(Journal *journal, Entry event)
{
    if (!recent(event)) return;
    for (unsigned i = 0; i < journal->count; ++i)
        if (journal->entries[i].key == event.key) return;
    if (journal->count < CAPACITY) journal->entries[journal->count++] = event;
}

static void read_journal(PalFile *file, Journal *destination)
{
    if (!file) return;
    Header header;
    Entry entries[CAPACITY];
    const bool read = pal_fread(&header, sizeof header, 1, file) == 1 &&
        !memcmp(header.tag, "XCR1", 4) && header.visit == visit && header.level == level &&
        header.count <= CAPACITY && pal_fread(entries, sizeof *entries, header.count, file) == header.count;
    pal_fclose(file);
    if (!read) return;
    if (role == GUEST) destination->count = 0;
    for (unsigned i = 0; i < header.count; ++i) add(destination, entries[i]);
}

void pal_crumble_poll(unsigned slot, uint32_t next_visit, uint32_t next_level, uint32_t now_ms, uint32_t cycle_ms)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        role = 0;
    }
    if (!role) {
        const char *dir = getenv("CITH_SESSION_DIR");
        if (!dir || (slot != HOST && slot != GUEST) ||
            !path(incoming, dir, slot == HOST ? "xbox.crumble.guest" : "xbox.crumble.host") ||
            !path(outgoing, dir, slot == HOST ? "xbox.crumble.host" : "xbox.crumble.guest") ||
            !path(temporary, dir, "xbox.crumble.tmp")) return;
        role = slot;
    }
    if (visit != next_visit || level != next_level) {
        local.count = shared.count = next_poll = 0;
        visit = next_visit;
        level = next_level;
    }
    now = now_ms;
    cycle = cycle_ms;
    if (!visit || now < next_poll) return;
    next_poll = now + POLL_MS;
    expire(&local);
    expire(&shared);
    if (role == HOST) {
        const unsigned first = pal_guest_inbox_first(true);
        for (unsigned seat = first; seat <= pal_guest_inbox_last(first); ++seat)
            read_journal(pal_guest_inbox_open(incoming, seat, NULL), &shared);
    } else read_journal(pal_fopen(incoming, "rb"), &shared);
    const Journal *send = role == HOST ? &shared : &local;
    const Header header = {{'X','C','R','1'}, visit, level, send->count};
    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    bool written = pal_fwrite(&header, sizeof header, 1, file) == 1 &&
                   pal_fwrite(send->entries, sizeof *send->entries, send->count, file) == send->count;
    if (pal_fclose(file) == 0 && written) pal_replace_file(temporary, outgoing);
}

void pal_crumble_start(uint32_t key, uint32_t at_ms)
{
    if (visit) {
        add(role == HOST ? &shared : &local, (Entry){key, at_ms});
        next_poll = 0;
    }
}

uint32_t pal_crumble_latest(uint32_t key)
{
    for (unsigned i = 0; i < shared.count; ++i)
        if (shared.entries[i].key == key && recent(shared.entries[i])) return shared.entries[i].at;
    return 0;
}
