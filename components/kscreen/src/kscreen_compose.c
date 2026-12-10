/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kscreen_compose.c
 * @brief Pictures composed by the pixel accelerator, and the object that shows one.
 */
#include "kscreen.h"

#include <stddef.h>
#include <string.h>

#include "sdkconfig.h"

#include "kaos.h"
#include "kbsp_board.h"
#include "kdrv_compose.h"
#include "kdrv_compose_frame.h"
#include "khal_system.h"
#include "kode_log.h"
/* Private in 9.6, and only these two: lvgl_private.h brings a driver's TAG()
 * with it. The display's layers and an event's filter, then a cover check's
 * answer. */
#include "src/display/lv_display_private.h"
#include "src/core/lv_obj_event_private.h"

#include "kscreen_geom.h"
#include "kscreen_priv.h"

/* The frame's copy relies on LVGL 9.6's layer and task lists: read it again before moving LVGL. */
#if (LVGL_VERSION_MAJOR != 9) || (LVGL_VERSION_MINOR != 6)
#error "kscreen's frame object is written against LVGL 9.6's draw pipeline"
#endif

#define TAG "kscreen"

/** @brief How long a frame may wait for AO_Display to take it: the flush's own bound. */
#define KSCREEN_COMPOSE_TIMEOUT_MS 500U

/** @brief Bytes of a layer pixel: BGRA8888, LVGL's ARGB8888 as it lies in memory. */
#define KSCREEN_LAYER_PX_BYTES    4U

/** @brief Black, as a fill takes it (0xAARRGGBB): what a dimmed picture fades to. */
#define KSCREEN_BLACK_FILL        0xFF000000U

_Static_assert((KSCREEN_SCALE_ONE == KDRV_COMPOSE_SCALE_ONE) && (KSCREEN_SCALE_MIN == KDRV_COMPOSE_SCALE_MIN)
               && (KSCREEN_SCALE_MAX == KDRV_COMPOSE_SCALE_MAX),
               "a scale is counted as the accelerator counts it");
_Static_assert((KSCREEN_GEOM_STRIPS + 1U) <= KDRV_COMPOSE_FRAME_MAX,
               "a present's strips and its picture are one frame");

/**
 * @brief The renderer's frame block, in PSRAM, taken at its first use.
 *
 * One renderer per image, and only its thread composes - an app's passes,
 * its presents and its frames' copies alike - so it needs no lock. A frame
 * that never ended is left to AO_Display, which may still read it: a new
 * block is taken for the next.
 */
static kdrv_compose_frame_t *s_compose_frame;

/**
 * @brief The frame block, cleared, written into @p dst.
 * @param dst The picture the frame writes; NULL for the panel's back framebuffer.
 * @return The frame, or NULL, logged, when PSRAM could not give it.
 */
static kdrv_compose_frame_t *compose_frame_begin(kdrv_compose_pic_t const *dst)
{
    if ( NULL == s_compose_frame )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; khal hands memory back as void * */
        s_compose_frame = (kdrv_compose_frame_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, sizeof(*s_compose_frame));
        if ( NULL == s_compose_frame )
        {
            KLOG_E(TAG, "no PSRAM for a compose frame (%u bytes)", (unsigned)sizeof(*s_compose_frame));
        }
    }
    if ( NULL != s_compose_frame )
    {
        (void)memset(&s_compose_frame->dst, 0, sizeof(s_compose_frame->dst));
        s_compose_frame->scratches = 0U;
        s_compose_frame->count     = 0U;
        s_compose_frame->flip      = false;
        s_compose_frame->to        = (uint8_t)KDRV_COMPOSE_TO_BACK;
        if ( NULL != dst )
        {
            s_compose_frame->dst = *dst;
            s_compose_frame->to  = (uint8_t)KDRV_COMPOSE_TO_PIC;
        }
    }
    return s_compose_frame;
}

/**
 * @brief Add a pass that lands whole, its top left at @p x, @p y.
 * @param f    The frame; it has room.
 * @param kind KDRV_COMPOSE_PASS_*.
 * @param x    Column of the destination it lands on.
 * @param y    Row it lands on.
 * @param src  The picture read; NULL for a fill, or for a copy of the glass.
 * @param from The block of @p src; a fill's size.
 * @return The pass, to be given the rest of what it needs.
 */
