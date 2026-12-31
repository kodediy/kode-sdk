/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_compass.c
 * @brief kode_mag_calibrate(): the guided sweep of the field and its fit.
 */
#include "kode.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "khal_system.h"
#include "kode_card.h"
#include "kode_internal.h"
#include "kode_log.h"
#include "kode_sys.h"
#include "kode_screen_priv.h"

#define TAG "kode.compass"

#define COMPASS_PERCENT        100U    /**< All of it: every span agrees with the widest, or the compass is ready. */
#define COMPASS_UNDONE         99U     /**< The most the sheet shows before the sweep is complete. */
#define COMPASS_ASK            KODE_CARD_ASK    /**< What the sheet asks.       */
#define COMPASS_AWAY           KODE_CARD_METAL  /**< What it asks once the readings are off one sphere. */
#define COMPASS_DONE           KODE_CARD_READY  /**< What it says on success. */
#define COMPASS_AGAIN          KODE_CARD_FAILED /**< A failure that turning again cannot mend. */
#define COMPASS_AGAIN_MORE     KODE_CARD_MORE   /**< After a thin sweep.        */
#define COMPASS_AGAIN_FAST     KODE_CARD_MORE   /**< After one still growing.   */
#define COMPASS_AGAIN_AWAY     KODE_CARD_AWAY   /**< After one off one sphere. */
#define COMPASS_CANCELLED      "the calibration was cancelled" /**< The error of a sweep the user left. */
#define COMPASS_NOT_ENOUGH     "not enough directions were covered"   /**< The error of a thin sweep. */
#define COMPASS_UNSETTLED      "the Dot was still reaching new directions when the time ran out; keep turning it" /**< Still growing at the limit. */
#define COMPASS_NOT_ROUND      "the readings did not form a sphere: turn the Dot in every direction, away from metal and computers" /**< Spans complete, readings off one sphere. */
#define COMPASS_NO_MEMORY      "no memory for the calibration"        /**< The readings' block was refused. */
#define COMPASS_OUT_OF_RANGE   "the field is too strong to calibrate" /**< The error of a fit past the limits. */
#define COMPASS_GONE           ""                                     /**< What takes the sheet down. */
#define COMPASS_WHY_MAX        128U    /**< Bytes of the error kept across the last words. */
#define COMPASS_READS_ALIGN    4U      /**< Alignment of the readings' block.                    */
#define COMPASS_HALF           0.5F    /**< A range's middle and half width are half its ends' sum and gap. */
#define COMPASS_LEN_BINS       200U    /**< Lengths counted in steps of 1 % of the field, up to twice it. */

_Static_assert(COMPASS_LEN_BINS == (2U * COMPASS_PERCENT), "lengths up to twice the field, 1 % a step");

/** @brief The presses BOT and TOP had when the card on the glass went up. */
typedef struct {
    uint32_t bot; /**< BOT leaves a card.           */
    uint32_t top; /**< TOP takes what a card offers. */
} keys_t;

/**
 * @brief Count the presses from now.
 * @param k Out: the counts.
 */
static void keys_arm(keys_t *k)
{
    k->bot = kode_sys_button_read_presses(KODE_SYS_BUTTON_BOT);
    k->top = kode_sys_button_read_presses(KODE_SYS_BUTTON_TOP);
}

/**
 * @brief What the user chose on the card: with a finger, or BOT for the way out
 *        and TOP for the card's action.
 * @param k    keys_arm()'s counts.
 * @param card The card up.
 * @return KODE_CARD_LEFT, KODE_CARD_RIGHT, or 0 for nothing yet.
 */
