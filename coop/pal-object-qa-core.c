/* Object QA shared by the Xbox and PS2 builds: room catalog, category filter, selection, the QA tour
 * command files, the preview camera and the local freeze. Guest memory and the stock spawn calls come
 * from the platform side declared in pal-object-qa.h. */
#include "pal-object-qa.h"
#include "pal-camera.h"
#include "pal-env.h"
#include "pal-player.h"
#include "pal-platform.h"

#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

enum {
    CAMERA_PRESET_SIZE = 0x20,
    ROOM_STRIDE = 0x40, PCM = 4, MARKERS = 0x10, PLACEMENTS = 0x1C,
    PCM_MAGIC = 0x000C0900,
    PATH_COUNT = 4, MARKER_COUNT = 0x10, PLACEMENT_COUNT = 0x1C, PATH_TABLE = 0x20,
    MARKER_SIZE = PAL_OBJECT_QA_MARKER_SIZE, MARKER_SIDE = 0xD, MARKER_PRESET = 0xE, MARKER_ID = 0xF,
    PLACEMENT_HEADER = 0x10, POINT_SIZE = 0x10,
    ROOM_LIMIT = 16, MAX_PATHS = 512, MAX_MARKERS = 256, MAX_PLACEMENTS = 4096,
    MAX_SUBTYPES = 256, MAX_TARGETS = ROOM_LIMIT * MAX_PLACEMENTS,
    ITEM = 0, CONTAINER = 1, BLOCKER = 2, DOOR = 3, FISH = 4, SWITCH = 5, LIFT = 6, ZIPLINE = 7, PLATFORM = 8, ENEMY = 10,
    MECHANISM = 11, ROCKET = 12, GOO_BOX = 14, GOO_ITEM = 15, EMITTER = 17, GENERATOR = 18, TRANSFER = 21,
    DRUM_GENERATOR = 27, COG_GENERATOR = 28, GENERATOR_SWITCH_OFFSET = 0x26, BONUS_CHASE_SWITCH = 81,
    CONFIRM = PAL_OBJECT_QA_CONFIRM, PREVIOUS = PAL_OBJECT_QA_PREVIOUS, NEXT = PAL_OBJECT_QA_NEXT,
    FREEZE = PAL_OBJECT_QA_FREEZE, FILTER = PAL_OBJECT_QA_FILTER, SCOPE = PAL_OBJECT_QA_SCOPE,
};

typedef enum { ALL, TRAPS, TRIGGERS, SWITCHES, PLATFORMS, ENEMIES, ITEMS, TRAVERSAL, CATEGORY_COUNT } Category;

typedef struct {
    unsigned room, kind, subtype, placement, rail, node, marker_index, marker_id;
    Category category;
    unsigned side, preset;
    float position[3], anchor[3], tangent[2];
} Target;

static Target targets[MAX_TARGETS], pending;
static unsigned listing[MAX_TARGETS], level_seen, target_count, count, cursor;
static Category category;
static bool selected, preview, frozen, loading, camera_active, panel_open, instances;
static float saved_view[16], saved_camera[16];
static uint32_t saved_visibility;
static atomic_uint shortcuts;
static char caption[80];

static char tour_command[PATH_MAX], tour_ack[PATH_MAX], tour_ack_temp[PATH_MAX];
static uint64_t tour_next_poll, tour_warp_until;
static unsigned tour_seen, tour_pending;
static bool tour_paths_checked, tour_is_warp;
static const Target *tour_door;

#define MAP (pal_object_qa_platform_map())

static void *ptr(uint32_t address)
{
    return pal_object_qa_platform_ptr(address);
}

static uint32_t mem32(uint32_t address)
{
    uint32_t value;
    memcpy(&value, ptr(address), sizeof value);
    return value;
}

static void put32(uint32_t address, uint32_t value)
{
    memcpy(ptr(address), &value, sizeof value);
}

static uint16_t word(uint32_t address)
{
    uint16_t value;
    memcpy(&value, ptr(address), sizeof value);
    return value;
}

static unsigned byte(uint32_t address)
{
    return *(const uint8_t *)ptr(address);
}

