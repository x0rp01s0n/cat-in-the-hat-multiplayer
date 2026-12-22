#define WIN32_LEAN_AND_MEAN
#include "hub.h"
#include "hub-camera.h"

#include <stdint.h>

typedef Matrix *(__thiscall *GetMatrix)(void *);
typedef void (__thiscall *SetMatrix)(void *, const Matrix *);
typedef void *(__thiscall *GetMask)(void *);
typedef bool (__thiscall *GetBit)(void *, unsigned int);
typedef void (__thiscall *SetChild)(void *, unsigned int);
typedef bool (__thiscall *SetAnimation)(void *, const char *);

enum { HUB_HOST = 1, HUB_GUEST, HUB_FORMAT = 0x31425548 };

typedef struct {
    uint32_t format, visible, clip, reserved;
    Matrix cat;
    HubCameraFrame camera;
} HubFrame;

_Static_assert(sizeof(HubFrame) == 208, "unexpected house frame layout");

static const char local_path[] = "Z:\\coop-pair\\p1.pose";
static const char session_path[] = "Z:\\coop-pair\\hub.pose";
static const char *ready_path;
static const char temp_path[] = "Z:\\coop-pair\\hub.tmp";
static GetMatrix get_matrix;
static SetMatrix set_matrix;
static GetMask get_mask;
static GetBit get_bit;
static SetChild show_child, hide_child;
static SetAnimation set_animation;
static void (*log_line)(const char *);
static int role;
static void *active_level, *visual_cat;
static HubFrame latest;
static DWORD last_poll, last_trace;
static unsigned int applied_clip;
static bool linked;

static bool matrix_valid(const Matrix *matrix)
{
    for (unsigned int i = 0; i < 16; ++i) {
        float n = matrix->values[i];
        if (!(n > -1e8f && n < 1e8f)) return false;
    }
    return true;
}

static bool frame_valid(const HubFrame *frame)
{
    return frame->format == HUB_FORMAT && frame->visible <= 1 && frame->clip <= 1 &&
           matrix_valid(&frame->cat) && matrix_valid(&frame->camera.view) &&
           matrix_valid(&frame->camera.projection) && frame->camera.projection.values[0] != 0;
}

static void *native_node(void *cat, unsigned int offset)
{
    return *(void **)((char *)cat + offset);
}

static void advertise(void *cat)
{
    void *node = native_node(cat, 0x98), *visibility = native_node(cat, 0xc4);
    Matrix *pose = node ? get_matrix(node) : NULL;
    void *mask = visibility ? get_mask(visibility) : NULL;
    HubFrame sample = {0};
    if (!pose || !mask || !hub_camera_read(&sample.camera)) return;
    __builtin_memcpy(&sample.cat, pose, sizeof(sample.cat));
    sample.format = HUB_FORMAT;
    sample.visible = get_bit(mask, 0);
    sample.clip = *(const uint32_t *)((const char *)cat + 0x94) == 1;
    if (!frame_valid(&sample)) return;

    HANDLE file = CreateFileA(temp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written;
    BOOL ok = WriteFile(file, &sample, sizeof(sample), &written, NULL);
    CloseHandle(file);
    if (ok && written == sizeof(sample) && MoveFileExA(temp_path, ready_path, MOVEFILE_REPLACE_EXISTING) && !linked) {
        linked = true;
        log_line("hub: host Cat and camera ready\r\n");
    }
}

static void receive_frame(void)
{
    HANDLE file = CreateFileA(ready_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) latest.format = 0;
        return;
    }
    HubFrame sample;
    DWORD length;
    BOOL ok = GetFileSize(file, NULL) == sizeof(sample) && ReadFile(file, &sample, sizeof(sample), &length, NULL);
    CloseHandle(file);
    if (ok && length == sizeof(sample) && frame_valid(&sample)) {
        latest.format = sample.format;
        latest.visible = sample.visible;
        latest.clip = sample.clip;
        __builtin_memcpy(&latest.cat, &sample.cat, sizeof(sample.cat));
        __builtin_memcpy(&latest.camera.view, &sample.camera.view, sizeof(sample.camera.view));
        __builtin_memcpy(&latest.camera.projection, &sample.camera.projection, sizeof(sample.camera.projection));
    }
}

