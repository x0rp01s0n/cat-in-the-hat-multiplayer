#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-boss.h"
#include "pal-boss-angle.h"
#include "pal-dialogue.h"
#include "pal-seat-inbox.h"
#include "pal-team.h"

#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#endif
#include "pal-platform.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CITH_TARGET_PS2
static inline const PalBossStockAddrs *boss_addrs(void)
{
    return pal_boss_stock_addrs();
}
static inline void *boss_ptr(uint32_t address)
{
    uint8_t *rdram = pal_boss_stock_rdram();
    return (rdram && address >= 0x00100000u && address < 0x02000000u)
               ? (rdram + (address & 0x01FFFFFFu))
               : NULL;
}
#define HLE_PTR(address) boss_ptr((uint32_t)(address))
static inline uint32_t read32(uint32_t address)
{
    const void *p = boss_ptr(address);
    uint32_t value = 0;
    if (p) memcpy(&value, p, sizeof value);
    return value;
}
static inline void write32(uint32_t address, uint32_t value)
{
    void *p = boss_ptr(address);
    if (p) memcpy(p, &value, sizeof value);
}
static inline uint8_t read8(uint32_t address)
{
    const uint8_t *p = (const uint8_t *)boss_ptr(address);
    return p ? *p : 0;
}
#else
#define read32(address) ((uint32_t)HLE_MEM32(address))
#define write32(address, value) (HLE_MEM32(address) = (uint32_t)(value))
#define read8(address) (*(const volatile uint8_t *)HLE_PTR(address))
#endif

enum { HOST = 1, GUEST, INTRO = 1, ACTIVE, WIPE, RETRY };
enum { INTRO_TUTORIAL = 0, INTRO_ORBIT_MIN = 1, INTRO_ORBIT_MAX = 253, INTRO_ORBIT_DONE = 254 };
enum { COMMS_OPENING = 1, COMMS_VISIBLE, COMMS_CLOSING };
enum { SPIN_FORWARD = 1, SPIN_REVERSE, SPIN_MASK = 3, FINALE_COLLECTED_FLAG = 4 };
enum { SWEEP_OPEN = 1, SWEEP_RETIRING };
enum { FUNNEL_HIT, CRABLOCK_HIT, CRABLOCK_PICKUP };
enum { REWARD_RELEASED = 1, REWARD_COLLECTED, REWARD_EXPIRED };
enum { FUNNEL_READY = 17, FUNNEL_ACCELERATE = 18, FUNNEL_OPEN = 19 };
enum {
    PALM_WINDUP = 3, PALM_ATTACK = 4,
#ifndef CITH_TARGET_PS2
    PALM1_START_RETURN = CITH_VA_0006DAC7, PALM3_START_RETURN = CITH_VA_0006A6E7,
#endif
};
enum { HAIL_PHASE = 8, HAIL_WAIT = 9, HAIL_SHOTS = 12, HAIL_DIRECTION = 8,
       HAIL_VARIANT_SHIFT = 4, HAIL_FLAGS = 0x38, HAIL_CATCHUP_MS = 60 };
enum {
    CLAP_WINDUP = 7, CLAP_STRIKE = 8, CLAP_PAUSE = 9, CLAP_END = 10, CLAP_COUNT = 6,
#ifndef CITH_TARGET_PS2
    CLAP_START_RETURN = CITH_VA_0006DF8C, CLAP_IMPACT_RETURN = CITH_VA_0006E0D2,
    CLAP_REPEAT_RETURN = CITH_VA_0006E1A2, CLAP_END_RETURN = CITH_VA_0006E1D7,
#endif
};
enum { ANGLE_SAMPLE_MS = 150, MOTION_SAMPLE_MS = 500 };
enum {
#ifndef CITH_TARGET_PS2
    LEVEL = CITH_VA_00262F90, STATE_TABLE = CITH_VA_002C2550, COMMS_STATE = CITH_VA_002C4C00,
    COMMS_FADE = CITH_VA_002C4C28, COMMS_FADE_DURATION = CITH_VA_002C4C2C,
    COMMS_ACTIVE = CITH_VA_002C4C30, COMMS_QUEUE = CITH_VA_002C4B00,
    ARENA_DESCRIPTOR = CITH_VA_00262D10, PHASE_TABLE = CITH_VA_00262D14, PHASE_COUNT = CITH_VA_00262D18, PHASE_ENTRY = CITH_VA_00262D1C,
    SPIN_ANGLE = CITH_VA_00262D20, SPIN_DIRECTION = CITH_VA_0022202C, SPIN_DT = CITH_VA_002C4EC8,
    SWEEP_RECORDS = CITH_VA_002C5F60, SWEEP_INIT_RETURN = CITH_VA_0007326E,
    HIT_COUNT = CITH_VA_00262D2C, HIT_FLASH = CITH_VA_00262DA8, CLAPS_LAUNCHED = CITH_VA_00262D74, RANDOM_SEED = CITH_VA_002248D8,
    HAIL_LAUNCHED = CITH_VA_002C6370, HAIL_ALTERNATION = CITH_VA_00262D48, HAIL_VARIANT = CITH_VA_00262D4C,
    HAIL_ROWS = CITH_VA_002C5DA0, HAIL_LANE_SEED = CITH_VA_002C5CE0, HAIL_LANE_BIAS = CITH_VA_00216AC0,
    HAIL_LANE_MODE = CITH_VA_00262D8C, HAIL_CENTER = CITH_VA_002C7000, HAIL_SPEED = CITH_VA_00216550, HAIL_GRAVITY = CITH_VA_00216558,
    HAIL_SPIN_POSITIVE = CITH_VA_00217134, HAIL_SPIN_NEGATIVE = CITH_VA_00217130,
    FUNNEL_RATE = CITH_VA_00262D78, FUNNEL_MAX_RATE = CITH_VA_00217090, FUNNEL_MIN_RATE = CITH_VA_002170BC,
    FINALE_PICKUP_ACTIVE = CITH_VA_002C6D70, FINALE_PICKUP_COLLECTED = CITH_VA_002C6D74,
    FINALE_PICKUP_DRAW = CITH_VA_00262CF4, FINALE_PART = CITH_VA_002C6D6C, FINALE_PART_ATTACHED = CITH_VA_002C6CA0,
    FINALE_SOURCE = CITH_VA_002C6D7C, FINALE_DESTINATION = CITH_VA_002C6D8C, FINALE_SPIN = CITH_VA_002C6DAC,
    FINALE_REMAINING = CITH_VA_002C6DB0, FINALE_DURATION = CITH_VA_002C6DB4,
    PHASE_TIME = CITH_VA_002C67B0, PHASE_DURATION = CITH_VA_002C7010, ROOT_POSITION = CITH_VA_002C6E10,
    PALM_LIGHTNING = CITH_VA_00262CFC, PALM_LIGHTNING_SOUND = CITH_VA_002C6F7C, SOUND_STOP_ADDR = CITH_VA_000134F0,
    PLATFORM_LIST = CITH_VA_00262FF4, CRABLOCK_OWNED = CITH_VA_002CE276, GAME_DT = CITH_VA_002C4EA8,
#endif
    GAMEPLAY_ROW = 1, SCRIPTED_ROW = 3,
    SWEEP_COUNT = 3, SWEEP_STRIDE = 0x3C,
    SWEEP_ACTIVE = 0, SWEEP_CLOSING = 4, SWEEP_SEED = 8, SWEEP_LEAD = 0xC,
    SWEEP_TAIL = 0x10, SWEEP_RATE = 0x14, SWEEP_BONE = 0x18,
    HAIL_ROW_SIZE = 0x24,
    PLATFORM_NEXT = 0xFC, PLATFORM_FLAGS = 0x5C, PLATFORM_HAS_RIDER = 0x10000000,
    MAX_HITS = 9,
};

#ifdef CITH_TARGET_PS2
#define LEVEL (boss_addrs()->level)
#define STATE_TABLE (boss_addrs()->state_table)
#define COMMS_STATE (boss_addrs()->comms_state)
#define COMMS_FADE (boss_addrs()->comms_fade)
#define COMMS_FADE_DURATION (boss_addrs()->comms_fade_duration)
#define COMMS_ACTIVE (boss_addrs()->comms_active)
#define COMMS_QUEUE (boss_addrs()->comms_queue)
#define ARENA_DESCRIPTOR (boss_addrs()->arena_descriptor)
#define PHASE_TABLE (boss_addrs()->phase_table)
#define PHASE_COUNT (boss_addrs()->phase_count)
#define PHASE_ENTRY (boss_addrs()->phase_entry)
#define SPIN_ANGLE (boss_addrs()->spin_angle)
#define SPIN_DIRECTION (boss_addrs()->spin_direction)
#define SPIN_DT (boss_addrs()->spin_dt)
#define GAME_DT (boss_addrs()->game_dt)
#define SWEEP_RECORDS (boss_addrs()->sweep_records)
#define HIT_COUNT (boss_addrs()->hit_count)
#define HIT_FLASH (boss_addrs()->hit_flash)
#define CLAPS_LAUNCHED (boss_addrs()->claps_launched)
#define RANDOM_SEED (boss_addrs()->random_seed)
#define HAIL_LAUNCHED (boss_addrs()->hail_launched)
#define HAIL_ALTERNATION (boss_addrs()->hail_alternation)
#define HAIL_VARIANT (boss_addrs()->hail_variant)
#define HAIL_ROWS (boss_addrs()->hail_rows)
#define HAIL_LANE_SEED (boss_addrs()->hail_lane_seed)
#define HAIL_LANE_MODE (boss_addrs()->hail_lane_mode)
#define HAIL_CENTER (boss_addrs()->hail_center)
#define FUNNEL_RATE (boss_addrs()->funnel_rate)
#define FINALE_PICKUP_ACTIVE (boss_addrs()->finale_pickup_active)
#define FINALE_PICKUP_COLLECTED (boss_addrs()->finale_pickup_collected)
#define FINALE_PICKUP_DRAW (boss_addrs()->finale_pickup_draw)
#define FINALE_PART (boss_addrs()->finale_part)
#define FINALE_PART_ATTACHED (boss_addrs()->finale_part_attached)
#define FINALE_SOURCE (boss_addrs()->finale_source)
#define FINALE_DESTINATION (boss_addrs()->finale_destination)
#define FINALE_SPIN (boss_addrs()->finale_spin)
#define FINALE_REMAINING (boss_addrs()->finale_remaining)
#define FINALE_DURATION (boss_addrs()->finale_duration)
#define PHASE_TIME (boss_addrs()->phase_time)
#define PHASE_DURATION (boss_addrs()->phase_duration)
#define ROOT_POSITION (boss_addrs()->root_position)
#define PALM_LIGHTNING (boss_addrs()->palm_lightning)
#define PALM_LIGHTNING_SOUND (boss_addrs()->palm_lightning_sound)
#define PLATFORM_LIST (boss_addrs()->platform_list)
#define CRABLOCK_OWNED (boss_addrs()->crablock_owned)
#else
typedef enum {
    PAL_BOSS_COMMS_NONE = 0,
    PAL_BOSS_COMMS_TUTORIAL = 1,
    PAL_BOSS_COMMS_OPENING = 2,
    PAL_BOSS_COMMS_LOSS = 3,
    PAL_BOSS_COMMS_VICTORY = 4,
} PalBossCommsKind;

