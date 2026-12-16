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
#include "kode_system_stage.h"
#include "kstage_px.h"
#include "kstage_tex.h"

#define GLASS_W  410U       /**< The glass's width. */
#define GLASS_H  502U       /**< The glass's height. */
#define RETRY_US KODE_GLASS_RETRY_US /**< The back-off, us. */
#define T0       5000U      /**< A time, us. */
#define T_WRAP   0xFFFFFF00U /**< A time a back-off from crosses the clock's wrap. */
#define GREY     0x808080UL /**< 0xRRGGBB. */
#define RGB_BITS 0x00FFFFFFUL /**< A fill colour's 0xRRGGBB bits. */
#define BLACK    0x000000UL /**< 0xRRGGBB. */
#define SMALL    200U       /**< A smaller stage's side. */
#define SIDE     16U        /**< A sprite's side. */
#define TEX_ALIGN 4U        /**< Alignment asked of the fake PSRAM. */
#define SCALED   1.5f       /**< A scale that sends a sprite through the scratch picture. */
#define GRID_ROW 20U        /**< Sprites in a row. */
#define GRID_STEP 20.0f     /**< Pixels between them. */
#define GRID_AT  10.0f      /**< The first one's corner. */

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

/** @brief A BGRA8888 texture of SIDE x SIDE in an engine's table, one reference held. */
static uint32_t texture(kode_stages_t *e)
{
    uint32_t    id = KSTAGE_TEX_NONE;
    void *const px = khal_alloc_psram(TEX_ALIGN, (size_t)SIDE * SIDE * KSTAGE_BGRA_BYTES);

    TEST_ASSERT_NOT_NULL(px);
    (void)memset(px, (int32_t)KSTAGE_OPAQUE, (size_t)SIDE * SIDE * KSTAGE_BGRA_BYTES);
    TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_add(kode_stages_tex(e), NULL, px, SIDE, SIDE, KSTAGE_FMT_BGRA8888, &id));
    return id;
}

/**
 * @brief Sprites of one texture on a grid, each through the scratch picture:
 *        two passes each. The reference held is taken over.
 */
static void sprites_scaled(kode_stages_t *e, kode_stage_t *s, uint32_t count)
{
    uint32_t const id = texture(e);

    for ( uint32_t i = 0U; i < count; i++ )
    {
        uint32_t n = KSTAGE_NODE_NONE;

        if ( 0U != i )
        {
            TEST_ASSERT_EQUAL(KODE_OK, kstage_tex_ref(kode_stages_tex(e), id));
        }
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_add(s, KSTAGE_NODE_SPRITE, KSTAGE_NODE_NONE, &n));
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_pos(s, n, GRID_AT + ((float)(i % GRID_ROW) * GRID_STEP),
                                                      GRID_AT + ((float)(i / GRID_ROW) * GRID_STEP)));
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_texture(s, n, id, 0, 0));
        TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_scale(s, n, SCALED, SCALED));
    }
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

TEST_CASE("the panel up again owes a whole frame; up while up owes nothing", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();

    TEST_ASSERT_TRUE(g->whole);
    g->whole = false;
    TEST_ASSERT_FALSE(kode_glass_offer(g, true, true, true));
    TEST_ASSERT_FALSE(g->whole);
    /* Down: said once, as no panel; nothing is owed. */
    TEST_ASSERT_TRUE(kode_glass_offer(g, false, true, true));
    TEST_ASSERT_FALSE(g->whole);
    TEST_ASSERT_FALSE(kode_glass_offer(g, true, true, true));
    TEST_ASSERT_TRUE(g->whole);
}

TEST_CASE("a notice owed before the panel is up is asked when it comes up, and again after it went down", "[kode_glass]")
{
    (void)memset(&s_glass, 0, sizeof(s_glass));
    fake_psram_reset();
    TEST_ASSERT_FALSE(kode_glass_notice(&s_glass, true));
    TEST_ASSERT_FALSE(kode_glass_offer(&s_glass, true, true, true));
    TEST_ASSERT_TRUE(kode_glass_notice(&s_glass, true));
    TEST_ASSERT_FALSE(kode_glass_notice(&s_glass, false));
    TEST_ASSERT_TRUE(kode_glass_offer(&s_glass, false, true, true));
    TEST_ASSERT_FALSE(kode_glass_notice(&s_glass, true));
    TEST_ASSERT_FALSE(kode_glass_offer(&s_glass, true, true, true));
    TEST_ASSERT_TRUE(kode_glass_notice(&s_glass, true));
}

