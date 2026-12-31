/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_jpeg_head.c
 * @brief A JPEG's header, read and written for the ESP32-P4's decoder.
 */
#include "kdrv_jpeg_head.h"

#include <stdbool.h>
#include <stddef.h>

#define MARK         0xFFU  /**< What a marker begins with, and what may fill before it. */
#define MARK_SOI     0xD8U  /**< The file's start. */
#define MARK_EOI     0xD9U  /**< Its end. */
#define MARK_SOF0    0xC0U  /**< The header of a baseline picture. */
#define MARK_DHT     0xC4U  /**< The segments that may come before it. */
#define MARK_DQT     0xDBU
#define MARK_DRI     0xDDU
#define MARK_APP0    0xE0U
#define MARK_APP15   0xEFU
#define MARK_COM     0xFEU

#define MARK_BYTES   2U     /**< A marker's. */
#define SEG_BYTES    4U     /**< A segment's marker and its length. */
#define SEG_LEN_MIN  2U     /**< The least length: its own two bytes. */
#define BYTE_BITS    8U

/* A picture's header, from its marker. */
#define HEAD_PRECISION   4U
#define HEAD_SIZE        5U   /**< The height, then the width, two bytes each. */
#define HEAD_PARTS       9U   /**< How many components it has. */
#define HEAD_PART        10U  /**< The first of them, three bytes each. */
#define PART_BYTES       3U
#define PART_SAMPLING    1U   /**< Where the sampling is in a component. */
#define HEAD_LEN_FIXED   8U   /**< The length of a header, but for its components. */
#define PRECISION        8U   /**< Bits a sample, the decoder's only one. */
#define PARTS_GRAY       1U
#define PARTS_COLOUR     3U
#define ONE_SQUARE       0x11U  /**< A component sampled as one square. */

/* From the size, where kdrv_jpeg_head_tell() starts. */
#define AT_W         2U
#define AT_SAMPLING  (HEAD_PART + PART_SAMPLING - HEAD_SIZE)

/** @brief A sampling: the squares it is made of, and what the decoder takes of them. */
typedef struct {
    uint8_t sampling;  /**< The first component's, as the file has it.       */
    uint8_t w;         /**< Its square, pixels.                              */
    uint8_t h;
    uint8_t block;     /**< The 2D-DMA's block, pixels across, into a gray picture or RGB565: ESP-IDF's table. */
    uint8_t block888;  /**< The same into RGB888.                            */
    bool    gray;      /**< It comes out a byte a pixel.                     */
} jpeg_square_t;

/**
 * @brief Two bytes of a file, its first the high one.
 * @param p Where they are.
 * @return Their value.
 */
static uint32_t two_bytes(const uint8_t *p)
{
    return ((uint32_t)p[0] << BYTE_BITS) | p[1];
}

/**
 * @brief Whether a segment before the picture's header is one the decoder steps over.
 * @param marker Its marker.
 * @return true when it is.
 */
static bool stepped_over(uint8_t marker)
{
    return ((MARK_APP0 <= marker) && (MARK_APP15 >= marker)) || (MARK_COM == marker) || (MARK_DQT == marker)
           || (MARK_DHT == marker) || (MARK_DRI == marker);
}

/**
 * @brief Find a file's picture header, whole.
 * @param jpeg The file.
 * @param len  Its bytes.
 * @return Where its marker is; 0 when there is none.
 */
static uint32_t head_find(const uint8_t *jpeg, uint32_t len)
{
    uint32_t i  = MARK_BYTES;
    uint32_t at = 0U;
    bool     go = (MARK_BYTES < len) && (MARK == jpeg[0]) && (MARK_SOI == jpeg[1]);

    while ( go && ((len - i) >= SEG_BYTES) )
    {
        uint8_t const  marker = jpeg[i + 1U];
        uint32_t const seg    = two_bytes(&jpeg[i + MARK_BYTES]);

        go = (MARK == jpeg[i]);
        if ( go && (MARK == marker) )
        {
            i++;
        }
        else if ( go )
        {
            bool const whole = (SEG_LEN_MIN <= seg) && ((len - i - MARK_BYTES) >= seg);

            if ( whole && (MARK_SOF0 == marker) )
            {
                at = i;
            }
            go = whole && stepped_over(marker);
            i += MARK_BYTES + seg;
        }
        else
        {
            /* Not a marker: not a JPEG. */
        }
    }
    return at;
}

/**
 * @brief Whether a file has its end: one cut short keeps the decoder waiting for the rest.
 * @param jpeg The file.
 * @param from Where its picture's header is.
 * @param len  Its bytes.
 * @return true when it has.
 */
static bool has_end(const uint8_t *jpeg, uint32_t from, uint32_t len)
{
    uint32_t i   = len - MARK_BYTES;
    bool     end = false;

    /* From its last bytes, where it is but for what something else added. */
    while ( !end && (i > from) )
    {
        end = (MARK == jpeg[i]) && (MARK_EOI == jpeg[i + 1U]);
        i--;
    }
    return end;
}

/**
 * @brief The sampling of a picture's header.
 * @param head The header, from its marker.
 * @return It; NULL for one the decoder does not take.
 */
