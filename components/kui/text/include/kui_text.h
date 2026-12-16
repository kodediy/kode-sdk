/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_text.h
 * @brief A text written into one or two A8 masks in any of the kit's faces,
 *        each face's fallback followed for a character it lacks. The lines
 *        are kui_text_lay()'s; the glyphs are the faces' own plain bitmaps,
 *        unpacked with no LVGL object, draw buffer or state. One thread
 *        writes at a time.
 */
#ifndef KUI_TEXT_H
#define KUI_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kode_defs.h"
#include "kui_text_lay.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief How a text is written. */
typedef struct {
    kui_text_face_t  face;     /**< The face; its fallback is followed for a missing glyph. */
    int32_t          width;    /**< Wrap at whole words to this width, px; 0 for one line between new-lines. */
    uint32_t         lines;    /**< Cut after this many lines with dots; 0 for KUI_TEXT_LINES_MAX. */
    kui_text_align_t align;    /**< Where each line sits across the box's width. */
    size_t           mark_at;  /**< First byte written in the second colour. */
    size_t           mark_len; /**< Its bytes; 0 for one colour. */
} kui_text_style_t;

/**
 * @brief The box a text needs, and the box its ink covers.
 *
 * The text's box is the lines' advances: w is the widest line, h the lines'
 * heights. A glyph's ink may reach past it, left of a line or above the
 * first; the ink box takes both, and its corner is given from the text's
 * top-left corner.
 */
typedef struct {
    int32_t w;        /**< Width, px: the widest line's advances. */
    int32_t h;        /**< Height, px: the face's line height times the lines. */
    int32_t baseline; /**< The first line's baseline from the top, px. */
    int32_t ink_x;    /**< The ink box's left edge from the text's left, px; 0 or less from kui_text_measure(). */
    int32_t ink_y;    /**< Its top edge from the text's top, px; 0 or less from kui_text_measure(). */
    int32_t ink_w;    /**< Its width, px. */
    int32_t ink_h;    /**< Its height, px. */
} kui_text_box_t;

/**
 * @brief Checks once that every face and every fallback it follows keeps
 *        plain bitmaps this unit unpacks; called at the screen's start.
 *
 * A face that fails, or whose fallback face fails, is said in the log once
 * and writes nothing. Later calls give the first call's answer. One caller
 * at a time: the first call fills a table with no lock, which the screen's
 * start, one thread, does before any text is written.
 *
 * @return true when every face passes.
 */
bool kui_text_prepare(void);

/**
 * @brief Measures a text: the box it needs and the box its ink covers.
 *
 * Laid as kui_text_lay() lays it with style's width and lines, each line
 * placed across w by style's align. An empty text is 0 x 0 with an ink box
 * of 0 x 0 at 0, 0. A face that failed kui_text_prepare() is measured.
 *
 * @param text  The text, UTF-8; NULL only with len 0.
 * @param len   Its bytes.
 * @param style How it is written; mark_at and mark_len are not read.
 * @param out   The boxes.
 * @return KODE_OK; KODE_DENIED with style or out NULL, a face that is none
 *         of the kit's, a width under 0, or text NULL and len over 0, and
 *         out is not written.
 */
kode_status_t kui_text_measure(const char *text, size_t len, const kui_text_style_t *style, kui_text_box_t *out);

/**
 * @brief Writes a text's coverage into one mask, or two.
 *
 * The masks are box's ink_w by ink_h bytes, rows stride bytes apart, and
 * the text's top-left corner sits at (-ink_x, -ink_y) in them, so a box
 * from kui_text_measure() holds all of the ink and a caller may move or
 * shrink the ink box to write a part. Lines sit across box's w by style's
 * align. Where glyphs meet, the higher coverage stays; what falls outside
 * the masks is cut. The mark's bytes go to mark and the rest, the dots of
 * a cut line included, to ink; with mark NULL everything goes to ink. The
 * masks are not cleared first.
 *
 * @param text   The text, UTF-8; NULL only with len 0.
 * @param len    Its bytes.
 * @param style  How it is written.
 * @param box    Where: kui_text_measure()'s, or one the caller moved.
 * @param ink    The mask of everything the mark does not cover.
 * @param mark   The mask of the mark's bytes; NULL for one colour.
 * @param stride Bytes from a row of either mask to the next.
 * @return KODE_OK; KODE_DENIED with style, box or ink NULL, a face that is
 *         none of the kit's, a width under 0, text NULL and len over 0, an
 *         ink box under 0 wide or tall, or a stride under its width;
 *         KODE_ERROR for a face that did not pass kui_text_prepare(), or
 *         before it ran. Nothing is written but on KODE_OK.
 */
kode_status_t kui_text_write(const char *text, size_t len, const kui_text_style_t *style,
                             const kui_text_box_t *box, uint8_t *ink, uint8_t *mark, uint32_t stride);

/**
 * @brief A face's line height.
 *
 * @param face The face.
 * @return Its line height, px; 0 for a face that is none of the kit's.
 */
int32_t kui_text_line_h(kui_text_face_t face);

/**
 * @brief A kit glyph image's pixels, for a caller that copies them.
 *
 * @param image  The image: a kit glyph, an lv_image_dsc_t.
 * @param a8     Out: its coverage, one byte a pixel.
 * @param w      Out: its width, px.
 * @param h      Out: its height, px.
 * @param stride Out: bytes from a row to the next.
 * @return KODE_OK; KODE_DENIED with a pointer NULL, an image that is not A8
 *         or has no pixels, and nothing is written.
 */
kode_status_t kui_text_glyph(const void *image, const uint8_t **a8, uint32_t *w, uint32_t *h, uint32_t *stride);

#ifdef __cplusplus
}
#endif

#endif /* KUI_TEXT_H */
