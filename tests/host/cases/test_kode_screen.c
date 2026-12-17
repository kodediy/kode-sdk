/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_screen.c
 * @brief The standard layer's screen: the kept screens and their widget calls, down to the AO.
 */
#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "display_sleep.h"
#include "fakes.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kode.h"
#include "kode_entry.h"
#include "kaos.h"
#include "kbsp_board.h"
#include "kdrv_compose.h"
#include "kdrv_qmc5883p.h"
#include "kode_look.h"
#include "kui_glyph_names.h"
#include "kui_gesture.h"
#include "kode_press.h"
#include "kode_screen_priv.h"
#include "kode_stage_screen.h"
#include "kode_wstage.h"
#include "kstage_tex.h"
#include "kode_standard_ao.h"
#include "kode_sys.h"
#include "kode_sys_priv.h"
#include "kqp.h"
#include "qf_support.h"

/** @brief Stack of a test task, in bytes. */
#define TEST_STACK_BYTES 8192U

/** @brief Level of a test task: above the main task, below the Active Object. */
#define TEST_PRIO 2U

/** @brief The longest a case waits for a task or the fake, in ms. */
#define TEST_WAIT_MS 4000U

/** @brief Requests the fake can count before the semaphore is full. */
#define SEEN_MAX 4096U

/** @brief Credits one sleep of the caller hands the gated fake. */
#define CREDITS_PER_SLEEP 4U

/** @brief Room for an error's words in a case. */
#define ERR_WORDS_MAX 96U

/** @brief set_text calls of the long loop. */
#define LOOP_CALLS 2000U

/** @brief Bytes of a text longer than a widget takes. */
#define LONG_TEXT_BYTES (KODE_WIDGET_TEXT_MAX + 8U)

/** @brief Bytes of an error a case words itself. */
#define WANT_MAX 96U

/** @brief Requests that fill the queue while the fake is held, with room to spare. */
#define FILL_CALLS 64U

/** @brief Requests whose op the fake keeps, the last ones, in the order handed. */
#define OPS_LOG_MAX 16U

/* ---- The fake screen ------------------------------------------------------- */

static SemaphoreHandle_t s_seen;          /**< Given once per request handled.    */
static SemaphoreHandle_t s_credit;        /**< Taken once per request while gated. */
static atomic_bool       s_gated;         /**< The fake waits for a credit.       */
static _Atomic uint32_t  s_attach_n;      /**< attach() calls since boot.         */
static _Atomic uint32_t  s_req_n;         /**< Requests handled since boot.       */
static KodeScreenReqEvt  s_last;          /**< A copy of the last request.        */
static _Atomic uint32_t  s_gen;           /**< The generation of the last screen made, new or kept. */
static _Atomic uint32_t  s_slot;          /**< Its slot.                                   */
static uint32_t          s_slot_gen[KODE_SCREENS_MAX]; /**< Each slot's screen, 0 for none.  */
static kode_stage_screen_t *s_fake_hold[KODE_SCREENS_MAX]; /**< Each slot's stage holder, as the real table keeps it. */
static kode_wstage_t       *s_fake_ws[KODE_SCREENS_MAX];   /**< Each slot's widget stage, as the real table keeps it. */
static kode_stages_t       *s_fake_engine;                  /**< The engine the fake's prepare made. */
static _Atomic uint32_t  s_shown_slot;    /**< The slot on the glass.                      */
static _Atomic uint32_t  s_shown_gen;     /**< The generation of the screen on it.         */
static kode_canvasbuf_t *s_canvas;        /**< The pixels of the last canvas request. */
static atomic_bool       s_retired;       /**< A screen request has retired its canvases. */
static atomic_bool       s_drop_text;     /**< The fake drops the texts it is handed.    */
static _Atomic uint32_t  s_buttons[KODE_SCREENS_MAX]; /**< Each slot's buttons, a bit per place, as the fake was handed them. */
static kode_frame_t      s_frame;         /**< A copy of the last frame's changes; count 0 for a frame that carried none. */
static uint32_t          s_frame_due;     /**< When the fake's last frame was due, us. */
static bool              s_frame_once;    /**< The fake has answered a waiter: s_frame_due holds a time. */
static _Atomic uint8_t   s_ops[OPS_LOG_MAX]; /**< Each request's op, by its number s_req_n, in a ring. */
static int32_t           s_nums[OPS_LOG_MAX][2]; /**< Each request's num[0] and num[1], likewise. */
static float             s_set_body[2];          /**< The body's position when the last stage position change
                                                  *   reached the fake: the body is written before the post. */
static bool              s_set_shown;            /**< The body shown when the last visibility change reached it. */
static uint16_t          s_stage_px0;     /**< The first RGB565 pixel of the last stage texture handed, as it came. */
static uint8_t           s_wop[KODE_SCREENS_MAX][KODE_WIDGETS_MAX];  /**< The op that added each widget, as the fake was handed it. */
static int32_t           s_wval[KODE_SCREENS_MAX][KODE_WIDGETS_MAX]; /**< Each widget's value, as the fake keeps it.            */

/**
 * @brief What the real table does when a finger flips a switch of the screen it
 *        shows: the value kept on both sides, then node_changed.
 */
static void fake_switch_flip(uint32_t slot, uint32_t gen, uint32_t place)
{
    int32_t v = 1;

    if ( 0 != s_wval[slot][place] )
    {
        v = 0;
    }
    s_wval[slot][place] = v;
    kode_widget_value_changed(slot, gen, place, v);
    (void)kode_event_push_node(KODE_EVENT_NODE_CHANGED, kode_node_make(slot, gen, place + 1U), v);
}

/**
 * @brief What the real table does with a value the app set: it shows it, and
 *        the app's copy follows it.
 */
static void fake_value_set(uint32_t slot, uint32_t gen, uint32_t place, int32_t value)
{
    s_wval[slot][place] = value;
    kode_widget_value_changed(slot, gen, place, value);
}

/** @brief What the real table does with a frame's value changes: each one as a value set. */
static void fake_frame_values(const kode_frame_t *f)
{
    for ( uint32_t i = 0U; i < f->count; i++ )
    {
        uint32_t slot  = 0U;
        uint32_t gen   = 0U;
        uint32_t place = 0U;

        if ( (KODE_NODE_PROP_VALUE == f->change[i].prop) && kode_node_split(f->change[i].node, &slot, &gen, &place)
             && (KODE_SCREENS_MAX > slot) && (0U < place) && (KODE_WIDGETS_MAX >= place) )
        {
            fake_value_set(slot, gen, place - 1U, f->change[i].a);
        }
    }
}

/**
 * @brief What the real table does when a finger drags a slider of the screen
 *        it shows to @p value: only a change of its whole number is kept and sent.
 */
static void fake_slide(uint32_t slot, uint32_t gen, uint32_t place, int32_t value)
{
    if ( (atomic_load(&s_shown_slot) == slot) && (KODE_SCREENS_MAX > slot) && (KODE_WIDGETS_MAX > place)
         && ((uint8_t)KODE_SCREEN_OP_SLIDER == s_wop[slot][place])
         && kode_look_value_take(&s_wval[slot][place], value) )
    {
        kode_widget_value_changed(slot, gen, place, value);
        (void)kode_event_push_node(KODE_EVENT_NODE_CHANGED, kode_node_make(slot, gen, place + 1U), value);
    }
}

/**
 * @brief What the real table does when a finger lifts off row @p row of the
 *        list at @p place, having travelled @p travel px since it landed: a
 *        tap chooses the row and sends node_selected; a drag only scrolls.
 */
static void fake_list_lift(uint32_t slot, uint32_t gen, uint32_t place, int32_t row, int32_t travel)
{
    kui_gesture_t g;

    kui_gesture_press(&g, 0, 0, 0U, false);
    (void)kui_gesture_move(&g, 0, travel);
    if ( KUI_GESTURE_TAP == kui_gesture_release(&g, 0, travel) )
    {
        s_wval[slot][place] = row;
        kode_widget_value_changed(slot, gen, place, row);
        (void)kode_event_push_node(KODE_EVENT_NODE_SELECTED, kode_node_make(slot, gen, place + 1U), row);
    }
}

/** @brief Whether the widget at @p place of the screen on the glass is a list, as the fake was handed it. */
static bool fake_is_list(uint32_t place)
{
    const uint32_t slot = atomic_load(&s_shown_slot);

    return (KODE_SCREENS_MAX > slot) && (KODE_WIDGETS_MAX > place)
           && ((uint8_t)KODE_SCREEN_OP_LIST == s_wop[slot][place]);
}

/** @brief Whether the widget at @p place of the screen on the glass is a slider, as the fake was handed it. */
static bool fake_is_slider(uint32_t place)
{
    const uint32_t slot = atomic_load(&s_shown_slot);

    return (KODE_SCREENS_MAX > slot) && (KODE_WIDGETS_MAX > place)
           && ((uint8_t)KODE_SCREEN_OP_SLIDER == s_wop[slot][place]);
}

/**
 * @brief The fake's click on the button at @p place of the kept screen @p slot,
 *        @p gen: as the real table's button callback, it hands over only a
 *        click on the screen it shows.
 */
static void fake_click(uint32_t slot, uint32_t gen, uint32_t place)
{
    if ( (atomic_load(&s_shown_slot) == slot) && (KODE_SCREENS_MAX > slot) && (KODE_WIDGETS_MAX > place)
         && ((uint8_t)KODE_SCREEN_OP_SWITCH == s_wop[slot][place]) )
    {
        fake_switch_flip(slot, gen, place);
    }
    else if ( atomic_load(&s_shown_slot) == slot )
    {
        kode_widget_tapped(slot, gen, place);
        if ( (KODE_SCREENS_MAX > slot) && (KODE_WIDGETS_MAX > place)
             && (0U != ((atomic_load(&s_buttons[slot]) >> place) & 1U)) )
        {
            (void)kode_event_push_node(KODE_EVENT_NODE_PRESSED, kode_node_make(slot, gen, place + 1U), 0);
        }
    }
}

/**
 * @brief What the real table does when the glass changes screen: the one it
 *        leaves is hidden, then the one it takes is shown.
 * @param slot The screen now on the glass.
 * @param gen  Its generation.
 */
static void fake_glass_turn(uint32_t slot, uint32_t gen)
{
    const uint32_t left_slot = atomic_load(&s_shown_slot);
    const uint32_t left_gen  = atomic_load(&s_shown_gen);

    atomic_store(&s_shown_slot, slot);
    atomic_store(&s_shown_gen, gen);
    if ( (left_slot != slot) || (left_gen != gen) )
    {
        if ( 0U != left_gen )
        {
            (void)kode_event_push_node(KODE_EVENT_SCREEN_HIDDEN,
                                       kode_node_make(left_slot, left_gen, KODE_NODE_PLACE_ROOT), 0);
        }
        (void)kode_event_push_node(KODE_EVENT_SCREEN_SHOWN, kode_node_make(slot, gen, KODE_NODE_PLACE_ROOT), 0);
    }
}

/** @brief Requests for the calibration's sheet the fake keeps, one a per cent and the words. */
#define SHEET_LOG_MAX  128U

/** @brief The first characters kept of what the sheet says. */
#define SHEET_LINE_MAX 64U

/** @brief What one request asked of the calibration's sheet (KODE_SCREEN_OP_COMPASS). */
typedef struct {
    char     line[SHEET_LINE_MAX];  /**< What it says; "" when it is taken down. */
    int32_t  pct;                   /**< The progress.                           */
    uint32_t at_ms;                 /**< khal_time_ms() when it was handled.     */
} sheet_t;

static sheet_t           s_sheet[SHEET_LOG_MAX];  /**< The first ones, in order.   */
static _Atomic uint32_t  s_sheet_n;               /**< How many there were.        */

static atomic_bool       s_prepare_ok = true;   /**< prepare() has memory to give.     */
static _Atomic uint32_t  s_park_n;              /**< DISPLAY_PARK_SIG the fake was handed. */
static _Atomic uint32_t  s_park_seq;            /**< The number the last park carried.   */
static _Atomic uint32_t  s_crit_n;              /**< POWER_CRITICAL_SIG the fake was handed. */
static atomic_bool       s_crit;                /**< What the last one said.             */
static _Atomic uint32_t  s_refused;             /**< The refusal word the fake answers a frame with. */
static _Atomic uint32_t  s_refused_bytes;       /**< A refused label text's bytes it answers with, and KODE_STAGE_TEXT_NO_MEMORY. */

/** @brief The fake's prepare: the screen's memory and the engine, or the engine refused in its words. */
static bool fake_prepare(void)
{
    const bool ok = atomic_load(&s_prepare_ok);

    if ( ok && (NULL == s_fake_engine) )
    {
        s_fake_engine = kode_stages_create();
    }
    if ( !ok )
    {
        /* As kode_screen.c's prepare says an engine PSRAM refused. */
        kode_err_set("no memory for the screen's stage (%" PRIu32 " bytes)", kode_stages_bytes());
    }
    return ok && (NULL != s_fake_engine);
}

/** The engine kode_screen.c's prepare makes on the board; the fake's here. */
kode_stages_t *kode_screen_engine(void)
{
    return s_fake_engine;
}

/** @brief The fake's attach: count it. */
static void fake_attach(QActive *ao)
{
    (void)ao;
    (void)atomic_fetch_add(&s_attach_n, 1U);
}

/**
 * @brief What the fake draws for a text: one pixel of its colour at its x and y.
 * @param r The request.
 */
static void text_paint(const KodeScreenReqEvt *r)
{
    static const uint8_t full = 255U;
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;

    kode_canvasbuf_t *b = NULL;

    if ( kode_stage_node_split(r->widget, NULL, NULL, NULL) )
    {
        b = kode_canvasbuf_find(r->widget);
    }
    else
    {
        (void)kode_node_split(r->widget, &slot, &gen, &place);
        b = kode_canvasbuf_get(slot, gen, place - 1U);
    }

    if ( NULL != b )
    {
        (void)kode_canvasbuf_blend_mask(b, r->num[0], r->num[1], &full, 1U, 1U, 1U,
                                        (kode_color_t)((uint32_t)r->num[2] & KODE_TEXT_RGB_MASK));
    }
}

/** @brief Stage canvases the fake holds at once. */
#define FAKE_STAGE_CANVASES 8U

/** @brief The handles of the stage canvases the fake holds; 0 for none. */
static uint32_t s_stage_cv[FAKE_STAGE_CANVASES];

/**
 * @brief What the real table does with a stage canvas: it holds the pixels
 *        from the add and drops them with the node, or with its screen.
 * @param handle The node's handle; 0 to drop every one of @p slot.
 * @param slot   The screen, for @p handle 0.
 * @param keep   true at the add.
 */
static void fake_stage_canvas(uint32_t handle, uint32_t slot, bool keep)
{
    uint32_t at = FAKE_STAGE_CANVASES;

    for ( uint32_t i = 0U; i < FAKE_STAGE_CANVASES; i++ )
    {
        uint32_t of = KODE_SCREENS_MAX;

        if ( keep && (0U == s_stage_cv[i]) && (FAKE_STAGE_CANVASES == at) )
        {
            at = i;
        }
        (void)kode_stage_node_split(s_stage_cv[i], &of, NULL, NULL);
        if ( !keep && (0U != s_stage_cv[i]) && ((handle == s_stage_cv[i]) || ((0U == handle) && (of == slot))) )
        {
            kode_canvasbuf_drop(kode_canvasbuf_find(s_stage_cv[i]));
            s_stage_cv[i] = 0U;
        }
    }
    if ( FAKE_STAGE_CANVASES > at )
    {
        s_stage_cv[at] = handle;
    }
}

/**
 * @brief The fake's event: copy a request, after a credit when gated; and
 *        take a touch for a tap on the button at place x of the screen on the
 *        glass, as the real table does for a click.
 */
static bool fake_event(QEvt const *e)
{
    bool handled = false;

    if ( (QSignal)KODE_SCREEN_REQ_SIG == e->sig )
    {
        if ( atomic_load(&s_gated) )
        {
            (void)xSemaphoreTake(s_credit, pdMS_TO_TICKS(TEST_WAIT_MS));
        }
        s_last = *(const KodeScreenReqEvt *)e;
        if ( (uint8_t)KODE_SCREEN_OP_COMPASS == s_last.op )
        {
            const uint32_t n = atomic_load(&s_sheet_n);

            if ( SHEET_LOG_MAX > n )
            {
                (void)snprintf(s_sheet[n].line, SHEET_LINE_MAX, "%.*s",
                               (int)(SHEET_LINE_MAX - 1U), s_last.text);
                s_sheet[n].pct   = s_last.num[0];
                s_sheet[n].at_ms = khal_time_ms();
            }
            atomic_store(&s_sheet_n, n + 1U);
        }
        if ( ((uint8_t)KODE_SCREEN_OP_NEW == s_last.op) || ((uint8_t)KODE_SCREEN_OP_MAKE == s_last.op) )
        {
            /* As the real table: the screen takes the holder the request carries. */
            kode_stage_screen_free(s_fake_hold[s_last.slot]);
            s_fake_hold[s_last.slot] = s_last.stage;
            kode_wstage_free(s_fake_ws[s_last.slot]);
            s_fake_ws[s_last.slot] = s_last.widgets;
        }
        if ( (uint8_t)KODE_SCREEN_OP_NEW == s_last.op )
        {
            const uint32_t left = s_slot_gen[s_last.slot];

            s_slot_gen[s_last.slot] = (uint32_t)s_last.num[0];
            atomic_store(&s_slot, (uint32_t)s_last.slot);
            atomic_store(&s_gen, (uint32_t)s_last.num[0]);
            atomic_store(&s_buttons[s_last.slot], 0U);
            (void)memset(s_wop[s_last.slot], 0, sizeof(s_wop[s_last.slot]));
            fake_glass_turn((uint32_t)s_last.slot, (uint32_t)s_last.num[0]);
            kode_canvasbuf_retire(s_last.slot, left);
            fake_stage_canvas(0U, s_last.slot, false);
            atomic_store(&s_retired, true);
        }
        else if ( (uint8_t)KODE_SCREEN_OP_MAKE == s_last.op )
        {
            s_slot_gen[s_last.slot] = (uint32_t)s_last.num[0];
            atomic_store(&s_slot, (uint32_t)s_last.slot);
            atomic_store(&s_gen, (uint32_t)s_last.num[0]);
            atomic_store(&s_buttons[s_last.slot], 0U);
            (void)memset(s_wop[s_last.slot], 0, sizeof(s_wop[s_last.slot]));
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_STAGE_ADD == s_last.op) || ((uint8_t)KODE_SCREEN_OP_STAGE_BG == s_last.op)
                  || ((uint8_t)KODE_SCREEN_OP_STAGE_IMAGE == s_last.op) )
        {
            /* What the real table does with a texture's pixels: they are the screen's. */
            if ( NULL != s_last.pixels )
            {
                s_stage_px0 = *(const uint16_t *)(const void *)s_last.pixels;
            }
            if ( ((uint8_t)KODE_SCREEN_OP_STAGE_BG == s_last.op) && (NULL != s_fake_hold[s_last.slot]) )
            {
                /* A background into the screen's holder, as the real table puts it. */
                kode_stage_screen_t *const h   = s_fake_hold[s_last.slot];
                uint32_t                   tex = KSTAGE_TEX_NONE;

                if ( KODE_OK == kode_stage_screen_tex(h->e, s_last.text, s_last.pixels, (uint32_t)s_last.num[3], &tex) )
                {
                    (void)kode_stage_screen_bg_tex(h, tex);
                }
            }
            else
            {
                khal_free(s_last.pixels);
            }
            if ( ((uint8_t)KODE_SCREEN_OP_STAGE_ADD == s_last.op)
                 && ((uint32_t)KSTAGE_NODE_CANVAS == ((uint32_t)s_last.num[0] & KODE_STAGE_ADD_KIND_MASK)) )
            {
                fake_stage_canvas(kode_stage_node_make(s_last.slot, (uint32_t)s_last.num[1], s_last.widget),
                                  s_last.slot, true);
            }
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_STAGE_SET == s_last.op)
                  && (KODE_NODE_PROP_REMOVE == (uint32_t)s_last.num[0]) )
        {
            fake_stage_canvas((uint32_t)s_last.num[3], s_last.slot, false);
        }
        else if ( (uint8_t)KODE_SCREEN_OP_SHOW == s_last.op )
        {
            fake_glass_turn((uint32_t)s_last.slot, s_slot_gen[s_last.slot]);
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_SWITCH == s_last.op) && (KODE_WIDGETS_MAX > s_last.widget) )
        {
            s_wop[s_last.slot][s_last.widget]  = s_last.op;
            s_wval[s_last.slot][s_last.widget] = s_last.num[0];
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_LIST == s_last.op) && (KODE_WIDGETS_MAX > s_last.widget) )
        {
            s_wop[s_last.slot][s_last.widget]  = s_last.op;
            s_wval[s_last.slot][s_last.widget] = -1;
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_SLIDER == s_last.op) && (KODE_WIDGETS_MAX > s_last.widget) )
        {
            s_wop[s_last.slot][s_last.widget]  = s_last.op;
            s_wval[s_last.slot][s_last.widget] = s_last.num[2];
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_VALUE_SET == s_last.op) && (KODE_WIDGETS_MAX > s_last.widget) )
        {
            fake_value_set(s_last.slot, s_slot_gen[s_last.slot], s_last.widget, s_last.num[0]);
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_STAGE_SET == s_last.op)
                  && ((KODE_NODE_PROP_POSITION == (uint32_t)s_last.num[0])
                      || (KODE_NODE_PROP_VISIBLE == (uint32_t)s_last.num[0])) )
        {
            uint32_t slot  = 0U;
            uint32_t gen   = 0U;
            uint32_t place = 0U;
            float    seen  = 0.0f;
            float    none  = 0.0f;

            if ( kode_stage_node_split((kode_node_t)s_last.num[3], &slot, &gen, &place) )
            {
                (void)kode_motion_at(slot, place, &s_set_body[0], &s_set_body[1]);
                (void)kode_motion_get(slot, place, KODE_NODE_PROP_VISIBLE, &seen, &none);
                s_set_shown = (0.0f != seen);
            }
        }
        else if ( (uint8_t)KODE_SCREEN_OP_BUTTON == s_last.op )
        {
            (void)atomic_fetch_or(&s_buttons[s_last.slot], (uint32_t)1U << s_last.widget);
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_NODE == s_last.op) && (KODE_NODE_PROP_REMOVE == (uint32_t)s_last.num[0]) )
        {
            (void)atomic_fetch_and(&s_buttons[s_last.slot], ~((uint32_t)1U << s_last.widget));
        }
        else if ( (uint8_t)KODE_SCREEN_OP_REMOVE == s_last.op )
        {
            kode_stage_screen_free(s_fake_hold[s_last.slot]);
            s_fake_hold[s_last.slot] = NULL;
            kode_wstage_free(s_fake_ws[s_last.slot]);
            s_fake_ws[s_last.slot] = NULL;
            atomic_store(&s_buttons[s_last.slot], 0U);
            kode_canvasbuf_retire(s_last.slot, s_slot_gen[s_last.slot]);
            fake_stage_canvas(0U, s_last.slot, false);
            s_slot_gen[s_last.slot] = 0U;
            atomic_store(&s_retired, true);
        }
        else if ( (uint8_t)KODE_SCREEN_OP_DRAW_TEXT == s_last.op )
        {
            if ( !atomic_load(&s_drop_text) )
            {
                text_paint(&s_last);
            }
        }
        else if ( ((uint8_t)KODE_SCREEN_OP_CANVAS == s_last.op)
                 || ((uint8_t)KODE_SCREEN_OP_IMAGE == s_last.op) )
        {
            s_canvas = kode_canvasbuf_get(s_last.slot, (uint32_t)s_last.num[0], s_last.widget);
        }
        else if ( (uint8_t)KODE_SCREEN_OP_FRAME == s_last.op )
        {
            /* The block is the screen's from here, as the real table takes it. */
            s_frame.count = 0U;
            if ( NULL != s_last.frame )
            {
                s_frame = *s_last.frame;
                khal_free(s_last.frame);
            }
            fake_frame_values(&s_frame);
        }
        else
        {
            /* nothing more for the fake to do */
        }
        atomic_store(&s_ops[atomic_load(&s_req_n) % OPS_LOG_MAX], s_last.op);
        s_nums[atomic_load(&s_req_n) % OPS_LOG_MAX][0] = s_last.num[0];
        s_nums[atomic_load(&s_req_n) % OPS_LOG_MAX][1] = s_last.num[1];
        (void)atomic_fetch_add(&s_req_n, 1U);
        (void)xSemaphoreGive(s_seen);
        if ( (uint8_t)KODE_SCREEN_OP_DRAW_TEXT == s_last.op )
        {
            /* Last, as the real table does: the caller goes on from here. */
            kode_widget_text_done((uint32_t)s_last.num[3], !atomic_load(&s_drop_text));
        }
        if ( ((uint8_t)KODE_SCREEN_OP_FRAME == s_last.op)
             && (KODE_WAIT_SLOTS > ((uint32_t)s_last.num[3] & KODE_WAIT_SLOT_MASK)) )
        {
            /* As the real table with no refresh seen: a waiter is answered a
             * refresh after the last, at its frame's due time or, when that is past, now. */
            const uint32_t now = (uint32_t)khal_time_us();
            const kode_look_refresh_t r   = { 0U, KBSP_LCD_FRAME_US, false };
            const uint32_t            due = kode_look_frame_due(s_frame_due, now, s_frame_once, &r, 1U);
            uint32_t       at  = due;

            if ( 0U == kode_look_frame_ticks(due, now, 1U, false) )
            {
                at = now;
            }
            s_frame_due  = due;
            s_frame_once = true;
            kode_widget_frame_done((uint32_t)s_last.num[3], at, atomic_load(&s_refused), atomic_load(&s_refused_bytes));
        }
        handled = true;
    }
    else if ( ((QSignal)TOUCH_EVT_SIG == e->sig) && ((const TouchEvt *)e)->pressed
              && fake_is_slider((uint32_t)((const TouchEvt *)e)->x) )
    {
        /* A finger held down on a slider: the fake's drag of it to the value y. */
        fake_slide(atomic_load(&s_shown_slot), atomic_load(&s_shown_gen),
                   (uint32_t)((const TouchEvt *)e)->x, (int32_t)((const TouchEvt *)e)->y);
        handled = true;
    }
    else if ( ((QSignal)TOUCH_EVT_SIG == e->sig) && fake_is_list((uint32_t)((const TouchEvt *)e)->x) )
    {
        /* A finger lifted off a list: the row in y, how far it travelled in t_ms. */
        fake_list_lift(atomic_load(&s_shown_slot), atomic_load(&s_shown_gen),
                       (uint32_t)((const TouchEvt *)e)->x, (int32_t)((const TouchEvt *)e)->y,
                       (int32_t)((const TouchEvt *)e)->t_ms);
        handled = true;
    }
    else if ( (QSignal)TOUCH_EVT_SIG == e->sig )
    {
        fake_click(atomic_load(&s_shown_slot), atomic_load(&s_shown_gen),
                   (uint32_t)((const TouchEvt *)e)->x);
        handled = true;
    }
    else if ( (QSignal)DISPLAY_PARK_SIG == e->sig )
    {
        atomic_store(&s_park_seq, ((const DisplayParkEvt *)(const void *)e)->seq);
        (void)atomic_fetch_add(&s_park_n, 1U);
        (void)xSemaphoreGive(s_seen);
        handled = true;
    }
    else if ( (QSignal)POWER_CRITICAL_SIG == e->sig )
    {
        atomic_store(&s_crit, ((const PowerCriticalEvt *)(const void *)e)->critical);
        (void)atomic_fetch_add(&s_crit_n, 1U);
        (void)xSemaphoreGive(s_seen);
        handled = true;
    }
    else
    {
        /* not the screen's */
    }
    return handled;
}

/** The table kode_screen.c gives on the board; this file's fake here. */
const kode_screen_ops_t kode_screen_ops = { &fake_prepare, &fake_attach, &fake_event };

/** @brief Hand the gated fake a few requests' worth, and do it again at the next sleep. */
static void credit_hook(void)
{
    for ( uint32_t i = 0U; CREDITS_PER_SLEEP > i; i++ )
    {
        (void)xSemaphoreGive(s_credit);
    }
    fake_time_delay_hook(&credit_hook);
}

/** @brief Wait until the fake has handled @p n more requests. */
static bool seen_wait(uint32_t n)
{
    bool ok = true;

    for ( uint32_t i = 0U; (i < n) && ok; i++ )
    {
        ok = (xSemaphoreTake(s_seen, pdMS_TO_TICKS(TEST_WAIT_MS)) == pdTRUE);
    }
    return ok;
}

/** @brief Open the gate, let a held request go and wait for @p n requests in all. */
static bool gate_open(uint32_t n)
{
    atomic_store(&s_gated, false);
    (void)xSemaphoreGive(s_credit);
    return seen_wait(n);
}

/** @brief Make kode_init() a no-op, as it is once the system is up. */
static void system_is_up(void)
{
    atomic_store(&kode_sys_init_once.state, KHAL_ONCE_DONE);
}

/** @brief Real locks, a fresh fake, and the layer up as far as a case needs. */
static void screen_case(void)
{
    qf_support_init();
    system_is_up();
    fake_sync_real(true);
    if ( NULL == s_seen )
    {
        s_seen   = xSemaphoreCreateCounting(SEEN_MAX, 0U);
        s_credit = xSemaphoreCreateCounting(SEEN_MAX, 0U);
    }
    atomic_store(&s_gated, false);
    atomic_store(&s_drop_text, false);
    atomic_store(&s_sheet_n, 0U);
    /* Every case is an app that has not waited for a frame yet. */
    kode_widget_frame_forget();
    s_frame_once = false;
    while ( xSemaphoreTake(s_seen, 0U) == pdTRUE )
    {
    }
    while ( xSemaphoreTake(s_credit, 0U) == pdTRUE )
    {
    }
}

/* ---- Two tasks at once -------------------------------------------------------- */

static SemaphoreHandle_t s_done[2];        /**< Given by each task on return. */
static volatile kode_widget_t s_got[2];       /**< What each task's call returned. */

/** @brief One of two tasks adding a widget. */
static void add_task(void *arg)
{
    const uint32_t i = (uint32_t)(uintptr_t)arg;

    s_got[i] = kode_screen_add_text("hello");
    (void)xSemaphoreGive(s_done[i]);
}

/* First in the file on purpose, and no other file draws: the attach it counts
 * is the binary's only one, so it starts from none. */
TEST_CASE("two tasks drawing at once attach the screen once", "[kode_screen]")
{
    screen_case();
    TEST_ASSERT_EQUAL_UINT32(0U, atomic_load(&s_attach_n));

    /* No memory for the engine at prepare: the first call fails whole in the
     * words of the screen's stage, with the engine's bytes; nothing attaches,
     * and the next call tries again. */
    char engine_words[ERR_WORDS_MAX];

    (void)snprintf(engine_words, sizeof(engine_words), "no memory for the screen's stage (%u bytes)",
                   (unsigned)kode_stages_bytes());
    atomic_store(&s_prepare_ok, false);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_text("hello"));
    TEST_ASSERT_EQUAL_STRING(engine_words, kode_error());
    TEST_ASSERT_FALSE(kode_screen_new("Title"));
    TEST_ASSERT_EQUAL_STRING(engine_words, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(10U, 10U));
    TEST_ASSERT_EQUAL_STRING(engine_words, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, atomic_load(&s_attach_n));
    atomic_store(&s_prepare_ok, true);

    kode_status_t started = KODE_OK;

    for ( uint32_t i = 0U; (2U > i) && (KODE_OK == started); ++i )
    {
        s_done[i] = xSemaphoreCreateBinary();
        s_got[i]  = 0U;
        started = khal_task_start(&add_task, "t_draw", TEST_STACK_BYTES,
                                  TEST_PRIO, (void *)(uintptr_t)i);
    }
    TEST_ASSERT_EQUAL(KODE_OK, started);
    for ( uint32_t i = 0U; 2U > i; ++i )
    {
        TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_done[i], pdMS_TO_TICKS(TEST_WAIT_MS)));
    }
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_attach_n));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, s_got[0]);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, s_got[1]);
    TEST_ASSERT_NOT_EQUAL_UINT32(s_got[0], s_got[1]);
}

/* ---- What is posted ------------------------------------------------------------ */

TEST_CASE("a screen, a text and a change each post a copy", "[kode_screen]")
{
    screen_case();

    char text[KODE_WIDGET_TEXT_MAX];

    (void)snprintf(text, sizeof(text), "%s", "Hello");
    TEST_ASSERT_TRUE(kode_screen_new(text));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_NEW, s_last.op);
    TEST_ASSERT_EQUAL_STRING("Hello", s_last.text);
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    /* The fake holds the request until the caller's text has changed: what it
     * reads is the copy made before the call returned. */
    atomic_store(&s_gated, true);
    (void)snprintf(text, sizeof(text), "%s", "first line");
    const kode_widget_t p = kode_screen_add_text(text);
    (void)snprintf(text, sizeof(text), "%s", "changed");
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, p);
    TEST_ASSERT_TRUE(gate_open(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_TEXT, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("first line", s_last.text);

    const kode_widget_t q = kode_screen_add_text("second line");
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);

    TEST_ASSERT_TRUE(kode_widget_set_text(p, "count %" PRIu32, (uint32_t)7U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SET, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("count 7", s_last.text);

    TEST_ASSERT_TRUE(kode_widget_set_text(q, "%s", "two"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("two", s_last.text);
}

TEST_CASE("a screen with no title posts an empty one", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new(NULL));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_NEW, s_last.op);
    TEST_ASSERT_EQUAL_STRING("", s_last.text);
}

/* ---- What is refused ------------------------------------------------------------ */

TEST_CASE("text over the limit is refused, naming the limit", "[kode_screen]")
{
    screen_case();

    char long_text[LONG_TEXT_BYTES];

    (void)memset(long_text, 'a', sizeof(long_text) - 1U);
    long_text[sizeof(long_text) - 1U] = '\0';
    TEST_ASSERT_TRUE(kode_screen_new("Limits"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_text(long_text));
    TEST_ASSERT_EQUAL_STRING("text is too long (127 bytes at most)", kode_error());
    TEST_ASSERT_FALSE(kode_screen_new(long_text));
    TEST_ASSERT_EQUAL_STRING("title is too long (127 bytes at most)", kode_error());

    const kode_widget_t p = kode_screen_add_text("short");
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_widget_set_text(p, "%s", long_text));
    TEST_ASSERT_EQUAL_STRING("text is too long (127 bytes at most)", kode_error());

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_text(NULL));
    TEST_ASSERT_EQUAL_STRING("text is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text(p, NULL));
    TEST_ASSERT_EQUAL_STRING("format is NULL", kode_error());

    /* Only "short" went out. */
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
}

TEST_CASE("a widget of an older screen is no such widget", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Old"));
    const kode_widget_t old = kode_screen_add_text("old");
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, old);
    TEST_ASSERT_TRUE(kode_screen_new("New"));
    const kode_widget_t now = kode_screen_add_text("new");
    TEST_ASSERT_TRUE(seen_wait(4U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_widget_set_text(old, "x"));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text(0U, "x"));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text(now + 1U, "x"));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    TEST_ASSERT_TRUE(kode_widget_set_text(now, "y"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("y", s_last.text);
}

TEST_CASE("a text shows the reason the call before it left", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Why"));
    const kode_widget_t p = kode_screen_add_text("line");
    TEST_ASSERT_TRUE(seen_wait(2U));

    TEST_ASSERT_FALSE(kode_widget_set_text(0U, "x"));
    TEST_ASSERT_TRUE(kode_widget_set_text(p, "failed: %s", kode_error()));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("failed: no such widget", s_last.text);
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_FALSE(kode_widget_set_text(0U, "x"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text(kode_error()));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("no such widget", s_last.text);
}

TEST_CASE("a screen holds KODE_WIDGETS_MAX widgets and refuses the next", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Full"));
    for ( uint32_t i = 0U; KODE_WIDGETS_MAX > i; i++ )
    {
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("widget"));
    }
    TEST_ASSERT_TRUE(seen_wait(KODE_WIDGETS_MAX + 1U));
    TEST_ASSERT_EQUAL_UINT32(KODE_WIDGETS_MAX - 1U, s_last.widget);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_text("one more"));
    TEST_ASSERT_EQUAL_STRING("a screen holds at most 32 widgets", kode_error());
}

/* ---- A full queue ------------------------------------------------------------------ */

TEST_CASE("a full queue makes the call wait its turn, then it goes", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Queue"));
    const kode_widget_t p = kode_screen_add_text("0");
    TEST_ASSERT_TRUE(seen_wait(2U));

    /* Held: the queue fills to its margin, then a call sleeps; its sleep lets
     * the fake take a few, and the call goes on the next try. */
    atomic_store(&s_gated, true);
    fake_time_reset();
    fake_time_delay_hook(&credit_hook);
    for ( uint32_t i = 0U; FILL_CALLS > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_widget_set_text(p, "%" PRIu32, i));
    }
    fake_time_delay_hook(NULL);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, khal_time_ms());   /* somebody slept */
    TEST_ASSERT_TRUE(gate_open(FILL_CALLS));
    TEST_ASSERT_EQUAL_STRING("63", s_last.text);
}

TEST_CASE("a queue that stays full fails the call: the screen is busy", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Busy"));
    const kode_widget_t p = kode_screen_add_text("0");
    TEST_ASSERT_TRUE(seen_wait(2U));

    atomic_store(&s_gated, true);
    fake_time_reset();
    uint32_t taken = 0U;
    bool     ok    = true;

    while ( ok && (FILL_CALLS > taken) )
    {
        ok = kode_widget_set_text(p, "%" PRIu32, taken);
        if ( ok )
        {
            taken++;
        }
    }
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    TEST_ASSERT_TRUE(khal_time_ms() >= KODE_SCREEN_BUSY_MS);
    TEST_ASSERT_TRUE(gate_open(taken));
}

