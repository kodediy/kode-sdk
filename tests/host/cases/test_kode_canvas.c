/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_canvas.c
 * @brief The canvas rasterizer alone: exact pixels, clipping and colours.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "kode.h"
#include "kode_screen_priv.h"
#include "raster_support.h"

/** @brief Canary pixels on each side of the grid. */
#define GUARD_WORDS 32U

/** @brief The most pixels a fixture holds. */
#define GRID_MAX 256U

/** @brief What a guard pixel reads while untouched. */
#define CANARY 0xA5A5A5U

/** @brief The ink the cases draw with: three channels no two alike, and as a pixel. */
#define INK_RGB 0xF85A13U
#define INK     kode_raster_px(INK_RGB)

/** @brief Characters of a failure message. */
#define MSG_BYTES 96U

/** @brief The grid and its guards. */
static kode_raster_px_t s_store[GUARD_WORDS + GRID_MAX + GUARD_WORDS];

/** @brief The grid inside s_store. */
static kode_raster_t s_grid;

/** @brief Make a blank grid of @p w by @p h with fresh guards. */
static void grid_make(uint32_t w, uint32_t h)
{
    TEST_ASSERT_TRUE((w * h) <= GRID_MAX);
    for ( uint32_t i = 0U; (uint32_t)(sizeof(s_store) / sizeof(s_store[0])) > i; i++ )
    {
        s_store[i] = kode_raster_px(CANARY);
    }
    s_grid.px = &s_store[GUARD_WORDS];
    s_grid.w  = w;
    s_grid.h  = h;
    for ( uint32_t i = 0U; (w * h) > i; i++ )
    {
        s_grid.px[i] = kode_raster_px(0U);
    }
}

/** @brief Fail unless both guard bands are untouched. */
static void guards_hold(void)
{
    for ( uint32_t i = 0U; GUARD_WORDS > i; i++ )
    {
        TEST_ASSERT_EQUAL_HEX32(CANARY, px_rgb(s_store[i]));
        TEST_ASSERT_EQUAL_HEX32(CANARY, px_rgb(s_store[GUARD_WORDS + GRID_MAX + i]));
    }
    for ( uint32_t i = s_grid.w * s_grid.h; GRID_MAX > i; i++ )
    {
        TEST_ASSERT_EQUAL_HEX32(CANARY, px_rgb(s_grid.px[i]));
    }
}

/** @brief Fail unless the grid reads as the rows: '#' is INK, '.' is black. */
static void picture(const char *const *rows, uint32_t n)
{
    TEST_ASSERT_EQUAL_UINT32(s_grid.h, n);
    for ( uint32_t y = 0U; y < n; y++ )
    {
        TEST_ASSERT_EQUAL_UINT32(s_grid.w, (uint32_t)strlen(rows[y]));
        for ( uint32_t x = 0U; x < s_grid.w; x++ )
        {
            char msg[MSG_BYTES];

            (void)snprintf(msg, sizeof(msg), "pixel (%" PRIu32 ", %" PRIu32 ")", x, y);
            if ( '#' == rows[y][x] )
            {
                TEST_ASSERT_EQUAL_HEX32_MESSAGE(INK_RGB, px_rgb(s_grid.px[(y * s_grid.w) + x]), msg);
            }
            else
            {
                TEST_ASSERT_EQUAL_HEX32_MESSAGE(0U, px_rgb(s_grid.px[(y * s_grid.w) + x]), msg);
            }
        }
    }
    guards_hold();
}

/** @brief The number of rows in a picture. */
#define ROWS(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

/* ---- Colours --------------------------------------------------------------- */

TEST_CASE("a colour becomes its three bytes, blue first", "[kode_canvas_t]")
{
    const kode_raster_px_t px = kode_raster_px(0x123456U);

    TEST_ASSERT_EQUAL_UINT(3U, sizeof(px));
    TEST_ASSERT_EQUAL_HEX8(0x56U, ((const uint8_t *)&px)[0]);
    TEST_ASSERT_EQUAL_HEX8(0x34U, ((const uint8_t *)&px)[1]);
    TEST_ASSERT_EQUAL_HEX8(0x12U, ((const uint8_t *)&px)[2]);
    TEST_ASSERT_EQUAL_HEX32(KODE_BLUE, px_rgb(kode_raster_px(KODE_BLUE)));
    TEST_ASSERT_EQUAL_HEX32(KODE_YELLOW, px_rgb(kode_raster_px(KODE_YELLOW)));
    /* The top byte is not a colour. */
    TEST_ASSERT_EQUAL_HEX32(0x00FF00U, px_rgb(kode_raster_px(0xAB00FF00U)));
}

