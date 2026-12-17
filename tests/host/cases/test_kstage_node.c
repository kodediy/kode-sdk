/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_node.c
 * @brief The stage's nodes: draw order, parents, handles, boxes, the hit test
 *        and the changed flag.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "unity.h"

#include "fakes.h"
#include "khal_system.h"
#include "kstage_item.h"
#include "kstage_node.h"
#include "kstage_px.h"

#define STAGE_W    100U  /**< The stage's width. */
#define STAGE_H    80U   /**< The stage's height. */
#define TEX_W      4U    /**< A small texture's width. */
#define TEX_H      3U    /**< A small texture's height. */
#define TEX_ALIGN  4U    /**< Alignment asked of the fake PSRAM. */
#define EPS        0.001f /**< How near two floats must be. */

/** @brief The texture table, off the stack: it is several kilobytes. */
static kstage_tex_table_t s_tex;

/** @brief A fresh stage of STAGE_W x STAGE_H, a fresh table and a fresh PSRAM count. */
static kstage_t *stage_fresh(void)
{
    kstage_tex_init(&s_tex);
    fake_psram_reset();
    kstage_t *const s = kstage_create(STAGE_W, STAGE_H);
    TEST_ASSERT_NOT_NULL(s);
    return s;
}

/** @brief Add a node of a kind under a parent, asserting it fits. */
static uint32_t add(kstage_t *s, kstage_kind_t kind, uint32_t parent)
{
    uint32_t n = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, kind, parent, &n));
    TEST_ASSERT_NOT_EQUAL(KSTAGE_NODE_NONE, n);
    return n;
}

/** @brief A rectangle at (x, y) of w x h on the stage. */
static uint32_t rect(kstage_t *s, float x, float y, float w, float h)
{
    const uint32_t n = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, n, x, y));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, w, h));
    return n;
}

/** @brief A texture of TEX_W x TEX_H in a format, one reference held. */
static uint32_t texture(kstage_fmt_t fmt)
{
    uint32_t id = KSTAGE_TEX_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_tex, NULL,
                                              khal_alloc_psram(TEX_ALIGN, (size_t)TEX_W * TEX_H *
                                                                              KSTAGE_BGRA_BYTES),
                                              TEX_W, TEX_H, fmt, &id));
    return id;
}

/** @brief Assert a node's box. */
static void box_is(const kstage_t *s, uint32_t n, float x, float y, float w, float h)
{
    kstage_box_t b;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(s, n, &b));
    TEST_ASSERT_FLOAT_WITHIN(EPS, x, b.x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, y, b.y);
    TEST_ASSERT_FLOAT_WITHIN(EPS, w, b.w);
    TEST_ASSERT_FLOAT_WITHIN(EPS, h, b.h);
}

TEST_CASE("a stage is one PSRAM block of a size in range, freed by its delete", "[kstage_node]")
{
    kstage_tex_init(&s_tex);
    fake_psram_reset();
    TEST_ASSERT_NULL(kstage_create(0U, STAGE_H));
    TEST_ASSERT_NULL(kstage_create(STAGE_W, 0U));
    TEST_ASSERT_NULL(kstage_create(KSTAGE_SIDE_MAX + 1U, STAGE_H));
    fake_psram_refuse(1U);
    TEST_ASSERT_NULL(kstage_create(STAGE_W, STAGE_H));

    kstage_t *const s = kstage_create(STAGE_W, STAGE_H);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT32(STAGE_W, s->w);
    TEST_ASSERT_EQUAL_UINT32(STAGE_H, s->h);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_RGB_BLACK, s->bg_rgb);
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL_UINT32(0U, kstage_count(s));

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_set_size(s, 0U, STAGE_H));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_set_size(s, STAGE_W, KSTAGE_SIDE_MAX + 1U));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_size(s, STAGE_W / 2U, STAGE_H / 2U));
    TEST_ASSERT_EQUAL_UINT32(STAGE_W / 2U, s->w);

    /* The sprites' textures and the background's go with it. */
    const uint32_t sp = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t sm = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sp, texture(KSTAGE_FMT_BGRA8888), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sm, texture(KSTAGE_FMT_A8), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_tex(s, &s_tex, texture(KSTAGE_FMT_RGB565)));
    kstage_delete(s, &s_tex);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
    kstage_delete(NULL, &s_tex);
}

