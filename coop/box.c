#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include "box.h"

typedef void (__thiscall *ObjectAction)(void *);
typedef void (__thiscall *ObjectMessage)(void *, void *);
typedef void *(__thiscall *ObjectGetter)(void *);
typedef void (__thiscall *SetBit)(void *, unsigned int);
typedef bool (__thiscall *GetBit)(void *, unsigned int);
typedef void *(__cdecl *AllocateMessage)(void *);
typedef void (__cdecl *Release)(void *);
typedef void (__cdecl *Sound)(int, bool, int);
typedef const char *(__thiscall *Name)(void *);
typedef int (__thiscall *Id)(void *);

static void **vtable;
static ObjectAction stock_finalize;
static ObjectMessage send_message, queue_finalize, particles;
static ObjectGetter get_sublevel;
static Name get_box_name;
static Id get_box_id;
static GetBit get_bit;
static SetBit set_bit;
static AllocateMessage new_message;
static void **(__thiscall *set_message_box)(void **, void *);
static Release release;
static Sound play_sound;
static void **dispatcher, **particle_factory;
static void (*on_finalize)(void *);
static bool enabled;

bool box_is_object(void *object)
{
    return enabled && object && *(void ***)object == vtable;
}

const char *box_name(void *object)
{
    return get_box_name(object);
}

int box_id(void *object)
{
    return get_box_id(object);
}

static void *box_bits(void *level, int id)
{
    if (id < 0) return NULL;
    void *state = get_sublevel(level);
    char *mask = state ? *(void **)((char *)state + 0x30) : NULL;
    if (!mask || !*(void **)(mask + 0x14) || (unsigned int)id >= *(unsigned int *)(mask + 0x18)) return NULL;
    return mask;
}

bool box_was_broken(void *level, int id)
{
    void *bits = box_bits(level, id);
    return bits && get_bit(bits, (unsigned int)id);
}

bool box_mark_broken(void *level, int id)
{
    void *bits = box_bits(level, id);
    if (!bits) return false;
    set_bit(bits, (unsigned int)id);
    return true;
}

bool box_replay(void *level, void *box, uint32_t child_regions)
{
    int id = box_id(box);
    if (box_was_broken(level, id)) return true;
    void *dispatch = *dispatcher;
    if (!dispatch) return false;
    void *message = new_message(NULL);
    if (!message) return false;
    if (!box_mark_broken(level, id)) {
        release(message);
        return false;
    }

    set_message_box((void **)((char *)message + 0x14), box);
    /* Deliver the stock launch to existing children even when the local Cat is farther away. */
    uint32_t *regions = (uint32_t *)((char *)dispatch + 0x28);
    uint32_t saved = *regions;
    *regions |= child_regions;
    send_message(dispatch, message);
    *regions = saved;

    queue_finalize(level, box);
    if (*particle_factory) particles(*particle_factory, (char *)box + 0x28);
    play_sound(0x134, false, 0);
    release(message);
    return true;
}

static void __fastcall observe_finalize(void *box, void *unused)
{
    (void)unused;
    on_finalize(box);
    stock_finalize(box);
}

typedef struct {
    uint32_t at, deny;
    uint8_t size, call_offset, original[8];
} BreakSite;

/* CollectibleBox inlines the commit after each attack's native validation. */
static const BreakSite sites[] = {
    {0x906f0, 0x907b8, 7, 2, {0x6a, 0x00, 0xe8, 0xc9, 0xbc, 0x02, 0x00}},
    {0x9076d, 0x907b8, 7, 2, {0x6a, 0x00, 0xe8, 0x4c, 0xbc, 0x02, 0x00}},
    {0x90853, 0x908f2, 8, 0, {0x8b, 0x7e, 0x10, 0x57, 0x89, 0x7c, 0x24, 0x30}},
    {0x909ab, 0x90a63, 6, 0, {0x55, 0x8b, 0x6e, 0x10, 0x57, 0x55}},
    {0x90bc6, 0x90d06, 8, 0, {0x8b, 0x6e, 0x10, 0x55, 0x89, 0x6c, 0x24, 0x18}},
};
enum { gate_size = 48, site_count = sizeof(sites) / sizeof(*sites) };

static void relative_branch(uint8_t *at, uint8_t opcode, uintptr_t target)
{
    uint32_t delta = (uint32_t)(target - ((uintptr_t)at + 5));
    at[0] = opcode;
    for (unsigned int i = 0; i < 4; ++i) at[i + 1] = (uint8_t)(delta >> (i * 8));
}

static void build_gate(uint8_t *gate, uintptr_t base, const BreakSite *site, uintptr_t authorize)
{
    /* Preserve registers and flags; each commit has its box in ESI. */
    gate[0] = 0x9c; /* pushfd */
    gate[1] = 0x60; /* pushad */
    gate[2] = 0x56; /* push esi */
    relative_branch(gate + 3, 0xe8, authorize);
    gate[8] = 0x83; gate[9] = 0xc4; gate[10] = 4; /* add esp, 4 */
    gate[11] = 0x84; gate[12] = 0xc0;            /* test al, al */
    gate[13] = 0x74; gate[14] = 2 + site->size + 5;
    gate[15] = 0x61; gate[16] = 0x9d;           /* popad; popfd */
    for (unsigned int i = 0; i < site->size; ++i) gate[17 + i] = site->original[i];
    if (site->call_offset) relative_branch(gate + 17 + site->call_offset, 0xe8, base + 0xbc3c0);
    uint8_t *tail = gate + 17 + site->size;
    relative_branch(tail, 0xe9, base + site->at + site->size);
    tail[5] = 0x61; tail[6] = 0x9d;
    relative_branch(tail + 7, 0xe9, base + site->deny);
}

