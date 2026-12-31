/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_compose_pieces.c
 * @brief The copies the accelerator may never end, and the pieces such a copy runs as.
 *
 * The accelerator may never end a copy whose last unit holds exactly its
 * FIFO's 1,536 bits and is not the only one (ESP-IDF v6.1's ppa_srm.c bypasses
 * the units' order only under that). The driver's arithmetic is restated here
 * as ppa_srm.c writes it, scale in a whole part and a fraction; the pieces are
 * checked against it, against each other, and pixel by pixel against the
 * whole by a model of the board's scaler as the bench measured it: bilinear,
 * each output pixel's centre mapped back to the source, clamped at the
 * block's edges, 8-bit channels rounded, RGB888 with no fourth, RGB565 widened by a shift and
 * narrowed by truncation, computed from the source's start and then turned
 * and mirrored.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "kdrv_compose.h"
#include "kdrv_compose_check.h"
#include "kdrv_compose_frame.h"

#define GLASS_W    410U  /* the widest block a copy lands */
#define GLASS_H    502U  /* the tallest */
#define SMALL      64U   /* the scaled sweeps' longest side, in source pixels */
#define THIN       8U    /* the thin sweeps' shorter side */
#define FRAG       16U   /* ppa_srm.c's PPA_LL_SRM_SCALING_FRAG_MAX */
#define FIFO_BITS  1536U /* 12 * 128 */
#define MODEL_MAX  (64U * 1024U)  /* the largest landed block the sweeps draw */
#define UNWRITTEN  0xFFFFFFFFU
#define CHANS      4U    /* a pixel's channels in the model */
#define CH_BITS    8U    /* a channel's bits */
#define CH_MASK    0xFFU
#define HASH_COL   73856093U   /* spread a source place into a pixel */
#define HASH_ROW   19349663U
#define HASH_MUL   2654435761U
#define R5_SHIFT   11U   /* RGB565: red's place and green's */
#define G6_SHIFT   5U
#define MASK5      0x1FU
#define MASK6      0x3FU
#define WIDEN5     3U    /* a 5-bit channel widens by 3 bits, a 6-bit one by 2 */
#define WIDEN6     2U
#define HALF_PX    (2U * FRAG)  /* a scale this many sixteenths lands half a source pixel on a place */
#define FLIPS      4U    /* no mirror, across, down, both */
#define SEAM_W     16U   /* the widest block the sweeps meet with no seamless cut */
#define MBS        2U    /* the two macro blocks */

static const uint8_t  FMTS[] = { (uint8_t)KDRV_COMPOSE_FMT_RGB565, (uint8_t)KDRV_COMPOSE_FMT_BGRA8888,
                                 (uint8_t)KDRV_COMPOSE_FMT_RGB888 };
static const uint32_t MB[MBS] = { KDRV_COMPOSE_MB_ROWS16, KDRV_COMPOSE_MB_ROWS32 };

static uint8_t   s_px[4];   /* a source is never read: the model makes its pixels */
static uint32_t *s_whole;   /* the model's destinations, as wide as the last cut's right edge */
static uint32_t *s_parts;
static uint8_t  *s_owner;   /* which piece wrote each place last */
static uint32_t  s_stride;  /* their places a row */
static uint8_t   s_fmt;     /* the format the model draws in */

/** @brief ppa_srm.c's DIG-734 decision, as it is written there, with the bypass's "<" turned to "==". */
static bool driver_unended(uint32_t w, uint32_t h, uint32_t sx, uint32_t sy, uint8_t fmt, uint32_t mb)
{
    uint32_t const xi     = sx / FRAG;
    uint32_t const xf     = sx % FRAG;
    uint32_t const yi     = sy / FRAG;
    uint32_t const yf     = sy % FRAG;
    uint32_t const w_out  = (w * xi) + ((w * xf) / FRAG);
    uint32_t       div    = 64U;
    uint32_t       bits   = 16U;
    uint32_t       w_left;
    uint32_t       h_in_left;
    uint32_t       h_left;

    if ( KDRV_COMPOSE_FMT_BGRA8888 == fmt )
    {
        div  = 32U;
        bits = 32U;
    }
    else if ( KDRV_COMPOSE_FMT_RGB888 == fmt )
    {
        div  = 32U;
        bits = 24U;
    }
    else
    {
        /* RGB565 */
    }
    w_left = w_out % div;
    if ( 0U == w_left )
    {
        w_left = div;
    }
    h_in_left = h % mb;
    if ( 0U == h_in_left )
    {
        h_in_left = mb;
    }
    h_left = (h_in_left * yi) + ((h_in_left * yf) / FRAG);
    return ((w_out > div) || (h > mb)) && ((w_left * h_left * bits) == FIFO_BITS);
}

/**
 * @brief A copy of a @p w by @p h block of the source from @p fx, @p fy, landing at
 *        @p x, @p y, its clip the landed block less @p trim places on each side, and its cut.
 * @return false when nothing of it lands inside the clip.
 */
