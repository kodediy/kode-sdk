/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_screen.c
 * @brief The kept screens on the standard layer's Active Object, drawn through the glass.
 *
 * Every screen shown is a frame of the glass (kode_glass.h): the app's stage,
 * the widget stage of its widgets over it and the system stage over both.
 * With no screen shown, the system stage is drawn alone over a black stage.
 * Every touch sample goes through one press (kode_press.h), whose acts are
 * applied here.
 * Nothing here draws a pixel; each request keeps what it asks in the screen's
 * description and tells the widget stage, and a frame owed is drawn at the
 * next frame's due time, in one blocking call of the Active Object's step.
 * No call on the engine or a stage comes between a frame and its answer: the
 * step that draws waits for it.
 */
#include "kode_screen_priv.h"

#include <inttypes.h>
#include <stdint.h>
#include <string.h>

#include "kode.h"
#include "kdrv_compose.h"
#include "kdrv_compose_frame.h"
#include "kode_glass.h"
#include "kode_look.h"
#include "kode_press.h"
#include "kode_wdesc.h"
#include "kode_wstage.h"
#include "kode_log.h"
#include "kode_stage.h"
#include "kode_stage_screen.h"
#include "kode_sys.h"
#include "kode_system_stage.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kqp.h"
#include "kbsp_board.h"
#include "kui_glyph_names.h"
#include "kui_scroll.h"
#include "kui_text.h"
#include "kui_tokens.h"
#include "kstage_tex.h"

#define TAG "kode.screen"

_Static_assert((KODE_CANVAS_WIDTH_MAX == KBSP_LCD_H_RES) && (KODE_CANVAS_HEIGHT_MAX == KBSP_LCD_V_RES),
               "the biggest canvas is the glass");
_Static_assert((KODE_CANVAS_BODY_W + (2U * (uint32_t)KUI_SCREEN_SIDE)) == KBSP_LCD_H_RES,
               "the body stands KUI_SCREEN_SIDE from each side of the glass");
_Static_assert(KODE_CANVAS_BODY_H_BARE == (KBSP_LCD_V_RES - (uint32_t)KUI_SCREEN_TOP - (uint32_t)KUI_SCREEN_BOTTOM),
               "a canvas fits the body of a screen with no header");
_Static_assert(KODE_SCREEN_GAP_H == (uint32_t)KUI_SPACE_LG, "the body's widgets are KUI_SPACE_LG apart");
_Static_assert(((uint32_t)KODE_LOOK_BODY_W == KODE_CANVAS_BODY_W) && (KODE_LOOK_BODY_X == KUI_SCREEN_SIDE),
               "the look's body is the screen's");
_Static_assert(KUI_GLYPH_SIZE_COUNT <= 8U, "an icon's glyph sizes are a bit each of one byte");
_Static_assert(((uint32_t)KODE_LOOK_WIDGET_NAME_GAP == KODE_LOOK_NAME_GAP)
               && ((uint32_t)KODE_LOOK_WIDGET_ROW_SIDE == KODE_LOOK_ROW_PAD_H),
               "a ranged widget's name stands as a value's and a row's do");
_Static_assert(KODE_LOOK_ROW_GAP == (uint32_t)KUI_SPACE_MD, "rows are KUI_SPACE_MD apart");
_Static_assert(KODE_LOOK_BODY_H == (KBSP_LCD_V_RES - KODE_LOOK_BODY_Y - (uint32_t)KUI_SCREEN_BOTTOM),
               "under a title the body runs down to KUI_SCREEN_BOTTOM");
_Static_assert(KODE_LOOK_BODY_H >= KODE_CANVAS_BODY_H_TITLE, "a canvas fits the body of a screen with a title");
_Static_assert(KODE_LOOK_LEVEL_TRACK == KUI_LEVEL_H, "a slider among few and in a row is the kit's level");
_Static_assert(KODE_LOOK_LEVEL_KNOB_PAD == KUI_LEVEL_KNOB_PAD, "a slider among few and in a row is the kit's level");

/** @brief Alignment of the glass's state and of each kept screen in PSRAM. */
#define SCREEN_ALLOC_ALIGN 16U

/** @brief A centred text stands half its width left of its column. */
#define TEXT_HALVES ((int32_t)2)

/** @brief One QP tick, us: a frame's wait in the timer's terms. */
#define FRAME_US_PER_TICK (1000000U / KQP_TICKS_PER_SEC)

/** @brief The most ticks the frame's one-shot is armed for: the back-off, rounded up, the longest wait it has. */
#define FRAME_TICKS_MAX ((KODE_GLASS_RETRY_US + FRAME_US_PER_TICK - 1U) / FRAME_US_PER_TICK)

/** @brief Microseconds in a second: a step's time in seconds. */
#define MOTION_US_PER_S 1000000.0f

/** @brief How long after a waiter's answer its next wait holds the motion, microseconds. */
#define MOTION_HOLD_US (KODE_FRAME_HOLD_MS * 1000U)

/** @brief One kept screen: what the requests describe, its stage holder, its widget stage and its scrollers. */
typedef struct {
    uint32_t             slot;  /**< Where it is kept.                                                       */
    uint32_t             gen;   /**< The screen's generation.                                                */
    kode_wdesc_t         d;     /**< What the screen holds.                                                  */
    kode_stage_screen_t *stage; /**< Its stage holder, made by the app's side with the screen.               */
    kode_wstage_t       *ws;    /**< Its widget stage, held by the app's side with the screen; its stage made here. */
    bool                 built; /**< Its widget stage is laid out.                                            */
    bool                 glassed; /**< It was shown on an open glass: its widget stage is laid out, or tried again. */
    bool                 refused; /**< Its widget stage's stage was refused, said once until it is laid out. */
    bool                 stage_refused; /**< Its stage was refused on the glass, said once until it is made. */
    bool                 fit_owed; /**< A widget was said: its scrollers are fitted when the step settles. */
    kui_scroll_t         scroll[KODE_PRESS_SCROLLS]; /**< Its scrollers by widget place, the column's at
                                                      *   KODE_WSTAGE_COLUMN. */
} screen_t;

/** @brief The compass page, as its requests keep it. */
typedef struct {
    char     line[KODE_SCREEN_TEXT_MAX]; /**< What it says; "" while the page is down. */
    uint32_t pct;                        /**< The progress, per cent.                  */
} compass_t;

/** @brief The glass, the kept screens and what the system shows over them. */
typedef struct {
    kode_glass_t         glass;                  /**< The frames, into the panel.                            */
    kode_look_pace_t     pace;                   /**< Refreshes a frame takes.                               */
    kode_stage_refusal_t refusal;                /**< The refusals said, and the word the next answer carries. */
    kode_stages_t       *e;                      /**< The stages' engine, made by prepare(). */
    kode_stage_t        *black;                  /**< An empty black stage, under the system stage with no screen
                                                  *   shown; NULL when none could be made. */
    kode_press_t         press;                  /**< The one contact of the touch feed. */
    kode_system_t       *sys;                    /**< The system stage; NULL while nothing of it is asked. */
    bool                 notice_owed;            /**< The cell said critical and no tap closed the notice since;
                                                  *   kode_glass_notice() says whether it is asked,
                                                  *   kode_system_notice_up() whether it shows. */
    compass_t            compass;                /**< The compass page as asked; kode_system_compass_up() says
                                                  *   whether it shows. */
    bool                 said_sys;               /**< A refusal of the system stage was said; said again once all
                                                  *   that is asked showed. */
    bool                 retry_armed;            /**< Something refused waits for retry_at to be asked again. */
    uint32_t             retry_at;               /**< When, khal_time_us() cut to 32 bits. */
    screen_t            *block[KODE_SCREENS_MAX]; /**< Each slot's screen memory, from khal_alloc_psram() in
                                                   *   prepare(); never freed. */
    screen_t            *kept[KODE_SCREENS_MAX];  /**< The kept screens by slot, each its slot's block; NULL for
                                                   *   none. */
    uint32_t             shown;                  /**< The slot on the glass, KODE_SLOT_NONE before the first. */
    QTimeEvt             frame;                  /**< One-shot: a frame is due.                              */
    bool                 frame_armed;            /**< The one-shot is armed.                                 */
    bool                 frame_once;             /**< A frame has been answered: frame_last holds its due time. */
    uint32_t             frame_last;             /**< When the last frame answered was due, khal_time_us() cut to 32
                                                  *   bits. */
    uint32_t             frame_due;              /**< While armed: when the next frame is due, the same way. */
    bool                 frame_grid;             /**< frame_due is a refresh (kode_look_frame_due()), not a retry
                                                  *   or a back-off's end. */
    uint32_t             waiters;                /**< Callers waiting for the next frame.                    */
    uint32_t             step_at;                /**< When the step's work outside a frame last began, khal_time_us()
                                                  *   cut to 32 bits. */
    uint32_t             waiter[KODE_WAIT_SLOTS]; /**< Their wait words, as their requests carried them; the last is
                                                   *   the caller posted last. */
    bool                 answered;               /**< A waiter has been answered: answered_at holds when. */
    uint32_t             answered_at;            /**< When the waiters were last answered, khal_time_us() cut to 32
                                                  *   bits: the cost line's app step counts from it. */
    bool                 motion_on;              /**< The shown screen's bodies, sparks or shake were live after the
                                                  *   last step: motion_at holds when its clock starts. */
    uint32_t             motion_at;              /**< When the motion was last stepped, or woke, khal_time_us() cut
                                                  *   to 32 bits. */
    bool                 motion_woke;            /**< A request or a button came since the last owe: the bodies may
                                                  *   move though the last step moved none. */
    bool                 motion_moved;           /**< The last step moved a body. */
} glass_t;

static void glass_change(glass_t *g, kode_glass_change_t what, uint32_t slot);

/** @brief The glass; taken by prepare(), then the Active Object's thread alone touches it. */
static glass_t *s_glass;

kode_stages_t *kode_screen_engine(void)
{
    kode_stages_t *e = NULL;

    if ( NULL != s_glass )
    {
        e = s_glass->e;
    }
    return e;
}

/* ---- The refusals a frame's answer carries ---- */

/**
 * @brief Say a refusal once in the log, and keep it for the next answer.
 * @param g   The glass.
 * @param why Its reason (kode_stage_why_text()).
 */
static void glass_refuse(glass_t *g, uint32_t why)
{
    if ( kode_stage_refusal_note(&g->refusal, why) )
    {
        if ( kode_stage_refusal_is_frame(why) )
        {
            KLOG_W(TAG, "stage: %s; the glass keeps the last frame", kode_stage_why_text(why));
        }
        else
        {
            KLOG_W(TAG, "stage: %s", kode_stage_why_text(why));
        }
    }
}

/**
 * @brief Refuse a label's text: its mask, @p w by @p h, is larger than the
 *        accelerator reads, or no PSRAM was free for it. Logged with the size
 *        and kept as the bytes the next answer takes; no refusal word is noted.
 * @param g         The glass.
 * @param w         The mask's width, 1 or more.
 * @param h         Its height, 1 or more.
 * @param no_memory true when no PSRAM was free for it; false when it is too large.
 */
static void glass_refuse_text(glass_t *g, uint32_t w, uint32_t h, bool no_memory)
{
    const uint32_t bytes = kode_stage_refusal_text(&g->refusal, w, h, no_memory);

    if ( no_memory )
    {
        KLOG_W(TAG, "stage: no memory for a label's mask of %" PRIu32 " x %" PRIu32 " pixels (%" PRIu32
               " bytes); its text is refused", w, h, bytes);
    }
    else
    {
        KLOG_W(TAG, "stage: a label's mask of %" PRIu32 " x %" PRIu32 " pixels (%" PRIu32
               " bytes) is larger than the accelerator reads; its text is refused", w, h, bytes);
    }
}

/**
 * @brief The refusal word a frame's answer carries (kode_stage_refusal_answer()).
 * @param g     The glass.
 * @param bytes Out: the mask the last label text refused since the last answer
 *              asked for, bytes, with KODE_STAGE_TEXT_NO_MEMORY for its cause;
 *              0 for none. Taken: the next answer carries 0 until another.
 * @return The word; 0 for none.
 */