typedef enum {
    PAL_BOSS_CALLER_OTHER = 0,
    PAL_BOSS_CALLER_CRABLOCK_HIT = 1,
    PAL_BOSS_CALLER_PALM1_START = 2,
    PAL_BOSS_CALLER_PALM3_START = 3,
    PAL_BOSS_CALLER_CLAP_START = 4,
    PAL_BOSS_CALLER_CLAP_IMPACT = 5,
    PAL_BOSS_CALLER_CLAP_REPEAT = 6,
    PAL_BOSS_CALLER_CLAP_END = 7,
} PalBossPhaseCaller;

typedef struct {
    bool enabled, hold, manage_guest_reward, possible_pickup;
    uint32_t table, previous;
    uint8_t available_stage;
    uint32_t available_release;
    uint32_t available_visit, available_attempt;
    uint16_t available_level;
    float available_remaining, available_duration;
    float available_source[4], available_destination[4];
} PalBossStepFrame;

typedef struct {
    bool crablock_mode, palms, clap, clap_end;
    unsigned phase;
    uint32_t seed;
} PalBossPhaseFrame;

typedef struct {
    bool launch;
    uint32_t before;
} PalBossBarrageFrame;

typedef struct {
    uint32_t local_transition, window, before;
    bool report_damage;
} PalBossProjectileFrame;
#endif

typedef struct {
    uint32_t state;
    float seed, lead, tail, rate;
} BossSweep;

typedef struct {
    char tag[4];
    uint32_t visit, attempt;
    uint16_t level;
    uint8_t stage, reserved;
} BossFrame;
_Static_assert(sizeof(BossFrame) == 16, "PAL boss wire format");

typedef struct {
    char tag[4];
    uint32_t visit, attempt, serial, transition, seed;
    uint16_t level, phase, hits, spin_and_claps;
    float timer, duration, position[3], yaw, yaw_rate;
    BossSweep sweep[SWEEP_COUNT];
} BossMotion;

typedef struct {
    char tag[4];
    uint32_t visit, attempt, transition;
    uint16_t level, kind;
} BossHits;

typedef struct {
    char tag[4];
    uint32_t visit, attempt, release;
    uint16_t level, stage;
    float remaining, duration, source[4], destination[4];
} BossReward;

_Static_assert(sizeof(BossMotion) == 120 && sizeof(BossHits) == 20, "PAL boss motion wire formats");
_Static_assert(sizeof(BossReward) == 60, "PAL boss reward wire format");

typedef struct { uint32_t text, mode, portrait, audio; } Message;

static BossFrame local, host, sent;
static Message arena_tutorial, openings[2], victory[2], loss;
static unsigned opening_count, victory_count;
static bool opening_done, loss_done, connected, waiting_wipe, guest_wipe, guest_victory_done;
static uint32_t attempt, guest_attempt, retired_attempt, arena;
static int role;
static uint64_t waiting_since, next_read, host_frame_time;
static BossMotion motion;
static uint32_t transition, transition_seed, applied_transition, motion_serial;
static uint32_t reported_hit, confirmed_hit;
static uint32_t funnel_window;
static uint16_t funnel_total, funnel_sent;
static struct { uint64_t generation; uint16_t total; } funnel_receipts[PAL_LAST_GUEST + 1];
static bool delayed_funnel_credit;
static uint32_t finale_release, finale_exposure, pending_pickup;
static BossReward reward, reward_sent, reward_proposal;
static uint32_t reward_applied;
static bool guest_projectile_contact, crablock_contact;
static bool autonomous_step;
static bool timed_phase;
static bool clap_playback;
static uint32_t clap_transition;
static struct { uint32_t transition; unsigned played; uint64_t next_launch; } guest_hail;
static uint32_t spin_transition;
static float spin_yaw, spin_rate;
static BossAngleCorrection spin_correction, sweep_correction[SWEEP_COUNT];
static uint16_t spin_direction;
static uint64_t frame_time, motion_time, motion_next, reward_proposed_at;
static char path[PATH_MAX], temporary[PATH_MAX];
static char motion_path[PATH_MAX], motion_temporary[PATH_MAX], hits_path[PATH_MAX], hits_temporary[PATH_MAX];
static char reward_path[PATH_MAX], reward_guest_path[PATH_MAX], reward_temporary[PATH_MAX];

#ifndef CITH_TARGET_PS2
HLE_ORIGINAL(CITH_BossInit);
HLE_ORIGINAL(CITH_BossStep);
HLE_ORIGINAL(CITH_BossCommsEnqueue);
HLE_ORIGINAL(CITH_BossPhase);
HLE_ORIGINAL(CITH_BossProjectileContact);
HLE_ORIGINAL(CITH_Boss1PalmWindup);
HLE_ORIGINAL(CITH_Boss3PalmWindup);
HLE_ORIGINAL(CITH_Boss2BarrageStep);
HLE_ORIGINAL(CITH_BossSpinAdvance);
HLE_ORIGINAL(CITH_BossSpinMatrix);
HLE_ORIGINAL(CITH_BossSweepUpdate);
#endif

static bool paths(void)
{
    static uint32_t session_epoch;
    if (session_epoch != pal_session_epoch()) {
        session_epoch = pal_session_epoch();
        path[0] = 0;
    }
    if (path[0]) return true;
    const char *dir = getenv("CITH_SESSION_DIR");
    if (!dir || strlen(dir) + sizeof "/xbox.boss.reward.guest" > sizeof path) return false;
    snprintf(path, sizeof path, "%s/xbox.boss", dir);
    snprintf(temporary, sizeof temporary, "%s/xbox.boss.tmp", dir);
    snprintf(motion_path, sizeof motion_path, "%s/xbox.boss.motion", dir);
    snprintf(motion_temporary, sizeof motion_temporary, "%s/xbox.boss.motion.tmp", dir);
    snprintf(hits_path, sizeof hits_path, "%s/xbox.boss.hits", dir);
    snprintf(hits_temporary, sizeof hits_temporary, "%s/xbox.boss.hits.tmp", dir);
    snprintf(reward_path, sizeof reward_path, "%s/xbox.boss.reward", dir);
    snprintf(reward_guest_path, sizeof reward_guest_path, "%s/xbox.boss.reward.guest", dir);
    snprintf(reward_temporary, sizeof reward_temporary, "%s/xbox.boss.reward.tmp", dir);
    return true;
}

static bool read_record(PalFile *file, void *record, size_t size)
{
    if (!file) return false;
    const bool read = pal_fread(record, size, 1, file) == 1 && pal_fgetc(file) == EOF;
    pal_fclose(file);
    return read;
}

static bool write_record(const char *target, const char *temp, const void *record, size_t size)
{
    PalFile *file = pal_fopen(temp, "wb");
    if (!file) return false;
    const bool written = pal_fwrite(record, size, 1, file) == 1;
    return pal_fclose(file) == 0 && written && pal_replace_file(temp, target);
}

static float read_float(uint32_t address)
{
    float value = 0.f;
    const void *p = HLE_PTR(address);
    if (p) memcpy(&value, p, sizeof value);
    return value;
}

static void write_float(uint32_t address, float value)
{
    void *p = HLE_PTR(address);
    if (p) memcpy(p, &value, sizeof value);
}

static void copy_from_guest(void *dst, uint32_t address, size_t size)
{
    const void *p = HLE_PTR(address);
    if (p) memcpy(dst, p, size);
    else memset(dst, 0, size);
}

static void copy_to_guest(uint32_t address, const void *src, size_t size)
{
    void *p = HLE_PTR(address);
    if (p) memcpy(p, src, size);
}

static bool in_arena(void)
{
#ifdef CITH_TARGET_PS2
    if (!pal_boss_stock_rdram() || !LEVEL) return false;
#endif
    return arena && arena == read32(LEVEL);
}

static bool pending_message(Message message);

static uint8_t host_intro_progress(void)
{
    if (arena_tutorial.text && pending_message(arena_tutorial))
        return INTRO_TUTORIAL;
    if (opening_count != 0)
        return INTRO_ORBIT_DONE;
    const uint32_t entry = read32(PHASE_ENTRY);
    if (entry && read32(entry) == 0) {
        const float rem = read_float(PHASE_TIME);
        if (rem > 0.f && isfinite(rem)) {
            int q = (int)lroundf(rem * 20.f);
            if (q < 0) q = 0;
            if (q > (INTRO_ORBIT_MAX - INTRO_ORBIT_MIN)) q = INTRO_ORBIT_MAX - INTRO_ORBIT_MIN;
            return (uint8_t)(INTRO_ORBIT_MIN + q);
        }
    }
    return INTRO_ORBIT_DONE;
}

static void publish_stage(unsigned stage)
{
    const bool stage_changed = (local.stage != stage || sent.visit != local.visit ||
                                sent.attempt != local.attempt || sent.level != local.level);
    local.stage = stage;
    local.reserved = (stage == INTRO) ? host_intro_progress() : 0u;
    if (!local.visit || !paths() || !memcmp(&local, &sent, sizeof local)) return;
    if (write_record(path, temporary, &local, sizeof local)) {
        sent = local;
        if (stage_changed)
            fprintf(stderr, "coop boss: level=%u visit=%u attempt=%u stage=%u\n",
                    local.level, local.visit, local.attempt, local.stage);
    }
}

static bool active_message(Message message)
{
    return message.text && read32(COMMS_STATE) &&
           message.text == read32(COMMS_ACTIVE) && message.mode == read32(COMMS_ACTIVE + 4) &&
           message.portrait == read32(COMMS_ACTIVE + 12) && message.audio == read32(COMMS_ACTIVE + 16);
}

static bool pending_message(Message message)
{
    if (active_message(message)) return true;
    const uint32_t queue = COMMS_QUEUE;
    for (unsigned i = 0; i < 4; ++i) {
        const void *p = HLE_PTR(queue + i * sizeof message);
        if (p && !memcmp(p, &message, sizeof message)) return true;
    }
    return false;
}

static bool intro_pending(void)
{
    for (unsigned i = 0; i < opening_count; ++i)
        if (pending_message(openings[i])) return true;
    return false;
}

static void update_dialogue(void)
{
    if (!opening_done && opening_count && !intro_pending()) opening_done = true;
    if (loss.text && !pending_message(loss)) loss_done = true;
}

static bool valid_sweeps(const BossMotion *frame)
{
    for (unsigned i = 0; i < SWEEP_COUNT; ++i) {
        const BossSweep *sweep = &frame->sweep[i];
        if (sweep->state) {
            if (frame->level == 33 || sweep->state > SWEEP_RETIRING ||
                !(fabsf(sweep->seed) < 32.f && fabsf(sweep->lead) < 32.f &&
                  fabsf(sweep->tail) < 32.f && fabsf(sweep->rate) < 32.f)) return false;
        } else if (sweep->seed != 0.f || sweep->lead != 0.f || sweep->tail != 0.f || sweep->rate != 0.f) {
            return false;
        }
    }
    return true;
}

