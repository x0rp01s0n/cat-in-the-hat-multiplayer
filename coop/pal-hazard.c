#ifndef CITH_TARGET_PS2
#include "cith_va_map.h"
#endif
#include "pal-hazard.h"
#include "pal-env.h"
#include "pal-platform-trace.h"
#ifndef CITH_TARGET_PS2
#include "hle.h"
#include "recomp_types_simd.h"
#else
extern uint8_t *pal_ps2_rdram(void);
#endif

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
#ifndef CITH_TARGET_PS2
    INTERACTIVE_CTOR = CITH_VA_0007C4FC, INTERACTIVE_UPDATE = CITH_VA_000B3E00,
    EMITTER_CTOR = CITH_VA_0007C574, EMITTER_UPDATE = CITH_VA_000AF288,
    GENERATOR_CTOR = CITH_VA_0007C592, GENERATOR_UPDATE = CITH_VA_000B1C02, GENERATOR_SEEK_RETURN = CITH_VA_000B1307,
    PERIOD_RETURN = CITH_VA_0003AF4B, INTERACTIVE_SEEK_RETURN = CITH_VA_000B3ADC, EMITTER_SEEK_RETURN = CITH_VA_000AEF82,
    ON_DURATION_RETURN = CITH_VA_0003AB51, START_RETURN = CITH_VA_0003AB64, STOP_RETURN = CITH_VA_0003AB85,
    GRATE_SMOKE_RETURN = CITH_VA_00029D3F, GRATE_FLAME_RETURN = CITH_VA_0002A1B6, GRATE_WARNING_RETURN = CITH_VA_00029EC1,
    EMITTER_EFFECT_RETURN = CITH_VA_000AF2C4,
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, PLACEMENTS = CITH_VA_002C4064,
#endif
    TYPE = 0x50, SUBTYPE = 0x52, ID = 0x54, FLAGS = 0x5C, CLIP = 0x108,
    PARENT = 0x190, TIMELINE = 0x1D0, TIMER = 0x1D4, STEPS = 0x1D8, SENSOR = 0x1DC,
    ON_DURATION = 0x218, ON_AGE = 0x21C, EMITTING = 0x220, EMITTER_PATH = 0x224,
    GRATE_FLAME = 0x228, GRATE_CHILDREN = 0x22C,
    INTERACTIVE = 11, INTERACTIVE_SHUTTER = 4, SPECIAL_SOUND = 14, SPECIAL_UPDATE = 31,
    EMITTER = 17, EMITTER_SPRAYER = 0, EMITTER_OVEN = 1, EMITTER_SPARK = 2, EMITTER_TUBA = 3,
    EMITTER_FLOOR_FLAME = 4, EMITTER_CLIP_ONLY = 6,
    EMITTER_WARMUP = 13, EMITTER_SWEEP = 15, EMITTER_STEAM_JET = 16, EMITTER_FIRE_GRATE = 17,
    EMITTER_SMALL_STEAM_JET = 19,
    GENERATOR = 18, GENERATOR_SNOWMAN = 22, GENERATOR_BATH_CLIPS = 23,
    GENERATOR_BATH_RELEASE = 25, GENERATOR_GEAR = 28, GENERATOR_ENGINE = 31,
    GENERATOR_SWITCH = 0x1E0, NO_SWITCH = 0xFFFF,
    KIND_FIELD = 0xC, RECORD_SIZE = 0xE, START_DELAY = 0x28, RECORD_HEADER = 0x2C,
    TIMELINE_TAG = 2, STEP_SIZE = 0x20, CONTACT_ACTIVE = 1,
    PLAY_CLIP = 0, SPAWN_CHILD = 1, START_EMITTING = 2, STOP_EMITTING = 3,
    ROOMS = 8, PLACEMENTS_PER_ROOM = 0x200,
};

typedef struct {
    uint32_t actor, steps, offset, visit;
    double period, phase;
    float trace_after, delay;
    unsigned emitting_step;
} Hazard;

static Hazard hazards[ROOMS][PLACEMENTS_PER_ROOM];
static uint32_t tracked_level;
static bool trace;

