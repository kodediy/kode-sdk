/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_tex.c
 * @brief The stage's texture table: blocks shared by key, freed with their last reference.
 *
 * An id is the slot's place plus one in its low bits and the slot's
 * generation above them, so an id kept past its texture's end names nothing
 * once the slot is taken again.
 */
#include "kstage_tex.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "khal_system.h"

#define TEX_ID_SHIFT  8U                                 /**< Bits of an id that hold the slot's place plus one. */
#define TEX_ID_SLOT   0xFFU                              /**< Mask of those bits: the low TEX_ID_SHIFT. */
#define TEX_GEN_MAX   (UINT32_MAX >> TEX_ID_SHIFT)       /**< The last generation; the next is 0. */

_Static_assert((TEX_ID_SLOT | (TEX_GEN_MAX << TEX_ID_SHIFT)) == UINT32_MAX, "the place and the generation fill an id");

_Static_assert(KSTAGE_TEX_MAX < TEX_ID_SLOT, "every slot's place plus one fits below the generation");
_Static_assert(KSTAGE_TEX_SIDE_MAX <= (uint32_t)INT16_MAX, "a side in 16.16 stays inside an int32_t");

void kstage_tex_from_rgba(void *pixels, uint32_t count)
{
    if ( NULL != pixels )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the caller's block is bytes, BGRA8888 pixels four at a time */
        uint8_t *const px = (uint8_t *)pixels;

        for ( uint32_t i = 0U; i < count; i++ )
        {
            uint8_t *const p   = &px[(size_t)i * KSTAGE_BGRA_BYTES];
            uint8_t const  red = p[KSTAGE_BGRA_B];

            p[KSTAGE_BGRA_B] = p[KSTAGE_BGRA_R];
            p[KSTAGE_BGRA_R] = red;
        }
    }
}

/**
 * @brief The slot an id names while its texture is held.
 * @param t  The table, possibly NULL.
 * @param id The id.
 * @return The slot's place, or KSTAGE_TEX_MAX for none.
 */
static uint32_t slot_of(const kstage_tex_table_t *t, uint32_t id)
{
    uint32_t       at  = KSTAGE_TEX_MAX;
    uint32_t const low = id & TEX_ID_SLOT;

    if ( (NULL != t) && (0U != low) && (KSTAGE_TEX_MAX >= low) )
    {
        const kstage_tex_t *const s = &t->slot[low - 1U];

        if ( (0U != s->refs) && ((id >> TEX_ID_SHIFT) == s->gen) )
        {
            at = low - 1U;
        }
    }
    return at;
}

/**
 * @brief The length of a key, counted no further than KSTAGE_TEX_KEY_MAX.
 * @param key The key, not NULL.
 * @return Its bytes without the terminator; KSTAGE_TEX_KEY_MAX for one too long.
 */
static uint32_t key_len(const char *key)
{
    uint32_t n = 0U;

    while ( (KSTAGE_TEX_KEY_MAX > n) && ('\0' != key[n]) )
    {
        n++;
    }
    return n;
}

/**
 * @brief Whether a key names a file rather than an anonymous texture.
 * @param key The key, possibly NULL.
 * @return true for a non-empty key.
 */
static bool key_named(const char *key)
{
    return (NULL != key) && ('\0' != key[0]);
}

/**
 * @brief An id for a slot in its current generation.
 * @param t  The table.
 * @param at The slot's place.
 * @return The id.
 */
static uint32_t tex_id_of(const kstage_tex_table_t *t, uint32_t at)
{
    return (t->slot[at].gen << TEX_ID_SHIFT) | (at + 1U);
}

void kstage_tex_init(kstage_tex_table_t *t)
{
    if ( NULL != t )
    {
        (void)memset(t, 0, sizeof(*t));
        for ( uint32_t i = 0U; i < KSTAGE_TEX_MAX; i++ )
        {
            t->free_q[i] = (uint8_t)i;
        }
    }
}

uint32_t kstage_tex_find(const kstage_tex_table_t *t, const char *key)
{
    uint32_t id = KSTAGE_TEX_NONE;

    if ( (NULL != t) && key_named(key) && (KSTAGE_TEX_KEY_MAX > key_len(key)) )
    {
        for ( uint32_t i = 0U; (KSTAGE_TEX_NONE == id) && (i < KSTAGE_TEX_MAX); i++ )
        {
            const kstage_tex_t *const s = &t->slot[i];

            if ( (0U != s->refs) && (0 == strcmp(s->key, key)) )
            {
                id = tex_id_of(t, i);
            }
        }
    }
    return id;
}

