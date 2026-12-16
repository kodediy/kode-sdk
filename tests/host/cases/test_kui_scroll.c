/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kui_scroll.c
 * @brief kui_scroll: one axis that follows a finger, throws, and springs back from past an end.
 */
#include <stdbool.h>
#include <stddef.h>
#include <math.h>
#include <stdint.h>

#include "unity.h"

#include "kbsp_board.h"
#include "kui_scroll.h"

/** The farthest a long list goes, in pixels. */
#define LONG_MAX_PX 10000.0F
/** The farthest a short list goes, in pixels. */
#define SHORT_MAX_PX 100.0F
/** Where the finger lands in every case. */
#define GRAB_Y 500
/** The step between two samples of a steady finger. */
#define SAMPLE_MS 10U
/** The finger's travel between two samples of a throw, in pixels. */
#define THROW_STEP_PX 20
/** Samples of a throw after the grab. */
#define THROW_SAMPLES 5U
/** The content's speed a throw leaves with, in pixels per millisecond. */
#define THROW_SPEED 2.0F
/** One refresh of the panel, in milliseconds. */
#define FRAME_MS ((float)KBSP_LCD_FRAME_US / 1000.0F)
/** A whole, in percent. */
#define PERCENT 100.0F
/** What is left of a throw's speed after one refresh. */
#define KEEP ((PERCENT - (float)KUI_SCROLL_THROW_PCT) / PERCENT)
/** One refresh rounded up to a whole millisecond: the step of the cases that step every refresh. */
#define STEP_MS 17U
/** Where throw_up() lets go: the finger's whole travel, in pixels. */
#define THROWN_FROM_PX ((float)THROW_SAMPLES * (float)THROW_STEP_PX)
/** A max lowered under where a throw is after one refresh, in pixels. */
#define LOWER_MAX_PX 120.0F
/** An hour, in milliseconds: a gap between two steps far longer than any throw. */
#define HOUR_MS 3600000U
/** Long enough for any throw or spring to have ended, in milliseconds. */
#define LONG_AFTER_MS 5000U
/** The release time of throw(). */
#define RELEASE_MS (SAMPLE_MS * THROW_SAMPLES)
/** The clock one refresh after the release, rounded up to a whole millisecond. */
#define ONE_FRAME_MS (RELEASE_MS + STEP_MS)
/** The clock two refreshes after the release, rounded up to a whole millisecond. */
#define TWO_FRAMES_MS (RELEASE_MS + (2U * STEP_MS))

/** Grabs at GRAB_Y at t=0, pulls the content up at THROW_SPEED and lets go at RELEASE_MS. */
static void throw_up(kui_scroll_t *s)
{
    uint32_t i;

    kui_scroll_grab(s, GRAB_Y, 0U);
    for ( i = 1U; i <= THROW_SAMPLES; i++ )
    {
        kui_scroll_follow(s, GRAB_Y - ((int32_t)i * THROW_STEP_PX), i * SAMPLE_MS);
    }
    kui_scroll_release(s, RELEASE_MS);
}

