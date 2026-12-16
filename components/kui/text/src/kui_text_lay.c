/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_text_lay.c
 * @brief A text laid in lines with no font: the breaks, the dots, the
 *        alignment and the mark's spans. Pure C; the advance callback is the
 *        only thing that knows a face.
 */
#include "kui_text_lay.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UTF8_ASCII_MAX  0x80U /**< Bytes below this are a character each. */
#define UTF8_LEAD2_MASK 0xE0U /**< The bits that tell a two-byte lead. */
#define UTF8_LEAD2_MARK 0xC0U /**< Their value in a two-byte lead. */
#define UTF8_LEAD2_DATA 0x1FU /**< A two-byte lead's data bits. */
#define UTF8_LEAD3_MASK 0xF0U /**< The bits that tell a three-byte lead. */
#define UTF8_LEAD3_MARK 0xE0U /**< Their value in a three-byte lead. */
#define UTF8_LEAD3_DATA 0x0FU /**< A three-byte lead's data bits. */
#define UTF8_LEAD4_MASK 0xF8U /**< The bits that tell a four-byte lead. */
#define UTF8_LEAD4_MARK 0xF0U /**< Their value in a four-byte lead. */
#define UTF8_LEAD4_DATA 0x07U /**< A four-byte lead's data bits. */
#define UTF8_CONT_MASK  0xC0U /**< The bits that tell a continuation byte. */
#define UTF8_CONT_BITS  0x80U /**< Their value in a continuation byte. */
#define UTF8_DATA_MASK  0x3FU /**< A continuation byte's data bits. */
#define UTF8_DATA_BITS  6U    /**< How many there are. */
#define UTF8_MIN2       0x80U    /**< The least code point a two-byte form may carry. */
#define UTF8_MIN3       0x800U   /**< The least code point a three-byte form may carry. */
#define UTF8_MIN4       0x10000U /**< The least code point a four-byte form may carry. */
#define UTF8_SURR_LO    0xD800U  /**< The first surrogate: no character. */
#define UTF8_SURR_HI    0xDFFFU  /**< The last surrogate. */
#define UTF8_CP_MAX     0x10FFFFU /**< The last code point. */

#define TEXT_NEWLINE 0x0AU /**< The new-line: it always breaks. */
#define TEXT_SPACE   0x20U /**< The space: a line wraps at one. */
#define TEXT_HALVES  2     /**< Centring splits the room left over in two. */

/** @brief Where one line of a text ends and the next starts. */
typedef struct {
    size_t len;     /**< The line's bytes written. */
    size_t next;    /**< The next line's first byte. */
    bool   newline; /**< It ended at a new-line, so a line follows. */
} text_break_t;

uint32_t kui_text_utf8_next(const char *t, size_t end, size_t *i)
{
    uint32_t cp = KUI_TEXT_BAD_CP;

    if ( (NULL != t) && (NULL != i) )
    {
        if ( *i < end )
        {
            const size_t   start = *i;
            const uint32_t b0    = (uint8_t)t[start];
            uint32_t       extra = 0U;
            uint32_t       least = 0U;
            bool           ok    = true;
            size_t         at    = start + 1U;
            uint32_t       n     = 0U;

            if ( UTF8_ASCII_MAX > b0 )
            {
                cp = b0;
            }
            else if ( (b0 & UTF8_LEAD2_MASK) == UTF8_LEAD2_MARK )
            {
                cp    = b0 & UTF8_LEAD2_DATA;
                extra = 1U;
                least = UTF8_MIN2;
            }
            else if ( (b0 & UTF8_LEAD3_MASK) == UTF8_LEAD3_MARK )
            {
                cp    = b0 & UTF8_LEAD3_DATA;
                extra = 2U;
                least = UTF8_MIN3;
            }
            else if ( (b0 & UTF8_LEAD4_MASK) == UTF8_LEAD4_MARK )
            {
                cp    = b0 & UTF8_LEAD4_DATA;
                extra = 3U;
                least = UTF8_MIN4;
            }
            else
            {
                ok = false;
            }
            while ( ok && (n < extra) )
            {
                if ( at >= end )
                {
                    ok = false;
                }
                else if ( ((uint32_t)(uint8_t)t[at] & UTF8_CONT_MASK) != UTF8_CONT_BITS )
                {
                    ok = false;
                }
                else
                {
                    cp = (cp << UTF8_DATA_BITS) | ((uint32_t)(uint8_t)t[at] & UTF8_DATA_MASK);
                    at++;
                    n++;
                }
            }
            if ( ok && ((cp < least) || (cp > UTF8_CP_MAX)) )
            {
                ok = false;
            }
            if ( ok && (cp >= UTF8_SURR_LO) && (cp <= UTF8_SURR_HI) )
            {
                ok = false;
            }
            if ( ok )
            {
                *i = at;
            }
            else
            {
                cp = KUI_TEXT_BAD_CP;
                *i = start + 1U;
            }
        }
    }
    return cp;
}

