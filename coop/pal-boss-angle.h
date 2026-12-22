#ifndef PAL_BOSS_ANGLE_H
#define PAL_BOSS_ANGLE_H

#include <math.h>
#include <stdbool.h>

typedef struct {
    double elapsed, travelled;
    float distance, speed, velocity;
    bool braking;
} BossAngleCorrection;

static const double boss_angle_rise_area = .22271729993669678;

static inline float boss_angle_wrap(float angle)
{
    return remainderf(angle, 6.28318530718f);
}

static inline double boss_angle_rise(double t, double *area)
{
    /* Integral of smoothstep(expm1(3.5*t) / expm1(3.5)). */
    const double k = 3.5, d = 32.11545195869231;
    const double a = 3. / (d * d), b = 2. / (d * d * d);
    const double u = expm1(k * t) / d;
    *area = (a + b) * t - (2. * a + 3. * b) * (d * u) / k
            + (a + 3. * b) * expm1(2. * k * t) / (2. * k)
            - b * expm1(3. * k * t) / (3. * k);
    return u * u * (3. - 2. * u);
}

static inline double boss_angle_fall(double t, double *area)
{
    *area = t - t * t * t * (1. - .5 * t);
    return 1. - t * t * (3. - 2. * t);
}

/* The integrals size each ramp to exactly a quarter of the correction distance.
 * A distance-driven speed of zero could neither start nor finish on its own. */
static inline float boss_angle_step(BossAngleCorrection *c, float error, float native_speed,
                                    bool tracking, float dt)
{
    const float acceleration = 7.f, deadband = .06f;
    const float rate = fabsf(native_speed);
    if (!isfinite(rate) || rate < .001f) {
        *c = (BossAngleCorrection){0};
        return 0.f;
    }
    // Slow an early replica without ever cancelling its stock turn.
    const float opposing_limit = rate * .65f;
    if (!c->speed) {
        const float distance = fabsf(error);
        if (!tracking || distance < deadband) return 0.f;
        const float budget = error * native_speed < 0.f ? opposing_limit : rate;
        const float limit = fminf(budget, sqrtf(acceleration * distance / 3.f));
        *c = (BossAngleCorrection){.distance = distance, .speed = copysignf(limit, error)};
    } else if (!c->braking) {
        const float remaining = c->distance - (float)fabs(c->travelled);
        /* Don't change direction for noise around an ambiguous half-turn, but
         * brake for a real reversal instead of taking the long way around. */
        const bool antipodal = remaining > 2.98f && fabsf(error) > 2.98f;
        if (!tracking || (!antipodal && copysignf(1.f, c->speed) * error < -deadband)) {
            *c = (BossAngleCorrection){.speed = c->velocity, .braking = true};
            if (!c->speed) return 0.f;
        }
    }

    /* Some stock phases change their turn rate while a correction is active. */
    const float budget = c->speed * native_speed < 0.f ? opposing_limit : rate;
    const double pace = fmin(1., budget / fabs(c->speed));
    c->elapsed += dt * pace;
    const double speed = c->speed, quarter = c->distance * .25;
    const double cruise = 2. * quarter / fabs(speed);
    const double rise = quarter / (fabs(speed) * boss_angle_rise_area);
    const double fall = c->braking ? 1.5 * fabs(speed) / acceleration : cruise;
    double position, area, scale;
    const bool finished = c->elapsed >= rise + cruise + fall;
    if (finished) {
        position = c->braking ? .5 * speed * fall : copysign(c->distance, speed);
        scale = 0.;
    } else if (c->elapsed < rise) {
        scale = boss_angle_rise(c->elapsed / rise, &area);
        position = speed * rise * area;
    } else if (c->elapsed < rise + cruise) {
        scale = 1.;
        position = copysign(quarter, speed) + speed * (c->elapsed - rise);
    } else {
        scale = boss_angle_fall((c->elapsed - rise - cruise) / fall, &area);
        position = copysign(3. * quarter, speed) + speed * fall * area;
    }
    const float step = (float)(position - c->travelled);
    c->travelled = position;
    c->velocity = (float)(speed * scale * pace);
    if (finished) *c = (BossAngleCorrection){0};
    return step;
}

static inline double boss_angle_time_curve(double p, double *area)
{
    double part;
    if (p < .25) {
        const double scale = boss_angle_rise(4. * p, &part);
        *area = .25 * part;
        return scale;
    }
    if (p < .75) {
        *area = .25 * boss_angle_rise_area + p - .25;
        return 1.;
    }
    const double scale = boss_angle_fall(4. * (p - .75), &part);
    *area = .25 * boss_angle_rise_area + .5 + .25 * part;
    return scale;
}

/* Follow the 1x -> 2x -> 1x time curve in the stock turn direction, even across a half turn. */
static inline float boss_angle_follow_turn(BossAngleCorrection *c, float error, float native_speed,
                                           bool tracking, float dt, float time_left)
{
    const float deadband = .06f;
    const double gain = .5 + .25 * (boss_angle_rise_area + .5);
    const float rate = fabsf(native_speed), direction = copysignf(1.f, native_speed);
    tracking = tracking && rate >= .001f;
    if (!c->speed) {
        if (!tracking || fabsf(error) < deadband) return 0.f;
        const float gap = direction * error;
        const float distance = gap < 0.f ? gap + 6.28318530718f : gap;
        /* Bound the acceleration of the steep exponential ramp for small corrections. */
        const float speed = fminf(rate, sqrtf(7.f * distance / (float)(4. * gain * 3.257)));
        const double duration = distance / (speed * gain);
        if (gap < 0.f && time_left < duration) {
            double area;
            boss_angle_time_curve(fmaxf(time_left, 0.f) / duration, &area);
            const float final_gap = boss_angle_wrap(distance - (float)(speed * duration * area));
            /* Don't start a lap for small lead or jitter that would end farther away. */
            if (fabsf(final_gap) > -gap - deadband) return 0.f;
        }
        *c = (BossAngleCorrection){.distance = distance, .speed = direction * speed};
    } else if (!c->braking) {
        const float remaining = c->distance - (float)fabs(c->travelled);
        const float planned_gap = remaining + boss_angle_wrap(direction * error - remaining);
        if (!tracking || c->speed * direction < 0.f || planned_gap < -deadband)
            *c = (BossAngleCorrection){.speed = c->velocity, .braking = true};
    }
    if (!c->speed) return 0.f;
    if (c->braking) return boss_angle_step(c, 0.f, native_speed, false, dt);

    const double pace = fmin(1., rate / fabs(c->speed));
    const double duration = c->distance / (fabs(c->speed) * gain);
    c->elapsed += dt * pace;
    const double p = c->elapsed / duration;
    double area;
    if (p >= 1.) {
        const float step = copysignf(c->distance, c->speed) - (float)c->travelled;
        *c = (BossAngleCorrection){0};
        return step;
    }
    const double scale = boss_angle_time_curve(p, &area);
    const double position = c->speed * duration * area;
    const float step = (float)(position - c->travelled);
    c->travelled = position;
    c->velocity = (float)(c->speed * scale * pace);
    return step;
}

#endif