#ifndef CITH_TARGET_PS2
void __real_sub_000B2DD0(void);
void __real_sub_000AE480(void);
void __real_sub_000B0DE0(void);
void __real_sub_0003A740(void);
void CITH_SUB_0003B030(void);
void CITH_SUB_0003AC80(void);
void CITH_SUB_0003AEC0(void);
void CITH_SUB_000AF680(void);
void CITH_SUB_000AF800(void);
void CITH_SUB_00029490(void);
void CITH_SUB_000294F0(void);
void CITH_SUB_000295B0(void);
void CITH_SUB_00029E00(void);
#define PAL_HAZ_API static
#else
#define PAL_HAZ_API
#endif

static void *guest_ptr(uint32_t address)
{
#ifndef CITH_TARGET_PS2
    return HLE_PTR(address);
#else
    return pal_ps2_rdram() + (address & 0x01FFFFFFu);
#endif
}

static uint16_t read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, guest_ptr(address), sizeof value);
    return value;
}

static uint32_t read32(uint32_t address)
{
    uint32_t value;
    memcpy(&value, guest_ptr(address), sizeof value);
    return value;
}

static float read_float(uint32_t address)
{
    float value;
    memcpy(&value, guest_ptr(address), sizeof value);
    return value;
}

static void write16(uint32_t address, uint16_t value)
{
    memcpy(guest_ptr(address), &value, sizeof value);
}

static void write_float(uint32_t address, float value)
{
    memcpy(guest_ptr(address), &value, sizeof value);
}

static uint32_t stock_level(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(LEVEL);
#else
    return pal_hazard_stock_level();
#endif
}

static uint32_t stock_room(void)
{
#ifndef CITH_TARGET_PS2
    return HLE_MEM32(ROOM);
#else
    return pal_hazard_stock_room();
#endif
}

#ifndef CITH_TARGET_PS2
static double stock_call(void (*fn)(void), uint32_t ret, uint32_t actor, uint32_t second,
                         const void *third)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= third ? 16 : 12;
    HLE_MEM32(g_esp) = ret;
    HLE_ARG(0) = actor;
    HLE_ARG(1) = second;
    if (third) memcpy(HLE_PTR(g_esp + 12), third, sizeof(uint32_t));
    fn();
    const double result = g_fp_stack[g_fp_top];
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    return result;
}
#endif

static double stock_period(uint32_t actor, uint32_t timeline)
{
#ifndef CITH_TARGET_PS2
    return stock_call(CITH_SUB_0003B030, PERIOD_RETURN, actor, timeline, NULL);
#else
    return pal_hazard_stock_period(actor, timeline);
#endif
}

static void stock_seek(uint32_t actor, uint32_t timeline, float offset, unsigned kind)
{
#ifndef CITH_TARGET_PS2
    const uint32_t ret = kind == EMITTER ? EMITTER_SEEK_RETURN :
                         kind == GENERATOR ? GENERATOR_SEEK_RETURN : INTERACTIVE_SEEK_RETURN;
    stock_call(CITH_SUB_0003AEC0, ret, actor, timeline, &offset);
#else
    pal_hazard_stock_seek(actor, timeline, offset, kind);
#endif
}

static float stock_on_duration(uint32_t actor, uint32_t timeline, uint32_t row)
{
#ifndef CITH_TARGET_PS2
    return (float)stock_call(CITH_SUB_0003AC80, ON_DURATION_RETURN, actor, timeline, &row);
#else
    return pal_hazard_stock_on_duration(actor, timeline, row);
#endif
}

static void stock_emit_start(uint32_t actor, uint32_t row, float full)
{
#ifndef CITH_TARGET_PS2
    stock_call(CITH_SUB_000AF680, START_RETURN, actor, row, &full);
#else
    pal_hazard_stock_emit_start(actor, row, full);
#endif
}

static void stock_emit_stop(uint32_t actor)
{
#ifndef CITH_TARGET_PS2
    stock_call(CITH_SUB_000AF800, STOP_RETURN, actor, 0, NULL);
#else
    pal_hazard_stock_emit_stop(actor);
#endif
}