uint32_t kui_text_utf8_peek(const char *t, size_t end, size_t i)
{
    uint32_t cp = KUI_TEXT_NO_CP;

    if ( (NULL != t) && (i < end) )
    {
        size_t at = i;

        cp = kui_text_utf8_next(t, end, &at);
    }
    return cp;
}

kui_text_face_t kui_text_face_next(kui_text_face_t face)
{
    kui_text_face_t next = KUI_TEXT_FACE_COUNT;

    if ( KUI_TEXT_FACE_NUMBER_64 == face )
    {
        next = KUI_TEXT_FACE_TITLE;
    }
    return next;
}

/**
 * @brief The width of a stretch of text, each character kerned with the next.
 *
 * The width is a sum of int32_t advances: it holds while the stretch's
 * bytes times the widest advance stay under INT32_MAX, which every text the
 * kit writes does (a face's advance is a few hundred px at most).
 *
 * @param t    The text.
 * @param at   The stretch's first byte.
 * @param len  Its bytes.
 * @param tail The character the last one is kerned with; KUI_TEXT_NO_CP for none.
 * @param adv  The advance.
 * @param ctx  Handed to adv.
 * @return Its width, px.
 */
static int32_t span_w(const char *t, size_t at, size_t len, uint32_t tail,
                      kui_text_advance_t adv, void *ctx)
{
    const size_t end = at + len;
    size_t       i   = at;
    int32_t      w   = 0;

    while ( i < end )
    {
        const uint32_t cp = kui_text_utf8_next(t, end, &i);
        uint32_t       nx = tail;

        if ( i < end )
        {
            nx = kui_text_utf8_peek(t, end, i);
        }
        w += adv(ctx, cp, nx);
    }
    return w;
}

/**
 * @brief Finds where a line that starts at a byte ends.
 *
 * @param t     The text.
 * @param s     The line's first byte.
 * @param len   The text's bytes.
 * @param width The width to wrap to, px; 0 for no wrap.
 * @param adv   The advance.
 * @param ctx   Handed to adv.
 * @return Where it ends and the next one starts.
 */
static text_break_t line_break(const char *t, size_t s, size_t len, int32_t width,
                               kui_text_advance_t adv, void *ctx)
{
    text_break_t b      = { len - s, len, false };
    size_t       i      = s;
    int32_t      acc    = 0;
    bool         spaced = false;
    size_t       space  = s;
    bool         done   = false;

    while ( (!done) && (i < len) )
    {
        const size_t   p  = i;
        const uint32_t cp = kui_text_utf8_next(t, len, &i);

        if ( TEXT_NEWLINE == cp )
        {
            b.len     = p - s;
            b.next    = i;
            b.newline = true;
            done      = true;
        }
        else
        {
            uint32_t nx = kui_text_utf8_peek(t, len, i);
            int32_t  a  = 0;

            if ( TEXT_NEWLINE == nx )
            {
                nx = KUI_TEXT_NO_CP;
            }
            a = adv(ctx, cp, nx);
            if ( (0 < width) && ((acc + a) > width) )
            {
                done = true;
                if ( TEXT_SPACE == cp )
                {
                    b.len  = p - s;
                    b.next = i;
                }
                else if ( spaced )
                {
                    b.len  = space - s;
                    b.next = space + 1U;
                }
                else if ( p > s )
                {
                    b.len  = p - s;
                    b.next = p;
                }
                else
                {
                    b.len  = i - s;
                    b.next = i;
                }
            }
            else
            {
                acc += a;
                if ( TEXT_SPACE == cp )
                {
                    spaced = true;
                    space  = p;
                }
            }
        }
    }
    return b;
}

