/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_compose.c
 * @brief The compositor, judged pixel by pixel on a small stage, and the fit
 *        of a stage on the glass.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "khal_system.h"
#include "kstage_compose.h"

#define PIC_W      8U       /**< The stage's width. */
#define PIC_H      8U       /**< The stage's height. */
#define PIC_STRIDE 12U      /**< The picture's stride: four columns of guard after each row. */
#define GUARD_ROWS 3U       /**< Rows of guard above and below it. */
#define GUARD      0xA5A5U  /**< What a guard pixel holds; never a drawn colour here. */
#define TEX_ALIGN  4U       /**< Alignment asked of the fake PSRAM. */
#define EPS        0.001f   /**< How near two floats must be. */

#define BLUE       0x0000FFUL  /**< 0xRRGGBB. */
#define RED        0xFF0000UL  /**< 0xRRGGBB. */
#define YELLOW     0xFFFF00UL  /**< 0xRRGGBB. */
#define BLUE_565   0x001FU     /**< Blue in RGB565. */
#define RED_565    0xF800U     /**< Red in RGB565. */
#define GREEN_565  0x07E0U     /**< Green in RGB565. */
#define WHITE_565  0xFFFFU     /**< White in RGB565. */
#define YELLOW_565 0xFFE0U     /**< Yellow in RGB565. */
#define PALE_565   0x841FU     /**< White at alpha 128 over blue, in RGB565. */
#define HALF_A     128U        /**< Alpha of half a pixel, rounded up. */

#define GLASS_W    410U     /**< The glass's width. */
#define GLASS_H    502U     /**< The glass's height. */

/** @brief The picture with guard rows around it and guard columns after each row. */
static uint16_t s_mem[(PIC_H + (2U * GUARD_ROWS)) * PIC_STRIDE];

/** @brief The destination over s_mem. */
static kstage_px_dst_t s_dst;

/** @brief The texture table, off the stack: it is several kilobytes. */
static kstage_tex_table_t s_tex;

/** @brief Calls to the canvas's lock: holds and lets go. */
static uint32_t s_holds;
static uint32_t s_lets;   /**< Lets go of the canvas's lock. */
static bool     s_held;   /**< The canvas's lock is held now. */

/** @brief The canvas's lock: counts and keeps the state. */
static void canvas_lock(void *ctx, bool hold)
{
    uint32_t *const tag = (uint32_t *)ctx;

    TEST_ASSERT_NOT_EQUAL(s_held, hold);
    s_held = hold;
    if ( hold )
    {
        s_holds += *tag;
    }
    else
    {
        s_lets += *tag;
    }
}

/** @brief A fresh picture of guards, a fresh table, a fresh stage of PIC_W x PIC_H. */
static kstage_t *stage_fresh(void)
{
    for ( size_t i = 0U; i < (sizeof(s_mem) / sizeof(s_mem[0])); i++ )
    {
        s_mem[i] = (uint16_t)GUARD;
    }
    s_dst.px     = &s_mem[GUARD_ROWS * PIC_STRIDE];
    s_dst.w      = PIC_W;
    s_dst.h      = PIC_H;
    s_dst.stride = PIC_STRIDE;
    s_dst.clip   = (kstage_px_rect_t){ 0, 0, 0, 0 };
    s_holds      = 0U;
    s_lets       = 0U;
    s_held       = false;
    kstage_tex_init(&s_tex);
    fake_psram_reset();

    kstage_t *const s = kstage_create(PIC_W, PIC_H);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_rgb(s, BLUE));
    return s;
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

/** @brief How many pixels of the picture hold a value. */
static uint32_t count_of(uint16_t v)
{
    uint32_t n = 0U;

    for ( uint32_t y = 0U; y < PIC_H; y++ )
    {
        for ( uint32_t x = 0U; x < PIC_W; x++ )
        {
            if ( v == at(x, y) )
            {
                n++;
            }
        }
    }
    return n;
}

/** @brief Add a node of a kind on the stage, asserting it fits. */
static uint32_t add(kstage_t *s, kstage_kind_t kind)
{
    uint32_t n = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, kind, KSTAGE_NODE_NONE, &n));
    return n;
}

