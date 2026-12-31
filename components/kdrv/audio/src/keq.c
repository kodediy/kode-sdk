/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file keq.c
 * @brief The speaker's equalizer: six filters and a look-ahead limiter.
 */
#include <math.h>
#include <string.h>

#include "keq.h"

/** @brief Full scale of a 16-bit sample. */
#define FULL        32768.0f
/** @brief The limiter's ceiling, as a fraction of full scale. */
#define CEILING     0.98f
/** @brief What the filtered sound is raised by before the limiter: 4 dB. The
 *         filters alone cost a voice 9 dB of loudness. */
#define MAKEUP      1.585f
/** @brief How fast the gain rises back: 1 / (80 ms at 48 kHz). */
#define RISE        (1.0f / 3840.0f)

/** @brief One second-order filter: b0, b1, b2, a1, a2, with a0 at 1. */
typedef struct {
    float b0;
    float b1;
    float b2;
    float a1;
    float a2;
} stage_t;

/* Designed for this speaker in this case, at 48 kHz. */
static const stage_t k_stage[KEQ_STAGES] = {
    /* High-pass, 280 Hz, Q 0.8: below it the speaker moves and is not heard. */
    { 0.97728217f, -1.9545643f, 0.97728217f, -1.9539078f, 0.95522091f },
    /* +7.2 dB at 507 Hz, Q 0.4 */
    { 1.0671225f, -1.8926491f, 0.82970958f, -1.8926491f, 0.89683205f },
    /* -8.7 dB at 1271 Hz, Q 2.8 */
    { 0.97098096f, -1.8817281f, 0.93709463f, -1.8817281f, 0.90807559f },
    /* -6.9 dB at 1597 Hz, Q 2.1 */
    { 0.96232513f, -1.8216658f, 0.89986751f, -1.8216658f, 0.86219264f },
    /* -9.0 dB at 7422 Hz, Q 1.3 */
    { 0.7807115f, -0.74425876f, 0.53885186f, -0.74425876f, 0.31956336f },
    /* High shelf, +2.1 dB from 8993 Hz */
    { 1.1585761f, -0.61084058f, 0.25110388f, -0.39596021f, 0.19479958f },
};

/** @brief One sample through every filter. @return It, equalized. */
static float filter(keq_t *q, float x)
{
    for ( size_t s = 0U; KEQ_STAGES > s; ++s )
    {
        stage_t const *const c = &k_stage[s];
        float *const         m = q->mem[s];
        float const          y = (c->b0 * x) + m[0];

        m[0] = ((c->b1 * x) - (c->a1 * y)) + m[1];
        m[1] = (c->b2 * x) - (c->a2 * y);
        x = y;
    }
    return x;
}

/**
 * @brief The gain one sample asks for: at once down, held, slowly back up.
 *
 * Held for as long as the sample takes to come out, so every gain averaged
 * over it is low enough for it.
 *
 * @param q The equalizer.
 * @param x The sample, filtered.
 * @return 0 .. 1.
 */
static float gain_for(keq_t *q, float x)
{
    float const high = fabsf(x);
    float const need = (CEILING < high) ? (CEILING / high) : 1.0f;

    if ( 0U < q->hold )
    {
        --q->hold;
    }
    else
    {
        q->now += (1.0f - q->now) * RISE;
    }
    if ( need <= q->now )
    {
        q->now  = need;
        q->hold = KEQ_LOOK_FRAMES;
    }
    return q->now;
}

void keq_reset(keq_t *q)
{
    (void)memset(q, 0, sizeof(*q));
    q->now = 1.0f;
    for ( size_t i = 0U; KEQ_LOOK_FRAMES > i; ++i )
    {
        q->gain[i] = 1.0f;
    }
}

void keq_run(keq_t *q, int16_t *frames, size_t n)
{
    float sum = 0.0f;

    /* Added up afresh each call, so rounding never piles up in it. */
    for ( size_t i = 0U; KEQ_LOOK_FRAMES > i; ++i )
    {
        sum += q->gain[i];
    }
    for ( size_t f = 0U; n > f; ++f )
    {
        float const x = filter(q, ((float)frames[f] / FULL) * MAKEUP);
        float const g = gain_for(q, x);
        float       y;

        sum += g - q->gain[q->at];
        q->gain[q->at] = g;
        q->late[q->at] = x;
        q->at = (q->at + 1U) % KEQ_LOOK_FRAMES;

        /* The oldest one, at the mean of the gains asked for since. */
        y = q->late[q->at] * (sum / (float)KEQ_LOOK_FRAMES) * FULL;
        if ( (float)KEQ_PEAK_MAX < y )
        {
            y = (float)KEQ_PEAK_MAX;
        }
        else if ( -(float)KEQ_PEAK_MAX > y )
        {
            y = -(float)KEQ_PEAK_MAX;
        }
        else
        {
            /* the limiter kept it under */
        }
        frames[f] = (int16_t)lrintf(y);
    }
}