static bool copy_clipped(uint32_t w, uint32_t h, uint16_t sx, uint16_t sy, uint8_t turns, uint8_t flags,
                         uint16_t fx, uint16_t fy, uint16_t x, uint16_t y, const uint16_t trim[4],
                         kdrv_compose_pass_t *pass, kdrv_compose_cut_t *cut)
{
    kdrv_compose_pic_t const  src  = { .px = s_px, .bytes = (uint32_t)sizeof(s_px), .w = 1U, .h = 1U };
    kdrv_compose_rect_t const from = { fx, fy, (uint16_t)w, (uint16_t)h };
    bool                      ok   = false;

    TEST_ASSERT_TRUE(kdrv_compose_pass_make(pass, KDRV_COMPOSE_PASS_COPY, x, y, &src, &from));
    pass->sx    = sx;
    pass->sy    = sy;
    pass->turns = turns;
    pass->flags = flags;
    TEST_ASSERT_TRUE(kdrv_compose_pass_whole(pass));
    if ( (((uint32_t)trim[0] + trim[2]) < pass->clip.w) && (((uint32_t)trim[1] + trim[3]) < pass->clip.h) )
    {
        pass->clip.x = (uint16_t)(pass->clip.x + trim[0]);
        pass->clip.y = (uint16_t)(pass->clip.y + trim[1]);
        pass->clip.w = (uint16_t)(pass->clip.w - trim[0] - trim[2]);
        pass->clip.h = (uint16_t)(pass->clip.h - trim[1] - trim[3]);
        ok           = kdrv_compose_cut(pass, cut);
    }
    return ok;
}

/** @brief A copy of a @p w by @p h block at 0, 0, cut whole, as a frame's pass is. */
static void copy_of(uint32_t w, uint32_t h, uint16_t sx, uint16_t sy, uint8_t turns, uint8_t flags,
                    kdrv_compose_pass_t *pass, kdrv_compose_cut_t *cut)
{
    static const uint16_t NONE[4] = { 0U, 0U, 0U, 0U };

    TEST_ASSERT_TRUE(copy_clipped(w, h, sx, sy, turns, flags, 0U, 0U, 0U, 0U, NONE, pass, cut));
}

/** @brief Whether a landed block holds the place @p x, @p y. */
static bool holds(const kdrv_compose_cut_t *c, uint32_t x, uint32_t y)
{
    return (x >= c->x) && (x < ((uint32_t)c->x + c->w)) && (y >= c->y) && (y < ((uint32_t)c->y + c->h));
}

/**
 * @brief The pieces of a cut copy, checked by geometry: one piece, the cut, for a copy the
 *        driver ends; two for one it may never end, neither unended, their source blocks
 *        splitting the cut's on one side, each landing as large as its block lands, inside
 *        the cut's landed block, which they cover between them.
 * @return How many pieces.
 */
static uint32_t pieces_checked(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                               uint8_t fmt, uint32_t mb, kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES])
{
    bool const     never = driver_unended(cut->from.w, cut->from.h, pass->sx, pass->sy, fmt, mb);
    uint32_t const n     = kdrv_compose_pieces(pass, cut, fmt, mb, piece);

    TEST_ASSERT_EQUAL(never, kdrv_compose_unended(cut->from.w, cut->from.h, pass->sx, pass->sy, fmt, mb));
    if ( !never )
    {
        TEST_ASSERT_EQUAL_UINT32(1U, n);
        TEST_ASSERT_EQUAL_MEMORY(cut, &piece[0], sizeof(*cut));
    }
    else
    {
        uint32_t landed = 0U;

        TEST_ASSERT_EQUAL_UINT32(KDRV_COMPOSE_PIECES, n);
        for ( uint32_t i = 0U; i < n; i++ )
        {
            kdrv_compose_cut_t const *p = &piece[i];
            uint32_t                  w = 0U;
            uint32_t                  h = 0U;

            TEST_ASSERT_FALSE(driver_unended(p->from.w, p->from.h, pass->sx, pass->sy, fmt, mb));
            kdrv_compose_landed(&p->from, pass->sx, pass->sy, pass->turns, &w, &h);
            TEST_ASSERT_EQUAL_UINT32(w, p->w);
            TEST_ASSERT_EQUAL_UINT32(h, p->h);
            TEST_ASSERT_TRUE((0U != w) && (0U != h));
            TEST_ASSERT_TRUE(holds(cut, p->x, p->y));
            TEST_ASSERT_TRUE(holds(cut, ((uint32_t)p->x + w) - 1U, ((uint32_t)p->y + h) - 1U));
            TEST_ASSERT_TRUE((p->from.x >= cut->from.x) && (p->from.y >= cut->from.y));
            TEST_ASSERT_TRUE(((uint32_t)p->from.x + p->from.w) <= ((uint32_t)cut->from.x + cut->from.w));
            TEST_ASSERT_TRUE(((uint32_t)p->from.y + p->from.h) <= ((uint32_t)cut->from.y + cut->from.h));
            landed += w * h;
        }
        /* One side is cut: the other is the cut's whole in both. */
        if ( piece[0].from.w == cut->from.w )
        {
            TEST_ASSERT_EQUAL_UINT16(cut->from.w, piece[1].from.w);
            TEST_ASSERT_TRUE(((uint32_t)piece[0].from.h + piece[1].from.h) >= cut->from.h);
        }
        else
        {
            TEST_ASSERT_EQUAL_UINT16(cut->from.h, piece[0].from.h);
            TEST_ASSERT_EQUAL_UINT16(cut->from.h, piece[1].from.h);
            TEST_ASSERT_TRUE(((uint32_t)piece[0].from.w + piece[1].from.w) >= cut->from.w);
        }
        /* Two blocks inside the cut's that hold its two far corners between them cover it. */
        TEST_ASSERT_TRUE(landed >= ((uint32_t)cut->w * cut->h));
        TEST_ASSERT_TRUE(holds(&piece[0], cut->x, cut->y) || holds(&piece[1], cut->x, cut->y));
        TEST_ASSERT_TRUE(holds(&piece[0], ((uint32_t)cut->x + cut->w) - 1U, ((uint32_t)cut->y + cut->h) - 1U)
                         || holds(&piece[1], ((uint32_t)cut->x + cut->w) - 1U,
                                  ((uint32_t)cut->y + cut->h) - 1U));
    }
    return n;
}

