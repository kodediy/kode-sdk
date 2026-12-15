/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_chevron.c
 * @brief A stepping list's chevrons (kui_chevron.h).
 */
#include "kui_chevron.h"

#include "kui_glyphs.h"

const void *kui_chevron(bool right)
{
    const void *image = &kui_glyph_chev_l_30;

    if ( right )
    {
        image = &kui_glyph_chev_r_30;
    }
    return image;
}
