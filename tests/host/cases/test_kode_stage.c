/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_stage.c
 * @brief A screen's stage as one frame of accelerator passes: order, boxes,
 *        the scratch picture, the nodes' blocks, the shared textures, the
 *        smaller stage, and the refusals.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_compose_frame.h"
#include "khal_system.h"
#include "kode_stage.h"
#include "kstage_compose.h"

#define GLASS_W   410U       /**< The glass's width. */
#define GLASS_H   502U       /**< The glass's height. */
#define SMALL     200U       /**< A smaller stage's side. */
#define SIDE      16U        /**< A sprite's side. */
#define TEX_ALIGN 4U         /**< Alignment asked of the fake PSRAM. */
#define RED       0xFF0000UL /**< 0xRRGGBB. */
#define BLUE      0x0000FFUL /**< 0xRRGGBB. */
#define GREY      0x808080UL /**< 0xRRGGBB. */
#define HALF_OPA  128U       /**< Half opacity. */
#define TWICE     32U        /**< Twice the size, in sixteenths. */
#define GRID_ROW  20U        /**< Sprites in a row of the full scene. */
#define GRID_STEP 20.0f      /**< Pixels between them. */
#define GRID_AT   10.0f      /**< The first one's corner: every one wholly on the glass. */

/** @brief The frame, off the stack: it is tens of kilobytes. */
static kdrv_compose_frame_t s_frame;

/** @brief A destination picture whole cache lines long, for kdrv_compose_pass_check(). */
static kdrv_compose_pic_t s_dst;

/** @brief Calls to a canvas's lock. */
static uint32_t s_locks;

/** @brief A canvas's lock: counts its holds. */
static void canvas_lock(void *ctx, bool hold)
{
    (void)ctx;
    if ( hold )
    {
        s_locks++;
    }
}

/** @brief Where frames draw: the destination picture, the glass's size. */
static kode_stage_dst_t dst_glass(void)
{
    kode_stage_dst_t d;

    if ( NULL == s_dst.px )
    {
        /* Whole cache lines, as a picture a pass writes must be. */
        s_dst.bytes = (((GLASS_W * GLASS_H * KDRV_COMPOSE_PX_BYTES) + KDRV_COMPOSE_ALIGN) - 1U)
                      & ~(KDRV_COMPOSE_ALIGN - 1U);
        s_dst.px    = (uint8_t *)aligned_alloc(KDRV_COMPOSE_ALIGN, s_dst.bytes);
        s_dst.w     = (uint16_t)GLASS_W;
        s_dst.h     = (uint16_t)GLASS_H;
        s_dst.fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
    }
    (void)memset(&d, 0, sizeof(d));
    d.pic = s_dst;
    d.to  = (uint8_t)KDRV_COMPOSE_TO_PIC;
    return d;
}

/** @brief A frame that must be made. */
static void frame_ok(kode_stage_t *s, const kode_stage_dst_t *d)
{
    kode_stage_why_t why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_frame(s, d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
}

/** @brief Whether every pass that writes the destination fits it as kdrv checks a pass. */
static void dst_passes_fit(void)
{
    for ( uint32_t i = 0U; i < s_frame.count; i++ )
    {
        if ( KDRV_COMPOSE_INTO_DST == s_frame.pass[i].into )
        {
            kdrv_compose_why_t why = KDRV_COMPOSE_WHY_NONE;

            kode_status_t const st = kdrv_compose_pass_check(&s_dst, &s_frame.pass[i], NULL, &why);

            TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_NONE, why, "a pass into the destination fits it");
            TEST_ASSERT_EQUAL(KODE_OK, st);
        }
    }
}

/** @brief A BGRA8888 texture of SIDE x SIDE in an engine's table, one reference held. */
static uint32_t texture(kode_stages_t *e, const char *key)
{
    uint32_t    id = KSTAGE_TEX_NONE;
    void *const px = khal_alloc_psram(TEX_ALIGN, (size_t)SIDE * SIDE * KSTAGE_BGRA_BYTES);

    TEST_ASSERT_NOT_NULL(px);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), key, px, SIDE, SIDE,
                                              KSTAGE_FMT_BGRA8888, &id));
    return id;
}

