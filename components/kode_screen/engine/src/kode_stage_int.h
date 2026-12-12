/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage_int.h
 * @brief What kode_stage.c and kode_stage_frame.c share: the engine, a stage,
 *        a node's block and its lifetime. Private to the engine's folder.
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
    KODE_STAGE_HOLD_ROWS      /**< A copy of the rows of a texture drawn plain that the stage shows,
                                   for a texture wider than the accelerator reads. */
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
    uint32_t          tex;    /**< The texture it was drawn from. */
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

struct kode_stages {
    kstage_tex_table_t tex;     /**< Every screen's textures. */
    uint32_t           stages;  /**< Stages made and not freed. */
    kode_stage_pic_t   pic;     /**< The stage's picture, RGB565, for a stage of another size than the glass. */
    kode_stage_pic_t   scratch; /**< The scratch picture, BGRA8888. */
    kode_stage_pic_t   solid;   /**< A mask whole everywhere, A8: written whole when it is made. */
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
 * @brief Free the block of an item's place, when it has one.
 * @param s    The stage.
 * @param item The item.
 */
void kode_stage_block_drop(kode_stage_t *s, const kstage_item_t *item);

#ifdef __cplusplus
}
#endif

#endif /* KODE_STAGE_INT_H_ */
