/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_haptic.c
 * @brief kode_haptic_vibrate(), kode_haptic_play(), kode_haptic_create() and the old kode_haptic_add_profile().
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "qpc.h"

#include "fakes.h"
#include "kaos.h"
#include "khal_once.h"
#include "kode.h"
#include "kode_sys.h"
#include "kode_sys_priv.h"
#include "khal_system.h"
#include "kqp.h"
#include "motion_support.h"
#include "qf_support.h"

/* kode_haptic_add_profile() has to go on working for the apps that have it. */
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

/** @brief Stack of the second task, in bytes. */
#define TEST_STACK_BYTES 8192U

/** @brief Priority of the second task. */
#define TEST_PRIO 1U

/** @brief The longest the case waits for the second task, in ms. */
#define TEST_WAIT_MS 4000U

/** @brief The hold's gain, percent: the LRA's ceiling. */
#define TEST_HOLD_GAIN 100U

/** @brief The text a play during a hold fails with. */
#define TEST_HELD_TEXT "the motor is held on; call kode_haptic_vibrate(false) first"

/** @brief The text a call that never found the motor free fails with. */
#define TEST_BUSY_TEXT "the motor is busy"

/** @brief Most characters of an error a case copies. */
#define TEST_ERROR_COPY 128U

/** @brief Most steps of a built-in. */
#define TEST_BUILTIN_STEPS_MAX 7U

/** @brief One built-in profile as the case expects it. */
typedef struct {
    const char        *name;                         /**< The name typed.         */
    uint8_t            n;                            /**< Steps.                  */
    kode_haptic_step_t step[TEST_BUILTIN_STEPS_MAX]; /**< Its steps.              */
    uint8_t            gain;                         /**< Percent the motor gets. */
} expect_t;

/** @brief The six built-ins. */
static const expect_t s_builtin[] = {
    { "click",   1U, { { 12U, 100U, 100U } },                                           100U },
    { "tick",    1U, { { 6U, 60U, 100U } },                                             60U  },
    { "double",  3U, { { 12U, 100U, 100U }, { 60U, 0U, 0U }, { 10U, 70U, 100U } },      100U },
    { "success", 5U, { { 8U, 60U, 100U }, { 80U, 0U, 0U }, { 10U, 40U, 0U },
                       { 10U, 70U, 0U }, { 16U, 100U, 50U } },                          100U },
    { "warning", 7U, { { 21U, 100U, 100U }, { 110U, 0U, 0U }, { 20U, 100U, 0U },
                       { 10U, 80U, 0U }, { 10U, 60U, 0U }, { 10U, 40U, 0U },
                       { 10U, 20U, 0U } },                                              100U },
    { "error",   5U, { { 21U, 100U, 100U }, { 45U, 0U, 0U }, { 21U, 100U, 100U },
                       { 45U, 0U, 0U }, { 42U, 100U, 100U } },                          100U }
};

/** @brief How many built-ins there are. */
#define BUILTIN_COUNT ((uint32_t)(sizeof(s_builtin) / sizeof(s_builtin[0])))

/** @brief A system that is up, a free motor and a clean clock. */
static void fresh(void)
{
    qf_support_init();
    atomic_store(&kode_sys_init_once.state, KHAL_ONCE_DONE);
    fake_time_delay_hook(NULL);
    fake_time_reset();
    motion_support_haptic_up();
}

/** @brief Requests waiting in AO_Haptic's queue. */
static uint32_t queued(void)
{
    return (uint32_t)uxQueueMessagesWaiting(AO_Haptic->eQueue);
}

/** @brief Check the next request is a play of @p n steps at @p gain, and take it. */
static void expect_steps(uint8_t n, const kode_haptic_step_t *step, uint8_t gain)
{
    const HapticPlayEvt *e = NULL;

    TEST_ASSERT_TRUE(xQueueReceive(AO_Haptic->eQueue, &e, 0U) == pdTRUE);
    TEST_ASSERT_EQUAL_INT((int32_t)HAPTIC_PLAY_REQ_SIG, (int32_t)e->super.sig);
    TEST_ASSERT_FALSE(e->hold);
    TEST_ASSERT_EQUAL_UINT8(n, e->n);
    for ( uint8_t i = 0U; i < n; i++ )
    {
        TEST_ASSERT_EQUAL_UINT16(step[i].ms, e->step[i].ms);
        TEST_ASSERT_EQUAL_UINT8(step[i].strength, e->step[i].strength);
        TEST_ASSERT_EQUAL_UINT8(step[i].brake, e->step[i].brake);
    }
    TEST_ASSERT_EQUAL_UINT8(gain, e->gain_pct);
    QF_gc(&e->super);
}

