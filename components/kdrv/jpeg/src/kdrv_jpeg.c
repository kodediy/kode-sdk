/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_jpeg.c
 * @brief The P4's JPEG codec.
 */
#include "kdrv_jpeg.h"

#include <stddef.h>
#include <string.h>

#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "esp_cache.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "sdkconfig.h"

#include "kode_log.h"

#define TAG "kdrv.jpeg"

/* A full frame at quality 90 measured 29 KB, and quality is an operator's
 * choice; 128 KB is four times the worst case anyone should ask for and
 * still a rounding error against 32 MB of PSRAM. */
#define JPEG_OUT_CAP    (128U * 1024U)

/* The engine's own deadline. A full frame takes 3 ms, so two seconds is not
 * a tuning parameter - it is the difference between "slow" and "the
 * peripheral is wedged", and the caller wants to hear about the second. */
#define JPEG_TIMEOUT_MS 2000

/* A decode's deadline: what it reads is an app's, and a file whose data ends
 * early never ends. The largest picture PSRAM holds takes under half of it. */
#define JPEG_DECODE_MS  500

/* The larger of the chip's two cache lines: what is aligned to it is to both. */
#if CONFIG_CACHE_L1_CACHE_LINE_SIZE > CONFIG_CACHE_L2_CACHE_LINE_SIZE
#define JPEG_LINE  ((uint32_t)CONFIG_CACHE_L1_CACHE_LINE_SIZE)
#else
#define JPEG_LINE  ((uint32_t)CONFIG_CACHE_L2_CACHE_LINE_SIZE)
#endif

_Static_assert((KDRV_JPEG_BLOCK_ALIGN % (uint32_t)CONFIG_CACHE_L1_CACHE_LINE_SIZE) == 0U, "a block is whole L1 lines");
_Static_assert((KDRV_JPEG_BLOCK_ALIGN % (uint32_t)CONFIG_CACHE_L2_CACHE_LINE_SIZE) == 0U, "a block is whole L2 lines");

static jpeg_encoder_handle_t s_enc;
static jpeg_decoder_handle_t s_dec;
static uint8_t              *s_out;
static size_t                s_out_cap;
/* A try-lock: khal_mutex_t only blocks, and AO_Display must never wait out another encode. */
static SemaphoreHandle_t     s_busy;   /**< Try-lock.                       */

kode_status_t kdrv_jpeg_init(void)
{
    if ( NULL != s_enc )
    {
        return KODE_OK;
    }

    /* Guarded on s_busy rather than created unconditionally: a caller that
     * retries after the engine or the buffer failed to allocate would
     * otherwise get a second mutex every time, leaking the first's control
     * block. Created unlocked, which is what makes the first
     * kdrv_jpeg_encode()'s xSemaphoreTake() succeed without anyone having to
     * give it first. */
    if ( NULL == s_busy )
    {
        s_busy = xSemaphoreCreateMutex();
        if ( NULL == s_busy )
        {
            KLOG_E(TAG, "no memory for the encode guard");
            return KODE_NO_RESOURCES;
        }
    }

    jpeg_encode_engine_cfg_t const cfg = { .timeout_ms = JPEG_TIMEOUT_MS };
    if ( jpeg_new_encoder_engine(&cfg, &s_enc) != ESP_OK )
    {
        KLOG_E(TAG, "the JPEG engine would not allocate");
        s_enc = NULL;
        return KODE_NO_RESOURCES;
    }

#if defined(CONFIG_KODEOS_MIRROR)
    /* What the mirror and the shots are lent. */
    jpeg_encode_memory_alloc_cfg_t const mcfg = {
        .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER,
    };
    /* The engine refuses output that does not start on a cache line; its allocator ensures it. */
    s_out = (uint8_t *)jpeg_alloc_encoder_mem(JPEG_OUT_CAP, &mcfg, &s_out_cap);
    if ( NULL == s_out )
    {
        KLOG_E(TAG, "no room for a %u KB output buffer",
               (unsigned)(JPEG_OUT_CAP / 1024U));
        (void)jpeg_del_encoder_engine(s_enc);
        s_enc = NULL;
        return KODE_NO_RESOURCES;
    }
#endif
    return KODE_OK;
}

