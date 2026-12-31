/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kcompass_iron.h
 * @brief The field the board's own magnets add to the compass, worked out of readings taken as the Dot is used.
 *
 * The speaker's magnet and the back connector's turn with the QMC5883P, and
 * each Dot has its own. Two things stay the same however it is held, once
 * their field is taken away: how strong the Earth's is, and how much of it is
 * along gravity. The second needs the accelerometer, and is what lets a Dot
 * held in the hand, never turned round, still give an answer.
 *
 * Only the readings of one place belong together: indoors the Earth's field
 * changes from one room to the next.
 */
#ifndef KCOMPASS_IRON_H_
#define KCOMPASS_IRON_H_

#include <stdbool.h>
#include <stdint.h>

#include "kdrv_qmc5883p.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The readings a set holds; past them the oldest gives its place. */
#define KCOMPASS_IRON_POSES     48U

/** @brief The fewest readings the magnets are worked out of. */
#define KCOMPASS_IRON_POSES_MIN 8U

/** @brief How far from every other in its set a reading is kept, mG: a Dot held still adds one. */
#define KCOMPASS_IRON_APART_MG  40

/** @brief One moment's two readings, each on its own part's axes. */
typedef struct {
    int16_t field_mg[KDRV_QMC5883P_AXES];  /**< The QMC5883P's, uncorrected, mG. */
    int16_t accel_mg[KDRV_QMC5883P_AXES];  /**< The QMI8658A's, mg.              */
} kcompass_pose_t;

/** @brief The readings of one place. All zeros is an empty set. */
typedef struct {
    kcompass_pose_t pose[KCOMPASS_IRON_POSES];  /**< The readings.                */
    uint8_t         n;                          /**< How many there are.          */
    uint8_t         next;                       /**< Where the next one goes.     */
} kcompass_poses_t;

/** @brief The board's own field, and how sure it is. */
typedef struct {
    float centre_mg[KDRV_QMC5883P_AXES];  /**< The board's own field, mG, on the QMC5883P's axes.      */
    float radius_mg;                      /**< The Earth's, mG, where the readings were taken.         */
    float off_mg;                         /**< The rms distance of the readings to that radius, mG.    */
    float doubt_mg;                       /**< The standard error of @c centre_mg, mG: great while the
                                           *   Dot has been held nearly one way.                       */
} kcompass_iron_t;

/**
 * @brief Add a reading to a set, when the Dot has moved enough since the others.
 * @param set      The set.
 * @param field_mg The QMC5883P's reading, uncorrected, mG.
 * @param accel_mg The QMI8658A's of the same moment, mg.
 * @return true when it was kept; false for a NULL, a reading past 16 bits or
 *         one within KCOMPASS_IRON_APART_MG of another.
 */
bool kcompass_poses_add(kcompass_poses_t *set, const int32_t field_mg[KDRV_QMC5883P_AXES],
                        const int32_t accel_mg[KDRV_QMC5883P_AXES]);

/**
 * @brief Work the board's own field out of a set.
 *
 * Readings far from what the others say are left out. The caller judges the
 * answer by its radius, @c off_mg and @c doubt_mg.
 *
 * @param set The readings.
 * @param[out] iron Written on true only.
 * @return false for a NULL, too few readings, or readings that give no answer.
 */
bool kcompass_iron_fit(const kcompass_poses_t *set, kcompass_iron_t *iron);

#ifdef __cplusplus
}
#endif

#endif /* KCOMPASS_IRON_H_ */
