/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_press.c
 * @brief One hit test over the system stage, the widgets and the app's
 *        stage, and one press per contact: what each touch sample asks.
 *
 * The widget stage is a real one; kui_text is the fake: every character
 * 10 px wide, every line 34 px tall.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kode_look.h"
#include "kode_card.h"
#include "kode_press.h"
#include "kode_screen_priv.h"
#include "kode_stage.h"
#include "kode_stage_screen.h"
#include "kode_wdesc.h"
#include "kode_wstage.h"
#include "kstage_fit.h"
#include "kstage_item.h"
#include "kstage_node.h"
#include "kui_gesture.h"
#include "kui_scroll.h"
#include "kui_tokens.h"

#define GLASS_W   410U  /**< The glass's width. */
#define GLASS_H   502U  /**< The glass's height. */
#define SLOT_A    0U    /**< The shown screen's slot. */
#define SLOT_B    1U    /**< Another screen's. */
#define GEN_A     3U    /**< The shown screen's generation. */
#define NODE_GEN  5U    /**< The generation the app gave its stage node. */
#define PLACE_0   0U    /**< The app's node's place. */
#define BUTTONS   10U   /**< Buttons under a title that overflow the body. */
#define NUDGE     5     /**< A finger's travel well inside a tap. */
#define DRAG      30    /**< A finger's travel well past a claim. */
#define SMALL     200U  /**< A smaller stage's side. */
#define T0        1000U /**< The clock at a landing. */
#define STEP_MS   16U   /**< Between two samples. */
#define SLIDE_LO  (-10) /**< A slider's lowest value. */
#define SLIDE_HI  10    /**< Its highest. */
#define ROWS_MANY 32U   /**< A list's rows that overflow its view. */
#define ROWS_FEW  3U    /**< A list's rows that fit. */
#define ROW_PICK  2U    /**< The row a case taps. */
#define ROW_FAR   5U    /**< A row past a list cut to ROWS_FEW. */
#define LISTS     3U    /**< Lists among few. */
#define TEXTS     12U   /**< Lines that make a column overflow under a placed widget. */
#define EDGE_IN   5     /**< A tap's inset from a stepping row's edge. */
#define OK_X      205   /**< A lone button of a system card: its middle column... */
#define OK_Y      376   /**< ...and every button's middle row.                  */
#define LEFT_X    110   /**< The left of two buttons.                           */
#define RIGHT_X   300   /**< The right of two.                                  */
#define NO_ROW    (-1)  /**< What kode_wstage_row_at() answers off a list's rows. */

/** @brief The case's engine, widget stage, description, app stage and scrollers. */
static kode_stages_t       *s_e;
static kode_wstage_t       *s_w;
static kode_wdesc_t         s_d;
static kode_stage_screen_t *s_app;
static kui_scroll_t         s_scroll[KODE_PRESS_SCROLLS];
static kode_press_glass_t   s_g;
static kode_press_t         s_p;
static kode_press_out_t     s_out[KODE_PRESS_OUT_MAX];
static kode_wrows_t         s_rows[LISTS];
static uint32_t             s_t;

/** @brief A fresh engine, widget stage, empty description, app stage and contact. */
static void fresh(void)
{
    fake_psram_reset();
    fake_klog_reset();
    s_e = kode_stages_create();
    TEST_ASSERT_NOT_NULL(s_e);
    s_w = kode_wstage_create(s_e);
    TEST_ASSERT_NOT_NULL(s_w);
    s_app = kode_stage_screen_make(s_e, SLOT_A, GLASS_W, GLASS_H);
    TEST_ASSERT_NOT_NULL(s_app);
    (void)memset(&s_d, 0, sizeof(s_d));
    for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
    {
        s_d.color[i] = KODE_WIDGET_COLOR_KIT;
    }
    for ( uint32_t i = 0U; i < KODE_PRESS_SCROLLS; i++ )
    {
        kui_scroll_init(&s_scroll[i], 0.0f);
    }
    (void)memset(&s_p, 0, sizeof(s_p));
    (void)memset(&s_g, 0, sizeof(s_g));
    s_g.ws      = s_w;
    s_g.d       = &s_d;
    s_g.app     = s_app;
    s_g.scroll  = s_scroll;
    s_g.slot    = SLOT_A;
    s_g.gen     = GEN_A;
    s_g.glass_w = GLASS_W;
    s_g.glass_h = GLASS_H;
    s_t         = T0;
}

/** @brief Free the case's stages and engine. */
static void done(void)
{
    kode_stage_screen_free(s_app);
    kode_wstage_free(s_w);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(s_e));
    s_app = NULL;
    s_w   = NULL;
    s_e   = NULL;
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

/** @brief Lay the screen out and give the column's scroller its overflow, as the caller does. */
static void build(void)
{
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_build(s_w, &s_d));
    kui_scroll_set_max(&s_scroll[KODE_WSTAGE_COLUMN], kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN), s_t);
    for ( uint32_t i = 0U; i < s_d.count; i++ )
    {
        kui_scroll_set_max(&s_scroll[i], kode_wstage_scroll_max(s_w, i), s_t);
    }
}

/** @brief The node of widget @p i that is its part @p part; KSTAGE_NODE_NONE for none. */
static uint32_t part_node(uint32_t i, uint32_t part)
{
    const kstage_t *const k     = kode_stage_read(kode_wstage_stage(s_w));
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

/** @brief The glass point at the middle of widget @p i's part @p part. */
static void middle(uint32_t i, uint32_t part, int16_t *x, int16_t *y)
{
    kstage_box_t box;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(kode_stage_read(kode_wstage_stage(s_w)), part_node(i, part), &box));
    *x = (int16_t)(box.x + (box.w / 2.0f));
    *y = (int16_t)(box.y + (box.h / 2.0f));
}

/** @brief One sample at a glass point; the acts land in s_out. */
static uint32_t sample(int16_t x, int16_t y, bool pressed, bool stale)
{
    TouchEvt t;

    (void)memset(&t, 0, sizeof(t));
    t.x       = x;
    t.y       = y;
    t.pressed = pressed;
    t.stale   = stale;
    s_t += STEP_MS;
    t.t_ms = s_t;
    (void)memset(s_out, 0, sizeof(s_out));
    return kode_press_sample(&s_p, &s_g, &t, s_t, s_out, KODE_PRESS_OUT_MAX);
}

/** @brief A finger pressed at a point. */
static uint32_t down(int16_t x, int16_t y)
{
    return sample(x, y, true, false);
}

/** @brief A finger lifted at a point. */
static uint32_t up(int16_t x, int16_t y)
{
    return sample(x, y, false, false);
}

