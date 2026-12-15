/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage_screen.h
 * @brief A kept screen's stage as the Active Object holds it, with no LVGL. Private; never installed.
 *
 * The app's side numbers a screen's stage nodes by place and generation
 * (kode_stage_node_make()); this holds, for each place, the stage node and
 * the generation the app gave it, so a request or a frame's change that names
 * a removed node finds a generation that differs and is dropped. The stage
 * itself is made at the screen's first node; its size and background, set
 * before that, wait for it here.
 *
 * Also here: the refusal a frame is said once with, and the frame of a stage
 * with the widget layer blended over it in the frame's one spare pass.
 */
#ifndef KODE_STAGE_SCREEN_H_
#define KODE_STAGE_SCREEN_H_

#include <stdbool.h>
#include <stdint.h>

#include "kdrv_compose_frame.h"
#include "kode_defs.h"
#include "kode_stage.h"
#include "kqp_signals.h"
#include "kstage_node.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Bits of a texture word that hold its width (KODE_SCREEN_OP_STAGE_ADD's @c num[3]). */
#define KODE_STAGE_TEX_SIDE_BITS 13U
/** @brief Mask of a side. */
#define KODE_STAGE_TEX_SIDE_MASK (((uint32_t)1U << KODE_STAGE_TEX_SIDE_BITS) - 1U)
/** @brief Where the height sits in a texture word. */
#define KODE_STAGE_TEX_H_SHIFT   KODE_STAGE_TEX_SIDE_BITS
/** @brief Where the layout sits in a texture word: its kstage_fmt_t plus one, so 0 is no texture. */
#define KODE_STAGE_TEX_FMT_SHIFT (2U * KODE_STAGE_TEX_SIDE_BITS)
/** @brief Mask of the layout, before it is shifted. */
#define KODE_STAGE_TEX_FMT_MASK  7U

_Static_assert(KSTAGE_TEX_SIDE_MAX <= KODE_STAGE_TEX_SIDE_MASK, "a texture's side fits its bits");
_Static_assert((uint32_t)KSTAGE_FMT_COUNT <= KODE_STAGE_TEX_FMT_MASK, "every layout, plus one, fits its bits");
_Static_assert((KODE_STAGE_TEX_FMT_SHIFT + 3U) < 32U, "a texture word stays a positive int32_t");

/**
 * @brief Why a stage's frame was not shown, as the log says it and a waiter
 *        hears it: a kode_stage_why_t the frame gave, or one of these.
 */
#define KODE_STAGE_REFUSED_GLASS   16U /**< The accelerator's owner refused or failed the frame, or the glass shows no stage. */
#define KODE_STAGE_REFUSED_NODE    17U /**< The screen could not take a stage node, its texture or the stage: no frame's reason. */
#define KODE_STAGE_REFUSED_LAYER   18U /**< No PSRAM for the widget layer, or LVGL did not draw it. */

/**
 * @brief A label's refused text travels apart from the refusal words, as the
 *        bytes its mask asked for (kode_stage_refusal_t.bytes): one larger
 *        than the accelerator reads (kode_stage_tex_ok()), or one no PSRAM
 *        was free for. Both are refused before the old mask goes, so the
 *        label keeps what it showed. This bit set: no PSRAM; clear: too large.
 */
#define KODE_STAGE_TEXT_NO_MEMORY  0x80000000U
/** @brief The mask's bytes under KODE_STAGE_TEXT_NO_MEMORY. */
#define KODE_STAGE_TEXT_BYTES_MASK 0x7FFFFFFFU

/** @brief Bits of a refusal word under its serial: the reason. */
#define KODE_STAGE_REFUSAL_WHY_BITS 8U
/** @brief Mask of the reason. */
#define KODE_STAGE_REFUSAL_WHY_MASK (((uint32_t)1U << KODE_STAGE_REFUSAL_WHY_BITS) - 1U)

/**
 * @brief The refusals of a glass, each said once.
 *
 * A frames' refusal lasts until a frame is shown: the same reason in a row
 * is the same refusal, and a new reason replaces it. A refused node
 * (KODE_STAGE_REFUSED_NODE) is a refusal of its own each time, kept apart
 * and leaving the frames' refusal as it was. An answer carries one word: a
 * refused node's first, given once, then the frames' refusal's at the next
 * answer, so neither hides the other. A label's refused text is no word: it
 * travels in @c bytes.
 */