static void stock_grate_clear(uint32_t actor)
{
#ifndef CITH_TARGET_PS2
    stock_call(CITH_SUB_00029490, GRATE_SMOKE_RETURN, actor, 0, NULL);
    stock_call(CITH_SUB_000294F0, GRATE_FLAME_RETURN, actor, 0, NULL);
    stock_call(CITH_SUB_000295B0, GRATE_WARNING_RETURN, actor, 0, NULL);
#else
    pal_hazard_stock_grate_clear(actor);
#endif
}

static void stock_grate_step(uint32_t actor, float dt)
{
#ifndef CITH_TARGET_PS2
    uint32_t bits;
    memcpy(&bits, &dt, sizeof bits);
    stock_call(CITH_SUB_00029E00, EMITTER_EFFECT_RETURN, actor, bits, NULL);
#else
    pal_hazard_stock_grate_step(actor, dt);
#endif
}

static Hazard *hazard_slot(unsigned id)
{
    return (id & 15u) < ROOMS && (id >> 4) > 0 && (id >> 4) < PLACEMENTS_PER_ROOM
        ? &hazards[id & 15u][id >> 4] : NULL;
}

static Hazard *emitter_for(uint32_t actor, unsigned room)
{
    if (room >= ROOMS) return NULL;
    for (unsigned i = 1; i < PLACEMENTS_PER_ROOM; ++i) {
        Hazard *entry = &hazards[room][i];
        if (entry->actor == actor && entry->emitting_step) return entry;
    }
    return NULL;
}

static unsigned authored_rows(uint32_t actor, uint32_t record, uint32_t steps)
{
    if (read32(actor + SENSOR) || read32(actor + PARENT) ||
        steps < record || steps - record < RECORD_HEADER + 4)
        return 0;

    const unsigned offset = steps - record, size = read16(record + RECORD_SIZE);
    const unsigned count = read16(actor + TIMELINE + 2), bytes = count * STEP_SIZE;
    const float start = read_float(record + START_DELAY);
    if (!isfinite(start) || count < 2 || offset > size || bytes > size - offset ||
        read16(steps - 4) != TIMELINE_TAG || read16(steps - 2) != bytes + 4)
        return 0;
    return count;
}

static bool timed_clip(uint32_t step)
{
    const unsigned flags = read16(step + 6), mode = read16(step + 4);
    const float duration = read_float(step + 8);
    return read16(step) == PLAY_CLIP && mode <= 1 && !(flags & ~3u) && duration > 0 && isfinite(duration);
}

static bool passive_timeline(unsigned subtype, uint32_t steps, unsigned count)
{
    if (subtype == SPECIAL_UPDATE) return false;
    if (subtype == SPECIAL_SOUND) {
        /* Stock updates the looping sound from the current clip's bit 1 after the timer. */
        if (count != 5) return false;
        for (unsigned i = 0; i < count; ++i) {
            const uint32_t step = steps + i * STEP_SIZE;
            if (read16(step + 2) != i || read16(step + 4) != (i != 0) ||
                read16(step + 6) != (i == 3 ? 3 : 1)) return false;
        }
    }

    bool contact = false;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t step = steps + i * STEP_SIZE;
        /* Opcode 0 plays an authored clip; the mask still excludes conditional branches. */
        if (!timed_clip(step)) return false;
        contact |= (read16(step + 6) & CONTACT_ACTIVE) != 0;
    }
    /* A moving collision shape can stay enabled across the whole loop. */
    return contact;
}

static bool uses_steam_jet_layout(unsigned subtype)
{
    return subtype == EMITTER_STEAM_JET || subtype == EMITTER_SMALL_STEAM_JET;
}

static bool uses_emitter_sim_clock(unsigned subtype)
{
    return uses_steam_jet_layout(subtype) || subtype == EMITTER_OVEN || subtype == EMITTER_FLOOR_FLAME ||
           subtype == EMITTER_SPARK || subtype == EMITTER_FIRE_GRATE;
}