/** @brief A source pixel's channels, as the scaler reads them in the model's format. */
static void src_px(uint32_t col, uint32_t row, uint32_t ch[CHANS])
{
    uint32_t const h = ((col * HASH_COL) ^ (row * HASH_ROW)) * HASH_MUL;

    if ( (uint8_t)KDRV_COMPOSE_FMT_RGB565 == s_fmt )
    {
        ch[0] = ((h >> R5_SHIFT) & MASK5) << WIDEN5;
        ch[1] = ((h >> G6_SHIFT) & MASK6) << WIDEN6;
        ch[2] = (h & MASK5) << WIDEN5;
        ch[3] = 0U;
    }
    else
    {
        for ( uint32_t k = 0U; k < CHANS; k++ )
        {
            ch[k] = (h >> (k * CH_BITS)) & CH_MASK;
        }
        if ( (uint8_t)KDRV_COMPOSE_FMT_RGB888 == s_fmt )
        {
            ch[CHANS - 1U] = 0U;
        }
    }
}

/**
 * @brief Where one output pixel samples along one side, from the block's start: its centre
 *        mapped back, (j + 1/2) * 16 / s - 1/2 source pixels, clamped to the block.
 * @param j   The output pixel, from the source's start.
 * @param s   The side's scale.
 * @param len Its source pixels.
 * @param i   Receives the source pixel before it.
 * @param a   Receives the weight of the one after, in 2 * s ths.
 */
static void model_at(uint32_t j, uint32_t s, uint32_t len, uint32_t *i, uint32_t *a)
{
    uint32_t const twice = ((2U * j) + 1U) * FRAG;

    *i = 0U;
    *a = 0U;
    if ( twice > s )
    {
        *i = (twice - s) / (2U * s);
        *a = (twice - s) % (2U * s);
    }
    if ( *i >= (len - 1U) )
    {
        *i = len - 1U;
        *a = 0U;
    }
}

/** @brief One channel of a place: the four source pixels weighed, rounded, then narrowed. */
static uint32_t model_mix(uint32_t q[2][2][CHANS], uint32_t k, uint32_t ax, uint32_t ay, uint32_t dx,
                          uint32_t dy)
{
    uint64_t const sum = ((uint64_t)q[0][0][k] * (dx - ax) * (dy - ay)) + ((uint64_t)q[0][1][k] * ax * (dy - ay))
                         + ((uint64_t)q[1][0][k] * (dx - ax) * ay) + ((uint64_t)q[1][1][k] * ax * ay);
    uint64_t const all = (uint64_t)dx * dy;
    uint32_t       val = (uint32_t)((sum + (all / 2U)) / all);

    if ( (uint8_t)KDRV_COMPOSE_FMT_RGB565 == s_fmt )
    {
        /* Narrowed back by truncation. */
        if ( 1U == k )
        {
            val = (val >> WIDEN6) << WIDEN6;
        }
        else
        {
            val = (val >> WIDEN5) << WIDEN5;
        }
    }
    return val;
}

/**
 * @brief Draw a block as the board's scaler does: bilinear from the source's start, then
 *        turned and mirrored; a place holds its channels packed. @p who marks the places
 *        it writes, when the owners are kept.
 */
static void model_draw(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *c, uint32_t *dst,
                       uint8_t who)
{
    /* As kdrv_compose_check.c's cut takes a turn, then the mirrors. */
    static const bool BACK_X[KDRV_COMPOSE_TURNS] = { false, false, true, true };
    static const bool BACK_Y[KDRV_COMPOSE_TURNS] = { false, true, true, false };
    uint32_t const t      = pass->turns;
    bool const     odd    = (0U != (t % 2U));
    bool const     back_x = (BACK_X[t] != (0U != (pass->flags & KDRV_COMPOSE_MIRROR_X)));
    bool const     back_y = (BACK_Y[t] != (0U != (pass->flags & KDRV_COMPOSE_MIRROR_Y)));
    uint32_t       len_x  = c->from.w;
    uint32_t       len_y  = c->from.h;
    uint32_t       s_x    = pass->sx;
    uint32_t       s_y    = pass->sy;

    if ( odd )
    {
        len_x = c->from.h;
        len_y = c->from.w;
        s_x   = pass->sy;
        s_y   = pass->sx;
    }
    for ( uint32_t v = 0U; v < c->h; v++ )
    {
        uint32_t jy = v;
        uint32_t iy;
        uint32_t ay;

        if ( back_y )
        {
            jy = (c->h - 1U) - v;
        }
        model_at(jy, s_y, len_y, &iy, &ay);
        for ( uint32_t u = 0U; u < c->w; u++ )
        {
            uint32_t const at  = (((uint32_t)c->y + v) * s_stride) + c->x + u;
            uint32_t       jx  = u;
            uint32_t       ix;
            uint32_t       ax;
            uint32_t       q[2][2][CHANS];
            uint32_t       out = 0U;

            if ( back_x )
            {
                jx = (c->w - 1U) - u;
            }
            model_at(jx, s_x, len_x, &ix, &ax);
            for ( uint32_t b = 0U; b < 2U; b++ )
            {
                for ( uint32_t r = 0U; r < 2U; r++ )
                {
                    uint32_t kx = ix + r;
                    uint32_t ky = iy + b;

                    if ( kx >= len_x )
                    {
                        kx = len_x - 1U;
                    }
                    if ( ky >= len_y )
                    {
                        ky = len_y - 1U;
                    }
                    if ( odd )
                    {
                        src_px((uint32_t)c->from.x + ky, (uint32_t)c->from.y + kx, q[b][r]);
                    }
                    else
                    {
                        src_px((uint32_t)c->from.x + kx, (uint32_t)c->from.y + ky, q[b][r]);
                    }
                }
            }
            for ( uint32_t k = 0U; k < CHANS; k++ )
            {
                out |= model_mix(q, k, ax, ay, 2U * s_x, 2U * s_y) << (k * CH_BITS);
            }
            dst[at] = out;
            if ( NULL != s_owner )
            {
                s_owner[at] = who;
            }
        }
    }
}

