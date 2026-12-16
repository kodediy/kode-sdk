/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage_frame.c
 * @brief A stage's frame as accelerator passes: the passes, the nodes'
 *        blocks drawn for them, and the frame round them.
 *
 * A frame is built in one walk of the stage (kstage_item_next()), whose
 * boxes the passes take as they are: a texture drawn plain reads the walk's
 * @c from onto its @c clip, a block holds exactly the @c clip, a copy reads
 * the walk's @c from. Only a copy's landing is the accelerator's own - a
 * scale in whole sixteenths, cut in whole source pixels - so a copy into the
 * scratch picture is cut by kdrv_compose_cut(), and its blend reads what the
 * copy wrote of the walk's @c clip, never more. The scratch picture's size
 * is known only at the walk's end: the blends that read it are noted by
 * index and given it once it is held. The background's fill is cut at the
 * walk's end too, to the rows nothing drawn after it covers whole.
 */
#include "kode_stage.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "kdrv_compose.h"
#include "kode_log.h"
#include "kode_stage_int.h"
#include "kstage_fit.h"
#include "kstage_item.h"
#include "kstage_px.h"

#define OPAQUE_ARGB    0xFF000000U /**< A fill's alpha: whole. */
#define RGB_MASK       0x00FFFFFFU /**< The 0xRRGGBB of a colour. */
#define FX_ROUND       0.5f        /**< Added before a floor: rounds a 16.16 conversion to nearest. */
#define RADIUS_OF_SIDE 0.5f        /**< A circle's radius on an axis, and its centre's place, as a part of its box's side. */
#define SNAP_PIXELS    2U          /**< Scaled pixels past a view's far edge a widened view reaches. */
#define SCRATCH_SPLIT  2U          /**< Parts a landed side too long for one scratch view is drawn in. */
#define ROOM_SIDES     4U          /**< The glass round a smaller stage's picture: above, below, left, right. */
#define LEND_BITS      8U          /**< Passes noted in one byte of a frame's lend marks. */
#define LEND_BYTES     (((KDRV_COMPOSE_FRAME_MAX + LEND_BITS) - 1U) / LEND_BITS) /**< Bytes of the lend marks. */

#define COVER_MAX      32U         /**< Landings a part notes as covering what is under them; past these, none. */
#define COVER_EDGES    ((2U * COVER_MAX) + 2U) /**< Row edges of the covers and of the background's fill. */
#define FILL_RUNS_MAX  4U          /**< Fills the background's is cut into at most; the rest joins the last. */

#define COPY_AND_BLEND 2U          /**< Passes of a part drawn through the scratch picture: a copy, then a blend. */
#define RRECT_RUNS     2U          /**< A rounded rectangle's straight runs: across between its corners, and down. */
#define RRECT_HALVES   2           /**< A rounded rectangle's corners along a side: its run is the side less two radii. */

#define TAG "kode.stage"

_Static_assert(KODE_STAGE_NODE_PASSES == (SCRATCH_SPLIT * SCRATCH_SPLIT * COPY_AND_BLEND),
               "a node's most: four parts, each a copy and a blend");
_Static_assert(KODE_STAGE_PRESENT_PASSES == (ROOM_SIDES + 1U), "a present: the room on four sides, then the copy");
_Static_assert(KODE_STAGE_APP_PASSES == (KODE_STAGE_BG_PASSES + (COPY_AND_BLEND * KSTAGE_NODES_MAX)),
               "the app's budget: its background and two passes a node");
_Static_assert(KODE_STAGE_APP_PASSES <= KDRV_COMPOSE_FRAME_MAX, "the app's budget fits a frame");
_Static_assert(KDRV_COMPOSE_FRAME_MAX <= UINT16_MAX, "a part's budget and a frame's count are uint16_t");
_Static_assert(KODE_STAGE_PASSES_MOST <= UINT16_MAX, "the most passes a stage asks for fit a frame's count");

/** @brief A frame being built. */
typedef struct {
    kode_stage_t         *s;                /**< The stage of the part being drawn. */
    kdrv_compose_frame_t *f;                /**< The frame. */
    uint32_t              limit;            /**< Passes it may hold by the end of the part being drawn. */
    uint32_t              whole_w;          /**< The whole mask's width: of the largest of the glass and the parts. */
    uint32_t              whole_h;          /**< Its height. */
    uint8_t               into;             /**< Where the stage is drawn. */
    uint8_t               sc_into;          /**< The scratch picture's @c into. */
    uint32_t              sc_w;             /**< The scratch picture's width: the widest block through it. */
    uint32_t              sc_h;             /**< Its height. */
    bool                  over;             /**< A pass did not fit. */
    kode_stage_why_t      why;              /**< The first refusal; KODE_STAGE_WHY_NONE for none. */
    uint8_t               lend[LEND_BYTES]; /**< One bit a pass: a blend that reads the scratch picture. */
    uint32_t              bg_at;            /**< The part's background fill; KDRV_COMPOSE_NO_PASS for none. */
    kstage_px_rect_t      bg_clip;          /**< What that fill paints. */
    uint32_t              covers;           /**< Landings noted in @c cover. */
    kstage_px_rect_t      cover[COVER_MAX]; /**< Blocks written whatever was under them, after the fill. */
} build_t;

/* ---- Pictures ---- */

/**
 * @brief The bytes of a pixel of the accelerator's.
 * @param fmt A KDRV_COMPOSE_FMT_*.
 * @return 1, 2 or 4.
 */
static uint32_t px_bytes(uint8_t fmt)
{
    uint32_t n = KDRV_COMPOSE_PX_BYTES;

    if ( KDRV_COMPOSE_FMT_BGRA8888 == fmt )
    {
        n = KDRV_COMPOSE_PX32_BYTES;
    }
    else if ( KDRV_COMPOSE_FMT_A8 == fmt )
    {
        n = KDRV_COMPOSE_A8_BYTES;
    }
    else
    {
        /* RGB565 */
    }
    return n;
}

/**
 * @brief A block of the stage.
 * @param x First column.
 * @param y First row.
 * @param w Columns.
 * @param h Rows.
 * @return The block.
 */
static kstage_px_rect_t px_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    kstage_px_rect_t r;

    r.x = x;
    r.y = y;
    r.w = w;
    r.h = h;
    return r;
}

/**
 * @brief A picture of the accelerator's over pixels of a size.
 * @param px  The pixels.
 * @param w   Width, at most KDRV_COMPOSE_SIDE_MAX.
 * @param h   Height, likewise.
 * @param fmt A KDRV_COMPOSE_FMT_*.
 * @return The picture, its bytes exactly its pixels'.
 */
static kdrv_compose_pic_t pic_of(const void *px, uint32_t w, uint32_t h, uint8_t fmt)
{
    kdrv_compose_pic_t p;

    /* cppcheck-suppress [misra-c2012-11.5, misra-c2012-11.8] ; a source is only read, and its pixels are untyped: the picture type serves both */
    p.px    = (uint8_t *)px;
    p.w     = (uint16_t)w;
    p.h     = (uint16_t)h;
    p.fmt   = fmt;
    p.bytes = w * h * px_bytes(fmt);
    return p;
}

/**
 * @brief The accelerator's format of a texture's.
 * @param fmt The texture's.
 * @return Its KDRV_COMPOSE_FMT_*.
 */
static uint8_t fmt_of(kstage_fmt_t fmt)
{
    uint8_t out = (uint8_t)KDRV_COMPOSE_FMT_RGB565;

    if ( KSTAGE_FMT_BGRA8888 == fmt )
    {
        out = (uint8_t)KDRV_COMPOSE_FMT_BGRA8888;
    }
    else if ( KSTAGE_FMT_A8 == fmt )
    {
        out = (uint8_t)KDRV_COMPOSE_FMT_A8;
    }
    else
    {
        /* RGB565 */
    }
    return out;
}

/* ---- Passes ---- */

/**
 * @brief Record the first refusal of a frame.
 * @param b   The frame being built.
 * @param why The reason.
 */
static void refuse(build_t *b, kode_stage_why_t why)
{
    if ( KODE_STAGE_WHY_NONE == b->why )
    {
        b->why = why;
    }
}

/**
 * @brief A pass of a kind into a picture: same size, opaque, nothing else.
 * @param kind A KDRV_COMPOSE_PASS_*.
 * @param into The picture it writes.
 * @return The pass.
 */
static kdrv_compose_pass_t pass_new(uint8_t kind, uint8_t into)
{
    kdrv_compose_pass_t p;

    (void)memset(&p, 0, sizeof(p));
    p.kind = kind;
    p.into = into;
    p.sx   = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p.sy   = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p.opa  = (uint8_t)KDRV_COMPOSE_OPA_MAX;
    return p;
}

/**
 * @brief A block of a picture.
 * @param r The block, inside the picture.
 * @return It as a pass reads it.
 */
static kdrv_compose_rect_t rect_of(const kstage_px_rect_t *r)
{
    kdrv_compose_rect_t out;

    out.x = (uint16_t)r->x;
    out.y = (uint16_t)r->y;
    out.w = (uint16_t)r->w;
    out.h = (uint16_t)r->h;
    return out;
}

/**
 * @brief Add a pass to the frame, or note that it did not fit.
 * @param b The frame being built.
 * @param p The pass.
 * @return Its index; KDRV_COMPOSE_NO_PASS when it did not fit.
 */
static uint32_t pass_push(build_t *b, const kdrv_compose_pass_t *p)
{
    uint32_t at = KDRV_COMPOSE_NO_PASS;

    if ( (uint32_t)b->f->count < b->limit )
    {
        at              = (uint32_t)b->f->count;
        b->f->pass[at]  = *p;
        b->f->count++;
    }
    else
    {
        b->over = true;
    }
    return at;
}

/**
 * @brief Fill a block of a picture with one colour.
 * @param b      The frame being built.
 * @param into   The picture written.
 * @param at     The block.
 * @param colour 0xAARRGGBB; the alpha is written only into a BGRA8888 picture.
 */
