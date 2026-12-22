#include "cith_va_map.h"
#include "pal-magic-stock.h"
#include "hle.h"
#include "recomp_types_simd.h"

#include <string.h>

enum {
    AUTHORED_RETURN = CITH_VA_0007C3D3, AUTHORED_BOX_CHILD_RETURN = CITH_VA_0007B40C,
    LEVEL = CITH_VA_00262F90, ROOM = CITH_VA_00262F0C, LEVEL_COUNT = 0x2F,
    ACTIVE_PICKUPS = CITH_VA_0029A328, RETIRED_PICKUPS = CITH_VA_002985C0,
    ACTOR_SUBTYPE = 0x52, ACTOR_ID = 0x54, ACTOR_NEXT = 0xFC,
    ACTOR_ATTACHED = 0x1B8,
    ATTACHED_FLAGS = 0x1C, ATTACHED_ACTIVE = 8,
    MAGIC_SCORE = CITH_VA_002CE284, CLAPPER_COUNT = CITH_VA_002CE288, SCORE_STRIDE = 0x10, MAGIC_VALUE = CITH_VA_002246FC,
    PICKUP_BITS = CITH_VA_002CE578, LEVEL_BITS_BYTES = 0x400, IDS_PER_ROOM = 0x200,
    LEVEL_PICKUP_BITS = CITH_VA_002DA180, CHECKPOINT_PICKUP_BITS = CITH_VA_002CD9C0,
    LIVES = CITH_VA_002DD898, LIVES_TARGET = CITH_VA_002DD899,
    PICKUP_FLIGHTS = CITH_VA_00315240, FLIGHT_COUNT = 3, FLIGHT_STRIDE = 0x28, FLIGHT_ACTIVE = 0x24,
    FLIGHT_UNUSED_TIMER = CITH_VA_00214E8C,
};

typedef struct {
    uint32_t actor;
    PalMagicKey key;
    bool box_child;
} LivePickup;

static LivePickup live[IDS_PER_ROOM];

void __real_sub_000BB7E0(void);
void __real_sub_0007C250(void);
void CITH_SUB_0008D370(void);
void CITH_SUB_0003C240(void);
void CITH_SUB_0003B820(void);

static unsigned read16(uint32_t address)
{
    return *(const volatile uint16_t *)HLE_PTR(address);
}

static unsigned ordinal(PalMagicKey key) { return key.id >> 4; }
static unsigned room(PalMagicKey key) { return key.id & 15u; }

static bool supported(PalMagicKey key)
{
    return key.level >= 3 && key.level < LEVEL_COUNT && pal_pickup_shared_subtype(key.subtype) &&
           ordinal(key) > 0 && ordinal(key) < IDS_PER_ROOM && room(key) < 8;
}

static bool in_current_room(PalMagicKey key)
{
    return key.level == HLE_MEM32(LEVEL) && room(key) == HLE_MEM32(ROOM);
}

/* Stock 0xBCF90 uses two bits per packed placement in each of its three banks. */
static volatile uint8_t *claim_bit(PalMagicKey key, uint32_t bank, uint8_t *mask)
{
    unsigned slot = room(key) * IDS_PER_ROOM + ordinal(key);
    *mask = (uint8_t)(1u << (2u * (slot % 4u)));
    return HLE_PTR(bank + slot / 4u);
}

static volatile uint16_t *score(unsigned level)
{
    return HLE_PTR(MAGIC_SCORE + level * SCORE_STRIDE);
}

bool pal_magic_stock_has(PalMagicKey key)
{
    if (!supported(key)) return false;
    uint8_t mask;
    const volatile uint8_t *bit = claim_bit(key, PICKUP_BITS + key.level * LEVEL_BITS_BYTES, &mask);
    if (*bit & mask) return true;
    if (key.subtype != PAL_PICKUP_HEART || key.level != HLE_MEM32(LEVEL)) return false;
    bit = claim_bit(key, LEVEL_PICKUP_BITS, &mask);
    return (*bit & mask) != 0;
}