/**
 * @brief Ends a line in the dots, dropping characters before them until
 *        the line and the dots fit the width.
 *
 * Each kept character measures the line again from its start, so the cost
 * grows with the square of the line's characters; a line is cut only once
 * for a text, at its last line, and its bytes are the text's.
 *
 * @param t     The text.
 * @param l     The line.
 * @param width The width, px; 0 keeps every character.
 * @param adv   The advance.
 * @param ctx   Handed to adv.
 */
static void line_dot(const char *t, kui_text_line_t *l, int32_t width,
                     kui_text_advance_t adv, void *ctx)
{
    const uint32_t first = (uint8_t)KUI_TEXT_DOTS[0];
    const int32_t  dots  = span_w(KUI_TEXT_DOTS, 0U, (sizeof KUI_TEXT_DOTS) - 1U, KUI_TEXT_NO_CP, adv, ctx);
    const size_t   end   = l->at + l->len;
    size_t         keep  = l->len;

    if ( 0 < width )
    {
        size_t i    = l->at;
        bool   fits = true;

        keep = 0U;
        while ( fits && (i < end) )
        {
            (void)kui_text_utf8_next(t, end, &i);
            if ( (span_w(t, l->at, i - l->at, first, adv, ctx) + dots) <= width )
            {
                keep = i - l->at;
            }
            else
            {
                fits = false;
            }
        }
    }
    l->len  = keep;
    l->w    = span_w(t, l->at, keep, first, adv, ctx) + dots;
    l->dots = true;
}

kode_status_t kui_text_lay(const char *text, size_t len, int32_t width, uint32_t lines,
                           kui_text_advance_t adv, void *ctx, kui_text_lay_t *out)
{
    kode_status_t st = KODE_OK;

    if ( (NULL == adv) || (NULL == out) || (0 > width) )
    {
        st = KODE_DENIED;
    }
    else if ( (NULL == text) && (0U < len) )
    {
        st = KODE_DENIED;
    }
    else
    {
        uint32_t limit = lines;
        size_t   s     = 0U;
        bool     open  = (0U < len);
        bool     done  = false;

        if ( (0U == limit) || (KUI_TEXT_LINES_MAX < limit) )
        {
            limit = KUI_TEXT_LINES_MAX;
        }
        out->count = 0U;
        out->w     = 0;
        while ( open && (!done) )
        {
            if ( limit == out->count )
            {
                /* Past the last line only the empty one a trailing new-line
                 * makes is no text: dropping it is no cut. */
                if ( s < len )
                {
                    line_dot(text, &out->line[out->count - 1U], width, adv, ctx);
                }
                done = true;
            }
            else
            {
                const text_break_t b = line_break(text, s, len, width, adv, ctx);
                kui_text_line_t   *l = &out->line[out->count];

                l->at   = s;
                l->len  = b.len;
                l->w    = span_w(text, s, b.len, KUI_TEXT_NO_CP, adv, ctx);
                l->dots = false;
                out->count++;
                s    = b.next;
                open = b.newline || (s < len);
            }
        }
        for ( uint32_t n = 0U; n < out->count; n++ )
        {
            if ( out->line[n].w > out->w )
            {
                out->w = out->line[n].w;
            }
        }
    }
    return st;
}

int32_t kui_text_line_x(const kui_text_line_t *l, int32_t box_w, kui_text_align_t align)
{
    int32_t x = 0;

    if ( NULL != l )
    {
        switch ( align )
        {
            case KUI_TEXT_CENTRE:
                x = (box_w - l->w) / TEXT_HALVES;
                break;
            case KUI_TEXT_RIGHT:
                x = box_w - l->w;
                break;
            default:
                x = 0;
                break;
        }
    }
    return x;
}

bool kui_text_mark_span(const kui_text_line_t *l, size_t mark_at, size_t mark_len, size_t *at, size_t *len)
{
    bool covers = false;

    if ( (NULL != l) && (NULL != at) && (NULL != len) && (0U < mark_len) )
    {
        const size_t line_end = l->at + l->len;
        size_t       mark_end = SIZE_MAX;
        size_t       lo       = mark_at;
        size_t       hi       = line_end;

        if ( mark_len <= (SIZE_MAX - mark_at) )
        {
            mark_end = mark_at + mark_len;
        }
        if ( l->at > lo )
        {
            lo = l->at;
        }
        if ( mark_end < hi )
        {
            hi = mark_end;
        }
        if ( lo < hi )
        {
            *at    = lo;
            *len   = hi - lo;
            covers = true;
        }
    }
    return covers;
}