static kdrv_compose_pass_t *frame_add(kdrv_compose_frame_t *f, uint8_t kind, uint16_t x, uint16_t y,
                                      kdrv_compose_pic_t const *src, kscreen_geom_block_t const *from)
{
    kdrv_compose_pass_t * const p = &f->pass[f->count];

    (void)memset(p, 0, sizeof(*p));
    p->kind   = kind;
    p->x      = (int16_t)x;
    p->y      = (int16_t)y;
    p->from.x = from->x;
    p->from.y = from->y;
    p->from.w = from->w;
    p->from.h = from->h;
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
 * @brief Hand a frame to the accelerator's owner and wait for its answer.
 *
 * The one place that knows who runs a pass: AO_Display, by request.
 *
 * @param f The frame.
 * @return The frame's answer.
 */
static kode_status_t frame_run(kdrv_compose_frame_t *f)
{
    /* The renderer's place in AO_Display's answers. */
    static display_ask_t ask;
    kode_status_t const rc = display_compose_run(&ask, f, KSCREEN_COMPOSE_TIMEOUT_MS);

    if ( KODE_IO_ERROR == rc )
    {
        /* Lost for good, and on purpose: a block AO_Display may still read
         * is not written again. */
        s_compose_frame = NULL;
    }
    return rc;
}

/**
 * @brief Run one of the app's frames, and say when it was not done.
 * @param f The frame; NULL when there was no block for it.
 * @return The frame's answer; KODE_NO_RESOURCES with no block.
 */
static kode_status_t compose_frame(kdrv_compose_frame_t *f)
{
    kode_status_t rc = KODE_NO_RESOURCES;

    if ( NULL != f )
    {
        uint16_t const count = f->count;

        rc = frame_run(f);
        if ( KODE_OK != rc )
        {
            KLOG_W(TAG, "a compose frame of %u passes was not done at pass %u, why %u (status %d)",
                   (unsigned)count, (unsigned)f->failed, (unsigned)f->why, (int)rc);
        }
    }
    return rc;
}

/**
 * @brief A picture as a pass names it.
 * @param pic The picture; may be NULL.
 * @param out Filled in.
 * @return true for a picture kscreen_pic_create() made, its rows still packed.
 */
static bool pic_view(const kscreen_pic_t *pic, kdrv_compose_pic_t *out)
{
    bool ok = false;

    /* A draw buffer reshaped since it was made may pad its rows; the
     * accelerator reads them with nothing between. */
    if ( (NULL != pic) && (NULL != pic->buf.data)
        && ((uint32_t)LV_COLOR_FORMAT_RGB565 == (uint32_t)pic->buf.header.cf)
        && kscreen_geom_packed((uint16_t)pic->buf.header.w, KDRV_COMPOSE_PX_BYTES, (uint32_t)pic->buf.header.stride) )
    {
        (void)memset(out, 0, sizeof(*out));
        out->px    = pic->buf.data;
        out->bytes = pic->buf.data_size;
        out->w     = (uint16_t)pic->buf.header.w;
        out->h     = (uint16_t)pic->buf.header.h;
        out->fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
        ok = true;
    }
    return ok;
}

/**
 * @brief An area of a picture as a pass's block: first column and row, columns, rows.
 * @param pic  The picture's view.
 * @param area The area, inclusive as LVGL's are; NULL is the whole picture.
 * @param blk  Receives the block.
 * @return true when the area is not empty and lies inside the picture.
 */
static bool area_block(kdrv_compose_pic_t const *pic, const lv_area_t *area, kscreen_geom_block_t *blk)
{
    kscreen_geom_area_t        in  = { 0, 0, 0, 0 };
    const kscreen_geom_area_t *ask = NULL;

    if ( NULL != area )
    {
        in.x1 = area->x1;
        in.y1 = area->y1;
        in.x2 = area->x2;
        in.y2 = area->y2;
        ask   = &in;
    }
    return kscreen_geom_block(pic->w, pic->h, ask, blk);
}

/** @brief One pass that lands an area of a picture on a point of another, as an app names it. */
typedef struct {
    kdrv_compose_pic_t   dst;   /**< The picture written. */
    kdrv_compose_pic_t   src;   /**< The picture read. */
    kscreen_geom_block_t from;  /**< The block of @c src. */
    uint16_t             x;     /**< Column of @c dst it lands on. */
    uint16_t             y;     /**< Row of @c dst it lands on. */
} block_onto_t;

/**
 * @brief Fill in a pass that lands an area of one picture on a point of another.
 * @param out  Receives both pictures, the block and the landing point.
 * @param dst  The picture written.
 * @param x    Column of @p dst the area lands on.
 * @param y    Row of @p dst the area lands on.
 * @param src  The picture read.
 * @param from The area of @p src; NULL is all of it.
 * @return true when both are pictures, the area is in @p src and the point in @p dst.
 */
static bool block_onto(block_onto_t *out, const kscreen_pic_t *dst, int32_t x, int32_t y,
                       const kscreen_pic_t *src, const lv_area_t *from)
{
    bool ok = pic_view(dst, &out->dst);

    if ( ok )
    {
        ok = pic_view(src, &out->src);
    }
    if ( ok )
    {
        ok = area_block(&out->src, from, &out->from);
    }
    if ( ok )
    {
        ok = kscreen_geom_point(out->dst.w, out->dst.h, x, y);
    }
    if ( ok )
    {
        out->x = (uint16_t)x;
        out->y = (uint16_t)y;
    }
    return ok;
}

/**
 * @brief Run a frame of one pass that lands an area of one picture on another.
 * @param on   The pictures, the block and the point.
 * @param kind KDRV_COMPOSE_PASS_COPY or _BLEND.
 * @param sx   A copy's scale, in sixteenths.
 * @param opa  A blend's opacity.
 * @return The frame's answer; KODE_DENIED, with no request, for a block that lands empty.
 */
static kode_status_t onto_run(block_onto_t const *on, uint8_t kind, uint16_t sx, uint8_t opa)
{
    kdrv_compose_frame_t * const f  = compose_frame_begin(&on->dst);
    kode_status_t                rc = KODE_NO_RESOURCES;

    if ( NULL != f )
    {
        kdrv_compose_pass_t * const p = frame_add(f, kind, on->x, on->y, &on->src, &on->from);

        p->sx  = sx;
        p->sy  = sx;
        p->opa = opa;
        if ( kdrv_compose_pass_whole(p) )
        {
            rc = compose_frame(f);
        }
        else
        {
            rc = KODE_DENIED;
        }
    }
    return rc;
}

/* cppcheck-suppress misra-c2012-8.7 ; the API an app composes with; no app is in this build */
kscreen_pic_t *kscreen_pic_create(uint16_t w, uint16_t h)
{
    uint32_t const row   = (uint32_t)w * KDRV_COMPOSE_PX_BYTES;
    uint32_t const bytes = kscreen_geom_bytes(w, h);
    kscreen_pic_t *pic   = NULL;

    if ( 0U == bytes )
    {
        KLOG_E(TAG, "no picture of %u by %u: a side is 1 to %u pixels", (unsigned)w, (unsigned)h,
               (unsigned)KDRV_COMPOSE_SIDE_MAX);
    }
    else if ( lv_draw_buf_width_to_stride((uint32_t)w, LV_COLOR_FORMAT_RGB565) != row )
    {
        /* The accelerator reads rows with nothing between them. */
        KLOG_E(TAG, "LVGL pads RGB565 rows in this build; no picture");
    }
    else
    {
        void * const px   = khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)bytes);
        bool         made = false;

        /* cppcheck-suppress misra-c2012-11.5 ; khal hands memory back as void * */
        pic = (kscreen_pic_t *)khal_alloc_psram(sizeof(void *), sizeof(*pic));
        if ( (NULL != pic) && (NULL != px) )
        {
            made = (lv_draw_buf_init(&pic->buf, (uint32_t)w, (uint32_t)h, LV_COLOR_FORMAT_RGB565,
                                     row, px, bytes) == LV_RESULT_OK);
        }
        if ( !made )
        {
            KLOG_E(TAG, "no PSRAM for a picture of %u by %u (%u bytes)", (unsigned)w,
                   (unsigned)h, (unsigned)bytes);
            khal_free(px);    /* takes NULL */
            khal_free(pic);
            pic = NULL;
        }
    }
    return pic;
}

