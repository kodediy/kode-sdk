/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_px.c
 * @brief The stage's pixel loops over an RGB565 picture, every write clipped to
 *        it; the same ellipse and line into a mask; a picture turned by any angle.
 *
 * Built at -O2 on the target whatever the app is built for: these loops are
 * the stage's frame time.
 *
 * Positions are 16.16. A blit walks the destination pixels its box covers
 * and steps a source coordinate along each row: the mirror and the quarter
 * turn only choose which source axis a destination axis walks and in which
 * direction, so a row is one start and one step per source axis.
 */
#include "kstage_px.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define PX_R_SHIFT   11U    /**< Red's place in an RGB565 pixel. */
#define PX_G_SHIFT   5U     /**< Green's place in an RGB565 pixel. */
#define PX_5_MASK    0x1FU  /**< A five-bit channel: red or blue. */
#define PX_6_MASK    0x3FU  /**< A six-bit channel: green. */
#define PX_5_DROP    3U     /**< Bits an 8-bit channel loses to become five. */
#define PX_6_DROP    2U     /**< Bits an 8-bit channel loses to become six. */
#define PX_5_REFILL  2U     /**< A five-bit channel's top bits refill its low three: 5 - 3. */
#define PX_6_REFILL  4U     /**< A six-bit channel's top bits refill its low two: 6 - 2. */

#define RGB_R_SHIFT  16U    /**< Red's place in 0xRRGGBB. */
#define RGB_G_SHIFT  8U     /**< Green's place in 0xRRGGBB. */
#define BYTE_MASK    0xFFU  /**< One 8-bit channel. */
#define ROUND_255    127U   /**< Half of KSTAGE_OPAQUE: rounds a division by it to nearest. */

#define FX_HALF      (KSTAGE_FX_ONE / 2)  /**< Half a pixel in 16.16: a pixel's centre. */
#define SQRT_TOP_BIT 62U    /**< The highest even bit of a 64-bit number, where a square root starts. */

#define PX_CENTRE      0.5f          /**< Half a pixel: a pixel's centre, and half a side. */
#define TURN_WHOLE_DEG 360.0f        /**< Degrees of a whole turn. */
#define TURN_HALF_DEG  180.0f        /**< Degrees of a half turn: pi radians. */
#define TURN_PI        3.14159265f   /**< Radians of a half turn. */
#define TURN_SNAP      1.0e-6f       /**< A sine or cosine nearer 0 than this is 0: a quarter turn swaps sides exactly. */
#define SIDE_SLACK     1.0e-3f       /**< How far past a whole pixel a turned side may round and stay that pixel. */

/** @brief The pixels a call may write: columns x0..x1-1, rows y0..y1-1. */
typedef struct {
    int32_t x0; /**< First column. */
    int32_t y0; /**< First row. */
    int32_t x1; /**< Column past the last. */
    int32_t y1; /**< Row past the last. */
} bounds_t;

/** @brief A colour ready to paint with: its channels, its alpha and its pixel. */
typedef struct {
    uint32_t r;   /**< Red, 0 to 255. */
    uint32_t g;   /**< Green, 0 to 255. */
    uint32_t b;   /**< Blue, 0 to 255. */
    uint32_t a;   /**< Alpha, 1 to KSTAGE_OPAQUE. */
    uint16_t px;  /**< The colour as an RGB565 pixel. */
} paint_t;

/** @brief One row of a blit: where the source walk starts and how it steps. */
typedef struct {
    const kstage_px_src_t *src;   /**< The source. */
    kstage_px_rect_t       from;  /**< Its rectangle. */
    int32_t                u;     /**< Source column at the first pixel, 16.16 in the rectangle. */
    int32_t                v;     /**< Source row at the first pixel, 16.16 in the rectangle. */
    int32_t                du;    /**< Column step per destination pixel. */
    int32_t                dv;    /**< Row step per destination pixel. */
    uint32_t               op;    /**< Opacity, 1 to KSTAGE_OPAQUE. */
} walk_t;

/**
 * @brief The smallest whole pixel at or past a 16.16 position.
 * @param v The position.
 * @return ceil(v / KSTAGE_FX_ONE).
 */
static int64_t ceil_px(int64_t v)
{
    int64_t q = v / KSTAGE_FX_ONE;

    if ( 0 < (v % KSTAGE_FX_ONE) )
    {
        q++;
    }
    return q;
}

/**
 * @brief The whole pixel that holds a 16.16 position.
 * @param v The position.
 * @return floor(v / KSTAGE_FX_ONE).
 */
static int64_t floor_px(int64_t v)
{
    int64_t q = v / KSTAGE_FX_ONE;

    if ( 0 > (v % KSTAGE_FX_ONE) )
    {
        q--;
    }
    return q;
}

/**
 * @brief The pixels a destination lets a call write: its clip cut to the picture.
 * @param d The destination.
 * @param b Receives the bounds.
 * @return false when the destination is unusable or nothing is left to write.
 */
