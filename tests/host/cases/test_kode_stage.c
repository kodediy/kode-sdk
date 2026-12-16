/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_stage.c
 * @brief A screen's stage as one frame of accelerator passes: order, boxes,
 *        the scratch picture, the nodes' blocks, the shared textures, the
 *        smaller stage, and the refusals.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_compose_frame.h"
#include "khal_system.h"
#include "kode_stage.h"
#include "kode_wstage.h"
#include "stage_support.h"
#include "kstage_fit.h"
#include "kstage_item.h"
#include "kstage_px.h"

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
#define WIDGET_NODES  228U   /**< The densest widget stage's nodes. */

/** @brief The frame, off the stack: it is tens of kilobytes. */
static kdrv_compose_frame_t s_frame;

/** @brief A destination picture whole cache lines long, as kdrv_compose_frame_check() wants it. */
static kdrv_compose_pic_t s_dst;

/** @brief The panel's back framebuffer as a frame that writes it is checked against. */
static kdrv_compose_pic_t s_back;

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

/** @brief A glass-sized RGB565 picture whole cache lines long, as a picture a pass writes must be. */
static kdrv_compose_pic_t glass_pic(void)
{
    kdrv_compose_pic_t p;

    p.bytes = (((GLASS_W * GLASS_H * KDRV_COMPOSE_PX_BYTES) + KDRV_COMPOSE_ALIGN) - 1U)
              & ~(KDRV_COMPOSE_ALIGN - 1U);
    p.px    = (uint8_t *)aligned_alloc(KDRV_COMPOSE_ALIGN, p.bytes);
    p.w     = (uint16_t)GLASS_W;
    p.h     = (uint16_t)GLASS_H;
    p.fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
    TEST_ASSERT_NOT_NULL(p.px);
    return p;
}

/** @brief Where frames draw: the destination picture, the glass's size. */
static kode_stage_dst_t dst_glass(void)
{
    kode_stage_dst_t d;

    if ( NULL == s_dst.px )
    {
        s_dst  = glass_pic();
        s_back = glass_pic();
    }
    (void)memset(&d, 0, sizeof(d));
    d.pic = s_dst;
    d.to  = (uint8_t)KDRV_COMPOSE_TO_PIC;
    return d;
}

/** @brief A frame of the app's part alone, with the app's budget. */
static kode_status_t frame_one(kode_stage_t *s, const kode_stage_dst_t *d, kode_stage_why_t *why)
{
    kode_stage_part_t const app = { s, (uint16_t)KODE_STAGE_APP_PASSES };

    return kode_stage_frame(&app, 1U, d, &s_frame, why);
}

/**
 * @brief A frame of parts that must be made, and that the accelerator's
 *        owner takes whole: its destination, every scratch picture, every
 *        pass and the picture each one's @c into names.
 */
static void frame_parts_ok(const kode_stage_part_t parts[], uint32_t n, const kode_stage_dst_t *d)
{
    kode_stage_why_t   why  = KODE_STAGE_WHY_ARGS;
    kdrv_compose_why_t kwhy = KDRV_COMPOSE_WHY_NONE;
    uint16_t           bad  = (uint16_t)KDRV_COMPOSE_NO_PASS;
    kdrv_compose_pic_t written = s_frame.dst;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_frame(parts, n, d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    written = s_frame.dst;
    if ( KDRV_COMPOSE_TO_BACK == s_frame.to )
    {
        written = s_back;
    }
    TEST_ASSERT_EQUAL_MESSAGE(KODE_OK, kdrv_compose_frame_check(&s_frame, &written, NULL, &bad, &kwhy),
                              "the frame passes the accelerator's check");
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_NONE, kwhy);
}

/** @brief A frame of the app's part alone that must be made, as frame_parts_ok(). */
static void frame_ok(kode_stage_t *s, const kode_stage_dst_t *d)
{
    kode_stage_part_t const app = { s, (uint16_t)KODE_STAGE_APP_PASSES };

    frame_parts_ok(&app, 1U, d);
}

/** @brief A texture of a size and a format in an engine's table, whole, one reference held. */
static uint32_t texture_wh(kode_stages_t *e, uint32_t w, uint32_t h, kstage_fmt_t fmt)
{
    uint32_t       id    = KSTAGE_TEX_NONE;
    uint32_t       bytes = KSTAGE_BGRA_BYTES;

    if ( KSTAGE_FMT_A8 == fmt )
    {
        bytes = KSTAGE_A8_BYTES;
    }

    void *const px = khal_alloc_psram(TEX_ALIGN, (size_t)w * h * bytes);

    TEST_ASSERT_NOT_NULL(px);
    (void)memset(px, (int32_t)KSTAGE_OPAQUE, (size_t)w * h * bytes);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, px, w, h, fmt, &id));
    return id;
}

/** @brief A square texture of a side and a format, as texture_wh(). */
static uint32_t texture_of(kode_stages_t *e, uint32_t side, kstage_fmt_t fmt)
{
    return texture_wh(e, side, side, fmt);
}

/** @brief A label's mask of a size over @p a8, rows @p w bytes apart, every byte @p cover. */
static kstage_mask_t held_mask(uint8_t *a8, uint32_t w, uint32_t h, uint8_t cover)
{
    kstage_mask_t const m = { a8, w, h, w };

    (void)memset(a8, (int32_t)cover, (size_t)w * h);
    return m;
}

/** @brief Whether the blend that reads the scratch picture shows a whole stage block. */
static void blend_covers(const kdrv_compose_pass_t *m, int32_t x, int32_t y, int32_t w, int32_t h)
{
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, m->kind);
    TEST_ASSERT_EQUAL_PTR(s_frame.scratch[0].px, m->src.px);
    TEST_ASSERT_EQUAL_INT16(x, m->x);
    TEST_ASSERT_EQUAL_INT16(y, m->y);
    TEST_ASSERT_EQUAL_UINT16(w, m->from.w);
    TEST_ASSERT_EQUAL_UINT16(h, m->from.h);
    TEST_ASSERT_EQUAL_UINT16(w, m->clip.w);
    TEST_ASSERT_EQUAL_UINT16(h, m->clip.h);
}

/**
 * @brief Whether a node drawn in two parts from pass @p at covers the glass's
 *        rows between them: a copy and a blend each, the blends one under the
 *        other from row 0 to the last, @p w columns from @p x.
 */
static void halves_cover(uint16_t at, int32_t x, int32_t w)
{
    const kdrv_compose_pass_t *const top = &s_frame.pass[at + 1U];
    const kdrv_compose_pass_t *const low = &s_frame.pass[at + 3U];

    TEST_ASSERT_EQUAL_UINT16(at + 4U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[at].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[at + 2U].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, top->kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, low->kind);
    TEST_ASSERT_EQUAL_INT16(x, top->x);
    TEST_ASSERT_EQUAL_INT16(x, low->x);
    TEST_ASSERT_EQUAL_UINT16(w, top->from.w);
    TEST_ASSERT_EQUAL_UINT16(w, low->from.w);
    TEST_ASSERT_EQUAL_INT16(0, top->y);
    TEST_ASSERT_EQUAL_INT32((int32_t)top->from.h, (int32_t)low->y);
    TEST_ASSERT_EQUAL_INT32((int32_t)GLASS_H, (int32_t)low->y + (int32_t)low->from.h);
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

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_texture(s, n, id, 0, 0));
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
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, big, 0.0f, 0.0f));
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
    done(e, s);
}

TEST_CASE("a scaled, mirrored or turned sprite goes through the scratch picture", "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    uint32_t const      n  = sprite(s, texture(e, NULL), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    /* Twice the size about its centre (108, 108): a copy into the scratch picture, then a blend. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 2.0f));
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

    /* Mirrored left for right, then a quarter clockwise: the accelerator's
     * three counter-clockwise, the mirror top for bottom after it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, true, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 90.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(3U, s_frame.pass[1].turns);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_MIRROR_Y, s_frame.pass[1].flags);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sx);

    /* Partly off the stage at a whole scale: the copy writes only the
     * columns shown, the blend reads them all. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, -4.0f, 10.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_INT16(-4, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT16(SIDE - 4U, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_MIRROR_X, s_frame.pass[1].flags);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[2].from.x);
    blend_covers(&s_frame.pass[2], 0, 10, (int32_t)SIDE - 4, (int32_t)SIDE);

    /* Scaled by 1.5, the stage's edge in a scaled pixel: still two passes,
     * and all of the 16 columns shown. 24 wide from x -8. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.5f, 1.5f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(24U, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(8U, s_frame.pass[2].from.x);
    blend_covers(&s_frame.pass[2], 0, 6, 24 - 8, 24);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.0f, 1.0f));

    /* Its own size, no turn, no mirror: one blend. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, false, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 4.0f, 10.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.scratches);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    done(e, s);
}

/**
 * @brief Whether a mask is the upright ellipse of radii 5 across and 20 down,
 *        10 x 40: its middle rows run end to end, its top row is columns 4 and 5.
 */
static void mask_upright(const void *block)
{
    const uint8_t *const m = (const uint8_t *)block;

    TEST_ASSERT_NOT_NULL(m);
    /* The middle rows whole from side to side. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, m[(19U * 10U) + 0U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, m[(20U * 10U) + 9U]);
    /* The top row a part, the most in its middle, its own mirror. */
    TEST_ASSERT_EQUAL_UINT8(0U, m[2U]);
    TEST_ASSERT_TRUE(0U < m[3U]);
    TEST_ASSERT_TRUE((m[3U] < m[4U]) && (KSTAGE_OPAQUE > m[4U]));
    TEST_ASSERT_EQUAL_UINT8(m[4U], m[5U]);
    TEST_ASSERT_EQUAL_UINT8(m[3U], m[6U]);
    TEST_ASSERT_EQUAL_UINT8(0U, m[7U]);
}

TEST_CASE("two scales land each axis by its own: a sprite, a rectangle and a line", "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      n = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_BGRA8888), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    /* Twice across, once down, about (108, 108): 32 x 16 from (92, 100). */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 1.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sy);
    blend_covers(&s_frame.pass[2], 92, 100, 32, (int32_t)SIDE);

    /* A quarter clockwise: the stretch turns with it, 16 x 32 from (100, 92).
     * The accelerator still scales the source's own columns twice. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 90.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(3U, s_frame.pass[1].turns);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sy);
    blend_covers(&s_frame.pass[2], 100, 92, (int32_t)SIDE, 32);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(s, n, false));

    /* A 30 x 40 rectangle twice across and half down about (115, 120): 60 x 20 from (85, 110). */
    uint32_t const r = node(s, KSTAGE_NODE_RECT, 100.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, r, 30.0f, 40.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, r, 2.0f, 0.5f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT16(85U, s_frame.pass[1].clip.x);
    TEST_ASSERT_EQUAL_UINT16(110U, s_frame.pass[1].clip.y);
    TEST_ASSERT_EQUAL_UINT16(60U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(20U, s_frame.pass[1].from.h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(s, r, false));

    /* A 10 x 4 line from (100, 100), twice across and three times down
     * about (105, 102): from (95, 96) to (115, 108), a mask of 21 x 13. */
    uint32_t const ln = node(s, KSTAGE_NODE_LINE, 100.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, ln, 10.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, ln, 2.0f, 3.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_INT16(95, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_INT16(96, s_frame.pass[1].y);
    TEST_ASSERT_EQUAL_UINT16(21U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(13U, s_frame.pass[1].from.h);
    /* Both ends are marked: the corners of the mask. */
    const uint8_t *const line = (const uint8_t *)stage_support_block(s, ln);

    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, line[0]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, line[(12U * 21U) + 20U]);
    TEST_ASSERT_EQUAL_UINT8(0U, line[20U]);
    done(e, s);
}

TEST_CASE("a circle scaled by two scales is an ellipse whose mask is drawn at its landing",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      c = node(s, KSTAGE_NODE_CIRCLE, 50.0f, 60.0f);
    kode_stage_dst_t const d = dst_glass();

    /* Radius 10, twice across and half down: 40 x 10 from (30, 55). */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, c, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, c, 2.0f, 0.5f));
    frame_ok(s, &d);

    const uint8_t *const mask   = (const uint8_t *)stage_support_block(s, c);
    unsigned const       allocs = fake_psram_alloc_count();

    TEST_ASSERT_NOT_NULL(mask);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_INT16(30, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_INT16(55, s_frame.pass[1].y);
    TEST_ASSERT_EQUAL_UINT16(40U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(10U, s_frame.pass[1].from.h);
    /* The middle rows run end to end, a part at each end; the top row's
     * coverage from 8 to 31, whole in its middle where the edge is flat. */
    TEST_ASSERT_TRUE((0U < mask[(4U * 40U) + 0U]) && (KSTAGE_OPAQUE > mask[(4U * 40U) + 0U]));
    TEST_ASSERT_EQUAL_UINT8(mask[(4U * 40U) + 0U], mask[(5U * 40U) + 39U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, mask[(4U * 40U) + 1U]);
    TEST_ASSERT_EQUAL_UINT8(0U, mask[7U]);
    TEST_ASSERT_TRUE(0U < mask[8U]);
    TEST_ASSERT_TRUE(mask[8U] < mask[11U]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, mask[20U]);
    TEST_ASSERT_EQUAL_UINT8(mask[11U], mask[28U]);
    TEST_ASSERT_EQUAL_UINT8(mask[8U], mask[31U]);
    TEST_ASSERT_EQUAL_UINT8(0U, mask[32U]);

    /* The scales the other way round: 10 x 40 from (45, 40), a new mask. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, c, 0.5f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_INT16(45, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_INT16(40, s_frame.pass[1].y);
    TEST_ASSERT_EQUAL_UINT16(10U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(40U, s_frame.pass[1].from.h);
    mask_upright(stage_support_block(s, c));

    /* Back to 2 x 0.5, turned a quarter: the same upright ellipse. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, c, 2.0f, 0.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, c, 90.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_INT16(45, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT16(10U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(40U, s_frame.pass[1].from.h);
    mask_upright(stage_support_block(s, c));
    /* Each mask was drawn again in the block of the same bytes. */
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    done(e, s);
}

TEST_CASE("a free turn of a sprite with two scales: its turned size from both, a new picture for new scales",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      n = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_BGRA8888), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    /* 32 x 16 at 30 degrees: 35.71 x 29.86, so 36 x 30. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 30.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(36U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(30U, s_frame.pass[1].from.h);

    /* At 45 degrees the two ways round land the same 34 x 34; the picture
     * is still drawn again for the other: the bar lies along the other diagonal. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 45.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(34U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(34U, s_frame.pass[1].from.h);

    /* A pixel down the falling diagonal from the centre, and one as far up the rising one. */
    size_t const         fall = ((((size_t)27U * 34U) + 27U) * KSTAGE_BGRA_BYTES) + KSTAGE_BGRA_A;
    size_t const         rise = ((((size_t)6U * 34U) + 27U) * KSTAGE_BGRA_BYTES) + KSTAGE_BGRA_A;
    const uint8_t *const px   = (const uint8_t *)stage_support_block(s, n);

    TEST_ASSERT_NOT_NULL(px);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, px[fall]);
    TEST_ASSERT_EQUAL_UINT8(0U, px[rise]);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(34U, s_frame.pass[1].from.w);

    const uint8_t *const again = (const uint8_t *)stage_support_block(s, n);

    TEST_ASSERT_NOT_NULL(again);
    TEST_ASSERT_EQUAL_UINT8(0U, again[fall]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, again[rise]);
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

    const void *const mask   = stage_support_block(s, c);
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
    TEST_ASSERT_EQUAL_PTR(mask, stage_support_block(s, c));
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
    TEST_ASSERT_NULL(stage_support_block(s, c));
    done(e, s);
}

TEST_CASE("a free turn makes the sprite's own picture, remade for a new angle or scale, freed at no turn",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      n = sprite(s, texture(e, NULL), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 30.0f));
    frame_ok(s, &d);

    const void *const turned = stage_support_block(s, n);
    unsigned const    allocs = fake_psram_alloc_count();

    TEST_ASSERT_NOT_NULL(turned);
    /* 16 x 16 at 30 degrees: 21.86, so 22 x 22, blended as it is. */
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_PTR(turned, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(22U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_INT16(97, s_frame.pass[1].x);

    unsigned const frees = fake_psram_free_count();

    /* A move makes none. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 120.0f, 100.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(turned, stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());

    /* A scale is drawn into it: a new one at the landing's size, the old one freed. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT16(44U, s_frame.pass[1].from.w);

    /* A new angle of the same turned size is drawn again in the same block. */
    const uint8_t *const before = (const uint8_t *)stage_support_block(s, n);
    uint8_t const        corner = before[0U];

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 31.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_PTR(before, stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT8(corner, before[0U]);

    /* A new angle that needs more bytes makes a new one and frees the old. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 45.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs + 2U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 2U, fake_psram_free_count());

    /* No turn: the accelerator scales it itself, and the block goes. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 0.0f));
    frame_ok(s, &d);
    TEST_ASSERT_NULL(stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT(frees + 3U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    done(e, s);
}

TEST_CASE("a label and a see-through rectangle blend masks in their colours; a canvas a copy",
          "[kode_stage]")
{
    static uint16_t     pixels[4U * 3U];
    static uint8_t      blank[SIDE * SIDE];
    static uint8_t      whole[SIDE * SIDE];
    kode_stages_t     *e     = NULL;
    kode_stage_t *const s    = fresh(&e);
    uint32_t const      label = node(s, KSTAGE_NODE_LABEL, 20.0f, 20.0f);
    uint32_t const      box   = node(s, KSTAGE_NODE_RECT, 30.0f, 40.0f);
    uint32_t const      can   = node(s, KSTAGE_NODE_CANVAS, 60.0f, 70.0f);
    kstage_mask_t const m     = held_mask(blank, SIDE, SIDE, 0U);
    kstage_mask_t const m2    = held_mask(whole, SIDE, SIDE, (uint8_t)KSTAGE_OPAQUE);
    kstage_canvas_t     c     = { pixels, 4U, 3U, 4U, KSTAGE_FMT_RGB565, canvas_lock, NULL, NULL };
    kode_stage_dst_t const d  = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, label, &m, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, label, GREY));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, box, 8.0f, 6.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, box, (uint8_t)HALF_OPA));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &c));
    s_locks = 0U;

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    /* The label as it is: its mask in its colour, no block of its own. */
    TEST_ASSERT_EQUAL_PTR(blank, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_HEX32(GREY, s_frame.pass[1].colour);
    TEST_ASSERT_NULL(stage_support_block(s, label));
    /* The rectangle: a whole mask, at half. */
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[2].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[2].src.fmt);
    TEST_ASSERT_EQUAL_UINT16(8U, s_frame.pass[2].from.w);
    TEST_ASSERT_EQUAL_UINT8(HALF_OPA, s_frame.pass[2].opa);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[2].src.px[(6U * 8U) - 1U]);
    /* The canvas: a copy taken under its lock. */
    TEST_ASSERT_EQUAL_UINT(1U, s_locks);
    TEST_ASSERT_EQUAL_PTR(stage_support_block(s, can), s_frame.pass[3].src.px);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_RGB565, s_frame.pass[3].src.fmt);

    /* Scaled, the label is drawn from a mask of its own. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, label, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_NOT_NULL(stage_support_block(s, label));
    TEST_ASSERT_EQUAL_PTR(stage_support_block(s, label), s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(2U * SIDE, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[1].src.fmt);

    /* A new mask: drawn again, in the block it has, which is no smaller. */
    unsigned const       allocs = fake_psram_alloc_count();
    unsigned const       frees  = fake_psram_free_count();
    const uint8_t *const block  = (const uint8_t *)stage_support_block(s, label);

    TEST_ASSERT_EQUAL_UINT8(0U, block[0]);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, label, &m2, 0, 0));
    frame_ok(s, &d);
    /* The masks are the owner's: the stage allocates and frees none. */
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees, fake_psram_free_count());
    TEST_ASSERT_EQUAL_PTR(block, stage_support_block(s, label));
    /* The new mask is whole everywhere: so is its block. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, block[0]);

    /* The canvas's copy is taken again only once it is said to have changed. */
    TEST_ASSERT_EQUAL_UINT(1U, s_locks);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_redraw(s, can));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(2U, s_locks);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, can, 61.0f, 70.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(2U, s_locks);

    /* At its own size again, the label is its mask: its block goes. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, label, 1.0f, 1.0f));
    frame_ok(s, &d);
    TEST_ASSERT_NULL(stage_support_block(s, label));
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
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

    /* A scaled sprite on it takes scratch picture 2. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, kstage_node_at(kode_stage_read(s), 0U), 2.0f, 2.0f));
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
    TEST_ASSERT_EQUAL(KODE_OK, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);

    /* Its screen back on the glass: a frame whatever changed. */
    kode_stage_redraw_all(s);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL(KODE_OK, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    done(e, s);
}

/**
 * @brief A full app stage: the background's colour, a texture as its
 *        background, and every node a sprite scaled, two passes each -
 *        KODE_STAGE_APP_PASSES in all.
 * @return The first sprite.
 */
static uint32_t app_full(kode_stages_t *e, kode_stage_t *s)
{
    uint32_t const id    = texture(e, NULL);
    uint32_t       first = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_tex(s, texture(e, NULL)));
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        if ( 0U != i )
        {
            TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
        }
        uint32_t const n = sprite(s, id, GRID_AT + ((float)(i % GRID_ROW) * GRID_STEP),
                                  GRID_AT + ((float)(i / GRID_ROW) * GRID_STEP));

        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.5f, 1.5f));
        if ( 0U == i )
        {
            first = n;
        }
    }
    return first;
}

