/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kcompass.h
 * @brief A tilt-compensated heading from the field and gravity, on the board's axes,
 *        and the sphere a turned Dot's raw readings lie on.
 */
#ifndef KCOMPASS_H_
#define KCOMPASS_H_

#include <stdbool.h>
#include <stdint.h>

#include "kdrv_qmc5883p.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Why a heading could not be worked out. */
typedef enum {
    KCOMPASS_OK = 0,    /**< There is one.                                     */
    KCOMPASS_MOVING,    /**< The Dot is accelerating: gravity is not up.       */
    KCOMPASS_WEAK       /**< The field has no horizontal part worth following. */
} kcompass_rc_t;

/**
 * @brief The direction the Dot's top points, tilt-compensated.
 *
 * Both vectors are on the chips' own axes; the axis map puts them on the
 * board's (x right, y top, z out of the glass). Gravity gives up, the field's
 * part across it gives north.
 *
 * @param field_mg The calibrated field, mG.
 * @param accel_g  The acceleration, g.
 * @param[out] deg Degrees clockwise from north, 0 up to 360; written on KCOMPASS_OK.
 * @return KCOMPASS_OK, or why not.
 */
kcompass_rc_t kcompass_heading(const float field_mg[KDRV_QMC5883P_AXES],
                               const float accel_g[KDRV_QMC5883P_AXES], float *deg);

/** @brief The fewest readings kcompass_sphere_fit() works a sphere out of. */
#define KCOMPASS_SPHERE_READS_MIN 8U

/** @brief The sphere a turned Dot's raw readings lie on, and how well they do. */
typedef struct {
    float centre_mg[KDRV_QMC5883P_AXES];  /**< Its centre, mG: the board's own field (hard iron).       */
    float radius_mg;                      /**< Its radius, mG: the field the Dot was turned in.         */
    float off_pct;                        /**< The standard deviation of the readings' distances to the
                                           *   centre, per cent of their mean: 0 on a perfect sphere.   */
    float spread_pct;                     /**< The standard deviation of the readings along the
                                           *   direction they cover least, per cent of the radius:
                                           *   0 when they all lie in one plane.                        */
} kcompass_sphere_t;

/**
 * @brief Fit a sphere of free centre to raw readings by least squares.
 *
 * The centre does not need the readings to reach each axis's extremes, nor
 * to cover the whole sphere: a part of it that opens the three directions is
 * enough. A reading more than three deviations off the sphere of a first
 * pass is a stray one and is left out of the answer. @p spread_pct tells how
 * far the rest open the three directions, and @p off_pct how far they are
 * from one sphere; the caller judges both.
 *
 * @param mg  The readings, KDRV_QMC5883P_AXES values each, mG.
 * @param n   How many readings: KCOMPASS_SPHERE_READS_MIN at least.
 * @param[out] sphere Written on true only.
 * @return true when there is a sphere; false for a NULL, too few readings,
 *         or readings that give no sphere (all at one point, on one line).
 */
bool kcompass_sphere_fit(const int16_t *mg, uint32_t n, kcompass_sphere_t *sphere);

#ifdef __cplusplus
}
#endif

#endif /* KCOMPASS_H_ */
