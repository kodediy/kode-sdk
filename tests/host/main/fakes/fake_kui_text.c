/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file fake_kui_text.c
 * @brief kui_text with no font: every face 10 px a character and 34 px a
 *        line, every character's cell written whole; every glyph image a
 *        24 px square.
 *
 * The kit's faces are LVGL fonts, which the host build has none of. The
 * lines are kui_text_lay()'s, the real breaker's, with a fixed advance, so
 * a case sees where each character lands and which mask takes it. Every
 * glyph image reads as one blank square of FAKE_GLYPH_PX.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kui_text.h"
#include "kui_text_lay.h"

#define FAKE_CHAR_PX 10  /**< Every character's advance, px. */
#define FAKE_LINE_H  34  /**< Every face's line height, px. */
#define FAKE_CELL    0xFFU /**< What a character's cell is written with. */
#define FAKE_GLYPH   24U   /**< Every glyph image's side, px. */

/** @brief The coverage every glyph image answers. */
static const uint8_t s_glyph[FAKE_GLYPH * FAKE_GLYPH];

/**
 * @brief The fake's advance.
 * @param ctx     Unused.
 * @param cp      Unused.
 * @param next_cp Unused.
 * @return FAKE_CHAR_PX.
 */
static int32_t fake_adv(void *ctx, uint32_t cp, uint32_t next_cp)
{
    (void)ctx;
    (void)cp;
    (void)next_cp;
    return FAKE_CHAR_PX;
}

/**
 * @brief Whether a style can be laid.
 * @param style The style.
 * @return true for a style with a face of the kit's and a width of 0 or more.
 */
static bool fake_style_ok(const kui_text_style_t *style)
{
    return (NULL != style) && ((uint32_t)KUI_TEXT_FACE_COUNT > (uint32_t)style->face) && (0 <= style->width);
}

/**
 * @brief Fills one character's cell in a mask, cut at its edges.
 * @param m      The mask.
 * @param box    Its size.
 * @param stride Its row's bytes.
 * @param x      The cell's left, in the mask.
 * @param y      Its top.
 */
static void fake_cell(uint8_t *m, const kui_text_box_t *box, uint32_t stride, int32_t x, int32_t y)
{
    for ( int32_t r = y; r < (y + FAKE_LINE_H); r++ )
    {
        for ( int32_t c = x; c < (x + FAKE_CHAR_PX); c++ )
        {
            if ( (0 <= r) && (r < box->ink_h) && (0 <= c) && (c < box->ink_w) )
            {
                m[((uint32_t)r * stride) + (uint32_t)c] = (uint8_t)FAKE_CELL;
            }
        }
    }
}

bool kui_text_prepare(void)
{
    return true;
}

kode_status_t kui_text_measure(const char *text, size_t len, const kui_text_style_t *style, kui_text_box_t *out)
{
    kode_status_t  st = KODE_DENIED;
    kui_text_lay_t lay;

    if ( fake_style_ok(style) && (NULL != out) )
    {
        st = kui_text_lay(text, len, style->width, style->lines, &fake_adv, NULL, &lay);
    }
    if ( KODE_OK == st )
    {
        out->w        = lay.w;
        out->h        = (int32_t)lay.count * FAKE_LINE_H;
        out->baseline = FAKE_LINE_H;
        out->ink_x    = 0;
        out->ink_y    = 0;
        out->ink_w    = out->w;
        out->ink_h    = out->h;
    }
    return st;
}

kode_status_t kui_text_write(const char *text, size_t len, const kui_text_style_t *style,
                             const kui_text_box_t *box, uint8_t *ink, uint8_t *mark, uint32_t stride)
{
    kode_status_t  st = KODE_DENIED;
    kui_text_lay_t lay;

    if ( fake_style_ok(style) && (NULL != box) && (NULL != ink) && (0 <= box->ink_w) && (0 <= box->ink_h)
        && ((uint32_t)box->ink_w <= stride) )
    {
        st = kui_text_lay(text, len, style->width, style->lines, &fake_adv, NULL, &lay);
    }
    for ( uint32_t n = 0U; (KODE_OK == st) && (n < lay.count); n++ )
    {
        const kui_text_line_t *l     = &lay.line[n];
        const int32_t          top   = (-box->ink_y) + ((int32_t)n * FAKE_LINE_H);
        int32_t                pen   = (-box->ink_x) + kui_text_line_x(l, box->w, style->align);
        size_t                 m_at  = 0U;
        size_t                 m_len = 0U;
        bool                   two   = false;
        size_t                 i     = l->at;

        if ( NULL != mark )
        {
            two = kui_text_mark_span(l, style->mark_at, style->mark_len, &m_at, &m_len);
        }

        while ( i < (l->at + l->len) )
        {
            const size_t p = i;
            uint8_t     *m = ink;

            (void)kui_text_utf8_next(text, l->at + l->len, &i);
            if ( two && (p >= m_at) && (p < (m_at + m_len)) )
            {
                m = mark;
            }
            fake_cell(m, box, stride, pen, top);
            pen += FAKE_CHAR_PX;
        }
    }
    return st;
}

int32_t kui_text_line_h(kui_text_face_t face)
{
    int32_t h = 0;

    if ( (uint32_t)KUI_TEXT_FACE_COUNT > (uint32_t)face )
    {
        h = FAKE_LINE_H;
    }
    return h;
}

kode_status_t kui_text_glyph(const void *image, const uint8_t **a8, uint32_t *w, uint32_t *h, uint32_t *stride)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != image) && (NULL != a8) && (NULL != w) && (NULL != h) && (NULL != stride) )
    {
        *a8     = s_glyph;
        *w      = FAKE_GLYPH;
        *h      = FAKE_GLYPH;
        *stride = FAKE_GLYPH;
        st      = KODE_OK;
    }
    return st;
}
