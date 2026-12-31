/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file display_compose.c
 * @brief The pixel accelerator behind AO_Display: a frame's request, its slices, its answer and the `compose` row.
 */
#include "display_compose.h"
#include "display_ask.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "kaos.h"
#include "kbsp_board.h"
#include "kdrv_compose.h"
#include "kdrv_compose_frame.h"
#include "kdrv_display.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kode_log.h"

#define TAG "kaos.display"

/**
 * @brief How long one step of AO_Display runs a frame's passes, us.
 *
 * About one pass over the whole glass: a frame longer than that goes on in
 * the next step, so what waits in AO_Display's queue is served in between.
 */
#define DISPLAY_COMPOSE_STEP_US  4000U

#define DISPLAY_COMPOSE_WAIT_MAX  4U  /**< Frames that wait while one runs: one an asker. */

/** @brief The frame AO_Display runs now. AO_Display's thread only. */
typedef struct {
    kdrv_compose_frame_t *frame;  /**< The frame; NULL when none runs. */
    display_ask_t        *ask;    /**< Its asker. */
    uint32_t              gen;    /**< The asker's tag. */
    kdrv_compose_pic_t    dst;    /**< Its destination as it is written. */
    bool                  glass;  /**< A pass reads the frame on the glass. */
    uint16_t              next;   /**< The next pass to run. */
    kode_status_t         rc;     /**< What it came to so far. */
    bool                  said;   /**< That its next step found no room is logged. */
} compose_live_t;

static compose_live_t s_compose_live;

/** The flip in AO_Display's queue, not served yet; NULL when none. No frame begins until it is. */
static FlushEvt const *s_flip;

static QEQueue s_wait;  /**< Frames that wait, in order. */

/**
 * @brief Post a frame to AO_Display, leaving its queue the margin it keeps.
 * @param ask   The asker's state.
 * @param frame The frame.
 * @param gen   The asker's tag for this request.
 * @return true once the request is in AO_Display's queue.
 */
static bool compose_post(display_ask_t *ask, kdrv_compose_frame_t *frame, uint32_t gen)
{
    DisplayComposeReqEvt * const e = Q_NEW_X(DisplayComposeReqEvt, 0U, DISPLAY_COMPOSE_REQ_SIG);
    bool posted = false;

    if ( NULL != e )
    {
        e->frame = frame;
        e->ask   = ask;
        e->gen   = gen;
        /* A request that does not fit is recycled by the post itself. */
        posted = QACTIVE_POST_X(AO_Display, &e->super, KQP_DISPLAY_CMD_MARGIN, (void *)0);
    }
    return posted;
}

/**
 * @brief Clear a frame's answer.
 * @param frame The frame.
 */
static void compose_unanswered(kdrv_compose_frame_t *frame)
{
    frame->done   = 0U;
    frame->failed = (uint16_t)KDRV_COMPOSE_NO_PASS;
    frame->why    = (uint8_t)KDRV_COMPOSE_WHY_NONE;
    frame->owed   = false;
    frame->us     = 0U;
}

kode_status_t display_compose_run(display_ask_t *ask, kdrv_compose_frame_t *frame,
                                  uint32_t timeout_ms)
{
    kode_status_t rc  = KODE_NO_RESOURCES;
    uint32_t      gen = 0U;

    if ( (NULL == ask) || (NULL == frame) )
    {
        rc = KODE_DENIED;
    }
    else
    {
        compose_unanswered(frame);
        if ( display_ask_begin(ask, &gen) && compose_post(ask, frame, gen) )
        {
            rc = display_ask_end(ask, gen, timeout_ms, DISPLAY_COMPOSE_RUN_MAX_MS, "compose");
        }
        else
        {
            /* No request was made: there is nothing to wait for. */
            frame->why = (uint8_t)KDRV_COMPOSE_WHY_BUSY;
        }
    }
    return rc;
}

void display_compose_init(void)
{
    /* The frames' room: a QEQueue holds one more than its ring. */
    static QEvtPtr sto[DISPLAY_COMPOSE_WAIT_MAX - 1U];

    (void)memset(&s_compose_live, 0, sizeof(s_compose_live));
    s_flip = NULL;
    QEQueue_init(&s_wait, sto, Q_DIM(sto));
}

/**
 * @brief The frame on the glass, as a picture.
 * @param pic Receives it.
 * @return false when there is none: a panel with one framebuffer, or none up.
 */
static bool compose_glass(kdrv_compose_pic_t *pic)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the driver hands the framebuffer back as void * */
    uint8_t * const front = (uint8_t *)kdrv_display_front_buffer();

    (void)memset(pic, 0, sizeof(*pic));
    if ( NULL != front )
    {
        pic->px    = front;
        pic->bytes = (uint32_t)KDRV_DISPLAY_FB_BYTES;
        pic->w     = (uint16_t)KBSP_LCD_H_RES;
        pic->h     = (uint16_t)KBSP_LCD_V_RES;
        pic->fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB888;
    }
    return NULL != front;
}

