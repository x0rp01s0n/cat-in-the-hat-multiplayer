/* Temporary Wine-only observer for the stock i386 PC build. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "world.h"
#include "enemy.h"
#include "hub.h"
#include "hub-guard.h"
#include "pickup.h"
#include "player-bubble.h"
#include "player-team.h"
#include "session-game.h"
#include "visual.h"
#ifdef CITH_BONUS_PORT
#include "bonus.h"
#include "bonus-cog.h"
#include "bonus-layout.h"
#include "bonus-mechanisms.h"
#include "bonus-rail.h"
#endif

typedef void *(__thiscall *ObjectGetter)(void *);
typedef const char *(__thiscall *NameGetter)(void *);
typedef int (__thiscall *IntGetter)(void *);
typedef void (__thiscall *PositionGetter)(void *, Vec3 *);
typedef _Bool (__thiscall *Update)(void *, float);
typedef _Bool (__thiscall *Unload)(void *);
typedef void (__thiscall *Notify)(void *, void *, void *, const char **);

static HANDLE log_file;
static Update original_update;
static Unload original_unload;
static Notify original_notify;
static ObjectGetter get_cat, get_hub_cat, get_sublevel;
static NameGetter get_name;
static PositionGetter get_position, get_hub_position;
static IntGetter get_health;
static bool house_pair, session_pair, world_pair;
#ifdef CITH_BONUS_PORT
static bool bonus_enabled;
#endif

static void write_line(const char *line)
{
    DWORD len = 0, written;
    while (line[len]) ++len;
    WriteFile(log_file, line, len, &written, NULL);
}

static void copy_name(char *dst, unsigned int size, const char *src)
{
    unsigned int i = 0;
    if (src) {
        while (i + 1 < size && src[i]) {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

#ifdef CITH_BONUS_PREVIEW
typedef bool (__thiscall *LoadSublevel)(void *, int, void *);
static LoadSublevel stock_load_sublevel;
static ObjectGetter get_level_state;

static bool has_bonus_preview(const char *path)
{
    int id = session_game_level_id(CITH_BONUS_LEVEL);
    return id > 0 && id == session_game_level_id(path);
}

static bool __fastcall load_bonus_preview(void *level, void *unused, int index, void *start)
{
    static bool started;
    (void)unused;
    const char *path = *(const char *const *)((const char *)level + 0x90);
    if (has_bonus_preview(path)) {
        if (!started && index == 0) {
            index = CITH_BONUS_PREVIEW;
            started = true;
#ifdef CITH_BONUS_PORT
            write_line("bonus preview: loading Area99 with the restoration enabled\r\n");
#else
            write_line("bonus preview: starting stock Area99\r\n");
#endif
        } else {
            char line[80];
            wsprintfA(line, "bonus preview: native room load index=%d\r\n", index);
            write_line(line);
        }
    }
    return stock_load_sublevel(level, index, start);
}

static void install_bonus_preview(HMODULE game, void **vtable)
{
    stock_load_sublevel = (LoadSublevel)GetProcAddress(game,
        "?LoadSubLevel@CithGameLevel@Desi@@UAE_NHVigStringRef@Core@Gap@@@Z");
    get_level_state = (ObjectGetter)GetProcAddress(game,
        "?getLevelState@CithGameLevel@Desi@@QBEPAVCithLevelState@2@XZ");
    void **slot = vtable + 0x4c / 4;
    DWORD old, ignored;
    if (!stock_load_sublevel || *slot != (void *)stock_load_sublevel ||
        !VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old)) {
        write_line("bonus preview: stock room loader unavailable\r\n");
        return;
    }
    __atomic_store_n(slot, (void *)load_bonus_preview, __ATOMIC_RELEASE);
    VirtualProtect(slot, sizeof(*slot), old, &ignored);
}

static void trace_bonus_tally(void *level, const char *path, const char *area)
{
    static int previous_magic = -1, previous_gem = -1;
    if (!area || !get_level_state || !has_bonus_preview(path)) return;
    char ordinal[16];
    wsprintfA(ordinal, "%d", CITH_BONUS_PREVIEW);
    if (lstrcmpA(area, ordinal) != 0) return;
    const char *state = get_level_state(level);
    if (!state) return;
    /* Native CollectibleBase::Grabbed updates totalCollected and bonusGemCollected. */
    int magic = *(const int *)(state + 0x28), gem = (unsigned char)state[0x40];
    if (magic == previous_magic && gem == previous_gem) return;
    previous_magic = magic;
    previous_gem = gem;
    char line[80];
    wsprintfA(line, "bonus preview: level magic=%d gem=%d\r\n", magic, gem);
    write_line(line);
}
#endif

