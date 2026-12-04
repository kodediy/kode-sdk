/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_compose.c
 * @brief The compositor: the stage's draw items through the pixel loops; and
 *        the fit of a stage on the glass.
 *
 * The walk (kstage_item.h) hands only items that lie inside the drawing
 * window, so their geometry turns into 16.16 here with no overflow and no
 * line walks further than twice the window.
 */
#include "kstage_compose.h"

#include <math.h>
#include <stddef.h>


#define HALF      0.5f                    /**< Half a pixel: rounds to nearest, and a pixel's centre. */
#define FX_SCALE  ((float)KSTAGE_FX_ONE)  /**< One pixel in 16.16, as a float factor. */
#define FX_LIMIT  (2.0f * KSTAGE_DRAW_LIMIT) /**< The largest magnitude converted to 16.16: a side across the whole window. */
#define FIT_SIDES 2U                      /**< A picture is centred: the room left over is shared by its two sides. */

_Static_assert(((int64_t)KSTAGE_DRAW_LIMIT * 2 * (int64_t)KSTAGE_FX_ONE) < (int64_t)INT32_MAX,
               "a side across the whole window is an int32_t in 16.16");
_Static_assert(((uint64_t)KSTAGE_SIDE_MAX * KSTAGE_FIT_ONE * KSTAGE_SIDE_MAX) < (uint64_t)UINT32_MAX,
               "a fit's products, a side times a scale of up to a side's sixteenths, stay in a uint32_t");

/**
 * @brief A stage coordinate in 16.16, rounded to nearest.
 * @param v A coordinate inside the drawing window, or a side across it; a
 *          value past FX_LIMIT, a NaN included, is never converted.
 * @return It in 16.16; 0 for a value past FX_LIMIT.
 */
static int32_t fx(float v)
{
    int32_t out = 0;

    if ( (v >= -FX_LIMIT) && (v <= FX_LIMIT) )
    {
        out = (int32_t)floorf((v * FX_SCALE) + HALF);
    }
    return out;
}

/**
 * @brief A box in 16.16.
 * @param b The box, inside the drawing window.
 * @return It in 16.16.
 */
static kstage_px_box_t fx_box(const kstage_box_t *b)
{
    kstage_px_box_t out;

    out.x = fx(b->x);
    out.y = fx(b->y);
    out.w = fx(b->w);
    out.h = fx(b->h);
    return out;
}

/**
 * @brief Draw a source into an item's box with the item's mirror, quarter
 *        turn, opacity and colour.
 * @param d    The picture.
 * @param src  The source; all of it is drawn.
 * @param item The item.
 */
static void blit_item(const kstage_px_dst_t *d, const kstage_px_src_t *src, const kstage_item_t *item)
{
    kstage_px_xform_t xf;

    xf.from.x  = 0;
    xf.from.y  = 0;
    xf.from.w  = (int32_t)src->w;
    xf.from.h  = (int32_t)src->h;
    xf.to      = fx_box(&item->box);
    xf.across  = item->across;
    xf.down    = item->down;
    xf.turns   = item->turns;
    xf.opacity = item->opacity;
    xf.rgb     = item->rgb;
    kstage_px_blit(d, src, &xf);
}

/**
 * @brief Draw a texture item: the background's, a sprite's or a label's.
 * @param d    The picture.
 * @param tex  The table.
 * @param item The item.
 */
static void draw_texture(const kstage_px_dst_t *d, const kstage_tex_table_t *tex,
                         const kstage_item_t *item)
{
    const kstage_tex_t *const t = kstage_tex_get(tex, item->tex);

    if ( NULL != t )
    {
        kstage_px_src_t src;

        src.px     = t->pixels;
        src.w      = t->w;
        src.h      = t->h;
        src.stride = t->w;
        src.fmt    = t->fmt;
        blit_item(d, &src, item);
    }
}

/**
 * @brief Draw a canvas: its owner's pixels into its box, under the owner's lock.
 * @param d    The picture.
 * @param s    The stage.
 * @param item The item.
 */
static void draw_canvas(const kstage_px_dst_t *d, const kstage_t *s, const kstage_item_t *item)
{
    const kstage_node_t *const n = kstage_node_get(s, item->node);

    if ( (NULL != n) && (NULL != n->canvas.px) )
    {
        const kstage_canvas_t *const c = &n->canvas;
        kstage_px_src_t              src;

        src.px     = c->px;
        src.w      = c->w;
        src.h      = c->h;
        src.stride = c->stride;
        src.fmt    = KSTAGE_FMT_RGB565;
        if ( NULL != c->lock )
        {
            c->lock(c->ctx, true);
        }
        blit_item(d, &src, item);
        if ( NULL != c->lock )
        {
            c->lock(c->ctx, false);
        }
    }
}

