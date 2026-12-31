/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_jpeg.c
 * @brief kode_jpeg_encode(), kode_jpeg_decode() and their 24-bit pair, with AO_Display's side stood in for.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "qpc.h"
#include "Mockkdrv_jpeg.h"

#include "display_ask.h"
#include "fakes.h"
#include "kaos.h"
#include "khal_once.h"
#include "kode.h"
#include "kode_sys_priv.h"
#include "kqp.h"
#include "qf_support.h"

#define JP_W    40U
#define JP_H    2U
#define JP_CAP  2048U

static uint8_t        s_file[23];

static uint16_t       s_px[JP_W * JP_H];
static uint8_t        s_out[JP_CAP];
static kode_status_t  s_rc;     /* what the stand-in answers */
static uint32_t       s_made;
static display_jpeg_t s_job;    /* what it was asked */
static unsigned       s_asked;

/** @brief AO_Display's side: take the request, answer what the case says. */
static void owner_answers(void)
{
    const QEvt *e = NULL;

    TEST_ASSERT_EQUAL_INT(pdTRUE, xQueueReceive(AO_Display->eQueue, &e, 0U));
    TEST_ASSERT_EQUAL_INT(DISPLAY_JPEG_REQ_SIG, e->sig);

    DisplayJpegReqEvt const *const q = (DisplayJpegReqEvt const *)(void const *)e;

    s_job = q->job;
    s_asked++;
    TEST_ASSERT_TRUE(display_ask_take(q->ask, q->gen));
    display_ask_answer(q->ask, q->gen, s_rc, s_made);
    QF_gc(e);
}

static void jp_fresh(void)
{
    const QEvt *e = NULL;

    qf_support_init();
    qf_support_margin_queue(AO_Display);
    while ( xQueueReceive(AO_Display->eQueue, &e, 0U) == pdTRUE )
    {
        QF_gc(e);
    }
    atomic_store(&kode_sys_init_once.state, KHAL_ONCE_DONE);
    fake_time_reset();
    fake_sem_reset();
    Mockkdrv_jpeg_Init();
    s_rc    = KODE_OK;
    s_made  = 0U;
    s_asked = 0U;
}

static void jp_done(void)
{
    fake_sem_wait_hook(NULL);
    Mockkdrv_jpeg_Verify();
    Mockkdrv_jpeg_Destroy();
}

static size_t encode(size_t cap)
{
    fake_sem_wait_hook(&owner_answers);
    return kode_jpeg_encode(s_px, JP_W, JP_H, 80U, s_out, cap);
}

/** @brief Make the file: a header that says 4:4:4. */
static void file(uint16_t w, uint16_t h)
{
    static const uint8_t HEAD[] = { 0xFFU, 0xD8U, 0xFFU, 0xC0U, 0U, 17U, 8U, 0U, 0U, 0U, 0U,
                                    3U, 1U, 0x11U, 0U, 2U, 0x11U, 1U, 3U, 0x11U, 1U, 0xFFU, 0xD9U };

    (void)memcpy(s_file, HEAD, sizeof(s_file));
    s_file[7]  = (uint8_t)(h >> 8U);
    s_file[8]  = (uint8_t)h;
    s_file[9]  = (uint8_t)(w >> 8U);
    s_file[10] = (uint8_t)w;
}

static bool decode(size_t cap, uint32_t *w, uint32_t *h)
{
    fake_sem_wait_hook(&owner_answers);
    return kode_jpeg_decode(s_file, sizeof(s_file), s_px, cap, w, h);
}

TEST_CASE("an encode asks the codec's owner and answers the file's length", "[kode_jpeg]")
{
    jp_fresh();
    s_made = 321U;
    TEST_ASSERT_EQUAL_UINT(321U, encode(JP_CAP));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_PTR(s_px, s_job.src);
    TEST_ASSERT_EQUAL_UINT16(JP_W, s_job.w);
    TEST_ASSERT_EQUAL_UINT16(JP_H, s_job.h);
    TEST_ASSERT_EQUAL_UINT8(80U, s_job.quality);
    TEST_ASSERT_EQUAL_PTR(s_out, s_job.dst);
    TEST_ASSERT_EQUAL_UINT32(JP_CAP, s_job.cap);
    TEST_ASSERT_EQUAL_UINT8(KDRV_JPEG_PX_RGB565, s_job.px);
    jp_done();
}

