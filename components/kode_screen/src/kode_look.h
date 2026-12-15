/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_look.h
 * @brief How a screen is drawn from what it holds: the decisions. Private; never installed.
 *
 * The less a screen holds, the bigger it is drawn. kode_screen.c asks here
 * what a screen and a text are, and draws the answer.
 */
#ifndef KODE_LOOK_H_
#define KODE_LOOK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kode.h"

/** @brief The most widgets a screen holds and still draws each as a big line. */
#define KODE_LOOK_FEW_MAX 3U

/** @brief The longest number of a `name: number` text, characters. */
#define KODE_LOOK_NUMBER_MAX 9U

/** @brief The longest unit of a `name: number unit` text, bytes. */
#define KODE_LOOK_UNIT_MAX 15U

/** @brief What marking one number adds to a text: '#', six hex digits, a space, and the '#' that closes it. */
#define KODE_LOOK_MARK_BYTES 9U

/** @brief Bytes of a text with its numbers marked: every other character a number of its own. */
#define KODE_LOOK_MARKED_MAX (KODE_SCREEN_TEXT_MAX + ((KODE_SCREEN_TEXT_MAX / 2U) * KODE_LOOK_MARK_BYTES))

/** @brief How big a screen's widgets are drawn. */
typedef enum {
    KODE_LOOK_PLAIN = 0,  /**< It holds a canvas or an image: each widget in the room kode.h counts for it. */
    KODE_LOOK_ONE,        /**< One widget: as big as the glass allows. */
    KODE_LOOK_FEW,        /**< Two or three: big lines. */
    KODE_LOOK_MANY        /**< Four or more: rows. */
} kode_look_mode_t;

/** @brief What a text alone on its screen is. */
typedef enum {
    KODE_LOOK_SENTENCE = 0,  /**< Words. */
    KODE_LOOK_NAMED,         /**< `name: number` or `name: number unit`. */
    KODE_LOOK_NUMBER         /**< Only what the number faces draw, a digit among it. */
} kode_look_shape_t;

/** @brief A text read: what it is, and where its parts stand in it. */
typedef struct {
    kode_look_shape_t shape;       /**< What the text is.                                    */
    size_t            name_len;    /**< NAMED: the name's bytes, from the text's start.      */
    size_t            number_at;   /**< NAMED: where the number starts. NUMBER: 0.           */
    size_t            number_len;  /**< NAMED and NUMBER: the number's bytes.                */
    size_t            unit_at;     /**< NAMED: where the unit starts.                        */
    size_t            unit_len;    /**< NAMED: the unit's bytes; 0 for none.                 */
} kode_look_text_t;

/** @brief The faces a number is drawn in, biggest first. */
typedef enum {
    KODE_LOOK_FACE_160 = 0,  /**< Digits, a space and `%`.                                */
    KODE_LOOK_FACE_80,       /**< Those and `+ - . / :`.                                  */
    KODE_LOOK_FACE_64,       /**< Any character: what it lacks comes from another face.   */
    KODE_LOOK_FACE_COUNT     /**< How many there are.                                     */
} kode_look_face_t;

/** @brief How a number and its unit are drawn. */
typedef struct {
    kode_look_face_t face;    /**< The number's face.                                           */
    bool             beside;  /**< true: the unit beside the number. false: under it, in the 64 px face. */
} kode_look_fit_t;

/**
 * @brief How big a screen's widgets are drawn.
 * @param count  Its widgets.
 * @param pixels true when one of them is a canvas or an image.
 * @return The mode.
 */
kode_look_mode_t kode_look_mode(uint32_t count, bool pixels);

/** @brief A widget's flag: it is hidden; it takes no room and is not drawn. */
#define KODE_LOOK_WIDGET_HIDDEN 0x01U

/** @brief A widget's flag: it is removed; its place is kept and never used again. */
#define KODE_LOOK_WIDGET_GONE 0x02U

/** @brief A widget's flag: it is a canvas or an image. */
#define KODE_LOOK_WIDGET_PIXELS 0x04U

/** @brief A widget's flag: it is placed by hand; it leaves the layout and does not count for the look. */
#define KODE_LOOK_WIDGET_PLACED 0x08U

/**
 * @brief How big a screen's widgets are drawn, counting only the ones that are laid out and seen.
 *
 * A hidden, removed or placed widget is not counted, and a canvas or an image
 * that is not counted does not make the screen plain.
 *
 * @param flags KODE_LOOK_WIDGET_* of each widget, by place.
 * @param count Widgets on the screen, removed ones included.
 * @return The mode.
 */
kode_look_mode_t kode_look_mode_of(const uint8_t *flags, uint32_t count);

