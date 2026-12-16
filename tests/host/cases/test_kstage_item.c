/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_item.c
 * @brief The walk of a stage into draw items; the masks and the turn by any angle it leads to.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "khal_system.h"
#include "kstage_item.h"
#include "kstage_px.h"

#define STAGE_W    40U        /**< The stage's width. */
#define STAGE_H    30U        /**< The stage's height. */
#define TEX_ALIGN  4U         /**< Alignment asked of the fake PSRAM. */
#define RED        0xFF0000UL /**< 0xRRGGBB. */
#define MASK_SIDE  12U        /**< A mask's side in the mask cases. */
#define MASK_SHAPES 3U       /**< The shapes the mask case lays: a circle, a line, an ellipse. */
#define FX(v)      ((int32_t)((v) * KSTAGE_FX_ONE)) /**< A whole number of pixels in 16.16. */

/** @brief The texture table, off the stack: it is several kilobytes. */
static kstage_tex_table_t s_tex;

/** @brief A fresh table and stage. */
static kstage_t *stage_fresh(void)
{
    kstage_tex_init(&s_tex);
    fake_psram_reset();

    kstage_t *const s = kstage_create(STAGE_W, STAGE_H);

    TEST_ASSERT_NOT_NULL(s);
    return s;
}

/** @brief A texture of w x h BGRA8888 pixels, one reference held. */
static uint32_t texture(uint32_t w, uint32_t h)
{
    uint32_t    id = KSTAGE_TEX_NONE;
    void *const px = khal_alloc_psram(TEX_ALIGN, (size_t)w * h * KSTAGE_BGRA_BYTES);

    TEST_ASSERT_NOT_NULL(px);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_tex, NULL, px, w, h, KSTAGE_FMT_BGRA8888, &id));
    return id;
}

/** @brief A node of a kind at (x, y). */
static uint32_t node(kstage_t *s, kstage_kind_t kind, float x, float y)
{
    uint32_t n = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, kind, KSTAGE_NODE_NONE, &n));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, n, x, y));
    return n;
}

/** @brief A sprite of a w x h texture at (x, y). */
static uint32_t sprite(kstage_t *s, uint32_t w, uint32_t h, float x, float y)
{
    uint32_t const n = node(s, KSTAGE_NODE_SPRITE, x, y);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, n, texture(w, h), 0, 0));
    return n;
}

/** @brief Every item of a walk, at most @p max. */
static uint32_t walk(const kstage_t *s, kstage_item_t *items, uint32_t max)
{
    uint32_t at = KSTAGE_ITEM_START;
    uint32_t n  = 0U;

    while ( (n < max) && kstage_item_next(s, &s_tex, &at, &items[n]) )
    {
        n++;
    }
    return n;
}

