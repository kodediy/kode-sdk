/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_wstage.h
 * @brief A kept screen's widgets as nodes of a stage the glass's size: the
 *        title, the column and each widget's group. Private;
 *        never installed.
 *
 * The widget stage reads a screen's description (kode_wdesc_t) and keeps a
 * stage with no background, drawn over the app's. Every widget is a group at
 * its laid-out box and its parts are nodes under it; kode_look decides every
 * size and place. The column is a group that
 * clips to the body (kode_look_body()) holding a group that scrolls when the
 * column is taller than the body. A widget placed by hand, and a canvas or a
 * picture of the glass's own size that is not, hang from the stage's root
 * over the column, each in front of the ones before it in kode_look_order()'s
 * order. A placed widget given a width and a height is laid in that box and
 * cut to it. A canvas or
 * a picture with no pixels has no nodes and takes no room.
 *
 * A node maps back to its widget and its part by a table kept by place.
 *
 * A label's mask is the widget stage's own PSRAM block, rewritten only when
 * what it says, its face or its width changes: the old one is taken off
 * its node and freed before the new one is taken. A frame names those masks
 * until the accelerator answers it, and no call on the engine or any of its
 * stages comes between a frame and its answer: every call here runs between
 * them, on the thread that makes the frames, so a mask freed here is named by
 * no frame. A glyph's mask is the engine's shared copy (kode_stage_glyph()),
 * never freed here.
 *
 * A button, a switch, a slider and a progress bar take every touch on their
 * nodes; a control's name is one label in one colour. A track and its fill
 * are rounded rectangles whose masks the engine shares by size and radius, a
 * knob is a circle: the widget stage holds no mask for them. Nothing animates:
 * a value said is drawn at once, and a value past either end is drawn at it.
 *
 * A list alone or among few is a group that clips to its view, holding a
 * group its rows move in as they are scrolled: each row a pill and one label,
 * never a group of its own, then the bar while the rows overflow and, alone,
 * the fade at its foot, made after the rows so they stand in front of them.
 * A row outside the view is cut away whole and asks no pass. Choosing a row
 * changes colours alone; a row's mask is written only when its text changes.
 * Among many, on a screen with a canvas or an image, and placed, a list is
 * one stepping row: its pill, the row it shows and two chevrons, the
 * engine's shared copies of the kit's.
 *
 * A widget whose nodes the stage has no room for, and a label whose mask
 * PSRAM refuses, are left out, the rest of the screen drawn; each is said in
 * the log once for the widget stage's life, a mask with the bytes it asked.
 * A list's rows past that room are left out the same way.
 */
#ifndef KODE_WSTAGE_H_
#define KODE_WSTAGE_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode_defs.h"
#include "kode_stage.h"
#include "kode_wdesc.h"
#include "kstage_node.h"

#define KODE_WSTAGE_NONE        UINT32_MAX       /**< No widget: what kode_wstage_widget_of() answers for a node of none. */
#define KODE_WSTAGE_COLUMN      KODE_WIDGETS_MAX /**< The column, as a widget index for the scroll calls. */
#define KODE_WSTAGE_NODES_MOST  228U             /**< Nodes the densest screen kode.h allows asks (spec 3's worked case). */
#define KODE_WSTAGE_PASSES_MOST 196U             /**< Passes it asks. */

_Static_assert(KODE_WSTAGE_NODES_MOST <= KSTAGE_NODES_MAX, "the densest screen fits one stage");

/* ---- A widget's parts, as kode_wstage_widget_of() names them ---- */

#define KODE_WSTAGE_PART_GROUP   0U  /**< The widget's group; the column's and a list's clipping group. */
#define KODE_WSTAGE_PART_CONTENT 1U  /**< The column's or a list's group that scrolls.            */
#define KODE_WSTAGE_PART_ROW     2U  /**< A row's pill, among many; a list's row.                 */
#define KODE_WSTAGE_PART_INK     3U  /**< A line of text, the title, a list's row's text.         */
#define KODE_WSTAGE_PART_MARK    4U  /**< The numbers of a line, over its ink, in the look's colour. */
#define KODE_WSTAGE_PART_NAME    5U  /**< The name over a number.                                 */
#define KODE_WSTAGE_PART_NUMBER  6U  /**< A number.                                               */
#define KODE_WSTAGE_PART_UNIT    7U  /**< Its unit.                                               */
#define KODE_WSTAGE_PART_GLYPH   8U  /**< An icon's glyph.                                        */
#define KODE_WSTAGE_PART_PIXELS  9U  /**< A picture's or a canvas's pixels.                       */
#define KODE_WSTAGE_PART_PILL    10U /**< A button's pill.                                        */
#define KODE_WSTAGE_PART_TRACK   11U /**< A switch's toggle, a slider's track, a progress bar's.  */
#define KODE_WSTAGE_PART_FILL    12U /**< The part of a slider's or a bar's track filled to its value. */
#define KODE_WSTAGE_PART_KNOB    13U /**< A switch's or a slider's round knob.                    */
#define KODE_WSTAGE_PART_BAR     14U /**< A list's scrollbar.                                     */
#define KODE_WSTAGE_PART_FADE    15U /**< The foot of a list alone, fading to black.              */
#define KODE_WSTAGE_PART_BEFORE  16U /**< A stepping list's chevron to the row before.            */
#define KODE_WSTAGE_PART_AFTER   17U /**< Its chevron to the next row.                            */
#define KODE_WSTAGE_PARTS        18U /**< How many parts there are.                               */

