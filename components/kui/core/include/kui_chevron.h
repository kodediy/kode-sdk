/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_chevron.h
 * @brief The chevrons a stepping list's row shows at its ends; no LVGL.
 *
 * kode_screen's LVGL page sets them on its images itself; its widget stage,
 * which has no LVGL, reads them here.
 */
#ifndef KUI_CHEVRON_H
#define KUI_CHEVRON_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief A chevron at 30 px, an A8 image recoloured in the row's ink.
 *
 * Handed out as `const void *` so a caller with no LVGL can pass it to
 * kui_text_glyph(); LVGL's lv_image_set_src() takes it as it is.
 *
 * @param right true for the one pointing right (kui_glyph_chev_r_30), false
 *              for the one pointing left (kui_glyph_chev_l_30).
 * @return The image; never NULL.
 */
const void *kui_chevron(bool right);

#ifdef __cplusplus
}
#endif

#endif /* KUI_CHEVRON_H */