TEST_CASE("the app's part past 514 passes is refused with PASSES as before", "[kode_stage]")
{
    kode_stages_t     *e     = NULL;
    kode_stage_t *const s    = fresh(&e);
    uint32_t const      first = app_full(e, s);
    kode_stage_dst_t    d    = dst_glass();
    kode_stage_why_t    why  = KODE_STAGE_WHY_NONE;

    /* Its whole budget, in a frame with room to spare. */
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(KODE_STAGE_APP_PASSES, s_frame.count);

    /* The first sprite drawn in two parts takes four: 516, past its budget. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_texture(s, first, texture_wh(e, 100U, 128U, KSTAGE_FMT_BGRA8888),
                                                      0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, first, 155.0f, 187.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, first, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_PASSES, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.scratches);
    TEST_ASSERT_FALSE(s_frame.flip);

    /* At two passes it is 514, but a frame that leaves the app only 513 is refused. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, first, 1.5f, 1.5f));
    d.spare = (uint16_t)(KDRV_COMPOSE_FRAME_MAX - (KODE_STAGE_APP_PASSES - 1U));
    TEST_ASSERT_EQUAL(KODE_DENIED, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_PASSES, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);

    /* A refused frame keeps the stage changed: the next ask makes it. */
    d.spare = 0U;
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(KODE_STAGE_APP_PASSES, s_frame.count);
    done(e, s);
}

/** @brief Free two stages and their engine. */
static void done_two(kode_stages_t *e, kode_stage_t *s, kode_stage_t *w)
{
    kode_stage_free(w);
    done(e, s);
}

TEST_CASE("two parts: the second's passes follow the first's present and it paints no background",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_t *const w = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_dst_t    d = dst_glass();

    TEST_ASSERT_NOT_NULL(w);
    d.to   = (uint8_t)KDRV_COMPOSE_TO_BACK;
    d.flip = true;
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_size(s, SMALL, SMALL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, GREY));
    (void)sprite(s, texture(e, NULL), 10.0f, 10.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(w, RED));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_tex(w, texture(e, NULL)));
    uint32_t const scaled = sprite(w, texture(e, NULL), 40.0f, 40.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(w, scaled, 2.0f, 2.0f));
    (void)sprite(w, texture(e, NULL), 100.0f, 100.0f);

    kode_stage_part_t const parts[2] = { { s, (uint16_t)KODE_STAGE_APP_PASSES },
                                         { w, (uint16_t)KODE_STAGE_APP_PASSES } };

    frame_parts_ok(parts, 2U, &d);

    /* The app's: its background and sprite into its picture, four fills of
     * room and the present; then the widgets': a copy into the shared
     * scratch picture and its blend, and a blend - no background. */
    TEST_ASSERT_EQUAL_UINT16(2U + 4U + 1U + 3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[6].kind);
    TEST_ASSERT_EQUAL_PTR(s_frame.scratch[0].px, s_frame.pass[6].src.px);
    TEST_ASSERT_EQUAL_UINT8(2U, s_frame.scratches);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[7].kind);
    TEST_ASSERT_EQUAL_UINT8(2U, s_frame.pass[7].into);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[8].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[8].into);
    TEST_ASSERT_EQUAL_PTR(s_frame.scratch[1].px, s_frame.pass[8].src.px);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[9].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[9].into);
    TEST_ASSERT_EQUAL_INT16(100, s_frame.pass[9].x);
    for ( uint32_t i = 7U; i < (uint32_t)s_frame.count; i++ )
    {
        TEST_ASSERT_NOT_EQUAL(KDRV_COMPOSE_PASS_FILL, s_frame.pass[i].kind);
    }
    TEST_ASSERT_FALSE(kode_stage_read(w)->bg_shown);
    TEST_ASSERT_TRUE(s_frame.flip);
    done_two(e, s, w);
}

/** @brief A widget stage of 228 nodes: 196 sprites, one pass each, and 32 hidden. */
static void widgets_dense(kode_stages_t *e, kode_stage_t *w)
{
    uint32_t const id = texture(e, NULL);

    for ( uint32_t i = 0U; i < WIDGET_NODES; i++ )
    {
        if ( 0U != i )
        {
            TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
        }
        uint32_t const n = sprite(w, id, GRID_AT + ((float)(i % GRID_ROW) * GRID_STEP),
                                  GRID_AT + ((float)((i / GRID_ROW) % GRID_ROW) * GRID_STEP));

        if ( KODE_WSTAGE_PASSES_MOST <= i )
        {
            TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(w, n, false));
        }
    }
}

TEST_CASE("a full app stage (514) and a widget stage of 228 nodes asking 196 passes ride one frame",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_t *const w = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_dst_t    d = dst_glass();

    TEST_ASSERT_NOT_NULL(w);
    d.to    = (uint8_t)KDRV_COMPOSE_TO_BACK;
    d.flip  = true;
    d.spare = 1U;
    (void)app_full(e, s);
    widgets_dense(e, w);

    kode_stage_part_t const parts[2] = {
        { s, (uint16_t)KODE_STAGE_APP_PASSES },
        { w, (uint16_t)(KDRV_COMPOSE_FRAME_MAX - KODE_STAGE_APP_PASSES - 1U) } };

    frame_parts_ok(parts, 2U, &d);
    TEST_ASSERT_EQUAL_UINT16(KODE_STAGE_APP_PASSES + KODE_WSTAGE_PASSES_MOST, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[KODE_STAGE_APP_PASSES].into);
    TEST_ASSERT_FALSE(kode_stage_owed(s));
    TEST_ASSERT_FALSE(kode_stage_owed(w));

    /* The widgets' own budget is theirs: one pass short refuses the frame. */
    kode_stage_part_t const tight[2] = { { s, (uint16_t)KODE_STAGE_APP_PASSES },
                                         { w, (uint16_t)(KODE_WSTAGE_PASSES_MOST - 1U) } };
    kode_stage_why_t        why      = KODE_STAGE_WHY_NONE;

    kode_stage_redraw_all(w);
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(tight, 2U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_PASSES, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);
    TEST_ASSERT_TRUE(kode_stage_owed(w));
    done_two(e, s, w);
}

TEST_CASE("nothing changed in any part: SAME, no passes; one part changed: every part drawn", "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_t *const w = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_dst_t    d = dst_glass();
    kode_stage_why_t    why = KODE_STAGE_WHY_NONE;

    TEST_ASSERT_NOT_NULL(w);
    (void)sprite(s, texture(e, NULL), 10.0f, 10.0f);
    uint32_t const n = sprite(w, texture(e, NULL), 50.0f, 50.0f);

    kode_stage_part_t const parts[2] = { { s, (uint16_t)KODE_STAGE_APP_PASSES },
                                         { w, (uint16_t)KODE_STAGE_APP_PASSES } };

    frame_parts_ok(parts, 2U, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_frame(parts, 2U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);

    /* The widgets' sprite moves: the app's stage is drawn whole under it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(w, n, 60.0f, 50.0f));
    frame_parts_ok(parts, 2U, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[0].kind);
    TEST_ASSERT_EQUAL_INT16(10, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_INT16(60, s_frame.pass[2].x);

    /* The app's stage asks for a frame: the widgets' are drawn too. */
    kode_stage_redraw_all(s);
    frame_parts_ok(parts, 2U, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    done_two(e, s, w);
}

TEST_CASE("a later part not of the glass's size is refused with SIDE; bad parts with ARGS", "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_t *const w = kode_stage_make(e, SMALL, SMALL);
    kode_stage_dst_t    d = dst_glass();
    kode_stage_why_t    why = KODE_STAGE_WHY_NONE;

    TEST_ASSERT_NOT_NULL(w);
    (void)sprite(s, texture(e, NULL), 10.0f, 10.0f);

    kode_stage_part_t parts[4] = { { s, (uint16_t)KODE_STAGE_APP_PASSES },
                                   { w, (uint16_t)KODE_STAGE_APP_PASSES },
                                   { w, (uint16_t)KODE_STAGE_APP_PASSES },
                                   { w, (uint16_t)KODE_STAGE_APP_PASSES } };

    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(parts, 2U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SIDE, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);
    TEST_ASSERT_TRUE(kode_stage_owed(s));

    /* No part, more than three, a part with no stage, a part of another engine. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(parts, 0U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(parts, KODE_STAGE_FRAME_PARTS + 1U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(NULL, 1U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    parts[1].stage = NULL;
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(parts, 2U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);

    kode_stages_t *const other_e = kode_stages_create();

    TEST_ASSERT_NOT_NULL(other_e);
    kode_stage_t *const other = kode_stage_make(other_e, GLASS_W, GLASS_H);

    TEST_ASSERT_NOT_NULL(other);
    parts[1].stage = other;
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_frame(parts, 2U, &d, &s_frame, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    kode_stage_free(other);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(other_e));
    done_two(e, s, w);
}

TEST_CASE("a scale past the accelerator's, or a stage it cannot read, is refused", "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    uint32_t const      n  = sprite(s, texture(e, NULL), 0.0f, 0.0f);
    kode_stage_dst_t const d = dst_glass();
    kode_stage_why_t       why = KODE_STAGE_WHY_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SCALE, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_size(s, KDRV_COMPOSE_SIDE_MAX + 1U, SMALL));
    TEST_ASSERT_EQUAL(KODE_DENIED, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SIDE, why);

    TEST_ASSERT_EQUAL(KODE_DENIED, frame_one(s, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    done(e, s);
}

/** @brief The coverage of a SIDE square label. */
static uint8_t s_side[SIDE * SIDE];

TEST_CASE("a node larger than the accelerator reads is drawn from its part on the stage",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      c = node(s, KSTAGE_NODE_CIRCLE, (float)GLASS_W / 2.0f, (float)GLASS_H / 2.0f);
    kode_stage_dst_t const d = dst_glass();

    /* A radius of 300: a 600 x 600 landing, the glass's part of it a mask. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, c, 300.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_INT16(0, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, s_frame.pass[1].from.h);

    const uint8_t *const mask = (const uint8_t *)stage_support_block(s, c);

    TEST_ASSERT_NOT_NULL(mask);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, mask[((GLASS_H / 2U) * GLASS_W) + (GLASS_W / 2U)]);
    TEST_ASSERT_EQUAL_UINT8(0U, mask[0]);

    /* A line far longer than the glass, mostly off it. */
    uint32_t const l = node(s, KSTAGE_NODE_LINE, -300.0f, 10.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, l, 1000.0f, 10.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_INT16(0, s_frame.pass[2].x);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[2].from.w);

    /* A label scaled past the glass, about the glass's centre. */
    uint32_t const t = node(s, KSTAGE_NODE_LABEL, ((float)GLASS_W / 2.0f) - ((float)SIDE / 2.0f),
                            ((float)GLASS_H / 2.0f) - ((float)SIDE / 2.0f));
    kstage_mask_t const tm = held_mask(s_side, SIDE, SIDE, (uint8_t)KSTAGE_OPAQUE);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, t, &tm, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, t, 40.0f, 40.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[3].src.fmt);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[3].from.w);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, s_frame.pass[3].from.h);

    /* A sprite of 400 turned 45 degrees: a turned box of 566, its glass part drawn. */
    uint32_t const big = sprite(s, texture_of(e, 400U, KSTAGE_FMT_BGRA8888), 5.0f, 51.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, big, 45.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(5U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_BGRA8888, s_frame.pass[4].src.fmt);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[4].from.w);
    TEST_ASSERT_EQUAL_PTR(stage_support_block(s, big), s_frame.pass[4].src.px);

    /* A move that keeps a cut node cut draws its part again, in the same block. */
    unsigned const allocs = fake_psram_alloc_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, c, 10.0f, (float)GLASS_H / 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_PTR(mask, stage_support_block(s, c));
    /* Its centre now 10 columns in: its part on the glass is 310 wide. */
    TEST_ASSERT_EQUAL_UINT16(310U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, mask[((GLASS_H / 2U) * 310U) + 309U]);
    TEST_ASSERT_EQUAL_UINT8(0U, mask[300U]);
    done(e, s);
}

