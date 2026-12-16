/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage_int.h
 * @brief What kode_stage.c and kode_stage_frame.c share: the engine, its
 *        shared masks, a stage, a node's block and its lifetime. Private to
 *        the engine's folder.
 */
#ifndef KODE_STAGE_INT_H_
#define KODE_STAGE_INT_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode_stage.h"
#include "kstage_item.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a node's block holds. */
typedef enum {
    KODE_STAGE_HOLD_NONE = 0, /**< Nothing. */
    KODE_STAGE_HOLD_CIRCLE,   /**< A circle's mask, or an ellipse's. */
    KODE_STAGE_HOLD_LINE,     /**< A line's mask. */
    KODE_STAGE_HOLD_BAKED,    /**< A texture mirrored, turned and scaled to its landing: a label's
                                   mask, or a sprite turned by an angle that is no quarter turn. */
    KODE_STAGE_HOLD_CANVAS,   /**< A copy of a canvas's pixels. */
    KODE_STAGE_HOLD_ROWS,     /**< A copy of the rows of a texture drawn plain that the stage shows,
                                   for a texture wider than the accelerator reads. */
    KODE_STAGE_HOLD_RRECT     /**< The part on the stage of a rounded rectangle's mask, for one
                                   wider or taller than its shared mask may be. */
} kode_stage_hold_t;

/**
 * @brief What a node's block was drawn from: the same key needs no new block.
 *
 * A block drawn for a landing holds only the landing's part on the stage:
 * @c ox, @c oy, @c w and @c h are that part, so a node wholly on the stage
 * keeps its block when it moves and one the stage's edge cuts does not.
 */
typedef struct {
    kode_stage_hold_t hold;   /**< What it holds. */
    uint32_t          tex;    /**< The texture it was drawn from; a label's, its held mask's
                                   generation; a canvas's copy, its format. */
    int32_t           fx;     /**< A texture's first column read: a sprite's frame's, or a row copy's. */
    int32_t           fy;     /**< Its first row read. */
    uint32_t          lw;     /**< The whole landing's width in pixels. */
    uint32_t          lh;     /**< Its height. */
    int32_t           ox;     /**< The block's first column in the landing. */
    int32_t           oy;     /**< Its first row. */
    uint32_t          w;      /**< The block's width in pixels. */
    uint32_t          h;      /**< Its height. */
    int32_t           a;      /**< A circle's radius across in 16.16; a line's run across in pixels. */
    int32_t           b;      /**< A circle's centre's column in 16.16 from the landing's corner;
                                   a line's run down in pixels. */
    int32_t           c;      /**< A circle's centre's row, likewise. */
    int32_t           d;      /**< A circle's radius down in 16.16: @c a's, or an ellipse's. */
    float             deg;    /**< The angle it is turned by. */
    float             sx;     /**< The scale across a baked texture's own axes. */
    float             sy;     /**< The scale down them. */
    bool              across; /**< Mirrored left for right. */
    bool              down;   /**< Mirrored top for bottom. */
} kode_stage_key_t;

/** The place of the background's block: the walk's for the background. */
#define KODE_STAGE_BG_PLACE KSTAGE_ITEM_BG_PLACE
/** Places with a block: every node's and the background's. */
#define KODE_STAGE_PLACES   (KSTAGE_NODES_MAX + 1U)

/** @brief A node's block. */
typedef struct {
    uint32_t         node;  /**< The node it belongs to; KSTAGE_NODE_NONE for none, or the background. */
    void            *px;    /**< The pixels, from khal_alloc_psram(); NULL for none. */
    uint32_t         bytes; /**< What @c px holds: a block that needs no more is drawn again in it. */
    kode_stage_key_t key;   /**< What they hold. */
    bool             stale; /**< A canvas's pixels changed since they were copied. */
} kode_stage_block_t;

/** @brief A picture of the engine's, kept between frames and grown when a frame needs more. */
typedef struct {
    uint8_t *px;    /**< From khal_alloc_psram(), KDRV_COMPOSE_ALIGN aligned; NULL for none. */
    uint32_t bytes; /**< Its size, a multiple of KDRV_COMPOSE_ALIGN. */
} kode_stage_pic_t;

/** @brief What an entry of the shared mask table holds. */
typedef enum {
    KODE_STAGE_SHAPE_FREE = 0, /**< Nothing: the entry is free. */
    KODE_STAGE_SHAPE_RRECT,    /**< A rounded rectangle's coverage, by width, height and radius;
                                    radius 0 is the whole mask, any size its bytes hold. */
    KODE_STAGE_SHAPE_GLYPH     /**< A glyph image's copy, by the image's address; kept for the engine's life. */
} kode_stage_shape_kind_t;