/** @brief The same, of a built-in. */
static void expect_builtin(const expect_t *b)
{
    expect_steps(b->n, b->step, b->gain);
}

/** @brief The same, of a pattern of on and off that nothing brakes. */
static void expect_play(uint8_t n, const uint16_t *seg, uint8_t gain)
{
    kode_haptic_step_t step[KODE_HAPTIC_STEPS_MAX] = { 0 };

    for ( uint8_t i = 0U; (i < n) && (KODE_HAPTIC_STEPS_MAX > i); i++ )
    {
        step[i].ms       = seg[i];
        step[i].strength = (0U == (i % 2U)) ? gain : 0U;
    }
    expect_steps(n, step, gain);
}

/** @brief Check the next request is a hold at @p gain. */
static void expect_hold(uint8_t gain)
{
    const HapticPlayEvt *e = NULL;

    TEST_ASSERT_TRUE(xQueueReceive(AO_Haptic->eQueue, &e, 0U) == pdTRUE);
    TEST_ASSERT_EQUAL_INT((int32_t)HAPTIC_PLAY_REQ_SIG, (int32_t)e->super.sig);
    TEST_ASSERT_TRUE(e->hold);
    TEST_ASSERT_EQUAL_UINT8(gain, e->gain_pct);
    QF_gc(&e->super);
}

/** @brief Check the next request is a stop. */
static void expect_stop(void)
{
    const QEvt *e = NULL;

    TEST_ASSERT_TRUE(xQueueReceive(AO_Haptic->eQueue, &e, 0U) == pdTRUE);
    TEST_ASSERT_EQUAL_INT((int32_t)HAPTIC_STOP_REQ_SIG, (int32_t)e->sig);
    QF_gc(e);
}

/* ---- The built-in profiles -------------------------------------------------- */

TEST_CASE("each built-in profile posts its pattern at its intensity", "[kode_haptic]")
{
    fresh();
    for ( uint32_t i = 0U; BUILTIN_COUNT > i; i++ )
    {
        TEST_ASSERT_TRUE_MESSAGE(kode_haptic_play(s_builtin[i].name), s_builtin[i].name);
        TEST_ASSERT_EQUAL_UINT32(1U, queued());
        expect_builtin(&s_builtin[i]);
        TEST_ASSERT_EQUAL_STRING("", kode_error());
        motion_support_haptic_up();
    }
}

TEST_CASE("a profile name is matched without regard to case", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_play("Click"));
    expect_builtin(&s_builtin[0]);
    motion_support_haptic_up();
    TEST_ASSERT_TRUE(kode_haptic_play("SUCCESS"));
    expect_builtin(&s_builtin[3]);
}

TEST_CASE("the vibration constants play as the words do", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_play(KODE_HAPTIC_CLICK));
    expect_builtin(&s_builtin[0]);
    motion_support_haptic_up();
    TEST_ASSERT_TRUE(kode_haptic_play(KODE_HAPTIC_ERROR));
    expect_builtin(&s_builtin[5]);
}

TEST_CASE("an unknown or NULL profile fails and posts nothing", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_FALSE(kode_haptic_play("buzz"));
    TEST_ASSERT_EQUAL_STRING("unknown vibration 'buzz'", kode_error());
    TEST_ASSERT_FALSE(kode_haptic_play(NULL));
    TEST_ASSERT_EQUAL_STRING("vibration name is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, queued());
}

/* ---- Hold ------------------------------------------------------------------- */

TEST_CASE("vibrate on holds once, blocks plays, and off frees the motor", "[kode_haptic]")
{
    fresh();

    TEST_ASSERT_TRUE(kode_haptic_vibrate(true));
    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_hold(TEST_HOLD_GAIN);

    TEST_ASSERT_TRUE(kode_haptic_vibrate(true));
    TEST_ASSERT_EQUAL_UINT32(0U, queued());

    TEST_ASSERT_FALSE(kode_haptic_play("click"));
    TEST_ASSERT_EQUAL_STRING(TEST_HELD_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, queued());

    TEST_ASSERT_TRUE(kode_haptic_vibrate(false));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_stop();

    motion_support_haptic_up();
    TEST_ASSERT_TRUE(kode_haptic_play("click"));
    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_builtin(&s_builtin[0]);
}

TEST_CASE("vibrate off while idle posts a stop and answers true", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_vibrate(false));
    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_stop();
}

