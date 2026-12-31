/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_sys_jpeg.c
 * @brief The JPEG codec for a task, through AO_Display.
 */
#include "kode_sys_internal.h"

#include <stddef.h>
#include <string.h>

#include "kaos.h"
#include "khal_once.h"
#include "khal_sync.h"

/** @brief How long AO_Display is given to take a request, ms. */
#define JPEG_WAIT_MS  2000U

/** @brief The requests' state, kept for good as AO_Display asks. Guarded by s_jpeg_lock. */
static display_ask_t s_jpeg_ask;

/** @brief One request at a time; made on the first call. */
static khal_mutex_t s_jpeg_lock;

/**
 * @brief Make the lock.
 * @return true when it exists.
 */
static bool jpeg_lock_make(void)
{
    s_jpeg_lock = khal_mutex_create();
    return NULL != s_jpeg_lock;
}

/**
 * @brief Take the one request's turn.
 * @return true when held; false when the lock could not be made.
 */
static bool jpeg_enter(void)
{
    static khal_once_t made;  /* the one-shot the lock is made by */
    bool const         ok = khal_once_try(&made, &jpeg_lock_make);

    if ( ok )
    {
        khal_mutex_lock(s_jpeg_lock);
    }
    return ok;
}

kode_status_t kode_block_jpeg_encode(const uint8_t *pixels, uint8_t px, uint32_t w, uint32_t h,
                                     uint32_t quality, uint8_t *jpeg, uint32_t cap, uint32_t *len)
{
    kode_status_t rc = KODE_TIMEOUT;

    *len = 0U;
    if ( jpeg_enter() )
    {
        display_jpeg_t job;

        (void)memset(&job, 0, sizeof(job));
        job.src     = pixels;
        job.px      = px;
        job.w       = (uint16_t)w;
        job.h       = (uint16_t)h;
        job.quality = (uint8_t)quality;
        job.dst     = jpeg;
        job.cap     = cap;
        rc          = display_jpeg_encode(&s_jpeg_ask, &job, JPEG_WAIT_MS, len);
        khal_mutex_unlock(s_jpeg_lock);
    }
    return rc;
}

kode_status_t kode_block_jpeg_decode(const uint8_t *jpeg, uint32_t len, uint8_t *pixels, uint8_t px,
                                     uint32_t cap, uint16_t *w, uint16_t *h)
{
    kode_status_t rc = KODE_TIMEOUT;

    *w = 0U;
    *h = 0U;
    if ( jpeg_enter() )
    {
        rc = display_jpeg_decode(&s_jpeg_ask, jpeg, len, pixels, px, cap, JPEG_WAIT_MS, w, h);
        khal_mutex_unlock(s_jpeg_lock);
    }
    return rc;
}
