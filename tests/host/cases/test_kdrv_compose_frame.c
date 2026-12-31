/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_compose_frame.c
 * @brief A frame of accelerator passes: checked whole before any runs, and each pass cut to its clip.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kdrv_compose.h"
#include "kdrv_compose_check.h"
#include "kdrv_compose_frame.h"

#define FR_W      32U   /* the destination: 32 by 8 RGB565, eight cache lines */
#define FR_H      8U
#define FR_BYTES  (FR_W * FR_H * KDRV_COMPOSE_PX_BYTES)
#define FR_32     (FR_W * FR_H * KDRV_COMPOSE_PX32_BYTES)
#define SP_W      8U    /* a sprite: 8 by 4 */
#define SP_H      4U

static uint8_t s_dst[FR_32] __attribute__((aligned(KDRV_COMPOSE_ALIGN)));
static uint8_t s_src[FR_32] __attribute__((aligned(KDRV_COMPOSE_ALIGN)));
static kdrv_compose_frame_t s_frame;

/** @brief The destination, RGB565. */
static kdrv_compose_pic_t fr_dst(void)
{
    kdrv_compose_pic_t const p = { s_dst, FR_BYTES, (uint16_t)FR_W, (uint16_t)FR_H,
                                   KDRV_COMPOSE_FMT_RGB565 };
    return p;
}

/** @brief A sprite of @p fmt, its room the 32-bit one's. */
static kdrv_compose_pic_t fr_sprite(uint8_t fmt)
{
    kdrv_compose_pic_t const p = { s_src, FR_32, (uint16_t)SP_W, (uint16_t)SP_H, fmt };
    return p;
}

/** @brief A pass of @p kind laying the whole sprite at @p x, @p y, clipped to the destination. */
static kdrv_compose_pass_t fr_pass(uint8_t kind, int16_t x, int16_t y)
{
    kdrv_compose_pass_t p;

    (void)memset(&p, 0, sizeof(p));
    p.kind = kind;
    p.src  = fr_sprite(KDRV_COMPOSE_FMT_RGB565);
    p.from = (kdrv_compose_rect_t){ 0U, 0U, (uint16_t)SP_W, (uint16_t)SP_H };
    p.clip = (kdrv_compose_rect_t){ 0U, 0U, (uint16_t)FR_W, (uint16_t)FR_H };
    p.x    = x;
    p.y    = y;
    p.sx   = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p.sy   = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p.opa  = (uint8_t)KDRV_COMPOSE_OPA_MAX;
    return p;
}

/** @brief The why of one pass alone. */
static kdrv_compose_why_t fr_why(kdrv_compose_pass_t const *p)
{
    kdrv_compose_pic_t const dst = fr_dst();
    kdrv_compose_why_t       why = KDRV_COMPOSE_WHY_NONE;

    (void)kdrv_compose_pass_check(&dst, p, NULL, &why);
    return why;
}

TEST_CASE("a pixel's bytes are its format's", "[kdrv_compose]")
{
    TEST_ASSERT_EQUAL_UINT32(2U, kdrv_compose_px_bytes(KDRV_COMPOSE_FMT_RGB565));
    TEST_ASSERT_EQUAL_UINT32(4U, kdrv_compose_px_bytes(KDRV_COMPOSE_FMT_BGRA8888));
    TEST_ASSERT_EQUAL_UINT32(1U, kdrv_compose_px_bytes(KDRV_COMPOSE_FMT_A8));
    TEST_ASSERT_EQUAL_UINT32(3U, kdrv_compose_px_bytes(KDRV_COMPOSE_FMT_RGB888));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, kdrv_compose_px_bytes((uint8_t)KDRV_COMPOSE_FMTS),
                                     "no format there is");
}

