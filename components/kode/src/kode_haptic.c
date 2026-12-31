/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_haptic.c
 * @brief The standard layer's vibration: the hold, the built-in profiles and the app's own.
 */
#include "kode.h"

#include <inttypes.h>
#include <string.h>

#include "kdrv_aw86233.h"
#include "khal_once.h"
#include "khal_sync.h"
#include "khal_system.h"
#include "kode_entry.h"
#include "kode_sys.h"

/** @brief The intensity of kode_haptic_vibrate(true), percent: the strongest. */
#define VIBE_HOLD_PCT 100U

/** @brief The most a strength, a brake or an intensity is, percent. */
#define VIBE_INTENSITY_MAX 100U

/** @brief One vibration. */
typedef struct {
    char               name[KODE_HAPTIC_NAME_MAX];   /**< Lower case, NUL-terminated. */
    kode_haptic_step_t step[KODE_HAPTIC_STEPS_MAX];  /**< What it is made of.         */
    uint8_t            n;                            /**< Steps; 0 is a free slot.    */
} profile_t;

/** @brief What one try carries. */
typedef struct {
    profile_t     profile;  /**< The profile to play (unused by a hold).           */
    bool          held;     /**< A hold is on, whoever started it.                 */
    kode_status_t rc;       /**< The system call's last answer.                    */
} haptic_try_t;

/** @brief A built-in vibration. */
typedef struct {
    const char               *name;  /**< Lower case.          */
    const kode_haptic_step_t *step;  /**< What it is made of.  */
    size_t                    n;     /**< Steps.               */
} builtin_t;

_Static_assert(KODE_HAPTIC_STEPS_MAX == KODE_SYS_HAPTIC_SEGMENTS_MAX,
               "the standard layer's step ceiling is the facade's");

/** @brief A braked hit of the built-ins: whole strength, whole brake. */
#define VIBE_HIT(ms_)   { (ms_), 100U, 100U }
/** @brief The silence between two of them. */
#define VIBE_REST(ms_)  { (ms_), 0U, 0U }
/** @brief A part of a longer push, at its own strength, that runs into the next one. */
#define VIBE_PART(ms_, strength_)  { (ms_), (strength_), 0U }

/* They are braked, so each hit ends sharp and they are short and close together. Two are not
 * cut at the end: "warning" fades away, and "success" stops by half. */
/** @brief "click": one short hit. */
static const kode_haptic_step_t s_click[]   = { VIBE_HIT(12U) };
/** @brief "tick": the lightest hit. */
static const kode_haptic_step_t s_tick[]    = { { 6U, 60U, 100U } };
/** @brief "double": two hits, the second a little lighter. */
static const kode_haptic_step_t s_double[]  = { VIBE_HIT(12U), VIBE_REST(60U), { 10U, 70U, 100U } };
/** @brief "success": a light hit, then one that grows. */
static const kode_haptic_step_t s_success[] = { { 8U, 60U, 100U }, VIBE_REST(80U), VIBE_PART(10U, 40U),
                                                VIBE_PART(10U, 70U), { 16U, 100U, 50U } };
/** @brief "warning": a strong hit, then one that fades. */
static const kode_haptic_step_t s_warning[] = { VIBE_HIT(21U), VIBE_REST(110U), VIBE_PART(20U, 100U),
                                                VIBE_PART(10U, 80U), VIBE_PART(10U, 60U),
                                                VIBE_PART(10U, 40U), VIBE_PART(10U, 20U) };
/** @brief "error": three strong hits, close together, the last one longer. */
static const kode_haptic_step_t s_error[]   = { VIBE_HIT(21U), VIBE_REST(45U), VIBE_HIT(21U),
                                                VIBE_REST(45U), VIBE_HIT(42U) };

/** @brief The built-ins. */
static const builtin_t s_builtin[] = {
    { KODE_HAPTIC_CLICK,   s_click,   sizeof(s_click) / sizeof(s_click[0]) },
    { KODE_HAPTIC_TICK,    s_tick,    sizeof(s_tick) / sizeof(s_tick[0]) },
    { KODE_HAPTIC_DOUBLE,  s_double,  sizeof(s_double) / sizeof(s_double[0]) },
    { KODE_HAPTIC_SUCCESS, s_success, sizeof(s_success) / sizeof(s_success[0]) },
    { KODE_HAPTIC_WARNING, s_warning, sizeof(s_warning) / sizeof(s_warning[0]) },
    { KODE_HAPTIC_ERROR,   s_error,   sizeof(s_error) / sizeof(s_error[0]) }
};

