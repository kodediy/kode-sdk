/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_compose.h
 * @brief The ESP32-P4's pixel accelerator (PPA): fill, scale and blend on the caller's pictures.
 */
#ifndef KDRV_COMPOSE_H_
#define KDRV_COMPOSE_H_

#include <stdbool.h>
#include <stdint.h>

#include "kbsp_board.h"
#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KDRV_COMPOSE_ALIGN      64U   /**< An output's address and size are multiples of this: a cache line. */
#define KDRV_COMPOSE_PX_BYTES   2U    /**< RGB565. */
#define KDRV_COMPOSE_PX32_BYTES 4U    /**< A 32-bit pixel: KDRV_COMPOSE_FMT_RGBA8888 or _ARGB8888. */
#define KDRV_COMPOSE_A8_BYTES   1U    /**< An A8 pixel. */
#define KDRV_COMPOSE_SCALE_ONE  16U   /**< The same size, in the accelerator's sixteenths. */
#define KDRV_COMPOSE_SCALE_MIN  1U    /**< The smallest scale: one sixteenth. */
#define KDRV_COMPOSE_SCALE_MAX  256U  /**< The largest scale: sixteen times. */
/* cppcheck-suppress misra-c2012-2.5 ; read by the blend, built with CONFIG_KODE_COMPOSE */
#define KDRV_COMPOSE_OPA_MAX    255U  /**< A foreground that covers what is under it. */
#define KDRV_COMPOSE_TURNS      4U    /**< Quarter turns in a whole one: a turn is 0 to 3. */

#define KDRV_COMPOSE_FMT_RGB565   0U  /**< Two bytes a pixel, native-endian, red in the top five bits. */
#define KDRV_COMPOSE_FMT_RGBA8888 1U  /**< Four bytes a pixel in memory order red, green, blue, alpha,
                                           not premultiplied: kstage's textures, read as they are. */
#define KDRV_COMPOSE_FMT_A8       2U  /**< One byte of coverage a pixel: a mask laid in one colour. */
#define KDRV_COMPOSE_FMT_ARGB8888 3U  /**< Four bytes a pixel in memory order blue, green, red, alpha,
                                           not premultiplied: LVGL's ARGB8888 and the accelerator's
                                           own order, the only 32-bit one a pass writes. */
#define KDRV_COMPOSE_FMTS         4U  /**< How many formats there are. */

#define KDRV_COMPOSE_PASS_FILL    0U  /**< Paint a block of the destination one colour. */
#define KDRV_COMPOSE_PASS_COPY    1U  /**< Copy a block of a picture, scaled, turned and mirrored. */
#define KDRV_COMPOSE_PASS_BLEND   2U  /**< Lay a block of a picture over the destination. */
#define KDRV_COMPOSE_PASS_KINDS   3U  /**< How many kinds of pass there are. */

#define KDRV_COMPOSE_MIRROR_X     0x01U  /**< A copy lands flipped left to right, after its turn. */
#define KDRV_COMPOSE_MIRROR_Y     0x02U  /**< A copy lands flipped top to bottom, after its turn. */
#define KDRV_COMPOSE_GLASS        0x04U  /**< A copy reads the frame on the glass, not @c src. */
#define KDRV_COMPOSE_FLAGS        0x07U  /**< Every flag a pass may carry. */

/**
 * The longest a picture's side may be, in pixels: the glass's longer side.
 * A picture is then at most 1.23 times the glass, so the largest pass - one
 * AO_Display runs whole inside a step - is about one pass over a full frame.
 */
#define KDRV_COMPOSE_SIDE_MAX   KBSP_LCD_V_RES

/** @brief A picture: row after row from the top, no padding between rows. */
typedef struct {
    uint8_t *px;     /**< The pixels. */
    uint32_t bytes;  /**< The allocation's size, at least @c w * @c h pixels of @c fmt. */
    uint16_t w;      /**< Width in pixels. */
    uint16_t h;      /**< Height in pixels. */
    uint8_t  fmt;    /**< KDRV_COMPOSE_FMT_*; 0, RGB565, when left out. */
} kdrv_compose_pic_t;

