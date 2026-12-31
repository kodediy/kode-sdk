/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_jpeg.h
 * @brief The ESP32-P4's JPEG codec, as a device with one owner.
 */
#ifndef KDRV_JPEG_H_
#define KDRV_JPEG_H_

#include <stdbool.h>
#include <stdint.h>

#include "kdrv_jpeg_head.h"
#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KDRV_JPEG_ROOM_MIN  1024U  /**< The least room an encode is given, bytes: the header is
                                    *   written before its length is looked at.              */

/**
 * @brief Allocate the encoder, its guard and, with CONFIG_KODEOS_MIRROR, the
 *        buffer kdrv_jpeg_encode() lends. Idempotent.
 * @return KODE_NO_RESOURCES when one of them will not allocate.
 */
kode_status_t kdrv_jpeg_init(void);

/**
 * @brief Compress a rectangle of the glass, or of any pixels, into JPEG.
 *
 * The INPUT needs no alignment - the driver imposes none, which is what lets
 * a band of the panel's framebuffer be encoded where it lies instead of
 * copied first. The
 * OUTPUT does, and this file owns a buffer that satisfies it.
 *
 * @param pixels  w*h pixels, row-major, no padding. Borrowed for the call only.
 * @param px      What they are: KDRV_JPEG_PX_RGB565 or KDRV_JPEG_PX_RGB888.
 * @param w       Width in pixels. Any value; it need not be a multiple of 16.
 * @param h       Height in pixels.
 * @param quality 1..100.
 * @param out     Receives this driver's output buffer. Borrowed, and valid
 *                only until the next call - there is one engine and one
 *                buffer, so a second caller would be reading the first's
 *                frame as it was overwritten. That second caller is refused
 *                rather than let read a half-written buffer: see @return.
 * @param out_len Receives the JPEG's length in bytes.
 * @return KODE_DENIED before kdrv_jpeg_init(), for a NULL pixels/out/out_len,
 *         for another @p px, for w or h of 0, for quality outside 1..100, or when another call
 *         is already encoding - the last is a normal, expected outcome under
 *         contention, not a fault. KODE_ERROR if the engine refused,
 *         KODE_NO_RESOURCES if the result did not fit.
 */
kode_status_t kdrv_jpeg_encode(const uint8_t *pixels, uint8_t px, uint32_t w,
                               uint32_t h, uint32_t quality, uint8_t **out,
                               uint32_t *out_len);

/**
 * @brief Compress a rectangle of pixels into a buffer of the caller's.
 *
 * Allocates what it needs of the encoder. The buffer needs no alignment: the
 * engine is given the whole cache lines in it, and the file is moved to its
 * first byte.
 *
 * @param pixels  As for kdrv_jpeg_encode().
 * @param px      Likewise.
 * @param w       Width in pixels, up to KDRV_JPEG_SIDE_MAX.
 * @param h       Height in pixels, likewise.
 * @param quality 1..100.
 * @param dst     Receives the file. Written up to @p cap even when it fails.
 * @param cap     Its size, bytes.
 * @param len     Receives the file's length.
 * @return KODE_OK; KODE_NO_RESOURCES when the file does not fit, or @p cap is
 *         under KDRV_JPEG_ROOM_MIN and a cache line; KODE_DENIED malformed or
 *         busy, as kdrv_jpeg_encode(); KODE_ERROR when the encoder would not
 *         allocate or refused.
 */
kode_status_t kdrv_jpeg_encode_into(const uint8_t *pixels, uint8_t px, uint32_t w, uint32_t h,
                                    uint32_t quality, uint8_t *dst, uint32_t cap, uint32_t *len);

/**
 * @brief Decompress a JPEG into a block.
 *
 * Allocates the decoder the first time. The file needs no alignment, and is
 * one kdrv_jpeg_head_tell() wrote in.
 *
 * @param jpeg  The file.
 * @param len   Its bytes.
 * @param px    Its head's: KDRV_JPEG_PX_*.
 * @param block Receives the pixels: KDRV_JPEG_BLOCK_ALIGN aligned, what it held
 *              is lost.
 * @param bytes Its size: its head's.
 * @return KODE_OK; KODE_DENIED malformed, misaligned or busy; KODE_NO_RESOURCES
 *         when the decoder would not allocate; KODE_ERROR for a file the engine
 *         does not decode, whole or in time.
 */
kode_status_t kdrv_jpeg_decode(const uint8_t *jpeg, uint32_t len, uint8_t px, uint8_t *block, uint32_t bytes);

/**
 * @brief `test component=jpeg`: encode a known rectangle and read it back.
 *
 * Here rather than in the console for the reason kdrv_storage_selftest()'s
 * body is here: what it checks is the format this layer produces, and nothing
 * above kdrv should need to know a JPEG's magic bytes to have an opinion.
 *
 * @return KODE_OK if the SOI/EOI framing checks out, KODE_DENIED if the
 *         encoder was busy with someone else's call rather than broken -
 *         a caller should tell an operator to retry, not that the codec
 *         failed - KODE_ERROR or KODE_NO_RESOURCES otherwise.
 */
kode_status_t kdrv_jpeg_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* KDRV_JPEG_H_ */
