/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_system_stage.c
 * @brief kode_screen's system stage: the critical battery notice as nodes,
 *        its words, its passes, a mask PSRAM refuses, and the stage it leaves.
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
#include "kode_stage.h"
#include "kode_system_stage.h"
#include "kstage_node.h"
#include "kstage_px.h"
#include "kui_notice.h"

#define LINES      5U    /**< The notice's lines: title, sub-title, two lines and the note. */
#define FAKE_CHAR  10U   /**< fake_kui_text.c's advance a character, px. */
#define FAKE_GLYPH 24U   /**< fake_kui_text.c's glyph side, px. */
#define DISC_CX    88U   /**< The disc's centre column: the sheet's 32 and half of its 112. */
#define DISC_CY    112U  /**< Its centre row: the sheet's 56 and half of its 112. */
#define NO_LINE    LINES /**< A line the notice does not show. */

/** @brief The frame, off the stack: it is tens of kilobytes. */
static kdrv_compose_frame_t s_frame;

/** @brief Where frames draw: a glass-sized RGB565 picture whole cache lines long. */
static kdrv_compose_pic_t s_dst;

/** @brief One line of the notice as a case expects it. */
typedef struct {
    const char *text; /**< Its words. */
    float       x;    /**< Its place's left edge. */
    float       y;    /**< Its place's top edge. */
    uint32_t    rgb;  /**< Its colour. */
} line_t;

/** @brief The notice's lines as kui_sheet_create() places them and kscreen's notice colours them. */
static const line_t LINE[LINES] = {
    { KUI_NOTICE_CRIT_TITLE, 160.0f, 80.0f, KUI_PALETTE_LIGHT_GREY },
    { KUI_NOTICE_CRIT_SUB, 160.0f, 121.0f, KUI_PALETTE_DANGER_RED },
    { KUI_NOTICE_CRIT_LINE1, 32.0f, 188.0f, KUI_PALETTE_LIGHT_GREY },
    { KUI_NOTICE_CRIT_LINE2, 32.0f, 218.0f, KUI_PALETTE_LIGHT_GREY },
    { KUI_NOTICE_CRIT_NOTE, 32.0f, 262.0f, KUI_PALETTE_MEDIUM_GREY },
};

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

/**
 * @brief Which of the notice's lines a label is, by its place and colour.
 * @param n The label.
 * @return Its index in LINE; NO_LINE for none.
 */
static uint32_t line_of(const kstage_node_t *n)
{
    uint32_t at = NO_LINE;

    for ( uint32_t i = 0U; i < LINES; i++ )
    {
        if ( (LINE[i].x == n->x) && (LINE[i].y == n->y) && (LINE[i].rgb == n->rgb) )
        {
            at = i;
        }
    }
    return at;
}

/** @brief The notice's nodes as one case reads them. */
typedef struct {
    uint32_t             groups;        /**< Groups. */
    uint32_t             rects;         /**< Rectangles. */
    uint32_t             discs;         /**< The sheet's disc: a dark rectangle 112 px square. */
    uint32_t             glyphs;        /**< Labels in the danger colour as big as the glyph. */
    uint32_t             other;         /**< Any other node. */
    bool                 line[LINES];   /**< Each line shown. */
    uint32_t             mask_w[LINES]; /**< Each line's mask's width. */
    const kstage_node_t *rect;          /**< The sheet's rectangle. */
    const kstage_node_t *disc;          /**< The disc's. */
    uint32_t             disc_at;       /**< The disc's place in draw order. */
    uint32_t             glyph_at;      /**< The glyph's. */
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
        const kstage_node_t *const n  = &k->node[k->order[i]];
        uint32_t const             at = line_of(n);

        if ( KSTAGE_NODE_GROUP == n->kind )
        {
            out.groups++;
        }
        else if ( (KSTAGE_NODE_RECT == n->kind) && (112.0f == n->w) )
        {
            out.discs++;
            out.disc    = n;
            out.disc_at = i;
        }
        else if ( KSTAGE_NODE_RECT == n->kind )
        {
            out.rects++;
            out.rect = n;
        }
        else if ( (KSTAGE_NODE_LABEL == n->kind) && (KUI_PALETTE_DANGER_RED == n->rgb) && (FAKE_GLYPH == n->mask.w) )
        {
            /* Centred in the sheet's disc at (32, 56), 112 px: 56 - 20 in from each edge. */
            TEST_ASSERT_EQUAL_FLOAT((float)(DISC_CX - (FAKE_GLYPH / 2U)), n->x);
            TEST_ASSERT_EQUAL_FLOAT((float)(DISC_CY - (FAKE_GLYPH / 2U)), n->y);
            out.glyphs++;
            out.glyph_at = i;
        }
        else if ( (KSTAGE_NODE_LABEL == n->kind) && (NO_LINE != at) && (NULL != n->mask.a8) )
        {
            out.line[at]   = true;
            out.mask_w[at] = n->mask.w;
        }
        else
        {
            out.other++;
        }
    }
    return out;
}

