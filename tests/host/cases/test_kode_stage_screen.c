/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_stage_screen.c
 * @brief A kept screen's stage as the Active Object holds it: its places and
 *        their generations, the textures two screens share, its frame, the
 *        refusal said once, and the frames' pace.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_compose.h"
#include "kdrv_compose_frame.h"
#include "khal_system.h"
#include "kode_look.h"
#include "kode_screen_priv.h"
#include "kode_stage.h"
#include "stage_support.h"
#include "kode_stage_int.h"
#include "kode_stage_screen.h"
#include "kstage_fit.h"
#include "kstage_item.h"
#include "kstage_px.h"
#include "kstage_node.h"
#include "kstage_tex.h"

#define GLASS_W   410U    /**< The glass's width. */
#define GLASS_H   502U    /**< The glass's height. */
#define SIDE      16U     /**< A texture's side. */
#define SMALL     200U    /**< A smaller stage's side. */
#define TEX_ALIGN 4U      /**< Alignment asked of the fake PSRAM. */
#define SLOT_A    0U      /**< One kept screen. */
#define SLOT_B    1U      /**< Another. */
#define GEN_A     5U      /**< A generation the app gave a node. */
#define GEN_B     6U      /**< Another. */
#define GEN_C     7U      /**< A third. */
#define PLACE_0   0U      /**< A place. */
#define PLACE_1   1U      /**< Another. */
#define PLACE_2   2U      /**< A third. */
#define AT_X      12.5f   /**< A position. */
#define AT_Y      30.0f   /**< Another. */
#define HALF_OPA  128     /**< Half opacity. */
#define FRAME_US  16835U  /**< The panel's refresh, us. */
#define FIT_US    10000U  /**< A frame that fits one refresh. */
#define TWO_US    20000U  /**< A frame that takes two. */
#define LONG_US   70000U  /**< A frame past four. */
#define WHY_A     3U      /**< A refusal's reason. */
#define WHY_B     5U      /**< Another. */
#define GRID_ROW  20U     /**< Sprites in a row of a full app stage. */
#define GRID_STEP 20.0f   /**< Pixels between them. */
#define GRID_AT   10.0f   /**< The first one's corner: every one wholly on the glass. */

/** @brief The frame, off the stack: it is tens of kilobytes. */
static kdrv_compose_frame_t s_frame;

/** @brief Whether a holder's stage owes a frame; false with no stage. */
static bool screen_owed(const kode_stage_screen_t *h)
{
    return kode_stage_owed(kode_stage_screen_stage(h));
}

/** @brief The holder's stage framed alone, as the glass frames the app's part with nothing over it. */
static kode_status_t screen_frame(kode_stage_screen_t *h, kode_stage_why_t *why)
{
    kode_status_t st = KODE_DENIED;

    *why = KODE_STAGE_WHY_ARGS;
    if ( NULL != kode_stage_screen_stage(h) )
    {
        kode_stage_dst_t  dst;
        kode_stage_part_t app;

        (void)memset(&dst, 0, sizeof(dst));
        dst.pic.w  = (uint16_t)GLASS_W;
        dst.pic.h  = (uint16_t)GLASS_H;
        dst.to     = (uint8_t)KDRV_COMPOSE_TO_BACK;
        dst.flip   = true;
        app.stage  = kode_stage_screen_stage(h);
        app.budget = (uint16_t)KODE_STAGE_APP_PASSES;
        st         = kode_stage_frame(&app, 1U, &dst, &s_frame, why);
    }
    return st;
}

/** @brief The picture the holder keeps for its background; NULL for none. */
static const kstage_tex_t *bg_pic(const kode_stage_screen_t *h)
{
    return kstage_tex_get(kode_stages_tex(h->e), h->bg_tex);
}

/** @brief A texture's pixels from the fake PSRAM, BGRA8888. */
static void *pixels(void)
{
    void *const px = khal_alloc_psram(TEX_ALIGN, (size_t)SIDE * SIDE * KSTAGE_BGRA_BYTES);

    TEST_ASSERT_NOT_NULL(px);
    return px;
}

/** @brief A texture of the engine's table, one reference for the caller. */
static uint32_t texture(kode_stages_t *e, const char *key)
{
    uint32_t id = KSTAGE_TEX_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_tex(e, key, pixels(),
                                                     kode_stage_tex_word(SIDE, SIDE, KSTAGE_FMT_BGRA8888), &id));
    TEST_ASSERT_NOT_EQUAL(KSTAGE_TEX_NONE, id);
    return id;
}

/** @brief An engine, the counts of PSRAM fresh. */
static kode_stages_t *engine(void)
{
    fake_psram_reset();
    kode_stages_t *const e = kode_stages_create();

    TEST_ASSERT_NOT_NULL(e);
    return e;
}

/** @brief A holder of a glass-sized stage for @p slot. */
static kode_stage_screen_t *holder(kode_stages_t *e, uint32_t slot)
{
    kode_stage_screen_t *const h = kode_stage_screen_make(e, slot, GLASS_W, GLASS_H);

    TEST_ASSERT_NOT_NULL(h);
    return h;
}

/** @brief A rectangle at a place, with the generation the app gave it. */
static uint32_t rect(kode_stage_screen_t *h, uint32_t place, uint32_t gen, uint32_t parent)
{
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, place, gen, KSTAGE_NODE_RECT, parent, KSTAGE_TEX_NONE));
    return kode_stage_node_make(h->slot, gen, place);
}

/** @brief A float as a change carries it. */
static int32_t bits(float f)
{
    return kode_f32_bits(f);
}

TEST_CASE("a stage handle keeps the screen's handles apart and splits back", "[kode_stage_screen]")
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;
    const kode_node_t n = kode_stage_node_make(SLOT_B, KODE_STAGE_GEN_MASK, KSTAGE_NODES_MAX - 1U);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, n);
    TEST_ASSERT_TRUE(kode_stage_node_split(n, &slot, &gen, &place));
    TEST_ASSERT_EQUAL_UINT32(SLOT_B, slot);
    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_GEN_MASK, gen);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODES_MAX - 1U, place);
    /* A widget's handle is no stage node's, and a stage node's no widget's. */
    TEST_ASSERT_FALSE(kode_node_split(n, &slot, &gen, &place));
    TEST_ASSERT_FALSE(kode_stage_node_split(kode_node_make(SLOT_B, 1U, 1U), &slot, &gen, &place));
    TEST_ASSERT_FALSE(kode_stage_node_split(0U, &slot, &gen, &place));
}

