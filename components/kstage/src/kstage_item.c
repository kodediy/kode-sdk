/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_item.c
 * @brief The walk of a stage into draw items: order, what shows, boxes and clipping.
 *
 * The cursor counts the background's two layers, then the draw order: step
 * WALK_BG_FILL is the colour, WALK_BG_TEX the texture, and step
 * WALK_NODES + i the i-th node from the back. A stage that paints no
 * background gives no item at the first two steps.
 */
#include "kstage_item.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "kstage_num.h"

#define WALK_BG_FILL   0U   /**< The cursor's step for the background's colour. */
#define WALK_BG_TEX    1U   /**< Its step for the background's texture. */
#define WALK_NODES     2U   /**< Its step for the back-most node. */
#define ITEM_SCALE_ONE 1.0f /**< The background's scales: its own size. */
#define ITEM_RADII     2    /**< A circle's landing spans its radius on each side of its centre. */
#define ITEM_ENDS_PX   1    /**< A line's landing holds the pixels of both its ends: its span plus one. */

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
 * @brief The first whole pixel whose centre lies at or past an edge.
 * @param v The edge, inside the drawing window.
 * @return ceil(v - 1/2).
 */
static int32_t first_px(float v)
{
    return (int32_t)ceilf(v - KSTAGE_HALF);
}

/**
 * @brief A side in whole pixels, rounded to nearest.
 * @param v The side, inside the drawing window's width.
 * @return It, 0 or more.
 */
static int32_t side_px(float v)
{
    int32_t n = 0;

    if ( v > 0.0f )
    {
        n = (int32_t)floorf(v + KSTAGE_HALF);
    }
    return n;
}

/**
 * @brief A box in whole pixels.
 * @param b   The box, inside the drawing window.
 * @param out Receives it.
 */
static void whole(const kstage_box_t *b, kstage_px_rect_t *out)
{
    out->x = first_px(b->x);
    out->y = first_px(b->y);
    out->w = side_px(b->w);
    out->h = side_px(b->h);
}

/**
 * @brief Cut a rectangle of whole pixels to another.
 * @param r  The rectangle, of some area; cut in place when something of it is left.
 * @param by What it is cut to.
 * @return false when nothing of it lies inside @p by; @p r is then left as it was.
 */
static bool clip_rect_cut(kstage_px_rect_t *r, const kstage_px_rect_t *by)
{
    int64_t x0 = r->x;
    int64_t y0 = r->y;
    int64_t x1 = (int64_t)r->x + r->w;
    int64_t y1 = (int64_t)r->y + r->h;
    bool    ok = false;

    if ( (int64_t)by->x > x0 )
    {
        x0 = by->x;
    }
    if ( (int64_t)by->y > y0 )
    {
        y0 = by->y;
    }
    if ( ((int64_t)by->x + by->w) < x1 )
    {
        x1 = (int64_t)by->x + by->w;
    }
    if ( ((int64_t)by->y + by->h) < y1 )
    {
        y1 = (int64_t)by->y + by->h;
    }
    ok = (x0 < x1) && (y0 < y1);
    if ( ok )
    {
        r->x = (int32_t)x0;
        r->y = (int32_t)y0;
        r->w = (int32_t)(x1 - x0);
        r->h = (int32_t)(y1 - y0);
    }
    return ok;
}

/**
 * @brief Cut an item's landing to the stage.
 * @param s    The stage.
 * @param item The item, its @c to set; its @c clip is set.
 * @return false when nothing of it lies on the stage.
 */
static bool clip_to_stage(const kstage_t *s, kstage_item_t *item)
{
    kstage_px_rect_t stage;
    bool             ok = (0 < item->to.w) && (0 < item->to.h);

    stage.x    = 0;
    stage.y    = 0;
    stage.w    = (int32_t)s->w;
    stage.h    = (int32_t)s->h;
    item->clip = item->to;
    if ( ok )
    {
        ok = clip_rect_cut(&item->clip, &stage);
    }
    return ok;
}

