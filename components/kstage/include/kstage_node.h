/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_node.h
 * @brief The stage and its nodes: sprites, shapes, labels, canvases and
 *        groups placed on a picture of a set size.
 *
 * A stage is one PSRAM block, made by kstage_create() and given back by
 * kstage_delete(). It holds up to KSTAGE_NODES_MAX nodes and keeps them in
 * draw order: by layer, a higher one in front, and in the order they were
 * made within a layer.
 *
 * A node is named by a handle: its place plus the place's generation, so a
 * handle kept past its node's removal names nothing when the place is taken
 * again, for 2^23 - 1 reuses of that place; at the 2^23rd the generation
 * returns to its first value and the old handle names the new node. Every
 * call refuses a handle that names nothing. A freed place is taken again only
 * after every place freed before it, so reuse spreads over the free places:
 * with 255 nodes held one place takes every reuse, which at 30 removals a
 * second reaches 2^23 in about 78 hours.
 *
 * Positions and sizes are in stage pixels, as float. A node's position is
 * its top-left corner; a circle's is its centre and a line's its first end.
 * A node is scaled in its own axes, across by one scale and down by the
 * other, then mirrored, then turned, all about its centre, which stays still:
 * scales that differ, turned, stretch the picture before it turns, never
 * skew it. A circle scaled by two scales is an ellipse. A turn is kept in
 * degrees, clockwise. A box, a circle and a line's ends take the nearest
 * quarter turn; the walk (kstage_item.h) hands a sprite's or a label's angle
 * itself as well. A child's position counts
 * from its parent's, and it is shown only while every parent is: it follows
 * neither their scale, turn, mirror nor opacity. A group that clips cuts every
 * node under it to its clip box: its @c w x @c h from its position on the
 * stage, its parents' positions summed, in stage pixels and unscaled. Clips
 * nest: a node is cut by every clipping group above it.
 *
 * A sprite holds one reference to a texture of a kstage_tex_table_t, which
 * the stage never keeps a pointer to: every call that may give a reference
 * back takes the table. A sprite cuts its texture into columns and rows of
 * equal frames and shows one (kstage_node_set_frame()); its size is a
 * frame's, and the whole texture is one frame of one column and one row. A label draws a mask its owner holds
 * (kstage_node_set_mask()) and never a texture of the table, as a canvas
 * draws pixels its owner holds.
 */
#ifndef KSTAGE_NODE_H_
#define KSTAGE_NODE_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode_defs.h"
#include "kstage_px.h"
#include "kstage_tex.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_NODES_MAX   256U                /**< Nodes one stage holds. */
#define KSTAGE_NODE_NONE   0U                  /**< The handle of no node; as a parent, the stage itself. */
#define KSTAGE_SIDE_MAX    KSTAGE_TEX_SIDE_MAX /**< Longest side of a stage, in pixels. */
#define KSTAGE_QUARTER_DEG 90.0f               /**< Degrees of a quarter turn. */
#define KSTAGE_WHOLE_DEG   360.0f              /**< Degrees of a whole turn. */
#define KSTAGE_RGB_WHITE   0xFFFFFFUL          /**< A new node's colour, 0xRRGGBB. */
#define KSTAGE_RGB_BLACK   0x000000UL          /**< A new stage's background, 0xRRGGBB. */
#define KSTAGE_FRAMES_ONE  1U                  /**< A sprite's columns and rows of frames until it is cut: the whole texture. */

