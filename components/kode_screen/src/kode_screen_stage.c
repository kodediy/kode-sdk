/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_screen_stage.c
 * @brief The glass's part in a screen's stage: requests, frames, pace, refusals.
 */
#include "kode_screen_stage.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

#include "kbsp_board.h"
#include "kdrv_compose.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kode_log.h"
#include "kode_screen_priv.h"
#include "kstage_tex.h"

#define TAG "kode.screen"

/** @brief The back-off, in the clock's microseconds. */
#define RETRY_US ((uint32_t)KODE_SCREEN_STAGE_RETRY_MS * 1000U)

/**
 * @brief Hold the stage's frames for KODE_SCREEN_STAGE_RETRY_MS.
 * @param g The part.
 */
static void back_off(kode_glass_stage_t *g)
{
    g->held  = true;
    g->until = (uint32_t)khal_time_us() + RETRY_US;
}

/**
 * @brief Whether a back-off holds; one that ended is let go.
 * @param g The part.
 * @return true while it holds.
 */
static bool backing_off(kode_glass_stage_t *g)
{
    if ( g->held && !kode_stage_held(g->until, (uint32_t)khal_time_us()) )
    {
        g->held = false;
    }
    return g->held;
}

void kode_glass_stage_init(kode_glass_stage_t *g)
{
    kode_look_pace_init(&g->pace);
}

void kode_glass_stage_refuse(kode_glass_stage_t *g, uint32_t why)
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

void kode_glass_stage_refuse_text(kode_glass_stage_t *g, uint32_t w, uint32_t h, bool no_memory)
{
    const uint32_t bytes = (w * h) & KODE_STAGE_TEXT_BYTES_MASK;

    (void)kode_stage_refusal_note(&g->refusal, KODE_STAGE_REFUSED_TEXT);
    g->refusal.bytes = bytes;
    if ( no_memory )
    {
        g->refusal.bytes |= KODE_STAGE_TEXT_NO_MEMORY;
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
 * @brief A kept screen's holder, made at its first stage request.
 * @param g    The part.
 * @param held Where the screen keeps it; NULL for no screen.
 * @param slot The screen's slot.
 * @return The holder; NULL for no screen or no PSRAM.
 */
static kode_stage_screen_t *hold(kode_glass_stage_t *g, kode_stage_screen_t **held, uint32_t slot)
{
    kode_stage_screen_t *h = NULL;

    if ( NULL != held )
    {
        if ( NULL == g->stages )
        {
            g->stages = kode_stages_create();
        }
        if ( (NULL == *held) && (NULL != g->stages) )
        {
            *held = kode_stage_screen_make(g->stages, slot, (uint32_t)KBSP_LCD_H_RES, (uint32_t)KBSP_LCD_V_RES);
        }
        h = *held;
    }
    if ( NULL == h )
    {
        KLOG_D(TAG, "a stage request finds no screen, or no memory for its stage");
    }
    return h;
}

/**
 * @brief A KODE_SCREEN_OP_STAGE_ADD: its texture into the engine's table, then the node.
 * @param h    The holder; may be NULL.
 * @param slot The kept screen's slot.
 * @param r    The request.
 * @return KODE_OK when the node was added.
 */
static kode_status_t node_add(kode_stage_screen_t *h, uint32_t slot, KodeScreenReqEvt const *r)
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
        /* In the same step as the add: no refresh shows it before its frame. */
        st = kode_stage_screen_set(h, node, KODE_NODE_PROP_VISIBLE, 0, 0);
    }
    return st;
}

void kode_glass_stage_request(kode_glass_stage_t *g, kode_stage_screen_t **held, uint32_t slot,
                              KodeScreenReqEvt const *r)
{
    kode_stage_screen_t *h   = NULL;
    uint32_t             tex = KSTAGE_TEX_NONE;

    if ( KODE_SCREEN_OP_STAGE_SET == r->op )
    {
        if ( NULL != held )
        {
            h = *held;
        }
        kode_glass_stage_change(h, (uint32_t)r->num[3], (uint32_t)r->num[0], r->num[1], r->num[2]);
    }
    else
    {
        kode_status_t st = KODE_NO_RESOURCES;

        h = hold(g, held, slot);
        if ( KODE_SCREEN_OP_STAGE_ADD == r->op )
        {
            st = node_add(h, slot, r);
        }
        else if ( NULL == h )
        {
            khal_free(r->pixels);
        }
        else if ( KODE_SCREEN_OP_STAGE_SIZE == r->op )
        {
            st = kode_stage_screen_size(h, (uint32_t)r->num[0], (uint32_t)r->num[1]);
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
            kode_glass_stage_refuse(g, KODE_STAGE_REFUSED_NODE);
        }
    }
}