/**
 * @brief The places of the widgets that are seen, in the order they are laid out.
 *
 * Lower layers first, so a higher layer is in front; equal layers keep the
 * order the widgets were made in. A hidden or removed widget is left out.
 *
 * @param layer Each widget's layer, by place.
 * @param flags KODE_LOOK_WIDGET_* of each widget, by place.
 * @param count Widgets on the screen, removed ones included.
 * @param order Out: room for @p count places; the first returned hold the order.
 * @return How many places @p order holds.
 */
uint32_t kode_look_order(const int32_t *layer, const uint8_t *flags, uint32_t count, uint8_t *order);

/**
 * @brief Read a text that stands alone on its screen.
 *
 * NAMED is a name, a colon, a space and a number, with nothing after it or a
 * space and one word: the number an optional minus, digits and an optional
 * point and digits, KODE_LOOK_NUMBER_MAX characters at most, the word
 * KODE_LOOK_UNIT_MAX bytes at most. NUMBER is a text of digits, spaces and
 * `% + - . / :` with a digit among them. Anything else is a SENTENCE.
 *
 * @param text The text, NUL terminated.
 * @param out  What it is and where its parts stand.
 */
void kode_look_read(const char *text, kode_look_text_t *out);

/**
 * @brief The biggest face a mode draws a number in.
 * @param mode The screen's mode.
 * @return The face; the smaller ones follow it.
 */
kode_look_face_t kode_look_face_first(kode_look_mode_t mode);

/**
 * @brief The biggest face a number fits in with its unit beside it.
 *
 * The search starts at the mode's biggest face and takes the first that has
 * every character of the number and whose width, unit included, is no more
 * than the room. When none does, the number is drawn in the 64 px face with
 * its unit under it.
 *
 * @param mode   The screen's mode.
 * @param number The number's first byte.
 * @param len    Its bytes.
 * @param need   By face: the pixels the number takes in it with its unit beside.
 * @param room   The pixels there are.
 * @return The face, and whether the unit stands beside the number.
 */
kode_look_fit_t kode_look_fit(kode_look_mode_t mode, const char *number, size_t len,
                              const int32_t need[KODE_LOOK_FACE_COUNT], int32_t room);

/**
 * @brief Whether a face has every character of a number.
 * @param face   The face.
 * @param number The number's first byte.
 * @param len    Its bytes.
 * @return true when it draws all of them itself.
 */
bool kode_look_face_has(kode_look_face_t face, const char *number, size_t len);

/**
 * @brief Write a text with each number in it marked for a label's recolour.
 *
 * A number is digits, a point or a colon between digits, and a minus right
 * before them that follows nothing of a word and no digit, with no ASCII
 * letter and no underscore touching it: the digits of `IO8`, of `GPIO_8`, of
 * a serial or of `5V` are part of a word and stay as they are. Each number is
 * written as `#RRGGBB number#`.
 *
 * @param text The text, NUL terminated.
 * @param rgb  The numbers' colour, 0xRRGGBB.
 * @param out  Where the marked text goes, NUL terminated.
 * @param cap  Its room, bytes.
 * @return The marked text's bytes; 0 when the text holds no number, holds a
 *         `#` (which the recolour would read as its own), or does not fit:
 *         it is then drawn as it is.
 */
size_t kode_look_mark(const char *text, uint32_t rgb, char *out, size_t cap);

/** @brief A row of one line, px: a text's, a switch's, a slider's. */
#define KODE_LOOK_LINE_ROW_H 56

/* ---- A switch, px ---- */

#define KODE_LOOK_SWITCH_ONE_LABEL_H 49   /**< Alone: its label's line, the 40 px face's.               */
#define KODE_LOOK_SWITCH_ONE_GAP     32   /**< Alone: between the label and the toggle under it.        */
#define KODE_LOOK_SWITCH_ONE_W       176  /**< Alone: the toggle's width.                               */
#define KODE_LOOK_SWITCH_ONE_H       96   /**< Alone: the toggle's height.                              */
#define KODE_LOOK_SWITCH_ONE_PAD     8    /**< Alone: between the toggle's edge and its knob.           */
#define KODE_LOOK_SWITCH_FEW_W       112  /**< Among two or three: the toggle's width.                  */
#define KODE_LOOK_SWITCH_FEW_H       64   /**< Among two or three: the toggle's height, and the line's. */
#define KODE_LOOK_SWITCH_FEW_PAD     6    /**< Among two or three: between the toggle's edge and its knob. */
#define KODE_LOOK_SWITCH_ROW_W       76   /**< In a row: the toggle's width.                            */
#define KODE_LOOK_SWITCH_ROW_H       44   /**< In a row: the toggle's height.                           */
#define KODE_LOOK_SWITCH_ROW_PAD     4    /**< In a row: between the toggle's edge and its knob.        */
#define KODE_LOOK_SWITCH_ROW_END     6    /**< In a row: from the toggle to the row's right edge, and over and under it. */