static bool emitter_allows_random_delay(unsigned subtype)
{
    return uses_steam_jet_layout(subtype) || subtype == EMITTER_FIRE_GRATE;
}

static unsigned emitter_timeline(uint32_t actor, unsigned subtype, uint32_t steps, unsigned count)
{
    if ((!uses_emitter_sim_clock(subtype) && subtype != EMITTER_SPRAYER && subtype != EMITTER_TUBA &&
         subtype != EMITTER_CLIP_ONLY && subtype != EMITTER_WARMUP &&
         subtype != EMITTER_SWEEP) ||
        read32(actor + EMITTER_PATH) || count < 4) return 0;

    unsigned start = 0, stop = 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t step = steps + i * STEP_SIZE;
        const unsigned op = read16(step);
        if (op == START_EMITTING && !start) start = i + 1;
        else if (op == STOP_EMITTING && !stop) stop = i + 1;
        else if (!timed_clip(step) ||
                 (subtype == EMITTER_FIRE_GRATE && (read16(step + 2) || read16(step + 4) || read16(step + 6)))) return 0;
    }
    if (!start || stop != start + 2) return 0;
    if (subtype == EMITTER_FIRE_GRATE) return start == 2 && count <= 5 ? start : 0;
    if (subtype == EMITTER_FLOOR_FLAME || subtype == EMITTER_SPARK) {
        /* Idle and active windows use the same clip, with sparks timed by its duration. */
        const unsigned mode = subtype == EMITTER_SPARK ? 1 : 0;
        const unsigned flags = subtype == EMITTER_SPARK ? 3 : 0;
        const uint32_t active = steps + 2 * STEP_SIZE;
        return start == 2 && count == 4 && !read16(steps + 2) && read16(steps + 4) == mode &&
               read16(steps + 6) == flags && !read16(active + 2) && read16(active + 4) == mode &&
               read16(active + 6) == flags ? start : 0;
    }
    if (uses_emitter_sim_clock(subtype)) {
        /* Fixed steam jets have one extra windup clip and loop their idle clip. */
        const bool steam = uses_steam_jet_layout(subtype);
        if (start != (steam ? 4u : 3u) || count != start + 3) return 0;
        for (unsigned row = 0, clip = 0; row < count; ++row) {
            if (row == start - 1 || row == stop - 1) continue;
            const uint32_t step = steps + row * STEP_SIZE;
            if (read16(step + 2) != clip || read16(step + 4) != (unsigned)(row != 0 || !steam) ||
                read16(step + 6)) return 0;
            ++clip;
        }
        return start;
    }
    /* Fixed pumps wind up, emit during one clip, then play a closing clip. */
    if (subtype == EMITTER_SPRAYER) return start == 3 && count == 6 ? start : 0;
    /* A tuba can start its authored loop two windup clips in. */
    if (subtype == EMITTER_TUBA) return count == 8 && (start == 3 || start == 5) ? start : 0;
    if (subtype == EMITTER_CLIP_ONLY) return start;

    /* Only these window layouts can be reconstructed by seeding the native active clock. */
    const unsigned prep = subtype == EMITTER_WARMUP ? 1 : 2;
    if (start != prep + 1 || count != prep + 3 || read16(steps + 4) ||
        (prep == 2 && read16(steps + STEP_SIZE + 4) != 1) ||
        read16(steps + start * STEP_SIZE + 4) != (subtype == EMITTER_SWEEP ? 1u : 0u)) return 0;
    return start;
}

static bool generator_timeline(uint32_t actor, unsigned subtype, uint32_t steps, unsigned count)
{
    if (read16(actor + GENERATOR_SWITCH) != NO_SWITCH) return false;
    unsigned rows, release;
    switch (subtype) {
    case GENERATOR_SNOWMAN: rows = 7; release = 4; break;
    case GENERATOR_BATH_CLIPS: rows = 3; release = 3; break;
    case GENERATOR_BATH_RELEASE:
    case GENERATOR_GEAR: rows = 2; release = 1; break;
    case GENERATOR_ENGINE: rows = 5; release = 3; break;
    default: return false;
    }
    if (count != rows) return false;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t step = steps + i * STEP_SIZE;
        if (i == release ? read16(step) != SPAWN_CHILD : !timed_clip(step)) return false;
    }
    return true;
}

