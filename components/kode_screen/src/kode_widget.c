/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_widget.c
 * @brief The kept screens, their widgets and their buttons: the app's side of the screen.
 */
#include "kode.h"

/* cppcheck-suppress misra-c2012-17.1 ; printf-style text for a widget needs a variable argument list, bounded by vsnprintf() */
#include <stdarg.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

#include "khal_once.h"
#include "khal_sync.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kbsp_board.h"
#include "kdrv_compose.h"
#include "kode_look.h"
#include "kode_screen_priv.h"
#include "kode_stage_screen.h"
#include "kode_time_us.h"
#include "kode_wstage.h"
#include "kui_glyph_names.h"
#include "kqp.h"

_Static_assert(KODE_WIDGET_TEXT_MAX == KODE_SCREEN_TEXT_MAX,
               "a widget's text is what one request carries");

_Static_assert(KODE_WIDGETS_MAX <= KODE_WIDGET_PLACE_MASK, "a place fits its bits");

_Static_assert(KODE_SCREENS_MAX <= ((uint32_t)UINT8_MAX + 1U), "a slot fits a request's byte");

_Static_assert((KODE_VALUE_NUMBER_MAX + KODE_VALUE_UNIT_MAX) <= KODE_SCREEN_TEXT_MAX,
               "a value's number and unit are what one request carries");
_Static_assert(KODE_BUTTON_LABEL_MAX <= KODE_SCREEN_TEXT_MAX,
               "a button's label is what one request carries");

/** @brief What a place of the screen holds. */
#define KIND_TEXT   0U  /**< A line of text.    */
#define KIND_VALUE  1U  /**< A value.           */
#define KIND_BUTTON 2U  /**< A button.          */
#define KIND_CANVAS 3U  /**< A canvas.          */
#define KIND_IMAGE  4U  /**< An image.          */
#define KIND_GONE   5U  /**< Removed: the place stays, no handle names it. */
#define KIND_SWITCH 6U  /**< A switch.          */
#define KIND_SLIDER 7U  /**< A slider.          */
#define KIND_PROGRESS 8U  /**< A progress bar.  */
#define KIND_LIST   9U  /**< A list.            */
#define KIND_ICON   10U /**< An icon.           */

/** @brief An answer: the ticket over one bit, set when the text was drawn or the frame came, clear when the text was dropped. */
#define WAIT_ANSWER_BITS 1U
#define WAIT_ANSWER_DONE 1U

/** @brief The wait word: a ticket of 23 bits over the slot, so it stays positive. */
#define WAIT_SLOT_BITS   8U
#define WAIT_TICKET_MASK 0x007FFFFFU

_Static_assert(KODE_WAIT_SLOT_MASK == (((uint32_t)1U << WAIT_SLOT_BITS) - 1U), "the slot is the word's low byte");
_Static_assert(KODE_WAIT_SLOTS < KODE_WAIT_NONE, "no caller has the slot of nobody");

/** @brief Bits under the generation in a tap word. */
#define TAP_GEN_SHIFT 8U

/** @brief The tap word's flag: tapped since the last ask. */
#define TAP_FLAG 1U

#define SIGNALS       6U       /**< How many signals a node has a place for: s_signals. */
#define SIGNAL_SCREEN 3U       /**< The index of a screen's first signal; a widget's are under it. */
#define SIGNAL_STAGE  5U       /**< The index of a stage node's first signal; a screen's are under it. */
#define BG_IMAGE_WHO  "kode_screen_set_background_image" /**< The public call a background picture's errors name. */
#define SIGNAL_NONE   SIGNALS  /**< No signal: a name none has. */

/** @brief Each signal's event name, by the index a connection is kept under: a widget's, a screen's, a stage node's. */
static const char *const s_signals[SIGNALS] = {
    KODE_EVENT_NODE_PRESSED, KODE_EVENT_NODE_CHANGED, KODE_EVENT_NODE_SELECTED,
    KODE_EVENT_SCREEN_SHOWN, KODE_EVENT_SCREEN_HIDDEN,
    KODE_EVENT_NODE_TOUCHED,
};

/** @brief Places a kept screen numbers: the screen itself, then its widgets. */
#define NODE_PLACES (KODE_WIDGETS_MAX + 1U)

/** @brief Rows of a kept screen's connections: its places, then its stage's, a stage node's at NODE_PLACES plus its place. */
#define CONN_ROWS (NODE_PLACES + KODE_STAGE_NODES_MAX)

/** @brief Signals a stage node sends: the columns of a stage row. */
#define STAGE_SIGNALS (SIGNALS - SIGNAL_STAGE)

/** @brief Cells of a kept screen's connections: each place's row of a widget's and a screen's
 *         signals, then each stage place's row of a stage node's (conn_cell()). */
#define CONN_CELLS ((NODE_PLACES * SIGNAL_STAGE) + (KODE_STAGE_NODES_MAX * STAGE_SIGNALS))

_Static_assert(KODE_STAGE_NODES_MAX == KSTAGE_NODES_MAX, "a stage node's place is a row of the connections");

/** @brief One kept screen as the callers number it; guarded by s_screen_lock, its gen and conn by s_conn_lock as well. */
typedef struct {
    uint32_t gen;                                           /**< The screen's generation.        */
    uint32_t count;                                         /**< Widgets on it.                 */
    bool     titled;                                        /**< It has a header.              */
    uint8_t  kind[KODE_WIDGETS_MAX];                         /**< KIND_* of each.               */
    char     label[KODE_WIDGETS_MAX][KODE_BUTTON_LABEL_MAX]; /**< A button's label, lower case. */
    uint32_t placed;                                        /**< Bit n set: the widget at place n + 1 is placed by hand. */
    float    x[KODE_WIDGETS_MAX];                           /**< A placed widget's left edge, glass pixels. */
    float    y[KODE_WIDGETS_MAX];                           /**< A placed widget's top edge, glass pixels. */
    int32_t  value[KODE_WIDGETS_MAX];                       /**< A switch's 0 or 1, a slider's number; guarded by s_conn_lock as well. */
    int32_t  lo[KODE_WIDGETS_MAX];                          /**< A slider's or a progress bar's lowest value.  */
    int32_t  hi[KODE_WIDGETS_MAX];                          /**< A slider's or a progress bar's highest value. */
    uint8_t  rows[KODE_WIDGETS_MAX];                        /**< A list's rows.                  */
    kode_listener_t conn[CONN_CELLS];                       /**< Each node's listeners, by conn_cell(); NULL for none. */
    uint32_t stage_gen[KODE_STAGE_NODES_MAX];                /**< The generation of the stage node a stage row's listeners
                                                                  are for, by its place; guarded by s_conn_lock. */
} kept_t;

_Static_assert(KODE_WIDGETS_MAX <= 32U, "one bit of kept_t.placed for each place");

/**
 * @brief The cell of a row's signal in a kept screen's connections.
 * @param row A place's row (below NODE_PLACES) or a stage place's (NODE_PLACES and up).
 * @param sig The signal's index.
 * @return The cell; CONN_CELLS for a row past the last or a signal its row has no column for.
 */
static uint32_t conn_cell(uint32_t row, uint32_t sig)
{
    uint32_t pos = CONN_CELLS;

    if ( (NODE_PLACES > row) && (SIGNAL_STAGE > sig) )
    {
        pos = (row * SIGNAL_STAGE) + sig;
    }
    else if ( (NODE_PLACES <= row) && (CONN_ROWS > row) && (SIGNAL_STAGE <= sig) && (SIGNALS > sig) )
    {
        pos = (NODE_PLACES * SIGNAL_STAGE) + ((row - NODE_PLACES) * STAGE_SIGNALS) + (sig - SIGNAL_STAGE);
    }
    else
    {
        /* no column */
    }
    return pos;
}

/**
 * @brief Drop every listener of a row; the caller holds s_conn_lock.
 * @param k   The kept screen.
 * @param row The row.
 */
static void conn_row_clear(kept_t *k, uint32_t row)
{
    for ( uint32_t i = 0U; i < SIGNALS; i++ )
    {
        const uint32_t pos = conn_cell(row, i);

        if ( CONN_CELLS > pos )
        {
            k->conn[pos] = NULL;
        }
    }
}

/** @brief Each place's tap word of one kept screen: the generation of the button's screen over TAP_FLAG. */
typedef atomic_uint_least32_t tap_row_t[KODE_WIDGETS_MAX];

/** @brief What one try posts. */
typedef kode_send_t send_t;

/** @brief The kept screens by slot, each from khal_alloc_psram(); NULL for a free slot. Guarded by s_screen_lock. */
static kept_t *s_kept_screens[KODE_SCREENS_MAX];

/** @brief The screen being built, KODE_SLOT_NONE for none; guarded by s_screen_lock. */
static uint32_t s_built = KODE_SLOT_NONE;

/** @brief The screen the last kode_screen_new() made, until it is removed; guarded by s_screen_lock. */
static uint32_t s_new_slot = KODE_SLOT_NONE;

/** @brief The last generation given to a screen, 0 before the first; guarded by s_screen_lock. */
static uint32_t s_gen_last;

/** @brief A screen was made: an add no longer makes the first one. Guarded by s_screen_lock. */
static bool s_made;

/** @brief The last wait ticket given out, a text's or a frame's; guarded by s_screen_lock. */
static uint32_t s_wait_ticket;

/** @brief KODE_SCREENS_MAX rows of tap words from khal_alloc_psram(), taken by the first call. */
static tap_row_t *s_taps;

/** @brief The root node of the screen last asked onto the glass, 0 for none; guarded by s_screen_lock. */
static uint32_t s_shown;

/** @brief The lock; made by the first call. */
static khal_mutex_t s_screen_lock;

/**
 * @brief The connections' lock; made by the first call.
 *
 * Guards the kept screens' connections and values, the pointers of s_kept_screens
 * and their generations, which are written under s_screen_lock as well. Held
 * for a read or a write and never across a request, so neither the listener
 * task that looks a connection up nor the Active Object that keeps a value a
 * finger set ever waits behind a screen call.
 */
static khal_mutex_t s_conn_lock;

/** @brief Each slot's semaphore, given when its text is drawn or its frame comes; made by the first call. */
static khal_sem_t s_wait_sem[KODE_WAIT_SLOTS];

/** @brief The slot is some call's. */
static atomic_bool s_wait_busy[KODE_WAIT_SLOTS];

/** @brief The screen's last answer for the slot: the ticket over a done bit. */
static atomic_uint_least32_t s_wait_done[KODE_WAIT_SLOTS];

/** @brief The time of the frame the screen last answered the slot with, us; written before the answer. */
static atomic_uint_least32_t s_wait_at[KODE_WAIT_SLOTS];

/** @brief The refusal the screen last answered the slot's frame with (kode_stage_refusal_answer()); written before the answer. */
static atomic_uint_least32_t s_wait_why[KODE_WAIT_SLOTS];

/** @brief The bytes a refused label text's mask asked for, with s_wait_why; written before the answer. */
static atomic_uint_least32_t s_wait_bytes[KODE_WAIT_SLOTS];

/** @brief The last refusal a wait said, so each is said once; guarded by s_screen_lock. */
static uint32_t s_stage_refusal_said;

/** @brief A refusal word a late answer brought to a wait that had given up, said at the next wait. */
static atomic_uint_least32_t s_late_why;

/** @brief A refused label text a late answer brought likewise, its mask's bytes. */
static atomic_uint_least32_t s_late_bytes;

/** @brief A refusal word a label's refused text kept from being said, said at the next wait; guarded by s_screen_lock. */
static uint32_t s_refusal_owed;

/** @brief The app has waited for a frame: its property changes are noted in s_widget_frame. Set under s_screen_lock. */
static atomic_bool s_wait_frames;

/** @brief The changes noted since the last hand-over, from khal_alloc_psram(); NULL for none. Guarded by s_screen_lock. */
static kode_frame_t *s_widget_frame;

/** @brief The task whose wait returned last, khal_task_self(); NULL before the first. Guarded by s_screen_lock. */
static void *s_frame_waiter;

/** @brief khal_time_ms() when the last wait returned; guarded by s_screen_lock. */
static uint32_t s_waited_ms;

/** @brief frame_dt()'s newest frame is known: a wait has returned since the first. Guarded by s_screen_lock. */
static bool s_frame_known;

/** @brief frame_dt()'s frame before the newest is known. Guarded by s_screen_lock. */
static bool s_frame_two;

/**
 * @brief Make the lock, take the screen's memory and attach it: what the first call runs.
 * @return true when both are done; false with the task's error set.
 */
static bool widget_screen_start(void)
{
    bool ok = true;

    if ( NULL == s_screen_lock )
    {
        s_screen_lock = khal_mutex_create();
        if ( NULL == s_screen_lock )
        {
            kode_err_set("no memory for the screen lock");
            ok = false;
        }
    }
    if ( ok && (NULL == s_conn_lock) )
    {
        s_conn_lock = khal_mutex_create();
        if ( NULL == s_conn_lock )
        {
            kode_err_set("no memory for the screen lock");
            ok = false;
        }
    }
    for ( uint32_t i = 0U; ok && (KODE_WAIT_SLOTS > i); i++ )
    {
        if ( NULL == s_wait_sem[i] )
        {
            s_wait_sem[i] = khal_sem_create();
        }
        if ( NULL == s_wait_sem[i] )
        {
            kode_err_set("no memory for the screen lock");
            ok = false;
        }
    }
    if ( ok && (NULL == s_taps) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is the rows of tap words */
        s_taps = (tap_row_t *)khal_alloc_psram(sizeof(atomic_uint_least32_t),
                                               sizeof(tap_row_t) * KODE_SCREENS_MAX);
        if ( NULL == s_taps )
        {
            kode_err_set("out of memory");
            ok = false;
        }
    }
    if ( ok )
    {
        /* Its refusal sets the words, with the bytes it asked for. */
        ok = kode_screen_ops.prepare();
    }
    if ( ok )
    {
        ok = kode_standard_ao_screen_attach(&kode_screen_ops);
    }
    return ok;
}