static bool bounds_of(const kstage_px_dst_t *d, bounds_t *b)
{
    bool ok = (NULL != d) && (NULL != d->px) && (0U != d->w) && (0U != d->h) &&
              (d->stride >= d->w) && ((uint32_t)INT32_MAX >= d->stride) &&
              ((uint32_t)INT32_MAX >= d->h);

    if ( ok )
    {
        int64_t x0 = d->clip.x;
        int64_t y0 = d->clip.y;
        int64_t x1 = (int64_t)d->clip.x + d->clip.w;
        int64_t y1 = (int64_t)d->clip.y + d->clip.h;

        if ( 0 > x0 )
        {
            x0 = 0;
        }
        if ( 0 > y0 )
        {
            y0 = 0;
        }
        if ( (int64_t)d->w < x1 )
        {
            x1 = (int64_t)d->w;
        }
        if ( (int64_t)d->h < y1 )
        {
            y1 = (int64_t)d->h;
        }
        ok = (x0 < x1) && (y0 < y1);
        if ( ok )
        {
            b->x0 = (int32_t)x0;
            b->y0 = (int32_t)y0;
            b->x1 = (int32_t)x1;
            b->y1 = (int32_t)y1;
        }
    }
    return ok;
}

/**
 * @brief The pixels whose centres lie in [start, start + len), cut to [lo, hi).
 * @param start First edge, 16.16.
 * @param len   Length, 16.16.
 * @param lo    First pixel allowed.
 * @param hi    Pixel past the last allowed.
 * @param a     Receives the first pixel.
 * @param b     Receives the pixel past the last.
 * @return false when no pixel is left.
 */
static bool span(int64_t start, int64_t len, int32_t lo, int32_t hi, int32_t *a, int32_t *b)
{
    bool ok = false;

    if ( 0 < len )
    {
        int64_t first = ceil_px(start - FX_HALF);
        int64_t end   = ceil_px((start + len) - FX_HALF);

        if ( (int64_t)lo > first )
        {
            first = lo;
        }
        if ( (int64_t)hi < end )
        {
            end = hi;
        }
        if ( first < end )
        {
            *a = (int32_t)first;
            *b = (int32_t)end;
            ok = true;
        }
    }
    return ok;
}

/**
 * @brief The pixels a box covers that a destination lets a call write.
 * @param d   The destination.
 * @param box The box, 16.16.
 * @param out Receives the pixels: columns x0..x1-1, rows y0..y1-1.
 * @return false when the destination is unusable or the box covers none of them.
 */
static bool cover(const kstage_px_dst_t *d, const kstage_px_box_t *box, bounds_t *out)
{
    bounds_t bd;
    bool     ok = bounds_of(d, &bd);

    if ( ok )
    {
        ok = span(box->x, box->w, bd.x0, bd.x1, &out->x0, &out->x1);
    }
    if ( ok )
    {
        ok = span(box->y, box->h, bd.y0, bd.y1, &out->y0, &out->y1);
    }
    return ok;
}

/**
 * @brief Pack three 8-bit channels into an RGB565 pixel.
 * @param r Red.
 * @param g Green.
 * @param b Blue.
 * @return The pixel.
 */
static uint16_t pack(uint32_t r, uint32_t g, uint32_t b)
{
    return (uint16_t)(((r >> PX_5_DROP) << PX_R_SHIFT) | ((g >> PX_6_DROP) << PX_G_SHIFT) |
                      (b >> PX_5_DROP));
}

/**
 * @brief Blend a colour over an RGB565 pixel.
 * @param d The pixel under it.
 * @param r Red, 0 to 255.
 * @param g Green, 0 to 255.
 * @param b Blue, 0 to 255.
 * @param a Alpha, 0 to KSTAGE_OPAQUE.
 * @return The blended pixel.
 */
static uint16_t mix(uint16_t d, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    uint32_t const dr5 = ((uint32_t)d >> PX_R_SHIFT) & PX_5_MASK;
    uint32_t const dg6 = ((uint32_t)d >> PX_G_SHIFT) & PX_6_MASK;
    uint32_t const db5 = (uint32_t)d & PX_5_MASK;
    uint32_t const dr  = (dr5 << PX_5_DROP) | (dr5 >> PX_5_REFILL);
    uint32_t const dg  = (dg6 << PX_6_DROP) | (dg6 >> PX_6_REFILL);
    uint32_t const db  = (db5 << PX_5_DROP) | (db5 >> PX_5_REFILL);
    uint32_t const na  = KSTAGE_OPAQUE - a;

    return pack(((r * a) + (dr * na) + ROUND_255) / KSTAGE_OPAQUE,
                ((g * a) + (dg * na) + ROUND_255) / KSTAGE_OPAQUE,
                ((b * a) + (db * na) + ROUND_255) / KSTAGE_OPAQUE);
}

/**
 * @brief Scale an alpha by an opacity.
 * @param a  Alpha, 0 to KSTAGE_OPAQUE.
 * @param op Opacity, 0 to KSTAGE_OPAQUE.
 * @return Their product, 0 to KSTAGE_OPAQUE.
 */
static uint32_t times(uint32_t a, uint32_t op)
{
    uint32_t out = a;

    if ( KSTAGE_OPAQUE != op )
    {
        out = ((a * op) + ROUND_255) / KSTAGE_OPAQUE;
    }
    return out;
}

/**
 * @brief Write one pixel of a colour with alpha.
 * @param d The pixel.
 * @param r Red.
 * @param g Green.
 * @param b Blue.
 * @param a Alpha; 0 leaves the pixel alone.
 */
