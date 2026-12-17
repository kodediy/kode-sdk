/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage_app.c
 * @brief A screen's stage: the app's half. It numbers the nodes, keeps what
 *        a call can be refused for, and posts to the Active Object.
 *
 * Every table here is guarded by the screen lock (kode_screen_lock_enter()).
 * Where a node is, its shape and its motion are its body's (kode_motion.c),
 * written with every change before the change is posted.
 * The texture table mirrors the Active Object's: one reference for each node
 * and background that shows a texture, the slot freed with the last, so a
 * call knows at once that a texture is held, or that no slot is left. A
 * label counts none: the mask of its text is its own.
 */
#include "kode_screen_priv.h"

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "khal_system.h"
#include "kode_stage.h"
#include "kode_stage_screen.h"
#include "kstage_node.h"
#include "kstage_px.h"
#include "kstage_tex.h"

#define STAGE_ALIGN  8U                  /**< Alignment asked for a table's block. */
#define TEX_NONE     0xFFU               /**< A place that shows no texture. */
#define PLACE_NONE   0xFFFFU             /**< A node whose parent is the stage. */

_Static_assert(KSTAGE_TEX_MAX < TEX_NONE, "a texture's index fits a byte and is never TEX_NONE");
_Static_assert(KSTAGE_NODES_MAX < PLACE_NONE, "a place fits a uint16_t and is never PLACE_NONE");
_Static_assert(PLACE_NONE == KSTAGE_BODY_NONE, "a body's parent is the place the table keeps");
_Static_assert(KODE_STAGE_SPARKS_MAX == KSTAGE_SPARKS_MAX, "the sparks' share is the pool's size");
_Static_assert(KODE_BURST_SPARKS == KSTAGE_BURST_SPARKS, "a burst throws the sparks the header says");
_Static_assert(KODE_STAGE_NODES_MAX == KSTAGE_NODES_MAX, "a stage's nodes are the engine's");

#define APP_NODES_MAX (KSTAGE_NODES_MAX - KSTAGE_SPARKS_MAX) /**< The nodes the app adds: the sparks keep the rest. */
#define SPAWN_CHANGES 7U /**< The changes a spawn posts: its place, its looks set back, and shown. */
#define SPAWN_VALUES  3U /**< Each one's property and its two values. */

/** @brief One kept screen's stage nodes, by place. */
typedef struct {
    uint32_t count;                     /**< Nodes held. */
    uint32_t gen[KSTAGE_NODES_MAX];     /**< Each place's node's generation; 0 for a free place. */
    uint16_t parent[KSTAGE_NODES_MAX];  /**< Each node's parent's place; PLACE_NONE for the stage. */
    uint8_t  tex[KSTAGE_NODES_MAX];     /**< The texture each node shows; TEX_NONE for none. */
    uint8_t  kind[KSTAGE_NODES_MAX];    /**< Each node's kstage_kind_t. */
    uint8_t  bg_tex;                    /**< The texture over the background; TEX_NONE for none. */
    uint32_t slot;                      /**< The kept screen the table is for. */
    char    *text[KSTAGE_NODES_MAX];    /**< A label's text, KODE_WIDGET_TEXT_MAX bytes of PSRAM; NULL for others. */
    bool     known[KSTAGE_NODES_MAX];   /**< A label's text is the one last handed to the screen, not refused since. */
    uint32_t cols[KSTAGE_NODES_MAX];    /**< A sprite's frames across its picture, as last set; 1 for others. */
    uint32_t rows[KSTAGE_NODES_MAX];    /**< Its frames down, likewise. */
    float    fps[KSTAGE_NODES_MAX];     /**< A crowd's frames a second for each copy that comes out; 0 for others. */
} app_stage_t;

/** @brief One texture as the Active Object's table holds it. */
typedef struct {
    char         key[KSTAGE_TEX_KEY_MAX]; /**< The file's path; "" for an anonymous one. */
    uint32_t     refs;                    /**< Nodes and backgrounds that show it; 0 for a free slot. */
    uint32_t     w;                       /**< Width. */
    uint32_t     h;                       /**< Height. */
    kstage_fmt_t fmt;                     /**< Layout. */
} app_tex_t;

/** @brief Each slot's nodes, from khal_alloc_psram() at its first node; NULL for none. */
static app_stage_t *s_stages[KODE_SCREENS_MAX];

/** @brief The textures, from khal_alloc_psram() at the first; NULL before. */
static app_tex_t *s_tex;

/**
 * @brief A slot's table and its bodies, taken when it has none.
 * @param slot The kept screen.
 * @return It; NULL with the error set when PSRAM has no room.
 */
static app_stage_t *stage_take(uint32_t slot)
{
    if ( NULL == s_stages[slot] )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a stage's table */
        app_stage_t *const t = (app_stage_t *)khal_alloc_psram(STAGE_ALIGN, sizeof(app_stage_t));

        if ( NULL == t )
        {
            kode_err_set("out of memory");
        }
        else
        {
            (void)memset(t, 0, sizeof(*t));
            t->bg_tex = TEX_NONE;
            t->slot   = slot;
            for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
            {
                t->tex[i]    = TEX_NONE;
                t->parent[i] = PLACE_NONE;
                t->cols[i]   = KSTAGE_FRAMES_ONE;
                t->rows[i]   = KSTAGE_FRAMES_ONE;
            }
            s_stages[slot] = t;
        }
    }
    app_stage_t *kept = s_stages[slot];

    /* The bodies come with the table: both are taken before the first node. */
    if ( (NULL != kept) && !kode_motion_take(slot) )
    {
        kept = NULL;
    }
    return kept;
}

/**
 * @brief The texture table, taken at its first use.
 * @return It; NULL with the error set when PSRAM has no room.
 */
static app_tex_t *tex_table(void)
{
    if ( NULL == s_tex )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is the textures */
        s_tex = (app_tex_t *)khal_alloc_psram(STAGE_ALIGN, sizeof(app_tex_t) * KSTAGE_TEX_MAX);
        if ( NULL == s_tex )
        {
            kode_err_set("out of memory");
        }
        else
        {
            (void)memset(s_tex, 0, sizeof(app_tex_t) * KSTAGE_TEX_MAX);
        }
    }
    return s_tex;
}

/**
 * @brief The texture held under a key.
 * @param key The file's path; "" finds none.
 * @return Its index; TEX_NONE for none.
 */
static uint32_t tex_find(const char *key)
{
    uint32_t found = TEX_NONE;

    if ( (NULL != s_tex) && (NULL != key) && ('\0' != key[0]) )
    {
        for ( uint32_t i = 0U; (i < KSTAGE_TEX_MAX) && (TEX_NONE == found); i++ )
        {
            if ( (0U != s_tex[i].refs) && (0 == strcmp(s_tex[i].key, key)) )
            {
                found = i;
            }
        }
    }
    return found;
}

/**
 * @brief Give one reference back; the last frees the slot.
 * @param i The texture's index; TEX_NONE does nothing.
 */
static void tex_unref(uint32_t i)
{
    if ( (TEX_NONE != i) && (NULL != s_tex) && (0U != s_tex[i].refs) )
    {
        s_tex[i].refs--;
    }
}

/**
 * @brief A free slot of the texture table, which tex_table() has made.
 * @return Its index; TEX_NONE with the error set when every slot is held.
 */
static uint32_t tex_slot_free(void)
{
    uint32_t i = TEX_NONE;

    for ( uint32_t n = 0U; (n < KSTAGE_TEX_MAX) && (TEX_NONE == i); n++ )
    {
        if ( 0U == s_tex[n].refs )
        {
            i = n;
        }
    }
    if ( TEX_NONE == i )
    {
        kode_err_set("the screens hold %" PRIu32 " textures at most", (uint32_t)KSTAGE_TEX_MAX);
    }
    return i;
}

