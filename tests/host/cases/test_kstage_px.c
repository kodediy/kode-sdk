/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_px.c
 * @brief The stage's pixel loops, judged pixel by pixel on a small picture.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kstage_px.h"

#define PIC_W      8U       /**< The destination's width. */
#define PIC_H      8U       /**< The destination's height. */
#define PIC_STRIDE 12U      /**< Its stride: four columns of guard after each row. */
#define GUARD_ROWS 3U       /**< Rows of guard above and below it. */
#define GUARD      0xA5A5U  /**< What a guard pixel holds; never a drawn colour here. */
#define BG         0x0000U  /**< The destination's background: black. */

#define WHITE      0xFFFFFFUL  /**< 0xRRGGBB. */
#define RED        0xFF0000UL  /**< 0xRRGGBB. */
#define HALF       128U        /**< Half of KSTAGE_OPAQUE, rounded up. */
#define GREY_HALF  0x8410U     /**< White at 128 over black, in RGB565. */
#define RED_565    0xF800U     /**< Red in RGB565. */
#define WHITE_565  0xFFFFU     /**< White in RGB565. */

/** @brief The destination with guard rows around it and guard columns after each row. */
static uint16_t s_mem[(PIC_H + (2U * GUARD_ROWS)) * PIC_STRIDE];

/** @brief The destination over s_mem, its clip the whole picture. */
static kstage_px_dst_t s_dst;

/** @brief A whole number of pixels in 16.16. */
static int32_t fx(int32_t px)
{
    return px * KSTAGE_FX_ONE;
}

/** @brief Fill the picture with BG and the guards with GUARD. */
static void pic_fresh(void)
{
    for ( size_t i = 0U; i < (sizeof(s_mem) / sizeof(s_mem[0])); i++ )
    {
        s_mem[i] = (uint16_t)GUARD;
    }
    s_dst.px     = &s_mem[GUARD_ROWS * PIC_STRIDE];
    s_dst.w      = PIC_W;
    s_dst.h      = PIC_H;
    s_dst.stride = PIC_STRIDE;
    s_dst.clip   = (kstage_px_rect_t){ 0, 0, (int32_t)PIC_W, (int32_t)PIC_H };
    for ( uint32_t y = 0U; y < PIC_H; y++ )
    {
        for ( uint32_t x = 0U; x < PIC_W; x++ )
        {
            s_dst.px[(y * PIC_STRIDE) + x] = (uint16_t)BG;
        }
    }
}

/** @brief One pixel of the picture. */
static uint16_t at(uint32_t x, uint32_t y)
{
    return s_dst.px[(y * PIC_STRIDE) + x];
}

/** @brief Whether every guard pixel still holds GUARD. */
static bool guards_hold(void)
{
    bool ok = true;

    for ( uint32_t row = 0U; row < (PIC_H + (2U * GUARD_ROWS)); row++ )
    {
        for ( uint32_t col = 0U; col < PIC_STRIDE; col++ )
        {
            const bool inside = (row >= GUARD_ROWS) && (row < (GUARD_ROWS + PIC_H)) && (col < PIC_W);

            if ( !inside && ((uint16_t)GUARD != s_mem[(row * PIC_STRIDE) + col]) )
            {
                ok = false;
            }
        }
    }
    return ok;
}

/** @brief How many pixels of the picture are not BG. */
static uint32_t drawn(void)
{
    uint32_t n = 0U;

    for ( uint32_t y = 0U; y < PIC_H; y++ )
    {
        for ( uint32_t x = 0U; x < PIC_W; x++ )
        {
            if ( (uint16_t)BG != at(x, y) )
            {
                n++;
            }
        }
    }
    return n;
}

/** @brief A 3 x 2 RGB565 source of the values 1 to 6, row by row. */
static const uint16_t SRC6[6] = { 1U, 2U, 3U, 4U, 5U, 6U };

/** @brief The source over SRC6. */
static kstage_px_src_t src6(void)
{
    return (kstage_px_src_t){ SRC6, 3U, 2U, 3U, KSTAGE_FMT_RGB565 };
}

/** @brief A transform of a whole w x h source into a box at (x, y) of bw x bh pixels. */
static kstage_px_xform_t xf_of(int32_t w, int32_t h, int32_t x, int32_t y, int32_t bw, int32_t bh)
{
    return (kstage_px_xform_t){ { 0, 0, w, h }, { fx(x), fx(y), fx(bw), fx(bh) },
                                false, false, 0U, (uint8_t)KSTAGE_OPAQUE, 0UL };
}