/* ---- Waiting for the motor --------------------------------------------------- */

/** @brief The first request is taken while the caller sleeps. */
static void profile_ends(void)
{
    motion_support_haptic_up();
}

TEST_CASE("a play behind one not taken yet waits its turn and goes through", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_play("click"));
    expect_builtin(&s_builtin[0]);

    fake_time_delay_hook(&profile_ends);
    TEST_ASSERT_TRUE(kode_haptic_play("tick"));
    fake_time_delay_hook(NULL);

    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_builtin(&s_builtin[1]);
    TEST_ASSERT_EQUAL_STRING("", kode_error());
}

TEST_CASE("a vibrate on behind a play not taken yet waits its turn and holds", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_play("click"));
    expect_builtin(&s_builtin[0]);

    fake_time_delay_hook(&profile_ends);
    TEST_ASSERT_TRUE(kode_haptic_vibrate(true));
    fake_time_delay_hook(NULL);

    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_hold(TEST_HOLD_GAIN);
    TEST_ASSERT_FALSE(kode_haptic_play("click"));
    TEST_ASSERT_EQUAL_STRING(TEST_HELD_TEXT, kode_error());
}

TEST_CASE("a play behind one that is never taken gives up after the bound", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_play("click"));
    expect_builtin(&s_builtin[0]);

    const uint32_t t0 = kode_sys_time_ms();

    TEST_ASSERT_FALSE(kode_haptic_play("tick"));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(KODE_HAPTIC_WAIT_MS, kode_sys_time_ms() - t0);
    TEST_ASSERT_EQUAL_STRING(TEST_BUSY_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, queued());
}

TEST_CASE("a vibrate on behind a play that is never taken gives up and holds nothing",
          "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_play("click"));
    expect_builtin(&s_builtin[0]);

    TEST_ASSERT_FALSE(kode_haptic_vibrate(true));
    TEST_ASSERT_EQUAL_STRING(TEST_BUSY_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, queued());

    motion_support_haptic_up();
    TEST_ASSERT_TRUE(kode_haptic_play("tick"));
    expect_builtin(&s_builtin[1]);
}

/* ---- A hold or a profile this layer did not start ---------------------------- */

/** @brief The gain of a hold a sys caller starts. */
#define TEST_SYS_HOLD_GAIN 40U

TEST_CASE("a hold started by a sys caller is answered as a hold at once", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_haptic_hold(TEST_SYS_HOLD_GAIN));
    expect_hold(TEST_SYS_HOLD_GAIN);

    const uint32_t t0 = kode_sys_time_ms();

    TEST_ASSERT_TRUE(kode_haptic_vibrate(true));
    TEST_ASSERT_EQUAL_UINT32(0U, queued());

    TEST_ASSERT_FALSE(kode_haptic_play("click"));
    TEST_ASSERT_EQUAL_STRING(TEST_HELD_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, queued());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, kode_sys_time_ms() - t0, "a call waited for a hold");

    TEST_ASSERT_TRUE(kode_haptic_vibrate(false));
    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_stop();
}

TEST_CASE("a hold that ended another way is not a hold: vibrate on posts a new one", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_vibrate(true));
    expect_hold(TEST_HOLD_GAIN);

    /* haptic=0, an absent board, a stalled FIFO or a sys stop: the AO gave the motor back. */
    motion_support_haptic_up();
    TEST_ASSERT_TRUE(kode_haptic_play("click"));
    expect_builtin(&s_builtin[0]);

    motion_support_haptic_up();
    TEST_ASSERT_TRUE(kode_haptic_vibrate(true));
    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_hold(TEST_HOLD_GAIN);
}

TEST_CASE("vibrate off while a profile plays queues a stop", "[kode_haptic]")
{
    fresh();
    TEST_ASSERT_TRUE(kode_haptic_play("click"));
    expect_builtin(&s_builtin[0]);

    TEST_ASSERT_TRUE(kode_haptic_vibrate(false));
    TEST_ASSERT_EQUAL_UINT32(1U, queued());
    expect_stop();
}

