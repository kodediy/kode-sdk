/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_system_stage.h
 * @brief The system stage: what the system shows over an app's screen,
 *        drawn as nodes. Private to kode_screen.
 *
 * The system stage is a stage of the glass's size, the last part of a frame
 * (kode_stage_frame()), so it paints no background and lies over the app's
 * stage and the widgets'. It holds two cards (kode_card.h), each a group of
 * its own: a black sheet the glass's size with the glass's corners, and on it
 * the border, the drawing or the progress in figures, the title, the line and
 * the buttons the card has.
 *
 * The compass card is the one its line names (kode_card_of()). The critical
 * battery notice is a battery, its words (kui_notice.h) and one button; it
 * stands on KODE_SYSTEM_NOTICE_LAYER, in front of every other node of the
 * stage: up with the compass card, that one is hidden until the notice goes,
 * so a frame draws one card at most. While either is up, whoever
 * feeds the touch gives it every landing, and a tap acts on a button alone.
 *
 * A mask is a PSRAM block the system stage holds and its label names by
 * reference. A part whose mask PSRAM refuses is left out and the rest of the
 * card shows, said once in the log with the bytes asked; a part whose node the
 * stage refuses is left out likewise, said once with how many. No call may
 * come between a frame that names the system stage and its answer, as for
 * every stage (kode_stage.h), so a mask is freed with its label and no frame
 * can still name it.
 */
#ifndef KODE_SYSTEM_STAGE_H_
#define KODE_SYSTEM_STAGE_H_

#include <stdbool.h>
#include <stdint.h>

#include "kbsp_board.h"
#include "kode_defs.h"
#include "kode_stage.h"
#include "kui_tokens.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KODE_SYSTEM_PASSES_MOST    12U /**< The passes a frame gives the card it draws. */
#define KODE_SYSTEM_NOTICE_PASSES   6U /**< The notice's passes: the sheet, the battery, two texts, the pill and its word. */
/** @brief The compass card's passes at most: the sheet, the track, the border,
 *         the figure, its unit, the title, the line, a pill and its word. */
#define KODE_SYSTEM_COMPASS_PASSES  9U

#define KODE_SYSTEM_NOTICE_LAYER INT32_MAX /**< The notice's layer: in front of every other node of the stage. */

_Static_assert(KODE_SYSTEM_NOTICE_PASSES <= KODE_SYSTEM_PASSES_MOST, "the notice fits the system stage's passes");
_Static_assert(KODE_SYSTEM_COMPASS_PASSES <= KODE_SYSTEM_PASSES_MOST, "the compass card fits the system stage's passes");

#define KODE_SYSTEM_SHEET_RADIUS ((float)KBSP_LCD_CORNER_R_PX) /**< A sheet's corners are the glass's. */

/** @brief The system stage and what it shows. */
typedef struct kode_system kode_system_t;

/**
 * @brief Make the system stage: of the glass's size, empty.
 * @param e The engine its stage belongs to.
 * @return It, a PSRAM block; NULL for a NULL engine or no PSRAM.
 */
kode_system_t *kode_system_create(kode_stages_t *e);

/**
 * @brief The bytes kode_system_create() asks of PSRAM for its own block; its
 *        stage and the cards' masks ask more.
 * @return Bytes.
 */
uint32_t kode_system_bytes(void);

/**
 * @brief Free the system stage, what it shows and every mask it holds.
 * @param s It; NULL does nothing.
 */
void kode_system_free(kode_system_t *s);

/**
 * @brief The system stage, to make a frame's last part of it and to hit-test it.
 * @param s It.
 * @return Its stage; NULL for a NULL one.
 */
kode_stage_t *kode_system_stage(kode_system_t *s);

/**
 * @brief Raise the critical battery notice, or take it down.
 *
 * Raised, it is built whole on the system stage, at most
 * KODE_SYSTEM_NOTICE_PASSES passes; raised while up, nothing changes.
 * Taken down, its nodes and their masks go, and the compass card under it
 * shows again; taken down while down, nothing changes. A part whose mask PSRAM
 * refuses is left out, said once in the log with the bytes asked, and the rest
 * shows; a part whose node the stage refuses is left out, said once with how
 * many.
 *
 * @param s  The system stage.
 * @param up true to raise it, false to take it down.
 * @return KODE_OK; KODE_DENIED for a NULL one; KODE_NO_RESOURCES when the
 *         stage refuses the notice's group or its sheet, with nothing of the
 *         notice left.
 */
kode_status_t kode_system_critical(kode_system_t *s, bool up);

/**
 * @brief Raise the compass card, say a new line and progress on it, or take it down.
 *
 * Raised, it is the card @p line names (kode_card_of()), with @p pct in its
 * figure and on its border. The same card again changes its figure and its
 * border alone.
 *
 * @param s    The system stage.
 * @param line The card's line, read only when @p up.
 * @param pct  The progress, per cent, up to 100; read only when @p up.
 * @param up   true to raise it or say on it, false to take it down.
 * @return KODE_OK; KODE_DENIED for a NULL system stage, or a NULL @p line with
 *         @p up; KODE_NO_RESOURCES when the stage refuses the card's group or
 *         its sheet, with nothing of the card left.
 */
kode_status_t kode_system_compass(kode_system_t *s, const char *line, uint32_t pct, bool up);

/**
 * @brief Whether the compass card is up.
 * @param s The system stage.
 * @return true while it is; false for a NULL one.
 */
bool kode_system_compass_up(const kode_system_t *s);

/**
 * @brief How many buttons the compass card has.
 * @param s The system stage.
 * @return 0, 1 or 2; 0 while it is down.
 */
uint32_t kode_system_buttons(const kode_system_t *s);

/**
 * @brief The button of the compass card that a press of BOT or TOP stands for (kode_card_key()).
 * @param s   The system stage.
 * @param top true for TOP, false for BOT.
 * @return KODE_CARD_LEFT, KODE_CARD_RIGHT, or 0 for none; 0 while the card is
 *         down or the notice covers it.
 */
uint32_t kode_system_key(const kode_system_t *s, bool top);

/**
 * @brief Whether the critical battery notice is up.
 * @param s The system stage.
 * @return true while it is; false for a NULL one.
 */
bool kode_system_notice_up(const kode_system_t *s);

#ifdef __cplusplus
}
#endif

#endif /* KODE_SYSTEM_STAGE_H_ */