/* cppcheck-suppress misra-c2012-8.7 ; the API an app composes with; no app is in this build */
void kscreen_pic_delete(kscreen_pic_t *pic)
{
    if ( NULL != pic )
    {
        khal_free(pic->buf.data);
        khal_free(pic);
    }
}

/* cppcheck-suppress [misra-c2012-8.7,constParameterPointer] ; an app's call, none in this build; its pixels are written */
kode_status_t kscreen_pic_fill(kscreen_pic_t *dst, const lv_area_t *area, lv_color_t colour)
{
    kdrv_compose_pic_t   view;
    kscreen_geom_block_t blk = { 0U, 0U, 0U, 0U };
    kode_status_t        rc  = KODE_DENIED;

    if ( pic_view(dst, &view) && area_block(&view, area, &blk) )
    {
        kdrv_compose_frame_t * const f = compose_frame_begin(&view);

        rc = KODE_NO_RESOURCES;
        if ( NULL != f )
        {
            kdrv_compose_pass_t * const p = frame_add(f, (uint8_t)KDRV_COMPOSE_PASS_FILL, blk.x, blk.y,
                                                      NULL, &blk);

            p->colour = lv_color_to_u32(colour);
            (void)kdrv_compose_pass_whole(p);
            rc = compose_frame(f);
        }
    }
    return rc;
}

/* cppcheck-suppress [misra-c2012-8.7,constParameterPointer] ; an app's call, none in this build; its pixels are written */
kode_status_t kscreen_pic_scale(kscreen_pic_t *dst, int32_t x, int32_t y, const kscreen_pic_t *src,
                                const lv_area_t *from, uint16_t sixteenths)
{
    block_onto_t  on;
    kode_status_t rc = KODE_DENIED;

    (void)memset(&on, 0, sizeof(on));
    if ( block_onto(&on, dst, x, y, src, from) )
    {
        rc = onto_run(&on, (uint8_t)KDRV_COMPOSE_PASS_COPY, sixteenths, 0U);
    }
    return rc;
}

/* cppcheck-suppress [misra-c2012-8.7,constParameterPointer] ; an app's call, none in this build; its pixels are written */
kode_status_t kscreen_pic_blend(kscreen_pic_t *dst, int32_t x, int32_t y, const kscreen_pic_t *fg,
                                const lv_area_t *from, lv_opa_t opa)
{
    block_onto_t  on;
    kode_status_t rc = KODE_DENIED;

    (void)memset(&on, 0, sizeof(on));
    if ( block_onto(&on, dst, x, y, fg, from) )
    {
        rc = onto_run(&on, (uint8_t)KDRV_COMPOSE_PASS_BLEND, (uint16_t)KDRV_COMPOSE_SCALE_ONE,
                      (uint8_t)opa);
    }
    return rc;
}

/* cppcheck-suppress [misra-c2012-8.7,constParameterPointer] ; an app's call, none in this build; its pixels are written */
kode_status_t kscreen_pic_dim(kscreen_pic_t *dst, const kscreen_pic_t *src, lv_opa_t level)
{
    block_onto_t  on;
    kode_status_t rc = KODE_DENIED;

    /* The accelerator does not multiply: black first, then the source over
     * it at the level asked, one frame. Judged before anything is painted:
     * a picture is never dimmed onto itself, and the black must not reach
     * it first. */
    (void)memset(&on, 0, sizeof(on));
    if ( block_onto(&on, dst, 0, 0, src, NULL)
        && kscreen_geom_pair(on.dst.px, on.src.px, on.dst.w, on.dst.h, on.src.w, on.src.h) )
    {
        kdrv_compose_frame_t * const f = compose_frame_begin(&on.dst);

        rc = KODE_NO_RESOURCES;
        if ( NULL != f )
        {
            kdrv_compose_pass_t * const black = frame_add(f, (uint8_t)KDRV_COMPOSE_PASS_FILL, 0U, 0U,
                                                          NULL, &on.from);
            kdrv_compose_pass_t * const over  = frame_add(f, (uint8_t)KDRV_COMPOSE_PASS_BLEND, 0U,
                                                          0U, &on.src, &on.from);

            black->colour = KSCREEN_BLACK_FILL;
            over->opa     = (uint8_t)level;
            (void)kdrv_compose_pass_whole(black);
            (void)kdrv_compose_pass_whole(over);
            rc = compose_frame(f);
        }
    }
    return rc;
}

/* cppcheck-suppress [misra-c2012-8.7,constParameterPointer] ; an app's call, none in this build; its pixels are written */
kode_status_t kscreen_pic_grab(const kscreen_t *s, kscreen_pic_t *dst)
{
    kdrv_compose_pic_t   view;
    kode_status_t        rc = KODE_DENIED;

    if ( (NULL != s) && (NULL != s->disp) && pic_view(dst, &view) )
    {
        uint8_t const rot = (uint8_t)s->rot;

        /* The panel's memory holds the frame as the panel is wired; the
         * same pass turns it to what the glass shows. */
        if ( kscreen_geom_grab_fits(rot, view.w, view.h) )
        {
            kscreen_geom_block_t const whole = { 0U, 0U, (uint16_t)KBSP_LCD_H_RES,
                                                 (uint16_t)KBSP_LCD_V_RES };
            kdrv_compose_frame_t * const f = compose_frame_begin(&view);

            rc = KODE_NO_RESOURCES;
            if ( NULL != f )
            {
                kdrv_compose_pass_t * const p = frame_add(f, (uint8_t)KDRV_COMPOSE_PASS_COPY, 0U, 0U,
                                                          NULL, &whole);

                p->flags = (uint8_t)KDRV_COMPOSE_GLASS;
                p->turns = kscreen_geom_grab_turns(rot);
                (void)kdrv_compose_pass_whole(p);
                rc = compose_frame(f);
            }
        }
    }
    return rc;
}

