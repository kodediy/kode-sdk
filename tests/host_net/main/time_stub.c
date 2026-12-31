/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file time_stub.c
 * @brief khal_time for a binary that tests budgets, not time, and the wall
 *        clock kdrv_net names when a certificate's dates are refused.
 */
#include <stdio.h>
#include <string.h>

#include "khal_time.h"
#include "kdrv_clocks.h"
#include "time_stub.h"

/** @brief What khal_time_ms() reports. */
static uint32_t s_now_ms;

/** @brief What kdrv_clocks_wall_iso() writes; NULL while the clock is not set. */
static const char *s_wall_iso;

/** @brief What kdrv_clocks_wall_approx() reports. */
static bool s_wall_approx;

void time_stub_set_ms(uint32_t ms)
{
    s_now_ms = ms;
}

void time_stub_advance_ms(uint32_t ms)
{
    s_now_ms += ms;
}

uint32_t khal_time_ms(void)
{
    return s_now_ms;
}

void time_stub_set_wall(const char *iso, bool approx)
{
    s_wall_iso    = iso;
    s_wall_approx = approx;
}

kode_status_t kdrv_clocks_wall_iso(char *out, size_t n)
{
    kode_status_t rc = KODE_DENIED;

    if ( (NULL != s_wall_iso) && (NULL != out) && (0U != n) )
    {
        (void)snprintf(out, n, "%s", s_wall_iso);
        rc = KODE_OK;
    }
    return rc;
}

bool kdrv_clocks_wall_approx(void)
{
    return s_wall_approx;
}

/* ---- What the network's time stands on ------------------------------------
 * kdrv_clocks_net.c is compiled for real here; these are the clocks under it.
 */

#define STUB_US_PER_MS  1000ULL     /**< Microseconds in a millisecond. */
#define STUB_US_PER_S   1000000ULL  /**< Microseconds in a second. */

static uint64_t s_wall_us;                 /**< The wall clock; 0 while it is not set. */
static bool     s_wall_auto;               /**< What kdrv_clocks_wall_auto() reports. */
static uint32_t s_hook_ms;                 /**< When the hook runs, by khal_time_ms(). */
static void   (*s_hook)(void);             /**< Run once by the first delay that reaches it. */

void time_stub_wall(uint64_t unix_s, bool set_by_network)
{
    s_wall_us   = unix_s * STUB_US_PER_S;
    s_wall_auto = set_by_network;
}

uint64_t time_stub_wall_s(void)
{
    return s_wall_us / STUB_US_PER_S;
}

void time_stub_at(uint32_t ms, void (*hook)(void))
{
    s_hook_ms = ms;
    s_hook    = hook;
}

void khal_delay_ms(uint32_t ms)
{
    s_now_ms += ms;
    if ( (NULL != s_hook) && (s_hook_ms <= s_now_ms) )
    {
        void (*const hook)(void) = s_hook;

        s_hook = NULL;
        hook();
    }
}

uint64_t khal_time_us(void)
{
    return (uint64_t)s_now_ms * STUB_US_PER_MS;
}

uint64_t khal_time_wall_us(void)
{
    return s_wall_us;
}

void khal_time_wall_set(uint64_t unix_us)
{
    s_wall_us = unix_us;
}

bool kdrv_clocks_wall_auto(void)
{
    return s_wall_auto;
}

kode_status_t kdrv_clocks_iso(uint64_t unix_s, char *out, size_t n)
{
    (void)snprintf(out, n, "unix %llu", (unsigned long long)unix_s);
    return KODE_OK;
}

/* The reading of a Date is the main suite's (test_net_time.c). */
kode_status_t kdrv_clocks_http_date(const char *text, uint64_t *unix_s)
{
    kode_status_t rc = KODE_DENIED;

    if ( strcmp(text, TIME_STUB_DATE) == 0 )
    {
        *unix_s = TIME_STUB_DATE_S;
        rc = KODE_OK;
    }
    return rc;
}