TEST_CASE("a follow moves the content with the finger", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, LONG_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y - 30, SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(30.0F, kui_scroll_pos(&s));
    kui_scroll_follow(&s, GRAB_Y - 10, 2U * SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(10.0F, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_FOLLOW, s.phase);
}

TEST_CASE("past an end it moves a quarter as far", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, SHORT_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y + 40, SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(-10.0F, kui_scroll_pos(&s));
    kui_scroll_follow(&s, GRAB_Y - 300, 2U * SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(SHORT_MAX_PX + 50.0F, kui_scroll_pos(&s));
}

TEST_CASE("a release past an end springs back and rests there", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, SHORT_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y - 200, SAMPLE_MS);
    kui_scroll_release(&s, LONG_AFTER_MS);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_SETTLE, s.phase);
    TEST_ASSERT_TRUE(kui_scroll_step(&s, LONG_AFTER_MS + 40U));
    TEST_ASSERT_TRUE(kui_scroll_pos(&s) > SHORT_MAX_PX);
    TEST_ASSERT_TRUE(kui_scroll_pos(&s) < SHORT_MAX_PX + 25.0F);
    (void)kui_scroll_step(&s, LONG_AFTER_MS + 400U);
    TEST_ASSERT_EQUAL_FLOAT(SHORT_MAX_PX, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
    TEST_ASSERT_FALSE(kui_scroll_step(&s, LONG_AFTER_MS + 500U));
}

TEST_CASE("a throw slows by 10 % a refresh and stops", "[kui_scroll]")
{
    kui_scroll_t s;
    float expect = THROWN_FROM_PX;
    float v = THROW_SPEED;
    float d;

    kui_scroll_init(&s, LONG_MAX_PX);
    throw_up(&s);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    TEST_ASSERT_EQUAL_FLOAT(THROWN_FROM_PX, kui_scroll_pos(&s));

    TEST_ASSERT_TRUE(kui_scroll_step(&s, ONE_FRAME_MS));
    TEST_ASSERT_FLOAT_WITHIN(0.001F, THROW_SPEED * KEEP, s.vel);
    TEST_ASSERT_FLOAT_WITHIN(0.01F, THROWN_FROM_PX + (THROW_SPEED * KEEP * FRAME_MS), kui_scroll_pos(&s));
    TEST_ASSERT_TRUE(kui_scroll_step(&s, TWO_FRAMES_MS));
    TEST_ASSERT_FLOAT_WITHIN(0.001F, THROW_SPEED * KEEP * KEEP, s.vel);

    /* It stops on the refresh that would move it less than a pixel, as LVGL's whole-pixel throw does. */
    for ( ;; )
    {
        v = v * KEEP;
        d = v * FRAME_MS;
        if ( d < 1.0F )
        {
            break;
        }
        expect += d;
    }
    (void)kui_scroll_step(&s, LONG_AFTER_MS);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
    TEST_ASSERT_FLOAT_WITHIN(0.05F, expect, kui_scroll_pos(&s));
    TEST_ASSERT_FALSE(kui_scroll_step(&s, LONG_AFTER_MS + 100U));
    TEST_ASSERT_FLOAT_WITHIN(0.05F, expect, kui_scroll_pos(&s));
}

TEST_CASE("a throw that reaches an end stops there with the spring", "[kui_scroll]")
{
    kui_scroll_t s;
    uint32_t t;
    float far = 0.0F;

    kui_scroll_init(&s, 2.0F * SHORT_MAX_PX);
    throw_up(&s);
    for ( t = ONE_FRAME_MS; t < LONG_AFTER_MS; t += STEP_MS )
    {
        (void)kui_scroll_step(&s, t);
        if ( kui_scroll_pos(&s) > far )
        {
            far = kui_scroll_pos(&s);
        }
    }
    TEST_ASSERT_TRUE(far > 2.0F * SHORT_MAX_PX);
    TEST_ASSERT_EQUAL_FLOAT(2.0F * SHORT_MAX_PX, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
}

TEST_CASE("max 0 never moves", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, 0.0F);
    throw_up(&s);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(&s));
    TEST_ASSERT_FALSE(kui_scroll_step(&s, ONE_FRAME_MS));
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(&s));
    kui_scroll_grab(&s, GRAB_Y, LONG_AFTER_MS);
    kui_scroll_follow(&s, GRAB_Y + 100, LONG_AFTER_MS + SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(&s));
    kui_scroll_init(&s, -5.0F);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, s.max);
}