/** @brief How many built-ins there are. */
#define VIBE_BUILTIN_COUNT (sizeof(s_builtin) / sizeof(s_builtin[0]))

/** @brief The app's KODE_HAPTIC_PROFILES_MAX profiles, in PSRAM; made with the lock and guarded by it. */
static profile_t *s_app;

/** @brief The lock; made on the first call. */
static khal_mutex_t s_haptic_lock;

/** @brief Make the lock and the table it guards. @return true when both exist. */
static bool haptic_lock_make(void)
{
    if ( NULL == s_app )
    {
        s_app = khal_alloc_psram(sizeof(void *), KODE_HAPTIC_PROFILES_MAX * sizeof(*s_app));
    }
    if ( NULL != s_app )
    {
        s_haptic_lock = khal_mutex_create();
    }
    return NULL != s_haptic_lock;
}

/**
 * @brief The prologue of a public call: kode_enter(), then the lock exists.
 * @param name The public name of the call.
 * @return true when the call may go on; false with the error set.
 */
static bool haptic_enter(const char *name)
{
    static khal_once_t lock_once;  /* the one-shot the lock is made by */
    bool               ok = kode_enter(name);

    if ( ok )
    {
        ok = khal_once_try(&lock_once, &haptic_lock_make);
        if ( !ok )
        {
            kode_err_set("%s: no memory for the vibrations", name);
        }
    }
    return ok;
}

/**
 * @brief Copy the profile called @p name into @p out.
 * @param name What the caller typed.
 * @param out  Out: the profile.
 * @return true when there is one; built-ins are looked at first.
 */
static bool profile_find(const char *name, profile_t *out)
{
    bool found = false;

    for ( size_t i = 0U; (VIBE_BUILTIN_COUNT > i) && !found; i++ )
    {
        if ( kode_name_is(name, s_builtin[i].name) )
        {
            (void)memset(out, 0, sizeof(*out));
            for ( size_t k = 0U; (k < s_builtin[i].n) && (KODE_HAPTIC_STEPS_MAX > k); k++ )
            {
                out->step[k] = s_builtin[i].step[k];
                out->n++;
            }
            found = true;
        }
    }
    khal_mutex_lock(s_haptic_lock);
    for ( uint32_t i = 0U; (KODE_HAPTIC_PROFILES_MAX > i) && !found; i++ )
    {
        if ( (0U != s_app[i].n) && kode_name_is(name, s_app[i].name) )
        {
            *out  = s_app[i];
            found = true;
        }
    }
    khal_mutex_unlock(s_haptic_lock);
    return found;
}

/** @brief One try of a profile: true when posted or when the motor is held on. */
static bool play_attempt(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the haptic_try_t kode_haptic_play() passed */
    haptic_try_t *const t = (haptic_try_t *)ctx;

    t->held = kode_sys_haptic_is_holding();
    if ( !t->held )
    {
        t->rc = kode_sys_haptic_play_steps(t->profile.step, t->profile.n);
    }
    return t->held || (KODE_OK == t->rc);
}

/** @brief One try of a hold: true when posted or when already held. */
static bool hold_attempt(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the haptic_try_t kode_haptic_vibrate() passed */
    haptic_try_t *const t = (haptic_try_t *)ctx;

    t->held = kode_sys_haptic_is_holding();
    if ( !t->held )
    {
        t->rc = kode_sys_haptic_hold(VIBE_HOLD_PCT);
    }
    return t->held || (KODE_OK == t->rc);
}

bool kode_haptic_vibrate(bool on)
{
    bool done = false;

    if ( haptic_enter("kode_haptic_vibrate") )
    {
        if ( on )
        {
            haptic_try_t t;

            (void)memset(&t, 0, sizeof(t));
            t.rc = KODE_ERROR;
            done = kode_retry(&hold_attempt, &t, KODE_HAPTIC_WAIT_MS);
            if ( !done )
            {
                kode_err_set("the motor is busy");
            }
        }
        else
        {
            kode_sys_haptic_stop();
            done = true;
        }
    }
    return done;
}

bool kode_haptic_play(const char *profile)
{
    bool played = false;

    if ( haptic_enter("kode_haptic_play") )
    {
        haptic_try_t t;

        (void)memset(&t, 0, sizeof(t));
        t.rc = KODE_ERROR;
        if ( NULL == profile )
        {
            kode_err_set("vibration name is NULL");
        }
        else if ( !profile_find(profile, &t.profile) )
        {
            kode_err_set("unknown vibration '%s'", profile);
        }
        else
        {
            played = kode_retry(&play_attempt, &t, KODE_HAPTIC_WAIT_MS);
            if ( t.held )
            {
                played = false;
                kode_err_set("the motor is held on; call kode_haptic_vibrate(false) first");
            }
            else if ( !played )
            {
                kode_err_set("the motor is busy");
            }
            else
            {
                /* Started. */
            }
        }
    }
    return played;
}

