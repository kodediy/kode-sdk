/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_compose_check.h
 * @brief Whether a pass fits its pictures: the arithmetic, with no accelerator.
 */
#ifndef KDRV_COMPOSE_CHECK_H_
#define KDRV_COMPOSE_CHECK_H_

#include "kdrv_compose.h"
#include "kdrv_compose_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What of a pass is written, once its clip has cut it. */
typedef struct {
    kdrv_compose_rect_t from;  /**< The block read: of the source, or the fill's size. */
    uint16_t            x;     /**< Column of the destination it lands on. */
    uint16_t            y;     /**< Row it lands on. */
    uint16_t            w;     /**< Columns it writes. */
    uint16_t            h;     /**< Rows it writes. */
} kdrv_compose_cut_t;

/**
 * @brief The bytes of one pixel of a format.
 * @param fmt A KDRV_COMPOSE_FMT_*.
 * @return 1, 2 or 4; 0 for no format there is.
 */
uint32_t kdrv_compose_px_bytes(uint8_t fmt);

/**
 * @brief A pass of the driver's single-pass calls: a block of @p src landed at @p x, @p y, whole.
 *
 * Scale one, no turn, opacity full; the caller changes what its call
 * takes. The clip is the block as it lands (kdrv_compose_pass_whole()),
 * set by the caller once the pass is complete.
 *
 * @param pass Filled in.
 * @param kind A KDRV_COMPOSE_PASS_*.
 * @param x    Column of the destination the block lands on.
 * @param y    Row it lands on.
 * @param src  The picture read; NULL for a fill.
 * @param from The block: of @p src, or a fill's.
 * @return false for a NULL block or a landing point past any picture.
 */
bool kdrv_compose_pass_make(kdrv_compose_pass_t *pass, uint8_t kind, uint16_t x, uint16_t y,
                            const kdrv_compose_pic_t *src, const kdrv_compose_rect_t *from);

/**
 * @brief Cut a checked pass to its clip.
 *
 * Each side of the landed block that lies past the clip is cut in whole
 * source pixels, chosen so that what lands stays inside the clip. A turned or
 * mirrored side is cut from the source's other end.
 *
 * @param pass The pass, kdrv_compose_pass_check() content with it.
 * @param out  Receives what is written.
 * @return false when nothing of it lands inside the clip.
 */
bool kdrv_compose_cut(const kdrv_compose_pass_t *pass, kdrv_compose_cut_t *out);

/**
 * @brief The size a block lands with after a scale and a turn.
 * @param from  The block.
 * @param sx    Scale along its width, in sixteenths.
 * @param sy    Scale along its height.
 * @param turns Quarter turns; an odd one swaps the two sides.
 * @param w     Receives the columns written.
 * @param h     Receives the rows written.
 */
void kdrv_compose_landed(const kdrv_compose_rect_t *from, uint16_t sx, uint16_t sy, uint8_t turns,
                         uint32_t *w, uint32_t *h);

/**
 * @brief Whether kdrv_compose_fill() may run.
 * @param dst The picture written.
 * @param at  The block.
 * @return KODE_OK, or KODE_DENIED.
 */
kode_status_t kdrv_compose_check_fill(const kdrv_compose_pic_t *dst, const kdrv_compose_rect_t *at);

/**
 * @brief Whether kdrv_compose_scale() may run.
 * @param dst  The picture written.
 * @param x    Column the block lands on.
 * @param y    Row the block lands on.
 * @param src  The picture read.
 * @param from The block of @p src.
 * @param sx    Scale along the block's width, in sixteenths.
 * @param sy    Scale along its height.
 * @param turns Quarter turns, 0 to 3.
 * @return KODE_OK, or KODE_DENIED.
 */
kode_status_t kdrv_compose_check_scale(const kdrv_compose_pic_t *dst, uint16_t x, uint16_t y,
                                       const kdrv_compose_pic_t *src,
                                       const kdrv_compose_rect_t *from, uint16_t sx, uint16_t sy,
                                       uint8_t turns);

/**
 * @brief Whether kdrv_compose_blend() may run.
 * @param dst  The picture written in place.
 * @param x    Column the block lands on.
 * @param y    Row the block lands on.
 * @param fg   The picture laid over.
 * @param from The block of @p fg.
 * @return KODE_OK, or KODE_DENIED.
 */
kode_status_t kdrv_compose_check_blend(const kdrv_compose_pic_t *dst, uint16_t x, uint16_t y,
                                       const kdrv_compose_pic_t *fg,
                                       const kdrv_compose_rect_t *from);

#ifdef __cplusplus
}
#endif

#endif /* KDRV_COMPOSE_CHECK_H_ */
