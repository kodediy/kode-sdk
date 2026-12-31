/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_card.h
 * @brief The system's cards over an app: their words, their buttons and the
 *        coverage of what they draw. Private to kode_screen; no stage in it.
 */
#ifndef KODE_CARD_H_
#define KODE_CARD_H_

#include <stdbool.h>
#include <stdint.h>

#include "kbsp_board.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The lines of the compass card: each names its card (kode_card_of()). */
#define KODE_CARD_ASK    "Turn it every way."          /**< While it sweeps.                          */
#define KODE_CARD_METAL  "Move away from it."          /**< While the readings are off one sphere.    */
#define KODE_CARD_READY  "Compass ready"               /**< Stored.                                   */
#define KODE_CARD_MORE   "Turn it in more directions." /**< Failed: a thin sweep.                     */
#define KODE_CARD_AWAY   "Move away from metal."       /**< Failed: readings off one sphere.          */
#define KODE_CARD_FAILED "Couldn't set the compass"    /**< Failed, and turning again cannot mend it. */

#define KODE_CARD_LEFT  1U /**< The button that leaves: the only one, or the left of two. */
#define KODE_CARD_RIGHT 2U /**< The button that acts: the right of two.                   */

#define KODE_CARD_BUTTON_Y 340 /**< The buttons' top edge.              */
#define KODE_CARD_BUTTON_H 72  /**< Their height.                       */

#define KODE_CARD_EDGE_NONE 0U /**< No border.                          */
#define KODE_CARD_EDGE_ARC  1U /**< The border fills with the progress. */
#define KODE_CARD_EDGE_OK   2U /**< The whole border, done.             */

#define KODE_CARD_RING_W    KBSP_LCD_H_RES /**< The border's mask: the glass's width. */
#define KODE_CARD_RING_H    KBSP_LCD_V_RES /**< Its height.                           */
#define KODE_CARD_RING_FULL 1000U          /**< A whole turn of the border, permille. */

#define KODE_CARD_BATTERY_X 130  /**< The battery drawing's left edge on the glass. */
#define KODE_CARD_BATTERY_Y 64   /**< Its top edge.                                 */
#define KODE_CARD_BATTERY_W 154U /**< Its width.                                    */
#define KODE_CARD_BATTERY_H 80U  /**< Its height.                                   */

/** @brief One card. */
typedef struct {
    const char *title;  /**< The title.                                    */
    const char *line;   /**< One line under it; NULL for none.             */
    const char *left;   /**< The word of the button that leaves; NULL for none. */
    const char *right;  /**< The word of the button that acts; NULL for none.   */
    uint32_t    edge;   /**< KODE_CARD_EDGE_*.                             */
    bool        figure; /**< The progress in figures over the title.       */
} kode_card_t;

/**
 * @brief The compass card a line names.
 * @param line One of the KODE_CARD_ lines.
 * @return The card; the one of KODE_CARD_FAILED for any other line.
 */
const kode_card_t *kode_card_of(const char *line);

/**
 * @brief How many buttons a card has.
 * @param card The card; NULL has none.
 * @return 0, 1 or 2.
 */
uint32_t kode_card_buttons(const kode_card_t *card);

/**
 * @brief Whether a card's lone button is an answer, "OK", and not a way out.
 * @param card The card; NULL has none.
 * @return true on a card with one button and no border.
 */
bool kode_card_ok(const kode_card_t *card);

/**
 * @brief The button of a card that a press of BOT or TOP stands for: BOT
 *        leaves, TOP takes the button that acts or a lone "OK".
 * @param card The card; NULL has none.
 * @param top  true for TOP, false for BOT.
 * @return KODE_CARD_LEFT, KODE_CARD_RIGHT, or 0 for none.
 */
uint32_t kode_card_key(const kode_card_t *card, bool top);

/**
 * @brief Where a button of a card stands, across the glass.
 * @param buttons How many the card has, 1 or 2.
 * @param which   KODE_CARD_LEFT or KODE_CARD_RIGHT.
 * @param x       Receives its left edge.
 * @param w       Receives its width.
 */
void kode_card_button(uint32_t buttons, uint32_t which, int32_t *x, int32_t *w);

/**
 * @brief The button under a point of the glass.
 * @param buttons How many the card has, 0 to 2.
 * @param x       The point's column.
 * @param y       Its row.
 * @return KODE_CARD_LEFT, KODE_CARD_RIGHT, or 0 for neither.
 */
uint32_t kode_card_hit(uint32_t buttons, int32_t x, int32_t y);

/**
 * @brief Draw the border of the glass, from the middle of the top, clockwise.
 * @param a8       KODE_CARD_RING_W by KODE_CARD_RING_H bytes, blank.
 * @param permille How much of it, up to KODE_CARD_RING_FULL; 0 draws nothing.
 */
void kode_card_ring(uint8_t *a8, uint32_t permille);

/**
 * @brief Draw a battery that is nearly empty.
 * @param a8 KODE_CARD_BATTERY_W by KODE_CARD_BATTERY_H bytes, blank.
 */
void kode_card_battery(uint8_t *a8);

#ifdef __cplusplus
}
#endif

#endif /* KODE_CARD_H_ */