bool pal_magic_stock_apply(PalMagicKey key, bool award)
{
    if (!supported(key)) return false;
    uint8_t mask;
    if (key.subtype == PAL_PICKUP_HEART) {
        if (key.level != HLE_MEM32(LEVEL)) return false;
        volatile uint8_t *current = claim_bit(key, LEVEL_PICKUP_BITS, &mask);
        volatile uint8_t *checkpoint = claim_bit(key, CHECKPOINT_PICKUP_BITS, &mask);
        bool fresh = !(*current & mask);
        *current |= mask;
        *checkpoint |= mask;
        return fresh;
    }
    volatile uint8_t *bit = claim_bit(key, PICKUP_BITS + key.level * LEVEL_BITS_BYTES, &mask);
    uint8_t before = *bit;
    if (before & mask) return false;

    *bit = before | mask;
    if (award) {
        if (key.subtype == PAL_PICKUP_CLAPPER)
            pal_magic_stock_set_clappers(key.level, pal_magic_stock_clappers(key.level) + 1);
        else
            *score(key.level) += pal_magic_stock_value(key);
    }
    return true;
}

unsigned pal_magic_stock_score(unsigned level)
{
    return level < LEVEL_COUNT ? *score(level) : 0;
}

void pal_magic_stock_set_score(unsigned level, unsigned total)
{
    if (level >= 3 && level < LEVEL_COUNT) *score(level) = (uint16_t)total;
}

unsigned pal_magic_stock_value(PalMagicKey key)
{
    return key.subtype < 4 ? read16(MAGIC_VALUE + 2u * key.subtype) : 0;
}

unsigned pal_magic_stock_clappers(unsigned level)
{
    return level < LEVEL_COUNT ? read16(CLAPPER_COUNT + level * SCORE_STRIDE) : 0;
}

void pal_magic_stock_set_clappers(unsigned level, unsigned total)
{
    if (level >= 3 && level < LEVEL_COUNT)
        *(volatile uint16_t *)HLE_PTR(CLAPPER_COUNT + level * SCORE_STRIDE) = (uint16_t)total;
}

unsigned pal_magic_stock_lives(void)
{
    unsigned value = *(const volatile uint8_t *)HLE_PTR(LIVES_TARGET);
    return value <= PAL_TEAM_LIVES_MAX ? value : 0;
}

static uint32_t heart_flight(unsigned i)
{
    const uint32_t flight = PICKUP_FLIGHTS + i * FLIGHT_STRIDE;
    if (HLE_MEM32(flight + FLIGHT_ACTIVE) != 1) return 0;
    uint32_t actor = HLE_MEM32(flight);
    return actor && read16(actor + ACTOR_SUBTYPE) == PAL_PICKUP_HEART ? flight : 0;
}

void pal_magic_stock_set_lives(unsigned lives)
{
    if (lives > PAL_TEAM_LIVES_MAX) lives = PAL_TEAM_LIVES_MAX;
    /* Each stock heart already flying into the HUD increments its visible number on arrival. */
    unsigned flying = 0;
    for (unsigned i = 0; i < FLIGHT_COUNT; ++i) flying += heart_flight(i) != 0;
    *(volatile uint8_t *)HLE_PTR(LIVES_TARGET) = (uint8_t)lives;
    *(volatile uint8_t *)HLE_PTR(LIVES) = (uint8_t)(lives >= flying ? lives - flying : 0);
}

void pal_magic_stock_finish_heart_flights(void)
{
    /* A team wipe spends the accepted life count, not the HUD's in-flight count. */
    for (unsigned i = 0; i < FLIGHT_COUNT; ++i) {
        uint32_t flight = heart_flight(i);
        if (!flight) continue;
        HLE_MEM32(flight + 4) = HLE_MEM32(FLIGHT_UNUSED_TIMER);
        HLE_MEM32(flight + FLIGHT_ACTIVE) = 0;
    }
    *(volatile uint8_t *)HLE_PTR(LIVES) = (uint8_t)pal_magic_stock_lives();
}

void __wrap_sub_0007C250(void)
{
    /* Stock resets the placement ordinal when a room is opened. */
    memset(live, 0, sizeof live);
    __real_sub_0007C250();
}

