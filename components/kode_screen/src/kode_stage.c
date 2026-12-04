/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage.c
 * @brief A screen's stage and its frame as accelerator passes, with no LVGL.
 *
 * A frame is built in one walk of the stage (kstage_item_next()). The
 * scratch picture's size is known only at the walk's end, so a blend that
 * reads it is written with no source (SCRATCH_SRC) and given the picture
 * once it is held.
 */
#include "kode_stage.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "kdrv_compose.h"
#include "khal_system.h"
#include "kode.h"
#include "kstage_compose.h"
#include "kstage_item.h"
#include "kstage_px.h"

#define STAGE_ALIGN    8U          /**< Alignment asked for the engine's and a stage's own block. */
#define BLOCK_ALIGN    4U          /**< Alignment asked for a node's block: a BGRA8888 pixel. */
#define SCRATCH_SRC    NULL        /**< The source of a blend that reads the scratch picture, until it is held. */
#define CLEAR          0x00000000U /**< A fill's colour that clears a BGRA8888 picture: alpha 0. */
#define OPAQUE_ARGB    0xFF000000U /**< A fill's alpha: whole. */
#define RGB_MASK       0x00FFFFFFU /**< The 0xRRGGBB of a colour. */
#define FX_ROUND       0.5f        /**< Rounds a 16.16 conversion to nearest; half a circle's box is its radius. */
#define ROOM_SIDES     4U          /**< The glass round a smaller stage's picture: above, below, left, right. */

_Static_assert(KODE_STAGE_NODES == KSTAGE_NODES_MAX, "a screen holds the nodes one stage holds");
_Static_assert(KDRV_COMPOSE_NODES == KSTAGE_NODES_MAX, "a frame counts its passes for every node a stage holds");
_Static_assert(KSTAGE_TEX_KEY_MAX >= KODE_FILE_PATH_MAX, "a texture's key holds any path the file layer takes");
_Static_assert(KSTAGE_DRAW_LIMIT < (float)INT16_MAX, "a landing inside the drawing window is a pass's int16_t");

/** @brief What a node's block holds. */
typedef enum {
    HOLD_NONE = 0, /**< Nothing. */
    HOLD_CIRCLE,   /**< A circle's mask. */
    HOLD_LINE,     /**< A line's mask. */
    HOLD_LABEL,    /**< A label's mask, mirrored, turned and scaled to its box. */
    HOLD_TURNED,   /**< A sprite mirrored and turned by its angle, at its own scale. */
    HOLD_CANVAS    /**< A copy of a canvas's pixels. */
} hold_t;

/** @brief What a node's block was drawn from: the same key needs no new block. */
typedef struct {
    hold_t   hold;   /**< What it holds. */
    uint32_t tex;    /**< The texture it was drawn from. */
    uint32_t w;      /**< Its width in pixels. */
    uint32_t h;      /**< Its height. */
    int32_t  a;      /**< A circle's radius in 16.16; a line's run across in pixels. */
    int32_t  b;      /**< A line's run down in pixels. */
    float    deg;    /**< The angle it is turned by. */
    bool     across; /**< Mirrored left for right. */
    bool     down;   /**< Mirrored top for bottom. */
} block_key_t;

/** @brief A node's block. */
typedef struct {
    uint32_t    node;   /**< The node it belongs to; KSTAGE_NODE_NONE for none. */
    void       *px;     /**< The pixels, from khal_alloc_psram(). */
    block_key_t key;    /**< What they hold. */
} node_block_t;

/** @brief A picture of the engine's, kept between frames and grown when a frame needs more. */
typedef struct {
    uint8_t *px;    /**< From khal_alloc_psram(), a cache line's multiple; NULL for none. */
    uint32_t bytes; /**< Its size, a multiple of KDRV_COMPOSE_ALIGN. */
} engine_pic_t;

struct kode_stages {
    kstage_tex_table_t tex;     /**< Every screen's textures. */
    uint32_t           stages;  /**< Stages made and not freed. */
    engine_pic_t       pic;     /**< The stage's picture, RGB565, for a stage of another size than the glass. */
    engine_pic_t       scratch; /**< The scratch picture, BGRA8888. */
    engine_pic_t       solid;   /**< A mask whole everywhere, A8: written whole when it is made. */
};

struct kode_stage {
    kode_stages_t *e;                       /**< Its engine. */
    kstage_t      *stage;                   /**< Its nodes. */
    bool           force;                   /**< The next frame is made whatever changed. */
    node_block_t   block[KSTAGE_NODES_MAX]; /**< Each place's block. */
};

/** @brief A frame being built. */
typedef struct {
    kode_stage_t         *s;       /**< The stage. */
    kdrv_compose_frame_t *f;       /**< The frame. */
    uint32_t              limit;   /**< Passes it may hold. */
    uint8_t               into;    /**< Where the stage is drawn. */
    uint8_t               sc_into; /**< The scratch picture's @c into. */
    uint32_t              sc_w;    /**< The scratch picture's width: the widest block through it. */
    uint32_t              sc_h;    /**< Its height. */
    bool                  over;    /**< A pass did not fit. */
    kode_stage_why_t      why;     /**< The first refusal; KODE_STAGE_WHY_NONE for none. */
} build_t;

