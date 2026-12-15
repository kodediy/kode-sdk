/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file fake_kui_glyph_row.c
 * @brief kui_glyph_row() with no LVGL: a row of images per glyph, as the kit's
 *        table shapes it, NULL past the last.
 *
 * The kit's table holds LVGL images, which the host build has none of. Each
 * row here is KUI_GLYPH_SIZE_COUNT pointers, one distinct byte where
 * kui_glyph_names says the glyph is drawn and NULL where it is not, so a
 * caller that picks a size from the row reads what the kit would hand it.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kui_glyph_names.h"

static const uint8_t s_images[KUI_GLYPH_COUNT][KUI_GLYPH_SIZE_COUNT]; /**< One byte per image: its address. */
static const void   *s_rows[KUI_GLYPH_COUNT][KUI_GLYPH_SIZE_COUNT];   /**< The rows, filled at the first call. */
static bool          s_filled;                                         /**< The rows are filled. */

const void *kui_glyph_row(uint32_t g)
{
    const void *row = NULL;

    if ( !s_filled )
    {
        for ( uint32_t n = 0U; n < KUI_GLYPH_COUNT; n++ )
        {
            for ( uint32_t z = 0U; z < KUI_GLYPH_SIZE_COUNT; z++ )
            {
                s_rows[n][z] = NULL;
                if ( 0U != (kui_glyph_names[n].drawn & (1U << z)) )
                {
                    s_rows[n][z] = &s_images[n][z];
                }
            }
        }
        s_filled = true;
    }
    if ( KUI_GLYPH_COUNT > g )
    {
        row = &s_rows[g][0];
    }
    return row;
}