/* ---- Presenting -------------------------------------------------------------
 * An app that draws whole frames itself hands each one to kscreen_present():
 * one frame paints the strips still owed, scales the picture into the
 * panel's back buffer and flips the panel to it, with no LVGL pass and no
 * picture between. */

#if defined(CONFIG_KODE_COMPOSE)

/**
 * @brief Whether the renderer may present now, and why not.
 * @param s The renderer; may be NULL.
 * @return KODE_OK, or the refusal kscreen_present() answers.
 */
static kode_status_t present_may(const kscreen_t *s)
{
    kode_status_t rc = KODE_DENIED;

    if ( (NULL == s) || (NULL == s->disp) )
    {
        KLOG_W(TAG, "present: the renderer is not open");
    }
    else if ( s->parked )
    {
        KLOG_D(TAG, "present: the glass is asleep");
    }
    else if ( LV_DISPLAY_ROTATION_0 != s->rot )
    {
        KLOG_W(TAG, "present: the glass is turned");
    }
    else if ( NULL != s->critical )
    {
        KLOG_D(TAG, "present: the critical battery notice is up");
    }
    else if ( !s->direct )
    {
        KLOG_D(TAG, "present: the panel has one framebuffer");
        rc = KODE_NO_RESOURCES;
    }
    else
    {
        rc = KODE_OK;
    }
    return rc;
}

/**
 * @brief Take the glass from LVGL: its refresh timer waits until kscreen_present_end().
 * @param s The renderer.
 */
static void present_take(kscreen_t *s)
{
    if ( !s->presenting )
    {
        lv_timer_t * const refr = lv_display_get_refr_timer(s->disp);

        if ( NULL != refr )
        {
            lv_timer_pause(refr);
        }
        s->presenting  = true;
        s->border_owed = (uint8_t)KSCREEN_PRESENT_BUFFERS;
        KLOG_I(TAG, "present: the app draws the glass; LVGL waits");
    }
}

/**
 * @brief Compose one frame in the back buffer, flipped at the panel's next refresh.
 * @param s      The renderer, allowed to present.
 * @param src    The picture.
 * @param sx     Its scale.
 * @param place  Where the picture lands and the strips it leaves.
 * @param colour The strips' colour, 0xAARRGGBB.
 * @return KODE_OK once the flip is posted, else the frame's answer.
 */
static kode_status_t present_frame(kscreen_t *s, kdrv_compose_pic_t const *src, uint16_t sx,
                                   kscreen_geom_present_t const *place, uint32_t colour)
{
    kdrv_compose_frame_t * const f  = compose_frame_begin(NULL);
    kode_status_t                rc = KODE_NO_RESOURCES;
    bool                         strips = false;

    present_take(s);
    if ( (place->at.w != s->present_w) || (place->at.h != s->present_h) || (colour != s->border) )
    {
        s->present_w   = place->at.w;
        s->present_h   = place->at.h;
        s->border      = colour;
        s->border_owed = (uint8_t)KSCREEN_PRESENT_BUFFERS;
    }
    if ( NULL != f )
    {
        kscreen_geom_block_t const whole = { 0U, 0U, src->w, src->h };
        kdrv_compose_pass_t       *p;

        if ( s->border_owed > 0U )
        {
            for ( uint8_t i = 0U; i < place->strips; i++ )
            {
                p = frame_add(f, (uint8_t)KDRV_COMPOSE_PASS_FILL, place->strip[i].x,
                              place->strip[i].y, NULL, &place->strip[i]);
                p->colour = colour;
                (void)kdrv_compose_pass_whole(p);
            }
            strips = true;
        }
        p = frame_add(f, (uint8_t)KDRV_COMPOSE_PASS_COPY, place->at.x, place->at.y, src, &whole);
        p->sx = sx;
        p->sy = sx;
        (void)kdrv_compose_pass_whole(p);
        f->flip = true;
        rc = frame_run(f);
        if ( (KODE_IO_ERROR != rc) && f->owed )
        {
            /* The flip's completion is kdrv_display's to give, as any flush's. */
            s->posted = true;
        }
    }
    if ( KODE_OK == rc )
    {
        if ( strips )
        {
            s->border_owed--;
        }
    }
    else
    {
        KLOG_W(TAG, "present: a frame was not done (status %d); the glass is LVGL's", (int)rc);
        kscreen_present_end(s);
    }
    return rc;
}

#endif /* CONFIG_KODE_COMPOSE */

/* cppcheck-suppress [misra-c2012-8.7,constParameterPointer] ; an app's call, none in this build; the renderer is changed */
kode_status_t kscreen_present(kscreen_t *s, const kscreen_pic_t *pic, uint16_t sixteenths,
                              lv_color_t border)
{
    kode_status_t rc = KODE_DENIED;

#if defined(CONFIG_KODE_COMPOSE)
    kdrv_compose_pic_t     src;
    kscreen_geom_present_t place;

    (void)memset(&src, 0, sizeof(src));
    (void)memset(&place, 0, sizeof(place));
    rc = present_may(s);
    if ( KODE_OK == rc )
    {
        if ( !pic_view(pic, &src) || !kscreen_geom_present(src.w, src.h, sixteenths, &place) )
        {
            KLOG_W(TAG, "present: not a picture, or a scale of %u that is out of range or "
                        "leaves it empty or larger than the glass", (unsigned)sixteenths);
            rc = KODE_DENIED;
        }
    }
    if ( KODE_OK == rc )
    {
        /* Until the flush posted last is done, the engine may still read the
         * buffer this frame is about to be drawn in. */
        kscreen_flush_settle(s);
        rc = present_frame(s, &src, sixteenths, &place, lv_color_to_u32(border));
    }
#else
    (void)s;
    (void)pic;
    (void)sixteenths;
    (void)border;
    KLOG_W(TAG, "present: this build has no CONFIG_KODE_COMPOSE");
#endif
    return rc;
}

