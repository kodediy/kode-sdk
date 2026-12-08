/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage.c
 * @brief A screen's stage, with no LVGL: the engine, the stages, their
 *        setters and the lifetime of the nodes' blocks. The frame is
 *        kode_stage_frame.c's.
 */
#include "kode_stage.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "kdrv_compose.h"
#include "khal_system.h"
#include "kode.h"
#include "kode_stage_int.h"

#define STAGE_ALIGN 8U /**< Alignment asked for the engine's and a stage's own block. */
#define BLOCK_ALIGN 4U /**< Alignment asked for a node's block: a BGRA8888 pixel. The accelerator
                            reads a source at any address; only a picture it writes is aligned. */

_Static_assert(KODE_STAGE_NODES_MAX == KSTAGE_NODES_MAX, "a screen holds the nodes one stage holds");
_Static_assert(KDRV_COMPOSE_NODES == KSTAGE_NODES_MAX, "a frame counts its passes for every node a stage holds");
_Static_assert(KSTAGE_TEX_KEY_MAX >= KODE_FILE_PATH_MAX, "a texture's key holds any path the file layer takes");
_Static_assert(KSTAGE_DRAW_LIMIT < (float)INT16_MAX, "a landing inside the drawing window is a pass's int16_t");

/* ---- What the accelerator takes ---- */

/**
 * @brief Whether the accelerator scales one axis by a scale in one pass.
 * @param v The scale.
 * @return true for 0 to KDRV_COMPOSE_SCALE_MAX sixteenths, finite.
 */
static bool axis_scale_ok(float v)
{
    return (0 != isfinite(v)) && (0.0f <= v) &&
           ((v * (float)KDRV_COMPOSE_SCALE_ONE) <= (float)KDRV_COMPOSE_SCALE_MAX);
}

bool kode_stage_scale_ok(float sx, float sy)
{
    return axis_scale_ok(sx) && axis_scale_ok(sy);
}

bool kode_stage_tex_ok(uint32_t w, uint32_t h)
{
    return (0U != w) && (0U != h) && (KDRV_COMPOSE_SIDE_MAX >= w) && (KDRV_COMPOSE_SIDE_MAX >= h);
}

/* ---- Pictures and blocks ---- */

bool kode_stage_pic_hold(kode_stage_pic_t *p, uint32_t need)
{
    uint32_t const bytes = ((need + KDRV_COMPOSE_ALIGN) - 1U) & ~(KDRV_COMPOSE_ALIGN - 1U);
    bool           ok    = (p->bytes >= bytes) && (NULL != p->px);

    if ( !ok )
    {
        khal_free(p->px);
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a picture's bytes */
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
static void pic_drop(kode_stage_pic_t *p)
{
    khal_free(p->px);
    p->px    = NULL;
    p->bytes = 0U;
}

/**
 * @brief Free one place's block.
 * @param b The block.
 */
static void block_free(kode_stage_block_t *b)
{
    khal_free(b->px);
    (void)memset(b, 0, sizeof(*b));
    b->node = KSTAGE_NODE_NONE;
}

/**
 * @brief Whether two floats of a key are the same value.
 * @param a One.
 * @param b The other.
 * @return true when neither is less than the other.
 */
static bool same_f(float a, float b)
{
    return !(a < b) && !(a > b);
}

/**
 * @brief Whether two block keys are the same.
 * @param a One.
 * @param b The other.
 * @return true when a block drawn for one holds the other.
 */
static bool key_same(const kode_stage_key_t *a, const kode_stage_key_t *b)
{
    return (a->hold == b->hold) && (a->tex == b->tex) && (a->lw == b->lw) && (a->lh == b->lh) &&
           (a->ox == b->ox) && (a->oy == b->oy) && (a->w == b->w) && (a->h == b->h) &&
           (a->a == b->a) && (a->b == b->b) && (a->c == b->c) && (a->d == b->d) &&
           (a->across == b->across) && (a->down == b->down) && same_f(a->deg, b->deg) &&
           same_f(a->sx, b->sx) && same_f(a->sy, b->sy);
}

kode_stage_block_t *kode_stage_block_hold(kode_stage_t *s, const kstage_item_t *item,
                                          const kode_stage_key_t *key, uint32_t bytes, bool *fresh)
{
    kode_stage_block_t *nb = &s->block[item->place];

    *fresh = (nb->node != item->node) || (NULL == nb->px) || !key_same(&nb->key, key);
    if ( *fresh )
    {
        if ( (NULL == nb->px) || (nb->bytes < bytes) )
        {
            block_free(nb);
            nb->px = khal_alloc_psram(BLOCK_ALIGN, (size_t)bytes);
            if ( NULL != nb->px )
            {
                nb->bytes = bytes;
            }
        }
        if ( NULL == nb->px )
        {
            nb = NULL;
        }
        else
        {
            (void)memset(nb->px, 0, (size_t)bytes);
            nb->node  = item->node;
            nb->key   = *key;
            nb->stale = false;
        }
    }
    return nb;
}

void kode_stage_block_drop(kode_stage_t *s, const kstage_item_t *item)
{
    if ( (KODE_STAGE_PLACES > item->place) && (NULL != s->block[item->place].px) )
    {
        block_free(&s->block[item->place]);
    }
}

/**
 * @brief Mark a canvas node's copy stale, when it has one.
 * @param s    The stage.
 * @param node The node.
 */
static void block_stale(kode_stage_t *s, uint32_t node)
{
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        if ( (node == s->block[i].node) && (KSTAGE_NODE_NONE != node) )
        {
            s->block[i].stale = true;
        }
    }
}

/* ---- The engine and its stages ---- */

kode_stages_t *kode_stages_create(void)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is the engine */
    kode_stages_t *const e = (kode_stages_t *)khal_alloc_psram(STAGE_ALIGN, sizeof(kode_stages_t));

    if ( NULL != e )
    {
        (void)memset(e, 0, sizeof(*e));
        kstage_tex_init(&e->tex);
    }
    return e;
}

