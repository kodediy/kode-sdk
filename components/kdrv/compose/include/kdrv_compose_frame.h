/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_compose_frame.h
 * @brief A frame of accelerator passes: its layout, and whether it may run, with no accelerator.
 */
#ifndef KDRV_COMPOSE_FRAME_H_
#define KDRV_COMPOSE_FRAME_H_

#include <stdbool.h>
#include <stdint.h>

#include "kdrv_compose.h"
#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The most passes a frame holds: a background, a pass for each of a stage's
 * 256 nodes and a widget layer, with room for the four strips and the scale
 * of a present.
 */
#define KDRV_COMPOSE_FRAME_MAX     264U

#define KDRV_COMPOSE_TO_PIC        0U       /**< A frame writes the picture @c dst. */
#define KDRV_COMPOSE_TO_BACK       1U       /**< A frame writes the panel's back framebuffer. */
#define KDRV_COMPOSE_NO_PASS       0xFFFFU  /**< An answer that names no pass: the frame's own. */

/** @brief Why a frame was refused or stopped, as its answer says. */
typedef enum {
    KDRV_COMPOSE_WHY_NONE = 0,  /**< Every pass ran. */
    KDRV_COMPOSE_WHY_COUNT,     /**< More passes than KDRV_COMPOSE_FRAME_MAX. */
    KDRV_COMPOSE_WHY_DST,       /**< The destination is no picture a pass writes, or the
                                     panel gives no back framebuffer. */
    KDRV_COMPOSE_WHY_FLIP,      /**< A flip asked of a frame that does not write the back
                                     framebuffer, or with no event to carry it. */
    KDRV_COMPOSE_WHY_KIND,      /**< A pass of no kind there is. */
    KDRV_COMPOSE_WHY_SRC,       /**< The source is no picture that can be read. */
    KDRV_COMPOSE_WHY_FORMAT,    /**< A source format the kind of pass does not take. */
    KDRV_COMPOSE_WHY_SAME,      /**< The source is the destination. */
    KDRV_COMPOSE_WHY_BOX,       /**< The source block is empty or outside its picture. */
    KDRV_COMPOSE_WHY_CLIP,      /**< The clip is empty or outside the destination. */
    KDRV_COMPOSE_WHY_SCALE,     /**< A scale outside KDRV_COMPOSE_SCALE_MIN..._MAX. */
    KDRV_COMPOSE_WHY_TURN,      /**< A turn past three, or a flag the kind does not take. */
    KDRV_COMPOSE_WHY_GLASS,     /**< The glass is read and there is no frame on it. */
    KDRV_COMPOSE_WHY_REFUSED,   /**< The accelerator refused the pass, or gave no client. */
    KDRV_COMPOSE_WHY_ASLEEP,    /**< The glass is asleep: nothing more runs. */
    KDRV_COMPOSE_WHY_BUSY       /**< Frames waited already as many as can wait. */
} kdrv_compose_why_t;

/**
 * @brief A frame: passes run in order into one destination, then perhaps a flip.
 *
 * A PSRAM block of its asker's. It goes to the accelerator's owner with the
 * request and comes back with the answer, which the owner writes into
 * @c done, @c failed, @c why and @c owed.
 */
typedef struct kdrv_compose_frame {
    kdrv_compose_pic_t  dst;     /**< The picture written, with KDRV_COMPOSE_TO_PIC. */
    uint16_t            count;   /**< Passes in @c pass. */
    uint8_t             to;      /**< KDRV_COMPOSE_TO_PIC or KDRV_COMPOSE_TO_BACK. */
    bool                flip;    /**< With KDRV_COMPOSE_TO_BACK: once every pass ran, the
                                      panel shows the back framebuffer at its next refresh. */
    uint16_t            done;    /**< Answer: passes run. */
    uint16_t            failed;  /**< Answer: the pass refused or stopped, or KDRV_COMPOSE_NO_PASS. */
    uint8_t             why;     /**< Answer: a kdrv_compose_why_t. */
    bool                owed;    /**< Answer: a flip was handed to the panel, and its completion
                                      is to be waited for before the back framebuffer is drawn
                                      again. */
    uint32_t            us;      /**< Answer: microseconds inside the accelerator's passes. */
    kdrv_compose_pass_t pass[KDRV_COMPOSE_FRAME_MAX];  /**< The passes. */
} kdrv_compose_frame_t;

/**
 * @brief Whether one pass may run into @p dst, and why not.
 * @param dst   The frame's destination.
 * @param pass  The pass.
 * @param glass The frame on the glass, for a pass that reads it; NULL when there is none.
 * @param why   Receives the reason; KDRV_COMPOSE_WHY_NONE when it may.
 * @return KODE_OK; KODE_NO_RESOURCES for a pass that reads the glass with none
 *         on it; KODE_DENIED for any other reason, NULL arguments included.
 */
kode_status_t kdrv_compose_pass_check(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                                      const kdrv_compose_pic_t *glass, kdrv_compose_why_t *why);

/**
 * @brief Whether a whole frame may run: every pass checked before any runs.
 * @param frame The frame.
 * @param dst   Its destination as it will be written: @c frame->dst, or the
 *              panel's back framebuffer as a picture.
 * @param glass The frame on the glass; NULL when there is none.
 * @param bad   Receives the first pass refused, or KDRV_COMPOSE_NO_PASS.
 * @param why   Receives the reason.
 * @return As kdrv_compose_pass_check(); KODE_DENIED also for a NULL frame, too
 *         many passes, a destination no pass writes, and a flip of a frame that
 *         does not write the back framebuffer.
 */
kode_status_t kdrv_compose_frame_check(const kdrv_compose_frame_t *frame,
                                       const kdrv_compose_pic_t *dst,
                                       const kdrv_compose_pic_t *glass, uint16_t *bad,
                                       kdrv_compose_why_t *why);

/**
 * @brief Set a pass's clip to the whole block it lands as, for a pass that lands whole or not at all.
 *
 * A clip outside the destination is refused by the check, so the pass is
 * never cut. Reads the kind, @c x, @c y, @c from, the scales and the turn.
 *
 * @param pass The pass.
 * @return false, with the clip empty, when the block lands left of or above
 *         the destination's corner, or lands empty.
 */
bool kdrv_compose_pass_whole(kdrv_compose_pass_t *pass);

#ifdef __cplusplus
}
#endif

#endif /* KDRV_COMPOSE_FRAME_H_ */
