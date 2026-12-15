/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_look.c
 * @brief How a screen is drawn from what it holds: the mode, a text read as a number, the faces, the marks.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kode_time_us.h"
#include "kode_look.h"
#include "kode_screen_priv.h"
#include "kui_glyph_names.h"
#include "kui_tokens.h"

/** @brief Bytes of the marked text a case asks for. */
#define MARKED_BYTES 96U

/** @brief The colour the cases mark numbers with. */
#define YELLOW 0xFFAC00U

/** @brief Bytes of a part copied out of a text. */
#define PART_BYTES 32U

/** @brief The room the fitting cases give a number and its unit, px. */
#define ROOM 346

/** @brief The Greek letter mu, two bytes of UTF-8. */
#define MU "\xC2\xB5"

/** @brief The degree sign, two bytes of UTF-8. */
#define DEGREE "\xC2\xB0"

/** @brief The letter e with an acute accent, two bytes of UTF-8. */
#define E_ACUTE "\xC3\xA9"

/**
 * @brief Copy a part of a text out as a string.
 * @param text The text.
 * @param at   Where the part starts.
 * @param len  Its bytes, under PART_BYTES.
 * @param out  PART_BYTES of room.
 */
static void part(const char *text, size_t at, size_t len, char *out)
{
    TEST_ASSERT_LESS_THAN(PART_BYTES, len);
    (void)memcpy(out, &text[at], len);
    out[len] = '\0';
}

/**
 * @brief Check that a text reads as a name, a number and a unit.
 * @param text   The text.
 * @param name   The name expected.
 * @param number The number expected.
 * @param unit   The unit expected; "" for none.
 */
static void expect_named(const char *text, const char *name, const char *number, const char *unit)
{
    kode_look_text_t t;
    char             got[PART_BYTES];

    kode_look_read(text, &t);
    TEST_ASSERT_EQUAL_MESSAGE(KODE_LOOK_NAMED, t.shape, text);
    part(text, 0U, t.name_len, got);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(name, got, text);
    part(text, t.number_at, t.number_len, got);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(number, got, text);
    part(text, t.unit_at, t.unit_len, got);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(unit, got, text);
}

/**
 * @brief The shape a text reads as.
 * @param text The text.
 * @return Its shape.
 */
static kode_look_shape_t shape_of(const char *text)
{
    kode_look_text_t t;

    kode_look_read(text, &t);
    return t.shape;
}

/**
 * @brief Check what a text is marked as.
 * @param text   The text.
 * @param marked The marked text expected; "" when it is drawn as it is.
 */
static void expect_mark(const char *text, const char *marked)
{
    char         out[MARKED_BYTES];
    const size_t n = kode_look_mark(text, YELLOW, out, sizeof(out));

    TEST_ASSERT_EQUAL_STRING_MESSAGE(marked, out, text);
    TEST_ASSERT_EQUAL_MESSAGE(strlen(marked), n, text);
}

/**
 * @brief Check how a number is fitted in ROOM pixels.
 * @param mode   The screen's mode.
 * @param number The number.
 * @param w160   What it takes with its unit in the 160 px face.
 * @param w80    The same in the 80 px face.
 * @param w64    The same in the 64 px face.
 * @param face   The face expected.
 * @param beside Whether the unit is expected beside the number.
 */
static void expect_fit(kode_look_mode_t mode, const char *number, int32_t w160, int32_t w80, int32_t w64,
                       kode_look_face_t face, bool beside)
{
    int32_t need[KODE_LOOK_FACE_COUNT];

    need[KODE_LOOK_FACE_160] = w160;
    need[KODE_LOOK_FACE_80]  = w80;
    need[KODE_LOOK_FACE_64]  = w64;

    const kode_look_fit_t fit = kode_look_fit(mode, number, strlen(number), need, ROOM);

    TEST_ASSERT_EQUAL_MESSAGE(face, fit.face, number);
    TEST_ASSERT_EQUAL_MESSAGE(beside, fit.beside, number);
}

TEST_CASE("a screen's mode follows how many widgets it holds", "[kode_look]")
{
    TEST_ASSERT_EQUAL(KODE_LOOK_ONE, kode_look_mode(0U, false));
    TEST_ASSERT_EQUAL(KODE_LOOK_ONE, kode_look_mode(1U, false));
    TEST_ASSERT_EQUAL(KODE_LOOK_FEW, kode_look_mode(2U, false));
    TEST_ASSERT_EQUAL(KODE_LOOK_FEW, kode_look_mode(3U, false));
    TEST_ASSERT_EQUAL(KODE_LOOK_MANY, kode_look_mode(4U, false));
    TEST_ASSERT_EQUAL(KODE_LOOK_MANY, kode_look_mode(32U, false));
}

TEST_CASE("a screen with a canvas or an image is plain, whatever else it holds", "[kode_look]")
{
    TEST_ASSERT_EQUAL(KODE_LOOK_PLAIN, kode_look_mode(1U, true));
    TEST_ASSERT_EQUAL(KODE_LOOK_PLAIN, kode_look_mode(3U, true));
    TEST_ASSERT_EQUAL(KODE_LOOK_PLAIN, kode_look_mode(9U, true));
}

TEST_CASE("a name, a colon and a number read as a named number", "[kode_look]")
{
    expect_named("Presses: 2", "Presses", "2", "");
    expect_named("Level: 100 %", "Level", "100", "%");
    expect_named("Voltage: 4157 mV", "Voltage", "4157", "mV");
    expect_named("Temperature: -12.5 C", "Temperature", "-12.5", "C");
    expect_named("x: -0.03 g", "x", "-0.03", "g");
    expect_named("Top speed: 7 km/h", "Top speed", "7", "km/h");
    expect_named("n: 123456789", "n", "123456789", "");
    expect_named("d: 1 123456789012345", "d", "1", "123456789012345");
}

TEST_CASE("a named number's sign and point count among its nine characters", "[kode_look]")
{
    expect_named("x: -12345678", "x", "-12345678", "");
    expect_named("x: 1234.5678", "x", "1234.5678", "");
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("x: -123456789"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("x: 12345.6789"));
}

TEST_CASE("a unit is measured in bytes, whatever its letters", "[kode_look]")
{
    expect_named("t: 5 " DEGREE "C", "t", "5", DEGREE "C");
    expect_named("d: 1 " MU MU MU MU MU MU MU "g", "d", "1", MU MU MU MU MU MU MU "g");
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("d: 1 " MU MU MU MU MU MU MU MU));
}

TEST_CASE("a text that only looks like a named number is a sentence", "[kode_look]")
{
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Press the top button"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("up: up, presses 2"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Offline: no network: call first"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Presses:2"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Level: 100 % full"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Level: 12. %"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Level: - %"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Level: 100 "));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Time: 15:21"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("n: 1234567890"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("d: 1 1234567890123456"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("Tag 04A1B2C3"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of(""));
}

TEST_CASE("a text of digits and their signs alone is a number", "[kode_look]")
{
    kode_look_text_t t;

    kode_look_read("15:21:54", &t);
    TEST_ASSERT_EQUAL(KODE_LOOK_NUMBER, t.shape);
    TEST_ASSERT_EQUAL(0U, t.number_at);
    TEST_ASSERT_EQUAL(8U, t.number_len);
    TEST_ASSERT_EQUAL(0U, t.unit_len);
    TEST_ASSERT_EQUAL(KODE_LOOK_NUMBER, shape_of("42"));
    TEST_ASSERT_EQUAL(KODE_LOOK_NUMBER, shape_of("-12.5"));
    TEST_ASSERT_EQUAL(KODE_LOOK_NUMBER, shape_of("60 %"));
    TEST_ASSERT_EQUAL(KODE_LOOK_NUMBER, shape_of("3/4"));
    TEST_ASSERT_EQUAL(KODE_LOOK_NUMBER, shape_of(": 2"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("15:21 h"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("x 120, y 300"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("--"));
    TEST_ASSERT_EQUAL(KODE_LOOK_SENTENCE, shape_of("%"));
}

TEST_CASE("each mode starts from its biggest number face", "[kode_look]")
{
    TEST_ASSERT_EQUAL(KODE_LOOK_FACE_160, kode_look_face_first(KODE_LOOK_ONE));
    TEST_ASSERT_EQUAL(KODE_LOOK_FACE_80, kode_look_face_first(KODE_LOOK_FEW));
    TEST_ASSERT_EQUAL(KODE_LOOK_FACE_64, kode_look_face_first(KODE_LOOK_MANY));
    TEST_ASSERT_EQUAL(KODE_LOOK_FACE_64, kode_look_face_first(KODE_LOOK_PLAIN));
}

TEST_CASE("a face has a number only when it draws every character of it", "[kode_look]")
{
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_160, "100", 3U));
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_160, "60 %", 4U));
    TEST_ASSERT_FALSE(kode_look_face_has(KODE_LOOK_FACE_160, "-5", 2U));
    TEST_ASSERT_FALSE(kode_look_face_has(KODE_LOOK_FACE_160, "1.5", 3U));
    TEST_ASSERT_FALSE(kode_look_face_has(KODE_LOOK_FACE_160, "15:21", 5U));
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_80, "-12.5", 5U));
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_80, "15:21:54", 8U));
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_80, "+3/4 %", 6U));
    TEST_ASSERT_FALSE(kode_look_face_has(KODE_LOOK_FACE_80, "1,5", 3U));
    TEST_ASSERT_FALSE(kode_look_face_has(KODE_LOOK_FACE_80, "0x1F", 4U));
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_64, "0x1F", 4U));
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_64, "1,5", 3U));
}

TEST_CASE("a face is asked only about the bytes it is given", "[kode_look]")
{
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_160, "100 mV", 3U));
    TEST_ASSERT_TRUE(kode_look_face_has(KODE_LOOK_FACE_160, "", 0U));
}

