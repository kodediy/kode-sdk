/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_tex.c
 * @brief The stage's texture table: one picture per file, freed with its last user.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "khal_system.h"
#include "kstage_tex.h"

#define TEX_W      4U  /**< A small texture's width.  */
#define TEX_H      3U  /**< A small texture's height. */
#define TEX_ALIGN  4U  /**< Alignment asked of the fake PSRAM. */

/** @brief The table, off the stack: it is several kilobytes. */
static kstage_tex_table_t s_table;

/** @brief A block of PSRAM as a decoded picture would be. */
static void *block(void)
{
    return khal_alloc_psram(TEX_ALIGN, (size_t)TEX_W * TEX_H * KSTAGE_BGRA_BYTES);
}

/** @brief An empty table and a fresh count of PSRAM blocks. */
static void table_fresh(void)
{
    kstage_tex_init(&s_table);
    fake_psram_reset();
}

TEST_CASE("one file shown by two nodes is one texture with two references", "[kstage_tex]")
{
    uint32_t id = KSTAGE_TEX_NONE;

    table_fresh();
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, "/sd/ship.png"));

    void *const px = block();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, "/sd/ship.png", px, TEX_W, TEX_H,
                                              KSTAGE_FMT_BGRA8888, &id));
    TEST_ASSERT_NOT_EQUAL(KSTAGE_TEX_NONE, id);

    /* The second node finds the first one's texture and takes a reference. */
    const uint32_t again = kstage_tex_find(&s_table, "/sd/ship.png");
    TEST_ASSERT_EQUAL_UINT32(id, again);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(&s_table, again));

    const kstage_tex_t *const t = kstage_tex_get(&s_table, id);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_PTR(px, t->pixels);
    TEST_ASSERT_EQUAL_UINT32(TEX_W, t->w);
    TEST_ASSERT_EQUAL_UINT32(TEX_H, t->h);
    TEST_ASSERT_EQUAL(KSTAGE_FMT_BGRA8888, t->fmt);
    TEST_ASSERT_EQUAL_UINT32(2U, t->refs);

    /* The key is the path as given: another spelling is another file. */
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, "/sd/./ship.png"));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, NULL));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, ""));

    /* A second add under the same key is refused, and its block is taken. */
    uint32_t dup = KSTAGE_TEX_NONE;
    TEST_ASSERT_EQUAL(KODE_EXISTS, kstage_tex_add(&s_table, "/sd/ship.png", block(), TEX_W, TEX_H,
                                                  KSTAGE_FMT_BGRA8888, &dup));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, dup);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());

    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_EQUAL_UINT(2U, fake_psram_free_count());
    TEST_ASSERT_NULL(kstage_tex_get(&s_table, id));
}

TEST_CASE("a texture's pixels are freed with its last reference, once", "[kstage_tex]")
{
    uint32_t id = KSTAGE_TEX_NONE;

    table_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, "a.png", block(), TEX_W, TEX_H,
                                              KSTAGE_FMT_RGB565, &id));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(&s_table, id));

    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_free_count());
    TEST_ASSERT_NOT_NULL(kstage_tex_get(&s_table, id));

    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    TEST_ASSERT_NULL(kstage_tex_get(&s_table, id));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, "a.png"));

    /* A stale id frees nothing more and takes no reference. */
    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_ref(&s_table, id));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_ref(&s_table, KSTAGE_TEX_NONE));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_ref(&s_table, KSTAGE_TEX_MAX + 1U));
    kstage_tex_unref(&s_table, KSTAGE_TEX_NONE);
    kstage_tex_unref(&s_table, KSTAGE_TEX_MAX + 1U);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());

    /* A slot used again under another key answers to a new id, not the old. */
    uint32_t next = KSTAGE_TEX_NONE;
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, "b.png", block(), TEX_W, TEX_H,
                                              KSTAGE_FMT_RGB565, &next));
    TEST_ASSERT_NOT_EQUAL(id, next);
    TEST_ASSERT_NULL(kstage_tex_get(&s_table, id));
    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_NOT_NULL(kstage_tex_get(&s_table, next));
    kstage_tex_unref(&s_table, next);
    TEST_ASSERT_EQUAL_UINT(2U, fake_psram_free_count());
}