void kode_glass_stage_change(kode_stage_screen_t *h, uint32_t node, uint32_t prop, int32_t a, int32_t b)
{
    const kode_status_t st = kode_stage_screen_set(h, node, prop, a, b);

    if ( KODE_OK != st )
    {
        KLOG_D(TAG, "stage node %08" PRIx32 " property %" PRIu32 " dropped (status %d)", node, prop, (int)st);
    }
}

void kode_glass_stage_forget(kode_glass_stage_t *g, const kode_stage_screen_t *h)
{
    if ( (NULL != h) && (h == g->framed) )
    {
        g->framed = NULL;
    }
}

void kode_glass_stage_leave(kode_glass_stage_t *g, kscreen_t *k)
{
    if ( k->staging )
    {
        kscreen_present_end(k);
    }
    kscreen_layer_delete(g->layer);
    g->layer  = NULL;
    g->framed = NULL;
    g->redo   = false;
    kode_look_pace_init(&g->pace);
    kode_stage_refusal_clear(&g->refusal);
}

bool kode_glass_stage_owe(kode_glass_stage_t *g, kscreen_t *k, const kode_stage_screen_t *h, bool open)
{
    bool arm = false;

    if ( NULL == h )
    {
        if ( k->staging || (NULL != g->layer) )
        {
            kode_glass_stage_leave(g, k);
        }
    }
    else if ( (!open) || k->parked )
    {
        /* no glass to draw, nor to refuse */
    }
    else if ( !kscreen_stage_ready(k) )
    {
        if ( k->staging || (NULL != g->layer) )
        {
            kode_glass_stage_leave(g, k);
        }
        kode_glass_stage_refuse(g, KODE_STAGE_REFUSED_GLASS);
    }
    else if ( backing_off(g) )
    {
        /* tried again once the back-off ends */
    }
    else
    {
        if ( !k->staging )
        {
            /* Taken now, before a render pass can draw the shown screen's
             * widgets over the last screen's pixels. */
            kscreen_stage_take(k);
            kode_stage_redraw_all(kode_stage_screen_stage(h));
        }
        kode_stage_screen_canvases(h);
        arm = kode_stage_screen_wants_frame(h, k->staging, k->layer_owed || g->redo, h == g->framed);
    }
    return arm;
}

/**
 * @brief Make the widget layer what LVGL shows over the stage.
 *
 * The layer is taken when the first widget shows and given back when the
 * last goes; either way the stage is drawn whole, its old frame under them
 * gone.
 *
 * @param g     The part.
 * @param k     The renderer, staging.
 * @param h     The stage.
 * @param need  Something LVGL draws shows over it.
 * @param scr   The screen's LVGL screen.
 * @return true when the frame may go: the layer is drawn, or none is needed.
 */
static bool layer_make(kode_glass_stage_t *g, kscreen_t *k, const kode_stage_screen_t *h, bool need, lv_obj_t *scr)
{
    kode_stage_t *const st    = kode_stage_screen_stage(h);
    bool                force = (h != g->framed) || g->redo;
    bool                ok    = true;
    bool                drawn = false;

    if ( need && (NULL == g->layer) )
    {
        g->layer = kscreen_layer_create();
        force    = true;
        ok       = (NULL != g->layer);
    }
    else if ( (!need) && (NULL != g->layer) )
    {
        kscreen_layer_delete(g->layer);
        g->layer = NULL;
        kode_stage_redraw_all(st);
    }
    else
    {
        /* as it was */
    }
    if ( ok )
    {
        ok = (KODE_OK == kscreen_layer_draw(k, g->layer, scr, force, &drawn));
        g->redo = !ok;
    }
    if ( !ok )
    {
        kode_glass_stage_refuse(g, KODE_STAGE_REFUSED_LAYER);
        back_off(g);
    }
    else if ( drawn )
    {
        /* What the widgets covered shows again where they moved. */
        kode_stage_redraw_all(st);
    }
    else
    {
        /* nothing LVGL draws changed */
    }
    return ok;
}

/**
 * @brief The widget layer as a picture the frame blends.
 * @param l   The layer.
 * @param pic Filled in.
 */