/** @brief What a node is, and so what it draws. */
typedef enum {
    KSTAGE_NODE_SPRITE = 0, /**< A texture, at its own size times the scales. */
    KSTAGE_NODE_RECT,       /**< A filled rectangle in one colour. */
    KSTAGE_NODE_CIRCLE,     /**< A filled circle in one colour, an ellipse when its scales differ;
                                 its position is its centre. */
    KSTAGE_NODE_LINE,       /**< A line one pixel wide in one colour; its position is its first end. */
    KSTAGE_NODE_LABEL,      /**< A8 coverage drawn in the node's colour: a mask its owner holds,
                                 never a texture of the table. */
    KSTAGE_NODE_CANVAS,     /**< RGB565 or BGRA8888 pixels its owner holds, read under the owner's lock. */
    KSTAGE_NODE_GROUP,      /**< Draws nothing: a parent that moves and hides its children, and
                                 cuts them to its box when it clips. */
    KSTAGE_NODE_KIND_COUNT  /**< How many kinds there are; not a kind. */
} kstage_kind_t;

/**
 * @brief The lock a canvas's owner gives with its pixels.
 * @param ctx  What the owner gave with the callback.
 * @param hold true before the pixels are read, false once they are read.
 */
typedef void (*kstage_lock_fn_t)(void *ctx, bool hold);

/**
 * @brief The pixels a frame reads, from an owner that keeps two buffers:
 *        called under the lock by every frame that draws the canvas.
 * @param ctx What the owner gave with the callback.
 * @return Pixels laid out as @c px, left unwritten until the next call;
 *         NULL to have the frame copy @c px instead.
 */
typedef const void *(*kstage_front_fn_t)(void *ctx);

/** @brief The pixels a canvas node draws; its owner keeps them alive while the node shows them. */
typedef struct {
    const void      *px;     /**< Pixels in @c fmt, row after row. */
    uint32_t         w;      /**< Width in pixels, 1 to KSTAGE_SIDE_MAX. */
    uint32_t         h;      /**< Height in pixels, 1 to KSTAGE_SIDE_MAX. */
    uint32_t         stride; /**< Pixels from a row to the next, @c w to KSTAGE_SIDE_MAX. */
    kstage_fmt_t     fmt;    /**< KSTAGE_FMT_RGB565 or KSTAGE_FMT_BGRA8888. */
    kstage_lock_fn_t lock;   /**< Called around every read of @c px; NULL for none. */
    void            *ctx;    /**< Handed to @c lock and @c front. */
    kstage_front_fn_t front; /**< The pixels a frame reads in place, for a stride
                                  equal to the width; NULL to copy @c px. */
} kstage_canvas_t;

/** @brief The coverage a label draws; its owner keeps it alive while the node shows it. */
typedef struct {
    const uint8_t *a8;     /**< Coverage, row after row, in PSRAM. */
    uint32_t       w;      /**< Width in pixels, 1 to KSTAGE_SIDE_MAX. */
    uint32_t       h;      /**< Height in pixels, 1 to KSTAGE_SIDE_MAX. */
    uint32_t       stride; /**< Bytes from a row to the next, @c w to KSTAGE_SIDE_MAX. */
} kstage_mask_t;

/** @brief A box on the stage, in stage pixels. */
typedef struct {
    float x; /**< Left edge. */
    float y; /**< Top edge. */
    float w; /**< Width; 0 for a node that covers nothing. */
    float h; /**< Height; 0 for a node that covers nothing. */
} kstage_box_t;

/** @brief What a node's box is made of, apart from its kind and where it is. */
typedef struct {
    float   w;    /**< Width: a rectangle's, a line's run across (either sign), a frame's, a mask's or a canvas's. */
    float   h;    /**< Height, likewise. */
    float   r;    /**< A circle's radius. */
    float   sx;   /**< Scale across. */
    float   sy;   /**< Scale down. */
    float   turn; /**< Degrees clockwise; the nearest quarter counts. */
    int32_t ox;   /**< A sprite's or a label's picture offset across from its position. */
    int32_t oy;   /**< Its offset down. */
} kstage_shape_t;

/** @brief A line's two ends on the stage, in stage pixels. */
typedef struct {
    float x0; /**< First end's column. */
    float y0; /**< First end's row. */
    float x1; /**< Last end's column. */
    float y1; /**< Last end's row. */
} kstage_ends_t;