static uint32_t fill(build_t *b, uint8_t into, const kstage_px_rect_t *at, uint32_t colour)
{
    kdrv_compose_pass_t    p    = pass_new((uint8_t)KDRV_COMPOSE_PASS_FILL, into);
    kstage_px_rect_t const size = px_rect(0, 0, at->w, at->h);

    p.from   = rect_of(&size);
    p.x      = (int16_t)at->x;
    p.y      = (int16_t)at->y;
    p.clip   = rect_of(at);
    p.colour = colour;
    return pass_push(b, &p);
}

/**
 * @brief Note a pass that writes its block whatever was under it, for the
 *        background's fill to leave the rows such passes cover.
 * @param b  The frame being built.
 * @param at The pass; KDRV_COMPOSE_NO_PASS notes nothing.
 */
static void cover_note(build_t *b, uint32_t at)
{
    kdrv_compose_cut_t cut;

    (void)memset(&cut, 0, sizeof(cut));
    if ( (KDRV_COMPOSE_NO_PASS != b->bg_at) && (KDRV_COMPOSE_NO_PASS != at) && (b->covers < COVER_MAX) &&
         kdrv_compose_cut(&b->f->pass[at], &cut) )
    {
        b->cover[b->covers] = px_rect((int32_t)cut.x, (int32_t)cut.y, (int32_t)cut.w, (int32_t)cut.h);
        b->covers++;
    }
}

/**
 * @brief Blend a block of a picture onto the stage, pixel for pixel.
 * @param b    The frame being built.
 * @param src  The picture: a texture, a label's held mask, a node's block, a canvas's copy, a shared mask.
 * @param from The block of it read.
 * @param at   The stage pixels written, the same size.
 * @param item The item, for its opacity and colour.
 */
static void blend(build_t *b, const kdrv_compose_pic_t *src, const kstage_px_rect_t *from,
                  const kstage_px_rect_t *at, const kstage_item_t *item)
{
    kdrv_compose_pass_t p = pass_new((uint8_t)KDRV_COMPOSE_PASS_BLEND, b->into);

    p.src    = *src;
    p.from   = rect_of(from);
    p.x      = (int16_t)at->x;
    p.y      = (int16_t)at->y;
    p.clip   = rect_of(at);
    p.opa    = item->opacity;
    p.colour = item->rgb & RGB_MASK;

    uint32_t const i = pass_push(b, &p);

    if ( ((uint8_t)KDRV_COMPOSE_FMT_RGB565 == src->fmt) && (KSTAGE_OPAQUE == item->opacity) )
    {
        /* No alpha of its own and wholly opaque: what was under it is not read. */
        cover_note(b, i);
    }
}

/**
 * @brief Blend a block drawn for an item's clip onto it.
 * @param b    The frame being built.
 * @param src  The block, the clip's size.
 * @param item The item.
 */
static void blend_clip(build_t *b, const kdrv_compose_pic_t *src, const kstage_item_t *item)
{
    kstage_px_rect_t const whole = px_rect(0, 0, item->clip.w, item->clip.h);

    blend(b, src, &whole, &item->clip, item);
}

/**
 * @brief A scale in sixteenths that lands @p n pixels on at most @p want.
 * @param want Pixels wanted, 1 or more.
 * @param n    Pixels of the source, 1 or more.
 * @return floor(want * 16 / n): the copy never lands past its box.
 */
static uint32_t sixteenths(int32_t want, uint32_t n)
{
    uint64_t const num = (uint64_t)(uint32_t)want * KDRV_COMPOSE_SCALE_ONE;

    return (uint32_t)(num / (uint64_t)n);
}

/**
 * @brief Widen one side of a scratch view so a copy cut to it writes all of it.
 *
 * The span shown, [@p at, @p at + @p len) of a landed side @p whole long, is
 * widened the least the accelerator's cut needs:
 * - at a whole scale (a multiple of KDRV_COMPOSE_SCALE_ONE), out to the
 *   scaled pixels it falls in at both ends: the cut lands exactly there;
 * - not cut at its near end, from 0 to SNAP_PIXELS scaled pixels past its
 *   far end, or to the side's end: the cut keeps every pixel the span shows;
 * - else, a side the accelerator writes whole (KDRV_COMPOSE_SIDE_MAX or
 *   less), the whole side, which the copy does not cut at all;
 * - else, back to the start of the scaled pixel the near end falls in and
 *   SNAP_PIXELS scaled pixels past the far end. The accelerator scales the
 *   kept pixels anew from the first, so the far end of the side may land a
 *   pixel short and the scaled pixels inside may shift by a pixel as the node
 *   moves.
 *
 * @param at    The span's first place along the landed side; moved back.
 * @param len   Its length; grown.
 * @param whole The landed side's length.
 * @param s     The scale along it, in sixteenths, 1 or more.
 * @return false, with nothing changed, when the widened span is longer than
 *         KDRV_COMPOSE_SIDE_MAX.
 */
static bool snap_side(int32_t *at, int32_t *len, int32_t whole, uint32_t s)
{
    int64_t const one  = (int64_t)KDRV_COMPOSE_SCALE_ONE;
    int64_t const step = (((int64_t)s + one) - 1) / one;
    int64_t const u0   = (int64_t)*at;
    int64_t const u1   = (int64_t)*at + (int64_t)*len;
    int64_t       v0   = u0;
    int64_t       v1   = u1 + ((int64_t)SNAP_PIXELS * step);

    if ( 0U == (s % KDRV_COMPOSE_SCALE_ONE) )
    {
        v0 = (u0 / step) * step;
        v1 = ((u1 + step - 1) / step) * step;
    }
    else if ( 0 == u0 )
    {
        /* From the side's start: v1 as set. */
    }
    else if ( (int64_t)KDRV_COMPOSE_SIDE_MAX >= (int64_t)whole )
    {
        v0 = 0;
        v1 = (int64_t)whole;
    }
    else
    {
        v0 = (((u0 * one) / (int64_t)s) * (int64_t)s) / one;
    }
    if ( v1 > (int64_t)whole )
    {
        v1 = (int64_t)whole;
    }

    bool const ok = ((v1 - v0) <= (int64_t)KDRV_COMPOSE_SIDE_MAX);

    if ( ok )
    {
        *at  = (int32_t)v0;
        *len = (int32_t)(v1 - v0);
    }
    return ok;
}

/**
 * @brief The part of a block that is also inside another.
 * @param a   One block; receives the part.
 * @param x   The other's first column.
 * @param y   Its first row.
 * @param w   Its columns.
 * @param h   Its rows.
 * @return false when they share no pixel.
 */
static bool rect_cut(kstage_px_rect_t *a, int32_t x, int32_t y, int32_t w, int32_t h)
{
    int32_t x0 = a->x;
    int32_t y0 = a->y;
    int32_t x1 = a->x + a->w;
    int32_t y1 = a->y + a->h;

    if ( x > x0 )
    {
        x0 = x;
    }
    if ( y > y0 )
    {
        y0 = y;
    }
    if ( (x + w) < x1 )
    {
        x1 = x + w;
    }
    if ( (y + h) < y1 )
    {
        y1 = y + h;
    }
    *a = px_rect(x0, y0, x1 - x0, y1 - y0);
    return (x0 < x1) && (y0 < y1);
}

/** @brief One part of a landed side drawn through the scratch picture. */
typedef struct {
    int32_t at;   /**< The part's first place along the side. */
    int32_t len;  /**< Its length. */
    int32_t vat;  /**< Its scratch view's first place: @c at widened. */
    int32_t vlen; /**< The view's length. */
} side_part_t;

/** @brief A copy into the scratch picture being built: its pass, and the landed sides it cuts. */
typedef struct {
    kdrv_compose_pass_t copy; /**< The copy, all but where it lands and its clip. */
    int32_t             lw;   /**< The landed width. */
    int32_t             lh;   /**< The landed height. */
    uint32_t            lsx;  /**< The scale along the landed width, in sixteenths. */
    uint32_t            lsy;  /**< Along the landed height. */
} scratch_copy_t;

/**
 * @brief One part of a node through the scratch picture: a copy of it, then a blend of what the copy wrote.
 * @param b     The frame being built.
 * @param c     The copy.
 * @param item  The item.
 * @param shown The part, in the landing's places.
 * @param view  The scratch view it is copied to, in the landing's places: @p shown widened.
 */
static void scratch_part(build_t *b, const scratch_copy_t *c, const kstage_item_t *item,
                         const kstage_px_rect_t *shown, const kstage_px_rect_t *view)
{
    kdrv_compose_pass_t    p    = c->copy;
    kstage_px_rect_t const size = px_rect(0, 0, view->w, view->h);
    kstage_px_rect_t       read = px_rect(shown->x - view->x, shown->y - view->y, shown->w, shown->h);
    kdrv_compose_cut_t     cut;

    p.x    = (int16_t)(-view->x);
    p.y    = (int16_t)(-view->y);
    p.clip = rect_of(&size);
    (void)memset(&cut, 0, sizeof(cut));
    /* The blend reads the part shown, of what the copy wrote, and nothing else. */
    if ( kdrv_compose_cut(&p, &cut) &&
         rect_cut(&read, (int32_t)cut.x, (int32_t)cut.y, (int32_t)cut.w, (int32_t)cut.h) )
    {
        kstage_px_rect_t const at = px_rect(item->to.x + view->x + read.x, item->to.y + view->y + read.y,
                                            read.w, read.h);
        kdrv_compose_pass_t    m  = pass_new((uint8_t)KDRV_COMPOSE_PASS_BLEND, b->into);

        if ( (uint32_t)view->w > b->sc_w )
        {
            b->sc_w = (uint32_t)view->w;
        }
        if ( (uint32_t)view->h > b->sc_h )
        {
            b->sc_h = (uint32_t)view->h;
        }
        (void)pass_push(b, &p);
        m.src.fmt = (uint8_t)KDRV_COMPOSE_FMT_BGRA8888;
        m.from    = rect_of(&read);
        m.x       = (int16_t)at.x;
        m.y       = (int16_t)at.y;
        m.clip    = rect_of(&at);
        m.opa     = item->opacity;

        uint32_t const i = pass_push(b, &m);

        if ( KDRV_COMPOSE_NO_PASS != i )
        {
            b->lend[i / LEND_BITS] |= (uint8_t)(1U << (i % LEND_BITS));
        }
        if ( ((uint8_t)KDRV_COMPOSE_FMT_RGB565 == c->copy.src.fmt) && (KSTAGE_OPAQUE == item->opacity) )
        {
            /* A copy of a picture with no alpha writes the scratch opaque, and
             * the blend reads only what it wrote. */
            cover_note(b, i);
        }
    }
}

