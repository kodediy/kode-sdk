/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_body.c
 * @brief Bodies: the step, the edges, the swept meeting, the bounce, the
 *        animation and the crowds; sparks and the shake.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kstage_body.h"
#include "kstage_node.h"
#include "kstage_spark.h"

#define STAGE_W    410.0f  /**< The glass's width. */
#define STAGE_H    502.0f  /**< Its height. */
#define EPS        0.01f   /**< How near two floats must be. */
#define FPS_60     (1.0f / 60.0f) /**< A step at 60 frames a second. */
#define FPS_30     (1.0f / 30.0f) /**< A step at 30. */

/** @brief The table, off the stack. */
static kstage_bodies_t s_t;

/** @brief No key held. */
static const kstage_pad_t NO_PAD = { 0, 0 };

/** @brief A fresh table for the glass. */
static void fresh(void)
{
    kstage_bodies_init(&s_t, STAGE_W, STAGE_H);
}

/** @brief A rectangle of w x h at (x, y). */
static void rect(uint32_t at, float x, float y, float w, float h)
{
    kstage_body_add(&s_t, at, KSTAGE_NODE_RECT, KSTAGE_BODY_NONE);
    s_t.body[at].shape.w = w;
    s_t.body[at].shape.h = h;
    kstage_body_place(&s_t, at, x, y);
}

/** @brief A circle of radius r centred at (x, y). */
static void circle(uint32_t at, float x, float y, float r)
{
    kstage_body_add(&s_t, at, KSTAGE_NODE_CIRCLE, KSTAGE_BODY_NONE);
    s_t.body[at].shape.r = r;
    kstage_body_place(&s_t, at, x, y);
}

/** @brief Step the table n times by s seconds. */
static void steps(uint32_t n, float s, kstage_pad_t pad)
{
    for ( uint32_t i = 0U; i < n; i++ )
    {
        (void)kstage_bodies_step(&s_t, s, pad);
    }
}

TEST_CASE("a body moves the same distance at 60 and at 30 frames a second", "[kstage_body]")
{
    fresh();
    rect(0U, 0.0f, 0.0f, 10.0f, 10.0f);
    s_t.body[0].vx = 120.0f;
    s_t.body[0].vy = 60.0f;
    steps(60U, FPS_60, NO_PAD);
    /* One second at 60: */
    TEST_ASSERT_FLOAT_WITHIN(EPS, 120.0f, s_t.body[0].x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 60.0f, s_t.body[0].y);
    fresh();
    rect(0U, 0.0f, 0.0f, 10.0f, 10.0f);
    s_t.body[0].vx = 120.0f;
    s_t.body[0].vy = 60.0f;
    steps(30U, FPS_30, NO_PAD);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 120.0f, s_t.body[0].x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 60.0f, s_t.body[0].y);
}

TEST_CASE("a late step moves no further than 50 ms", "[kstage_body]")
{
    fresh();
    rect(0U, 0.0f, 0.0f, 10.0f, 10.0f);
    s_t.body[0].vx = 100.0f;
    TEST_ASSERT_TRUE(kstage_bodies_step(&s_t, 2.0f, NO_PAD));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 100.0f * KSTAGE_STEP_MAX_S, s_t.body[0].x);
    TEST_ASSERT_EQUAL_HEX8(KSTAGE_BODY_MOVED, s_t.body[0].dirty & KSTAGE_BODY_MOVED);
}

TEST_CASE("a still table is not live and its step changes nothing", "[kstage_body]")
{
    fresh();
    rect(0U, 5.0f, 5.0f, 10.0f, 10.0f);
    TEST_ASSERT_FALSE(kstage_bodies_live(&s_t, NO_PAD));
    TEST_ASSERT_FALSE(kstage_bodies_step(&s_t, FPS_60, NO_PAD));
    TEST_ASSERT_EQUAL_HEX8(0U, s_t.body[0].dirty);
    s_t.body[0].vy = 1.0f;
    TEST_ASSERT_TRUE(kstage_bodies_live(&s_t, NO_PAD));
}

