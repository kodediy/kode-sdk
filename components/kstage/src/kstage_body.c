/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_body.c
 * @brief Bodies: the step, the edges, the swept meeting, the bounce and the crowds.
 */
#include "kstage_body.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "kstage_num.h"

#define BODY_SCALE_ONE  1.0f        /**< A body's own size. */
#define BODY_DIAGONAL   0.70710678f /**< 1 / sqrt(2): each axis's share of a diagonal as fast as a straight line. */
#define SWEEP_SIDE_MIN  1.0f        /**< The shortest substep, pixels: a body smaller than this is swept at it. */
#define PAD_HELD        0           /**< A pad axis neither way. */

/** @brief Which way a bounce turns a body back. */
typedef enum {
    SIDE_X = 0, /**< Across: it met the other's left or right. */
    SIDE_Y,     /**< Down: it met the other's top or bottom. */
    SIDE_ROUND  /**< Along the line between two circles' centres. */
} side_t;

/** @brief A shape where it is: what a meeting is judged on. */
typedef struct {
    kstage_box_t box;   /**< Its box on the stage. */
    bool         round; /**< It is a circle scaled the same both ways: it meets as one. */
    float        r;     /**< Its radius on the stage, when round. */
} solid_t;

/**
 * @brief Whether a place names a body that is held.
 * @param t  The table.
 * @param at The place.
 * @return true when it does.
 */
static bool body_held(const kstage_bodies_t *t, uint32_t at)
{
    return (KSTAGE_NODES_MAX > at) && t->body[at].used;
}

/**
 * @brief A body's position on the stage: its own plus every parent's.
 * @param t  The table.
 * @param at The place, held.
 * @param x  Receives the column.
 * @param y  Receives the row.
 */
static void body_world(const kstage_bodies_t *t, uint32_t at, float *x, float *y)
{
    float    wx = t->body[at].x;
    float    wy = t->body[at].y;
    uint32_t p  = t->body[at].parent;

    for ( uint32_t step = 0U; (step < KSTAGE_NODES_MAX) && body_held(t, p); step++ )
    {
        wx += t->body[p].x;
        wy += t->body[p].y;
        p   = t->body[p].parent;
    }
    *x = wx;
    *y = wy;
}

void kstage_bodies_init(kstage_bodies_t *t, float w, float h)
{
    (void)memset(t, 0, sizeof(*t));
    t->w = w;
    t->h = h;
}

void kstage_body_add(kstage_bodies_t *t, uint32_t at, kstage_kind_t kind, uint32_t parent)
{
    if ( KSTAGE_NODES_MAX > at )
    {
        kstage_body_t *const b = &t->body[at];

        (void)memset(b, 0, sizeof(*b));
        b->kind     = (uint8_t)kind;
        b->parent   = (uint16_t)parent;
        b->crowd    = (uint16_t)KSTAGE_BODY_NONE;
        b->shape.sx = BODY_SCALE_ONE;
        b->shape.sy = BODY_SCALE_ONE;
        b->frames   = KSTAGE_FRAMES_ONE;
        b->used     = true;
        b->visible  = true;
    }
}

void kstage_body_place(kstage_bodies_t *t, uint32_t at, float x, float y)
{
    if ( body_held(t, at) )
    {
        kstage_body_t *const b = &t->body[at];

        b->x       = x;
        b->y       = y;
        b->x0      = x;
        b->y0      = y;
        b->centred = false;
    }
}

void kstage_body_centre(kstage_bodies_t *t, uint32_t at)
{
    if ( body_held(t, at) && t->body[at].centred )
    {
        kstage_body_t *const b = &t->body[at];
        kstage_box_t         box;

        kstage_body_box(t, at, &box);
        b->x += b->cx - (box.x + (box.w * KSTAGE_HALF));
        b->y += b->cy - (box.y + (box.h * KSTAGE_HALF));
        b->x0 = b->x;
        b->y0 = b->y;
    }
}