static void put(uint16_t *d, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    if ( KSTAGE_OPAQUE == a )
    {
        *d = pack(r, g, b);
    }
    else if ( 0U != a )
    {
        *d = mix(*d, r, g, b, a);
    }
    else
    {
        /* Nothing to draw. */
    }
}

/**
 * @brief A colour and an opacity, ready to paint with.
 * @param rgb     0xRRGGBB.
 * @param opacity 1 to KSTAGE_OPAQUE.
 * @return The paint.
 */
static paint_t paint_of(uint32_t rgb, uint8_t opacity)
{
    paint_t p;

    p.r  = (rgb >> RGB_R_SHIFT) & BYTE_MASK;
    p.g  = (rgb >> RGB_G_SHIFT) & BYTE_MASK;
    p.b  = rgb & BYTE_MASK;
    p.a  = opacity;
    p.px = pack(p.r, p.g, p.b);
    return p;
}

/**
 * @brief Paint columns a..b-1 of one row.
 * @param row The row's first pixel.
 * @param a   First column.
 * @param b   Column past the last.
 * @param p   The paint.
 */
static void paint_span(uint16_t *row, int32_t a, int32_t b, const paint_t *p)
{
    if ( KSTAGE_OPAQUE == p->a )
    {
        for ( int32_t x = a; x < b; x++ )
        {
            row[x] = p->px;
        }
    }
    else
    {
        for ( int32_t x = a; x < b; x++ )
        {
            row[x] = mix(row[x], p->r, p->g, p->b, p->a);
        }
    }
}

/**
 * @brief A destination row's first pixel.
 * @param d The destination.
 * @param y The row, inside the picture.
 * @return Its first pixel.
 */
static uint16_t *row_of(const kstage_px_dst_t *d, int32_t y)
{
    return &d->px[(size_t)(uint32_t)y * d->stride];
}

uint16_t kstage_px_rgb565(uint32_t rgb)
{
    return pack((rgb >> RGB_R_SHIFT) & BYTE_MASK, (rgb >> RGB_G_SHIFT) & BYTE_MASK, rgb & BYTE_MASK);
}

void kstage_px_fill(const kstage_px_dst_t *dst, const kstage_px_box_t *box, uint32_t rgb,
                    uint8_t opacity)
{
    bounds_t area;

    if ( (NULL != box) && (0U != opacity) )
    {
        if ( cover(dst, box, &area) )
        {
            const paint_t p = paint_of(rgb, opacity);

            for ( int32_t y = area.y0; y < area.y1; y++ )
            {
                paint_span(row_of(dst, y), area.x0, area.x1, &p);
            }
        }
    }
}

/* ---- The blit ---- */

/**
 * @brief A 16.16 source coordinate as a pixel of a side, held inside it.
 * @param c The coordinate, in the rectangle.
 * @param n The rectangle's side, at least 1.
 * @return floor(c), at least 0 and at most @p n - 1.
 */
static uint32_t idx(int32_t c, uint32_t n)
{
    uint32_t i = 0U;

    if ( 0 < c )
    {
        i = (uint32_t)c >> KSTAGE_FX_SHIFT;
        if ( i >= n )
        {
            i = n - 1U;
        }
    }
    return i;
}

/**
 * @brief Where a source pixel is: its index in the source's pixels.
 * @param w The walk.
 * @return Row times stride plus column.
 */
static size_t at_of(const walk_t *w)
{
    uint32_t const sx = idx(w->u, (uint32_t)w->from.w) + (uint32_t)w->from.x;
    uint32_t const sy = idx(w->v, (uint32_t)w->from.h) + (uint32_t)w->from.y;

    return ((size_t)sy * w->src->stride) + sx;
}

/**
 * @brief One row of an RGB565 source.
 * @param row The destination row.
 * @param a   First column.
 * @param b   Column past the last.
 * @param w   The walk, moved along as it goes.
 */
static void row_565(uint16_t *row, int32_t a, int32_t b, walk_t *w)
{
    const uint16_t *const s = (const uint16_t *)w->src->px;

    for ( int32_t x = a; x < b; x++ )
    {
        uint32_t const c = s[at_of(w)];

        if ( KSTAGE_OPAQUE == w->op )
        {
            row[x] = (uint16_t)c;
        }
        else
        {
            uint32_t const r5 = (c >> PX_R_SHIFT) & PX_5_MASK;
            uint32_t const g6 = (c >> PX_G_SHIFT) & PX_6_MASK;
            uint32_t const b5 = c & PX_5_MASK;

            row[x] = mix(row[x], (r5 << PX_5_DROP) | (r5 >> PX_5_REFILL),
                         (g6 << PX_6_DROP) | (g6 >> PX_6_REFILL),
                         (b5 << PX_5_DROP) | (b5 >> PX_5_REFILL), w->op);
        }
        w->u += w->du;
        w->v += w->dv;
    }
}

/**
 * @brief One row of a BGRA8888 source, blended by alpha times the opacity.
 * @param row The destination row.
 * @param a   First column.
 * @param b   Column past the last.
 * @param w   The walk, moved along as it goes.
 */
