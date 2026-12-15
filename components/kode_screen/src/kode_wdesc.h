/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_wdesc.h
 * @brief What a kept screen holds: its widgets as the requests described them. Private; never installed.
 *
 * kode_screen.c keeps it from the requests; the widget stage and the press
 * read it, and neither owns a copy of it.
 */
#ifndef KODE_WDESC_H_
#define KODE_WDESC_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode.h"
#include "kode_look.h"
#include "kode_screen_priv.h"

/** @brief What a widget is. */
#define KODE_WIDGET_KIND_TEXT     0U  /**< A line of text. */
#define KODE_WIDGET_KIND_VALUE    1U  /**< A value.        */
#define KODE_WIDGET_KIND_BUTTON   2U  /**< A button.       */
#define KODE_WIDGET_KIND_CANVAS   3U  /**< A canvas.       */
#define KODE_WIDGET_KIND_IMAGE    4U  /**< An image.       */
#define KODE_WIDGET_KIND_SWITCH   5U  /**< A switch.       */
#define KODE_WIDGET_KIND_SLIDER   6U  /**< A slider.       */
#define KODE_WIDGET_KIND_PROGRESS 7U  /**< A progress bar. */
#define KODE_WIDGET_KIND_LIST     8U  /**< A list.         */
#define KODE_WIDGET_KIND_ICON     9U  /**< An icon.        */

#define KODE_WIDGET_SWITCH_OFF 0 /**< A switch's value while off. */
#define KODE_WIDGET_SWITCH_ON  1 /**< A switch's value while on.  */

/** @brief A widget's colour while it keeps the kit's: no 0xRRGGBB reaches it. */
#define KODE_WIDGET_COLOR_KIT UINT32_MAX

/** @brief A list's rows, as the requests gave them; from khal_alloc_psram() when the list is kept. */
typedef struct {
    uint32_t count;                                          /**< Rows kept.                  */
    char     text[KODE_LIST_ROWS_MAX][KODE_SCREEN_TEXT_MAX]; /**< Each row's text.          */
} kode_wrows_t;

/** @brief The widgets of one kept screen, as the requests describe them. */
typedef struct {
    char      title[KODE_SCREEN_TEXT_MAX];                   /**< "" for no header.            */
    uint32_t  count;                                         /**< Widgets on the screen.          */
    uint8_t   kind[KODE_WIDGETS_MAX];                         /**< KODE_WIDGET_KIND_* of each.   */
    char      text[KODE_WIDGETS_MAX][KODE_SCREEN_TEXT_MAX];   /**< Each widget's text: a line, a number or a label. */
    char      unit[KODE_WIDGETS_MAX][KODE_VALUE_UNIT_MAX];    /**< A value's unit.              */
    uint32_t  color[KODE_WIDGETS_MAX];                        /**< Each widget's colour, 0xRRGGBB, or
                                                               *   KODE_WIDGET_COLOR_KIT. */
    uint8_t   flag[KODE_WIDGETS_MAX];                         /**< KODE_LOOK_WIDGET_* of each: hidden, removed,
                                                               *   pixels. */
    int32_t   layer[KODE_WIDGETS_MAX];                        /**< Each widget's layer; higher is in front. */
    int32_t   place_x[KODE_WIDGETS_MAX];                      /**< A placed widget's left edge, glass pixels. */
    int32_t   place_y[KODE_WIDGETS_MAX];                      /**< A placed widget's top edge, glass pixels.  */
    int32_t   size_w[KODE_WIDGETS_MAX];                       /**< A placed widget's width; 0 for the room its
                                                               *   content needs. */
    int32_t   size_h[KODE_WIDGETS_MAX];                       /**< A placed widget's height; 0 likewise.      */
    int32_t   value[KODE_WIDGETS_MAX];                        /**< A switch's 0 or 1, a slider's number, a list's
                                                               *   chosen row or -1; 0 for a widget with no value. */
    int32_t   lo[KODE_WIDGETS_MAX];                           /**< A slider's or a progress bar's lowest value.  */
    int32_t   hi[KODE_WIDGETS_MAX];                           /**< A slider's or a progress bar's highest value. */
    kode_wrows_t *rows[KODE_WIDGETS_MAX];                     /**< A list's rows; NULL for any other widget. */
    const void *icon[KODE_WIDGETS_MAX];                       /**< An icon's glyph as kui_glyph_row() hands it: one
                                                               *   image per kui_glyph_sizes, the kit's rodata; NULL
                                                               *   for any other widget. */
    kode_canvasbuf_t *buf[KODE_WIDGETS_MAX];                  /**< A canvas's or an image's pixels, from its request
                                                               *   until its screen is left. */
    kode_look_mode_t  mode;                                  /**< How big the widgets on the glass are drawn. */
} kode_wdesc_t;

#endif /* KODE_WDESC_H_ */
