/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_compose_pieces.c
 * @brief The copies the accelerator never ends, and the pieces such a copy runs as.
 *
 * The accelerator does not end a copy whose last unit holds exactly its
 * FIFO's 1,536 bits and is not the only one (ESP-IDF v6.1's ppa_srm.c bypasses
 * the units' order only under that). The driver's arithmetic is restated here
 * as ppa_srm.c writes it, scale in a whole part and a fraction; the pieces are
 * checked against it, against each other, and pixel by pixel against the
 * whole by a model of the scaler that samples each piece from its own start.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kdrv_compose.h"
#include "kdrv_compose_check.h"
#include "kdrv_compose_frame.h"

#define GLASS_W    410U  /* the widest block a copy lands */
#define GLASS_H    502U  /* the tallest */
#define SMALL      64U   /* the scaled sweeps' longest side, in source pixels */
#define FRAG       16U   /* ppa_srm.c's PPA_LL_SRM_SCALING_FRAG_MAX */
#define FIFO_BITS  1536U /* 12 * 128 */
#define MODEL_W    512U  /* the model's destination */
#define MODEL_H    512U
#define UNWRITTEN  0xFFFFFFFFU
#define FLIPS      4U    /* no mirror, across, down, both */

static uint8_t  s_px[4];                       /* a source is never read: its pixels are its places */
static uint32_t s_whole[MODEL_W * MODEL_H];
static uint32_t s_parts[MODEL_W * MODEL_H];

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

/** @brief A copy of a @p w by @p h block at 0, 0, cut whole, as a frame's pass is. */
static void copy_of(uint32_t w, uint32_t h, uint16_t sx, uint16_t sy, uint8_t turns, uint8_t flags,
                    kdrv_compose_pass_t *pass, kdrv_compose_cut_t *cut)
{
    kdrv_compose_pic_t const  src  = { .px = s_px, .bytes = (uint32_t)sizeof(s_px), .w = 1U, .h = 1U };
    kdrv_compose_rect_t const from = { 0U, 0U, (uint16_t)w, (uint16_t)h };

    TEST_ASSERT_TRUE(kdrv_compose_pass_make(pass, KDRV_COMPOSE_PASS_COPY, 0U, 0U, &src, &from));
    pass->sx    = sx;
    pass->sy    = sy;
    pass->turns = turns;
    pass->flags = flags;
    TEST_ASSERT_TRUE(kdrv_compose_pass_whole(pass));
    TEST_ASSERT_TRUE(kdrv_compose_cut(pass, cut));
}

/** @brief Whether a landed block holds the place @p x, @p y. */
static bool holds(const kdrv_compose_cut_t *c, uint32_t x, uint32_t y)
{
    return (x >= c->x) && (x < ((uint32_t)c->x + c->w)) && (y >= c->y) && (y < ((uint32_t)c->y + c->h));
}

/**
 * @brief The pieces of a cut copy, checked by geometry: one piece, the cut, for a copy the
 *        driver ends; two for one it never ends, neither unended, their source blocks
 *        splitting the cut's on one side, each landing as large as its block lands, inside
 *        the cut's landed block, which they cover between them.
 * @return How many pieces.
 */
static uint32_t pieces_checked(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                               uint8_t fmt, kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES])
{
    bool const     never = driver_unended(cut->from.w, cut->from.h, pass->sx, pass->sy, fmt,
                                          KDRV_COMPOSE_MB_ROWS32);
    uint32_t const n     = kdrv_compose_pieces(pass, cut, fmt, KDRV_COMPOSE_MB_ROWS32, piece);

    TEST_ASSERT_EQUAL(never, kdrv_compose_unended(cut->from.w, cut->from.h, pass->sx, pass->sy, fmt,
                                                  KDRV_COMPOSE_MB_ROWS32));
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

            TEST_ASSERT_FALSE(driver_unended(p->from.w, p->from.h, pass->sx, pass->sy, fmt,
                                             KDRV_COMPOSE_MB_ROWS32));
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
        TEST_ASSERT_TRUE(holds(&piece[0], cut->x, cut->y));
        TEST_ASSERT_TRUE(holds(&piece[1], ((uint32_t)cut->x + cut->w) - 1U,
                               ((uint32_t)cut->y + cut->h) - 1U));
    }
    return n;
}

/**
 * @brief Draw a piece as the model scaler does: each landed place takes the source pixel its
 *        own place counts to from the piece's start, nearest, from the far end along a side
 *        that lands from it; the value is the pixel's place in the source.
 */