TEST_CASE("a number takes the biggest face of its mode that has it and fits", "[kode_look]")
{
    expect_fit(KODE_LOOK_ONE, "87", 300, 150, 120, KODE_LOOK_FACE_160, true);
    expect_fit(KODE_LOOK_ONE, "87", ROOM, 150, 120, KODE_LOOK_FACE_160, true);
    expect_fit(KODE_LOOK_ONE, "87", ROOM + 1, 150, 120, KODE_LOOK_FACE_80, true);
    expect_fit(KODE_LOOK_ONE, "87", 400, 400, 120, KODE_LOOK_FACE_64, true);
    expect_fit(KODE_LOOK_ONE, "-5", 100, 100, 100, KODE_LOOK_FACE_80, true);
    expect_fit(KODE_LOOK_ONE, "0x1F", 100, 100, 100, KODE_LOOK_FACE_64, true);
    expect_fit(KODE_LOOK_FEW, "87", 100, 150, 120, KODE_LOOK_FACE_80, true);
    expect_fit(KODE_LOOK_FEW, "87", 100, 400, 120, KODE_LOOK_FACE_64, true);
    expect_fit(KODE_LOOK_MANY, "87", 100, 100, 120, KODE_LOOK_FACE_64, true);
    expect_fit(KODE_LOOK_PLAIN, "87", 100, 100, 120, KODE_LOOK_FACE_64, true);
}

TEST_CASE("a number too wide with its unit in every face has the unit under it", "[kode_look]")
{
    expect_fit(KODE_LOOK_ONE, "87", 900, 500, ROOM + 1, KODE_LOOK_FACE_64, false);
    expect_fit(KODE_LOOK_FEW, "87", 100, 500, 400, KODE_LOOK_FACE_64, false);
    expect_fit(KODE_LOOK_MANY, "87", 100, 100, 400, KODE_LOOK_FACE_64, false);
    expect_fit(KODE_LOOK_PLAIN, "87", 100, 100, 400, KODE_LOOK_FACE_64, false);
    expect_fit(KODE_LOOK_ONE, "0x1F", 100, 100, 400, KODE_LOOK_FACE_64, false);
}

TEST_CASE("each number of a text is marked whole", "[kode_look]")
{
    expect_mark("Level: 100 %", "Level: #FFAC00 100# %");
    expect_mark("x: -0.03 g", "x: #FFAC00 -0.03# g");
    expect_mark("15:21:54", "#FFAC00 15:21:54#");
    expect_mark("up: up, presses 2", "up: up, presses #FFAC00 2#");
    expect_mark("x 120, y 300", "x #FFAC00 120#, y #FFAC00 300#");
    expect_mark("Level: 100%", "Level: #FFAC00 100#%");
}

TEST_CASE("digits joined by points and colons are one number", "[kode_look]")
{
    expect_mark("1.2.3", "#FFAC00 1.2.3#");
    expect_mark("12:30.5", "#FFAC00 12:30.5#");
    expect_mark("at 192.168.1.100 now", "at #FFAC00 192.168.1.100# now");
    expect_mark("1..2", "#FFAC00 1#..#FFAC00 2#");
}

TEST_CASE("digits a letter or an underscore touches are part of a word and stay as they are", "[kode_look]")
{
    expect_mark("button_2", "");
    expect_mark("GPIO_8", "");
    expect_mark("2_3", "");
    expect_mark("a_1 and 2", "a_1 and #FFAC00 2#");
    expect_mark("IO8 to IO21", "");
    expect_mark("v1.2.3", "");
    expect_mark("KODE1R8JZ1R7783", "");
    expect_mark("Tag 04A1B2C3", "");
    expect_mark("5V", "");
    expect_mark("5V and 12 ms", "5V and #FFAC00 12# ms");
    expect_mark("the 3rd of 4", "the 3rd of #FFAC00 4#");
    expect_mark("x-1", "x-#FFAC00 1#");
}

TEST_CASE("only an ASCII letter makes digits part of a word", "[kode_look]")
{
    expect_mark("23" DEGREE "C", "#FFAC00 23#" DEGREE "C");
    expect_mark("caf" E_ACUTE "5", "caf" E_ACUTE "#FFAC00 5#");
}

TEST_CASE("a minus is a number's only when nothing of a word stands before it", "[kode_look]")
{
    expect_mark("-5", "#FFAC00 -5#");
    expect_mark("from -5 to 5", "from #FFAC00 -5# to #FFAC00 5#");
    expect_mark("3-1", "#FFAC00 3#-#FFAC00 1#");
    expect_mark("5.", "#FFAC00 5#.");
    expect_mark("5:", "#FFAC00 5#:");
}

TEST_CASE("a text with no number, or with the recolour's own character, is drawn as it is", "[kode_look]")
{
    expect_mark("Press the top button", "");
    expect_mark("", "");
    expect_mark("Channel #3", "");
    expect_mark("3 # 4", "");
}

TEST_CASE("a marked text that does not fit is drawn as it is", "[kode_look]")
{
    char   out[MARKED_BYTES];
    size_t n;

    /* "a #FFAC00 1#" is 12 bytes and its NUL. */
    n = kode_look_mark("a 1", YELLOW, out, 13U);
    TEST_ASSERT_EQUAL(12U, n);
    TEST_ASSERT_EQUAL_STRING("a #FFAC00 1#", out);
    n = kode_look_mark("a 1", YELLOW, out, 12U);
    TEST_ASSERT_EQUAL(0U, n);
    TEST_ASSERT_EQUAL_STRING("", out);
    n = kode_look_mark("abc 1", YELLOW, out, 3U);
    TEST_ASSERT_EQUAL(0U, n);
    TEST_ASSERT_EQUAL_STRING("", out);
}

TEST_CASE("what follows a marked number must fit too", "[kode_look]")
{
    char   out[MARKED_BYTES];
    size_t n;

    /* "#FFAC00 1# ab" is 13 bytes and its NUL. */
    n = kode_look_mark("1 ab", YELLOW, out, 14U);
    TEST_ASSERT_EQUAL(13U, n);
    TEST_ASSERT_EQUAL_STRING("#FFAC00 1# ab", out);
    n = kode_look_mark("1 ab", YELLOW, out, 13U);
    TEST_ASSERT_EQUAL(0U, n);
    TEST_ASSERT_EQUAL_STRING("", out);
    /* A word's digits are copied whole or not at all. */
    n = kode_look_mark("IO12345 6", YELLOW, out, 7U);
    TEST_ASSERT_EQUAL(0U, n);
    TEST_ASSERT_EQUAL_STRING("", out);
}

TEST_CASE("a colour is written as six hex digits", "[kode_look]")
{
    char out[MARKED_BYTES];

    (void)kode_look_mark("7", 0x00028AU, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("#00028A 7#", out);
    (void)kode_look_mark("7", 0xDED7CDU, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("#DED7CD 7#", out);
}

/* ---- When a frame is due ------------------------------------------------- */

/** @brief One tick of the timer the cases arm, us: the QP tick of the board. */
#define TICK_US 1000U

/** @brief One refresh of the panel the cases schedule, us: KBSP_LCD_FRAME_US. */
#define PERIOD_US 16835U

/** @brief The panel's refresh, Hz, as the board's makers give it. */
#define PANEL_HZ 59.4f

/** @brief How far the rate the cases measure may be from the panel's, Hz. */
#define PANEL_HZ_TOL 0.01f

/** @brief Microseconds in a second. */
#define US_PER_S 1000000.0f

/** @brief Frames a loop is followed for. */
#define FRAMES 600U

/** @brief What a quick loop does between two waits, us. */
#define WORK_US 5000U

/** @brief A frame that fits a refresh, as the board measured one of widgets over a moving stage, us. */
#define FIT_FRAME_US 12000U

/** @brief A frame a little longer than a refresh, us. */
#define SLOW_FRAME_US 17000U

/** @brief How far the stamp of a refresh is off its true time at most, us. */
#define JITTER_US 200U

/** @brief The steps the jitter cases take across -JITTER_US..JITTER_US, us. */
#define JITTER_STEP_US 25U

/** @brief How far the panel's clock is off the frames' clock, parts per million. */
#define DRIFT_PPM 100U

/** @brief Parts in a million. */
#define PPM 1000000U

/** @brief Frames in an hour at the panel's rate. */
#define FRAMES_HOUR 213840U

/** @brief Refreshes a stale stamp is behind now. */
#define STALE_REFRESHES 1000U

/** @brief A pause of 40 minutes, us. */
#define PAUSE_40_MIN_US 2400000000U

/** @brief A pause of 71 minutes, us: under the 32-bit clock's wrap of about 71.6. */
#define PAUSE_71_MIN_US 4260000000U

/** @brief Where the cases' clock starts, us: not on a tick. */
#define START_US 7123U

/** @brief Where the simulated panel's first refresh ends, us: the clock wraps 65 ms on. */
#define WRAP_START_US 0xFFFF0000U

/** @brief The pseudo-random jitter's multiplier and increment (Numerical Recipes' LCG). */
#define LCG_MUL 1664525U
#define LCG_ADD 1013904223U

/**
 * @brief The panel's refreshes with a stamp at @p at.
 * @param at When it ended a refresh.
 * @return The refreshes, PERIOD_US apart, seen.
 */
static kode_look_refresh_t refresh_at(uint32_t at)
{
    const kode_look_refresh_t r = { at, PERIOD_US, true };

    return r;
}

/** @brief A panel that has ended no refresh. */
static const kode_look_refresh_t NO_REFRESH = { 0U, PERIOD_US, false };

/**
 * @brief When a one-shot armed for @p due at @p now fires, ticks falling on
 *        multiples of TICK_US, armed again while early.
 * @param due When the frame is due.
 * @param now When it is armed.
 * @return When the frame is answered.
 */
static uint32_t timer_fire(uint32_t due, uint32_t now)
{
    uint32_t t     = now;
    uint32_t ticks = kode_look_frame_ticks(due, t, TICK_US, false);

    while ( 0U != ticks )
    {
        /* The first tick after arming may come at once: the earliest it fires. */
        t     = ((t / TICK_US) + ticks) * TICK_US;
        ticks = kode_look_frame_ticks(due, t, TICK_US, false);
    }
    return t;
}

/** @brief A loop of waits with no refresh seen: the time each was due and answered at. */
typedef struct {
    uint32_t last_due;  /**< When the last frame was due.  */
    bool     known;     /**< A frame has been answered.     */
    uint32_t due;       /**< When this one was due.          */
    uint32_t at;        /**< When this one was answered.     */
} loop_t;

/**
 * @brief One wait of a loop, asked at @p now, with no refresh seen.
 * @param l   The loop.
 * @param now When the wait is asked.
 */
static void loop_wait(loop_t *l, uint32_t now)
{
    l->due      = kode_look_frame_due(l->last_due, now, l->known, &NO_REFRESH, 1U);
    l->at       = timer_fire(l->due, now);
    l->last_due = l->due;
    l->known    = true;
}

TEST_CASE("a one-shot fires no earlier than a frame's due time", "[kode_look]")
{
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_frame_ticks(100U, 100U, TICK_US, false));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_frame_ticks(100U, 200U, TICK_US, false));
    TEST_ASSERT_EQUAL_UINT32(1U, kode_look_frame_ticks(101U, 100U, TICK_US, false));
    TEST_ASSERT_EQUAL_UINT32(1U, kode_look_frame_ticks(100U + TICK_US, 100U, TICK_US, false));
    TEST_ASSERT_EQUAL_UINT32(2U, kode_look_frame_ticks(101U + TICK_US, 100U, TICK_US, false));
    /* Across the clock's wrap. */
    TEST_ASSERT_EQUAL_UINT32(1U, kode_look_frame_ticks(10U, 0xFFFFFF00U, TICK_US, false));
}