TEST_CASE("nodes draw by layer, and in the order made within a layer", "[kstage_node]")
{
    kstage_t *const s = stage_fresh();
    const uint32_t  a = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const uint32_t  b = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const uint32_t  c = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);

    TEST_ASSERT_EQUAL_UINT32(3U, kstage_count(s));
    TEST_ASSERT_EQUAL_UINT32(a, kstage_node_at(s, 0U));
    TEST_ASSERT_EQUAL_UINT32(b, kstage_node_at(s, 1U));
    TEST_ASSERT_EQUAL_UINT32(c, kstage_node_at(s, 2U));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_node_at(s, 3U));

    /* b in front. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, b, 1));
    const uint32_t d = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    TEST_ASSERT_EQUAL_UINT32(a, kstage_node_at(s, 0U));
    TEST_ASSERT_EQUAL_UINT32(c, kstage_node_at(s, 1U));
    TEST_ASSERT_EQUAL_UINT32(d, kstage_node_at(s, 2U));
    TEST_ASSERT_EQUAL_UINT32(b, kstage_node_at(s, 3U));

    /* Back on layer 0, b goes back between a and c: made second. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, b, 0));
    TEST_ASSERT_EQUAL_UINT32(a, kstage_node_at(s, 0U));
    TEST_ASSERT_EQUAL_UINT32(b, kstage_node_at(s, 1U));
    TEST_ASSERT_EQUAL_UINT32(c, kstage_node_at(s, 2U));
    TEST_ASSERT_EQUAL_UINT32(d, kstage_node_at(s, 3U));

    /* A negative layer goes behind; a removal closes the gap. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, d, -1));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, b));
    TEST_ASSERT_EQUAL_UINT32(3U, kstage_count(s));
    TEST_ASSERT_EQUAL_UINT32(d, kstage_node_at(s, 0U));
    TEST_ASSERT_EQUAL_UINT32(a, kstage_node_at(s, 1U));
    TEST_ASSERT_EQUAL_UINT32(c, kstage_node_at(s, 2U));

    /* The count of making runs out: the nodes are numbered again, in order. */
    s->made = UINT32_MAX - 1U;
    const uint32_t e = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const uint32_t f = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    TEST_ASSERT_EQUAL_UINT32(5U, s->made);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, e, -1));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, a, 1));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, a, 0));
    TEST_ASSERT_EQUAL_UINT32(d, kstage_node_at(s, 0U));
    TEST_ASSERT_EQUAL_UINT32(e, kstage_node_at(s, 1U));
    TEST_ASSERT_EQUAL_UINT32(a, kstage_node_at(s, 2U));
    TEST_ASSERT_EQUAL_UINT32(c, kstage_node_at(s, 3U));
    TEST_ASSERT_EQUAL_UINT32(f, kstage_node_at(s, 4U));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a child follows its parent's position and visibility, not its scale", "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  parent = rect(s, 10.0f, 20.0f, 4.0f, 4.0f);
    const uint32_t  group  = add(s, KSTAGE_NODE_GROUP, parent);
    const uint32_t  child  = add(s, KSTAGE_NODE_RECT, group);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, group, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, child, 1.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, child, 2.0f, 2.0f));
    box_is(s, child, 12.0f, 23.0f, 2.0f, 2.0f);
    box_is(s, group, 11.0f, 21.0f, 0.0f, 0.0f);

    /* The parent's scale, turn and opacity stay its own. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, parent, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, parent, 90.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, parent, 0U));
    box_is(s, child, 12.0f, 23.0f, 2.0f, 2.0f);
    box_is(s, parent, 8.0f, 18.0f, 8.0f, 8.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, parent, 30.0f, 40.0f));
    box_is(s, child, 32.0f, 43.0f, 2.0f, 2.0f);

    /* Hidden with its parent's parent, its own flag untouched. */
    TEST_ASSERT_TRUE(kstage_node_shown(s, child));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, parent, false));
    TEST_ASSERT_FALSE(kstage_node_shown(s, child));
    TEST_ASSERT_TRUE(kstage_node_get(s, child)->visible);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, parent, true));
    TEST_ASSERT_TRUE(kstage_node_shown(s, child));

    /* Under the stage again: its position counts from the stage's corner. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_parent(s, child, KSTAGE_NODE_NONE));
    box_is(s, child, 1.0f, 2.0f, 2.0f, 2.0f);
    kstage_delete(s, &s_tex);
}

TEST_CASE("a node cannot be its own parent or its descendant's child", "[kstage_node]")
{
    kstage_t *const s = stage_fresh();
    const uint32_t  a = add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);
    const uint32_t  b = add(s, KSTAGE_NODE_GROUP, a);
    const uint32_t  c = add(s, KSTAGE_NODE_SPRITE, b);
    const uint32_t  x = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_parent(s, a, a));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_parent(s, a, b));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_parent(s, a, c));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_node_get(s, a)->parent);

    /* Any node may be a parent, a shape included. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_parent(s, a, x));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_parent(s, c, a));
    TEST_ASSERT_EQUAL_UINT32(a, kstage_node_get(s, c)->parent);

    /* A parent that names nothing is refused, at the add as at the move. */
    uint32_t n = 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_add(s, KSTAGE_NODE_RECT, 0xFFFFU, &n));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, n);
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_parent(s, b, 0xFFFFU));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_add(s, KSTAGE_NODE_KIND_COUNT, KSTAGE_NODE_NONE, &n));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a stage holds KSTAGE_NODES_MAX nodes and refuses one more", "[kstage_node]")
{
    kstage_t *const s     = stage_fresh();
    uint32_t        first = KSTAGE_NODE_NONE;
    uint32_t        n     = KSTAGE_NODE_NONE;

    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        n = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
        if ( 0U == i )
        {
            first = n;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODES_MAX, kstage_count(s));
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kstage_node_add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE, &n));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, n);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, first));
    n = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    TEST_ASSERT_EQUAL_UINT32(n, kstage_node_at(s, KSTAGE_NODES_MAX - 1U));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a removed node's handle names nothing, its place taken again or not", "[kstage_node]")
{
    kstage_t *const s     = stage_fresh();
    const uint32_t  top   = add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);
    const uint32_t  mid   = add(s, KSTAGE_NODE_SPRITE, top);
    const uint32_t  leaf  = add(s, KSTAGE_NODE_SPRITE, mid);
    const uint32_t  other = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  shared = texture(KSTAGE_FMT_BGRA8888);
    kstage_box_t    b;

    /* Two sprites show one texture: two references. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, mid, shared, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(&s_tex, shared));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, other, shared, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, leaf, texture(KSTAGE_FMT_A8), 0, 0));
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_tex_get(&s_tex, shared)->refs);

    /* The top goes, and the whole branch with it. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, top));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_count(s));
    TEST_ASSERT_NULL(kstage_node_get(s, top));
    TEST_ASSERT_NULL(kstage_node_get(s, mid));
    TEST_ASSERT_NULL(kstage_node_get(s, leaf));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(&s_tex, shared)->refs);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count()); /* The leaf's texture. */

    /* Every call refuses the stale handles. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_remove(s, &s_tex, mid));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_pos(s, mid, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_visible(s, mid, false));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_layer(s, mid, 1));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_parent(s, mid, KSTAGE_NODE_NONE));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_parent(s, other, mid));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_scale(s, mid, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mirror(s, mid, true, true));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_turn(s, mid, 90.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_opacity(s, mid, 1U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_rgb(s, mid, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_box(s, mid, &b));
    TEST_ASSERT_FALSE(kstage_node_shown(s, mid));

    /* A refused texture is given back: the caller handed its reference over. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(&s_tex, shared));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_texture(s, &s_tex, mid, shared, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(&s_tex, shared)->refs);

    /* The places are taken again; the old handles still name nothing. */
    const uint32_t again1 = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const uint32_t again2 = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const uint32_t again3 = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    TEST_ASSERT_NOT_EQUAL(top, again1);
    TEST_ASSERT_NOT_EQUAL(mid, again2);
    TEST_ASSERT_NOT_EQUAL(leaf, again3);
    TEST_ASSERT_NULL(kstage_node_get(s, top));
    TEST_ASSERT_NULL(kstage_node_get(s, mid));
    TEST_ASSERT_NULL(kstage_node_get(s, leaf));
    TEST_ASSERT_EQUAL_UINT32(4U, kstage_count(s));

    kstage_delete(s, &s_tex);
    TEST_ASSERT_NULL(kstage_tex_get(&s_tex, shared));
}

