/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage_screen.c
 * @brief A kept screen's stage as the Active Object holds it.
 */
#include "kode_stage_screen.h"

#include <stddef.h>
#include <string.h>

#include "khal_system.h"
#include "kode_screen_priv.h"
#include "kstage_fit.h"
#include "kstage_item.h"
#include "kstage_px.h"
#include "kstage_spark.h"

#define HOLD_ALIGN 8U /**< Alignment asked for a holder's block. */
#define SPARK_LAYER INT32_MAX /**< The sparks' layer: in front of every node of the app's. */

_Static_assert(KODE_STAGE_NODES_MAX == KSTAGE_NODES_MAX, "a screen holds the nodes one stage holds");
_Static_assert(KSTAGE_TEX_KEY_MAX >= KODE_FILE_PATH_MAX, "a texture's key holds any path the file layer takes");
_Static_assert(KODE_STAGE_REFUSED_GLASS > (uint32_t)KODE_STAGE_WHY_MEMORY, "a refusal of the screen's is no frame's reason");
_Static_assert(KODE_STAGE_REFUSED_NODE <= KODE_STAGE_REFUSAL_WHY_MASK, "every reason fits its bits");
_Static_assert(KSTAGE_TEX_SIDE_MAX <= KODE_NODE_FRAME_COLS_MASK, "a sprite's columns and rows fit a frame change's halves");

/* ---- The refusal ---- */

/** @brief The bits of a refusal word's serial. */
#define REFUSAL_SERIAL_MASK (UINT32_MAX >> KODE_STAGE_REFUSAL_WHY_BITS)

bool kode_stage_refusal_is_frame(uint32_t why)
{
    return KODE_STAGE_REFUSED_NODE != why;
}

bool kode_stage_refusal_note(kode_stage_refusal_t *r, uint32_t why)
{
    uint32_t const w     = why & KODE_STAGE_REFUSAL_WHY_MASK;
    bool const     frame = kode_stage_refusal_is_frame(w);
    bool const     fresh = (!frame) || (!r->on) || (w != r->why);

    if ( fresh )
    {
        r->serial = (r->serial + 1U) & REFUSAL_SERIAL_MASK;
        if ( 0U == r->serial )
        {
            /* A word of 0 is no refusal. */
            r->serial = 1U;
        }
    }
    if ( fresh && frame )
    {
        r->told = (r->serial << KODE_STAGE_REFUSAL_WHY_BITS) | w;
        r->why  = w;
        r->on   = true;
    }
    else if ( fresh )
    {
        r->once = (r->serial << KODE_STAGE_REFUSAL_WHY_BITS) | w;
    }
    else
    {
        /* the frames' refusal that lasts, said already */
    }
    return fresh;
}

void kode_stage_refusal_clear(kode_stage_refusal_t *r)
{
    r->on = false;
}

uint32_t kode_stage_refusal_answer(kode_stage_refusal_t *r)
{
    uint32_t word = r->once;

    if ( 0U != word )
    {
        /* A refused node first, once: the frames' refusal waits for the next answer. */
        r->once = 0U;
    }
    else
    {
        word = r->told;
        if ( !r->on )
        {
            r->told = 0U;
        }
    }
    return word;
}

uint32_t kode_stage_refusal_text(kode_stage_refusal_t *r, uint32_t w, uint32_t h, bool no_memory)
{
    uint32_t const bytes = (w * h) & KODE_STAGE_TEXT_BYTES_MASK;

    r->bytes = bytes;
    if ( no_memory )
    {
        r->bytes |= KODE_STAGE_TEXT_NO_MEMORY;
    }
    return bytes;
}

uint32_t kode_stage_refusal_text_take(kode_stage_refusal_t *r)
{
    uint32_t const bytes = r->bytes;

    r->bytes = 0U;
    return bytes;
}

uint32_t kode_stage_step_cost(kode_stage_why_t why, uint32_t build, uint32_t run)
{
    uint32_t cost = 0U;

    if ( KODE_STAGE_WHY_SAME != why )
    {
        cost = build + run;
    }
    return cost;
}

const char *kode_stage_why_text(uint32_t why)
{
    const char *t = "the frame was not shown";

    switch ( why )
    {
        case (uint32_t)KODE_STAGE_WHY_ARGS: {
            t = "the stage has no frame to give";
            break;
        }
        case (uint32_t)KODE_STAGE_WHY_SIDE: {
            t = "the stage or a canvas is larger than the accelerator reads";
            break;
        }
        case (uint32_t)KODE_STAGE_WHY_FIT: {
            t = "the stage is too large for the glass";
            break;
        }
        case (uint32_t)KODE_STAGE_WHY_SCALE: {
            t = "a node is scaled past what the accelerator scales";
            break;
        }
        case (uint32_t)KODE_STAGE_WHY_PASSES: {
            t = "the stage draws more passes than a frame holds";
            break;
        }
        case (uint32_t)KODE_STAGE_WHY_MEMORY: {
            t = "no memory for the stage's frame";
            break;
        }
        case KODE_STAGE_REFUSED_GLASS: {
            t = "the display did not take the frame, or the glass draws no frame";
            break;
        }
        case KODE_STAGE_REFUSED_NODE: {
            t = "the screen refused part of what it shows: no memory for a stage node, its texture, its stage or the"
                " widgets' stage";
            break;
        }
        default: {
            /* the phrase above */
            break;
        }
    }
    return t;
}