/** @brief One node. Read through kstage_node_get(); written by the calls below alone. */
typedef struct {
    kstage_kind_t   kind;    /**< What it is. */
    bool            used;    /**< The place holds a node. */
    bool            visible; /**< Its own visibility; parents may still hide it. */
    bool            across;  /**< Mirrored left for right. */
    bool            down;    /**< Mirrored top for bottom. */
    bool            clip;    /**< A group that cuts every node under it to its box; false when made. */
    bool            touch;   /**< kstage_hit() may find it; true when made. */
    uint8_t         opacity; /**< 0 (nothing drawn) to KSTAGE_OPAQUE. */
    uint32_t        gen;     /**< The place's generation: an old handle stops naming it. */
    int32_t         layer;   /**< Higher is in front. */
    uint32_t        made;    /**< Order of making: earlier is behind within a layer. */
    uint32_t        parent;  /**< The parent's handle, or KSTAGE_NODE_NONE. */
    float           x;       /**< Position's column, from the parent's position. */
    float           y;       /**< Position's row, from the parent's position. */
    float           w;       /**< Width; a line's other end lies @c w across from its first; a group's clip box's. */
    float           h;       /**< Height; a line's other end lies @c h down from its first; a group's clip box's. */
    float           r;       /**< A circle's radius, or a rectangle's corners' as asked: the walk clamps it. */
    float           sx;      /**< Scale across its own axes: 1 is its own width; 0 or less draws nothing. */
    float           sy;      /**< Scale down its own axes: 1 is its own height; 0 or less draws nothing. */
    float           turn;    /**< Degrees clockwise; its box takes the nearest quarter turn. */
    uint32_t        rgb;     /**< 0xRRGGBB of a shape or a label. */
    uint32_t        tex;     /**< A sprite's texture, one reference held; KSTAGE_TEX_NONE for any other kind. */
    int32_t         ox;      /**< Where a sprite's texture's or a label's mask's left edge lies from the
                                  position, in pixels. */
    int32_t         oy;      /**< Where its top edge lies from the position, in pixels. */
    kstage_canvas_t canvas;  /**< A canvas node's pixels. */
    kstage_mask_t   mask;    /**< A label's mask by reference; @c a8 NULL for none. */
    uint32_t        mask_gen; /**< Raised by every kstage_node_set_mask() accepted. */
    uint32_t        cols;    /**< A sprite's frames across its texture; 1 when made. */
    uint32_t        rows;    /**< Its frames down; 1 when made. */
    uint32_t        frame;   /**< The frame it shows, left to right and then down, from 0. */
} kstage_node_t;

/** @brief A stage. Its own PSRAM block: read through the calls, written by them alone. */
typedef struct {
    uint32_t      w;                       /**< Width in pixels. */
    uint32_t      h;                       /**< Height in pixels. */
    uint32_t      bg_rgb;                  /**< The background's colour, 0xRRGGBB. */
    uint32_t      bg_tex;                  /**< A background texture over it, one reference held;
                                                KSTAGE_TEX_NONE for none. */
    bool          bg_shown;                /**< The background, colour and texture, is painted; true when made. */
    bool          changed;                 /**< Something drawn changed since kstage_changed_clear(). */
    float         shift_x;                 /**< Every node is drawn this far across from its position: a shake. */
    float         shift_y;                 /**< And this far down. */
    uint32_t      count;                   /**< Nodes held. */
    uint32_t      made;                    /**< The next node's order of making. */
    uint16_t      order[KSTAGE_NODES_MAX]; /**< Places of the held nodes, back to front; the first @c count count. */
    uint16_t      free_q[KSTAGE_NODES_MAX]; /**< Free places, freed longest ago first: KSTAGE_NODES_MAX -
                                                 @c count of them from @c free_head, wrapping. */
    uint32_t      free_head;               /**< Where in @c free_q the next place to take is. */
    kstage_node_t node[KSTAGE_NODES_MAX];  /**< The nodes by place. */
} kstage_t;