/** @brief A block of a picture, in pixels from its top left. */
typedef struct {
    uint16_t x;  /**< First column. */
    uint16_t y;  /**< First row. */
    uint16_t w;  /**< Columns. */
    uint16_t h;  /**< Rows. */
} kdrv_compose_rect_t;

/**
 * @brief One pass of a frame: what it reads, where it lands, and what may be written.
 *
 * The destination is the frame's. A pass lands its block with its top left
 * at @c x, @c y of the destination, which may lie off it; only what lands
 * inside @c clip is written, the block cut in whole source pixels: exact at
 * the same size, and a scaled edge cut by the clip may stop short of it by
 * less than one scaled source pixel.
 *
 * A fill paints a block @c from.w by @c from.h. A copy writes a block of
 * @c src scaled by @c sx and @c sy along the block's own width and height,
 * then turned @c turns quarter turns counter-clockwise, then mirrored as
 * @c flags say; from RGB565, RGBA8888 or ARGB8888 into RGB565 or ARGB8888,
 * the alpha kept into ARGB8888. A blend lays a block of @c src over the
 * destination, unscaled: RGB565 at @c opa; RGBA8888 or ARGB8888 by each
 * pixel's alpha scaled by @c opa; A8 as coverage of @c colour scaled by
 * @c opa. A blend at @c opa 0 writes nothing.
 */
typedef struct {
    kdrv_compose_pic_t  src;     /**< The picture read; unused by a fill and by a copy of the glass. */
    kdrv_compose_rect_t from;    /**< The block of @c src; a fill reads only @c w and @c h. */
    kdrv_compose_rect_t clip;    /**< The block of the destination the pass may write; inside it, not empty. */
    int16_t             x;       /**< Column of the destination the block's left edge lands on. */
    int16_t             y;       /**< Row of the destination the block's top edge lands on. */
    uint16_t            sx;      /**< A copy's scale along the block's width, in sixteenths. */
    uint16_t            sy;      /**< A copy's scale along its height. */
    uint32_t            colour;  /**< A fill's colour, 0xAARRGGBB, the alpha written only into
                                      ARGB8888; an A8 blend's, 0x00RRGGBB. */
    uint8_t             kind;    /**< KDRV_COMPOSE_PASS_*. */
    uint8_t             opa;     /**< A blend's opacity, 0 to KDRV_COMPOSE_OPA_MAX. */
    uint8_t             turns;   /**< A copy's quarter turns counter-clockwise, 0 to 3. */
    uint8_t             flags;   /**< KDRV_COMPOSE_MIRROR_X, _MIRROR_Y and _GLASS; a copy's only. */
} kdrv_compose_pass_t;

/**
 * @brief How many pixels @p pixels become at a scale, as the accelerator counts them.
 *
 * Arithmetic only, with no accelerator, so it is here in every build: a caller
 * that places a scaled picture sizes it by the same rule the pass writes it
 * with.
 *
 * @param pixels     A width or a height.
 * @param sixteenths The scale; KDRV_COMPOSE_SCALE_ONE is the same size.
 * @return @p pixels * @p sixteenths / 16, rounded down.
 */
static inline uint32_t kdrv_compose_scaled(uint32_t pixels, uint16_t sixteenths)
{
    return (pixels * (uint32_t)sixteenths) / KDRV_COMPOSE_SCALE_ONE;
}

/**
 * @brief Register with the accelerator, for scaling. Idempotent; takes no picture memory.
 *
 * A fill and a blend register their own clients at their first pass. Those
 * two are built with CONFIG_KODE_COMPOSE; the mirror needs the scale alone.
 *
 * @return KODE_OK; KODE_NO_RESOURCES when the accelerator gave no client.
 */
