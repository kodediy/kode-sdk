/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_jpeg_head.c
 * @brief A JPEG's header, read and written for the P4's decoder.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "kdrv_jpeg_head.h"

#define S444  0x11U
#define S422  0x21U
#define S420  0x22U
#define GRAY  0x00U   /* one component */

#define RGB565 KDRV_JPEG_PX_RGB565

#define FILE_CAP  128U

static uint8_t          s_file[FILE_CAP];
static uint32_t         s_len;
static uint32_t         s_at;      /* where the size is */
static kdrv_jpeg_head_t s_head;

static void put(uint8_t v)
{
    TEST_ASSERT_LESS_THAN_UINT32(FILE_CAP, s_len);
    s_file[s_len] = v;
    s_len++;
}

static void put16(uint32_t v)
{
    put((uint8_t)(v >> 8U));
    put((uint8_t)v);
}

/** @brief SOI and an APP0 that holds what looks like another header. */
static void file_begin(void)
{
    s_len = 0U;
    put16(0xFFD8U);
    put16(0xFFE0U);
    put16(8U);
    put16(0xFFC0U);
    put16(17U);
    put16(0x0801U);
}

/** @brief A header with a marker of its own. */
static void file_as(uint8_t marker, uint32_t w, uint32_t h, uint8_t sampling)
{
    uint8_t parts = 3U;
    uint8_t first = sampling;

    if ( GRAY == sampling )
    {
        parts = 1U;
        first = 0x11U;
    }
    file_begin();
    put(0xFFU);
    put(marker);
    put16(8U + (3U * (uint32_t)parts));
    put(8U);
    s_at = s_len;
    put16(h);
    put16(w);
    put(parts);
    put(1U);
    put(first);
    put(0U);
    for ( uint8_t i = 1U; parts > i; i++ )
    {
        put((uint8_t)(i + 1U));
        put(0x11U);
        put(1U);
    }
    put16(0xFFDAU);
    put16(0x1234U);
    put16(0xFFD9U);
}

static void file(uint32_t w, uint32_t h, uint8_t sampling)
{
    file_as(0xC0U, w, h, sampling);
}

static kode_status_t head_as(uint8_t px)
{
    (void)memset(&s_head, 0xEE, sizeof(s_head));
    return kdrv_jpeg_head_read(s_file, s_len, px, &s_head);
}

static kode_status_t head_of(void)
{
    return head_as(RGB565);
}

/** @brief The picture is told as the decoder takes it, into pixels of @p px bytes. */
static void told_as(uint8_t px, uint32_t w, uint32_t h, uint8_t sampling, uint16_t told_w, uint16_t told_h,
                    uint16_t across, uint32_t bytes)
{
    uint8_t want = px;

    if ( GRAY == sampling )
    {
        want = KDRV_JPEG_PX_GRAY;
    }
    file(w, h, sampling);
    TEST_ASSERT_EQUAL(KODE_OK, head_as(px));
    TEST_ASSERT_EQUAL_UINT16(w, s_head.w);
    TEST_ASSERT_EQUAL_UINT16(h, s_head.h);
    TEST_ASSERT_EQUAL_UINT16(told_w, s_head.told_w);
    TEST_ASSERT_EQUAL_UINT16(told_h, s_head.told_h);
    TEST_ASSERT_EQUAL_UINT16(across, s_head.across);
    TEST_ASSERT_EQUAL_UINT8(want, s_head.px);
    TEST_ASSERT_EQUAL_UINT32(s_at, s_head.at);
    TEST_ASSERT_EQUAL_UINT32(bytes, s_head.bytes);
}

static void told(uint32_t w, uint32_t h, uint8_t sampling, uint16_t told_w, uint16_t told_h, uint16_t across,
                 uint32_t bytes)
{
    told_as(RGB565, w, h, sampling, told_w, told_h, across, bytes);
}

static void refused(uint32_t w, uint32_t h, uint8_t sampling)
{
    file(w, h, sampling);
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
}

TEST_CASE("a JPEG is told in whole squares of its sampling", "[kdrv_jpeg_head]")
{
    told(101U, 77U, S444, 104U, 80U, 104U, 104U * 80U * 2U);
    told(101U, 77U, S422, 112U, 80U, 112U, 112U * 80U * 2U);
    told(101U, 77U, S420, 112U, 80U, 112U, 112U * 80U * 2U);
    told(101U, 77U, GRAY, 104U, 80U, 104U, 104U * 80U);
    told(410U, 502U, S420, 416U, 512U, 416U, 416U * 512U * 2U);
    told(1280U, 720U, S420, 1280U, 720U, 1280U, 1280U * 720U * 2U);
    /* The block is whole units of its alignment. */
    told(99U, 3U, GRAY, 104U, 8U, 104U, 896U);
    told(40U, 8U, S444, 40U, 8U, 40U, 640U);
}