/**
 * @brief Cut an item's clip to one clipping group's box: its size from its
 *        position on the stage, unscaled, in whole pixels as a rectangle's.
 *
 * Finding the group's position walks its ancestors, so the cost is the
 * group's depth, bounded by KSTAGE_NODES_MAX; clip_to_groups() pays it once
 * for each clipping group above the item.
 * @param s    The stage.
 * @param id   The group's handle.
 * @param g    The group.
 * @param item The item, clipped; its @c clip is cut.
 * @return false when nothing of it lies inside the box, or the box's edges are no number.
 */
static bool clip_to_group(const kstage_t *s, uint32_t id, const kstage_node_t *g, kstage_item_t *item)
{
    kstage_box_t at;
    bool         ok = (KODE_OK == kstage_node_box(s, id, &at));

    /* A group's box covers nothing and sits at its position on the stage. */
    if ( ok )
    {
        float const right  = at.x + g->w;
        float const bottom = at.y + g->h;

        ok = kstage_is_number(at.x) && kstage_is_number(at.y) && kstage_is_number(right) &&
             kstage_is_number(bottom);
        if ( ok )
        {
            kstage_box_t     b;
            kstage_px_rect_t px;

            b.x = fmaxf(at.x, -KSTAGE_DRAW_LIMIT);
            b.y = fmaxf(at.y, -KSTAGE_DRAW_LIMIT);
            b.w = fminf(right, KSTAGE_DRAW_LIMIT) - b.x;
            b.h = fminf(bottom, KSTAGE_DRAW_LIMIT) - b.y;
            ok  = (0.0f < b.w) && (0.0f < b.h);
            if ( ok )
            {
                whole(&b, &px);
                ok = (0 < px.w) && (0 < px.h);
            }
            if ( ok )
            {
                ok = clip_rect_cut(&item->clip, &px);
            }
        }
    }
    return ok;
}

/**
 * @brief Cut an item's clip to the box of every clipping group above its node.
 * @param s    The stage.
 * @param n    The item's node.
 * @param item The item, clipped to the stage; its @c clip is cut.
 * @return false when a clip cuts it to nothing.
 */
static bool clip_to_groups(const kstage_t *s, const kstage_node_t *n, kstage_item_t *item)
{
    uint32_t p    = n->parent;
    uint32_t step = 0U;
    bool     ok   = true;

    while ( ok && (KSTAGE_NODE_NONE != p) && (step < KSTAGE_NODES_MAX) )
    {
        const kstage_node_t *const g = kstage_node_get(s, p);

        step++;
        if ( NULL == g )
        {
            p = KSTAGE_NODE_NONE;
        }
        else
        {
            if ( g->clip )
            {
                ok = clip_to_group(s, p, g, item);
            }
            p = g->parent;
        }
    }
    return ok;
}

/**
 * @brief Set whether a texture or a canvas is drawn plain, and the source pixels it reads.
 * @param item The item, clipped, its source's size set.
 */
static void item_source_set(kstage_item_t *item)
{
    item->plain = !item->free && (KSTAGE_TURN_0 == item->turns) && !item->across && !item->down &&
                  ((uint32_t)item->to.w == item->src_w) && ((uint32_t)item->to.h == item->src_h);
    if ( item->plain )
    {
        item->from.x = (int32_t)item->src_x + (item->clip.x - item->to.x);
        item->from.y = (int32_t)item->src_y + (item->clip.y - item->to.y);
        item->from.w = item->clip.w;
        item->from.h = item->clip.h;
    }
    else
    {
        item->from.x = (int32_t)item->src_x;
        item->from.y = (int32_t)item->src_y;
        item->from.w = (int32_t)item->src_w;
        item->from.h = (int32_t)item->src_h;
    }
}

/**
 * @brief Whether an angle is no quarter turn.
 * @param deg Degrees, finite.
 * @return true when a quarter turn would not draw it.
 */