TEST_CASE("an RGB565 pixel is widened with its own top bits, so a full channel stays full", "[kode_canvas_t]")
{
    TEST_ASSERT_EQUAL_HEX32(0xFF0000U, px_rgb(kode_raster_px_of_565(0xF800U)));
    TEST_ASSERT_EQUAL_HEX32(0x00FF00U, px_rgb(kode_raster_px_of_565(0x07E0U)));
    TEST_ASSERT_EQUAL_HEX32(0x0000FFU, px_rgb(kode_raster_px_of_565(0x001FU)));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFU, px_rgb(kode_raster_px_of_565(0xFFFFU)));
    TEST_ASSERT_EQUAL_HEX32(0x000000U, px_rgb(kode_raster_px_of_565(0x0000U)));
    /* 16, 32, 16: 0x84, 0x82, 0x84. */
    TEST_ASSERT_EQUAL_HEX32(0x848284U, px_rgb(kode_raster_px_of_565(0x8410U)));
}

/* ---- Clear and point ---------------------------------------------------------- */

TEST_CASE("clear fills every pixel and nothing else", "[kode_canvas_t]")
{
    grid_make(7U, 5U);
    kode_raster_clear(&s_grid, INK);
    for ( uint32_t i = 0U; (7U * 5U) > i; i++ )
    {
        TEST_ASSERT_EQUAL_HEX32(INK_RGB, px_rgb(s_grid.px[i]));
    }
    guards_hold();
}

TEST_CASE("a point sets one pixel, and one off the canvas is skipped at every edge", "[kode_canvas_t]")
{
    grid_make(6U, 4U);
    kode_raster_point(&s_grid, 0, 0, INK);
    kode_raster_point(&s_grid, 5, 3, INK);
    kode_raster_point(&s_grid, 2, 1, INK);
    static const char *const rows[] = {
        "#.....",
        "..#...",
        "......",
        ".....#",
    };
    picture(rows, ROWS(rows));

    kode_raster_point(&s_grid, -1, 0, INK);
    kode_raster_point(&s_grid, 6, 0, INK);
    kode_raster_point(&s_grid, 0, -1, INK);
    kode_raster_point(&s_grid, 0, 4, INK);
    kode_raster_point(&s_grid, -1, -1, INK);
    kode_raster_point(&s_grid, 6, 4, INK);
    kode_raster_point(&s_grid, KODE_DRAW_RANGE, -KODE_DRAW_RANGE, INK);
    picture(rows, ROWS(rows));
}

/* ---- Lines ----------------------------------------------------------------------- */

TEST_CASE("a diagonal line takes one pixel per column", "[kode_canvas_t]")
{
    grid_make(8U, 8U);
    kode_raster_line(&s_grid, 0, 0, 4, 4, INK);
    static const char *const rows[] = {
        "#.......",
        ".#......",
        "..#.....",
        "...#....",
        "....#...",
        "........",
        "........",
        "........",
    };
    picture(rows, ROWS(rows));

    grid_make(8U, 8U);
    kode_raster_line(&s_grid, 6, 1, 2, 5, INK);
    static const char *const back[] = {
        "........",
        "......#.",
        ".....#..",
        "....#...",
        "...#....",
        "..#.....",
        "........",
        "........",
    };
    picture(back, ROWS(back));
}

TEST_CASE("a shallow line and a steep one round to the nearest pixel", "[kode_canvas_t]")
{
    grid_make(8U, 8U);
    kode_raster_line(&s_grid, 0, 0, 5, 2, INK);
    static const char *const shallow[] = {
        "##......",
        "..##....",
        "....##..",
        "........",
        "........",
        "........",
        "........",
        "........",
    };
    picture(shallow, ROWS(shallow));

    grid_make(8U, 8U);
    kode_raster_line(&s_grid, 0, 0, 2, 5, INK);
    static const char *const steep[] = {
        "#.......",
        "#.......",
        ".#......",
        ".#......",
        "..#.....",
        "..#.....",
        "........",
        "........",
    };
    picture(steep, ROWS(steep));
}