static void put_word(uint32_t address, uint16_t value)
{
    memcpy(ptr(address), &value, sizeof value);
}

bool pal_object_qa_enabled(void)
{
    const char *flag = PAL_ENV(OBJECT_QA);
    return flag && !strcmp(flag, "1");
}

void pal_object_qa_press(unsigned keys)
{
    atomic_fetch_or_explicit(&shortcuts, keys, memory_order_relaxed);
}

static bool tour_paths(unsigned seat)
{
    if (!tour_paths_checked) {
        tour_paths_checked = true;
        const char *dir = PAL_ENV(QA_TOUR_DIR);
        if (!pal_path_is_absolute(dir) || !seat || seat > 8 ||
            snprintf(tour_command, sizeof tour_command, "%s/qa-tour-%u.cmd", dir, seat) >= (int)sizeof tour_command ||
            snprintf(tour_ack, sizeof tour_ack, "%s/qa-tour-%u.ack", dir, seat) >= (int)sizeof tour_ack ||
            snprintf(tour_ack_temp, sizeof tour_ack_temp, "%s/qa-tour-%u.ack.tmp", dir, seat) >= (int)sizeof tour_ack_temp)
            tour_command[0] = 0;
    }
    return tour_command[0] != 0;
}

static void tour_reply(unsigned token, const char *result)
{
    FILE *stream = fopen(tour_ack_temp, "wb");
    if (!stream) return;
    const unsigned level = mem32(MAP->level), room = mem32(MAP->room);
    const bool written = fprintf(stream, "%u %s %u %u\n", token, result, level, room) > 0;
    if (fclose(stream) == 0 && written) pal_replace_file(tour_ack_temp, tour_ack);
}

static void tour_complete(const char *result)
{
    if (!tour_pending) return;
    tour_reply(tour_pending, result);
    tour_pending = 0;
    tour_is_warp = false;
}

void pal_object_qa_route_done(const char *result)
{
    if (!tour_is_warp) tour_complete(result);
}

static const char *kind_name(unsigned kind, unsigned subtype)
{
    switch (kind) {
    case ITEM: {
        static const char *const labels[] = {
            "Blue points", "Green points", "Yellow points", "Red points", "Cake slice", "Cupcake",
            "Extra life", "Checkpoint", "Key", "Key", "Key", "Key", "Bonus gem", "Bonus gem", "Pickup", "Clapper",
        };
        return subtype < sizeof labels / sizeof *labels ? labels[subtype] : "Pickup";
    }
    case CONTAINER: return "Breakable crate";
    case BLOCKER: return "Blocking crate";
    case DOOR: return subtype == 0 ? "Level exit" : "Bonus door";
    case FISH: return "Fish dialogue";
    case SWITCH:
        switch (subtype) {
        case 0: return "Flight bubble pad";
        case 1: return "Pressure switch";
        case 4: return "Plunger switch";
        case 5: return "Shot switch";
        default: return "Switch";
        }
    case LIFT: return subtype < 2 ? "Trampoline" : subtype == 2 ? "Whirlwind" : "Updraft";
    case ZIPLINE: return "Zipline";
    case PLATFORM: return subtype == 2 ? "Crumbling platform" : subtype == 4 ? "Rotating platform" : "Platform";
    case ENEMY: return "Enemy";
    case MECHANISM: return subtype == 31 ? "Goo machine" : "Mechanism";
    case ROCKET: return "Rocket";
    case GOO_BOX: return "Goo box";
    case GOO_ITEM: return "Goo item";
    case EMITTER: return "Emitter";
    case GENERATOR:
        return subtype == DRUM_GENERATOR ? "Chase drum" : subtype == COG_GENERATOR ? "Chase cog" : "Chase hazard";
    case TRANSFER: return "Rail transfer";
    default: return NULL;
    }
}

