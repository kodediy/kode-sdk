/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_node.c
 * @brief The stage and its nodes: places, handles, the draw order, parents,
 *        boxes and the hit test.
 *
 * A handle is the node's place plus one in its low bits and the place's
 * generation above them; a removal moves the generation on, so the handles
 * of a removed node, and of every child removed with it, name nothing, until
 * the generation wraps: 23 bits, so after 2^23 reuses of one place. Free
 * places queue first in, first out, so reuse spreads over the places that are
 * free; with 255 nodes held one place takes every reuse, and an old handle of
 * it names a node again after 2^23 removals (about 78 hours at 30 a second).
 *
 * The draw order is kept sorted as nodes come, go and change layer: by
 * layer, then by the order of making. A parent is always a held node, so
 * walking up from any node ends at the stage within KSTAGE_NODES_MAX steps.
 */
#include "kstage_node.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "khal_system.h"
#include "kstage_num.h"
#include "kstage_px.h"

/** @brief Bits of a handle that hold the place plus one: 1 to KSTAGE_NODES_MAX. */
#define NODE_ID_SHIFT  9U
#define NODE_ID_PLACE  0x1FFU                             /**< Mask of those bits. */
#define NODE_GEN_MAX   (UINT32_MAX >> NODE_ID_SHIFT)       /**< The last generation; the next is 0. */
#define NODE_SCALE_ONE 1.0f                               /**< A new node's scale: its own size. */
#define STAGE_ALIGN    8U                                 /**< Alignment asked for the stage's block. */
#define TWICE          2.0f                               /**< A circle's box is twice its radius across. */

_Static_assert(NODE_ID_PLACE == (((uint32_t)1U << NODE_ID_SHIFT) - 1U), "the mask covers the place's bits");
_Static_assert(KSTAGE_NODES_MAX <= NODE_ID_PLACE, "every place plus one fits below the generation");
_Static_assert(KSTAGE_NODES_MAX <= ((uint32_t)UINT16_MAX + 1U), "the draw order holds a place in a uint16_t");
_Static_assert(KSTAGE_SIDE_MAX <= KSTAGE_TEX_SIDE_MAX, "a stage is never wider than a texture may be");

/**
 * @brief The place a handle names while its node is held.
 * @param s  The stage, possibly NULL.
 * @param id The handle.
 * @return The place, or KSTAGE_NODES_MAX for none.
 */
static uint32_t place_of(const kstage_t *s, uint32_t id)
{
    uint32_t       at  = KSTAGE_NODES_MAX;
    uint32_t const low = id & NODE_ID_PLACE;

    if ( (NULL != s) && (0U != low) && (KSTAGE_NODES_MAX >= low) )
    {
        const kstage_node_t *const n = &s->node[low - 1U];

        if ( n->used && ((id >> NODE_ID_SHIFT) == n->gen) )
        {
            at = low - 1U;
        }
    }
    return at;
}

/**
 * @brief The handle of a held place in its current generation.
 * @param s  The stage.
 * @param at The place.
 * @return The handle.
 */
static uint32_t handle_of(const kstage_t *s, uint32_t at)
{
    return (s->node[at].gen << NODE_ID_SHIFT) | (at + 1U);
}

/**
 * @brief The node a handle names, to write it.
 * @param s  The stage, possibly NULL.
 * @param id The handle.
 * @return The node; NULL for none.
 */
static kstage_node_t *live(kstage_t *s, uint32_t id)
{
    kstage_node_t *n  = NULL;
    uint32_t const at = place_of(s, id);

    if ( KSTAGE_NODES_MAX != at )
    {
        n = &s->node[at];
    }
    return n;
}

/**
 * @brief Whether a side is one a stage or a canvas may have.
 * @param v The side in pixels.
 * @return true for 1 to KSTAGE_SIDE_MAX.
 */
static bool side_ok(uint32_t v)
{
    return (0U != v) && (KSTAGE_SIDE_MAX >= v);
}

/* ---- The draw order ---- */

