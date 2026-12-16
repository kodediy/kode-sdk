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

/** @brief The mask's coverage summed, in KSTAGE_OPAQUE parts of a pixel. */
static uint32_t cover_sum(void)
{
    uint32_t n = 0U;

    for ( uint32_t y = 0U; y < PIC_H; y++ )
    {
        for ( uint32_t x = 0U; x < PIC_W; x++ )
        {
            n += at(x, y);
        }
    }
    return n;
}

/** @brief Whether a coverage sum is an area, in pixels, within a part in a thousand of it. */
static bool sum_near(uint32_t sum, double area, double per_mille)
{
    double const got = (double)sum / (double)KSTAGE_OPAQUE;
    double       d   = got - area;

    if ( 0.0 > d )
    {
        d = -d;
    }
    return d <= ((area * per_mille) / 1000.0);
}

TEST_CASE("an ellipse of equal radii lays a circle's coverage: whole inside, 0 outside, the part between",
          "[kstage_px]")
{
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(5), fx(5), fx(2), fx(2));
    /* The four pixels about the centre lie wholly inside. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, at(4U, 4U));
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, at(5U, 4U));
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, at(4U, 5U));
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, at(5U, 5U));
    /* Past the radius nothing; across the edge a part. */
    TEST_ASSERT_EQUAL_UINT8(0U, at(2U, 5U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(7U, 5U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(5U, 7U));
    TEST_ASSERT_TRUE((0U < at(3U, 4U)) && (KSTAGE_OPAQUE > at(3U, 4U)));
    TEST_ASSERT_TRUE((0U < at(3U, 3U)) && (KSTAGE_OPAQUE > at(3U, 3U)));
    TEST_ASSERT_TRUE(at(3U, 3U) < at(3U, 4U));
    /* Mirrored about its centre, and pi r^2 in all within 0.5 %. */
    for ( uint32_t y = 2U; y < PIC_H; y++ )
    {
        for ( uint32_t x = 2U; x < PIC_W; x++ )
        {
            TEST_ASSERT_EQUAL_UINT8(at(x, y), at(9U - x, y));
            TEST_ASSERT_EQUAL_UINT8(at(x, y), at(x, 9U - y));
        }
    }
    TEST_ASSERT_TRUE(sum_near(cover_sum(), 3.14159265 * 4.0, 5.0));

    /* Cut at the corner: a quarter of it. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, 0, 0, fx(2), fx(2));
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, at(0U, 0U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(2U, 0U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(0U, 2U));
    TEST_ASSERT_EQUAL_UINT8(at(1U, 0U), at(0U, 1U));
    TEST_ASSERT_TRUE(sum_near(cover_sum(), 3.14159265, 5.0));

    /* Far off, of no radius, and into no mask. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, -fx(50), fx(4), fx(40), fx(40));
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), 0, 0);
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), -fx(3), -fx(3));
    kstage_px_ellipse_mask(NULL, fx(4), fx(4), fx(3), fx(3));
    TEST_ASSERT_EQUAL_UINT32(0U, cover_sum());

    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(1000), fx(1000));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, marked());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("an ellipse lays its coverage, each radius its own", "[kstage_px]")
{
    /* 3 across, 1 down about (4, 4): rows 3 and 4, columns 1 to 6, each a part. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), fx(1));
    for ( uint32_t x = 0U; x < PIC_W; x++ )
    {
        TEST_ASSERT_EQUAL_UINT8(0U, at(x, 2U));
        TEST_ASSERT_EQUAL_UINT8(0U, at(x, 5U));
        TEST_ASSERT_EQUAL_UINT8(at(x, 3U), at(x, 4U));
        TEST_ASSERT_EQUAL_UINT8(at(x, 3U), at((PIC_W - 1U) - x, 3U));
    }
    TEST_ASSERT_EQUAL_UINT8(0U, at(0U, 3U));
    TEST_ASSERT_EQUAL_UINT8(0U, at(7U, 4U));
    TEST_ASSERT_TRUE(0U < at(1U, 3U));
    TEST_ASSERT_TRUE(at(1U, 3U) < at(2U, 3U));
    TEST_ASSERT_TRUE(at(3U, 3U) < KSTAGE_OPAQUE);
    TEST_ASSERT_TRUE(sum_near(cover_sum(), 3.14159265 * 3.0, 10.0));

    /* The same upright: columns 3 and 4, rows 1 to 6. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(1), fx(3));
    for ( uint32_t y = 0U; y < PIC_H; y++ )
    {
        TEST_ASSERT_EQUAL_UINT8(0U, at(2U, y));
        TEST_ASSERT_EQUAL_UINT8(0U, at(5U, y));
        TEST_ASSERT_EQUAL_UINT8(at(3U, y), at(4U, y));
        TEST_ASSERT_EQUAL_UINT8(at(3U, y), at(3U, (PIC_H - 1U) - y));
    }
    TEST_ASSERT_EQUAL_UINT8(0U, at(3U, 0U));
    TEST_ASSERT_TRUE(0U < at(3U, 1U));
    TEST_ASSERT_TRUE(sum_near(cover_sum(), 3.14159265 * 3.0, 10.0));

    /* Either radius of 0 or less marks nothing. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), 0);
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), -fx(1), fx(3));
    TEST_ASSERT_EQUAL_UINT32(0U, cover_sum());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("coverage laid over coverage keeps the greater of the two", "[kstage_px]")
{
    uint8_t once[PIC_W * PIC_H];

    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), fx(3));
    (void)memcpy(once, &s_mem[GUARD_LEN], sizeof(once));
    /* The same circle again changes nothing. */
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), fx(3));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(once, &s_mem[GUARD_LEN], sizeof(once));
    /* A smaller one inside it neither darkens nor lightens a pixel. */
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(2), fx(2));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(once, &s_mem[GUARD_LEN], sizeof(once));
    /* One beside it: each pixel the greater of the two. */
    mask_fresh();
    kstage_px_ellipse_mask(&s_mask, fx(5), fx(4), fx(3), fx(3));

    uint8_t other[PIC_W * PIC_H];

    (void)memcpy(other, &s_mem[GUARD_LEN], sizeof(other));
    kstage_px_ellipse_mask(&s_mask, fx(4), fx(4), fx(3), fx(3));
    for ( uint32_t i = 0U; i < (PIC_W * PIC_H); i++ )
    {
        uint8_t want = once[i];

        if ( other[i] > want )
        {
            want = other[i];
        }
        TEST_ASSERT_EQUAL_UINT8(want, s_mem[GUARD_LEN + i]);
    }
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
    /* Every byte is written: the cross between the corners whole, each
     * corner the circle's, the outer corner pixel 0. */
    for ( uint32_t y = 0U; y < 20U; y++ )
    {
        for ( uint32_t x = 0U; x < 30U; x++ )
        {
            bool const corner = ((x < 8U) || (x >= 22U)) && ((y < 8U) || (y >= 12U));

            if ( !corner )
            {
                TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_rr[(y * 30U) + x]);
            }
        }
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
    /* Its top row is the circle's: the middle pixels the most, a part. */
    circ_of(w, w, 7U);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(s_circ, s_rr, w * 7U);
    TEST_ASSERT_EQUAL_UINT8(s_rr[6U], s_rr[7U]);
    TEST_ASSERT_TRUE((s_rr[5U] < s_rr[6U]) && (KSTAGE_OPAQUE > s_rr[6U]));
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

