/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_glass_rule.c
 * @brief The glass's decisions: when it draws, a frame's parts and build, and
 *        what an answer leaves. No call into AO_Display, the panel or the framework.
 */
#include "kode_glass.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kbsp_board.h"

bool kode_glass_can_draw(const kode_glass_t *g)
{
    return g->open && (!g->parked) && g->direct && (!g->lost);
}

bool kode_glass_waits(kode_glass_t *g, uint32_t now_us)
{
    if ( g->held && (!kode_time_before(now_us, g->until)) )
    {
        g->held    = false;
        g->refused = false;
    }
    return g->held;
}

void kode_glass_refused(kode_glass_t *g, uint32_t now_us)
{
    g->held    = true;
    g->refused = true;
    g->until   = now_us + KODE_GLASS_RETRY_US;
    g->whole   = true;
}

void kode_glass_changed(kode_glass_t *g)
{
    if ( g->refused )
    {
        g->held    = false;
        g->refused = false;
    }
}

bool kode_glass_lifts(kode_glass_change_t what, uint32_t slot, uint32_t shown)
{
    bool lifts = false;

    if ( KODE_GLASS_CHANGE_GLASS == what )
    {
        lifts = true;
    }
    else
    {
        lifts = (slot == shown);
    }
    return lifts;
}

bool kode_glass_notice(const kode_glass_t *g, bool owed)
{
    return owed && g->open;
}

bool kode_glass_offer(kode_glass_t *g, bool up, bool back, bool front)
{
    bool say = false;

    if ( up && (!g->open) )
    {
        /* The panel up again shows nothing of the last frame. */
        g->whole = true;
    }
    g->open   = up;
    g->direct = back && front;
    if ( ((!up) || (!g->direct)) && (!g->said_no_direct) )
    {
        g->said_no_direct = true;
        say               = true;
    }
    return say;
}

void kode_glass_park(kode_glass_t *g)
{
    g->parked = true;
}

void kode_glass_repaint(kode_glass_t *g)
{
    g->parked  = false;
    g->held    = false;
    g->refused = false;
    g->whole  = true;
}

bool kode_glass_owed(const kode_glass_t *g, const kode_stage_t *app, const kode_stage_t *widgets,
                     const kode_stage_t *system)
{
    bool owed = false;

    if ( NULL != app )
    {
        /* kode_stage_owed() owes nothing for a NULL stage. */
        const bool app_owed     = kode_stage_owed(app);
        const bool widgets_owed = kode_stage_owed(widgets);
        const bool system_owed  = kode_stage_owed(system);

        owed = g->whole || (app != g->framed) || (widgets != g->framed_widgets) || (system != g->framed_system)
               || app_owed || widgets_owed || system_owed;
    }
    return owed;
}

void kode_glass_forget(kode_glass_t *g, const kode_stage_t *s)
{
    if ( NULL != s )
    {
        if ( s == g->framed )
        {
            g->framed = NULL;
            g->whole  = true;
        }
        if ( s == g->framed_widgets )
        {
            g->framed_widgets = NULL;
            g->whole          = true;
        }
        if ( s == g->framed_system )
        {
            g->framed_system = NULL;
            g->whole         = true;
        }
    }
}

/* cppcheck-suppress misra-c2012-8.7 ; the host cases read a frame's parts */
uint32_t kode_glass_parts(kode_stage_t *app, kode_stage_t *widgets, kode_stage_t *system,
                          kode_stage_part_t parts[KODE_STAGE_FRAME_PARTS])
{
    uint32_t n = 0U;

    if ( NULL != app )
    {
        parts[n].stage  = app;
        parts[n].budget = (uint16_t)KODE_STAGE_APP_PASSES;
        n++;
        if ( NULL != widgets )
        {
            parts[n].stage  = widgets;
            parts[n].budget = (uint16_t)KODE_GLASS_WIDGET_PASSES;
            n++;
        }
        if ( NULL != system )
        {
            parts[n].stage  = system;
            parts[n].budget = (uint16_t)KODE_GLASS_SYSTEM_PASSES;
            n++;
        }
    }
    return n;
}