static unsigned motion_spin(const BossMotion *frame)
{
    return frame->spin_and_claps & SPIN_MASK;
}

static unsigned finale_pickup_phase(unsigned level)
{
    return level == 33 ? 28 : level == 34 ? 22 : 23;
}

static bool pickup_window(unsigned level, unsigned phase)
{
    const unsigned pickup = finale_pickup_phase(level);
    return phase == pickup - 1 || phase == pickup;
}

/* XBM2 packs the optional stock release count (+1) into the spin field's upper byte. */
static bool valid_attack_count(const BossMotion *frame)
{
    const unsigned count = frame->spin_and_claps >> 8;
    const unsigned flags = frame->spin_and_claps & 0xF8;
    if (frame->level == 34 && count && (frame->phase == HAIL_PHASE || frame->phase == HAIL_WAIT))
        return count <= HAIL_SHOTS + 1 && !(flags & ~HAIL_FLAGS) && (flags >> HAIL_VARIANT_SHIFT) &&
               (frame->phase != HAIL_WAIT || (count == HAIL_SHOTS + 1 && frame->transition > 1));
    return !flags && (!count || (frame->level == 33 &&
                      ((frame->phase == CLAP_STRIKE && count <= CLAP_COUNT) ||
                       (frame->phase == CLAP_PAUSE && count >= 2 && count <= CLAP_COUNT + 1))));
}

static void motion_receive(uint64_t now)
{
    BossMotion frame;
    if (read_record(pal_fopen(motion_path, "rb"), &frame, sizeof frame) &&
        !memcmp(frame.tag, "XBM2", 4) && frame.visit == local.visit && frame.attempt == guest_attempt &&
        frame.level == arena && frame.serial > motion.serial && frame.transition && frame.phase < 64 &&
        frame.hits <= MAX_HITS && motion_spin(&frame) <= SPIN_REVERSE && valid_attack_count(&frame) &&
        (!(frame.spin_and_claps & FINALE_COLLECTED_FLAG) ||
         (frame.hits == MAX_HITS && (pickup_window(arena, frame.phase) || frame.phase == finale_pickup_phase(arena) + 2))) &&
        (motion_spin(&frame) ? fabsf(frame.yaw) <= 3.142f && fabsf(frame.yaw_rate) <= 32.f
                             : frame.yaw == 0.f && frame.yaw_rate == 0.f) &&
        frame.timer >= 0.f && frame.timer <= 60.f &&
        frame.duration >= 0.f && frame.duration <= 60.f &&
        fabsf(frame.position[0]) < 1e7f && fabsf(frame.position[1]) < 1e7f && fabsf(frame.position[2]) < 1e7f &&
        valid_sweeps(&frame)) {
        motion = frame;
        motion_time = now;
    }
}

static unsigned current_phase(void)
{
    const uint32_t entry = read32(PHASE_ENTRY);
    return entry ? read32(entry) : UINT_MAX;
}

static unsigned crablock_window(void)
{
    return arena == 33 ? 24 : arena == 34 ? 18 : 19;
}

#ifndef CITH_TARGET_PS2
static unsigned crablock_reaction_return(void)
{
    return arena == 33 ? CITH_VA_0006D346 : arena == 34 ? CITH_VA_00066EA6 : CITH_VA_00069F46;
}
#endif

static bool react_to_hit(unsigned kind)
{
    const bool crablock = kind == CRABLOCK_HIT;
    if (crablock && current_phase() != crablock_window()) return false;
#ifdef CITH_TARGET_PS2
    return pal_boss_stock_react_to_hit(crablock);
#else
    const uint32_t descriptor = read32(ARENA_DESCRIPTOR);
    const recomp_func_t react = descriptor ? recomp_lookup(read32(descriptor + (crablock ? 0x14 : 0x10))) : NULL;
    if (!react) return false;
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    // Same no-argument arena callback used by the stock projectile collision.
    g_esp -= 4;
    HLE_MEM32(g_esp) = crablock ? CITH_VA_000730E7 : CITH_VA_00072F01;
    react();
    const bool accepted = crablock ? current_phase() == crablock_window() + 3 : g_eax != 0;
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    return accepted;
#endif
}

static bool seek_stock_phase(unsigned phase, uint32_t seed);

static bool reward_valid(const BossReward *frame, uint32_t expected_attempt, unsigned last_stage)
{
    if (memcmp(frame->tag, "XBR1", 4) || frame->visit != local.visit || frame->attempt != expected_attempt ||
        frame->level != arena || !frame->release || frame->stage < REWARD_RELEASED || frame->stage > last_stage ||
        !(frame->duration > 0.f && frame->duration <= 60.f &&
          frame->remaining >= 0.f && frame->remaining <= frame->duration)) return false;
    for (unsigned i = 0; i < 4; ++i)
        if (!(fabsf(frame->source[i]) < 1e7f && fabsf(frame->destination[i]) < 1e7f)) return false;
    return true;
}

static BossReward reward_sample(uint32_t owner_attempt, uint32_t release)
{
    BossReward frame = {.tag = {'X','B','R','1'}, .visit = local.visit, .attempt = owner_attempt,
                        .release = release, .level = arena, .stage = REWARD_RELEASED,
                        .remaining = read_float(FINALE_REMAINING), .duration = read_float(FINALE_DURATION)};
    copy_from_guest(frame.source, FINALE_SOURCE, sizeof frame.source);
    copy_from_guest(frame.destination, FINALE_DESTINATION, sizeof frame.destination);
    return frame;
}

static void reward_attach_part(bool attached)
{
    const unsigned part = read32(FINALE_PART);
    if (part < 3) write32(FINALE_PART_ATTACHED + part * 4, attached);
}

static void reward_restore(const BossReward *frame, float remaining)
{
    /* Rehydrate the arena's one preallocated pickup, including the stock draw and collision gates. */
    reward_attach_part(false);
    write32(FINALE_PICKUP_DRAW, 1);
    if (!read32(FINALE_PICKUP_ACTIVE)) write_float(FINALE_SPIN, 0.f);
    copy_to_guest(FINALE_SOURCE, frame->source, sizeof frame->source);
    copy_to_guest(FINALE_DESTINATION, frame->destination, sizeof frame->destination);
    write_float(FINALE_REMAINING, remaining);
    write_float(FINALE_DURATION, frame->duration);
    write32(FINALE_PICKUP_ACTIVE, 1);
}

static void reward_publish(void)
{
    const BossReward *frame = role == HOST ? &reward : &reward_proposal;
    if (!frame->release || !paths() || !memcmp(frame, &reward_sent, sizeof *frame)) return;
    if (write_record(role == HOST ? reward_path : reward_guest_path, reward_temporary, frame, sizeof *frame))
        reward_sent = *frame;
}

static void reward_collect(unsigned seat)
{
    if (read32(FINALE_PICKUP_COLLECTED)) return;
    write32(FINALE_PICKUP_COLLECTED, 1);
    motion_next = 0;
    fprintf(stderr, "coop boss: Crablock collected level=%u visit=%u attempt=%u seat=%u\n",
            arena, local.visit, local.attempt, seat);
}

static void reward_receive_host(void)
{
    const unsigned first = pal_guest_inbox_first(true), last = pal_guest_inbox_last(first);
    for (unsigned seat = first; seat <= last; ++seat) {
        BossReward frame;
        if (!read_record(pal_guest_inbox_open(reward_guest_path, seat, NULL), &frame, sizeof frame) ||
            !reward_valid(&frame, local.attempt, REWARD_COLLECTED)) continue;
        if (finale_exposure && frame.release == finale_exposure + 1 && frame.release > reward.release &&
            read32(HIT_COUNT) == MAX_HITS) {
            bool accepted = react_to_hit(CRABLOCK_HIT);
            if (!accepted && transition <= frame.release + 1 && current_phase() != crablock_window() &&
                (!reward.release || reward.stage == REWARD_EXPIRED)) {
                /* The same shot can arrive just after the host closed this exposure. */
                const uint32_t seed = read32(RANDOM_SEED);
                if (seek_stock_phase(finale_pickup_phase(arena) - 1, seed)) {
                    ++transition;
                    transition_seed = seed;
                    motion_next = 0;
                    accepted = true;
                }
            }
            if (accepted) {
                reward_restore(&frame, frame.remaining);
                reward = frame;
                reward.stage = REWARD_RELEASED;
                finale_release = frame.release;
                fprintf(stderr, "coop boss: Crablock release level=%u attempt=%u release=%u seat=%u\n",
                        arena, local.attempt, frame.release, seat);
            }
        }
        if (frame.release == reward.release && reward.stage == REWARD_RELEASED && frame.stage == REWARD_COLLECTED &&
            pickup_window(arena, current_phase()) && read32(FINALE_PICKUP_ACTIVE))
            reward_collect(seat);
    }
}

static void reward_receive_guest(void)
{
    BossReward frame;
    if (!read_record(pal_fopen(reward_path, "rb"), &frame, sizeof frame) ||
        !reward_valid(&frame, guest_attempt, REWARD_EXPIRED) || frame.release < reward.release) return;
    if (frame.release > reward.release ||
        (reward.stage == REWARD_RELEASED && (frame.stage != REWARD_RELEASED || frame.remaining < reward.remaining)))
        reward = frame;
}

static void reward_follow(void)
{
    if (!reward.release || reward_proposal.release > reward.release) return;
    const bool host_landed = motion.transition >= reward.release && motion.phase == finale_pickup_phase(arena);
    const float remaining = host_landed ? 0.f : reward.remaining;
    if (reward.stage == REWARD_COLLECTED) {
        write32(FINALE_PICKUP_COLLECTED, 1);
        pending_pickup = 0;
    } else if (reward.stage == REWARD_EXPIRED) {
        write32(FINALE_PICKUP_ACTIVE, 0);
        write32(FINALE_PICKUP_COLLECTED, 0);
        const unsigned phase = current_phase();
        if (!pickup_window(arena, phase) && phase != finale_pickup_phase(arena) + 1)
            reward_attach_part(true);
        pending_pickup = 0;
    } else if (reward_applied != reward.release || !read32(FINALE_PICKUP_ACTIVE)) {
        const bool local_pickup = reward_proposal.release == reward.release && reward_proposal.stage == REWARD_COLLECTED;
        const bool host_pickup = motion.transition >= reward.release &&
            ((motion.spin_and_claps & FINALE_COLLECTED_FLAG) || motion.phase == finale_pickup_phase(arena) + 2);
        if (reward_applied != reward.release && !local_pickup && !host_pickup) {
            /* The latest snapshot can skip expiry of a previous, locally collected drop. */
            write32(FINALE_PICKUP_COLLECTED, 0);
            pending_pickup = 0;
        }
        reward_restore(&reward, remaining);
        reward_applied = reward.release;
    } else if (remaining == 0.f) {
        write_float(FINALE_REMAINING, 0.f);
    }
}