TEST_CASE("a texture word carries a size and a layout, and 0 none", "[kode_stage_screen]")
{
    kode_stages_t *const e    = engine();
    const uint32_t       word = kode_stage_tex_word(KSTAGE_TEX_SIDE_MAX, 1U, KSTAGE_FMT_A8);
    uint32_t             id   = KSTAGE_TEX_NONE;
    uint32_t             none = KSTAGE_TEX_NONE;

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, word);
    TEST_ASSERT_LESS_THAN_UINT32(0x80000000UL, word);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_tex(e, "word", pixels(), word, &id));

    const kstage_tex_t *const t = kstage_tex_get(kode_stages_tex(e), id);

    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_SIDE_MAX, t->w);
    TEST_ASSERT_EQUAL_UINT32(1U, t->h);
    TEST_ASSERT_EQUAL(KSTAGE_FMT_A8, t->fmt);

    /* 0 is no texture: refused, and its pixels given back. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_tex(e, "none", pixels(), 0U, &none));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, none);
    kstage_tex_unref(kode_stages_tex(e), id);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("no stage node, no stage and no frame; the first node makes it with its size and colour", "[kode_stage_screen]")
{
    kode_stages_t *const       e   = engine();
    kode_stage_screen_t *const h   = holder(e, SLOT_A);
    kode_stage_why_t           why = KODE_STAGE_WHY_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_size(h, SMALL, SMALL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_bg_rgb(h, 0x123456UL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_size(h, 0U, SMALL));
    TEST_ASSERT_NULL(kode_stage_screen_stage(h));
    TEST_ASSERT_FALSE(screen_owed(h));
    TEST_ASSERT_EQUAL(KODE_DENIED, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);

    (void)rect(h, PLACE_0, GEN_A, 0U);
    TEST_ASSERT_NOT_NULL(kode_stage_screen_stage(h));
    TEST_ASSERT_EQUAL_UINT32(SMALL, kode_stage_read(kode_stage_screen_stage(h))->w);
    TEST_ASSERT_EQUAL_UINT32(0x123456UL, kode_stage_read(kode_stage_screen_stage(h))->bg_rgb);
    TEST_ASSERT_TRUE(screen_owed(h));

    /* A held place, a generation of 0 and a place past the stage are refused. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_add(h, PLACE_0, GEN_B, KSTAGE_NODE_RECT, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_add(h, PLACE_1, 0U, KSTAGE_NODE_RECT, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_DENIED,
                      kode_stage_screen_add(h, KSTAGE_NODES_MAX, GEN_B, KSTAGE_NODE_RECT, 0U, KSTAGE_TEX_NONE));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a change reaches its node, and one of a removed or foreign node is dropped", "[kode_stage_screen]")
{
    kode_stages_t *const       e  = engine();
    kode_stage_screen_t *const h  = holder(e, SLOT_A);
    const uint32_t             n  = rect(h, PLACE_0, GEN_A, 0U);
    const kstage_node_t       *k  = NULL;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_POSITION, bits(AT_X), bits(AT_Y)));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_LAYER, 3, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_OPACITY, HALF_OPA, 0));
    k = kstage_node_get(kode_stage_read(kode_stage_screen_stage(h)), h->place[PLACE_0].node);
    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_EQUAL_FLOAT(AT_X, k->x);
    TEST_ASSERT_EQUAL_FLOAT(AT_Y, k->y);
    TEST_ASSERT_EQUAL_INT32(3, k->layer);
    TEST_ASSERT_EQUAL_UINT8(HALF_OPA, k->opacity);
    /* A scale carries both axes: across first, then down. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_SCALE, bits(2.0f), bits(0.5f)));
    TEST_ASSERT_EQUAL_FLOAT(2.0f, k->sx);
    TEST_ASSERT_EQUAL_FLOAT(0.5f, k->sy);

    /* An opacity past whole, another generation, another screen: refused or dropped. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_set(h, n, KODE_NODE_PROP_OPACITY, 256, 0));
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, kode_stage_node_make(SLOT_A, GEN_B, PLACE_0),
                                                        KODE_NODE_PROP_LAYER, 1, 0));
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, kode_stage_node_make(SLOT_B, GEN_A, PLACE_0),
                                                        KODE_NODE_PROP_LAYER, 1, 0));
    TEST_ASSERT_EQUAL_INT32(3, k->layer);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, n, KODE_NODE_PROP_LAYER, 1, 0));
    /* Its place is free for a node of a new generation. */
    (void)rect(h, PLACE_0, GEN_B, 0U);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("removing a node frees the places of the nodes under it", "[kode_stage_screen]")
{
    kode_stages_t *const       e      = engine();
    kode_stage_screen_t *const h      = holder(e, SLOT_A);
    const uint32_t             top    = rect(h, PLACE_0, GEN_A, 0U);
    const uint32_t             child  = rect(h, PLACE_1, GEN_B, top);
    const uint32_t             beside = rect(h, PLACE_2, GEN_C, 0U);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, top, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_0].gen);
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_1].gen);
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, child, KODE_NODE_PROP_LAYER, 1, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, beside, KODE_NODE_PROP_LAYER, 1, 0));
    /* A parent that names no node is refused; the place stays the app's until the parent's removal is swept. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_add(h, PLACE_1, GEN_A, KSTAGE_NODE_RECT, top, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL_UINT32(GEN_A, h->place[PLACE_1].gen);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, h->place[PLACE_1].node);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, beside, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_1].gen);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("two screens share a texture by its key; freeing one keeps it for the other", "[kode_stage_screen]")
{
    kode_stages_t *const       e   = engine();
    kode_stage_screen_t *const one = holder(e, SLOT_A);
    kode_stage_screen_t *const two = holder(e, SLOT_B);
    const uint32_t             id  = texture(e, "data/ship.png");
    uint32_t                   again = KSTAGE_TEX_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(one, PLACE_0, GEN_A, KSTAGE_NODE_SPRITE, 0U, id));
    /* The key held: the pixels decoded again are freed, a reference is taken. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_tex(e, "data/ship.png", pixels(),
                                                     kode_stage_tex_word(SIDE, SIDE, KSTAGE_FMT_BGRA8888), &again));
    TEST_ASSERT_EQUAL_UINT32(id, again);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(two, PLACE_0, GEN_B, KSTAGE_NODE_SPRITE, 0U, again));
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    kode_stage_screen_free(one);
    TEST_ASSERT_NOT_NULL(kstage_tex_get(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    /* A key held by none with no pixels is refused. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_tex(e, "data/none.png", NULL, 0U, &again));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, again);

    kode_stage_screen_free(two);
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a stage's frame flips the back framebuffer; nothing changed, no frame", "[kode_stage_screen]")
{
    kode_stages_t *const       e   = engine();
    kode_stage_screen_t *const h   = holder(e, SLOT_A);
    kode_stage_why_t           why = KODE_STAGE_WHY_ARGS;

    (void)rect(h, PLACE_0, GEN_A, 0U);
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_TO_BACK, s_frame.to);
    TEST_ASSERT_TRUE(s_frame.flip);
    TEST_ASSERT_GREATER_THAN_UINT16(0U, s_frame.count);

    /* Nothing changed: no frame. Drawn whole: one. */
    TEST_ASSERT_FALSE(screen_owed(h));
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    kode_stage_redraw_all(kode_stage_screen_stage(h));
    TEST_ASSERT_TRUE(screen_owed(h));
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);

    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a stage frame has no layer pass: the app at 514 passes gives 514", "[kode_stage_screen]")
{
    kode_stages_t *const       e     = engine();
    kode_stage_screen_t *const h     = holder(e, SLOT_A);
    uint32_t const             id    = texture(e, "sprite");
    kode_stage_why_t           why   = KODE_STAGE_WHY_ARGS;
    kode_stage_t              *s     = NULL;

    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        if ( 0U != i )
        {
            TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
        }
        /* A sprite scaled: two passes, through the scratch picture. */
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, i, GEN_A, KSTAGE_NODE_SPRITE, 0U, id));
        s = kode_stage_screen_stage(h);

        uint32_t const n = h->place[i].node;

        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, GRID_AT + ((float)(i % GRID_ROW) * GRID_STEP),
                                                      GRID_AT + ((float)(i / GRID_ROW) * GRID_STEP)));
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, 1.5f, 1.5f));
    }
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_tex(s, texture(e, "bg")));

    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    /* The stage's passes alone: no blend of a layer after them. */
    TEST_ASSERT_EQUAL_UINT16(KODE_STAGE_APP_PASSES, s_frame.count);

    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a frames' refusal is said once until a frame is shown, or its reason changes", "[kode_stage_screen]")
{
    kode_stage_refusal_t r;

    (void)memset(&r, 0, sizeof(r));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_refusal_answer(&r));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, WHY_A));
    const uint32_t first = kode_stage_refusal_answer(&r);

    TEST_ASSERT_EQUAL_UINT32(WHY_A, first & KODE_STAGE_REFUSAL_WHY_MASK);
    /* Lasting, it is the same word at every answer, and is not said again. */
    TEST_ASSERT_FALSE(kode_stage_refusal_note(&r, WHY_A));
    TEST_ASSERT_EQUAL_UINT32(first, kode_stage_refusal_answer(&r));

    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, WHY_B));
    const uint32_t second = kode_stage_refusal_answer(&r);

    TEST_ASSERT_NOT_EQUAL_UINT32(first, second);
    TEST_ASSERT_EQUAL_UINT32(WHY_B, second & KODE_STAGE_REFUSAL_WHY_MASK);

    /* A frame shown: the word is given once more, then none; the same
     * reason after it is a new refusal. */
    kode_stage_refusal_clear(&r);
    TEST_ASSERT_EQUAL_UINT32(second, kode_stage_refusal_answer(&r));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_refusal_answer(&r));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, WHY_B));
    TEST_ASSERT_NOT_EQUAL_UINT32(second, kode_stage_refusal_answer(&r));
}

TEST_CASE("a refused node is a refusal each time and leaves the frames' refusal lasting", "[kode_stage_screen]")
{
    kode_stage_refusal_t r;

    (void)memset(&r, 0, sizeof(r));
    TEST_ASSERT_FALSE(kode_stage_refusal_is_frame(KODE_STAGE_REFUSED_NODE));
    TEST_ASSERT_TRUE(kode_stage_refusal_is_frame(KODE_STAGE_REFUSED_GLASS));
    TEST_ASSERT_TRUE(kode_stage_refusal_is_frame(WHY_A));

    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_NODE));
    const uint32_t node = kode_stage_refusal_answer(&r);

    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_REFUSED_NODE, node & KODE_STAGE_REFUSAL_WHY_MASK);
    /* Heard once: no frames' refusal lasts, so the next answer carries none. */
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_refusal_answer(&r));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_NODE));
    TEST_ASSERT_NOT_EQUAL_UINT32(node, kode_stage_refusal_answer(&r));

    /* A frames' refusal, then a node's, between two answers: the node's first, once,
     * then the frames' at every answer while it lasts; neither hides the other. */
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, WHY_A));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_NODE));
    TEST_ASSERT_FALSE(kode_stage_refusal_note(&r, WHY_A));
    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_REFUSED_NODE, kode_stage_refusal_answer(&r) & KODE_STAGE_REFUSAL_WHY_MASK);
    const uint32_t lasting = kode_stage_refusal_answer(&r);

    TEST_ASSERT_EQUAL_UINT32(WHY_A, lasting & KODE_STAGE_REFUSAL_WHY_MASK);
    TEST_ASSERT_EQUAL_UINT32(lasting, kode_stage_refusal_answer(&r));

    /* A node's while the frames' lasts: given once, and the frames' word comes back after it. */
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_NODE));
    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_REFUSED_NODE, kode_stage_refusal_answer(&r) & KODE_STAGE_REFUSAL_WHY_MASK);
    TEST_ASSERT_EQUAL_UINT32(lasting, kode_stage_refusal_answer(&r));
    TEST_ASSERT_EQUAL_UINT32(lasting, kode_stage_refusal_answer(&r));

    /* A node's, then a new frames' reason: both heard, the node's first. */
    kode_stage_refusal_clear(&r);
    TEST_ASSERT_EQUAL_UINT32(lasting, kode_stage_refusal_answer(&r));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_refusal_answer(&r));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_NODE));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, WHY_B));
    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_REFUSED_NODE, kode_stage_refusal_answer(&r) & KODE_STAGE_REFUSAL_WHY_MASK);
    TEST_ASSERT_EQUAL_UINT32(WHY_B, kode_stage_refusal_answer(&r) & KODE_STAGE_REFUSAL_WHY_MASK);

    /* Every reason has words, a node's its own. */
    TEST_ASSERT_NOT_EQUAL(kode_stage_why_text(KODE_STAGE_REFUSED_GLASS), kode_stage_why_text(KODE_STAGE_REFUSED_NODE));
}

#define TEXT_W 600U /**< A refused label text's mask: wider than the accelerator reads. */
#define TEXT_H 20U  /**< Its height. */

TEST_CASE("a label's refused text is kept apart from the refusal words, in any order", "[kode_stage_screen]")
{
    kode_stage_refusal_t r;
    const uint32_t       bytes = TEXT_W * TEXT_H;

    /* The frames' refusal, then the text, in one window. */
    (void)memset(&r, 0, sizeof(r));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_GLASS));
    TEST_ASSERT_EQUAL_UINT32(bytes, kode_stage_refusal_text(&r, TEXT_W, TEXT_H, false));
    TEST_ASSERT_FALSE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_GLASS));
    TEST_ASSERT_EQUAL_UINT32(bytes, kode_stage_refusal_text_take(&r));
    const uint32_t glass = kode_stage_refusal_answer(&r);

    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_REFUSED_GLASS, glass & KODE_STAGE_REFUSAL_WHY_MASK);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_refusal_text_take(&r));
    TEST_ASSERT_EQUAL_UINT32(glass, kode_stage_refusal_answer(&r));

    /* The text, then the frames' refusal. */
    (void)memset(&r, 0, sizeof(r));
    (void)kode_stage_refusal_text(&r, TEXT_W, TEXT_H, true);
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_GLASS));
    TEST_ASSERT_EQUAL_UINT32(bytes | KODE_STAGE_TEXT_NO_MEMORY, kode_stage_refusal_text_take(&r));
    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_REFUSED_GLASS, kode_stage_refusal_answer(&r) & KODE_STAGE_REFUSAL_WHY_MASK);

    /* A node with the text. */
    (void)memset(&r, 0, sizeof(r));
    TEST_ASSERT_TRUE(kode_stage_refusal_note(&r, KODE_STAGE_REFUSED_NODE));
    (void)kode_stage_refusal_text(&r, TEXT_W, TEXT_H, false);
    TEST_ASSERT_EQUAL_UINT32(bytes, kode_stage_refusal_text_take(&r));
    TEST_ASSERT_EQUAL_UINT32(KODE_STAGE_REFUSED_NODE, kode_stage_refusal_answer(&r) & KODE_STAGE_REFUSAL_WHY_MASK);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_refusal_answer(&r));
}