static void row_bgra(uint16_t *row, int32_t a, int32_t b, walk_t *w)
{
    const uint8_t *const s = (const uint8_t *)w->src->px;

    for ( int32_t x = a; x < b; x++ )
    {
        const uint8_t *const p = &s[at_of(w) * KSTAGE_BGRA_BYTES];

        put(&row[x], p[KSTAGE_BGRA_R], p[KSTAGE_BGRA_G], p[KSTAGE_BGRA_B],
            times(p[KSTAGE_BGRA_A], w->op));
        w->u += w->du;
        w->v += w->dv;
    }
}

/**
 * @brief One row of an A8 source, its coverage times the opacity in one colour.
 * @param row The destination row.
 * @param a   First column.
 * @param b   Column past the last.
 * @param w   The walk, moved along as it goes.
 * @param c   The colour; its alpha is not read.
 */
static void row_a8(uint16_t *row, int32_t a, int32_t b, walk_t *w, const paint_t *c)
{
    const uint8_t *const s = (const uint8_t *)w->src->px;

    for ( int32_t x = a; x < b; x++ )
    {
        put(&row[x], c->r, c->g, c->b, times(s[at_of(w)], w->op));
        w->u += w->du;
        w->v += w->dv;
    }
}

/**
 * @brief A point of the box, as a point of the source rectangle.
 *
 * @p p runs along the box's width and @p r down its height, both in source
 * pixels of the turned rectangle. The turn is undone, then the mirror.
 *
 * @param xf The transform.
 * @param p  Along the box's width, 16.16.
 * @param r  Down the box's height, 16.16.
 * @param u  Receives the source column, 16.16.
 * @param v  Receives the source row, 16.16.
 */
static void unturn(const kstage_px_xform_t *xf, int64_t p, int64_t r, int64_t *u, int64_t *v)
{
    int64_t const sw = (int64_t)xf->from.w * KSTAGE_FX_ONE;
    int64_t const sh = (int64_t)xf->from.h * KSTAGE_FX_ONE;
    int64_t       uu = p;
    int64_t       vv = r;

    switch ( xf->turns )
    {
        case KSTAGE_TURN_90:
            uu = r;
            vv = sh - p;
            break;
        case KSTAGE_TURN_180:
            uu = sw - p;
            vv = sh - r;
            break;
        case KSTAGE_TURN_270:
            uu = sw - r;
            vv = p;
            break;
        default:
            /* No turn. */
            break;
    }
    if ( xf->across )
    {
        uu = sw - uu;
    }
    if ( xf->down )
    {
        vv = sh - vv;
    }
    *u = uu;
    *v = vv;
}

/**
 * @brief A 64-bit value held inside an int32_t.
 * @param v The value.
 * @return @p v, or the nearest int32_t.
 */
static int32_t clamp32(int64_t v)
{
    int64_t out = v;

    if ( (int64_t)INT32_MAX < out )
    {
        out = INT32_MAX;
    }
    if ( (int64_t)INT32_MIN > out )
    {
        out = INT32_MIN;
    }
    return (int32_t)out;
}

/**
 * @brief Whether a blit's arguments can draw anything.
 * @param src The source.
 * @param xf  The transform.
 * @return true for a usable source, a rectangle inside it, a box of some
 *         size, a known turn and an opacity above 0.
 */
static bool blit_ok(const kstage_px_src_t *src, const kstage_px_xform_t *xf)
{
    bool ok = (NULL != src) && (NULL != xf) && (NULL != src->px);

    ok = ok && (0U != src->w) && (0U != src->h) && (src->stride >= src->w);
    ok = ok && (KSTAGE_TEX_SIDE_MAX >= src->stride) && (KSTAGE_TEX_SIDE_MAX >= src->h);
    ok = ok && ((uint32_t)src->fmt < (uint32_t)KSTAGE_FMT_COUNT);
    ok = ok && (0U != xf->opacity) && (KSTAGE_TURNS > xf->turns);
    ok = ok && (0 <= xf->from.x) && (0 <= xf->from.y) && (0 < xf->from.w) && (0 < xf->from.h);
    ok = ok && (((int64_t)xf->from.x + xf->from.w) <= (int64_t)src->w);
    ok = ok && (((int64_t)xf->from.y + xf->from.h) <= (int64_t)src->h);
    ok = ok && (0 < xf->to.w) && (0 < xf->to.h);
    return ok;
}

/**
 * @brief Copy one row of an RGB565 source straight, when the walk is a plain
 *        run of whole source pixels left to right.
 * @param row The destination row.
 * @param a   First column.
 * @param b   Column past the last.
 * @param w   The walk.
 * @return true when the row was copied; false leaves it to the general loop.
 */
static bool row_copy(uint16_t *row, int32_t a, int32_t b, const walk_t *w)
{
    bool ok = (KSTAGE_FMT_RGB565 == w->src->fmt) && (KSTAGE_OPAQUE == w->op) &&
              (KSTAGE_FX_ONE == w->du) && (0 == w->dv);

    if ( ok )
    {
        uint32_t const n  = (uint32_t)(b - a);
        uint32_t const sx = idx(w->u, (uint32_t)w->from.w);

        ok = (sx + n) <= (uint32_t)w->from.w;
        if ( ok )
        {
            const uint16_t *const s = (const uint16_t *)w->src->px;

            (void)memcpy(&row[a], &s[at_of(w)], (size_t)n * KSTAGE_RGB565_BYTES);
        }
    }
    return ok;
}