TEST_CASE("a line half way between two pixels takes the one further along", "[kode_canvas_t]")
{
    grid_make(8U, 4U);
    kode_raster_line(&s_grid, 0, 0, 4, 2, INK);
    static const char *const forward[] = {
        "#.......",
        ".##.....",
        "...##...",
        "........",
    };
    picture(forward, ROWS(forward));

    grid_make(8U, 4U);
    kode_raster_line(&s_grid, 4, 2, 0, 0, INK);
    static const char *const backward[] = {
        "##......",
        "..##....",
        "....#...",
        "........",
    };
    picture(backward, ROWS(backward));
}

TEST_CASE("horizontal, vertical and zero-length lines", "[kode_canvas_t]")
{
    grid_make(6U, 5U);
    kode_raster_line(&s_grid, 1, 1, 4, 1, INK);
    kode_raster_line(&s_grid, 2, 4, 2, 2, INK);
    kode_raster_line(&s_grid, 5, 0, 5, 0, INK);
    static const char *const rows[] = {
        ".....#",
        ".####.",
        "..#...",
        "..#...",
        "..#...",
    };
    picture(rows, ROWS(rows));
}

/**
 * @brief The textbook Bresenham loop, plotting into @p seen (w by h bytes).
 *
 * Written out here as the reference the rasterizer is held to: error term,
 * two compares, no closed form.
 */
static void ref_line(uint8_t *seen, int32_t w, int32_t h,
                     int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    int32_t dx = x1 - x0;
    int32_t dy = y1 - y0;
    int32_t sx = 1;
    int32_t sy = 1;

    if ( 0 > dx )
    {
        dx = -dx;
        sx = -1;
    }
    if ( 0 < dy )
    {
        dy = -dy;      /* the textbook keeps the vertical run negative */
    }
    if ( y1 < y0 )
    {
        sy = -1;
    }
    int32_t err = dx + dy;
    int32_t x = x0;
    int32_t y = y0;
    bool done = false;

    while ( !done )
    {
        if ( (0 <= x) && (x < w) && (0 <= y) && (y < h) )
        {
            seen[(y * w) + x] = 1U;
        }
        if ( (x == x1) && (y == y1) )
        {
            done = true;
        }
        else
        {
            const int32_t e2 = 2 * err;

            if ( e2 >= dy )
            {
                err += dy;
                x += sx;
            }
            if ( e2 <= dx )
            {
                err += dx;
                y += sy;
            }
        }
    }
}

/** @brief Width of the grid the sweep draws on. */
#define SWEEP_W 7U

/** @brief Height of the grid the sweep draws on. */
#define SWEEP_H 6U

/** @brief The lowest endpoint coordinate the sweep tries: off the grid. */
#define SWEEP_LO ((int32_t)-3)

/** @brief The highest endpoint coordinate the sweep tries: off the grid. */
#define SWEEP_HI ((int32_t)10)

/** @brief Fewest lines the sweep must have compared. */
#define SWEEP_LINES_MIN 5000U

TEST_CASE("every line of a small grid is the textbook Bresenham line", "[kode_canvas_t]")
{
    uint8_t  seen[SWEEP_W * SWEEP_H];
    uint32_t lines = 0U;

    grid_make(SWEEP_W, SWEEP_H);
    for ( int32_t y0 = SWEEP_LO; SWEEP_HI >= y0; y0 += 2 )
    {
        for ( int32_t x0 = SWEEP_LO; SWEEP_HI >= x0; x0++ )
        {
            for ( int32_t y1 = SWEEP_LO; SWEEP_HI >= y1; y1 += 3 )
            {
                for ( int32_t x1 = SWEEP_LO; SWEEP_HI >= x1; x1++ )
                {
                    (void)memset(seen, 0, sizeof(seen));
                    ref_line(seen, (int32_t)SWEEP_W, (int32_t)SWEEP_H, x0, y0, x1, y1);
                    for ( uint32_t i = 0U; (SWEEP_W * SWEEP_H) > i; i++ )
                    {
                        s_grid.px[i] = kode_raster_px(0U);
                    }
                    kode_raster_line(&s_grid, x0, y0, x1, y1, INK);
                    for ( uint32_t i = 0U; (SWEEP_W * SWEEP_H) > i; i++ )
                    {
                        if ( (0U != seen[i]) != (INK_RGB == px_rgb(s_grid.px[i])) )
                        {
                            char msg[MSG_BYTES];

                            (void)snprintf(msg, sizeof(msg),
                                           "line (%" PRId32 ", %" PRId32 ") to (%" PRId32 ", %"
                                           PRId32 "), pixel %" PRIu32, x0, y0, x1, y1, i);
                            TEST_FAIL_MESSAGE(msg);
                        }
                    }
                    lines++;
                }
            }
        }
    }
    guards_hold();
    TEST_ASSERT_TRUE(SWEEP_LINES_MIN < lines);
}