TEST_CASE("a line's mask lives with its run; removing a parent frees its children's blocks",
          "[kode_stage]")
{
    kode_stages_t     *e     = NULL;
    kode_stage_t *const s    = fresh(&e);
    uint32_t const      group = node(s, KSTAGE_NODE_GROUP, 10.0f, 10.0f);
    uint32_t            l     = KSTAGE_NODE_NONE;
    uint32_t            c     = KSTAGE_NODE_NONE;
    kode_stage_dst_t const d  = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(s, KSTAGE_NODE_LINE, group, &l));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, l, 20.0f, 5.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(s, KSTAGE_NODE_CIRCLE, group, &c));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, c, 50.0f, 50.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, c, 5.0f));
    frame_ok(s, &d);

    const uint8_t *const mask   = (const uint8_t *)stage_support_block(s, l);
    unsigned const       allocs = fake_psram_alloc_count();
    unsigned const       frees  = fake_psram_free_count();

    TEST_ASSERT_NOT_NULL(mask);
    TEST_ASSERT_NOT_NULL(stage_support_block(s, c));
    TEST_ASSERT_EQUAL_UINT16(21U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(6U, s_frame.pass[1].from.h);
    /* Both ends marked. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, mask[0]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, mask[(5U * 21U) + 20U]);

    /* A colour and a move of its parent make none. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, l, RED));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, group, 30.0f, 10.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());

    /* A new run makes one, the old one freed. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, l, 20.0f, 8.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT16(9U, s_frame.pass[1].from.h);

    /* The parent goes, and both children's blocks with it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_remove(s, group));
    TEST_ASSERT_NULL(stage_support_block(s, l));
    TEST_ASSERT_NULL(stage_support_block(s, c));
    TEST_ASSERT_EQUAL_UINT(frees + 3U, fake_psram_free_count());
    done(e, s);
}

TEST_CASE("an engine is deleted only with no stage and no texture left; the limits a call can check",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      id = texture(e, NULL);

    kode_stage_free(s);
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stages_delete(e));
    kstage_tex_unref(kode_stages_tex(e), id);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));

    TEST_ASSERT_TRUE(kode_stage_scale_ok(16.0f, 16.0f));
    TEST_ASSERT_TRUE(kode_stage_scale_ok(0.0f, 0.0f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(16.5f, 16.5f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(-1.0f, -1.0f));
    /* Each axis by itself: 0 on one is taken, past the most or below 0 on one is not. */
    TEST_ASSERT_TRUE(kode_stage_scale_ok(16.0f, 0.0f));
    TEST_ASSERT_TRUE(kode_stage_scale_ok(0.0f, 0.5f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(16.5f, 1.0f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(1.0f, 16.5f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(1.0f, -1.0f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(-0.5f, 1.0f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(NAN, 1.0f));
    TEST_ASSERT_FALSE(kode_stage_scale_ok(1.0f, INFINITY));
    TEST_ASSERT_TRUE(kode_stage_tex_ok(KDRV_COMPOSE_SIDE_MAX, 1U));
    TEST_ASSERT_FALSE(kode_stage_tex_ok(KDRV_COMPOSE_SIDE_MAX + 1U, 1U));
    TEST_ASSERT_FALSE(kode_stage_tex_ok(0U, 1U));
    TEST_ASSERT_EQUAL_UINT(2055U, KODE_STAGE_PASSES_MOST);
}

TEST_CASE("two see-through rectangles share one mask that stays put for the whole frame",
          "[kode_stage]")
{
    kode_stages_t     *e     = NULL;
    kode_stage_t *const s    = fresh(&e);
    uint32_t const      small = node(s, KSTAGE_NODE_RECT, 10.0f, 10.0f);
    uint32_t const      large = node(s, KSTAGE_NODE_RECT, 20.0f, 20.0f);
    kode_stage_dst_t const d  = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, small, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, large, 200.0f, 300.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, small, (uint8_t)HALF_OPA));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, large, (uint8_t)HALF_OPA));

    unsigned const frees = fake_psram_free_count();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    /* Both read one mask, held once: nothing was freed under the first. */
    TEST_ASSERT_EQUAL_PTR(s_frame.pass[1].src.px, s_frame.pass[2].src.px);
    TEST_ASSERT_EQUAL_UINT(frees, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[2].src.px[(300U * 200U) - 1U]);
    done(e, s);
}

#define LINE_W 600U /**< A line of text wider than the accelerator reads. */
#define LINE_H 20U  /**< Its height. */

/** @brief The coverage of that line. */
static uint8_t s_line[LINE_W * LINE_H];

TEST_CASE("a texture wider than the accelerator reads is drawn from its part on the stage",
          "[kode_stage]")
{
    kode_stages_t     *e     = NULL;
    kode_stage_t *const s    = fresh(&e);
    uint32_t const      label = node(s, KSTAGE_NODE_LABEL, -50.0f, 30.0f);
    kstage_mask_t const line  = held_mask(s_line, LINE_W, LINE_H, (uint8_t)KSTAGE_OPAQUE);
    kode_stage_dst_t const d  = dst_glass();

    /* A 600-pixel line of text at its own size. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, label, &line, 0, 0));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_NOT_NULL(stage_support_block(s, label));
    TEST_ASSERT_EQUAL_PTR(stage_support_block(s, label), s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_INT16(0, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(LINE_H, s_frame.pass[1].from.h);

    /* A background larger than the stage, likewise. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_tex(s, texture_wh(e, 600U, 600U, KSTAGE_FMT_BGRA8888)));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_BGRA8888, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, s_frame.pass[1].from.h);

    /* Kept across frames: the next one draws it from the same block. */
    const void *const bg     = s_frame.pass[1].src.px;
    unsigned const    allocs = fake_psram_alloc_count();

    kode_stage_redraw_all(s);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(bg, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    done(e, s);
}

TEST_CASE("a scaled node cut by the stage's edge shows all of its part, in two passes",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      n = sprite(s, texture(e, NULL), -4.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    /* Twice the size about its centre (4, 108): 32 wide from x -12, cut
     * between two scaled pixels. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    blend_covers(&s_frame.pass[2], 0, 92, 32 - 12, 32);

    /* A 200 x 50 texture four times its size: 800 wide, past what the
     * accelerator writes, so the view is widened to whole scaled pixels.
     * The stage's edge falls inside one: all 410 columns still show. */
    uint32_t const wide = sprite(s, texture_wh(e, 200U, 50U, KSTAGE_FMT_BGRA8888), -1.0f, 200.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(s, n, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, wide, 4.0f, 4.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_TRUE(s_frame.scratch[0].w <= KDRV_COMPOSE_SIDE_MAX);
    TEST_ASSERT_TRUE(s_frame.scratch[0].w < 800U);
    blend_covers(&s_frame.pass[2], 0, 125, (int32_t)GLASS_W, 200);

    /* Three times a 200-square, 600 tall about the glass's middle: widened
     * to whole scaled pixels its height passes what the accelerator writes,
     * so it is drawn in two parts that cover the glass between them. */
    uint32_t const tall = sprite(s, texture_of(e, 200U, KSTAGE_FMT_BGRA8888), 100.0f,
                                 ((float)GLASS_H / 2.0f) - 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(s, wide, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, tall, 3.0f, 3.0f));
    frame_ok(s, &d);
    halves_cover(1U, 0, (int32_t)GLASS_W);
    done(e, s);
}

TEST_CASE("a node four times across and once down, cut by the stage's edge in a scaled pixel, shows all of its part",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    /* 16 x 16 at (-5, 100), four times across about (3, 108): 64 x 16 from
     * x -29, the edge a quarter into a scaled pixel; the rows are whole. */
    uint32_t const n = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_BGRA8888), -5.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 4.0f, 1.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT16(4U * KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sy);
    TEST_ASSERT_EQUAL_UINT16(SIDE, s_frame.pass[1].clip.h);
    blend_covers(&s_frame.pass[2], 0, 100, 64 - 29, (int32_t)SIDE);

    /* The same, once across and four times down, cut by the glass's foot:
     * 16 x 64 from (100, 460), 42 rows shown. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 100.0f, 484.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.0f, 4.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(4U * KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sy);
    blend_covers(&s_frame.pass[2], 100, 460, (int32_t)SIDE, (int32_t)GLASS_H - 460);
    done(e, s);
}

TEST_CASE("a node scaled past the glass's height is drawn in two parts that cover it",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    /* A 100 x 128 picture four times its size about the glass's centre
     * (205, 251): 400 x 512 from (5, -5), a background a little taller than
     * the glass. */
    uint32_t const n = sprite(s, texture_wh(e, 100U, 128U, KSTAGE_FMT_BGRA8888), 155.0f, 187.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 4.0f, 4.0f));
    frame_ok(s, &d);
    halves_cover(1U, 5, 400);
    done(e, s);
}

TEST_CASE("a scaled sprite mostly off the stage copies only the part it shows", "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    /* 120 x 16 four times its size: 480 x 64 from (-470, 76), 10 columns on
     * the glass. The copy writes the three scaled pixels they fall in. */
    uint32_t const n = sprite(s, texture_wh(e, 120U, 16U, KSTAGE_FMT_BGRA8888), -290.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 4.0f, 4.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_INT16(-468, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT16(12U, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_UINT16(64U, s_frame.pass[1].clip.h);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.pass[2].from.x);
    blend_covers(&s_frame.pass[2], 0, 76, 10, 64);
    done(e, s);
}

TEST_CASE("a plain texture taller than the accelerator reads blends its own rows", "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t           id = KSTAGE_TEX_NONE;
    size_t const     size = (size_t)100U * 600U * KSTAGE_BGRA_BYTES;
    uint8_t *const     px = (uint8_t *)khal_alloc_psram(TEX_ALIGN, size);

    TEST_ASSERT_NOT_NULL(px);
    (void)memset(px, (int32_t)KSTAGE_OPAQUE, size);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, px, 100U, 600U,
                                              KSTAGE_FMT_BGRA8888, &id));

    /* 100 x 600 from (20, -50): rows 50 to 551 on the glass, read in place. */
    uint32_t const n = sprite(s, id, 20.0f, -50.0f);

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_NULL(stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_PTR(&px[(size_t)50U * 100U * KSTAGE_BGRA_BYTES], s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(100U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, s_frame.pass[1].from.h);
    TEST_ASSERT_EQUAL_INT16(20, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_INT16(0, s_frame.pass[1].y);

    /* Scrolled a row: still no block, nothing allocated. */
    unsigned const allocs = fake_psram_alloc_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 20.0f, -51.0f));
    frame_ok(s, &d);
    TEST_ASSERT_NULL(stage_support_block(s, n));
    TEST_ASSERT_EQUAL_PTR(&px[(size_t)51U * 100U * KSTAGE_BGRA_BYTES], s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    done(e, s);
}

TEST_CASE("a plain texture wider than the accelerator reads copies its rows into its block",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t           id = KSTAGE_TEX_NONE;
    uint32_t const   cols = 600U;
    uint32_t const   rows = 20U;
    uint32_t *const    px = (uint32_t *)khal_alloc_psram(TEX_ALIGN, (size_t)cols * rows * KSTAGE_BGRA_BYTES);

    /* Every pixel says its own column, so the block shows which ones it copied. */
    TEST_ASSERT_NOT_NULL(px);
    for ( uint32_t y = 0U; y < rows; y++ )
    {
        for ( uint32_t x = 0U; x < cols; x++ )
        {
            px[(y * cols) + x] = x;
        }
    }
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, px, cols, rows,
                                              KSTAGE_FMT_BGRA8888, &id));

    uint32_t const n = sprite(s, id, -50.0f, 30.0f);

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);

    const uint32_t *const block = (const uint32_t *)stage_support_block(s, n);

    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT32(50U, block[0]);
    TEST_ASSERT_EQUAL_UINT32(50U + GLASS_W - 1U, block[GLASS_W - 1U]);
    TEST_ASSERT_EQUAL_UINT32(50U, block[(rows - 1U) * GLASS_W]);

    /* Scrolled a column: the same block, nothing allocated, the next columns. */
    unsigned const allocs = fake_psram_alloc_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, -51.0f, 30.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(block, stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT32(51U, block[0]);
    TEST_ASSERT_EQUAL_UINT32(51U + GLASS_W - 1U, block[GLASS_W - 1U]);
    done(e, s);
}

TEST_CASE("a circle's mask is centred on its box's own centre", "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    uint32_t const      c = node(s, KSTAGE_NODE_CIRCLE, 10.5f, 10.5f);
    kode_stage_dst_t const d = dst_glass();

    /* Radius 1.5 about the centre of pixel (10, 10): pixels 9 to 11 each way,
     * the middle one whole, its four sides alike, its corners less. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, c, 1.5f));
    frame_ok(s, &d);

    const uint8_t *const mask = (const uint8_t *)stage_support_block(s, c);

    TEST_ASSERT_NOT_NULL(mask);
    TEST_ASSERT_EQUAL_INT16(9, s_frame.pass[1].x);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, mask[(1U * 4U) + 1U]);
    TEST_ASSERT_TRUE((0U < mask[(1U * 4U) + 0U]) && (KSTAGE_OPAQUE > mask[(1U * 4U) + 0U]));
    TEST_ASSERT_EQUAL_UINT8(mask[(1U * 4U) + 0U], mask[(1U * 4U) + 2U]);
    TEST_ASSERT_EQUAL_UINT8(mask[(1U * 4U) + 0U], mask[(0U * 4U) + 1U]);
    TEST_ASSERT_EQUAL_UINT8(mask[(1U * 4U) + 0U], mask[(2U * 4U) + 1U]);
    TEST_ASSERT_TRUE((0U < mask[(0U * 4U) + 0U]) && (mask[(0U * 4U) + 0U] < mask[(1U * 4U) + 0U]));
    TEST_ASSERT_EQUAL_UINT8(mask[(0U * 4U) + 0U], mask[(2U * 4U) + 2U]);
    TEST_ASSERT_EQUAL_UINT8(0U, mask[(1U * 4U) + 3U]);
    TEST_ASSERT_EQUAL_UINT8(0U, mask[(3U * 4U) + 1U]);
    done(e, s);
}

/* ---- The shared mask table, masked labels, glyphs, BGRA canvases ---- */

#define RR_W      40.0f /**< A rounded rectangle's width. */
#define RR_H      20.0f /**< Its height. */
#define RR_R      6.0f  /**< Its radius. */
#define RR_R2     4.0f  /**< Another radius. */
#define ROW_W0    8U    /**< The first of the full table's rectangles' widths; each next one a pixel wider. */
#define ROW_H     8U    /**< Their height. */
#define ROW_R     2U    /**< Their radius. */
#define ROW_STEP  8U    /**< Rows between their tops. */
#define ROW_WRAP  60U   /**< Rectangles down the glass before the next starts at its top. */
#define ROW_NEW   100U  /**< A new shape's width: with ROW_H2, a size none of the full table's has, of fewer bytes than its widest. */
#define ROW_H2    11U   /**< A new shape's height: no stage of the full table has it. */
#define ROW_WIDE  300U  /**< A width none of them has, wider than every one. */
#define REF_MAX   160000U /**< Bytes of a reference mask: a 400 x 400 one. */
#define BIG_SIDE  400U  /**< A large mask's side: 400 x 400 is 160,000 bytes. */
#define BIG_COUNT 8U    /**< Large masks one frame names: past KODE_STAGE_MASK_BYTES_MAX together. */
#define ANIM_H0   100U  /**< The height a growing rectangle starts at. */
#define LOG_WANT_MAX 32U /**< Bytes of a log fragment a case looks for. */
#define WIDE_W    600U  /**< A landing wider than the accelerator reads. */
#define WIDE_OFF  100U  /**< Pixels of it left of the stage. */
#define TALL_H    5000U /**< A landing taller than a mask is made. */
#define TALL_SHOWN 300U /**< Its rows on the stage, its last ones. */
#define BIG_REF_W 600U  /**< A reference mask's width at most. */
#define BIG_REF_H 600U  /**< Its height at most. */
#define GLYPH_W   5U    /**< A glyph image's width. */
#define GLYPH_H   3U    /**< Its height. */
#define GLYPH_ROW 7U    /**< Bytes from a row of it to the next, in flash. */
#define MASK_W    6U    /**< A label's held mask's width. */
#define MASK_H    4U    /**< Its height. */
#define MASK_ROW  8U    /**< Bytes from a row of it to the next. */
#define CAN_W     4U    /**< A canvas's width. */
#define CAN_H     3U    /**< Its height. */
#define CAN_ROW   5U    /**< Pixels from a row of it to the next. */
#define MASK_MID  ((MASK_H * 2U * MASK_W) + MASK_W) /**< A pixel in the middle of that mask scaled by two. */

/** @brief A glyph image in flash, GLYPH_H rows of GLYPH_ROW bytes. */
static const uint8_t s_glyph[GLYPH_H * GLYPH_ROW] = {
    1U, 2U, 3U, 4U, 5U, 0xEEU, 0xEEU,
    6U, 7U, 8U, 9U, 10U, 0xEEU, 0xEEU,
    11U, 12U, 13U, 14U, 15U, 0xEEU, 0xEEU,
};

/** @brief Addresses enough to key every glyph the table holds, and one more. */
static uint8_t s_glyph_keys[KODE_STAGE_GLYPHS_MAX + 1U];

/** @brief A reference mask a case compares against. */
static uint8_t s_ref[REF_MAX];

/** @brief Whether a mask is the rounded rectangle of a size and a radius. */
static bool rrect_is(const uint8_t *px, uint32_t w, uint32_t h, uint32_t r)
{
    TEST_ASSERT_TRUE(w * h <= REF_MAX);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_ref, w, h, r));
    return 0 == memcmp(px, s_ref, (size_t)w * h);
}

/** @brief A rectangle of a size and a radius at (x, y), in red. */
static uint32_t rrect(kode_stage_t *s, float x, float y, float w, float h, float r)
{
    uint32_t const n = node(s, KSTAGE_NODE_RECT, x, y);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, n, w, h));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, n, r));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, n, RED));
    return n;
}