void kstage_px_blit(const kstage_px_dst_t *dst, const kstage_px_src_t *src,
                    const kstage_px_xform_t *xf)
{
    bounds_t area;
    bool     ok = blit_ok(src, xf);

    if ( ok )
    {
        ok = cover(dst, &xf->to, &area);
    }
    if ( ok )
    {
        int32_t const xa = area.x0;
        int32_t const xb = area.x1;

        /* The turned rectangle's sides: a quarter or three swap them. */
        int64_t tw = xf->from.w;
        int64_t th = xf->from.h;

        if ( (KSTAGE_TURN_90 == xf->turns) || (KSTAGE_TURN_270 == xf->turns) )
        {
            tw = xf->from.h;
            th = xf->from.w;
        }

        int64_t const fx1 = KSTAGE_FX_ONE;
        int64_t const sp  = (tw * fx1 * fx1) / xf->to.w;
        int64_t const p0  = ((((int64_t)xa * fx1) + FX_HALF) - xf->to.x) * tw * fx1 / xf->to.w;
        paint_t const c   = paint_of(xf->rgb, (uint8_t)KSTAGE_OPAQUE);
        walk_t        w;

        w.src  = src;
        w.from = xf->from;
        w.op   = xf->opacity;
        for ( int32_t y = area.y0; y < area.y1; y++ )
        {
            int64_t const r = ((((int64_t)y * fx1) + FX_HALF) - xf->to.y) * th * fx1 / xf->to.h;
            int64_t       u0 = 0;
            int64_t       v0 = 0;
            int64_t       u1 = 0;
            int64_t       v1 = 0;
            uint16_t     *row = row_of(dst, y);

            /* One column on, to read the step. A row of two columns or more
             * holds two centres, so its box is wider than a pixel and a step
             * is shorter than a source side; a row of one column steps
             * nowhere, however far its step would reach. */
            unturn(xf, p0, r, &u0, &v0);
            unturn(xf, p0 + sp, r, &u1, &v1);
            w.u  = clamp32(u0);
            w.v  = clamp32(v0);
            w.du = 0;
            w.dv = 0;
            if ( 1 < (xb - xa) )
            {
                w.du = clamp32(u1 - u0);
                w.dv = clamp32(v1 - v0);
            }

            if ( !row_copy(row, xa, xb, &w) )
            {
                switch ( src->fmt )
                {
                    case KSTAGE_FMT_RGB565:
                        row_565(row, xa, xb, &w);
                        break;
                    case KSTAGE_FMT_BGRA8888:
                        row_bgra(row, xa, xb, &w);
                        break;
                    default:
                        row_a8(row, xa, xb, &w, &c);
                        break;
                }
            }
        }
    }
}

/* ---- Circle and line ---- */

/** @brief Where an ellipse or a line is painted: an RGB565 destination, or a mask. */
typedef struct {
    const kstage_px_dst_t *dst;  /**< The destination; NULL for a mask. */
    uint8_t               *mask; /**< The mask's pixels, when @c dst is NULL. */
    uint32_t               mw;   /**< The mask's width. */
    paint_t                p;    /**< The paint, for a destination. */
    bounds_t               bd;   /**< The pixels that may be written. */
} sink_t;

/**
 * @brief A sink over an RGB565 destination.
 * @param k       Filled in.
 * @param dst     The destination.
 * @param rgb     0xRRGGBB.
 * @param opacity 1 to KSTAGE_OPAQUE.
 * @return false when the destination lets nothing be written.
 */
static bool sink_dst(sink_t *k, const kstage_px_dst_t *dst, uint32_t rgb, uint8_t opacity)
{
    k->dst  = dst;
    k->mask = NULL;
    k->mw   = 0U;
    k->p    = paint_of(rgb, opacity);
    return bounds_of(dst, &k->bd);
}

/**
 * @brief A sink over a mask.
 * @param k    Filled in.
 * @param mask The mask.
 * @return false for a mask that is not one, or has no pixel.
 */
static bool sink_mask(sink_t *k, const kstage_px_pic_t *mask)
{
    bool const ok = (NULL != mask) && (NULL != mask->px) && (KSTAGE_FMT_A8 == mask->fmt) &&
                    (0U != mask->w) && (0U != mask->h) && ((uint32_t)INT32_MAX >= mask->w) &&
                    ((uint32_t)INT32_MAX >= mask->h);

    if ( ok )
    {
        k->dst   = NULL;
        k->mask  = (uint8_t *)mask->px;
        k->mw    = mask->w;
        k->p     = paint_of(0U, (uint8_t)KSTAGE_OPAQUE);
        k->bd.x0 = 0;
        k->bd.y0 = 0;
        k->bd.x1 = (int32_t)mask->w;
        k->bd.y1 = (int32_t)mask->h;
    }
    return ok;
}

/**
 * @brief Paint columns a..b-1 of one row of a sink.
 * @param k The sink.
 * @param y The row, inside its bounds.
 * @param a First column.
 * @param b Column past the last.
 */