/**
 * @brief Stop the live frame: no more of its passes run.
 * @param rc   What it came to.
 * @param at   The pass it stopped at, or KDRV_COMPOSE_NO_PASS.
 * @param why  Why.
 */
static void compose_stop(kode_status_t rc, uint16_t at, kdrv_compose_why_t why)
{
    s_compose_live.rc            = rc;
    s_compose_live.frame->failed = at;
    s_compose_live.frame->why    = (uint8_t)why;
}

/**
 * @brief Take a frame's request and see whether it may run: every pass is checked before any runs.
 *
 * A request its asker stopped waiting for is dropped unread. A refused one is
 * answered here.
 *
 * @param q The request.
 * @return true when the frame is live, its passes to be run.
 */
static bool compose_begin(DisplayComposeReqEvt const *q)
{
    bool live = false;

    if ( !display_ask_take(q->ask, q->gen) )
    {
        KLOG_W(TAG, "a compose frame its asker stopped waiting for is dropped");
    }
    else
    {
        kdrv_compose_frame_t * const f = q->frame;
        kdrv_compose_why_t   why = KDRV_COMPOSE_WHY_NONE;
        uint16_t             bad = (uint16_t)KDRV_COMPOSE_NO_PASS;

        s_compose_live.frame = f;
        s_compose_live.ask   = q->ask;
        s_compose_live.gen   = q->gen;
        s_compose_live.next  = 0U;
        s_compose_live.rc    = KODE_OK;
        s_compose_live.said  = false;
        s_compose_live.glass = false;
        compose_unanswered(f);
        s_compose_live.dst   = f->dst;
        for ( uint16_t i = 0U; (i < f->count) && (i < (uint16_t)KDRV_COMPOSE_FRAME_MAX); i++ )
        {
            if ( 0U != (f->pass[i].flags & (uint8_t)KDRV_COMPOSE_GLASS) )
            {
                s_compose_live.glass = true;
            }
        }
        if ( (uint8_t)KDRV_COMPOSE_TO_BACK == f->to )
        {
            /* cppcheck-suppress misra-c2012-11.5 ; the driver hands the framebuffer back as void * */
            uint8_t * const back = (uint8_t *)kdrv_display_back_buffer();

            (void)memset(&s_compose_live.dst, 0, sizeof(s_compose_live.dst));
            if ( NULL != back )
            {
                s_compose_live.dst.px    = back;
                s_compose_live.dst.bytes = (uint32_t)KDRV_DISPLAY_FB_BYTES;
                s_compose_live.dst.w     = (uint16_t)KBSP_LCD_H_RES;
                s_compose_live.dst.h     = (uint16_t)KBSP_LCD_V_RES;
                s_compose_live.dst.fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB888;
            }
        }

        if ( display_asleep() )
        {
            /* The link is down and the framebuffers may be gone; the
             * renderer was parked before it went. Said, not served. */
            KLOG_W(TAG, "a compose frame is refused: the glass is asleep");
            compose_stop(KODE_DENIED, (uint16_t)KDRV_COMPOSE_NO_PASS, KDRV_COMPOSE_WHY_ASLEEP);
        }
        else if ( ((uint8_t)KDRV_COMPOSE_TO_BACK == f->to) && (NULL == s_compose_live.dst.px) )
        {
            KLOG_W(TAG, "a compose frame is refused: the panel gives no back framebuffer");
            compose_stop(KODE_NO_RESOURCES, (uint16_t)KDRV_COMPOSE_NO_PASS, KDRV_COMPOSE_WHY_DST);
        }
        else if ( ((uint8_t)KDRV_COMPOSE_TO_BACK == f->to) && kdrv_display_flip_pending() )
        {
            /* The panel still scans the back framebuffer until the last
             * flip's refresh: refused, not held, since that end is no
             * event. The renderer takes the completion before it asks. */
            KLOG_W(TAG, "a compose frame is refused: the panel has not left the back framebuffer");
            compose_stop(KODE_NO_RESOURCES, (uint16_t)KDRV_COMPOSE_NO_PASS, KDRV_COMPOSE_WHY_DST);
        }
        else
        {
            kdrv_compose_pic_t         glass;
            kdrv_compose_pic_t const * g = NULL;
            kode_status_t rc;

            /* Scratch pictures are judged against the glass too. */
            if ( (s_compose_live.glass || (0U != f->scratches)) && compose_glass(&glass) )
            {
                g = &glass;
            }
            rc = kdrv_compose_frame_check(f, &s_compose_live.dst, g, &bad, &why);
            if ( KODE_OK != rc )
            {
                KLOG_W(TAG, "a compose frame is refused at pass %u, why %u", (unsigned)bad,
                       (unsigned)why);
                compose_stop(rc, bad, why);
            }
            else
            {
                live = true;
            }
        }
        if ( !live )
        {
            display_ask_answer(q->ask, q->gen, s_compose_live.rc, f->us);
            s_compose_live.frame = NULL;
        }
    }
    return live;
}

