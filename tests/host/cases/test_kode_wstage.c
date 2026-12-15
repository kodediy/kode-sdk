/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_wstage.c
 * @brief The widget stage: a kept screen's title, column and still widgets
 *        as stage nodes, the masks its labels hold, and the table that maps
 *        a node back to its widget.
 *
 * kui_text is the fake: every character 10 px wide, every line 34 px tall,
 * its baseline at the line's foot, every glyph image a 24 px square.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_compose_frame.h"
#include "khal_system.h"
#include "kode_look.h"
#include "kode_screen_priv.h"
#include "kode_stage.h"
#include "kode_wdesc.h"
#include "kode_wstage.h"
#include "kstage_node.h"
#include "kui_glyph_names.h"
#include "kui_tokens.h"
#include "stage_support.h"

#define CHAR_W     10     /**< The fake's advance. */
#define LINE_H     34     /**< The fake's line. */
#define YELLOW     KUI_PALETTE_BOLD_YELLOW /**< The look's colour. */
#define ROWS_OVER  10U    /**< Texts that overflow a titled body among many. */
#define PIC_W      40U    /**< A picture's width. */
#define PIC_H      30U    /**< Its height. */
#define CAN_W      100U   /**< A canvas's width. */
#define CAN_H      50U    /**< Its height. */
#define ARGB_BYTES 4U     /**< Bytes of an ARGB8888 pixel. */
#define SCROLL_TO  100.0f /**< How far a case scrolls the column. */

/** @brief Two images a glyph is drawn as: the fake reads none of their bytes. */
static const uint8_t s_glyph_img[2];

/** @brief A glyph's row of images, as kui_glyph_row() hands one: drawn at two sizes. */
static const void *const s_glyph_row[KUI_GLYPH_SIZE_COUNT] = { NULL, &s_glyph_img[0], NULL, &s_glyph_img[1], NULL, NULL };

/** @brief The case's engine, widget stage and description. */
static kode_stages_t *s_e;
static kode_wstage_t *s_w;
static kode_wdesc_t   s_d;

/** @brief A fresh engine, widget stage and empty description, the fakes reset. */
static void fresh(void)
{
    fake_psram_reset();
    fake_klog_reset();
    s_e = kode_stages_create();
    TEST_ASSERT_NOT_NULL(s_e);
    s_w = kode_wstage_create(s_e);
    TEST_ASSERT_NOT_NULL(s_w);
    (void)memset(&s_d, 0, sizeof(s_d));
    for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
    {
        s_d.color[i] = KODE_WIDGET_COLOR_KIT;
    }
}

/** @brief Free the case's widget stage and engine. */
static void done(void)
{
    kode_wstage_free(s_w);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(s_e));
    s_w = NULL;
    s_e = NULL;
}

/** @brief Add a widget of @p kind saying @p text; the mode follows the widgets. */
static uint32_t add(uint8_t kind, const char *text)
{
    const uint32_t i = s_d.count;

    s_d.kind[i] = kind;
    (void)strncpy(s_d.text[i], text, KODE_SCREEN_TEXT_MAX - 1U);
    s_d.count++;
    s_d.mode = kode_look_mode_of(s_d.flag, s_d.count);
    return i;
}

/** @brief The stage the widget stage keeps. */
static const kstage_t *nodes(void)
{
    return kode_stage_read(kode_wstage_stage(s_w));
}

/** @brief The node of widget @p i that is its part @p part; KSTAGE_NODE_NONE for none. */
static uint32_t part_node(uint32_t i, uint32_t part)
{
    const kstage_t *const k     = nodes();
    uint32_t              found = KSTAGE_NODE_NONE;

    for ( uint32_t j = 0U; j < kstage_count(k); j++ )
    {
        const uint32_t n = kstage_node_at(k, j);
        uint32_t       p = KODE_WSTAGE_PARTS;

        if ( (i == kode_wstage_widget_of(s_w, n, &p)) && (part == p) )
        {
            found = n;
        }
    }
    return found;
}

/** @brief The node of widget @p i that is its part @p part, which must exist. */
static const kstage_node_t *part_of(uint32_t i, uint32_t part)
{
    const kstage_node_t *const n = kstage_node_get(nodes(), part_node(i, part));

    TEST_ASSERT_NOT_NULL(n);
    return n;
}

TEST_CASE("a title-only screen is a group and a label, one pass", "[kode_wstage]")
{
    uint32_t n = 0U;
    uint32_t p = 0U;

    fresh();
    (void)strcpy(s_d.title, "Hi");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    kode_wstage_count(s_w, &n, &p);
    /* The title's group and label, and the column's two groups. */
    TEST_ASSERT_EQUAL_UINT32(4U, n);
    TEST_ASSERT_EQUAL_UINT32(1U, p);
    done();
}

TEST_CASE("a word text takes no touch, a named text takes it", "[kode_wstage]")
{
    fresh();
    const uint32_t words = add(KODE_WIDGET_KIND_TEXT, "hello there");
    const uint32_t named = add(KODE_WIDGET_KIND_TEXT, "Temp: 21 C");

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_FALSE(part_of(words, KODE_WSTAGE_PART_INK)->touch);
    TEST_ASSERT_FALSE(part_of(words, KODE_WSTAGE_PART_MARK)->touch);
    TEST_ASSERT_TRUE(part_of(named, KODE_WSTAGE_PART_INK)->touch);
    TEST_ASSERT_TRUE(part_of(named, KODE_WSTAGE_PART_MARK)->touch);
    done();
}

TEST_CASE("a named text's number is a second label in yellow over the same box", "[kode_wstage]")
{
    fresh();
    (void)add(KODE_WIDGET_KIND_TEXT, "hello there");
    const uint32_t named = add(KODE_WIDGET_KIND_TEXT, "Temp: 21 C");

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *const ink  = part_of(named, KODE_WSTAGE_PART_INK);
    const kstage_node_t *const mark = part_of(named, KODE_WSTAGE_PART_MARK);

    TEST_ASSERT_EQUAL_HEX32(YELLOW, mark->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_LIGHT_GREY, ink->rgb);
    TEST_ASSERT_NOT_NULL(ink->mask.a8);
    TEST_ASSERT_NOT_NULL(mark->mask.a8);
    TEST_ASSERT_EQUAL_FLOAT(ink->x, mark->x);
    TEST_ASSERT_EQUAL_FLOAT(ink->y, mark->y);
    TEST_ASSERT_EQUAL_INT32(ink->ox, mark->ox);
    TEST_ASSERT_EQUAL_INT32(ink->oy, mark->oy);
    TEST_ASSERT_EQUAL_UINT32(ink->mask.w, mark->mask.w);

    /* Centred across the body, the line starts a column into its mask: T at 1, "21" at 61, C at 91. */
    const uint32_t T  = 1U;
    const uint32_t N  = T + (6U * (uint32_t)CHAR_W);
    const uint32_t C  = T + (9U * (uint32_t)CHAR_W);

    TEST_ASSERT_EQUAL_HEX8(0xFFU, ink->mask.a8[T]);
    TEST_ASSERT_EQUAL_HEX8(0x00U, mark->mask.a8[T]);
    TEST_ASSERT_EQUAL_HEX8(0x00U, ink->mask.a8[N]);
    TEST_ASSERT_EQUAL_HEX8(0xFFU, mark->mask.a8[N]);
    TEST_ASSERT_EQUAL_HEX8(0xFFU, ink->mask.a8[C]);
    TEST_ASSERT_EQUAL_HEX8(0x00U, mark->mask.a8[C]);
    done();
}

