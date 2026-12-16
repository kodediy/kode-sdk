/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_fit.c
 * @brief The fit of a stage on the glass, and a glass pixel brought back to
 *        the stage.
 */
#include "kstage_fit.h"

#include <stddef.h>

#include "kstage_node.h"
#include "kstage_num.h"

#define FIT_SIDES 2U /**< A picture is centred: the room left over is shared by its two sides. */

_Static_assert(((uint64_t)KSTAGE_SIDE_MAX * KSTAGE_FIT_ONE * KSTAGE_SIDE_MAX) < (uint64_t)UINT32_MAX,
               "a fit's products, a side times a scale of up to a side's sixteenths, stay in a uint32_t");

/**
 * @brief Whether a side is one kstage_fit() takes.
 * @param v The side in pixels.
 * @return true for 1 to KSTAGE_SIDE_MAX.
 */
static bool fit_side_ok(uint32_t v)
{
    return (0U != v) && (KSTAGE_SIDE_MAX >= v);
}

kode_status_t kstage_fit(uint32_t stage_w, uint32_t stage_h, uint32_t glass_w, uint32_t glass_h,
                         kstage_fit_t *fit)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != fit) && fit_side_ok(stage_w) && fit_side_ok(stage_h) && fit_side_ok(glass_w) &&
         fit_side_ok(glass_h) )
    {
        uint32_t       k     = (glass_w * KSTAGE_FIT_ONE) / stage_w;
        uint32_t const k_row = (glass_h * KSTAGE_FIT_ONE) / stage_h;

        if ( k_row < k )
        {
            k = k_row;
        }
        if ( 0U != k )
        {
            fit->scale = k;
            fit->w     = (stage_w * k) / KSTAGE_FIT_ONE;
            fit->h     = (stage_h * k) / KSTAGE_FIT_ONE;
            uint32_t const room_x = (glass_w - fit->w) / FIT_SIDES;
            uint32_t const room_y = (glass_h - fit->h) / FIT_SIDES;

            fit->x = (int32_t)room_x;
            fit->y = (int32_t)room_y;
            st     = KODE_OK;
        }
    }
    return st;
}

bool kstage_to_stage(const kstage_fit_t *fit, int32_t glass_x, int32_t glass_y, float *x, float *y)
{
    bool on = false;

    if ( (NULL != fit) && (NULL != x) && (NULL != y) && (0U != fit->scale) )
    {
        int64_t const dx = (int64_t)glass_x - fit->x;
        int64_t const dy = (int64_t)glass_y - fit->y;

        if ( (0 <= dx) && (dx < (int64_t)fit->w) && (0 <= dy) && (dy < (int64_t)fit->h) )
        {
            float const per = (float)KSTAGE_FIT_ONE / (float)fit->scale;

            *x = ((float)dx + KSTAGE_HALF) * per;
            *y = ((float)dy + KSTAGE_HALF) * per;
            on = true;
        }
    }
    return on;
}
