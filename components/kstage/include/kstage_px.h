/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_px.h
 * @brief The stage's pixel loops: an ellipse's and a rounded rectangle's
 *        coverage, a line marked in a mask, and a picture stretched and turned
 *        by any angle into a texture's block.
 *
 * Positions on a mask are 16.16 fixed point (KSTAGE_FX_ONE is one pixel).
 * A round shape's mask holds coverage: each pixel the part of it the shape
 * covers, 0 outside, KSTAGE_OPAQUE wholly inside, measured in whole numbers
 * on sixteen rows through the middles of the pixel's sixteenths, each row's
 * run exact across the pixel; the same arithmetic for every round edge, so
 * a mask is the same on every machine and a shape symmetric about the
 * mask's middle has a symmetric mask. A line's pixels are marked whole.
 * Scaling is nearest neighbour. Colours are 0xRRGGBB, as kode_color_t. A call whose
 * arguments cannot draw anything (a NULL pointer, a size of zero or less)
 * draws nothing and writes nowhere.
 */
#ifndef KSTAGE_PX_H_
#define KSTAGE_PX_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode_defs.h"
#include "kstage_tex.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_FX_ONE    ((int32_t)0x10000)      /**< One pixel in 16.16: 16 fraction bits. */
#define KSTAGE_OPAQUE    255U                   /**< Opacity, alpha or coverage of a whole pixel. */
#define KSTAGE_TURNS     4U                     /**< Quarter turns in a whole one: a turn of 0 to 3 is drawn. */
#define KSTAGE_TURN_0    0U                     /**< No turn. */
#define KSTAGE_TURN_90   1U                     /**< A quarter turn clockwise. */
#define KSTAGE_TURN_180  2U                     /**< A half turn. */
#define KSTAGE_TURN_270  3U                     /**< Three quarter turns clockwise. */

/** @brief A rectangle of whole pixels. */
typedef struct {
    int32_t x; /**< First column. */
    int32_t y; /**< First row. */
    int32_t w; /**< Columns; 0 or less is empty. */
    int32_t h; /**< Rows; 0 or less is empty. */
} kstage_px_rect_t;

/** @brief A picture read from: a texture's pixels. */
typedef struct {
    const void  *px;     /**< Its pixels, row after row, laid out as @c fmt. */
    uint32_t     w;      /**< Width in pixels. */
    uint32_t     h;      /**< Height in pixels. */
    uint32_t     stride; /**< Pixels from a row to the next, at least @c w. */
    kstage_fmt_t fmt;    /**< How a pixel is laid out. */
} kstage_px_src_t;

/** @brief A texture's block drawn into: a mask (KSTAGE_FMT_A8) or a picture (KSTAGE_FMT_BGRA8888). */
typedef struct {
    void        *px;  /**< Its pixels, row after row, no padding. */
    uint32_t     w;   /**< Width in pixels. */
    uint32_t     h;   /**< Height in pixels. */
    kstage_fmt_t fmt; /**< How a pixel is laid out. */
} kstage_px_pic_t;

/**
 * @brief A colour as an RGB565 pixel.
 * @param rgb 0xRRGGBB.
 * @return The pixel, each channel cut to its top bits.
 */
uint16_t kstage_px_rgb565(uint32_t rgb);

/**
 * @brief Lay an ellipse's coverage on a mask: each pixel takes the greater of
 *        what it holds and the part of it inside
 *        ((x - cx) / rx)^2 + ((y - cy) / ry)^2 <= 1, so ellipses laid one
 *        over another, or over a whole run, never darken or lighten a pixel
 *        both cover.
 *
 * On a measuring row dy from the centre the ellipse's run is the circle of
 * radius @p rx at |dy| * rx / ry from its centre, rounded down to a 16.16
 * step, its half width rounded to the nearest sixteenth of a pixel: equal radii
 * lay a circle.
 * @param mask A KSTAGE_FMT_A8 picture; any other marks nothing.
 * @param cx   Centre's column, 16.16.
 * @param cy   Centre's row, 16.16.
 * @param rx   Radius across, 16.16; 0 or less marks nothing.
 * @param ry   Radius down, 16.16; 0 or less marks nothing.
 */
