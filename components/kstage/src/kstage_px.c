/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_px.c
 * @brief The stage's pixel loops: an ellipse's and a rounded rectangle's
 *        coverage, a line marked in a mask, and a picture turned by any angle
 *        into a texture's block.
 *
 * Built at -O2 on the target whatever the app is built for: these loops bake
 * the textures a frame draws.
 *
 * Positions on a mask are 16.16. A round edge's pixel holds the part of it
 * the shape covers, measured on COVER_ROWS rows across the pixel; a line's
 * pixel is marked whole.
 */
#include "kstage_px.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "kstage_node.h"
#include "kstage_num.h"

#define PX_R_SHIFT   11U    /**< Red's place in an RGB565 pixel. */
#define PX_G_SHIFT   5U     /**< Green's place in an RGB565 pixel. */
#define PX_5_MASK    0x1FU  /**< A five-bit channel: red or blue. */
#define PX_6_MASK    0x3FU  /**< A six-bit channel: green. */
#define PX_5_DROP    3U     /**< Bits an 8-bit channel loses to become five. */
#define PX_6_DROP    2U     /**< Bits an 8-bit channel loses to become six. */
#define PX_5_REFILL  2U     /**< A five-bit channel's top bits refill its low three: 5 - 3. */
#define PX_6_REFILL  4U     /**< A six-bit channel's top bits refill its low two: 6 - 2. */
#define PX_BYTE_BITS 8U     /**< Bits of a byte: an RGB565 pixel's high byte's place. */

#define RGB_R_SHIFT  16U    /**< Red's place in 0xRRGGBB. */
#define RGB_G_SHIFT  8U     /**< Green's place in 0xRRGGBB. */
#define BYTE_MASK    0xFFU  /**< One 8-bit channel. */

#define SQRT_TOP_BIT 62U    /**< The highest even bit of a 64-bit number, where a square root starts. */
#define ROUND_DIV    2      /**< Half the divisor, added first, rounds a division to nearest. */
#define ERR_WEIGHT   2      /**< Bresenham's error is weighed doubled against each step. */
#define RRECT_HALVES 2U     /**< A rounded rectangle's radius reaches at most its shorter side over this. */

#define COVER_ROWS      16                                    /**< Rows a pixel's coverage is measured on: one through the middle of each sixteenth of it. */
#define COVER_HALVES    2                                     /**< Halves of a sixteenth or of a step: half of one is its middle. */
#define COVER_ROW_STEP  ((int64_t)KSTAGE_FX_ONE / COVER_ROWS) /**< From one measuring row to the next, 16.16. */
#define COVER_ROW_HALF  (COVER_ROW_STEP / COVER_HALVES)       /**< Half of that, 16.16: the first measuring row's place in the pixel. */
#define COVER_STEPS     16                                    /**< Steps a measuring row's run is laid in across a pixel. */
#define COVER_STEP      ((int64_t)KSTAGE_FX_ONE / COVER_STEPS) /**< One of them, 16.16: a circle's run is a whole number of them at each side. */
#define COVER_HALF_STEP (COVER_STEP / COVER_HALVES)           /**< Half a step: a run's half width is rounded to the nearest step. */
#define COVER_WALK_MAX  32                                    /**< Steps a half width is walked from the last one at most; past them it is found anew. */
#define COVER_WHOLE     ((int64_t)COVER_ROWS * KSTAGE_FX_ONE)  /**< A whole pixel's runs summed over its measuring rows. */
#define COVER_NONE      (-1)                                  /**< A half width where the shape misses a measuring row. */

#define TURN_WHOLE_DEG 360.0f        /**< Degrees of a whole turn. */
#define TURN_HALF_DEG  180.0f        /**< Degrees of a half turn: pi radians. */
#define TURN_PI        3.14159265f   /**< Radians of a half turn. */
#define TURN_SNAP      1.0e-6f       /**< A sine or cosine nearer 0 than this is 0: a quarter turn swaps sides exactly. */
#define SIDE_SLACK     1.0e-3f       /**< How far past a whole pixel a turned side may round and stay that pixel. */
#define SCALE_UNIT     1.0f          /**< A scale's unit: its reciprocal is this over it. */

/** @brief The pixels a call may write: columns x0..x1-1, rows y0..y1-1. */
typedef struct {
    int32_t x0; /**< First column. */
    int32_t y0; /**< First row. */
    int32_t x1; /**< Column past the last. */
    int32_t y1; /**< Row past the last. */
} bounds_t;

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
 * @brief Pack three 8-bit channels into an RGB565 pixel.
 * @param r Red.
 * @param g Green.
 * @param b Blue.
 * @return The pixel.
 */
