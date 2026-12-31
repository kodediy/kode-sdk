/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file display_jpeg.c
 * @brief The JPEG codec behind AO_Display: the requests, their answers and a decode's rows.
 */
#include "display_jpeg.h"
#include "display_ask.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "kaos.h"
#include "kdrv_jpeg.h"
#include "khal_system.h"
#include "kode_log.h"

#define TAG "kaos.display"

/**
 * @brief How long an asker goes on waiting for work AO_Display has started, ms.
 *
 * Past the driver's own bounds, 2 s for an encode and half a second for a
 * decode.
 */
#define JPEG_RUN_MAX_MS  3000U

#define GRAY_R_SHIFT   11U  /**< Red's place in a pixel. */
#define GRAY_G_SHIFT   5U   /**< Green's. */
#define GRAY_TO_5      3U   /**< A byte down to red's or blue's five bits. */
#define GRAY_TO_6      2U   /**< A byte down to green's six. */

/**
 * @brief Encode, as display_jpeg_run_t.
 * @param job The picture and the room.
 * @param len Receives the file's length.
 * @return kdrv_jpeg_encode_into()'s.
 */
static kode_status_t run_encode(display_jpeg_t const *job, uint32_t *len)
{
    return kdrv_jpeg_encode_into(job->src, job->px, job->w, job->h, job->quality, job->dst, job->cap, len);
}

/**
 * @brief Decode, as display_jpeg_run_t.
 * @param job The file and the block.
 * @param len Untouched.
 * @return kdrv_jpeg_decode()'s.
 */
static kode_status_t run_decode(display_jpeg_t const *job, uint32_t *len)
{
    (void)len;
    return kdrv_jpeg_decode(job->src, job->src_len, job->px, job->dst, job->cap);
}

/**
 * @brief Post a request to AO_Display, leaving its queue the margin it keeps.
 *
 * A dry pool or a queue with no room makes no request.
 *
 * @param ask The asker's state.
 * @param job What to work on; copied into the request.
 * @param run The encode or the decode.
 * @param gen The asker's tag for this request.
 * @return true once the request is in AO_Display's queue.
 */
static bool jpeg_post(display_ask_t *ask, display_jpeg_t const *job, display_jpeg_run_t run, uint32_t gen)
{
    DisplayJpegReqEvt * const e = Q_NEW_X(DisplayJpegReqEvt, 0U, DISPLAY_JPEG_REQ_SIG);
    bool posted = false;

    if ( NULL != e )
    {
        e->job = *job;
        e->run = run;
        e->ask = ask;
        e->gen = gen;
        /* A request that does not fit is recycled by the post itself. */
        posted = QACTIVE_POST_X(AO_Display, &e->super, KQP_DISPLAY_CMD_MARGIN, (void *)0);
    }
    return posted;
}

/**
 * @brief Ask AO_Display for an encode or a decode, and wait for it.
 * @param ask        The asker's state.
 * @param job        What to work on.
 * @param run        Which of the two.
 * @param timeout_ms How long to wait for it to be taken.
 * @param what       What was asked, for the log.
 * @return The answer's status; KODE_TIMEOUT when AO_Display did not take it.
 */
static kode_status_t jpeg_ask(display_ask_t *ask, display_jpeg_t const *job, display_jpeg_run_t run,
                              uint32_t timeout_ms, const char *what)
{
    kode_status_t rc  = KODE_TIMEOUT;
    uint32_t      gen = 0U;

    if ( display_ask_begin(ask, &gen) && jpeg_post(ask, job, run, gen) )
    {
        rc = display_ask_end(ask, gen, timeout_ms, JPEG_RUN_MAX_MS, what);
    }
    else
    {
        KLOG_W(TAG, "%s: AO_Display has no room for it", what);
    }
    return rc;
}

void display_jpeg_answer(DisplayJpegReqEvt const *q)
{
    if ( !display_ask_take(q->ask, q->gen) )
    {
        KLOG_W(TAG, "a JPEG request its asker stopped waiting for is dropped");
    }
    else
    {
        uint32_t            len = 0U;
        kode_status_t const rc  = q->run(&q->job, &len);

        display_ask_answer(q->ask, q->gen, rc, len);
    }
}

kode_status_t display_jpeg_encode(display_ask_t *ask, display_jpeg_t const *job, uint32_t timeout_ms,
                                  uint32_t *len)
{
    kode_status_t rc = KODE_DENIED;

    if ( (NULL != ask) && (NULL != job) && (NULL != len) )
    {
        *len = 0U;
        rc   = jpeg_ask(ask, job, &run_encode, timeout_ms, "a JPEG encode");
        if ( KODE_OK == rc )
        {
            *len = ask->out;
        }
    }
    return rc;
}

