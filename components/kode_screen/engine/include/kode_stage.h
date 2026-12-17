/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage.h
 * @brief A screen's stage and its frame as accelerator passes. Private; never installed.
 *
 * The engine (kode_stages_t) belongs to the Active Object: one texture table
 * for every screen, the pictures a frame borrows - the stage's picture for a
 * stage smaller than the glass, the scratch picture a node passes through to
 * be scaled, turned or mirrored - and one table of shared masks, what many
 * nodes draw the same. Each screen with a stage
 * holds one kode_stage_t: its kstage_t and, per node, the block the
 * accelerator draws it from when its texture cannot be drawn as it is - a
 * circle's or a line's mask, a label's mask scaled, mirrored or turned, a
 * sprite turned by an angle that is no quarter turn, a canvas's copy.
 *
 * A mask or a turned picture holds only the part of its landing on the
 * stage. A texture wider or taller than the accelerator reads, drawn at its
 * own size with no turn or mirror, blends its own rows when only its height
 * is past it, and otherwise a block of the rows of its part on the stage,
 * copied as they are; scaled, turned or mirrored it is drawn as a turned
 * picture. A block is drawn when its node first draws, and drawn again
 * only when what it holds changes: a radius, a circle's centre within its
 * pixel, a line's run, a texture or a sprite's frame of it, a size, an
 * angle, a mirror, or the part the stage's edge cuts. So a node the stage's
 * edge cuts is drawn again in every frame it moves, and a picture turned by
 * an angle that is no quarter turn in every frame its scale changes. A colour, an opacity or a move by whole
 * pixels that keeps the node whole on the stage never draws one. A block is
 * drawn again in its own allocation while that holds its bytes: a block
 * grows, and never shrinks while its node draws from it. A canvas's
 * copy is taken again only after kode_stage_redraw() or
 * kode_stage_set_canvas(). A block is freed with its node, its stage, or the
 * first frame its node draws without one; the background's with a new
 * background texture.
 *
 * The shared mask table holds a rounded rectangle's coverage once for each
 * width, height and radius a frame names, the whole mask a rectangle that is
 * not opaque blends, and the PSRAM copy of each glyph image the kit draws
 * (kode_stage_glyph()). A rounded rectangle's mask is written when a frame
 * first names its size and radius, into a free entry or over the rounded
 * rectangle's entry a frame named longest ago, in its own allocation while
 * that holds its bytes; an entry a pass of the frame being built names is
 * never written over. The table has an entry for every node of every part of
 * a frame, so no frame of stages within their node counts lacks one. The
 * rounded masks kept between frames are bounded by
 * KODE_STAGE_MASK_BYTES_MAX: past it, and when an allocation is refused, the
 * masks the frame being built does not name are freed, longest ago first. A
 * frame whose own masks pass it is still drawn; one refused an allocation
 * with nothing left to free is refused with KODE_STAGE_WHY_MEMORY, the bytes
 * in the log. A rounded rectangle wider than the accelerator reads, or taller
 * than KSTAGE_SIDE_MAX, is drawn from the part of its mask on the stage, a
 * block of its node's. A glyph's copy is kept for the engine's life, in an
 * allocation of its own size.
 *
 * A frame lends the engine's pictures, its shared masks and the stage's
 * blocks to the accelerator's owner: no call on the engine or any of its
 * stages may come between a frame and its answer.
 */
#ifndef KODE_STAGE_H_
#define KODE_STAGE_H_

#include <stdbool.h>
#include <stdint.h>

#include "kdrv_compose_frame.h"
#include "kode_defs.h"
#include "kstage_node.h"
#include "kstage_tex.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The background's passes at most: its colour and its texture. */
#define KODE_STAGE_BG_PASSES 2U
/**
 * A node's passes at most: a copy into the scratch picture and a blend of
 * it, for each of up to four parts. A node is drawn in two parts along a
 * side when it is scaled past nearly the whole of a stage's side of more than
 * KDRV_COMPOSE_SIDE_MAX less a few scaled pixels: on the glass (410 x 502)
 * only along its height, so at most four passes; on a smaller stage near
 * 502 x 502, along both.
 */