static void model_draw(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *c, uint32_t *dst)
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
        uint32_t ky = (v * FRAG) / s_y;

        if ( back_y )
        {
            ky = len_y - 1U - ky;
        }
        for ( uint32_t u = 0U; u < c->w; u++ )
        {
            uint32_t kx = (u * FRAG) / s_x;
            uint32_t col;
            uint32_t row;

            if ( back_x )
            {
                kx = len_x - 1U - kx;
            }
            col = (uint32_t)c->from.x + kx;
            row = (uint32_t)c->from.y + ky;
            if ( odd )
            {
                col = (uint32_t)c->from.x + ky;
                row = (uint32_t)c->from.y + kx;
            }
            dst[(((uint32_t)c->y + v) * MODEL_W) + c->x + u] = (row * GLASS_W) + col;
        }
    }
}

/** @brief How far apart two places are. */
static uint32_t apart(uint32_t a, uint32_t b)
{
    uint32_t d = a - b;

    if ( b > a )
    {
        d = b - a;
    }
    return d;
}

/**
 * @brief The pieces, drawn in order by the model, against the whole: every place the whole
 *        writes is written, and a place that differs holds the whole's source pixel's
 *        neighbour along one side, never more than one source pixel away.
 * @return How many places differ.
 */
static uint32_t model_moved(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                            const kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES], uint32_t n)
{
    uint32_t diff = 0U;

    TEST_ASSERT_TRUE((((uint32_t)cut->x + cut->w) <= MODEL_W) && (((uint32_t)cut->y + cut->h) <= MODEL_H));
    for ( uint32_t y = 0U; y < cut->h; y++ )
    {
        uint32_t const at = (((uint32_t)cut->y + y) * MODEL_W) + cut->x;

        (void)memset(&s_whole[at], 0xFF, (size_t)cut->w * sizeof(s_whole[0]));
        (void)memset(&s_parts[at], 0xFF, (size_t)cut->w * sizeof(s_parts[0]));
    }
    model_draw(pass, cut, s_whole);
    for ( uint32_t i = 0U; i < n; i++ )
    {
        model_draw(pass, &piece[i], s_parts);
    }
    for ( uint32_t y = 0U; y < cut->h; y++ )
    {
        for ( uint32_t x = 0U; x < cut->w; x++ )
        {
            uint32_t const at = ((((uint32_t)cut->y + y) * MODEL_W) + cut->x) + x;
            uint32_t const a  = s_whole[at];
            uint32_t const b  = s_parts[at];

            TEST_ASSERT_NOT_EQUAL_UINT32_MESSAGE(UNWRITTEN, b, "a place of the whole is left unwritten");
            if ( a != b )
            {
                uint32_t const dr = apart(a / GLASS_W, b / GLASS_W);
                uint32_t const dc = apart(a % GLASS_W, b % GLASS_W);

                TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, dr + dc, "a piece's pixel is more than one away");
                diff++;
            }
        }
    }
    return diff;
}