/**
 * @brief Whether one node draws behind another.
 * @param a One node.
 * @param b The other.
 * @return true when @p a is on a lower layer, or on the same one and made first.
 */
static bool behind(const kstage_node_t *a, const kstage_node_t *b)
{
    return (a->layer < b->layer) || ((a->layer == b->layer) && (a->made < b->made));
}

/**
 * @brief Put a held place into the draw order where its layer and making put it.
 * @param s  The stage, with room for one more.
 * @param at The place.
 */
static void order_insert(kstage_t *s, uint32_t at)
{
    uint32_t i = s->count;

    while ( (0U < i) && behind(&s->node[at], &s->node[s->order[i - 1U]]) )
    {
        s->order[i] = s->order[i - 1U];
        i--;
    }
    s->order[i] = (uint16_t)at;
    s->count++;
}

/**
 * @brief Take a place out of the draw order.
 * @param s  The stage.
 * @param at The place, in the order.
 */
static void order_drop(kstage_t *s, uint32_t at)
{
    uint32_t i = 0U;

    while ( (i < s->count) && ((uint32_t)s->order[i] != at) )
    {
        i++;
    }
    if ( i < s->count )
    {
        for ( uint32_t j = i + 1U; j < s->count; j++ )
        {
            s->order[j - 1U] = s->order[j];
        }
        s->count--;
    }
}

/**
 * @brief Number the held nodes' making again from 0, in the same order: run
 *        when the count of making reaches its last value.
 * @param s The stage.
 */
static void made_renumber(kstage_t *s)
{
    uint16_t by_made[KSTAGE_NODES_MAX];
    uint32_t n = 0U;

    for ( uint32_t at = 0U; at < KSTAGE_NODES_MAX; at++ )
    {
        if ( s->node[at].used )
        {
            uint32_t i = n;

            while ( (0U < i) && (s->node[at].made < s->node[by_made[i - 1U]].made) )
            {
                by_made[i] = by_made[i - 1U];
                i--;
            }
            by_made[i] = (uint16_t)at;
            n++;
        }
    }
    for ( uint32_t i = 0U; i < n; i++ )
    {
        s->node[by_made[i]].made = i;
    }
    s->made = n;
}

/* ---- The stage ---- */

kstage_t *kstage_create(uint32_t w, uint32_t h)
{
    kstage_t *s = NULL;

    if ( side_ok(w) && side_ok(h) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is one kstage_t */
        s = (kstage_t *)khal_alloc_psram(STAGE_ALIGN, sizeof(kstage_t));
        if ( NULL != s )
        {
            (void)memset(s, 0, sizeof(*s));
            s->w       = w;
            s->h       = h;
            s->bg_rgb  = KSTAGE_RGB_BLACK;
            s->bg_tex   = KSTAGE_TEX_NONE;
            s->bg_shown = true;
            s->changed  = true;
            for ( uint32_t at = 0U; at < KSTAGE_NODES_MAX; at++ )
            {
                s->free_q[at] = (uint16_t)at;
            }
        }
    }
    return s;
}

