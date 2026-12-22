#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-magic-sync.h"
#include "pal-env.h"
#include "pal-seat-inbox.h"
#include "pal-team.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#endif
#include "pal-platform.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    HOST = 1, GUEST = 2, MAX_ROWS = 8192, LEVEL_COUNT = 47, ID_SLOTS = 4096, HOUSE = 1,
#ifndef CITH_TARGET_PS2
    DEATH_PENDING = CITH_VA_00262EE0, CURRENT_LEVEL = CITH_VA_00262F90,
#endif
};

/* visit/wipe: the host's checkpoint stamp (pal_team_checkpoint_mark); zero from guests. */
typedef struct { char tag[4]; uint32_t count, visit, wipe; } Header;
typedef struct {
    uint32_t count;
    PalMagicKey keys[MAX_ROWS];
    uint8_t seen[LEVEL_COUNT][ID_SLOTS / 8];
} Journal;

_Static_assert(sizeof(Header) == 16 && sizeof(PalMagicKey) == 8, "PAL Magic wire layout");

static int role = -1;
static bool trace, dirty, awaiting_host;
static char incoming[PATH_MAX], outgoing[PATH_MAX], temporary[PATH_MAX];
static uint64_t next_poll;
static Journal shared, pending;
static PalMagicKey received[MAX_ROWS];
static uint16_t host_scores[LEVEL_COUNT], host_clappers[LEVEL_COUNT];
static bool have_host_scores, have_host_clappers;
static uint8_t host_lives;
static bool have_host_lives;

#ifndef CITH_TARGET_PS2
void __real_sub_000481C0(void);
static inline bool allow_life_mirror(void)
{
    return !HLE_MEM32(DEATH_PENDING) || HLE_MEM32(CURRENT_LEVEL) == HOUSE;
}
#else
static inline bool allow_life_mirror(void)
{
    return pal_magic_stock_allow_life_mirror();
}
#endif

static bool path(char result[PATH_MAX], const char *dir, const char *file)
{
    int n = snprintf(result, PATH_MAX, "%s/%s", dir, file);
    return n > 0 && n < PATH_MAX;
}

bool pal_magic_sync_enabled(void)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        role = -1;
    }
    if (role < 0) {
        const char *slot = getenv("CITH_SESSION_SLOT"), *dir = getenv("CITH_SESSION_DIR");
        if (!slot || !dir || !*dir) return false;
        const char *verbose = PAL_ENV(MAGIC_TRACE);
        role = 0;
        trace = verbose && strcmp(verbose, "1") == 0;
        if (strcmp(slot, "1") == 0 || strcmp(slot, "2") == 0) {
            bool host = *slot == '1';
            if (path(incoming, dir, host ? "clock.guest" : "clock.host") &&
                path(outgoing, dir, host ? "clock.host" : "clock.guest") &&
                path(temporary, dir, host ? "clock.host.xbox" : "clock.guest.xbox")) role = host ? HOST : GUEST;
        }
    }
    return role != 0;
}

static int key_bit(PalMagicKey key)
{
    unsigned room = key.id & 15, index = key.id >> 4;
    if (key.level < 3 || key.level >= LEVEL_COUNT || !pal_pickup_shared_subtype(key.subtype) ||
        room >= 8 || !index || index >= 512) return -1;
    return (int)(room * 512 + index);
}

static bool contains(const Journal *journal, PalMagicKey key)
{
    int bit = key_bit(key);
    return bit >= 0 && (journal->seen[key.level][bit / 8] & (1u << (bit % 8)));
}

static bool append(Journal *journal, PalMagicKey key)
{
    int bit = key_bit(key);
    if (bit < 0 || journal->count == MAX_ROWS) return false;
    uint8_t *seen = &journal->seen[key.level][bit / 8], mask = 1u << (bit % 8);
    if (*seen & mask) return false;
    *seen |= mask;
    journal->keys[journal->count++] = key;
    return true;
}

static void report(const char *origin, PalMagicKey key)
{
    if (!trace) return;
    if (key.subtype == PAL_PICKUP_HEART)
        fprintf(stderr, "coop heart: %s level=%u id=0x%04x lives=%u\n",
                origin, key.level, key.id, pal_magic_stock_lives());
    else if (key.subtype == PAL_PICKUP_CLAPPER)
        fprintf(stderr, "coop clapper: %s level=%u id=0x%04x total=%u\n",
                origin, key.level, key.id, pal_magic_stock_clappers(key.level));
    else
        fprintf(stderr, "coop magic: %s level=%u id=0x%04x subtype=%u total=%u\n",
                origin, key.level, key.id, key.subtype, pal_magic_stock_score(key.level));
}

