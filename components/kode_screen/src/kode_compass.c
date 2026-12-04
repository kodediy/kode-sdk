/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_compass.c
 * @brief kode_mag_calibrate(): the guided sweep of the field and the sphere fitted to it.
 */
#include "kode.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "kcompass.h"
#include "khal_system.h"
#include "kode_log.h"
#include "kode_screen_priv.h"

#define TAG "kode.compass"

#define COMPASS_PERCENT        100U    /**< All of it: the compass is ready. */
#define COMPASS_UNDONE         99U     /**< The most the sheet shows before the sweep is complete. */
#define COMPASS_TENTHS         10U     /**< The shares of the sheet's progress add up to this. */
#define COMPASS_ASK            "Turn the Dot in every direction"      /**< What the sheet asks.       */
#define COMPASS_AWAY           "Keep turning, away from metal and computers" /**< What it asks while the readings are off one sphere. */
#define COMPASS_DONE           "Compass ready"                        /**< What it says on success. */
#define COMPASS_AGAIN          "Try again"                            /**< And when it failed.      */
#define COMPASS_AGAIN_MORE     "Try again, in more directions"        /**< After a thin sweep.        */
#define COMPASS_AGAIN_AWAY     "Try again, away from metal and computers" /**< After one off one sphere. */
#define COMPASS_NOT_ENOUGH     "not enough directions were covered"   /**< The error of a thin sweep. */
#define COMPASS_NOT_ROUND      "the readings did not form a sphere: turn the Dot in every direction, away from metal and computers" /**< Enough directions, readings off one sphere. */
#define COMPASS_NO_MEMORY      "no memory for the calibration"        /**< The readings' block was refused. */
#define COMPASS_OUT_OF_RANGE   "the field is too strong to calibrate" /**< The error of a fit past the limits. */
#define COMPASS_GONE           ""                                     /**< What takes the sheet down. */
#define COMPASS_WHY_MAX        128U    /**< Bytes of the error kept across the last words. */
#define COMPASS_READS_ALIGN    4U      /**< Alignment of the readings' block.                    */

_Static_assert(COMPASS_TENTHS == (KODE_COMPASS_SPREAD_SHARE + KODE_COMPASS_OFF_SHARE + KODE_COMPASS_READS_SHARE),
               "the three shares are the whole progress");

/** @brief The readings kept as the Dot turns, and the sphere they lie on. */
typedef struct {
    int16_t          *kept;                      /**< The readings, KDRV_QMC5883P_AXES each, mG.   */
    uint32_t          n;                         /**< Readings kept, up to KODE_COMPASS_READS_MAX. */
    int32_t           last[KDRV_QMC5883P_AXES];  /**< The last reading kept, mG.                   */
    uint32_t          turned_ms;                 /**< kode_uptime_ms() when the Dot first turned.  */
    bool              turned;                    /**< A second reading was kept: the Dot has turned. */
    bool              fitted;                    /**< @p sphere is the sphere of the readings kept. */
    kcompass_sphere_t sphere;                    /**< That sphere.                                 */
    uint32_t          shown;                     /**< The progress on the sheet, per cent.         */
    bool              unround;                   /**< The sheet asks to turn away from metal.      */
    const char       *again;                     /**< What the sheet says if the sweep fails.      */
} sweep_t;

/** @brief Start a sweep that has seen nothing. */
static void sweep_start(sweep_t *s)
{
    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        s->last[i] = 0;
    }
    s->n         = 0U;
    s->turned_ms = 0U;
    s->turned    = false;
    s->fitted    = false;
    s->shown     = 0U;
    s->unround   = false;
    s->again     = COMPASS_AGAIN;
}

/** @brief Whether @p mg is far enough from the last reading kept to be a new direction. */
static bool sweep_apart(const sweep_t *s, const int32_t mg[KDRV_QMC5883P_AXES])
{
    bool apart = (0U == s->n);

    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        int32_t d = mg[i] - s->last[i];

        if ( 0 > d )
        {
            d = -d;
        }
        if ( (0U < s->n) && (KODE_COMPASS_APART_MG <= d) )
        {
            apart = true;
        }
    }
    return apart;
}

/**
 * @brief Take one reading into the sweep.
 *
 * A reading is kept when the Dot has turned since the last one kept, so a Dot
 * held still adds nothing; the sphere is fitted again to what is kept.
 */
