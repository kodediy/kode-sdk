/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_compose.c
 * @brief The compositor: background, then every shown node in draw order,
 *        through the pixel loops; and the fit of a stage on the glass.
 *
 * Node geometry comes from kstage_node.c in stage pixels as float and is
 * turned into 16.16 here, only once it is known to lie inside the drawing
 * window, so no conversion overflows and no line walks further than twice
 * the window.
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
 * @brief Whether a coordinate lies inside the drawing window.
 * @param v The coordinate.
 * @return true from -KSTAGE_DRAW_LIMIT to KSTAGE_DRAW_LIMIT; false for a NaN.
 */
static bool within(float v)
{
    return (v >= -KSTAGE_DRAW_LIMIT) && (v <= KSTAGE_DRAW_LIMIT);
}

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
 * @brief Whether a float is a number that is not infinite.
 * @param v The value.
 * @return true for a finite value.
 */
static bool is_finite_edge(float v)
{
    return 0 != isfinite(v);
}

/**
 * @brief Whether a box covers something and lies wholly inside the drawing window.
 * @param b The box.
 * @return true for a box of some area inside the window.
 */
static bool box_drawable(const kstage_box_t *b)
{
    return (0.0f < b->w) && (0.0f < b->h) && within(b->x) && within(b->y) &&
           within(b->x + b->w) && within(b->y + b->h);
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
 * @brief Draw a source into a node's box with the node's mirror, turn,
 *        opacity and colour.
 * @param d   The picture.
 * @param src The source; all of it is drawn.
 * @param n   The node.
 * @param b   Its box, drawable.
 */
static void blit_node(const kstage_px_dst_t *d, const kstage_px_src_t *src, const kstage_node_t *n,
                      const kstage_box_t *b)
{
    kstage_px_xform_t xf;

    xf.from.x  = 0;
    xf.from.y  = 0;
    xf.from.w  = (int32_t)src->w;
    xf.from.h  = (int32_t)src->h;
    xf.to      = fx_box(b);
    xf.across  = n->across;
    xf.down    = n->down;
    xf.turns   = kstage_quarters(n->turn);
    xf.opacity = n->opacity;
    xf.rgb     = n->rgb;
    kstage_px_blit(d, src, &xf);
}

/**
 * @brief Draw a sprite or a label: its texture into its box.
 * @param d   The picture.
 * @param tex The table.
 * @param n   The node.
 * @param b   Its box.
 */
static void draw_texture(const kstage_px_dst_t *d, const kstage_tex_table_t *tex,
                         const kstage_node_t *n, const kstage_box_t *b)
{
    const kstage_tex_t *const t = kstage_tex_get(tex, n->tex);

    if ( (NULL != t) && box_drawable(b) )
    {
        kstage_px_src_t src;

        src.px     = t->pixels;
        src.w      = t->w;
        src.h      = t->h;
        src.stride = t->w;
        src.fmt    = t->fmt;
        blit_node(d, &src, n, b);
    }
}

/**
 * @brief Draw a canvas: its owner's pixels into its box, under the owner's lock.
 * @param d The picture.
 * @param n The node.
 * @param b Its box.
 */
static void draw_canvas(const kstage_px_dst_t *d, const kstage_node_t *n, const kstage_box_t *b)
{
    const kstage_canvas_t *const c = &n->canvas;

    if ( (NULL != c->px) && box_drawable(b) )
    {
        kstage_px_src_t src;

        src.px     = c->px;
        src.w      = c->w;
        src.h      = c->h;
        src.stride = c->stride;
        src.fmt    = KSTAGE_FMT_RGB565;
        if ( NULL != c->lock )
        {
            c->lock(c->ctx, true);
        }
        blit_node(d, &src, n, b);
        if ( NULL != c->lock )
        {
            c->lock(c->ctx, false);
        }
    }
}

/**
 * @brief Draw a rectangle, cut to the drawing window first. A box whose
 *        edges overflowed to no number or to an infinity draws nothing.
 * @param d The picture.
 * @param n The node.
 * @param b Its box.
 */
static void draw_rect(const kstage_px_dst_t *d, const kstage_node_t *n, const kstage_box_t *b)
{
    float const right  = b->x + b->w;
    float const bottom = b->y + b->h;
    float const x0     = fmaxf(b->x, -KSTAGE_DRAW_LIMIT);
    float const y0     = fmaxf(b->y, -KSTAGE_DRAW_LIMIT);
    float const x1     = fminf(right, KSTAGE_DRAW_LIMIT);
    float const y1     = fminf(bottom, KSTAGE_DRAW_LIMIT);

    if ( is_finite_edge(b->x) && is_finite_edge(b->y) && is_finite_edge(right) &&
         is_finite_edge(bottom) &&
         (0.0f < b->w) && (0.0f < b->h) && (x0 < x1) && (y0 < y1) )
    {
        kstage_px_box_t box;

        box.x = fx(x0);
        box.y = fx(y0);
        box.w = fx(x1 - x0);
        box.h = fx(y1 - y0);
        kstage_px_fill(d, &box, n->rgb, n->opacity);
    }
}

/**
 * @brief Draw a circle: the circle its box holds.
 * @param d The picture.
 * @param n The node.
 * @param b Its box.
 */
static void draw_circle(const kstage_px_dst_t *d, const kstage_node_t *n, const kstage_box_t *b)
{
    if ( box_drawable(b) )
    {
        float const r = b->w * HALF;

        kstage_px_circle(d, fx(b->x + r), fx(b->y + r), fx(r), n->rgb, n->opacity);
    }
}

/**
 * @brief Draw a line between its two ends.
 * @param d  The picture.
 * @param s  The stage.
 * @param id The line's handle.
 * @param n  The line.
 */
static void draw_line(const kstage_px_dst_t *d, const kstage_t *s, uint32_t id, const kstage_node_t *n)
{
    kstage_ends_t e;

    if ( (KODE_OK == kstage_node_ends(s, id, &e)) && within(e.x0) && within(e.y0) && within(e.x1) &&
         within(e.y1) )
    {
        kstage_px_line(d, fx(e.x0), fx(e.y0), fx(e.x1), fx(e.y1), n->rgb, n->opacity);
    }
}

/**
 * @brief Draw one node, when shown and of some opacity.
 * @param d   The picture.
 * @param s   The stage.
 * @param tex The table.
 * @param id  The node's handle.
 */
static void draw_node(const kstage_px_dst_t *d, const kstage_t *s, const kstage_tex_table_t *tex,
                      uint32_t id)
{
    const kstage_node_t *const n = kstage_node_get(s, id);
    kstage_box_t               b;

    if ( (NULL != n) && (0U != n->opacity) && kstage_node_shown(s, id) &&
         (KODE_OK == kstage_node_box(s, id, &b)) )
    {
        switch ( n->kind )
        {
            case KSTAGE_NODE_SPRITE:
            case KSTAGE_NODE_LABEL:
                draw_texture(d, tex, n, &b);
                break;
            case KSTAGE_NODE_CANVAS:
                draw_canvas(d, n, &b);
                break;
            case KSTAGE_NODE_RECT:
                draw_rect(d, n, &b);
                break;
            case KSTAGE_NODE_CIRCLE:
                draw_circle(d, n, &b);
                break;
            case KSTAGE_NODE_LINE:
                draw_line(d, s, id, n);
                break;
            default:
                /* A group draws nothing. */
                break;
        }
    }
}

/**
 * @brief Paint the background: its colour, then its texture at the top-left corner.
 * @param d   The picture.
 * @param s   The stage.
 * @param tex The table.
 */
static void draw_background(const kstage_px_dst_t *d, const kstage_t *s, const kstage_tex_table_t *tex)
{
    kstage_px_box_t           whole;
    const kstage_tex_t *const t = kstage_tex_get(tex, s->bg_tex);

    whole.x = 0;
    whole.y = 0;
    whole.w = (int32_t)s->w * KSTAGE_FX_ONE;
    whole.h = (int32_t)s->h * KSTAGE_FX_ONE;
    kstage_px_fill(d, &whole, s->bg_rgb, (uint8_t)KSTAGE_OPAQUE);
    if ( NULL != t )
    {
        kstage_px_src_t   src;
        kstage_px_xform_t xf;

        src.px      = t->pixels;
        src.w       = t->w;
        src.h       = t->h;
        src.stride  = t->w;
        src.fmt     = t->fmt;
        xf.from.x   = 0;
        xf.from.y   = 0;
        xf.from.w   = (int32_t)t->w;
        xf.from.h   = (int32_t)t->h;
        xf.to.x     = 0;
        xf.to.y     = 0;
        xf.to.w     = (int32_t)t->w * KSTAGE_FX_ONE;
        xf.to.h     = (int32_t)t->h * KSTAGE_FX_ONE;
        xf.across   = false;
        xf.down     = false;
        xf.turns    = 0U;
        xf.opacity  = (uint8_t)KSTAGE_OPAQUE;
        xf.rgb      = s->bg_rgb;
        kstage_px_blit(d, &src, &xf);
    }
}

kode_status_t kstage_compose(kstage_t *s, const kstage_tex_table_t *tex, const kstage_px_dst_t *dst)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && (NULL != tex) && (NULL != dst) && (NULL != dst->px) && (dst->w == s->w) &&
         (dst->h == s->h) && (dst->stride >= dst->w) )
    {
        kstage_px_dst_t d = *dst;

        d.clip.x = 0;
        d.clip.y = 0;
        d.clip.w = (int32_t)s->w;
        d.clip.h = (int32_t)s->h;
        draw_background(&d, s, tex);
        for ( uint32_t i = 0U; i < kstage_count(s); i++ )
        {
            draw_node(&d, s, tex, kstage_node_at(s, i));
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