static bool is_free(float deg)
{
    return 0.0f != fmodf(deg, KSTAGE_QUARTER_DEG);
}

/**
 * @brief Land a texture stretched by its two scales and turned by its own
 *        angle: its turned bounding box, about the box's centre.
 * @param item The item, its box, source and angle set.
 * @param n    The node.
 * @return false when the turned box leaves the window.
 */
static bool land_free(kstage_item_t *item, const kstage_node_t *n)
{
    uint32_t bw = 0U;
    uint32_t bh = 0U;
    bool     ok = kstage_px_turned_size(item->src_w, item->src_h, n->turn, n->sx, n->sy, &bw, &bh);

    if ( ok )
    {
        float const  cx = item->box.x + (item->box.w * KSTAGE_HALF);
        float const  cy = item->box.y + (item->box.h * KSTAGE_HALF);
        kstage_box_t b;

        b.x = cx - ((float)bw * KSTAGE_HALF);
        b.y = cy - ((float)bh * KSTAGE_HALF);
        b.w = (float)bw;
        b.h = (float)bh;
        ok  = box_drawable(&b);
        if ( ok )
        {
            item->to.x = first_px(b.x);
            item->to.y = first_px(b.y);
            item->to.w = (int32_t)bw;
            item->to.h = (int32_t)bh;
        }
    }
    return ok;
}

/**
 * @brief A rectangle's corners where it lands: its radius times its smaller
 *        scale, rounded, clamped to half the shorter side of its landing.
 * @param item The item, its @c to set; its @c radius is set.
 * @param n    The node.
 */
static void rect_radius(kstage_item_t *item, const kstage_node_t *n)
{
    int32_t     shorter = item->to.w;
    float const scaled  = n->r * fminf(n->sx, n->sy);
    int32_t     limit   = 0;
    int32_t     r       = 0;

    if ( item->to.h < shorter )
    {
        shorter = item->to.h;
    }
    limit = shorter / KSTAGE_CORNER_HALVES;
    /* Compared before it is made whole: a radius far past the landing stays a number. */
    if ( scaled >= (float)limit )
    {
        r = limit;
    }
    else
    {
        r = side_px(scaled);
    }
    item->radius = (uint32_t)r;
}

/**
 * @brief A rectangle: its box cut to the drawing window, its corners' radius set.
 * @param item The item, its box set; the box is cut.
 * @param n    The node.
 * @return false for a box with no area once cut, or edges that are no number.
 */
static bool rect_item(kstage_item_t *item, const kstage_node_t *n)
{
    kstage_box_t *const b      = &item->box;
    float const         right  = b->x + b->w;
    float const         bottom = b->y + b->h;
    float const         x0     = fmaxf(b->x, -KSTAGE_DRAW_LIMIT);
    float const         y0     = fmaxf(b->y, -KSTAGE_DRAW_LIMIT);
    float const         x1     = fminf(right, KSTAGE_DRAW_LIMIT);
    float const         y1     = fminf(bottom, KSTAGE_DRAW_LIMIT);
    bool const          ok     = kstage_is_number(b->x) && kstage_is_number(b->y) &&
                                 kstage_is_number(right) && kstage_is_number(bottom) &&
                                 (0.0f < b->w) && (0.0f < b->h) && (x0 < x1) && (y0 < y1);

    if ( ok )
    {
        b->x = x0;
        b->y = y0;
        b->w = x1 - x0;
        b->h = y1 - y0;
        whole(b, &item->to);
        item->kind = KSTAGE_ITEM_FILL;
        rect_radius(item, n);
    }
    return ok;
}

/**
 * @brief A sprite or a label: a sprite's frame of its texture, or a label's held mask, into its box.
 * @param item The item, its box set.
 * @param n    The node.
 * @param tex  The table.
 * @return false with neither texture nor mask, a cut that does not divide
 *         the texture, or a box outside the window.
 */