typedef struct {
    uint32_t serial; /**< The number of the last refusal noted. */
    uint32_t why;    /**< The reason of the frames' refusal. */
    bool     on;     /**< The frames' refusal lasts: no frame was shown since. */
    uint32_t told;   /**< The frames' refusal's word: given at every answer while it lasts,
                          once more after; 0 for none. */
    uint32_t once;   /**< The last refused node's word, given by the next answer alone; 0 for none. */
    uint32_t bytes;  /**< The mask the last refused label text asked for, bytes, with
                          KODE_STAGE_TEXT_NO_MEMORY for its cause; kept apart from @c told
                          until an answer takes it, so a later refusal cannot hide it; 0 for none. */
} kode_stage_refusal_t;

/**
 * @brief Whether a reason is a frame's: its frame was not shown.
 * @param why The reason, as a refusal word's low byte holds it.
 * @return false for KODE_STAGE_REFUSED_NODE.
 */
bool kode_stage_refusal_is_frame(uint32_t why);

/**
 * @brief Note a refusal.
 * @param r   The refusals.
 * @param why Its reason: a kode_stage_why_t other than NONE and SAME, or a KODE_STAGE_REFUSED_*.
 * @return true when it is a new one, to be said: a refused node, no frames'
 *         refusal lasting, or one of another reason.
 */
bool kode_stage_refusal_note(kode_stage_refusal_t *r, uint32_t why);

/**
 * @brief A frame was shown: the frames' refusal that lasted ends.
 * @param r The refusals.
 */
void kode_stage_refusal_clear(kode_stage_refusal_t *r);

/**
 * @brief The word a frame's answer carries: a refusal's serial over its
 *        reason. A refused node's word comes first and once; else the
 *        frames' refusal's word, given at every answer while it lasts (a
 *        waiter tells it from a new one by the same word) and once more
 *        after a frame was shown.
 * @param r The refusals.
 * @return The word; 0 for none.
 */
uint32_t kode_stage_refusal_answer(kode_stage_refusal_t *r);

/**
 * @brief Keep a label's refused text for the next answer, apart from the
 *        refusal words: the frames' refusal and a refused node are heard as
 *        they would be without it. A later one replaces it.
 * @param r         The refusals.
 * @param w         The mask's width, 1 or more.
 * @param h         Its height, 1 or more; w * h is cut to KODE_STAGE_TEXT_BYTES_MASK.
 * @param no_memory true when no PSRAM was free for it; false when it is too large.
 * @return The mask's bytes.
 */
uint32_t kode_stage_refusal_text(kode_stage_refusal_t *r, uint32_t w, uint32_t h, bool no_memory);

/**
 * @brief Take the refused text kept for this answer.
 * @param r The refusals.
 * @return Its mask's bytes with KODE_STAGE_TEXT_NO_MEMORY for its cause; 0
 *         for none. The next take gives 0 until another is kept.
 */
uint32_t kode_stage_refusal_text_take(kode_stage_refusal_t *r);

/**
 * @brief Words for a refusal's reason.
 * @param why The reason, as a refusal word's low byte holds it.
 * @return A phrase, never NULL.
 */
const char *kode_stage_why_text(uint32_t why);

/**
 * @brief What a step cost the frames' pace (kode_look_pace_note()).
 *
 * The wait for the flip before it is the panel's, not the step's.
 *
 * @param why   What the stage said of its frame.
 * @param build Microseconds the step spent before the accelerator: the layer and the passes.
 * @param run   Microseconds the accelerator spent in the passes.
 * @return 0 for a step where nothing changed, which fits any pace; else @p build plus @p run.
 */
uint32_t kode_stage_step_cost(kode_stage_why_t why, uint32_t build, uint32_t run);

/**
 * @brief Whether a back-off still holds.
 * @param until When it ends, khal_time_us() cut to 32 bits.
 * @param now   Now, the same way.
 * @return true before @p until; wraps as the clock does.
 */
bool kode_stage_held(uint32_t until, uint32_t now);