TEST_CASE("each kind of pass takes the formats the accelerator offers it", "[kdrv_compose]")
{
    kdrv_compose_pass_t p = fr_pass(KDRV_COMPOSE_PASS_BLEND, 0, 0);

    /* A blend: RGB565 and RGB888 at one opacity, 32 bits by each pixel, A8 in a colour. */
    for ( uint8_t fmt = 0U; KDRV_COMPOSE_FMTS > fmt; fmt++ )
    {
        p.src = fr_sprite(fmt);
        TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_NONE, fr_why(&p), "a blend takes every format");
    }

    /* A copy: no A8, which the scaler cannot read. */
    p = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, 0);
    p.src = fr_sprite(KDRV_COMPOSE_FMT_RGB565);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_NONE, fr_why(&p));
    p.src = fr_sprite(KDRV_COMPOSE_FMT_BGRA8888);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_NONE, fr_why(&p));
    p.src = fr_sprite(KDRV_COMPOSE_FMT_RGB888);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_NONE, fr_why(&p));
    p.src = fr_sprite(KDRV_COMPOSE_FMT_A8);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_FORMAT, fr_why(&p));
    p.src = fr_sprite((uint8_t)KDRV_COMPOSE_FMTS);
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_SRC, fr_why(&p), "no format there is");

    /* A 32-bit picture needs four bytes a pixel. */
    p.src       = fr_sprite(KDRV_COMPOSE_FMT_BGRA8888);
    p.src.bytes = (uint32_t)(SP_W * SP_H * KDRV_COMPOSE_PX_BYTES);
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_SRC, fr_why(&p), "room for RGB565 only");
    p.src       = fr_sprite(KDRV_COMPOSE_FMT_RGB888);
    p.src.bytes = (uint32_t)(SP_W * SP_H * KDRV_COMPOSE_PX_BYTES);
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_SRC, fr_why(&p), "a 24-bit one needs three");

    /* A pass of no kind. */
    p = fr_pass((uint8_t)KDRV_COMPOSE_PASS_KINDS, 0, 0);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_KIND, fr_why(&p));
}

TEST_CASE("a frame writes RGB565, RGB888 or BGRA8888, and nothing else", "[kdrv_compose]")
{
    kdrv_compose_pass_t const p   = fr_pass(KDRV_COMPOSE_PASS_FILL, 0, 0);
    kdrv_compose_pic_t        dst = fr_dst();
    kdrv_compose_why_t        why = KDRV_COMPOSE_WHY_NONE;

    dst.fmt   = KDRV_COMPOSE_FMT_BGRA8888;
    dst.bytes = FR_32;
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_pass_check(&dst, &p, NULL, &why));
    dst.fmt = KDRV_COMPOSE_FMT_RGB888;
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_pass_check(&dst, &p, NULL, &why));
    dst.fmt = KDRV_COMPOSE_FMT_A8;
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_pass_check(&dst, &p, NULL, &why));
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_DST, why, "the accelerator writes no A8");
    dst     = fr_dst();
    dst.px  = &s_dst[2];
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_pass_check(&dst, &p, NULL, &why));
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_DST, why, "not on a cache line");
    dst = fr_dst();
    dst.fmt   = KDRV_COMPOSE_FMT_BGRA8888;
    TEST_ASSERT_EQUAL_MESSAGE(KODE_DENIED, kdrv_compose_pass_check(&dst, &p, NULL, &why),
                              "a BGRA8888 picture with the room of an RGB565 one");
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_pass_check(NULL, &p, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_pass_check(&dst, NULL, NULL, &why));
}

