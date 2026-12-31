/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file raster_support.h
 * @brief A canvas's pixels read back as one number, for the cases that compare them.
 */
#ifndef RASTER_SUPPORT_H
#define RASTER_SUPPORT_H

#include <stdint.h>

#include "kode_screen_priv.h"

/** @brief A canvas pixel as 0xRRGGBB. */
static inline uint32_t px_rgb(kode_raster_px_t px)
{
    return ((uint32_t)px.r << 16U) | ((uint32_t)px.g << 8U) | (uint32_t)px.b;
}

#endif /* RASTER_SUPPORT_H */