/**
 * @brief Check a texture handed with a call, and take a reference to it.
 *
 * A texture held under its key needs no pixels: any given are freed here and
 * the post carries none.
 *
 * @param tex  The texture; its pixels are freed here on a refusal.
 * @param word Out: its size and layout, a texture word.
 * @return Its index; TEX_NONE with the error set.
 */
static uint32_t tex_take(kode_stage_tex_in_t *tex, uint32_t *word)
{
    const char *key = "";
    uint32_t    i;
    bool        ok = (NULL != tex_table());

    if ( NULL != tex->key )
    {
        key = tex->key;
    }
    i = tex_find(key);

    if ( ok && (KSTAGE_TEX_KEY_MAX <= strlen(key)) )
    {
        kode_err_set("a texture's path is longer than %" PRIu32 " bytes", (uint32_t)KSTAGE_TEX_KEY_MAX - 1U);
        ok = false;
    }
    if ( ok && (TEX_NONE != i) )
    {
        khal_free(tex->pixels);
        tex->pixels = NULL;
    }
    else if ( ok && (NULL == tex->pixels) )
    {
        kode_err_set("no texture is held under '%s'", key);
        ok = false;
    }
    else if ( ok )
    {
        if ( ((uint32_t)KSTAGE_FMT_COUNT <= (uint32_t)tex->fmt) || (0U == tex->w) || (0U == tex->h)
             || (KSTAGE_TEX_SIDE_MAX < tex->w) || (KSTAGE_TEX_SIDE_MAX < tex->h) )
        {
            kode_err_set("a texture is 1 to %" PRIu32 " pixels a side", (uint32_t)KSTAGE_TEX_SIDE_MAX);
            ok = false;
        }
        if ( ok )
        {
            i  = tex_slot_free();
            ok = (TEX_NONE != i);
        }
        if ( ok )
        {
            (void)memset(&s_tex[i], 0, sizeof(s_tex[i]));
            (void)memcpy(s_tex[i].key, key, strlen(key));
            s_tex[i].w   = tex->w;
            s_tex[i].h   = tex->h;
            s_tex[i].fmt = tex->fmt;
        }
    }
    else
    {
        /* no table: the error is set */
    }
    if ( ok )
    {
        *word = kode_stage_tex_word(s_tex[i].w, s_tex[i].h, s_tex[i].fmt);
        s_tex[i].refs++;
    }
    if ( !ok )
    {
        khal_free(tex->pixels);
        tex->pixels = NULL;
        i           = TEX_NONE;
    }
    return i;
}

/**
 * @brief The place a stage node's handle names, checked: a crowd's copy that
 *        went back in names nothing, as a removed node does, and the next
 *        time it comes out it has a new handle (kode_stage_spawn()).
 * @param n     The handle.
 * @param slot  Out: its screen's slot.
 * @param place Out: its place.
 * @return The slot's table; NULL with the error set when it names no live node.
 */
static app_stage_t *node_find(kode_node_t n, uint32_t *slot, uint32_t *place)
{
    uint32_t     gen = 0U;
    app_stage_t *t   = NULL;

    if ( kode_stage_node_split(n, slot, &gen, place) && (KODE_SCREENS_MAX > *slot) )
    {
        t = s_stages[*slot];
    }
    if ( (NULL == t) || (0U == gen) || (t->gen[*place] != gen)
         || (KSTAGE_BODY_NONE != kode_motion_ask(*slot, KODE_ASK_IN, *place, 0U)) )
    {
        kode_err_set("no such stage node");
        t = NULL;
    }
    return t;
}

/**
 * @brief Free a place, and give back the texture it showed, a label's text
 *        and a canvas's pixels, closed to the draw calls; its connections go.
 * @param t     The slot's table.
 * @param place The place.
 */
static void place_free(app_stage_t *t, uint32_t place)
{
    if ( (uint8_t)KSTAGE_NODE_CANVAS == t->kind[place] )
    {
        kode_canvasbuf_close(kode_stage_node_make(t->slot, t->gen[place], place));
    }
    kode_widget_stage_dropped(t->slot, place);
    khal_free(t->text[place]);
    t->text[place] = NULL;
    tex_unref(t->tex[place]);
    t->tex[place]    = TEX_NONE;
    t->gen[place]    = 0U;
    t->parent[place] = PLACE_NONE;
    t->cols[place]   = KSTAGE_FRAMES_ONE;
    t->rows[place]   = KSTAGE_FRAMES_ONE;
    t->fps[place]    = 0.0f;
    kode_motion_drop(t->slot, place);
    t->count--;
}

/**
 * @brief Whether @p place is @p top or a node under it.
 * @param t     The slot's table.
 * @param place The node.
 * @param top   The node it may be under.
 * @return true when it is.
 */
static bool place_under(const app_stage_t *t, uint32_t place, uint32_t top)
{
    uint32_t at    = place;
    bool     under = false;

    /* A chain is at most every place long: the bound ends a cycle the stage would never hold. */
    for ( uint32_t steps = 0U; (steps <= KSTAGE_NODES_MAX) && (PLACE_NONE != at) && !under; steps++ )
    {
        under = (at == top);
        at    = t->parent[at];
    }
    return under;
}

/**
 * @brief Free a node's place and the places of every node under it.
 * @param t   The slot's table.
 * @param top The node removed.
 */
static void places_remove(app_stage_t *t, uint32_t top)
{
    bool gone[KSTAGE_NODES_MAX];

    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        gone[i] = (0U != t->gen[i]) && place_under(t, i, top);
    }
    for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
    {
        if ( gone[i] )
        {
            place_free(t, i);
        }
    }
}

/**
 * @brief The next stage node's generation, never 0.
 * @return It.
 */
static uint32_t node_gen_next(void)
{
    /** @brief The last generation given to a stage node. */
    static uint32_t s_node_gen;
    uint32_t        gen = (s_node_gen + 1U) & KODE_STAGE_GEN_MASK;

    if ( 0U == gen )
    {
        gen = 1U;
    }
    s_node_gen = gen;
    return gen;
}

bool kode_stage_tex_held(const char *key)
{
    bool held = false;

    if ( kode_screen_lock_quiet() )
    {
        held = (TEX_NONE != tex_find(key));
        kode_screen_lock_leave();
    }
    return held;
}

/**
 * @brief Whether a kind takes a texture, and whether the caller gave one as it must.
 * @param kind The kind.
 * @param tex  The caller's texture, or NULL.
 * @return true when they agree; false with the error set and any pixels freed.
 */
static bool kind_ok(kstage_kind_t kind, kode_stage_tex_in_t *tex)
{
    const bool textured = (KSTAGE_NODE_SPRITE == kind);
    bool       ok       = true;

    if ( ((uint32_t)KSTAGE_NODE_KIND_COUNT <= (uint32_t)kind) || (KSTAGE_NODE_CANVAS == kind) )
    {
        kode_err_set("no stage node of that kind");
        ok = false;
    }
    else if ( textured && (NULL == tex) )
    {
        kode_err_set("a sprite needs its texture");
        ok = false;
    }
    else if ( !textured && (NULL != tex) )
    {
        kode_err_set("only a sprite takes a texture");
        ok = false;
    }
    else
    {
        /* they agree */
    }
    if ( !ok && (NULL != tex) )
    {
        khal_free(tex->pixels);
        tex->pixels = NULL;
    }
    return ok;
}

static bool change_post(uint32_t slot, kode_node_t n, uint32_t prop, int32_t a, int32_t b);

/**
 * @brief Note a node added hidden to be shown with the next frame, or take it back.
 *
 * While the app waits for frames a node is added hidden, so it first shows
 * with the frame that carries its first properties; a kode_node_set_visible()
 * of the app before that frame takes this change's place.
 *
 * @param t     The slot's table.
 * @param slot  The node's slot.
 * @param place Its place.
 * @param node  Its handle.
 * @return @p node; 0 with the error set when the change cannot be noted, the node removed.
 */