static uint32_t card_chosen(const keys_t *k, const kode_card_t *card)
{
    uint32_t       chosen  = kode_screen_compass_answer();
    const uint32_t buttons = kode_card_buttons(card);

    if ( (0U == chosen) && (kode_sys_button_read_presses(KODE_SYS_BUTTON_BOT) != k->bot) )
    {
        chosen = KODE_CARD_LEFT;
    }
    if ( (0U == chosen) && (kode_sys_button_read_presses(KODE_SYS_BUTTON_TOP) != k->top) )
    {
        if ( KODE_CARD_RIGHT <= buttons )
        {
            chosen = KODE_CARD_RIGHT;
        }
        else if ( NULL == card->line )
        {
            chosen = KODE_CARD_LEFT; /* a lone "OK" */
        }
        else
        {
            /* the sweep's way out is BOT's alone */
        }
    }
    return chosen;
}

/** @brief The least and greatest reading on each axis, and when a span last grew. */
typedef struct {
    int32_t  lo[KDRV_QMC5883P_AXES];    /**< Least, mG.                              */
    int32_t  hi[KDRV_QMC5883P_AXES];    /**< Greatest, mG.                           */
    int32_t  mark[KDRV_QMC5883P_AXES];  /**< The spans when one last grew, mG.       */
    uint32_t grew_ms;                   /**< kode_sys_time_ms() of that growth.       */
    int16_t *kept;                      /**< The readings, KDRV_QMC5883P_AXES each.  */
    uint32_t n;                         /**< Readings kept, up to KODE_COMPASS_READS_MAX. */
    uint32_t shown;                     /**< The progress on the sheet, per cent.    */
    bool     unround;                   /**< Complete spans have met readings off one sphere. */
    const char *again;                  /**< What the sheet says if the sweep fails. */
} sweep_t;

/** @brief Start a sweep that has seen nothing. */
static void sweep_start(sweep_t *s, uint32_t now)
{
    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        s->lo[i]   = INT32_MAX;
        s->hi[i]   = INT32_MIN;
        s->mark[i] = 0;
    }
    s->grew_ms = now;
    s->n       = 0U;
    s->shown   = 0U;
    s->unround = false;
    s->again   = COMPASS_AGAIN;
}

/** @brief The range axis @p i has covered, mG; 0 before its first reading. */
static int32_t sweep_axis(const sweep_t *s, uint32_t i)
{
    int32_t span = 0;

    if ( s->hi[i] >= s->lo[i] )
    {
        span = s->hi[i] - s->lo[i];
    }
    return span;
}

/** @brief Take one reading into the sweep, noting when a span grows past its mark. */
static void sweep_add(sweep_t *s, const int32_t mg[KDRV_QMC5883P_AXES], uint32_t now)
{
    bool grew = false;

    if ( KODE_COMPASS_READS_MAX > s->n )
    {
        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            int32_t v = mg[i];

            if ( INT16_MAX < v )
            {
                v = INT16_MAX;
            }
            if ( INT16_MIN > v )
            {
                v = INT16_MIN;
            }
            s->kept[(s->n * KDRV_QMC5883P_AXES) + i] = (int16_t)v;
        }
        s->n++;
    }
    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        if ( mg[i] < s->lo[i] )
        {
            s->lo[i] = mg[i];
        }
        if ( mg[i] > s->hi[i] )
        {
            s->hi[i] = mg[i];
        }
        if ( sweep_axis(s, i) > (s->mark[i] + KODE_COMPASS_GROWTH_MG) )
        {
            grew = true;
        }
    }
    if ( grew )
    {
        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            s->mark[i] = sweep_axis(s, i);
        }
        s->grew_ms = now;
    }
}

/**
 * @brief How far the spans agree, per cent of KODE_COMPASS_AGREE_PCT.
 *
 * The widest span is twice the field; 0 until it reaches KODE_COMPASS_SPAN_MIN_MG.
 * Readings are 16-bit, so no product overflows.
 */
static uint32_t sweep_percent(const sweep_t *s)
{
    int32_t  least = INT32_MAX;
    int32_t  most  = 0;
    uint32_t pct   = 0U;

    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        const int32_t span = sweep_axis(s, i);

        if ( span < least )
        {
            least = span;
        }
        if ( span > most )
        {
            most = span;
        }
    }
    if ( KODE_COMPASS_SPAN_MIN_MG <= most )
    {
        pct = ((uint32_t)least * COMPASS_PERCENT * COMPASS_PERCENT) / ((uint32_t)most * KODE_COMPASS_AGREE_PCT);
        if ( COMPASS_PERCENT < pct )
        {
            pct = COMPASS_PERCENT;
        }
    }
    return pct;
}