void kstage_px_ellipse_mask(const kstage_px_pic_t *mask, int32_t cx, int32_t cy, int32_t rx, int32_t ry);

/**
 * @brief Mark a line one pixel wide in a mask: KSTAGE_OPAQUE in the pixels
 *        from the one that holds its first end to the one that holds its
 *        last, both marked, the rest left as they are; a line of no length
 *        marks nothing.
 * @param mask A KSTAGE_FMT_A8 picture; any other marks nothing.
 * @param x0   First end's column, 16.16.
 * @param y0   First end's row, 16.16.
 * @param x1   Last end's column, 16.16.
 * @param y1   Last end's row, 16.16.
 */
void kstage_px_line_mask(const kstage_px_pic_t *mask, int32_t x0, int32_t y0, int32_t x1, int32_t y1);

/**
 * @brief Write a rounded rectangle's coverage: each pixel the part of it the
 *        rectangle covers.
 *
 * Each corner is a quarter of the coverage kstage_px_ellipse_mask() lays for
 * the circle of the same radius about the point @p r in from both of the
 * corner's edges, so a pill's ends equal that circle's halves; the straight
 * runs between the corners are whole; a radius of 0 is a whole mask.
 *
 * @param a8 Out: @p h rows of @p w bytes, 0 outside, KSTAGE_OPAQUE wholly inside.
 * @param w  Width in pixels, 1 to KSTAGE_SIDE_MAX.
 * @param h  Height in pixels, 1 to KSTAGE_SIDE_MAX.
 * @param r  Radius in pixels, 0 to half the shorter side, rounded down.
 * @return KODE_OK; KODE_DENIED, with nothing written, for a NULL mask, a size
 *         out of range or a radius past half the shorter side.
 */
kode_status_t kstage_px_rrect_mask(uint8_t *a8, uint32_t w, uint32_t h, uint32_t r);

/**
 * @brief The size of a picture stretched in its own axes, then turned by any
 *        angle: the bounding box of a @p w * @p sx by @p h * @p sy picture
 *        turned, in whole pixels.
 * @param w   Width in pixels, at least 1.
 * @param h   Height in pixels, at least 1.
 * @param deg Degrees clockwise, finite.
 * @param sx  Scale across, above 0, finite.
 * @param sy  Scale down, above 0, finite.
 * @param bw  Receives the width, at least 1.
 * @param bh  Receives the height, at least 1.
 * @return false, with nothing written, for an argument out of range or a side
 *         past KSTAGE_TEX_SIDE_MAX.
 */
bool kstage_px_turned_size(uint32_t w, uint32_t h, float deg, float sx, float sy, uint32_t *bw,
                           uint32_t *bh);

/**
 * @brief Draw a source stretched by @p sx across and @p sy down and mirrored,
 *        then turned by any angle about its centre, and fitted so its turned
 *        bounding box fills a landing: the part of the landing a picture covers.
 *
 * The stretch is in the source's own axes, before the turn: scales that
 * differ turn a stretched picture, never a skewed one. Each destination
 * pixel's centre is turned back, then divided by each axis's own scale.
 * Every pixel of @p out is written: the source pixel under its centre,
 * nearest neighbour, or nothing (coverage or alpha 0) outside the source. An
 * A8 source draws into an A8 picture; an RGB565 source into BGRA8888 as
 * opaque, a BGRA8888 one as it is. Nothing is drawn into a picture of the
 * other format, for a NULL argument, a landing of no size, an angle that is
 * not finite or a scale that is not above 0 and finite.
 *
 * @param out    The picture.
 * @param land   The whole turned picture, in @p out's pixels: @c x and @c y
 *               below 0 when the picture starts inside it; {0, 0, w, h} for
 *               a picture that holds all of it.
 * @param src    The source; all of it is drawn.
 * @param across Mirror left for right.
 * @param down   Mirror top for bottom.
 * @param deg    Degrees clockwise.
 * @param sx     Scale across the source's own axes.
 * @param sy     Scale down them.
 */
void kstage_px_turn(const kstage_px_pic_t *out, const kstage_px_rect_t *land,
                    const kstage_px_src_t *src, bool across, bool down, float deg, float sx, float sy);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_PX_H_ */