TEST_CASE("a queue full of screen requests still takes what is published", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Publish"));
    const kode_widget_t p = kode_screen_add_text("0");
    TEST_ASSERT_TRUE(seen_wait(2U));

    /* Held, until a request is refused: the queue is as full as requests take it. */
    atomic_store(&s_gated, true);
    fake_time_reset();
    uint32_t taken = 0U;

    while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
    {
        taken++;
    }
    TEST_ASSERT_EQUAL_UINT32(KODE_SCREEN_POST_MARGIN,
                             (uint32_t)uxQueueSpacesAvailable(AO_KodeStandard->eQueue));

    /* What a publish does to a subscriber: a post with no margin, which
     * asserts on a full queue. Posted, not published, so no other subscriber
     * in this binary hears it; one static touch, so no pool is involved. */
    static const TouchEvt touch = { QEVT_INITIALIZER(TOUCH_EVT_SIG), 0, 0, false, 0U, false, false };

    for ( uint32_t i = 0U; KODE_SCREEN_POST_MARGIN > i; i++ )
    {
        QACTIVE_POST(AO_KodeStandard, &touch.super, NULL);
    }
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueSpacesAvailable(AO_KodeStandard->eQueue));

    TEST_ASSERT_TRUE(gate_open(taken));
    /* Behind the touches: once it is seen, they are gone too. */
    TEST_ASSERT_TRUE(kode_widget_set_text(p, "%s", "after"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("after", s_last.text);
}

TEST_CASE("two thousand changes in a loop never assert", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Loop"));
    const kode_widget_t p = kode_screen_add_text("0");
    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    atomic_store(&s_gated, true);
    fake_time_reset();
    fake_time_delay_hook(&credit_hook);
    bool every = true;

    for ( uint32_t i = 0U; LOOP_CALLS > i; i++ )
    {
        every = kode_widget_set_text(p, "value %" PRIu32, i) && every;
    }
    fake_time_delay_hook(NULL);
    TEST_ASSERT_TRUE(every);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, khal_time_ms());   /* the queue filled */
    TEST_ASSERT_TRUE(gate_open(LOOP_CALLS));
    TEST_ASSERT_EQUAL_UINT32(before + LOOP_CALLS, atomic_load(&s_req_n));
    TEST_ASSERT_EQUAL_STRING("value 1999", s_last.text);
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_attach_n));
}

/* ---- A value and a button --------------------------------------------------------- */

/** @brief Deliver a click on the button at @p place through the table's event(). */
static void click(uint32_t place)
{
    TouchEvt t = { QEVT_INITIALIZER(TOUCH_EVT_SIG), 0, 0, false, 0U, false, false };

    t.x = (int16_t)place;
    TEST_ASSERT_TRUE(kode_screen_ops.event(&t.super));
}

/** @brief A finger dragging the slider at @p place to @p value, as the fake takes it. */
static void drag(uint32_t place, int16_t value)
{
    TouchEvt t = { QEVT_INITIALIZER(TOUCH_EVT_SIG), 0, 0, true, 0U, false, false };

    t.x = (int16_t)place;
    t.y = value;
    TEST_ASSERT_TRUE(kode_screen_ops.event(&t.super));
}

/** @brief A finger lifting off row @p row of the list at @p place after travelling @p travel px. */
static void list_lift(uint32_t place, int16_t row, uint32_t travel)
{
    TouchEvt t = { QEVT_INITIALIZER(TOUCH_EVT_SIG), 0, 0, false, 0U, false, false };

    t.x    = (int16_t)place;
    t.y    = row;
    t.t_ms = travel;
    TEST_ASSERT_TRUE(kode_screen_ops.event(&t.super));
}

TEST_CASE("a value posts its number and its unit, and a change sets the number", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Climate"));
    TEST_ASSERT_TRUE(seen_wait(1U));

    const kode_widget_t p = kode_screen_add_value("23.5", "C");
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, p);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_VALUE, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("23.5", s_last.text);
    TEST_ASSERT_EQUAL_STRING("C", &s_last.text[strlen(s_last.text) + 1U]);

    TEST_ASSERT_TRUE(kode_widget_set_text(p, "%.1f", 24.0));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SET, s_last.op);
    TEST_ASSERT_EQUAL_STRING("24.0", s_last.text);

    /* No unit is an empty one. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_value("7", NULL));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("", &s_last.text[strlen(s_last.text) + 1U]);
}

TEST_CASE("a value refuses what it cannot show", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Limits"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_value(NULL, "C"));
    TEST_ASSERT_EQUAL_STRING("number is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_value("12345678901", "C"));
    TEST_ASSERT_EQUAL_STRING("number is too long (9 bytes at most)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_value("1", "12345678901234567"));
    TEST_ASSERT_EQUAL_STRING("unit is too long (15 bytes at most)", kode_error());

    const kode_widget_t p = kode_screen_add_value("123456789", "123456789012345");
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, p);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_widget_set_text(p, "%s", "1234567890"));
    TEST_ASSERT_EQUAL_STRING("number is too long (9 bytes at most)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
}

TEST_CASE("a button posts its label, and its label cannot change", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Controls"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("hello"));
    const kode_widget_t b = kode_screen_add_button("Start");
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, b);
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_BUTTON, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("Start", s_last.text);

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_widget_set_text(b, "%s", "Stop"));
    TEST_ASSERT_EQUAL_STRING("a button's label cannot change", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_button(NULL));
    TEST_ASSERT_EQUAL_STRING("label is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_button("a label of thirty-two bytes, or so"));
    TEST_ASSERT_EQUAL_STRING("label is too long (31 bytes at most)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
}

TEST_CASE("a button, a text and a value take a colour, a canvas and an old widget do not", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Paint"));
    const kode_widget_t t = kode_screen_add_text("hello");
    const kode_widget_t v = kode_screen_add_value("21", "C");
    const kode_widget_t b = kode_screen_add_button("Colour");
    const kode_canvas_t c = kode_screen_add_canvas(10U, 8U);
    TEST_ASSERT_TRUE(seen_wait(5U));

    TEST_ASSERT_TRUE(kode_widget_set_color(b, kode_rgb(0x12U, 0x34U, 0x56U)));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_COLOR, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(2U, s_last.widget);
    TEST_ASSERT_EQUAL_HEX32(0x123456U, (uint32_t)s_last.num[0]);

    /* The top byte is not the colour's. */
    TEST_ASSERT_TRUE(kode_widget_set_color(t, (kode_color_t)0xAB00FF00U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_HEX32(0x00FF00U, (uint32_t)s_last.num[0]);

    TEST_ASSERT_TRUE(kode_widget_set_color(v, KODE_BLUE));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_widget_set_color(c, KODE_BLUE));
    TEST_ASSERT_EQUAL_STRING("a canvas has no colour of its own", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_color(0U, KODE_BLUE));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    TEST_ASSERT_TRUE(kode_screen_new("Next"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_widget_set_color(b, KODE_BLUE));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
}

TEST_CASE("a tap on a button is pressed once", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Taps"));
    const kode_widget_t text  = kode_screen_add_text("hello");
    const kode_widget_t start = kode_screen_add_button("Start");
    const kode_widget_t stop  = kode_screen_add_button("Stop");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, text);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, start);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, stop);
    TEST_ASSERT_TRUE(seen_wait(4U));

    /* Nothing tapped yet. */
    TEST_ASSERT_FALSE(kode_widget_was_pressed(start));
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    /* The first ask counts since the button was added. */
    click(1U);
    TEST_ASSERT_TRUE(kode_widget_was_pressed(start));
    TEST_ASSERT_FALSE(kode_widget_was_pressed(start));
    TEST_ASSERT_FALSE(kode_widget_was_pressed(stop));

    /* Its own button only; taps between two asks are one answer. */
    click(2U);
    click(2U);
    TEST_ASSERT_FALSE(kode_widget_was_pressed(start));
    TEST_ASSERT_TRUE(kode_widget_was_pressed(stop));
    TEST_ASSERT_FALSE(kode_widget_was_pressed(stop));

    /* A place with no button, a text widget among them, counts nothing. */
    click(0U);
    click(9U);
    TEST_ASSERT_FALSE(kode_widget_was_pressed(start));
    TEST_ASSERT_FALSE(kode_widget_was_pressed(stop));

    /* A text is no button. */
    TEST_ASSERT_FALSE(kode_widget_was_pressed(text));
    TEST_ASSERT_EQUAL_STRING("this widget is not a button", kode_error());
}

TEST_CASE("a button that is not on the screen is an error, and a new screen forgets the taps", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("One"));
    const kode_widget_t old = kode_screen_add_button("Go");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, old);
    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t old_slot = atomic_load(&s_slot);
    const uint32_t old_gen  = atomic_load(&s_gen);

    TEST_ASSERT_FALSE(kode_widget_was_pressed(0U));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());

    click(0U);
    TEST_ASSERT_TRUE(kode_screen_new("Two"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_widget_was_pressed(old));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());

    /* The new screen's button in the same place starts unpressed, and a tap
     * that was meant for the old screen does not reach it. */
    const kode_widget_t go = kode_screen_add_button("Go");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, go);
    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_widget_tapped(old_slot, old_gen, 0U);
    TEST_ASSERT_FALSE(kode_widget_was_pressed(go));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_FALSE(kode_widget_was_pressed(old));
    click(0U);
    TEST_ASSERT_TRUE(kode_widget_was_pressed(go));
}

TEST_CASE("two buttons with one label are refused, in any case", "[kode_screen]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Twins"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_button("Go"));
    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_button("GO"));
    TEST_ASSERT_EQUAL_STRING("a button called 'GO' is already on the screen", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_button("Go"));
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_button("Gone"));

    /* A new screen starts the labels over. */
    TEST_ASSERT_TRUE(kode_screen_new("Again"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_button("go"));
}

TEST_CASE("values and buttons count toward the screen's widgets", "[kode_screen]")
{
    screen_case();

    kode_widget_t buttons[KODE_WIDGETS_MAX];

    TEST_ASSERT_TRUE(kode_screen_new("Full"));
    for ( uint32_t i = 0U; KODE_WIDGETS_MAX > i; i++ )
    {
        char label[KODE_BUTTON_LABEL_MAX];

        (void)snprintf(label, sizeof(label), "b%" PRIu32, i);
        buttons[i] = kode_screen_add_button(label);
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, buttons[i]);
    }
    TEST_ASSERT_TRUE(seen_wait(KODE_WIDGETS_MAX + 1U));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_value("1", "x"));
    TEST_ASSERT_EQUAL_STRING("a screen holds at most 32 widgets", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_button("one more"));
    TEST_ASSERT_EQUAL_STRING("a screen holds at most 32 widgets", kode_error());

    click(KODE_WIDGETS_MAX - 1U);
    TEST_ASSERT_TRUE(kode_widget_was_pressed(buttons[KODE_WIDGETS_MAX - 1U]));
    TEST_ASSERT_FALSE(kode_widget_was_pressed(buttons[0]));
}

/* ---- A canvas ----------------------------------------------------------------------- */

/** @brief Width of the race case's canvas. */
#define RACE_WIDTH 346U

/** @brief And its height. */
#define RACE_HEIGHT 264U

/** @brief Draws the race case's task makes at most. */
#define RACE_DRAWS_MAX 20000U

/** @brief Refusals in a row that tell that task the canvas is gone. */
#define RACE_FAILS 50U

static SemaphoreHandle_t s_drawer_ready;   /**< Given by the drawing task after its first draw.   */
static SemaphoreHandle_t s_drawer_done;    /**< Given by the drawing task when it leaves.          */
static kode_canvas_t     s_race_canvas;    /**< The canvas it draws on.                            */
static _Atomic uint32_t  s_race_drawn;     /**< Draws that went.                                   */
static _Atomic uint32_t  s_race_failed;    /**< Draws refused.                                     */
static _Atomic uint32_t  s_race_late;      /**< Draws that began after the screen retired and went. */

/** @brief The pixel (x, y) of the canvas the fake last heard of. */
static uint16_t canvas_px(uint32_t x, uint32_t y)
{
    const kode_raster_t v = kode_canvasbuf_view(s_canvas);

    return v.px[(y * v.w) + x];
}

/** @brief Whether every pixel of the canvas the fake last heard of is @p want. */
static bool canvas_uniform(uint16_t want)
{
    const kode_raster_t v = kode_canvasbuf_view(s_canvas);
    bool                same = true;

    for ( uint32_t i = 0U; (v.w * v.h) > i; i++ )
    {
        same = same && (v.px[i] == want);
    }
    return same;
}

/** @brief A screen with one canvas of w by h, heard by the fake. */
static kode_canvas_t canvas_screen(uint32_t w, uint32_t h)
{
    TEST_ASSERT_TRUE(kode_screen_new("Draw"));
    const kode_canvas_t c = kode_screen_add_canvas(w, h);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, c);
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_NOT_NULL(s_canvas);
    return c;
}

TEST_CASE("retiring one canvas frees its pixels and leaves its sibling drawing", "[kode_canvas_t]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Draw"));
    const kode_canvas_t a = kode_screen_add_canvas(10U, 8U);
    const kode_canvas_t b = kode_screen_add_canvas(10U, 8U);
    uint32_t            slot  = 0U;
    uint32_t            gen   = 0U;
    uint32_t            place = 0U;

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, a);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, b);
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_draw_pixel(a, 1, 1, KODE_RED));
    TEST_ASSERT_TRUE(kode_draw_pixel(b, 1, 1, KODE_RED));

    TEST_ASSERT_TRUE(kode_node_split(a, &slot, &gen, &place));
    kode_canvasbuf_retire_one(slot, gen, place - 1U);

    TEST_ASSERT_FALSE(kode_draw_pixel(a, 2, 2, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_TRUE(kode_draw_pixel(b, 2, 2, KODE_RED));
}

TEST_CASE("a canvas posts its place and starts black", "[kode_canvas_t]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Draw"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("above"));
    const kode_canvas_t c = kode_screen_add_canvas(10U, 8U);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_CANVAS, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
    TEST_ASSERT_EQUAL_UINT32(atomic_load(&s_gen), (uint32_t)s_last.num[0]);
    TEST_ASSERT_EQUAL_UINT32(atomic_load(&s_slot), s_last.slot);
    TEST_ASSERT_EQUAL_UINT32(kode_node_make(atomic_load(&s_slot), atomic_load(&s_gen), 2U), c);
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    const kode_raster_t v = kode_canvasbuf_view(s_canvas);

    TEST_ASSERT_EQUAL_UINT32(10U, v.w);
    TEST_ASSERT_EQUAL_UINT32(8U, v.h);
    TEST_ASSERT_TRUE(canvas_uniform(0U));
    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(s_canvas));
}

/** @brief Whether a canvas of w by h is accepted on the current screen (and heard, if so). */
static bool canvas_accepted(uint32_t w, uint32_t h)
{
    const uint32_t before = atomic_load(&s_req_n);
    const bool     ok     = (kode_screen_add_canvas(w, h) != 0U);

    if ( ok )
    {
        TEST_ASSERT_TRUE(seen_wait(1U));
        TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
    }
    else
    {
        TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    }
    return ok;
}

TEST_CASE("a canvas is any size up to the glass, with a title or without", "[kode_canvas_t]")
{
    screen_case();

    static const char words[] = "a canvas is 1 to 410 wide and 1 to 502 high";

    TEST_ASSERT_TRUE(kode_screen_new("Title"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_BODY_W, KODE_CANVAS_BODY_H_TITLE));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_BODY_W + 1U, 10U));
    TEST_ASSERT_TRUE(canvas_accepted(10U, KODE_CANVAS_BODY_H_TITLE + 1U));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX - 1U));
    TEST_ASSERT_TRUE(kode_screen_new("Title"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(canvas_accepted(0U, 5U));
    TEST_ASSERT_EQUAL_STRING(words, kode_error());
    TEST_ASSERT_FALSE(canvas_accepted(5U, 0U));
    TEST_ASSERT_FALSE(canvas_accepted(UINT32_MAX, 1U));
    TEST_ASSERT_FALSE(canvas_accepted(KODE_CANVAS_WIDTH_MAX + 1U, 1U));
    TEST_ASSERT_EQUAL_STRING(words, kode_error());
    TEST_ASSERT_FALSE(canvas_accepted(1U, KODE_CANVAS_HEIGHT_MAX + 1U));
    TEST_ASSERT_TRUE(canvas_accepted(1U, 1U));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    const kode_raster_t glass = kode_canvasbuf_view(s_canvas);

    TEST_ASSERT_EQUAL_UINT32(410U, glass.w);
    TEST_ASSERT_EQUAL_UINT32(502U, glass.h);
    TEST_ASSERT_TRUE(canvas_uniform(0U));

    /* No header, or an empty title: the same sizes. */
    TEST_ASSERT_TRUE(kode_screen_new(NULL));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_BODY_W, KODE_CANVAS_BODY_H_BARE + 1U));
    TEST_ASSERT_FALSE(canvas_accepted(KODE_CANVAS_WIDTH_MAX + 1U, 1U));
    TEST_ASSERT_TRUE(kode_screen_new(""));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_BODY_W, KODE_CANVAS_BODY_H_BARE));
}