/** @brief A node of a kind at (x, y). */
static uint32_t node(kode_stage_t *s, kstage_kind_t kind, float x, float y)
{
    uint32_t n = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(s, kind, KSTAGE_NODE_NONE, &n));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, x, y));
    return n;
}

/** @brief A sprite showing a texture at (x, y); the reference given is taken over. */
static uint32_t sprite(kode_stage_t *s, uint32_t id, float x, float y)
{
    uint32_t const n = node(s, KSTAGE_NODE_SPRITE, x, y);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_texture(s, n, id));
    return n;
}

/** @brief An engine and a glass-sized stage, the counts of PSRAM fresh. */
static kode_stage_t *fresh(kode_stages_t **e)
{
    fake_psram_reset();
    *e = kode_stages_create();
    TEST_ASSERT_NOT_NULL(*e);

    kode_stage_t *const s = kode_stage_make(*e, GLASS_W, GLASS_H);

    TEST_ASSERT_NOT_NULL(s);
    return s;
}

/** @brief Free a stage and its engine. */
static void done(kode_stages_t *e, kode_stage_t *s)
{
    kode_stage_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("three nodes on two layers give their passes in draw order", "[kode_stage]")
{
    kode_stages_t     *e     = NULL;
    kode_stage_t *const s    = fresh(&e);
    uint32_t const      front = sprite(s, texture(e, NULL), 100.0f, 110.0f);
    uint32_t const      box   = node(s, KSTAGE_NODE_RECT, 10.0f, 20.0f);
    kode_stage_dst_t const d = dst_glass();

    (void)sprite(s, texture(e, NULL), 50.0f, 60.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_layer(s, front, 1));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, box, 30.0f, 40.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, box, RED));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.scratches);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_TO_PIC, s_frame.to);
    /* The background, whole and opaque. */
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[0].kind);
    TEST_ASSERT_EQUAL_HEX32(0xFF000000U | BLUE, s_frame.pass[0].colour);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[0].clip.w);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, s_frame.pass[0].clip.h);
    /* The rectangle, a fill of its box. */
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_HEX32(0xFF000000U | RED, s_frame.pass[1].colour);
    TEST_ASSERT_EQUAL_UINT16(10U, s_frame.pass[1].clip.x);
    TEST_ASSERT_EQUAL_UINT16(20U, s_frame.pass[1].clip.y);
    TEST_ASSERT_EQUAL_UINT16(30U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(40U, s_frame.pass[1].from.h);
    /* The sprite of layer 0, then the one of layer 1: blends, whole. */
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[2].kind);
    TEST_ASSERT_EQUAL_INT16(50, s_frame.pass[2].x);
    TEST_ASSERT_EQUAL_INT16(60, s_frame.pass[2].y);
    TEST_ASSERT_EQUAL_UINT16(SIDE, s_frame.pass[2].from.w);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_BGRA8888, s_frame.pass[2].src.fmt);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[3].kind);
    TEST_ASSERT_EQUAL_INT16(100, s_frame.pass[3].x);
    TEST_ASSERT_EQUAL_INT16(110, s_frame.pass[3].y);
    dst_passes_fit();
    done(e, s);
}

TEST_CASE("a hidden node, opacity 0, a shape of no size and scale 0 make no pass", "[kode_stage]")
{
    kode_stages_t     *e    = NULL;
    kode_stage_t *const s   = fresh(&e);
    uint32_t const      hid = sprite(s, texture(e, NULL), 10.0f, 10.0f);
    uint32_t const      see = sprite(s, texture(e, NULL), 10.0f, 10.0f);
    uint32_t const      big = sprite(s, texture(e, NULL), 10.0f, 10.0f);
    uint32_t const      box = node(s, KSTAGE_NODE_RECT, 10.0f, 10.0f);
    kode_stage_dst_t const d = dst_glass();

    (void)node(s, KSTAGE_NODE_CIRCLE, 10.0f, 10.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(s, hid, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, see, 0U));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, big, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, box, 0.0f, 0.0f));

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[0].kind);
    done(e, s);
}