/* ---- Textures ---- */

uint32_t kode_stage_tex_word(uint32_t w, uint32_t h, kstage_fmt_t fmt)
{
    return (w & KODE_STAGE_TEX_SIDE_MASK) | ((h & KODE_STAGE_TEX_SIDE_MASK) << KODE_STAGE_TEX_H_SHIFT)
           | ((((uint32_t)fmt + 1U) & KODE_STAGE_TEX_FMT_MASK) << KODE_STAGE_TEX_FMT_SHIFT);
}

/**
 * @brief Take a texture word apart.
 * @param word The word.
 * @param w    Out: the width.
 * @param h    Out: the height.
 * @param fmt  Out: the layout.
 * @return false for 0, no texture, and for a layout there is none of; the outs are then untouched.
 */
static bool tex_unword(uint32_t word, uint32_t *w, uint32_t *h, kstage_fmt_t *fmt)
{
    uint32_t const f  = (word >> KODE_STAGE_TEX_FMT_SHIFT) & KODE_STAGE_TEX_FMT_MASK;
    bool const     ok = (0U != f) && ((f - 1U) < (uint32_t)KSTAGE_FMT_COUNT);

    if ( ok )
    {
        *w   = word & KODE_STAGE_TEX_SIDE_MASK;
        *h   = (word >> KODE_STAGE_TEX_H_SHIFT) & KODE_STAGE_TEX_SIDE_MASK;
        const uint32_t i = f - 1U;

        *fmt = (kstage_fmt_t)i;
    }
    return ok;
}

kode_status_t kode_stage_screen_tex(kode_stages_t *e, const char *key, void *pixels, uint32_t word, uint32_t *id)
{
    kstage_tex_table_t *const t  = kode_stages_tex(e);
    kode_status_t             st = KODE_DENIED;
    uint32_t                  w  = 0U;
    uint32_t                  h  = 0U;
    kstage_fmt_t              f  = KSTAGE_FMT_RGB565;

    *id = KSTAGE_TEX_NONE;
    if ( NULL == t )
    {
        khal_free(pixels);
    }
    else
    {
        const uint32_t held = kstage_tex_find(t, key);

        if ( KSTAGE_TEX_NONE != held )
        {
            /* The block a caller decoded again for a key held already is not needed. */
            khal_free(pixels);
            st = kstage_tex_ref(t, held);
            if ( KODE_OK == st )
            {
                *id = held;
            }
        }
        else if ( (NULL != pixels) && tex_unword(word, &w, &h, &f) )
        {
            st = kstage_tex_add(t, key, pixels, w, h, f, id);
            if ( KODE_EXISTS == st )
            {
                st = KODE_DENIED;
            }
        }
        else
        {
            khal_free(pixels);
        }
    }
    return st;
}

/* ---- The holder ---- */

kode_stage_screen_t *kode_stage_screen_make(kode_stages_t *e, uint32_t slot, uint32_t w, uint32_t h)
{
    kode_stage_screen_t *s = NULL;

    if ( NULL != e )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a holder */
        s = (kode_stage_screen_t *)khal_alloc_psram(HOLD_ALIGN, sizeof(kode_stage_screen_t));
    }
    if ( NULL != s )
    {
        (void)memset(s, 0, sizeof(*s));
        s->e      = e;
        s->slot   = slot;
        s->w      = w;
        s->h      = h;
        s->bg_rgb = KSTAGE_RGB_BLACK;
        s->bg_tex = KSTAGE_TEX_NONE;
        kstage_sparks_init(&s->sparks);
    }
    return s;
}

void kode_stage_screen_free(kode_stage_screen_t *s)
{
    if ( NULL != s )
    {
        kode_stage_free(s->stage);
        for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
        {
            if ( NULL != s->place[i].canvas )
            {
                /* The stage that read them is gone. */
                kode_canvasbuf_drop(s->place[i].canvas);
            }
            kstage_tex_unref(kode_stages_tex(s->e), s->place[i].tex);
            /* Its node went with the stage. */
            khal_free(s->place[i].mask);
        }
        kstage_tex_unref(kode_stages_tex(s->e), s->bg_tex);
        khal_free(s);
    }
}

