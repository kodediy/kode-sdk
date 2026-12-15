/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_system_stage.h
 * @brief The system stage: what the system shows over an app's screen,
 *        drawn as nodes with no LVGL. Private to kode_screen.
 *
 * The system stage is a stage of the glass's size, the last part of a frame
 * (kode_stage_frame()), so it paints no background and lies over the app's
 * stage and the widgets'. It is the stage of the compass page's widget stage
 * (kode_wstage.h), and holds two things.
 *
 * The compass page is what the widget stage draws of a screen of few widgets
 * (KODE_LOOK_FEW) titled KODE_SYSTEM_COMPASS_TITLE: a line, and a value of
 * the progress with KODE_SYSTEM_COMPASS_UNIT; no background of its own. The
 * line is painted in KODE_SYSTEM_COMPASS_RGB, the colour the kit gives a
 * line, so a number in it is drawn in the line's own mask and the page asks
 * at most KODE_SYSTEM_COMPASS_PASSES passes. While it is down the widget
 * stage keeps its column, two groups that draw nothing. While
 * kode_system_compass_up(), whoever feeds the touch gives the page every
 * landing and leaves the widgets' part out of the frame: the page's nodes do
 * not take each landing themselves.
 *
 * The critical battery notice is a group of the kit's sheet, a black
 * rectangle the glass's size with the glass's corners, the header's dark
 * disc, the power glyph in the danger colour on it and five lines, each at
 * the place, in the face and the colour kui_sheet_create() gives that part
 * of the sheet, worded as kui_notice.h says. Every node of the notice takes
 * a touch, so the notice takes every landing, and stands on
 * KODE_SYSTEM_NOTICE_LAYER, in front of every other node of the stage: up
 * with the compass page, it covers it.
 *
 * A text's mask of the notice is a PSRAM block the system stage holds and
 * its label names by reference; the glyph's is the engine's shared copy
 * (kode_stage_glyph()). A text whose mask PSRAM refuses is left out and the
 * rest of the notice shows, said once in the log with the bytes asked; the
 * disc, the glyph or a text whose node the stage refuses is left out
 * likewise, said once with how many. No call may come between a frame that
 * names the system stage and its answer, as for every stage (kode_stage.h),
 * so a mask is freed with its label and no frame can still name it.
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

#define KODE_SYSTEM_PASSES_MOST    12U /**< The notice's and the compass page's passes together. */
#define KODE_SYSTEM_NOTICE_PASSES   8U /**< The notice's passes: the sheet, the disc, the glyph and five lines. */
#define KODE_SYSTEM_COMPASS_PASSES  4U /**< The compass page's passes: the title, the line, the number and the unit. */

#define KODE_SYSTEM_NOTICE_LAYER INT32_MAX /**< The notice's layer: in front of every other node of the stage. */

_Static_assert((KODE_SYSTEM_NOTICE_PASSES + KODE_SYSTEM_COMPASS_PASSES) <= KODE_SYSTEM_PASSES_MOST,
               "the notice and the compass page fit the system stage's passes together");

#define KODE_SYSTEM_COMPASS_TITLE "Compass"              /**< The compass page's title. */
#define KODE_SYSTEM_COMPASS_UNIT  "%"                    /**< The unit of its progress. */
#define KODE_SYSTEM_COMPASS_RGB   KUI_PALETTE_LIGHT_GREY /**< Its line: KUI_COLOR_TEXT_ON_BG, a line's colour on the page. */