/** @brief Fill the glyph part of an engine's table, every glyph its own key. */
static void glyphs_fill(kode_stages_t *e)
{
    kstage_mask_t m;

    for ( uint32_t i = 0U; i < KODE_STAGE_GLYPHS_MAX; i++ )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, &s_glyph_keys[i], s_glyph, GLYPH_W, GLYPH_H,
                                                    GLYPH_ROW, &m));
    }
}

/** @brief KSTAGE_NODES_MAX rounded rectangles of height ROW_H + @p k, each of its own width; rectangle i in node_of[i]. */
static void rows_add(kode_stage_t *s, uint32_t k, uint32_t node_of[KSTAGE_NODES_MAX])
{
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        node_of[i] = rrect(s, 0.0f, (float)((i % ROW_WRAP) * ROW_STEP), (float)(ROW_W0 + i),
                           (float)(ROW_H + k), (float)ROW_R);
    }
}

/**
 * @brief Fill an engine's table: @p glyphs glyphs, then one frame of
 *        KODE_STAGE_FRAME_PARTS parts, each KSTAGE_NODES_MAX rounded
 *        rectangles of a size of its own - @p s's of height ROW_H, rectangle
 *        i in node_of[i]; the two widget stages' of heights ROW_H + 1 and
 *        ROW_H + 2, freed after it, their masks left in the table.
 */
static void table_full(kode_stages_t *e, kode_stage_t *s, uint32_t node_of[KSTAGE_NODES_MAX], uint32_t glyphs)
{
    static uint32_t        other[KSTAGE_NODES_MAX];
    kode_stage_t          *w[KODE_STAGE_FRAME_PARTS];
    kode_stage_part_t      parts[KODE_STAGE_FRAME_PARTS];
    kode_stage_dst_t const d = dst_glass();
    kstage_mask_t          m;

    for ( uint32_t i = 0U; i < glyphs; i++ )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, &s_glyph_keys[i], s_glyph, GLYPH_W, GLYPH_H,
                                                    GLYPH_ROW, &m));
    }
    rows_add(s, 0U, node_of);
    parts[0].stage  = s;
    parts[0].budget = (uint16_t)KODE_STAGE_APP_PASSES;
    for ( uint32_t k = 1U; k < KODE_STAGE_FRAME_PARTS; k++ )
    {
        w[k] = kode_stage_make(e, GLASS_W, GLASS_H);
        TEST_ASSERT_NOT_NULL(w[k]);
        rows_add(w[k], k, other);
        parts[k].stage  = w[k];
        parts[k].budget = (uint16_t)KODE_STAGE_APP_PASSES;
    }
    frame_parts_ok(parts, KODE_STAGE_FRAME_PARTS, &d);
    TEST_ASSERT_EQUAL_UINT16(KODE_STAGE_RRECTS_MAX + 1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT(KODE_STAGE_RRECTS_MAX, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    TEST_ASSERT_EQUAL_UINT(KODE_STAGE_SHAPES_MAX - KODE_STAGE_RRECTS_MAX - glyphs,
                           stage_support_shapes(e, KODE_STAGE_SHAPE_FREE));
    for ( uint32_t k = 1U; k < KODE_STAGE_FRAME_PARTS; k++ )
    {
        kode_stage_free(w[k]);
    }
}

TEST_CASE("a rounded rectangle is one blend of a shared mask", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    uint32_t const         n = rrect(s, 10.0f, 10.0f, RR_W, RR_H, RR_R);
    kode_stage_dst_t const d = dst_glass();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_HEX32(RED, s_frame.pass[1].colour);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[1].opa);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)RR_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)RR_H, s_frame.pass[1].from.h);
    TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1].src.px, (uint32_t)RR_W, (uint32_t)RR_H, (uint32_t)RR_R));
    /* Its corner is out, its middle in; the mask is the engine's, not the node's. */
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.pass[1].src.px[0]);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[1].src.px[(10U * (uint32_t)RR_W) + 20U]);
    TEST_ASSERT_NULL(stage_support_block(s, n));
    done(e, s);
}

TEST_CASE("two of the same size and radius share one mask, a third of another radius makes a second",
          "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    (void)rrect(s, 10.0f, 10.0f, RR_W, RR_H, RR_R);
    (void)rrect(s, 10.0f, 100.0f, RR_W, RR_H, RR_R);
    (void)rrect(s, 10.0f, 200.0f, RR_W, RR_H, RR_R2);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    TEST_ASSERT_EQUAL_PTR(s_frame.pass[1].src.px, s_frame.pass[2].src.px);
    TEST_ASSERT_NOT_EQUAL(s_frame.pass[1].src.px, s_frame.pass[3].src.px);
    TEST_ASSERT_TRUE(rrect_is(s_frame.pass[3].src.px, (uint32_t)RR_W, (uint32_t)RR_H, (uint32_t)RR_R2));
    TEST_ASSERT_EQUAL_UINT(2U, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));

    /* A frame that names them again writes nothing. */
    unsigned const allocs = fake_psram_alloc_count();

    kode_stage_redraw_all(s);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    done(e, s);
}

TEST_CASE("radius 0 is the table's whole mask, made once", "[kode_stage]")
{
    kode_stages_t         *e      = NULL;
    kode_stage_t *const    s      = fresh(&e);
    uint32_t const         small  = rrect(s, 10.0f, 10.0f, 4.0f, 4.0f, 0.0f);
    uint32_t const         large  = rrect(s, 20.0f, 20.0f, 200.0f, 300.0f, 0.0f);
    uint32_t const         opaque = rrect(s, 30.0f, 30.0f, 8.0f, 8.0f, 0.0f);
    kode_stage_dst_t const d      = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, small, (uint8_t)HALF_OPA));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, large, (uint8_t)HALF_OPA));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    TEST_ASSERT_EQUAL_PTR(s_frame.pass[1].src.px, s_frame.pass[2].src.px);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[2].src.px[(300U * 200U) - 1U]);
    /* An opaque one is a fill, as at radius 0 always. */
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, s_frame.pass[3].kind);
    TEST_ASSERT_EQUAL_UINT(1U, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));

    unsigned const allocs = fake_psram_alloc_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, large, 100.0f, 50.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, opaque, (uint8_t)HALF_OPA));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_PTR(s_frame.pass[1].src.px, s_frame.pass[3].src.px);
    TEST_ASSERT_EQUAL_UINT(1U, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    done(e, s);
}

TEST_CASE("a see-through rectangle on a smaller app stage and on the widgets' share one whole mask",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_t *const w = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_dst_t    d = dst_glass();

    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_size(s, SMALL, SMALL));
    uint32_t const a = rrect(s, 0.0f, 0.0f, (float)SMALL, (float)SMALL, 0.0f);
    uint32_t const b = rrect(w, 0.0f, 0.0f, (float)GLASS_W, (float)GLASS_H, 0.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, a, (uint8_t)HALF_OPA));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(w, b, (uint8_t)HALF_OPA));

    kode_stage_part_t const parts[2] = { { s, (uint16_t)KODE_STAGE_APP_PASSES },
                                         { w, (uint16_t)KODE_STAGE_APP_PASSES } };

    /* The app's part names it first, at the glass's size: the widgets' whole
     * rectangle reads the same mask, and every byte of it is in. */
    frame_parts_ok(parts, 2U, &d);
    TEST_ASSERT_EQUAL_UINT(1U, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    TEST_ASSERT_EQUAL_PTR(s_frame.pass[1].src.px, s_frame.pass[s_frame.count - 1U].src.px);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[s_frame.count - 1U].from.w);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[1].src.px[(GLASS_W * GLASS_H) - 1U]);
    done_two(e, s, w);
}

TEST_CASE("three parts, each with its full count of distinct rounded rectangles, draw", "[kode_stage]")
{
    static uint32_t     node_of[KSTAGE_NODES_MAX];
    kode_stages_t      *e = NULL;
    kode_stage_t *const s = fresh(&e);

    /* Every glyph held too: the table has an entry for every node of every part. */
    table_full(e, s, node_of, KODE_STAGE_GLYPHS_MAX);
    TEST_ASSERT_EQUAL_UINT(0U, stage_support_shapes(e, KODE_STAGE_SHAPE_FREE));
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1U + i].src.px, ROW_W0 + i, ROW_H, ROW_R));
        TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1U + KSTAGE_NODES_MAX + i].src.px, ROW_W0 + i, ROW_H + 1U, ROW_R));
    }
    done(e, s);
}

TEST_CASE("an entry a pass of this frame names is never written over", "[kode_stage]")
{
    static uint32_t        node_of[KSTAGE_NODES_MAX];
    kode_stages_t         *e    = NULL;
    kode_stage_t *const    s    = fresh(&e);
    kode_stage_dst_t const d    = dst_glass();
    uint32_t const         last = KSTAGE_NODES_MAX - 1U;

    table_full(e, s, node_of, KODE_STAGE_GLYPHS_MAX);
    /* The last two take new shapes: each takes an entry the frame has not named. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, node_of[last - 1U], (float)ROW_NEW, (float)ROW_H2));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, node_of[last], (float)ROW_NEW + 1.0f, (float)ROW_H2));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(KSTAGE_NODES_MAX + 1U, s_frame.count);
    for ( uint32_t i = 0U; i < (last - 1U); i++ )
    {
        TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1U + i].src.px, ROW_W0 + i, ROW_H, ROW_R));
    }
    TEST_ASSERT_NOT_EQUAL(s_frame.pass[last].src.px, s_frame.pass[last + 1U].src.px);
    TEST_ASSERT_TRUE(rrect_is(s_frame.pass[last].src.px, ROW_NEW, ROW_H2, ROW_R));
    TEST_ASSERT_TRUE(rrect_is(s_frame.pass[last + 1U].src.px, ROW_NEW + 1U, ROW_H2, ROW_R));
    TEST_ASSERT_EQUAL_UINT(KODE_STAGE_RRECTS_MAX, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    done(e, s);
}

TEST_CASE("the entry named longest ago is written in its own allocation when it fits", "[kode_stage]")
{
    static uint32_t        node_of[KSTAGE_NODES_MAX];
    kode_stages_t         *e    = NULL;
    kode_stage_t *const    s    = fresh(&e);
    kode_stage_dst_t const d    = dst_glass();
    uint32_t const         last = KSTAGE_NODES_MAX - 1U;

    table_full(e, s, node_of, KODE_STAGE_GLYPHS_MAX);

    const uint8_t *const old    = s_frame.pass[KSTAGE_NODES_MAX].src.px;
    unsigned const       allocs = fake_psram_alloc_count();
    unsigned const       frees  = fake_psram_free_count();

    /* Narrower: written over the last one's own entry, in its allocation. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, node_of[last], (float)ROW_NEW, (float)ROW_H2));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(old, s_frame.pass[KSTAGE_NODES_MAX].src.px);
    TEST_ASSERT_TRUE(rrect_is(old, ROW_NEW, ROW_H2, ROW_R));
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees, fake_psram_free_count());

    /* Wider than any: freed and allocated. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, node_of[last], (float)ROW_WIDE, (float)ROW_H));
    frame_ok(s, &d);
    TEST_ASSERT_TRUE(rrect_is(s_frame.pass[KSTAGE_NODES_MAX].src.px, ROW_WIDE, ROW_H, ROW_R));
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
    done(e, s);
}

/** @brief The rounded masks' bytes, summed from the table. */
static uint32_t rrect_bytes(const kode_stages_t *e)
{
    uint32_t sum = 0U;

    for ( uint32_t i = 0U; i < KODE_STAGE_SHAPES_MAX; i++ )
    {
        if ( KODE_STAGE_SHAPE_RRECT == e->shape[i].kind )
        {
            sum += e->shape[i].bytes;
        }
    }
    return sum;
}

TEST_CASE("a rounded rectangle growing over many frames keeps the masks under the cap and is never refused",
          "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    uint32_t const         n = rrect(s, 5.0f, 5.0f, (float)BIG_SIDE, (float)ANIM_H0, RR_R);
    kode_stage_dst_t const d = dst_glass();

    for ( uint32_t h = ANIM_H0; h < BIG_SIDE; h++ )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, n, (float)BIG_SIDE, (float)h));
        frame_ok(s, &d);
        TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1].src.px, BIG_SIDE, h, (uint32_t)RR_R));
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(KODE_STAGE_MASK_BYTES_MAX, e->mask_bytes);
        TEST_ASSERT_EQUAL_UINT32(rrect_bytes(e), e->mask_bytes);
    }
    /* Past the cap many times over in all, freed as it went. */
    TEST_ASSERT_GREATER_THAN_UINT(KODE_STAGE_MASK_BYTES_MAX / (BIG_SIDE * ANIM_H0),
                                  fake_psram_free_count());
    done(e, s);
}

TEST_CASE("an allocation refused frees the masks this frame does not name, and the retry draws", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    uint32_t const         n = rrect(s, 5.0f, 5.0f, (float)BIG_SIDE, (float)BIG_SIDE, RR_R);
    kode_stage_dst_t const d = dst_glass();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, n, (float)BIG_SIDE, (float)ANIM_H0));

    unsigned const allocs = fake_psram_alloc_count();
    unsigned const frees  = fake_psram_free_count();

    fake_psram_refuse(1U);
    frame_ok(s, &d);
    TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1].src.px, BIG_SIDE, ANIM_H0, (uint32_t)RR_R));
    TEST_ASSERT_EQUAL_UINT(1U, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT32(BIG_SIDE * ANIM_H0, e->mask_bytes);
    done(e, s);
}

