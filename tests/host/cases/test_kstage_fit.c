/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kstage_fit.c
 * @brief The fit of a stage on the glass, and a glass pixel brought back to
 *        the stage.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "unity.h"

#include "fakes.h"
#include "kstage_fit.h"
#include "kstage_item.h"
#include "kstage_node.h"

#define EPS        0.001f   /**< How near two floats must be. */
#define GLASS_W    410U     /**< The glass's width. */
#define GLASS_H    502U     /**< The glass's height. */

/** @brief The texture table, off the stack: it is several kilobytes. */
static kstage_tex_table_t s_tex;

TEST_CASE("a stage fits the glass by the largest scale in sixteenths, centred", "[kstage_fit]")
{
    kstage_fit_t f;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W, GLASS_H, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_FIT_ONE, f.scale);
    TEST_ASSERT_EQUAL_INT32(0, f.x);
    TEST_ASSERT_EQUAL_INT32(0, f.y);
    TEST_ASSERT_EQUAL_UINT32(GLASS_W, f.w);
    TEST_ASSERT_EQUAL_UINT32(GLASS_H, f.h);

    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W / 2U, GLASS_H / 2U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(2U * KSTAGE_FIT_ONE, f.scale);
    TEST_ASSERT_EQUAL_INT32(0, f.x);
    TEST_ASSERT_EQUAL_INT32(0, f.y);
    TEST_ASSERT_EQUAL_UINT32(GLASS_W, f.w);
    TEST_ASSERT_EQUAL_UINT32(GLASS_H, f.h);

    /* 100 x 100: 410 * 16 / 100 = 65 sixteenths across, 80 down; 65 wins. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(100U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(65U, f.scale);
    TEST_ASSERT_EQUAL_UINT32(406U, f.w);
    TEST_ASSERT_EQUAL_UINT32(406U, f.h);
    TEST_ASSERT_EQUAL_INT32(2, f.x);
    TEST_ASSERT_EQUAL_INT32(48, f.y);

    /* 137 x 91: 47 sixteenths; 402 x 267 leaves 8 and 235, centred by floor. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(137U, 91U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(47U, f.scale);
    TEST_ASSERT_EQUAL_UINT32(402U, f.w);
    TEST_ASSERT_EQUAL_UINT32(267U, f.h);
    TEST_ASSERT_EQUAL_INT32(4, f.x);
    TEST_ASSERT_EQUAL_INT32(117, f.y);

    /* Larger than the glass, it shrinks. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W * 2U, GLASS_H * 2U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL_UINT32(KSTAGE_FIT_ONE / 2U, f.scale);
    TEST_ASSERT_EQUAL_UINT32(GLASS_W, f.w);

    /* A stage the glass cannot show a sixteenth of, or no size, does not fit. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(200U, 200U, 10U, 10U, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(0U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(100U, 100U, GLASS_W, 0U, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(KSTAGE_SIDE_MAX + 1U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_EQUAL(KODE_DENIED, kstage_fit(100U, 100U, GLASS_W, GLASS_H, NULL));
}

TEST_CASE("a glass point maps to the stage only inside the picture", "[kstage_fit]")
{
    kstage_fit_t f;
    float        x = 0.0f;
    float        y = 0.0f;

    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(GLASS_W, GLASS_H, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 0, 0, &x, &y));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f, x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f, y);
    TEST_ASSERT_FALSE(kstage_to_stage(&f, (int32_t)GLASS_W, 0, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, -1, 0, &x, &y));

    /* 100 x 100 at 65 sixteenths: the picture is (2, 48) 406 x 406. */
    TEST_ASSERT_EQUAL(KODE_OK, kstage_fit(100U, 100U, GLASS_W, GLASS_H, &f));
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 2, 48, &x, &y));
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f * 16.0f / 65.0f, x);
    TEST_ASSERT_FLOAT_WITHIN(EPS, 0.5f * 16.0f / 65.0f, y);
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 407, 453, &x, &y));
    TEST_ASSERT_TRUE(x < 100.0f);
    TEST_ASSERT_TRUE(y < 100.0f);
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 1, 100, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 408, 100, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 200, 47, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 200, 454, &x, &y));
    TEST_ASSERT_FALSE(kstage_to_stage(NULL, 200, 200, &x, &y));

    /* A node at the stage's edge hears no point outside the picture. */
    kstage_tex_init(&s_tex);
    fake_psram_reset();

    kstage_t *const s = kstage_create(100U, 100U);
    uint32_t        n = KSTAGE_NODE_NONE;

    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_add(s, KSTAGE_NODE_RECT, KSTAGE_NODE_NONE, &n));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_pos(s, n, -10.0f, -10.0f));
    TEST_ASSERT_EQUAL(KODE_OK, kstage_node_set_size(s, n, 20.0f, 20.0f));
    TEST_ASSERT_TRUE(kstage_to_stage(&f, 2, 48, &x, &y));
    TEST_ASSERT_EQUAL_UINT32(n, kstage_hit(s, &s_tex, x, y));
    TEST_ASSERT_FALSE(kstage_to_stage(&f, 1, 47, &x, &y));
    kstage_delete(s, &s_tex);
}