/**
 * @brief Whether the readings lie on one sphere about the sweep's centre.
 *
 * Each reading, centred on the middle of each axis's range and divided by its
 * half range, has a length; a sweep that covered every direction in an even
 * field gives them all the same, a partial cover or a bent field does not.
 * The lengths are counted in steps of 1 % of the field, and the band of
 * KODE_COMPASS_ROUND_PCT steps that holds the most must hold
 * KODE_COMPASS_ROUND_SHARE_PCT of the readings.
 *
 * @param s The sweep.
 * @return true when that band holds them.
 */
static bool sweep_round(const sweep_t *s)
{
    float    centre[KDRV_QMC5883P_AXES];
    float    half[KDRV_QMC5883P_AXES];
    uint16_t bins[COMPASS_LEN_BINS];
    uint32_t in   = 0U;
    uint32_t most = 0U;
    bool     ok   = (0U < s->n);

    (void)memset(bins, 0, sizeof(bins));
    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        centre[i] = ((float)s->lo[i] + (float)s->hi[i]) * COMPASS_HALF;
        half[i]   = ((float)s->hi[i] - (float)s->lo[i]) * COMPASS_HALF;
        if ( 0.0F >= half[i] )
        {
            ok = false;
        }
    }
    for ( uint32_t k = 0U; ok && (k < s->n); k++ )
    {
        float sum = 0.0F;

        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            const float d = ((float)s->kept[(k * KDRV_QMC5883P_AXES) + i] - centre[i]) / half[i];

            sum += d * d;
        }
        const float at = sqrtf(sum) * (float)COMPASS_PERCENT;

        if ( (float)COMPASS_LEN_BINS > at )
        {
            bins[(uint32_t)at]++;
        }
    }
    for ( uint32_t b = 0U; ok && (COMPASS_LEN_BINS > b); b++ )
    {
        in += bins[b];
        if ( KODE_COMPASS_ROUND_PCT <= b )
        {
            in -= bins[b - KODE_COMPASS_ROUND_PCT];
        }
        if ( in > most )
        {
            most = in;
        }
    }
    if ( ok )
    {
        ok = (most * COMPASS_PERCENT) >= (s->n * KODE_COMPASS_ROUND_SHARE_PCT);
    }
    return ok;
}

/**
 * @brief How far along the sweep is, per cent: COMPASS_UNDONE at most.
 *
 * The spans' agreement gives up to KODE_COMPASS_COVER_PCT; once they agree, the
 * time since one last grew gives the rest.
 *
 * @param s   The sweep.
 * @param now kode_sys_time_ms().
 * @return The progress; it falls back when a span grows.
 */
static uint32_t sweep_progress(const sweep_t *s, uint32_t now)
{
    const uint32_t agree = sweep_percent(s);
    uint32_t       pct   = (agree * KODE_COMPASS_COVER_PCT) / COMPASS_PERCENT;

    if ( COMPASS_PERCENT == agree )
    {
        pct += ((now - s->grew_ms) * (COMPASS_PERCENT - KODE_COMPASS_COVER_PCT)) / KODE_COMPASS_SETTLE_MS;
    }
    if ( COMPASS_UNDONE < pct )
    {
        pct = COMPASS_UNDONE;
    }
    return pct;
}

/**
 * @brief Show the sweep's progress, which never falls, and what to do.
 * @param s     The sweep.
 * @param now   kode_sys_time_ms().
 * @param words What to do has changed: show it even if the progress did not grow.
 */