TEST_CASE("an allocation refused with nothing to free refuses that frame, logged; the next one draws",
          "[kode_stage]")
{
    kode_stages_t         *e   = NULL;
    kode_stage_t *const    s   = fresh(&e);
    uint32_t const         n   = rrect(s, 5.0f, 5.0f, (float)BIG_SIDE, (float)BIG_SIDE, RR_R);
    kode_stage_dst_t const d   = dst_glass();
    kode_stage_why_t       why = KODE_STAGE_WHY_NONE;
    char                   want[LOG_WANT_MAX];

    fake_klog_reset();
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_MEMORY, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT32(0U, e->mask_bytes);
    TEST_ASSERT_NOT_NULL(fake_klog_last());
    (void)snprintf(want, sizeof(want), "%u bytes", (unsigned)(BIG_SIDE * BIG_SIDE));
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), want));

    /* Smaller, and PSRAM there: drawn. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, n, (float)BIG_SIDE, (float)ANIM_H0));
    frame_ok(s, &d);
    TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1].src.px, BIG_SIDE, ANIM_H0, (uint32_t)RR_R));
    done(e, s);
}

TEST_CASE("the masks one frame names are drawn past the cap and never freed", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    for ( uint32_t i = 0U; i < BIG_COUNT; i++ )
    {
        (void)rrect(s, 0.0f, 0.0f, (float)BIG_SIDE, (float)(BIG_SIDE - i), RR_R);
    }

    unsigned const frees = fake_psram_free_count();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(BIG_COUNT + 1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT(BIG_COUNT, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    TEST_ASSERT_GREATER_THAN_UINT32(KODE_STAGE_MASK_BYTES_MAX, e->mask_bytes);
    TEST_ASSERT_EQUAL_UINT(frees, fake_psram_free_count());
    for ( uint32_t i = 0U; i < BIG_COUNT; i++ )
    {
        TEST_ASSERT_TRUE(rrect_is(s_frame.pass[1U + i].src.px, BIG_SIDE, BIG_SIDE - i, (uint32_t)RR_R));
    }

    /* A frame that names them all again frees nothing and allocates nothing. */
    unsigned const allocs = fake_psram_alloc_count();

    kode_stage_redraw_all(s);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees, fake_psram_free_count());
    done(e, s);
}

TEST_CASE("a glyph taking a rounded mask's entry takes an allocation of its own size", "[kode_stage]")
{
    static uint32_t        node_of[KSTAGE_NODES_MAX];
    kode_stages_t         *e    = NULL;
    kode_stage_t *const    s    = fresh(&e);
    kode_stage_dst_t const d    = dst_glass();
    uint32_t const         last = KSTAGE_NODES_MAX - 1U;
    kstage_mask_t          m;

    /* One entry free; the last rectangle's new shape takes it, so its old
     * entry, the widest of the app's, is the one named longest ago first. */
    table_full(e, s, node_of, KODE_STAGE_GLYPHS_MAX - 1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, node_of[last], (float)ROW_NEW, (float)ROW_H2));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(0U, stage_support_shapes(e, KODE_STAGE_SHAPE_FREE));

    uint32_t const held   = e->mask_bytes;
    unsigned const allocs = fake_psram_alloc_count();
    unsigned const frees  = fake_psram_free_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, &s_glyph_keys[KODE_STAGE_GLYPHS_MAX - 1U], s_glyph, GLYPH_W,
                                                GLYPH_H, GLYPH_ROW, &m));
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT32(held - ((ROW_W0 + last) * ROW_H), e->mask_bytes);
    TEST_ASSERT_EQUAL_UINT32(rrect_bytes(e), e->mask_bytes);
    for ( uint32_t i = 0U; i < KODE_STAGE_SHAPES_MAX; i++ )
    {
        if ( KODE_STAGE_SHAPE_GLYPH == e->shape[i].kind )
        {
            TEST_ASSERT_EQUAL_UINT32(GLYPH_W * GLYPH_H, e->shape[i].bytes);
        }
    }
    done(e, s);
}

/** @brief A wide or tall landing's mask, whole, for a case to compare a window of. */
static uint8_t s_big[BIG_REF_W * BIG_REF_H];

TEST_CASE("a rounded rectangle taller than the accelerator reads blends the rows the stage shows",
          "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    (void)rrect(s, 10.0f, -100.0f, RR_W, 700.0f, RR_R);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)RR_W, s_frame.pass[1].src.w);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, s_frame.pass[1].from.h);
    /* The first row shown is the landing's 100th: inside the straight edge, whole across but the sides. */
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, s_frame.pass[1].src.px[0]);
    done(e, s);
}

TEST_CASE("a rounded rectangle wider than the accelerator reads draws the part on the stage from its node's block",
          "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    uint32_t const         n = rrect(s, -(float)WIDE_OFF, 10.0f, (float)WIDE_W, RR_H, RR_R);
    kode_stage_dst_t const d = dst_glass();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);

    const kdrv_compose_pass_t *const p = &s_frame.pass[1];

    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, p->kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, p->src.fmt);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, p->src.w);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)RR_H, p->src.h);
    TEST_ASSERT_EQUAL_UINT16(0U, p->x);
    TEST_ASSERT_NOT_NULL(stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT(0U, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_big, WIDE_W, (uint32_t)RR_H, (uint32_t)RR_R));
    for ( uint32_t y = 0U; y < (uint32_t)RR_H; y++ )
    {
        TEST_ASSERT_EQUAL_MEMORY(&s_big[(y * WIDE_W) + WIDE_OFF], &p->src.px[y * GLASS_W], GLASS_W);
    }

    /* Drawn again: the block is kept, nothing allocated. */
    unsigned const allocs = fake_psram_alloc_count();

    kode_stage_redraw_all(s);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    done(e, s);
}

TEST_CASE("a rounded rectangle taller than a mask is made draws the part on the stage from its node's block",
          "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    uint32_t const         n = rrect(s, 10.0f, -(float)(TALL_H - TALL_SHOWN), RR_W, (float)TALL_H, RR_R);
    kode_stage_dst_t const d = dst_glass();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);

    const kdrv_compose_pass_t *const p = &s_frame.pass[1];

    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, p->kind);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)RR_W, p->src.w);
    TEST_ASSERT_EQUAL_UINT16(TALL_SHOWN, p->src.h);
    TEST_ASSERT_EQUAL_UINT16(0U, p->y);
    TEST_ASSERT_NOT_NULL(stage_support_block(s, n));
    /* The bottom rows of any taller mask of the same width and radius are the same rows. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_px_rrect_mask(s_big, (uint32_t)RR_W, BIG_REF_H, (uint32_t)RR_R));
    TEST_ASSERT_EQUAL_MEMORY(&s_big[(BIG_REF_H - TALL_SHOWN) * (uint32_t)RR_W], p->src.px,
                             TALL_SHOWN * (uint32_t)RR_W);
    done(e, s);
}

TEST_CASE("a masked label lands as one blend", "[kode_stage]")
{
    static uint8_t         a8[MASK_H * MASK_ROW];
    kode_stages_t         *e     = NULL;
    kode_stage_t *const    s     = fresh(&e);
    uint32_t const         label = node(s, KSTAGE_NODE_LABEL, 20.0f, 20.0f);
    kstage_mask_t const    m     = { a8, MASK_W, MASK_H, MASK_ROW };
    kode_stage_dst_t const d     = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, label, &m, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, label, GREY));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_PTR(a8, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_A8, s_frame.pass[1].src.fmt);
    /* Read by its stride: the picture is a row's bytes wide, the blend its width. */
    TEST_ASSERT_EQUAL_UINT16(MASK_ROW, s_frame.pass[1].src.w);
    TEST_ASSERT_EQUAL_UINT16(MASK_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(MASK_H, s_frame.pass[1].from.h);
    TEST_ASSERT_EQUAL_HEX32(GREY, s_frame.pass[1].colour);
    TEST_ASSERT_NULL(stage_support_block(s, label));
    done(e, s);
}

TEST_CASE("a masked label scaled bakes once and keeps its block until a new mask raises the generation",
          "[kode_stage]")
{
    static uint8_t         full[MASK_H * MASK_ROW];
    static uint8_t         none[MASK_H * MASK_ROW];
    kode_stages_t         *e     = NULL;
    kode_stage_t *const    s     = fresh(&e);
    uint32_t const         label = node(s, KSTAGE_NODE_LABEL, 20.0f, 20.0f);
    kstage_mask_t const    m     = { full, MASK_W, MASK_H, MASK_ROW };
    kstage_mask_t const    m2    = { none, MASK_W, MASK_H, MASK_ROW };
    kode_stage_dst_t const d     = dst_glass();

    (void)memset(full, (int32_t)KSTAGE_OPAQUE, sizeof(full));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, label, &m, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, label, 2.0f, 2.0f));
    frame_ok(s, &d);

    const uint8_t *const block = (const uint8_t *)stage_support_block(s, label);

    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(2U * MASK_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, block[MASK_MID]);

    /* A colour and a move keep it: nothing drawn, nothing allocated. */
    unsigned const allocs = fake_psram_alloc_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_rgb(s, label, BLUE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, label, 30.0f, 30.0f));
    (void)memset(full, 0, sizeof(full));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, block[MASK_MID]);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());

    /* A new mask of the same size: baked again in the same block. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, label, &m2, 0, 0));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT8(0U, block[MASK_MID]);
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    done(e, s);
}

TEST_CASE("a glyph is copied once: two labels of it name one copy; a third ask allocates nothing",
          "[kode_stage]")
{
    kode_stages_t         *e      = NULL;
    kode_stage_t *const    s      = fresh(&e);
    uint32_t const         one    = node(s, KSTAGE_NODE_LABEL, 20.0f, 20.0f);
    uint32_t const         two    = node(s, KSTAGE_NODE_LABEL, 40.0f, 20.0f);
    unsigned const         allocs = fake_psram_alloc_count();
    kode_stage_dst_t const d      = dst_glass();
    kstage_mask_t          a;
    kstage_mask_t          b;
    kstage_mask_t          c;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, s_glyph, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &a));
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_NOT_EQUAL(s_glyph, a.a8);
    TEST_ASSERT_EQUAL_UINT32(GLYPH_W, a.w);
    TEST_ASSERT_EQUAL_UINT32(GLYPH_H, a.h);
    TEST_ASSERT_EQUAL_UINT32(GLYPH_W, a.stride);
    for ( uint32_t y = 0U; y < GLYPH_H; y++ )
    {
        TEST_ASSERT_EQUAL_MEMORY(&s_glyph[y * GLYPH_ROW], &a.a8[y * GLYPH_W], GLYPH_W);
    }
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, s_glyph, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &b));
    TEST_ASSERT_EQUAL_PTR(a.a8, b.a8);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, one, &a, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mask(s, two, &b, 0, 0));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_PTR(a.a8, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_PTR(a.a8, s_frame.pass[2].src.px);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, s_glyph, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &c));
    TEST_ASSERT_EQUAL_PTR(a.a8, c.a8);
    TEST_ASSERT_EQUAL_UINT(allocs + 1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(1U, stage_support_shapes(e, KODE_STAGE_SHAPE_GLYPH));

    /* A bad argument is refused. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(NULL, s_glyph, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(e, NULL, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(e, &c, NULL, GLYPH_W, GLYPH_H, GLYPH_ROW, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(e, &c, s_glyph, 0U, GLYPH_H, GLYPH_ROW, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(e, &c, s_glyph, GLYPH_W, 0U, GLYPH_ROW, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(e, &c, s_glyph, KSTAGE_SIDE_MAX + 1U, GLYPH_H,
                                                    KSTAGE_SIDE_MAX + 1U, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(e, &c, s_glyph, GLYPH_W, GLYPH_H, GLYPH_W - 1U, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_glyph(e, &c, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, NULL));
    TEST_ASSERT_EQUAL_UINT(1U, stage_support_shapes(e, KODE_STAGE_SHAPE_GLYPH));
    done(e, s);
}

TEST_CASE("the glyph part full is NO_RESOURCES and logged with the bytes", "[kode_stage]")
{
    kode_stages_t      *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kstage_mask_t       m;

    glyphs_fill(e);
    TEST_ASSERT_EQUAL_UINT(KODE_STAGE_GLYPHS_MAX, stage_support_shapes(e, KODE_STAGE_SHAPE_GLYPH));

    unsigned const allocs = fake_psram_alloc_count();

    fake_klog_reset();
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_stage_glyph(e, &s_glyph_keys[KODE_STAGE_GLYPHS_MAX], s_glyph,
                                                          GLYPH_W, GLYPH_H, GLYPH_ROW, &m));
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_NOT_NULL(fake_klog_last());
    /* 5 x 3: 15 bytes asked. */
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "15 bytes"));

    /* Said once: a second refusal adds no line. */
    const char *const said = fake_klog_last();

    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_stage_glyph(e, &s_glyph_keys[KODE_STAGE_GLYPHS_MAX], s_glyph,
                                                          GLYPH_W, GLYPH_H, GLYPH_ROW, &m));
    TEST_ASSERT_EQUAL_PTR(said, fake_klog_last());
    TEST_ASSERT_NULL(fake_klog_line(1U));

    /* A glyph held is still found. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, &s_glyph_keys[0], s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &m));
    done(e, s);
}

TEST_CASE("a glyph with no PSRAM is NO_RESOURCES and leaves its entry free", "[kode_stage]")
{
    kode_stages_t      *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kstage_mask_t       m;

    fake_klog_reset();
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_stage_glyph(e, s_glyph, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &m));
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "15 bytes"));
    TEST_ASSERT_EQUAL_UINT(0U, stage_support_shapes(e, KODE_STAGE_SHAPE_GLYPH));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, s_glyph, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &m));
    done(e, s);
}

TEST_CASE("a BGRA canvas is copied in BGRA and blended, an RGB565 one as before", "[kode_stage]")
{
    static uint32_t        bgra[CAN_H * CAN_ROW];
    static uint16_t        rgb[CAN_H * CAN_ROW];
    kode_stages_t         *e   = NULL;
    kode_stage_t *const    s   = fresh(&e);
    uint32_t const         can = node(s, KSTAGE_NODE_CANVAS, 60.0f, 70.0f);
    kstage_canvas_t const  cb  = { bgra, CAN_W, CAN_H, CAN_ROW, KSTAGE_FMT_BGRA8888, NULL, NULL, NULL };
    kstage_canvas_t const  cr  = { rgb, CAN_W, CAN_H, CAN_ROW, KSTAGE_FMT_RGB565, NULL, NULL, NULL };
    kode_stage_dst_t const d   = dst_glass();

    for ( uint32_t i = 0U; i < (CAN_H * CAN_ROW); i++ )
    {
        bgra[i] = 0x80000000U | i;
        rgb[i]  = (uint16_t)(i + 1U);
    }

    /* RGB565 first, then the same node in BGRA: a block of four bytes a pixel. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &cr));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_RGB565, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_UINT16(rgb[CAN_ROW], ((const uint16_t *)stage_support_block(s, can))[CAN_W]);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &cb));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_BGRA8888, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_UINT32(CAN_W * CAN_H * KSTAGE_BGRA_BYTES, s_frame.pass[1].src.bytes);

    const uint32_t *const block = (const uint32_t *)stage_support_block(s, can);

    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    for ( uint32_t y = 0U; y < CAN_H; y++ )
    {
        TEST_ASSERT_EQUAL_MEMORY(&bgra[y * CAN_ROW], &block[y * CAN_W], CAN_W * KSTAGE_BGRA_BYTES);
    }

    /* And back to RGB565: copied as two bytes a pixel again. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &cr));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_RGB565, s_frame.pass[1].src.fmt);
    TEST_ASSERT_EQUAL_UINT16(rgb[CAN_ROW], ((const uint16_t *)stage_support_block(s, can))[CAN_W]);
    done(e, s);
}

TEST_CASE("delete frees every shape and glyph", "[kode_stage]")
{
    kode_stages_t         *e  = NULL;
    kode_stage_t *const    s  = fresh(&e);
    uint32_t const         bx = rrect(s, 10.0f, 10.0f, RR_W, RR_H, 0.0f);
    kode_stage_dst_t const d  = dst_glass();
    kstage_mask_t          m;

    (void)rrect(s, 10.0f, 100.0f, RR_W, RR_H, RR_R);
    (void)rrect(s, 10.0f, 200.0f, RR_W, RR_H, RR_R2);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, bx, (uint8_t)HALF_OPA));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, s_glyph, s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &m));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_glyph(e, &s_glyph_keys[0], s_glyph, GLYPH_W, GLYPH_H, GLYPH_ROW, &m));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT(3U, stage_support_shapes(e, KODE_STAGE_SHAPE_RRECT));
    done(e, s);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

/* ---- A sprite's frames ---- */