TEST_CASE("a node's kind decides which sizes and textures it takes", "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  sprite = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  label  = add(s, KSTAGE_NODE_LABEL, KSTAGE_NODE_NONE);
    const uint32_t  circle = add(s, KSTAGE_NODE_CIRCLE, KSTAGE_NODE_NONE);
    const uint32_t  canvas = add(s, KSTAGE_NODE_CANVAS, KSTAGE_NODE_NONE);
    const uint32_t  r      = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    uint16_t        px[TEX_W * TEX_H] = { 0U };
    kstage_canvas_t c = { px, TEX_W, TEX_H, TEX_W, KSTAGE_FMT_RGB565, NULL, NULL, NULL };

    /* A sprite takes its texture's size; a label none. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sprite, texture(KSTAGE_FMT_RGB565), 0, 0));
    box_is(s, sprite, 0.0f, 0.0f, (float)TEX_W, (float)TEX_H);
    const unsigned freed = fake_psram_free_count();
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_texture(s, &s_tex, label, texture(KSTAGE_FMT_BGRA8888), 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_texture(s, &s_tex, r, texture(KSTAGE_FMT_A8), 0, 0));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_texture(s, &s_tex, sprite, KSTAGE_TEX_NONE, 0, 0));

    /* A texture replaced gives its reference back. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sprite, texture(KSTAGE_FMT_A8), 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 3U, fake_psram_free_count());

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, circle, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, r, -1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, r, NAN, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, sprite, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, circle, -1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, circle, INFINITY));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_pos(s, r, INFINITY, 0.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_scale(s, r, NAN, NAN));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_turn(s, r, -INFINITY));

    /* A canvas takes pixels it can read. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_canvas(s, r, &c));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_redraw(s, r));
    c.stride = TEX_W - 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_canvas(s, canvas, &c));
    c.stride = TEX_W;
    c.px     = NULL;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_canvas(s, canvas, &c));
    c.px = px;
    c.w  = 0U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_canvas(s, canvas, &c));
    c.w = TEX_W;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_canvas(s, canvas, &c));
    box_is(s, canvas, 0.0f, 0.0f, (float)TEX_W, (float)TEX_H);

    /* A circle's position is its centre. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, circle, 50.0f, 40.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, circle, 10.0f));
    box_is(s, circle, 40.0f, 30.0f, 20.0f, 20.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, circle, 0.5f, 0.5f));
    box_is(s, circle, 45.0f, 35.0f, 10.0f, 10.0f);
    kstage_delete(s, &s_tex);
}

#define OFS_X (-2) /**< A label's mask that starts left of its position. */
#define OFS_Y (-1) /**< And above it. */

/** @brief Coverage of a small label's mask, TEX_W by TEX_H. */
static uint8_t s_small[TEX_W * TEX_H];

TEST_CASE("a label's offset moves its mask alone: box, walk and hit follow it, the children do not", "[kstage_node]")
{
    kstage_t *const     s     = stage_fresh();
    const uint32_t      label = add(s, KSTAGE_NODE_LABEL, KSTAGE_NODE_NONE);
    const uint32_t      child = add(s, KSTAGE_NODE_RECT, label);
    kstage_mask_t const m     = { s_small, TEX_W, TEX_H, TEX_W };
    uint32_t            at    = KSTAGE_ITEM_START;
    kstage_item_t       item;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, label, 20.0f, 30.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, child, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, child, 2.0f, 2.0f));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, OFS_X, OFS_Y));
    TEST_ASSERT_TRUE(kstage_changed(s));

    /* The node stays where it was put, its mask 2 left and 1 up; the child counts from the node. */
    TEST_ASSERT_EQUAL_FLOAT(20.0f, kstage_node_get(s, label)->x);
    TEST_ASSERT_EQUAL_FLOAT(30.0f, kstage_node_get(s, label)->y);
    box_is(s, label, 18.0f, 29.0f, (float)TEX_W, (float)TEX_H);
    box_is(s, child, 21.0f, 31.0f, 2.0f, 2.0f);
    TEST_ASSERT_EQUAL_UINT32(label, kstage_hit(s, &s_tex, 18.0f, 29.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 17.9f, 29.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 18.0f, 28.9f));
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));   /* the background */
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));   /* the label */
    TEST_ASSERT_EQUAL_UINT32(label, item.node);
    TEST_ASSERT_EQUAL_INT32(18, item.to.x);
    TEST_ASSERT_EQUAL_INT32(29, item.to.y);

    /* Scaled and turned about its mask's centre, (20, 30.5). */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, label, 2.0f, 2.0f));
    box_is(s, label, 16.0f, 27.5f, 8.0f, 6.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, label, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, label, 90.0f));
    box_is(s, label, 18.5f, 28.5f, 3.0f, 4.0f);
    box_is(s, child, 21.0f, 31.0f, 2.0f, 2.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, label, 0.0f));

    /* The same mask at another offset is a change; no mask puts the offset back to 0. */
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, 0, 0));
    TEST_ASSERT_TRUE(kstage_changed(s));
    box_is(s, label, 20.0f, 30.0f, (float)TEX_W, (float)TEX_H);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, OFS_X, OFS_Y));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, NULL, OFS_X, OFS_Y));
    TEST_ASSERT_EQUAL_INT32(0, kstage_node_get(s, label)->ox);
    TEST_ASSERT_EQUAL_INT32(0, kstage_node_get(s, label)->oy);
    box_is(s, child, 21.0f, 31.0f, 2.0f, 2.0f);
    kstage_delete(s, &s_tex);
}

TEST_CASE("scale and turn keep a node's centre still; a turn is the nearest quarter", "[kstage_node]")
{
    kstage_t *const s = stage_fresh();
    const uint32_t  r = rect(s, 0.0f, 0.0f, 10.0f, 4.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 2.0f, 2.0f));
    box_is(s, r, -5.0f, -2.0f, 20.0f, 8.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, r, 90.0f));
    box_is(s, r, 3.0f, -3.0f, 4.0f, 10.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, r, 180.0f));
    box_is(s, r, 0.0f, 0.0f, 10.0f, 4.0f);

    /* Scale 0 or below covers nothing, at the centre. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 0.0f, 0.0f));
    box_is(s, r, 5.0f, 2.0f, 0.0f, 0.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, -3.0f, -3.0f));
    box_is(s, r, 5.0f, 2.0f, 0.0f, 0.0f);

    TEST_ASSERT_EQUAL_UINT8(0U, kstage_quarters(0.0f));
    TEST_ASSERT_EQUAL_UINT8(0U, kstage_quarters(44.0f));
    TEST_ASSERT_EQUAL_UINT8(1U, kstage_quarters(46.0f));
    TEST_ASSERT_EQUAL_UINT8(1U, kstage_quarters(90.0f));
    TEST_ASSERT_EQUAL_UINT8(2U, kstage_quarters(181.0f));
    TEST_ASSERT_EQUAL_UINT8(3U, kstage_quarters(270.0f));
    TEST_ASSERT_EQUAL_UINT8(3U, kstage_quarters(-90.0f));
    TEST_ASSERT_EQUAL_UINT8(0U, kstage_quarters(359.0f));
    TEST_ASSERT_EQUAL_UINT8(0U, kstage_quarters(720.0f));
    TEST_ASSERT_EQUAL_UINT8(1U, kstage_quarters(-630.0f));
    TEST_ASSERT_EQUAL_UINT8(0U, kstage_quarters(NAN));
    TEST_ASSERT_TRUE(KSTAGE_TURNS > kstage_quarters(1.0e30f));

    /* A line turns and mirrors about its centre. */
    const uint32_t ln = add(s, KSTAGE_NODE_LINE, KSTAGE_NODE_NONE);
    kstage_ends_t  e;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 4.0f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, ln, 90.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_ends(s, ln, &e));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 12.0f, e.x0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 8.0f, e.y0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 12.0f, e.x1);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 12.0f, e.y1);
    box_is(s, ln, 12.0f, 8.0f, 0.0f, 4.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, ln, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mirror(s, ln, true, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_ends(s, ln, &e));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 14.0f, e.x0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 10.0f, e.x1);
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_ends(s, r, &e));
    kstage_delete(s, &s_tex);
}