/** @brief What the model finds when it draws a copy whole and in its pieces. */
typedef struct {
    uint32_t diff;  /**< Places that differ. */
    uint32_t far;   /**< Of them, those landing more than half a source pixel from the seam. */
    uint32_t most;  /**< The largest channel difference, 8-bit. */
} seam_t;

/**
 * @brief Whether another piece wrote a place within @p reach of the place at @p x, @p y
 *        along the cut: the places that land within half a source pixel of the seam.
 */
static bool by_seam(uint32_t x, uint32_t y, const kdrv_compose_cut_t *cut, bool along_x, uint32_t reach)
{
    uint32_t const at   = (y * s_stride) + x;
    bool           seam = false;

    for ( uint32_t k = 1U; (k <= reach) && (!seam); k++ )
    {
        if ( along_x )
        {
            seam = ((x >= ((uint32_t)cut->x + k)) && (s_owner[at - k] != s_owner[at]))
                   || (((x + k) < ((uint32_t)cut->x + cut->w)) && (s_owner[at + k] != s_owner[at]));
        }
        else
        {
            seam = ((y >= ((uint32_t)cut->y + k)) && (s_owner[at - (k * s_stride)] != s_owner[at]))
                   || (((y + k) < ((uint32_t)cut->y + cut->h)) && (s_owner[at + (k * s_stride)] != s_owner[at]));
        }
    }
    return seam;
}

/** @brief The largest of four channels' differences between two packed places. */
static uint32_t most_apart(uint32_t a, uint32_t b)
{
    uint32_t most = 0U;

    for ( uint32_t k = 0U; k < CHANS; k++ )
    {
        uint32_t const ca = (a >> (k * CH_BITS)) & CH_MASK;
        uint32_t const cb = (b >> (k * CH_BITS)) & CH_MASK;
        uint32_t       d  = ca - cb;

        if ( cb > ca )
        {
            d = cb - ca;
        }
        if ( d > most )
        {
            most = d;
        }
    }
    return most;
}

/**
 * @brief The pieces, drawn in order by the model, against the whole drawn by it, in @p fmt:
 *        every place the whole writes is written; the places that differ, those of them
 *        away from the seam, and the largest channel difference.
 */
static seam_t model_moved(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                          const kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES], uint32_t n, uint8_t fmt)
{
    seam_t       r     = { 0U, 0U, 0U };
    size_t const cells = (size_t)((uint32_t)cut->x + cut->w) * ((uint32_t)cut->y + cut->h);
    bool const   cols  = (piece[0].from.h == piece[1].from.h) && (piece[0].from.y == piece[1].from.y);
    bool const   along = (cols != (0U != (pass->turns % 2U)));
    uint32_t     reach = (pass->sy + HALF_PX - 1U) / HALF_PX;

    if ( cols )
    {
        reach = (pass->sx + HALF_PX - 1U) / HALF_PX;
    }
    free(s_whole);
    free(s_parts);
    free(s_owner);
    s_fmt    = fmt;
    s_stride = (uint32_t)cut->x + cut->w;
    s_whole  = (uint32_t *)malloc(cells * sizeof(uint32_t));
    s_parts  = (uint32_t *)malloc(cells * sizeof(uint32_t));
    s_owner  = NULL;
    TEST_ASSERT_NOT_NULL(s_whole);
    TEST_ASSERT_NOT_NULL(s_parts);
    (void)memset(s_whole, 0xFF, cells * sizeof(uint32_t));
    (void)memset(s_parts, 0xFF, cells * sizeof(uint32_t));
    model_draw(pass, cut, s_whole, 0U);
    s_owner = (uint8_t *)calloc(cells, 1U);
    TEST_ASSERT_NOT_NULL(s_owner);
    for ( uint32_t i = 0U; i < n; i++ )
    {
        model_draw(pass, &piece[i], s_parts, (uint8_t)i);
    }
    for ( uint32_t y = cut->y; y < ((uint32_t)cut->y + cut->h); y++ )
    {
        for ( uint32_t x = cut->x; x < ((uint32_t)cut->x + cut->w); x++ )
        {
            uint32_t const at = (y * s_stride) + x;

            TEST_ASSERT_NOT_EQUAL_UINT32_MESSAGE(UNWRITTEN, s_parts[at], "a place of the whole is left unwritten");
            if ( s_whole[at] != s_parts[at] )
            {
                uint32_t const d = most_apart(s_whole[at], s_parts[at]);

                r.diff++;
                if ( (n < KDRV_COMPOSE_PIECES) || (!by_seam(x, y, cut, along, reach)) )
                {
                    r.far++;
                }
                if ( d > r.most )
                {
                    r.most = d;
                }
            }
        }
    }
    return r;
}

/** @brief The scale along the source side a copy's pieces cut, and whether the cut is seamless. */
static uint32_t cut_scale(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                          const kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES], bool *seamless)
{
    uint32_t s    = pass->sx;
    uint32_t from = (uint32_t)piece[1].from.x - cut->from.x;

    if ( (piece[0].from.w == piece[1].from.w) && (piece[0].from.x == piece[1].from.x) )
    {
        s    = pass->sy;
        from = (uint32_t)piece[1].from.y - cut->from.y;
    }
    *seamless = (0U == ((from * s) % FRAG));
    return s;
}