void pal_magic_sync_local(PalMagicKey key)
{
    if (!pal_magic_sync_enabled()) return;
    /* The original heart award already wrote the stock bits and queued the life. */
    if (key.subtype != PAL_PICKUP_HEART && !pal_magic_stock_apply(key, false)) return;
    if (append(role == HOST ? &shared : &pending, key)) {
        dirty = true;
        report("local", key);
    }
}

static void receive_from(unsigned seat)
{
    PalFile *in = pal_guest_inbox_open(incoming, seat, NULL);
    if (!in) return;
    Header header;
    bool valid = pal_fread(&header, sizeof(header), 1, in) == 1 && header.count <= MAX_ROWS &&
                 memcmp(header.tag, role == HOST ? "XMR2" : "XMH2", sizeof(header.tag)) == 0 &&
                 pal_fread(received, sizeof(*received), header.count, in) == header.count;
    uint16_t scores[LEVEL_COUNT], clappers[LEVEL_COUNT];
    bool with_scores = false, with_clappers = false;
    int lives = EOF;
    if (valid && role == GUEST) {
        size_t bytes = pal_fread(scores, 1, sizeof(scores), in);
        with_scores = bytes == sizeof(scores);
        valid = with_scores || bytes == 0;
        if (with_scores) lives = pal_fgetc(in);
        if (lives != EOF) {
            bytes = pal_fread(clappers, 1, sizeof(clappers), in);
            with_clappers = bytes == sizeof(clappers);
            valid = with_clappers || bytes == 0;
        }
    }
    valid = valid && pal_fgetc(in) == EOF && !pal_ferror(in);
    pal_fclose(in);
    if (!valid) return;
    /* After a team wipe the host's state counts only once it comes from the host's loaded checkpoint.
       On the host, drop delayed pre-wipe guest reports so they cannot resurrect pickups or credit hearts. */
    if (role == HOST) {
        if (pal_team_guest_checkpoint_stale(header.visit, header.wipe)) return;
    } else {
        awaiting_host = !pal_team_host_checkpoint_ready(header.visit, header.wipe);
        if (awaiting_host) return;
    }
    for (unsigned i = 0; i < header.count; ++i) {
        PalMagicKey key = received[i];
        if (!append(&shared, key) || role != HOST) continue;
        dirty = true;
        /* Credit only on admission, never when replaying a checkpoint's placement bits. */
        if (key.subtype == PAL_PICKUP_HEART && !pal_magic_stock_has(key)) {
            pal_magic_stock_set_lives(pal_magic_stock_lives() + 1);
            report("remote", key);
        }
    }
    if (with_scores) {
        memcpy(host_scores, scores, sizeof host_scores);
        have_host_scores = true;
        if (lives >= 0 && lives <= PAL_TEAM_LIVES_MAX) {
            host_lives = (uint8_t)lives;
            have_host_lives = true;
        }
    }
    if (with_clappers) {
        memcpy(host_clappers, clappers, sizeof host_clappers);
        have_host_clappers = true;
    }
}

static void receive(void)
{
    const unsigned first = pal_guest_inbox_first(role == HOST);
    for (unsigned seat = first; seat <= pal_guest_inbox_last(first); ++seat) receive_from(seat);
}

static void publish(void)
{
    uint16_t scores[LEVEL_COUNT] = {0}, clappers[LEVEL_COUNT] = {0};
    uint8_t lives = 0;
    if (role == HOST) {
        for (unsigned level = 3; level < LEVEL_COUNT; ++level) {
            scores[level] = (uint16_t)pal_magic_stock_score(level);
            clappers[level] = (uint16_t)pal_magic_stock_clappers(level);
        }
        lives = (uint8_t)pal_magic_stock_lives();
        dirty |= !have_host_scores || memcmp(host_scores, scores, sizeof scores) != 0 || host_lives != lives ||
                 memcmp(host_clappers, clappers, sizeof clappers) != 0;
    }
    if (!dirty) return;
    const Journal *journal = role == HOST ? &shared : &pending;
    Header header = {.count = journal->count};
    pal_team_checkpoint_mark(&header.visit, &header.wipe);
    memcpy(header.tag, role == HOST ? "XMH2" : "XMR2", sizeof(header.tag));
    PalFile *out = pal_fopen(temporary, "wb");
    if (!out) return;
    bool written = pal_fwrite(&header, sizeof(header), 1, out) == 1 &&
                   pal_fwrite(journal->keys, sizeof(*journal->keys), journal->count, out) == journal->count;
    if (role == HOST && written)
        written = pal_fwrite(scores, sizeof scores, 1, out) == 1 && pal_fputc(lives, out) != EOF &&
                  pal_fwrite(clappers, sizeof clappers, 1, out) == 1;
    if (pal_fclose(out) != 0 || !written || !pal_replace_file(temporary, outgoing)) return;
    dirty = false;
    if (role == HOST) {
        memcpy(host_scores, scores, sizeof host_scores);
        memcpy(host_clappers, clappers, sizeof host_clappers);
        have_host_scores = true;
        host_lives = lives;
    }
}

