#include "cith_va_map.h"
#include "pal-goo-stock.h"
#include "pal-enemy-pose.h"
#include "pal-env.h"
#include "pal-enemy-trace.h"
#include "hle.h"
#include "recomp_types_simd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DEPOSIT_RETURN = CITH_VA_000DE991, OUTPUT_RETURN = CITH_VA_000B42E9, PICKUP_RETURN = CITH_VA_000C5966,
    CLEAR_FLOAT_RETURN = CITH_VA_000C5A6B, CLEAR_CARRY_RETURN = CITH_VA_000C59FC,
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, INTERACTIVE_LIST = CITH_VA_0029DEA0,
    PLAY_MODE = CITH_VA_00262BD8, TITLE_ATTRACT_DEMO = 3, EXIT_STATE = CITH_VA_002A0070,
    RELOAD_PENDING = CITH_VA_00262F80, EXIT_PROCESSING = CITH_VA_00262F84, DEATH_PENDING = CITH_VA_00262EE0,
    PROXY_COUNT = CITH_VA_002757BC, PROXY_BASE = CITH_VA_002757D0, PROXY_STRIDE = 0x1F4,
    LAUNCH_BASE = CITH_VA_00292980, LAUNCH_STRIDE = 0x264, LAUNCH_COUNT = 6,
    OUTPUT_BASE = CITH_VA_00293800, OUTPUT_STRIDE = 0x230, OUTPUT_COUNT = 12,
    KIND = 0x50, SUBTYPE = 0x52, AUTHORED_ID = 0x54, NEXT = 0xFC,
    MACHINE_STATE = 0x1E8, MACHINE_INPUT = 0x11C, MACHINE_TIMER = 0x120,
    MACHINE_OUTPUT = 0x108, MACHINE_OUTPUT_SPEED = 0x100,
    LAUNCH_PROXY = 0x1D4, LAUNCH_PAYLOAD = 0x1E8,
    OUTPUT_LIFETIME = 0x1D4, OUTPUT_SOURCE = 0x1EC,
    CARRY = CITH_VA_00296DE0, CARRY_LIFETIME = CITH_VA_00296FB4, CARRY_SOURCE = CITH_VA_00296FCC,
    THROW_SELECTOR = CITH_VA_00295FF0,
    INTERACTIVE_KIND = 11, GOO_MACHINE = 31,
};

void __real_sub_000B4730(void);
void __real_sub_000C51A0(void);
void __real_sub_000EE9B0(void);
void CITH_SUB_000C3DB0(void);

static unsigned session_seat(void)
{
    const char *dir = getenv("CITH_SESSION_DIR"), *seat = getenv("CITH_SESSION_SLOT");
    if (!dir || !*dir || !seat || (strcmp(seat, "1") && strcmp(seat, "2"))) return 0;
    return (unsigned)(seat[0] - '0');
}

static bool trace_enabled(void)
{
    const char *enabled = PAL_ENV(GOO_TRACE);
    return enabled && strcmp(enabled, "1") == 0;
}

static bool gameplay(void)
{
    const unsigned level = HLE_MEM32(LEVEL);
    return level >= 3 && level <= 46 && HLE_MEM32(ROOM) < 8 &&
           HLE_MEM32(PLAY_MODE) != TITLE_ATTRACT_DEMO && !HLE_MEM32(EXIT_STATE) &&
           !HLE_MEM32(RELOAD_PENDING) && !HLE_MEM32(EXIT_PROCESSING) && !HLE_MEM32(DEATH_PENDING);
}

