/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_glass.c
 * @brief The glass's calls: the panel's announcement and its framebuffers,
 *        the wait for a flip, AO_Display's frame and the frames' cost.
 */
#include "kode_glass.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

#include "kdrv_display.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kode_log.h"

#define TAG "kode.glass"

/** @brief The cost window, in the clock's microseconds. */
#define GLASS_COST_US (KODE_GLASS_COST_LOG_MS * KODE_GLASS_US_PER_MS)

/**
 * @brief Now, khal_time_us() cut to 32 bits.
 * @return Microseconds.
 */
static uint32_t glass_now(void)
{
    return (uint32_t)khal_time_us();
}

/**
 * @brief Add a frame shown to the cost window, and say the window at DEBUG
 *        once it is KODE_GLASS_COST_LOG_MS long.
 * @param c      The window.
 * @param passes The frame's passes.
 * @param build  Its build, us.
 * @param run    AO_Display's time in its passes, us.
 * @param late   From its due time to its build's start, us.
 * @param asks   The screen's steps outside the frames since the last, us.
 * @param now    Now, us.
 */
static void glass_cost(kode_glass_cost_t *c, uint32_t passes, uint32_t build, uint32_t run, uint32_t late,
                       uint32_t asks, uint32_t now)
{
    const uint32_t both = build + run;

    if ( 0U == c->frames )
    {
        c->since = now;
    }
    c->frames++;
    c->passes += passes;
    c->build += build;
    c->run += run;
    c->asks += asks;
    if ( c->most < both )
    {
        c->most = both;
    }
    if ( c->late < late )
    {
        c->late = late;
    }
    if ( (now - c->since) >= GLASS_COST_US )
    {
        KLOG_D(TAG, "frame: %" PRIu32 " frames, %" PRIu32 " passes avg, build %" PRIu32 " us avg, run %" PRIu32
               " us avg, max %" PRIu32 " us, late %" PRIu32 " us most, asks %" PRIu32 " us avg", c->frames,
               c->passes / c->frames, c->build / c->frames, c->run / c->frames, c->most, c->late,
               c->asks / c->frames);
        c->frames = 0U;
        c->passes = 0U;
        c->build  = 0U;
        c->run    = 0U;
        c->most   = 0U;
        c->late   = 0U;
        c->asks   = 0U;
    }
}

/**
 * @brief Wait for the last flip and build the frame.
 * @param g       The glass, with its frame block.
 * @param due_us  When the frame was due.
 * @param app     The app's stage.
 * @param widgets The widgets' stage, or NULL.
 * @param system  The system's stage, or NULL.
 * @param why     Receives the stage's reason.
 * @return As kode_glass_frame_build().
 */
static kode_status_t glass_build(kode_glass_t *g, uint32_t due_us, kode_stage_t *app, kode_stage_t *widgets,
                                 kode_stage_t *system, kode_stage_why_t *why)
{
    kode_status_t rc    = KODE_OK;
    uint32_t      start = 0U;
    bool          shed  = false;

    if ( g->posted )
    {
        /* Until the flip posted last is done, the panel may still show
         * the buffer this frame is about to write. */
        g->posted = false;
        if ( !kdrv_display_flush_wait(KODE_GLASS_SETTLE_MS) )
        {
            KLOG_E(TAG, "the panel never reported a flip done in %u ms", (unsigned)KODE_GLASS_SETTLE_MS);
        }
    }
    start     = glass_now();
    g->late_us = 0U;
    if ( kode_time_before(due_us, start) )
    {
        g->late_us = start - due_us;
    }
    shed = g->shed;
    rc   = kode_glass_build(g, app, widgets, system, why);
    if ( g->shed && (!shed) )
    {
        const uint32_t budget = KODE_GLASS_WIDGET_PASSES;

        KLOG_D(TAG, "the widgets pass their %" PRIu32 " passes; the frames go without them until they fit",
               budget);
    }
    if ( (KODE_OK == rc) && (KODE_STAGE_WHY_NONE == *why) )
    {
        g->build_us = glass_now() - start;
        g->built    = true;
    }
    else if ( (KODE_STAGE_WHY_NONE != *why) && (KODE_STAGE_WHY_SAME != *why) )
    {
        /* Refused by its build: tried again after a back-off, or at the screen's next change. */
        kode_glass_refused(g, glass_now());
    }
    else
    {
        /* nothing changed: the glass shows it already */
    }
    return rc;
}