static uint32_t glass_answer(glass_t *g, uint32_t *bytes)
{
    *bytes = kode_stage_refusal_text_take(&g->refusal);
    return kode_stage_refusal_answer(&g->refusal);
}

/* ---- The widgets ---- */

/**
 * @brief How the screen kept is drawn.
 * @param s The screen.
 * @return Its mode.
 */
static kode_look_mode_t screen_mode(const screen_t *s)
{
    return kode_look_mode_of(s->d.flag, s->d.count);
}

/**
 * @brief Give a screen's scrollers how far its widget stage scrolls now, and
 *        the widget stage each scroller's place: one pulled past an end that
 *        is held within the new overflow takes its content with it.
 * @param s The screen, laid out.
 */
static void scrollers_fit(screen_t *s)
{
    const uint32_t now = khal_time_ms();

    for ( uint32_t i = 0U; i < KODE_PRESS_SCROLLS; i++ )
    {
        kui_scroll_set_max(&s->scroll[i], kode_wstage_scroll_max(s->ws, i), now);
        kode_wstage_scroll_to(s->ws, i, kui_scroll_pos(&s->scroll[i]));
    }
}

/**
 * @brief Lay a screen's widgets out on its widget stage, in the mode what it
 *        holds now gives it: a widget made, removed, hidden or shown. A
 *        widget stage whose stage PSRAM refuses is refused as a node is, and
 *        laid out again at the screen's next change or the glass's retry.
 * @param s The screen.
 */
static void screen_lay(screen_t *s)
{
    if ( NULL != s->ws )
    {
        s->d.mode = screen_mode(s);
        s->built  = (KODE_OK == kode_wstage_build(s->ws, &s->d));
        if ( (!s->built) && (!s->refused) )
        {
            /* Said once until it is laid out. */
            KLOG_W(TAG, "no memory for the widgets' stage of screen %" PRIu32 " (%" PRIu32
                   " bytes and its masks); laid out again at its next change and each second", s->slot,
                   kode_stage_bytes());
            glass_refuse(s_glass, KODE_STAGE_REFUSED_NODE);
        }
        s->refused = !s->built;
    }
    if ( s->built )
    {
        scrollers_fit(s);
    }
}

/**
 * @brief Say what widget @p i holds on a screen laid out: its text, colour,
 *        value or rows. A screen never shown says it when it is laid out; one
 *        shown whose widget stage was refused is laid out again.
 * @param s The screen.
 * @param i The widget's place.
 */
static void widget_changed(screen_t *s, uint32_t i)
{
    if ( s->built )
    {
        (void)kode_wstage_say(s->ws, &s->d, i);
        s->fit_owed = true;
    }
    else if ( s->glassed )
    {
        screen_lay(s);
    }
    else
    {
        /* said when it is laid out */
    }
}

/**
 * @brief Settle what a step's widgets said on each kept screen: its column
 *        laid out once when a widget grew or shrank, its scrollers fitted
 *        once, so every place read after the step is the one laid out.
 * @param g The glass.
 */
static void screens_settle(const glass_t *g)
{
    for ( uint32_t slot = 0U; slot < KODE_SCREENS_MAX; slot++ )
    {
        screen_t *const s = g->kept[slot];

        if ( (NULL != s) && s->fit_owed )
        {
            s->fit_owed = false;
            if ( s->built )
            {
                kode_wstage_settle(s->ws, &s->d);
                scrollers_fit(s);
            }
        }
    }
}

/**
 * @brief The kept screen at @p slot.
 * @param g    The glass.
 * @param slot The slot; KODE_SLOT_NONE for none.
 * @return The screen; NULL when the slot keeps none.
 */
static screen_t *screen_at(const glass_t *g, uint32_t slot)
{
    screen_t *s = NULL;

    if ( KODE_SCREENS_MAX > slot )
    {
        s = g->kept[slot];
    }
    return s;
}

/**
 * @brief Let go of the rows of every list a screen kept.
 * @param s The screen.
 */
static void rows_free(screen_t *s)
{
    for ( uint32_t i = 0U; KODE_WIDGETS_MAX > i; i++ )
    {
        if ( NULL != s->d.rows[i] )
        {
            khal_free(s->d.rows[i]);
            s->d.rows[i] = NULL;
        }
    }
}

/**
 * @brief Keep a new widget under the others, and lay its screen out again once that is laid out.
 * @param s    The screen.
 * @param r    The request; r->widget is the place it must take.
 * @param kind WIDGET_*.
 */
static void widget_keep(screen_t *s, KodeScreenReqEvt const *r, uint8_t kind)
{
    const uint32_t i = r->widget;

    if ( (i == s->d.count) && (KODE_WIDGETS_MAX > i) )
    {
        (void)memcpy(s->d.text[i], r->text, sizeof(s->d.text[i]));
        s->d.text[i][KODE_SCREEN_TEXT_MAX - 1U] = '\0';
        (void)memset(s->d.unit[i], 0, sizeof(s->d.unit[i]));
        if ( (uint8_t)KODE_WIDGET_KIND_VALUE == kind )
        {
            /* The unit follows the number's NUL, inside the request. */
            const size_t from = strlen(s->d.text[i]) + 1U;

            for ( size_t n = 0U; ((from + n) < KODE_SCREEN_TEXT_MAX) && ((n + 1U) < sizeof(s->d.unit[i]))
                                && ('\0' != r->text[from + n]); n++ )
            {
                s->d.unit[i][n] = r->text[from + n];
            }
        }
        s->d.value[i] = 0;
        s->d.lo[i]    = 0;
        s->d.hi[i]    = 0;
        s->d.icon[i]  = NULL;
        if ( (uint8_t)KODE_WIDGET_KIND_SWITCH == kind )
        {
            /* The app's side sent 0 or 1. */
            s->d.value[i] = r->num[0];
        }
        else if ( ((uint8_t)KODE_WIDGET_KIND_SLIDER == kind) || ((uint8_t)KODE_WIDGET_KIND_PROGRESS == kind) )
        {
            /* The app's side held the value between the ends. */
            s->d.lo[i]    = r->num[0];
            s->d.hi[i]    = r->num[1];
            s->d.value[i] = r->num[2];
        }
        else if ( (uint8_t)KODE_WIDGET_KIND_ICON == kind )
        {
            /* The kit's const row of images, not the app's state: the app's side found it by name. */
            s->d.icon[i] = r->glyphs;
        }
        else if ( (uint8_t)KODE_WIDGET_KIND_LIST == kind )
        {
            s->d.value[i] = -1;
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a list's rows */
            s->d.rows[i] = (kode_wrows_t *)khal_alloc_psram(SCREEN_ALLOC_ALIGN, sizeof(kode_wrows_t));
            if ( NULL == s->d.rows[i] )
            {
                KLOG_E(TAG, "no memory for the rows of list %" PRIu32 "; they are dropped", i);
            }
        }
        else
        {
            /* no value */
        }
        s->d.kind[i]  = kind;
        s->d.color[i] = KODE_WIDGET_COLOR_KIT;
        s->d.flag[i]  = 0U;
        s->d.layer[i] = 0;
        s->d.size_w[i] = 0;
        s->d.size_h[i] = 0;
        s->d.count++;
        if ( s->glassed )
        {
            screen_lay(s);
        }
    }
    else
    {
        KLOG_W(TAG, "widget %" PRIu32 " is not the next one; dropped", i);
    }
}

/**
 * @brief Keep a new canvas or image under the others, and lay its screen out again once that is laid out.
 * @param s    The screen.
 * @param r    The request; r->widget is the place it must take, r->num[0] its screen.
 * @param kind KODE_WIDGET_KIND_CANVAS or KODE_WIDGET_KIND_IMAGE.
 */
static void canvas_keep(screen_t *s, KodeScreenReqEvt const *r, uint8_t kind)
{
    const uint32_t i = r->widget;

    if ( (i == s->d.count) && (KODE_WIDGETS_MAX > i) )
    {
        s->d.buf[i] = kode_canvasbuf_get(s->slot, (uint32_t)r->num[0], i);
        if ( NULL == s->d.buf[i] )
        {
            KLOG_W(TAG, "widget %" PRIu32 " has no pixels; it stays empty", i);
        }
        s->d.kind[i]  = kind;
        s->d.color[i] = KODE_WIDGET_COLOR_KIT;
        s->d.flag[i]  = KODE_LOOK_WIDGET_PIXELS;
        s->d.layer[i] = 0;
        s->d.size_w[i] = 0;
        s->d.size_h[i] = 0;
        s->d.count++;
        if ( s->glassed )
        {
            screen_lay(s);
        }
    }
    else
    {
        KLOG_W(TAG, "widget %" PRIu32 " is not the next one; dropped", i);
    }
}

/**
 * @brief The bytes of a text a request carries.
 * @param text The text, NUL-terminated within KODE_SCREEN_TEXT_MAX bytes.
 * @return Its bytes before the NUL, KODE_SCREEN_TEXT_MAX at most.
 */
static size_t request_text_len(const char *text)
{
    size_t n = 0U;

    while ( (KODE_SCREEN_TEXT_MAX > n) && ('\0' != text[n]) )
    {
        n++;
    }
    return n;
}

/**
 * @brief Write a text on a canvas in the kit's body face, a line at a time:
 *        the part of its ink the canvas shows, through one mask.
 * @param b     The canvas.
 * @param text  The text, NUL-terminated within KODE_SCREEN_TEXT_MAX bytes.
 * @param x     Column the alignment is measured from.
 * @param y     Row of the first line's top.
 * @param align Where x sits on the text.
 * @param color The colour, 0xRRGGBB.
 * @return true when written, also when none of it falls on the canvas;
 *         false when the face writes nothing or PSRAM has no room for the mask.
 */
static bool canvas_text(kode_canvasbuf_t *b, const char *text, int32_t x, int32_t y, kode_align_t align,
                        kode_color_t color)
{
    const size_t        len   = request_text_len(text);
    const kode_raster_t view  = kode_canvasbuf_view(b);
    kui_text_style_t    style = { KUI_TEXT_FACE_BODY, 0, 0U, KUI_TEXT_LEFT, 0U, 0U };
    kui_text_box_t      box   = { 0, 0, 0, 0, 0, 0, 0 };
    bool                ok    = false;

    if ( KODE_ALIGN_CENTER == align )
    {
        style.align = KUI_TEXT_CENTRE;
    }
    else if ( KODE_ALIGN_RIGHT == align )
    {
        style.align = KUI_TEXT_RIGHT;
    }
    else
    {
        /* left: the text starts at x */
    }
    if ( KODE_OK == kui_text_measure(text, len, &style, &box) )
    {
        int32_t left = x;

        if ( KUI_TEXT_CENTRE == style.align )
        {
            left = x - (box.w / TEXT_HALVES);
        }
        else if ( KUI_TEXT_RIGHT == style.align )
        {
            left = x - box.w;
        }
        else
        {
            /* left: x is the text's left */
        }

        /* The ink box on the canvas, cut to the canvas. */
        int32_t x0 = left + box.ink_x;
        int32_t y0 = y + box.ink_y;
        int32_t x1 = x0 + box.ink_w;
        int32_t y1 = y0 + box.ink_h;

        if ( 0 > x0 )
        {
            x0 = 0;
        }
        if ( 0 > y0 )
        {
            y0 = 0;
        }
        if ( x1 > (int32_t)view.w )
        {
            x1 = (int32_t)view.w;
        }
        if ( y1 > (int32_t)view.h )
        {
            y1 = (int32_t)view.h;
        }
        if ( (x1 <= x0) || (y1 <= y0) )
        {
            ok = true;
        }
        else
        {
            const int32_t  wide = x1 - x0;
            const int32_t  high = y1 - y0;
            const uint32_t w    = (uint32_t)wide;
            const uint32_t tall = (uint32_t)high;
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the mask is bytes */
            uint8_t *const mask = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)w * tall);

            if ( NULL == mask )
            {
                KLOG_W(TAG, "no PSRAM for the %" PRIu32 " x %" PRIu32 " mask of a text on a canvas", w, tall);
            }
            else
            {
                /* Blank from the allocator. The box moves to the part the canvas shows. */
                box.ink_x = x0 - left;
                box.ink_y = y0 - y;
                box.ink_w = (int32_t)w;
                box.ink_h = (int32_t)tall;
                if ( KODE_OK == kui_text_write(text, len, &style, &box, mask, NULL, w) )
                {
                    ok = kode_canvasbuf_blend_mask(b, x0, y0, mask, w, w, tall, color);
                }
                khal_free(mask);
            }
        }
    }
    return ok;
}

