/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file display_compose_none.c
 * @brief display_compose_run() in a build without CONFIG_KODE_COMPOSE.
 */
#include "kaos.h"

#include "kode_log.h"

#define TAG "kaos.display"

kode_status_t display_compose_run(display_ask_t *ask, struct kdrv_compose_frame *frame,
                                  uint32_t timeout_ms)
{
    (void)ask;
    (void)frame;
    (void)timeout_ms;
    KLOG_W(TAG, "compose not built (CONFIG_KODE_COMPOSE): the frame is refused");
    return KODE_DENIED;
}