static void sweep_add(sweep_t *s, const int32_t mg[KDRV_QMC5883P_AXES], uint32_t now)
{
    if ( (KODE_COMPASS_READS_MAX > s->n) && sweep_apart(s, mg) )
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
            s->last[i]                               = mg[i];
        }
        s->n++;
        if ( (!s->turned) && (1U < s->n) )
        {
            s->turned    = true;
            s->turned_ms = now;
        }
        if ( KODE_COMPASS_READS_MIN <= s->n )
        {
            s->fitted = kcompass_sphere_fit(s->kept, s->n, &s->sphere);
        }
    }
}

/** @brief Whether the readings kept open the three directions enough to place the sphere's centre. */
static bool sweep_open(const sweep_t *s)
{
    return s->fitted && (KODE_COMPASS_SPREAD_PCT <= s->sphere.spread_pct);
}

/** @brief Whether the sphere's radius is a field the Earth has. */
static bool sweep_earth(const sweep_t *s)
{
    return s->fitted && (KODE_COMPASS_FIELD_MIN_MG <= s->sphere.radius_mg)
           && (KODE_COMPASS_FIELD_MAX_MG >= s->sphere.radius_mg);
}

/** @brief Whether the readings kept lie on one sphere of the Earth's field. */
static bool sweep_round(const sweep_t *s)
{
    return sweep_earth(s) && (KODE_COMPASS_OFF_PCT >= s->sphere.off_pct);
}

/**
 * @brief Whether the sweep is complete.
 * @param s   The sweep.
 * @param now kode_uptime_ms().
 * @return true when the Dot has been turned for KODE_COMPASS_TURN_MS and its
 *         readings open the three directions on one sphere of the Earth's field.
 */
static bool sweep_done(const sweep_t *s, uint32_t now)
{
    return s->turned && ((now - s->turned_ms) >= KODE_COMPASS_TURN_MS) && sweep_open(s) && sweep_round(s);
}

/**
 * @brief How far along the sweep is, per cent: COMPASS_UNDONE at most.
 *
 * The readings kept give KODE_COMPASS_READS_SHARE tenths, how far they open
 * the three directions KODE_COMPASS_SPREAD_SHARE, and how well they lie on a
 * sphere KODE_COMPASS_OFF_SHARE; a sphere that is not the Earth's field
 * counts half.
 *
 * @param s The sweep.
 * @return The progress.
 */
static uint32_t sweep_progress(const sweep_t *s)
{
    uint32_t reads = (s->n * COMPASS_PERCENT) / KODE_COMPASS_READS_FULL;
    uint32_t open  = 0U;
    uint32_t round = 0U;
    uint32_t pct;

    if ( COMPASS_PERCENT < reads )
    {
        reads = COMPASS_PERCENT;
    }
    if ( s->fitted )
    {
        const float spread = (s->sphere.spread_pct * (float)COMPASS_PERCENT) / KODE_COMPASS_SPREAD_PCT;
        const float fits   = ((KODE_COMPASS_OFF_NONE_PCT - s->sphere.off_pct) * (float)COMPASS_PERCENT)
                             / (KODE_COMPASS_OFF_NONE_PCT - KODE_COMPASS_OFF_PCT);

        open = COMPASS_PERCENT;
        if ( (float)COMPASS_PERCENT > spread )
        {
            open = (uint32_t)spread;
        }
        if ( (float)COMPASS_PERCENT <= fits )
        {
            round = COMPASS_PERCENT;
        }
        else if ( 0.0F < fits )
        {
            round = (uint32_t)fits;
        }
        else
        {
            /* too far from a sphere to count */
        }
    }
    pct = ((open * KODE_COMPASS_SPREAD_SHARE) + (round * KODE_COMPASS_OFF_SHARE) + (reads * KODE_COMPASS_READS_SHARE))
          / COMPASS_TENTHS;
    if ( s->fitted && (!sweep_earth(s)) )
    {
        pct /= 2U;
    }
    if ( COMPASS_UNDONE < pct )
    {
        pct = COMPASS_UNDONE;
    }
    return pct;
}

/**
 * @brief Show the sweep's progress, which never falls, and what to do.
 *
 * It asks to turn away from metal while the readings open the three
 * directions and yet are off one sphere of the Earth's field.
 *
 * @param s The sweep.
 */