TEST_CASE("the walk hands the background, then the shown nodes back to front", "[kstage_item]")
{
    kstage_t *const s     = stage_fresh();
    uint32_t const  front = sprite(s, 4U, 4U, 1.0f, 2.0f);
    uint32_t const  back  = node(s, KSTAGE_NODE_RECT, 3.0f, 4.0f);
    uint32_t const  gone  = node(s, KSTAGE_NODE_RECT, 3.0f, 4.0f);
    uint32_t const  group = node(s, KSTAGE_NODE_GROUP, 0.0f, 0.0f);
    kstage_item_t   it[8];

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, front, 1));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, back, 5.0f, 6.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, gone, 5.0f, 6.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, gone, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_rgb(s, back, RED));
    (void)group;

    TEST_ASSERT_EQUAL_UINT(3U, walk(s, it, 8U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, it[0].kind);
    TEST_ASSERT_EQUAL_UINT(KSTAGE_NODE_NONE, it[0].node);
    TEST_ASSERT_EQUAL_UINT(KSTAGE_NODES_MAX, it[0].place);
    TEST_ASSERT_EQUAL_INT(STAGE_W, it[0].clip.w);
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, it[1].kind);
    TEST_ASSERT_EQUAL_UINT(back, it[1].node);
    TEST_ASSERT_EQUAL_HEX32(RED, it[1].rgb);
    TEST_ASSERT_EQUAL_INT(3, it[1].to.x);
    TEST_ASSERT_EQUAL_INT(4, it[1].to.y);
    TEST_ASSERT_EQUAL_INT(5, it[1].to.w);
    TEST_ASSERT_EQUAL_INT(6, it[1].to.h);
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_TEX, it[2].kind);
    TEST_ASSERT_EQUAL_UINT(front, it[2].node);
    TEST_ASSERT_TRUE(it[2].plain);
    TEST_ASSERT_EQUAL_INT(0, it[2].from.x);
    TEST_ASSERT_EQUAL_INT(4, it[2].from.w);

    /* A background texture comes second. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_tex(s, &s_tex, texture(50U, 10U)));
    TEST_ASSERT_EQUAL_UINT(4U, walk(s, it, 8U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_TEX, it[1].kind);
    TEST_ASSERT_EQUAL_UINT(KSTAGE_NODE_NONE, it[1].node);
    TEST_ASSERT_EQUAL_INT(STAGE_W, it[1].clip.w);
    TEST_ASSERT_EQUAL_INT(STAGE_W, it[1].from.w);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("an item is clipped to the stage, its source with it", "[kstage_item]")
{
    kstage_t *const s = stage_fresh();
    kstage_item_t   it[4];

    (void)sprite(s, 8U, 8U, -3.0f, (float)STAGE_H - 2.0f);
    (void)sprite(s, 8U, 8U, (float)STAGE_W, 0.0f);

    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL_INT(-3, it[1].to.x);
    TEST_ASSERT_EQUAL_INT(0, it[1].clip.x);
    TEST_ASSERT_EQUAL_INT(5, it[1].clip.w);
    TEST_ASSERT_EQUAL_INT((int32_t)STAGE_H - 2, it[1].clip.y);
    TEST_ASSERT_EQUAL_INT(2, it[1].clip.h);
    TEST_ASSERT_EQUAL_INT(3, it[1].from.x);
    TEST_ASSERT_EQUAL_INT(0, it[1].from.y);
    TEST_ASSERT_EQUAL_INT(5, it[1].from.w);
    TEST_ASSERT_EQUAL_INT(2, it[1].from.h);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a free turn lands a texture's turned box; shapes land on whole pixels", "[kstage_item]")
{
    kstage_t *const s      = stage_fresh();
    uint32_t const  turned = sprite(s, 10U, 10U, 10.0f, 10.0f);
    uint32_t const  circle = node(s, KSTAGE_NODE_CIRCLE, 20.0f, 15.0f);
    uint32_t const  line   = node(s, KSTAGE_NODE_LINE, 2.5f, 3.5f);
    kstage_item_t   it[4];

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, turned, 45.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, circle, 4.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, line, 3.0f, -2.0f));

    TEST_ASSERT_EQUAL_UINT(4U, walk(s, it, 4U));
    /* 10 x 10 at 45 degrees: 14.14 across, 15 whole, about the centre (15, 15). */
    TEST_ASSERT_TRUE(it[1].free);
    TEST_ASSERT_FALSE(it[1].plain);
    TEST_ASSERT_EQUAL_INT(15, it[1].to.w);
    TEST_ASSERT_EQUAL_INT(15, it[1].to.h);
    TEST_ASSERT_EQUAL_INT(7, it[1].to.x);
    TEST_ASSERT_EQUAL_FLOAT(45.0f, it[1].deg);
    /* Radius 4.5: a square of 10 about the corner nearest (20, 15). */
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_CIRCLE, it[2].kind);
    TEST_ASSERT_EQUAL_INT(15, it[2].to.x);
    TEST_ASSERT_EQUAL_INT(10, it[2].to.y);
    TEST_ASSERT_EQUAL_INT(10, it[2].to.w);
    /* From (2.5, 3.5) to (5.5, 1.5): pixels 2..5 across, 1..3 down. */
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_LINE, it[3].kind);
    TEST_ASSERT_EQUAL_INT(2, it[3].to.x);
    TEST_ASSERT_EQUAL_INT(1, it[3].to.y);
    TEST_ASSERT_EQUAL_INT(4, it[3].to.w);
    TEST_ASSERT_EQUAL_INT(3, it[3].to.h);

    /* A quarter turn is no free turn: the box turns, the item does not. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, turned, -90.0f));
    TEST_ASSERT_EQUAL_UINT(4U, walk(s, it, 4U));
    TEST_ASSERT_FALSE(it[1].free);
    TEST_ASSERT_EQUAL_UINT(KSTAGE_TURN_270, it[1].turns);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("nothing to draw is no item", "[kstage_item]")
{
    kstage_t *const s      = stage_fresh();
    uint32_t const  clear  = sprite(s, 4U, 4U, 1.0f, 1.0f);
    uint32_t const  none   = sprite(s, 4U, 4U, 1.0f, 1.0f);
    uint32_t const  flat   = node(s, KSTAGE_NODE_RECT, 1.0f, 1.0f);
    uint32_t const  dot    = node(s, KSTAGE_NODE_CIRCLE, 1.0f, 1.0f);
    uint32_t const  point  = node(s, KSTAGE_NODE_LINE, 1.0f, 1.0f);
    uint32_t const  parent = node(s, KSTAGE_NODE_GROUP, 0.0f, 0.0f);
    uint32_t        child  = KSTAGE_NODE_NONE;
    kstage_item_t   it[2];

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, clear, 0U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, none, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, flat, 0.0f, 3.0f));
    (void)dot;
    (void)point;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, KSTAGE_NODE_RECT, parent, &child));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, child, 3.0f, 3.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, parent, false));

    TEST_ASSERT_EQUAL_UINT(1U, walk(s, it, 2U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, it[0].kind);
    TEST_ASSERT_EQUAL_UINT(KSTAGE_NODE_NONE, it[0].node);
    TEST_ASSERT_EQUAL_UINT(KSTAGE_ITEM_BG_PLACE, it[0].place);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

/** @brief The pixels the mask case's line marks: '#' whole, '.' not. */
static const char *const LINE_WANT[MASK_SIDE] = {
    "............",
    "............",
    "...........#",
    "..........#.",
    "........##..",
    ".......#....",
    "......#.....",
    ".....#......",
    "....#.......",
    "..##........",
    ".#..........",
    "#...........",
};

/** @brief One shape alone in a clear mask: 0 a circle, 1 the line, 2 the ellipse. */
static void mask_one(uint8_t *mask, uint32_t which)
{
    kstage_px_pic_t const pic = { mask, MASK_SIDE, MASK_SIDE, KSTAGE_FMT_A8 };

    (void)memset(mask, 0, (size_t)MASK_SIDE * MASK_SIDE);
    if ( 0U == which )
    {
        kstage_px_ellipse_mask(&pic, FX(6), FX(6), FX(5) + (KSTAGE_FX_ONE / 2), FX(5) + (KSTAGE_FX_ONE / 2));
    }
    else if ( 1U == which )
    {
        kstage_px_line_mask(&pic, FX(0), FX(11), FX(11), FX(2));
    }
    else
    {
        /* An ellipse whose radii differ, partly off the picture. */
        kstage_px_ellipse_mask(&pic, FX(9), FX(3), FX(4) + (KSTAGE_FX_ONE / 4), FX(2));
    }
}