/* ---- Another task ----------------------------------------------------------- */

/** @brief What the second task leaves for the case. */
typedef struct {
    SemaphoreHandle_t done;                    /**< Given when the task has noted its result. */
    bool              played;                  /**< What kode_haptic_play() answered.         */
    char              error[TEST_ERROR_COPY];  /**< Its error text.                           */
} other_t;

/** @brief A task that plays "click" and notes what came of it. */
static void other_plays(void *arg)
{
    other_t *const o = (other_t *)arg;

    o->played = kode_haptic_play("click");
    (void)strncpy(o->error, kode_error(), sizeof(o->error) - 1U);
    o->error[sizeof(o->error) - 1U] = '\0';
    (void)xSemaphoreGive(o->done);
}

TEST_CASE("a second task playing while the first holds gets the hold error", "[kode_haptic]")
{
    other_t o;

    fresh();
    (void)memset(&o, 0, sizeof(o));
    o.played = true;
    o.done   = xSemaphoreCreateBinary();

    TEST_ASSERT_TRUE(kode_haptic_vibrate(true));
    expect_hold(TEST_HOLD_GAIN);

    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_task_start(&other_plays, "t_haptic",
                                                    TEST_STACK_BYTES, TEST_PRIO, &o));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(o.done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(o.done);

    TEST_ASSERT_FALSE(o.played);
    TEST_ASSERT_EQUAL_STRING(TEST_HELD_TEXT, o.error);
    TEST_ASSERT_EQUAL_UINT32(0U, queued());

    TEST_ASSERT_TRUE(kode_haptic_vibrate(false));
    expect_stop();
}

/* ---- The app's own profiles -------------------------------------------------- */

/** @brief Fail with @p reason: the call answered false, the error says @p reason, nothing posted. */
static void expect_refused(bool answer, const char *reason)
{
    TEST_ASSERT_FALSE(answer);
    TEST_ASSERT_EQUAL_STRING(reason, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, queued());
}

TEST_CASE("an added profile plays, is copied, and the same name replaces it", "[kode_haptic]")
{
    uint16_t       seg[] = { 10U, 20U, 30U };
    static const uint16_t first[]  = { 10U, 20U, 30U };
    static const uint16_t second[] = { 5U };

    fresh();
    TEST_ASSERT_TRUE(kode_haptic_add_profile("pulse", seg, 3U, 55U));
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    seg[0] = 99U;
    TEST_ASSERT_TRUE(kode_haptic_play("PULSE"));
    expect_play(3U, first, 55U);
    motion_support_haptic_up();

    TEST_ASSERT_TRUE(kode_haptic_add_profile("Pulse", second, 1U, 20U));
    TEST_ASSERT_TRUE(kode_haptic_play("pulse"));
    expect_play(1U, second, 20U);
}

TEST_CASE("a created vibration plays its steps, is copied, and shares its names with add_profile",
          "[kode_haptic]")
{
    kode_haptic_step_t step[] = { { 10U, 30U, 0U }, { 2000U, 80U, 40U }, { 10U, 0U, 0U }, { 5U, 60U, 100U } };
    kode_haptic_step_t const first[] = { step[0], step[1], step[2], step[3] };
    static const uint16_t    seg[]   = { 5U };
    const HapticPlayEvt     *e       = NULL;

    fresh();
    TEST_ASSERT_TRUE(kode_haptic_create("Pulse", step, 4U));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    step[0].ms = 99U;
    TEST_ASSERT_TRUE(kode_haptic_play("pulse"));
    TEST_ASSERT_TRUE(xQueueReceive(AO_Haptic->eQueue, &e, 0U) == pdTRUE);
    TEST_ASSERT_EQUAL_UINT8(4U, e->n);
    TEST_ASSERT_EQUAL_UINT8(80U, e->gain_pct);
    TEST_ASSERT_EQUAL_MEMORY(first, e->step, sizeof(first));
    QF_gc(&e->super);
    motion_support_haptic_up();

    TEST_ASSERT_TRUE(kode_haptic_add_profile("pulse", seg, 1U, 20U));
    TEST_ASSERT_TRUE(kode_haptic_play("pulse"));
    expect_play(1U, seg, 20U);
}