static const jpeg_square_t *square_of(const uint8_t *head)
{
    static const jpeg_square_t COLOUR[] = {
        { 0x11U, 8U, 8U, 32U, 40U, false },    /* 4:4:4 */
        { 0x21U, 16U, 8U, 64U, 32U, false },   /* 4:2:2 */
        { 0x22U, 16U, 16U, 48U, 32U, false },  /* 4:2:0 */
    };
    static const jpeg_square_t GRAY = { ONE_SQUARE, 8U, 8U, 96U, 96U, true };

    const jpeg_square_t *sq   = NULL;
    uint32_t const       seg  = two_bytes(&head[MARK_BYTES]);
    bool const           gray = (seg >= (HEAD_LEN_FIXED + PART_BYTES)) && (PRECISION == head[HEAD_PRECISION])
                                && (PARTS_GRAY == head[HEAD_PARTS]);
    bool const         colour = (seg >= (HEAD_LEN_FIXED + (PARTS_COLOUR * PART_BYTES)))
                                && (PRECISION == head[HEAD_PRECISION]) && (PARTS_COLOUR == head[HEAD_PARTS]);

    if ( gray )
    {
        /* A component alone is one square at a time, whatever its sampling. */
        sq = &GRAY;
    }
    else if ( colour && (ONE_SQUARE == head[HEAD_PART + PART_BYTES + PART_SAMPLING])
              && (ONE_SQUARE == head[HEAD_PART + (2U * PART_BYTES) + PART_SAMPLING]) )
    {
        for ( size_t i = 0U; (sizeof(COLOUR) / sizeof(COLOUR[0])) > i; i++ )
        {
            if ( COLOUR[i].sampling == head[HEAD_PART + PART_SAMPLING] )
            {
                sq = &COLOUR[i];
            }
        }
    }
    else
    {
        /* Not one it takes. */
    }
    return sq;
}

/**
 * @brief A length in whole units.
 * @param n    The length.
 * @param unit The unit.
 * @return The length rounded up to it.
 */
static uint32_t whole_units(uint32_t n, uint32_t unit)
{
    return ((n + (unit - 1U)) / unit) * unit;
}

kode_status_t kdrv_jpeg_head_read(const uint8_t *jpeg, uint32_t len, uint8_t px, kdrv_jpeg_head_t *head)
{
    kode_status_t rc = KODE_DENIED;

    if ( (NULL != jpeg) && (0U != len) && (NULL != head)
         && ((KDRV_JPEG_PX_RGB565 == px) || (KDRV_JPEG_PX_RGB888 == px)) )
    {
        const jpeg_square_t *sq = NULL;
        uint32_t const       at = head_find(jpeg, len);

        rc = KODE_ERROR;
        if ( (0U != at) && has_end(jpeg, at, len) )
        {
            sq = square_of(&jpeg[at]);
        }
        if ( NULL != sq )
        {
            uint32_t const h      = two_bytes(&jpeg[at + HEAD_SIZE]);
            uint32_t const w      = two_bytes(&jpeg[at + HEAD_SIZE + AT_W]);
            uint32_t const across = whole_units(w, sq->w);
            uint32_t       told_w = across;
            uint32_t       told_h = whole_units(h, sq->h);
            uint32_t       block  = sq->block;
            uint8_t        made   = px;

            if ( sq->gray )
            {
                made = (uint8_t)KDRV_JPEG_PX_GRAY;
            }
            else if ( KDRV_JPEG_PX_RGB888 == px )
            {
                block = sq->block888;
            }
            else
            {
                /* RGB565: as the table has it. */
            }
            if ( block > across )
            {
                told_w = across * (told_h / sq->h);
                told_h = sq->h;
            }
            /* A side of 0 makes told_w or told_h 0. */
            if ( (told_w >= block) && (KDRV_JPEG_SIDE_MAX >= told_w) && (0U != told_h)
                 && (KDRV_JPEG_SIDE_MAX >= told_h) )
            {
                head->w      = (uint16_t)w;
                head->h      = (uint16_t)h;
                head->told_w = (uint16_t)told_w;
                head->told_h = (uint16_t)told_h;
                head->across = (uint16_t)across;
                head->px     = made;
                head->at     = at + HEAD_SIZE;
                head->bytes  = whole_units(told_w * told_h * made, KDRV_JPEG_BLOCK_ALIGN);
                rc           = KODE_OK;
            }
        }
    }
    return rc;
}

void kdrv_jpeg_head_tell(uint8_t *jpeg, kdrv_jpeg_head_t const *head)
{
    uint8_t * const size = &jpeg[head->at];

    size[0]         = (uint8_t)(head->told_h >> BYTE_BITS);
    size[1]         = (uint8_t)head->told_h;
    size[AT_W]      = (uint8_t)(head->told_w >> BYTE_BITS);
    size[AT_W + 1U] = (uint8_t)head->told_w;
    if ( KDRV_JPEG_PX_GRAY == head->px )
    {
        size[AT_SAMPLING] = ONE_SQUARE;
    }
}