static Category placement_category(unsigned kind, unsigned subtype, uint32_t row, unsigned size)
{
    switch (kind) {
    case ITEM: return subtype == 7 ? TRIGGERS : ITEMS;
    case CONTAINER: case BLOCKER: case FISH: return TRIGGERS;
    case SWITCH: return subtype == 0 ? TRAVERSAL : SWITCHES;
    case EMITTER: case GOO_BOX: return TRAPS;
    case GOO_ITEM: return ITEMS;
    case GENERATOR:
        return size >= GENERATOR_SWITCH_OFFSET + 2 && word(row + GENERATOR_SWITCH_OFFSET) == BONUS_CHASE_SWITCH
            ? TRAPS : ALL;
    case PLATFORM: return PLATFORMS;
    case ENEMY: return subtype == 22 ? ALL : ENEMIES; /* Quinn can end a level. */
    case MECHANISM: return subtype == 31 ? TRIGGERS : TRAPS;
    case LIFT: case ZIPLINE: case ROCKET: case TRANSFER: return TRAVERSAL;
    default: return ALL;
    }
}

static bool room_target(uint32_t pcm, uint32_t markers, Target *target)
{
    const unsigned rails = mem32(pcm + PATH_COUNT), nmarkers = mem32(pcm + MARKER_COUNT);
    if (!rails || rails > MAX_PATHS || !markers || !nmarkers || nmarkers > MAX_MARKERS) return false;
    uint32_t marker_on[MAX_PATHS] = {0};
    for (unsigned i = 0; i < nmarkers; ++i) {
        const uint32_t at = markers + i * MARKER_SIZE;
        const unsigned rail = word(at);
        if (rail < rails && !marker_on[rail]) marker_on[rail] = at;
    }
    double best = 14000.0;
    unsigned best_rail = rails, best_node = 0;
    for (unsigned rail = 0; rail < rails; ++rail) {
        if (!marker_on[rail]) continue; /* Native player paths must have a spawn/camera anchor. */
        const uint32_t path = mem32(pcm + PATH_TABLE + rail * 4);
        if (!path || byte(path + 2) == 0xff) continue;
        const unsigned nodes = word(path);
        if (nodes < 3 || nodes > 4096) continue;
        for (unsigned node = 1; node + 1 < nodes; ++node) {
            const uint32_t point = path + 4 + node * POINT_SIZE;
            if (mem32(point + 12)) continue; /* Do not land on rail actions. */
            float p[3];
            memcpy(p, ptr(point), sizeof p);
            const double dx = p[0] - target->position[0], dy = (p[1] - target->position[1]) * 1.65;
            const double dz = p[2] - target->position[2], squared = dx*dx + dy*dy + dz*dz;
            if (!(squared >= 650.*650. && squared < 15750.*15750.)) continue;
            const double range = sqrt(squared);
            const double score = fabs(range - 1750.);
            if (score >= best) continue;
            best = score;
            best_rail = rail;
            best_node = node;
        }
    }
    if (best_rail == rails) return false;
    double best_camera = HUGE_VAL;
    for (unsigned i = 0; i < nmarkers; ++i) {
        const uint32_t at = markers + i * MARKER_SIZE;
        if (word(at) != best_rail) continue;
        const double delta = fabs((double)word(at + 2) - best_node);
        if (delta < best_camera) {
            target->marker_index = i;
            target->marker_id = byte(at + MARKER_ID);
            target->side = byte(at + MARKER_SIDE);
            target->preset = byte(at + MARKER_PRESET);
            best_camera = delta;
        }
    }
    target->rail = best_rail;
    target->node = best_node;
    const uint32_t path = mem32(pcm + PATH_TABLE + best_rail * 4);
    uint32_t point = path + 4 + best_node * POINT_SIZE;
    memcpy(target->anchor, ptr(point), sizeof target->anchor);
    float last[3], ahead[3], length = 7000.f;
    memcpy(last, target->anchor, sizeof last);
    memcpy(ahead, last, sizeof ahead);
    const unsigned nodes = word(path);
    for (unsigned node = best_node + 1; node < nodes; ++node) {
        point += POINT_SIZE;
        memcpy(ahead, ptr(point), sizeof ahead);
        const float span = hypotf(hypotf(ahead[0]-last[0], ahead[2]-last[2]), ahead[1]-last[1]);
        if (span >= length) {
            for (unsigned i = 0; i < 3; ++i) ahead[i] = last[i] + (ahead[i] - last[i]) * length / span;
            break;
        }
        length -= span;
        memcpy(last, ahead, sizeof last);
    }
    target->tangent[0] = ahead[0] - target->anchor[0];
    target->tangent[1] = ahead[2] - target->anchor[2];
    return isfinite(best_camera);
}

