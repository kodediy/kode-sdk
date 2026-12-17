/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_entry.c
 * @brief kode_enter(), kode_err_set(), kode_err_quiet(), kode_error(), kode_retry(), the shared
 *        name comparison and the log of errors.
 */
#include "kode_entry.h"

/* cppcheck-suppress misra-c2012-17.1 ; a printf-style error text needs a variable argument list, bounded by vsnprintf() */
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "kode.h"
#include "kode_file.h"
#include "kode_http.h"
#include "kode_log.h"
#include "kode_tag.h"
#include "kode_task.h"
#include "kode_sys.h"
#include "kode_sys_internal.h"
#include "khal_sync.h"
#include "khal_system.h"
#include "khal_utf8.h"
#include "kqp.h"
#include "kaos.h"

/* The three modules that keep state per task, named weakly (KAOS_WEAK,
 * kaos.h): a module the app never called made no state, and freeing it must
 * not link the module - with it, its owner. A state that exists names its
 * module linked. */
KAOS_WEAK void kode_file_state_free(struct kode_file_state *s);
KAOS_WEAK void kode_http_state_free(struct kode_http_state *s);
KAOS_WEAK void kode_tag_state_free(struct kode_tag_state *s);

#define TAG "kode"

/** @brief The ellipsis a cut text ends in, as UTF-8. */
#define KODE_ELLIPSIS "\xE2\x80\xA6"

/** @brief Bytes of KODE_ELLIPSIS. */
#define KODE_ELLIPSIS_LEN 3U

/** @brief The distance between an ASCII capital and its lower-case letter. */
#define KODE_ASCII_CASE_GAP ('a' - 'A')

/** @brief What the rescue path gets the first time an interrupt calls kode.h. */
#define KODE_ISR_REFUSED_LINE "kodeOS: a kode.h call from an interrupt was refused; kode.h is for tasks\r\n"

/** @brief What the rescue path gets the first time a call comes before the scheduler runs. */
#define KODE_EARLY_REFUSED_LINE "kodeOS: a kode.h call before the scheduler runs was refused; a global's " \
                                "initialiser or a constructor is too early: make it from setup() or app_main()\r\n"

/** @brief What kode_error() answers when the task has no text. */
static const char s_no_error[] = "";

/** @brief A free entry of the table of texts said. */
#define KODE_SAID_FREE 0U

/** @brief The hash a text whose hash is KODE_SAID_FREE takes instead. */
#define KODE_SAID_FREE_STANDIN 1U

/** @brief FNV-1a's 32-bit offset basis: the hash of no text. */
#define KODE_FNV_OFFSET 2166136261U

/** @brief FNV-1a's 32-bit prime. */
#define KODE_FNV_PRIME 16777619U

/* cppcheck-suppress misra-c2012-8.7 ; external so a host case can clear it, as kode_sys_init_once is */
kode_err_said_t kode_err_said;

/**
 * @brief Free a task's state when the task ends.
 *
 * Runs in the task that deletes this one or in the idle task (the slot's free
 * function), so it takes no lock, waits for nothing and logs nothing. It does
 * not touch the list of waiting tasks: a task is never deleted while it waits
 * inside a call, and kode.h says so.
 *
 * @param p The task's kode_task_t.
 */
static void kode_task_free(void *p)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the slot holds the kode_task_t kode_task_ensure() put there */
    kode_task_t *const task = (kode_task_t *)p;

    if ( NULL != task )
    {
        if ( NULL != task->file )
        {
            kode_file_state_free(task->file);
        }
        if ( NULL != task->http )
        {
            kode_http_state_free(task->http);
        }
        khal_free(task->setting);
        if ( NULL != task->tag )
        {
            kode_tag_state_free(task->tag);
        }
        khal_sem_delete(task->wait_sem);
        khal_free(task);
    }
}

/* Before the scheduler runs there is no task, and so no slot to read or
 * write: the task's state is NULL, and every caller already treats NULL as
 * no state. */

kode_task_t *kode_task_get(void)
{
    kode_task_t *task = NULL;

    if ( khal_scheduler_started() )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the slot holds the kode_task_t kode_task_ensure() put there */
        task = (kode_task_t *)khal_task_slot_get();
    }
    return task;
}

kode_task_t *kode_task_ensure(void)
{
    kode_task_t *task = kode_task_get();

    if ( (NULL == task) && khal_scheduler_started() )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a kode_task_t */
        task = (kode_task_t *)khal_alloc_psram(sizeof(void *), sizeof(*task));
        if ( NULL != task )
        {
            (void)memset(task, 0, sizeof(*task));
            khal_task_slot_set_owned(task, &kode_task_free);
        }
    }
    return task;
}

