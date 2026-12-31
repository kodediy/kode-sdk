/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_system_stage.c
 * @brief kode_screen's system stage: the critical battery notice and the
 *        compass page as nodes, their words, their passes, a mask PSRAM or a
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
#include "kode_stage.h"
#include "kode_look.h"
#include "kode_system_stage.h"
#include "kode_wdesc.h"
#include "kode_wstage.h"
#include "kstage_node.h"
#include "kstage_px.h"
#include "kui_notice.h"

#define LINES      5U    /**< The notice's lines: title, sub-title, two lines and the note. */
#define FAKE_CHAR  10U   /**< fake_kui_text.c's advance a character, px. */
#define FAKE_GLYPH 24U   /**< fake_kui_text.c's glyph side, px. */
#define DISC_CX    88U   /**< The disc's centre column: the sheet's 32 and half of its 112. */
#define DISC_CY    112U  /**< Its centre row: the sheet's 56 and half of its 112. */
#define NO_LINE    LINES /**< A line the notice does not show. */
#define COLUMN     2U    /**< The compass page's column: a group that clips and one that scrolls, kept while it is down. */
#define PAGE_LINE  "Turn the Dot in every direction" /**< What kode_compass.c asks first. */
#define PAGE_PCT   42U   /**< A progress, per cent. */
#define PAGE_LABELS 4U   /**< The page's labels that draw: the title, the line, the number and the unit. */

/** @brief The frame, off the stack: it is tens of kilobytes. */
static kdrv_compose_frame_t s_frame;

/** @brief Where frames draw: a glass-sized RGB888 picture whole cache lines long. */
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
        s_dst.bytes = (((KBSP_LCD_H_RES * KBSP_LCD_V_RES * KDRV_COMPOSE_PX24_BYTES) + KDRV_COMPOSE_ALIGN) - 1U)
                      & ~(KDRV_COMPOSE_ALIGN - 1U);
        s_dst.px    = (uint8_t *)aligned_alloc(KDRV_COMPOSE_ALIGN, s_dst.bytes);
        s_dst.w     = (uint16_t)KBSP_LCD_H_RES;
        s_dst.h     = (uint16_t)KBSP_LCD_V_RES;
        s_dst.fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB888;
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

    TEST_ASSERT_EQUAL_UINT32(1U + COLUMN, n.groups);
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
    TEST_ASSERT_EQUAL_UINT32(COLUMN + 1U + 2U + 1U + LINES, kode_stage_read(kode_system_stage(s))->count);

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
    TEST_ASSERT_EQUAL_UINT32(COLUMN, kode_stage_read(kode_system_stage(s))->count);
    /* Every line's mask goes; the glyph's copy is the engine's and stays. */
    TEST_ASSERT_EQUAL_UINT(frees + LINES, fake_psram_free_count());

    /* Raised a second time, it is whole. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL_UINT32(COLUMN + 1U + 2U + 1U + LINES, kode_stage_read(kode_system_stage(s))->count);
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
    TEST_ASSERT_EQUAL_UINT32(1U + 2U + 1U + LINES, notices);
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

/**
 * @brief Whether two nodes are drawn the same: kind, place, size, colour, layer and mask.
 * @param a One.
 * @param b The other.
 */
static void same_node(const kstage_node_t *a, const kstage_node_t *b)
{
    TEST_ASSERT_EQUAL(a->kind, b->kind);
    TEST_ASSERT_EQUAL(a->visible, b->visible);
    TEST_ASSERT_EQUAL(a->clip, b->clip);
    TEST_ASSERT_EQUAL_INT32(a->layer, b->layer);
    TEST_ASSERT_EQUAL_FLOAT(a->x, b->x);
    TEST_ASSERT_EQUAL_FLOAT(a->y, b->y);
    TEST_ASSERT_EQUAL_FLOAT(a->w, b->w);
    TEST_ASSERT_EQUAL_FLOAT(a->h, b->h);
    TEST_ASSERT_EQUAL_HEX32(a->rgb, b->rgb);
    TEST_ASSERT_EQUAL_INT32(a->ox, b->ox);
    TEST_ASSERT_EQUAL_INT32(a->oy, b->oy);
    TEST_ASSERT_EQUAL(NULL == a->mask.a8, NULL == b->mask.a8);
    TEST_ASSERT_EQUAL_UINT32(a->mask.w, b->mask.w);
    TEST_ASSERT_EQUAL_UINT32(a->mask.h, b->mask.h);
}

