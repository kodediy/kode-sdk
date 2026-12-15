/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file fake_kui_notice.c
 * @brief kui_notice_glyph() with no LVGL: a distinct address, which
 *        fake_kui_text.c's kui_text_glyph() reads as its blank square.
 */
#include <stdint.h>

#include "kui_notice.h"

static const uint8_t s_glyph; /**< The glyph's address. */

const void *kui_notice_glyph(void)
{
    return &s_glyph;
}