const char *kode_error(void)
{
    /** @brief What kode_error() answers before the scheduler runs, when there is no task. */
    static const char s_early_error[] =
        "a kode.h call before the scheduler runs was refused; make it from setup() or app_main()";
    const kode_task_t *const task = kode_task_get();
    const char              *text = s_no_error;

    if ( !khal_scheduler_started() )
    {
        text = s_early_error;
    }
    else if ( (NULL != task) && task->failed )
    {
        text = task->error;
    }
    else
    {
        /* No failure to tell. */
    }
    return text;
}

/**
 * @brief Cut @p buf, which holds a text longer than it can, to end in "…".
 *
 * The cut never leaves half a UTF-8 character before the ellipsis.
 *
 * @param buf A buffer of KODE_ERROR_MAX bytes, full.
 */
static void error_cut(char *buf)
{
    const size_t at = khal_utf8_fit(buf, KODE_ERROR_MAX - 1U - KODE_ELLIPSIS_LEN);

    (void)memcpy(&buf[at], KODE_ELLIPSIS, KODE_ELLIPSIS_LEN);
    buf[at + KODE_ELLIPSIS_LEN] = '\0';
}

/**
 * @brief Format @p fmt into the calling task's error, as its last failure.
 * @param fmt printf-style format.
 * @param ap  Its arguments.
 * @return The task, its error set; NULL when there is no task state to keep it in.
 */
/* cppcheck-suppress misra-c2012-17.1 ; the list is handed straight to vsnprintf() */
static kode_task_t *err_keep(const char *fmt, va_list ap)
{
    kode_task_t *const task = kode_task_ensure();

    if ( NULL != task )
    {
        char *const   buf = task->error;
        const int32_t n   = (int32_t)vsnprintf(buf, KODE_ERROR_MAX, fmt, ap);

        task->failed = true;
        if ( 0 > n )
        {
            buf[0] = '\0';
        }
        else if ( (size_t)n >= KODE_ERROR_MAX )
        {
            error_cut(buf);
        }
        else
        {
            /* It fit whole. */
        }
    }
    return task;
}

/**
 * @brief The FNV-1a hash of @p text, never KODE_SAID_FREE.
 * @param text A NUL-terminated text.
 * @return Its hash.
 */
static uint32_t said_hash(const char *text)
{
    uint32_t h = KODE_FNV_OFFSET;

    for ( size_t i = 0U; '\0' != text[i]; i++ )
    {
        h ^= (uint32_t)(uint8_t)text[i];
        h *= KODE_FNV_PRIME;
    }
    if ( KODE_SAID_FREE == h )
    {
        h = KODE_SAID_FREE_STANDIN;
    }
    return h;
}

/**
 * @brief Whether @p text is said for the first time since boot; it is
 *        remembered then. A full table says so once, and no text is first after.
 *
 * Entries are taken in order and never freed, so a text is found before any
 * free entry: two tasks with one new text race for the same entry, and the
 * loser reads the winner's hash there.
 *
 * @param text The error.
 * @return true when the caller is to say it.
 */
static bool said_first(const char *text)
{
    const uint32_t h     = said_hash(text);
    bool           first = false;
    bool           known = false;

    for ( uint32_t i = 0U; (!first) && (!known) && (KODE_ERR_SAID_MAX > i); i++ )
    {
        /* cppcheck-suppress misra-c2012-17.3 ; <stdatomic.h>'s generic: the compiler sees it declared, cppcheck does not */
        uint32_t seen = atomic_load(&kode_err_said.hash[i]);

        if ( KODE_SAID_FREE == seen )
        {
            /* cppcheck-suppress misra-c2012-17.3 ; <stdatomic.h>'s generic, as above */
            first = atomic_compare_exchange_strong(&kode_err_said.hash[i], &seen, h);
        }
        known = (h == seen);
    }
    if ( (!first) && (!known) )
    {
        /* cppcheck-suppress misra-c2012-17.3 ; <stdatomic.h>'s generic, as above */
        if ( !atomic_exchange(&kode_err_said.full_said, true) )
        {
            KLOG_W(TAG, "%u errors logged since boot: no more are logged", (unsigned)KODE_ERR_SAID_MAX);
        }
    }
    return first;
}