/**
 * @brief A texture word: a texture's size and layout as a request carries them.
 * @param w   Width, 1 to KSTAGE_TEX_SIDE_MAX.
 * @param h   Height, 1 to KSTAGE_TEX_SIDE_MAX.
 * @param fmt Its layout.
 * @return The word; never 0.
 */
uint32_t kode_stage_tex_word(uint32_t w, uint32_t h, kstage_fmt_t fmt);

/**
 * @brief Take a texture word apart.
 * @param word The word.
 * @param w    Out: the width.
 * @param h    Out: the height.
 * @param fmt  Out: the layout.
 * @return false for 0, no texture, and for a layout there is none of; the outs are then untouched.
 */
bool kode_stage_tex_unword(uint32_t word, uint32_t *w, uint32_t *h, kstage_fmt_t *fmt);

/**
 * @brief A texture of the engine's table with one reference for the caller:
 *        the one held under @p key, or @p pixels added under it.
 * @param e      The engine.
 * @param key    The file's path; "" or NULL for an anonymous texture.
 * @param pixels The decoded pixels from khal_alloc_psram(), taken on every
 *               outcome; NULL to take the one held under @p key.
 * @param word   Their size and layout, a texture word.
 * @param id     Receives the texture; KSTAGE_TEX_NONE on a refusal.
 * @return KODE_OK; KODE_DENIED for a NULL engine, a key held by none with no
 *         pixels, or pixels the table refuses; KODE_NO_RESOURCES when it is full.
 */
kode_status_t kode_stage_screen_tex(kode_stages_t *e, const char *key, void *pixels, uint32_t word,
                                    uint32_t *id);

/**
 * @brief One place of a screen's stage.
 *
 * A place whose node the stage refused stays the app's, reserved: its
 * generation set, no node, and the texture it was added with still held, so
 * the engine's table holds every texture the app's side counts held and a
 * later node of the same file shows. It is freed by the handle's removal, by
 * its parent's (the handle it was added under or set to), by an add at the
 * same place, which the app makes only after freeing it, and with its screen.
 * A held node set under a reserved handle is refused with it: its node and
 * every node under it leave the stage and their places are reserved, and
 * they stay reserved wherever they are set afterwards.
 */
typedef struct {
    uint32_t               node;   /**< The stage node there; KSTAGE_NODE_NONE for a free or a reserved place. */
    uint32_t               gen;    /**< The generation the app's side gave it; 0 for a free place. */
    struct kode_canvasbuf *canvas; /**< A stage canvas's pixels, freed with the place; NULL for none. */
    uint32_t               tex;    /**< A reserved place's texture, one reference held; KSTAGE_TEX_NONE otherwise. */
    uint32_t               parent; /**< A reserved place's parent's handle as the app gave it; 0 for the stage. */
    uint8_t               *mask;   /**< A label's mask, from khal_alloc_psram(), which its node shows; freed
                                        by the label's next text, with the place and with the holder;
                                        NULL for none. */
} kode_stage_place_t;

/**
 * @brief A kept screen's stage: from khal_alloc_psram(), made by the app's
 *        side with the screen and the Active Object's alone once posted.
 */
typedef struct kode_stage_screen {
    kode_stages_t     *e;                        /**< The engine. */
    uint32_t           slot;                     /**< The kept screen it is of. */
    kode_stage_t      *stage;                    /**< The stage; NULL until the first node. */
    uint32_t           w;                        /**< The stage's width, kept until it is made. */
    uint32_t           h;                        /**< Its height. */
    uint32_t           bg_rgb;                   /**< Its background's colour, 0xRRGGBB. */
    uint32_t           bg_tex;                   /**< Its background's texture as the app last set it, one
                                                      reference held until another is set or the holder
                                                      goes, the stage holding its own; KSTAGE_TEX_NONE for none. */
    kode_stage_place_t place[KSTAGE_NODES_MAX];  /**< Each place's node. */
} kode_stage_screen_t;

/**
 * @brief Hold a kept screen's stage, with no stage yet.
 * @param e    The engine.
 * @param slot The kept screen.
 * @param w    The stage's width until it is set: the glass's.
 * @param h    Its height.
 * @return The holder; NULL for a NULL engine or with no PSRAM.
 */