/** @brief A mask of @p w by @p h from the fake PSRAM, every byte @p cover. */
static uint8_t *mask_of(uint32_t w, uint32_t h, uint8_t cover)
{
    uint8_t *const m = (uint8_t *)khal_alloc_psram(TEX_ALIGN, (size_t)w * h);

    TEST_ASSERT_NOT_NULL(m);
    (void)memset(m, cover, (size_t)w * h);
    return m;
}

/** @brief The stage node of a handle of @p h's, asserting it is live. */
static const kstage_node_t *node_at(const kode_stage_screen_t *h, uint32_t place)
{
    const kstage_node_t *const n = kstage_node_get(kode_stage_read(kode_stage_screen_stage(h)), h->place[place].node);

    TEST_ASSERT_NOT_NULL(n);
    return n;
}

#define MASK_W   6U    /**< A label's mask's width. */
#define MASK_H   3U    /**< Its height. */
#define MASK_W2  9U    /**< A second text's width. */
#define COVER    200U  /**< A mask's coverage. */

TEST_CASE("a label's text sets a mask the holder keeps; a second text frees the first before taking the second",
          "[kode_stage_screen]")
{
    kode_stages_t *const       e = engine();
    kode_stage_screen_t *const h = holder(e, SLOT_A);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_LABEL, 0U, KSTAGE_TEX_NONE));
    const uint32_t label = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);
    const uint32_t box   = rect(h, PLACE_1, GEN_B, 0U);

    /* No text yet: no mask, nothing drawn. */
    TEST_ASSERT_NULL(h->place[PLACE_0].mask);
    TEST_ASSERT_NULL(node_at(h, PLACE_0)->mask.a8);

    /* A text: the node shows the mask the holder keeps, and no texture of the table. */
    uint8_t *const first = mask_of(MASK_W, MASK_H, COVER);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, first, MASK_W, MASK_H, 0, 0));
    TEST_ASSERT_EQUAL_PTR(first, h->place[PLACE_0].mask);
    TEST_ASSERT_EQUAL_PTR(first, node_at(h, PLACE_0)->mask.a8);
    TEST_ASSERT_EQUAL_UINT32(MASK_W, node_at(h, PLACE_0)->mask.stride);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, node_at(h, PLACE_0)->tex);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stages_tex(e)->held);
    TEST_ASSERT_EQUAL_FLOAT((float)MASK_W, node_at(h, PLACE_0)->w);

    /* A second text: the first freed, the second in its place. */
    uint8_t *const second = mask_of(MASK_W2, MASK_H, COVER);
    unsigned       freed  = fake_psram_free_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, second, MASK_W2, MASK_H, 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_PTR(second, h->place[PLACE_0].mask);
    TEST_ASSERT_EQUAL_PTR(second, node_at(h, PLACE_0)->mask.a8);
    TEST_ASSERT_EQUAL_FLOAT((float)MASK_W2, node_at(h, PLACE_0)->w);

    /* A third the stage refuses: the second is freed first, then the third, and the label shows nothing. */
    uint8_t *const third = mask_of(MASK_W, MASK_H, COVER);

    freed = fake_psram_free_count();
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_label(h, label, third, KSTAGE_SIDE_MAX + 1U, MASK_H, 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 2U, fake_psram_free_count());
    TEST_ASSERT_NULL(h->place[PLACE_0].mask);
    TEST_ASSERT_NULL(node_at(h, PLACE_0)->mask.a8);

    /* An empty text: no mask, the old one freed. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    freed = fake_psram_free_count();
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, NULL, 0U, 0U, 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_NULL(h->place[PLACE_0].mask);
    TEST_ASSERT_NULL(node_at(h, PLACE_0)->mask.a8);

    /* A mask for a node that is no label is freed. */
    freed = fake_psram_free_count();
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_label(h, box, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_NULL(h->place[PLACE_1].mask);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("removing a label, and removing its screen, free its mask", "[kode_stage_screen]")
{
    kode_stages_t *const       e = engine();
    kode_stage_screen_t *const h = holder(e, SLOT_A);
    const uint32_t             group = kode_stage_node_make(SLOT_A, GEN_C, PLACE_2);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_LABEL, 0U, KSTAGE_TEX_NONE));
    const uint32_t label = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);

    /* Removed by its handle: its mask goes with it, and a text after finds no label. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    unsigned freed = fake_psram_free_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, label, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_NULL(h->place[PLACE_0].mask);
    freed = fake_psram_free_count();
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());

    /* Removed with its parent: its mask goes with it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_2, GEN_C, KSTAGE_NODE_GROUP, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_1, GEN_B, KSTAGE_NODE_LABEL, group, KSTAGE_TEX_NONE));
    const uint32_t child = kode_stage_node_make(SLOT_A, GEN_B, PLACE_1);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, child, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    freed = fake_psram_free_count();
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, group, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT(freed + 1U, fake_psram_free_count());
    TEST_ASSERT_NULL(h->place[PLACE_1].mask);

    /* Its screen gone: its mask, then the stage, the holder and its blocks. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_LABEL, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

#define INK_LEFT  (-2)  /**< A mask that starts left of its text's origin: "jog"'s hook. */
#define INK_UP    (-3)  /**< And above it. */
#define MASK_H2   5U    /**< "jog"'s mask's height: its descender. */

TEST_CASE("a sprite refused for want of PSRAM keeps its file held, so the next sprite of it shows", "[kode_stage_screen]")
{
    kode_stages_t *const       e     = engine();
    kode_stage_screen_t *const h     = holder(e, SLOT_A);
    const uint32_t             id    = texture(e, "data/k.png");
    const uint32_t             first = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);
    uint32_t                   again = KSTAGE_TEX_NONE;

    /* No PSRAM for the stage: the node is refused, its place and its texture stay the app's. */
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_SPRITE, 0U, id));
    TEST_ASSERT_NULL(kode_stage_screen_stage(h));
    TEST_ASSERT_EQUAL_UINT32(GEN_A, h->place[PLACE_0].gen);
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    /* The app's side counts the file held and sends no pixels: the second sprite finds it and shows. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_tex(e, "data/k.png", NULL, 0U, &again));
    TEST_ASSERT_EQUAL_UINT32(id, again);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_1, GEN_B, KSTAGE_NODE_SPRITE, 0U, again));
    TEST_ASSERT_EQUAL_UINT32(id, node_at(h, PLACE_1)->tex);
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    /* The refused one takes no change; its removal frees its place and its reference. */
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, first, KODE_NODE_PROP_LAYER, 1, 0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, first, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_0].gen);
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), id)->refs);
    kode_stage_screen_free(h);
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a refused node's place goes with its parent, with an add over it, and with its screen", "[kode_stage_screen]")
{
    kode_stages_t *const       e     = engine();
    kode_stage_screen_t *const h     = holder(e, SLOT_A);
    const uint32_t             top   = rect(h, PLACE_0, GEN_A, 0U);
    const uint32_t             id    = texture(e, "data/k.png");
    const uint32_t             under = kode_stage_node_make(SLOT_A, GEN_B, PLACE_1);
    const uint32_t             below = kode_stage_node_make(SLOT_A, GEN_C, PLACE_2);

    /* A rectangle takes no texture: refused under top, and so is a child under the refused one. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_1, GEN_B, KSTAGE_NODE_RECT, top, id));
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_2, GEN_C, KSTAGE_NODE_RECT, under, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL_UINT32(GEN_B, h->place[PLACE_1].gen);
    TEST_ASSERT_EQUAL_UINT32(GEN_C, h->place[PLACE_2].gen);
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    /* Top removed: both reserved places go, the deeper one after the one it hung from. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, top, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_1].gen);
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_2].gen);
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), id)->refs);
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, below, KODE_NODE_PROP_REMOVE, 0, 0));

    /* Refused again at the stage, then the app frees the place and adds there: the new node takes it. */
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_1, GEN_B, KSTAGE_NODE_RECT, 0U, id));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), id)->refs);
    (void)rect(h, PLACE_1, GEN_C, 0U);
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, under, KODE_NODE_PROP_REMOVE, 0, 0));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a node moved under a refused node leaves the stage with what is under it, and goes with it", "[kode_stage_screen]")
{
    kode_stages_t *const       e      = engine();
    kode_stage_screen_t *const h      = holder(e, SLOT_A);
    const uint32_t             bad    = texture(e, "data/p.png");
    const uint32_t             id     = texture(e, "data/c.png");
    const uint32_t             parent = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);
    const uint32_t             child  = kode_stage_node_make(SLOT_A, GEN_B, PLACE_1);

    /* A rectangle takes no texture: P is refused and reserved. */
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_RECT, 0U, bad));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_1, GEN_B, KSTAGE_NODE_SPRITE, 0U, id));
    const uint32_t grand = rect(h, PLACE_2, GEN_C, child);
    const uint32_t count = kstage_count(kode_stage_read(kode_stage_screen_stage(h)));

    /* C under P: C and the node under it leave the stage; their places stay the app's, C with its texture. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, child, KODE_NODE_PROP_PARENT, (int32_t)parent, 0));
    TEST_ASSERT_EQUAL_UINT32(count - 2U, kstage_count(kode_stage_read(kode_stage_screen_stage(h))));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, h->place[PLACE_1].node);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, h->place[PLACE_2].node);
    TEST_ASSERT_EQUAL_UINT32(GEN_B, h->place[PLACE_1].gen);
    TEST_ASSERT_EQUAL_UINT32(GEN_C, h->place[PLACE_2].gen);
    TEST_ASSERT_EQUAL_UINT32(parent, h->place[PLACE_1].parent);
    TEST_ASSERT_EQUAL_UINT32(child, h->place[PLACE_2].parent);
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), id)->refs);

    /* P removed: both places go, and C's texture with them. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, parent, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_1].gen);
    TEST_ASSERT_EQUAL_UINT32(0U, h->place[PLACE_2].gen);
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_set(h, grand, KODE_NODE_PROP_REMOVE, 0, 0));

    /* C's place takes a new node. */
    (void)rect(h, PLACE_1, GEN_C, 0U);
    TEST_ASSERT_NOT_EQUAL(KSTAGE_NODE_NONE, h->place[PLACE_1].node);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a stage's background texture stays held while the app's side holds it, refused or not", "[kode_stage_screen]")
{
    kode_stages_t *const       e     = engine();
    kode_stage_screen_t *const h     = holder(e, SLOT_A);
    const uint32_t             bg    = texture(e, "data/bg.png");
    uint32_t                   again = KSTAGE_TEX_NONE;

    /* Kept for a stage that PSRAM then refuses: still held under its key, and the page's picture. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_bg_tex(h, bg));
    TEST_ASSERT_EQUAL_PTR(kstage_tex_get(kode_stages_tex(e), bg), bg_pic(h));
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_RECT, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), bg)->refs);

    /* The stage made later holds one of its own beside the holder's. */
    (void)rect(h, PLACE_1, GEN_B, 0U);
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_tex_get(kode_stages_tex(e), bg)->refs);
    TEST_ASSERT_EQUAL_UINT32(bg, kode_stage_read(kode_stage_screen_stage(h))->bg_tex);

    /* The same file set again: found with no pixels, and still two references. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_tex(e, "data/bg.png", NULL, 0U, &again));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_bg_tex(h, again));
    TEST_ASSERT_EQUAL_UINT32(2U, kstage_tex_get(kode_stages_tex(e), bg)->refs);

    /* The stage's walk draws it first, over the colour, under every node. */
    {
        uint32_t      at = KSTAGE_ITEM_START;
        kstage_item_t item;

        TEST_ASSERT_TRUE(kstage_item_next(kode_stage_read(kode_stage_screen_stage(h)), kode_stages_tex(e), &at, &item));
        TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, item.kind);
        TEST_ASSERT_TRUE(kstage_item_next(kode_stage_read(kode_stage_screen_stage(h)), kode_stages_tex(e), &at, &item));
        TEST_ASSERT_EQUAL(KSTAGE_ITEM_TEX, item.kind);
        TEST_ASSERT_EQUAL_UINT32(bg, item.tex);
    }

    /* The colour alone: the stage and the holder let it go. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_bg_tex(h, KSTAGE_TEX_NONE));
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), bg));
    TEST_ASSERT_NULL(bg_pic(h));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a mask handed as a background is refused, and the stage shows its colour alone", "[kode_stage_screen]")
{
    kode_stages_t *const       e    = engine();
    kode_stage_screen_t *const h    = holder(e, SLOT_A);
    uint32_t                   mask = KSTAGE_TEX_NONE;
    uint32_t                   at   = KSTAGE_ITEM_START;
    kstage_item_t              item;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_tex(e, "mask", pixels(), kode_stage_tex_word(SIDE, SIDE, KSTAGE_FMT_A8),
                                                     &mask));
    (void)rect(h, PLACE_0, GEN_A, 0U);
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_bg_tex(h, mask));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kode_stage_read(kode_stage_screen_stage(h))->bg_tex);

    /* The walk hands the colour alone: the rectangle has no size, and no picture is over the colour. */
    TEST_ASSERT_TRUE(kstage_item_next(kode_stage_read(kode_stage_screen_stage(h)), kode_stages_tex(e), &at, &item));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, item.kind);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, item.node);
    TEST_ASSERT_FALSE(kstage_item_next(kode_stage_read(kode_stage_screen_stage(h)), kode_stages_tex(e), &at, &item));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