kode_stage_t *kode_stage_screen_stage(const kode_stage_screen_t *s)
{
    kode_stage_t *st = NULL;

    if ( NULL != s )
    {
        st = s->stage;
    }
    return st;
}

/**
 * @brief Make the stage, with the size and background kept for it.
 * @param s The holder, with no stage.
 * @return KODE_OK; KODE_NO_RESOURCES with no PSRAM.
 */
static kode_status_t stage_start(kode_stage_screen_t *s)
{
    kode_status_t st = KODE_NO_RESOURCES;

    s->stage = kode_stage_make(s->e, s->w, s->h);
    if ( NULL != s->stage )
    {
        st = kode_stage_set_bg_rgb(s->stage, s->bg_rgb);
        if ( KSTAGE_TEX_NONE != s->bg_tex )
        {
            if ( KODE_OK == kstage_tex_ref(kode_stages_tex(s->e), s->bg_tex) )
            {
                /* The stage takes a reference of its own, refused or not; the holder keeps its. */
                (void)kode_stage_set_bg_tex(s->stage, s->bg_tex);
            }
        }
    }
    return st;
}

kode_status_t kode_stage_screen_start(kode_stage_screen_t *s)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        st = KODE_OK;
        if ( NULL == s->stage )
        {
            st = stage_start(s);
        }
    }
    return st;
}

/**
 * @brief The place a handle of this screen names while the app holds it,
 *        with a node or reserved.
 * @param s    The holder.
 * @param node The handle.
 * @return Its place; KSTAGE_NODES_MAX for a handle of another screen, a free
 *         place, or a generation that is not the place's.
 */
static uint32_t place_held(const kode_stage_screen_t *s, uint32_t node)
{
    uint32_t slot  = KODE_SLOT_NONE;
    uint32_t gen   = 0U;
    uint32_t place = 0U;
    uint32_t found = KSTAGE_NODES_MAX;

    if ( kode_stage_node_split(node, &slot, &gen, &place) && (slot == s->slot) && (0U != gen)
         && (gen == s->place[place].gen) )
    {
        found = place;
    }
    return found;
}

/**
 * @brief The stage node a handle of this screen names.
 * @param s    The holder, with a stage.
 * @param node The handle.
 * @return The node; KSTAGE_NODE_NONE for a handle of another screen, a free
 *         or a reserved place, or a generation that is not the place's.
 */
static uint32_t node_of(const kode_stage_screen_t *s, uint32_t node)
{
    const uint32_t place = place_held(s, node);
    uint32_t       found = KSTAGE_NODE_NONE;

    if ( KSTAGE_NODES_MAX > place )
    {
        found = s->place[place].node;
    }
    return found;
}

/**
 * @brief Whether a place is reserved: the app holds it, the stage refused its node.
 * @param p The place.
 * @return true when it is.
 */
static bool place_reserved(const kode_stage_place_t *p)
{
    return (0U != p->gen) && (KSTAGE_NODE_NONE == p->node);
}

/**
 * @brief Free a place, and give back what it holds.
 * @param s     The holder.
 * @param place The place, whose node the stage holds no more, or none.
 */
static void place_clear(kode_stage_screen_t *s, uint32_t place)
{
    kode_stage_place_t *const p = &s->place[place];

    if ( NULL != p->canvas )
    {
        kode_canvasbuf_drop(p->canvas);
    }
    kstage_tex_unref(kode_stages_tex(s->e), p->tex);
    /* No node shows the mask: its node left the stage first. */
    khal_free(p->mask);
    p->node   = KSTAGE_NODE_NONE;
    p->gen    = 0U;
    p->canvas = NULL;
    p->tex    = KSTAGE_TEX_NONE;
    p->parent = 0U;
    p->mask   = NULL;
}

/**
 * @brief Free every place whose node the stage does not hold, and every
 *        reserved place whose parent the app does not hold: what a removal
 *        took with it.
 * @param s The holder.
 */
static void places_sweep(kode_stage_screen_t *s)
{
    const kstage_t *const k    = kode_stage_read(s->stage);
    bool                  more = true;

    /* A reserved place freed can free one reserved under it: at most every place a pass. */
    for ( uint32_t pass = 0U; more && (pass < KSTAGE_NODES_MAX); pass++ )
    {
        more = false;
        for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
        {
            const kode_stage_place_t *const p = &s->place[i];

            if ( place_reserved(p) )
            {
                if ( (0U != p->parent) && (KSTAGE_NODES_MAX == place_held(s, p->parent)) )
                {
                    place_clear(s, i);
                    more = true;
                }
            }
            else if ( (0U != p->gen) && (NULL == kstage_node_get(k, p->node)) )
            {
                place_clear(s, i);
                more = true;
            }
            else
            {
                /* free, or its node is held */
            }
        }
    }
}