TEST_CASE("the pad moves a body on its axes alone, a diagonal as fast as a straight line", "[kstage_body]")
{
    const kstage_pad_t right = { 1, 0 };
    const kstage_pad_t diag  = { 1, 1 };
    const kstage_pad_t up    = { 0, -1 };

    fresh();
    rect(0U, 100.0f, 100.0f, 10.0f, 10.0f);
    s_t.body[0].pad_x = 200.0f;
    TEST_ASSERT_FALSE(kstage_bodies_live(&s_t, NO_PAD));
    TEST_ASSERT_FALSE(kstage_bodies_live(&s_t, up));
    TEST_ASSERT_TRUE(kstage_bodies_live(&s_t, right));
    steps(10U, 0.01f, up);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 100.0f, s_t.body[0].y);
    steps(10U, 0.01f, right);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 120.0f, s_t.body[0].x);
    kstage_body_place(&s_t, 0U, 100.0f, 100.0f);
    s_t.body[0].pad_y = 200.0f;
    steps(10U, 0.01f, diag);
    const float dx = s_t.body[0].x - 100.0f;
    const float dy = s_t.body[0].y - 100.0f;
    TEST_ASSERT_FLOAT_WITHIN(EPS, 20.0f, sqrtf((dx * dx) + (dy * dy)));
    /* It adds to the body's own speed. */
    kstage_body_place(&s_t, 0U, 100.0f, 100.0f);
    s_t.body[0].vx = 50.0f;
    steps(10U, 0.01f, right);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 125.0f, s_t.body[0].x);
}

TEST_CASE("a body that stays on the stage stops at its edges and keeps its speed", "[kstage_body]")
{
    fresh();
    rect(0U, 390.0f, 10.0f, 20.0f, 20.0f);
    s_t.body[0].edge = (uint8_t)KSTAGE_EDGE_STAY;
    s_t.body[0].vx   = 300.0f;
    s_t.body[0].vy   = -300.0f;
    steps(5U, FPS_60, NO_PAD);
    TEST_ASSERT_FLOAT_WITHIN(EPS, STAGE_W - 20.0f, s_t.body[0].x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.0f, s_t.body[0].y);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 300.0f, s_t.body[0].vx);
    /* A circle's box is its diameter about its centre. */
    circle(1U, 5.0f, 250.0f, 9.0f);
    s_t.body[1].edge = (uint8_t)KSTAGE_EDGE_STAY;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 9.0f, s_t.body[1].x);
}

TEST_CASE("a body that bounces on the edges turns its speed inward", "[kstage_body]")
{
    fresh();
    circle(0U, 400.0f, 495.0f, 9.0f);
    s_t.body[0].edge = (uint8_t)KSTAGE_EDGE_BOUNCE;
    s_t.body[0].vx   = 120.0f;
    s_t.body[0].vy   = 240.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_FLOAT_WITHIN(EPS, STAGE_W - 9.0f, s_t.body[0].x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, STAGE_H - 9.0f, s_t.body[0].y);
    TEST_ASSERT_FLOAT_WITHIN(EPS, -120.0f, s_t.body[0].vx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, -240.0f, s_t.body[0].vy);
}

TEST_CASE("a body is off the stage when no part of its box is on it", "[kstage_body]")
{
    fresh();
    rect(0U, -10.0f, 0.0f, 10.0f, 10.0f);
    TEST_ASSERT_TRUE(kstage_body_off(&s_t, 0U));
    kstage_body_place(&s_t, 0U, -9.0f, 0.0f);
    TEST_ASSERT_FALSE(kstage_body_off(&s_t, 0U));
    kstage_body_place(&s_t, 0U, 0.0f, STAGE_H);
    TEST_ASSERT_TRUE(kstage_body_off(&s_t, 0U));
    /* A parent's position counts. */
    kstage_body_add(&s_t, 1U, KSTAGE_NODE_GROUP, KSTAGE_BODY_NONE);
    kstage_body_place(&s_t, 1U, 0.0f, -100.0f);
    s_t.body[0].parent = 1U;
    TEST_ASSERT_FALSE(kstage_body_off(&s_t, 0U));
}