/** @brief The background picture's item on the holder's stage: the second the walk hands. */
static kstage_item_t bg_item(kode_stages_t *e, kode_stage_screen_t *h)
{
    uint32_t      at = KSTAGE_ITEM_START;
    kstage_item_t item;

    TEST_ASSERT_TRUE(kstage_item_next(kode_stage_read(kode_stage_screen_stage(h)), kode_stages_tex(e), &at, &item));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_FILL, item.kind);
    TEST_ASSERT_TRUE(kstage_item_next(kode_stage_read(kode_stage_screen_stage(h)), kode_stages_tex(e), &at, &item));
    TEST_ASSERT_EQUAL(KSTAGE_ITEM_TEX, item.kind);
    return item;
}

TEST_CASE("a background picture is drawn in the middle of the stage at its own size, on any stage", "[kode_stage_screen]")
{
    kode_stages_t *const       e  = engine();
    kode_stage_screen_t *const h  = holder(e, SLOT_A);
    const uint32_t             bg = texture(e, "data/mid.png");
    kstage_item_t              item;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_bg_tex(h, bg));
    (void)rect(h, PLACE_0, GEN_A, 0U);

    /* On a stage of the glass's size: centred, the colour around it. */
    item = bg_item(e, h);
    TEST_ASSERT_EQUAL_INT32((int32_t)((GLASS_W - SIDE) / 2U), item.to.x);
    TEST_ASSERT_EQUAL_INT32((int32_t)((GLASS_H - SIDE) / 2U), item.to.y);
    TEST_ASSERT_EQUAL_INT32((int32_t)SIDE, item.to.w);
    TEST_ASSERT_EQUAL_INT32((int32_t)SIDE, item.clip.w);

    /* On a smaller stage: centred on it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_size(h, SMALL, SMALL));
    item = bg_item(e, h);
    TEST_ASSERT_EQUAL_INT32((int32_t)((SMALL - SIDE) / 2U), item.to.x);
    TEST_ASSERT_EQUAL_INT32((int32_t)((SMALL - SIDE) / 2U), item.to.y);
    TEST_ASSERT_EQUAL_INT32((int32_t)SIDE, item.to.h);

    /* A stage narrower than the picture cuts it at both edges. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_size(h, SIDE / 2U, SIDE / 2U));
    item = bg_item(e, h);
    TEST_ASSERT_EQUAL_INT32(-(int32_t)(SIDE / 4U), item.to.x);
    TEST_ASSERT_EQUAL_INT32(0, item.clip.x);
    TEST_ASSERT_EQUAL_INT32((int32_t)(SIDE / 2U), item.clip.w);
    TEST_ASSERT_EQUAL_INT32((int32_t)(SIDE / 4U), item.from.x);

    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

/** @brief Assert a node's box on the holder's stage. */
static void stage_box_is(const kode_stage_screen_t *h, uint32_t place, float x, float y, float w, float bh)
{
    kstage_box_t b;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(kode_stage_read(kode_stage_screen_stage(h)), h->place[place].node, &b));
    TEST_ASSERT_EQUAL_FLOAT(x, b.x);
    TEST_ASSERT_EQUAL_FLOAT(y, b.y);
    TEST_ASSERT_EQUAL_FLOAT(w, b.w);
    TEST_ASSERT_EQUAL_FLOAT(bh, b.h);
}

TEST_CASE("a label's mask lands at its ink, and the label and its children stay where the app put them", "[kode_stage_screen]")
{
    kode_stages_t *const       e = engine();
    kode_stage_screen_t *const h = holder(e, SLOT_A);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_LABEL, 0U, KSTAGE_TEX_NONE));
    const uint32_t label = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);
    const uint32_t box   = rect(h, PLACE_1, GEN_B, label);

    TEST_ASSERT_TRUE(kode_stage_screen_is_label(h, label));
    TEST_ASSERT_FALSE(kode_stage_screen_is_label(h, box));
    TEST_ASSERT_FALSE(kode_stage_screen_is_label(NULL, label));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, label, KODE_NODE_PROP_POSITION, bits(10.0f), bits(20.0f)));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, box, KODE_NODE_PROP_POSITION, bits(1.0f), bits(2.0f)));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, box, KODE_NODE_PROP_SIZE, bits(3.0f), bits(3.0f)));

    /* "dog": no ink left of or above the origin. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    stage_box_is(h, PLACE_0, 10.0f, 20.0f, (float)MASK_W, (float)MASK_H);
    stage_box_is(h, PLACE_1, 11.0f, 22.0f, 3.0f, 3.0f);

    /* "jog": the mask reaches left and up; the node and its child do not move. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H2, COVER), MASK_W, MASK_H2,
                                                       INK_LEFT, INK_UP));
    TEST_ASSERT_EQUAL_FLOAT(10.0f, node_at(h, PLACE_0)->x);
    TEST_ASSERT_EQUAL_FLOAT(20.0f, node_at(h, PLACE_0)->y);
    stage_box_is(h, PLACE_0, 8.0f, 17.0f, (float)MASK_W, (float)MASK_H2);
    stage_box_is(h, PLACE_1, 11.0f, 22.0f, 3.0f, 3.0f);
    TEST_ASSERT_EQUAL_UINT32(h->place[PLACE_0].node, kstage_hit(kode_stage_read(kode_stage_screen_stage(h)), &kode_stage_screen_stage(h)->e->tex, 8.0f, 17.0f));

    /* A move keeps the offset. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, label, KODE_NODE_PROP_POSITION, bits(5.0f), bits(5.0f)));
    stage_box_is(h, PLACE_0, 3.0f, 2.0f, (float)MASK_W, (float)MASK_H2);
    stage_box_is(h, PLACE_1, 6.0f, 7.0f, 3.0f, 3.0f);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, label, KODE_NODE_PROP_POSITION, bits(10.0f), bits(20.0f)));

    /* "dog" again: the mask back on the origin, the child where it was. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H, COVER), MASK_W, MASK_H, 0, 0));
    stage_box_is(h, PLACE_0, 10.0f, 20.0f, (float)MASK_W, (float)MASK_H);
    stage_box_is(h, PLACE_1, 11.0f, 22.0f, 3.0f, 3.0f);

    /* "jog" then "": no mask, and no offset left behind. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, mask_of(MASK_W, MASK_H2, COVER), MASK_W, MASK_H2,
                                                       INK_LEFT, INK_UP));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_label(h, label, NULL, 0U, 0U, 0, 0));
    TEST_ASSERT_EQUAL_INT32(0, node_at(h, PLACE_0)->ox);
    TEST_ASSERT_EQUAL_INT32(0, node_at(h, PLACE_0)->oy);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, node_at(h, PLACE_0)->tex);
    stage_box_is(h, PLACE_1, 11.0f, 22.0f, 3.0f, 3.0f);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

#define CANVAS_W   8U       /**< A stage canvas's width. */
#define CANVAS_H   5U       /**< Its height. */
#define INK        0xF800U  /**< A pixel drawn on it, RGB565 red. */
#define INK_RGB    0xFF0000U /**< That colour, 0xRRGGBB. */

