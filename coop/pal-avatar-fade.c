#include "pal-avatar-fade.h"
#include "pal-motion.h"
#include "pal-platform.h"
#include "pal-player.h"

#include <string.h>

typedef struct { float x, y, rx, ry, z; } Bounds;
typedef struct {
    float fade[PAL_PLAYER_SEATS + 1];
    unsigned seen, previous;
} Track;

static PAL_TLS struct {
    Track peer, carry;
    Bounds local;
    float camera[16], elapsed;
    uint64_t time;
    uint32_t level, room;
} frame;

static void view_point(const float p[3], float y_offset, float out[3])
{
    const float *m = frame.camera;
    for (unsigned i = 0; i < 3; ++i)
        out[i] = p[0] * m[i] + (p[1] + y_offset) * m[4 + i] + p[2] * m[8 + i] + m[12 + i];
}

/* Camera x/z and y/z are proportional to screen coordinates, with the same focal scale for both actors. */
static Bounds cat_bounds(const float p[3])
{
    float body[3], feet[3], hat[3];
    view_point(p, 1150.f, body);
    view_point(p, 200.f, feet);
    view_point(p, 2400.f, hat);
    if (!(body[2] > 100.f && feet[2] > 100.f && hat[2] > 100.f)) return (Bounds){0};
    const float dx = hat[0] / hat[2] - feet[0] / feet[2];
    const float dy = hat[1] / hat[2] - feet[1] / feet[2];
    return (Bounds){body[0] / body[2], body[1] / body[2],
                    780.f / body[2] + fabsf(dx) * .5f,
                    fmaxf(720.f / body[2], fabsf(dy) * .5f), body[2]};
}

static float smooth(float low, float high, float value)
{
    const float t = fmaxf(0.f, fminf(1.f, (value - low) / (high - low)));
    return t * t * (3.f - 2.f * t);
}

static float overlap(Bounds peer)
{
    const Bounds local = frame.local;
    if (!local.z || !peer.z) return 0.f;
    const float x = (peer.x - local.x) / (peer.rx + local.rx);
    const float y = (peer.y - local.y) / (peer.ry + local.ry);
    const float z = peer.z - local.z;
    const float d2 = x * x + y * y;
    if (!isfinite(d2) || !isfinite(z)) return 0.f;
    return (1.f - smooth(.16f, 1.10f, d2)) * (1.f - smooth(450.f, 2500.f, z)) *
           (1.f - smooth(2800.f, 5400.f, -z));
}

void pal_avatar_fade_begin(uint32_t level, uint32_t room, const float camera[16],
                           const float local[3], uint64_t now_ms)
{
    if (frame.level != level || frame.room != room || !local || !camera ||
        now_ms < frame.time || now_ms - frame.time > 500u) {
        frame.peer = (Track){0};
        frame.carry = (Track){0};
    }
    frame.elapsed = frame.time && now_ms >= frame.time
        ? fminf((float)(now_ms - frame.time) * .001f, .05f) : .016f;
    frame.time = now_ms;
    frame.level = level;
    frame.room = room;
    frame.peer.previous = frame.peer.seen;
    frame.carry.previous = frame.carry.seen;
    frame.peer.seen = frame.carry.seen = 0;
    frame.local = (Bounds){0};
    if (local && camera) {
        memcpy(frame.camera, camera, sizeof frame.camera);
        frame.local = cat_bounds(local);
    }
}

static void update(Track *track, unsigned seat, Bounds bounds)
{
    if (!seat || seat > PAL_PLAYER_SEATS || !frame.local.z || (track->seen & (1u << seat))) return;
    const unsigned bit = 1u << seat;
    const float target = .57f * overlap(bounds);
    float fade = (track->previous & bit) ? track->fade[seat] : 0.f;
    fade += (target - fade) * pal_motion_weight(frame.elapsed, target > fade ? .065f : .115f);
    track->fade[seat] = fade < .004f ? 0.f : fade;
    track->seen |= bit;
}

void pal_avatar_fade_peer(unsigned seat, const float position[3])
{
    if (frame.local.z) update(&frame.peer, seat, cat_bounds(position));
}

void pal_avatar_fade_carry(unsigned seat, const float view[3], float radius)
{
    if (!isfinite(radius) || !(radius > 0.f) || !(view[2] > 100.f)) return;
    const float r = radius / view[2];
    update(&frame.carry, seat, (Bounds){view[0] / view[2], view[1] / view[2], r, r, view[2]});
}

static float opacity(const Track *track, unsigned seat)
{
    return seat && seat <= PAL_PLAYER_SEATS && (track->seen & (1u << seat)) ? 1.f - track->fade[seat] : 1.f;
}

float pal_avatar_opacity(unsigned seat) { return opacity(&frame.peer, seat); }
float pal_avatar_carry_opacity(unsigned seat) { return opacity(&frame.carry, seat); }

uint32_t pal_avatar_fade_argb(uint32_t color, float opacity)
{
    if (opacity >= 1.f) return color;
    const uint32_t alpha = (uint32_t)((color >> 24) * opacity + .5f);
    return (color & 0xFFFFFFu) | (alpha << 24);
}
