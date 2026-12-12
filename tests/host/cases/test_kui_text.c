/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kui_text.c
 * @brief kui_text_lay: where a text breaks, is cut with dots and sits, with no font.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kode_defs.h"
#include "kui_text_lay.h"

/** The advance of every character but the space, px. */
#define CHAR_PX 10
/** The advance of a space, px. */
#define SPACE_PX 4
/** The space's code point. */
#define CP_SPACE 0x20U
/** A box 100 px wide. */
#define BOX_100 100
/** A line 40 px wide. */
#define LINE_40 40
/** Where a 40 px line sits in a 100 px box, centred. */
#define CENTRE_AT 30
/** Where a 40 px line sits in a 100 px box, against the right. */
#define RIGHT_AT 60
/** Lines more than a text may be laid in. */
#define LINES_OVER (KUI_TEXT_LINES_MAX + 1U)
/** The dots' width with this advance. */
#define DOTS_PX (3 * CHAR_PX)

/**
 * @brief The test's advance: 10 px a character, 4 px a space, no kerning.
 *
 * @param ctx     Counts the calls when it is not NULL.
 * @param cp      The character.
 * @param next_cp The one after it, unused.
 * @return Its advance in px.
 */
static int32_t adv(void *ctx, uint32_t cp, uint32_t next_cp)
{
    int32_t a = CHAR_PX;

    (void)next_cp;
    if ( NULL != ctx )
    {
        uint32_t *calls = (uint32_t *)ctx;
        *calls += 1U;
    }
    if ( CP_SPACE == cp )
    {
        a = SPACE_PX;
    }
    return a;
}

/**
 * @brief Lays a NUL-ended text.
 *
 * @param t     The text.
 * @param width The width, px.
 * @param lines The lines asked for.
 * @param out   The lay.
 * @return What kui_text_lay() answered.
 */
static kode_status_t lay(const char *t, int32_t width, uint32_t lines, kui_text_lay_t *out)
{
    return kui_text_lay(t, strlen(t), width, lines, adv, NULL, out);
}

/**
 * @brief Checks one line against its expected text.
 *
 * @param t    The whole text.
 * @param l    The line.
 * @param want The bytes it should hold.
 */
static void line_is(const char *t, const kui_text_line_t *l, const char *want)
{
    TEST_ASSERT_EQUAL_size_t(strlen(want), l->len);
    TEST_ASSERT_EQUAL_MEMORY(want, &t[l->at], strlen(want));
}