/* ---- Pictures ---- */

/**
 * @brief Hold an engine picture of at least @p need bytes; its pixels are not kept.
 * @param p    The picture.
 * @param need Bytes.
 * @return false with no PSRAM, with no picture held.
 */
static bool pic_hold(engine_pic_t *p, uint32_t need)
{
    uint32_t const bytes = ((need + KDRV_COMPOSE_ALIGN) - 1U) & ~(KDRV_COMPOSE_ALIGN - 1U);
    bool           ok    = (p->bytes >= bytes) && (NULL != p->px);

    if ( !ok )
    {
        khal_free(p->px);
        p->px    = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)bytes);
        p->bytes = 0U;
        if ( NULL != p->px )
        {
            p->bytes = bytes;
            ok       = true;
        }
    }
    return ok;
}

/**
 * @brief Give an engine picture back.
 * @param p The picture.
 */
static void pic_drop(engine_pic_t *p)
{
    khal_free(p->px);
    p->px    = NULL;
    p->bytes = 0U;
}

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

    /* cppcheck-suppress misra-c2012-11.8 ; a source is only read: the picture type serves both */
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

/**
 * @brief Whether the accelerator reads a picture of a size.
 * @param w Width.
 * @param h Height.
 * @return true for 1 to KDRV_COMPOSE_SIDE_MAX on both sides.
 */
static bool side_ok(uint32_t w, uint32_t h)
{
    return (0U != w) && (0U != h) && (KDRV_COMPOSE_SIDE_MAX >= w) && (KDRV_COMPOSE_SIDE_MAX >= h);
}

/* ---- The engine and its stages ---- */

kode_stages_t *kode_stages_create(void)
{
    kode_stages_t *const e = (kode_stages_t *)khal_alloc_psram(STAGE_ALIGN, sizeof(kode_stages_t));

    if ( NULL != e )
    {
        (void)memset(e, 0, sizeof(*e));
        kstage_tex_init(&e->tex);
    }
    return e;
}

kode_status_t kode_stages_delete(kode_stages_t *e)
{
    kode_status_t st = KODE_OK;

    if ( NULL != e )
    {
        if ( 0U != e->stages )
        {
            st = KODE_DENIED;
        }
        else
        {
            pic_drop(&e->pic);
            pic_drop(&e->scratch);
            pic_drop(&e->solid);
            khal_free(e);
        }
    }
    return st;
}

kstage_tex_table_t *kode_stages_tex(kode_stages_t *e)
{
    kstage_tex_table_t *t = NULL;

    if ( NULL != e )
    {
        t = &e->tex;
    }
    return t;
}

kode_stage_t *kode_stage_make(kode_stages_t *e, uint32_t w, uint32_t h)
{
    kode_stage_t *s = NULL;

    if ( NULL != e )
    {
        s = (kode_stage_t *)khal_alloc_psram(STAGE_ALIGN, sizeof(kode_stage_t));
    }
    if ( NULL != s )
    {
        (void)memset(s, 0, sizeof(*s));
        s->e     = e;
        s->stage = kstage_create(w, h);
        if ( NULL == s->stage )
        {
            khal_free(s);
            s = NULL;
        }
        else
        {
            e->stages++;
        }
    }
    return s;
}

/**
 * @brief Free one place's block.
 * @param b The block.
 */
static void block_drop(node_block_t *b)
{
    khal_free(b->px);
    (void)memset(b, 0, sizeof(*b));
    b->node = KSTAGE_NODE_NONE;
}

void kode_stage_free(kode_stage_t *s)
{
    if ( NULL != s )
    {
        for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
        {
            block_drop(&s->block[i]);
        }
        (void)kstage_delete(s->stage, &s->e->tex);
        s->e->stages--;
        khal_free(s);
    }
}

const kstage_t *kode_stage_read(const kode_stage_t *s)
{
    const kstage_t *k = NULL;

    if ( NULL != s )
    {
        k = s->stage;
    }
    return k;
}

const void *kode_stage_block(const kode_stage_t *s, uint32_t node)
{
    const void *px = NULL;

    if ( (NULL != s) && (KSTAGE_NODE_NONE != node) )
    {
        for ( uint32_t i = 0U; (i < KSTAGE_NODES_MAX) && (NULL == px); i++ )
        {
            if ( node == s->block[i].node )
            {
                px = s->block[i].px;
            }
        }
    }
    return px;
}

void kode_stage_redraw_all(kode_stage_t *s)
{
    if ( NULL != s )
    {
        s->force = true;
    }
}

/* ---- The setters: kstage's, with the engine's table ---- */

/**
 * @brief The stage of a kode_stage_t.
 * @param s The kode_stage_t, or NULL.
 * @return Its kstage_t; NULL for a NULL one, which every kstage call refuses.
 */
static kstage_t *stage_of(kode_stage_t *s)
{
    kstage_t *k = NULL;

    if ( NULL != s )
    {
        k = s->stage;
    }
    return k;
}

kode_status_t kode_stage_set_size(kode_stage_t *s, uint32_t w, uint32_t h)
{
    return kstage_set_size(stage_of(s), w, h);
}