PAL_HAZ_API void pal_hazard_on_create(unsigned kind, uint32_t actor, bool authored,
                                      uint32_t record, uint32_t first, unsigned placement_id)
{
    const char *trace_option = PAL_ENV(HAZARD_TRACE);
    trace = trace_option && !strcmp(trace_option, "1");
    const char *directory = getenv("CITH_SESSION_DIR");
    const bool enabled = trace || (directory && *directory);
    const uint32_t level = enabled ? stock_level() : 0;
    if (tracked_level != level) {
        memset(hazards, 0, sizeof hazards);
        tracked_level = level;
    }
    if (!enabled || !actor || read16(actor + TYPE) != kind) return;
    if (authored && (level < 3 || level > 46)) authored = false;
    if (!authored) {
        record = 0;
        first = 0;
        placement_id = 0;
    }
    if (kind == EMITTER) {
        /* AE480 receives the authored ID but never stores it in the emitter actor. */
        Hazard *old = emitter_for(actor, authored ? placement_id & 15u : stock_room());
        if (old) *old = (Hazard){0};
    }
    Hazard *entry = hazard_slot(kind == EMITTER ? placement_id : read16(actor + ID));
    if (!entry) return;

    if (authored || entry->actor == actor) *entry = (Hazard){0};
    if (!first || record < first || (read16(record + KIND_FIELD) & 0xFF) != kind) return;
    if (kind == EMITTER && read32(actor + EMITTER_PATH) &&
        !read32(actor + SENSOR) && !read32(actor + PARENT)) {
        pal_platform_register_emitter_spline(actor, (uint16_t)placement_id);
        return;
    }
    const uint32_t steps = read32(actor + STEPS);
    const unsigned count = authored_rows(actor, record, steps), subtype = read16(actor + SUBTYPE);
    if (!count) return;
    const float delay = read_float(record + START_DELAY);
    if (delay < 0 && kind != INTERACTIVE && !(kind == EMITTER && emitter_allows_random_delay(subtype)) &&
        !(kind == GENERATOR && subtype == GENERATOR_ENGINE)) return;
    const unsigned emitting_step = kind == EMITTER ? emitter_timeline(actor, subtype, steps, count) : 0;
    if (kind == EMITTER ? !emitting_step :
        kind == GENERATOR ? !generator_timeline(actor, subtype, steps, count) :
        !passive_timeline(subtype, steps, count)) return;
    const double period = stock_period(actor, actor + TIMELINE);
    /* A generator's random start range can span more than one normal loop. */
    if (isfinite(period) && period > 0 && (kind == INTERACTIVE || fabsf(delay) <= period ||
                                         (kind == GENERATOR && delay < 0)))
        *entry = (Hazard){.actor = actor, .steps = steps, .offset = record - first, .period = period,
                          .delay = delay, .emitting_step = emitting_step};
}

static double wrap_phase(double phase, double period)
{
    const double remainder = fmod(phase, period);
    return remainder < 0 ? remainder + period : remainder;
}

static double random_start_delay(const Hazard *entry, uint32_t visit)
{
    /* A negative authored offset draws once from [0, -delay]. Share that draw without touching stock RNG. */
    uint32_t random = visit * 97u + tracked_level * 31u + entry->offset;
    /* Two steps avoid nearly identical offsets for adjacent authored records. */
    for (unsigned i = 0; i < 2; ++i) random = random * 214013u + 2531011u;
    return -entry->delay * ((random >> 16) & 0x7fffu) / 32767.;
}

static void align_interactive(Hazard *entry, uint32_t visit, double phase)
{
    const double delay = entry->delay < 0 ? random_start_delay(entry, visit) : entry->delay;
    const float offset = (float)wrap_phase(delay - phase, entry->period);
    stock_seek(entry->actor, entry->actor + TIMELINE, offset, INTERACTIVE);
    entry->phase = phase;
}

