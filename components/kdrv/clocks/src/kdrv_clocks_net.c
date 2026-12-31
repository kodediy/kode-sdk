/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_clocks_net.c
 * @brief kdrv_clocks: the network's time, kept apart from the wall clock.
 */
#include "kdrv_clocks.h"

#include <stdatomic.h>

#include "khal_time.h"
#include "kode_log.h"   /* KODE_CLOCK_KNOWN_AFTER_S */

#define NET_US_PER_S  1000000ULL   /**< Microseconds in a second. */

/* Two words of 32 bits, each written and read whole: lwIP's thread writes them
 * and every thread that opens a TLS connection reads them. A second is as fine
 * as a certificate's dates are. */

/** @brief The second the board started, by the server that answered. */
static atomic_uint_least32_t s_net_start_s;

/** @brief Who answered, a kdrv_clocks_net_src_t; written after the second. */
static atomic_uint_least32_t s_net_src;

/**
 * @brief How long the board has run, its light sleeps included.
 * @return Whole seconds.
 */
static uint32_t net_up_s(void)
{
    return (uint32_t)(khal_time_us() / NET_US_PER_S);
}

kdrv_clocks_net_src_t kdrv_clocks_net_source(void)
{
    return (kdrv_clocks_net_src_t)atomic_load(&s_net_src);
}

bool kdrv_clocks_net_note(kdrv_clocks_net_src_t src, uint64_t unix_s)
{
    bool kept = false;

    if ( KDRV_CLOCKS_NET_NONE == src )
    {
        atomic_store(&s_net_src, (uint32_t)KDRV_CLOCKS_NET_NONE);
    }
    else if ( ((uint64_t)KODE_CLOCK_KNOWN_AFTER_S < unix_s) && ((uint64_t)UINT32_MAX >= unix_s)
             && (kdrv_clocks_net_source() <= src) )
    {
        atomic_store(&s_net_start_s, (uint32_t)unix_s - net_up_s());
        atomic_store(&s_net_src, (uint32_t)src);
        kept = true;
    }
    else
    {
        /* Not a time to trust, or a better one is kept. */
    }
    return kept;
}

time_t kdrv_clocks_tls_time(time_t *out)
{
    time_t now = 0;

    if ( KDRV_CLOCKS_NET_NONE != kdrv_clocks_net_source() )
    {
        now = (time_t)(uint32_t)(atomic_load(&s_net_start_s) + net_up_s());
    }
    else
    {
        now = (time_t)(khal_time_wall_us() / NET_US_PER_S);
    }
    if ( NULL != out )
    {
        *out = now;
    }
    return now;
}
