/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kui_scroll.c
 * @brief kui_scroll: one axis that follows a finger, throws, and springs back from past an end.
 */
#include <stdbool.h>
#include <stddef.h>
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
/** What is left of a throw's speed after one refresh. */
#define KEEP ((100.0F - (float)KUI_SCROLL_THROW_PCT) / 100.0F)
/** Long enough for any throw or spring to have ended, in milliseconds. */
#define LONG_AFTER_MS 5000U
/** The release time of throw(). */
#define RELEASE_MS (SAMPLE_MS * THROW_SAMPLES)
/** The clock one refresh after the release, rounded up to a whole millisecond. */
#define ONE_FRAME_MS (RELEASE_MS + 17U)
/** The clock two refreshes after the release, rounded up to a whole millisecond. */
#define TWO_FRAMES_MS (RELEASE_MS + 34U)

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
    float expect = 100.0F;
    float v = THROW_SPEED;
    float d;

    kui_scroll_init(&s, LONG_MAX_PX);
    throw_up(&s);
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    TEST_ASSERT_EQUAL_FLOAT(100.0F, kui_scroll_pos(&s));

    TEST_ASSERT_TRUE(kui_scroll_step(&s, ONE_FRAME_MS));
    TEST_ASSERT_FLOAT_WITHIN(0.001F, THROW_SPEED * KEEP, s.vel);
    TEST_ASSERT_FLOAT_WITHIN(0.01F, 100.0F + (THROW_SPEED * KEEP * FRAME_MS), kui_scroll_pos(&s));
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
    for ( t = ONE_FRAME_MS; t < LONG_AFTER_MS; t += 17U )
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
    TEST_ASSERT_TRUE(kui_scroll_pos(&s) > 120.0F);
    kui_scroll_set_max(&s, 120.0F, ONE_FRAME_MS);
    TEST_ASSERT_EQUAL_FLOAT(120.0F, kui_scroll_pos(&s));
    TEST_ASSERT_EQUAL_INT(KUI_SCROLL_THROW, s.phase);
    for ( t = TWO_FRAMES_MS; t < LONG_AFTER_MS; t += 17U )
    {
        (void)kui_scroll_step(&s, t);
    }
    TEST_ASSERT_EQUAL_FLOAT(120.0F, kui_scroll_pos(&s));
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