TEST_CASE("max lowered mid-throw clamps the position and the throw ends at the new end", "[kui_scroll]")
{
    kui_scroll_t s;
    uint32_t t;

    kui_scroll_init(&s, LONG_MAX_PX);
    throw_up(&s);
    (void)kui_scroll_step(&s, ONE_FRAME_MS);
    TEST_ASSERT_TRUE(kui_scroll_pos(&s) > LOWER_MAX_PX);
    kui_scroll_set_max(&s, LOWER_MAX_PX, ONE_FRAME_MS);
    TEST_ASSERT_EQUAL_FLOAT(LOWER_MAX_PX, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    for ( t = TWO_FRAMES_MS; t < LONG_AFTER_MS; t += STEP_MS )
    {
        (void)kui_scroll_step(&s, t);
    }
    TEST_ASSERT_EQUAL_FLOAT(LOWER_MAX_PX, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
}

TEST_CASE("max raised while pulled past the end keeps the content under the finger", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, SHORT_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y - 200, SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(SHORT_MAX_PX + 25.0F, kui_scroll_pos(&s));
    kui_scroll_set_max(&s, LONG_MAX_PX, SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(SHORT_MAX_PX + 25.0F, kui_scroll_pos(&s));
    kui_scroll_follow(&s, GRAB_Y - 210, 2U * SAMPLE_MS);
    TEST_ASSERT_EQUAL_FLOAT(SHORT_MAX_PX + 35.0F, kui_scroll_pos(&s));
}

TEST_CASE("a grab during a throw catches it where it is", "[kui_scroll]")
{
    kui_scroll_t a;
    kui_scroll_t b;

    kui_scroll_init(&a, LONG_MAX_PX);
    kui_scroll_init(&b, LONG_MAX_PX);
    throw_up(&a);
    throw_up(&b);
    (void)kui_scroll_step(&a, ONE_FRAME_MS);
    (void)kui_scroll_step(&a, TWO_FRAMES_MS);
    (void)kui_scroll_step(&b, ONE_FRAME_MS);
    kui_scroll_grab(&b, GRAB_Y, TWO_FRAMES_MS);
    TEST_ASSERT_EQUAL_FLOAT(kui_scroll_pos(&a), kui_scroll_pos(&b));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_FOLLOW, b.phase);
    TEST_ASSERT_FALSE(kui_scroll_step(&b, LONG_AFTER_MS));
    TEST_ASSERT_EQUAL_FLOAT(kui_scroll_pos(&a), kui_scroll_pos(&b));
    kui_scroll_follow(&b, GRAB_Y - 10, LONG_AFTER_MS);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, kui_scroll_pos(&a) + 10.0F, kui_scroll_pos(&b));
}

TEST_CASE("a grab while it springs back catches it where the spring has it", "[kui_scroll]")
{
    kui_scroll_t a;
    kui_scroll_t b;

    kui_scroll_init(&a, SHORT_MAX_PX);
    kui_scroll_init(&b, SHORT_MAX_PX);
    kui_scroll_grab(&a, GRAB_Y, 0U);
    kui_scroll_grab(&b, GRAB_Y, 0U);
    kui_scroll_follow(&a, GRAB_Y - 200, SAMPLE_MS);
    kui_scroll_follow(&b, GRAB_Y - 200, SAMPLE_MS);
    kui_scroll_release(&a, LONG_AFTER_MS);
    kui_scroll_release(&b, LONG_AFTER_MS);
    (void)kui_scroll_step(&a, LONG_AFTER_MS + 40U);
    kui_scroll_grab(&b, GRAB_Y, LONG_AFTER_MS + 40U);
    TEST_ASSERT_EQUAL_FLOAT(kui_scroll_pos(&a), kui_scroll_pos(&b));
    kui_scroll_follow(&b, GRAB_Y, LONG_AFTER_MS + 50U);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, kui_scroll_pos(&a), kui_scroll_pos(&b));
}

/** The position after one step at t_ms of a throw_up() on a fresh axis of max max_px. */
static float one_step_after(float max_px, uint32_t t_ms, kui_scroll_phase_t *phase)
{
    kui_scroll_t s;

    kui_scroll_init(&s, max_px);
    throw_up(&s);
    (void)kui_scroll_step(&s, t_ms);
    *phase = s.phase;
    return kui_scroll_pos(&s);
}

TEST_CASE("max 0 mid-throw rests at 0 and the next steps do not move", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, LONG_MAX_PX);
    throw_up(&s);
    (void)kui_scroll_step(&s, ONE_FRAME_MS);
    kui_scroll_set_max(&s, 0.0F, ONE_FRAME_MS);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_FLOAT(0.0F, s.vel);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
    TEST_ASSERT_FALSE(kui_scroll_step(&s, TWO_FRAMES_MS));
    TEST_ASSERT_FALSE(kui_scroll_step(&s, LONG_AFTER_MS));
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(&s));
}