kode_status_t kode_stage_set_bg_rgb(kode_stage_t *s, uint32_t rgb)
{
    return kstage_set_bg_rgb(stage_of(s), rgb);
}

kode_status_t kode_stage_set_bg_tex(kode_stage_t *s, uint32_t id)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        st = kstage_set_bg_tex(s->stage, &s->e->tex, id);
    }
    return st;
}

kode_status_t kode_stage_add(kode_stage_t *s, kstage_kind_t kind, uint32_t parent, uint32_t *node)
{
    return kstage_node_add(stage_of(s), kind, parent, node);
}

kode_status_t kode_stage_remove(kode_stage_t *s, uint32_t node)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        st = kstage_node_remove(s->stage, &s->e->tex, node);
        /* The node's children went with it: every block whose node is gone goes too. */
        for ( uint32_t i = 0U; (KODE_OK == st) && (i < KSTAGE_NODES_MAX); i++ )
        {
            node_block_t *const b = &s->block[i];

            if ( (KSTAGE_NODE_NONE != b->node) && (NULL == kstage_node_get(s->stage, b->node)) )
            {
                block_drop(b);
            }
        }
    }
    return st;
}

kode_status_t kode_stage_set_pos(kode_stage_t *s, uint32_t node, float x, float y)
{
    return kstage_node_set_pos(stage_of(s), node, x, y);
}

kode_status_t kode_stage_set_visible(kode_stage_t *s, uint32_t node, bool visible)
{
    return kstage_node_set_visible(stage_of(s), node, visible);
}

kode_status_t kode_stage_set_layer(kode_stage_t *s, uint32_t node, int32_t layer)
{
    return kstage_node_set_layer(stage_of(s), node, layer);
}

kode_status_t kode_stage_set_parent(kode_stage_t *s, uint32_t node, uint32_t parent)
{
    return kstage_node_set_parent(stage_of(s), node, parent);
}

kode_status_t kode_stage_set_scale(kode_stage_t *s, uint32_t node, float scale)
{
    return kstage_node_set_scale(stage_of(s), node, scale);
}

kode_status_t kode_stage_set_mirror(kode_stage_t *s, uint32_t node, bool across, bool down)
{
    return kstage_node_set_mirror(stage_of(s), node, across, down);
}

kode_status_t kode_stage_set_turn(kode_stage_t *s, uint32_t node, float deg)
{
    return kstage_node_set_turn(stage_of(s), node, deg);
}

kode_status_t kode_stage_set_opacity(kode_stage_t *s, uint32_t node, uint8_t opacity)
{
    return kstage_node_set_opacity(stage_of(s), node, opacity);
}

kode_status_t kode_stage_set_rgb(kode_stage_t *s, uint32_t node, uint32_t rgb)
{
    return kstage_node_set_rgb(stage_of(s), node, rgb);
}

kode_status_t kode_stage_set_shape(kode_stage_t *s, uint32_t node, float w, float h)
{
    return kstage_node_set_size(stage_of(s), node, w, h);
}

kode_status_t kode_stage_set_radius(kode_stage_t *s, uint32_t node, float r)
{
    return kstage_node_set_radius(stage_of(s), node, r);
}

kode_status_t kode_stage_set_texture(kode_stage_t *s, uint32_t node, uint32_t id)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        st = kstage_node_set_texture(s->stage, &s->e->tex, node, id);
    }
    return st;
}

kode_status_t kode_stage_set_canvas(kode_stage_t *s, uint32_t node, const kstage_canvas_t *c)
{
    return kstage_node_set_canvas(stage_of(s), node, c);
}