static uint16_t rgb565_of(uint32_t r, uint32_t g, uint32_t b)
{
    return (uint16_t)(((r >> PX_5_DROP) << PX_R_SHIFT) | ((g >> PX_6_DROP) << PX_G_SHIFT) |
                      (b >> PX_5_DROP));
}

uint16_t kstage_px_rgb565(uint32_t rgb)
{
    return rgb565_of((rgb >> RGB_R_SHIFT) & BYTE_MASK, (rgb >> RGB_G_SHIFT) & BYTE_MASK, rgb & BYTE_MASK);
}

/* ---- Circle and line, into a mask ---- */

/** @brief The mask an ellipse or a line marks. */
typedef struct {
    uint8_t *px; /**< The mask's pixels. */
    uint32_t w;  /**< The mask's width. */
    bounds_t bd; /**< The pixels that may be marked: the whole mask. */
} sink_t;

/**
 * @brief A sink over a mask.
 * @param k    Filled in.
 * @param mask The mask.
 * @return false for a mask that is not one, or has no pixel.
 */
static bool sink_of(sink_t *k, const kstage_px_pic_t *mask)
{
    bool const ok = (NULL != mask) && (NULL != mask->px) && (KSTAGE_FMT_A8 == mask->fmt) &&
                    (0U != mask->w) && (0U != mask->h) && ((uint32_t)INT32_MAX >= mask->w) &&
                    ((uint32_t)INT32_MAX >= mask->h);

    if ( ok )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a block's pixels are untyped, and an A8 mask's are bytes */
        k->px    = (uint8_t *)mask->px;
        k->w     = mask->w;
        k->bd.x0 = 0;
        k->bd.y0 = 0;
        k->bd.x1 = (int32_t)mask->w;
        k->bd.y1 = (int32_t)mask->h;
    }
    return ok;
}

/**
 * @brief Mark columns a..b-1 of one row of a sink whole.
 * @param k The sink.
 * @param y The row, inside its bounds.
 * @param a First column.
 * @param b Column past the last, above @p a.
 */
static void sink_span(const sink_t *k, int32_t y, int32_t a, int32_t b)
{
    uint8_t *const row = &k->px[(size_t)(uint32_t)y * k->w];
    int32_t const  n   = b - a;

    (void)memset(&row[a], (int32_t)KSTAGE_OPAQUE, (size_t)(uint32_t)n);
}

/**
 * @brief Lay a coverage on one pixel of a sink: the pixel keeps the greater
 *        of the two, so a shape laid over another never darkens or lightens
 *        what both cover.
 * @param k The sink.
 * @param y The row, inside its bounds.
 * @param x The column, inside its bounds.
 * @param c The coverage.
 */