TEST_CASE("a mask holds its circle's and its ellipse's coverage and its line's pixels, each the greater",
          "[kstage_item]")
{
    static uint8_t mask[MASK_SIDE * MASK_SIDE];
    static uint8_t one[MASK_SHAPES][MASK_SIDE * MASK_SIDE];
    kstage_px_pic_t const pic = { mask, MASK_SIDE, MASK_SIDE, KSTAGE_FMT_A8 };
    uint32_t              sum = 0U;

    for ( uint32_t i = 0U; i < MASK_SHAPES; i++ )
    {
        mask_one(one[i], i);
    }
    /* The circle: whole about its centre, nothing past its edge, its own
     * mirror, and pi r^2 within 0.5 %. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, one[0][(6U * MASK_SIDE) + 6U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, one[0][(6U * MASK_SIDE) + 1U]);
    TEST_ASSERT_EQUAL_UINT8(0U, one[0][0]);
    TEST_ASSERT_TRUE((0U < one[0][(6U * MASK_SIDE) + 0U]) && (KSTAGE_OPAQUE > one[0][(6U * MASK_SIDE) + 0U]));
    for ( uint32_t y = 0U; y < MASK_SIDE; y++ )
    {
        for ( uint32_t x = 0U; x < MASK_SIDE; x++ )
        {
            TEST_ASSERT_EQUAL_UINT8(one[0][(y * MASK_SIDE) + x], one[0][(y * MASK_SIDE) + (11U - x)]);
            TEST_ASSERT_EQUAL_UINT8(one[0][(y * MASK_SIDE) + x], one[0][((11U - y) * MASK_SIDE) + x]);
            sum += one[0][(y * MASK_SIDE) + x];
        }
    }
    TEST_ASSERT_TRUE((((double)sum / 255.0) - (3.14159265 * 5.5 * 5.5)) < (0.005 * 3.14159265 * 5.5 * 5.5));
    TEST_ASSERT_TRUE((((double)sum / 255.0) - (3.14159265 * 5.5 * 5.5)) > (-0.005 * 3.14159265 * 5.5 * 5.5));
    /* The line: its pixels whole, the rest nothing. */
    for ( uint32_t y = 0U; y < MASK_SIDE; y++ )
    {
        for ( uint32_t x = 0U; x < MASK_SIDE; x++ )
        {
            uint8_t want = 0U;

            if ( '#' == LINE_WANT[y][x] )
            {
                want = (uint8_t)KSTAGE_OPAQUE;
            }
            TEST_ASSERT_EQUAL_UINT8(want, one[1][(y * MASK_SIDE) + x]);
        }
    }
    /* The ellipse: rows 1 to 4, whole about its centre, cut at the right. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, one[2][(2U * MASK_SIDE) + 9U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, one[2][(3U * MASK_SIDE) + 11U]);
    TEST_ASSERT_EQUAL_UINT8(0U, one[2][(3U * MASK_SIDE) + 3U]);
    TEST_ASSERT_TRUE(0U < one[2][(3U * MASK_SIDE) + 4U]);
    for ( uint32_t x = 0U; x < MASK_SIDE; x++ )
    {
        TEST_ASSERT_EQUAL_UINT8(0U, one[2][x]);
        TEST_ASSERT_EQUAL_UINT8(0U, one[2][(5U * MASK_SIDE) + x]);
        TEST_ASSERT_EQUAL_UINT8(one[2][(1U * MASK_SIDE) + x], one[2][(4U * MASK_SIDE) + x]);
    }

    /* All three in one mask: each pixel the greatest of the three. */
    (void)memset(mask, 0, sizeof(mask));
    kstage_px_ellipse_mask(&pic, FX(6), FX(6), FX(5) + (KSTAGE_FX_ONE / 2), FX(5) + (KSTAGE_FX_ONE / 2));
    kstage_px_line_mask(&pic, FX(0), FX(11), FX(11), FX(2));
    kstage_px_ellipse_mask(&pic, FX(9), FX(3), FX(4) + (KSTAGE_FX_ONE / 4), FX(2));
    for ( uint32_t i = 0U; i < (MASK_SIDE * MASK_SIDE); i++ )
    {
        uint8_t want = one[0][i];

        if ( one[1][i] > want )
        {
            want = one[1][i];
        }
        if ( one[2][i] > want )
        {
            want = one[2][i];
        }
        TEST_ASSERT_EQUAL_UINT8(want, mask[i]);
    }

    /* A picture that is no mask is never written. */
    kstage_px_pic_t const wrong = { mask, MASK_SIDE, MASK_SIDE, KSTAGE_FMT_BGRA8888 };

    (void)memset(mask, 0, sizeof(mask));
    kstage_px_ellipse_mask(&wrong, FX(6), FX(6), FX(5), FX(5));
    TEST_ASSERT_EQUAL_UINT8(0U, mask[(6U * MASK_SIDE) + 6U]);
}

