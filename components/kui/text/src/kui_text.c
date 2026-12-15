/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_text.c
 * @brief A text written into A8 masks in the kit's faces (kui_text.h). The
 *        only LVGL it calls is the faces': a glyph's description, its static
 *        bitmap and a face's line height.
 */
#include "kui_text.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kode_log.h"
#include "kui.h"

/** @brief Log tag. */
#define TAG "kui.text"

#define TEXT_BYTE_BITS 8U   /**< Bits in a byte of a packed glyph. */
#define TEXT_COVER_TOP 255U /**< The largest value of a coverage byte. */
#define TEXT_BPP_1     1U   /**< A glyph packed one bit a pixel. */
#define TEXT_BPP_2     2U   /**< Two bits a pixel. */
#define TEXT_BPP_4     4U   /**< Four bits a pixel. */
#define TEXT_BPP_8     8U   /**< A byte a pixel. */
#define TEXT_NO_CP     0U   /**< The next character a line's last is kerned with: none. */

/** @brief Each face's font, in kui_text_face_t's order. */
static const lv_font_t *const FACES[KUI_TEXT_FACE_COUNT] = {
    &kui_font_body, &kui_font_name, &kui_font_title, &kui_font_display_40,
    &kui_font_code, &kui_font_code_80, &kui_font_hero_160, &kui_font_caption
};

/** @brief Each face, its fallbacks included, keeps plain bitmaps; read once kui_text_prepare() has run. */
static bool s_plain[KUI_TEXT_FACE_COUNT];

/** @brief Where a text's coverage goes. */
typedef struct {
    uint8_t *m;      /**< The mask. */
    int32_t  w;      /**< Its width, px. */
    int32_t  h;      /**< Its height, px. */
    uint32_t stride; /**< Bytes from a row to the next. */
} text_mask_t;

/** @brief The ink box a measure grows, from the text's top-left corner. */
typedef struct {
    int32_t x0; /**< Left edge. */
    int32_t y0; /**< Top edge. */
    int32_t x1; /**< Right edge, past the last column. */
    int32_t y1; /**< Bottom edge, past the last row. */
} text_ink_t;

/** @brief Where a line's glyphs go: into an ink box, to measure, or into the masks. */
typedef struct {
    text_ink_t        *box;  /**< The ink box a measure grows; NULL to write. */
    const text_mask_t *ink;  /**< The mask of all but the mark; NULL to measure. */
    const text_mask_t *mark; /**< The mask of the mark; NULL for one colour. */
} text_out_t;

/**
 * @brief Whether a font and every fallback LVGL follows from it keep plain
 *        bitmaps this unit unpacks.
 * @param font The font.
 * @return true when all of them do.
 */
static bool font_plain(const lv_font_t *font)
{
    bool ok = true;

    for ( const lv_font_t *f = font; (NULL != f) && ok; f = f->fallback )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a font whose bitmaps are lv_font_get_bitmap_fmt_txt()'s keeps an lv_font_fmt_txt_dsc_t */
        const lv_font_fmt_txt_dsc_t *const d = (const lv_font_fmt_txt_dsc_t *)f->dsc;

        ok = (0U != f->static_bitmap) && (f->get_glyph_bitmap == &lv_font_get_bitmap_fmt_txt)
             && (NULL != d) && ((uint32_t)d->bitmap_format == (uint32_t)LV_FONT_FMT_TXT_PLAIN);
    }
    return ok;
}

/**
 * @brief Finds a character's glyph in a face, then in the faces it falls back to.
 * @param face The face.
 * @param cp   The character.
 * @param next The character after it on its line, for the kerning; TEXT_NO_CP for none.
 * @param g    Out: the glyph.
 * @return true when a face holds it.
 */
static bool text_glyph(kui_text_face_t face, uint32_t cp, uint32_t next, lv_font_glyph_dsc_t *g)
{
    kui_text_face_t f     = face;
    bool            found = false;

    while ( (!found) && ((uint32_t)KUI_TEXT_FACE_COUNT > (uint32_t)f) )
    {
        found = lv_font_get_glyph_dsc(FACES[f], g, cp, next);
        f     = kui_text_face_next(f);
    }
    return found;
}

/**
 * @brief A character's advance in a face, for kui_text_lay().
 * @param ctx     The face, a kui_text_face_t.
 * @param cp      The character.
 * @param next_cp The character after it on its line.
 * @return The glyph's advance, px; 0 for a character no face holds.
 */
