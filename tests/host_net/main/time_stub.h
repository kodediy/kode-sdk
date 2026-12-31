/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file time_stub.h
 * @brief The clock kdrv_net reads in this binary, and the hand that moves it.
 */
#ifndef TIME_STUB_H_
#define TIME_STUB_H_

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Set the clock.
 * @param ms Milliseconds since boot, as khal_time_ms() will report.
 */
void time_stub_set_ms(uint32_t ms);

/**
 * @brief Move the clock on.
 * @param ms Milliseconds to add.
 */
void time_stub_advance_ms(uint32_t ms);

/**
 * @brief Set the wall clock as kdrv_clocks reports it.
 * @param iso    What kdrv_clocks_wall_iso() writes; NULL for a clock not set.
 * @param approx What kdrv_clocks_wall_approx() reports.
 */
void time_stub_set_wall(const char *iso, bool approx);

/** @brief The one Date header kdrv_clocks_http_date() reads here, and its second. */
#define TIME_STUB_DATE    "Mon, 14 Dec 2026 16:34:00 GMT"
#define TIME_STUB_DATE_S  1797266040ULL

/**
 * @brief Set the wall clock as khal_time holds it, and whose it is.
 * @param unix_s         Seconds since the epoch; 0 for a clock not set.
 * @param set_by_network What kdrv_clocks_wall_auto() reports.
 */
void time_stub_wall(uint64_t unix_s, bool set_by_network);

/**
 * @brief The wall clock as khal_time holds it.
 * @return Seconds since the epoch.
 */
uint64_t time_stub_wall_s(void);

/**
 * @brief Have something happen while kdrv_net waits.
 * @param ms   When, by khal_time_ms().
 * @param hook Run once, by the first khal_delay_ms() that reaches it.
 */
void time_stub_at(uint32_t ms, void (*hook)(void));

#endif /* TIME_STUB_H_ */