TEST_CASE("with a flip on its way a one-shot fires up to a tick early: the flip's wait lands the frame", "[kode_look]")
{
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_frame_ticks(100U, 100U, TICK_US, true));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_frame_ticks(100U, 200U, TICK_US, true));
    /* Less than a tick away: now. */
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_frame_ticks(101U, 100U, TICK_US, true));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_frame_ticks((100U + TICK_US) - 1U, 100U, TICK_US, true));
    TEST_ASSERT_EQUAL_UINT32(1U, kode_look_frame_ticks(100U + TICK_US, 100U, TICK_US, true));
    TEST_ASSERT_EQUAL_UINT32(1U, kode_look_frame_ticks(101U + TICK_US, 100U, TICK_US, true));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_frame_ticks(10U, 0xFFFFFF00U, TICK_US, true));
}

TEST_CASE("a frame fired up to a tick early leaves the next due a refresh after its own", "[kode_look]")
{
    const uint32_t            due = START_US + PERIOD_US;
    const kode_look_refresh_t r   = refresh_at(START_US);

    for ( uint32_t early = 1U; TICK_US >= early; early += TICK_US / 4U )
    {
        TEST_ASSERT_EQUAL_UINT32(due + PERIOD_US, kode_look_frame_due(due, due - early, true, &r, 1U));
    }
}

TEST_CASE("a frame is due at the panel's first refresh at or after the wait", "[kode_look]")
{
    const kode_look_refresh_t r = refresh_at(START_US);

    TEST_ASSERT_EQUAL_UINT32(START_US, kode_look_frame_due(0U, START_US, false, &r, 1U));
    TEST_ASSERT_EQUAL_UINT32(START_US + PERIOD_US, kode_look_frame_due(0U, START_US + 1U, false, &r, 1U));
    TEST_ASSERT_EQUAL_UINT32(START_US + PERIOD_US, kode_look_frame_due(0U, START_US + WORK_US, false, &r, 1U));
    TEST_ASSERT_EQUAL_UINT32(START_US + PERIOD_US,
                             kode_look_frame_due(0U, START_US + PERIOD_US, false, &r, 1U));
    TEST_ASSERT_EQUAL_UINT32(START_US + (2U * PERIOD_US),
                             kode_look_frame_due(0U, START_US + PERIOD_US + 1U, false, &r, 1U));
    /* No refresh length: at once. */
    const kode_look_refresh_t none = { START_US, 0U, true };

    TEST_ASSERT_EQUAL_UINT32(START_US + WORK_US, kode_look_frame_due(START_US, START_US + WORK_US, true, &none, 1U));
}

TEST_CASE("a frame is due on the refresh while its stamp jitters by 200 us", "[kode_look]")
{
    const uint32_t refresh = START_US + (3U * PERIOD_US);

    for ( uint32_t k = 0U; ((2U * JITTER_US) / JITTER_STEP_US) >= k; k++ )
    {
        const uint32_t            stamp = (refresh - JITTER_US) + (k * JITTER_STEP_US);
        const kode_look_refresh_t r     = refresh_at(stamp);
        /* The last frame was due at this refresh, as an older stamp put it. */
        const uint32_t last = (refresh + JITTER_US) - (k * JITTER_STEP_US);
        const uint32_t due  = kode_look_frame_due(last, refresh + FIT_FRAME_US, true, &r, 1U);
        const uint32_t off  = due - (refresh + PERIOD_US);

        TEST_ASSERT_TRUE((off <= JITTER_US) || (off >= (0U - JITTER_US)));
    }
    /* A stamp a moment after now, which the read order never gives: still within a refresh. */
    {
        const kode_look_refresh_t r   = refresh_at(refresh + 30U);
        const uint32_t            due = kode_look_frame_due(0U, refresh, false, &r, 1U);

        TEST_ASSERT_TRUE((due - refresh) < PERIOD_US);
    }
}

/**
 * @brief A loop that draws its frame and waits again, against a panel whose
 *        refreshes run @p ppm_fast parts per million fast or slow, stamped
 *        with jitter; every frame shows exactly @p step refreshes after the last.
 * @param work   A frame's cost, from its start to its flip, us.
 * @param fast   true when the panel's refresh is longer than PERIOD_US by DRIFT_PPM; false shorter.
 * @param frames Frames the loop is followed for.
 * @param step   Refreshes expected between two frames shown.
 */
static void panel_loop(uint32_t work, bool fast, uint32_t frames, uint32_t step)
{
    /* The panel's true refresh, in millionths of a microsecond. */
    uint64_t true_len = (uint64_t)PERIOD_US * PPM;
    uint64_t t        = (uint64_t)WRAP_START_US + START_US;
    uint64_t shown_at = 0U;
    uint64_t shown_k  = 0U;
    uint32_t last_due = 0U;
    bool     known    = false;
    uint32_t seed     = START_US;
    kode_look_pace_t p;

    if ( fast )
    {
        true_len += (uint64_t)PERIOD_US * DRIFT_PPM;
    }
    else
    {
        true_len -= (uint64_t)PERIOD_US * DRIFT_PPM;
    }
    kode_look_pace_init(&p);
    for ( uint32_t n = 0U; frames > n; n++ )
    {
        /* The last refresh the panel ended by t, stamped up to JITTER_US off. */
        const uint64_t k_now  = ((t - WRAP_START_US) * PPM) / true_len;
        const uint64_t r_now  = WRAP_START_US + ((k_now * true_len) / PPM);
        seed                  = (seed * LCG_MUL) + LCG_ADD;
        const uint32_t jitter = (seed >> 16U) % ((2U * JITTER_US) + 1U);
        const kode_look_refresh_t r = refresh_at((uint32_t)(r_now + jitter) - JITTER_US);
        const uint32_t due    = kode_look_frame_due(last_due, (uint32_t)t, known, &r, p.div);
        uint64_t       start  = t + ((uint64_t)kode_look_frame_ticks(due, (uint32_t)t, TICK_US, false) * TICK_US);

        /* The frame waits for the last flip to be shown, draws, and flips. */
        if ( start < shown_at )
        {
            start = shown_at;
        }
        const uint64_t post = start + work;
        const uint64_t k    = ((((post - WRAP_START_US) * PPM) + true_len) - 1U) / true_len;

        /* The pace rises after KODE_LOOK_PACE_RISE frames that need more: from then on. */
        if ( (0U != n) && ((1U == step) || (KODE_LOOK_PACE_RISE < n)) )
        {
            TEST_ASSERT_EQUAL_UINT64(shown_k + step, k);
        }
        shown_k  = k;
        shown_at = WRAP_START_US + ((k * true_len) / PPM);
        (void)kode_look_pace_note(&p, work, PERIOD_US);
        last_due = due;
        known    = true;
        /* The answer, and the next wait at once. */
        t = post;
    }
}

TEST_CASE("a loop whose frame takes 12 ms is shown at every refresh", "[kode_look]")
{
    panel_loop(FIT_FRAME_US, true, FRAMES, 1U);
}

TEST_CASE("a loop whose frame takes 17 ms is shown at every second refresh", "[kode_look]")
{
    panel_loop(SLOW_FRAME_US, true, FRAMES, 2U);
}

TEST_CASE("a panel 100 ppm off for an hour drops no frame and shows none twice in a refresh", "[kode_look]")
{
    panel_loop(FIT_FRAME_US, true, FRAMES_HOUR, 1U);
    panel_loop(FIT_FRAME_US, false, FRAMES_HOUR, 1U);
}