static void sheet_progress(sweep_t *s, uint32_t now, bool words)
{
    const uint32_t pct   = sweep_progress(s, now);
    bool           fresh = words;

    if ( pct > s->shown )
    {
        s->shown = pct;
        fresh    = true;
    }
    if ( fresh && s->unround )
    {
        (void)kode_screen_compass(COMPASS_AWAY, s->shown);
    }
    else if ( fresh )
    {
        (void)kode_screen_compass(COMPASS_ASK, s->shown);
    }
    else
    {
        /* the sheet says it already */
    }
}

/**
 * @brief Read the field until the spans agree and have settled and the readings
 *        lie on one sphere, or the time is up.
 * @param io   The readings.
 * @param s    The sweep, started.
 * @param done Out: true when the sweep was complete in time.
 * @param keys The buttons when the card went up.
 * @param left Out: true when the user left the card, which ends the sweep.
 * @return false when a reading failed, with the error set.
 */
static bool sweep_collect(const kode_compass_io_t *io, sweep_t *s, bool *done, const keys_t *keys, bool *left)
{
    const uint32_t start = kode_sys_time_ms();
    bool           ok    = true;
    bool           more  = true;

    *done = false;
    *left = false;
    while ( ok && more && (!*left) )
    {
        int32_t mg[KDRV_QMC5883P_AXES];

        ok = io->read(mg);
        if ( ok )
        {
            const uint32_t now   = kode_sys_time_ms();
            bool           words = false;

            sweep_add(s, mg, now);
            *done = false;
            if ( (COMPASS_PERCENT == sweep_percent(s)) && ((now - s->grew_ms) >= KODE_COMPASS_SETTLE_MS) )
            {
                *done = sweep_round(s);
                if ( !*done )
                {
                    words      = !s->unround;
                    s->unround = true;
                }
            }
            sheet_progress(s, now, words);
            more  = (!*done) && ((now - start) < KODE_MAG_CALIBRATE_MS) && (KODE_COMPASS_READS_MAX > s->n);
            if ( more )
            {
                kode_delay(KODE_COMPASS_STEP_MS);
            }
        }
        *left = (KODE_CARD_LEFT == card_chosen(keys, kode_card_of(COMPASS_ASK)));
    }
    return ok;
}

/**
 * @brief Keep what a complete sweep gives, or say why the sweep was not.
 * @param io   The store.
 * @param s    The sweep; what the sheet says of it when it was not complete.
 * @param done The sweep was complete in time.
 * @return false with the error set when it was not, or the fit or the store refused.
 */
static bool sweep_keep(const kode_compass_io_t *io, sweep_t *s, bool done)
{
    kdrv_qmc5883p_cal_t corr;
    bool                ok = false;

    if ( !done )
    {
        if ( sweep_percent(s) < COMPASS_PERCENT )
        {
            kode_err_set(COMPASS_NOT_ENOUGH);
            s->again = COMPASS_AGAIN_MORE;
        }
        else if ( s->unround )
        {
            kode_err_set(COMPASS_NOT_ROUND);
            s->again = COMPASS_AGAIN_AWAY;
        }
        else
        {
            kode_err_set(COMPASS_UNSETTLED);
            s->again = COMPASS_AGAIN_FAST;
        }
    }
    else if ( kdrv_qmc5883p_cal_fit(s->lo, s->hi, &corr) != KODE_OK )
    {
        kode_err_set(COMPASS_OUT_OF_RANGE);
    }
    else
    {
        ok = io->store(&corr);
    }
    return ok;
}

/** @brief Take the sheet down. */
static void sheet_down(void)
{
    if ( !kode_screen_compass(COMPASS_GONE, 0U) )
    {
        KLOG_W(TAG, "the calibration's sheet stays up: %s", kode_error());
    }
}

/**
 * @brief Leave the sheet's last words up for a while, then take it down.
 * @param words What it says.
 * @param pct   The progress, per cent.
 * @param ms    How long it says it, ms.
 */
static void sheet_end(const char *words, uint32_t pct, uint32_t ms)
{
    (void)kode_screen_compass(words, pct);
    kode_delay(ms);
    sheet_down();
}

