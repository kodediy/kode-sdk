/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_fit.h
 * @brief Where a stage's picture sits on the glass, and the stage point under
 *        a glass pixel.
 */
#ifndef KSTAGE_FIT_H_
#define KSTAGE_FIT_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_FIT_ONE    16U     /**< The present's scale in sixteenths: one glass pixel per stage pixel. */

/** @brief Where a stage's picture sits on the glass. */
typedef struct {
    uint32_t scale; /**< Sixteenths of a glass pixel per stage pixel, at least 1. */
    int32_t  x;     /**< The picture's first column on the glass. */
    int32_t  y;     /**< The picture's first row on the glass. */
    uint32_t w;     /**< The picture's width on the glass. */
    uint32_t h;     /**< The picture's height on the glass. */
} kstage_fit_t;

/**
 * @brief The largest scale in sixteenths at which a stage fits the glass, and
 *        where its picture sits, centred.
 * @param stage_w The stage's width, 1 to KSTAGE_SIDE_MAX.
 * @param stage_h The stage's height, 1 to KSTAGE_SIDE_MAX.
 * @param glass_w The glass's width, 1 to KSTAGE_SIDE_MAX.
 * @param glass_h The glass's height, 1 to KSTAGE_SIDE_MAX.
 * @param fit     Receives the fit.
 * @return KODE_OK; KODE_DENIED for a NULL @p fit, a side out of range, or a
 *         stage the glass cannot show at one sixteenth.
 */
kode_status_t kstage_fit(uint32_t stage_w, uint32_t stage_h, uint32_t glass_w, uint32_t glass_h,
                         kstage_fit_t *fit);

/**
 * @brief The stage point under a glass pixel: the stage point under the
 *        pixel's centre.
 * @param fit     The fit, from kstage_fit().
 * @param glass_x The pixel's column on the glass.
 * @param glass_y The pixel's row on the glass.
 * @param x       Receives the stage column.
 * @param y       Receives the stage row.
 * @return true when the pixel lies on the picture; false, with nothing
 *         written, for a pixel outside it or a NULL argument.
 */
bool kstage_to_stage(const kstage_fit_t *fit, int32_t glass_x, int32_t glass_y, float *x, float *y);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_FIT_H_ */