/** @brief How a switch is drawn in a mode. */
typedef struct {
    int32_t h;         /**< The widget's height.                                             */
    int32_t toggle_w;  /**< The toggle's width.                                              */
    int32_t toggle_h;  /**< The toggle's height; its corners are half of it.                 */
    int32_t pad;       /**< Between the toggle's edge and its round knob.                    */
    int32_t gap;       /**< Alone: between the label and the toggle under it; 0 otherwise.   */
    int32_t end;       /**< In a row: from the toggle to the row's right edge; 0 otherwise.  */
    bool    stacked;   /**< The label over the toggle, both centred; else the label left and the toggle right. */
    bool    row;       /**< In a row's box.                                                  */
} kode_look_switch_t;

/**
 * @brief How a switch is drawn in a mode.
 *
 * A screen with a canvas or an image, and a placed switch, draw it as a row.
 *
 * @param mode The screen's mode.
 * @param out  Its room and its parts.
 */
void kode_look_switch(kode_look_mode_t mode, kode_look_switch_t *out);

/* ---- What each widget takes in the screen's body, px ---- */

#define KODE_SCREEN_GAP_H     12U  /**< Between two widgets: the kit's KUI_SPACE_LG.              */
#define KODE_SCREEN_BUTTON_H  80U  /**< A button, on a screen that holds a canvas or an image. */

/* ---- The look of a screen: where things stand and how big they are, px ---- */

#define KODE_LOOK_TITLE_Y      30U   /**< The title's top.                                               */
#define KODE_LOOK_TITLE_W      300U  /**< The title's width: clear of the glass's corners at that height. */
#define KODE_LOOK_BODY_Y       80U   /**< Where the body starts under a title.                           */
#define KODE_LOOK_BODY_H       382U  /**< The body's height under a title.                               */
#define KODE_LOOK_ROW_GAP      8U    /**< Between two rows.                                              */
#define KODE_LOOK_ROW_RADIUS   28U   /**< A row's corners: half a row of one line.                       */
#define KODE_LOOK_ROW_PAD_V    11U   /**< Over and under a row's text: a row of one line is 56 px.       */
#define KODE_LOOK_ROW_PAD_H    26U   /**< At a row's sides.                                              */
#define KODE_LOOK_VALUE_PAD_V  12U   /**< Over and under a value in its row.                             */
#define KODE_LOOK_NAME_GAP     4U    /**< Between a name and the number under it.                        */
#define KODE_LOOK_UNIT_GAP     8U    /**< Between a number and the unit beside it.                       */
#define KODE_LOOK_BUTTON_H     76U   /**< A button, on a screen with no canvas and no image.             */
#define KODE_LOOK_BUTTON_PAD_H 24U   /**< At a button's sides, around a name that fits inside them.      */

/**
 * @brief The room a button's name is laid in, px, centred across the button.
 *
 * The name has the button's width less KODE_LOOK_BUTTON_PAD_H at each side
 * when it fits there. When it does not, it has the wider of that and the
 * button's width less its height: the straight run between the halves of
 * its two round ends. A name wider than that room too is cut with dots in it.
 *
 * @param bw   The button's width.
 * @param bh   Its height.
 * @param need The name's width on one line.
 * @return The room; 0 or less when neither leaves a pixel.
 */
int32_t kode_look_button_room(int32_t bw, int32_t bh, int32_t need);

/* ---- A slider, px ---- */