/**
 * @brief Whether the live frame's asker still waits for it.
 * @return false, the frame stopped, once the asker gave it up.
 */
static bool compose_kept(void)
{
    bool const ok = display_ask_kept(s_compose_live.ask, s_compose_live.gen);

    if ( !ok )
    {
        KLOG_W(TAG, "a compose frame is stopped at pass %u: its asker gave up", (unsigned)s_compose_live.next);
        compose_stop(KODE_IO_ERROR, s_compose_live.next, KDRV_COMPOSE_WHY_ABANDONED);
    }
    return ok;
}

/**
 * @brief Whether the live frame may go on as a step begins.
 *
 * Its asker still waits, and a frame into the back framebuffer still finds
 * it the back one.
 *
 * @return false, the frame stopped, when it may not.
 */
static bool compose_still(void)
{
    bool ok = compose_kept();

    if ( ok && ((uint8_t)KDRV_COMPOSE_TO_BACK == s_compose_live.frame->to) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the driver hands the framebuffer back as void * */
        uint8_t const * const back = (uint8_t const *)kdrv_display_back_buffer();

        if ( back != s_compose_live.dst.px )
        {
            /* A flush served between two steps put it on the glass. */
            KLOG_W(TAG, "a compose frame is stopped at pass %u: the back framebuffer moved",
                   (unsigned)s_compose_live.next);
            compose_stop(KODE_NO_RESOURCES, s_compose_live.next, KDRV_COMPOSE_WHY_DST);
            ok = false;
        }
    }
    return ok;
}

/**
 * @brief Run the live frame's passes until they end or the step's time is spent.
 * @return true when the frame ended: every pass ran, or one stopped it.
 */
static bool compose_slice(void)
{
    kdrv_compose_frame_t * const f  = s_compose_live.frame;
    uint64_t const               t0 = khal_time_us();
    kdrv_compose_pic_t           glass;
    kdrv_compose_pic_t const    *g  = NULL;
    bool ended  = !compose_still();
    bool paused = false;

    /* The glass is looked at again each step: a flip in between moves it. */
    if ( !ended && s_compose_live.glass && compose_glass(&glass) )
    {
        g = &glass;
    }

    while ( !ended && !paused )
    {
        if ( display_asleep() )
        {
            KLOG_W(TAG, "a compose frame is stopped at pass %u: the glass is asleep",
                   (unsigned)s_compose_live.next);
            compose_stop(KODE_DENIED, s_compose_live.next, KDRV_COMPOSE_WHY_ASLEEP);
            ended = true;
        }
        else if ( s_compose_live.next >= f->count )
        {
            ended = true;
        }
        else
        {
            kdrv_compose_pass_t const * const p    = &f->pass[s_compose_live.next];
            kdrv_compose_pic_t const * const  into = kdrv_compose_pass_into(f, &s_compose_live.dst, p);
            uint64_t const                    t1   = khal_time_us();
            kode_status_t                     rc;

            /* The frame was checked: every pass names a picture of it. */
            rc = kdrv_compose_pass_run(into, p, g);
            f->us += (uint32_t)(khal_time_us() - t1);
            if ( KODE_OK != rc )
            {
                kdrv_compose_why_t why = KDRV_COMPOSE_WHY_NONE;

                (void)kdrv_compose_pass_check(into, p, g, &why);
                if ( KDRV_COMPOSE_WHY_NONE == why )
                {
                    why = KDRV_COMPOSE_WHY_REFUSED;
                }
                KLOG_W(TAG, "a compose frame is stopped at pass %u, why %u",
                       (unsigned)s_compose_live.next, (unsigned)why);
                compose_stop(rc, s_compose_live.next, why);
                ended = true;
            }
            else
            {
                s_compose_live.next++;
                f->done = s_compose_live.next;
                if ( (s_compose_live.next < f->count)
                    && ((khal_time_us() - t0) >= (uint64_t)DISPLAY_COMPOSE_STEP_US) )
                {
                    paused = true;
                }
            }
        }
    }
    return ended;
}

/**
 * @brief Hand the back framebuffer to the panel, as a renderer's last flush does.
 *
 * The flush is AO_Display's own event, served as any renderer's: its
 * completion lands on kdrv_display's semaphore, which the asker waits for
 * before it draws the back framebuffer again.
 */