TEST_CASE("the notice is a sheet, a disc, a glyph and five lines, 8 passes", "[kode_system]")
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

    TEST_ASSERT_EQUAL_UINT32(1U, n.groups);
    TEST_ASSERT_EQUAL_UINT32(1U, n.rects);
    TEST_ASSERT_EQUAL_UINT32(1U, n.discs);
    TEST_ASSERT_EQUAL_UINT32(1U, n.glyphs);
    TEST_ASSERT_EQUAL_UINT32(0U, n.other);
    for ( uint32_t i = 0U; i < LINES; i++ )
    {
        TEST_ASSERT_TRUE_MESSAGE(n.line[i], LINE[i].text);
    }

    /* The sheet: the glass's size, black and opaque, the glass's corners. */
    TEST_ASSERT_EQUAL_FLOAT((float)KBSP_LCD_H_RES, n.rect->w);
    TEST_ASSERT_EQUAL_FLOAT((float)KBSP_LCD_V_RES, n.rect->h);
    TEST_ASSERT_EQUAL_FLOAT((float)KBSP_LCD_CORNER_R_PX, n.rect->r);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_PAGE, n.rect->rgb);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, n.rect->opacity);

    /* The disc behind the glyph: 112 px at (32, 56), a row's dark grey, round, made before the glyph. */
    TEST_ASSERT_EQUAL_FLOAT(32.0f, n.disc->x);
    TEST_ASSERT_EQUAL_FLOAT(56.0f, n.disc->y);
    TEST_ASSERT_EQUAL_FLOAT(112.0f, n.disc->h);
    TEST_ASSERT_TRUE(n.disc->r >= 56.0f);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_ROW_DARK, n.disc->rgb);
    TEST_ASSERT_EQUAL_UINT8(KSTAGE_OPAQUE, n.disc->opacity);
    TEST_ASSERT_LESS_THAN_UINT32(n.glyph_at, n.disc_at);

    /* The app's background is one pass; the notice takes eight, and not one more. */
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_NOTICE_PASSES, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, s_frame.count);
    TEST_ASSERT_EQUAL(KODE_DENIED,
                      frame_with(app, kode_system_stage(s), (uint16_t)(KODE_SYSTEM_NOTICE_PASSES - 1U), &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_PASSES, why);

    /* Raised while up: nothing changes. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL_UINT32(1U + 2U + 1U + LINES, kode_stage_read(kode_system_stage(s))->count);

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("the notice's words are kui_notice.h's", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));

    seen_t const n = seen(s);

    /* The fake writer gives every character 10 px: each mask is as wide as its words. */
    for ( uint32_t i = 0U; i < LINES; i++ )
    {
        TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)strlen(LINE[i].text) * FAKE_CHAR, n.mask_w[i], LINE[i].text);
    }
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("taking the notice down leaves the stage empty and frees its masks", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    /* Down while down: nothing. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));

    unsigned const frees = fake_psram_free_count();

    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_FALSE(kode_system_notice_up(s));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_read(kode_system_stage(s))->count);
    /* Every line's mask goes; the glyph's copy is the engine's and stays. */
    TEST_ASSERT_EQUAL_UINT(frees + LINES, fake_psram_free_count());

    /* Raised a second time, it is whole. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL_UINT32(1U + 2U + 1U + LINES, kode_stage_read(kode_system_stage(s))->count);
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a line whose mask PSRAM refuses is left out, the rest shows, said once with the bytes",
          "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    /* Raised once, the glyph's copy is the engine's: raised a second time, the texts alone allocate. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    fake_klog_reset();
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));

    seen_t const n = seen(s);

    TEST_ASSERT_EQUAL_UINT32(1U, n.rects);
    TEST_ASSERT_EQUAL_UINT32(1U, n.discs);
    TEST_ASSERT_EQUAL_UINT32(1U, n.glyphs);
    TEST_ASSERT_FALSE(n.line[0]);
    for ( uint32_t i = 1U; i < LINES; i++ )
    {
        TEST_ASSERT_TRUE_MESSAGE(n.line[i], LINE[i].text);
    }

    /* Said once, with the bytes asked: the title's mask, 7 characters of 10 px by the fake's 34 px line. */
    TEST_ASSERT_EQUAL_UINT(1U, fake_klog_count());
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "2380 bytes"));

    /* The notice less a line: seven passes. */
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_NOTICE_PASSES, &why));
    TEST_ASSERT_EQUAL_UINT16(KODE_SYSTEM_NOTICE_PASSES, s_frame.count);

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a disc and lines the stage has no room for are left out, said once", "[kode_system]")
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
    TEST_ASSERT_EQUAL_UINT32(0U, n.discs);
    TEST_ASSERT_EQUAL_UINT32(0U, n.glyphs);
    for ( uint32_t i = 0U; i < LINES; i++ )
    {
        TEST_ASSERT_FALSE_MESSAGE(n.line[i], LINE[i].text);
    }

    /* The disc, the glyph and the five lines: said once, with how many. */
    TEST_ASSERT_EQUAL_UINT(1U, fake_klog_count());
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "7 of its nodes"));

    /* Taken down, every line's mask given back: none was kept. */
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
    TEST_ASSERT_EQUAL(under, kstage_node_at(kode_stage_read(sys), 0U));
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("the system stage refuses a NULL engine and a NULL stage", "[kode_system]")
{
    TEST_ASSERT_NULL(kode_system_create(NULL));
    TEST_ASSERT_NULL(kode_system_stage(NULL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_system_critical(NULL, true));
    TEST_ASSERT_FALSE(kode_system_notice_up(NULL));
    kode_system_free(NULL);
}