TEST_CASE("bodies touch when both are shown and overlap, as circles or boxes after scale", "[kstage_body]")
{
    fresh();
    rect(0U, 0.0f, 0.0f, 10.0f, 10.0f);
    rect(1U, 9.0f, 9.0f, 10.0f, 10.0f);
    TEST_ASSERT_TRUE(kstage_body_touch(&s_t, 0U, 1U));
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 0U, 0U));
    kstage_body_place(&s_t, 1U, 10.0f, 0.0f);
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 0U, 1U));
    /* Scaled, the box grows about its centre. */
    s_t.body[0].shape.sx = 1.5f;
    TEST_ASSERT_TRUE(kstage_body_touch(&s_t, 0U, 1U));
    s_t.body[0].visible = false;
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 0U, 1U));
    /* Two circles meet as circles: their boxes' corners overlap, they do not. */
    fresh();
    circle(0U, 0.0f, 0.0f, 10.0f);
    circle(1U, 15.0f, 15.0f, 10.0f);
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 0U, 1U));
    kstage_body_place(&s_t, 1U, 14.0f, 0.0f);
    TEST_ASSERT_TRUE(kstage_body_touch(&s_t, 0U, 1U));
    /* A circle and a box: the box's corner. */
    rect(2U, 8.0f, 8.0f, 10.0f, 10.0f);
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 0U, 2U));
    kstage_body_place(&s_t, 2U, 6.0f, 6.0f);
    TEST_ASSERT_TRUE(kstage_body_touch(&s_t, 0U, 2U));
    /* A turned rectangle meets as its turned box. */
    rect(3U, 100.0f, 100.0f, 40.0f, 4.0f);
    rect(4U, 118.0f, 85.0f, 4.0f, 4.0f);
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 3U, 4U));
    s_t.body[3].shape.turn = 90.0f;
    TEST_ASSERT_TRUE(kstage_body_touch(&s_t, 3U, 4U));
}

TEST_CASE("a fast ball meets a thin bat it passes between two steps", "[kstage_body]")
{
    /* A 9-px ball at 800 px/s, 30 frames a second, against a 14-px bat: a
     * step is 26.7 px, more than the bat and the ball's radius together. */
    fresh();
    rect(0U, 160.0f, 430.0f, 90.0f, 14.0f);
    circle(1U, 205.0f, 397.0f, 4.5f);
    s_t.body[1].vy = 800.0f;
    steps(1U, FPS_30, NO_PAD);
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 1U, 0U));
    steps(1U, FPS_30, NO_PAD);
    /* It is past the bat now; the sweep finds it went through. */
    TEST_ASSERT_TRUE(s_t.body[1].y > 448.5f);
    TEST_ASSERT_TRUE(kstage_body_touch(&s_t, 1U, 0U));
    TEST_ASSERT_TRUE(kstage_body_bounce(&s_t, 1U, 0U));
    TEST_ASSERT_FLOAT_WITHIN(EPS, -800.0f, s_t.body[1].vy);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 430.0f - 4.5f, s_t.body[1].y);
    /* Once. */
    TEST_ASSERT_FALSE(kstage_body_bounce(&s_t, 1U, 0U));
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 1U, 0U));
}

TEST_CASE("a bounce turns the speed back on the side met and puts the body clear", "[kstage_body]")
{
    fresh();
    rect(0U, 100.0f, 100.0f, 50.0f, 20.0f);
    /* From the left, level with the brick. */
    circle(1U, 90.0f, 110.0f, 5.0f);
    s_t.body[1].vx = 600.0f;
    s_t.body[1].vy = 30.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_TRUE(kstage_body_bounce(&s_t, 1U, 0U));
    TEST_ASSERT_FLOAT_WITHIN(EPS, -600.0f, s_t.body[1].vx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 30.0f, s_t.body[1].vy);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 95.0f, s_t.body[1].x);
    TEST_ASSERT_EQUAL_HEX8(KSTAGE_BODY_MOVED, s_t.body[1].dirty & KSTAGE_BODY_MOVED);
    /* From below. */
    circle(2U, 125.0f, 128.0f, 5.0f);
    s_t.body[2].vx = 40.0f;
    s_t.body[2].vy = -200.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_TRUE(kstage_body_bounce(&s_t, 2U, 0U));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 200.0f, s_t.body[2].vy);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 40.0f, s_t.body[2].vx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 125.0f, s_t.body[2].y);
    /* Two circles: along the line between their centres. */
    fresh();
    circle(0U, 100.0f, 100.0f, 10.0f);
    circle(1U, 75.0f, 100.0f, 10.0f);
    s_t.body[1].vx = 600.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_TRUE(kstage_body_bounce(&s_t, 1U, 0U));
    TEST_ASSERT_FLOAT_WITHIN(EPS, -600.0f, s_t.body[1].vx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 80.0f, s_t.body[1].x);
}