static void align_generator(Hazard *entry, uint32_t visit, double phase)
{
    /* Seek the clip clock only; stock skips past launch opcodes during the seek. */
    const double delay = entry->delay < 0 ? random_start_delay(entry, visit) : entry->delay;
    const float offset = (float)wrap_phase(delay - phase, entry->period);
    stock_seek(entry->actor, entry->actor + TIMELINE, offset, GENERATOR);
    entry->phase = phase;
}

static float emitter_on_duration(uint32_t actor, uint32_t timeline, unsigned step, uint32_t row)
{
    /* Stock asks for future clips from the onset row, not from the current clip. */
    write16(timeline, step - 1);
    const float duration = stock_on_duration(actor, timeline, row);
    write16(timeline, step);
    return duration;
}

static bool clear_grate_effects(uint32_t actor)
{
    const uint32_t children = read32(actor + GRATE_CHILDREN);
    if (!read32(actor + GRATE_FLAME) || !children || !read32(children) ||
        !read32(children + 4) || !read32(children + 8)) return false;
    stock_grate_clear(actor);
    return true;
}

static void grate_effect_step(uint32_t actor, float dt)
{
    if (dt <= 0) return;
    stock_grate_step(actor, dt);
}

static void restore_grate_effects(uint32_t actor, float age)
{
    /* Stock fire starts after the warning and grows its contact shape over two seconds. */
    const float warning_seconds = 1.3f, ramp_seconds = 2.f;
    const float warning = fminf(warning_seconds, age);
    float fire = age - warning;
    grate_effect_step(actor, warning);
    if (fire >= ramp_seconds) {
        /* Seed the peak radius before updating the steady or retracting flame. */
        const float peak_sample = ramp_seconds - .01f;
        grate_effect_step(actor, peak_sample);
        fire -= peak_sample;
    }
    grate_effect_step(actor, fire);
}

static void align_emitter(Hazard *entry, uint32_t visit, double phase, bool seek)
{
    const uint32_t actor = entry->actor, timeline = actor + TIMELINE;
    const unsigned subtype = read16(actor + SUBTYPE);
    const bool seek_grate = seek && subtype == EMITTER_FIRE_GRATE;
    bool have_grate_effects = false;
    if (seek_grate) {
        if (read32(actor + EMITTING)) stock_emit_stop(actor);
        have_grate_effects = clear_grate_effects(actor);
    }
    if (seek) {
        /* Stock seek skips past start events and measures offset backwards from the end of the cycle. */
        const double delay = entry->delay < 0 ? random_start_delay(entry, visit) : entry->delay;
        const float offset = (float)wrap_phase(delay - phase, entry->period);
        stock_seek(actor, timeline, offset, EMITTER);
        entry->phase = phase;
    }
    const bool active = read32(actor + EMITTING) != 0;
    if (subtype == EMITTER_FIRE_GRATE && !have_grate_effects) return;
    const float left = read_float(actor + TIMER);
    if (read16(timeline) == entry->emitting_step && left > 0 && isfinite(left)) {
        const uint32_t row = entry->steps + (entry->emitting_step - 1) * STEP_SIZE;
        const bool floor_flame = subtype == EMITTER_FLOOR_FLAME;
        const bool warmup = subtype == EMITTER_WARMUP || floor_flame;
        const bool uses_active_age = warmup || subtype == EMITTER_SWEEP;
        const float full = uses_active_age || seek_grate
            ? emitter_on_duration(actor, timeline, entry->emitting_step, row) : left;
        if (!(full > 0) || !isfinite(full)) return;
        const float age = fmaxf(0, full - left);
        /* Seeking back into the warning must also clear the already-lit flame FX. */
        const bool restart = active && floor_flame && seek && age <= 1.f && read_float(actor + ON_AGE) > 1.f;
        if (restart) stock_emit_stop(actor);
        if (!active || restart) stock_emit_start(actor, row, full);
        if (seek_grate) restore_grate_effects(actor, age);
        if (uses_active_age) {
            /* The native start initializes current FX once; do not fast-forward or replay them. */
            write_float(actor + ON_AGE, warmup ? fminf(1, age) : age);
            if (subtype == EMITTER_SWEEP) write_float(actor + ON_DURATION, full);
        }
    } else if (active) {
        stock_emit_stop(actor);
    }
}