void kstage_body_clean(kstage_bodies_t *t, uint32_t at)
{
    if ( body_held(t, at) )
    {
        kstage_body_t *const b = &t->body[at];

        b->vx         = 0.0f;
        b->vy         = 0.0f;
        b->pad_x      = 0.0f;
        b->pad_y      = 0.0f;
        b->fps        = 0.0f;
        b->phase      = 0.0f;
        b->once       = false;
        b->across     = false;
        b->down       = false;
        b->centred    = false;
        b->frame      = 0U;
        b->edge       = (uint8_t)KSTAGE_EDGE_NONE;
        b->shape.sx   = BODY_SCALE_ONE;
        b->shape.sy   = BODY_SCALE_ONE;
        b->shape.turn = 0.0f;
        b->x0         = b->x;
        b->y0         = b->y;
    }
}

void kstage_body_box(const kstage_bodies_t *t, uint32_t at, kstage_box_t *box)
{
    float wx = 0.0f;
    float wy = 0.0f;

    body_world(t, at, &wx, &wy);
    kstage_shape_box((kstage_kind_t)t->body[at].kind, &t->body[at].shape, wx, wy, box);
}

void kstage_body_hit(const kstage_bodies_t *t, uint32_t at, kstage_box_t *box)
{
    const kstage_body_t *const b = &t->body[at];

    kstage_body_box(t, at, box);
    if ( ((uint8_t)KSTAGE_NODE_SPRITE == b->kind) && (0.0f < b->hit.w) && (0.0f < b->hit.h) && (0.0f < box->w)
         && (0.0f < box->h) )
    {
        /* From the picture's centre, in one frame's pixels; a box with sides means both scales are above 0. */
        const float cx = box->x + (box->w * KSTAGE_HALF);
        const float cy = box->y + (box->h * KSTAGE_HALF);
        float       x0 = b->hit.x - (b->shape.w * KSTAGE_HALF);
        float       x1 = x0 + b->hit.w;
        float       y0 = b->hit.y - (b->shape.h * KSTAGE_HALF);
        float       y1 = y0 + b->hit.h;
        uint8_t     q  = kstage_quarters(b->shape.turn);

        if ( b->across )
        {
            const float l = -x1;

            x1 = -x0;
            x0 = l;
        }
        if ( b->down )
        {
            const float u = -y1;

            y1 = -y0;
            y0 = u;
        }
        x0 *= b->shape.sx;
        x1 *= b->shape.sx;
        y0 *= b->shape.sy;
        y1 *= b->shape.sy;
        /* Clockwise on a picture whose rows grow down: right becomes down. */
        while ( 0U < q )
        {
            const float l = -y1;
            const float r = -y0;

            y0 = x0;
            y1 = x1;
            x0 = l;
            x1 = r;
            q--;
        }
        box->x = cx + x0;
        box->y = cy + y0;
        box->w = x1 - x0;
        box->h = y1 - y0;
    }
}

bool kstage_body_shown(const kstage_bodies_t *t, uint32_t at)
{
    bool     shown = body_held(t, at);
    uint32_t p     = at;

    for ( uint32_t step = 0U; shown && (step < KSTAGE_NODES_MAX) && body_held(t, p); step++ )
    {
        shown = t->body[p].visible;
        p     = t->body[p].parent;
    }
    return shown;
}

/**
 * @brief Whether a box lies wholly outside the stage.
 * @param t The table, for the stage's size.
 * @param b The box.
 * @return true when no part of it is on the stage.
 */
static bool box_off(const kstage_bodies_t *t, const kstage_box_t *b)
{
    const bool on = (b->x < t->w) && ((b->x + b->w) > 0.0f) && (b->y < t->h) && ((b->y + b->h) > 0.0f);

    return !on;
}

bool kstage_body_off(const kstage_bodies_t *t, uint32_t at)
{
    bool off = true;

    if ( body_held(t, at) )
    {
        kstage_box_t b;

        kstage_body_box(t, at, &b);
        off = box_off(t, &b);
    }
    return off;
}

/**
 * @brief A body's shape where it is now, for a meeting.
 * @param t  The table.
 * @param at The place, held.
 * @param s  Receives the shape.
 */
static void solid_of(const kstage_bodies_t *t, uint32_t at, solid_t *s)
{
    const kstage_body_t *const b = &t->body[at];

    kstage_body_hit(t, at, &s->box);
    s->round = ((uint8_t)KSTAGE_NODE_CIRCLE == b->kind) && (b->shape.sx == b->shape.sy);
    s->r     = s->box.w * KSTAGE_HALF;
}