#define KODE_LOOK_LEVEL_TRACK        12   /**< A level's track among few and in a row: the kit's KUI_LEVEL_H.        */
#define KODE_LOOK_LEVEL_KNOB_PAD     8    /**< How far its knob stands out of the track: the kit's KUI_LEVEL_KNOB_PAD. */
#define KODE_LOOK_WIDGET_NAME_H      34   /**< Alone: a slider's or a progress bar's name line, the name face's.   */
#define KODE_LOOK_WIDGET_NAME_GAP    4    /**< Alone: between that name and the number under it.                    */
#define KODE_LOOK_WIDGET_ROW_SIDE    26   /**< In a row: from its sides to its words.                               */
#define KODE_LOOK_SLIDER_ONE_NUMBER  117  /**< Alone: its number's line, the 160 px face's.                         */
#define KODE_LOOK_SLIDER_ONE_GAP     36   /**< Alone: between the number and the level.                             */
#define KODE_LOOK_SLIDER_ONE_TRACK   16   /**< Alone: the level's track.                                             */
#define KODE_LOOK_SLIDER_ONE_KNOB_PAD 12  /**< Alone: how far the knob stands out of it; the knob is 40.            */
#define KODE_LOOK_SLIDER_FEW_NUMBER  41   /**< Among two or three: its number's line, the title face's.             */
#define KODE_LOOK_SLIDER_FEW_GAP     14   /**< Among two or three: between the number and the level.                */
#define KODE_LOOK_SLIDER_ROW_GAP     14   /**< In a row: between the number and the level.                          */
#define KODE_LOOK_SLIDER_ROW_END     20   /**< In a row: from the level to the row's right edge.                    */
#define KODE_LOOK_SLIDER_ROW_LEVEL_W 120  /**< In a row: the level's width.                                         */
#define KODE_LOOK_BODY_X             32   /**< The body's content from the glass's left: the kit's KUI_SCREEN_SIDE.  */
#define KODE_LOOK_BODY_W             346  /**< The body's content width.                                             */
#define KODE_LOOK_SLIDER_TRACK_W     KODE_LOOK_BODY_W /**< Alone and among few: the track's width, the body's.     */

/** @brief How a slider is drawn in a mode. */
typedef struct {
    int32_t h;         /**< The widget's height.                                                */
    int32_t name_h;    /**< Alone: the name's line over the number; 0 otherwise.               */
    int32_t name_gap;  /**< Alone: between the name and the number; 0 otherwise.               */
    int32_t number_h;  /**< Stacked: the line of the number (and among few the name); 0 in a row. */
    int32_t gap;       /**< Stacked: between the number and the level; in a row, between them side by side. */
    int32_t track;     /**< The level's track.                                                  */
    int32_t knob_pad;  /**< How far the round knob stands out of the track.                    */
    int32_t end;       /**< In a row: from the level to the row's right edge; 0 otherwise.       */
    int32_t track_w;   /**< Stacked: the track's width; 0 in a row, where it fills the rest.     */
    int32_t overhang;  /**< Stacked: how far the knob stands past each end of the track; 0 in a row. */
    int32_t box_w;     /**< Stacked: its box, the track and the overhang on each side; 0 in a row. */
    int32_t level_w;   /**< In a row: the level's width; 0 when stacked.                        */
    int32_t side;      /**< In a row: from its left edge to the name; 0 when stacked.           */
    bool    stacked;   /**< The number over the level, both as wide as the body.               */
    bool    row;       /**< In a row's box: the number at its left, the level filling the rest. */
} kode_look_slider_t;

/**
 * @brief How a slider is drawn in a mode.
 *
 * A screen with a canvas or an image, and a placed slider, draw it as a row.
 *
 * @param mode The screen's mode.
 * @param out  Its room and its parts.
 */
void kode_look_slider(kode_look_mode_t mode, kode_look_slider_t *out);

/** @brief Where the body stands across the glass. */
typedef struct {
    int32_t x;    /**< Its left edge on the glass.                                   */
    int32_t w;    /**< Its width, padding included.                                  */
    int32_t pad;  /**< Its padding on each side: the content stays KODE_LOOK_BODY_X and KODE_LOOK_BODY_W. */
} kode_look_body_t;

/**
 * @brief Where the body stands across the glass in a mode.
 *
 * It is wider by a stacked slider's overhang on each side, padded by as
 * much, so the knob at either end of the track stays inside the body's clip
 * and under its touch while every widget keeps its place.
 *
 * @param mode The screen's mode.
 * @param out  Its place, width and padding.
 */
void kode_look_body(kode_look_mode_t mode, kode_look_body_t *out);

/**
 * @brief A value held between its ends.
 * @param min The lowest; less than @p max.
 * @param max The highest.
 * @param v   The value asked for.
 * @return @p v, or the end it is past.
 */
int32_t kode_look_value_clamp(int32_t min, int32_t max, int32_t v);

/**
 * @brief Take a finger's value when its whole number differs from the one shown.
 * @param shown The value shown; set to @p now when it changes.
 * @param now   The value under the finger.
 * @return true when it changed: the widget's signal is due.
 */
bool kode_look_value_take(int32_t *shown, int32_t now);

/* ---- A progress bar, px ---- */