static bool award_pickup(PalMagicKey key)
{
    if (role == HOST) return true;
    return key.subtype == PAL_PICKUP_CLAPPER ? !have_host_clappers : !have_host_scores;
}

static void replay(bool retire)
{
    /* A stock checkpoint can rewind both bits and score. The journal outlives that snapshot. */
    if (role == GUEST) {
        for (unsigned i = 0; i < pending.count; ++i) {
            PalMagicKey key = pending.keys[i];
            if (contains(&shared, key)) continue;
            pal_magic_stock_apply(key, award_pickup(key));
            if (retire) pal_magic_stock_remove(key);
        }
    }
    for (unsigned i = 0; i < shared.count; ++i) {
        PalMagicKey key = shared.keys[i];
        bool applied = pal_magic_stock_apply(key, award_pickup(key));
        if (retire) pal_magic_stock_remove(key);
        if (applied && key.subtype != PAL_PICKUP_HEART) report("remote", key);
    }
    if (role == GUEST && have_host_scores) {
        /* Keep local prediction until the host snapshot includes the pickup. */
        unsigned totals[LEVEL_COUNT], clappers[LEVEL_COUNT];
        for (unsigned level = 3; level < LEVEL_COUNT; ++level) {
            totals[level] = host_scores[level];
            clappers[level] = host_clappers[level];
        }
        unsigned lives = host_lives;
        for (unsigned i = 0; i < pending.count; ++i) {
            PalMagicKey key = pending.keys[i];
            if (contains(&shared, key)) continue;
            if (key.subtype == PAL_PICKUP_HEART) ++lives;
            else if (key.subtype == PAL_PICKUP_CLAPPER) ++clappers[key.level];
            else totals[key.level] += pal_magic_stock_value(key);
        }
        for (unsigned level = 3; level < LEVEL_COUNT; ++level) {
            pal_magic_stock_set_score(level, totals[level]);
            if (have_host_clappers) pal_magic_stock_set_clappers(level, clappers[level]);
        }
        /* House init leaves DEATH_PENDING (0x262EE0) set to 1; still mirror host lives in the House. */
        if (have_host_lives && allow_life_mirror())
            pal_magic_stock_set_lives(lives);
    }
}

void pal_magic_sync_poll(uint64_t now)
{
    if (!pal_magic_sync_enabled() || now < next_poll) return;
    next_poll = now + 50;
    receive();
    if (awaiting_host && pal_team_host_checkpoint_ready(0, 0)) awaiting_host = false;
    if (!awaiting_host) replay(true);
    publish();
}

void pal_magic_sync_before_room_sweep(void)
{
    if (pal_magic_sync_enabled()) {
        receive();
        if (awaiting_host && pal_team_host_checkpoint_ready(0, 0)) awaiting_host = false;
        if (!awaiting_host) replay(false);
    }
}

static void clear(Journal *journal)
{
    journal->count = 0;
    memset(journal->seen, 0, sizeof journal->seen);
}

void pal_magic_sync_team_wipe(void)
{
    /* A guest's reports and its copy of the host's state are from before the wipe; the host's checkpoint
       replaces both. */
    if (!pal_magic_sync_enabled() || role != GUEST) return;
    clear(&pending);
    clear(&shared);
    awaiting_host = dirty = true;
    fprintf(stderr, "coop magic: team wipe, waiting for the host's checkpoint\n");
}

void pal_magic_sync_checkpoint_loaded(void)
{
    /* Stock copies the restart snapshot back right after this; from then on that is the host's state. The next
       publish, after the copy, carries it with the checkpoint stamp. */
    if (!pal_magic_sync_enabled() || role != HOST) return;
    clear(&shared);
    dirty = true;
    fprintf(stderr, "coop magic: host checkpoint loaded\n");
}

#ifndef CITH_TARGET_PS2
void __wrap_sub_000481C0(void)
{
    /* The room loader has restored its stock snapshot and is about to sweep collected actors. */
    if (HLE_MEM32(g_esp) == CITH_VA_0009B68D) pal_magic_sync_before_room_sweep();
    __real_sub_000481C0();
}
#endif
