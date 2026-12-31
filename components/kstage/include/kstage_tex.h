/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_tex.h
 * @brief The stage's textures: blocks of pixels in PSRAM, shared by key and
 *        freed with their last reference.
 *
 * A table belongs to its caller and holds no global state. It never opens a
 * file: the caller decodes the picture and hands the block over with the key,
 * the file's path as the app gave it. A texture with no key is never found,
 * so never shared.
 */
#ifndef KSTAGE_TEX_H_
#define KSTAGE_TEX_H_

#include <stdint.h>

#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_TEX_MAX       64U    /**< Textures one table holds. */
#define KSTAGE_TEX_KEY_MAX   96U    /**< Bytes of a key, its terminator included: holds any file path the file layer takes (KODE_FILE_PATH_MAX). */
#define KSTAGE_TEX_SIDE_MAX  4096U  /**< Longest side of a texture: keeps a 16.16 coordinate in an int32_t. */
#define KSTAGE_TEX_NONE      0U     /**< The id of no texture. */

#define KSTAGE_RGB565_BYTES  2U     /**< Bytes of an RGB565 pixel. */
#define KSTAGE_RGB888_BYTES  3U     /**< Bytes of an RGB888 pixel. */
#define KSTAGE_BGRA_BYTES    4U     /**< Bytes of a BGRA8888 pixel. */
#define KSTAGE_A8_BYTES      1U     /**< Bytes of an A8 pixel. */

#define KSTAGE_BGRA_B        0U     /**< Blue's byte in a BGRA8888 pixel, and in an RGB888 one. */
#define KSTAGE_BGRA_G        1U     /**< Green's byte. */
#define KSTAGE_BGRA_R        2U     /**< Red's byte. */
#define KSTAGE_BGRA_A        3U     /**< Alpha's byte. */

/** @brief How a texture's pixels are laid out; rows top to bottom, no padding. */
typedef enum {
    KSTAGE_FMT_RGB565 = 0, /**< One native-endian uint16_t a pixel, red in the top five bits. */
    KSTAGE_FMT_BGRA8888,   /**< Four bytes a pixel in memory order blue, green, red, alpha, not
                                premultiplied: the order the pixel accelerator reads with no swap,
                                which no swap of its can make red, green, blue, alpha. A decoded
                                picture is turned into it once, by kstage_tex_from_rgba(). */
    KSTAGE_FMT_A8,         /**< One byte of coverage a pixel, 0 none to 255 whole: a mask drawn in a colour. */
    KSTAGE_FMT_RGB888,     /**< Three bytes a pixel in memory order blue, green, red: the glass's own, an
                                opaque BGRA8888 with no alpha byte. */
    KSTAGE_FMT_COUNT       /**< How many formats there are; not a format. */
} kstage_fmt_t;

/** @brief One texture. Read through kstage_tex_get(); written by the table alone. */
typedef struct {
    char         key[KSTAGE_TEX_KEY_MAX]; /**< The file's path; empty for an anonymous texture. */
    void        *pixels;                  /**< The block, from khal_alloc_psram(); NULL when the slot is free. */
    uint32_t     w;                       /**< Width in pixels. */
    uint32_t     h;                       /**< Height in pixels. */
    kstage_fmt_t fmt;                     /**< How the pixels are laid out. */
    uint32_t     refs;                    /**< References held; 0 when the slot is free. */
    uint32_t     gen;                     /**< Times the slot was freed, modulo 2^24: an old id stops naming it until it wraps. */
} kstage_tex_t;

/**
 * @brief The table. Several kilobytes: its owner keeps it in a PSRAM block.
 *
 * A freed slot is taken again only after every slot freed before it, so a
 * slot that is freed and taken over and over (a texture with no key, added
 * and let go again and again) spreads its generations over the whole table.
 */
typedef struct {
    kstage_tex_t slot[KSTAGE_TEX_MAX];   /**< The textures, free or held. */
    uint8_t      free_q[KSTAGE_TEX_MAX]; /**< Free slots, freed longest ago first: KSTAGE_TEX_MAX - @c held of them from @c free_head, wrapping. */
    uint32_t     free_head;              /**< Where in @c free_q the next slot to take is. */
    uint32_t     held;                   /**< Slots held. */
} kstage_tex_table_t;

_Static_assert(KSTAGE_TEX_MAX <= ((uint32_t)UINT8_MAX + 1U), "a slot's place fits a free queue's byte");

/**
 * @brief Turn pixels of red, green, blue, alpha, as kode_png_decode() writes
 *        them, into KSTAGE_FMT_BGRA8888 in place: red and blue change over.
 * @param pixels The block; NULL does nothing.
 * @param count  Pixels in it.
 */
void kstage_tex_from_rgba(void *pixels, uint32_t count);

/**
 * @brief Empty a table that holds nothing, every slot free; frees no block.
 * @param t The table.
 */
void kstage_tex_init(kstage_tex_table_t *t);

/**
 * @brief The texture held under a key. Takes no reference.
 * @param t   The table.
 * @param key The file's path as the app gave it.
 * @return Its id, or KSTAGE_TEX_NONE when none is held under @p key, or for a
 *         NULL or empty key.
 */
uint32_t kstage_tex_find(const kstage_tex_table_t *t, const char *key);

/**
 * @brief Hold a block of pixels as a texture with one reference.
 *
 * The block is taken on every outcome: a refused one is freed here.
 *
 * @param t      The table.
 * @param key    The file's path, shorter than KSTAGE_TEX_KEY_MAX; NULL or
 *               empty for an anonymous texture, which is never found.
 * @param pixels A block from khal_alloc_psram() of @p w by @p h pixels of @p fmt.
 * @param w      Width, 1 to KSTAGE_TEX_SIDE_MAX.
 * @param h      Height, 1 to KSTAGE_TEX_SIDE_MAX.
 * @param fmt    The pixels' layout.
 * @param id     Receives the texture's id; KSTAGE_TEX_NONE on a refusal.
 * @return KODE_OK; KODE_DENIED for a NULL argument, a side out of range, an
 *         unknown format or a key too long; KODE_EXISTS when @p key is held
 *         already; KODE_NO_RESOURCES when the table is full.
 */
kode_status_t kstage_tex_add(kstage_tex_table_t *t, const char *key, void *pixels, uint32_t w,
                             uint32_t h, kstage_fmt_t fmt, uint32_t *id);

/**
 * @brief Take one more reference to a held texture.
 * @param t  The table.
 * @param id The texture's id.
 * @return KODE_OK; KODE_DENIED for an id that names no held texture.
 */
kode_status_t kstage_tex_ref(kstage_tex_table_t *t, uint32_t id);

/**
 * @brief Give one reference back; the last frees the block and the slot.
 * @param t  The table.
 * @param id The texture's id; one that names no held texture does nothing.
 */
void kstage_tex_unref(kstage_tex_table_t *t, uint32_t id);

/**
 * @brief A held texture, to read its pixels.
 * @param t  The table.
 * @param id The texture's id.
 * @return The texture, valid while a reference is held; NULL for an id that
 *         names no held texture.
 */
const kstage_tex_t *kstage_tex_get(const kstage_tex_table_t *t, uint32_t id);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_TEX_H_ */