PAL_HAZ_API bool pal_hazard_step_pre(unsigned kind, uint32_t actor, uint32_t timeline,
                                     float dt, uint32_t skip_events,
                                     PalHazardStepState *st, float *applied_out)
{
    *st = (PalHazardStepState){0};
    if (applied_out) *applied_out = dt;
    if (stock_level() != tracked_level) return false;
    const unsigned room = stock_room();
    Hazard *entry = NULL;
    if (actor && read16(actor + TYPE) == kind) {
        if (kind == EMITTER) entry = emitter_for(actor, room);
        else if ((read16(actor + ID) & 15u) == room) entry = hazard_slot(read16(actor + ID));
    }
    if (!entry || entry->actor != actor ||
        entry->steps != read32(actor + STEPS) || read32(actor + SENSOR) ||
        (kind == EMITTER && (!entry->emitting_step || read32(actor + EMITTER_PATH))) ||
        (kind == GENERATOR && read16(actor + GENERATOR_SWITCH) != NO_SWITCH) ||
        timeline != actor + TIMELINE || skip_events)
        return false;

    if (!(dt > 0) || !isfinite(dt)) return false;

    float applied = dt;
    uint32_t visit = 0;
    double elapsed = 0, target = 0;
    const bool sim_emitter = kind == EMITTER && uses_emitter_sim_clock(read16(actor + SUBTYPE));
    /* Verified emitter layouts share the host simulation phase under load and pause. */
    const bool synchronized = kind == EMITTER && !sim_emitter ? pal_platform_phase_clock(tracked_level, &visit, &elapsed)
                                                              : pal_platform_sim_clock(tracked_level, &visit, &elapsed);
    if (synchronized && isfinite(elapsed)) {
        target = fmod(fmax(0., elapsed), entry->period);
        const bool new_visit = visit != entry->visit;
        const bool random_start = new_visit && kind == INTERACTIVE && entry->delay < 0;
        /* Blocker shutters (11/04) must never slow down to catch up; snap their phase instead. */
        const bool snap_shutter = kind == INTERACTIVE && read16(actor + SUBTYPE) == INTERACTIVE_SHUTTER;
        double error = remainder(target - entry->phase - dt, entry->period);
        const double limit = dt * .75;
        const bool initial_seek = new_visit && !random_start && (entry->delay < 0 || fabs(error) > 2 * dt);
        if (random_start || (snap_shutter && (initial_seek || (!new_visit && fabs(error) > fmax(.25, 2 * dt))))) {
            align_interactive(entry, visit, fmod(fmax(0., elapsed - dt), entry->period));
            error = remainder(target - entry->phase - dt, entry->period);
        } else if (kind == GENERATOR && (initial_seek ||
                   (!new_visit && fabs(error) > fmax(.75, 2 * dt)))) {
            align_generator(entry, visit, fmod(fmax(0., elapsed - dt), entry->period));
            error = remainder(target - entry->phase - dt, entry->period);
        } else if (kind == EMITTER && (new_visit || (sim_emitter && fabs(error) > fmax(.75, 2 * dt)))) {
            /* After a stall, restore only the current on/off window without replaying missed bursts. */
            align_emitter(entry, visit, fmod(fmax(0., elapsed - dt), entry->period), initial_seek || !new_visit);
            error = remainder(target - entry->phase - dt, entry->period);
        }
        const double correction = snap_shutter ? 0.
            : (initial_seek && kind == INTERACTIVE) ? (error < 0 ? error + entry->period : error)
            : fmax(-limit, fmin(limit, error * -expm1(-10. * dt)));
        applied = (float)(dt + correction);
        entry->visit = visit;
    }
    *st = (PalHazardStepState){
        .actor = actor, .visit = visit, .kind = kind, .room = room,
        .dt = dt, .applied = applied, .elapsed = elapsed, .target = target,
        .synchronized = synchronized, .active = true
    };
    if (applied_out) *applied_out = applied;
    return true;
}