/**
 * @brief Whether a texture's arguments can make one.
 * @param t      The table.
 * @param key    The key, possibly NULL.
 * @param pixels The block.
 * @param w      Width.
 * @param h      Height.
 * @param fmt    The layout.
 * @param id     Where the id goes.
 * @return true when nothing required is NULL, the sides are in range, the
 *         format is known and the key fits.
 */
static bool add_args_ok(const kstage_tex_table_t *t, const char *key, const void *pixels,
                        uint32_t w, uint32_t h, kstage_fmt_t fmt, const uint32_t *id)
{
    bool ok = (NULL != t) && (NULL != pixels) && (NULL != id);

    ok = ok && (0U != w) && (0U != h) && (KSTAGE_TEX_SIDE_MAX >= w) && (KSTAGE_TEX_SIDE_MAX >= h);
    ok = ok && ((uint32_t)fmt < (uint32_t)KSTAGE_FMT_COUNT);
    if ( ok && (NULL != key) )
    {
        ok = KSTAGE_TEX_KEY_MAX > key_len(key);
    }
    return ok;
}

/**
 * @brief Take the free slot freed longest ago.
 * @param t The table.
 * @return Its place, or KSTAGE_TEX_MAX when the table is full.
 */
static uint32_t tex_slot_take(kstage_tex_table_t *t)
{
    uint32_t at = KSTAGE_TEX_MAX;

    if ( KSTAGE_TEX_MAX > t->held )
    {
        at           = t->free_q[t->free_head];
        t->free_head = (t->free_head + 1U) % KSTAGE_TEX_MAX;
        t->held++;
    }
    return at;
}

/**
 * @brief Put a slot at the end of the free queue.
 * @param t  The table.
 * @param at The slot's place, just freed.
 */
static void tex_slot_give(kstage_tex_table_t *t, uint32_t at)
{
    /* The free slots sit after the held count's worth of taken ones. */
    t->free_q[(t->free_head + (KSTAGE_TEX_MAX - t->held)) % KSTAGE_TEX_MAX] = (uint8_t)at;
    t->held--;
}

kode_status_t kstage_tex_add(kstage_tex_table_t *t, const char *key, void *pixels, uint32_t w,
                             uint32_t h, kstage_fmt_t fmt, uint32_t *id)
{
    kode_status_t st = KODE_OK;
    uint32_t      at = KSTAGE_TEX_MAX;

    if ( NULL != id )
    {
        *id = KSTAGE_TEX_NONE;
    }
    if ( !add_args_ok(t, key, pixels, w, h, fmt, id) )
    {
        st = KODE_DENIED;
    }
    else if ( KSTAGE_TEX_NONE != kstage_tex_find(t, key) )
    {
        st = KODE_EXISTS;
    }
    else
    {
        at = tex_slot_take(t);
        if ( KSTAGE_TEX_MAX == at )
        {
            st = KODE_NO_RESOURCES;
        }
    }

    if ( KODE_OK == st )
    {
        kstage_tex_t *const s   = &t->slot[at];
        uint32_t const      gen = s->gen;

        (void)memset(s, 0, sizeof(*s));
        if ( key_named(key) )
        {
            (void)memcpy(s->key, key, (size_t)key_len(key) + 1U);
        }
        s->pixels = pixels;
        s->w      = w;
        s->h      = h;
        s->fmt    = fmt;
        s->refs   = 1U;
        s->gen    = gen;
        *id       = tex_id_of(t, at);
    }
    else
    {
        khal_free(pixels);
    }
    return st;
}

kode_status_t kstage_tex_ref(kstage_tex_table_t *t, uint32_t id)
{
    kode_status_t  st = KODE_DENIED;
    uint32_t const at = slot_of(t, id);

    if ( (KSTAGE_TEX_MAX != at) && (UINT32_MAX != t->slot[at].refs) )
    {
        t->slot[at].refs++;
        st = KODE_OK;
    }
    return st;
}

void kstage_tex_unref(kstage_tex_table_t *t, uint32_t id)
{
    uint32_t const at = slot_of(t, id);

    if ( KSTAGE_TEX_MAX != at )
    {
        kstage_tex_t *const s = &t->slot[at];

        s->refs--;
        if ( 0U == s->refs )
        {
            uint32_t gen = 0U;

            if ( TEX_GEN_MAX != s->gen )
            {
                gen = s->gen + 1U;
            }
            khal_free(s->pixels);
            (void)memset(s, 0, sizeof(*s));
            s->gen = gen;
            tex_slot_give(t, at);
        }
    }
}

const kstage_tex_t *kstage_tex_get(const kstage_tex_table_t *t, uint32_t id)
{
    const kstage_tex_t *tex = NULL;
    uint32_t const      at  = slot_of(t, id);

    if ( KSTAGE_TEX_MAX != at )
    {
        tex = &t->slot[at];
    }
    return tex;
}