TEST_CASE("a body placed somewhere has no step behind it", "[kstage_body]")
{
    fresh();
    rect(0U, 100.0f, 100.0f, 50.0f, 20.0f);
    circle(1U, 125.0f, 50.0f, 5.0f);
    kstage_body_place(&s_t, 1U, 125.0f, 200.0f);
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 1U, 0U));
}

TEST_CASE("an animation goes round its frames at its rate, and 0 stops it", "[kstage_body]")
{
    fresh();
    kstage_body_add(&s_t, 0U, KSTAGE_NODE_SPRITE, KSTAGE_BODY_NONE);
    s_t.body[0].frames = 8U;
    s_t.body[0].fps    = 10.0f;
    TEST_ASSERT_TRUE(kstage_bodies_live(&s_t, NO_PAD));
    steps(60U, FPS_60, NO_PAD);
    TEST_ASSERT_EQUAL_UINT32(2U, s_t.body[0].frame);
    TEST_ASSERT_EQUAL_HEX8(KSTAGE_BODY_FRAMED, s_t.body[0].dirty & KSTAGE_BODY_FRAMED);
    s_t.body[0].fps = 0.0f;
    TEST_ASSERT_FALSE(kstage_bodies_live(&s_t, NO_PAD));
    /* One frame alone does not animate. */
    s_t.body[0].fps    = 10.0f;
    s_t.body[0].frames = 1U;
    TEST_ASSERT_FALSE(kstage_bodies_live(&s_t, NO_PAD));
}

TEST_CASE("an animation played once shows each frame its time, then hides and stops on the last", "[kstage_body]")
{
    fresh();
    kstage_body_add(&s_t, 0U, KSTAGE_NODE_SPRITE, KSTAGE_BODY_NONE);
    s_t.body[0].frames = 4U;
    s_t.body[0].fps    = 10.0f;
    s_t.body[0].once   = true;
    steps(17U, FPS_60, NO_PAD);
    TEST_ASSERT_EQUAL_UINT32(2U, s_t.body[0].frame);
    TEST_ASSERT_TRUE(s_t.body[0].visible);
    s_t.body[0].dirty = 0U;
    /* The last frame's time ends at 0.4 s. */
    steps(6U, FPS_60, NO_PAD);
    TEST_ASSERT_EQUAL_UINT32(3U, s_t.body[0].frame);
    TEST_ASSERT_TRUE(s_t.body[0].visible);
    steps(2U, FPS_60, NO_PAD);
    TEST_ASSERT_FALSE(s_t.body[0].visible);
    TEST_ASSERT_EQUAL_UINT32(3U, s_t.body[0].frame);
    TEST_ASSERT_EQUAL_HEX8(KSTAGE_BODY_SHOWN, s_t.body[0].dirty & KSTAGE_BODY_SHOWN);
    TEST_ASSERT_FALSE(s_t.body[0].once);
    TEST_ASSERT_FALSE(kstage_bodies_live(&s_t, NO_PAD));

    /* A late step past the end hides it all the same. */
    s_t.body[0].frame   = 0U;
    s_t.body[0].visible = true;
    s_t.body[0].fps     = 100.0f;
    s_t.body[0].once    = true;
    steps(1U, KSTAGE_STEP_MAX_S, NO_PAD);
    TEST_ASSERT_FALSE(s_t.body[0].visible);
    TEST_ASSERT_EQUAL_UINT32(3U, s_t.body[0].frame);

    /* One frame alone, played once: shown its time, then hidden. */
    s_t.body[0].frames  = 1U;
    s_t.body[0].frame   = 0U;
    s_t.body[0].visible = true;
    s_t.body[0].fps     = 10.0f;
    s_t.body[0].once    = true;
    TEST_ASSERT_TRUE(kstage_bodies_live(&s_t, NO_PAD));
    steps(4U, FPS_60, NO_PAD);
    TEST_ASSERT_TRUE(s_t.body[0].visible);
    steps(3U, FPS_60, NO_PAD);
    TEST_ASSERT_FALSE(s_t.body[0].visible);

    /* A clean body plays nothing once. */
    s_t.body[0].once = true;
    kstage_body_clean(&s_t, 0U);
    TEST_ASSERT_FALSE(s_t.body[0].once);
}

