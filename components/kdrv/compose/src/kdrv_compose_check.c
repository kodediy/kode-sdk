/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_compose_check.c
 * @brief Whether a pass fits its pictures, and what of it its clip leaves: pure arithmetic, run on the host.
 */
#include "kdrv_compose_check.h"

#include <stddef.h>
#include <string.h>

/** @brief One side of a landed block, as the cut sees it. */
typedef struct {
    uint32_t len;   /**< The source block's pixels along this side. */
    uint16_t s;     /**< Its scale, in sixteenths. */
    bool     back;  /**< The landed side runs along the source from its far end. */
    int32_t  at;    /**< Where the landed side starts in the destination. */
    int32_t  lo;    /**< The clip's first place along it. */
    int32_t  hi;    /**< One past the clip's last place. */
} cut_side_t;

/** @brief What of one side a cut keeps. */
typedef struct {
    uint32_t src;   /**< The first source pixel kept, from the block's own start. */
    uint32_t n;     /**< Source pixels kept. */
    uint32_t at;    /**< Where they land. */
    uint32_t w;     /**< Places they land on. */
} cut_kept_t;

uint32_t kdrv_compose_px_bytes(uint8_t fmt)
{
    static const uint32_t BYTES[KDRV_COMPOSE_FMTS] = {
        [KDRV_COMPOSE_FMT_RGB565]   = KDRV_COMPOSE_PX_BYTES,
        [KDRV_COMPOSE_FMT_RGBA8888] = KDRV_COMPOSE_PX32_BYTES,
        [KDRV_COMPOSE_FMT_A8]       = KDRV_COMPOSE_A8_BYTES,
        [KDRV_COMPOSE_FMT_ARGB8888] = KDRV_COMPOSE_PX32_BYTES,
    };
    uint32_t bytes = 0U;

    if ( KDRV_COMPOSE_FMTS > fmt )
    {
        bytes = BYTES[fmt];
    }
    return bytes;
}

/**
 * @brief Whether @p pic can be read: pixels, a format, a size within the limit, and room for them.
 * @param pic The picture.
 * @return true when it can.
 */
static bool pic_readable(const kdrv_compose_pic_t *pic)
{
    bool ok = false;

    if ( (NULL != pic) && (NULL != pic->px) && (0U != pic->w) && (0U != pic->h)
        && (KDRV_COMPOSE_SIDE_MAX >= pic->w) && (KDRV_COMPOSE_SIDE_MAX >= pic->h)
        && (0U != kdrv_compose_px_bytes(pic->fmt)) )
    {
        /* In 64 bits: the two sides and the pixel's bytes can pass 32. */
        uint64_t const need = (uint64_t)pic->w * (uint64_t)pic->h
                              * (uint64_t)kdrv_compose_px_bytes(pic->fmt);

        ok = (need <= (uint64_t)pic->bytes);
    }
    return ok;
}

/**
 * @brief Whether @p pic can be written: readable, in a format a pass writes, and whole cache lines.
 * @param pic The picture.
 * @return true when it can.
 */
static bool pic_writable(const kdrv_compose_pic_t *pic)
{
    bool ok = pic_readable(pic);

    if ( ok )
    {
        /* cppcheck-suppress misra-c2012-11.4 ; the address is judged, never used: a cache line's multiple or not */
        uintptr_t const at = (uintptr_t)pic->px;

        ok = ((KDRV_COMPOSE_FMT_RGB565 == pic->fmt) || (KDRV_COMPOSE_FMT_ARGB8888 == pic->fmt))
             && (0U == (at % KDRV_COMPOSE_ALIGN)) && (0U == (pic->bytes % KDRV_COMPOSE_ALIGN));
    }
    return ok;
}

/**
 * @brief Whether two pictures share a byte of their allocations.
 * @param a A picture with pixels.
 * @param b Another.
 * @return true when their byte ranges meet.
 */
static bool pics_share(const kdrv_compose_pic_t *a, const kdrv_compose_pic_t *b)
{
    /* cppcheck-suppress misra-c2012-11.4 ; the addresses are compared, never used */
    uint64_t const a0 = (uint64_t)(uintptr_t)a->px;
    /* cppcheck-suppress misra-c2012-11.4 ; likewise */
    uint64_t const b0 = (uint64_t)(uintptr_t)b->px;
    uint64_t const a1 = a0 + (uint64_t)a->bytes;
    uint64_t const b1 = b0 + (uint64_t)b->bytes;

    return (a0 < b1) && (b0 < a1);
}

