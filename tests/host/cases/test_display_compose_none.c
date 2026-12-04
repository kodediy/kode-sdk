/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_display_compose_none.c
 * @brief The compose call of an image built without CONFIG_KODE_COMPOSE: it refuses, and says why.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kaos.h"
#include "kdrv_compose_frame.h"

/* This binary is built with the option on, so display_compose_none.c is
 * compiled beside the real call under another name (main/CMakeLists.txt). */
kode_status_t display_compose_run_none(display_ask_t *ask, kdrv_compose_frame_t *frame,
                                       uint32_t timeout_ms);

/** @brief Whether a log line holds @p what. */
static bool logged(const char *what)
{
    bool seen = false;

    for ( unsigned i = 0U; (fake_klog_count() > i) && !seen; ++i )
    {
        const char * const l = fake_klog_line(i);

        seen = (NULL != l) && (strstr(l, what) != NULL);
    }
    return seen;
}

TEST_CASE("without the option a compose frame is refused at once, and the log says it is not built",
          "[display_compose_none]")
{
    static display_ask_t        ask;
    static kdrv_compose_frame_t frame;
    unsigned const              created = fake_sem_creates();

    (void)memset(&frame, 0, sizeof(frame));
    frame.us = 7U;
    fake_klog_reset();

    TEST_ASSERT_EQUAL(KODE_DENIED, display_compose_run_none(&ask, &frame, 500U));
    TEST_ASSERT_TRUE(logged("compose not built (CONFIG_KODE_COMPOSE)"));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(7U, frame.us, "nothing is answered");
    TEST_ASSERT_NULL_MESSAGE(ask.done, "nothing is taken to wait on");
    TEST_ASSERT_EQUAL_UINT(created, fake_sem_creates());
}
