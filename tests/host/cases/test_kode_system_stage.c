/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_system_stage.c
 * @brief kode_screen's system stage: the critical battery notice and the
 *        compass card as nodes, their words, their passes, a mask PSRAM or a
 *        node the stage refuses, and the stage they leave.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kbsp_board.h"
#include "kdrv_compose.h"
#include "kode_card.h"
#include "kode_stage.h"
#include "kode_system_stage.h"
#include "kstage_node.h"
#include "kstage_px.h"
#include "kui_notice.h"

#define FAKE_CHAR    10U /**< fake_kui_text.c's advance a character, px. */
#define NOTICE_NODES 6U  /**< The notice's nodes besides its group: the sheet, the battery, two texts, the pill, its word. */
#define SEEN_MAX     16U /**< Nodes a case reads at most. */

/** @brief The frame, off the stack: it is tens of kilobytes. */
static kdrv_compose_frame_t s_frame;

/** @brief Where frames draw: a glass-sized RGB565 picture whole cache lines long. */
static kdrv_compose_pic_t s_dst;


/** @brief Where a frame draws: the glass-sized picture. */
static kode_stage_dst_t dst_glass(void)
{
    kode_stage_dst_t d;

    if ( NULL == s_dst.px )
    {
        s_dst.bytes = (((KBSP_LCD_H_RES * KBSP_LCD_V_RES * KDRV_COMPOSE_PX_BYTES) + KDRV_COMPOSE_ALIGN) - 1U)
                      & ~(KDRV_COMPOSE_ALIGN - 1U);
        s_dst.px    = (uint8_t *)aligned_alloc(KDRV_COMPOSE_ALIGN, s_dst.bytes);
        s_dst.w     = (uint16_t)KBSP_LCD_H_RES;
        s_dst.h     = (uint16_t)KBSP_LCD_V_RES;
        s_dst.fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
        TEST_ASSERT_NOT_NULL(s_dst.px);
    }
    (void)memset(&d, 0, sizeof(d));
    d.pic = s_dst;
    d.to  = (uint8_t)KDRV_COMPOSE_TO_PIC;
    return d;
}

/**
 * @brief A frame of an empty app stage and the system stage with a budget.
 * @param app    The app's stage.
 * @param sys    The system stage.
 * @param budget The system stage's passes at most.
 * @param why    Receives why there is no frame.
 * @return As kode_stage_frame().
 */
static kode_status_t frame_with(kode_stage_t *app, kode_stage_t *sys, uint16_t budget, kode_stage_why_t *why)
{
    kode_stage_part_t const parts[2] = { { app, (uint16_t)KODE_STAGE_APP_PASSES }, { sys, budget } };
    kode_stage_dst_t const  d        = dst_glass();

    kode_stage_redraw_all(app);
    return kode_stage_frame(parts, 2U, &d, &s_frame, why);
}

/** @brief What a case reads off the system stage, in draw order. */
typedef struct {
    uint32_t             rects;            /**< Rectangles. */
    uint32_t             labels;           /**< Labels with a mask. */
    const kstage_node_t *rect[SEEN_MAX];   /**< Each rectangle. */
    const kstage_node_t *label[SEEN_MAX];  /**< Each label. */
} seen_t;

/**
 * @brief Read every node of the system stage.
 * @param s The system stage.
 * @return What it holds.
 */
static seen_t seen(kode_system_t *s)
{
    const kstage_t *const k = kode_stage_read(kode_system_stage(s));
    seen_t                out;

    (void)memset(&out, 0, sizeof(out));
    TEST_ASSERT_NOT_NULL(k);
    for ( uint32_t i = 0U; i < k->count; i++ )
    {
        const kstage_node_t *const n = &k->node[k->order[i]];

        if ( (KSTAGE_NODE_RECT == n->kind) && (SEEN_MAX > out.rects) )
        {
            out.rect[out.rects] = n;
            out.rects++;
        }
        else if ( (KSTAGE_NODE_LABEL == n->kind) && (NULL != n->mask.a8) && (SEEN_MAX > out.labels) )
        {
            out.label[out.labels] = n;
            out.labels++;
        }
        else
        {
            /* a group */
        }
    }
    return out;
}

/**
 * @brief The label of a mask's width and colour.
 * @param n     What the stage holds.
 * @param words The words it writes.
 * @param rgb   Its colour.
 * @return It; NULL for none.
 */
static const kstage_node_t *text_of(const seen_t *n, const char *words, uint32_t rgb)
{
    const kstage_node_t *at = NULL;

    for ( uint32_t i = 0U; i < n->labels; i++ )
    {
        if ( (((uint32_t)strlen(words) * FAKE_CHAR) == n->label[i]->mask.w) && (rgb == n->label[i]->rgb) )
        {
            at = n->label[i];
        }
    }
    return at;
}