#define KODE_LOOK_PROGRESS_ONE_BAR   16  /**< Alone: the bar, under the number as a slider's level is.   */
#define KODE_LOOK_PROGRESS_FEW_BAR   12  /**< Among two or three: the bar.                              */
#define KODE_LOOK_PROGRESS_ROW_H     64  /**< In a row: the row.                                         */
#define KODE_LOOK_PROGRESS_ROW_TOP   9   /**< In a row: over the number.                                 */
#define KODE_LOOK_PROGRESS_ROW_LINE  34  /**< In a row: the number's line, the name face's.              */
#define KODE_LOOK_PROGRESS_ROW_GAP   3   /**< In a row: between the number and the bar, at the row's y + 46. */
#define KODE_LOOK_PROGRESS_ROW_BAR   8   /**< In a row: the bar.                                         */
#define KODE_LOOK_PROGRESS_ROW_FOOT  10  /**< In a row: under the bar.                                   */

_Static_assert((KODE_LOOK_PROGRESS_ROW_TOP + KODE_LOOK_PROGRESS_ROW_LINE + KODE_LOOK_PROGRESS_ROW_GAP
                + KODE_LOOK_PROGRESS_ROW_BAR + KODE_LOOK_PROGRESS_ROW_FOOT) == KODE_LOOK_PROGRESS_ROW_H,
               "a progress bar's row is its parts");

/** @brief The whole of a per cent. */
#define KODE_LOOK_PERCENT_FULL 100

/** @brief How a progress bar is drawn in a mode: its per cent over a bar with no knob. */
typedef struct {
    int32_t h;         /**< The widget's height.                                     */
    int32_t name_h;    /**< Alone: the name's line over the number; 0 otherwise.    */
    int32_t name_gap;  /**< Alone: between the name and the number; 0 otherwise.    */
    int32_t number_h;  /**< The line of the number (and, but alone, of the name).    */
    int32_t gap;       /**< Between the number and the bar.                          */
    int32_t bar;       /**< The bar's height; its corners are half of it.            */
    int32_t top;       /**< In a row: over the number; 0 otherwise.                  */
    int32_t foot;      /**< In a row: under the bar; 0 otherwise.                    */
    int32_t side;      /**< In a row: from its sides to its words and its bar; 0 otherwise. */
    bool    row;       /**< In a row's box.                                          */
} kode_look_progress_t;

/**
 * @brief How a progress bar is drawn in a mode.
 *
 * Alone and among few the number stands over the bar as a slider's does. A
 * screen with a canvas or an image, and a placed progress bar, draw it as a row.
 *
 * @param mode The screen's mode.
 * @param out  Its room and its parts.
 */
void kode_look_progress(kode_look_mode_t mode, kode_look_progress_t *out);

/**
 * @brief How far a value is along its range, in whole per cent.
 * @param min The lowest value; less than @p max.
 * @param max The highest.
 * @param v   The value, between them.
 * @return 0 to KODE_LOOK_PERCENT_FULL, rounded down.
 */
uint32_t kode_look_percent(int32_t min, int32_t max, int32_t v);

/* ---- A list, px ---- */

#define KODE_LOOK_LIST_ONE_ROW   64  /**< Alone: a row; its corners are half of it.               */
#define KODE_LOOK_LIST_FEW_SHOWN 3   /**< Among two or three: the rows in view.                   */
#define KODE_LOOK_LIST_GAP       8   /**< Between two rows.                                       */
#define KODE_LOOK_LIST_INSET_L   8   /**< From the body's left edge to the rows.                  */
#define KODE_LOOK_LIST_INSET_R   16  /**< From the rows to the body's right edge, the scrollbar's room. */
#define KODE_LOOK_LIST_FADE      40  /**< Alone: the foot of the list that fades to black.         */
#define KODE_LOOK_LIST_CHEVRON   30  /**< Among many: from either end of the row to its chevron's middle. */

/** @brief How a list is drawn in a mode. */
typedef struct {
    int32_t h;           /**< The widget's height.                                       */
    int32_t row_h;       /**< A row's height; its corners are half of it.                 */
    int32_t gap;         /**< Between two rows.                                          */
    int32_t inset_l;     /**< From the widget's left edge to the rows.                   */
    int32_t inset_r;     /**< From the rows to its right edge.                           */
    int32_t fade;        /**< Alone: the foot that fades to black; 0 otherwise.          */
    int32_t chevron_at;  /**< Stepping: from either end to its chevron's middle; 0 otherwise. */
    bool    big;         /**< The rows' text in the title face; else the name face.      */
    bool    stepper;     /**< One row: the chosen row's text between two chevrons.       */
} kode_look_list_t;

/**
 * @brief How a list is drawn in a mode.
 *
 * Alone it fills the body; among two or three it shows three rows of one
 * line; a screen with a canvas or an image, and a placed list, draw it as
 * one stepping row, as among many.
 *
 * @param mode The screen's mode.
 * @param room The body's height, px: what a list alone fills.
 * @param out  Its room and its parts.
 */