static void report_hit(uint32_t window, unsigned kind)
{
    if (!window || window == reported_hit || !paths()) return;
    const BossHits frame = {.tag = {'X','B','H','2'}, .visit = local.visit, .attempt = guest_attempt,
                            .transition = window, .level = arena, .kind = kind};
    if (write_record(hits_path, hits_temporary, &frame, sizeof frame)) reported_hit = window;
}

static void publish_funnel_hits(void)
{
    if (funnel_total == funnel_sent || !paths()) return;
    /* A cumulative seat total survives coalesced snapshots and is independent of boss HP. */
    const BossHits frame = {.tag = {'X','B','H','3'}, .visit = local.visit, .attempt = guest_attempt,
                            .transition = funnel_window, .level = arena, .kind = funnel_total};
    if (write_record(hits_path, hits_temporary, &frame, sizeof frame)) funnel_sent = funnel_total;
}

static void credit_funnel_hits(unsigned count)
{
    const unsigned before = read32(HIT_COUNT);
    if (before >= MAX_HITS) return;
    if (count > MAX_HITS - before) count = MAX_HITS - before;
    write32(HIT_COUNT, before + count);
#ifdef CITH_TARGET_PS2
    write_float(HIT_FLASH, 3.0f);
#else
    write32(HIT_FLASH, read32(CITH_VA_002164D8));
#endif
    motion_next = 0;
}

static unsigned funnel_milestone(unsigned phase)
{
    if (phase == 4) return 3;
    if (arena == 33) return phase >= 10 && phase <= 12 ? 6 : phase == 19 ? 9 : 0;
    if (phase == 9) return 6;
    return phase == (arena == 34 ? 13u : 14u) ? 9 : 0;
}

static void hits_receive(void)
{
    const unsigned first = pal_guest_inbox_first(true), last = pal_guest_inbox_last(first);
    for (unsigned seat = first; seat <= last; ++seat) {
        BossHits frame;
        uint64_t generation;
        if (!read_record(pal_guest_inbox_open(hits_path, seat, &generation), &frame, sizeof frame) ||
            frame.visit != local.visit || frame.attempt != local.attempt || frame.level != arena)
            continue;
        const uint32_t current = transition, stock = read32(HIT_COUNT);
        if (!memcmp(frame.tag, "XBH3", 4)) {
            if (funnel_receipts[seat].generation != generation) {
                funnel_receipts[seat].generation = generation;
                funnel_receipts[seat].total = 0;
            }
            if (frame.kind <= funnel_receipts[seat].total) continue;
            const unsigned delta = frame.kind - funnel_receipts[seat].total;
            funnel_receipts[seat].total = frame.kind;
            if (stock < MAX_HITS) {
                if (current && frame.transition == current && react_to_hit(FUNNEL_HIT)) confirmed_hit = current;
                else delayed_funnel_credit = true;
                credit_funnel_hits(delta);
            }
            continue;
        }
        if (memcmp(frame.tag, "XBH2", 4) || !frame.transition || frame.kind > CRABLOCK_PICKUP) continue;
        if (frame.kind == CRABLOCK_PICKUP) {
            /* The same actor floats through both release and pickup phases. */
            if (finale_release && frame.transition >= finale_release && frame.transition <= current &&
                pickup_window(arena, current_phase()) && stock == MAX_HITS && read32(FINALE_PICKUP_ACTIVE) &&
                !read32(FINALE_PICKUP_COLLECTED)) {
                reward_collect(seat);
                return;
            }
            continue;
        }
        if (confirmed_hit == current || frame.transition != current ||
            (frame.kind == CRABLOCK_HIT ? stock != MAX_HITS : stock >= MAX_HITS)) continue;
        if (!react_to_hit(frame.kind)) continue;
        if (frame.kind == FUNNEL_HIT) credit_funnel_hits(1);
        confirmed_hit = current;
        return;
    }
    if (delayed_funnel_credit) {
        /* Credit is immediate. If it crossed a stage threshold outside the native hit
           window, let the next live recoil run the stock stage transition. */
        const unsigned needed = funnel_milestone(current_phase());
        if (needed && read32(HIT_COUNT) >= needed) react_to_hit(FUNNEL_HIT);
    }
}

void pal_boss_poll(int seat_role, uint32_t level, uint32_t visit, uint64_t now, bool peer)
{
    role = seat_role;
    connected = peer;
    frame_time = now;
    if (!pal_boss_level(level) || !in_arena() || !paths()) return;
    if (visit && local.visit && visit != local.visit) retired_attempt = 0;
    local.visit = visit ? visit : local.visit;
    if (!local.visit) return;
    update_dialogue();
    if (role == HOST) {
        publish_stage(waiting_wipe ? (loss_done ? RETRY : WIPE) : (opening_done ? ACTIVE : INTRO));
        if (local.stage == ACTIVE && now >= next_read) {
            next_read = now + 30;
            reward_receive_host();
            hits_receive();
        }
    } else if (role == GUEST && connected && now >= next_read) {
        next_read = now + 20;
        if (!waiting_since) waiting_since = now;
        BossFrame frame;
        if (read_record(pal_fopen(path, "rb"), &frame, sizeof frame) &&
            !memcmp(frame.tag, "XBS1", 4) && frame.visit == local.visit &&
            frame.level == level && frame.attempt && frame.stage >= INTRO && frame.stage <= RETRY) {
            if (frame.stage <= ACTIVE && frame.attempt > retired_attempt &&
                (!guest_attempt || (!opening_done && host.stage >= WIPE && frame.attempt > guest_attempt))) {
                guest_attempt = frame.attempt;
                motion = (BossMotion){0};
                reward = reward_sent = reward_proposal = (BossReward){0};
                reward_applied = 0;
                funnel_window = funnel_total = funnel_sent = 0;
                clap_playback = false;
                clap_transition = 0;
                host_frame_time = 0;
                memset(&guest_hail, 0, sizeof guest_hail);
            }
            if (memcmp(&frame, &host, sizeof frame) != 0 || host_frame_time == 0)
                host_frame_time = now;
            host = frame;
        }
        if (host.stage == ACTIVE) {
            motion_receive(now);
            reward_receive_guest();
        }
        if (!host.attempt && now - waiting_since >= 8000) connected = false;
    }
}

static bool host_released(void)
{
    return host.attempt == guest_attempt && host.stage == ACTIVE;
}

static bool host_started_attempt(void)
{
    return guest_attempt && host.attempt == guest_attempt && host.visit == local.visit &&
           host.level == arena && host.stage >= ACTIVE;
}

static bool host_finished_tutorial(void)
{
    return guest_attempt && host.attempt == guest_attempt && host.visit == local.visit &&
           host.level == arena &&
           (host.stage >= ACTIVE || (host.stage == INTRO && host.reserved >= INTRO_ORBIT_MIN));
}

uint32_t pal_boss_active_attempt(void)
{
    if (!in_arena() || !opening_done) return 0;
    if (role == HOST && local.stage == ACTIVE) return local.attempt;
    if (role == GUEST && connected && host_released()) return guest_attempt;
    return 0;
}

static bool following(void)
{
    return role == GUEST && connected && in_arena() && opening_done && host_released() && motion.serial;
}

static bool following_spin(void)
{
    if (!autonomous_step || !following() || guest_wipe || !motion_spin(&motion) ||
        applied_transition != motion.transition) return false;
    const uint32_t entry = read32(PHASE_ENTRY);
    return entry && read32(entry) == motion.phase;
}

static bool uses_palm_windup(void)
{
    return arena == 33 || arena == 35;
}

static bool guest_palm_windup(void)
{
    return role == GUEST && connected && in_arena() && !guest_wipe && uses_palm_windup();
}

static bool palm_launch_ready(void)
{
    const uint64_t age = frame_time - motion_time;
    return following() && motion.phase == PALM_ATTACK && applied_transition != motion.transition &&
           age <= MOTION_SAMPLE_MS && motion.timer > (float)age * .001f;
}

static bool sweep_record(unsigned index)
{
    /* A different stock attack can use the same pool for bone 15. */
    return arena != 33 && read32(SWEEP_RECORDS + index * SWEEP_STRIDE + SWEEP_BONE) == 9 + index * 2;
}

static bool sweep_phase(unsigned phase)
{
    return (arena == 34 && phase == 13) || (arena == 35 && phase == 14);
}

static void motion_publish(void)
{
    const uint32_t entry = read32(PHASE_ENTRY);
    if (!entry || !transition || !local.visit || frame_time < motion_next) return;
    motion_next = frame_time + 40;
    BossMotion frame = {.tag = {'X','B','M','2'}, .visit = local.visit, .attempt = local.attempt,
                        .serial = ++motion_serial, .transition = transition, .seed = transition_seed,
                        .level = arena, .phase = read32(entry), .hits = read32(HIT_COUNT),
                        .timer = read_float(PHASE_TIME), .duration = read_float(PHASE_DURATION)};
    copy_from_guest(frame.position, ROOT_POSITION, sizeof frame.position);
    if (spin_transition == transition && spin_direction && isfinite(spin_yaw) && fabsf(spin_rate) <= 32.f) {
        frame.spin_and_claps = spin_direction;
        frame.yaw = spin_yaw;
        frame.yaw_rate = spin_rate;
    }
    if (arena == 33 && (frame.phase == CLAP_STRIKE || frame.phase == CLAP_PAUSE)) {
        const unsigned count = read32(CLAPS_LAUNCHED) + 1;
        if (count && count <= CLAP_COUNT + 1) frame.spin_and_claps |= count << 8;
    } else if (arena == 34 && (frame.phase == HAIL_PHASE || frame.phase == HAIL_WAIT)) {
        const unsigned count = read32(HAIL_LAUNCHED), variant = read32(HAIL_VARIANT);
        if (count <= HAIL_SHOTS && variant && variant <= 3 &&
            (frame.phase != HAIL_WAIT || count == HAIL_SHOTS))
            frame.spin_and_claps |= ((count + 1) << 8) | (variant << HAIL_VARIANT_SHIFT) |
                                    (read32(HAIL_ALTERNATION) ? HAIL_DIRECTION : 0);
    }
    if (frame.hits == MAX_HITS && read32(FINALE_PICKUP_COLLECTED) &&
        (pickup_window(arena, frame.phase) || frame.phase == finale_pickup_phase(arena) + 2))
        frame.spin_and_claps |= FINALE_COLLECTED_FLAG;
    for (unsigned i = 0; i < SWEEP_COUNT; ++i) {
        const uint32_t row = SWEEP_RECORDS + i * SWEEP_STRIDE;
        if (sweep_record(i) && read32(row + SWEEP_ACTIVE))
            frame.sweep[i] = (BossSweep){read32(row + SWEEP_CLOSING) ? SWEEP_RETIRING : SWEEP_OPEN,
                read_float(row + SWEEP_SEED), read_float(row + SWEEP_LEAD),
                read_float(row + SWEEP_TAIL), read_float(row + SWEEP_RATE)};
    }
    write_record(motion_path, motion_temporary, &frame, sizeof frame);
}