kode_status_t kstage_delete(kstage_t *s, kstage_tex_table_t *tex)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && (NULL != tex) )
    {
        for ( uint32_t at = 0U; at < KSTAGE_NODES_MAX; at++ )
        {
            if ( s->node[at].used )
            {
                kstage_tex_unref(tex, s->node[at].tex);
            }
        }
        kstage_tex_unref(tex, s->bg_tex);
        khal_free(s);
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_set_size(kstage_t *s, uint32_t w, uint32_t h)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && side_ok(w) && side_ok(h) )
    {
        if ( (s->w != w) || (s->h != h) )
        {
            s->w       = w;
            s->h       = h;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_set_bg_rgb(kstage_t *s, uint32_t rgb)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        if ( s->bg_rgb != rgb )
        {
            s->bg_rgb  = rgb;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

/**
 * @brief Hold a texture in a slot that holds one reference, taking over the
 *        caller's: the slot's old reference, or a second one to the same
 *        texture, is given back.
 * @param slot Where the stage holds its reference.
 * @param tex  The table.
 * @param id   The texture taken over.
 * @return true when the slot names another texture now.
 */
static bool tex_hold(uint32_t *slot, kstage_tex_table_t *tex, uint32_t id)
{
    bool moved = false;

    if ( *slot == id )
    {
        kstage_tex_unref(tex, id);
    }
    else
    {
        kstage_tex_unref(tex, *slot);
        *slot = id;
        moved = true;
    }
    return moved;
}

kode_status_t kstage_set_bg_tex(kstage_t *s, kstage_tex_table_t *tex, uint32_t id)
{
    kode_status_t             st = KODE_DENIED;
    const kstage_tex_t *const t  = kstage_tex_get(tex, id);
    bool                      ok = (NULL != s) && (NULL != tex);

    if ( ok && (KSTAGE_TEX_NONE != id) )
    {
        ok = (NULL != t) && (KSTAGE_FMT_A8 != t->fmt);
    }
    if ( ok )
    {
        if ( tex_hold(&s->bg_tex, tex, id) )
        {
            s->changed = true;
        }
        st = KODE_OK;
    }
    else
    {
        kstage_tex_unref(tex, id);
    }
    return st;
}

kode_status_t kstage_set_bg_shown(kstage_t *s, bool shown)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        if ( s->bg_shown != shown )
        {
            s->bg_shown = shown;
            s->changed  = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_set_shift(kstage_t *s, float dx, float dy)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && kstage_is_number(dx) && kstage_is_number(dy) )
    {
        if ( (s->shift_x != dx) || (s->shift_y != dy) )
        {
            s->shift_x = dx;
            s->shift_y = dy;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

bool kstage_changed(const kstage_t *s)
{
    return (NULL != s) && s->changed;
}

void kstage_changed_clear(kstage_t *s)
{
    if ( NULL != s )
    {
        s->changed = false;
    }
}

/* ---- Nodes ---- */

kode_status_t kstage_node_add(kstage_t *s, kstage_kind_t kind, uint32_t parent, uint32_t *node)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != node )
    {
        *node = KSTAGE_NODE_NONE;
    }
    if ( (NULL != s) && (NULL != node) && ((uint32_t)kind < (uint32_t)KSTAGE_NODE_KIND_COUNT) &&
         ((KSTAGE_NODE_NONE == parent) || (KSTAGE_NODES_MAX != place_of(s, parent))) )
    {
        if ( KSTAGE_NODES_MAX <= s->count )
        {
            st = KODE_NO_RESOURCES;
        }
        else
        {
            uint32_t const       at  = s->free_q[s->free_head];
            kstage_node_t *const n   = &s->node[at];
            uint32_t const       gen = n->gen;

            s->free_head = (s->free_head + 1U) % KSTAGE_NODES_MAX;

            if ( UINT32_MAX == s->made )
            {
                made_renumber(s);
            }
            (void)memset(n, 0, sizeof(*n));
            n->kind    = kind;
            n->used    = true;
            n->visible = true;
            n->touch   = true;
            n->opacity = (uint8_t)KSTAGE_OPAQUE;
            n->gen     = gen;
            n->made    = s->made;
            n->parent  = parent;
            n->sx      = NODE_SCALE_ONE;
            n->sy      = NODE_SCALE_ONE;
            n->rgb     = KSTAGE_RGB_WHITE;
            n->tex     = KSTAGE_TEX_NONE;
            n->cols    = KSTAGE_FRAMES_ONE;
            n->rows    = KSTAGE_FRAMES_ONE;
            s->made++;
            order_insert(s, at);
            s->changed = true;
            *node      = handle_of(s, at);
            st         = KODE_OK;
        }
    }
    return st;
}

/**
 * @brief Empty a place: its texture given back, out of the draw order, its
 *        generation moved on, at the back of the free places.
 * @param s   The stage.
 * @param tex The table.
 * @param at  The place, held.
 */
static void node_place_free(kstage_t *s, kstage_tex_table_t *tex, uint32_t at)
{
    kstage_node_t *const n   = &s->node[at];
    uint32_t             gen = 0U;

    if ( NODE_GEN_MAX != n->gen )
    {
        gen = n->gen + 1U;
    }
    kstage_tex_unref(tex, n->tex);
    order_drop(s, at);
    (void)memset(n, 0, sizeof(*n));
    n->gen = gen;
    /* The free places sit after the held count's worth of taken ones. */
    s->free_q[(s->free_head + (KSTAGE_NODES_MAX - s->count) - 1U) % KSTAGE_NODES_MAX] = (uint16_t)at;
}

kode_status_t kstage_node_remove(kstage_t *s, kstage_tex_table_t *tex, uint32_t node)
{
    kode_status_t  st = KODE_DENIED;
    uint32_t const at = place_of(s, node);

    if ( (NULL != tex) && (KSTAGE_NODES_MAX != at) )
    {
        bool again = true;

        node_place_free(s, tex, at);
        /* Every node whose parent went goes too, until a pass finds none. */
        while ( again )
        {
            again = false;
            for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
            {
                const kstage_node_t *const n = &s->node[i];

                if ( n->used && (KSTAGE_NODE_NONE != n->parent) &&
                     (KSTAGE_NODES_MAX == place_of(s, n->parent)) )
                {
                    node_place_free(s, tex, i);
                    again = true;
                }
            }
        }
        s->changed = true;
        st         = KODE_OK;
    }
    return st;
}

const kstage_node_t *kstage_node_get(const kstage_t *s, uint32_t node)
{
    const kstage_node_t *n  = NULL;
    uint32_t const       at = place_of(s, node);

    if ( KSTAGE_NODES_MAX != at )
    {
        n = &s->node[at];
    }
    return n;
}

uint32_t kstage_count(const kstage_t *s)
{
    uint32_t n = 0U;

    if ( NULL != s )
    {
        n = s->count;
    }
    return n;
}

uint32_t kstage_node_at(const kstage_t *s, uint32_t i)
{
    uint32_t id = KSTAGE_NODE_NONE;

    if ( (NULL != s) && (i < s->count) )
    {
        id = handle_of(s, s->order[i]);
    }
    return id;
}

kode_status_t kstage_node_set_pos(kstage_t *s, uint32_t node, float x, float y)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( (NULL != n) && kstage_is_number(x) && kstage_is_number(y) )
    {
        if ( (n->x != x) || (n->y != y) )
        {
            n->x       = x;
            n->y       = y;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_visible(kstage_t *s, uint32_t node, bool visible)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( NULL != n )
    {
        if ( n->visible != visible )
        {
            n->visible = visible;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_layer(kstage_t *s, uint32_t node, int32_t layer)
{
    kode_status_t  st = KODE_DENIED;
    uint32_t const at = place_of(s, node);

    if ( KSTAGE_NODES_MAX != at )
    {
        if ( s->node[at].layer != layer )
        {
            order_drop(s, at);
            s->node[at].layer = layer;
            order_insert(s, at);
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

/**
 * @brief Whether a node is another or lies under it.
 * @param s    The stage.
 * @param node The node walked up from, held or KSTAGE_NODE_NONE.
 * @param top  The node looked for.
 * @return true when @p top is @p node or one of its parents.
 */
static bool under(const kstage_t *s, uint32_t node, uint32_t top)
{
    bool     found = false;
    uint32_t p     = node;
    uint32_t step  = 0U;

    while ( (!found) && (KSTAGE_NODE_NONE != p) && (step < KSTAGE_NODES_MAX) )
    {
        uint32_t const at = place_of(s, p);

        step++;

        if ( p == top )
        {
            found = true;
        }
        else if ( KSTAGE_NODES_MAX == at )
        {
            p = KSTAGE_NODE_NONE;
        }
        else
        {
            p = s->node[at].parent;
        }
    }
    return found;
}

kode_status_t kstage_node_set_parent(kstage_t *s, uint32_t node, uint32_t parent)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( (NULL != n) && ((KSTAGE_NODE_NONE == parent) || (KSTAGE_NODES_MAX != place_of(s, parent))) &&
         !under(s, parent, node) )
    {
        if ( n->parent != parent )
        {
            n->parent  = parent;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_scale(kstage_t *s, uint32_t node, float sx, float sy)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( (NULL != n) && kstage_is_number(sx) && kstage_is_number(sy) )
    {
        if ( (n->sx != sx) || (n->sy != sy) )
        {
            n->sx      = sx;
            n->sy      = sy;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_mirror(kstage_t *s, uint32_t node, bool across, bool down)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( NULL != n )
    {
        if ( (n->across != across) || (n->down != down) )
        {
            n->across  = across;
            n->down    = down;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_turn(kstage_t *s, uint32_t node, float deg)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( (NULL != n) && kstage_is_number(deg) )
    {
        if ( n->turn != deg )
        {
            n->turn    = deg;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_opacity(kstage_t *s, uint32_t node, uint8_t opacity)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( NULL != n )
    {
        if ( n->opacity != opacity )
        {
            n->opacity = opacity;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_rgb(kstage_t *s, uint32_t node, uint32_t rgb)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( NULL != n )
    {
        if ( n->rgb != rgb )
        {
            n->rgb     = rgb;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_size(kstage_t *s, uint32_t node, float w, float h)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);
    bool                 ok = (NULL != n) && kstage_is_number(w) && kstage_is_number(h);

    if ( ok )
    {
        ok = (KSTAGE_NODE_LINE == n->kind) ||
             (((KSTAGE_NODE_RECT == n->kind) || (KSTAGE_NODE_GROUP == n->kind)) && (0.0f <= w) &&
              (0.0f <= h));
    }
    if ( ok )
    {
        if ( (n->w != w) || (n->h != h) )
        {
            n->w       = w;
            n->h       = h;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_clip(kstage_t *s, uint32_t node, bool clip)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( (NULL != n) && (KSTAGE_NODE_GROUP == n->kind) )
    {
        if ( n->clip != clip )
        {
            n->clip    = clip;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_touch(kstage_t *s, uint32_t node, bool takes)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);

    if ( NULL != n )
    {
        n->touch = takes;
        st       = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_set_radius(kstage_t *s, uint32_t node, float r)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);
    bool                 ok = (NULL != n) && kstage_is_number(r) && (0.0f <= r);

    if ( ok )
    {
        ok = (KSTAGE_NODE_CIRCLE == n->kind) || (KSTAGE_NODE_RECT == n->kind);
    }
    if ( ok )
    {
        if ( n->r != r )
        {
            n->r       = r;
            s->changed = true;
        }
        st = KODE_OK;
    }
    return st;
}

/**
 * @brief Whether a mask is one a label may hold.
 * @param m The mask.
 * @return true for coverage, sides of 1 to KSTAGE_SIDE_MAX and a stride of its width to KSTAGE_SIDE_MAX.
 */
static bool mask_ok(const kstage_mask_t *m)
{
    return (NULL != m->a8) && side_ok(m->w) && side_ok(m->h) && (m->stride >= m->w) && (KSTAGE_SIDE_MAX >= m->stride);
}

kode_status_t kstage_node_set_mask(kstage_t *s, uint32_t node, const kstage_mask_t *m, int32_t ox, int32_t oy)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);
    bool                 ok = (NULL != n);

    if ( ok )
    {
        ok = (KSTAGE_NODE_LABEL == n->kind);
    }
    if ( ok && (NULL != m) )
    {
        ok = mask_ok(m);
    }
    if ( ok )
    {
        if ( NULL != m )
        {
            n->mask = *m;
            n->w    = (float)m->w;
            n->h    = (float)m->h;
            n->ox   = ox;
            n->oy   = oy;
        }
        else
        {
            (void)memset(&n->mask, 0, sizeof(n->mask));
            n->w  = 0.0f;
            n->h  = 0.0f;
            n->ox = 0;
            n->oy = 0;
        }
        n->mask_gen++;
        s->changed = true;
        st         = KODE_OK;
    }
    return st;
}

/**
 * @brief Whether a cut divides a texture into equal frames, and one of them is shown.
 * @param t     The texture.
 * @param cols  Frames across.
 * @param rows  Frames down.
 * @param frame The frame shown.
 * @return true for columns and rows of 1 or more that divide its sides, and a frame below their product.
 */
static bool cut_ok(const kstage_tex_t *t, uint32_t cols, uint32_t rows, uint32_t frame)
{
    bool ok = (0U != cols) && (0U != rows);

    if ( ok )
    {
        ok = (0U == (t->w % cols)) && (0U == (t->h % rows)) && ((frame / cols) < rows);
    }
    return ok;
}

bool kstage_node_frame_rect(const kstage_node_t *n, const kstage_tex_t *t, kstage_px_rect_t *r)
{
    bool const ok = (NULL != n) && (NULL != t) && (NULL != r) && (KSTAGE_NODE_SPRITE == n->kind) &&
                    cut_ok(t, n->cols, n->rows, n->frame);

    if ( ok )
    {
        uint32_t const fw = t->w / n->cols;
        uint32_t const fh = t->h / n->rows;
        uint32_t const fx = (n->frame % n->cols) * fw;
        uint32_t const fy = (n->frame / n->cols) * fh;

        r->x = (int32_t)fx;
        r->y = (int32_t)fy;
        r->w = (int32_t)fw;
        r->h = (int32_t)fh;
    }
    return ok;
}

kode_status_t kstage_node_set_texture(kstage_t *s, kstage_tex_table_t *tex, uint32_t node,
                                      uint32_t id, int32_t ox, int32_t oy)
{
    kode_status_t             st = KODE_DENIED;
    kstage_node_t *const      n  = live(s, node);
    const kstage_tex_t *const t  = kstage_tex_get(tex, id);
    bool                      ok = (NULL != n) && (NULL != t);

    if ( ok )
    {
        ok = (KSTAGE_NODE_SPRITE == n->kind) && cut_ok(t, n->cols, n->rows, n->frame);
    }
    if ( ok )
    {
        uint32_t const fw = t->w / n->cols;
        uint32_t const fh = t->h / n->rows;
        float const    w  = (float)fw;
        float const    h  = (float)fh;

        if ( tex_hold(&n->tex, tex, id) || (n->w != w) || (n->h != h) || (n->ox != ox) || (n->oy != oy) )
        {
            s->changed = true;
        }
        n->w  = w;
        n->h  = h;
        n->ox = ox;
        n->oy = oy;
        st    = KODE_OK;
    }
    else
    {
        kstage_tex_unref(tex, id);
    }
    return st;
}

kode_status_t kstage_node_set_frame(kstage_t *s, const kstage_tex_table_t *tex, uint32_t node, uint32_t cols,
                                    uint32_t rows, uint32_t frame)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);
    bool                 ok = (NULL != n) && (NULL != tex);

    if ( ok )
    {
        ok = (KSTAGE_NODE_SPRITE == n->kind);
    }
    if ( ok )
    {
        const kstage_tex_t *const t = kstage_tex_get(tex, n->tex);

        ok = (NULL != t);
        if ( ok )
        {
            ok = cut_ok(t, cols, rows, frame);
        }
        if ( ok )
        {
            uint32_t const fw = t->w / cols;
            uint32_t const fh = t->h / rows;

            if ( (n->cols != cols) || (n->rows != rows) || (n->frame != frame) )
            {
                n->cols    = cols;
                n->rows    = rows;
                n->frame   = frame;
                n->w       = (float)fw;
                n->h       = (float)fh;
                s->changed = true;
            }
            st = KODE_OK;
        }
    }
    return st;
}

kode_status_t kstage_node_set_canvas(kstage_t *s, uint32_t node, const kstage_canvas_t *c)
{
    kode_status_t        st = KODE_DENIED;
    kstage_node_t *const n  = live(s, node);
    bool                 ok = (NULL != n) && (NULL != c);

    ok = ok && (KSTAGE_NODE_CANVAS == n->kind) && (NULL != c->px);
    ok = ok && side_ok(c->w) && side_ok(c->h) && (c->stride >= c->w) && (KSTAGE_SIDE_MAX >= c->stride);
    ok = ok && ((KSTAGE_FMT_RGB565 == c->fmt) || (KSTAGE_FMT_BGRA8888 == c->fmt));
    if ( ok )
    {
        n->canvas  = *c;
        n->w       = (float)c->w;
        n->h       = (float)c->h;
        s->changed = true;
        st         = KODE_OK;
    }
    return st;
}

kode_status_t kstage_node_redraw(kstage_t *s, uint32_t node)
{
    kode_status_t              st = KODE_DENIED;
    const kstage_node_t *const n  = live(s, node);

    if ( (NULL != n) && (KSTAGE_NODE_CANVAS == n->kind) )
    {
        s->changed = true;
        st         = KODE_OK;
    }
    return st;
}

/* ---- Where a node is ---- */

/**
 * @brief A node's position on the stage: its own plus every parent's, and the stage's shift.
 * @param s The stage.
 * @param n The node, held.
 * @param x Receives the column.
 * @param y Receives the row.
 */
static void world(const kstage_t *s, const kstage_node_t *n, float *x, float *y)
{
    float    wx   = n->x + s->shift_x;
    float    wy   = n->y + s->shift_y;
    uint32_t p    = n->parent;
    uint32_t step = 0U;

    while ( (KSTAGE_NODE_NONE != p) && (step < KSTAGE_NODES_MAX) )
    {
        uint32_t const at = place_of(s, p);

        step++;

        if ( KSTAGE_NODES_MAX == at )
        {
            p = KSTAGE_NODE_NONE;
        }
        else
        {
            wx += s->node[at].x;
            wy += s->node[at].y;
            p   = s->node[at].parent;
        }
    }
    *x = wx;
    *y = wy;
}

bool kstage_node_shown(const kstage_t *s, uint32_t node)
{
    uint32_t p     = node;
    uint32_t step  = 0U;
    bool     shown = KSTAGE_NODES_MAX != place_of(s, node);

    while ( shown && (KSTAGE_NODE_NONE != p) && (step < KSTAGE_NODES_MAX) )
    {
        uint32_t const at = place_of(s, p);

        step++;

        if ( (KSTAGE_NODES_MAX == at) || !s->node[at].visible )
        {
            shown = false;
        }
        else
        {
            p = s->node[at].parent;
        }
    }
    return shown;
}

uint8_t kstage_quarters(float deg)
{
    uint8_t q = 0U;

    if ( kstage_is_number(deg) )
    {
        float d = fmodf(deg, KSTAGE_WHOLE_DEG);

        if ( 0.0f > d )
        {
            d += KSTAGE_WHOLE_DEG;
        }
        /* d is 0 to 360: the nearest quarter is 0 to 4, and 4 is 0. Read by
         * comparison, so no float is converted to an integer. */
        float const k = floorf((d / KSTAGE_QUARTER_DEG) + KSTAGE_HALF);

        if ( (k >= (float)KSTAGE_TURN_90) && (k < (float)KSTAGE_TURN_180) )
        {
            q = KSTAGE_TURN_90;
        }
        else if ( (k >= (float)KSTAGE_TURN_180) && (k < (float)KSTAGE_TURN_270) )
        {
            q = KSTAGE_TURN_180;
        }
        else if ( (k >= (float)KSTAGE_TURN_270) && (k < (float)KSTAGE_TURNS) )
        {
            q = KSTAGE_TURN_270;
        }
        else
        {
            /* 0, or a whole turn: none. */
        }
    }
    return q;
}

/**
 * @brief Whether a node is scaled to draw something: above 0 on both axes.
 * @param n The node.
 * @return false when either scale is 0 or less.
 */
static bool scaled(const kstage_node_t *n)
{
    return (0.0f < n->sx) && (0.0f < n->sy);
}

/**
 * @brief A line's ends, from a held line node.
 * @param s The stage.
 * @param n The line.
 * @param e Receives the ends.
 */
static void ends_of(const kstage_t *s, const kstage_node_t *n, kstage_ends_t *e)
{
    float   wx = 0.0f;
    float   wy = 0.0f;
    float   vx = n->w * KSTAGE_HALF;
    float   vy = n->h * KSTAGE_HALF;
    uint8_t q  = kstage_quarters(n->turn);

    world(s, n, &wx, &wy);

    float const mx = wx + vx;
    float const my = wy + vy;

    /* Scaled in its own axes first, so a turn carries the stretch with it. */
    if ( scaled(n) )
    {
        vx *= n->sx;
        vy *= n->sy;
    }
    else
    {
        vx = 0.0f;
        vy = 0.0f;
    }

    if ( n->across )
    {
        vx = -vx;
    }
    if ( n->down )
    {
        vy = -vy;
    }
    /* Clockwise on a picture whose rows grow down: right becomes down. */
    while ( 0U < q )
    {
        float const t = vx;

        vx = -vy;
        vy = t;
        q--;
    }
    /* The last end is the centre plus the half-run, the first minus it. */
    e->x0 = mx - vx;
    e->y0 = my - vy;
    e->x1 = mx + vx;
    e->y1 = my + vy;
}

kode_status_t kstage_node_ends(const kstage_t *s, uint32_t node, kstage_ends_t *ends)
{
    kode_status_t              st = KODE_DENIED;
    const kstage_node_t *const n  = kstage_node_get(s, node);

    if ( (NULL != n) && (NULL != ends) && (KSTAGE_NODE_LINE == n->kind) )
    {
        ends_of(s, n, ends);
        st = KODE_OK;
    }
    return st;
}

void kstage_shape_box(kstage_kind_t kind, const kstage_shape_t *shape, float x, float y, kstage_box_t *box)
{
    float w  = shape->w;
    float h  = shape->h;
    float cx = x;
    float cy = y;

    if ( KSTAGE_NODE_CIRCLE == kind )
    {
        w = shape->r * TWICE;
        h = w;
    }
    else if ( KSTAGE_NODE_GROUP == kind )
    {
        w = 0.0f;
        h = 0.0f;
    }
    else if ( KSTAGE_NODE_LINE == kind )
    {
        /* Its centre is half its run on from its first end. */
        cx = x + (w * KSTAGE_HALF);
        cy = y + (h * KSTAGE_HALF);
    }
    else
    {
        /* A texture's offset moves its picture alone; the children count from the position. */
        cx = x + (float)shape->ox + (w * KSTAGE_HALF);
        cy = y + (float)shape->oy + (h * KSTAGE_HALF);
    }
    /* Scaled in its own axes, then turned: an odd quarter turn swaps the sides. */
    if ( (0.0f < shape->sx) && (0.0f < shape->sy) )
    {
        w = fabsf(w * shape->sx);
        h = fabsf(h * shape->sy);
    }
    else
    {
        w = 0.0f;
        h = 0.0f;
    }
    if ( 0U != (kstage_quarters(shape->turn) & 1U) )
    {
        float const t = w;

        w = h;
        h = t;
    }
    box->x = cx - (w * KSTAGE_HALF);
    box->y = cy - (h * KSTAGE_HALF);
    box->w = w;
    box->h = h;
}

kode_status_t kstage_node_box(const kstage_t *s, uint32_t node, kstage_box_t *box)
{
    kode_status_t              st = KODE_DENIED;
    const kstage_node_t *const n  = kstage_node_get(s, node);

    if ( (NULL != n) && (NULL != box) )
    {
        kstage_shape_t shape;
        float          wx = 0.0f;
        float          wy = 0.0f;

        shape.w    = n->w;
        shape.h    = n->h;
        shape.r    = n->r;
        shape.sx   = n->sx;
        shape.sy   = n->sy;
        shape.turn = n->turn;
        shape.ox   = n->ox;
        shape.oy   = n->oy;
        world(s, n, &wx, &wy);
        kstage_shape_box(n->kind, &shape, wx, wy, box);
        st = KODE_OK;
    }
    return st;
}
