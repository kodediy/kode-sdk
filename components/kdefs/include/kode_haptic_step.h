/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_haptic_step.h
 * @brief kode_haptic_step_t, declared once for every layer a vibration goes through.
 */
#ifndef KODE_HAPTIC_STEP_H_
#define KODE_HAPTIC_STEP_H_

#include <stdint.h>

/**
 * @brief One step of a vibration.
 *
 * Steps of different strengths one after another, with no silence between them,
 * are one push that grows or fades. The brake pushes the motor back to a stop
 * at the end of the step, for a sharp end; without it the motor dies away.
 */
typedef struct {
    uint16_t ms;        /**< How long it lasts, above 0.                             */
    uint8_t  strength;  /**< 0, a silence, to 100, the motor's rating.               */
    uint8_t  brake;     /**< 0, dies away by itself, to 100, ends as sharp as it can. */
} kode_haptic_step_t;

#endif /* KODE_HAPTIC_STEP_H_ */