TEST_CASE("a value with its unit beside, and under in the 64 px face", "[kode_wstage]")
{
    fresh();
    const uint32_t v = add(KODE_WIDGET_KIND_VALUE, "21");

    (void)strcpy(s_d.unit[v], "C");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *num  = part_of(v, KODE_WSTAGE_PART_NUMBER);
    const kstage_node_t *unit = part_of(v, KODE_WSTAGE_PART_UNIT);

    TEST_ASSERT_EQUAL_FLOAT(num->y, unit->y);
    TEST_ASSERT_EQUAL_FLOAT(num->x + (float)(2 * CHAR_W) + (float)KODE_LOOK_UNIT_GAP, unit->x);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, unit->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_LIGHT_GREY, num->rgb);

    /* 33 digits and a unit are wider than the body in every face: the unit goes under, centred. */
    (void)strcpy(s_d.text[v], "123456789012345678901234567890123");
    (void)strcpy(s_d.unit[v], "km");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, v));
    num  = part_of(v, KODE_WSTAGE_PART_NUMBER);
    unit = part_of(v, KODE_WSTAGE_PART_UNIT);
    TEST_ASSERT_EQUAL_FLOAT(num->y + (float)LINE_H, unit->y);
    TEST_ASSERT_EQUAL_FLOAT((float)((KODE_LOOK_BODY_W - (33 * CHAR_W)) / 2), num->x);
    TEST_ASSERT_EQUAL_FLOAT((float)((KODE_LOOK_BODY_W - (2 * CHAR_W)) / 2), unit->x);
    done();
}

TEST_CASE("an icon names the shared glyph copy: two icons of one glyph make one copy", "[kode_wstage]")
{
    fresh();
    const void *const row = (const void *)s_glyph_row;
    const uint32_t    a   = add(KODE_WIDGET_KIND_ICON, "");
    const uint32_t    b   = add(KODE_WIDGET_KIND_ICON, "");

    s_d.icon[a] = row;
    s_d.icon[b] = row;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_UINT32(1U, stage_support_shapes(s_e, KODE_STAGE_SHAPE_GLYPH));

    const kstage_node_t *const ga = part_of(a, KODE_WSTAGE_PART_GLYPH);
    const kstage_node_t *const gb = part_of(b, KODE_WSTAGE_PART_GLYPH);

    TEST_ASSERT_NOT_NULL(ga->mask.a8);
    TEST_ASSERT_EQUAL_PTR(ga->mask.a8, gb->mask.a8);
    TEST_ASSERT_FALSE(ga->touch);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_LIGHT_GREY, ga->rgb);
    done();
}

TEST_CASE("a picture is a BGRA canvas, a canvas RGB565; a whole-glass canvas sits at (0, 0) outside the column", "[kode_wstage]")
{
    fresh();
    kode_canvasbuf_screen_changed(0U, 1U);

    const uint32_t pic   = add(KODE_WIDGET_KIND_IMAGE, "");
    const uint32_t can   = add(KODE_WIDGET_KIND_CANVAS, "");
    const uint32_t whole = add(KODE_WIDGET_KIND_CANVAS, "");
    uint8_t *const argb  = (uint8_t *)khal_alloc_psram(KODE_CANVAS_ALIGN, PIC_W * PIC_H * ARGB_BYTES);

    TEST_ASSERT_NOT_NULL(argb);
    s_d.buf[pic]   = kode_canvasbuf_adopt(kode_node_make(0U, 1U, pic), argb, PIC_W, PIC_H);
    s_d.buf[can]   = kode_canvasbuf_open(kode_node_make(0U, 1U, can), CAN_W, CAN_H, NULL);
    s_d.buf[whole] = kode_canvasbuf_open(kode_node_make(0U, 1U, whole), KODE_CANVAS_WIDTH_MAX,
                                         KODE_CANVAS_HEIGHT_MAX, NULL);
    TEST_ASSERT_NOT_NULL(s_d.buf[pic]);
    TEST_ASSERT_NOT_NULL(s_d.buf[can]);
    TEST_ASSERT_NOT_NULL(s_d.buf[whole]);
    for ( uint32_t i = 0U; i < s_d.count; i++ )
    {
        s_d.flag[i] = (uint8_t)KODE_LOOK_WIDGET_PIXELS;
    }
    s_d.mode = kode_look_mode_of(s_d.flag, s_d.count);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *const p = part_of(pic, KODE_WSTAGE_PART_PIXELS);
    const kstage_node_t *const c = part_of(can, KODE_WSTAGE_PART_PIXELS);
    const kstage_node_t *const g = part_of(whole, KODE_WSTAGE_PART_GROUP);

    TEST_ASSERT_EQUAL(KSTAGE_FMT_BGRA8888, p->canvas.fmt);
    TEST_ASSERT_EQUAL_UINT32(PIC_W, p->canvas.w);
    TEST_ASSERT_EQUAL(KSTAGE_FMT_RGB565, c->canvas.fmt);
    TEST_ASSERT_EQUAL_UINT32(CAN_W, c->canvas.w);
    TEST_ASSERT_FALSE(p->touch);
    TEST_ASSERT_FALSE(c->touch);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, g->parent);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, g->x);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, g->y);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, part_of(whole, KODE_WSTAGE_PART_PIXELS)->x);
    TEST_ASSERT_NOT_EQUAL(KSTAGE_NODE_NONE, part_of(pic, KODE_WSTAGE_PART_GROUP)->parent);
    TEST_ASSERT_GREATER_THAN_INT32(part_of(pic, KODE_WSTAGE_PART_PIXELS)->layer, g->layer);
    done();
    kode_canvasbuf_retire(0U, 1U);
}

TEST_CASE("a column that overflows the body clips to it and scroll_max is the overflow", "[kode_wstage]")
{
    fresh();
    (void)strcpy(s_d.title, "List");
    for ( uint32_t i = 0U; i < ROWS_OVER; i++ )
    {
        (void)add(KODE_WIDGET_KIND_TEXT, "row");
    }
    TEST_ASSERT_EQUAL(KODE_LOOK_MANY, s_d.mode);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *const clip = part_of(KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_GROUP);
    kode_look_body_t           across;
    /* A row is a line and its padding; ten of them and nine gaps. */
    const int32_t row  = LINE_H + (2 * (int32_t)KODE_LOOK_ROW_PAD_V);
    const int32_t all  = ((int32_t)ROWS_OVER * row) + (((int32_t)ROWS_OVER - 1) * (int32_t)KODE_LOOK_ROW_GAP);

    kode_look_body(KODE_LOOK_MANY, &across);
    TEST_ASSERT_TRUE(clip->clip);
    TEST_ASSERT_EQUAL_FLOAT((float)across.x, clip->x);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_BODY_Y, clip->y);
    TEST_ASSERT_EQUAL_FLOAT((float)across.w, clip->w);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_BODY_H, clip->h);
    TEST_ASSERT_EQUAL_FLOAT((float)(all - (int32_t)KODE_LOOK_BODY_H), kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_wstage_scroll_max(s_w, 0U));

    kode_wstage_scroll_to(s_w, KODE_WSTAGE_COLUMN, SCROLL_TO);
    TEST_ASSERT_EQUAL_FLOAT(-SCROLL_TO, part_of(KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_CONTENT)->y);
    TEST_ASSERT_EQUAL_FLOAT((float)across.pad, part_of(0U, KODE_WSTAGE_PART_GROUP)->x);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, part_of(0U, KODE_WSTAGE_PART_GROUP)->y);
    TEST_ASSERT_EQUAL_FLOAT((float)(row + (int32_t)KODE_LOOK_ROW_GAP), part_of(1U, KODE_WSTAGE_PART_GROUP)->y);
    done();
}