static bool tex_item(kstage_item_t *item, const kstage_node_t *n, const kstage_tex_table_t *tex)
{
    const kstage_tex_t *const t     = kstage_tex_get(tex, n->tex);
    bool const                held  = (NULL != n->mask.a8);
    kstage_px_rect_t          frame = { 0, 0, 0, 0 };
    bool                      ok    = held;

    if ( !held )
    {
        ok = kstage_node_frame_rect(n, t, &frame);
    }

    if ( ok )
    {
        ok = box_drawable(&item->box);
    }
    if ( ok )
    {
        item->kind = KSTAGE_ITEM_TEX;
        if ( held )
        {
            /* A label's held mask: no texture, its view and its generation instead. */
            item->tex      = KSTAGE_TEX_NONE;
            item->mask     = n->mask;
            item->mask_gen = n->mask_gen;
            item->fmt      = KSTAGE_FMT_A8;
            item->src_w    = n->mask.w;
            item->src_h    = n->mask.h;
        }
        else
        {
            item->tex   = n->tex;
            item->fmt   = t->fmt;
            item->src_x = (uint32_t)frame.x;
            item->src_y = (uint32_t)frame.y;
            item->src_w = (uint32_t)frame.w;
            item->src_h = (uint32_t)frame.h;
        }
        item->free = is_free(n->turn);
        if ( item->free )
        {
            ok = land_free(item, n);
        }
        else
        {
            whole(&item->box, &item->to);
        }
    }
    return ok;
}

/**
 * @brief A canvas: its owner's pixels into its box, at the nearest quarter turn.
 * @param item The item, its box set.
 * @param n    The node.
 * @return false with no pixels or a box outside the window.
 */
static bool canvas_item(kstage_item_t *item, const kstage_node_t *n)
{
    bool const ok = (NULL != n->canvas.px) && box_drawable(&item->box);

    if ( ok )
    {
        item->kind  = KSTAGE_ITEM_CANVAS;
        item->fmt   = n->canvas.fmt;
        item->src_w = n->canvas.w;
        item->src_h = n->canvas.h;
        whole(&item->box, &item->to);
    }
    return ok;
}

/**
 * @brief A circle, or the ellipse its two scales make of it: twice each
 *        radius rounded up, about the pixel corner nearest its centre.
 * @param item The item, its box set.
 * @return false for a box outside the window or no radius.
 */
static bool circle_item(kstage_item_t *item)
{
    bool const ok = box_drawable(&item->box);

    if ( ok )
    {
        float const   rx = item->box.w * KSTAGE_HALF;
        float const   ry = item->box.h * KSTAGE_HALF;
        int32_t const nx = (int32_t)ceilf(rx);
        int32_t const ny = (int32_t)ceilf(ry);
        int32_t const cx = (int32_t)floorf((item->box.x + rx) + KSTAGE_HALF);
        int32_t const cy = (int32_t)floorf((item->box.y + ry) + KSTAGE_HALF);

        item->kind = KSTAGE_ITEM_CIRCLE;
        item->to.x = cx - nx;
        item->to.y = cy - ny;
        item->to.w = nx * ITEM_RADII;
        item->to.h = ny * ITEM_RADII;
    }
    return ok;
}

/**
 * @brief A line: the pixels from the one that holds one end to the one that holds the other.
 * @param item The item.
 * @param s    The stage.
 * @return false for a line of no length or an end outside the window.
 */