/* ---- A stage -----------------------------------------------------------------
 * The owner's frames draw the glass and LVGL draws into a layer the frame
 * blends over them. */

_Static_assert(KSCREEN_STAGE_TAKE_MS == KSCREEN_COMPOSE_TIMEOUT_MS, "a stage's frame is taken as any frame is");
_Static_assert(KSCREEN_STAGE_RUN_MS == DISPLAY_COMPOSE_RUN_MAX_MS, "a stage's frame runs within AO_Display's own bound");

#ifdef CONFIG_ESP_TASK_WDT_TIMEOUT_S
/** @brief Milliseconds in a second. */
#define KSCREEN_MS_PER_S 1000U
_Static_assert(KSCREEN_STAGE_WORST_MS < ((uint32_t)CONFIG_ESP_TASK_WDT_TIMEOUT_S * KSCREEN_MS_PER_S),
               "a stage's frame blocks its owner for less than the task watchdog's period");
#endif

/** @brief Bytes of the layer: the glass in BGRA8888, whole cache lines. */
#define KSCREEN_LAYER_BYTES \
    (((((uint32_t)KBSP_LCD_H_RES * (uint32_t)KBSP_LCD_V_RES) * KSCREEN_LAYER_PX_BYTES) + (KDRV_COMPOSE_ALIGN - 1U)) \
     & ~(KDRV_COMPOSE_ALIGN - 1U))

bool kscreen_stage_ready(const kscreen_t *s)
{
    bool ready = false;

#if defined(CONFIG_KODE_COMPOSE)
    ready = (NULL != s) && (NULL != s->disp) && !s->parked && (LV_DISPLAY_ROTATION_0 == s->rot) && s->direct
            && !s->stage_lost;
#else
    (void)s;
#endif
    return ready;
}

void kscreen_stage_take(kscreen_t *s)
{
    if ( (NULL != s->disp) && !s->staging )
    {
        lv_timer_t * const refr = lv_display_get_refr_timer(s->disp);

        if ( NULL != refr )
        {
            lv_timer_pause(refr);
        }
        s->presenting = true;
        s->staging    = true;
        s->layer_owed = true;
        KLOG_I(TAG, "stage: the app's frames draw the glass; LVGL draws its layer");
    }
}

/* cppcheck-suppress misra-c2012-8.7 ; the standard layer's call; no stage is in this build */
kode_status_t kscreen_stage_frame(kscreen_t *s, struct kdrv_compose_frame *f)
{
    kode_status_t rc = KODE_DENIED;

#if defined(CONFIG_KODE_COMPOSE)
    /* The stage's place in AO_Display's answers: its own, beside frame_run()'s. */
    static display_ask_t ask;

    if ( (NULL != s) && (NULL != f) && s->staging )
    {
        /* Until the flip posted last is done, the panel may still show the
         * buffer this frame is about to write. */
        kscreen_flush_settle(s);
        rc = display_compose_run(&ask, f, KSCREEN_STAGE_TAKE_MS);
        if ( KODE_IO_ERROR == rc )
        {
            /* The accelerator still holds the frame: no stage draws again
             * this boot, so no second block is ever lent to it. */
            s->stage_lost = true;
            KLOG_E(TAG, "stage: a frame never ended; the stage stops for this boot");
        }
        else if ( f->owed )
        {
            /* The flip's completion is kdrv_display's to give, as any flush's. */
            s->posted = true;
        }
        else
        {
            /* no flip posted */
        }
    }
#else
    (void)s;
    (void)f;
#endif
    return rc;
}

/* cppcheck-suppress misra-c2012-8.7 ; the standard layer's call; no stage is in this build */
kscreen_layer_t *kscreen_layer_create(void)
{
    uint32_t const   row = (uint32_t)KBSP_LCD_H_RES * KSCREEN_LAYER_PX_BYTES;
    kscreen_layer_t *l   = NULL;

    if ( lv_draw_buf_width_to_stride((uint32_t)KBSP_LCD_H_RES, LV_COLOR_FORMAT_ARGB8888) != row )
    {
        /* The accelerator reads rows with nothing between them. */
        KLOG_E(TAG, "LVGL pads ARGB8888 rows in this build; no layer");
    }
    else
    {
        void * const px   = khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)KSCREEN_LAYER_BYTES);
        bool         made = false;

        /* cppcheck-suppress misra-c2012-11.5 ; khal hands memory back as void * */
        l = (kscreen_layer_t *)khal_alloc_psram(sizeof(void *), sizeof(*l));
        if ( (NULL != l) && (NULL != px) )
        {
            made = (lv_draw_buf_init(&l->buf, (uint32_t)KBSP_LCD_H_RES, (uint32_t)KBSP_LCD_V_RES,
                                     LV_COLOR_FORMAT_ARGB8888, row, px, KSCREEN_LAYER_BYTES) == LV_RESULT_OK);
        }
        if ( made )
        {
            lv_draw_buf_clear(&l->buf, NULL);
        }
        else
        {
            KLOG_D(TAG, "no PSRAM for the stage's layer (%u bytes)", (unsigned)KSCREEN_LAYER_BYTES);
            khal_free(px);    /* takes NULL */
            khal_free(l);
            l = NULL;
        }
    }
    return l;
}

/* cppcheck-suppress misra-c2012-8.7 ; the standard layer's call; no stage is in this build */
void kscreen_layer_delete(kscreen_layer_t *l)
{
    if ( NULL != l )
    {
        khal_free(l->buf.data);
        khal_free(l);
    }
}