void kode_look_list(kode_look_mode_t mode, int32_t room, kode_look_list_t *out);

/**
 * @brief The row a list's chevron steps to.
 * @param chosen The chosen row, -1 for none.
 * @param rows   The list's rows.
 * @param dir    KODE_LOOK_LIST_STEP_ON for the next row, KODE_LOOK_LIST_STEP_BACK
 *               for the one before.
 * @return The row stepped to, held among the rows; the first when none was
 *         chosen; -1 for a list with no rows.
 */
int32_t kode_look_list_step(int32_t chosen, uint32_t rows, int32_t dir);

/**
 * @brief The row a stepping list shows.
 * @param chosen The chosen row, -1 for none.
 * @param rows   The list's rows.
 * @param dim    Out: true when the row shown is not chosen, the first shown
 *               until one is.
 * @return The chosen row; the first, dimmed, when none among its rows is
 *         chosen; -1 for a list with no rows.
 */
int32_t kode_look_list_shown(int32_t chosen, uint32_t rows, bool *dim);

/* ---- An icon, px ---- */

#define KODE_LOOK_ICON_ONE 96  /**< Alone: the glyph's size at most, and its room.                     */
#define KODE_LOOK_ICON_FEW 72  /**< Among two or three: the glyph's size at most, and its room.        */
#define KODE_LOOK_ICON_ROW 52  /**< Among more: the glyph's size at most, in a slot of a row's height. */

/** @brief How an icon is drawn in a mode: a bare glyph, centred in its room. */
typedef struct {
    int32_t at_most;  /**< The biggest the glyph may be.  */
    int32_t h;        /**< The widget's height.           */
} kode_look_icon_t;

/**
 * @brief How an icon is drawn in a mode.
 *
 * A screen with a canvas or an image, and a placed icon, draw it as among many.
 *
 * @param mode The screen's mode.
 * @param out  Its room and its glyph's size at most.
 */
void kode_look_icon(kode_look_mode_t mode, kode_look_icon_t *out);

/**
 * @brief The size an icon's glyph is drawn at.
 * @param drawn   Bit s set: the glyph is drawn at @p sizes[s].
 * @param sizes   The sizes glyphs are drawn at, px, smallest first.
 * @param n       How many; at most 8.
 * @param at_most The room's size.
 * @return The index into @p sizes of the largest size the glyph has up to
 *         @p at_most, else of its smallest; -1 when it is drawn at none.
 */
int32_t kode_look_icon_pick(uint8_t drawn, const uint16_t sizes[], uint32_t n, int32_t at_most);

/** @brief Of a refresh, the part a frame may come early on its pace: half, as the frames' clock and the panel's drift and the stamp jitters. */
#define KODE_LOOK_REFRESH_TOL_DIV 2U

/** @brief The panel's refreshes, as the frames' grid reads them. */
typedef struct {
    uint32_t at;   /**< When the panel ended a refresh, khal_time_us() cut to 32 bits; read only with @c seen. */
    uint32_t len;  /**< One refresh, us; 0 has every frame due at once. */
    bool     seen; /**< The panel has ended a refresh: @c at holds one. */
} kode_look_refresh_t;

/**
 * @brief When the next frame is due to its waiters, us.
 *
 * Frames fall on the panel's refreshes, @p r's @c len apart from its @c at.
 * The next is due at the first refresh at or after @p now that is at least
 * @p pace refreshes after the last frame's due time, less a refresh over
 * KODE_LOOK_REFRESH_TOL_DIV: two frames never fall in one refresh, and a
 * stamp that jitters or a clock that drifts drops none. With no refresh seen
 * the grid is the last frame's due time, a refresh apart, or @p now for the
 * first. Every gap is unsigned, so a pause of any length and the clock's
 * wrap leave the due time less than @p pace refreshes and one more after
 * @p now. The stamp is read before @p now, so it is never after it. A
 * @p now less than a refresh before @p last_due, a frame answered a moment
 * early, still puts the next frame @p pace refreshes after the last.
 *
 * @param last_due When the last frame was due, khal_time_us() cut to 32 bits.
 * @param now      Now, the same way.
 * @param known    A frame has been answered: @p last_due holds one.
 * @param r        The panel's refreshes.
 * @param pace     Refreshes a frame takes (kode_look_pace_note()); 0 is taken as
 *                 1, past KODE_LOOK_PACE_DIV_MAX as KODE_LOOK_PACE_DIV_MAX.
 * @return When the next frame is due: @p now with no refresh length.
 */
uint32_t kode_look_frame_due(uint32_t last_due, uint32_t now, bool known, const kode_look_refresh_t *r,
                             uint32_t pace);