/** @brief A sprite of one 40 x 20 frame at (100, 100), its hit box its left 10 x 20. */
static void hit_sprite(void)
{
    fresh();
    kstage_body_add(&s_t, 0U, KSTAGE_NODE_SPRITE, KSTAGE_BODY_NONE);
    s_t.body[0].shape.w = 40.0f;
    s_t.body[0].shape.h = 20.0f;
    kstage_body_place(&s_t, 0U, 100.0f, 100.0f);
    s_t.body[0].hit.x = 0.0f;
    s_t.body[0].hit.y = 0.0f;
    s_t.body[0].hit.w = 10.0f;
    s_t.body[0].hit.h = 20.0f;
}

/** @brief Whether a body's hit box is the box given. */
static void hit_is(float x, float y, float w, float h)
{
    kstage_box_t b;

    kstage_body_hit(&s_t, 0U, &b);
    TEST_ASSERT_FLOAT_WITHIN(EPS, x, b.x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, y, b.y);
    TEST_ASSERT_FLOAT_WITHIN(EPS, w, b.w);
    TEST_ASSERT_FLOAT_WITHIN(EPS, h, b.h);
}

TEST_CASE("a sprite's hit box follows its mirror, scale and turn as its picture does", "[kstage_body]")
{
    hit_sprite();
    hit_is(100.0f, 100.0f, 10.0f, 20.0f);
    s_t.body[0].across = true;
    hit_is(130.0f, 100.0f, 10.0f, 20.0f);
    s_t.body[0].across   = false;
    s_t.body[0].shape.sx = 2.0f;
    s_t.body[0].shape.sy = 2.0f;
    hit_is(80.0f, 90.0f, 20.0f, 40.0f);
    s_t.body[0].shape.sx   = 1.0f;
    s_t.body[0].shape.sy   = 1.0f;
    s_t.body[0].shape.turn = 90.0f;
    hit_is(110.0f, 90.0f, 20.0f, 10.0f);
    s_t.body[0].shape.turn = 0.0f;
    s_t.body[0].shape.ox   = 5;
    hit_is(105.0f, 100.0f, 10.0f, 20.0f);

    /* None set: the picture's box. */
    s_t.body[0].shape.ox = 0;
    s_t.body[0].hit.w    = 0.0f;
    hit_is(100.0f, 100.0f, 40.0f, 20.0f);
}

TEST_CASE("a hit box decides a meeting; the stage's edges and leaving it go by the picture", "[kstage_body]")
{
    hit_sprite();
    rect(1U, 125.0f, 100.0f, 10.0f, 10.0f);
    TEST_ASSERT_FALSE(kstage_body_touch(&s_t, 0U, 1U));
    kstage_body_place(&s_t, 1U, 105.0f, 100.0f);
    TEST_ASSERT_TRUE(kstage_body_touch(&s_t, 0U, 1U));

    /* At the right edge the picture stops, not the hit box. */
    s_t.body[0].edge = (uint8_t)KSTAGE_EDGE_STAY;
    kstage_body_place(&s_t, 0U, 395.0f, 100.0f);
    s_t.body[0].vx = 100.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 370.0f, s_t.body[0].x);

    /* Off the stage when the picture is, though the hit box left first. */
    s_t.body[0].edge = (uint8_t)KSTAGE_EDGE_NONE;
    s_t.body[0].vx   = 0.0f;
    kstage_body_place(&s_t, 0U, -20.0f, 100.0f);
    TEST_ASSERT_FALSE(kstage_body_off(&s_t, 0U));

    /* A clean body keeps its hit box and loses its mirror. */
    s_t.body[0].across = true;
    s_t.body[0].down   = true;
    kstage_body_clean(&s_t, 0U);
    TEST_ASSERT_FALSE(s_t.body[0].across);
    TEST_ASSERT_FALSE(s_t.body[0].down);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 10.0f, s_t.body[0].hit.w);
}

