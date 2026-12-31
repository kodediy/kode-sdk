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

/**
 * @brief The bytes of one pixel of a format.
 * @param fmt A KDRV_COMPOSE_FMT_*.
 * @return 1, 2 or 4; 0 for no format there is.
 */
uint32_t kdrv_compose_px_bytes(uint8_t fmt);

/**
 * @brief A pass that lands a block of @p src at @p x, @p y whole: kdrv_compose_scale()'s.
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

#define KDRV_COMPOSE_FIFO_BITS  1536U  /**< The 2D-DMA's FIFO behind the scaler: 12 lines of 128 bits. */
#define KDRV_COMPOSE_UNIT_W16   64U    /**< A scaler unit's output columns at 16 bits a pixel. */
#define KDRV_COMPOSE_UNIT_W32   32U    /**< Its output columns at 24 and at 32 bits a pixel. */
#define KDRV_COMPOSE_MB_ROWS16  16U    /**< A unit's input rows with the 16 by 16 macro block. */
#define KDRV_COMPOSE_MB_ROWS32  32U    /**< With the 32 by 32 one, the P4 v3's reset value. */
#define KDRV_COMPOSE_PIECES     2U     /**< The most passes one copy runs as. */
#define KDRV_COMPOSE_BITS_PER_BYTE  8U   /**< Bits in a byte. */
#define KDRV_COMPOSE_NARROW_BITS    16U  /**< Past this many bits a pixel the scaler's unit is narrower. */
#define KDRV_COMPOSE_PIECE_WAYS     2U   /**< Strips from the first try, then all; overlaps seamless, then not. */

/**
 * @brief Whether the accelerator may never end a copy of this block.
 *
 * The scaler writes a copy in units of 64 output columns (32 at 24 and 32
 * bits a pixel) by @p mb_rows input rows, the last unit of each side holding what
 * is left. ESP-IDF v6.1 turns the units' order off (its DIG-734
 * workaround) only when the last unit holds fewer bits than the 2D-DMA's
 * FIFO, and a copy whose last unit holds exactly KDRV_COMPOSE_FIFO_BITS in
 * more than one unit may never end on the board: 195 by 192 at the same
 * size ends a thousand times running, 131 by 64 hangs on its first, and a
 * copy that hangs leaves its wait never returning. The
 * last unit's columns are the output width modulo the unit's, its rows the
 * input rows modulo @p mb_rows scaled down, each 0 counting as a whole
 * unit, every scale rounded down as the driver does.
 *
 * @param w       The block's source columns.
 * @param h       Its source rows.
 * @param sx      Scale along its width, in sixteenths.
 * @param sy      Along its height.
 * @param fmt     The output's KDRV_COMPOSE_FMT_*.
 * @param mb_rows The macro block's rows: KDRV_COMPOSE_MB_ROWS16 or _ROWS32.
 * @return true for a block of more than one unit whose last unit holds the FIFO's bits.
 */
bool kdrv_compose_unended(uint32_t w, uint32_t h, uint16_t sx, uint16_t sy, uint8_t fmt,
                          uint32_t mb_rows);

/**
 * @brief The passes a cut copy runs as, so that the accelerator ends each one.
 *
 * A copy the accelerator ends is one piece, the cut itself. One it may
 * never end (kdrv_compose_unended()) is cut in two along a source side:
 * the source's first pixels run first, the rest second, each landing where
 * its output lands in the whole's, neither of them unended. The scaler
 * samples from the source's start and turns and mirrors afterwards, so the
 * cut is counted from the source's start whatever the turn and mirrors. In
 * this order:
 *
 * - the strip of the source's last columns that lands as the last unit's
 *   columns and one more, else the first strip past it, else from 1; then
 *   the same with its rows, starting at the last unit's rows and one more.
 *   A strip is cut only where its first source pixel lands on a whole
 *   output pixel, its offset times the scale a multiple of 16, so the
 *   second piece samples on the whole's grid;
 * - two pieces that overlap, the second starting on such a source pixel
 *   inside the first and writing the overlap again;
 * - two pieces with no such pixel to start on: the second piece samples on
 *   a grid moved by under an output pixel. Only a scale up that is not a
 *   whole one leaves no such pixel, and the host sweeps meet it only for
 *   blocks of 16 source columns or fewer, short or long (13 by 161 at
 *   203/16, 32 bits, the 16-row macro block, turned twice and mirrored
 *   across; 8 by 97 at 201/16, turned once).
 *
 * The scaler blends the two source pixels nearest each output pixel, and a
 * pass reads nothing past its block. At the same size and scaled down the
 * pieces write the whole's pixels. Scaled up, the places beside the cut may
 * differ from the whole by about half the step between the source pixels
 * there at most: those within half a source pixel of it, or within two when
 * the second piece's grid is moved. On the board 256 such copies differ
 * nowhere else.
 *
 * @param pass    The pass: its scales, turn and mirrors.
 * @param cut     What of it is written, from kdrv_compose_cut().
 * @param fmt     The output's KDRV_COMPOSE_FMT_*.
 * @param mb_rows The macro block's rows.
 * @param piece   Receives the pieces, in the order they run.
 * @return 1 or 2 pieces; 0 when no cut in two leaves both ended, which the
 *         host sweeps never meet.
 */
uint32_t kdrv_compose_pieces(const kdrv_compose_pass_t *pass, const kdrv_compose_cut_t *cut,
                             uint8_t fmt, uint32_t mb_rows,
                             kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES]);

#ifdef __cplusplus
}
#endif

#endif /* KDRV_COMPOSE_CHECK_H_ */