/* cppcheck-suppress constParameterCallback ; kui_text_advance_t fixes the signature, and its context is void * */
static int32_t text_adv(void *ctx, uint32_t cp, uint32_t next_cp)
{
    /* cppcheck-suppress misra-c2012-11.5 ; kui_text_lay() hands back the face this unit gave it */
    const kui_text_face_t *const face = (const kui_text_face_t *)ctx;
    lv_font_glyph_dsc_t          g;
    int32_t                      a    = 0;

    if ( text_glyph(*face, cp, next_cp, &g) )
    {
        a = (int32_t)g.adv_w;
    }
    return a;
}

/**
 * @brief Whether a style can be laid.
 * @param style The style.
 * @return true for a style with a face of the kit's and a width of 0 or more.
 */
static bool style_ok(const kui_text_style_t *style)
{
    bool ok = false;

    if ( NULL != style )
    {
        ok = ((uint32_t)KUI_TEXT_FACE_COUNT > (uint32_t)style->face) && (0 <= style->width);
    }
    return ok;
}

/**
 * @brief Whether a glyph is one this unit unpacks: some pixels, packed 1, 2, 4 or 8 bits a pixel.
 * @param g The glyph.
 * @return true when it is.
 */
static bool glyph_packed(const lv_font_glyph_dsc_t *g)
{
    const uint32_t bpp = (uint32_t)g->format;

    return (0U < g->box_w) && (0U < g->box_h)
           && ((TEXT_BPP_1 == bpp) || (TEXT_BPP_2 == bpp) || (TEXT_BPP_4 == bpp) || (TEXT_BPP_8 == bpp));
}

/**
 * @brief The row of a glyph's box top on its line, the face's baseline under it.
 * @param font The face the text is written in: its line, whichever face gave the glyph.
 * @param g    The glyph.
 * @param top  Row of the line's top.
 * @return The row.
 */
static int32_t glyph_top(const lv_font_t *font, const lv_font_glyph_dsc_t *g, int32_t top)
{
    return top + (font->line_height - font->base_line) - (int32_t)g->box_h - g->ofs_y;
}

/**
 * @brief Writes one glyph's coverage into a mask, the stronger coverage
 *        kept where glyphs meet, cut at the mask's edges.
 *
 * A glyph with no stride has its rows packed one after the other; with one,
 * each row starts on a byte.
 *
 * @param k  The mask.
 * @param g  The glyph, one glyph_packed() takes; LVGL reads its bitmap through a pointer that is not const.
 * @param gx Column of the glyph's box.
 * @param gy Row of the glyph's box.
 */
static void glyph_put(const text_mask_t *k, lv_font_glyph_dsc_t *g, int32_t gx, int32_t gy)
{
    /* The bits as the font keeps them: no draw buffer, no LVGL state. */
    /* cppcheck-suppress misra-c2012-11.5 ; a plain font's bitmap is bytes, returned as void * */
    const uint8_t *const raw = (const uint8_t *)lv_font_get_glyph_static_bitmap(g);
    const uint32_t       bpp = (uint32_t)g->format;
    const uint32_t       top = (1U << bpp) - 1U;

    if ( NULL != raw )
    {
        for ( uint32_t row = 0U; row < g->box_h; row++ )
        {
            const int32_t y = gy + (int32_t)row;

            if ( (0 <= y) && (y < k->h) )
            {
                for ( uint32_t col = 0U; col < g->box_w; col++ )
                {
                    const int32_t x   = gx + (int32_t)col;
                    uint32_t      bit = ((row * g->box_w) + col) * bpp;

                    if ( 0U != g->stride )
                    {
                        bit = (row * g->stride * TEXT_BYTE_BITS) + (col * bpp);
                    }
                    if ( (0 <= x) && (x < k->w) )
                    {
                        const uint32_t from = TEXT_BYTE_BITS - bpp - (bit % TEXT_BYTE_BITS);
                        const uint32_t v    = ((uint32_t)raw[bit / TEXT_BYTE_BITS] >> from) & top;
                        const uint8_t  c    = (uint8_t)((v * TEXT_COVER_TOP) / top);
                        uint8_t *const at   = &k->m[((uint32_t)y * k->stride) + (uint32_t)x];

                        if ( c > *at )
                        {
                            *at = c;
                        }
                    }
                }
            }
        }
    }
}

/**
 * @brief Widens an ink box to take a span.
 * @param k  The ink box.
 * @param x0 The span's left edge.
 * @param y0 Its top edge.
 * @param x1 Its right edge, past the last column.
 * @param y1 Its bottom edge, past the last row.
 */
static void ink_take(text_ink_t *k, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if ( x0 < k->x0 )
    {
        k->x0 = x0;
    }
    if ( y0 < k->y0 )
    {
        k->y0 = y0;
    }
    if ( x1 > k->x1 )
    {
        k->x1 = x1;
    }
    if ( y1 > k->y1 )
    {
        k->y1 = y1;
    }
}