bool kode_glass_flip_on_way(const kode_glass_t *g)
{
    const bool pending = kdrv_display_flip_pending();

    return g->posted && pending;
}

void kode_glass_start(QActive const *ao)
{
    QActive_subscribe(ao, DISPLAY_STATE_SIG);
    QActive_subscribe(ao, DISPLAY_REPAINT_SIG);
    QActive_subscribe(ao, DISPLAY_PARK_SIG);
    QActive_subscribe(ao, POWER_CRITICAL_SIG);
    touch_subscribe(ao);
    /* The panel was announced inside kode_init(), before the screen's AO
     * existed, and the bus keeps no copy: ask for it again. */
    display_state_request();
}

bool kode_glass_open(kode_glass_t *g, DisplayStateEvt const *d)
{
    const bool back  = (NULL != kdrv_display_back_buffer());
    const bool front = (NULL != kdrv_display_front_buffer());

    if ( kode_glass_offer(g, d->up, back, front) )
    {
        if ( !d->up )
        {
            KLOG_E(TAG, "no panel; the screen draws nothing");
        }
        else
        {
            KLOG_W(TAG, "the panel offers no back and front framebuffer; the screen draws nothing");
        }
    }
    return g->open && g->direct;
}

bool kode_glass_refresh(uint32_t *at_us)
{
    return kdrv_display_refresh_us(at_us);
}

kode_status_t kode_glass_frame_build(kode_glass_t *g, uint32_t due_us, kode_stage_t *app, kode_stage_t *widgets,
                                     kode_stage_t *system, kode_stage_why_t *why)
{
    kode_status_t  rc    = KODE_DENIED;
    const uint32_t now   = glass_now();
    const bool     waits = kode_glass_waits(g, now);

    *why     = KODE_STAGE_WHY_NONE;
    g->built = false;
    if ( kode_glass_can_draw(g) && (!waits) )
    {
        if ( NULL == g->fr )
        {
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a frame */
            g->fr = (kdrv_compose_frame_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, sizeof(kdrv_compose_frame_t));
            if ( NULL == g->fr )
            {
                if ( !g->said_no_memory )
                {
                    g->said_no_memory = true;
                    KLOG_W(TAG, "no memory for the frame block (%u bytes); tried again each second",
                           (unsigned)sizeof(kdrv_compose_frame_t));
                }
                kode_glass_refused(g, now);
            }
        }
        if ( NULL == g->fr )
        {
            *why = KODE_STAGE_WHY_MEMORY;
            rc   = KODE_NO_RESOURCES;
        }
        else
        {
            rc = glass_build(g, due_us, app, widgets, system, why);
        }
    }
    return rc;
}

kode_status_t kode_glass_frame_run(kode_glass_t *g, const kode_stage_t *app)
{
    /* The glass's place in AO_Display's answers: static, as display_ask_t asks. */
    static display_ask_t ask;
    kode_status_t        rc = KODE_DENIED;

    if ( g->built )
    {
        bool owed = false;

        g->built = false;
        rc       = display_compose_run(&ask, g->fr, KODE_GLASS_TAKE_MS);
        if ( KODE_IO_ERROR == rc )
        {
            /* The block is AO_Display's for good: nothing of it is read again. */
            KLOG_E(TAG, "a frame never ended; the screen draws no frame this boot");
        }
        else
        {
            owed      = g->fr->owed;
            g->run_us = g->fr->us;
            if ( KODE_OK == rc )
            {
                glass_cost(&g->cost, (uint32_t)g->fr->count, g->build_us, g->run_us, g->late_us, g->asks_us,
                           glass_now());
            }
            g->asks_us = 0U;
        }
        kode_glass_after(g, app, rc, owed, glass_now());
    }
    return rc;
}