TEST_CASE("24-bit pixels are asked as three bytes each, both ways", "[kode_jpeg]")
{
    static uint8_t px24[JP_W * JP_H * 3U];
    uint32_t       w = 0U;
    uint32_t       h = 0U;

    jp_fresh();
    s_made = 321U;
    fake_sem_wait_hook(&owner_answers);
    TEST_ASSERT_EQUAL_UINT(321U, kode_jpeg_encode_rgb888(px24, JP_W, JP_H, 80U, s_out, JP_CAP));
    TEST_ASSERT_EQUAL_PTR(px24, s_job.src);
    TEST_ASSERT_EQUAL_UINT8(KDRV_JPEG_PX_RGB888, s_job.px);
    TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode_rgb888(NULL, JP_W, JP_H, 80U, s_out, JP_CAP));
    TEST_ASSERT_EQUAL_STRING("kode_jpeg_encode_rgb888: no buffer", kode_error());

    file(JP_W, JP_H);
    fake_sem_wait_hook(&owner_answers);
    TEST_ASSERT_TRUE(kode_jpeg_decode_rgb888(s_file, sizeof(s_file), px24, JP_W * JP_H, &w, &h));
    TEST_ASSERT_EQUAL_UINT32(JP_W, w);
    TEST_ASSERT_EQUAL_UINT32(JP_H, h);
    TEST_ASSERT_EQUAL_UINT8(KDRV_JPEG_PX_RGB888, s_job.px);
    /* The room is counted in pixels, not in bytes. */
    TEST_ASSERT_FALSE(kode_jpeg_decode_rgb888(s_file, sizeof(s_file), px24, (JP_W * JP_H) - 1U, &w, &h));
    TEST_ASSERT_EQUAL_STRING("the picture is 40x2: it does not fit in 79 pixels", kode_error());
    TEST_ASSERT_FALSE(kode_jpeg_decode_rgb888(NULL, 5U, px24, JP_W * JP_H, &w, &h));
    TEST_ASSERT_EQUAL_STRING("kode_jpeg_decode_rgb888: no buffer", kode_error());
    jp_done();
}

TEST_CASE("an encode says why it failed", "[kode_jpeg]")
{
    jp_fresh();
    s_rc = KODE_NO_RESOURCES;
    TEST_ASSERT_EQUAL_UINT(0U, encode(JP_CAP));
    TEST_ASSERT_EQUAL_STRING("the JPEG does not fit in 2048 bytes", kode_error());
    s_rc = KODE_DENIED;
    TEST_ASSERT_EQUAL_UINT(0U, encode(JP_CAP));
    TEST_ASSERT_EQUAL_STRING("the JPEG codec is busy", kode_error());
    s_rc = KODE_ERROR;
    TEST_ASSERT_EQUAL_UINT(0U, encode(JP_CAP));
    TEST_ASSERT_EQUAL_STRING("the JPEG codec refused the picture", kode_error());
    s_rc = KODE_IO_ERROR;
    TEST_ASSERT_EQUAL_UINT(0U, encode(JP_CAP));
    TEST_ASSERT_EQUAL_STRING("the JPEG codec did not answer", kode_error());
    TEST_ASSERT_EQUAL_UINT(4U, s_asked);

    /* Nobody takes it. */
    fake_sem_wait_hook(NULL);
    TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode(s_px, JP_W, JP_H, 80U, s_out, JP_CAP));
    TEST_ASSERT_EQUAL_STRING("the JPEG codec did not answer", kode_error());
    jp_done();
}

TEST_CASE("an encode malformed is refused before it is asked", "[kode_jpeg]")
{
    jp_fresh();
    TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode(NULL, JP_W, JP_H, 80U, s_out, JP_CAP));
    TEST_ASSERT_EQUAL_STRING("kode_jpeg_encode: no buffer", kode_error());
    TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode(s_px, JP_W, JP_H, 80U, NULL, JP_CAP));
    TEST_ASSERT_EQUAL_STRING("kode_jpeg_encode: no buffer", kode_error());

    static const struct { uint32_t w; uint32_t h; uint32_t q; } BAD[] = {
        { 0U, JP_H, 80U }, { JP_W, 0U, 80U }, { KODE_JPEG_SIDE_MAX + 1U, JP_H, 80U },
        { JP_W, KODE_JPEG_SIDE_MAX + 1U, 80U },
    };
    for ( size_t i = 0U; (sizeof(BAD) / sizeof(BAD[0])) > i; i++ )
    {
        TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode(s_px, BAD[i].w, BAD[i].h, BAD[i].q, s_out, JP_CAP));
        TEST_ASSERT_EQUAL_STRING("a picture's sides are 1 to 16383 pixels", kode_error());
    }
    TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode(s_px, JP_W, JP_H, 0U, s_out, JP_CAP));
    TEST_ASSERT_EQUAL_STRING("a JPEG's quality is 1 to 100", kode_error());
    TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode(s_px, JP_W, JP_H, 101U, s_out, JP_CAP));
    TEST_ASSERT_EQUAL_STRING("a JPEG's quality is 1 to 100", kode_error());
    TEST_ASSERT_EQUAL_UINT(0U, kode_jpeg_encode(s_px, JP_W, JP_H, 80U, s_out, KODE_JPEG_BYTES_MIN - 1U));
    TEST_ASSERT_EQUAL_STRING("a JPEG's room is at least 1280 bytes", kode_error());
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)uxQueueMessagesWaiting(AO_Display->eQueue));
    jp_done();
}