/**
 * @brief Cut a span of a landed side in parts whose scratch views the accelerator writes.
 * @param at    The span's first place.
 * @param len   Its length.
 * @param whole The landed side's length.
 * @param s     The scale along it.
 * @param part  Receives each part and its view.
 * @return How many parts: 1, or SCRATCH_SPLIT when the widened span is
 *         longer than KDRV_COMPOSE_SIDE_MAX and is halved.
 */
static uint32_t side_parts(int32_t at, int32_t len, int32_t whole, uint32_t s,
                           side_part_t part[SCRATCH_SPLIT])
{
    uint32_t n = 1U;

    part[0].at   = at;
    part[0].len  = len;
    part[0].vat  = at;
    part[0].vlen = len;
    if ( !snap_side(&part[0].vat, &part[0].vlen, whole, s) )
    {
        int32_t const half = len / 2;

        n            = SCRATCH_SPLIT;
        part[0].len  = half;
        part[0].vlen = half;
        part[1].at   = at + half;
        part[1].len  = len - half;
        part[1].vat  = at + half;
        part[1].vlen = len - half;
        /* A half of a stage's side widens by a few scaled pixels: well under
         * KDRV_COMPOSE_SIDE_MAX. */
        (void)snap_side(&part[0].vat, &part[0].vlen, whole, s);
        (void)snap_side(&part[1].vat, &part[1].vlen, whole, s);
    }
    return n;
}

/**
 * @brief Whether an item's picture lands as a copy with no blend: an RGB565
 *        picture at full opacity, with the engine's opaque copies on.
 * @param b    The frame being built.
 * @param src  The picture.
 * @param item The item.
 * @return true when nothing under it shows through.
 */
static bool opaque_of(const build_t *b, const kdrv_compose_pic_t *src, const kstage_item_t *item)
{
    return b->s->e->opaque_copy && ((uint8_t)KDRV_COMPOSE_FMT_RGB565 == src->fmt) &&
           ((uint8_t)KSTAGE_OPAQUE == item->opacity);
}

/**
 * @brief Whether a copy cut to the part of a landed side shown writes what
 *        the scratch picture's copy and blend write there.
 *
 * The whole side, at any scale. A part of it only at a whole scale, both of
 * its ends on the edge of a scaled pixel: kdrv_compose_cut() cuts in whole
 * source pixels, so anywhere else the copy would land short of the part's
 * ends, or scale its kept pixels anew from a cut one.
 *
 * @param at    The part's first place along the side, 0 or more.
 * @param len   Its length.
 * @param whole The landed side's length.
 * @param s     The scale along it, in sixteenths, 1 or more.
 * @return true when exact.
 */
static bool cut_exact(int32_t at, int32_t len, int32_t whole, uint32_t s)
{
    bool exact = (0 == at) && (len == whole);

    if ( (!exact) && (0U == (s % KDRV_COMPOSE_SCALE_ONE)) )
    {
        uint32_t const whole_step = s / KDRV_COMPOSE_SCALE_ONE;
        int32_t const  step       = (int32_t)whole_step;

        exact = (0 == (at % step)) && (0 == ((whole - (at + len)) % step));
    }
    return exact;
}

/**
 * @brief Land the part of a node shown as one copy straight into the stage:
 *        scaled, turned and mirrored as the scratch picture's copy is, cut to
 *        the part (cut_exact()).
 * @param b     The frame being built.
 * @param copy  The copy, all but where it lands, its picture and its clip.
 * @param item  The item.
 * @param shown The part shown, in the landing's places.
 */
static void copy_straight(build_t *b, const kdrv_compose_pass_t *copy, const kstage_item_t *item,
                          const kstage_px_rect_t *shown)
{
    kdrv_compose_pass_t    p  = *copy;
    kstage_px_rect_t const at = px_rect(item->to.x + shown->x, item->to.y + shown->y, shown->w, shown->h);

    p.into = b->into;
    p.x    = (int16_t)item->to.x;
    p.y    = (int16_t)item->to.y;
    p.clip = rect_of(&at);
    /* An opaque picture's copy writes its block whatever was under it. */
    cover_note(b, pass_push(b, &p));
}

/**
 * @brief Land the part of a node shown through the scratch picture, in one
 *        part a side, or two where its widened view is too long.
 * @param b     The frame being built.
 * @param c     The copy into the scratch picture.
 * @param item  The item.
 * @param shown The part shown, in the landing's places.
 */
static void through_parts(build_t *b, const scratch_copy_t *c, const kstage_item_t *item,
                          const kstage_px_rect_t *shown)
{
    side_part_t    px[SCRATCH_SPLIT];
    side_part_t    py[SCRATCH_SPLIT];
    uint32_t const nx = side_parts(shown->x, shown->w, c->lw, c->lsx, px);
    uint32_t const ny = side_parts(shown->y, shown->h, c->lh, c->lsy, py);

    for ( uint32_t j = 0U; j < ny; j++ )
    {
        for ( uint32_t i = 0U; i < nx; i++ )
        {
            kstage_px_rect_t const part = px_rect(px[i].at, py[j].at, px[i].len, py[j].len);
            kstage_px_rect_t const view = px_rect(px[i].vat, py[j].vat, px[i].vlen, py[j].vlen);

            scratch_part(b, c, item, &part, &view);
        }
    }
}

/**
 * @brief Land a texture or a canvas scaled, quarter-turned and mirrored
 *        through the scratch picture: a copy into it, then a blend of it.
 *
 * The turn and the mirror are the stage's: mirrored first, then turned
 * clockwise. The accelerator turns counter-clockwise and mirrors after the
 * turn, so the turn is counted the other way and, after an odd one, the two
 * mirrors change places.
 *
 * The copy lands the part of the node the stage shows, widened on each side
 * by snap_side(), and the blend reads the part shown of what
 * kdrv_compose_cut() says the copy wrote: where the stage's edge cuts the
 * node, all of it shows. A side whose widened view is longer than
 * KDRV_COMPOSE_SIDE_MAX is drawn in two halves, a copy and a blend each.
 * An opaque picture (opaque_of()) whose part shown a copy cuts exactly
 * (cut_exact()) is instead one copy straight into the stage.
 *
 * @param b    The frame being built.
 * @param src  The picture, RGB565 or BGRA8888; the walk's @c from is the part drawn, a sprite's frame.
 * @param item The item.
 */
static void through_scratch(build_t *b, const kdrv_compose_pic_t *src, const kstage_item_t *item)
{
    uint8_t const q   = (uint8_t)((KDRV_COMPOSE_TURNS - (uint32_t)item->turns) % KDRV_COMPOSE_TURNS);
    bool const    odd = (0U != (q & 1U));
    bool          mx  = item->across;
    bool          my  = item->down;
    uint32_t      ax  = (uint32_t)item->from.w; /* Source pixels along the landed width: the part drawn. */
    uint32_t      ay  = (uint32_t)item->from.h; /* And along the landed height. */

    if ( odd )
    {
        bool const t = mx;

        mx = my;
        my = t;
        ax = (uint32_t)item->from.h;
        ay = (uint32_t)item->from.w;
    }

    scratch_copy_t c;

    /* The scales along the landed sides, then as the source's axes take them. */
    c.lsx = sixteenths(item->to.w, ax);
    c.lsy = sixteenths(item->to.h, ay);
    c.copy = pass_new((uint8_t)KDRV_COMPOSE_PASS_COPY, b->sc_into);
    c.copy.sx = (uint16_t)c.lsx;
    c.copy.sy = (uint16_t)c.lsy;
    if ( odd )
    {
        c.copy.sx = (uint16_t)c.lsy;
        c.copy.sy = (uint16_t)c.lsx;
    }

    if ( (KDRV_COMPOSE_SCALE_MAX < c.lsx) || (KDRV_COMPOSE_SCALE_MAX < c.lsy) )
    {
        refuse(b, KODE_STAGE_WHY_SCALE);
    }
    else if ( (0U != c.lsx) && (0U != c.lsy) )
    {
        c.lw = (int32_t)kdrv_compose_scaled(ax, (uint16_t)c.lsx);
        c.lh = (int32_t)kdrv_compose_scaled(ay, (uint16_t)c.lsy);

        /* The part shown, in the landing's places: the walk's clip, cut where the copy lands short. */
        kstage_px_rect_t shown = px_rect(item->clip.x - item->to.x, item->clip.y - item->to.y,
                                         item->clip.w, item->clip.h);

        if ( rect_cut(&shown, 0, 0, c.lw, c.lh) )
        {
            c.copy.src   = *src;
            c.copy.from  = rect_of(&item->from);
            c.copy.turns = q;
            if ( mx )
            {
                c.copy.flags |= (uint8_t)KDRV_COMPOSE_MIRROR_X;
            }
            if ( my )
            {
                c.copy.flags |= (uint8_t)KDRV_COMPOSE_MIRROR_Y;
            }
            if ( opaque_of(b, src, item) && cut_exact(shown.x, shown.w, c.lw, c.lsx) &&
                 cut_exact(shown.y, shown.h, c.lh, c.lsy) )
            {
                copy_straight(b, &c.copy, item, &shown);
            }
            else
            {
                through_parts(b, &c, item, &shown);
            }
        }
    }
    else
    {
        /* Scaled to no pixel along a side: nothing lands. */
    }
}