TEST_CASE("absurd nodes are cut or left out, never walked whole", "[kstage_item]")
{
    kstage_t *const s    = stage_fresh();
    uint32_t const  huge = node(s, KSTAGE_NODE_RECT, -1.0e6f, -1.0e6f);
    kstage_item_t   it[4];

    /* A rectangle is cut to the window first: it still covers the stage. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, huge, 2.0e6f, 2.0e6f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL_UINT(huge, it[1].node);
    TEST_ASSERT_EQUAL_INT(0, it[1].clip.x);
    TEST_ASSERT_EQUAL_INT(STAGE_W, it[1].clip.w);
    TEST_ASSERT_EQUAL_INT(STAGE_H, it[1].clip.h);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, huge, false));

    /* A line, a circle and a sprite reaching past the window are left out. */
    uint32_t const ln  = node(s, KSTAGE_NODE_LINE, -1.0e6f, 4.0f);
    uint32_t const dot = node(s, KSTAGE_NODE_CIRCLE, 4.0f, 4.0f);
    uint32_t const sp  = sprite(s, 2U, 1U, 3.0f, 3.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 2.0e6f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, dot, KSTAGE_DRAW_LIMIT));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 1.0e30f, 1.0e30f));
    TEST_ASSERT_EQUAL_UINT(1U, walk(s, it, 4U));

    /* Inside the window they are walked. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, 0.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 7.0f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, dot, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_UINT(4U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_LINE, it[1].kind);
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_CIRCLE, it[2].kind);
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_TEX, it[3].kind);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a rectangle whose box overflows to no number is no item", "[kstage_item]")
{
    kstage_t *const s = stage_fresh();
    uint32_t const  r = node(s, KSTAGE_NODE_RECT, 3.0e38f, 0.0f);
    kstage_item_t   it[2];

    /* The centre and the side are infinite: the edge is infinity less infinity. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, r, 3.0e38f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL_UINT(1U, walk(s, it, 2U));
    TEST_ASSERT_EQUAL_UINT(KSTAGE_NODE_NONE, it[0].node);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a picture stretched by two scales turns as a stretched picture, never a skewed one",
          "[kstage_item]")
{
    uint32_t w = 0U;
    uint32_t h = 0U;

    /* 10 x 4 twice across and three times down: 20 x 12. Twice across
     * alone, a quarter turn makes it 4 x 20. */
    TEST_ASSERT_TRUE(kstage_px_turned_size(10U, 4U, 0.0f, 2.0f, 3.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(20U, w);
    TEST_ASSERT_EQUAL_UINT(12U, h);
    TEST_ASSERT_TRUE(kstage_px_turned_size(10U, 4U, 90.0f, 2.0f, 1.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(4U, w);
    TEST_ASSERT_EQUAL_UINT(20U, h);
    /* 30 degrees: 20 x 4 turned is 19.32 x 13.46; 10 x 8 (the scales the
     * other way) would be 12.66 x 11.93. */
    TEST_ASSERT_TRUE(kstage_px_turned_size(10U, 4U, 30.0f, 2.0f, 1.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(20U, w);
    TEST_ASSERT_EQUAL_UINT(14U, h);
    TEST_ASSERT_TRUE(kstage_px_turned_size(10U, 4U, 30.0f, 1.0f, 2.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(13U, w);
    TEST_ASSERT_EQUAL_UINT(12U, h);
    TEST_ASSERT_FALSE(kstage_px_turned_size(10U, 4U, 30.0f, 2.0f, 0.0f, &w, &h));
    TEST_ASSERT_FALSE(kstage_px_turned_size(10U, 4U, 30.0f, NAN, 1.0f, &w, &h));

    /* 2 x 1, twice across then a quarter clockwise: one column, the left end on top. */
    static const uint8_t pair[2] = { 10U, 20U };
    kstage_px_src_t const two     = { pair, 2U, 1U, 2U, KSTAGE_FMT_A8 };
    uint8_t               col[4]  = { 0U, 0U, 0U, 0U };
    kstage_px_pic_t const tall    = { col, 1U, 4U, KSTAGE_FMT_A8 };
    kstage_px_rect_t const tall_at = { 0, 0, 1, 4 };

    kstage_px_turn(&tall, &tall_at, &two, false, false, 90.0f, 2.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(10U, col[0]);
    TEST_ASSERT_EQUAL_UINT8(10U, col[1]);
    TEST_ASSERT_EQUAL_UINT8(20U, col[2]);
    TEST_ASSERT_EQUAL_UINT8(20U, col[3]);

    /* Twice down then a quarter clockwise: 2 x 2, the left end the top row. */
    uint8_t               sq[4]   = { 0U, 0U, 0U, 0U };
    kstage_px_pic_t const box     = { sq, 2U, 2U, KSTAGE_FMT_A8 };
    kstage_px_rect_t const box_at = { 0, 0, 2, 2 };

    kstage_px_turn(&box, &box_at, &two, false, false, 90.0f, 1.0f, 2.0f);
    TEST_ASSERT_EQUAL_UINT8(10U, sq[0]);
    TEST_ASSERT_EQUAL_UINT8(10U, sq[1]);
    TEST_ASSERT_EQUAL_UINT8(20U, sq[2]);
    TEST_ASSERT_EQUAL_UINT8(20U, sq[3]);

    /* A whole 4 x 4 twice across, 45 degrees clockwise: an 8 x 4 bar along
     * the falling diagonal in a 9 x 9 box. A pixel down that diagonal from the
     * centre is covered; one as far up the rising diagonal is not. The scales
     * the other way round lay the bar the other way. */
    static uint8_t        whole[16];
    static uint8_t        out[81];
    kstage_px_src_t const four   = { whole, 4U, 4U, 4U, KSTAGE_FMT_A8 };
    kstage_px_pic_t const nine   = { out, 9U, 9U, KSTAGE_FMT_A8 };
    kstage_px_rect_t const at    = { 0, 0, 9, 9 };

    (void)memset(whole, (int32_t)KSTAGE_OPAQUE, sizeof(whole));
    TEST_ASSERT_TRUE(kstage_px_turned_size(4U, 4U, 45.0f, 2.0f, 1.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(9U, w);
    TEST_ASSERT_EQUAL_UINT(9U, h);
    kstage_px_turn(&nine, &at, &four, false, false, 45.0f, 2.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, out[(4U * 9U) + 4U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, out[(6U * 9U) + 6U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, out[(2U * 9U) + 2U]);
    TEST_ASSERT_EQUAL_UINT8(0U, out[(2U * 9U) + 6U]);
    TEST_ASSERT_EQUAL_UINT8(0U, out[(6U * 9U) + 2U]);
    kstage_px_turn(&nine, &at, &four, false, false, 45.0f, 1.0f, 2.0f);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, out[(2U * 9U) + 6U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, out[(6U * 9U) + 2U]);
    TEST_ASSERT_EQUAL_UINT8(0U, out[(6U * 9U) + 6U]);
    TEST_ASSERT_EQUAL_UINT8(0U, out[(2U * 9U) + 2U]);

    /* A scale of 0 draws nothing: every pixel is left as it was. */
    (void)memset(out, 1, sizeof(out));
    kstage_px_turn(&nine, &at, &four, false, false, 45.0f, 0.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(1U, out[(4U * 9U) + 4U]);
}

TEST_CASE("a picture turns by any angle into its turned box, mirrored first", "[kstage_item]")
{
    /* 3 x 1: coverage 10, 20, 30 left to right. */
    static const uint8_t row[3] = { 10U, 20U, 30U };
    uint8_t              out[9];
    uint32_t             w = 0U;
    uint32_t             h = 0U;
    kstage_px_src_t const src = { row, 3U, 1U, 3U, KSTAGE_FMT_A8 };

    TEST_ASSERT_TRUE(kstage_px_turned_size(3U, 1U, 90.0f, 1.0f, 1.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(1U, w);
    TEST_ASSERT_EQUAL_UINT(3U, h);
    TEST_ASSERT_TRUE(kstage_px_turned_size(10U, 10U, 45.0f, 1.0f, 1.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(15U, w);
    TEST_ASSERT_TRUE(kstage_px_turned_size(10U, 10U, 45.0f, 2.0f, 2.0f, &w, &h));
    TEST_ASSERT_EQUAL_UINT(29U, w);
    TEST_ASSERT_FALSE(kstage_px_turned_size(10U, 10U, 45.0f, 0.0f, 0.0f, &w, &h));

    /* A quarter clockwise: the left end lands on top. */
    kstage_px_pic_t const  tall    = { out, 1U, 3U, KSTAGE_FMT_A8 };
    kstage_px_rect_t const tall_at = { 0, 0, 1, 3 };

    kstage_px_turn(&tall, &tall_at, &src, false, false, 90.0f, 1.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(10U, out[0]);
    TEST_ASSERT_EQUAL_UINT8(20U, out[1]);
    TEST_ASSERT_EQUAL_UINT8(30U, out[2]);

    /* Mirrored, then the same turn: the right end lands on top. */
    kstage_px_turn(&tall, &tall_at, &src, true, false, 90.0f, 1.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(30U, out[0]);
    TEST_ASSERT_EQUAL_UINT8(10U, out[2]);

    /* Scaled up three times, no turn: each pixel three wide. */
    kstage_px_pic_t const  wide    = { out, 9U, 1U, KSTAGE_FMT_A8 };
    kstage_px_rect_t const wide_at = { 0, 0, 9, 1 };

    kstage_px_turn(&wide, &wide_at, &src, false, false, 0.0f, 1.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(10U, out[2]);
    TEST_ASSERT_EQUAL_UINT8(20U, out[3]);
    TEST_ASSERT_EQUAL_UINT8(30U, out[8]);

    /* The same landing, only its last three columns held: the right end alone. */
    kstage_px_pic_t const  part    = { out, 3U, 1U, KSTAGE_FMT_A8 };
    kstage_px_rect_t const part_at = { -6, 0, 9, 1 };

    (void)memset(out, 0, sizeof(out));
    kstage_px_turn(&part, &part_at, &src, false, false, 0.0f, 1.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(30U, out[0]);
    TEST_ASSERT_EQUAL_UINT8(30U, out[2]);
    TEST_ASSERT_EQUAL_UINT8(0U, out[3]);

    /* An RGB565 source turns into opaque BGRA8888; a mask's format into BGRA does nothing. */
    static const uint16_t red = 0xF800U;
    uint8_t               bgra[KSTAGE_BGRA_BYTES] = { 0U, 0U, 0U, 0U };
    kstage_px_src_t const one = { &red, 1U, 1U, 1U, KSTAGE_FMT_RGB565 };
    kstage_px_pic_t const dot = { bgra, 1U, 1U, KSTAGE_FMT_BGRA8888 };
    kstage_px_rect_t const dot_at = { 0, 0, 1, 1 };

    kstage_px_turn(&dot, &dot_at, &one, false, false, 180.0f, 1.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(0xFFU, bgra[KSTAGE_BGRA_R]);
    TEST_ASSERT_EQUAL_UINT8(0U, bgra[KSTAGE_BGRA_B]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, bgra[KSTAGE_BGRA_A]);
    (void)memset(bgra, 0, sizeof(bgra));
    kstage_px_turn(&dot, &dot_at, &src, false, false, 0.0f, 1.0f, 1.0f);
    TEST_ASSERT_EQUAL_UINT8(0U, bgra[KSTAGE_BGRA_A]);
}

/** @brief The item of a rectangle w x h at (x, y), its radius r and its scales sx, sy. */
static void rounded_item(float w, float h, float r, float sx, float sy, kstage_item_t *out)
{
    kstage_t *const s = stage_fresh();
    uint32_t const  n = node(s, KSTAGE_NODE_RECT, 0.0f, 0.0f);
    kstage_item_t   it[2];

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, w, h));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, n, r));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, n, sx, sy));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 2U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, it[1].kind);
    *out = it[1];
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a rectangle's item carries its radius scaled by its smaller scale and clamped to half its landing's shorter side",
          "[kstage_item]")
{
    kstage_item_t it;

    /* 20 x 10 twice across: 40 x 10, radius 3 at the smaller scale 1. */
    rounded_item(20.0f, 10.0f, 3.0f, 2.0f, 1.0f, &it);
    TEST_ASSERT_EQUAL_INT(40, it.to.w);
    TEST_ASSERT_EQUAL_INT(10, it.to.h);
    TEST_ASSERT_EQUAL_UINT32(3U, it.radius);

    /* Half down: radius 4 at 0.5 is 2. */
    rounded_item(20.0f, 20.0f, 4.0f, 1.0f, 0.5f, &it);
    TEST_ASSERT_EQUAL_UINT32(2U, it.radius);

    /* Rounded to nearest: 2.5 is 3, 2.4 is 2. */
    rounded_item(20.0f, 20.0f, 2.5f, 1.0f, 1.0f, &it);
    TEST_ASSERT_EQUAL_UINT32(3U, it.radius);
    rounded_item(20.0f, 20.0f, 2.4f, 1.0f, 1.0f, &it);
    TEST_ASSERT_EQUAL_UINT32(2U, it.radius);

    /* Clamped to half the shorter side of the landing: 40 x 10 holds 5; 15 x 9 holds 4. */
    rounded_item(20.0f, 10.0f, 30.0f, 2.0f, 1.0f, &it);
    TEST_ASSERT_EQUAL_UINT32(5U, it.radius);
    rounded_item(15.0f, 9.0f, 30.0f, 1.0f, 1.0f, &it);
    TEST_ASSERT_EQUAL_UINT32(4U, it.radius);
    rounded_item(15.0f, 9.0f, 1.0e30f, 1.0f, 1.0f, &it);
    TEST_ASSERT_EQUAL_UINT32(4U, it.radius);

    /* A quarter turn swaps the landing's sides, not the clamp's. */
    {
        kstage_t *const s = stage_fresh();
        uint32_t const  n = node(s, KSTAGE_NODE_RECT, 0.0f, 0.0f);
        kstage_item_t   two[2];

        TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, 20.0f, 6.0f));
        TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, n, 10.0f));
        TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, n, 90.0f));
        TEST_ASSERT_EQUAL_UINT(2U, walk(s, two, 2U));
        TEST_ASSERT_EQUAL_INT(6, two[1].to.w);
        TEST_ASSERT_EQUAL_UINT32(3U, two[1].radius);
        TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
    }
}

TEST_CASE("radius 0 leaves the item a plain fill", "[kstage_item]")
{
    kstage_t *const s      = stage_fresh();
    uint32_t const  n      = node(s, KSTAGE_NODE_RECT, 2.0f, 2.0f);
    uint32_t const  circle = node(s, KSTAGE_NODE_CIRCLE, 20.0f, 15.0f);
    kstage_item_t   it[3];

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, circle, 4.0f));
    TEST_ASSERT_EQUAL_UINT(3U, walk(s, it, 3U));
    /* The background's colour, the rectangle and the circle carry none. */
    TEST_ASSERT_EQUAL_UINT32(0U, it[0].radius);
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, it[1].kind);
    TEST_ASSERT_EQUAL_UINT32(0U, it[1].radius);
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_CIRCLE, it[2].kind);
    TEST_ASSERT_EQUAL_UINT32(0U, it[2].radius);

    /* A radius rounded to 0 is a plain fill too. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, n, 0.4f));
    TEST_ASSERT_EQUAL_UINT(3U, walk(s, it, 3U));
    TEST_ASSERT_EQUAL_UINT32(0U, it[1].radius);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

/** @brief A group under @p parent at (x, y), w x h, cutting its children to that box. */
static uint32_t clip_group(kstage_t *s, uint32_t parent, float x, float y, float w, float h)
{
    uint32_t g = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, KSTAGE_NODE_GROUP, parent, &g));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, g, x, y));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, g, w, h));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_clip(s, g, true));
    return g;
}