/** @brief Act @p k says @p act for @p widget. */
static void act_is(uint32_t k, kode_press_do_t act, uint32_t widget)
{
    TEST_ASSERT_EQUAL(act, s_out[k].act);
    TEST_ASSERT_EQUAL_UINT32(widget, s_out[k].widget);
}

/** @brief A rectangle of the app's stage over a box, as the app holds it. */
static uint32_t app_rect(float x, float y, float w, float h)
{
    const uint32_t n = kode_stage_node_make(SLOT_A, NODE_GEN, PLACE_0);

    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(s_app, PLACE_0, NODE_GEN, KSTAGE_NODE_RECT, 0U,
                                                     KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(s_app, n, KODE_NODE_PROP_SIZE, kode_f32_bits(w),
                                                     kode_f32_bits(h)));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(s_app, n, KODE_NODE_PROP_POSITION, kode_f32_bits(x),
                                                     kode_f32_bits(y)));
    return n;
}

TEST_CASE("the notice takes every landing and a tap on OK alone closes it", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    s_g.notice = true;
    /* Off OK, over a widget: held by the notice, and nothing happens. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(1, 1));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_SYSTEM, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(0U, up(1, 1));
    TEST_ASSERT_EQUAL_UINT32(0U, down(OK_X, OK_Y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(OK_X, OK_Y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_CLOSE, s_out[0].act);

    /* Over the compass card too, and a drag closes nothing. */
    s_g.compass = true;
    s_g.buttons = 1U;
    TEST_ASSERT_EQUAL_UINT32(0U, down(OK_X, OK_Y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(OK_X, OK_Y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_CLOSE, s_out[0].act);
    TEST_ASSERT_EQUAL_UINT32(0U, down(OK_X, OK_Y));
    TEST_ASSERT_EQUAL_UINT32(0U, down(OK_X, OK_Y + DRAG));
    TEST_ASSERT_EQUAL_UINT32(0U, up(OK_X, OK_Y + DRAG));
    done();
}

TEST_CASE("the compass card takes every landing and a tap answers its button", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    (void)app_rect(0.0f, 0.0f, (float)GLASS_W, (float)GLASS_H);
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    s_g.compass = true;
    s_g.buttons = 2U;
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_SYSTEM, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y));
    /* Beside the buttons, the app's stage gets nothing either. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(1, 1));
    TEST_ASSERT_EQUAL_UINT32(0U, up(1, 1));

    TEST_ASSERT_EQUAL_UINT32(0U, down(LEFT_X, OK_Y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(LEFT_X, OK_Y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_ANSWER, s_out[0].act);
    TEST_ASSERT_EQUAL_INT32(KODE_CARD_LEFT, s_out[0].value);
    TEST_ASSERT_EQUAL_UINT32(0U, down(RIGHT_X, OK_Y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(RIGHT_X, OK_Y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_ANSWER, s_out[0].act);
    TEST_ASSERT_EQUAL_INT32(KODE_CARD_RIGHT, s_out[0].value);

    /* The notice risen over a landing on the card answers nothing at the lift. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(LEFT_X, OK_Y));
    s_g.notice = true;
    TEST_ASSERT_EQUAL_UINT32(0U, up(LEFT_X, OK_Y));
    done();
}

TEST_CASE("a landing on words passes to the app's stage node under them", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t t = add(KODE_WIDGET_KIND_TEXT, "hello there");

    build();
    const uint32_t n = app_rect(0.0f, 0.0f, (float)GLASS_W, (float)GLASS_H);

    middle(t, KODE_WSTAGE_PART_INK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_TOUCHED, s_out[0].act);
    TEST_ASSERT_EQUAL_UINT32(n, s_out[0].node);
    TEST_ASSERT_TRUE(s_out[0].down);
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_STAGE, s_p.on);
    /* The landing alone is sent: the travel and the lift send nothing. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + NUDGE, y));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x + NUDGE, y));
    done();
}

TEST_CASE("a button tapped: look down, look up and a tap at the lift", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    TEST_ASSERT_TRUE(s_out[0].down);
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_WIDGET, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + NUDGE, y + NUDGE));
    TEST_ASSERT_EQUAL_UINT32(2U, up(x + NUDGE, y + NUDGE));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    TEST_ASSERT_FALSE(s_out[0].down);
    act_is(1U, KODE_PRESS_DO_TAP, b);

    /* A finger that slid past the tap's travel looks up and taps nothing. */
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + (int16_t)KUI_GESTURE_TAP_PX + 1, y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(x + (int16_t)KUI_GESTURE_TAP_PX + 1, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);

    /* A remote sample counts as a thumb's. */
    TouchEvt t;

    (void)memset(&t, 0, sizeof(t));
    t.x       = x;
    t.y       = y;
    t.pressed = true;
    t.remote  = true;
    TEST_ASSERT_EQUAL_UINT32(1U, kode_press_sample(&s_p, &s_g, &t, s_t, s_out, KODE_PRESS_OUT_MAX));
    t.pressed = false;
    TEST_ASSERT_EQUAL_UINT32(2U, kode_press_sample(&s_p, &s_g, &t, s_t, s_out, KODE_PRESS_OUT_MAX));
    act_is(1U, KODE_PRESS_DO_TAP, b);
    done();
}

TEST_CASE("a switch flips at the lift, not at the landing", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t s = add(KODE_WIDGET_KIND_SWITCH, "Light");

    build();
    middle(s, KODE_WSTAGE_PART_TRACK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_VALUE, s);
    TEST_ASSERT_EQUAL_INT32(1, s_out[0].value);
    s_d.value[s] = 1;
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    TEST_ASSERT_EQUAL_INT32(0, s_out[0].value);
    done();
}

TEST_CASE("a button pressed then dragged vertically in a scrolling column: the column scrolls, the look comes back up, no tap", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    (void)strcpy(s_d.title, "Many");
    for ( uint32_t i = 0U; i < BUTTONS; i++ )
    {
        (void)add(KODE_WIDGET_KIND_BUTTON, "Go");
    }
    build();
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN));
    middle(0U, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, 0U);
    TEST_ASSERT_TRUE(s_out[0].down);
    /* The finger goes up: the drag is claimed, the column follows it. */
    TEST_ASSERT_EQUAL_UINT32(2U, down(x, y - DRAG));
    act_is(0U, KODE_PRESS_DO_LOOK, 0U);
    TEST_ASSERT_FALSE(s_out[0].down);
    act_is(1U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y - (2 * DRAG)));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT((float)(2 * DRAG), kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    /* Back where it landed: still no tap. */
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y));

    /* The same button in a column that fits takes no scroll: the column stays. */
    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y - DRAG));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y - DRAG));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    done();
}