static void catalog(unsigned level)
{
    level_seen = level;
    target_count = 0;
    for (unsigned room = 0; room < ROOM_LIMIT; ++room) {
        const uint32_t entry = MAP->room_catalog + room * ROOM_STRIDE;
        const uint32_t pcm = mem32(entry + PCM), markers = mem32(entry + MARKERS);
        uint32_t row = mem32(entry + PLACEMENTS);
        if (!mem32(entry) || !pcm || !row || !markers ||
            (mem32(pcm) & 0x00FFFFFFu) != PCM_MAGIC) continue;
        const unsigned rows = mem32(pcm + PLACEMENT_COUNT);
        if (rows > MAX_PLACEMENTS) continue;
        for (unsigned i = 0; i < rows; ++i) {
            const unsigned size = word(row + 14), kind = byte(row + 12), subtype = byte(row + 13);
            if (size < PLACEMENT_HEADER || row + size < row) break;
            const Category group = placement_category(kind, subtype, row, size);
            if (group != ALL || (kind == DOOR && subtype <= 1)) {
                Target target = {.room = room, .kind = kind, .subtype = subtype, .placement = i, .category = group};
                memcpy(target.position, ptr(row), sizeof target.position);
                if (room_target(pcm, markers, &target)) targets[target_count++] = target;
            }
            row += size;
        }
    }
}

static void rebuild_listing(void)
{
    static bool seen[UINT8_MAX + 1][MAX_SUBTYPES];
    memset(seen, 0, sizeof seen);
    count = cursor = 0;
    selected = preview = false;
    tour_door = NULL;
    for (unsigned i = 0; i < target_count; ++i) {
        const Target *target = &targets[i];
        if (target->category == ALL) continue; /* Explicit tour doors are not regular QA stops. */
        if (category != ALL && target->category != category) continue;
        if (instances || !seen[target->kind][target->subtype]) {
            listing[count++] = i;
            seen[target->kind][target->subtype] = true;
        }
    }
    snprintf(caption, sizeof caption, count ? "%u reachable targets" : "No reachable targets", count);
}

static uint32_t live_marker(unsigned id)
{
    const uint32_t pcm = mem32(MAP->live_pcm), base = mem32(MAP->live_markers);
    const unsigned n = pcm ? mem32(pcm + MARKER_COUNT) : 0;
    if (!base || n > MAX_MARKERS) return 0;
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t at = base + i * MARKER_SIZE;
        if (byte(at + MARKER_ID) == id) return at;
    }
    return 0;
}

static bool stage_marker(uint32_t destination, uint8_t old[MARKER_SIZE])
{
    const uint32_t pcm = mem32(MAP->live_pcm), base = mem32(MAP->live_markers);
    if (!destination || !pcm || !base || pending.marker_index >= mem32(pcm + MARKER_COUNT)) return false;
    const uint32_t source = base + pending.marker_index * MARKER_SIZE;
    if (word(source) != pending.rail || byte(source + MARKER_ID) != pending.marker_id) return false;
    uint8_t replacement[MARKER_SIZE];
    memcpy(old, ptr(destination), MARKER_SIZE);
    memcpy(replacement, ptr(source), MARKER_SIZE);
    replacement[MARKER_ID] = old[MARKER_ID];
    memcpy(ptr(destination), replacement, MARKER_SIZE);
    put_word(destination + 2, pending.node);
    put_word(destination + 6, pending.node);
    return true;
}

static void target_log(const char *action, const Target *target)
{
    fprintf(stderr, "coop object QA: %s level=%u room=%u kind=%u subtype=%u placement=%u node=%u\n",
            action, level_seen, target->room, target->kind, target->subtype, target->placement, target->node);
}