TEST_CASE("a freed slot is taken again only after every slot freed before it", "[kstage_tex]")
{
    const kstage_tex_t *seen[KSTAGE_TEX_MAX];
    uint32_t            first = KSTAGE_TEX_NONE;
    uint32_t            id    = KSTAGE_TEX_NONE;

    table_fresh();
    /* A label's mask freed and made again, over and over: each time another slot. */
    for ( uint32_t i = 0U; i < KSTAGE_TEX_MAX; i++ )
    {
        TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, NULL, block(), TEX_W, TEX_H, KSTAGE_FMT_A8, &id));
        seen[i] = kstage_tex_get(&s_table, id);
        TEST_ASSERT_NOT_NULL(seen[i]);
        for ( uint32_t j = 0U; j < i; j++ )
        {
            TEST_ASSERT_NOT_EQUAL(seen[j], seen[i]);
        }
        if ( 0U == i )
        {
            first = id;
        }
        kstage_tex_unref(&s_table, id);
    }

    /* Every slot has had its turn: the first comes round again, under a new id. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, NULL, block(), TEX_W, TEX_H, KSTAGE_FMT_A8, &id));
    TEST_ASSERT_EQUAL_PTR(seen[0], kstage_tex_get(&s_table, id));
    TEST_ASSERT_NOT_EQUAL(first, id);
    TEST_ASSERT_NULL(kstage_tex_get(&s_table, first));
    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_EQUAL_UINT(KSTAGE_TEX_MAX + 1U, fake_psram_free_count());
}

TEST_CASE("a full table refuses a texture and frees its pixels", "[kstage_tex]")
{
    uint32_t ids[KSTAGE_TEX_MAX];
    char     key[KSTAGE_TEX_KEY_MAX];
    uint32_t id = KSTAGE_TEX_NONE;

    table_fresh();
    for ( uint32_t i = 0U; i < KSTAGE_TEX_MAX; i++ )
    {
        (void)snprintf(key, sizeof(key), "t%u.png", (unsigned)i);
        TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, key, block(), TEX_W, TEX_H,
                                                  KSTAGE_FMT_A8, &ids[i]));
    }
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kstage_tex_add(&s_table, "one-more.png", block(), TEX_W,
                                                        TEX_H, KSTAGE_FMT_A8, &id));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, id);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kstage_tex_add(&s_table, NULL, block(), TEX_W, TEX_H,
                                                        KSTAGE_FMT_A8, &id));
    TEST_ASSERT_EQUAL_UINT(2U, fake_psram_free_count());

    /* One goes, one fits. */
    kstage_tex_unref(&s_table, ids[0]);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, "one-more.png", block(), TEX_W, TEX_H,
                                              KSTAGE_FMT_A8, &ids[0]));
    for ( uint32_t i = 0U; i < KSTAGE_TEX_MAX; i++ )
    {
        kstage_tex_unref(&s_table, ids[i]);
    }
    TEST_ASSERT_EQUAL_UINT(KSTAGE_TEX_MAX + 3U, fake_psram_free_count());
}

TEST_CASE("a key too long, or a picture that cannot be one, is refused", "[kstage_tex]")
{
    char     key[KSTAGE_TEX_KEY_MAX + 1U];
    uint32_t id = KSTAGE_TEX_NONE;

    table_fresh();
    (void)memset(key, 'k', sizeof(key));
    key[KSTAGE_TEX_KEY_MAX] = '\0';
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(&s_table, key, block(), TEX_W, TEX_H,
                                                  KSTAGE_FMT_RGB565, &id));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, id);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, key));

    /* One byte shorter fits: the terminator takes the last. */
    key[KSTAGE_TEX_KEY_MAX - 1U] = '\0';
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, key, block(), TEX_W, TEX_H,
                                              KSTAGE_FMT_RGB565, &id));
    TEST_ASSERT_EQUAL_UINT32(id, kstage_tex_find(&s_table, key));
    kstage_tex_unref(&s_table, id);

    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(&s_table, "z.png", block(), 0U, TEX_H,
                                                  KSTAGE_FMT_RGB565, &id));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(&s_table, "z.png", block(), TEX_W, 0U,
                                                  KSTAGE_FMT_RGB565, &id));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(&s_table, "z.png", block(),
                                                  KSTAGE_TEX_SIDE_MAX + 1U, TEX_H,
                                                  KSTAGE_FMT_RGB565, &id));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(&s_table, "z.png", block(), TEX_W, TEX_H,
                                                  (kstage_fmt_t)KSTAGE_FMT_COUNT, &id));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(&s_table, "z.png", NULL, TEX_W, TEX_H,
                                                  KSTAGE_FMT_RGB565, &id));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(&s_table, "z.png", block(), TEX_W, TEX_H,
                                                  KSTAGE_FMT_RGB565, NULL));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_tex_add(NULL, "z.png", block(), TEX_W, TEX_H,
                                                  KSTAGE_FMT_RGB565, &id));
    /* Every refused block was taken: the long key's, the one that went and six here. */
    TEST_ASSERT_EQUAL_UINT(8U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, "z.png"));
}