/**
 * @brief Whether a block of @p w by @p h at @p x, @p y lies inside @p pic.
 * @param pic The picture, readable.
 * @param x   First column.
 * @param y   First row.
 * @param w   Columns.
 * @param h   Rows.
 * @return true when it is not empty and fits.
 */
static bool block_fits(const kdrv_compose_pic_t *pic, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    return (0U != w) && (0U != h) && (x < pic->w) && (y < pic->h)
        && (w <= ((uint32_t)pic->w - x)) && (h <= ((uint32_t)pic->h - y));
}

/**
 * @brief Whether a scale is one the accelerator takes.
 * @param sixteenths The scale.
 * @return true inside KDRV_COMPOSE_SCALE_MIN..KDRV_COMPOSE_SCALE_MAX.
 */
static bool scale_valid(uint16_t sixteenths)
{
    return (KDRV_COMPOSE_SCALE_MIN <= sixteenths) && (KDRV_COMPOSE_SCALE_MAX >= sixteenths);
}

void kdrv_compose_landed(const kdrv_compose_rect_t *from, uint16_t sx, uint16_t sy, uint8_t turns,
                         uint32_t *w, uint32_t *h)
{
    uint32_t const across = kdrv_compose_scaled(from->w, sx);
    uint32_t const down   = kdrv_compose_scaled(from->h, sy);

    if ( 0U == (turns % 2U) )
    {
        *w = across;
        *h = down;
    }
    else
    {
        *w = down;
        *h = across;
    }
}

/**
 * @brief Whether a pass's turn and flags are ones its kind takes.
 * @param pass The pass.
 * @return true when they are: a copy's within range, none on a fill or a blend.
 */
static bool pass_turn_valid(const kdrv_compose_pass_t *pass)
{
    bool ok;

    if ( KDRV_COMPOSE_PASS_COPY == pass->kind )
    {
        ok = (KDRV_COMPOSE_TURNS > pass->turns)
             && (0U == ((uint32_t)pass->flags & ~(uint32_t)KDRV_COMPOSE_FLAGS));
    }
    else
    {
        ok = (0U == pass->turns) && (0U == pass->flags);
    }
    return ok;
}

/**
 * @brief The source a pass reads, and why it cannot be read.
 * @param pass  The pass, a copy or a blend.
 * @param glass The frame on the glass, or NULL.
 * @param src   Receives the picture read.
 * @return KDRV_COMPOSE_WHY_NONE, _GLASS, _SRC or _FORMAT.
 */
static kdrv_compose_why_t source_of(const kdrv_compose_pass_t *pass, const kdrv_compose_pic_t *glass,
                                    const kdrv_compose_pic_t **src)
{
    kdrv_compose_why_t why = KDRV_COMPOSE_WHY_NONE;

    *src = &pass->src;
    if ( 0U != (pass->flags & KDRV_COMPOSE_GLASS) )
    {
        *src = glass;
    }
    if ( NULL == *src )
    {
        why = KDRV_COMPOSE_WHY_GLASS;
    }
    else if ( !pic_readable(*src) )
    {
        why = KDRV_COMPOSE_WHY_SRC;
    }
    else if ( (KDRV_COMPOSE_PASS_COPY == pass->kind) && (KDRV_COMPOSE_FMT_A8 == (*src)->fmt) )
    {
        /* The scaler reads no mask; a blend reads every format. */
        why = KDRV_COMPOSE_WHY_FORMAT;
    }
    else
    {
        /* readable */
    }
    return why;
}

/**
 * @brief Why a pass that reads a picture cannot run: its source, its block and its scale.
 * @param dst   The destination, writable.
 * @param pass  The pass, a copy or a blend.
 * @param glass The frame on the glass, or NULL.
 * @return KDRV_COMPOSE_WHY_NONE, or the first reason.
 */
static kdrv_compose_why_t read_why(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                                   const kdrv_compose_pic_t *glass)
{
    const kdrv_compose_pic_t *src = NULL;
    kdrv_compose_why_t        why = source_of(pass, glass, &src);

    if ( KDRV_COMPOSE_WHY_NONE != why )
    {
        /* said */
    }
    else if ( (dst->px == src->px) || pics_share(dst, src) )
    {
        why = KDRV_COMPOSE_WHY_SAME;
    }
    else if ( !block_fits(src, pass->from.x, pass->from.y, pass->from.w, pass->from.h) )
    {
        why = KDRV_COMPOSE_WHY_BOX;
    }
    else if ( (KDRV_COMPOSE_PASS_COPY == pass->kind)
             && (!scale_valid(pass->sx) || !scale_valid(pass->sy)) )
    {
        why = KDRV_COMPOSE_WHY_SCALE;
    }
    else
    {
        /* it may read */
    }
    return why;
}