/**
 * @brief Make an empty stage with a black background it paints, changed.
 * @param w Width in pixels, 1 to KSTAGE_SIDE_MAX.
 * @param h Height in pixels, 1 to KSTAGE_SIDE_MAX.
 * @return The stage, a block of PSRAM; NULL for a size out of range or no PSRAM.
 */
kstage_t *kstage_create(uint32_t w, uint32_t h);

/**
 * @brief Give back every node's texture reference and the background's, then
 *        free the stage.
 * @param s   The stage.
 * @param tex The table its textures belong to.
 * @return KODE_OK; KODE_DENIED for a NULL argument, with the stage kept.
 */
kode_status_t kstage_delete(kstage_t *s, kstage_tex_table_t *tex);

/**
 * @brief Change the stage's size; raises the changed flag when it differs.
 * @param s The stage.
 * @param w Width in pixels, 1 to KSTAGE_SIDE_MAX.
 * @param h Height in pixels, 1 to KSTAGE_SIDE_MAX.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a size out of range.
 */
kode_status_t kstage_set_size(kstage_t *s, uint32_t w, uint32_t h);

/**
 * @brief Set the background's colour, painted under everything.
 * @param s   The stage.
 * @param rgb 0xRRGGBB.
 * @return KODE_OK; KODE_DENIED for a NULL stage.
 */
kode_status_t kstage_set_bg_rgb(kstage_t *s, uint32_t rgb);

/**
 * @brief Set a texture drawn over the background's colour in the middle of
 *        the stage, at its own size; the stage's edges cut a larger one.
 *
 * The stage takes over one reference the caller holds, on every outcome: a
 * refused one is given back here, except with a NULL @p tex, which gives
 * nothing back. The reference to the texture it replaces is given back. A
 * mask is refused: it would draw in the background's own colour.
 *
 * @param s   The stage.
 * @param tex The table the texture belongs to.
 * @param id  The texture, or KSTAGE_TEX_NONE for the colour alone.
 * @return KODE_OK; KODE_DENIED for a NULL argument, an id that names no
 *         held texture or a KSTAGE_FMT_A8 texture.
 */
kode_status_t kstage_set_bg_tex(kstage_t *s, kstage_tex_table_t *tex, uint32_t id);

/**
 * @brief Whether the stage paints its background: a stage drawn over another
 *        paints none. A new stage paints it.
 *
 * Shown, the walk hands the background's colour and texture first; hidden, it
 * hands neither. Raises the changed flag when it differs.
 *
 * @param s     The stage.
 * @param shown true to paint the background.
 * @return KODE_OK; KODE_DENIED for a NULL stage.
 */
kode_status_t kstage_set_bg_shown(kstage_t *s, bool shown);

/**
 * @brief Shift every node of the stage by an offset, the background aside:
 *        a shake. Boxes, line ends, clips and the hit all count it. A new
 *        stage has none.
 *
 * Raises the changed flag when it differs.
 *
 * @param s  The stage.
 * @param dx Across, pixels.
 * @param dy Down, pixels.
 * @return KODE_OK; KODE_DENIED for a NULL stage or an offset that is no number.
 */
kode_status_t kstage_set_shift(kstage_t *s, float dx, float dy);

/**
 * @brief Whether anything drawn changed since the flag was cleared.
 * @param s The stage.
 * @return true when the stage must be drawn again; false for a NULL stage.
 */
bool kstage_changed(const kstage_t *s);

/**
 * @brief Lower the changed flag, once the stage is drawn.
 * @param s The stage, or NULL for nothing.
 */
void kstage_changed_clear(kstage_t *s);