/**
 * @brief The ticks a one-shot is armed for a frame's due time.
 *
 * With a flip on its way, the frame's build waits for it first, and the
 * flip ends on the refresh the frame is due on: the ticks round down, so the
 * one-shot fires up to a tick early and the wait brings the frame to the
 * refresh. With none, they round up, and the one-shot fires no earlier than
 * the due time.
 *
 * @param due         When the frame is due, us.
 * @param now         Now, us.
 * @param us_per_tick One tick of the timer, us.
 * @param flip        A flip is on its way: the build waits for it.
 * @return 0 when the frame is due now or already was, and with @p flip when
 *         it is less than a tick away; else the ticks to its due time.
 */
uint32_t kode_look_frame_ticks(uint32_t due, uint32_t now, uint32_t us_per_tick, bool flip);

/** @brief The longest a frame is paced to: one every fourth refresh. */
#define KODE_LOOK_PACE_DIV_MAX 4U

/** @brief Frames in a row that fit fewer refreshes before the pace steps back to them. */
#define KODE_LOOK_PACE_SETTLE 30U

/** @brief Frames in a row that need more refreshes before the pace steps up to them. */
#define KODE_LOOK_PACE_RISE 3U

/**
 * @brief How many refreshes a frame takes: the frames fall that many refreshes apart.
 *
 * A frame that fits one refresh keeps the panel's rate. After
 * KODE_LOOK_PACE_RISE frames in a row that take longer, the grid moves to
 * the exact division of the refresh the cheapest of them needs, so every
 * frame stays the same length; one dear frame alone costs one refresh. The
 * grid steps back only after KODE_LOOK_PACE_SETTLE frames in a row fit a
 * shorter one.
 */
typedef struct {
    uint32_t div;   /**< Refreshes a frame takes, 1 to KODE_LOOK_PACE_DIV_MAX. */
    uint32_t fits;  /**< Frames in a row that fit fewer refreshes than @c div. */
    uint32_t rises; /**< Frames in a row that need more refreshes than @c div. */
    uint32_t low;   /**< The fewest refreshes one of those needs. */
} kode_look_pace_t;

/**
 * @brief A pace of one refresh a frame.
 * @param p The pace.
 */
void kode_look_pace_init(kode_look_pace_t *p);

/**
 * @brief Note what one frame cost and pace the next.
 * @param p       The pace.
 * @param cost_us The frame's cost, us: from its build to the accelerator's answer.
 * @param period  One refresh of the panel, us; 0 changes nothing.
 * @return Refreshes a frame takes from now, 1 to KODE_LOOK_PACE_DIV_MAX.
 */
uint32_t kode_look_pace_note(kode_look_pace_t *p, uint32_t cost_us, uint32_t period);

/* ---- What a layout engine decided: the column, a value, a stepper's halves, a fill's ink ---- */

/** @brief Where a column's widgets stand, from the glass's top, and how tall they are together. */
typedef struct {
    int32_t y[KODE_WIDGETS_MAX];  /**< Each widget's top, glass pixels, in the column's order.            */
    int32_t content_h;            /**< The widgets and the gaps between them, px.                         */
    bool    overflows;            /**< true when content_h is more than the body: it scrolls from its top. */
} kode_look_column_t;

/**
 * @brief Stack a column's widgets in the body.
 *
 * The widgets stand from @p top one under another, the mode's gap between
 * two (KODE_LOOK_ROW_GAP among many, KODE_SCREEN_GAP_H otherwise). A column
 * that fits @p body_h is centred in it, the room left over split above and
 * under, an odd pixel under; one taller starts at the body's top and
 * overflows by content_h less @p body_h. Under a title the body is
 * KODE_LOOK_BODY_Y and KODE_LOOK_BODY_H; with none, KUI_SCREEN_TOP and
 * KODE_CANVAS_BODY_H_BARE.
 *
 * @param mode   The screen's mode.
 * @param top    The body's top, glass pixels.
 * @param body_h The body's height, px.
 * @param h      Each widget's height, px, in the column's order; NULL only
 *               with @p count 0.
 * @param count  The widgets; past KODE_WIDGETS_MAX only the first
 *               KODE_WIDGETS_MAX are stacked.
 * @param out    The places; y past @p count is left alone.
 */
void kode_look_column(kode_look_mode_t mode, int32_t top, int32_t body_h, const int32_t *h, uint32_t count,
                      kode_look_column_t *out);

/** @brief Where a value's number and unit stand in its box, from the box's top left, px. */
typedef struct {
    int32_t num_x;   /**< The number's left.  */
    int32_t num_y;   /**< The number's top.   */
    int32_t unit_x;  /**< The unit's left.    */
    int32_t unit_y;  /**< The unit's top.     */
} kode_look_value_at_t;