TEST_CASE("two scales stretch a node in its own axes before its turn", "[kstage_node]")
{
    kstage_t *const s  = stage_fresh();
    const uint32_t  r  = rect(s, 0.0f, 0.0f, 10.0f, 4.0f);
    const uint32_t  c  = add(s, KSTAGE_NODE_CIRCLE, KSTAGE_NODE_NONE);
    const uint32_t  sp = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  ln = add(s, KSTAGE_NODE_LINE, KSTAGE_NODE_NONE);
    kstage_ends_t   e;

    /* Twice across, once down, about the centre (5, 2); a quarter turn swaps the stretched sides. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 2.0f, 1.0f));
    box_is(s, r, -5.0f, 0.0f, 20.0f, 4.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, r, 90.0f));
    box_is(s, r, 3.0f, -8.0f, 4.0f, 20.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, r, 0.0f));

    /* 0 on either axis covers nothing; a scale that is no number is refused. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 0.0f, 2.0f));
    box_is(s, r, 5.0f, 2.0f, 0.0f, 0.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 2.0f, -1.0f));
    box_is(s, r, 5.0f, 2.0f, 0.0f, 0.0f);
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_scale(s, r, 1.0f, NAN));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_scale(s, r, INFINITY, 1.0f));
    box_is(s, r, 5.0f, 2.0f, 0.0f, 0.0f);

    /* A circle of radius 10 at (50, 40), twice across and half down: an
     * ellipse 40 x 10, upright after a quarter turn. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, c, 50.0f, 40.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, c, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, c, 2.0f, 0.5f));
    box_is(s, c, 30.0f, 35.0f, 40.0f, 10.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, c, 270.0f));
    box_is(s, c, 45.0f, 20.0f, 10.0f, 40.0f);

    /* A 4 x 3 sprite twice across. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sp, texture(KSTAGE_FMT_BGRA8888), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 2.0f, 1.0f));
    box_is(s, sp, -2.0f, 0.0f, 8.0f, 3.0f);

    /* A line's run across takes the scale across, its run down the scale
     * down, before the mirror and the turn: 4 x 2 from (10, 10), centre
     * (12, 11), stretched to 8 x 6. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 4.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, ln, 2.0f, 3.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_ends(s, ln, &e));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 8.0f, e.x0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 8.0f, e.y0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 16.0f, e.x1);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 14.0f, e.y1);
    /* A quarter clockwise: the half-run (4, 3) becomes (-3, 4). */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, ln, 90.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_ends(s, ln, &e));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 15.0f, e.x0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 7.0f, e.y0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 9.0f, e.x1);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 15.0f, e.y1);
    /* Mirrored left for right, then turned: (-4, 3) becomes (-3, -4). */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mirror(s, ln, true, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_ends(s, ln, &e));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 15.0f, e.x0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 15.0f, e.y0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 9.0f, e.x1);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 7.0f, e.y1);
    /* 0 down: both ends at the centre. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, ln, 2.0f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_ends(s, ln, &e));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 12.0f, e.x0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 11.0f, e.y0);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 12.0f, e.x1);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 11.0f, e.y1);
    kstage_delete(s, &s_tex);
}

TEST_CASE("the hit test finds a sprite twice as wide as it is scaled down", "[kstage_node]")
{
    kstage_t *const s  = stage_fresh();
    const uint32_t  sp = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);

    /* 4 x 3 at (20, 20), twice across: the box (18, 20) to (26, 23). */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sp, texture(KSTAGE_FMT_BGRA8888), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, sp, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sp, 2.0f, 1.0f));
    TEST_ASSERT_EQUAL_UINT32(sp, kstage_hit(s, &s_tex, 18.0f, 21.0f));
    TEST_ASSERT_EQUAL_UINT32(sp, kstage_hit(s, &s_tex, 25.9f, 22.9f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 17.9f, 21.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 26.0f, 21.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 22.0f, 23.0f));
    /* The same sprite turned a quarter: 3 across, 8 down about (22, 21.5). */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, sp, 90.0f));
    TEST_ASSERT_EQUAL_UINT32(sp, kstage_hit(s, &s_tex, 22.0f, 24.5f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 19.0f, 21.5f));
    kstage_delete(s, &s_tex);
}