static void sink_span(const sink_t *k, int32_t y, int32_t a, int32_t b)
{
    if ( NULL != k->dst )
    {
        paint_span(row_of(k->dst, y), a, b, &k->p);
    }
    else
    {
        uint8_t *const row = &k->mask[(size_t)(uint32_t)y * k->mw];

        (void)memset(&row[a], (int32_t)KSTAGE_OPAQUE, (size_t)(uint32_t)(b - a));
    }
}

/**
 * @brief The whole square root of a number.
 * @param n The number.
 * @return floor(sqrt(n)).
 */
static uint64_t isqrt64(uint64_t n)
{
    uint64_t rest = n;
    uint64_t root = 0U;
    uint64_t bit  = (uint64_t)1U << SQRT_TOP_BIT;

    while ( bit > rest )
    {
        bit >>= 2U;
    }
    while ( 0U != bit )
    {
        if ( rest >= (root + bit) )
        {
            rest -= root + bit;
            root  = (root >> 1U) + bit;
        }
        else
        {
            root >>= 1U;
        }
        bit >>= 2U;
    }
    return root;
}

/**
 * @brief Paint an ellipse into a sink: the pixels whose centres (x, y) hold
 *        ((x - cx) / rx)^2 + ((y - cy) / ry)^2 <= 1.
 *
 * Each row is one span about the centre: half its width is
 * rx * sqrt(ry^2 - dy^2) / ry, rounded to the nearest 16.16 step, so equal
 * radii paint a circle, the same pixels as sqrt(r^2 - dy^2). Every product
 * stays in 64 bits: both factors are under 2^31.
 *
 * @param k  The sink.
 * @param cx Centre's column, 16.16.
 * @param cy Centre's row, 16.16.
 * @param rx Radius across, 16.16, above 0.
 * @param ry Radius down, 16.16, above 0.
 */
static void ellipse_into(const sink_t *k, int32_t cx, int32_t cy, int32_t rx, int32_t ry)
{
    int32_t ya = 0;
    int32_t yb = 0;

    /* A closed span: a centre exactly ry away is inside, so one 16.16 step more. */
    if ( span((int64_t)cy - ry, ((int64_t)ry * 2) + 1, k->bd.y0, k->bd.y1, &ya, &yb) )
    {
        int64_t const r2 = (int64_t)ry * ry;

        for ( int32_t y = ya; y < yb; y++ )
        {
            int64_t const dy = (((int64_t)y * KSTAGE_FX_ONE) + FX_HALF) - cy;
            int64_t const d2 = r2 - (dy * dy);
            int32_t       xa = 0;
            int32_t       xb = 0;

            if ( 0 <= d2 )
            {
                int64_t half = (int64_t)isqrt64((uint64_t)d2);

                /* Equal radii keep the circle's own span; else rounded to nearest. */
                if ( rx != ry )
                {
                    half = ((half * rx) + (ry / 2)) / ry;
                }
                if ( span((int64_t)cx - half, (half * 2) + 1, k->bd.x0, k->bd.x1, &xa, &xb) )
                {
                    sink_span(k, y, xa, xb);
                }
            }
        }
    }
}

void kstage_px_ellipse(const kstage_px_dst_t *dst, int32_t cx, int32_t cy, int32_t rx, int32_t ry,
                       uint32_t rgb, uint8_t opacity)
{
    sink_t k;

    if ( (0 < rx) && (0 < ry) && (0U != opacity) && sink_dst(&k, dst, rgb, opacity) )
    {
        ellipse_into(&k, cx, cy, rx, ry);
    }
}

void kstage_px_ellipse_mask(const kstage_px_pic_t *mask, int32_t cx, int32_t cy, int32_t rx, int32_t ry)
{
    sink_t k;

    if ( (0 < rx) && (0 < ry) && sink_mask(&k, mask) )
    {
        ellipse_into(&k, cx, cy, rx, ry);
    }
}

/**
 * @brief Whether a line between two pixels misses the bounds whole.
 * @param a0 One end, on one axis.
 * @param a1 The other end, on the same axis.
 * @param lo First pixel allowed on that axis.
 * @param hi Pixel past the last allowed.
 * @return true when both ends lie on the same side outside.
 */
static bool misses(int64_t a0, int64_t a1, int32_t lo, int32_t hi)
{
    return ((a0 < lo) && (a1 < lo)) || ((a0 >= hi) && (a1 >= hi));
}

/**
 * @brief The step toward a pixel along one axis.
 * @param from Where the walk is.
 * @param to   Where it goes.
 * @return 1 or -1.
 */
static int64_t step_to(int64_t from, int64_t to)
{
    int64_t s = 1;

    if ( from > to )
    {
        s = -1;
    }
    return s;
}

/**
 * @brief The distance between two pixels along one axis.
 * @param a One.
 * @param b The other.
 * @return |a - b|.
 */
static int64_t dist(int64_t a, int64_t b)
{
    int64_t d = a - b;

    if ( 0 > d )
    {
        d = -d;
    }
    return d;
}

/**
 * @brief Paint a line into a sink through the pixels that hold its two ends.
 * @param k  The sink.
 * @param x0 First end's column, 16.16.
 * @param y0 First end's row, 16.16.
 * @param x1 Last end's column, 16.16.
 * @param y1 Last end's row, 16.16.
 */
