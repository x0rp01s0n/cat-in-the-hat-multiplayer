#ifndef CITH_PAL_CAMERA_H
#define CITH_PAL_CAMERA_H

#include <math.h>
#include <stdbool.h>
#include <string.h>

static inline bool pal_camera_valid(const float m[16])
{
    for (unsigned i = 0; i < 16; ++i)
        if (!(fabsf(m[i]) < 1e8f)) return false;
    const float det = m[0] * (m[5] * m[10] - m[6] * m[9]) -
                      m[1] * (m[4] * m[10] - m[6] * m[8]) +
                      m[2] * (m[4] * m[9] - m[5] * m[8]);
    return det > .5f && det < 1.5f;
}

static inline void pal_camera_quat(float q[4], const float m[16])
{
    const float trace = m[0] + m[5] + m[10];
    if (trace > 0) {
        const float s = sqrtf(1 + trace) * 2;
        q[0] = (m[9] - m[6]) / s;
        q[1] = (m[2] - m[8]) / s;
        q[2] = (m[4] - m[1]) / s;
        q[3] = s * .25f;
    } else {
        unsigned i = m[0] >= m[5] && m[0] >= m[10] ? 0 : (m[5] >= m[10] ? 1 : 2);
        unsigned j = (i + 1) % 3, k = (i + 2) % 3;
        const float s = sqrtf(1 + m[5 * i] - m[5 * j] - m[5 * k]) * 2;
        q[i] = s * .25f;
        q[j] = (m[4 * i + j] + m[4 * j + i]) / s;
        q[k] = (m[4 * i + k] + m[4 * k + i]) / s;
        q[3] = (m[4 * k + j] - m[4 * j + k]) / s;
    }
}

static inline float pal_camera_quat_dot(const float a[4], const float b[4])
{
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3];
}

static inline void pal_camera_quat_matrix(float out[16], const float q[4])
{
    const float s = 2.f / pal_camera_quat_dot(q, q);
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float m[16] = {
        1-s*(y*y+z*z), s*(x*y-z*w),   s*(x*z+y*w),   0,
        s*(x*y+z*w),   1-s*(x*x+z*z), s*(y*z-x*w),   0,
        s*(x*z-y*w),   s*(y*z+x*w),   1-s*(x*x+y*y), 0,
        0, 0, 0, 1,
    };
    memcpy(out, m, sizeof m);
}

static inline void pal_camera_blend(float out[16], const float from[16], const float to[16], float weight)
{
    float a[4], b[4];
    pal_camera_quat(a, from);
    pal_camera_quat(b, to);
    const float direction = pal_camera_quat_dot(a, b) < 0 ? -1.f : 1.f;
    for (unsigned i = 0; i < 4; ++i)
        a[i] = (1 - weight) * a[i] + weight * direction * b[i];
    float position[3];
    for (unsigned axis = 0; axis < 3; ++axis)
        position[axis] = from[12 + axis] + weight * (to[12 + axis] - from[12 + axis]);
    pal_camera_quat_matrix(out, a);
    memcpy(out + 12, position, sizeof position);
}

static inline void pal_camera_view(float view[16], const float world[16])
{
    memset(view, 0, 16 * sizeof(float));
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j < 3; ++j) view[4*i+j] = world[4*j+i];
    for (unsigned i = 0; i < 3; ++i)
        view[12+i] = -(world[12]*view[i] + world[13]*view[4+i] + world[14]*view[8+i]);
    view[15] = 1;
}

#endif