/* ---- Coverage: area, symmetry, the ends of a pill ---- */

#define BIG_SIDE 200U  /**< A 200 px circle's mask. */

/** @brief A mask as large as a 200 px circle. */
static uint8_t s_big[BIG_SIDE * BIG_SIDE];

/** @brief A clear w x h mask over s_big. */
static kstage_px_pic_t big_fresh(uint32_t w, uint32_t h)
{
    kstage_px_pic_t pic;

    (void)memset(s_big, 0, sizeof(s_big));
    pic.px  = s_big;
    pic.w   = w;
    pic.h   = h;
    pic.fmt = KSTAGE_FMT_A8;
    return pic;
}

/** @brief The coverage of the first w x h bytes of s_big, summed. */
static uint32_t big_sum(uint32_t w, uint32_t h)
{
    uint32_t n = 0U;

    for ( uint32_t i = 0U; i < (w * h); i++ )
    {
        n += s_big[i];
    }
    return n;
}

/** @brief Whether a w x h mask in s_big is its own mirror across both axes. */
static bool big_mirrored(uint32_t w, uint32_t h)
{
    bool ok = true;

    for ( uint32_t y = 0U; y < h; y++ )
    {
        for ( uint32_t x = 0U; x < w; x++ )
        {
            uint8_t const v = s_big[(y * w) + x];

            if ( (v != s_big[(y * w) + ((w - 1U) - x)]) || (v != s_big[(((h - 1U) - y) * w) + x]) )
            {
                ok = false;
            }
        }
    }
    return ok;
}

TEST_CASE("a circle's coverage sums to pi r^2 within 0.5 %, a 200 px one's included", "[kstage_px]")
{
    static const uint32_t radii[] = { 3U, 8U, 20U, 57U, 100U };

    for ( uint32_t i = 0U; i < (sizeof(radii) / sizeof(radii[0])); i++ )
    {
        uint32_t const        r    = radii[i];
        kstage_px_pic_t const pic  = big_fresh(r * 2U, r * 2U);
        double const          area = 3.14159265358979 * (double)r * (double)r;

        kstage_px_ellipse_mask(&pic, fx((int32_t)r), fx((int32_t)r), fx((int32_t)r), fx((int32_t)r));
        TEST_ASSERT_TRUE(sum_near(big_sum(r * 2U, r * 2U), area, 5.0));
    }
    /* Off the grid: a centre on a pixel's middle, a radius of 7 1/3. */
    {
        kstage_px_pic_t const pic  = big_fresh(21U, 21U);
        int32_t const         r    = fx(7) + (KSTAGE_FX_ONE / 3);
        double const          rr   = 7.0 + (1.0 / 3.0);

        kstage_px_ellipse_mask(&pic, fx(10) + (KSTAGE_FX_ONE / 2), fx(10) + (KSTAGE_FX_ONE / 2), r, r);
        TEST_ASSERT_TRUE(sum_near(big_sum(21U, 21U), 3.14159265358979 * rr * rr, 5.0));
        TEST_ASSERT_TRUE(big_mirrored(21U, 21U));
    }
}