/**
 * @brief Write a text on a canvas, a line at a time.
 * @param s The kept screen at the request's slot; NULL for none.
 * @param r The request: the canvas's whole number in widget, x, y, colour and alignment in num.
 */
static void text_request(screen_t *s, KodeScreenReqEvt const *r)
{
    uint32_t          place = 0U;
    uint32_t          gen   = 0U;
    bool              drawn = false;
    kode_canvasbuf_t *b     = NULL;

    if ( kode_stage_node_split(r->widget, NULL, NULL, NULL) )
    {
        /* A stage canvas: its pixels are found by its handle. */
        b = kode_canvasbuf_find(r->widget);
    }
    else if ( kode_node_split(r->widget, NULL, &gen, &place) && (NULL != s) && (gen == s->gen) && (1U <= place)
              && (place <= s->d.count) && ((uint8_t)KODE_WIDGET_KIND_CANVAS == s->d.kind[place - 1U]) )
    {
        b = s->d.buf[place - 1U];
    }
    else
    {
        /* no canvas */
    }
    if ( NULL != b )
    {
        const uint32_t     shade = (uint32_t)r->num[2];
        const uint32_t     side  = shade >> KODE_TEXT_ALIGN_SHIFT;
        const kode_align_t align = (kode_align_t)side;

        drawn = canvas_text(b, r->text, r->num[0], r->num[1], align, shade & KODE_TEXT_RGB_MASK);
    }
    if ( !drawn )
    {
        KLOG_W(TAG, "no canvas %" PRIu32 ", or its text could not be written; dropped", r->widget);
    }
    /* Drawn or dropped, the caller is waiting, and is told which. */
    kode_widget_text_done((uint32_t)r->num[3], drawn);
}

/**
 * @brief Give a stage label the mask of its new text.
 *
 * The glyphs come from the body face's own bitmaps through kui_text. The mask is
 * the box of the lines' advances and of every glyph's ink, ink left of or
 * above the text's origin included; its corner's offset from the origin
 * goes with it, so the text stays where the app put it. A text with no
 * glyph and no advance takes the mask off. One whose mask is larger than
 * the accelerator reads, or has no PSRAM, is refused with the mask's size.
 *
 * @param g    The glass.
 * @param h    The screen's stage; NULL for none.
 * @param node The label's handle.
 * @param text The text, NUL-terminated within KODE_SCREEN_TEXT_MAX bytes.
 */
static void label_text(glass_t *g, kode_stage_screen_t *h, uint32_t node, const char *text)
{
    const size_t           len   = request_text_len(text);
    const kui_text_style_t style = { KUI_TEXT_FACE_BODY, 0, 0U, KUI_TEXT_LEFT, 0U, 0U };
    kui_text_box_t         box   = { 0, 0, 0, 0, 0, 0, 0 };

    if ( !kode_stage_screen_is_label(h, node) )
    {
        /* A label removed since, or of a stage gone: dropped as any change to it is. */
        KLOG_D(TAG, "the text of label %08" PRIx32 " finds no label; dropped", node);
    }
    else if ( KODE_OK != kui_text_measure(text, len, &style, &box) )
    {
        glass_refuse(g, KODE_STAGE_REFUSED_NODE);
    }
    else
    {
        const uint32_t w    = (uint32_t)box.ink_w;
        const uint32_t tall = (uint32_t)box.ink_h;
        kode_status_t  st   = KODE_OK;

        if ( (0U == w) || (0U == tall) )
        {
            st = kode_stage_screen_label(h, node, NULL, 0U, 0U, 0, 0);
        }
        else if ( !kode_stage_tex_ok(w, tall) )
        {
            glass_refuse_text(g, w, tall, false);
        }
        else
        {
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the mask is bytes */
            uint8_t *const mask = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)w * tall);

            if ( NULL == mask )
            {
                glass_refuse_text(g, w, tall, true);
            }
            else if ( KODE_OK != kui_text_write(text, len, &style, &box, mask, NULL, w) )
            {
                /* The face writes nothing: the label keeps the text it shows. */
                khal_free(mask);
                glass_refuse(g, KODE_STAGE_REFUSED_NODE);
            }
            else
            {
                /* Blank from the allocator; the text's origin sits at (-ink_x, -ink_y) in it. */
                st = kode_stage_screen_label(h, node, mask, w, tall, box.ink_x, box.ink_y);
            }
        }
        if ( KODE_OK == st )
        {
            uint32_t slot  = KODE_SLOT_NONE;
            uint32_t place = 0U;

            /* The label meets as the box its ink covers. */
            float    x     = 0.0f;
            float    y     = 0.0f;

            /* A label kept centred moves for its new box, on the glass as in its body. */
            if ( kode_stage_node_split(node, &slot, NULL, &place)
                 && kode_motion_label(slot, place, w, tall, box.ink_x, box.ink_y) && kode_motion_at(slot, place, &x, &y) )
            {
                (void)kode_stage_screen_set(h, node, KODE_NODE_PROP_POSITION, kode_f32_bits(x), kode_f32_bits(y));
            }
        }
        if ( (KODE_OK != st) && (KODE_ERROR != st) )
        {
            KLOG_D(TAG, "the mask of label %08" PRIx32 " is refused (status %d)", node, (int)st);
            glass_refuse(g, KODE_STAGE_REFUSED_NODE);
        }
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_BACKGROUND: a colour, which takes the picture away.
 * @param s The kept screen; NULL when the slot keeps none.
 * @param r The request: its generation in num[0], the colour in num[1].
 */
static void background_request(screen_t *s, KodeScreenReqEvt const *r)
{
    if ( (NULL == s) || ((uint32_t)r->num[0] != s->gen) )
    {
        KLOG_W(TAG, "no screen to take the background; dropped");
    }
    else
    {
        /* The stage's first layer, and no picture over it. */
        (void)kode_stage_screen_bg_rgb(s->stage, (uint32_t)r->num[1] & KODE_TEXT_RGB_MASK);
        (void)kode_stage_screen_bg_tex(s->stage, KSTAGE_TEX_NONE);
    }
}

/**
 * @brief The kept screen at @p slot, its slot's block cleared and kept when
 *        the slot keeps none yet.
 * @param g    The glass.
 * @param slot The slot, below KODE_SCREENS_MAX.
 * @return The screen.
 */
static screen_t *screen_take(glass_t *g, uint32_t slot)
{
    screen_t *s = g->kept[slot];

    if ( NULL == s )
    {
        s = g->block[slot];
        (void)memset(s, 0, sizeof(*s));
        s->slot       = slot;
        g->kept[slot] = s;
    }
    return s;
}

/**
 * @brief Free a screen's stage and its widget stage, the glass forgetting it framed them.
 * @param g The glass.
 * @param s The kept screen.
 */
static void screen_stages_free(glass_t *g, screen_t *s)
{
    kode_glass_forget(&g->glass, kode_stage_screen_stage(s->stage));
    kode_glass_forget(&g->glass, kode_wstage_stage(s->ws));
    kode_wstage_free(s->ws);
    s->ws = NULL;
    kode_stage_screen_free(s->stage);
    s->stage   = NULL;
    s->built         = false;
    s->glassed       = false;
    s->refused       = false;
    s->stage_refused = false;
}

/* ---- What the system shows over the screens ---- */

/**
 * @brief Whether the critical battery notice is asked for: owed, on an open glass.
 * @param g The glass.
 * @return true while it is.
 */
static bool notice_asked(const glass_t *g)
{
    return kode_glass_notice(&g->glass, g->notice_owed);
}

/**
 * @brief Whether the compass page is asked for.
 * @param g The glass.
 * @return true while its last request had a line.
 */
static bool compass_asked(const glass_t *g)
{
    return '\0' != g->compass.line[0];
}

/**
 * @brief Whether something asked of the system stage does not show: the
 *        notice or the page.
 * @param g The glass.
 * @return true when the glass's retry is to ask again.
 */
static bool system_short(const glass_t *g)
{
    const bool notice = notice_asked(g) && (!kode_system_notice_up(g->sys));
    const bool page   = compass_asked(g) && (!kode_system_compass_up(g->sys));

    return notice || page;
}

/**
 * @brief The one place the system stage follows what is asked: made when
 *        the notice or the compass page is asked and it is not made, the
 *        notice raised or taken down, the page raised, said on or taken
 *        down, and the stage freed once nothing is asked. What is refused is
 *        said, and asked again at the glass's retry.
 * @param g    The glass.
 * @param page true when the page's line or progress changed: it is said again.
 */
static void system_apply(glass_t *g, bool page)
{
    const bool asked = notice_asked(g) || compass_asked(g);

    if ( asked && (NULL == g->sys) )
    {
        g->sys = kode_system_create(g->e);
    }
    if ( NULL != g->sys )
    {
        if ( notice_asked(g) != kode_system_notice_up(g->sys) )
        {
            (void)kode_system_critical(g->sys, notice_asked(g));
        }
        if ( compass_asked(g) && (page || (!kode_system_compass_up(g->sys))) )
        {
            (void)kode_system_compass(g->sys, g->compass.line, g->compass.pct, true);
        }
        else if ( (!compass_asked(g)) && kode_system_compass_up(g->sys) )
        {
            (void)kode_system_compass(g->sys, g->compass.line, 0U, false);
        }
        else
        {
            /* the page as asked */
        }
    }
    if ( (NULL != g->sys) && (!asked) )
    {
        kode_glass_forget(&g->glass, kode_system_stage(g->sys));
        kode_system_free(g->sys);
        g->sys = NULL;
    }
    if ( system_short(g) && (!g->said_sys) )
    {
        /* Said once until all that is asked shows. */
        if ( NULL == g->sys )
        {
            KLOG_E(TAG, "no memory for the system stage (%" PRIu32 " bytes and its stage); tried again each second",
                   kode_system_bytes());
        }
        else
        {
            KLOG_W(TAG, "the system stage refused part of the notice or the compass page; tried again each second");
        }
    }
    g->said_sys = system_short(g);
}

/**
 * @brief POWER_CRITICAL_SIG: ask for the critical battery notice over the
 *        screen, or take it down once the cell is no longer critical.
 * @param g  The glass.
 * @param up true while the cell is critical.
 */
static void critical_take(glass_t *g, bool up)
{
    if ( up && (!g->notice_owed) && (!g->glass.open) )
    {
        KLOG_N(TAG, "critical battery said before the glass is open; the notice rises when it opens");
    }
    else if ( up && (!g->notice_owed) )
    {
        KLOG_N(TAG, "critical battery: notice up");
    }
    else if ( (!up) && g->notice_owed && g->glass.open )
    {
        KLOG_N(TAG, "critical battery over: notice down");
    }
    else if ( (!up) && g->notice_owed )
    {
        KLOG_N(TAG, "critical battery over before the glass opened: no notice rises");
    }
    else
    {
        /* as it was */
    }
    g->notice_owed = up;
    glass_change(g, KODE_GLASS_CHANGE_GLASS, KODE_SLOT_NONE);
    system_apply(g, false);
}

/**
 * @brief The panel came up or went down: an owed critical battery notice
 *        rises with it or goes down with it, and is said so.
 * @param g   The glass.
 * @param was Whether the panel was up before the event.
 */