#define KODE_STAGE_NODE_PASSES 8U
/** A smaller stage's present at most: the room on four sides, then the scaled copy. */
#define KODE_STAGE_PRESENT_PASSES 5U
/**
 * The most passes one stage can ask of a frame, 2055: the background's
 * colour and texture, eight for each of 256 nodes, and a smaller stage's
 * present. Each stage of a frame takes passes up to its part's budget, all
 * of them together up to KDRV_COMPOSE_FRAME_MAX less the spare passes the
 * caller keeps; past either the frame is refused with KODE_STAGE_WHY_PASSES.
 * Two passes a node fit the app's budget: on the glass, 2 + 2 x 256 =
 * KODE_STAGE_APP_PASSES. A node through the scratch picture takes two, one in
 * two parts four (on the glass, a node scaled taller than it and cut at both
 * ends), and on a smaller stage one in four parts eight; a smaller stage adds
 * up to five for its present.
 */
#define KODE_STAGE_PASSES_MOST \
    (KODE_STAGE_BG_PASSES + (KODE_STAGE_NODE_PASSES * KSTAGE_NODES_MAX) + KODE_STAGE_PRESENT_PASSES)

#define KODE_STAGE_APP_PASSES 514U /**< The app's stage's passes in one frame: its background and two for each of its 256 nodes. */
#define KODE_STAGE_FRAME_PARTS 3U  /**< Stages one frame draws: the app's, the widgets', the system's. */

#define KODE_STAGE_GLYPHS_MAX 224U /**< Glyph images the engine copies at most: the kit's 36 glyphs at 6 sizes and its two chevrons. */
#define KODE_STAGE_RRECTS_MAX (KODE_STAGE_FRAME_PARTS * KSTAGE_NODES_MAX) /**< Rounded masks one frame names at most: one for each node of each part. */
#define KODE_STAGE_SHAPES_MAX (KODE_STAGE_RRECTS_MAX + KODE_STAGE_GLYPHS_MAX) /**< Shared masks: every rounded rectangle one frame names, and the glyphs. */
#define KODE_STAGE_MASK_BYTES_MAX (1024U * 1024U) /**< Bytes of rounded masks kept between frames: PSRAM is shared with Wi-Fi, mbedTLS and BLE. */

/** @brief Why no frame was made. */
typedef enum {
    KODE_STAGE_WHY_NONE = 0, /**< A frame was made. */
    KODE_STAGE_WHY_SAME,     /**< Nothing changed since the last frame: none is needed. */
    KODE_STAGE_WHY_ARGS,     /**< A NULL argument, no part or too many, parts of two engines, or a
                                  destination of no size or of no kind. */
    KODE_STAGE_WHY_SIDE,     /**< The stage, or a canvas, is wider or taller than the accelerator
                                  reads (KDRV_COMPOSE_SIDE_MAX); a part after the first is not of
                                  the glass's size. */
    KODE_STAGE_WHY_FIT,      /**< A stage the glass cannot show at one sixteenth. */
    KODE_STAGE_WHY_SCALE,    /**< A node scaled past what one pass scales (KDRV_COMPOSE_SCALE_MAX). */
    KODE_STAGE_WHY_PASSES,   /**< More passes than a part's budget, or than the frame holds, its
                                  spare ones left. */
    KODE_STAGE_WHY_MEMORY    /**< No PSRAM for a node's block, a shared mask (with no rounded mask
                                  left to free), the stage's picture or the scratch one. */
} kode_stage_why_t;

/** @brief Where a frame draws. */
typedef struct {
    kdrv_compose_pic_t pic;   /**< With KDRV_COMPOSE_TO_PIC the picture written; with
                                   KDRV_COMPOSE_TO_BACK only its @c w and @c h are read: the glass's. */
    uint8_t            to;    /**< KDRV_COMPOSE_TO_PIC or KDRV_COMPOSE_TO_BACK. */
    bool               flip;  /**< The frame's flip, with KDRV_COMPOSE_TO_BACK. */
    uint16_t           spare; /**< Passes left free at the frame's end, for the caller's own. */
} kode_stage_dst_t;

/** @brief The engine: the Active Object's texture table and the pictures a frame borrows. */
typedef struct kode_stages kode_stages_t;

/** @brief One screen's stage. */
typedef struct kode_stage kode_stage_t;