/**
 * @brief A shape moved by an offset.
 * @param in  The shape.
 * @param dx  Across.
 * @param dy  Down.
 * @param out Receives the shape moved.
 */
static void solid_moved(const solid_t *in, float dx, float dy, solid_t *out)
{
    *out = *in;
    out->box.x += dx;
    out->box.y += dy;
}

/**
 * @brief Whether two intervals overlap, more than in a point.
 * @param a0 The first's start.
 * @param a1 The first's end.
 * @param b0 The second's start.
 * @param b1 The second's end.
 * @return true when they share a length.
 */
static bool spans_meet(float a0, float a1, float b0, float b1)
{
    return (a0 < b1) && (b0 < a1);
}

/**
 * @brief Whether a circle and a box overlap.
 * @param c The circle.
 * @param b The box.
 * @return true when they share an area.
 */
static bool round_meets_box(const solid_t *c, const kstage_box_t *b)
{
    const float cx = c->box.x + c->r;
    const float cy = c->box.y + c->r;
    const float nx = fminf(fmaxf(cx, b->x), b->x + b->w);
    const float ny = fminf(fmaxf(cy, b->y), b->y + b->h);
    const float dx = cx - nx;
    const float dy = cy - ny;

    return ((dx * dx) + (dy * dy)) < (c->r * c->r);
}

/**
 * @brief Whether two shapes overlap: boxes as boxes, circles as circles.
 * @param a One.
 * @param b The other.
 * @return true when they share an area; false when either covers none.
 */
static bool solids_meet(const solid_t *a, const solid_t *b)
{
    bool meet = (0.0f < a->box.w) && (0.0f < a->box.h) && (0.0f < b->box.w) && (0.0f < b->box.h) &&
                spans_meet(a->box.x, a->box.x + a->box.w, b->box.x, b->box.x + b->box.w) &&
                spans_meet(a->box.y, a->box.y + a->box.h, b->box.y, b->box.y + b->box.h);

    if ( meet && a->round && b->round )
    {
        const float dx = (a->box.x + a->r) - (b->box.x + b->r);
        const float dy = (a->box.y + a->r) - (b->box.y + b->r);
        const float rr = a->r + b->r;

        meet = ((dx * dx) + (dy * dy)) < (rr * rr);
    }
    else if ( meet && a->round )
    {
        meet = round_meets_box(a, &b->box);
    }
    else if ( meet && b->round )
    {
        meet = round_meets_box(b, &a->box);
    }
    else
    {
        /* two boxes, or none met */
    }
    return meet;
}

/**
 * @brief How far a body went in its last step, across and down.
 * @param b  The body.
 * @param dx Receives across.
 * @param dy Receives down.
 */
static void step_of(const kstage_body_t *b, float *dx, float *dy)
{
    *dx = b->x - b->x0;
    *dy = b->y - b->y0;
}

/** @brief Where a swept question found two shapes met. */
typedef struct {
    bool    met;    /**< They met. */
    uint32_t at;    /**< The substep they first overlap at, 0 for the step's start. */
    uint32_t n;     /**< The substeps. */
    float   dx;     /**< The first's last step across, the second's taken off. */
    float   dy;     /**< Down, likewise. */
} swept_t;

/**
 * @brief Look along two bodies' last steps for where they first overlap.
 *
 * The second is held where it is and the first moved back by their steps'
 * difference, then forward in substeps no longer than half the smaller side.
 *
 * @param t  The table.
 * @param a  One place, held.
 * @param b  The other, held.
 * @param sa Receives the first's shape now.
 * @param sb Receives the second's.
 * @return Where they met.
 */