/**
 * @brief Add a node in front of every other node of layer 0.
 *
 * A new node is visible, at (0, 0), of size 0, scales 1, no turn, no mirror,
 * opaque, white, with no texture and no pixels, no clip, and takes a touch.
 *
 * @param s      The stage.
 * @param kind   What it is.
 * @param parent Its parent's handle, or KSTAGE_NODE_NONE for the stage.
 * @param node   Receives its handle; KSTAGE_NODE_NONE on a refusal.
 * @return KODE_OK; KODE_DENIED for a NULL argument, an unknown kind or a
 *         parent that names no node; KODE_NO_RESOURCES with
 *         KSTAGE_NODES_MAX nodes held.
 */
kode_status_t kstage_node_add(kstage_t *s, kstage_kind_t kind, uint32_t parent, uint32_t *node);

/**
 * @brief Remove a node and every node under it, giving back their texture
 *        references.
 * @param s    The stage.
 * @param tex  The table the textures belong to.
 * @param node The node.
 * @return KODE_OK; KODE_DENIED for a NULL argument or a handle that names no node.
 */
kode_status_t kstage_node_remove(kstage_t *s, kstage_tex_table_t *tex, uint32_t node);

/**
 * @brief A node, to read it.
 * @param s    The stage.
 * @param node The node's handle.
 * @return The node, valid until it is removed; NULL for a handle that names no node.
 */
const kstage_node_t *kstage_node_get(const kstage_t *s, uint32_t node);

/**
 * @brief How many nodes the stage holds.
 * @param s The stage.
 * @return The count; 0 for a NULL stage.
 */
uint32_t kstage_count(const kstage_t *s);

/**
 * @brief A node by its place in the draw order.
 * @param s The stage.
 * @param i 0 for the back-most, up to kstage_count() - 1 for the front-most.
 * @return Its handle; KSTAGE_NODE_NONE for @p i past the last.
 */
uint32_t kstage_node_at(const kstage_t *s, uint32_t i);

/**
 * @brief Move a node, from its parent's position.
 * @param s    The stage.
 * @param node The node.
 * @param x    Column, finite.
 * @param y    Row, finite.
 * @return KODE_OK; KODE_DENIED for a NULL stage, a handle that names no node
 *         or a coordinate that is not finite.
 */
kode_status_t kstage_node_set_pos(kstage_t *s, uint32_t node, float x, float y);

/**
 * @brief Show or hide a node, and with it every node under it.
 * @param s       The stage.
 * @param node    The node.
 * @param visible true to show it.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a handle that names no node.
 */
kode_status_t kstage_node_set_visible(kstage_t *s, uint32_t node, bool visible);

/**
 * @brief Put a node on a layer, in front of the nodes of that layer made
 *        before it and behind those made after it.
 * @param s     The stage.
 * @param node  The node.
 * @param layer Higher is in front.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a handle that names no node.
 */
kode_status_t kstage_node_set_layer(kstage_t *s, uint32_t node, int32_t layer);

/**
 * @brief Move a node under another, or under the stage.
 * @param s      The stage.
 * @param node   The node.
 * @param parent The new parent, or KSTAGE_NODE_NONE for the stage.
 * @return KODE_OK; KODE_DENIED for a NULL stage, a handle that names no node,
 *         or a parent that is the node itself or under it.
 */
kode_status_t kstage_node_set_parent(kstage_t *s, uint32_t node, uint32_t parent);

/**
 * @brief Scale a node in its own axes, before its turn, about its centre.
 * @param s    The stage.
 * @param node The node.
 * @param sx   Across: 1 for its own width, finite; 0 or less draws nothing.
 * @param sy   Down: 1 for its own height, finite; 0 or less draws nothing.
 * @return KODE_OK; KODE_DENIED for a NULL stage, a handle that names no node
 *         or a scale that is not finite.
 */
kode_status_t kstage_node_set_scale(kstage_t *s, uint32_t node, float sx, float sy);