/** @brief An entry of the shared mask table: A8 coverage many nodes draw the same. */
typedef struct {
    kode_stage_shape_kind_t kind;  /**< What it holds. */
    uint32_t                w;     /**< Width in pixels; a row is @c w bytes. */
    uint32_t                h;     /**< Height in pixels. */
    uint32_t                r;     /**< A rounded rectangle's radius in pixels. */
    const void             *glyph; /**< A glyph's key: its image's address; NULL for a rounded rectangle. */
    uint8_t                *px;    /**< The coverage, from khal_alloc_psram(); NULL for none. */
    uint32_t                bytes; /**< What @c px holds: a mask that needs no more is written in it. */
    uint32_t                named; /**< The frame number that last named it. */
} kode_stage_shape_t;

struct kode_stages {
    kstage_tex_table_t tex;                          /**< Every screen's textures. */
    uint32_t           stages;                       /**< Stages made and not freed. */
    kode_stage_pic_t   pic;                          /**< The stage's picture, RGB565, for a stage of
                                                          another size than the glass. */
    kode_stage_pic_t   scratch;                      /**< The scratch picture, BGRA8888. */
    kode_stage_shape_t shape[KODE_STAGE_SHAPES_MAX]; /**< The shared mask table. */
    uint32_t           frame_no;                     /**< The frame being built, or the last one:
                                                          raised as each frame begins. */
    uint32_t           mask_bytes;                   /**< Bytes the rounded masks' allocations hold. */
    bool               glyph_told;                   /**< A glyph refused was said in the log: one
                                                          line for the engine's life. */
    bool               opaque_copy;                  /**< An opaque RGB565 picture lands as one copy
                                                          (CONFIG_KODE_SCREEN_OPAQUE_COPY at creation). */
};

struct kode_stage {
    kode_stages_t     *e;                       /**< Its engine. */
    kstage_t          *stage;                   /**< Its nodes. */
    bool               force;                   /**< The next frame is made whatever changed. */
    kode_stage_block_t block[KODE_STAGE_PLACES]; /**< Each place's block; the background's last. */
};

/**
 * @brief Hold an engine picture of at least @p need bytes; its pixels are not kept.
 * @param p    The picture.
 * @param need Bytes.
 * @return false with no PSRAM, with no picture held.
 */
bool kode_stage_pic_hold(kode_stage_pic_t *p, uint32_t need);

/**
 * @brief The block of an item's place, held for a key: the one it has when
 *        the key is the same; else zeroed for drawing again, in the same
 *        allocation when it holds the bytes, or in a new one, the old freed.
 * @param s     The stage.
 * @param item  A node's item.
 * @param key   What the block is to hold.
 * @param bytes Its size.
 * @param fresh Receives true when it is new and must be drawn.
 * @return The block; NULL with no PSRAM, the place left with none.
 */
kode_stage_block_t *kode_stage_block_hold(kode_stage_t *s, const kstage_item_t *item,
                                          const kode_stage_key_t *key, uint32_t bytes, bool *fresh);

/**
 * @brief The entry of the shared mask table a new mask takes: a free one,
 *        else the rounded rectangle's that a frame named longest ago and
 *        whose frame number is not the engine's @c frame_no - the frame
 *        being built, or between frames the last one. A glyph's is never taken.
 * @param e The engine.
 * @return Its index; KODE_STAGE_SHAPES_MAX for none.
 */
uint32_t kode_stage_shape_take(const kode_stages_t *e);

/**
 * @brief Hold an entry's pixels for @p bytes and give it a kind.
 *
 * A rounded rectangle's entry keeps the allocation it has while that holds
 * the bytes. Otherwise the entry's allocation is freed and one of exactly
 * @p bytes taken: for a rounded mask, the rounded masks @c frame_no does not
 * name are first freed, longest ago first, until the masks held and
 * this one fit KODE_STAGE_MASK_BYTES_MAX or none is left to free; for any
 * mask, an allocation refused frees them the same way, one at a time, and is
 * asked again. A mask @c frame_no names is never freed.
 *
 * @param e     The engine.
 * @param at    The entry, from kode_stage_shape_take() or the whole mask's.
 * @param bytes Bytes, 1 or more.
 * @param kind  KODE_STAGE_SHAPE_RRECT or KODE_STAGE_SHAPE_GLYPH.
 * @return false with no PSRAM and nothing left to free, the entry left free.
 *         Its pixels are not kept.
 */
bool kode_stage_shape_hold(kode_stages_t *e, uint32_t at, uint32_t bytes, kode_stage_shape_kind_t kind);

/**
 * @brief Free an entry of the shared mask table: its pixels, counted off the
 *        rounded masks' bytes when it is one, and it is free.
 * @param e  The engine.
 * @param at The entry.
 */
void kode_stage_shape_drop(kode_stages_t *e, uint32_t at);

/**
 * @brief Free the block of an item's place, when it has one.
 * @param s    The stage.
 * @param item The item.
 */
void kode_stage_block_drop(kode_stage_t *s, const kstage_item_t *item);

#ifdef __cplusplus
}
#endif

#endif /* KODE_STAGE_INT_H_ */