static void compose_flip(void)
{
    FlushEvt * const ev = Q_NEW_X(FlushEvt, 0U, DISPLAY_FLUSH_SIG);
    bool posted = false;

    if ( NULL != ev )
    {
        ev->x1     = 0;
        ev->y1     = 0;
        ev->x2     = (int32_t)KBSP_LCD_H_RES;
        ev->y2     = (int32_t)KBSP_LCD_V_RES;
        ev->pixels = s_compose_live.dst.px;
        ev->last   = true;
        posted = QACTIVE_POST_X(AO_Display, &ev->super, KQP_DISPLAY_SELF_MARGIN, AO_Display);
    }
    if ( posted )
    {
        s_flip = ev;
    }
    else
    {
        /* No flush comes, so no completion: one is given by hand, or the
         * asker would wait for it. */
        KLOG_W(TAG, "a compose frame's flip had no room");
        kdrv_display_flush_abort();
        compose_stop(KODE_NO_RESOURCES, (uint16_t)KDRV_COMPOSE_NO_PASS, KDRV_COMPOSE_WHY_FLIP);
    }
    s_compose_live.frame->owed = true;
}

/** @brief Answer the live frame, flipped first when it asks, every pass ran and its asker waits. */
static void compose_finish(void)
{
    kdrv_compose_frame_t const * const f = s_compose_live.frame;

    /* Its last step has just run: only its asker can have left since. */
    if ( (KODE_OK == s_compose_live.rc) && f->flip && compose_kept() )
    {
        compose_flip();
    }
    s_compose_live.frame = NULL;
    display_ask_answer(s_compose_live.ask, s_compose_live.gen, s_compose_live.rc, f->us);
}

/**
 * @brief Begin the first frame that waits and may run; those refused on the way are answered.
 *
 * Not while a flip waits to be served: the buffer it hands the panel is the
 * back one until then, and a frame begun would draw into it.
 */
static void compose_next(void)
{
    while ( (NULL == s_compose_live.frame) && (NULL == s_flip) && !QEQueue_isEmpty(&s_wait) )
    {
        QEvt const * const e = QEQueue_get(&s_wait, AO_Display->prio);

        if ( NULL != e )
        {
            (void)compose_begin(Q_EVT_CAST(DisplayComposeReqEvt));
            QF_gc(e);
        }
    }
}

/**
 * @brief Run the live frame, and those that wait after it, until a step's time is spent.
 *
 * A frame that goes on posts AO_Display DISPLAY_COMPOSE_MORE_SIG and the
 * step ends; with no room for it, past the margin the doors with none need,
 * the frame goes on in this step.
 */
static void compose_go(void)
{
    static QEvt const more = QEVT_INITIALIZER(DISPLAY_COMPOSE_MORE_SIG);
    bool posted = false;

    while ( (NULL != s_compose_live.frame) && !posted )
    {
        if ( compose_slice() )
        {
            compose_finish();
            compose_next();
        }
        if ( NULL != s_compose_live.frame )
        {
            posted = QACTIVE_POST_X(AO_Display, &more, KQP_DISPLAY_SELF_MARGIN, AO_Display);
            if ( !posted && !s_compose_live.said )
            {
                KLOG_W(TAG, "a compose frame goes on in this step: no room for its next");
                s_compose_live.said = true;
            }
        }
    }
}

void display_compose_request(DisplayComposeReqEvt const *q)
{
    if ( (NULL != s_compose_live.frame) || (NULL != s_flip) )
    {
        if ( !QActive_defer(AO_Display, &s_wait, &q->super) )
        {
            if ( display_ask_take(q->ask, q->gen) )
            {
                KLOG_W(TAG, "a compose frame is refused: %u wait already",
                       (unsigned)DISPLAY_COMPOSE_WAIT_MAX);
                compose_unanswered(q->frame);
                q->frame->why = (uint8_t)KDRV_COMPOSE_WHY_BUSY;
                display_ask_answer(q->ask, q->gen, KODE_NO_RESOURCES, 0U);
            }
        }
    }
    else if ( compose_begin(q) )
    {
        compose_go();
    }
    else
    {
        /* refused, and answered */
    }
}

void display_compose_more(void)
{
    /* A MORE posted for a frame that has since ended finds none: nothing to do. */
    compose_go();
}

void display_compose_flushed(FlushEvt const *f)
{
    if ( (NULL != s_flip) && (f == s_flip) )
    {
        s_flip = NULL;
        compose_next();
        compose_go();
    }
}

#if defined(CONFIG_KODEOS_AUTOTEST)
/* ---- The `compose` row ------------------------------------------------------
 * Four pictures the size of the glass, held for the row and no longer, and
 * one frame block. Three kinds of pass are judged by a pixel each; then
 * COMPOSE_ROW_FRAMES frames of a transition are timed, each one request: the
 * picture that goes shrinks on black, the one that comes fades in over it,
 * and the frame is copied as LVGL copies an image.
 *
 * A bench row, asked for by name only. It holds AO_Autotest's step for about
 * a second, on purpose: what it times is a thread that asks AO_Display for a
 * frame and waits, as a renderer does, and a step cut in pieces would time
 * something else.
 */

