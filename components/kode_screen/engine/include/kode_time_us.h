/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_time_us.h
 * @brief The screen's clock: khal_time_us() cut to 32 bits, and which of two
 *        such times comes first across its wrap.
 */
#ifndef KODE_TIME_US_H_
#define KODE_TIME_US_H_

#include <stdbool.h>
#include <stdint.h>

/** @brief Half the 32-bit clock: a time this far past another is before it. */
#define KODE_TIME_HALF 0x80000000U

/**
 * @brief Whether @p a comes before @p b on the 32-bit clock.
 * @param a A time, us.
 * @param b Another.
 * @return true when @p a is before @p b by less than KODE_TIME_HALF.
 */
static inline bool kode_time_before(uint32_t a, uint32_t b)
{
    const uint32_t ahead = b - a;

    return (0U != ahead) && (KODE_TIME_HALF > ahead);
}

#endif /* KODE_TIME_US_H_ */