TEST_CASE("a stage canvas is copied into the frame after a draw, once, and freed with its node", "[kode_stage_screen]")
{
    kode_stages_t *const       e      = engine();
    kode_stage_screen_t *const h      = holder(e, SLOT_A);
    const uint32_t             handle = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);
    kode_canvasbuf_t *const    b      = kode_canvasbuf_open(handle, CANVAS_W, CANVAS_H, NULL);
    kode_stage_why_t           why    = KODE_STAGE_WHY_ARGS;
    static const uint8_t       full   = 255U;

    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_CANVAS, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_canvas(h, PLACE_0, b));
    TEST_ASSERT_EQUAL_FLOAT((float)CANVAS_W, node_at(h, PLACE_0)->w);

    /* The first frame copies it; with no draw since, the next has nothing to do. */
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    const uint16_t *const copy = (const uint16_t *)stage_support_block(kode_stage_screen_stage(h), h->place[PLACE_0].node);

    TEST_ASSERT_NOT_NULL(copy);
    TEST_ASSERT_EQUAL_HEX16(0U, copy[0]);
    kode_stage_screen_canvases(h);
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);

    /* A draw marks it once: one frame copies it, the next has nothing to do again. */
    TEST_ASSERT_TRUE(kode_canvasbuf_blend_mask(b, 0, 0, &full, 1U, 1U, 1U, INK_RGB));
    kode_stage_screen_canvases(h);
    TEST_ASSERT_TRUE(screen_owed(h));
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_HEX16(INK, copy[0]);
    kode_stage_screen_canvases(h);
    TEST_ASSERT_FALSE(screen_owed(h));

    /* A place holds one canvas; a second is refused and freed. */
    kode_canvasbuf_t *const other = kode_canvasbuf_open(kode_stage_node_make(SLOT_A, GEN_B, PLACE_1), CANVAS_W, CANVAS_H, NULL);

    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_canvas(h, PLACE_0, other));
    TEST_ASSERT_NULL(kode_canvasbuf_find(kode_stage_node_make(SLOT_A, GEN_B, PLACE_1)));

    /* Removed, its pixels go with its place. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, handle, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_NULL(kode_canvasbuf_find(handle));

    /* One kept until its screen goes goes with it. */
    const uint32_t again = kode_stage_node_make(SLOT_A, GEN_C, PLACE_0);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_C, KSTAGE_NODE_CANVAS, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_canvas(h, PLACE_0, kode_canvasbuf_open(again, CANVAS_W, CANVAS_H, NULL)));
    kode_stage_screen_free(h);
    TEST_ASSERT_NULL(kode_canvasbuf_find(again));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

#define SW_W        8U       /**< A stage canvas with two buffers: its width. */
#define SW_H        6U       /**< Its height. */
#define SW_PX       (SW_W * SW_H) /**< Its pixels. */
#define SW_STEPS    4000U    /**< Steps of the walk that checks the two buffers against one. */
#define SW_SEED     0x2545F491U /**< The walk's first number. */
#define SW_LCG_MUL  1664525U  /**< The walk's generator: multiplier. */
#define SW_LCG_ADD  1013904223U /**< And increment. */
#define SW_LCG_SHIFT 8U      /**< Low bits the walk drops from each number. */
#define SW_OPS      9U       /**< Kinds of step in the walk. */
#define SW_INK_A    0x07E0U  /**< A colour drawn, RGB565 green. */
#define SW_INK_B    0x001FU  /**< Another, blue. */
#define SW_RGB_A    0x00FF00U /**< Green as 0xRRGGBB. */
#define SW_RGB_B    0x0000FFU /**< Blue as 0xRRGGBB. */

/** @brief A canvas of a holder, its handle and its pixels. */
typedef struct {
    kode_stage_screen_t *h;      /**< The holder. */
    uint32_t             node;   /**< The canvas's handle. */
    kode_canvasbuf_t    *b;      /**< Its pixels. */
} sw_t;

/**
 * @brief A stage canvas of SW_W by SW_H at place 0 of a fresh holder of @p slot,
 *        asking for a second buffer when @p two.
 */
static sw_t sw_make(kode_stages_t *e, uint32_t slot, bool two)
{
    sw_t c;

    c.h    = holder(e, slot);
    c.node = kode_stage_node_make(slot, GEN_A, PLACE_0);
    c.b    = kode_canvasbuf_open(c.node, SW_W, SW_H, NULL);
    TEST_ASSERT_NOT_NULL(c.b);
    if ( two )
    {
        kode_canvasbuf_pair(c.b);
    }
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(c.h, PLACE_0, GEN_A, KSTAGE_NODE_CANVAS, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_canvas(c.h, PLACE_0, c.b));
    return c;
}

/** @brief Build @p c's frame after its draws are looked at; whether it is a new one. */
static bool sw_build(const sw_t *c)
{
    kode_stage_why_t why = KODE_STAGE_WHY_ARGS;

    kode_stage_screen_canvases(c->h);
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(c->h, &why));
    return KODE_STAGE_WHY_NONE == why;
}

/** @brief The pixels the frame just built reads for an SW_W by SW_H canvas; NULL for none. */
static const uint16_t *sw_read(void)
{
    const uint16_t *px = NULL;

    for ( uint32_t i = 0U; (i < s_frame.count) && (NULL == px); i++ )
    {
        const kdrv_compose_pic_t *const src = &s_frame.pass[i].src;

        if ( (NULL != src->px) && (SW_W == src->w) && (SW_H == src->h) )
        {
            px = (const uint16_t *)src->px;
        }
    }
    return px;
}

/**
 * @brief Build @p c's frame after its draws are looked at, as the glass does.
 * @return What the frame reads: the buffer handed, or the copy; NULL when the
 *         frame has nothing new.
 */
static const uint16_t *sw_frame(const sw_t *c)
{
    kode_stage_why_t why = KODE_STAGE_WHY_ARGS;
    const uint16_t  *px  = NULL;

    kode_stage_screen_canvases(c->h);
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(c->h, &why));
    if ( KODE_STAGE_WHY_NONE == why )
    {
        px = sw_read();
        TEST_ASSERT_NOT_NULL(px);
    }
    else
    {
        TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    }
    return px;
}

/** @brief Rows @p y to @p y + @p n of @p c, every pixel @p ink, drawn across the whole canvas. */
static void sw_rows(const sw_t *c, uint32_t y, uint32_t n, uint16_t ink)
{
    uint16_t block[SW_PX];

    for ( uint32_t i = 0U; i < SW_PX; i++ )
    {
        block[i] = ink;
    }
    TEST_ASSERT_TRUE(kode_draw_pixels(c->node, 0, (int32_t)y, (int32_t)SW_W, (int32_t)n, block, SW_W));
}

/** @brief Whether every pixel of row @p y of @p px is @p ink. */
static bool sw_row_is(const uint16_t *px, uint32_t y, uint16_t ink)
{
    bool same = true;

    for ( uint32_t x = 0U; x < SW_W; x++ )
    {
        if ( ink != px[(y * SW_W) + x] )
        {
            same = false;
        }
    }
    return same;
}

/** @brief Free @p c's holder and the engine; every PSRAM block taken is given back. */
static void sw_end(kode_stages_t *e, const sw_t *c)
{
    kode_stage_screen_free(c->h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a stage canvas with two buffers: frames read one in place while draws go to the other", "[kode_stage_screen]")
{
    kode_stages_t *const e = engine();
    const sw_t           c = sw_make(e, SLOT_A, true);

    /* Drawn on, it has its second buffer: the first frame reads one in place, no copy made. */
    sw_rows(&c, SW_H - 1U, 1U, SW_INK_B);
    const uint16_t *const first = sw_frame(&c);

    TEST_ASSERT_NULL(stage_support_block(kode_stage_screen_stage(c.h), c.h->place[PLACE_0].node));

    /* A draw while that frame runs leaves what it reads alone. */
    sw_rows(&c, 0U, 1U, SW_INK_A);
    TEST_ASSERT_TRUE(sw_row_is(first, 0U, 0U));

    /* The next frame reads the other buffer, with the draw. */
    const uint16_t *const second = sw_frame(&c);

    TEST_ASSERT_TRUE(first != second);
    TEST_ASSERT_TRUE(sw_row_is(second, 0U, SW_INK_A));

    /* Not drawn on: no frame, and one forced reads the same buffer. */
    TEST_ASSERT_NULL(sw_frame(&c));
    kode_stage_redraw_all(kode_stage_screen_stage(c.h));
    TEST_ASSERT_TRUE(second == sw_frame(&c));

    /* Drawn twice before a frame: one swap shows both draws. */
    sw_rows(&c, 1U, 1U, SW_INK_A);
    sw_rows(&c, 2U, 1U, SW_INK_B);
    const uint16_t *const third = sw_frame(&c);

    TEST_ASSERT_TRUE(first == third);
    TEST_ASSERT_TRUE(sw_row_is(third, 0U, SW_INK_A));
    TEST_ASSERT_TRUE(sw_row_is(third, 1U, SW_INK_A));
    TEST_ASSERT_TRUE(sw_row_is(third, 2U, SW_INK_B));
    TEST_ASSERT_TRUE(sw_row_is(third, 3U, 0U));
    sw_end(e, &c);
}

TEST_CASE("a stage canvas takes its second buffer at its first draw, and is copied until then", "[kode_stage_screen]")
{
    kode_stages_t *const e = engine();
    const sw_t           c = sw_make(e, SLOT_A, true);

    /* Not drawn on: one buffer, which the frame copies. */
    TEST_ASSERT_NOT_NULL(sw_frame(&c));
    TEST_ASSERT_NOT_NULL(stage_support_block(kode_stage_screen_stage(c.h), c.h->place[PLACE_0].node));

    uint32_t const before = fake_psram_alloc_count();

    /* The first draw takes the pixels and the row sets. */
    sw_rows(&c, 1U, 1U, SW_INK_A);
    TEST_ASSERT_EQUAL_UINT(before + 2U, fake_psram_alloc_count());

    /* From then the frames read a buffer in place, with the draw. */
    const uint16_t *const first = sw_frame(&c);

    TEST_ASSERT_NULL(stage_support_block(kode_stage_screen_stage(c.h), c.h->place[PLACE_0].node));
    TEST_ASSERT_TRUE(sw_row_is(first, 1U, SW_INK_A));
    TEST_ASSERT_TRUE(sw_row_is(first, 0U, 0U));
    sw_rows(&c, 0U, 1U, SW_INK_B);
    TEST_ASSERT_TRUE(sw_row_is(first, 0U, 0U));

    const uint16_t *const second = sw_frame(&c);

    TEST_ASSERT_TRUE(first != second);
    TEST_ASSERT_TRUE(sw_row_is(second, 0U, SW_INK_B));
    TEST_ASSERT_TRUE(sw_row_is(second, 1U, SW_INK_A));
    TEST_ASSERT_EQUAL_UINT(before + 2U, fake_psram_alloc_count());
    sw_end(e, &c);
}

TEST_CASE("a stage canvas drawn on a few rows a frame shows every row drawn before", "[kode_stage_screen]")
{
    kode_stages_t *const e = engine();
    const sw_t           c = sw_make(e, SLOT_A, true);

    (void)sw_frame(&c);
    for ( uint32_t y = 0U; y < SW_H; y++ )
    {
        /* A pixel on row y alone, then the row under it whole on the frame after. */
        TEST_ASSERT_TRUE(kode_draw_pixel(c.node, (int32_t)y, (int32_t)y, SW_RGB_B));
        const uint16_t *const px = sw_frame(&c);

        TEST_ASSERT_NOT_NULL(px);
        for ( uint32_t r = 0U; r <= y; r++ )
        {
            TEST_ASSERT_EQUAL_HEX16(SW_INK_B, px[(r * SW_W) + r]);
        }
        for ( uint32_t r = y + 1U; r < SW_H; r++ )
        {
            TEST_ASSERT_TRUE(sw_row_is(px, r, 0U));
        }
    }

    /* A frame built between draws, with rows owed and not drawn yet: they are copied then. */
    sw_rows(&c, 0U, 1U, SW_INK_A);
    (void)sw_frame(&c);
    TEST_ASSERT_TRUE(kode_draw_pixel(c.node, 0, (int32_t)(SW_H - 1U), SW_RGB_A));
    const uint16_t *const px = sw_frame(&c);

    TEST_ASSERT_TRUE(sw_row_is(px, 0U, SW_INK_A));
    TEST_ASSERT_EQUAL_HEX16(SW_INK_A, px[(SW_H - 1U) * SW_W]);
    TEST_ASSERT_EQUAL_HEX16(SW_INK_B, px[((SW_H - 1U) * SW_W) + (SW_H - 1U)]);

    /* Settled first, as before a wait for a frame: the frame shows the same. */
    sw_rows(&c, 1U, 1U, SW_INK_A);
    (void)sw_frame(&c);
    TEST_ASSERT_TRUE(kode_draw_pixel(c.node, 1, 0, SW_RGB_B));
    kode_canvasbuf_settle();
    const uint16_t *const settled = sw_frame(&c);

    TEST_ASSERT_TRUE(sw_row_is(settled, 1U, SW_INK_A));
    TEST_ASSERT_EQUAL_HEX16(SW_INK_B, settled[1]);
    TEST_ASSERT_EQUAL_HEX16(SW_INK_A, settled[0]);
    sw_end(e, &c);
}

TEST_CASE("a hidden stage canvas keeps its draws for the frame that shows it again", "[kode_stage_screen]")
{
    kode_stages_t *const e = engine();
    const sw_t           c = sw_make(e, SLOT_A, true);

    (void)sw_frame(&c);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(c.h, c.node, KODE_NODE_PROP_VISIBLE, 0, 0));
    TEST_ASSERT_TRUE(sw_build(&c));
    TEST_ASSERT_NULL(sw_read());
    sw_rows(&c, 0U, 2U, SW_INK_A);
    TEST_ASSERT_TRUE(kode_draw_pixel(c.node, 3, 4, SW_RGB_B));
    (void)sw_build(&c);
    TEST_ASSERT_NULL(sw_read());
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(c.h, c.node, KODE_NODE_PROP_VISIBLE, 1, 0));
    const uint16_t *const px = sw_frame(&c);

    TEST_ASSERT_TRUE(sw_row_is(px, 0U, SW_INK_A));
    TEST_ASSERT_TRUE(sw_row_is(px, 1U, SW_INK_A));
    TEST_ASSERT_EQUAL_HEX16(SW_INK_B, px[(4U * SW_W) + 3U]);
    sw_end(e, &c);
}