TEST_CASE("an empty text is no line and no width", "[kui_text]")
{
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay("", BOX_100, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(0U, out.count);
    TEST_ASSERT_EQUAL_INT32(0, out.w);
}

TEST_CASE("a lay with no callback, no output or a negative width is refused", "[kui_text]")
{
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_DENIED, kui_text_lay("a", 1U, BOX_100, 0U, NULL, NULL, &out));
    TEST_ASSERT_EQUAL(KODE_DENIED, kui_text_lay("a", 1U, BOX_100, 0U, adv, NULL, NULL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kui_text_lay(NULL, 1U, BOX_100, 0U, adv, NULL, &out));
    TEST_ASSERT_EQUAL(KODE_DENIED, kui_text_lay("a", 1U, -1, 0U, adv, NULL, &out));
}

TEST_CASE("words wrap at the last space that fits", "[kui_text]")
{
    /* "aaa bbb" is 64 px; "aaa bbb cccc" is 108 px: the third word goes down. */
    const char *t = "aaa bbb cccc";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    line_is(t, &out.line[0], "aaa bbb");
    line_is(t, &out.line[1], "cccc");
    TEST_ASSERT_EQUAL_INT32(64, out.line[0].w);
    TEST_ASSERT_EQUAL_INT32(LINE_40, out.line[1].w);
    TEST_ASSERT_EQUAL_INT32(64, out.w);
    TEST_ASSERT_FALSE(out.line[0].dots);
    TEST_ASSERT_FALSE(out.line[1].dots);
}

TEST_CASE("a word wider than the width breaks between characters", "[kui_text]")
{
    const char *t = "abcdefghijklmnopqrstuvwxy";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(3U, out.count);
    line_is(t, &out.line[0], "abcdefghij");
    line_is(t, &out.line[1], "klmnopqrst");
    line_is(t, &out.line[2], "uvwxy");
    TEST_ASSERT_EQUAL_INT32(BOX_100, out.w);
}

TEST_CASE("a character wider than the width still takes a line of its own", "[kui_text]")
{
    const char *t = "ab";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, 5, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    line_is(t, &out.line[0], "a");
    line_is(t, &out.line[1], "b");
}

TEST_CASE("a new-line always breaks, at width 0 too", "[kui_text]")
{
    const char *t = "aaa bbb ccc ddd\nee";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, 0, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    line_is(t, &out.line[0], "aaa bbb ccc ddd");
    line_is(t, &out.line[1], "ee");
    TEST_ASSERT_EQUAL_INT32(132, out.w);

    TEST_ASSERT_EQUAL(KODE_OK, lay("a\nb", BOX_100, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);

    /* A text that ends in a new-line ends in an empty line. */
    TEST_ASSERT_EQUAL(KODE_OK, lay("a\n", 0, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    TEST_ASSERT_EQUAL_size_t(0U, out.line[1].len);
    TEST_ASSERT_EQUAL_INT32(0, out.line[1].w);
}

TEST_CASE("two lines asked of five: the second ends in dots and fits", "[kui_text]")
{
    const char *t = "aaaaaaaaaa\nbbbbbbbbbb\ncc\ndd\nee";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, 2U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    line_is(t, &out.line[0], "aaaaaaaaaa");
    TEST_ASSERT_FALSE(out.line[0].dots);
    /* Seven b's and the dots make 100 px. */
    line_is(t, &out.line[1], "bbbbbbb");
    TEST_ASSERT_TRUE(out.line[1].dots);
    TEST_ASSERT_EQUAL_INT32((7 * CHAR_PX) + DOTS_PX, out.line[1].w);
    TEST_ASSERT_TRUE(out.line[1].w <= BOX_100);
    TEST_ASSERT_EQUAL_STRING("...", KUI_TEXT_DOTS);
}

TEST_CASE("a text that fits its lines has no dots", "[kui_text]")
{
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay("aa\nbb", BOX_100, 2U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    TEST_ASSERT_FALSE(out.line[1].dots);
}

TEST_CASE("at width 0 a cut line keeps its characters and ends in dots", "[kui_text]")
{
    const char *t = "aa\nbb\ncc";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, 0, 1U, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    line_is(t, &out.line[0], "aa");
    TEST_ASSERT_TRUE(out.line[0].dots);
    TEST_ASSERT_EQUAL_INT32((2 * CHAR_PX) + DOTS_PX, out.line[0].w);
}

TEST_CASE("33 lines are cut at 32 with dots", "[kui_text]")
{
    char t[(2U * LINES_OVER) + 1U];
    kui_text_lay_t out;

    for ( uint32_t n = 0U; n < LINES_OVER; n++ )
    {
        t[2U * n]        = 'a';
        t[(2U * n) + 1U] = '\n';
    }
    t[(2U * LINES_OVER) - 1U] = '\0';

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(KUI_TEXT_LINES_MAX, out.count);
    TEST_ASSERT_TRUE(out.line[KUI_TEXT_LINES_MAX - 1U].dots);
    TEST_ASSERT_FALSE(out.line[KUI_TEXT_LINES_MAX - 2U].dots);

    /* Asking for more than the most is the most. */
    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, LINES_OVER + 1U, &out));
    TEST_ASSERT_EQUAL_UINT32(KUI_TEXT_LINES_MAX, out.count);
    TEST_ASSERT_TRUE(out.line[KUI_TEXT_LINES_MAX - 1U].dots);
}

TEST_CASE("a malformed byte reads as U+FFFD and moves on one byte", "[kui_text]")
{
    /* A lone continuation byte, a lead with no continuation, then 'a'. */
    const char t[] = { (char)0x80, (char)0xE2, (char)0x82, 'a' };
    /* A two-byte, a three-byte and a four-byte character. */
    const char good[] = { (char)0xC3, (char)0xA9, (char)0xE2, (char)0x82, (char)0xAC,
                          (char)0xF0, (char)0x9F, (char)0x98, (char)0x80 };
    size_t i = 0U;

    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(t, sizeof t, &i));
    TEST_ASSERT_EQUAL_size_t(1U, i);
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(t, sizeof t, &i));
    TEST_ASSERT_EQUAL_size_t(2U, i);
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(t, sizeof t, &i));
    TEST_ASSERT_EQUAL_size_t(3U, i);
    TEST_ASSERT_EQUAL_HEX32('a', kui_text_utf8_next(t, sizeof t, &i));
    TEST_ASSERT_EQUAL_size_t(4U, i);

    i = 0U;
    TEST_ASSERT_EQUAL_HEX32(0xE9U, kui_text_utf8_next(good, sizeof good, &i));
    TEST_ASSERT_EQUAL_size_t(2U, i);
    TEST_ASSERT_EQUAL_HEX32(0x20ACU, kui_text_utf8_next(good, sizeof good, &i));
    TEST_ASSERT_EQUAL_size_t(5U, i);
    TEST_ASSERT_EQUAL_HEX32(0x1F600U, kui_text_utf8_next(good, sizeof good, &i));
    TEST_ASSERT_EQUAL_size_t(9U, i);

    /* A character cut by the end is one bad byte. */
    i = 0U;
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(good, 1U, &i));
    TEST_ASSERT_EQUAL_size_t(1U, i);
}