TEST_CASE("a slider pressed and dragged sideways sends a value each move, none for a vertical drag", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    (void)strcpy(s_d.title, "Level");
    const uint32_t i = add(KODE_WIDGET_KIND_SLIDER, "Gain");

    s_d.lo[i] = SLIDE_LO;
    s_d.hi[i] = SLIDE_HI;
    build();
    middle(i, KODE_WSTAGE_PART_TRACK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + NUDGE, y));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x + DRAG, y));
    act_is(0U, KODE_PRESS_DO_VALUE, i);
    TEST_ASSERT_EQUAL_INT32(kode_wstage_slider_value(s_w, &s_d, i, x + DRAG), s_out[0].value);
    TEST_ASSERT_NOT_EQUAL(0, s_out[0].value);
    s_d.value[i] = s_out[0].value;
    TEST_ASSERT_EQUAL_UINT32(1U, down(x + (2 * DRAG), y));
    act_is(0U, KODE_PRESS_DO_VALUE, i);
    TEST_ASSERT_EQUAL_INT32(kode_wstage_slider_value(s_w, &s_d, i, x + (2 * DRAG)), s_out[0].value);
    s_d.value[i] = s_out[0].value;
    /* A move that changes no whole number sends nothing; nor does the lift there. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + (2 * DRAG), y + NUDGE));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x + (2 * DRAG), y + NUDGE));

    /* A vertical drag sends no value, moving or lifting. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y + DRAG));
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y + (2 * DRAG)));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y + (2 * DRAG)));

    /* A tap on the track takes the value under the lift. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_VALUE, i);
    TEST_ASSERT_EQUAL_INT32(kode_wstage_slider_value(s_w, &s_d, i, x), s_out[0].value);
    done();
}

TEST_CASE("the screen replaced mid-press taps nothing", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_g.slot = SLOT_B;
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    TEST_ASSERT_FALSE(s_out[0].down);

    /* The same slot made again is another screen. */
    s_g.slot = SLOT_A;
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_g.gen = GEN_A + 1U;
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);

    /* The notice risen mid-press taps nothing. */
    s_g.gen = GEN_A;
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_g.notice = true;
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);

    /* The glass parked mid-press taps nothing. */
    s_g.notice = false;
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_g.parked = true;
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    done();
}

TEST_CASE("the widget removed mid-press taps nothing", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);

    /* Hidden. */
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_d.flag[b] = (uint8_t)KODE_LOOK_WIDGET_HIDDEN;
    build();
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);

    /* Hidden and shown again before the lift: the hiding ended the press, and the lift taps nothing. */
    s_d.flag[b] = 0U;
    build();
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_d.flag[b] = (uint8_t)KODE_LOOK_WIDGET_HIDDEN;
    build();
    s_d.flag[b] = 0U;
    build();
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);

    /* Removed, and another widget made after it: its place is never given again, and nothing is told. */
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_d.flag[b] = (uint8_t)KODE_LOOK_WIDGET_GONE;
    (void)add(KODE_WIDGET_KIND_BUTTON, "Go");
    build();
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    done();
}

TEST_CASE("a stale sample lifts with no tap", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, sample(x, y, false, true));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    TEST_ASSERT_FALSE(s_out[0].down);
    /* The notice is not closed by a stale lift either. */
    s_g.notice = true;
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(0U, sample(x, y, false, true));
    done();
}

TEST_CASE("a landing on a parked glass wakes and its lift taps nothing", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    s_g.parked = true;
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_WAKE, s_out[0].act);
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_NONE, s_p.on);
    /* The glass woke under the finger: it still taps nothing. */
    s_g.parked = false;
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y));
    /* The next contact acts. */
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(2U, up(x, y));
    act_is(1U, KODE_PRESS_DO_TAP, b);
    done();
}

TEST_CASE("a landing beside a smaller stage's picture finds no node", "[kode_press]")
{
    kstage_fit_t f;

    fresh();
    build();
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_size(s_app, SMALL, SMALL));
    const uint32_t n = app_rect(0.0f, 0.0f, (float)SMALL, (float)SMALL);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(SMALL, SMALL, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_TRUE(0 < f.y);

    const int16_t mid_x = (int16_t)(GLASS_W / 2U);

    TEST_ASSERT_EQUAL_UINT32(0U, down(mid_x, (int16_t)(f.y - 1)));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_NONE, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(0U, up(mid_x, (int16_t)(f.y - 1)));
    TEST_ASSERT_EQUAL_UINT32(1U, down(mid_x, (int16_t)f.y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_TOUCHED, s_out[0].act);
    TEST_ASSERT_EQUAL_UINT32(n, s_out[0].node);
    TEST_ASSERT_EQUAL_UINT32(0U, up(mid_x, (int16_t)f.y));

    /* The holder's hit test alone, as the press asks it. */
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_screen_hit(s_app, mid_x, (int32_t)f.y - 1, GLASS_W, GLASS_H));
    TEST_ASSERT_EQUAL_UINT32(n, kode_stage_screen_hit(s_app, mid_x, (int32_t)f.y, GLASS_W, GLASS_H));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_screen_hit(NULL, mid_x, (int32_t)f.y, GLASS_W, GLASS_H));
    done();
}

TEST_CASE("one press per contact: a second finger's samples do not start another", "[kode_press]")
{
    int16_t ax = 0;
    int16_t ay = 0;
    int16_t bx = 0;
    int16_t by = 0;

    fresh();
    const uint32_t a = add(KODE_WIDGET_KIND_BUTTON, "One");
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Two");

    build();
    middle(a, KODE_WSTAGE_PART_PILL, &ax, &ay);
    middle(b, KODE_WSTAGE_PART_PILL, &bx, &by);
    TEST_ASSERT_EQUAL_UINT32(1U, down(ax, ay));
    act_is(0U, KODE_PRESS_DO_LOOK, a);
    /* A pressed sample on the other button is the same contact moving. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(bx, by));
    TEST_ASSERT_EQUAL_UINT32(1U, up(bx, by));
    act_is(0U, KODE_PRESS_DO_LOOK, a);
    TEST_ASSERT_FALSE(s_out[0].down);
    /* A release with no finger down asks nothing. */
    TEST_ASSERT_EQUAL_UINT32(0U, up(bx, by));
    done();
}