TEST_CASE("a pass's boxes lie inside their pictures, and its numbers in range", "[kdrv_compose]")
{
    kdrv_compose_pass_t p = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, 0);

    p.from.x = 1U;
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_BOX, fr_why(&p), "a block past its picture");
    p.from = (kdrv_compose_rect_t){ 0U, 0U, 0U, (uint16_t)SP_H };
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_BOX, fr_why(&p), "an empty block");

    p = fr_pass(KDRV_COMPOSE_PASS_FILL, 0, 0);
    p.from.w = 0U;
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_BOX, fr_why(&p), "a fill of nothing");

    p = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, 0);
    p.clip = (kdrv_compose_rect_t){ 1U, 0U, (uint16_t)FR_W, (uint16_t)FR_H };
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_CLIP, fr_why(&p), "a clip past the destination");
    p.clip = (kdrv_compose_rect_t){ 0U, 0U, 0U, 0U };
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_CLIP, fr_why(&p), "an empty clip");

    p = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, 0);
    p.sx = 0U;
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SCALE, fr_why(&p));
    p.sx = (uint16_t)(KDRV_COMPOSE_SCALE_MAX + 1U);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SCALE, fr_why(&p));
    p.sx    = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p.turns = (uint8_t)KDRV_COMPOSE_TURNS;
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_TURN, fr_why(&p));
    p.turns = 0U;
    p.flags = (uint8_t)(KDRV_COMPOSE_FLAGS + 1U);
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_TURN, fr_why(&p), "a flag there is not");

    /* The accelerator turns and mirrors a copy only. */
    p = fr_pass(KDRV_COMPOSE_PASS_BLEND, 0, 0);
    p.flags = (uint8_t)KDRV_COMPOSE_MIRROR_X;
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_TURN, fr_why(&p), "a blend is never mirrored");
    p.flags = 0U;
    p.turns = 1U;
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_TURN, fr_why(&p), "nor turned");

    /* A picture is never read into itself. */
    p = fr_pass(KDRV_COMPOSE_PASS_BLEND, 0, 0);
    p.src = fr_dst();
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SAME, fr_why(&p));
    p.src.px = NULL;
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SRC, fr_why(&p));
}

/* The frame on the glass is the owner's to name: a copy that reads it is
 * judged against the picture it is handed, and without one it cannot run. */
TEST_CASE("only a copy reads the glass, and only when there is a frame on it", "[kdrv_compose]")
{
    static uint8_t            front[FR_BYTES] __attribute__((aligned(KDRV_COMPOSE_ALIGN)));
    kdrv_compose_pic_t const  dst   = fr_dst();
    kdrv_compose_pic_t const  glass = { front, FR_BYTES, (uint16_t)FR_W, (uint16_t)FR_H,
                                        KDRV_COMPOSE_FMT_RGB565 };
    kdrv_compose_pass_t       p     = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, 0);
    kdrv_compose_why_t        why   = KDRV_COMPOSE_WHY_NONE;

    p.flags  = (uint8_t)KDRV_COMPOSE_GLASS;
    p.src.px = NULL;
    p.from   = (kdrv_compose_rect_t){ 0U, 0U, (uint16_t)FR_W, (uint16_t)FR_H };
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_pass_check(&dst, &p, &glass, &why));
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kdrv_compose_pass_check(&dst, &p, NULL, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_GLASS, why);

    p.kind = KDRV_COMPOSE_PASS_BLEND;
    TEST_ASSERT_EQUAL_MESSAGE(KODE_DENIED, kdrv_compose_pass_check(&dst, &p, &glass, &why),
                              "the glass is never blended from");
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_TURN, why);
}

TEST_CASE("a frame is checked whole, and a bad one is refused naming its pass", "[kdrv_compose]")
{
    kdrv_compose_pic_t const dst = fr_dst();
    kdrv_compose_why_t       why = KDRV_COMPOSE_WHY_NONE;
    uint16_t                 bad = 0U;

    (void)memset(&s_frame, 0, sizeof(s_frame));
    s_frame.dst     = dst;
    s_frame.count   = 3U;
    s_frame.pass[0] = fr_pass(KDRV_COMPOSE_PASS_FILL, 0, 0);
    s_frame.pass[1] = fr_pass(KDRV_COMPOSE_PASS_COPY, -4, 6);
    s_frame.pass[2] = fr_pass(KDRV_COMPOSE_PASS_BLEND, 30, -2);
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_NO_PASS, bad);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_NONE, why);

    s_frame.pass[2].src.fmt = KDRV_COMPOSE_FMT_A8;
    s_frame.pass[1].sy      = 0U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(1U, bad, "the first bad pass is named");
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SCALE, why);

    s_frame.pass[1].sy = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    s_frame.count      = (uint16_t)(KDRV_COMPOSE_FRAME_MAX + 1U);
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_NO_PASS, bad);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_COUNT, why);

    /* A flip belongs to a frame drawn in the panel's back framebuffer. */
    s_frame.count = 3U;
    s_frame.flip  = true;
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_FLIP, why);
    s_frame.to = KDRV_COMPOSE_TO_BACK;
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    s_frame.to = (uint8_t)(KDRV_COMPOSE_TO_BACK + 1U);
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_DST, why);

    /* A flip alone, with no pass, is a frame too. */
    s_frame.to    = KDRV_COMPOSE_TO_BACK;
    s_frame.count = 0U;
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(NULL, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, NULL, NULL, &bad, &why));
}

