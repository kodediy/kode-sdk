/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_internal.h
 * @brief Not part of the API: the seam between the standard layer and kode_screen, its only users.
 */
#ifndef KODE_INTERNAL_H_
#define KODE_INTERNAL_H_

#ifndef KODE_INTERNAL_ALLOWED
#error "kode_internal.h is private to kode and kode_screen: an app uses kode.h"
#endif

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "kdrv_qmc5883p.h"
#include "kode.h"
#include "kqp.h"

/** @brief Blocks a screen request leaves in its event pool for the owners. */
#define KODE_SCREEN_POOL_MARGIN 8U

/** @brief The screen's half of the standard layer's Active Object; an app that never draws links none of it. */
typedef struct {
    bool (*prepare)(void);         /**< In the first screen call's task: take the memory; false with the error set when none. */
    void (*attach)(QActive *ao);   /**< On the Active Object's thread, once, when the table is taken.      */
    bool (*event)(QEvt const *e);  /**< The panel's, the touch's and the screen's signals; true if handled. */
} kode_screen_ops_t;

/**
 * @brief Bring the layer up and hand its Active Object the screen's table, once.
 * @param ops The table; it must outlive the program.
 * @return true when posted; false with the task's error set.
 */
bool kode_standard_ao_screen_attach(const kode_screen_ops_t *ops);

/**
 * @brief Post one screen request, keeping room in the queue for what the owners publish.
 * @param e A KODE_SCREEN_REQ_SIG event from Q_NEW_X(); recycled when refused.
 * @return true when queued; false when the queue is too full.
 */
bool kode_standard_ao_screen_post(QEvt const *e);

/**
 * @brief The first thing every kode.h call does: refuse an interrupt, a call
 *        before the scheduler runs and an Active Object, else bring the
 *        system up, clear the task's error and keep @p name for its log.
 *
 * The text kode_error() gave before stays whole, so the call can read it as
 * one of its arguments; a failure of the call writes over it.
 *
 * @param name The public name of the call: the name a refusal and a logged
 *             error carry; a text that lives as long as the program.
 * @return true when the call may go on; false when it must return its failure value.
 */
bool kode_enter(const char *name);

/** @brief Error texts the log remembers having said since boot. */
#define KODE_ERR_SAID_MAX 32U

/** @brief The texts said since boot, by hash; a host case clears it. */
typedef struct {
    _Atomic uint32_t hash[KODE_ERR_SAID_MAX];  /**< A text's hash, or 0 for a free entry. */
    atomic_bool      full_said;                /**< The line that says no more are logged is out. */
} kode_err_said_t;

/** @brief The one table of texts said, shared by every task. */
extern kode_err_said_t kode_err_said;

/**
 * @brief Keep @p fmt, formatted, as the calling task's last error, at most
 *        KODE_ERROR_MAX bytes; a longer text is cut and ends in an ellipsis.
 *
 * The first time a text is set since boot it is also a warning in the log,
 * `<call>: <text>` with the name kode_enter() last took in the task, or the
 * text alone when it names that call already. A task that never entered a
 * call, a worker of the SDK's own, writes nothing: its owner says why. The
 * same text again, from any task, writes nothing. Once KODE_ERR_SAID_MAX
 * texts are said, one line says that no more are, and the log hears nothing
 * else. The log takes no lock and allocates nothing.
 *
 * For a mistake or a fault. An ordinary outcome takes kode_err_quiet().
 *
 * @param fmt printf-style format.
 */
void kode_err_set(const char *fmt, ...) KODE_PRINTF_FORMAT(1, 2);

/**
 * @brief Keep @p fmt as the calling task's last error, as kode_err_set() does,
 *        and write nothing to the log.
 *
 * For an ordinary outcome that is no mistake and no fault: a wait that timed
 * out, nothing there yet, a question answered no; and for a better text that
 * replaces an error already said.
 *
 * @param fmt printf-style format.
 */
void kode_err_quiet(const char *fmt, ...) KODE_PRINTF_FORMAT(1, 2);

/**
 * @brief Call @p attempt at once, then every KODE_RETRY_STEP_MS, until it answers
 *        true or @p bound_ms has passed.
 * @param attempt  One try; true ends the loop. NULL gives up.
 * @param ctx      Handed to @p attempt.
 * @param bound_ms How long to keep trying, in ms: 0 is one try, KODE_FOREVER never gives up.
 * @return true when an attempt answered true; false when the bound passed.
 */
bool kode_retry(bool (*attempt)(void *ctx), void *ctx, uint32_t bound_ms);

