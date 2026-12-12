/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_px.c
 * @brief The stage's pixel loops, judged pixel by pixel on a small mask.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kstage_px.h"

#define PIC_W      8U       /**< The mask's width. */
#define PIC_H      8U       /**< The mask's height. */
#define GUARD_LEN  16U      /**< Bytes of guard before and after it. */
#define GUARD      0xA5U    /**< What a guard byte holds; never a mark. */

#define WHITE      0xFFFFFFUL  /**< 0xRRGGBB. */
#define RED        0xFF0000UL  /**< 0xRRGGBB. */
#define RED_565    0xF800U     /**< Red in RGB565. */
#define WHITE_565  0xFFFFU     /**< White in RGB565. */

/** @brief The mask with guard bytes before and after it. */
static uint8_t s_mem[GUARD_LEN + (PIC_W * PIC_H) + GUARD_LEN];

/** @brief The mask over s_mem. */
static kstage_px_pic_t s_mask;

/** @brief A whole number of pixels in 16.16. */
static int32_t fx(int32_t px)
{
    return px * KSTAGE_FX_ONE;
}

/** @brief Clear the mask and fill the guards with GUARD. */
static void mask_fresh(void)
{
    (void)memset(s_mem, (int32_t)GUARD, sizeof(s_mem));
    (void)memset(&s_mem[GUARD_LEN], 0, (size_t)PIC_W * PIC_H);
    s_mask.px  = &s_mem[GUARD_LEN];
    s_mask.w   = PIC_W;
    s_mask.h   = PIC_H;
    s_mask.fmt = KSTAGE_FMT_A8;
}

/** @brief One pixel of the mask. */
static uint8_t at(uint32_t x, uint32_t y)
{
    return s_mem[GUARD_LEN + (y * PIC_W) + x];
}

/** @brief Whether every guard byte still holds GUARD. */
static bool guards_hold(void)
{
    bool ok = true;

    for ( uint32_t i = 0U; i < GUARD_LEN; i++ )
    {
        if ( ((uint8_t)GUARD != s_mem[i]) || ((uint8_t)GUARD != s_mem[GUARD_LEN + (PIC_W * PIC_H) + i]) )
        {
            ok = false;
        }
    }
    return ok;
}

/** @brief How many pixels of the mask are marked, after asserting each is 0 or whole. */
static uint32_t marked(void)
{
    uint32_t n = 0U;

    for ( uint32_t y = 0U; y < PIC_H; y++ )
    {
        for ( uint32_t x = 0U; x < PIC_W; x++ )
        {
            if ( 0U != at(x, y) )
            {
                TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, at(x, y));
                n++;
            }
        }
    }
    return n;
}

TEST_CASE("a colour becomes its RGB565 pixel", "[kstage_px]")
{
    TEST_ASSERT_EQUAL_HEX16(RED_565, kstage_px_rgb565(RED));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, kstage_px_rgb565(WHITE));
    TEST_ASSERT_EQUAL_HEX16(0x07E0U, kstage_px_rgb565(0x00FF00UL));
    TEST_ASSERT_EQUAL_HEX16(0x001FU, kstage_px_rgb565(0x0000FFUL));
    TEST_ASSERT_EQUAL_HEX16(0x0000U, kstage_px_rgb565(0x070300UL));
}