TEST_CASE("an unscaled pass is cut to its clip exactly, on every side", "[kdrv_compose]")
{
    kdrv_compose_pass_t p   = fr_pass(KDRV_COMPOSE_PASS_BLEND, -3, -1);
    kdrv_compose_cut_t  cut;

    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(3U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(1U, cut.from.y);
    TEST_ASSERT_EQUAL_UINT16(5U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(3U, cut.from.h);
    TEST_ASSERT_EQUAL_UINT16(0U, cut.x);
    TEST_ASSERT_EQUAL_UINT16(0U, cut.y);
    TEST_ASSERT_EQUAL_UINT16(5U, cut.w);
    TEST_ASSERT_EQUAL_UINT16(3U, cut.h);

    /* Past the right and the bottom, against a clip smaller than the destination. */
    p      = fr_pass(KDRV_COMPOSE_PASS_COPY, 26, 6);
    p.clip = (kdrv_compose_rect_t){ 2U, 1U, 28U, 6U };
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(0U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(4U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(1U, cut.from.h);
    TEST_ASSERT_EQUAL_UINT16(26U, cut.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.y);

    /* Wholly inside: untouched. */
    p = fr_pass(KDRV_COMPOSE_PASS_COPY, 4, 2);
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(SP_W, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(SP_H, cut.from.h);
    TEST_ASSERT_EQUAL_UINT16(4U, cut.x);

    /* Wholly outside, on each side: nothing is written. */
    p = fr_pass(KDRV_COMPOSE_PASS_COPY, -8, 0);
    TEST_ASSERT_FALSE_MESSAGE(kdrv_compose_cut(&p, &cut), "left of it, touching");
    p = fr_pass(KDRV_COMPOSE_PASS_COPY, (int16_t)FR_W, 0);
    TEST_ASSERT_FALSE_MESSAGE(kdrv_compose_cut(&p, &cut), "right of it");
    p = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, -4);
    TEST_ASSERT_FALSE_MESSAGE(kdrv_compose_cut(&p, &cut), "above it");
    p = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, INT16_MAX);
    TEST_ASSERT_FALSE_MESSAGE(kdrv_compose_cut(&p, &cut), "far below it");

    /* A fill is cut as a block of the destination. */
    p        = fr_pass(KDRV_COMPOSE_PASS_FILL, -2, 6);
    p.from.w = 40U;
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(0U, cut.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.y);
    TEST_ASSERT_EQUAL_UINT16(FR_W, cut.w);
    TEST_ASSERT_EQUAL_UINT16(2U, cut.h);
}

/* At twice the size, the column half on and half off the clip is a source
 * pixel that cannot be cut in two: it is left out, never written past the
 * clip. The right edge falls on a whole source pixel, and is exact. */
TEST_CASE("a scaled pass is cut in whole source pixels and never lands past its clip",
          "[kdrv_compose]")
{
    kdrv_compose_pass_t p = fr_pass(KDRV_COMPOSE_PASS_COPY, -3, 0);
    kdrv_compose_cut_t  cut;

    p.sx = (uint16_t)(2U * KDRV_COMPOSE_SCALE_ONE);
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(2U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(1U, cut.x, "the half pixel is left out");
    TEST_ASSERT_EQUAL_UINT16(12U, cut.w);

    p.x = 20;
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(0U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(20U, cut.x);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(12U, cut.w, "up to the last column, exactly");

    /* Halved: 8 columns land as 4, and one off the left edge costs two. */
    p    = fr_pass(KDRV_COMPOSE_PASS_COPY, -1, 0);
    p.sx = (uint16_t)(KDRV_COMPOSE_SCALE_ONE / 2U);
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(2U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(0U, cut.x);
    TEST_ASSERT_EQUAL_UINT16(3U, cut.w);

    /* Every place across the edge, at every scale: inside the clip, always. */
    for ( uint16_t s = (uint16_t)KDRV_COMPOSE_SCALE_MIN; 64U >= s; s++ )
    {
        for ( int16_t x = -40; 40 >= x; x++ )
        {
            p    = fr_pass(KDRV_COMPOSE_PASS_COPY, x, 0);
            p.sx = s;
            if ( kdrv_compose_cut(&p, &cut) )
            {
                TEST_ASSERT_TRUE((uint32_t)cut.x + cut.w <= FR_W);
                TEST_ASSERT_TRUE((uint32_t)cut.from.x + cut.from.w <= SP_W);
                TEST_ASSERT_EQUAL_UINT32(kdrv_compose_scaled(cut.from.w, s), cut.w);
                TEST_ASSERT_TRUE_MESSAGE((int32_t)cut.x >= (int32_t)x, "never left of where it lands");
            }
        }
    }
}

/* A quarter turn counter-clockwise lands the source's top row as the left
 * column, read upwards: the landed rows come from the source's columns, the
 * last first. Cutting landed rows off the top cuts source columns off its
 * right end. */
TEST_CASE("a turned or mirrored pass is cut from the source's matching end", "[kdrv_compose]")
{
    kdrv_compose_pass_t p = fr_pass(KDRV_COMPOSE_PASS_COPY, -1, 0);
    kdrv_compose_cut_t  cut;

    /* One turn: 8 by 4 lands 4 by 8; its columns are the source's rows. */
    p.turns = 1U;
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(0U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(1U, cut.from.y);
    TEST_ASSERT_EQUAL_UINT16(SP_W, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(3U, cut.from.h);
    TEST_ASSERT_EQUAL_UINT16(0U, cut.x);
    TEST_ASSERT_EQUAL_UINT16(3U, cut.w);
    TEST_ASSERT_EQUAL_UINT16(SP_W, cut.h);

    p.x = 0;
    p.y = -2;
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(0U, cut.from.x, "the right end of the source goes");
    TEST_ASSERT_EQUAL_UINT16(6U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(SP_H, cut.from.h);
    TEST_ASSERT_EQUAL_UINT16(0U, cut.y);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.h);

    /* Three turns: the columns are the source's rows, the last first. */
    p.turns = 3U;
    p.x     = -1;
    p.y     = 0;
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(0U, cut.from.y, "the bottom row of the source goes");
    TEST_ASSERT_EQUAL_UINT16(3U, cut.from.h);

    /* A half turn: both sides from the far end. */
    p.turns = 2U;
    p.x     = -2;
    p.y     = -1;
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(0U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(0U, cut.from.y);
    TEST_ASSERT_EQUAL_UINT16(3U, cut.from.h);

    /* Mirrored left to right, unturned: the left of what lands is the
     * source's right. */
    p       = fr_pass(KDRV_COMPOSE_PASS_COPY, -2, 0);
    p.flags = (uint8_t)KDRV_COMPOSE_MIRROR_X;
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(0U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.from.w);
    TEST_ASSERT_EQUAL_UINT16(0U, cut.x);

    /* A half turn mirrored both ways is no turn at all. */
    p.turns = 2U;
    p.flags = (uint8_t)(KDRV_COMPOSE_MIRROR_X | KDRV_COMPOSE_MIRROR_Y);
    TEST_ASSERT_TRUE(kdrv_compose_cut(&p, &cut));
    TEST_ASSERT_EQUAL_UINT16(2U, cut.from.x);
    TEST_ASSERT_EQUAL_UINT16(6U, cut.from.w);
}

TEST_CASE("a pass that lands whole or not at all is clipped to exactly its block", "[kdrv_compose]")
{
    kdrv_compose_pass_t p = fr_pass(KDRV_COMPOSE_PASS_COPY, 3, 2);

    p.sx    = (uint16_t)(KDRV_COMPOSE_SCALE_ONE / 2U);
    p.turns = 1U;
    TEST_ASSERT_TRUE(kdrv_compose_pass_whole(&p));
    TEST_ASSERT_EQUAL_UINT16(3U, p.clip.x);
    TEST_ASSERT_EQUAL_UINT16(2U, p.clip.y);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(SP_H, p.clip.w, "its rows across, unscaled");
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(SP_W / 2U, p.clip.h, "its halved columns down");

    /* A block that would land past the destination is refused, not cut. */
    p    = fr_pass(KDRV_COMPOSE_PASS_BLEND, 30, 0);
    TEST_ASSERT_TRUE(kdrv_compose_pass_whole(&p));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_CLIP, fr_why(&p));

    p = fr_pass(KDRV_COMPOSE_PASS_FILL, 0, 0);
    p.from.w = 5U;
    TEST_ASSERT_TRUE(kdrv_compose_pass_whole(&p));
    TEST_ASSERT_EQUAL_UINT16(5U, p.clip.w);

    p = fr_pass(KDRV_COMPOSE_PASS_COPY, -1, 0);
    TEST_ASSERT_FALSE_MESSAGE(kdrv_compose_pass_whole(&p), "left of the corner");
    p    = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, 0);
    p.sy = (uint16_t)KDRV_COMPOSE_SCALE_MIN;
    TEST_ASSERT_FALSE_MESSAGE(kdrv_compose_pass_whole(&p), "four rows at a sixteenth are none");
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_CLIP, fr_why(&p));
}

/* A sprite scaled and with an alpha of its own is two passes of one frame:
 * the copy scales it into a scratch picture, the blend lays that picture by
 * its alpha. Each pass is judged against the picture its into names. */
TEST_CASE("a pass writes the picture its into names: the destination or a scratch one", "[kdrv_compose]")
{
    static uint8_t           work[FR_32] __attribute__((aligned(KDRV_COMPOSE_ALIGN)));
    kdrv_compose_pic_t const dst = fr_dst();
    kdrv_compose_pic_t const tmp = { work, FR_32, (uint16_t)SP_W, (uint16_t)SP_H,
                                     KDRV_COMPOSE_FMT_BGRA8888 };
    kdrv_compose_why_t       why = KDRV_COMPOSE_WHY_NONE;
    uint16_t                 bad = 0U;

    (void)memset(&s_frame, 0, sizeof(s_frame));
    s_frame.dst        = dst;
    s_frame.scratches  = 1U;
    s_frame.scratch[0] = tmp;
    s_frame.count      = 2U;
    s_frame.pass[0]    = fr_pass(KDRV_COMPOSE_PASS_COPY, 0, 0);
    s_frame.pass[0].src  = fr_sprite(KDRV_COMPOSE_FMT_BGRA8888);
    s_frame.pass[0].src.w = (uint16_t)(2U * SP_W);
    s_frame.pass[0].sx   = (uint16_t)(KDRV_COMPOSE_SCALE_ONE / 2U);
    s_frame.pass[0].from = (kdrv_compose_rect_t){ 0U, 0U, (uint16_t)(2U * SP_W), (uint16_t)SP_H };
    s_frame.pass[0].clip = (kdrv_compose_rect_t){ 0U, 0U, (uint16_t)SP_W, (uint16_t)SP_H };
    s_frame.pass[0].into = 1U;
    s_frame.pass[1]      = fr_pass(KDRV_COMPOSE_PASS_BLEND, 20, 2);
    s_frame.pass[1].src  = tmp;
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL_PTR(&s_frame.scratch[0], kdrv_compose_pass_into(&s_frame, &dst, &s_frame.pass[0]));
    TEST_ASSERT_EQUAL_PTR(&dst, kdrv_compose_pass_into(&s_frame, &dst, &s_frame.pass[1]));

    /* The copy's clip is the scratch picture's, not the destination's. */
    s_frame.pass[0].clip.w = (uint16_t)(SP_W + 1U);
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL_UINT16(0U, bad);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_CLIP, why);
    s_frame.pass[0].clip.w = (uint16_t)SP_W;

    /* An into past the table names no picture. */
    s_frame.pass[1].into = 2U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL_UINT16(1U, bad);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_DST, why);
    TEST_ASSERT_NULL(kdrv_compose_pass_into(&s_frame, &dst, &s_frame.pass[1]));

    /* A pass never reads the picture it writes. */
    s_frame.pass[1].into = 1U;
    s_frame.pass[1].x    = 0;
    s_frame.pass[1].y    = 0;
    s_frame.pass[1].clip = (kdrv_compose_rect_t){ 0U, 0U, (uint16_t)SP_W, (uint16_t)SP_H };
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL_UINT16(1U, bad);
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SAME, why);
}

TEST_CASE("each scratch picture is checked once, and none shares a byte with another picture",
          "[kdrv_compose]")
{
    static uint8_t           work[2U * FR_32] __attribute__((aligned(KDRV_COMPOSE_ALIGN)));
    static uint8_t           front[FR_BYTES] __attribute__((aligned(KDRV_COMPOSE_ALIGN)));
    kdrv_compose_pic_t const dst   = fr_dst();
    kdrv_compose_pic_t const glass = { front, FR_BYTES, (uint16_t)FR_W, (uint16_t)FR_H,
                                       KDRV_COMPOSE_FMT_RGB565 };
    kdrv_compose_pic_t const one   = { work, FR_BYTES, (uint16_t)FR_W, (uint16_t)FR_H,
                                       KDRV_COMPOSE_FMT_RGB565 };
    kdrv_compose_pic_t const two   = { &work[FR_32], FR_BYTES, (uint16_t)FR_W, (uint16_t)FR_H,
                                       KDRV_COMPOSE_FMT_RGB565 };
    kdrv_compose_why_t       why   = KDRV_COMPOSE_WHY_NONE;
    uint16_t                 bad   = 0U;

    (void)memset(&s_frame, 0, sizeof(s_frame));
    s_frame.dst        = dst;
    s_frame.scratches  = 2U;
    s_frame.scratch[0] = one;
    s_frame.scratch[1] = two;
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_frame_check(&s_frame, &dst, &glass, &bad, &why));

    /* Two that overlap by a cache line. */
    s_frame.scratch[1].px = &work[FR_BYTES - KDRV_COMPOSE_ALIGN];
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, &glass, &bad, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SCRATCH, why);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(KDRV_COMPOSE_NO_PASS, bad, "the frame's own fault, no pass's");
    s_frame.scratch[1] = two;

    /* One inside the destination, one on the glass. */
    s_frame.scratch[1].px = &s_dst[KDRV_COMPOSE_ALIGN];
    s_frame.scratch[1].bytes = KDRV_COMPOSE_ALIGN;
    s_frame.scratch[1].w = 1U;
    s_frame.scratch[1].h = 1U;
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, &glass, &bad, &why));
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_SCRATCH, why, "inside the destination");
    s_frame.scratch[1].px = front;
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, &glass, &bad, &why));
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_SCRATCH, why, "on the glass");
    s_frame.scratch[1] = two;

    /* One a pass cannot write, and more than the table holds. */
    s_frame.scratch[1].fmt = KDRV_COMPOSE_FMT_A8;
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, &glass, &bad, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SCRATCH, why);
    s_frame.scratch[1] = two;
    s_frame.scratches  = (uint8_t)(KDRV_COMPOSE_SCRATCH_MAX + 1U);
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, &glass, &bad, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_SCRATCH, why);

    /* The destination is checked before any of them. */
    s_frame.scratches = 2U;
    s_frame.dst.px    = &s_dst[2];
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &s_frame.dst, &glass, &bad,
                                                            &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_DST, why);
}