TEST_CASE("parked: nothing is drawn; repaint draws again", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();
    kode_stages_t *const e = kode_stages_create();
    kode_stage_t *const  s = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(s);
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(s, GREY));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, s, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, s, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);

    kode_glass_park(g);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));
    /* A back-off taken before the park ends with the repaint. */
    kode_glass_after(g, NULL, KODE_TIMEOUT, false, T0);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0));

    /* The repaint draws again, and the next frame whole though nothing changed. */
    kode_glass_repaint(g);
    TEST_ASSERT_TRUE(kode_glass_can_draw(g));
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, s, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_TO_BACK, g->fr->to);
    TEST_ASSERT_TRUE(g->fr->flip);
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, s, NULL, NULL, &why));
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

    g->fr = frame_block();
    kode_glass_after(g, NULL, KODE_IO_ERROR, true, T0);
    TEST_ASSERT_TRUE(g->lost);
    TEST_ASSERT_NULL(g->fr);
    TEST_ASSERT_FALSE(g->posted);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count() - fake_psram_free_count());

    /* Nothing brings it back this boot: not a repaint, not a new announcement. */
    kode_glass_repaint(g);
    (void)kode_glass_offer(g, true, true, true);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));
    kode_glass_after(g, NULL, KODE_OK, false, T0);
    TEST_ASSERT_FALSE(kode_glass_can_draw(g));

    /* And no block is lent again: a build finds none. */
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_glass_build(g, NULL, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_MEMORY, why);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count() - fake_psram_free_count());
}

TEST_CASE("a display timeout backs off one second, a stage refusal does not", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();
    kode_stage_why_t    why = KODE_STAGE_WHY_NONE;

    TEST_ASSERT_FALSE(kode_glass_waits(g, T0));
    kode_glass_after(g, NULL, KODE_TIMEOUT, false, T0);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0));
    TEST_ASSERT_TRUE(kode_glass_waits(g, (T0 + RETRY_US) - 1U));
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + RETRY_US));
    TEST_ASSERT_FALSE(g->held);
    /* The glass may draw all the while: the back-off is the caller's to read. */
    TEST_ASSERT_TRUE(kode_glass_can_draw(g));
    TEST_ASSERT_TRUE(g->whole);

    /* Across the clock's wrap. */
    kode_glass_after(g, NULL, KODE_DENIED, false, T_WRAP);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T_WRAP + (RETRY_US / 2U)));
    TEST_ASSERT_FALSE(kode_glass_waits(g, T_WRAP + RETRY_US));

    /* No PSRAM for the frame block, and an accelerator that refused a pass, back off too. */
    kode_glass_after(g, NULL, KODE_NO_RESOURCES, false, T0);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0));
    kode_glass_after(g, NULL, KODE_ERROR, false, T0 + RETRY_US);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0 + RETRY_US));
    /* A frame shown ends a back-off. */
    kode_glass_after(g, NULL, KODE_OK, false, T0 + RETRY_US);
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + RETRY_US));

    /* The stage's own refusal is said by the caller and tried at the next frame. */
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_glass_build(g, NULL, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_ARGS, why);
    TEST_ASSERT_FALSE(g->held);
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + RETRY_US));
    TEST_ASSERT_TRUE(kode_glass_can_draw(g));
    khal_free(g->fr);
}

TEST_CASE("a build refusal backs off a second, and a change to the screen lifts it", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();

    kode_glass_refused(g, T0);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0));
    TEST_ASSERT_TRUE(g->whole);
    /* An unchanged stage is tried once a second. */
    TEST_ASSERT_TRUE(kode_glass_waits(g, (T0 + RETRY_US) - 1U));
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + RETRY_US));
    TEST_ASSERT_FALSE(g->refused);

    /* A change lifts it at once: the app that took the excess away is drawn at the next refresh. */
    kode_glass_refused(g, T_WRAP);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T_WRAP + 1U));
    kode_glass_changed(g);
    TEST_ASSERT_FALSE(kode_glass_waits(g, T_WRAP + 1U));
    TEST_ASSERT_FALSE(g->refused);
}