static kode_node_t shown_with_frame(app_stage_t *t, uint32_t slot, uint32_t place, kode_node_t node)
{
    kode_node_t n = node;

    if ( !change_post(slot, node, KODE_NODE_PROP_VISIBLE, 1, 0) )
    {
        kode_send_t s;

        /* The note's error is the one said, or the remove's when that is
         * refused too: the node then stays hidden, its place counted, until
         * its screen goes. */
        (void)memset(&s, 0, sizeof(s));
        s.op     = KODE_SCREEN_OP_STAGE_SET;
        s.slot   = slot;
        s.num[0] = (int32_t)KODE_NODE_PROP_REMOVE;
        s.num[3] = (int32_t)node;
        s.text   = "";
        if ( kode_screen_send(&s) )
        {
            places_remove(t, place);
        }
        n = 0U;
    }
    return n;
}

/**
 * @brief Add a node of a kind already checked; the caller holds the screen lock.
 *
 * A label takes its text block; a canvas opens its pixels under the node's
 * handle, where the Active Object finds them.
 *
 * @param kind   The kind.
 * @param parent The parent's handle; 0 for the stage.
 * @param tex    A sprite's texture; NULL for the other kinds. Its pixels are
 *               taken on every outcome.
 * @param cw     A canvas's width; 0 for the other kinds.
 * @param ch     A canvas's height; 0 for the other kinds.
 * @param hide   true to add it hidden for good, as a crowd's copy is; false
 *               to add it shown, or hidden until the next frame while the
 *               app waits for frames.
 * @return The node; 0 with the error set.
 */
static kode_node_t app_node_add(kstage_kind_t kind, kode_node_t parent, kode_stage_tex_in_t *tex, uint32_t cw,
                                uint32_t ch, bool hide)
{
    kode_node_t  node    = 0U;
    uint32_t     slot    = KODE_SLOT_NONE;
    uint32_t     gen     = 0U;
    uint32_t     place   = KSTAGE_NODES_MAX;
    uint32_t     up      = PLACE_NONE;
    uint32_t     t_index = TEX_NONE;
    uint32_t     word    = 0U;
    char        *text    = NULL;
    app_stage_t *t       = NULL;
    bool         ok      = kode_built_slot(&slot, &gen);

    if ( ok )
    {
        t  = stage_take(slot);
        ok = (NULL != t);
    }
    if ( ok && (APP_NODES_MAX <= t->count) )
    {
        const uint32_t most = APP_NODES_MAX;

        kode_err_set("a stage holds %" PRIu32 " nodes at most", most);
        ok = false;
    }
    if ( ok && (0U != parent) )
    {
        uint32_t up_slot = KODE_SLOT_NONE;

        ok = (NULL != node_find(parent, &up_slot, &up)) && (up_slot == slot);
        if ( !ok )
        {
            kode_err_set("the parent is no node of this screen's stage");
        }
    }
    for ( uint32_t i = 0U; ok && (i < KSTAGE_NODES_MAX) && (KSTAGE_NODES_MAX == place); i++ )
    {
        if ( 0U == t->gen[i] )
        {
            place = i;
        }
    }
    if ( ok && (NULL != tex) )
    {
        t_index = tex_take(tex, &word);
        ok      = (TEX_NONE != t_index);
    }
    else if ( NULL != tex )
    {
        khal_free(tex->pixels);
        tex->pixels = NULL;
    }
    else
    {
        /* no texture */
    }
    if ( ok && (KSTAGE_NODE_LABEL == kind) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a label's text */
        text = (char *)khal_alloc_psram(STAGE_ALIGN, KODE_WIDGET_TEXT_MAX);
        if ( NULL == text )
        {
            kode_err_set("out of memory (%" PRIu32 " bytes)", (uint32_t)KODE_WIDGET_TEXT_MAX);
            ok = false;
        }
        else
        {
            text[0] = '\0';
        }
    }
    if ( ok )
    {
        const uint32_t    ngen   = node_gen_next();
        const bool        waited = kode_screen_frames_waited();
        const bool        hidden = hide || waited;
        const char       *key    = "";
        uint32_t          what   = (uint32_t)kind;
        kode_canvasbuf_t *b      = NULL;
        kode_send_t       s;

        if ( NULL != tex )
        {
            key = s_tex[t_index].key;
        }
        if ( hidden )
        {
            what |= KODE_STAGE_ADD_HIDDEN;
        }
        if ( KSTAGE_NODE_CANVAS == kind )
        {
            uint32_t refused = 0U;

            /* Black from the allocator. */
            b = kode_canvasbuf_open(kode_stage_node_make(slot, ngen, place), cw, ch, &refused);
            if ( NULL == b )
            {
                kode_err_set("out of memory (%" PRIu32 " bytes)", refused);
                ok = false;
            }
            /* A second buffer for the frames to read; with none they copy this one. */
            kode_canvasbuf_pair(b);
        }
        (void)memset(&s, 0, sizeof(s));
        s.op     = KODE_SCREEN_OP_STAGE_ADD;
        s.slot   = slot;
        s.widget = place;
        s.num[0] = (int32_t)what;
        s.num[1] = (int32_t)ngen;
        s.num[2] = (int32_t)parent;
        s.num[3] = (int32_t)word;
        s.text   = key;
        if ( NULL != tex )
        {
            s.pixels = tex->pixels;
        }
        if ( ok )
        {
            ok = kode_screen_send(&s);
        }
        if ( ok )
        {
            t->gen[place]    = ngen;
            t->parent[place] = (uint16_t)up;
            t->tex[place]    = (uint8_t)t_index;
            t->kind[place]   = (uint8_t)kind;
            t->text[place]   = text;
            t->known[place]  = true;
            text             = NULL;
            t->count++;
            node = kode_stage_node_make(slot, ngen, place);
            if ( KSTAGE_NODE_SPRITE == kind )
            {
                kode_motion_add(slot, place, kind, up, (float)s_tex[t_index].w, (float)s_tex[t_index].h, !hide);
            }
            else
            {
                kode_motion_add(slot, place, kind, up, (float)cw, (float)ch, !hide);
            }
            if ( waited && !hide )
            {
                node = shown_with_frame(t, slot, place, node);
            }
        }
        else
        {
            tex_unref(t_index);
            kode_canvasbuf_drop(b);
            if ( NULL != tex )
            {
                khal_free(tex->pixels);
            }
        }
        if ( NULL != tex )
        {
            tex->pixels = NULL;
        }
    }
    khal_free(text);
    return node;
}

kode_node_t kode_stage_node_add(const char *who, kstage_kind_t kind, kode_node_t parent,
                                kode_stage_tex_in_t *tex)
{
    kode_node_t node = 0U;

    if ( !kode_screen_lock_enter(who) )
    {
        if ( NULL != tex )
        {
            khal_free(tex->pixels);
            tex->pixels = NULL;
        }
    }
    else
    {
        if ( kind_ok(kind, tex) )
        {
            node = app_node_add(kind, parent, tex, 0U, 0U, false);
        }
        kode_screen_lock_leave();
    }
    return node;
}

kode_node_t kode_stage_canvas_add(const char *who, uint32_t w, uint32_t h)
{
    kode_node_t node = 0U;

    if ( kode_screen_lock_enter(who) )
    {
        if ( (0U == w) || (0U == h) || (KODE_CANVAS_WIDTH_MAX < w) || (KODE_CANVAS_HEIGHT_MAX < h) )
        {
            kode_err_set("a stage canvas is 1 to %" PRIu32 " wide and 1 to %" PRIu32 " high",
                         (uint32_t)KODE_CANVAS_WIDTH_MAX, (uint32_t)KODE_CANVAS_HEIGHT_MAX);
        }
        else
        {
            node = app_node_add(KSTAGE_NODE_CANVAS, 0U, NULL, w, h, false);
        }
        kode_screen_lock_leave();
    }
    return node;
}