TEST_CASE("the acts are cut to the room given, and a NULL argument asks nothing", "[kode_press]")
{
    int16_t  x = 0;
    int16_t  y = 0;
    TouchEvt t;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    (void)memset(&t, 0, sizeof(t));
    t.x       = x;
    t.y       = y;
    t.pressed = true;
    TEST_ASSERT_EQUAL_UINT32(0U, kode_press_sample(NULL, &s_g, &t, s_t, s_out, KODE_PRESS_OUT_MAX));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_press_sample(&s_p, NULL, &t, s_t, s_out, KODE_PRESS_OUT_MAX));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_press_sample(&s_p, &s_g, NULL, s_t, s_out, KODE_PRESS_OUT_MAX));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_press_sample(&s_p, &s_g, &t, s_t, NULL, KODE_PRESS_OUT_MAX));
    TEST_ASSERT_EQUAL_UINT32(1U, kode_press_sample(&s_p, &s_g, &t, s_t, s_out, KODE_PRESS_OUT_MAX));
    t.pressed = false;
    TEST_ASSERT_EQUAL_UINT32(1U, kode_press_sample(&s_p, &s_g, &t, s_t, s_out, 1U));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    done();
}

/* ---- The column held from its body, and a scroller let go when its contact is dropped ---- */

#define LINES   10U /**< Lines under a title that overflow the body. */
#define BODY_IN 1   /**< A pixel inside the body's left edge, left of every centred line. */

/** @brief A titled column of lines only, which overflows; @p clip gets the column's body. */
static void lines_column(const kstage_node_t **clip)
{
    (void)strcpy(s_d.title, "Lines");
    for ( uint32_t i = 0U; i < LINES; i++ )
    {
        (void)add(KODE_WIDGET_KIND_TEXT, "row");
    }
    build();
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN));
    *clip = kstage_node_get(kode_stage_read(kode_wstage_stage(s_w)), part_node(KODE_WSTAGE_COLUMN,
                                                                                KODE_WSTAGE_PART_GROUP));
    TEST_ASSERT_NOT_NULL(*clip);
}

/** @brief Drag the held column up by DRAG from a landing; it follows, nothing taps. */
static void drag_column(int16_t x, int16_t y)
{
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_WIDGET, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_COLUMN, s_p.widget);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_UINT32(SLOT_A, s_out[0].slot);
    TEST_ASSERT_EQUAL_UINT32(GEN_A, s_out[0].gen);
}

TEST_CASE("an overflowing column of lines scrolls from a line and from a gap, and taps nothing", "[kode_press]")
{
    const kstage_node_t *clip = NULL;
    int16_t              x    = 0;
    int16_t              y    = 0;

    fresh();
    lines_column(&clip);
    middle(0U, KODE_WSTAGE_PART_INK, &x, &y);

    /* From a line, which takes no touch. */
    drag_column(x, y);
    TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - DRAG));

    TEST_ASSERT_EQUAL(KUI_SCROLL_THROW, s_scroll[KODE_WSTAGE_COLUMN].phase);

    /* From the gap beside it, still inside the body: the landing catches the throw. */
    const int16_t gap = (int16_t)(clip->x + (float)BODY_IN);

    TEST_ASSERT_EQUAL_UINT32(1U, down(gap, y));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_COLUMN, s_p.widget);
    const float caught = kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]);

    TEST_ASSERT_EQUAL_UINT32(1U, down(gap, y - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT(caught + (float)DRAG, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(0U, sample(gap, y - DRAG, false, true));

    /* A tap there taps nothing. */
    TEST_ASSERT_EQUAL_UINT32(0U, down(gap, y));
    TEST_ASSERT_EQUAL_UINT32(0U, up(gap, y));
    done();
}

TEST_CASE("a drag from the title, outside the column's body, scrolls nothing", "[kode_press]")
{
    const kstage_node_t *clip = NULL;

    fresh();
    lines_column(&clip);

    const int16_t x     = (int16_t)(GLASS_W / 2U);
    const int16_t title = (int16_t)(clip->y - 1.0f);

    TEST_ASSERT_EQUAL_UINT32(0U, down(x, title));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_NONE, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, title + DRAG));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, title + DRAG));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    done();
}

TEST_CASE("an app node under the column's gap keeps its touch, and the column stays", "[kode_press]")
{
    const kstage_node_t *clip = NULL;
    int16_t              x    = 0;
    int16_t              y    = 0;

    fresh();
    lines_column(&clip);
    const uint32_t n = app_rect(0.0f, 0.0f, (float)GLASS_W, (float)GLASS_H);

    middle(0U, KODE_WSTAGE_PART_INK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down((int16_t)(clip->x + (float)BODY_IN), y));
    TEST_ASSERT_EQUAL(KODE_PRESS_DO_TOUCHED, s_out[0].act);
    TEST_ASSERT_EQUAL_UINT32(n, s_out[0].node);
    TEST_ASSERT_EQUAL_UINT32(0U, down((int16_t)(clip->x + (float)BODY_IN), y - DRAG));
    TEST_ASSERT_EQUAL_UINT32(0U, up((int16_t)(clip->x + (float)BODY_IN), y - DRAG));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    done();
}

TEST_CASE("a column that fits holds no landing on its lines", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t t = add(KODE_WIDGET_KIND_TEXT, "hello there");

    build();
    middle(t, KODE_WSTAGE_PART_INK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_NONE, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y - DRAG));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - DRAG));
    done();
}

/** @brief A column dragged and held: the scroller follows a finger, DRAG down from its top. */
static void held_column(int16_t *x, int16_t *y)
{
    const kstage_node_t *clip = NULL;

    fresh();
    lines_column(&clip);
    middle(0U, KODE_WSTAGE_PART_INK, x, y);
    drag_column(*x, *y);
    TEST_ASSERT_EQUAL(KUI_SCROLL_FOLLOW, s_scroll[KODE_WSTAGE_COLUMN].phase);
}

/** @brief The scroller was let go with no speed where the drag left it, and a move follows it no more. */
static void let_go(int16_t x, int16_t y)
{
    TEST_ASSERT_EQUAL(KUI_SCROLL_IDLE, s_scroll[KODE_WSTAGE_COLUMN].phase);
    TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    if ( s_p.live )
    {
        TEST_ASSERT_EQUAL_UINT32(0U, down(x, y - (2 * DRAG)));
        TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
        TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - (2 * DRAG)));
    }
}

TEST_CASE("a dropped contact lets its scroller go with no speed: the screen replaced", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    held_column(&x, &y);
    s_g.slot = SLOT_B;
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y - DRAG - NUDGE));
    let_go(x, y);
    done();

    held_column(&x, &y);
    s_g.gen = GEN_A + 1U;
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - (2 * DRAG)));
    let_go(x, y);
    done();
}

TEST_CASE("a dropped contact lets its scroller go with no speed: a stale lift", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    held_column(&x, &y);
    /* A fast finger whose lift is stale throws nothing. */
    TEST_ASSERT_EQUAL_UINT32(0U, sample(x, y - (2 * DRAG), false, true));
    TEST_ASSERT_EQUAL(KUI_SCROLL_IDLE, s_scroll[KODE_WSTAGE_COLUMN].phase);
    TEST_ASSERT_FALSE(s_p.live);
    done();

    /* The same lift not stale throws. */
    held_column(&x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - (2 * DRAG)));
    TEST_ASSERT_EQUAL(KUI_SCROLL_THROW, s_scroll[KODE_WSTAGE_COLUMN].phase);
    done();
}