TEST_CASE("a malformed byte is laid as one character", "[kui_text]")
{
    const char t[] = { 'a', (char)0x80, 'b' };
    kui_text_lay_t out;
    uint32_t calls = 0U;

    TEST_ASSERT_EQUAL(KODE_OK, kui_text_lay(t, sizeof t, 0, 0U, adv, &calls, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    TEST_ASSERT_EQUAL_size_t(3U, out.line[0].len);
    TEST_ASSERT_EQUAL_INT32(3 * CHAR_PX, out.line[0].w);
    TEST_ASSERT_TRUE(calls > 0U);
}

TEST_CASE("a mark that crosses a break gives one span on each line", "[kui_text]")
{
    const char *t = "aaa bbb cccc";
    kui_text_lay_t out;
    size_t at  = 0U;
    size_t len = 0U;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    /* "bb cccc": bytes 5 to 11. */
    TEST_ASSERT_TRUE(kui_text_mark_span(&out.line[0], 5U, 7U, &at, &len));
    TEST_ASSERT_EQUAL_size_t(5U, at);
    TEST_ASSERT_EQUAL_size_t(2U, len);
    TEST_ASSERT_TRUE(kui_text_mark_span(&out.line[1], 5U, 7U, &at, &len));
    TEST_ASSERT_EQUAL_size_t(8U, at);
    TEST_ASSERT_EQUAL_size_t(4U, len);
}

TEST_CASE("a mark outside a line gives none", "[kui_text]")
{
    const char *t = "aaa bbb cccc";
    kui_text_lay_t out;
    size_t at  = 0U;
    size_t len = 0U;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, 0U, &out));
    TEST_ASSERT_FALSE(kui_text_mark_span(&out.line[1], 0U, 3U, &at, &len));
    TEST_ASSERT_FALSE(kui_text_mark_span(&out.line[0], 8U, 3U, &at, &len));
    /* The space the break dropped belongs to no line. */
    TEST_ASSERT_FALSE(kui_text_mark_span(&out.line[0], 7U, 1U, &at, &len));
    TEST_ASSERT_FALSE(kui_text_mark_span(&out.line[1], 7U, 1U, &at, &len));
    TEST_ASSERT_FALSE(kui_text_mark_span(&out.line[0], 0U, 0U, &at, &len));
    TEST_ASSERT_FALSE(kui_text_mark_span(&out.line[0], SIZE_MAX, SIZE_MAX, &at, &len));
    TEST_ASSERT_FALSE(kui_text_mark_span(NULL, 0U, 3U, &at, &len));
}

TEST_CASE("left, centre and right place a 40 px line in a 100 px box at 0, 30 and 60", "[kui_text]")
{
    kui_text_line_t l = { 0U, 4U, LINE_40, false };

    TEST_ASSERT_EQUAL_INT32(0, kui_text_line_x(&l, BOX_100, KUI_TEXT_LEFT));
    TEST_ASSERT_EQUAL_INT32(CENTRE_AT, kui_text_line_x(&l, BOX_100, KUI_TEXT_CENTRE));
    TEST_ASSERT_EQUAL_INT32(RIGHT_AT, kui_text_line_x(&l, BOX_100, KUI_TEXT_RIGHT));
    TEST_ASSERT_EQUAL_INT32(0, kui_text_line_x(NULL, BOX_100, KUI_TEXT_RIGHT));
}

TEST_CASE("the 64 px number face falls back to the title face, no other face falls back", "[kui_text]")
{
    TEST_ASSERT_EQUAL(KUI_TEXT_FACE_TITLE, kui_text_face_next(KUI_TEXT_FACE_NUMBER_64));
    for ( uint32_t f = 0U; f <= (uint32_t)KUI_TEXT_FACE_COUNT; f++ )
    {
        if ( (uint32_t)KUI_TEXT_FACE_NUMBER_64 != f )
        {
            TEST_ASSERT_EQUAL(KUI_TEXT_FACE_COUNT, kui_text_face_next((kui_text_face_t)f));
        }
    }
}