/** @brief Fail unless creating the @p n steps is refused with @p reason. */
static void expect_uncreated(const kode_haptic_step_t *step, uint32_t n, const char *reason)
{
    expect_refused(kode_haptic_create("bad", step, n), reason);
}

TEST_CASE("create refuses a bad name or step and says which and why", "[kode_haptic]")
{
    static const kode_haptic_step_t ok[]       = { { 10U, 50U, 0U } };
    static const kode_haptic_step_t zero[]     = { { 10U, 50U, 0U }, { 0U, 0U, 0U } };
    static const kode_haptic_step_t too_long[] = { { 2001U, 50U, 0U } };
    static const kode_haptic_step_t strong[]   = { { 10U, 101U, 0U } };
    static const kode_haptic_step_t hard[]     = { { 10U, 50U, 101U } };
    static const kode_haptic_step_t silent[]   = { { 10U, 0U, 50U } };
    static const kode_haptic_step_t tight[]    = { { 21U, 100U, 100U }, { 8U, 0U, 0U }, { 9U, 50U, 0U } };
    static const kode_haptic_step_t joined[]   = { { 21U, 100U, 100U }, { 20U, 50U, 0U } };
    static const kode_haptic_step_t fits[]     = { { 21U, 100U, 100U }, { 5U, 0U, 0U }, { 4U, 0U, 0U },
                                                   { 9U, 50U, 100U } };
    kode_haptic_step_t              many[KODE_HAPTIC_STEPS_MAX + 1U];

    fresh();
    for ( uint32_t i = 0U; (uint32_t)(KODE_HAPTIC_STEPS_MAX + 1U) > i; i++ )
    {
        many[i] = ok[0];
    }
    expect_refused(kode_haptic_create(NULL, ok, 1U), "profile name is NULL");
    expect_refused(kode_haptic_create("click", ok, 1U), "'click' is a built-in vibration");
    expect_uncreated(NULL, 1U, "steps is NULL");
    expect_uncreated(ok, 0U, "the vibration has no step");
    expect_uncreated(many, KODE_HAPTIC_STEPS_MAX + 1U, "the vibration has more than 32 steps");
    expect_uncreated(zero, 2U, "step 2 lasts 0 ms");
    expect_uncreated(too_long, 1U, "step 1 lasts over 2000 ms");
    expect_uncreated(strong, 1U, "step 1: strength is over 100");
    expect_uncreated(hard, 1U, "step 1: brake is over 100");
    expect_uncreated(silent, 1U, "step 1 is a silence: it has nothing to brake");
    expect_uncreated(tight, 3U, "step 1 brakes: it needs 9 ms of silence after it, or to be the last");
    expect_uncreated(joined, 2U, "step 1 brakes: it needs 9 ms of silence after it, or to be the last");
    TEST_ASSERT_FALSE(kode_haptic_play("bad"));

    TEST_ASSERT_TRUE(kode_haptic_create("pulse", fits, 4U));
    TEST_ASSERT_TRUE(kode_haptic_create("pulse", many, KODE_HAPTIC_STEPS_MAX));
}

TEST_CASE("add_profile refuses a bad name or pattern and says why", "[kode_haptic]")
{
    static const uint16_t ok[]      = { 10U, 20U };
    static const uint16_t zero[]    = { 10U, 0U };
    uint16_t              many[KODE_HAPTIC_PATTERN_MAX + 1U];

    fresh();
    for ( uint32_t i = 0U; (uint32_t)(KODE_HAPTIC_PATTERN_MAX + 1U) > i; i++ )
    {
        many[i] = 10U;
    }

    expect_refused(kode_haptic_add_profile(NULL, ok, 2U, 50U), "profile name is NULL");
    expect_refused(kode_haptic_add_profile("", ok, 2U, 50U), "profile name is empty");
    expect_refused(kode_haptic_add_profile("0123456789abcdef", ok, 2U, 50U),
                   "profile name '0123456789abcdef' is too long (15 characters at most)");
    expect_refused(kode_haptic_add_profile("Click", ok, 2U, 50U),
                   "'Click' is a built-in vibration");
    expect_refused(kode_haptic_add_profile("bad1", NULL, 2U, 50U), "pattern is NULL");
    expect_refused(kode_haptic_add_profile("bad2", ok, 0U, 50U), "pattern has no segment");
    expect_refused(kode_haptic_add_profile("bad3", many, (uint32_t)(KODE_HAPTIC_PATTERN_MAX + 1U), 50U),
                   "pattern has more than 32 segments");
    expect_refused(kode_haptic_add_profile("bad4", zero, 2U, 50U), "a segment of 0 ms");
    expect_refused(kode_haptic_add_profile("bad5", ok, 2U, 101U), "intensity is over 100");

    /* The longest name that fits is taken, and none of the refused is there. */
    TEST_ASSERT_TRUE(kode_haptic_add_profile("0123456789abcde", ok, 2U, 50U));
    TEST_ASSERT_FALSE(kode_haptic_play("bad1"));
    TEST_ASSERT_EQUAL_STRING("unknown vibration 'bad1'", kode_error());
    TEST_ASSERT_FALSE(kode_haptic_play("bad5"));
    TEST_ASSERT_EQUAL_UINT32(0U, queued());
}