/**
 * @brief Draw a circle: the circle, or the ellipse, its box holds.
 * @param d    The picture.
 * @param item The item.
 */
static void draw_circle(const kstage_px_dst_t *d, const kstage_item_t *item)
{
    float const rx = item->box.w * HALF;
    float const ry = item->box.h * HALF;

    kstage_px_ellipse(d, fx(item->box.x + rx), fx(item->box.y + ry), fx(rx), fx(ry), item->rgb,
                      item->opacity);
}

/**
 * @brief Draw one item.
 * @param d    The picture.
 * @param s    The stage.
 * @param tex  The table.
 * @param item The item.
 */
static void draw_item(const kstage_px_dst_t *d, const kstage_t *s, const kstage_tex_table_t *tex,
                      const kstage_item_t *item)
{
    kstage_px_box_t const box = fx_box(&item->box);

    switch ( item->kind )
    {
        case KSTAGE_ITEM_FILL:
            kstage_px_fill(d, &box, item->rgb, item->opacity);
            break;
        case KSTAGE_ITEM_TEX:
            draw_texture(d, tex, item);
            break;
        case KSTAGE_ITEM_CANVAS:
            draw_canvas(d, s, item);
            break;
        case KSTAGE_ITEM_CIRCLE:
            draw_circle(d, item);
            break;
        default:
            kstage_px_line(d, fx(item->ends.x0), fx(item->ends.y0), fx(item->ends.x1),
                           fx(item->ends.y1), item->rgb, item->opacity);
            break;
    }
}

kode_status_t kstage_compose(kstage_t *s, const kstage_tex_table_t *tex, const kstage_px_dst_t *dst)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && (NULL != tex) && (NULL != dst) && (NULL != dst->px) && (dst->w == s->w) &&
         (dst->h == s->h) && (dst->stride >= dst->w) )
    {
        kstage_px_dst_t d    = *dst;
        uint32_t        at   = KSTAGE_ITEM_START;
        kstage_item_t   item;

        d.clip.x = 0;
        d.clip.y = 0;
        d.clip.w = (int32_t)s->w;
        d.clip.h = (int32_t)s->h;
        while ( kstage_item_next(s, tex, &at, &item) )
        {
            draw_item(&d, s, tex, &item);
        }
        kstage_changed_clear(s);
        st = KODE_OK;
    }
    return st;
}

/**
 * @brief Whether a side is one kstage_fit() takes.
 * @param v The side in pixels.
 * @return true for 1 to KSTAGE_SIDE_MAX.
 */
static bool fit_side_ok(uint32_t v)
{
    return (0U != v) && (KSTAGE_SIDE_MAX >= v);
}

kode_status_t kstage_fit(uint32_t stage_w, uint32_t stage_h, uint32_t glass_w, uint32_t glass_h,
                         kstage_fit_t *fit)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != fit) && fit_side_ok(stage_w) && fit_side_ok(stage_h) && fit_side_ok(glass_w) &&
         fit_side_ok(glass_h) )
    {
        uint32_t       k     = (glass_w * KSTAGE_FIT_ONE) / stage_w;
        uint32_t const k_row = (glass_h * KSTAGE_FIT_ONE) / stage_h;

        if ( k_row < k )
        {
            k = k_row;
        }
        if ( 0U != k )
        {
            fit->scale = k;
            fit->w     = (stage_w * k) / KSTAGE_FIT_ONE;
            fit->h     = (stage_h * k) / KSTAGE_FIT_ONE;
            uint32_t const room_x = (glass_w - fit->w) / FIT_SIDES;
            uint32_t const room_y = (glass_h - fit->h) / FIT_SIDES;

            fit->x = (int32_t)room_x;
            fit->y = (int32_t)room_y;
            st         = KODE_OK;
        }
    }
    return st;
}

bool kstage_to_stage(const kstage_fit_t *fit, int32_t glass_x, int32_t glass_y, float *x, float *y)
{
    bool on = false;

    if ( (NULL != fit) && (NULL != x) && (NULL != y) && (0U != fit->scale) )
    {
        int64_t const dx = (int64_t)glass_x - fit->x;
        int64_t const dy = (int64_t)glass_y - fit->y;

        if ( (0 <= dx) && (dx < (int64_t)fit->w) && (0 <= dy) && (dy < (int64_t)fit->h) )
        {
            float const per = (float)KSTAGE_FIT_ONE / (float)fit->scale;

            *x = ((float)dx + HALF) * per;
            *y = ((float)dy + HALF) * per;
            on = true;
        }
    }
    return on;
}