#define COMPOSE_ROW_FRAMES    32U   /**< Frames timed. */
#define COMPOSE_ROW_COPIES    4U    /**< Whole-frame copies by the accelerator, timed. */
#define COMPOSE_ROW_WAIT_MS   500U  /**< The bound of one frame, as a renderer's flush. */
#define COMPOSE_ROW_PICS      4U    /**< Pictures the row holds. */
#define COMPOSE_ROW_LINE      160U  /**< The record's room, bytes. */

#define COMPOSE_ROW_W         ((uint16_t)KBSP_LCD_H_RES)  /**< A picture's width: the glass's. */
#define COMPOSE_ROW_H         ((uint16_t)KBSP_LCD_V_RES)  /**< Its height. */

#define COMPOSE_ROW_RED       0xFF0000U  /**< The picture that goes, as its pixels read: 0xRRGGBB. */
#define COMPOSE_ROW_BLUE      0x0000FFU  /**< The picture that comes. */
#define COMPOSE_ROW_BLACK     0x000000U  /**< What is under both. */
#define COMPOSE_ROW_RED_FILL   0xFFFF0000U  /**< The same red, as a fill takes it: 0xAARRGGBB. */
#define COMPOSE_ROW_BLUE_FILL  0xFF0000FFU  /**< The same blue. */
#define COMPOSE_ROW_BLACK_FILL 0xFF000000U  /**< The same black. */
#define COMPOSE_ROW_HALF_OPA  128U     /**< Half way between two pictures. */
#define COMPOSE_ROW_HALF      8U       /**< Half size, in sixteenths. */
#define COMPOSE_ROW_SHRINK    8U       /**< Frames one shrink from full to half size lasts. */

#define COMPOSE_ROW_R_SHIFT   16U    /**< Red's place in a pixel. */
#define COMPOSE_ROW_G_SHIFT   8U     /**< Green's. */
#define COMPOSE_ROW_MASK      0xFFU  /**< One channel. */
#define COMPOSE_ROW_MID_LO    120U   /**< The least half of 255 may read back as. */
#define COMPOSE_ROW_MID_HI    136U   /**< The most. */

_Static_assert((COMPOSE_ROW_HALF * 2U) == KDRV_COMPOSE_SCALE_ONE, "half of the same size");

/** @brief The row's pictures, by what they hold. */
enum {
    PIC_GOES = 0,  /**< The screen that goes. */
    PIC_COMES,     /**< The screen that comes. */
    PIC_FRAME,     /**< The frame composed. */
    PIC_COPY       /**< Where the frame is copied: the framebuffer's stand-in. */
};

/** @brief What the row measured, microseconds summed over its frames. */
typedef struct {
    uint32_t wall_us;      /**< The frames, start to end. */
    uint32_t ppa_us;       /**< Inside the accelerator's passes. */
    uint32_t door_us;      /**< The requests' round trips less @c ppa_us. */
    uint32_t copy_sw_us;   /**< The software copies. */
    uint32_t copy_ppa_us;  /**< COMPOSE_ROW_COPIES copies by the accelerator. */
} compose_row_t;

/** @brief A frame of this run never ended: the accelerator may still write the row's memory. */
static bool s_crow_stuck;

/**
 * @brief Begin a frame into a picture.
 * @param f   The frame block.
 * @param dst The picture it writes.
 */
static void crow_begin(kdrv_compose_frame_t *f, kdrv_compose_pic_t const *dst)
{
    f->dst       = *dst;
    f->scratches = 0U;
    f->to        = (uint8_t)KDRV_COMPOSE_TO_PIC;
    f->flip      = false;
    f->count     = 0U;
}

/**
 * @brief Add a pass that lands whole at @p x, @p y.
 * @param f    The frame.
 * @param kind KDRV_COMPOSE_PASS_*.
 * @param x    Column it lands on.
 * @param y    Row it lands on.
 * @param src  The picture read; NULL for a fill, or for a copy of the glass.
 * @return The pass, to be given the rest of what it needs.
 */
static kdrv_compose_pass_t *crow_add(kdrv_compose_frame_t *f, uint8_t kind, uint16_t x, uint16_t y,
                                     kdrv_compose_pic_t const *src)
{
    kdrv_compose_pass_t * const p = &f->pass[f->count];

    (void)memset(p, 0, sizeof(*p));
    p->kind   = kind;
    p->x      = (int16_t)x;
    p->y      = (int16_t)y;
    p->from.w = COMPOSE_ROW_W;
    p->from.h = COMPOSE_ROW_H;
    p->sx     = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p->sy     = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    if ( NULL != src )
    {
        p->src = *src;
    }
    f->count++;
    return p;
}

/**
 * @brief A whole-picture fill, added.
 * @param f      The frame.
 * @param colour Its colour, 0xAARRGGBB.
 */