TEST_CASE("a hidden widget's group is hidden and the column laid again without it", "[kode_wstage]")
{
    fresh();
    (void)add(KODE_WIDGET_KIND_TEXT, "one");
    (void)add(KODE_WIDGET_KIND_TEXT, "two");
    (void)add(KODE_WIDGET_KIND_TEXT, "three");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_FLOAT(2.0f * (float)(LINE_H + (int32_t)KODE_SCREEN_GAP_H),
                            part_of(2U, KODE_WSTAGE_PART_GROUP)->y - part_of(0U, KODE_WSTAGE_PART_GROUP)->y);

    s_d.flag[1] = (uint8_t)KODE_LOOK_WIDGET_HIDDEN;
    s_d.mode    = kode_look_mode_of(s_d.flag, s_d.count);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_FALSE(part_of(1U, KODE_WSTAGE_PART_GROUP)->visible);
    TEST_ASSERT_TRUE(part_of(2U, KODE_WSTAGE_PART_GROUP)->visible);
    TEST_ASSERT_EQUAL_FLOAT((float)(LINE_H + (int32_t)KODE_SCREEN_GAP_H),
                            part_of(2U, KODE_WSTAGE_PART_GROUP)->y - part_of(0U, KODE_WSTAGE_PART_GROUP)->y);
    done();
}

TEST_CASE("a changed text sets only its label's mask, no node is made or removed", "[kode_wstage]")
{
    fresh();
    (void)add(KODE_WIDGET_KIND_TEXT, "one");
    (void)add(KODE_WIDGET_KIND_TEXT, "two");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    uint32_t       before = 0U;
    uint32_t       after  = 0U;
    const uint32_t ink    = part_node(1U, KODE_WSTAGE_PART_INK);
    const uint32_t gen    = kstage_node_get(nodes(), ink)->mask_gen;
    const uint32_t other  = part_of(0U, KODE_WSTAGE_PART_INK)->mask_gen;

    kode_wstage_count(s_w, &before, NULL);
    (void)strcpy(s_d.text[1], "a longer text");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, 1U));
    kode_wstage_count(s_w, &after, NULL);
    TEST_ASSERT_EQUAL_UINT32(before, after);
    TEST_ASSERT_EQUAL_UINT32(ink, part_node(1U, KODE_WSTAGE_PART_INK));
    TEST_ASSERT_NOT_EQUAL(gen, kstage_node_get(nodes(), ink)->mask_gen);
    TEST_ASSERT_EQUAL_UINT32(other, part_of(0U, KODE_WSTAGE_PART_INK)->mask_gen);
    TEST_ASSERT_EQUAL_UINT32(13U * (uint32_t)CHAR_W + 2U, kstage_node_get(nodes(), ink)->mask.w);
    done();
}

TEST_CASE("the same text said again writes no mask", "[kode_wstage]")
{
    fresh();
    (void)add(KODE_WIDGET_KIND_TEXT, "one 2");
    (void)add(KODE_WIDGET_KIND_TEXT, "two");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const unsigned allocs = fake_psram_alloc_count();
    const unsigned frees  = fake_psram_free_count();
    const uint32_t gen    = part_of(0U, KODE_WSTAGE_PART_INK)->mask_gen;

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, 0U));
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_UINT(allocs, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(frees, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT32(gen, part_of(0U, KODE_WSTAGE_PART_INK)->mask_gen);
    done();
}

TEST_CASE("a text whose mask cannot be allocated leaves the label empty and says the bytes once", "[kode_wstage]")
{
    fresh();
    const uint32_t t = add(KODE_WIDGET_KIND_TEXT, "hello");

    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_NULL(part_of(t, KODE_WSTAGE_PART_INK)->mask.a8);
    /* "hello" across the 346 px body, a column each side: 52 by 34. */
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "refused 1768 bytes"));

    const unsigned said = fake_klog_count();

    (void)strcpy(s_d.text[t], "world");
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, t));
    TEST_ASSERT_NULL(part_of(t, KODE_WSTAGE_PART_INK)->mask.a8);
    TEST_ASSERT_EQUAL_UINT(said, fake_klog_count());

    (void)strcpy(s_d.text[t], "again");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, t));
    TEST_ASSERT_NOT_NULL(part_of(t, KODE_WSTAGE_PART_INK)->mask.a8);
    done();
}

TEST_CASE("widget_of maps every node of a widget to it and its part, and the title's to NONE", "[kode_wstage]")
{
    fresh();
    (void)strcpy(s_d.title, "Two");
    (void)add(KODE_WIDGET_KIND_TEXT, "one");
    (void)add(KODE_WIDGET_KIND_TEXT, "two");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_t *const k = nodes();
    uint32_t              by[KODE_WSTAGE_COLUMN + 1U];
    uint32_t              none = 0U;

    (void)memset(by, 0, sizeof(by));
    for ( uint32_t j = 0U; j < kstage_count(k); j++ )
    {
        const uint32_t n    = kstage_node_at(k, j);
        uint32_t       part = KODE_WSTAGE_PARTS;
        const uint32_t i    = kode_wstage_widget_of(s_w, n, &part);

        if ( KODE_WSTAGE_NONE == i )
        {
            none++;
            TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_PARTS, part);
        }
        else
        {
            TEST_ASSERT_TRUE(i <= KODE_WSTAGE_COLUMN);
            TEST_ASSERT_TRUE(part < KODE_WSTAGE_PARTS);
            by[i]++;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(2U, none);
    TEST_ASSERT_EQUAL_UINT32(2U, by[KODE_WSTAGE_COLUMN]);
    TEST_ASSERT_EQUAL_UINT32(3U, by[0]);
    TEST_ASSERT_EQUAL_UINT32(3U, by[1]);
    TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_NONE, kode_wstage_widget_of(s_w, KSTAGE_NODE_NONE, NULL));

    /* A removed widget's nodes leave the table with it. */
    const uint32_t gone = part_node(1U, KODE_WSTAGE_PART_INK);

    s_d.flag[1] = (uint8_t)KODE_LOOK_WIDGET_GONE;
    s_d.mode    = kode_look_mode_of(s_d.flag, s_d.count);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_NONE, kode_wstage_widget_of(s_w, gone, NULL));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, part_node(1U, KODE_WSTAGE_PART_GROUP));
    done();
}

/** @brief Put widget @p i by hand at (@p x, @p y), @p w by @p h (0 by 0 for its own size). */
static void place(uint32_t i, int32_t x, int32_t y, int32_t w, int32_t h)
{
    s_d.flag[i]   |= (uint8_t)KODE_LOOK_WIDGET_PLACED;
    s_d.place_x[i] = x;
    s_d.place_y[i] = y;
    s_d.size_w[i]  = w;
    s_d.size_h[i]  = h;
    s_d.mode       = kode_look_mode_of(s_d.flag, s_d.count);
}