/**
 * @brief The actual encode, assuming the caller already holds s_busy.
 *
 * Split out of kdrv_jpeg_encode() so kdrv_jpeg_selftest() can call it while
 * keeping the guard held across its own read of the result - see that
 * function's comment for why the public entry point cannot be reused
 * as-is. Never called with s_enc NULL or with s_busy unheld; its callers
 * already answer for that.
 *
 * @param pixels  The pixels.
 * @param px      What they are: KDRV_JPEG_PX_RGB565 or _RGB888.
 * @param w       Width in pixels.
 * @param h       Height in pixels.
 * @param quality 1..100.
 * @param out     Where the file goes: on a cache line, whole lines.
 * @param cap     Its room, bytes.
 * @param out_len Receives the file's length.
 * @return KODE_OK; KODE_NO_RESOURCES when the file does not fit; KODE_ERROR.
 */
static kode_status_t jpeg_encode_locked(const uint8_t *pixels, uint8_t px,
                                        uint32_t w, uint32_t h, uint32_t quality,
                                        uint8_t *out, uint32_t cap, uint32_t *out_len)
{
    jpeg_encode_cfg_t cfg = {
        .width         = w,
        .height        = h,
        .src_type      = JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample    = JPEG_DOWN_SAMPLING_YUV420,
        .image_quality = quality,
    };
    uint32_t n = 0U;

    if ( KDRV_JPEG_PX_RGB888 == px )
    {
        /* Blue first in memory, as the framebuffer: ESP-IDF names it by its fourcc, BGR24. */
        cfg.src_type = JPEG_ENCODE_IN_FORMAT_RGB888;
    }
    esp_err_t const err = jpeg_encoder_process(
        s_enc, &cfg, pixels, (uint32_t)((size_t)w * h * px),
        out, cap, &n);

    if ( ESP_OK != err )
    {
        kode_status_t rc = KODE_ERROR;

        /* Invalid state is how the engine says it ran out of room. */
        if ( (ESP_ERR_NO_MEM == err) || (ESP_ERR_INVALID_STATE == err) )
        {
            rc = KODE_NO_RESOURCES;
        }
        KLOG_W(TAG, "encode refused: %s", esp_err_to_name(err));
        return rc;
    }

    *out_len = n;
    return KODE_OK;
}

/**
 * @brief Whether a picture is one the encoder takes.
 * @param pixels  The pixels.
 * @param px      What they are: KDRV_JPEG_PX_RGB565 or _RGB888.
 * @param w       Width in pixels.
 * @param h       Height in pixels.
 * @param quality The quality.
 * @return true when it is.
 */
static bool jpeg_picture_ok(const uint8_t *pixels, uint8_t px, uint32_t w, uint32_t h, uint32_t quality)
{
    return (NULL != pixels) && ((KDRV_JPEG_PX_RGB565 == px) || (KDRV_JPEG_PX_RGB888 == px))
        && (0U != w) && (0U != h) && (KDRV_JPEG_SIDE_MAX >= w) && (KDRV_JPEG_SIDE_MAX >= h)
           && (0U != quality) && (100U >= quality);
}