/**
 * @brief A request for a reserved place: its removal frees it, a new parent is kept.
 * @param s     The holder.
 * @param place The reserved place.
 * @param prop  The property.
 * @param a     Its first value.
 * @return KODE_OK for REMOVE and for PARENT; KODE_ERROR for anything else,
 *         which a node the stage refused cannot take.
 */
static kode_status_t reserved_set(kode_stage_screen_t *s, uint32_t place, uint32_t prop, int32_t a)
{
    kode_status_t st = KODE_ERROR;

    if ( KODE_NODE_PROP_REMOVE == prop )
    {
        place_clear(s, place);
        places_sweep(s);
        st = KODE_OK;
    }
    else if ( KODE_NODE_PROP_PARENT == prop )
    {
        s->place[place].parent = (uint32_t)a;
        st                     = KODE_OK;
    }
    else
    {
        /* dropped: there is no node to change */
    }
    return st;
}

/**
 * @brief Whether a stage node is a node or lies under it.
 * @param k    The stage's tree.
 * @param id   The node looked at.
 * @param root The node.
 * @return true when @p id is @p root or one of its descendants.
 */
static bool node_under(const kstage_t *k, uint32_t id, uint32_t root)
{
    uint32_t at    = id;
    bool     under = false;

    for ( uint32_t step = 0U; (!under) && (KSTAGE_NODE_NONE != at) && (step < KSTAGE_NODES_MAX); step++ )
    {
        const kstage_node_t *const n = kstage_node_get(k, at);

        under = (at == root);
        at    = KSTAGE_NODE_NONE;
        if ( NULL != n )
        {
            at = n->parent;
        }
    }
    return under;
}

/**
 * @brief The handle of the place that holds a stage node.
 * @param s  The holder.
 * @param id The stage node.
 * @return Its handle; 0 when no place holds it.
 */
static uint32_t handle_holding(const kode_stage_screen_t *s, uint32_t id)
{
    uint32_t handle = 0U;

    for ( uint32_t i = 0U; (0U == handle) && (i < KSTAGE_NODES_MAX); i++ )
    {
        if ( (KSTAGE_NODE_NONE != id) && (id == s->place[i].node) && (0U != s->place[i].gen) )
        {
            handle = kode_stage_node_make(s->slot, s->place[i].gen, i);
        }
    }
    return handle;
}

/**
 * @brief Move a held node under a reserved handle: its node and every node
 *        under it leave the stage and their places are reserved, each under
 *        its parent's handle, with its texture, so the reserved parent's
 *        removal frees them all.
 * @param s      The holder, with a stage.
 * @param place  The node's place.
 * @param parent The reserved handle.
 */
static void place_reserve_under(kode_stage_screen_t *s, uint32_t place, uint32_t parent)
{
    const kstage_t *const k    = kode_stage_read(s->stage);
    const uint32_t        root = s->place[place].node;

    /* Each place under the node notes its parent's handle and a reference of its texture. */
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        kode_stage_place_t *const p = &s->place[i];

        if ( (0U != p->gen) && (KSTAGE_NODE_NONE != p->node) && node_under(k, p->node, root) )
        {
            const kstage_node_t *const n = kstage_node_get(k, p->node);

            p->parent = parent;
            if ( i != place )
            {
                p->parent = handle_holding(s, n->parent);
            }
            if ( KODE_OK == kstage_tex_ref(kode_stages_tex(s->e), n->tex) )
            {
                p->tex = n->tex;
            }
        }
    }
    (void)kode_stage_remove(s->stage, root);
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        kode_stage_place_t *const p = &s->place[i];

        if ( (0U != p->gen) && (KSTAGE_NODE_NONE != p->node) && (NULL == kstage_node_get(k, p->node)) )
        {
            /* A label's mask goes with its node: a reserved place shows nothing. */
            khal_free(p->mask);
            p->node = KSTAGE_NODE_NONE;
            p->mask = NULL;
        }
    }
}