TEST_CASE("a placed text or value taller than its size is cut to it; one of its own size is not cut", "[kode_wstage]")
{
    fresh();
    const uint32_t t     = add(KODE_WIDGET_KIND_TEXT, "hello there world");
    const uint32_t v     = add(KODE_WIDGET_KIND_VALUE, "21");
    const uint32_t loose = add(KODE_WIDGET_KIND_TEXT, "free");

    place(t, 20, 30, 60, LINE_H);
    place(v, 20, 100, 80, 10);
    place(loose, 20, 200, 0, 0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *const g = part_of(t, KODE_WSTAGE_PART_GROUP);

    TEST_ASSERT_TRUE(g->clip);
    TEST_ASSERT_EQUAL_FLOAT(20.0f, g->x);
    TEST_ASSERT_EQUAL_FLOAT(30.0f, g->y);
    TEST_ASSERT_EQUAL_FLOAT(60.0f, g->w);
    TEST_ASSERT_EQUAL_FLOAT((float)LINE_H, g->h);
    /* Wrapped at 60 px: three lines, more than the box holds. */
    TEST_ASSERT_EQUAL_UINT32(3U * (uint32_t)LINE_H, part_of(t, KODE_WSTAGE_PART_INK)->mask.h);

    TEST_ASSERT_TRUE(part_of(v, KODE_WSTAGE_PART_GROUP)->clip);
    TEST_ASSERT_EQUAL_FLOAT(80.0f, part_of(v, KODE_WSTAGE_PART_GROUP)->w);
    TEST_ASSERT_EQUAL_FLOAT(10.0f, part_of(v, KODE_WSTAGE_PART_GROUP)->h);

    TEST_ASSERT_FALSE(part_of(loose, KODE_WSTAGE_PART_GROUP)->clip);
    TEST_ASSERT_EQUAL_UINT32(4U * (uint32_t)CHAR_W, part_of(loose, KODE_WSTAGE_PART_INK)->mask.w);
    done();
}

TEST_CASE("a sized picture is centred in its box and cut to it, as lv_image aligns its source", "[kode_wstage]")
{
    fresh();
    kode_canvasbuf_screen_changed(0U, 1U);

    const uint32_t pic  = add(KODE_WIDGET_KIND_IMAGE, "");
    uint8_t *const argb = (uint8_t *)khal_alloc_psram(KODE_CANVAS_ALIGN, PIC_W * PIC_H * ARGB_BYTES);

    TEST_ASSERT_NOT_NULL(argb);
    s_d.buf[pic]  = kode_canvasbuf_adopt(kode_node_make(0U, 1U, pic), argb, PIC_W, PIC_H);
    s_d.flag[pic] = (uint8_t)KODE_LOOK_WIDGET_PIXELS;
    place(pic, 50, 60, 101, 21);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *const g  = part_of(pic, KODE_WSTAGE_PART_GROUP);
    const kstage_node_t *const px = part_of(pic, KODE_WSTAGE_PART_PIXELS);

    TEST_ASSERT_TRUE(g->clip);
    TEST_ASSERT_EQUAL_FLOAT(101.0f, g->w);
    TEST_ASSERT_EQUAL_FLOAT(21.0f, g->h);
    /* lv_area_align's centre: the box's half less the picture's half, each cut to whole pixels. */
    TEST_ASSERT_EQUAL_FLOAT((float)((101 / 2) - ((int32_t)PIC_W / 2)), px->x);
    TEST_ASSERT_EQUAL_FLOAT((float)((21 / 2) - ((int32_t)PIC_H / 2)), px->y);
    done();
    kode_canvasbuf_retire(0U, 1U);
}

TEST_CASE("a placed whole-glass canvas takes its place; a canvas with no pixels takes no slot", "[kode_wstage]")
{
    fresh();
    kode_canvasbuf_screen_changed(0U, 1U);

    const uint32_t a     = add(KODE_WIDGET_KIND_TEXT, "one");
    const uint32_t empty = add(KODE_WIDGET_KIND_CANVAS, "");
    const uint32_t b     = add(KODE_WIDGET_KIND_TEXT, "two");
    const uint32_t whole = add(KODE_WIDGET_KIND_CANVAS, "");

    s_d.buf[whole] = kode_canvasbuf_open(kode_node_make(0U, 1U, whole), KODE_CANVAS_WIDTH_MAX,
                                         KODE_CANVAS_HEIGHT_MAX, NULL);
    TEST_ASSERT_NOT_NULL(s_d.buf[whole]);
    place(whole, 7, 9, 0, 0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    TEST_ASSERT_EQUAL_FLOAT(7.0f, part_of(whole, KODE_WSTAGE_PART_GROUP)->x);
    TEST_ASSERT_EQUAL_FLOAT(9.0f, part_of(whole, KODE_WSTAGE_PART_GROUP)->y);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, part_node(empty, KODE_WSTAGE_PART_GROUP));
    TEST_ASSERT_EQUAL_FLOAT((float)(LINE_H + (int32_t)KODE_SCREEN_GAP_H),
                            part_of(b, KODE_WSTAGE_PART_GROUP)->y - part_of(a, KODE_WSTAGE_PART_GROUP)->y);
    done();
    kode_canvasbuf_retire(0U, 1U);
}

TEST_CASE("an icon with no glyph it can be drawn at says so", "[kode_wstage]")
{
    static const void *const none[KUI_GLYPH_SIZE_COUNT] = { NULL, NULL, NULL, NULL, NULL, NULL };

    fresh();
    const uint32_t i = add(KODE_WIDGET_KIND_ICON, "");

    s_d.icon[i] = (const void *)none;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_NULL(part_of(i, KODE_WSTAGE_PART_GLYPH)->mask.a8);
    TEST_ASSERT_NOT_NULL(fake_klog_last());
    TEST_ASSERT_NOT_NULL(strstr(fake_klog_last(), "names no glyph"));
    done();
}

TEST_CASE("a widget said keeps the column where a pull past its end left it; a build holds it in", "[kode_wstage]")
{
    fresh();
    (void)strcpy(s_d.title, "List");
    for ( uint32_t i = 0U; i < ROWS_OVER; i++ )
    {
        (void)add(KODE_WIDGET_KIND_TEXT, "row");
    }
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    kode_wstage_scroll_to(s_w, KODE_WSTAGE_COLUMN, -SCROLL_TO);
    (void)strcpy(s_d.text[0], "row 1");
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, 0U));
    TEST_ASSERT_EQUAL_FLOAT(SCROLL_TO, part_of(KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_CONTENT)->y);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, part_of(KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_CONTENT)->y);
    done();
}

/* ---- The controls: buttons, switches, sliders and progress bars ---- */

#define CONTROLS_MAX 32U       /**< Controls of one kind on the densest screen. */
#define LIGHT_APP    0xFFFFFFU /**< An app's colour light enough for dark ink. */
#define DARK_APP     0x000080U /**< One dark enough for light ink. */
#define SLIDE_LO     (-10)     /**< A slider's lowest value in the cases. */
#define SLIDE_HI     10        /**< Its highest. */
#define PAST_END     50.0f     /**< How far past a track's end a point lands. */

/** @brief The frame a case builds, off the stack: it is tens of kilobytes. */
static kdrv_compose_frame_t s_wframe;

/** @brief Add a ranged control of @p kind saying @p text, between @p lo and @p hi at @p value. */
static uint32_t add_ranged(uint8_t kind, const char *text, int32_t lo, int32_t hi, int32_t value)
{
    const uint32_t i = add(kind, text);

    s_d.lo[i]    = lo;
    s_d.hi[i]    = hi;
    s_d.value[i] = value;
    return i;
}