/**
 * @brief Land a texture or a canvas: plain, a blend of the walk's boxes, or
 *        for an opaque picture (opaque_of()) a copy of them; else through the
 *        scratch picture.
 * @param b    The frame being built.
 * @param src  The picture.
 * @param item The item.
 */
static void land(build_t *b, const kdrv_compose_pic_t *src, const kstage_item_t *item)
{
    if ( item->plain && opaque_of(b, src, item) )
    {
        kdrv_compose_pass_t p = pass_new((uint8_t)KDRV_COMPOSE_PASS_COPY, b->into);

        p.src  = *src;
        p.from = rect_of(&item->from);
        p.x    = (int16_t)item->clip.x;
        p.y    = (int16_t)item->clip.y;
        p.clip = rect_of(&item->clip);
        cover_note(b, pass_push(b, &p));
    }
    else if ( item->plain )
    {
        blend(b, src, &item->from, &item->clip, item);
    }
    else
    {
        through_scratch(b, src, item);
    }
}

/* ---- Node blocks ---- */

/**
 * @brief A key for a block drawn for the part of an item's landing on the stage.
 * @param key  Receives it, zeroed but for the landing and the part.
 * @param hold What it holds.
 * @param item The item.
 */
static void key_clip(kode_stage_key_t *key, kode_stage_hold_t hold, const kstage_item_t *item)
{
    (void)memset(key, 0, sizeof(*key));
    key->hold = hold;
    key->lw   = (uint32_t)item->to.w;
    key->lh   = (uint32_t)item->to.h;
    key->ox   = item->clip.x - item->to.x;
    key->oy   = item->clip.y - item->to.y;
    key->w    = (uint32_t)item->clip.w;
    key->h    = (uint32_t)item->clip.h;
}

/**
 * @brief The block for a key, or the refusal noted.
 * @param b     The frame being built.
 * @param item  The item.
 * @param key   What it holds.
 * @param bytes Its size.
 * @param fresh Receives true when it must be drawn.
 * @return The block; NULL with no PSRAM.
 */
static kode_stage_block_t *block_for(build_t *b, const kstage_item_t *item, const kode_stage_key_t *key,
                                     uint32_t bytes, bool *fresh)
{
    kode_stage_block_t *const nb = kode_stage_block_hold(b->s, item, key, bytes, fresh);

    if ( NULL == nb )
    {
        refuse(b, KODE_STAGE_WHY_MEMORY);
    }
    return nb;
}

/**
 * @brief A 16.16 position of a float, rounded to nearest.
 * @param v A value inside the drawing window.
 * @return It in 16.16.
 */
static int32_t fx_of(float v)
{
    return (int32_t)floorf((v * (float)KSTAGE_FX_ONE) + FX_ROUND);
}

/**
 * @brief A circle, or the ellipse its scales make: the part of its mask on
 *        the stage, in its colour. The mask is drawn at its landing, each
 *        radius its own, so its edge is as clean stretched as round.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_circle(build_t *b, const kstage_item_t *item)
{
    kode_stage_key_t key;
    bool             fresh = false;

    key_clip(&key, KODE_STAGE_HOLD_CIRCLE, item);
    key.a = fx_of(item->box.w * RADIUS_OF_SIDE);
    key.d = fx_of(item->box.h * RADIUS_OF_SIDE);
    /* Its centre, the box's own, in 16.16 from the landing's corner. */
    key.b = fx_of((item->box.x + (item->box.w * RADIUS_OF_SIDE)) - (float)item->to.x);
    key.c = fx_of((item->box.y + (item->box.h * RADIUS_OF_SIDE)) - (float)item->to.y);

    kode_stage_block_t *const nb = block_for(b, item, &key, key.w * key.h, &fresh);

    if ( NULL != nb )
    {
        if ( fresh )
        {
            kstage_px_pic_t const mask = { nb->px, key.w, key.h, KSTAGE_FMT_A8 };
            int32_t const         cx   = key.b - (key.ox * KSTAGE_FX_ONE);
            int32_t const         cy   = key.c - (key.oy * KSTAGE_FX_ONE);

            kstage_px_ellipse_mask(&mask, cx, cy, key.a, key.d);
        }
        kdrv_compose_pic_t const pic = pic_of(nb->px, key.w, key.h, (uint8_t)KDRV_COMPOSE_FMT_A8);

        blend_clip(b, &pic, item);
    }
}

/**
 * @brief A line: the part of its mask on the stage, in its colour.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_line(build_t *b, const kstage_item_t *item)
{
    int32_t const    x0 = (int32_t)floorf(item->ends.x0) - item->clip.x;
    int32_t const    y0 = (int32_t)floorf(item->ends.y0) - item->clip.y;
    int32_t const    x1 = (int32_t)floorf(item->ends.x1) - item->clip.x;
    int32_t const    y1 = (int32_t)floorf(item->ends.y1) - item->clip.y;
    kode_stage_key_t key;
    bool             fresh = false;

    key_clip(&key, KODE_STAGE_HOLD_LINE, item);
    key.a = x1 - x0;
    key.b = y1 - y0;

    kode_stage_block_t *const nb = block_for(b, item, &key, key.w * key.h, &fresh);

    if ( NULL != nb )
    {
        if ( fresh )
        {
            kstage_px_pic_t const mask = { nb->px, key.w, key.h, KSTAGE_FMT_A8 };
            int32_t const         half = KSTAGE_FX_ONE / 2;

            /* Through the centres of the two end pixels; ends in one pixel mark it. */
            if ( (0 == key.a) && (0 == key.b) )
            {
                /* cppcheck-suppress misra-c2012-11.5 ; a block's pixels are untyped, and an A8 mask's are bytes */
                ((uint8_t *)nb->px)[0] = (uint8_t)KSTAGE_OPAQUE;
            }
            kstage_px_line_mask(&mask, (x0 * KSTAGE_FX_ONE) + half, (y0 * KSTAGE_FX_ONE) + half,
                                (x1 * KSTAGE_FX_ONE) + half, (y1 * KSTAGE_FX_ONE) + half);
        }
        kdrv_compose_pic_t const pic = pic_of(nb->px, key.w, key.h, (uint8_t)KDRV_COMPOSE_FMT_A8);

        blend_clip(b, &pic, item);
    }
}

/** @brief What a texture item draws from: the table's texture, or a label's held mask. */
typedef struct {
    kstage_px_src_t px;     /**< Its pixels, rows @c px.stride pixels apart. */
    uint32_t        key;    /**< What a block drawn from it is keyed by: the texture's id, or the mask's generation. */
} tex_src_t;

/**
 * @brief What a texture item draws from: the label's held mask, else its
 *        texture in the table.
 * @param b    The frame being built.
 * @param item The item.
 * @param src  Receives it.
 * @return false when it draws from neither.
 */
static bool tex_src_of(const build_t *b, const kstage_item_t *item, tex_src_t *src)
{
    bool ok = true;

    (void)memset(src, 0, sizeof(*src));
    if ( NULL != item->mask.a8 )
    {
        src->px.px     = item->mask.a8;
        src->px.w      = item->mask.w;
        src->px.h      = item->mask.h;
        src->px.stride = item->mask.stride;
        src->px.fmt    = KSTAGE_FMT_A8;
        src->key       = item->mask_gen;
    }
    else
    {
        const kstage_tex_t *const t = kstage_tex_get(&b->s->e->tex, item->tex);

        ok = (NULL != t);
        if ( ok )
        {
            src->px.px     = t->pixels;
            src->px.w      = t->w;
            src->px.h      = t->h;
            src->px.stride = t->w;
            src->px.fmt    = t->fmt;
            src->key       = item->tex;
        }
    }
    return ok;
}

/**
 * @brief The bytes of a texture's pixel.
 * @param fmt Its format.
 * @return 1, 2 or 4.
 */
static uint32_t tex_px_bytes(kstage_fmt_t fmt)
{
    uint32_t n = KSTAGE_RGB565_BYTES;

    if ( KSTAGE_FMT_BGRA8888 == fmt )
    {
        n = KSTAGE_BGRA_BYTES;
    }
    else if ( KSTAGE_FMT_A8 == fmt )
    {
        n = KSTAGE_A8_BYTES;
    }
    else
    {
        /* RGB565 */
    }
    return n;
}

/**
 * @brief A texture the accelerator cannot land: a label's mask not drawn as
 *        it is, a sprite turned by an angle that is no quarter turn, or a
 *        texture wider or taller than the accelerator reads, scaled, turned
 *        or mirrored. The part drawn, a sprite's frame, is
 *        stretched by its two scales, mirrored, turned and fitted to its
 *        landing into a block of the part
 *        of the landing on the stage: A8 for a mask, BGRA8888 else. A
 *        frame changed is another key, so its block is drawn again.
 * @param b    The frame being built.
 * @param item The item.
 * @param t    What it draws from.
 */