TEST_CASE("a copy is never ended when its last unit holds exactly the FIFO's bits in more than one",
          "[kdrv_compose]")
{
    uint8_t const rgb = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
    uint8_t const bgr = (uint8_t)KDRV_COMPOSE_FMT_BGRA8888;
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
    /* A scale counts as the driver counts it, rounded down: 82 x 38 at twice lands 164 x 76. */
    TEST_ASSERT_TRUE(kdrv_compose_unended(82U, 38U, 32U, 32U, bgr, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_TRUE(kdrv_compose_unended(106U, 74U, 11U, 11U, bgr, KDRV_COMPOSE_MB_ROWS32));
    TEST_ASSERT_FALSE(kdrv_compose_unended(82U, 38U, 32U, 32U, rgb, KDRV_COMPOSE_MB_ROWS32));
}

TEST_CASE("every block up to the glass at the same size, both depths: the pieces are ended and cover it",
          "[kdrv_compose]")
{
    static const uint8_t FMTS[] = { (uint8_t)KDRV_COMPOSE_FMT_RGB565, (uint8_t)KDRV_COMPOSE_FMT_BGRA8888 };
    uint32_t split = 0U;

    for ( uint32_t f = 0U; f < (sizeof(FMTS) / sizeof(FMTS[0])); f++ )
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
                if ( KDRV_COMPOSE_PIECES == pieces_checked(&pass, &cut, FMTS[f], piece) )
                {
                    split++;
                }
            }
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(split > 0U, "some blocks at the same size are never ended");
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

    /* Turned twice the strip lands first, at the left. */
    copy_of(195U, 192U, (uint16_t)KDRV_COMPOSE_SCALE_ONE, (uint16_t)KDRV_COMPOSE_SCALE_ONE, 2U, 0U,
            &pass, &cut);
    TEST_ASSERT_EQUAL_UINT32(2U, kdrv_compose_pieces(&pass, &cut, rgb, KDRV_COMPOSE_MB_ROWS32, piece));
    TEST_ASSERT_EQUAL_UINT16(191U, piece[0].from.x);
    TEST_ASSERT_EQUAL_UINT16(4U, piece[0].w);
    TEST_ASSERT_EQUAL_UINT16(4U, piece[1].x);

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

TEST_CASE("blocks up to 64 by 64 at every two scales: ended pieces, seamed only when small",
          "[kdrv_compose]")
{
    static const uint8_t FMTS[] = { (uint8_t)KDRV_COMPOSE_FMT_RGB565, (uint8_t)KDRV_COMPOSE_FMT_BGRA8888 };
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

                        if ( (0U != lw) && (0U != lh) && (lw <= MODEL_W) && (lh <= MODEL_H)
                            && driver_unended(w, h, sx, sy, FMTS[f], KDRV_COMPOSE_MB_ROWS32) )
                        {
                            kdrv_compose_pass_t pass;
                            kdrv_compose_cut_t  cut;
                            kdrv_compose_cut_t  piece[KDRV_COMPOSE_PIECES];
                            uint32_t            at;

                            copy_of(w, h, (uint16_t)sx, (uint16_t)sy, 0U, 0U, &pass, &cut);
                            (void)pieces_checked(&pass, &cut, FMTS[f], piece);
                            split++;
                            /* Seamless: the second piece starts on a whole output pixel's source pixel. */
                            at = (uint32_t)piece[1].from.x * sx;
                            if ( piece[1].from.w == cut.from.w )
                            {
                                at = (uint32_t)piece[1].from.y * sy;
                            }
                            if ( 0U != (at % FRAG) )
                            {
                                /* No source pixel inside it lands on a whole output pixel:
                                 * a block of a few source pixels. */
                                seamed++;
                                TEST_ASSERT_TRUE((w < (2U * FRAG)) && (h < (2U * FRAG)));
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

TEST_CASE("pieces turned, mirrored and scaled write the whole's pixels, each place once or the same twice",
          "[kdrv_compose]")
{
    /* Blocks the driver never ends, at the same size into RGB565 and scaled into BGRA8888,
     * as the race's scratch pictures are: width, height, scales, format. */
    static const uint16_t SHAPES[][5] = {
        { 195U, 192U, 16U, 16U, 0U }, { 131U, 64U, 16U, 16U, 0U }, { 3U, 64U, 16U, 16U, 0U },
        { 67U, 32U, 16U, 16U, 0U },   { 3U, 96U, 16U, 16U, 0U },   { 259U, 96U, 16U, 16U, 0U },
        { 70U, 48U, 16U, 16U, 0U },   { 82U, 38U, 32U, 32U, 1U },  { 106U, 74U, 11U, 11U, 1U },
        { 51U, 101U, 14U, 13U, 1U },  { 65U, 101U, 12U, 12U, 1U }, { 44U, 74U, 14U, 14U, 1U },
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

                copy_of(SHAPES[i][0], SHAPES[i][1], SHAPES[i][2], SHAPES[i][3], turns, flip, &pass, &cut);
                n = pieces_checked(&pass, &cut, fmt, piece);
                TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, model_moved(&pass, &cut, piece, n), "a seam shows");
                runs++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT32((sizeof(SHAPES) / sizeof(SHAPES[0])) * KDRV_COMPOSE_TURNS * FLIPS, runs);
}

TEST_CASE("every unended block up to 64 by 64 at the engine's sixteenths, turned: seamless ones draw the whole",
          "[kdrv_compose]")
{
    uint8_t const rgb    = (uint8_t)KDRV_COMPOSE_FMT_RGB565;
    uint32_t      drawn  = 0U;
    uint32_t      seamed = 0U;

    for ( uint32_t s = KDRV_COMPOSE_SCALE_MIN; s <= (2U * KDRV_COMPOSE_SCALE_ONE); s++ )
    {
        for ( uint32_t w = 1U; w <= SMALL; w++ )
        {
            for ( uint32_t h = 1U; h <= SMALL; h++ )
            {
                if ( driver_unended(w, h, s, s, rgb, KDRV_COMPOSE_MB_ROWS32) && (0U != ((w * s) / FRAG))
                    && (0U != ((h * s) / FRAG)) )
                {
                    uint8_t const       turns = (uint8_t)((w + h) % KDRV_COMPOSE_TURNS);
                    uint8_t const       flip  = (uint8_t)((w * h) % FLIPS);
                    kdrv_compose_pass_t pass;
                    kdrv_compose_cut_t  cut;
                    kdrv_compose_cut_t  piece[KDRV_COMPOSE_PIECES];
                    uint32_t            n;

                    copy_of(w, h, (uint16_t)s, (uint16_t)s, turns, flip, &pass, &cut);
                    n = pieces_checked(&pass, &cut, rgb, piece);
                    if ( 0U != model_moved(&pass, &cut, piece, n) )
                    {
                        seamed++;
                    }
                    drawn++;
                }
            }
        }
    }
    TEST_ASSERT_TRUE(drawn > 0U);
    TEST_ASSERT_TRUE_MESSAGE((seamed * 100U) < drawn, "under one in a hundred is seamed");
}
