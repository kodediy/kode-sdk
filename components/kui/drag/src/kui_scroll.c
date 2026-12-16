/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_scroll.c
 * @brief The scroller's rules: the elastic ends, the throw that slows each refresh and the spring back.
 */
#include "kui_scroll.h"

#include <float.h>
#include <math.h>
#include <stddef.h>

#define SCROLL_US_PER_MS 1000U   /**< Microseconds in a millisecond. */
#define SCROLL_MS_PER_S  1000.0F /**< Milliseconds in a second. */
#define SCROLL_PERCENT   100.0F  /**< A whole, in percent. */

/**
 * @brief A max as the axis keeps it.
 *
 * The test is written so that a NaN fails it and is 0, like a negative or an infinity.
 *
 * @param max The farthest asked for, in pixels.
 * @return max, or 0.
 */
static float scroll_max(float max)
{
    if ( !((max > 0.0F) && (max <= FLT_MAX)) )
    {
        return 0.0F;
    }
    return max;
}

/**
 * @brief Where the content shows for an offset the finger's travel alone gives.
 *
 * Between the ends it is the offset; past one, the end plus the part past it
 * over KUI_SCROLL_ELASTIC_DIV.
 *
 * @param s   The axis.
 * @param raw The offset the finger's travel gives, in pixels.
 * @return The content's offset, in pixels.
 */
static float scroll_elastic(const kui_scroll_t *s, float raw)
{
    if ( raw < 0.0F )
    {
        return raw / (float)KUI_SCROLL_ELASTIC_DIV;
    }
    if ( raw > s->max )
    {
        return s->max + ((raw - s->max) / (float)KUI_SCROLL_ELASTIC_DIV);
    }
    return raw;
}

/**
 * @brief scroll_elastic() undone: the offset the finger's travel alone gives for where the content shows.
 *
 * @param s   The axis.
 * @param pos The content's offset, in pixels.
 * @return The offset the finger's travel gives, in pixels.
 */
static float scroll_raw(const kui_scroll_t *s, float pos)
{
    if ( pos < 0.0F )
    {
        return pos * (float)KUI_SCROLL_ELASTIC_DIV;
    }
    if ( pos > s->max )
    {
        return s->max + ((pos - s->max) * (float)KUI_SCROLL_ELASTIC_DIV);
    }
    return pos;
}

/**
 * @brief Keeps an offset between the two ends.
 *
 * @param s   The axis.
 * @param pos The offset, in pixels.
 * @return pos, or the end it passed.
 */
static float scroll_clamp(const kui_scroll_t *s, float pos)
{
    if ( pos < 0.0F )
    {
        return 0.0F;
    }
    if ( pos > s->max )
    {
        return s->max;
    }
    return pos;
}

/**
 * @brief Starts the spring toward the nearest point between the ends, from where the content is.
 *
 * @param s    The axis.
 * @param v    The speed it starts with, in pixels per millisecond.
 * @param t_ms The clock the spring starts at.
 */
static void scroll_settle(kui_scroll_t *s, float v, uint32_t t_ms)
{
    kui_spring_start(&s->spring, s->pos, v, scroll_clamp(s, s->pos), KUI_DRAG_SPRING_MS, KUI_SPRING_CRITICAL, t_ms);
    s->vel = 0.0F;
    s->phase = KUI_SCROLL_SETTLE;
}

/**
 * @brief Applies every refresh of a throw due by t_ms.
 *
 * The refresh that takes it past an end starts the spring at its own time,
 * the throw's start plus the refreshes applied, not at t_ms.
 *
 * @param s    The axis, thrown.
 * @param t_ms The clock now.
 */
static void scroll_throw_to(kui_scroll_t *s, uint32_t t_ms)
{
    uint64_t const age_us = (uint64_t)kui_age_ms(s->throw_t0, t_ms) * (uint64_t)SCROLL_US_PER_MS;
    uint64_t const due = age_us / (uint64_t)KBSP_LCD_FRAME_US;
    float const keep = (SCROLL_PERCENT - (float)KUI_SCROLL_THROW_PCT) / SCROLL_PERCENT;
    float const frame_ms = (float)KBSP_LCD_FRAME_US / (float)SCROLL_US_PER_MS;

    while ( (KUI_SCROLL_THROW == s->phase) && ((uint64_t)s->frames < due) )
    {
        float const v = s->vel * keep;
        float const d = v * frame_ms;

        s->frames++;
        if ( fabsf(d) < KUI_SCROLL_THROW_STOP_PX )
        {
            s->vel = 0.0F;
            s->phase = KUI_SCROLL_IDLE;
        }
        else
        {
            s->vel = v;
            s->pos += d;
            if ( (s->pos < 0.0F) || (s->pos > s->max) )
            {
                uint64_t const at_us = (uint64_t)s->frames * (uint64_t)KBSP_LCD_FRAME_US;

                scroll_settle(s, v, s->throw_t0 + (uint32_t)(at_us / (uint64_t)SCROLL_US_PER_MS));
            }
        }
    }
}

/**
 * @brief Moves a settling axis to where the spring has it at t_ms, landing it when the spring is done.
 *
 * @param s    The axis, settling.
 * @param t_ms The clock now.
 */