TEST_CASE("a line that starts and ends far off the canvas draws only what crosses it", "[kode_canvas_t]")
{
    grid_make(8U, 6U);
    kode_raster_line(&s_grid, -1000, 2, 1000, 2, INK);     /* both side edges */
    kode_raster_line(&s_grid, 5, -1000, 5, 1000, INK);     /* top and bottom  */
    static const char *const cross[] = {
        ".....#..",
        ".....#..",
        "########",
        ".....#..",
        ".....#..",
        ".....#..",
    };
    picture(cross, ROWS(cross));

    grid_make(6U, 6U);
    kode_raster_line(&s_grid, -20, -20, 30, 30, INK);      /* the diagonal */
    static const char *const diagonal[] = {
        "#.....",
        ".#....",
        "..#...",
        "...#..",
        "....#.",
        ".....#",
    };
    picture(diagonal, ROWS(diagonal));

    grid_make(6U, 6U);
    kode_raster_line(&s_grid, -1, 6, 6, -1, INK);          /* the other diagonal, a pixel off each end */
    static const char *const anti[] = {
        ".....#",
        "....#.",
        "...#..",
        "..#...",
        ".#....",
        "#.....",
    };
    picture(anti, ROWS(anti));

    grid_make(6U, 6U);
    kode_raster_line(&s_grid, KODE_DRAW_RANGE, KODE_DRAW_RANGE, -KODE_DRAW_RANGE,
                     -KODE_DRAW_RANGE, INK);               /* the longest there is */
    picture(diagonal, ROWS(diagonal));

    grid_make(6U, 6U);
    kode_raster_line(&s_grid, -50, -50, -40, -40, INK);    /* wholly off */
    kode_raster_line(&s_grid, 100, 0, 100, 5, INK);
    kode_raster_line(&s_grid, 0, 100, 5, 100, INK);
    static const char *const empty[] = {
        "......", "......", "......", "......", "......", "......",
    };
    picture(empty, ROWS(empty));
}

/* ---- Rectangles ------------------------------------------------------------------- */

TEST_CASE("a filled rectangle and its outline", "[kode_canvas_t]")
{
    grid_make(8U, 6U);
    kode_raster_rect(&s_grid, 2, 1, 3, 2, INK, true);
    static const char *const filled[] = {
        "........",
        "..###...",
        "..###...",
        "........",
        "........",
        "........",
    };
    picture(filled, ROWS(filled));

    grid_make(8U, 6U);
    kode_raster_rect(&s_grid, 1, 1, 5, 4, INK, false);
    static const char *const outline[] = {
        "........",
        ".#####..",
        ".#...#..",
        ".#...#..",
        ".#####..",
        "........",
    };
    picture(outline, ROWS(outline));

    grid_make(8U, 6U);
    kode_raster_rect(&s_grid, 1, 1, 1, 3, INK, false);     /* a bar: both edges are one column */
    kode_raster_rect(&s_grid, 4, 4, 3, 1, INK, false);     /* and a row */
    static const char *const thin[] = {
        "........",
        ".#......",
        ".#......",
        ".#......",
        "....###.",
        "........",
    };
    picture(thin, ROWS(thin));
}

