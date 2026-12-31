/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_notice.h
 * @brief The critical battery notice's words and glyph, worded as kodeOS's
 *        own critical card; no LVGL.
 *
 * Two notices read the words: kscreen's, drawn in LVGL, and kode_screen's, drawn
 * as nodes of the system stage. Each line fits one line of the glass in the
 * kit's faces.
 */
#ifndef KUI_NOTICE_H
#define KUI_NOTICE_H

#ifdef __cplusplus
extern "C" {
#endif

#define KUI_NOTICE_CRIT_TITLE "Battery low"        /**< The card's title.                 */
#define KUI_NOTICE_CRIT_LINE1 "Plug in the cable." /**< What it asks for.                 */
#define KUI_NOTICE_CRIT_OK    "OK"                 /**< Its one button, with no cable.    */

/**
 * @brief A glyph for a notice of the app's own: the kit's power glyph at 40 px,
 *        an A8 image to recolour.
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