/**
 * @brief Read a whole file into a block the caller frees with khal_free(); the
 *        task's earlier file results stay valid.
 * @param name  The public call that reads: the name its errors carry.
 * @param path  "sd/..." or "flash/...".
 * @param block Out: the bytes, a NUL after the last; NULL for an empty file.
 * @param len   Out: the bytes in the file.
 * @return true on success; false with the task's error set.
 */
bool kode_file_read_owned(const char *name, const char *path, uint8_t **block, uint32_t *len);

/**
 * @brief One raw magnetometer reading: the part's axes, mG, no calibration.
 * @param name The public call that reads: the name its errors carry.
 * @param mg   Out: the field.
 * @return true when @p mg is filled; false with the task's error set.
 */
bool kode_mag_raw_read(const char *name, int32_t mg[KDRV_QMC5883P_AXES]);

/**
 * @brief Store the magnetometer's calibration, or clear it.
 * @param name The public call that stores: the name its errors carry.
 * @param corr The calibration; NULL clears it.
 * @return true when stored; false with the task's error set.
 */
bool kode_mag_cal_store(const char *name, const kdrv_qmc5883p_cal_t *corr);

/**
 * @brief @p c with an ASCII capital turned into its lower-case letter.
 * @param c Any character.
 * @return The lower-case letter for 'A' to 'Z'; @p c unchanged for the rest.
 */
char kode_ascii_lower(char c);

/**
 * @brief Whether @p name spells @p word, ignoring ASCII case on both: no trimming, no locale.
 * @param name What the caller typed.
 * @param word The name to match, such as a kode.h constant.
 * @return true when the two are the same text apart from case.
 */
bool kode_name_is(const char *name, const char *word);

/**
 * @brief Queue a node's signal for the listeners, as kode_event_push() queues
 *        an event: the event's listeners hear it, then the listener connected
 *        to that signal of the node (kode_node_connection()).
 *
 * Callable from any task, the Active Object's included. Does nothing before
 * the layer is up.
 *
 * @param name  The signal's event: KODE_EVENT_NODE_PRESSED...
 * @param node  The node that sends it; not 0.
 * @param value The signal's number; 0 for none.
 * @return true when queued; false when the layer is not up or the queue is full.
 */
bool kode_event_push_node(const char *name, uint32_t node, int32_t value);

/**
 * @brief Queue a stage node's KODE_EVENT_NODE_TOUCHED with the landing's
 *        point, as kode_event_push_node() queues a signal: the event's x and
 *        y carry the point, the value is 0.
 *
 * Callable from any task. Does nothing before the layer is up.
 *
 * @param node The node the finger landed on; not 0.
 * @param x    The landing's x, in glass pixels, as the touch sample has it.
 * @param y    The landing's y, in glass pixels.
 * @return true when queued; false when the layer is not up or the queue is full.
 */
bool kode_event_push_touched(uint32_t node, int16_t x, int16_t y);

/**
 * @brief The listener connected to @p name of @p node, if the node still has one.
 *
 * Defined by kode_screen; called by the listener task for each node's event,
 * after the event's listeners, without the events' lock. Looks at the time
 * of the delivery, under a lock no screen request holds, so a node removed,
 * or whose screen was removed, since the event was queued answers NULL. A
 * node's event comes only from kode_screen, so the call never reaches a
 * missing definition.
 *
 * @param node The node, as the event carries it.
 * @param name The event's name, in lower case.
 * @return The listener; NULL for none.
 */
kode_listener_t kode_node_connection(uint32_t node, const char *name);

/* ---- The buttons under what the system shows ---- */

#define KODE_BUTTONS_COMPASS 1U /**< The compass card is up. */
#define KODE_BUTTONS_NOTICE  2U /**< The critical battery notice is up. */

/**
 * @brief Keep the buttons from the app while the system shows something over
 *        it, or give them back.
 *
 * While anyone holds them, kode_button_is_pressed() and kode_button_read_all()
 * answer false, the presses count for nobody and no press is sent as an event.
 * Once given back, the presses made meanwhile are gone, and a button still
 * down reads up until it is let go. Giving back what is not held changes
 * nothing.
 *
 * Called on the standard layer's Active Object alone, which also sends the
 * button events: a press and the change of hands keep their order.
 *
 * @param who  KODE_BUTTONS_COMPASS or KODE_BUTTONS_NOTICE.
 * @param held true to hold them, false to give them back.
 */
void kode_buttons_hold(uint32_t who, bool held);

#endif /* KODE_INTERNAL_H_ */