kode_status_t kode_stage_screen_add(kode_stage_screen_t *s, uint32_t place, uint32_t gen, kstage_kind_t kind,
                                    uint32_t parent, uint32_t tex)
{
    kode_status_t st   = KODE_DENIED;
    uint32_t      up   = KSTAGE_NODE_NONE;
    uint32_t      node = KSTAGE_NODE_NONE;
    uint32_t      owed = tex;
    bool          ok   = (NULL != s) && (KSTAGE_NODES_MAX > place) && (0U != gen);
    bool          free = false;

    if ( ok && place_reserved(&s->place[place]) )
    {
        /* The app adds at a place it freed: the node it reserved for is gone. */
        place_clear(s, place);
        places_sweep(s);
    }
    if ( ok )
    {
        ok   = (0U == s->place[place].gen);
        free = ok;
    }
    if ( ok && (NULL == s->stage) )
    {
        st = stage_start(s);
        ok = (KODE_OK == st);
    }
    if ( ok && (0U != parent) )
    {
        up = node_of(s, parent);
        ok = (KSTAGE_NODE_NONE != up);
        st = KODE_DENIED;
    }
    if ( ok )
    {
        st = kode_stage_add(s->stage, kind, up, &node);
        ok = (KODE_OK == st);
    }
    if ( ok && (KSTAGE_TEX_NONE != tex) )
    {
        /* The stage takes a reference of its own on every outcome; owed keeps the caller's. */
        st = kstage_tex_ref(kode_stages_tex(s->e), tex);
        if ( KODE_OK == st )
        {
            st = kode_stage_set_texture(s->stage, node, tex, 0, 0);
        }
        if ( KODE_OK != st )
        {
            (void)kode_stage_remove(s->stage, node);
            ok = false;
        }
    }
    if ( ok )
    {
        s->place[place].node = node;
        s->place[place].gen  = gen;
    }
    else if ( free )
    {
        /* Refused: the place stays the app's, holding the texture the app counts held. */
        s->place[place].node   = KSTAGE_NODE_NONE;
        s->place[place].gen    = gen;
        s->place[place].tex    = owed;
        s->place[place].parent = parent;
        owed                   = KSTAGE_TEX_NONE;
    }
    else
    {
        /* a place held, out of range or a generation of 0: nothing is the app's */
    }
    if ( (KSTAGE_TEX_NONE != owed) && (NULL != s) )
    {
        kstage_tex_unref(kode_stages_tex(s->e), owed);
    }
    return st;
}

/**
 * @brief Apply a property to a node of the stage.
 * @param s    The holder, with a stage.
 * @param node The stage node.
 * @param prop The property.
 * @param a    Its first value.
 * @param b    Its second value.
 * @return As the stage's setter; KODE_DENIED for a property no stage node has.
 */
static kode_status_t prop_apply(kode_stage_screen_t *s, uint32_t node, uint32_t prop, int32_t a, int32_t b)
{
    kode_stage_t *const k  = s->stage;
    kode_status_t       st = KODE_DENIED;

    switch ( prop )
    {
        case KODE_NODE_PROP_VISIBLE: {
            st = kode_stage_set_visible(k, node, 0 != a);
            break;
        }
        case KODE_NODE_PROP_LAYER: {
            st = kode_stage_set_layer(k, node, a);
            break;
        }
        case KODE_NODE_PROP_POSITION: {
            st = kode_stage_set_pos(k, node, kode_bits_f32(a), kode_bits_f32(b));
            break;
        }
        case KODE_NODE_PROP_SIZE: {
            st = kode_stage_set_shape(k, node, kode_bits_f32(a), kode_bits_f32(b));
            break;
        }
        case KODE_NODE_PROP_COLOR: {
            st = kode_stage_set_rgb(k, node, (uint32_t)a & KODE_TEXT_RGB_MASK);
            break;
        }
        case KODE_NODE_PROP_PARENT: {
            uint32_t up = KSTAGE_NODE_NONE;

            if ( 0 != a )
            {
                up = node_of(s, (uint32_t)a);
            }
            if ( (0 == a) || (KSTAGE_NODE_NONE != up) )
            {
                st = kode_stage_set_parent(k, node, up);
            }
            break;
        }
        case KODE_NODE_PROP_SCALE: {
            st = kode_stage_set_scale(k, node, kode_bits_f32(a), kode_bits_f32(b));
            break;
        }
        case KODE_NODE_PROP_MIRROR: {
            st = kode_stage_set_mirror(k, node, 0 != a, 0 != b);
            break;
        }
        case KODE_NODE_PROP_TURN: {
            st = kode_stage_set_turn(k, node, kode_bits_f32(a));
            break;
        }
        case KODE_NODE_PROP_OPACITY: {
            if ( (0 <= a) && ((int32_t)KSTAGE_OPAQUE >= a) )
            {
                st = kode_stage_set_opacity(k, node, (uint8_t)a);
            }
            break;
        }
        case KODE_NODE_PROP_RADIUS: {
            st = kode_stage_set_radius(k, node, kode_bits_f32(a));
            break;
        }
        case KODE_NODE_PROP_FRAME: {
            uint32_t const cut = (uint32_t)b;

            st = kode_stage_set_frame(k, node, cut & KODE_NODE_FRAME_COLS_MASK, cut >> KODE_NODE_FRAME_ROWS_SHIFT,
                                      (uint32_t)a);
            break;
        }
        case KODE_NODE_PROP_MOTION: {
            /* Nothing to set: the step reads the body. */
            st = KODE_OK;
            break;
        }
        case KODE_NODE_PROP_REMOVE: {
            st = kode_stage_remove(k, node);
            if ( KODE_OK == st )
            {
                places_sweep(s);
            }
            break;
        }
        default: {
            /* no stage node has it */
            break;
        }
    }
    return st;
}