bool kode_stage_label_set(const char *who, kode_node_t n, const char *text)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        app_stage_t *const t     = node_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && ((uint8_t)KSTAGE_NODE_LABEL != t->kind[place]) )
        {
            kode_err_set("this stage node is not a label");
            ok = false;
        }
        if ( ok && ((!t->known[place]) || (0 != strcmp(t->text[place], text))) )
        {
            kode_send_t s;

            (void)memset(&s, 0, sizeof(s));
            s.op     = KODE_SCREEN_OP_STAGE_SET;
            s.slot   = slot;
            s.num[0] = (int32_t)KODE_NODE_PROP_TEXT;
            s.num[3] = (int32_t)n;
            s.text   = text;
            ok       = kode_screen_change_send(&s);
            if ( ok )
            {
                /* Kept once it is posted or in the frame: the same text again posts nothing. */
                (void)memcpy(t->text[place], text, strlen(text) + 1U);
                t->known[place] = true;
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

void kode_stage_label_texts_forget(void)
{
    for ( uint32_t slot = 0U; slot < KODE_SCREENS_MAX; slot++ )
    {
        app_stage_t *const t = s_stages[slot];

        for ( uint32_t i = 0U; (NULL != t) && (i < KSTAGE_NODES_MAX); i++ )
        {
            t->known[i] = false;
        }
    }
}

bool kode_stage_node_kind(kode_node_t n, uint32_t *kind)
{
    uint32_t                 slot  = KODE_SLOT_NONE;
    uint32_t                 place = 0U;
    const app_stage_t *const t     = node_find(n, &slot, &place);

    if ( NULL != t )
    {
        *kind = (uint32_t)t->kind[place];
    }
    return NULL != t;
}

bool kode_stage_canvas_named(kode_node_t n)
{
    uint32_t                 slot  = KODE_SLOT_NONE;
    uint32_t                 place = 0U;
    const app_stage_t *const t     = node_find(n, &slot, &place);
    const bool               ok    = (NULL != t) && ((uint8_t)KSTAGE_NODE_CANVAS == t->kind[place]);

    if ( !ok )
    {
        kode_err_set("no such canvas");
    }
    return ok;
}

/**
 * @brief Put a crowd's copy back in, hidden and still: it stays the crowd's.
 * @param slot  Its slot.
 * @param n     Its handle.
 * @param place Its place.
 * @return true when posted; false with the error set.
 */
static bool copy_put(uint32_t slot, kode_node_t n, uint32_t place)
{
    const bool ok = change_post(slot, n, KODE_NODE_PROP_VISIBLE, 0, 0);

    if ( ok )
    {
        (void)kode_motion_ask(slot, KODE_ASK_CROWD_PUT, place, 0U);
    }
    return ok;
}

bool kode_stage_node_remove(const char *who, kode_node_t n)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        app_stage_t *const t     = node_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && (KSTAGE_BODY_NONE != kode_motion_ask(slot, KODE_ASK_COPY, place, 0U)) )
        {
            ok = copy_put(slot, n, place);
        }
        else if ( ok )
        {
            kode_send_t s;

            (void)memset(&s, 0, sizeof(s));
            s.op     = KODE_SCREEN_OP_STAGE_SET;
            s.slot   = slot;
            s.num[0] = (int32_t)KODE_NODE_PROP_REMOVE;
            s.num[3] = (int32_t)n;
            s.text   = "";
            ok       = kode_screen_send(&s);
            if ( ok )
            {
                places_remove(t, place);
            }
        }
        else
        {
            /* the error is set */
        }
        kode_screen_lock_leave();
    }
    return ok;
}

/**
 * @brief Post or note one property change of a node whose handle is checked.
 * @param slot Its screen's slot.
 * @param n    The node.
 * @param prop The property.
 * @param a    Its first value.
 * @param b    Its second value.
 * @return true when posted or noted; false with the error set.
 */
static bool change_post(uint32_t slot, kode_node_t n, uint32_t prop, int32_t a, int32_t b)
{
    kode_send_t s;

    (void)memset(&s, 0, sizeof(s));
    s.op     = KODE_SCREEN_OP_STAGE_SET;
    s.slot   = slot;
    s.num[0] = (int32_t)prop;
    s.num[1] = a;
    s.num[2] = b;
    s.num[3] = (int32_t)n;
    s.text   = "";
    return kode_screen_change_send(&s);
}

/**
 * @brief The live sprite a handle names; the caller holds the screen lock.
 * @param n     The handle.
 * @param slot  Out: its screen's slot.
 * @param place Out: its place.
 * @return The slot's table; NULL with the error set when it names no live
 *         node, or one that is no sprite.
 */
static app_stage_t *sprite_find(kode_node_t n, uint32_t *slot, uint32_t *place)
{
    app_stage_t *t = node_find(n, slot, place);

    if ( (NULL != t) && ((uint8_t)KSTAGE_NODE_SPRITE != t->kind[*place]) )
    {
        kode_err_set("this stage node is not a sprite");
        t = NULL;
    }
    return t;
}

/**
 * @brief Whether a picture of a size cuts into equal frames.
 * @param w    Its width.
 * @param h    Its height.
 * @param cols Frames across, 1 or more.
 * @param rows Frames down, 1 or more.
 * @return true when the columns divide its width and the rows its height.
 */
static bool cut_even(uint32_t w, uint32_t h, uint32_t cols, uint32_t rows)
{
    return (0U == (w % cols)) && (0U == (h % rows));
}

/**
 * @brief Post or note a sprite's cut and frame, and keep them once posted.
 * @param t     The slot's table.
 * @param slot  The sprite's slot.
 * @param place Its place.
 * @param n     Its handle.
 * @param cols  Frames across, checked.
 * @param rows  Frames down, checked.
 * @param frame The frame shown, checked.
 * @return true when posted or noted; false with the error set.
 */
static bool frame_post(app_stage_t *t, uint32_t slot, uint32_t place, kode_node_t n, uint32_t cols, uint32_t rows,
                       uint32_t frame)
{
    /* One change carries the cut with the frame: the last one noted for a frame is the whole state. */
    uint32_t const cut = cols | (rows << KODE_NODE_FRAME_ROWS_SHIFT);
    bool const     ok  = change_post(slot, n, KODE_NODE_PROP_FRAME, (int32_t)frame, (int32_t)cut);

    if ( ok )
    {
        /* A live sprite always holds its texture. */
        const app_tex_t *const x  = &s_tex[t->tex[place]];
        uint32_t const         fw = x->w / cols;
        uint32_t const         fh = x->h / rows;

        t->cols[place] = cols;
        t->rows[place] = rows;
        kode_motion_cut(slot, place, (float)fw, (float)fh, cols * rows, frame);
    }
    return ok;
}

