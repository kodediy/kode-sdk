/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_es8311_stream_drop.c
 * @brief What reaches the codec: when a stream's writer drops what the ring
 *        holds, and before the first sound after an open.
 *
 * The driver is the real source. The fake's transmit half keeps the left slot
 * of every frame written, so a case reads what reached the codec. The job runs
 * inside the writer's wait for the drop. These cases run after the pins cases,
 * which bring the driver up.
 */
#include <stdint.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_es8311.h"
#include "ktone.h"

/** @brief The level of every frame of the sound that is dropped. */
#define OLD_LEVEL   8000
/** @brief Blocks of it the ring holds when the drop is asked. */
#define OLD_BLOCKS  3U
/** @brief Their frames. */
#define OLD_FRAMES  (OLD_BLOCKS * KTONE_BLOCK_FRAMES)
/** @brief The longest a drop waits for the job, in milliseconds. */
#define DROP_MS     100U

/**
 * @brief Run one job with no buffer on the driver, as AO_Audio's worker would.
 * @param type The job.
 * @return What the driver answered.
 */
static kode_status_t job(kdrv_es8311_job_t type)
{
    kdrv_es8311_req_t req = { .type = type };

    return kdrv_es8311_run(&req);
}

/** @brief Inside the drop's wait: the stream job runs, told first that nothing more comes. */
static void stream_runs(void)
{
    g_sem_wait_hook = NULL;
    kdrv_es8311_stream_end();
    TEST_ASSERT_EQUAL_INT(KODE_OK, job(KDRV_ES8311_JOB_STREAM));
}

/** @brief A codec just opened and a stream whose ring holds OLD_FRAMES of OLD_LEVEL. */
static void stream_full_of_old(void)
{
    static int16_t old[OLD_FRAMES];
    size_t         taken = 0U;

    (void)job(KDRV_ES8311_JOB_CLOSE);
    fake_reset();
    g_psram         = true;
    g_sem_wait_hook = NULL;
    TEST_ASSERT_EQUAL_INT(KODE_OK, job(KDRV_ES8311_JOB_OPEN));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_stream_reset());
    for ( uint32_t f = 0U; OLD_FRAMES > f; ++f )
    {
        old[f] = OLD_LEVEL;
    }
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_stream_write(kdrv_es8311_stream_id(), old, OLD_FRAMES, 1U, 0U, &taken));
    g_tx_n = 0U;
}

/** @brief How many frames that reached the codec are not silence. */
static uint32_t heard_frames(void)
{
    uint32_t heard = 0U;

    for ( uint32_t f = 0U; (g_tx_n > f) && (FAKE_TX_FRAMES > f); ++f )
    {
        if ( 0 != g_tx[f] )
        {
            ++heard;
        }
    }
    return heard;
}

TEST_CASE("a drop plays one block of what the ring held, faded out, and nothing after it",
          "[kdrv_es8311][stream]")
{
    uint32_t heard = 0U;
    int16_t  last  = OLD_LEVEL;

    stream_full_of_old();
    g_sem_wait_hook = stream_runs;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_stream_drop(kdrv_es8311_stream_id(), DROP_MS));
    TEST_ASSERT_NULL_MESSAGE(g_sem_wait_hook, "the drop never waited for the job");
    TEST_ASSERT_TRUE(FAKE_TX_FRAMES >= g_tx_n);

    for ( uint32_t f = 0U; g_tx_n > f; ++f )
    {
        if ( 0 != g_tx[f] )
        {
            if ( 0U == heard )
            {
                TEST_ASSERT_EQUAL_INT16_MESSAGE(OLD_LEVEL, g_tx[f], "the fade starts below the sound");
            }
            TEST_ASSERT_TRUE_MESSAGE(last >= g_tx[f], "the fade rises somewhere");
            last = g_tx[f];
            ++heard;
        }
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(KTONE_BLOCK_FRAMES, heard, "more than one block of the dropped sound was played");
    TEST_ASSERT_TRUE_MESSAGE((OLD_LEVEL / (int16_t)KTONE_BLOCK_FRAMES) >= last, "the fade ends above silence");
}

TEST_CASE("a drop for a stream that is not the one open is refused", "[kdrv_es8311][stream]")
{
    uint32_t id;

    stream_full_of_old();
    id = kdrv_es8311_stream_id();
    kdrv_es8311_stream_end();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_es8311_stream_drop(id, DROP_MS));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_es8311_stream_drop(0U, DROP_MS));
    TEST_ASSERT_EQUAL_INT(KODE_OK, job(KDRV_ES8311_JOB_STREAM));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(OLD_FRAMES, heard_frames(), "a refused drop took frames from the ring");
}

/** @brief The silence before the first frame of a short tone, in frames. */
static uint32_t silence_before_a_tone(void)
{
    kdrv_es8311_req_t const req   = { .type = KDRV_ES8311_JOB_TONE, .bin = 0U, .ms = 20U, .amp = OLD_LEVEL };
    uint32_t                quiet = 0U;

    g_tx_n = 0U;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_run(&req));
    TEST_ASSERT_TRUE_MESSAGE(FAKE_TX_FRAMES >= g_tx_n, "the fake kept too little to judge");
    TEST_ASSERT_TRUE_MESSAGE(0U < heard_frames(), "the tone never reached the codec");
    while ( 0 == g_tx[quiet] )
    {
        ++quiet;
    }
    return quiet;
}

TEST_CASE("the first sound after an open waits 200 ms for the amplifier, and the next one does not",
          "[kdrv_es8311][stream]")
{
    uint32_t const wait = KDRV_ES8311_RATE_HZ / 5U;   /* 200 ms */

    (void)job(KDRV_ES8311_JOB_CLOSE);
    fake_reset();
    TEST_ASSERT_EQUAL_INT(KODE_OK, job(KDRV_ES8311_JOB_OPEN));
    TEST_ASSERT_UINT32_WITHIN_MESSAGE(KTONE_BLOCK_FRAMES, wait + (KTONE_BLOCK_FRAMES / 2U), silence_before_a_tone(),
                                      "the first sound starts before the amplifier does, or long after");
    TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(KTONE_BLOCK_FRAMES, silence_before_a_tone(), "the second sound waited too");
}