TEST_CASE("a picture narrower than the DMA's block is told as one row of squares", "[kdrv_jpeg_head]")
{
    told(32U, 16U, S444, 32U, 16U, 32U, 1024U);
    told(24U, 16U, S444, 48U, 8U, 24U, 768U);
    told(64U, 16U, S422, 64U, 16U, 64U, 2048U);
    told(48U, 16U, S422, 96U, 8U, 48U, 1536U);
    told(48U, 16U, S420, 48U, 16U, 48U, 1536U);
    told(17U, 33U, S420, 96U, 16U, 32U, 3072U);
    told(96U, 8U, GRAY, 96U, 8U, 96U, 768U);
    told(64U, 48U, GRAY, 384U, 8U, 64U, 3072U);
    /* The fewest squares that make a block. */
    told(1U, 25U, S444, 32U, 8U, 8U, 512U);
    told(1U, 25U, S422, 64U, 8U, 16U, 1024U);
    told(1U, 33U, S420, 48U, 16U, 16U, 1536U);
    told(1U, 89U, GRAY, 96U, 8U, 8U, 768U);
    told(32U, 32U, GRAY, 128U, 8U, 32U, 1024U);
    /* The longest row of them. */
    told(88U, 1488U, GRAY, 16368U, 8U, 88U, 130944U);
}

TEST_CASE("three bytes a pixel take the DMA's own block, and half as many bytes again", "[kdrv_jpeg_head]")
{
    told_as(KDRV_JPEG_PX_RGB888, 101U, 77U, S444, 104U, 80U, 104U, 104U * 80U * 3U);
    told_as(KDRV_JPEG_PX_RGB888, 410U, 502U, S420, 416U, 512U, 416U, 416U * 512U * 3U);
    /* A block 40 wide at 4:4:4, 32 at the others. */
    told_as(KDRV_JPEG_PX_RGB888, 40U, 8U, S444, 40U, 8U, 40U, 1024U);
    told_as(KDRV_JPEG_PX_RGB888, 32U, 16U, S444, 64U, 8U, 32U, 1536U);
    told_as(KDRV_JPEG_PX_RGB888, 32U, 16U, S422, 32U, 16U, 32U, 1536U);
    told_as(KDRV_JPEG_PX_RGB888, 32U, 16U, S420, 32U, 16U, 32U, 1536U);
    /* A gray one has one byte whatever is asked. */
    told_as(KDRV_JPEG_PX_RGB888, 101U, 77U, GRAY, 104U, 80U, 104U, 104U * 80U);
}

TEST_CASE("a picture with too few squares, or too many, is refused", "[kdrv_jpeg_head]")
{
    refused(8U, 8U, S444);
    refused(24U, 8U, S444);
    refused(8U, 24U, S444);
    refused(48U, 8U, S422);
    refused(32U, 16U, S420);
    refused(88U, 8U, GRAY);
    refused(88U, 1489U, GRAY);
    refused(0U, 8U, S444);
    refused(40U, 0U, S444);
    refused(16377U, 8U, S444);
    refused(16369U, 8U, S420);
    refused(64U, 16377U, S444);
    refused(65535U, 65535U, S420);
    told(16376U, 8U, S444, 16376U, 8U, 16376U, 262016U);
}

TEST_CASE("a file the decoder does not take is refused", "[kdrv_jpeg_head]")
{
    static const uint8_t OTHERS[] = { 0xC1U, 0xC2U, 0xC3U, 0xC5U, 0xC9U, 0xCFU, 0xDAU, 0xD9U };
    static const uint8_t ODD[]    = { 0x12U, 0x41U, 0x44U, 0x00U, 0x10U, 0x01U };

    for ( size_t i = 0U; sizeof(OTHERS) > i; i++ )
    {
        file_as(OTHERS[i], 64U, 64U, S420);
        TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    }
    for ( size_t i = 0U; sizeof(ODD) > i; i++ )
    {
        file(64U, 64U, S444);
        s_file[s_at + 6U] = ODD[i];
        TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
        /* A chroma that is not one square. */
        file(64U, 64U, S444);
        s_file[s_at + 9U] = ODD[i];
        TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
        file(64U, 64U, S444);
        s_file[s_at + 12U] = ODD[i];
        TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    }
    /* Twelve bits; two and four components. */
    file(64U, 64U, S420);
    s_file[s_at - 1U] = 12U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    file(64U, 64U, S420);
    s_file[s_at + 4U] = 2U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    file(64U, 64U, S420);
    s_file[s_at + 4U] = 4U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    /* A header too short for what it says it has. */
    file(64U, 64U, S420);
    s_file[s_at - 2U] = 16U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    /* Not a JPEG. */
    file(64U, 64U, S420);
    s_file[1] = 0xD9U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    file(64U, 64U, S420);
    s_file[0] = 0x89U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    /* A segment that is not where the one before it ends. */
    file(64U, 64U, S420);
    s_file[5] = 7U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    s_file[5] = 1U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    s_file[5] = 0U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
    s_file[4] = 0xFFU;
    s_file[5] = 0xFFU;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());

    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_jpeg_head_read(NULL, 8U, RGB565, &s_head));
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_jpeg_head_read(s_file, 0U, RGB565, &s_head));
    TEST_ASSERT_EQUAL(KODE_DENIED, kdrv_jpeg_head_read(s_file, 8U, RGB565, NULL));
}