static bool valid_stock_phase(unsigned phase)
{
    const uint32_t table = read32(PHASE_TABLE), count = read32(PHASE_COUNT);
    if (!table || !count || count > 64 || phase >= count) return false;
    for (unsigned i = 0; i < count; ++i)
        if (read32(table + i * 16) == phase) return true;
    return false;
}

static bool palm_lightning_allowed(unsigned level, unsigned phase)
{
    if (phase >= 2 && phase <= 4) return true;
    return level == 33 && phase >= 7 && phase <= 9;
}

static void maybe_clear_palm_lightning(unsigned phase)
{
    if (!uses_palm_windup() || palm_lightning_allowed(arena, phase)) return;
    write32(PALM_LIGHTNING, 0);
    if (!read32(PALM_LIGHTNING_SOUND)) return;
#ifdef CITH_TARGET_PS2
    pal_boss_stock_stop_palm_sound(PALM_LIGHTNING_SOUND);
#else
    const recomp_func_t stop = recomp_lookup(SOUND_STOP_ADDR);
    if (!stop) return;
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= 8;
    HLE_MEM32(g_esp) = CITH_VA_0006A79B;
    HLE_MEM32(g_esp + 4) = PALM_LIGHTNING_SOUND;
    stop();
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
#endif
}

static bool riding_any_platform(void)
{
    uint32_t actor = read32(PLATFORM_LIST);
    for (unsigned seen = 0; actor && seen < 128; ++seen, actor = read32(actor + PLATFORM_NEXT))
        if (read32(actor + PLATFORM_FLAGS) & PLATFORM_HAS_RIDER) return true;
    return false;
}

static bool host_can_finish_victory(void)
{
    /* Stock gates victory on local Cat idle on floor (Boss 1/2) or riding a non-crumbling pad (Boss 3).
       A downed Host cannot satisfy either gate after a teammate wins, and Boss 3's Victory init
       immediately restores every crumbling pad to solid. */
    if (pal_team_hold_cat(arena, 0)) return true;
    return arena == 35 && riding_any_platform();
}

static bool seek_stock_phase(unsigned phase, uint32_t seed)
{
    const uint32_t random = read32(RANDOM_SEED);
    write32(RANDOM_SEED, seed);
#ifdef CITH_TARGET_PS2
    const bool accepted = pal_boss_stock_request_phase(phase);
#else
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= 8;
    HLE_MEM32(g_esp) = CITH_VA_000D9845;
    HLE_MEM32(g_esp + 4) = phase;
    HLE_CALL_ORIGINAL(CITH_BossPhase);
    const bool accepted = g_eax != 0;
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
#endif
    write32(RANDOM_SEED, random);
    if (accepted) maybe_clear_palm_lightning(phase);
    return accepted;
}

static bool guest_victory_released(void)
{
    /* Once accepted, keep the release even when the host has already left the arena. */
    guest_victory_done |= pal_dialogue_victory_done();
    return guest_victory_done;
}

static bool clap_phase(unsigned phase)
{
    return phase >= CLAP_WINDUP && phase <= CLAP_PAUSE;
}

static bool follow_claps(unsigned phase, bool fresh, float target, float dt)
{
    if (arena != 33) return false;
    const bool host_claps = clap_phase(motion.phase);
    const unsigned count = motion.spin_and_claps >> 8;
    /* A later train may already be underway when motion resumes after a long gap. */
    const unsigned offset = !count ? 0 : 2 * count - (motion.phase == CLAP_STRIKE ? 1 : 2);
    const uint32_t start = host_claps && (count || motion.phase == CLAP_WINDUP) &&
                           motion.transition > offset ? motion.transition - offset : 0;
    if (!clap_playback || (start && clap_transition && start > clap_transition)) {
        if (!fresh || !host_claps || !valid_stock_phase(motion.phase)) return false;
        clap_playback = true;
        clap_transition = start;
        seek_stock_phase(motion.phase, motion.seed);
        /* A late join resumes the current clap or rest. Never replay past impacts. */
        if (motion.phase != CLAP_WINDUP)
            write32(CLAPS_LAUNCHED, count ? count - 1 : (motion.phase == CLAP_STRIKE ? CLAP_COUNT - 1 : CLAP_COUNT));
        if (motion.phase != CLAP_STRIKE) {
            write_float(PHASE_DURATION, motion.duration);
            write_float(PHASE_TIME, target + dt);
        }
        return true;
    }
    if (phase == CLAP_END && fresh && motion.phase >= CLAP_END) {
        clap_playback = false;
        clap_transition = 0;
        if (motion.phase != CLAP_END) return false;
        /* Already entered through the native end callback; don't restart its animation. */
        applied_transition = motion.transition;
        timed_phase = motion.timer > 0.f;
        write_float(PHASE_DURATION, motion.duration);
        write_float(PHASE_TIME, target + dt);
        return true;
    }
    if (fresh && !host_claps && motion.phase > CLAP_END) {
        clap_playback = false;
        clap_transition = 0;
        return false;
    }
    /* A sample is not a clap event. Let the stock clip finish and create its own wave exactly once. */
    if (fresh && phase == motion.phase &&
        (phase == CLAP_WINDUP || (phase == CLAP_PAUSE && count == read32(CLAPS_LAUNCHED) + 1))) {
        const float local_time = read_float(PHASE_TIME);
        const float adjust = (target - local_time) * (1.f - expf(-4.f * dt));
        write_float(PHASE_TIME, fmaxf(0.f, local_time + fminf(dt * .2f, fmaxf(-dt * .2f, adjust))));
    }
    return true;
}

static void follow_body(float dt)
{
    write32(HIT_COUNT, motion.hits);
    const float blend = 1.f - expf(-10.f * dt);
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t address = ROOT_POSITION + i * 4;
        const float position = read_float(address);
        write_float(address, position + (motion.position[i] - position) * blend);
    }
}

static bool following_hail(void)
{
    if (arena != 34 || !following() || !(motion.spin_and_claps >> 8) || motion.transition != applied_transition ||
        (motion.phase != HAIL_PHASE && motion.phase != HAIL_WAIT) || current_phase() != motion.phase)
        return false;
    const uint32_t volley = motion.transition - (motion.phase == HAIL_WAIT);
    if (guest_hail.transition != volley) {
        memset(&guest_hail, 0, sizeof guest_hail);
        guest_hail.transition = volley;
    }
    return true;
}

static void follow_hail_landings(void)
{
    if (motion.phase != HAIL_WAIT || frame_time - motion_time > MOTION_SAMPLE_MS ||
        !following_hail() || guest_hail.played >= HAIL_SHOTS) return;
    const unsigned variant = (motion.spin_and_claps & HAIL_FLAGS) >> HAIL_VARIANT_SHIFT;
#ifdef CITH_TARGET_PS2
    const uint32_t spin_bits = (motion.spin_and_claps & HAIL_DIRECTION) ? 0xBE32B8C3u : 0x3E32B8C3u;
    if (!guest_hail.played) {
        write32(HAIL_LANE_SEED, 0xC0490FDBu);
        write32(HAIL_LANE_MODE, variant == 2);
    }
    const float speed = 30000.f;
    const float rise = speed * speed / (2.f * 10000.f);
#else
    const unsigned spin = motion.spin_and_claps & HAIL_DIRECTION ? HAIL_SPIN_POSITIVE : HAIL_SPIN_NEGATIVE;
    const uint32_t spin_bits = read32(spin);
    if (!guest_hail.played) {
        write32(HAIL_LANE_SEED, read32(HAIL_LANE_BIAS));
        write32(HAIL_LANE_MODE, variant == 2);
    }
    const float speed = read_float(HAIL_SPEED);
    const float rise = speed * speed / (2.f * read_float(HAIL_GRAVITY));
#endif
    for (unsigned i = guest_hail.played; i < HAIL_SHOTS; ++i) {
        const uint32_t row = HAIL_ROWS + i * HAIL_ROW_SIZE;
        /* Skip the muzzle. Stock's next projectile step initializes the falling lane and collision. */
        write32(row, 1);
        write32(row + 4, 0);
        write32(row + 8, read32(HAIL_CENTER));
        write_float(row + 0xC, read_float(HAIL_CENTER + 4) + rise * (.45f + .05f * i));
        write32(row + 0x10, read32(HAIL_CENTER + 8));
        write_float(row + 0x14, 1.f);
        write32(row + 0x1C, spin_bits);
        write_float(row + 0x20, 0.f);
    }
    guest_hail.played = HAIL_SHOTS;
    write32(HAIL_LAUNCHED, HAIL_SHOTS);
}