/**
 * @brief The prologue of a public call: kode_enter(), then the screen attached.
 * @param name The public name of the call.
 * @return true when the call may go on; false with the error set.
 */
static bool screen_enter(const char *name)
{
    static khal_once_t once;  /* the one-shot the screen is attached by */
    bool               ok = kode_enter(name);

    if ( ok )
    {
        ok = khal_once_try(&once, &widget_screen_start);
    }
    return ok;
}

void kode_text_too_long(const char *what, uint32_t max)
{
    const uint32_t most = max - 1U;

    kode_err_set("%s is too long (%" PRIu32 " bytes at most)", what, most);
}

/** @brief One try: true when the request was posted. */
/* cppcheck-suppress constParameterCallback ; the signature is the one kode_retry() takes */
static bool screen_send_attempt(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the send_t screen_send() passed */
    const send_t *const s = (const send_t *)ctx;
    KodeScreenReqEvt *const e = Q_NEW_X(KodeScreenReqEvt, KODE_SCREEN_POOL_MARGIN,
                                        KODE_SCREEN_REQ_SIG);
    bool posted = false;

    if ( NULL != e )
    {
        /* Whole arrays: a pool block holds whatever the last event left. */
        (void)memset(e->text, 0, sizeof(e->text));
        (void)memset(e->num, 0, sizeof(e->num));
        const size_t n = strlen(s->text);

        (void)memcpy(e->text, s->text, n);
        if ( NULL != s->unit )
        {
            (void)memcpy(&e->text[n + 1U], s->unit, strlen(s->unit));
        }
        for ( uint32_t i = 0U; KODE_SCREEN_REQ_NUMS > i; i++ )
        {
            e->num[i] = s->num[i];
        }
        e->op     = s->op;
        e->slot   = (uint8_t)s->slot;
        e->widget  = s->widget;
        e->frame  = s->frame;
        e->glyphs = s->glyphs;
        e->pixels = s->pixels;
        e->stage   = s->stage;
        e->widgets = s->widgets;
        posted   = kode_standard_ao_screen_post(&e->super);
    }
    return posted;
}

static bool frame_hand(uint32_t wait);

/**
 * @brief Post a request, waiting its turn; the caller holds s_screen_lock.
 *
 * The changes noted for a frame go first, with no waiter, so requests reach
 * the screen in the order they were made.
 *
 * @param s What to post, already checked to fit.
 * @return true when posted; false with the error set.
 */
static bool screen_send(send_t *s)
{
    bool posted = true;

    if ( NULL != s_widget_frame )
    {
        posted = frame_hand(KODE_WAIT_NONE);
    }
    if ( posted )
    {
        posted = kode_retry(&screen_send_attempt, s, KODE_SCREEN_BUSY_MS);
    }
    if ( !posted )
    {
        kode_err_set("the screen is busy");
    }
    return posted;
}

bool kode_screen_frames_waited(void)
{
    return atomic_load(&s_wait_frames);
}

bool kode_screen_enter(const char *name)
{
    return screen_enter(name);
}

bool kode_screen_lock_enter(const char *name)
{
    const bool ok = screen_enter(name);

    if ( ok )
    {
        khal_mutex_lock(s_screen_lock);
    }
    return ok;
}

bool kode_screen_lock_quiet(void)
{
    const bool started = (NULL != s_screen_lock);

    if ( started )
    {
        khal_mutex_lock(s_screen_lock);
    }
    return started;
}

void kode_screen_lock_leave(void)
{
    khal_mutex_unlock(s_screen_lock);
}

bool kode_screen_send(kode_send_t *s)
{
    return screen_send(s);
}

static bool change_send(send_t *s, uint32_t gen);

bool kode_screen_change_send(kode_send_t *s)
{
    return change_send(s, 0U);
}

/* ---- A frame's changes ---- */

/** @brief Microseconds in a second: what turns a frame's time into the seconds a wait answers. */
#define FRAME_US_PER_S 1000000.0f

/**
 * @brief Hand the changes noted to the screen as one frame; the caller holds s_screen_lock.
 *
 * Posted with s_screen_lock held, as every request is, so frames reach the
 * screen in the order their changes were noted.
 *
 * @param wait The waiter's word: a ticket over its slot, or KODE_WAIT_NONE.
 * @return true when posted, the changes the screen's; false with them still noted.
 */
static bool frame_hand(uint32_t wait)
{
    send_t     s      = { KODE_SCREEN_OP_FRAME, 0U, 0U, { 0, 0, 0, (int32_t)wait }, "", NULL, s_widget_frame, NULL, NULL, NULL, NULL };
    const bool posted = kode_retry(&screen_send_attempt, &s, KODE_SCREEN_BUSY_MS);

    if ( posted )
    {
        s_widget_frame = NULL;
    }
    return posted;
}

/**
 * @brief The change a property request makes, as a frame holds it.
 * @param s   The request: KODE_SCREEN_OP_SET, _COLOR, _NODE, _VALUE_SET or _STAGE_SET.
 * @param gen The generation of the widget's screen; unused for a stage node.
 * @return The change; its text index is not set.
 */
static kode_frame_change_t frame_change(const send_t *s, uint32_t gen)
{
    kode_frame_change_t c = { kode_node_make(s->slot, gen, s->widget + 1U), KODE_NODE_PROP_TEXT, 0, 0, 0U };

    if ( KODE_SCREEN_OP_STAGE_SET == s->op )
    {
        c.node = (uint32_t)s->num[3];
        c.prop = (uint32_t)s->num[0];
        c.a    = s->num[1];
        c.b    = s->num[2];
    }
    else if ( KODE_SCREEN_OP_COLOR == s->op )
    {
        c.prop = KODE_NODE_PROP_COLOR;
        c.a    = s->num[0];
    }
    else if ( KODE_SCREEN_OP_NODE == s->op )
    {
        c.prop = (uint32_t)s->num[0];
        c.a    = s->num[1];
        c.b    = s->num[2];
    }
    else if ( KODE_SCREEN_OP_VALUE_SET == s->op )
    {
        c.prop = KODE_NODE_PROP_VALUE;
        c.a    = s->num[0];
    }
    else
    {
        /* KODE_SCREEN_OP_SET: a text */
    }
    return c;
}

/**
 * @brief Where a frame holds a change of @p node's @p prop.
 * @param f    The frame.
 * @param node The widget.
 * @param prop KODE_NODE_PROP_*.
 * @return Its index; KODE_FRAME_CHANGES_MAX when the frame holds none.
 */
static uint32_t frame_find(const kode_frame_t *f, uint32_t node, uint32_t prop)
{
    uint32_t found = KODE_FRAME_CHANGES_MAX;

    for ( uint32_t i = 0U; (i < f->count) && (KODE_FRAME_CHANGES_MAX == found); i++ )
    {
        if ( (node == f->change[i].node) && (prop == f->change[i].prop) )
        {
            found = i;
        }
    }
    return found;
}

/**
 * @brief Whether a change that is new to the frame finds room in it.
 * @param f    The frame.
 * @param text The change is a text.
 * @return true when it has room for one more change, and a text when it is one.
 */
static bool frame_room(const kode_frame_t *f, bool text)
{
    return (KODE_FRAME_CHANGES_MAX > f->count) && ((!text) || (KODE_FRAME_TEXTS_MAX > f->texts));
}

/**
 * @brief Note a property change in the frame; the caller holds s_screen_lock.
 *
 * A change of a property the frame holds already takes its place, except a
 * stage node's parent: a parent's change keeps its order among the others,
 * as the app's side checked it against them. A frame
 * with no room for a new one is handed over first; with no memory for a
 * frame the change is posted by itself.
 *
 * @param s   The request, already checked to fit.
 * @param gen The generation of the widget's screen.
 * @return true when noted or posted; false with the error set.
 */
static bool frame_note(send_t *s, uint32_t gen)
{
    kode_frame_change_t c    = frame_change(s, gen);
    const bool          text = (KODE_NODE_PROP_TEXT == c.prop);
    uint32_t            i    = KODE_FRAME_CHANGES_MAX;
    bool                ok   = true;

    if ( NULL != s_widget_frame )
    {
        if ( KODE_NODE_PROP_PARENT != c.prop )
        {
            i = frame_find(s_widget_frame, c.node, c.prop);
        }
        if ( (KODE_FRAME_CHANGES_MAX == i) && !frame_room(s_widget_frame, text) )
        {
            ok = frame_hand(KODE_WAIT_NONE);
            if ( !ok )
            {
                kode_err_set("the screen is busy");
            }
        }
    }
    if ( ok && (NULL == s_widget_frame) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a frame */
        s_widget_frame = (kode_frame_t *)khal_alloc_psram(sizeof(void *), sizeof(kode_frame_t));
    }
    if ( !ok )
    {
        /* the error is set */
    }
    else if ( NULL == s_widget_frame )
    {
        /* No memory for a frame: this change goes by itself. */
        ok = screen_send(s);
    }
    else
    {
        if ( KODE_FRAME_CHANGES_MAX == i )
        {
            i = s_widget_frame->count;
            s_widget_frame->count++;
            if ( text )
            {
                c.text = s_widget_frame->texts;
                s_widget_frame->texts++;
            }
        }
        else
        {
            c.text = s_widget_frame->change[i].text;
        }
        s_widget_frame->change[i] = c;
        if ( text )
        {
            const size_t n = strlen(s->text);

            (void)memcpy(s_widget_frame->text[c.text], s->text, n);
            s_widget_frame->text[c.text][n] = '\0';
        }
    }
    return ok;
}

/**
 * @brief Whether a change made now waits for the next frame: the task whose
 *        wait returned last makes it, within KODE_FRAME_HOLD_MS of that return.
 *
 * The caller holds s_screen_lock.
 *
 * @return true when the change waits for the waiter's next frame.
 */
static bool frame_holds(void)
{
    const bool     waiter = (khal_task_self() == s_frame_waiter);
    const uint32_t since  = khal_time_ms() - s_waited_ms;

    return waiter && (KODE_FRAME_HOLD_MS > since);
}

/**
 * @brief Send a property change: posted by itself, or noted in the frame once the app has waited for one.
 *
 * A change the frame's loop does not hold (another task's, or one made long
 * after the last wait) is noted and the frame handed over with it at once.
 * The caller holds s_screen_lock.
 *
 * @param s   The request: KODE_SCREEN_OP_SET, _COLOR, _NODE or _VALUE_SET, already checked.
 * @param gen The generation of the widget's screen.
 * @return true when posted or noted; false with the error set.
 */
static bool change_send(send_t *s, uint32_t gen)
{
    bool ok;

    if ( atomic_load(&s_wait_frames) )
    {
        ok = frame_note(s, gen);
        if ( ok && (NULL != s_widget_frame) && !frame_holds() )
        {
            /* Refused, the change stays noted and goes with the next hand-over: it is still on its way. */
            (void)frame_hand(KODE_WAIT_NONE);
        }
    }
    else
    {
        ok = screen_send(s);
    }
    return ok;
}

/**
 * @brief The title a screen call was given, checked.
 * @param title The caller's; NULL for none.
 * @param t     Out: the title, "" for none.
 * @return true when it fits; false with the error set.
 */
static bool title_take(const char *title, const char **t)
{
    bool ok = true;

    *t = "";
    if ( NULL != title )
    {
        *t = title;
    }
    if ( strlen(*t) >= KODE_WIDGET_TEXT_MAX )
    {
        kode_text_too_long("title", KODE_WIDGET_TEXT_MAX);
        ok = false;
    }
    return ok;
}

/**
 * @brief The generation the next screen takes; the caller holds s_screen_lock.
 * @return It, never 0, so that no live handle is 0.
 */
static uint32_t gen_next(void)
{
    uint32_t gen = (s_gen_last + 1U) & KODE_WIDGET_GEN_MASK;

    if ( 0U == gen )
    {
        gen = 1U;
    }
    return gen;
}

/**
 * @brief A new screen's stage holder and widget stage, in the engine the
 *        screen's prepare() made; the caller holds s_screen_lock.
 * @param slot The screen's slot.
 * @param h    Out: the holder, the Active Object's once posted.
 * @param ws   Out: the widget stage, with no stage yet: the Active Object makes it.
 * @return true with both; false with the error set and neither held.
 */
static bool screen_stage_hold(uint32_t slot, kode_stage_screen_t **h, kode_wstage_t **ws)
{
    kode_stages_t *const e = kode_screen_engine();

    *ws = NULL;
    /* prepare() made the engine before any screen call goes on. */
    *h = kode_stage_screen_make(e, slot, (uint32_t)KBSP_LCD_H_RES, (uint32_t)KBSP_LCD_V_RES);
    if ( NULL == *h )
    {
        kode_err_set("no memory for the screen's stage (%" PRIu32 " bytes)", (uint32_t)sizeof(kode_stage_screen_t));
    }
    if ( NULL != *h )
    {
        *ws = kode_wstage_hold(e);
        if ( NULL == *ws )
        {
            kode_err_set("no memory for the screen's widgets (%" PRIu32 " bytes)", kode_wstage_bytes());
            /* Fresh: no stage, picture or mask yet, and the engine's table is the Active Object's. */
            khal_free(*h);
            *h = NULL;
        }
    }
    return NULL != *h;
}