TEST_CASE("an ellipse of equal radii marks the pixels whose centres are within its radius", "[kstage_px]")
{
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(5), fx(5), fx(2), fx(2));
    TEST_ASSERT_EQUAL_UINT32(12U, marked());
    TEST_ASSERT_NOT_EQUAL(0U, at(4U, 3U));
    TEST_ASSERT_NOT_EQUAL(0U, at(5U, 3U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(3U, 3U));
    TEST_ASSERT_NOT_EQUAL(0U, at(3U, 4U));
    TEST_ASSERT_NOT_EQUAL(0U, at(6U, 5U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(7U, 5U));
    TEST_ASSERT_NOT_EQUAL(0U, at(5U, 6U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(5U, 7U));

    /* Cut at the corner: a quarter of it. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, 0, 0, fx(2), fx(2));
    TEST_ASSERT_EQUAL_UINT32(3U, marked());
    TEST_ASSERT_NOT_EQUAL(0U, at(1U, 0U));

    /* Far off, of no radius, and into no mask. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, -fx(50), fx(4), fx(40), fx(40));
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), 0, 0);
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), -fx(3), -fx(3));
    kstage_px_ellipse_mask(NULL, fx(4), fx(4), fx(3), fx(3));
    TEST_ASSERT_EQUAL_UINT32(0U, marked());

    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(1000), fx(1000));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, marked());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("an ellipse marks the pixels whose centres lie inside it, each radius its own", "[kstage_px]")
{
    /* 3 across, 1 down about (4, 4): rows 3 and 4, columns 1 to 6. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), fx(1));
    TEST_ASSERT_EQUAL_UINT32(12U, marked());
    TEST_ASSERT_NOT_EQUAL(0U, at(1U, 3U));
    TEST_ASSERT_NOT_EQUAL(0U, at(6U, 4U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(0U, 3U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(7U, 4U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(4U, 2U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(4U, 5U));

    /* The same turned upright: columns 3 and 4, rows 1 to 6. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(1), fx(3));
    TEST_ASSERT_EQUAL_UINT32(12U, marked());
    TEST_ASSERT_NOT_EQUAL(0U, at(3U, 1U));
    TEST_ASSERT_NOT_EQUAL(0U, at(4U, 6U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(3U, 0U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(2U, 4U));

    /* Either radius of 0 or less marks nothing. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), 0);
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), -fx(1), fx(3));
    TEST_ASSERT_EQUAL_UINT32(0U, marked());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a line marks the pixels from one end to the other, cut to the mask", "[kstage_px]")
{
    const int32_t h = KSTAGE_FX_ONE / 2;

    mask_fresh();
    kstage_px_line_mask(&s_mask, fx(1) + h, fx(1) + h, fx(5) + h, fx(1) + h);
    TEST_ASSERT_EQUAL_UINT32(5U, marked());
    TEST_ASSERT_NOT_EQUAL(0U, at(1U, 1U));
    TEST_ASSERT_NOT_EQUAL(0U, at(5U, 1U));

    mask_fresh();
    kstage_px_line_mask(&s_mask, fx(3) + h, fx(3) + h, h, h);
    TEST_ASSERT_EQUAL_UINT32(4U, marked());
    for ( uint32_t i = 0U; i < 4U; i++ )
    {
        TEST_ASSERT_NOT_EQUAL(0U, at(i, i));
    }

    /* Steep: one pixel a row. */
    mask_fresh();
    kstage_px_line_mask(&s_mask, fx(2) + h, h, fx(3) + h, fx(6) + h);
    TEST_ASSERT_EQUAL_UINT32(7U, marked());
    TEST_ASSERT_NOT_EQUAL(0U, at(2U, 0U));
    TEST_ASSERT_NOT_EQUAL(0U, at(3U, 6U));

    /* Off the mask on one side, through it, and wholly outside. */
    mask_fresh();
    kstage_px_line_mask(&s_mask, -fx(10) + h, fx(2) + h, fx(3) + h, fx(2) + h);
    TEST_ASSERT_EQUAL_UINT32(4U, marked());
    kstage_px_line_mask(&s_mask, -fx(20), -fx(20), -fx(2), fx(30));
    kstage_px_line_mask(&s_mask, fx(20), fx(4), fx(40), fx(4));
    TEST_ASSERT_EQUAL_UINT32(4U, marked());

    mask_fresh();
    kstage_px_line_mask(&s_mask, -fx(100), -fx(100), fx(100), fx(100));
    TEST_ASSERT_EQUAL_UINT32(PIC_W, marked());

    /* No length, and into no mask. */
    mask_fresh();
    kstage_px_line_mask(&s_mask, fx(2), fx(2), fx(2), fx(2));
    kstage_px_line_mask(NULL, fx(1), fx(2), fx(5), fx(2));
    TEST_ASSERT_EQUAL_UINT32(0U, marked());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a picture that is no mask is never marked", "[kstage_px]")
{
    mask_fresh();
    s_mask.fmt = KSTAGE_FMT_BGRA8888;
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), fx(3));
    kstage_px_line_mask(&s_mask, 0, 0, fx(7), fx(7));
    s_mask.fmt = KSTAGE_FMT_A8;
    TEST_ASSERT_EQUAL_UINT32(0U, marked());
    TEST_ASSERT_TRUE(guards_hold());
}

/* ---- The rounded rectangle ---- */

#define RR_SIDE_MAX 40U    /**< The longest side a rounded rectangle case draws. */
#define RR_GUARD    0x5AU  /**< What a rounded rectangle's buffer holds before a call; neither 0 nor a mark. */

/** @brief A rounded rectangle's mask, a guard of GUARD_LEN bytes after its largest. */
static uint8_t s_rr[(RR_SIDE_MAX * RR_SIDE_MAX) + GUARD_LEN];

/** @brief A circle's mask, the rounded rectangle's to compare. */
static uint8_t s_circ[RR_SIDE_MAX * RR_SIDE_MAX];

/** @brief Fill the rounded rectangle's buffer, its guard included, with RR_GUARD. */
static void rr_fresh(void)
{
    (void)memset(s_rr, (int32_t)RR_GUARD, sizeof(s_rr));
}

/** @brief Whether every byte of the rounded rectangle's buffer still holds RR_GUARD. */
static bool rr_untouched(void)
{
    bool ok = true;

    for ( uint32_t i = 0U; i < sizeof(s_rr); i++ )
    {
        if ( (uint8_t)RR_GUARD != s_rr[i] )
        {
            ok = false;
        }
    }
    return ok;
}

/** @brief Whether the guard after a w x h mask still holds RR_GUARD. */
static bool rr_guard_holds(uint32_t w, uint32_t h)
{
    bool ok = true;

    for ( uint32_t i = 0U; i < GUARD_LEN; i++ )
    {
        if ( (uint8_t)RR_GUARD != s_rr[(w * h) + i] )
        {
            ok = false;
        }
    }
    return ok;
}

/** @brief A circle of radius r about (r, r) in a fresh w x h mask, s_circ. */
static void circ_of(uint32_t w, uint32_t h, uint32_t r)
{
    kstage_px_pic_t pic;

    (void)memset(s_circ, 0, sizeof(s_circ));
    pic.px  = s_circ;
    pic.w   = w;
    pic.h   = h;
    pic.fmt = KSTAGE_FMT_A8;
    kstage_px_ellipse_mask(&pic, fx((int32_t)r), fx((int32_t)r), fx((int32_t)r), fx((int32_t)r));
}

TEST_CASE("a rounded rectangle of radius 0 is whole", "[kstage_px]")
{
    rr_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_rr, 9U, 5U, 0U));
    for ( uint32_t i = 0U; i < (9U * 5U); i++ )
    {
        TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[i]);
    }
    TEST_ASSERT_TRUE(rr_guard_holds(9U, 5U));

    /* One pixel is a mask too. */
    rr_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_rr, 1U, 1U, 0U));
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[0]);
    TEST_ASSERT_TRUE(rr_guard_holds(1U, 1U));
}