TEST_CASE("a dropped contact lets its scroller go with no speed: the notice, the compass page, a parked glass", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    held_column(&x, &y);
    s_g.notice = true;
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y - DRAG - NUDGE));
    let_go(x, y);
    done();

    held_column(&x, &y);
    s_g.compass = true;
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y - DRAG - NUDGE));
    let_go(x, y);
    done();

    held_column(&x, &y);
    s_g.parked = true;
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - (2 * DRAG)));
    let_go(x, y);
    done();
}

/* ---- What the review asked to see ---- */

TEST_CASE("a button drawn over an app node takes the landing: no TOUCHED", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    (void)app_rect(0.0f, 0.0f, (float)GLASS_W, (float)GLASS_H);
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    TEST_ASSERT_EQUAL_UINT32(2U, up(x, y));
    act_is(1U, KODE_PRESS_DO_TAP, b);
    done();
}

TEST_CASE("a landing on a button of a thrown column catches it first, looks down, and its tap goes out", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    (void)strcpy(s_d.title, "Many");
    for ( uint32_t i = 0U; i < BUTTONS; i++ )
    {
        (void)add(KODE_WIDGET_KIND_BUTTON, "Go");
    }
    build();
    middle(0U, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(2U, down(x, y - DRAG));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - DRAG));
    TEST_ASSERT_EQUAL(KUI_SCROLL_THROW, s_scroll[KODE_WSTAGE_COLUMN].phase);

    /* The test's widget stage is not scrolled, so button 0 is still under (x, y). */
    TEST_ASSERT_EQUAL_UINT32(2U, down(x, y));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    act_is(1U, KODE_PRESS_DO_LOOK, 0U);
    TEST_ASSERT_EQUAL(KUI_SCROLL_FOLLOW, s_scroll[KODE_WSTAGE_COLUMN].phase);
    /* LVGL 9.6 sends CLICKED after a press that stopped a throw: so does this. */
    TEST_ASSERT_EQUAL_UINT32(2U, up(x, y));
    act_is(1U, KODE_PRESS_DO_TAP, 0U);
    done();
}

TEST_CASE("a slider hidden mid-drag sends no value", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    (void)strcpy(s_d.title, "Level");
    const uint32_t i = add(KODE_WIDGET_KIND_SLIDER, "Gain");

    s_d.lo[i] = SLIDE_LO;
    s_d.hi[i] = SLIDE_HI;
    build();
    middle(i, KODE_WSTAGE_PART_TRACK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x + DRAG, y));
    s_d.value[i] = s_out[0].value;
    s_d.flag[i]  = (uint8_t)KODE_LOOK_WIDGET_HIDDEN;
    build();
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + (2 * DRAG), y));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x + (2 * DRAG), y));
    done();
}

TEST_CASE("a button held while a widget is added keeps its press: one tap at the lift", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);

    /* A line added: the mode goes from alone to few, and the button is laid out again. */
    const uint32_t before = part_node(b, KODE_WSTAGE_PART_PILL);

    (void)add(KODE_WIDGET_KIND_TEXT, "Hello");
    build();
    TEST_ASSERT_NOT_EQUAL(before, part_node(b, KODE_WSTAGE_PART_PILL));
    TEST_ASSERT_EQUAL_UINT32(2U, up(x, y));
    act_is(0U, KODE_PRESS_DO_LOOK, b);
    TEST_ASSERT_FALSE(s_out[0].down);
    act_is(1U, KODE_PRESS_DO_TAP, b);

    /* Another widget hidden under the finger changes nothing either. */
    const uint32_t t = s_d.count - 1U;

    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    s_d.flag[t] = (uint8_t)KODE_LOOK_WIDGET_HIDDEN;
    s_d.mode    = kode_look_mode_of(s_d.flag, s_d.count);
    build();
    TEST_ASSERT_EQUAL_UINT32(2U, up(x, y));
    act_is(1U, KODE_PRESS_DO_TAP, b);
    done();
}

TEST_CASE("a button laid out again keeps the look of the finger on it", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    kode_wstage_press_look(s_w, &s_d, b, true);
    (void)add(KODE_WIDGET_KIND_TEXT, "Hello");
    build();

    const kstage_node_t *const pill = kstage_node_get(kode_stage_read(kode_wstage_stage(s_w)),
                                                      part_node(b, KODE_WSTAGE_PART_PILL));

    TEST_ASSERT_NOT_NULL(pill);
    TEST_ASSERT_EQUAL_HEX32(KUI_PALETTE_REST_GREY, pill->rgb);
    TEST_ASSERT_EQUAL_UINT32(2U, up(x, y));
    done();
}

TEST_CASE("a slider dragged while the mode changes goes on from where the finger is", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add(KODE_WIDGET_KIND_SLIDER, "Gain");

    s_d.lo[i] = SLIDE_LO;
    s_d.hi[i] = SLIDE_HI;
    build();
    middle(i, KODE_WSTAGE_PART_TRACK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x + DRAG, y));
    s_d.value[i] = s_out[0].value;

    (void)add(KODE_WIDGET_KIND_TEXT, "Hello");
    build();
    TEST_ASSERT_EQUAL_UINT32(1U, down(x + (2 * DRAG), y));
    act_is(0U, KODE_PRESS_DO_VALUE, i);
    TEST_ASSERT_EQUAL_INT32(kode_wstage_slider_value(s_w, &s_d, i, x + (2 * DRAG)), s_out[0].value);
    s_d.value[i] = s_out[0].value;
    TEST_ASSERT_EQUAL_UINT32(1U, up(x + (3 * DRAG), y));
    act_is(0U, KODE_PRESS_DO_VALUE, i);
    TEST_ASSERT_EQUAL_INT32(kode_wstage_slider_value(s_w, &s_d, i, x + (3 * DRAG)), s_out[0].value);
    done();
}

TEST_CASE("a slider removed mid-drag ends its press with nothing told", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add(KODE_WIDGET_KIND_SLIDER, "Gain");

    s_d.lo[i] = SLIDE_LO;
    s_d.hi[i] = SLIDE_HI;
    build();
    middle(i, KODE_WSTAGE_PART_TRACK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x + DRAG, y));
    s_d.value[i] = s_out[0].value;
    s_d.flag[i]  = (uint8_t)KODE_LOOK_WIDGET_GONE;
    build();
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + (2 * DRAG), y));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x + (2 * DRAG), y));
    done();
}

