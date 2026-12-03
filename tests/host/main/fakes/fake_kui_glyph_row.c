/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file fake_kui_glyph_row.c
 * @brief kui_glyph_row() with no LVGL: one distinct address per glyph, NULL past the last.
 *
 * The kit's table holds LVGL images, which the host build has none of; what
 * the app's side does with a row is pass it on, so a distinct address is all
 * a case can check.
 */
#include <stddef.h>
#include <stdint.h>

#include "kui_glyph_names.h"

static const uint8_t s_rows[KUI_GLYPH_COUNT]; /**< One byte per glyph: its row's address. */

const void *kui_glyph_row(uint32_t g)
{
    const void *row = NULL;

    if ( KUI_GLYPH_COUNT > g )
    {
        row = &s_rows[g];
    }
    return row;
}