TEST_CASE("the hit test finds the front-most shown node under a point on the stage", "[kstage_node]")
{
    kstage_t *const s     = stage_fresh();
    const uint32_t  back  = rect(s, 10.0f, 10.0f, 20.0f, 20.0f);
    const uint32_t  front = rect(s, 15.0f, 15.0f, 10.0f, 10.0f);
    const uint32_t  group = add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);
    const uint32_t  edge  = rect(s, 90.0f, 70.0f, 20.0f, 20.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, group, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL_UINT32(front, kstage_hit(s, &s_tex, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 12.0f, 12.0f));
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 30.0f, 30.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 5.0f, 5.0f));

    /* Layer beats making; hidden is never found. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, back, 1));
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, back, false));
    TEST_ASSERT_EQUAL_UINT32(front, kstage_hit(s, &s_tex, 20.0f, 20.0f));

    /* A node partly off the stage is found on it, never off it. */
    TEST_ASSERT_EQUAL_UINT32(edge, kstage_hit(s, &s_tex, 95.0f, 75.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 100.0f, 75.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 95.0f, 80.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, -1.0f, 12.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, NAN, 12.0f));

    /* Scaled to nothing, nothing is found. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, front, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(NULL, &s_tex, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, NULL, 12.0f, 12.0f));
    kstage_delete(s, &s_tex);
}

TEST_CASE("the hit test never finds a line, and finds what lies under it", "[kstage_node]")
{
    kstage_t *const s    = stage_fresh();
    const uint32_t  back = rect(s, 0.0f, 0.0f, 40.0f, 40.0f);
    const uint32_t  ln   = add(s, KSTAGE_NODE_LINE, KSTAGE_NODE_NONE);

    /* Across from (5, 10.5) to (35, 10.5): drawn, yet never found. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, ln, 5.0f, 10.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, ln, 30.0f, 0.0f));
    TEST_ASSERT_EQUAL_UINT32(back, kstage_hit(s, &s_tex, 20.0f, 10.5f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, back, false));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 20.0f, 10.5f));
    kstage_delete(s, &s_tex);
}

TEST_CASE("the hit test finds a node in the whole pixels the walk draws it in", "[kstage_node]")
{
    kstage_t *const s  = stage_fresh();
    const uint32_t  r  = rect(s, 0.3f, 0.0f, 2.4f, 4.0f);
    uint32_t        at = KSTAGE_ITEM_START;
    kstage_item_t   item;

    /* Columns 0 and 1 are drawn; column 2 holds 0.7 of a pixel's width and is not. */
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));   /* the background */
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));
    TEST_ASSERT_EQUAL_UINT32(r, item.node);
    TEST_ASSERT_EQUAL_INT32(0, item.to.x);
    TEST_ASSERT_EQUAL_INT32(2, item.to.w);
    TEST_ASSERT_EQUAL_UINT32(r, kstage_hit(s, &s_tex, 0.1f, 1.0f));
    TEST_ASSERT_EQUAL_UINT32(r, kstage_hit(s, &s_tex, 1.9f, 1.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 2.5f, 1.0f));

    /* At opacity 0 the walk leaves it out, and the hit finds it where the walk would land it. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, r, 0U));
    TEST_ASSERT_EQUAL_UINT32(r, kstage_hit(s, &s_tex, 1.9f, 1.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 2.5f, 1.0f));
    at = KSTAGE_ITEM_START;
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));   /* the background */
    TEST_ASSERT_FALSE(kstage_item_next(s, &s_tex, &at, &item));

    /* Hidden, it is not found. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, r, false));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 1.0f, 1.0f));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a rectangle at opacity 0 over a sprite takes the touch while its layer is above", "[kstage_node]")
{
    kstage_t *const s  = stage_fresh();
    const uint32_t  r  = rect(s, 0.0f, 0.0f, (float)TEX_W, (float)TEX_H);
    const uint32_t  sp = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sp, texture(KSTAGE_FMT_BGRA8888), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, r, 0U));

    /* The same layer: the sprite, made after it, is in front. */
    TEST_ASSERT_EQUAL_UINT32(sp, kstage_hit(s, &s_tex, 1.0f, 1.0f));

    /* A layer above: the clear rectangle takes it. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, r, 1));
    TEST_ASSERT_EQUAL_UINT32(r, kstage_hit(s, &s_tex, 1.0f, 1.0f));

    /* Hidden, it passes it to the sprite. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, r, false));
    TEST_ASSERT_EQUAL_UINT32(sp, kstage_hit(s, &s_tex, 1.0f, 1.0f));
    kstage_delete(s, &s_tex);
}

TEST_CASE("the changed flag rises with what is drawn and nothing else", "[kstage_node]")
{
    kstage_t *const s = stage_fresh();
    const uint32_t  r = rect(s, 1.0f, 2.0f, 3.0f, 4.0f);
    const uint32_t  c = add(s, KSTAGE_NODE_CANVAS, KSTAGE_NODE_NONE);

    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_FALSE(kstage_changed(s));

    /* The same value again, a refusal, or a read: nothing changed. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, r, 1.0f, 2.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, r, 3.0f, 4.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_visible(s, r, true));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_layer(s, r, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, r, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_opacity(s, r, KSTAGE_OPAQUE));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_rgb(s, r, KSTAGE_RGB_WHITE));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_size(s, STAGE_W, STAGE_H));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_rgb(s, KSTAGE_RGB_BLACK));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, r, -1.0f, 4.0f));
    (void)kstage_hit(s, &s_tex, 2.0f, 3.0f);
    TEST_ASSERT_FALSE(kstage_changed(s));

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, r, 1.5f, 2.0f));
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_turn(s, r, 10.0f));
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_redraw(s, c));
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_size(s, STAGE_W, STAGE_H - 1U));
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_bg_rgb(s, 0x123456U));
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    (void)add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, r));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_FALSE(kstage_changed(NULL));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a handle stays stale however often its place is used again", "[kstage_node]")
{
    /* 255 places held: the one left free is taken by every add, far past the
     * 65,536 uses a 16-bit generation would hold. */
    const uint32_t  churn = 70000U;
    kstage_t *const s     = stage_fresh();

    for ( uint32_t i = 0U; i < (KSTAGE_NODES_MAX - 1U); i++ )
    {
        (void)add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);
    }
    const uint32_t             first = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const kstage_node_t *const place = kstage_node_get(s, first);
    uint32_t                   n     = first;

    for ( uint32_t i = 0U; i < churn; i++ )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, n));
        n = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
        TEST_ASSERT_TRUE(place == kstage_node_get(s, n));
        TEST_ASSERT_NULL(kstage_node_get(s, first));
    }
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_pos(s, first, 1.0f, 1.0f));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a freed place is taken again only after the places freed before it", "[kstage_node]")
{
    kstage_t *const            s     = stage_fresh();
    const uint32_t             a     = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const kstage_node_t *const place = kstage_node_get(s, a);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, a));
    for ( uint32_t i = 0U; i < (KSTAGE_NODES_MAX - 1U); i++ )
    {
        const uint32_t b = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);

        TEST_ASSERT_TRUE(place != kstage_node_get(s, b));
    }
    TEST_ASSERT_TRUE(place == kstage_node_get(s, add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE)));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a place's generation runs to its last value and starts again at 0", "[kstage_node]")
{
    /* The last generation as kstage_node.c lays a handle out: 23 bits above
     * the place's 9. A case cannot reuse one place 2^23 times in reasonable
     * time, so it writes the place's generation in the stage's struct, the
     * one write here that does not go through a call. */
    const uint32_t  gen_top = UINT32_MAX >> 9U;
    kstage_t *const s       = stage_fresh();
    const uint32_t  first   = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    const size_t    at      = (size_t)(kstage_node_get(s, first) - &s->node[0]);

    for ( uint32_t i = 0U; i < (KSTAGE_NODES_MAX - 1U); i++ )
    {
        (void)add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);
    }
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, first));
    s->node[at].gen = gen_top;

    const uint32_t top = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    TEST_ASSERT_EQUAL_UINT32(gen_top, kstage_node_get(s, top)->gen);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, top));
    TEST_ASSERT_EQUAL_UINT32(0U, s->node[at].gen);

    /* Back at 0, the place answers to its first handle again: the limit of a
     * stale handle, 2^23 reuses of one place. */
    const uint32_t again = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    TEST_ASSERT_EQUAL_UINT32(first, again);
    TEST_ASSERT_NULL(kstage_node_get(s, top));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a texture shown on two stages stays until the last node goes", "[kstage_node]")
{
    kstage_t *const one    = stage_fresh();
    kstage_t *const two    = kstage_create(STAGE_W, STAGE_H);
    const uint32_t  shared = texture(KSTAGE_FMT_BGRA8888);
    const uint32_t  a      = add(one, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  b      = add(two, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);

    TEST_ASSERT_NOT_NULL(two);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(one, &s_tex, a, shared, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(&s_tex, shared));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(two, &s_tex, b, shared, 0, 0));

    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(one, &s_tex));
    TEST_ASSERT_NOT_NULL(kstage_tex_get(&s_tex, shared));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(&s_tex, shared)->refs);
    TEST_ASSERT_EQUAL_UINT32(shared, kstage_node_get(two, b)->tex);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(two, &s_tex, b));
    TEST_ASSERT_NULL(kstage_tex_get(&s_tex, shared));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(two, &s_tex));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a stage is not deleted without its table, nor given a mask as background", "[kstage_node]")
{
    kstage_t *const s  = stage_fresh();
    const uint32_t  sp = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  id = texture(KSTAGE_FMT_RGB565);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sp, id, 0, 0));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_delete(s, NULL));
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_count(s));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_delete(NULL, &s_tex));

    /* A mask draws in the background's own colour: refused, its reference given back. */
    const uint32_t mask = texture(KSTAGE_FMT_A8);
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_set_bg_tex(s, &s_tex, mask));
    TEST_ASSERT_NULL(kstage_tex_get(&s_tex, mask));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, s->bg_tex);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a rectangle and a circle take a radius; a sprite, a label, a line, a canvas and a group refuse it",
          "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  r      = rect(s, 10.0f, 10.0f, 20.0f, 8.0f);
    const uint32_t  circle = add(s, KSTAGE_NODE_CIRCLE, KSTAGE_NODE_NONE);
    const uint32_t  sprite = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  label  = add(s, KSTAGE_NODE_LABEL, KSTAGE_NODE_NONE);
    const uint32_t  line   = add(s, KSTAGE_NODE_LINE, KSTAGE_NODE_NONE);
    const uint32_t  canvas = add(s, KSTAGE_NODE_CANVAS, KSTAGE_NODE_NONE);
    const uint32_t  group  = add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);

    /* A rectangle keeps its radius as asked, past half its shorter side too:
     * the walk clamps it. Its box does not move. */
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, r, 100.0f));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL_FLOAT(100.0f, kstage_node_get(s, r)->r);
    box_is(s, r, 10.0f, 10.0f, 20.0f, 8.0f);
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, r, 100.0f));
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, r, 0.0f));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kstage_node_get(s, r)->r);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, circle, 3.0f));
    TEST_ASSERT_EQUAL_FLOAT(3.0f, kstage_node_get(s, circle)->r);

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, sprite, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, label, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, line, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, canvas, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, group, 1.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(NULL, r, 1.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a negative or non-finite radius is refused and the old one kept", "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  r      = rect(s, 0.0f, 0.0f, 20.0f, 8.0f);
    const uint32_t  circle = add(s, KSTAGE_NODE_CIRCLE, KSTAGE_NODE_NONE);
    const uint32_t  both[] = { r, circle };

    for ( uint32_t i = 0U; i < 2U; i++ )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_radius(s, both[i], 5.0f));
        kstage_changed_clear(s);
        TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, both[i], -1.0f));
        TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, both[i], NAN));
        TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, both[i], INFINITY));
        TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_radius(s, both[i], -INFINITY));
        TEST_ASSERT_EQUAL_FLOAT(5.0f, kstage_node_get(s, both[i])->r);
        TEST_ASSERT_FALSE(kstage_changed(s));
    }
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a clip on a node that is no group is refused", "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  group  = add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);
    const uint32_t  r      = rect(s, 0.0f, 0.0f, 4.0f, 4.0f);
    const uint32_t  sprite = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  line   = add(s, KSTAGE_NODE_LINE, KSTAGE_NODE_NONE);

    /* A node is made with no clip. */
    TEST_ASSERT_FALSE(kstage_node_get(s, group)->clip);

    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_clip(s, group, true));
    TEST_ASSERT_TRUE(kstage_node_get(s, group)->clip);
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_clip(s, group, true));
    TEST_ASSERT_FALSE(kstage_changed(s));

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_clip(s, r, true));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_clip(s, sprite, true));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_clip(s, line, true));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_clip(NULL, group, true));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_clip(s, KSTAGE_NODE_NONE, true));
    TEST_ASSERT_FALSE(kstage_node_get(s, r)->clip);
    TEST_ASSERT_FALSE(kstage_changed(s));

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_clip(s, group, false));
    TEST_ASSERT_FALSE(kstage_node_get(s, group)->clip);
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a group takes a size; a negative size is refused", "[kstage_node]")
{
    kstage_t *const s     = stage_fresh();
    const uint32_t  group = add(s, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, group, 10.0f, 12.0f));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, group, 30.0f, 20.0f));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL_FLOAT(30.0f, kstage_node_get(s, group)->w);
    TEST_ASSERT_EQUAL_FLOAT(20.0f, kstage_node_get(s, group)->h);

    /* Its box still covers nothing: the size is its clip box alone. */
    box_is(s, group, 10.0f, 12.0f, 0.0f, 0.0f);

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, group, -1.0f, 20.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, group, 30.0f, -0.5f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, group, NAN, 20.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_size(s, group, 30.0f, INFINITY));
    TEST_ASSERT_EQUAL_FLOAT(30.0f, kstage_node_get(s, group)->w);
    TEST_ASSERT_EQUAL_FLOAT(20.0f, kstage_node_get(s, group)->h);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, group, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("touch on a stale handle is refused", "[kstage_node]")
{
    kstage_t *const s = stage_fresh();
    const uint32_t  r = rect(s, 0.0f, 0.0f, 4.0f, 4.0f);

    /* A node is made taking a touch; the flag draws nothing. */
    TEST_ASSERT_TRUE(kstage_node_get(s, r)->touch);
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_touch(s, r, false));
    TEST_ASSERT_FALSE(kstage_node_get(s, r)->touch);
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_touch(s, r, true));
    TEST_ASSERT_TRUE(kstage_node_get(s, r)->touch);

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_touch(NULL, r, false));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_remove(s, &s_tex, r));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_touch(s, r, false));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_touch(s, KSTAGE_NODE_NONE, false));

    /* A node made after it takes a touch, whatever the removed one said. */
    const uint32_t again = add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE);
    TEST_ASSERT_TRUE(kstage_node_get(s, again)->touch);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