static void __fastcall observe_new_object(void *level, void *unused, void *info, void *object,
                                         const char **name)
{
    (void)unused;
    original_notify(level, info, object, name);
    if (!info || !object) return;
    void *sublevel = get_sublevel(level);
    const char *path = *(const char *const *)((const char *)level + 0x90);
    if (!sublevel || session_game_level_id(path) <= 0) return;
    const char *area = get_name(sublevel);
    const char *key = get_name(info);
#ifdef CITH_BONUS_PORT
    if (bonus_enabled) bonus_layout_register(level, object, path, area, key);
#endif
    pickup_register(level, object, path, area, key);
    world_register(level, object, path, area, key);
    enemy_register(level, object, path, area, key);
}

static _Bool __fastcall observe_unload(void *level, void *unused)
{
    (void)unused;
#ifdef CITH_BONUS_PORT
    if (bonus_enabled) {
        bonus_cog_leave();
        bonus_mechanisms_leave();
        bonus_rail_leave(level);
        bonus_leave(level);
        bonus_layout_leave(level);
    }
#endif
    visual_leave();
    hub_leave(level);
    pickup_leave(level);
    player_team_leave(level);
    player_bubble_leave(level);
    enemy_leave(level);
    return original_unload(level);
}

static _Bool __fastcall observe_update(void *level, void *unused, float dt)
{
    static DWORD last_tick;
    DWORD now = GetTickCount();
    void *cat = get_cat(level);
    /* Setup stores its actual level path in this stock igStringRef. */
    const char *level_path = *(const char *const *)((const char *)level + 0x90);
    void *sublevel = get_sublevel(level);
    const char *area_name = sublevel ? get_name(sublevel) : NULL;
    void *hub_cat = !cat ? get_hub_cat(level) : NULL;
    Vec3 pos;
    if (cat) get_position(cat, &pos);
    if (house_pair) {
        hub_before_update(level, hub_cat, level_path);
        hub_guard_tick(level, hub_cat, level_path);
    }
    if (!house_pair || session_pair) visual_tick(level, cat, level_path, area_name);
    if (world_pair) {
        pickup_tick(level, cat, level_path, area_name);
        enemy_before_update(level, cat, level_path, area_name);
        player_bubble_tick(level, cat, level_path, area_name);
        player_team_tick(level, cat, level_path, area_name, cat ? &pos : NULL);
    }
#ifdef CITH_BONUS_PORT
    if (bonus_enabled) {
        bonus_tick(level, cat, level_path, area_name);
        if (cat) {
            bonus_layout_tick(level, level_path, area_name);
            bonus_rail_tick(level, cat, level_path, area_name);
        }
        if (cat && area_name && session_game_level_id(level_path) == 1 &&
            lstrcmpA(area_name, "4") == 0) bonus_cog_tick(level, cat, dt);
    }
#endif
    if (now - last_tick >= 250) {
#ifdef CITH_BONUS_PREVIEW
        if (cat) trace_bonus_tally(level, level_path, area_name);
#endif
        char line[288], path[96], area[16];
        int hp = cat ? get_health(cat) : -1;
        const char *actor = cat ? "cat" : "hub";
        last_tick = now;
        (void)unused;
        copy_name(path, sizeof(path), level_path);
        copy_name(area, sizeof(area), area_name);
        if (!cat && (cat = hub_cat)) {
            get_hub_position(cat, &pos);
        }
        if (cat && pos.x > -1e8f && pos.x < 1e8f && pos.y > -1e8f &&
            pos.y < 1e8f && pos.z > -1e8f && pos.z < 1e8f) {
            wsprintfA(line, "t=%lu path=%s area=%s actor=%s x=%d y=%d z=%d hp=%d\r\n",
                      now, path, area, actor, (int)pos.x, (int)pos.y, (int)pos.z, hp);
        } else {
            wsprintfA(line, "t=%lu path=%s area=%s actor=none\r\n", now, path, area);
        }
        write_line(line);
    }
    _Bool result = original_update(level, dt);
    if (house_pair) hub_after_update(level, hub_cat);
    if (world_pair) enemy_after_update(level);
    return result;
}