static void arrived(void)
{
    panel_open = true;
    pal_player_mark_teleport();
    snprintf(caption, sizeof caption, "%u/%u  %s %u  Area %u  Arrived", cursor + 1, count,
             kind_name(pending.kind, pending.subtype), pending.subtype, pending.room + 1);
    target_log("arrived", &pending);
    if (tour_is_warp) tour_complete("arrived");
}

void pal_object_qa_room_spawn_begin(PalObjectQARoomSpawn *spawn, unsigned marker_id)
{
    spawn->arriving = loading && mem32(MAP->level) == level_seen && mem32(MAP->room) == pending.room;
    spawn->marker = spawn->arriving ? live_marker(marker_id) : 0;
    if (spawn->marker && !stage_marker(spawn->marker, spawn->saved)) spawn->marker = 0;
}

void pal_object_qa_room_spawn_end(const PalObjectQARoomSpawn *spawn, bool spawned)
{
    if (spawn->marker) {
        memcpy(ptr(spawn->marker), spawn->saved, MARKER_SIZE);
        if (spawned) arrived();
    }
    if (spawn->arriving) {
        loading = false;
        if (tour_is_warp) tour_complete("no-landing");
    }
}

static bool warp(void)
{
    if (pending.room != mem32(MAP->room)) {
        loading = true;
        pal_object_qa_platform_leave_room(pending.room);
        return true;
    }
    const unsigned id = pending.marker_id;
    const uint32_t marker = live_marker(id);
    uint8_t old[MARKER_SIZE];
    if (!stage_marker(marker, old)) return false;
    const bool success = pal_object_qa_platform_spawn(id);
    memcpy(ptr(marker), old, sizeof old);
    if (success) arrived();
    return success;
}

static void select_target(unsigned index)
{
    tour_door = NULL;
    cursor = index;
    selected = preview = true;
    const Target *target = &targets[listing[cursor]];
    snprintf(caption, sizeof caption, "%u/%u  %s %u  Area %u%s", cursor + 1, count,
             kind_name(target->kind, target->subtype), target->subtype, target->room + 1,
             target->room != mem32(MAP->room) ? "  Unloaded" : "");
    target_log("selected", target);
}

static void set_frozen(bool value)
{
    if (frozen != value) fprintf(stderr, "coop object QA: local freeze=%u\n", value);
    frozen = value;
    panel_open = true;
}