TEST_CASE("a rounded rectangle's corner quadrant equals a circle of the same radius", "[kstage_px]")
{
    /* 30 x 20, radius 8: its top left 8 x 8 is the circle's about (8, 8). */
    rr_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_rr, 30U, 20U, 8U));
    circ_of(30U, 20U, 8U);
    for ( uint32_t y = 0U; y < 8U; y++ )
    {
        for ( uint32_t x = 0U; x < 8U; x++ )
        {
            TEST_ASSERT_EQUAL_UINT8(s_circ[(y * 30U) + x], s_rr[(y * 30U) + x]);
        }
    }
    /* Every byte is written: 0 outside, whole inside. */
    for ( uint32_t i = 0U; i < (30U * 20U); i++ )
    {
        TEST_ASSERT_TRUE((0U == s_rr[i]) || (KSTAGE_OPAQUE == s_rr[i]));
    }
    TEST_ASSERT_EQUAL_UINT8(0U, s_rr[0]);
    TEST_ASSERT_TRUE(rr_guard_holds(30U, 20U));

    /* A 2r square of radius r is the circle, byte for byte, its 2r x 2r corner whole. */
    for ( uint32_t r = 1U; r <= (RR_SIDE_MAX / 2U); r++ )
    {
        rr_fresh();
        TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_rr, r * 2U, r * 2U, r));
        circ_of(r * 2U, r * 2U, r);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(s_circ, s_rr, (r * 2U) * (r * 2U));
        TEST_ASSERT_TRUE(rr_guard_holds(r * 2U, r * 2U));
    }
}