TEST_CASE("a sprite partly off the stage is cut with its source; wholly off, it is no pass",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    (void)sprite(s, texture(e, NULL), -5.0f, (float)GLASS_H - 4.0f);
    (void)sprite(s, texture(e, NULL), (float)GLASS_W + 1.0f, 0.0f);

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_INT16(0, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_INT16((int16_t)(GLASS_H - 4U), s_frame.pass[1].y);
    TEST_ASSERT_EQUAL_UINT16(5U, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(SIDE - 5U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.pass[1].from.h);
    TEST_ASSERT_EQUAL_UINT16(SIDE - 5U, s_frame.pass[1].clip.w);
    dst_passes_fit();
    done(e, s);
}

TEST_CASE("a scaled, mirrored or turned sprite goes through the scratch picture", "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    uint32_t const      n  = sprite(s, texture(e, NULL), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    /* Twice the size about its centre (108, 108): a copy into the scratch picture, then a blend. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.scratches);
    TEST_ASSERT_EQUAL_UINT16(2U * SIDE, s_frame.scratch[0].w);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_BGRA8888, s_frame.scratch[0].fmt);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sy);
    TEST_ASSERT_EQUAL_INT16(0, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[2].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[2].into);
    TEST_ASSERT_EQUAL_PTR(s_frame.scratch[0].px, s_frame.pass[2].src.px);
    TEST_ASSERT_EQUAL_INT16(92, s_frame.pass[2].x);
    TEST_ASSERT_EQUAL_UINT16(2U * SIDE, s_frame.pass[2].from.w);
    dst_passes_fit();

    /* Mirrored left for right, then a quarter clockwise: the accelerator's
     * three counter-clockwise, the mirror top for bottom after it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, true, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 90.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(3U, s_frame.pass[1].turns);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_MIRROR_Y, s_frame.pass[1].flags);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sx);

    /* Partly off the stage: the scratch block is cleared, the copy lands short of its corner. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, -4.0f, 10.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_HEX32(0U, s_frame.pass[1].colour);
    TEST_ASSERT_EQUAL_UINT16(SIDE - 4U, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_INT16(-4, s_frame.pass[2].x);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_MIRROR_X, s_frame.pass[2].flags);
    TEST_ASSERT_EQUAL_INT16(0, s_frame.pass[3].x);
    TEST_ASSERT_EQUAL_UINT16(SIDE - 4U, s_frame.pass[3].from.w);
    dst_passes_fit();

    /* Its own size, no turn, no mirror: one blend. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, false, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 4.0f, 10.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.scratches);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    done(e, s);
}

TEST_CASE("a circle's mask is made once and again only for a new radius", "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      c = node(s, KSTAGE_NODE_CIRCLE, 50.0f, 60.0f);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, c, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, c, RED));
    frame_ok(s, &d);

    const void *const mask   = kode_stage_block(s, c);
    unsigned const    allocs = fake_psram_alloc_count();
    unsigned const    frees  = fake_psram_free_count();

    TEST_ASSERT_NOT_NULL(mask);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_PTR(mask, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_HEX32(RED, s_frame.pass[1].colour);
    TEST_ASSERT_EQUAL_INT16(40, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT16(20U, s_frame.pass[1].from.w);
    /* Its centre's row is whole; its corner is not. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, ((const uint8_t *)mask)[(10U * 20U) + 10U]);
    TEST_ASSERT_EQUAL_UINT8(0U, ((const uint8_t *)mask)[0]);

    /* A colour, an opacity and a move make no new mask. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, c, BLUE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, c, (uint8_t)HALF_OPA));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, c, 70.0f, 60.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(mask, kode_stage_block(s, c));
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_HEX32(BLUE, s_frame.pass[1].colour);
    TEST_ASSERT_EQUAL_UINT8(HALF_OPA, s_frame.pass[1].opa);

    /* A new radius: one new mask, the old one freed. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, c, 12.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT16(24U, s_frame.pass[1].from.w);

    /* Removed: its mask goes with it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_remove(s, c));
    TEST_ASSERT_EQUAL_UINT(frees + 2U, fake_psram_free_count());
    TEST_ASSERT_NULL(kode_stage_block(s, c));
    done(e, s);
}

TEST_CASE("a free turn makes the sprite's own picture, remade only for a new angle",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      n = sprite(s, texture(e, NULL), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 30.0f));
    frame_ok(s, &d);

    const void *const turned = kode_stage_block(s, n);
    unsigned const    allocs = fake_psram_alloc_count();

    TEST_ASSERT_NOT_NULL(turned);
    /* 16 x 16 at 30 degrees: 21.86, so 22 x 22, blended as it is. */
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_PTR(turned, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(22U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_INT16(97, s_frame.pass[1].x);

    /* A move and a scale make none: the scale goes through the scratch picture. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 120.0f, 100.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(turned, kode_stage_block(s, n));
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_PTR(turned, s_frame.pass[1].src.px);

    /* A new angle makes a new one. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 31.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs + 1U + 1U, fake_psram_alloc_count());
    done(e, s);
}

TEST_CASE("a label and a see-through rectangle blend masks in their colours; a canvas a copy",
          "[kode_stage]")
{
    static uint16_t     pixels[4U * 3U];
    kode_stages_t     *e     = NULL;
    kode_stage_t *const s    = fresh(&e);
    uint32_t const      label = node(s, KSTAGE_NODE_LABEL, 20.0f, 20.0f);
    uint32_t const      box   = node(s, KSTAGE_NODE_RECT, 30.0f, 40.0f);
    uint32_t const      can   = node(s, KSTAGE_NODE_CANVAS, 60.0f, 70.0f);
    uint32_t            id    = KSTAGE_TEX_NONE;
    void *const         px    = khal_alloc_psram(TEX_ALIGN, (size_t)SIDE * SIDE);
    kstage_canvas_t     c     = { pixels, 4U, 3U, 4U, canvas_lock, NULL };
    kode_stage_dst_t const d  = dst_glass();

    TEST_ASSERT_NOT_NULL(px);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, px, SIDE, SIDE,
                                              KSTAGE_FMT_A8, &id));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_texture(s, label, id));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, label, GREY));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, box, 8.0f, 6.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, box, (uint8_t)HALF_OPA));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &c));
    s_locks = 0U;

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    /* The label as it is: its mask in its colour, no block of its own. */
    TEST_ASSERT_EQUAL_PTR(px, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_HEX32(GREY, s_frame.pass[1].colour);
    TEST_ASSERT_NULL(kode_stage_block(s, label));
    /* The rectangle: a whole mask, at half. */
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[2].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[2].src.fmt);
    TEST_ASSERT_EQUAL_UINT16(8U, s_frame.pass[2].from.w);
    TEST_ASSERT_EQUAL_UINT8(HALF_OPA, s_frame.pass[2].opa);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[2].src.px[(6U * 8U) - 1U]);
    /* The canvas: a copy taken under its lock. */
    TEST_ASSERT_EQUAL_UINT(1U, s_locks);
    TEST_ASSERT_EQUAL_PTR(kode_stage_block(s, can), s_frame.pass[3].src.px);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_RGB565, s_frame.pass[3].src.fmt);
    dst_passes_fit();

    /* Scaled, the label is drawn from a mask of its own. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, label, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_NOT_NULL(kode_stage_block(s, label));
    TEST_ASSERT_EQUAL_PTR(kode_stage_block(s, label), s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(2U * SIDE, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[1].src.fmt);
    done(e, s);
}

TEST_CASE("two screens share one texture; freeing one keeps it", "[kode_stage]")
{
    kode_stages_t     *e     = NULL;
    kode_stage_t *const one  = fresh(&e);
    kode_stage_t *const two  = kode_stage_make(e, GLASS_W, GLASS_H);
    uint32_t const      id   = texture(e, "data/ship.png");
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_NOT_NULL(two);
    (void)sprite(one, id, 10.0f, 10.0f);
    TEST_ASSERT_EQUAL_UINT(id, kstage_tex_find(kode_stages_tex(e), "data/ship.png"));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
    (void)sprite(two, id, 20.0f, 20.0f);
    TEST_ASSERT_EQUAL_UINT(2U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    /* An engine with a stage held is not deleted. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stages_delete(e));
    kode_stage_free(one);
    TEST_ASSERT_NOT_NULL(kstage_tex_get(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL_UINT(1U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    frame_ok(two, &d);
    TEST_ASSERT_EQUAL_PTR(kstage_tex_get(kode_stages_tex(e), id)->pixels, s_frame.pass[1].src.px);
    done(e, two);
}

TEST_CASE("a smaller stage is drawn into its picture, then scaled onto the glass", "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t       d = dst_glass();
    kstage_fit_t           fit;

    d.to   = (uint8_t)KDRV_COMPOSE_TO_BACK;
    d.flip = true;
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_size(s, SMALL, SMALL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, GREY));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(SMALL, SMALL, GLASS_W, GLASS_H, &fit));
    (void)sprite(s, texture(e, NULL), 10.0f, 10.0f);
    frame_ok(s, &d);

    /* The stage's picture is scratch picture 1: the background and the sprite go there. */
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.scratches);
    TEST_ASSERT_EQUAL_UINT16(SMALL, s_frame.scratch[0].w);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_RGB565, s_frame.scratch[0].fmt);
    TEST_ASSERT_TRUE(s_frame.flip);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_TO_BACK, s_frame.to);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[0].into);
    TEST_ASSERT_EQUAL_UINT16(SMALL, s_frame.pass[0].clip.w);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[1].into);

    /* Then the room round it, and last one copy at the fit's scale and place. */
    uint32_t fills = 0U;

    for ( uint32_t i = 2U; i < (uint32_t)s_frame.count - 1U; i++ )
    {
        TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[i].kind);
        TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[i].into);
        TEST_ASSERT_EQUAL_HEX32(0xFF000000U | GREY, s_frame.pass[i].colour);
        fills++;
    }
    TEST_ASSERT_EQUAL_UINT(4U, fills);

    const kdrv_compose_pass_t *const last = &s_frame.pass[s_frame.count - 1U];

    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, last->kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, last->into);
    TEST_ASSERT_EQUAL_PTR(s_frame.scratch[0].px, last->src.px);
    TEST_ASSERT_EQUAL_UINT16(fit.scale, last->sx);
    TEST_ASSERT_EQUAL_UINT16(fit.scale, last->sy);
    TEST_ASSERT_EQUAL_INT16(fit.x, last->x);
    TEST_ASSERT_EQUAL_INT16(fit.y, last->y);
    TEST_ASSERT_EQUAL_UINT16(fit.w, last->clip.w);
    TEST_ASSERT_EQUAL_UINT16(fit.h, last->clip.h);
    dst_passes_fit();

    /* A scaled sprite on it takes scratch picture 2. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, kstage_node_at(kode_stage_read(s), 0U), 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT8(2U, s_frame.scratches);
    TEST_ASSERT_EQUAL_UINT8(2U, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[2].into);
    TEST_ASSERT_EQUAL_PTR(s_frame.scratch[1].px, s_frame.pass[2].src.px);
    done(e, s);
}

TEST_CASE("nothing changed since the last frame asks for none", "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    kode_stage_why_t       why = KODE_STAGE_WHY_NONE;

    (void)sprite(s, texture(e, NULL), 10.0f, 10.0f);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_frame(s, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);

    /* Its screen back on the glass: a frame whatever changed. */
    kode_stage_redraw_all(s);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_frame(s, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    done(e, s);
}

