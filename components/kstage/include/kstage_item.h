/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_item.h
 * @brief The walk of a stage: what is drawn, back to front, one draw item at
 *        a time, for every consumer that draws it.
 *
 * The walk decides the order, what shows, every box and its clipping; a
 * consumer only draws what it is handed. It hands the background's colour
 * first, then its texture, while the stage paints its background, then every
 * shown node in draw order. A node is left out when it is hidden (itself or a
 * parent), at opacity 0, a group, with nothing to draw (no texture, no pixels,
 * no area, a line of no length), outside the drawing window, wholly off the
 * stage or wholly outside a clipping group above it.
 *
 * A node is drawn only inside a window of KSTAGE_DRAW_LIMIT pixels around
 * the stage's corner, which keeps every 16.16 coordinate, every pass's
 * coordinate and every line's walk bounded: a rectangle is cut to the
 * window; any other node that reaches past it is left out.
 *
 * Whole pixels: a box's first pixel is the first whose centre lies inside it,
 * as the pixel loops count; its size is its size rounded, so it does not move
 * with the box's position.
 */
#ifndef KSTAGE_ITEM_H_
#define KSTAGE_ITEM_H_

#include <stdbool.h>
#include <stdint.h>

#include "kstage_node.h"
#include "kstage_px.h"
#include "kstage_tex.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Pixels from the stage's corner, either way on either axis, a drawn node stays within. */
#define KSTAGE_DRAW_LIMIT 8192.0f
#define KSTAGE_ITEM_START 0U      /**< The cursor a walk starts from. */
/** The place the walk gives the background's items, past every node's. */
#define KSTAGE_ITEM_BG_PLACE KSTAGE_NODES_MAX

/** @brief What a draw item draws. */
typedef enum {
    KSTAGE_ITEM_FILL = 0,  /**< A box in one colour: the background's colour, or a rectangle. */
    KSTAGE_ITEM_TEX,       /**< A texture of the table, the background's or a sprite's, or with
                                @c mask a label's mask its owner holds, drawn in a colour. */
    KSTAGE_ITEM_CANVAS,    /**< A canvas node's pixels, RGB565 or BGRA8888, read under its owner's lock. */
    KSTAGE_ITEM_CIRCLE,    /**< A circle in one colour. */
    KSTAGE_ITEM_LINE,      /**< A line one pixel wide in one colour. */
    KSTAGE_ITEM_KIND_COUNT /**< How many kinds there are; not a kind. */
} kstage_item_kind_t;

/**
 * @brief One thing drawn: a node, or a layer of the background.
 *
 * A sprite draws one frame of its texture (kstage_node_set_frame()): the
 * part @c src_x, @c src_y, @c src_w by @c src_h, as if it were the whole
 * picture. A texture or a canvas lands on @c to mirrored, then turned, then scaled to
 * fill it. With @c free it is stretched by @c sx and @c sy in its own axes,
 * then turned by @c deg itself, and @c to holds its turned bounding box;
 * without, it is turned by @c turns and @c to, from the box, already holds
 * each axis's own scale. A rectangle fills @c to, its corners rounded by
 * @c radius. A circle lands centred in @c to, twice each radius
 * rounded up: a square, or an ellipse's box when its scales differ, at the
 * nearest quarter turn; a line fills @c to from the pixel of one end to the
 * pixel of the other.
 */