/**
 * @brief Whether the accelerator scales a node by two scales in one pass:
 *        each axis is checked by itself.
 *
 * A child does not follow its parent's scale, so the node's own are the
 * ones a frame lands. 0 on either axis draws nothing and is taken; a scale
 * under one sixteenth draws nothing. A negative scale is refused: the mirror
 * flips a node.
 *
 * @param sx Scale across.
 * @param sy Scale down.
 * @return true when each is 0 to KDRV_COMPOSE_SCALE_MAX sixteenths, finite.
 */
bool kode_stage_scale_ok(float sx, float sy);

/**
 * @brief Whether the accelerator reads a texture or a canvas of a size itself.
 *
 * A texture past it still draws, up to KSTAGE_TEX_SIDE_MAX. At its own size
 * with no turn or mirror, a texture only taller than this blends its rows
 * on the stage in place and any other copies those rows into a block;
 * scaled, turned or mirrored, the CPU draws the part of it on the stage into
 * a block, as it does a label's mask not drawn as it is. A canvas past it is
 * refused (KODE_STAGE_WHY_SIDE).
 *
 * @param w Width in pixels.
 * @param h Height in pixels.
 * @return true for 1 to KDRV_COMPOSE_SIDE_MAX on both sides.
 */
bool kode_stage_tex_ok(uint32_t w, uint32_t h);

/**
 * @brief Make an engine with an empty texture table and no picture.
 * @return The engine, a PSRAM block; NULL with no PSRAM.
 */
kode_stages_t *kode_stages_create(void);

/**
 * @brief The bytes kode_stages_create() asks of PSRAM.
 * @return Bytes.
 */
uint32_t kode_stages_bytes(void);

/**
 * @brief Free an engine, its pictures and its shared masks, the glyphs' copies included.
 *
 * The host cases' seam: the firmware keeps its one engine for the boot.
 *
 * @param e The engine; NULL does nothing.
 * @return KODE_OK; KODE_DENIED while a stage of it is held or a texture is
 *         in its table, with the engine kept: every reference is given back
 *         first, so no texture is lost with the table.
 */
kode_status_t kode_stages_delete(kode_stages_t *e);

/**
 * @brief A frame that never ended (KODE_IO_ERROR): drop, without freeing,
 *        every picture a pass writes - the scratch picture and the stage's
 *        picture of a smaller stage - so no later free hands that memory to
 *        anyone else while the pass under way may still write it.
 *
 * The next frame that needs either takes a new one. Masks, blocks, textures
 * and canvases, which passes only read, are freed as ever: a read of memory
 * reused after that spoils only pixels of a glass that draws nothing more.
 *
 * @param e The engine; NULL does nothing.
 */
void kode_stage_abandon(kode_stages_t *e);

/**
 * @brief The engine's texture table, where a picture is found by its file or added.
 * @param e The engine.
 * @return The table; NULL for a NULL engine.
 */
kstage_tex_table_t *kode_stages_tex(kode_stages_t *e);

/**
 * @brief Make a screen's stage: empty, black, changed.
 * @param e The engine.
 * @param w Width in pixels, 1 to KSTAGE_SIDE_MAX.
 * @param h Height in pixels, 1 to KSTAGE_SIDE_MAX.
 * @return The stage, a PSRAM block; NULL for a NULL engine, a size out of range or no PSRAM.
 */
kode_stage_t *kode_stage_make(kode_stages_t *e, uint32_t w, uint32_t h);

/**
 * @brief The bytes kode_stage_make() asks of PSRAM for a stage of any size:
 *        its block and its nodes' table; its pictures and masks ask more.
 * @return Bytes.
 */
uint32_t kode_stage_bytes(void);

/**
 * @brief Free a stage: its nodes' blocks, its texture references, the stage.
 *
 * A texture another stage shows stays in the table.
 *
 * @param s The stage; NULL does nothing.
 */
void kode_stage_free(kode_stage_t *s);

/**
 * @brief The engine a stage was made by.
 * @param s The stage.
 * @return Its engine; NULL for a NULL stage.
 */
kode_stages_t *kode_stage_engine(const kode_stage_t *s);

/**
 * @brief The stage, to read it: its nodes, boxes, hit test.
 * @param s The stage.
 * @return It; NULL for a NULL stage.
 */