/** @brief The node of a widget's part, whose kind the case knows. */
static const kstage_node_t *knob_of(uint32_t i)
{
    return part_of(i, KODE_WSTAGE_PART_KNOB);
}

TEST_CASE("a button is three nodes and two passes; pressed, its pill turns REST and back at the lift", "[kode_wstage]")
{
    uint32_t n = 0U;
    uint32_t p = 0U;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    kode_wstage_count(s_w, &n, &p);
    /* The button's group, pill and label, and the column's two groups. */
    TEST_ASSERT_EQUAL_UINT32(5U, n);
    TEST_ASSERT_EQUAL_UINT32(2U, p);

    const kstage_node_t *const pill  = part_of(b, KODE_WSTAGE_PART_PILL);
    const kstage_node_t *const label = part_of(b, KODE_WSTAGE_PART_NAME);

    TEST_ASSERT_EQUAL(KSTAGE_NODE_RECT, pill->kind);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_BODY_W, pill->w);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_BUTTON_H, pill->h);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_BUTTON_H / 2.0f, pill->r);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, pill->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_SOFT_BLACK, label->rgb);
    TEST_ASSERT_TRUE(pill->touch);
    TEST_ASSERT_NOT_NULL(label->mask.a8);

    kode_wstage_press_look(s_w, &s_d, b, true);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_REST_GREY, part_of(b, KODE_WSTAGE_PART_PILL)->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_SOFT_BLACK, part_of(b, KODE_WSTAGE_PART_NAME)->rgb);
    /* A property said while the finger is down keeps the press. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, b));
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_REST_GREY, part_of(b, KODE_WSTAGE_PART_PILL)->rgb);
    kode_wstage_press_look(s_w, &s_d, b, false);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, part_of(b, KODE_WSTAGE_PART_PILL)->rgb);
    done();
}

TEST_CASE("an app colour that is light takes dark ink", "[kode_wstage]")
{
    fresh();
    const uint32_t light = add(KODE_WIDGET_KIND_BUTTON, "On");
    const uint32_t dark  = add(KODE_WIDGET_KIND_BUTTON, "Off");

    s_d.color[light] = LIGHT_APP;
    s_d.color[dark]  = DARK_APP;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_HEX32(LIGHT_APP, part_of(light, KODE_WSTAGE_PART_PILL)->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_SOFT_BLACK, part_of(light, KODE_WSTAGE_PART_NAME)->rgb);
    TEST_ASSERT_EQUAL_HEX32(DARK_APP, part_of(dark, KODE_WSTAGE_PART_PILL)->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_LIGHT_GREY, part_of(dark, KODE_WSTAGE_PART_NAME)->rgb);

    /* Held, an app's colour greys as the kit's does; let go, it comes back. */
    kode_wstage_press_look(s_w, &s_d, dark, true);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_REST_GREY, part_of(dark, KODE_WSTAGE_PART_PILL)->rgb);
    kode_wstage_press_look(s_w, &s_d, dark, false);
    TEST_ASSERT_EQUAL_HEX32(DARK_APP, part_of(dark, KODE_WSTAGE_PART_PILL)->rgb);
    done();
}

TEST_CASE("a switch on and off moves its knob and changes the track", "[kode_wstage]")
{
    kode_look_switch_t sw;

    fresh();
    const uint32_t i = add(KODE_WIDGET_KIND_SWITCH, "Wi-Fi");

    s_d.value[i] = 1;
    kode_look_switch(s_d.mode, &sw);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *track = part_of(i, KODE_WSTAGE_PART_TRACK);
    const kstage_node_t *knob  = knob_of(i);
    const float          r     = (float)((sw.toggle_h - (2 * sw.pad)) / 2);

    TEST_ASSERT_EQUAL(KSTAGE_NODE_CIRCLE, knob->kind);
    TEST_ASSERT_EQUAL_FLOAT((float)sw.toggle_w, track->w);
    TEST_ASSERT_EQUAL_FLOAT((float)sw.toggle_h, track->h);
    TEST_ASSERT_EQUAL_FLOAT((float)sw.toggle_h / 2.0f, track->r);
    /* Alone, the toggle is centred under the label. */
    TEST_ASSERT_EQUAL_FLOAT((float)((KODE_LOOK_BODY_W - sw.toggle_w) / 2), track->x);
    TEST_ASSERT_EQUAL_FLOAT((float)(LINE_H + sw.gap), track->y);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, track->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_SOFT_BLACK, knob->rgb);
    TEST_ASSERT_EQUAL_FLOAT(r, knob->r);
    TEST_ASSERT_EQUAL_FLOAT(track->x + (float)(sw.toggle_w - sw.pad) - r, knob->x);
    TEST_ASSERT_EQUAL_FLOAT(track->y + ((float)sw.toggle_h / 2.0f), knob->y);

    s_d.value[i] = 0;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
    track = part_of(i, KODE_WSTAGE_PART_TRACK);
    knob  = knob_of(i);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_REST_GREY, track->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_MEDIUM_GREY, knob->rgb);
    TEST_ASSERT_EQUAL_FLOAT(track->x + (float)sw.pad + r, knob->x);
    done();
}

TEST_CASE("a slider at its low and high ends puts the fill at 0 and the whole track", "[kode_wstage]")
{
    kode_look_slider_t sl;

    fresh();
    const uint32_t i = add_ranged(KODE_WIDGET_KIND_SLIDER, "Volume", 0, SLIDE_HI, 0);

    kode_look_slider(s_d.mode, &sl);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *track = part_of(i, KODE_WSTAGE_PART_TRACK);
    const kstage_node_t *fill  = part_of(i, KODE_WSTAGE_PART_FILL);

    TEST_ASSERT_EQUAL_FLOAT((float)sl.track_w, track->w);
    TEST_ASSERT_EQUAL_FLOAT((float)sl.track, track->h);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_REST_GREY, track->rgb);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, fill->rgb);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_LIGHT_GREY, knob_of(i)->rgb);
    TEST_ASSERT_EQUAL_FLOAT(track->x, fill->x);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, fill->w);
    TEST_ASSERT_EQUAL_FLOAT(track->x, knob_of(i)->x);
    TEST_ASSERT_EQUAL_FLOAT((float)((sl.track / 2) + sl.knob_pad), knob_of(i)->r);
    TEST_ASSERT_EQUAL_FLOAT(track->y + ((float)sl.track / 2.0f), knob_of(i)->y);
    /* The number alone, in the biggest face: no unit. */
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, part_node(i, KODE_WSTAGE_PART_UNIT));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)CHAR_W, part_of(i, KODE_WSTAGE_PART_NUMBER)->mask.w);

    s_d.value[i] = SLIDE_HI;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
    track = part_of(i, KODE_WSTAGE_PART_TRACK);
    fill  = part_of(i, KODE_WSTAGE_PART_FILL);
    TEST_ASSERT_EQUAL_FLOAT(track->w, fill->w);
    TEST_ASSERT_EQUAL_FLOAT(track->x + track->w, knob_of(i)->x);
    TEST_ASSERT_EQUAL_FLOAT(fill->h / 2.0f, fill->r);
    TEST_ASSERT_EQUAL_UINT32(2U * (uint32_t)CHAR_W, part_of(i, KODE_WSTAGE_PART_NUMBER)->mask.w);
    done();
}