/**
 * @brief Whether @p name is fit to name a profile; the error is set if not.
 * @param name What the caller typed.
 * @return true when it is not NULL, empty, too long or a built-in's.
 */
static bool name_check(const char *name)
{
    bool ok = false;

    if ( NULL == name )
    {
        kode_err_set("profile name is NULL");
    }
    else
    {
        uint32_t len = 0U;

        while ( (KODE_HAPTIC_NAME_MAX > len) && ('\0' != name[len]) )
        {
            len++;
        }
        if ( 0U == len )
        {
            kode_err_set("profile name is empty");
        }
        else if ( KODE_HAPTIC_NAME_MAX <= len )
        {
            const uint32_t chars = KODE_HAPTIC_NAME_MAX - 1U;

            kode_err_set("profile name '%s' is too long (%" PRIu32 " characters at most)", name, chars);
        }
        else
        {
            ok = true;
            for ( size_t i = 0U; VIBE_BUILTIN_COUNT > i; i++ )
            {
                if ( kode_name_is(name, s_builtin[i].name) )
                {
                    kode_err_set("'%s' is a built-in vibration", name);
                    ok = false;
                }
            }
        }
    }
    return ok;
}

/**
 * @brief Whether the pattern is fit to store; the error is set if not.
 * @param pattern_ms The segments.
 * @param n          How many.
 * @param intensity  Percent.
 * @return true when the pattern is sound.
 */
static bool pattern_check(const uint16_t *pattern_ms, uint32_t n, uint8_t intensity)
{
    bool ok = false;

    if ( NULL == pattern_ms )
    {
        kode_err_set("pattern is NULL");
    }
    else if ( 0U == n )
    {
        kode_err_set("pattern has no segment");
    }
    else if ( KODE_HAPTIC_PATTERN_MAX < n )
    {
        const uint32_t limit = KODE_HAPTIC_PATTERN_MAX;

        kode_err_set("pattern has more than %" PRIu32 " segments", limit);
    }
    else if ( VIBE_INTENSITY_MAX < intensity )
    {
        const uint32_t limit = VIBE_INTENSITY_MAX;

        kode_err_set("intensity is over %" PRIu32, limit);
    }
    else
    {
        ok = true;
        for ( uint32_t i = 0U; i < n; i++ )
        {
            if ( 0U == pattern_ms[i] )
            {
                kode_err_set("a segment of 0 ms");
                ok = false;
            }
        }
    }
    return ok;
}

/**
 * @brief The slot for @p name: its own if it has one, else the first free; NULL if none.
 * @param name What the caller typed. The caller holds s_haptic_lock.
 * @return The slot, or NULL when the table is full.
 */
static profile_t *profile_slot_for(const char *name)
{
    profile_t *slot = NULL;
    profile_t *free_slot = NULL;

    for ( uint32_t i = 0U; (KODE_HAPTIC_PROFILES_MAX > i) && (NULL == slot); i++ )
    {
        if ( 0U == s_app[i].n )
        {
            if ( NULL == free_slot )
            {
                free_slot = &s_app[i];
            }
        }
        else if ( kode_name_is(name, s_app[i].name) )
        {
            slot = &s_app[i];
        }
        else
        {
            /* Another profile's. */
        }
    }
    if ( NULL == slot )
    {
        slot = free_slot;
    }
    return slot;
}

/**
 * @brief The silence after step @p i.
 * @param steps The steps.
 * @param n     How many.
 * @param i     Which one.
 * @return Milliseconds of the silent steps right after it.
 */
static uint32_t rest_after(const kode_haptic_step_t *steps, uint32_t n, uint32_t i)
{
    uint32_t rest = 0U;

    for ( uint32_t k = i + 1U; (k < n) && (0U == steps[k].strength); k++ )
    {
        rest += steps[k].ms;
    }
    return rest;
}

/**
 * @brief Whether step @p i is fit to store; the error is set if not, counting from 1.
 * @param steps The steps.
 * @param n     How many, at most KODE_HAPTIC_STEPS_MAX.
 * @param i     Which one.
 * @return true when it is sound.
 */