/**
 * @brief Mirror a node's picture or line.
 * @param s      The stage.
 * @param node   The node.
 * @param across Left for right.
 * @param down   Top for bottom.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a handle that names no node.
 */
kode_status_t kstage_node_set_mirror(kstage_t *s, uint32_t node, bool across, bool down);

/**
 * @brief Turn a node about its centre.
 * @param s    The stage.
 * @param node The node.
 * @param deg  Degrees clockwise, finite.
 * @return KODE_OK; KODE_DENIED for a NULL stage, a handle that names no node
 *         or an angle that is not finite.
 */
kode_status_t kstage_node_set_turn(kstage_t *s, uint32_t node, float deg);

/**
 * @brief Set a node's opacity, its own alone: its children keep theirs.
 * @param s       The stage.
 * @param node    The node.
 * @param opacity 0 (nothing drawn, yet still found by kstage_hit(): an invisible
 *                touch area) to KSTAGE_OPAQUE.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a handle that names no node.
 */
kode_status_t kstage_node_set_opacity(kstage_t *s, uint32_t node, uint8_t opacity);

/**
 * @brief Set the colour of a shape or a label.
 * @param s    The stage.
 * @param node The node.
 * @param rgb  0xRRGGBB.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a handle that names no node.
 */
kode_status_t kstage_node_set_rgb(kstage_t *s, uint32_t node, uint32_t rgb);

/**
 * @brief Set a rectangle's size, a group's clip box, or where a line's other
 *        end lies from its first.
 *
 * A group's @p w x @p h from its position is its clip box, cut by while it
 * clips (kstage_node_set_clip()); its box (kstage_node_box()) still covers
 * nothing.
 *
 * @param s    The stage.
 * @param node A rectangle, a group or a line.
 * @param w    A rectangle's or a group's width, 0 or more; a line's run across, either sign.
 * @param h    A rectangle's or a group's height, 0 or more; a line's run down, either sign.
 * @return KODE_OK; KODE_DENIED for a NULL stage, a handle that names no
 *         rectangle, group or line, a value that is not finite or a
 *         rectangle's or a group's side under 0.
 */
kode_status_t kstage_node_set_size(kstage_t *s, uint32_t node, float w, float h);

/**
 * @brief Make a group cut its children to its own box.
 *
 * The box is the group's @c w x @c h (kstage_node_set_size()) from its
 * position on the stage, unscaled. The walk cuts each item under it to the
 * box and leaves out one cut to nothing; kstage_hit() finds no node outside
 * it. A box of no width or no height cuts everything: nothing under the group
 * draws and kstage_hit() finds nothing there. Raises the changed flag when it
 * differs.
 *
 * @param s    The stage.
 * @param node A group.
 * @param clip true to cut, false to let them draw anywhere.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a node that is not a group.
 */
kode_status_t kstage_node_set_clip(kstage_t *s, uint32_t node, bool clip);

/**
 * @brief Say whether a node takes a touch; true when the node is made.
 *
 * kstage_hit() passes over a node that takes none, to what lies under it. The
 * flag is the node's alone: its children keep their own. The node draws as it
 * does and the changed flag stays as it is.
 *
 * @param s     The stage.
 * @param node  The node.
 * @param takes false to let a touch through to what lies under it.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a handle that names no node.
 */
kode_status_t kstage_node_set_touch(kstage_t *s, uint32_t node, bool takes);

/**
 * @brief Set a circle's radius, or a rectangle's corners'.
 *
 * A rectangle keeps the radius as asked; the walk scales it and clamps it to
 * half the shorter side of where the rectangle lands (kstage_item_t's
 * @c radius). 0 is a plain fill.
 *
 * @param s    The stage.
 * @param node A circle or a rectangle.
 * @param r    The radius, finite, 0 or more.
 * @return KODE_OK; KODE_DENIED, with the radius kept, for a NULL stage, a
 *         handle that names no circle or rectangle, or a radius that is not
 *         finite or under 0.
 */