/**
 * @brief Take a free slot and the memory of a screen kept in it; the caller holds s_screen_lock.
 * @param slot Out: the slot.
 * @return The screen's memory, not yet in s_kept_screens; NULL with the error set.
 */
static kept_t *kept_slot_take(uint32_t *slot)
{
    kept_t  *k    = NULL;
    uint32_t found = KODE_SLOT_NONE;

    for ( uint32_t i = 0U; (KODE_SCREENS_MAX > i) && (KODE_SLOT_NONE == found); i++ )
    {
        if ( NULL == s_kept_screens[i] )
        {
            found = i;
        }
    }
    if ( KODE_SLOT_NONE == found )
    {
        kode_err_set("the app keeps at most %" PRIu32 " screens", (uint32_t)KODE_SCREENS_MAX);
    }
    else
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a kept screen */
        k = (kept_t *)khal_alloc_psram(sizeof(void *), sizeof(kept_t));
        if ( NULL == k )
        {
            kode_err_set("no memory for a screen");
        }
        *slot = found;
    }
    return k;
}

/**
 * @brief Keep a screen the Active Object has been sent, and make it the one being built.
 * @param k    Its memory.
 * @param slot Its slot.
 * @param gen  Its generation.
 * @param t    Its title, "" for none.
 * @return Its handle; the caller holds s_screen_lock.
 */
static kode_screen_t screen_keep(kept_t *k, uint32_t slot, uint32_t gen, const char *t)
{
    k->count  = 0U;
    k->placed = 0U;
    (void)memset(k->x, 0, sizeof(k->x));
    (void)memset(k->y, 0, sizeof(k->y));
    k->titled = ('\0' != t[0]);
    khal_mutex_lock(s_conn_lock);
    k->gen = gen;
    (void)memset(k->conn, 0, sizeof(k->conn));
    (void)memset(k->stage_gen, 0, sizeof(k->stage_gen));
    s_kept_screens[slot] = k;
    khal_mutex_unlock(s_conn_lock);
    s_gen_last = gen;
    s_built    = slot;
    s_made     = true;
    kode_canvasbuf_screen_changed(slot, gen);
    kode_stage_app_screen_changed(slot);
    return kode_node_make(slot, gen, KODE_NODE_PLACE_ROOT);
}

/**
 * @brief kode_screen_new() with its title checked: the screen the last one
 *        made starts over as a new one, or a free slot takes it, and it goes on
 *        the glass; the caller holds s_screen_lock.
 * @param t The title, "" for none.
 * @return true when posted; false with the error set.
 */
static bool screen_renew(const char *t)
{
    uint32_t   slot  = s_new_slot;
    const bool fresh = (KODE_SLOT_NONE == slot);
    kept_t    *k     = NULL;

    if ( fresh )
    {
        k = kept_slot_take(&slot);
    }
    else
    {
        k = s_kept_screens[slot];
    }

    kode_stage_screen_t *h  = NULL;
    kode_wstage_t       *ws = NULL;
    bool                 ok = (NULL != k);

    if ( ok )
    {
        ok = screen_stage_hold(slot, &h, &ws);
    }
    if ( ok )
    {
        const uint32_t gen = gen_next();
        send_t         s   = { KODE_SCREEN_OP_NEW, slot, 0U, { (int32_t)gen, 0, 0, 0 }, t, NULL, NULL, NULL, NULL, h, ws };

        ok = screen_send(&s);
        if ( ok )
        {
            (void)screen_keep(k, slot, gen, t);
            s_new_slot = slot;
            s_shown    = kode_node_make(slot, gen, KODE_NODE_PLACE_ROOT);
        }
        else
        {
            /* Never posted: neither holds anything yet. */
            khal_free(h);
            khal_free(ws);
        }
    }
    if ( (!ok) && fresh )
    {
        khal_free(k);
    }
    return ok;
}

