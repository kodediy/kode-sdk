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

/** @brief Microseconds in a millisecond. */
#define GLASS_US_PER_MS 1000U

/** @brief The cost window, in the clock's microseconds. */
#define GLASS_COST_US (KODE_GLASS_COST_LOG_MS * GLASS_US_PER_MS)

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
 * @param now    Now, us.
 */
static void glass_cost(kode_glass_cost_t *c, uint32_t passes, uint32_t build, uint32_t run, uint32_t now)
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
    if ( c->most < both )
    {
        c->most = both;
    }
    if ( (now - c->since) >= GLASS_COST_US )
    {
        KLOG_D(TAG, "frame: %" PRIu32 " frames, %" PRIu32 " passes avg, build %" PRIu32 " us avg, run %" PRIu32
               " us avg, max %" PRIu32 " us", c->frames, c->passes / c->frames, c->build / c->frames,
               c->run / c->frames, c->most);
        c->frames = 0U;
        c->passes = 0U;
        c->build  = 0U;
        c->run    = 0U;
        c->most   = 0U;
    }
}

/**
 * @brief Wait for the last flip, build the frame and have AO_Display run it.
 * @param g     The glass, with its frame block.
 * @param parts The parts.
 * @param n     How many.
 * @param why   Receives the stage's reason.
 * @param start When the step began, us.
 * @return As kode_glass_frame().
 */
static kode_status_t glass_run(kode_glass_t *g, const kode_stage_part_t parts[], uint32_t n,
                               kode_stage_why_t *why, uint32_t start)
{
    kode_status_t rc = KODE_OK;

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
    rc = kode_glass_build(g, parts, n, why);
    if ( (KODE_OK == rc) && (KODE_STAGE_WHY_NONE == *why) )
    {
        bool owed = false;

        g->build_us = glass_now() - start;
        rc          = display_compose_run(&g->ask, g->fr, KODE_GLASS_TAKE_MS);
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
                glass_cost(&g->cost, (uint32_t)g->fr->count, g->build_us, g->run_us, glass_now());
            }
        }
        kode_glass_after(g, rc, owed, glass_now());
    }
    return rc;
}

void kode_glass_start(const kode_glass_t *g, QActive const *ao)
{
    (void)g;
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

kode_status_t kode_glass_frame(kode_glass_t *g, const kode_stage_part_t parts[], uint32_t n,
                               kode_stage_why_t *why)
{
    kode_status_t  rc    = KODE_DENIED;
    const uint32_t start = glass_now();
    const bool     waits = kode_glass_waits(g, start);

    *why = KODE_STAGE_WHY_NONE;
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
                kode_glass_after(g, KODE_NO_RESOURCES, false, start);
            }
        }
        if ( NULL == g->fr )
        {
            *why = KODE_STAGE_WHY_MEMORY;
            rc   = KODE_NO_RESOURCES;
        }
        else
        {
            rc = glass_run(g, parts, n, why, start);
        }
    }
    return rc;
}