/**
 * @brief Check one copy's pieces by geometry and, landing small enough, by the model: at
 *        the same size and scaled down the pieces write the whole's pixels; scaled up they
 *        may differ only within half a source pixel of the seam. A seamed cut, its grid moved, is a block no wider
 *        than SEAM_W at a scale that is not a whole one.
 * @return true when the pieces' cut is seamed.
 */
static bool one_checked(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut, uint8_t fmt,
                        uint32_t mb)
{
    kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES];
    uint32_t const     n      = pieces_checked(pass, cut, fmt, mb, piece);
    bool               seamed = false;

    if ( KDRV_COMPOSE_PIECES == n )
    {
        bool           seamless = false;
        uint32_t const s        = cut_scale(pass, cut, piece, &seamless);

        seamed = !seamless;
        if ( seamed )
        {
            TEST_ASSERT_TRUE(cut->from.w <= SEAM_W);
            TEST_ASSERT_TRUE(0U != (s % FRAG));
        }
        else if ( ((uint32_t)cut->w * cut->h) <= MODEL_MAX )
        {
            seam_t const r = model_moved(pass, cut, piece, n, fmt);

            TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, r.far, "a piece differs away from the seam");
            if ( s <= FRAG )
            {
                TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, r.diff, "a piece differs at the same size or smaller");
            }
        }
        else
        {
            /* Too large to draw here: its geometry is checked. */
        }
    }
    return seamed;
}