TEST_CASE("a value below lo or above hi is drawn at the end", "[kode_wstage]")
{
    fresh();
    const uint32_t s = add_ranged(KODE_WIDGET_KIND_SLIDER, "Low", 0, SLIDE_HI, -SLIDE_HI);
    const uint32_t b = add_ranged(KODE_WIDGET_KIND_PROGRESS, "High", 0, SLIDE_HI, 3 * SLIDE_HI);

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, part_of(s, KODE_WSTAGE_PART_FILL)->w);
    TEST_ASSERT_EQUAL_FLOAT(part_of(s, KODE_WSTAGE_PART_TRACK)->x, knob_of(s)->x);
    TEST_ASSERT_EQUAL_FLOAT(part_of(b, KODE_WSTAGE_PART_TRACK)->w, part_of(b, KODE_WSTAGE_PART_FILL)->w);
    /* The number says the end: "0", and "100 %". */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)CHAR_W, part_of(s, KODE_WSTAGE_PART_NUMBER)->mask.w);
    TEST_ASSERT_EQUAL_UINT32(5U * (uint32_t)CHAR_W, part_of(b, KODE_WSTAGE_PART_NUMBER)->mask.w);

    s_d.value[s] = 3 * SLIDE_HI;
    s_d.value[b] = -SLIDE_HI;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, s));
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, b));
    TEST_ASSERT_EQUAL_FLOAT(part_of(s, KODE_WSTAGE_PART_TRACK)->w, part_of(s, KODE_WSTAGE_PART_FILL)->w);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, part_of(b, KODE_WSTAGE_PART_FILL)->w);
    done();
}

TEST_CASE("slider_value maps the track's left edge to lo, its right to hi, a point past either to that end", "[kode_wstage]")
{
    kstage_box_t box;

    fresh();
    (void)strcpy(s_d.title, "Level");
    const uint32_t i = add_ranged(KODE_WIDGET_KIND_SLIDER, "Gain", SLIDE_LO, SLIDE_HI, 0);

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(nodes(), part_node(i, KODE_WSTAGE_PART_TRACK), &box));

    const int32_t left  = (int32_t)box.x;
    const int32_t right = (int32_t)(box.x + box.w);

    TEST_ASSERT_EQUAL_INT32(SLIDE_LO, kode_wstage_slider_value(s_w, &s_d, i, left));
    TEST_ASSERT_EQUAL_INT32(SLIDE_HI, kode_wstage_slider_value(s_w, &s_d, i, right));
    TEST_ASSERT_EQUAL_INT32(0, kode_wstage_slider_value(s_w, &s_d, i, left + ((right - left) / 2)));
    TEST_ASSERT_EQUAL_INT32(SLIDE_LO, kode_wstage_slider_value(s_w, &s_d, i, left - (int32_t)PAST_END));
    TEST_ASSERT_EQUAL_INT32(SLIDE_HI, kode_wstage_slider_value(s_w, &s_d, i, right + (int32_t)PAST_END));

    /* What is no slider answers its value as it is. */
    TEST_ASSERT_EQUAL_INT32(0, kode_wstage_slider_value(NULL, &s_d, i, left));
    done();
}

TEST_CASE("a progress bar at 0 and 100 %", "[kode_wstage]")
{
    fresh();
    const uint32_t i = add_ranged(KODE_WIDGET_KIND_PROGRESS, "Copy", 0, 2 * SLIDE_HI, 0);

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *const track = part_of(i, KODE_WSTAGE_PART_TRACK);

    TEST_ASSERT_EQUAL_FLOAT(0.0f, part_of(i, KODE_WSTAGE_PART_FILL)->w);
    TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_BODY_W, track->w);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_REST_GREY, track->rgb);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, part_of(i, KODE_WSTAGE_PART_FILL)->rgb);
    /* Alone, the per cent is a number with its unit beside it. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)CHAR_W, part_of(i, KODE_WSTAGE_PART_NUMBER)->mask.w);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, part_of(i, KODE_WSTAGE_PART_UNIT)->rgb);

    s_d.value[i] = SLIDE_HI;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
    TEST_ASSERT_EQUAL_FLOAT(track->w / 2.0f, part_of(i, KODE_WSTAGE_PART_FILL)->w);

    s_d.value[i] = 2 * SLIDE_HI;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
    TEST_ASSERT_EQUAL_FLOAT(track->w, part_of(i, KODE_WSTAGE_PART_FILL)->w);
    TEST_ASSERT_EQUAL_UINT32(3U * (uint32_t)CHAR_W, part_of(i, KODE_WSTAGE_PART_NUMBER)->mask.w);
    done();
}

TEST_CASE("in a row, each control adds its row pill", "[kode_wstage]")
{
    uint32_t           n = 0U;
    kode_look_switch_t sw;
    kode_look_slider_t sl;
    kode_look_progress_t pr;

    fresh();
    const uint32_t s  = add(KODE_WIDGET_KIND_SWITCH, "Lamp");
    const uint32_t l  = add_ranged(KODE_WIDGET_KIND_SLIDER, "Fan", 0, SLIDE_HI, 3);
    const uint32_t p  = add_ranged(KODE_WIDGET_KIND_PROGRESS, "Disk", 0, SLIDE_HI, 3);
    const uint32_t b  = add(KODE_WIDGET_KIND_BUTTON, "Save");

    TEST_ASSERT_EQUAL(KODE_LOOK_MANY, s_d.mode);
    kode_look_switch(KODE_LOOK_MANY, &sw);
    kode_look_slider(KODE_LOOK_MANY, &sl);
    kode_look_progress(KODE_LOOK_MANY, &pr);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    kode_wstage_count(s_w, &n, NULL);
    /* The column's 2; a switch 5, a slider 7, a bar 6 with their pills; a button 3, a pill of its own. */
    TEST_ASSERT_EQUAL_UINT32(2U + 5U + 7U + 6U + 3U, n);

    const uint32_t ranged[3] = { s, l, p };
    const int32_t  tall[3]   = { sw.h, sl.h, pr.h };

    for ( uint32_t k = 0U; k < 3U; k++ )
    {
        const kstage_node_t *const row = part_of(ranged[k], KODE_WSTAGE_PART_ROW);

        TEST_ASSERT_EQUAL(KSTAGE_NODE_RECT, row->kind);
        TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_ROW_DARK, row->rgb);
        TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_ROW_RADIUS, row->r);
        TEST_ASSERT_EQUAL_FLOAT((float)KODE_LOOK_BODY_W, row->w);
        TEST_ASSERT_EQUAL_FLOAT((float)tall[k], row->h);
        TEST_ASSERT_TRUE(row->touch);
    }
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_NODE_NONE, part_node(b, KODE_WSTAGE_PART_ROW));

    /* A slider's row: the level at its right end, the number left of it. */
    const kstage_node_t *const track = part_of(l, KODE_WSTAGE_PART_TRACK);

    TEST_ASSERT_EQUAL_FLOAT((float)(KODE_LOOK_BODY_W - sl.end - sl.level_w), track->x);
    TEST_ASSERT_EQUAL_FLOAT((float)sl.level_w, track->w);
    TEST_ASSERT_EQUAL_FLOAT(track->x - (float)sl.gap - (float)CHAR_W, part_of(l, KODE_WSTAGE_PART_NUMBER)->x);
    TEST_ASSERT_EQUAL_HEX32(YELLOW, part_of(l, KODE_WSTAGE_PART_NUMBER)->rgb);
    /* A switch's toggle stands its row's end from the right. */
    TEST_ASSERT_EQUAL_FLOAT((float)(KODE_LOOK_BODY_W - sw.end - sw.toggle_w), part_of(s, KODE_WSTAGE_PART_TRACK)->x);
    /* A bar's row: the bar along its foot, the per cent in words. */
    TEST_ASSERT_EQUAL_FLOAT((float)(pr.top + pr.number_h + pr.gap), part_of(p, KODE_WSTAGE_PART_TRACK)->y);
    TEST_ASSERT_EQUAL_UINT32(4U * (uint32_t)CHAR_W, part_of(p, KODE_WSTAGE_PART_NUMBER)->mask.w);
    done();
}