kode_stage_screen_t *kode_stage_screen_make(kode_stages_t *e, uint32_t slot, uint32_t w, uint32_t h);

/**
 * @brief Free a holder: its stage, its nodes, its canvases' pixels and its texture references.
 *
 * A texture another screen's node shows stays in the engine's table.
 *
 * @param s The holder; NULL does nothing.
 */
void kode_stage_screen_free(kode_stage_screen_t *s);

/**
 * @brief The stage, once its first node made it.
 * @param s The holder; may be NULL.
 * @return The stage; NULL before the first node, and for a NULL holder.
 */
kode_stage_t *kode_stage_screen_stage(const kode_stage_screen_t *s);

/**
 * @brief Whether the stage's next frame is owed: it changed, or is to be drawn whole.
 * @param s The holder; may be NULL.
 * @return false with no stage.
 */
bool kode_stage_screen_owed(const kode_stage_screen_t *s);

/**
 * @brief Whether a shown screen's stage is owed a frame.
 * @param s       The screen's holder; may be NULL.
 * @param staging The glass is the stage's (kscreen_stage_take()).
 * @param layer   The widget layer is owed a draw.
 * @param framed  The last frame drawn is this stage's.
 * @return false with no stage; true when the glass is not taken yet, the
 *         layer or the stage changed, or another stage drew the glass last.
 */
bool kode_stage_screen_wants_frame(const kode_stage_screen_t *s, bool staging, bool layer, bool framed);

/**
 * @brief Add a node at a place, making the stage at the first.
 * @param s      The holder.
 * @param place  Its place, 0 to KSTAGE_NODES_MAX - 1; a free one.
 * @param gen    The generation the app gave it, not 0.
 * @param kind   What it is.
 * @param parent Its parent's handle (kode_stage_node_make()), or 0 for the stage.
 * @param tex    A texture of the engine's table for a sprite, its reference
 *               taken over on every outcome; KSTAGE_TEX_NONE for none.
 * @return KODE_OK; KODE_DENIED for a place held or out of range, a
 *         generation of 0, a parent that names no node of this stage, or a
 *         node or texture the stage refuses; KODE_NO_RESOURCES with no PSRAM
 *         for the stage. A node refused at a free place leaves it reserved
 *         with @p tex (kode_stage_place_t); a reserved place is freed first.
 */
kode_status_t kode_stage_screen_add(kode_stage_screen_t *s, uint32_t place, uint32_t gen, kstage_kind_t kind,
                                    uint32_t parent, uint32_t tex);

/**
 * @brief Apply a property change to the node a handle names.
 *
 * KODE_NODE_PROP_REMOVE removes it and every node under it, and frees their
 * places, reserved ones included. Of a reserved place only REMOVE, which
 * frees it, and PARENT, which it keeps, are taken. Floats travel as their
 * bits (kode_bits_f32()).
 *
 * @param s    The holder.
 * @param node The node's handle, kode_stage_node_make().
 * @param prop A KODE_NODE_PROP_*: VISIBLE, LAYER, REMOVE, POSITION, SIZE,
 *             COLOR, PARENT, SCALE, MIRROR, TURN, OPACITY or RADIUS.
 * @param a    Its first value.
 * @param b    Its second value.
 * @return KODE_OK; KODE_ERROR for a handle of another screen or a
 *         generation that is not the place's, which is dropped with nothing
 *         changed; KODE_DENIED for a property or a value the stage refuses.
 */
kode_status_t kode_stage_screen_set(kode_stage_screen_t *s, uint32_t node, uint32_t prop, int32_t a, int32_t b);

/**
 * @brief Give a label the mask of its text, held by the label's place: the
 *        mask it showed is taken off its node and freed before the new one
 *        is set. None of the engine's textures is taken.
 *
 * A new mask the stage refuses leaves the label showing no text, never the
 * old one, with no offset. The place frees its mask with the label's next
 * text, the label's removal, its parent's, and the holder
 * (kode_stage_screen_free()); each comes between frames, when no frame
 * names it (kode_stage.h).
 *
 * The mask is drawn with its corner at (@p ox, @p oy) from the label's
 * position, which is the text's origin (kstage_node_set_mask()): the node,
 * and so its children, stay where the app put them.
 *
 * @param s    The holder.
 * @param node The label's handle, kode_stage_node_make().
 * @param mask @p w by @p h bytes of coverage, rows @p w bytes apart, from
 *             khal_alloc_psram(), taken on every outcome; NULL for an empty
 *             text, which draws nothing.
 * @param w    Its width, 1 to KSTAGE_SIDE_MAX.
 * @param h    Its height, likewise.
 * @param ox   The mask's left edge from the text's origin, 0 or less.
 * @param oy   Its top edge, likewise.
 * @return KODE_OK; KODE_ERROR for a handle dropped as kode_stage_screen_set()
 *         drops one; KODE_DENIED for a node that is no label, or a mask the
 *         stage refuses, the label then showing nothing.
 */