static void draw_baked(build_t *b, const kstage_item_t *item, const tex_src_t *t)
{
    bool const       a8    = (KSTAGE_FMT_A8 == t->px.fmt);
    kstage_fmt_t     fmt   = KSTAGE_FMT_BGRA8888;
    uint32_t         bytes = KSTAGE_BGRA_BYTES;
    kode_stage_key_t key;
    bool             fresh = false;

    if ( a8 )
    {
        fmt   = KSTAGE_FMT_A8;
        bytes = KSTAGE_A8_BYTES;
    }
    key_clip(&key, KODE_STAGE_HOLD_BAKED, item);
    key.tex    = t->key;
    key.fx     = item->from.x;
    key.fy     = item->from.y;
    key.deg    = item->deg;
    key.sx     = item->sx;
    key.sy     = item->sy;
    key.across = item->across;
    key.down   = item->down;

    kode_stage_block_t *const nb = block_for(b, item, &key, key.w * key.h * bytes, &fresh);

    if ( NULL != nb )
    {
        if ( fresh )
        {
            kstage_px_pic_t const  out   = { nb->px, key.w, key.h, fmt };
            kstage_px_rect_t const whole = px_rect(-key.ox, -key.oy, item->to.w, item->to.h);
            kstage_px_src_t        part  = t->px;
            /* cppcheck-suppress misra-c2012-11.5 ; a texture's pixels are untyped, and its format says how its bytes lie */
            const uint8_t *const   px    = (const uint8_t *)t->px.px;

            /* The part drawn alone, rows a texture's stride apart: nothing past its edges is read. */
            part.px = &px[(((size_t)(uint32_t)item->from.y * t->px.stride) + (size_t)(uint32_t)item->from.x) *
                          tex_px_bytes(t->px.fmt)];
            part.w  = (uint32_t)item->from.w;
            part.h  = (uint32_t)item->from.h;
            kstage_px_turn(&out, &whole, &part, item->across, item->down, item->deg, item->sx, item->sy);
        }
        kdrv_compose_pic_t const pic = pic_of(nb->px, key.w, key.h, fmt_of(fmt));

        blend_clip(b, &pic, item);
    }
}

/**
 * @brief A texture or a held mask drawn plain whose rows are wider, or which
 *        is taller, than the accelerator reads.
 *
 * Rows no wider: they run on in memory, so the rows the stage shows are a
 * picture of their own, blended as they are. Wider: the rows the stage
 * shows are copied, as they are, into a block of the clip's size.
 *
 * @param b    The frame being built.
 * @param item The item, @c plain.
 * @param t    What it draws from.
 * @return true when it is drawn from a block of its node's.
 */
static bool draw_plain_big(build_t *b, const kstage_item_t *item, const tex_src_t *t)
{
    uint32_t const       bytes  = tex_px_bytes(t->px.fmt);
    uint32_t const       stride = t->px.stride;
    /* cppcheck-suppress misra-c2012-11.5 ; a texture's pixels are untyped, and its format says how its bytes lie */
    const uint8_t *const px     = (const uint8_t *)t->px.px;
    bool                 block  = false;

    if ( KDRV_COMPOSE_SIDE_MAX >= stride )
    {
        kstage_px_rect_t const   from = px_rect(item->from.x, 0, item->from.w, item->from.h);
        kdrv_compose_pic_t const rows = pic_of(&px[(size_t)(uint32_t)item->from.y * stride * bytes], stride,
                                               (uint32_t)item->from.h, fmt_of(t->px.fmt));

        blend(b, &rows, &from, &item->clip, item);
    }
    else
    {
        kode_stage_key_t key;
        bool             fresh = false;

        key_clip(&key, KODE_STAGE_HOLD_ROWS, item);
        key.tex    = t->key;
        key.fx     = item->from.x;
        key.fy     = item->from.y;
        block      = true;

        kode_stage_block_t *const nb = block_for(b, item, &key, key.w * key.h * bytes, &fresh);

        if ( NULL != nb )
        {
            if ( fresh )
            {
                /* cppcheck-suppress misra-c2012-11.5 ; a block's pixels are untyped, and its format says how its bytes lie */
                uint8_t *const out = (uint8_t *)nb->px;
                size_t const   run = (size_t)key.w * bytes;

                for ( uint32_t y = 0U; y < key.h; y++ )
                {
                    size_t const at = ((((size_t)(uint32_t)item->from.y + y) * stride) +
                                       (size_t)(uint32_t)item->from.x) * bytes;

                    (void)memcpy(&out[(size_t)y * run], &px[at], run);
                }
            }
            kdrv_compose_pic_t const pic = pic_of(nb->px, key.w, key.h, fmt_of(t->px.fmt));

            blend_clip(b, &pic, item);
        }
    }
    return block;
}

/**
 * @brief A texture item: the background's, a sprite's, or a label's texture
 *        or held mask. Its pixels are read by their rows, @c stride apart.
 * @param b    The frame being built.
 * @param item The item.
 * @return true when the item is drawn from a block of its node's.
 */
static bool draw_texture(build_t *b, const kstage_item_t *item)
{
    tex_src_t  t;
    bool const have  = tex_src_of(b, item, &t);
    bool       block = false;

    if ( !have )
    {
        /* The walk handed a held texture: nothing to draw. */
    }
    else if ( item->plain && !kode_stage_tex_ok(t.px.stride, t.px.h) )
    {
        block = draw_plain_big(b, item, &t);
    }
    else if ( item->free || ((KSTAGE_FMT_A8 == t.px.fmt) && !item->plain) ||
              !kode_stage_tex_ok(t.px.stride, t.px.h) )
    {
        draw_baked(b, item, &t);
        block = true;
    }
    else
    {
        kdrv_compose_pic_t const pic = pic_of(t.px.px, t.px.stride, t.px.h, fmt_of(t.px.fmt));

        land(b, &pic, item);
    }
    return block;
}

/**
 * @brief The pixels a canvas's owner hands a frame to read in place
 *        (kstage_canvas_t::front), taken under the owner's lock.
 * @param c   The canvas.
 * @param key Its block's key: the width the pixels must have from row to row.
 * @return The pixels; NULL when the owner hands none and the frame copies.
 */
static const void *canvas_front(const kstage_canvas_t *c, const kode_stage_key_t *key)
{
    const void *front = NULL;

    if ( (NULL != c->front) && (c->stride == key->w) )
    {
        if ( NULL != c->lock )
        {
            c->lock(c->ctx, true);
        }
        front = c->front(c->ctx);
        if ( NULL != c->lock )
        {
            c->lock(c->ctx, false);
        }
    }
    return front;
}

/**
 * @brief A canvas, in its own format, RGB565 or BGRA8888, landed: read in
 *        place from the buffer its owner hands the frame, or else copied
 *        under the owner's lock when it changed; a BGRA8888 one blends by its
 *        own alpha.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_canvas(build_t *b, const kstage_item_t *item)
{
    const kstage_node_t *const n     = kstage_node_get(b->s->stage, item->node);
    uint32_t const             bytes = tex_px_bytes(item->fmt);
    kode_stage_key_t           key;
    bool                       fresh = false;
    bool                       ok    = false;
    const void                *front = NULL;

    (void)memset(&key, 0, sizeof(key));
    key.hold = KODE_STAGE_HOLD_CANVAS;
    key.tex  = (uint32_t)item->fmt;
    key.w    = item->src_w;
    key.h    = item->src_h;
    if ( (NULL == n) || !kode_stage_tex_ok(key.w, key.h) )
    {
        refuse(b, KODE_STAGE_WHY_SIDE);
    }
    else
    {
        ok    = true;
        front = canvas_front(&n->canvas, &key);
    }
    if ( !ok )
    {
        /* refused */
    }
    else if ( NULL != front )
    {
        kdrv_compose_pic_t const pic = pic_of(front, key.w, key.h, fmt_of(item->fmt));

        /* A copy kept from before is not needed any more. */
        kode_stage_block_drop(b->s, item);
        land(b, &pic, item);
    }
    else
    {
        kode_stage_block_t *const nb = block_for(b, item, &key, key.w * key.h * bytes, &fresh);

        if ( NULL != nb )
        {
            if ( fresh || nb->stale )
            {
                const kstage_canvas_t *const c   = &n->canvas;
                /* cppcheck-suppress misra-c2012-11.5 ; a block's pixels are untyped, written here as bytes */
                uint8_t *const               row = (uint8_t *)nb->px;
                /* cppcheck-suppress misra-c2012-11.5 ; a canvas's pixels are untyped, read here as bytes */
                const uint8_t *const         src = (const uint8_t *)c->px;

                if ( NULL != c->lock )
                {
                    c->lock(c->ctx, true);
                }
                for ( uint32_t y = 0U; y < key.h; y++ )
                {
                    (void)memcpy(&row[(size_t)y * key.w * bytes], &src[(size_t)y * c->stride * bytes],
                                 (size_t)key.w * bytes);
                }
                if ( NULL != c->lock )
                {
                    c->lock(c->ctx, false);
                }
                nb->stale = false;
            }
            kdrv_compose_pic_t const pic = pic_of(nb->px, key.w, key.h, fmt_of(item->fmt));

            land(b, &pic, item);
        }
    }
}

/**
 * @brief Whether an entry of the shared mask table holds a rounded rectangle:
 *        of a size and a radius, or for radius 0 the whole mask, any size.
 * @param sh The entry.
 * @param w  Width.
 * @param h  Height.
 * @param r  Radius.
 * @return true when it does.
 */
static bool shape_is(const kode_stage_shape_t *sh, uint32_t w, uint32_t h, uint32_t r)
{
    return (KODE_STAGE_SHAPE_RRECT == sh->kind) && (r == sh->r) &&
           ((0U == r) || ((w == sh->w) && (h == sh->h)));
}

/**
 * @brief The rounded masks this frame names, for the log.
 * @param e The engine.
 * @return How many entries the frame being built named.
 */
static uint32_t shapes_named(const kode_stages_t *e)
{
    uint32_t n = 0U;

    for ( uint32_t i = 0U; i < KODE_STAGE_SHAPES_MAX; i++ )
    {
        if ( (KODE_STAGE_SHAPE_RRECT == e->shape[i].kind) && (e->frame_no == e->shape[i].named) )
        {
            n++;
        }
    }
    return n;
}

/**
 * @brief The shared mask of a rounded rectangle, named by this frame: the
 *        table's entry when it has one, else written into the entry
 *        kode_stage_shape_take() gives, held by kode_stage_shape_hold(). The
 *        whole mask, radius 0, is one entry, written again larger for a
 *        larger frame.
 * @param b The frame being built.
 * @param w Width, 1 to KSTAGE_SIDE_MAX.
 * @param h Height, likewise.
 * @param r Radius, 0 to half the shorter side.
 * @return The mask, @p h rows of @p w bytes; NULL, the refusal noted and
 *         logged, with no entry to take or no PSRAM.
 */