/**
 * @brief The character after one on its line: the next of the line's
 *        bytes, the first dot after its last when it ends in dots, or none.
 * @param text The text.
 * @param l    The line.
 * @param i    Where the character after it starts.
 * @return The character.
 */
static uint32_t line_next_cp(const char *text, const kui_text_line_t *l, size_t i)
{
    const size_t end  = l->at + l->len;
    uint32_t     next = TEXT_NO_CP;

    if ( i < end )
    {
        size_t peek = i;
        next = kui_text_utf8_next(text, end, &peek);
    }
    else if ( l->dots )
    {
        next = (uint8_t)KUI_TEXT_DOTS[0];
    }
    else
    {
        /* the line's last character */
    }
    return next;
}

/**
 * @brief Measures or writes one character's glyph.
 * @param o      Where it goes.
 * @param face   The face the text is written in.
 * @param cp     The character.
 * @param next   The character after it on its line; TEXT_NO_CP for none.
 * @param x      Column of its advance's start.
 * @param top    Row of its line's top.
 * @param marked It is one of the mark's bytes.
 * @return Its advance, px; 0 for a character no face holds.
 */
static int32_t glyph_go(const text_out_t *o, kui_text_face_t face, uint32_t cp, uint32_t next, int32_t x,
                        int32_t top, bool marked)
{
    lv_font_glyph_dsc_t g;
    int32_t             a = 0;

    if ( text_glyph(face, cp, next, &g) )
    {
        if ( glyph_packed(&g) )
        {
            const int32_t gx = x + g.ofs_x;
            const int32_t gy = glyph_top(FACES[face], &g, top);

            if ( NULL != o->box )
            {
                /* A measure: the ink as the face places it, past the advance or above the line too. */
                ink_take(o->box, gx, gy, gx + (int32_t)g.box_w, gy + (int32_t)g.box_h);
            }
            else if ( marked && (NULL != o->mark) )
            {
                glyph_put(o->mark, &g, gx, gy);
            }
            else
            {
                glyph_put(o->ink, &g, gx, gy);
            }
        }
        a = (int32_t)g.adv_w;
    }
    return a;
}

/**
 * @brief Measures or writes one line: its characters, then its dots.
 * @param text  The text.
 * @param l     The line.
 * @param style How the text is written; its mark is read only to write.
 * @param o     Where the glyphs go.
 * @param pen   Column of the line's left.
 * @param top   Row of the line's top.
 */
static void line_glyphs(const char *text, const kui_text_line_t *l, const kui_text_style_t *style,
                        const text_out_t *o, int32_t pen, int32_t top)
{
    const char *const dots  = KUI_TEXT_DOTS;
    const size_t      n     = (sizeof KUI_TEXT_DOTS) - 1U;
    const size_t      end   = l->at + l->len;
    int32_t           x     = pen;
    size_t            i     = l->at;
    size_t            d     = 0U;
    size_t            m_at  = 0U;
    size_t            m_len = 0U;
    bool              two   = false;

    if ( NULL != o->mark )
    {
        two = kui_text_mark_span(l, style->mark_at, style->mark_len, &m_at, &m_len);
    }
    while ( i < end )
    {
        const size_t   p      = i;
        const uint32_t cp     = kui_text_utf8_next(text, end, &i);
        const bool     marked = two && (p >= m_at) && ((p - m_at) < m_len);

        x += glyph_go(o, style->face, cp, line_next_cp(text, l, i), x, top, marked);
    }
    while ( l->dots && (d < n) )
    {
        const uint32_t cp = kui_text_utf8_next(dots, n, &d);
        uint32_t       nx = TEXT_NO_CP;

        if ( d < n )
        {
            nx = (uint8_t)dots[d];
        }
        x += glyph_go(o, style->face, cp, nx, x, top, false);
    }
}

bool kui_text_prepare(void)
{
    static bool checked; /* kui_text_prepare() has run. */
    bool        every = true;

    if ( !checked )
    {
        for ( uint32_t f = 0U; f < (uint32_t)KUI_TEXT_FACE_COUNT; f++ )
        {
            s_plain[f] = font_plain(FACES[f]);
        }
        for ( uint32_t f = 0U; f < (uint32_t)KUI_TEXT_FACE_COUNT; f++ )
        {
            const kui_text_face_t next = kui_text_face_next((kui_text_face_t)f);

            if ( (uint32_t)KUI_TEXT_FACE_COUNT > (uint32_t)next )
            {
                s_plain[f] = s_plain[f] && s_plain[next];
            }
            if ( !s_plain[f] )
            {
                KLOG_E(TAG, "face %" PRIu32 " is not plain bitmaps; text in it is not written", f);
            }
        }
        checked = true;
    }
    for ( uint32_t f = 0U; f < (uint32_t)KUI_TEXT_FACE_COUNT; f++ )
    {
        if ( !s_plain[f] )
        {
            every = false;
        }
    }
    return every;
}

