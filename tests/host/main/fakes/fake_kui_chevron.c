/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file fake_kui_chevron.c
 * @brief kui_chevron() with no LVGL: two distinct addresses, which
 *        fake_kui_text.c's kui_text_glyph() reads as its blank square.
 */
#include <stdbool.h>
#include <stdint.h>

#include "kui_chevron.h"

static const uint8_t s_chevron[2]; /**< The left one's address, then the right one's. */

const void *kui_chevron(bool right)
{
    const void *image = &s_chevron[0];

    if ( right )
    {
        image = &s_chevron[1];
    }
    return image;
}