static const uint8_t *shape_rrect(build_t *b, uint32_t w, uint32_t h, uint32_t r)
{
    kode_stages_t *const e    = b->s->e;
    uint32_t const       need = w * h;
    uint32_t             at   = KODE_STAGE_SHAPES_MAX;
    const uint8_t       *px   = NULL;

    for ( uint32_t i = 0U; (i < KODE_STAGE_SHAPES_MAX) && (KODE_STAGE_SHAPES_MAX == at); i++ )
    {
        if ( shape_is(&e->shape[i], w, h, r) )
        {
            at = i;
        }
    }
    if ( (KODE_STAGE_SHAPES_MAX > at) && (e->shape[at].bytes >= need) )
    {
        e->shape[at].named = e->frame_no;
        px                 = e->shape[at].px;
    }
    else
    {
        if ( KODE_STAGE_SHAPES_MAX == at )
        {
            at = kode_stage_shape_take(e);
        }
        else if ( e->frame_no == e->shape[at].named )
        {
            /* The whole mask, too small and named by a pass of this frame: it
             * stays. Unreachable: every part asks it at the frame's largest
             * size, the glass's or a part's. */
            at = KODE_STAGE_SHAPES_MAX;
        }
        else
        {
            /* The whole mask, too small: written again larger. */
        }
        if ( KODE_STAGE_SHAPES_MAX == at )
        {
            /* Unreachable by the table's size: every node of every part may name a mask of its own. */
            KLOG_W(TAG, "the frame names %" PRIu32 " rounded masks: the table has no entry for one more",
                   shapes_named(e) + 1U);
            refuse(b, KODE_STAGE_WHY_MEMORY);
        }
        else if ( !kode_stage_shape_hold(e, at, need, KODE_STAGE_SHAPE_RRECT) )
        {
            KLOG_W(TAG, "no PSRAM for a rounded mask of %" PRIu32 " bytes, %" PRIu32 " bytes of them held",
                   need, e->mask_bytes);
            refuse(b, KODE_STAGE_WHY_MEMORY);
        }
        else
        {
            kode_stage_shape_t *const sh = &e->shape[at];

            /* The size and the radius are the caller's, inside what it takes. */
            (void)kstage_px_rrect_mask(sh->px, w, h, r);
            sh->w     = w;
            sh->h     = h;
            sh->r     = r;
            sh->glyph = NULL;
            sh->named = e->frame_no;
            px        = sh->px;
        }
    }
    return px;
}

/**
 * @brief Write the part of a rounded rectangle's coverage a block holds:
 *        the four corners' circles, which kstage_px_rrect_mask() quarters, and
 *        the cross of the two straight runs between them.
 * @param px  The block, zeroed, @p key 's @c w by @c h bytes.
 * @param key Its key: the landing's size, the part's place and size.
 * @param r   The radius, 1 to half the landing's shorter side.
 */
static void rrect_part(uint8_t *px, const kode_stage_key_t *key, uint32_t r)
{
    kstage_px_pic_t const mask = { px, key->w, key->h, KSTAGE_FMT_A8 };
    int32_t const         ri   = (int32_t)r;
    int32_t const         lw   = (int32_t)key->lw;
    int32_t const         lh   = (int32_t)key->lh;
    int32_t const         rf   = ri * KSTAGE_FX_ONE;
    int32_t const         near = (ri - key->ox) * KSTAGE_FX_ONE;          /* The left corners' centre column. */
    int32_t const         far  = ((lw - ri) - key->ox) * KSTAGE_FX_ONE;   /* The right corners'. */
    int32_t const         top  = (ri - key->oy) * KSTAGE_FX_ONE;          /* The top corners' centre row. */
    int32_t const         low  = ((lh - ri) - key->oy) * KSTAGE_FX_ONE;   /* The bottom corners'. */
    kstage_px_rect_t      run[RRECT_RUNS];

    kstage_px_ellipse_mask(&mask, near, top, rf, rf);
    kstage_px_ellipse_mask(&mask, far, top, rf, rf);
    kstage_px_ellipse_mask(&mask, near, low, rf, rf);
    kstage_px_ellipse_mask(&mask, far, low, rf, rf);
    run[0] = px_rect(ri - key->ox, -key->oy, lw - (ri * RRECT_HALVES), lh);
    run[1] = px_rect(-key->ox, ri - key->oy, lw, lh - (ri * RRECT_HALVES));
    for ( uint32_t i = 0U; i < RRECT_RUNS; i++ )
    {
        if ( rect_cut(&run[i], 0, 0, (int32_t)key->w, (int32_t)key->h) )
        {
            for ( int32_t y = run[i].y; y < (run[i].y + run[i].h); y++ )
            {
                (void)memset(&px[((size_t)(uint32_t)y * key->w) + (size_t)(uint32_t)run[i].x],
                             (int32_t)KSTAGE_OPAQUE, (size_t)(uint32_t)run[i].w);
            }
        }
    }
}

/**
 * @brief A rounded rectangle wider or taller than its shared mask may be:
 *        the part of its landing on the stage in a block of its node's, as a
 *        circle's.
 * @param b    The frame being built.
 * @param item The item, its @c radius 1 or more.
 */
static void draw_rrect_part(build_t *b, const kstage_item_t *item)
{
    kode_stage_key_t key;
    bool             fresh = false;

    key_clip(&key, KODE_STAGE_HOLD_RRECT, item);
    key.a = (int32_t)item->radius;

    kode_stage_block_t *const nb = block_for(b, item, &key, key.w * key.h, &fresh);

    if ( NULL != nb )
    {
        if ( fresh )
        {
            /* cppcheck-suppress misra-c2012-11.5 ; a block's pixels are untyped, and an A8 mask's are bytes */
            rrect_part((uint8_t *)nb->px, &key, item->radius);
        }
        kdrv_compose_pic_t const pic = pic_of(nb->px, key.w, key.h, (uint8_t)KDRV_COMPOSE_FMT_A8);

        blend_clip(b, &pic, item);
    }
}

/**
 * @brief A rounded rectangle: one blend, in its colour, of the rows of its
 *        shared mask the stage shows, a picture of their own so a mask taller
 *        than the accelerator reads blends them alone. One wider than the
 *        accelerator reads, or taller than a mask is made, is drawn from its
 *        part on the stage (draw_rrect_part()).
 * @param b    The frame being built.
 * @param item The item, its @c radius 1 or more.
 * @return true when it is drawn from a block of its node's.
 */
static bool draw_rrect(build_t *b, const kstage_item_t *item)
{
    uint32_t const w     = (uint32_t)item->to.w;
    uint32_t const h     = (uint32_t)item->to.h;
    bool const     block = (KDRV_COMPOSE_SIDE_MAX < w) || (KSTAGE_SIDE_MAX < h);

    if ( block )
    {
        draw_rrect_part(b, item);
    }
    else
    {
        const uint8_t *const px = shape_rrect(b, w, h, item->radius);

        if ( NULL != px )
        {
            int32_t const            dy   = item->clip.y - item->to.y;
            uint32_t const           oy   = (uint32_t)dy;
            kstage_px_rect_t const   from = px_rect(item->clip.x - item->to.x, 0, item->clip.w, item->clip.h);
            kdrv_compose_pic_t const rows = pic_of(&px[(size_t)oy * w], w, (uint32_t)item->clip.h,
                                                   (uint8_t)KDRV_COMPOSE_FMT_A8);

            blend(b, &rows, &from, &item->clip, item);
        }
    }
    return block;
}

/**
 * @brief A fill item: the background's colour, or a rectangle. An opaque one
 *        with square corners is a fill; one not opaque is a blend of the
 *        whole mask in its colour, as a fill paints opaque; a rounded one is
 *        draw_rrect()'s.
 * @param b    The frame being built.
 * @param item The item.
 * @return true when it is drawn from a block of its node's.
 */
static bool draw_fill(build_t *b, const kstage_item_t *item)
{
    bool block = false;

    if ( 0U != item->radius )
    {
        block = draw_rrect(b, item);
    }
    else if ( KSTAGE_OPAQUE == item->opacity )
    {
        if ( KSTAGE_NODE_NONE == item->node )
        {
            /* The background's colour: noted, to be cut to what nothing covers. */
            b->bg_at   = fill(b, b->into, &item->clip, OPAQUE_ARGB | (item->rgb & RGB_MASK));
            b->bg_clip = item->clip;
            b->covers  = 0U;
        }
        else
        {
            cover_note(b, fill(b, b->into, &item->clip, OPAQUE_ARGB | (item->rgb & RGB_MASK)));
        }
    }
    else
    {
        const uint8_t *const px = shape_rrect(b, b->whole_w, b->whole_h, 0U);

        if ( NULL != px )
        {
            kdrv_compose_pic_t const pic = pic_of(px, (uint32_t)item->clip.w, (uint32_t)item->clip.h,
                                                  (uint8_t)KDRV_COMPOSE_FMT_A8);

            blend_clip(b, &pic, item);
        }
    }
    return block;
}

/**
 * @brief The passes of one item; a block its node does not need is freed.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_item(build_t *b, const kstage_item_t *item)
{
    bool block = true;

    switch ( item->kind )
    {
        case KSTAGE_ITEM_FILL:
            block = draw_fill(b, item);
            break;
        case KSTAGE_ITEM_TEX:
            block = draw_texture(b, item);
            break;
        case KSTAGE_ITEM_CANVAS:
            draw_canvas(b, item);
            break;
        case KSTAGE_ITEM_CIRCLE:
            draw_circle(b, item);
            break;
        default:
            draw_line(b, item);
            break;
    }
    /* The background's colour shares its place with the background's texture. */
    if ( !block && !((KSTAGE_ITEM_FILL == item->kind) && (KSTAGE_NODE_NONE == item->node)) )
    {
        kode_stage_block_drop(b->s, item);
    }
}