/* cppcheck-suppress misra-c2012-8.7 ; the host cases free their engines; the firmware keeps its one for the boot */
kode_status_t kode_stages_delete(kode_stages_t *e)
{
    kode_status_t st = KODE_OK;

    if ( NULL != e )
    {
        for ( uint32_t i = 0U; i < KSTAGE_TEX_MAX; i++ )
        {
            if ( NULL != e->tex.slot[i].pixels )
            {
                st = KODE_DENIED;
            }
        }
        if ( 0U != e->stages )
        {
            st = KODE_DENIED;
        }
        if ( KODE_OK == st )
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
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a stage */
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
            for ( uint32_t i = 0U; i < KODE_STAGE_PLACES; i++ )
            {
                s->block[i].node = KSTAGE_NODE_NONE;
            }
            e->stages++;
        }
    }
    return s;
}

void kode_stage_free(kode_stage_t *s)
{
    if ( NULL != s )
    {
        for ( uint32_t i = 0U; i < KODE_STAGE_PLACES; i++ )
        {
            block_free(&s->block[i]);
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

/* cppcheck-suppress misra-c2012-8.7 ; the host cases read a node's block through it; the frames read the block directly */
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
        if ( KODE_OK == st )
        {
            block_free(&s->block[KODE_STAGE_BG_PLACE]);
        }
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
            kode_stage_block_t *const b = &s->block[i];

            if ( (KSTAGE_NODE_NONE != b->node) && (NULL == kstage_node_get(s->stage, b->node)) )
            {
                block_free(b);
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

kode_status_t kode_stage_set_scale(kode_stage_t *s, uint32_t node, float sx, float sy)
{
    return kstage_node_set_scale(stage_of(s), node, sx, sy);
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

kode_status_t kode_stage_set_texture(kode_stage_t *s, uint32_t node, uint32_t id, int32_t ox, int32_t oy)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        st = kstage_node_set_texture(s->stage, &s->e->tex, node, id, ox, oy);
    }
    return st;
}

kode_status_t kode_stage_set_canvas(kode_stage_t *s, uint32_t node, const kstage_canvas_t *c)
{
    kode_status_t const st = kstage_node_set_canvas(stage_of(s), node, c);

    if ( KODE_OK == st )
    {
        block_stale(s, node);
    }
    return st;
}

kode_status_t kode_stage_redraw(kode_stage_t *s, uint32_t node)
{
    kode_status_t const st = kstage_node_redraw(stage_of(s), node);

    if ( KODE_OK == st )
    {
        block_stale(s, node);
    }
    return st;
}