TEST_CASE("a canvas under other widgets is as big as the glass allows", "[kode_canvas_t]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Score"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("Score"));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_BODY_W, KODE_CANVAS_BODY_H_TITLE));
    TEST_ASSERT_TRUE(canvas_accepted(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    TEST_ASSERT_FALSE(canvas_accepted(KODE_CANVAS_WIDTH_MAX + 1U, KODE_CANVAS_HEIGHT_MAX));
}

TEST_CASE("every draw call reaches the canvas's pixels", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(12U, 9U);
    const uint16_t    red  = kode_raster_rgb565(KODE_RED);
    const uint16_t    blue = kode_raster_rgb565(KODE_BLUE);

    TEST_ASSERT_TRUE(kode_canvas_fill(c, KODE_BLUE));
    TEST_ASSERT_TRUE(canvas_uniform(blue));
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_TRUE(kode_draw_pixel(c, 3, 2, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(red, canvas_px(3U, 2U));
    TEST_ASSERT_EQUAL_HEX16(blue, canvas_px(4U, 2U));

    TEST_ASSERT_TRUE(kode_canvas_fill(c, KODE_BLACK));
    TEST_ASSERT_TRUE(kode_draw_line(c, 0, 0, 5, 5, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(red, canvas_px(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(red, canvas_px(5U, 5U));
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(5U, 4U));

    TEST_ASSERT_TRUE(kode_canvas_fill(c, KODE_BLACK));
    TEST_ASSERT_TRUE(kode_fill_rect(c, 2, 2, 3, 3, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(red, canvas_px(3U, 3U));
    TEST_ASSERT_TRUE(kode_draw_rect(c, 6, 1, 4, 4, KODE_BLUE));
    TEST_ASSERT_EQUAL_HEX16(blue, canvas_px(6U, 1U));
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(7U, 2U));

    TEST_ASSERT_TRUE(kode_canvas_fill(c, KODE_BLACK));
    TEST_ASSERT_TRUE(kode_fill_circle(c, 6, 4, 3, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(red, canvas_px(6U, 4U));
    TEST_ASSERT_EQUAL_HEX16(red, canvas_px(9U, 4U));
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(10U, 4U));
    TEST_ASSERT_TRUE(kode_draw_circle(c, 6, 4, 4, KODE_BLUE));
    TEST_ASSERT_EQUAL_HEX16(blue, canvas_px(10U, 4U));

    /* Off the canvas is clipped, not an error. */
    TEST_ASSERT_TRUE(kode_draw_pixel(c, -5, 100, KODE_RED));
    TEST_ASSERT_TRUE(kode_draw_line(c, -50, -50, 90, 90, KODE_RED));
    TEST_ASSERT_TRUE(kode_fill_rect(c, 8, 6, 100, 100, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_HEX16(red, canvas_px(11U, 8U));
}

/** @brief A 3 x 2 block in rows of 4; the fourth pixel of a row is not the block's. */
static const uint16_t BLOCK_PX[] = {
    0x1111U, 0x2222U, 0x3333U, 0xEEEEU,
    0x4444U, 0x5555U, 0x6666U, 0xEEEEU,
};

TEST_CASE("a block of pixels is copied as it is, and the screen sees it", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(12U, 9U);

    (void)kode_canvasbuf_take_dirty(s_canvas);
    TEST_ASSERT_TRUE(kode_draw_pixels(c, 2, 1, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_HEX16(0x1111U, canvas_px(2U, 1U));
    TEST_ASSERT_EQUAL_HEX16(0x2222U, canvas_px(3U, 1U));
    TEST_ASSERT_EQUAL_HEX16(0x3333U, canvas_px(4U, 1U));
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(5U, 1U));
    TEST_ASSERT_EQUAL_HEX16(0x4444U, canvas_px(2U, 2U));
    TEST_ASSERT_EQUAL_HEX16(0x6666U, canvas_px(4U, 2U));
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(2U, 3U));
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(1U, 1U));
    TEST_ASSERT_TRUE(kode_canvasbuf_take_dirty(s_canvas));

    /* Rows end to end: a stride of the width itself. */
    TEST_ASSERT_TRUE(kode_draw_pixels(c, 0, 7, 4, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_HEX16(0xEEEEU, canvas_px(3U, 7U));
    TEST_ASSERT_EQUAL_HEX16(0x4444U, canvas_px(0U, 8U));

    /* Off the canvas is clipped, not an error. */
    TEST_ASSERT_TRUE(kode_draw_pixels(c, -2, -1, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_HEX16(0x6666U, canvas_px(0U, 0U));
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(1U, 0U));
    TEST_ASSERT_TRUE(kode_draw_pixels(c, 100, 100, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
}

TEST_CASE("a block of no width or no height draws nothing", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(8U, 8U);

    TEST_ASSERT_TRUE(kode_draw_pixels(c, 1, 1, 0, 2, BLOCK_PX, 4U));
    TEST_ASSERT_TRUE(kode_draw_pixels(c, 1, 1, 3, 0, BLOCK_PX, 4U));
    TEST_ASSERT_TRUE(kode_draw_pixels(c, 1, 1, 0, 0, BLOCK_PX, 0U));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(canvas_uniform(0U));
}

TEST_CASE("a block of pixels refuses a size, a place or a buffer it cannot trust", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(8U, 8U);
    static const char   range[] = "a coordinate, size or radius is beyond 32767 either way";
    const int32_t       far = KODE_DRAW_RANGE + 1;

    (void)kode_canvasbuf_take_dirty(s_canvas);
    TEST_ASSERT_FALSE(kode_draw_pixels(c, 0, 0, 3, 2, NULL, 4U));
    TEST_ASSERT_EQUAL_STRING("rgb565 is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c, far, 0, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c, 0, -far, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c, 0, 0, far, 2, BLOCK_PX, (size_t)far));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c, 0, 0, 3, far, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c, 0, 0, -1, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING("a width or height is negative", kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c, 0, 0, 3, -1, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING("a width or height is negative", kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c, 0, 0, 3, 2, BLOCK_PX, 2U));
    TEST_ASSERT_EQUAL_STRING("stride_px is less than the width", kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(c + 1U, 0, 0, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_TRUE(canvas_uniform(0U));
    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(s_canvas));
}

TEST_CASE("a canvas of an older screen fails every draw, and says so", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t old = canvas_screen(8U, 8U);

    TEST_ASSERT_TRUE(kode_screen_new("Next"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_canvas_t now = kode_screen_add_canvas(8U, 8U);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, now);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_EQUAL_UINT32(old, now);

    static const char stale[] = "this canvas belongs to an old screen";

    TEST_ASSERT_FALSE(kode_canvas_fill(old, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(stale, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixel(old, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(stale, kode_error());
    TEST_ASSERT_FALSE(kode_draw_line(old, 0, 0, 3, 3, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(stale, kode_error());
    TEST_ASSERT_FALSE(kode_fill_rect(old, 0, 0, 3, 3, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(stale, kode_error());
    TEST_ASSERT_FALSE(kode_draw_circle(old, 3, 3, 2, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(stale, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixels(old, 0, 0, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_STRING(stale, kode_error());

    /* Nor is a handle that never was one, or a text widget's, a canvas. */
    TEST_ASSERT_FALSE(kode_draw_pixel(0U, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixel(now + 1U, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    const kode_widget_t text = kode_screen_add_text("not a canvas");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_draw_pixel(text, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text(now, "x"));
    TEST_ASSERT_EQUAL_STRING("a canvas has no text", kode_error());

    TEST_ASSERT_TRUE(kode_draw_pixel(now, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
}

TEST_CASE("a canvas's pixels are freed once, and only after the screen has let go", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(20U, 20U);

    fake_task_slot_watch(kode_canvasbuf_view(s_canvas).px);
    TEST_ASSERT_TRUE(kode_draw_pixel(c, 1, 1, KODE_RED));

    /* The screen is on its way, and the screen still holds the old one. */
    atomic_store(&s_gated, true);
    TEST_ASSERT_TRUE(kode_screen_new("Away"));
    TEST_ASSERT_FALSE(kode_draw_pixel(c, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("this canvas belongs to an old screen", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)fake_task_slot_watch_frees());

    /* The screen has dropped its objects and retires them. */
    TEST_ASSERT_TRUE(gate_open(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, (uint32_t)fake_task_slot_watch_frees());
    TEST_ASSERT_FALSE(kode_draw_pixel(c, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("this canvas belongs to an old screen", kode_error());

    /* Another screen retires nothing more of it. */
    TEST_ASSERT_TRUE(kode_screen_new("Again"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, (uint32_t)fake_task_slot_watch_frees());
}

/** @brief The task of the race case: draw until the canvas is gone. */
static void drawer_task(void *arg)
{
    (void)arg;
    bool     ready = false;
    uint32_t fails = 0U;

    for ( uint32_t n = 0U; (RACE_DRAWS_MAX > n) && (RACE_FAILS > fails); n++ )
    {
        const bool after = atomic_load(&s_retired);
        const bool ok    = kode_canvas_fill(s_race_canvas, KODE_RED);

        if ( ok )
        {
            (void)atomic_fetch_add(&s_race_drawn, 1U);
            if ( after )
            {
                (void)atomic_fetch_add(&s_race_late, 1U);
            }
            if ( !ready )
            {
                ready = true;
                (void)xSemaphoreGive(s_drawer_ready);
            }
        }
        else
        {
            (void)atomic_fetch_add(&s_race_failed, 1U);
            fails++;
        }
    }
    (void)xSemaphoreGive(s_drawer_done);
}

TEST_CASE("a new screen while another task still draws writes into no freed memory", "[kode_canvas_t]")
{
    screen_case();

    s_drawer_ready = xSemaphoreCreateBinary();
    s_drawer_done  = xSemaphoreCreateBinary();
    atomic_store(&s_race_drawn, 0U);
    atomic_store(&s_race_failed, 0U);
    atomic_store(&s_race_late, 0U);
    s_race_canvas = canvas_screen(RACE_WIDTH, RACE_HEIGHT);
    fake_task_slot_watch(kode_canvasbuf_view(s_canvas).px);
    atomic_store(&s_retired, false);     /* the screen just built retired the one before it */

    TEST_ASSERT_EQUAL(KODE_OK, khal_task_start(&drawer_task, "t_drawer", TEST_STACK_BYTES, 1U, NULL));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_drawer_ready, pdMS_TO_TICKS(TEST_WAIT_MS)));

    /* The screen retires on its own thread, whenever it hears the screen. */
    TEST_ASSERT_TRUE(kode_screen_new("Next"));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_drawer_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    TEST_ASSERT_TRUE(seen_wait(1U));

    TEST_ASSERT_TRUE(atomic_load(&s_retired));
    TEST_ASSERT_TRUE(atomic_load(&s_race_drawn) > 0U);
    TEST_ASSERT_TRUE(atomic_load(&s_race_failed) >= RACE_FAILS);
    /* A draw that began after the screen had freed the pixels never went. */
    TEST_ASSERT_EQUAL_UINT32(0U, atomic_load(&s_race_late));
    TEST_ASSERT_EQUAL_UINT32(1U, (uint32_t)fake_task_slot_watch_frees());
    TEST_ASSERT_FALSE(kode_canvas_fill(s_race_canvas, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("this canvas belongs to an old screen", kode_error());
}

TEST_CASE("drawing marks the canvas, and the screen's tick takes the mark once", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(30U, 30U);

    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(s_canvas));
    for ( int32_t i = 0; 1000 > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_draw_pixel(c, i % 30, i / 40, KODE_RED));
    }
    TEST_ASSERT_TRUE(kode_canvasbuf_take_dirty(s_canvas));     /* one invalidate for a thousand draws */
    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(s_canvas));

    TEST_ASSERT_TRUE(kode_draw_pixel(c, 1, 1, KODE_BLUE));
    TEST_ASSERT_TRUE(kode_canvasbuf_take_dirty(s_canvas));
    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(s_canvas));

    /* A draw that fails marks nothing. */
    TEST_ASSERT_FALSE(kode_draw_pixel(c, KODE_DRAW_RANGE + 1, 0, KODE_BLUE));
    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(s_canvas));
}

TEST_CASE("a draw refuses a coordinate or a size it cannot trust", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(16U, 16U);
    static const char range[] = "a coordinate, size or radius is beyond 32767 either way";
    const int32_t     far = KODE_DRAW_RANGE + 1;

    TEST_ASSERT_FALSE(kode_draw_pixel(c, far, 0, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixel(c, 0, -far, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_pixel(c, INT32_MIN, 0, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_line(c, 0, 0, far, 0, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_line(c, 0, -far, 0, 0, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_fill_rect(c, 0, 0, far, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_circle(c, 0, 0, far, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());
    TEST_ASSERT_FALSE(kode_draw_circle(c, far, 0, 3, KODE_RED));
    TEST_ASSERT_EQUAL_STRING(range, kode_error());

    TEST_ASSERT_FALSE(kode_fill_rect(c, 0, 0, -1, 4, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a width or height is negative", kode_error());
    TEST_ASSERT_FALSE(kode_draw_rect(c, 0, 0, 4, -1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a width or height is negative", kode_error());
    TEST_ASSERT_FALSE(kode_fill_circle(c, 5, 5, -1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a radius is negative", kode_error());
    TEST_ASSERT_TRUE(canvas_uniform(0U));

    /* The limits themselves are fine. */
    TEST_ASSERT_TRUE(kode_draw_pixel(c, KODE_DRAW_RANGE, -KODE_DRAW_RANGE, KODE_RED));
    TEST_ASSERT_TRUE(kode_draw_line(c, -KODE_DRAW_RANGE, -KODE_DRAW_RANGE,
                                    KODE_DRAW_RANGE, KODE_DRAW_RANGE, KODE_RED));
    TEST_ASSERT_TRUE(kode_draw_rect(c, -KODE_DRAW_RANGE, -KODE_DRAW_RANGE,
                                    KODE_DRAW_RANGE, KODE_DRAW_RANGE, KODE_RED));
    TEST_ASSERT_TRUE(kode_fill_circle(c, 0, 0, KODE_DRAW_RANGE, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(canvas_uniform(kode_raster_rgb565(KODE_RED)));    /* the disc covers it */
}

TEST_CASE("a screen holds KODE_CANVAS_MAX canvases, and they count among its widgets", "[kode_canvas_t]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Many"));
    for ( uint32_t i = 0U; KODE_CANVAS_MAX > i; i++ )
    {
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_canvas(4U, 4U));
    }
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(4U, 4U));
    TEST_ASSERT_EQUAL_STRING("a screen holds at most 4 canvases", kode_error());
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("room for a text"));
    TEST_ASSERT_TRUE(seen_wait(KODE_CANVAS_MAX + 2U));

    /* Glass canvases, which take no room in the body under thirty lines of text. */
    TEST_ASSERT_TRUE(kode_screen_new("Fresh"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_canvas(4U, 4U));
    for ( uint32_t i = 0U; (KODE_WIDGETS_MAX - 2U) > i; i++ )
    {
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("widget"));
    }
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_canvas(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));  /* the 32nd widget */
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    TEST_ASSERT_EQUAL_STRING("a screen holds at most 32 widgets", kode_error());
    TEST_ASSERT_TRUE(seen_wait(KODE_WIDGETS_MAX + 1U));
}

TEST_CASE("a canvas that cannot be posted is given back at once", "[kode_canvas_t]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Busy"));
    const kode_widget_t p = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(seen_wait(2U));
    atomic_store(&s_gated, true);
    fake_time_reset();
    uint32_t taken = 0U;

    while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
    {
        taken++;
    }
    TEST_ASSERT_TRUE(FILL_CALLS > taken);

    const uint32_t allocs = (uint32_t)fake_psram_alloc_count();
    const uint32_t frees  = (uint32_t)fake_psram_free_count();

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(50U, 50U));
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    TEST_ASSERT_TRUE((uint32_t)fake_psram_alloc_count() > allocs);          /* it had the pixels */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)fake_psram_alloc_count() - allocs,
                             (uint32_t)fake_psram_free_count() - frees);    /* and gave them all back */
    TEST_ASSERT_TRUE(gate_open(taken));

    /* The place it would have had is free for the next widget. */
    const kode_canvas_t c = kode_screen_add_canvas(5U, 5U);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, c);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
}

TEST_CASE("a canvas with no PSRAM to hold it fails whole", "[kode_canvas_t]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Memory"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(10U, 10U));
    TEST_ASSERT_EQUAL_STRING("no memory for a canvas of 10 x 10 pixels", kode_error());

    /* The pixels refused after the first block was given: that one goes back. */
    fake_psram_refuse_after(1U, 1U);
    const uint32_t allocs = (uint32_t)fake_psram_alloc_count();
    const uint32_t frees  = (uint32_t)fake_psram_free_count();

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(10U, 10U));
    TEST_ASSERT_EQUAL_STRING("no memory for a canvas of 10 x 10 pixels", kode_error());
    TEST_ASSERT_EQUAL_UINT32((uint32_t)fake_psram_alloc_count() - allocs,
                             (uint32_t)fake_psram_free_count() - frees);
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_canvas(10U, 10U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
}

/* ---- Text on a canvas -------------------------------------------------------------- */

/** @brief A colour's three bytes, as a request carries them. */
#define RGB24(c) ((int32_t)((uint32_t)(c) & 0x00FFFFFFU))

/** @brief A request's colour word: 0xRRGGBB under the alignment in the top byte. */
#define SHADE_RGB_MASK   0x00FFFFFFU
#define SHADE_ALIGN_SHIFT 24U
#define SHADE(c, a) ((int32_t)(((uint32_t)(c) & SHADE_RGB_MASK) | ((uint32_t)(a) << SHADE_ALIGN_SHIFT)))

/** @brief The slot is the low byte of a request's wait word; a screen has this many. */
#define WAIT_SLOT_MASK 0xFFU
#define WAIT_SLOTS     4U

/** @brief Draw-text-then-shape rounds the order case makes. */
#define ORDER_LOOPS 50

TEST_CASE("text on a canvas posts its own copy, place, colour and alignment", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(100U, 50U);
    char              text[] = "Hello";

    TEST_ASSERT_TRUE(kode_draw_text(c, 10, -4, text, KODE_BLUE, KODE_ALIGN_CENTER));
    text[0] = 'J';
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_DRAW_TEXT, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(c, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("Hello", s_last.text);
    TEST_ASSERT_EQUAL_INT32(10, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(-4, s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(SHADE(KODE_BLUE, KODE_ALIGN_CENTER), s_last.num[2]);
    TEST_ASSERT_TRUE(((uint32_t)s_last.num[3] & WAIT_SLOT_MASK) < WAIT_SLOTS);
    TEST_ASSERT_TRUE(0 < s_last.num[3]);                                  /* stays positive */
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_TRUE(kode_draw_text(c, 99, 49, "Right", KODE_RED | 0xAB000000U, KODE_ALIGN_RIGHT));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(SHADE(KODE_RED, KODE_ALIGN_RIGHT), s_last.num[2]);
    TEST_ASSERT_TRUE(kode_draw_text(c, 0, 0, "Left\nTwo", KODE_WHITE, KODE_ALIGN_LEFT));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(SHADE(KODE_WHITE, KODE_ALIGN_LEFT), s_last.num[2]);
    TEST_ASSERT_EQUAL_STRING("Left\nTwo", s_last.text);
    TEST_ASSERT_TRUE(kode_draw_text(c, 0, 0, "", KODE_WHITE, KODE_ALIGN_LEFT));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("", s_last.text);
}

TEST_CASE("a text the screen dropped is a failed call, not a drawn one", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(20U, 20U);

    atomic_store(&s_drop_text, true);
    TEST_ASSERT_FALSE(kode_draw_text(c, 1, 1, "lost", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("the text could not be drawn", kode_error());
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(1U, 1U));
    atomic_store(&s_drop_text, false);
    TEST_ASSERT_TRUE(kode_draw_text(c, 1, 1, "kept", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_HEX16(kode_raster_rgb565(KODE_RED), canvas_px(1U, 1U));
}

TEST_CASE("a shape drawn after the text returns lands on top of it, never under", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(20U, 20U);
    const uint16_t    red  = kode_raster_rgb565(KODE_RED);
    const uint16_t    blue = kode_raster_rgb565(KODE_BLUE);

    for ( int32_t i = 0; ORDER_LOOPS > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_canvas_fill(c, KODE_BLACK));
        TEST_ASSERT_TRUE(kode_draw_text(c, 3, 4, "t", KODE_RED, KODE_ALIGN_LEFT));
        /* The screen has drawn it by the time the call returns. */
        TEST_ASSERT_EQUAL_HEX16(red, canvas_px(3U, 4U));
        TEST_ASSERT_TRUE(kode_draw_pixel(c, 3, 4, KODE_BLUE));
        TEST_ASSERT_EQUAL_HEX16(blue, canvas_px(3U, 4U));
    }
    TEST_ASSERT_TRUE(seen_wait((uint32_t)ORDER_LOOPS));
    TEST_ASSERT_EQUAL_HEX16(blue, canvas_px(3U, 4U));
}

/** @brief Calls of draw_text each of the waiting tasks makes. */
#define WAITERS_CALLS 5U

/** @brief Tasks that draw text at once: more than the waiting slots. */
#define WAITERS 6U

static SemaphoreHandle_t s_waiter_done[WAITERS];   /**< Given by each task on return.   */
static _Atomic uint32_t  s_waiter_ok;              /**< Calls that went.                 */
static kode_canvas_t     s_waiter_canvas;          /**< The canvas they write on.        */

/** @brief One of the tasks writing text. */
static void waiter_task(void *arg)
{
    const uint32_t i = (uint32_t)(uintptr_t)arg;

    for ( uint32_t n = 0U; WAITERS_CALLS > n; n++ )
    {
        if ( kode_draw_text(s_waiter_canvas, (int32_t)i, (int32_t)n, "w", KODE_RED, KODE_ALIGN_LEFT) )
        {
            (void)atomic_fetch_add(&s_waiter_ok, 1U);
        }
    }
    (void)xSemaphoreGive(s_waiter_done[i]);
}

TEST_CASE("more tasks than slots write text at once and every call returns drawn", "[kode_canvas_t]")
{
    screen_case();

    s_waiter_canvas = canvas_screen(20U, 20U);
    atomic_store(&s_waiter_ok, 0U);
    for ( uint32_t i = 0U; WAITERS > i; i++ )
    {
        s_waiter_done[i] = xSemaphoreCreateBinary();
        TEST_ASSERT_EQUAL(KODE_OK, khal_task_start(&waiter_task, "t_text", TEST_STACK_BYTES, TEST_PRIO,
                                                   (void *)(uintptr_t)i));
    }
    for ( uint32_t i = 0U; WAITERS > i; i++ )
    {
        TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_waiter_done[i], pdMS_TO_TICKS(TEST_WAIT_MS)));
    }
    TEST_ASSERT_EQUAL_UINT32(WAITERS * WAITERS_CALLS, atomic_load(&s_waiter_ok));
    TEST_ASSERT_TRUE(seen_wait(WAITERS * WAITERS_CALLS));
    for ( uint32_t i = 0U; WAITERS > i; i++ )
    {
        for ( uint32_t n = 0U; WAITERS_CALLS > n; n++ )
        {
            TEST_ASSERT_EQUAL_HEX16(kode_raster_rgb565(KODE_RED), canvas_px(i, n));
        }
    }
}

TEST_CASE("a text the screen is too slow to draw times out as busy, and the next waits for its own", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(20U, 20U);

    atomic_store(&s_gated, true);
    /* Posted, held by the screen: the call gives up after KODE_SCREEN_BUSY_MS (a real wait here). */
    TEST_ASSERT_FALSE(kode_draw_text(c, 1, 1, "slow", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    TEST_ASSERT_EQUAL_HEX16(0U, canvas_px(1U, 1U));
    /* The screen catches up; it draws the first text and gives its wait late. */
    TEST_ASSERT_TRUE(gate_open(1U));
    TEST_ASSERT_EQUAL_HEX16(kode_raster_rgb565(KODE_RED), canvas_px(1U, 1U));

    /* That late give must not satisfy the next call before its own text is drawn. */
    atomic_store(&s_gated, true);
    TEST_ASSERT_FALSE(kode_draw_text(c, 2, 2, "slow", KODE_BLUE, KODE_ALIGN_LEFT));
    TEST_ASSERT_TRUE(gate_open(1U));
    TEST_ASSERT_TRUE(kode_draw_text(c, 3, 3, "fast", KODE_BLUE, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_HEX16(kode_raster_rgb565(KODE_BLUE), canvas_px(3U, 3U));
}

TEST_CASE("text on a canvas refuses what it cannot post and posts nothing", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(20U, 20U);
    char              longest[KODE_WIDGET_TEXT_MAX];
    char              toolong[KODE_WIDGET_TEXT_MAX + 1U];

    (void)memset(longest, 'a', sizeof(longest) - 1U);
    longest[sizeof(longest) - 1U] = '\0';
    (void)memset(toolong, 'a', sizeof(toolong) - 1U);
    toolong[sizeof(toolong) - 1U] = '\0';
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_draw_text(c, 0, 0, NULL, KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("text is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(c, 0, 0, toolong, KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("text is too long (127 bytes at most)", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(c, KODE_DRAW_RANGE + 1, 0, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("a coordinate, size or radius is beyond 32767 either way", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(c, 0, -KODE_DRAW_RANGE - 1, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("a coordinate, size or radius is beyond 32767 either way", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(c, 0, 0, "x", KODE_RED, (kode_align_t)3));
    TEST_ASSERT_EQUAL_STRING("unknown alignment", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(c, 0, 0, "x", KODE_RED, (kode_align_t)-1));
    TEST_ASSERT_EQUAL_STRING("unknown alignment", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(0U, 0, 0, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(c + 1U, 0, 0, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    const kode_widget_t txt = kode_screen_add_text("not a canvas");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_draw_text(txt, 0, 0, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));

    /* The longest text goes. */
    TEST_ASSERT_TRUE(kode_draw_text(c, 0, 0, longest, KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING(longest, s_last.text);

    /* A canvas of the old screen. */
    TEST_ASSERT_TRUE(kode_screen_new("Next"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t now = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_draw_text(c, 0, 0, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("this canvas belongs to an old screen", kode_error());
    TEST_ASSERT_EQUAL_UINT32(now, atomic_load(&s_req_n));
}

TEST_CASE("text on a canvas waits its turn when the screen is behind, then says busy", "[kode_canvas_t]")
{
    screen_case();

    const kode_canvas_t c = canvas_screen(20U, 20U);
    const kode_widget_t  p = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(seen_wait(1U));
    atomic_store(&s_gated, true);
    fake_time_reset();
    uint32_t taken = 0U;

    while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
    {
        taken++;
    }
    TEST_ASSERT_TRUE(FILL_CALLS > taken);
    TEST_ASSERT_FALSE(kode_draw_text(c, 0, 0, "late", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    TEST_ASSERT_TRUE(gate_open(taken));
    TEST_ASSERT_TRUE(kode_draw_text(c, 0, 0, "now", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("now", s_last.text);
}

/* ---- An image ----------------------------------------------------------------------- */

/**
 * @brief A decoded picture of w by h whose first pixel is (1, 2, 3, 4) and the rest 9.
 * @return The picture, its pixels from the allocator the reader uses.
 */
static kode_png_t picture(uint32_t w, uint32_t h)
{
    kode_png_t p = { w, h, NULL };

    p.rgba = (uint8_t *)khal_alloc_psram(KODE_CANVAS_ALIGN, (size_t)w * h * 4U);
    TEST_ASSERT_NOT_NULL(p.rgba);
    (void)memset(p.rgba, 9, (size_t)w * h * 4U);
    p.rgba[0] = 1U;
    p.rgba[1] = 2U;
    p.rgba[2] = 3U;
    p.rgba[3] = 4U;
    return p;
}

/** @brief Blocks held now: allocations less frees. */
static uint32_t held(void)
{
    return (uint32_t)fake_psram_alloc_count() - (uint32_t)fake_psram_free_count();
}

TEST_CASE("an image is posted at its place and keeps its pixels in LVGL's order", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Pic"));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("above"));
    kode_png_t png = picture(10U, 8U);
    const kode_widget_t im = kode_screen_image_add("flash/a.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, im);
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_IMAGE, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
    TEST_ASSERT_EQUAL_UINT32(atomic_load(&s_gen), (uint32_t)s_last.num[0]);
    TEST_ASSERT_EQUAL_UINT32(kode_node_make(atomic_load(&s_slot), atomic_load(&s_gen), 2U), im);
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    uint32_t       w = 0U;
    uint32_t       h = 0U;
    const uint8_t *px = kode_canvasbuf_image_view(s_canvas, &w, &h);

    TEST_ASSERT_NOT_NULL(px);
    TEST_ASSERT_EQUAL_UINT32(10U, w);
    TEST_ASSERT_EQUAL_UINT32(8U, h);
    /* Blue, green, red, alpha. */
    TEST_ASSERT_EQUAL_HEX8(3U, px[0]);
    TEST_ASSERT_EQUAL_HEX8(2U, px[1]);
    TEST_ASSERT_EQUAL_HEX8(1U, px[2]);
    TEST_ASSERT_EQUAL_HEX8(4U, px[3]);
    TEST_ASSERT_EQUAL_HEX8(9U, px[4]);
}

TEST_CASE("an image cannot be drawn on, written on or given text", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Pic"));
    kode_png_t png = picture(10U, 8U);
    const kode_widget_t im = kode_screen_image_add("flash/a.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, im);
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_FALSE(kode_draw_pixel(im, 1, 1, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_FALSE(kode_canvas_fill(im, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(im, 1, 1, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text(im, "x"));
    TEST_ASSERT_EQUAL_STRING("an image has no text", kode_error());
    uint32_t w = 0U;
    uint32_t h = 0U;

    TEST_ASSERT_EQUAL_HEX8(3U, kode_canvasbuf_image_view(s_canvas, &w, &h)[0]);
}

/** @brief Add a picture of w by h as an image and say whether the screen took it (and heard it). */
static bool image_accepted(uint32_t w, uint32_t h)
{
    kode_png_t     png    = picture(w, h);
    const uint32_t before = atomic_load(&s_req_n);
    const uint32_t kept   = held();
    const bool     ok     = (kode_screen_image_add("flash/a.png", &png) != 0U);

    TEST_ASSERT_NULL(png.rgba);
    if ( ok )
    {
        TEST_ASSERT_TRUE(seen_wait(1U));
        TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
        TEST_ASSERT_TRUE(held() > kept);                  /* the screen holds the pixels now */
    }
    else
    {
        TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
        TEST_ASSERT_EQUAL_UINT32(kept - 1U, held());      /* the pixels went back */
    }
    return ok;
}

/** @brief The words for a picture of w by h that is bigger than the glass. */
static void expect_unfit(uint32_t w, uint32_t h)
{
    char want[160];

    (void)snprintf(want, sizeof(want),
                   "flash/a.png is %" PRIu32 " x %" PRIu32 ": an image is 1 to 410 wide and 1 to 502 high", w, h);
    TEST_ASSERT_EQUAL_STRING(want, kode_error());
}

TEST_CASE("an image is any size up to the glass, with a title or without", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Title"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(image_accepted(KODE_CANVAS_BODY_W, KODE_CANVAS_BODY_H_TITLE));
    TEST_ASSERT_TRUE(image_accepted(KODE_CANVAS_BODY_W + 1U, 10U));
    TEST_ASSERT_TRUE(image_accepted(10U, KODE_CANVAS_BODY_H_TITLE + 1U));
    TEST_ASSERT_TRUE(image_accepted(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX - 1U));
    TEST_ASSERT_TRUE(kode_screen_new("Title"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(image_accepted(KODE_CANVAS_WIDTH_MAX + 1U, 10U));
    expect_unfit(KODE_CANVAS_WIDTH_MAX + 1U, 10U);
    TEST_ASSERT_FALSE(image_accepted(10U, KODE_CANVAS_HEIGHT_MAX + 1U));
    expect_unfit(10U, KODE_CANVAS_HEIGHT_MAX + 1U);
    TEST_ASSERT_TRUE(image_accepted(1U, 1U));
    TEST_ASSERT_TRUE(image_accepted(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    uint32_t w = 0U;
    uint32_t h = 0U;

    TEST_ASSERT_NOT_NULL(kode_canvasbuf_image_view(s_canvas, &w, &h));
    TEST_ASSERT_EQUAL_UINT32(410U, w);
    TEST_ASSERT_EQUAL_UINT32(502U, h);

    /* No header, and under a value: the same sizes. */
    TEST_ASSERT_TRUE(kode_screen_new(NULL));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_value("1", NULL));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(image_accepted(KODE_CANVAS_BODY_W, KODE_CANVAS_BODY_H_BARE + 1U));
}

TEST_CASE("a screen holds KODE_IMAGE_MAX images, and they count among its widgets", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Many"));
    for ( uint32_t i = 0U; KODE_IMAGE_MAX > i; i++ )
    {
        TEST_ASSERT_TRUE(image_accepted(4U, 4U));
    }
    TEST_ASSERT_FALSE(image_accepted(4U, 4U));
    TEST_ASSERT_EQUAL_STRING("a screen holds at most 4 images", kode_error());
    /* Canvases are counted apart. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_canvas(4U, 4U));
    TEST_ASSERT_TRUE(seen_wait(1U));

    TEST_ASSERT_TRUE(kode_screen_new("Full"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    for ( uint32_t i = 0U; (KODE_WIDGETS_MAX - 1U) > i; i++ )
    {
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("widget"));
    }
    TEST_ASSERT_TRUE(seen_wait(KODE_WIDGETS_MAX - 1U));
    TEST_ASSERT_TRUE(image_accepted(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));  /* the 32nd widget, on the glass */
    TEST_ASSERT_FALSE(image_accepted(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    TEST_ASSERT_EQUAL_STRING("a screen holds at most 32 widgets", kode_error());
}

TEST_CASE("an image's pixels are freed once, after the screen has let go", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Pic"));
    TEST_ASSERT_TRUE(image_accepted(20U, 20U));
    uint32_t w = 0U;
    uint32_t h = 0U;

    fake_task_slot_watch((void *)(uintptr_t)kode_canvasbuf_image_view(s_canvas, &w, &h));
    atomic_store(&s_gated, true);
    TEST_ASSERT_TRUE(kode_screen_new("Away"));
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)fake_task_slot_watch_frees());
    TEST_ASSERT_TRUE(gate_open(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, (uint32_t)fake_task_slot_watch_frees());
    TEST_ASSERT_TRUE(kode_screen_new("Again"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, (uint32_t)fake_task_slot_watch_frees());
}

TEST_CASE("an image that cannot be posted is given back at once", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Busy"));
    const kode_widget_t p = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(seen_wait(2U));
    atomic_store(&s_gated, true);
    fake_time_reset();
    uint32_t taken = 0U;

    while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
    {
        taken++;
    }
    TEST_ASSERT_TRUE(FILL_CALLS > taken);

    kode_png_t     png  = picture(30U, 30U);
    const uint32_t kept = held();

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_image_add("flash/a.png", &png));
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_EQUAL_UINT32(kept - 1U, held());
    TEST_ASSERT_TRUE(gate_open(taken));

    /* The place it would have had is free for the next widget. */
    TEST_ASSERT_TRUE(image_accepted(5U, 5U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
}

TEST_CASE("an image with no memory for its record gives the pixels back", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("Memory"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t     png    = picture(8U, 8U);
    const uint32_t before = atomic_load(&s_req_n);
    const uint32_t kept   = held();

    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_image_add("flash/a.png", &png));
    TEST_ASSERT_EQUAL_STRING("flash/a.png: out of memory", kode_error());
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_EQUAL_UINT32(kept - 1U, held());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
}

TEST_CASE("an image of an older screen is no image of the new one", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_TRUE(kode_screen_new("One"));
    kode_png_t png = picture(8U, 8U);
    const kode_widget_t old = kode_screen_image_add("flash/a.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, old);
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_screen_new("Two"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_widget_set_text(old, "x"));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
}

TEST_CASE("an image or a PNG drawn with no path is refused", "[kode_image]")
{
    screen_case();

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_image(NULL));
    TEST_ASSERT_EQUAL_STRING("path is NULL", kode_error());
    const kode_canvas_t c = canvas_screen(8U, 8U);

    TEST_ASSERT_FALSE(kode_draw_png(c, 0, 0, NULL));
    TEST_ASSERT_EQUAL_STRING("path is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_draw_png(c, KODE_DRAW_RANGE + 1, 0, "flash/a.png"));
    TEST_ASSERT_EQUAL_STRING("a coordinate, size or radius is beyond 32767 either way", kode_error());
}

/* ---- The compass --------------------------------------------------------------- */

#define SWEEP_STEP_MG   100      /**< How far each scripted reading moves every axis.      */
#define SWEEP_READS     5U       /**< Readings of a ramp: 0 to 400 mG.                     */
#define FULL_READS      6U       /**< Readings of the full sweep: the sphere's six poles.  */
#define FULL_RADIUS_MG  200      /**< The full sweep's sphere: its radius, mG.             */
#define SWEEP_TIME_READS 1200U   /**< Readings that fit in the 60 s at 50 ms each.         */
#define SWEEP_FAIL_AT   3U       /**< The reading the failing script gives up at.          */
#define SWEEP_FAR_MG    19800    /**< How far the too-strong script moves the full sweep on x, mG. */
#define SWEEP_SLACK     2U       /**< Readings the clock may add to a count.               */

#define GROWS_AT        26U      /**< The reading the growing script finds a far one at: a second settled. */
#define GROWS_MG        301      /**< How far past the poles that reading is on x, mG.     */
#define DRIFT_READS     2U       /**< Readings the drifting script's sphere takes to grow 1 mG. */
#define SLOW_READS      160U     /**< Readings the slow script stays on each pole: 8 s.    */
#define FULL_SHOWN      22U      /**< What the sheet shows of a full sweep: 0, 49 and 80 to 99. */
#define FULL_SPANS_PCT  80       /**< What it shows once the full sweep's spans agree.     */
#define BAND_SHOWN      50       /**< What it shows of the band: z spans half what x and y do. */
#define BAND_SHOWN_TOL  2        /**< The noise of the readings on that, per cent.         */

#define SAYS_ASK   "Turn the Dot in every direction"               /**< The sheet while it sweeps.        */
#define SAYS_KEEP  "Keep turning, away from metal and computers"   /**< Once settled off one sphere.      */
#define SAYS_DONE  "Compass ready"                                 /**< Its last words on success.        */
#define SAYS_AGAIN "Try again"                                     /**< On a failure turning cannot mend. */
#define SAYS_MORE  "Try again, in more directions"                 /**< On a thin sweep.                  */
#define SAYS_FAST  "Try again, a bit faster"                       /**< On one still growing.             */
#define SAYS_AWAY  "Try again, away from metal and computers"      /**< On one off one sphere.            */

/** @brief What a calibration still reaching new directions at the time limit says. */
#define UNSETTLED "the Dot was still reaching new directions when the time ran out; keep turning it"

/** @brief What a calibration whose spans were complete but whose readings were off one sphere says. */
#define NOT_ROUND "the readings did not form a sphere: turn the Dot in every direction, away from metal and computers"

/** @brief Readings of a full sweep that then holds still until it has settled. */
#define SWEEP_SETTLED_READS (FULL_READS + (KODE_COMPASS_SETTLE_MS / KODE_COMPASS_STEP_MS))

/** @brief The same for the slow sweep: up to the first one on its last pole, then still. */
#define SLOW_SETTLED_READS ((((FULL_READS - 1U) * SLOW_READS) + 1U) + (KODE_COMPASS_SETTLE_MS / KODE_COMPASS_STEP_MS))

#define FIELD_MG        450.0    /**< The synthetic Earth field, mG: Madrid's.             */
#define FIELD_OFF_X     150      /**< Its hard-iron offset on x, mG.                       */
#define FIELD_OFF_Y     (-90)    /**< On y.                                                */
#define FIELD_OFF_Z     60       /**< On z.                                                */
#define FIELD_NOISE_MG  5U       /**< Each reading's noise, up to this either way, mG.     */
#define FIELD_POINTS    300U     /**< Readings of one spiral from pole to pole.            */
#define FIELD_GOLDEN    2.39996323  /**< The golden angle, rad: spreads the spiral evenly. */
#define FIELD_TOL_MG    50       /**< How far a stored offset may be from the truth, mG.   */
#define FIELD_HEMI_TOL_MG 90     /**< The same for a hemisphere, a fifth of the field: the half never seen moves the centre. */
#define FIELD_BAND_RAD  0.5235987756  /**< The band's tilt either side of the equator, rad (30 deg). */
#define FIELD_BAND_WAVE 37U      /**< Readings of one tilt up and down the band.           */
#define FIELD_SPIN_RAD  0.21     /**< The band's turn about z between two readings, rad.   */
#define FIELD_TURN_RAD  6.283185307  /**< A whole turn, rad.                               */
#define FIELD_CONE_RAD  1.0471975512 /**< The cone's half-angle about the diagonal, rad (60 deg). */
#define FIELD_HEMI_RAD  1.5707963268 /**< The hemisphere's, rad (90 deg).                  */
#define FIELD_ROOT2     1.4142135624 /**< The square root of 2.                            */
#define FIELD_ROOT3     1.7320508076 /**< The square root of 3.                            */
#define FIELD_ROOT6     2.4494897428 /**< The square root of 6.                            */
#define NOISE_MUL       1664525U     /**< The noise's linear congruential multiplier.      */
#define NOISE_ADD       1013904223U  /**< And its increment.                               */
#define NOISE_SHIFT     16U          /**< The state's high bits are the noisier ones.      */
#define LATE_SWITCH     200U         /**< The reading the late script turns to the whole sphere at. */
#define LATE_STRIDE     3U           /**< Points of the spiral the late script moves a reading. */
#define STRAY_AT        150U         /**< The reading the stray script loses the field at.  */

/** @brief What the scripted io does. */
typedef enum {
    SCRIPT_FULL = 0,   /**< The six poles of a sphere about (200, -200, 200), then holds. */
    SCRIPT_FLAT_Z,     /**< x and y sweep, z stays put.                          */
    SCRIPT_FAILS,      /**< The reading at SWEEP_FAIL_AT fails.                  */
    SCRIPT_FAR,        /**< The full sweep about 20000 mG on x: past what is stored. */
    SCRIPT_SPHERE,     /**< A field with an offset, turned through a sphere.     */
    SCRIPT_BAND,       /**< The same field, turned only through a band about z.  */
    SCRIPT_CONE,       /**< The same field, turned through a 60 deg cone about (1, 1, 1). */
    SCRIPT_HEMI,       /**< The same field, turned through the hemisphere about (1, 1, 1). */
    SCRIPT_LATE,       /**< That cone until it has settled, then the whole sphere. */
    SCRIPT_STRAY,      /**< The sphere, with one reading of the offset alone.    */
    SCRIPT_GROWS,      /**< The full sweep, then one far reading on x, and holds. */
    SCRIPT_DRIFT,      /**< The six poles over and over, of a sphere that never stops growing. */
    SCRIPT_SLOW        /**< The full sweep, SLOW_READS readings on each pole: the last one at 40 s. */
} script_t;

static script_t            s_script;         /**< The case's script.                    */
static uint32_t            s_reads;          /**< Readings asked for.                   */
static uint32_t            s_stores;         /**< Stores asked for.                     */
static bool                s_store_ok;       /**< The store succeeds.                   */
static kdrv_qmc5883p_cal_t s_stored;         /**< What was stored last.                 */
static uint32_t            s_noise;          /**< The noise's state.                    */
static kode_widget_t       s_hold;           /**< The store holds the screen with changes to this; 0 for not. */
static uint32_t            s_held_n;         /**< Changes it posted.                    */

/** @brief The next noise, up to FIELD_NOISE_MG either way. */
static int32_t noise_next(void)
{
    s_noise = (s_noise * NOISE_MUL) + NOISE_ADD;
    return (int32_t)((s_noise >> NOISE_SHIFT) % ((2U * FIELD_NOISE_MG) + 1U)) - (int32_t)FIELD_NOISE_MG;
}

/**
 * @brief The synthetic field at reading @p k turned through a cap about (1, 1, 1),
 *        evenly by area, plus the offset and noise.
 * @param k    The reading, from 0.
 * @param half The cap's half-angle, rad.
 * @param mg   Out: the field, mG.
 */
static void cap_read(uint32_t k, double half, int32_t mg[KDRV_QMC5883P_AXES])
{
    static const int32_t off[KDRV_QMC5883P_AXES] = { FIELD_OFF_X, FIELD_OFF_Y, FIELD_OFF_Z };
    static const double  d[KDRV_QMC5883P_AXES]   = { 1.0 / FIELD_ROOT3, 1.0 / FIELD_ROOT3, 1.0 / FIELD_ROOT3 };
    static const double  u[KDRV_QMC5883P_AXES]   = { 1.0 / FIELD_ROOT2, -1.0 / FIELD_ROOT2, 0.0 };
    static const double  v[KDRV_QMC5883P_AXES]   = { 1.0 / FIELD_ROOT6, 1.0 / FIELD_ROOT6, -2.0 / FIELD_ROOT6 };
    const uint32_t       at   = k % FIELD_POINTS;
    const double         c    = 1.0 - ((1.0 - cos(half)) * (double)at / (double)(FIELD_POINTS - 1U));
    const double side = sqrt(1.0 - (c * c));
    const double turn = (double)at * FIELD_GOLDEN;

    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        const double dir = (c * d[i]) + (side * cos(turn) * u[i]) + (side * sin(turn) * v[i]);

        mg[i] = (int32_t)lround(FIELD_MG * dir) + off[i] + noise_next();
    }
}

/**
 * @brief The synthetic field at reading @p k: the Earth's turned, plus the offset and noise.
 * @param k      The reading, from 0.
 * @param sphere Turned through a sphere; else through a band about z.
 * @param mg     Out: the field, mG.
 */
static void field_read(uint32_t k, bool sphere, int32_t mg[KDRV_QMC5883P_AXES])
{
    static const int32_t off[KDRV_QMC5883P_AXES] = { FIELD_OFF_X, FIELD_OFF_Y, FIELD_OFF_Z };
    double               polar;
    double               turn;

    if ( sphere )
    {
        const uint32_t at = k % FIELD_POINTS;

        polar = acos(1.0 - ((2.0 * (double)at) / (double)(FIELD_POINTS - 1U)));
        turn  = (double)at * FIELD_GOLDEN;
    }
    else
    {
        polar = (FIELD_TURN_RAD / 4.0)
                + (FIELD_BAND_RAD * sin((FIELD_TURN_RAD * (double)(k % FIELD_BAND_WAVE)) / (double)FIELD_BAND_WAVE));
        turn  = (double)k * FIELD_SPIN_RAD;
    }
    mg[0] = (int32_t)lround(FIELD_MG * sin(polar) * cos(turn)) + off[0] + noise_next();
    mg[1] = (int32_t)lround(FIELD_MG * sin(polar) * sin(turn)) + off[1] + noise_next();
    mg[2] = (int32_t)lround(FIELD_MG * cos(polar)) + off[2] + noise_next();
}

/** @brief The scripted readings. */
static bool script_read(int32_t mg[KDRV_QMC5883P_AXES])
{
    uint32_t at = s_reads;
    bool     ok = true;

    s_reads++;
    if ( SCRIPT_CONE == s_script )
    {
        cap_read(at, FIELD_CONE_RAD, mg);
    }
    else if ( SCRIPT_HEMI == s_script )
    {
        cap_read(at, FIELD_HEMI_RAD, mg);
    }
    else if ( SCRIPT_LATE == s_script )
    {
        if ( LATE_SWITCH > at )
        {
            cap_read(at * LATE_STRIDE, FIELD_CONE_RAD, mg);
        }
        else
        {
            field_read((at - LATE_SWITCH) * LATE_STRIDE, true, mg);
        }
    }
    else if ( (SCRIPT_SPHERE == s_script) || (SCRIPT_STRAY == s_script) )
    {
        field_read(at, true, mg);
        if ( (SCRIPT_STRAY == s_script) && (STRAY_AT == at) )
        {
            mg[0] = FIELD_OFF_X;
            mg[1] = FIELD_OFF_Y;
            mg[2] = FIELD_OFF_Z;
        }
    }
    else if ( SCRIPT_BAND == s_script )
    {
        field_read(at, false, mg);
    }
    else if ( (SCRIPT_FULL == s_script) || (SCRIPT_FAR == s_script) || (SCRIPT_GROWS == s_script)
             || (SCRIPT_DRIFT == s_script) || (SCRIPT_SLOW == s_script) )
    {
        /* +x, -x, +y, -y, +z, -z about (200, -200, 200); a sweep that is over keeps its last reading */
        static const int32_t centre[KDRV_QMC5883P_AXES] = { FULL_RADIUS_MG, -FULL_RADIUS_MG, FULL_RADIUS_MG };
        uint32_t             pole   = at;
        int32_t              radius = FULL_RADIUS_MG;

        if ( SCRIPT_SLOW == s_script )
        {
            pole = at / SLOW_READS;
        }
        if ( SCRIPT_DRIFT == s_script )
        {
            pole   = at % FULL_READS;
            radius += (int32_t)(at / DRIFT_READS);
        }
        else if ( FULL_READS <= pole )
        {
            pole = FULL_READS - 1U;
        }
        else
        {
            /* a pole of its own */
        }
        if ( (SCRIPT_GROWS == s_script) && (GROWS_AT <= at) )
        {
            pole   = 0U;
            radius += GROWS_MG;
        }
        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            mg[i] = centre[i];
        }
        if ( (pole % 2U) == 0U )
        {
            mg[pole / 2U] += radius;
        }
        else
        {
            mg[pole / 2U] -= radius;
        }
        if ( SCRIPT_FAR == s_script )
        {
            mg[0] += SWEEP_FAR_MG;
        }
    }
    else
    {
        if ( (SCRIPT_FLAT_Z != s_script) && (SWEEP_READS <= at) )
        {
            at = SWEEP_READS - 1U;   /* a sweep that is over keeps its last reading */
        }
        mg[0] = (int32_t)at * SWEEP_STEP_MG;
        mg[1] = -(int32_t)at * SWEEP_STEP_MG;
        mg[2] = (int32_t)at * SWEEP_STEP_MG;
        if ( SCRIPT_FLAT_Z == s_script )
        {
            mg[2] = 0;
        }
        if ( (SCRIPT_FAILS == s_script) && (SWEEP_FAIL_AT == s_reads) )
        {
            kode_err_set("magnetometer: the magnetometer did not answer");
            ok = false;
        }
    }
    return ok;
}

/**
 * @brief Hold the screen and fill its queue with changes to @p p.
 * @param p The widget.
 * @return How many it took before it was busy.
 */
static uint32_t screen_hold(kode_widget_t p)
{
    uint32_t taken = 0U;

    atomic_store(&s_gated, true);
    while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
    {
        taken++;
    }
    return taken;
}

/** @brief The scripted store. */
static bool script_store(const kdrv_qmc5883p_cal_t *corr)
{
    s_stores++;
    s_stored = *corr;
    if ( 0U != s_hold )
    {
        s_held_n = screen_hold(s_hold);
    }
    if ( !s_store_ok )
    {
        kode_err_set("magnetometer: the calibration could not be stored");
    }
    return s_store_ok;
}

/** @brief A fresh screen and a script. */
static void compass_case(script_t script)
{
    screen_case();
    s_script   = script;
    s_reads    = 0U;
    s_stores   = 0U;
    s_store_ok = true;
    s_noise    = 1U;
    s_hold     = 0U;
    s_held_n   = 0U;
}

/** @brief Run the scripted calibration. */
static bool compass_run(void)
{
    static const kode_compass_io_t io = { &script_read, &script_store };

    return kode_compass_run(&io);
}

/**
 * @brief Check request @p n of the calibration's sheet.
 * @param n    Which one, from 0.
 * @param line What it says.
 * @param pct  The progress.
 */
static void sheet_is(uint32_t n, const char *line, int32_t pct)
{
    TEST_ASSERT_LESS_THAN_UINT32(atomic_load(&s_sheet_n), n);
    TEST_ASSERT_EQUAL_STRING(line, s_sheet[n].line);
    TEST_ASSERT_EQUAL_INT32(pct, s_sheet[n].pct);
}

/** @brief Wait until the sheet has been taken down, its requests all handled. */
static void sheet_wait(void)
{
    uint32_t took = 0U;
    bool     down = false;

    while ( (!down) && seen_wait(1U) )
    {
        const uint32_t n = atomic_load(&s_sheet_n);

        took++;
        down = (took == n) && (SHEET_LOG_MAX >= n) && ('\0' == s_sheet[n - 1U].line[0]);
    }
    TEST_ASSERT_TRUE_MESSAGE(down, "the sheet was not taken down");
}

/** @brief Check that the sheet's progress never fell, nor was whole before its last words. */
static void sheet_climbs(void)
{
    const uint32_t n = atomic_load(&s_sheet_n);

    TEST_ASSERT_LESS_OR_EQUAL_UINT32(SHEET_LOG_MAX, n);
    for ( uint32_t i = 0U; (i + 2U) < n; i++ )
    {
        TEST_ASSERT_LESS_THAN_INT32(100, s_sheet[i].pct);
        if ( 0U < i )
        {
            TEST_ASSERT_GREATER_OR_EQUAL_INT32(s_sheet[i - 1U].pct, s_sheet[i].pct);
        }
    }
}

/** @brief Check that the sheet's last words are @p line, and that it was then taken down. */
static void sheet_ends(const char *line)
{
    const uint32_t n = atomic_load(&s_sheet_n);

    TEST_ASSERT_GREATER_THAN_UINT32(1U, n);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(SHEET_LOG_MAX, n);
    TEST_ASSERT_EQUAL_STRING(line, s_sheet[n - 2U].line);
    sheet_is(n - 1U, "", 0);
}

TEST_CASE("a full sweep stores the fit once it has settled and shows its progress", "[kode_compass]")
{
    compass_case(SCRIPT_FULL);

    TEST_ASSERT_TRUE(compass_run());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_UINT32_WITHIN(SWEEP_SLACK, SWEEP_SETTLED_READS, s_reads);
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    /* Centres 200, -200, 200; half 200 each. */
    TEST_ASSERT_EQUAL_INT32(200, s_stored.offset_mg[0]);
    TEST_ASSERT_EQUAL_INT32(-200, s_stored.offset_mg[1]);
    TEST_ASSERT_EQUAL_INT32(200, s_stored.offset_mg[2]);
    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        TEST_ASSERT_EQUAL_INT32(KDRV_QMC5883P_CAL_SCALE_UNIT, s_stored.scale_milli[i]);
    }

    /* The sheet, the progress as z joins in and as the spans settle, the last words, and down. */
    sheet_wait();
    TEST_ASSERT_EQUAL_UINT32(FULL_SHOWN + 2U, atomic_load(&s_sheet_n));
    sheet_is(0U, SAYS_ASK, 0);
    sheet_is(1U, SAYS_ASK, 49);
    for ( uint32_t i = 2U; FULL_SHOWN > i; i++ )
    {
        sheet_is(i, SAYS_ASK, FULL_SPANS_PCT + (int32_t)i - 2);
    }
    sheet_is(FULL_SHOWN, SAYS_DONE, 100);
    sheet_is(FULL_SHOWN + 1U, "", 0);
}

TEST_CASE("a sweep that takes 40 s to cover every direction is stored", "[kode_compass]")
{
    compass_case(SCRIPT_SLOW);

    TEST_ASSERT_TRUE(compass_run());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_UINT32_WITHIN(SWEEP_SLACK, SLOW_SETTLED_READS, s_reads);
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    sheet_wait();
    sheet_climbs();
    sheet_ends(SAYS_DONE);
}

TEST_CASE("the calibration's progress does not fall when one axis outgrows the others", "[kode_compass]")
{
    compass_case(SCRIPT_GROWS);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("not enough directions were covered", kode_error());
    sheet_wait();
    sheet_climbs();
    sheet_ends(SAYS_MORE);
    TEST_ASSERT_GREATER_THAN_INT32(FULL_SPANS_PCT, s_sheet[atomic_load(&s_sheet_n) - 2U].pct);
}

TEST_CASE("a calibration still reaching new directions at the time limit asks for a faster turn", "[kode_compass]")
{
    compass_case(SCRIPT_DRIFT);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING(UNSETTLED, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_stores);
    sheet_wait();
    sheet_climbs();
    sheet_ends(SAYS_FAST);
}

TEST_CASE("the calibration's last words stay up before its sheet is taken down", "[kode_compass]")
{
    compass_case(SCRIPT_FULL);

    TEST_ASSERT_TRUE(compass_run());
    sheet_wait();
    sheet_ends(SAYS_DONE);
    uint32_t n = atomic_load(&s_sheet_n);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_COMPASS_RESULT_MS, s_sheet[n - 1U].at_ms - s_sheet[n - 2U].at_ms);
    TEST_ASSERT_LESS_THAN_UINT32(KODE_COMPASS_WHY_MS, s_sheet[n - 1U].at_ms - s_sheet[n - 2U].at_ms);

    compass_case(SCRIPT_FAILS);

    TEST_ASSERT_FALSE(compass_run());
    sheet_wait();
    sheet_ends(SAYS_AGAIN);
    n = atomic_load(&s_sheet_n);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_COMPASS_WHY_MS, s_sheet[n - 1U].at_ms - s_sheet[n - 2U].at_ms);
}

/**
 * @brief Run a calibration over an app's screen and check that the screen came through it.
 * @param script The calibration's script.
 * @param stored It must succeed.
 */
static void compass_over_app(script_t script, bool stored)
{
    compass_case(script);
    TEST_ASSERT_TRUE(kode_screen_new("App"));
    const kode_widget_t text   = kode_screen_add_text("hello");
    const kode_widget_t value  = kode_screen_add_value("21", "C");
    const kode_widget_t button = kode_screen_add_button("Calibrate");
    const kode_canvas_t canvas = kode_screen_add_canvas(10U, 8U);

    TEST_ASSERT_TRUE(seen_wait(5U));
    TEST_ASSERT_TRUE(kode_canvas_fill(canvas, KODE_BLUE));

    const uint32_t gen    = atomic_load(&s_gen);
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL(stored, compass_run());
    TEST_ASSERT_TRUE(seen_wait(atomic_load(&s_sheet_n)));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(gen, atomic_load(&s_gen), "the calibration asked for a screen of its own");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(atomic_load(&s_sheet_n), atomic_load(&s_req_n) - before,
                                     "the calibration asked for more than its sheet");

    /* Every widget is the app's still, and the canvas holds what was drawn. */
    TEST_ASSERT_TRUE(kode_widget_set_text(text, "%s", "after"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SET, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("after", s_last.text);
    TEST_ASSERT_TRUE(kode_widget_set_text(value, "%d", 22));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
    TEST_ASSERT_FALSE(kode_widget_was_pressed(button));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    click(2U);
    TEST_ASSERT_TRUE(kode_widget_was_pressed(button));

    const kode_raster_t v = kode_canvasbuf_view(s_canvas);

    TEST_ASSERT_EQUAL_HEX16(kode_raster_rgb565(KODE_BLUE), v.px[0]);
    TEST_ASSERT_TRUE(kode_draw_pixel(canvas, 0, 0, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(kode_raster_rgb565(KODE_RED), v.px[0]);
    TEST_ASSERT_EQUAL_UINT32(5U, (uint32_t)kode_screen_add_text("one more") & KODE_WIDGET_PLACE_MASK);
    TEST_ASSERT_TRUE(seen_wait(1U));
}

TEST_CASE("a calibration leaves the app's screen as it was", "[kode_compass]")
{
    compass_over_app(SCRIPT_FULL, true);
}

TEST_CASE("a calibration that fails leaves the app's screen as it was", "[kode_compass]")
{
    compass_over_app(SCRIPT_FAILS, false);
}

TEST_CASE("a calibration whose screen is busy fails and reads nothing", "[kode_compass]")
{
    compass_case(SCRIPT_FULL);
    TEST_ASSERT_TRUE(kode_screen_new("Busy"));
    const kode_widget_t p = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t taken = screen_hold(p);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_reads);
    TEST_ASSERT_TRUE(gate_open(taken));
    TEST_ASSERT_EQUAL_UINT32(0U, atomic_load(&s_sheet_n));
}

TEST_CASE("a calibration whose last words found the screen busy keeps its answer", "[kode_compass]")
{
    compass_case(SCRIPT_FULL);
    TEST_ASSERT_TRUE(kode_screen_new("Busy"));
    s_hold = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(compass_run());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    TEST_ASSERT_TRUE(gate_open(2U + FULL_SHOWN + s_held_n));

    compass_case(SCRIPT_FULL);
    TEST_ASSERT_TRUE(kode_screen_new("Busy"));
    s_hold     = kode_screen_add_text("0");
    s_store_ok = false;

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("magnetometer: the calibration could not be stored", kode_error());
    TEST_ASSERT_TRUE(gate_open(2U + FULL_SHOWN + s_held_n));
}

TEST_CASE("a field turned through a sphere stores its offset within the tolerance", "[kode_compass]")
{
    compass_case(SCRIPT_SPHERE);
    const uint32_t kept = held();

    TEST_ASSERT_TRUE(compass_run());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(kept, held(), "the readings' block was not given back");
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    TEST_ASSERT_LESS_THAN_UINT32(SWEEP_TIME_READS, s_reads);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_X, s_stored.offset_mg[0]);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_Y, s_stored.offset_mg[1]);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_Z, s_stored.offset_mg[2]);
}

TEST_CASE("a field turned only through a band about z fails after the time limit", "[kode_compass]")
{
    const uint32_t t0 = kode_uptime_ms();

    compass_case(SCRIPT_BAND);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("not enough directions were covered", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_stores);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_MAG_CALIBRATE_MS, kode_uptime_ms() - t0);
    sheet_wait();
    sheet_climbs();
    sheet_ends(SAYS_MORE);
    /* The time that passes is no progress while the spans do not agree. */
    TEST_ASSERT_INT32_WITHIN(BAND_SHOWN_TOL, BAND_SHOWN, s_sheet[atomic_load(&s_sheet_n) - 2U].pct);
}

TEST_CASE("a sweep that leaves an axis flat fails after the time limit", "[kode_compass]")
{
    const uint32_t t0 = kode_uptime_ms();

    compass_case(SCRIPT_FLAT_Z);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("not enough directions were covered", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_stores);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_MAG_CALIBRATE_MS, kode_uptime_ms() - t0);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(SWEEP_TIME_READS, s_reads);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(SWEEP_TIME_READS + SWEEP_SLACK, s_reads);
    sheet_wait();
    sheet_ends(SAYS_MORE);
}

TEST_CASE("a field turned through a 60 degree cone about the diagonal is refused at the time limit", "[kode_compass]")
{
    const uint32_t t0 = kode_uptime_ms();

    compass_case(SCRIPT_CONE);
    const uint32_t kept = held();

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING(NOT_ROUND, kode_error());
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_MAG_CALIBRATE_MS, kode_uptime_ms() - t0);
    TEST_ASSERT_EQUAL_UINT32(0U, s_stores);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(kept, held(), "the readings' block was not given back");
    sheet_wait();
    sheet_climbs();
    sheet_ends(SAYS_AWAY);
}

TEST_CASE("a field turned through the hemisphere about the diagonal stores its offset within a fifth of the field", "[kode_compass]")
{
    compass_case(SCRIPT_HEMI);

    TEST_ASSERT_TRUE(compass_run());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    TEST_ASSERT_INT32_WITHIN(FIELD_HEMI_TOL_MG, FIELD_OFF_X, s_stored.offset_mg[0]);
    TEST_ASSERT_INT32_WITHIN(FIELD_HEMI_TOL_MG, FIELD_OFF_Y, s_stored.offset_mg[1]);
    TEST_ASSERT_INT32_WITHIN(FIELD_HEMI_TOL_MG, FIELD_OFF_Z, s_stored.offset_mg[2]);
}

TEST_CASE("a sweep whose spans settle before its readings are round keeps going and stores", "[kode_compass]")
{
    compass_case(SCRIPT_LATE);

    TEST_ASSERT_TRUE(compass_run());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    TEST_ASSERT_GREATER_THAN_UINT32(LATE_SWITCH, s_reads);
    TEST_ASSERT_LESS_THAN_UINT32(SWEEP_TIME_READS, s_reads);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_X, s_stored.offset_mg[0]);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_Y, s_stored.offset_mg[1]);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_Z, s_stored.offset_mg[2]);
}

TEST_CASE("a sweep that settles off one sphere asks for more turning, away from metal", "[kode_compass]")
{
    compass_case(SCRIPT_LATE);

    TEST_ASSERT_TRUE(compass_run());
    sheet_wait();
    sheet_climbs();
    sheet_ends(SAYS_DONE);

    /* It asks for every direction until the spans have settled, and then for this alone. */
    const uint32_t n     = atomic_load(&s_sheet_n);
    uint32_t       first = 0U;

    while ( (first < n) && (strcmp(SAYS_ASK, s_sheet[first].line) == 0) )
    {
        first++;
    }
    TEST_ASSERT_GREATER_THAN_UINT32(0U, first);
    TEST_ASSERT_LESS_THAN_UINT32(n - 2U, first);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_COMPASS_SETTLE_MS, s_sheet[first].at_ms - s_sheet[0].at_ms);
    for ( uint32_t i = first; (i + 2U) < n; i++ )
    {
        TEST_ASSERT_EQUAL_STRING(SAYS_KEEP, s_sheet[i].line);
    }
}

TEST_CASE("one stray reading does not fail a sweep through a sphere", "[kode_compass]")
{
    compass_case(SCRIPT_STRAY);

    TEST_ASSERT_TRUE(compass_run());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    TEST_ASSERT_GREATER_THAN_UINT32(STRAY_AT, s_reads);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_X, s_stored.offset_mg[0]);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_Y, s_stored.offset_mg[1]);
    TEST_ASSERT_INT32_WITHIN(FIELD_TOL_MG, FIELD_OFF_Z, s_stored.offset_mg[2]);
}

TEST_CASE("a calibration with no memory for its readings fails and reads nothing", "[kode_compass]")
{
    compass_case(SCRIPT_SPHERE);
    fake_psram_refuse(1U);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("no memory for the calibration", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_reads);
    TEST_ASSERT_EQUAL_UINT32(0U, s_stores);
    sheet_wait();
    sheet_ends(SAYS_AGAIN);
}

TEST_CASE("a reading that fails ends the calibration with its reason", "[kode_compass]")
{
    compass_case(SCRIPT_FAILS);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("magnetometer: the magnetometer did not answer", kode_error());
    TEST_ASSERT_EQUAL_UINT32(SWEEP_FAIL_AT, s_reads);
    TEST_ASSERT_EQUAL_UINT32(0U, s_stores);
}

TEST_CASE("a store that fails ends the calibration with its reason", "[kode_compass]")
{
    compass_case(SCRIPT_FULL);
    s_store_ok = false;

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("magnetometer: the calibration could not be stored", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_stores);
    sheet_wait();
    sheet_ends(SAYS_AGAIN);
}

TEST_CASE("a field too strong to correct is not stored", "[kode_compass]")
{
    compass_case(SCRIPT_FAR);

    TEST_ASSERT_FALSE(compass_run());
    TEST_ASSERT_EQUAL_STRING("the field is too strong to calibrate", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_stores);
    sheet_wait();
    sheet_ends(SAYS_AGAIN);
}

/* ---- The screen's brightness ---------------------------------------------------- */

/** @brief The brightness the cases below ask for: inside the lit range. */
#define BRIGHT_TEST_LEVEL 40U

/** @brief Pool blocks the dry-pool case holds at most. */
#define BRIGHT_HOLD_MAX 64U

/** @brief The bound a brightness call waits for a free event, in ms (the layer's). */
#define BRIGHT_BOUND_MS 100U

/** @brief Events waiting in AO_Display's queue. */
static uint32_t bright_count(void)
{
    return (uint32_t)uxQueueMessagesWaiting(AO_Display->eQueue);
}

/** @brief Recycle everything waiting in AO_Display's queue. */
static void bright_drain(void)
{
    const QEvt *e = NULL;

    while ( xQueueReceive(AO_Display->eQueue, &e, 0U) == pdTRUE )
    {
        QF_gc(e);
    }
}

/** @brief A system that is up, a clean clock and AO_Display's queue empty. */
static void bright_fresh(void)
{
    qf_support_init();
    qf_support_margin_queue(AO_Display);
    bright_drain();
    system_is_up();
    fake_time_reset();
}

/** @brief The pool blocks a case holds so the call finds none. */
static BrightnessEvt *s_bright_held[BRIGHT_HOLD_MAX];

/** @brief How many of s_bright_held are in hand. */
static unsigned s_bright_held_n;

/** @brief Take every pool block there is. */
static void bright_pool_exhaust(void)
{
    BrightnessEvt *e = Q_NEW_X(BrightnessEvt, 0U, DISPLAY_BRIGHTNESS_SIG);

    s_bright_held_n = 0U;
    while ( (NULL != e) && (BRIGHT_HOLD_MAX > s_bright_held_n) )
    {
        s_bright_held[s_bright_held_n] = e;
        ++s_bright_held_n;
        e = Q_NEW_X(BrightnessEvt, 0U, DISPLAY_BRIGHTNESS_SIG);
    }
}

/** @brief Give one block back: the pool has room for one event. */
static void bright_pool_free_one(void)
{
    if ( 0U < s_bright_held_n )
    {
        --s_bright_held_n;
        QF_gc(&s_bright_held[s_bright_held_n]->super);
    }
}

/** @brief Give every block still in hand back. */
static void bright_pool_free_all(void)
{
    while ( 0U < s_bright_held_n )
    {
        bright_pool_free_one();
    }
}

TEST_CASE("the screen's brightness is posted to AO_Display and never stored", "[kode_screen_bright]")
{
    const QEvt *e = NULL;

    bright_fresh();

    TEST_ASSERT_TRUE(kode_display_set_brightness(BRIGHT_TEST_LEVEL));
    TEST_ASSERT_EQUAL_UINT32(1U, bright_count());
    TEST_ASSERT_EQUAL_INT(pdTRUE, xQueueReceive(AO_Display->eQueue, &e, 0U));
    TEST_ASSERT_EQUAL_INT(DISPLAY_BRIGHTNESS_SIG, e->sig);
    TEST_ASSERT_EQUAL_UINT8(BRIGHT_TEST_LEVEL, ((const BrightnessEvt *)(const void *)e)->percent);
    TEST_ASSERT_FALSE(((const BrightnessEvt *)(const void *)e)->persist);
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    QF_gc(e);
}

TEST_CASE("the screen can be darkened with 0 and lit from the lowest level to 100", "[kode_screen_bright]")
{
    bright_fresh();

    TEST_ASSERT_TRUE(kode_display_set_brightness(0U));
    TEST_ASSERT_TRUE(kode_display_set_brightness(KODE_DISPLAY_BRIGHTNESS_MIN));
    TEST_ASSERT_TRUE(kode_display_set_brightness(KODE_DISPLAY_BRIGHTNESS_MAX));
    TEST_ASSERT_EQUAL_UINT32(3U, bright_count());
    bright_drain();
}

TEST_CASE("a brightness between dark and the lowest lit level is refused, naming the range", "[kode_screen_bright]")
{
    bright_fresh();

    TEST_ASSERT_FALSE(kode_display_set_brightness(3U));
    TEST_ASSERT_EQUAL_STRING("brightness out of range: use 0, or 5 to 100", kode_error());
    TEST_ASSERT_FALSE(kode_display_set_brightness(KODE_DISPLAY_BRIGHTNESS_MAX + 1U));
    TEST_ASSERT_EQUAL_STRING("brightness out of range: use 0, or 5 to 100", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, bright_count());
}

TEST_CASE("the brightness waits for a free event and goes through", "[kode_screen_bright]")
{
    bright_fresh();
    bright_pool_exhaust();
    fake_time_delay_hook(&bright_pool_free_one);

    TEST_ASSERT_TRUE(kode_display_set_brightness(BRIGHT_TEST_LEVEL));
    TEST_ASSERT_EQUAL_UINT32(1U, bright_count());
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    bright_drain();
    bright_pool_free_all();
}

TEST_CASE("a brightness that never finds a free event fails after its bound", "[kode_screen_bright]")
{
    bright_fresh();
    bright_pool_exhaust();

    TEST_ASSERT_FALSE(kode_display_set_brightness(BRIGHT_TEST_LEVEL));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(BRIGHT_BOUND_MS, kode_sys_time_ms());
    TEST_ASSERT_EQUAL_UINT32(0U, bright_count());
    TEST_ASSERT_EQUAL_STRING("the screen did not take the brightness", kode_error());
    bright_pool_free_all();
}

/* ---- kode_display_sleep(): the request, then AO_Display's answer ---------- */

/** @brief What the stand-in for AO_Display answers the request with. */
static kode_status_t       s_sleep_rc;
static display_sleep_why_t s_sleep_why;

/** @brief Whether the stand-in leaves the glass as the request asked. */
static bool s_sleep_obeys;

/** @brief Requests the stand-in has taken off AO_Display's queue. */
static uint32_t s_sleep_taken;

/** @brief Whether the stand-in answers at all. */
static bool s_sleep_silent;

/** @brief Whether a wake overtakes the request, as one while the renderer parks does. */
static bool s_sleep_woken;

/**
 * @brief AO_Display, for a task's wait: take the request waiting, set the
 *        glass and the answer the way the owner does.
 *
 * Run from each of the task's own waits, so the answer lands while it waits.
 */
static void sleep_owner_step(void)
{
    const QEvt *e = NULL;

    if ( xQueueReceive(AO_Display->eQueue, &e, 0U) == pdTRUE )
    {
        if ( ((QSignal)DISPLAY_SLEEP_REQ_SIG == e->sig) && s_sleep_woken )
        {
            /* Two answers in one step: this request's no, the wake's yes. */
            display_sleep_answer_set(KODE_DENIED, DISPLAY_SLEEP_WHY_WOKEN);
            display_sleep_answer_set(KODE_OK, DISPLAY_SLEEP_WHY_NONE);
        }
        else if ( ((QSignal)DISPLAY_SLEEP_REQ_SIG == e->sig) && !s_sleep_silent )
        {
            if ( s_sleep_obeys )
            {
                display_sleep_glass_set(((const DisplaySleepReqEvt *)(const void *)e)->sleep);
            }
            display_sleep_answer_set(s_sleep_rc, s_sleep_why);
        }
        ++s_sleep_taken;
        QF_gc(e);
    }
    /* The hook runs once: the owner goes on answering for the whole wait. */
    fake_time_delay_hook(&sleep_owner_step);
}

/** @brief A clean start: an awake glass, an owner that does as asked. */
static void sleep_fresh(void)
{
    bright_fresh();
    display_sleep_glass_set(false);
    s_sleep_rc     = KODE_OK;
    s_sleep_why    = DISPLAY_SLEEP_WHY_NONE;
    s_sleep_obeys  = true;
    s_sleep_silent = false;
    s_sleep_woken  = false;
    s_sleep_taken  = 0U;
    fake_time_delay_hook(&sleep_owner_step);
}

TEST_CASE("the display's sleep waits for AO_Display and is true once the glass is as asked",
          "[kode_screen_sleep]")
{
    sleep_fresh();

    TEST_ASSERT_TRUE(kode_display_sleep(true));
    TEST_ASSERT_EQUAL_UINT(1U, s_sleep_taken);
    TEST_ASSERT_TRUE(kode_sys_screen_is_asleep());
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_TRUE(kode_display_sleep(false));
    TEST_ASSERT_EQUAL_UINT(2U, s_sleep_taken);
    TEST_ASSERT_FALSE(kode_sys_screen_is_asleep());
    TEST_ASSERT_LESS_THAN_UINT32(KODE_DISPLAY_SLEEP_BOUND_MS, kode_sys_time_ms());
}

TEST_CASE("a sleep AO_Display refuses is false at once, with the reason", "[kode_screen_sleep]")
{
    sleep_fresh();
    s_sleep_rc    = KODE_TIMEOUT;
    s_sleep_why   = DISPLAY_SLEEP_WHY_RENDERER;
    s_sleep_obeys = false;

    TEST_ASSERT_FALSE(kode_display_sleep(true));
    TEST_ASSERT_EQUAL_STRING("the display did not go to sleep: the renderer did not stop drawing",
                             kode_error());
    TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(KODE_DISPLAY_SLEEP_BOUND_MS, kode_sys_time_ms(),
                                         "a refusal waited out the whole bound");

    s_sleep_rc  = KODE_DENIED;
    s_sleep_why = DISPLAY_SLEEP_WHY_LENT;
    TEST_ASSERT_FALSE(kode_display_sleep(true));
    TEST_ASSERT_EQUAL_STRING("the display did not go to sleep: a screenshot or the mirror is reading it",
                             kode_error());

    s_sleep_why = DISPLAY_SLEEP_WHY_BOARD;
    TEST_ASSERT_FALSE(kode_display_sleep(false));
    TEST_ASSERT_EQUAL_STRING("the display did not wake: the board's rest has it", kode_error());
}

TEST_CASE("a sleep nobody answers is false after its bound, and says how long", "[kode_screen_sleep]")
{
    sleep_fresh();
    s_sleep_silent = true;

    TEST_ASSERT_FALSE(kode_display_sleep(true));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_DISPLAY_SLEEP_BOUND_MS, kode_sys_time_ms());
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, s_sleep_taken, "the request was posted more than once");
    TEST_ASSERT_EQUAL_STRING("the display did not go to sleep in 2000 ms", kode_error());

    fake_time_reset();
    fake_time_delay_hook(&sleep_owner_step);
    TEST_ASSERT_FALSE(kode_display_sleep(false));
    TEST_ASSERT_EQUAL_STRING("the display did not wake in 2000 ms", kode_error());
}

/* An answer that leaves the glass the other way round is some earlier
 * request's: this one's is still to come. */
TEST_CASE("an answer that is not this request's does not end the wait", "[kode_screen_sleep]")
{
    sleep_fresh();
    s_sleep_obeys = false;

    TEST_ASSERT_FALSE(kode_display_sleep(true));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_DISPLAY_SLEEP_BOUND_MS, kode_sys_time_ms());
    TEST_ASSERT_EQUAL_STRING("the display did not go to sleep in 2000 ms", kode_error());
}

/* A wake that comes while the renderer parks answers the sleep no and itself
 * yes in one step; the word keeps only the second. The sleeper hears it at
 * once, not at its bound. */
TEST_CASE("a sleep a later wake undid is false at once", "[kode_screen_sleep]")
{
    sleep_fresh();
    s_sleep_woken = true;

    TEST_ASSERT_FALSE(kode_display_sleep(true));
    TEST_ASSERT_EQUAL_STRING("the display did not go to sleep: a later request undid it", kode_error());
    TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(KODE_DISPLAY_SLEEP_BOUND_MS, kode_sys_time_ms(),
                                         "the sleeper waited out its bound");
}

TEST_CASE("a sleep that cannot be posted says the system is busy", "[kode_screen_sleep]")
{
    sleep_fresh();
    fake_time_delay_hook(NULL);
    bright_pool_exhaust();

    TEST_ASSERT_FALSE(kode_display_sleep(true));
    TEST_ASSERT_EQUAL_UINT32(0U, bright_count());
    TEST_ASSERT_EQUAL_STRING("the display did not go to sleep: the system is busy", kode_error());
    bright_pool_free_all();
}

/* ---- The renderer parked for the display's sleep ---------------------------- */

/** @brief A park's number, any but 0. */
#define TEST_PARK_SEQ  7U

TEST_CASE("the display's call to stop drawing reaches the screen", "[kode_screen]")
{
    static const DisplayParkEvt park = { QEVT_INITIALIZER(DISPLAY_PARK_SIG), TEST_PARK_SEQ };

    screen_case();
    TEST_ASSERT_TRUE(kode_screen_new("Park"));
    TEST_ASSERT_TRUE(seen_wait(1U));

    const uint32_t before = atomic_load(&s_park_n);

    /* Posted, not published, so no other subscriber in this binary hears it. */
    QACTIVE_POST(AO_KodeStandard, &park.super, NULL);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_park_n));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(TEST_PARK_SEQ, atomic_load(&s_park_seq),
                                     "the park's number did not reach the screen");
}

/* ---- The critical cell, over the app's screen ------------------------------- */

TEST_CASE("the critical cell and its end reach the screen", "[kode_screen]")
{
    static const PowerCriticalEvt low  = { QEVT_INITIALIZER(POWER_CRITICAL_SIG), true };
    static const PowerCriticalEvt over = { QEVT_INITIALIZER(POWER_CRITICAL_SIG), false };

    screen_case();
    TEST_ASSERT_TRUE(kode_screen_new("Critical"));
    TEST_ASSERT_TRUE(seen_wait(1U));

    const uint32_t before = atomic_load(&s_crit_n);

    /* Posted, not published, so no other subscriber in this binary hears it. */
    QACTIVE_POST(AO_KodeStandard, &low.super, NULL);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_crit_n));
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_crit), "the screen was not told the cell is critical");

    QACTIVE_POST(AO_KodeStandard, &over.super, NULL);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(before + 2U, atomic_load(&s_crit_n));
    TEST_ASSERT_FALSE_MESSAGE(atomic_load(&s_crit), "the screen was not told it is over");
}

/* ---- Handles that name a kept screen ---------------------------------------- */

TEST_CASE("a node handle gives back its slot, generation and place", "[kode_screen]")
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;
    const uint32_t node = kode_node_make(KODE_SCREENS_MAX - 1U, 0x3FFFU, 31U);

    TEST_ASSERT_TRUE(kode_node_split(node, &slot, &gen, &place));
    TEST_ASSERT_EQUAL_UINT32(KODE_SCREENS_MAX - 1U, slot);
    TEST_ASSERT_EQUAL_UINT32(0x3FFFU, gen);
    TEST_ASSERT_EQUAL_UINT32(31U, place);
}

TEST_CASE("the handle 0 names nothing", "[kode_screen]")
{
    uint32_t slot  = 1U;
    uint32_t gen   = 1U;
    uint32_t place = 1U;

    TEST_ASSERT_FALSE(kode_node_split(0U, &slot, &gen, &place));
    TEST_ASSERT_EQUAL_UINT32(1U, slot);
    TEST_ASSERT_EQUAL_UINT32(1U, gen);
    TEST_ASSERT_EQUAL_UINT32(1U, place);
}

TEST_CASE("a generation past its bits is masked into them", "[kode_screen]")
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;
    const uint32_t node = kode_node_make(2U, KODE_WIDGET_GEN_MASK + 5U, 3U);

    TEST_ASSERT_TRUE(kode_node_split(node, &slot, &gen, &place));
    TEST_ASSERT_EQUAL_UINT32(2U, slot);
    TEST_ASSERT_EQUAL_UINT32(4U, gen);
    TEST_ASSERT_EQUAL_UINT32(3U, place);
}

TEST_CASE("the root place names the screen itself", "[kode_screen]")
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 1U;
    const uint32_t node = kode_node_make(3U, 7U, KODE_NODE_PLACE_ROOT);

    TEST_ASSERT_TRUE(kode_node_split(node, &slot, &gen, &place));
    TEST_ASSERT_EQUAL_UINT32(3U, slot);
    TEST_ASSERT_EQUAL_UINT32(7U, gen);
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PLACE_ROOT, place);
}

/* ---- Several screens kept ------------------------------------------------------ */

/**
 * @brief A case of several screens: one put on the glass by kode_screen_new(),
 *        heard, and every other screen a case before kept let go.
 */
static void screens_case(void)
{
    screen_case();
    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));

    const uint32_t base = atomic_load(&s_shown_slot);

    for ( uint32_t slot = 0U; slot < KODE_SCREENS_MAX; slot++ )
    {
        if ( (slot != base) && (0U != s_slot_gen[slot]) )
        {
            TEST_ASSERT_TRUE(kode_screen_remove(kode_node_make(slot, s_slot_gen[slot], KODE_NODE_PLACE_ROOT)));
            TEST_ASSERT_TRUE(seen_wait(1U));
        }
    }
}

/** @brief Let a screen a case made go, so the next case finds only kode_screen_new()'s. */
static void screen_drop(kode_screen_t s)
{
    TEST_ASSERT_TRUE(kode_screen_remove(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
}

/** @brief The slot a screen's handle names. */
static uint32_t slot_of(kode_node_t n)
{
    uint32_t slot = KODE_SCREENS_MAX;

    TEST_ASSERT_TRUE(kode_node_split(n, &slot, NULL, NULL));
    return slot;
}

TEST_CASE("a screen made is posted and not shown", "[kode_screen]")
{
    screens_case();
    const uint32_t before = atomic_load(&s_req_n);
    const uint32_t shown  = atomic_load(&s_shown_slot);
    const kode_screen_t a = kode_screen_make("A");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, a);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_MAKE, s_last.op);
    TEST_ASSERT_EQUAL_STRING("A", s_last.text);
    TEST_ASSERT_EQUAL_UINT32(slot_of(a), s_last.slot);
    TEST_ASSERT_EQUAL_UINT32(kode_node_make(s_last.slot, (uint32_t)s_last.num[0], KODE_NODE_PLACE_ROOT), a);
    TEST_ASSERT_EQUAL_UINT32(shown, atomic_load(&s_shown_slot));
    TEST_ASSERT_NOT_EQUAL_UINT32(shown, slot_of(a));
    screen_drop(a);
}

TEST_CASE("an add goes to the screen being built, made last or edited", "[kode_screen]")
{
    screens_case();
    const kode_screen_t a = kode_screen_make("A");
    const kode_screen_t b = kode_screen_make("B");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("x"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_TEXT, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(slot_of(b), s_last.slot);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);

    TEST_ASSERT_TRUE(kode_screen_edit(a));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("y"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(slot_of(a), s_last.slot);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    screen_drop(a);
    screen_drop(b);
}

TEST_CASE("a screen shown leaves the one before it kept, its widgets still answering", "[kode_screen]")
{
    screens_case();
    const kode_screen_t a = kode_screen_make("A");
    const kode_widget_t t = kode_screen_add_text("on A");
    const kode_screen_t b = kode_screen_make("B");

    TEST_ASSERT_TRUE(kode_screen_show(a));
    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_TRUE(kode_screen_show(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SHOW, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(slot_of(b), s_last.slot);

    TEST_ASSERT_TRUE(kode_widget_set_text(t, "%s", "still here"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SET, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(slot_of(a), s_last.slot);
    TEST_ASSERT_EQUAL_STRING("still here", s_last.text);

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(a);
    screen_drop(b);
}

TEST_CASE("kode_screen_new() removes the screen it made before, and no screen made", "[kode_screen]")
{
    screens_case();
    TEST_ASSERT_TRUE(kode_screen_new("1"));
    const kode_widget_t one = kode_screen_add_text("one");
    TEST_ASSERT_TRUE(kode_screen_new("2"));
    TEST_ASSERT_TRUE(seen_wait(3U));

    TEST_ASSERT_FALSE(kode_widget_set_text(one, "x"));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());

    const kode_screen_t k  = kode_screen_make("K");
    const kode_widget_t kw = kode_screen_add_text("kept");
    TEST_ASSERT_TRUE(kode_screen_new("3"));
    TEST_ASSERT_TRUE(seen_wait(3U));

    TEST_ASSERT_TRUE(kode_widget_set_text(kw, "%s", "still kept"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(slot_of(k), s_last.slot);
    screen_drop(k);
}

TEST_CASE("the screen on the glass is not removed", "[kode_screen]")
{
    screens_case();
    const kode_screen_t a = kode_screen_make("A");

    TEST_ASSERT_TRUE(kode_screen_show(a));
    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_screen_remove(a));
    TEST_ASSERT_EQUAL_STRING("the screen is on the glass", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(a);
}

TEST_CASE("KODE_SCREENS_MAX screens are kept and the next is refused", "[kode_screen]")
{
    /* kode_screen_new()'s screen is the first of them. */
    screens_case();
    kode_screen_t made[KODE_SCREENS_MAX - 1U];

    for ( uint32_t i = 0U; (KODE_SCREENS_MAX - 1U) > i; i++ )
    {
        made[i] = kode_screen_make(NULL);
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, made[i]);
    }
    TEST_ASSERT_TRUE(seen_wait(KODE_SCREENS_MAX - 1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_make("one more"));
    TEST_ASSERT_EQUAL_STRING("the app keeps at most 16 screens", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* kode_screen_new() takes the place of its own screen: it still fits. */
    TEST_ASSERT_TRUE(kode_screen_new("Again"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    for ( uint32_t i = 0U; (KODE_SCREENS_MAX - 1U) > i; i++ )
    {
        screen_drop(made[i]);
    }
}

TEST_CASE("a removed screen's handle names nothing, also once its slot is taken again", "[kode_screen]")
{
    screens_case();
    const kode_screen_t a = kode_screen_make("A");
    const kode_widget_t w = kode_screen_add_text("on A");

    TEST_ASSERT_TRUE(seen_wait(2U));
    screen_drop(a);
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_screen_show(a));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());
    TEST_ASSERT_FALSE(kode_screen_edit(a));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());
    TEST_ASSERT_FALSE(kode_screen_remove(a));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());
    TEST_ASSERT_FALSE(kode_screen_show(0U));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    const kode_screen_t b = kode_screen_make("B");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(slot_of(a), slot_of(b));
    TEST_ASSERT_NOT_EQUAL_UINT32(a, b);
    TEST_ASSERT_FALSE(kode_screen_show(a));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text(w, "x"));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    /* A widget is no screen. */
    const kode_widget_t on_b = kode_screen_add_text("on B");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_screen_show(on_b));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());
    screen_drop(b);
}

TEST_CASE("an add when the screen being built was removed fails", "[kode_screen]")
{
    screens_case();
    const kode_screen_t a = kode_screen_make("A");
    const kode_screen_t b = kode_screen_make("B");

    TEST_ASSERT_TRUE(kode_screen_show(a));
    TEST_ASSERT_TRUE(seen_wait(3U));
    screen_drop(b);
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_text("x"));
    TEST_ASSERT_EQUAL_STRING("no screen is being built", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_button("Go"));
    TEST_ASSERT_EQUAL_STRING("no screen is being built", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(10U, 10U));
    TEST_ASSERT_EQUAL_STRING("no screen is being built", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    TEST_ASSERT_TRUE(kode_screen_edit(a));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("x"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(slot_of(a), s_last.slot);
    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(a);
}

TEST_CASE("a finger resting on a button while another screen is shown taps nothing", "[kode_screen]")
{
    screens_case();
    const kode_screen_t a  = kode_screen_make("A");
    const kode_widget_t go = kode_screen_add_button("Go");
    const kode_screen_t b  = kode_screen_make("B");
    const kode_widget_t on = kode_screen_add_button("On");

    TEST_ASSERT_TRUE(kode_screen_show(a));
    TEST_ASSERT_TRUE(seen_wait(5U));

    /* The finger lands on Go while A is on the glass; B goes on the glass
     * before it lifts, and LVGL still sends the release to Go: the click
     * names A, which the table no longer shows. */
    const uint32_t a_slot = atomic_load(&s_shown_slot);
    const uint32_t a_gen  = atomic_load(&s_shown_gen);

    TEST_ASSERT_EQUAL_UINT32(slot_of(a), a_slot);
    TEST_ASSERT_TRUE(kode_screen_show(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    fake_click(a_slot, a_gen, 0U);
    TEST_ASSERT_FALSE(kode_widget_was_pressed(go));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_FALSE(kode_widget_was_pressed(on));

    /* A tap on B's button, and back on A one on Go, count. */
    click(0U);
    TEST_ASSERT_TRUE(kode_widget_was_pressed(on));
    TEST_ASSERT_TRUE(kode_screen_show(a));
    TEST_ASSERT_TRUE(seen_wait(1U));
    click(0U);
    TEST_ASSERT_TRUE(kode_widget_was_pressed(go));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(a);
    screen_drop(b);
}

/* ---- Nodes: visible, layer, remove -------------------------------------------- */

/** @brief The property and value of the last node request the fake was handed. */
#define NODE_PROP (s_last.num[0])

TEST_CASE("a hidden widget leaves the look's count, a shown one comes back", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");
    const kode_widget_t b = kode_screen_add_text("b");
    const kode_widget_t c = kode_screen_add_text("c");
    const kode_widget_t d = kode_screen_add_text("d");

    TEST_ASSERT_TRUE(seen_wait(5U));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, a + c + d);
    TEST_ASSERT_TRUE(kode_node_set_visible(b, false));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_NODE, s_last.op);
    TEST_ASSERT_EQUAL_INT32(KODE_NODE_PROP_VISIBLE, NODE_PROP);
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[1]);

    /* Four widgets are rows; three are big lines. */
    const uint8_t flags[4] = { 0U, KODE_LOOK_WIDGET_HIDDEN, 0U, 0U };
    const uint8_t shown[4] = { 0U, 0U, 0U, 0U };

    TEST_ASSERT_EQUAL_INT(KODE_LOOK_MANY, kode_look_mode_of(shown, 4U));
    TEST_ASSERT_EQUAL_INT(KODE_LOOK_FEW, kode_look_mode_of(flags, 4U));
    TEST_ASSERT_TRUE(kode_node_set_visible(b, true));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(1, s_last.num[1]);
    screen_drop(s);
}

TEST_CASE("the look counts neither hidden nor removed widgets, and pixels only when seen", "[kode_screen]")
{
    const uint8_t gone[3]   = { KODE_LOOK_WIDGET_GONE, KODE_LOOK_WIDGET_HIDDEN, 0U };
    const uint8_t pixels[2] = { KODE_LOOK_WIDGET_PIXELS, 0U };
    const uint8_t seen[2]   = { KODE_LOOK_WIDGET_PIXELS | KODE_LOOK_WIDGET_HIDDEN, 0U };

    TEST_ASSERT_EQUAL_INT(KODE_LOOK_ONE, kode_look_mode_of(gone, 3U));
    TEST_ASSERT_EQUAL_INT(KODE_LOOK_PLAIN, kode_look_mode_of(pixels, 2U));
    TEST_ASSERT_EQUAL_INT(KODE_LOOK_ONE, kode_look_mode_of(seen, 2U));
    TEST_ASSERT_EQUAL_INT(KODE_LOOK_ONE, kode_look_mode_of(gone, 0U));
}

TEST_CASE("the layout order is by layer, then by place, without the hidden and the removed", "[kode_screen]")
{
    const int32_t layer[5] = { 5, 0, 5, -1, 0 };
    const uint8_t flags[5] = { 0U, 0U, 0U, 0U, KODE_LOOK_WIDGET_HIDDEN };
    uint8_t       order[5] = { 9U, 9U, 9U, 9U, 9U };

    TEST_ASSERT_EQUAL_UINT32(4U, kode_look_order(layer, flags, 5U, order));
    TEST_ASSERT_EQUAL_UINT8(3U, order[0]);
    TEST_ASSERT_EQUAL_UINT8(1U, order[1]);
    TEST_ASSERT_EQUAL_UINT8(0U, order[2]);
    TEST_ASSERT_EQUAL_UINT8(2U, order[3]);
}

TEST_CASE("a layer is posted as a node request", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_node_set_layer(a, -7));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_NODE, s_last.op);
    TEST_ASSERT_EQUAL_INT32(KODE_NODE_PROP_LAYER, NODE_PROP);
    TEST_ASSERT_EQUAL_INT32(-7, s_last.num[1]);
    TEST_ASSERT_EQUAL_UINT32(slot_of(s), s_last.slot);
    screen_drop(s);
}

TEST_CASE("a removed widget's handle is stale, the others keep theirs, its place is not reused", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");
    const kode_widget_t b = kode_screen_add_button("go");
    const kode_widget_t c = kode_screen_add_text("c");

    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_TRUE(kode_node_remove(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(KODE_NODE_PROP_REMOVE, NODE_PROP);
    TEST_ASSERT_EQUAL_UINT32(1U, s_last.widget);

    TEST_ASSERT_FALSE(kode_widget_set_text(b, "x"));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_visible(b, false));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_layer(b, 1));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_remove(b));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_widget_was_pressed(b));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());

    TEST_ASSERT_TRUE(kode_widget_set_text(a, "still"));
    TEST_ASSERT_TRUE(kode_widget_set_text(c, "here"));
    TEST_ASSERT_TRUE(seen_wait(2U));

    /* The place is not reused: the next widget stands after the last one. */
    const kode_widget_t d = kode_screen_add_text("d");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_EQUAL_UINT32(b, d);
    TEST_ASSERT_EQUAL_UINT32(3U, s_last.widget);

    /* The button's name is free again. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_button("go"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a node call on a screen, a foreign or a null handle is refused", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("a"));

    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_node_set_layer(s, 1));
    TEST_ASSERT_EQUAL_STRING("a screen has no layer", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_visible(s, false));
    TEST_ASSERT_EQUAL_STRING("a screen has no visibility", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_layer(0U, 1));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_visible(kode_node_make(slot_of(s), 0x3FFFFEU, 1U), true));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_layer(kode_node_make(slot_of(s), 0x3FFFFFU, 40U), 1));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("kode_node_remove() of a screen removes it, and refuses the one on the glass", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_node_remove(s));
    TEST_ASSERT_EQUAL_STRING("the screen is on the glass", kode_error());
    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_remove(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_REMOVE, s_last.op);
    TEST_ASSERT_FALSE(kode_node_remove(s));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());
}

/* ---- Nodes: placed by hand ----------------------------------------------------- */

TEST_CASE("a placed widget is not counted by the look", "[kode_screen]")
{
    const uint8_t laid[4]   = { 0U, 0U, 0U, 0U };
    const uint8_t placed[4] = { 0U, 0U, KODE_LOOK_WIDGET_PLACED, 0U };
    const uint8_t pix[2]    = { KODE_LOOK_WIDGET_PIXELS | KODE_LOOK_WIDGET_PLACED, 0U };

    TEST_ASSERT_EQUAL_INT(KODE_LOOK_MANY, kode_look_mode_of(laid, 4U));
    TEST_ASSERT_EQUAL_INT(KODE_LOOK_FEW, kode_look_mode_of(placed, 4U));
    TEST_ASSERT_EQUAL_INT(KODE_LOOK_ONE, kode_look_mode_of(pix, 2U));
}

TEST_CASE("a widget posted a position leaves the layout", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_node_set_position(a, 10.4f, -20.6f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_NODE, s_last.op);
    TEST_ASSERT_EQUAL_INT32(KODE_NODE_PROP_POSITION, NODE_PROP);
    TEST_ASSERT_EQUAL_INT32(10, s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(-21, s_last.num[2]);
    TEST_ASSERT_EQUAL_FLOAT(10.4f, kode_node_get_x(a));
    TEST_ASSERT_EQUAL_FLOAT(-20.6f, kode_node_get_y(a));
    TEST_ASSERT_TRUE(kode_node_set_size(a, 120.0f, 40.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(KODE_NODE_PROP_SIZE, NODE_PROP);
    TEST_ASSERT_EQUAL_INT32(120, s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(40, s_last.num[2]);
    screen_drop(s);
}

TEST_CASE("move adds fractions on the app's side and posts rounded pixels", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_node_set_position(a, 0.0f, 0.0f));
    for ( uint32_t i = 0U; i < 10U; i++ )
    {
        TEST_ASSERT_TRUE(kode_node_move(a, 0.25f, 0.0f));
    }
    TEST_ASSERT_TRUE(seen_wait(11U));
    TEST_ASSERT_EQUAL_FLOAT(2.5f, kode_node_get_x(a));
    TEST_ASSERT_EQUAL_INT32(3, s_last.num[1]);
    screen_drop(s);
}

TEST_CASE("a placed canvas is any size up to the glass, on a screen with a title", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_canvas_t c = kode_screen_add_canvas(KODE_CANVAS_WIDTH_MAX - 20U, KODE_CANVAS_HEIGHT_MAX - 40U);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, c);
    TEST_ASSERT_TRUE(kode_node_set_position(c, 0.0f, 0.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_INT32(KODE_NODE_PROP_POSITION, NODE_PROP);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_canvas(KODE_CANVAS_WIDTH_MAX + 1U, 1U));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_canvas(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    screen_drop(s);
}

TEST_CASE("the position of a laid-out widget is 0, and move and size are refused", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_x(a));
    TEST_ASSERT_EQUAL_STRING("this widget is laid out", kode_error());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_y(a));
    TEST_ASSERT_FALSE(kode_node_move(a, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("this widget is laid out", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size(a, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL_STRING("this widget is laid out", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a screen has no position, and a foreign handle or NaN is refused", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_FALSE(kode_node_set_position(s, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a screen has no position", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_position(0U, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_position(a, NAN, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a position is a number", kode_error());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_x(s));
    screen_drop(s);
}

TEST_CASE("position and size refusals leave nothing posted", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_node_set_position(a, 0.0f, 0.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_node_set_position(a, 4097.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("a position is within 4096 pixels of the corner", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_position(a, 0.0f, -4097.0f));
    TEST_ASSERT_FALSE(kode_node_move(a, 5000.0f, 0.0f));
    TEST_ASSERT_FALSE(kode_node_set_size(a, 0.0f, 10.0f));
    TEST_ASSERT_EQUAL_STRING("a size is a number from 1 to 4096", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size(a, 10.0f, 0.0f));
    TEST_ASSERT_FALSE(kode_node_set_size(a, NAN, 10.0f));
    TEST_ASSERT_EQUAL_STRING("a size is a number from 1 to 4096", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size(a, 4097.0f, 10.0f));
    TEST_ASSERT_FALSE(kode_node_set_size(s, 10.0f, 10.0f));
    TEST_ASSERT_EQUAL_STRING("a screen has no size", kode_error());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_y(s));
    TEST_ASSERT_EQUAL_STRING("a screen has no position", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_x(a));
    screen_drop(s);
}

/* ---- Signals ------------------------------------------------------------------- */

/** @brief Calls the signal cases can record. */
#define SIG_MAX 64U

/** @brief Who the barrier listener is in a record. */
#define SIG_BARRIER 99

/** @brief Buttons connected in the case that fills no listener's place. */
#define SIG_CONNECTED 20U

/** @brief The event names the full-table case registers its listeners under. */
static const char *const SIG_NAMES[] = {
    KODE_EVENT_NODE_PRESSED, KODE_EVENT_NODE_CHANGED, KODE_EVENT_NODE_SELECTED,
    KODE_EVENT_SCREEN_SHOWN, KODE_EVENT_SCREEN_HIDDEN, KODE_EVENT_BUTTON_UP_PRESSED,
    KODE_EVENT_BUTTON_DOWN_PRESSED, KODE_EVENT_BUTTON_LEFT_PRESSED,
};

/** @brief How many names SIG_NAMES holds. */
#define SIG_NAMES_N (sizeof(SIG_NAMES) / sizeof(SIG_NAMES[0]))

/** @brief What a signal's listener saw. */
typedef struct {
    int      who;                        /**< Which listener function. */
    char     name[KODE_EVENT_NAME_MAX];  /**< The event's name.        */
    uint32_t node;                       /**< The node that sent it.   */
    int32_t  value;                      /**< The signal's number.     */
    int16_t  x;                          /**< The event's x.           */
    int16_t  y;                          /**< The event's y.           */
} sig_rec_t;

static sig_rec_t         s_sig[SIG_MAX];  /**< What the listeners saw, in order.     */
static _Atomic uint32_t  s_sig_n;         /**< How many records.                     */
static SemaphoreHandle_t s_sig_given;     /**< Given once per call.                  */
static atomic_bool       s_removed_ok;    /**< What the removing listener's remove answered. */
static atomic_bool       s_shown_ok;      /**< What its show answered.               */
static _Atomic uint32_t  s_other;         /**< The screen the removing listener shows. */

/** @brief Record one call and tell the case. */
static void sig_record(int who, const kode_event_t *e)
{
    const uint32_t i = atomic_load(&s_sig_n);

    if ( SIG_MAX > i )
    {
        s_sig[i].who = who;
        (void)snprintf(s_sig[i].name, sizeof(s_sig[i].name), "%s", e->name);
        s_sig[i].node  = e->node;
        s_sig[i].value = e->value;
        s_sig[i].x     = e->x;
        s_sig[i].y     = e->y;
    }
    atomic_store(&s_sig_n, i + 1U);
    (void)xSemaphoreGive(s_sig_given);
}

static void sig_a(const kode_event_t *e) { sig_record(1, e); }
static void sig_b(const kode_event_t *e) { sig_record(2, e); }
static void sig_c(const kode_event_t *e) { sig_record(3, e); }
static void sig_d(const kode_event_t *e) { sig_record(4, e); }
static void sig_named(const kode_event_t *e) { sig_record(5, e); }
static void sig_barrier(const kode_event_t *e) { sig_record(SIG_BARRIER, e); }

/** @brief A listener that takes its own node off its screen and puts another on the glass. */
static void sig_remover(const kode_event_t *e)
{
    atomic_store(&s_removed_ok, kode_node_remove(e->node));
    atomic_store(&s_shown_ok, kode_screen_show(atomic_load(&s_other)));
    sig_record(6, e);
}

/** @brief Forget what was recorded. */
static void sig_reset(void)
{
    if ( NULL == s_sig_given )
    {
        s_sig_given = xSemaphoreCreateCounting(SIG_MAX, 0U);
    }
    while ( xSemaphoreTake(s_sig_given, 0U) == pdTRUE )
    {
    }
    atomic_store(&s_sig_n, 0U);
}

/** @brief Wait for @p n more calls. */
static bool sig_wait(uint32_t n)
{
    bool ok = true;

    for ( uint32_t i = 0U; (i < n) && ok; i++ )
    {
        ok = (xSemaphoreTake(s_sig_given, pdMS_TO_TICKS(TEST_WAIT_MS)) == pdTRUE);
    }
    return ok;
}

/**
 * @brief Wait until every event pushed so far has been delivered: one last
 *        event goes behind them, and its listener is the last call.
 */
static void sig_settle(void)
{
    TEST_ASSERT_TRUE(kode_event_add_listener(KODE_EVENT_BATTERY_LOW, &sig_barrier));
    const uint32_t before = atomic_load(&s_sig_n);
    bool           seen   = false;

    kode_event_push(KODE_EVENT_BATTERY_LOW, NULL, 0, NULL);
    while ( !seen && sig_wait(1U) )
    {
        const uint32_t n = atomic_load(&s_sig_n);

        seen = (n > before) && (SIG_BARRIER == s_sig[n - 1U].who);
    }
    TEST_ASSERT_TRUE(seen);
    atomic_store(&s_sig_n, atomic_load(&s_sig_n) - 1U);
    TEST_ASSERT_TRUE(kode_event_remove_listener(KODE_EVENT_BATTERY_LOW, &sig_barrier));
}

/** @brief A case of signals: several screens, and nothing recorded. */
static void signals_case(void)
{
    screens_case();
    sig_reset();
}

TEST_CASE("a tap on a button calls the listener connected to it once, with its node", "[kode_screen]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_button("A");
    const kode_widget_t b = kode_screen_add_button("B");

    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_TRUE(kode_node_connect(a, KODE_EVENT_NODE_PRESSED, &sig_a));
    TEST_ASSERT_TRUE(kode_node_connect(b, "Node_Pressed", &sig_b));

    click(1U);
    TEST_ASSERT_TRUE(sig_wait(1U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT(2, s_sig[0].who);
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_PRESSED, s_sig[0].name);
    TEST_ASSERT_EQUAL_UINT32(b, s_sig[0].node);
    TEST_ASSERT_EQUAL_INT16(0, s_sig[0].x);
    TEST_ASSERT_EQUAL_INT16(0, s_sig[0].y);

    /* The signal is a second way to hear the tap: the count is still there. */
    TEST_ASSERT_TRUE(kode_widget_was_pressed(b));
    TEST_ASSERT_FALSE(kode_widget_was_pressed(a));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a listener of a signal's event hears every node", "[kode_screen]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_button("A");
    const kode_widget_t b = kode_screen_add_button("B");

    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_TRUE(kode_event_add_listener(KODE_EVENT_NODE_PRESSED, &sig_named));
    TEST_ASSERT_TRUE(kode_node_connect(b, KODE_EVENT_NODE_PRESSED, &sig_b));

    click(0U);
    click(1U);
    TEST_ASSERT_TRUE(sig_wait(3U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(3U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT(5, s_sig[0].who);
    TEST_ASSERT_EQUAL_UINT32(a, s_sig[0].node);
    /* The named listeners first, then the node's own. */
    TEST_ASSERT_EQUAL_INT(5, s_sig[1].who);
    TEST_ASSERT_EQUAL_UINT32(b, s_sig[1].node);
    TEST_ASSERT_EQUAL_INT(2, s_sig[2].who);
    TEST_ASSERT_EQUAL_UINT32(b, s_sig[2].node);

    TEST_ASSERT_TRUE(kode_event_remove_listener(KODE_EVENT_NODE_PRESSED, &sig_named));
    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

/** @brief What a second task does while this one waits: tap the button at place 1. */
static void tap_while_waiting(void)
{
    click(1U);
}

TEST_CASE("kode_event_wait() takes a signal by its event's name, with the node", "[kode_screen]")
{
    kode_event_t out = { NULL, NULL, -1, NULL, -1, -1, 0U };

    signals_case();
    const kode_screen_t s = kode_screen_make("S");
    (void)kode_screen_add_button("A");
    const kode_widget_t b = kode_screen_add_button("B");

    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(4U));

    fake_sem_wait_hook(&tap_while_waiting);
    const bool got = kode_event_wait(KODE_EVENT_NODE_PRESSED, TEST_WAIT_MS, &out);
    fake_sem_wait_hook(NULL);

    TEST_ASSERT_TRUE(got);
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_PRESSED, out.name);
    TEST_ASSERT_EQUAL_UINT32(b, out.node);

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("twenty connections take no place of the listeners' table", "[kode_screen]")
{
    static const kode_listener_t fns[] = { &sig_a, &sig_b, &sig_c, &sig_d };
    kode_widget_t buttons[SIG_CONNECTED];
    char          label[KODE_BUTTON_LABEL_MAX];

    signals_case();
    const kode_screen_t s = kode_screen_make("S");

    for ( uint32_t i = 0U; SIG_CONNECTED > i; i++ )
    {
        (void)snprintf(label, sizeof(label), "b%" PRIu32, i);
        buttons[i] = kode_screen_add_button(label);
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, buttons[i]);
    }
    TEST_ASSERT_TRUE(seen_wait(1U + SIG_CONNECTED));
    for ( uint32_t i = 0U; SIG_CONNECTED > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_node_connect(buttons[i], KODE_EVENT_NODE_PRESSED, &sig_a));
    }

    _Static_assert((SIG_NAMES_N * (sizeof(fns) / sizeof(fns[0]))) == KODE_LISTENERS_MAX,
                   "the case fills the table with distinct pairs");
    for ( uint32_t i = 0U; KODE_LISTENERS_MAX > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_event_add_listener(SIG_NAMES[i % SIG_NAMES_N], fns[i / SIG_NAMES_N]));
    }
    for ( uint32_t i = 0U; KODE_LISTENERS_MAX > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_event_remove_listener(SIG_NAMES[i % SIG_NAMES_N], fns[i / SIG_NAMES_N]));
    }
    screen_drop(s);
}

TEST_CASE("a screen shown over another: the one it covers is hidden, then it is shown", "[kode_screen]")
{
    signals_case();
    const kode_screen_t a = kode_screen_make("A");
    const kode_screen_t b = kode_screen_make("B");

    TEST_ASSERT_TRUE(kode_screen_show(a));
    TEST_ASSERT_TRUE(seen_wait(3U));
    sig_settle();
    sig_reset();
    TEST_ASSERT_TRUE(kode_event_add_listener(KODE_EVENT_SCREEN_HIDDEN, &sig_named));
    TEST_ASSERT_TRUE(kode_event_add_listener(KODE_EVENT_SCREEN_SHOWN, &sig_named));
    TEST_ASSERT_TRUE(kode_node_connect(a, KODE_EVENT_SCREEN_HIDDEN, &sig_a));
    TEST_ASSERT_TRUE(kode_node_connect(b, KODE_EVENT_SCREEN_SHOWN, &sig_b));

    TEST_ASSERT_TRUE(kode_screen_show(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(sig_wait(4U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(4U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_SCREEN_HIDDEN, s_sig[0].name);
    TEST_ASSERT_EQUAL_INT(5, s_sig[0].who);
    TEST_ASSERT_EQUAL_UINT32(a, s_sig[0].node);
    TEST_ASSERT_EQUAL_INT(1, s_sig[1].who);
    TEST_ASSERT_EQUAL_UINT32(a, s_sig[1].node);
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_SCREEN_SHOWN, s_sig[2].name);
    TEST_ASSERT_EQUAL_INT(5, s_sig[2].who);
    TEST_ASSERT_EQUAL_UINT32(b, s_sig[2].node);
    TEST_ASSERT_EQUAL_INT(2, s_sig[3].who);
    TEST_ASSERT_EQUAL_UINT32(b, s_sig[3].node);

    TEST_ASSERT_TRUE(kode_event_remove_listener(KODE_EVENT_SCREEN_HIDDEN, &sig_named));
    TEST_ASSERT_TRUE(kode_event_remove_listener(KODE_EVENT_SCREEN_SHOWN, &sig_named));
    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(a);
    screen_drop(b);
}

TEST_CASE("a listener may remove its own node: no later call reaches it", "[kode_screen]")
{
    signals_case();
    const kode_screen_t other = kode_screen_make("Other");
    const kode_screen_t s     = kode_screen_make("S");
    const kode_widget_t x     = kode_screen_add_button("X");

    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(4U));
    /* The show's own screen_shown is delivered before s is connected. */
    sig_settle();
    sig_reset();
    atomic_store(&s_other, other);
    atomic_store(&s_removed_ok, false);
    atomic_store(&s_shown_ok, false);
    TEST_ASSERT_TRUE(kode_node_connect(x, KODE_EVENT_NODE_PRESSED, &sig_remover));
    TEST_ASSERT_TRUE(kode_node_connect(s, KODE_EVENT_SCREEN_SHOWN, &sig_a));

    /* Two taps queued: the first call removes the node, the second finds it gone. */
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_PRESSED, x, 0));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_PRESSED, x, 0));
    TEST_ASSERT_TRUE(sig_wait(1U));
    TEST_ASSERT_TRUE(seen_wait(2U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT(6, s_sig[0].who);
    TEST_ASSERT_TRUE(atomic_load(&s_removed_ok));
    TEST_ASSERT_TRUE(atomic_load(&s_shown_ok));
    TEST_ASSERT_EQUAL_UINT32(slot_of(other), atomic_load(&s_shown_slot));

    /* A screen removed takes its connections with it. */
    screen_drop(s);
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_SCREEN_SHOWN, s, 0));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(other);
}

TEST_CASE("a disconnected signal is not called, and a connection is refused what it cannot take", "[kode_screen]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t b = kode_screen_add_button("B");

    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(3U));

    TEST_ASSERT_TRUE(kode_node_connect(b, KODE_EVENT_NODE_PRESSED, &sig_a));
    /* One listener per signal of a node: the second takes the first's place. */
    TEST_ASSERT_TRUE(kode_node_connect(b, KODE_EVENT_NODE_PRESSED, &sig_b));
    click(0U);
    TEST_ASSERT_TRUE(sig_wait(1U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT(2, s_sig[0].who);

    TEST_ASSERT_TRUE(kode_node_disconnect(b, "NODE_PRESSED"));
    click(0U);
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_FALSE(kode_node_disconnect(b, KODE_EVENT_NODE_PRESSED));
    TEST_ASSERT_EQUAL_STRING("no listener is connected to 'node_pressed' of this node", kode_error());

    TEST_ASSERT_FALSE(kode_node_connect(b, KODE_EVENT_NODE_PRESSED, NULL));
    TEST_ASSERT_EQUAL_STRING("listener is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(b, NULL, &sig_a));
    TEST_ASSERT_EQUAL_STRING("signal is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(b, "node_tapped", &sig_a));
    TEST_ASSERT_EQUAL_STRING("unknown signal 'node_tapped'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(b, KODE_EVENT_SCREEN_SHOWN, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a widget does not send 'screen_shown'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(s, KODE_EVENT_NODE_PRESSED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a screen does not send 'node_pressed'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(0U, KODE_EVENT_NODE_PRESSED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_disconnect(kode_node_make(slot_of(s), 0x3FFFFEU, KODE_NODE_PLACE_ROOT),
                                           KODE_EVENT_SCREEN_SHOWN));
    TEST_ASSERT_EQUAL_STRING("no such screen", kode_error());

    /* A removed widget's connection goes with it. */
    TEST_ASSERT_TRUE(kode_node_connect(b, KODE_EVENT_NODE_PRESSED, &sig_a));
    TEST_ASSERT_TRUE(kode_node_remove(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_PRESSED, b, 0));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_FALSE(kode_node_connect(b, KODE_EVENT_NODE_PRESSED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

/* ---- The wait for the next frame ----------------------------------------------- */

/** @brief The panel's refresh, Hz, as the board's makers give it. */
#define PANEL_HZ 59.4f

/** @brief Microseconds in a second. */
#define US_PER_S 1000000.0f

/** @brief How far a frame's time may be from the one expected, s. */
#define FRAME_TOL_S 0.001f

/** @brief How long a case watches for a post that must not come, ms. */
#define FRAME_QUIET_MS 20U

/** @brief Screens the full-block case fills with widgets. */
#define FULL_SCREENS 4U

/** @brief Properties the full-block case changes on each widget: visibility, layer, position, colour. */
#define FULL_PROPS 4U

_Static_assert((FULL_SCREENS * KODE_WIDGETS_MAX * FULL_PROPS) == KODE_FRAME_CHANGES_MAX,
               "the full-block case notes exactly a block's worth before the next");

/** @brief Watch for a while: the fake is handed nothing more than @p before requests in all. */
static void frame_quiet(uint32_t before)
{
    vTaskDelay(pdMS_TO_TICKS(FRAME_QUIET_MS));
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
}

/** @brief Wait for a frame and see the fake handed its request, with the waiter in it. */
static float frame_wait(void)
{
    const float dt = kode_screen_wait_frame();

    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_FRAME, s_last.op);
    TEST_ASSERT_LESS_THAN_UINT32(KODE_WAIT_SLOTS, (uint32_t)s_last.num[3] & KODE_WAIT_SLOT_MASK);
    return dt;
}

/** @brief The text a change of the last frame carries. */
static const char *frame_text(uint32_t i)
{
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_TEXT, s_frame.change[i].prop);
    TEST_ASSERT_LESS_THAN_UINT32(KODE_FRAME_TEXTS_MAX, s_frame.change[i].text);
    return s_frame.text[s_frame.change[i].text];
}

TEST_CASE("an app that never waits for a frame posts each change by itself", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t t = kode_screen_add_text("t");

    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    for ( uint32_t i = 0U; 3U > i; i++ )
    {
        char want[WANT_MAX];

        (void)snprintf(want, sizeof(want), "%" PRIu32, i);
        TEST_ASSERT_TRUE(kode_widget_set_text(t, "%s", want));
        TEST_ASSERT_TRUE(seen_wait(1U));
        TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SET, s_last.op);
        TEST_ASSERT_EQUAL_STRING(want, s_last.text);
    }
    TEST_ASSERT_EQUAL_UINT32(before + 3U, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a frame waited for carries the time it was handed, for the screen's cost line", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");

    TEST_ASSERT_TRUE(seen_wait(1U));

    const uint32_t before = (uint32_t)khal_time_us();

    (void)frame_wait();

    const uint32_t after  = (uint32_t)khal_time_us();
    const uint32_t handed = (uint32_t)s_last.num[0];

    TEST_ASSERT_TRUE((handed - before) <= (after - before));
    screen_drop(s);
}

TEST_CASE("after a first wait the changes of a frame travel together at the next", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");
    const kode_widget_t b = kode_screen_add_text("b");

    TEST_ASSERT_TRUE(seen_wait(3U));
    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(0U, s_frame.count);

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_widget_set_text(a, "%s", "one"));
    TEST_ASSERT_TRUE(kode_widget_set_color(b, KODE_RED));
    TEST_ASSERT_TRUE(kode_node_set_layer(a, 3));
    frame_quiet(before);

    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
    TEST_ASSERT_EQUAL_UINT32(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT32(a, s_frame.change[0].node);
    TEST_ASSERT_EQUAL_STRING("one", frame_text(0U));
    TEST_ASSERT_EQUAL_UINT32(b, s_frame.change[1].node);
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_COLOR, s_frame.change[1].prop);
    TEST_ASSERT_EQUAL_INT32((int32_t)(KODE_RED & KODE_TEXT_RGB_MASK), s_frame.change[1].a);
    TEST_ASSERT_EQUAL_UINT32(a, s_frame.change[2].node);
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_LAYER, s_frame.change[2].prop);
    TEST_ASSERT_EQUAL_INT32(3, s_frame.change[2].a);
    screen_drop(s);
}

TEST_CASE("a property changed twice in a frame keeps the last", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();
    TEST_ASSERT_TRUE(kode_widget_set_text(a, "%s", "first"));
    TEST_ASSERT_TRUE(kode_node_set_layer(a, 1));
    TEST_ASSERT_TRUE(kode_widget_set_text(a, "%s", "last"));
    TEST_ASSERT_TRUE(kode_node_set_layer(a, 2));
    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(2U, s_frame.count);
    TEST_ASSERT_EQUAL_STRING("last", frame_text(0U));
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_LAYER, s_frame.change[1].prop);
    TEST_ASSERT_EQUAL_INT32(2, s_frame.change[1].a);
    screen_drop(s);
}

/**
 * @brief Note one of the full-block case's changes.
 * @param w The widgets, screen by screen.
 * @param n The change's number: the property, then the screen, then the widget.
 */
static void full_change(kode_widget_t w[FULL_SCREENS][KODE_WIDGETS_MAX], uint32_t n)
{
    const uint32_t per  = FULL_SCREENS * KODE_WIDGETS_MAX;
    const uint32_t prop = n / per;
    const uint32_t s    = (n % per) / KODE_WIDGETS_MAX;
    const uint32_t i    = n % KODE_WIDGETS_MAX;

    if ( 0U == prop )
    {
        TEST_ASSERT_TRUE(kode_node_set_visible(w[s][i], true));
    }
    else if ( 1U == prop )
    {
        TEST_ASSERT_TRUE(kode_node_set_layer(w[s][i], 1));
    }
    else if ( 2U == prop )
    {
        TEST_ASSERT_TRUE(kode_node_set_position(w[s][i], 1.0f, 1.0f));
    }
    else
    {
        TEST_ASSERT_TRUE(kode_widget_set_color(w[s][i], KODE_RED));
    }
}

TEST_CASE("a change past a full block hands the block over first", "[kode_frame]")
{
    static kode_widget_t w[FULL_SCREENS][KODE_WIDGETS_MAX];
    kode_screen_t        sc[FULL_SCREENS];

    screens_case();
    for ( uint32_t s = 0U; FULL_SCREENS > s; s++ )
    {
        sc[s] = kode_screen_make("S");
        for ( uint32_t i = 0U; KODE_WIDGETS_MAX > i; i++ )
        {
            w[s][i] = kode_screen_add_text("w");
        }
        TEST_ASSERT_TRUE(seen_wait(1U + KODE_WIDGETS_MAX));
    }
    (void)frame_wait();

    const uint32_t before = atomic_load(&s_req_n);

    for ( uint32_t n = 0U; KODE_FRAME_CHANGES_MAX > n; n++ )
    {
        full_change(w, n);
    }
    frame_quiet(before);

    /* Change 513: the full block goes first, with no waiter, and this one starts the next. */
    TEST_ASSERT_TRUE(kode_node_set_size(w[0][0], 10.0f, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_FRAME, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(KODE_FRAME_CHANGES_MAX, s_frame.count);
    TEST_ASSERT_EQUAL_UINT32(KODE_WAIT_NONE, (uint32_t)s_last.num[3] & KODE_WAIT_SLOT_MASK);
    TEST_ASSERT_EQUAL_UINT32(w[FULL_SCREENS - 1U][KODE_WIDGETS_MAX - 1U],
                             s_frame.change[KODE_FRAME_CHANGES_MAX - 1U].node);

    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(before + 2U, atomic_load(&s_req_n));
    TEST_ASSERT_EQUAL_UINT32(1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_SIZE, s_frame.change[0].prop);
    TEST_ASSERT_EQUAL_INT32(10, s_frame.change[0].a);
    for ( uint32_t s = 0U; FULL_SCREENS > s; s++ )
    {
        screen_drop(sc[s]);
    }
}

static SemaphoreHandle_t s_noted;          /**< Given by the noting task on return. */
static kode_widget_t     s_note_widget;    /**< The widget it changes.              */
static atomic_bool       s_note_ok;        /**< What its change answered.           */

/** @brief A task that changes a widget and never waits for a frame, as a listener does. */
static void note_task(void *arg)
{
    (void)arg;
    atomic_store(&s_note_ok, kode_widget_set_text(s_note_widget, "%s", "late"));
    (void)xSemaphoreGive(s_noted);
}

TEST_CASE("a change from a task that is not the waiter goes at once", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");

    s_note_widget = kode_screen_add_text("t");
    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();
    if ( NULL == s_noted )
    {
        s_noted = xSemaphoreCreateBinary();
    }
    TEST_ASSERT_EQUAL(KODE_OK, khal_task_start(&note_task, "t_note", TEST_STACK_BYTES, TEST_PRIO, NULL));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_noted, pdMS_TO_TICKS(TEST_WAIT_MS)));
    TEST_ASSERT_TRUE(atomic_load(&s_note_ok));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_FRAME, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(KODE_WAIT_NONE, (uint32_t)s_last.num[3] & KODE_WAIT_SLOT_MASK);
    TEST_ASSERT_EQUAL_UINT32(1U, s_frame.count);
    TEST_ASSERT_EQUAL_STRING("late", frame_text(0U));
    screen_drop(s);
}

TEST_CASE("a change the waiter makes KODE_FRAME_HOLD_MS after its last wait goes at once; sooner, it waits",
          "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();

    const uint32_t before = atomic_load(&s_req_n);

    fake_time_advance_ms(KODE_FRAME_HOLD_MS - 1U);
    TEST_ASSERT_TRUE(kode_widget_set_text(a, "%s", "held"));
    frame_quiet(before);

    /* The bound passed: this change hands the held one over with it, now. */
    fake_time_advance_ms(1U);
    TEST_ASSERT_TRUE(kode_node_set_layer(a, 2));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_FRAME, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(KODE_WAIT_NONE, (uint32_t)s_last.num[3] & KODE_WAIT_SLOT_MASK);
    TEST_ASSERT_EQUAL_UINT32(2U, s_frame.count);
    TEST_ASSERT_EQUAL_STRING("held", frame_text(0U));
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_LAYER, s_frame.change[1].prop);
    frame_quiet(before + 1U);
    screen_drop(s);
}

/** @brief The op of the request the fake was handed as number @p n. */
static uint8_t op_at(uint32_t n)
{
    return atomic_load(&s_ops[n % OPS_LOG_MAX]);
}

TEST_CASE("a request that posts at once hands the noted changes over first", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");
    const kode_screen_t t = kode_screen_make("T");

    TEST_ASSERT_TRUE(seen_wait(3U));
    (void)frame_wait();

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_node_set_position(a, 10.0f, 20.0f));
    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_FRAME, op_at(before));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SHOW, op_at(before + 1U));
    TEST_ASSERT_EQUAL_UINT32(before + 2U, atomic_load(&s_req_n));
    /* S is on the glass: the next case's screen takes its place and lets it go. */
    screen_drop(t);
}

TEST_CASE("a widget made and placed in a frame reaches the screen placed before it is shown", "[kode_frame]")
{
    screens_case();
    (void)frame_wait();

    const uint32_t      before = atomic_load(&s_req_n);
    const kode_screen_t s      = kode_screen_make("S");
    const kode_widget_t a      = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(kode_node_set_position(a, 10.0f, 20.0f));
    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_MAKE, op_at(before));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_TEXT, op_at(before + 1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_FRAME, op_at(before + 2U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SHOW, op_at(before + 3U));
    /* S is on the glass: the next case's screen takes its place and lets it go. */
}

TEST_CASE("removing a widget never waits for a frame", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    const kode_widget_t a = kode_screen_add_text("a");

    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_node_remove(a));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_NODE, s_last.op);
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_REMOVE, s_last.num[0]);
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a wait while the glass is parked answers within two refreshes, with a time", "[kode_frame]")
{
    static const DisplayParkEvt park = { QEVT_INITIALIZER(DISPLAY_PARK_SIG), TEST_PARK_SEQ };

    screens_case();
    (void)frame_wait();
    QACTIVE_POST(AO_KodeStandard, &park.super, NULL);
    TEST_ASSERT_TRUE(seen_wait(1U));

    const TickType_t start = xTaskGetTickCount();
    const float      dt    = frame_wait();
    const TickType_t spent = xTaskGetTickCount() - start;

    TEST_ASSERT_LESS_OR_EQUAL_UINT32(pdMS_TO_TICKS((2U * KBSP_LCD_FRAME_US) / 1000U), (uint32_t)spent);
    TEST_ASSERT_TRUE(0.0f < dt);
}

TEST_CASE("two waits a refresh apart answer the refresh's time, and the first one refresh", "[kode_frame]")
{
    screens_case();
    TEST_ASSERT_FLOAT_WITHIN(FRAME_TOL_S, 1.0f / PANEL_HZ, frame_wait());
    fake_time_advance_us(KBSP_LCD_FRAME_US);
    TEST_ASSERT_FLOAT_WITHIN(FRAME_TOL_S, 1.0f / PANEL_HZ, frame_wait());
    TEST_ASSERT_FLOAT_WITHIN(FRAME_TOL_S, (float)KBSP_LCD_FRAME_US / US_PER_S, 1.0f / PANEL_HZ);
}

/* ---- A switch ------------------------------------------------------------------ */

TEST_CASE("a switch posts its label and state, and a tap flips it with one node_changed", "[kode_screen]")
{
    signals_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t sw = kode_screen_add_switch("Lamp", false);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, sw);
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SWITCH, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("Lamp", s_last.text);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(0, kode_widget_get_value(sw));
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_connect(sw, KODE_EVENT_NODE_CHANGED, &sig_a));
    sig_settle();
    atomic_store(&s_sig_n, 0U);

    click(0U);
    TEST_ASSERT_TRUE(sig_wait(1U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_CHANGED, s_sig[0].name);
    TEST_ASSERT_EQUAL_UINT32(sw, s_sig[0].node);
    TEST_ASSERT_EQUAL_INT32(1, s_sig[0].value);
    TEST_ASSERT_EQUAL_INT32(1, kode_widget_get_value(sw));

    /* A second tap turns it off again. */
    click(0U);
    TEST_ASSERT_TRUE(sig_wait(1U));
    TEST_ASSERT_EQUAL_INT32(0, s_sig[1].value);
    TEST_ASSERT_EQUAL_INT32(0, kode_widget_get_value(sw));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a switch set on by any number but 0 posts 1 and sends no signal", "[kode_screen]")
{
    signals_case();
    const kode_widget_t sw = kode_screen_add_switch("Fan", true);

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(1, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(1, kode_widget_get_value(sw));
    TEST_ASSERT_TRUE(kode_node_connect(sw, KODE_EVENT_NODE_CHANGED, &sig_a));

    TEST_ASSERT_TRUE(kode_widget_set_value(sw, 0));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_VALUE_SET, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(0, kode_widget_get_value(sw));

    TEST_ASSERT_TRUE(kode_widget_set_value(sw, 5));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(1, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(1, kode_widget_get_value(sw));

    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(0U, atomic_load(&s_sig_n));
}

TEST_CASE("a switch's value waits for the frame like any property", "[kode_frame]")
{
    screens_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t sw = kode_screen_add_switch("Lamp", false);

    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_widget_set_value(sw, 1));
    TEST_ASSERT_EQUAL_INT32(1, kode_widget_get_value(sw));
    frame_quiet(before);
    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT32(sw, s_frame.change[0].node);
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_VALUE, s_frame.change[0].prop);
    TEST_ASSERT_EQUAL_INT32(1, s_frame.change[0].a);
    screen_drop(s);
}

TEST_CASE("a switch refuses what it cannot be, and a widget with no value has none", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    char                longer[LONG_TEXT_BYTES];

    (void)memset(longer, 'a', sizeof(longer) - 1U);
    longer[sizeof(longer) - 1U] = '\0';
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_switch(NULL, true));
    TEST_ASSERT_EQUAL_STRING("label is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_switch(longer, true));
    TEST_ASSERT_EQUAL_STRING("label is too long (127 bytes at most)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    const kode_widget_t sw = kode_screen_add_switch("Lamp", false);
    const kode_widget_t t  = kode_screen_add_text("t");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_FALSE(kode_widget_set_text(sw, "%s", "Fan"));
    TEST_ASSERT_EQUAL_STRING("a switch's label cannot change", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_color(sw, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a switch has no colour of its own", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_value(t, 1));
    TEST_ASSERT_EQUAL_STRING("this widget has no value", kode_error());
    TEST_ASSERT_EQUAL_INT32(0, kode_widget_get_value(t));
    TEST_ASSERT_EQUAL_STRING("this widget has no value", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_value(s, 1));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before + 2U, atomic_load(&s_req_n));

    TEST_ASSERT_TRUE(kode_node_remove(sw));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(0, kode_widget_get_value(sw));
    TEST_ASSERT_EQUAL_STRING("no such widget", kode_error());
    screen_drop(s);
}

/* ---- A slider ------------------------------------------------------------------ */

TEST_CASE("a slider posts its label, its ends and a value held between them", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t sl = kode_screen_add_slider("Brightness", 0, 100, 150);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, sl);
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_SLIDER, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    TEST_ASSERT_EQUAL_STRING("Brightness", s_last.text);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(100, s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(100, s_last.num[2]);
    TEST_ASSERT_EQUAL_INT32(100, kode_widget_get_value(sl));

    TEST_ASSERT_TRUE(kode_widget_set_value(sl, -7));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_VALUE_SET, s_last.op);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(0, kode_widget_get_value(sl));
    screen_drop(s);
}

TEST_CASE("a slider dragged sends node_changed only when its whole number changes", "[kode_screen]")
{
    signals_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t sl = kode_screen_add_slider("Level", -10, 10, 0);

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_connect(sl, KODE_EVENT_NODE_CHANGED, &sig_a));
    sig_settle();
    atomic_store(&s_sig_n, 0U);

    /* The knob moves under the finger: the same number twice, then two new ones. */
    drag(0U, 0);
    drag(0U, 3);
    drag(0U, 3);
    drag(0U, -4);
    TEST_ASSERT_TRUE(sig_wait(2U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(2U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_CHANGED, s_sig[0].name);
    TEST_ASSERT_EQUAL_UINT32(sl, s_sig[0].node);
    TEST_ASSERT_EQUAL_INT32(3, s_sig[0].value);
    TEST_ASSERT_EQUAL_INT32(-4, s_sig[1].value);
    TEST_ASSERT_EQUAL_INT32(-4, kode_widget_get_value(sl));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a slider refuses ends that hold no range and a label too long, and keeps its label and colour", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    char                longer[LONG_TEXT_BYTES];

    (void)memset(longer, 'a', sizeof(longer) - 1U);
    longer[sizeof(longer) - 1U] = '\0';
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_slider("Level", 5, 5, 5));
    TEST_ASSERT_EQUAL_STRING("min must be less than max", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_slider("Level", 9, 1, 5));
    TEST_ASSERT_EQUAL_STRING("min must be less than max", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_slider(longer, 0, 10, 5));
    TEST_ASSERT_EQUAL_STRING("label is too long (127 bytes at most)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    const kode_widget_t sl = kode_screen_add_slider("Level", 0, 10, 5);

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_widget_set_text(sl, "%s", "x"));
    TEST_ASSERT_EQUAL_STRING("a slider's label cannot change", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_color(sl, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a slider has no colour of its own", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));

    /* No label: no name, its room kept. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_slider(NULL, 0, 10, 5));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("", s_last.text);
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    screen_drop(s);
}

/* ---- A progress bar ------------------------------------------------------------ */

TEST_CASE("a progress bar starts at its lowest end and is held between its ends", "[kode_screen]")
{
    signals_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t pb = kode_screen_add_progress("Download", 10, 20);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, pb);
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_PROGRESS, s_last.op);
    TEST_ASSERT_EQUAL_STRING("Download", s_last.text);
    TEST_ASSERT_EQUAL_INT32(10, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(20, s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(10, s_last.num[2]);
    TEST_ASSERT_EQUAL_INT32(10, kode_widget_get_value(pb));

    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_connect(pb, KODE_EVENT_NODE_CHANGED, &sig_a));
    TEST_ASSERT_TRUE(kode_node_connect(pb, KODE_EVENT_NODE_PRESSED, &sig_b));
    sig_settle();
    atomic_store(&s_sig_n, 0U);

    TEST_ASSERT_TRUE(kode_widget_set_value(pb, -5));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_VALUE_SET, s_last.op);
    TEST_ASSERT_EQUAL_INT32(10, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(10, kode_widget_get_value(pb));
    TEST_ASSERT_TRUE(kode_widget_set_value(pb, 99));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(20, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(20, kode_widget_get_value(pb));

    /* A touch on it sends nothing: it is shown, not used. */
    click(0U);
    drag(0U, 15);
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(0U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT32(20, kode_widget_get_value(pb));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a progress bar refuses ends that hold no range and a label too long, and keeps its label and colour", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");
    char                longer[LONG_TEXT_BYTES];

    (void)memset(longer, 'a', sizeof(longer) - 1U);
    longer[sizeof(longer) - 1U] = '\0';
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_progress("Done", 3, 3));
    TEST_ASSERT_EQUAL_STRING("min must be less than max", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_progress(longer, 0, 100));
    TEST_ASSERT_EQUAL_STRING("label is too long (127 bytes at most)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    const kode_widget_t pb = kode_screen_add_progress("Done", 0, 100);

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_widget_set_text(pb, "%s", "x"));
    TEST_ASSERT_EQUAL_STRING("a progress bar's label cannot change", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_color(pb, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a progress bar has no colour of its own", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));

    /* An empty label: no name, its room kept. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_progress("", 0, 100));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_STRING("", s_last.text);
    screen_drop(s);
}

/* ---- A list -------------------------------------------------------------------- */

/** @brief Room for a row's text in a case: one more than the longest. */
#define ROW_TEXT_BYTES 8U

TEST_CASE("a list holds KODE_LIST_ROWS_MAX rows, each posted in order, and refuses one more", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t li = kode_screen_add_list();
    const kode_widget_t t  = kode_screen_add_text("t");
    char                row[ROW_TEXT_BYTES];

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, li);
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_INT32(-1, kode_widget_get_value(li));

    for ( uint32_t i = 0U; KODE_LIST_ROWS_MAX > i; i++ )
    {
        (void)snprintf(row, sizeof(row), "row %" PRIu32, i);
        TEST_ASSERT_TRUE(kode_widget_add_row(li, row));
        TEST_ASSERT_TRUE(seen_wait(1U));
        TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_ROW, s_last.op);
        TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
        TEST_ASSERT_EQUAL_INT32((int32_t)i, s_last.num[0]);
        TEST_ASSERT_EQUAL_STRING(row, s_last.text);
    }
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_widget_add_row(li, "one more"));
    TEST_ASSERT_EQUAL_STRING("a list holds at most 32 rows", kode_error());
    TEST_ASSERT_FALSE(kode_widget_add_row(t, "a"));
    TEST_ASSERT_EQUAL_STRING("this widget is not a list", kode_error());
    TEST_ASSERT_FALSE(kode_widget_add_row(li, NULL));
    TEST_ASSERT_EQUAL_STRING("text is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_text(li, "%s", "x"));
    TEST_ASSERT_EQUAL_STRING("a list's rows are added with kode_widget_add_row()", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a tap on a list's row chooses it and sends node_selected; a drag over 16 px only scrolls", "[kode_screen]")
{
    signals_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t li = kode_screen_add_list();

    TEST_ASSERT_TRUE(seen_wait(2U));
    for ( uint32_t i = 0U; 5U > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_widget_add_row(li, "row"));
        TEST_ASSERT_TRUE(seen_wait(1U));
    }
    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_connect(li, KODE_EVENT_NODE_SELECTED, &sig_a));
    sig_settle();
    atomic_store(&s_sig_n, 0U);
    TEST_ASSERT_EQUAL_INT32(-1, kode_widget_get_value(li));

    /* A finger that travels 17 px drags the list: nothing is chosen. */
    list_lift(0U, 2, KUI_GESTURE_TAP_PX + 1U);
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(0U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT32(-1, kode_widget_get_value(li));

    list_lift(0U, 3, KUI_GESTURE_TAP_PX);
    TEST_ASSERT_TRUE(sig_wait(1U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_SELECTED, s_sig[0].name);
    TEST_ASSERT_EQUAL_UINT32(li, s_sig[0].node);
    TEST_ASSERT_EQUAL_INT32(3, s_sig[0].value);
    TEST_ASSERT_EQUAL_INT32(3, kode_widget_get_value(li));

    /* The app chooses a row too, held among the rows, and hears nothing of it. */
    TEST_ASSERT_TRUE(kode_widget_set_value(li, 9));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_VALUE_SET, s_last.op);
    TEST_ASSERT_EQUAL_INT32(4, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(4, kode_widget_get_value(li));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a value set in a frame overtakes a finger's change made before the frame, on the glass and in get_value", "[kode_frame]")
{
    signals_case();
    const kode_screen_t s  = kode_screen_make("S");
    const kode_widget_t sl = kode_screen_add_slider("Level", 0, 10, 0);

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_screen_show(s));
    TEST_ASSERT_TRUE(seen_wait(1U));
    (void)frame_wait();
    const uint32_t before = atomic_load(&s_req_n);

    /* The set waits in the frame; a finger moves the knob first. */
    TEST_ASSERT_TRUE(kode_widget_set_value(sl, 7));
    frame_quiet(before);
    drag(0U, 3);
    TEST_ASSERT_EQUAL_INT32(3, kode_widget_get_value(sl));

    (void)frame_wait();
    TEST_ASSERT_EQUAL_INT32(7, s_wval[slot_of(s)][0]);
    TEST_ASSERT_EQUAL_INT32(7, kode_widget_get_value(sl));

    TEST_ASSERT_TRUE(kode_screen_new("Base"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

/* ---- An icon ------------------------------------------------------------------- */

TEST_CASE("an icon posts the kit's glyph by its name, and refuses a name the kit has not", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_icon("nope"));
    TEST_ASSERT_EQUAL_STRING("no such icon: nope", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_icon(NULL));
    TEST_ASSERT_EQUAL_STRING("name is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    const kode_widget_t ic = kode_screen_add_icon("wifi");
    uint32_t            g  = 0U;

    while ( (g < KUI_GLYPH_COUNT) && (0 != strcmp("wifi", kui_glyph_names[g].name)) )
    {
        g++;
    }
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, ic);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_ICON, s_last.op);
    TEST_ASSERT_EQUAL_STRING("wifi", s_last.text);
    TEST_ASSERT_TRUE(g < KUI_GLYPH_COUNT);
    TEST_ASSERT_NOT_NULL(s_last.glyphs);
    TEST_ASSERT_EQUAL_PTR(kui_glyph_row(g), s_last.glyphs);
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_FALSE(kode_widget_set_text(ic, "%s", "x"));
    TEST_ASSERT_EQUAL_STRING("an icon has no text", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_color(ic, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("an icon has no colour of its own", kode_error());
    TEST_ASSERT_FALSE(kode_widget_set_value(ic, 1));
    TEST_ASSERT_EQUAL_STRING("this widget has no value", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before + 1U, atomic_load(&s_req_n));
    screen_drop(s);
}

/* ---- A background -------------------------------------------------------------- */

TEST_CASE("a background colour goes to the screen being built and is kept per screen", "[kode_screen]")
{
    screens_case();
    const kode_screen_t a = kode_screen_make("A");
    const kode_screen_t b = kode_screen_make("B");

    TEST_ASSERT_TRUE(seen_wait(2U));
    /* One request: the screen's half also makes it the stage's first layer. */
    TEST_ASSERT_TRUE(kode_screen_set_background(KODE_RED));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_BACKGROUND, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(slot_of(b), s_last.slot);
    TEST_ASSERT_EQUAL_INT32(0xFF0000, s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[2]);

    TEST_ASSERT_TRUE(kode_screen_edit(a));
    TEST_ASSERT_TRUE(kode_screen_set_background(0xAB00FF00U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_BACKGROUND, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(slot_of(a), s_last.slot);
    TEST_ASSERT_EQUAL_INT32(0x00FF00, s_last.num[1]);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_text("x"));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_TEXT, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(0U, s_last.widget);
    screen_drop(b);
    TEST_ASSERT_TRUE(kode_screen_set_background(KODE_BLUE));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(slot_of(a), s_last.slot);
    TEST_ASSERT_EQUAL_INT32(0x028AC2, s_last.num[1]);
    screen_drop(a);
    TEST_ASSERT_FALSE(kode_screen_set_background(KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no screen is being built", kode_error());
    kode_png_t png = picture(4U, 4U);
    const uint32_t kept = held() - 1U;

    TEST_ASSERT_FALSE(kode_screen_background_image_add("flash/a.png", &png));
    TEST_ASSERT_EQUAL_STRING("no screen is being built", kode_error());
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_EQUAL_UINT32(kept, held());
}

TEST_CASE("a background picture of a missing, bad or null file answers false with the file's error", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_screen_set_background_image(NULL));
    TEST_ASSERT_EQUAL_STRING("path is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_screen_set_background_image("flash/nope.png"));
    /* The reader's own words: the file's name, then what went wrong with it. */
    TEST_ASSERT_EQUAL_INT(0, strncmp("flash/nope.png: ", kode_error(), strlen("flash/nope.png: ")));
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a background picture bigger than the glass is refused and its pixels go back", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);
    const uint32_t kept   = held();
    kode_png_t     png    = picture(KODE_CANVAS_WIDTH_MAX + 1U, 10U);

    TEST_ASSERT_FALSE(kode_screen_background_image_add("flash/a.png", &png));
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_EQUAL_STRING("flash/a.png is 411 x 10: a background picture is 1 to 410 wide and 1 to 502 high",
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    TEST_ASSERT_EQUAL_UINT32(kept, held());
    screen_drop(s);
}

TEST_CASE("a background picture is the stage's background texture, held by its path until a colour", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s    = kode_screen_make("S");
    const uint32_t      slot = slot_of(s);

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t first = picture(10U, 8U);

    TEST_ASSERT_TRUE(kode_screen_background_image_add("flash/a.png", &first));
    TEST_ASSERT_NULL(first.rgba);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_BG, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(slot, s_last.slot);
    TEST_ASSERT_EQUAL_STRING("flash/a.png", s_last.text);
    TEST_ASSERT_EQUAL_INT32((int32_t)kode_stage_tex_word(10U, 8U, KSTAGE_FMT_BGRA8888), s_last.num[3]);
    /* Blue, green, red, alpha: the stage's order, which is LVGL's ARGB8888 for the page. */
    TEST_ASSERT_EQUAL_HEX16(0x0203U, s_stage_px0);
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/a.png"));

    /* The same file again is the texture held: no pixels travel. */
    kode_png_t again = picture(10U, 8U);

    TEST_ASSERT_TRUE(kode_screen_background_image_add("flash/a.png", &again));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_BG, s_last.op);
    TEST_ASSERT_NULL(s_last.pixels);

    /* Another file replaces it; a colour takes the picture away. */
    kode_png_t second = picture(20U, 6U);

    TEST_ASSERT_TRUE(kode_screen_background_image_add("flash/b.png", &second));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/a.png"));
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/b.png"));
    TEST_ASSERT_TRUE(kode_screen_set_background(KODE_RED));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_BACKGROUND, s_last.op);
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/b.png"));

    /* The screen's removal lets its picture go. */
    kode_png_t third = picture(4U, 4U);

    TEST_ASSERT_TRUE(kode_screen_background_image_add("flash/c.png", &third));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/c.png"));
    screen_drop(s);
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/c.png"));
}

TEST_CASE("a screen PSRAM has no room for the stage holder of is refused whole, and the next is made", "[kode_screen]")
{
    screens_case();
    char stage_words[ERR_WORDS_MAX];
    char widget_words[ERR_WORDS_MAX];

    (void)snprintf(stage_words, sizeof(stage_words), "no memory for the screen's stage (%u bytes)",
                   (unsigned)sizeof(kode_stage_screen_t));
    (void)snprintf(widget_words, sizeof(widget_words), "no memory for the screen's widgets (%u bytes)",
                   (unsigned)kode_wstage_bytes());
    const uint32_t allocs = (uint32_t)fake_psram_alloc_count();
    const uint32_t frees  = (uint32_t)fake_psram_free_count();
    const uint32_t before = atomic_load(&s_req_n);

    /* The screen's memory is given, its holder refused: both go back, nothing is posted. */
    fake_psram_refuse_after(1U, 1U);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_make("Short"));
    TEST_ASSERT_EQUAL_STRING(stage_words, kode_error());
    TEST_ASSERT_EQUAL_UINT32((uint32_t)fake_psram_alloc_count() - allocs, (uint32_t)fake_psram_free_count() - frees);
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    /* The screen kode_screen_new() made is started over: only its holder is new, and refused. */
    fake_psram_refuse(1U);
    TEST_ASSERT_FALSE(kode_screen_new("Short"));
    TEST_ASSERT_EQUAL_STRING(stage_words, kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* The holder given and the widgets' block refused: the holder goes back, the words name the block's bytes. */
    fake_psram_refuse_after(2U, 1U);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_make("Short"));
    TEST_ASSERT_EQUAL_STRING(widget_words, kode_error());
    TEST_ASSERT_EQUAL_UINT32((uint32_t)fake_psram_alloc_count() - allocs, (uint32_t)fake_psram_free_count() - frees);
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* Made again with room: its first sprite carries its pixels, none counted held before. */
    const kode_screen_t s = kode_screen_make("Room");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, s);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_NULL(s_fake_hold[slot_of(s)]);
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/r.png"));

    kode_png_t          png = picture(10U, 8U);
    const kode_sprite_t a   = kode_stage_sprite_add("flash/r.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, a);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, s_last.op);
    TEST_ASSERT_NOT_NULL(s_last.pixels);
    TEST_ASSERT_TRUE(kode_node_remove(a));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a plain screen's background picture is its holder's, with no stage node", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s    = kode_screen_make("Plain");
    const uint32_t      slot = slot_of(s);

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t png = picture(10U, 8U);

    TEST_ASSERT_TRUE(kode_screen_background_image_add("flash/p.png", &png));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NULL(kode_stage_screen_stage(s_fake_hold[slot]));

    const kstage_tex_t *const pic = kstage_tex_get(kode_stages_tex(s_fake_engine), s_fake_hold[slot]->bg_tex);

    TEST_ASSERT_NOT_NULL(pic);
    TEST_ASSERT_EQUAL_UINT32(10U, pic->w);
    TEST_ASSERT_EQUAL_UINT32(8U, pic->h);
    screen_drop(s);
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/p.png"));
}

TEST_CASE("a background picture and a sprite of one file share its texture", "[kode_screen]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("S");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t bg = picture(4U, 4U);

    TEST_ASSERT_TRUE(kode_screen_background_image_add("flash/k.png", &bg));
    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t        png    = picture(4U, 4U);
    const kode_node_t sprite = kode_stage_sprite_add("flash/k.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, sprite);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, s_last.op);
    TEST_ASSERT_NULL(s_last.pixels);

    /* The colour takes the picture away; the sprite still holds the file. */
    TEST_ASSERT_TRUE(kode_screen_set_background(KODE_BLUE));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/k.png"));
    screen_drop(s);
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/k.png"));
}

/* ---- A screen's stage: the app's half ---------------------------------------- */

/** @brief Bytes of a test texture's pixels: 4x4 BGRA8888. */
#define STAGE_TEX_BYTES 64U

/** @brief Side of a test texture. */
#define STAGE_TEX_SIDE 4U

/** @brief Bytes of a test texture's key. */
#define STAGE_KEY_MAX 24U

/** @brief The nodes an app adds to a stage: the sparks keep the rest. */
#define STAGE_APP_NODES (KODE_STAGE_NODES_MAX - KODE_STAGE_SPARKS_MAX)

/** @brief The frame refusal a waiter hears: a serial over a reason (kode_stage_refusal_word()). */
#define STAGE_REFUSAL(serial) (((uint32_t)(serial) << KODE_STAGE_REFUSAL_WHY_BITS) | KODE_STAGE_REFUSED_GLASS)

/** @brief A sprite's texture, its pixels from the fake PSRAM. */
static kode_stage_tex_in_t stage_tex(const char *key)
{
    kode_stage_tex_in_t t;

    t.key    = key;
    t.pixels = khal_alloc_psram(4U, STAGE_TEX_BYTES);
    t.w      = STAGE_TEX_SIDE;
    t.h      = STAGE_TEX_SIDE;
    t.fmt    = KSTAGE_FMT_BGRA8888;
    TEST_ASSERT_NOT_NULL(t.pixels);
    return t;
}

TEST_CASE("a stage holds 240 nodes of the app's and the call for the next is refused", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    for ( uint32_t i = 0U; i < STAGE_APP_NODES; i++ )
    {
        const kode_node_t n = kode_stage_node_add("kode_stage_add", KSTAGE_NODE_RECT, 0U, NULL);

        TEST_ASSERT_NOT_EQUAL_UINT32(0U, n);
        TEST_ASSERT_TRUE(kode_stage_node_split(n, NULL, NULL, NULL));
        TEST_ASSERT_TRUE(seen_wait(1U));
        TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, s_last.op);
    }
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add", KSTAGE_NODE_RECT, 0U, NULL));
    TEST_ASSERT_EQUAL_STRING("a stage holds 240 nodes at most", kode_error());
    frame_quiet(before);
    screen_drop(s);
}

TEST_CASE("a removed stage node is refused at the call, and its place is taken again", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_node_t top   = kode_stage_node_add("kode_stage_add", KSTAGE_NODE_RECT, 0U, NULL);
    const kode_node_t under = kode_stage_node_add("kode_stage_add", KSTAGE_NODE_RECT, top, NULL);

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_INT32((int32_t)top, s_last.num[2]);
    TEST_ASSERT_TRUE(kode_stage_node_remove("kode_stage_remove", top));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_SET, s_last.op);
    TEST_ASSERT_EQUAL_INT32(KODE_NODE_PROP_REMOVE, s_last.num[0]);
    TEST_ASSERT_FALSE(kode_stage_node_set("kode_stage_set_layer", under, KODE_NODE_PROP_LAYER, 1, 0));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());

    const kode_node_t again = kode_stage_node_add("kode_stage_add", KSTAGE_NODE_RECT, 0U, NULL);
    uint32_t          was   = KSTAGE_NODES_MAX;
    uint32_t          now   = KSTAGE_NODES_MAX;

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_EQUAL_UINT32(top, again);
    TEST_ASSERT_TRUE(kode_stage_node_split(top, NULL, NULL, &was));
    TEST_ASSERT_TRUE(kode_stage_node_split(again, NULL, NULL, &now));
    TEST_ASSERT_EQUAL_UINT32(was, now);
    TEST_ASSERT_EQUAL_UINT32(now, s_last.widget);
    screen_drop(s);
}

TEST_CASE("the screens hold 64 textures; a held one needs no pixels, the 65th is refused at the call", "[kode_stage]")
{
    char key[STAGE_KEY_MAX];

    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    for ( uint32_t i = 0U; i < KSTAGE_TEX_MAX; i++ )
    {
        (void)snprintf(key, sizeof(key), "t%" PRIu32 ".png", i);
        kode_stage_tex_in_t t = stage_tex(key);

        TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add_sprite", KSTAGE_NODE_SPRITE, 0U, &t));
        TEST_ASSERT_NULL(t.pixels);
        TEST_ASSERT_TRUE(seen_wait(1U));
    }
    TEST_ASSERT_TRUE(kode_stage_tex_held("t0.png"));
    TEST_ASSERT_FALSE(kode_stage_tex_held("t64.png"));

    /* A key held: no pixels needed, none posted. */
    kode_stage_tex_in_t held = { "t0.png", NULL, STAGE_TEX_SIDE, STAGE_TEX_SIDE, KSTAGE_FMT_BGRA8888 };

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add_sprite", KSTAGE_NODE_SPRITE, 0U, &held));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NULL(s_last.pixels);
    TEST_ASSERT_EQUAL_STRING("t0.png", s_last.text);

    const uint32_t before = atomic_load(&s_req_n);
    kode_stage_tex_in_t full = stage_tex("t64.png");

    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add_sprite", KSTAGE_NODE_SPRITE, 0U, &full));
    TEST_ASSERT_EQUAL_STRING("the screens hold 64 textures at most", kode_error());
    TEST_ASSERT_NULL(full.pixels);

    /* A key held by none and no pixels; a texture handed to a label, which makes its own. */
    kode_stage_tex_in_t none = { "gone.png", NULL, STAGE_TEX_SIDE, STAGE_TEX_SIDE, KSTAGE_FMT_BGRA8888 };

    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add_sprite", KSTAGE_NODE_SPRITE, 0U, &none));
    TEST_ASSERT_EQUAL_STRING("no texture is held under 'gone.png'", kode_error());
    kode_stage_tex_in_t lab = { "t1.png", NULL, STAGE_TEX_SIDE, STAGE_TEX_SIDE, KSTAGE_FMT_A8 };

    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add_label", KSTAGE_NODE_LABEL, 0U, &lab));
    TEST_ASSERT_EQUAL_STRING("only a sprite takes a texture", kode_error());
    frame_quiet(before);

    /* The screen gone, its textures are let go with it. */
    screen_drop(s);
    TEST_ASSERT_FALSE(kode_stage_tex_held("t0.png"));
}

TEST_CASE("a frame not shown is said once in the waiter's error, and dt still comes", "[kode_stage]")
{
    screens_case();
    (void)frame_wait();

    atomic_store(&s_refused, STAGE_REFUSAL(1U));
    float dt = kode_screen_wait_frame();

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(dt > 0.0f);
    TEST_ASSERT_EQUAL_STRING("the frame was not shown: the display did not take the frame, or the glass draws no frame",
                             kode_error());

    /* The same refusal lasting is not said again. */
    dt = frame_wait();
    TEST_ASSERT_TRUE(dt > 0.0f);

    /* A new one is. */
    atomic_store(&s_refused, STAGE_REFUSAL(2U));
    (void)kode_screen_wait_frame();
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_EQUAL(0, strncmp("", kode_error(), 1U));

    atomic_store(&s_refused, 0U);
    (void)frame_wait();
}

TEST_CASE("a frame keeps parent changes in the order the app made them", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_node_t a = kode_stage_node_add("kode_stage_add", KSTAGE_NODE_RECT, 0U, NULL);
    const kode_node_t b = kode_stage_node_add("kode_stage_add", KSTAGE_NODE_RECT, a, NULL);

    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();

    /* B under A; A to the stage, B to the stage, A under B: each right when
     * it is made. A frame that merged A's two changes would put A under B
     * while B is still under A. */
    TEST_ASSERT_TRUE(kode_stage_node_set("kode_stage_set_parent", a, KODE_NODE_PROP_PARENT, 0, 0));
    TEST_ASSERT_TRUE(kode_stage_node_set("kode_stage_set_parent", b, KODE_NODE_PROP_PARENT, 0, 0));
    TEST_ASSERT_TRUE(kode_stage_node_set("kode_stage_set_parent", a, KODE_NODE_PROP_PARENT, (int32_t)b, 0));
    (void)frame_wait();

    TEST_ASSERT_EQUAL_UINT32(3U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT32(a, s_frame.change[0].node);
    TEST_ASSERT_EQUAL_INT32(0, s_frame.change[0].a);
    TEST_ASSERT_EQUAL_UINT32(b, s_frame.change[1].node);
    TEST_ASSERT_EQUAL_INT32(0, s_frame.change[1].a);
    TEST_ASSERT_EQUAL_UINT32(a, s_frame.change[2].node);
    TEST_ASSERT_EQUAL_INT32((int32_t)b, s_frame.change[2].a);
    for ( uint32_t i = 0U; i < s_frame.count; i++ )
    {
        TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_PARENT, s_frame.change[i].prop);
    }
    screen_drop(s);
}

TEST_CASE("a question of a held texture leaves the caller's error as it was", "[kode_stage]")
{
    screens_case();
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add", KSTAGE_NODE_CANVAS, 0U, NULL));
    TEST_ASSERT_EQUAL_STRING("no stage node of that kind", kode_error());
    TEST_ASSERT_FALSE(kode_stage_tex_held("none.png"));
    TEST_ASSERT_EQUAL_STRING("no stage node of that kind", kode_error());
    TEST_ASSERT_FALSE(kode_stage_bg_tex_set("kode_stage_set_bg_texture", NULL));
    TEST_ASSERT_EQUAL_STRING("a background's texture is needed", kode_error());
}

/* ---- The stage's public calls ------------------------------------------------ */

/** @brief A 4 x 4 picture with no transparency: every alpha 255. */
static kode_png_t picture_opaque(void)
{
    kode_png_t p = picture(STAGE_TEX_SIDE, STAGE_TEX_SIDE);

    for ( uint32_t i = 0U; i < (STAGE_TEX_SIDE * STAGE_TEX_SIDE); i++ )
    {
        p.rgba[(i * 4U) + 3U] = 0xFFU;
    }
    return p;
}

/** @brief Assert the request the fake was handed last is a stage property change. */
static void stage_set_is(kode_node_t n, uint32_t prop, int32_t a, int32_t b)
{
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_SET, s_last.op);
    TEST_ASSERT_EQUAL_INT32((int32_t)prop, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(a, s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(b, s_last.num[2]);
    TEST_ASSERT_EQUAL_UINT32(n, (uint32_t)s_last.num[3]);
}

TEST_CASE("a shape is added with its colour first, then its size", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s     = kode_screen_make("Stage");
    uint32_t            first = 0U;

    TEST_ASSERT_TRUE(seen_wait(1U));
    first = atomic_load(&s_req_n);
    const kode_shape_t r = kode_screen_add_rect(20.5f, 10.0f, 0xAB112233U);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, r);
    TEST_ASSERT_TRUE(kode_stage_node_split(r, NULL, NULL, NULL));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, op_at(first));
    TEST_ASSERT_EQUAL_INT32((int32_t)KSTAGE_NODE_RECT, s_nums[first % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_SET, op_at(first + 1U));
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_COLOR, s_nums[(first + 1U) % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_INT32(0x112233, s_nums[(first + 1U) % OPS_LOG_MAX][1]);
    stage_set_is(r, KODE_NODE_PROP_SIZE, kode_f32_bits(20.5f), kode_f32_bits(10.0f));

    first = atomic_load(&s_req_n);
    const kode_shape_t c = kode_screen_add_circle(7.0f, KODE_RED);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, c);
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, op_at(first));
    TEST_ASSERT_EQUAL_INT32((int32_t)KSTAGE_NODE_CIRCLE, s_nums[first % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_INT32(0xFF0000, s_nums[(first + 1U) % OPS_LOG_MAX][1]);
    stage_set_is(c, KODE_NODE_PROP_RADIUS, kode_f32_bits(7.0f), kode_f32_bits(0.0f));

    const kode_shape_t l = kode_screen_add_line(-3.0f, 4.0f, KODE_BLUE);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, l);
    TEST_ASSERT_TRUE(seen_wait(3U));
    stage_set_is(l, KODE_NODE_PROP_SIZE, kode_f32_bits(-3.0f), kode_f32_bits(4.0f));

    const kode_group_t g = kode_screen_add_group();

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, g);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, s_last.op);
    TEST_ASSERT_EQUAL_INT32((int32_t)KSTAGE_NODE_GROUP, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[2]);

    TEST_ASSERT_TRUE(kode_node_set_color(r, 0xAB00FF00U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_COLOR, 0x00FF00, 0);
    screen_drop(s);
}

TEST_CASE("two sprites of one file share one texture, decoded once", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(STAGE_TEX_SIDE, STAGE_TEX_SIDE);
    const kode_sprite_t a   = kode_stage_sprite_add("flash/s.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, a);
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, s_last.op);
    TEST_ASSERT_EQUAL_INT32((int32_t)KSTAGE_NODE_SPRITE, s_last.num[0]);
    TEST_ASSERT_EQUAL_UINT32(kode_stage_tex_word(STAGE_TEX_SIDE, STAGE_TEX_SIDE, KSTAGE_FMT_BGRA8888),
                             (uint32_t)s_last.num[3]);
    TEST_ASSERT_EQUAL_STRING("flash/s.png", s_last.text);
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/s.png"));

    /* No such file is on the medium: the second sprite reads none, it shows the one held. */
    const kode_sprite_t b = kode_screen_add_sprite("flash/s.png");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, b);
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NULL(s_last.pixels);
    TEST_ASSERT_TRUE(kode_node_remove(a));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/s.png"));
    TEST_ASSERT_TRUE(kode_node_remove(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/s.png"));
    screen_drop(s);
}

TEST_CASE("a sprite with no transparency is kept as RGB565, in half the bytes", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t png = picture_opaque();

    png.rgba[0] = 0xFFU;
    png.rgba[1] = 0x00U;
    png.rgba[2] = 0x00U;
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_stage_sprite_add("flash/o.png", &png));
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(kode_stage_tex_word(STAGE_TEX_SIDE, STAGE_TEX_SIDE, KSTAGE_FMT_RGB565),
                             (uint32_t)s_last.num[3]);
    TEST_ASSERT_EQUAL_HEX16(0xF800U, s_stage_px0);  /* red */
    screen_drop(s);
}

TEST_CASE("a sprite with no memory for its pixels names the file and the bytes", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);
    kode_png_t     png    = picture_opaque();
    const uint32_t kept   = held();

    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_sprite_add("flash/o.png", &png));
    TEST_ASSERT_EQUAL_STRING("flash/o.png: out of memory (32 bytes)", kode_error());
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_EQUAL_UINT32(kept - 1U, held());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a sprite's file that is missing, unnamed or too wide for the accelerator is refused", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_sprite(NULL));
    TEST_ASSERT_EQUAL_STRING("path is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_sprite("flash/nope.png"));
    TEST_ASSERT_EQUAL_INT(0, strncmp("flash/nope.png: ", kode_error(), strlen("flash/nope.png: ")));

    kode_png_t wide = picture(KDRV_COMPOSE_SIDE_MAX + 1U, 1U);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_sprite_add("flash/w.png", &wide));
    TEST_ASSERT_EQUAL_STRING("flash/w.png is 503 x 1: a sprite is 1 to 502 pixels a side", kode_error());
    TEST_ASSERT_NULL(wide.rgba);
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* The next call that goes says nothing. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_group());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

TEST_CASE("a shape's size, radius or run that is no finite number is refused at the call", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_rect(-1.0f, 1.0f, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a size is a finite number, 0 or more", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_rect(1.0f, NAN, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a size is a finite number, 0 or more", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_circle(-0.5f, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a radius is a finite number, 0 or more", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_circle(INFINITY, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a radius is a finite number, 0 or more", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_line(INFINITY, 0.0f, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a line's run is a finite number", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* Zero is a size: it draws nothing. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_rect(0.0f, 0.0f, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(3U));
    screen_drop(s);
}

TEST_CASE("scale, turn, mirror and opacity reach the stage, and what it cannot draw is refused", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_group_t g = kode_screen_add_group();

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_set_scale(g, 2.0f, 0.5f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(g, KODE_NODE_PROP_SCALE, kode_f32_bits(2.0f), kode_f32_bits(0.5f));
    TEST_ASSERT_TRUE(kode_node_set_scale(g, 0.0f, 16.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_set_turn(g, 33.5f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(g, KODE_NODE_PROP_TURN, kode_f32_bits(33.5f), kode_f32_bits(0.0f));
    TEST_ASSERT_TRUE(kode_node_set_mirror(g, true, false));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(g, KODE_NODE_PROP_MIRROR, 1, 0);
    TEST_ASSERT_TRUE(kode_node_set_opacity(g, 0U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(g, KODE_NODE_PROP_OPACITY, 0, 0);

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_node_set_scale(g, -1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a scale is a finite number from 0 to 16", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_scale(g, 1.0f, NAN));
    TEST_ASSERT_EQUAL_STRING("a scale is a finite number from 0 to 16", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_scale(g, 16.5f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a scale is a finite number from 0 to 16", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_turn(g, NAN));
    TEST_ASSERT_EQUAL_STRING("a turn is a finite number of degrees", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a stage-only call on a widget, a screen or no node is refused", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_widget_t w = kode_screen_add_text("x");

    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_node_set_scale(w, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a widget has no scale", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_turn(w, 90.0f));
    TEST_ASSERT_EQUAL_STRING("a widget has no turn", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_mirror(w, true, true));
    TEST_ASSERT_EQUAL_STRING("a widget has no mirror", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_opacity(w, 1U));
    TEST_ASSERT_EQUAL_STRING("a widget has no opacity", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_parent(w, 0U));
    TEST_ASSERT_EQUAL_STRING("a widget has no parent", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_color(w, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("kode_widget_set_color() paints a widget", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_scale(s, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a screen has no scale", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_color(s, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a screen has no colour", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_turn(0U, 0.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a colour on a sprite or a group, a size on a circle and a parent of another screen are refused", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(STAGE_TEX_SIDE, STAGE_TEX_SIDE);
    const kode_sprite_t sp  = kode_stage_sprite_add("flash/c.png", &png);
    const kode_group_t  g   = kode_screen_add_group();
    const kode_shape_t  c   = kode_screen_add_circle(2.0f, KODE_RED);
    const kode_shape_t  r   = kode_screen_add_rect(2.0f, 2.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(8U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_node_set_color(sp, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a sprite has no colour", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_color(g, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a group has no colour", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size(c, 3.0f, 3.0f));
    TEST_ASSERT_EQUAL_STRING("a circle has no size of its own", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size(sp, 3.0f, 3.0f));
    TEST_ASSERT_EQUAL_STRING("a sprite has no size of its own", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size(r, -3.0f, 3.0f));
    TEST_ASSERT_EQUAL_STRING("a rectangle's size is 0 or more", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_size(r, NAN, 3.0f));
    TEST_ASSERT_EQUAL_STRING("a size is a finite number", kode_error());

    /* A parent: of this stage, and not the node or one under it. */
    TEST_ASSERT_TRUE(kode_node_set_parent(c, g));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(c, KODE_NODE_PROP_PARENT, (int32_t)g, 0);
    TEST_ASSERT_FALSE(kode_node_set_parent(g, c));
    TEST_ASSERT_EQUAL_STRING("a node cannot go under itself", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_parent(g, g));
    TEST_ASSERT_EQUAL_STRING("a node cannot go under itself", kode_error());

    const kode_screen_t other = kode_screen_make("Other");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_group_t og = kode_screen_add_group();

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_node_set_parent(og, g));
    TEST_ASSERT_EQUAL_STRING("the parent is no node of this screen's stage", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before + 3U, atomic_load(&s_req_n));

    TEST_ASSERT_TRUE(kode_node_set_parent(c, 0U));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(other);
    screen_drop(s);
}

TEST_CASE("the node calls of the widgets reach a stage node", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_x(r));
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    /* Beyond a widget's reach: a stage node's position is any finite number. */
    TEST_ASSERT_TRUE(kode_node_set_position(r, 5000.25f, -2.5f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_POSITION, kode_f32_bits(5000.25f), kode_f32_bits(-2.5f));
    TEST_ASSERT_TRUE(kode_node_move(r, 1.0f, 2.5f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_POSITION, kode_f32_bits(5001.25f), kode_f32_bits(0.0f));
    TEST_ASSERT_EQUAL_FLOAT(5001.25f, kode_node_get_x(r));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_y(r));
    TEST_ASSERT_FALSE(kode_node_set_position(r, NAN, 0.0f));
    TEST_ASSERT_EQUAL_STRING("a position is a number", kode_error());
    TEST_ASSERT_TRUE(kode_node_set_size(r, 8.0f, 0.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_SIZE, kode_f32_bits(8.0f), kode_f32_bits(0.0f));
    TEST_ASSERT_TRUE(kode_node_set_visible(r, false));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_VISIBLE, 0, 0);
    TEST_ASSERT_TRUE(kode_node_set_layer(r, -7));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_LAYER, -7, 0);
    TEST_ASSERT_TRUE(kode_node_remove(r));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_REMOVE, 0, 0);
    TEST_ASSERT_FALSE(kode_node_set_visible(r, true));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_x(r));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    screen_drop(s);
}

TEST_CASE("a stage's size is the glass for 0 x 0, any smaller size, and never larger", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_screen_set_stage_size(0U, 0U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_SIZE, s_last.op);
    TEST_ASSERT_EQUAL_INT32(410, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(502, s_last.num[1]);
    TEST_ASSERT_TRUE(kode_screen_set_stage_size(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(410, s_last.num[0]);
    TEST_ASSERT_TRUE(kode_screen_set_stage_size(205U, 251U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(205, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(251, s_last.num[1]);

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_screen_set_stage_size(411U, 10U));
    TEST_ASSERT_EQUAL_STRING("a stage is 1 to 410 wide and 1 to 502 high, or 0 x 0 for the glass", kode_error());
    TEST_ASSERT_FALSE(kode_screen_set_stage_size(10U, 503U));
    TEST_ASSERT_FALSE(kode_screen_set_stage_size(0U, 5U));
    TEST_ASSERT_EQUAL_STRING("a stage is 1 to 410 wide and 1 to 502 high, or 0 x 0 for the glass", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("240 stage nodes fit, the next is refused, and one fits again after a removal", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s    = kode_screen_make("Stage");
    kode_group_t        last = 0U;

    TEST_ASSERT_TRUE(seen_wait(1U));
    for ( uint32_t i = 0U; i < STAGE_APP_NODES; i++ )
    {
        last = kode_screen_add_group();
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, last);
        TEST_ASSERT_TRUE(seen_wait(1U));
    }
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_rect(1.0f, 1.0f, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a stage holds 240 nodes at most", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_label("x"));
    TEST_ASSERT_EQUAL_STRING("a stage holds 240 nodes at most", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_stage_canvas(1U, 1U));
    TEST_ASSERT_EQUAL_STRING("a stage holds 240 nodes at most", kode_error());
    TEST_ASSERT_TRUE(kode_node_remove(last));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_rect(1.0f, 1.0f, KODE_RED));
    TEST_ASSERT_TRUE(seen_wait(3U));
    screen_drop(s);
}

/** @brief The value the last frame gives @p prop of @p n; asserts it gives one. */
static int32_t frame_value(kode_node_t n, uint32_t prop)
{
    int32_t  a     = 0;
    uint32_t found = 0U;

    for ( uint32_t i = 0U; i < s_frame.count; i++ )
    {
        if ( (n == s_frame.change[i].node) && (prop == s_frame.change[i].prop) )
        {
            a = s_frame.change[i].a;
            found++;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(1U, found);
    return a;
}

TEST_CASE("a node added while frames are waited for shows with the frame that carries its properties", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    (void)frame_wait();
    const uint32_t before = atomic_load(&s_req_n);
    const kode_shape_t r  = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, r);
    TEST_ASSERT_TRUE(kode_node_set_position(r, 30.0f, 40.0f));
    /* Only the add goes at once, and hidden: nothing of it shows before the hand-over. */
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, s_last.op);
    TEST_ASSERT_EQUAL_INT32((int32_t)((uint32_t)KSTAGE_NODE_RECT | KODE_STAGE_ADD_HIDDEN), s_last.num[0]);
    frame_quiet(before + 1U);

    (void)frame_wait();
    TEST_ASSERT_EQUAL_INT32(1, frame_value(r, KODE_NODE_PROP_VISIBLE));
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(30.0f), frame_value(r, KODE_NODE_PROP_POSITION));
    TEST_ASSERT_EQUAL_INT32(KODE_RED, frame_value(r, KODE_NODE_PROP_COLOR));

    /* The app's own hiding before the frame wins. */
    const kode_group_t g = kode_screen_add_group();

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, g);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_set_visible(g, false));
    (void)frame_wait();
    TEST_ASSERT_EQUAL_INT32(0, frame_value(g, KODE_NODE_PROP_VISIBLE));
    screen_drop(s);
}

TEST_CASE("a node whose showing cannot be posted stays hidden and is not handed back", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_widget_t p = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();
    /* No memory for a frame, so each change goes by itself; then a full queue. */
    fake_psram_refuse(FILL_CALLS + 4U);
    atomic_store(&s_gated, true);
    fake_time_reset();
    uint32_t taken = 0U;

    while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
    {
        taken++;
    }
    TEST_ASSERT_TRUE(FILL_CALLS > taken);
    /* One place: the add takes it, its showing and the remove find none. */
    (void)xSemaphoreGive(s_credit);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_group());
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    fake_psram_refuse(0U);
    TEST_ASSERT_TRUE(gate_open(taken));

    /* The node stays hidden and keeps its place: 239 more fit, not 240. */
    for ( uint32_t i = 1U; i < STAGE_APP_NODES; i++ )
    {
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_group());
        TEST_ASSERT_TRUE(seen_wait(1U));
    }
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_group());
    TEST_ASSERT_EQUAL_STRING("a stage holds 240 nodes at most", kode_error());
    screen_drop(s);
}

TEST_CASE("a shape whose colour cannot be posted is not handed back", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_widget_t p = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(seen_wait(2U));
    atomic_store(&s_gated, true);
    fake_time_reset();
    uint32_t taken = 0U;

    while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
    {
        taken++;
    }
    TEST_ASSERT_TRUE(FILL_CALLS > taken);
    /* One place in the queue: the add takes it, the colour finds none. */
    (void)xSemaphoreGive(s_credit);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_rect(2.0f, 2.0f, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
    TEST_ASSERT_TRUE(gate_open(taken));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_group());
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

/* ---- Labels and stage canvases ------------------------------------------------ */

#define LABEL_GREY  0xDED7CD  /**< A new label's colour: the kit's text on the page. */
#define LABEL_LONG  127U      /**< The longest text a label takes. */
#define CANVAS_W    8U        /**< A stage canvas's width in these cases. */
#define CANVAS_H    5U        /**< Its height. */
#define FORTY_LABELS 40U      /**< Labels set in one frame: more than a screen's widgets. */
#define REFUSED_MASK_BYTES 262656U /**< A refused mask's bytes, 513 x 512. */
#define STAGE_CANVAS_PX(r, x, y) ((r).px[((uint32_t)(y) * (r).w) + (uint32_t)(x)]) /**< A stage canvas's pixel. */

/** @brief The change the last frame carries for @p prop of @p n; asserts there is one. */
static const kode_frame_change_t *frame_change_of(kode_node_t n, uint32_t prop)
{
    const kode_frame_change_t *found = NULL;

    for ( uint32_t i = 0U; i < s_frame.count; i++ )
    {
        if ( (n == s_frame.change[i].node) && (prop == s_frame.change[i].prop) )
        {
            found = &s_frame.change[i];
        }
    }
    TEST_ASSERT_NOT_NULL(found);
    return found;
}

TEST_CASE("a label is added with the kit's text colour, then its text; the same text posts nothing", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s     = kode_screen_make("Stage");
    uint32_t            first = 0U;

    TEST_ASSERT_TRUE(seen_wait(1U));
    first = atomic_load(&s_req_n);
    const kode_label_t l = kode_screen_add_label("Hi");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, l);
    TEST_ASSERT_TRUE(kode_stage_node_split(l, NULL, NULL, NULL));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, op_at(first));
    TEST_ASSERT_EQUAL_INT32((int32_t)KSTAGE_NODE_LABEL, s_nums[first % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_SET, op_at(first + 1U));
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_COLOR, s_nums[(first + 1U) % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_INT32(LABEL_GREY, s_nums[(first + 1U) % OPS_LOG_MAX][1]);
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_SET, s_last.op);
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_TEXT, s_last.num[0]);
    TEST_ASSERT_EQUAL_UINT32(l, (uint32_t)s_last.num[3]);
    TEST_ASSERT_EQUAL_STRING("Hi", s_last.text);

    /* The same text again: nothing to post. */
    uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_label_set_text(l, "Hi"));
    frame_quiet(before);

    /* Formatted in the caller's task. */
    TEST_ASSERT_TRUE(kode_label_set_text(l, "%d pts", 42));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_TEXT, s_last.num[0]);
    TEST_ASSERT_EQUAL_STRING("42 pts", s_last.text);

    /* An empty label posts its add and its colour, no text. */
    before = atomic_load(&s_req_n);
    const kode_label_t e = kode_screen_add_label("");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, e);
    TEST_ASSERT_TRUE(seen_wait(2U));
    frame_quiet(before + 2U);

    /* Once frames are waited for, the text goes through the frame's text storage. */
    (void)frame_wait();
    TEST_ASSERT_TRUE(kode_label_set_text(l, "Bye"));
    (void)frame_wait();
    const kode_frame_change_t *const c = frame_change_of(l, KODE_NODE_PROP_TEXT);

    TEST_ASSERT_TRUE(KODE_FRAME_TEXTS_MAX > c->text);
    TEST_ASSERT_EQUAL_STRING("Bye", s_frame.text[c->text]);
    screen_drop(s);
}

TEST_CASE("a label's text is refused at its length, and on a node that is no label", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_widget_t w = kode_screen_add_text("w");
    char                text[LABEL_LONG + 2U];

    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)memset(text, 'a', sizeof(text));
    text[LABEL_LONG] = '\0';

    const kode_label_t l = kode_screen_add_label(text);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, l);
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT32(LABEL_LONG, (uint32_t)strlen(s_last.text));

    const uint32_t before = atomic_load(&s_req_n);

    text[LABEL_LONG]      = 'b';
    text[LABEL_LONG + 1U] = '\0';
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_label(text));
    TEST_ASSERT_EQUAL_STRING("text is too long (127 bytes at most)", kode_error());
    TEST_ASSERT_FALSE(kode_label_set_text(l, "%s", text));
    TEST_ASSERT_EQUAL_STRING("text is too long (127 bytes at most)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_label(NULL));
    TEST_ASSERT_EQUAL_STRING("text is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_label_set_text(l, NULL));
    TEST_ASSERT_EQUAL_STRING("format is NULL", kode_error());
    frame_quiet(before);

    const kode_shape_t r = kode_screen_add_rect(1.0f, 1.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    const uint32_t after = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_label_set_text(r, "x"));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a label", kode_error());
    TEST_ASSERT_FALSE(kode_label_set_text(w, "x"));
    TEST_ASSERT_EQUAL_STRING("kode_widget_set_text() changes a widget's text", kode_error());
    TEST_ASSERT_FALSE(kode_label_set_text(s, "x"));
    TEST_ASSERT_EQUAL_STRING("a screen is no label", kode_error());
    TEST_ASSERT_FALSE(kode_label_set_text(0U, "x"));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());

    /* A label has no size of its own: its text gives it one. */
    TEST_ASSERT_FALSE(kode_node_set_size(l, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL_STRING("a label has no size of its own", kode_error());
    frame_quiet(after);

    /* Colour, scale, turn and opacity are a label's. */
    TEST_ASSERT_TRUE(kode_node_set_color(l, KODE_RED));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(l, KODE_NODE_PROP_COLOR, 0xFF0000, 0);
    TEST_ASSERT_TRUE(kode_node_set_scale(l, 2.0f, 2.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(l, KODE_NODE_PROP_SCALE, kode_f32_bits(2.0f), kode_f32_bits(2.0f));
    TEST_ASSERT_TRUE(kode_node_set_turn(l, 30.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(l, KODE_NODE_PROP_TURN, kode_f32_bits(30.0f), kode_f32_bits(0.0f));
    TEST_ASSERT_TRUE(kode_node_set_opacity(l, 128U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(l, KODE_NODE_PROP_OPACITY, 128, 0);
    TEST_ASSERT_TRUE(kode_node_set_mirror(l, true, false));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(l, KODE_NODE_PROP_MIRROR, 1, 0);
    screen_drop(s);
}

#define LABELS_PAST (KSTAGE_TEX_MAX + 1U) /**< One label more than the textures the screens hold. */

TEST_CASE("65 labels on the kept screens are all accepted", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    kode_label_t        l[LABELS_PAST];

    TEST_ASSERT_TRUE(seen_wait(1U));
    /* One label added and removed first: the stage's tables are taken and stay. */
    const kode_label_t first = kode_screen_add_label("");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, first);
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_node_remove(first));
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t start = held();

    /* A label's mask is its own: none counts a texture. */
    for ( uint32_t i = 0U; i < LABELS_PAST; i++ )
    {
        l[i] = kode_screen_add_label("x");
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, l[i]);
        TEST_ASSERT_TRUE(seen_wait(3U));
    }
    /* A text block each. */
    TEST_ASSERT_EQUAL_UINT32(start + LABELS_PAST, held());

    /* The text block goes with the node. */
    for ( uint32_t i = 0U; i < LABELS_PAST; i++ )
    {
        TEST_ASSERT_TRUE(kode_node_remove(l[i]));
        TEST_ASSERT_TRUE(seen_wait(1U));
    }
    TEST_ASSERT_EQUAL_UINT32(start, held());
    screen_drop(s);
}

TEST_CASE("a 65th sprite texture is still refused with the 64 textures words", "[kode_stage]")
{
    char key[STAGE_KEY_MAX];

    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    /* A label first: it takes none of the 64. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_label("x"));
    TEST_ASSERT_TRUE(seen_wait(3U));
    for ( uint32_t i = 0U; i < KSTAGE_TEX_MAX; i++ )
    {
        (void)snprintf(key, sizeof(key), "t%" PRIu32 ".png", i);
        kode_stage_tex_in_t t = stage_tex(key);

        TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add_sprite", KSTAGE_NODE_SPRITE, 0U, &t));
        TEST_ASSERT_TRUE(seen_wait(1U));
    }
    const uint32_t      before = atomic_load(&s_req_n);
    kode_stage_tex_in_t past   = stage_tex("t64.png");

    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_node_add("kode_stage_add_sprite", KSTAGE_NODE_SPRITE, 0U, &past));
    TEST_ASSERT_EQUAL_STRING("the screens hold 64 textures at most", kode_error());
    TEST_ASSERT_NULL(past.pixels);
    frame_quiet(before);
    screen_drop(s);
}

TEST_CASE("forty labels set between two waits reach the screen in one frame", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    kode_label_t        l[FORTY_LABELS];

    TEST_ASSERT_TRUE(seen_wait(1U));
    for ( uint32_t i = 0U; i < FORTY_LABELS; i++ )
    {
        l[i] = kode_screen_add_label("");
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, l[i]);
        TEST_ASSERT_TRUE(seen_wait(2U));
    }
    (void)frame_wait();
    const uint32_t before = atomic_load(&s_req_n);

    for ( uint32_t i = 0U; i < FORTY_LABELS; i++ )
    {
        TEST_ASSERT_TRUE(kode_label_set_text(l[i], "%" PRIu32, i));
    }
    /* Nothing is sent ahead: the frame holds every text. */
    frame_quiet(before);
    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(FORTY_LABELS, s_frame.count);
    for ( uint32_t i = 0U; i < FORTY_LABELS; i++ )
    {
        char want[KODE_WIDGET_TEXT_MAX];

        (void)snprintf(want, sizeof(want), "%" PRIu32, i);
        TEST_ASSERT_EQUAL_UINT32(l[i], s_frame.change[i].node);
        TEST_ASSERT_EQUAL_STRING(want, frame_text(i));
    }
    screen_drop(s);
}

TEST_CASE("a label whose colour or text cannot be posted is not handed back", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_widget_t p = kode_screen_add_text("0");

    TEST_ASSERT_TRUE(seen_wait(2U));
    for ( uint32_t room = 1U; room <= 2U; room++ )
    {
        atomic_store(&s_gated, true);
        fake_time_reset();
        uint32_t taken = 0U;

        while ( (FILL_CALLS > taken) && kode_widget_set_text(p, "%" PRIu32, taken) )
        {
            taken++;
        }
        TEST_ASSERT_TRUE(FILL_CALLS > taken);
        /* Room for the add alone, then for the add and its colour: the next post finds none. */
        for ( uint32_t i = 0U; i < room; i++ )
        {
            (void)xSemaphoreGive(s_credit);
        }
        TEST_ASSERT_TRUE(seen_wait(room));
        TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_label("x"));
        TEST_ASSERT_EQUAL_STRING("the screen is busy", kode_error());
        TEST_ASSERT_TRUE(gate_open(taken));
    }
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_label("y"));
    TEST_ASSERT_TRUE(seen_wait(3U));
    screen_drop(s);
}

/** @brief A refusal word of a serial and a reason, as the glass answers it. */
#define REFUSAL_WORD(serial, why) (((uint32_t)(serial) << KODE_STAGE_REFUSAL_WHY_BITS) | (uint32_t)(why))

/** @brief Wait with the fake answering a refusal word and a refused text's bytes, then answering none. */
static void wait_refused(uint32_t word, uint32_t bytes)
{
    atomic_store(&s_refused, word);
    atomic_store(&s_refused_bytes, bytes);
    (void)kode_screen_wait_frame();
    TEST_ASSERT_TRUE(seen_wait(1U));
    atomic_store(&s_refused, 0U);
    atomic_store(&s_refused_bytes, 0U);
}

/** @brief The same text set again on @p l reaches the next frame, once. */
static void text_posts_again(kode_label_t l, const char *text)
{
    TEST_ASSERT_TRUE(kode_label_set_text(l, "%s", text));
    (void)frame_wait();
    TEST_ASSERT_EQUAL_STRING(text, s_frame.text[frame_change_of(l, KODE_NODE_PROP_TEXT)->text]);
    TEST_ASSERT_TRUE(kode_label_set_text(l, "%s", text));
    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(0U, s_frame.count);
}

TEST_CASE("a label's text refused at the frame is said with its bytes and cause, and posts again when set again", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_label_t  l = kode_screen_add_label("big");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, l);
    TEST_ASSERT_TRUE(seen_wait(3U));
    (void)frame_wait();

    /* Too large: no word, the bytes alone. Which label is not said: the same text posts again. */
    wait_refused(0U, REFUSED_MASK_BYTES);
    TEST_ASSERT_EQUAL_STRING("a label's text was not drawn: its mask of 262656 bytes is wider or taller than "
                             "502 pixels", kode_error());
    text_posts_again(l, "big");

    /* No memory for it. */
    wait_refused(0U, REFUSED_MASK_BYTES | KODE_STAGE_TEXT_NO_MEMORY);
    TEST_ASSERT_EQUAL_STRING("a label's text was not drawn: no memory was free for its mask of 262656 bytes",
                             kode_error());
    text_posts_again(l, "big");
    screen_drop(s);
}

TEST_CASE("a label's text refused with another refusal: the text said first, the word at the next wait", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_label_t  l = kode_screen_add_label("big");

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, l);
    TEST_ASSERT_TRUE(seen_wait(3U));
    (void)frame_wait();

    /* A node with the text: too long together, the text first, the node at the next wait. */
    wait_refused(REFUSAL_WORD(9U, KODE_STAGE_REFUSED_NODE), REFUSED_MASK_BYTES | KODE_STAGE_TEXT_NO_MEMORY);
    TEST_ASSERT_EQUAL_STRING("a label's text was not drawn: no memory was free for its mask of 262656 bytes",
                             kode_error());
    wait_refused(0U, 0U);
    TEST_ASSERT_EQUAL_STRING("the screen refused part of what it shows: no memory for a stage node, its texture,"
                             " its stage or the widgets' stage",
                             kode_error());
    text_posts_again(l, "big");

    /* The frames' refusal with the text, its word carried at every answer: said once, after the text. */
    wait_refused(REFUSAL_WORD(10U, KODE_STAGE_REFUSED_GLASS), REFUSED_MASK_BYTES);
    TEST_ASSERT_EQUAL_STRING("a label's text was not drawn: its mask of 262656 bytes is wider or taller than "
                             "502 pixels", kode_error());
    wait_refused(REFUSAL_WORD(10U, KODE_STAGE_REFUSED_GLASS), 0U);
    TEST_ASSERT_EQUAL_STRING("the frame was not shown: the display did not take the frame, or the glass draws no frame",
                             kode_error());
    atomic_store(&s_refused, REFUSAL_WORD(10U, KODE_STAGE_REFUSED_GLASS));
    (void)kode_screen_wait_frame();
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(1U));
    atomic_store(&s_refused, 0U);
    text_posts_again(l, "big");
    screen_drop(s);
}

TEST_CASE("a frames' refusal said once stays said across a refused node", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    wait_refused(REFUSAL_WORD(12U, KODE_STAGE_REFUSED_GLASS), 0U);
    TEST_ASSERT_EQUAL_STRING("the frame was not shown: the display did not take the frame, or the glass draws no frame",
                             kode_error());
    wait_refused(REFUSAL_WORD(13U, KODE_STAGE_REFUSED_NODE), 0U);
    TEST_ASSERT_EQUAL_STRING("the screen refused part of what it shows: no memory for a stage node, its texture,"
                             " its stage or the widgets' stage",
                             kode_error());
    /* The same frames' refusal, still lasting: nothing new. */
    wait_refused(REFUSAL_WORD(12U, KODE_STAGE_REFUSED_GLASS), 0U);
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    screen_drop(s);
}

TEST_CASE("a stage canvas takes the draw calls in its pixels and is freed with its node", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t      before = held();
    const kode_canvas_t c      = kode_screen_add_stage_canvas(CANVAS_W, CANVAS_H);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, c);
    TEST_ASSERT_TRUE(kode_stage_node_split(c, NULL, NULL, NULL));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_ADD, s_last.op);
    TEST_ASSERT_EQUAL_INT32((int32_t)KSTAGE_NODE_CANVAS, s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(0, s_last.num[3]);
    TEST_ASSERT_NULL(s_last.pixels);

    kode_canvasbuf_t *const b = kode_canvasbuf_find(c);

    TEST_ASSERT_NOT_NULL(b);
    const kode_raster_t r = kode_canvasbuf_view(b);

    TEST_ASSERT_EQUAL_UINT32(CANVAS_W, r.w);
    TEST_ASSERT_EQUAL_UINT32(CANVAS_H, r.h);
    for ( uint32_t i = 0U; i < (CANVAS_W * CANVAS_H); i++ )
    {
        TEST_ASSERT_EQUAL_HEX16(0U, r.px[i]);
    }

    /* A draw lands in the pixels and marks the canvas once; none waits for a frame. */
    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(b));
    TEST_ASSERT_TRUE(kode_draw_pixel(c, 2, 1, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(0xF800U, r.px[(1U * CANVAS_W) + 2U]);
    TEST_ASSERT_TRUE(kode_canvasbuf_take_dirty(b));
    TEST_ASSERT_FALSE(kode_canvasbuf_take_dirty(b));
    TEST_ASSERT_TRUE(kode_draw_text(c, 3, 2, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_HEX16(0xF800U, r.px[(2U * CANVAS_W) + 3U]);

    /* Every draw call lands on it, as on a widget canvas. */
    TEST_ASSERT_TRUE(kode_draw_line(c, 0, 4, 2, 4, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(0xF800U, STAGE_CANVAS_PX(r, 1, 4));
    TEST_ASSERT_TRUE(kode_draw_rect(c, 4, 0, 3, 3, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(0xF800U, STAGE_CANVAS_PX(r, 4, 0));
    TEST_ASSERT_EQUAL_HEX16(0U, STAGE_CANVAS_PX(r, 5, 1));
    TEST_ASSERT_TRUE(kode_fill_rect(c, 4, 0, 3, 3, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(0xF800U, STAGE_CANVAS_PX(r, 5, 1));
    TEST_ASSERT_TRUE(kode_fill_rect(c, 0, 0, (int32_t)CANVAS_W, (int32_t)CANVAS_H, KODE_BLACK));
    TEST_ASSERT_TRUE(kode_draw_circle(c, 3, 2, 1, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(0xF800U, STAGE_CANVAS_PX(r, 4, 2));
    TEST_ASSERT_EQUAL_HEX16(0U, STAGE_CANVAS_PX(r, 3, 2));
    TEST_ASSERT_TRUE(kode_fill_circle(c, 3, 2, 1, KODE_RED));
    TEST_ASSERT_EQUAL_HEX16(0xF800U, STAGE_CANVAS_PX(r, 3, 2));
    TEST_ASSERT_TRUE(kode_draw_pixels(c, 5, 3, 3, 2, BLOCK_PX, 4U));
    TEST_ASSERT_EQUAL_HEX16(0x1111U, STAGE_CANVAS_PX(r, 5, 3));
    TEST_ASSERT_EQUAL_HEX16(0x6666U, STAGE_CANVAS_PX(r, 7, 4));

    /* It has no size and no colour of its own. */
    TEST_ASSERT_FALSE(kode_node_set_size(c, 4.0f, 4.0f));
    TEST_ASSERT_EQUAL_STRING("a canvas has no size of its own", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_color(c, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a canvas has no colour", kode_error());

    /* It moves, turns and fades as any node. */
    TEST_ASSERT_TRUE(kode_node_set_turn(c, 90.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(c, KODE_NODE_PROP_TURN, kode_f32_bits(90.0f), kode_f32_bits(0.0f));

    /* Removed: the draws are refused at once, the pixels freed with the node. */
    TEST_ASSERT_TRUE(kode_node_remove(c));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_draw_pixel(c, 0, 0, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_FALSE(kode_draw_text(c, 0, 0, "x", KODE_RED, KODE_ALIGN_LEFT));
    TEST_ASSERT_EQUAL_STRING("no such canvas", kode_error());
    TEST_ASSERT_NULL(kode_canvasbuf_find(c));
    TEST_ASSERT_EQUAL_UINT32(before, held());

    /* A screen that goes takes its stage canvases with it. */
    const kode_canvas_t d = kode_screen_add_stage_canvas(CANVAS_W, CANVAS_H);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, d);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_NULL(kode_canvasbuf_find(d));
    screen_drop(s);
    TEST_ASSERT_NULL(kode_canvasbuf_find(d));
    TEST_ASSERT_FALSE(kode_draw_pixel(d, 0, 0, KODE_RED));
}

TEST_CASE("a stage canvas's size is checked, and no memory for it names the bytes", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_group());
    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);
    const uint32_t kept   = held();

    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_stage_canvas(0U, CANVAS_H));
    TEST_ASSERT_EQUAL_STRING("a stage canvas is 1 to 410 wide and 1 to 502 high", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_stage_canvas(KODE_CANVAS_WIDTH_MAX + 1U, CANVAS_H));
    TEST_ASSERT_EQUAL_STRING("a stage canvas is 1 to 410 wide and 1 to 502 high", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_stage_canvas(CANVAS_W, KODE_CANVAS_HEIGHT_MAX + 1U));
    TEST_ASSERT_EQUAL_STRING("a stage canvas is 1 to 410 wide and 1 to 502 high", kode_error());

    /* The pixels refused: their bytes are named. */
    fake_psram_refuse_after(1U, 1U);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_stage_canvas(CANVAS_W, CANVAS_H));
    TEST_ASSERT_EQUAL_STRING("out of memory (80 bytes)", kode_error());
    TEST_ASSERT_EQUAL_UINT32(kept, held());

    /* The record refused: its own bytes, not the pixels'. */
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_stage_canvas(CANVAS_W, CANVAS_H));
    TEST_ASSERT_EQUAL_INT(0, strncmp("out of memory (", kode_error(), strlen("out of memory (")));
    TEST_ASSERT_NOT_EQUAL(0, strcmp("out of memory (80 bytes)", kode_error()));
    TEST_ASSERT_EQUAL_UINT32(kept, held());
    frame_quiet(before);

    /* The largest fits. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_screen_add_stage_canvas(KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX));
    TEST_ASSERT_TRUE(seen_wait(1U));
    screen_drop(s);
}

/* ---- A finger landing on a stage node ------------------------------------------ */

/** @brief A side of the rectangles the touched cases add, stage pixels. */
#define TOUCH_BOX 20.0f

/** @brief A point a quarter of TOUCH_BOX inside a box at the origin; a full-glass stage is fitted one to one. */
#define TOUCH_IN ((int16_t)(TOUCH_BOX / 4.0f))

/** @brief A point a box at the origin does not hold. */
#define TOUCH_OUT ((int16_t)(TOUCH_BOX * 2.0f))

/**
 * @brief One touch sample through the press, as the screen's Active Object
 *        hands it with the holder's screen shown and nothing over it, and
 *        each TOUCHED act sent as the Active Object sends it.
 * @param p      The contact.
 * @param h      The shown screen's holder.
 * @param t      The sample.
 * @param parked The glass is dark.
 * @return true when node_touched was queued.
 */
static bool touch_feed(kode_press_t *p, const kode_stage_screen_t *h, const TouchEvt *t, bool parked)
{
    const kode_press_glass_t g = { .parked = parked, .app = h, .slot = h->slot, .gen = 1U,
                                   .glass_w = KBSP_LCD_H_RES, .glass_h = KBSP_LCD_V_RES };
    kode_press_out_t out[KODE_PRESS_OUT_MAX];
    const uint32_t   n    = kode_press_sample(p, &g, t, 0U, out, KODE_PRESS_OUT_MAX);
    bool             sent = false;

    for ( uint32_t i = 0U; i < n; i++ )
    {
        if ( KODE_PRESS_DO_TOUCHED == out[i].act )
        {
            sent = kode_event_push_touched(out[i].node, t->x, t->y);
        }
    }
    return sent;
}

/** @brief Which listener sig_gate() records as. */
#define SIG_GATE 7

/** @brief Lets sig_gate() go on. */
static SemaphoreHandle_t s_gate;

/** @brief A listener that records its call, then holds the listener task until s_gate is given. */
static void sig_gate(const kode_event_t *e)
{
    sig_record(SIG_GATE, e);
    (void)xSemaphoreTake(s_gate, pdMS_TO_TICKS(TEST_WAIT_MS));
}

/** @brief A touch sample at a glass point. */
static TouchEvt touch_at(int16_t x, int16_t y, bool pressed)
{
    TouchEvt t;

    (void)memset(&t, 0, sizeof(t));
    t.x       = x;
    t.y       = y;
    t.pressed = pressed;
    return t;
}

/**
 * @brief The Active Object's side of a stage node the app made: a holder for
 *        its screen, on a stage of @p w by @p h_px, with the node built in it
 *        as a rectangle of TOUCH_BOX at the origin.
 */
static kode_stage_screen_t *touch_holder_sized(kode_stages_t *e, kode_node_t n, uint32_t w, uint32_t h_px)
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;

    TEST_ASSERT_TRUE(kode_stage_node_split(n, &slot, &gen, &place));
    kode_stage_screen_t *const h = kode_stage_screen_make(e, slot, w, h_px);

    TEST_ASSERT_NOT_NULL(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_add(h, place, gen, KSTAGE_NODE_RECT, 0U, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, n, KODE_NODE_PROP_SIZE, kode_f32_bits(TOUCH_BOX),
                                                     kode_f32_bits(TOUCH_BOX)));
    return h;
}

/** @brief touch_holder_sized() on a stage the size of the glass. */
static kode_stage_screen_t *touch_holder(kode_stages_t *e, kode_node_t n)
{
    return touch_holder_sized(e, n, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
}

TEST_CASE("node_touched connects on every kind of stage node but a group or a line, and on nothing else", "[kode_stage]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("Stage");
    const kode_widget_t b = kode_screen_add_button("B");

    TEST_ASSERT_TRUE(seen_wait(2U));
    kode_png_t          png = picture(STAGE_TEX_SIDE, STAGE_TEX_SIDE);
    const kode_node_t   nodes[] = {
        kode_stage_sprite_add("flash/t.png", &png),
        kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED),
        kode_screen_add_circle(TOUCH_BOX, KODE_RED),
        kode_screen_add_label("L"),
        kode_screen_add_stage_canvas(CANVAS_W, CANVAS_H),
    };
    const kode_node_t   g  = kode_screen_add_group();
    const kode_node_t   ln = kode_screen_add_line(TOUCH_BOX, TOUCH_BOX, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(15U));
    for ( uint32_t i = 0U; i < (sizeof(nodes) / sizeof(nodes[0])); i++ )
    {
        TEST_ASSERT_NOT_EQUAL_UINT32(0U, nodes[i]);
        TEST_ASSERT_TRUE(kode_node_connect(nodes[i], KODE_EVENT_NODE_TOUCHED, &sig_a));
        TEST_ASSERT_TRUE(kode_node_disconnect(nodes[i], "NODE_TOUCHED"));
    }

    /* A group is never touched: its children are. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, g);
    TEST_ASSERT_FALSE(kode_node_connect(g, KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a group is not touched: connect its children", kode_error());
    TEST_ASSERT_FALSE(kode_node_disconnect(g, KODE_EVENT_NODE_TOUCHED));
    TEST_ASSERT_EQUAL_STRING("a group is not touched: connect its children", kode_error());

    /* Nor is a line: a touch finds what lies under it. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, ln);
    TEST_ASSERT_FALSE(kode_node_connect(ln, KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a line is not touched", kode_error());

    const kode_node_t r = nodes[1];

    TEST_ASSERT_FALSE(kode_node_disconnect(r, KODE_EVENT_NODE_TOUCHED));
    TEST_ASSERT_EQUAL_STRING("no listener is connected to 'node_touched' of this node", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(r, "touched", &sig_a));
    TEST_ASSERT_EQUAL_STRING("unknown signal 'touched'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(r, KODE_EVENT_NODE_PRESSED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a stage node does not send 'node_pressed'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(r, KODE_EVENT_SCREEN_SHOWN, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a stage node does not send 'screen_shown'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, NULL));
    TEST_ASSERT_EQUAL_STRING("listener is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(r, NULL, &sig_a));
    TEST_ASSERT_EQUAL_STRING("signal is NULL", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(r, "node_tapped", &sig_a));
    TEST_ASSERT_EQUAL_STRING("unknown signal 'node_tapped'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(b, KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a widget does not send 'node_touched'", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(s, KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("a screen does not send 'node_touched'", kode_error());

    /* A stage node that is no more, or never was. */
    TEST_ASSERT_TRUE(kode_node_remove(r));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_FALSE(kode_node_disconnect(r, KODE_EVENT_NODE_TOUCHED));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_FALSE(kode_node_connect(kode_stage_node_make(slot_of(s), KODE_STAGE_GEN_MASK, KSTAGE_NODES_MAX - 1U),
                                        KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    screen_drop(s);
}

TEST_CASE("the touch samples send node_touched on each landing alone, while the glass is lit", "[kode_stage]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, &sig_a));
    kode_stages_t *const       e = kode_stages_create();
    kode_stage_screen_t *const h = touch_holder(e, r);
    kode_press_t               p;

    /* Each sample in the order AO_Touch publishes them. */
    const struct {
        TouchEvt t;      /* The sample. */
        bool     parked; /* The glass is dark. */
        bool     sent;   /* It sends node_touched. */
    } run[] = {
        { touch_at(TOUCH_IN, TOUCH_IN, true), false, true },          /* down on the box */
        { touch_at(TOUCH_IN + 1, TOUCH_IN, true), false, false },     /* a move */
        { touch_at(TOUCH_IN + 1, TOUCH_IN, false), false, false },    /* the lift */
        { touch_at(TOUCH_IN, TOUCH_IN, true), true, false },          /* down on a dark glass */
        { touch_at(TOUCH_IN, TOUCH_IN, false), false, false },        /* its lift */
        { touch_at(TOUCH_OUT, TOUCH_OUT, true), false, false },       /* down beside the box */
        { touch_at(TOUCH_OUT, TOUCH_OUT, false), false, false },      /* its lift */
        { touch_at(TOUCH_IN, TOUCH_IN, true), false, true },          /* a second landing after a lift */
    };
    uint32_t sent = 0U;

    (void)memset(&p, 0, sizeof(p));
    for ( uint32_t i = 0U; i < (sizeof(run) / sizeof(run[0])); i++ )
    {
        TEST_ASSERT_EQUAL(run[i].sent, touch_feed(&p, h, &run[i].t, run[i].parked));
        if ( run[i].sent )
        {
            sent++;
        }
    }
    TEST_ASSERT_TRUE(sig_wait(sent));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(sent, atomic_load(&s_sig_n));
    for ( uint32_t i = 0U; i < sent; i++ )
    {
        TEST_ASSERT_EQUAL_INT(1, s_sig[i].who);
        TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_TOUCHED, s_sig[i].name);
        TEST_ASSERT_EQUAL_UINT32(r, s_sig[i].node);
        TEST_ASSERT_EQUAL_INT16(TOUCH_IN, s_sig[i].x);
        TEST_ASSERT_EQUAL_INT16(TOUCH_IN, s_sig[i].y);
    }

    /* No holder: no node is found. */
    TEST_ASSERT_EQUAL_UINT32(0U, kode_stage_screen_hit(NULL, TOUCH_IN, TOUCH_IN, KBSP_LCD_H_RES, KBSP_LCD_V_RES));
    screen_drop(s);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

/** @brief The width of the half stage of the touched cases: the glass shows it twice as large. */
#define TOUCH_HALF_W ((uint32_t)KBSP_LCD_H_RES / 2U)

/** @brief Its height. */
#define TOUCH_HALF_H ((uint32_t)KBSP_LCD_V_RES / 2U)

/** @brief A glass column a box at the origin of the half stage holds, past the box's own side in stage pixels. */
#define TOUCH_HALF_X ((int16_t)(TOUCH_BOX * 1.5f))

/** @brief Another, for the second landing. */
#define TOUCH_HALF_X2 ((int16_t)(TOUCH_BOX * 1.75f))

/** @brief A glass row the box holds, apart from the columns so a swap shows. */
#define TOUCH_HALF_Y ((int16_t)(TOUCH_BOX / 2.0f))

TEST_CASE("node_touched carries the landing's point in glass pixels, on a smaller stage and at opacity 0", "[kode_stage]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, &sig_a));
    kode_stages_t *const       e = kode_stages_create();
    kode_stage_screen_t *const h = touch_holder_sized(e, r, TOUCH_HALF_W, TOUCH_HALF_H);
    kode_press_t               p;
    const TouchEvt down = touch_at(TOUCH_HALF_X, TOUCH_HALF_Y, true);
    const TouchEvt lift = touch_at(TOUCH_HALF_X, TOUCH_HALF_Y, false);

    /* Drawn: the stage point is half the glass's, the event keeps the glass's. */
    (void)memset(&p, 0, sizeof(p));
    TEST_ASSERT_TRUE(touch_feed(&p, h, &down, false));
    TEST_ASSERT_FALSE(touch_feed(&p, h, &lift, false));

    /* At opacity 0 it draws nothing and still takes the landing, with its point. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_screen_set(h, r, KODE_NODE_PROP_OPACITY, 0, 0));
    const TouchEvt down2 = touch_at(TOUCH_HALF_X2, TOUCH_HALF_Y + 1, true);

    TEST_ASSERT_TRUE(touch_feed(&p, h, &down2, false));
    TEST_ASSERT_TRUE(sig_wait(2U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(2U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_TOUCHED, s_sig[0].name);
    TEST_ASSERT_EQUAL_UINT32(r, s_sig[0].node);
    TEST_ASSERT_EQUAL_INT16(TOUCH_HALF_X, s_sig[0].x);
    TEST_ASSERT_EQUAL_INT16(TOUCH_HALF_Y, s_sig[0].y);
    TEST_ASSERT_EQUAL_INT32(0, s_sig[0].value);
    TEST_ASSERT_EQUAL_UINT32(r, s_sig[1].node);
    TEST_ASSERT_EQUAL_INT16(TOUCH_HALF_X2, s_sig[1].x);
    TEST_ASSERT_EQUAL_INT16(TOUCH_HALF_Y + 1, s_sig[1].y);

    screen_drop(s);
    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a landing on a stage node reaches its listener with the app's handle, and only while it lives", "[kode_stage]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, &sig_a));
    kode_stages_t *const       e = kode_stages_create();
    kode_stage_screen_t *const h = touch_holder(e, r);
    uint32_t                   place = 0U;

    TEST_ASSERT_TRUE(kode_stage_node_split(r, NULL, NULL, &place));
    const uint32_t hit = kode_stage_screen_hit(h, TOUCH_IN, TOUCH_IN, KBSP_LCD_H_RES, KBSP_LCD_V_RES);

    TEST_ASSERT_EQUAL_UINT32(r, hit);
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, hit, 0));
    TEST_ASSERT_TRUE(sig_wait(1U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT(1, s_sig[0].who);
    TEST_ASSERT_EQUAL_STRING(KODE_EVENT_NODE_TOUCHED, s_sig[0].name);
    TEST_ASSERT_EQUAL_UINT32(r, s_sig[0].node);

    /* Removed: an event still queued for it reaches nobody. */
    TEST_ASSERT_TRUE(kode_node_remove(r));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r, 0));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));

    /* A new node in its place starts with no listener, and the old handle names nothing. */
    const kode_shape_t r2    = kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED);
    uint32_t           place2 = KSTAGE_NODES_MAX;

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_stage_node_split(r2, NULL, NULL, &place2));
    TEST_ASSERT_EQUAL_UINT32(place, place2);
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r2, 0));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_TRUE(kode_node_connect(r2, KODE_EVENT_NODE_TOUCHED, &sig_b));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r, 0));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r2, 0));
    TEST_ASSERT_TRUE(sig_wait(1U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(2U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT(2, s_sig[1].who);
    TEST_ASSERT_EQUAL_UINT32(r2, s_sig[1].node);

    /* Its screen removed takes the connection along. */
    screen_drop(s);
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r2, 0));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(2U, atomic_load(&s_sig_n));

    kode_stage_screen_free(h);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a group removed takes its children's node_touched along", "[kode_stage]")
{
    signals_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_node_t  g = kode_screen_add_group();
    const kode_shape_t r = kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_TRUE(kode_node_set_parent(r, g));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r, 0));
    TEST_ASSERT_TRUE(sig_wait(1U));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));

    TEST_ASSERT_TRUE(kode_node_remove(g));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r, 0));
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_FALSE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, &sig_a));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    screen_drop(s);
}

TEST_CASE("an event queued for a stage node reaches nobody once a new screen takes its slot and place", "[kode_stage]")
{
    signals_case();
    if ( NULL == s_gate )
    {
        s_gate = xSemaphoreCreateBinary();
    }
    const kode_screen_t s = kode_screen_make("Old");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_connect(r, KODE_EVENT_NODE_TOUCHED, &sig_gate));

    /* The first event holds the listener task; the second waits behind it. */
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r, 0));
    TEST_ASSERT_TRUE(sig_wait(1U));
    TEST_ASSERT_TRUE(kode_event_push_node(KODE_EVENT_NODE_TOUCHED, r, 0));

    /* The screen goes, and a new one takes its slot with a node at the same place, connected. */
    screen_drop(s);
    const kode_screen_t s2 = kode_screen_make("New");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r2 = kode_screen_add_rect(TOUCH_BOX, TOUCH_BOX, KODE_RED);
    uint32_t           place  = KSTAGE_NODES_MAX;
    uint32_t           place2 = 0U;

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_UINT32(slot_of(s), slot_of(s2));
    TEST_ASSERT_TRUE(kode_stage_node_split(r, NULL, NULL, &place));
    TEST_ASSERT_TRUE(kode_stage_node_split(r2, NULL, NULL, &place2));
    TEST_ASSERT_EQUAL_UINT32(place, place2);
    TEST_ASSERT_TRUE(kode_node_connect(r2, KODE_EVENT_NODE_TOUCHED, &sig_b));

    (void)xSemaphoreGive(s_gate);
    sig_settle();
    TEST_ASSERT_EQUAL_UINT32(1U, atomic_load(&s_sig_n));
    TEST_ASSERT_EQUAL_INT(SIG_GATE, s_sig[0].who);
    screen_drop(s2);
}


/* ---- A sprite's picture and frames ---- */

#define STRIP_W 8U /**< A picture of frames' width: four of 2 x 2 across, two rows. */
#define STRIP_H 4U /**< Its height. */

TEST_CASE("a sprite cut into frames shows one by a property change that waits for the frame, the last kept",
          "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(STRIP_W, STRIP_H);
    const kode_sprite_t a   = kode_stage_sprite_add("flash/f.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, a);
    TEST_ASSERT_TRUE(seen_wait(1U));

    /* Before the first wait a change goes at once. */
    TEST_ASSERT_TRUE(kode_sprite_set_frames(a, 4U, 2U));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(a, KODE_NODE_PROP_FRAME, 0, (int32_t)(4U | (2U << KODE_NODE_FRAME_ROWS_SHIFT)));
    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 7U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(a, KODE_NODE_PROP_FRAME, 7, (int32_t)(4U | (2U << KODE_NODE_FRAME_ROWS_SHIFT)));

    /* After it, frames shown in one frame travel as one change, the last. */
    (void)frame_wait();

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 1U));
    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 2U));
    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 3U));
    frame_quiet(before);
    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(1U, s_frame.count);
    TEST_ASSERT_EQUAL_UINT32(a, s_frame.change[0].node);
    TEST_ASSERT_EQUAL_UINT32(KODE_NODE_PROP_FRAME, s_frame.change[0].prop);
    TEST_ASSERT_EQUAL_INT32(3, s_frame.change[0].a);
    TEST_ASSERT_EQUAL_INT32((int32_t)(4U | (2U << KODE_NODE_FRAME_ROWS_SHIFT)), s_frame.change[0].b);

    /* A new cut and a frame of it in one frame: one change carries both. */
    TEST_ASSERT_TRUE(kode_sprite_set_frames(a, 2U, 1U));
    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 1U));
    (void)frame_wait();
    TEST_ASSERT_EQUAL_UINT32(1U, s_frame.count);
    TEST_ASSERT_EQUAL_INT32(1, s_frame.change[0].a);
    TEST_ASSERT_EQUAL_INT32((int32_t)(2U | (1U << KODE_NODE_FRAME_ROWS_SHIFT)), s_frame.change[0].b);
    screen_drop(s);
}

TEST_CASE("a cut of 0, one that does not divide the picture, a frame past the last and a node that is no sprite are refused",
          "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(STRIP_W, STRIP_H);
    const kode_sprite_t a   = kode_stage_sprite_add("flash/f.png", &png);
    const kode_node_t   r   = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);
    const kode_widget_t w   = kode_screen_add_text("w");

    TEST_ASSERT_TRUE(seen_wait(3U));

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_sprite_set_frames(a, 0U, 2U));
    TEST_ASSERT_EQUAL_STRING("a sprite's columns and rows are 1 or more", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_frames(a, 4U, 0U));
    TEST_ASSERT_EQUAL_STRING("a sprite's columns and rows are 1 or more", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_frames(a, 3U, 1U));
    TEST_ASSERT_EQUAL_STRING("a picture of 8 x 4 does not cut into 3 x 1 equal frames", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_frame(a, 1U));
    TEST_ASSERT_EQUAL_STRING("frame 1 is past the sprite's last, 0", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_frames(r, 1U, 1U));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a sprite", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_frame(w, 0U));
    TEST_ASSERT_EQUAL_STRING("a widget is no sprite", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_frame(s, 0U));
    TEST_ASSERT_EQUAL_STRING("a screen is no sprite", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_frame(0U, 0U));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_image(r, "flash/f.png"));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a sprite", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_image(a, NULL));
    TEST_ASSERT_EQUAL_STRING("path is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* Cut 4 x 2, the last frame is 7. */
    TEST_ASSERT_TRUE(kode_sprite_set_frames(a, 4U, 2U));
    TEST_ASSERT_FALSE(kode_sprite_set_frame(a, 8U));
    TEST_ASSERT_EQUAL_STRING("frame 8 is past the sprite's last, 7", kode_error());

    /* A removed sprite names nothing. */
    TEST_ASSERT_TRUE(kode_node_remove(a));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_FALSE(kode_sprite_set_frame(a, 0U));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    screen_drop(s);
}

TEST_CASE("another picture keeps the sprite's frames, is posted at once, and the one before is let go",
          "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(STRIP_W, STRIP_H);
    const kode_sprite_t a   = kode_stage_sprite_add("flash/f.png", &png);

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_sprite_set_frames(a, 4U, 2U));
    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 6U));
    TEST_ASSERT_TRUE(seen_wait(2U));
    (void)frame_wait();

    /* 16 x 8 cuts into the same 4 x 2: posted now, not with the frame; the first file let go. */
    kode_png_t big = picture(2U * STRIP_W, 2U * STRIP_H);

    TEST_ASSERT_TRUE(kode_stage_sprite_image(a, "flash/g.png", &big));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_NULL(big.rgba);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_IMAGE, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(a, (uint32_t)s_last.num[3]);
    TEST_ASSERT_EQUAL_UINT32(kode_stage_tex_word(2U * STRIP_W, 2U * STRIP_H, KSTAGE_FMT_BGRA8888),
                             (uint32_t)s_last.num[1]);
    TEST_ASSERT_EQUAL_STRING("flash/g.png", s_last.text);
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/g.png"));
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/f.png"));

    /* The frame it showed is still a frame of it; the cut still bounds it. */
    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 7U));
    TEST_ASSERT_FALSE(kode_sprite_set_frame(a, 8U));

    /* The file it shows: nothing posted, nothing read. */
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_sprite_set_image(a, "flash/g.png"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* A picture its frames do not cut: refused, the picture it had kept, nothing posted. */
    kode_png_t odd  = picture(6U, 4U);
    const uint32_t kept = held();

    TEST_ASSERT_FALSE(kode_stage_sprite_image(a, "flash/h.png", &odd));
    TEST_ASSERT_EQUAL_STRING("flash/h.png is 6 x 4: it does not cut into the sprite's 4 x 2 frames", kode_error());
    TEST_ASSERT_NULL(odd.rgba);
    TEST_ASSERT_EQUAL_UINT32(kept - 1U, held());
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/h.png"));
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/g.png"));
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* Too large a side: as the sprite's own add says it. */
    kode_png_t wide = picture(KDRV_COMPOSE_SIDE_MAX + 1U, 1U);

    TEST_ASSERT_FALSE(kode_stage_sprite_image(a, "flash/w.png", &wide));
    TEST_ASSERT_EQUAL_STRING("flash/w.png is 503 x 1: a sprite is 1 to 502 pixels a side", kode_error());
    TEST_ASSERT_NULL(wide.rgba);

    /* No file: the reader's words, the picture kept. */
    TEST_ASSERT_FALSE(kode_sprite_set_image(a, "flash/nope.png"));
    TEST_ASSERT_EQUAL_INT(0, strncmp("flash/nope.png: ", kode_error(), strlen("flash/nope.png: ")));
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/g.png"));
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a sprite given a file another sprite shows shares its texture and reads nothing", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          one = picture(STRIP_W, STRIP_H);
    kode_png_t          two = picture(STRIP_W, STRIP_H);
    const kode_sprite_t a   = kode_stage_sprite_add("flash/a.png", &one);
    const kode_sprite_t b   = kode_stage_sprite_add("flash/b.png", &two);

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_sprite_set_frames(a, 4U, 1U));
    TEST_ASSERT_TRUE(seen_wait(1U));

    /* No such file is on the medium: b shows the one a holds, with no pixels. */
    TEST_ASSERT_TRUE(kode_sprite_set_image(b, "flash/a.png"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_IMAGE, s_last.op);
    TEST_ASSERT_NULL(s_last.pixels);
    TEST_ASSERT_EQUAL_STRING("flash/a.png", s_last.text);
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/b.png"));

    /* Each keeps its own frames: a cut 4 x 1, b whole. */
    TEST_ASSERT_TRUE(kode_sprite_set_frame(a, 3U));
    TEST_ASSERT_FALSE(kode_sprite_set_frame(b, 1U));
    TEST_ASSERT_TRUE(kode_node_remove(a));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_stage_tex_held("flash/a.png"));
    TEST_ASSERT_TRUE(kode_node_remove(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_stage_tex_held("flash/a.png"));
    screen_drop(s);
}

/* ---- Games: the app's half ---- */

TEST_CASE("a stage node set moving posts a motion change; a widget or a bad value is refused", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t  r = kode_screen_add_rect(10.0f, 10.0f, KODE_RED);
    const kode_widget_t w = kode_screen_add_text("w");

    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_TRUE(kode_node_set_speed(r, 100.0f, -50.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_MOTION, 0, 0);
    TEST_ASSERT_TRUE(kode_node_move_with_pad(r, 200.0f, 200.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_stay_on_screen(r));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_bounce_on_edges(r));
    TEST_ASSERT_TRUE(seen_wait(1U));

    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_node_set_speed(w, 1.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("a widget does not move by itself", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_speed(0U, 1.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_speed(r, NAN, 0.0f));
    TEST_ASSERT_EQUAL_STRING("a speed is a finite number", kode_error());
    TEST_ASSERT_FALSE(kode_node_move_with_pad(r, -1.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("a pad's speed is a finite number, 0 or more", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_animate(r, 10.0f));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a sprite", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_animate(r, KODE_ANIMATE_MAX + 1.0f));
    TEST_ASSERT_EQUAL_STRING("a rate is 0 to 1000 frames a second", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("touches and off screen answer at once from where the calling task put the nodes", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t a = kode_screen_add_rect(10.0f, 10.0f, KODE_RED);
    const kode_shape_t b = kode_screen_add_rect(10.0f, 10.0f, KODE_BLUE);
    const kode_shape_t c = kode_screen_add_circle(5.0f, KODE_GREEN);

    TEST_ASSERT_TRUE(seen_wait(9U));
    TEST_ASSERT_TRUE(kode_node_set_position(b, 5.0f, 5.0f));
    TEST_ASSERT_TRUE(kode_node_touches(a, b));
    TEST_ASSERT_TRUE(kode_node_set_position(b, 100.0f, 100.0f));
    TEST_ASSERT_FALSE(kode_node_touches(a, b));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_FALSE(kode_node_is_off_screen(a));
    TEST_ASSERT_TRUE(kode_node_set_position(a, -50.0f, 10.0f));
    TEST_ASSERT_TRUE(kode_node_is_off_screen(a));
    /* A circle meets as a circle, from its centre: the corner of its box is not it. */
    TEST_ASSERT_TRUE(kode_node_set_position(c, 100.0f, 100.0f));
    TEST_ASSERT_TRUE(kode_node_set_position(b, 102.0f, 102.0f));
    TEST_ASSERT_TRUE(kode_node_touches(c, b));
    TEST_ASSERT_TRUE(kode_node_set_position(b, 104.0f, 104.0f));
    TEST_ASSERT_FALSE(kode_node_touches(c, b));
    /* A hidden node touches nothing. */
    TEST_ASSERT_TRUE(kode_node_set_position(b, 100.0f, 100.0f));
    TEST_ASSERT_TRUE(kode_node_touches(c, b));
    TEST_ASSERT_TRUE(kode_node_set_visible(b, false));
    TEST_ASSERT_FALSE(kode_node_touches(c, b));
    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_FALSE(kode_node_touches(a, 0U));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    screen_drop(s);
}

TEST_CASE("a crowd's copies come out clean, run out, and go back in on a remove", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(STAGE_TEX_SIDE, STAGE_TEX_SIDE);
    const kode_sprite_t one = kode_stage_sprite_add("flash/c.png", &png);

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_screen_add_crowd("flash/c.png", 0U));
    TEST_ASSERT_EQUAL_STRING("a crowd holds 1 copy or more", kode_error());

    /* The texture is held: the copies share it with no file read. */
    const kode_crowd_t crowd = kode_screen_add_crowd("flash/c.png", 2U);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, crowd);
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_remove(one));
    TEST_ASSERT_TRUE(seen_wait(1U));

    uint32_t            first = atomic_load(&s_req_n);
    const kode_sprite_t a     = kode_crowd_spawn(crowd, 30.0f, 40.0f);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, a);
    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_RENAME, s_nums[first % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_POSITION, s_nums[(first + 1U) % OPS_LOG_MAX][0]);
    stage_set_is(a, KODE_NODE_PROP_VISIBLE, 1, 0);
    TEST_ASSERT_EQUAL_FLOAT(30.0f, kode_node_get_x(a));

    const kode_sprite_t b = kode_crowd_spawn(crowd, 200.0f, 40.0f);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, b);
    TEST_ASSERT_NOT_EQUAL_UINT32(a, b);
    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_crowd_spawn(crowd, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("every copy of the crowd is out", kode_error());

    /* A node over b: the crowd answers with b. */
    const kode_shape_t r = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_set_position(r, 201.0f, 41.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(b, kode_crowd_touched_by(crowd, r));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_crowd_touched_by(r, r));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a crowd", kode_error());

    /* A remove puts a copy back: hidden, not gone, its handle stale, and out again at once with a new one. */
    first = atomic_load(&s_req_n);
    TEST_ASSERT_TRUE(kode_node_remove(b));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(b, KODE_NODE_PROP_VISIBLE, 0, 0);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_crowd_touched_by(crowd, r));
    TEST_ASSERT_FALSE(kode_node_set_position(b, 5.0f, 5.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_FALSE(kode_node_remove(b));

    const kode_sprite_t again = kode_crowd_spawn(crowd, 1.0f, 2.0f);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, again);
    TEST_ASSERT_NOT_EQUAL_UINT32(b, again);
    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_FALSE(kode_node_set_visible(b, false));
    TEST_ASSERT_EQUAL_FLOAT(1.0f, kode_node_get_x(again));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_crowd_spawn(r, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a crowd", kode_error());
    screen_drop(s);
}

TEST_CASE("a copy taken at a place above the top stays out: no step sees it anywhere else", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(STAGE_TEX_SIDE, STAGE_TEX_SIDE);
    const kode_sprite_t one = kode_stage_sprite_add("flash/c.png", &png);

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_crowd_t crowd = kode_screen_add_crowd("flash/c.png", 2U);

    TEST_ASSERT_TRUE(seen_wait(3U));
    (void)one;
    /* Above the top, as a falling coin starts: it has not been on the stage yet, so it is not leaving it. */
    const kode_sprite_t c = kode_crowd_spawn(crowd, 100.0f, -(float)STAGE_TEX_SIDE);

    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_TRUE(kode_node_set_speed(c, 0.0f, 120.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));

    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;

    TEST_ASSERT_TRUE(kode_stage_node_split(c, &slot, &gen, &place));
    const kstage_pad_t still = { 0, 0 };

    (void)kode_motion_step(slot, 0.016f, still, NULL);
    TEST_ASSERT_EQUAL_FLOAT(100.0f, kode_node_get_x(c));
    TEST_ASSERT_TRUE(kode_node_set_visible(c, true));
    TEST_ASSERT_TRUE(seen_wait(1U));

    /* Out and at its place in one hold of the bodies' lock: never out at the corner for a step to see. */
    uint32_t cslot  = 0U;
    uint32_t cplace = 0U;
    float    x      = 0.0f;
    float    y      = 0.0f;

    TEST_ASSERT_TRUE(kode_stage_node_split(crowd, &cslot, &gen, &cplace));
    const uint32_t at = kode_motion_spawn(cslot, cplace, 70.0f, -40.0f);

    TEST_ASSERT_NOT_EQUAL_UINT32(KSTAGE_BODY_NONE, at);
    TEST_ASSERT_TRUE(kode_motion_at(cslot, at, &x, &y));
    TEST_ASSERT_EQUAL_FLOAT(70.0f, x);
    TEST_ASSERT_EQUAL_FLOAT(-40.0f, y);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_BODY_NONE, kode_motion_spawn(cslot, cplace, 0.0f, 0.0f));
    screen_drop(s);
}

TEST_CASE("a node's body is written before its change is posted", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_set_position(r, 50.0f, 60.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_FLOAT(50.0f, s_set_body[0]);
    TEST_ASSERT_EQUAL_FLOAT(60.0f, s_set_body[1]);
    TEST_ASSERT_TRUE(kode_node_move(r, 5.0f, -10.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_FLOAT(55.0f, s_set_body[0]);
    TEST_ASSERT_EQUAL_FLOAT(50.0f, s_set_body[1]);
    TEST_ASSERT_TRUE(kode_node_set_visible(r, false));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(s_set_shown);
    TEST_ASSERT_TRUE(kode_node_set_visible(r, true));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(s_set_shown);
    screen_drop(s);
}

TEST_CASE("a burst out of a node is posted at its middle as drawn, read once", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(20.0f, 10.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_set_position(r, 100.0f, 40.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_screen_burst_from(r, 0xAB123456U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_BURST, s_last.op);
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(110.0f), s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(45.0f), s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(0x123456, s_last.num[2]);
    /* Scaled about its middle: the middle stays. */
    TEST_ASSERT_TRUE(kode_node_set_scale(r, 2.0f, 2.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_screen_burst_from(r, KODE_YELLOW));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(110.0f), s_last.num[0]);
    /* A circle's place is its centre. */
    const kode_shape_t c = kode_screen_add_circle(8.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_set_position(c, 30.0f, 70.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_screen_burst_from(c, KODE_YELLOW));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(30.0f), s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(70.0f), s_last.num[1]);
    /* Removed on the next line: the sparks are on their way already; a stale or empty node throws none. */
    TEST_ASSERT_TRUE(kode_screen_burst_from(r, KODE_YELLOW));
    TEST_ASSERT_TRUE(kode_node_remove(r));
    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_screen_burst_from(r, KODE_YELLOW));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_FALSE(kode_screen_burst_from(0U, KODE_YELLOW));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a burst and a shake are posted for the screen being built", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_screen_burst(12.5f, 30.0f, 0xAB123456U));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_BURST, s_last.op);
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(12.5f), s_last.num[0]);
    TEST_ASSERT_EQUAL_INT32(kode_f32_bits(30.0f), s_last.num[1]);
    TEST_ASSERT_EQUAL_INT32(0x123456, s_last.num[2]);
    TEST_ASSERT_TRUE(kode_screen_shake());
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_SHAKE, s_last.op);
    TEST_ASSERT_FALSE(kode_screen_burst(INFINITY, 0.0f, KODE_RED));
    TEST_ASSERT_EQUAL_STRING("a point is a finite number", kode_error());
    screen_drop(s);
}

#define SHEET_W 496U /**< A walk sheet wider than the glass: four frames of 124 across. */
#define SHEET_H 276U /**< Its height: two rows of 138. */

TEST_CASE("a sheet wider than the glass is a sprite, cut, held on the glass by a frame, and changed for another",
          "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Sheet");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(SHEET_W, SHEET_H);
    const kode_sprite_t k   = kode_stage_sprite_add("data/kody_walk.png", &png);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, k);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT32(kode_stage_tex_word(SHEET_W, SHEET_H, KSTAGE_FMT_BGRA8888), (uint32_t)s_last.num[3]);

    /* The sketch's order: cut, animate, place, pad, glass; then steps with no key down. */
    TEST_ASSERT_TRUE(kode_sprite_set_frames(k, 4U, 2U));
    TEST_ASSERT_TRUE(kode_sprite_animate(k, 10.0f));
    TEST_ASSERT_TRUE(kode_node_set_position(k, 143.0f, 340.0f));
    TEST_ASSERT_TRUE(kode_node_move_with_pad(k, 260.0f, 0.0f));
    TEST_ASSERT_TRUE(kode_node_stay_on_screen(k));

    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;

    TEST_ASSERT_TRUE(kode_stage_node_split(k, &slot, &gen, &place));
    const kstage_pad_t still = { 0, 0 };

    for ( uint32_t i = 0U; i < 30U; i++ )
    {
        (void)kode_motion_step(slot, 0.016f, still, NULL);
    }
    TEST_ASSERT_EQUAL_FLOAT(143.0f, kode_node_get_x(k));
    TEST_ASSERT_EQUAL_FLOAT(340.0f, kode_node_get_y(k));

    /* Another sheet of that size, changed later: taken. */
    kode_png_t other = picture(SHEET_W, SHEET_H);

    TEST_ASSERT_TRUE(kode_stage_sprite_image(k, "data/kody_side_walk.png", &other));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(kode_node_remove(k));
    screen_drop(s);
}

/* ---- Games: the second wave ---- */

/** @brief The pad at rest: no key down. */
static const kstage_pad_t s_still = { 0, 0 };

/** @brief Step the bodies of a node's screen once by a frame's seconds, as the screen does. */
static void step_once(kode_node_t n)
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;

    TEST_ASSERT_TRUE(kode_stage_node_split(n, &slot, &gen, &place));
    (void)kode_motion_step(slot, 0.016f, s_still, NULL);
}

TEST_CASE("a node's speed reads back as set, turned by a bounce, and 0 for none", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t  r = kode_screen_add_rect(10.0f, 10.0f, KODE_RED);
    const kode_widget_t w = kode_screen_add_text("w");

    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_speed_x(r));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_speed_y(r));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(kode_node_set_position(r, 395.0f, 100.0f));
    TEST_ASSERT_TRUE(kode_node_set_speed(r, 1000.0f, -50.0f));
    TEST_ASSERT_TRUE(kode_node_bounce_on_edges(r));
    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_EQUAL_FLOAT(1000.0f, kode_node_get_speed_x(r));
    TEST_ASSERT_EQUAL_FLOAT(-50.0f, kode_node_get_speed_y(r));

    /* Over the right edge in one step: it turns back, and the speed read says so. */
    step_once(r);
    TEST_ASSERT_EQUAL_FLOAT(-1000.0f, kode_node_get_speed_x(r));
    TEST_ASSERT_EQUAL_FLOAT(-50.0f, kode_node_get_speed_y(r));

    /* A read posts nothing; a widget and no node answer 0 and say why. */
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_speed_x(w));
    TEST_ASSERT_EQUAL_STRING("a widget does not move by itself", kode_error());
    TEST_ASSERT_EQUAL_FLOAT(0.0f, kode_node_get_speed_y(0U));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

/** @brief The frame a node's body shows now. */
static uint32_t frame_of(kode_node_t n)
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;
    float    f     = 0.0f;
    float    all   = 0.0f;

    TEST_ASSERT_TRUE(kode_stage_node_split(n, &slot, &gen, &place));
    TEST_ASSERT_TRUE(kode_motion_get(slot, place, KODE_NODE_PROP_FRAME, &f, &all));
    return (uint32_t)f;
}

/** @brief The frames a node's body is cut into. */
static uint32_t frames_of(kode_node_t n)
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;
    float    f     = 0.0f;
    float    all   = 0.0f;

    TEST_ASSERT_TRUE(kode_stage_node_split(n, &slot, &gen, &place));
    TEST_ASSERT_TRUE(kode_motion_get(slot, place, KODE_NODE_PROP_FRAME, &f, &all));
    return (uint32_t)all;
}

/** @brief Step a node's screen by @p n steps of 50 ms. */
static void steps_of(kode_node_t node, uint32_t n)
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;

    TEST_ASSERT_TRUE(kode_stage_node_split(node, &slot, &gen, &place));
    for ( uint32_t i = 0U; i < n; i++ )
    {
        (void)kode_motion_step(slot, 0.05f, s_still, NULL);
    }
}

/** @brief A crowd of three copies of an 8 x 4 picture, on a fresh screen. */
static kode_crowd_t crowd_of_three(kode_screen_t *s)
{
    screens_case();
    *s = kode_screen_make("Stage");
    TEST_ASSERT_TRUE(seen_wait(1U));

    kode_png_t          png = picture(8U, 4U);
    const kode_sprite_t one = kode_stage_sprite_add("flash/k.png", &png);

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_crowd_t c = kode_screen_add_crowd("flash/k.png", 3U);

    TEST_ASSERT_NOT_EQUAL_UINT32(0U, c);
    TEST_ASSERT_TRUE(seen_wait(4U));
    TEST_ASSERT_TRUE(kode_node_remove(one));
    TEST_ASSERT_TRUE(seen_wait(1U));
    return c;
}

TEST_CASE("a crowd's frames and rate reach the copies out and every copy that comes out", "[kode_games]")
{
    kode_screen_t      s = 0U;
    const kode_crowd_t c = crowd_of_three(&s);
    const kode_sprite_t a = kode_crowd_spawn(c, 10.0f, 10.0f);

    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_EQUAL_UINT32(1U, frames_of(a));

    /* Cut and set going: the copy out takes both at once. */
    TEST_ASSERT_TRUE(kode_crowd_set_frames(c, 4U, 2U));
    TEST_ASSERT_TRUE(kode_crowd_animate(c, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT32(8U, frames_of(a));
    steps_of(a, 4U);
    TEST_ASSERT_EQUAL_UINT32(2U, frame_of(a));

    /* A copy that comes out later: cut and going, from frame 0, its frame posted with its looks. */
    const uint32_t      first = atomic_load(&s_req_n);
    const kode_sprite_t b     = kode_crowd_spawn(c, 50.0f, 10.0f);

    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_FRAME, s_nums[(first + 6U) % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_UINT32(8U, frames_of(b));
    TEST_ASSERT_EQUAL_UINT32(0U, frame_of(b));
    steps_of(b, 2U);
    TEST_ASSERT_EQUAL_UINT32(1U, frame_of(b));

    /* A copy's own cut and rate win for its time out; back in and out again, it has the crowd's. */
    TEST_ASSERT_TRUE(kode_sprite_set_frames(b, 2U, 1U));
    TEST_ASSERT_TRUE(kode_sprite_animate(b, 0.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT32(2U, frames_of(b));
    TEST_ASSERT_TRUE(kode_node_remove(b));
    TEST_ASSERT_TRUE(seen_wait(1U));

    const kode_sprite_t again = kode_crowd_spawn(c, 50.0f, 10.0f);

    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_EQUAL_UINT32(8U, frames_of(again));
    steps_of(again, 2U);
    TEST_ASSERT_EQUAL_UINT32(1U, frame_of(again));

    /* Stopped on the crowd: the copies out stop where they are. */
    TEST_ASSERT_TRUE(kode_crowd_animate(c, 0.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    const uint32_t at = frame_of(a);

    steps_of(a, 4U);
    TEST_ASSERT_EQUAL_UINT32(at, frame_of(a));
    screen_drop(s);
}

TEST_CASE("a crowd's frames and rate are checked as a sprite's, and only a crowd takes them", "[kode_games]")
{
    kode_screen_t      s = 0U;
    const kode_crowd_t c = crowd_of_three(&s);
    const kode_shape_t r = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_crowd_set_frames(c, 0U, 2U));
    TEST_ASSERT_EQUAL_STRING("a sprite's columns and rows are 1 or more", kode_error());
    TEST_ASSERT_FALSE(kode_crowd_set_frames(c, 3U, 1U));
    TEST_ASSERT_EQUAL_STRING("a picture of 8 x 4 does not cut into 3 x 1 equal frames", kode_error());
    TEST_ASSERT_FALSE(kode_crowd_animate(c, -1.0f));
    TEST_ASSERT_EQUAL_STRING("a rate is 0 to 1000 frames a second", kode_error());
    TEST_ASSERT_FALSE(kode_crowd_set_frames(r, 1U, 1U));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a crowd", kode_error());
    TEST_ASSERT_FALSE(kode_crowd_animate(r, 1.0f));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a crowd", kode_error());
    TEST_ASSERT_FALSE(kode_crowd_animate(0U, 1.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a crowd's remove all puts every copy back, and each comes out again", "[kode_games]")
{
    kode_screen_t       s = 0U;
    const kode_crowd_t  c = crowd_of_three(&s);
    const kode_sprite_t a = kode_crowd_spawn(c, 10.0f, 10.0f);

    TEST_ASSERT_TRUE(seen_wait(8U));
    const kode_sprite_t b = kode_crowd_spawn(c, 30.0f, 10.0f);

    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_TRUE(kode_crowd_remove_all(c));
    TEST_ASSERT_TRUE(seen_wait(2U));
    stage_set_is(b, KODE_NODE_PROP_VISIBLE, 0, 0);
    TEST_ASSERT_FALSE(kode_node_set_position(a, 5.0f, 5.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_FALSE(kode_node_remove(b));

    /* None out: nothing to put back, and nothing posted. */
    uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_crowd_remove_all(c));
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));

    /* All three out again. */
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_crowd_spawn(c, 1.0f, 1.0f));
    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_crowd_spawn(c, 2.0f, 1.0f));
    TEST_ASSERT_TRUE(seen_wait(8U));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, kode_crowd_spawn(c, 3.0f, 1.0f));
    TEST_ASSERT_TRUE(seen_wait(8U));

    /* Not a crowd. */
    const kode_shape_t r = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    before = atomic_load(&s_req_n);
    TEST_ASSERT_FALSE(kode_crowd_remove_all(r));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a crowd", kode_error());
    TEST_ASSERT_FALSE(kode_crowd_remove_all(0U));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}

/** @brief Whether a node's body is shown now. */
static bool shown_of(kode_node_t n)
{
    uint32_t slot  = 0U;
    uint32_t gen   = 0U;
    uint32_t place = 0U;
    float    v     = 0.0f;
    float    none  = 0.0f;

    TEST_ASSERT_TRUE(kode_stage_node_split(n, &slot, &gen, &place));
    TEST_ASSERT_TRUE(kode_motion_get(slot, place, KODE_NODE_PROP_VISIBLE, &v, &none));
    return 0.0f != v;
}

TEST_CASE("a sprite played once shows from frame 0 to its last, then hides; again starts over", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(8U, 4U);
    const kode_sprite_t b   = kode_stage_sprite_add("flash/blast.png", &png);

    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_sprite_set_frames(b, 4U, 1U));
    TEST_ASSERT_TRUE(kode_sprite_set_frame(b, 2U));
    TEST_ASSERT_TRUE(kode_node_set_visible(b, false));
    TEST_ASSERT_TRUE(seen_wait(3U));

    uint32_t first = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_sprite_play_once(b, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_NODE_PROP_FRAME, s_nums[first % OPS_LOG_MAX][0]);
    TEST_ASSERT_EQUAL_INT32(0, s_nums[first % OPS_LOG_MAX][1]);
    stage_set_is(b, KODE_NODE_PROP_VISIBLE, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(0U, frame_of(b));
    TEST_ASSERT_TRUE(shown_of(b));
    steps_of(b, 5U);
    TEST_ASSERT_EQUAL_UINT32(2U, frame_of(b));
    TEST_ASSERT_TRUE(shown_of(b));
    steps_of(b, 4U);
    TEST_ASSERT_FALSE(shown_of(b));
    TEST_ASSERT_EQUAL_UINT32(3U, frame_of(b));

    /* Again, half way through: from frame 0 once more. */
    TEST_ASSERT_TRUE(kode_sprite_play_once(b, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    steps_of(b, 3U);
    TEST_ASSERT_TRUE(kode_sprite_play_once(b, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_EQUAL_UINT32(0U, frame_of(b));
    TEST_ASSERT_TRUE(shown_of(b));

    /* Set going round instead: it no longer ends. */
    TEST_ASSERT_TRUE(kode_sprite_animate(b, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    steps_of(b, 20U);
    TEST_ASSERT_TRUE(shown_of(b));

    /* The rate and the node are checked, and nothing is posted for a refusal. */
    const kode_shape_t r = kode_screen_add_rect(4.0f, 4.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    first = atomic_load(&s_req_n);
    TEST_ASSERT_FALSE(kode_sprite_play_once(b, 0.0f));
    TEST_ASSERT_EQUAL_STRING("a rate to play once is more than 0 and 1000 at most frames a second", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_play_once(b, 1001.0f));
    TEST_ASSERT_EQUAL_STRING("a rate to play once is more than 0 and 1000 at most frames a second", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_play_once(r, 10.0f));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a sprite", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_play_once(0U, 10.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_UINT32(first, atomic_load(&s_req_n));
    screen_drop(s);
}

TEST_CASE("a sprite meets with its hit box, mirrored with it, and the whole picture again with none", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t          png = picture(8U, 4U);
    const kode_sprite_t a   = kode_stage_sprite_add("flash/hand.png", &png);

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(2.0f, 4.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_set_position(a, 100.0f, 100.0f));
    TEST_ASSERT_TRUE(kode_node_set_position(r, 105.0f, 100.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_node_touches(a, r));

    /* Its left quarter alone; nothing goes to the glass. */
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_TRUE(kode_sprite_set_hit_box(a, 0.0f, 0.0f, 2.0f, 4.0f));
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    TEST_ASSERT_FALSE(kode_node_touches(a, r));
    TEST_ASSERT_FALSE(kode_node_touches(r, a));

    /* Mirrored, the quarter is on the right, under the rectangle. */
    TEST_ASSERT_TRUE(kode_node_set_mirror(a, true, false));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_node_touches(a, r));
    TEST_ASSERT_TRUE(kode_node_set_mirror(a, false, false));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_node_touches(a, r));

    /* Off the stage by its picture, not its hit box. */
    TEST_ASSERT_TRUE(kode_node_set_position(a, -5.0f, 100.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_node_is_off_screen(a));

    /* None: the whole picture. */
    TEST_ASSERT_TRUE(kode_node_set_position(a, 100.0f, 100.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_TRUE(kode_sprite_set_hit_box(a, 0.0f, 0.0f, 0.0f, 0.0f));
    TEST_ASSERT_TRUE(kode_node_touches(a, r));

    /* Checked. */
    TEST_ASSERT_FALSE(kode_sprite_set_hit_box(a, 0.0f, 0.0f, -1.0f, 4.0f));
    TEST_ASSERT_EQUAL_STRING("a hit box is finite, its width and height 0 or more", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_hit_box(a, NAN, 0.0f, 1.0f, 4.0f));
    TEST_ASSERT_EQUAL_STRING("a hit box is finite, its width and height 0 or more", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_hit_box(r, 0.0f, 0.0f, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("this stage node is not a sprite", kode_error());
    TEST_ASSERT_FALSE(kode_sprite_set_hit_box(0U, 0.0f, 0.0f, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    screen_drop(s);
}

TEST_CASE("a background picture with no transparency is kept as RGB565, as a sprite's is", "[kode_stage]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    kode_png_t png = picture_opaque();

    png.rgba[0] = 0xFFU;
    png.rgba[1] = 0x00U;
    png.rgba[2] = 0x00U;
    TEST_ASSERT_TRUE(kode_screen_background_image_add("flash/city.png", &png));
    TEST_ASSERT_NULL(png.rgba);
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_EQUAL_UINT8(KODE_SCREEN_OP_STAGE_BG, s_last.op);
    TEST_ASSERT_EQUAL_UINT32(kode_stage_tex_word(STAGE_TEX_SIDE, STAGE_TEX_SIDE, KSTAGE_FMT_RGB565),
                             (uint32_t)s_last.num[3]);
    TEST_ASSERT_EQUAL_HEX16(0xF800U, s_stage_px0);  /* red */
    screen_drop(s);
}

TEST_CASE("a node centred at a point stays centred when its box changes, until a position", "[kode_games]")
{
    screens_case();
    const kode_screen_t s = kode_screen_make("Stage");

    TEST_ASSERT_TRUE(seen_wait(1U));
    const kode_shape_t r = kode_screen_add_rect(20.0f, 10.0f, KODE_RED);

    TEST_ASSERT_TRUE(seen_wait(3U));
    TEST_ASSERT_TRUE(kode_node_set_centre(r, 100.0f, 50.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    stage_set_is(r, KODE_NODE_PROP_CENTRE, 0, 0);
    TEST_ASSERT_EQUAL_FLOAT(90.0f, kode_node_get_x(r));
    TEST_ASSERT_EQUAL_FLOAT(45.0f, kode_node_get_y(r));

    /* A new size: the size, then where the body went. */
    TEST_ASSERT_TRUE(kode_node_set_size(r, 40.0f, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(2U));
    stage_set_is(r, KODE_NODE_PROP_CENTRE, 0, 0);
    TEST_ASSERT_EQUAL_FLOAT(80.0f, kode_node_get_x(r));

    /* A label: its box comes with its drawn text, and the screen moves it. */
    const kode_label_t l = kode_screen_add_label("Level 1");

    TEST_ASSERT_TRUE(seen_wait(2U));
    TEST_ASSERT_TRUE(kode_node_set_centre(l, 205.0f, 40.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    uint32_t slot  = 0U;
    uint32_t place = 0U;

    TEST_ASSERT_TRUE(kode_stage_node_split(l, &slot, NULL, &place));
    TEST_ASSERT_TRUE(kode_motion_label(slot, place, 90U, 30U, 2, -4));
    TEST_ASSERT_EQUAL_FLOAT(158.0f, kode_node_get_x(l));
    TEST_ASSERT_EQUAL_FLOAT(29.0f, kode_node_get_y(l));
    TEST_ASSERT_TRUE(kode_motion_label(slot, place, 30U, 30U, 2, -4));
    TEST_ASSERT_EQUAL_FLOAT(188.0f, kode_node_get_x(l));

    /* A position ends it. */
    TEST_ASSERT_TRUE(kode_node_set_position(l, 10.0f, 10.0f));
    TEST_ASSERT_TRUE(seen_wait(1U));
    TEST_ASSERT_FALSE(kode_motion_label(slot, place, 90U, 30U, 2, -4));
    TEST_ASSERT_EQUAL_FLOAT(10.0f, kode_node_get_x(l));

    /* Refused, nothing posted. */
    const kode_node_t g = kode_screen_add_group();

    TEST_ASSERT_TRUE(seen_wait(1U));
    const uint32_t before = atomic_load(&s_req_n);

    TEST_ASSERT_FALSE(kode_node_set_centre(g, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a group has no box to centre", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_centre(r, NAN, 1.0f));
    TEST_ASSERT_EQUAL_STRING("a centre is a finite number", kode_error());
    TEST_ASSERT_FALSE(kode_node_set_centre(0U, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_STRING("no such stage node", kode_error());
    TEST_ASSERT_EQUAL_UINT32(before, atomic_load(&s_req_n));
    screen_drop(s);
}