const kstage_t *kode_stage_read(const kode_stage_t *s);

/**
 * @brief The node drawn at a point of the stage, as kstage_hit() finds it
 *        with the engine's texture table.
 * @param s The stage.
 * @param x Column on the stage.
 * @param y Row on the stage.
 * @return The node's handle; KSTAGE_NODE_NONE for none, or for a NULL stage.
 */
uint32_t kode_stage_hit(const kode_stage_t *s, float x, float y);

/**
 * @brief Have the next frame made even when nothing changed: the stage's
 *        screen comes back to the glass.
 * @param s The stage; NULL does nothing.
 */
void kode_stage_redraw_all(kode_stage_t *s);

/**
 * @brief Whether the next frame has something to make: the stage changed
 *        since the last frame, or kode_stage_redraw_all() asked for one.
 * @param s The stage.
 * @return true when a frame is owed; false for a NULL stage.
 */
bool kode_stage_owed(const kode_stage_t *s);

/** @brief As kstage_set_size(). @param s The stage. @param w Width. @param h Height. @return As kstage_set_size(). */
kode_status_t kode_stage_set_size(kode_stage_t *s, uint32_t w, uint32_t h);

/** @brief As kstage_set_bg_rgb(). @param s The stage. @param rgb 0xRRGGBB. @return As kstage_set_bg_rgb(). */
kode_status_t kode_stage_set_bg_rgb(kode_stage_t *s, uint32_t rgb);

/**
 * @brief As kstage_set_bg_tex(), in the engine's table.
 * @param s  The stage.
 * @param id A texture of the engine's table; its reference is taken over.
 * @return As kstage_set_bg_tex(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_set_bg_tex(kode_stage_t *s, uint32_t id);

/**
 * @brief As kstage_node_add().
 * @param s      The stage.
 * @param kind   What the node is.
 * @param parent Its parent, or KSTAGE_NODE_NONE.
 * @param node   Receives its handle.
 * @return As kstage_node_add(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_add(kode_stage_t *s, kstage_kind_t kind, uint32_t parent, uint32_t *node);

/**
 * @brief Remove a node and every node under it, with their blocks and texture references.
 * @param s    The stage.
 * @param node The node.
 * @return As kstage_node_remove(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_remove(kode_stage_t *s, uint32_t node);

/** @brief As kstage_set_shift(). @param s The stage. @param dx Across. @param dy Down. @return As it. */
kode_status_t kode_stage_set_shift(kode_stage_t *s, float dx, float dy);

/** @brief As kstage_node_set_pos(). @param s The stage. @param node The node. @param x Column. @param y Row. @return As it. */
kode_status_t kode_stage_set_pos(kode_stage_t *s, uint32_t node, float x, float y);

/** @brief As kstage_node_set_visible(). @param s The stage. @param node The node. @param visible true to show it. @return As it. */
kode_status_t kode_stage_set_visible(kode_stage_t *s, uint32_t node, bool visible);

/** @brief As kstage_node_set_layer(). @param s The stage. @param node The node. @param layer Higher is in front. @return As it. */
kode_status_t kode_stage_set_layer(kode_stage_t *s, uint32_t node, int32_t layer);

/** @brief As kstage_node_set_parent(). @param s The stage. @param node The node. @param parent The parent, or KSTAGE_NODE_NONE. @return As it. */
kode_status_t kode_stage_set_parent(kode_stage_t *s, uint32_t node, uint32_t parent);

/**
 * @brief As kstage_node_set_scale(). A circle scaled by two scales is an
 *        ellipse; like a rectangle it turns by the nearest quarter turn.
 * @param s    The stage.
 * @param node The node.
 * @param sx   Across: 1 for its own width.
 * @param sy   Down: 1 for its own height.
 * @return As it.
 */
kode_status_t kode_stage_set_scale(kode_stage_t *s, uint32_t node, float sx, float sy);

/** @brief As kstage_node_set_mirror(). @param s The stage. @param node The node. @param across Left for right. @param down Top for bottom. @return As it. */
kode_status_t kode_stage_set_mirror(kode_stage_t *s, uint32_t node, bool across, bool down);