static swept_t sweep(const kstage_bodies_t *t, uint32_t a, uint32_t b, solid_t *sa, solid_t *sb)
{
    swept_t w   = { false, 0U, 1U, 0.0f, 0.0f };
    float   adx = 0.0f;
    float   ady = 0.0f;
    float   bdx = 0.0f;
    float   bdy = 0.0f;

    solid_of(t, a, sa);
    solid_of(t, b, sb);
    step_of(&t->body[a], &adx, &ady);
    step_of(&t->body[b], &bdx, &bdy);
    w.dx = adx - bdx;
    w.dy = ady - bdy;

    const float side = fmaxf(fminf(fminf(sa->box.w, sa->box.h), fminf(sb->box.w, sb->box.h)) * KSTAGE_HALF,
                             SWEEP_SIDE_MIN);
    const float run  = fmaxf(fabsf(w.dx), fabsf(w.dy));
    const float cuts = ceilf(run / side);

    if ( cuts >= (float)KSTAGE_SWEEP_MAX )
    {
        w.n = KSTAGE_SWEEP_MAX;
    }
    else if ( cuts > 1.0f )
    {
        w.n = (uint32_t)cuts;
    }
    else
    {
        w.n = 1U;
    }
    for ( uint32_t i = 0U; (i <= w.n) && !w.met; i++ )
    {
        const float back = ((float)i / (float)w.n) - 1.0f;
        solid_t     s;

        solid_moved(sa, w.dx * back, w.dy * back, &s);
        if ( solids_meet(&s, sb) )
        {
            w.met = true;
            w.at  = i;
        }
    }
    return w;
}

bool kstage_body_touch(const kstage_bodies_t *t, uint32_t a, uint32_t b)
{
    bool met = false;

    if ( (a != b) && kstage_body_shown(t, a) && kstage_body_shown(t, b) )
    {
        solid_t       sa;
        solid_t       sb;
        const swept_t w = sweep(t, a, b, &sa, &sb);

        met = w.met;
    }
    return met;
}

/**
 * @brief How far into a span another reaches, the smaller of its two overlaps.
 * @param a0 The first's start.
 * @param a1 The first's end.
 * @param b0 The second's start.
 * @param b1 The second's end.
 * @return The depth, 0 or more.
 */
static float depth(float a0, float a1, float b0, float b1)
{
    return fmaxf(fminf(a1 - b0, b1 - a0), 0.0f);
}

/**
 * @brief The side a shape met another on, from where it was a substep before.
 * @param w   The sweep that found the meeting.
 * @param sa  The first shape now.
 * @param sb  The second.
 * @param was Receives the first shape where it was before they met: a
 *            substep before the meeting, or where they met when they
 *            overlapped from the step's start.
 * @return SIDE_ROUND for two circles; else the axis it crossed last.
 */
static side_t side_met(const swept_t *w, const solid_t *sa, const solid_t *sb, solid_t *was)
{
    side_t      side = SIDE_X;
    const float back = ((float)w->at / (float)w->n) - 1.0f;
    const float step = 1.0f / (float)w->n;
    solid_t     hit;

    solid_moved(sa, w->dx * back, w->dy * back, &hit);
    *was = hit;
    if ( 0U != w->at )
    {
        solid_moved(&hit, -w->dx * step, -w->dy * step, was);
    }
    if ( sa->round && sb->round )
    {
        side = SIDE_ROUND;
    }
    else
    {
        const kstage_box_t *const p = &was->box;
        const kstage_box_t *const q = &sb->box;
        const bool apart_x = !spans_meet(p->x, p->x + p->w, q->x, q->x + q->w);
        const bool apart_y = !spans_meet(p->y, p->y + p->h, q->y, q->y + q->h);

        if ( (0U == w->at) || (apart_x == apart_y) )
        {
            /* Overlapping from the start, or crossing at a corner: the shallower side. */
            const float in_x = depth(hit.box.x, hit.box.x + hit.box.w, q->x, q->x + q->w);
            const float in_y = depth(hit.box.y, hit.box.y + hit.box.h, q->y, q->y + q->h);

            if ( in_y < in_x )
            {
                side = SIDE_Y;
            }
        }
        else if ( apart_y )
        {
            side = SIDE_Y;
        }
        else
        {
            /* apart across alone */
        }
    }
    return side;
}

/**
 * @brief A speed's size, turned to point one way.
 * @param v     The speed.
 * @param ahead true for the positive way.
 * @return |v| that way.
 */
static float away(float v, bool ahead)
{
    float out = fabsf(v);

    if ( !ahead )
    {
        out = -out;
    }
    return out;
}

/**
 * @brief Turn a body back and put it clear on one axis, on the side it came from.
 * @param b    The body.
 * @param side SIDE_X or SIDE_Y.
 * @param sa   Its shape now.
 * @param was  Its shape before it met the other.
 * @param sb   The other's.
 */