TEST_CASE("a button hidden and shown before the landing keeps its press across a remake", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t b = add(KODE_WIDGET_KIND_BUTTON, "Go");

    build();
    s_d.flag[b] = (uint8_t)KODE_LOOK_WIDGET_HIDDEN;
    build();
    s_d.flag[b] = 0U;
    build();
    middle(b, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    (void)add(KODE_WIDGET_KIND_TEXT, "Hello");
    build();
    TEST_ASSERT_EQUAL_UINT32(2U, up(x, y));
    act_is(1U, KODE_PRESS_DO_TAP, b);
    done();
}

TEST_CASE("a slider hidden mid-drag and shown again ends its drag with nothing told", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add(KODE_WIDGET_KIND_SLIDER, "Gain");

    s_d.lo[i] = SLIDE_LO;
    s_d.hi[i] = SLIDE_HI;
    build();
    middle(i, KODE_WSTAGE_PART_TRACK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x + DRAG, y));
    s_d.value[i] = s_out[0].value;
    s_d.flag[i]  = (uint8_t)KODE_LOOK_WIDGET_HIDDEN;
    build();
    s_d.flag[i] = 0U;
    build();
    TEST_ASSERT_EQUAL_UINT32(0U, down(x + (2 * DRAG), y));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x + (2 * DRAG), y));
    done();
}

TEST_CASE("the look goes back to the contact's own screen when another is shown before a vertical claim", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    (void)strcpy(s_d.title, "Many");
    for ( uint32_t i = 0U; i < BUTTONS; i++ )
    {
        (void)add(KODE_WIDGET_KIND_BUTTON, "Go");
    }
    build();
    middle(0U, KODE_WSTAGE_PART_PILL, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(SLOT_A, s_out[0].slot);
    TEST_ASSERT_EQUAL_UINT32(GEN_A, s_out[0].gen);
    s_g.slot = SLOT_B;
    s_g.gen  = GEN_A + 1U;
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y - DRAG));
    act_is(0U, KODE_PRESS_DO_LOOK, 0U);
    TEST_ASSERT_FALSE(s_out[0].down);
    TEST_ASSERT_EQUAL_UINT32(SLOT_A, s_out[0].slot);
    TEST_ASSERT_EQUAL_UINT32(GEN_A, s_out[0].gen);
    /* Let go, the column followed no more: the look is given once. */
    TEST_ASSERT_EQUAL(KUI_SCROLL_IDLE, s_scroll[KODE_WSTAGE_COLUMN].phase);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - DRAG));
    done();
}

/* ---- Lists ---- */

/** @brief Add a list of @p n rows, "row 0" to "row n-1", none chosen; its rows are s_rows[@p k]. */
static uint32_t add_list(uint32_t n, uint32_t k)
{
    const uint32_t i = add(KODE_WIDGET_KIND_LIST, "");

    (void)memset(&s_rows[k], 0, sizeof(s_rows[k]));
    for ( uint32_t r = 0U; r < n; r++ )
    {
        (void)snprintf(s_rows[k].text[r], KODE_SCREEN_TEXT_MAX, "row %u", (unsigned)r);
    }
    s_rows[k].count = n;
    s_d.rows[i]     = &s_rows[k];
    s_d.value[i]    = -1;
    return i;
}

/** @brief The glass point at the middle of list @p i's row @p r, as it is scrolled now. */
static void row_middle(uint32_t i, uint32_t r, int16_t *x, int16_t *y)
{
    const kstage_t *const k    = kode_stage_read(kode_wstage_stage(s_w));
    uint32_t              seen = 0U;
    bool                  hit  = false;

    for ( uint32_t j = 0U; (!hit) && (j < kstage_count(k)); j++ )
    {
        const uint32_t n = kstage_node_at(k, j);
        uint32_t       p = KODE_WSTAGE_PARTS;

        if ( (i == kode_wstage_widget_of(s_w, n, &p)) && (KODE_WSTAGE_PART_ROW == p) )
        {
            if ( seen == r )
            {
                kstage_box_t box;

                TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(k, n, &box));
                *x  = (int16_t)(box.x + (box.w / 2.0f));
                *y  = (int16_t)(box.y + (box.h / 2.0f));
                hit = true;
            }
            seen++;
        }
    }
    TEST_ASSERT_TRUE(hit);
    TEST_ASSERT_EQUAL_INT32((int32_t)r, kode_wstage_row_at(s_w, &s_d, i, *y));
}

/** @brief A tap at a point: @p n acts at the lift. */
static void tap_at(int16_t x, int16_t y, uint32_t n)
{
    (void)down(x, y);
    TEST_ASSERT_EQUAL_UINT32(n, up(x, y));
}

TEST_CASE("a list row tapped sends the row, the row already chosen again; a gap chooses nothing", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add_list(ROWS_MANY, 0U);

    build();
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, i));
    row_middle(i, ROW_PICK, &x, &y);
    tap_at(x, y, 1U);
    act_is(0U, KODE_PRESS_DO_ROW, i);
    TEST_ASSERT_EQUAL_INT32((int32_t)ROW_PICK, s_out[0].value);

    /* Chosen already: it is sent again. */
    s_d.value[i] = (int32_t)ROW_PICK;
    tap_at(x, y, 1U);
    act_is(0U, KODE_PRESS_DO_ROW, i);
    TEST_ASSERT_EQUAL_INT32((int32_t)ROW_PICK, s_out[0].value);

    /* The gap under the row. */
    int16_t gx = 0;
    int16_t gy = 0;

    row_middle(i, ROW_PICK + 1U, &gx, &gy);
    const int16_t gap = (int16_t)((y + gy) / 2);

    TEST_ASSERT_EQUAL_INT32(NO_ROW, kode_wstage_row_at(s_w, &s_d, i, gap));
    tap_at(x, gap, 0U);
    done();
}

TEST_CASE("a list dragged scrolls and selects nothing", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add_list(ROWS_MANY, 0U);

    build();
    row_middle(i, ROW_PICK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, i);
    TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[i]));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y - DRAG));
    TEST_ASSERT_EQUAL(KUI_SCROLL_THROW, s_scroll[i].phase);
    done();
}