/* Not the same base address is not enough: a source that starts inside the
 * picture written, or a picture that starts inside the source, shares bytes. */
TEST_CASE("a source that overlaps the picture written is the same picture", "[kdrv_compose]")
{
    kdrv_compose_pass_t p = fr_pass(KDRV_COMPOSE_PASS_BLEND, 0, 0);

    p.src.px    = &s_dst[KDRV_COMPOSE_ALIGN];
    p.src.bytes = (uint32_t)(SP_W * SP_H * KDRV_COMPOSE_PX_BYTES);
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_SAME, fr_why(&p), "starts inside it");
    p.src.px = &s_dst[FR_BYTES];
    TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_NONE, fr_why(&p), "starts where it ends");

    /* The picture written starts inside the source. */
    {
        kdrv_compose_pic_t const into = { &s_src[KDRV_COMPOSE_ALIGN], (uint32_t)FR_BYTES,
                                          (uint16_t)FR_W, (uint16_t)FR_H,
                                          KDRV_COMPOSE_FMT_RGB565 };
        kdrv_compose_why_t       why  = KDRV_COMPOSE_WHY_NONE;

        p = fr_pass(KDRV_COMPOSE_PASS_BLEND, 0, 0);
        (void)kdrv_compose_pass_check(&into, &p, NULL, &why);
        TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_SAME, why, "the picture written starts inside it");
        p.src.bytes = KDRV_COMPOSE_ALIGN;
        (void)kdrv_compose_pass_check(&into, &p, NULL, &why);
        TEST_ASSERT_EQUAL_MESSAGE(KDRV_COMPOSE_WHY_NONE, why, "the source ends where it starts");
    }
}