kode_status_t kdrv_jpeg_encode(const uint8_t *pixels, uint8_t px, uint32_t w,
                               uint32_t h, uint32_t quality, uint8_t **out,
                               uint32_t *out_len)
{
    if ( (NULL == s_enc) || (NULL == s_out) )
    {
        return KODE_DENIED;
    }
    if ( !jpeg_picture_ok(pixels, px, w, h, quality) || (NULL == out) || (NULL == out_len) )
    {
        return KODE_DENIED;
    }

    /* Zero timeout: a refusal, not a wait. One engine and one output buffer
     * mean a second caller in here at the same time would read s_out as the
     * first is still writing it. */
    if ( xSemaphoreTake(s_busy, 0U) != pdTRUE )
    {
        KLOG_W(TAG, "an encode is already running; refusing the second caller");
        return KODE_DENIED;
    }

    kode_status_t const st = jpeg_encode_locked(pixels, px, w, h, quality,
                                                s_out, (uint32_t)s_out_cap, out_len);
    if ( KODE_OK == st )
    {
        *out = s_out;
    }
    /* Given back here, only after out and out_len are both set - this
     * caller is the general-purpose one, whose contract (kdrv_jpeg.h) is
     * that s_out is borrowed only until the NEXT call, not any longer. A
     * caller that needs to read it more than that one instant longer -
     * kdrv_jpeg_selftest() - does not come through here; it holds s_busy
     * itself instead. */
    (void)xSemaphoreGive(s_busy);
    return st;
}

