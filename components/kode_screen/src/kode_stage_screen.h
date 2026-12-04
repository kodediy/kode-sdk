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
#define KODE_STAGE_REFUSED_GLASS   16U /**< The accelerator's owner refused or failed the frame. */
#define KODE_STAGE_REFUSED_NODE    17U /**< The screen could not take a stage node, its texture or the stage. */
#define KODE_STAGE_REFUSED_LAYER   18U /**< No PSRAM for the widget layer. */

/** @brief Bits of a refusal word under its serial: the reason. */
#define KODE_STAGE_REFUSAL_WHY_BITS 8U
/** @brief Mask of the reason. */
#define KODE_STAGE_REFUSAL_WHY_MASK (((uint32_t)1U << KODE_STAGE_REFUSAL_WHY_BITS) - 1U)

/** @brief A refusal, said once: the same reason in a row is the same refusal. */
typedef struct {
    uint32_t serial; /**< Bumped when a new refusal starts. */
    uint32_t why;    /**< The reason of the last one. */
    bool     on;     /**< It lasts: no frame was shown since. */
} kode_stage_refusal_t;

/**
 * @brief Note a refusal.
 * @param r   The refusal.
 * @param why Its reason: a kode_stage_why_t other than NONE and SAME, or a KODE_STAGE_REFUSED_*.
 * @return true when it is a new one, to be said: none lasted, or one of another reason did.
 */
bool kode_stage_refusal_note(kode_stage_refusal_t *r, uint32_t why);

/**
 * @brief A frame was shown: the refusal that lasted ends.
 * @param r The refusal.
 */
void kode_stage_refusal_clear(kode_stage_refusal_t *r);

/**
 * @brief The refusal as a waiter hears it: its serial over its reason.
 * @param r The refusal.
 * @return The word; 0 for none noted yet.
 */
uint32_t kode_stage_refusal_word(const kode_stage_refusal_t *r);

/**
 * @brief Words for a refusal's reason.
 * @param why The reason, as a refusal word's low byte holds it.
 * @return A phrase, never NULL.
 */
const char *kode_stage_why_text(uint32_t why);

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

/** @brief One place of a screen's stage. */
typedef struct {
    uint32_t node; /**< The stage node there; KSTAGE_NODE_NONE for a free place. */
    uint32_t gen;  /**< The generation the app's side gave it; 0 for a free place. */
} kode_stage_place_t;

/** @brief A kept screen's stage: from khal_alloc_psram(), the Active Object's alone. */
typedef struct {
    kode_stages_t     *e;                        /**< The engine. */
    uint32_t           slot;                     /**< The kept screen it is of. */
    kode_stage_t      *stage;                    /**< The stage; NULL until the first node. */
    uint32_t           w;                        /**< The stage's width, kept until it is made. */
    uint32_t           h;                        /**< Its height. */
    uint32_t           bg_rgb;                   /**< Its background's colour, 0xRRGGBB. */
    uint32_t           bg_tex;                   /**< Its background's texture, one reference held
                                                      until the stage takes it; KSTAGE_TEX_NONE for none. */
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
 * @brief Free a holder: its stage, its nodes and its texture references.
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
 * @brief Add a node at a place, making the stage at the first.
 * @param s      The holder.
 * @param place  Its place, 0 to KSTAGE_NODES_MAX - 1; a free one.
 * @param gen    The generation the app gave it, not 0.
 * @param kind   What it is.
 * @param parent Its parent's handle (kode_stage_node_make()), or 0 for the stage.
 * @param tex    A texture of the engine's table for a sprite or a label, its
 *               reference taken over on every outcome; KSTAGE_TEX_NONE for none.
 * @return KODE_OK; KODE_DENIED for a place held or out of range, a
 *         generation of 0, a parent that names no node of this stage, or a
 *         node or texture the stage refuses; KODE_NO_RESOURCES with no PSRAM
 *         for the stage.
 */
kode_status_t kode_stage_screen_add(kode_stage_screen_t *s, uint32_t place, uint32_t gen, kstage_kind_t kind,
                                    uint32_t parent, uint32_t tex);

/**
 * @brief Apply a property change to the node a handle names.
 *
 * KODE_NODE_PROP_REMOVE removes it and every node under it, and frees their
 * places. Floats travel as their bits (kode_bits_f32()).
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
 *            every outcome; KSTAGE_TEX_NONE for the colour alone.
 * @return KODE_OK; KODE_DENIED for a NULL holder or a texture the stage refuses.
 */
kode_status_t kode_stage_screen_bg_tex(kode_stage_screen_t *s, uint32_t tex);

/**
 * @brief The stage's frame into the panel's back framebuffer, with its flip,
 *        and the widget layer blended whole over it in the frame's last pass.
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
