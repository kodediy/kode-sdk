/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file display_ask.c
 * @brief A blocking request of AO_Display: its tag, its wait and its answer.
 */
#include "display_ask.h"

#include <stddef.h>

#include "khal_sync.h"
#include "khal_time.h"
#include "kode_log.h"

#define TAG "kaos.display"

#define ASK_TAG_RUNNING  0x80000000U  /**< Set in an asker's tag while AO_Display runs that request. */
#define ASK_TAG_MASK     0x7FFFFFFFU  /**< A tag's number: the bits under ASK_TAG_RUNNING. */

/**
 * @brief Read a tag the other thread writes.
 * @param tag The tag.
 * @return Its value.
 */
static uint32_t tag_get(uint32_t const *tag)
{
    /* cppcheck-suppress [misra-c2012-17.3,misra-config] ; GCC's __atomic builtins are the compiler's own, never declared in a header */
    return __atomic_load_n(tag, __ATOMIC_ACQUIRE);
}

/**
 * @brief Write a tag the other thread reads.
 * @param tag   The tag.
 * @param value What it becomes.
 */
static void tag_set(uint32_t *tag, uint32_t value)
{
    /* cppcheck-suppress [misra-c2012-17.3,misra-config] ; GCC's __atomic builtins are the compiler's own, never declared in a header */
    __atomic_store_n(tag, value, __ATOMIC_RELEASE);
}

/**
 * @brief Change a tag from one value to another, if it still holds the first.
 *
 * The asker and AO_Display each try this on the asker's tag when the
 * deadline falls: one to give the request up, the other to take it. Only one
 * of the two succeeds.
 *
 * @param tag  The tag.
 * @param from What it must hold.
 * @param to   What it becomes.
 * @return true when it held @p from and now holds @p to.
 */
static bool tag_swap(uint32_t *tag, uint32_t from, uint32_t to)
{
    uint32_t expected = from;

    /* cppcheck-suppress [misra-c2012-17.3,misra-config] ; GCC's __atomic builtins are the compiler's own, never declared in a header */
    return __atomic_compare_exchange_n(tag, &expected, to, false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

/**
 * @brief The tag after @p tag, never one with ASK_TAG_RUNNING set.
 * @param tag A tag, marked or not.
 * @return The next number.
 */
static uint32_t tag_next(uint32_t tag)
{
    return ((tag & ASK_TAG_MASK) + 1U) & ASK_TAG_MASK;
}

/**
 * @brief Wait for the answer to tag @p gen, and for no other.
 *
 * Only work that outlived its asker (KODE_IO_ERROR) leaves a signal owed: it
 * wakes the next wait, which finds a foreign tag and goes on for what is left
 * of its own time. A request given up before AO_Display took it is never
 * answered.
 *
 * @param ask        The asker's state.
 * @param gen        The tag.
 * @param timeout_ms How long to wait in all.
 * @return true once AO_Display answered @p gen; false when the time ran out.
 */
static bool ask_await(display_ask_t *ask, uint32_t gen, uint32_t timeout_ms)
{
    uint32_t const start = khal_time_ms();
    uint32_t       left  = timeout_ms;
    bool           mine  = false;

    while ( !mine && khal_sem_wait_timeout(ask->done, left) )
    {
        uint32_t const spent = khal_time_ms() - start;

        if ( tag_get(&ask->ack) == gen )
        {
            mine = true;
        }
        else if ( timeout_ms <= spent )
        {
            left = 0U;
        }
        else
        {
            left = timeout_ms - spent;
        }
    }
    return mine;
}

bool display_ask_begin(display_ask_t *ask, uint32_t *gen)
{
    bool made = false;

    if ( NULL == ask->done )
    {
        ask->done = khal_sem_create();
    }
    if ( NULL != ask->done )
    {
        *gen = tag_next(tag_get(&ask->gen));
        tag_set(&ask->gen, *gen);
        made = true;
    }
    return made;
}

kode_status_t display_ask_end(display_ask_t *ask, uint32_t gen, uint32_t timeout_ms, uint32_t run_ms,
                              const char *what)
{
    kode_status_t rc       = KODE_TIMEOUT;
    bool          answered = ask_await(ask, gen, timeout_ms);

    if ( !answered )
    {
        if ( tag_swap(&ask->gen, gen, tag_next(gen)) )
        {
            /* Given up before AO_Display took it: when the request reaches
             * it, it is dropped unread, and nothing ever runs for it. */
            KLOG_W(TAG, "%s: AO_Display did not answer within %u ms", what, (unsigned)timeout_ms);
        }
        else
        {
            /* AO_Display has taken it: the hardware is writing the asker's
             * memory now. Returning here would let the asker free it under
             * the write, so the work is waited for. */
            answered = ask_await(ask, gen, run_ms);
            if ( !answered )
            {
                /* Marked, so work in steps does nothing more for it. Work
                 * that ended just before the mark has answered already:
                 * that answer is the request's, and its signal is taken if
                 * it came. */
                (void)tag_swap(&ask->gen, gen | ASK_TAG_RUNNING, tag_next(gen));
                if ( tag_get(&ask->ack) == gen )
                {
                    (void)khal_sem_wait_timeout(ask->done, 0U);
                    answered = true;
                }
                else
                {
                    KLOG_E(TAG, "%s: it did not end in %u ms; it may still be writing its destination",
                           what, (unsigned)run_ms);
                    rc = KODE_IO_ERROR;
                }
            }
        }
    }
    if ( answered )
    {
        rc = (kode_status_t)ask->rc;
    }
    return rc;
}

bool display_ask_take(display_ask_t *ask, uint32_t gen)
{
    /* Taken, or already given up: the asker tries the same tag the other
     * way when its time runs out, and only one of the two changes it. */
    return tag_swap(&ask->gen, gen, gen | ASK_TAG_RUNNING);
}

bool display_ask_kept(display_ask_t const *ask, uint32_t gen)
{
    return tag_get(&ask->gen) == (gen | ASK_TAG_RUNNING);
}

void display_ask_answer(display_ask_t *ask, uint32_t gen, kode_status_t rc, uint32_t out)
{
    ask->out = out;
    ask->rc  = (uint32_t)rc;
    /* The tag before the semaphore, whose release orders both writes
     * before the asker's read on the other core. */
    tag_set(&ask->ack, gen);
    khal_sem_signal(ask->done);
}
