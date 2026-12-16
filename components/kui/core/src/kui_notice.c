/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_notice.c
 * @brief The critical battery notice's glyph (kui_notice.h).
 */
#include "kui_notice.h"

#include "kui_glyphs.h"

const void *kui_notice_glyph(void)
{
    return &kui_glyph_power_40;
}
