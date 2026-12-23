#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-campaign.h"
#include "pal-env.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#endif
#include "pal-platform.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CITH_TARGET_PS2
enum {
    BOSS_FLAGS = CITH_VA_002CE276, HOUSE_TUTORIAL = CITH_VA_002CE279, STORY = CITH_VA_002CE27C, LEVEL_RECORDS = CITH_VA_002CE284,
    FINISHED_LEVEL = CITH_VA_002CE576, PLACEMENT_BITS = CITH_VA_002CE578,
};
#define CAMP_PTR(xbox_va, save_off) HLE_PTR(xbox_va)
static inline bool camp_ready(void) { return true; }
#else
#define CAMP_PTR(xbox_va, save_off) (pal_campaign_stock_savegame_base() + (save_off))
static inline bool camp_ready(void) { return pal_campaign_stock_savegame_base() != NULL; }
#endif

enum {
    LEVELS = 47, RECORD_SIZE = 16, PLACEMENT_SIZE = 0x400,
    LAST_CHAPTER = 13,
};

typedef struct {
    char magic[4];
    uint8_t boss[3], house_tutorial[2], reserved;
    uint16_t story[2], finished_level;
    uint8_t record[LEVELS][RECORD_SIZE];
    uint8_t placements[LEVELS][PLACEMENT_SIZE];
} Campaign;

_Static_assert(sizeof(Campaign) == 48896, "PAL campaign wire size");

static Campaign snapshot, previous;
static uint32_t campaign_epoch;

void pal_campaign_reset(void)
{
    memset(&previous, 0, sizeof previous);
    campaign_epoch = pal_session_epoch();
}

static void sync_campaign_epoch(void)
{
    const uint32_t epoch = pal_session_epoch();
    if (campaign_epoch != epoch) {
        memset(&previous, 0, sizeof previous);
        campaign_epoch = epoch;
    }
}

static bool path(char result[PATH_MAX], const char *name)
{
    const char *dir = getenv("CITH_SESSION_DIR");
    if (!dir || !*dir) return false;
    const int size = snprintf(result, PATH_MAX, "%s/%s", dir, name);
    return size > 0 && size < PATH_MAX;
}

void pal_campaign_publish(void)
{
    sync_campaign_epoch();
    char output[PATH_MAX], temporary[PATH_MAX];
    if (!camp_ready() || !path(output, "xbox.campaign") || !path(temporary, "xbox.campaign.tmp")) return;
    memcpy(snapshot.magic, "XCG1", sizeof snapshot.magic);
    memcpy(snapshot.boss, CAMP_PTR(BOSS_FLAGS, 0xB6), sizeof snapshot.boss);
    memcpy(snapshot.house_tutorial, CAMP_PTR(HOUSE_TUTORIAL, 0xB9), sizeof snapshot.house_tutorial);
    memcpy(snapshot.story, CAMP_PTR(STORY, 0xBC), sizeof snapshot.story);
    memcpy(&snapshot.finished_level, CAMP_PTR(FINISHED_LEVEL, 0x3B6), sizeof snapshot.finished_level);
    memcpy(snapshot.record, CAMP_PTR(LEVEL_RECORDS, 0xC4), sizeof snapshot.record);
    memcpy(snapshot.placements, CAMP_PTR(PLACEMENT_BITS, 0x3B8), sizeof snapshot.placements);
    if (!memcmp(&snapshot, &previous, sizeof snapshot)) return;

    PalFile *file = pal_fopen(temporary, "wb");
    if (!file) return;
    const bool wrote = pal_fwrite(&snapshot, sizeof snapshot, 1, file) == 1;
    if (pal_fclose(file) == 0 && wrote && pal_replace_file(temporary, output)) previous = snapshot;
}

static bool campaign_needs_reapply(const Campaign *c)
{
    /* Re-apply only if StartNewGameInit / SAVEGAME_reset_substate cleared save RAM
     * back to zero; never overwrite live gameplay progress (e.g. local score bumps). */
    uint16_t live_story[2] = {0, 0};
    uint8_t live_tut[2] = {0, 0};
    memcpy(live_story, CAMP_PTR(STORY, 0xBC), sizeof live_story);
    memcpy(live_tut, CAMP_PTR(HOUSE_TUTORIAL, 0xB9), sizeof live_tut);
    if ((c->story[0] != 0 || c->story[1] != 0) && live_story[0] == 0 && live_story[1] == 0)
        return true;
    if ((c->house_tutorial[0] != 0 && live_tut[0] == 0) ||
        (c->house_tutorial[1] != 0 && live_tut[1] == 0))
        return true;
    return false;
}

bool pal_campaign_receive(void)
{
    sync_campaign_epoch();
    const char *role = getenv("CITH_SESSION_SLOT");
    if (!camp_ready() || !role || strcmp(role, "2") || !PAL_ENV(LOBBY_DIR)) return false;
    char source[PATH_MAX], connected[PATH_MAX];
    if (!path(connected, "peer-connected") || !pal_file_exists(connected) || !path(source, "xbox.campaign"))
        return false;
    PalFile *file = pal_fopen(source, "rb");
    if (!file) return false;
    const bool valid = pal_fread(&snapshot, sizeof snapshot, 1, file) == 1 && pal_fgetc(file) == EOF &&
                       !memcmp(snapshot.magic, "XCG1", sizeof snapshot.magic);
    pal_fclose(file);
    if (!valid) return false;
    if (!memcmp(&snapshot, &previous, sizeof snapshot) && !campaign_needs_reapply(&snapshot)) return true;

    /* Story also indexes the stock campaign table. Keep individual unknown fields local. */
    for (unsigned i = 0; i < 2; ++i)
        if (snapshot.story[i] <= LAST_CHAPTER)
            memcpy(CAMP_PTR(STORY + i * sizeof(uint16_t), 0xBC + i * sizeof(uint16_t)),
                   &snapshot.story[i], sizeof(uint16_t));
    if (snapshot.finished_level < LEVELS)
        memcpy(CAMP_PTR(FINISHED_LEVEL, 0x3B6), &snapshot.finished_level, sizeof snapshot.finished_level);
    memcpy(CAMP_PTR(BOSS_FLAGS, 0xB6), snapshot.boss, sizeof snapshot.boss);
    memcpy(CAMP_PTR(HOUSE_TUTORIAL, 0xB9), snapshot.house_tutorial, sizeof snapshot.house_tutorial);
    memcpy(CAMP_PTR(LEVEL_RECORDS, 0xC4), snapshot.record, sizeof snapshot.record);
    memcpy(CAMP_PTR(PLACEMENT_BITS, 0x3B8), snapshot.placements, sizeof snapshot.placements);
    previous = snapshot;
    fprintf(stderr, "CITH Co-op: applied host campaign story=%u previous=%u\n",
            snapshot.story[0], snapshot.story[1]);
    return true;
}