kode_status_t kode_stage_screen_label(kode_stage_screen_t *s, uint32_t node, uint8_t *mask, uint32_t w,
                                      uint32_t h, int32_t ox, int32_t oy);

/**
 * @brief Whether a handle names a label of the holder's stage.
 * @param s    The holder; may be NULL.
 * @param node The handle.
 * @return true when it does.
 */
bool kode_stage_screen_is_label(const kode_stage_screen_t *s, uint32_t node);

/**
 * @brief Give a stage canvas node its pixels, read under the canvases' lock
 *        (kode_canvasbuf_hold()); they are freed with the node's place.
 * @param s     The holder.
 * @param place The node's place, held by a canvas node with no pixels yet.
 * @param b     The pixels, kode_canvasbuf_open() under the node's handle;
 *              taken on every outcome, freed on a refusal.
 * @return KODE_OK; KODE_DENIED for a NULL argument, a free place or a node
 *         that refuses them.
 */
kode_status_t kode_stage_screen_canvas(kode_stage_screen_t *s, uint32_t place, struct kode_canvasbuf *b);

/**
 * @brief Mark for the next frame each stage canvas drawn on since the last
 *        look (kode_canvasbuf_take_dirty()): only those are copied again.
 * @param s The holder; may be NULL.
 */
void kode_stage_screen_canvases(const kode_stage_screen_t *s);

/**
 * @brief Set the stage's size; kept for the stage when it is not made yet.
 * @param s The holder.
 * @param w Width, 1 to KSTAGE_SIDE_MAX.
 * @param h Height, 1 to KSTAGE_SIDE_MAX.
 * @return KODE_OK; KODE_DENIED for a size out of range.
 */
kode_status_t kode_stage_screen_size(kode_stage_screen_t *s, uint32_t w, uint32_t h);

/**
 * @brief Set the stage's background colour, kept likewise.
 * @param s   The holder.
 * @param rgb 0xRRGGBB.
 * @return KODE_OK; KODE_DENIED for a NULL holder.
 */
kode_status_t kode_stage_screen_bg_rgb(kode_stage_screen_t *s, uint32_t rgb);

/**
 * @brief Set the stage's background texture, kept likewise.
 * @param s   The holder.
 * @param tex A texture of the engine's table, its reference taken over on
 *            every outcome: kept by the holder until another is set, also
 *            when the stage refuses it; a mask, or an id the table lacks,
 *            is given back and not kept. KSTAGE_TEX_NONE for the colour alone.
 * @return KODE_OK; KODE_DENIED for a NULL holder or a texture the stage refuses.
 */
kode_status_t kode_stage_screen_bg_tex(kode_stage_screen_t *s, uint32_t tex);

/**
 * @brief The stage's background texture as the app last set it: the
 *        screen's picture, which the page draws when the stage does not.
 * @param s The holder; may be NULL.
 * @return The texture, valid while it stays set; NULL for none and for a NULL holder.
 */
const kstage_tex_t *kode_stage_screen_bg_pic(const kode_stage_screen_t *s);

/**
 * @brief Whether a widget over the stage takes a finger landing at a glass point.
 * @param ctx What the caller handed with the callback.
 * @param x   The point's column on the glass.
 * @param y   Its row.
 * @return true when a widget takes it.
 */
typedef bool (*kode_stage_widget_at_t)(const void *ctx, int32_t x, int32_t y);