TEST_CASE("a centred body keeps its box's centre when the box changes, moves it with its steps, and a place ends it", "[kstage_body]")
{
    fresh();
    rect(0U, 0.0f, 0.0f, 40.0f, 20.0f);
    s_t.body[0].centred = true;
    s_t.body[0].cx      = 200.0f;
    s_t.body[0].cy      = 100.0f;
    kstage_body_centre(&s_t, 0U);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 180.0f, s_t.body[0].x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 90.0f, s_t.body[0].y);

    /* A wider box, scaled: still about the same centre. */
    s_t.body[0].shape.w  = 100.0f;
    s_t.body[0].shape.sx = 2.0f;
    kstage_body_centre(&s_t, 0U);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 150.0f, s_t.body[0].x);

    /* Moving, the centre goes with it. */
    s_t.body[0].vx = 60.0f;
    steps(1U, 0.05f, NO_PAD);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 203.0f, s_t.body[0].cx);
    s_t.body[0].vx = 0.0f;

    /* A circle's place is its centre. */
    circle(1U, 0.0f, 0.0f, 10.0f);
    s_t.body[1].centred = true;
    s_t.body[1].cx      = 50.0f;
    s_t.body[1].cy      = 60.0f;
    kstage_body_centre(&s_t, 1U);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 50.0f, s_t.body[1].x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 60.0f, s_t.body[1].y);

    /* A place, or a clean, ends it. */
    kstage_body_place(&s_t, 0U, 5.0f, 5.0f);
    TEST_ASSERT_FALSE(s_t.body[0].centred);
    kstage_body_clean(&s_t, 1U);
    TEST_ASSERT_FALSE(s_t.body[1].centred);
}

/** @brief A crowd at place 0 with copies at places 1 to n. */
static void crowd(uint32_t n)
{
    fresh();
    kstage_body_add(&s_t, 0U, KSTAGE_NODE_GROUP, KSTAGE_BODY_NONE);
    for ( uint32_t i = 1U; i <= n; i++ )
    {
        kstage_body_add(&s_t, i, KSTAGE_NODE_SPRITE, 0U);
        s_t.body[i].shape.w = 20.0f;
        s_t.body[i].shape.h = 20.0f;
        s_t.body[i].crowd   = 0U;
        s_t.body[i].visible = false;
    }
}

TEST_CASE("a crowd's copies come out still and clean, and none when all are out", "[kstage_body]")
{
    crowd(2U);
    uint32_t a = kstage_crowd_take(&s_t, 0U, 50.0f, 60.0f);
    TEST_ASSERT_EQUAL_UINT32(1U, a);
    TEST_ASSERT_TRUE(s_t.body[a].visible);
    TEST_ASSERT_TRUE(s_t.body[a].out);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 50.0f, s_t.body[a].x);
    s_t.body[a].vx         = 10.0f;
    s_t.body[a].shape.sx   = 3.0f;
    s_t.body[a].fps        = 5.0f;
    s_t.body[a].frame      = 3U;
    s_t.body[a].edge       = (uint8_t)KSTAGE_EDGE_BOUNCE;
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_crowd_take(&s_t, 0U, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BODY_NONE, kstage_crowd_take(&s_t, 0U, 0.0f, 0.0f));
    TEST_ASSERT_TRUE(kstage_crowd_put(&s_t, a));
    TEST_ASSERT_FALSE(s_t.body[a].visible);
    TEST_ASSERT_FALSE(kstage_crowd_put(&s_t, 0U));
    a = kstage_crowd_take(&s_t, 0U, 1.0f, 2.0f);
    TEST_ASSERT_EQUAL_UINT32(1U, a);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.0f, s_t.body[a].vx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 1.0f, s_t.body[a].shape.sx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.0f, s_t.body[a].fps);
    TEST_ASSERT_EQUAL_UINT32(0U, s_t.body[a].frame);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_EDGE_NONE, s_t.body[a].edge);
}

TEST_CASE("a copy that has been on the stage and leaves it goes back in by itself", "[kstage_body]")
{
    crowd(1U);
    /* Spawned above the stage, it falls onto it and out of its foot. */
    const uint32_t a = kstage_crowd_take(&s_t, 0U, 100.0f, -30.0f);
    s_t.body[a].vy   = 600.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_TRUE(s_t.body[a].out);
    steps(60U, FPS_60, NO_PAD);
    TEST_ASSERT_FALSE(s_t.body[a].out);
    TEST_ASSERT_FALSE(s_t.body[a].visible);
    TEST_ASSERT_EQUAL_HEX8(KSTAGE_BODY_SHOWN, s_t.body[a].dirty & KSTAGE_BODY_SHOWN);
    TEST_ASSERT_FALSE(kstage_bodies_live(&s_t, NO_PAD));
}