/** @brief A rectangle under @p parent at (x, y) from it, w x h. */
static uint32_t child_rect(kstage_t *s, uint32_t parent, float x, float y, float w, float h)
{
    uint32_t n = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, KSTAGE_NODE_RECT, parent, &n));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, n, x, y));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, w, h));
    return n;
}

/** @brief Assert a rectangle of whole pixels. */
static void px_is(const kstage_px_rect_t *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    TEST_ASSERT_EQUAL_INT32(x, r->x);
    TEST_ASSERT_EQUAL_INT32(y, r->y);
    TEST_ASSERT_EQUAL_INT32(w, r->w);
    TEST_ASSERT_EQUAL_INT32(h, r->h);
}

TEST_CASE("a clipping group cuts its children's items to its box", "[kstage_item]")
{
    kstage_t *const s = stage_fresh();
    uint32_t const  g = clip_group(s, KSTAGE_NODE_NONE, 5.0f, 5.0f, 10.0f, 10.0f);
    uint32_t const  r = child_rect(s, g, -2.0f, -2.0f, 8.0f, 8.0f);
    kstage_item_t   it[3];

    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    TEST_ASSERT_EQUAL_UINT32(r, it[1].node);
    px_is(&it[1].to, 3, 3, 8, 8);
    px_is(&it[1].clip, 5, 5, 6, 6);

    /* A group of no size that clips shows none of its children. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, g, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_UINT(1U, walk(s, it, 3U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a child wholly outside it gives no item", "[kstage_item]")
{
    kstage_t *const s = stage_fresh();
    uint32_t const  g = clip_group(s, KSTAGE_NODE_NONE, 5.0f, 5.0f, 10.0f, 10.0f);
    kstage_item_t   it[3];

    (void)child_rect(s, g, 20.0f, 0.0f, 8.0f, 8.0f);
    (void)child_rect(s, g, 0.0f, 10.0f, 8.0f, 8.0f);

    /* Both lie on the stage, past the group's right edge and on its bottom one. */
    TEST_ASSERT_EQUAL_UINT(1U, walk(s, it, 3U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, it[0].kind);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, it[0].node);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("clips nest: a child is cut by both boxes", "[kstage_item]")
{
    kstage_t *const s     = stage_fresh();
    uint32_t const  outer = clip_group(s, KSTAGE_NODE_NONE, 0.0f, 0.0f, 20.0f, 20.0f);
    uint32_t const  inner = clip_group(s, outer, 10.0f, 10.0f, 20.0f, 20.0f);
    uint32_t const  r     = child_rect(s, inner, -5.0f, -5.0f, 30.0f, 30.0f);
    kstage_item_t   it[3];

    /* Inner reaches 10..30, outer 0..20: the rectangle shows 10..20 both ways. */
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    TEST_ASSERT_EQUAL_UINT32(r, it[1].node);
    px_is(&it[1].to, 5, 5, 30, 30);
    px_is(&it[1].clip, 10, 10, 10, 10);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a plain sprite cut by a clip lands the source pixels the clip shows", "[kstage_item]")
{
    kstage_t *const s  = stage_fresh();
    uint32_t const  g  = clip_group(s, KSTAGE_NODE_NONE, 10.0f, 10.0f, 5.0f, 5.0f);
    uint32_t const  sp = sprite(s, 8U, 8U, -2.0f, -1.0f);
    kstage_item_t   it[3];

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_parent(s, sp, g));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_TEX, it[1].kind);
    TEST_ASSERT_TRUE(it[1].plain);
    px_is(&it[1].to, 8, 9, 8, 8);
    px_is(&it[1].clip, 10, 10, 5, 5);
    px_is(&it[1].from, 2, 1, 5, 5);

    /* Mirrored it is not plain: the whole source, the clip still cut. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mirror(s, sp, true, false));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    TEST_ASSERT_FALSE(it[1].plain);
    px_is(&it[1].clip, 10, 10, 5, 5);
    px_is(&it[1].from, 0, 0, 8, 8);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a group that does not clip cuts nothing", "[kstage_item]")
{
    kstage_t *const s = stage_fresh();
    uint32_t const  g = clip_group(s, KSTAGE_NODE_NONE, 5.0f, 5.0f, 4.0f, 4.0f);
    kstage_item_t   it[3];

    (void)child_rect(s, g, 0.0f, 0.0f, 20.0f, 20.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_clip(s, g, false));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    px_is(&it[1].clip, 5, 5, 20, 20);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a moved group moves its clip with it", "[kstage_item]")
{
    kstage_t *const s   = stage_fresh();
    uint32_t const  top = node(s, KSTAGE_NODE_GROUP, 0.0f, 0.0f);
    uint32_t const  g   = clip_group(s, top, 0.0f, 0.0f, 10.0f, 10.0f);
    kstage_item_t   it[3];

    (void)child_rect(s, g, 0.0f, 0.0f, 30.0f, 30.0f);
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    px_is(&it[1].clip, 0, 0, 10, 10);

    /* Its own position moves it. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, g, 5.0f, 3.0f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    px_is(&it[1].clip, 5, 3, 10, 10);

    /* So does a parent's, summed with its own; the group's own scale does not size it. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, top, 20.0f, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, g, 0.5f, 0.5f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 3U));
    px_is(&it[1].to, 25, 13, 30, 30);
    px_is(&it[1].clip, 25, 13, 10, 10);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a stage with no background gives no background item", "[kstage_item]")
{
    kstage_t *const s = stage_fresh();
    uint32_t const  r = node(s, KSTAGE_NODE_RECT, 1.0f, 1.0f);
    kstage_item_t   it[4];

    TEST_ASSERT_TRUE(s->bg_shown);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, r, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_tex(s, &s_tex, texture(8U, 8U)));
    TEST_ASSERT_EQUAL_UINT(3U, walk(s, it, 4U));

    /* Neither the colour nor the texture: the rectangle alone. */
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_shown(s, false));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL_UINT(1U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL_UINT32(r, it[0].node);
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_shown(s, false));
    TEST_ASSERT_FALSE(kstage_changed(s));

    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_shown(s, true));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL_UINT(3U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_set_bg_shown(NULL, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a node that takes no touch is passed to the one under it", "[kstage_item]")
{
    kstage_t *const s     = stage_fresh();
    uint32_t const  back  = node(s, KSTAGE_NODE_RECT, 0.0f, 0.0f);
    uint32_t const  front = node(s, KSTAGE_NODE_RECT, 5.0f, 5.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, back, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, front, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL_UINT32(front, kstage_hit(s, &s_tex, 8.0f, 8.0f));

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_touch(s, front, false));
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 8.0f, 8.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_touch(s, back, false));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 8.0f, 8.0f));

    /* It still draws. */
    kstage_item_t it[3];
    TEST_ASSERT_EQUAL_UINT(3U, walk(s, it, 3U));

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_touch(s, front, true));
    TEST_ASSERT_EQUAL_UINT32(front, kstage_hit(s, &s_tex, 8.0f, 8.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a point outside a clip finds no child of it", "[kstage_item]")
{
    kstage_t *const s    = stage_fresh();
    uint32_t const  back = node(s, KSTAGE_NODE_RECT, 0.0f, 0.0f);
    uint32_t const  g    = clip_group(s, KSTAGE_NODE_NONE, 5.0f, 5.0f, 10.0f, 10.0f);
    uint32_t const  r    = child_rect(s, g, 0.0f, 0.0f, 20.0f, 20.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, back, (float)STAGE_W, (float)STAGE_H));
    TEST_ASSERT_EQUAL_UINT32(r, kstage_hit(s, &s_tex, 7.0f, 7.0f));
    TEST_ASSERT_EQUAL_UINT32(r, kstage_hit(s, &s_tex, 14.9f, 14.9f));
    /* Inside the rectangle, past the clip: what lies under it. */
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 15.0f, 7.0f));
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 20.0f, 20.0f));

    /* Nested: the inner clip alone would hold the point; the outer does not. */
    uint32_t const inner = clip_group(s, g, 5.0f, 5.0f, 20.0f, 20.0f);
    uint32_t const deep  = child_rect(s, inner, 0.0f, 0.0f, 20.0f, 20.0f);
    TEST_ASSERT_EQUAL_UINT32(deep, kstage_hit(s, &s_tex, 12.0f, 12.0f));
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 17.0f, 17.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a node at opacity 0 is found, a line and a group never are", "[kstage_item]")
{
    kstage_t *const s     = stage_fresh();
    uint32_t const  clear = node(s, KSTAGE_NODE_RECT, 0.0f, 0.0f);
    uint32_t const  g     = clip_group(s, KSTAGE_NODE_NONE, 0.0f, 0.0f, 30.0f, 30.0f);
    uint32_t        ln    = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, clear, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, clear, 0U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, KSTAGE_NODE_LINE, g, &ln));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, 0.0f, 5.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 25.0f, 0.0f));

    /* The line, in front and drawn, passes the point to the clear rectangle. */
    TEST_ASSERT_EQUAL_UINT32(clear, kstage_hit(s, &s_tex, 5.0f, 5.5f));
    /* The group's box holds the point; nothing that draws does. */
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 20.0f, 5.5f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