kode_status_t kstage_node_set_radius(kstage_t *s, uint32_t node, float r);

/**
 * @brief Give a sprite its texture; its size becomes a frame's.
 *
 * The sprite keeps its columns and rows of frames and the frame it shows
 * (kstage_node_set_frame()); a texture they do not cut into equal frames is
 * refused. The frame is drawn with its top-left corner at the position plus
 * (@p ox, @p oy). The position, and so every child's, stays where it was
 * set; the box, the walk and kstage_hit() (kstage_item.h) follow the frame,
 * and scales, turns and mirrors keep the frame's centre still. So a scaled,
 * turned or mirrored node's origin moves on the glass when a new texture of
 * another size or offset changes that centre.
 *
 * The node takes over one reference the caller holds, on every outcome: a
 * refused one is given back here, except with a NULL @p tex, which gives
 * nothing back. The reference to the texture it replaces is given back. A
 * label is refused: it draws a mask its owner holds (kstage_node_set_mask()).
 *
 * @param s    The stage.
 * @param tex  The table the texture belongs to.
 * @param node A sprite.
 * @param id   The texture.
 * @param ox   Columns from the position to the frame's left edge.
 * @param oy   Rows from the position to the frame's top edge.
 * @return KODE_OK; KODE_DENIED, with the texture it had kept, for a NULL
 *         argument, a handle that names no sprite, an id that names no held
 *         texture, KSTAGE_TEX_NONE included, or a texture whose width its
 *         columns, or whose height its rows, do not divide.
 */
kode_status_t kstage_node_set_texture(kstage_t *s, kstage_tex_table_t *tex, uint32_t node,
                                      uint32_t id, int32_t ox, int32_t oy);

/**
 * @brief Cut a sprite's texture into equal frames and show one; its size becomes a frame's.
 *
 * Frame 0 is the top-left one; they count left to right and then down. The
 * same cut and frame again change nothing; any other raises the changed flag.
 *
 * @param s     The stage.
 * @param tex   The table its texture belongs to.
 * @param node  A sprite with a texture.
 * @param cols  Frames across, 1 or more, dividing the texture's width.
 * @param rows  Frames down, 1 or more, dividing its height.
 * @param frame The frame shown, below @p cols * @p rows.
 * @return KODE_OK; KODE_DENIED, with the cut and the frame kept, for a NULL
 *         argument, a handle that names no sprite with a texture, a 0, a cut
 *         that does not divide the texture, or a frame past the last.
 */
kode_status_t kstage_node_set_frame(kstage_t *s, const kstage_tex_table_t *tex, uint32_t node, uint32_t cols,
                                    uint32_t rows, uint32_t frame);

/**
 * @brief Where a sprite's frame lies in its texture.
 * @param n The node.
 * @param t Its texture.
 * @param r Receives the frame's corner and size in the texture's pixels.
 * @return true for a sprite whose cut divides @p t; false, with @p r untouched, else.
 */
bool kstage_node_frame_rect(const kstage_node_t *n, const kstage_tex_t *t, kstage_px_rect_t *r);

/**
 * @brief Give a label the coverage it draws in its colour; a new mask is a new generation.
 *
 * The mask is drawn with its top-left corner at the position plus
 * (@p ox, @p oy), as a texture is (kstage_node_set_texture()): a label's ink
 * may reach left of and above where its text starts. The label's size
 * becomes the mask's. The stage keeps the struct, not the coverage: its
 * owner keeps @c a8 alive while the node shows it. Every call accepted raises
 * the node's mask generation and the changed flag, the same mask given again
 * included, so a consumer that keeps what it drew from a mask by its
 * generation draws a changed text again. NULL takes the mask off: the label
 * is 0 x 0 and draws nothing, at no offset.
 *
 * @param s    The stage.
 * @param node A label.
 * @param m    The coverage, by reference; NULL for none.
 * @param ox   Columns from the position to the mask's left edge.
 * @param oy   Rows from the position to the mask's top edge.
 * @return KODE_OK; KODE_DENIED, with the mask, its offset and its generation
 *         kept, for a NULL stage, a handle that names no label, a mask with
 *         a NULL @c a8, a side of 0 or past KSTAGE_SIDE_MAX, or a stride
 *         under its width or past KSTAGE_SIDE_MAX.
 */