kode_status_t kode_stage_redraw(kode_stage_t *s, uint32_t node)
{
    return kstage_node_redraw(stage_of(s), node);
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
 * @param x First column, 0 or more.
 * @param y First row, 0 or more.
 * @param w Columns.
 * @param h Rows.
 * @return The block.
 */
static kdrv_compose_rect_t rect_of(int32_t x, int32_t y, int32_t w, int32_t h)
{
    kdrv_compose_rect_t r;

    r.x = (uint16_t)x;
    r.y = (uint16_t)y;
    r.w = (uint16_t)w;
    r.h = (uint16_t)h;
    return r;
}

/**
 * @brief Add a pass to the frame, or note that it did not fit.
 * @param b The frame being built.
 * @param p The pass.
 */
static void push(build_t *b, const kdrv_compose_pass_t *p)
{
    if ( (uint32_t)b->f->count < b->limit )
    {
        b->f->pass[b->f->count] = *p;
        b->f->count++;
    }
    else
    {
        b->over = true;
    }
}

/**
 * @brief Fill a block of the stage with one opaque colour.
 * @param b    The frame being built.
 * @param into The picture written.
 * @param at   The block.
 * @param rgb  0xRRGGBB.
 */
static void fill(build_t *b, uint8_t into, const kstage_px_rect_t *at, uint32_t rgb)
{
    kdrv_compose_pass_t p = pass_new((uint8_t)KDRV_COMPOSE_PASS_FILL, into);

    p.from   = rect_of(0, 0, at->w, at->h);
    p.x      = (int16_t)at->x;
    p.y      = (int16_t)at->y;
    p.clip   = rect_of(at->x, at->y, at->w, at->h);
    p.colour = OPAQUE_ARGB | (rgb & RGB_MASK);
    push(b, &p);
}

/**
 * @brief Blend a picture landing at a point of the stage, as much of it as a clip shows.
 * @param b    The frame being built.
 * @param src  The picture: a texture, a node's block, a canvas's copy, the solid mask.
 * @param to   Where its top-left corner lands; only its @c x and @c y are read.
 * @param clip The stage pixels it may write.
 * @param item The item, for its opacity and colour.
 */
static void blend(build_t *b, const kdrv_compose_pic_t *src, const kstage_px_rect_t *to,
                  const kstage_px_rect_t *clip, const kstage_item_t *item)
{
    int32_t x0 = to->x;
    int32_t y0 = to->y;
    int32_t x1 = to->x + (int32_t)src->w;
    int32_t y1 = to->y + (int32_t)src->h;

    if ( clip->x > x0 )
    {
        x0 = clip->x;
    }
    if ( clip->y > y0 )
    {
        y0 = clip->y;
    }
    if ( (clip->x + clip->w) < x1 )
    {
        x1 = clip->x + clip->w;
    }
    if ( (clip->y + clip->h) < y1 )
    {
        y1 = clip->y + clip->h;
    }
    if ( (x0 < x1) && (y0 < y1) )
    {
        kdrv_compose_pass_t p = pass_new((uint8_t)KDRV_COMPOSE_PASS_BLEND, b->into);

        p.src    = *src;
        p.from   = rect_of(x0 - to->x, y0 - to->y, x1 - x0, y1 - y0);
        p.x      = (int16_t)x0;
        p.y      = (int16_t)y0;
        p.clip   = rect_of(x0, y0, x1 - x0, y1 - y0);
        p.opa    = item->opacity;
        p.colour = item->rgb & RGB_MASK;
        push(b, &p);
    }
}

/**
 * @brief A scale in sixteenths that lands @p n pixels on about @p want.
 * @param want Pixels wanted, 1 or more.
 * @param n    Pixels of the source, 1 or more.
 * @return want * 16 / n, rounded to nearest.
 */
static uint32_t sixteenths(int32_t want, uint32_t n)
{
    uint64_t const num = ((uint64_t)(uint32_t)want * KDRV_COMPOSE_SCALE_ONE) + ((uint64_t)n / 2U);

    return (uint32_t)(num / (uint64_t)n);
}

/**
 * @brief Land a picture scaled, quarter-turned and mirrored through the
 *        scratch picture: a copy into it, then a blend of it.
 *
 * The turn and the mirror are the stage's: mirrored first, then turned
 * clockwise. The accelerator turns counter-clockwise and mirrors after the
 * turn, so the turn is counted the other way and, after an odd one, the two
 * mirrors change places.
 *
 * @param b    The frame being built.
 * @param src  The picture, RGB565 or BGRA8888.
 * @param item The item: its quarter turns, mirror, landing, clip, opacity.
 * @param turns Quarter turns clockwise.
 * @param mirror true to mirror as the item says; false for none.
 */
static void through_scratch(build_t *b, const kdrv_compose_pic_t *src, const kstage_item_t *item,
                            uint8_t turns, bool mirror)
{
    uint8_t const q      = (uint8_t)((KDRV_COMPOSE_TURNS - (uint32_t)turns) % KDRV_COMPOSE_TURNS);
    bool const    odd    = (0U != (q & 1U));
    bool          mx     = mirror && item->across;
    bool          my     = mirror && item->down;
    uint32_t      sx     = 0U;
    uint32_t      sy     = 0U;

    if ( odd )
    {
        bool const t = mx;

        mx = my;
        my = t;
        sx = sixteenths(item->to.h, src->w);
        sy = sixteenths(item->to.w, src->h);
    }
    else
    {
        sx = sixteenths(item->to.w, src->w);
        sy = sixteenths(item->to.h, src->h);
    }

    if ( (KDRV_COMPOSE_SCALE_MAX < sx) || (KDRV_COMPOSE_SCALE_MAX < sy) )
    {
        refuse(b, KODE_STAGE_WHY_SCALE);
    }
    else if ( (0U != sx) && (0U != sy) )
    {
        kdrv_compose_rect_t const whole = rect_of(0, 0, (int32_t)src->w, (int32_t)src->h);
        uint32_t                  lw    = kdrv_compose_scaled(src->w, (uint16_t)sx);
        uint32_t                  lh    = kdrv_compose_scaled(src->h, (uint16_t)sy);

        if ( odd )
        {
            /* An odd turn lands the block as tall as it was wide. */
            uint32_t const t = lw;

            lw = lh;
            lh = t;
        }

        /* What of the landed block the stage shows. */
        int32_t x0 = item->to.x;
        int32_t y0 = item->to.y;
        int32_t x1 = item->to.x + (int32_t)lw;
        int32_t y1 = item->to.y + (int32_t)lh;

        if ( item->clip.x > x0 )
        {
            x0 = item->clip.x;
        }
        if ( item->clip.y > y0 )
        {
            y0 = item->clip.y;
        }
        if ( (item->clip.x + item->clip.w) < x1 )
        {
            x1 = item->clip.x + item->clip.w;
        }
        if ( (item->clip.y + item->clip.h) < y1 )
        {
            y1 = item->clip.y + item->clip.h;
        }
        if ( (x0 < x1) && (y0 < y1) )
        {
            int32_t const        vw = x1 - x0;
            int32_t const        vh = y1 - y0;
            kdrv_compose_pass_t  p  = pass_new((uint8_t)KDRV_COMPOSE_PASS_COPY, b->sc_into);

            if ( (uint32_t)vw > b->sc_w )
            {
                b->sc_w = (uint32_t)vw;
            }
            if ( (uint32_t)vh > b->sc_h )
            {
                b->sc_h = (uint32_t)vh;
            }
            if ( (x0 != item->to.x) || (y0 != item->to.y) || ((uint32_t)vw != lw) ||
                 ((uint32_t)vh != lh) )
            {
                /* Cut by the stage's edge: the copy may stop short of the
                 * block by part of a scaled pixel, so the block starts clear. */
                kdrv_compose_pass_t c = pass_new((uint8_t)KDRV_COMPOSE_PASS_FILL, b->sc_into);

                c.from   = rect_of(0, 0, vw, vh);
                c.clip   = c.from;
                c.colour = CLEAR;
                push(b, &c);
            }
            p.src   = *src;
            p.from  = whole;
            p.x     = (int16_t)(item->to.x - x0);
            p.y     = (int16_t)(item->to.y - y0);
            p.sx    = (uint16_t)sx;
            p.sy    = (uint16_t)sy;
            p.turns = q;
            if ( mx )
            {
                p.flags |= (uint8_t)KDRV_COMPOSE_MIRROR_X;
            }
            if ( my )
            {
                p.flags |= (uint8_t)KDRV_COMPOSE_MIRROR_Y;
            }
            p.clip = rect_of(0, 0, vw, vh);
            push(b, &p);

            kdrv_compose_pass_t m = pass_new((uint8_t)KDRV_COMPOSE_PASS_BLEND, b->into);

            m.src.px  = SCRATCH_SRC;
            m.src.fmt = (uint8_t)KDRV_COMPOSE_FMT_BGRA8888;
            m.from    = rect_of(0, 0, vw, vh);
            m.x       = (int16_t)x0;
            m.y       = (int16_t)y0;
            m.clip    = rect_of(x0, y0, vw, vh);
            m.opa     = item->opacity;
            push(b, &m);
        }
    }
}

/**
 * @brief Land a picture: a blend when it lands as it is, else through the scratch picture.
 * @param b      The frame being built.
 * @param src    The picture.
 * @param item   The item.
 * @param turns  Quarter turns clockwise still to make.
 * @param mirror Whether the item's mirror is still to make.
 */
static void land(build_t *b, const kdrv_compose_pic_t *src, const kstage_item_t *item, uint8_t turns,
                 bool mirror)
{
    bool const as_is = (KSTAGE_TURN_0 == turns) && (!mirror || (!item->across && !item->down)) &&
                       ((uint32_t)item->to.w == src->w) && ((uint32_t)item->to.h == src->h);

    if ( as_is )
    {
        blend(b, src, &item->to, &item->clip, item);
    }
    else
    {
        through_scratch(b, src, item, turns, mirror);
    }
}

/* ---- Node blocks ---- */

/**
 * @brief Whether two block keys are the same.
 * @param a One.
 * @param b The other.
 * @return true when a block drawn for one holds the other.
 */
static bool key_same(const block_key_t *a, const block_key_t *b)
{
    return (a->hold == b->hold) && (a->tex == b->tex) && (a->w == b->w) && (a->h == b->h) &&
           (a->a == b->a) && (a->b == b->b) && (a->across == b->across) && (a->down == b->down) &&
           !(a->deg < b->deg) && !(a->deg > b->deg);
}

/**
 * @brief A block for an item's node, held for a key.
 * @param b     The frame being built.
 * @param item  The item.
 * @param key   What the block is to hold.
 * @param bytes Its size.
 * @param fresh Receives true when it is new and must be drawn.
 * @return The block's pixels; NULL with no PSRAM, the refusal noted.
 */
static void *block_for(build_t *b, const kstage_item_t *item, const block_key_t *key, uint32_t bytes,
                       bool *fresh)
{
    node_block_t *const nb = &b->s->block[item->place];

    *fresh = (nb->node != item->node) || (NULL == nb->px) || !key_same(&nb->key, key);
    if ( *fresh )
    {
        block_drop(nb);
        nb->px = khal_alloc_psram(BLOCK_ALIGN, (size_t)bytes);
        if ( NULL == nb->px )
        {
            refuse(b, KODE_STAGE_WHY_MEMORY);
        }
        else
        {
            (void)memset(nb->px, 0, (size_t)bytes);
            nb->node = item->node;
            nb->key  = *key;
        }
    }
    return nb->px;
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
 * @brief A circle: its mask in its colour.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_circle(build_t *b, const kstage_item_t *item)
{
    block_key_t key;
    bool        fresh = false;

    (void)memset(&key, 0, sizeof(key));
    key.hold = HOLD_CIRCLE;
    key.w    = (uint32_t)item->to.w;
    key.h    = (uint32_t)item->to.h;
    key.a    = fx_of(item->box.w * FX_ROUND);
    if ( !side_ok(key.w, key.h) )
    {
        refuse(b, KODE_STAGE_WHY_SIDE);
    }
    else
    {
        void *const px = block_for(b, item, &key, key.w * key.h, &fresh);

        if ( NULL != px )
        {
            kstage_px_pic_t const mask = { px, key.w, key.h, KSTAGE_FMT_A8 };

            if ( fresh )
            {
                int32_t const c = (item->to.w / 2) * KSTAGE_FX_ONE;

                kstage_px_circle_mask(&mask, c, c, key.a);
            }
            kdrv_compose_pic_t const pic = pic_of(px, key.w, key.h, (uint8_t)KDRV_COMPOSE_FMT_A8);

            blend(b, &pic, &item->to, &item->clip, item);
        }
    }
}

/**
 * @brief A line: its mask in its colour.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_line(build_t *b, const kstage_item_t *item)
{
    int32_t const x0 = (int32_t)floorf(item->ends.x0) - item->to.x;
    int32_t const y0 = (int32_t)floorf(item->ends.y0) - item->to.y;
    int32_t const x1 = (int32_t)floorf(item->ends.x1) - item->to.x;
    int32_t const y1 = (int32_t)floorf(item->ends.y1) - item->to.y;
    block_key_t   key;
    bool          fresh = false;

    (void)memset(&key, 0, sizeof(key));
    key.hold = HOLD_LINE;
    key.w    = (uint32_t)item->to.w;
    key.h    = (uint32_t)item->to.h;
    key.a    = x1 - x0;
    key.b    = y1 - y0;
    if ( !side_ok(key.w, key.h) )
    {
        refuse(b, KODE_STAGE_WHY_SIDE);
    }
    else
    {
        void *const px = block_for(b, item, &key, key.w * key.h, &fresh);

        if ( NULL != px )
        {
            kstage_px_pic_t const mask = { px, key.w, key.h, KSTAGE_FMT_A8 };

            if ( fresh )
            {
                int32_t const half = KSTAGE_FX_ONE / 2;

                /* Through the centres of the two end pixels; ends in one pixel mark it. */
                if ( (0 == key.a) && (0 == key.b) )
                {
                    ((uint8_t *)px)[0] = (uint8_t)KSTAGE_OPAQUE;
                }
                kstage_px_line_mask(&mask, (x0 * KSTAGE_FX_ONE) + half, (y0 * KSTAGE_FX_ONE) + half,
                                    (x1 * KSTAGE_FX_ONE) + half, (y1 * KSTAGE_FX_ONE) + half);
            }
            kdrv_compose_pic_t const pic = pic_of(px, key.w, key.h, (uint8_t)KDRV_COMPOSE_FMT_A8);

            blend(b, &pic, &item->to, &item->clip, item);
        }
    }
}