#define HELD_W      6U   /**< A held mask's width in the walk's cases. */
#define HELD_H      4U   /**< Its height. */
#define HELD_STRIDE 9U   /**< Its bytes from a row to the next. */
#define HELD_OX     (-2) /**< Its left edge from its label's position. */
#define HELD_OY     (-1) /**< Its top edge from its label's position. */

/** @brief The coverage the held mask points at. */
static uint8_t s_held[HELD_STRIDE * HELD_H];

TEST_CASE("a masked label's item names no texture and carries the view, the generation and the box at the offset", "[kstage_item]")
{
    kstage_t *const     s     = stage_fresh();
    uint32_t const      label = node(s, KSTAGE_NODE_LABEL, 10.0f, 8.0f);
    kstage_mask_t const m     = { s_held, HELD_W, HELD_H, HELD_STRIDE };
    kstage_item_t       it[4];

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_rgb(s, label, RED));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, HELD_OX, HELD_OY));

    uint32_t const gen = kstage_node_get(s, label)->mask_gen;

    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_TEX, it[1].kind);
    TEST_ASSERT_EQUAL_UINT32(label, it[1].node);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, it[1].tex);
    TEST_ASSERT_EQUAL(KSTAGE_FMT_A8, it[1].fmt);
    TEST_ASSERT_EQUAL_PTR(s_held, it[1].mask.a8);
    TEST_ASSERT_EQUAL_UINT32(HELD_W, it[1].mask.w);
    TEST_ASSERT_EQUAL_UINT32(HELD_H, it[1].mask.h);
    TEST_ASSERT_EQUAL_UINT32(HELD_STRIDE, it[1].mask.stride);
    TEST_ASSERT_EQUAL_UINT32(gen, it[1].mask_gen);
    TEST_ASSERT_EQUAL_HEX32(RED, it[1].rgb);
    TEST_ASSERT_EQUAL_UINT32(HELD_W, it[1].src_w);
    TEST_ASSERT_EQUAL_UINT32(HELD_H, it[1].src_h);
    TEST_ASSERT_EQUAL_INT(10 + HELD_OX, it[1].to.x);
    TEST_ASSERT_EQUAL_INT(8 + HELD_OY, it[1].to.y);
    TEST_ASSERT_EQUAL_INT((int32_t)HELD_W, it[1].to.w);
    TEST_ASSERT_EQUAL_INT((int32_t)HELD_H, it[1].to.h);
    TEST_ASSERT_TRUE(it[1].plain);
    TEST_ASSERT_EQUAL_INT((int32_t)HELD_W, it[1].from.w);

    /* Given again, the item carries the new generation. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, HELD_OX, HELD_OY));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL_UINT32(gen + 1U, it[1].mask_gen);

    /* Turned by an angle that is no quarter turn, it lands as a texture of its size does. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, label, 30.0f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 4U));
    TEST_ASSERT_TRUE(it[1].free);
    TEST_ASSERT_FALSE(it[1].plain);
    TEST_ASSERT_EQUAL_PTR(s_held, it[1].mask.a8);

    /* A point in its box at the offset finds it. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, label, 0.0f));
    TEST_ASSERT_EQUAL_UINT32(label, kstage_hit(s, &s_tex, 8.5f, 7.5f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 14.5f, 7.5f));

    /* A label with a texture carries the texture and no mask. */
    uint32_t const sp = sprite(s, 3U, 2U, 0.0f, 0.0f);

    TEST_ASSERT_EQUAL_UINT(3U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL_UINT32(sp, it[2].node);
    TEST_ASSERT_NOT_EQUAL(KSTAGE_TEX_NONE, it[2].tex);
    TEST_ASSERT_EQUAL(KSTAGE_FMT_BGRA8888, it[2].fmt);
    TEST_ASSERT_NULL(it[2].mask.a8);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a BGRA canvas is accepted, an A8 one refused; its item carries the format", "[kstage_item]")
{
    kstage_t *const s   = stage_fresh();
    uint32_t const  can = node(s, KSTAGE_NODE_CANVAS, 2.0f, 3.0f);
    static uint32_t px[4U * 3U];
    kstage_canvas_t c   = { px, 4U, 3U, 4U, KSTAGE_FMT_A8, NULL, NULL, NULL };
    kstage_item_t   it[4];

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_canvas(s, can, &c));
    TEST_ASSERT_EQUAL_UINT(1U, walk(s, it, 4U));
    c.fmt = KSTAGE_FMT_BGRA8888;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_canvas(s, can, &c));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_CANVAS, it[1].kind);
    TEST_ASSERT_EQUAL(KSTAGE_FMT_BGRA8888, it[1].fmt);
    TEST_ASSERT_EQUAL_UINT32(4U, it[1].src_w);
    c.fmt = KSTAGE_FMT_RGB565;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_canvas(s, can, &c));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 4U));
    TEST_ASSERT_EQUAL(KSTAGE_FMT_RGB565, it[1].fmt);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