TEST_CASE("a landing on a moving list catches it first, then its tap sends the row under the finger", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add_list(ROWS_MANY, 0U);

    build();
    row_middle(i, ROW_PICK, &x, &y);
    (void)down(x, y);
    (void)down(x, y - DRAG);
    (void)up(x, y - DRAG);
    TEST_ASSERT_EQUAL(KUI_SCROLL_THROW, s_scroll[i].phase);

    /* The caller draws the throw where it is: the rows move with it. */
    kode_wstage_scroll_to(s_w, i, kui_scroll_pos(&s_scroll[i]));
    int16_t rx = 0;
    int16_t ry = 0;

    row_middle(i, ROW_FAR, &rx, &ry);
    TEST_ASSERT_EQUAL_UINT32(1U, down(rx, ry));
    act_is(0U, KODE_PRESS_DO_SCROLL, i);
    TEST_ASSERT_EQUAL(KUI_SCROLL_FOLLOW, s_scroll[i].phase);
    TEST_ASSERT_EQUAL_UINT32(1U, up(rx, ry));
    act_is(0U, KODE_PRESS_DO_ROW, i);
    TEST_ASSERT_EQUAL_INT32((int32_t)ROW_FAR, s_out[0].value);
    done();
}

TEST_CASE("a list cut shorter or emptied mid-press sends no row past its new end", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add_list(ROWS_MANY, 0U);

    build();
    row_middle(i, ROW_FAR, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    s_rows[0].count = ROWS_FEW;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
    kode_wstage_settle(s_w, &s_d);
    kui_scroll_set_max(&s_scroll[i], kode_wstage_scroll_max(s_w, i), s_t);
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y));

    /* Emptied: a row that was there sends nothing. */
    s_rows[0].count = ROWS_MANY;
    build();
    row_middle(i, 0U, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    s_rows[0].count = 0U;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
    kode_wstage_settle(s_w, &s_d);
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y));
    done();
}

/** @brief A screen among many whose first widget is a list of ROWS_FEW rows drawn as one stepping row. */
static uint32_t stepper(void)
{
    const uint32_t i = add_list(ROWS_FEW, 0U);

    (void)add(KODE_WIDGET_KIND_TEXT, "one");
    (void)add(KODE_WIDGET_KIND_TEXT, "two");
    (void)add(KODE_WIDGET_KIND_TEXT, "three");
    TEST_ASSERT_EQUAL(KODE_LOOK_MANY, s_d.mode);
    TEST_ASSERT_FALSE(kode_wstage_list_scrolls(&s_d, i));
    build();
    return i;
}

TEST_CASE("a stepper's half tapped steps, and at either end sends nothing", "[kode_press]")
{
    kstage_box_t box;

    fresh();
    const uint32_t i = stepper();

    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(kode_stage_read(kode_wstage_stage(s_w)),
                                               part_node(i, KODE_WSTAGE_PART_ROW), &box));
    const int16_t left  = (int16_t)(box.x + (float)EDGE_IN);
    const int16_t right = (int16_t)((box.x + box.w) - (float)EDGE_IN);
    const int16_t y     = (int16_t)(box.y + (box.h / 2.0f));

    s_d.value[i] = 1;
    tap_at(left, y, 1U);
    act_is(0U, KODE_PRESS_DO_ROW, i);
    TEST_ASSERT_EQUAL_INT32(0, s_out[0].value);
    tap_at(right, y, 1U);
    act_is(0U, KODE_PRESS_DO_ROW, i);
    TEST_ASSERT_EQUAL_INT32(2, s_out[0].value);

    /* At either end the step stays where it is: nothing goes out. */
    s_d.value[i] = 0;
    tap_at(left, y, 0U);
    s_d.value[i] = (int32_t)ROWS_FEW - 1;
    tap_at(right, y, 0U);

    /* None chosen: a step either way chooses the first. */
    s_d.value[i] = -1;
    tap_at(left, y, 1U);
    TEST_ASSERT_EQUAL_INT32(0, s_out[0].value);

    /* Emptied mid-press: nothing. */
    s_d.value[i] = 1;
    (void)down(right, y);
    s_rows[0].count = 0U;
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, i));
    kode_wstage_settle(s_w, &s_d);
    TEST_ASSERT_EQUAL_UINT32(0U, up(right, y));
    done();
}

/** @brief LISTS lists of ROWS_MANY rows among few, in a column that overflows. */
static void lists_column(void)
{
    for ( uint32_t k = 0U; k < LISTS; k++ )
    {
        (void)add_list(ROWS_MANY, k);
    }
    build();
    TEST_ASSERT_TRUE(kode_wstage_list_scrolls(&s_d, 0U));
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, 0U));
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN));
}

TEST_CASE("a list that can move takes the drag; at its end the column does; the drag stays with who took it", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    lists_column();
    row_middle(0U, 0U, &x, &y);

    /* At its top, a finger going up moves the list, and past its end it stays the list's. */
    (void)down(x, y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, 0U);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    const float max = kode_wstage_scroll_max(s_w, 0U);

    TEST_ASSERT_EQUAL_UINT32(1U, down(x, (int16_t)(y - DRAG - (int16_t)max)));
    act_is(0U, KODE_PRESS_DO_SCROLL, 0U);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    (void)sample(x, y, false, true);

    /* At its top, a finger going down cannot move it: the column takes the drag. */
    fresh();
    lists_column();
    row_middle(0U, 0U, &x, &y);
    (void)down(x, y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y + DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[0]));
    TEST_ASSERT_EQUAL(KUI_SCROLL_IDLE, s_scroll[0].phase);
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y + DRAG));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[0]));

    /* At its far end, a finger going up passes to the column; going back down stays the column's. */
    fresh();
    lists_column();
    row_middle(0U, 0U, &x, &y);
    kui_scroll_init(&s_scroll[0], kode_wstage_scroll_max(s_w, 0U));
    s_scroll[0].pos = kode_wstage_scroll_max(s_w, 0U);
    kode_wstage_scroll_to(s_w, 0U, s_scroll[0].pos);
    row_middle(0U, ROWS_MANY - 1U, &x, &y);
    (void)down(x, y);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, y + DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT(kode_wstage_scroll_max(s_w, 0U), kui_scroll_pos(&s_scroll[0]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y + DRAG));
    done();
}

TEST_CASE("a list tapped in an overflowing column leaves the column where it was", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    lists_column();
    row_middle(0U, ROW_PICK, &x, &y);
    tap_at(x, y, 1U);
    act_is(0U, KODE_PRESS_DO_ROW, 0U);
    TEST_ASSERT_EQUAL(KUI_SCROLL_IDLE, s_scroll[0].phase);
    TEST_ASSERT_EQUAL(KUI_SCROLL_IDLE, s_scroll[KODE_WSTAGE_COLUMN].phase);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    done();
}

TEST_CASE("a placed list chains to nothing: a vertical drag on it scrolls no column", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add_list(ROWS_MANY, 0U);

    s_d.flag[i] |= (uint8_t)KODE_LOOK_WIDGET_PLACED;
    s_d.place_x[i] = 0;
    s_d.place_y[i] = 0;
    for ( uint32_t k = 0U; k < TEXTS; k++ )
    {
        (void)add(KODE_WIDGET_KIND_TEXT, "row");
    }
    build();
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, KODE_WSTAGE_COLUMN));
    middle(i, KODE_WSTAGE_PART_ROW, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_WIDGET, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(i, s_p.widget);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y - DRAG));
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y + DRAG));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, y + DRAG));
    done();
}