static void sheet_progress(sweep_t *s)
{
    const uint32_t pct     = sweep_progress(s);
    const bool     unround = sweep_open(s) && (!sweep_round(s));
    bool           fresh   = (unround != s->unround);

    s->unround = unround;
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
 * @brief Read the field until the sweep is complete, or the time is up.
 * @param io   The readings.
 * @param s    The sweep, started.
 * @param done Out: true when the sweep was complete in time.
 * @return false when a reading failed, with the error set.
 */
static bool sweep_collect(const kode_compass_io_t *io, sweep_t *s, bool *done)
{
    const uint32_t start = kode_uptime_ms();
    bool           ok    = true;
    bool           more  = true;

    *done = false;
    while ( ok && more )
    {
        int32_t mg[KDRV_QMC5883P_AXES];

        ok = io->read(mg);
        if ( ok )
        {
            const uint32_t now = kode_uptime_ms();

            sweep_add(s, mg, now);
            *done = sweep_done(s, now);
            sheet_progress(s);
            more = (!*done) && ((now - start) < KODE_MAG_CALIBRATE_MS);
            if ( more )
            {
                kode_delay(KODE_COMPASS_STEP_MS);
            }
        }
    }
    return ok;
}

/**
 * @brief Keep what a complete sweep gives, or say why the sweep was not.
 *
 * The calibration is the sphere's centre as the offset, every scale at
 * KDRV_QMC5883P_CAL_SCALE_UNIT.
 *
 * @param io   The store.
 * @param s    The sweep; what the sheet says of it when it was not complete.
 * @param done The sweep was complete in time.
 * @return false with the error set when it was not, the centre is past
 *         KDRV_QMC5883P_CAL_OFFSET_MAX_MG, or the store refused.
 */
static bool sweep_keep(const kode_compass_io_t *io, sweep_t *s, bool done)
{
    bool ok = false;

    if ( !done )
    {
        if ( sweep_open(s) && (!sweep_round(s)) )
        {
            kode_err_set(COMPASS_NOT_ROUND);
            s->again = COMPASS_AGAIN_AWAY;
        }
        else
        {
            kode_err_set(COMPASS_NOT_ENOUGH);
            s->again = COMPASS_AGAIN_MORE;
        }
    }
    else
    {
        kdrv_qmc5883p_cal_t corr   = { { 0, 0, 0 }, { 0, 0, 0 } };
        bool                within = true;

        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            const float centre = roundf(s->sphere.centre_mg[i]);

            if ( ((float)KDRV_QMC5883P_CAL_OFFSET_MAX_MG < centre) || ((float)(-KDRV_QMC5883P_CAL_OFFSET_MAX_MG) > centre) )
            {
                within = false;
            }
            else
            {
                corr.offset_mg[i] = (int32_t)centre;
            }
            corr.scale_milli[i] = KDRV_QMC5883P_CAL_SCALE_UNIT;
        }
        if ( within )
        {
            ok = io->store(&corr);
        }
        else
        {
            kode_err_set(COMPASS_OUT_OF_RANGE);
        }
    }
    return ok;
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
    if ( !kode_screen_compass(COMPASS_GONE, 0U) )
    {
        KLOG_W(TAG, "the calibration's sheet stays up: %s", kode_error());
    }
}

bool kode_compass_run(const kode_compass_io_t *io)
{
    bool ok = false;

    if ( kode_screen_compass(COMPASS_ASK, 0U) )
    {
        sweep_t sweep;
        bool    done = false;
        char    why[COMPASS_WHY_MAX];

        sweep_start(&sweep);
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is readings */
        sweep.kept = (int16_t *)khal_alloc_psram(COMPASS_READS_ALIGN, sizeof(int16_t) * KDRV_QMC5883P_AXES
                                                 * KODE_COMPASS_READS_MAX);
        if ( NULL == sweep.kept )
        {
            kode_err_set(COMPASS_NO_MEMORY);
        }
        else
        {
            ok = sweep_collect(io, &sweep, &done) && sweep_keep(io, &sweep, done);
            khal_free(sweep.kept);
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
            sheet_end(sweep.again, sweep.shown, KODE_COMPASS_WHY_MS);
            kode_err_set("%s", why);
        }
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