void kode_err_set(const char *fmt, ...)
{
    /* cppcheck-suppress misra-c2012-17.1 ; the list is handed straight to vsnprintf() */
    va_list ap;
    /* cppcheck-suppress misra-c2012-17.1 ; the same list */
    va_start(ap, fmt);
    const kode_task_t *const task = err_keep(fmt, ap);
    /* cppcheck-suppress misra-c2012-17.1 ; the same list */
    va_end(ap);

    /* A task that never entered a call is a worker of the SDK's own: its owner says why. */
    if ( (NULL != task) && (NULL != task->name) && ('\0' != task->error[0]) )
    {
        if ( said_first(task->error) )
        {
            if ( strstr(task->error, task->name) != NULL )
            {
                KLOG_W(TAG, "%s", task->error);
            }
            else
            {
                KLOG_W(TAG, "%s: %s", task->name, task->error);
            }
        }
    }
}

void kode_err_quiet(const char *fmt, ...)
{
    /* cppcheck-suppress misra-c2012-17.1 ; the list is handed straight to vsnprintf() */
    va_list ap;
    /* cppcheck-suppress misra-c2012-17.1 ; the same list */
    va_start(ap, fmt);
    (void)err_keep(fmt, ap);
    /* cppcheck-suppress misra-c2012-17.1 ; the same list */
    va_end(ap);
}

bool kode_enter(const char *name)
{
    /* Set once an interrupt's call has been said on the rescue path. */
    static atomic_bool isr_said;
    /* Set once a call before the scheduler has been said on the rescue path. */
    static atomic_bool early_said;

    const char *ao      = NULL;
    const char *who     = s_no_error;
    bool        entered = false;

    if ( NULL != name )
    {
        who = name;
    }
    /* The interrupt first: from one, the current task is the task it
     * interrupted. An interrupt has no task state to write, so it gets the
     * failure alone, and the rescue path one fixed line per boot. */
    if ( khal_in_isr() )
    {
        /* cppcheck-suppress misra-c2012-17.3 ; <stdatomic.h>'s generic: the compiler sees it declared, cppcheck does not */
        if ( !atomic_exchange(&isr_said, true) )
        {
            kode_log_emergency(KODE_ISR_REFUSED_LINE);
        }
    }
    /* Before the scheduler there is no task either (a C++ global's
     * initialiser runs then): the same failure, and its own line. */
    else if ( !khal_scheduler_started() )
    {
        /* cppcheck-suppress misra-c2012-17.3 ; <stdatomic.h>'s generic: the compiler sees it declared, cppcheck does not */
        if ( !atomic_exchange(&early_said, true) )
        {
            kode_log_emergency(KODE_EARLY_REFUSED_LINE);
        }
    }
    else if ( kqp_current_is_ao(&ao) )
    {
        /* Quiet: the line below says it, as an error. */
        kode_err_quiet("%s was called from an Active Object (%s); kode.h calls "
                       "block - call kode_sys_* instead", who, ao);
        KLOG_E(TAG, "%s", kode_error());
    }
    else
    {
        kode_init();

        kode_task_t *const task = kode_task_ensure();

        if ( NULL != task )
        {
            /* The text stays: the call may be reading it as an argument. */
            task->failed = false;
            task->name   = name;
        }
        entered = true;
    }
    return entered;
}

char kode_ascii_lower(char c)
{
    char lower = c;

    if ( ('A' <= c) && ('Z' >= c) )
    {
        lower = (char)(c + KODE_ASCII_CASE_GAP);
    }
    return lower;
}

bool kode_name_is(const char *name, const char *word)
{
    size_t i = 0U;

    while ( ('\0' != name[i]) && ('\0' != word[i])
           && (kode_ascii_lower(name[i]) == kode_ascii_lower(word[i])) )
    {
        i++;
    }
    return ('\0' == name[i]) && ('\0' == word[i]);
}

bool kode_has_prefix(const char *text, const char *prefix)
{
    size_t i = 0U;

    while ( ('\0' != prefix[i]) && ('\0' != text[i])
           && (kode_ascii_lower(text[i]) == prefix[i]) )
    {
        i++;
    }
    return '\0' == prefix[i];
}

bool kode_retry(bool (*attempt)(void *ctx), void *ctx, uint32_t bound_ms)
{
    if ( NULL == attempt )
    {
        return false;
    }

    const uint32_t start = kode_sys_time_ms();
    bool           done  = attempt(ctx);

    while ( !done )
    {
        uint32_t nap = KODE_RETRY_STEP_MS;

        if ( KODE_FOREVER != bound_ms )
        {
            const uint32_t spent = kode_sys_time_ms() - start;

            if ( spent >= bound_ms )
            {
                break;
            }
            if ( (bound_ms - spent) < nap )
            {
                nap = bound_ms - spent;
            }
        }
        kode_block_delay_ms(nap);
        done = attempt(ctx);
    }
    return done;
}