/* ---- A sprite's frames ---- */

TEST_CASE("a sprite's frame is the source part its item reads, plain, cut at the stage's edge or not plain",
          "[kstage_item]")
{
    kstage_t *const s  = stage_fresh();
    uint32_t const  sp = sprite(s, 16U, 8U, 5.0f, 6.0f);
    kstage_item_t   it[2];

    /* 4 across, 2 down: frames of 4 x 4; frame 6 is the second row's third, at (8, 4). */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_frame(s, &s_tex, sp, 4U, 2U, 6U));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 2U));
    TEST_ASSERT_TRUE(it[1].plain);
    px_is(&it[1].to, 5, 6, 4, 4);
    px_is(&it[1].from, 8, 4, 4, 4);
    TEST_ASSERT_EQUAL_UINT32(8U, it[1].src_x);
    TEST_ASSERT_EQUAL_UINT32(4U, it[1].src_y);
    TEST_ASSERT_EQUAL_UINT32(4U, it[1].src_w);
    TEST_ASSERT_EQUAL_UINT32(4U, it[1].src_h);

    /* Past the stage's left and bottom edges: the part of the frame the stage shows, no more. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, sp, -1.0f, (float)STAGE_H - 3.0f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 2U));
    TEST_ASSERT_TRUE(it[1].plain);
    px_is(&it[1].clip, 0, (int32_t)STAGE_H - 3, 3, 3);
    px_is(&it[1].from, 9, 4, 3, 3);

    /* Past the right edge: the frame's right column is the last read, never the next frame's. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, sp, (float)STAGE_W - 2.0f, 0.0f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 2U));
    px_is(&it[1].from, 8, 4, 2, 4);

    /* Scaled, mirrored or a quarter turned: the whole frame, never the texture. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, sp, 5.0f, 6.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 2U));
    TEST_ASSERT_FALSE(it[1].plain);
    px_is(&it[1].to, 3, 4, 8, 8);
    px_is(&it[1].from, 8, 4, 4, 4);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mirror(s, sp, true, true));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, sp, 90.0f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 2U));
    TEST_ASSERT_FALSE(it[1].plain);
    px_is(&it[1].from, 8, 4, 4, 4);

    /* Any angle: the frame's turned box. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, sp, 45.0f));
    TEST_ASSERT_EQUAL_UINT(2U, walk(s, it, 2U));
    TEST_ASSERT_TRUE(it[1].free);
    px_is(&it[1].from, 8, 4, 4, 4);
    TEST_ASSERT_EQUAL_INT(6, it[1].to.w);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}