TEST_CASE("a long name in a control's line is cut to the line, as its box cuts it", "[kode_wstage]")
{
    kode_look_switch_t sw;

    fresh();
    (void)add(KODE_WIDGET_KIND_TEXT, "one");
    const uint32_t i = add(KODE_WIDGET_KIND_SWITCH, "a name long enough to take two lines here");

    kode_look_switch(KODE_LOOK_FEW, &sw);
    TEST_ASSERT_EQUAL(KODE_LOOK_FEW, s_d.mode);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));

    const kstage_node_t *const name = part_of(i, KODE_WSTAGE_PART_NAME);

    /* Two lines of 34 centred in the 64 px line: the mask keeps the rows inside it. */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)sw.h, name->mask.h);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, name->y + (float)name->oy);
    done();
}

TEST_CASE("the fill's mask of each width is shared by sliders of that width", "[kode_wstage]")
{
    kode_stage_why_t   why = KODE_STAGE_WHY_ARGS;
    kode_stage_dst_t   dst;
    kdrv_compose_pic_t pic;

    fresh();
    const uint32_t a = add_ranged(KODE_WIDGET_KIND_SLIDER, "A", 0, SLIDE_HI, 3);
    const uint32_t b = add_ranged(KODE_WIDGET_KIND_SLIDER, "B", 0, SLIDE_HI, 3);
    const uint32_t c = add_ranged(KODE_WIDGET_KIND_SLIDER, "C", 0, SLIDE_HI, 7);
    const uint32_t e = add_ranged(KODE_WIDGET_KIND_SLIDER, "D", 0, SLIDE_HI, 7);

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_FLOAT(part_of(a, KODE_WSTAGE_PART_FILL)->w, part_of(b, KODE_WSTAGE_PART_FILL)->w);
    TEST_ASSERT_EQUAL_FLOAT(part_of(c, KODE_WSTAGE_PART_FILL)->w, part_of(e, KODE_WSTAGE_PART_FILL)->w);
    TEST_ASSERT_NULL(part_of(a, KODE_WSTAGE_PART_FILL)->mask.a8);

    (void)memset(&pic, 0, sizeof(pic));
    pic.bytes = (((KODE_CANVAS_WIDTH_MAX * KODE_CANVAS_HEIGHT_MAX * KDRV_COMPOSE_PX_BYTES) + KDRV_COMPOSE_ALIGN) - 1U)
                & ~(KDRV_COMPOSE_ALIGN - 1U);
    pic.px    = (uint8_t *)aligned_alloc(KDRV_COMPOSE_ALIGN, pic.bytes);
    pic.w     = (uint16_t)KODE_CANVAS_WIDTH_MAX;
    pic.h     = (uint16_t)KODE_CANVAS_HEIGHT_MAX;
    pic.fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
    TEST_ASSERT_NOT_NULL(pic.px);
    (void)memset(&dst, 0, sizeof(dst));
    dst.pic = pic;
    dst.to  = (uint8_t)KDRV_COMPOSE_TO_PIC;

    const kode_stage_part_t part = { kode_wstage_stage(s_w), (uint16_t)KODE_WSTAGE_PASSES_MOST };

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_frame(&part, 1U, &dst, &s_wframe, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    /* One row pill, one track, and one fill for each of the two widths. */
    TEST_ASSERT_EQUAL_UINT32(4U, stage_support_shapes(s_e, KODE_STAGE_SHAPE_RRECT));
    free(pic.px);
    done();
}

/** @brief A titled screen of 32 controls of @p kind, each saying a name; its nodes and passes. */
static void dense(uint8_t kind, uint32_t *n, uint32_t *p)
{
    fresh();
    (void)strcpy(s_d.title, "All");
    for ( uint32_t i = 0U; i < CONTROLS_MAX; i++ )
    {
        (void)add_ranged(kind, "name", 0, SLIDE_HI, 3);
    }
    TEST_ASSERT_EQUAL(KODE_LOOK_MANY, s_d.mode);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    kode_wstage_count(s_w, n, p);
    TEST_ASSERT_NULL(fake_klog_last());
    TEST_ASSERT_TRUE(*p <= KODE_WSTAGE_PASSES_MOST);
    TEST_ASSERT_TRUE(0U < *p);
    done();
}

TEST_CASE("32 sliders, 32 switches, 32 buttons and 32 bars in rows fit the stage's worked case", "[kode_wstage]")
{
    uint32_t n = 0U;
    uint32_t p = 0U;

    /* The title's 2 and the column's 2, then each control's nodes. */
    dense(KODE_WIDGET_KIND_SLIDER, &n, &p);
    TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_NODES_MOST, n);
    TEST_ASSERT_EQUAL_UINT32(4U + (CONTROLS_MAX * 7U), n);
    dense(KODE_WIDGET_KIND_SWITCH, &n, &p);
    TEST_ASSERT_EQUAL_UINT32(4U + (CONTROLS_MAX * 5U), n);
    dense(KODE_WIDGET_KIND_BUTTON, &n, &p);
    TEST_ASSERT_EQUAL_UINT32(4U + (CONTROLS_MAX * 3U), n);
    dense(KODE_WIDGET_KIND_PROGRESS, &n, &p);
    TEST_ASSERT_EQUAL_UINT32(4U + (CONTROLS_MAX * 6U), n);
}

/* ---- Fix round: the slider's row gap, short fills, the knob, the read ---- */

#define NAME_15      "aaaaaaaaaaaaaaa" /**< One word of 15 characters, 150 px in the fake. */
#define SLIDER_ROOM  350               /**< A placed slider's width where the two gaps wrap its name apart. */
#define BAR_ROOM     252               /**< A placed bar's width where they would too. */
#define INSIDE_EPS   0.001f            /**< What a float sum may stray by. */
#define FEW_PCT_MOST 10                /**< The per cents a bar's short fills are tried at. */

/** @brief A rounded rectangle's corners as LVGL and kstage draw them: held to half its shorter side. */
static float held_r(const kstage_node_t *n)
{
    return fminf(n->r, fminf(n->w, n->h) * 0.5f);
}

/** @brief How far point (@p px, @p py) lies from the rectangle (@p x0, @p y0)-(@p x1, @p y1); 0 inside it. */
static float off_rect(float px, float py, float x0, float y0, float x1, float y1)
{
    const float dx = fmaxf(fmaxf(x0 - px, 0.0f), px - x1);
    const float dy = fmaxf(fmaxf(y0 - py, 0.0f), py - y1);

    return sqrtf((dx * dx) + (dy * dy));
}