kode_status_t kdrv_compose_init(void);

/**
 * @brief Paint a block of @p dst one colour.
 *
 * The PPA's owner's thread only, as every pass here. An output picture's
 * address and @c bytes are multiples of KDRV_COMPOSE_ALIGN, and no picture
 * has a side longer than KDRV_COMPOSE_SIDE_MAX.
 *
 * @param dst      The picture written.
 * @param at       The block.
 * @param argb8888 The colour, 0xAARRGGBB; the alpha is not used.
 * @return KODE_OK; KODE_DENIED for a NULL, malformed or oversized picture or
 *         a block that does not fit; KODE_NO_RESOURCES with no accelerator;
 *         KODE_ERROR when the accelerator refused the pass.
 */
kode_status_t kdrv_compose_fill(const kdrv_compose_pic_t *dst, const kdrv_compose_rect_t *at,
                                uint32_t argb8888);

/**
 * @brief Copy a block of @p src into @p dst, scaled and turned.
 *
 * @param dst  The picture written; never @p src.
 * @param x    Column of @p dst the block's left edge lands on.
 * @param y    Row of @p dst the block's top edge lands on.
 * @param src  The picture read.
 * @param from The block of @p src.
 * @param sx    Scale along the block's own width, in sixteenths,
 *              KDRV_COMPOSE_SCALE_MIN to _MAX.
 * @param sy    Scale along its height, likewise.
 * @param turns Quarter turns counter-clockwise the block is turned on its
 *              way, 0 to 3; an odd one lands it as tall as it was wide.
 * @return As kdrv_compose_fill(); KODE_DENIED also for a scale or a turn out
 *         of range, or a result that is empty or does not fit @p dst.
 */
kode_status_t kdrv_compose_scale(const kdrv_compose_pic_t *dst, uint16_t x, uint16_t y,
                                 const kdrv_compose_pic_t *src, const kdrv_compose_rect_t *from,
                                 uint16_t sx, uint16_t sy, uint8_t turns);

/**
 * @brief Lay a block of @p fg over @p dst: each pixel is @p fg at @p opa over what @p dst held.
 *
 * @param dst  The picture under it, written in place; never @p fg.
 * @param x    Column of @p dst the block's left edge lands on.
 * @param y    Row of @p dst the block's top edge lands on.
 * @param fg   The picture laid over.
 * @param from The block of @p fg.
 * @param opa  0 leaves @p dst as it is, KDRV_COMPOSE_OPA_MAX replaces it.
 * @return As kdrv_compose_fill().
 */
kode_status_t kdrv_compose_blend(const kdrv_compose_pic_t *dst, uint16_t x, uint16_t y,
                                 const kdrv_compose_pic_t *fg, const kdrv_compose_rect_t *from,
                                 uint8_t opa);

/**
 * @brief Run one pass of a frame on the accelerator, into @p dst.
 *
 * The pass is checked as kdrv_compose_pass_check() checks it, then cut to
 * its clip; a pass with nothing left inside its clip, and a blend at opacity
 * 0, write nothing and answer KODE_OK. Built with CONFIG_KODE_COMPOSE.
 *
 * @param dst   The frame's destination, RGB565 or ARGB8888, written.
 * @param pass  The pass.
 * @param glass The frame on the glass, for a pass that reads it; NULL when
 *              there is none.
 * @return KODE_OK; KODE_DENIED for a pass kdrv_compose_pass_check() refuses;
 *         KODE_NO_RESOURCES for a pass that reads the glass with no frame on
 *         it, or with no accelerator; KODE_ERROR when the accelerator refused
 *         the pass.
 */
kode_status_t kdrv_compose_pass_run(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                                    const kdrv_compose_pic_t *glass);

#ifdef __cplusplus
}
#endif

#endif /* KDRV_COMPOSE_H_ */