TEST_CASE("a rectangle is clipped at every edge", "[kode_canvas_t]")
{
    grid_make(6U, 5U);
    kode_raster_rect(&s_grid, -2, -1, 4, 3, INK, true);    /* past the left and the top */
    kode_raster_rect(&s_grid, 4, 3, 5, 5, INK, true);      /* past the right and the bottom */
    static const char *const filled[] = {
        "##....",
        "##....",
        "......",
        "....##",
        "....##",
    };
    picture(filled, ROWS(filled));

    grid_make(6U, 5U);
    kode_raster_rect(&s_grid, -1, -1, 4, 4, INK, false);   /* its left and top edges are off the canvas */
    static const char *const outline[] = {
        "..#...",
        "..#...",
        "###...",
        "......",
        "......",
    };
    picture(outline, ROWS(outline));

    grid_make(6U, 5U);
    kode_raster_rect(&s_grid, -100, -100, 300, 300, INK, true);
    for ( uint32_t i = 0U; (6U * 5U) > i; i++ )
    {
        TEST_ASSERT_EQUAL_HEX32(INK_RGB, px_rgb(s_grid.px[i]));
    }
    guards_hold();

    grid_make(6U, 5U);
    kode_raster_rect(&s_grid, 6, 0, 3, 3, INK, true);      /* wholly off */
    kode_raster_rect(&s_grid, -3, 0, 3, 3, INK, true);
    kode_raster_rect(&s_grid, 0, 5, 3, 3, INK, false);
    kode_raster_rect(&s_grid, 0, -3, 3, 3, INK, false);
    kode_raster_rect(&s_grid, 2, 2, 0, 3, INK, true);      /* no width */
    kode_raster_rect(&s_grid, 2, 2, 3, 0, INK, false);     /* no height */
    static const char *const empty[] = {
        "......", "......", "......", "......", "......",
    };
    picture(empty, ROWS(empty));
}

/* ---- Circles ---------------------------------------------------------------------- */

TEST_CASE("a circle of radius 3, outlined and filled", "[kode_canvas_t]")
{
    grid_make(9U, 9U);
    kode_raster_circle(&s_grid, 4, 4, 3, INK, false);
    static const char *const outline[] = {
        ".........",
        "...###...",
        "..#...#..",
        ".#.....#.",
        ".#.....#.",
        ".#.....#.",
        "..#...#..",
        "...###...",
        ".........",
    };
    picture(outline, ROWS(outline));

    grid_make(9U, 9U);
    kode_raster_circle(&s_grid, 4, 4, 3, INK, true);
    static const char *const disc[] = {
        ".........",
        "...###...",
        "..#####..",
        ".#######.",
        ".#######.",
        ".#######.",
        "..#####..",
        "...###...",
        ".........",
    };
    picture(disc, ROWS(disc));
}

TEST_CASE("the smallest circles", "[kode_canvas_t]")
{
    grid_make(5U, 5U);
    kode_raster_circle(&s_grid, 2, 2, 0, INK, false);
    kode_raster_circle(&s_grid, 0, 4, 0, INK, true);
    static const char *const dots[] = {
        ".....",
        ".....",
        "..#..",
        ".....",
        "#....",
    };
    picture(dots, ROWS(dots));

    grid_make(5U, 5U);
    kode_raster_circle(&s_grid, 2, 2, 1, INK, false);
    static const char *const ring[] = {
        ".....",
        "..#..",
        ".#.#.",
        "..#..",
        ".....",
    };
    picture(ring, ROWS(ring));

    grid_make(5U, 5U);
    kode_raster_circle(&s_grid, 2, 2, 1, INK, true);
    static const char *const plus[] = {
        ".....",
        "..#..",
        ".###.",
        "..#..",
        ".....",
    };
    picture(plus, ROWS(plus));
}