kode_status_t kdrv_jpeg_encode_into(const uint8_t *pixels, uint8_t px, uint32_t w, uint32_t h,
                                    uint32_t quality, uint8_t *dst, uint32_t cap, uint32_t *len)
{
    kode_status_t rc = KODE_DENIED;

    if ( jpeg_picture_ok(pixels, px, w, h, quality) && (NULL != dst) && (NULL != len) )
    {
        /* The whole cache lines in the buffer: the engine writes memory under
         * the cache, and a line shared with something else would be lost. */
        /* cppcheck-suppress misra-c2012-11.4 ; the address is judged, never used: a cache line's multiple or not */
        uintptr_t const over = (uintptr_t)dst % JPEG_LINE;
        uint32_t        skip = 0U;
        uint32_t        room = 0U;

        if ( 0U != over )
        {
            skip = JPEG_LINE - (uint32_t)over;
        }
        if ( cap > skip )
        {
            room = ((cap - skip) / JPEG_LINE) * JPEG_LINE;
        }

        if ( KDRV_JPEG_ROOM_MIN > room )
        {
            rc = KODE_NO_RESOURCES;
        }
        else if ( KODE_OK != kdrv_jpeg_init() )
        {
            rc = KODE_ERROR;
        }
        else if ( xSemaphoreTake(s_busy, 0U) != pdTRUE )
        {
            KLOG_W(TAG, "an encode is already running; refusing the second caller");
        }
        else
        {
            uint32_t n = 0U;

            /* What the caller last wrote there is not left in the cache, to
             * land on the file later. */
            (void)esp_cache_msync(&dst[skip], room, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
            rc = jpeg_encode_locked(pixels, px, w, h, quality, &dst[skip], room, &n);
            (void)xSemaphoreGive(s_busy);
            if ( KODE_OK == rc )
            {
                if ( 0U != skip )
                {
                    (void)memmove(dst, &dst[skip], n);
                }
                *len = n;
            }
        }
    }
    return rc;
}

/**
 * @brief The decoder, made the first time.
 * @return true when it is there.
 */
static bool jpeg_decoder_ready(void)
{
    if ( NULL == s_dec )
    {
        jpeg_decode_engine_cfg_t const cfg = { .timeout_ms = JPEG_DECODE_MS };

        if ( jpeg_new_decoder_engine(&cfg, &s_dec) != ESP_OK )
        {
            KLOG_E(TAG, "the JPEG decoder would not allocate");
            s_dec = NULL;
        }
    }
    return NULL != s_dec;
}

kode_status_t kdrv_jpeg_decode(const uint8_t *jpeg, uint32_t len, uint8_t px, uint8_t *block, uint32_t bytes)
{
    kode_status_t rc = KODE_DENIED;

    /* cppcheck-suppress misra-c2012-11.4 ; the address is judged, never used: a cache line's multiple or not */
    if ( (NULL == jpeg) || (0U == len) || (NULL == block) || (((uintptr_t)block % KDRV_JPEG_BLOCK_ALIGN) != 0U)
         || (0U == bytes) || ((bytes % KDRV_JPEG_BLOCK_ALIGN) != 0U)
         || (KDRV_JPEG_PX_GRAY > px) || (KDRV_JPEG_PX_RGB888 < px) )
    {
        /* Denied. */
    }
    else if ( (KODE_OK != kdrv_jpeg_init()) )
    {
        rc = KODE_NO_RESOURCES;
    }
    else if ( xSemaphoreTake(s_busy, 0U) != pdTRUE )
    {
        KLOG_W(TAG, "the codec is already running; refusing the second caller");
    }
    else
    {
        rc = KODE_NO_RESOURCES;
        if ( jpeg_decoder_ready() )
        {
            jpeg_decode_cfg_t cfg = {
                .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
                .rgb_order     = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
                .conv_std      = JPEG_YUV_RGB_CONV_STD_BT601,
            };
            uint32_t n = 0U;

            if ( KDRV_JPEG_PX_GRAY == px )
            {
                cfg.output_format = JPEG_DECODE_OUT_FORMAT_GRAY;
            }
            else if ( KDRV_JPEG_PX_RGB888 == px )
            {
                cfg.output_format = JPEG_DECODE_OUT_FORMAT_RGB888;
            }
            else
            {
                /* RGB565, as written above. */
            }
            rc = KODE_OK;
            esp_err_t const err = jpeg_decoder_process(s_dec, &cfg, jpeg, len, block, bytes, &n);
            if ( ESP_OK != err )
            {
                KLOG_W(TAG, "decode refused: %s", esp_err_to_name(err));
                rc = KODE_ERROR;
            }
            if ( KDRV_JPEG_PX_GRAY == px )
            {
                /* The decoder goes on without colours after a gray file: it
                 * is not kept. */
                (void)jpeg_del_decoder_engine(s_dec);
                s_dec = NULL;
            }
        }
        (void)xSemaphoreGive(s_busy);
    }
    return rc;
}

kode_status_t kdrv_jpeg_selftest(void)
{
    if ( (NULL == s_enc) || (NULL == s_out) )
    {
        return KODE_NO_RESOURCES;
    }

    /* Same zero-timeout try-lock kdrv_jpeg_encode() uses, taken here
     * directly rather than through that function: kdrv_jpeg_encode() gives
     * s_busy back before it returns, and s_out is borrowed only until the
     * NEXT encode call - not until this function is done reading it. This
     * selftest runs on AO_Autotest's thread (inline, TEST_SYNC) and AO_
     * Display on its own, and with two cores AO_Display can run between
     * that give and the marker check
     * below, take the lock itself for a live frame, and overwrite s_out
     * mid-read: a codec that is fine would then report itself broken. Held
     * across jpeg_encode_locked() AND the read that follows, this window
     * does not exist. */
    if ( xSemaphoreTake(s_busy, 0U) != pdTRUE )
    {
        KLOG_W(TAG, "an encode is already running; refusing the second caller");
        return KODE_DENIED;
    }

    /* A 16x16 mid-grey square: small enough to cost nothing, large enough to
     * be a whole MCU at YUV420, which is where a misconfigured engine would
     * fall over. */
    static uint16_t square[16 * 16];
    for ( uint16_t i = 0U; (uint16_t)(16 * 16) > i; ++i )
    {
        square[i] = 0x7BEFU;
    }

    uint8_t const *const out = s_out;
    uint32_t len = 0U;
    kode_status_t const st =
        jpeg_encode_locked((const uint8_t *)square, (uint8_t)KDRV_JPEG_PX_RGB565, 16U, 16U, 80U, s_out,
                           (uint32_t)s_out_cap, &len);
    if ( KODE_OK != st )
    {
        (void)xSemaphoreGive(s_busy);
        return st;
    }
    /* SOI at the front, EOI at the back: the two markers that say the engine
     * produced a whole file rather than a truncated one. Read while s_busy
     * is still ours, so nothing else can have touched s_out since. */
    bool const whole = (4U <= len) && (0xFFU == out[0]) && (0xD8U == out[1])
                     && (0xFFU == out[len - 2U]) && (0xD9U == out[len - 1U]);
    (void)xSemaphoreGive(s_busy);
    return whole ? KODE_OK : KODE_ERROR;
}