TEST_CASE("a crowd answers the copy a body touched, and bounces it off the first it met", "[kstage_body]")
{
    crowd(3U);
    (void)kstage_crowd_take(&s_t, 0U, 0.0f, 0.0f);
    (void)kstage_crowd_take(&s_t, 0U, 100.0f, 100.0f);
    circle(10U, 110.0f, 140.0f, 5.0f);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BODY_NONE, kstage_crowd_touched(&s_t, 0U, 10U));
    s_t.body[10].vy = -1200.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_crowd_touched(&s_t, 0U, 10U));
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_crowd_bounce(&s_t, 10U, 0U));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 1200.0f, s_t.body[10].vy);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BODY_NONE, kstage_crowd_bounce(&s_t, 10U, 0U));
    /* A copy put back meets nothing. */
    TEST_ASSERT_TRUE(kstage_crowd_put(&s_t, 2U));
    kstage_body_place(&s_t, 10U, 110.0f, 110.0f);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BODY_NONE, kstage_crowd_touched(&s_t, 0U, 10U));
}

TEST_CASE("a burst throws its sparks, which fade and go; a full pool drops the newest", "[kstage_spark]")
{
    kstage_sparks_t p;

    kstage_sparks_init(&p);
    TEST_ASSERT_FALSE(kstage_sparks_live(&p));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BURST_SPARKS, kstage_sparks_burst(&p, 100.0f, 100.0f, 0xFFCC00UL));
    TEST_ASSERT_TRUE(kstage_sparks_live(&p));
    TEST_ASSERT_FLOAT_WITHIN(EPS, KSTAGE_SPARK_R, kstage_spark_radius(&p.spark[0]));
    TEST_ASSERT_EQUAL_UINT8(255U, kstage_spark_opacity(&p.spark[0]));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BURST_SPARKS, kstage_sparks_burst(&p, 0.0f, 0.0f, 0U));
    TEST_ASSERT_EQUAL_UINT32(0U, kstage_sparks_burst(&p, 0.0f, 0.0f, 0U));
    TEST_ASSERT_TRUE(kstage_sparks_step(&p, 0.1f));
    /* They fly outward, evenly round the point. */
    float sx = 0.0f;
    float sy = 0.0f;
    for ( uint32_t i = 0U; i < KSTAGE_BURST_SPARKS; i++ )
    {
        const float dx = p.spark[i].x - 100.0f;
        const float dy = p.spark[i].y - 100.0f;

        TEST_ASSERT_TRUE(sqrtf((dx * dx) + (dy * dy)) > 5.0f);
        sx += dx;
        sy += dy;
    }
    TEST_ASSERT_FLOAT_WITHIN(15.0f, 0.0f, sx);
    TEST_ASSERT_FLOAT_WITHIN(15.0f, 0.0f, sy);
    TEST_ASSERT_TRUE(kstage_spark_opacity(&p.spark[0]) < 255U);
    for ( uint32_t i = 0U; i < 20U; i++ )
    {
        (void)kstage_sparks_step(&p, KSTAGE_STEP_MAX_S);
    }
    TEST_ASSERT_FALSE(kstage_sparks_live(&p));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.0f, kstage_spark_radius(&p.spark[0]));
}

TEST_CASE("a shake moves the stage to and fro and dies away", "[kstage_spark]")
{
    kstage_sparks_t p;
    float           dx = 1.0f;
    float           dy = 1.0f;

    kstage_sparks_init(&p);
    kstage_shake_at(&p, &dx, &dy);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.0f, dx);
    kstage_shake_start(&p);
    TEST_ASSERT_TRUE(kstage_sparks_live(&p));
    (void)kstage_sparks_step(&p, FPS_60);
    kstage_shake_at(&p, &dx, &dy);
    const float first = dx;
    TEST_ASSERT_TRUE(fabsf(dx) > 1.0f);
    TEST_ASSERT_TRUE(fabsf(dx) <= KSTAGE_SHAKE_PX);
    (void)kstage_sparks_step(&p, FPS_60);
    kstage_shake_at(&p, &dx, &dy);
    TEST_ASSERT_TRUE((first * dx) < 0.0f);
    for ( uint32_t i = 0U; i < 20U; i++ )
    {
        (void)kstage_sparks_step(&p, FPS_60);
    }
    TEST_ASSERT_FALSE(kstage_sparks_live(&p));
    kstage_shake_at(&p, &dx, &dy);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.0f, dx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.0f, dy);
}