/**
 * @brief A texture as a source the pixel loops read.
 * @param t The texture.
 * @return Its pixels as a source.
 */
static kstage_px_src_t src_of(const kstage_tex_t *t)
{
    kstage_px_src_t src;

    src.px     = t->pixels;
    src.w      = t->w;
    src.h      = t->h;
    src.stride = t->w;
    src.fmt    = t->fmt;
    return src;
}

/**
 * @brief A label not drawn as it is: its mask mirrored, turned and scaled into a block of its landing's size.
 * @param b    The frame being built.
 * @param item The item.
 * @param t    Its texture.
 */
static void draw_label(build_t *b, const kstage_item_t *item, const kstage_tex_t *t)
{
    block_key_t key;
    bool        fresh = false;

    (void)memset(&key, 0, sizeof(key));
    key.hold   = HOLD_LABEL;
    key.tex    = item->tex;
    key.w      = (uint32_t)item->to.w;
    key.h      = (uint32_t)item->to.h;
    key.deg    = item->deg;
    key.across = item->across;
    key.down   = item->down;
    if ( !side_ok(key.w, key.h) )
    {
        refuse(b, KODE_STAGE_WHY_SIDE);
    }
    else
    {
        void *const px = block_for(b, item, &key, key.w * key.h, &fresh);

        if ( NULL != px )
        {
            if ( fresh )
            {
                kstage_px_pic_t const out = { px, key.w, key.h, KSTAGE_FMT_A8 };
                kstage_px_src_t const src = src_of(t);

                kstage_px_turn(&out, &src, item->across, item->down, item->deg);
            }
            kdrv_compose_pic_t const pic = pic_of(px, key.w, key.h, (uint8_t)KDRV_COMPOSE_FMT_A8);

            blend(b, &pic, &item->to, &item->clip, item);
        }
    }
}