/* The notice's places, read by hand from kui_sheet_create(): each names the sheet's part. */
#define KODE_SYSTEM_SHEET_RADIUS ((float)KBSP_LCD_CORNER_R_PX) /**< `card`: its corners are the glass's. */
#define KODE_SYSTEM_SHEET_RGB    KUI_PALETTE_PAGE              /**< `card`: KUI_COLOR_SHEET, the page itself. */
#define KODE_SYSTEM_DISC_X       32                            /**< `hdr_disc`'s left edge: `hdr_img` is centred in it. */
#define KODE_SYSTEM_DISC_Y       56                            /**< `hdr_disc`'s top edge. */
#define KODE_SYSTEM_DISC_SIDE    KUI_HDR_DISC                  /**< `hdr_disc`'s side. */
#define KODE_SYSTEM_DISC_RADIUS  ((float)KBSP_LCD_CORNER_R_PX) /**< `hdr_disc`: KUI_RADIUS_GLASS, a circle at its side. */
#define KODE_SYSTEM_DISC_RGB     KUI_PALETTE_ROW_DARK          /**< `hdr_disc`: KUI_COLOR_SURFACE, a row at rest. */
#define KODE_SYSTEM_HDR_X        160                           /**< `hdr_title`'s and `hdr_sub`'s left edge. */
#define KODE_SYSTEM_HDR_W        218                           /**< `hdr_title`'s and `hdr_sub`'s width. */
#define KODE_SYSTEM_TITLE_Y      80                            /**< `hdr_title`'s top edge. */
#define KODE_SYSTEM_TITLE_H      35                            /**< `hdr_title`'s height: one line. */
#define KODE_SYSTEM_SUB_Y        121                           /**< `hdr_sub`'s top edge. */
#define KODE_SYSTEM_SUB_H        22                            /**< `hdr_sub`'s height: one line. */
#define KODE_SYSTEM_LINE_X       32                            /**< `line1`'s, `line2`'s and `note`'s left edge. */
#define KODE_SYSTEM_LINE_W       KUI_PILL_W                    /**< `line1`'s, `line2`'s and `note`'s width. */
#define KODE_SYSTEM_LINE1_Y      188                           /**< `line1`'s top edge. */
#define KODE_SYSTEM_LINE2_Y      218                           /**< `line2`'s top edge. */
#define KODE_SYSTEM_NOTE_Y       262                           /**< `note`'s top edge. */

/* The notice's colours, 0xRRGGBB, as the sheet's styles and kscreen's notice give them. */
#define KODE_SYSTEM_DANGER_RGB KUI_PALETTE_DANGER_RED  /**< The glyph and `hdr_sub`: KUI_COLOR_DANGER. */
#define KODE_SYSTEM_TEXT_RGB   KUI_PALETTE_LIGHT_GREY  /**< `hdr_title`, `line1`, `line2`: KUI_COLOR_TEXT_ON_BG. */
#define KODE_SYSTEM_MUTED_RGB  KUI_PALETTE_MEDIUM_GREY /**< `note`: KUI_COLOR_TEXT_MUTED. */

/** @brief The system stage and what it shows. */
typedef struct kode_system kode_system_t;

/**
 * @brief Make the system stage: of the glass's size, empty.
 * @param e The engine its stage and the glyph's copy belong to.
 * @return It, a PSRAM block; NULL for a NULL engine or no PSRAM.
 */
kode_system_t *kode_system_create(kode_stages_t *e);

/**
 * @brief The bytes kode_system_create() asks of PSRAM for its own block; its
 *        widget stage and that stage's nodes ask more.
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
 * Taken down, its nodes and its texts' masks go; taken down while down,
 * nothing changes. A text whose mask PSRAM refuses is left out, said once in
 * the log with the bytes asked, and the rest shows; the disc, the glyph and
 * a text whose node the stage refuses are left out, said once with how many.
 *
 * @param s  The system stage.
 * @param up true to raise it, false to take it down.
 * @return KODE_OK; KODE_DENIED for a NULL one; KODE_NO_RESOURCES when the
 *         stage refuses the notice's group or its sheet, with nothing of the
 *         notice left.
 */
kode_status_t kode_system_critical(kode_system_t *s, bool up);

/**
 * @brief Raise the compass page, say a new line and progress on it, or take it down.
 *
 * Raised, it says @p line, cut to KODE_SCREEN_TEXT_MAX bytes, and @p pct
 * with KODE_SYSTEM_COMPASS_UNIT; a label the stage or PSRAM refuses is left
 * out, said in the log by the widget stage (kode_wstage.h). Taken down, its
 * nodes and masks go; taken down while down, nothing changes. Up while the
 * notice is, it lies behind it.
 *
 * @param s    The system stage.
 * @param line What it asks, read only when @p up; "" is an empty line: a
 *             caller for which "" takes the page down passes @p up false.
 * @param pct  The progress, per cent; read only when @p up.
 * @param up   true to raise it or say on it, false to take it down.
 * @return KODE_OK; KODE_DENIED for a NULL system stage, or a NULL @p line with @p up.
 */
kode_status_t kode_system_compass(kode_system_t *s, const char *line, uint32_t pct, bool up);

/**
 * @brief Whether the compass page is up.
 * @param s The system stage.
 * @return true while it is; false for a NULL one.
 */
bool kode_system_compass_up(const kode_system_t *s);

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