TEST_CASE("a frame of 1088 passes is checked; 1089 is refused with WHY_COUNT", "[kdrv_compose]")
{
    kdrv_compose_pic_t const dst = fr_dst();
    kdrv_compose_why_t       why = KDRV_COMPOSE_WHY_NONE;
    uint16_t                 bad = 0U;

    TEST_ASSERT_EQUAL_UINT32(1088U, KDRV_COMPOSE_FRAME_MAX);
    (void)memset(&s_frame, 0, sizeof(s_frame));
    s_frame.dst   = dst;
    s_frame.count = (uint16_t)KDRV_COMPOSE_FRAME_MAX;
    for ( uint32_t i = 0U; i < KDRV_COMPOSE_FRAME_MAX; i++ )
    {
        s_frame.pass[i] = fr_pass(KDRV_COMPOSE_PASS_FILL, 0, 0);
    }
    TEST_ASSERT_EQUAL(KODE_OK, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_NONE, why);

    s_frame.count = (uint16_t)(KDRV_COMPOSE_FRAME_MAX + 1U);
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_compose_frame_check(&s_frame, &dst, NULL, &bad, &why));
    TEST_ASSERT_EQUAL(KDRV_COMPOSE_WHY_COUNT, why);
    TEST_ASSERT_EQUAL_UINT16(KDRV_COMPOSE_NO_PASS, bad);
}

TEST_CASE("the frame block on the host is sizeof(kdrv_compose_frame_t) and its pass count fits a uint16_t",
          "[kdrv_compose]")
{
    TEST_ASSERT_TRUE(KDRV_COMPOSE_FRAME_MAX < KDRV_COMPOSE_NO_PASS);
    TEST_ASSERT_EQUAL_size_t(offsetof(kdrv_compose_frame_t, pass) +
                             (KDRV_COMPOSE_FRAME_MAX * sizeof(kdrv_compose_pass_t)),
                             sizeof(kdrv_compose_frame_t));
    TEST_ASSERT_EQUAL_size_t(KDRV_COMPOSE_FRAME_MAX, sizeof(s_frame.pass) / sizeof(s_frame.pass[0]));
}