/**
 * @brief Check a text is there, centred on a column, at a row.
 * @param n     What the stage holds.
 * @param words Its words.
 * @param rgb   Its colour.
 * @param mid   Its middle column.
 * @param y     Its top edge.
 */
static void text_is(const seen_t *n, const char *words, uint32_t rgb, float mid, float y)
{
    const kstage_node_t *const t = text_of(n, words, rgb);

    TEST_ASSERT_NOT_NULL_MESSAGE(t, words);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(mid, t->x + (float)(t->mask.w / 2U), words);
    TEST_ASSERT_EQUAL_FLOAT_MESSAGE(y, t->y, words);
}

/**
 * @brief Check a rectangle is a button's pill.
 * @param r   It.
 * @param x   Its left edge.
 * @param w   Its width.
 * @param rgb Its colour.
 */
static void pill_is(const kstage_node_t *r, float x, float w, uint32_t rgb)
{
    TEST_ASSERT_EQUAL_FLOAT(x, r->x);
    TEST_ASSERT_EQUAL_FLOAT(340.0f, r->y);
    TEST_ASSERT_EQUAL_FLOAT(w, r->w);
    TEST_ASSERT_EQUAL_FLOAT(72.0f, r->h);
    TEST_ASSERT_EQUAL_HEX32(rgb, r->rgb);
}