TEST_CASE("max raised while it springs back rests where it is", "[kui_scroll]")
{
    kui_scroll_t s;
    float at;

    kui_scroll_init(&s, SHORT_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y - 200, SAMPLE_MS);
    kui_scroll_release(&s, LONG_AFTER_MS);
    (void)kui_scroll_step(&s, LONG_AFTER_MS + 40U);
    at = kui_scroll_pos(&s);
    TEST_ASSERT_TRUE(at > SHORT_MAX_PX);
    kui_scroll_set_max(&s, LONG_MAX_PX, LONG_AFTER_MS + 40U);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, s.vel);
    TEST_ASSERT_EQUAL_FLOAT(at, kui_scroll_pos(&s));
    TEST_ASSERT_FALSE(kui_scroll_step(&s, LONG_AFTER_MS + 100U));
    TEST_ASSERT_EQUAL_FLOAT(at, kui_scroll_pos(&s));
}

TEST_CASE("a finger that jumps throws no faster than KUI_SCROLL_THROW_MAX_PX_MS", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, LONG_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y - 400, 1U);
    kui_scroll_release(&s, 1U);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    TEST_ASSERT_EQUAL_FLOAT(KUI_SCROLL_THROW_MAX_PX_MS, s.vel);

    /* The other way: the content well inside the ends, then a finger that jumps down. */
    kui_scroll_init(&s, LONG_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y - 400, SAMPLE_MS);
    kui_scroll_grab(&s, GRAB_Y, LONG_AFTER_MS);
    kui_scroll_follow(&s, GRAB_Y + 300, LONG_AFTER_MS + 1U);
    TEST_ASSERT_EQUAL_FLOAT(THROWN_FROM_PX, kui_scroll_pos(&s));
    kui_scroll_release(&s, LONG_AFTER_MS + 1U);
    TEST_ASSERT_EQUAL_FLOAT(-KUI_SCROLL_THROW_MAX_PX_MS, s.vel);
}

TEST_CASE("a step with no time gone moves nothing", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, LONG_MAX_PX);
    throw_up(&s);
    TEST_ASSERT_TRUE(kui_scroll_step(&s, RELEASE_MS));
    TEST_ASSERT_EQUAL_FLOAT(THROWN_FROM_PX, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_FLOAT(THROW_SPEED, s.vel);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    (void)kui_scroll_step(&s, ONE_FRAME_MS);
    TEST_ASSERT_FALSE(THROWN_FROM_PX == kui_scroll_pos(&s));
}

TEST_CASE("one step after a long gap lands where a step every refresh does", "[kui_scroll]")
{
    kui_scroll_t a;
    kui_scroll_phase_t phase = KUI_SCROLL_THROW;
    uint32_t t;
    float pos;

    /* A throw that stops between the ends. */
    kui_scroll_init(&a, LONG_MAX_PX);
    throw_up(&a);
    for ( t = ONE_FRAME_MS; t < LONG_AFTER_MS; t += STEP_MS )
    {
        (void)kui_scroll_step(&a, t);
    }
    pos = one_step_after(LONG_MAX_PX, HOUR_MS, &phase);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, phase);
    TEST_ASSERT_EQUAL_FLOAT(kui_scroll_pos(&a), pos);

    /* A throw that passes the end: the spring starts at the refresh that passed it, not at the step. */
    kui_scroll_init(&a, 2.0F * SHORT_MAX_PX);
    throw_up(&a);
    for ( t = ONE_FRAME_MS; KUI_SCROLL_THROW == a.phase; t += STEP_MS )
    {
        (void)kui_scroll_step(&a, t);
    }
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_SETTLE, a.phase);
    pos = one_step_after(2.0F * SHORT_MAX_PX, t, &phase);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_SETTLE, phase);
    (void)kui_scroll_step(&a, t);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, kui_scroll_pos(&a), pos);
    pos = one_step_after(2.0F * SHORT_MAX_PX, HOUR_MS, &phase);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, phase);
    TEST_ASSERT_EQUAL_FLOAT(2.0F * SHORT_MAX_PX, pos);
}

