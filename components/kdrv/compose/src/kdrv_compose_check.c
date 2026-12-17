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

/* Whether each landed side runs from the source's far end, by quarter turns
 * counter-clockwise, before the mirror: a turn lands the source's top row as
 * the left column, read upwards. */
static const bool s_back_x[KDRV_COMPOSE_TURNS] = { false, false, true, true };  /**< The landed width's. */
static const bool s_back_y[KDRV_COMPOSE_TURNS] = { false, true, true, false };  /**< The landed height's. */

uint32_t kdrv_compose_px_bytes(uint8_t fmt)
{
    static const uint32_t BYTES[KDRV_COMPOSE_FMTS] = {
        [KDRV_COMPOSE_FMT_RGB565]   = KDRV_COMPOSE_PX_BYTES,
        [KDRV_COMPOSE_FMT_BGRA8888] = KDRV_COMPOSE_PX32_BYTES,
        [KDRV_COMPOSE_FMT_A8]       = KDRV_COMPOSE_A8_BYTES,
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

        ok = ((KDRV_COMPOSE_FMT_RGB565 == pic->fmt) || (KDRV_COMPOSE_FMT_BGRA8888 == pic->fmt))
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
        across->back = (s_back_x[t] != mirr_x);
        down->back   = (s_back_y[t] != mirr_y);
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

#define COMPOSE_BITS_PER_BYTE  8U   /**< Bits in a byte. */
#define COMPOSE_NARROW_BITS    16U  /**< Past this many bits a pixel the scaler's unit is narrower. */

/** @brief One source side a copy may be cut along, and where its search starts. */
typedef struct {
    bool     width;  /**< The side is the source's width; else its height. */
    uint32_t len;    /**< Its source pixels. */
    uint16_t s;      /**< Its scale, in sixteenths. */
    bool     back;   /**< Its pixels land from the source's far end. */
    uint32_t first;  /**< The strip of its last source pixels tried first. */
} piece_side_t;

#define PIECE_WAYS  2U  /**< Strips are looked for from the first try, then all; overlaps seamless, then not. */

/** @brief Where a side is cut, in the order it lands. */
typedef struct {
    uint32_t n_first;  /**< The first piece's source pixels. */
    uint32_t from;     /**< The source pixel the second starts on: n_first, or fewer to overlap. */
} piece_split_t;

/**
 * @brief What a side leaves for its last unit: the remainder, or a whole unit for none.
 * @param n    The side's length.
 * @param unit The unit's.
 * @return 1 to @p unit.
 */
static uint32_t unit_left(uint32_t n, uint32_t unit)
{
    uint32_t left = n % unit;

    if ( 0U == left )
    {
        left = unit;
    }
    return left;
}

/**
 * @brief A scaler unit's output columns for an output format.
 * @param fmt A KDRV_COMPOSE_FMT_*.
 * @return KDRV_COMPOSE_UNIT_W32 past 16 bits a pixel, else KDRV_COMPOSE_UNIT_W16.
 */
static uint32_t unit_cols(uint8_t fmt)
{
    uint32_t cols = KDRV_COMPOSE_UNIT_W16;

    if ( COMPOSE_NARROW_BITS < (kdrv_compose_px_bytes(fmt) * COMPOSE_BITS_PER_BYTE) )
    {
        cols = KDRV_COMPOSE_UNIT_W32;
    }
    return cols;
}

bool kdrv_compose_unended(uint32_t w, uint32_t h, uint16_t sx, uint16_t sy, uint8_t fmt,
                          uint32_t mb_rows)
{
    uint32_t const bits  = kdrv_compose_px_bytes(fmt) * COMPOSE_BITS_PER_BYTE;
    uint32_t const cols  = unit_cols(fmt);
    bool           never = false;

    if ( 0U != mb_rows )
    {
        uint32_t const w_out  = kdrv_compose_scaled(w, sx);
        uint32_t const h_left = kdrv_compose_scaled(unit_left(h, mb_rows), sy);
        bool const     units  = (w_out > cols) || (h > mb_rows);

        never = units && ((unit_left(w_out, cols) * h_left * bits) == KDRV_COMPOSE_FIFO_BITS);
    }
    return never;
}

/**
 * @brief The side of a cut copy along @p width or its height, as a cut in two takes it.
 * @param pass    The pass.
 * @param cut     Its cut.
 * @param fmt     The output's format.
 * @param mb_rows The macro block's rows.
 * @param width   true for the source's width.
 * @param side    Filled in.
 */
static void piece_side(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut, uint8_t fmt,
                       uint32_t mb_rows, bool width, piece_side_t *side)
{
    uint32_t const t       = (uint32_t)pass->turns % KDRV_COMPOSE_TURNS;
    bool const     odd     = (0U != (t % 2U));
    bool const     along_x = (width != odd);
    bool const     mirr_x  = (0U != (pass->flags & KDRV_COMPOSE_MIRROR_X));
    bool const     mirr_y  = (0U != (pass->flags & KDRV_COMPOSE_MIRROR_Y));

    side->width = width;
    side->back  = (s_back_y[t] != mirr_y);
    if ( along_x )
    {
        side->back = (s_back_x[t] != mirr_x);
    }
    side->first = 1U;
    if ( width )
    {
        side->len = cut->from.w;
        side->s   = pass->sx;
        if ( 0U != pass->sx )
        {
            /* Source columns that land as the last unit's columns and one more. */
            uint32_t const need = unit_left(kdrv_compose_scaled(cut->from.w, pass->sx), unit_cols(fmt)) + 1U;

            side->first = ((need * KDRV_COMPOSE_SCALE_ONE) + (uint32_t)pass->sx - 1U) / (uint32_t)pass->sx;
        }
    }
    else
    {
        side->len   = cut->from.h;
        side->s     = pass->sy;
        side->first = unit_left(cut->from.h, mb_rows) + 1U;
    }
}

/**
 * @brief Whether a copy cut in two along a side leaves two pieces the accelerator ends.
 *
 * In the order the side lands: the first piece is the first @p n_first source
 * pixels, the second those from @p from on, landing so that it ends where the
 * whole ends. Seamless, the second starts on a source pixel that lands on a
 * whole output pixel, @p from times the scale a multiple of 16: the scaler
 * starts it on the pixel the whole would, so it lands where its pixels land
 * in the whole. Otherwise its pixels are sampled from its own start, less
 * than one output pixel from where the whole samples them. The first piece
 * reaches the second's start; where they overlap, the second writes last.
 *
 * @param side    The side.
 * @param n_first The first piece's source pixels, 1 to the side's less one.
 * @param from    Where the second starts, 1 to @p n_first.
 * @param cut     The copy's cut.
 * @param sx      Its scale across.
 * @param sy      Down.
 * @param fmt     The output's format.
 * @param mb_rows  The macro block's rows.
 * @param seamless Only a seamless cut fits.
 * @return true when it does.
 */
static bool split_fits(const piece_side_t *side, uint32_t n_first, uint32_t from,
                       const kdrv_compose_cut_t *cut, uint16_t sx, uint16_t sy, uint8_t fmt,
                       uint32_t mb_rows, bool seamless)
{
    uint32_t const n_second = side->len - from;
    uint32_t const lands    = kdrv_compose_scaled(n_first, side->s);
    uint32_t const lands2   = kdrv_compose_scaled(n_second, side->s);
    bool const     aligned  = (0U == ((from * (uint32_t)side->s) % KDRV_COMPOSE_SCALE_ONE));
    bool           fits     = false;

    if ( (aligned || (!seamless)) && (0U != lands) && (0U != lands2)
        && ((kdrv_compose_scaled(side->len, side->s) - lands2) <= lands) )
    {
        if ( side->width )
        {
            fits = (!kdrv_compose_unended(n_first, cut->from.h, sx, sy, fmt, mb_rows))
                   && (!kdrv_compose_unended(n_second, cut->from.h, sx, sy, fmt, mb_rows));
        }
        else
        {
            fits = (!kdrv_compose_unended(cut->from.w, n_first, sx, sy, fmt, mb_rows))
                   && (!kdrv_compose_unended(cut->from.w, n_second, sx, sy, fmt, mb_rows));
        }
    }
    return fits;
}

/**
 * @brief The strip a side is cut at with no overlap: of its last source pixels, the first
 *        that fits from the side's first try on, and with @p wrap from 1 after.
 * @param side    The side, 2 source pixels or more.
 * @param cut     The copy's cut.
 * @param sx      Its scale across.
 * @param sy      Down.
 * @param fmt     The output's format.
 * @param mb_rows The macro block's rows.
 * @param wrap    Try the strips under the first try too.
 * @param split   Receives the first piece's source pixels, in landing order, and where the
 *                second starts.
 * @return true when one fits.
 */
static bool strip_find(const piece_side_t *side, const kdrv_compose_cut_t *cut, uint16_t sx,
                       uint16_t sy, uint8_t fmt, uint32_t mb_rows, bool wrap, piece_split_t *split)
{
    uint32_t const span  = side->len - 1U;
    uint32_t       tries = 0U;
    bool           found = false;

    if ( wrap )
    {
        tries = span;
    }
    else if ( side->first <= span )
    {
        tries = (span - side->first) + 1U;
    }
    else
    {
        /* No strip as wide as the first try: none without wrapping. */
    }
    for ( uint32_t i = 0U; (i < tries) && (!found); i++ )
    {
        uint32_t const n_strip = (((side->first - 1U) + i) % span) + 1U;
        uint32_t       n_first = side->len - n_strip;

        if ( side->back )
        {
            /* The strip of the last source pixels lands first. */
            n_first = n_strip;
        }
        if ( split_fits(side, n_first, n_first, cut, sx, sy, fmt, mb_rows, true) )
        {
            split->n_first = n_first;
            split->from    = n_first;
            found          = true;
        }
    }
    return found;
}

/**
 * @brief Two pieces of a side that may overlap: the longest first piece, then the latest
 *        start of the second, that fit.
 * @param side    The side, 2 source pixels or more.
 * @param cut     The copy's cut.
 * @param sx      Its scale across.
 * @param sy      Down.
 * @param fmt     The output's format.
 * @param mb_rows  The macro block's rows.
 * @param seamless Only a seamless cut fits.
 * @param split    Receives the split.
 * @return true when one fits.
 */
static bool overlap_find(const piece_side_t *side, const kdrv_compose_cut_t *cut, uint16_t sx,
                         uint16_t sy, uint8_t fmt, uint32_t mb_rows, bool seamless,
                         piece_split_t *split)
{
    bool found = false;

    for ( uint32_t n_first = side->len - 1U; (0U < n_first) && (!found); n_first-- )
    {
        for ( uint32_t from = n_first; (0U < from) && (!found); from-- )
        {
            if ( split_fits(side, n_first, from, cut, sx, sy, fmt, mb_rows, seamless) )
            {
                split->n_first = n_first;
                split->from    = from;
                found          = true;
            }
        }
    }
    return found;
}

/**
 * @brief Cut a copy in two along a side, the one landing first run first and the second
 *        ending where the whole ends.
 * @param pass  The pass.
 * @param cut   Its cut.
 * @param side  The side.
 * @param split Where: the first piece's source pixels in landing order, and the second's start.
 * @param piece Receives the two pieces.
 */
static void pieces_make(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                        const piece_side_t *side, const piece_split_t *split,
                        kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES])
{
    bool const     odd      = (0U != (((uint32_t)pass->turns % KDRV_COMPOSE_TURNS) % 2U));
    bool const     along_x  = (side->width != odd);
    uint32_t const n_second = side->len - split->from;
    uint32_t const off      = kdrv_compose_scaled(side->len, side->s) - kdrv_compose_scaled(n_second, side->s);
    uint32_t       src0     = 0U;  /* the first piece's first source pixel, from the block's start */
    uint32_t       src1     = split->from;

    if ( side->back )
    {
        /* Landing from the far end: the first piece is the source's last pixels. */
        src0 = side->len - split->n_first;
        src1 = 0U;
    }
    piece[0] = *cut;
    piece[1] = *cut;
    if ( side->width )
    {
        piece[0].from.x = (uint16_t)((uint32_t)cut->from.x + src0);
        piece[0].from.w = (uint16_t)split->n_first;
        piece[1].from.x = (uint16_t)((uint32_t)cut->from.x + src1);
        piece[1].from.w = (uint16_t)n_second;
    }
    else
    {
        piece[0].from.y = (uint16_t)((uint32_t)cut->from.y + src0);
        piece[0].from.h = (uint16_t)split->n_first;
        piece[1].from.y = (uint16_t)((uint32_t)cut->from.y + src1);
        piece[1].from.h = (uint16_t)n_second;
    }
    if ( along_x )
    {
        piece[0].w = (uint16_t)kdrv_compose_scaled(split->n_first, side->s);
        piece[1].x = (uint16_t)((uint32_t)cut->x + off);
        piece[1].w = (uint16_t)kdrv_compose_scaled(n_second, side->s);
    }
    else
    {
        piece[0].h = (uint16_t)kdrv_compose_scaled(split->n_first, side->s);
        piece[1].y = (uint16_t)((uint32_t)cut->y + off);
        piece[1].h = (uint16_t)kdrv_compose_scaled(n_second, side->s);
    }
}

uint32_t kdrv_compose_pieces(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                             uint8_t fmt, uint32_t mb_rows,
                             kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES])
{
    uint32_t count = 1U;

    piece[0] = *cut;
    if ( kdrv_compose_unended(cut->from.w, cut->from.h, pass->sx, pass->sy, fmt, mb_rows) )
    {
        piece_side_t  across;
        piece_side_t  down;
        piece_split_t split = { 0U, 0U };
        bool          found = false;
        bool          width = true;

        piece_side(pass, cut, fmt, mb_rows, true, &across);
        piece_side(pass, cut, fmt, mb_rows, false, &down);
        for ( uint32_t way = 0U; (way < PIECE_WAYS) && (!found); way++ )
        {
            /* The strips from the first try on, then every strip. */
            bool const wrap = (0U != way);

            if ( 1U < across.len )
            {
                found = strip_find(&across, cut, pass->sx, pass->sy, fmt, mb_rows, wrap, &split);
                width = true;
            }
            if ( (!found) && (1U < down.len) )
            {
                found = strip_find(&down, cut, pass->sx, pass->sy, fmt, mb_rows, wrap, &split);
                width = false;
            }
        }
        for ( uint32_t way = 0U; (way < PIECE_WAYS) && (!found); way++ )
        {
            /* Seamless first, then with the second piece's grid moved by under an output pixel. */
            bool const seamless = (0U == way);

            if ( 1U < across.len )
            {
                found = overlap_find(&across, cut, pass->sx, pass->sy, fmt, mb_rows, seamless, &split);
                width = true;
            }
            if ( (!found) && (1U < down.len) )
            {
                found = overlap_find(&down, cut, pass->sx, pass->sy, fmt, mb_rows, seamless, &split);
                width = false;
            }
        }
        count = 0U;
        if ( found )
        {
            if ( width )
            {
                pieces_make(pass, cut, &across, &split, piece);
            }
            else
            {
                pieces_make(pass, cut, &down, &split, piece);
            }
            count = KDRV_COMPOSE_PIECES;
        }
    }
    return count;
}