#define STRIP_FRAMES 2U   /**< Frames across the strip of the frame cases, one row. */
#define STRIP_SIDE   16U  /**< A frame's side in the strip. */

/**
 * @brief A strip of two frames side by side in BGRA8888, opaque: the left
 *        one red, the right one blue.
 * @param e  The engine.
 * @param px Receives its pixels.
 * @return The texture, one reference held.
 */
static uint32_t strip(kode_stages_t *e, uint8_t **px)
{
    uint32_t const w  = STRIP_FRAMES * STRIP_SIDE;
    uint32_t       id = KSTAGE_TEX_NONE;
    uint8_t *const p  = (uint8_t *)khal_alloc_psram(TEX_ALIGN, (size_t)w * STRIP_SIDE * KSTAGE_BGRA_BYTES);

    TEST_ASSERT_NOT_NULL(p);
    (void)memset(p, 0, (size_t)w * STRIP_SIDE * KSTAGE_BGRA_BYTES);
    for ( uint32_t y = 0U; y < STRIP_SIDE; y++ )
    {
        for ( uint32_t x = 0U; x < w; x++ )
        {
            uint8_t *const at = &p[((y * w) + x) * KSTAGE_BGRA_BYTES];

            if ( x < STRIP_SIDE )
            {
                at[KSTAGE_BGRA_R] = KSTAGE_OPAQUE;
            }
            else
            {
                at[KSTAGE_BGRA_B] = KSTAGE_OPAQUE;
            }
            at[KSTAGE_BGRA_A] = KSTAGE_OPAQUE;
        }
    }
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), "flash/strip.png", p, w, STRIP_SIDE,
                                              KSTAGE_FMT_BGRA8888, &id));
    *px = p;
    return id;
}

/**
 * @brief Whether a pass, cut to its clip, reads inside one frame alone.
 * @param p The pass.
 * @param x The frame's first column.
 * @param y Its first row.
 * @param w Its width.
 * @param h Its height.
 */
static void cut_within(const kdrv_compose_pass_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    kdrv_compose_cut_t cut;

    TEST_ASSERT_TRUE(kdrv_compose_cut(p, &cut));
    TEST_ASSERT_TRUE(cut.from.x >= x);
    TEST_ASSERT_TRUE(cut.from.y >= y);
    TEST_ASSERT_TRUE((cut.from.x + cut.from.w) <= (x + w));
    TEST_ASSERT_TRUE((cut.from.y + cut.from.h) <= (y + h));
}

/** @brief Whether a cut pass reads the strip's frame @p f alone, its columns and rows inside it. */
static void cut_inside(const kdrv_compose_pass_t *p, uint32_t f)
{
    cut_within(p, f * STRIP_SIDE, 0U, STRIP_SIDE, STRIP_SIDE);
}

TEST_CASE("a sprite's frame is the part of its shared texture a pass reads: plain, cut, scaled, mirrored, turned",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint8_t           *px = NULL;
    uint32_t const     id = strip(e, &px);
    uint32_t const     a  = sprite(s, id, 100.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));

    uint32_t const b = sprite(s, id, 200.0f, 100.0f);

    /* Two sprites of one texture, each its own frame: both read the texture itself, nothing copied. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, a, STRIP_FRAMES, 1U, 1U));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, b, STRIP_FRAMES, 1U, 0U));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_PTR(px, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_PTR(px, s_frame.pass[2].src.px);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[2].from.x);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE, s_frame.pass[2].from.w);
    TEST_ASSERT_EQUAL_INT16(100, s_frame.pass[1].x);
    cut_inside(&s_frame.pass[1], 1U);
    cut_inside(&s_frame.pass[2], 0U);
    TEST_ASSERT_NULL(stage_support_block(s, a));

    /* Cut by the glass's left edge: the frame's right columns, never the frame before it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, a, -5.0f, 100.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE + 5U, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE - 5U, s_frame.pass[1].from.w);
    cut_inside(&s_frame.pass[1], 1U);

    /* Cut by the right edge: its left columns, never the frame after the first. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, b, (float)GLASS_W - 5.0f, 100.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[2].from.x);
    TEST_ASSERT_EQUAL_UINT16(5U, s_frame.pass[2].from.w);
    cut_inside(&s_frame.pass[2], 0U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(s, b, false));

    /* Scaled twice, then by 1.5 and cut at the edge in a scaled pixel: the copy reads the frame alone. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, a, 100.0f, 100.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, a, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_PTR(px, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(2U * STRIP_SIDE, s_frame.scratch[0].w);
    cut_inside(&s_frame.pass[1], 1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, a, 1.5f, 1.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, a, -4.0f, 10.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(24U, s_frame.pass[1].sx);
    cut_inside(&s_frame.pass[1], 1U);

    /* Mirrored and a quarter turned, cut at the edge: still the frame alone. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, a, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, a, true, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, a, 90.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT8(3U, s_frame.pass[1].turns);
    TEST_ASSERT_EQUAL_UINT16(STRIP_SIDE, s_frame.pass[1].from.x);
    cut_inside(&s_frame.pass[1], 1U);
    done(e, s);
}

/**
 * @brief Whether every pixel a block shows is of one colour: the red frame's or the blue one's.
 * @param block The block, BGRA8888.
 * @param n     Its pixels.
 * @param red   true for red, false for blue.
 */
static void block_shows(const uint8_t *block, uint32_t n, bool red)
{
    uint32_t shown = 0U;

    for ( uint32_t i = 0U; i < n; i++ )
    {
        const uint8_t *const at = &block[i * KSTAGE_BGRA_BYTES];

        if ( 0U != at[KSTAGE_BGRA_A] )
        {
            shown++;
            if ( red )
            {
                TEST_ASSERT_EQUAL_UINT8(0U, at[KSTAGE_BGRA_B]);
            }
            else
            {
                TEST_ASSERT_EQUAL_UINT8(0U, at[KSTAGE_BGRA_R]);
            }
        }
    }
    TEST_ASSERT_TRUE(shown > (STRIP_SIDE * STRIP_SIDE / 2U));
}

TEST_CASE("a free turn bakes its frame alone, scaled too; another frame bakes again, the same one draws nothing",
          "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    kode_stage_why_t   why = KODE_STAGE_WHY_NONE;
    uint8_t           *px  = NULL;
    uint32_t const     n   = sprite(s, strip(e, &px), 100.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, n, STRIP_FRAMES, 1U, 0U));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 30.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.5f, 1.5f));
    frame_ok(s, &d);

    const uint8_t *const block = (const uint8_t *)stage_support_block(s, n);
    uint32_t const       side  = s_frame.pass[1].from.w;

    /* 24 x 24 at 30 degrees: 32.78, so 33 x 33, every pixel red. */
    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT32(33U, side);
    block_shows(block, side * side, true);

    /* The other frame: drawn again in the same block, every pixel blue. */
    unsigned const allocs = fake_psram_alloc_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, n, STRIP_FRAMES, 1U, 1U));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(block, stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    block_shows(block, side * side, false);

    /* The frame it shows: no frame asked for. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, n, STRIP_FRAMES, 1U, 1U));
    TEST_ASSERT_EQUAL(KODE_OK, frame_one(s, &d, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.count);
    done(e, s);
}

TEST_CASE("a plain frame wider than the accelerator reads copies its own columns into its block, again for another frame",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t           id = KSTAGE_TEX_NONE;
    uint32_t const   cols = 1200U;
    uint32_t const   rows = 20U;
    uint32_t *const    px = (uint32_t *)khal_alloc_psram(TEX_ALIGN, (size_t)cols * rows * KSTAGE_BGRA_BYTES);

    /* Every pixel says its own column. */
    TEST_ASSERT_NOT_NULL(px);
    for ( uint32_t y = 0U; y < rows; y++ )
    {
        for ( uint32_t x = 0U; x < cols; x++ )
        {
            px[(y * cols) + x] = x;
        }
    }
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, px, cols, rows,
                                              KSTAGE_FMT_BGRA8888, &id));

    uint32_t const n = sprite(s, id, -50.0f, 30.0f);

    /* Two frames of 600: the second's columns 650 on. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, n, 2U, 1U, 1U));
    frame_ok(s, &d);

    const uint32_t *const block = (const uint32_t *)stage_support_block(s, n);

    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT32(650U, block[0]);
    TEST_ASSERT_EQUAL_UINT32(650U + GLASS_W - 1U, block[GLASS_W - 1U]);

    /* The first frame: the same block, its own columns. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, n, 2U, 1U, 0U));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(block, stage_support_block(s, n));
    TEST_ASSERT_EQUAL_UINT32(50U, block[0]);

    /* Its right end on the glass: the frame's last column is the last copied, never the next frame's. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, -200.0f, 30.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(400U, s_frame.pass[1].from.w);

    const uint32_t *const end = (const uint32_t *)stage_support_block(s, n);

    TEST_ASSERT_NOT_NULL(end);
    TEST_ASSERT_EQUAL_UINT32(200U, end[0]);
    TEST_ASSERT_EQUAL_UINT32(599U, end[399]);
    done(e, s);
}


#define SHEET_W    24U /**< A sheet of 2 x 2 frames that are not square: its width. */
#define SHEET_H    16U /**< Its height. */
#define SHEET_FW   12U /**< A frame's width. */
#define SHEET_FH   8U  /**< A frame's height. */
#define SHEET_LAST 3U  /**< The frame shown: the second row's second, at (12, 8). */

/**
 * @brief A 2 x 2 sheet in BGRA8888, opaque: frames 0, 1 and 2 red, green and
 *        blue, frame 3 black, so any colour in what frame 3 shows came from
 *        another frame.
 * @param e  The engine.
 * @param px Receives its pixels.
 * @return The texture, one reference held.
 */
static uint32_t sheet(kode_stages_t *e, uint8_t **px)
{
    uint32_t       id = KSTAGE_TEX_NONE;
    uint8_t *const p  = (uint8_t *)khal_alloc_psram(TEX_ALIGN, (size_t)SHEET_W * SHEET_H * KSTAGE_BGRA_BYTES);

    TEST_ASSERT_NOT_NULL(p);
    (void)memset(p, 0, (size_t)SHEET_W * SHEET_H * KSTAGE_BGRA_BYTES);
    for ( uint32_t y = 0U; y < SHEET_H; y++ )
    {
        for ( uint32_t x = 0U; x < SHEET_W; x++ )
        {
            uint8_t *const at = &p[((y * SHEET_W) + x) * KSTAGE_BGRA_BYTES];
            uint32_t const f  = (x / SHEET_FW) + ((y / SHEET_FH) * 2U);

            if ( 0U == f )
            {
                at[KSTAGE_BGRA_R] = KSTAGE_OPAQUE;
            }
            else if ( 1U == f )
            {
                at[KSTAGE_BGRA_G] = KSTAGE_OPAQUE;
            }
            else if ( 2U == f )
            {
                at[KSTAGE_BGRA_B] = KSTAGE_OPAQUE;
            }
            else
            {
                /* frame 3 stays black */
            }
            at[KSTAGE_BGRA_A] = KSTAGE_OPAQUE;
        }
    }
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), "flash/sheet.png", p, SHEET_W, SHEET_H,
                                              KSTAGE_FMT_BGRA8888, &id));
    *px = p;
    return id;
}

/** @brief Whether a pass reads frame 3 of the sheet alone. */
static void sheet_cut(const kdrv_compose_pass_t *p)
{
    cut_within(p, SHEET_FW, SHEET_FH, SHEET_FW, SHEET_FH);
}

TEST_CASE("frame 3 of a 2 x 2 sheet of frames wider than tall is read alone: plain, cut at the bottom, turned and mirrored, scaled",
          "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint8_t           *px = NULL;
    uint32_t const     n  = sprite(s, sheet(e, &px), 100.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, n, 2U, 2U, SHEET_LAST));

    /* Plain: the texture itself, from (12, 8), 12 x 8. */
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_PTR(px, s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FW, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FH, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FW, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FH, s_frame.pass[1].from.h);
    sheet_cut(&s_frame.pass[1]);

    /* Cut by the glass's bottom edge: the frame's top rows. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 100.0f, (float)GLASS_H - 3.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FH, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.pass[1].from.h);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FW, s_frame.pass[1].from.w);
    sheet_cut(&s_frame.pass[1]);

    /* Cut by the top edge: its bottom rows, never the row of frames below. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 100.0f, -5.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FH + 5U, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.pass[1].from.h);
    sheet_cut(&s_frame.pass[1]);

    /* A quarter turn, mirrored, twice the size: 16 x 24 landed, each side scaled by two. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 100.0f, 100.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, true, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 90.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(3U, s_frame.pass[1].turns);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sy);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FW, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FH, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FW, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(SHEET_FH, s_frame.pass[1].from.h);
    blend_covers(&s_frame.pass[2], 100 + 6 - 8, 100 + 4 - 12, 2 * (int32_t)SHEET_FH, 2 * (int32_t)SHEET_FW);
    sheet_cut(&s_frame.pass[1]);

    /* The same, its left edge past the glass's: still frame 3 alone. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, -9.0f, 100.0f));
    frame_ok(s, &d);
    sheet_cut(&s_frame.pass[1]);

    /* Scaled by 1.5 with no turn, cut at the bottom in a scaled pixel. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, false, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.5f, 1.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, 100.0f, (float)GLASS_H - 7.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT16(24U, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(24U, s_frame.pass[1].sy);
    sheet_cut(&s_frame.pass[1]);
    done(e, s);
}

TEST_CASE("frame 3 of a 2 x 2 sheet turned freely bakes black alone, scaled and mirrored too", "[kode_stage]")
{
    kode_stages_t     *e  = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint8_t           *px = NULL;
    uint32_t const     n  = sprite(s, sheet(e, &px), 100.0f, 100.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, n, 2U, 2U, SHEET_LAST));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 30.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.5f, 1.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, false, true));
    frame_ok(s, &d);

    const uint8_t *const block = (const uint8_t *)stage_support_block(s, n);
    uint32_t const       w     = s_frame.pass[1].from.w;
    uint32_t const       h     = s_frame.pass[1].from.h;
    uint32_t             shown = 0U;

    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_PTR(block, s_frame.pass[1].src.px);
    for ( uint32_t i = 0U; i < (w * h); i++ )
    {
        const uint8_t *const at = &block[i * KSTAGE_BGRA_BYTES];

        if ( 0U != at[KSTAGE_BGRA_A] )
        {
            shown++;
            TEST_ASSERT_EQUAL_UINT8(0U, at[KSTAGE_BGRA_R]);
            TEST_ASSERT_EQUAL_UINT8(0U, at[KSTAGE_BGRA_G]);
            TEST_ASSERT_EQUAL_UINT8(0U, at[KSTAGE_BGRA_B]);
        }
    }
    /* 30 by 12 turned 30 degrees: 360 pixels in a box of about 32 x 26. */
    TEST_ASSERT_TRUE(shown > ((w * h) / 4U));
    done(e, s);
}