TEST_CASE("a rounded rectangle is symmetric across both axes", "[kstage_px]")
{
    uint32_t const w = 23U;
    uint32_t const h = 17U;

    rr_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_rr, w, h, 6U));
    for ( uint32_t y = 0U; y < h; y++ )
    {
        for ( uint32_t x = 0U; x < w; x++ )
        {
            uint8_t const v = s_rr[(y * w) + x];

            TEST_ASSERT_EQUAL_UINT8(v, s_rr[(y * w) + ((w - 1U) - x)]);
            TEST_ASSERT_EQUAL_UINT8(v, s_rr[(((h - 1U) - y) * w) + x]);
        }
    }
    /* The straight edges are whole between the corners. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[w / 2U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[(h / 2U) * w]);
    TEST_ASSERT_TRUE(rr_guard_holds(w, h));
}

TEST_CASE("a radius of half the shorter side makes a pill", "[kstage_px]")
{
    uint32_t const w = 14U;
    uint32_t const h = 40U;

    rr_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_rr, w, h, 7U));
    for ( uint32_t x = 0U; x < w; x++ )
    {
        TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[(20U * w) + x]);
    }
    TEST_ASSERT_EQUAL_UINT8(0U, s_rr[0]);
    TEST_ASSERT_EQUAL_UINT8(0U, s_rr[w - 1U]);
    TEST_ASSERT_EQUAL_UINT8(0U, s_rr[(h - 1U) * w]);
    TEST_ASSERT_EQUAL_UINT8(0U, s_rr[(h * w) - 1U]);
    /* Its top row is the circle's: the middle pixels alone. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[6U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[7U]);
    TEST_ASSERT_TRUE(rr_guard_holds(w, h));

    /* An odd shorter side keeps half of it, rounded down. */
    rr_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_rr, 15U, 9U, 4U));
    TEST_ASSERT_TRUE(rr_guard_holds(15U, 9U));
}

TEST_CASE("a rounded rectangle refuses a radius past half, a NULL mask, a 0 or 4097 side, and writes nothing",
          "[kstage_px]")
{
    rr_fresh();
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, 14U, 40U, 8U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, 15U, 9U, 5U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, 1U, 1U, 1U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, 4U, 4U, UINT32_MAX));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(NULL, 4U, 4U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, 0U, 4U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, 4U, 0U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, KSTAGE_TEX_SIDE_MAX + 1U, 1U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_px_rrect_mask(s_rr, 1U, KSTAGE_TEX_SIDE_MAX + 1U, 0U));
    TEST_ASSERT_TRUE(rr_untouched());
}
