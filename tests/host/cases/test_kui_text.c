/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kui_text.c
 * @brief kui_text_lay: where a text breaks, is cut with dots and sits, with no
 *        font; and kui_text's calls as the host's fake answers them: 10 px a
 *        character, 34 px a line, 0xFF under each character's cell.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "kode_defs.h"
#include "kui_text.h"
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
/** A width narrower than the dots. */
#define NARROW_20 20
/** A line 41 px wide: an odd room left over in a 100 px box. */
#define LINE_41 41
/** Where a 41 px line sits in a 100 px box, centred: half of 59, rounded down. */
#define CENTRE_41_AT 29
/** A line 120 px wide, wider than a 100 px box. */
#define LINE_120 120
/** Pairs the recording advance keeps at most. */
#define REC_MAX 64U
/** The dot's code point. */
#define CP_DOT 0x2EU
/** The fake writer's advance of every character, px. */
#define FAKE_CHAR_PX 10U
/** The fake writer's line height, px. */
#define FAKE_LINE_H 34U
/** Bytes a written cell holds. */
#define CELL_FULL 0xFFU
/** "ab 12": the mark covers the number, bytes 3 and 4. */
#define MARK_TEXT "ab 12"
/** The mark's first byte. */
#define MARK_AT 3U
/** Its bytes. */
#define MARK_LEN 2U
/** The masks' width: five characters. */
#define MASK_W (5U * FAKE_CHAR_PX)
/** The masks' bytes: five characters and one line. */
#define MASK_BYTES (MASK_W * FAKE_LINE_H)

/** @brief The pairs the advance was handed, in order. */
typedef struct {
    uint32_t cp[REC_MAX]; /**< Each call's character. */
    uint32_t nx[REC_MAX]; /**< Each call's next character. */
    uint32_t n;           /**< How many calls. */
} rec_t;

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
 * @brief An advance like adv() that records each pair it is handed.
 *
 * @param ctx     The rec_t.
 * @param cp      The character.
 * @param next_cp The one after it.
 * @return Its advance in px.
 */
static int32_t rec_adv(void *ctx, uint32_t cp, uint32_t next_cp)
{
    rec_t *r = (rec_t *)ctx;

    TEST_ASSERT_TRUE(r->n < REC_MAX);
    r->cp[r->n] = cp;
    r->nx[r->n] = next_cp;
    r->n++;
    return adv(NULL, cp, next_cp);
}

/**
 * @brief Whether the advance was handed a pair.
 *
 * @param r  The record.
 * @param cp The character.
 * @param nx The next character.
 * @return true when some call had both.
 */
static bool rec_has(const rec_t *r, uint32_t cp, uint32_t nx)
{
    bool has = false;

    for ( uint32_t k = 0U; k < r->n; k++ )
    {
        if ( (r->cp[k] == cp) && (r->nx[k] == nx) )
        {
            has = true;
        }
    }
    return has;
}

/**
 * @brief Whether every call that handed a character handed it one next.
 *
 * @param r  The record.
 * @param cp The character.
 * @param nx The only next character it may have been handed with.
 * @return true when every call with cp had nx.
 */
static bool rec_only(const rec_t *r, uint32_t cp, uint32_t nx)
{
    bool only = true;

    for ( uint32_t k = 0U; k < r->n; k++ )
    {
        if ( (r->cp[k] == cp) && (r->nx[k] != nx) )
        {
            only = false;
        }
    }
    return only;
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

TEST_CASE("a character wider than the width takes a line alone", "[kui_text]")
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

TEST_CASE("a peek reads the character at a byte and moves nothing", "[kui_text]")
{
    const char good[] = { 'a', (char)0xC3, (char)0xA9 };

    TEST_ASSERT_EQUAL_HEX32('a', kui_text_utf8_peek(good, sizeof good, 0U));
    TEST_ASSERT_EQUAL_HEX32(0xE9U, kui_text_utf8_peek(good, sizeof good, 1U));
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_NO_CP, kui_text_utf8_peek(good, sizeof good, sizeof good));
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_NO_CP, kui_text_utf8_peek(NULL, sizeof good, 0U));
}