/**
 * @brief Why a pass cannot write a picture known to be writable.
 * @param dst   The picture it writes, writable.
 * @param pass  The pass, of a kind there is.
 * @param glass The frame on the glass, or NULL.
 * @return KDRV_COMPOSE_WHY_NONE, or the first reason.
 */
static kdrv_compose_why_t pass_why(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                                   const kdrv_compose_pic_t *glass)
{
    kdrv_compose_why_t w = KDRV_COMPOSE_WHY_NONE;

    if ( !pass_turn_valid(pass) )
    {
        w = KDRV_COMPOSE_WHY_TURN;
    }
    else if ( KDRV_COMPOSE_PASS_FILL == pass->kind )
    {
        if ( (0U == pass->from.w) || (0U == pass->from.h) )
        {
            w = KDRV_COMPOSE_WHY_BOX;
        }
    }
    else
    {
        w = read_why(dst, pass, glass);
    }

    if ( (KDRV_COMPOSE_WHY_NONE == w)
        && !block_fits(dst, pass->clip.x, pass->clip.y, pass->clip.w, pass->clip.h) )
    {
        w = KDRV_COMPOSE_WHY_CLIP;
    }
    return w;
}

/**
 * @brief The answer a reason makes.
 * @param why The reason.
 * @return KODE_OK for none, KODE_NO_RESOURCES for no frame on the glass, else KODE_DENIED.
 */
static kode_status_t rc_of(kdrv_compose_why_t why)
{
    kode_status_t rc = KODE_DENIED;

    if ( KDRV_COMPOSE_WHY_NONE == why )
    {
        rc = KODE_OK;
    }
    else if ( KDRV_COMPOSE_WHY_GLASS == why )
    {
        rc = KODE_NO_RESOURCES;
    }
    else
    {
        /* refused */
    }
    return rc;
}

kode_status_t kdrv_compose_pass_check(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                                      const kdrv_compose_pic_t *glass, kdrv_compose_why_t *why)
{
    kdrv_compose_why_t w = KDRV_COMPOSE_WHY_NONE;

    if ( (NULL == pass) || (KDRV_COMPOSE_PASS_KINDS <= pass->kind) )
    {
        w = KDRV_COMPOSE_WHY_KIND;
    }
    else if ( !pic_writable(dst) )
    {
        w = KDRV_COMPOSE_WHY_DST;
    }
    else
    {
        w = pass_why(dst, pass, glass);
    }
    if ( NULL != why )
    {
        *why = w;
    }
    return rc_of(w);
}

/**
 * @brief Whether a frame's scratch pictures can be written, each apart from the rest.
 * @param frame The frame, its count of scratch pictures within the limit.
 * @param dst   Its destination, writable.
 * @param glass The frame on the glass, or NULL.
 * @return true when every one is writable and shares no byte with @p dst,
 *         @p glass or another.
 */
static bool scratches_sound(const kdrv_compose_frame_t *frame, const kdrv_compose_pic_t *dst,
                            const kdrv_compose_pic_t *glass)
{
    bool ok = true;

    for ( uint32_t i = 0U; (i < (uint32_t)frame->scratches) && ok; i++ )
    {
        const kdrv_compose_pic_t *const one = &frame->scratch[i];

        ok = pic_writable(one) && !pics_share(one, dst);
        if ( ok && (NULL != glass) && (NULL != glass->px) )
        {
            ok = !pics_share(one, glass);
        }
        for ( uint32_t j = 0U; (j < i) && ok; j++ )
        {
            ok = !pics_share(one, &frame->scratch[j]);
        }
    }
    return ok;
}

const kdrv_compose_pic_t *kdrv_compose_pass_into(const kdrv_compose_frame_t *frame,
                                                 const kdrv_compose_pic_t *dst,
                                                 const kdrv_compose_pass_t *pass)
{
    const kdrv_compose_pic_t *into = NULL;

    if ( KDRV_COMPOSE_INTO_DST == pass->into )
    {
        into = dst;
    }
    else if ( pass->into <= frame->scratches )
    {
        into = &frame->scratch[pass->into - 1U];
    }
    else
    {
        /* names no picture */
    }
    return into;
}