static void follow_motion(void)
{
    if (!following()) return;
    const uint32_t entry = read32(PHASE_ENTRY), table = read32(STATE_TABLE);
    const unsigned victory_phase = finale_pickup_phase(arena) + 2;
    /* The timed-phase hold is for host-driven attacks. Victory has a stock exit at zero. */
    if (guest_victory_released() && entry && read32(entry) == victory_phase) return;
    /* Phase one restores the gameplay row before we can seek to a later attack. */
    if (entry && read32(entry) == 1 && (!table || read32(table + 0xC) != GAMEPLAY_ROW)) return;
    if (reward_proposal.release > reward.release) {
        /* Don't undo a local stock break with a motion sample from before that hit. */
        if (motion.transition < reward_proposal.release && read32(FINALE_PICKUP_ACTIVE)) return;
        if (motion.transition >= reward_proposal.release && !pickup_window(arena, motion.phase)) {
            if (frame_time - reward_proposed_at <= 3000) return;
            write32(FINALE_PICKUP_ACTIVE, 0);
            write32(FINALE_PICKUP_COLLECTED, 0);
            reward_attach_part(true);
            reward_proposal = (BossReward){0};
        }
    }
    const uint64_t sample_age = frame_time - motion_time;
    const float age = (float)sample_age * .001f;
    const float dt = fminf(.1f, fmaxf(0.f, read_float(GAME_DT)));
    const float target = fmaxf(0.f, motion.timer - age);
    if (sample_age <= MOTION_SAMPLE_MS) {
        if ((motion.spin_and_claps & FINALE_COLLECTED_FLAG) || motion.phase == victory_phase) {
            write32(FINALE_PICKUP_COLLECTED, 1);
            pending_pickup = 0;
        } else if (pending_pickup && reward.stage != REWARD_RELEASED && motion.transition > pending_pickup &&
                   (motion.phase != finale_pickup_phase(arena) || motion.transition != pending_pickup + 1)) {
            /* The host closed this exposure without committing the local pickup. */
            write32(FINALE_PICKUP_COLLECTED, 0);
            pending_pickup = 0;
        }
    }
    if (entry && follow_claps(read32(entry), sample_age <= MOTION_SAMPLE_MS, target, dt)) {
        if (sample_age <= MOTION_SAMPLE_MS) follow_body(dt);
        return;
    }
    const bool seek = motion.transition != applied_transition || !entry || read32(entry) != motion.phase;
    if (sample_age > MOTION_SAMPLE_MS || (seek && sweep_phase(motion.phase) && sample_age > ANGLE_SAMPLE_MS)) {
        /* Don't start a new sweep based on a snapshot that may already have retired. */
        if (timed_phase && read_float(PHASE_TIME) <= dt) write_float(PHASE_TIME, dt + .001f);
        return;
    }
    if (seek && valid_stock_phase(motion.phase)) {
        /* Phase 4's initializer only starts a timer. The real windup step seeds yaw and launches both hands. */
        if (uses_palm_windup() && motion.phase == PALM_ATTACK) {
            if (palm_launch_ready() && entry && read32(entry) != PALM_WINDUP && table &&
                read32(table + 0xC) == GAMEPLAY_ROW && valid_stock_phase(PALM_WINDUP))
                seek_stock_phase(PALM_WINDUP, motion.seed);
            return;
        }
        spin_correction = (BossAngleCorrection){0};
        if (sweep_phase(motion.phase) && motion.sweep[0].state == SWEEP_OPEN)
            write_float(SPIN_DIRECTION, motion.sweep[0].rate < 0.f ? -1.f : 1.f);
        /* Seeking past the phase-17 callback skips the native spin-up reset. */
        if (arena == 33 && motion.phase == FUNNEL_ACCELERATE && entry && read32(entry) == FUNNEL_READY)
            write_float(FUNNEL_RATE, 0.f);
        if (entry && (applied_transition || read32(entry) != motion.phase)) {
            const bool release_phase = motion.phase + 1u == finale_pickup_phase(arena);
            const bool preserve_reward = release_phase &&
                reward.stage == REWARD_RELEASED && reward.release == motion.transition &&
                reward_applied == reward.release && read32(FINALE_PICKUP_ACTIVE);
            const float remaining = preserve_reward ? read_float(FINALE_REMAINING) : 0.f;
            /* A genuine guest hit may already have run this release initializer. */
            if (!release_phase || current_phase() != motion.phase ||
                !read32(FINALE_PICKUP_ACTIVE)) seek_stock_phase(motion.phase, motion.seed);
            if (preserve_reward) reward_restore(&reward, remaining);
        }
        applied_transition = motion.transition;
        timed_phase = motion.timer > 0.f;
        write_float(PHASE_DURATION, motion.duration);
        write_float(PHASE_TIME, target + dt);
    } else {
        /* Preserve the native countdown through missing samples; correct bounded drift when they return. */
        const float local_time = read_float(PHASE_TIME);
        const float adjust = (target - local_time) * (1.f - expf(-8.f * dt));
        write_float(PHASE_TIME, fmaxf(0.f, local_time + fminf(dt * .8f, fmaxf(-dt * 2.f, adjust))));
    }
    if (arena == 33 && motion.phase == FUNNEL_OPEN && current_phase() == FUNNEL_OPEN) {
        /* Phase 19 only decelerates. Entering without phase 18 can otherwise leave it at zero. */
#ifdef CITH_TARGET_PS2
        const float minimum = 1.39626348f;
        if (!(read_float(FUNNEL_RATE) >= minimum)) {
            const float maximum = 2.44346094f;
#else
        const float minimum = read_float(FUNNEL_MIN_RATE);
        if (!(read_float(FUNNEL_RATE) >= minimum)) {
            const float maximum = read_float(FUNNEL_MAX_RATE);
#endif
            const float sampled = sample_age <= ANGLE_SAMPLE_MS && motion_spin(&motion) ? fabsf(motion.yaw_rate) : 0.f;
            write_float(FUNNEL_RATE, fminf(maximum, fmaxf(minimum, sampled)));
        }
    }
    timed_phase |= motion.timer > 0.f;
    if (timed_phase && read_float(PHASE_TIME) <= dt) write_float(PHASE_TIME, dt + .001f);
    follow_body(dt);
}

static bool matching_active(const Message *messages, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (active_message(messages[i])) return true;
    return false;
}

bool pal_boss_local_dialogue(void)
{
    return role == GUEST && connected && in_arena() &&
           (active_message(arena_tutorial) || active_message(loss) || matching_active(openings, opening_count) ||
            matching_active(victory, victory_count));
}

bool pal_boss_victory_dialogue_done(void)
{
    if (role != HOST || !in_arena() || !victory_count) return false;
    for (unsigned i = 0; i < victory_count; ++i)
        if (pending_message(victory[i])) return false;
    return true;
}

uint32_t pal_boss_dialogue_attempt(void)
{
    if (!in_arena()) return 0;
    if (role == HOST) return local.attempt;
    /* A spectator can join during defeat, when there is no active guest attempt to simulate. */
    return role == GUEST && connected && host.visit == local.visit && host.level == arena &&
           host.attempt > retired_attempt ? host.attempt : 0;
}

static bool released_dialogue_is_active(void)
{
    if (role != GUEST || !connected || !in_arena()) return false;
    if (guest_victory_released() && matching_active(victory, victory_count)) return true;
    if (host_finished_tutorial() && active_message(arena_tutorial)) return true;
    return host_started_attempt() && (!opening_done && matching_active(openings, opening_count));
}

static bool boss_on_dialogue_update_pre(void)
{
    const uint32_t state = read32(COMMS_STATE);
    const bool released = state && released_dialogue_is_active();
    const bool closing = (state == COMMS_VISIBLE || state == COMMS_CLOSING) && released;
    if (state == COMMS_OPENING && released)
        write32(COMMS_FADE, read32(COMMS_FADE_DURATION));
    /* Native final confirmation (78BF0(0)) requests this same closing state. */
    if (closing) write32(COMMS_STATE, COMMS_CLOSING);
    return closing;
}

static void boss_on_dialogue_update_post(bool closing)
{
    /* Allow one closing tick to stop this message's voice before dequeuing it. */
    if (closing && read32(COMMS_STATE) == COMMS_CLOSING) write_float(COMMS_FADE, 0.f);
    pal_dialogue_publish(pal_boss_victory_dialogue_done());
}

bool pal_boss_confirm_dialogue(void)
{
    return role == GUEST && connected && in_arena() && guest_wipe && active_message(loss);
}

bool pal_boss_hold_cat(void)
{
    return role == GUEST && connected && in_arena() && opening_count &&
           (!opening_done || !host_released()) && !guest_wipe;
}

void pal_boss_team_wipe(void)
{
    if (!in_arena()) return;
    if (role == HOST) {
        waiting_wipe = true;
        publish_stage(WIPE);
    } else if (role == GUEST) {
        guest_wipe = true;
    }
}

bool pal_boss_wait_retry(void)
{
    return role == GUEST && connected && in_arena() && guest_attempt &&
           host.attempt == guest_attempt && host.stage != RETRY;
}

const char *pal_boss_wait_message(void)
{
    if (!pal_boss_hold_cat() || !opening_done) return NULL;
    return host.stage == WIPE ? "Waiting for the host to retry" : "Host is still in dialogue";
}

static void boss_on_init(void)
{
    const uint32_t level = read32(LEVEL);
    arena = pal_boss_level(level) ? level : 0;
    if (!arena) return;
    uint32_t visit = local.level == arena ? local.visit : 0;
    retired_attempt = visit && guest_wipe ? guest_attempt : 0;
    local = (BossFrame){.tag = {'X','B','S','1'}, .visit = visit, .attempt = ++attempt, .level = arena};
    opening_count = victory_count = 0;
    opening_done = loss_done = waiting_wipe = guest_wipe = guest_victory_done = false;
    arena_tutorial = loss = (Message){0};
    guest_attempt = 0;
    next_read = waiting_since = host_frame_time = 0;
    host = (BossFrame){0};
    motion = (BossMotion){0};
    transition = transition_seed = applied_transition = motion_serial = reported_hit = confirmed_hit = 0;
    funnel_window = funnel_total = funnel_sent = 0;
    memset(funnel_receipts, 0, sizeof funnel_receipts);
    delayed_funnel_credit = false;
    finale_release = finale_exposure = pending_pickup = 0;
    reward = reward_sent = reward_proposal = (BossReward){0};
    reward_applied = 0;
    spin_direction = 0;
    spin_correction = (BossAngleCorrection){0};
    memset(sweep_correction, 0, sizeof sweep_correction);
    timed_phase = clap_playback = false;
    clap_transition = 0;
    memset(&guest_hail, 0, sizeof guest_hail);
    motion_time = motion_next = 0;
}

static void boss_on_comms_enqueue(PalBossCommsKind kind, uint32_t text, uint32_t mode,
                                  uint32_t portrait, uint32_t audio, bool accepted)
{
    if (!role || !in_arena() || !accepted) return;
    const Message message = {text, mode, portrait, audio};
    switch (kind) {
    case PAL_BOSS_COMMS_TUTORIAL:
        /* The phase-zero Fish prompt is not Quinn's opening barrier. */
        arena_tutorial = message;
        break;
    case PAL_BOSS_COMMS_OPENING:
        if (opening_count < 2) openings[opening_count++] = message;
        opening_done = false;
        break;
    case PAL_BOSS_COMMS_LOSS:
        loss = message;
        loss_done = false;
        break;
    case PAL_BOSS_COMMS_VICTORY:
        if (victory_count < 2) victory[victory_count++] = message;
        break;
    case PAL_BOSS_COMMS_NONE:
        break;
    }
}

static void boss_on_step_pre(PalBossStepFrame *st)
{
    const bool enabled = role && in_arena();
    if (enabled) {
        update_dialogue();
        if (role == HOST && waiting_wipe && loss_done) publish_stage(RETRY);
    }
    const bool hold = enabled && opening_count && !guest_wipe &&
                      (role == GUEST ? pal_boss_hold_cat() : !opening_done && !waiting_wipe);
    if (enabled && role == GUEST && connected && !read32(COMMS_STATE) && !read32(COMMS_QUEUE)) {
        const uint32_t entry = read32(PHASE_ENTRY);
        if (entry && read32(entry) == 0) {
            if (host_started_attempt()) {
                /* Host already started the fight: end the guest's remaining entrance countdown. */
                write_float(PHASE_TIME, 0.f);
            } else if (!opening_count && host_finished_tutorial()) {
                /* Orbit around Quinn's machine in sync with the host, accelerating up to 4x when behind. */
                const float raw_dt = read_float(GAME_DT);
                const float dt = (raw_dt > 0.f && isfinite(raw_dt)) ? fminf(.1f, raw_dt) : (1.f / 60.f);
                const float local_t = read_float(PHASE_TIME);
                if (host.reserved == INTRO_ORBIT_DONE) {
                    if (local_t > dt)
                        write_float(PHASE_TIME, fmaxf(0.f, local_t - dt * 3.f));
                } else if (host.reserved >= INTRO_ORBIT_MIN && host.reserved <= INTRO_ORBIT_MAX) {
                    const float sample_rem = (float)(host.reserved - INTRO_ORBIT_MIN) * 0.05f;
                    const float elapsed = (frame_time >= host_frame_time)
                                              ? (float)(frame_time - host_frame_time) * 0.001f : 0.f;
                    const float host_rem = fmaxf(0.f, sample_rem - fminf(elapsed, 0.5f));
                    if (local_t > host_rem + 0.05f) {
                        const float extra = fminf(dt * 3.f, local_t - host_rem);
                        write_float(PHASE_TIME, fmaxf(dt + 0.001f, local_t - extra));
                    } else if (local_t <= dt && host_rem > dt) {
                        write_float(PHASE_TIME, dt + 0.001f);
                    }
                }
            }
        }
    }
    const uint32_t table = hold ? read32(STATE_TABLE) : 0;
    const uint32_t previous = table ? read32(table + 0xC) : 0;
    const bool manage_guest_reward = enabled && !hold && !guest_wipe && role == GUEST && connected && host_released();
    if (enabled && !hold && !guest_wipe) {
        follow_motion();
        follow_hail_landings();
    }
    if (manage_guest_reward) reward_follow();
    const BossReward *available = reward_proposal.release > reward.release ? &reward_proposal : &reward;
    const bool possible_pickup = manage_guest_reward &&
        read32(FINALE_PICKUP_ACTIVE) && !read32(FINALE_PICKUP_COLLECTED) &&
        !pal_team_hold_cat(arena, 0) && (available->stage == REWARD_RELEASED ||
        (following() && pickup_window(arena, current_phase()) && read32(HIT_COUNT) == MAX_HITS));
    /* Stock's scripted row does neutral animation/render work, but skips the fight step. */
    if (table) write32(table + 0xC, SCRIPTED_ROW);
    spin_direction = 0;
    spin_rate = 0.f;
    autonomous_step = enabled && !hold;

    memset(st, 0, sizeof *st);
    st->enabled = enabled;
    st->hold = hold;
    st->manage_guest_reward = manage_guest_reward;
    st->possible_pickup = possible_pickup;
    st->table = table;
    st->previous = previous;
    st->available_stage = (uint8_t)available->stage;
    st->available_release = available->release;
    st->available_visit = available->visit;
    st->available_attempt = available->attempt;
    st->available_level = available->level;
    st->available_remaining = available->remaining;
    st->available_duration = available->duration;
    memcpy(st->available_source, available->source, sizeof st->available_source);
    memcpy(st->available_destination, available->destination, sizeof st->available_destination);
}

static void boss_on_step_post(const PalBossStepFrame *st)
{
    autonomous_step = false;
    if (st->possible_pickup && read32(FINALE_PICKUP_COLLECTED)) {
        pending_pickup = st->available_stage == REWARD_RELEASED ?
                         (applied_transition > st->available_release ? applied_transition : st->available_release) : applied_transition;
        if (st->available_stage == REWARD_RELEASED) {
            reward_proposal = (BossReward){
                .tag = {'X','B','R','1'},
                .visit = st->available_visit,
                .attempt = st->available_attempt,
                .release = st->available_release,
                .level = st->available_level,
                .stage = REWARD_COLLECTED,
                .remaining = st->available_remaining,
                .duration = st->available_duration,
            };
            memcpy(reward_proposal.source, st->available_source, sizeof reward_proposal.source);
            memcpy(reward_proposal.destination, st->available_destination, sizeof reward_proposal.destination);
        }
    }
    if (st->manage_guest_reward) {
        reward_publish();
        report_hit(pending_pickup, CRABLOCK_PICKUP);
    }
    if (st->enabled && role == GUEST && connected && guest_attempt) publish_funnel_hits();
    if (st->table && read32(STATE_TABLE) == st->table && read32(st->table + 0xC) == SCRIPTED_ROW)
        write32(st->table + 0xC, st->previous);
    if (st->enabled && role == HOST && opening_done && !waiting_wipe) {
        if (reward.stage == REWARD_RELEASED) {
            if (read32(FINALE_PICKUP_COLLECTED)) reward.stage = REWARD_COLLECTED;
            else if (!read32(FINALE_PICKUP_ACTIVE)) reward.stage = REWARD_EXPIRED;
            if (read_float(FINALE_REMAINING) <= 0.f) reward.remaining = 0.f;
        }
        const unsigned pickup = finale_pickup_phase(arena), phase = current_phase();
        const bool won_pickup = phase == pickup && read32(FINALE_PICKUP_COLLECTED);
        const bool won_replay = phase == pickup - 7 && read32(HIT_COUNT) >= MAX_HITS &&
            read8(CRABLOCK_OWNED + (arena - 33));
        if ((won_pickup || won_replay) && read_float(PHASE_TIME) <= 0.f && host_can_finish_victory()) {
            const uint32_t seed = read32(RANDOM_SEED);
            if (seek_stock_phase(pickup + 2, seed)) {
                ++transition;
                transition_seed = seed;
                motion_next = 0;
                fprintf(stderr, "coop boss: victory unblocked level=%u attempt=%u phase=%u->%u down=%d\n",
                        arena, local.attempt, phase, pickup + 2, (int)pal_team_hold_cat(arena, 0));
            }
        }
        reward_publish();
        motion_publish();
    }
}

static void boss_on_spin_advance_pre(float speed)
{
    if (following_spin()) {
        write_float(SPIN_DIRECTION, motion_spin(&motion) == SPIN_REVERSE ? -1.f : 1.f);
    }
    if (autonomous_step) {
        spin_rate = speed * read_float(SPIN_DIRECTION);
    }
}

static void boss_on_spin_matrix_pre(void)
{
    const float yaw = read_float(SPIN_ANGLE);
    if (following_spin() && isfinite(yaw)) {
        const float dt = fminf(.1f, fmaxf(0.f, read_float(SPIN_DT)));
        const float age = (float)(frame_time - motion_time) * .001f;
        const float target = motion.yaw + motion.yaw_rate * (age + dt * .5f);
        /* Correct the native angle before it builds the shared render/contact transform. */
        const bool current = frame_time - motion_time <= ANGLE_SAMPLE_MS;
        const float error = current ? boss_angle_wrap(target - yaw) : 0.f;
        const float offset = uses_palm_windup() && motion.phase == PALM_ATTACK ?
            boss_angle_follow_turn(&spin_correction, error, motion.yaw_rate, current, dt, motion.timer - age) :
            boss_angle_step(&spin_correction, error, spin_rate, current, dt);
        write_float(SPIN_ANGLE, boss_angle_wrap(yaw + offset));
    } else if (autonomous_step && role == HOST) {
        spin_transition = transition;
        spin_direction = read_float(SPIN_DIRECTION) < 0.f ? SPIN_REVERSE : SPIN_FORWARD;
        spin_yaw = boss_angle_wrap(yaw);
    }
}

static void boss_on_sweep_update_pre(float delta, bool starting)
{
    const uint32_t entry = read32(PHASE_ENTRY);
    if (starting) memset(sweep_correction, 0, sizeof sweep_correction);
    if (arena >= 34 && following() && !guest_wipe && entry &&
        (starting ? sweep_phase(motion.phase) && read32(entry) == motion.phase :
         autonomous_step && motion.transition == applied_transition && motion.phase == read32(entry))) {
        const float dt = fminf(.1f, fmaxf(0.f, delta));
        const bool current = frame_time - motion_time <= ANGLE_SAMPLE_MS;
        const float age = (float)(frame_time - motion_time) * .001f;
        for (unsigned i = 0; i < SWEEP_COUNT; ++i) {
            if (!sweep_record(i)) continue;
            const uint32_t row = SWEEP_RECORDS + i * SWEEP_STRIDE;
            if (!read32(row + SWEEP_ACTIVE)) continue;
            const BossSweep *sweep = &motion.sweep[i];
            if (current && (!sweep->state || (starting && sweep->state != SWEEP_OPEN))) {
                write32(row + SWEEP_ACTIVE, 0);
                continue;
            }
            if (starting) continue; /* Keep the native zero-delta opening wedge. */
            if (current && sweep->state == SWEEP_RETIRING) write32(row + SWEEP_CLOSING, 1);
            const float lead = read_float(row + SWEEP_LEAD), rate = read_float(row + SWEEP_RATE);
            const bool tracking = current && sweep->state == SWEEP_OPEN && !read32(row + SWEEP_CLOSING);
            const float target = sweep->lead + sweep->rate * (age + dt * .5f);
            const float error = tracking ? boss_angle_wrap(target - (lead + rate * dt)) : 0.f;
            const float offset = boss_angle_step(&sweep_correction[i], error, rate, tracking, dt);
            /* Move the whole wedge together. A wider host wedge must not expand the local hitbox. */
            write_float(row + SWEEP_SEED, read_float(row + SWEEP_SEED) + offset);
            write_float(row + SWEEP_LEAD, lead + offset);
            write_float(row + SWEEP_TAIL, read_float(row + SWEEP_TAIL) + offset);
        }
    }
}

static bool boss_on_phase_pre(PalBossPhaseCaller caller, unsigned phase, PalBossPhaseFrame *st)
{
    memset(st, 0, sizeof *st);
    st->phase = phase;
    if (guest_projectile_contact && caller == PAL_BOSS_CALLER_CRABLOCK_HIT && phase == crablock_window() + 3) {
        st->crablock_mode = true;
        return true;
    }
    const bool palms = autonomous_step && guest_palm_windup() && palm_launch_ready() &&
                       phase == PALM_ATTACK &&
                       caller == (arena == 33 ? PAL_BOSS_CALLER_PALM1_START : PAL_BOSS_CALLER_PALM3_START);
    /* Phase 10 is already vulnerable: open it only against the host's matching hit window. */
    const bool clap_end = phase == CLAP_END && caller == PAL_BOSS_CALLER_CLAP_END && motion.phase == CLAP_END &&
                          frame_time - motion_time <= MOTION_SAMPLE_MS;
    const bool clap = arena == 33 && clap_playback &&
                      ((phase == CLAP_STRIKE && (caller == PAL_BOSS_CALLER_CLAP_START || caller == PAL_BOSS_CALLER_CLAP_REPEAT)) ||
                       (phase == CLAP_PAUSE && caller == PAL_BOSS_CALLER_CLAP_IMPACT) || clap_end);
    if (autonomous_step && following() && !guest_wipe && !palms && !clap) return false;
    st->palms = palms;
    st->clap = clap;
    st->clap_end = clap_end;
    st->seed = read32(RANDOM_SEED);
    return true;
}

static void boss_on_phase_post(const PalBossPhaseFrame *st, bool accepted)
{
    if (st->crablock_mode) {
        if (accepted && read32(FINALE_PICKUP_ACTIVE)) {
            crablock_contact = true;
            reward_proposal = reward_sample(guest_attempt, applied_transition + 1);
            reward_proposed_at = frame_time;
            reward_publish();
        }
        return;
    }
    if (accepted) maybe_clear_palm_lightning(st->phase);
    if (st->palms && accepted) {
        applied_transition = motion.transition;
        spin_correction = (BossAngleCorrection){0};
        timed_phase = true;
    } else if (role == GUEST && st->clap && st->clap_end && accepted) {
        applied_transition = motion.transition;
    } else if (role == HOST && in_arena() && accepted) {
        ++transition;
        if (st->phase == crablock_window()) finale_exposure = transition;
        if (st->phase + 1 == finale_pickup_phase(arena) && read32(FINALE_PICKUP_ACTIVE)) {
            finale_release = transition;
            reward = reward_sample(local.attempt, transition);
        }
        transition_seed = st->seed;
        motion_next = 0;
    }
}

static bool boss_intercept_palm_windup(void)
{
    /* Hold the side effects, not the native windup animation. */
    return guest_palm_windup() && !palm_launch_ready();
}

static void boss_on_barrage_pre(PalBossBarrageFrame *st)
{
    const uint32_t before = read32(HAIL_LAUNCHED);
    const unsigned sample = motion.spin_and_claps >> 8;
    const bool match = autonomous_step && !guest_wipe && motion.phase == HAIL_PHASE && following_hail();
    /* A thaw can read the last muzzle snapshot just before the landing snapshot arrives. */
    const bool missed_volley = !guest_hail.played && sample >= HAIL_SHOTS;
    const bool launch = match && !missed_volley && sample - 1 > guest_hail.played && frame_time >= guest_hail.next_launch &&
                        frame_time - motion_time <= MOTION_SAMPLE_MS;
    if (launch) {
        write32(HAIL_LAUNCHED, guest_hail.played);
        write32(HAIL_ALTERNATION, !!(motion.spin_and_claps & HAIL_DIRECTION));
        write32(HAIL_VARIANT, (motion.spin_and_claps & HAIL_FLAGS) >> HAIL_VARIANT_SHIFT);
        write_float(PHASE_TIME, 0.f);
    } else if (match && read_float(PHASE_TIME) <= 0.f) {
        write_float(PHASE_TIME, .001f);
    }
    st->launch = launch;
    st->before = before;
}

static void boss_on_barrage_post(const PalBossBarrageFrame *st)
{
    if (st->launch) {
        if (read32(HAIL_LAUNCHED) > guest_hail.played &&
            read32(HAIL_ROWS + guest_hail.played * HAIL_ROW_SIZE)) ++guest_hail.played;
        guest_hail.next_launch = frame_time + HAIL_CATCHUP_MS;
    }
    if (autonomous_step && arena == 34 && role == HOST && read32(HAIL_LAUNCHED) != st->before)
        motion_next = 0;
}

static void boss_on_projectile_pre(PalBossProjectileFrame *st)
{
    const uint32_t local_transition = transition;
    const uint32_t window = following() && !guest_wipe ? applied_transition : 0;
    const bool report_damage = role == GUEST && connected && in_arena() && guest_attempt && local.visit;
    const uint32_t before = read32(HIT_COUNT);
    guest_projectile_contact = window && before == MAX_HITS && current_phase() == crablock_window();
    crablock_contact = false;
    st->local_transition = local_transition;
    st->window = window;
    st->before = before;
    st->report_damage = report_damage;
}

static void boss_on_projectile_post(const PalBossProjectileFrame *st)
{
    guest_projectile_contact = false;
    const unsigned after = read32(HIT_COUNT);
    const bool funnel = after > st->before;
    if (!funnel && !crablock_contact) return;
    if (funnel && role == HOST && in_arena()) {
        confirmed_hit = st->local_transition;
        if (after > MAX_HITS) write32(HIT_COUNT, MAX_HITS);
        motion_next = 0;
    }
    if (funnel) {
        if (!st->report_damage) return;
        /* The native contact already spent this projectile. Only retransmissions deduplicate. */
        write32(HIT_COUNT, st->before);
        if (funnel_total < UINT16_MAX) {
            funnel_window = applied_transition;
            ++funnel_total;
            publish_funnel_hits();
        }
    } else {
        report_hit(st->window, CRABLOCK_HIT);
    }
}

#ifndef CITH_TARGET_PS2
void __real_hle_CITH_DialogueUpdate(void);

void __wrap_hle_CITH_DialogueUpdate(void)
{
    const bool closing = boss_on_dialogue_update_pre();
    __real_hle_CITH_DialogueUpdate();
    boss_on_dialogue_update_post(closing);
}

HLE_EXPORT(CITH_BossInit)
{
    HLE_CALL_ORIGINAL(CITH_BossInit);
    boss_on_init();
}

static PalBossCommsKind classify_comms_caller(unsigned pc)
{
    switch (pc) {
    case CITH_VA_0006D4E3: case CITH_VA_00067043: case CITH_VA_0006A113:
        return PAL_BOSS_COMMS_TUTORIAL;
    case CITH_VA_0006D6D1: case CITH_VA_0006D777: case CITH_VA_00067231:
    case CITH_VA_000672D7: case CITH_VA_0006A301: case CITH_VA_0006A3A7:
        return PAL_BOSS_COMMS_OPENING;
    case CITH_VA_0006CE47: case CITH_VA_000669F7: case CITH_VA_00069A97:
        return PAL_BOSS_COMMS_LOSS;
    case CITH_VA_0006FF71: case CITH_VA_00070017: case CITH_VA_00069511:
    case CITH_VA_000695B7: case CITH_VA_0006C63B: case CITH_VA_0006C6E1:
        return PAL_BOSS_COMMS_VICTORY;
    default:
        return PAL_BOSS_COMMS_NONE;
    }
}

HLE_EXPORT(CITH_BossCommsEnqueue)
{
    const unsigned pc = HLE_MEM32(g_esp);
    const uint32_t text = HLE_ARG(0), mode = HLE_ARG(1), portrait = HLE_ARG(2), audio = HLE_ARG(3);
    HLE_CALL_ORIGINAL(CITH_BossCommsEnqueue);
    boss_on_comms_enqueue(classify_comms_caller(pc), text, mode, portrait, audio, g_eax != 0);
}

HLE_EXPORT(CITH_BossStep)
{
    PalBossStepFrame st;
    boss_on_step_pre(&st);
    HLE_CALL_ORIGINAL(CITH_BossStep);
    boss_on_step_post(&st);
}

HLE_EXPORT(CITH_BossSpinAdvance)
{
    const uint32_t arg = HLE_ARG(0);
    float speed;
    memcpy(&speed, &arg, sizeof speed);
    boss_on_spin_advance_pre(speed);
    HLE_CALL_ORIGINAL(CITH_BossSpinAdvance);
}

HLE_EXPORT(CITH_BossSpinMatrix)
{
    boss_on_spin_matrix_pre();
    HLE_CALL_ORIGINAL(CITH_BossSpinMatrix);
}

HLE_EXPORT(CITH_BossSweepUpdate)
{
    const uint32_t arg = HLE_ARG(0);
    float delta;
    memcpy(&delta, &arg, sizeof delta);
    boss_on_sweep_update_pre(delta, HLE_MEM32(g_esp) == SWEEP_INIT_RETURN);
    HLE_CALL_ORIGINAL(CITH_BossSweepUpdate);
}

static PalBossPhaseCaller classify_phase_caller(unsigned pc)
{
    if (pc == crablock_reaction_return()) return PAL_BOSS_CALLER_CRABLOCK_HIT;
    if (pc == PALM1_START_RETURN) return PAL_BOSS_CALLER_PALM1_START;
    if (pc == PALM3_START_RETURN) return PAL_BOSS_CALLER_PALM3_START;
    if (pc == CLAP_START_RETURN) return PAL_BOSS_CALLER_CLAP_START;
    if (pc == CLAP_IMPACT_RETURN) return PAL_BOSS_CALLER_CLAP_IMPACT;
    if (pc == CLAP_REPEAT_RETURN) return PAL_BOSS_CALLER_CLAP_REPEAT;
    if (pc == CLAP_END_RETURN) return PAL_BOSS_CALLER_CLAP_END;
    return PAL_BOSS_CALLER_OTHER;
}

HLE_EXPORT(CITH_BossPhase)
{
    const unsigned pc = HLE_MEM32(g_esp);
    const unsigned phase = HLE_ARG(0);
    PalBossPhaseFrame st;
    if (!boss_on_phase_pre(classify_phase_caller(pc), phase, &st)) HLE_RETURN(1);
    HLE_CALL_ORIGINAL(CITH_BossPhase);
    boss_on_phase_post(&st, g_eax != 0);
}

HLE_EXPORT(CITH_Boss1PalmWindup)
{
    if (boss_intercept_palm_windup()) HLE_RETURN(0);
    HLE_CALL_ORIGINAL(CITH_Boss1PalmWindup);
}

HLE_EXPORT(CITH_Boss3PalmWindup)
{
    if (boss_intercept_palm_windup()) HLE_RETURN(0);
    HLE_CALL_ORIGINAL(CITH_Boss3PalmWindup);
}

HLE_EXPORT(CITH_Boss2BarrageStep)
{
    PalBossBarrageFrame st;
    boss_on_barrage_pre(&st);
    HLE_CALL_ORIGINAL(CITH_Boss2BarrageStep);
    boss_on_barrage_post(&st);
}

HLE_EXPORT(CITH_BossProjectileContact)
{
    PalBossProjectileFrame st;
    boss_on_projectile_pre(&st);
    HLE_CALL_ORIGINAL(CITH_BossProjectileContact);
    boss_on_projectile_post(&st);
}
#else
void pal_boss_on_init(void) { boss_on_init(); }
void pal_boss_on_comms_enqueue(PalBossCommsKind kind, uint32_t text, uint32_t mode,
                               uint32_t portrait, uint32_t audio, bool accepted)
{
    boss_on_comms_enqueue(kind, text, mode, portrait, audio, accepted);
}
bool pal_boss_on_dialogue_update_pre(void) { return boss_on_dialogue_update_pre(); }
void pal_boss_on_dialogue_update_post(bool closing) { boss_on_dialogue_update_post(closing); }
void pal_boss_on_step_pre(PalBossStepFrame *st) { boss_on_step_pre(st); }
void pal_boss_on_step_post(const PalBossStepFrame *st) { boss_on_step_post(st); }
void pal_boss_on_spin_advance_pre(float speed) { boss_on_spin_advance_pre(speed); }
void pal_boss_on_spin_matrix_pre(void) { boss_on_spin_matrix_pre(); }
void pal_boss_on_sweep_update_pre(float delta, bool starting) { boss_on_sweep_update_pre(delta, starting); }
bool pal_boss_on_phase_pre(PalBossPhaseCaller caller, unsigned phase, PalBossPhaseFrame *st)
{
    return boss_on_phase_pre(caller, phase, st);
}
void pal_boss_on_phase_post(const PalBossPhaseFrame *st, bool accepted) { boss_on_phase_post(st, accepted); }
bool pal_boss_intercept_palm_windup(void) { return boss_intercept_palm_windup(); }
void pal_boss_on_barrage_pre(PalBossBarrageFrame *st) { boss_on_barrage_pre(st); }
void pal_boss_on_barrage_post(const PalBossBarrageFrame *st) { boss_on_barrage_post(st); }
void pal_boss_on_projectile_pre(PalBossProjectileFrame *st) { boss_on_projectile_pre(st); }
void pal_boss_on_projectile_post(const PalBossProjectileFrame *st) { boss_on_projectile_post(st); }
#endif