/**
 * @brief The labels of a stage that draw a mask, below the notice's layer.
 * @param k   The stage.
 * @param rgb Counts those of this colour.
 * @param of  Receives how many of them are of @p rgb.
 * @return How many draw.
 */
static uint32_t page_labels(const kstage_t *k, uint32_t rgb, uint32_t *of)
{
    uint32_t n = 0U;

    *of = 0U;
    for ( uint32_t i = 0U; i < k->count; i++ )
    {
        const kstage_node_t *const nd = &k->node[k->order[i]];

        if ( (KSTAGE_NODE_LABEL == nd->kind) && (NULL != nd->mask.a8) && (KODE_SYSTEM_NOTICE_LAYER != nd->layer) )
        {
            n++;
            if ( rgb == nd->rgb )
            {
                *of += 1U;
            }
        }
    }
    return n;
}

TEST_CASE("the compass page is a title, a line and a value with %", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_wstage_t *const w   = kode_wstage_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    uint32_t             yel = 0U;
    kode_wdesc_t         d;

    TEST_ASSERT_FALSE(kode_system_compass_up(s));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, PAGE_LINE, PAGE_PCT, true));
    TEST_ASSERT_TRUE(kode_system_compass_up(s));
    TEST_ASSERT_FALSE(kode_system_notice_up(s));

    /* The page is what the widget stage draws of a screen of few widgets:
     * "Compass" over a line and a value of the progress with "%". */
    (void)memset(&d, 0, sizeof(d));
    (void)strcpy(d.title, "Compass");
    d.count   = 2U;
    d.mode    = KODE_LOOK_FEW;
    d.kind[0] = (uint8_t)KODE_WIDGET_KIND_TEXT;
    d.kind[1] = (uint8_t)KODE_WIDGET_KIND_VALUE;
    (void)strcpy(d.text[0], PAGE_LINE);
    (void)strcpy(d.text[1], "42");
    (void)strcpy(d.unit[1], "%");
    for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
    {
        d.color[i] = KODE_WIDGET_COLOR_KIT;
    }
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(w, &d));

    const kstage_t *const got  = kode_stage_read(kode_system_stage(s));
    const kstage_t *const want = kode_stage_read(kode_wstage_stage(w));

    TEST_ASSERT_EQUAL_UINT32(want->count, got->count);
    for ( uint32_t i = 0U; i < want->count; i++ )
    {
        same_node(&want->node[want->order[i]], &got->node[got->order[i]]);
    }

    /* Four labels draw: the title and the unit in the look's yellow, the line and the number light grey. */
    TEST_ASSERT_EQUAL_UINT32(PAGE_LABELS, page_labels(got, KUI_PALETTE_BOLD_YELLOW, &yel));
    TEST_ASSERT_EQUAL_UINT32(2U, yel);
    TEST_ASSERT_EQUAL_UINT32(PAGE_LABELS, page_labels(got, KUI_PALETTE_LIGHT_GREY, &yel));
    TEST_ASSERT_EQUAL_UINT32(2U, yel);

    /* No background of its own: the app's background and four passes. */
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_COMPASS_PASSES, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_COMPASS_PASSES, s_frame.count);

    /* A new progress: the same page, its number says it. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, PAGE_LINE, 7U, true));
    TEST_ASSERT_EQUAL_UINT32(want->count, got->count);
    (void)strcpy(d.text[1], "7");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(w, &d));
    for ( uint32_t i = 0U; i < want->count; i++ )
    {
        same_node(&want->node[want->order[i]], &got->node[got->order[i]]);
    }

    kode_wstage_free(w);
    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("both up ask no more than KODE_SYSTEM_PASSES_MOST, the notice in front", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    uint32_t             of  = 0U;

    /* A line with a number in it asks no pass more. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, "Turn it 3 more times", 99U, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_TRUE(kode_system_compass_up(s));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));
    TEST_ASSERT_EQUAL_UINT32(PAGE_LABELS, page_labels(kode_stage_read(kode_system_stage(s)), 0U, &of));

    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_PASSES_MOST, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES + KODE_SYSTEM_COMPASS_PASSES, s_frame.count);
    TEST_ASSERT_TRUE((KODE_SYSTEM_NOTICE_PASSES + KODE_SYSTEM_COMPASS_PASSES) <= KODE_SYSTEM_PASSES_MOST);

    /* Every node of the page is behind every node of the notice. */
    const kstage_t *const k        = kode_stage_read(kode_system_stage(s));
    bool                  in_front = false;

    for ( uint32_t i = 0U; i < k->count; i++ )
    {
        const bool notice = (KODE_SYSTEM_NOTICE_LAYER == k->node[k->order[i]].layer);

        TEST_ASSERT_FALSE(in_front && !notice);
        in_front = in_front || notice;
    }

    /* The page taken down under the notice: the notice is whole. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, PAGE_LINE, 0U, false));
    TEST_ASSERT_FALSE(kode_system_compass_up(s));
    TEST_ASSERT_TRUE(kode_system_notice_up(s));
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), (uint16_t)KODE_SYSTEM_NOTICE_PASSES, &why));
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, s_frame.count);

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("taking both down leaves the stage empty", "[kode_system]")
{
    fake_psram_reset();

    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  app = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    kode_system_t *const s   = kode_system_create(e);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    unsigned const       out = fake_psram_alloc_count() - fake_psram_free_count();

    /* Down while down: nothing. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, PAGE_LINE, 0U, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, PAGE_LINE, PAGE_PCT, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, true));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(s, false));
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_compass(s, PAGE_LINE, 0U, false));
    TEST_ASSERT_FALSE(kode_system_notice_up(s));
    TEST_ASSERT_FALSE(kode_system_compass_up(s));

    /* The page's column alone, which draws nothing; every mask given back
     * but the glyph's copy, which is the engine's. */
    TEST_ASSERT_EQUAL_UINT32(COLUMN, kode_stage_read(kode_system_stage(s))->count);
    TEST_ASSERT_EQUAL(KODE_OK, frame_with(app, kode_system_stage(s), 0U, &why));
    TEST_ASSERT_EQUAL_UINT16(1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT(out + 1U, fake_psram_alloc_count() - fake_psram_free_count());

    kode_system_free(s);
    kode_stage_free(app);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("the system stage refuses a NULL engine, a NULL stage and a NULL line", "[kode_system]")
{
    TEST_ASSERT_NULL(kode_system_create(NULL));
    TEST_ASSERT_NULL(kode_system_stage(NULL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_system_critical(NULL, true));
    TEST_ASSERT_FALSE(kode_system_notice_up(NULL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_system_compass(NULL, PAGE_LINE, 0U, true));
    TEST_ASSERT_FALSE(kode_system_compass_up(NULL));
    kode_system_free(NULL);

    fake_psram_reset();

    kode_stages_t *const e = kode_stages_create();
    kode_system_t *const s = kode_system_create(e);

    TEST_ASSERT_EQUAL(KODE_DENIED, kode_system_compass(s, NULL, 0U, true));
    TEST_ASSERT_FALSE(kode_system_compass_up(s));
    kode_system_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}