TEST_CASE("a decode asks the codec's owner and answers the picture's size", "[kode_jpeg]")
{
    uint32_t w = 0U;
    uint32_t h = 0U;

    jp_fresh();
    file(JP_W, JP_H);
    TEST_ASSERT_TRUE(decode(JP_W * JP_H, &w, &h));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(JP_W, w);
    TEST_ASSERT_EQUAL_UINT32(JP_H, h);
    TEST_ASSERT_TRUE_MESSAGE(s_file != s_job.src, "the owner is handed a copy of the file");
    TEST_ASSERT_EQUAL_UINT32(sizeof(s_file), s_job.src_len);

    /* Whoever knows its size does not ask for it. */
    file(JP_W, JP_H);
    TEST_ASSERT_TRUE(decode(JP_W * JP_H, NULL, NULL));
    TEST_ASSERT_EQUAL_UINT(2U, s_asked);
    jp_done();
}

TEST_CASE("a decode with no room says the picture's size", "[kode_jpeg]")
{
    uint32_t w = 0U;
    uint32_t h = 0U;

    jp_fresh();
    file(640U, 480U);
    TEST_ASSERT_FALSE(decode(JP_W * JP_H, &w, &h));
    TEST_ASSERT_EQUAL_STRING("the picture is 640x480: it does not fit in 80 pixels", kode_error());
    TEST_ASSERT_EQUAL_UINT32(640U, w);
    TEST_ASSERT_EQUAL_UINT32(480U, h);

    /* Asked for its size alone. */
    file(640U, 480U);
    w = 0U;
    h = 0U;
    TEST_ASSERT_FALSE(kode_jpeg_decode(s_file, sizeof(s_file), NULL, 0U, &w, &h));
    TEST_ASSERT_EQUAL_UINT32(640U, w);
    TEST_ASSERT_EQUAL_UINT32(480U, h);
    TEST_ASSERT_EQUAL_UINT(0U, s_asked);
    jp_done();
}

TEST_CASE("a decode says why it failed", "[kode_jpeg]")
{
    uint32_t w = 7U;
    uint32_t h = 7U;

    jp_fresh();
    file(JP_W, JP_H);
    s_file[0] = 0U;
    TEST_ASSERT_FALSE(decode(JP_W * JP_H, &w, &h));
    TEST_ASSERT_EQUAL_STRING("not a JPEG the chip decodes", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, w);
    TEST_ASSERT_EQUAL_UINT32(0U, h);

    static const struct { kode_status_t rc; const char *says; } SAYS[] = {
        { KODE_ERROR, "not a JPEG the chip decodes" },
        { KODE_NO_RESOURCES, "out of memory" },
        { KODE_DENIED, "the JPEG codec is busy" },
        { KODE_IO_ERROR, "the JPEG codec did not answer" },
    };
    for ( size_t i = 0U; (sizeof(SAYS) / sizeof(SAYS[0])) > i; i++ )
    {
        s_rc = SAYS[i].rc;
        file(JP_W, JP_H);
        TEST_ASSERT_FALSE(decode(JP_W * JP_H, &w, &h));
        TEST_ASSERT_EQUAL_STRING(SAYS[i].says, kode_error());
    }
    jp_done();
}

TEST_CASE("a decode malformed is refused before it is asked", "[kode_jpeg]")
{
    uint32_t w = 7U;
    uint32_t h = 7U;

    jp_fresh();
    TEST_ASSERT_FALSE(kode_jpeg_decode(NULL, 5U, s_px, JP_W * JP_H, &w, &h));
    TEST_ASSERT_EQUAL_STRING("kode_jpeg_decode: no buffer", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, w);
    TEST_ASSERT_EQUAL_UINT32(0U, h);
    TEST_ASSERT_FALSE(kode_jpeg_decode(s_file, 0U, s_px, JP_W * JP_H, &w, &h));
    TEST_ASSERT_EQUAL_STRING("not a JPEG the chip decodes", kode_error());
    TEST_ASSERT_FALSE(kode_jpeg_decode(s_file, 5U, NULL, 1U, &w, &h));
    TEST_ASSERT_EQUAL_STRING("kode_jpeg_decode: no buffer", kode_error());
    TEST_ASSERT_EQUAL_UINT(0U, s_asked);
    jp_done();
}