static bool line_item(kstage_item_t *item, const kstage_t *s)
{
    kstage_ends_t *const e  = &item->ends;
    bool                 ok = false;

    if ( KODE_OK == kstage_node_ends(s, item->node, e) )
    {
        ok = within(e->x0) && within(e->y0) && within(e->x1) && within(e->y1) &&
             ((e->x0 != e->x1) || (e->y0 != e->y1));
    }
    if ( ok )
    {
        int32_t const x0 = (int32_t)floorf(fminf(e->x0, e->x1));
        int32_t const y0 = (int32_t)floorf(fminf(e->y0, e->y1));
        int32_t const x1 = (int32_t)floorf(fmaxf(e->x0, e->x1));
        int32_t const y1 = (int32_t)floorf(fmaxf(e->y0, e->y1));

        item->kind = KSTAGE_ITEM_LINE;
        item->to.x = x0;
        item->to.y = y0;
        item->to.w = (x1 - x0) + ITEM_ENDS_PX;
        item->to.h = (y1 - y0) + ITEM_ENDS_PX;
    }
    return ok;
}

/**
 * @brief The item of the i-th node from the back, when it draws.
 * @param s     The stage.
 * @param tex   The table.
 * @param i     The node's place in the draw order, below kstage_count().
 * @param clear true to take a node at opacity 0 as if it drew: a touch's view.
 * @param item  Receives the item.
 * @return true when the node draws something on the stage, or would but for
 *         its opacity of 0 when @p clear.
 */
static bool node_item(const kstage_t *s, const kstage_tex_table_t *tex, uint32_t i, bool clear,
                      kstage_item_t *item)
{
    uint32_t const             id = kstage_node_at(s, i);
    const kstage_node_t *const n  = kstage_node_get(s, id);
    bool                       ok = (NULL != n) && (KSTAGE_NODE_GROUP != n->kind) && kstage_node_shown(s, id);

    if ( ok && !clear )
    {
        ok = (0U != n->opacity);
    }

    if ( ok )
    {
        ok = (KODE_OK == kstage_node_box(s, id, &item->box));
    }
    if ( ok )
    {
        item->node    = id;
        item->place   = s->order[i];
        item->deg     = n->turn;
        item->sx      = n->sx;
        item->sy      = n->sy;
        item->turns   = kstage_quarters(n->turn);
        item->across  = n->across;
        item->down    = n->down;
        item->opacity = n->opacity;
        item->rgb     = n->rgb;
        switch ( n->kind )
        {
            case KSTAGE_NODE_RECT:
                ok = rect_item(item, n);
                break;
            case KSTAGE_NODE_SPRITE:
            case KSTAGE_NODE_LABEL:
                ok = tex_item(item, n, tex);
                break;
            case KSTAGE_NODE_CANVAS:
                ok = canvas_item(item, n);
                break;
            case KSTAGE_NODE_CIRCLE:
                ok = circle_item(item);
                break;
            default:
                ok = line_item(item, s);
                break;
        }
    }
    if ( ok )
    {
        ok = clip_to_stage(s, item);
    }
    if ( ok )
    {
        ok = clip_to_groups(s, n, item);
    }
    if ( ok && ((KSTAGE_ITEM_TEX == item->kind) || (KSTAGE_ITEM_CANVAS == item->kind)) )
    {
        item_source_set(item);
    }
    return ok;
}

/**
 * @brief The background's colour over the whole stage.
 * @param s    The stage.
 * @param item Receives the item.
 */
static void bg_fill(const kstage_t *s, kstage_item_t *item)
{
    item->kind  = KSTAGE_ITEM_FILL;
    item->box.w = (float)s->w;
    item->box.h = (float)s->h;
    item->to.w  = (int32_t)s->w;
    item->to.h  = (int32_t)s->h;
    item->clip  = item->to;
    item->rgb   = s->bg_rgb;
}

/**
 * @brief The background's texture in the middle of the stage, at its own
 *        size: a picture of the stage's size covers it, a smaller one shows
 *        the colour around it, a larger one is cut by the stage's edges. A
 *        side that differs by an odd count leaves the extra pixel after it.
 * @param s    The stage.
 * @param tex  The table.
 * @param item Receives the item.
 * @return false when the stage has none.
 */