/** @brief A rectangle of a colour. */
static uint32_t rect(kstage_t *s, float x, float y, float w, float h, uint32_t rgb)
{
    const uint32_t n = add(s, KSTAGE_NODE_RECT);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, n, x, y));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, w, h));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_rgb(s, n, rgb));
    return n;
}

/** @brief A texture made of given bytes, one reference held. */
static uint32_t texture(const void *bytes, uint32_t w, uint32_t h, kstage_fmt_t fmt, size_t size)
{
    uint32_t    id = KSTAGE_TEX_NONE;
    void *const px = khal_alloc_psram(TEX_ALIGN, size);

    TEST_ASSERT_NOT_NULL(px);
    (void)memcpy(px, bytes, size);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_tex, NULL, px, w, h, fmt, &id));
    return id;
}

/** @brief A sprite of the 2 x 1 picture red then green, at (x, y). */
static uint32_t red_green(kstage_t *s, float x, float y)
{
    static const uint16_t rg[2] = { RED_565, GREEN_565 };
    const uint32_t        n     = add(s, KSTAGE_NODE_SPRITE);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, n,
                                                       texture(rg, 2U, 1U, KSTAGE_FMT_RGB565,
                                                               sizeof(rg)), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, n, x, y));
    return n;
}

TEST_CASE("a rectangle, a sprite and a label compose over the background", "[kstage_compose]")
{
    /* Opaque green, transparent, white at half, opaque white. */
    static const uint8_t bgra[2U * 2U * KSTAGE_BGRA_BYTES] = {
        0x00U, 0xFFU, 0x00U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x00U,
        0xFFU, 0xFFU, 0xFFU, HALF_A, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
    };
    static const uint8_t mask[2] = { 0xFFU, 0x00U };
    kstage_t *const      s       = stage_fresh();

    (void)rect(s, 1.0f, 1.0f, 2.0f, 2.0f, RED);
    const uint32_t sp = add(s, KSTAGE_NODE_SPRITE);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sp,
                                                       texture(bgra, 2U, 2U, KSTAGE_FMT_BGRA8888,
                                                               sizeof(bgra)), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, sp, 5.0f, 5.0f));
    const uint32_t lb = add(s, KSTAGE_NODE_LABEL);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, lb,
                                                       texture(mask, 2U, 1U, KSTAGE_FMT_A8,
                                                               sizeof(mask)), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, lb, 0.0f, 7.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_rgb(s, lb, YELLOW));

    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_TRUE(guards_hold());

    TEST_ASSERT_EQUAL_HEX16(RED_565, at(1U, 1U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(2U, 2U));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(5U, 5U));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(6U, 5U));
    TEST_ASSERT_EQUAL_HEX16(PALE_565, at(5U, 6U));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, at(6U, 6U));
    TEST_ASSERT_EQUAL_HEX16(YELLOW_565, at(0U, 7U));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(1U, 7U));
    TEST_ASSERT_EQUAL_UINT32((PIC_W * PIC_H) - 8U, count_of(BLUE_565));

    /* Nothing changed: no compose is asked, and a set to the same value asks none. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, lb, 0.0f, 7.0f));
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, lb, 1.0f, 7.0f));
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_delete(s, &s_tex);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a label's mask lands at its offset from the position", "[kstage_compose]")
{
    static const uint8_t mask[2] = { 0xFFU, 0xFFU };
    kstage_t *const      s       = stage_fresh();
    const uint32_t       lb      = add(s, KSTAGE_NODE_LABEL);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, lb, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_rgb(s, lb, YELLOW));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, lb,
                                                       texture(mask, 2U, 1U, KSTAGE_FMT_A8, sizeof(mask)), -3, -2));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_TRUE(guards_hold());
    TEST_ASSERT_EQUAL_HEX16(YELLOW_565, at(1U, 2U));
    TEST_ASSERT_EQUAL_HEX16(YELLOW_565, at(2U, 2U));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(4U, 4U));
    TEST_ASSERT_EQUAL_UINT32(2U, count_of(YELLOW_565));
    kstage_delete(s, &s_tex);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("layer, making, parents and nothing-to-draw decide what shows", "[kstage_compose]")
{
    kstage_t *const s     = stage_fresh();
    const uint32_t  first = rect(s, 0.0f, 0.0f, 4.0f, 4.0f, RED);
    const uint32_t  later = rect(s, 2.0f, 2.0f, 4.0f, 4.0f, YELLOW);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(YELLOW_565, at(3U, 3U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, first, 1));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 3U));

    /* A child hides with its parent; its parent's opacity is not its own. */
    const uint32_t child = rect(s, 1.0f, 1.0f, 1.0f, 1.0f, BLUE);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_parent(s, child, later));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, child, 2));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, later, 0U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(3U, 3U));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(5U, 5U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_rgb(s, child, YELLOW));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(YELLOW_565, at(3U, 3U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, later, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 3U));

    /* Scale 0, a negative scale, opacity 0 and a 0 x 0 shape draw nothing. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, first, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, count_of(BLUE_565));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, first, -2.0f, -2.0f));
    const uint32_t zero = rect(s, 1.0f, 1.0f, 0.0f, 0.0f, RED);
    const uint32_t dot  = add(s, KSTAGE_NODE_CIRCLE);
    const uint32_t ln   = add(s, KSTAGE_NODE_LINE);
    const uint32_t sp   = red_green(s, 1.0f, 1.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, dot, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, -1.0f, -1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, 1.0f, 1.0f));
    (void)zero;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, count_of(BLUE_565));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, sp, 0U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, count_of(BLUE_565));
    TEST_ASSERT_TRUE(guards_hold());
    kstage_delete(s, &s_tex);
}

TEST_CASE("a sprite turns and mirrors about its centre", "[kstage_compose]")
{
    kstage_t *const s  = stage_fresh();
    const uint32_t  sp = red_green(s, 2.0f, 2.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(2U, 2U));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(3U, 2U));

    /* A quarter clockwise: left goes to the top; the box is (2.5, 1.5) 1 x 2. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, sp, 80.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(2U, 1U));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(2U, 2U));
    TEST_ASSERT_EQUAL_UINT32((PIC_W * PIC_H) - 2U, count_of(BLUE_565));

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, sp, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mirror(s, sp, true, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(2U, 2U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 2U));

    /* Scale 2 about the centre (3, 2.5): (1, 1.5) 4 x 2. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mirror(s, sp, false, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(1U, 2U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(2U, 1U));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(4U, 2U));
    TEST_ASSERT_EQUAL_UINT32(4U, count_of(RED_565));
    TEST_ASSERT_EQUAL_UINT32(4U, count_of(GREEN_565));
    TEST_ASSERT_TRUE(guards_hold());
    kstage_delete(s, &s_tex);
}

TEST_CASE("a node partly or wholly off the stage is clipped at any scale, mirror or turn",
          "[kstage_compose]")
{
    static const float where[][2] = {
        { -3.0f, -3.0f }, { 6.0f, 6.0f }, { -100.0f, 3.0f }, { 7.0f, -2.0f }, { 3.0f, 7.5f },
    };
    static const float scales[] = { 0.5f, 1.0f, 3.0f, 7.0f };
    kstage_t *const    s        = stage_fresh();
    const uint32_t     sp       = red_green(s, 0.0f, 0.0f);
    const uint32_t     dot      = add(s, KSTAGE_NODE_CIRCLE);
    const uint32_t     ln       = add(s, KSTAGE_NODE_LINE);
    const uint32_t     box      = rect(s, 0.0f, 0.0f, 3.0f, 2.0f, YELLOW);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, dot, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 5.0f, -3.0f));
    for ( size_t w = 0U; w < (sizeof(where) / sizeof(where[0])); w++ )
    {
        for ( size_t k = 0U; k < (sizeof(scales) / sizeof(scales[0])); k++ )
        {
            for ( uint32_t look = 0U; look < (KSTAGE_TURNS * 4U); look++ )
            {
                const uint32_t nodes[] = { sp, dot, ln, box };

                for ( size_t i = 0U; i < (sizeof(nodes) / sizeof(nodes[0])); i++ )
                {
                    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, nodes[i], where[w][0], where[w][1]));
                    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, nodes[i], scales[k], scales[k]));
                    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, nodes[i],
                                                                    KSTAGE_QUARTER_DEG *
                                                                        (float)(look % KSTAGE_TURNS)));
                    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mirror(s, nodes[i],
                                                                      0U != (look & 4U),
                                                                      0U != (look & 8U)));
                }
                TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
                TEST_ASSERT_TRUE(guards_hold());
            }
        }
    }
    kstage_delete(s, &s_tex);
}

TEST_CASE("absurd nodes are cut or left out, never walked whole", "[kstage_compose]")
{
    kstage_t *const s    = stage_fresh();
    const uint32_t  huge = rect(s, -1.0e6f, -1.0e6f, 2.0e6f, 2.0e6f, RED);

    /* A rectangle is cut to the window first: it still fills the stage. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, count_of(RED_565));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, huge, false));

    /* A line, a circle and a sprite reaching past the window are not drawn. */
    const uint32_t ln = add(s, KSTAGE_NODE_LINE);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, -1.0e6f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 2.0e6f, 0.0f));
    const uint32_t dot = add(s, KSTAGE_NODE_CIRCLE);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, dot, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, dot, KSTAGE_DRAW_LIMIT));
    const uint32_t sp = red_green(s, 3.0f, 3.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 1.0e30f, 1.0e30f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, count_of(BLUE_565));

    /* Inside the window they are drawn. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, 0.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 7.0f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, dot, 4.0f, 6.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, dot, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, ln, 1));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, at(0U, 4U));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, at(7U, 4U));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, at(3U, 5U));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, at(4U, 6U));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(5U, 6U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(3U, 3U));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(4U, 3U));
    TEST_ASSERT_TRUE(guards_hold());
    kstage_delete(s, &s_tex);
}

TEST_CASE("a canvas is read under its owner's lock, and a background texture over its colour",
          "[kstage_compose]")
{
    static const uint16_t bg[2U * 2U] = { RED_565, RED_565, RED_565, GREEN_565 };
    uint16_t              px[2U * 3U]  = { WHITE_565, YELLOW_565, 0U, GREEN_565, RED_565, 0U };
    uint32_t              tag          = 1U;
    kstage_t *const       s            = stage_fresh();
    const uint32_t        cv           = add(s, KSTAGE_NODE_CANVAS);
    kstage_canvas_t       c            = { px, 2U, 2U, 3U, canvas_lock, &tag };

    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_tex(s, &s_tex, texture(bg, 2U, 2U, KSTAGE_FMT_RGB565,
                                                                     sizeof(bg))));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_canvas(s, cv, &c));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, cv, 5.0f, 5.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(1U, s_holds);
    TEST_ASSERT_EQUAL_UINT32(1U, s_lets);
    TEST_ASSERT_FALSE(s_held);
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(1U, 1U));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(2U, 0U));
    TEST_ASSERT_EQUAL_HEX16(WHITE_565, at(5U, 5U));
    TEST_ASSERT_EQUAL_HEX16(YELLOW_565, at(6U, 5U));
    TEST_ASSERT_EQUAL_HEX16(GREEN_565, at(5U, 6U));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(6U, 6U));

    /* The owner drew: it says so, and the next compose reads the new pixels. */
    px[0] = RED_565;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_redraw(s, cv));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(5U, 5U));
    TEST_ASSERT_EQUAL_UINT32(2U, s_holds);

    /* Off the stage, or hidden, the lock is not taken. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, cv, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(2U, s_holds);

    /* A canvas with no lock is read as it is. */
    c.lock = NULL;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_canvas(s, cv, &c));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, cv, true));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(2U, s_holds);
    TEST_ASSERT_EQUAL_HEX16(RED_565, at(5U, 5U));

    /* No texture: the colour alone. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_tex(s, &s_tex, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_HEX16(BLUE_565, at(0U, 0U));
    TEST_ASSERT_TRUE(guards_hold());
    kstage_delete(s, &s_tex);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a picture of another size, or no picture, is not composed", "[kstage_compose]")
{
    kstage_t *const s = stage_fresh();
    kstage_px_dst_t d = s_dst;

    d.w = PIC_W - 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_compose(s, &s_tex, &d));
    d   = s_dst;
    d.px = NULL;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_compose(s, &s_tex, &d));
    d        = s_dst;
    d.stride = PIC_W - 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_compose(s, &s_tex, &d));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_compose(s, NULL, &s_dst));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_compose(NULL, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_compose(s, &s_tex, NULL));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_TRUE(guards_hold());
    TEST_ASSERT_EQUAL_HEX16(GUARD, at(0U, 0U));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a stage fits the glass by the largest scale in sixteenths, centred", "[kstage_compose]")
{
    kstage_fit_t f;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W, GLASS_H, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_FIT_ONE, f.scale);
    TEST_ASSERT_EQUAL_INT32(0, f.x);
    TEST_ASSERT_EQUAL_INT32(0, f.y);
    TEST_ASSERT_EQUAL_UINT32(GLASS_W, f.w);
    TEST_ASSERT_EQUAL_UINT32(GLASS_H, f.h);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W / 2U, GLASS_H / 2U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(2U * KSTAGE_FIT_ONE, f.scale);
    TEST_ASSERT_EQUAL_INT32(0, f.x);
    TEST_ASSERT_EQUAL_INT32(0, f.y);
    TEST_ASSERT_EQUAL_UINT32(GLASS_W, f.w);
    TEST_ASSERT_EQUAL_UINT32(GLASS_H, f.h);

    /* 100 x 100: 410 * 16 / 100 = 65 sixteenths across, 80 down; 65 wins. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(100U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(65U, f.scale);
    TEST_ASSERT_EQUAL_UINT32(406U, f.w);
    TEST_ASSERT_EQUAL_UINT32(406U, f.h);
    TEST_ASSERT_EQUAL_INT32(2, f.x);
    TEST_ASSERT_EQUAL_INT32(48, f.y);

    /* 137 x 91: 47 sixteenths; 402 x 267 leaves 8 and 235, centred by floor. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(137U, 91U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(47U, f.scale);
    TEST_ASSERT_EQUAL_UINT32(402U, f.w);
    TEST_ASSERT_EQUAL_UINT32(267U, f.h);
    TEST_ASSERT_EQUAL_INT32(4, f.x);
    TEST_ASSERT_EQUAL_INT32(117, f.y);

    /* Larger than the glass, it shrinks. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W * 2U, GLASS_H * 2U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_FIT_ONE / 2U, f.scale);
    TEST_ASSERT_EQUAL_UINT32(GLASS_W, f.w);

    /* A stage the glass cannot show a sixteenth of, or no size, does not fit. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(200U, 200U, 10U, 10U, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(0U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(100U, 100U, GLASS_W, 0U, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(KSTAGE_SIDE_MAX + 1U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(100U, 100U, GLASS_W, GLASS_H, NULL));
}

TEST_CASE("a glass point maps to the stage only inside the picture", "[kstage_compose]")
{
    kstage_fit_t f;
    float        x = 0.0f;
    float        y = 0.0f;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W, GLASS_H, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 0, 0, &x, &y));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f, x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f, y);
    TEST_ASSERT_FALSE(kstage_to_stage(&f, (int32_t)GLASS_W, 0, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, -1, 0, &x, &y));

    /* 100 x 100 at 65 sixteenths: the picture is (2, 48) 406 x 406. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(100U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 2, 48, &x, &y));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f * 16.0f / 65.0f, x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f * 16.0f / 65.0f, y);
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 407, 453, &x, &y));
    TEST_ASSERT_TRUE(x < 100.0f);
    TEST_ASSERT_TRUE(y < 100.0f);
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 1, 100, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 408, 100, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 200, 47, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 200, 454, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(NULL, 200, 200, &x, &y));

    /* A node at the stage's edge hears no point outside the picture. */
    kstage_t *const s = kstage_create(100U, 100U);
    uint32_t        n = KSTAGE_NODE_NONE;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE, &n));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, n, -10.0f, -10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, 20.0f, 20.0f));
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 2, 48, &x, &y));
    TEST_ASSERT_EQUAL_UINT32(n, kstage_hit(s, x, y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 1, 47, &x, &y));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a rectangle whose box overflows to no number draws nothing", "[kstage_compose]")
{
    kstage_t *const s = stage_fresh();
    const uint32_t  r = rect(s, 3.0e38f, 0.0f, 3.0e38f, 4.0f, RED);

    /* The centre and the side are infinite: the edge is infinity less infinity. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_compose(s, &s_tex, &s_dst));
    TEST_ASSERT_EQUAL_UINT32(PIC_W * PIC_H, count_of(BLUE_565));
    TEST_ASSERT_TRUE(guards_hold());
    kstage_delete(s, &s_tex);
}