static void layer_pic(const kscreen_layer_t *l, kdrv_compose_pic_t *pic)
{
    pic->px    = l->buf.data;
    pic->bytes = l->buf.data_size;
    pic->w     = (uint16_t)l->buf.header.w;
    pic->h     = (uint16_t)l->buf.header.h;
    pic->fmt   = (uint8_t)KDRV_COMPOSE_FMT_BGRA8888;
}

/**
 * @brief Run a frame built and say how it went.
 * @param g     The part.
 * @param k     The renderer, staging.
 * @param h     The stage.
 * @param start When the step began, us.
 */
static void frame_show(kode_glass_stage_t *g, kscreen_t *k, const kode_stage_screen_t *h, uint32_t start)
{
    const uint32_t      build = (uint32_t)khal_time_us() - start;
    const kode_status_t st    = kscreen_stage_frame(k, g->fr);

    if ( KODE_OK == st )
    {
        g->framed = h;
        kode_stage_refusal_clear(&g->refusal);
        (void)kode_look_pace_note(&g->pace, kode_stage_step_cost(KODE_STAGE_WHY_NONE, build, g->fr->us),
                                  KBSP_LCD_FRAME_US);
    }
    else if ( KODE_IO_ERROR == st )
    {
        /* The frame block and the layer it reads are the accelerator's for
         * good; kscreen will not take another this boot. LVGL redraws the
         * whole glass. */
        g->fr    = NULL;
        g->layer = NULL;
        kode_glass_stage_refuse(g, KODE_STAGE_REFUSED_GLASS);
        if ( k->staging )
        {
            kscreen_present_end(k);
        }
        g->framed = NULL;
    }
    else
    {
        kode_glass_stage_refuse(g, KODE_STAGE_REFUSED_GLASS);
        kode_stage_redraw_all(kode_stage_screen_stage(h));
        back_off(g);
    }
}

void kode_glass_stage_present(kode_glass_stage_t *g, kscreen_t *k, kode_stage_screen_t *h, bool layer,
                              lv_obj_t *scr)
{
    const uint32_t start = (uint32_t)khal_time_us();

    if ( (NULL == h) || (NULL == kode_stage_screen_stage(h)) || (!k->staging) || (!kscreen_stage_ready(k))
         || backing_off(g) )
    {
        /* nothing to draw, or no glass to draw it on now */
    }
    else
    {
        kode_stage_why_t   why = KODE_STAGE_WHY_NONE;
        kdrv_compose_pic_t pic;
        const kdrv_compose_pic_t *over = NULL;

        if ( h != g->framed )
        {
            kode_stage_redraw_all(kode_stage_screen_stage(h));
        }
        if ( NULL == g->fr )
        {
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a frame */
            g->fr = (kdrv_compose_frame_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, sizeof(kdrv_compose_frame_t));
        }
        if ( NULL == g->fr )
        {
            kode_glass_stage_refuse(g, (uint32_t)KODE_STAGE_WHY_MEMORY);
            back_off(g);
        }
        else if ( layer_make(g, k, h, layer, scr) )
        {
            if ( NULL != g->layer )
            {
                layer_pic(g->layer, &pic);
                over = &pic;
            }
            (void)kode_stage_screen_frame(h, over, (uint32_t)KBSP_LCD_H_RES, (uint32_t)KBSP_LCD_V_RES, g->fr, &why);
            if ( KODE_STAGE_WHY_SAME == why )
            {
                /* Nothing changed: the glass shows it already, and the step fits any pace. */
                (void)kode_look_pace_note(&g->pace, kode_stage_step_cost(why, 0U, 0U), KBSP_LCD_FRAME_US);
            }
            else if ( KODE_STAGE_WHY_NONE != why )
            {
                kode_glass_stage_refuse(g, (uint32_t)why);
            }
            else
            {
                frame_show(g, k, h, start);
            }
        }
        else
        {
            /* the layer was refused, and said */
        }
    }
}

uint32_t kode_glass_stage_answer(kode_glass_stage_t *g, uint32_t *bytes)
{
    *bytes           = g->refusal.bytes;
    g->refusal.bytes = 0U;
    return kode_stage_refusal_answer(&g->refusal);
}

uint32_t kode_glass_stage_period(const kode_glass_stage_t *g)
{
    return kode_look_pace_period(&g->pace, KBSP_LCD_FRAME_US);
}