/**
 * @brief Turn a node about its centre: a sprite or a label by its angle
 *        itself, any other node by the nearest quarter turn.
 * @param s    The stage.
 * @param node The node.
 * @param deg  Degrees clockwise, finite.
 * @return As kstage_node_set_turn().
 */
kode_status_t kode_stage_set_turn(kode_stage_t *s, uint32_t node, float deg);

/** @brief As kstage_node_set_opacity(). @param s The stage. @param node The node. @param opacity 0 to KSTAGE_OPAQUE. @return As it. */
kode_status_t kode_stage_set_opacity(kode_stage_t *s, uint32_t node, uint8_t opacity);

/** @brief As kstage_node_set_rgb(). @param s The stage. @param node The node. @param rgb 0xRRGGBB. @return As it. */
kode_status_t kode_stage_set_rgb(kode_stage_t *s, uint32_t node, uint32_t rgb);

/** @brief As kstage_node_set_size(). @param s The stage. @param node A rectangle or a line. @param w Width or run across. @param h Height or run down. @return As it. */
kode_status_t kode_stage_set_shape(kode_stage_t *s, uint32_t node, float w, float h);

/**
 * @brief As kstage_node_set_radius(): a circle's radius, or a rectangle's
 *        corners - 0 a plain fill, more one blend of a shared mask.
 * @param s    The stage.
 * @param node A circle or a rectangle.
 * @param r    The radius.
 * @return As it.
 */
kode_status_t kode_stage_set_radius(kode_stage_t *s, uint32_t node, float r);

/**
 * @brief As kstage_node_set_texture(), in the engine's table.
 * @param s    The stage.
 * @param node A sprite.
 * @param id   A texture of the engine's table; its reference is taken over.
 * @param ox   Columns from the position to the texture's left edge.
 * @param oy   Rows from the position to the texture's top edge.
 * @return As kstage_node_set_texture(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_set_texture(kode_stage_t *s, uint32_t node, uint32_t id, int32_t ox, int32_t oy);

/**
 * @brief As kstage_node_set_frame(), in the engine's table: a sprite's cut
 *        and the frame it shows. A frame drawn plain or through the scratch
 *        picture reads its part of the texture in place; one the CPU turns is
 *        a block keyed by its frame, drawn again when the frame changes.
 * @param s     The stage.
 * @param node  A sprite.
 * @param cols  Frames across.
 * @param rows  Frames down.
 * @param frame The frame shown.
 * @return As kstage_node_set_frame(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_set_frame(kode_stage_t *s, uint32_t node, uint32_t cols, uint32_t rows, uint32_t frame);

/**
 * @brief As kstage_node_set_mask(): a label's mask, which its owner keeps
 *        alive while the label shows it and while a frame names it.
 * @param s    The stage.
 * @param node A label.
 * @param m    The coverage, by reference; NULL for none.
 * @param ox   Columns from the position to the mask's left edge.
 * @param oy   Rows from the position to the mask's top edge.
 * @return As kstage_node_set_mask(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_set_mask(kode_stage_t *s, uint32_t node, const kstage_mask_t *m, int32_t ox, int32_t oy);

/**
 * @brief As kstage_node_set_clip().
 * @param s    The stage.
 * @param node A group.
 * @param clip true to cut its children to its box.
 * @return As kstage_node_set_clip(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_set_clip(kode_stage_t *s, uint32_t node, bool clip);

/**
 * @brief As kstage_node_set_touch().
 * @param s     The stage.
 * @param node  The node.
 * @param takes false to let a touch through to what lies under it.
 * @return As kstage_node_set_touch(); KODE_DENIED for a NULL stage.
 */
kode_status_t kode_stage_set_touch(kode_stage_t *s, uint32_t node, bool takes);

/** @brief As kstage_node_set_canvas(). @param s The stage. @param node A canvas. @param c Its owner's pixels. @return As it. */
kode_status_t kode_stage_set_canvas(kode_stage_t *s, uint32_t node, const kstage_canvas_t *c);

/** @brief As kstage_node_redraw(). @param s The stage. @param node A canvas. @return As it. */
kode_status_t kode_stage_redraw(kode_stage_t *s, uint32_t node);