/**
 * @brief A sprite turned by an angle that is no quarter turn: its block,
 *        mirrored and turned at its own scale, then landed at the node's.
 * @param b    The frame being built.
 * @param item The item.
 * @param t    Its texture.
 */
static void draw_turned(build_t *b, const kstage_item_t *item, const kstage_tex_t *t)
{
    block_key_t key;
    bool        fresh = false;
    uint32_t    w     = 0U;
    uint32_t    h     = 0U;

    (void)memset(&key, 0, sizeof(key));
    key.hold   = HOLD_TURNED;
    key.tex    = item->tex;
    key.deg    = item->deg;
    key.across = item->across;
    key.down   = item->down;
    if ( !kstage_px_turned_size(t->w, t->h, item->deg, 1.0f, &w, &h) || !side_ok(w, h) )
    {
        refuse(b, KODE_STAGE_WHY_SIDE);
    }
    else
    {
        key.w = w;
        key.h = h;

        void *const px = block_for(b, item, &key, w * h * KSTAGE_BGRA_BYTES, &fresh);

        if ( NULL != px )
        {
            if ( fresh )
            {
                kstage_px_pic_t const out = { px, w, h, KSTAGE_FMT_BGRA8888 };
                kstage_px_src_t const src = src_of(t);

                kstage_px_turn(&out, &src, item->across, item->down, item->deg);
            }
            kdrv_compose_pic_t const pic = pic_of(px, w, h, (uint8_t)KDRV_COMPOSE_FMT_BGRA8888);

            land(b, &pic, item, (uint8_t)KSTAGE_TURN_0, false);
        }
    }
}