static void bounce_axis(kstage_body_t *b, side_t side, const solid_t *sa, const solid_t *was, const solid_t *sb)
{
    const kstage_box_t *const p = &sa->box;
    const kstage_box_t *const o = &was->box;
    const kstage_box_t *const q = &sb->box;

    if ( SIDE_X == side )
    {
        const bool after = (o->x + (o->w * KSTAGE_HALF)) >= (q->x + (q->w * KSTAGE_HALF));

        if ( after )
        {
            b->x += (q->x + q->w) - p->x;
        }
        else
        {
            b->x -= (p->x + p->w) - q->x;
        }
        b->vx = away(b->vx, after);
    }
    else
    {
        const bool after = (o->y + (o->h * KSTAGE_HALF)) >= (q->y + (q->h * KSTAGE_HALF));

        if ( after )
        {
            b->y += (q->y + q->h) - p->y;
        }
        else
        {
            b->y -= (p->y + p->h) - q->y;
        }
        b->vy = away(b->vy, after);
    }
}

/**
 * @brief Turn a circle back off another along the line between their centres
 *        and put it clear of it, on the side it came from.
 * @param b   The body.
 * @param w   The sweep, for the way it came when the centres agree.
 * @param was Its shape before it met the other.
 * @param sa  Its shape now.
 * @param sb  The other's.
 */
static void bounce_round(kstage_body_t *b, const swept_t *w, const solid_t *was, const solid_t *sa,
                         const solid_t *sb)
{
    const float bx = sb->box.x + sb->r;
    const float by = sb->box.y + sb->r;
    const float rr = sa->r + sb->r;
    float       nx = (was->box.x + was->r) - bx;
    float       ny = (was->box.y + was->r) - by;
    float       d  = sqrtf((nx * nx) + (ny * ny));

    if ( 0.0f >= d )
    {
        /* One centre on the other: back the way it came. */
        nx = -w->dx;
        ny = -w->dy;
        d  = sqrtf((nx * nx) + (ny * ny));
    }
    if ( 0.0f < d )
    {
        nx /= d;
        ny /= d;

        const float vn = (b->vx * nx) + (b->vy * ny);

        /* Its centre goes to the other's plus the two radii along the line. */
        b->x += (bx + (nx * rr)) - (sa->box.x + sa->r);
        b->y += (by + (ny * rr)) - (sa->box.y + sa->r);
        if ( 0.0f > vn )
        {
            b->vx -= 2.0f * vn * nx;
            b->vy -= 2.0f * vn * ny;
        }
    }
}

bool kstage_body_bounce(kstage_bodies_t *t, uint32_t a, uint32_t b)
{
    bool met = false;

    if ( (a != b) && kstage_body_shown(t, a) && kstage_body_shown(t, b) )
    {
        solid_t       sa;
        solid_t       sb;
        const swept_t w = sweep(t, a, b, &sa, &sb);

        met = w.met;
        if ( met )
        {
            kstage_body_t *const body = &t->body[a];
            solid_t              was;
            const side_t         side = side_met(&w, &sa, &sb, &was);

            if ( SIDE_ROUND == side )
            {
                bounce_round(body, &w, &was, &sa, &sb);
            }
            else
            {
                bounce_axis(body, side, &sa, &was, &sb);
            }
            body->x0     = body->x;
            body->y0     = body->y;
            body->dirty |= (uint8_t)KSTAGE_BODY_MOVED;
        }
    }
    return met;
}

/**
 * @brief A body's speed from the pad on one axis.
 * @param held  The axis held: -1, 0 or 1.
 * @param speed The body's speed on it.
 * @return The speed it adds.
 */
static float pad_speed(int32_t held, float speed)
{
    float v = 0.0f;

    if ( 0 < held )
    {
        v = speed;
    }
    else if ( 0 > held )
    {
        v = -speed;
    }
    else
    {
        /* neither way */
    }
    return v;
}

/**
 * @brief Whether a body animates: a rate, and more than one frame or one played once.
 * @param b The body.
 * @return true when it does.
 */
static bool animates(const kstage_body_t *b)
{
    return (0.0f < b->fps) && ((KSTAGE_FRAMES_ONE < b->frames) || b->once);
}