kode_status_t kui_text_measure(const char *text, size_t len, const kui_text_style_t *style, kui_text_box_t *out)
{
    kode_status_t  st = KODE_DENIED;
    kui_text_lay_t lay;

    if ( style_ok(style) && (NULL != out) )
    {
        kui_text_face_t face = style->face;

        st = kui_text_lay(text, len, style->width, style->lines, &text_adv, &face, &lay);
        if ( KODE_OK == st )
        {
            const lv_font_t *const font = FACES[face];
            const int32_t          lh   = lv_font_get_line_height(font);
            text_ink_t             k    = { 0, 0, 0, 0 };
            const text_out_t       o    = { &k, NULL, NULL };

            /* The advances count with the ink: a space is part of the text. */
            ink_take(&k, 0, 0, lay.w, (int32_t)lay.count * lh);
            for ( uint32_t n = 0U; n < lay.count; n++ )
            {
                const kui_text_line_t *const l = &lay.line[n];

                line_glyphs(text, l, style, &o, kui_text_line_x(l, lay.w, style->align), (int32_t)n * lh);
            }
            out->w        = lay.w;
            out->h        = (int32_t)lay.count * lh;
            out->baseline = font->line_height - font->base_line;
            out->ink_x    = k.x0;
            out->ink_y    = k.y0;
            out->ink_w    = k.x1 - k.x0;
            out->ink_h    = k.y1 - k.y0;
        }
    }
    return st;
}

kode_status_t kui_text_write(const char *text, size_t len, const kui_text_style_t *style,
                             const kui_text_box_t *box, uint8_t *ink, uint8_t *mark, uint32_t stride)
{
    kode_status_t st = KODE_DENIED;

    if ( style_ok(style) && (NULL != box) && (NULL != ink) )
    {
        if ( (0 <= box->ink_w) && (0 <= box->ink_h) && ((uint32_t)box->ink_w <= stride) )
        {
            st = KODE_OK;
        }
    }
    if ( (KODE_OK == st) && !s_plain[style->face] )
    {
        st = KODE_ERROR;
    }
    if ( KODE_OK == st )
    {
        kui_text_face_t face = style->face;
        kui_text_lay_t  lay;

        st = kui_text_lay(text, len, style->width, style->lines, &text_adv, &face, &lay);
        if ( KODE_OK == st )
        {
            const int32_t     lh = lv_font_get_line_height(FACES[face]);
            const text_mask_t ki = { ink, box->ink_w, box->ink_h, stride };
            const text_mask_t km = { mark, box->ink_w, box->ink_h, stride };
            text_out_t        o  = { NULL, &ki, NULL };

            if ( NULL != mark )
            {
                o.mark = &km;
            }
            for ( uint32_t n = 0U; n < lay.count; n++ )
            {
                const kui_text_line_t *const l = &lay.line[n];

                line_glyphs(text, l, style, &o, (-box->ink_x) + kui_text_line_x(l, box->w, style->align),
                          (-box->ink_y) + ((int32_t)n * lh));
            }
        }
    }
    return st;
}

int32_t kui_text_line_h(kui_text_face_t face)
{
    int32_t h = 0;

    if ( (uint32_t)KUI_TEXT_FACE_COUNT > (uint32_t)face )
    {
        h = lv_font_get_line_height(FACES[face]);
    }
    return h;
}

kode_status_t kui_text_glyph(const void *image, const uint8_t **a8, uint32_t *w, uint32_t *h, uint32_t *stride)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != image) && (NULL != a8) && (NULL != w) && (NULL != h) && (NULL != stride) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a kit glyph is an lv_image_dsc_t, handed on as an opaque pointer */
        const lv_image_dsc_t *const d = (const lv_image_dsc_t *)image;

        if ( ((uint32_t)d->header.cf == (uint32_t)LV_COLOR_FORMAT_A8) && (NULL != d->data) )
        {
            uint32_t s = (uint32_t)d->header.stride;

            if ( 0U == s )
            {
                /* A8 is one byte a pixel: rows with no stride of their own are as wide as the image. */
                s = (uint32_t)d->header.w;
            }
            *a8     = d->data;
            *w      = (uint32_t)d->header.w;
            *h      = (uint32_t)d->header.h;
            *stride = s;
            st      = KODE_OK;
        }
    }
    return st;
}
