/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_scroll.h
 * @brief One axis that scrolls between two ends: it follows a finger, throws, and springs back from past an end.
 *
 * What LVGL 9.6's scroller does with the defaults a list leaves
 * (src/indev/lv_indev_scroll.c), on floats and with no LVGL: past an end the
 * content moves the finger's travel over KUI_SCROLL_ELASTIC_DIV, a throw loses a fixed share
 * of its speed each refresh of the panel, and the content springs back to the
 * end it passed. The finger's speed is what kui_drag measures.
 */
#ifndef KUI_SCROLL_H
#define KUI_SCROLL_H

#include <stdbool.h>
#include <stdint.h>

#include "kbsp_board.h"
#include "kui_drag.h"
#include "kui_spring.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KUI_SCROLL_THROW_PCT 10U /**< Of a throw's speed lost each refresh: LVGL's default scroll throw. */
/** Past an end the content moves the finger's travel over this: LVGL's default scroll elastic factor. */
#define KUI_SCROLL_ELASTIC_DIV 4
/** A throw stops on the refresh that would move it less than this, in pixels: LVGL moves whole pixels. */
#define KUI_SCROLL_THROW_STOP_PX 1.0F
/**
 * The fastest throw, px per ms: the glass's height inside one speed window.
 * LVGL has no bound; a faster speed is a noisy sample pair.
 */
#define KUI_SCROLL_THROW_MAX_PX_MS ((float)KBSP_LCD_V_RES / (float)KUI_DRAG_VEL_WINDOW_MS)

/** What the axis is doing. */
typedef enum {
    KUI_SCROLL_IDLE = 0, /**< At rest between the ends. */
    KUI_SCROLL_FOLLOW,   /**< Following a finger. */
    KUI_SCROLL_THROW,    /**< Thrown: it goes on by itself, slower each refresh. */
    KUI_SCROLL_SETTLE    /**< The spring brings it back to an end it passed. */
} kui_scroll_phase_t;

/** One axis that scrolls between two ends. Read it, never write it. */
typedef struct {
    float pos;                /**< The content's offset, px; 0 at the top. */
    float max;                /**< The farthest it goes, px; 0 when it fits. */
    float vel;                /**< px per ms, while thrown; toward the far end is positive. */
    kui_spring_t spring;      /**< Back to an end after it was pulled past one. */
    kui_scroll_phase_t phase; /**< Idle, follow, throw or settle. */
    float grab_raw;           /**< The offset at the grab, as the finger's travel alone would put it, px. */
    int32_t grab_y;           /**< The finger at the grab. */
    int32_t last_y;           /**< The finger's latest position. */
    uint32_t throw_t0;        /**< The clock when the throw started. */
    uint32_t frames;          /**< Refreshes of the throw already applied. */
    kui_drag_t finger;        /**< The finger's samples, for its speed; its page is not used. */
} kui_scroll_t;

/**
 * @brief Makes an axis at the top, at rest.
 *
 * @param s   The axis; NULL is ignored.
 * @param max The farthest it goes, in pixels; 0 or below, not a number or infinite is 0.
 */
void kui_scroll_init(kui_scroll_t *s, float max);

/**
 * @brief Changes how far the axis goes, keeping its place.
 *
 * The position is kept between 0 and the new max. A finger that follows goes
 * on from where the content is, and a throw goes on against the new ends. A
 * settling axis rests (IDLE) where the spring has it at t_ms, kept between the
 * new ends. A max of 0 leaves a throw at rest at 0 (IDLE): content that fits
 * does not move.
 *
 * @param s    The axis; NULL is ignored.
 * @param max  The farthest it goes, in pixels; 0 or below, not a number or infinite is 0.
 * @param t_ms The clock now.
 */
void kui_scroll_set_max(kui_scroll_t *s, float max, uint32_t t_ms);

/**
 * @brief A finger lands on the content.
 *
 * A throw or a spring in flight is caught where it is at t_ms (the throw
 * advanced to t_ms first), and the content follows the finger from there.
 *
 * @param s    The axis; NULL is ignored.
 * @param y    The finger's position on the axis, px.
 * @param t_ms The clock now; a stamp ahead of the samples counts as now.
 */
void kui_scroll_grab(kui_scroll_t *s, int32_t y, uint32_t t_ms);

/**
 * @brief Feeds the finger's position while it follows.
 *
 * The content moves against the finger (a finger going up scrolls toward the
 * far end), one to one between the ends and the travel over
 * KUI_SCROLL_ELASTIC_DIV past one. An axis with a max of 0 stays at 0. Ignored
 * unless the phase is FOLLOW.
 *
 * @param s    The axis; NULL is ignored.
 * @param y    The finger's position on the axis, px.
 * @param t_ms The clock now; it stamps this sample.
 */
void kui_scroll_follow(kui_scroll_t *s, int32_t y, uint32_t t_ms);

/**
 * @brief Lifts the finger.
 *
 * Past an end the spring brings the content back to it, from rest (SETTLE).
 * Between the ends it is thrown at the finger's speed over its last
 * KUI_DRAG_VEL_WINDOW_MS, as kui_drag_speed_px_s() measures it, at most
 * KUI_SCROLL_THROW_MAX_PX_MS either way (THROW); a
 * finger at rest, or an axis with a max of 0, leaves it at rest (IDLE).
 * Ignored unless the phase is FOLLOW.
 *
 * @param s    The axis; NULL is ignored.
 * @param t_ms The clock now.
 */
void kui_scroll_release(kui_scroll_t *s, uint32_t t_ms);

/**
 * @brief Moves a thrown or settling axis to where it is at t_ms.
 *
 * A throw is applied one refresh (KBSP_LCD_FRAME_US) at a time, every refresh
 * since it started: each keeps (100 - KUI_SCROLL_THROW_PCT) % of the speed and
 * moves the content by it. It stops, IDLE, on the refresh that would move it
 * less than KUI_SCROLL_THROW_STOP_PX; on the refresh that takes it past an
 * end, the spring takes it from there at its speed (SETTLE), started at that
 * refresh's time, so one step after a long gap lands where steps at every
 * refresh would. The spring
 * lands, exactly on its end and IDLE, when it has run KUI_DRAG_LAND_MAX_MS or
 * is at rest within KUI_DRAG_REST_PX and KUI_DRAG_REST_SPEED_PX_MS.
 *
 * @param s    The axis; NULL answers false.
 * @param t_ms The clock now.
 * @return true when the content moved by itself in this step (THROW or SETTLE
 *         when it was called), the landing step included.
 */
bool kui_scroll_step(kui_scroll_t *s, uint32_t t_ms);

/**
 * @brief The content's offset.
 *
 * @param s The axis; NULL answers 0.
 * @return Pixels from the top; below 0 or past the max while pulled or sprung past an end.
 */
float kui_scroll_pos(const kui_scroll_t *s);

#ifdef __cplusplus
}
#endif

#endif /* KUI_SCROLL_H */