static void line_into(const sink_t *k, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    int64_t       px = floor_px(x0);
    int64_t       py = floor_px(y0);
    int64_t const ex = floor_px(x1);
    int64_t const ey = floor_px(y1);

    if ( !misses(px, ex, k->bd.x0, k->bd.x1) && !misses(py, ey, k->bd.y0, k->bd.y1) )
    {
        int64_t const dx   = dist(ex, px);
        int64_t const dy   = -dist(ey, py);
        int64_t const sx   = step_to(px, ex);
        int64_t const sy   = step_to(py, ey);
        int64_t       err  = dx + dy;
        bool          done = false;

        /* Bresenham's walk, both ends drawn; a pixel outside is skipped. */
        while ( !done )
        {
            if ( (px >= k->bd.x0) && (px < k->bd.x1) && (py >= k->bd.y0) && (py < k->bd.y1) )
            {
                sink_span(k, (int32_t)py, (int32_t)px, (int32_t)px + 1);
            }
            if ( (px == ex) && (py == ey) )
            {
                done = true;
            }
            else
            {
                int64_t const e2 = err * 2;

                if ( e2 >= dy )
                {
                    err += dy;
                    px  += sx;
                }
                if ( e2 <= dx )
                {
                    err += dx;
                    py  += sy;
                }
            }
        }
    }
}

void kstage_px_line(const kstage_px_dst_t *dst, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                    uint32_t rgb, uint8_t opacity)
{
    sink_t k;

    if ( (0U != opacity) && ((x0 != x1) || (y0 != y1)) && sink_dst(&k, dst, rgb, opacity) )
    {
        line_into(&k, x0, y0, x1, y1);
    }
}

void kstage_px_line_mask(const kstage_px_pic_t *mask, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    sink_t k;

    if ( ((x0 != x1) || (y0 != y1)) && sink_mask(&k, mask) )
    {
        line_into(&k, x0, y0, x1, y1);
    }
}

/* ---- Any angle ---- */

/** @brief The sine and cosine of a turn, and its bounding box's factors. */
typedef struct {
    float c;  /**< Cosine. */
    float s;  /**< Sine. */
    float ac; /**< |cosine|. */
    float as; /**< |sine|. */
} turn_t;

/**
 * @brief The sine and cosine of an angle, exact at the quarter turns.
 * @param deg Degrees clockwise, finite.
 * @return Them.
 */
static turn_t turn_of(float deg)
{
    turn_t t;
    float  d = fmodf(deg, TURN_WHOLE_DEG);

    if ( 0.0f > d )
    {
        d += TURN_WHOLE_DEG;
    }

    float const rad = d * (TURN_PI / TURN_HALF_DEG);

    t.c = cosf(rad);
    t.s = sinf(rad);
    /* A quarter turn is a swap: no side grows by a rounding. */
    if ( fabsf(t.c) < TURN_SNAP )
    {
        t.c = 0.0f;
    }
    if ( fabsf(t.s) < TURN_SNAP )
    {
        t.s = 0.0f;
    }
    t.ac = fabsf(t.c);
    t.as = fabsf(t.s);
    return t;
}

/**
 * @brief Whether two scales stretch a picture into something.
 * @param sx Across.
 * @param sy Down.
 * @return true when both are finite and above 0.
 */
static bool scales_ok(float sx, float sy)
{
    return (0 != isfinite(sx)) && (0 != isfinite(sy)) && (0.0f < sx) && (0.0f < sy);
}

/**
 * @brief A turned side in whole pixels.
 * @param v The side, above 0.
 * @param n Receives it, at least 1.
 * @return false past KSTAGE_TEX_SIDE_MAX, or for no number.
 */
static bool whole_side(float v, uint32_t *n)
{
    /* A side a hair over a whole pixel, by the sine's rounding, is that pixel. */
    float const up = ceilf(v - SIDE_SLACK);
    bool const  ok = (up <= (float)KSTAGE_TEX_SIDE_MAX);

    if ( ok )
    {
        *n = 1U;
        if ( up >= 1.0f )
        {
            *n = (uint32_t)up;
        }
    }
    return ok;
}

bool kstage_px_turned_size(uint32_t w, uint32_t h, float deg, float sx, float sy, uint32_t *bw,
                           uint32_t *bh)
{
    bool ok = (NULL != bw) && (NULL != bh) && (0U != w) && (0U != h) &&
              (KSTAGE_TEX_SIDE_MAX >= w) && (KSTAGE_TEX_SIDE_MAX >= h) && (0 != isfinite(deg)) &&
              scales_ok(sx, sy);

    if ( ok )
    {
        turn_t const t  = turn_of(deg);
        float const  sw = (float)w * sx;
        float const  sh = (float)h * sy;
        float const  fw = (sw * t.ac) + (sh * t.as);
        float const  fh = (sw * t.as) + (sh * t.ac);
        uint32_t     a  = 0U;
        uint32_t     b  = 0U;

        ok = whole_side(fw, &a) && whole_side(fh, &b);
        if ( ok )
        {
            *bw = a;
            *bh = b;
        }
    }
    return ok;
}

/**
 * @brief Whether a turn's arguments can draw.
 * @param out  The picture.
 * @param land Where the whole turned picture lies, in the picture's pixels.
 * @param src  The source.
 * @param deg  The angle.
 * @return true for a source and a picture with pixels, of formats that go
 *         together, a landing of some size and a finite angle.
 */