static void tour_frame(bool ready, bool playable, bool can_warp, unsigned seat, PalQATourRoute route)
{
    if (!tour_paths(seat)) return;
    const uint64_t now = pal_monotonic_ms();
    if (tour_is_warp && now >= tour_warp_until) {
        loading = false;
        tour_complete("load-timeout");
    }
    if (now < tour_next_poll) return;
    tour_next_poll = now + 30;
    FILE *stream = fopen(tour_command, "r");
    if (!stream) return;
    char line[128], action[16], extra;
    unsigned long token, level, room, kind, subtype, placement;
    const int fields = fgets(line, sizeof line, stream) ?
        sscanf(line, "%lu %15[a-z-] %lu %lu %lu %lu %lu %c", &token, action, &level, &room,
               &kind, &subtype, &placement, &extra) : 0;
    fclose(stream);
    if (fields < 1 || !token || token > UINT32_MAX || token == tour_seen) return;
    tour_seen = (unsigned)token;
    if (fields != 7 || strnlen(line, sizeof line) >= sizeof line - 1 || level > 46 || room >= ROOM_LIMIT ||
        kind > UINT8_MAX || subtype > UINT8_MAX || placement >= MAX_PLACEMENTS) {
        tour_reply(tour_seen, "bad-command");
        return;
    }
    if (!strcmp(action, "where")) {
        tour_reply(tour_seen, ready ? "here" : "loading");
        return;
    }
    if (tour_pending) {
        tour_reply(tour_seen, "busy");
        return;
    }
    if (!strcmp(action, "freeze") || !strcmp(action, "unfreeze")) {
        if (!playable) tour_reply(tour_seen, "blocked");
        else {
            set_frozen(!strcmp(action, "freeze"));
            tour_reply(tour_seen, frozen ? "frozen" : "unfrozen");
        }
        return;
    }
    const bool check_house = !strcmp(action, "check-house");
    const bool house = check_house || !strcmp(action, "house");
    const bool direct = !strcmp(action, "level-direct");
    if (house || direct || !strcmp(action, "level")) {
        const char *result = route ? route(house, (unsigned)level, check_house, direct) : "not-host";
        if (result) tour_reply(tour_seen, result);
        else tour_pending = tour_seen;
        return;
    }
    const bool go = !strcmp(action, "go"), check = !strcmp(action, "check");
    if (!go && !check && strcmp(action, "show")) tour_reply(tour_seen, "bad-command");
    else if (level != mem32(MAP->level)) tour_reply(tour_seen, "wrong-level");
    else if (frozen && (go || check)) tour_reply(tour_seen, "blocked-frozen");
    else if (!playable || ((go || check) && !can_warp) || loading) tour_reply(tour_seen, "blocked");
    else {
        if (level != level_seen) catalog((unsigned)level);
        for (unsigned i = 0; i < target_count; ++i) {
            const Target *target = targets + i;
            if (target->room != room || target->kind != kind || target->subtype != subtype ||
                target->placement != placement) continue;
            if (check) {
                tour_reply(tour_seen, "ready");
                return;
            }
            category = ALL;
            instances = true;
            rebuild_listing();
            panel_open = true;
            if (target->kind == DOOR) {
                tour_door = target;
                preview = true;
                snprintf(caption, sizeof caption, "%s  Area %u%s", kind_name(target->kind, target->subtype),
                         target->room + 1, target->room != mem32(MAP->room) ? "  Unloaded" : "");
                target_log("selected", target);
            } else {
                for (unsigned index = 0; index < count; ++index) {
                    if (listing[index] != i) continue;
                    select_target(index);
                    break;
                }
            }
            if (!go) tour_reply(tour_seen, room == mem32(MAP->room) ? "shown" : "unloaded");
            else {
                preview = false;
                pending = *target;
                tour_pending = tour_seen;
                tour_is_warp = true;
                tour_warp_until = now + 12000;
                if (!warp()) tour_complete("no-landing");
            }
            return;
        }
        tour_reply(tour_seen, "no-target");
    }
}

bool pal_object_qa_frame(bool ready, bool can_warp, unsigned seat, PalQATourRoute route)
{
    if (!pal_object_qa_enabled()) return false;
    const unsigned current = mem32(MAP->level);
    const bool playable = ready && current >= 3 && current <= 46;
    pal_object_qa_platform_input();
    if (!playable) {
        frozen = false;
        preview = false;
        if (!loading) panel_open = false;
        if (current != level_seen) {
            level_seen = target_count = count = 0;
            loading = false;
            caption[0] = 0;
        }
    }
    const unsigned keys = atomic_exchange_explicit(&shortcuts, 0, memory_order_relaxed);
    if ((keys & FREEZE) && playable) set_frozen(!frozen);
    tour_frame(ready, playable, can_warp, seat, route);
    if (!(keys & (CONFIRM | PREVIOUS | NEXT | FILTER | SCOPE)) || !can_warp) return frozen;
    const unsigned level = mem32(MAP->level);
    const bool new_level = level != level_seen;
    if (new_level) catalog(level);
    if (loading && !mem32(MAP->exit_state)) loading = false;
    if (loading) return frozen;
    panel_open = true;
    if (keys & FILTER) category = (category + 1) % CATEGORY_COUNT;
    if (keys & SCOPE) instances = !instances;
    if (new_level || (keys & (FILTER | SCOPE))) rebuild_listing();
    if (new_level) fprintf(stderr, "coop object QA: level=%u catalog=%u\n", level, count);
    if (keys & FILTER) fprintf(stderr, "coop object QA: filter=%u catalog=%u\n", category, count);
    if (keys & SCOPE) fprintf(stderr, "coop object QA: instances=%u catalog=%u\n", instances, count);
    if (!count && !tour_door) return frozen;
    if ((keys & CONFIRM) && !selected && !tour_door && !(keys & (PREVIOUS | NEXT))) {
        snprintf(caption, sizeof caption, "Select a target first");
    }
    if (count && (keys & (PREVIOUS | NEXT))) {
        select_target(!selected ? ((keys & PREVIOUS) ? count - 1 : 0) :
            (cursor + ((keys & PREVIOUS) ? count - 1 : 1)) % count);
    }
    if ((keys & CONFIRM) && preview && !frozen) {
        preview = false;
        pending = tour_door ? *tour_door : targets[listing[cursor]];
        if (!warp()) {
            preview = true;
            snprintf(caption, sizeof caption, "No usable landing point");
        }
    }
    return frozen;
}

