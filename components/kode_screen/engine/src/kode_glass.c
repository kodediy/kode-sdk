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
#include <string.h>

#include "kdrv_display.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kode_log.h"

#define TAG "kode.glass"

#ifdef CONFIG_KODE_SCREEN_COST_LOG
#define GLASS_SAY KLOG_N /**< The cost line's level: NOTICE, asked for in the app's sdkconfig. */
#else
#define GLASS_SAY KLOG_D /**< The cost line's level: DEBUG. */
#endif

#define GLASS_PX_PER_KPX 1000U /**< Pixels in a kilopixel, as the cost line counts them. */

/**
 * @brief Now, khal_time_us() cut to 32 bits.
 * @return Microseconds.
 */
static uint32_t glass_now(void)
{
    return (uint32_t)khal_time_us();
}

/**
 * @brief Say the cost window: per frame on average but for the longest ones;
 *        the app's step per frame asked for.
 * @param c The window, with a frame at least.
 */
static void glass_cost_say(const kode_glass_cost_t *c)
{
    const kode_glass_tally_t *const t     = &c->tally;
    uint32_t const                  n     = c->frames;
    uint32_t                        waits = c->waits;

    if ( 0U == waits )
    {
        waits = 1U;
    }
    GLASS_SAY(TAG, "frame: %" PRIu32 " frames, pace %" PRIu32 ", app %" PRIu32 " us (%" PRIu32 " asks), queue %"
              PRIu32 " us, flip %" PRIu32 " us, build %" PRIu32 " us, run %" PRIu32 " us, max %" PRIu32
              " us, late %" PRIu32 " us most, asks %" PRIu32 " us, motion %" PRIu32 " us", n, c->pace,
              c->app / waits, c->waits, c->queue / waits, c->flip / n, c->build / n, c->run / n, c->most, c->late,
              c->asks / n, c->motion / n);
    GLASS_SAY(TAG, "passes: fill %" PRIu32 " %" PRIu32 " kpx, copy %" PRIu32 " %" PRIu32 " kpx, blend %" PRIu32
              " %" PRIu32 " kpx, %" PRIu32 " into scratch", t->passes[KDRV_COMPOSE_PASS_FILL] / n,
              (t->px[KDRV_COMPOSE_PASS_FILL] / n) / GLASS_PX_PER_KPX, t->passes[KDRV_COMPOSE_PASS_COPY] / n,
              (t->px[KDRV_COMPOSE_PASS_COPY] / n) / GLASS_PX_PER_KPX, t->passes[KDRV_COMPOSE_PASS_BLEND] / n,
              (t->px[KDRV_COMPOSE_PASS_BLEND] / n) / GLASS_PX_PER_KPX, t->scratch / n);
}

/**
 * @brief Add a frame run to the cost window, and say the window once it is
 *        KODE_GLASS_COST_LOG_MS long.
 * @param g   The glass, its last frame run.
 * @param now Now, us.
 */
static void glass_cost(kode_glass_t *g, uint32_t now)
{
    kode_glass_sample_t s;

    (void)memset(&s, 0, sizeof(s));
    kode_glass_tally(g->fr, &s.tally);
    s.build = g->build_us;
    s.run   = g->run_us;
    s.late  = g->late_us;
    s.asks  = g->asks_us;
    s.flip  = g->flip_us;
    s.app   = g->app_us;
    s.waits = g->app_waits;
    s.queue = g->queue_us;
    s.pace   = g->pace;
    s.motion = g->motion_us;
    if ( kode_glass_cost_add(&g->cost, &s, now) )
    {
        glass_cost_say(&g->cost);
        (void)memset(&g->cost, 0, sizeof(g->cost));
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

    start      = glass_now();
    g->flip_us = 0U;
    if ( g->posted )
    {
        /* Until the flip posted last is done, the panel may still show
         * the buffer this frame is about to write. */
        g->posted = false;
        if ( !kdrv_display_flush_wait(KODE_GLASS_SETTLE_MS) )
        {
            KLOG_E(TAG, "the panel never reported a flip done in %u ms", (unsigned)KODE_GLASS_SETTLE_MS);
        }
        g->flip_us = glass_now() - start;
        start      = glass_now();
    }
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
                glass_cost(g, glass_now());
            }
            g->asks_us   = 0U;
            g->app_us    = 0U;
            g->app_waits = 0U;
            g->queue_us  = 0U;
            g->motion_us = 0U;
        }
        kode_glass_after(g, app, rc, owed, glass_now());
    }
    return rc;
}
