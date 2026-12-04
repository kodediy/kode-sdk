/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_num.h
 * @brief The stage's own float check, shared by its nodes and its compositor;
 *        private to the component.
 */
#ifndef KSTAGE_NUM_H_
#define KSTAGE_NUM_H_

#include <stdbool.h>

/**
 * @brief Whether a float is a number that is not infinite.
 * @param v The value.
 * @return true for a finite value; false for a NaN or an infinity.
 */
bool kstage_is_number(float v);

#endif /* KSTAGE_NUM_H_ */