/* cppcheck-suppress misra-c2012-8.7 ; the standard layer's call; no stage is in this build */
kode_status_t kscreen_layer_draw(kscreen_t *s, kscreen_layer_t *l, lv_obj_t *obj, bool force, bool *drawn)
{
    kode_status_t rc = KODE_OK;

    *drawn = false;
    if ( (NULL != s->disp) && (NULL != l) && (NULL != obj) && (force || s->layer_owed) )
    {
        lv_obj_t *what = obj;

        if ( NULL != s->critical )
        {
            what = lv_layer_top();
        }
        s->layer_owed = false;
        if ( (lv_snapshot_take_to_draw_buf(what, LV_COLOR_FORMAT_ARGB8888, &l->buf) == LV_RESULT_OK)
             && kscreen_geom_packed((uint16_t)l->buf.header.w, KSCREEN_LAYER_PX_BYTES, (uint32_t)l->buf.header.stride) )
        {
            *drawn = true;
        }
        else
        {
            KLOG_D(TAG, "stage: LVGL did not draw the layer");
            rc = KODE_ERROR;
        }
    }
    else if ( NULL == l )
    {
        /* No widget shows over the stage: nothing LVGL marks is owed. */
        s->layer_owed = false;
    }
    else
    {
        /* nothing owed */
    }
    return rc;
}

/* ---- The frame object ------------------------------------------------------
 * An image object showing a picture. Two callbacks make it cheap: it says it
 * covers what is under it, so LVGL draws nothing there, and, where LVGL
 * would only copy its rows into the panel's framebuffer, the accelerator
 * copies them instead. The arithmetic of both is kscreen_geom's. */

/**
 * @brief An LVGL area as kscreen_geom takes it.
 * @param a The area.
 * @return The same corners.
 */
static kscreen_geom_area_t geom_area(const lv_area_t *a)
{
    kscreen_geom_area_t const g = { a->x1, a->y1, a->x2, a->y2 };

    return g;
}

#if defined(CONFIG_KODE_COMPOSE)
/* Declared here because frame_hooks() tells it from an app's own. */
static void frame_draw_cb(lv_event_t *e);
#endif

/**
 * @brief What the app's own callbacks on a frame do with its drawing.
 *
 * In LVGL 9.6 DRAW_MAIN reaches the object's own callbacks alone: it neither
 * bubbles to the parent nor trickles to the children, whatever the flags.
 *
 * @param obj   The frame.
 * @param taken Receives true when one of them takes its DRAW_MAIN (added for
 *              it or for LV_EVENT_ALL): a copy ends the event before it runs.
 * @return true when one of them can change how LVGL draws the picture: a
 *         PREPROCESS callback on DRAW_MAIN runs before LVGL draws it, and
 *         draw task events hand the app the picture's own task.
 */
static bool frame_hooks(lv_obj_t *obj, bool *taken)
{
    uint32_t const n       = lv_obj_get_event_count(obj);
    uint32_t const flags   = (uint32_t)LV_EVENT_PREPROCESS | (uint32_t)LV_EVENT_MARKED_DELETING;
    bool           changes = lv_obj_is_send_draw_task_events(obj);

    *taken = changes;
    for ( uint32_t i = 0U; i < n; i++ )
    {
        const lv_event_dsc_t * const d = lv_obj_get_event_dsc(obj, i);
#if defined(CONFIG_KODE_COMPOSE)
        bool const ours = (NULL != d) && (&frame_draw_cb == d->cb);
#else
        bool const ours = false;
#endif

        /* One being removed is skipped by LVGL already. */
        if ( (NULL != d) && !ours && (0U == (d->filter & (uint32_t)LV_EVENT_MARKED_DELETING)) )
        {
            uint32_t const code = d->filter & ~flags;

            if ( ((uint32_t)LV_EVENT_ALL == code) || ((uint32_t)LV_EVENT_DRAW_MAIN == code) )
            {
                *taken = true;
                if ( 0U != (d->filter & (uint32_t)LV_EVENT_PREPROCESS) )
                {
                    changes = true;
                }
            }
        }
    }
    return changes;
}

/**
 * @brief Whether a frame would be drawn as its picture is, pixel for pixel.
 * @param obj   The frame.
 * @param pic   Its picture.
 * @param layer The layer it is drawn in, whose opacity and recolour it takes;
 *              NULL takes them from its parents' styles instead.
 * @param taken Receives frame_hooks()'s answer: a callback of the app's takes
 *              its DRAW_MAIN. Asked only of a frame otherwise plain.
 * @return true for its own picture, whole, and nothing of the app's that
 *         changes the draw: no opacity, recolour, colour key, shadow, mask,
 *         transform, offset, blend or radius.
 */
static bool frame_plain(lv_obj_t *obj, const kscreen_pic_t *pic, lv_layer_t *layer, bool *taken)
{
    lv_draw_image_dsc_t dsc;
    kdrv_compose_pic_t  view;
    bool                plain = false;

    *taken = false;
    /* Filled as lv_image fills it before it draws. */
    lv_draw_image_dsc_init(&dsc);
    dsc.base.layer = layer;
    lv_obj_init_draw_image_dsc(obj, LV_PART_MAIN, &dsc);
    if ( (lv_image_get_src(obj) == (const void *)&pic->buf) && pic_view(pic, &view)
        && ((uint32_t)LV_OPA_COVER == (uint32_t)dsc.opa) && ((uint32_t)LV_OPA_TRANSP == (uint32_t)dsc.recolor_opa)
        && (NULL == dsc.colorkey) && ((uint32_t)LV_OPA_TRANSP == (uint32_t)dsc.base.drop_shadow_opa)
        && (NULL == lv_image_get_bitmap_map_src(obj))
        && (0 == lv_image_get_rotation(obj)) && (LV_SCALE_NONE == lv_image_get_scale_x(obj))
        && (LV_SCALE_NONE == lv_image_get_scale_y(obj)) && (0 == lv_image_get_offset_x(obj))
        && (0 == lv_image_get_offset_y(obj)) && (LV_BLEND_MODE_NORMAL == lv_image_get_blend_mode(obj))
        && (0 == lv_obj_get_style_radius(obj, LV_PART_MAIN)) )
    {
        plain = !frame_hooks(obj, taken);
    }
    return plain;
}