TEST_CASE("a pace of two or three refreshes puts the frame that many after the last", "[kode_look]")
{
    const kode_look_refresh_t r = refresh_at(START_US);
    const uint32_t            now = START_US + WORK_US;

    TEST_ASSERT_EQUAL_UINT32(START_US + PERIOD_US, kode_look_frame_due(START_US, now, true, &r, 1U));
    TEST_ASSERT_EQUAL_UINT32(START_US + (2U * PERIOD_US), kode_look_frame_due(START_US, now, true, &r, 2U));
    TEST_ASSERT_EQUAL_UINT32(START_US + (3U * PERIOD_US), kode_look_frame_due(START_US, now, true, &r, 3U));
    /* The last frame due a little after its refresh, as a jittered stamp put it: the same. */
    TEST_ASSERT_EQUAL_UINT32(START_US + (2U * PERIOD_US),
                             kode_look_frame_due(START_US + JITTER_US, now, true, &r, 2U));
    /* A pace of 0 is one refresh. */
    TEST_ASSERT_EQUAL_UINT32(START_US + PERIOD_US, kode_look_frame_due(START_US, now, true, &r, 0U));
    /* Already that long after the last: the next refresh. */
    TEST_ASSERT_EQUAL_UINT32(START_US + (4U * PERIOD_US),
                             kode_look_frame_due(START_US, START_US + (3U * PERIOD_US) + 1U, true, &r, 2U));
}

TEST_CASE("a stamp many refreshes old keeps the frames on its refreshes", "[kode_look]")
{
    const uint32_t now     = START_US + WORK_US;
    const uint32_t stamp[] = { now - ((STALE_REFRESHES * PERIOD_US) + 123U), now - PAUSE_40_MIN_US,
                               now - PAUSE_71_MIN_US, now - KODE_TIME_HALF + 1U };

    for ( uint32_t i = 0U; (sizeof(stamp) / sizeof(stamp[0])) > i; i++ )
    {
        const kode_look_refresh_t r   = refresh_at(stamp[i]);
        const uint32_t            due = kode_look_frame_due(0U, now, false, &r, 1U);

        TEST_ASSERT_TRUE((due - now) < PERIOD_US);
        TEST_ASSERT_EQUAL_UINT32(0U, (due - stamp[i]) % PERIOD_US);
    }
}

TEST_CASE("with no refresh seen, a steady loop is answered at 59.4 Hz", "[kode_look]")
{
    loop_t   l     = { 0U, false, 0U, 0U };
    uint32_t first = 0U;

    loop_wait(&l, START_US);
    TEST_ASSERT_EQUAL_UINT32(START_US, l.due);
    first = l.at;
    for ( uint32_t k = 1U; FRAMES > k; k++ )
    {
        loop_wait(&l, l.at + WORK_US);
        TEST_ASSERT_EQUAL_UINT32(START_US + (k * PERIOD_US), l.due);
        TEST_ASSERT_TRUE(l.at >= l.due);
        TEST_ASSERT_LESS_THAN_UINT32(TICK_US, l.at - l.due);
    }

    const float hz = ((float)(FRAMES - 1U) * US_PER_S) / (float)(l.at - first);

    TEST_ASSERT_FLOAT_WITHIN(PANEL_HZ_TOL, PANEL_HZ, hz);
}

TEST_CASE("with no refresh seen, a loop that asks again at once is answered a refresh apart", "[kode_look]")
{
    loop_t   l    = { 0U, false, 0U, 0U };
    uint32_t last = 0U;

    loop_wait(&l, START_US);
    last = l.due;
    for ( uint32_t k = 1U; FRAMES > k; k++ )
    {
        loop_wait(&l, l.at);
        TEST_ASSERT_EQUAL_UINT32(last + PERIOD_US, l.due);
        last = l.due;
    }
}

/**
 * @brief A wait after a pause of @p gap us is due within two refreshes, and armed for no more.
 * @param gap The pause after the last frame's due time.
 */
static void pause_case(uint32_t gap)
{
    const uint32_t            last = START_US;
    const uint32_t            now  = last + gap;
    const kode_look_refresh_t r    = refresh_at(now - WORK_US);
    const uint32_t            due  = kode_look_frame_due(last, now, true, &NO_REFRESH, 1U);
    const uint32_t            seen = kode_look_frame_due(last, now, true, &r, 1U);

    TEST_ASSERT_TRUE((due - now) < (2U * PERIOD_US));
    TEST_ASSERT_TRUE(kode_look_frame_ticks(due, now, TICK_US, false) <= (((2U * PERIOD_US) + TICK_US - 1U) / TICK_US));
    TEST_ASSERT_TRUE((seen - now) < (2U * PERIOD_US));
}

TEST_CASE("a wait after a pause of any length is due within two refreshes", "[kode_look]")
{
    pause_case(PAUSE_40_MIN_US);
    pause_case(PAUSE_71_MIN_US);
    pause_case(KODE_TIME_HALF);
    pause_case(KODE_TIME_HALF - 1U);
    pause_case(0xFFFFFFFFU);
    pause_case(2U * PERIOD_US);
    pause_case((2U * PERIOD_US) + 1U);
}

TEST_CASE("the frames run on across the clock's wrap", "[kode_look]")
{
    const uint32_t            last = 0xFFFFFFFFU - (PERIOD_US / 2U);
    const kode_look_refresh_t r    = refresh_at(last);

    TEST_ASSERT_EQUAL_UINT32(last + PERIOD_US, kode_look_frame_due(last, last + WORK_US, true, &NO_REFRESH, 1U));
    TEST_ASSERT_EQUAL_UINT32(last + PERIOD_US, kode_look_frame_due(last, last, true, &NO_REFRESH, 1U));
    TEST_ASSERT_EQUAL_UINT32(last + PERIOD_US, kode_look_frame_due(last, last + WORK_US, true, &r, 1U));
    TEST_ASSERT_EQUAL_UINT32(last + (2U * PERIOD_US), kode_look_frame_due(last, last + WORK_US, true, &r, 2U));
}

/* ---- The new widgets' room in each mode ---------------------------------------- */

TEST_CASE("a switch is a label over a big toggle alone, a line among few and a row among many", "[kode_look]")
{
    kode_look_switch_t sw;

    kode_look_switch(KODE_LOOK_ONE, &sw);
    TEST_ASSERT_EQUAL_INT32(177, sw.h);
    TEST_ASSERT_EQUAL_INT32(176, sw.toggle_w);
    TEST_ASSERT_EQUAL_INT32(96, sw.toggle_h);
    TEST_ASSERT_EQUAL_INT32(8, sw.pad);
    TEST_ASSERT_EQUAL_INT32(32, sw.gap);
    TEST_ASSERT_TRUE(sw.stacked);
    TEST_ASSERT_FALSE(sw.row);

    kode_look_switch(KODE_LOOK_FEW, &sw);
    TEST_ASSERT_EQUAL_INT32(64, sw.h);
    TEST_ASSERT_EQUAL_INT32(112, sw.toggle_w);
    TEST_ASSERT_EQUAL_INT32(64, sw.toggle_h);
    TEST_ASSERT_EQUAL_INT32(6, sw.pad);
    TEST_ASSERT_FALSE(sw.stacked);
    TEST_ASSERT_FALSE(sw.row);

    kode_look_switch(KODE_LOOK_MANY, &sw);
    TEST_ASSERT_EQUAL_INT32(56, sw.h);
    TEST_ASSERT_EQUAL_INT32(76, sw.toggle_w);
    TEST_ASSERT_EQUAL_INT32(44, sw.toggle_h);
    TEST_ASSERT_EQUAL_INT32(4, sw.pad);
    TEST_ASSERT_EQUAL_INT32(6, sw.end);
    TEST_ASSERT_TRUE(sw.row);

    /* A screen with a canvas draws it as a row, as a placed one is. */
    kode_look_switch_t plain;

    kode_look_switch(KODE_LOOK_PLAIN, &plain);
    TEST_ASSERT_EQUAL_INT32(sw.h, plain.h);
    TEST_ASSERT_EQUAL_INT32(sw.toggle_w, plain.toggle_w);
    TEST_ASSERT_EQUAL_INT32(sw.pad, plain.pad);
    TEST_ASSERT_TRUE(plain.row);
}

TEST_CASE("a slider is its name and number over a big level alone, a smaller one among few and a row among many", "[kode_look]")
{
    kode_look_slider_t sl;

    kode_look_slider(KODE_LOOK_ONE, &sl);
    TEST_ASSERT_EQUAL_INT32(231, sl.h);
    TEST_ASSERT_EQUAL_INT32(34, sl.name_h);
    TEST_ASSERT_EQUAL_INT32(4, sl.name_gap);
    TEST_ASSERT_EQUAL_INT32(117, sl.number_h);
    TEST_ASSERT_EQUAL_INT32(36, sl.gap);
    TEST_ASSERT_EQUAL_INT32(16, sl.track);
    TEST_ASSERT_EQUAL_INT32(12, sl.knob_pad);
    TEST_ASSERT_EQUAL_INT32(346, sl.track_w);
    TEST_ASSERT_EQUAL_INT32(20, sl.overhang);
    TEST_ASSERT_EQUAL_INT32(386, sl.box_w);
    TEST_ASSERT_TRUE(sl.stacked);
    TEST_ASSERT_FALSE(sl.row);

    kode_look_slider(KODE_LOOK_FEW, &sl);
    TEST_ASSERT_EQUAL_INT32(83, sl.h);
    TEST_ASSERT_EQUAL_INT32(0, sl.name_h);
    TEST_ASSERT_EQUAL_INT32(41, sl.number_h);
    TEST_ASSERT_EQUAL_INT32(14, sl.gap);
    TEST_ASSERT_EQUAL_INT32(12, sl.track);
    TEST_ASSERT_EQUAL_INT32(8, sl.knob_pad);
    TEST_ASSERT_EQUAL_INT32(346, sl.track_w);
    TEST_ASSERT_EQUAL_INT32(14, sl.overhang);
    TEST_ASSERT_EQUAL_INT32(374, sl.box_w);
    TEST_ASSERT_TRUE(sl.stacked);

    kode_look_slider(KODE_LOOK_MANY, &sl);
    TEST_ASSERT_EQUAL_INT32(56, sl.h);
    TEST_ASSERT_EQUAL_INT32(12, sl.track);
    TEST_ASSERT_EQUAL_INT32(8, sl.knob_pad);
    TEST_ASSERT_EQUAL_INT32(14, sl.gap);
    TEST_ASSERT_EQUAL_INT32(20, sl.end);
    TEST_ASSERT_EQUAL_INT32(120, sl.level_w);
    TEST_ASSERT_EQUAL_INT32(26, sl.side);
    TEST_ASSERT_EQUAL_INT32(0, sl.track_w);
    TEST_ASSERT_EQUAL_INT32(0, sl.overhang);
    TEST_ASSERT_FALSE(sl.stacked);
    TEST_ASSERT_TRUE(sl.row);

    kode_look_slider_t plain;

    kode_look_slider(KODE_LOOK_PLAIN, &plain);
    TEST_ASSERT_EQUAL_INT32(sl.h, plain.h);
    TEST_ASSERT_TRUE(plain.row);
}

