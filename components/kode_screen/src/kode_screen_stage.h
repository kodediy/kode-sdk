/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_screen_stage.h
 * @brief The glass's part in a screen's stage: its requests, the frames it
 *        draws through kscreen, their pace and their refusals. Private; the
 *        standard layer's Active Object alone calls it, from its own thread.
 *
 * kode_screen.c keeps the screens and what LVGL draws: it hands each call
 * here the shown screen's stage, and whether LVGL shows anything over it.
 */
#ifndef KODE_SCREEN_STAGE_H_
#define KODE_SCREEN_STAGE_H_

#include <stdbool.h>
#include <stdint.h>

#include "kdrv_compose_frame.h"
#include "kode_look.h"
#include "kode_stage.h"
#include "kode_stage_screen.h"
#include "kqp_signals.h"
#include "kscreen.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief How long the glass waits before it tries a stage again after the
 *        display did not take a frame in time, or PSRAM gave no layer or
 *        frame block, ms.
 */
#define KODE_SCREEN_STAGE_RETRY_MS 1000U

/** @brief The glass's part in the stages: in the glass's own PSRAM block, zeroed, then kode_glass_stage_init(). */
typedef struct {
    kode_stages_t             *stages;  /**< The stages' engine; NULL until the first stage request. */
    kdrv_compose_frame_t      *fr;      /**< The frame block, PSRAM; NULL until the first frame, and
                                         *   after one the accelerator never answered. */
    kscreen_layer_t           *layer;   /**< The widgets over a stage; NULL while none is drawn. */
    kode_look_pace_t           pace;    /**< Refreshes a stage's frame takes. */
    kode_stage_refusal_t       refusal; /**< The refusals said, and the word the next answer carries. */
    const kode_stage_screen_t *framed;  /**< The stage the last frame drew; NULL for none. */
    bool                       redo;    /**< The layer is to be drawn whole: its last draw failed. */
    bool                       held;    /**< A back-off holds the stage's frames until @c until. */
    uint32_t                   until;   /**< When it ends, khal_time_us() cut to 32 bits. */
} kode_glass_stage_t;

/**
 * @brief Start the glass's part: one refresh a frame.
 * @param g The part, zeroed.
 */
void kode_glass_stage_init(kode_glass_stage_t *g);

/**
 * @brief Say a refusal once in the log, and keep it for the next answer.
 * @param g   The part.
 * @param why Its reason (kode_stage_why_text()).
 */
void kode_glass_stage_refuse(kode_glass_stage_t *g, uint32_t why);

/**
 * @brief Apply a stage request to a kept screen's stage: a node, a
 *        property, its size or its background. Made at the screen's first
 *        stage request, the engine at the first of all.
 *
 * The request's pixels are the screen's on every outcome. A refusal is said
 * as a refused node (KODE_STAGE_REFUSED_NODE).
 *
 * @param g    The part.
 * @param held The kept screen's holder; NULL for no screen at the request's slot.
 * @param slot The kept screen's slot.
 * @param r    The request: KODE_SCREEN_OP_STAGE_*.
 */
void kode_glass_stage_request(kode_glass_stage_t *g, kode_stage_screen_t **held, uint32_t slot,
                              KodeScreenReqEvt const *r);

/**
 * @brief Apply a frame's change to a stage node: dropped, and logged at
 *        DEBUG, for a removed node or one of another screen.
 * @param h    The holder of the screen the handle names; may be NULL.
 * @param node The node's handle.
 * @param prop KODE_NODE_PROP_*.
 * @param a    Its first value.
 * @param b    Its second value.
 */
void kode_glass_stage_change(kode_stage_screen_t *h, uint32_t node, uint32_t prop, int32_t a, int32_t b);

/**
 * @brief A holder is about to be freed: the glass forgets it drew it.
 * @param g The part.
 * @param h The holder; may be NULL.
 */
void kode_glass_stage_forget(kode_glass_stage_t *g, const kode_stage_screen_t *h);

/**
 * @brief After every step of the Active Object: the glass taken for a
 *        shown stage before any render pass can draw it, or given back when
 *        the shown screen has none, and whether a stage frame is owed.
 *
 * A shown stage the glass cannot draw (turned, one framebuffer, a build
 * without CONFIG_KODE_COMPOSE, a lost frame) is refused once with
 * KODE_STAGE_REFUSED_GLASS, and LVGL keeps the glass.
 *
 * @param g    The part.
 * @param k    The renderer.
 * @param h    The shown screen's holder; NULL for none or no stage.
 * @param open The glass is open.
 * @return true when a frame is to be armed.
 */
bool kode_glass_stage_owe(kode_glass_stage_t *g, kscreen_t *k, const kode_stage_screen_t *h, bool open);

/**
 * @brief Draw the shown stage, with LVGL's widgets over it, and show it:
 *        one frame, run while the step waits for it (kscreen_stage_frame()).
 *
 * A frame the stage or the display refuses leaves the glass as it was, is
 * said once and is tried again: at the next frame for the stage's own
 * reasons, after KODE_SCREEN_STAGE_RETRY_MS for the display's or for want of
 * PSRAM. A frame that never ends gives the glass back to LVGL for the boot.
 * A step that shows a frame, or finds nothing changed, paces the next.
 *
 * @param g     The part.
 * @param k     The renderer.
 * @param h     The shown screen's holder; NULL for none.
 * @param layer The shown screen shows something LVGL draws.
 * @param scr   Its LVGL screen.
 */
void kode_glass_stage_present(kode_glass_stage_t *g, kscreen_t *k, kode_stage_screen_t *h, bool layer,
                              lv_obj_t *scr);

/**
 * @brief Give the glass back to LVGL, the layer freed and the pace and
 *        refusal of the stage reset.
 * @param g The part.
 * @param k The renderer.
 */
void kode_glass_stage_leave(kode_glass_stage_t *g, kscreen_t *k);

/**
 * @brief The refusal word a frame's answer carries (kode_stage_refusal_answer()).
 * @param g     The part.
 * @param bytes Out: the mask the last label text refused since the last answer
 *              asked for, bytes, with KODE_STAGE_TEXT_NO_MEMORY for its cause;
 *              0 for none. Taken: the next answer carries 0 until another.
 * @return The word; 0 for none.
 */
uint32_t kode_glass_stage_answer(kode_glass_stage_t *g, uint32_t *bytes);

/**
 * @brief Refuse a label's text: its mask, @p w by @p h, is larger than the
 *        accelerator reads, or no PSRAM was free for it. Logged with the size
 *        and kept as the bytes the next answer takes (KODE_STAGE_TEXT_NO_MEMORY
 *        for the cause); no refusal word is noted, so the frames' refusal and
 *        a refused node are heard as they would be without it.
 * @param g         The part.
 * @param w         The mask's width, 1 or more; w * h under KODE_STAGE_TEXT_NO_MEMORY.
 * @param h         Its height, 1 or more.
 * @param no_memory true when no PSRAM was free for it; false when it is too large.
 */
void kode_glass_stage_refuse_text(kode_glass_stage_t *g, uint32_t w, uint32_t h, bool no_memory);

/**
 * @brief The frames' period at the stage's pace.
 * @param g The part.
 * @return Microseconds: a refresh, or two to four.
 */
uint32_t kode_glass_stage_period(const kode_glass_stage_t *g);

#ifdef __cplusplus
}
#endif

#endif /* KODE_SCREEN_STAGE_H_ */