/**
 * @brief Say why the sweep failed and wait for the user, KODE_COMPASS_ANSWER_MS at most.
 * @param words The failure's card.
 * @param pct   The progress, per cent.
 * @return true when the user asked for another sweep; false with the sheet down.
 */
static bool sheet_ask(const char *words, uint32_t pct)
{
    const kode_card_t *const card   = kode_card_of(words);
    uint32_t                 chosen = 0U;
    keys_t                   keys;

    keys_arm(&keys);
    if ( kode_screen_compass(words, pct) )
    {
        const uint32_t start = kode_sys_time_ms();

        while ( (0U == chosen) && (KODE_COMPASS_ANSWER_MS > (kode_sys_time_ms() - start)) )
        {
            kode_delay(KODE_COMPASS_STEP_MS);
            chosen = card_chosen(&keys, card);
        }
    }
    if ( KODE_CARD_RIGHT != chosen )
    {
        sheet_down();
    }
    return KODE_CARD_RIGHT == chosen;
}

/**
 * @brief One sweep, from its card to the user's last word on it.
 * @param io    The readings and the store.
 * @param again Out: true when the user asked for another.
 * @return true when the calibration was stored; false with the task's error set.
 */
static bool compass_try(const kode_compass_io_t *io, bool *again)
{
    bool ok = false;

    *again = false;
    if ( kode_screen_compass(COMPASS_ASK, 0U) )
    {
        sweep_t sweep;
        bool    done = false;
        bool    left = false;
        char    why[COMPASS_WHY_MAX];
        keys_t  keys;

        kode_buttons_hold(KODE_BUTTONS_COMPASS, true);
        keys_arm(&keys);
        sweep_start(&sweep, kode_sys_time_ms());
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is readings */
        sweep.kept = (int16_t *)khal_alloc_psram(COMPASS_READS_ALIGN, sizeof(int16_t) * KDRV_QMC5883P_AXES
                                                 * KODE_COMPASS_READS_MAX);
        if ( NULL == sweep.kept )
        {
            kode_err_set(COMPASS_NO_MEMORY);
        }
        else
        {
            ok = sweep_collect(io, &sweep, &done, &keys, &left) && (!left) && sweep_keep(io, &sweep, done);
            khal_free(sweep.kept);
        }
        if ( left )
        {
            kode_err_quiet("%s", COMPASS_CANCELLED);
        }
        /* The last words and the delay clear the task's error, so the reason is kept across them. */
        (void)snprintf(why, sizeof(why), "%s", kode_error());
        if ( ok )
        {
            sheet_end(COMPASS_DONE, COMPASS_PERCENT, KODE_COMPASS_RESULT_MS);
            (void)kode_enter(KODE_COMPASS_WHO);   /* the call worked: no error, whatever the words met */
        }
        else
        {
            if ( left )
            {
                sheet_down();
            }
            else
            {
                *again = sheet_ask(sweep.again, sweep.shown);
            }
            kode_err_quiet("%s", why);   /* said when it was set */
        }
        kode_buttons_hold(KODE_BUTTONS_COMPASS, false);
    }
    return ok;
}

bool kode_compass_run(const kode_compass_io_t *io)
{
    bool again = false;
    bool ok    = compass_try(io, &again);

    while ( again )
    {
        ok = compass_try(io, &again);
    }
    return ok;
}

/** @brief One raw reading, under the name of kode_mag_calibrate(). */
static bool compass_read(int32_t mg[KDRV_QMC5883P_AXES])
{
    return kode_mag_raw_read(KODE_COMPASS_WHO, mg);
}

/** @brief Keep the calibration, under the name of kode_mag_calibrate(). */
static bool compass_store(const kdrv_qmc5883p_cal_t *corr)
{
    return kode_mag_cal_store(KODE_COMPASS_WHO, corr);
}

bool kode_mag_calibrate(void)
{
    static const kode_compass_io_t io = { &compass_read, &compass_store };

    return kode_compass_run(&io);
}
