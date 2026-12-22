#ifndef CITH_VISUAL_H
#define CITH_VISUAL_H
#include <stdint.h>

typedef struct { float x, y, z; } Vec3;
typedef struct { float values[16]; } Matrix;

enum {
    CAT_BODY_CLIP_COUNT = 27,
    CAT_UMBRELLA_CLOSED = 0, CAT_UMBRELLA_OPEN, CAT_UMBRELLA_CLOSE,
    CAT_UMBRELLA_FALL, CAT_UMBRELLA_FALL_IDLE, CAT_UMBRELLA_CLIP_COUNT,
    CAT_BODY_VISIBLE = 1,
    CAT_UMBRELLA_VISIBLE = 2,
    CAT_PHASE_END = 65535,
};
#define CAT_PHASE_UNKNOWN UINT32_MAX

typedef struct {
    uint32_t body, body_phase, body_epoch, umbrella, umbrella_phase, flags;
} CatLook;

void visual_init(HMODULE game, HMODULE engine, HMODULE core, void (*log)(const char *));
void visual_tick(void *level, void *cat, const char *path, const char *area);
void visual_leave(void);

_Bool pose_init(void);
_Bool pose_exchange(const char *path, const char *area, const Matrix *local, const CatLook *look,
                    Matrix *remote, CatLook *remote_look);

#endif