#define MASK_W      5U    /**< A held mask's width. */
#define MASK_H      3U    /**< A held mask's height. */
#define MASK_STRIDE 8U    /**< A held mask's bytes from a row to the next, past its width. */
#define MASK_OX     (-3)  /**< A held mask's left edge from its label's position. */
#define MASK_OY     2     /**< A held mask's top edge from its label's position. */

/** @brief Coverage a held mask points at. */
static uint8_t s_cover[MASK_STRIDE * MASK_H];

/** @brief A mask over s_cover. */
static kstage_mask_t mask_of(void)
{
    kstage_mask_t const m = { s_cover, MASK_W, MASK_H, MASK_STRIDE };

    return m;
}

TEST_CASE("a label takes a mask; each call raises its generation, the same mask given twice included", "[kstage_node]")
{
    kstage_t *const     s     = stage_fresh();
    const uint32_t      label = add(s, KSTAGE_NODE_LABEL, KSTAGE_NODE_NONE);
    kstage_mask_t const m     = mask_of();

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, label, 10.0f, 20.0f));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, MASK_OX, MASK_OY));
    TEST_ASSERT_TRUE(kstage_changed(s));

    const kstage_node_t *const n   = kstage_node_get(s, label);
    uint32_t const             gen = n->mask_gen;

    TEST_ASSERT_EQUAL_PTR(s_cover, n->mask.a8);
    TEST_ASSERT_EQUAL_UINT32(MASK_W, n->mask.w);
    TEST_ASSERT_EQUAL_UINT32(MASK_H, n->mask.h);
    TEST_ASSERT_EQUAL_UINT32(MASK_STRIDE, n->mask.stride);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, n->tex);
    box_is(s, label, 10.0f + (float)MASK_OX, 20.0f + (float)MASK_OY, (float)MASK_W, (float)MASK_H);

    /* The same pointer again is a new text: a new generation, drawn again. */
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, MASK_OX, MASK_OY));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_EQUAL_UINT32(gen + 1U, n->mask_gen);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(gen + 2U, n->mask_gen);
    box_is(s, label, 10.0f, 20.0f, (float)MASK_W, (float)MASK_H);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("NULL takes a label's mask off: 0 x 0, no item", "[kstage_node]")
{
    kstage_t *const     s     = stage_fresh();
    const uint32_t      label = add(s, KSTAGE_NODE_LABEL, KSTAGE_NODE_NONE);
    kstage_mask_t const m     = mask_of();
    uint32_t            at    = KSTAGE_ITEM_START;
    kstage_item_t       item;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, MASK_OX, MASK_OY));
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));   /* the background */
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));   /* the label */
    TEST_ASSERT_EQUAL_UINT32(label, item.node);

    uint32_t const gen = kstage_node_get(s, label)->mask_gen;

    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, NULL, MASK_OX, MASK_OY));
    TEST_ASSERT_TRUE(kstage_changed(s));
    TEST_ASSERT_NULL(kstage_node_get(s, label)->mask.a8);
    TEST_ASSERT_EQUAL_UINT32(gen + 1U, kstage_node_get(s, label)->mask_gen);
    box_is(s, label, 0.0f, 0.0f, 0.0f, 0.0f);
    at = KSTAGE_ITEM_START;
    TEST_ASSERT_TRUE(kstage_item_next(s, &s_tex, &at, &item));   /* the background alone */
    TEST_ASSERT_FALSE(kstage_item_next(s, &s_tex, &at, &item));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a mask with no pixels, a side past 4096, a stride under its width or past 4096 are refused and the old mask kept", "[kstage_node]")
{
    kstage_t *const     s     = stage_fresh();
    const uint32_t      label = add(s, KSTAGE_NODE_LABEL, KSTAGE_NODE_NONE);
    kstage_mask_t const good  = mask_of();
    kstage_mask_t       bad   = mask_of();

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &good, MASK_OX, MASK_OY));

    const kstage_node_t *const n   = kstage_node_get(s, label);
    uint32_t const             gen = n->mask_gen;

    kstage_changed_clear(s);
    bad.a8 = NULL;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, label, &bad, 0, 0));
    bad    = good;
    bad.w  = KSTAGE_SIDE_MAX + 1U;
    bad.stride = KSTAGE_SIDE_MAX + 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, label, &bad, 0, 0));
    bad    = good;
    bad.h  = KSTAGE_SIDE_MAX + 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, label, &bad, 0, 0));
    bad    = good;
    bad.w  = 0U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, label, &bad, 0, 0));
    bad    = good;
    bad.h  = 0U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, label, &bad, 0, 0));
    bad        = good;
    bad.stride = MASK_W - 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, label, &bad, 0, 0));
    bad        = good;
    bad.stride = KSTAGE_SIDE_MAX + 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, label, &bad, 0, 0));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(NULL, label, &good, 0, 0));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, KSTAGE_NODE_NONE, &good, 0, 0));

    /* Every refusal keeps the mask, its offset and its generation, and draws nothing new. */
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_EQUAL_PTR(s_cover, n->mask.a8);
    TEST_ASSERT_EQUAL_UINT32(MASK_W, n->mask.w);
    TEST_ASSERT_EQUAL_UINT32(MASK_STRIDE, n->mask.stride);
    TEST_ASSERT_EQUAL_UINT32(gen, n->mask_gen);
    box_is(s, label, (float)MASK_OX, (float)MASK_OY, (float)MASK_W, (float)MASK_H);

    /* The longest side a mask takes is the stage's own. */
    bad        = good;
    bad.w      = KSTAGE_SIDE_MAX;
    bad.stride = KSTAGE_SIDE_MAX;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &bad, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a sprite refuses a mask, as every node but a label does", "[kstage_node]")
{
    kstage_t *const     s = stage_fresh();
    kstage_mask_t const m = mask_of();

    for ( uint32_t k = 0U; k < (uint32_t)KSTAGE_NODE_KIND_COUNT; k++ )
    {
        const uint32_t n = add(s, (kstage_kind_t)k, KSTAGE_NODE_NONE);

        if ( KSTAGE_NODE_LABEL == (kstage_kind_t)k )
        {
            TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, n, &m, 0, 0));
        }
        else
        {
            TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, n, &m, 0, 0));
            TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_mask(s, n, NULL, 0, 0));
            TEST_ASSERT_NULL(kstage_node_get(s, n)->mask.a8);
        }
    }
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a label refuses a texture: the reference is given back, its mask kept", "[kstage_node]")
{
    kstage_t *const     s     = stage_fresh();
    const uint32_t      label = add(s, KSTAGE_NODE_LABEL, KSTAGE_NODE_NONE);
    kstage_mask_t const m     = mask_of();

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_mask(s, label, &m, MASK_OX, MASK_OY));

    const kstage_node_t *const n     = kstage_node_get(s, label);
    uint32_t const             gen   = n->mask_gen;
    const unsigned             freed = fake_psram_free_count();

    /* A mask texture too: the label draws a mask its owner holds, never one of the table. */
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_texture(s, &s_tex, label, texture(KSTAGE_FMT_A8), 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_texture(s, &s_tex, label, KSTAGE_TEX_NONE, 0, 0));

    /* Nothing changed: the mask, its offset and its generation stay. */
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_EQUAL_PTR(s_cover, n->mask.a8);
    TEST_ASSERT_EQUAL_UINT32(gen, n->mask_gen);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, n->tex);
    box_is(s, label, (float)MASK_OX, (float)MASK_OY, (float)MASK_W, (float)MASK_H);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