PAL_HAZ_API void pal_hazard_step_post(const PalHazardStepState *st)
{
    if (!st || !st->active) return;
    Hazard *entry = st->kind == EMITTER
        ? emitter_for(st->actor, st->room)
        : ((read16(st->actor + ID) & 15u) == st->room ? hazard_slot(read16(st->actor + ID)) : NULL);
    if (!entry || entry->actor != st->actor) return;
    entry->phase = fmod(entry->phase + st->applied, entry->period);
    if (trace && (entry->trace_after -= st->dt) <= 0) {
        entry->trace_after = .25f;
        fprintf(stderr, "coop %s: level=%u room=%u placement=0x%x subtype=%u visit=%u "
                "phase=%.4f target=%.4f step=%u timer=%.4f clip=%u %s=%u elapsed=%.4f period=%.4f\n",
                st->kind == EMITTER ? "emitter" : st->kind == GENERATOR ? "generator" : "hazard",
                tracked_level, st->room, entry->offset,
                read16(st->actor + SUBTYPE), st->synchronized ? st->visit : 0, entry->phase, st->target,
                read16(st->actor + TIMELINE), read_float(st->actor + TIMER), read16(st->actor + CLIP),
                st->kind == EMITTER ? "active" : "contact", st->kind == EMITTER ? read32(st->actor + EMITTING) != 0
                                                                                 : !(read32(st->actor + FLAGS) & CONTACT_ACTIVE),
                st->elapsed, entry->period);
    }
}

#ifndef CITH_TARGET_PS2
static void track_actor(unsigned kind, uint32_t caller, void (*ctor)(void))
{
    const uint32_t level = HLE_MEM32(LEVEL);
    const bool authored = level >= 3 && level <= 46 && HLE_MEM32(g_esp) == caller;
    const uint32_t record = authored ? HLE_ARG(1) : 0;
    const uint32_t first = authored ? HLE_MEM32(PLACEMENTS) : 0;
    const unsigned placement_id = authored && kind == EMITTER ? (uint16_t)HLE_ARG(2) : 0;
    ctor();
    pal_hazard_on_create(kind, g_eax, authored, record, first, placement_id);
}

void __wrap_sub_000B2DD0(void)
{
    track_actor(INTERACTIVE, INTERACTIVE_CTOR, __real_sub_000B2DD0);
}

void __wrap_sub_000AE480(void)
{
    track_actor(EMITTER, EMITTER_CTOR, __real_sub_000AE480);
}

void __wrap_sub_000B0DE0(void)
{
    track_actor(GENERATOR, GENERATOR_CTOR, __real_sub_000B0DE0);
}

void __wrap_sub_0003A740(void)
{
    const uint32_t stack = g_esp;
    const uint32_t caller = HLE_MEM32(stack);
    if (caller != INTERACTIVE_UPDATE && caller != EMITTER_UPDATE && caller != GENERATOR_UPDATE) {
        __real_sub_0003A740();
        return;
    }
    const unsigned kind = caller == EMITTER_UPDATE ? EMITTER : caller == GENERATOR_UPDATE ? GENERATOR : INTERACTIVE;
    const uint32_t dt_slot = stack + 12;
    const uint32_t original_dt = HLE_MEM32(dt_slot);
    PalHazardStepState st = {0};
    float applied = read_float(dt_slot);
    const bool hook = pal_hazard_step_pre(kind, HLE_ARG(0), HLE_ARG(1), applied, HLE_ARG(3), &st, &applied);
    if (hook && st.synchronized && isfinite(st.elapsed))
        write_float(dt_slot, applied);
    __real_sub_0003A740();
    if (hook) {
        HLE_MEM32(dt_slot) = original_dt;
        pal_hazard_step_post(&st);
    }
}
#endif
