/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_glass.c
 * @brief The glass's decisions: when it draws, the park and the repaint, the
 *        lost frame, the back-off, the owed flip, a frame's parts and its build.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kdrv_compose_frame.h"
#include "khal_system.h"
#include "kode_glass.h"
#include "kode_stage.h"

#define GLASS_W  410U       /**< The glass's width. */
#define GLASS_H  502U       /**< The glass's height. */
#define US_PER_MS 1000U     /**< Microseconds in a millisecond. */
#define RETRY_US (KODE_GLASS_RETRY_MS * US_PER_MS) /**< The back-off, us. */
#define T0       5000U      /**< A time, us. */
#define T_WRAP   0xFFFFFF00U /**< A time a back-off from crosses the clock's wrap. */
#define GREY     0x808080UL /**< 0xRRGGBB. */

/** @brief The glass under test. */
static kode_glass_t s_glass;

/** @brief A glass zeroed and open on a panel with both framebuffers. */
static kode_glass_t *glass_open(void)
{
    (void)memset(&s_glass, 0, sizeof(s_glass));
    fake_psram_reset();
    TEST_ASSERT_FALSE(kode_glass_offer(&s_glass, true, true, true));
    return &s_glass;
}

/** @brief A frame block from the fake PSRAM, as the glass takes it. */
static kdrv_compose_frame_t *frame_block(void)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a frame */
    kdrv_compose_frame_t *const f = (kdrv_compose_frame_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN,
                                                                             sizeof(kdrv_compose_frame_t));

    TEST_ASSERT_NOT_NULL(f);
    return f;
}

TEST_CASE("no back framebuffer, or no front one: nothing is drawn", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();

    TEST_ASSERT_TRUE(kode_glass_can_draw(g));

    /* No back framebuffer: said once, and nothing drawn. */
    TEST_ASSERT_TRUE(kode_glass_offer(g, true, false, true));
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));
    /* No front one: nothing drawn, and not said again. */
    TEST_ASSERT_FALSE(kode_glass_offer(g, true, true, false));
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));
    /* Both: it draws. */
    TEST_ASSERT_FALSE(kode_glass_offer(g, true, true, true));
    TEST_ASSERT_TRUE(kode_glass_can_draw(g));
    /* No panel at all: nothing drawn. */
    TEST_ASSERT_FALSE(kode_glass_offer(g, false, true, true));
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));

    /* A glass that never drew says no panel once. */
    (void)memset(&s_glass, 0, sizeof(s_glass));
    TEST_ASSERT_TRUE(kode_glass_offer(&s_glass, false, false, false));
    TEST_ASSERT_FALSE(kode_glass_offer(&s_glass, false, false, false));
    TEST_ASSERT_FALSE(kode_glass_can_draw(&s_glass));
}

TEST_CASE("parked: nothing is drawn; repaint draws again", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();
    kode_stages_t *const e = kode_stages_create();
    kode_stage_t *const  s = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_part_t    parts[KODE_STAGE_FRAME_PARTS];
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    uint32_t const       n   = kode_glass_parts(s, NULL, NULL, parts);

    TEST_ASSERT_NOT_NULL(s);
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, GREY));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, parts, n, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, parts, n, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);

    kode_glass_park(g);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));

    /* The repaint draws again, and the next frame whole though nothing changed. */
    kode_glass_repaint(g);
    TEST_ASSERT_TRUE(kode_glass_can_draw(g));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, parts, n, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_TO_BACK, g->fr->to);
    TEST_ASSERT_TRUE(g->fr->flip);
    kode_glass_after(g, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, parts, n, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);

    khal_free(g->fr);
    kode_stage_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("IO_ERROR latches lost: can_draw is false for good and the frame block is not freed",
          "[kode_glass]")
{
    kode_glass_t *const g = glass_open();
    kode_stage_why_t    why = KODE_STAGE_WHY_ARGS;
    kode_stage_part_t   parts[KODE_STAGE_FRAME_PARTS];

    g->fr = frame_block();
    kode_glass_after(g, KODE_IO_ERROR, true, T0);
    TEST_ASSERT_TRUE(g->lost);
    TEST_ASSERT_NULL(g->fr);
    TEST_ASSERT_FALSE(g->posted);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count() - fake_psram_free_count());

    /* Nothing brings it back this boot: not a repaint, not a new announcement. */
    kode_glass_repaint(g);
    (void)kode_glass_offer(g, true, true, true);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));
    kode_glass_after(g, KODE_OK, false, T0);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));

    /* And no block is lent again: a build finds none. */
    (void)memset(parts, 0, sizeof(parts));
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_glass_build(g, parts, 1U, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_MEMORY, why);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count() - fake_psram_free_count());
}