TEST_CASE("a canvas takes RGB565 or BGRA8888 pixels and refuses any other format", "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  canvas = add(s, KSTAGE_NODE_CANVAS, KSTAGE_NODE_NONE);
    static uint32_t px[TEX_W * TEX_H];
    kstage_canvas_t c      = { px, TEX_W, TEX_H, TEX_W, KSTAGE_FMT_BGRA8888, NULL, NULL, NULL };

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_canvas(s, canvas, &c));
    TEST_ASSERT_EQUAL(KSTAGE_FMT_BGRA8888, kstage_node_get(s, canvas)->canvas.fmt);
    c.fmt = KSTAGE_FMT_A8;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_canvas(s, canvas, &c));
    c.fmt = KSTAGE_FMT_COUNT;
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_canvas(s, canvas, &c));
    TEST_ASSERT_EQUAL(KSTAGE_FMT_BGRA8888, kstage_node_get(s, canvas)->canvas.fmt);
    c.fmt = KSTAGE_FMT_RGB565;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_canvas(s, canvas, &c));
    TEST_ASSERT_EQUAL(KSTAGE_FMT_RGB565, kstage_node_get(s, canvas)->canvas.fmt);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_delete(s, &s_tex));
}

/* ---- A sprite's frames ---- */

#define STRIP_W 12U /**< A texture of frames' width. */
#define STRIP_H 6U  /**< Its height. */