TEST_CASE("an anonymous texture is never found, so never shared", "[kstage_tex]")
{
    uint32_t a = KSTAGE_TEX_NONE;
    uint32_t b = KSTAGE_TEX_NONE;

    table_fresh();
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, NULL, block(), TEX_W, TEX_H,
                                              KSTAGE_FMT_A8, &a));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, "", block(), TEX_W, TEX_H,
                                              KSTAGE_FMT_A8, &b));
    TEST_ASSERT_NOT_EQUAL(a, b);
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, ""));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_TEX_NONE, kstage_tex_find(&s_table, NULL));
    TEST_ASSERT_EQUAL_UINT32(1U, kstage_tex_get(&s_table, a)->refs);

    kstage_tex_unref(&s_table, a);
    kstage_tex_unref(&s_table, b);
    TEST_ASSERT_EQUAL_UINT(2U, fake_psram_free_count());
}

/** @brief The longest path the file layer takes, kode.h's KODE_FILE_PATH_MAX, terminator included. */
#define FILE_PATH_MAX 91U

TEST_CASE("a key as long as the longest file path is held and found", "[kstage_tex]")
{
    char     key[FILE_PATH_MAX];
    uint32_t id = KSTAGE_TEX_NONE;

    table_fresh();
    (void)memset(key, 'p', sizeof(key));
    key[0]                  = '/';
    key[FILE_PATH_MAX - 1U] = '\0';
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(&s_table, key, block(), TEX_W, TEX_H,
                                              KSTAGE_FMT_BGRA8888, &id));
    TEST_ASSERT_EQUAL_UINT32(id, kstage_tex_find(&s_table, key));
    kstage_tex_unref(&s_table, id);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
}

TEST_CASE("a decoded picture's red, green, blue, alpha become the stage's order in place", "[kstage_tex]")
{
    /* Red, green, blue and half red, as kode_png_decode() writes them. */
    uint8_t              px[4U * KSTAGE_BGRA_BYTES] = {
        0xFFU, 0x00U, 0x00U, 0xFFU,  0x00U, 0xFFU, 0x00U, 0xFFU,
        0x00U, 0x00U, 0xFFU, 0xFFU,  0xFFU, 0x10U, 0x20U, 0x80U,
    };
    static const uint8_t bgra[4U * KSTAGE_BGRA_BYTES] = {
        0x00U, 0x00U, 0xFFU, 0xFFU,  0x00U, 0xFFU, 0x00U, 0xFFU,
        0xFFU, 0x00U, 0x00U, 0xFFU,  0x20U, 0x10U, 0xFFU, 0x80U,
    };
    uint8_t              tail[KSTAGE_BGRA_BYTES];

    kstage_tex_from_rgba(px, 4U);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(bgra, px, sizeof(bgra));

    /* Only the pixels counted are touched; none and NULL do nothing. */
    (void)memcpy(tail, &px[3U * KSTAGE_BGRA_BYTES], sizeof(tail));
    kstage_tex_from_rgba(px, 3U);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(tail, &px[3U * KSTAGE_BGRA_BYTES], sizeof(tail));
    kstage_tex_from_rgba(px, 0U);
    kstage_tex_from_rgba(NULL, 4U);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(tail, &px[3U * KSTAGE_BGRA_BYTES], sizeof(tail));
}