static void present(void *cat, DWORD now)
{
    void *node = native_node(cat, 0x98), *visibility = native_node(cat, 0xc4);
    void *mask = visibility ? get_mask(visibility) : NULL;
    if (!node || !mask) return;
    if (cat != visual_cat) {
        visual_cat = cat;
        applied_clip = UINT32_MAX;
    }

    /* Stock dialogs can pause level ticks; the launcher owns both copies and this fresh directory. */
    bool live = latest.format == HUB_FORMAT;
    bool show = live && latest.visible;
    if (get_bit(mask, 0) != show) (show ? show_child : hide_child)(visibility, 0);
    hub_camera_set(live ? &latest.camera : NULL);
    if (linked != live) {
        linked = live;
        log_line(live ? "hub: guest now mirrors host Cat and camera\r\n" : "hub: waiting for host Cat and camera\r\n");
    }
    if (!live) return;

    /* Reuse the stock actor, but never move the guest's collider or spline cursor. */
    set_matrix(node, &latest.cat);
    void *body = native_node(cat, 0x84);
    if (body && applied_clip != latest.clip && set_animation(body, latest.clip ? "creep" : "idle"))
        applied_clip = latest.clip;
    if (now - last_trace >= 500) {
        char line[160];
        last_trace = now;
        wsprintfA(line, "hub: mirrored Cat x=%d y=%d z=%d clip=%u visible=%u\r\n",
                  (int)latest.cat.values[12], (int)latest.cat.values[13], (int)latest.cat.values[14],
                  latest.clip, latest.visible);
        log_line(line);
    }
}

void hub_leave(void *level)
{
    if (!active_level || level != active_level) return;
    if (role == HUB_HOST) DeleteFileA(ready_path);
    hub_camera_set(NULL);
    hub_camera_scope(NULL, 0);
    active_level = visual_cat = NULL;
    latest.format = 0;
    linked = false;
}

void hub_before_update(void *level, void *cat, const char *path)
{
    if (!role) return;
    bool in_house = path && (lstrcmpiA(path, "Levels/Hub/Hub.ini") == 0 ||
                             lstrcmpiA(path, "Levels\\Hub\\Hub.ini") == 0);
    if (!level || !cat || !in_house) {
        /* There can be an unrelated level tick while a hub scene is loading. */
        if (path && !in_house) hub_leave(active_level);
        return;
    }
    if (active_level != level) {
        hub_leave(active_level);
        active_level = level;
        log_line(role == HUB_HOST ? "hub: native host controls enabled\r\n" : "hub: waiting for host Cat and camera\r\n");
    }
    hub_camera_scope(level, role);
}

void hub_after_update(void *level, void *cat)
{
    if (!role || !cat || level != active_level) return;
    hub_camera_scope(level, role);
    DWORD now = GetTickCount();
    if (now - last_poll >= 50) {
        last_poll = now;
        if (role == HUB_HOST) advertise(cat);
        else receive_frame();
    }
    if (role == HUB_GUEST) present(cat, now);
}

bool hub_init(HMODULE game, HMODULE engine, void (*logger)(const char *))
{
    char slot[2];
    if (GetEnvironmentVariableA("CITH_PEER_SLOT", slot, sizeof(slot)) != 1 ||
        (slot[0] != '1' && slot[0] != '2')) return false;
    HMODULE sg = GetModuleHandleA("libigsg.dll");
    if (!sg) return false;
    get_matrix = (GetMatrix)GetProcAddress(sg, "?getMatrix@igTransform@Sg@Gap@@QAEPAVigMatrix44f@Math@3@XZ");
    set_matrix = (SetMatrix)GetProcAddress(sg, "?setMatrix@igTransform@Sg@Gap@@UAEXPBVigMatrix44f@Math@3@@Z");
    get_mask = (GetMask)GetProcAddress(sg, "?getChildMask@igSwitch@Sg@Gap@@QBEPAVigBitMask@23@XZ");
    get_bit = (GetBit)GetProcAddress(sg, "?getBit@igBitMask@Sg@Gap@@QBE_NI@Z");
    show_child = (SetChild)GetProcAddress(sg, "?activateChild@igSwitch@Sg@Gap@@QAEXI@Z");
    hide_child = (SetChild)GetProcAddress(sg, "?deactivateChild@igSwitch@Sg@Gap@@QAEXI@Z");
    set_animation = (SetAnimation)GetProcAddress(sg, "?setAnimation@igActor@Sg@Gap@@QAE_NPBD@Z");
    if (!get_matrix || !set_matrix || !get_mask || !get_bit || !show_child || !hide_child || !set_animation ||
        !hub_camera_init(game, engine, logger)) return false;
    log_line = logger;
    ready_path = GetFileAttributesA(CITH_SESSION_MARKER) == INVALID_FILE_ATTRIBUTES ? local_path : session_path;
    role = slot[0] - '0';
    return true;
}