/** @brief The widget stage of one kept screen. */
typedef struct kode_wstage kode_wstage_t;

/**
 * @brief Take a widget stage's block, with no stage yet: the app's task
 *        takes it beside the screen's holder, so the screen's task never
 *        allocates one; the first kode_wstage_build() makes its stage.
 *
 * Every other call but kode_wstage_free() wants a widget stage built once.
 *
 * @param e The engine; kept, never called on here.
 * @return The widget stage, a PSRAM block; NULL for a NULL engine or no PSRAM.
 */
kode_wstage_t *kode_wstage_hold(kode_stages_t *e);

/**
 * @brief The bytes kode_wstage_hold() asks of PSRAM; its stage and masks ask more.
 * @return Bytes.
 */
uint32_t kode_wstage_bytes(void);

/**
 * @brief Make an empty widget stage at once: kode_wstage_hold() and its
 *        stage, a stage of the glass's size in the engine's table, and the
 *        column. Called on the thread that makes the frames.
 * @param e The engine.
 * @return The widget stage; NULL for a NULL engine, no PSRAM, or no room in the engine.
 */
kode_wstage_t *kode_wstage_create(kode_stages_t *e);

/**
 * @brief Free a widget stage: its stage, its masks, the block.
 * @param w The widget stage; NULL does nothing.
 */
void kode_wstage_free(kode_wstage_t *w);

/**
 * @brief The widget stage's stage, as a frame's part.
 * @param w The widget stage.
 * @return Its stage; NULL for a NULL widget stage or one never built.
 */
kode_stage_t *kode_wstage_stage(kode_wstage_t *w);

/**
 * @brief Lay a screen out: the title, the column and every widget.
 *
 * A widget made, removed, hidden or shown, or a screen whose mode changed:
 * each seen widget's nodes are made when it has none or when what it is
 * drawn as changed (its kind, the mode it is drawn in, a text's shape, its
 * place by hand), a removed one's are removed, a hidden one's group is
 * hidden; then each says what it holds and the column is restacked with
 * kode_look_column(), its groups moved. The column keeps how far it is
 * scrolled, held within its new overflow; so does each list. The first
 * build of a held widget stage makes its stage and the column, on the
 * thread that makes the frames. A button made again keeps the look
 * kode_wstage_press_look() gave it.
 *
 * @param w The widget stage.
 * @param d The screen's description.
 * @return KODE_OK; KODE_DENIED for a NULL argument; KODE_NO_RESOURCES when
 *         its stage could not be made: nothing is laid out, and the next
 *         build tries again.
 */
kode_status_t kode_wstage_build(kode_wstage_t *w, const kode_wdesc_t *d);

/**
 * @brief Have the next frame copy every canvas widget an app drew on since
 *        the last: each canvas's pixels are copied once, when they changed.
 * @param w The widget stage; NULL, or one never built, does nothing.
 * @param d The screen's description; each canvas's mark of new pixels is taken.
 */
void kode_wstage_canvases(kode_wstage_t *w, kode_wdesc_t *d);

/**
 * @brief Say a widget's property: its text, its colour, its pixels.
 *
 * Sets the widget's nodes and makes or removes none. A widget whose height
 * changes, a text that wraps to more lines, leaves the column owed: it is
 * restacked once by kode_wstage_settle(), however many widgets grew, and
 * every place read before that is the last one laid out. A list makes and
 * removes its rows' nodes to hold as many as its description, and keeps how
 * far it is scrolled, held within its new overflow as kui_scroll_set_max()
 * holds a scroller: given the new kode_wstage_scroll_max() after a build or
 * a say, a list's scroller and its nodes agree on the same frame. A text alone on
 * its screen that stops or starts reading as a number is drawn by other
 * nodes, so for it the whole screen is laid out (kode_wstage_build()). A
 * widget that is hidden or removed says
 * nothing.
 *
 * @param w The widget stage.
 * @param d The screen's description.
 * @param i The widget's place.
 * @return KODE_OK; KODE_DENIED for a NULL argument or @p i past
 *         KODE_WIDGETS_MAX.
 */
kode_status_t kode_wstage_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i);

/**
 * @brief Restack the column when a widget said since the last layout grew
 *        or shrank; the scroll is not held within the new overflow, as after
 *        a say.
 * @param w The widget stage; NULL does nothing.
 * @param d The screen's description; NULL does nothing.
 */
void kode_wstage_settle(kode_wstage_t *w, const kode_wdesc_t *d);