void pal_object_qa_camera_begin(void)
{
    if (!preview || camera_active || mem32(MAP->exit_state) || mem32(MAP->level) != level_seen) return;
    const Target *target = tour_door ? tour_door : &targets[listing[cursor]];
    if (target->room != mem32(MAP->room)) return;
    float *view = ptr(MAP->camera_view), *world = ptr(MAP->camera_world);
    /* Stay on the target rail's authored camera side, not the current Cat's side. */
    float tx = target->tangent[0], tz = target->tangent[1];
    const float horizontal = hypotf(tx, tz);
    if (!(horizontal > 1.f && isfinite(horizontal))) return;
    tx /= horizontal;
    tz /= horizontal;
    float preset[4];
    memcpy(preset, ptr(MAP->camera_presets + target->preset * CAMERA_PRESET_SIZE), sizeof preset);
    const float along = isfinite(preset[0]) ? fmaxf(-1500.f, fminf(1500.f, preset[0]*.6f)) : 0.f;
    const float normal = (target->side == 1 ? 1.f : -1.f) *
        (isfinite(preset[2]) ? fmaxf(3500.f, fminf(7100.f, fabsf(preset[2])*.70f)) : 6300.f);
    const float height = isfinite(preset[3]) ? fmaxf(1200.f, fminf(3500.f, preset[3]*.70f)) : 2400.f;
    const float eye[3] = {target->anchor[0] + tx*along + tz*normal, target->anchor[1] + height,
                          target->anchor[2] + tz*along - tx*normal};
    const float dx = target->position[0] - eye[0], dy = target->position[1] + 250.f - eye[1];
    const float dz = target->position[2] - eye[2], flat = hypotf(dx, dz), length = hypotf(flat, dy);
    if (!(flat > 100.f && isfinite(length))) return;
    const float x = dx / flat, z = dz / flat, c = flat / length, s = dy / length;
    const float camera[16] = {
        z, 0, -x, 0,
        -s*x, c, -s*z, 0,
        c*x, s, c*z, 0,
        eye[0], eye[1], eye[2], 1
    };
    if (!pal_camera_valid(camera)) return;
    memcpy(saved_view, view, sizeof saved_view);
    memcpy(saved_camera, world, sizeof saved_camera);
    saved_visibility = mem32(MAP->draw_all_regions);
    put32(MAP->draw_all_regions, 1);
    memcpy(world, camera, sizeof camera);
    pal_camera_view(view, world);
    camera_active = true;
}

void pal_object_qa_camera_end(void)
{
    if (!camera_active) return;
    memcpy(ptr(MAP->camera_view), saved_view, sizeof saved_view);
    memcpy(ptr(MAP->camera_world), saved_camera, sizeof saved_camera);
    put32(MAP->draw_all_regions, saved_visibility);
    camera_active = false;
}

const float *pal_object_qa_game_camera(void)
{
    return camera_active ? saved_camera : (const float *)ptr(MAP->camera_world);
}

const char *pal_object_qa_caption(void)
{
    if (!panel_open) return NULL;
    return caption[0] ? caption : "No target selected";
}

const char *pal_object_qa_category(void)
{
    static const char *const names[CATEGORY_COUNT] = {
        "All", "Traps", "Triggers", "Switches", "Platforms", "Enemies", "Items", "Traversal",
    };
    return panel_open ? names[category] : NULL;
}

bool pal_object_qa_instances(void) { return instances; }
bool pal_object_qa_frozen(void) { return frozen; }