TEST_CASE("a round shape about its mask's middle is its own mirror across both axes", "[kstage_px]")
{
    /* Circles and ellipses, even and odd masks, whole and fractional radii. */
    for ( uint32_t n = 2U; n <= 41U; n++ )
    {
        kstage_px_pic_t pic   = big_fresh(n, n);
        int32_t const   mid   = (int32_t)(n * (uint32_t)KSTAGE_FX_ONE) / 2;
        int32_t const   r     = mid - (KSTAGE_FX_ONE / 5);

        kstage_px_ellipse_mask(&pic, mid, mid, r, r);
        TEST_ASSERT_TRUE(big_mirrored(n, n));

        pic = big_fresh(n + 7U, n);
        kstage_px_ellipse_mask(&pic, (int32_t)((n + 7U) * (uint32_t)KSTAGE_FX_ONE) / 2, mid,
                               (int32_t)((n + 7U) * (uint32_t)KSTAGE_FX_ONE) / 2, r);
        TEST_ASSERT_TRUE(big_mirrored(n + 7U, n));

        TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_big, n + 9U, n, n / 2U));
        TEST_ASSERT_TRUE(big_mirrored(n + 9U, n));
        TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_big, n + 9U, n, n / 3U));
        TEST_ASSERT_TRUE(big_mirrored(n + 9U, n));
    }
}

TEST_CASE("a pill's ends are a circle's halves of the same radius", "[kstage_px]")
{
    for ( uint32_t r = 1U; r <= (RR_SIDE_MAX / 2U); r++ )
    {
        uint32_t const side = r * 2U;

        circ_of(side, side, r);
        for ( uint32_t run = 0U; run <= 9U; run += 3U )
        {
            uint32_t const w = side + run;

            /* Across: the left r columns are the circle's left half, the right its right. */
            TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_big, w, side, r));
            for ( uint32_t y = 0U; y < side; y++ )
            {
                TEST_ASSERT_EQUAL_UINT8_ARRAY(&s_circ[y * side], &s_big[y * w], r);
                TEST_ASSERT_EQUAL_UINT8_ARRAY(&s_circ[(y * side) + r], &s_big[(y * w) + (w - r)], r);
                for ( uint32_t x = r; x < (w - r); x++ )
                {
                    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_big[(y * w) + x]);
                }
            }
            /* Upright: the top r rows are the circle's top half. */
            TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_big, side, w, r));
            TEST_ASSERT_EQUAL_UINT8_ARRAY(s_circ, s_big, side * r);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(&s_circ[side * r], &s_big[side * (w - r)], side * r);
        }
    }
}

/** @brief How far a pixel's nearer edge lies from the line at 30, in pixels. */
static double near_of(uint32_t x)
{
    double d = 29.0 - (double)x;

    if ( x >= 30U )
    {
        d = (double)x - 30.0;
    }
    return d;
}

TEST_CASE("a circle's pixels wholly inside are whole, wholly outside 0, and its edge has many levels",
          "[kstage_px]")
{
    kstage_px_pic_t const pic = big_fresh(60U, 60U);
    double const          r   = 23.5;
    bool                  seen[KSTAGE_OPAQUE + 1U];
    uint32_t              levels = 0U;

    (void)memset(seen, 0, sizeof(seen));
    kstage_px_ellipse_mask(&pic, fx(30), fx(30), fx(23) + (KSTAGE_FX_ONE / 2), fx(23) + (KSTAGE_FX_ONE / 2));
    for ( uint32_t y = 0U; y < 60U; y++ )
    {
        for ( uint32_t x = 0U; x < 60U; x++ )
        {
            /* The pixel's nearest and farthest points from the centre (30, 30). */
            double const nx = near_of(x);
            double const ny = near_of(y);
            double const ox = nx + 1.0;
            double const oy = ny + 1.0;
            uint8_t const v  = s_big[(y * 60U) + x];

            if ( ((ox * ox) + (oy * oy)) <= (r * r) )
            {
                TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, v);
            }
            else if ( ((nx * nx) + (ny * ny)) >= (r * r) )
            {
                TEST_ASSERT_EQUAL_UINT8(0U, v);
            }
            else
            {
                /* Across the edge: a part. */
            }
            if ( !seen[v] )
            {
                seen[v] = true;
                levels++;
            }
        }
    }
    TEST_ASSERT_TRUE(levels >= 16U);
}