static void panel_turned(glass_t *g, bool was)
{
    if ( g->notice_owed && (was != g->glass.open) )
    {
        if ( g->glass.open )
        {
            KLOG_N(TAG, "the glass opened: notice up");
            glass_change(g, KODE_GLASS_CHANGE_GLASS, KODE_SLOT_NONE);
        }
        else
        {
            KLOG_N(TAG, "the glass closed: notice down");
        }
        system_apply(g, false);
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_COMPASS: the page up with what it asks and
 *        its progress, or down for an empty line.
 * @param g The glass.
 * @param r The request: the line in text, the progress in num[0].
 */
static void compass_request(glass_t *g, KodeScreenReqEvt const *r)
{
    (void)memcpy(g->compass.line, r->text, sizeof(g->compass.line));
    g->compass.line[KODE_SCREEN_TEXT_MAX - 1U] = '\0';
    g->compass.pct = (uint32_t)r->num[0];
    system_apply(g, true);
}

/* ---- The touch ---- */

/**
 * @brief The kept screen an act of the press names, shown or not.
 * @param g The glass.
 * @param o The act.
 * @return The screen, laid out; NULL when its slot keeps another or none, or it was never laid out.
 */
static screen_t *act_screen(const glass_t *g, const kode_press_out_t *o)
{
    screen_t *s = screen_at(g, o->slot);

    if ( (NULL != s) && ((s->gen != o->gen) || (!s->built)) )
    {
        s = NULL;
    }
    return s;
}

/**
 * @brief A switch or a slider takes a value a finger gave it, when it is
 *        another than the one it holds: kept for the app, said, and
 *        KODE_EVENT_NODE_CHANGED sent.
 * @param s The screen.
 * @param i The widget's place.
 * @param v The value.
 */
static void act_value(screen_t *s, uint32_t i, int32_t v)
{
    if ( kode_look_value_take(&s->d.value[i], v) )
    {
        kode_widget_value_changed(s->slot, s->gen, i, v);
        widget_changed(s, i);
        (void)kode_event_push_node(KODE_EVENT_NODE_CHANGED, kode_node_make(s->slot, s->gen, i + 1U), v);
    }
}

/**
 * @brief A list's row a finger chose, the one chosen already included: kept
 *        for the app, said, and KODE_EVENT_NODE_SELECTED sent.
 * @param s   The screen.
 * @param i   The list's place.
 * @param row The row, from 0.
 */
static void act_row(screen_t *s, uint32_t i, int32_t row)
{
    s->d.value[i] = row;
    kode_widget_value_changed(s->slot, s->gen, i, row);
    widget_changed(s, i);
    (void)kode_event_push_node(KODE_EVENT_NODE_SELECTED, kode_node_make(s->slot, s->gen, i + 1U), row);
}

/**
 * @brief Do one act the press asked.
 * @param g The glass.
 * @param o The act.
 * @param t The sample that asked it.
 */
static void press_act(glass_t *g, const kode_press_out_t *o, TouchEvt const *t)
{
    screen_t *const s = act_screen(g, o);
    const bool      w = (NULL != s) && (KODE_WIDGETS_MAX > o->widget) && (o->widget < s->d.count);

    switch ( o->act )
    {
        case KODE_PRESS_DO_TAP: {
            if ( w )
            {
                kode_widget_tapped(s->slot, s->gen, o->widget);
                (void)kode_event_push_node(KODE_EVENT_NODE_PRESSED, kode_node_make(s->slot, s->gen, o->widget + 1U), 0);
            }
            break;
        }
        case KODE_PRESS_DO_VALUE: {
            if ( w )
            {
                act_value(s, o->widget, o->value);
            }
            break;
        }
        case KODE_PRESS_DO_ROW: {
            if ( w )
            {
                act_row(s, o->widget, o->value);
            }
            break;
        }
        case KODE_PRESS_DO_LOOK: {
            if ( w )
            {
                kode_wstage_press_look(s->ws, &s->d, o->widget, o->down);
            }
            break;
        }
        case KODE_PRESS_DO_SCROLL: {
            if ( (NULL != s) && (KODE_PRESS_SCROLLS > o->widget) )
            {
                kode_wstage_scroll_to(s->ws, o->widget, kui_scroll_pos(&s->scroll[o->widget]));
            }
            break;
        }
        case KODE_PRESS_DO_CLOSE: {
            if ( g->notice_owed )
            {
                KLOG_I(TAG, "critical battery: notice closed by a tap");
                g->notice_owed = false;
                system_apply(g, false);
            }
            break;
        }
        case KODE_PRESS_DO_TOUCHED: {
            (void)kode_event_push_touched(o->node, t->x, t->y);
            break;
        }
        default: {
            /* KODE_PRESS_DO_WAKE: the glass's owner wakes it; the contact acts on nothing. */
            break;
        }
    }
}

/**
 * @brief One touch sample through the press, and every act it asks.
 * @param g    The glass.
 * @param t    The sample.
 * @param t_ms Its time, khal_time_ms().
 */
static void press_feed(glass_t *g, TouchEvt const *t, uint32_t t_ms)
{
    screen_t *const    s = screen_at(g, g->shown);
    kode_press_glass_t pg;
    kode_press_out_t   out[KODE_PRESS_OUT_MAX];
    uint32_t           n = 0U;

    (void)memset(&pg, 0, sizeof(pg));
    (void)memset(out, 0, sizeof(out));
    pg.parked  = g->glass.parked;
    pg.notice  = kode_system_notice_up(g->sys);
    pg.compass = kode_system_compass_up(g->sys);
    pg.slot    = KODE_SLOT_NONE;
    pg.glass_w = KBSP_LCD_H_RES;
    pg.glass_h = KBSP_LCD_V_RES;
    if ( (NULL != s) && g->glass.open )
    {
        pg.app  = s->stage;
        pg.slot = s->slot;
        pg.gen  = s->gen;
        if ( s->built )
        {
            pg.ws     = s->ws;
            pg.d      = &s->d;
            pg.scroll = s->scroll;
        }
    }
    n = kode_press_sample(&g->press, &pg, t, t_ms, out, KODE_PRESS_OUT_MAX);
    for ( uint32_t i = 0U; i < n; i++ )
    {
        press_act(g, &out[i], t);
    }
    if ( 0U < n )
    {
        /* A look, a scroll or the notice closed: drawn at the next frame. */
        glass_change(g, KODE_GLASS_CHANGE_GLASS, KODE_SLOT_NONE);
    }
}

/**
 * @brief Before a kept screen is let go or started over: a contact on it
 *        lifts as a stale one, so it taps nothing, gives a button its look
 *        back and lets its scroller go.
 * @param g The glass.
 * @param s The screen.
 */
static void press_screen_lift(glass_t *g, const screen_t *s)
{
    const kode_press_t *const p = &g->press;

    if ( p->live && (p->slot == s->slot) && (p->gen == s->gen) )
    {
        TouchEvt lift;

        (void)memset(&lift, 0, sizeof(lift));
        lift.pressed = false;
        lift.stale   = true;
        lift.t_ms    = khal_time_ms();
        press_feed(g, &lift, lift.t_ms);
    }
}

/* ---- The kept screens ---- */

/**
 * @brief Start a kept screen over as the request describes it: its title and
 *        generation, no widget, and the stage holder and widget stage it carries.
 * @param g The glass.
 * @param s The screen.
 * @param r The request: the title in text, the generation in num[0], the holder in stage, the widget stage in widgets.
 */
static void screen_start(glass_t *g, screen_t *s, KodeScreenReqEvt const *r)
{
    press_screen_lift(g, s);
    rows_free(s);
    screen_stages_free(g, s);
    s->stage = r->stage;
    s->ws    = r->widgets;
    (void)memcpy(s->d.title, r->text, sizeof(s->d.title));
    s->d.title[KODE_SCREEN_TEXT_MAX - 1U] = '\0';
    s->gen     = (uint32_t)r->num[0];
    s->d.count = 0U;
    for ( uint32_t i = 0U; i < KODE_PRESS_SCROLLS; i++ )
    {
        kui_scroll_init(&s->scroll[i], 0.0f);
    }
}

/**
 * @brief Put a kept screen on the glass: on an open glass its stage made
 *        when no node made it yet, so a screen of widgets alone has one to
 *        stand on, and its widgets laid out the first time.
 * @param g The glass.
 * @param s The screen.
 */
static void screen_glass(glass_t *g, screen_t *s)
{
    if ( g->glass.open )
    {
        const bool made = (KODE_OK == kode_stage_screen_start(s->stage));

        s->glassed = true;
        if ( (!made) && (!s->stage_refused) )
        {
            /* Said once until it is made. */
            glass_refuse(g, KODE_STAGE_REFUSED_NODE);
        }
        s->stage_refused = !made;
        if ( !s->built )
        {
            screen_lay(s);
        }
    }
}

/**
 * @brief Say that the glass changed screen: the one it left is hidden, then
 *        the one it took is shown; nothing when it is the same screen.
 * @param left_slot The slot the glass showed, KODE_SLOT_NONE for none.
 * @param left_gen  That screen's generation.
 * @param slot      The slot it shows now.
 * @param gen       That screen's generation.
 */
static void glass_turned(uint32_t left_slot, uint32_t left_gen, uint32_t slot, uint32_t gen)
{
    if ( (left_slot != slot) || (left_gen != gen) )
    {
        if ( KODE_SLOT_NONE != left_slot )
        {
            (void)kode_event_push_node(KODE_EVENT_SCREEN_HIDDEN,
                                       kode_node_make(left_slot, left_gen, KODE_NODE_PLACE_ROOT), 0);
        }
        (void)kode_event_push_node(KODE_EVENT_SCREEN_SHOWN, kode_node_make(slot, gen, KODE_NODE_PLACE_ROOT), 0);
    }
}

/**
 * @brief The generation of the screen on the glass.
 * @param g The glass.
 * @return It; 0 when the glass shows none.
 */
static uint32_t shown_gen(const glass_t *g)
{
    const screen_t *const s   = screen_at(g, g->shown);
    uint32_t              gen = 0U;

    if ( NULL != s )
    {
        gen = s->gen;
    }
    return gen;
}

/**
 * @brief Put a kept screen on the glass, for kode_screen_new() and
 *        kode_screen_show() alike: another screen than the one shown starts
 *        at a pace of one and lifts a build refusal's back-off.
 * @param g         The glass.
 * @param s         The screen.
 * @param left_slot The slot the glass showed, read before @p s started.
 * @param left_gen  That screen's generation, read likewise.
 */
static void screen_onto_glass(glass_t *g, screen_t *s, uint32_t left_slot, uint32_t left_gen)
{
    if ( (left_slot != s->slot) || (left_gen != s->gen) )
    {
        /* Another screen's frames say nothing of this one's cost. */
        kode_look_pace_init(&g->pace);
        glass_change(g, KODE_GLASS_CHANGE_GLASS, KODE_SLOT_NONE);
    }
    g->shown = s->slot;
    glass_turned(left_slot, left_gen, s->slot, s->gen);
    screen_glass(g, s);
}

/**
 * @brief kode_screen_new(): the screen at the request's slot starts over as a
 *        new one and goes on the glass, and what the slot held is let go.
 * @param g The glass.
 * @param r The request.
 */
static void screen_new(glass_t *g, KodeScreenReqEvt const *r)
{
    screen_t *const s         = screen_take(g, r->slot);
    const uint32_t  left      = s->gen;
    const uint32_t  left_slot = g->shown;
    const uint32_t  left_gen  = shown_gen(g);

    /* What the glass showed is read before the slot takes its new generation. */
    screen_start(g, s, r);
    screen_onto_glass(g, s, left_slot, left_gen);
    /* The old widget stage is freed: no node shows its pixels, which go. */
    kode_canvasbuf_retire(r->slot, left);
    (void)memset(s->d.buf, 0, sizeof(s->d.buf));
}

/**
 * @brief Keep a new screen at the request's slot, not shown.
 * @param g The glass.
 * @param r The request.
 */
static void screen_make(glass_t *g, KodeScreenReqEvt const *r)
{
    if ( NULL != screen_at(g, r->slot) )
    {
        KLOG_W(TAG, "screen %" PRIu32 " is kept already; dropped", (uint32_t)r->slot);
        kode_wstage_free(r->widgets);
        kode_stage_screen_free(r->stage);
    }
    else
    {
        screen_start(g, screen_take(g, r->slot), r);
    }
}

/**
 * @brief Put the screen at @p slot on the glass; the one it replaces stays kept.
 * @param g    The glass.
 * @param slot The slot.
 */
static void screen_show(glass_t *g, uint32_t slot)
{
    screen_t *const s = screen_at(g, slot);

    if ( NULL == s )
    {
        KLOG_W(TAG, "no screen %" PRIu32 " to show; dropped", slot);
    }
    else
    {
        screen_onto_glass(g, s, g->shown, shown_gen(g));
    }
}

/**
 * @brief Let the screen at @p slot go: its stages, its pixels and its memory.
 * @param g    The glass.
 * @param slot The slot; not the one on the glass.
 */
static void screen_remove(glass_t *g, uint32_t slot)
{
    screen_t *const s = screen_at(g, slot);

    if ( (NULL == s) || (g->shown == slot) )
    {
        KLOG_W(TAG, "screen %" PRIu32 " is not kept, or is on the glass; not removed", slot);
    }
    else
    {
        /* A finger on it lifts first; its widget stage goes next: then no node shows its pixels. */
        press_screen_lift(g, s);
        screen_stages_free(g, s);
        kode_canvasbuf_retire(slot, s->gen);
        rows_free(s);
        g->kept[slot] = NULL;
    }
}

/**
 * @brief Keep what a KODE_SCREEN_OP_NODE asks: a widget hidden or shown, its layer, its place or size, or its removal.
 *
 * Nothing is drawn: node_settle() lays the screen out again.
 *
 * @param s The kept screen.
 * @param r The request: the widget's place in widget, KODE_NODE_PROP_* in num[0], the value in num[1].
 * @return true when the screen changed; false when the request was dropped.
 */
static bool node_set(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i       = r->widget;
    const uint32_t prop    = (uint32_t)r->num[0];
    bool           applied = true;

    if ( (i >= s->d.count) || (0U != (s->d.flag[i] & KODE_LOOK_WIDGET_GONE)) )
    {
        KLOG_W(TAG, "no widget %" PRIu32 " for property %" PRIu32 "; dropped", i, prop);
        applied = false;
    }
    else if ( KODE_NODE_PROP_VISIBLE == prop )
    {
        if ( 0 != r->num[1] )
        {
            s->d.flag[i] &= (uint8_t)~KODE_LOOK_WIDGET_HIDDEN;
        }
        else
        {
            s->d.flag[i] |= KODE_LOOK_WIDGET_HIDDEN;
        }
    }
    else if ( KODE_NODE_PROP_LAYER == prop )
    {
        s->d.layer[i] = r->num[1];
    }
    else if ( KODE_NODE_PROP_REMOVE == prop )
    {
        s->d.flag[i] |= KODE_LOOK_WIDGET_GONE;
    }
    else if ( KODE_NODE_PROP_POSITION == prop )
    {
        s->d.place_x[i] = r->num[1];
        s->d.place_y[i] = r->num[2];
        s->d.flag[i]   |= KODE_LOOK_WIDGET_PLACED;
    }
    else if ( KODE_NODE_PROP_SIZE == prop )
    {
        s->d.size_w[i] = r->num[1];
        s->d.size_h[i] = r->num[2];
    }
    else
    {
        KLOG_W(TAG, "unknown node property %" PRIu32 "; dropped", prop);
        applied = false;
    }
    return applied;
}

/**
 * @brief Lay a screen out again after node_set(), so what is seen counts for
 *        the look and the layers are in front of one another; a removed
 *        widget's nodes go with it, then its pixels.
 * @param s The kept screen.
 */
static void node_settle(screen_t *s)
{
    if ( s->glassed )
    {
        screen_lay(s);
    }
    for ( uint32_t i = 0U; i < s->d.count; i++ )
    {
        if ( (0U != (s->d.flag[i] & KODE_LOOK_WIDGET_GONE)) && (NULL != s->d.buf[i]) )
        {
            /* No node shows them now: the pixels can go. */
            s->d.buf[i] = NULL;
            kode_canvasbuf_retire_one(s->slot, s->gen, i);
        }
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_NODE: hide or show a widget, set its layer, place or size it, or remove it.
 * @param s The kept screen.
 * @param r The request.
 */
static void node_request(screen_t *s, KodeScreenReqEvt const *r)
{
    if ( node_set(s, r) )
    {
        node_settle(s);
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_ROW: keep a row at the end of a list and show it.
 * @param s The kept screen.
 * @param r The request: the list's place in widget, the row's number in num[0], its text.
 */
static void row_request(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i = r->widget;

    if ( (i < s->d.count) && (0U == (s->d.flag[i] & KODE_LOOK_WIDGET_GONE))
         && ((uint8_t)KODE_WIDGET_KIND_LIST == s->d.kind[i]) && (NULL != s->d.rows[i])
         && (KODE_LIST_ROWS_MAX > s->d.rows[i]->count)
         && ((uint32_t)r->num[0] == s->d.rows[i]->count) )
    {
        kode_wrows_t *const rows = s->d.rows[i];

        (void)memcpy(rows->text[rows->count], r->text, sizeof(rows->text[rows->count]));
        rows->text[rows->count][KODE_SCREEN_TEXT_MAX - 1U] = '\0';
        rows->count++;
        widget_changed(s, i);
    }
    else
    {
        KLOG_W(TAG, "no list %" PRIu32 " to take row %" PRId32 "; dropped", i, r->num[0]);
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_VALUE_SET: give a widget with a value the one the app set.
 *
 * The app's side sent the value as the widget takes it: a switch's 0 or 1, a
 * slider's or a progress bar's number between its ends, a list's row between
 * -1 and its last. The app's copy is set to it too, and nothing is sent.
 *
 * @param s The kept screen.
 * @param r The request: the widget's place in widget, the value in num[0].
 */
static void value_request(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i = r->widget;

    if ( (i < s->d.count) && (0U == (s->d.flag[i] & KODE_LOOK_WIDGET_GONE))
         && (((uint8_t)KODE_WIDGET_KIND_SWITCH == s->d.kind[i])
             || ((uint8_t)KODE_WIDGET_KIND_SLIDER == s->d.kind[i])
             || ((uint8_t)KODE_WIDGET_KIND_PROGRESS == s->d.kind[i])
             || ((uint8_t)KODE_WIDGET_KIND_LIST == s->d.kind[i])) )
    {
        s->d.value[i] = r->num[0];
        /* The app's copy follows the value the glass shows, in the one order
         * the Active Object applies them: a finger's change that came between
         * the set and its arrival is overtaken here, on both sides. */
        kode_widget_value_changed(s->slot, s->gen, i, s->d.value[i]);
        widget_changed(s, i);
    }
    else
    {
        KLOG_W(TAG, "no widget %" PRIu32 " with a value to set; dropped", i);
    }
}

/**
 * @brief Apply one request about a widget to its kept screen, and to its widget stage once that is laid out.
 * @param s The kept screen at the request's slot; NULL for none.
 * @param r The request.
 */
static void widget_request(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i = r->widget;

    if ( KODE_SCREEN_OP_DRAW_TEXT == r->op )
    {
        /* Answered whether the screen is there or not: its caller waits. */
        text_request(s, r);
    }
    else if ( NULL == s )
    {
        KLOG_W(TAG, "no screen %" PRIu32 " for request %" PRIu32 "; dropped", (uint32_t)r->slot,
               (uint32_t)r->op);
    }
    else
    {
        switch ( r->op )
        {
            case KODE_SCREEN_OP_TEXT: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_TEXT);
                break;
            }
            case KODE_SCREEN_OP_VALUE: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_VALUE);
                break;
            }
            case KODE_SCREEN_OP_BUTTON: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_BUTTON);
                break;
            }
            case KODE_SCREEN_OP_SWITCH: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_SWITCH);
                break;
            }
            case KODE_SCREEN_OP_SLIDER: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_SLIDER);
                break;
            }
            case KODE_SCREEN_OP_PROGRESS: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_PROGRESS);
                break;
            }
            case KODE_SCREEN_OP_LIST: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_LIST);
                break;
            }
            case KODE_SCREEN_OP_ROW: {
                row_request(s, r);
                break;
            }
            case KODE_SCREEN_OP_ICON: {
                widget_keep(s, r, (uint8_t)KODE_WIDGET_KIND_ICON);
                break;
            }
            case KODE_SCREEN_OP_VALUE_SET: {
                value_request(s, r);
                break;
            }
            case KODE_SCREEN_OP_CANVAS: {
                canvas_keep(s, r, (uint8_t)KODE_WIDGET_KIND_CANVAS);
                break;
            }
            case KODE_SCREEN_OP_IMAGE: {
                canvas_keep(s, r, (uint8_t)KODE_WIDGET_KIND_IMAGE);
                break;
            }
            case KODE_SCREEN_OP_SET: {
                if ( (i < s->d.count) && (0U == (s->d.flag[i] & KODE_LOOK_WIDGET_GONE))
                    && (((uint8_t)KODE_WIDGET_KIND_TEXT == s->d.kind[i])
                                       || ((uint8_t)KODE_WIDGET_KIND_VALUE == s->d.kind[i])) )
                {
                    (void)memcpy(s->d.text[i], r->text, sizeof(s->d.text[i]));
                    s->d.text[i][KODE_SCREEN_TEXT_MAX - 1U] = '\0';
                    widget_changed(s, i);
                }
                else
                {
                    KLOG_W(TAG, "no widget %" PRIu32 " to change; dropped", i);
                }
                break;
            }
            case KODE_SCREEN_OP_COLOR: {
                if ( (i < s->d.count) && (0U == (s->d.flag[i] & KODE_LOOK_WIDGET_GONE))
                    && ((uint8_t)KODE_WIDGET_KIND_CANVAS != s->d.kind[i])
                    && ((uint8_t)KODE_WIDGET_KIND_IMAGE != s->d.kind[i])
                    && ((uint8_t)KODE_WIDGET_KIND_SWITCH != s->d.kind[i])
                    && ((uint8_t)KODE_WIDGET_KIND_SLIDER != s->d.kind[i])
                    && ((uint8_t)KODE_WIDGET_KIND_PROGRESS != s->d.kind[i])
                    && ((uint8_t)KODE_WIDGET_KIND_LIST != s->d.kind[i])
                    && ((uint8_t)KODE_WIDGET_KIND_ICON != s->d.kind[i]) )
                {
                    s->d.color[i] = (uint32_t)r->num[0] & KODE_TEXT_RGB_MASK;
                    widget_changed(s, i);
                }
                else
                {
                    KLOG_W(TAG, "no widget %" PRIu32 " to paint; dropped", i);
                }
                break;
            }
            case KODE_SCREEN_OP_NODE: {
                node_request(s, r);
                break;
            }
            default: {
                KLOG_W(TAG, "unknown screen request %" PRIu32 "; dropped", (uint32_t)r->op);
                break;
            }
        }
    }
}