bool kode_screen_new(const char *title)
{
    const char *t  = "";
    bool        ok = screen_enter("kode_screen_new");

    if ( ok )
    {
        ok = title_take(title, &t);
    }
    if ( ok )
    {
        khal_mutex_lock(s_screen_lock);
        ok = screen_renew(t);
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

kode_screen_t kode_screen_make(const char *title)
{
    kode_screen_t screen = 0U;
    const char   *t      = "";
    bool          ok     = screen_enter("kode_screen_make");

    if ( ok )
    {
        ok = title_take(title, &t);
    }
    if ( ok )
    {
        uint32_t slot = KODE_SLOT_NONE;

        khal_mutex_lock(s_screen_lock);
        kept_t *const k = kept_slot_take(&slot);

        kode_stage_screen_t *h    = NULL;
        kode_wstage_t       *ws   = NULL;
        bool                 held = false;

        if ( NULL != k )
        {
            held = screen_stage_hold(slot, &h, &ws);
        }
        if ( held )
        {
            const uint32_t gen = gen_next();
            send_t         s   = { KODE_SCREEN_OP_MAKE, slot, 0U, { (int32_t)gen, 0, 0, 0 }, t, NULL, NULL, NULL, NULL, h, ws };

            if ( screen_send(&s) )
            {
                screen = screen_keep(k, slot, gen, t);
            }
            else
            {
                /* Never posted: neither holds anything yet. */
                khal_free(h);
                khal_free(ws);
            }
        }
        if ( 0U == screen )
        {
            khal_free(k);
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return screen;
}

/**
 * @brief The kept screen @p s names; the caller holds s_screen_lock.
 * @param s    The caller's screen.
 * @param slot Out: its slot, when it is kept.
 * @return Its memory; NULL with the error set ("no such screen").
 */
static kept_t *screen_named(kode_screen_t s, uint32_t *slot)
{
    uint32_t n     = KODE_SLOT_NONE;
    uint32_t gen   = 0U;
    uint32_t place = KODE_WIDGETS_MAX;
    kept_t  *k     = NULL;

    if ( kode_node_split(s, &n, &gen, &place) && (KODE_NODE_PLACE_ROOT == place)
         && (KODE_SCREENS_MAX > n) && (NULL != s_kept_screens[n]) && (gen == s_kept_screens[n]->gen) )
    {
        k     = s_kept_screens[n];
        *slot = n;
    }
    else
    {
        kode_err_set("no such screen");
    }
    return k;
}

bool kode_screen_edit(kode_screen_t s)
{
    bool ok = screen_enter("kode_screen_edit");

    if ( ok )
    {
        uint32_t slot = KODE_SLOT_NONE;

        khal_mutex_lock(s_screen_lock);
        ok = (NULL != screen_named(s, &slot));
        if ( ok )
        {
            s_built = slot;
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

bool kode_screen_show(kode_screen_t s)
{
    bool ok = screen_enter("kode_screen_show");

    if ( ok )
    {
        uint32_t slot = KODE_SLOT_NONE;

        khal_mutex_lock(s_screen_lock);
        ok = (NULL != screen_named(s, &slot));
        if ( ok )
        {
            send_t show = { KODE_SCREEN_OP_SHOW, slot, 0U, { 0, 0, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            ok = screen_send(&show);
            if ( ok )
            {
                s_shown = s;
            }
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

bool kode_screen_remove(kode_screen_t s)
{
    bool ok = screen_enter("kode_screen_remove");

    if ( ok )
    {
        uint32_t slot = KODE_SLOT_NONE;

        khal_mutex_lock(s_screen_lock);
        kept_t *const k = screen_named(s, &slot);

        ok = (NULL != k);
        if ( !ok )
        {
            /* screen_named() said why */
        }
        else if ( s_shown == s )
        {
            kode_err_set("the screen is on the glass");
            ok = false;
        }
        else
        {
            send_t gone = { KODE_SCREEN_OP_REMOVE, slot, 0U, { 0, 0, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            ok = screen_send(&gone);
            if ( ok )
            {
                khal_mutex_lock(s_conn_lock);
                s_kept_screens[slot] = NULL;
                khal_mutex_unlock(s_conn_lock);
                khal_free(k);
                if ( s_built == slot )
                {
                    s_built = KODE_SLOT_NONE;
                }
                if ( s_new_slot == slot )
                {
                    s_new_slot = KODE_SLOT_NONE;
                }
                kode_canvasbuf_screen_changed(slot, 0U);
                kode_stage_app_screen_changed(slot);
            }
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

bool kode_built_slot(uint32_t *slot, uint32_t *gen)
{
    bool ok = true;

    if ( !s_made )
    {
        /* Widgets added before any screen go on one with no title, on the glass. */
        ok = screen_renew("");
    }
    if ( ok && (KODE_SLOT_NONE == s_built) )
    {
        kode_err_set("no screen is being built");
        ok = false;
    }
    if ( ok )
    {
        *slot = s_built;
        *gen  = s_kept_screens[s_built]->gen;
    }
    return ok;
}

/**
 * @brief The screen being built, as kode_built_slot() finds it; the caller holds s_screen_lock.
 * @param slot Out: its slot.
 * @return Its memory; NULL with the error set.
 */
static kept_t *screen_built(uint32_t *slot)
{
    uint32_t gen = 0U;
    kept_t  *k   = NULL;

    if ( kode_built_slot(slot, &gen) )
    {
        k = s_kept_screens[*slot];
    }
    return k;
}

/** @brief The number of the compass card last asked, by its line. */
static atomic_uint_least32_t s_card;

/** @brief The line that card was asked with; under s_screen_lock. */
static char s_card_line[KODE_SCREEN_TEXT_MAX];

/** @brief The last tap the screen said: its card's number above its button. */
static atomic_uint_least32_t s_answer;

#define CARD_SHIFT  2U /**< Bits of an answer that hold its button. */
#define CARD_BUTTON 3U /**< Their mask. */

uint32_t kode_screen_compass_card(void)
{
    return (uint32_t)atomic_load(&s_card);
}

void kode_screen_compass_answered(uint32_t card, uint32_t button)
{
    atomic_store(&s_answer, (uint_least32_t)((card << CARD_SHIFT) | (button & CARD_BUTTON)));
}

uint32_t kode_screen_compass_answer(void)
{
    const uint32_t answer = (uint32_t)atomic_load(&s_answer);
    uint32_t       button = 0U;

    if ( (answer >> CARD_SHIFT) == kode_screen_compass_card() )
    {
        button = answer & CARD_BUTTON;
    }
    return button;
}

bool kode_screen_compass(const char *line, uint32_t pct)
{
    bool ok = screen_enter(KODE_COMPASS_WHO);

    if ( ok )
    {
        send_t s = { KODE_SCREEN_OP_COMPASS, 0U, 0U, { (int32_t)pct, 0, 0, 0 }, line, NULL, NULL, NULL, NULL, NULL, NULL };

        khal_mutex_lock(s_screen_lock);
        /* Another line is another card: a tap on the one before answers nothing. */
        if ( (NULL != line) && (0 != strncmp(s_card_line, line, sizeof(s_card_line) - 1U)) )
        {
            (void)snprintf(s_card_line, sizeof(s_card_line), "%s", line);
            (void)atomic_fetch_add(&s_card, 1U);
        }
        s.num[1] = (int32_t)kode_screen_compass_card();
        ok = screen_send(&s);
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

/**
 * @brief Whether a button of a screen is called @p label, ignoring ASCII case.
 * @param k     The screen.
 * @param label What the caller typed.
 * @return Its place, or KODE_WIDGETS_MAX for none; the caller holds s_screen_lock.
 */
static uint32_t screen_button_find(const kept_t *k, const char *label)
{
    uint32_t found = KODE_WIDGETS_MAX;

    for ( uint32_t i = 0U; (i < k->count) && (KODE_WIDGETS_MAX == found); i++ )
    {
        if ( ((uint8_t)KIND_BUTTON == k->kind[i]) && kode_name_is(label, k->label[i]) )
        {
            found = i;
        }
    }
    return found;
}

/**
 * @brief Keep a widget the Active Object has been sent as a screen's next one.
 * @param k     The screen.
 * @param slot  Its slot.
 * @param kind  KIND_*.
 * @param text  A button's label, else "".
 * @param value Its first value: a switch's 0 or 1; 0 for a widget with none.
 * @return The widget; the caller holds s_screen_lock and has checked there is room.
 */
static kode_widget_t screen_widget_keep(kept_t *k, uint32_t slot, uint8_t kind, const char *text, int32_t value)
{
    const uint32_t place = k->count;

    khal_mutex_lock(s_conn_lock);
    k->value[place] = value;
    khal_mutex_unlock(s_conn_lock);
    k->kind[place] = kind;
    (void)memset(k->label[place], 0, sizeof(k->label[place]));
    if ( (uint8_t)KIND_BUTTON == kind )
    {
        for ( size_t i = 0U; '\0' != text[i]; i++ )
        {
            k->label[place][i] = kode_ascii_lower(text[i]);
        }
    }
    k->count++;
    return kode_node_make(slot, k->gen, place + 1U);
}

/**
 * @brief Whether a screen has room for a widget; the caller holds s_screen_lock.
 * @param k The screen.
 * @return true when it has; false with the error set.
 */
static bool screen_has_room(const kept_t *k)
{
    const bool room = (KODE_WIDGETS_MAX > k->count);

    if ( !room )
    {
        kode_err_set("a screen holds at most %" PRIu32 " widgets", (uint32_t)KODE_WIDGETS_MAX);
    }
    return room;
}

/**
 * @brief Add a widget under the others of the screen being built: the one path every widget but a canvas and an image takes.
 * @param kind  KIND_*.
 * @param add   The request: its op, its text already checked to fit (a line, a number, a label, or ""),
 *              a value's unit or NULL, and its numbers (a slider's ends first); its slot and place
 *              are filled here.
 * @param value The widget's first value, as get_value() answers it; 0 for a widget with none.
 * @return The widget; 0 with the error set.
 */
static kode_widget_t screen_widget_put(uint8_t kind, const send_t *add, int32_t value)
{
    const char   *text   = add->text;
    kode_widget_t widget = 0U;
    uint32_t      slot   = KODE_SLOT_NONE;

    khal_mutex_lock(s_screen_lock);
    kept_t *const k = screen_built(&slot);

    if ( NULL == k )
    {
        /* screen_built() said why */
    }
    else if ( !screen_has_room(k) )
    {
        /* screen_has_room() said why */
    }
    else if ( ((uint8_t)KIND_BUTTON == kind) && (screen_button_find(k, text) != KODE_WIDGETS_MAX) )
    {
        kode_err_set("a button called '%s' is already on the screen", text);
    }
    else
    {
        const uint32_t place = k->count;
        send_t         s     = *add;

        s.slot   = slot;
        s.widget = place;
        /* The button's word is ready before the Active Object can hear of it. */
        atomic_store(&s_taps[slot][place], (uint_least32_t)(k->gen << TAP_GEN_SHIFT));
        if ( screen_send(&s) )
        {
            k->lo[place]   = 0;
            k->hi[place]   = 0;
            k->rows[place] = 0U;
            if ( ((uint8_t)KIND_SLIDER == kind) || ((uint8_t)KIND_PROGRESS == kind) )
            {
                /* Its ends travel in its request's first two numbers. */
                k->lo[place] = add->num[0];
                k->hi[place] = add->num[1];
            }
            widget = screen_widget_keep(k, slot, kind, text, value);
        }
        else
        {
            /* screen_send() said why */
        }
    }
    khal_mutex_unlock(s_screen_lock);
    return widget;
}

/**
 * @brief Add a text, a value or a button under the others of the screen being built.
 * @param kind  KIND_TEXT, KIND_VALUE or KIND_BUTTON.
 * @param text  The widget's text, already checked to fit: a line, a number or a label.
 * @param unit  A value's unit, else NULL.
 * @return The widget; 0 with the error set.
 */
static kode_widget_t screen_widget_add(uint8_t kind, const char *text, const char *unit)
{
    static const uint8_t ops[] = { KODE_SCREEN_OP_TEXT, KODE_SCREEN_OP_VALUE, KODE_SCREEN_OP_BUTTON };
    const send_t         add   = { ops[kind], 0U, 0U, { 0, 0, 0, 0 }, text, unit, NULL, NULL, NULL, NULL, NULL };

    return screen_widget_put(kind, &add, 0);
}

kode_widget_t kode_screen_add_text(const char *text)
{
    kode_widget_t widget = 0U;
    bool       ok    = screen_enter("kode_screen_add_text");

    if ( ok && (NULL == text) )
    {
        kode_err_set("text is NULL");
        ok = false;
    }
    if ( ok && (strlen(text) >= KODE_WIDGET_TEXT_MAX) )
    {
        kode_text_too_long("text", KODE_WIDGET_TEXT_MAX);
        ok = false;
    }
    if ( ok )
    {
        widget = screen_widget_add((uint8_t)KIND_TEXT, text, NULL);
    }
    return widget;
}

kode_widget_t kode_screen_add_value(const char *number, const char *unit)
{
    kode_widget_t  widget = 0U;
    bool        ok    = screen_enter("kode_screen_add_value");
    const char *u     = "";

    if ( NULL != unit )
    {
        u = unit;
    }
    if ( ok && (NULL == number) )
    {
        kode_err_set("number is NULL");
        ok = false;
    }
    if ( ok && (strlen(number) >= KODE_VALUE_NUMBER_MAX) )
    {
        kode_text_too_long("number", KODE_VALUE_NUMBER_MAX);
        ok = false;
    }
    if ( ok && (strlen(u) >= KODE_VALUE_UNIT_MAX) )
    {
        kode_text_too_long("unit", KODE_VALUE_UNIT_MAX);
        ok = false;
    }
    if ( ok )
    {
        widget = screen_widget_add((uint8_t)KIND_VALUE, number, u);
    }
    return widget;
}

kode_widget_t kode_screen_add_switch(const char *label, bool on)
{
    kode_widget_t widget = 0U;
    bool          ok     = screen_enter("kode_screen_add_switch");

    if ( ok && (NULL == label) )
    {
        kode_err_set("label is NULL");
        ok = false;
    }
    if ( ok && (strlen(label) >= KODE_WIDGET_TEXT_MAX) )
    {
        kode_text_too_long("label", KODE_WIDGET_TEXT_MAX);
        ok = false;
    }
    if ( ok )
    {
        int32_t value = 0;

        if ( on )
        {
            value = 1;
        }
        {
            const send_t add = { KODE_SCREEN_OP_SWITCH, 0U, 0U, { value, 0, 0, 0 }, label, NULL, NULL, NULL, NULL, NULL, NULL };

            widget = screen_widget_put((uint8_t)KIND_SWITCH, &add, value);
        }
    }
    return widget;
}

/**
 * @brief Take a ranged widget's label: NULL is no name, and one too long is refused.
 * @param label The app's label, or NULL.
 * @param ok    Whether the call is still good.
 * @param out   Out: the label to send, "" for none.
 * @return @p ok, false with kode_error() set when the label is too long.
 */
static bool ranged_label(const char *label, bool ok, const char **out)
{
    bool good = ok;

    *out = "";
    if ( NULL != label )
    {
        *out = label;
    }
    if ( good && (strlen(*out) >= KODE_WIDGET_TEXT_MAX) )
    {
        kode_text_too_long("label", KODE_WIDGET_TEXT_MAX);
        good = false;
    }
    return good;
}

kode_widget_t kode_screen_add_slider(const char *label, int32_t min, int32_t max, int32_t value)
{
    kode_widget_t widget = 0U;
    const char   *name   = "";
    bool          ok     = screen_enter("kode_screen_add_slider");

    if ( ok && (min >= max) )
    {
        kode_err_set("min must be less than max");
        ok = false;
    }
    ok = ranged_label(label, ok, &name);
    if ( ok )
    {
        const int32_t v   = kode_look_value_clamp(min, max, value);
        const send_t  add = { KODE_SCREEN_OP_SLIDER, 0U, 0U, { min, max, v, 0 }, name, NULL, NULL, NULL, NULL, NULL, NULL };

        widget = screen_widget_put((uint8_t)KIND_SLIDER, &add, v);
    }
    return widget;
}

kode_widget_t kode_screen_add_progress(const char *label, int32_t min, int32_t max)
{
    kode_widget_t widget = 0U;
    const char   *name   = "";
    bool          ok     = screen_enter("kode_screen_add_progress");

    if ( ok && (min >= max) )
    {
        kode_err_set("min must be less than max");
        ok = false;
    }
    ok = ranged_label(label, ok, &name);
    if ( ok )
    {
        const send_t add = { KODE_SCREEN_OP_PROGRESS, 0U, 0U, { min, max, min, 0 }, name, NULL, NULL, NULL, NULL, NULL, NULL };

        widget = screen_widget_put((uint8_t)KIND_PROGRESS, &add, min);
    }
    return widget;
}

kode_widget_t kode_screen_add_list(void)
{
    kode_widget_t widget = 0U;

    if ( screen_enter("kode_screen_add_list") )
    {
        const send_t add = { KODE_SCREEN_OP_LIST, 0U, 0U, { 0, 0, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

        widget = screen_widget_put((uint8_t)KIND_LIST, &add, -1);
    }
    return widget;
}

kode_widget_t kode_screen_add_icon(const char *name)
{
    kode_widget_t widget = 0U;
    bool          ok     = screen_enter("kode_screen_add_icon");
    uint32_t      g      = 0U;

    if ( ok && (NULL == name) )
    {
        kode_err_set("name is NULL");
        ok = false;
    }
    if ( ok )
    {
        while ( (g < KUI_GLYPH_COUNT) && (0 != strcmp(name, kui_glyph_names[g].name)) )
        {
            g++;
        }
        if ( KUI_GLYPH_COUNT == g )
        {
            kode_err_set("no such icon: %s", name);
            ok = false;
        }
    }
    if ( ok )
    {
        const send_t add = { KODE_SCREEN_OP_ICON, 0U, 0U, { 0, 0, 0, 0 }, kui_glyph_names[g].name,
                             NULL, NULL, kui_glyph_row(g), NULL, NULL, NULL };

        widget = screen_widget_put((uint8_t)KIND_ICON, &add, 0);
    }
    return widget;
}

kode_widget_t kode_screen_add_button(const char *label)
{
    kode_widget_t widget = 0U;
    bool       ok    = screen_enter("kode_screen_add_button");

    if ( ok && (NULL == label) )
    {
        kode_err_set("label is NULL");
        ok = false;
    }
    if ( ok && (strlen(label) >= KODE_BUTTON_LABEL_MAX) )
    {
        kode_text_too_long("label", KODE_BUTTON_LABEL_MAX);
        ok = false;
    }
    if ( ok )
    {
        widget = screen_widget_add((uint8_t)KIND_BUTTON, label, NULL);
    }
    return widget;
}

/**
 * @brief Whether a screen holds room for one more widget of a kind; the caller holds s_screen_lock.
 * @param k     The screen.
 * @param kind  KIND_CANVAS or KIND_IMAGE.
 * @param max   The most of them a screen holds.
 * @param plural What they are called in the error, such as "canvases".
 * @return true when it does; false with the error set.
 */
static bool screen_has_kind_room(const kept_t *k, uint8_t kind, uint32_t max, const char *plural)
{
    uint32_t n = 0U;

    for ( uint32_t i = 0U; i < k->count; i++ )
    {
        if ( k->kind[i] == kind )
        {
            n++;
        }
    }
    if ( n >= max )
    {
        kode_err_set("a screen holds at most %" PRIu32 " %s", max, plural);
    }
    return n < max;
}

/**
 * @brief Whether a picture of @p w by @p h is no bigger than the glass.
 *
 * One larger than the screen's body that stays laid out is clipped by the body.
 *
 * @param w Width.
 * @param h Height.
 * @return true when it is.
 */
static bool size_fits(uint32_t w, uint32_t h)
{
    return (1U <= w) && (KODE_CANVAS_WIDTH_MAX >= w) && (1U <= h) && (KODE_CANVAS_HEIGHT_MAX >= h);
}

/**
 * @brief Whether a canvas of @p w by @p h is no bigger than the glass.
 * @param w Width.
 * @param h Height.
 * @return true when it is; false with the error set.
 */
static bool canvas_size_ok(uint32_t w, uint32_t h)
{
    const bool ok = size_fits(w, h);

    if ( !ok )
    {
        kode_err_set("a canvas is 1 to %" PRIu32 " wide and 1 to %" PRIu32 " high",
                     (uint32_t)KODE_CANVAS_WIDTH_MAX, (uint32_t)KODE_CANVAS_HEIGHT_MAX);
    }
    return ok;
}

/**
 * @brief Open a canvas, post it and add it to the screen being built.
 *
 * The pixels are the screen's once the post goes; one whose post was refused
 * never reached it and goes back here.
 *
 * @param w Width, already checked.
 * @param h Height, already checked.
 * @return The canvas; 0 with the error set.
 */
static kode_canvas_t screen_canvas_add(uint32_t w, uint32_t h)
{
    kode_canvas_t canvas = 0U;
    uint32_t      slot   = KODE_SLOT_NONE;

    khal_mutex_lock(s_screen_lock);
    kept_t *const k = screen_built(&slot);

    if ( NULL == k )
    {
        /* screen_built() said why */
    }
    else if ( !canvas_size_ok(w, h) )
    {
        /* canvas_size_ok() said why */
    }
    else if ( screen_has_room(k)
             && screen_has_kind_room(k, (uint8_t)KIND_CANVAS, KODE_CANVAS_MAX, "canvases") )
    {
        const uint32_t          place = k->count;
        kode_canvasbuf_t *const buf   = kode_canvasbuf_open(kode_node_make(slot, k->gen, place + 1U), w, h, NULL);

        if ( NULL == buf )
        {
            kode_err_set("no memory for a canvas of %" PRIu32 " x %" PRIu32 " pixels", w, h);
        }
        else
        {
            send_t s = { KODE_SCREEN_OP_CANVAS, slot, place, { (int32_t)k->gen, 0, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            if ( screen_send(&s) )
            {
                canvas = screen_widget_keep(k, slot, (uint8_t)KIND_CANVAS, "", 0);
            }
            else
            {
                kode_canvasbuf_drop(buf);
            }
        }
    }
    else
    {
        /* screen_has_room() or screen_has_kind_room() said why */
    }
    khal_mutex_unlock(s_screen_lock);
    return canvas;
}

kode_canvas_t kode_screen_add_canvas(uint32_t width, uint32_t height)
{
    kode_canvas_t canvas = 0U;

    if ( screen_enter("kode_screen_add_canvas") )
    {
        canvas = screen_canvas_add(width, height);
    }
    return canvas;
}

kode_widget_t kode_screen_image_add(const char *path, kode_png_t *png)
{
    kode_widget_t image = 0U;
    uint32_t   slot = KODE_SLOT_NONE;

    khal_mutex_lock(s_screen_lock);
    kept_t *const k = screen_built(&slot);

    if ( NULL == k )
    {
        /* screen_built() said why */
    }
    else if ( !size_fits(png->w, png->h) )
    {
        kode_err_set("%s is %" PRIu32 " x %" PRIu32 ": an image is 1 to %" PRIu32 " wide and 1 to %" PRIu32
                     " high", path, png->w, png->h, (uint32_t)KODE_CANVAS_WIDTH_MAX,
                     (uint32_t)KODE_CANVAS_HEIGHT_MAX);
    }
    else if ( screen_has_room(k) && screen_has_kind_room(k, (uint8_t)KIND_IMAGE, KODE_IMAGE_MAX, "images") )
    {
        const uint32_t place = k->count;

        kode_png_swap_rb(png);
        kode_canvasbuf_t *const buf = kode_canvasbuf_adopt(kode_node_make(slot, k->gen, place + 1U),
                                                           png->rgba, png->w, png->h);

        if ( NULL == buf )
        {
            kode_err_set("%s: out of memory", path);
        }
        else
        {
            send_t s = { KODE_SCREEN_OP_IMAGE, slot, place, { (int32_t)k->gen, 0, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            /* The pixels are the screen's from here: a refused post gives them back with the buffer. */
            png->rgba = NULL;
            if ( screen_send(&s) )
            {
                image = screen_widget_keep(k, slot, (uint8_t)KIND_IMAGE, "", 0);
            }
            else
            {
                kode_canvasbuf_drop(buf);
            }
        }
    }
    else
    {
        /* screen_has_room() or screen_has_kind_room() said why */
    }
    khal_mutex_unlock(s_screen_lock);
    kode_png_free(png);
    return image;
}

kode_widget_t kode_screen_add_image(const char *path)
{
    kode_widget_t image = 0U;
    kode_png_t png   = { 0U, 0U, NULL };
    bool       ok    = screen_enter("kode_screen_add_image");

    if ( ok && (NULL == path) )
    {
        kode_err_set("path is NULL");
        ok = false;
    }
    /* The file is read and decoded before the screen's lock is taken. */
    ok = ok && kode_png_load("kode_screen_add_image", path, &png);
    if ( ok )
    {
        image = kode_screen_image_add(path, &png);
    }
    return image;
}

bool kode_screen_set_background(kode_color_t color)
{
    bool ok = screen_enter("kode_screen_set_background");

    if ( ok )
    {
        uint32_t slot = KODE_SLOT_NONE;

        khal_mutex_lock(s_screen_lock);
        kept_t *const k = screen_built(&slot);

        ok = (NULL != k);
        if ( ok )
        {
            const uint32_t rgb = color & KODE_TEXT_RGB_MASK;
            /* The screen's half also makes it the first layer of the screen's stage, now or once it is made,
             * and takes the picture away. */
            send_t         s   = { KODE_SCREEN_OP_BACKGROUND, slot, 0U,
                                   { (int32_t)k->gen, (int32_t)rgb, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            ok = screen_send(&s);
        }
        if ( ok )
        {
            kode_stage_app_bg_drop(slot);
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

bool kode_screen_background_image_add(const char *path, kode_png_t *png)
{
    bool ok = false;

    if ( !size_fits(png->w, png->h) )
    {
        kode_err_set("%s is %" PRIu32 " x %" PRIu32 ": a background picture is 1 to %" PRIu32 " wide and 1 to %"
                     PRIu32 " high", path, png->w, png->h, (uint32_t)KODE_CANVAS_WIDTH_MAX,
                     (uint32_t)KODE_CANVAS_HEIGHT_MAX);
    }
    else
    {
        /* The picture is the stage's background texture, shared by its path. */
        kode_stage_tex_in_t tex = { path, png->rgba, png->w, png->h, KSTAGE_FMT_BGRA8888 };

        kstage_tex_from_rgba(png->rgba, png->w * png->h);
        png->rgba = NULL;
        ok        = kode_stage_bg_tex_set(BG_IMAGE_WHO, &tex);
    }
    kode_png_free(png);
    return ok;
}

bool kode_screen_set_background_image(const char *path)
{
    kode_png_t png = { 0U, 0U, NULL };
    bool       ok  = screen_enter(BG_IMAGE_WHO);

    if ( ok && (NULL == path) )
    {
        kode_err_set("path is NULL");
        ok = false;
    }
    /* The file is read and decoded before the screen's lock is taken. */
    if ( ok )
    {
        ok = kode_png_load(BG_IMAGE_WHO, path, &png);
    }
    if ( ok )
    {
        ok = kode_screen_background_image_add(path, &png);
    }
    return ok;
}

/**
 * @brief Answer the caller waiting with @p wait: a text drawn or dropped, or a frame.
 * @param wait  The request's num[3]; a slot past the callers' is nobody's.
 * @param done  true for a text drawn or a frame; false for a text dropped.
 * @param at_us A frame's time; 0 for a text.
 * @param refused A frame's refusal word, 0 for none; 0 for a text.
 * @param bytes A refused label text's mask, bytes; 0 for none.
 */
static void answer_give(uint32_t wait, bool done, uint32_t at_us, uint32_t refused, uint32_t bytes)
{
    const uint32_t slot = wait & KODE_WAIT_SLOT_MASK;

    if ( KODE_WAIT_SLOTS > slot )
    {
        uint32_t answer = (wait >> WAIT_SLOT_BITS) << WAIT_ANSWER_BITS;

        if ( done )
        {
            answer |= WAIT_ANSWER_DONE;
        }
        atomic_store(&s_wait_at[slot], at_us);
        atomic_store(&s_wait_why[slot], refused);
        atomic_store(&s_wait_bytes[slot], bytes);
        atomic_store(&s_wait_done[slot], answer);
        khal_sem_signal(s_wait_sem[slot]);
    }
}

void kode_widget_text_done(uint32_t wait, bool drawn)
{
    answer_give(wait, drawn, 0U, 0U, 0U);
}

void kode_widget_frame_done(uint32_t wait, uint32_t at_us, uint32_t refused, uint32_t bytes)
{
    answer_give(wait, true, at_us, refused, bytes);
}

/**
 * @brief One try to take a slot.
 * @param ctx A uint32_t that receives the slot.
 * @return true with the slot taken.
 */
static bool slot_attempt(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the uint32_t kode_draw_text() passed */
    uint32_t *const slot = (uint32_t *)ctx;
    bool            got  = false;

    for ( uint32_t i = 0U; (KODE_WAIT_SLOTS > i) && !got; i++ )
    {
        bool idle = false;

        got = atomic_compare_exchange_strong(&s_wait_busy[i], &idle, true);
        if ( got )
        {
            *slot = i;
        }
    }
    return got;
}

/**
 * @brief Wait for the screen to answer a slot's text or frame, up to KODE_SCREEN_BUSY_MS.
 *
 * A give left by an earlier request of the slot, one that timed out and was
 * answered late, wakes this wait too; the ticket tells it from this one's,
 * and the refusal it carries is kept for the next frame's wait.
 *
 * @param slot   The slot.
 * @param ticket The request's ticket.
 * @param done   Out: the screen drew the text or came to the frame, when it answered.
 * @param at_us  Out: the frame's time, when it answered.
 * @param refused Out: the frame's refusal word, when it answered.
 * @return true when the screen answered (a text drawn or dropped, or a frame).
 */
static bool answer_wait(uint32_t slot, uint32_t ticket, bool *done, uint32_t *at_us, uint32_t *refused)
{
    const uint32_t start    = khal_time_ms();
    bool           answered = false;
    bool           alive    = true;

    while ( !answered && alive )
    {
        const uint32_t spent = khal_time_ms() - start;

        alive = (KODE_SCREEN_BUSY_MS > spent);
        if ( alive )
        {
            alive = khal_sem_wait_timeout(s_wait_sem[slot], KODE_SCREEN_BUSY_MS - spent);
            if ( alive )
            {
                const uint32_t answer = atomic_load(&s_wait_done[slot]);

                answered = ((answer >> WAIT_ANSWER_BITS) == ticket);
                *done    = ((answer & WAIT_ANSWER_DONE) != 0U);
                *at_us   = atomic_load(&s_wait_at[slot]);
                *refused = atomic_load(&s_wait_why[slot]);
                if ( !answered )
                {
                    const uint32_t late  = *refused;
                    const uint32_t bytes = atomic_load(&s_wait_bytes[slot]);

                    /* An answer to a wait that gave up: its refusal is not lost. */
                    if ( 0U != late )
                    {
                        atomic_store(&s_late_why, late);
                    }
                    if ( 0U != bytes )
                    {
                        atomic_store(&s_late_bytes, bytes);
                    }
                }
            }
        }
    }
    return answered;
}

/**
 * @brief Post a line of text for a canvas, if the canvas is one of a kept screen.
 *
 * The screen's lock is held for the post alone, not for the wait.
 *
 * @param c     The caller's canvas.
 * @param x     Column of the text.
 * @param y     Row of its top.
 * @param text  The text, already checked to fit.
 * @param color The colour.
 * @param align Where x sits.
 * @param slot  The caller's slot.
 * @param ticket Out: the text's ticket, which the screen hands back with the slot.
 * @return true when posted; false with the error set.
 */
static bool text_send(kode_canvas_t c, int32_t x, int32_t y, const char *text, kode_color_t color,
                      kode_align_t align, uint32_t slot, uint32_t *ticket)
{
    uint32_t       place = 0U;
    uint32_t       cslot = KODE_SLOT_NONE;
    uint32_t       cgen  = 0U;
    const bool     named = kode_node_split(c, &cslot, &cgen, &place);
    const bool     staged = kode_stage_node_split(c, &cslot, NULL, NULL);
    const uint32_t shade = (color & KODE_TEXT_RGB_MASK) | ((uint32_t)align << KODE_TEXT_ALIGN_SHIFT);
    const kept_t  *k     = NULL;
    bool           ok    = false;

    khal_mutex_lock(s_screen_lock);
    if ( named && (KODE_SCREENS_MAX > cslot) )
    {
        k = s_kept_screens[cslot];
    }
    if ( staged )
    {
        /* A stage canvas: the stage's table knows it. */
        ok = kode_stage_canvas_named(c);
    }
    else if ( named && ((NULL == k) || (cgen != k->gen)) )
    {
        kode_err_set("this canvas belongs to an old screen");
    }
    else if ( (NULL == k) || (1U > place) || (place > k->count)
             || ((uint8_t)KIND_CANVAS != k->kind[place - 1U]) )
    {
        kode_err_set("no such canvas");
    }
    else
    {
        ok = true;
    }
    if ( ok )
    {
        const uint32_t next = (s_wait_ticket + 1U) & WAIT_TICKET_MASK;
        const uint32_t wait = (next << WAIT_SLOT_BITS) | slot;
        send_t         s    = { KODE_SCREEN_OP_DRAW_TEXT, cslot, c, { x, y, (int32_t)shade, (int32_t)wait }, text, NULL, NULL, NULL, NULL, NULL, NULL };

        ok = screen_send(&s);
        if ( ok )
        {
            s_wait_ticket = next;
            *ticket       = next;
        }
    }
    khal_mutex_unlock(s_screen_lock);
    return ok;
}

bool kode_draw_text(kode_canvas_t c, int32_t x, int32_t y, const char *text, kode_color_t color,
                    kode_align_t align)
{
    uint32_t slot = 0U;
    bool     ok   = screen_enter("kode_draw_text");

    if ( ok && (NULL == text) )
    {
        kode_err_set("text is NULL");
        ok = false;
    }
    if ( ok && (strlen(text) >= KODE_WIDGET_TEXT_MAX) )
    {
        kode_text_too_long("text", KODE_WIDGET_TEXT_MAX);
        ok = false;
    }
    ok = ok && kode_draw_coords_ok(x, y);
    if ( ok && (((int32_t)align < (int32_t)KODE_ALIGN_LEFT) || ((int32_t)align > (int32_t)KODE_ALIGN_RIGHT)) )
    {
        kode_err_set("unknown alignment");
        ok = false;
    }
    if ( ok && !kode_retry(&slot_attempt, &slot, KODE_SCREEN_BUSY_MS) )
    {
        kode_err_set("the screen is busy");
        ok = false;
    }
    if ( ok )
    {
        /* No lock is held from here to the end of the wait. */
        uint32_t ticket  = 0U;
        uint32_t at_us   = 0U;
        uint32_t refused = 0U;
        bool     drawn   = false;

        ok = text_send(c, x, y, text, color, align, slot, &ticket);
        if ( ok && !answer_wait(slot, ticket, &drawn, &at_us, &refused) )
        {
            kode_err_set("the screen is busy");
            ok = false;
        }
        else if ( ok && !drawn )
        {
            kode_err_set("the text could not be drawn");
            ok = false;
        }
        else
        {
            /* drawn, or not posted: the error is set */
        }
        atomic_store(&s_wait_busy[slot], false);
    }
    return ok;
}

/**
 * @brief The seconds since the frame before the one a wait returns for; the caller holds s_screen_lock.
 *
 * Two tasks may wait for the same frame, and their answers may come in
 * either order: a frame already returned for counts from the one before it,
 * and an older one than that counts as one refresh. The answer is never 0
 * and never negative.
 *
 * @param at_us The frame this wait returns for.
 * @return Them; one refresh for the app's first frame.
 */
static float frame_dt(uint32_t at_us)
{
    static uint32_t s_frame_at;     /* the newest frame a wait has returned for, us */
    static uint32_t s_frame_before; /* the frame before s_frame_at, us */
    uint32_t        us = KBSP_LCD_FRAME_US;

    if ( !s_frame_known )
    {
        s_frame_at    = at_us;
        s_frame_known = true;
    }
    else if ( at_us == s_frame_at )
    {
        if ( s_frame_two && (s_frame_at != s_frame_before) )
        {
            us = s_frame_at - s_frame_before;
        }
    }
    else if ( kode_time_before(s_frame_at, at_us) )
    {
        us             = at_us - s_frame_at;
        s_frame_before = s_frame_at;
        s_frame_two    = true;
        s_frame_at     = at_us;
    }
    else
    {
        /* An older frame than the newest returned for: one refresh. */
    }
    s_frame_waiter = khal_task_self();
    s_waited_ms    = khal_time_ms();
    return (float)us / FRAME_US_PER_S;
}

/**
 * @brief Say what a frame's answer refused, each once. A label's refused
 *        text, from its bytes, is said first; a refusal word heard with it is
 *        owed to the next wait, one word at a time, and said there unless that
 *        answer brings a new word of its own. A frames' refusal that lasts is
 *        said once. A refused text makes every label post its next text, the
 *        same or not, since which label it was is not said. The screen gives
 *        an answer's refusal to one of the tasks that waited for it.
 * @param refused The answer's refusal word; 0 for none.
 * @param bytes   The refused text's mask, bytes and KODE_STAGE_TEXT_NO_MEMORY; 0 for none.
 */
static void refusal_say(uint32_t refused, uint32_t bytes)
{
    const uint32_t size = bytes & KODE_STAGE_TEXT_BYTES_MASK;
    uint32_t       word = s_refusal_owed;

    /* A word new to this wait, else the one the last wait owes. */
    if ( (0U != refused) && (refused != s_stage_refusal_said) )
    {
        word = refused;
    }
    s_refusal_owed = 0U;

    const uint32_t why = word & KODE_STAGE_REFUSAL_WHY_MASK;

    if ( 0U != bytes )
    {
        kode_stage_label_texts_forget();
        s_refusal_owed = word;
        if ( 0U != (bytes & KODE_STAGE_TEXT_NO_MEMORY) )
        {
            kode_err_set("a label's text was not drawn: no memory was free for its mask of %" PRIu32 " bytes", size);
        }
        else
        {
            kode_err_set("a label's text was not drawn: its mask of %" PRIu32 " bytes is wider or taller than %" PRIu32
                         " pixels", size, (uint32_t)KDRV_COMPOSE_SIDE_MAX);
        }
    }
    else if ( 0U != word )
    {
        if ( kode_stage_refusal_is_frame(why) )
        {
            /* Said once: the frames after it that the same refusal keeps off the glass say nothing. */
            s_stage_refusal_said = word;
            kode_err_set("the frame was not shown: %s", kode_stage_why_text(why));
        }
        else
        {
            kode_err_set("%s", kode_stage_why_text(why));
        }
    }
    else
    {
        /* nothing new to say */
    }
}

float kode_screen_wait_frame(void)
{
    float    dt   = 0.0f;
    uint32_t slot = 0U;
    bool     ok   = screen_enter("kode_screen_wait_frame");

    if ( ok && !kode_retry(&slot_attempt, &slot, KODE_SCREEN_BUSY_MS) )
    {
        kode_err_set("the screen is busy");
        ok = false;
    }
    if ( ok )
    {
        uint32_t ticket  = 0U;
        uint32_t at_us   = 0U;
        uint32_t refused = 0U;
        uint32_t bytes   = 0U;
        bool     came    = false;

        khal_mutex_lock(s_screen_lock);
        /* From the first wait on, the app's property changes wait for a frame. */
        atomic_store(&s_wait_frames, true);
        ticket = (s_wait_ticket + 1U) & WAIT_TICKET_MASK;
        ok     = frame_hand((ticket << WAIT_SLOT_BITS) | slot);
        if ( ok )
        {
            s_wait_ticket = ticket;
        }
        khal_mutex_unlock(s_screen_lock);

        /* No lock is held for the wait. */
        if ( ok )
        {
            ok = answer_wait(slot, ticket, &came, &at_us, &refused);
        }
        if ( ok )
        {
            /* Written before the answer, read while the slot is still this caller's. */
            bytes = atomic_load(&s_wait_bytes[slot]);
            if ( 0U == refused )
            {
                refused = atomic_exchange(&s_late_why, 0U);
            }
            if ( 0U == bytes )
            {
                bytes = atomic_exchange(&s_late_bytes, 0U);
            }
        }
        if ( !ok )
        {
            kode_err_set("the screen is busy");
        }
        atomic_store(&s_wait_busy[slot], false);
        if ( ok )
        {
            khal_mutex_lock(s_screen_lock);
            dt = frame_dt(at_us);
            refusal_say(refused, bytes);
            khal_mutex_unlock(s_screen_lock);
        }
    }
    return dt;
}

/* cppcheck-suppress misra-c2012-8.7 ; the host cases' setup calls it from their own file; the firmware never forgets */
void kode_widget_frame_forget(void)
{
    if ( NULL != s_screen_lock )
    {
        khal_mutex_lock(s_screen_lock);
    }
    atomic_store(&s_wait_frames, false);
    if ( NULL != s_widget_frame )
    {
        khal_free(s_widget_frame);
        s_widget_frame = NULL;
    }
    s_frame_known        = false;
    s_frame_two          = false;
    s_frame_waiter       = NULL;
    s_stage_refusal_said = 0U;
    s_refusal_owed       = 0U;
    atomic_store(&s_late_why, 0U);
    atomic_store(&s_late_bytes, 0U);
    if ( NULL != s_screen_lock )
    {
        khal_mutex_unlock(s_screen_lock);
    }
}

/**
 * @brief The kept screen widget @p p is on, and where; the caller holds s_screen_lock.
 * @param p     The widget.
 * @param slot  Out: the screen's slot.
 * @param place Out: the widget's place, counted from 1.
 * @return The screen; NULL with the error set when no kept screen has such a widget.
 */
static kept_t *widget_find(kode_widget_t p, uint32_t *slot, uint32_t *place)
{
    uint32_t n    = KODE_SLOT_NONE;
    uint32_t at   = 0U;
    uint32_t pgen = 0U;
    kept_t  *k    = NULL;

    if ( kode_node_split(p, &n, &pgen, &at) && (KODE_SCREENS_MAX > n) )
    {
        k = s_kept_screens[n];
    }
    if ( (NULL == k) || (pgen != k->gen) || (1U > at) || (at > k->count)
         || ((uint8_t)KIND_GONE == k->kind[at - 1U]) )
    {
        kode_err_set("no such widget");
        k = NULL;
    }
    else
    {
        *slot  = n;
        *place = at;
    }
    return k;
}

/**
 * @brief Change a widget's text if the screen has it and it can change.
 * @param p    The widget.
 * @param text The new text, already checked against a text's limit.
 * @return true when posted; false with the error set.
 */
static bool widget_set(kode_widget_t p, const char *text)
{
    bool     ok;
    uint32_t slot  = KODE_SLOT_NONE;
    uint32_t place = 0U;

    khal_mutex_lock(s_screen_lock);
    const kept_t *const k = widget_find(p, &slot, &place);

    ok = (NULL != k);
    if ( !ok )
    {
        /* the error is set */
    }
    else if ( (uint8_t)KIND_BUTTON == k->kind[place - 1U] )
    {
        kode_err_set("a button's label cannot change");
        ok = false;
    }
    else if ( (uint8_t)KIND_SWITCH == k->kind[place - 1U] )
    {
        kode_err_set("a switch's label cannot change");
        ok = false;
    }
    else if ( (uint8_t)KIND_SLIDER == k->kind[place - 1U] )
    {
        kode_err_set("a slider's label cannot change");
        ok = false;
    }
    else if ( (uint8_t)KIND_PROGRESS == k->kind[place - 1U] )
    {
        kode_err_set("a progress bar's label cannot change");
        ok = false;
    }
    else if ( (uint8_t)KIND_ICON == k->kind[place - 1U] )
    {
        kode_err_set("an icon has no text");
        ok = false;
    }
    else if ( (uint8_t)KIND_LIST == k->kind[place - 1U] )
    {
        kode_err_set("a list's rows are added with kode_widget_add_row()");
        ok = false;
    }
    else if ( (uint8_t)KIND_CANVAS == k->kind[place - 1U] )
    {
        kode_err_set("a canvas has no text");
        ok = false;
    }
    else if ( (uint8_t)KIND_IMAGE == k->kind[place - 1U] )
    {
        kode_err_set("an image has no text");
        ok = false;
    }
    else if ( ((uint8_t)KIND_VALUE == k->kind[place - 1U])
             && (strlen(text) >= KODE_VALUE_NUMBER_MAX) )
    {
        kode_text_too_long("number", KODE_VALUE_NUMBER_MAX);
        ok = false;
    }
    else
    {
        send_t s = { KODE_SCREEN_OP_SET, slot, place - 1U, { 0, 0, 0, 0 }, text, NULL, NULL, NULL, NULL, NULL, NULL };

        ok = change_send(&s, k->gen);
    }
    khal_mutex_unlock(s_screen_lock);
    return ok;
}

bool kode_widget_add_row(kode_widget_t list, const char *text)
{
    bool ok = screen_enter("kode_widget_add_row");

    if ( ok && (NULL == text) )
    {
        kode_err_set("text is NULL");
        ok = false;
    }
    if ( ok && (strlen(text) >= KODE_WIDGET_TEXT_MAX) )
    {
        kode_text_too_long("text", KODE_WIDGET_TEXT_MAX);
        ok = false;
    }
    if ( ok )
    {
        uint32_t slot  = KODE_SLOT_NONE;
        uint32_t place = 0U;

        khal_mutex_lock(s_screen_lock);
        kept_t *const k = widget_find(list, &slot, &place);

        ok = (NULL != k);
        if ( !ok )
        {
            /* widget_find() said why */
        }
        else if ( (uint8_t)KIND_LIST != k->kind[place - 1U] )
        {
            kode_err_set("this widget is not a list");
            ok = false;
        }
        else if ( KODE_LIST_ROWS_MAX <= (uint32_t)k->rows[place - 1U] )
        {
            kode_err_set("a list holds at most %" PRIu32 " rows", (uint32_t)KODE_LIST_ROWS_MAX);
            ok = false;
        }
        else
        {
            /* A row is the list's shape, not a property: it goes in order with the widgets. */
            send_t s = { KODE_SCREEN_OP_ROW, slot, place - 1U, { (int32_t)k->rows[place - 1U], 0, 0, 0 },
                         text, NULL, NULL, NULL, NULL, NULL, NULL };

            ok = screen_send(&s);
            if ( ok )
            {
                k->rows[place - 1U]++;
            }
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

bool kode_widget_set_text(kode_widget_t p, const char *fmt, ...)
{
    bool ok = screen_enter("kode_widget_set_text");
    char text[KODE_WIDGET_TEXT_MAX];

    if ( ok && (NULL == fmt) )
    {
        kode_err_set("format is NULL");
        ok = false;
    }
    if ( ok )
    {
        /* cppcheck-suppress misra-c2012-17.1 ; the list is handed straight to kode_text_vformat() */
        va_list ap;
        /* cppcheck-suppress misra-c2012-17.1 ; the same list */
        va_start(ap, fmt);
        ok = kode_text_vformat(text, fmt, ap);
        /* cppcheck-suppress misra-c2012-17.1 ; the same list */
        va_end(ap);
    }
    if ( ok )
    {
        ok = widget_set(p, text);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-17.1 ; the list a printf-style call was given, bounded by vsnprintf() */
bool kode_text_vformat(char *text, const char *fmt, va_list ap)
{
    /* cppcheck-suppress misra-c2012-17.1 ; the same list */
    const int32_t n  = (int32_t)vsnprintf(text, KODE_WIDGET_TEXT_MAX, fmt, ap);
    bool          ok = false;

    if ( 0 > n )
    {
        kode_err_set("the format could not be printed");
    }
    else if ( (uint32_t)n >= KODE_WIDGET_TEXT_MAX )
    {
        kode_text_too_long("text", KODE_WIDGET_TEXT_MAX);
    }
    else
    {
        /* It fit whole. */
        ok = true;
    }
    return ok;
}

bool kode_widget_set_color(kode_widget_t p, kode_color_t color)
{
    bool ok = screen_enter("kode_widget_set_color");

    if ( ok )
    {
        uint32_t slot  = KODE_SLOT_NONE;
        uint32_t place = 0U;

        khal_mutex_lock(s_screen_lock);
        const kept_t *const k = widget_find(p, &slot, &place);

        ok = (NULL != k);
        if ( !ok )
        {
            /* the error is set */
        }
        else if ( (uint8_t)KIND_CANVAS == k->kind[place - 1U] )
        {
            kode_err_set("a canvas has no colour of its own");
            ok = false;
        }
        else if ( (uint8_t)KIND_IMAGE == k->kind[place - 1U] )
        {
            kode_err_set("an image has no colour of its own");
            ok = false;
        }
        else if ( (uint8_t)KIND_SWITCH == k->kind[place - 1U] )
        {
            kode_err_set("a switch has no colour of its own");
            ok = false;
        }
        else if ( (uint8_t)KIND_SLIDER == k->kind[place - 1U] )
        {
            kode_err_set("a slider has no colour of its own");
            ok = false;
        }
        else if ( (uint8_t)KIND_PROGRESS == k->kind[place - 1U] )
        {
            kode_err_set("a progress bar has no colour of its own");
            ok = false;
        }
        else if ( (uint8_t)KIND_LIST == k->kind[place - 1U] )
        {
            kode_err_set("a list has no colour of its own");
            ok = false;
        }
        else if ( (uint8_t)KIND_ICON == k->kind[place - 1U] )
        {
            kode_err_set("an icon has no colour of its own");
            ok = false;
        }
        else
        {
            const uint32_t rgb = color & KODE_TEXT_RGB_MASK;
            send_t         s   = { KODE_SCREEN_OP_COLOR, slot, place - 1U,
                                   { (int32_t)rgb, 0, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            ok = change_send(&s, k->gen);
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

void kode_widget_tapped(uint32_t slot, uint32_t gen, uint32_t place)
{
    const uint32_t g = gen & KODE_WIDGET_GEN_MASK;

    if ( (NULL != s_taps) && (KODE_SCREENS_MAX > slot) && (KODE_WIDGETS_MAX > place) )
    {
        uint_least32_t word = atomic_load(&s_taps[slot][place]);
        bool           done = false;

        while ( !done )
        {
            if ( (uint32_t)(word >> TAP_GEN_SHIFT) != g )
            {
                done = true;    /* a tap for an older screen of the slot */
            }
            else
            {
                done = atomic_compare_exchange_weak(&s_taps[slot][place], &word, word | TAP_FLAG);
            }
        }
    }
}

bool kode_widget_was_pressed(kode_widget_t w)
{
    bool pressed = false;
    bool ok      = screen_enter("kode_widget_was_pressed");

    if ( ok )
    {
        uint32_t slot  = KODE_SLOT_NONE;
        uint32_t place = 0U;

        khal_mutex_lock(s_screen_lock);
        const kept_t *const k = widget_find(w, &slot, &place);

        if ( NULL == k )
        {
            /* the error is set */
        }
        else if ( (uint8_t)KIND_BUTTON != k->kind[place - 1U] )
        {
            kode_err_set("this widget is not a button");
        }
        else
        {
            atomic_uint_least32_t *const tap  = &s_taps[slot][place - 1U];
            uint_least32_t               word = atomic_load(tap);

            pressed = ((word & TAP_FLAG) != 0U);
            while ( pressed && !atomic_compare_exchange_weak(tap, &word, word & ~(uint_least32_t)TAP_FLAG) )
            {
                pressed = ((word & TAP_FLAG) != 0U);
            }
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return pressed;
}

void kode_widget_value_changed(uint32_t slot, uint32_t gen, uint32_t place, int32_t value)
{
    const uint32_t g = gen & KODE_WIDGET_GEN_MASK;

    if ( (NULL != s_conn_lock) && (KODE_SCREENS_MAX > slot) && (KODE_WIDGETS_MAX > place) )
    {
        khal_mutex_lock(s_conn_lock);
        kept_t *const k = s_kept_screens[slot];

        /* A finger on an older screen of the slot changes nothing kept now. */
        if ( (NULL != k) && (g == k->gen) )
        {
            k->value[place] = value;
        }
        khal_mutex_unlock(s_conn_lock);
    }
}

/**
 * @brief Whether a widget has a value; the caller holds s_screen_lock.
 * @param kind KIND_* of the widget.
 * @return true for a switch, a slider, a progress bar and a list.
 */
static bool kind_valued(uint8_t kind)
{
    return ((uint8_t)KIND_SWITCH == kind) || ((uint8_t)KIND_SLIDER == kind) || ((uint8_t)KIND_PROGRESS == kind)
           || ((uint8_t)KIND_LIST == kind);
}

/**
 * @brief The value a widget is set to, as the screen shows it; the caller holds s_screen_lock.
 * @param k     The widget's screen.
 * @param i     The widget's place, from 0; one with a value.
 * @param value What the app asked for.
 * @return A switch's 1 for any value but 0; a slider's or a progress bar's value held between its ends;
 *         a list's row held between -1 and its last.
 */
static int32_t value_shown(const kept_t *k, uint32_t i, int32_t value)
{
    int32_t v = value;

    if ( ((uint8_t)KIND_SWITCH == k->kind[i]) && (0 != value) )
    {
        v = 1;
    }
    else if ( ((uint8_t)KIND_SLIDER == k->kind[i]) || ((uint8_t)KIND_PROGRESS == k->kind[i]) )
    {
        v = kode_look_value_clamp(k->lo[i], k->hi[i], value);
    }
    else if ( (uint8_t)KIND_LIST == k->kind[i] )
    {
        v = kode_look_value_clamp(-1, (int32_t)k->rows[i] - 1, value);
    }
    else
    {
        /* as asked */
    }
    return v;
}

bool kode_widget_set_value(kode_widget_t w, int32_t value)
{
    bool ok = screen_enter("kode_widget_set_value");

    if ( ok )
    {
        uint32_t slot  = KODE_SLOT_NONE;
        uint32_t place = 0U;

        khal_mutex_lock(s_screen_lock);
        kept_t *const k = widget_find(w, &slot, &place);

        ok = (NULL != k);
        if ( !ok )
        {
            /* widget_find() said why */
        }
        else if ( !kind_valued(k->kind[place - 1U]) )
        {
            kode_err_set("this widget has no value");
            ok = false;
        }
        else
        {
            const int32_t v = value_shown(k, place - 1U, value);
            send_t        s = { KODE_SCREEN_OP_VALUE_SET, slot, place - 1U, { v, 0, 0, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            ok = change_send(&s, k->gen);
            if ( ok )
            {
                khal_mutex_lock(s_conn_lock);
                k->value[place - 1U] = v;
                khal_mutex_unlock(s_conn_lock);
            }
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

int32_t kode_widget_get_value(kode_widget_t w)
{
    int32_t v = 0;

    if ( screen_enter("kode_widget_get_value") )
    {
        uint32_t slot  = KODE_SLOT_NONE;
        uint32_t place = 0U;

        khal_mutex_lock(s_screen_lock);
        const kept_t *const k = widget_find(w, &slot, &place);

        if ( NULL == k )
        {
            /* widget_find() said why */
        }
        else if ( !kind_valued(k->kind[place - 1U]) )
        {
            kode_err_set("this widget has no value");
        }
        else
        {
            khal_mutex_lock(s_conn_lock);
            v = k->value[place - 1U];
            khal_mutex_unlock(s_conn_lock);
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return v;
}

/**
 * @brief Say that a screen has no such property.
 * @param prop KODE_NODE_PROP_*.
 */
static void root_refuse(uint32_t prop)
{
    if ( KODE_NODE_PROP_LAYER == prop )
    {
        kode_err_set("a screen has no layer");
    }
    else
    {
        kode_err_set("a screen has no visibility");
    }
}

bool kode_node_post(kode_node_t n, uint32_t prop, int32_t a, int32_t b)
{
    uint32_t slot  = KODE_SLOT_NONE;
    uint32_t place = 0U;
    bool     ok    = false;

    khal_mutex_lock(s_screen_lock);
    if ( kode_node_split(n, NULL, NULL, &place) && (KODE_NODE_PLACE_ROOT == place) )
    {
        root_refuse(prop);
    }
    else
    {
        kept_t *const k = widget_find(n, &slot, &place);

        if ( NULL != k )
        {
            send_t s = { KODE_SCREEN_OP_NODE, slot, place - 1U, { (int32_t)prop, a, b, 0 }, "", NULL, NULL, NULL, NULL, NULL, NULL };

            if ( KODE_NODE_PROP_REMOVE == prop )
            {
                /* Removing never waits for a frame: the changes noted go first. */
                ok = screen_send(&s);
            }
            else
            {
                ok = change_send(&s, k->gen);
            }
            if ( ok && (KODE_NODE_PROP_REMOVE == prop) )
            {
                k->kind[place - 1U] = (uint8_t)KIND_GONE;
                (void)memset(k->label[place - 1U], 0, sizeof(k->label[place - 1U]));
                khal_mutex_lock(s_conn_lock);
                conn_row_clear(k, place);
                khal_mutex_unlock(s_conn_lock);
            }
        }
    }
    khal_mutex_unlock(s_screen_lock);
    return ok;
}

bool kode_node_set_visible(kode_node_t n, bool visible)
{
    bool ok = screen_enter("kode_node_set_visible");

    if ( ok )
    {
        int32_t shown = 0;

        if ( visible )
        {
            shown = 1;
        }
        if ( kode_stage_node_split(n, NULL, NULL, NULL) )
        {
            ok = kode_stage_node_set("kode_node_set_visible", n, KODE_NODE_PROP_VISIBLE, shown, 0);
        }
        else
        {
            ok = kode_node_post(n, KODE_NODE_PROP_VISIBLE, shown, 0);
        }
    }
    return ok;
}

bool kode_node_set_layer(kode_node_t n, int32_t layer)
{
    bool ok = screen_enter("kode_node_set_layer");

    if ( ok && kode_stage_node_split(n, NULL, NULL, NULL) )
    {
        ok = kode_stage_node_set("kode_node_set_layer", n, KODE_NODE_PROP_LAYER, layer, 0);
    }
    else if ( ok )
    {
        ok = kode_node_post(n, KODE_NODE_PROP_LAYER, layer, 0);
    }
    else
    {
        /* screen_enter() said why */
    }
    return ok;
}

bool kode_node_remove(kode_node_t n)
{
    uint32_t place = 0U;
    bool     ok    = screen_enter("kode_node_remove");

    if ( ok && kode_node_split(n, NULL, NULL, &place) && (KODE_NODE_PLACE_ROOT == place) )
    {
        ok = kode_screen_remove(n);
    }
    else if ( ok && kode_stage_node_split(n, NULL, NULL, NULL) )
    {
        ok = kode_stage_node_remove("kode_node_remove", n);
    }
    else if ( ok )
    {
        ok = kode_node_post(n, KODE_NODE_PROP_REMOVE, 0, 0);
    }
    else
    {
        /* screen_enter() said why */
    }
    return ok;
}

/** @brief The smallest width or height a placed widget is given, px. */
#define KODE_NODE_SIZE_MIN 1.0f

/** @brief Half a pixel: what rounds a float to the nearest whole one. */
#define PLACE_HALF 0.5f

/**
 * @brief A float in glass pixels as a whole number: rounded to the nearest, halves away from 0.
 * @param v A number within plus or minus KODE_NODE_POSITION_MAX.
 * @return The pixel.
 */
static int32_t glass_px(float v)
{
    int32_t px;

    if ( v < 0.0f )
    {
        px = -(int32_t)(PLACE_HALF - v);
    }
    else
    {
        px = (int32_t)(v + PLACE_HALF);
    }
    return px;
}

/**
 * @brief Whether a position is a number the glass can hold.
 * @param v The coordinate.
 * @return true when it is; false with the error set.
 */
static bool position_ok(float v)
{
    bool ok = !isnan(v);

    if ( !ok )
    {
        kode_err_set("a position is a number");
    }
    else if ( (v > (float)KODE_NODE_POSITION_MAX) || (v < -(float)KODE_NODE_POSITION_MAX) )
    {
        kode_err_set("a position is within %" PRIu32 " pixels of the corner", (uint32_t)KODE_NODE_POSITION_MAX);
        ok = false;
    }
    else
    {
        /* a number within the glass's reach */
    }
    return ok;
}

/**
 * @brief Whether a size is a number the glass can hold.
 * @param v The width or the height.
 * @return true when it is; false with the error set.
 */
static bool widget_extent_ok(float v)
{
    const bool ok = (!isnan(v)) && (v >= KODE_NODE_SIZE_MIN) && (v <= (float)KODE_NODE_POSITION_MAX);

    if ( !ok )
    {
        kode_err_set("a size is a number from 1 to %" PRIu32, (uint32_t)KODE_NODE_POSITION_MAX);
    }
    return ok;
}

/**
 * @brief Whether the two numbers of a position or a size request are good ones.
 * @param prop KODE_NODE_PROP_POSITION or KODE_NODE_PROP_SIZE.
 * @param a    x, or the width.
 * @param b    y, or the height.
 * @return true when they are; false with the error set.
 */
static bool values_ok(uint32_t prop, float a, float b)
{
    bool ok;

    if ( KODE_NODE_PROP_SIZE == prop )
    {
        ok = widget_extent_ok(a) && widget_extent_ok(b);
    }
    else
    {
        ok = position_ok(a) && position_ok(b);
    }
    return ok;
}

/**
 * @brief Place a widget, move it, or size it: the three calls that keep a float on the app's side.
 * @param n        The node.
 * @param prop     KODE_NODE_PROP_POSITION or KODE_NODE_PROP_SIZE.
 * @param a        x (or dx), or the width.
 * @param b        y (or dy), or the height.
 * @param relative true: @p a and @p b are added to the position kept.
 * @return true when posted; false with the error set.
 */
static bool node_place(kode_node_t n, uint32_t prop, float a, float b, bool relative)
{
    uint32_t slot  = KODE_SLOT_NONE;
    uint32_t place = 0U;
    bool     ok    = false;

    khal_mutex_lock(s_screen_lock);
    if ( kode_node_split(n, NULL, NULL, &place) && (KODE_NODE_PLACE_ROOT == place) )
    {
        if ( KODE_NODE_PROP_SIZE == prop )
        {
            kode_err_set("a screen has no size");
        }
        else
        {
            kode_err_set("a screen has no position");
        }
    }
    else
    {
        kept_t *const k = widget_find(n, &slot, &place);

        if ( NULL != k )
        {
            const uint32_t at      = place - 1U;
            const bool     placed  = (0U != ((k->placed >> at) & 1U));
            float          va      = a;
            float          vb      = b;

            if ( relative && placed )
            {
                va += k->x[at];
                vb += k->y[at];
            }
            if ( (relative || (KODE_NODE_PROP_SIZE == prop)) && (!placed) )
            {
                kode_err_set("this widget is laid out");
            }
            else if ( !values_ok(prop, va, vb) )
            {
                /* the error is set */
            }
            else
            {
                send_t s = { KODE_SCREEN_OP_NODE, slot, at, { (int32_t)prop, glass_px(va), glass_px(vb), 0 },
                             "", NULL, NULL, NULL, NULL, NULL, NULL };

                ok = change_send(&s, k->gen);
                if ( ok && (KODE_NODE_PROP_POSITION == prop) )
                {
                    k->placed |= ((uint32_t)1U << at);
                    k->x[at] = va;
                    k->y[at] = vb;
                }
            }
        }
    }
    khal_mutex_unlock(s_screen_lock);
    return ok;
}

/**
 * @brief Place a stage node, or size it: any finite numbers, in stage pixels.
 * @param who  The public call, for its errors.
 * @param n    A stage node's handle.
 * @param prop KODE_NODE_PROP_POSITION or KODE_NODE_PROP_SIZE.
 * @param a    x, or the width or run across.
 * @param b    y, or the height or run down.
 * @return true when posted or noted; false with the error set.
 */
static bool stage_place(const char *who, kode_node_t n, uint32_t prop, float a, float b)
{
    bool ok = (0 != isfinite(a)) && (0 != isfinite(b));

    if ( ok )
    {
        ok = kode_stage_node_setf(who, n, prop, a, b);
    }
    else if ( KODE_NODE_PROP_SIZE == prop )
    {
        kode_err_set("a size is a finite number");
    }
    else
    {
        kode_err_set("a position is a number");
    }
    return ok;
}

/**
 * @brief Move a stage node by a distance.
 * @param who The public call, for its errors.
 * @param n   A stage node's handle.
 * @param dx  Stage pixels to the right.
 * @param dy  Stage pixels down.
 * @return true when posted or noted; false with the error set.
 */
static bool stage_move(const char *who, kode_node_t n, float dx, float dy)
{
    bool ok = (0 != isfinite(dx)) && (0 != isfinite(dy));

    if ( ok )
    {
        ok = kode_stage_node_move(who, n, dx, dy);
    }
    else
    {
        kode_err_set("a position is a number");
    }
    return ok;
}

bool kode_node_set_position(kode_node_t n, float x, float y)
{
    bool ok = screen_enter("kode_node_set_position");

    if ( ok && kode_stage_node_split(n, NULL, NULL, NULL) )
    {
        ok = stage_place("kode_node_set_position", n, KODE_NODE_PROP_POSITION, x, y);
    }
    else if ( ok )
    {
        ok = node_place(n, KODE_NODE_PROP_POSITION, x, y, false);
    }
    else
    {
        /* screen_enter() said why */
    }
    return ok;
}

bool kode_node_move(kode_node_t n, float dx, float dy)
{
    bool ok = screen_enter("kode_node_move");

    if ( ok && kode_stage_node_split(n, NULL, NULL, NULL) )
    {
        ok = stage_move("kode_node_move", n, dx, dy);
    }
    else if ( ok )
    {
        ok = node_place(n, KODE_NODE_PROP_POSITION, dx, dy, true);
    }
    else
    {
        /* screen_enter() said why */
    }
    return ok;
}

bool kode_node_set_size(kode_node_t n, float w, float h)
{
    bool ok = screen_enter("kode_node_set_size");

    if ( ok && kode_stage_node_split(n, NULL, NULL, NULL) )
    {
        ok = stage_place("kode_node_set_size", n, KODE_NODE_PROP_SIZE, w, h);
    }
    else if ( ok )
    {
        ok = node_place(n, KODE_NODE_PROP_SIZE, w, h, false);
    }
    else
    {
        /* screen_enter() said why */
    }
    return ok;
}

/**
 * @brief Read where a placed widget stands.
 * @param n     The node.
 * @param which 0 for x, 1 for y.
 * @return The coordinate; 0 with the error set when the widget is laid out or is none.
 */
static float node_coord(kode_node_t n, uint32_t which)
{
    uint32_t slot  = KODE_SLOT_NONE;
    uint32_t place = 0U;
    float    v     = 0.0f;

    khal_mutex_lock(s_screen_lock);
    if ( kode_node_split(n, NULL, NULL, &place) && (KODE_NODE_PLACE_ROOT == place) )
    {
        kode_err_set("a screen has no position");
    }
    else
    {
        const kept_t *const k = widget_find(n, &slot, &place);

        if ( NULL == k )
        {
            /* widget_find() said why */
        }
        else if ( 0U == ((k->placed >> (place - 1U)) & 1U) )
        {
            kode_err_set("this widget is laid out");
        }
        else if ( 0U == which )
        {
            v = k->x[place - 1U];
        }
        else
        {
            v = k->y[place - 1U];
        }
    }
    khal_mutex_unlock(s_screen_lock);
    return v;
}

/**
 * @brief Read where a stage node stands.
 * @param who   The public call, for its errors.
 * @param n     A stage node's handle.
 * @param which 0 for x, 1 for y.
 * @return The coordinate; 0 with the error set when it names no node.
 */
static float stage_coord(const char *who, kode_node_t n, uint32_t which)
{
    float x = 0.0f;
    float y = 0.0f;
    float v = 0.0f;

    if ( kode_stage_node_at(who, n, &x, &y) )
    {
        v = x;
        if ( 0U != which )
        {
            v = y;
        }
    }
    return v;
}

float kode_node_get_x(kode_node_t n)
{
    float v = 0.0f;

    if ( !screen_enter("kode_node_get_x") )
    {
        /* screen_enter() said why */
    }
    else if ( kode_stage_node_split(n, NULL, NULL, NULL) )
    {
        v = stage_coord("kode_node_get_x", n, 0U);
    }
    else
    {
        v = node_coord(n, 0U);
    }
    return v;
}

float kode_node_get_y(kode_node_t n)
{
    float v = 0.0f;

    if ( !screen_enter("kode_node_get_y") )
    {
        /* screen_enter() said why */
    }
    else if ( kode_stage_node_split(n, NULL, NULL, NULL) )
    {
        v = stage_coord("kode_node_get_y", n, 1U);
    }
    else
    {
        v = node_coord(n, 1U);
    }
    return v;
}

/**
 * @brief The index of the signal whose event @p name is, any case.
 * @param name What the caller typed.
 * @return Its index; SIGNAL_NONE for a name no signal has.
 */
static uint32_t signal_find(const char *name)
{
    uint32_t found = SIGNAL_NONE;

    for ( uint32_t i = 0U; (SIGNALS > i) && (SIGNAL_NONE == found); i++ )
    {
        if ( kode_name_is(name, s_signals[i]) )
        {
            found = i;
        }
    }
    return found;
}

/**
 * @brief The first signal a node sends and the one past its last.
 * @param root  The node is a screen.
 * @param stage The node is a stage node.
 * @param first Out: the index of its first signal.
 * @return The index past its last.
 */
static uint32_t signal_range(bool root, bool stage, uint32_t *first)
{
    uint32_t past = SIGNAL_SCREEN;

    *first = 0U;
    if ( stage )
    {
        *first = SIGNAL_STAGE;
        past   = SIGNALS;
    }
    else if ( root )
    {
        *first = SIGNAL_SCREEN;
        past   = SIGNAL_STAGE;
    }
    else
    {
        /* a widget's */
    }
    return past;
}

/**
 * @brief The row of a connection: the node checked, the signal one it sends; the caller holds s_screen_lock.
 * @param n      The node.
 * @param signal What the caller typed.
 * @param row    Out: the node's row, KODE_NODE_PLACE_ROOT for a screen.
 * @param sig    Out: the signal's index.
 * @param gen    Out: a stage node's generation; 0 for a screen or a widget.
 * @return The node's screen; NULL with the error set.
 */
static kept_t *connection_find(kode_node_t n, const char *signal, uint32_t *row, uint32_t *sig, uint32_t *gen)
{
    uint32_t   slot  = KODE_SLOT_NONE;
    uint32_t   at    = KODE_WIDGETS_MAX;
    uint32_t   sgen  = 0U;
    const bool stage = kode_stage_node_split(n, &slot, &sgen, &at);
    const bool root  = kode_node_split(n, NULL, NULL, &at) && (KODE_NODE_PLACE_ROOT == at);
    kept_t    *k     = NULL;
    uint32_t   kind  = (uint32_t)KSTAGE_NODE_KIND_COUNT;

    if ( stage )
    {
        if ( kode_stage_node_kind(n, &kind) )
        {
            /* A node the app's side holds is of a kept screen. */
            k = s_kept_screens[slot];
            at += NODE_PLACES;
            if ( NULL == k )
            {
                kode_err_set("no such stage node");
            }
        }
    }
    else if ( root )
    {
        k = screen_named(n, &slot);
    }
    else
    {
        k = widget_find(n, &slot, &at);
    }
    if ( (NULL != k) && (NULL == signal) )
    {
        kode_err_set("signal is NULL");
        k = NULL;
    }
    if ( NULL != k )
    {
        const uint32_t i     = signal_find(signal);
        uint32_t       first = 0U;
        const uint32_t past  = signal_range(root, stage, &first);

        if ( SIGNAL_NONE == i )
        {
            kode_err_set("unknown signal '%s'", signal);
            k = NULL;
        }
        else if ( (first > i) || (past <= i) )
        {
            const char *who = "a widget";

            if ( stage )
            {
                who = "a stage node";
            }
            else if ( root )
            {
                who = "a screen";
            }
            else
            {
                /* a widget */
            }
            kode_err_set("%s does not send '%s'", who, s_signals[i]);
            k = NULL;
        }
        else if ( (uint32_t)KSTAGE_NODE_GROUP == kind )
        {
            /* kstage_hit() never finds a group. */
            kode_err_set("a group is not touched: connect its children");
            k = NULL;
        }
        else if ( (uint32_t)KSTAGE_NODE_LINE == kind )
        {
            /* kstage_hit() never finds a line. */
            kode_err_set("a line is not touched");
            k = NULL;
        }
        else
        {
            *row = at;
            *sig = i;
            *gen = sgen;
        }
    }
    return k;
}

bool kode_node_connect(kode_node_t n, const char *signal, kode_listener_t fn)
{
    bool ok = screen_enter("kode_node_connect");

    if ( ok && (NULL == fn) )
    {
        kode_err_set("listener is NULL");
        ok = false;
    }
    if ( ok )
    {
        uint32_t row = 0U;
        uint32_t sig = SIGNAL_NONE;
        uint32_t gen = 0U;

        khal_mutex_lock(s_screen_lock);
        kept_t *const k = connection_find(n, signal, &row, &sig, &gen);

        ok = (NULL != k);
        if ( ok )
        {
            khal_mutex_lock(s_conn_lock);
            k->conn[conn_cell(row, sig)] = fn;
            if ( NODE_PLACES <= row )
            {
                k->stage_gen[row - NODE_PLACES] = gen;
            }
            khal_mutex_unlock(s_conn_lock);
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

bool kode_node_disconnect(kode_node_t n, const char *signal)
{
    bool ok = screen_enter("kode_node_disconnect");

    if ( ok )
    {
        uint32_t row = 0U;
        uint32_t sig = SIGNAL_NONE;
        uint32_t gen = 0U;

        khal_mutex_lock(s_screen_lock);
        kept_t *const k = connection_find(n, signal, &row, &sig, &gen);

        ok = (NULL != k);
        if ( ok )
        {
            khal_mutex_lock(s_conn_lock);
            ok = (NULL != k->conn[conn_cell(row, sig)]);
            k->conn[conn_cell(row, sig)] = NULL;
            khal_mutex_unlock(s_conn_lock);
            if ( !ok )
            {
                kode_err_set("no listener is connected to '%s' of this node", s_signals[sig]);
            }
        }
        khal_mutex_unlock(s_screen_lock);
    }
    return ok;
}

kode_listener_t kode_node_connection(uint32_t node, const char *name)
{
    uint32_t        slot  = KODE_SLOT_NONE;
    uint32_t        gen   = 0U;
    uint32_t        place = KODE_WIDGETS_MAX;
    uint32_t        row   = CONN_ROWS;
    const uint32_t  sig   = signal_find(name);
    kode_listener_t fn    = NULL;

    if ( kode_stage_node_split(node, &slot, &gen, &place) )
    {
        row = NODE_PLACES + place;
    }
    else if ( kode_node_split(node, &slot, &gen, &place) && (NODE_PLACES > place) )
    {
        row = place;
    }
    else
    {
        /* names nothing */
    }
    const uint32_t pos = conn_cell(row, sig);

    if ( (NULL != s_conn_lock) && (CONN_CELLS > pos) && (KODE_SCREENS_MAX > slot) )
    {
        khal_mutex_lock(s_conn_lock);
        const kept_t *const k = s_kept_screens[slot];

        /* The screen the node was made on, or the stage node a row was connected for;
         * a node removed has no connection left. */
        if ( (NULL != k) && (NODE_PLACES <= row) )
        {
            if ( gen == k->stage_gen[row - NODE_PLACES] )
            {
                fn = k->conn[pos];
            }
        }
        else if ( (NULL != k) && (gen == k->gen) )
        {
            fn = k->conn[pos];
        }
        else
        {
            /* gone */
        }
        khal_mutex_unlock(s_conn_lock);
    }
    return fn;
}

void kode_widget_stage_dropped(uint32_t slot, uint32_t place)
{
    if ( (KODE_SCREENS_MAX > slot) && (KODE_STAGE_NODES_MAX > place) && (NULL != s_conn_lock) )
    {
        khal_mutex_lock(s_conn_lock);
        kept_t *const k = s_kept_screens[slot];

        if ( NULL != k )
        {
            conn_row_clear(k, NODE_PLACES + place);
            k->stage_gen[place] = 0U;
        }
        khal_mutex_unlock(s_conn_lock);
    }
}
