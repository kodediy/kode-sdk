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

/** @brief Microseconds in a millisecond. */
#define GLASS_US_PER_MS 1000U

/** @brief The back-off, in the clock's microseconds. */
#define GLASS_RETRY_US (KODE_GLASS_RETRY_MS * GLASS_US_PER_MS)

bool kode_glass_can_draw(const kode_glass_t *g)
{
    return g->open && (!g->parked) && g->direct && (!g->lost);
}

bool kode_glass_waits(kode_glass_t *g, uint32_t now_us)
{
    if ( g->held )
    {
        const uint32_t past = now_us - g->until;

        /* The difference read as signed: a time past the clock's wrap is still ahead. */
        if ( 0 <= (int32_t)past )
        {
            g->held = false;
        }
    }
    return g->held;
}

bool kode_glass_offer(kode_glass_t *g, bool up, bool back, bool front)
{
    bool say = false;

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
    g->parked = false;
    g->whole  = true;
}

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
            parts[n].budget = (uint16_t)KODE_GLASS_OVER_PASSES;
            n++;
        }
        if ( NULL != system )
        {
            parts[n].stage  = system;
            parts[n].budget = (uint16_t)KODE_GLASS_OVER_PASSES;
            n++;
        }
    }
    return n;
}

kode_status_t kode_glass_build(kode_glass_t *g, const kode_stage_part_t parts[], uint32_t n,
                               kode_stage_why_t *why)
{
    kode_status_t rc = KODE_NO_RESOURCES;

    *why = KODE_STAGE_WHY_MEMORY;
    if ( NULL != g->fr )
    {
        kode_stage_dst_t dst;

        (void)memset(&dst, 0, sizeof(dst));
        dst.pic.w = (uint16_t)KBSP_LCD_H_RES;
        dst.pic.h = (uint16_t)KBSP_LCD_V_RES;
        dst.to    = (uint8_t)KDRV_COMPOSE_TO_BACK;
        dst.flip  = true;
        if ( (0U < n) && (g->whole || (parts[0].stage != g->framed)) )
        {
            /* Every part is drawn whole when one of them asks. */
            kode_stage_redraw_all(parts[0].stage);
        }
        rc = kode_stage_frame(parts, n, &dst, g->fr, why);
        if ( (KODE_OK == rc) && (KODE_STAGE_WHY_NONE == *why) )
        {
            g->framed = parts[0].stage;
            g->whole  = false;
        }
    }
    return rc;
}

void kode_glass_after(kode_glass_t *g, kode_status_t rc, bool owed, uint32_t now_us)
{
    if ( KODE_IO_ERROR == rc )
    {
        /* AO_Display may still read the block and the pictures it names:
         * abandoned, never freed, and no frame is drawn this boot. */
        g->lost   = true;
        g->fr     = NULL;
        g->posted = false;
    }
    else
    {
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
            g->until = now_us + GLASS_RETRY_US;
            g->whole = true;
        }
    }
}