static void crow_fill(kdrv_compose_frame_t *f, uint32_t colour)
{
    kdrv_compose_pass_t * const p = crow_add(f, (uint8_t)KDRV_COMPOSE_PASS_FILL, 0U, 0U, NULL);

    p->colour = colour;
    (void)kdrv_compose_pass_whole(p);
}

/**
 * @brief A whole picture scaled into the frame's, its top left at @p x, @p y, added.
 * @param f     The frame.
 * @param x     Column it lands on.
 * @param y     Row it lands on.
 * @param src   The picture read; NULL reads the frame on the glass.
 * @param scale The scale, in sixteenths.
 */
static void crow_scale(kdrv_compose_frame_t *f, uint16_t x, uint16_t y,
                       kdrv_compose_pic_t const *src, uint16_t scale)
{
    kdrv_compose_pass_t * const p = crow_add(f, (uint8_t)KDRV_COMPOSE_PASS_COPY, x, y, src);

    p->sx = scale;
    p->sy = scale;
    if ( NULL == src )
    {
        p->flags = (uint8_t)KDRV_COMPOSE_GLASS;
    }
    (void)kdrv_compose_pass_whole(p);
}

/**
 * @brief A whole picture laid over the frame's, added.
 * @param f   The frame.
 * @param fg  The picture over it.
 * @param opa How much of @p fg shows.
 */
static void crow_blend(kdrv_compose_frame_t *f, kdrv_compose_pic_t const *fg, uint8_t opa)
{
    kdrv_compose_pass_t * const p = crow_add(f, (uint8_t)KDRV_COMPOSE_PASS_BLEND, 0U, 0U, fg);

    p->opa = opa;
    (void)kdrv_compose_pass_whole(p);
}

/**
 * @brief One frame through AO_Display, its times added to the row's.
 * @param f    The frame.
 * @param meas The row's sums; NULL for a frame that is not timed.
 * @return The frame's answer.
 */
static kode_status_t crow_run(kdrv_compose_frame_t *f, compose_row_t *meas)
{
    static display_ask_t ask;   /* the row's own asker state */
    uint64_t const      t0 = khal_time_us();
    kode_status_t const rc = display_compose_run(&ask, f, COMPOSE_ROW_WAIT_MS);

    if ( KODE_IO_ERROR == rc )
    {
        s_crow_stuck = true;
    }
    if ( NULL != meas )
    {
        uint32_t const wall = (uint32_t)(khal_time_us() - t0);

        meas->ppa_us += f->us;
        if ( wall > f->us )
        {
            meas->door_us += wall - f->us;
        }
    }
    return rc;
}

/**
 * @brief A whole-picture fill, as a frame of its own.
 * @param f      The frame block.
 * @param dst    The picture.
 * @param colour Its colour, 0xAARRGGBB.
 * @return The frame's answer.
 */
static kode_status_t crow_paint(kdrv_compose_frame_t *f, kdrv_compose_pic_t const *dst,
                                uint32_t colour)
{
    crow_begin(f, dst);
    crow_fill(f, colour);
    return crow_run(f, NULL);
}

/**
 * @brief The pixel at @p x, @p y of a picture.
 * @param pic The picture.
 * @param x   Its column.
 * @param y   Its row.
 * @return The pixel, 0xRRGGBB.
 */
static uint32_t crow_pixel(kdrv_compose_pic_t const *pic, uint32_t x, uint32_t y)
{
    size_t const at = (((size_t)y * pic->w) + x) * KDRV_COMPOSE_PX24_BYTES;

    return (uint32_t)pic->px[at] | ((uint32_t)pic->px[at + 1U] << COMPOSE_ROW_G_SHIFT)
           | ((uint32_t)pic->px[at + 2U] << COMPOSE_ROW_R_SHIFT);
}

/**
 * @brief Whether a channel reads as half of full.
 * @param v The channel.
 * @return true inside COMPOSE_ROW_MID_LO..COMPOSE_ROW_MID_HI.
 */
static bool crow_is_half(uint32_t v)
{
    return (COMPOSE_ROW_MID_LO <= v) && (COMPOSE_ROW_MID_HI >= v);
}

/**
 * @brief The three kinds of pass, each judged by the pixels it leaves.
 * @param f   The frame block.
 * @param pic The row's pictures.
 * @return true when all three wrote what they should.
 */