static bool turn_ok(const kstage_px_pic_t *out, const kstage_px_rect_t *land,
                    const kstage_px_src_t *src, float deg)
{
    bool ok = (NULL != out) && (NULL != land) && (NULL != src) && (NULL != out->px) &&
              (NULL != src->px) && (0U != out->w) && (0U != out->h) && (0U != src->w) &&
              (0U != src->h) && (src->stride >= src->w) && (KSTAGE_TEX_SIDE_MAX >= src->stride) &&
              (KSTAGE_TEX_SIDE_MAX >= src->h) && (KSTAGE_TEX_SIDE_MAX >= out->w) &&
              (KSTAGE_TEX_SIDE_MAX >= out->h) && (0 < land->w) && (0 < land->h) &&
              (0 != isfinite(deg));

    if ( ok )
    {
        if ( KSTAGE_FMT_A8 == src->fmt )
        {
            ok = (KSTAGE_FMT_A8 == out->fmt);
        }
        else
        {
            ok = (KSTAGE_FMT_BGRA8888 == out->fmt) &&
                 ((KSTAGE_FMT_RGB565 == src->fmt) || (KSTAGE_FMT_BGRA8888 == src->fmt));
        }
    }
    return ok;
}

/**
 * @brief Write one pixel of a turned picture from a source pixel, or nothing.
 * @param out The picture.
 * @param at  The pixel's index in it.
 * @param src The source.
 * @param in  The source pixel's index, or SIZE_MAX for none.
 */
static void turn_put(const kstage_px_pic_t *out, size_t at, const kstage_px_src_t *src, size_t in)
{
    if ( KSTAGE_FMT_A8 == out->fmt )
    {
        uint8_t *const o = (uint8_t *)out->px;

        o[at] = 0U;
        if ( SIZE_MAX != in )
        {
            o[at] = ((const uint8_t *)src->px)[in];
        }
    }
    else
    {
        uint8_t *const o = &((uint8_t *)out->px)[at * KSTAGE_BGRA_BYTES];

        (void)memset(o, 0, KSTAGE_BGRA_BYTES);
        if ( SIZE_MAX == in )
        {
            /* Outside the source: nothing. */
        }
        else if ( KSTAGE_FMT_BGRA8888 == src->fmt )
        {
            (void)memcpy(o, &((const uint8_t *)src->px)[in * KSTAGE_BGRA_BYTES], KSTAGE_BGRA_BYTES);
        }
        else
        {
            uint32_t const c  = ((const uint16_t *)src->px)[in];
            uint32_t const r5 = (c >> PX_R_SHIFT) & PX_5_MASK;
            uint32_t const g6 = (c >> PX_G_SHIFT) & PX_6_MASK;
            uint32_t const b5 = c & PX_5_MASK;

            o[KSTAGE_BGRA_R] = (uint8_t)((r5 << PX_5_DROP) | (r5 >> PX_5_REFILL));
            o[KSTAGE_BGRA_G] = (uint8_t)((g6 << PX_6_DROP) | (g6 >> PX_6_REFILL));
            o[KSTAGE_BGRA_B] = (uint8_t)((b5 << PX_5_DROP) | (b5 >> PX_5_REFILL));
            o[KSTAGE_BGRA_A] = (uint8_t)KSTAGE_OPAQUE;
        }
    }
}

void kstage_px_turn(const kstage_px_pic_t *out, const kstage_px_rect_t *land,
                    const kstage_px_src_t *src, bool across, bool down, float deg, float sx, float sy)
{
    if ( turn_ok(out, land, src, deg) && scales_ok(sx, sy) )
    {
        turn_t const t  = turn_of(deg);
        float const  sw = (float)src->w;
        float const  sh = (float)src->h;
        /* The stretched picture's turned box, then the landing's pixels in it. */
        float const  fw = ((sw * sx) * t.ac) + ((sh * sy) * t.as);
        float const  fh = ((sw * sx) * t.as) + ((sh * sy) * t.ac);
        float const  kx = fw / (float)land->w;
        float const  ky = fh / (float)land->h;

        for ( uint32_t j = 0U; j < out->h; j++ )
        {
            float const qy = (((((float)j - (float)land->y) + PX_CENTRE) * ky) - (fh * PX_CENTRE));

            for ( uint32_t i = 0U; i < out->w; i++ )
            {
                float const qx = (((((float)i - (float)land->x) + PX_CENTRE) * kx) - (fw * PX_CENTRE));
                /* The turn undone, then each axis's stretch, then the mirror:
                 * the source point under the centre. */
                float u   = (((qx * t.c) + (qy * t.s)) / sx) + (sw * PX_CENTRE);
                float v   = (((qy * t.c) - (qx * t.s)) / sy) + (sh * PX_CENTRE);
                size_t in = SIZE_MAX;

                if ( across )
                {
                    u = sw - u;
                }
                if ( down )
                {
                    v = sh - v;
                }
                if ( (u >= 0.0f) && (u < sw) && (v >= 0.0f) && (v < sh) )
                {
                    in = ((size_t)(uint32_t)v * src->stride) + (size_t)(uint32_t)u;
                }
                turn_put(out, ((size_t)j * out->w) + i, src, in);
            }
        }
    }
}
