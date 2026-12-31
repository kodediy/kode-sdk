/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_jpeg.c
 * @brief The standard layer's JPEG: kode_jpeg_encode(), kode_jpeg_decode() and their 24-bit pair.
 */
#include "kode.h"

#include "kdrv_jpeg.h"
#include "kode_entry.h"
#include "kode_sys_internal.h"
#include "sdkconfig.h"

_Static_assert(KODE_JPEG_SIDE_MAX == KDRV_JPEG_SIDE_MAX, "the longest side is the codec's");

/* Two cache lines of the least room are lost to a buffer's edges at most. */
_Static_assert(KODE_JPEG_BYTES_MIN >= (KDRV_JPEG_ROOM_MIN + (2U * KDRV_JPEG_BLOCK_ALIGN)),
               "the least room leaves the codec its own");

/** @brief kode_error()'s text when the codec's owner refuses. */
#if defined(CONFIG_KODE_JPEG)
#define JPEG_DENIED "the JPEG codec is busy"
#else
#define JPEG_DENIED "the JPEG codec is not built: set CONFIG_KODE_JPEG=y"
#endif

/** @brief kode_error()'s text when the codec's owner never answered. */
#define JPEG_SILENT "the JPEG codec did not answer"

/** @brief Its text for a file the chip does not decode. */
#define JPEG_NOT_ONE "not a JPEG the chip decodes"

/**
 * @brief Check an encode's arguments, with kode_error() saying what is wrong.
 * @param call    The public call's name, for the error text.
 * @param pixels  The pixels.
 * @param w       The width.
 * @param h       The height.
 * @param quality The quality.
 * @param jpeg    The file's room.
 * @param cap     Its bytes.
 * @return true when they can be asked.
 */
static bool encode_args_ok(const char *call, const void *pixels, uint32_t w, uint32_t h, uint32_t quality,
                           const uint8_t *jpeg, size_t cap)
{
    bool ok = false;

    if ( (NULL == pixels) || (NULL == jpeg) )
    {
        kode_err_set("%s: no buffer", call);
    }
    else if ( (0U == w) || (KODE_JPEG_SIDE_MAX < w) || (0U == h) || (KODE_JPEG_SIDE_MAX < h) )
    {
        kode_err_set("a picture's sides are 1 to %u pixels", (unsigned)KODE_JPEG_SIDE_MAX);
    }
    else if ( (0U == quality) || (KODE_JPEG_QUALITY_MAX < quality) )
    {
        kode_err_set("a JPEG's quality is 1 to %u", (unsigned)KODE_JPEG_QUALITY_MAX);
    }
    else if ( KODE_JPEG_BYTES_MIN > cap )
    {
        kode_err_set("a JPEG's room is at least %u bytes", (unsigned)KODE_JPEG_BYTES_MIN);
    }
    else
    {
        ok = true;
    }
    return ok;
}

/**
 * @brief Compress a picture: both depths' public calls.
 * @param call    The public call's name, for the error text.
 * @param pixels  The pixels, of any alignment.
 * @param px      A pixel's bytes, a KDRV_JPEG_PX_*.
 * @param w       The width.
 * @param h       The height.
 * @param quality The quality.
 * @param jpeg    The file's room.
 * @param cap     Its bytes.
 * @return The file's bytes; 0 with kode_error() saying why.
 */
