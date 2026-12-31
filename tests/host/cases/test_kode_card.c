/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_card.c
 * @brief kode_screen's system cards: which a line names, where their buttons
 *        are and the coverage of the border and the battery.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "kode_card.h"

/** @brief Blank border mask. */
static uint8_t *ring_new(uint32_t permille)
{
    uint8_t *a8 = (uint8_t *)calloc(KODE_CARD_RING_W * KODE_CARD_RING_H, 1U);

    TEST_ASSERT_NOT_NULL(a8);
    kode_card_ring(a8, permille);
    return a8;
}

/** @brief The coverage at a pixel of the border's mask. */
static uint8_t ring_at(const uint8_t *a8, uint32_t x, uint32_t y)
{
    return a8[(y * KODE_CARD_RING_W) + x];
}

TEST_CASE("a line names its card; any other, the failure with OK", "[kode_card]")
{
    TEST_ASSERT_EQUAL_STRING("Set the compass", kode_card_of(KODE_CARD_ASK)->title);
    TEST_ASSERT_EQUAL_STRING("Metal nearby", kode_card_of(KODE_CARD_METAL)->title);
    TEST_ASSERT_EQUAL_STRING("Retry", kode_card_of(KODE_CARD_MORE)->right);
    TEST_ASSERT_EQUAL_STRING("Retry", kode_card_of(KODE_CARD_AWAY)->right);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_buttons(kode_card_of(KODE_CARD_READY)));
    TEST_ASSERT_EQUAL_STRING("OK", kode_card_of(KODE_CARD_FAILED)->left);
    TEST_ASSERT_NULL(kode_card_of("anything")->line);
    TEST_ASSERT_NULL(kode_card_of(NULL)->line);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_buttons(NULL));
}

TEST_CASE("BOT leaves a card; TOP takes what it offers", "[kode_card]")
{
    /* The sweep's lone button is a way out: BOT's alone. */
    TEST_ASSERT_FALSE(kode_card_ok(kode_card_of(KODE_CARD_ASK)));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_card_key(kode_card_of(KODE_CARD_ASK), false));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_key(kode_card_of(KODE_CARD_ASK), true));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_card_key(kode_card_of(KODE_CARD_MORE), false));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_RIGHT, kode_card_key(kode_card_of(KODE_CARD_MORE), true));
    TEST_ASSERT_TRUE(kode_card_ok(kode_card_of(KODE_CARD_FAILED)));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_card_key(kode_card_of(KODE_CARD_FAILED), false));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_card_key(kode_card_of(KODE_CARD_FAILED), true));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_key(kode_card_of(KODE_CARD_READY), false));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_key(kode_card_of(KODE_CARD_READY), true));
    TEST_ASSERT_FALSE(kode_card_ok(NULL));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_key(NULL, false));
}

TEST_CASE("a point is on a button or on none", "[kode_card]")
{
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_card_hit(1U, 117, 340));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_card_hit(1U, 291, 411));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_hit(1U, 116, 376));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_hit(1U, 205, 339));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_hit(1U, 205, 412));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_LEFT, kode_card_hit(2U, 24, 376));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_hit(2U, 205, 376));
    TEST_ASSERT_EQUAL_UINT32(KODE_CARD_RIGHT, kode_card_hit(2U, 385, 376));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_card_hit(0U, 205, 376));
}

TEST_CASE("the border fills from the middle of the top, clockwise", "[kode_card]")
{
    uint8_t *a8 = ring_new(250U);

    TEST_ASSERT_EQUAL_UINT8(255U, ring_at(a8, 210U, 12U));   /* just right of the start    */
    TEST_ASSERT_EQUAL_UINT8(0U, ring_at(a8, 170U, 12U));     /* just left of it            */
    TEST_ASSERT_EQUAL_UINT8(255U, ring_at(a8, 398U, 180U));  /* down the right side        */
    TEST_ASSERT_EQUAL_UINT8(0U, ring_at(a8, 398U, 320U));
    TEST_ASSERT_EQUAL_UINT8(0U, ring_at(a8, 12U, 251U));     /* the left side: not yet     */
    TEST_ASSERT_EQUAL_UINT8(0U, ring_at(a8, 205U, 251U));    /* never the middle           */
    free(a8);

    a8 = ring_new(KODE_CARD_RING_FULL);
    TEST_ASSERT_EQUAL_UINT8(255U, ring_at(a8, 12U, 251U));
    TEST_ASSERT_EQUAL_UINT8(255U, ring_at(a8, 397U, 251U));
    TEST_ASSERT_EQUAL_UINT8(255U, ring_at(a8, 205U, 489U));
    TEST_ASSERT_EQUAL_UINT8(255U, ring_at(a8, 170U, 12U));
    TEST_ASSERT_EQUAL_UINT8(0U, ring_at(a8, 0U, 0U));        /* outside the glass's corner */
    TEST_ASSERT_EQUAL_UINT8(0U, ring_at(a8, 30U, 251U));     /* inside the border          */
    free(a8);

    a8 = ring_new(0U);
    TEST_ASSERT_EQUAL_UINT8(0U, ring_at(a8, 205U, 12U));
    free(a8);
}

TEST_CASE("the battery is a wall, a terminal and a sliver of charge", "[kode_card]")
{
    uint8_t a8[KODE_CARD_BATTERY_W * KODE_CARD_BATTERY_H] = { 0U };

    kode_card_battery(a8);
    TEST_ASSERT_EQUAL_UINT8(255U, a8[(40U * KODE_CARD_BATTERY_W) + 3U]);   /* wall     */
    TEST_ASSERT_EQUAL_UINT8(0U, a8[(40U * KODE_CARD_BATTERY_W) + 10U]);    /* gap      */
    TEST_ASSERT_EQUAL_UINT8(255U, a8[(40U * KODE_CARD_BATTERY_W) + 18U]);  /* charge   */
    TEST_ASSERT_EQUAL_UINT8(0U, a8[(40U * KODE_CARD_BATTERY_W) + 70U]);    /* empty    */
    TEST_ASSERT_EQUAL_UINT8(255U, a8[(40U * KODE_CARD_BATTERY_W) + 149U]); /* terminal */
}
