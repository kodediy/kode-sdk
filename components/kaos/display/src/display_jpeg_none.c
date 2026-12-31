/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file display_jpeg_none.c
 * @brief display_jpeg_encode() and display_jpeg_decode() in a build without CONFIG_KODE_JPEG.
 */
#include "kaos.h"

#include "kode_log.h"

#define TAG "kaos.display"

kode_status_t display_jpeg_encode(display_ask_t *ask, display_jpeg_t const *job, uint32_t timeout_ms,
                                  uint32_t *len)
{
    (void)ask;
    (void)job;
    (void)timeout_ms;
    *len = 0U;
    KLOG_W(TAG, "the JPEG codec is not built (CONFIG_KODE_JPEG): the encode is refused");
    return KODE_DENIED;
}

kode_status_t display_jpeg_decode(display_ask_t *ask, const uint8_t *jpeg, uint32_t len, uint8_t *out,
                                  uint8_t px, uint32_t cap, uint32_t timeout_ms, uint16_t *w, uint16_t *h)
{
    (void)ask;
    (void)jpeg;
    (void)len;
    (void)out;
    (void)px;
    (void)cap;
    (void)timeout_ms;
    *w = 0U;
    *h = 0U;
    KLOG_W(TAG, "the JPEG codec is not built (CONFIG_KODE_JPEG): the decode is refused");
    return KODE_DENIED;
}
