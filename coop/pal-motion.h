#ifndef CITH_PAL_MOTION_H
#define CITH_PAL_MOTION_H

#include <math.h>
#include <stdbool.h>

enum { PAL_MOTION_WORLD_CUTOFF = 120000 };

static inline bool pal_motion_within(const float a[3], const float b[3], float distance)
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z <= distance * distance;
}
static inline float pal_motion_weight(float elapsed, float response)
{
    return -expm1f(-elapsed / response);
}

static inline void pal_motion_blend_xyz(float current[3], const float target[3], float weight)
{
    for (unsigned i = 0; i < 3; ++i) current[i] += weight * (target[i] - current[i]);
}

static inline float pal_motion_yaw(const float matrix[16])
{
    /* If the forward axis points straight up or down, use the right axis. */
    if (fabsf(matrix[8]) + fabsf(matrix[10]) < 1e-5f)
        return atan2f(-matrix[2], matrix[0]);
    return atan2f(matrix[8], matrix[10]);
}

static inline void pal_motion_rotate_yaw(float matrix[16], float angle)
{
    if (angle == 0.f) return;
    const float c = cosf(angle), s = sinf(angle);
    for (unsigned i = 0; i < 12; i += 4) {
        const float x = matrix[i], z = matrix[i + 2];
        matrix[i] = c * x + s * z;
        matrix[i + 2] = c * z - s * x;
    }
}

static inline void pal_motion_rebase_rigid(float out[16], const float part[16],
                                          const float from[16], const float to[16])
{
    /* Convert world-space rows into the old body's basis, then back through the new one. */
    for (unsigned row = 0; row < 4; ++row) {
        const unsigned base = 4 * row;
        const bool position = row == 3;
        float local[3] = {0};
        for (unsigned k = 0; k < 3; ++k)
            for (unsigned i = 0; i < 3; ++i)
                local[k] += (part[base + i] - (position ? from[12 + i] : 0.f)) * from[4 * k + i];
        for (unsigned axis = 0; axis < 3; ++axis) {
            float value = position ? to[12 + axis] : 0.f;
            for (unsigned k = 0; k < 3; ++k) value += local[k] * to[4 * k + axis];
            out[base + axis] = value;
        }
        out[base + 3] = part[base + 3];
    }
}

static inline void pal_motion_velocity(float speed[3], const float from[3], const float to[3], float dt)
{
    for (unsigned i = 0; i < 3; ++i) speed[i] = (to[i] - from[i]) / dt;
}

static inline void pal_motion_coast(float position[3], const float speed[3], float dt,
                                    float downward, float floor, float horizontal_limit, float vertical_limit)
{
    const float distance = hypotf(speed[0], speed[2]) * dt;
    const float horizontal_dt = distance > horizontal_limit ? dt * horizontal_limit / distance : dt;
    position[0] += speed[0] * horizontal_dt;
    position[2] += speed[2] * horizontal_dt;
    const float dy = speed[1] * dt - .5f * downward * dt * dt;
    position[1] = fmaxf(floor, position[1] + fminf(vertical_limit, fmaxf(-vertical_limit, dy)));
}

#endif
