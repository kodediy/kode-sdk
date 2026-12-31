/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file keq.h
 * @brief The speaker's equalizer, and the limiter that keeps it from clipping.
 *
 * The Kode Dot's speaker is loud around 1.3 kHz and quiet below 800 Hz, so
 * what it plays sounds thin and boxy. The equalizer takes the peak down and
 * brings up what the speaker can still give; the limiter then holds the
 * highest samples, so the whole can be played louder than the filters alone
 * would leave it.
 */
#ifndef KEQ_H_
#define KEQ_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief How many second-order filters the equalizer is made of. */
#define KEQ_STAGES       6U
/**
 * @brief How far ahead the limiter looks, in frames: 5 ms at 48 kHz.
 *
 * Its gain is already down when a peak comes out, which is what keeps it from
 * being heard. What comes out is one frame less than this late.
 */
#define KEQ_LOOK_FRAMES  240U
/** @brief The highest sample that ever comes out: 0.98 of full scale. */
#define KEQ_PEAK_MAX     32113

/** @brief The filters' memory and the limiter's. The fields are the module's own. */
typedef struct {
    float    mem[KEQ_STAGES][2];    /**< Each filter's two delays.             */
    float    late[KEQ_LOOK_FRAMES]; /**< Filtered samples waiting to come out. */
    float    gain[KEQ_LOOK_FRAMES]; /**< The gain asked for at each of them.   */
    float    now;                   /**< The last gain asked for.              */
    uint32_t hold;                  /**< Frames before the gain may rise.      */
    uint32_t at;                    /**< Where the next frame goes.            */
} keq_t;

/**
 * @brief Forget the last sound: silence in, gain at 1.
 * @param q The equalizer. Reset it before its first use too.
 */
void keq_reset(keq_t *q);

/**
 * @brief Pass @p n mono frames at 48 kHz through, in place.
 *
 * What goes in comes out ::KEQ_LOOK_FRAMES - 1 frames later, so a sound needs
 * that many frames of silence after it for its end to come out.
 *
 * @param q      The equalizer.
 * @param frames The frames, replaced by what the speaker is to be given.
 * @param n      How many.
 */
void keq_run(keq_t *q, int16_t *frames, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* KEQ_H_ */