kode_status_t kdrv_compose_frame_check(const kdrv_compose_frame_t *frame,
                                       const kdrv_compose_pic_t *dst,
                                       const kdrv_compose_pic_t *glass, uint16_t *bad,
                                       kdrv_compose_why_t *why)
{
    kdrv_compose_why_t w  = KDRV_COMPOSE_WHY_NONE;
    uint16_t           at = (uint16_t)KDRV_COMPOSE_NO_PASS;

    if ( (NULL == frame) || (NULL == dst) || (KDRV_COMPOSE_TO_BACK < frame->to) )
    {
        w = KDRV_COMPOSE_WHY_DST;
    }
    else if ( KDRV_COMPOSE_FRAME_MAX < frame->count )
    {
        w = KDRV_COMPOSE_WHY_COUNT;
    }
    else if ( frame->flip && (KDRV_COMPOSE_TO_BACK != frame->to) )
    {
        w = KDRV_COMPOSE_WHY_FLIP;
    }
    else if ( !pic_writable(dst) )
    {
        w = KDRV_COMPOSE_WHY_DST;
    }
    else if ( (KDRV_COMPOSE_SCRATCH_MAX < frame->scratches) || !scratches_sound(frame, dst, glass) )
    {
        w = KDRV_COMPOSE_WHY_SCRATCH;
    }
    else
    {
        /* Each picture is sound: each pass is judged against the one it writes. */
        for ( uint16_t i = 0U; (i < frame->count) && (KDRV_COMPOSE_WHY_NONE == w); i++ )
        {
            const kdrv_compose_pass_t *const pass = &frame->pass[i];
            const kdrv_compose_pic_t *const  into = kdrv_compose_pass_into(frame, dst, pass);

            if ( KDRV_COMPOSE_PASS_KINDS <= pass->kind )
            {
                w = KDRV_COMPOSE_WHY_KIND;
            }
            else if ( NULL == into )
            {
                w = KDRV_COMPOSE_WHY_DST;
            }
            else
            {
                w = pass_why(into, pass, glass);
            }
            if ( KDRV_COMPOSE_WHY_NONE != w )
            {
                at = i;
            }
        }
    }
    if ( NULL != bad )
    {
        *bad = at;
    }
    if ( NULL != why )
    {
        *why = w;
    }
    return rc_of(w);
}

bool kdrv_compose_pass_whole(kdrv_compose_pass_t *pass)
{
    uint32_t w = pass->from.w;
    uint32_t h = pass->from.h;
    bool     ok;

    if ( KDRV_COMPOSE_PASS_COPY == pass->kind )
    {
        kdrv_compose_landed(&pass->from, pass->sx, pass->sy, pass->turns, &w, &h);
    }
    ok = (0 <= pass->x) && (0 <= pass->y) && (0U != w) && (0U != h)
         && (UINT16_MAX >= w) && (UINT16_MAX >= h);
    if ( ok )
    {
        pass->clip.x = (uint16_t)pass->x;
        pass->clip.y = (uint16_t)pass->y;
        pass->clip.w = (uint16_t)w;
        pass->clip.h = (uint16_t)h;
    }
    else
    {
        (void)memset(&pass->clip, 0, sizeof(pass->clip));
    }
    return ok;
}

bool kdrv_compose_pass_make(kdrv_compose_pass_t *pass, uint8_t kind, uint16_t x, uint16_t y,
                            const kdrv_compose_pic_t *src, const kdrv_compose_rect_t *from)
{
    bool const ok = (NULL != from) && (KDRV_COMPOSE_SIDE_MAX >= x) && (KDRV_COMPOSE_SIDE_MAX >= y);

    (void)memset(pass, 0, sizeof(*pass));
    if ( ok )
    {
        pass->kind = kind;
        pass->x    = (int16_t)x;
        pass->y    = (int16_t)y;
        pass->from = *from;
        pass->sx   = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
        pass->sy   = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
        pass->opa  = (uint8_t)KDRV_COMPOSE_OPA_MAX;
        if ( NULL != src )
        {
            pass->src = *src;
        }
    }
    return ok;
}

/**
 * @brief Cut one side of a landed block to its clip.
 *
 * Along the landed side, place u of the block is source pixel u * 16 / s,
 * counted from the source's far end when @c back. The first source pixel
 * kept is the first whose start lands inside the clip, the last the last
 * whose end does, so nothing lands past the clip.
 *
 * @param side The side.
 * @param kept Receives what is kept.
 * @return false when nothing lands.
 */