TEST_CASE("a circle is clipped at every edge", "[kode_canvas_t]")
{
    grid_make(7U, 7U);
    kode_raster_circle(&s_grid, 0, 0, 3, INK, false);      /* a quarter, in the top-left corner */
    static const char *const quarter[] = {
        "...#...",
        "...#...",
        "..#....",
        "##.....",
        ".......",
        ".......",
        ".......",
    };
    picture(quarter, ROWS(quarter));

    grid_make(7U, 7U);
    kode_raster_circle(&s_grid, 6, 6, 3, INK, true);       /* a quarter disc, bottom-right */
    static const char *const disc[] = {
        ".......",
        ".......",
        ".......",
        ".....##",
        "....###",
        "...####",
        "...####",
    };
    picture(disc, ROWS(disc));

    grid_make(7U, 7U);
    kode_raster_circle(&s_grid, -9, 3, 5, INK, true);      /* wholly off, to the left */
    kode_raster_circle(&s_grid, 3, 30, 5, INK, false);     /* below */
    kode_raster_circle(&s_grid, 3, 3, KODE_DRAW_RANGE, INK, false);  /* the canvas deep inside it */
    kode_raster_circle(&s_grid, KODE_DRAW_RANGE, -KODE_DRAW_RANGE, KODE_DRAW_RANGE, INK, true);
    static const char *const empty[] = {
        ".......", ".......", ".......", ".......", ".......", ".......", ".......",
    };
    picture(empty, ROWS(empty));
}

/** @brief Side of the grid the disc sweep draws on. */
#define DISC_N 15U

/** @brief Its centre, and so the largest radius that fits. */
#define DISC_C 7U

TEST_CASE("a disc holds its whole outline, for every radius, and is whole and symmetric", "[kode_canvas_t]")
{
    kode_raster_px_t outline[DISC_N * DISC_N];

    for ( uint32_t r = 0U; DISC_C >= r; r++ )
    {
        grid_make(DISC_N, DISC_N);
        kode_raster_circle(&s_grid, (int32_t)DISC_C, (int32_t)DISC_C, (int32_t)r, INK, false);
        (void)memcpy(outline, s_grid.px, sizeof(outline));
        kode_raster_circle(&s_grid, (int32_t)DISC_C, (int32_t)DISC_C, (int32_t)r, INK, true);
        for ( uint32_t y = 0U; DISC_N > y; y++ )
        {
            uint32_t first = DISC_N;
            uint32_t last  = 0U;

            for ( uint32_t x = 0U; DISC_N > x; x++ )
            {
                const uint32_t here = px_rgb(s_grid.px[(y * DISC_N) + x]);

                if ( INK_RGB == px_rgb(outline[(y * DISC_N) + x]) )
                {
                    TEST_ASSERT_EQUAL_HEX32(INK_RGB, here);
                }
                TEST_ASSERT_EQUAL_HEX32(here, px_rgb(s_grid.px[(y * DISC_N) + (DISC_N - 1U - x)]));
                TEST_ASSERT_EQUAL_HEX32(here, px_rgb(s_grid.px[((DISC_N - 1U - y) * DISC_N) + x]));
                if ( INK_RGB == here )
                {
                    if ( DISC_N == first )
                    {
                        first = x;
                    }
                    last = x;
                }
            }
            for ( uint32_t x = first; (DISC_N > first) && (x <= last); x++ )
            {
                TEST_ASSERT_EQUAL_HEX32(INK_RGB, px_rgb(s_grid.px[(y * DISC_N) + x]));
            }
        }
        guards_hold();
    }
}

/* ---- A block of pixels --------------------------------------------------------- */

/** @brief The grid of the block cases. */
#define BLOCK_GRID_W 5U
#define BLOCK_GRID_H 4U

/** @brief The largest block the cases copy, and the pixels of one row of its buffer. */
#define BLOCK_W_MAX  7U
#define BLOCK_H_MAX  6U
#define BLOCK_STRIDE 9U

/** @brief What the source holds past a row's block and past its last row: never copied. */
#define BLOCK_PAST 0xEEEEEEU

/** @brief The source pixel (col, row): no two alike, none of them black or BLOCK_PAST. */
static uint32_t block_src(uint32_t col, uint32_t row)
{
    return 0xC00101U + (row * 0x0100U) + col;
}