/* ---- Intensity onto the motor's range ---------------------------------------- */

/** @brief One intensity and the gain the motor is asked for. */
typedef struct {
    uint8_t intensity;  /**< Percent, as the app declares it. */
    uint8_t gain;       /**< Percent the extended layer gets.      */
} drive_t;

TEST_CASE("intensity 0 to 100 is the motor's 0 to its rating", "[kode_haptic]")
{
    static const uint16_t ok[] = { 10U };
    static const drive_t  table[] = {
        { 100U, 100U }, { 50U, 50U }, { 25U, 25U }, { 1U, 1U }, { 0U, 0U }
    };

    fresh();
    for ( uint32_t i = 0U; (uint32_t)(sizeof(table) / sizeof(table[0])) > i; i++ )
    {
        TEST_ASSERT_TRUE(kode_haptic_add_profile("pulse", ok, 1U, table[i].intensity));
        TEST_ASSERT_TRUE(kode_haptic_play("pulse"));
        expect_play(1U, ok, table[i].gain);
        motion_support_haptic_up();
    }
}

/** @brief Prefix of the names that fill the table. */
#define TEST_FILL_PREFIX "fill"

/** @brief Bytes of a fill name: the prefix, one letter and the NUL. */
#define TEST_FILL_NAME_BYTES (sizeof(TEST_FILL_PREFIX) + 1U)

/** @brief The longest name there is, 15 characters. */
#define TEST_LONG_NAME "0123456789abcde"

/** @brief The names the cases above leave in the table. */
#define TEST_LEFTOVERS 2U

/* This case leaves the app's table full: put it after every other that adds a profile. */
TEST_CASE("exactly KODE_HAPTIC_PROFILES_MAX profiles fit, the next is refused, a name there still replaces",
          "[kode_haptic]")
{
    static const uint16_t ok[]    = { 10U, 20U };
    static const uint16_t other[] = { 7U };
    char                  name[TEST_FILL_NAME_BYTES];
    uint32_t              taken = 0U;
    bool                  added = true;

    fresh();
    /* The two names earlier cases leave: adding them again replaces or fills, whatever ran first. */
    TEST_ASSERT_TRUE(kode_haptic_add_profile("pulse", ok, 2U, 50U));
    TEST_ASSERT_TRUE(kode_haptic_add_profile(TEST_LONG_NAME, ok, 2U, 50U));

    (void)memcpy(name, TEST_FILL_PREFIX, sizeof(TEST_FILL_PREFIX));
    name[sizeof(TEST_FILL_PREFIX)] = '\0';
    for ( uint32_t i = 0U; (KODE_HAPTIC_PROFILES_MAX > i) && added; i++ )
    {
        name[sizeof(TEST_FILL_PREFIX) - 1U] = (char)('a' + (char)i);
        added = kode_haptic_add_profile(name, ok, 2U, 50U);
        if ( added )
        {
            taken++;
        }
    }
    TEST_ASSERT_FALSE_MESSAGE(added, "the table never filled");
    TEST_ASSERT_EQUAL_UINT32(KODE_HAPTIC_PROFILES_MAX - TEST_LEFTOVERS, taken);
    TEST_ASSERT_EQUAL_STRING("no room for another profile (16 at most)", kode_error());

    TEST_ASSERT_TRUE(kode_haptic_add_profile("filla", other, 1U, 33U));
    TEST_ASSERT_TRUE(kode_haptic_play("filla"));
    expect_play(1U, other, 33U);
}