static void sink_cover(const sink_t *k, int32_t y, int32_t x, uint8_t c)
{
    uint8_t *const px = &k->px[((size_t)(uint32_t)y * k->w) + (size_t)(uint32_t)x];

    if ( *px < c )
    {
        *px = c;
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
 * @brief A run's half width from its square, rounded to the nearest
 *        COVER_STEP: the most steps @c h, 0 or more, with
 *        (h - COVER_STEP / 2)^2 at most @p d2, walked to from a near one; the
 *        measuring rows of a shape follow one another, so a few steps reach it.
 * @param from A half width, 16.16, a whole number of COVER_STEP, 0 or more.
 * @param d2   The square, 16.16 squared, 0 or more.
 * @return The half width, 16.16, a whole number of COVER_STEP; the same
 *         whatever @p from is.
 */
static int64_t half_walk(int64_t from, int64_t d2)
{
    int64_t h = from;

    while ( ((h + COVER_HALF_STEP) * (h + COVER_HALF_STEP)) <= d2 )
    {
        h += COVER_STEP;
    }
    while ( (0 < h) && (((h - COVER_HALF_STEP) * (h - COVER_HALF_STEP)) > d2) )
    {
        h -= COVER_STEP;
    }
    return h;
}

/**
 * @brief A run's half width from its square, rounded to the nearest
 *        COVER_STEP, with no near one to walk from.
 * @param d2 The square, 16.16 squared, 0 or more.
 * @return half_walk()'s answer.
 */
static int64_t half_of(int64_t d2)
{
    int64_t const h = (int64_t)isqrt64((uint64_t)d2);

    return half_walk(h - (h % COVER_STEP), d2);
}

/**
 * @brief A run's half width from its square, rounded to the nearest
 *        COVER_STEP, from the last measuring row's: walked to when it lies
 *        within COVER_WALK_MAX steps of it, found anew past them, where a
 *        flat ellipse's rows jump far.
 * @param from The last half width, 16.16, a whole number of COVER_STEP, 0 or more.
 * @param d2   The square, 16.16 squared, 0 or more.
 * @return half_walk()'s answer.
 */
static int64_t half_next(int64_t from, int64_t d2)
{
    int64_t const reach = (int64_t)COVER_WALK_MAX * COVER_STEP;
    int64_t const up    = (from + reach) - COVER_HALF_STEP;
    int64_t const down  = (from - reach) + COVER_HALF_STEP;
    bool          jumps = ((up * up) <= d2);
    int64_t       h     = 0;

    if ( (from > reach) && ((down * down) > d2) )
    {
        jumps = true;
    }
    if ( jumps )
    {
        h = half_of(d2);
    }
    else
    {
        h = half_walk(from, d2);
    }
    return h;
}

/** @brief An ellipse being measured, row after row. */
typedef struct {
    int64_t cx;     /**< Centre's column, 16.16. */
    int64_t cy;     /**< Centre's row, 16.16. */
    int64_t rx;     /**< Radius across, 16.16, above 0. */
    int64_t ry;     /**< Radius down, 16.16, above 0. */
    int64_t half;   /**< The last measuring row's half width, 16.16; COVER_NONE before the first. */
    int64_t step_q; /**< COVER_ROW_STEP * rx / ry, rounded down: one measuring row's scaled step. */
    int64_t step_r; /**< What that division leaves, 0 to ry - 1. */
} oval_t;

/** @brief A distance down scaled across, |dy| * rx / ry, as a quotient and what is left. */
typedef struct {
    int64_t q; /**< The quotient, rounded down. */
    int64_t r; /**< What is left, 0 to ry - 1. */
} scaled_t;

/**
 * @brief Scale a distance down across by one division.
 * @param o   The ellipse.
 * @param ady The distance, 16.16, 0 or more.
 * @param out Out: |dy| * rx / ry.
 */
static void scale_seed(const oval_t *o, int64_t ady, scaled_t *out)
{
    int64_t const n = ady * o->rx;

    out->q = n / o->ry;
    out->r = n % o->ry;
}

/**
 * @brief Move a scaled distance one measuring row on, with no division: the
 *        distance grows by COVER_ROW_STEP, or shrinks by it towards the centre.
 * @param o    The ellipse.
 * @param grow true when the distance grows.
 * @param sc   The scaled distance, kept exact.
 */
static void scale_step(const oval_t *o, bool grow, scaled_t *sc)
{
    if ( grow )
    {
        sc->q += o->step_q;
        sc->r += o->step_r;
        if ( sc->r >= o->ry )
        {
            sc->q += 1;
            sc->r -= o->ry;
        }
    }
    else
    {
        sc->q -= o->step_q;
        sc->r -= o->step_r;
        if ( 0 > sc->r )
        {
            sc->q -= 1;
            sc->r += o->ry;
        }
    }
}

/** @brief One pixel row's measure of an ellipse. */
typedef struct {
    int64_t half[COVER_ROWS]; /**< Each measuring row's half width, 16.16; COVER_NONE where it misses. */
    int64_t least;            /**< The narrowest; COVER_NONE when one misses. */
    int64_t most;             /**< The widest; COVER_NONE when all miss. */
} cover_row_t;

/**
 * @brief Measure an ellipse on one row of pixels: its run's half width on
 *        each of the row's COVER_ROWS measuring rows.
 *
 * A measuring row @c dy from the centre is the circle of radius @c rx at
 * |dy| * rx / ry, rounded down, so equal radii measure a circle; every half
 * width is a whole number of sixteenths of a pixel, rounded to nearest.
 *
 * @param o The ellipse; its last half width is kept for the next row.
 * @param y The row.
 * @param m Out: the measure.
 */
static void measure_row(oval_t *o, int32_t y, cover_row_t *m)
{
    int64_t const top    = (int64_t)y * KSTAGE_FX_ONE;
    int64_t const r2     = o->rx * o->rx;
    bool const    circle = (o->rx == o->ry);
    int64_t       dy     = (top + COVER_ROW_HALF) - o->cy;
    bool          seeded = false;
    scaled_t      sc     = { 0, 0 };

    m->least = INT64_MAX;
    m->most  = COVER_NONE;
    for ( int32_t s = 0; s < COVER_ROWS; s++ )
    {
        int64_t ady = dy;
        int64_t h   = COVER_NONE;

        if ( 0 > ady )
        {
            ady = -ady;
        }
        if ( !circle )
        {
            /* One division a row, and one more where the rows cross the
             * centre; between them the scaled distance is stepped exactly. */
            if ( seeded && ((0 > dy) || (dy >= COVER_ROW_STEP)) )
            {
                scale_step(o, (0 <= dy), &sc);
            }
            else
            {
                scale_seed(o, ady, &sc);
                seeded = true;
            }
            ady = sc.q;
        }

        int64_t d2 = COVER_NONE;

        /* Past the radius the row is missed; its square is never taken. */
        if ( o->rx >= ady )
        {
            d2 = r2 - (ady * ady);
        }

        if ( 0 <= d2 )
        {
            if ( 0 > o->half )
            {
                o->half = half_of(d2);
            }
            else
            {
                o->half = half_next(o->half, d2);
            }
            h = o->half;
        }
        m->half[s] = h;
        if ( h < m->least )
        {
            m->least = h;
        }
        if ( h > m->most )
        {
            m->most = h;
        }
        dy += COVER_ROW_STEP;
    }
}

/**
 * @brief The part of one pixel a measured row covers.
 * @param m  The row's measure.
 * @param cx The centre's column, 16.16.
 * @param x  The pixel's column.
 * @return 0 to KSTAGE_OPAQUE: its runs' lengths in the pixel over a whole
 *         pixel's, rounded to nearest.
 */
static uint8_t cover_of(const cover_row_t *m, int64_t cx, int32_t x)
{
    int64_t const left  = (int64_t)x * KSTAGE_FX_ONE;
    int64_t const right = left + KSTAGE_FX_ONE;
    int64_t       sum   = 0;

    for ( int32_t s = 0; s < COVER_ROWS; s++ )
    {
        int64_t const h = m->half[s];

        if ( 0 <= h )
        {
            int64_t a = cx - h;
            int64_t b = cx + h;

            if ( left > a )
            {
                a = left;
            }
            if ( right < b )
            {
                b = right;
            }
            if ( a < b )
            {
                sum += b - a;
            }
        }
    }
    int64_t const c = ((sum * (int64_t)KSTAGE_OPAQUE) + (COVER_WHOLE / ROUND_DIV)) / COVER_WHOLE;

    return (uint8_t)c;
}

/**
 * @brief A pixel's column or row held between two bounds.
 * @param v  The column or row.
 * @param lo The first allowed.
 * @param hi The one past the last allowed, @p lo or more: a span's end.
 * @return @p v, @p lo when it is less, @p hi when it is @p hi or more.
 */
static int32_t held(int64_t v, int32_t lo, int32_t hi)
{
    int32_t c = hi;

    if ( (int64_t)lo > v )
    {
        c = lo;
    }
    else if ( (int64_t)hi > v )
    {
        c = (int32_t)v;
    }
    else
    {
        /* Past the last: the last. */
    }
    return c;
}

/**
 * @brief Lay a measured row's coverage on a sink: the pixels it covers whole
 *        are set in one run, the ones at its two ends pixel by pixel.
 * @param k  The sink.
 * @param y  The row, inside the sink's bounds.
 * @param cx The centre's column, 16.16.
 * @param m  The row's measure, its widest 0 or more.
 */
static void cover_row(const sink_t *k, int32_t y, int64_t cx, const cover_row_t *m)
{
    int32_t const ea = held(floor_px(cx - m->most), k->bd.x0, k->bd.x1);
    int32_t const eb = held(ceil_px(cx + m->most), ea, k->bd.x1);
    int32_t       wa = eb;
    int32_t       wb = eb;

    /* Whole: the pixels inside the narrowest run on every measuring row. */
    if ( 0 < m->least )
    {
        wa = held(ceil_px(cx - m->least), ea, eb);
        wb = held(floor_px(cx + m->least), wa, eb);
    }
    for ( int32_t x = ea; x < wa; x++ )
    {
        sink_cover(k, y, x, cover_of(m, cx, x));
    }
    if ( wa < wb )
    {
        sink_span(k, y, wa, wb);
    }
    for ( int32_t x = wb; x < eb; x++ )
    {
        sink_cover(k, y, x, cover_of(m, cx, x));
    }
}

/**
 * @brief Lay an ellipse's coverage on a sink's bounds: each pixel's part
 *        inside ((x - cx) / rx)^2 + ((y - cy) / ry)^2 <= 1, measured as
 *        kstage_px_ellipse_mask() says.
 *
 * Every product stays in 64 bits: each factor is under 2^31 and a 16.16 step.
 *
 * @param k  The sink.
 * @param cx Centre's column, 16.16.
 * @param cy Centre's row, 16.16.
 * @param rx Radius across, 16.16, above 0.
 * @param ry Radius down, 16.16, above 0.
 */
static void ellipse_into(const sink_t *k, int32_t cx, int32_t cy, int32_t rx, int32_t ry)
{
    oval_t        o  = { cx, cy, rx, ry, COVER_NONE, 0, 0 };
    int32_t const ya = held(floor_px((int64_t)cy - ry), k->bd.y0, k->bd.y1);
    int32_t const yb = held(ceil_px((int64_t)cy + ry), ya, k->bd.y1);
    cover_row_t   m;

    o.step_q = (COVER_ROW_STEP * o.rx) / o.ry;
    o.step_r = (COVER_ROW_STEP * o.rx) % o.ry;
    for ( int32_t y = ya; y < yb; y++ )
    {
        measure_row(&o, y, &m);
        if ( 0 <= m.most )
        {
            cover_row(k, y, o.cx, &m);
        }
    }
}

void kstage_px_ellipse_mask(const kstage_px_pic_t *mask, int32_t cx, int32_t cy, int32_t rx, int32_t ry)
{
    sink_t k;

    if ( (0 < rx) && (0 < ry) )
    {
        if ( sink_of(&k, mask) )
        {
            ellipse_into(&k, cx, cy, rx, ry);
        }
    }
}

/**
 * @brief Lay one corner of a rounded rectangle: the circle about the point
 *        @p r in from both of the corner's edges, on the corner's square.
 * @param k  A sink over the whole mask; its bounds are the square's here.
 * @param x0 The square's first column.
 * @param y0 The square's first row.
 * @param cx The circle's centre column, whole pixels.
 * @param cy The circle's centre row, whole pixels.
 * @param r  The radius, whole pixels, above 0.
 */
static void rrect_corner(sink_t *k, int32_t x0, int32_t y0, int32_t cx, int32_t cy, int32_t r)
{
    k->bd.x0 = x0;
    k->bd.y0 = y0;
    k->bd.x1 = x0 + r;
    k->bd.y1 = y0 + r;
    ellipse_into(k, cx * KSTAGE_FX_ONE, cy * KSTAGE_FX_ONE, r * KSTAGE_FX_ONE, r * KSTAGE_FX_ONE);
}

kode_status_t kstage_px_rrect_mask(uint8_t *a8, uint32_t w, uint32_t h, uint32_t r)
{
    kode_status_t st      = KODE_DENIED;
    uint32_t      shorter = w;

    if ( h < shorter )
    {
        shorter = h;
    }
    if ( (NULL != a8) && (0U != w) && (0U != h) && (KSTAGE_SIDE_MAX >= w) && (KSTAGE_SIDE_MAX >= h) &&
         ((shorter / RRECT_HALVES) >= r) )
    {
        int32_t const wi    = (int32_t)w;
        int32_t const hi    = (int32_t)h;
        int32_t const ri    = (int32_t)r;
        int32_t const below = hi - ri;
        sink_t        k     = { a8, w, { 0, 0, wi, hi } };

        (void)memset(a8, 0, (size_t)w * h);
        /* The cross: whole rows between the corners, and the run between
         * them on a corner's row. */
        for ( int32_t y = 0; y < hi; y++ )
        {
            if ( (ri <= y) && (below > y) )
            {
                sink_span(&k, y, 0, wi);
            }
            else if ( ri < (wi - ri) )
            {
                sink_span(&k, y, ri, wi - ri);
            }
            else
            {
                /* A corner's row with no run between the corners. */
            }
        }
        if ( 0 < ri )
        {
            rrect_corner(&k, 0, 0, ri, ri, ri);
            rrect_corner(&k, wi - ri, 0, wi - ri, ri, ri);
            rrect_corner(&k, 0, below, ri, below, ri);
            rrect_corner(&k, wi - ri, below, wi - ri, below, ri);
        }
        st = KODE_OK;
    }
    return st;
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
 * @brief Mark a line in a sink through the pixels that hold its two ends.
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

        /* Bresenham's walk, both ends marked; a pixel outside is skipped. */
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
                int64_t const e2 = err * ERR_WEIGHT;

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

void kstage_px_line_mask(const kstage_px_pic_t *mask, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    sink_t k;

    if ( (x0 != x1) || (y0 != y1) )
    {
        if ( sink_of(&k, mask) )
        {
            line_into(&k, x0, y0, x1, y1);
        }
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
    return kstage_is_number(sx) && kstage_is_number(sy) && (0.0f < sx) && (0.0f < sy);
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
              (KSTAGE_TEX_SIDE_MAX >= w) && (KSTAGE_TEX_SIDE_MAX >= h) && kstage_is_number(deg) &&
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

        ok = whole_side(fw, &a);
        if ( ok )
        {
            ok = whole_side(fh, &b);
        }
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
              kstage_is_number(deg);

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

/** @brief A turn's two pictures, as bytes. */
typedef struct {
    uint8_t       *out;  /**< The picture written. */
    const uint8_t *in;   /**< The source read. */
    kstage_fmt_t   ofmt; /**< The picture's layout. */
    kstage_fmt_t   ifmt; /**< The source's layout. */
} turn_px_t;

/**
 * @brief Write one pixel of a turned picture from a source pixel, or nothing.
 * @param p  The two pictures.
 * @param at The pixel's index in the picture.
 * @param in The source pixel's index, or SIZE_MAX for none.
 */
static void turn_put(const turn_px_t *p, size_t at, size_t in)
{
    if ( KSTAGE_FMT_A8 == p->ofmt )
    {
        p->out[at] = 0U;
        if ( SIZE_MAX != in )
        {
            p->out[at] = p->in[in];
        }
    }
    else
    {
        uint8_t *const o = &p->out[at * KSTAGE_BGRA_BYTES];

        (void)memset(o, 0, KSTAGE_BGRA_BYTES);
        if ( SIZE_MAX == in )
        {
            /* Outside the source: nothing. */
        }
        else if ( KSTAGE_FMT_BGRA8888 == p->ifmt )
        {
            (void)memcpy(o, &p->in[in * KSTAGE_BGRA_BYTES], KSTAGE_BGRA_BYTES);
        }
        else
        {
            /* An RGB565 pixel lies low byte first. */
            uint8_t const *const two = &p->in[in * KSTAGE_RGB565_BYTES];
            uint32_t const       c   = (uint32_t)two[0] | ((uint32_t)two[1] << PX_BYTE_BITS);
            uint32_t const       r5  = (c >> PX_R_SHIFT) & PX_5_MASK;
            uint32_t const       g6  = (c >> PX_G_SHIFT) & PX_6_MASK;
            uint32_t const       b5  = c & PX_5_MASK;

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
        float const  ix = SCALE_UNIT / sx;
        float const  iy = SCALE_UNIT / sy;
        turn_px_t    p;

        /* cppcheck-suppress misra-c2012-11.5 ; a block's pixels are untyped, and its format says how its bytes lie */
        p.out  = (uint8_t *)out->px;
        /* cppcheck-suppress misra-c2012-11.5 ; a block's pixels are untyped, and its format says how its bytes lie */
        p.in   = (const uint8_t *)src->px;
        p.ofmt = out->fmt;
        p.ifmt = src->fmt;
        for ( uint32_t j = 0U; j < out->h; j++ )
        {
            float const qy = (((((float)j - (float)land->y) + KSTAGE_HALF) * ky) - (fh * KSTAGE_HALF));

            for ( uint32_t i = 0U; i < out->w; i++ )
            {
                float const qx = (((((float)i - (float)land->x) + KSTAGE_HALF) * kx) - (fw * KSTAGE_HALF));
                /* The turn undone, then each axis's stretch, then the mirror:
                 * the source point under the centre. */
                float u   = (((qx * t.c) + (qy * t.s)) * ix) + (sw * KSTAGE_HALF);
                float v   = (((qy * t.c) - (qx * t.s)) * iy) + (sh * KSTAGE_HALF);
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
                turn_put(&p, ((size_t)j * out->w) + i, in);
            }
        }
    }
}