TEST_CASE("the body is wider by a stacked slider's overhang on each side, its content where it was", "[kode_look]")
{
    kode_look_body_t b;

    kode_look_body(KODE_LOOK_ONE, &b);
    TEST_ASSERT_EQUAL_INT32(12, b.x);
    TEST_ASSERT_EQUAL_INT32(386, b.w);
    TEST_ASSERT_EQUAL_INT32(20, b.pad);

    kode_look_body(KODE_LOOK_FEW, &b);
    TEST_ASSERT_EQUAL_INT32(18, b.x);
    TEST_ASSERT_EQUAL_INT32(374, b.w);
    TEST_ASSERT_EQUAL_INT32(14, b.pad);

    kode_look_body(KODE_LOOK_MANY, &b);
    TEST_ASSERT_EQUAL_INT32(32, b.x);
    TEST_ASSERT_EQUAL_INT32(346, b.w);
    TEST_ASSERT_EQUAL_INT32(0, b.pad);

    kode_look_body(KODE_LOOK_PLAIN, &b);
    TEST_ASSERT_EQUAL_INT32(32, b.x);
    TEST_ASSERT_EQUAL_INT32(346, b.w);
    TEST_ASSERT_EQUAL_INT32(0, b.pad);
}

TEST_CASE("a value is held between its ends, and a drag counts only when its whole number moves", "[kode_look]")
{
    TEST_ASSERT_EQUAL_INT32(100, kode_look_value_clamp(0, 100, 150));
    TEST_ASSERT_EQUAL_INT32(0, kode_look_value_clamp(0, 100, -5));
    TEST_ASSERT_EQUAL_INT32(42, kode_look_value_clamp(0, 100, 42));
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, kode_look_value_clamp(INT32_MIN, INT32_MAX, INT32_MIN));
    TEST_ASSERT_EQUAL_INT32(-3, kode_look_value_clamp(-10, -3, 7));

    int32_t shown = 40;

    TEST_ASSERT_FALSE(kode_look_value_take(&shown, 40));
    TEST_ASSERT_EQUAL_INT32(40, shown);
    TEST_ASSERT_TRUE(kode_look_value_take(&shown, 41));
    TEST_ASSERT_EQUAL_INT32(41, shown);
    TEST_ASSERT_FALSE(kode_look_value_take(&shown, 41));
}

TEST_CASE("a progress bar is its name and per cent over a bar alone or among few and a row of 64 among many", "[kode_look]")
{
    kode_look_progress_t pb;

    kode_look_progress(KODE_LOOK_ONE, &pb);
    TEST_ASSERT_EQUAL_INT32(207, pb.h);
    TEST_ASSERT_EQUAL_INT32(34, pb.name_h);
    TEST_ASSERT_EQUAL_INT32(4, pb.name_gap);
    TEST_ASSERT_EQUAL_INT32(117, pb.number_h);
    TEST_ASSERT_EQUAL_INT32(36, pb.gap);
    TEST_ASSERT_EQUAL_INT32(16, pb.bar);
    TEST_ASSERT_FALSE(pb.row);

    kode_look_progress(KODE_LOOK_FEW, &pb);
    TEST_ASSERT_EQUAL_INT32(67, pb.h);
    TEST_ASSERT_EQUAL_INT32(0, pb.name_h);
    TEST_ASSERT_EQUAL_INT32(41, pb.number_h);
    TEST_ASSERT_EQUAL_INT32(14, pb.gap);
    TEST_ASSERT_EQUAL_INT32(12, pb.bar);
    TEST_ASSERT_FALSE(pb.row);

    kode_look_progress(KODE_LOOK_MANY, &pb);
    TEST_ASSERT_EQUAL_INT32(64, pb.h);
    TEST_ASSERT_EQUAL_INT32(34, pb.number_h);
    TEST_ASSERT_EQUAL_INT32(8, pb.bar);
    TEST_ASSERT_EQUAL_INT32(9, pb.top);
    TEST_ASSERT_EQUAL_INT32(10, pb.foot);
    TEST_ASSERT_EQUAL_INT32(26, pb.side);
    /* The bar fills the row inside its sides: 294 in a row of 346. */
    TEST_ASSERT_EQUAL_INT32(294, KODE_LOOK_BODY_W - (2 * pb.side));
    /* The bar stands at the row's y + 46. */
    TEST_ASSERT_EQUAL_INT32(46, pb.top + pb.number_h + pb.gap);
    TEST_ASSERT_TRUE(pb.row);

    kode_look_progress_t plain;

    kode_look_progress(KODE_LOOK_PLAIN, &plain);
    TEST_ASSERT_EQUAL_INT32(pb.h, plain.h);
    TEST_ASSERT_TRUE(plain.row);
}

TEST_CASE("a value's per cent of its range is whole, and right at both ends of an int32_t", "[kode_look]")
{
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_percent(0, 100, 0));
    TEST_ASSERT_EQUAL_UINT32(42U, kode_look_percent(0, 100, 42));
    TEST_ASSERT_EQUAL_UINT32(100U, kode_look_percent(0, 100, 100));
    TEST_ASSERT_EQUAL_UINT32(50U, kode_look_percent(-10, 10, 0));
    TEST_ASSERT_EQUAL_UINT32(33U, kode_look_percent(0, 3, 1));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_look_percent(INT32_MIN, INT32_MAX, INT32_MIN));
    TEST_ASSERT_EQUAL_UINT32(100U, kode_look_percent(INT32_MIN, INT32_MAX, INT32_MAX));
    TEST_ASSERT_EQUAL_UINT32(49U, kode_look_percent(INT32_MIN, INT32_MAX, -1));
}

TEST_CASE("a list fills the body alone, shows three rows among few and is one stepping row among many", "[kode_look]")
{
    kode_look_list_t li;

    kode_look_list(KODE_LOOK_ONE, 382, &li);
    TEST_ASSERT_EQUAL_INT32(382, li.h);
    TEST_ASSERT_EQUAL_INT32(64, li.row_h);
    TEST_ASSERT_EQUAL_INT32(8, li.gap);
    TEST_ASSERT_EQUAL_INT32(8, li.inset_l);
    TEST_ASSERT_EQUAL_INT32(16, li.inset_r);
    TEST_ASSERT_EQUAL_INT32(40, li.fade);
    TEST_ASSERT_TRUE(li.big);
    TEST_ASSERT_FALSE(li.stepper);
    kode_look_list(KODE_LOOK_ONE, 422, &li);
    TEST_ASSERT_EQUAL_INT32(422, li.h);

    kode_look_list(KODE_LOOK_FEW, 382, &li);
    TEST_ASSERT_EQUAL_INT32(184, li.h);
    TEST_ASSERT_EQUAL_INT32(56, li.row_h);
    TEST_ASSERT_EQUAL_INT32(8, li.gap);
    TEST_ASSERT_FALSE(li.big);
    TEST_ASSERT_FALSE(li.stepper);

    kode_look_list(KODE_LOOK_MANY, 382, &li);
    TEST_ASSERT_EQUAL_INT32(56, li.h);
    TEST_ASSERT_EQUAL_INT32(56, li.row_h);
    TEST_ASSERT_EQUAL_INT32(30, li.chevron_at);
    TEST_ASSERT_TRUE(li.stepper);

    kode_look_list_t plain;

    kode_look_list(KODE_LOOK_PLAIN, 382, &plain);
    TEST_ASSERT_EQUAL_INT32(li.h, plain.h);
    TEST_ASSERT_TRUE(plain.stepper);
}

TEST_CASE("a list's chevrons step its chosen row and stop at either end", "[kode_look]")
{
    TEST_ASSERT_EQUAL_INT32(0, kode_look_list_step(-1, 4, 1));
    TEST_ASSERT_EQUAL_INT32(0, kode_look_list_step(-1, 4, -1));
    TEST_ASSERT_EQUAL_INT32(2, kode_look_list_step(1, 4, 1));
    TEST_ASSERT_EQUAL_INT32(0, kode_look_list_step(1, 4, -1));
    TEST_ASSERT_EQUAL_INT32(3, kode_look_list_step(3, 4, 1));
    TEST_ASSERT_EQUAL_INT32(0, kode_look_list_step(0, 4, -1));
    TEST_ASSERT_EQUAL_INT32(-1, kode_look_list_step(-1, 0, 1));
}