static bool cut_side(cut_side_t const *side, cut_kept_t *kept)
{
    int64_t const s     = (int64_t)side->s;
    int64_t const one   = (int64_t)KDRV_COMPOSE_SCALE_ONE;
    int64_t const whole = (int64_t)kdrv_compose_scaled(side->len, side->s);
    int64_t const start = (int64_t)side->at;
    int64_t       u0    = (int64_t)side->lo - start;
    int64_t       u1    = (int64_t)side->hi - start;
    bool          ok    = false;

    if ( u0 < 0 )
    {
        u0 = 0;
    }
    if ( u1 > whole )
    {
        u1 = whole;
    }
    if ( u0 < u1 )
    {
        /* The first pixel whose start lands at u0 or after; the last whose
         * end lands at u1 or before, or the block's last when it reaches it. */
        int64_t const a = ((u0 * one) + s - 1) / s;
        int64_t       b = (int64_t)side->len;

        if ( u1 < whole )
        {
            b = (u1 * one) / s;
        }
        if ( b > a )
        {
            int64_t const off  = (a * s) / one;
            int64_t const n    = b - a;
            int64_t const land = (n * s) / one;
            int64_t const at   = start + off;
            int64_t const tail = (int64_t)side->len - b;

            if ( land > 0 )
            {
                if ( side->back )
                {
                    kept->src = (uint32_t)tail;
                }
                else
                {
                    kept->src = (uint32_t)a;
                }
                kept->n  = (uint32_t)n;
                kept->at = (uint32_t)at;
                kept->w  = (uint32_t)land;
                ok       = true;
            }
        }
    }
    return ok;
}

/**
 * @brief The two landed sides of a pass, as the cut takes them.
 * @param pass   The pass.
 * @param across Receives the landed width's side.
 * @param down   Receives the landed height's side.
 * @return true when the landed width is the source's height: an odd turn.
 */
static bool cut_sides(const kdrv_compose_pass_t *pass, cut_side_t *across, cut_side_t *down)
{
    /* Whether each landed side runs from the source's far end, by quarter
     * turns counter-clockwise, before the mirror: a turn lands the source's
     * top row as the left column, read upwards. */
    static const bool BACK_X[KDRV_COMPOSE_TURNS] = { false, false, true, true };
    static const bool BACK_Y[KDRV_COMPOSE_TURNS] = { false, true, true, false };
    bool odd = false;

    across->len  = pass->from.w;
    across->s    = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    across->back = false;
    down->len    = pass->from.h;
    down->s      = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    down->back   = false;
    if ( KDRV_COMPOSE_PASS_COPY == pass->kind )
    {
        uint32_t const t       = (uint32_t)pass->turns % KDRV_COMPOSE_TURNS;
        bool const     mirr_x  = (0U != (pass->flags & KDRV_COMPOSE_MIRROR_X));
        bool const     mirr_y  = (0U != (pass->flags & KDRV_COMPOSE_MIRROR_Y));

        odd          = (0U != (t % 2U));
        across->back = (BACK_X[t] != mirr_x);
        down->back   = (BACK_Y[t] != mirr_y);
        across->s    = pass->sx;
        down->s      = pass->sy;
        if ( odd )
        {
            across->len = pass->from.h;
            across->s   = pass->sy;
            down->len   = pass->from.w;
            down->s     = pass->sx;
        }
    }
    across->at = pass->x;
    across->lo = (int32_t)pass->clip.x;
    across->hi = (int32_t)pass->clip.x + (int32_t)pass->clip.w;
    down->at   = pass->y;
    down->lo   = (int32_t)pass->clip.y;
    down->hi   = (int32_t)pass->clip.y + (int32_t)pass->clip.h;
    return odd;
}

bool kdrv_compose_cut(const kdrv_compose_pass_t *pass, kdrv_compose_cut_t *out)
{
    cut_side_t across;
    cut_side_t down;
    cut_kept_t kx  = { 0U, 0U, 0U, 0U };
    cut_kept_t ky  = { 0U, 0U, 0U, 0U };
    bool const odd = cut_sides(pass, &across, &down);
    bool const ok  = (0U != across.s) && (0U != down.s) && cut_side(&across, &kx)
                     && cut_side(&down, &ky);

    if ( ok )
    {
        out->x = (uint16_t)kx.at;
        out->y = (uint16_t)ky.at;
        out->w = (uint16_t)kx.w;
        out->h = (uint16_t)ky.w;
        if ( odd )
        {
            /* Back to the source's own sides. */
            out->from.x = (uint16_t)((uint32_t)pass->from.x + ky.src);
            out->from.w = (uint16_t)ky.n;
            out->from.y = (uint16_t)((uint32_t)pass->from.y + kx.src);
            out->from.h = (uint16_t)kx.n;
        }
        else
        {
            out->from.x = (uint16_t)((uint32_t)pass->from.x + kx.src);
            out->from.w = (uint16_t)kx.n;
            out->from.y = (uint16_t)((uint32_t)pass->from.y + ky.src);
            out->from.h = (uint16_t)ky.n;
        }
    }
    return ok;
}