bool kstage_bodies_live(const kstage_bodies_t *t, kstage_pad_t pad)
{
    bool live = false;

    for ( uint32_t i = 0U; (i < KSTAGE_NODES_MAX) && !live; i++ )
    {
        const kstage_body_t *const b = &t->body[i];

        live = b->used && ((0.0f != b->vx) || (0.0f != b->vy) || animates(b) ||
                           ((PAD_HELD != pad.x) && (0.0f != b->pad_x)) || ((PAD_HELD != pad.y) && (0.0f != b->pad_y)));
    }
    return live;
}

/**
 * @brief Keep a body's box on the stage, and turn its speed inward when it bounces.
 * @param t  The table.
 * @param at The place, held, with an edge.
 */
static void edges(kstage_bodies_t *t, uint32_t at)
{
    kstage_body_t *const b      = &t->body[at];
    const bool           bounce = ((uint8_t)KSTAGE_EDGE_BOUNCE == b->edge);
    kstage_box_t         box;

    kstage_body_box(t, at, &box);
    /* A box wider than the stage keeps its left edge on it; a taller one its top. */
    if ( (box.x + box.w) > t->w )
    {
        b->x -= (box.x + box.w) - t->w;
        box.x = t->w - box.w;
        if ( bounce )
        {
            b->vx = away(b->vx, false);
        }
    }
    if ( 0.0f > box.x )
    {
        b->x -= box.x;
        if ( bounce )
        {
            b->vx = away(b->vx, true);
        }
    }
    if ( (box.y + box.h) > t->h )
    {
        b->y -= (box.y + box.h) - t->h;
        box.y = t->h - box.h;
        if ( bounce )
        {
            b->vy = away(b->vy, false);
        }
    }
    if ( 0.0f > box.y )
    {
        b->y -= box.y;
        if ( bounce )
        {
            b->vy = away(b->vy, true);
        }
    }
}

/**
 * @brief Move an animation on by some seconds; one played once that goes past
 *        its last frame stops on it, hidden.
 * @param b The body, animating.
 * @param s The seconds.
 * @return true when its frame changed.
 */
static bool animate(kstage_body_t *b, float s)
{
    const float rate = fminf(b->fps, KSTAGE_ANIMATE_MAX);
    float       gone = b->phase + (rate * s);
    const float whole = floorf(gone);
    bool        turned = false;

    gone    -= whole;
    b->phase = gone;
    if ( 1.0f <= whole )
    {
        /* A step is at most KSTAGE_STEP_MAX_S and a rate at most KSTAGE_ANIMATE_MAX: the sum fits. */
        const uint32_t next = b->frame + (uint32_t)whole;

        if ( b->once && (next >= b->frames) )
        {
            turned     = ((b->frames - 1U) != b->frame);
            b->frame   = b->frames - 1U;
            b->fps     = 0.0f;
            b->phase   = 0.0f;
            b->once    = false;
            b->visible = false;
            b->dirty  |= (uint8_t)KSTAGE_BODY_SHOWN;
        }
        else
        {
            b->frame = next % b->frames;
            turned   = true;
        }
    }
    return turned;
}

/**
 * @brief A crowd's copy out, after its step: seen once on the stage, and put
 *        back once it has left it.
 * @param t  The table.
 * @param at The place, a copy out.
 * @return true when it went back in.
 */
static bool copy_watch(kstage_bodies_t *t, uint32_t at)
{
    kstage_body_t *const b    = &t->body[at];
    bool                 back = false;

    if ( !kstage_body_off(t, at) )
    {
        b->seen = true;
    }
    else if ( b->seen )
    {
        back = kstage_crowd_put(t, at);
    }
    else
    {
        /* not on the stage yet */
    }
    return back;
}

