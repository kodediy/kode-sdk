/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_num.h
 * @brief The stage's own float check and its half, shared by every file of
 *        the component; private to it.
 */
#ifndef KSTAGE_NUM_H_
#define KSTAGE_NUM_H_

#include <stdbool.h>

#define KSTAGE_HALF 0.5f /**< Half a pixel: a pixel's centre, half a side, and what rounds to nearest. */
#define KSTAGE_CORNER_HALVES 2  /**< A rounded rectangle's radius reaches at most its shorter side over this. */

/**
 * @brief Whether a float is a number that is not infinite.
 * @param v The value.
 * @return true for a finite value; false for a NaN or an infinity.
 */
bool kstage_is_number(float v);

#endif /* KSTAGE_NUM_H_ */