static size_t encode(const char *call, const void *pixels, uint8_t px, uint32_t w, uint32_t h, uint32_t quality,
                     uint8_t *jpeg, size_t cap)
{
    uint32_t made = 0U;

    if ( kode_enter(call) && encode_args_ok(call, pixels, w, h, quality, jpeg, cap) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; pixels of either depth, read as bytes from here on */
        kode_status_t const rc = kode_block_jpeg_encode((const uint8_t *)pixels, px, w, h, quality, jpeg,
                                                       (uint32_t)cap, &made);

        switch ( rc )
        {
            case KODE_OK: {
                break;
            }
            case KODE_DENIED: {
                kode_err_set(JPEG_DENIED);
                break;
            }
            case KODE_NO_RESOURCES: {
                kode_err_set("the JPEG does not fit in %u bytes", (unsigned)cap);
                break;
            }
            case KODE_ERROR: {
                kode_err_set("the JPEG codec refused the picture");
                break;
            }
            default: {
                kode_err_set(JPEG_SILENT);
                break;
            }
        }
    }
    return made;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
size_t kode_jpeg_encode(const uint16_t *rgb565, uint32_t w, uint32_t h, uint32_t quality, uint8_t *jpeg,
                        size_t cap)
{
    return encode("kode_jpeg_encode", rgb565, (uint8_t)KDRV_JPEG_PX_RGB565, w, h, quality, jpeg, cap);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
size_t kode_jpeg_encode_rgb888(const uint8_t *rgb888, uint32_t w, uint32_t h, uint32_t quality, uint8_t *jpeg,
                               size_t cap)
{
    return encode("kode_jpeg_encode_rgb888", rgb888, (uint8_t)KDRV_JPEG_PX_RGB888, w, h, quality, jpeg, cap);
}

/**
 * @brief Say why a decode failed.
 * @param rc   Its status.
 * @param w    The picture's width, 0 when not known.
 * @param h    Its height, likewise.
 * @param cap  The room it had, in pixels.
 */
static void decode_err(kode_status_t rc, uint32_t w, uint32_t h, size_t cap)
{
    switch ( rc )
    {
        case KODE_DENIED: {
            kode_err_set(JPEG_DENIED);
            break;
        }
        case KODE_NO_RESOURCES: {
            if ( (w * h) > cap )
            {
                kode_err_set("the picture is %ux%u: it does not fit in %u pixels", (unsigned)w, (unsigned)h,
                             (unsigned)cap);
            }
            else
            {
                kode_err_set("out of memory");
            }
            break;
        }
        case KODE_ERROR: {
            kode_err_set(JPEG_NOT_ONE);
            break;
        }
        default: {
            kode_err_set(JPEG_SILENT);
            break;
        }
    }
}

/**
 * @brief Decompress a JPEG: both depths' public calls.
 * @param call   The public call's name, for the error text.
 * @param jpeg   The file.
 * @param len    Its bytes.
 * @param pixels Receives the pixels; NULL with @p cap 0.
 * @param px     A pixel's bytes, a KDRV_JPEG_PX_*.
 * @param cap    Its room, in pixels.
 * @param w      Receives the width; may be NULL.
 * @param h      Receives the height; may be NULL.
 * @return true when @p pixels holds the picture; false with kode_error() saying why.
 */
static bool decode(const char *call, const uint8_t *jpeg, size_t len, void *pixels, uint8_t px, size_t cap,
                   uint32_t *w, uint32_t *h)
{
    uint16_t wide = 0U;
    uint16_t high = 0U;
    bool     done = false;

    if ( kode_enter(call) )
    {
        if ( (NULL == jpeg) || ((NULL == pixels) && (0U != cap)) )
        {
            kode_err_set("%s: no buffer", call);
        }
        else if ( 0U == len )
        {
            kode_err_set(JPEG_NOT_ONE);
        }
        else
        {
            /* cppcheck-suppress misra-c2012-11.5 ; pixels of either depth, written as bytes from here on */
            kode_status_t const rc = kode_block_jpeg_decode(jpeg, (uint32_t)len, (uint8_t *)pixels, px,
                                                            (uint32_t)cap, &wide, &high);

            done = (KODE_OK == rc);
            if ( !done )
            {
                decode_err(rc, wide, high, cap);
            }
        }
    }
    if ( NULL != w )
    {
        *w = wide;
    }
    if ( NULL != h )
    {
        *h = high;
    }
    return done;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_jpeg_decode(const uint8_t *jpeg, size_t len, uint16_t *rgb565, size_t cap, uint32_t *w,
                      uint32_t *h)
{
    return decode("kode_jpeg_decode", jpeg, len, rgb565, (uint8_t)KDRV_JPEG_PX_RGB565, cap, w, h);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_jpeg_decode_rgb888(const uint8_t *jpeg, size_t len, uint8_t *rgb888, size_t cap, uint32_t *w,
                             uint32_t *h)
{
    return decode("kode_jpeg_decode_rgb888", jpeg, len, rgb888, (uint8_t)KDRV_JPEG_PX_RGB888, cap, w, h);
}
