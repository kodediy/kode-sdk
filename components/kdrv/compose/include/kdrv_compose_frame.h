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

/** The nodes of a stage a frame draws, kstage's most. */
#define KDRV_COMPOSE_NODES         256U
/**
 * The passes a frame holds for each node: up to two for an app stage's, one
 * each for the widget stage's and the system stage's.
 */
#define KDRV_COMPOSE_PASSES_PER_NODE 4U
/** The passes a frame holds besides its nodes': the backgrounds, a smaller stage's present and one more pass. */
#define KDRV_COMPOSE_SPARE_PASSES    64U
/** The most passes a frame holds, 1088. */
#define KDRV_COMPOSE_FRAME_MAX ((KDRV_COMPOSE_PASSES_PER_NODE * KDRV_COMPOSE_NODES) + KDRV_COMPOSE_SPARE_PASSES)
/** The most scratch pictures a frame names. */
#define KDRV_COMPOSE_SCRATCH_MAX   8U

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
    KDRV_COMPOSE_WHY_SAME,      /**< The source shares bytes with the picture the pass writes. */
    KDRV_COMPOSE_WHY_BOX,       /**< The source block is empty or outside its picture. */
    KDRV_COMPOSE_WHY_CLIP,      /**< The clip is empty or outside the destination. */
    KDRV_COMPOSE_WHY_SCALE,     /**< A scale outside KDRV_COMPOSE_SCALE_MIN..._MAX. */
    KDRV_COMPOSE_WHY_TURN,      /**< A turn past three, or a flag the kind does not take. */
    KDRV_COMPOSE_WHY_GLASS,     /**< The glass is read and there is no frame on it. */
    KDRV_COMPOSE_WHY_REFUSED,   /**< The accelerator refused the pass, or gave no client. */
    KDRV_COMPOSE_WHY_ASLEEP,    /**< The glass is asleep: nothing more runs. */
    KDRV_COMPOSE_WHY_BUSY,      /**< Frames waited already as many as can wait. */
    KDRV_COMPOSE_WHY_SCRATCH,   /**< More scratch pictures than KDRV_COMPOSE_SCRATCH_MAX, one a
                                     pass cannot write, or one sharing bytes with the
                                     destination, the glass or another scratch picture. */
    KDRV_COMPOSE_WHY_ABANDONED  /**< Its asker gave up waiting: nothing more runs, no flip. */
} kdrv_compose_why_t;

/**
 * @brief A frame: passes run in order into its destination and its scratch pictures, then perhaps a flip.
 *
 * A PSRAM block of its asker's, 56,736 bytes on the P4. It goes to the
 * accelerator's owner with the request and comes back with the answer, which
 * the owner writes into @c done, @c failed, @c why and @c owed. Its scratch pictures are the
 * asker's too, lent with the frame as its sources are: the owner writes them
 * and never frees them, and they hold whatever the last pass left.
 */
typedef struct kdrv_compose_frame {
    kdrv_compose_pic_t  dst;        /**< The picture written, with KDRV_COMPOSE_TO_PIC. */
    kdrv_compose_pic_t  scratch[KDRV_COMPOSE_SCRATCH_MAX];  /**< Pictures a pass may write, by
                                                                 its @c into; RGB565 or BGRA8888. */
    uint8_t             scratches;  /**< Scratch pictures in @c scratch. */
    uint8_t             to;         /**< KDRV_COMPOSE_TO_PIC or KDRV_COMPOSE_TO_BACK. */
    bool                flip;       /**< With KDRV_COMPOSE_TO_BACK: once every pass ran, the
                                         panel shows the back framebuffer at its next refresh.
                                         Asked by the renderer alone: the flip is a renderer's
                                         flush, and its owner counts it as one. */
    bool                owed;       /**< Answer: a flip was handed to the panel, and its
                                         completion is to be waited for before the back
                                         framebuffer is drawn again. */
    uint16_t            count;      /**< Passes in @c pass. */
    uint16_t            done;       /**< Answer: passes run. */
    uint16_t            failed;     /**< Answer: the pass refused or stopped, or
                                         KDRV_COMPOSE_NO_PASS. */
    uint8_t             why;        /**< Answer: a kdrv_compose_why_t. */
    uint32_t            us;         /**< Answer: microseconds inside the accelerator's passes. */
    kdrv_compose_pass_t pass[KDRV_COMPOSE_FRAME_MAX];  /**< The passes. */
} kdrv_compose_frame_t;

