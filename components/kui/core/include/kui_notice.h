/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_notice.h
 * @brief The critical battery notice's words and glyph, worded as kodeOS's
 *        own critical card; no LVGL.
 *
 * Two notices read them: kscreen's, drawn in LVGL on the kit's sheet, and
 * kode_screen's, drawn as nodes of the system stage. Every line was measured
 * against the kit's faces to fit its place on the sheet on one line.
 */
#ifndef KUI_NOTICE_H
#define KUI_NOTICE_H

#ifdef __cplusplus
extern "C" {
#endif

#define KUI_NOTICE_CRIT_TITLE "Battery"                 /**< The card's title.               */
#define KUI_NOTICE_CRIT_SUB   "Critical"                /**< Under it, in the danger colour. */
#define KUI_NOTICE_CRIT_LINE1 "Plug in the cable"       /**< What it asks for...             */
#define KUI_NOTICE_CRIT_LINE2 "before it switches off." /**< ...and why.                     */
#define KUI_NOTICE_CRIT_NOTE  "Tap to close."           /**< How it goes without a cable.    */

/**
 * @brief The notice's glyph: the kit's power glyph at 40 px, an A8 image
 *        recoloured in the danger colour.
 *
 * Handed out as `const void *` so a caller with no LVGL can pass it to
 * kui_text_glyph(); LVGL's lv_image_set_src() takes it as it is.
 *
 * @return The image; never NULL.
 */
const void *kui_notice_glyph(void);

#ifdef __cplusplus
}
#endif

#endif /* KUI_NOTICE_H */