/**
 * @brief Place a value's number and its unit in their box.
 *
 * Beside (@p fit .beside): the number and the unit, KODE_LOOK_UNIT_GAP
 * apart, are centred across the box together, and the unit sits on the
 * number's baseline; the one whose baseline is lower stands at the top.
 * A unit 0 px wide is none: the number is centred alone. Under: the number
 * stands at the top, centred across, and the unit right under it, centred
 * too. A box narrower than what it holds puts a left edge below 0, as a
 * centred flex row does.
 *
 * @param fit       How the value is drawn, from kode_look_fit().
 * @param box_w     The box's width.
 * @param num_w     The number's width.
 * @param num_h     The number's line height.
 * @param num_base  The number's baseline from its top.
 * @param unit_w    The unit's width; 0 for none.
 * @param unit_base The unit's baseline from its top.
 * @param out       The places.
 */
void kode_look_value_place(kode_look_fit_t fit, int32_t box_w, int32_t num_w, int32_t num_h,
                           int32_t num_base, int32_t unit_w, int32_t unit_base, kode_look_value_at_t *out);

/**
 * @brief A value's box height, px, as LVGL's flex box takes it.
 *
 * The box reaches down to its lowest label where it is drawn: LVGL counts a
 * label moved by translate_y at its moved place, so a unit beside the number,
 * moved down onto the number's baseline, makes the box taller by its move. In
 * a row KODE_LOOK_VALUE_PAD_V stands over and under that. Off a row, out of
 * the rows' mode, the box is padded under by the unit's move once more, so the
 * unit is never cut; in the rows' mode a value off a row has no padding.
 *
 * @param mode   The screen's mode.
 * @param row    true for a value in a row's box.
 * @param fit    How the value is drawn, from kode_look_fit().
 * @param num_h  The number's line height.
 * @param unit_w The unit's width; 0 for none.
 * @param unit_h The unit's line height.
 * @param at     The places kode_look_value_place() gave.
 * @return The height, the row's padding included.
 */
int32_t kode_look_value_h(kode_look_mode_t mode, bool row, kode_look_fit_t fit, int32_t num_h, int32_t unit_w,
                          int32_t unit_h, const kode_look_value_at_t *at);

/**
 * @brief The height a value centres in a box of the app's height, px.
 *
 * Its labels down to the lowest where it is drawn, the unit's move included,
 * and in a row KODE_LOOK_VALUE_PAD_V over and under them. The padding a value
 * off a row has under it is left out: LVGL centres the value's line in the
 * box less that padding, which is the move itself.
 *
 * @param row    true for a value in a row's box.
 * @param num_h  The number's line height.
 * @param unit_w The unit's width; 0 for none.
 * @param unit_h The unit's line height.
 * @param at     The places kode_look_value_place() gave.
 * @return The height, kode_look_value_h()'s less the padding under a value
 *         off a row.
 */
int32_t kode_look_value_centre_h(bool row, int32_t num_h, int32_t unit_w, int32_t unit_h,
                                 const kode_look_value_at_t *at);

/** @brief A step back along a list's rows, for kode_look_list_step(). */
#define KODE_LOOK_LIST_STEP_BACK (-1)

/** @brief A step on along a list's rows, for kode_look_list_step(). */
#define KODE_LOOK_LIST_STEP_ON 1

/**
 * @brief Which way a tap on a stepping list's row steps.
 * @param row_x The row's left edge.
 * @param row_w The row's width.
 * @param x     The tap's x, in the same pixels.
 * @return KODE_LOOK_LIST_STEP_BACK left of the row's middle pixel
 *         (@p row_x plus half of @p row_w, rounded down),
 *         KODE_LOOK_LIST_STEP_ON on it and right of it.
 */
int32_t kode_look_list_half(int32_t row_x, int32_t row_w, int32_t x);

/** @brief A fill at least this light, by kode_look_luminance(), takes dark ink. */
#define KODE_LOOK_FILL_LIGHT 128U

/**
 * @brief How light a colour is: its channels weighted 77, 151 and 28 in 256.
 * @param rgb The colour, 0xRRGGBB; the top byte is not read.
 * @return (77 red + 151 green + 28 blue) / 256, 0 to 255.
 */
uint8_t kode_look_luminance(uint32_t rgb);

/**
 * @brief Whether a fill takes dark ink.
 * @param fill_rgb The fill, 0xRRGGBB.
 * @return true when its luminance is KODE_LOOK_FILL_LIGHT or more.
 */
bool kode_look_ink_dark(uint32_t fill_rgb);

#endif /* KODE_LOOK_H_ */