/**
 * @brief The engine's PSRAM copy of a glyph image in flash, made the first
 *        time it is asked for and kept for the engine's life.
 * @param e      The engine.
 * @param key    The image's address: the key a second ask finds it by.
 * @param a8     Its coverage in flash.
 * @param w      Width, 1 to KSTAGE_SIDE_MAX.
 * @param h      Height, 1 to KSTAGE_SIDE_MAX.
 * @param stride Bytes from a row to the next, @p w or more.
 * @param out    Receives the copy as a mask for kstage_node_set_mask().
 * @return KODE_OK; KODE_NO_RESOURCES with no PSRAM or the glyph part full
 *         (logged once with the bytes asked); KODE_DENIED for a bad argument.
 */
kode_status_t kode_stage_glyph(kode_stages_t *e, const void *key, const uint8_t *a8, uint32_t w,
                               uint32_t h, uint32_t stride, kstage_mask_t *out);

/** @brief One stage of a frame and the passes it may take. */
typedef struct {
    kode_stage_t *stage;  /**< The stage; the first part is the app's and may be of any size. */
    uint16_t      budget; /**< Its passes at most; past them the frame is refused with KODE_STAGE_WHY_PASSES. */
} kode_stage_part_t;

/**
 * @brief A frame of up to KODE_STAGE_FRAME_PARTS stages: their passes, or why there is none.
 *
 * Each part's stage is drawn in turn: the first part's background is
 * filled in the rows its later passes do not cover whole (a fill, or a
 * picture with no alpha landed at full opacity, writes its block whatever is
 * under it; such blocks that meet across the stage's width cover their rows
 * together; the rows left are filled in up to four runs, the last reaching
 * down to the last row left), then every draw item lands as one pass or a few:
 * a fill; a blend of a shared mask for a rectangle that is rounded or not
 * opaque; a blend of a texture, a label's held mask, a node's block or a
 * canvas's copy, RGB565 or BGRA8888 with its own alpha; or a copy
 * into the scratch picture - scaled, quarter-turned, mirrored - and a blend of
 * what it wrote, in two parts along a side whose part on the stage, widened
 * to what the copy cuts, is longer than KDRV_COMPOSE_SIDE_MAX. A copy scales
 * by the most sixteenths that do not land it past its box, so it may land up
 * to a sixteenth of its source short of the box's far edges. At a scale that
 * is no whole number, on a side longer than KDRV_COMPOSE_SIDE_MAX that the
 * stage's edge cuts at its near end, the part shown may stop a pixel short
 * of its far end and the scaled pixels inside it may shift by a pixel as the
 * node moves.
 *
 * The first part, the app's, of the glass's size is drawn into the
 * destination; of any other size into the stage's picture, which a last copy
 * scales onto the glass by kstage_fit(), the room round it filled with the
 * background's colour. Every later part is of the glass's size, paints no
 * background (kstage_set_bg_shown() is lowered on it) and is drawn into the
 * destination after the first part's present. One scratch picture serves
 * every part. When any part changed, or kode_stage_redraw_all() asked, every
 * part is drawn whole.
 *
 * A refused frame holds no pass. A frame made lowers every part's changed flag.
 *
 * @param parts The parts, the app's first; all of one engine.
 * @param n     How many, 1 to KODE_STAGE_FRAME_PARTS.
 * @param dst   Where the frame draws.
 * @param out   The frame, filled in: its destination, flip, scratch pictures and passes.
 * @param why   Receives what happened: KODE_STAGE_WHY_SAME when no part
 *              changed; KODE_STAGE_WHY_SIDE also for a later part not of the
 *              glass's size; KODE_STAGE_WHY_PASSES for a part past its budget
 *              or a frame past KDRV_COMPOSE_FRAME_MAX less the spare passes.
 * @return KODE_OK with a frame, or with KODE_STAGE_WHY_SAME and none;
 *         KODE_NO_RESOURCES with KODE_STAGE_WHY_MEMORY; KODE_DENIED for the
 *         other reasons.
 */
kode_status_t kode_stage_frame(const kode_stage_part_t parts[], uint32_t n, const kode_stage_dst_t *dst,
                               kdrv_compose_frame_t *out, kode_stage_why_t *why);

#ifdef __cplusplus
}
#endif

#endif /* KODE_STAGE_H_ */