/* ---- The background's fill, cut to what nothing covers ---- */

/**
 * @brief Sort row edges, smallest first, and drop the repeats.
 * @param e The edges.
 * @param n How many.
 * @return How many differ.
 */
static uint32_t edges_sort(int32_t e[], uint32_t n)
{
    uint32_t kept = 0U;

    for ( uint32_t i = 1U; i < n; i++ )
    {
        int32_t const v = e[i];
        uint32_t      j = i;

        while ( (0U < j) && (e[j - 1U] > v) )
        {
            e[j] = e[j - 1U];
            j--;
        }
        e[j] = v;
    }
    for ( uint32_t i = 0U; i < n; i++ )
    {
        if ( (0U == kept) || (e[kept - 1U] != e[i]) )
        {
            e[kept] = e[i];
            kept++;
        }
    }
    return kept;
}

/**
 * @brief Whether the covers that hold the rows from @p y0 to @p y1 cover
 *        every column of the fill between them.
 * @param b  The frame being built.
 * @param y0 The band's first row.
 * @param y1 The row after its last.
 * @return true when they do.
 */
static bool band_covered(const build_t *b, int32_t y0, int32_t y1)
{
    int32_t const x1    = b->bg_clip.x + b->bg_clip.w;
    int32_t       reach = b->bg_clip.x;
    bool          grew  = true;

    /* The covers that hold the band, taken while one reaches further: at
     * most as many rounds as covers. */
    while ( grew && (reach < x1) )
    {
        grew = false;
        for ( uint32_t i = 0U; i < b->covers; i++ )
        {
            const kstage_px_rect_t *const c = &b->cover[i];
            int32_t const                 r = c->x + c->w;

            if ( (c->y <= y0) && ((c->y + c->h) >= y1) && (c->x <= reach) && (r > reach) )
            {
                reach = r;
                grew  = true;
            }
        }
    }
    return reach >= x1;
}

/**
 * @brief The runs of rows of the background's fill that no cover covers whole.
 * @param b   The frame being built, its fill noted.
 * @param run Receives them, top first: each a row and a count of rows.
 * @return How many, 0 to FILL_RUNS_MAX: past that, the last run reaches to
 *         the last row uncovered.
 */
static uint32_t fill_runs(const build_t *b, kstage_px_rect_t run[FILL_RUNS_MAX])
{
    int32_t const y0 = b->bg_clip.y;
    int32_t const y1 = b->bg_clip.y + b->bg_clip.h;
    int32_t       edge[COVER_EDGES];
    uint32_t      n    = 0U;
    uint32_t      runs = 0U;

    edge[n] = y0;
    n++;
    edge[n] = y1;
    n++;
    for ( uint32_t i = 0U; i < b->covers; i++ )
    {
        int32_t const top = b->cover[i].y;
        int32_t const low = b->cover[i].y + b->cover[i].h;

        if ( (top > y0) && (top < y1) )
        {
            edge[n] = top;
            n++;
        }
        if ( (low > y0) && (low < y1) )
        {
            edge[n] = low;
            n++;
        }
    }
    n = edges_sort(edge, n);
    for ( uint32_t i = 0U; (i + 1U) < n; i++ )
    {
        if ( !band_covered(b, edge[i], edge[i + 1U]) )
        {
            int32_t const h = edge[i + 1U] - edge[i];

            if ( (0U < runs) && ((run[runs - 1U].y + run[runs - 1U].h) == edge[i]) )
            {
                run[runs - 1U].h += h;
            }
            else if ( FILL_RUNS_MAX > runs )
            {
                run[runs] = px_rect(b->bg_clip.x, edge[i], b->bg_clip.w, h);
                runs++;
            }
            else
            {
                /* No fill left for another run: the last reaches down to it. */
                run[runs - 1U].h = edge[i + 1U] - run[runs - 1U].y;
            }
        }
    }
    return runs;
}

/**
 * @brief Whether a pass reads the scratch picture.
 * @param b  The frame being built.
 * @param at The pass.
 * @return true when its lend mark is set.
 */
static bool lent(const build_t *b, uint32_t at)
{
    return 0U != (b->lend[at / LEND_BITS] & (uint8_t)(1U << (at % LEND_BITS)));
}

/**
 * @brief Set or clear a pass's lend mark.
 * @param b    The frame being built.
 * @param at   The pass.
 * @param mark Set it.
 */
static void lend_put(build_t *b, uint32_t at, bool mark)
{
    uint8_t const bit = (uint8_t)(1U << (at % LEND_BITS));

    if ( mark )
    {
        b->lend[at / LEND_BITS] |= bit;
    }
    else
    {
        b->lend[at / LEND_BITS] &= (uint8_t)~bit;
    }
}

/**
 * @brief Cut the part's background fill to the runs of rows nothing it
 *        draws later covers whole: a pass that lands a picture with no alpha
 *        at full opacity, or a fill, writes its block whatever is under it,
 *        so the fill under it never shows. The passes after the fill move
 *        with their lend marks; a cut that would not fit the part's passes
 *        leaves the fill whole.
 * @param b The frame being built, its part's items drawn.
 */
static void fill_cut(build_t *b)
{
    kstage_px_rect_t run[FILL_RUNS_MAX];
    uint32_t const   runs  = fill_runs(b, run);
    uint32_t const   at    = b->bg_at;
    uint32_t const   count = (uint32_t)b->f->count;
    bool const       whole = (1U == runs) && (run[0].y == b->bg_clip.y) && (run[0].h == b->bg_clip.h);

    if ( whole || ((count + runs) > (b->limit + 1U)) )
    {
        /* The fill as it is: nothing it paints is covered whole, or its runs do not fit. */
    }
    else
    {
        kdrv_compose_pass_t const bg = b->f->pass[at];

        if ( 0U == runs )
        {
            for ( uint32_t i = at + 1U; i < count; i++ )
            {
                b->f->pass[i - 1U] = b->f->pass[i];
                lend_put(b, i - 1U, lent(b, i));
            }
            lend_put(b, count - 1U, false);
        }
        else
        {
            uint32_t const more = runs - 1U;

            for ( uint32_t i = count; i > (at + 1U); i-- )
            {
                b->f->pass[(i - 1U) + more] = b->f->pass[i - 1U];
                lend_put(b, (i - 1U) + more, lent(b, i - 1U));
            }
            for ( uint32_t r = 0U; r < runs; r++ )
            {
                kstage_px_rect_t const size = px_rect(0, 0, run[r].w, run[r].h);
                kdrv_compose_pass_t    p    = bg;

                p.from = rect_of(&size);
                p.x    = (int16_t)run[r].x;
                p.y    = (int16_t)run[r].y;
                p.clip = rect_of(&run[r]);
                b->f->pass[at + r] = p;
                lend_put(b, at + r, false);
            }
        }
        b->f->count = (uint16_t)((count + runs) - 1U);
    }
    b->bg_at = KDRV_COMPOSE_NO_PASS;
}

/* ---- The frame ---- */

/**
 * @brief The stage's picture onto the glass: the room round it filled, then one scaled copy.
 * @param b   The frame being built.
 * @param fit Where the picture sits on the glass.
 * @param gw  The glass's width.
 * @param gh  The glass's height.
 */
static void present(build_t *b, const kstage_fit_t *fit, uint32_t gw, uint32_t gh)
{
    const kstage_t *const  k     = b->s->stage;
    int32_t const          x1    = fit->x + (int32_t)fit->w;
    int32_t const          y1    = fit->y + (int32_t)fit->h;
    kstage_px_rect_t const whole = px_rect(0, 0, (int32_t)k->w, (int32_t)k->h);
    kstage_px_rect_t       room[ROOM_SIDES];
    kdrv_compose_pass_t    p     = pass_new((uint8_t)KDRV_COMPOSE_PASS_COPY, (uint8_t)KDRV_COMPOSE_INTO_DST);

    room[0] = px_rect(0, 0, (int32_t)gw, fit->y);
    room[1] = px_rect(0, y1, (int32_t)gw, (int32_t)gh - y1);
    room[2] = px_rect(0, fit->y, fit->x, (int32_t)fit->h);
    room[3] = px_rect(x1, fit->y, (int32_t)gw - x1, (int32_t)fit->h);
    for ( uint32_t i = 0U; i < ROOM_SIDES; i++ )
    {
        if ( (0 < room[i].w) && (0 < room[i].h) )
        {
            (void)fill(b, (uint8_t)KDRV_COMPOSE_INTO_DST, &room[i], OPAQUE_ARGB | (k->bg_rgb & RGB_MASK));
        }
    }
    p.src       = pic_of(b->s->e->pic.px, k->w, k->h, (uint8_t)KDRV_COMPOSE_FMT_RGB565);
    p.src.bytes = b->s->e->pic.bytes;
    p.from      = rect_of(&whole);
    p.x         = (int16_t)fit->x;
    p.y         = (int16_t)fit->y;
    p.sx        = (uint16_t)fit->scale;
    p.sy        = (uint16_t)fit->scale;
    if ( kdrv_compose_pass_whole(&p) )
    {
        (void)pass_push(b, &p);
    }
    else
    {
        refuse(b, KODE_STAGE_WHY_FIT);
    }
}

/**
 * @brief Give every blend that reads the scratch picture its picture.
 * @param b The frame being built, its scratch picture held.
 */
static void scratch_lend(build_t *b)
{
    kdrv_compose_frame_t *const f   = b->f;
    kdrv_compose_pic_t          pic = pic_of(b->s->e->scratch.px, b->sc_w, b->sc_h,
                                             (uint8_t)KDRV_COMPOSE_FMT_BGRA8888);

    pic.bytes = b->s->e->scratch.bytes;
    f->scratch[b->sc_into - 1U] = pic;
    for ( uint32_t i = 0U; i < (uint32_t)f->count; i++ )
    {
        if ( 0U != (b->lend[i / LEND_BITS] & (uint8_t)(1U << (i % LEND_BITS))) )
        {
            f->pass[i].src = pic;
        }
    }
}