/* ---- A screen's stage: its requests ---- */

/**
 * @brief Set one property of a node of a screen's stage; a refusal is said at DEBUG.
 * @param h    The holder; may be NULL.
 * @param node The node's handle.
 * @param prop Its property.
 * @param a    The first value.
 * @param b    The second value.
 */
static void stage_change(kode_stage_screen_t *h, uint32_t node, uint32_t prop, int32_t a, int32_t b)
{
    const kode_status_t st = kode_stage_screen_set(h, node, prop, a, b);

    if ( KODE_OK != st )
    {
        KLOG_D(TAG, "stage node %08" PRIx32 " property %" PRIu32 " dropped (status %d)", node, prop, (int)st);
    }
}

/**
 * @brief A KODE_SCREEN_OP_STAGE_ADD: its texture into the engine's table, then the node.
 * @param h    The holder; may be NULL.
 * @param slot The kept screen's slot.
 * @param r    The request.
 * @return KODE_OK when the node was added.
 */
static kode_status_t stage_node_add(kode_stage_screen_t *h, uint32_t slot, KodeScreenReqEvt const *r)
{
    const uint32_t what   = (uint32_t)r->num[0];
    const uint32_t kind   = what & KODE_STAGE_ADD_KIND_MASK;
    const bool     hidden = (0U != (what & KODE_STAGE_ADD_HIDDEN));
    const uint32_t node   = kode_stage_node_make(slot, (uint32_t)r->num[1], r->widget);
    uint32_t       tex    = KSTAGE_TEX_NONE;
    kode_status_t  st     = KODE_DENIED;

    if ( NULL == h )
    {
        khal_free(r->pixels);
    }
    else if ( 0 != r->num[3] )
    {
        st = kode_stage_screen_tex(h->e, r->text, r->pixels, (uint32_t)r->num[3], &tex);
    }
    else
    {
        khal_free(r->pixels);
        st = KODE_OK;
    }
    if ( (KODE_OK == st) && ((uint32_t)KSTAGE_NODE_KIND_COUNT <= kind) )
    {
        kstage_tex_unref(kode_stages_tex(h->e), tex);
        st = KODE_DENIED;
    }
    else if ( KODE_OK == st )
    {
        st = kode_stage_screen_add(h, r->widget, (uint32_t)r->num[1], (kstage_kind_t)kind, (uint32_t)r->num[2], tex);
    }
    else
    {
        /* the texture was refused */
    }
    if ( (uint32_t)KSTAGE_NODE_CANVAS == kind )
    {
        /* The app opened the pixels under the node's handle; they are freed
         * here when the node is not added, else with its place. */
        kode_canvasbuf_t *const b = kode_canvasbuf_find(node);

        if ( KODE_OK == st )
        {
            st = kode_stage_screen_canvas(h, r->widget, b);
            if ( KODE_OK != st )
            {
                (void)kode_stage_screen_set(h, node, KODE_NODE_PROP_REMOVE, 0, 0);
            }
        }
        else
        {
            kode_canvasbuf_drop(b);
        }
    }
    if ( (KODE_OK == st) && hidden )
    {
        /* In the same step as the add: no frame shows it before the app's. */
        st = kode_stage_screen_set(h, node, KODE_NODE_PROP_VISIBLE, 0, 0);
    }
    return st;
}