/**
 * @brief A texture item: the background's, a sprite's or a label's.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_texture(build_t *b, const kstage_item_t *item)
{
    const kstage_tex_t *const t = kstage_tex_get(&b->s->e->tex, item->tex);

    if ( NULL == t )
    {
        /* The walk handed a held texture: nothing to draw. */
    }
    else if ( item->plain || (KSTAGE_FMT_A8 != t->fmt) )
    {
        if ( item->free )
        {
            draw_turned(b, item, t);
        }
        else if ( !side_ok(t->w, t->h) )
        {
            refuse(b, KODE_STAGE_WHY_SIDE);
        }
        else
        {
            kdrv_compose_pic_t const pic = pic_of(t->pixels, t->w, t->h, fmt_of(t->fmt));

            land(b, &pic, item, item->turns, true);
        }
    }
    else
    {
        draw_label(b, item, t);
    }
}

/**
 * @brief A canvas: a copy of its owner's pixels, taken under the owner's lock, landed.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_canvas(build_t *b, const kstage_item_t *item)
{
    const kstage_node_t *const n = kstage_node_get(b->s->stage, item->node);
    block_key_t                key;
    bool                       fresh = false;

    (void)memset(&key, 0, sizeof(key));
    key.hold = HOLD_CANVAS;
    key.w    = item->src_w;
    key.h    = item->src_h;
    if ( (NULL == n) || !side_ok(key.w, key.h) )
    {
        refuse(b, KODE_STAGE_WHY_SIDE);
    }
    else
    {
        void *const px = block_for(b, item, &key, key.w * key.h * KSTAGE_RGB565_BYTES, &fresh);

        if ( NULL != px )
        {
            const kstage_canvas_t *const c   = &n->canvas;
            uint16_t *const              row = (uint16_t *)px;

            if ( NULL != c->lock )
            {
                c->lock(c->ctx, true);
            }
            for ( uint32_t y = 0U; y < key.h; y++ )
            {
                (void)memcpy(&row[(size_t)y * key.w], &c->px[(size_t)y * c->stride],
                             (size_t)key.w * KSTAGE_RGB565_BYTES);
            }
            if ( NULL != c->lock )
            {
                c->lock(c->ctx, false);
            }
            kdrv_compose_pic_t const pic = pic_of(px, key.w, key.h, (uint8_t)KDRV_COMPOSE_FMT_RGB565);

            land(b, &pic, item, item->turns, true);
        }
    }
}

/**
 * @brief A fill item: the background's colour, or a rectangle.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_fill(build_t *b, const kstage_item_t *item)
{
    if ( KSTAGE_OPAQUE == item->opacity )
    {
        fill(b, b->into, &item->clip, item->rgb);
    }
    else
    {
        kode_stages_t *const e    = b->s->e;
        uint32_t const       need = b->s->stage->w * b->s->stage->h;

        /* A fill paints opaque: a see-through rectangle is the whole mask in its colour. */
        if ( (e->solid.bytes < need) && pic_hold(&e->solid, need) )
        {
            (void)memset(e->solid.px, (int32_t)KSTAGE_OPAQUE, (size_t)e->solid.bytes);
        }
        if ( e->solid.bytes < need )
        {
            refuse(b, KODE_STAGE_WHY_MEMORY);
        }
        else
        {
            kdrv_compose_pic_t const pic = pic_of(e->solid.px, (uint32_t)item->clip.w,
                                                  (uint32_t)item->clip.h,
                                                  (uint8_t)KDRV_COMPOSE_FMT_A8);

            blend(b, &pic, &item->clip, &item->clip, item);
        }
    }
}

/**
 * @brief The passes of one item.
 * @param b    The frame being built.
 * @param item The item.
 */