static unsigned read16(uint32_t address)
{
    uint16_t value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static float read_float(uint32_t address)
{
    float value;
    memcpy(&value, HLE_PTR(address), sizeof value);
    return value;
}

static bool goo_machine(uint32_t actor)
{
    return actor && read16(actor + KIND) == INTERACTIVE_KIND && read16(actor + SUBTYPE) == GOO_MACHINE;
}

static uint32_t find_machine(uint16_t id, uint32_t state)
{
    if (!gameplay() || (!id && !state)) return 0;
    const unsigned room = HLE_MEM32(ROOM);
    uint32_t actor = HLE_MEM32(INTERACTIVE_LIST);
    for (unsigned n = 0; actor && n < 0x1000; ++n, actor = HLE_MEM32(actor + NEXT)) {
        if (!goo_machine(actor)) continue;
        const unsigned authored = read16(actor + AUTHORED_ID);
        if ((authored & 15u) != room || authored < 16 || authored >= 0x2000 || (id && id != authored)) continue;
        const uint32_t local_state = HLE_MEM32(actor + MACHINE_STATE);
        if (local_state && (!state || state == local_state)) return actor;
    }
    return 0;
}

static int pool_slot(uint32_t address, uint32_t base, unsigned stride, unsigned count)
{
    if (!base || address < base || (address - base) % stride || (address - base) / stride >= count)
        return -1;
    return (int)((address - base) / stride);
}

static bool output_live(uint32_t row, uint32_t state)
{
    return pool_slot(row, OUTPUT_BASE, OUTPUT_STRIDE, OUTPUT_COUNT) >= 0 &&
           HLE_MEM32(row + OUTPUT_SOURCE) == state && read_float(row + OUTPUT_LIFETIME) > 0.f;
}

static uint32_t guest_call(void (*stock)(void), uint32_t pc, uint32_t arg)
{
    const struct recomp_cpu cpu = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    g_esp -= 8;
    HLE_MEM32(g_esp) = pc;
    HLE_ARG(0) = arg;
    stock();
    const uint32_t result = g_eax;
    g_cpu = cpu;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    return result;
}

uint32_t pal_goo_stock_spawn(uint16_t machine)
{
    const uint32_t actor = machine && session_seat() ? find_machine(machine, 0) : 0;
    if (!actor) return 0;
    const uint32_t state = HLE_MEM32(actor + MACHINE_STATE);
    const uint32_t current = HLE_MEM32(state + MACHINE_OUTPUT);
    if (output_live(current, state)) return current;
    /* A genuine stock deposit is already on its way to dispensing. */
    if (HLE_MEM32(state + MACHINE_INPUT)) return 0;

    const uint32_t row = guest_call(__real_sub_000C51A0, OUTPUT_RETURN, state);
    if (!output_live(row, state)) return 0;
    /* Store the result as B42E9 does, so stock also animates its fall. */
    HLE_MEM32(state + MACHINE_OUTPUT_SPEED) = 0;
    HLE_MEM32(state + MACHINE_OUTPUT) = row;
    return row;
}

bool pal_goo_stock_free(uint16_t machine, uint32_t slot)
{
    const uint32_t actor = machine && session_seat() ? find_machine(machine, 0) : 0;
    return actor && output_live(slot, HLE_MEM32(actor + MACHINE_STATE));
}

bool pal_goo_stock_remove(uint16_t machine, uint32_t slot)
{
    const uint32_t actor = machine && session_seat() ? find_machine(machine, 0) : 0;
    if (!actor) return false;
    const uint32_t state = HLE_MEM32(actor + MACHINE_STATE);
    if (!output_live(slot, state)) return false;
    guest_call(CITH_SUB_000C3DB0, CLEAR_FLOAT_RETURN, slot);
    HLE_MEM32(slot + OUTPUT_LIFETIME) = 0;
    HLE_MEM32(slot + OUTPUT_SOURCE) = 0;
    if (HLE_MEM32(state + MACHINE_OUTPUT) == slot) HLE_MEM32(state + MACHINE_OUTPUT) = 0;
    return true;
}

uint16_t pal_goo_stock_source(uint32_t state)
{
    const uint32_t actor = state && session_seat() ? find_machine(0, state) : 0;
    return actor ? (uint16_t)read16(actor + AUTHORED_ID) : 0;
}

uint16_t pal_goo_stock_held(void)
{
    return read_float(CARRY_LIFETIME) > 0.f ? pal_goo_stock_source(HLE_MEM32(CARRY_SOURCE)) : 0;
}

bool pal_goo_stock_drop(uint16_t machine)
{
    if (!machine || machine != pal_goo_stock_held()) return false;
    guest_call(CITH_SUB_000C3DB0, CLEAR_CARRY_RETURN, CARRY);
    HLE_MEM32(CARRY_LIFETIME) = 0;
    HLE_MEM32(CARRY_SOURCE) = 0;
    HLE_MEM32(THROW_SELECTOR) = 1;
    return true;
}

static int matching_launch(uint32_t proxy)
{
    for (unsigned i = 0; i < LAUNCH_COUNT; ++i) {
        uint32_t slot = LAUNCH_BASE + i * LAUNCH_STRIDE;
        if (HLE_MEM32(slot + LAUNCH_PROXY) == proxy)
            return (int)i;
    }
    return -1;
}

void __wrap_sub_000B4730(void)
{
    const unsigned seat = session_seat();
    const bool deposit = seat && HLE_MEM32(g_esp) == DEPOSIT_RETURN && HLE_ARG(2) == 0;
    const uint32_t actor = deposit ? HLE_ARG(0) : 0, proxy = deposit ? HLE_ARG(1) : 0;
    const uint32_t machine = goo_machine(actor) ? HLE_MEM32(actor + MACHINE_STATE) : 0;
    const bool idle = machine && !(read_float(machine + MACHINE_TIMER) > 0);

    __real_sub_000B4730();
    if (!idle || !proxy || HLE_MEM32(machine + MACHINE_INPUT) != proxy ||
        !(read_float(machine + MACHINE_TIMER) > 0) || find_machine(0, machine) != actor) return;

    const uint16_t id = (uint16_t)read16(actor + AUTHORED_ID);
    pal_goo_deposited(id);
    if (!trace_enabled()) return;

    /* The proxy points to a stock type-25 object; the launch slot holds the original payload. */
    int proxy_slot = pool_slot(proxy, HLE_MEM32(PROXY_BASE), PROXY_STRIDE, HLE_MEM32(PROXY_COUNT));
    int launch_slot = proxy_slot >= 0 ? matching_launch(proxy) : -1;
    uint32_t payload = launch_slot >= 0 ? HLE_MEM32(LAUNCH_BASE + launch_slot * LAUNCH_STRIDE + LAUNCH_PAYLOAD) : 0;
    PalEnemyIdentity enemy = {0};
    bool authored = payload && pal_enemy_authored_combat(payload, &enemy);
    fprintf(stderr, "coop goo: deposit level=%u room=%u seat=%u machine=0x%04x "
            "proxy_slot=%d launch_slot=%d payload_type=%u payload_id=0x%04x "
            "enemy_authored=%u enemy_room=%u enemy_placement=0x%x enemy_model=%u\n",
            HLE_MEM32(LEVEL), HLE_MEM32(ROOM), seat, (unsigned)id, proxy_slot,
            launch_slot,
            payload ? read16(payload + KIND) : 0, payload ? read16(payload + AUTHORED_ID) : 0,
            (unsigned)authored, (unsigned)enemy.room, enemy.placement, (unsigned)enemy.model);
}

void __wrap_sub_000C51A0(void)
{
    const unsigned seat = session_seat();
    const uint32_t machine = seat && HLE_MEM32(g_esp) == OUTPUT_RETURN ? HLE_ARG(0) : 0;
    __real_sub_000C51A0();
    if (!machine) return;

    /* C51A0 takes private state, not its owning interactive actor. */
    const uint32_t actor = find_machine(0, machine), row = g_eax;
    if (!actor || (row && !output_live(row, machine))) return;
    const uint16_t id = (uint16_t)read16(actor + AUTHORED_ID);
    if (trace_enabled())
        fprintf(stderr, "coop goo: %s level=%u room=%u seat=%u machine=0x%04x output_slot=%d\n",
                row ? "output" : "output unavailable", HLE_MEM32(LEVEL), HLE_MEM32(ROOM), seat,
                (unsigned)id, pool_slot(row, OUTPUT_BASE, OUTPUT_STRIDE, OUTPUT_COUNT));
    if (row) pal_goo_dispensed(id, row);
}

void __wrap_sub_000EE9B0(void)
{
    if (pal_enemy_projectile_mute_audio()) {
        g_esp += 4;
        return;
    }
    uint32_t row = 0;
    uint16_t machine = 0;
    if (HLE_MEM32(g_esp) == PICKUP_RETURN) {
        /* C5750 publishes its frame for the pickup sound after copying the selected source. */
        row = HLE_MEM32(g_ebp - 4);
        const uint32_t state = HLE_MEM32(CARRY_SOURCE);
        if (state && output_live(row, state)) machine = pal_goo_stock_source(state);
    }
    __real_sub_000EE9B0();
    if (machine) pal_goo_picked(machine, row);
}