static bool step_check(const kode_haptic_step_t *steps, uint32_t n, uint32_t i)
{
    const uint32_t which = i + 1U;
    const uint32_t most  = VIBE_INTENSITY_MAX;
    const uint32_t gap   = kdrv_aw86233_steps_gap(steps, (uint8_t)n, (uint8_t)i);
    bool           ok    = false;

    if ( 0U == steps[i].ms )
    {
        kode_err_set("step %" PRIu32 " lasts 0 ms", which);
    }
    else if ( KODE_HAPTIC_STEP_MAX_MS < steps[i].ms )
    {
        const uint32_t limit = KODE_HAPTIC_STEP_MAX_MS;

        kode_err_set("step %" PRIu32 " lasts over %" PRIu32 " ms", which, limit);
    }
    else if ( VIBE_INTENSITY_MAX < steps[i].strength )
    {
        kode_err_set("step %" PRIu32 ": strength is over %" PRIu32, which, most);
    }
    else if ( VIBE_INTENSITY_MAX < steps[i].brake )
    {
        kode_err_set("step %" PRIu32 ": brake is over %" PRIu32, which, most);
    }
    else if ( (0U == steps[i].strength) && (0U < steps[i].brake) )
    {
        kode_err_set("step %" PRIu32 " is a silence: it has nothing to brake", which);
    }
    else if ( (which < n) && (rest_after(steps, n, i) < gap) )
    {
        kode_err_set("step %" PRIu32 " brakes: it needs %" PRIu32 " ms of silence after it, or to be the last",
                     which, gap);
    }
    else
    {
        ok = true;
    }
    return ok;
}

/**
 * @brief Whether the steps are fit to store; the error is set if not.
 * @param steps The steps.
 * @param n     How many.
 * @return true when they are sound.
 */
static bool steps_check(const kode_haptic_step_t *steps, uint32_t n)
{
    bool ok = false;

    if ( NULL == steps )
    {
        kode_err_set("steps is NULL");
    }
    else if ( 0U == n )
    {
        kode_err_set("the vibration has no step");
    }
    else if ( KODE_HAPTIC_STEPS_MAX < n )
    {
        const uint32_t limit = KODE_HAPTIC_STEPS_MAX;

        kode_err_set("the vibration has more than %" PRIu32 " steps", limit);
    }
    else
    {
        ok = true;
        for ( uint32_t i = 0U; (i < n) && ok; i++ )
        {
            ok = step_check(steps, n, i);
        }
    }
    return ok;
}

/**
 * @brief Store @p p under @p name, in its own slot or a free one; the error is set if there is none.
 * @param name What the caller typed, sound by name_check().
 * @param p    The vibration; its name is written here.
 * @return true when stored.
 */
static bool profile_store(const char *name, profile_t *p)
{
    bool stored = false;

    for ( uint32_t i = 0U; '\0' != name[i]; i++ )
    {
        p->name[i] = kode_ascii_lower(name[i]);
    }
    khal_mutex_lock(s_haptic_lock);
    profile_t *const slot = profile_slot_for(p->name);

    if ( NULL != slot )
    {
        *slot  = *p;
        stored = true;
    }
    khal_mutex_unlock(s_haptic_lock);
    if ( !stored )
    {
        const uint32_t limit = KODE_HAPTIC_PROFILES_MAX;

        kode_err_set("no room for another profile (%" PRIu32 " at most)", limit);
    }
    return stored;
}

bool kode_haptic_create(const char *name, const kode_haptic_step_t *steps, uint32_t n)
{
    bool created = false;

    if ( haptic_enter("kode_haptic_create") && name_check(name) && steps_check(steps, n) )
    {
        profile_t p;

        (void)memset(&p, 0, sizeof(p));
        p.n = (uint8_t)n;
        for ( uint32_t i = 0U; i < n; i++ )
        {
            p.step[i] = steps[i];
        }
        created = profile_store(name, &p);
    }
    return created;
}

bool kode_haptic_add_profile(const char *name, const uint16_t *pattern_ms, uint32_t n, uint8_t intensity)
{
    bool added = false;

    if ( haptic_enter("kode_haptic_add_profile") && name_check(name)
        && pattern_check(pattern_ms, n, intensity) )
    {
        profile_t p;

        (void)memset(&p, 0, sizeof(p));
        p.n = (uint8_t)n;
        for ( uint32_t i = 0U; i < n; i++ )
        {
            p.step[i].ms = pattern_ms[i];
            if ( 0U == (i % 2U) )
            {
                p.step[i].strength = intensity;   /* On first, then off, on... */
            }
        }
        added = profile_store(name, &p);
    }
    return added;
}