void __wrap_sub_000BB7E0(void)
{
    uint32_t caller = HLE_MEM32(g_esp);
    __real_sub_000BB7E0();
    uint32_t actor = g_eax;
    if (!actor) return;

    /* A reused actor address must not inherit the previous pickup's provenance. */
    for (unsigned i = 0; i < IDS_PER_ROOM; ++i)
        if (live[i].actor == actor) live[i].actor = 0;

    const bool box_child = caller == AUTHORED_BOX_CHILD_RETURN;
    if ((!box_child && caller != AUTHORED_RETURN) || HLE_MEM32(LEVEL) >= LEVEL_COUNT) return;
    PalMagicKey key = {
        .level = (uint16_t)HLE_MEM32(LEVEL),
        .id = (uint16_t)read16(actor + ACTOR_ID),
        .subtype = read16(actor + ACTOR_SUBTYPE),
    };
    if (supported(key) && in_current_room(key))
        live[ordinal(key)] = (LivePickup){actor, key, box_child};
}

bool pal_magic_live_actor(uint32_t actor, PalMagicKey *out)
{
    if (!actor) return false;
    for (uint32_t p = HLE_MEM32(ACTIVE_PICKUPS); p; p = HLE_MEM32(p + ACTOR_NEXT)) {
        if (p != actor) continue;

        PalMagicKey key = {
            .level = (uint16_t)HLE_MEM32(LEVEL),
            .id = (uint16_t)read16(actor + ACTOR_ID),
            .subtype = read16(actor + ACTOR_SUBTYPE),
        };
        if (!supported(key) || !in_current_room(key)) return false;
        const LivePickup *entry = &live[ordinal(key)];
        if (entry->actor != actor || entry->key.level != key.level ||
            entry->key.id != key.id || entry->key.subtype != key.subtype)
            return false;
        /* Released box children are collectible before their scatter animation settles. */
        if (out) *out = key;
        return true;
    }
    return false;
}

static void call_cdecl(void (*fn)(void), uint32_t return_pc, const uint32_t *args, unsigned count)
{
    uint32_t stack = g_esp;
    g_esp -= 4u * (count + 1u);
    HLE_MEM32(g_esp) = return_pc;
    for (unsigned i = 0; i < count; ++i) HLE_MEM32(g_esp + 4u * (i + 1u)) = args[i];
    fn();
    g_esp = stack;
}

bool pal_magic_stock_remove(PalMagicKey key)
{
    if (!supported(key) || !in_current_room(key) || !pal_magic_stock_has(key)) return false;
    LivePickup *entry = &live[ordinal(key)];
    uint32_t actor = entry->actor;
    PalMagicKey active;
    if (!pal_magic_live_actor(actor, &active) ||
        active.level != key.level || active.id != key.id || active.subtype != key.subtype)
        return false;

    /* The stock loaded-checkpoint sweep at 0xBE789 retires this way, without an award. */
    entry->actor = 0;
    uint32_t attached = HLE_MEM32(actor + ACTOR_ATTACHED);
    if (attached) HLE_MEM32(attached + ATTACHED_FLAGS) &= ~ATTACHED_ACTIVE;
    struct recomp_cpu saved = g_cpu;
    const RecompXmm xmm[] = {g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7};
    const uint32_t move[] = {actor, ACTIVE_PICKUPS, RETIRED_PICKUPS};
    call_cdecl(CITH_SUB_0008D370, CITH_VA_000BE7C9, move, 3);
    call_cdecl(CITH_SUB_0003C240, CITH_VA_000BE7D5, &actor, 1);
    call_cdecl(CITH_SUB_0003B820, CITH_VA_000BE7E1, &actor, 1);
    g_cpu = saved;
    g_xmm0 = xmm[0]; g_xmm1 = xmm[1]; g_xmm2 = xmm[2]; g_xmm3 = xmm[3];
    g_xmm4 = xmm[4]; g_xmm5 = xmm[5]; g_xmm6 = xmm[6]; g_xmm7 = xmm[7];
    return true;
}

void pal_magic_stock_sweep_box_children(void)
{
    /* A remote pickup can be credited while the local box still owns the inactive child. */
    for (unsigned i = 1; i < IDS_PER_ROOM; ++i)
        if (live[i].actor && live[i].box_child) pal_magic_stock_remove(live[i].key);
}
