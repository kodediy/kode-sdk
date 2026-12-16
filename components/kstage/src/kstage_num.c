/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_num.c
 * @brief The stage's own float check.
 */
#include "kstage_num.h"

#include <math.h>

bool kstage_is_number(float v)
{
    return 0 != isfinite(v);
}