TEST_CASE("the notice is a sheet, a battery, its words and OK, 6 passes", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_FALSE(kode_system_notice_up(s));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));

    seen_t const n = seen(s);

    TEST_ASSERT_EQUAL_UINT32(2U, n.rects);
    TEST_ASSERT_EQUAL_UINT32(4U, n.labels);
    TEST_ASSERT_EQUAL_FLOAT((float)KBSP_LCD_H_RES, n.rect[0]->w);
    TEST_ASSERT_EQUAL_FLOAT((float)KBSP_LCD_V_RES, n.rect[0]->h);
    TEST_ASSERT_EQUAL_FLOAT((float)KBSP_LCD_CORNER_R_PX, n.rect[0]->r);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_PAGE, n.rect[0]->rgb);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, n.rect[0]->opacity);
    pill_is(n.rect[1], 117.0f, 175.0f, KUI_PALETTE_BOLD_YELLOW);

    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_BATTERY_W, n.label[0]->mask.w);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_DANGER_RED, n.label[0]->rgb);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_CARD_BATTERY_X, n.label[0]->x);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_CARD_BATTERY_Y, n.label[0]->y);
    /* The words centred under the battery, 34 px a line in the fake's faces, and OK in the middle of its pill. */
    text_is(&n, KUI_NOTICE_CRIT_TITLE, KUI_PALETTE_LIGHT_GREY, 205.0f, 205.0f);
    text_is(&n, KUI_NOTICE_CRIT_LINE1, KUI_PALETTE_MEDIUM_GREY, 205.0f, 253.0f);
    text_is(&n, KUI_NOTICE_CRIT_OK, KUI_PALETTE_SOFT_BLACK, 204.0f, 359.0f);

    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_NOTICE_PASSES, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, s_frame.count);
    TEST_ASSERT_EQUAL(KODE_DENIED,
                      frame_with(app, kode_system_stage(s), (uint16_t)(KODE_SYSTEM_NOTICE_PASSES - 1U), &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_PASSES, why);

    /* Raised while up: nothing changes. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL_UINT32(1U + NOTICE_NODES, kode_stage_read(kode_system_stage(s))->count);

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("taking the notice down leaves the stage empty and frees its masks", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));

    unsigned const frees = fake_psram_free_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_FALSE(kode_system_notice_up(s));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_read(kode_system_stage(s))->count);
    /* The battery's mask and three words'. */
    TEST_ASSERT_EQUAL_UINT(frees + 4U, fake_psram_free_count());

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL_UINT32(1U + NOTICE_NODES, kode_stage_read(kode_system_stage(s))->count);
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a part whose mask PSRAM refuses is left out, the rest shows, said once with the bytes",
          "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    fake_klog_reset();
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));

    seen_t const n = seen(s);

    TEST_ASSERT_EQUAL_UINT32(2U, n.rects);
    TEST_ASSERT_EQUAL_UINT32(3U, n.labels);
    /* The battery's mask, the first asked. */
    TEST_ASSERT_EQUAL_UINT(1U, fake_klog_count());
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "12320 bytes"));
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("parts the stage has no room for are left out, said once", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e    = kode_stages_create();
    kode_system_t *const s    = kode_system_create(e);
    kode_stage_t *const  sys  = kode_system_stage(s);
    uint32_t             node = KSTAGE_NODE_NONE;

    /* Two places left: the group and the sheet. */
    while ( (kode_stage_read(sys)->count + 2U) < KSTAGE_NODES_MAX )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(sys, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE, &node));
    }
    fake_klog_reset();
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));

    seen_t const n = seen(s);

    TEST_ASSERT_EQUAL_UINT32(1U, n.rects);
    TEST_ASSERT_EQUAL_UINT32(0U, n.labels);
    /* The battery, the title, the line and the button: said once, with how many. */
    TEST_ASSERT_EQUAL_UINT(1U, fake_klog_count());
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "4 of its nodes"));

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODES_MAX - 2U, kode_stage_read(sys)->count);
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("the notice stands in front of every other node of the stage", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e     = kode_stages_create();
    kode_system_t *const s     = kode_system_create(e);
    kode_stage_t *const  sys   = kode_system_stage(s);
    uint32_t             under = KSTAGE_NODE_NONE;

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    /* Made after the notice, on the layer a new node takes. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(sys, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE, &under));
    const kstage_t *const k = kode_stage_read(sys);
    uint32_t              notices = 0U;
    bool                  behind  = false;

    for ( uint32_t i = 0U; i < kstage_count(k); i++ )
    {
        const uint32_t n = kstage_node_at(k, i);

        if ( n == under )
        {
            behind = (0U == notices);
        }
        if ( KODE_SYSTEM_NOTICE_LAYER == kstage_node_get(k, n)->layer )
        {
            notices++;
        }
    }
    TEST_ASSERT_TRUE(behind);
    TEST_ASSERT_EQUAL_UINT32(1U + NOTICE_NODES, notices);
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("the sweep's card: the border, the figure, its words and Close, 9 passes", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_FALSE(kode_system_compass_up(s));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_system_buttons(s));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 45U, true));
    TEST_ASSERT_TRUE(kode_system_compass_up(s));
    TEST_ASSERT_EQUAL_UINT32(1U, kode_system_buttons(s));

    seen_t const n = seen(s);

    TEST_ASSERT_EQUAL_UINT32(2U, n.rects);
    TEST_ASSERT_EQUAL_UINT32(7U, n.labels);
    pill_is(n.rect[1], 117.0f, 175.0f, KUI_PALETTE_LIGHT_GREY);
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_RING_W, n.label[0]->mask.w);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_SOFT_BLACK, n.label[0]->rgb);
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_RING_W, n.label[4]->mask.w);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_BOLD_YELLOW, n.label[4]->rgb);
    TEST_ASSERT_NOT_NULL(text_of(&n, "45", KUI_PALETTE_LIGHT_GREY));
    TEST_ASSERT_NOT_NULL(text_of(&n, "%", KUI_PALETTE_MEDIUM_GREY));
    TEST_ASSERT_NOT_NULL(text_of(&n, "Set the compass", KUI_PALETTE_LIGHT_GREY));
    TEST_ASSERT_NOT_NULL(text_of(&n, KODE_CARD_ASK, KUI_PALETTE_MEDIUM_GREY));
    TEST_ASSERT_NOT_NULL(text_of(&n, "Close", KUI_PALETTE_SOFT_BLACK));

    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_COMPASS_PASSES, &why));
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_COMPASS_PASSES, s_frame.count);

    /* Another progress: the same nodes and masks, the still ones untouched, and the figure says it. */
    unsigned const       out   = fake_psram_alloc_count() - fake_psram_free_count();
    const uint8_t *const track = n.label[0]->mask.a8;
    const uint32_t       count = kode_stage_read(kode_system_stage(s))->count;

    for ( uint32_t pct = 46U; 60U >= pct; pct++ )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, pct, true));
    }
    TEST_ASSERT_EQUAL_UINT(out, fake_psram_alloc_count() - fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT32(count, kode_stage_read(kode_system_stage(s))->count);

    seen_t const m = seen(s);

    TEST_ASSERT_EQUAL_PTR(track, m.label[0]->mask.a8);
    TEST_ASSERT_NOT_NULL(text_of(&m, "60", KUI_PALETTE_LIGHT_GREY));
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_COMPASS_PASSES, &why));
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_COMPASS_PASSES, s_frame.count);

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("up together, the notice alone is drawn, and the card under it shows again after it", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 99U, true));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_system_key(s, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_TRUE(kode_system_compass_up(s));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));
    /* BOT answers no card the user cannot see. */
    TEST_ASSERT_EQUAL_UINT32(0U, kode_system_key(s, false));
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_PASSES_MOST, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, s_frame.count);

    /* Every node of the card is behind every node of the notice. */
    const kstage_t *const k        = kode_stage_read(kode_system_stage(s));
    bool                  in_front = false;

    for ( uint32_t i = 0U; i < k->count; i++ )
    {
        const bool notice = (KODE_SYSTEM_NOTICE_LAYER == k->node[k->order[i]].layer);

        TEST_ASSERT_FALSE(in_front && !notice);
        in_front = in_front || notice;
    }

    /* Another progress and another card under the notice stay hidden. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 100U, true));
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_PASSES_MOST, &why));
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, s_frame.count);
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_METAL, 80U, true));
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_PASSES_MOST, &why));
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, s_frame.count);

    /* The notice closed: the card is drawn whole. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_PASSES_MOST, &why));
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_COMPASS_PASSES, s_frame.count);

    /* The card taken down under the notice: the notice is whole. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, "", 0U, false));
    TEST_ASSERT_FALSE(kode_system_compass_up(s));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_NOTICE_PASSES, &why));
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, s_frame.count);

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("taking both down leaves the stage empty and gives every mask back", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    unsigned const       out = fake_psram_alloc_count() - fake_psram_free_count();

    /* Down while down: nothing. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 0U, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 42U, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 43U, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_MORE, 43U, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 0U, false));
    TEST_ASSERT_FALSE(kode_system_notice_up(s));
    TEST_ASSERT_FALSE(kode_system_compass_up(s));

    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_read(kode_system_stage(s))->count);
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), 0U, &why));
    TEST_ASSERT_EQUAL_UINT16(1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT(out, fake_psram_alloc_count() - fake_psram_free_count());

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a card a mask of which was refused is whole at its next progress", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 45U, true));
    fake_psram_refuse(0U);
    TEST_ASSERT_EQUAL_UINT32(6U, seen(s).labels);
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_ASK, 46U, true));
    TEST_ASSERT_EQUAL_UINT32(7U, seen(s).labels);
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("the system stage refuses a NULL engine, a NULL stage and a NULL line", "[kode_system]")
{
    TEST_ASSERT_NULL(kode_system_create(NULL));
    TEST_ASSERT_NULL(kode_system_stage(NULL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_system_critical(NULL, true));
    TEST_ASSERT_FALSE(kode_system_notice_up(NULL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_system_compass(NULL, KODE_CARD_ASK, 0U, true));
    TEST_ASSERT_FALSE(kode_system_compass_up(NULL));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_system_buttons(NULL));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_system_key(NULL, false));
    kode_system_free(NULL);

    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    TEST_ASSERT_EQUAL(KODE_DENIED, kode_system_compass(s, NULL, 0U, true));
    TEST_ASSERT_FALSE(kode_system_compass_up(s));
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a failure that turning again mends has Close and Retry; the other, OK alone", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_MORE, 62U, true));
    TEST_ASSERT_EQUAL_UINT32(2U, kode_system_buttons(s));

    seen_t n = seen(s);

    TEST_ASSERT_EQUAL_UINT32(3U, n.rects);
    pill_is(n.rect[1], 24.0f, 173.0f, KUI_PALETTE_LIGHT_GREY);
    pill_is(n.rect[2], 213.0f, 173.0f, KUI_PALETTE_BOLD_YELLOW);
    TEST_ASSERT_NOT_NULL(text_of(&n, "Couldn't set the compass", KUI_PALETTE_LIGHT_GREY));
    TEST_ASSERT_NOT_NULL(text_of(&n, "Retry", KUI_PALETTE_SOFT_BLACK));
    TEST_ASSERT_NULL(text_of(&n, "62", KUI_PALETTE_LIGHT_GREY));

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_FAILED, 0U, true));
    n = seen(s);
    TEST_ASSERT_EQUAL_UINT32(2U, n.rects);
    pill_is(n.rect[1], 117.0f, 175.0f, KUI_PALETTE_BOLD_YELLOW);
    TEST_ASSERT_EQUAL_UINT32(2U, n.labels);

    /* Ready: the whole border in green and no button. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, KODE_CARD_READY, 100U, true));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_system_buttons(s));
    n = seen(s);
    TEST_ASSERT_EQUAL_UINT32(1U, n.rects);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_OK_GREEN, n.label[0]->rgb);

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, "", 0U, false));
    TEST_ASSERT_FALSE(kode_system_compass_up(s));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_read(kode_system_stage(s))->count);
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}