/** @brief The glass row halfway between list @p i's rows @p r and @p r + 1: their gap. */
static int16_t row_gap(uint32_t i, uint32_t r, int16_t *x)
{
    int16_t ay = 0;
    int16_t bx = 0;
    int16_t by = 0;

    row_middle(i, r, x, &ay);
    row_middle(i, r + 1U, &bx, &by);
    const int16_t gap = (int16_t)((ay + by) / 2);

    TEST_ASSERT_EQUAL_INT32(NO_ROW, kode_wstage_row_at(s_w, &s_d, i, gap));
    return gap;
}

/** @brief List @p i's view on the glass: top and bottom rows. */
static void list_view(uint32_t i, float *top, float *bottom)
{
    const kstage_t *const      k    = kode_stage_read(kode_wstage_stage(s_w));
    const uint32_t             node = kode_wstage_part_node(s_w, i, KODE_WSTAGE_PART_GROUP);
    const kstage_node_t *const n    = kstage_node_get(k, node);
    kstage_box_t               box;

    TEST_ASSERT_NOT_NULL(n);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_box(k, node, &box));
    *top    = box.y;
    *bottom = box.y + n->h;
}

TEST_CASE("a list's gap holds the list: a tap there chooses nothing, a drag from it scrolls the list", "[kode_press]")
{
    int16_t x = 0;

    fresh();
    const uint32_t i = add_list(ROWS_MANY, 0U);

    build();
    const int16_t gap = row_gap(i, ROW_PICK, &x);

    TEST_ASSERT_EQUAL_UINT32(0U, down(x, gap));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_WIDGET, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(i, s_p.widget);
    TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_PART_GROUP, s_p.part);
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, gap));

    TEST_ASSERT_EQUAL_UINT32(0U, down(x, gap));
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, gap - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, i);
    TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[i]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, gap - DRAG));
    done();
}

TEST_CASE("a drag from a list's gap at its far end scrolls the column", "[kode_press]")
{
    int16_t x = 0;

    fresh();
    lists_column();
    const float max = kode_wstage_scroll_max(s_w, 0U);

    kui_scroll_init(&s_scroll[0], max);
    s_scroll[0].pos = max;
    kode_wstage_scroll_to(s_w, 0U, max);
    const int16_t gap = row_gap(0U, ROWS_MANY - 2U, &x);

    TEST_ASSERT_EQUAL_UINT32(0U, down(x, gap));
    TEST_ASSERT_EQUAL_UINT32(0U, s_p.widget);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, gap - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT((float)DRAG, kui_scroll_pos(&s_scroll[KODE_WSTAGE_COLUMN]));
    TEST_ASSERT_EQUAL_FLOAT(max, kui_scroll_pos(&s_scroll[0]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, gap - DRAG));
    done();
}

TEST_CASE("a point in the column's body beside every list goes to the column", "[kode_press]")
{
    int16_t x   = 0;
    int16_t y   = 0;
    float   top = 0.0f;
    float   end = 0.0f;
    float   top1 = 0.0f;
    float   end1 = 0.0f;

    fresh();
    lists_column();
    row_middle(0U, 0U, &x, &y);
    list_view(0U, &top, &end);
    list_view(1U, &top1, &end1);
    TEST_ASSERT_TRUE(end < top1);
    const int16_t between = (int16_t)((end + top1) / 2.0f);

    TEST_ASSERT_EQUAL_UINT32(0U, down(x, between));
    TEST_ASSERT_EQUAL(KODE_PRESS_ON_WIDGET, s_p.on);
    TEST_ASSERT_EQUAL_UINT32(KODE_WSTAGE_COLUMN, s_p.widget);
    TEST_ASSERT_EQUAL_UINT32(1U, down(x, between - DRAG));
    act_is(0U, KODE_PRESS_DO_SCROLL, KODE_WSTAGE_COLUMN);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kui_scroll_pos(&s_scroll[0]));
    TEST_ASSERT_EQUAL_UINT32(0U, up(x, between - DRAG));
    done();
}

TEST_CASE("a tap sends the row the finger landed on, though the text above grew before the lift", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t above = add(KODE_WIDGET_KIND_TEXT, "above");
    const uint32_t i     = add_list(ROWS_MANY, 0U);

    build();
    TEST_ASSERT_TRUE(kode_wstage_list_scrolls(&s_d, i));
    row_middle(i, ROW_PICK, &x, &y);
    TEST_ASSERT_EQUAL_UINT32(0U, down(x, y));

    /* The text wraps to more lines and the list moves down: the point is over another row at the lift. */
    (void)strncpy(s_d.text[above], "a text above the list that wraps to three lines or more, so that the list under it moves down by more than a row", KODE_SCREEN_TEXT_MAX - 1U);
    TEST_ASSERT_EQUAL(KODE_OK, kode_wstage_say(s_w, &s_d, above));
    kode_wstage_settle(s_w, &s_d);
    TEST_ASSERT_NOT_EQUAL((int32_t)ROW_PICK, kode_wstage_row_at(s_w, &s_d, i, y));
    TEST_ASSERT_EQUAL_UINT32(1U, up(x, y));
    act_is(0U, KODE_PRESS_DO_ROW, i);
    TEST_ASSERT_EQUAL_INT32((int32_t)ROW_PICK, s_out[0].value);
    done();
}

TEST_CASE("a thrown list whose screen is laid out again keeps its throw", "[kode_press]")
{
    int16_t x = 0;
    int16_t y = 0;

    fresh();
    const uint32_t i = add_list(ROWS_MANY, 0U);

    (void)add(KODE_WIDGET_KIND_TEXT, "Hello");
    build();
    row_middle(i, ROW_PICK, &x, &y);
    (void)down(x, y);
    (void)down(x, y - DRAG);
    (void)up(x, y - DRAG);
    TEST_ASSERT_EQUAL(KUI_SCROLL_THROW, s_scroll[i].phase);

    const float at = kui_scroll_pos(&s_scroll[i]);

    (void)add(KODE_WIDGET_KIND_TEXT, "World");
    build();
    TEST_ASSERT_EQUAL(KUI_SCROLL_THROW, s_scroll[i].phase);
    TEST_ASSERT_EQUAL_FLOAT(at, kui_scroll_pos(&s_scroll[i]));
    TEST_ASSERT_TRUE(0.0f < kode_wstage_scroll_max(s_w, i));
    done();
}