kode_status_t kode_stage_screen_set(kode_stage_screen_t *s, uint32_t node, uint32_t prop, int32_t a, int32_t b)
{
    kode_status_t st    = KODE_ERROR;
    uint32_t      n     = KSTAGE_NODE_NONE;
    uint32_t      place = KSTAGE_NODES_MAX;

    if ( NULL != s )
    {
        place = place_held(s, node);
    }
    if ( KSTAGE_NODES_MAX == place )
    {
        /* dropped: not a place the app holds */
    }
    else if ( KODE_NODE_PROP_RENAME == prop )
    {
        /* The place keeps its node; its handle is the new generation's from here on. */
        if ( 0U != ((uint32_t)a & KODE_STAGE_GEN_MASK) )
        {
            s->place[place].gen = (uint32_t)a & KODE_STAGE_GEN_MASK;
            st                  = KODE_OK;
        }
    }
    else if ( place_reserved(&s->place[place]) )
    {
        st = reserved_set(s, place, prop, a);
    }
    else if ( (KODE_NODE_PROP_PARENT == prop) && (0 != a) && (KSTAGE_NODES_MAX > place_held(s, (uint32_t)a)) )
    {
        if ( place_reserved(&s->place[place_held(s, (uint32_t)a)]) )
        {
            place_reserve_under(s, place, (uint32_t)a);
            st = KODE_OK;
        }
        else
        {
            n = s->place[place].node;
        }
    }
    else
    {
        n = s->place[place].node;
    }
    if ( (KSTAGE_NODE_NONE != n) && (KODE_NODE_PROP_CENTRE == prop) )
    {
        float x = 0.0f;
        float y = 0.0f;

        /* Where its body is now: the box it is centred by may have changed since the post. */
        if ( kode_motion_at(s->slot, place, &x, &y) )
        {
            st = kode_stage_set_pos(s->stage, n, x, y);
        }
    }
    else if ( KSTAGE_NODE_NONE != n )
    {
        st = prop_apply(s, n, prop, a, b);
    }
    else
    {
        /* no node to change */
    }
    return st;
}

kode_status_t kode_stage_screen_image(kode_stage_screen_t *s, uint32_t node, uint32_t tex)
{
    kode_status_t st    = KODE_ERROR;
    uint32_t      place = KSTAGE_NODES_MAX;
    uint32_t      owed  = tex;

    if ( NULL != s )
    {
        place = place_held(s, node);
    }
    if ( KSTAGE_NODES_MAX == place )
    {
        /* dropped: not a place the app holds */
    }
    else if ( place_reserved(&s->place[place]) )
    {
        /* No node to show it: the place keeps it, as it kept the one before. */
        kstage_tex_unref(kode_stages_tex(s->e), s->place[place].tex);
        s->place[place].tex = tex;
        owed                = KSTAGE_TEX_NONE;
        st                  = KODE_OK;
    }
    else
    {
        /* The stage takes the reference over on every outcome. */
        owed = KSTAGE_TEX_NONE;
        st   = kode_stage_set_texture(s->stage, s->place[place].node, tex, 0, 0);
    }
    if ( (KSTAGE_TEX_NONE != owed) && (NULL != s) )
    {
        kstage_tex_unref(kode_stages_tex(s->e), owed);
    }
    return st;
}

bool kode_stage_screen_is_label(const kode_stage_screen_t *s, uint32_t node)
{
    uint32_t n     = KSTAGE_NODE_NONE;
    bool     label = false;

    if ( (NULL != s) && (NULL != s->stage) )
    {
        n = node_of(s, node);
    }
    if ( KSTAGE_NODE_NONE != n )
    {
        const kstage_node_t *const k = kstage_node_get(kode_stage_read(s->stage), n);

        label = (NULL != k) && (KSTAGE_NODE_LABEL == k->kind);
    }
    return label;
}

kode_status_t kode_stage_screen_label(kode_stage_screen_t *s, uint32_t node, uint8_t *mask, uint32_t w,
                                      uint32_t h, int32_t ox, int32_t oy)
{
    kode_status_t st    = KODE_ERROR;
    uint32_t      place = KSTAGE_NODES_MAX;
    uint32_t      n     = KSTAGE_NODE_NONE;
    uint8_t      *owed  = mask;

    if ( (NULL != s) && (NULL != s->stage) )
    {
        place = place_held(s, node);
    }
    if ( KSTAGE_NODES_MAX > place )
    {
        n = s->place[place].node;
    }
    if ( KSTAGE_NODE_NONE != n )
    {
        kode_stage_place_t *const p = &s->place[place];

        /* The node lets the old mask go before it is freed; only a label takes it off. */
        st = kode_stage_set_mask(s->stage, n, NULL, 0, 0);
        if ( KODE_OK == st )
        {
            khal_free(p->mask);
            p->mask = NULL;
        }
        if ( (KODE_OK == st) && (NULL != owed) )
        {
            kstage_mask_t const m = { owed, w, h, w };

            st = kode_stage_set_mask(s->stage, n, &m, ox, oy);
            if ( KODE_OK == st )
            {
                p->mask = owed;
                owed    = NULL;
            }
        }
    }
    khal_free(owed);
    return st;
}