static void draw_item(build_t *b, const kstage_item_t *item)
{
    switch ( item->kind )
    {
        case KSTAGE_ITEM_FILL:
            draw_fill(b, item);
            break;
        case KSTAGE_ITEM_TEX:
            draw_texture(b, item);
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
    const kstage_t *const    k = b->s->stage;
    int32_t const            x1 = fit->x + (int32_t)fit->w;
    int32_t const            y1 = fit->y + (int32_t)fit->h;
    kstage_px_rect_t         room[ROOM_SIDES];
    kdrv_compose_rect_t      whole;
    kdrv_compose_pass_t      p  = pass_new((uint8_t)KDRV_COMPOSE_PASS_COPY, (uint8_t)KDRV_COMPOSE_INTO_DST);
    kdrv_compose_pic_t const pic = pic_of(b->s->e->pic.px, k->w, k->h, (uint8_t)KDRV_COMPOSE_FMT_RGB565);

    room[0] = px_rect(0, 0, (int32_t)gw, fit->y);
    room[1] = px_rect(0, y1, (int32_t)gw, (int32_t)gh - y1);
    room[2] = px_rect(0, fit->y, fit->x, (int32_t)fit->h);
    room[3] = px_rect(x1, fit->y, (int32_t)gw - x1, (int32_t)fit->h);
    for ( uint32_t i = 0U; i < ROOM_SIDES; i++ )
    {
        if ( (0 < room[i].w) && (0 < room[i].h) )
        {
            fill(b, (uint8_t)KDRV_COMPOSE_INTO_DST, &room[i], k->bg_rgb);
        }
    }
    whole   = rect_of(0, 0, (int32_t)k->w, (int32_t)k->h);
    p.src   = pic;
    p.src.bytes = b->s->e->pic.bytes;
    p.from  = whole;
    p.x     = (int16_t)fit->x;
    p.y     = (int16_t)fit->y;
    p.sx    = (uint16_t)fit->scale;
    p.sy    = (uint16_t)fit->scale;
    (void)kdrv_compose_pass_whole(&p);
    push(b, &p);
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
        kdrv_compose_pass_t *const p = &f->pass[i];

        if ( (KDRV_COMPOSE_PASS_BLEND == p->kind) && (SCRATCH_SRC == p->src.px) )
        {
            p->src = pic;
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
static bool frame_begin(build_t *b, const kode_stage_dst_t *dst, kstage_fit_t *fit)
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
    if ( !side_ok(k->w, k->h) )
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
        else if ( !pic_hold(&b->s->e->pic, k->w * k->h * KDRV_COMPOSE_PX_BYTES) )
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
 * @brief End a frame: the present, the scratch picture, or the refusal.
 * @param b     The frame being built.
 * @param small The stage is drawn into its own picture.
 * @param fit   Its fit on the glass, when it is.
 * @param dst   Where the frame draws.
 */
static void frame_end(build_t *b, bool small, const kstage_fit_t *fit, const kode_stage_dst_t *dst)
{
    if ( small && (KODE_STAGE_WHY_NONE == b->why) )
    {
        present(b, fit, dst->pic.w, dst->pic.h);
    }
    if ( b->over )
    {
        refuse(b, KODE_STAGE_WHY_PASSES);
    }
    if ( (KODE_STAGE_WHY_NONE == b->why) && (0U != b->sc_w) )
    {
        if ( pic_hold(&b->s->e->scratch, b->sc_w * b->sc_h * KDRV_COMPOSE_PX32_BYTES) )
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

kode_status_t kode_stage_frame(kode_stage_t *s, const kode_stage_dst_t *dst,
                               kdrv_compose_frame_t *out, kode_stage_why_t *why)
{
    build_t b;

    (void)memset(&b, 0, sizeof(b));
    b.s = s;
    b.f = out;
    if ( (NULL == s) || (NULL == dst) || (NULL == out) || (0U == dst->pic.w) ||
         (0U == dst->pic.h) || (KDRV_COMPOSE_TO_BACK < dst->to) ||
         ((uint32_t)dst->spare > KDRV_COMPOSE_FRAME_MAX) )
    {
        b.why = KODE_STAGE_WHY_ARGS;
    }
    else if ( !kstage_changed(s->stage) && !s->force )
    {
        b.why    = KODE_STAGE_WHY_SAME;
        out->count = 0U;
    }
    else
    {
        kstage_fit_t   fit;
        uint32_t       at    = KSTAGE_ITEM_START;
        kstage_item_t  item;

        (void)memset(&fit, 0, sizeof(fit));
        b.limit = KDRV_COMPOSE_FRAME_MAX - (uint32_t)dst->spare;

        bool const small = frame_begin(&b, dst, &fit);

        while ( (KODE_STAGE_WHY_NONE == b.why) && kstage_item_next(s->stage, &s->e->tex, &at, &item) )
        {
            draw_item(&b, &item);
        }
        frame_end(&b, small, &fit, dst);
        if ( KODE_STAGE_WHY_NONE == b.why )
        {
            kstage_changed_clear(s->stage);
            s->force = false;
        }
    }
    if ( NULL != why )
    {
        *why = b.why;
    }
    return status_of(b.why);
}