TEST_CASE("a stage canvas removed after a frame is built, with rows owed, frees both buffers", "[kode_stage_screen]")
{
    kode_stages_t *const e = engine();
    const sw_t           c = sw_make(e, SLOT_A, true);

    (void)sw_frame(&c);
    sw_rows(&c, 0U, SW_H, SW_INK_A);
    TEST_ASSERT_NOT_NULL(sw_frame(&c));
    /* The frame just built reads one buffer; the other owes every row. */
    TEST_ASSERT_TRUE(kode_draw_pixel(c.node, 0, 0, SW_RGB_B));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(c.h, c.node, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_NULL(kode_canvasbuf_find(c.node));
    kode_canvasbuf_settle();
    TEST_ASSERT_TRUE(sw_build(&c));
    TEST_ASSERT_NULL(sw_read());
    sw_end(e, &c);
}

TEST_CASE("a stage canvas with no memory for a second buffer says so and is copied as one", "[kode_stage_screen]")
{
    for ( uint32_t refused = 0U; refused < 2U; refused++ )
    {
        kode_stages_t *const e = engine();
        const sw_t           c = sw_make(e, SLOT_A, true);

        /* Taken at the first draw: the pixels, then the row sets. */
        fake_psram_refuse_after(refused, 1U);
        sw_rows(&c, 0U, 1U, SW_INK_B);
        TEST_ASSERT_NOT_NULL(fake_klog_last());
        TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "no memory for a second buffer of 96 bytes"));
        TEST_ASSERT_NOT_NULL(sw_frame(&c));
        TEST_ASSERT_NOT_NULL(stage_support_block(kode_stage_screen_stage(c.h), c.h->place[PLACE_0].node));
        sw_rows(&c, 2U, 1U, SW_INK_A);
        const uint16_t *const px = sw_frame(&c);

        TEST_ASSERT_TRUE(px == stage_support_block(kode_stage_screen_stage(c.h), c.h->place[PLACE_0].node));
        TEST_ASSERT_TRUE(sw_row_is(px, 2U, SW_INK_A));
        sw_end(e, &c);
    }
}

/** @brief The next number of the walk. */
static uint32_t sw_next(uint32_t *seed)
{
    *seed = (*seed * SW_LCG_MUL) + SW_LCG_ADD;
    return *seed >> SW_LCG_SHIFT;
}

TEST_CASE("a stage canvas with two buffers shows on every frame what one buffer copied shows", "[kode_stage_screen]")
{
    kode_stages_t *const e    = engine();
    const sw_t           two  = sw_make(e, SLOT_A, true);
    const sw_t           one  = sw_make(e, SLOT_B, false);
    uint32_t             seed = SW_SEED;
    const uint16_t      *seen = sw_frame(&two);
    uint16_t             snap[SW_PX];
    uint16_t             block[SW_PX];
    uint32_t             frames = 0U;
    static const uint8_t mask[SW_W] = { 255U, 255U, 128U, 0U, 255U, 64U, 255U, 255U };

    (void)sw_frame(&one);
    (void)memcpy(snap, seen, sizeof(snap));
    for ( uint32_t step = 0U; step < SW_STEPS; step++ )
    {
        const uint32_t op = sw_next(&seed) % SW_OPS;
        const uint32_t y  = sw_next(&seed) % SW_H;
        const uint32_t n  = 1U + (sw_next(&seed) % (SW_H - y));
        const uint32_t x  = 1U + (sw_next(&seed) % (SW_W - 2U));
        const sw_t    *both[2] = { &two, &one };

        for ( uint32_t i = 0U; i < SW_PX; i++ )
        {
            block[i] = (uint16_t)sw_next(&seed);
        }
        for ( uint32_t k = 0U; k < 2U; k++ )
        {
            const kode_canvas_t cv = both[k]->node;

            if ( 0U == op )
            {
                TEST_ASSERT_TRUE(kode_draw_pixels(cv, 0, (int32_t)y, (int32_t)SW_W, (int32_t)n, block, SW_W));
            }
            else if ( 1U == op )
            {
                TEST_ASSERT_TRUE(kode_draw_pixels(cv, (int32_t)x, (int32_t)y, 2, (int32_t)n, block, SW_W));
            }
            else if ( 2U == op )
            {
                TEST_ASSERT_TRUE(kode_fill_rect(cv, -1, (int32_t)y, (int32_t)SW_W + 2, (int32_t)n, (kode_color_t)block[0]));
            }
            else if ( 3U == op )
            {
                TEST_ASSERT_TRUE(kode_fill_rect(cv, (int32_t)x, (int32_t)y, 1, (int32_t)n, (kode_color_t)block[1]));
            }
            else if ( 4U == op )
            {
                TEST_ASSERT_TRUE(kode_draw_line(cv, 0, (int32_t)y, (int32_t)x, (int32_t)(y + n - 1U), (kode_color_t)block[2]));
            }
            else if ( 5U == op )
            {
                TEST_ASSERT_TRUE(kode_canvasbuf_blend_mask(both[k]->b, 0, (int32_t)y, mask, SW_W, SW_W, 1U,
                                                           (kode_color_t)block[3]));
            }
            else if ( (6U == op) && (0U == (block[4] % SW_OPS)) )
            {
                TEST_ASSERT_TRUE(kode_canvas_fill(cv, (kode_color_t)block[5]));
            }
            else
            {
                /* a frame, below */
            }
        }
        /* Draws never reach what the last frame reads. */
        TEST_ASSERT_EQUAL_MEMORY(snap, seen, sizeof(snap));
        if ( 7U <= op )
        {
            if ( 8U == op )
            {
                kode_canvasbuf_settle();
            }
            const uint16_t *const now = sw_frame(&two);
            const uint16_t *const ref = sw_frame(&one);

            TEST_ASSERT_TRUE((NULL == now) == (NULL == ref));
            if ( NULL != now )
            {
                seen = now;
                frames++;
            }
            TEST_ASSERT_EQUAL_MEMORY(stage_support_block(kode_stage_screen_stage(one.h), one.h->place[PLACE_0].node),
                                     seen, sizeof(snap));
            (void)memcpy(snap, seen, sizeof(snap));
        }
    }
    TEST_ASSERT_GREATER_THAN_UINT32(SW_STEPS / SW_OPS, frames);
    kode_stage_screen_free(one.h);
    sw_end(e, &two);
}

