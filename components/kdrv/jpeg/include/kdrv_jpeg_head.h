/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_jpeg_head.h
 * @brief A JPEG's header, read and written for the ESP32-P4's decoder. No hardware: any task may.
 */
#ifndef KDRV_JPEG_HEAD_H_
#define KDRV_JPEG_HEAD_H_

#include <stdint.h>

#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KDRV_JPEG_SIDE_MAX    16383U  /**< The longest side of a picture, pixels: the 2D-DMA's. */
#define KDRV_JPEG_BLOCK_ALIGN 128U    /**< Alignment of a decode's block, bytes.                */

/* A picture's pixels, named by their bytes. */
#define KDRV_JPEG_PX_GRAY     1U      /**< A byte of grey: what a gray file decodes into.       */
#define KDRV_JPEG_PX_RGB565   2U      /**< RGB565, native-endian.                               */
#define KDRV_JPEG_PX_RGB888   3U      /**< Blue, green, red: the glass's own pixel.             */

/**
 * @brief What a JPEG's header says, and the block its decode needs.
 *
 * The decoder takes whole squares alone, and at least one block of its
 * 2D-DMA across. It is told the picture in whole squares; one narrower than
 * that block is told as one row of squares, the picture's rows of squares side
 * by side in it.
 */
typedef struct {
    uint16_t w;       /**< The picture's width in pixels.                             */
    uint16_t h;       /**< Its height.                                                */
    uint16_t told_w;  /**< The width the decoder is told: the block's.                */
    uint16_t told_h;  /**< The height it is told.                                     */
    uint16_t across;  /**< The picture's width in whole squares: where the next of its
                       *   rows of squares starts in a block that has them side by side. */
    uint8_t  px;      /**< The block's pixels: KDRV_JPEG_PX_GRAY for a gray file, else
                       *   what was asked.                                            */
    uint32_t at;      /**< Where the size is in the file.                             */
    uint32_t bytes;   /**< The block's size, a multiple of KDRV_JPEG_BLOCK_ALIGN.     */
} kdrv_jpeg_head_t;

/**
 * @brief Read a JPEG's header.
 * @param jpeg The file.
 * @param len  Its bytes.
 * @param px   What its colours are wanted in: KDRV_JPEG_PX_RGB565 or _RGB888.
 * @param head Receives what it says.
 * @return KODE_OK; KODE_DENIED for a NULL, an empty file or another @p px; KODE_ERROR for one
 *         the decoder does not take: it is not a baseline JPEG, gray or with
 *         its colours at 4:4:4, 4:2:2 or 4:2:0, it is cut short, a side is
 *         over KDRV_JPEG_SIDE_MAX, or it has too few squares for a block of
 *         the 2D-DMA. Every picture of 32 x 32 pixels has enough.
 */
kode_status_t kdrv_jpeg_head_read(const uint8_t *jpeg, uint32_t len, uint8_t px, kdrv_jpeg_head_t *head);

/**
 * @brief Write in a copy of the file what the decoder is told.
 * @param jpeg The copy.
 * @param head What kdrv_jpeg_head_read() says of it.
 */
void kdrv_jpeg_head_tell(uint8_t *jpeg, kdrv_jpeg_head_t const *head);

#ifdef __cplusplus
}
#endif

#endif /* KDRV_JPEG_HEAD_H_ */