TEST_CASE("an icon's room is 96 alone, 72 among few and a slot of 56 among many, the glyph no bigger", "[kode_look]")
{
    kode_look_icon_t ic;

    kode_look_icon(KODE_LOOK_ONE, &ic);
    TEST_ASSERT_EQUAL_INT32(96, ic.at_most);
    TEST_ASSERT_EQUAL_INT32(96, ic.h);
    kode_look_icon(KODE_LOOK_FEW, &ic);
    TEST_ASSERT_EQUAL_INT32(72, ic.at_most);
    TEST_ASSERT_EQUAL_INT32(72, ic.h);
    kode_look_icon(KODE_LOOK_MANY, &ic);
    TEST_ASSERT_EQUAL_INT32(52, ic.at_most);
    TEST_ASSERT_EQUAL_INT32(56, ic.h);

    kode_look_icon_t plain;

    kode_look_icon(KODE_LOOK_PLAIN, &plain);
    TEST_ASSERT_EQUAL_INT32(ic.at_most, plain.at_most);
    TEST_ASSERT_EQUAL_INT32(ic.h, plain.h);
}

TEST_CASE("an icon is drawn at the largest size its glyph has up to the room's, else its smallest", "[kode_look]")
{
    static const uint16_t sizes[] = { 16U, 30U, 40U, 64U, 96U };
    const uint32_t        n       = (uint32_t)(sizeof(sizes) / sizeof(sizes[0]));

    /* Drawn at 30, 40 and 96. */
    TEST_ASSERT_EQUAL_INT32(4, kode_look_icon_pick(0x16U, sizes, n, 96));
    TEST_ASSERT_EQUAL_INT32(2, kode_look_icon_pick(0x16U, sizes, n, 72));
    TEST_ASSERT_EQUAL_INT32(2, kode_look_icon_pick(0x16U, sizes, n, 52));
    TEST_ASSERT_EQUAL_INT32(1, kode_look_icon_pick(0x16U, sizes, n, 39));
    /* Nothing small enough: its smallest. */
    TEST_ASSERT_EQUAL_INT32(1, kode_look_icon_pick(0x16U, sizes, n, 20));
    /* Drawn at no size. */
    TEST_ASSERT_EQUAL_INT32(-1, kode_look_icon_pick(0U, sizes, n, 96));
}

TEST_CASE("every glyph of the kit has a size that fits an icon's row", "[kode_look]")
{
    for ( uint32_t g = 0U; g < KUI_GLYPH_COUNT; g++ )
    {
        const int32_t at = kode_look_icon_pick(kui_glyph_names[g].drawn, kui_glyph_sizes, KUI_GLYPH_SIZE_COUNT,
                                               52);

        TEST_ASSERT_TRUE(0 <= at);
        TEST_ASSERT_TRUE(52U >= kui_glyph_sizes[at]);
    }
}

TEST_CASE("a stepping list shows its chosen row, its first one dimmed before any, and nothing with no rows", "[kode_look]")
{
    bool dim = false;

    TEST_ASSERT_EQUAL_INT32(2, kode_look_list_shown(2, 4, &dim));
    TEST_ASSERT_FALSE(dim);
    TEST_ASSERT_EQUAL_INT32(0, kode_look_list_shown(-1, 4, &dim));
    TEST_ASSERT_TRUE(dim);
    TEST_ASSERT_EQUAL_INT32(0, kode_look_list_shown(0, 4, &dim));
    TEST_ASSERT_FALSE(dim);
    TEST_ASSERT_EQUAL_INT32(-1, kode_look_list_shown(-1, 0, &dim));
    TEST_ASSERT_FALSE(dim);
    /* A chosen row past the last, as a row removed would leave it, shows the first dimmed. */
    TEST_ASSERT_EQUAL_INT32(0, kode_look_list_shown(7, 4, &dim));
    TEST_ASSERT_TRUE(dim);
}

/** @brief The column cases' widget heights, px: a value, a button and a text. */
#define COL_VALUE_H  48
#define COL_BUTTON_H 76
#define COL_TEXT_H   34

/** @brief The tall column case: rows of a list, each this tall, and how many. */
#define COL_ROW_H  64
#define COL_ROWS   8U

/** @brief The body under a title: its top and height. */
#define COL_TOP    ((int32_t)KODE_LOOK_BODY_Y)
#define COL_BODY_H ((int32_t)KODE_LOOK_BODY_H)

/** @brief The body of a screen with no title: its top and height. */
#define COL_BARE_TOP ((int32_t)KUI_SCREEN_TOP)
#define COL_BARE_H   ((int32_t)KODE_CANVAS_BODY_H_BARE)

TEST_CASE("three widgets that fit are centred in the body with the FEW gap", "[kode_look]")
{
    const int32_t      h[3]  = { COL_VALUE_H, COL_BUTTON_H, COL_TEXT_H };
    const int32_t      gap   = (int32_t)KODE_SCREEN_GAP_H;
    const int32_t      tall  = COL_VALUE_H + COL_BUTTON_H + COL_TEXT_H + (2 * gap);
    const int32_t      top   = (int32_t)KODE_LOOK_BODY_Y + (((int32_t)KODE_LOOK_BODY_H - tall) / 2);
    kode_look_column_t col;

    kode_look_column(KODE_LOOK_FEW, COL_TOP, COL_BODY_H, h, 3U, &col);
    TEST_ASSERT_EQUAL_INT32(tall, col.content_h);
    TEST_ASSERT_FALSE(col.overflows);
    TEST_ASSERT_EQUAL_INT32(top, col.y[0]);
    TEST_ASSERT_EQUAL_INT32(top + COL_VALUE_H + gap, col.y[1]);
    TEST_ASSERT_EQUAL_INT32(top + COL_VALUE_H + COL_BUTTON_H + (2 * gap), col.y[2]);
    /* 382 less 182 is 200: 100 above. */
    TEST_ASSERT_EQUAL_INT32(180, col.y[0]);

    /* An odd pixel left over goes under. */
    const int32_t odd[1] = { (int32_t)KODE_LOOK_BODY_H - 1 };

    kode_look_column(KODE_LOOK_ONE, COL_TOP, COL_BODY_H, odd, 1U, &col);
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_LOOK_BODY_Y, col.y[0]);
    TEST_ASSERT_FALSE(col.overflows);

    /* Nothing in it: nothing tall, nothing over. */
    kode_look_column(KODE_LOOK_FEW, COL_TOP, COL_BODY_H, NULL, 0U, &col);
    TEST_ASSERT_EQUAL_INT32(0, col.content_h);
    TEST_ASSERT_FALSE(col.overflows);
}

TEST_CASE("a column taller than the body starts at the body's top and overflows by the difference", "[kode_look]")
{
    int32_t            h[COL_ROWS];
    const int32_t      gap  = (int32_t)KODE_LOOK_ROW_GAP;
    const int32_t      tall = ((int32_t)COL_ROWS * COL_ROW_H) + (((int32_t)COL_ROWS - 1) * gap);
    kode_look_column_t col;

    for ( uint32_t n = 0U; n < COL_ROWS; n++ )
    {
        h[n] = COL_ROW_H;
    }
    kode_look_column(KODE_LOOK_MANY, COL_TOP, COL_BODY_H, h, COL_ROWS, &col);
    TEST_ASSERT_TRUE(col.overflows);
    TEST_ASSERT_EQUAL_INT32(tall, col.content_h);
    TEST_ASSERT_EQUAL_INT32(186, col.content_h - (int32_t)KODE_LOOK_BODY_H);
    for ( uint32_t n = 0U; n < COL_ROWS; n++ )
    {
        TEST_ASSERT_EQUAL_INT32((int32_t)KODE_LOOK_BODY_Y + ((int32_t)n * (COL_ROW_H + gap)), col.y[n]);
    }

    /* Exactly the body: it fits, at the top. */
    const int32_t whole[1] = { (int32_t)KODE_LOOK_BODY_H };

    kode_look_column(KODE_LOOK_ONE, COL_TOP, COL_BODY_H, whole, 1U, &col);
    TEST_ASSERT_FALSE(col.overflows);
    TEST_ASSERT_EQUAL_INT32((int32_t)KODE_LOOK_BODY_Y, col.y[0]);
}

TEST_CASE("a screen with no title stacks its column in the bare body", "[kode_look]")
{
    const int32_t      h[3] = { COL_VALUE_H, COL_BUTTON_H, COL_TEXT_H };
    const int32_t      gap  = (int32_t)KODE_SCREEN_GAP_H;
    const int32_t      tall = COL_VALUE_H + COL_BUTTON_H + COL_TEXT_H + (2 * gap);
    kode_look_column_t col;

    kode_look_column(KODE_LOOK_FEW, COL_BARE_TOP, COL_BARE_H, h, 3U, &col);
    TEST_ASSERT_FALSE(col.overflows);
    /* 422 less 182 is 240: 120 above, from 40. */
    TEST_ASSERT_EQUAL_INT32(160, col.y[0]);
    TEST_ASSERT_EQUAL_INT32(COL_BARE_TOP + ((COL_BARE_H - tall) / 2), col.y[0]);

    /* Taller than the bare body: from its top, over by the difference. */
    int32_t rows[COL_ROWS];

    for ( uint32_t n = 0U; n < COL_ROWS; n++ )
    {
        rows[n] = COL_ROW_H;
    }
    kode_look_column(KODE_LOOK_MANY, COL_BARE_TOP, COL_BARE_H, rows, COL_ROWS, &col);
    TEST_ASSERT_TRUE(col.overflows);
    TEST_ASSERT_EQUAL_INT32(COL_BARE_TOP, col.y[0]);
    TEST_ASSERT_EQUAL_INT32(146, col.content_h - COL_BARE_H);
}

/** @brief The value cases' box: the body's width, px. */
#define VAL_BOX_W 346

/** @brief The beside case: the number in the 160 px face and a unit in a smaller one, px. */
#define VAL_NUM_W     200
#define VAL_NUM_H     117
#define VAL_NUM_BASE  100
#define VAL_UNIT_W    40
#define VAL_UNIT_BASE 26