/**
 * @brief The widget a node is part of.
 * @param w    The widget stage.
 * @param node The node's handle.
 * @param part Out: its part, KODE_WSTAGE_PART_*; written only for a widget
 *             or the column. May be NULL.
 * @return The widget's place; KODE_WSTAGE_COLUMN for the column's groups;
 *         KODE_WSTAGE_NONE for the title's nodes, a node of no widget, or a
 *         NULL widget stage.
 */
uint32_t kode_wstage_widget_of(const kode_wstage_t *w, uint32_t node, uint32_t *part);

/**
 * @brief The times a widget was hidden or removed, counted at each build that
 *        finds it so after one that did not: a press held on it ends when
 *        the count moves, also when it is shown again before the next sample.
 * @param w The widget stage.
 * @param i The widget's place.
 * @return The count; 0 for a NULL widget stage or @p i out of range.
 */
uint32_t kode_wstage_hides(const kode_wstage_t *w, uint32_t i);

/**
 * @brief The node of a widget's part: kode_wstage_widget_of() read the other way.
 * @param w    The widget stage.
 * @param i    The widget's place, or KODE_WSTAGE_COLUMN for the column.
 * @param part KODE_WSTAGE_PART_*: the column has its clipping group
 *             (KODE_WSTAGE_PART_GROUP) and the group that scrolls
 *             (KODE_WSTAGE_PART_CONTENT).
 * @return The node's handle; KSTAGE_NODE_NONE for a part the widget lacks, a
 *         part held many times (a scrolling list's rows), a widget with no
 *         nodes, a NULL widget stage, or @p i or @p part out of range.
 */
uint32_t kode_wstage_part_node(const kode_wstage_t *w, uint32_t i, uint32_t part);

/**
 * @brief How far a widget's content scrolls.
 * @param w The widget stage.
 * @param i KODE_WSTAGE_COLUMN for the column, or a list's place.
 * @return The column's height past the body's, or a scrolling list's rows'
 *         past its view, px; 0 when it fits, for any other @p i, or a NULL
 *         widget stage.
 */
float kode_wstage_scroll_max(const kode_wstage_t *w, uint32_t i);

/**
 * @brief Scroll a widget's content: its group moves up by @p pos.
 *
 * The position is taken as it is, past either end included: a scroller
 * pulled past an end shows it so.
 *
 * A scrolling list's bar follows, shorter past an end.
 *
 * @param w   The widget stage.
 * @param i   KODE_WSTAGE_COLUMN for the column, or a scrolling list's place;
 *            any other does nothing.
 * @param pos How far down the content is scrolled, px, finite.
 */
void kode_wstage_scroll_to(kode_wstage_t *w, uint32_t i, float pos);

/**
 * @brief Give a button the look of a finger on it, or take it away: its pill
 *        KUI_COLOR_REST while down, its own colour at the lift.
 *
 * The look is kept while the finger is down: a property said meanwhile keeps
 * the pill grey. A widget that is no button drawn here is left alone.
 *
 * @param w    The widget stage; NULL does nothing.
 * @param d    The screen's description; NULL does nothing.
 * @param i    The button's place; past KODE_WIDGETS_MAX does nothing.
 * @param down true while a finger is down on it.
 */
void kode_wstage_press_look(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, bool down);

/**
 * @brief The value of a slider under a point across it: its track's left
 *        edge is the lowest value, its right
 *        edge the highest, rounded to the nearest whole number between.
 *
 * @param w The widget stage.
 * @param d The screen's description.
 * @param i The slider's place.
 * @param x The point's x, glass pixels: the widget stage is the glass's size.
 * @return The value, held between the slider's ends by kode_look_value_clamp();
 *         the description's value of widget @p i for a widget that is no
 *         slider drawn here or a range with no width; 0 for a NULL argument
 *         or @p i past KODE_WIDGETS_MAX.
 */
int32_t kode_wstage_slider_value(const kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, int32_t x);

/**
 * @brief The row of a scrolling list under a point the hit test found on
 *        that list: it reads the list's own view, not the column's clip.
 *
 * @param w  The widget stage.
 * @param d  The screen's description.
 * @param i  The list's place.
 * @param gy The point's y, glass pixels.
 * @return The row, from 0, at the list's scroll; -1 in the gap between two
 *         rows, past the last row, outside the list's view, for a list drawn
 *         as one stepping row or any other widget, a NULL argument or @p i
 *         past KODE_WIDGETS_MAX.
 */
int32_t kode_wstage_row_at(const kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, int32_t gy);

/**
 * @brief Whether widget @p i is a list drawn as rows that scroll: alone or
 *        among few, not placed by hand. Among many, on a screen with a
 *        canvas or an image, and placed, a list is one stepping row.
 *
 * It says the list's form scrolls, not that a drag moves it. The caller
 * gives a drag to the list only while the list can move that way -
 * kode_wstage_scroll_max() above 0 and the list not at that end - and to
 * the column otherwise: a scroll a list cannot take passes to its column.
 *
 * @param d The screen's description.
 * @param i The widget's place.
 * @return true for such a list; false for any other widget, a NULL @p d or
 *         @p i past the screen's widgets.
 */
bool kode_wstage_list_scrolls(const kode_wdesc_t *d, uint32_t i);

#endif /* KODE_WSTAGE_H_ */