TEST_CASE("a plain frame of a second row past the accelerator's side reads its own rows, wide or tall",
          "[kode_stage]")
{
    kode_stages_t     *e   = NULL;
    kode_stage_t *const s  = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t           wid = KSTAGE_TEX_NONE;
    uint32_t           tid = KSTAGE_TEX_NONE;
    uint32_t const   wide  = 1200U;
    uint32_t const   rows  = 40U;
    uint32_t *const    wpx = (uint32_t *)khal_alloc_psram(TEX_ALIGN, (size_t)wide * rows * KSTAGE_BGRA_BYTES);
    uint32_t const   thin  = 100U;
    uint32_t const   tall  = 1200U;
    uint8_t *const     tpx = (uint8_t *)khal_alloc_psram(TEX_ALIGN, (size_t)thin * tall * KSTAGE_BGRA_BYTES);

    /* Every pixel of the wide one says its row and its column. */
    TEST_ASSERT_NOT_NULL(wpx);
    TEST_ASSERT_NOT_NULL(tpx);
    for ( uint32_t y = 0U; y < rows; y++ )
    {
        for ( uint32_t x = 0U; x < wide; x++ )
        {
            wpx[(y * wide) + x] = (y * 10000U) + x;
        }
    }
    (void)memset(tpx, (int32_t)KSTAGE_OPAQUE, (size_t)thin * tall * KSTAGE_BGRA_BYTES);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, wpx, wide, rows, KSTAGE_FMT_BGRA8888, &wid));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, tpx, thin, tall, KSTAGE_FMT_BGRA8888, &tid));

    /* The wide one cut 2 x 2, frame 3: 600 x 20 from (600, 20), copied into its block from column 650. */
    uint32_t const w = sprite(s, wid, -50.0f, 30.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, w, 2U, 2U, 3U));
    frame_ok(s, &d);

    const uint32_t *const block = (const uint32_t *)stage_support_block(s, w);

    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_UINT32((20U * 10000U) + 650U, block[0]);
    TEST_ASSERT_EQUAL_UINT32((39U * 10000U) + 650U, block[19U * GLASS_W]);
    TEST_ASSERT_EQUAL_UINT16(20U, s_frame.pass[1].from.h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_visible(s, w, false));

    /* The tall one cut 1 x 2, frame 1: 100 x 600 from row 600, read in place from row 650. */
    uint32_t const t = sprite(s, tid, 20.0f, -50.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_frame(s, t, 1U, 2U, 1U));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_NULL(stage_support_block(s, t));
    TEST_ASSERT_EQUAL_PTR(&tpx[(size_t)650U * thin * KSTAGE_BGRA_BYTES], s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, s_frame.pass[1].from.h);

    /* Its end on the glass: the last row read is the frame's, never past the texture. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, t, 20.0f, -200.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_PTR(&tpx[(size_t)800U * thin * KSTAGE_BGRA_BYTES], s_frame.pass[1].src.px);
    TEST_ASSERT_EQUAL_UINT16(400U, s_frame.pass[1].from.h);
    done(e, s);
}

/* ---- The background's fill, cut to what nothing covers ------------------------------------------ */

#define DEC_PICS     (KDRV_COMPOSE_SCRATCH_MAX + 1U) /**< The destination and every scratch picture. */
#define DEC_PX       (1024U * 512U) /**< Pixels of the largest picture the sketch keeps. */
#define WIDE_565     KSTAGE_FMT_RGB565 /**< A picture with no alpha. */
#define OPA_254      254U         /**< Opacity one short of whole. */
#define SCENES       120U         /**< Scenes drawn at random. */
#define SCENE_NODES  9U           /**< Nodes a random scene holds at most. */
#define LCG_MUL      1103515245U  /**< The random walk's multiplier. */
#define LCG_ADD      12345U       /**< Its increment. */
#define LCG_SHIFT    16U          /**< The bits of a step taken. */

/**
 * @brief A sketch of a frame on the accelerator that keeps, for every pixel
 *        of every picture, whether its value is decided by the frame alone
 *        (not by what the destination held before) and whether it is opaque.
 */
typedef struct {
    uint8_t  dec[DEC_PICS][DEC_PX]; /**< Decided, one byte a pixel. */
    uint8_t  opq[DEC_PICS][DEC_PX]; /**< Opaque. */
    uint32_t w[DEC_PICS];                            /**< Each picture's width. */
} dec_t;

static dec_t s_dec; /**< The sketch, off the stack. */

/** @brief The picture a frame names by @c into, or by the pixels a blend reads; DEC_PICS for a texture. */
static uint32_t dec_pic_of(const void *px)
{
    uint32_t at = DEC_PICS;

    for ( uint32_t i = 0U; i < (uint32_t)s_frame.scratches; i++ )
    {
        if ( s_frame.scratch[i].px == px )
        {
            at = i + 1U;
        }
    }
    return at;
}

/** @brief Run the frame's passes in the sketch, from a destination of nothing decided. */
static void dec_run(void)
{
    (void)memset(&s_dec, 0, sizeof(s_dec));
    s_dec.w[0] = s_frame.dst.w;
    TEST_ASSERT_TRUE((uint32_t)s_frame.dst.w * s_frame.dst.h <= DEC_PX);
    for ( uint32_t i = 0U; i < (uint32_t)s_frame.scratches; i++ )
    {
        s_dec.w[i + 1U] = s_frame.scratch[i].w;
        TEST_ASSERT_TRUE((uint32_t)s_frame.scratch[i].w * s_frame.scratch[i].h <= DEC_PX);
    }
    for ( uint32_t i = 0U; i < (uint32_t)s_frame.count; i++ )
    {
        const kdrv_compose_pass_t *const p   = &s_frame.pass[i];
        uint32_t const                   to  = p->into;
        kdrv_compose_cut_t               cut;

        TEST_ASSERT_TRUE(kdrv_compose_cut(p, &cut));
        uint32_t const from = dec_pic_of(p->src.px);
        bool           all  = true;
        bool           allo = true;

        if ( (KDRV_COMPOSE_PASS_COPY == p->kind) && (DEC_PICS != from) )
        {
            /* A copy of a scratch picture: decided where all it reads is. */
            for ( uint32_t y = 0U; y < cut.from.h; y++ )
            {
                for ( uint32_t x = 0U; x < cut.from.w; x++ )
                {
                    uint32_t const at = ((cut.from.y + y) * s_dec.w[from]) + cut.from.x + x;

                    all  = all && (0U != s_dec.dec[from][at]);
                    allo = allo && (0U != s_dec.opq[from][at]);
                }
            }
        }
        for ( uint32_t y = 0U; y < cut.h; y++ )
        {
            for ( uint32_t x = 0U; x < cut.w; x++ )
            {
                uint32_t const at = ((cut.y + y) * s_dec.w[to]) + cut.x + x;

                if ( KDRV_COMPOSE_PASS_FILL == p->kind )
                {
                    s_dec.dec[to][at] = 1U;
                    s_dec.opq[to][at] = 1U;
                }
                else if ( KDRV_COMPOSE_PASS_COPY == p->kind )
                {
                    bool const tex = (DEC_PICS == from);
                    bool       opq = allo;

                    if ( tex )
                    {
                        opq = (KDRV_COMPOSE_FMT_RGB565 == p->src.fmt);
                    }
                    s_dec.dec[to][at] = (uint8_t)(tex || all);
                    s_dec.opq[to][at] = (uint8_t)opq;
                }
                else
                {
                    bool sdec = true;
                    bool sopq = (KDRV_COMPOSE_FMT_RGB565 == p->src.fmt);

                    if ( DEC_PICS != from )
                    {
                        uint32_t const sat = ((cut.from.y + y) * s_dec.w[from]) + cut.from.x + x;

                        sdec = (0U != s_dec.dec[from][sat]);
                        sopq = (0U != s_dec.opq[from][sat]);
                    }
                    bool const whole = sopq && (KSTAGE_OPAQUE == p->opa);

                    s_dec.dec[to][at] = (uint8_t)(sdec && (whole || (0U != s_dec.dec[to][at])));
                }
            }
        }
    }
}

/** @brief Whether the frame decides every pixel of its destination. */
static void all_decided(void)
{
    dec_run();
    for ( uint32_t y = 0U; y < s_frame.dst.h; y++ )
    {
        for ( uint32_t x = 0U; x < s_frame.dst.w; x++ )
        {
            if ( 0U == s_dec.dec[0][(y * s_frame.dst.w) + x] )
            {
                char why[64];

                (void)snprintf(why, sizeof(why), "pixel %u,%u is the stale buffer's", (unsigned)x, (unsigned)y);
                TEST_FAIL_MESSAGE(why);
            }
        }
    }
}

/** @brief The rows the background's fills paint: a fill of the glass's width in the colour @p rgb, counted. */
static uint32_t fill_rows(uint32_t rgb)
{
    uint32_t rows = 0U;

    for ( uint32_t i = 0U; i < (uint32_t)s_frame.count; i++ )
    {
        const kdrv_compose_pass_t *const p = &s_frame.pass[i];

        if ( (KDRV_COMPOSE_PASS_FILL == p->kind) && ((0xFF000000U | rgb) == p->colour) && (GLASS_W == p->clip.w) )
        {
            rows += p->clip.h;
        }
    }
    return rows;
}

/** @brief An RGB565 sprite @p w by @p h at (x, y). */
static uint32_t solid(kode_stages_t *e, kode_stage_t *s, uint32_t w, uint32_t h, float x, float y)
{
    return sprite(s, texture_wh(e, w, h, WIDE_565), x, y);
}

TEST_CASE("the background is filled only in the rows no opaque picture covers across the stage",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    (void)solid(e, s, GLASS_W, 100U, 0.0f, 200.0f);
    frame_ok(s, &d);
    /* Two fills, above and below, then the picture. */
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[0].clip.y);
    TEST_ASSERT_EQUAL_UINT16(200U, s_frame.pass[0].clip.h);
    TEST_ASSERT_EQUAL_UINT16(300U, s_frame.pass[1].clip.y);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H - 300U, s_frame.pass[1].clip.h);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H - 300U, s_frame.pass[1].from.h);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[2].kind);
    all_decided();

    /* Covering the whole stage, no fill at all. */
    (void)solid(e, s, GLASS_W, GLASS_H, 0.0f, 0.0f);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(0U, fill_rows(BLUE));
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    all_decided();
    done(e, s);
}

TEST_CASE("tiles that meet cover their rows together; a gap of one row or one column is filled",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    (void)solid(e, s, 205U, 100U, 0.0f, 0.0f);
    (void)solid(e, s, 205U, 100U, 205.0f, 0.0f);
    /* One row apart: row 100 is the background's. */
    (void)solid(e, s, 205U, 100U, 0.0f, 101.0f);
    (void)solid(e, s, 205U, 100U, 205.0f, 101.0f);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(1U + (GLASS_H - 201U), fill_rows(BLUE));
    TEST_ASSERT_EQUAL_UINT16(100U, s_frame.pass[0].clip.y);
    TEST_ASSERT_EQUAL_UINT16(1U, s_frame.pass[0].clip.h);
    all_decided();
    done(e, s);

    /* One column apart: those rows are filled whole. */
    kode_stage_t *const t = fresh(&e);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(t, BLUE));
    (void)solid(e, t, 204U, 100U, 0.0f, 0.0f);
    (void)solid(e, t, 205U, 100U, 205.0f, 0.0f);
    frame_ok(t, &d);
    TEST_ASSERT_EQUAL_UINT32(GLASS_H, fill_rows(BLUE));
    all_decided();
    done(e, t);
}

TEST_CASE("opacity 254, alpha, a turn by no quarter and a rounded corner leave the fill under them",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t const      a = solid(e, s, GLASS_W, 100U, 0.0f, 0.0f);
    uint32_t const      b = sprite(s, texture_wh(e, GLASS_W, 100U, KSTAGE_FMT_BGRA8888), 0.0f, 100.0f);
    uint32_t const      c = solid(e, s, GLASS_W, 100U, 0.0f, 200.0f);
    uint32_t const      r = node(s, KSTAGE_NODE_RECT, 0.0f, 300.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, a, (uint8_t)OPA_254));
    (void)b;
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, c, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, r, (float)GLASS_W, 100.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_radius(s, r, 8.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(GLASS_H, fill_rows(BLUE));
    all_decided();
    done(e, s);
}

TEST_CASE("a picture half off the stage, cut by a group's clip, or a fill covers only what it shows",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t const      g = node(s, KSTAGE_NODE_GROUP, 0.0f, 300.0f);
    uint32_t            in = KSTAGE_NODE_NONE;
    uint32_t const      r = node(s, KSTAGE_NODE_RECT, -10.0f, 450.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    /* Rows 0 to 50 covered; the stage's left 100 columns of rows 100 to 200 not. */
    (void)solid(e, s, GLASS_W, 100U, 0.0f, -50.0f);
    (void)solid(e, s, GLASS_W, 100U, 100.0f, 100.0f);
    /* A group 300 wide that clips a picture as wide as the stage. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, g, 300.0f, 100.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_clip(s, g, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(s, KSTAGE_NODE_SPRITE, g, &in));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_texture(s, in, texture_wh(e, GLASS_W, 100U, WIDE_565), 0, 0));
    /* A rectangle past both sides: rows 450 to 502 covered. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, r, (float)GLASS_W + 20.0f, 80.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(450U - 50U, fill_rows(BLUE));
    TEST_ASSERT_EQUAL_UINT16(50U, s_frame.pass[0].clip.y);
    all_decided();
    done(e, s);
}

TEST_CASE("canvases scaled, turned and mirrored cover the rows they land on, and no row they land short of",
          "[kode_stage]")
{
    static uint16_t     px[205U * 192U];
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t const      can  = node(s, KSTAGE_NODE_CANVAS, 102.5f, 214.0f);
    uint32_t const      half = node(s, KSTAGE_NODE_CANVAS, 137.0f, 10.0f);
    uint32_t const      turn = solid(e, s, 100U, GLASS_W, 0.0f, 0.0f);
    kstage_canvas_t     c    = { px, 205U, 192U, 205U, KSTAGE_FMT_RGB565, canvas_lock, NULL, NULL };
    kstage_canvas_t     c2   = { px, 137U, 40U, 205U, KSTAGE_FMT_RGB565, canvas_lock, NULL, NULL };

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    /* A node scales about its middle. The race's ground: twice its size,
     * landed from (0, 118) to the foot of the stage. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &c));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, can, 2.0f, 2.0f));
    /* Three times a width of 137: 411 from column 0, cut by the stage's edge; rows 0 to 60. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, half, &c2));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, half, 3.0f, 1.5f));
    /* A picture 100 x 410 turned a quarter and mirrored: 410 x 100 at rows 60 to 160. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, turn, 155.0f, -95.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, turn, 90.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, turn, true, false));
    frame_ok(s, &d);
    all_decided();
    /* Rows 0 to 60, 60 to 160 and 118 to the foot: nothing is left to fill. */
    TEST_ASSERT_EQUAL_UINT32(0U, fill_rows(BLUE));
    done(e, s);
}

TEST_CASE("more runs of rows than the fill is cut into: the last reaches down, every pixel decided",
          "[kode_stage]")
{
    kode_stages_t     *e = NULL;
    kode_stage_t *const s = fresh(&e);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    for ( uint32_t i = 0U; i < 8U; i++ )
    {
        (void)solid(e, s, GLASS_W, 20U, 0.0f, (float)((i * 50U) + 10U));
    }
    frame_ok(s, &d);
    all_decided();
    TEST_ASSERT_TRUE(fill_rows(BLUE) < GLASS_H);
    done(e, s);
}

/** @brief The next step of a scene's random walk. */
static uint32_t lcg(uint32_t *seed)
{
    *seed = (*seed * LCG_MUL) + LCG_ADD;
    return *seed >> LCG_SHIFT;
}

TEST_CASE("scenes at random: every pixel of every frame is decided by the frame alone", "[kode_stage]")
{
    uint32_t seed = 1U;

    for ( uint32_t k = 0U; k < SCENES; k++ )
    {
        kode_stages_t     *e = NULL;
        kode_stage_t *const s = fresh(&e);
        kode_stage_dst_t const d = dst_glass();
        uint32_t const      n = 1U + (lcg(&seed) % SCENE_NODES);

        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
        for ( uint32_t i = 0U; i < n; i++ )
        {
            uint32_t const pick = lcg(&seed) % 4U;
            uint32_t const w    = 50U + (lcg(&seed) % 420U);
            uint32_t const h    = 1U + (lcg(&seed) % 200U);
            float const    x    = (float)(int32_t)(lcg(&seed) % 120U) - 60.0f;
            float const    y    = (float)(int32_t)(lcg(&seed) % 560U) - 40.0f;
            uint32_t       id   = KSTAGE_NODE_NONE;

            if ( 3U == pick )
            {
                id = node(s, KSTAGE_NODE_RECT, x, y);
                TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, id, (float)w, (float)h));
            }
            else
            {
                kstage_fmt_t fmt = WIDE_565;

                if ( 2U == pick )
                {
                    fmt = KSTAGE_FMT_BGRA8888;
                }
                id = sprite(s, texture_wh(e, w, h, fmt), x, y);
                if ( 1U == pick )
                {
                    float const k2 = 1.0f + ((float)(lcg(&seed) % 9U) * 0.25f);

                    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, id, k2, k2));
                }
            }
            if ( 0U == (lcg(&seed) % 5U) )
            {
                TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, id, (uint8_t)OPA_254));
            }
        }
        frame_ok(s, &d);
        all_decided();
        done(e, s);
    }
}

/* ---- Opaque pictures as one copy (CONFIG_KODE_SCREEN_OPAQUE_COPY) ---- */