/** @brief The under case: the number in the 64 px face and the unit under it, px. */
#define VAL64_NUM_W    150
#define VAL64_NUM_H    49
#define VAL64_NUM_BASE 40
#define VAL64_UNIT_W   61
#define VAL64_UNIT_BASE 26

TEST_CASE("the unit beside the number sits on its baseline", "[kode_look]")
{
    const kode_look_fit_t fit   = { KODE_LOOK_FACE_160, true };
    const int32_t         gap   = (int32_t)KODE_LOOK_UNIT_GAP;
    const int32_t         left  = (VAL_BOX_W - (VAL_NUM_W + gap + VAL_UNIT_W)) / 2;
    kode_look_value_at_t  at;

    kode_look_value_place(fit, VAL_BOX_W, VAL_NUM_W, VAL_NUM_H, VAL_NUM_BASE, VAL_UNIT_W, VAL_UNIT_BASE, &at);
    TEST_ASSERT_EQUAL_INT32(left, at.num_x);
    TEST_ASSERT_EQUAL_INT32(0, at.num_y);
    TEST_ASSERT_EQUAL_INT32(left + VAL_NUM_W + gap, at.unit_x);
    TEST_ASSERT_EQUAL_INT32(at.num_y + VAL_NUM_BASE, at.unit_y + VAL_UNIT_BASE);

    /* No unit: the number is centred alone. */
    kode_look_value_place(fit, VAL_BOX_W, VAL_NUM_W, VAL_NUM_H, VAL_NUM_BASE, 0, VAL_UNIT_BASE, &at);
    TEST_ASSERT_EQUAL_INT32((VAL_BOX_W - VAL_NUM_W) / 2, at.num_x);
    TEST_ASSERT_EQUAL_INT32(0, at.num_y);

    /* A unit whose baseline is lower than the number's stands at the top, the number under it. */
    kode_look_value_place(fit, VAL_BOX_W, VAL_NUM_W, VAL_NUM_H, VAL_UNIT_BASE, VAL_UNIT_W, VAL_NUM_BASE, &at);
    TEST_ASSERT_EQUAL_INT32(0, at.unit_y);
    TEST_ASSERT_EQUAL_INT32(VAL_NUM_BASE - VAL_UNIT_BASE, at.num_y);
}

TEST_CASE("the unit under, in the 64 px face, is centred under the number", "[kode_look]")
{
    const kode_look_fit_t fit = { KODE_LOOK_FACE_64, false };
    kode_look_value_at_t  at;

    kode_look_value_place(fit, VAL_BOX_W, VAL64_NUM_W, VAL64_NUM_H, VAL64_NUM_BASE, VAL64_UNIT_W, VAL64_UNIT_BASE,
                          &at);
    TEST_ASSERT_EQUAL_INT32((VAL_BOX_W - VAL64_NUM_W) / 2, at.num_x);
    TEST_ASSERT_EQUAL_INT32(0, at.num_y);
    TEST_ASSERT_EQUAL_INT32((VAL_BOX_W - VAL64_UNIT_W) / 2, at.unit_x);
    TEST_ASSERT_EQUAL_INT32(VAL64_NUM_H, at.unit_y);
    /* 346 less 61 is 285: the odd pixel goes right. */
    TEST_ASSERT_EQUAL_INT32(142, at.unit_x);
}

/** @brief The stepper cases' row: the body's left edge and width, px. */
#define STEP_ROW_X 32
#define STEP_ROW_W 346

TEST_CASE("a tap on the left half of a stepper steps back, on the right steps on, on the middle pixel steps on", "[kode_look]")
{
    const int32_t mid = STEP_ROW_X + (STEP_ROW_W / 2);

    TEST_ASSERT_EQUAL_INT32(KODE_LOOK_LIST_STEP_BACK, kode_look_list_half(STEP_ROW_X, STEP_ROW_W, STEP_ROW_X));
    TEST_ASSERT_EQUAL_INT32(KODE_LOOK_LIST_STEP_BACK, kode_look_list_half(STEP_ROW_X, STEP_ROW_W, mid - 1));
    TEST_ASSERT_EQUAL_INT32(KODE_LOOK_LIST_STEP_ON, kode_look_list_half(STEP_ROW_X, STEP_ROW_W, mid));
    TEST_ASSERT_EQUAL_INT32(KODE_LOOK_LIST_STEP_ON,
                            kode_look_list_half(STEP_ROW_X, STEP_ROW_W, (STEP_ROW_X + STEP_ROW_W) - 1));
    /* An odd width: the middle pixel is half of it rounded down. */
    TEST_ASSERT_EQUAL_INT32(KODE_LOOK_LIST_STEP_ON,
                            kode_look_list_half(STEP_ROW_X, STEP_ROW_W - 1, STEP_ROW_X + ((STEP_ROW_W - 1) / 2)));
    TEST_ASSERT_EQUAL_INT32(KODE_LOOK_LIST_STEP_BACK,
                            kode_look_list_half(STEP_ROW_X, STEP_ROW_W - 1, (STEP_ROW_X + ((STEP_ROW_W - 1) / 2)) - 1));
}

/** @brief Colours the luminance cases read: black, white, the kit's Bold Yellow and a dark blue. */
#define LUM_BLACK     0x000000U
#define LUM_WHITE     0xFFFFFFU
#define LUM_YELLOW    0xFFAC00U
#define LUM_DARK_BLUE 0x000080U

/** @brief lv_color_luminance() of those, LVGL 9.6: (77 r + 151 g + 28 b) >> 8. */
#define LUM_OF_BLACK  0U
#define LUM_OF_WHITE  255U
#define LUM_OF_YELLOW 178U

TEST_CASE("luminance of black, white and the kit's yellow matches LVGL's", "[kode_look]")
{
    TEST_ASSERT_EQUAL_UINT8(LUM_OF_BLACK, kode_look_luminance(LUM_BLACK));
    TEST_ASSERT_EQUAL_UINT8(LUM_OF_WHITE, kode_look_luminance(LUM_WHITE));
    TEST_ASSERT_EQUAL_UINT8(LUM_OF_YELLOW, kode_look_luminance(LUM_YELLOW));
    /* The top byte is not read. */
    TEST_ASSERT_EQUAL_UINT8(LUM_OF_YELLOW, kode_look_luminance(0xFF000000U | LUM_YELLOW));
}

TEST_CASE("a yellow fill takes dark ink, a dark blue light ink", "[kode_look]")
{
    TEST_ASSERT_TRUE(kode_look_ink_dark(LUM_YELLOW));
    TEST_ASSERT_TRUE(kode_look_ink_dark(LUM_WHITE));
    TEST_ASSERT_FALSE(kode_look_ink_dark(LUM_DARK_BLUE));
    TEST_ASSERT_FALSE(kode_look_ink_dark(LUM_BLACK));
}

#define BTN_W     90   /**< The button the glass showed "..." on: its width. */
#define BTN_H     44   /**< Its height. */
#define BTN_WIDE  300  /**< A button wide enough for any short name. */
#define BTN_SLIM  10   /**< A button narrower than its own height. */
#define BTN_SIDES 2    /**< A button's sides, each padded. */

/* The name face's widths, px: Outfit Bold at 28 px, each glyph's advance and
 * kerning rounded as LVGL 9.6 rounds them (kui_font_name.c). The host's text
 * is a fake of 10 px a character, so the cases take the face's own numbers. */
#define NAME_W_OK   43   /**< "OK": O 23, K 20. */
#define NAME_W_UP   37   /**< "Up": U 20, p 17. */
#define NAME_W_OFF  46   /**< "Off": O 23, f 11 kerned, f 12. */
#define NAME_W_LONG 262  /**< "Start the countdown". */

TEST_CASE("a short name too wide for a button's padding takes the run between its round ends", "[kode_look]")
{
    int32_t const padded = BTN_W - (BTN_SIDES * (int32_t)KODE_LOOK_BUTTON_PAD_H);

    /* "OK" and "Off" are past the padding's 42 px, which cut them on the glass:
     * between the ends they have 46 px, and are whole. */
    TEST_ASSERT_TRUE(NAME_W_OK > padded);
    TEST_ASSERT_TRUE(NAME_W_OFF > padded);
    TEST_ASSERT_EQUAL_INT32(BTN_W - BTN_H, kode_look_button_room(BTN_W, BTN_H, NAME_W_OK));
    TEST_ASSERT_EQUAL_INT32(BTN_W - BTN_H, kode_look_button_room(BTN_W, BTN_H, NAME_W_OFF));
    TEST_ASSERT_TRUE(NAME_W_OK <= kode_look_button_room(BTN_W, BTN_H, NAME_W_OK));
    TEST_ASSERT_TRUE(NAME_W_OFF <= kode_look_button_room(BTN_W, BTN_H, NAME_W_OFF));
    /* "Up" fits its padding, which stays. */
    TEST_ASSERT_EQUAL_INT32(padded, kode_look_button_room(BTN_W, BTN_H, NAME_W_UP));
}

TEST_CASE("a long name is still cut, and a wide or tall button keeps its padding", "[kode_look]")
{
    int32_t const padded = BTN_W - (BTN_SIDES * (int32_t)KODE_LOOK_BUTTON_PAD_H);

    /* Too wide for both rooms: the wider of them, where it is cut with dots. */
    TEST_ASSERT_EQUAL_INT32(BTN_W - BTN_H, kode_look_button_room(BTN_W, BTN_H, NAME_W_LONG));
    TEST_ASSERT_TRUE(NAME_W_LONG > (BTN_W - BTN_H));
    /* A wide button: the name fits its padding's room, which stays. */
    TEST_ASSERT_EQUAL_INT32(BTN_WIDE - (BTN_SIDES * (int32_t)KODE_LOOK_BUTTON_PAD_H),
                            kode_look_button_room(BTN_WIDE, BTN_H, NAME_W_OK));
    /* A button taller than its two paddings: its ends leave less, the padding stays. */
    TEST_ASSERT_EQUAL_INT32(padded, kode_look_button_room(BTN_W, (int32_t)KODE_LOOK_BUTTON_H, NAME_W_LONG));
    /* Narrower than its height: the wider room, below 0 as it is; the
     * width a text wraps to is held to 1 where it is laid. */
    TEST_ASSERT_EQUAL_INT32(BTN_SLIM - BTN_H, kode_look_button_room(BTN_SLIM, BTN_H, NAME_W_LONG));
}