bool box_init(HMODULE game, HMODULE engine, HMODULE core, bool (*authorize)(void *),
              void (*finalize)(void *))
{
    HMODULE scene = GetModuleHandleA("libigsg.dll");
    uintptr_t base = (uintptr_t)game;
    if (!scene) return false;
    get_bit = (GetBit)GetProcAddress(scene, "?getBit@igBitMask@Sg@Gap@@QBE_NI@Z");
    set_bit = (SetBit)GetProcAddress(scene, "?setBit@igBitMask@Sg@Gap@@QAEXI@Z");
    get_sublevel = (ObjectGetter)GetProcAddress(game, "?getSubLevelState@CithGameLevel@Desi@@QBEPAVCithSubLevelState@2@XZ");
    get_box_name = (Name)GetProcAddress(game, "?GetName@CollectibleBox@Desi@@UAEPBDXZ");
    get_box_id = (Id)GetProcAddress(game, "?getId@CollectibleBox@Desi@@QBEHXZ");
    new_message = (AllocateMessage)GetProcAddress(game, "?_instantiateFromPool@LaunchCollectibleMsg@Desi@@SAPAV12@PAVigMemoryPool@Core@Gap@@@Z");
    set_message_box = (void **(__thiscall *)(void **, void *))(base + 0x5f390);
    release = (Release)GetProcAddress(core, "?release@igObject@Core@Gap@@SAXPBV123@@Z");
    dispatcher = (void **)GetProcAddress(engine, "?gDispatch@MsgDispatcher@Desi@@2PAV12@A");
    send_message = (ObjectMessage)GetProcAddress(engine, "?Send@MsgDispatcher@Desi@@UAEXPAVigObject@Core@Gap@@@Z");
    queue_finalize = (ObjectMessage)GetProcAddress(engine, "?AddToFinalizeList@GameLevel@Desi@@QAEXPAVGameObject@2@@Z");
    particle_factory = (void **)GetProcAddress(game, "?gFactory@ParticleBurstFactory@Desi@@2PAV12@A");
    particles = (ObjectMessage)GetProcAddress(game, "?CreateExplosion@ParticleBurstFactory@Desi@@UAEXAAVigVec3f@Math@Gap@@@Z");
    play_sound = (Sound)GetProcAddress(game, "?PlaySound@SoundMessage@Desi@@SAXH_NH@Z");
    stock_finalize = (ObjectAction)GetProcAddress(game, "?Finalize@CollectibleBox@Desi@@UAEXXZ");
    vtable = (void **)GetProcAddress(game, "??_7CollectibleBox@Desi@@6B@");
    if (!get_bit || !set_bit || !get_sublevel || !get_box_name || !get_box_id || !new_message ||
        !release || !dispatcher || !send_message || !queue_finalize || !particle_factory || !particles ||
        !play_sound || !stock_finalize || !vtable || vtable[0x68 / 4] != (void *)stock_finalize) return false;

    for (unsigned int i = 0; i < site_count; ++i) {
        const uint8_t *stock = (const uint8_t *)(base + sites[i].at);
        for (unsigned int j = 0; j < sites[i].size; ++j) {
            if (stock[j] != sites[i].original[j]) return false;
        }
    }
    uint8_t *gates = VirtualAlloc(NULL, site_count * gate_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!gates) return false;
    for (unsigned int i = 0; i < site_count; ++i) {
        build_gate(gates + i * gate_size, base, &sites[i], (uintptr_t)authorize);
    }
    DWORD unused, text_old, table_old;
    void *text = (void *)(base + 0x90000);
    void **slot = &vtable[0x68 / 4];
    if (!VirtualProtect(gates, site_count * gate_size, PAGE_EXECUTE_READ, &unused) ||
        !VirtualProtect(text, 0x1000, PAGE_EXECUTE_READWRITE, &text_old)) goto fail;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &table_old)) {
        VirtualProtect(text, 0x1000, text_old, &unused);
        goto fail;
    }
    FlushInstructionCache(GetCurrentProcess(), gates, site_count * gate_size);
    on_finalize = finalize;
    __atomic_store_n(slot, (void *)observe_finalize, __ATOMIC_RELEASE);
    for (unsigned int i = 0; i < site_count; ++i) {
        uint8_t *at = (uint8_t *)(base + sites[i].at);
        relative_branch(at, 0xe9, (uintptr_t)(gates + i * gate_size));
        for (unsigned int j = 5; j < sites[i].size; ++j) at[j] = 0x90;
    }
    FlushInstructionCache(GetCurrentProcess(), text, 0x1000);
    VirtualProtect(slot, sizeof(*slot), table_old, &unused);
    VirtualProtect(text, 0x1000, text_old, &unused);
    enabled = true;
    return true;
fail:
    VirtualFree(gates, 0, MEM_RELEASE);
    return false;
}