TEST_CASE("a scene of more passes than the frame holds is refused whole", "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    uint32_t const      id = texture(e, NULL);
    kode_stage_dst_t       d   = dst_glass();
    kode_stage_why_t       why = KODE_STAGE_WHY_NONE;

    /* Every node scaled: two passes each, 512, and the background: 513. */
    for ( uint32_t i = 0U; i < KODE_STAGE_NODES; i++ )
    {
        if ( 0U != i )
        {
            TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
        }
        uint32_t const n = sprite(s, id, GRID_AT + ((float)(i % GRID_ROW) * GRID_STEP),
                                  GRID_AT + ((float)(i / GRID_ROW) * GRID_STEP));

        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.5f));
    }
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16((2U * KODE_STAGE_NODES) + 1U, s_frame.count);

    /* Two left free for the caller's own: 511 is too few. */
    d.spare = 2U;
    kode_stage_redraw_all(s);
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(s, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_PASSES, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.scratches);

    /* A refused frame keeps the stage changed: the next ask makes it. */
    d.spare = 0U;
    frame_ok(s, &d);
    done(e, s);
}

TEST_CASE("a scale past the accelerator's, or a stage it cannot read, is refused", "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    uint32_t const      n  = sprite(s, texture(e, NULL), 0.0f, 0.0f);
    kode_stage_dst_t const d = dst_glass();
    kode_stage_why_t       why = KODE_STAGE_WHY_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 20.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(s, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SCALE, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_size(s, KDRV_COMPOSE_SIDE_MAX + 1U, SMALL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(s, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SIDE, why);

    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(s, NULL, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    done(e, s);
}