/* The faces' line heights and baselines from their tops, px (kui_font_*.c:
 * line_height, and line_height less base_line). */
#define FACE_64_H     48   /**< The 64 px number face, DM Sans Bold 64. */
#define FACE_64_BASE  46   /**< Its baseline. */
#define FACE_160_H    117  /**< The 160 px number face. */
#define FACE_160_BASE 115  /**< Its baseline. */
#define NAME_H        34   /**< The name face: the unit by a 64 px number. */
#define NAME_BASE     28   /**< Its baseline. */
#define D40_H         49   /**< The 40 px display face: the unit by a 160 px number. */
#define D40_BASE      40   /**< Its baseline. */
#define UNIT_W        50   /**< A unit's width; any above 0. */
#define NUM_W         80   /**< A number's width. */
#define ROW_BOX_W     358  /**< A row's box. */
#define GLASS_TALL    502  /**< The glass's height: screen 5 is centred down it. */
#define ROW_PADS      ((int32_t)(2U * KODE_LOOK_VALUE_PAD_V)) /**< A row's padding over and under its value. */
#define D40_MOVE      7    /**< A 40 px unit's move onto a 160 px number's baseline: their base_lines 9 and 2. */
#define CENTRED       2    /**< A height centred down the glass halves what is left. */

/** @brief A value's height through kode_look_value_place() and kode_look_value_h(). */
static int32_t value_h(kode_look_mode_t mode, bool row, kode_look_fit_t fit, int32_t nh, int32_t nbase, int32_t uw,
                       int32_t uh, int32_t ubase)
{
    kode_look_value_at_t at;

    kode_look_value_place(fit, ROW_BOX_W, NUM_W, nh, nbase, uw, ubase, &at);
    return kode_look_value_h(mode, row, fit, nh, uw, uh, &at);
}

TEST_CASE("a row holding a value with a unit beside is 76 px: the unit's move counts, as LVGL counts it",
          "[kode_look]")
{
    const kode_look_fit_t beside = { KODE_LOOK_FACE_64, true };
    const kode_look_fit_t under  = { KODE_LOOK_FACE_64, false };

    /* "42 rpm" (screens 9 and 15): the unit moves 4 px down onto the number's
     * baseline, and the row is 48 + 4 + 12 + 12. */
    TEST_ASSERT_EQUAL_INT32(76, value_h(KODE_LOOK_MANY, true, beside, FACE_64_H, FACE_64_BASE, UNIT_W, NAME_H,
                                        NAME_BASE));
    /* A value alone in its row (screen 2): 48 + 12 + 12. */
    TEST_ASSERT_EQUAL_INT32(72, value_h(KODE_LOOK_MANY, true, beside, FACE_64_H, FACE_64_BASE, 0, NAME_H,
                                        NAME_BASE));
    /* The unit under the number (screen 10): both lines and the padding. */
    TEST_ASSERT_EQUAL_INT32(FACE_64_H + NAME_H + ROW_PADS, value_h(KODE_LOOK_MANY, true, under, FACE_64_H,
                                                             FACE_64_BASE, UNIT_W, NAME_H, NAME_BASE));
    /* In the rows' mode, off a row: no padding, the move alone. */
    TEST_ASSERT_EQUAL_INT32(52, value_h(KODE_LOOK_MANY, false, beside, FACE_64_H, FACE_64_BASE, UNIT_W, NAME_H,
                                        NAME_BASE));
}

TEST_CASE("a progress bar alone stacks as LVGL stacked it: screen 5's edges", "[kode_look]")
{
    const kode_look_fit_t fit = { KODE_LOOK_FACE_160, true };
    kode_look_progress_t  pr;

    kode_look_progress(KODE_LOOK_ONE, &pr);

    /* "65 %": the unit moves 7 px down, and the box is padded 7 px under it. */
    const int32_t value = value_h(KODE_LOOK_ONE, false, fit, FACE_160_H, FACE_160_BASE, UNIT_W, D40_H, D40_BASE);
    const int32_t stack = pr.name_h + pr.name_gap + value + pr.gap + pr.bar;
    const int32_t top   = (GLASS_TALL - stack) / CENTRED;

    TEST_ASSERT_EQUAL_INT32(FACE_160_H + D40_MOVE + D40_MOVE, value);
    TEST_ASSERT_EQUAL_INT32(221, stack);
    /* The name's line at 140 (its ink at 154), the number's at 178 (its ink
     * at 189), the bar from 345 to 361: the old engine's edges. */
    TEST_ASSERT_EQUAL_INT32(140, top);
    TEST_ASSERT_EQUAL_INT32(178, top + pr.name_h + pr.name_gap);
    TEST_ASSERT_EQUAL_INT32(345, top + stack - pr.bar);
    TEST_ASSERT_EQUAL_INT32(361, top + stack);
}

#define PLACED_W 150 /**< A value placed with a size: its box's width. */
#define PLACED_H 50  /**< Its box's height, under the value's own. */

/** @brief Where a value placed in a box PLACED_H tall puts its labels' top. */
static int32_t placed_top(kode_look_fit_t fit, int32_t nh, int32_t nbase, int32_t uh, int32_t ubase)
{
    kode_look_value_at_t at;

    kode_look_value_place(fit, PLACED_W, NUM_W, nh, nbase, UNIT_W, ubase, &at);
    return (PLACED_H - kode_look_value_centre_h(false, nh, UNIT_W, uh, &at)) / CENTRED;
}

TEST_CASE("a value in a box of the app's height centres its labels, the padding under them left out",
          "[kode_look]")
{
    const kode_look_fit_t f64  = { KODE_LOOK_FACE_64, true };
    const kode_look_fit_t f160 = { KODE_LOOK_FACE_160, true };
    kode_look_value_at_t  at;

    /* "12" "V" at 150x50, plain: the number's line and the unit's 4 px move
     * are 52 px, centred in 50; the 4 px of padding under them is not. */
    TEST_ASSERT_EQUAL_INT32(-1, placed_top(f64, FACE_64_H, FACE_64_BASE, NAME_H, NAME_BASE));
    /* With the 160 px face: 117 and the 7 px move, centred in 50. */
    TEST_ASSERT_EQUAL_INT32(-37, placed_top(f160, FACE_160_H, FACE_160_BASE, D40_H, D40_BASE));
    /* In a row the row's padding stands over and under, centred with them. */
    kode_look_value_place(f64, ROW_BOX_W, NUM_W, FACE_64_H, FACE_64_BASE, UNIT_W, NAME_BASE, &at);
    TEST_ASSERT_EQUAL_INT32(76, kode_look_value_centre_h(true, FACE_64_H, UNIT_W, NAME_H, &at));
    /* No unit: the number's line alone. */
    TEST_ASSERT_EQUAL_INT32(FACE_64_H, kode_look_value_centre_h(false, FACE_64_H, 0, NAME_H, &at));
}

/** @brief How early a one-shot that rounds down answers a frame with nothing drawn, us: most of a tick. */
#define EARLY_US 900U

/** @brief The app's step between an answer and its next wait, us. */
#define IDLE_STEP_US 50U

TEST_CASE("frames answered 900 us early with nothing drawn fall one a refresh for an hour", "[kode_look]")
{
    uint32_t last_due = 0U;
    bool     known    = false;
    uint32_t now      = START_US;
    uint32_t seed     = START_US;
    uint32_t last_k   = 0U;

    for ( uint32_t n = 0U; FRAMES_HOUR > n; n++ )
    {
        /* The last refresh the panel ended by now, its stamp up to JITTER_US off. */
        const uint32_t k_now = (now - START_US) / PERIOD_US;
        seed                 = (seed * LCG_MUL) + LCG_ADD;
        const uint32_t jitter = (seed >> 16U) % ((2U * JITTER_US) + 1U);
        const kode_look_refresh_t r = refresh_at(((START_US + (k_now * PERIOD_US)) + jitter) - JITTER_US);
        const uint32_t due = kode_look_frame_due(last_due, now, known, &r, 1U);
        /* The refresh the frame falls on, read from its due time to the nearest. */
        const uint32_t k = ((due - START_US) + (PERIOD_US / 2U)) / PERIOD_US;

        if ( 0U != n )
        {
            TEST_ASSERT_EQUAL_UINT32(last_k + 1U, k);
        }
        last_k   = k;
        last_due = due;
        known    = true;
        /* Fired a moment early, answered, and the app waits again. */
        now = (due - EARLY_US) + IDLE_STEP_US;
    }
}

TEST_CASE("only a due time less than a refresh before the last reads as no gap", "[kode_look]")
{
    const kode_look_refresh_t r    = refresh_at(START_US);
    const uint32_t            last = START_US + (10U * PERIOD_US);

    /* A moment before the last: the next frame a refresh after it. */
    TEST_ASSERT_EQUAL_UINT32(last + PERIOD_US, kode_look_frame_due(last, last - EARLY_US, true, &r, 1U));
    /* Three refreshes before it is the clock come round a pause: the refresh after now. */
    TEST_ASSERT_EQUAL_UINT32(START_US + (8U * PERIOD_US),
                             kode_look_frame_due(last, START_US + (7U * PERIOD_US) + WORK_US, true, &r, 1U));
}