#define OPQ_FULL  255U  /**< Full opacity. */
#define OPQ_LESS  254U  /**< One step under it. */
#define OPQ_W       16U   /**< A wide texture's width. */
#define OPQ_H       8U    /**< Its height. */
#define OPQ_ONE_HALF     24U   /**< One and a half, in sixteenths. */
#define OPQ_THRICE       48U   /**< Three times the size, in sixteenths. */

/** @brief An engine with opaque copies on, and a glass-sized stage. */
static kode_stage_t *fresh_opaque(kode_stages_t **e)
{
    kode_stage_t *const s = fresh(e);

    (*e)->opaque_copy = true;
    return s;
}

/**
 * @brief A sprite of an SIDE x SIDE texture scaled by @p k about its centre,
 *        placed so its landing's corner is at (@p lx, @p ly).
 */
static uint32_t sprite_landed(kode_stage_t *s, uint32_t id, float k, int32_t lx, int32_t ly)
{
    float const    half = ((float)SIDE * (k - 1.0f)) / 2.0f;
    uint32_t const n    = sprite(s, id, (float)lx + half, (float)ly + half);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, k, k));
    return n;
}

/** @brief Put a sprite of the same texture, landed elsewhere, in place of @p old: the texture kept. */
static uint32_t sprite_swap(kode_stages_t *e, kode_stage_t *s, uint32_t old, uint32_t id, float k, int32_t lx,
                            int32_t ly)
{
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_remove(s, old));
    return sprite_landed(s, id, k, lx, ly);
}

/** @brief The pass at @p i is one copy into the stage, landed at (x, y), writing the block given. */
static void copy_straight_is(uint32_t i, int32_t x, int32_t y, int32_t cx, int32_t cy, int32_t cw, int32_t ch)
{
    const kdrv_compose_pass_t *const p = &s_frame.pass[i];

    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, p->kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, p->into);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_RGB565, p->src.fmt);
    TEST_ASSERT_EQUAL_INT16(x, p->x);
    TEST_ASSERT_EQUAL_INT16(y, p->y);
    TEST_ASSERT_EQUAL_UINT16(cx, p->clip.x);
    TEST_ASSERT_EQUAL_UINT16(cy, p->clip.y);
    TEST_ASSERT_EQUAL_UINT16(cw, p->clip.w);
    TEST_ASSERT_EQUAL_UINT16(ch, p->clip.h);
}

/** @brief The frame is the background, a copy into the scratch picture and a blend of it: the two passes. */
static void through_scratch_is(void)
{
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[2].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[2].into);
}

TEST_CASE("opaque copies off: an opaque picture is a blend, or a copy and a blend, as ever", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh(&e);
    uint32_t const         n = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_RGB565), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_FALSE(e->opaque_copy);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 2.0f));
    frame_ok(s, &d);
    through_scratch_is();
    done(e, s);
}

TEST_CASE("an opaque picture at its own size is one copy of the walk's boxes, not a blend", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh_opaque(&e);
    uint32_t const         n = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_RGB565), 100.0f, 90.0f);
    kode_stage_dst_t const d = dst_glass();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    copy_straight_is(1U, 100, 90, 100, 90, (int32_t)SIDE, (int32_t)SIDE);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_SCALE_ONE, s_frame.pass[1].sy);
    TEST_ASSERT_EQUAL_UINT16(0U, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(SIDE, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.scratches);

    /* Cut by the stage's left edge: the walk's boxes, cut with their source. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, -5.0f, 90.0f));
    frame_ok(s, &d);
    copy_straight_is(1U, 0, 90, 0, 90, (int32_t)SIDE - 5, (int32_t)SIDE);
    TEST_ASSERT_EQUAL_UINT16(5U, s_frame.pass[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(SIDE - 5U, s_frame.pass[1].from.w);
    done(e, s);
}

TEST_CASE("an opaque picture under full opacity, or one with alpha, keeps the blend", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh_opaque(&e);
    uint32_t const         n = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_RGB565), 100.0f, 100.0f);
    uint32_t const         a = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_BGRA8888), 200.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, n, (uint8_t)OPQ_LESS));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(OPQ_LESS, s_frame.pass[1].opa);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[2].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_FMT_BGRA8888, s_frame.pass[2].src.fmt);

    /* Scaled: each through the scratch picture. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, a, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(5U, s_frame.count);
    for ( uint32_t i = 1U; i < 5U; i += 2U )
    {
        TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[i].kind);
        TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[i].into);
        TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, s_frame.pass[i + 1U].kind);
    }

    /* Back at full opacity, the RGB565 one alone becomes one copy. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, n, (uint8_t)OPQ_FULL));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(4U, s_frame.count);
    copy_straight_is(1U, 92, 92, 92, 92, (int32_t)(2U * SIDE), (int32_t)(2U * SIDE));
    TEST_ASSERT_EQUAL_UINT8(1U, s_frame.pass[2].into);
    done(e, s);
}

TEST_CASE("an opaque picture scaled, wholly shown, is one copy at its scale at any scale", "[kode_stage]")
{
    kode_stages_t         *e  = NULL;
    kode_stage_t *const    s  = fresh_opaque(&e);
    uint32_t const         id = texture_of(e, SIDE, KSTAGE_FMT_RGB565);
    uint32_t const         n  = sprite_landed(s, id, 2.0f, 50, 60);
    kode_stage_dst_t const d  = dst_glass();

    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    copy_straight_is(1U, 50, 60, 50, 60, (int32_t)(2U * SIDE), (int32_t)(2U * SIDE));
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sy);
    TEST_ASSERT_EQUAL_UINT16(SIDE, s_frame.pass[1].from.w);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.pass[1].turns);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.pass[1].flags);
    TEST_ASSERT_EQUAL_UINT8(0U, s_frame.scratches);

    /* Three times. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 3.0f, 3.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(OPQ_THRICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(3U * SIDE, s_frame.pass[1].clip.w);

    /* One and a half, a scale of no whole step: wholly shown, still one copy. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.5f, 1.5f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(OPQ_ONE_HALF, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(OPQ_ONE_HALF, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_UINT16(OPQ_ONE_HALF, s_frame.pass[1].clip.h);
    done(e, s);
}

TEST_CASE("an opaque picture turned or mirrored is one copy that turns or mirrors it", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh_opaque(&e);
    uint32_t const         n = sprite(s, texture_wh(e, OPQ_W, OPQ_H, KSTAGE_FMT_RGB565), 100.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    /* Mirrored left for right at its own size. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, true, false));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_MIRROR_X, s_frame.pass[1].flags);
    TEST_ASSERT_EQUAL_UINT16(OPQ_W, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_UINT16(OPQ_H, s_frame.pass[1].clip.h);

    /* And a quarter clockwise: three counter-clockwise, the mirror top for
     * bottom after the turn, landed as tall as it was wide. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_turn(s, n, 90.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_UINT8(3U, s_frame.pass[1].turns);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_MIRROR_Y, s_frame.pass[1].flags);
    TEST_ASSERT_EQUAL_UINT16(OPQ_H, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_UINT16(OPQ_W, s_frame.pass[1].clip.h);
    TEST_ASSERT_EQUAL_UINT16(OPQ_W, s_frame.pass[1].from.w);

    /* Turned and twice the size: each scale on its source axis. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(2U * OPQ_H, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_UINT16(2U * OPQ_W, s_frame.pass[1].clip.h);
    done(e, s);
}

TEST_CASE("an opaque picture cut on a side at a whole scale is one copy when the cut is on a scaled pixel's edge",
          "[kode_stage]")
{
    kode_stages_t         *e  = NULL;
    kode_stage_t *const    s  = fresh_opaque(&e);
    uint32_t const         id = texture_of(e, SIDE, KSTAGE_FMT_RGB565);
    uint32_t const         n  = sprite_landed(s, id, 2.0f, -4, 100);
    int32_t const          lw = 2 * (int32_t)SIDE;
    kode_stage_dst_t const d  = dst_glass();

    /* Left: 4 landed columns off, two source columns. */
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    copy_straight_is(1U, -4, 100, 0, 100, lw - 4, lw);
    /* 3 off: half a scaled pixel would show; the two passes. */
    uint32_t m = sprite_swap(e, s, n, id, 2.0f, -3, 100);

    frame_ok(s, &d);
    through_scratch_is();

    /* Right. */
    m = sprite_swap(e, s, m, id, 2.0f, (int32_t)GLASS_W - lw + 4, 100);
    frame_ok(s, &d);
    copy_straight_is(1U, (int32_t)GLASS_W - lw + 4, 100, (int32_t)GLASS_W - lw + 4, 100, lw - 4, lw);
    m = sprite_swap(e, s, m, id, 2.0f, (int32_t)GLASS_W - lw + 3, 100);
    frame_ok(s, &d);
    through_scratch_is();

    /* Top. */
    m = sprite_swap(e, s, m, id, 2.0f, 100, -6);
    frame_ok(s, &d);
    copy_straight_is(1U, 100, -6, 100, 0, lw, lw - 6);
    m = sprite_swap(e, s, m, id, 2.0f, 100, -5);
    frame_ok(s, &d);
    through_scratch_is();

    /* Bottom. */
    m = sprite_swap(e, s, m, id, 2.0f, 100, (int32_t)GLASS_H - lw + 2);
    frame_ok(s, &d);
    copy_straight_is(1U, 100, (int32_t)GLASS_H - lw + 2, 100, (int32_t)GLASS_H - lw + 2, lw, lw - 2);
    m = sprite_swap(e, s, m, id, 2.0f, 100, (int32_t)GLASS_H - lw + 1);
    frame_ok(s, &d);
    through_scratch_is();

    /* Three times, 6 off the left: on an edge. 4 off: not. */
    m = sprite_swap(e, s, m, id, 3.0f, -6, 100);
    frame_ok(s, &d);
    copy_straight_is(1U, -6, 100, 0, 100, (3 * (int32_t)SIDE) - 6, 3 * (int32_t)SIDE);
    m = sprite_swap(e, s, m, id, 3.0f, -4, 100);
    frame_ok(s, &d);
    through_scratch_is();

    /* One and a half, cut anywhere: the two passes. */
    m = sprite_swap(e, s, m, id, 1.5f, -6, 100);
    frame_ok(s, &d);
    through_scratch_is();
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_remove(s, m));
    done(e, s);
}

TEST_CASE("an opaque picture mirrored at its own size and cut is one copy cut from its other end", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh_opaque(&e);
    uint32_t const         n = sprite(s, texture_of(e, SIDE, KSTAGE_FMT_RGB565), -3.0f, 100.0f);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_mirror(s, n, true, false));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    copy_straight_is(1U, -3, 100, 0, 100, (int32_t)SIDE - 3, (int32_t)SIDE);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_MIRROR_X, s_frame.pass[1].flags);
    done(e, s);
}

TEST_CASE("an opaque canvas scaled is one copy of its copy", "[kode_stage]")
{
    static uint16_t        pixels[4U * 3U];
    kode_stages_t         *e   = NULL;
    kode_stage_t *const    s   = fresh_opaque(&e);
    uint32_t const         can = node(s, KSTAGE_NODE_CANVAS, 60.0f, 70.0f);
    kstage_canvas_t        c   = { pixels, 4U, 3U, 4U, KSTAGE_FMT_RGB565, canvas_lock, NULL, NULL };
    kode_stage_dst_t const d   = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &c));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    copy_straight_is(1U, 60, 70, 60, 70, 4, 3);
    TEST_ASSERT_EQUAL_PTR(stage_support_block(s, can), s_frame.pass[1].src.px);

    /* Twice the size: one copy, 8 x 6. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, can, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, s_frame.pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_INTO_DST, s_frame.pass[1].into);
    TEST_ASSERT_EQUAL_UINT16(TWICE, s_frame.pass[1].sx);
    TEST_ASSERT_EQUAL_UINT16(8U, s_frame.pass[1].clip.w);
    TEST_ASSERT_EQUAL_UINT16(6U, s_frame.pass[1].clip.h);
    TEST_ASSERT_EQUAL_PTR(stage_support_block(s, can), s_frame.pass[1].src.px);
    done(e, s);
}

/** @brief The copies a frame makes straight into the stage. */
static uint32_t copies_into_stage(void)
{
    uint32_t n = 0U;

    for ( uint32_t i = 0U; i < (uint32_t)s_frame.count; i++ )
    {
        if ( (KDRV_COMPOSE_PASS_COPY == s_frame.pass[i].kind) && (KDRV_COMPOSE_INTO_DST == s_frame.pass[i].into) )
        {
            n++;
        }
    }
    return n;
}

TEST_CASE("opaque copies on: a picture copied straight covers its rows as its blend did", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh_opaque(&e);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    (void)solid(e, s, GLASS_W, 100U, 0.0f, 200.0f);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(1U, copies_into_stage());
    TEST_ASSERT_EQUAL_UINT32(GLASS_H - 100U, fill_rows(BLUE));
    all_decided();

    /* Covering the whole stage, no fill at all. */
    (void)solid(e, s, GLASS_W, GLASS_H, 0.0f, 0.0f);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(0U, fill_rows(BLUE));
    TEST_ASSERT_EQUAL_UINT16(2U, s_frame.count);
    all_decided();
    done(e, s);
}

TEST_CASE("opaque copies on: tiles copied straight cover their rows together, a gap of one row is filled",
          "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh_opaque(&e);
    kode_stage_dst_t const d = dst_glass();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    (void)solid(e, s, 205U, 100U, 0.0f, 0.0f);
    (void)solid(e, s, 205U, 100U, 205.0f, 0.0f);
    (void)solid(e, s, 205U, 100U, 0.0f, 101.0f);
    (void)solid(e, s, 205U, 100U, 205.0f, 101.0f);
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(4U, copies_into_stage());
    TEST_ASSERT_EQUAL_UINT32(1U + (GLASS_H - 201U), fill_rows(BLUE));
    all_decided();
    done(e, s);
}

TEST_CASE("opaque copies on: a picture cut by the stage's edge or a group's clip covers only what it shows",
          "[kode_stage]")
{
    kode_stages_t         *e  = NULL;
    kode_stage_t *const    s  = fresh_opaque(&e);
    kode_stage_dst_t const d  = dst_glass();
    uint32_t const         g  = node(s, KSTAGE_NODE_GROUP, 0.0f, 300.0f);
    uint32_t               in = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    (void)solid(e, s, GLASS_W, 100U, 0.0f, -50.0f);
    (void)solid(e, s, GLASS_W, 100U, 100.0f, 100.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_shape(s, g, 300.0f, 100.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_clip(s, g, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(s, KSTAGE_NODE_SPRITE, g, &in));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_texture(s, in, texture_wh(e, GLASS_W, 100U, WIDE_565), 0, 0));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(3U, copies_into_stage());
    /* Rows 0 to 50 covered, nothing else across the stage. */
    TEST_ASSERT_EQUAL_UINT32(GLASS_H - 50U, fill_rows(BLUE));
    all_decided();
    done(e, s);
}

TEST_CASE("opaque copies on: the race's ground at twice its size, copied straight, covers its rows", "[kode_stage]")
{
    static uint16_t        px[205U * 192U];
    kode_stages_t         *e   = NULL;
    kode_stage_t *const    s   = fresh_opaque(&e);
    kode_stage_dst_t const d   = dst_glass();
    uint32_t const         can = node(s, KSTAGE_NODE_CANVAS, 102.5f, 214.0f);
    kstage_canvas_t        c   = { px, 205U, 192U, 205U, KSTAGE_FMT_RGB565, canvas_lock, NULL, NULL };

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_canvas(s, can, &c));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, can, 2.0f, 2.0f));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(1U, copies_into_stage());
    /* Landed from row 118 to the foot: only rows 0 to 118 are the background's. */
    TEST_ASSERT_EQUAL_UINT32(118U, fill_rows(BLUE));
    all_decided();
    done(e, s);
}

TEST_CASE("opaque copies on: opacity 254 keeps the blend and the fill under it", "[kode_stage]")
{
    kode_stages_t         *e = NULL;
    kode_stage_t *const    s = fresh_opaque(&e);
    kode_stage_dst_t const d = dst_glass();
    uint32_t const         a = solid(e, s, GLASS_W, 100U, 0.0f, 0.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, BLUE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_opacity(s, a, (uint8_t)OPA_254));
    frame_ok(s, &d);
    TEST_ASSERT_EQUAL_UINT32(0U, copies_into_stage());
    TEST_ASSERT_EQUAL_UINT32(GLASS_H, fill_rows(BLUE));
    all_decided();
    done(e, s);
}
