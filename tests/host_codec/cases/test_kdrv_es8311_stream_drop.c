/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_es8311_stream_drop.c
 * @brief What the stream job plays when its writer drops what the ring holds.
 *
 * The driver is the real source. The fake's transmit half keeps the left slot
 * of every frame written, so a case reads what reached the codec. The job runs
 * inside the writer's wait for the drop. These cases run after the pins cases,
 * which bring the driver up.
 */
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_es8311.h"
#include "keq.h"
#include "ktone.h"

/** @brief The level of every frame of the sound that is dropped. */
#define OLD_LEVEL   8000
/** @brief Blocks of it the ring holds when the drop is asked. */
#define OLD_BLOCKS  3U
/** @brief Their frames. */
#define OLD_FRAMES  (OLD_BLOCKS * KTONE_BLOCK_FRAMES)
/** @brief The silence a sound right after an open starts with: six blocks. */
#define SETTLE_FRAMES  (6U * KTONE_BLOCK_FRAMES)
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

/**
 * @brief Whether what reached the codec is @p mono through the equalizer, and
 *        silence before and after it.
 * @param mono Whole blocks, taken from the start of the sound.
 * @param n    Their frames.
 */
static void heard_is(const int16_t *mono, uint32_t n)
{
    static int16_t want[FAKE_TX_FRAMES];
    static keq_t   q;
    uint32_t       f = SETTLE_FRAMES;

    TEST_ASSERT_TRUE(FAKE_TX_FRAMES >= g_tx_n);
    TEST_ASSERT_TRUE_MESSAGE((SETTLE_FRAMES + n + KEQ_LOOK_FRAMES) < g_tx_n, "the end of the sound never left the driver");
    (void)memset(want, 0, sizeof(want));
    (void)memcpy(&want[SETTLE_FRAMES], mono, n * sizeof(int16_t));
    keq_reset(&q);
    /* The sound and the two blocks that bring its end out. */
    for ( ; (SETTLE_FRAMES + n + (2U * KTONE_BLOCK_FRAMES)) > f; f += KTONE_BLOCK_FRAMES )
    {
        keq_run(&q, &want[f], KTONE_BLOCK_FRAMES);
    }
    TEST_ASSERT_EQUAL_INT16_ARRAY(want, g_tx, g_tx_n);
}

TEST_CASE("a drop plays one block of what the ring held, faded out, and nothing after it",
          "[kdrv_es8311][stream]")
{
    int16_t faded[KTONE_BLOCK_FRAMES];

    stream_full_of_old();
    g_sem_wait_hook = stream_runs;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_stream_drop(kdrv_es8311_stream_id(), DROP_MS));
    TEST_ASSERT_NULL_MESSAGE(g_sem_wait_hook, "the drop never waited for the job");

    for ( int32_t f = 0; (int32_t)KTONE_BLOCK_FRAMES > f; ++f )
    {
        faded[f] = (int16_t)((OLD_LEVEL * ((int32_t)KTONE_BLOCK_FRAMES - f)) / (int32_t)KTONE_BLOCK_FRAMES);
    }
    heard_is(faded, KTONE_BLOCK_FRAMES);
}

TEST_CASE("a drop for a stream that is not the one open is refused", "[kdrv_es8311][stream]")
{
    static int16_t old[OLD_FRAMES];
    uint32_t       id;

    stream_full_of_old();
    id = kdrv_es8311_stream_id();
    kdrv_es8311_stream_end();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_es8311_stream_drop(id, DROP_MS));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_es8311_stream_drop(0U, DROP_MS));
    TEST_ASSERT_EQUAL_INT(KODE_OK, job(KDRV_ES8311_JOB_STREAM));
    for ( uint32_t f = 0U; OLD_FRAMES > f; ++f )
    {
        old[f] = OLD_LEVEL;
    }
    /* All of it: a refused drop takes nothing from the ring. */
    heard_is(old, OLD_FRAMES);
}