/**
 * @brief Apply a request for a kept screen's stage: a node added or set, a
 *        sprite's picture, the stage's size, or its background picture. A
 *        refused one is said once and answered with the next frame.
 * @param g The glass.
 * @param r The request.
 */
static void stage_request(glass_t *g, KodeScreenReqEvt const *r)
{
    const screen_t *const s    = screen_at(g, r->slot);
    const uint32_t        slot = (uint32_t)r->slot;
    kode_stage_screen_t  *h    = NULL;
    uint32_t              tex  = KSTAGE_TEX_NONE;
    kode_status_t         st   = KODE_NO_RESOURCES;

    if ( NULL != s )
    {
        h = s->stage;
    }
    if ( (KODE_SCREEN_OP_STAGE_SET == r->op) && ((int32_t)KODE_NODE_PROP_TEXT == r->num[0]) )
    {
        label_text(g, h, (uint32_t)r->num[3], r->text);
    }
    else if ( KODE_SCREEN_OP_STAGE_SET == r->op )
    {
        stage_change(h, (uint32_t)r->num[3], (uint32_t)r->num[0], r->num[1], r->num[2]);
    }
    else
    {
        if ( KODE_SCREEN_OP_STAGE_ADD == r->op )
        {
            st = stage_node_add(h, slot, r);
        }
        else if ( NULL == h )
        {
            khal_free(r->pixels);
        }
        else if ( KODE_SCREEN_OP_STAGE_SIZE == r->op )
        {
            st = kode_stage_screen_size(h, (uint32_t)r->num[0], (uint32_t)r->num[1]);
        }
        else if ( KODE_SCREEN_OP_STAGE_IMAGE == r->op )
        {
            st = kode_stage_screen_tex(h->e, r->text, r->pixels, (uint32_t)r->num[1], &tex);
            if ( KODE_OK == st )
            {
                st = kode_stage_screen_image(h, (uint32_t)r->num[3], tex);
            }
        }
        else
        {
            st = kode_stage_screen_tex(h->e, r->text, r->pixels, (uint32_t)r->num[3], &tex);
            if ( KODE_OK == st )
            {
                st = kode_stage_screen_bg_tex(h, tex);
            }
        }
        if ( KODE_OK != st )
        {
            KLOG_D(TAG, "stage request %" PRIu32 " (place %" PRIu32 ") of screen %" PRIu32 " refused (status %d)",
                   (uint32_t)r->op, r->widget, slot, (int)st);
            glass_refuse(g, KODE_STAGE_REFUSED_NODE);
        }
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_STAGE_BURST or _SHAKE to the stage of the
 *        screen at its slot; a refused burst is said once.
 * @param g The glass.
 * @param r The request.
 */
static void flourish_request(glass_t *g, KodeScreenReqEvt const *r)
{
    const screen_t *const s  = screen_at(g, r->slot);
    kode_status_t         st = KODE_DENIED;

    if ( NULL == s )
    {
        /* no screen: nothing to spark */
    }
    else if ( KODE_SCREEN_OP_STAGE_SHAKE == r->op )
    {
        st = kode_stage_screen_shake(s->stage);
    }
    else
    {
        st = kode_stage_screen_burst(s->stage, kode_bits_f32(r->num[0]), kode_bits_f32(r->num[1]),
                                     (uint32_t)r->num[2]);
    }
    if ( KODE_OK != st )
    {
        KLOG_D(TAG, "sparks of screen %" PRIu32 " refused (status %d)", (uint32_t)r->slot, (int)st);
        glass_refuse(g, KODE_STAGE_REFUSED_NODE);
    }
}

/**
 * @brief Apply one change of a frame through the request it stands for.
 *
 * A change for a screen that is no longer kept, or for an older screen of the
 * slot, is dropped; a widget's removal is dropped by node_set()'s own check. A
 * stage node's goes to its screen's stage.
 *
 * @param g       The glass.
 * @param f       The frame.
 * @param c       The change.
 * @param settled Out: a bit per slot whose screen node_settle() must lay out again.
 */
static void change_apply(glass_t *g, const kode_frame_t *f, const kode_frame_change_t *c, uint32_t *settled)
{
    uint32_t         slot  = KODE_SLOT_NONE;
    uint32_t         gen   = 0U;
    uint32_t         place = KODE_NODE_PLACE_ROOT;
    screen_t        *s     = NULL;
    KodeScreenReqEvt r;

    if ( kode_node_split(c->node, &slot, &gen, &place) )
    {
        s = screen_at(g, slot);
    }
    if ( kode_stage_node_split(c->node, &slot, NULL, NULL) )
    {
        const screen_t *const owner = screen_at(g, slot);
        kode_stage_screen_t  *h     = NULL;

        if ( NULL != owner )
        {
            h = owner->stage;
        }
        if ( (KODE_NODE_PROP_TEXT == c->prop) && (KODE_FRAME_TEXTS_MAX > c->text) )
        {
            label_text(g, h, c->node, f->text[c->text]);
        }
        else
        {
            stage_change(h, c->node, c->prop, c->a, c->b);
        }
    }
    else if ( (NULL == s) || (gen != s->gen) || (KODE_NODE_PLACE_ROOT == place) )
    {
        KLOG_D(TAG, "a frame's change for node %" PRIu32 " finds no screen of it; dropped", c->node);
    }
    else
    {
        (void)memset(&r, 0, sizeof(r));
        r.slot   = (uint8_t)slot;
        r.widget = place - 1U;
        if ( (KODE_NODE_PROP_TEXT == c->prop) && (KODE_FRAME_TEXTS_MAX <= c->text) )
        {
            KLOG_W(TAG, "a frame's text for node %" PRIu32 " names no text of the frame; dropped", c->node);
        }
        else if ( KODE_NODE_PROP_TEXT == c->prop )
        {
            r.op = KODE_SCREEN_OP_SET;
            (void)memcpy(r.text, f->text[c->text], sizeof(r.text));
            r.text[KODE_SCREEN_TEXT_MAX - 1U] = '\0';
            widget_request(s, &r);
        }
        else if ( KODE_NODE_PROP_COLOR == c->prop )
        {
            r.op     = KODE_SCREEN_OP_COLOR;
            r.num[0] = c->a;
            widget_request(s, &r);
        }
        else if ( KODE_NODE_PROP_VALUE == c->prop )
        {
            r.op     = KODE_SCREEN_OP_VALUE_SET;
            r.num[0] = c->a;
            widget_request(s, &r);
        }
        else
        {
            r.op     = KODE_SCREEN_OP_NODE;
            r.num[0] = (int32_t)c->prop;
            r.num[1] = c->a;
            r.num[2] = c->b;
            if ( node_set(s, &r) )
            {
                *settled |= ((uint32_t)1U << slot);
            }
        }
    }
}

/* ---- The frames ---- */

/**
 * @brief The kept screen on the glass.
 * @param g The glass.
 * @return It; NULL before the first.
 */
static screen_t *screen_shown(const glass_t *g)
{
    return screen_at(g, g->shown);
}

/**
 * @brief Make the black stage when it is not made.
 * @param g The glass.
 */
static void black_make(glass_t *g)
{
    if ( NULL == g->black )
    {
        g->black = kode_stage_make(g->e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
    }
}

/**
 * @brief Whether something asked is refused and waits for the retry: the
 *        system stage or a part of what it shows, the black stage while
 *        the notice or the page is asked, or, on an open glass, the shown
 *        screen's stage or its widgets' stage.
 * @param g The glass.
 * @return true when it is.
 */
static bool glass_short(const glass_t *g)
{
    const screen_t *const s       = screen_shown(g);
    bool                  missing = system_short(g);

    if ( (NULL == g->black) && (notice_asked(g) || compass_asked(g)) )
    {
        missing = true;
    }
    if ( (NULL != s) && g->glass.open )
    {
        if ( (NULL == kode_stage_screen_stage(s->stage)) || (!s->built) )
        {
            missing = true;
        }
    }
    return missing;
}

/**
 * @brief The retry, the one place what was refused is asked again: the
 *        black stage, the system stage and what it shows, the shown
 *        screen's stage and its widgets' layout. Whatever is refused again
 *        waits for the next.
 * @param g The glass.
 */
static void glass_retry(glass_t *g)
{
    screen_t *const s = screen_shown(g);

    g->retry_armed = false;
    black_make(g);
    system_apply(g, false);
    if ( NULL != s )
    {
        screen_glass(g, s);
    }
}

/**
 * @brief The three stages a frame of the glass draws: the shown screen's,
 *        its widgets' (left out while the compass page is up, or while it
 *        was never laid out) and the system's. The black stage stands for
 *        the app's when the shown screen has no stage, and with no screen
 *        shown once the system shows or the glass drew a frame, so the
 *        page or notice taken down leaves the glass black.
 * @param g       The glass.
 * @param app     Receives the app's stage; NULL when nothing is to be drawn.
 * @param widgets Receives the widgets' stage, or NULL.
 * @param system  Receives the system's stage, or NULL.
 */
static void frame_parts(const glass_t *g, kode_stage_t **app, kode_stage_t **widgets, kode_stage_t **system)
{
    const screen_t *const s = screen_shown(g);

    *app     = NULL;
    *widgets = NULL;
    *system  = NULL;
    if ( NULL != s )
    {
        *app = kode_stage_screen_stage(s->stage);
        if ( s->built && (!kode_system_compass_up(g->sys)) )
        {
            *widgets = kode_wstage_stage(s->ws);
        }
    }
    if ( NULL != g->sys )
    {
        *system = kode_system_stage(g->sys);
    }
    if ( (NULL == *app) && ((NULL != s) || (NULL != *system) || (NULL != g->glass.framed)) )
    {
        *app = g->black;
    }
}

static void frame_fired(glass_t *g);

/**
 * @brief Arm the frame's one-shot for when the next step is due: a caller
 *        waiting, or a frame to draw with no back-off holding it, at the
 *        panel's first refresh at or after now that is the pace's refreshes
 *        after the last frame (kode_look_frame_due()); a frame to draw
 *        that a back-off holds, at the back-off's end; else the retry's time.
 *        One armed later is armed again sooner; one already due is run now.
 * @param g    The glass.
 * @param draw true when a frame is owed or a scroller moves by itself.
 */
static void frame_arm(glass_t *g, bool draw)
{
    kode_look_refresh_t r = { 0U, KBSP_LCD_FRAME_US, false };
    uint32_t            now = 0U;
    uint32_t            due = 0U;
    bool                grid = false;

    /* The stamp before the clock: a refresh that ends between the two reads is still before now. */
    r.seen = kode_glass_refresh(&r.at);
    now    = (uint32_t)khal_time_us();
    due    = kode_look_frame_due(g->frame_last, now, g->frame_once, &r, g->pace.div);
    grid   = true;
    if ( 0U == g->waiters )
    {
        if ( !draw )
        {
            due  = g->retry_at;
            grid = false;
        }
        else if ( kode_glass_waits(&g->glass, now) )
        {
            /* Nobody waits for an answer: only the draw, which waits for the back-off's end. */
            due  = g->glass.until;
            grid = false;
        }
        else
        {
            /* on the grid */
        }
        if ( g->retry_armed && kode_time_before(g->retry_at, due) )
        {
            due  = g->retry_at;
            grid = false;
        }
    }
    if ( g->frame_armed && kode_time_before(due, g->frame_due) )
    {
        g->frame_due  = due;
        g->frame_grid = grid;
        if ( QTimeEvt_disarm(&g->frame) )
        {
            g->frame_armed = false;
        }
        /* Else it fired: its signal on the way finds the sooner due time. */
    }
    if ( !g->frame_armed )
    {
        g->frame_due   = due;
        g->frame_grid  = grid;
        g->frame_armed = true;
        frame_fired(g);
    }
}

/**
 * @brief Answer every caller waiting for a frame with the time it is answered
 *        at; the refusal said since the last answer or lasting still, and a
 *        refused text's bytes, go to the caller posted last alone, so one
 *        answer is said once however many wait for it.
 * @param g The glass.
 */
static void glass_frame_answer(glass_t *g)
{
    const uint32_t at   = (uint32_t)khal_time_us();
    uint32_t       told  = 0U;
    uint32_t       bytes = 0U;

    if ( 0U != g->waiters )
    {
        /* Taken only for someone to hear it. */
        told = glass_answer(g, &bytes);
    }
    if ( 0U != g->waiters )
    {
        g->answered    = true;
        g->answered_at = at;
    }
    for ( uint32_t i = 0U; i < g->waiters; i++ )
    {
        if ( (i + 1U) == g->waiters )
        {
            kode_widget_frame_done(g->waiter[i], at, told, bytes);
        }
        else
        {
            kode_widget_frame_done(g->waiter[i], at, 0U, 0U);
        }
    }
    g->waiters = 0U;
}

/**
 * @brief Apply a KODE_SCREEN_OP_FRAME: its changes in order, each screen laid
 *        out once, the block freed, and its waiter kept for the next frame.
 * @param g The glass.
 * @param r The request.
 */
static void frame_request(glass_t *g, KodeScreenReqEvt const *r)
{
    kode_frame_t *const f    = r->frame;
    const uint32_t      wait = (uint32_t)r->num[3];
    uint32_t            settled = 0U;

    if ( NULL != f )
    {
        for ( uint32_t i = 0U; (i < f->count) && (KODE_FRAME_CHANGES_MAX > i); i++ )
        {
            change_apply(g, f, &f->change[i], &settled);
        }
        khal_free(f);
    }
    for ( uint32_t slot = 0U; KODE_SCREENS_MAX > slot; slot++ )
    {
        if ( 0U != ((settled >> slot) & 1U) )
        {
            node_settle(g->kept[slot]);
        }
    }
    if ( KODE_WAIT_SLOTS > (wait & KODE_WAIT_SLOT_MASK) )
    {
        uint32_t at = g->waiters;

        if ( g->answered )
        {
            const uint32_t posted = (uint32_t)r->num[0];

            /* The cost line's: the app's step since the answer, then the ask's wait in the queue. */
            g->answered = false;
            g->glass.app_us += posted - g->answered_at;
            g->glass.queue_us += (uint32_t)khal_time_us() - posted;
            g->glass.app_waits++;
        }

        /* A word of the same slot is a caller that gave up: it goes, and the last word moves to its place. */
        for ( uint32_t i = 0U; i < g->waiters; i++ )
        {
            if ( (g->waiter[i] & KODE_WAIT_SLOT_MASK) == (wait & KODE_WAIT_SLOT_MASK) )
            {
                at = i;
            }
        }
        if ( at == g->waiters )
        {
            g->waiters++;
        }
        else
        {
            g->waiter[at] = g->waiter[g->waiters - 1U];
        }
        /* The last word is the caller posted last: the one the answer's refusal goes to. */
        g->waiter[g->waiters - 1U] = wait;
        frame_arm(g, true);
    }
}

/**
 * @brief Build the shown screen's frame, when the glass may and a frame is
 *        owed, and keep what its build refused for the answer that follows.
 * @param g The glass.
 * @return The app's stage of a frame built, for screen_frame_run(); NULL for none.
 */
static kode_stage_t *screen_frame_build(glass_t *g)
{
    kode_stage_t *app     = NULL;
    kode_stage_t *widgets = NULL;
    kode_stage_t *system  = NULL;
    kode_stage_t *built   = NULL;
    bool          go      = false;

    frame_parts(g, &app, &widgets, &system);
    if ( NULL != app )
    {
        go = kode_glass_can_draw(&g->glass) && kode_glass_owed(&g->glass, app, widgets, system);
    }
    if ( go )
    {
        kode_stage_why_t why = KODE_STAGE_WHY_NONE;

        (void)kode_glass_frame_build(&g->glass, g->frame_last, app, widgets, system, &why);

        if ( KODE_STAGE_WHY_SAME == why )
        {
            /* Nothing changed: the glass shows it already. */
        }
        else if ( KODE_STAGE_WHY_NONE != why )
        {
            glass_refuse(g, (uint32_t)why);
        }
        else if ( g->glass.built )
        {
            built = app;
        }
        else
        {
            /* No frame was asked for: a back-off holds, and the refusal noted stays as it is. */
        }
    }
    return built;
}

/**
 * @brief Run the frame screen_frame_build() built, and keep how it went: the pace,
 *        from its build and its run, and a refusal of the display, which the
 *        next answer carries.
 * @param g   The glass.
 * @param app The app's stage of the frame built; NULL runs nothing.
 */
static void screen_frame_run(glass_t *g, const kode_stage_t *app)
{
    if ( NULL != app )
    {
        kode_status_t rc = KODE_DENIED;

        g->glass.pace = g->pace.div;
        rc            = kode_glass_frame_run(&g->glass, app);

        if ( KODE_OK == rc )
        {
            kode_stage_refusal_clear(&g->refusal);
            (void)kode_look_pace_note(&g->pace,
                                      kode_stage_step_cost(KODE_STAGE_WHY_NONE, g->glass.build_us,
                                                           g->glass.run_us),
                                      KBSP_LCD_FRAME_US);
        }
        else
        {
            /* AO_Display refused it, or it never ended: the glass keeps the last frame. */
            glass_refuse(g, KODE_STAGE_REFUSED_GLASS);
        }
    }
}

/**
 * @brief Whether a scroller of the shown screen moves by itself: thrown, or
 *        springing back to an end.
 * @param g The glass.
 * @return true while one does.
 */
static bool scrollers_moving(const glass_t *g)
{
    const screen_t *const s      = screen_shown(g);
    bool                  moving = false;

    for ( uint32_t i = 0U; (NULL != s) && s->built && (i < KODE_PRESS_SCROLLS); i++ )
    {
        if ( (KUI_SCROLL_THROW == s->scroll[i].phase) || (KUI_SCROLL_SETTLE == s->scroll[i].phase) )
        {
            moving = true;
        }
    }
    return moving;
}

/**
 * @brief Move every scroller of the shown screen that moves by itself to
 *        where it is now, its content with it.
 * @param g The glass.
 */
static void scrollers_step(glass_t *g)
{
    screen_t *const s   = screen_shown(g);
    const uint32_t  now = khal_time_ms();

    for ( uint32_t i = 0U; (NULL != s) && s->built && (i < KODE_PRESS_SCROLLS); i++ )
    {
        if ( kui_scroll_step(&s->scroll[i], now) )
        {
            kode_wstage_scroll_to(s->ws, i, kui_scroll_pos(&s->scroll[i]));
            glass_change(g, KODE_GLASS_CHANGE_GLASS, KODE_SLOT_NONE);
        }
    }
}

/**
 * @brief The pad held now, from the buttons' mask.
 * @return Each axis -1, 0 or 1; both ways held on one axis is 0.
 */
static kstage_pad_t pad_held(void)
{
    const uint32_t mask  = kode_sys_button_read_mask();
    const uint32_t right = (mask >> (uint32_t)KODE_SYS_BUTTON_RIGHT) & 1U;
    const uint32_t left  = (mask >> (uint32_t)KODE_SYS_BUTTON_LEFT) & 1U;
    const uint32_t down  = (mask >> (uint32_t)KODE_SYS_BUTTON_DOWN) & 1U;
    const uint32_t up    = (mask >> (uint32_t)KODE_SYS_BUTTON_UP) & 1U;
    kstage_pad_t   pad   = { 0, 0 };

    pad.x = (int32_t)right - (int32_t)left;
    pad.y = (int32_t)down - (int32_t)up;
    return pad;
}

/**
 * @brief Whether a waiter's next wait holds the motion: it was answered
 *        within KODE_FRAME_HOLD_MS and has not asked again, so the frame
 *        its wait asks steps the motion with its own changes.
 * @param g   The glass.
 * @param now Now, khal_time_us() cut to 32 bits.
 * @return true while it holds.
 */
static bool motion_held(const glass_t *g, uint32_t now)
{
    return g->answered && ((now - g->answered_at) < MOTION_HOLD_US);
}

/**
 * @brief Step the shown screen's bodies, sparks and shake by the time from
 *        the last step to this frame's due time, never more than
 *        KSTAGE_STEP_MAX_S, and set what moved on its stage; a waiter's wait
 *        holds it (motion_held()). The due time, not the time the step runs:
 *        the frame shows the stage at its refresh, so a late step moves no
 *        node further than the refresh it lands on.
 * @param g The glass, its frame_last the frame's due time.
 */
static void motion_step(glass_t *g)
{
    screen_t *const s   = screen_shown(g);
    const uint32_t  now = (uint32_t)khal_time_us();

    if ( (NULL != s) && (NULL != s->stage) && g->motion_on && !motion_held(g, now) )
    {
        const uint32_t at   = g->frame_last;
        uint32_t       gone = 0U;

        if ( !kode_time_before(at, g->motion_at) )
        {
            gone = at - g->motion_at;
        }
        const float sec = (float)gone / MOTION_US_PER_S;

        g->motion_at    = at;
        g->motion_moved = kode_motion_step(s->stage->slot, sec, pad_held(), s->stage);
        (void)kode_stage_screen_sparks(s->stage, sec);
        /* The cost line's: the step alone. */
        g->glass.motion_us += (uint32_t)khal_time_us() - now;
    }
}

/**
 * @brief Whether the shown screen's motion goes on: a body that can move and
 *        moved at the last step, or may since a request or a button came; a
 *        spark; a shake. Starts the motion's clock when it wakes.
 * @param g The glass.
 * @return true when the next frame steps something.
 */
static bool motion_live(glass_t *g)
{
    const screen_t *const s    = screen_shown(g);
    bool                  live = false;

    if ( (NULL != s) && (NULL != s->stage) )
    {
        live = kode_stage_screen_sparks_live(s->stage) ||
               ((g->motion_moved || g->motion_woke) && kode_motion_live(s->stage->slot, pad_held()));
    }
    if ( live && !g->motion_on )
    {
        g->motion_at    = (uint32_t)khal_time_us();
        g->motion_moved = true;
    }
    g->motion_on   = live;
    g->motion_woke = false;
    return live;
}

/**
 * @brief After every step: a frame owed armed, or the glass that cannot draw
 *        the shown screen's stage refused once. A back-off arms the frame
 *        for its end; a scroller moving by itself arms the next; something
 *        refused arms the retry, KODE_GLASS_RETRY_US on.
 * @param g The glass.
 */
static void glass_owe(glass_t *g)
{
    kode_stage_t        *app     = NULL;
    kode_stage_t        *widgets = NULL;
    kode_stage_t        *system  = NULL;
    screen_t *const      s       = screen_shown(g);
    bool                 draw    = false;

    if ( NULL != s )
    {
        kode_stage_screen_canvases(s->stage);
        if ( s->built )
        {
            kode_wstage_canvases(s->ws, &s->d);
        }
    }
    frame_parts(g, &app, &widgets, &system);
    if ( (NULL == app) || (!g->glass.open) || g->glass.parked )
    {
        /* nothing to draw, nor a glass to refuse */
    }
    else if ( !kode_glass_can_draw(&g->glass) )
    {
        /* No two framebuffers, or a frame lost this boot. */
        glass_refuse(g, KODE_STAGE_REFUSED_GLASS);
    }
    else if ( motion_live(g) || kode_glass_owed(&g->glass, app, widgets, system) || scrollers_moving(g) )
    {
        draw = true;
    }
    else
    {
        /* the glass shows it already */
    }
    if ( glass_short(g) && (!g->retry_armed) )
    {
        g->retry_armed = true;
        g->retry_at    = (uint32_t)khal_time_us() + KODE_GLASS_RETRY_US;
    }
    if ( draw || g->retry_armed )
    {
        frame_arm(g, draw);
    }
}

/**
 * @brief The frame's one-shot, or a frame due when it was asked for: before
 *        its due time, armed again for it; at or past it, the kept screens
 *        settled (screens_settle()), what was refused tried again once its
 *        retry is due, the scrollers stepped, the frame
 *        built unless a back-off holds it, the waiters answered, also while
 *        the glass draws nothing, then the frame built run.
 * @param g The glass.
 */
static void frame_fired(glass_t *g)
{
    const uint32_t now   = (uint32_t)khal_time_us();
    /* A refresh due with a flip on its way: the build's wait for the flip
       lands the frame on it, fired up to a tick early. */
    const bool     flip  = g->frame_grid && kode_glass_flip_on_way(&g->glass);
    uint32_t       ticks = kode_look_frame_ticks(g->frame_due, now, FRAME_US_PER_TICK, flip);

    if ( FRAME_TICKS_MAX < ticks )
    {
        /* A due time is never more than a back-off ahead; a later one is armed for that and checked again. */
        ticks = FRAME_TICKS_MAX;
    }
    if ( 0U != ticks )
    {
        QTimeEvt_armX(&g->frame, ticks, 0U);
    }
    else
    {
        /* A frame is built from settled columns: a request that asked for it
         * in its own step has not reached screen_event()'s settle yet. */
        screens_settle(g);
        /* The step's work so far is between two frames: the cost line's asks. */
        g->glass.asks_us += (uint32_t)khal_time_us() - g->step_at;
        g->frame_armed = false;
        g->frame_last  = g->frame_due;
        g->frame_once  = true;
        if ( g->retry_armed && (!kode_time_before(now, g->retry_at)) )
        {
            glass_retry(g);
        }
        scrollers_step(g);
        motion_step(g);
        /* A back-off holds the draw alone (nothing is built then); the waiters
         * are answered once the frame is built, before it runs, so the app's
         * step runs beside the drawing and its changes reach the next frame. */
        const kode_stage_t *const built = screen_frame_build(g);

        if ( NULL == built )
        {
            /* Nothing drawn, for whatever reason: the step fits one refresh. */
            (void)kode_look_pace_note(&g->pace, kode_stage_step_cost(KODE_STAGE_WHY_SAME, 0U, 0U),
                                      KBSP_LCD_FRAME_US);
        }
        glass_frame_answer(g);
        screen_frame_run(g, built);
        g->step_at = (uint32_t)khal_time_us();
    }
}

/**
 * @brief Lift a build refusal's back-off when kode_glass_lifts() says the
 *        change is drawn.
 * @param g    The glass.
 * @param what What changed.
 * @param slot The screen's slot, for KODE_GLASS_CHANGE_SCREEN.
 */
static void glass_change(glass_t *g, kode_glass_change_t what, uint32_t slot)
{
    if ( kode_glass_lifts(what, slot, g->shown) )
    {
        kode_glass_changed(&g->glass);
    }
}

/**
 * @brief Weigh a frame's changes: each to its screen's slot, a widget's or a
 *        stage node's.
 * @param g The glass.
 * @param f The frame; NULL for a wait with no change.
 */
static void frame_lifts(glass_t *g, const kode_frame_t *f)
{
    for ( uint32_t i = 0U; (NULL != f) && (i < f->count) && (KODE_FRAME_CHANGES_MAX > i); i++ )
    {
        uint32_t slot = KODE_SLOT_NONE;

        if ( !kode_stage_node_split(f->change[i].node, &slot, NULL, NULL) )
        {
            (void)kode_node_split(f->change[i].node, &slot, NULL, NULL);
        }
        glass_change(g, KODE_GLASS_CHANGE_SCREEN, slot);
    }
}

/**
 * @brief Apply one request: to the glass, or to the kept screen at its slot.
 *        One that changes what is drawn lifts a build refusal's back-off
 *        (kode_glass_lifts()).
 * @param g The glass.
 * @param r The request.
 */
static void request_apply(glass_t *g, KodeScreenReqEvt const *r)
{
    if ( ((uint8_t)KODE_SCREEN_OP_SHOW == r->op) || ((uint8_t)KODE_SCREEN_OP_NEW == r->op) )
    {
        /* screen_onto_glass() decides: only another screen on the glass changes it. */
    }
    else if ( (uint8_t)KODE_SCREEN_OP_COMPASS == r->op )
    {
        glass_change(g, KODE_GLASS_CHANGE_GLASS, KODE_SLOT_NONE);
    }
    else if ( (uint8_t)KODE_SCREEN_OP_FRAME == r->op )
    {
        frame_lifts(g, r->frame);
    }
    else
    {
        glass_change(g, KODE_GLASS_CHANGE_SCREEN, (uint32_t)r->slot);
    }
    switch ( r->op )
    {
        case KODE_SCREEN_OP_NEW: {
            screen_new(g, r);
            break;
        }
        case KODE_SCREEN_OP_MAKE: {
            screen_make(g, r);
            break;
        }
        case KODE_SCREEN_OP_SHOW: {
            screen_show(g, r->slot);
            break;
        }
        case KODE_SCREEN_OP_REMOVE: {
            screen_remove(g, r->slot);
            break;
        }
        case KODE_SCREEN_OP_BACKGROUND: {
            background_request(screen_at(g, r->slot), r);
            break;
        }
        case KODE_SCREEN_OP_FRAME: {
            frame_request(g, r);
            break;
        }
        case KODE_SCREEN_OP_STAGE_ADD:
        case KODE_SCREEN_OP_STAGE_SET:
        case KODE_SCREEN_OP_STAGE_SIZE:
        case KODE_SCREEN_OP_STAGE_BG:
        case KODE_SCREEN_OP_STAGE_IMAGE: {
            stage_request(g, r);
            break;
        }
        case KODE_SCREEN_OP_COMPASS: {
            compass_request(g, r);
            break;
        }
        case KODE_SCREEN_OP_STAGE_BURST:
        case KODE_SCREEN_OP_STAGE_SHAKE: {
            flourish_request(g, r);
            break;
        }
        default: {
            widget_request(screen_at(g, r->slot), r);
            break;
        }
    }
}

/**
 * @brief DISPLAY_PARK_SIG: no frame is drawn until the repaint, and the
 *        park is answered, as AO_Display waits for it.
 * @param g   The glass.
 * @param seq The park's number.
 */
static void glass_park(glass_t *g, uint32_t seq)
{
    kode_glass_park(&g->glass);
    if ( KODE_OK != kode_sys_screen_parked(seq) )
    {
        KLOG_E(TAG, "the park %" PRIu32 " could not be answered", seq);
    }
}

/**
 * @brief The table's prepare(): take the glass's memory, the stages' engine
 *        and every slot's screen, in the caller's task, so the Active Object
 *        never allocates one.
 * @return true when the glass, the engine and every screen have their
 *         memory (also when they already had); false with the error set,
 *         naming the bytes asked for.
 */
static bool screen_prepare(void)
{
    bool ok = false;

    if ( NULL == s_glass )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a glass_t */
        s_glass = (glass_t *)khal_alloc_psram(SCREEN_ALLOC_ALIGN, sizeof(glass_t));
        if ( NULL != s_glass )
        {
            (void)memset(s_glass, 0, sizeof(*s_glass));
            s_glass->shown = KODE_SLOT_NONE;
            kode_look_pace_init(&s_glass->pace);
        }
        else
        {
            kode_err_set("no memory for the screen's stage (%" PRIu32 " bytes)", (uint32_t)sizeof(glass_t));
        }
    }
    if ( (NULL != s_glass) && (NULL == s_glass->e) )
    {
        s_glass->e = kode_stages_create();
        if ( NULL == s_glass->e )
        {
            kode_err_set("no memory for the screen's stage (%" PRIu32 " bytes)", kode_stages_bytes());
        }
    }
    if ( (NULL != s_glass) && (NULL != s_glass->e) )
    {
        ok = true;
        for ( uint32_t i = 0U; ok && (i < (uint32_t)KODE_SCREENS_MAX); i++ )
        {
            if ( NULL == s_glass->block[i] )
            {
                /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a screen_t */
                s_glass->block[i] = (screen_t *)khal_alloc_psram(SCREEN_ALLOC_ALIGN, sizeof(screen_t));
            }
            if ( NULL == s_glass->block[i] )
            {
                kode_err_set("no memory for the screen's stage (%" PRIu32 " bytes)", (uint32_t)sizeof(screen_t));
                ok = false;
            }
        }
    }
    /* A face that fails is said in the log and writes nothing; the screen goes on. */
    (void)kui_text_prepare();
    return ok;
}

/**
 * @brief The table's attach(): the frame's one-shot, the black stage the
 *        system is drawn over with no screen shown, and the glass subscribed
 *        to the panel, the battery and the touch feed.
 * @param ao The standard layer's Active Object.
 */
static void screen_attach(QActive *ao)
{
    QTimeEvt_ctorX(&s_glass->frame, ao, (enum_t)KODE_SCREEN_FRAME_SIG, 0U);
    black_make(s_glass);
    if ( NULL == s_glass->black )
    {
        KLOG_E(TAG, "no memory for the black stage (%" PRIu32 " bytes); with no screen shown, no notice and no"
               " compass page until it is made, tried each second while one is asked", kode_stage_bytes());
    }
    kode_glass_start(ao);
}

/**
 * @brief The table's event(): the panel's, the battery's and the touch
 *        feed's signals, the frame's one-shot and the screen's requests.
 * @param e The event.
 * @return true when handled.
 */
static bool screen_event(QEvt const *e)
{
    /* Events come only after attach(), and prepare() took the glass before it: g is never NULL. */
    glass_t *const g       = s_glass;
    bool           handled = true;

    g->step_at = (uint32_t)khal_time_us();
    if ( (QSignal)KODE_SCREEN_FRAME_SIG != e->sig )
    {
        /* A request or a button may set something moving: the next owe looks. */
        g->motion_woke = true;
    }
    switch ( e->sig )
    {
        case DISPLAY_STATE_SIG: {
            const bool was = g->glass.open;

            if ( kode_glass_open(&g->glass, Q_EVT_CAST(DisplayStateEvt)) && (NULL != screen_shown(g)) )
            {
                screen_glass(g, screen_shown(g));
            }
            panel_turned(g, was);
            break;
        }
        case TOUCH_EVT_SIG: {
            press_feed(g, Q_EVT_CAST(TouchEvt), Q_EVT_CAST(TouchEvt)->t_ms);
            break;
        }
        case DISPLAY_REPAINT_SIG: {
            kode_glass_repaint(&g->glass);
            break;
        }
        case DISPLAY_PARK_SIG: {
            glass_park(g, Q_EVT_CAST(DisplayParkEvt)->seq);
            break;
        }
        case POWER_CRITICAL_SIG: {
            critical_take(g, Q_EVT_CAST(PowerCriticalEvt)->critical);
            break;
        }
        case KODE_SCREEN_FRAME_SIG: {
            frame_fired(g);
            break;
        }
        case KODE_SCREEN_REQ_SIG: {
            request_apply(g, Q_EVT_CAST(KodeScreenReqEvt));
            break;
        }
        case BUTTON_EVT_SIG: {
            /* The pad moves a body: the owe after this step looks. */
            break;
        }
        default: {
            handled = false;
            break;
        }
    }
    if ( handled )
    {
        screens_settle(g);
        glass_owe(g);
        g->glass.asks_us += (uint32_t)khal_time_us() - g->step_at;
    }
    return handled;
}

const kode_screen_ops_t kode_screen_ops = { &screen_prepare, &screen_attach, &screen_event };