TEST_CASE("a block lands whole, at its place, by rows a stride apart", "[kode_canvas_t]")
{
    static const uint32_t RGB[] = {
        0x111213U, 0x222324U, 0x333435U, BLOCK_PAST,
        0x444546U, 0x555657U, 0x666768U, BLOCK_PAST,
    };
    kode_raster_px_t px[ROWS(RGB)];

    for ( uint32_t i = 0U; ROWS(RGB) > i; i++ )
    {
        px[i] = kode_raster_px(RGB[i]);
    }
    grid_make(BLOCK_GRID_W, BLOCK_GRID_H);
    kode_raster_copy(&s_grid, 1, 2, px, 4U, 3U, 2U);
    for ( uint32_t y = 0U; BLOCK_GRID_H > y; y++ )
    {
        for ( uint32_t x = 0U; BLOCK_GRID_W > x; x++ )
        {
            uint32_t want = 0U;

            if ( (2U <= y) && (1U <= x) && (4U > x) )
            {
                want = RGB[((y - 2U) * 4U) + (x - 1U)];
            }
            TEST_ASSERT_EQUAL_HEX32(want, px_rgb(s_grid.px[(y * BLOCK_GRID_W) + x]));
        }
    }
    guards_hold();
}

/** @brief Copy a w by h block of one of the two sources at (x, y) of a fresh grid: every pixel, and the guards. */
static void block_clipped(int32_t x, int32_t y, uint32_t w, uint32_t h, const kode_raster_px_t *src,
                          const uint16_t *src_565)
{
    grid_make(BLOCK_GRID_W, BLOCK_GRID_H);
    if ( NULL != src )
    {
        kode_raster_copy(&s_grid, x, y, src, BLOCK_STRIDE, w, h);
    }
    else
    {
        kode_raster_copy_565(&s_grid, x, y, src_565, BLOCK_STRIDE, w, h);
    }
    for ( int32_t at = 0; (int32_t)(BLOCK_GRID_W * BLOCK_GRID_H) > at; at++ )
    {
        const int32_t col  = (at % (int32_t)BLOCK_GRID_W) - x;
        const int32_t row  = (at / (int32_t)BLOCK_GRID_W) - y;
        uint32_t      want = 0U;

        if ( (0 <= col) && ((int32_t)w > col) && (0 <= row) && ((int32_t)h > row) )
        {
            want = block_src((uint32_t)col, (uint32_t)row);
            if ( NULL == src )
            {
                want = px_rgb(kode_raster_px_of_565((uint16_t)want));
            }
        }
        TEST_ASSERT_EQUAL_HEX32(want, px_rgb(s_grid.px[at]));
    }
    guards_hold();
}

TEST_CASE("a block is clipped at every edge, whatever its size and place", "[kode_canvas_t]")
{
    static kode_raster_px_t src[BLOCK_STRIDE * BLOCK_H_MAX];
    static uint16_t         src_565[BLOCK_STRIDE * BLOCK_H_MAX];

    for ( uint32_t i = 0U; (BLOCK_STRIDE * BLOCK_H_MAX) > i; i++ )
    {
        src[i]     = kode_raster_px(block_src(i % BLOCK_STRIDE, i / BLOCK_STRIDE));
        src_565[i] = (uint16_t)block_src(i % BLOCK_STRIDE, i / BLOCK_STRIDE);
    }
    for ( uint32_t w = 0U; BLOCK_W_MAX >= w; w++ )
    {
        for ( uint32_t h = 0U; BLOCK_H_MAX >= h; h++ )
        {
            for ( int32_t x = -9; 9 >= x; x++ )
            {
                for ( int32_t y = -8; 8 >= y; y++ )
                {
                    block_clipped(x, y, w, h, src, NULL);
                    block_clipped(x, y, w, h, NULL, src_565);
                }
            }
        }
    }
}

TEST_CASE("a block far off the grid draws nothing", "[kode_canvas_t]")
{
    const kode_raster_px_t PX[] = { INK, INK, INK, INK };

    grid_make(BLOCK_GRID_W, BLOCK_GRID_H);
    kode_raster_copy(&s_grid, KODE_DRAW_RANGE, 0, PX, 2U, 2U, 2U);
    kode_raster_copy(&s_grid, 0, KODE_DRAW_RANGE, PX, 2U, 2U, 2U);
    kode_raster_copy(&s_grid, -KODE_DRAW_RANGE, 0, PX, 2U, 2U, 2U);
    kode_raster_copy(&s_grid, 0, -KODE_DRAW_RANGE, PX, 2U, 2U, 2U);
    for ( uint32_t i = 0U; (BLOCK_GRID_W * BLOCK_GRID_H) > i; i++ )
    {
        TEST_ASSERT_EQUAL_HEX32(0U, px_rgb(s_grid.px[i]));
    }
    guards_hold();
}
