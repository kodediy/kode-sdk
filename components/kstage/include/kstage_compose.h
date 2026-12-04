/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_compose.h
 * @brief The compositor: a stage drawn back to front into an RGB565 picture,
 *        and the fit of that picture on the glass.
 *
 * A compose paints the background's colour, then its texture at the top-left
 * corner, then every shown node in draw order with the pixel loops of
 * kstage_px.h, every write clipped to the picture.
 *
 * A node is drawn only inside a window of KSTAGE_DRAW_LIMIT pixels around
 * the stage's corner, which keeps every 16.16 coordinate and every line's
 * walk bounded: a rectangle is cut to the window; a sprite, label, canvas,
 * circle or line that reaches past it is not drawn.
 */
#ifndef KSTAGE_COMPOSE_H_
#define KSTAGE_COMPOSE_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode_defs.h"
#include "kstage_node.h"
#include "kstage_px.h"
#include "kstage_tex.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_DRAW_LIMIT 8192.0f /**< Pixels from the stage's corner, either way on either axis, a drawn node stays within. */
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
 * @brief Draw a stage into a picture of its size and lower its changed flag.
 *
 * A canvas node's pixels are read between its lock's hold and its let go;
 * the lock is not called for a canvas that is not drawn.
 *
 * @param s   The stage.
 * @param tex The table its textures belong to.
 * @param dst The picture: its pixels, of the stage's width and height, with a
 *            stride of at least the width; its clip is not read.
 * @return KODE_OK; KODE_DENIED for a NULL argument or a picture that is not
 *         the stage's size, with nothing drawn and the flag left as it was.
 */
kode_status_t kstage_compose(kstage_t *s, const kstage_tex_table_t *tex, const kstage_px_dst_t *dst);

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

#endif /* KSTAGE_COMPOSE_H_ */