static bool bg_tex(const kstage_t *s, const kstage_tex_table_t *tex, kstage_item_t *item)
{
    const kstage_tex_t *const t  = kstage_tex_get(tex, s->bg_tex);
    bool                      ok = (NULL != t);

    if ( ok )
    {
        item->kind  = KSTAGE_ITEM_TEX;
        item->tex   = s->bg_tex;
        item->fmt   = t->fmt;
        item->src_w = t->w;
        item->src_h = t->h;
        item->box.x = floorf(((float)s->w - (float)t->w) * KSTAGE_HALF);
        item->box.y = floorf(((float)s->h - (float)t->h) * KSTAGE_HALF);
        item->box.w = (float)t->w;
        item->box.h = (float)t->h;
        item->to.x  = (int32_t)item->box.x;
        item->to.y  = (int32_t)item->box.y;
        item->to.w  = (int32_t)t->w;
        item->to.h  = (int32_t)t->h;
        item->rgb   = s->bg_rgb;
        ok          = clip_to_stage(s, item);
    }
    if ( ok )
    {
        item_source_set(item);
    }
    return ok;
}

bool kstage_item_next(const kstage_t *s, const kstage_tex_table_t *tex, uint32_t *at,
                      kstage_item_t *item)
{
    bool found = false;

    if ( (NULL != s) && (NULL != tex) && (NULL != at) && (NULL != item) )
    {
        bool more = true;

        while ( more && !found )
        {
            uint32_t const step = *at;

            (void)memset(item, 0, sizeof(*item));
            item->node    = KSTAGE_NODE_NONE;
            item->place   = KSTAGE_ITEM_BG_PLACE;
            item->opacity = (uint8_t)KSTAGE_OPAQUE;
            item->sx      = ITEM_SCALE_ONE;
            item->sy      = ITEM_SCALE_ONE;
            if ( WALK_BG_FILL == step )
            {
                if ( s->bg_shown )
                {
                    bg_fill(s, item);
                    found = true;
                }
            }
            else if ( WALK_BG_TEX == step )
            {
                if ( s->bg_shown )
                {
                    found = bg_tex(s, tex, item);
                }
            }
            else if ( (step - WALK_NODES) < kstage_count(s) )
            {
                found = node_item(s, tex, step - WALK_NODES, false, item);
            }
            else
            {
                more = false;
            }
            if ( more )
            {
                *at = step + 1U;
            }
        }
    }
    return found;
}

/**
 * @brief Whether a stage point lies in a rectangle of whole pixels.
 * @param r The rectangle.
 * @param x Column on the stage.
 * @param y Row on the stage.
 * @return true when the pixel that holds the point is one of the rectangle's.
 */
static bool rect_holds(const kstage_px_rect_t *r, float x, float y)
{
    int32_t const right  = r->x + r->w;
    int32_t const bottom = r->y + r->h;

    return (x >= (float)r->x) && (x < (float)right) && (y >= (float)r->y) && (y < (float)bottom);
}

uint32_t kstage_hit(const kstage_t *s, const kstage_tex_table_t *tex, float x, float y)
{
    uint32_t found = KSTAGE_NODE_NONE;

    /* A comparison with a NaN is false: such a point is off the stage. */
    if ( (NULL != s) && (NULL != tex) && (0.0f <= x) && (x < (float)s->w) && (0.0f <= y) &&
         (y < (float)s->h) )
    {
        uint32_t const count = kstage_count(s);

        /* Back to front, as the walk lands the nodes and cuts them by their
         * clips, a node at opacity 0 included: the last that takes a touch
         * and holds the point is the front-most. */
        for ( uint32_t i = 0U; i < count; i++ )
        {
            const kstage_node_t *const n = kstage_node_get(s, kstage_node_at(s, i));

            if ( (NULL != n) && n->touch )
            {
                kstage_item_t item;

                (void)memset(&item, 0, sizeof(item));
                if ( node_item(s, tex, i, true, &item) && (KSTAGE_ITEM_LINE != item.kind) &&
                     rect_holds(&item.clip, x, y) )
                {
                    found = item.node;
                }
            }
        }
    }
    return found;
}