typedef struct {
    kstage_item_kind_t kind;    /**< What it draws. */
    uint32_t           node;    /**< The node's handle; KSTAGE_NODE_NONE for the background. */
    uint32_t           place;   /**< The node's place, 0 to KSTAGE_NODES_MAX - 1: a key for a consumer's
                                     cache of it, with @c node to tell a new node in the same place;
                                     KSTAGE_ITEM_BG_PLACE for both of the background's items, of
                                     which only the texture is a key: the colour is drawn from
                                     @c rgb alone and keeps nothing. */
    uint32_t           tex;     /**< A texture item's texture; KSTAGE_TEX_NONE for a label's held mask. */
    kstage_mask_t      mask;    /**< A label's mask by reference; a8 NULL for none. */
    uint32_t           mask_gen; /**< The label's mask generation while @c mask names one: a key for what
                                      a consumer keeps of it. */
    kstage_fmt_t       fmt;     /**< A texture's or a canvas's pixels' format; KSTAGE_FMT_A8 for a held mask. */
    uint32_t           src_x;   /**< The first column of the part of a texture drawn: a sprite's frame's;
                                     0 for any other source, drawn whole. */
    uint32_t           src_y;   /**< Its first row. */
    uint32_t           src_w;   /**< The width in pixels of the part drawn: a sprite's frame's, or a
                                     texture's, a mask's or a canvas's whole. */
    uint32_t           src_h;   /**< Its height. */
    kstage_box_t       box;     /**< Its box on the stage at the nearest quarter turn, as
                                     kstage_node_box() gives it; a rectangle's cut to the window. */
    kstage_ends_t      ends;    /**< A line's ends on the stage. */
    kstage_px_rect_t   to;      /**< The stage pixels it lands on, whole, not clipped. */
    kstage_px_rect_t   clip;    /**< @c to cut to the stage and to every clipping group's box above
                                     it, each box in whole pixels as a rectangle's; never empty. */
    kstage_px_rect_t   from;    /**< In the source's pixels: with @c plain, those @c clip shows; else the
                                     whole part drawn, @c src_x, @c src_y, @c src_w by @c src_h. A
                                     sprite's never reach past its frame. */
    float              deg;     /**< The node's turn, degrees clockwise. */
    float              sx;      /**< The node's scale across its own axes; 1 for the background. */
    float              sy;      /**< Its scale down them; 1 for the background. */
    uint8_t            turns;   /**< The nearest quarter turns clockwise, KSTAGE_TURN_0 to _270. */
    bool               free;    /**< A sprite or a label turned by an angle that is no quarter turn. */
    bool               across;  /**< Mirrored left for right. */
    bool               down;    /**< Mirrored top for bottom. */
    bool               plain;   /**< A texture or canvas with no mirror and no turn at its own size:
                                     @c from lands on @c clip pixel for pixel. */
    uint8_t            opacity; /**< 1 to KSTAGE_OPAQUE. */
    uint32_t           rgb;     /**< 0xRRGGBB: a fill's, a shape's or a mask's colour. */
    uint32_t           radius;  /**< A rectangle's corners on the stage, whole pixels: its radius times its
                                     smaller scale, rounded, clamped to half the shorter side of @c to;
                                     0 for a plain fill. */
} kstage_item_t;

/**
 * @brief The next thing drawn, back to front.
 * @param s    The stage.
 * @param tex  The table its textures belong to.
 * @param at   The walk's cursor: KSTAGE_ITEM_START for the first item, moved on by each call.
 * @param item Receives the item.
 * @return true with an item; false once the walk is over, or for a NULL argument.
 */
bool kstage_item_next(const kstage_t *s, const kstage_tex_table_t *tex, uint32_t *at,
                      kstage_item_t *item);

/**
 * @brief The front-most node the walk draws, or would draw but for its
 *        opacity of 0, whose whole pixels hold a point of the stage.
 *
 * A node is found where the walk lands it: in its item's whole pixels cut to
 * the stage, the pixel that holds the point. The hit is the whole box, the
 * corners of a rounded rectangle included. A node at opacity 0 is found
 * where the walk would land it: it is the way to make an invisible touch
 * area. Any other node the walk leaves out (hidden, with nothing to draw,
 * outside the drawing window, outside a clipping group above it) is never
 * found, and a sprite or a label turned by an angle that is no quarter turn
 * is found in its turned picture's bounding box. A line is never found, as a
 * group never is: a line's pixels are a thin trail across its box. A node
 * that takes no touch (kstage_node_set_touch()) is passed over, to what lies
 * under it.
 *
 * @param s   The stage.
 * @param tex The table its textures belong to.
 * @param x   Column on the stage.
 * @param y   Row on the stage.
 * @return The node's handle; KSTAGE_NODE_NONE for none, for a point off the
 *         stage, or for a NULL argument.
 */
uint32_t kstage_hit(const kstage_t *s, const kstage_tex_table_t *tex, float x, float y);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_ITEM_H_ */