kode_status_t kode_glass_build(kode_glass_t *g, kode_stage_t *app, kode_stage_t *widgets, kode_stage_t *system,
                               kode_stage_why_t *why)
{
    kode_status_t rc = KODE_NO_RESOURCES;

    *why = KODE_STAGE_WHY_MEMORY;
    if ( NULL != g->fr )
    {
        kode_stage_part_t parts[KODE_STAGE_FRAME_PARTS];
        kode_stage_dst_t  dst;
        uint32_t          n = kode_glass_parts(app, widgets, system, parts);

        (void)memset(&dst, 0, sizeof(dst));
        dst.pic.w = (uint16_t)KBSP_LCD_H_RES;
        dst.pic.h = (uint16_t)KBSP_LCD_V_RES;
        dst.to    = (uint8_t)KDRV_COMPOSE_TO_BACK;
        dst.flip  = true;
        if ( g->whole || (app != g->framed) || (widgets != g->framed_widgets) || (system != g->framed_system) )
        {
            /* Every part is drawn whole when one of them asks. */
            kode_stage_redraw_all(app);
        }
        rc      = kode_stage_frame(parts, n, &dst, g->fr, why);
        g->shed = false;
        if ( (KODE_STAGE_WHY_PASSES == *why) && (NULL != widgets) && (NULL != system) )
        {
            /* The widgets passed their budget: the system's part goes without them. */
            n       = kode_glass_parts(app, NULL, system, parts);
            rc      = kode_stage_frame(parts, n, &dst, g->fr, why);
            g->shed = (KODE_OK == rc) && ((KODE_STAGE_WHY_NONE == *why) || (KODE_STAGE_WHY_SAME == *why));
        }
        if ( (KODE_OK == rc) && (KODE_STAGE_WHY_NONE == *why) )
        {
            g->framed         = app;
            g->framed_widgets = widgets;
            g->framed_system  = system;
            g->whole          = false;
        }
    }
    return rc;
}

void kode_glass_after(kode_glass_t *g, const kode_stage_t *app, kode_status_t rc, bool owed, uint32_t now_us)
{
    if ( KODE_IO_ERROR == rc )
    {
        /* AO_Display may still read the block and write the pictures its
         * passes write: abandoned, never freed, and no frame is drawn this boot. */
        kode_stage_abandon(kode_stage_engine(app));
        g->lost   = true;
        g->fr     = NULL;
        g->posted = false;
    }
    else
    {
        g->refused = false;
        if ( owed )
        {
            /* The flip's completion is kdrv_display's to give. */
            g->posted = true;
        }
        if ( KODE_OK == rc )
        {
            g->held = false;
        }
        else
        {
            g->held  = true;
            g->until = now_us + KODE_GLASS_RETRY_US;
            g->whole = true;
        }
    }
}

void kode_glass_tally(const kdrv_compose_frame_t *f, kode_glass_tally_t *t)
{
    (void)memset(t, 0, sizeof(*t));
    for ( uint32_t i = 0U; (i < (uint32_t)f->count) && (i < KDRV_COMPOSE_FRAME_MAX); i++ )
    {
        const kdrv_compose_pass_t *const p    = &f->pass[i];
        uint32_t const                   kind = (uint32_t)p->kind;
        kdrv_compose_cut_t               cut;

        (void)memset(&cut, 0, sizeof(cut));
        if ( KDRV_COMPOSE_PASS_KINDS > kind )
        {
            bool const shows = (KDRV_COMPOSE_PASS_BLEND != kind) || (0U != p->opa);

            t->passes[kind]++;
            if ( shows )
            {
                if ( kdrv_compose_cut(p, &cut) )
                {
                    t->px[kind] += (uint32_t)cut.w * (uint32_t)cut.h;
                }
            }
        }
        if ( (uint8_t)KDRV_COMPOSE_INTO_DST != p->into )
        {
            t->scratch++;
        }
    }
}

bool kode_glass_cost_add(kode_glass_cost_t *c, const kode_glass_sample_t *s, uint32_t now)
{
    uint32_t const both = s->build + s->run;

    if ( 0U == c->frames )
    {
        c->since = now;
    }
    c->frames++;
    c->build += s->build;
    c->run += s->run;
    c->asks += s->asks;
    c->flip += s->flip;
    c->app += s->app;
    c->waits += s->waits;
    c->queue += s->queue;
    c->pace = s->pace;
    c->motion += s->motion;
    if ( c->most < both )
    {
        c->most = both;
    }
    if ( c->late < s->late )
    {
        c->late = s->late;
    }
    for ( uint32_t k = 0U; k < KDRV_COMPOSE_PASS_KINDS; k++ )
    {
        c->tally.passes[k] += s->tally.passes[k];
        c->tally.px[k] += s->tally.px[k];
    }
    c->tally.scratch += s->tally.scratch;
    return (now - c->since) >= (KODE_GLASS_COST_LOG_MS * KODE_GLASS_US_PER_MS);
}