static bool crow_judge(kdrv_compose_frame_t *f, kdrv_compose_pic_t const *pic)
{
    kdrv_compose_pic_t const * const goes  = &pic[PIC_GOES];
    kdrv_compose_pic_t const * const comes = &pic[PIC_COMES];
    kdrv_compose_pic_t const * const frame = &pic[PIC_FRAME];
    uint32_t const half_w = (uint32_t)COMPOSE_ROW_W / 2U;
    uint32_t const half_h = (uint32_t)COMPOSE_ROW_H / 2U;
    bool ok = true;
    kode_status_t rc;

    /* A fill reaches the first pixel and the last. */
    rc = crow_paint(f, goes, COMPOSE_ROW_RED_FILL);
    if ( KODE_OK == rc )
    {
        rc = crow_paint(f, comes, COMPOSE_ROW_BLUE_FILL);
    }
    if ( (KODE_OK != rc)
        || (crow_pixel(goes, 0U, 0U) != COMPOSE_ROW_RED)
        || (crow_pixel(goes, (uint32_t)COMPOSE_ROW_W - 1U, (uint32_t)COMPOSE_ROW_H - 1U)
            != COMPOSE_ROW_RED)
        || (crow_pixel(comes, 0U, 0U) != COMPOSE_ROW_BLUE) )
    {
        KLOG_E(TAG, "test compose: FAIL - a fill did not paint its picture");
        ok = false;
    }

    /* Red halved onto black: red inside the half, black beside and below it. */
    if ( ok )
    {
        crow_begin(f, frame);
        crow_fill(f, COMPOSE_ROW_BLACK_FILL);
        crow_scale(f, 0U, 0U, goes, (uint16_t)COMPOSE_ROW_HALF);
        rc = crow_run(f, NULL);
        if ( (KODE_OK != rc)
            || (crow_pixel(frame, half_w - 1U, half_h - 1U) != COMPOSE_ROW_RED)
            || (crow_pixel(frame, half_w, 0U) != COMPOSE_ROW_BLACK)
            || (crow_pixel(frame, 0U, half_h) != COMPOSE_ROW_BLACK) )
        {
            KLOG_E(TAG, "test compose: FAIL - a scale to half did not land where it should");
            ok = false;
        }
    }

    /* Blue at half over red: half of each, and no green. */
    if ( ok )
    {
        crow_begin(f, frame);
        crow_scale(f, 0U, 0U, goes, (uint16_t)KDRV_COMPOSE_SCALE_ONE);
        crow_blend(f, comes, (uint8_t)COMPOSE_ROW_HALF_OPA);
        rc = crow_run(f, NULL);
        if ( KODE_OK != rc )
        {
            KLOG_E(TAG, "test compose: FAIL - a copy or a blend was refused, pass %u",
                   (unsigned)f->failed);
            ok = false;
        }
        else
        {
            uint32_t const px = crow_pixel(frame, half_w, half_h);
            uint32_t const r  = (px >> COMPOSE_ROW_R_SHIFT) & COMPOSE_ROW_MASK;
            uint32_t const b  = px & COMPOSE_ROW_MASK;

            if ( !crow_is_half(r) || !crow_is_half(b)
                || (0U != (px & ~(COMPOSE_ROW_RED | COMPOSE_ROW_BLUE))) )
            {
                KLOG_E(TAG, "test compose: FAIL - blue at half over red read 0x%06x",
                       (unsigned)px);
                ok = false;
            }
        }
    }
    return ok;
}

/**
 * @brief Time COMPOSE_ROW_FRAMES frames of the transition, and the copies.
 * @param f    The frame block.
 * @param pic  The row's pictures, PIC_GOES and PIC_COMES painted.
 * @param meas Receives the sums.
 * @return true when every frame answered.
 */
static bool crow_time(kdrv_compose_frame_t *f, kdrv_compose_pic_t const *pic, compose_row_t *meas)
{
    kdrv_compose_pic_t const * const frame = &pic[PIC_FRAME];
    kdrv_compose_pic_t const * const copy  = &pic[PIC_COPY];
    size_t const   bytes = (size_t)COMPOSE_ROW_W * COMPOSE_ROW_H * KDRV_COMPOSE_PX24_BYTES;
    uint64_t const start = khal_time_us();
    bool ok = true;

    for ( uint32_t i = 0U; (COMPOSE_ROW_FRAMES > i) && ok; i++ )
    {
        /* From full size down to half, over and over; the other fades in once. */
        uint16_t const scale = (uint16_t)(KDRV_COMPOSE_SCALE_ONE - (i % COMPOSE_ROW_SHRINK));
        uint16_t const w     = (uint16_t)(((uint32_t)COMPOSE_ROW_W * scale) / KDRV_COMPOSE_SCALE_ONE);
        uint16_t const h     = (uint16_t)(((uint32_t)COMPOSE_ROW_H * scale) / KDRV_COMPOSE_SCALE_ONE);
        uint8_t const  opa   = (uint8_t)(((i + 1U) * KDRV_COMPOSE_OPA_MAX) / COMPOSE_ROW_FRAMES);

        crow_begin(f, frame);
        crow_fill(f, COMPOSE_ROW_BLACK_FILL);
        crow_scale(f, (uint16_t)((COMPOSE_ROW_W - w) / 2U), (uint16_t)((COMPOSE_ROW_H - h) / 2U),
                   &pic[PIC_GOES], scale);
        crow_blend(f, &pic[PIC_COMES], opa);
        if ( KODE_OK == crow_run(f, meas) )
        {
            uint64_t const t0 = khal_time_us();

            (void)memcpy(copy->px, frame->px, bytes);
            meas->copy_sw_us += (uint32_t)(khal_time_us() - t0);
        }
        else
        {
            ok = false;
        }
    }
    meas->wall_us = (uint32_t)(khal_time_us() - start);

    for ( uint32_t i = 0U; (COMPOSE_ROW_COPIES > i) && ok; i++ )
    {
        uint64_t const t0 = khal_time_us();
        kode_status_t  rc;

        crow_begin(f, copy);
        crow_scale(f, 0U, 0U, frame, (uint16_t)KDRV_COMPOSE_SCALE_ONE);
        rc = crow_run(f, NULL);
        meas->copy_ppa_us += (uint32_t)(khal_time_us() - t0);
        ok = (KODE_OK == rc);
    }
    if ( !ok )
    {
        KLOG_E(TAG, "test compose: FAIL - a frame was refused while timing, pass %u",
               (unsigned)f->failed);
    }
    return ok;
}