/** @brief Assert that no part of @p fill's rounded shape lies outside @p track's, both in one parent. */
static void assert_inside(const kstage_node_t *track, const kstage_node_t *fill)
{
    const float rt = held_r(track);
    const float rf = held_r(fill);
    const float cx[2] = { fill->x + rf, (fill->x + fill->w) - rf };
    const float cy[2] = { fill->y + rf, (fill->y + fill->h) - rf };

    TEST_ASSERT_TRUE(fill->x >= (track->x - INSIDE_EPS));
    TEST_ASSERT_TRUE(fill->y >= (track->y - INSIDE_EPS));
    TEST_ASSERT_TRUE((fill->x + fill->w) <= (track->x + track->w + INSIDE_EPS));
    TEST_ASSERT_TRUE((fill->y + fill->h) <= (track->y + track->h + INSIDE_EPS));
    for ( uint32_t a = 0U; a < 2U; a++ )
    {
        for ( uint32_t b = 0U; b < 2U; b++ )
        {
            const float off = off_rect(cx[a], cy[b], track->x + rt, track->y + rt, (track->x + track->w) - rt,
                                       (track->y + track->h) - rt);

            TEST_ASSERT_TRUE((off + rf) <= (rt + INSIDE_EPS));
        }
    }
}

TEST_CASE("a slider's name in a row leaves LVGL's one flex gap before its number; a bar's keeps the row gap", "[kode_wstage]")
{
    fresh();
    const uint32_t s = add_ranged(KODE_WIDGET_KIND_SLIDER, NAME_15, 0, SLIDE_HI, 3);
    const uint32_t b = add_ranged(KODE_WIDGET_KIND_PROGRESS, NAME_15, 0, SLIDE_HI, 3);

    place(s, 0, 0, SLIDER_ROOM, KODE_LOOK_LINE_ROW_H);
    place(b, 0, 200, BAR_ROOM, KODE_LOOK_LINE_ROW_H);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    /* 350 - 20 - 120 - 14 - 26 = 170 for the line; less "3" and 14 leaves 146: the word breaks at 14. */
    TEST_ASSERT_EQUAL_UINT32(14U * (uint32_t)CHAR_W, part_of(s, KODE_WSTAGE_PART_NAME)->mask.w);
    /* 252 - 52 = 200; less "30 %" and 8 leaves 152: the word stands whole. */
    TEST_ASSERT_EQUAL_UINT32(15U * (uint32_t)CHAR_W, part_of(b, KODE_WSTAGE_PART_NAME)->mask.w);
    done();
}

/** @brief Build sliders in the mode @p count of them make and try the last one's fill at short widths. */
static void short_slider_fills(uint32_t count)
{
    kode_look_slider_t look;

    fresh();
    for ( uint32_t k = 0U; k < count; k++ )
    {
        (void)add_ranged(KODE_WIDGET_KIND_SLIDER, "s", 0, 1, 0);
    }
    kode_look_slider(s_d.mode, &look);

    const uint32_t i      = count - 1U;
    const int32_t  long_w = look.track_w + look.level_w;
    const int32_t  h      = look.track;
    const int32_t  ws[5]  = { 1, 4, h / 2, h - 1, h };

    s_d.hi[i] = long_w;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    for ( uint32_t k = 0U; k < 5U; k++ )
    {
        s_d.value[i] = ws[k];
        TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));

        const kstage_node_t *const fill = part_of(i, KODE_WSTAGE_PART_FILL);

        TEST_ASSERT_EQUAL_FLOAT((float)ws[k], fill->w);
        assert_inside(part_of(i, KODE_WSTAGE_PART_TRACK), fill);
    }
    done();
}

TEST_CASE("a slider's fill shorter than its track is high is a dot inside the track", "[kode_wstage]")
{
    short_slider_fills(1U);
    short_slider_fills(2U);
    short_slider_fills(5U);
}

TEST_CASE("a bar's fill shorter than its bar is high is a dot inside the bar", "[kode_wstage]")
{
    const uint32_t counts[3] = { 1U, 2U, 5U };

    for ( uint32_t c = 0U; c < 3U; c++ )
    {
        fresh();
        for ( uint32_t k = 0U; k < counts[c]; k++ )
        {
            (void)add_ranged(KODE_WIDGET_KIND_PROGRESS, "p", 0, 100, 0);
        }

        const uint32_t i = counts[c] - 1U;

        TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
        for ( int32_t pct = 1; pct <= FEW_PCT_MOST; pct++ )
        {
            s_d.value[i] = pct;
            TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
            assert_inside(part_of(i, KODE_WSTAGE_PART_TRACK), part_of(i, KODE_WSTAGE_PART_FILL));
        }
        done();
    }
}

/** @brief Assert that slider @p i's knob lies whole inside the column's clip. */
static void assert_knob_whole(uint32_t i)
{
    const kstage_node_t *const clip = part_of(KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_GROUP);
    kstage_box_t               box;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(nodes(), part_node(i, KODE_WSTAGE_PART_KNOB), &box));
    TEST_ASSERT_TRUE(box.x >= clip->x);
    TEST_ASSERT_TRUE(box.y >= clip->y);
    TEST_ASSERT_TRUE((box.x + box.w) <= (clip->x + clip->w));
    TEST_ASSERT_TRUE((box.y + box.h) <= (clip->y + clip->h));
}

TEST_CASE("a stacked slider's knob is whole at both ends, the column scrolled to its end included", "[kode_wstage]")
{
    char long_text[KODE_SCREEN_TEXT_MAX];

    for ( uint32_t c = 1U; c <= 3U; c++ )
    {
        fresh();
        (void)strcpy(s_d.title, "Level");
        for ( uint32_t k = 0U; k < c; k++ )
        {
            (void)add_ranged(KODE_WIDGET_KIND_SLIDER, "s", 0, SLIDE_HI, 0);
        }
        TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
        for ( uint32_t k = 0U; k < c; k++ )
        {
            assert_knob_whole(k);
            s_d.value[k] = SLIDE_HI;
            TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, k));
            assert_knob_whole(k);
        }
        done();
    }

    /* Among few, a text of many lines that overflows the body, the slider last. */
    fresh();
    (void)strcpy(s_d.title, "Level");
    for ( uint32_t k = 0U; k < (KODE_SCREEN_TEXT_MAX - 1U); k++ )
    {
        long_text[k] = 'a';
        if ( (k % 2U) == 1U )
        {
            long_text[k] = '\n';
        }
    }
    long_text[KODE_SCREEN_TEXT_MAX - 1U] = '\0';
    (void)add(KODE_WIDGET_KIND_TEXT, long_text);

    const uint32_t s = add_ranged(KODE_WIDGET_KIND_SLIDER, "s", 0, SLIDE_HI, 0);

    TEST_ASSERT_EQUAL(KODE_LOOK_FEW, s_d.mode);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN));
    kode_wstage_scroll_to(s_w, KODE_WSTAGE_COLUMN, kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN));
    assert_knob_whole(s);
    done();
}

TEST_CASE("slider_value reads a point anywhere along the whole int32 range without overflow", "[kode_wstage]")
{
    fresh();
    (void)strcpy(s_d.title, "Level");
    const uint32_t i = add_ranged(KODE_WIDGET_KIND_SLIDER, "Gain", INT32_MIN, INT32_MAX, 0);

    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, kode_wstage_slider_value(s_w, &s_d, i, INT32_MIN));
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, kode_wstage_slider_value(s_w, &s_d, i, INT32_MAX));
    done();
}
