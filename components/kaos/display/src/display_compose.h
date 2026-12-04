/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file display_compose.h
 * @brief Package-private: AO_Display's side of display_compose_run(), and its self-test row.
 */
#ifndef DISPLAY_COMPOSE_H_
#define DISPLAY_COMPOSE_H_

#include <stdbool.h>

#include "sdkconfig.h"

#include "kqp.h"

#if defined(CONFIG_KODE_COMPOSE)
/** @brief Make the queue frames wait in. Once, from AO_Display's constructor. */
void display_compose_init(void);

/**
 * @brief Take a frame's request. AO_Display's step.
 *
 * With no frame running it is taken, its passes checked, and run in steps of
 * about one pass over the glass each; while one runs, or a frame's flip waits
 * to be served, it waits its turn, and with DISPLAY_COMPOSE_WAIT_MAX waiting
 * it is refused, KODE_NO_RESOURCES. A
 * request whose asker stopped waiting is dropped unanswered. With the glass
 * asleep the frame is refused, KODE_DENIED, and nothing of it runs.
 *
 * @param q The request.
 */
void display_compose_request(DisplayComposeReqEvt const *q);

/** @brief Run the next passes of the frame running (DISPLAY_COMPOSE_MORE_SIG). AO_Display's step. */
void display_compose_more(void);

/**
 * @brief A flush was served: when it is a frame's flip, the frames that wait may begin. AO_Display's step.
 * @param f The flush, served or released by hand.
 */
void display_compose_flushed(FlushEvt const *f);
#endif

#if defined(CONFIG_KODEOS_AUTOTEST) && defined(CONFIG_KODE_COMPOSE)
/**
 * @brief The `compose` row: three kinds of pass judged by their pixels, then frames timed.
 *
 * Runs on AO_Autotest's thread and asks AO_Display as an app's renderer
 * does. Answers one `>|compose` record.
 *
 * @return true when every pass answered and every pixel read back right.
 */
bool display_compose_row(void);
#endif

#endif /* DISPLAY_COMPOSE_H_ */
