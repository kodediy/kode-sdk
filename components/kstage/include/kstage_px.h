/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_px.h
 * @brief The stage's pixel loops: fill, blit, circle and line into an RGB565
 *        picture, every write clipped to it.
 *
 * Positions and sizes on the destination are 16.16 fixed point
 * (KSTAGE_FX_ONE is one pixel). A destination pixel is drawn when its centre
 * lies inside the shape: a box covers the pixels whose centres are in
 * [x, x + w) and [y, y + h). Scaling is nearest neighbour. Colours are
 * 0xRRGGBB, as kode_color_t; opacity is 0 (nothing drawn) to
 * KSTAGE_OPAQUE. A call whose arguments cannot draw anything (a NULL
 * pointer, a size of zero or less, opacity 0) draws nothing and writes
 * nowhere.
 */
#ifndef KSTAGE_PX_H_
#define KSTAGE_PX_H_

#include <stdbool.h>
#include <stdint.h>

#include "kstage_tex.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_FX_SHIFT  16U                    /**< Fraction bits of a 16.16 position. */
#define KSTAGE_FX_ONE    ((int32_t)0x10000)      /**< One pixel in 16.16: 1 << KSTAGE_FX_SHIFT. */
#define KSTAGE_OPAQUE    255U                   /**< Opacity, alpha or coverage of a whole pixel. */
#define KSTAGE_TURNS     4U                     /**< Quarter turns in a whole one: a blit turns 0 to 3. */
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

/** @brief A box on the destination in 16.16 fixed point. */
typedef struct {
    int32_t x; /**< Left edge. */
    int32_t y; /**< Top edge. */
    int32_t w; /**< Width; 0 or less draws nothing. */
    int32_t h; /**< Height; 0 or less draws nothing. */
} kstage_px_box_t;

/** @brief The RGB565 picture drawn into. */
typedef struct {
    uint16_t        *px;     /**< Its pixels, row after row. */
    uint32_t         w;      /**< Width in pixels. */
    uint32_t         h;      /**< Height in pixels. */
    uint32_t         stride; /**< Pixels from a row to the next, at least @c w. */
    kstage_px_rect_t clip;   /**< The only pixels written; cut to the picture. */
} kstage_px_dst_t;

/** @brief A picture read from: a texture's pixels. */
typedef struct {
    const void  *px;     /**< Its pixels, row after row, laid out as @c fmt. */
    uint32_t     w;      /**< Width in pixels. */
    uint32_t     h;      /**< Height in pixels. */
    uint32_t     stride; /**< Pixels from a row to the next, at least @c w. */
    kstage_fmt_t fmt;    /**< How a pixel is laid out. */
} kstage_px_src_t;

/**
 * @brief Where and how a blit puts a source rectangle.
 *
 * The rectangle is mirrored first, then turned clockwise by quarter turns,
 * then scaled to fill the box: a box for a turn of 1 or 3 is as wide as the
 * rectangle is tall.
 */
typedef struct {
    kstage_px_rect_t from;    /**< The source pixels drawn; wholly inside the source. */
    kstage_px_box_t  to;      /**< The box they fill on the destination. */
    bool             across;  /**< Mirror left for right. */
    bool             down;    /**< Mirror top for bottom. */
    uint8_t          turns;   /**< Clockwise quarter turns, KSTAGE_TURN_0 to KSTAGE_TURN_270. */
    uint8_t          opacity; /**< 0 to KSTAGE_OPAQUE, times each pixel's own alpha. */
    uint32_t         rgb;     /**< The colour an A8 source is drawn in, 0xRRGGBB. */
} kstage_px_xform_t;

/**
 * @brief A colour as an RGB565 pixel.
 * @param rgb 0xRRGGBB.
 * @return The pixel, each channel cut to its top bits.
 */
uint16_t kstage_px_rgb565(uint32_t rgb);

/**
 * @brief Fill a box with one colour.
 * @param dst     The destination.
 * @param box     The box, 16.16.
 * @param rgb     0xRRGGBB.
 * @param opacity 0 to KSTAGE_OPAQUE.
 */
void kstage_px_fill(const kstage_px_dst_t *dst, const kstage_px_box_t *box, uint32_t rgb,
                    uint8_t opacity);

/**
 * @brief Draw a source rectangle into a box: copied for an opaque RGB565
 *        source, blended for BGRA8888 by its alpha, and for A8 by its
 *        coverage in @c xf->rgb, every one times @c xf->opacity.
 *
 * Nothing is drawn for a rectangle that leaves the source, a turn past
 * KSTAGE_TURNS - 1 or an unknown format.
 *
 * @param dst The destination.
 * @param src The source.
 * @param xf  The rectangle, the box and the transform.
 */
void kstage_px_blit(const kstage_px_dst_t *dst, const kstage_px_src_t *src,
                    const kstage_px_xform_t *xf);

/**
 * @brief Fill a circle with one colour: the pixels whose centres lie within
 *        @p r of the centre.
 * @param dst     The destination.
 * @param cx      Centre's column, 16.16.
 * @param cy      Centre's row, 16.16.
 * @param r       Radius, 16.16; 0 or less draws nothing.
 * @param rgb     0xRRGGBB.
 * @param opacity 0 to KSTAGE_OPAQUE.
 */
void kstage_px_circle(const kstage_px_dst_t *dst, int32_t cx, int32_t cy, int32_t r,
                      uint32_t rgb, uint8_t opacity);

/**
 * @brief Draw a line one pixel wide through the pixels that hold its two
 *        ends, both drawn; a line of no length draws nothing.
 * @param dst     The destination.
 * @param x0      First end's column, 16.16.
 * @param y0      First end's row, 16.16.
 * @param x1      Last end's column, 16.16.
 * @param y1      Last end's row, 16.16.
 * @param rgb     0xRRGGBB.
 * @param opacity 0 to KSTAGE_OPAQUE.
 */
void kstage_px_line(const kstage_px_dst_t *dst, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                    uint32_t rgb, uint8_t opacity);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_PX_H_ */