TEST_CASE("a throw toward the top passes it and springs back to 0", "[kui_scroll]")
{
    kui_scroll_t s;
    uint32_t i;
    uint32_t t;
    float least = 0.0F;

    kui_scroll_init(&s, LONG_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    kui_scroll_follow(&s, GRAB_Y - (2 * (int32_t)THROWN_FROM_PX), SAMPLE_MS);
    kui_scroll_grab(&s, GRAB_Y, LONG_AFTER_MS);
    for ( i = 1U; i <= THROW_SAMPLES; i++ )
    {
        kui_scroll_follow(&s, GRAB_Y + ((int32_t)i * THROW_STEP_PX), LONG_AFTER_MS + (i * SAMPLE_MS));
    }
    TEST_ASSERT_EQUAL_FLOAT(THROWN_FROM_PX, kui_scroll_pos(&s));
    kui_scroll_release(&s, LONG_AFTER_MS + RELEASE_MS);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    TEST_ASSERT_EQUAL_FLOAT(-THROW_SPEED, s.vel);
    for ( t = LONG_AFTER_MS + RELEASE_MS + STEP_MS; t < 2U * LONG_AFTER_MS; t += STEP_MS )
    {
        (void)kui_scroll_step(&s, t);
        if ( kui_scroll_pos(&s) < least )
        {
            least = kui_scroll_pos(&s);
        }
    }
    TEST_ASSERT_TRUE(least < 0.0F);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
}

TEST_CASE("a throw slower than a pixel a refresh comes to rest", "[kui_scroll]")
{
    kui_scroll_t s;
    uint32_t i;

    kui_scroll_init(&s, LONG_MAX_PX);
    kui_scroll_grab(&s, GRAB_Y, 0U);
    /* One pixel every 20 ms: 0.05 px a millisecond, under a pixel a refresh once 10 % is lost. */
    for ( i = 1U; i <= 4U; i++ )
    {
        kui_scroll_follow(&s, GRAB_Y - (int32_t)i, i * 2U * SAMPLE_MS);
    }
    kui_scroll_release(&s, 4U * 2U * SAMPLE_MS);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    TEST_ASSERT_TRUE((s.vel * FRAME_MS * KEEP) < KUI_SCROLL_THROW_STOP_PX);
    TEST_ASSERT_TRUE(kui_scroll_step(&s, (4U * 2U * SAMPLE_MS) + STEP_MS));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_IDLE, s.phase);
    TEST_ASSERT_EQUAL_FLOAT(4.0F, kui_scroll_pos(&s));
    TEST_ASSERT_FALSE(kui_scroll_step(&s, LONG_AFTER_MS));
}

TEST_CASE("a max that is not a number or infinite is 0", "[kui_scroll]")
{
    kui_scroll_t s;

    kui_scroll_init(&s, NAN);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, s.max);
    kui_scroll_init(&s, INFINITY);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, s.max);
    kui_scroll_init(&s, LONG_MAX_PX);
    kui_scroll_set_max(&s, -INFINITY, 0U);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, s.max);
    kui_scroll_set_max(&s, NAN, 0U);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, s.max);
    throw_up(&s);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(&s));
    TEST_ASSERT_FALSE(kui_scroll_step(&s, LONG_AFTER_MS));
}

TEST_CASE("NULL is ignored", "[kui_scroll]")
{
    kui_scroll_init(NULL, LONG_MAX_PX);
    kui_scroll_set_max(NULL, LONG_MAX_PX, 0U);
    kui_scroll_grab(NULL, GRAB_Y, 0U);
    kui_scroll_follow(NULL, GRAB_Y, 0U);
    kui_scroll_release(NULL, 0U);
    TEST_ASSERT_FALSE(kui_scroll_step(NULL, 0U));
    TEST_ASSERT_EQUAL_FLOAT(0.0F, kui_scroll_pos(NULL));
}