kode_status_t kstage_node_set_mask(kstage_t *s, uint32_t node, const kstage_mask_t *m, int32_t ox, int32_t oy);

/**
 * @brief Give a canvas node its owner's pixels; its size becomes theirs.
 * @param s    The stage.
 * @param node A canvas.
 * @param c    The pixels, copied: the struct, not the pixels it points to.
 * @return KODE_OK; KODE_DENIED for a NULL argument, a handle that names no
 *         canvas, NULL pixels, a side or stride out of range, or a format
 *         that is neither KSTAGE_FMT_RGB565 nor KSTAGE_FMT_BGRA8888.
 */
kode_status_t kstage_node_set_canvas(kstage_t *s, uint32_t node, const kstage_canvas_t *c);

/**
 * @brief Say a canvas's pixels changed: raises the changed flag.
 * @param s    The stage.
 * @param node A canvas.
 * @return KODE_OK; KODE_DENIED for a NULL stage or a handle that names no canvas.
 */
kode_status_t kstage_node_redraw(kstage_t *s, uint32_t node);

/**
 * @brief Whether a node is shown: it and every parent visible.
 * @param s    The stage.
 * @param node The node.
 * @return true when shown; false for a handle that names no node.
 */
bool kstage_node_shown(const kstage_t *s, uint32_t node);

/**
 * @brief The nearest quarter turn to an angle.
 * @param deg Degrees clockwise, finite.
 * @return 0 to 3 quarter turns clockwise, as a blit takes them; 0 for an
 *         angle that is not finite.
 */
uint8_t kstage_quarters(float deg);

/**
 * @brief A node's box on the stage, after its parents' positions, its
 *        scales and its turn.
 *
 * Its own width times @c sx and height times @c sy (a circle's diameter
 * times each), then turned: a quarter turn of 1 or 3 swaps the two. A
 * group's box, and that of a node scaled to 0 or less on either axis, has no
 * size and sits at its centre.
 *
 * @param s    The stage.
 * @param node The node.
 * @param box  Receives the box.
 * @return KODE_OK; KODE_DENIED for a NULL argument or a handle that names no node.
 */
kode_status_t kstage_node_box(const kstage_t *s, uint32_t node, kstage_box_t *box);

/**
 * @brief The box of a shape at a place on the stage: the arithmetic of
 *        kstage_node_box(), for a node that is not on a stage.
 *
 * A circle's place is its centre; a line's its first end, its box the one
 * its two ends span; every other kind's place is its top-left corner, a
 * picture's offset added. A group covers nothing and sits at its place.
 *
 * @param kind  What the shape is.
 * @param shape Its size, radius, offset, scales and turn.
 * @param x     Its place across on the stage, its parents' positions summed.
 * @param y     Its place down.
 * @param box   Receives the box.
 */
void kstage_shape_box(kstage_kind_t kind, const kstage_shape_t *shape, float x, float y, kstage_box_t *box);

/**
 * @brief A line's two ends on the stage, after its parents' positions, its
 *        scales (the run across times @c sx, the run down times @c sy), its
 *        mirror and its turn about its centre. A scale of 0 or less on either
 *        axis puts both ends at the centre.
 * @param s    The stage.
 * @param node A line.
 * @param ends Receives the ends.
 * @return KODE_OK; KODE_DENIED for a NULL argument or a handle that names no line.
 */
kode_status_t kstage_node_ends(const kstage_t *s, uint32_t node, kstage_ends_t *ends);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_NODE_H_ */