/** @brief Assert the block of the picture at (x, y), w wide, holds @p want row by row. */
static void block_is(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint16_t *want)
{
    for ( uint32_t r = 0U; r < h; r++ )
    {
        for ( uint32_t c = 0U; c < w; c++ )
        {
            TEST_ASSERT_EQUAL_HEX16(want[(r * w) + c], at(x + c, y + r));
        }
    }
}

TEST_CASE("a colour becomes its RGB565 pixel", "[kstage_px]")
{
    TEST_ASSERT_EQUAL_HEX16(RED_565, kstage_px_rgb565(RED));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, kstage_px_rgb565(WHITE));
    TEST_ASSERT_EQUAL_HEX16(0x07E0U, kstage_px_rgb565(0x00FF00UL));
    TEST_ASSERT_EQUAL_HEX16(0x001FU, kstage_px_rgb565(0x0000FFUL));
    TEST_ASSERT_EQUAL_HEX16(0x0000U, kstage_px_rgb565(0x070300UL));
}

TEST_CASE("a fill is opaque, half or nothing, and stays in its box", "[kstage_px]")
{
    kstage_px_box_t box = { fx(1), fx(2), fx(3), fx(2) };

    pic_fresh();
    kstage_px_fill(&s_dst, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(6U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(1U, 2U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 3U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(4U, 3U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(1U, 4U));

    pic_fresh();
    kstage_px_fill(&s_dst, &box, WHITE, (uint8_t)HALF);
    TEST_ASSERT_EQUAL_HEX16(GREY_HALF, at(2U, 2U));

    pic_fresh();
    kstage_px_fill(&s_dst, &box, WHITE, 0U);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());

    /* Half a pixel in: the box [1.5, 2.5) holds the centre of column 1, not 2. */
    pic_fresh();
    box = (kstage_px_box_t){ fx(1) + (KSTAGE_FX_ONE / 2), 0, fx(1), fx(1) };
    kstage_px_fill(&s_dst, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(1U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(1U, 0U));

    /* Sizes of nothing and below. */
    pic_fresh();
    box = (kstage_px_box_t){ fx(1), fx(1), 0, fx(2) };
    kstage_px_fill(&s_dst, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    box = (kstage_px_box_t){ fx(1), fx(1), fx(2), -fx(2) };
    kstage_px_fill(&s_dst, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_fill(&s_dst, NULL, RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_fill(NULL, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a fill is cut at every edge, by the picture and by the clip", "[kstage_px]")
{
    kstage_px_box_t box = { -fx(100), -fx(100), fx(300), fx(300) };

    pic_fresh();
    kstage_px_fill(&s_dst, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, drawn());
    TEST_ASSERT_TRUE(guards_hold());

    pic_fresh();
    s_dst.clip = (kstage_px_rect_t){ 2, 3, 2, 2 };
    kstage_px_fill(&s_dst, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(4U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(2U, 3U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 4U));

    /* A clip wider than the picture is cut to it. */
    pic_fresh();
    s_dst.clip = (kstage_px_rect_t){ -5, -5, 100, 100 };
    kstage_px_fill(&s_dst, &box, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, drawn());
    TEST_ASSERT_TRUE(guards_hold());

    /* Wholly outside, on each side. */
    pic_fresh();
    const kstage_px_box_t outside[4] = {
        { -fx(3), fx(0), fx(3), fx(3) }, { fx(PIC_W), fx(0), fx(3), fx(3) },
        { fx(0), -fx(3), fx(3), fx(3) }, { fx(0), fx(PIC_H), fx(3), fx(3) },
    };
    for ( uint32_t i = 0U; i < 4U; i++ )
    {
        kstage_px_fill(&s_dst, &outside[i], RED, (uint8_t)KSTAGE_OPAQUE);
    }
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("an RGB565 source is copied whole, or blended by the opacity", "[kstage_px]")
{
    const kstage_px_src_t   src  = src6();
    kstage_px_xform_t       xf   = xf_of(3, 2, 2, 1, 3, 2);
    static const uint16_t   same[6] = { 1U, 2U, 3U, 4U, 5U, 6U };

    pic_fresh();
    kstage_px_blit(&s_dst, &src, &xf);
    block_is(2U, 1U, 3U, 2U, same);
    TEST_ASSERT_EQUAL_UINT32(6U, drawn());

    /* Part of the source: the rectangle from (1, 0), 2 x 2. */
    pic_fresh();
    xf.from = (kstage_px_rect_t){ 1, 0, 2, 2 };
    xf.to   = (kstage_px_box_t){ 0, 0, fx(2), fx(2) };
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t part[4] = { 2U, 3U, 5U, 6U };
    block_is(0U, 0U, 2U, 2U, part);

    static const uint16_t white[1] = { (uint16_t)WHITE_565 };
    const kstage_px_src_t one = { white, 1U, 1U, 1U, KSTAGE_FMT_RGB565 };

    pic_fresh();
    xf = xf_of(1, 1, 0, 0, 1, 1);
    xf.opacity = (uint8_t)HALF;
    kstage_px_blit(&s_dst, &one, &xf);
    TEST_ASSERT_EQUAL_HEX16(GREY_HALF, at(0U, 0U));

    xf.opacity = 0U;
    xf.to.x    = fx(1);
    kstage_px_blit(&s_dst, &one, &xf);
    TEST_ASSERT_EQUAL_HEX16(BG, at(1U, 0U));
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a BGRA8888 source is blended by its alpha times the opacity", "[kstage_px]")
{
    /* Blue first in memory, red third: the accelerator's order. */
    static const uint8_t px[4U * KSTAGE_BGRA_BYTES] = {
        0x00U, 0x00U, 0xFFU, 0xFFU,   /* red, opaque     */
        0xFFU, 0xFFU, 0xFFU, 0x80U,   /* white, half     */
        0xFFU, 0xFFU, 0xFFU, 0x00U,   /* white, none     */
        0xFFU, 0xFFU, 0xFFU, 0xFFU,   /* white, opaque   */
    };
    const kstage_px_src_t src = { px, 4U, 1U, 4U, KSTAGE_FMT_BGRA8888 };
    kstage_px_xform_t     xf  = xf_of(4, 1, 0, 0, 4, 1);

    pic_fresh();
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(GREY_HALF, at(1U, 0U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(2U, 0U));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, at(3U, 0U));

    /* The opacity scales every pixel's alpha. */
    pic_fresh();
    xf.opacity = (uint8_t)HALF;
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_HEX16(BG, at(2U, 0U));
    TEST_ASSERT_EQUAL_HEX16(GREY_HALF, at(3U, 0U));
    TEST_ASSERT_EQUAL_HEX16(0x4208U, at(1U, 0U));
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("an A8 mask is drawn in one colour by its coverage", "[kstage_px]")
{
    static const uint8_t  mask[3] = { 0xFFU, 0x80U, 0x00U };
    const kstage_px_src_t src     = { mask, 3U, 1U, 3U, KSTAGE_FMT_A8 };
    kstage_px_xform_t     xf      = xf_of(3, 1, 0, 0, 3, 1);

    pic_fresh();
    xf.rgb = RED;
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(0x8000U, at(1U, 0U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(2U, 0U));

    pic_fresh();
    xf.rgb     = WHITE;
    xf.opacity = (uint8_t)HALF;
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_HEX16(GREY_HALF, at(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(2U, 0U));
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a blit is cut at each edge of the picture and of the clip", "[kstage_px]")
{
    const kstage_px_src_t src = src6();
    kstage_px_xform_t     xf  = xf_of(3, 2, -1, 0, 3, 2);

    /* Left: the first column falls off. */
    pic_fresh();
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t left[4] = { 2U, 3U, 5U, 6U };
    block_is(0U, 0U, 2U, 2U, left);
    TEST_ASSERT_EQUAL_UINT32(4U, drawn());

    /* Right: only the first column lands, in the last. */
    pic_fresh();
    xf.to.x = fx((int32_t)PIC_W - 1);
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t right[2] = { 1U, 4U };
    block_is(PIC_W - 1U, 0U, 1U, 2U, right);
    TEST_ASSERT_EQUAL_UINT32(2U, drawn());

    /* Top and bottom. */
    pic_fresh();
    xf.to.x = 0;
    xf.to.y = -fx(1);
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t top[3] = { 4U, 5U, 6U };
    block_is(0U, 0U, 3U, 1U, top);
    xf.to.y = fx((int32_t)PIC_H - 1);
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t bottom[3] = { 1U, 2U, 3U };
    block_is(0U, PIC_H - 1U, 3U, 1U, bottom);
    TEST_ASSERT_EQUAL_UINT32(6U, drawn());

    /* The clip: only (1, 1) of the six. */
    pic_fresh();
    s_dst.clip = (kstage_px_rect_t){ 1, 1, 1, 1 };
    xf.to.y    = 0;
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_UINT32(1U, drawn());
    TEST_ASSERT_EQUAL_HEX16(5U, at(1U, 1U));

    /* Wholly outside. */
    pic_fresh();
    xf.to.x = fx((int32_t)PIC_W);
    kstage_px_blit(&s_dst, &src, &xf);
    xf.to.x = -fx(3);
    kstage_px_blit(&s_dst, &src, &xf);
    xf.to   = (kstage_px_box_t){ 0, -fx(2), fx(3), fx(2) };
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a blit scales by 2 and by 0.5, nearest neighbour", "[kstage_px]")
{
    const kstage_px_src_t src = src6();
    kstage_px_xform_t     xf  = xf_of(3, 2, 0, 0, 6, 4);

    pic_fresh();
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t twice[24] = {
        1U, 1U, 2U, 2U, 3U, 3U,
        1U, 1U, 2U, 2U, 3U, 3U,
        4U, 4U, 5U, 5U, 6U, 6U,
        4U, 4U, 5U, 5U, 6U, 6U,
    };
    block_is(0U, 0U, 6U, 4U, twice);
    TEST_ASSERT_EQUAL_UINT32(24U, drawn());

    /* Half of a 4 x 4: the centres land on the odd columns and rows. */
    static const uint16_t big[16] = {
        1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U,
    };
    const kstage_px_src_t src16 = { big, 4U, 4U, 4U, KSTAGE_FMT_RGB565 };

    pic_fresh();
    xf = xf_of(4, 4, 1, 1, 2, 2);
    kstage_px_blit(&s_dst, &src16, &xf);
    static const uint16_t half[4] = { 6U, 8U, 14U, 16U };
    block_is(1U, 1U, 2U, 2U, half);
    TEST_ASSERT_EQUAL_UINT32(4U, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a blit mirrors across and down", "[kstage_px]")
{
    const kstage_px_src_t src = src6();
    kstage_px_xform_t     xf  = xf_of(3, 2, 0, 0, 3, 2);

    pic_fresh();
    xf.across = true;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t across[6] = { 3U, 2U, 1U, 6U, 5U, 4U };
    block_is(0U, 0U, 3U, 2U, across);

    pic_fresh();
    xf.across = false;
    xf.down   = true;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t down[6] = { 4U, 5U, 6U, 1U, 2U, 3U };
    block_is(0U, 0U, 3U, 2U, down);

    pic_fresh();
    xf.across = true;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t both[6] = { 6U, 5U, 4U, 3U, 2U, 1U };
    block_is(0U, 0U, 3U, 2U, both);
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a blit turns by each quarter, clockwise, after its mirror", "[kstage_px]")
{
    const kstage_px_src_t src = src6();
    kstage_px_xform_t     xf  = xf_of(3, 2, 0, 0, 2, 3);

    pic_fresh();
    xf.turns = 1U;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t one[6] = { 4U, 1U, 5U, 2U, 6U, 3U };
    block_is(0U, 0U, 2U, 3U, one);
    TEST_ASSERT_EQUAL_UINT32(6U, drawn());

    pic_fresh();
    xf       = xf_of(3, 2, 0, 0, 3, 2);
    xf.turns = 2U;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t two[6] = { 6U, 5U, 4U, 3U, 2U, 1U };
    block_is(0U, 0U, 3U, 2U, two);

    pic_fresh();
    xf       = xf_of(3, 2, 0, 0, 2, 3);
    xf.turns = 3U;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t three[6] = { 3U, 6U, 2U, 5U, 1U, 4U };
    block_is(0U, 0U, 2U, 3U, three);

    /* Mirrored across first, then a quarter turn. */
    pic_fresh();
    xf.turns  = 1U;
    xf.across = true;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t mirrored[6] = { 6U, 3U, 5U, 2U, 4U, 1U };
    block_is(0U, 0U, 2U, 3U, mirrored);

    /* A turned blit scaled by 2. */
    pic_fresh();
    xf        = xf_of(3, 2, 0, 0, 4, 6);
    xf.turns  = 1U;
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_HEX16(4U, at(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(4U, at(1U, 1U));
    TEST_ASSERT_EQUAL_HEX16(1U, at(2U, 0U));
    TEST_ASSERT_EQUAL_HEX16(3U, at(3U, 5U));
    TEST_ASSERT_EQUAL_UINT32(24U, drawn());

    /* A turn past three draws nothing. */
    pic_fresh();
    xf.turns = (uint8_t)KSTAGE_TURNS;
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a source or box of nothing, or a rectangle off the source, draws nothing",
          "[kstage_px]")
{
    const kstage_px_src_t src = src6();
    kstage_px_xform_t     xf  = xf_of(3, 2, 0, 0, 3, 2);

    pic_fresh();
    xf.from.w = 0;
    kstage_px_blit(&s_dst, &src, &xf);
    xf        = xf_of(3, 2, 0, 0, 3, 2);
    xf.from.h = -1;
    kstage_px_blit(&s_dst, &src, &xf);
    xf        = xf_of(3, 2, 0, 0, 0, 2);
    kstage_px_blit(&s_dst, &src, &xf);
    xf        = xf_of(3, 2, 0, 0, 3, -2);
    kstage_px_blit(&s_dst, &src, &xf);
    xf        = xf_of(3, 2, 0, 0, 3, 2);
    xf.from.x = 1;
    kstage_px_blit(&s_dst, &src, &xf);
    xf        = xf_of(3, 2, 0, 0, 3, 2);
    xf.from.y = -1;
    kstage_px_blit(&s_dst, &src, &xf);

    /* A box narrower than a pixel's centre reaches covers nothing. */
    xf      = xf_of(3, 2, 0, 0, 3, 2);
    xf.to.w = KSTAGE_FX_ONE / 4;
    kstage_px_blit(&s_dst, &src, &xf);

    const kstage_px_src_t empty = { SRC6, 0U, 2U, 3U, KSTAGE_FMT_RGB565 };
    xf = xf_of(0, 2, 0, 0, 3, 2);
    kstage_px_blit(&s_dst, &empty, &xf);
    const kstage_px_src_t bad = { SRC6, 3U, 2U, 3U, KSTAGE_FMT_COUNT };
    xf = xf_of(3, 2, 0, 0, 3, 2);
    kstage_px_blit(&s_dst, &bad, &xf);
    kstage_px_blit(&s_dst, NULL, &xf);
    kstage_px_blit(&s_dst, &src, NULL);
    kstage_px_blit(NULL, &src, &xf);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());
    TEST_ASSERT_TRUE(guards_hold());

    /* A pixel's centre in a box narrower than a pixel is one pixel, sampled
     * at the middle of the source's width. */
    xf      = xf_of(3, 2, 0, 0, 3, 2);
    xf.to.x = KSTAGE_FX_ONE / 4;
    xf.to.w = KSTAGE_FX_ONE / 2;
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_UINT32(2U, drawn());
    TEST_ASSERT_EQUAL_HEX16(2U, at(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(5U, at(0U, 1U));
}

TEST_CASE("no blit writes outside the picture, at any place, scale, mirror or turn",
          "[kstage_px]")
{
    static const int32_t sizes[4] = { 1, 3, 7, 23 };
    const kstage_px_src_t src = src6();
    kstage_px_xform_t     xf  = xf_of(3, 2, 0, 0, 3, 2);

    pic_fresh();
    for ( uint32_t s = 0U; s < 4U; s++ )
    {
        for ( int32_t pos = -30; pos <= 30; pos += 3 )
        {
            for ( uint32_t t = 0U; t < (KSTAGE_TURNS * 4U); t++ )
            {
                xf.turns  = (uint8_t)(t % KSTAGE_TURNS);
                xf.across = (0U != (t & 4U));
                xf.down   = (0U != (t & 8U));
                xf.to     = (kstage_px_box_t){ (pos * KSTAGE_FX_ONE) + (KSTAGE_FX_ONE / 3),
                                               (-pos * KSTAGE_FX_ONE) / 2, sizes[s] * KSTAGE_FX_ONE,
                                               (sizes[s] * KSTAGE_FX_ONE) + (KSTAGE_FX_ONE / 5) };
                kstage_px_blit(&s_dst, &src, &xf);
            }
        }
    }
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("an ellipse of equal radii fills the pixels whose centres are within its radius", "[kstage_px]")
{
    pic_fresh();
    kstage_px_ellipse(&s_dst, fx(5), fx(5), fx(2), fx(2), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(12U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(4U, 3U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(5U, 3U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(3U, 3U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 4U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(6U, 5U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(7U, 5U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(5U, 6U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(5U, 7U));

    /* Cut at the corner: a quarter of it. */
    pic_fresh();
    kstage_px_ellipse(&s_dst, 0, 0, fx(2), fx(2), WHITE, (uint8_t)HALF);
    TEST_ASSERT_EQUAL_UINT32(3U, drawn());
    TEST_ASSERT_EQUAL_HEX16(GREY_HALF, at(1U, 0U));

    /* Far off, large, of no radius, and of no opacity. */
    pic_fresh();
    kstage_px_ellipse(&s_dst, -fx(50), fx(4), fx(40), fx(40), RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_ellipse(&s_dst, fx(4), fx(4), 0, 0, RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_ellipse(&s_dst, fx(4), fx(4), -fx(3), -fx(3), RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_ellipse(&s_dst, fx(4), fx(4), fx(3), fx(3), RED, 0U);
    kstage_px_ellipse(NULL, fx(4), fx(4), fx(3), fx(3), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());

    pic_fresh();
    kstage_px_ellipse(&s_dst, fx(4), fx(4), fx(1000), fx(1000), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("an ellipse fills the pixels whose centres lie inside it, each radius its own", "[kstage_px]")
{
    /* 3 across, 1 down about (4, 4): rows 3 and 4, columns 1 to 6. */
    pic_fresh();
    kstage_px_ellipse(&s_dst, fx(4), fx(4), fx(3), fx(1), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(12U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(1U, 3U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(6U, 4U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(0U, 3U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(7U, 4U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(4U, 2U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(4U, 5U));

    /* The same turned upright: columns 3 and 4, rows 1 to 6. */
    pic_fresh();
    kstage_px_ellipse(&s_dst, fx(4), fx(4), fx(1), fx(3), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(12U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 1U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(4U, 6U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(3U, 0U));
    TEST_ASSERT_EQUAL_HEX16(BG, at(2U, 4U));

    /* Either radius of 0 or less draws nothing. */
    pic_fresh();
    kstage_px_ellipse(&s_dst, fx(4), fx(4), fx(3), 0, RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_ellipse(&s_dst, fx(4), fx(4), -fx(1), fx(3), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("a line draws the pixels from one end to the other, cut to the picture",
          "[kstage_px]")
{
    const int32_t h = KSTAGE_FX_ONE / 2;

    pic_fresh();
    kstage_px_line(&s_dst, fx(1) + h, fx(1) + h, fx(5) + h, fx(1) + h, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(5U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(1U, 1U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(5U, 1U));

    pic_fresh();
    kstage_px_line(&s_dst, fx(3) + h, fx(3) + h, h, h, WHITE, (uint8_t)HALF);
    TEST_ASSERT_EQUAL_UINT32(4U, drawn());
    for ( uint32_t i = 0U; i < 4U; i++ )
    {
        TEST_ASSERT_EQUAL_HEX16(GREY_HALF, at(i, i));
    }

    /* Steep: one pixel a row. */
    pic_fresh();
    kstage_px_line(&s_dst, fx(2) + h, h, fx(3) + h, fx(6) + h, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(7U, drawn());
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(2U, 0U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 6U));

    /* Off the picture on one side, through it, and wholly outside. */
    pic_fresh();
    kstage_px_line(&s_dst, -fx(10) + h, fx(2) + h, fx(3) + h, fx(2) + h, RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(4U, drawn());
    kstage_px_line(&s_dst, -fx(20), -fx(20), -fx(2), fx(30), RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_line(&s_dst, fx(20), fx(4), fx(40), fx(4), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(4U, drawn());

    pic_fresh();
    kstage_px_line(&s_dst, -fx(100), -fx(100), fx(100), fx(100), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(PIC_W, drawn());

    /* No length, no opacity. */
    pic_fresh();
    kstage_px_line(&s_dst, fx(2), fx(2), fx(2), fx(2), RED, (uint8_t)KSTAGE_OPAQUE);
    kstage_px_line(&s_dst, fx(1), fx(2), fx(5), fx(2), RED, 0U);
    kstage_px_line(NULL, fx(1), fx(2), fx(5), fx(2), RED, (uint8_t)KSTAGE_OPAQUE);
    TEST_ASSERT_EQUAL_UINT32(0U, drawn());
    TEST_ASSERT_TRUE(guards_hold());
}

#define WIDE_SIDE  100U  /**< A source side far larger than the box it is drawn into. */
#define TINY_BOX   3     /**< A box side of 3/65536 px: a scale of 0.0000005 on 100 px. */
#define TINY_IN    1     /**< How far before a pixel's centre the tiny box starts, 1/65536 px. */

/** @brief A 100 x 100 RGB565 source, each pixel 1 + its row times 100 plus its column. */
static uint16_t s_wide[WIDE_SIDE * WIDE_SIDE];

TEST_CASE("a box far narrower than a pixel draws the one pixel it holds, at every turn",
          "[kstage_px]")
{
    /* The centre sits a third into the box, so it samples a third into the
     * source, turned: (33, 33), (33, 66), (66, 66), (66, 33) as (column, row). */
    static const uint32_t want[KSTAGE_TURNS] = { 3334U, 6634U, 6667U, 3367U };
    const kstage_px_src_t src = { s_wide, WIDE_SIDE, WIDE_SIDE, WIDE_SIDE, KSTAGE_FMT_RGB565 };
    const int32_t         cx  = fx(3) + (KSTAGE_FX_ONE / 2) - TINY_IN;
    const int32_t         cy  = fx(4) + (KSTAGE_FX_ONE / 2) - TINY_IN;

    for ( uint32_t i = 0U; i < (WIDE_SIDE * WIDE_SIDE); i++ )
    {
        s_wide[i] = (uint16_t)(i + 1U);
    }
    for ( uint32_t t = 0U; t < KSTAGE_TURNS; t++ )
    {
        kstage_px_xform_t xf = xf_of((int32_t)WIDE_SIDE, (int32_t)WIDE_SIDE, 0, 0, 1, 1);

        /* The step from one column or row to the next is far past an
         * int32_t, and the walk starts a third of the way in. */
        xf.to    = (kstage_px_box_t){ cx, cy, TINY_BOX, TINY_BOX };
        xf.turns = (uint8_t)t;
        pic_fresh();
        kstage_px_blit(&s_dst, &src, &xf);
        TEST_ASSERT_EQUAL_UINT32(1U, drawn());
        TEST_ASSERT_EQUAL_HEX16(want[t], at(3U, 4U));

        /* As wide as the picture and a few 65536ths of a pixel tall, and the other way. */
        pic_fresh();
        xf.to = (kstage_px_box_t){ 0, cy, fx((int32_t)PIC_W), TINY_BOX };
        kstage_px_blit(&s_dst, &src, &xf);
        TEST_ASSERT_EQUAL_UINT32(PIC_W, drawn());
        pic_fresh();
        xf.to = (kstage_px_box_t){ cx, 0, TINY_BOX, fx((int32_t)PIC_H) };
        kstage_px_blit(&s_dst, &src, &xf);
        TEST_ASSERT_EQUAL_UINT32(PIC_H, drawn());
        TEST_ASSERT_TRUE(guards_hold());
    }
}

/** @brief A 3 x 2 BGRA8888 source: red, green, blue over white, black, grey, all opaque. */
static const uint8_t BGRA6[6U * KSTAGE_BGRA_BYTES] = {
    0x00U, 0x00U, 0xFFU, 0xFFU,  0x00U, 0xFFU, 0x00U, 0xFFU,  0xFFU, 0x00U, 0x00U, 0xFFU,
    0xFFU, 0xFFU, 0xFFU, 0xFFU,  0x08U, 0x04U, 0x08U, 0xFFU,  0x84U, 0x82U, 0x84U, 0xFFU,
};

/** @brief BGRA6's pixels in RGB565, in the same order. */
static const uint16_t BGRA6_565[6] = { 0xF800U, 0x07E0U, 0x001FU, 0xFFFFU, 0x0821U, 0x8410U };

TEST_CASE("a BGRA8888 source scales, mirrors and turns as an RGB565 one does", "[kstage_px]")
{
    const kstage_px_src_t src = { BGRA6, 3U, 2U, 3U, KSTAGE_FMT_BGRA8888 };
    kstage_px_xform_t     xf  = xf_of(3, 2, 0, 0, 6, 4);

    /* Scale 2: each pixel a 2 x 2 block. */
    pic_fresh();
    kstage_px_blit(&s_dst, &src, &xf);
    TEST_ASSERT_EQUAL_HEX16(BGRA6_565[0], at(1U, 1U));
    TEST_ASSERT_EQUAL_HEX16(BGRA6_565[1], at(2U, 0U));
    TEST_ASSERT_EQUAL_HEX16(BGRA6_565[5], at(5U, 3U));
    TEST_ASSERT_EQUAL_UINT32(24U, drawn());

    /* Mirrored across: 2 1 0 / 5 4 3. */
    pic_fresh();
    xf        = xf_of(3, 2, 0, 0, 3, 2);
    xf.across = true;
    kstage_px_blit(&s_dst, &src, &xf);
    const uint16_t across[6] = { BGRA6_565[2], BGRA6_565[1], BGRA6_565[0],
                                 BGRA6_565[5], BGRA6_565[4], BGRA6_565[3] };
    block_is(0U, 0U, 3U, 2U, across);

    /* Mirrored down and turned a quarter: 0 3 / 1 4 / 2 5. */
    pic_fresh();
    xf        = xf_of(3, 2, 0, 0, 2, 3);
    xf.down   = true;
    xf.turns  = 1U;
    kstage_px_blit(&s_dst, &src, &xf);
    const uint16_t turned[6] = { BGRA6_565[0], BGRA6_565[3], BGRA6_565[1],
                                 BGRA6_565[4], BGRA6_565[2], BGRA6_565[5] };
    block_is(0U, 0U, 2U, 3U, turned);
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("an A8 mask scales, mirrors and turns as an RGB565 source does", "[kstage_px]")
{
    /* Whole, none, whole / none, whole, none. */
    static const uint8_t  mask[6] = { 0xFFU, 0x00U, 0xFFU, 0x00U, 0xFFU, 0x00U };
    const kstage_px_src_t src     = { mask, 3U, 2U, 3U, KSTAGE_FMT_A8 };
    kstage_px_xform_t     xf      = xf_of(3, 2, 0, 0, 6, 4);

    xf.rgb = RED;
    pic_fresh();
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t twice[24] = {
        RED_565, RED_565, BG, BG, RED_565, RED_565,
        RED_565, RED_565, BG, BG, RED_565, RED_565,
        BG, BG, RED_565, RED_565, BG, BG,
        BG, BG, RED_565, RED_565, BG, BG,
    };
    block_is(0U, 0U, 6U, 4U, twice);

    /* Half the source, from (1, 0), mirrored across: none whole / whole none. */
    pic_fresh();
    xf        = xf_of(2, 2, 0, 0, 2, 2);
    xf.from.x = 1;
    xf.across = true;
    xf.rgb    = RED;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t across[4] = { RED_565, BG, BG, RED_565 };
    block_is(0U, 0U, 2U, 2U, across);

    /* Turned three quarters: the source's right column becomes the top row. */
    pic_fresh();
    xf       = xf_of(3, 2, 0, 0, 2, 3);
    xf.turns = 3U;
    xf.rgb   = RED;
    kstage_px_blit(&s_dst, &src, &xf);
    static const uint16_t three[6] = { RED_565, BG, BG, RED_565, RED_565, BG };
    block_is(0U, 0U, 2U, 3U, three);
    TEST_ASSERT_TRUE(guards_hold());
}

TEST_CASE("no blit of part of a source writes outside a clip smaller than the picture",
          "[kstage_px]")
{
    static const int32_t sizes[4] = { 1, 2, 5, 17 };
    const kstage_px_src_t src = src6();
    kstage_px_xform_t     xf  = xf_of(2, 1, 0, 0, 2, 1);

    pic_fresh();
    s_dst.clip = (kstage_px_rect_t){ 2, 3, 3, 2 };
    xf.from    = (kstage_px_rect_t){ 1, 1, 2, 1 };
    for ( uint32_t s = 0U; s < 4U; s++ )
    {
        for ( int32_t pos = -20; pos <= 20; pos += 3 )
        {
            for ( uint32_t t = 0U; t < (KSTAGE_TURNS * 4U); t++ )
            {
                xf.turns  = (uint8_t)(t % KSTAGE_TURNS);
                xf.across = (0U != (t & 4U));
                xf.down   = (0U != (t & 8U));
                xf.to     = (kstage_px_box_t){ (pos * KSTAGE_FX_ONE) / 2, pos * KSTAGE_FX_ONE,
                                               sizes[s] * KSTAGE_FX_ONE,
                                               (sizes[s] * KSTAGE_FX_ONE) + (KSTAGE_FX_ONE / 3) };
                kstage_px_blit(&s_dst, &src, &xf);
            }
        }
    }
    TEST_ASSERT_TRUE(guards_hold());
    for ( uint32_t y = 0U; y < PIC_H; y++ )
    {
        for ( uint32_t x = 0U; x < PIC_W; x++ )
        {
            const bool in_clip = (x >= 2U) && (x < 5U) && (y >= 3U) && (y < 5U);
            const uint16_t v   = at(x, y);

            if ( !in_clip )
            {
                TEST_ASSERT_EQUAL_HEX16(BG, v);
            }
            else if ( (uint16_t)BG != v )
            {
                /* Only the rectangle's two pixels, 5 and 6, are ever read. */
                TEST_ASSERT_TRUE((5U == v) || (6U == v));
            }
            else
            {
                /* Not reached by any box. */
            }
        }
    }
}