TEST_CASE("a copy may never end when its last unit holds exactly the FIFO's bits in more than one",
          "[kdrv_compose]")
{
    uint8_t const rgb = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
    uint8_t const bgr = (uint8_t)KDRV_COMPOSE_FMT_BGRA8888;
    uint8_t const px24 = (uint8_t)KDRV_COMPOSE_FMT_RGB888;
    uint16_t const one = (uint16_t)KDRV_COMPOSE_SCALE_ONE;

    /* What the board did: 195 x 192 and 131 x 64 hung with the driver as it is. */
    TEST_ASSERT_TRUE(kdrv_compose_unended(195U, 192U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(131U, 64U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(67U, 32U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE_MESSAGE(kdrv_compose_unended(3U, 64U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32),
                             "more than one unit down is enough");
    /* Under it the driver bypasses the units' order; over it the FIFO is never short. */
    TEST_ASSERT_FALSE(kdrv_compose_unended(194U, 192U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(196U, 192U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(195U, 191U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE_MESSAGE(kdrv_compose_unended(3U, 32U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32),
                              "one unit is never cut");
    TEST_ASSERT_FALSE(kdrv_compose_unended(48U, 2U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    /* At 32 bits a pixel the unit is 32 columns wide. */
    TEST_ASSERT_TRUE(kdrv_compose_unended(35U, 16U, one, one, bgr, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(44U, 4U, one, one, bgr, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(3U, 16U, one, one, bgr, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(35U, 16U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    /* The macro block decides the last unit's rows. */
    TEST_ASSERT_FALSE(kdrv_compose_unended(195U, 192U, one, one, rgb, KDRV_COMPOSE_MB_ROWS16));
    TEST_ASSERT_TRUE(kdrv_compose_unended(70U, 48U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(198U, 192U, one, one, rgb, KDRV_COMPOSE_MB_ROWS16));
    TEST_ASSERT_FALSE(kdrv_compose_unended(198U, 192U, one, one, rgb, KDRV_COMPOSE_MB_ROWS32));
    /* A scale counts as the driver counts it, rounded down: 82 x 38 at twice lands 164 x 76. */
    TEST_ASSERT_TRUE(kdrv_compose_unended(82U, 38U, 32U, 32U, bgr, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(106U, 74U, 11U, 11U, bgr, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(82U, 38U, 32U, 32U, rgb, KDRV_COMPOSE_MB_ROWS32));
    /* At 24 bits the unit is 32 columns too, and 64 pixels fill the FIFO. */
    TEST_ASSERT_TRUE(kdrv_compose_unended(66U, 32U, one, one, px24, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(36U, 16U, one, one, px24, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(410U, 502U, one, one, px24, KDRV_COMPOSE_MB_ROWS32)
                     == driver_unended(410U, 502U, FRAG, FRAG, px24, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(35U, 16U, one, one, px24, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(4U, 16U, one, one, px24, KDRV_COMPOSE_MB_ROWS32));
}

TEST_CASE("every block up to the glass at the same size, every depth and macro blocks: ended and covered",
          "[kdrv_compose]")
{
    uint32_t split = 0U;

    for ( uint32_t f = 0U; f < (sizeof(FMTS) / sizeof(FMTS[0])); f++ )
    {
        for ( uint32_t m = 0U; m < MBS; m++ )
        {
            for ( uint32_t w = 1U; w <= GLASS_W; w++ )
            {
                for ( uint32_t h = 1U; h <= GLASS_H; h++ )
                {
                    kdrv_compose_pass_t pass;
                    kdrv_compose_cut_t  cut;
                    kdrv_compose_cut_t  piece[KDRV_COMPOSE_PIECES];

                    copy_of(w, h, (uint16_t)KDRV_COMPOSE_SCALE_ONE, (uint16_t)KDRV_COMPOSE_SCALE_ONE, 0U,
                            0U, &pass, &cut);
                    if ( KDRV_COMPOSE_PIECES == pieces_checked(&pass, &cut, FMTS[f], MB[m], piece) )
                    {
                        split++;
                    }
                }
            }
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(split > 0U, "some blocks at the same size may never end");
}

TEST_CASE("at the same size the strip lands as the last unit's columns and one more, else the last rows",
          "[kdrv_compose]")
{
    uint8_t const       rgb = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
    kdrv_compose_pass_t pass;
    kdrv_compose_cut_t  cut;
    kdrv_compose_cut_t  piece[KDRV_COMPOSE_PIECES];

    /* The race's sky tile: 195 % 64 leaves 3 columns, so the strip is 4. */
    copy_of(195U, 192U, (uint16_t)KDRV_COMPOSE_SCALE_ONE, (uint16_t)KDRV_COMPOSE_SCALE_ONE, 0U, 0U,
            &pass, &cut);
    TEST_ASSERT_EQUAL_UINT32(2U, kdrv_compose_pieces(&pass, &cut, rgb, KDRV_COMPOSE_MB_ROWS32, piece));
    TEST_ASSERT_EQUAL_UINT16(191U, piece[0].from.w);
    TEST_ASSERT_EQUAL_UINT16(0U, piece[0].x);
    TEST_ASSERT_EQUAL_UINT16(191U, piece[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(4U, piece[1].from.w);
    TEST_ASSERT_EQUAL_UINT16(191U, piece[1].x);
    TEST_ASSERT_EQUAL_UINT16(192U, piece[1].from.h);

    /* 67 x 32 is one unit down: a strip of the last unit's 3 columns alone would end too,
     * and the strip is still 4. */
    copy_of(67U, 32U, (uint16_t)KDRV_COMPOSE_SCALE_ONE, (uint16_t)KDRV_COMPOSE_SCALE_ONE, 0U, 0U,
            &pass, &cut);
    TEST_ASSERT_EQUAL_UINT32(2U, kdrv_compose_pieces(&pass, &cut, rgb, KDRV_COMPOSE_MB_ROWS32, piece));
    TEST_ASSERT_EQUAL_UINT16(63U, piece[0].from.w);
    TEST_ASSERT_EQUAL_UINT16(4U, piece[1].from.w);

    /* Turned twice the source's start lands at the right: the strip lands at the left. */
    copy_of(195U, 192U, (uint16_t)KDRV_COMPOSE_SCALE_ONE, (uint16_t)KDRV_COMPOSE_SCALE_ONE, 2U, 0U,
            &pass, &cut);
    TEST_ASSERT_EQUAL_UINT32(2U, kdrv_compose_pieces(&pass, &cut, rgb, KDRV_COMPOSE_MB_ROWS32, piece));
    TEST_ASSERT_EQUAL_UINT16(0U, piece[0].from.x);
    TEST_ASSERT_EQUAL_UINT16(191U, piece[0].w);
    TEST_ASSERT_EQUAL_UINT16(4U, piece[0].x);
    TEST_ASSERT_EQUAL_UINT16(191U, piece[1].from.x);
    TEST_ASSERT_EQUAL_UINT16(0U, piece[1].x);

    /* Only the last unit's columns wide: 3 x 64 is cut by rows, 32 % 32 and one more. */
    copy_of(3U, 64U, (uint16_t)KDRV_COMPOSE_SCALE_ONE, (uint16_t)KDRV_COMPOSE_SCALE_ONE, 0U, 0U,
            &pass, &cut);
    TEST_ASSERT_EQUAL_UINT32(2U, kdrv_compose_pieces(&pass, &cut, rgb, KDRV_COMPOSE_MB_ROWS32, piece));
    TEST_ASSERT_EQUAL_UINT16(3U, piece[0].from.w);
    TEST_ASSERT_EQUAL_UINT16(31U, piece[0].from.h);
    TEST_ASSERT_EQUAL_UINT16(31U, piece[1].from.y);
    TEST_ASSERT_EQUAL_UINT16(33U, piece[1].from.h);
    TEST_ASSERT_EQUAL_UINT16(31U, piece[1].y);
}

TEST_CASE("blocks up to 64 by 64 at every two scales: ended pieces, seamed only when narrow",
          "[kdrv_compose]")
{
    uint32_t split  = 0U;
    uint32_t seamed = 0U;

    for ( uint32_t f = 0U; f < (sizeof(FMTS) / sizeof(FMTS[0])); f++ )
    {
        for ( uint32_t sx = KDRV_COMPOSE_SCALE_MIN; sx <= KDRV_COMPOSE_SCALE_MAX; sx++ )
        {
            for ( uint32_t sy = KDRV_COMPOSE_SCALE_MIN; sy <= KDRV_COMPOSE_SCALE_MAX; sy++ )
            {
                for ( uint32_t w = 1U; w <= SMALL; w++ )
                {
                    for ( uint32_t h = 1U; h <= SMALL; h++ )
                    {
                        uint32_t const lw = (w * sx) / FRAG;
                        uint32_t const lh = (h * sy) / FRAG;

                        if ( (0U != lw) && (0U != lh) && (lw <= GLASS_W) && (lh <= GLASS_H)
                            && driver_unended(w, h, sx, sy, FMTS[f], KDRV_COMPOSE_MB_ROWS32) )
                        {
                            kdrv_compose_pass_t pass;
                            kdrv_compose_cut_t  cut;

                            copy_of(w, h, (uint16_t)sx, (uint16_t)sy, 0U, 0U, &pass, &cut);
                            split++;
                            if ( one_checked(&pass, &cut, FMTS[f], KDRV_COMPOSE_MB_ROWS32) )
                            {
                                seamed++;
                            }
                        }
                    }
                }
            }
        }
    }
    TEST_ASSERT_TRUE(split > 0U);
    TEST_ASSERT_TRUE_MESSAGE((seamed * 20U) < split, "under one in twenty is seamed");
}

TEST_CASE("at the engine's sixteenths, every turn and mirror, both macro blocks, square and thin blocks",
          "[kdrv_compose]")
{
    uint32_t split  = 0U;
    uint32_t seamed = 0U;

    for ( uint32_t f = 0U; f < (sizeof(FMTS) / sizeof(FMTS[0])); f++ )
    {
        for ( uint32_t m = 0U; m < MBS; m++ )
        {
            for ( uint32_t s = KDRV_COMPOSE_SCALE_MIN; s <= KDRV_COMPOSE_SCALE_MAX; s++ )
            {
                for ( uint32_t o = 0U; o < (KDRV_COMPOSE_TURNS * FLIPS); o++ )
                {
                    uint8_t const turns = (uint8_t)(o / FLIPS);
                    uint8_t const flip  = (uint8_t)(o % FLIPS);

                    /* Square up to 64, then thin: 8 rows or fewer across the glass, and the turn. */
                    for ( uint32_t i = 0U; i < ((SMALL * SMALL) + (2U * THIN * GLASS_H)); i++ )
                    {
                        uint32_t w = (i % SMALL) + 1U;
                        uint32_t h = (i / SMALL) + 1U;

                        if ( i >= (SMALL * SMALL) )
                        {
                            uint32_t const j = i - (SMALL * SMALL);

                            w = (j % GLASS_H) + 1U;
                            h = ((j / GLASS_H) % THIN) + 1U;
                            if ( j >= (THIN * GLASS_H) )
                            {
                                h = w;
                                w = ((j / GLASS_H) % THIN) + 1U;
                            }
                        }
                        if ( (0U != ((w * s) / FRAG)) && (0U != ((h * s) / FRAG)) && (((w * s) / FRAG) <= GLASS_H)
                            && (((h * s) / FRAG) <= GLASS_H) && (w <= GLASS_H) && (h <= GLASS_H)
                            && driver_unended(w, h, s, s, FMTS[f], MB[m]) )
                        {
                            kdrv_compose_pass_t pass;
                            kdrv_compose_cut_t  cut;

                            copy_of(w, h, (uint16_t)s, (uint16_t)s, turns, flip, &pass, &cut);
                            split++;
                            if ( one_checked(&pass, &cut, FMTS[f], MB[m]) )
                            {
                                seamed++;
                            }
                        }
                    }
                }
            }
        }
    }
    TEST_ASSERT_TRUE(split > 0U);
    TEST_ASSERT_TRUE_MESSAGE((seamed * 20U) < split, "under one in twenty is seamed");
}

TEST_CASE("clipped copies, read from inside the source and landed away from the corner, cut alike",
          "[kdrv_compose]")
{
    static const uint16_t SCALES[] = { 11U, 16U, 20U, 24U, 32U, 203U };
    static const uint16_t TRIMS[][4] = { { 0U, 0U, 0U, 0U }, { 1U, 0U, 0U, 0U }, { 0U, 3U, 5U, 0U },
                                         { 7U, 2U, 1U, 9U } };
    uint32_t split = 0U;

    for ( uint32_t f = 0U; f < (sizeof(FMTS) / sizeof(FMTS[0])); f++ )
    {
        for ( uint32_t m = 0U; m < MBS; m++ )
        {
            for ( uint32_t k = 0U; k < (sizeof(SCALES) / sizeof(SCALES[0])); k++ )
            {
                for ( uint32_t o = 0U; o < (KDRV_COMPOSE_TURNS * FLIPS); o++ )
                {
                    for ( uint32_t t = 0U; t < (sizeof(TRIMS) / sizeof(TRIMS[0])); t++ )
                    {
                        for ( uint32_t w = 2U; w <= SMALL; w++ )
                        {
                            for ( uint32_t h = 2U; h <= SMALL; h++ )
                            {
                                kdrv_compose_pass_t pass;
                                kdrv_compose_cut_t  cut;
                                uint32_t const      s = SCALES[k];

                                if ( (((w * s) / FRAG) <= (GLASS_W / 2U)) && (((h * s) / FRAG) <= (GLASS_H / 2U))
                                    && copy_clipped(w, h, (uint16_t)s, (uint16_t)s, (uint8_t)(o / FLIPS),
                                                    (uint8_t)(o % FLIPS), 3U, 5U, 17U, 9U, TRIMS[t], &pass, &cut)
                                    && driver_unended(cut.from.w, cut.from.h, s, s, FMTS[f], MB[m]) )
                                {
                                    (void)one_checked(&pass, &cut, FMTS[f], MB[m]);
                                    split++;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    TEST_ASSERT_TRUE(split > 0U);
}

TEST_CASE("pieces turned, mirrored and scaled write the whole's pixels, scaled up all but by the seam",
          "[kdrv_compose]")
{
    /* Blocks the driver may never end, at the same size into RGB565 and RGB888 and scaled into BGRA8888,
     * as the race's scratch pictures are: width, height, scales, format. */
    static const uint16_t SHAPES[][5] = {
        { 195U, 192U, 16U, 16U, 0U }, { 131U, 64U, 16U, 16U, 0U }, { 3U, 64U, 16U, 16U, 0U },
        { 67U, 32U, 16U, 16U, 0U },   { 3U, 96U, 16U, 16U, 0U },   { 259U, 96U, 16U, 16U, 0U },
        { 70U, 48U, 16U, 16U, 0U },   { 82U, 38U, 32U, 32U, 1U },  { 106U, 74U, 11U, 11U, 1U },
        { 51U, 101U, 14U, 13U, 1U },  { 65U, 101U, 12U, 12U, 1U }, { 44U, 74U, 14U, 14U, 1U },
        { 66U, 32U, 16U, 16U, 3U },   { 196U, 112U, 16U, 16U, 3U }, { 72U, 40U, 16U, 16U, 3U },
        { 34U, 64U, 16U, 16U, 3U },
    };
    uint32_t runs = 0U;

    for ( uint32_t i = 0U; i < (sizeof(SHAPES) / sizeof(SHAPES[0])); i++ )
    {
        uint8_t const fmt = (uint8_t)SHAPES[i][4];

        TEST_ASSERT_TRUE(kdrv_compose_unended(SHAPES[i][0], SHAPES[i][1], SHAPES[i][2], SHAPES[i][3], fmt,
                                              KDRV_COMPOSE_MB_ROWS32));
        for ( uint8_t turns = 0U; turns < (uint8_t)KDRV_COMPOSE_TURNS; turns++ )
        {
            for ( uint8_t flip = 0U; flip < (uint8_t)FLIPS; flip++ )
            {
                kdrv_compose_pass_t pass;
                kdrv_compose_cut_t  cut;
                kdrv_compose_cut_t  piece[KDRV_COMPOSE_PIECES];
                uint32_t            n;
                bool                seamless = false;
                seam_t              r;

                copy_of(SHAPES[i][0], SHAPES[i][1], SHAPES[i][2], SHAPES[i][3], turns, flip, &pass, &cut);
                n = pieces_checked(&pass, &cut, fmt, KDRV_COMPOSE_MB_ROWS32, piece);
                TEST_ASSERT_EQUAL_UINT32(KDRV_COMPOSE_PIECES, n);
                r = model_moved(&pass, &cut, piece, n, fmt);
                TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, r.far, "a piece differs away from the seam");
                if ( cut_scale(&pass, &cut, piece, &seamless) <= FRAG )
                {
                    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, r.diff, "a seam shows");
                }
                TEST_ASSERT_TRUE(seamless);
                runs++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT32((sizeof(SHAPES) / sizeof(SHAPES[0])) * KDRV_COMPOSE_TURNS * FLIPS, runs);
}

TEST_CASE("a mirrored copy scaled up: cut from the source's start it differs beside the seam alone",
          "[kdrv_compose]")
{
    /* 7 source columns at 24/16, mirror X, lands 10 places. Cut after 4 source columns,
     * 4 * 24 / 16 = 6 lands whole: the second piece's 3 columns sample on the whole's grid
     * and land at the left. Cut after 3, aligned only counted from the landing side
     * (4 * 24 / 16 from the far end), its grid moves by half a place through it. */
    kdrv_compose_pass_t pass;
    kdrv_compose_cut_t  cut;
    kdrv_compose_cut_t  piece[KDRV_COMPOSE_PIECES];
    seam_t              r;

    copy_of(7U, 2U, 24U, (uint16_t)KDRV_COMPOSE_SCALE_ONE, 0U, (uint8_t)KDRV_COMPOSE_MIRROR_X, &pass, &cut);
    TEST_ASSERT_EQUAL_UINT16(10U, cut.w);
    piece[0]        = cut;
    piece[0].from.w = 4U;
    piece[0].x      = 4U;
    piece[0].w      = 6U;
    piece[1]        = cut;
    piece[1].from.x = 4U;
    piece[1].from.w = 3U;
    piece[1].w      = 4U;
    r               = model_moved(&pass, &cut, piece, KDRV_COMPOSE_PIECES, (uint8_t)KDRV_COMPOSE_FMT_BGRA8888);
    TEST_ASSERT_EQUAL_UINT32(0U, r.far);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, r.diff);
    piece[0].from.w = 3U;
    piece[0].x      = 6U;
    piece[0].w      = 4U;
    piece[1].from.x = 3U;
    piece[1].from.w = 4U;
    piece[1].w      = 6U;
    r               = model_moved(&pass, &cut, piece, KDRV_COMPOSE_PIECES, (uint8_t)KDRV_COMPOSE_FMT_BGRA8888);
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, r.far);
}

TEST_CASE("long thin blocks at uneven scales take a seamed cut, landing ended and covered",
          "[kdrv_compose]")
{
    /* Width, height, scale, turns, mirrors, format, macro block: no aligned cut ends both. */
    static const uint16_t SHAPES[][7] = {
        { 13U, 161U, 203U, 2U, 1U, 1U, 16U },
        { 8U, 97U, 201U, 1U, 0U, 1U, 16U },
    };

    for ( uint32_t i = 0U; i < (sizeof(SHAPES) / sizeof(SHAPES[0])); i++ )
    {
        kdrv_compose_pass_t pass;
        kdrv_compose_cut_t  cut;
        kdrv_compose_cut_t  piece[KDRV_COMPOSE_PIECES];
        uint32_t            n;
        bool                seamless = true;

        copy_of(SHAPES[i][0], SHAPES[i][1], SHAPES[i][2], SHAPES[i][2], (uint8_t)SHAPES[i][3],
                (uint8_t)SHAPES[i][4], &pass, &cut);
        TEST_ASSERT_TRUE(driver_unended(SHAPES[i][0], SHAPES[i][1], SHAPES[i][2], SHAPES[i][2],
                                        (uint8_t)SHAPES[i][5], SHAPES[i][6]));
        n = pieces_checked(&pass, &cut, (uint8_t)SHAPES[i][5], SHAPES[i][6], piece);
        TEST_ASSERT_EQUAL_UINT32(KDRV_COMPOSE_PIECES, n);
        (void)cut_scale(&pass, &cut, piece, &seamless);
        TEST_ASSERT_FALSE_MESSAGE(seamless, "the cut is seamed");
    }
}
