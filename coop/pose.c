#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include "visual.h"

/* Fixed-size, versioned bridge record. It contains no engine pointers. */
typedef struct {
    DWORD format, reserved;
    ULONGLONG sent;
    char path[96], area[16];
    Matrix matrix;
    CatLook look;
} Pose;
_Static_assert(offsetof(Pose, matrix) == 128 && offsetof(Pose, look) == 192 && sizeof(Pose) == 216,
               "unexpected pose record layout");

#define POSE_PREFIX "Z:\\coop-pair\\p"
static char outgoing[] = POSE_PREFIX "1.pose";
static char temporary[] = POSE_PREFIX "1.tmp";
static char incoming[] = POSE_PREFIX "2.pose";
static const DWORD format = 0x32544943;
static DWORD last_poll;
static Pose samples[2];
static unsigned int latest_index;

_Bool pose_init(void)
{
    char slot[2];
    if (GetEnvironmentVariableA("CITH_PEER_SLOT", slot, sizeof(slot)) != 1 ||
        (slot[0] != '1' && slot[0] != '2')) return 0;
    outgoing[sizeof(POSE_PREFIX) - 1] = temporary[sizeof(POSE_PREFIX) - 1] = slot[0];
    incoming[sizeof(POSE_PREFIX) - 1] = slot[0] == '1' ? '2' : '1';
    return 1;
}

static _Bool copy_key(char *dst, unsigned int size, const char *src)
{
    if (!src || !*src) return 0;
    for (unsigned int i = 0; i < size; ++i) {
        dst[i] = src[i];
        if (!src[i]) return 1;
    }
    return 0;
}

static _Bool same_key(const char *a, const char *b, unsigned int size)
{
    if (!b) return 0;
    for (unsigned int i = 0; i < size; ++i) {
        if (a[i] != b[i]) return 0;
        if (!a[i]) return i != 0;
    }
    return 0;
}

static void publish(const Pose *pose)
{
    DWORD n;
    HANDLE file = CreateFileA(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    BOOL ok = WriteFile(file, pose, sizeof(*pose), &n, NULL);
    CloseHandle(file);
    if (ok && n == sizeof(*pose)) MoveFileExA(temporary, outgoing, MOVEFILE_REPLACE_EXISTING);
}

static void read_peer(void)
{
    Pose *sample = &samples[1 - latest_index];
    DWORD n;
    HANDLE file = CreateFileA(incoming, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    BOOL ok = GetFileSize(file, NULL) == sizeof(*sample) &&
              ReadFile(file, sample, sizeof(*sample), &n, NULL) && n == sizeof(*sample);
    CloseHandle(file);
    const CatLook *look = &sample->look;
    if (!ok || sample->format != format || sample->reserved ||
        look->body >= CAT_BODY_CLIP_COUNT || look->umbrella >= CAT_UMBRELLA_CLIP_COUNT ||
        (look->flags & ~(CAT_BODY_VISIBLE | CAT_UMBRELLA_VISIBLE)) ||
        (look->body_phase > CAT_PHASE_END && look->body_phase != CAT_PHASE_UNKNOWN) ||
        (look->umbrella_phase > CAT_PHASE_END && look->umbrella_phase != CAT_PHASE_UNKNOWN)) return;
    for (unsigned int i = 0; i < 16; ++i) {
        float value = sample->matrix.values[i];
        if (!(value > -1e8f && value < 1e8f)) return;
    }
    latest_index = 1 - latest_index;
}

_Bool pose_exchange(const char *path, const char *area, const Matrix *local, const CatLook *look,
                    Matrix *remote, CatLook *remote_look)
{
    FILETIME time;
    GetSystemTimeAsFileTime(&time);
    ULONGLONG now = ((ULONGLONG)time.dwHighDateTime << 32) | time.dwLowDateTime;
    DWORD tick = GetTickCount();
    if (tick - last_poll >= 50) {
        Pose sample = {0};
        last_poll = tick;
        if (copy_key(sample.path, sizeof(sample.path), path) &&
            copy_key(sample.area, sizeof(sample.area), area)) {
            sample.format = format;
            sample.sent = now;
            sample.matrix = *local;
            sample.look = *look;
            publish(&sample);
        }
        read_peer();
    }
    const Pose *latest = &samples[latest_index];
    /* A peer can replace the file between our clock read and opening it. */
    if (latest->sent > now + 500000ULL || (latest->sent <= now && now - latest->sent > 30000000ULL) ||
        !same_key(latest->path, path, sizeof(latest->path)) ||
        !same_key(latest->area, area, sizeof(latest->area))) return 0;
    *remote = latest->matrix;
    *remote_look = latest->look;
    return 1;
}