bool kode_stage_frames_set(const char *who, kode_node_t n, uint32_t cols, uint32_t rows)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        app_stage_t *const t     = sprite_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && ((0U == cols) || (0U == rows)) )
        {
            kode_err_set("a sprite's columns and rows are 1 or more");
            ok = false;
        }
        if ( ok )
        {
            /* A live sprite always holds its texture: it is made with one, and another replaces it. */
            uint32_t const tw = s_tex[t->tex[place]].w;
            uint32_t const th = s_tex[t->tex[place]].h;

            if ( !cut_even(tw, th, cols, rows) )
            {
                kode_err_set("a picture of %" PRIu32 " x %" PRIu32 " does not cut into %" PRIu32 " x %" PRIu32
                             " equal frames", tw, th, cols, rows);
                ok = false;
            }
        }
        if ( ok )
        {
            ok = frame_post(t, slot, place, n, cols, rows, 0U);
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_frame_show(const char *who, kode_node_t n, uint32_t frame)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        app_stage_t *const t     = sprite_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && ((frame / t->cols[place]) >= t->rows[place]) )
        {
            kode_err_set("frame %" PRIu32 " is past the sprite's last, %" PRIu32, frame,
                         (t->cols[place] * t->rows[place]) - 1U);
            ok = false;
        }
        if ( ok )
        {
            ok = frame_post(t, slot, place, n, t->cols[place], t->rows[place], frame);
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_play_once(const char *who, kode_node_t n, float per_second)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        app_stage_t *const t     = sprite_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok )
        {
            ok = frame_post(t, slot, place, n, t->cols[place], t->rows[place], 0U);
        }
        if ( ok )
        {
            /* The body first, then the post: a step between plays it from frame 0, shown. */
            ok = kode_motion_set(slot, place, KODE_MOTION_ONCE, per_second, 0.0f)
                 && change_post(slot, n, KODE_NODE_PROP_VISIBLE, 1, 0);
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_centre(const char *who, kode_node_t n, float x, float y)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = node_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && ((uint8_t)KSTAGE_NODE_GROUP == t->kind[place]) )
        {
            kode_err_set("a group has no box to centre");
            ok = false;
        }
        if ( ok )
        {
            /* The body first, then the post: the screen puts the node where the body is when it reads it. */
            kode_motion_centre(slot, place, x, y);
            ok = change_post(slot, n, KODE_NODE_PROP_CENTRE, 0, 0);
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_hit_box(const char *who, kode_node_t n, const kstage_box_t *box)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = sprite_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok )
        {
            /* Read by the questions on this side alone: nothing goes to the glass. */
            kode_motion_hit(slot, place, box);
        }
        kode_screen_lock_leave();
    }
    return ok;
}

/**
 * @brief Whether a sprite shows the texture held under a key.
 * @param t     The slot's table.
 * @param place The sprite's place.
 * @param key   The file's path.
 * @return true when it does.
 */
static bool sprite_shows(const app_stage_t *t, uint32_t place, const char *key)
{
    return (TEX_NONE != t->tex[place]) && (NULL != s_tex) && ('\0' != key[0]) &&
           (0 == strcmp(s_tex[t->tex[place]].key, key));
}

bool kode_stage_sprite_shows(const char *who, kode_node_t n, const char *path, bool *same)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = sprite_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok )
        {
            *same = sprite_shows(t, place, path);
        }
        kode_screen_lock_leave();
    }
    return ok;
}

/**
 * @brief Post a sprite's other texture, and hand the reference it held back.
 * @param t     The slot's table.
 * @param slot  The sprite's slot.
 * @param place Its place.
 * @param n     Its handle.
 * @param tex   The texture, its pixels taken on every outcome.
 * @return true when posted; false with the error set.
 */
static bool image_post(app_stage_t *t, uint32_t slot, uint32_t place, kode_node_t n, kode_stage_tex_in_t *tex)
{
    uint32_t       word = 0U;
    uint32_t const i    = tex_take(tex, &word);
    bool           ok   = (TEX_NONE != i);

    if ( ok && !cut_even(s_tex[i].w, s_tex[i].h, t->cols[place], t->rows[place]) )
    {
        kode_err_set("%s is %" PRIu32 " x %" PRIu32 ": it does not cut into the sprite's %" PRIu32 " x %" PRIu32
                     " frames", s_tex[i].key, s_tex[i].w, s_tex[i].h, t->cols[place], t->rows[place]);
        ok = false;
    }
    if ( ok )
    {
        kode_send_t s;

        (void)memset(&s, 0, sizeof(s));
        s.op     = KODE_SCREEN_OP_STAGE_IMAGE;
        s.slot   = slot;
        s.widget = place;
        s.num[1] = (int32_t)word;
        s.num[3] = (int32_t)n;
        s.text   = s_tex[i].key;
        s.pixels = tex->pixels;
        ok       = kode_screen_send(&s);
    }
    if ( ok )
    {
        uint32_t const fw = s_tex[i].w / t->cols[place];
        uint32_t const fh = s_tex[i].h / t->rows[place];

        tex_unref(t->tex[place]);
        t->tex[place] = (uint8_t)i;
        /* The same frame of the new picture: only the body's size changes. */
        kode_motion_prop(slot, place, KODE_NODE_PROP_SIZE, (float)fw, (float)fh);
    }
    else
    {
        tex_unref(i);
        khal_free(tex->pixels);
    }
    tex->pixels = NULL;
    return ok;
}

bool kode_stage_image_set(const char *who, kode_node_t n, kode_stage_tex_in_t *tex)
{
    bool ok = kode_screen_lock_enter(who);

    if ( !ok )
    {
        khal_free(tex->pixels);
        tex->pixels = NULL;
    }
    else
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        app_stage_t *const t     = sprite_find(n, &slot, &place);
        const char        *key   = "";

        if ( NULL != tex->key )
        {
            key = tex->key;
        }
        ok = (NULL != t);
        if ( ok && sprite_shows(t, place, key) )
        {
            /* The picture it shows: nothing to post. */
            khal_free(tex->pixels);
            tex->pixels = NULL;
        }
        else if ( ok )
        {
            ok = image_post(t, slot, place, n, tex);
        }
        else
        {
            khal_free(tex->pixels);
            tex->pixels = NULL;
        }
        kode_screen_lock_leave();
    }
    return ok;
}

/**
 * @brief Check a new parent for a node: of the same stage, and not the node or one under it.
 * @param t     The slot's table.
 * @param slot  The node's slot.
 * @param place The node's place.
 * @param p     The new parent's handle; 0 for the stage.
 * @param up    Out: the parent's place; PLACE_NONE for the stage.
 * @return true when it may be; false with the error set.
 */
static bool parent_ok(const app_stage_t *t, uint32_t slot, uint32_t place, kode_node_t p, uint32_t *up)
{
    uint32_t up_slot = KODE_SLOT_NONE;
    bool     ok      = true;

    *up = PLACE_NONE;
    if ( 0U != p )
    {
        ok = (NULL != node_find(p, &up_slot, up)) && (up_slot == slot);
        if ( !ok )
        {
            kode_err_set("the parent is no node of this screen's stage");
        }
        else if ( place_under(t, *up, place) )
        {
            kode_err_set("a node cannot go under itself");
            ok = false;
        }
        else
        {
            /* a parent it may have */
        }
    }
    return ok;
}

/**
 * @brief What a kind is called in an error.
 * @param kind The node's kind.
 * @return "a sprite", "a rectangle"...
 */
static const char *kind_name(kstage_kind_t kind)
{
    static const char *const NAMES[KSTAGE_NODE_KIND_COUNT] = {
        "a sprite", "a rectangle", "a circle", "a line", "a label", "a canvas", "a group",
    };
    const char *name = "a stage node";

    if ( (uint32_t)KSTAGE_NODE_KIND_COUNT > (uint32_t)kind )
    {
        name = NAMES[kind];
    }
    return name;
}

/**
 * @brief Whether a kind has a colour of its own: a shape's or a label's.
 * @param kind The node's kind.
 * @return true when it has; false with the error set.
 */
static bool colour_ok(kstage_kind_t kind)
{
    const bool ok = (KSTAGE_NODE_RECT == kind) || (KSTAGE_NODE_CIRCLE == kind) || (KSTAGE_NODE_LINE == kind)
                    || (KSTAGE_NODE_LABEL == kind);

    if ( !ok )
    {
        kode_err_set("%s has no colour", kind_name(kind));
    }
    return ok;
}

/**
 * @brief Whether a size or a radius fits the kind it is set on.
 *
 * A rectangle's size and a circle's radius are 0 or more; a line's run
 * takes either sign; the other kinds have neither. Any other property passes.
 *
 * @param kind The node's kind.
 * @param prop The KODE_NODE_PROP_*.
 * @param a    Its first value, finite.
 * @param b    Its second value, finite.
 * @return true when it fits; false with the error set.
 */