bool display_compose_row(void)
{
    kdrv_compose_pic_t    pic[COMPOSE_ROW_PICS];
    compose_row_t         meas;
    kdrv_compose_frame_t *f;
    const char           *glass = "none";
    bool                  ok    = true;

    s_crow_stuck = false;
    (void)memset(&meas, 0, sizeof(meas));
    (void)memset(pic, 0, sizeof(pic));
    /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() answers void *: PSRAM is taken by name (rule 8) */
    f = (kdrv_compose_frame_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, sizeof(kdrv_compose_frame_t));
    for ( size_t i = 0U; COMPOSE_ROW_PICS > i; i++ )
    {
        pic[i].fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB888;
        /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() answers void *: PSRAM is taken by name (rule 8) */
        pic[i].px    = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, KDRV_DISPLAY_FB_BYTES);
        pic[i].bytes = (uint32_t)KDRV_DISPLAY_FB_BYTES;
        pic[i].w     = COMPOSE_ROW_W;
        pic[i].h     = COMPOSE_ROW_H;
        if ( NULL == pic[i].px )
        {
            ok = false;
        }
    }
    if ( (!ok) || (NULL == f) )
    {
        KLOG_E(TAG, "test compose: FAIL - no PSRAM for %u pictures of %u KB and a frame",
               (unsigned)COMPOSE_ROW_PICS, (unsigned)(KDRV_DISPLAY_FB_BYTES / 1024U));
        ok = false;
    }
    else
    {
        /* The frame on the glass, read whole. A panel with one framebuffer
         * or a link that is down has none: said, not judged. */
        kode_status_t g;

        crow_begin(f, &pic[PIC_COPY]);
        crow_scale(f, 0U, 0U, NULL, (uint16_t)KDRV_COMPOSE_SCALE_ONE);
        g = crow_run(f, NULL);
        if ( KODE_OK == g )
        {
            glass = "ok";
        }
        else if ( KODE_NO_RESOURCES != g )
        {
            KLOG_E(TAG, "test compose: FAIL - the frame on the glass was not read");
            ok = false;
        }
        else
        {
            /* no frame to read */
        }
    }

    if ( ok )
    {
        ok = crow_judge(f, pic);
    }
    if ( ok )
    {
        ok = crow_time(f, pic, &meas);
    }
    if ( ok )
    {
        char line[COMPOSE_ROW_LINE];

        (void)snprintf(line, sizeof(line),
                       ">|compose frames=%" PRIu32 " frame_us=%" PRIu32 " ppa_us=%" PRIu32
                       " door_us=%" PRIu32 " copy_sw_us=%" PRIu32 " copy_ppa_us=%" PRIu32
                       " glass=%s",
                       (uint32_t)COMPOSE_ROW_FRAMES, meas.wall_us / COMPOSE_ROW_FRAMES,
                       meas.ppa_us / COMPOSE_ROW_FRAMES, meas.door_us / COMPOSE_ROW_FRAMES,
                       meas.copy_sw_us / COMPOSE_ROW_FRAMES,
                       meas.copy_ppa_us / COMPOSE_ROW_COPIES, glass);
        kode_log_reply(line);
    }
    if ( s_crow_stuck )
    {
        /* Lost for good, and on purpose: memory a pass may still write is
         * not handed to anybody else. */
        KLOG_E(TAG, "test compose: the row's pictures are kept, %u KB of PSRAM",
               (unsigned)((COMPOSE_ROW_PICS * KDRV_DISPLAY_FB_BYTES) / 1024U));
    }
    else
    {
        for ( size_t i = 0U; COMPOSE_ROW_PICS > i; i++ )
        {
            khal_free(pic[i].px);   /* takes NULL */
        }
        khal_free(f);
    }
    return ok;
}
#endif /* CONFIG_KODEOS_AUTOTEST */