TEST_CASE("a screen with no stage node is owed no frame; started, it is, until it is drawn", "[kode_stage_screen]")
{
    kode_stages_t *const       e   = engine();
    kode_stage_screen_t *const h   = holder(e, SLOT_A);
    kode_stage_why_t           why = KODE_STAGE_WHY_NONE;

    TEST_ASSERT_FALSE(screen_owed(NULL));
    TEST_ASSERT_FALSE(screen_owed(h));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_stage_screen_start(NULL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_size(h, SMALL, SMALL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_bg_rgb(h, 0x123456UL));

    /* Started with no node: the size and the colour kept for it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_start(h));
    TEST_ASSERT_NOT_NULL(kode_stage_screen_stage(h));
    TEST_ASSERT_EQUAL_UINT32(SMALL, kode_stage_read(kode_stage_screen_stage(h))->w);
    TEST_ASSERT_EQUAL_UINT32(0x123456UL, kode_stage_read(kode_stage_screen_stage(h))->bg_rgb);
    TEST_ASSERT_TRUE(screen_owed(h));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_start(h));
    TEST_ASSERT_EQUAL(KODE_OK, screen_frame(h, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_FALSE(screen_owed(h));

    /* A node added and removed: owed again; the stage stays. */
    (void)rect(h, PLACE_0, GEN_A, 0U);
    TEST_ASSERT_TRUE(screen_owed(h));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, kode_stage_node_make(SLOT_A, GEN_A, PLACE_0),
                                                     KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_NOT_NULL(kode_stage_screen_stage(h));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a step's cost is the passes built and the run, and nothing for a frame unchanged", "[kode_stage_screen]")
{
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_step_cost(KODE_STAGE_WHY_SAME, TWO_US, TWO_US));
    TEST_ASSERT_EQUAL_UINT32(FIT_US + TWO_US, kode_stage_step_cost(KODE_STAGE_WHY_NONE, FIT_US, TWO_US));
}

TEST_CASE("after a heavy frame, steps where nothing changed bring the pace back to every refresh", "[kode_look]")
{
    kode_look_pace_t p;

    kode_look_pace_init(&p);
    for ( uint32_t i = 0U; i < KODE_LOOK_PACE_RISE; i++ )
    {
        (void)kode_look_pace_note(&p, kode_stage_step_cost(KODE_STAGE_WHY_NONE, TWO_US, FIT_US), FRAME_US);
    }
    TEST_ASSERT_EQUAL_UINT32(2U, p.div);
    for ( uint32_t i = 0U; i < KODE_LOOK_PACE_SETTLE; i++ )
    {
        (void)kode_look_pace_note(&p, kode_stage_step_cost(KODE_STAGE_WHY_SAME, TWO_US, FIT_US), FRAME_US);
    }
    TEST_ASSERT_EQUAL_UINT32(1U, p.div);
}

/** @brief Note @p n frames that cost @p cost_us each. */
static void pace_notes(kode_look_pace_t *p, uint32_t cost_us, uint32_t n)
{
    for ( uint32_t i = 0U; i < n; i++ )
    {
        (void)kode_look_pace_note(p, cost_us, FRAME_US);
    }
}

TEST_CASE("one dear frame in sixty keeps the pace at every refresh", "[kode_look]")
{
    kode_look_pace_t p;

    kode_look_pace_init(&p);
    for ( uint32_t k = 0U; k < 4U; k++ )
    {
        (void)kode_look_pace_note(&p, LONG_US, FRAME_US);
        TEST_ASSERT_EQUAL_UINT32(1U, p.div);
        pace_notes(&p, FIT_US, 59U);
        TEST_ASSERT_EQUAL_UINT32(1U, p.div);
    }
    /* Two in a row, then one that fits: the count starts over. */
    pace_notes(&p, LONG_US, KODE_LOOK_PACE_RISE - 1U);
    pace_notes(&p, FIT_US, 1U);
    pace_notes(&p, LONG_US, KODE_LOOK_PACE_RISE - 1U);
    TEST_ASSERT_EQUAL_UINT32(1U, p.div);
}

TEST_CASE("three dear frames in a row raise the pace to what the cheapest of them needs", "[kode_look]")
{
    kode_look_pace_t p;

    kode_look_pace_init(&p);
    (void)kode_look_pace_note(&p, LONG_US, FRAME_US);
    (void)kode_look_pace_note(&p, TWO_US, FRAME_US);
    TEST_ASSERT_EQUAL_UINT32(1U, p.div);
    (void)kode_look_pace_note(&p, LONG_US, FRAME_US);
    TEST_ASSERT_EQUAL_UINT32(2U, p.div);
    pace_notes(&p, LONG_US, KODE_LOOK_PACE_RISE);
    TEST_ASSERT_EQUAL_UINT32(KODE_LOOK_PACE_DIV_MAX, p.div);
}

TEST_CASE("the frames' pace steps up after three and back down after frames that fit", "[kode_look]")
{
    kode_look_pace_t p;

    kode_look_pace_init(&p);
    TEST_ASSERT_EQUAL_UINT32(1U, p.div);
    pace_notes(&p, TWO_US, KODE_LOOK_PACE_RISE);
    TEST_ASSERT_EQUAL_UINT32(2U, p.div);

    for ( uint32_t i = 1U; i < KODE_LOOK_PACE_SETTLE; i++ )
    {
        (void)kode_look_pace_note(&p, FIT_US, FRAME_US);
        TEST_ASSERT_EQUAL_UINT32(2U, p.div);
    }
    /* One that needs two again starts the count over. */
    (void)kode_look_pace_note(&p, TWO_US, FRAME_US);
    for ( uint32_t i = 1U; i < KODE_LOOK_PACE_SETTLE; i++ )
    {
        (void)kode_look_pace_note(&p, FIT_US, FRAME_US);
    }
    TEST_ASSERT_EQUAL_UINT32(2U, p.div);
    (void)kode_look_pace_note(&p, FIT_US, FRAME_US);
    TEST_ASSERT_EQUAL_UINT32(1U, p.div);

    /* Never slower than every fourth refresh. */
    pace_notes(&p, LONG_US, KODE_LOOK_PACE_RISE);
    TEST_ASSERT_EQUAL_UINT32(KODE_LOOK_PACE_DIV_MAX, p.div);
}

/* ---- A finger landing on the stage ---- */

#define HALF_W    205U    /**< A half-size stage's width: the glass's at two glass pixels a stage pixel. */
#define HALF_H    251U    /**< Its height. */
#define SQUARE    200U    /**< A square stage's side: fitted with bars round it. */
#define BOX_SIDE  20.0f   /**< A rectangle's side. */
#define BOX_AT    100.0f  /**< Where it stands, both axes. */
#define BOX_STEP  10.0f   /**< How far right of the first the second stands. */
#define BOX_IN    5.0f    /**< How far inside a box's corner a point lies. */
#define GROUP_Y   50.0f   /**< The moved group's row. */
#define CHILD_AT  10.0f   /**< Its child's place in it, both axes. */
#define HALF_SCALE 2.0f   /**< Glass pixels a half-size stage's pixel covers. */
#define HALF_FIRST (HALF_SCALE * BOX_AT) /**< The first glass pixel of a box at BOX_AT on the half-size stage. */
#define LAYER_UP  1       /**< A layer over the first one. */
#define LAYER_TOP 9       /**< A layer over every other. */

_Static_assert((HALF_W * (uint32_t)HALF_SCALE) == GLASS_W, "the half-size stage covers the glass's width at HALF_SCALE");

/** @brief A glass coordinate from a stage one on a one-to-one fit. */
static int16_t px(float v)
{
    return (int16_t)v;
}

/** @brief The glass pixel a stage coordinate starts at, by a fit's scale from its first pixel. */
static int16_t fitted(const kstage_fit_t *f, int32_t first, float v)
{
    return (int16_t)(first + (int32_t)((v * (float)f->scale) / (float)KSTAGE_FIT_ONE));
}

/** @brief The node a landing at a glass point finds. */
static uint32_t landing(const kode_stage_screen_t *h, int16_t x, int16_t y)
{
    return kode_stage_screen_hit(h, x, y, GLASS_W, GLASS_H);
}

/** @brief A rectangle of BOX_SIDE at (@p x, @p y) at a place, as rect() makes it. */
static uint32_t box_at(kode_stage_screen_t *h, uint32_t place, uint32_t gen, uint32_t parent, float x, float y)
{
    const uint32_t n = rect(h, place, gen, parent);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_SIZE, bits(BOX_SIDE), bits(BOX_SIDE)));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_POSITION, bits(x), bits(y)));
    return n;
}