/**
 * @brief Write one grey as a pixel of colour.
 * @param v  The grey.
 * @param px Bytes of the pixel: KDRV_JPEG_PX_RGB565 or _RGB888.
 * @param to The pixel.
 */
static void gray_put(uint32_t v, uint8_t px, uint8_t *to)
{
    if ( KDRV_JPEG_PX_RGB888 == px )
    {
        (void)memset(to, (int)v, KDRV_JPEG_PX_RGB888);
    }
    else
    {
        uint16_t const c = (uint16_t)(((v >> GRAY_TO_5) << GRAY_R_SHIFT) | ((v >> GRAY_TO_6) << GRAY_G_SHIFT)
                                      | (v >> GRAY_TO_5));

        /* cppcheck-suppress misra-c2012-21.15 ; the caller's bytes are not asked to be aligned */
        (void)memcpy(to, &c, sizeof(c));
    }
}

/**
 * @brief Copy a decode's rows, without what its squares add, into the asker's pixels.
 * @param head  What the file's header says.
 * @param block The block the decode wrote.
 * @param px    Bytes a pixel of the asker's: KDRV_JPEG_PX_RGB565 or _RGB888.
 * @param out   Receives the pixels.
 */
static void rows_out(kdrv_jpeg_head_t const *head, uint8_t const *block, uint8_t px, uint8_t *out)
{
    for ( uint32_t y = 0U; head->h > y; y++ )
    {
        /* Past the block's last row come the rows of squares it has side by side. */
        size_t const from = ((size_t)(y % head->told_h) * head->told_w) + ((size_t)(y / head->told_h) * head->across);
        uint8_t * const row = &out[(size_t)y * head->w * px];

        if ( KDRV_JPEG_PX_GRAY == head->px )
        {
            for ( uint32_t x = 0U; head->w > x; x++ )
            {
                gray_put(block[from + x], px, &row[(size_t)x * px]);
            }
        }
        else
        {
            (void)memcpy(row, &block[from * px], (size_t)head->w * px);
        }
    }
}

kode_status_t display_jpeg_decode(display_ask_t *ask, const uint8_t *jpeg, uint32_t len, uint8_t *out,
                                  uint8_t px, uint32_t cap, uint32_t timeout_ms, uint16_t *w, uint16_t *h)
{
    kdrv_jpeg_head_t head;
    kode_status_t    rc = KODE_DENIED;

    if ( (NULL != ask) && (NULL != jpeg) && ((NULL != out) || (0U == cap)) && (NULL != w) && (NULL != h) )
    {
        (void)memset(&head, 0, sizeof(head));
        rc = kdrv_jpeg_head_read(jpeg, len, px, &head);
        *w = head.w;
        *h = head.h;
        if ( (KODE_OK == rc) && (((uint32_t)head.w * head.h) > cap) )
        {
            rc = KODE_NO_RESOURCES;
        }
        if ( KODE_OK == rc )
        {
            /* The decode's block, then the file: a copy, for the decoder is told another size. */
            /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() answers void *: PSRAM is taken by name (rule 8) */
            uint8_t * const block = (uint8_t *)khal_alloc_psram(KDRV_JPEG_BLOCK_ALIGN, head.bytes + len);

            rc = KODE_NO_RESOURCES;
            if ( NULL != block )
            {
                display_jpeg_t job;

                (void)memcpy(&block[head.bytes], jpeg, len);
                kdrv_jpeg_head_tell(&block[head.bytes], &head);
                (void)memset(&job, 0, sizeof(job));
                job.src     = &block[head.bytes];
                job.src_len = len;
                job.w       = head.w;
                job.h       = head.h;
                job.px      = head.px;
                job.dst     = block;
                job.cap     = head.bytes;
                rc          = jpeg_ask(ask, &job, &run_decode, timeout_ms, "a JPEG decode");
                if ( KODE_OK == rc )
                {
                    rows_out(&head, block, px, out);
                }
            }
            if ( KODE_IO_ERROR == rc )
            {
                /* The codec may still use it: memory lost for good, and not
                 * handed to anybody else. */
                KLOG_E(TAG, "a JPEG decode keeps its block, %u KB of PSRAM", (unsigned)((head.bytes + len) / 1024U));
            }
            else
            {
                khal_free(block);   /* takes NULL */
            }
        }
    }
    return rc;
}
