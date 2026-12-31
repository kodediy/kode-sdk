/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_keq.c
 * @brief The speaker's equalizer: what it does to each pitch, and the ceiling
 *        nothing it is given gets past.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "keq.h"

/** @brief The rate everything here is at. */
#define RATE     48000.0
/** @brief Frames given at a time, as the driver does. */
#define BLOCK    256U
/** @brief Half a second: long enough for the gain to have come to rest. */
#define FRAMES   24064U
/** @brief The last frames, which are measured. */
#define MEASURE  4800U

static keq_t   s_q;
static int16_t s_buf[FRAMES];

/** @brief Pass all of s_buf through, a block at a time, from a reset. */
static void run_all(void)
{
    keq_reset(&s_q);
    for ( size_t f = 0U; FRAMES > f; f += BLOCK )
    {
        keq_run(&s_q, &s_buf[f], BLOCK);
    }
}

/** @brief Fill s_buf with a sine. */
static void sine(double hz, double amp)
{
    for ( size_t f = 0U; FRAMES > f; ++f )
    {
        s_buf[f] = (int16_t)lrint(amp * sin((2.0 * M_PI * hz * (double)f) / RATE));
    }
}

/** @brief How many decibels a quiet sine of @p hz comes out louder by. */
static double gain_db(double hz)
{
    double const amp = 1000.0;
    double       sum = 0.0;

    sine(hz, amp);
    run_all();
    for ( size_t f = FRAMES - MEASURE; FRAMES > f; ++f )
    {
        sum += (double)s_buf[f] * (double)s_buf[f];
    }
    return 10.0 * log10((sum / (double)MEASURE) / ((amp * amp) / 2.0));
}

/** @brief The highest sample in s_buf, either side. */
static int32_t highest(void)
{
    int32_t high = 0;

    for ( size_t f = 0U; FRAMES > f; ++f )
    {
        int32_t const v = labs((long)s_buf[f]);

        high = (v > high) ? v : high;
    }
    return high;
}

TEST_CASE("each pitch is raised or lowered by what the filters were designed for", "[keq]")
{
    static const struct { double hz; double db; } k_at[] = {
        {   100.0,  -12.1 },
        {   280.0,    7.6 },
        {   500.0,   10.9 },
        {   800.0,    8.5 },
        {  1300.0,   -4.4 },
        {  1600.0,   -3.1 },
        {  3000.0,    3.1 },
        {  7400.0,   -4.3 },
        { 12000.0,    3.5 },
    };

    for ( size_t i = 0U; (sizeof(k_at) / sizeof(k_at[0])) > i; ++i )
    {
        TEST_ASSERT_DOUBLE_WITHIN(0.2, k_at[i].db, gain_db(k_at[i].hz));
    }
}

TEST_CASE("nothing gets past the ceiling, however loud it goes in", "[keq]")
{
    static const double k_hz[] = { 60.0, 300.0, 500.0, 700.0, 3000.0, 9000.0 };

    for ( size_t i = 0U; (sizeof(k_hz) / sizeof(k_hz[0])) > i; ++i )
    {
        sine(k_hz[i], 32767.0);
        run_all();
        TEST_ASSERT_LESS_OR_EQUAL_INT32(KEQ_PEAK_MAX, highest());
    }
    srand(1);
    for ( size_t f = 0U; FRAMES > f; ++f )
    {
        s_buf[f] = (0 == (rand() & 1)) ? INT16_MIN : INT16_MAX;
    }
    run_all();
    TEST_ASSERT_LESS_OR_EQUAL_INT32(KEQ_PEAK_MAX, highest());
}

/* A peak cut flat is a buzz; a peak the gain was already down for is not. A
 * sine stays a sine: what is left after taking its own pitch away is small. */
TEST_CASE("a sine the limiter holds is turned down, not cut flat", "[keq]")
{
    double const w    = (2.0 * M_PI * 500.0) / RATE;
    double       re   = 0.0;
    double       im   = 0.0;
    double       all  = 0.0;
    double       tone;

    sine(500.0, 32767.0);
    run_all();
    for ( size_t f = FRAMES - MEASURE; FRAMES > f; ++f )
    {
        double const v = (double)s_buf[f];

        re  += v * cos(w * (double)f);
        im  += v * sin(w * (double)f);
        all += v * v;
    }
    tone = (2.0 * ((re * re) + (im * im))) / (double)MEASURE;
    TEST_ASSERT_GREATER_THAN_INT32((KEQ_PEAK_MAX * 9) / 10, highest());
    TEST_ASSERT_LESS_THAN_DOUBLE(0.0001, (all - tone) / all);
}

TEST_CASE("a sound comes out one frame less than the look-ahead late", "[keq]")
{
    (void)memset(s_buf, 0, sizeof(s_buf));
    s_buf[0] = 10000;
    keq_reset(&s_q);
    keq_run(&s_q, s_buf, BLOCK);

    for ( size_t f = 0U; (KEQ_LOOK_FRAMES - 1U) > f; ++f )
    {
        TEST_ASSERT_EQUAL_INT16(0, s_buf[f]);
    }
    TEST_ASSERT_GREATER_THAN_INT16(5000, s_buf[KEQ_LOOK_FRAMES - 1U]);
}

TEST_CASE("silence stays silence after a sound has rung out, and after a reset", "[keq]")
{
    sine(500.0, 32767.0);
    keq_reset(&s_q);
    keq_run(&s_q, s_buf, BLOCK);
    keq_reset(&s_q);
    (void)memset(s_buf, 0, sizeof(s_buf));
    keq_run(&s_q, s_buf, FRAMES);
    TEST_ASSERT_EQUAL_INT32(0, highest());

    sine(500.0, 32767.0);
    keq_run(&s_q, s_buf, BLOCK);
    (void)memset(s_buf, 0, sizeof(s_buf));
    keq_run(&s_q, s_buf, FRAMES);
    for ( size_t f = FRAMES - MEASURE; FRAMES > f; ++f )
    {
        TEST_ASSERT_EQUAL_INT16(0, s_buf[f]);
    }
}