static bool prop_extent_ok(kstage_kind_t kind, uint32_t prop, float a, float b)
{
    bool ok = true;

    if ( KODE_NODE_PROP_SIZE == prop )
    {
        if ( KSTAGE_NODE_RECT == kind )
        {
            ok = (0.0f <= a) && (0.0f <= b);
            if ( !ok )
            {
                kode_err_set("a rectangle's size is 0 or more");
            }
        }
        else if ( KSTAGE_NODE_LINE != kind )
        {
            kode_err_set("%s has no size of its own", kind_name(kind));
            ok = false;
        }
        else
        {
            /* a line runs either way */
        }
    }
    else if ( KODE_NODE_PROP_RADIUS == prop )
    {
        if ( KSTAGE_NODE_CIRCLE != kind )
        {
            kode_err_set("%s has no radius", kind_name(kind));
            ok = false;
        }
        else if ( 0.0f > a )
        {
            kode_err_set("a circle's radius is 0 or more");
            ok = false;
        }
        else
        {
            /* a radius it may have */
        }
    }
    else
    {
        /* no extent */
    }
    return ok;
}

bool kode_stage_node_set(const char *who, kode_node_t n, uint32_t prop, int32_t a, int32_t b)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        uint32_t           up    = PLACE_NONE;
        app_stage_t *const t     = node_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && (KODE_NODE_PROP_VISIBLE != prop) && (KODE_NODE_PROP_LAYER != prop)
             && (KODE_NODE_PROP_COLOR != prop) && (KODE_NODE_PROP_PARENT != prop)
             && (KODE_NODE_PROP_MIRROR != prop) && (KODE_NODE_PROP_OPACITY != prop) )
        {
            kode_err_set("no such property of whole numbers");
            ok = false;
        }
        if ( ok && (KODE_NODE_PROP_COLOR == prop) )
        {
            ok = colour_ok((kstage_kind_t)t->kind[place]);
        }
        if ( ok && (KODE_NODE_PROP_PARENT == prop) )
        {
            ok = parent_ok(t, slot, place, (kode_node_t)(uint32_t)a, &up);
        }
        if ( ok && (KODE_NODE_PROP_OPACITY == prop) && ((0 > a) || ((int32_t)KSTAGE_OPAQUE < a)) )
        {
            kode_err_set("an opacity is 0 to %" PRIu32, (uint32_t)KSTAGE_OPAQUE);
            ok = false;
        }
        if ( ok )
        {
            const uint32_t was_up = t->parent[place];
            float          was    = 0.0f;
            float          unused = 0.0f;

            /* The body first, then the post (kode_motion.c): a step between reads the new one. */
            (void)kode_motion_get(slot, place, KODE_NODE_PROP_VISIBLE, &was, &unused);
            if ( KODE_NODE_PROP_PARENT == prop )
            {
                t->parent[place] = (uint16_t)up;
                kode_motion_parent(slot, place, up);
            }
            float was_b = 0.0f;
            float was_d = 0.0f;

            if ( KODE_NODE_PROP_VISIBLE == prop )
            {
                kode_motion_shown(slot, place, 0 != a);
            }
            if ( KODE_NODE_PROP_MIRROR == prop )
            {
                (void)kode_motion_get(slot, place, KODE_NODE_PROP_MIRROR, &was_b, &was_d);
                kode_motion_prop(slot, place, prop, (float)a, (float)b);
            }
            ok = change_post(slot, n, prop, a, b);
            if ( (!ok) && (KODE_NODE_PROP_MIRROR == prop) )
            {
                kode_motion_prop(slot, place, prop, was_b, was_d);
            }
            if ( (!ok) && (KODE_NODE_PROP_PARENT == prop) )
            {
                t->parent[place] = (uint16_t)was_up;
                kode_motion_parent(slot, place, was_up);
            }
            if ( (!ok) && (KODE_NODE_PROP_VISIBLE == prop) )
            {
                kode_motion_shown(slot, place, 0.0f != was);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_node_setf(const char *who, kode_node_t n, uint32_t prop, float a, float b)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = node_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && (KODE_NODE_PROP_POSITION != prop) && (KODE_NODE_PROP_SIZE != prop)
             && (KODE_NODE_PROP_SCALE != prop) && (KODE_NODE_PROP_TURN != prop)
             && (KODE_NODE_PROP_RADIUS != prop) )
        {
            kode_err_set("no such property of floats");
            ok = false;
        }
        if ( ok && ((0 == isfinite(a)) || (0 == isfinite(b))) )
        {
            kode_err_set("a stage node's values are finite");
            ok = false;
        }
        if ( ok )
        {
            ok = prop_extent_ok((kstage_kind_t)t->kind[place], prop, a, b);
        }
        if ( ok )
        {
            float was_a = 0.0f;
            float was_b = 0.0f;

            /* The body first, then the post (kode_motion.c): a step between reads the new one. */
            (void)kode_motion_get(slot, place, prop, &was_a, &was_b);
            float centred = 0.0f;

            kode_motion_prop(slot, place, prop, a, b);
            ok = change_post(slot, n, prop, kode_f32_bits(a), kode_f32_bits(b));
            if ( !ok )
            {
                kode_motion_prop(slot, place, prop, was_a, was_b);
            }
            /* A new size moves a node kept centred: its body has moved, the glass follows. */
            if ( ok && (KODE_NODE_PROP_SIZE == prop)
                 && kode_motion_get(slot, place, KODE_NODE_PROP_CENTRE, &centred, &was_b) && (0.0f != centred) )
            {
                ok = change_post(slot, n, KODE_NODE_PROP_CENTRE, 0, 0);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_node_move(const char *who, kode_node_t n, float dx, float dy)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = node_find(n, &slot, &place);
        float                    was_x = 0.0f;
        float                    was_y = 0.0f;
        float                    x     = 0.0f;
        float                    y     = 0.0f;

        ok = (NULL != t);
        if ( ok )
        {
            (void)kode_motion_at(slot, place, &was_x, &was_y);
            x = was_x + dx;
            y = was_y + dy;
            ok = (0 != isfinite(x)) && (0 != isfinite(y));
            if ( !ok )
            {
                kode_err_set("a position is a number");
            }
        }
        if ( ok )
        {
            /* The body first, then the post (kode_motion.c): a step between reads the new one. */
            kode_motion_prop(slot, place, KODE_NODE_PROP_POSITION, x, y);
            ok = change_post(slot, n, KODE_NODE_PROP_POSITION, kode_f32_bits(x), kode_f32_bits(y));
            if ( !ok )
            {
                kode_motion_prop(slot, place, KODE_NODE_PROP_POSITION, was_x, was_y);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_node_get(const char *who, kode_node_t n, uint32_t prop, float *a, float *b)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = node_find(n, &slot, &place);

        ok = (NULL != t) && kode_motion_get(slot, place, prop, a, b);
        kode_screen_lock_leave();
    }
    return ok;
}

/**
 * @brief Post a request for the stage of the screen being built.
 * @param s What to post; its slot is set here.
 * @return true when posted; false with the error set.
 */
static bool built_post(kode_send_t *s)
{
    uint32_t gen = 0U;
    bool     ok  = kode_built_slot(&s->slot, &gen);

    if ( ok )
    {
        ok = kode_screen_send(s);
    }
    return ok;
}

bool kode_stage_size_set(const char *who, uint32_t w, uint32_t h)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        if ( (0U == w) || (0U == h) || (KSTAGE_SIDE_MAX < w) || (KSTAGE_SIDE_MAX < h) )
        {
            kode_err_set("a stage is 1 to %" PRIu32 " pixels a side", (uint32_t)KSTAGE_SIDE_MAX);
            ok = false;
        }
        else
        {
            kode_send_t s;

            (void)memset(&s, 0, sizeof(s));
            s.op     = KODE_SCREEN_OP_STAGE_SIZE;
            s.num[0] = (int32_t)w;
            s.num[1] = (int32_t)h;
            s.text   = "";
            ok       = built_post(&s);
            if ( ok && (NULL != stage_take(s.slot)) )
            {
                kode_motion_size(s.slot, w, h);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_bg_tex_set(const char *who, kode_stage_tex_in_t *tex)
{
    bool ok = kode_screen_lock_enter(who);

    if ( NULL == tex )
    {
        if ( ok )
        {
            kode_err_set("a background's texture is needed");
            kode_screen_lock_leave();
        }
        ok = false;
    }
    else if ( !ok )
    {
        khal_free(tex->pixels);
        tex->pixels = NULL;
    }
    else
    {
        uint32_t     slot = KODE_SLOT_NONE;
        uint32_t     gen  = 0U;
        uint32_t     word = 0U;
        uint32_t     i    = TEX_NONE;
        app_stage_t *t    = NULL;

        ok = kode_built_slot(&slot, &gen);
        if ( ok )
        {
            t  = stage_take(slot);
            ok = (NULL != t);
        }
        if ( ok )
        {
            i  = tex_take(tex, &word);
            ok = (TEX_NONE != i);
        }
        else
        {
            khal_free(tex->pixels);
        }
        if ( ok )
        {
            kode_send_t s;

            (void)memset(&s, 0, sizeof(s));
            s.op     = KODE_SCREEN_OP_STAGE_BG;
            s.slot   = slot;
            s.num[3] = (int32_t)word;
            s.text   = s_tex[i].key;
            s.pixels = tex->pixels;
            ok       = kode_screen_send(&s);
            if ( ok )
            {
                tex_unref(t->bg_tex);
                t->bg_tex = (uint8_t)i;
            }
            else
            {
                tex_unref(i);
                khal_free(tex->pixels);
            }
        }
        tex->pixels = NULL;
        kode_screen_lock_leave();
    }
    return ok;
}

void kode_stage_app_bg_drop(uint32_t slot)
{
    if ( KODE_SCREENS_MAX > slot )
    {
        app_stage_t *const t = s_stages[slot];

        if ( NULL != t )
        {
            tex_unref(t->bg_tex);
            t->bg_tex = TEX_NONE;
        }
    }
}

void kode_stage_app_screen_changed(uint32_t slot)
{
    if ( KODE_SCREENS_MAX > slot )
    {
        app_stage_t *const t = s_stages[slot];

        if ( NULL != t )
        {
            for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
            {
                if ( 0U != t->gen[i] )
                {
                    place_free(t, i);
                }
            }
            tex_unref(t->bg_tex);
            t->bg_tex = TEX_NONE;
            t->count  = 0U;
            kode_motion_clear(slot);
        }
    }
}

/* ---- Games ---- */

bool kode_stage_motion(const char *who, kode_node_t n, kode_motion_t what, float a, float b)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = node_find(n, &slot, &place);

        ok = (NULL != t);
        if ( ok && (KODE_MOTION_ANIMATE == what) && ((uint8_t)KSTAGE_NODE_SPRITE != t->kind[place]) )
        {
            kode_err_set("this stage node is not a sprite");
            ok = false;
        }
        if ( ok )
        {
            ok = kode_motion_set(slot, place, what, a, b);
        }
        if ( ok )
        {
            /* Nothing to set on the glass: the post wakes the frames. */
            ok = change_post(slot, n, KODE_NODE_PROP_MOTION, 0, 0);
        }
        kode_screen_lock_leave();
    }
    return ok;
}

/**
 * @brief The live crowd a handle names; the caller holds the screen lock.
 * @param n     The handle.
 * @param slot  Out: its screen's slot.
 * @param place Out: its place.
 * @return The slot's table; NULL with the error set when it names no live
 *         group, or one with no copy.
 */
static app_stage_t *crowd_find(kode_node_t n, uint32_t *slot, uint32_t *place)
{
    app_stage_t *t = node_find(n, slot, place);

    if ( (NULL != t) && (KSTAGE_BODY_NONE == kode_motion_ask(*slot, KODE_ASK_CROWD, *place, 0U)) )
    {
        kode_err_set("this stage node is not a crowd");
        t = NULL;
    }
    return t;
}

/**
 * @brief Post where a body is now, from its body: after a bounce.
 * @param slot  Its screen's slot.
 * @param place Its place.
 * @param n     Its handle.
 * @return true when posted or noted; false with the error set.
 */
static bool place_post(uint32_t slot, uint32_t place, kode_node_t n)
{
    float x = 0.0f;
    float y = 0.0f;

    (void)kode_motion_at(slot, place, &x, &y);
    return change_post(slot, n, KODE_NODE_PROP_POSITION, kode_f32_bits(x), kode_f32_bits(y));
}

bool kode_stage_ask(const char *who, kode_ask_t ask, kode_node_t a, kode_node_t b, kode_node_t *out)
{
    bool ok = kode_screen_lock_enter(who);

    *out = 0U;
    if ( ok )
    {
        uint32_t           slot_a  = KODE_SLOT_NONE;
        uint32_t           slot_b  = KODE_SLOT_NONE;
        uint32_t           place_a = 0U;
        uint32_t           place_b = 0U;
        const app_stage_t *t       = NULL;

        if ( KODE_ASK_CROWD_TOUCH == ask )
        {
            t = crowd_find(a, &slot_a, &place_a);
        }
        else
        {
            t = node_find(a, &slot_a, &place_a);
        }
        ok = (NULL != t);
        if ( ok && (KODE_ASK_OFF != ask) )
        {
            if ( KODE_ASK_CROWD_BOUNCE == ask )
            {
                ok = (NULL != crowd_find(b, &slot_b, &place_b));
            }
            else
            {
                ok = (NULL != node_find(b, &slot_b, &place_b));
            }
            if ( ok && (slot_a != slot_b) )
            {
                kode_err_set("the two nodes are on different stages");
                ok = false;
            }
        }
        if ( ok )
        {
            const uint32_t got = kode_motion_ask(slot_a, ask, place_a, place_b);

            if ( KSTAGE_NODES_MAX > got )
            {
                *out = kode_stage_node_make(slot_a, t->gen[got], got);
            }
            if ( (0U != *out) && ((KODE_ASK_BOUNCE == ask) || (KODE_ASK_CROWD_BOUNCE == ask)) )
            {
                /* It was put clear: the glass is told where. */
                ok = place_post(slot_a, place_a, a);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

kode_node_t kode_stage_copy_add(const char *who, kode_node_t crowd, kode_stage_tex_in_t *tex)
{
    kode_node_t node = 0U;

    if ( !kode_screen_lock_enter(who) )
    {
        khal_free(tex->pixels);
        tex->pixels = NULL;
    }
    else
    {
        uint32_t slot  = KODE_SLOT_NONE;
        uint32_t place = 0U;
        uint32_t up    = 0U;

        node = app_node_add(KSTAGE_NODE_SPRITE, crowd, tex, 0U, 0U, true);
        if ( (0U != node) && (NULL != node_find(node, &slot, &place)) && (NULL != node_find(crowd, &slot, &up)) )
        {
            kode_motion_crowd(slot, place, up);
        }
        kode_screen_lock_leave();
    }
    return node;
}

/**
 * @brief Give a copy its crowd's cut and rate: kept in the table, written in its body.
 * @param t     The slot's table.
 * @param slot  The slot.
 * @param crowd The crowd's place.
 * @param at    The copy's place.
 */
static void copy_dress(app_stage_t *t, uint32_t slot, uint32_t crowd, uint32_t at)
{
    /* A live copy always holds its texture, which a crowd's cut divides evenly. */
    const app_tex_t *const x = &s_tex[t->tex[at]];
    uint32_t               w = 0U;
    uint32_t               h = 0U;

    t->cols[at] = t->cols[crowd];
    t->rows[at] = t->rows[crowd];
    w           = x->w / t->cols[at];
    h           = x->h / t->rows[at];
    kode_motion_cut(slot, at, (float)w, (float)h, t->cols[at] * t->rows[at], 0U);
    (void)kode_motion_set(slot, at, KODE_MOTION_ANIMATE, t->fps[crowd], 0.0f);
}

/**
 * @brief Whether a place holds a copy of a crowd that is out.
 * @param t     The slot's table.
 * @param slot  The slot.
 * @param crowd The crowd's place.
 * @param at    The place.
 * @return true when it does.
 */
static bool copy_out(const app_stage_t *t, uint32_t slot, uint32_t crowd, uint32_t at)
{
    return (0U != t->gen[at]) && ((uint32_t)t->parent[at] == crowd)
           && (KSTAGE_BODY_NONE == kode_motion_ask(slot, KODE_ASK_IN, at, 0U));
}

bool kode_stage_crowd_frames(const char *who, kode_node_t c, uint32_t cols, uint32_t rows)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           crowd = 0U;
        app_stage_t *const t     = crowd_find(c, &slot, &crowd);
        uint32_t           first = PLACE_NONE;

        ok = (NULL != t);
        if ( ok && ((0U == cols) || (0U == rows)) )
        {
            kode_err_set("a sprite's columns and rows are 1 or more");
            ok = false;
        }
        for ( uint32_t i = 0U; ok && (PLACE_NONE == first) && (i < KSTAGE_NODES_MAX); i++ )
        {
            if ( (0U != t->gen[i]) && ((uint32_t)t->parent[i] == crowd) )
            {
                first = i;
            }
        }
        if ( ok && (PLACE_NONE != first) )
        {
            /* Every copy shows the crowd's one picture. */
            const app_tex_t *const x = &s_tex[t->tex[first]];

            if ( !cut_even(x->w, x->h, cols, rows) )
            {
                kode_err_set("a picture of %" PRIu32 " x %" PRIu32 " does not cut into %" PRIu32 " x %" PRIu32
                             " equal frames", x->w, x->h, cols, rows);
                ok = false;
            }
        }
        if ( ok )
        {
            t->cols[crowd] = cols;
            t->rows[crowd] = rows;
        }
        for ( uint32_t i = 0U; ok && (i < KSTAGE_NODES_MAX); i++ )
        {
            if ( copy_out(t, slot, crowd, i) )
            {
                ok = frame_post(t, slot, i, kode_stage_node_make(slot, t->gen[i], i), cols, rows, 0U);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_crowd_animate(const char *who, kode_node_t c, float per_second)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           crowd = 0U;
        app_stage_t *const t     = crowd_find(c, &slot, &crowd);

        ok = (NULL != t);
        if ( ok )
        {
            t->fps[crowd] = per_second;
        }
        for ( uint32_t i = 0U; ok && (i < KSTAGE_NODES_MAX); i++ )
        {
            if ( copy_out(t, slot, crowd, i) )
            {
                ok = kode_motion_set(slot, i, KODE_MOTION_ANIMATE, per_second, 0.0f)
                     && change_post(slot, kode_stage_node_make(slot, t->gen[i], i), KODE_NODE_PROP_MOTION, 0, 0);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_crowd_clear(const char *who, kode_node_t c)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 crowd = 0U;
        const app_stage_t *const t     = crowd_find(c, &slot, &crowd);

        ok = (NULL != t);
        for ( uint32_t i = 0U; ok && (i < KSTAGE_NODES_MAX); i++ )
        {
            if ( copy_out(t, slot, crowd, i) )
            {
                ok = copy_put(slot, kode_stage_node_make(slot, t->gen[i], i), i);
            }
        }
        kode_screen_lock_leave();
    }
    return ok;
}

kode_node_t kode_stage_spawn(const char *who, kode_node_t crowd, float x, float y)
{
    kode_node_t node = 0U;
    bool        ok   = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t           slot  = KODE_SLOT_NONE;
        uint32_t           place = 0U;
        app_stage_t *const t     = crowd_find(crowd, &slot, &place);
        uint32_t           at    = KSTAGE_BODY_NONE;

        if ( NULL != t )
        {
            /* Out and at its place in one hold of the bodies' lock: no step sees it elsewhere. */
            at = kode_motion_spawn(slot, place, x, y);
            if ( KSTAGE_NODES_MAX <= at )
            {
                kode_err_set("every copy of the crowd is out");
            }
        }
        if ( KSTAGE_NODES_MAX > at )
        {
            /* Its crowd's cut and rate, which its own calls of the last time out gave way to. */
            copy_dress(t, slot, place, at);

            /* A new handle for this time out: the last time's names nothing. */
            const kode_node_t was  = kode_stage_node_make(slot, t->gen[at], at);
            const uint32_t    ngen = node_gen_next();
            const kode_node_t c    = kode_stage_node_make(slot, ngen, at);
            const uint32_t    cut  = t->cols[at] | (t->rows[at] << KODE_NODE_FRAME_ROWS_SHIFT);

            /* Its looks set back and its place, then shown: no frame shows it as it was. */
            const int32_t clean[SPAWN_CHANGES][SPAWN_VALUES] = {
                { (int32_t)KODE_NODE_PROP_POSITION, kode_f32_bits(x), kode_f32_bits(y) },
                { (int32_t)KODE_NODE_PROP_SCALE, kode_f32_bits(1.0f), kode_f32_bits(1.0f) },
                { (int32_t)KODE_NODE_PROP_TURN, kode_f32_bits(0.0f), 0 },
                { (int32_t)KODE_NODE_PROP_MIRROR, 0, 0 },
                { (int32_t)KODE_NODE_PROP_OPACITY, (int32_t)KSTAGE_OPAQUE, 0 },
                { (int32_t)KODE_NODE_PROP_FRAME, 0, (int32_t)cut },
                { (int32_t)KODE_NODE_PROP_VISIBLE, 1, 0 },
            };

            ok = change_post(slot, was, KODE_NODE_PROP_RENAME, (int32_t)ngen, 0);
            if ( ok )
            {
                t->gen[at] = ngen;
            }
            for ( uint32_t i = 0U; ok && (i < SPAWN_CHANGES); i++ )
            {
                ok = change_post(slot, c, (uint32_t)clean[i][0], clean[i][1], clean[i][2]);
            }
            if ( ok )
            {
                node = c;
            }
            else
            {
                /* Not all of it reached the screen: the copy goes back in, hidden. */
                (void)change_post(slot, kode_stage_node_make(slot, t->gen[at], at), KODE_NODE_PROP_VISIBLE, 0, 0);
                (void)kode_motion_ask(slot, KODE_ASK_CROWD_PUT, at, 0U);
            }
        }
        kode_screen_lock_leave();
    }
    return node;
}

bool kode_stage_flourish(const char *who, uint8_t op, float x, float y, uint32_t rgb)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        kode_send_t s;

        (void)memset(&s, 0, sizeof(s));
        s.op     = op;
        s.num[0] = kode_f32_bits(x);
        s.num[1] = kode_f32_bits(y);
        s.num[2] = (int32_t)rgb;
        s.text   = "";
        ok       = built_post(&s);
        kode_screen_lock_leave();
    }
    return ok;
}

bool kode_stage_burst_from(const char *who, kode_node_t n, uint32_t rgb)
{
    bool ok = kode_screen_lock_enter(who);

    if ( ok )
    {
        uint32_t                 slot  = KODE_SLOT_NONE;
        uint32_t                 place = 0U;
        const app_stage_t *const t     = node_find(n, &slot, &place);
        float                    x     = 0.0f;
        float                    y     = 0.0f;

        /* Read once, now: the node may be removed or come out again on the next line. */
        ok = (NULL != t) && kode_motion_middle(slot, place, &x, &y);
        if ( ok )
        {
            kode_send_t s;

            (void)memset(&s, 0, sizeof(s));
            s.op     = KODE_SCREEN_OP_STAGE_BURST;
            s.slot   = slot;
            s.num[0] = kode_f32_bits(x);
            s.num[1] = kode_f32_bits(y);
            s.num[2] = (int32_t)rgb;
            s.text   = "";
            ok       = kode_screen_send(&s);
        }
        kode_screen_lock_leave();
    }
    return ok;
}