TEST_CASE("a malformed byte is laid as one character", "[kui_text]")
{
    const char t[] = { 'a', (char)0x80, 'b' };
    kui_text_lay_t out;
    rec_t r = { { 0U }, { 0U }, 0U };

    TEST_ASSERT_EQUAL(KODE_OK, kui_text_lay(t, sizeof t, 0, 0U, rec_adv, &r, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    TEST_ASSERT_EQUAL_size_t(3U, out.line[0].len);
    TEST_ASSERT_EQUAL_INT32(3 * CHAR_PX, out.line[0].w);
    TEST_ASSERT_TRUE(rec_only(&r, 'a', KUI_TEXT_BAD_CP));
    TEST_ASSERT_TRUE(rec_only(&r, KUI_TEXT_BAD_CP, 'b'));
    TEST_ASSERT_TRUE(rec_only(&r, 'b', 0U));
}

TEST_CASE("the advance is handed each character with the next on its line, the last kept one with the first dot", "[kui_text]")
{
    const char *t = "ab\ncd";
    kui_text_lay_t out;
    rec_t r = { { 0U }, { 0U }, 0U };

    TEST_ASSERT_EQUAL(KODE_OK, kui_text_lay(t, strlen(t), 0, 1U, rec_adv, &r, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    TEST_ASSERT_TRUE(out.line[0].dots);
    TEST_ASSERT_TRUE(rec_only(&r, 'a', 'b'));
    TEST_ASSERT_TRUE(rec_has(&r, 'b', CP_DOT));
    /* A new-line is never a partner, and the line's last stands alone while it is laid. */
    TEST_ASSERT_FALSE(rec_has(&r, 'b', '\n'));
    TEST_ASSERT_TRUE(rec_has(&r, 'b', 0U));
    /* The dots: two kerned with a dot, the last with none. */
    TEST_ASSERT_TRUE(rec_has(&r, CP_DOT, CP_DOT));
    TEST_ASSERT_TRUE(rec_has(&r, CP_DOT, 0U));
    /* The line past the cut is never measured. */
    TEST_ASSERT_FALSE(rec_has(&r, 'c', 'd'));
}

TEST_CASE("dots wider than the width leave the line no character and the dots' width", "[kui_text]")
{
    const char *t = "aaa\nb";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, NARROW_20, 1U, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    TEST_ASSERT_TRUE(out.line[0].dots);
    TEST_ASSERT_EQUAL_size_t(0U, out.line[0].len);
    TEST_ASSERT_EQUAL_INT32(DOTS_PX, out.line[0].w);
}

TEST_CASE("a multibyte character wraps by its px, and a line counts its bytes", "[kui_text]")
{
    /* Three e-acutes, two bytes and 10 px each. */
    const char *t = "\xC3\xA9\xC3\xA9\xC3\xA9";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, NARROW_20, 0U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    TEST_ASSERT_EQUAL_size_t(0U, out.line[0].at);
    TEST_ASSERT_EQUAL_size_t(4U, out.line[0].len);
    TEST_ASSERT_EQUAL_INT32(NARROW_20, out.line[0].w);
    TEST_ASSERT_EQUAL_size_t(4U, out.line[1].at);
    TEST_ASSERT_EQUAL_size_t(2U, out.line[1].len);
    TEST_ASSERT_EQUAL_INT32(CHAR_PX, out.line[1].w);
}

TEST_CASE("one line asked of a text that wraps ends in dots", "[kui_text]")
{
    const char *t = "aaa bbb cccc";
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay(t, BOX_100, 1U, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    line_is(t, &out.line[0], "aaa bbb");
    TEST_ASSERT_TRUE(out.line[0].dots);
    TEST_ASSERT_EQUAL_INT32(64 + DOTS_PX, out.line[0].w);
}

TEST_CASE("a trailing new-line hides no text, so one line asked of a word and a new-line has no dots", "[kui_text]")
{
    kui_text_lay_t out;

    TEST_ASSERT_EQUAL(KODE_OK, lay("Hello\n", BOX_100, 1U, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    TEST_ASSERT_EQUAL_size_t(5U, out.line[0].len);
    TEST_ASSERT_FALSE(out.line[0].dots);
    TEST_ASSERT_EQUAL_INT32(5 * CHAR_PX, out.w);

    TEST_ASSERT_EQUAL(KODE_OK, lay("Hello\nWorld", BOX_100, 1U, &out));
    TEST_ASSERT_EQUAL_UINT32(1U, out.count);
    TEST_ASSERT_TRUE(out.line[0].dots);

    /* With room for it, the empty line a trailing new-line makes is kept. */
    TEST_ASSERT_EQUAL(KODE_OK, lay("Hello\n", BOX_100, 2U, &out));
    TEST_ASSERT_EQUAL_UINT32(2U, out.count);
    TEST_ASSERT_EQUAL_size_t(0U, out.line[1].len);
    TEST_ASSERT_FALSE(out.line[0].dots);
    TEST_ASSERT_FALSE(out.line[1].dots);
}

TEST_CASE("overlong forms, surrogates and code points past U+10FFFF read as U+FFFD and move on one byte", "[kui_text]")
{
    const char c0_8a[] = { (char)0xC0, (char)0x8A };
    const char c0_80[] = { (char)0xC0, (char)0x80 };
    const char ed_a0[] = { (char)0xED, (char)0xA0, (char)0x80 };
    const char f5[]    = { (char)0xF5, (char)0x80, (char)0x80, (char)0x80 };
    size_t i = 0U;

    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(c0_8a, sizeof c0_8a, &i));
    TEST_ASSERT_EQUAL_size_t(1U, i);
    i = 0U;
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(c0_80, sizeof c0_80, &i));
    TEST_ASSERT_EQUAL_size_t(1U, i);
    i = 0U;
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(ed_a0, sizeof ed_a0, &i));
    TEST_ASSERT_EQUAL_size_t(1U, i);
    i = 0U;
    TEST_ASSERT_EQUAL_HEX32(KUI_TEXT_BAD_CP, kui_text_utf8_next(f5, sizeof f5, &i));
    TEST_ASSERT_EQUAL_size_t(1U, i);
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

TEST_CASE("an odd room left over centres rounded down, and a line wider than its box starts left of it", "[kui_text]")
{
    kui_text_line_t odd  = { 0U, 5U, LINE_41, false };
    kui_text_line_t wide = { 0U, 12U, LINE_120, false };

    TEST_ASSERT_EQUAL_INT32(CENTRE_41_AT, kui_text_line_x(&odd, BOX_100, KUI_TEXT_CENTRE));
    TEST_ASSERT_EQUAL_INT32(0, kui_text_line_x(&wide, BOX_100, KUI_TEXT_LEFT));
    TEST_ASSERT_EQUAL_INT32(-10, kui_text_line_x(&wide, BOX_100, KUI_TEXT_CENTRE));
    TEST_ASSERT_EQUAL_INT32(BOX_100 - LINE_120, kui_text_line_x(&wide, BOX_100, KUI_TEXT_RIGHT));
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

/**
 * @brief Whether every byte of one character's cell in a mask holds a value.
 *
 * @param m The mask, MASK_W bytes a row.
 * @param c The character's place on the line.
 * @param v The value.
 * @return true when all of the cell holds it.
 */
static bool cell_is(const uint8_t *m, uint32_t c, uint8_t v)
{
    bool all = true;

    for ( uint32_t y = 0U; y < FAKE_LINE_H; y++ )
    {
        for ( uint32_t x = c * FAKE_CHAR_PX; x < ((c + 1U) * FAKE_CHAR_PX); x++ )
        {
            if ( v != m[(y * MASK_W) + x] )
            {
                all = false;
            }
        }
    }
    return all;
}

TEST_CASE("a two-colour text writes the mark's cells into the mark mask only", "[kui_text]")
{
    static uint8_t        ink[MASK_BYTES];
    static uint8_t        mark[MASK_BYTES];
    const kui_text_style_t style = { KUI_TEXT_FACE_BODY, 0, 0U, KUI_TEXT_LEFT, MARK_AT, MARK_LEN };
    kui_text_box_t         box;

    (void)memset(ink, 0, sizeof ink);
    (void)memset(mark, 0, sizeof mark);
    TEST_ASSERT_EQUAL(KODE_OK, kui_text_measure(MARK_TEXT, strlen(MARK_TEXT), &style, &box));
    TEST_ASSERT_EQUAL_INT32((int32_t)MASK_W, box.ink_w);
    TEST_ASSERT_EQUAL_INT32((int32_t)FAKE_LINE_H, box.ink_h);
    TEST_ASSERT_EQUAL(KODE_OK, kui_text_write(MARK_TEXT, strlen(MARK_TEXT), &style, &box, ink, mark, MASK_W));
    for ( uint32_t c = 0U; c < MARK_AT; c++ )
    {
        TEST_ASSERT_TRUE(cell_is(ink, c, (uint8_t)CELL_FULL));
        TEST_ASSERT_TRUE(cell_is(mark, c, 0U));
    }
    for ( uint32_t c = MARK_AT; c < (MARK_AT + MARK_LEN); c++ )
    {
        TEST_ASSERT_TRUE(cell_is(ink, c, 0U));
        TEST_ASSERT_TRUE(cell_is(mark, c, (uint8_t)CELL_FULL));
    }
}

TEST_CASE("a NULL mark writes everything into ink", "[kui_text]")
{
    static uint8_t        ink[MASK_BYTES];
    const kui_text_style_t style = { KUI_TEXT_FACE_NAME, 0, 0U, KUI_TEXT_LEFT, MARK_AT, MARK_LEN };
    kui_text_box_t         box;

    (void)memset(ink, 0, sizeof ink);
    TEST_ASSERT_EQUAL(KODE_OK, kui_text_measure(MARK_TEXT, strlen(MARK_TEXT), &style, &box));
    TEST_ASSERT_EQUAL(KODE_OK, kui_text_write(MARK_TEXT, strlen(MARK_TEXT), &style, &box, ink, NULL, MASK_W));
    for ( uint32_t c = 0U; c < (MARK_AT + MARK_LEN); c++ )
    {
        TEST_ASSERT_TRUE(cell_is(ink, c, (uint8_t)CELL_FULL));
    }
}

TEST_CASE("measure of an empty text is 0 x 0", "[kui_text]")
{
    const kui_text_style_t style = { KUI_TEXT_FACE_TITLE, 0, 0U, KUI_TEXT_CENTRE, 0U, 0U };
    kui_text_box_t         box;

    TEST_ASSERT_EQUAL(KODE_OK, kui_text_measure("", 0U, &style, &box));
    TEST_ASSERT_EQUAL_INT32(0, box.w);
    TEST_ASSERT_EQUAL_INT32(0, box.h);
    TEST_ASSERT_EQUAL_INT32(0, box.ink_w);
    TEST_ASSERT_EQUAL_INT32(0, box.ink_h);
    TEST_ASSERT_EQUAL(KODE_OK, kui_text_measure(NULL, 0U, &style, &box));
    TEST_ASSERT_EQUAL_INT32(0, box.w);
    TEST_ASSERT_EQUAL_INT32(0, box.h);
}