static DWORD __stdcall install_trace(void *unused)
{
    HMODULE game = GetModuleHandleA("Game.dll");
    HMODULE engine = GetModuleHandleA("GameEngine.dll");
    HMODULE core = GetModuleHandleA("libigcore.dll");
    (void)unused;

    log_file = CreateFileA("cith-trace.log", GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log_file == INVALID_HANDLE_VALUE) return 1;
    if (!game || !engine || !core) {
        write_line("trace: game modules unavailable\r\n");
        return 1;
    }

    get_cat = (ObjectGetter)GetProcAddress(game, "?getTheCat@CithGameLevel@Desi@@QBEPAVTheCat@2@XZ");
    get_hub_cat = (ObjectGetter)GetProcAddress(game, "?getTheHubCat@CithGameLevel@Desi@@QBEPAVHubCat@2@XZ");
    get_sublevel = (ObjectGetter)GetProcAddress(game, "?getSubLevelState@CithGameLevel@Desi@@QBEPAVCithSubLevelState@2@XZ");
    get_name = (NameGetter)GetProcAddress(core, "?getName@igNamedObject@Core@Gap@@QBEPBDXZ");
    get_position = (PositionGetter)GetProcAddress(game, "?GetPosition@TheCat@Desi@@UAEXAAVigVec3f@Math@Gap@@@Z");
    get_hub_position = (PositionGetter)GetProcAddress(game, "?GetPosition@HubCat@Desi@@UAEXAAVigVec3f@Math@Gap@@@Z");
    get_health = (IntGetter)GetProcAddress(game, "?getHealth@TheCat@Desi@@QBEHXZ");
    original_update = (Update)GetProcAddress(engine, "?UpdateGameObjects@GameLevel@Desi@@UAE_NM@Z");
    original_unload = (Unload)GetProcAddress(engine, "?UnloadSubLevel@GameLevel@Desi@@UAE_NXZ");
    original_notify = (Notify)GetProcAddress(game, "?NotifyNewGameObject@CithGameLevel@Desi@@UAEXPAVEntityInfo@2@PAVGameObject@2@AAVigStringRef@Core@Gap@@@Z");
    void **level_vtable = (void **)GetProcAddress(game, "??_7CithGameLevel@Desi@@6B@");
    if (!get_cat || !get_hub_cat || !get_sublevel || !get_name || !get_position ||
        !get_hub_position || !get_health || !original_update || !original_unload ||
        !original_notify || !level_vtable) {
        write_line("trace: a required export is missing\r\n");
        return 1;
    }
    /* One lifecycle hook per stock site, shared by item and enemy registration. */
    void **slots[] = { (void **)((char *)game + 0xee13c), (void **)((char *)game + 0xee180),
                       level_vtable + 0x74 / 4 };
    void *stock[] = { (void *)original_update, (void *)original_unload, (void *)original_notify };
    void *hooks[] = { (void *)observe_update, (void *)observe_unload, (void *)observe_new_object };
    DWORD protection[sizeof(slots) / sizeof(*slots)], ignored;
    char peer[2];
    _Bool paired = GetEnvironmentVariableA("CITH_PEER_SLOT", peer, sizeof(peer)) == 1 &&
                   (peer[0] == '1' || peer[0] == '2');
    house_pair = paired && GetFileAttributesA(CITH_HOUSE_MARKER) != INVALID_FILE_ATTRIBUTES;
    session_pair = house_pair && GetFileAttributesA(CITH_SESSION_MARKER) != INVALID_FILE_ATTRIBUTES;
    world_pair = paired && (!house_pair || session_pair);
    if (!house_pair || session_pair) visual_init(game, engine, core, write_line);
    unsigned int ready = 0, count = world_pair ? sizeof(slots) / sizeof(*slots) : house_pair ? 2 : 1;
#ifdef CITH_BONUS_PORT
    if (!paired) count = sizeof(slots) / sizeof(*slots);
#endif
    for (; ready < count; ++ready) {
        if (*slots[ready] != stock[ready] ||
            !VirtualProtect(slots[ready], sizeof(void *), PAGE_READWRITE, &protection[ready])) break;
    }
    _Bool installed = ready == count;
    if (installed && house_pair) {
        installed = hub_guard_init(game, write_line) && hub_init(game, engine, write_line);
        if (!installed) write_line("hub: native spectator hooks unavailable\r\n");
    }
    if (installed && session_pair) {
        installed = session_game_init(game, write_line);
        if (!installed) write_line("session: native campaign hooks unavailable\r\n");
    }
    if (installed) {
#ifdef CITH_BONUS_PREVIEW
        install_bonus_preview(game, level_vtable);
#endif
#ifdef CITH_BONUS_PORT
        if (!paired) {
            bonus_enabled = bonus_init(game, engine, core, write_line);
            if (bonus_enabled) {
                bonus_layout_init(game, engine, core, write_line);
                bonus_rail_init(game, engine, core, write_line);
                bonus_cog_init(game, engine, core, write_line);
                bonus_mechanisms_init(game, engine, core, write_line);
            }
        }
#endif
        if (world_pair) {
            pickup_init(game, engine, core, write_line);
            world_init(game, engine, core, session_pair, write_line);
            enemy_init(game, core, write_line);
            player_bubble_init(game, core, write_line);
            player_team_init(game, write_line);
        }
        for (unsigned int i = 0; i < count; ++i) __atomic_store_n(slots[i], hooks[i], __ATOMIC_RELEASE);
        write_line("trace: stock level tick hooked\r\n");
    }
    while (ready) {
        --ready;
        VirtualProtect(slots[ready], sizeof(void *), protection[ready], &ignored);
    }
    if (!installed) write_line("trace: stock level hooks do not match or cannot be changed\r\n");
    return !installed;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)instance;
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        HANDLE thread = CreateThread(NULL, 0, install_trace, NULL, 0, NULL);
        if (thread) CloseHandle(thread);
    }
    return 1;
}

int _fltused = 0;