/** @brief A BGRA8888 texture of w x h, one reference held. */
static uint32_t texture_wh(uint32_t w, uint32_t h)
{
    uint32_t id = KSTAGE_TEX_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_tex, NULL,
                                              khal_alloc_psram(TEX_ALIGN, (size_t)w * h * KSTAGE_BGRA_BYTES), w, h,
                                              KSTAGE_FMT_BGRA8888, &id));
    return id;
}

TEST_CASE("a sprite cut into frames is a frame's size; a cut that does not divide, a 0 or a frame past the last is refused",
          "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  sprite = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  bare   = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  r      = rect(s, 0.0f, 0.0f, 4.0f, 4.0f);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sprite, texture_wh(STRIP_W, STRIP_H), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, sprite, 10.0f, 20.0f));

    /* A new sprite is one frame of one column and one row: the whole texture. */
    const kstage_node_t *const n = kstage_node_get(s, sprite);

    TEST_ASSERT_EQUAL_UINT32(1U, n->cols);
    TEST_ASSERT_EQUAL_UINT32(1U, n->rows);
    TEST_ASSERT_EQUAL_UINT32(0U, n->frame);
    box_is(s, sprite, 10.0f, 20.0f, (float)STRIP_W, (float)STRIP_H);

    /* Four across, two down: 3 x 3 frames; the sixth is the second row's second. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_frame(s, &s_tex, sprite, 4U, 2U, 5U));
    box_is(s, sprite, 10.0f, 20.0f, 3.0f, 3.0f);

    kstage_px_rect_t at = { 0, 0, 0, 0 };

    TEST_ASSERT_TRUE(kstage_node_frame_rect(n, kstage_tex_get(&s_tex, n->tex), &at));
    TEST_ASSERT_EQUAL_INT(3, at.x);
    TEST_ASSERT_EQUAL_INT(3, at.y);
    TEST_ASSERT_EQUAL_INT(3, at.w);
    TEST_ASSERT_EQUAL_INT(3, at.h);

    /* Refused, the cut and the frame kept. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, sprite, 0U, 2U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, sprite, 4U, 0U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, sprite, 5U, 2U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, sprite, 4U, 4U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, sprite, 4U, 2U, 8U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, sprite, 4U, 2U, UINT32_MAX));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, bare, 1U, 1U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, &s_tex, r, 1U, 1U, 0U));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_frame(s, NULL, sprite, 1U, 1U, 0U));
    TEST_ASSERT_EQUAL_UINT32(4U, n->cols);
    TEST_ASSERT_EQUAL_UINT32(2U, n->rows);
    TEST_ASSERT_EQUAL_UINT32(5U, n->frame);
    box_is(s, sprite, 10.0f, 20.0f, 3.0f, 3.0f);

    /* The same cut and frame change nothing; another frame is drawn again. */
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_frame(s, &s_tex, sprite, 4U, 2U, 5U));
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_frame(s, &s_tex, sprite, 4U, 2U, 6U));
    TEST_ASSERT_TRUE(kstage_changed(s));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_frame(s, &s_tex, sprite, 2U, 1U, 0U));
    TEST_ASSERT_TRUE(kstage_changed(s));
    box_is(s, sprite, 10.0f, 20.0f, 6.0f, (float)STRIP_H);
    kstage_delete(s, &s_tex);
}

TEST_CASE("a new texture keeps a sprite's frames; one they do not cut evenly is refused, the old one kept",
          "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  sprite = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);
    const uint32_t  first  = texture_wh(STRIP_W, STRIP_H);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sprite, first, 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_frame(s, &s_tex, sprite, 4U, 2U, 7U));

    /* 8 x 4 cuts into the same 4 x 2: frames of 2 x 2, the last one still shown. */
    const uint32_t second = texture_wh(8U, 4U);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sprite, second, 0, 0));
    box_is(s, sprite, 0.0f, 0.0f, 2.0f, 2.0f);
    TEST_ASSERT_NULL(kstage_tex_get(&s_tex, first));
    TEST_ASSERT_EQUAL_UINT32(7U, kstage_node_get(s, sprite)->frame);

    /* 10 x 4 does not: refused, its reference given back, the second kept. */
    const unsigned freed = fake_psram_free_count();

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_node_set_texture(s, &s_tex, sprite, texture_wh(10U, 4U), 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT32(second, kstage_node_get(s, sprite)->tex);
    box_is(s, sprite, 0.0f, 0.0f, 2.0f, 2.0f);
    kstage_delete(s, &s_tex);
}

TEST_CASE("the hit test finds a sprite in its frame's box, not its texture's", "[kstage_node]")
{
    kstage_t *const s      = stage_fresh();
    const uint32_t  sprite = add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_texture(s, &s_tex, sprite, texture_wh(40U, 10U), 0, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, sprite, 20.0f, 20.0f));
    TEST_ASSERT_EQUAL_UINT32(sprite, kstage_hit(s, &s_tex, 50.0f, 25.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_frame(s, &s_tex, sprite, 4U, 1U, 3U));
    TEST_ASSERT_EQUAL_UINT32(sprite, kstage_hit(s, &s_tex, 29.5f, 29.5f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 30.0f, 25.0f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 50.0f, 25.0f));

    /* Scaled about the frame's centre (25, 25). */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_scale(s, sprite, 2.0f, 2.0f));
    TEST_ASSERT_EQUAL_UINT32(sprite, kstage_hit(s, &s_tex, 15.5f, 15.5f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, kstage_hit(s, &s_tex, 35.5f, 25.0f));
    kstage_delete(s, &s_tex);
}

TEST_CASE("a stage's shift moves every node, its hit and its clip with it, and raises the flag", "[kstage_node]")
{
    kstage_t *const s = stage_fresh();
    const uint32_t  r = rect(s, 10.0f, 20.0f, 30.0f, 10.0f);

    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_shift(s, 5.0f, -3.0f));
    TEST_ASSERT_TRUE(kstage_changed(s));
    box_is(s, r, 15.0f, 17.0f, 30.0f, 10.0f);
    TEST_ASSERT_EQUAL_UINT32(r, kstage_hit(s, &s_tex, 44.0f, 18.0f));
    kstage_changed_clear(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_set_shift(s, 5.0f, -3.0f));
    TEST_ASSERT_FALSE(kstage_changed(s));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_set_shift(s, NAN, 0.0f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_set_shift(NULL, 0.0f, 0.0f));
    kstage_delete(s, &s_tex);
}
