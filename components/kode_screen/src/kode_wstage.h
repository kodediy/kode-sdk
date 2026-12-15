/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_wstage.h
 * @brief A kept screen's widgets as nodes of a stage the glass's size, with
 *        no LVGL: the title, the column and each widget's group. Private;
 *        never installed.
 *
 * The widget stage reads a screen's description (kode_wdesc_t) and keeps a
 * stage with no background, drawn over the app's. Every widget is a group at
 * its laid-out box and its parts are nodes under it; kode_look decides every
 * size and place, as it does for the LVGL page. The column is a group that
 * clips to the body (kode_look_body()) holding a group that scrolls when the
 * column is taller than the body. A widget placed by hand, and a canvas or a
 * picture of the glass's own size that is not, hang from the stage's root
 * over the column, each in front of the ones before it in kode_look_order()'s
 * order. A placed widget given a width and a height is laid in that box and
 * cut to it, as an LVGL object of that size cuts what it holds. A canvas or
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
 * A widget whose nodes the stage has no room for, and a label whose mask
 * PSRAM refuses, are left out, the rest of the screen drawn; each is said in
 * the log once for the widget stage's life, a mask with the bytes it asked.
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

#define KODE_WSTAGE_PART_GROUP   0U  /**< The widget's group; the column's clipping group.        */
#define KODE_WSTAGE_PART_CONTENT 1U  /**< The column's group that scrolls.                        */
#define KODE_WSTAGE_PART_ROW     2U  /**< A row's pill, among many.                               */
#define KODE_WSTAGE_PART_INK     3U  /**< A line of text, or the title.                           */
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
#define KODE_WSTAGE_PARTS        14U /**< How many parts there are.                               */

/** @brief The widget stage of one kept screen. */
typedef struct kode_wstage kode_wstage_t;

/**
 * @brief Make an empty widget stage: a stage of the glass's size in the
 *        engine's table, and the column.
 *
 * Called on the thread that makes the frames, beside the screen's holder.
 *
 * @param e The engine.
 * @return The widget stage, a PSRAM block; NULL for a NULL engine or no PSRAM.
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
 * @return Its stage; NULL for a NULL widget stage.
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
 * scrolled, held within its new overflow.
 *
 * @param w The widget stage.
 * @param d The screen's description.
 * @return KODE_OK; KODE_DENIED for a NULL argument.
 */
kode_status_t kode_wstage_build(kode_wstage_t *w, const kode_wdesc_t *d);

/**
 * @brief Say a widget's property: its text, its colour, its pixels.
 *
 * Sets the widget's nodes and makes or removes none, then restacks the
 * column, since a text that wraps to more lines is taller. A text alone on
 * its screen that stops or starts reading as a number is drawn by other
 * nodes, so for it the whole screen is laid out (kode_wstage_build()), as
 * kode_screen rebuilds its page. A widget that is hidden or removed says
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
 * @brief What the stage asks of a frame: its nodes, and the passes the walk
 *        hands for them (a clip cuts some away; a group, a label with no
 *        mask and a hidden node take none).
 * @param w      The widget stage.
 * @param nodes  Out: nodes held; 0 for a NULL widget stage. May be NULL.
 * @param passes Out: the passes; 0 for a NULL widget stage. May be NULL.
 */
void kode_wstage_count(const kode_wstage_t *w, uint32_t *nodes, uint32_t *passes);

/**
 * @brief How far a widget's content scrolls.
 * @param w The widget stage.
 * @param i KODE_WSTAGE_COLUMN for the column.
 * @return The column's height past the body's, px; 0 when it fits, for any
 *         other @p i, or a NULL widget stage.
 */
float kode_wstage_scroll_max(const kode_wstage_t *w, uint32_t i);

/**
 * @brief Scroll a widget's content: its group moves up by @p pos.
 *
 * The position is taken as it is, past either end included: a scroller
 * pulled past an end shows it so.
 *
 * @param w   The widget stage.
 * @param i   KODE_WSTAGE_COLUMN for the column; any other does nothing.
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
 * @brief The value of a slider under a point across it, as LVGL's slider
 *        reads a finger: its track's left edge is the lowest value, its right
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

#endif /* KODE_WSTAGE_H_ */
