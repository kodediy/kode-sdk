/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_spark.c
 * @brief Sparks and the shake.
 */
#include "kstage_spark.h"

#include <math.h>
#include <string.h>

#include "kstage_body.h"

#define SPARK_TURN      6.28318531f /**< Radians of a whole turn. */
#define SPARK_SPREAD    0.25f       /**< How much faster or slower each spark is than the speed, either way. */
#define SPARK_TILT      0.37f       /**< How far each burst turns its ring from the last, radians. */
#define SPARK_OPAQUE    255.0f      /**< A spark's opacity as it leaves. */
#define SHAKE_DOWN      0.5f        /**< A shake's reach down, a share of its reach across. */
#define SHAKE_WAYS      4U          /**< The knocks of a shake's pattern, which then starts again. */
#define SHAKE_DOWN_STEP 2U          /**< Down leans the other way every this many knocks. */
#define SHAKE_KNOCK_S   0.0333333f  /**< How long the stage leans one way: a knock, seconds. */
#define SHAKE_NUDGE     0.25f       /**< A share of a knock added before it is counted, so a frame
                                         that lands on a knock's edge counts the same at 30 and 60 fps. */

void kstage_sparks_init(kstage_sparks_t *p)
{
    (void)memset(p, 0, sizeof(*p));
}

uint32_t kstage_sparks_burst(kstage_sparks_t *p, float x, float y, uint32_t rgb)
{
    uint32_t const turn   = p->bursts % KSTAGE_BURST_SPARKS;
    uint32_t       thrown = 0U;
    const float    tilt   = SPARK_TILT * (float)turn;

    for ( uint32_t i = 0U; (i < KSTAGE_SPARKS_MAX) && (thrown < KSTAGE_BURST_SPARKS); i++ )
    {
        kstage_spark_t *const k = &p->spark[i];

        if ( 0.0f >= k->life )
        {
            const float a = tilt + ((SPARK_TURN * (float)thrown) / (float)KSTAGE_BURST_SPARKS);
            /* Every other spark is a little faster, the rest a little slower: the ring breaks up. */
            float pace = 1.0f - SPARK_SPREAD;

            if ( 0U != (thrown & 1U) )
            {
                pace = 1.0f + SPARK_SPREAD;
            }
            k->x    = x;
            k->y    = y;
            k->vx   = cosf(a) * KSTAGE_SPARK_SPEED * pace;
            k->vy   = sinf(a) * KSTAGE_SPARK_SPEED * pace;
            k->life = KSTAGE_SPARK_LIFE_S;
            k->rgb  = rgb;
            thrown++;
        }
    }
    p->bursts++;
    return thrown;
}

void kstage_shake_start(kstage_sparks_t *p)
{
    p->shake = KSTAGE_SHAKE_S;
}

bool kstage_sparks_step(kstage_sparks_t *p, float s)
{
    const float dt   = fminf(fmaxf(s, 0.0f), KSTAGE_STEP_MAX_S);
    const float slow = fmaxf(1.0f - (KSTAGE_SPARK_DRAG * dt), 0.0f);

    for ( uint32_t i = 0U; i < KSTAGE_SPARKS_MAX; i++ )
    {
        kstage_spark_t *const k = &p->spark[i];

        if ( 0.0f < k->life )
        {
            k->x    += k->vx * dt;
            k->y    += k->vy * dt;
            k->vx   *= slow;
            k->vy   *= slow;
            k->life  = fmaxf(k->life - dt, 0.0f);
        }
    }
    if ( 0.0f < p->shake )
    {
        p->shake = fmaxf(p->shake - dt, 0.0f);
    }
    return kstage_sparks_live(p);
}

bool kstage_sparks_live(const kstage_sparks_t *p)
{
    bool live = (0.0f < p->shake);

    for ( uint32_t i = 0U; (i < KSTAGE_SPARKS_MAX) && !live; i++ )
    {
        live = (0.0f < p->spark[i].life);
    }
    return live;
}

float kstage_spark_radius(const kstage_spark_t *k)
{
    return KSTAGE_SPARK_R * (fmaxf(k->life, 0.0f) / KSTAGE_SPARK_LIFE_S);
}

uint8_t kstage_spark_opacity(const kstage_spark_t *k)
{
    const float a = SPARK_OPAQUE * (fmaxf(k->life, 0.0f) / KSTAGE_SPARK_LIFE_S);

    return (uint8_t)fminf(a, SPARK_OPAQUE);
}

void kstage_shake_at(const kstage_sparks_t *p, float *dx, float *dy)
{
    *dx = 0.0f;
    *dy = 0.0f;
    if ( 0.0f < p->shake )
    {
        const float    reach  = KSTAGE_SHAKE_PX * (p->shake / KSTAGE_SHAKE_S);
        const float    gone   = fmaxf(KSTAGE_SHAKE_S - p->shake, 0.0f);
        /* Which way it leans comes from the time it has shaken, not the steps: the same at any frame rate. */
        const uint32_t knocks = (uint32_t)floorf((gone / SHAKE_KNOCK_S) + SHAKE_NUDGE);
        const uint32_t way    = knocks % SHAKE_WAYS;

        *dx = reach;
        if ( 0U != (way & 1U) )
        {
            *dx = -reach;
        }
        *dy = reach * SHAKE_DOWN;
        if ( (way / SHAKE_DOWN_STEP) != 0U )
        {
            *dy = -*dy;
        }
    }
}