bool kstage_bodies_step(kstage_bodies_t *t, float s, kstage_pad_t pad)
{
    const float dt  = fminf(fmaxf(s, 0.0f), KSTAGE_STEP_MAX_S);
    bool        any = false;
    float       share = 1.0f;

    if ( (PAD_HELD != pad.x) && (PAD_HELD != pad.y) )
    {
        share = BODY_DIAGONAL;
    }
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        kstage_body_t *const b = &t->body[i];

        if ( b->used )
        {
            float px = pad_speed(pad.x, b->pad_x);
            float py = pad_speed(pad.y, b->pad_y);

            if ( (0.0f != px) && (0.0f != py) )
            {
                px *= share;
                py *= share;
            }
            b->x0 = b->x;
            b->y0 = b->y;
            b->x += (b->vx + px) * dt;
            b->y += (b->vy + py) * dt;
            if ( (uint8_t)KSTAGE_EDGE_NONE != b->edge )
            {
                edges(t, i);
            }
            if ( (b->x != b->x0) || (b->y != b->y0) )
            {
                b->dirty |= (uint8_t)KSTAGE_BODY_MOVED;
                b->cx    += b->x - b->x0;
                b->cy    += b->y - b->y0;
                any       = true;
            }
            if ( animates(b) )
            {
                /* An animation goes on between its frames too: the steps must go on to turn the next. */
                any = true;
                if ( animate(b, dt) )
                {
                    b->dirty |= (uint8_t)KSTAGE_BODY_FRAMED;
                }
            }
            if ( b->out && copy_watch(t, i) )
            {
                any = true;
            }
        }
    }
    return any;
}

/**
 * @brief Whether a body is a copy of a crowd.
 * @param t     The table.
 * @param at    The place.
 * @param crowd The crowd's place.
 * @return true when it is.
 */
static bool copy_of(const kstage_bodies_t *t, uint32_t at, uint32_t crowd)
{
    return t->body[at].used && ((uint32_t)t->body[at].crowd == crowd);
}

uint32_t kstage_crowd_take(kstage_bodies_t *t, uint32_t crowd, float x, float y)
{
    uint32_t found = KSTAGE_BODY_NONE;

    for ( uint32_t i = 0U; (i < KSTAGE_NODES_MAX) && (KSTAGE_BODY_NONE == found); i++ )
    {
        if ( copy_of(t, i, crowd) && !t->body[i].out )
        {
            found = i;
        }
    }
    if ( KSTAGE_BODY_NONE != found )
    {
        kstage_body_t *const b = &t->body[found];

        b->x = x;
        b->y = y;
        kstage_body_clean(t, found);
        b->out     = true;
        b->seen    = false;
        b->visible = true;
        b->dirty  |= (uint8_t)(KSTAGE_BODY_MOVED | KSTAGE_BODY_SHOWN | KSTAGE_BODY_FRAMED);
    }
    return found;
}

bool kstage_crowd_put(kstage_bodies_t *t, uint32_t at)
{
    const bool copy = body_held(t, at) && ((uint16_t)KSTAGE_BODY_NONE != t->body[at].crowd);

    if ( copy )
    {
        kstage_body_t *const b = &t->body[at];

        kstage_body_clean(t, at);
        b->out     = false;
        b->seen    = false;
        b->visible = false;
        b->dirty  |= (uint8_t)KSTAGE_BODY_SHOWN;
    }
    return copy;
}

uint32_t kstage_crowd_touched(const kstage_bodies_t *t, uint32_t crowd, uint32_t b)
{
    uint32_t found = KSTAGE_BODY_NONE;

    for ( uint32_t i = 0U; (i < KSTAGE_NODES_MAX) && (KSTAGE_BODY_NONE == found); i++ )
    {
        if ( copy_of(t, i, crowd) && t->body[i].out && kstage_body_touch(t, i, b) )
        {
            found = i;
        }
    }
    return found;
}

uint32_t kstage_crowd_bounce(kstage_bodies_t *t, uint32_t a, uint32_t crowd)
{
    uint32_t found = KSTAGE_BODY_NONE;
    float    first = 0.0f;

    /* The copy met first along the step, not the first in place order: a fast
     * body bounces off the near row and never reaches the one behind it. */
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        if ( copy_of(t, i, crowd) && t->body[i].out && (a != i) && kstage_body_shown(t, a)
             && kstage_body_shown(t, i) )
        {
            solid_t       sa;
            solid_t       sb;
            const swept_t w = sweep(t, a, i, &sa, &sb);

            if ( w.met )
            {
                const float when = (float)w.at / (float)w.n;

                if ( (KSTAGE_BODY_NONE == found) || (when < first) )
                {
                    found = i;
                    first = when;
                }
            }
        }
    }
    if ( (KSTAGE_BODY_NONE != found) && !kstage_body_bounce(t, a, found) )
    {
        found = KSTAGE_BODY_NONE;
    }
    return found;
}