TEST_CASE("a landing finds the node with the handle the app holds; no holder or no stage finds none", "[kode_stage_screen]")
{
    kode_stages_t *const       e  = engine();
    kode_stage_screen_t *const h  = holder(e, SLOT_A);
    const uint32_t             n  = box_at(h, PLACE_2, GEN_C, 0U, BOX_AT, BOX_AT);
    const int16_t              in = px(BOX_AT + BOX_IN);

    /* The handle is the one the app holds: its screen, the generation it gave, its place. */
    TEST_ASSERT_EQUAL_UINT32(kode_stage_node_make(SLOT_A, GEN_C, PLACE_2), n);
    TEST_ASSERT_EQUAL_UINT32(n, landing(h, in, in));

    /* No holder, or a holder with no stage yet: nothing. */
    kode_stage_screen_t *const bare = holder(e, SLOT_B);

    TEST_ASSERT_EQUAL_UINT32(0U, landing(NULL, in, in));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(bare, in, in));
    kode_stage_screen_free(bare);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a landing finds the front-most shown node: the higher layer, then the one made last", "[kode_stage_screen]")
{
    kode_stages_t *const       e = engine();
    kode_stage_screen_t *const h = holder(e, SLOT_A);
    const uint32_t             a = box_at(h, PLACE_0, GEN_A, 0U, BOX_AT, BOX_AT);
    const uint32_t             b = box_at(h, PLACE_1, GEN_B, 0U, BOX_AT + BOX_STEP, BOX_AT);
    const uint32_t             g = kode_stage_node_make(SLOT_A, GEN_C, PLACE_2);
    const int16_t              y        = px(BOX_AT + BOX_IN);
    const int16_t              on_a     = px(BOX_AT + BOX_IN);
    const int16_t              on_both  = px(BOX_AT + BOX_STEP + BOX_IN);
    const int16_t              b_last   = px((BOX_AT + BOX_STEP + BOX_SIDE) - 1.0f);
    const int16_t              b_past   = px(BOX_AT + BOX_STEP + BOX_SIDE);
    const int16_t              off_both = px(BOX_AT / 2.0f);

    /* Off both, on a alone, on both: the one made last. */
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, off_both, off_both));
    TEST_ASSERT_EQUAL_UINT32(a, landing(h, on_a, y));
    TEST_ASSERT_EQUAL_UINT32(b, landing(h, on_both, y));
    /* The box holds its left edge, not its right. */
    TEST_ASSERT_EQUAL_UINT32(b, landing(h, b_last, y));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, b_past, y));

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, a, KODE_NODE_PROP_LAYER, LAYER_UP, 0));
    TEST_ASSERT_EQUAL_UINT32(a, landing(h, on_both, y));

    /* Opacity 0 still takes it; hidden passes it through. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, a, KODE_NODE_PROP_OPACITY, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(a, landing(h, on_both, y));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, a, KODE_NODE_PROP_VISIBLE, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(b, landing(h, on_both, y));

    /* A group is never found itself; a removed node is passed through. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_2, GEN_C, KSTAGE_NODE_GROUP, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, g, KODE_NODE_PROP_LAYER, LAYER_TOP, 0));
    TEST_ASSERT_EQUAL_UINT32(b, landing(h, on_both, y));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, b, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, on_both, y));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a smaller stage takes a landing at its stage pixel, and a bar beside it hits nothing", "[kode_stage_screen]")
{
    kode_stages_t *const       e = engine();
    kode_stage_screen_t *const h = holder(e, SLOT_A);
    kstage_fit_t               f;

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_size(h, HALF_W, HALF_H));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(HALF_W, HALF_H, GLASS_W, GLASS_H, &f));
    const uint32_t n     = box_at(h, PLACE_0, GEN_A, 0U, BOX_AT, BOX_AT);
    const int16_t  first = fitted(&f, f.x, BOX_AT);
    const int16_t  past  = fitted(&f, f.x, BOX_AT + BOX_SIDE);

    /* One anchor that does not come from kstage_fit(). */
    TEST_ASSERT_EQUAL_INT16((int16_t)HALF_FIRST, first);

    /* The box's stage coordinates on the glass are beside it; its fitted pixels hold it, edge to edge. */
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, px(BOX_AT + BOX_IN), px(BOX_AT + BOX_IN)));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, first - 1, first - 1));
    TEST_ASSERT_EQUAL_UINT32(n, landing(h, first, first));
    TEST_ASSERT_EQUAL_UINT32(n, landing(h, past - 1, past - 1));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, past, past - 1));

    /* A square stage sits centred with bars round it: the bars hit nothing. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_size(h, SQUARE, SQUARE));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(SQUARE, SQUARE, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_POSITION, bits(0.0f), bits(0.0f)));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_SIZE, bits((float)SQUARE),
                                                     bits((float)SQUARE)));
    const int16_t left   = (int16_t)f.x;
    const int16_t top    = (int16_t)f.y;
    const int16_t right  = (int16_t)(f.x + (int32_t)f.w);
    const int16_t bottom = (int16_t)(f.y + (int32_t)f.h);
    const int16_t mid_x  = (int16_t)(GLASS_W / 2U);
    const int16_t mid_y  = (int16_t)(GLASS_H / 2U);

    TEST_ASSERT_TRUE((0 < left) && (0 < top));
    TEST_ASSERT_EQUAL_UINT32(n, landing(h, left, top));
    TEST_ASSERT_EQUAL_UINT32(n, landing(h, right - 1, bottom - 1));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, left - 1, mid_y));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, right, mid_y));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, mid_x, top - 1));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, mid_x, bottom));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, -1, -1));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a child of a moved group is found at its place on the stage", "[kode_stage_screen]")
{
    kode_stages_t *const       e = engine();
    kode_stage_screen_t *const h = holder(e, SLOT_A);
    const uint32_t             g = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);
    const int16_t              home_x  = px(CHILD_AT + BOX_IN);
    const int16_t              moved_x = px(BOX_AT + CHILD_AT + BOX_IN);
    const int16_t              moved_y = px(GROUP_Y + CHILD_AT + BOX_IN);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_GROUP, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, g, KODE_NODE_PROP_POSITION, bits(BOX_AT), bits(GROUP_Y)));
    const uint32_t c = box_at(h, PLACE_1, GEN_B, g, CHILD_AT, CHILD_AT);

    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, home_x, home_x));
    TEST_ASSERT_EQUAL_UINT32(c, landing(h, moved_x, moved_y));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, g, KODE_NODE_PROP_POSITION, bits(0.0f), bits(0.0f)));
    TEST_ASSERT_EQUAL_UINT32(c, landing(h, home_x, home_x));
    TEST_ASSERT_EQUAL_UINT32(0U, landing(h, moved_x, moved_y));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

/** @brief A frame change as the app's side carries it: the frame, then the columns and rows in one word. */
static kode_status_t frame_set(kode_stage_screen_t *h, uint32_t n, uint32_t cols, uint32_t rows, uint32_t frame)
{
    return kode_stage_screen_set(h, n, KODE_NODE_PROP_FRAME, (int32_t)frame,
                                 (int32_t)(cols | (rows << KODE_NODE_FRAME_ROWS_SHIFT)));
}

TEST_CASE("a sprite's frame change carries its cut; another picture keeps them, a foreign node's is dropped",
          "[kode_stage_screen]")
{
    kode_stages_t *const       e  = engine();
    kode_stage_screen_t *const h  = holder(e, SLOT_A);
    const uint32_t             id = texture(e, "data/a.png");
    const uint32_t             n  = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_SPRITE, 0U, id));
    TEST_ASSERT_EQUAL(KODE_OK, frame_set(h, n, 4U, 2U, 5U));

    const kstage_node_t *const k = node_at(h, PLACE_0);

    TEST_ASSERT_EQUAL_UINT32(4U, k->cols);
    TEST_ASSERT_EQUAL_UINT32(2U, k->rows);
    TEST_ASSERT_EQUAL_UINT32(5U, k->frame);
    TEST_ASSERT_EQUAL_FLOAT((float)SIDE / 4.0f, k->w);
    TEST_ASSERT_EQUAL_FLOAT((float)SIDE / 2.0f, k->h);
    TEST_ASSERT_EQUAL(KODE_DENIED, frame_set(h, n, 4U, 2U, 8U));
    TEST_ASSERT_EQUAL(KODE_DENIED, frame_set(h, n, 3U, 2U, 0U));
    TEST_ASSERT_EQUAL_UINT32(5U, k->frame);

    /* Another picture: the sprite's frames stay, the first texture goes. */
    const uint32_t other = texture(e, "data/b.png");

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_image(h, n, other));
    TEST_ASSERT_EQUAL_UINT32(other, k->tex);
    TEST_ASSERT_EQUAL_UINT32(5U, k->frame);
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), id));

    /* A node of another generation: dropped, and the reference given back. */
    const uint32_t third = texture(e, "data/c.png");

    TEST_ASSERT_EQUAL(KODE_ERROR, kode_stage_screen_image(h, kode_stage_node_make(SLOT_A, GEN_B, PLACE_0), third));
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), third));
    TEST_ASSERT_EQUAL(KODE_ERROR, frame_set(h, kode_stage_node_make(SLOT_A, GEN_B, PLACE_0), 1U, 1U, 0U));
    kode_stage_screen_free(h);
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), other));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a refused sprite's place keeps the picture it is given, and gives back the one before", "[kode_stage_screen]")
{
    kode_stages_t *const       e  = engine();
    kode_stage_screen_t *const h  = holder(e, SLOT_A);
    const uint32_t             id = texture(e, "data/a.png");
    const uint32_t             n  = kode_stage_node_make(SLOT_A, GEN_A, PLACE_0);

    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_stage_screen_add(h, PLACE_0, GEN_A, KSTAGE_NODE_SPRITE, 0U, id));

    const uint32_t other = texture(e, "data/b.png");

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_image(h, n, other));
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), id));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(kode_stages_tex(e), other)->refs);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_REMOVE, 0, 0));
    TEST_ASSERT_NULL(kstage_tex_get(kode_stages_tex(e), other));
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a body's step reaches its node: its place, its frame and whether it shows", "[kode_stage_screen]")
{
    kode_stages_t *const       e = engine();
    kode_stage_screen_t *const h = holder(e, SLOT_A);
    const uint32_t             n = rect(h, PLACE_0, GEN_A, 0U);
    kstage_body_t              b;

    (void)n;
    (void)memset(&b, 0, sizeof(b));
    b.x       = AT_X;
    b.y       = AT_Y;
    b.visible = false;
    b.dirty   = (uint8_t)KSTAGE_BODY_MOVED;
    kode_stage_screen_body(h, PLACE_0, &b);

    const kstage_node_t *const k = kstage_node_get(kode_stage_read(kode_stage_screen_stage(h)), h->place[PLACE_0].node);

    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_EQUAL_FLOAT(AT_X, k->x);
    TEST_ASSERT_EQUAL_FLOAT(AT_Y, k->y);
    TEST_ASSERT_TRUE(k->visible);
    b.dirty = (uint8_t)KSTAGE_BODY_SHOWN;
    kode_stage_screen_body(h, PLACE_0, &b);
    TEST_ASSERT_FALSE(k->visible);
    /* A place with no node is left alone. */
    kode_stage_screen_body(h, PLACE_1, &b);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a burst puts its circles in front, shows them while they live, and a shake ends where it began", "[kode_stage_screen]")
{
    kode_stages_t *const       e    = engine();
    kode_stage_screen_t *const h    = holder(e, SLOT_A);
    uint32_t                   seen = 0U;

    (void)rect(h, PLACE_0, GEN_A, 0U);
    TEST_ASSERT_FALSE(kode_stage_screen_sparks_live(h));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_burst(h, AT_X, AT_Y, 0xFFCC00UL));
    TEST_ASSERT_TRUE(kode_stage_screen_sparks_live(h));
    TEST_ASSERT_TRUE(h->sparked);
    TEST_ASSERT_TRUE(kode_stage_screen_sparks(h, 0.02f));
    for ( uint32_t i = 0U; i < KSTAGE_SPARKS_MAX; i++ )
    {
        const kstage_node_t *const k = kstage_node_get(kode_stage_read(kode_stage_screen_stage(h)), h->spark[i]);

        TEST_ASSERT_NOT_NULL(k);
        TEST_ASSERT_EQUAL_INT32(INT32_MAX, k->layer);
        if ( k->visible )
        {
            TEST_ASSERT_EQUAL_UINT32(0xFFCC00UL, k->rgb);
            seen++;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BURST_SPARKS, seen);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_shake(h));
    for ( uint32_t i = 0U; (i < 100U) && kode_stage_screen_sparks_live(h); i++ )
    {
        (void)kode_stage_screen_sparks(h, 0.02f);
    }
    TEST_ASSERT_FALSE(kode_stage_screen_sparks_live(h));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_stage_read(kode_stage_screen_stage(h))->shift_x);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_stage_read(kode_stage_screen_stage(h))->shift_y);
    for ( uint32_t i = 0U; i < KSTAGE_SPARKS_MAX; i++ )
    {
        TEST_ASSERT_FALSE(kstage_node_get(kode_stage_read(kode_stage_screen_stage(h)), h->spark[i])->visible);
    }
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}