TEST_CASE("a change to the screen leaves a refused display's back-off", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();

    kode_glass_after(g, NULL, KODE_TIMEOUT, false, T0);
    kode_glass_changed(g);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0 + 1U));
    /* A display's answer after a build refusal makes the back-off the display's. */
    kode_glass_refused(g, T0);
    kode_glass_after(g, NULL, KODE_TIMEOUT, false, T0);
    kode_glass_changed(g);
    TEST_ASSERT_TRUE(kode_glass_waits(g, T0 + 1U));
    /* The panel's repaint lets both go. */
    kode_glass_repaint(g);
    TEST_ASSERT_FALSE(kode_glass_waits(g, T0 + 1U));
}

TEST_CASE("one time is before another as the clock wraps", "[kode_glass]")
{
    TEST_ASSERT_TRUE(kode_time_before(T0, T0 + 1U));
    TEST_ASSERT_FALSE(kode_time_before(T0, T0));
    TEST_ASSERT_FALSE(kode_time_before(T0 + 1U, T0));
    TEST_ASSERT_TRUE(kode_time_before(T_WRAP, T_WRAP + RETRY_US));
    TEST_ASSERT_TRUE(kode_time_before(T0, (T0 + KODE_TIME_HALF) - 1U));
    TEST_ASSERT_FALSE(kode_time_before(T0, T0 + KODE_TIME_HALF));
}

TEST_CASE("an owed flip sets posted", "[kode_glass]")
{
    kode_glass_t *const g = glass_open();

    kode_glass_after(g, NULL, KODE_OK, false, T0);
    TEST_ASSERT_FALSE(g->posted);
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_TRUE(g->posted);

    /* A refused frame that still owes a flip owes it too. */
    g->posted = false;
    kode_glass_after(g, NULL, KODE_TIMEOUT, true, T0);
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
    TEST_ASSERT_EQUAL_UINT16(KODE_GLASS_WIDGET_PASSES, parts[1].budget);
    TEST_ASSERT_EQUAL_UINT16(KODE_GLASS_SYSTEM_PASSES, parts[2].budget);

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
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(b);

    /* No frame block yet: refused for want of memory, nothing built. */
    TEST_ASSERT_EQUAL(KODE_NO_RESOURCES, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_MEMORY, why);

    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);

    /* The display refused the frame: the next one is built whole. */
    kode_glass_after(g, NULL, KODE_TIMEOUT, false, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, NULL, KODE_OK, true, T0 + RETRY_US);

    /* Another screen's stage, though built before, is built whole. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, b, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, NULL, KODE_OK, true, T0 + RETRY_US);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, b, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);

    khal_free(g->fr);
    kode_stage_free(b);
    kode_stage_free(a);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a lost frame abandons the pictures passes write; freeing the engine frees the rest",
          "[kode_glass]")
{
    kode_glass_t *const  g = glass_open();
    kode_stages_t *const e = kode_stages_create();
    kode_stage_t *const  s = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    unsigned             held = 0U;

    TEST_ASSERT_NOT_NULL(s);
    /* A smaller stage draws into the stage's picture; a scaled sprite through the scratch one. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_size(s, SMALL, SMALL));
    sprites_scaled(e, s, 1U);
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, s, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT8(2U, g->fr->scratches);

    kode_glass_after(g, s, KODE_IO_ERROR, true, T0);
    TEST_ASSERT_TRUE(g->lost);
    kode_stage_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    held = fake_psram_alloc_count() - fake_psram_free_count();
    /* The frame block, the stage's picture and the scratch picture, and nothing else. */
    TEST_ASSERT_EQUAL_UINT(3U, held);
}

