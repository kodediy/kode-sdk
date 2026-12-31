/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_es8311_sound.c
 * @brief What goes to the speaker equalized, and what goes as it is.
 *
 * The driver is the real source and the fake keeps every frame it writes.
 * These cases run after the pins cases, which bring the driver up.
 */
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_es8311.h"
#include "keq.h"
#include "ktone.h"

/** @brief The silence a sound right after an open starts with: six blocks. */
#define SETTLE_FRAMES  (6U * KTONE_BLOCK_FRAMES)
/** @brief The silence that brings a sound's end out of the equalizer. */
#define TAIL_FRAMES    (2U * KTONE_BLOCK_FRAMES)
/** @brief A sound whose last block is not whole. */
#define SOUND_FRAMES   1000U
/** @brief The same, in whole blocks. */
#define SOUND_BLOCKS   4U
/** @brief The level the tones here are played at. */
#define LEVEL          20000

static int16_t s_want[FAKE_TX_FRAMES];

/** @brief A codec just opened, and nothing written since. */
static void codec_just_opened(void)
{
    kdrv_es8311_req_t req = { .type = KDRV_ES8311_JOB_CLOSE };

    (void)kdrv_es8311_run(&req);
    fake_reset();
    req.type = KDRV_ES8311_JOB_OPEN;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_run(&req));
    g_tx_n = 0U;
}

/** @brief Equalize the blocks of s_want that hold a sound, and its end. */
static void want_equalized(uint32_t blocks)
{
    static keq_t q;

    keq_reset(&q);
    for ( uint32_t f = 0U; ((blocks * KTONE_BLOCK_FRAMES) + TAIL_FRAMES) > f; f += KTONE_BLOCK_FRAMES )
    {
        keq_run(&q, &s_want[SETTLE_FRAMES + f], KTONE_BLOCK_FRAMES);
    }
}

TEST_CASE("a sound is played equalized, to its very end", "[kdrv_es8311][sound]")
{
    static int16_t    sound[SOUND_FRAMES];
    kdrv_es8311_req_t req = { .type = KDRV_ES8311_JOB_PLAY, .buf = sound, .frames = SOUND_FRAMES };

    codec_just_opened();
    (void)memset(s_want, 0, sizeof(s_want));
    for ( uint32_t f = 0U; SOUND_FRAMES > f; ++f )
    {
        sound[f] = ktone_sample(0U, f, LEVEL);
        s_want[SETTLE_FRAMES + f] = sound[f];
    }
    want_equalized(SOUND_BLOCKS);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_run(&req));
    TEST_ASSERT_TRUE(FAKE_TX_FRAMES >= g_tx_n);
    TEST_ASSERT_TRUE((SETTLE_FRAMES + (SOUND_BLOCKS * KTONE_BLOCK_FRAMES) + TAIL_FRAMES) < g_tx_n);
    TEST_ASSERT_EQUAL_INT16_ARRAY(s_want, g_tx, g_tx_n);
    /* The caller's buffer is only read. */
    TEST_ASSERT_EQUAL_INT16(ktone_sample(0U, 100U, LEVEL), sound[100]);
}

/* The equalizer remembers the sound before, so a second one must not start
 * with it: the same sound twice is the same twice. */
TEST_CASE("a sound does not carry what the one before left", "[kdrv_es8311][sound]")
{
    kdrv_es8311_req_t req = { .type = KDRV_ES8311_JOB_TONE, .bin = 1U, .ms = 20U, .amp = LEVEL };
    uint32_t          first;

    codec_just_opened();
    (void)memset(s_want, 0, sizeof(s_want));
    for ( uint32_t f = 0U; (SOUND_BLOCKS * KTONE_BLOCK_FRAMES) > f; ++f )
    {
        s_want[SETTLE_FRAMES + f] = ktone_sample(1U, f, LEVEL);
    }
    want_equalized(SOUND_BLOCKS);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_run(&req));
    first = g_tx_n;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_run(&req));
    TEST_ASSERT_TRUE(FAKE_TX_FRAMES >= g_tx_n);
    TEST_ASSERT_EQUAL_INT16_ARRAY(s_want, g_tx, first);
    /* Settled already, so the second starts at once. */
    TEST_ASSERT_EQUAL_INT16_ARRAY(&s_want[SETTLE_FRAMES], &g_tx[first], g_tx_n - first);
}

/* The audio test compares what the microphone hears with what a good speaker
 * gives, so its tone goes out untouched. */
TEST_CASE("the audio test's tone is not equalized", "[kdrv_es8311][sound]")
{
    kdrv_es8311_req_t req = { .type = KDRV_ES8311_JOB_PROBE, .bin = 1U, .amp = LEVEL };
    uint32_t          at  = 0U;

    codec_just_opened();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_es8311_run(&req));
    while ( (g_tx_n > at) && (0 == g_tx[at]) )
    {
        ++at;
    }
    /* A tone's first sample is 0, so the one before the first heard. */
    TEST_ASSERT_GREATER_THAN_UINT32(0U, at);
    --at;
    for ( uint32_t f = 0U; KTONE_WIN_N > f; ++f )
    {
        TEST_ASSERT_EQUAL_INT16(ktone_sample(1U, f, LEVEL), g_tx[at + f]);
    }
}