/**
 * @brief Begin a frame: its header, and where the stage is drawn.
 * @param b   The frame being built.
 * @param dst Where it draws.
 * @param fit Receives the stage's fit on the glass, for a stage of another size.
 * @return true when the stage is drawn into its own picture.
 */
static bool build_begin(build_t *b, const kode_stage_dst_t *dst, kstage_fit_t *fit)
{
    kdrv_compose_frame_t *const f     = b->f;
    const kstage_t *const       k     = b->s->stage;
    bool const                  small = (k->w != (uint32_t)dst->pic.w) || (k->h != (uint32_t)dst->pic.h);

    f->dst       = dst->pic;
    f->to        = dst->to;
    f->flip      = dst->flip;
    f->owed      = false;
    f->count     = 0U;
    f->done      = 0U;
    f->failed    = (uint16_t)KDRV_COMPOSE_NO_PASS;
    f->why       = (uint8_t)KDRV_COMPOSE_WHY_NONE;
    f->us        = 0U;
    f->scratches = 0U;
    b->into      = (uint8_t)KDRV_COMPOSE_INTO_DST;
    b->sc_into   = 1U;
    if ( !kode_stage_tex_ok(k->w, k->h) )
    {
        refuse(b, KODE_STAGE_WHY_SIDE);
    }
    else if ( small )
    {
        b->into    = 1U;
        b->sc_into = 2U;
        if ( KODE_OK != kstage_fit(k->w, k->h, dst->pic.w, dst->pic.h, fit) )
        {
            refuse(b, KODE_STAGE_WHY_FIT);
        }
        else if ( !kode_stage_pic_hold(&b->s->e->pic, k->w * k->h * KDRV_COMPOSE_PX_BYTES) )
        {
            refuse(b, KODE_STAGE_WHY_MEMORY);
        }
        else
        {
            kdrv_compose_pic_t pic = pic_of(b->s->e->pic.px, k->w, k->h, (uint8_t)KDRV_COMPOSE_FMT_RGB565);

            pic.bytes     = b->s->e->pic.bytes;
            f->scratch[0] = pic;
            f->scratches  = 1U;
        }
    }
    else
    {
        /* Drawn straight into the destination. */
    }
    return small;
}

/**
 * @brief Draw one part of a frame: its items, then for the first part of
 *        another size than the glass its present.
 * @param b     The frame being built, @c s the part's stage and @c into where it draws.
 * @param part  The part.
 * @param most  Passes the whole frame may hold.
 * @param small The part is drawn into the stage's picture.
 * @param fit   Its fit on the glass, when it is.
 * @param dst   Where the frame draws.
 */
static void part_draw(build_t *b, const kode_stage_part_t *part, uint32_t most, bool small,
                      const kstage_fit_t *fit, const kode_stage_dst_t *dst)
{
    uint32_t      at = KSTAGE_ITEM_START;
    kstage_item_t item;

    b->limit = (uint32_t)b->f->count + (uint32_t)part->budget;
    if ( b->limit > most )
    {
        b->limit = most;
    }
    b->bg_at  = KDRV_COMPOSE_NO_PASS;
    b->covers = 0U;
    while ( (KODE_STAGE_WHY_NONE == b->why) && kstage_item_next(b->s->stage, &b->s->e->tex, &at, &item) )
    {
        draw_item(b, &item);
    }
    if ( (KODE_STAGE_WHY_NONE == b->why) && !b->over && (KDRV_COMPOSE_NO_PASS != b->bg_at) )
    {
        fill_cut(b);
    }
    if ( small && (KODE_STAGE_WHY_NONE == b->why) )
    {
        present(b, fit, dst->pic.w, dst->pic.h);
    }
    if ( b->over )
    {
        refuse(b, KODE_STAGE_WHY_PASSES);
    }
}

/**
 * @brief End a frame: the scratch picture, or the refusal.
 * @param b The frame being built.
 */
static void frame_end(build_t *b)
{
    if ( (KODE_STAGE_WHY_NONE == b->why) && (0U != b->sc_w) )
    {
        if ( kode_stage_pic_hold(&b->s->e->scratch, b->sc_w * b->sc_h * KDRV_COMPOSE_PX32_BYTES) )
        {
            scratch_lend(b);
            b->f->scratches = b->sc_into;
        }
        else
        {
            refuse(b, KODE_STAGE_WHY_MEMORY);
        }
    }
    if ( KODE_STAGE_WHY_NONE != b->why )
    {
        b->f->count     = 0U;
        b->f->scratches = 0U;
        b->f->flip      = false;
    }
}

/**
 * @brief The answer a reason makes.
 * @param why The reason.
 * @return KODE_OK with a frame or nothing to do; KODE_NO_RESOURCES for no
 *         memory; KODE_DENIED otherwise.
 */
static kode_status_t status_of(kode_stage_why_t why)
{
    kode_status_t st = KODE_DENIED;

    if ( (KODE_STAGE_WHY_NONE == why) || (KODE_STAGE_WHY_SAME == why) )
    {
        st = KODE_OK;
    }
    else if ( KODE_STAGE_WHY_MEMORY == why )
    {
        st = KODE_NO_RESOURCES;
    }
    else
    {
        /* refused */
    }
    return st;
}

/**
 * @brief Whether a frame's arguments are sound: one to KODE_STAGE_FRAME_PARTS
 *        parts, each with a stage, all of one engine, and a destination of a
 *        size and a kind.
 * @param parts The parts.
 * @param n     How many.
 * @param dst   Where the frame draws.
 * @param out   The frame.
 * @return true when they are.
 */
static bool frame_args_ok(const kode_stage_part_t parts[], uint32_t n, const kode_stage_dst_t *dst,
                          const kdrv_compose_frame_t *out)
{
    bool ok = (NULL != parts) && (0U != n) && (KODE_STAGE_FRAME_PARTS >= n) && (NULL != dst) &&
              (NULL != out);

    if ( ok )
    {
        ok = (0U != dst->pic.w) && (0U != dst->pic.h) && (KDRV_COMPOSE_TO_BACK >= dst->to) &&
             ((uint32_t)dst->spare <= KDRV_COMPOSE_FRAME_MAX) && (NULL != parts[0].stage);
    }
    for ( uint32_t i = 1U; ok && (i < n); i++ )
    {
        ok = (NULL != parts[i].stage) && (parts[0].stage->e == parts[i].stage->e);
    }
    return ok;
}

/**
 * @brief Whether any part of a frame owes one.
 * @param parts The parts, each with a stage.
 * @param n     How many.
 * @return true when one does.
 */
static bool parts_owed(const kode_stage_part_t parts[], uint32_t n)
{
    bool owed = false;

    for ( uint32_t i = 0U; i < n; i++ )
    {
        if ( kode_stage_owed(parts[i].stage) )
        {
            owed = true;
        }
    }
    return owed;
}

/**
 * @brief The whole mask's size for a frame: the largest of the glass and
 *        every part, so no part of the frame asks it larger than an earlier
 *        part named it.
 * @param b     The frame being built.
 * @param parts The parts, each with a stage.
 * @param n     How many.
 * @param dst   Where the frame draws.
 */
static void whole_size(build_t *b, const kode_stage_part_t parts[], uint32_t n, const kode_stage_dst_t *dst)
{
    b->whole_w = (uint32_t)dst->pic.w;
    b->whole_h = (uint32_t)dst->pic.h;
    for ( uint32_t i = 0U; i < n; i++ )
    {
        const kstage_t *const k = parts[i].stage->stage;

        if ( (k->w * k->h) > (b->whole_w * b->whole_h) )
        {
            b->whole_w = k->w;
            b->whole_h = k->h;
        }
    }
}

kode_status_t kode_stage_frame(const kode_stage_part_t parts[], uint32_t n, const kode_stage_dst_t *dst,
                               kdrv_compose_frame_t *out, kode_stage_why_t *why)
{
    build_t b;

    (void)memset(&b, 0, sizeof(b));
    b.f = out;
    if ( !frame_args_ok(parts, n, dst, out) )
    {
        b.why = KODE_STAGE_WHY_ARGS;
    }
    else if ( !parts_owed(parts, n) )
    {
        b.why      = KODE_STAGE_WHY_SAME;
        out->count = 0U;
    }
    else
    {
        kstage_fit_t   fit;
        uint32_t const most = KDRV_COMPOSE_FRAME_MAX - (uint32_t)dst->spare;

        (void)memset(&fit, 0, sizeof(fit));
        b.s = parts[0].stage;
        whole_size(&b, parts, n, dst);
        /* Once a frame, never a part: a shared mask any part of this frame
         * names is not written over until the next one. */
        b.s->e->frame_no++;

        bool const small = build_begin(&b, dst, &fit);

        part_draw(&b, &parts[0], most, small, &fit, dst);
        for ( uint32_t i = 1U; (i < n) && (KODE_STAGE_WHY_NONE == b.why); i++ )
        {
            const kstage_t *const k = parts[i].stage->stage;

            b.s    = parts[i].stage;
            b.into = (uint8_t)KDRV_COMPOSE_INTO_DST;
            if ( (k->w != (uint32_t)dst->pic.w) || (k->h != (uint32_t)dst->pic.h) )
            {
                refuse(&b, KODE_STAGE_WHY_SIDE);
            }
            else
            {
                /* Drawn over the parts before it: no background of its own. */
                (void)kstage_set_bg_shown(b.s->stage, false);
                part_draw(&b, &parts[i], most, false, &fit, dst);
            }
        }
        frame_end(&b);
        for ( uint32_t i = 0U; (i < n) && (KODE_STAGE_WHY_NONE == b.why); i++ )
        {
            kstage_changed_clear(parts[i].stage->stage);
            parts[i].stage->force = false;
        }
    }
    if ( NULL != why )
    {
        *why = b.why;
    }
    return status_of(b.why);
}