TEST_CASE("without a lost frame, freeing the engine frees the pictures passes write", "[kode_glass]")
{
    kode_glass_t *const  g = glass_open();
    kode_stages_t *const e = kode_stages_create();
    kode_stage_t *const  s = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_size(s, SMALL, SMALL));
    sprites_scaled(e, s, 1U);
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, s, NULL, NULL, &why));
    kode_glass_after(g, s, KODE_TIMEOUT, true, T0);
    kode_stage_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    khal_free(g->fr);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("widgets past their budget do not keep the system's part off the glass", "[kode_glass]")
{
    kode_glass_t *const  g   = glass_open();
    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  a   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  w   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  sys = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(sys);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(a, GREY));
    /* Every node a stage holds, two passes each: past the widgets' budget. */
    sprites_scaled(e, w, KSTAGE_NODES_MAX);
    TEST_ASSERT_TRUE((2U * KSTAGE_NODES_MAX) > KODE_GLASS_WIDGET_PASSES);
    sprites_scaled(e, sys, 1U);
    g->fr = frame_block();

    /* With no system stage the frame is refused, as the builder refuses it. */
    TEST_ASSERT_EQUAL(KODE_DENIED, kode_glass_build(g, a, w, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_PASSES, why);
    TEST_ASSERT_FALSE(g->shed);

    /* With one, the frame goes without the widgets: the app's background, then the system's sprite. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, w, sys, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_TRUE(g->shed);
    TEST_ASSERT_EQUAL_UINT16(3U, g->fr->count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_COPY, g->fr->pass[1].kind);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_BLEND, g->fr->pass[2].kind);

    /* Nothing changed since: the frame still goes without the widgets. */
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, w, sys, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_SAME, why);
    TEST_ASSERT_TRUE(g->shed);

    khal_free(g->fr);
    kode_stage_free(sys);
    kode_stage_free(w);
    kode_stage_free(a);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a frame is owed while a stage changed, or the stages offered are others", "[kode_glass]")
{
    kode_glass_t *const  g   = glass_open();
    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  a   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  w   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  sys = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(sys);
    TEST_ASSERT_FALSE(kode_glass_owed(g, NULL, w, sys));
    TEST_ASSERT_TRUE(kode_glass_owed(g, a, w, NULL));
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, w, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_FALSE(kode_glass_owed(g, a, w, NULL));

    /* A system stage raised, or the widgets left out: owed, and built whole. */
    TEST_ASSERT_TRUE(kode_glass_owed(g, a, w, sys));
    TEST_ASSERT_TRUE(kode_glass_owed(g, a, NULL, NULL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_FALSE(kode_glass_owed(g, a, NULL, NULL));

    /* A change to one of them. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_stage_set_bg_rgb(a, GREY));
    TEST_ASSERT_TRUE(kode_glass_owed(g, a, NULL, NULL));

    khal_free(g->fr);
    kode_stage_free(sys);
    kode_stage_free(w);
    kode_stage_free(a);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a stage forgotten is framed by none: the next frame of its place is drawn whole", "[kode_glass]")
{
    kode_glass_t *const  g   = glass_open();
    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  a   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  w   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(w);
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, w, NULL, &why));
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_EQUAL_PTR(a, g->framed);
    TEST_ASSERT_EQUAL_PTR(w, g->framed_widgets);

    kode_glass_forget(g, w);
    TEST_ASSERT_NULL(g->framed_widgets);
    TEST_ASSERT_EQUAL_PTR(a, g->framed);
    TEST_ASSERT_TRUE(kode_glass_owed(g, a, w, NULL));
    kode_glass_forget(g, a);
    TEST_ASSERT_NULL(g->framed);
    kode_glass_forget(g, NULL);

    khal_free(g->fr);
    kode_stage_free(w);
    kode_stage_free(a);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a part forgotten and offered no more is owed, and the next frame is drawn whole", "[kode_glass]")
{
    kode_glass_t *const  g   = glass_open();
    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  a   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  w   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_t *const  sys = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(sys);
    g->fr = frame_block();

    /* The system's part: framed, forgotten, then offered no more. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, sys, &why));
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_FALSE(kode_glass_owed(g, a, NULL, sys));
    kode_glass_forget(g, sys);
    TEST_ASSERT_TRUE(g->whole);
    TEST_ASSERT_TRUE(kode_glass_owed(g, a, NULL, NULL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_FALSE(g->whole);
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_FALSE(kode_glass_owed(g, a, NULL, NULL));

    /* The widgets' part, the same. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, w, NULL, &why));
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    TEST_ASSERT_FALSE(kode_glass_owed(g, a, w, NULL));
    kode_glass_forget(g, w);
    TEST_ASSERT_TRUE(kode_glass_owed(g, a, NULL, NULL));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, a, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);

    /* A stage framed by none: nothing to forget, nothing owed. */
    kode_glass_after(g, NULL, KODE_OK, true, T0);
    kode_glass_forget(g, w);
    TEST_ASSERT_FALSE(g->whole);

    khal_free(g->fr);
    kode_stage_free(sys);
    kode_stage_free(w);
    kode_stage_free(a);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("with no screen, the notice is framed alone over a black stage of the glass", "[kode_glass]")
{
    kode_glass_t *const  g     = glass_open();
    kode_stages_t *const e     = kode_stages_create();
    kode_stage_t *const  black = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_system_t *const sys   = kode_system_create(e);
    kode_stage_why_t     why   = KODE_STAGE_WHY_ARGS;

    TEST_ASSERT_NOT_NULL(black);
    TEST_ASSERT_NOT_NULL(sys);
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(sys, true));
    g->fr = frame_block();

    /* No widgets: the black stage's one fill, then the notice's passes. */
    TEST_ASSERT_TRUE(kode_glass_owed(g, black, NULL, kode_system_stage(sys)));
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, black, NULL, kode_system_stage(sys), &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT16(1U + KODE_SYSTEM_NOTICE_PASSES, g->fr->count);
    TEST_ASSERT_EQUAL_UINT8(KDRV_COMPOSE_PASS_FILL, g->fr->pass[0].kind);
    TEST_ASSERT_EQUAL_HEX32(BLACK, g->fr->pass[0].colour & RGB_BITS);
    TEST_ASSERT_EQUAL_UINT16(GLASS_W, g->fr->pass[0].clip.w);
    TEST_ASSERT_EQUAL_UINT16(GLASS_H, g->fr->pass[0].clip.h);
    TEST_ASSERT_FALSE(kode_glass_owed(g, black, NULL, kode_system_stage(sys)));

    /* The notice down: a frame is owed again. */
    TEST_ASSERT_EQUAL(KODE_OK, kode_system_critical(sys, false));
    TEST_ASSERT_TRUE(kode_glass_owed(g, black, NULL, kode_system_stage(sys)));

    kode_system_free(sys);
    kode_stage_free(black);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
    khal_free(g->fr);
}

TEST_CASE("a change to the shown screen lifts a build refusal's back-off; one to a hidden screen does not", "[kode_glass]")
{
    TEST_ASSERT_TRUE(kode_glass_lifts(KODE_GLASS_CHANGE_SCREEN, 2U, 2U));
    TEST_ASSERT_FALSE(kode_glass_lifts(KODE_GLASS_CHANGE_SCREEN, 1U, 2U));
}

TEST_CASE("a scroll, a screen shown and the power notice lift it, as they change what is drawn", "[kode_glass]")
{
    TEST_ASSERT_TRUE(kode_glass_lifts(KODE_GLASS_CHANGE_GLASS, 1U, 2U));
    TEST_ASSERT_TRUE(kode_glass_lifts(KODE_GLASS_CHANGE_GLASS, 2U, 2U));
}

/** @brief A pass of a kind into a picture, at the same size, opaque, landed at x, y as @p w x @p h. */
static kdrv_compose_pass_t tally_pass(uint8_t kind, uint8_t into, int16_t x, int16_t y, uint16_t w, uint16_t h)
{
    kdrv_compose_pass_t p;

    (void)memset(&p, 0, sizeof(p));
    p.kind   = kind;
    p.into   = into;
    p.sx     = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p.sy     = (uint16_t)KDRV_COMPOSE_SCALE_ONE;
    p.opa    = (uint8_t)KDRV_COMPOSE_OPA_MAX;
    p.from.w = w;
    p.from.h = h;
    p.x      = x;
    p.y      = y;
    p.clip.x = (uint16_t)x;
    p.clip.y = (uint16_t)y;
    p.clip.w = w;
    p.clip.h = h;
    return p;
}

TEST_CASE("a frame's passes and pixels are counted by kind, cut to their clips; a blend at opacity 0 has none",
          "[kode_glass]")
{
    kdrv_compose_frame_t *const f = frame_block();
    kode_glass_tally_t          t;

    (void)memset(f, 0, sizeof(*f));
    f->pass[0] = tally_pass(KDRV_COMPOSE_PASS_FILL, KDRV_COMPOSE_INTO_DST, 0, 0, 10U, 20U);
    /* 8 x 8 twice as large into the scratch picture: 16 x 16. */
    f->pass[1]      = tally_pass(KDRV_COMPOSE_PASS_COPY, 1U, 0, 0, 8U, 8U);
    f->pass[1].sx   = (uint16_t)(2U * KDRV_COMPOSE_SCALE_ONE);
    f->pass[1].sy   = (uint16_t)(2U * KDRV_COMPOSE_SCALE_ONE);
    f->pass[1].clip.w = 16U;
    f->pass[1].clip.h = 16U;
    /* 16 x 16 cut to 10 columns by its clip. */
    f->pass[2]        = tally_pass(KDRV_COMPOSE_PASS_BLEND, KDRV_COMPOSE_INTO_DST, 100, 100, 16U, 16U);
    f->pass[2].clip.w = 10U;
    f->pass[3]        = tally_pass(KDRV_COMPOSE_PASS_BLEND, KDRV_COMPOSE_INTO_DST, 0, 0, 5U, 5U);
    f->pass[3].opa    = 0U;
    /* Landed wholly outside its clip. */
    f->pass[4]        = tally_pass(KDRV_COMPOSE_PASS_BLEND, KDRV_COMPOSE_INTO_DST, 50, 50, 5U, 5U);
    f->pass[4].clip.x = 0U;
    f->pass[4].clip.y = 0U;
    f->count          = 5U;

    (void)memset(&t, 0xA5, sizeof(t));
    kode_glass_tally(f, &t);
    TEST_ASSERT_EQUAL_UINT32(1U, t.passes[KDRV_COMPOSE_PASS_FILL]);
    TEST_ASSERT_EQUAL_UINT32(1U, t.passes[KDRV_COMPOSE_PASS_COPY]);
    TEST_ASSERT_EQUAL_UINT32(3U, t.passes[KDRV_COMPOSE_PASS_BLEND]);
    TEST_ASSERT_EQUAL_UINT32(200U, t.px[KDRV_COMPOSE_PASS_FILL]);
    TEST_ASSERT_EQUAL_UINT32(256U, t.px[KDRV_COMPOSE_PASS_COPY]);
    TEST_ASSERT_EQUAL_UINT32(160U, t.px[KDRV_COMPOSE_PASS_BLEND]);
    TEST_ASSERT_EQUAL_UINT32(1U, t.scratch);

    /* An empty frame counts nothing, whatever the count held before. */
    f->count = 0U;
    kode_glass_tally(f, &t);
    TEST_ASSERT_EQUAL_UINT32(0U, t.passes[KDRV_COMPOSE_PASS_BLEND]);
    TEST_ASSERT_EQUAL_UINT32(0U, t.px[KDRV_COMPOSE_PASS_FILL]);
    TEST_ASSERT_EQUAL_UINT32(0U, t.scratch);
    khal_free(f);
}

TEST_CASE("a frame built of scaled sprites counts a copy into the scratch picture and a blend of it each",
          "[kode_glass]")
{
    kode_glass_t *const  g   = glass_open();
    kode_stages_t *const e   = kode_stages_create();
    kode_stage_t *const  s   = kode_stage_make(e, GLASS_W, GLASS_H);
    kode_stage_why_t     why = KODE_STAGE_WHY_ARGS;
    kode_glass_tally_t   t;
    uint32_t const       landed = (uint32_t)(SIDE * SCALED) * (uint32_t)(SIDE * SCALED);

    TEST_ASSERT_NOT_NULL(s);
    sprites_scaled(e, s, 3U);
    g->fr = frame_block();
    TEST_ASSERT_EQUAL(KODE_OK, kode_glass_build(g, s, NULL, NULL, &why));
    TEST_ASSERT_EQUAL(KODE_STAGE_WHY_NONE, why);
    kode_glass_tally(g->fr, &t);
    TEST_ASSERT_EQUAL_UINT32(3U, t.passes[KDRV_COMPOSE_PASS_COPY]);
    TEST_ASSERT_EQUAL_UINT32(3U, t.passes[KDRV_COMPOSE_PASS_BLEND]);
    TEST_ASSERT_EQUAL_UINT32(3U, t.scratch);
    TEST_ASSERT_EQUAL_UINT32(3U * landed, t.px[KDRV_COMPOSE_PASS_COPY]);
    TEST_ASSERT_EQUAL_UINT32(3U * landed, t.px[KDRV_COMPOSE_PASS_BLEND]);
    /* The background: the whole glass, one fill. */
    TEST_ASSERT_EQUAL_UINT32(1U, t.passes[KDRV_COMPOSE_PASS_FILL]);
    TEST_ASSERT_EQUAL_UINT32(GLASS_W * GLASS_H, t.px[KDRV_COMPOSE_PASS_FILL]);

    khal_free(g->fr);
    kode_stage_free(s);
    TEST_ASSERT_EQUAL(KODE_OK, kode_stages_delete(e));
}

TEST_CASE("the cost window sums its frames from the first, keeps the longest, and ends a second after it",
          "[kode_glass]")
{
    kode_glass_cost_t   c;
    kode_glass_sample_t a;
    kode_glass_sample_t b;
    uint32_t const      window = KODE_GLASS_COST_LOG_MS * KODE_GLASS_US_PER_MS;

    (void)memset(&c, 0, sizeof(c));
    (void)memset(&a, 0, sizeof(a));
    a.build                                = 3000U;
    a.run                                  = 9000U;
    a.late                                 = 400U;
    a.asks                                 = 50U;
    a.flip                                 = 700U;
    a.app                                  = 11000U;
    a.waits                                = 1U;
    a.queue                                = 120U;
    a.pace                                 = 2U;
    a.tally.passes[KDRV_COMPOSE_PASS_BLEND] = 30U;
    a.tally.px[KDRV_COMPOSE_PASS_BLEND]     = 200000U;
    a.tally.scratch                        = 20U;
    b       = a;
    b.build = 2000U;
    b.run   = 8000U;
    b.late  = 900U;
    b.pace  = 1U;

    TEST_ASSERT_FALSE(kode_glass_cost_add(&c, &a, T_WRAP));
    TEST_ASSERT_EQUAL_UINT32(T_WRAP, c.since);
    /* Across the clock's wrap, short of a second. */
    TEST_ASSERT_FALSE(kode_glass_cost_add(&c, &b, (T_WRAP + window) - 1U));
    TEST_ASSERT_EQUAL_UINT32(2U, c.frames);
    TEST_ASSERT_EQUAL_UINT32(5000U, c.build);
    TEST_ASSERT_EQUAL_UINT32(17000U, c.run);
    TEST_ASSERT_EQUAL_UINT32(12000U, c.most);
    TEST_ASSERT_EQUAL_UINT32(900U, c.late);
    TEST_ASSERT_EQUAL_UINT32(100U, c.asks);
    TEST_ASSERT_EQUAL_UINT32(1400U, c.flip);
    TEST_ASSERT_EQUAL_UINT32(22000U, c.app);
    TEST_ASSERT_EQUAL_UINT32(2U, c.waits);
    TEST_ASSERT_EQUAL_UINT32(240U, c.queue);
    TEST_ASSERT_EQUAL_UINT32(1U, c.pace);
    TEST_ASSERT_EQUAL_UINT32(60U, c.tally.passes[KDRV_COMPOSE_PASS_BLEND]);
    TEST_ASSERT_EQUAL_UINT32(400000U, c.tally.px[KDRV_COMPOSE_PASS_BLEND]);
    TEST_ASSERT_EQUAL_UINT32(40U, c.tally.scratch);
    /* A second after its first frame: said. */
    TEST_ASSERT_TRUE(kode_glass_cost_add(&c, &b, T_WRAP + window));
    TEST_ASSERT_EQUAL_UINT32(3U, c.frames);
}