TEST_CASE("a display timeout backs off one second, a stage refusal does not", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();
    kode_stage_why_t    why = KODE_STAGE_WHY_NONE;
    kode_stage_part_t   parts[KODE_STAGE_FRAME_PARTS];

    TEST_ASSERT_FALSE(kode_glass_waits(g, T0));
    kode_glass_after(g, KODE_TIMEOUT, false, T0);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0));
    TEST_ASSERT_TRUE(kode_glass_waits(g, (T0 + RETRY_US) - 1U));
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + RETRY_US));
    TEST_ASSERT_FALSE(g->held);
    /* The glass may draw all the while: the back-off is the caller's to read. */
    TEST_ASSERT_TRUE(kode_glass_can_draw(g));
    TEST_ASSERT_TRUE(g->whole);

    /* Across the clock's wrap. */
    kode_glass_after(g, KODE_DENIED, false, T_WRAP);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T_WRAP + (RETRY_US / 2U)));
    TEST_ASSERT_FALSE(kode_glass_waits(g, T_WRAP + RETRY_US));

    /* No PSRAM for the frame block, and an accelerator that refused a pass, back off too. */
    kode_glass_after(g, KODE_NO_RESOURCES, false, T0);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0));
    kode_glass_after(g, KODE_ERROR, false, T0 + RETRY_US);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0 + RETRY_US));
    /* A frame shown ends a back-off. */
    kode_glass_after(g, KODE_OK, false, T0 + RETRY_US);
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + RETRY_US));

    /* The stage's own refusal is said by the caller and tried at the next frame. */
    g->fr = frame_block();
    (void)memset(parts, 0, sizeof(parts));
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_glass_build(g, parts, 1U, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    TEST_ASSERT_FALSE(g->held);
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + RETRY_US));
    TEST_ASSERT_TRUE(kode_glass_can_draw(g));
    khal_free(g->fr);
}

TEST_CASE("an owed flip sets posted", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();

    kode_glass_after(g, KODE_OK, false, T0);
    TEST_ASSERT_FALSE(g->posted);
    kode_glass_after(g, KODE_OK, true, T0);
    TEST_ASSERT_TRUE(g->posted);

    /* A refused frame that still owes a flip owes it too. */
    g->posted = false;
    kode_glass_after(g, KODE_TIMEOUT, true, T0);
    TEST_ASSERT_TRUE(g->posted);
}

TEST_CASE("parts: app, widgets and system in order; the compass page leaves the widgets out; "
          "no system stage, two parts", "[kode_glass]")
{
    kode_stages_t *const e = kode_stages_create();
    kode_stage_t *const  a = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  w = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  s = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_part_t    parts[KODE_STAGE_FRAME_PARTS];

    TEST_ASSERT_NOT_NULL(s);

    TEST_ASSERT_EQUAL_UINT32(3U, kode_glass_parts(a, w, s, parts));
    TEST_ASSERT_EQUAL_PTR(a, parts[0].stage);
    TEST_ASSERT_EQUAL_PTR(w, parts[1].stage);
    TEST_ASSERT_EQUAL_PTR(s, parts[2].stage);
    TEST_ASSERT_EQUAL_UINT16(KODE_STAGE_APP_PASSES, parts[0].budget);
    TEST_ASSERT_EQUAL_UINT16(KODE_GLASS_OVER_PASSES, parts[1].budget);
    TEST_ASSERT_EQUAL_UINT16(KODE_GLASS_OVER_PASSES, parts[2].budget);

    /* The compass page: the system's stage over the app's. */
    TEST_ASSERT_EQUAL_UINT32(2U, kode_glass_parts(a, NULL, s, parts));
    TEST_ASSERT_EQUAL_PTR(a, parts[0].stage);
    TEST_ASSERT_EQUAL_PTR(s, parts[1].stage);

    /* No system stage. */
    TEST_ASSERT_EQUAL_UINT32(2U, kode_glass_parts(a, w, NULL, parts));
    TEST_ASSERT_EQUAL_PTR(a, parts[0].stage);
    TEST_ASSERT_EQUAL_PTR(w, parts[1].stage);

    TEST_ASSERT_EQUAL_UINT32(1U, kode_glass_parts(a, NULL, NULL, parts));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_glass_parts(NULL, w, s, parts));

    kode_stage_free(s);
    kode_stage_free(w);
    kode_stage_free(a);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("a frame not shown, or another app stage, is built whole", "[kode_glass]")
{
    kode_glass_t *const  g = glass_open();
    kode_stages_t *const e = kode_stages_create();
    kode_stage_t *const  a = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  b = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_part_t    pa[KODE_STAGE_FRAME_PARTS];
    kode_stage_part_t    pb[KODE_STAGE_FRAME_PARTS];
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    uint32_t const       na  = kode_glass_parts(a, NULL, NULL, pa);
    uint32_t const       nb  = kode_glass_parts(b, NULL, NULL, pb);

    TEST_ASSERT_NOT_NULL(b);

    /* No frame block yet: refused for want of memory, nothing built. */
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_glass_build(g, pa, na, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_MEMORY, why);

    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, pa, na, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, pa, na, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);

    /* The display refused the frame: the next one is built whole. */
    kode_glass_after(g, KODE_TIMEOUT, false, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, pa, na, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, KODE_OK, true, T0 + RETRY_US);

    /* Another screen's stage, though built before, is built whole. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, pb, nb, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, KODE_OK, true, T0 + RETRY_US);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, pb, nb, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, pa, na, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);

    khal_free(g->fr);
    kode_stage_free(b);
    kode_stage_free(a);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}