TEST_CASE("a file cut short is refused, and not read past", "[kdrv_jpeg_head]")
{
    file(64U, 64U, S420);
    for ( uint32_t n = 1U; s_len > n; n++ )
    {
        /* Its own room, so a read past it is one past the end. */
        uint8_t * const cut = malloc(n);

        TEST_ASSERT_NOT_NULL(cut);
        (void)memcpy(cut, s_file, n);
        TEST_ASSERT_EQUAL_MESSAGE(KODE_ERROR, kdrv_jpeg_head_read(cut, n, RGB565, &s_head), "a file cut short is refused");
        free(cut);
    }
    TEST_ASSERT_EQUAL(KODE_OK, head_of());
    /* What comes after a file's end is not its. */
    put16(0U);
    put(0xFFU);
    TEST_ASSERT_EQUAL(KODE_OK, head_of());
    /* An end before the picture is not its end. */
    s_file[s_at + 19U] = 0U;
    s_file[6] = 0xFFU;
    s_file[7] = 0xD9U;
    TEST_ASSERT_EQUAL(KODE_ERROR, head_of());
}

TEST_CASE("a marker's fill bytes are stepped over", "[kdrv_jpeg_head]")
{
    uint32_t at;

    file(64U, 64U, S420);
    at = s_at - 5U;                         /* the header's marker */
    (void)memmove(&s_file[at + 2U], &s_file[at], s_len - at);
    s_file[at]      = 0xFFU;
    s_file[at + 1U] = 0xFFU;
    s_len += 2U;
    TEST_ASSERT_EQUAL(KODE_OK, head_of());
    TEST_ASSERT_EQUAL_UINT32(s_at + 2U, s_head.at);
}

TEST_CASE("what the decoder is told is written in the file, and nothing else", "[kdrv_jpeg_head]")
{
    uint8_t was[FILE_CAP];

    file(17U, 33U, S420);
    (void)memcpy(was, s_file, sizeof(was));
    TEST_ASSERT_EQUAL(KODE_OK, head_of());
    kdrv_jpeg_head_tell(s_file, &s_head);
    TEST_ASSERT_EQUAL_HEX8(0U, s_file[s_at]);
    TEST_ASSERT_EQUAL_HEX8(16U, s_file[s_at + 1U]);
    TEST_ASSERT_EQUAL_HEX8(0U, s_file[s_at + 2U]);
    TEST_ASSERT_EQUAL_HEX8(96U, s_file[s_at + 3U]);
    (void)memcpy(&s_file[s_at], &was[s_at], 4U);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(was, s_file, sizeof(was));

    /* A gray file's one component is one square, whatever it says. */
    file(410U, 502U, GRAY);
    s_file[s_at + 6U] = 0x22U;
    TEST_ASSERT_EQUAL(KODE_OK, head_of());
    TEST_ASSERT_EQUAL_UINT16(416U, s_head.told_w);
    TEST_ASSERT_EQUAL_UINT16(504U, s_head.told_h);
    kdrv_jpeg_head_tell(s_file, &s_head);
    TEST_ASSERT_EQUAL_HEX8(0x01U, s_file[s_at]);
    TEST_ASSERT_EQUAL_HEX8(0xF8U, s_file[s_at + 1U]);
    TEST_ASSERT_EQUAL_HEX8(0x01U, s_file[s_at + 2U]);
    TEST_ASSERT_EQUAL_HEX8(0xA0U, s_file[s_at + 3U]);
    TEST_ASSERT_EQUAL_HEX8(0x11U, s_file[s_at + 6U]);
}