/**
 * @brief The stage node at a glass point, as the app holds it.
 *
 * The point goes from glass pixels to stage pixels by the fit a frame puts
 * the stage on the glass with (kstage_fit(), kstage_to_stage()), and
 * kstage_hit() finds the node drawn in the pixel there.
 *
 * @param s       The shown screen's holder; NULL for none.
 * @param gx      The point's column on the glass.
 * @param gy      Its row.
 * @param glass_w The glass's width.
 * @param glass_h Its height.
 * @return The node's handle, kode_stage_node_make() of its screen, the
 *         generation the app gave it and its place; 0 for none: no stage, a
 *         point beside the stage's picture, or no shown node there.
 */
uint32_t kode_stage_screen_hit(const kode_stage_screen_t *s, int32_t gx, int32_t gy, uint32_t glass_w,
                              uint32_t glass_h);

/**
 * @brief The stage node a touch sample lands on, as the app holds it.
 *
 * A landing is a sample pressed whose last one was not: the travel and the
 * lift land on nothing, and remote samples count as a thumb's. On a landing
 * the widget layer is asked first; when it takes the point nothing more is
 * done. Else kode_stage_screen_hit() finds the node at the point.
 *
 * @param s           The shown screen's holder; NULL for none.
 * @param t           The sample.
 * @param was_pressed The sample before it was pressed.
 * @param widget_at   The widget layer, asked only on a landing.
 * @param ctx         Handed to @p widget_at.
 * @param glass_w     The glass's width.
 * @param glass_h     Its height.
 * @return The node's handle, kode_stage_node_make() of its screen, the
 *         generation the app gave it and its place; 0 for none: no landing,
 *         no stage, a widget took it, a point beside the stage's picture, or
 *         no shown node there.
 */
uint32_t kode_stage_screen_touched(const kode_stage_screen_t *s, TouchEvt const *t, bool was_pressed,
                                   kode_stage_widget_at_t widget_at, const void *ctx, uint32_t glass_w,
                                   uint32_t glass_h);

/** @brief Where a touch sample meets the glass, for kode_stage_screen_touch(). */
typedef struct {
    bool                   open;        /**< The glass shows the app's screens.           */
    bool                   parked;      /**< The glass is dark; a finger only wakes it.   */
    bool                   staging;     /**< The stage draws the glass (kscreen_stage_take()). */
    bool                   was_pressed; /**< The sample before this one was pressed.      */
    kode_stage_widget_at_t widget_at;   /**< The widget layer.                            */
    const void            *ctx;         /**< Handed to widget_at.                         */
    uint32_t               glass_w;     /**< The glass's width.                           */
    uint32_t               glass_h;     /**< Its height.                                  */
} kode_stage_glass_t;

/**
 * @brief Send KODE_EVENT_NODE_TOUCHED for a touch sample that lands on a
 *        stage node of the shown screen, with the sample's point in glass
 *        pixels; called with every sample, before the widget layer reads it.
 * @param s The shown screen's holder; NULL for none.
 * @param t The sample.
 * @param g The glass: nothing is sent while it is closed, parked, or not the
 *          stage's (LVGL shows the page alone and no node is seen).
 * @return true when the event was queued.
 */
bool kode_stage_screen_touch(const kode_stage_screen_t *s, TouchEvt const *t, const kode_stage_glass_t *g);

/**
 * @brief The stage's frame into the panel's back framebuffer, with its flip,
 *        and the widget layer blended whole over it in the frame's last pass.
 *
 * The stage is the frame's one part, the app's, with KODE_STAGE_APP_PASSES
 * passes at most.
 *
 * @param s      The holder.
 * @param layer  The widget layer: BGRA8888 of the glass's size; NULL for none.
 * @param glass_w The glass's width.
 * @param glass_h Its height.
 * @param out    The frame, filled in.
 * @param why    Receives what kode_stage_frame() said.
 * @return As kode_stage_frame(); KODE_DENIED with KODE_STAGE_WHY_ARGS for a
 *         holder with no stage or a layer of another size.
 */
kode_status_t kode_stage_screen_frame(kode_stage_screen_t *s, const kdrv_compose_pic_t *layer, uint32_t glass_w,
                                      uint32_t glass_h, kdrv_compose_frame_t *out, kode_stage_why_t *why);

#ifdef __cplusplus
}
#endif

#endif /* KODE_STAGE_SCREEN_H_ */