_Static_assert(KDRV_COMPOSE_FRAME_MAX < KDRV_COMPOSE_NO_PASS,
               "a pass's number fits a uint16_t and is never the answer that names none");
_Static_assert(KDRV_COMPOSE_SCRATCH_MAX < UINT8_MAX,
               "the scratch count and a pass's into fit a uint8_t");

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
 * @brief Whether a whole frame may run: its pictures and every pass checked before any runs.
 *
 * The destination and each scratch picture are checked once; then each pass
 * against the picture its @c into names, its source never sharing a byte
 * with that picture.
 *
 * @param frame The frame.
 * @param dst   Its destination as it will be written: @c frame->dst, or the
 *              panel's back framebuffer as a picture.
 * @param glass The frame on the glass; NULL when there is none.
 * @param bad   Receives the first pass refused, or KDRV_COMPOSE_NO_PASS.
 * @param why   Receives the reason.
 * @return As kdrv_compose_pass_check(); KODE_DENIED also for a NULL frame, too
 *         many passes, a destination no pass writes, a flip of a frame that
 *         does not write the back framebuffer, a scratch picture that
 *         KDRV_COMPOSE_WHY_SCRATCH names, and a pass whose @c into names no
 *         picture of the frame (KDRV_COMPOSE_WHY_DST).
 */
kode_status_t kdrv_compose_frame_check(const kdrv_compose_frame_t *frame,
                                       const kdrv_compose_pic_t *dst,
                                       const kdrv_compose_pic_t *glass, uint16_t *bad,
                                       kdrv_compose_why_t *why);

/**
 * @brief The picture a pass of a frame writes.
 * @param frame The frame, checked.
 * @param dst   Its destination as it is written.
 * @param pass  The pass.
 * @return @p dst, or the scratch picture the pass's @c into names; NULL when
 *         it names none.
 */
const kdrv_compose_pic_t *kdrv_compose_pass_into(const kdrv_compose_frame_t *frame,
                                                 const kdrv_compose_pic_t *dst,
                                                 const kdrv_compose_pass_t *pass);

/** @brief What of a pass is written, once its clip has cut it. */
typedef struct {
    kdrv_compose_rect_t from;  /**< The block read: of the source, or the fill's size. */
    uint16_t            x;     /**< Column of the destination it lands on. */
    uint16_t            y;     /**< Row it lands on. */
    uint16_t            w;     /**< Columns it writes. */
    uint16_t            h;     /**< Rows it writes. */
} kdrv_compose_cut_t;

/**
 * @brief Cut a checked pass to its clip.
 *
 * Each side of the landed block that lies past the clip is cut in whole
 * source pixels, chosen so that what lands stays inside the clip. A turned or
 * mirrored side is cut from the source's other end. What a pass writes is
 * this, and nothing else: a caller that reads back what a copy wrote reads
 * no more than it.
 *
 * Pure arithmetic on the pass: it reads the kind, @c from, @c x, @c y, the
 * scales, the turn, the mirrors and the clip, and needs no picture, so a
 * pass may be cut before it is checked. A clip whose corner is at 0 or more,
 * as every checked pass's is, gives a written block at 0 or more.
 *
 * @param pass The pass.
 * @param out  Receives what is written.
 * @return false when nothing of it lands inside the clip, a scale of 0 included.
 */
bool kdrv_compose_cut(const kdrv_compose_pass_t *pass, kdrv_compose_cut_t *out);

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
