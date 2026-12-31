/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_dot_jpeg.c
 * @brief The worker's JPEG encodes, asked of AO_Display, which owns the codec.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kaos.h"
#include "kdrv_jpeg_head.h"
#include "kqp_config.h"

#include "test_dot_priv.h"

/* Only the worker encodes, one at a time, so it needs no lock. */
static display_ask_t s_ask;

kode_status_t td_jpeg_encode(const uint16_t *src, uint32_t w, uint32_t h, uint32_t quality, uint8_t *dst,
                             uint32_t cap, uint32_t *len)
{
    display_jpeg_t job;

    (void)memset(&job, 0, sizeof(job));
    job.src     = (const uint8_t *)(const void *)src;
    job.w       = (uint16_t)w;
    job.h       = (uint16_t)h;
    job.quality = (uint8_t)quality;
    job.px      = (uint8_t)KDRV_JPEG_PX_RGB565;
    job.dst     = dst;
    job.cap     = cap;
    return display_jpeg_encode(&s_ask, &job, KODE_TEST_DOT_JPEG_MS, len);
}
