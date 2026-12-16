/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file display_ask.h
 * @brief Package-private: the two sides of a blocking request of AO_Display.
 */
#ifndef DISPLAY_ASK_H_
#define DISPLAY_ASK_H_

#include <stdbool.h>
#include <stdint.h>

#include "kqp.h"

/**
 * @brief The asker's side: draw the tag of a new request.
 * @param ask The asker's state.
 * @param gen Receives the tag.
 * @return false when the semaphore could not be made: there is nothing to wait on.
 */
bool display_ask_begin(display_ask_t *ask, uint32_t *gen);

/**
 * @brief The asker's side: wait for the answer to a request that was posted.
 *
 * A request AO_Display has not taken when the time runs out is given up: it is
 * dropped unread when its turn comes. One it has taken is waited for, since
 * its work may be writing the asker's memory; if that never ends, it is
 * marked abandoned (display_ask_kept()) and the asker is told so, unless its
 * answer was written by then: that answer is returned.
 *
 * @param ask        The asker's state.
 * @param gen        The request's tag.
 * @param timeout_ms How long to wait for it to be taken and answered.
 * @param run_ms     How long to wait then for one that was taken.
 * @param what       What was asked, for the log.
 * @return The answer's status; KODE_TIMEOUT when it was given up; KODE_IO_ERROR
 *         when work that started never ended.
 */
kode_status_t display_ask_end(display_ask_t *ask, uint32_t gen, uint32_t timeout_ms, uint32_t run_ms,
                              const char *what);

/**
 * @brief AO_Display's side: take a request, so its asker cannot give it up.
 * @param ask The asker's state.
 * @param gen The request's tag.
 * @return false when its asker stopped waiting: nothing may run for it.
 */
bool display_ask_take(display_ask_t *ask, uint32_t gen);

/**
 * @brief AO_Display's side: whether the asker of a request it took is still waiting.
 *
 * Work in steps reads this between them: a request whose asker gave up on it
 * (KODE_IO_ERROR) ends with nothing more done for it.
 *
 * @param ask The asker's state.
 * @param gen The request's tag.
 * @return false once the asker gave it up.
 */
bool display_ask_kept(display_ask_t const *ask, uint32_t gen);

/**
 * @brief AO_Display's side: answer a request that was taken.
 * @param ask The asker's state.
 * @param gen The request's tag.
 * @param rc  What it came to.
 * @param out What the answer carries.
 */
void display_ask_answer(display_ask_t *ask, uint32_t gen, kode_status_t rc, uint32_t out);

#endif /* DISPLAY_ASK_H_ */