static void scroll_settle_to(kui_scroll_t *s, uint32_t t_ms)
{
    float pos = 0.0F;
    bool const late = (kui_age_ms(s->spring.t0, t_ms) >= KUI_DRAG_LAND_MAX_MS);
    bool const rested = kui_spring_rested(&s->spring, t_ms, KUI_DRAG_REST_PX, KUI_DRAG_REST_SPEED_PX_MS);

    kui_spring_at(&s->spring, t_ms, &pos, NULL);
    s->pos = pos;
    if ( late || rested )
    {
        s->pos = s->spring.target;
        s->phase = KUI_SCROLL_IDLE;
    }
}

/**
 * @brief Counts the finger's travel from here: the grab moves to the finger's latest position.
 *
 * @param s The axis.
 */
static void scroll_anchor(kui_scroll_t *s)
{
    s->grab_raw = scroll_raw(s, s->pos);
    s->grab_y = s->last_y;
}

void kui_scroll_init(kui_scroll_t *s, float max)
{
    if ( NULL == s )
    {
        return;
    }
    s->pos = 0.0F;
    s->max = scroll_max(max);
    s->vel = 0.0F;
    kui_spring_start(&s->spring, 0.0F, 0.0F, 0.0F, KUI_DRAG_SPRING_MS, KUI_SPRING_CRITICAL, 0U);
    s->phase = KUI_SCROLL_IDLE;
    s->grab_raw = 0.0F;
    s->grab_y = 0;
    s->last_y = 0;
    s->throw_t0 = 0U;
    s->frames = 0U;
    kui_drag_init(&s->finger, 0);
}

void kui_scroll_set_max(kui_scroll_t *s, float max, uint32_t t_ms)
{
    if ( NULL == s )
    {
        return;
    }
    s->max = scroll_max(max);
    if ( KUI_SCROLL_SETTLE == s->phase )
    {
        kui_spring_at(&s->spring, t_ms, &s->pos, NULL);
        s->vel = 0.0F;
        s->phase = KUI_SCROLL_IDLE;
    }
    if ( (KUI_SCROLL_THROW == s->phase) && (s->max <= 0.0F) )
    {
        s->vel = 0.0F;
        s->phase = KUI_SCROLL_IDLE;
    }
    s->pos = scroll_clamp(s, s->pos);
    if ( KUI_SCROLL_FOLLOW == s->phase )
    {
        scroll_anchor(s);
    }
}

void kui_scroll_grab(kui_scroll_t *s, int32_t y, uint32_t t_ms)
{
    if ( NULL == s )
    {
        return;
    }
    if ( KUI_SCROLL_THROW == s->phase )
    {
        scroll_throw_to(s, t_ms);
    }
    if ( KUI_SCROLL_SETTLE == s->phase )
    {
        kui_spring_at(&s->spring, t_ms, &s->pos, NULL);
    }
    s->vel = 0.0F;
    s->phase = KUI_SCROLL_FOLLOW;
    s->last_y = y;
    scroll_anchor(s);
    kui_drag_grab(&s->finger, y, t_ms);
}

void kui_scroll_follow(kui_scroll_t *s, int32_t y, uint32_t t_ms)
{
    if ( (NULL == s) || (KUI_SCROLL_FOLLOW != s->phase) )
    {
        return;
    }
    s->last_y = y;
    kui_drag_follow(&s->finger, y, t_ms);
    if ( s->max > 0.0F )
    {
        int32_t const moved = s->grab_y - y;

        s->pos = scroll_elastic(s, s->grab_raw + (float)moved);
    }
    else
    {
        s->pos = 0.0F;
    }
}

void kui_scroll_release(kui_scroll_t *s, uint32_t t_ms)
{
    int32_t speed;

    if ( (NULL == s) || (KUI_SCROLL_FOLLOW != s->phase) )
    {
        return;
    }
    speed = kui_drag_speed_px_s(&s->finger, t_ms);
    if ( (s->pos < 0.0F) || (s->pos > s->max) )
    {
        scroll_settle(s, 0.0F, t_ms);
    }
    else if ( (s->max > 0.0F) && (0 != speed) )
    {
        /* A finger going up, its y falling, moves the content toward the far end. */
        s->vel = -(float)speed / SCROLL_MS_PER_S;
        if ( s->vel > KUI_SCROLL_THROW_MAX_PX_MS )
        {
            s->vel = KUI_SCROLL_THROW_MAX_PX_MS;
        }
        if ( s->vel < -KUI_SCROLL_THROW_MAX_PX_MS )
        {
            s->vel = -KUI_SCROLL_THROW_MAX_PX_MS;
        }
        s->throw_t0 = t_ms;
        s->frames = 0U;
        s->phase = KUI_SCROLL_THROW;
    }
    else
    {
        s->vel = 0.0F;
        s->phase = KUI_SCROLL_IDLE;
    }
}

bool kui_scroll_step(kui_scroll_t *s, uint32_t t_ms)
{
    if ( NULL == s )
    {
        return false;
    }
    if ( KUI_SCROLL_THROW == s->phase )
    {
        scroll_throw_to(s, t_ms);
        if ( KUI_SCROLL_SETTLE == s->phase )
        {
            scroll_settle_to(s, t_ms);
        }
        return true;
    }
    if ( KUI_SCROLL_SETTLE == s->phase )
    {
        scroll_settle_to(s, t_ms);
        return true;
    }
    return false;
}

float kui_scroll_pos(const kui_scroll_t *s)
{
    if ( NULL == s )
    {
        return 0.0F;
    }
    return s->pos;
}