TEST_CASE("an animation slower than the steps keeps them going until its frame turns", "[kstage_body]")
{
    fresh();
    kstage_body_add(&s_t, 0U, KSTAGE_NODE_SPRITE, KSTAGE_BODY_NONE);
    s_t.body[0].frames = 4U;
    s_t.body[0].fps    = 2.0f;
    /* Half a second to a frame: the first steps turn none, and must still say to go on. */
    TEST_ASSERT_TRUE(kstage_bodies_step(&s_t, FPS_60, NO_PAD));
    TEST_ASSERT_EQUAL_UINT32(0U, s_t.body[0].frame);
    TEST_ASSERT_EQUAL_HEX8(0U, s_t.body[0].dirty & KSTAGE_BODY_FRAMED);
    steps(30U, FPS_60, NO_PAD);
    TEST_ASSERT_EQUAL_UINT32(1U, s_t.body[0].frame);
    /* A body pinned at an edge by its speed changes nothing: the steps may stop. */
    fresh();
    rect(0U, STAGE_W - 10.0f, 0.0f, 10.0f, 10.0f);
    s_t.body[0].vx   = 100.0f;
    s_t.body[0].edge = (uint8_t)KSTAGE_EDGE_STAY;
    TEST_ASSERT_FALSE(kstage_bodies_step(&s_t, FPS_60, NO_PAD));
}

TEST_CASE("a fast body bounces off the copy it meets first along its step, not the first by place", "[kstage_body]")
{
    crowd(2U);
    /* Place 1 is the far row, place 2 the near one: a ball going up meets 2 first. */
    (void)kstage_crowd_take(&s_t, 0U, 100.0f, 100.0f);
    (void)kstage_crowd_take(&s_t, 0U, 100.0f, 130.0f);
    circle(10U, 110.0f, 160.0f, 5.0f);
    s_t.body[10].vy = -3000.0f;
    steps(1U, FPS_60, NO_PAD);
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_crowd_bounce(&s_t, 10U, 0U));
    TEST_ASSERT_TRUE(s_t.body[10].vy > 0.0f);
    /* Put clear below the near row, it is past neither. */
    TEST_ASSERT_TRUE(s_t.body[10].y > 150.0f);
}

TEST_CASE("a shake leans the same way after the same time at any frame rate", "[kstage_spark]")
{
    kstage_sparks_t fast;
    kstage_sparks_t slow;
    float           fx = 0.0f;
    float           fy = 0.0f;
    float           sx = 0.0f;
    float           sy = 0.0f;

    kstage_sparks_init(&fast);
    kstage_sparks_init(&slow);
    kstage_shake_start(&fast);
    kstage_shake_start(&slow);
    for ( uint32_t i = 0U; i < 4U; i++ )
    {
        (void)kstage_sparks_step(&fast, FPS_60 / 2.0f);
    }
    for ( uint32_t i = 0U; i < 2U; i++ )
    {
        (void)kstage_sparks_step(&slow, FPS_60);
    }
    kstage_shake_at(&fast, &fx, &fy);
    kstage_shake_at(&slow, &sx, &sy);
    TEST_ASSERT_FLOAT_WITHIN(EPS, sx, fx);
    TEST_ASSERT_FLOAT_WITHIN(EPS, sy, fy);
}

TEST_CASE("a shape's box is a rectangle's from its corner", "[kstage_body]")
{
    kstage_box_t       b;
    const kstage_shape_t sh = { 10.0f, 10.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0, 0 };

    kstage_shape_box(KSTAGE_NODE_RECT, &sh, 5.0f, 6.0f, &b);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 5.0f, b.x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 6.0f, b.y);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 10.0f, b.w);
}