/**
 * @brief The frame's covering, for LV_EVENT_COVER_CHECK after LVGL's own.
 *
 * An image with no background never says it covers, so LVGL drew the whole
 * screen under the picture before the picture. In every mode, turned or not.
 *
 * @param e The event; its user data is the picture.
 */
static void frame_cover_cb(lv_event_t *e)
{
    lv_obj_t * const obj = lv_event_get_current_target_obj(e);
    /* cppcheck-suppress misra-c2012-11.5 ; LVGL hands the user data back as void * */
    const kscreen_pic_t * const pic = (const kscreen_pic_t *)lv_event_get_user_data(e);
    /* cppcheck-suppress misra-c2012-11.5 ; LVGL hands the event's parameter back as void * */
    lv_cover_check_info_t * const info = (lv_cover_check_info_t *)lv_event_get_param(e);

    /* A clipped corner says MASKED, which nothing may undo. */
    if ( (NULL != obj) && (NULL != pic) && (NULL != info) && (NULL != info->area)
        && (LV_COVER_RES_MASKED != info->res) )
    {
        kscreen_geom_frame_t f;
        lv_area_t            coords;
        bool                 taken;

        lv_obj_get_coords(obj, &coords);
        f.direct = false;
        f.idle   = false;
        f.plain  = frame_plain(obj, pic, NULL, &taken);
        f.hooked = taken;
        f.pic_w  = (uint16_t)pic->buf.header.w;
        f.pic_h  = (uint16_t)pic->buf.header.h;
        f.obj    = geom_area(&coords);
        f.clip   = geom_area(info->area);
        f.buf    = f.obj;
        if ( kscreen_geom_frame_covers(&f) )
        {
            /* lv_event_set_cover_res() only ever weakens the answer. */
            info->res = LV_COVER_RES_COVER;
        }
    }
}

#if defined(CONFIG_KODE_COMPOSE)

/**
 * @brief Whether a layer is the panel's framebuffer as LVGL draws it now,
 *        unturned and in the accelerator's format.
 * @param layer The layer.
 * @return true when it is.
 */
static bool layer_direct(lv_layer_t const *layer)
{
    bool direct = false;

#if !LV_DRAW_TRANSFORM_USE_MATRIX
    /* A matrix build may draw the buffer turned: never a copy. */
    lv_display_t * const        disp = layer->display;
    lv_draw_buf_t const * const buf  = layer->draw_buf;

    if ( (NULL != disp) && (NULL != buf) && (NULL != buf->data)
        && (LV_DISPLAY_RENDER_MODE_DIRECT == lv_display_get_render_mode(disp))
        && (LV_DISPLAY_ROTATION_0 == lv_display_get_rotation(disp))
        && (lv_display_get_buf_active(disp) == buf)
        && ((uint32_t)LV_COLOR_FORMAT_RGB565 == (uint32_t)buf->header.cf)
        && kscreen_geom_packed((uint16_t)buf->header.w, KDRV_COMPOSE_PX_BYTES, (uint32_t)buf->header.stride)
        && (lv_area_get_width(&layer->buf_area) == (int32_t)buf->header.w)
        && (lv_area_get_height(&layer->buf_area) == (int32_t)buf->header.h) )
    {
        direct = true;
    }
#else
    (void)layer;
#endif
    return direct;
}

/**
 * @brief Whether no draw task waits or runs in any layer of a display.
 *
 * LVGL draws a frame as tiles, one per draw unit, and a task stays on its
 * layer's list until it is done. A copy that ran while a task of the tile
 * before still drew could meet it in a cache line the two rows share.
 *
 * @param disp The display.
 * @return true when every list is empty.
 */
static bool layers_idle(lv_display_t const *disp)
{
    const lv_layer_t *l    = disp->layer_head;
    bool              idle = true;

    while ( (NULL != l) && idle )
    {
        idle = (NULL == l->draw_task_head);
        l    = l->next;
    }
    return idle;
}

/**
 * @brief The renderer a frame's display belongs to.
 * @param obj The frame.
 * @return The kscreen_t, or NULL for a display kscreen did not open.
 */
static kscreen_t *frame_screen(lv_obj_t const *obj)
{
    kscreen_t *s = NULL;

    if ( NULL != obj )
    {
        s = kscreen_of(lv_obj_get_display(obj));
    }
    return s;
}

/**
 * @brief A reason in words.
 * @param why The reason.
 * @return Words for the log.
 */
static const char *frame_why_text(kscreen_geom_frame_why_t why)
{
    const char *text;

    switch ( why )
    {
        case KSCREEN_GEOM_FRAME_COPY: {
            text = "copied by the accelerator";
            break;
        }
        case KSCREEN_GEOM_FRAME_LAYER: {
            text = "drawn by LVGL: not into the unturned framebuffer";
            break;
        }
        case KSCREEN_GEOM_FRAME_STYLED: {
            text = "drawn by LVGL: styled or transformed, or the app may change its draw";
            break;
        }
        case KSCREEN_GEOM_FRAME_HOOKED: {
            text = "drawn by LVGL: a callback of the app's takes its DRAW_MAIN";
            break;
        }
        case KSCREEN_GEOM_FRAME_SIZE: {
            text = "drawn by LVGL: not its picture's size";
            break;
        }
        case KSCREEN_GEOM_FRAME_PART: {
            text = "drawn by LVGL: an area past the object or the buffer";
            break;
        }
        default: {
            text = "drawn by LVGL: LVGL was still drawing";
            break;
        }
    }
    return text;
}

/**
 * @brief Say a lasting reason when it changes. LVGL still drawing changes
 *        from one draw to the next; the counters say how often.
 * @param why The reason.
 */