kode_status_t kode_stage_screen_canvas(kode_stage_screen_t *s, uint32_t place, struct kode_canvasbuf *b)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && (NULL != s->stage) && (NULL != b) && (KSTAGE_NODES_MAX > place) && (0U != s->place[place].gen)
         && (NULL == s->place[place].canvas) )
    {
        const kode_raster_t   r = kode_canvasbuf_view(b);
        const kstage_canvas_t c = { r.px, r.w, r.h, r.w, KSTAGE_FMT_RGB565, &kode_canvasbuf_hold, b,
                                    &kode_canvasbuf_front };

        st = kode_stage_set_canvas(s->stage, s->place[place].node, &c);
        if ( KODE_OK == st )
        {
            s->place[place].canvas = b;
        }
    }
    if ( (KODE_OK != st) && (NULL != b) )
    {
        kode_canvasbuf_drop(b);
    }
    return st;
}

void kode_stage_screen_canvases(const kode_stage_screen_t *s)
{
    if ( (NULL != s) && (NULL != s->stage) )
    {
        for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
        {
            if ( NULL != s->place[i].canvas )
            {
                if ( kode_canvasbuf_take_dirty(s->place[i].canvas) )
                {
                    (void)kode_stage_redraw(s->stage, s->place[i].node);
                }
            }
        }
    }
}

kode_status_t kode_stage_screen_size(kode_stage_screen_t *s, uint32_t w, uint32_t h)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && (0U != w) && (0U != h) && (KSTAGE_SIDE_MAX >= w) && (KSTAGE_SIDE_MAX >= h) )
    {
        st = KODE_OK;
        if ( NULL != s->stage )
        {
            st = kode_stage_set_size(s->stage, w, h);
        }
        if ( KODE_OK == st )
        {
            s->w = w;
            s->h = h;
        }
    }
    return st;
}

kode_status_t kode_stage_screen_bg_rgb(kode_stage_screen_t *s, uint32_t rgb)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        s->bg_rgb = rgb & KODE_TEXT_RGB_MASK;
        st        = KODE_OK;
        if ( NULL != s->stage )
        {
            st = kode_stage_set_bg_rgb(s->stage, s->bg_rgb);
        }
    }
    return st;
}

kode_status_t kode_stage_screen_bg_tex(kode_stage_screen_t *s, uint32_t tex)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        kstage_tex_table_t *const t  = kode_stages_tex(s->e);
        const kstage_tex_t *const at = kstage_tex_get(t, tex);

        if ( (KSTAGE_TEX_NONE != tex) && (NULL == at) )
        {
            /* No texture: refused, as the stage refuses it. */
            kstage_tex_unref(t, tex);
        }
        else
        {
            st = KODE_OK;
            if ( (NULL != s->stage) && (KSTAGE_TEX_NONE != tex) )
            {
                /* The stage takes a reference of its own on every outcome; the holder keeps the caller's. */
                st = kstage_tex_ref(t, tex);
                if ( KODE_OK == st )
                {
                    st = kode_stage_set_bg_tex(s->stage, tex);
                }
            }
            else if ( NULL != s->stage )
            {
                st = kode_stage_set_bg_tex(s->stage, tex);
            }
            else
            {
                /* kept for the stage */
            }
            /* Refused by the stage or not, the holder keeps what the app's side counts held. */
            kstage_tex_unref(t, s->bg_tex);
            s->bg_tex = tex;
        }
    }
    return st;
}

/* ---- A finger landing ---- */

/**
 * @brief The node a stage point falls on.
 * @param s The holder, with a stage.
 * @param x Column on the stage.
 * @param y Row on the stage.
 * @return Its handle as the app holds it; 0 for none.
 */
static uint32_t hit_at(const kode_stage_screen_t *s, float x, float y)
{
    const uint32_t hit   = kode_stage_hit(s->stage, x, y);
    uint32_t       found = 0U;

    for ( uint32_t i = 0U; (KSTAGE_NODE_NONE != hit) && (0U == found) && (i < KSTAGE_NODES_MAX); i++ )
    {
        if ( (0U != s->place[i].gen) && (hit == s->place[i].node) )
        {
            found = kode_stage_node_make(s->slot, s->place[i].gen, i);
        }
    }
    return found;
}