static void frame_tell(kscreen_geom_frame_why_t why)
{
    /* The reason said last, as a number; UINT32_MAX before the first. */
    static uint32_t frame_said = UINT32_MAX;

    if ( (KSCREEN_GEOM_FRAME_BUSY != why) && ((uint32_t)why != frame_said) )
    {
        frame_said = (uint32_t)why;
        KLOG_D(TAG, "frame: %s", frame_why_text(why));
    }
}

/**
 * @brief The frame's drawing, for LV_EVENT_DRAW_MAIN before LVGL's own.
 *
 * In direct mode LVGL would only copy the picture's rows into the
 * framebuffer. When nothing else is drawing it, the accelerator copies them
 * and the event stops there; otherwise, or when the pass is not done, LVGL
 * draws the frame as before.
 *
 * @param e The event; its user data is the picture.
 */
static void frame_draw_cb(lv_event_t *e)
{
    /* Off for the rest of the boot once a pass is not done. */
    static bool off = false;
    lv_obj_t * const   obj   = lv_event_get_current_target_obj(e);
    lv_layer_t * const layer = lv_event_get_layer(e);
    /* cppcheck-suppress misra-c2012-11.5 ; LVGL hands the user data back as void * */
    const kscreen_pic_t * const pic = (const kscreen_pic_t *)lv_event_get_user_data(e);
    kode_status_t rc = KODE_DENIED;

    if ( (NULL != obj) && (NULL != layer) && (NULL != pic) && !off )
    {
        kscreen_geom_frame_t f;
        kscreen_geom_block_t from = { 0U, 0U, 0U, 0U };
        kscreen_geom_block_t at   = { 0U, 0U, 0U, 0U };
        lv_area_t            coords;
        kdrv_compose_pic_t   src;
        bool                 taken;

        lv_obj_get_coords(obj, &coords);
        f.direct = layer_direct(layer);
        f.plain  = frame_plain(obj, pic, layer, &taken);
        f.hooked = taken;
        f.idle   = f.direct && layers_idle(layer->display);
        f.pic_w  = (uint16_t)pic->buf.header.w;
        f.pic_h  = (uint16_t)pic->buf.header.h;
        f.obj    = geom_area(&coords);
        f.clip   = geom_area(&layer->_clip_area);
        f.buf    = geom_area(&layer->buf_area);

        kscreen_geom_frame_why_t const why = kscreen_geom_frame_judge(&f, &from, &at);

        frame_tell(why);
        if ( (KSCREEN_GEOM_FRAME_COPY == why) && pic_view(pic, &src) )
        {
            kdrv_compose_pic_t dst;
            kdrv_compose_frame_t *fr;

            (void)memset(&dst, 0, sizeof(dst));
            dst.px    = layer->draw_buf->data;
            dst.bytes = layer->draw_buf->data_size;
            dst.w     = (uint16_t)layer->draw_buf->header.w;
            dst.h     = (uint16_t)layer->draw_buf->header.h;
            dst.fmt   = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
            fr = compose_frame_begin(&dst);
            rc = KODE_NO_RESOURCES;
            if ( NULL != fr )
            {
                kdrv_compose_pass_t * const p = frame_add(fr, (uint8_t)KDRV_COMPOSE_PASS_COPY, at.x,
                                                          at.y, &src, &from);

                (void)kdrv_compose_pass_whole(p);
                rc = frame_run(fr);
            }
            /* Any answer but KODE_OK ends the copies for the boot. A pass that
             * never ended may still be writing the framebuffer LVGL now
             * draws. Any other refusal - the accelerator's, a full queue, a
             * timeout of half a second - would cost the same again at every
             * tile of every frame, and nothing says the next pass fares
             * better; a timed-out pass never runs, so there is nothing to
             * wait out either. */
            if ( KODE_IO_ERROR == rc )
            {
                off = true;
                KLOG_E(TAG, "frame: a copy never ended; LVGL draws frames from now on");
            }
            else if ( KODE_OK != rc )
            {
                off = true;
                KLOG_W(TAG, "frame: the accelerator answered %d; LVGL draws frames from now on",
                       (int)rc);
            }
            else
            {
                /* copied: LVGL's own drawing is skipped */
            }
        }
    }

    kscreen_t * const s = frame_screen(obj);

    if ( KODE_OK == rc )
    {
        lv_event_stop_processing(e);
    }
    if ( NULL != s )
    {
        if ( KODE_OK == rc )
        {
            s->frame_copied++;
        }
        else
        {
            s->frame_drawn++;
        }
    }
}

#endif /* CONFIG_KODE_COMPOSE */

/* cppcheck-suppress misra-c2012-8.7 ; the API an app composes with; no app is in this build */
lv_obj_t *kscreen_frame_create(lv_obj_t *parent, const kscreen_pic_t *pic)
{
    lv_obj_t *frame = NULL;

    if ( (NULL != parent) && (NULL != pic) )
    {
        frame = lv_image_create(parent);
    }
    if ( NULL != frame )
    {
        /* The picture is its own image, used where it lies: LVGL copies its
         * rows as it draws and keeps no copy of its own. */
        lv_image_set_src(frame, &pic->buf);
        /* cppcheck-suppress misra-c2012-11.8 ; LVGL keeps user data as void *; the callbacks only read the picture */
        (void)lv_obj_add_event_cb(frame, &frame_cover_cb, LV_EVENT_COVER_CHECK, (void *)pic);
#if defined(CONFIG_KODE_COMPOSE)
        /* Before LVGL's own handler, so a copy can stop it. */
        uint32_t const first = (uint32_t)LV_EVENT_DRAW_MAIN | (uint32_t)LV_EVENT_PREPROCESS;

        /* cppcheck-suppress [misra-c2012-10.5,misra-c2012-11.8] ; LVGL's PREPROCESS is a flag OR'ed into the code; the callback only reads the picture */
        (void)lv_obj_add_event_cb(frame, &frame_draw_cb, (lv_event_code_t)first, (void *)pic);
#endif
    }
    return frame;
}