uint32_t kode_stage_screen_hit(const kode_stage_screen_t *s, int32_t gx, int32_t gy, uint32_t glass_w,
                              uint32_t glass_h)
{
    uint32_t found = 0U;

    if ( (NULL != s) && (NULL != s->stage) )
    {
        const kstage_t *const k = kode_stage_read(s->stage);
        kstage_fit_t          fit;
        float                 x = 0.0f;
        float                 y = 0.0f;

        if ( KODE_OK != kstage_fit(k->w, k->h, glass_w, glass_h, &fit) )
        {
            /* a stage the glass cannot show touches nothing */
        }
        else if ( kstage_to_stage(&fit, gx, gy, &x, &y) )
        {
            found = hit_at(s, x, y);
        }
        else
        {
            /* beside the stage's picture */
        }
    }
    return found;
}


void kode_stage_screen_body(kode_stage_screen_t *s, uint32_t place, const kstage_body_t *b)
{
    uint32_t n = KSTAGE_NODE_NONE;

    if ( (NULL != s) && (NULL != s->stage) && (KSTAGE_NODES_MAX > place) && (0U != s->place[place].gen) )
    {
        n = s->place[place].node;
    }
    if ( KSTAGE_NODE_NONE != n )
    {
        if ( 0U != (b->dirty & KSTAGE_BODY_MOVED) )
        {
            (void)kode_stage_set_pos(s->stage, n, b->x, b->y);
        }
        if ( 0U != (b->dirty & KSTAGE_BODY_FRAMED) )
        {
            const kstage_node_t *const k = kstage_node_get(kode_stage_read(s->stage), n);

            if ( NULL != k )
            {
                (void)kode_stage_set_frame(s->stage, n, k->cols, k->rows, b->frame);
            }
        }
        if ( 0U != (b->dirty & KSTAGE_BODY_SHOWN) )
        {
            (void)kode_stage_set_visible(s->stage, n, b->visible);
        }
    }
}

/**
 * @brief Add the sparks' circles to the stage, hidden, at their first burst.
 * @param s The holder, with a stage.
 * @return KODE_OK when they are there; else the stage's refusal, the ones
 *         added taken off again.
 */
static kode_status_t sparks_make(kode_stage_screen_t *s)
{
    kode_status_t st = KODE_OK;

    for ( uint32_t i = 0U; (i < KSTAGE_SPARKS_MAX) && (KODE_OK == st) && !s->sparked; i++ )
    {
        st = kode_stage_add(s->stage, KSTAGE_NODE_CIRCLE, KSTAGE_NODE_NONE, &s->spark[i]);
        if ( KODE_OK == st )
        {
            (void)kode_stage_set_layer(s->stage, s->spark[i], SPARK_LAYER);
            (void)kode_stage_set_visible(s->stage, s->spark[i], false);
        }
        else
        {
            for ( uint32_t j = 0U; j < i; j++ )
            {
                (void)kode_stage_remove(s->stage, s->spark[j]);
            }
        }
    }
    if ( KODE_OK == st )
    {
        s->sparked = true;
    }
    return st;
}

kode_status_t kode_stage_screen_burst(kode_stage_screen_t *s, float x, float y, uint32_t rgb)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        st = kode_stage_screen_start(s);
    }
    if ( (KODE_OK == st) && !s->sparked )
    {
        st = sparks_make(s);
    }
    if ( KODE_OK == st )
    {
        (void)kstage_sparks_burst(&s->sparks, x, y, rgb & KODE_TEXT_RGB_MASK);
    }
    return st;
}

kode_status_t kode_stage_screen_shake(kode_stage_screen_t *s)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        kstage_shake_start(&s->sparks);
        st = KODE_OK;
    }
    return st;
}

bool kode_stage_screen_sparks_live(const kode_stage_screen_t *s)
{
    return (NULL != s) && kstage_sparks_live(&s->sparks);
}

bool kode_stage_screen_sparks(kode_stage_screen_t *s, float sec)
{
    bool live = false;

    if ( (NULL != s) && (NULL != s->stage) && kstage_sparks_live(&s->sparks) )
    {
        float dx = 0.0f;
        float dy = 0.0f;

        live = kstage_sparks_step(&s->sparks, sec);
        for ( uint32_t i = 0U; s->sparked && (i < KSTAGE_SPARKS_MAX); i++ )
        {
            const kstage_spark_t *const k = &s->sparks.spark[i];
            const float                 r = kstage_spark_radius(k);

            if ( 0.0f < r )
            {
                (void)kode_stage_set_pos(s->stage, s->spark[i], k->x, k->y);
                (void)kode_stage_set_radius(s->stage, s->spark[i], r);
                (void)kode_stage_set_rgb(s->stage, s->spark[i], k->rgb);
                (void)kode_stage_set_opacity(s->stage, s->spark[i], kstage_spark_opacity(k));
            }
            (void)kode_stage_set_visible(s->stage, s->spark[i], 0.0f < r);
        }
        kstage_shake_at(&s->sparks, &dx, &dy);
        (void)kode_stage_set_shift(s->stage, dx, dy);
    }
    return live;
}
