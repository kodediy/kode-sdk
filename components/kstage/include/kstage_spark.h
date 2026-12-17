/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_spark.h
 * @brief Sparks and the shake: a stage's short flourishes, in pure C.
 *
 * A burst throws KSTAGE_BURST_SPARKS sparks out of a point, evenly round it,
 * each a little faster or slower than the next. A spark slows as it flies,
 * shrinks and fades, and is gone after KSTAGE_SPARK_LIFE_S. A pool holds
 * KSTAGE_SPARKS_MAX: a burst that finds too few free keeps the ones it can
 * place and drops the rest, the newest.
 *
 * A shake moves the whole stage to and fro for KSTAGE_SHAKE_S, its reach
 * falling from KSTAGE_SHAKE_PX to nothing.
 */
#ifndef KSTAGE_SPARK_H_
#define KSTAGE_SPARK_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_SPARKS_MAX    16U     /**< Sparks one pool holds: two bursts at once. */
#define KSTAGE_BURST_SPARKS  8U      /**< Sparks one burst throws. */
#define KSTAGE_SPARK_LIFE_S  0.4f    /**< How long a spark lives, seconds. */
#define KSTAGE_SPARK_SPEED   240.0f  /**< A spark's speed as it leaves, stage pixels a second. */
#define KSTAGE_SPARK_DRAG    4.0f    /**< How fast a spark slows: its speed falls by this share of itself a second. */
#define KSTAGE_SPARK_R       4.0f    /**< A spark's radius as it leaves; it shrinks to nothing. */
#define KSTAGE_SHAKE_S       0.2f    /**< How long a shake lasts, seconds. */
#define KSTAGE_SHAKE_PX      6.0f    /**< How far a shake reaches at its start, pixels. */

/** @brief One spark. */
typedef struct {
    float    x;    /**< Its centre across, stage pixels. */
    float    y;    /**< Its centre down. */
    float    vx;   /**< Its speed across, pixels a second. */
    float    vy;   /**< Its speed down. */
    float    life; /**< Seconds left; 0 for a free spark. */
    uint32_t rgb;  /**< Its colour, 0xRRGGBB. */
} kstage_spark_t;

/** @brief A pool of sparks and a shake. */
typedef struct {
    kstage_spark_t spark[KSTAGE_SPARKS_MAX]; /**< The sparks. */
    float          shake;                    /**< Seconds left of the shake; 0 for none. */
    uint32_t       shakes;                   /**< Steps of the shake so far: which way it leans. */
    uint32_t       bursts;                   /**< Bursts so far: each turns its ring a little. */
} kstage_sparks_t;

/**
 * @brief Empty a pool: no spark, no shake.
 * @param p The pool.
 */
void kstage_sparks_init(kstage_sparks_t *p);

/**
 * @brief Throw a burst of sparks out of a point.
 * @param p   The pool.
 * @param x   The point across, stage pixels.
 * @param y   The point down.
 * @param rgb Their colour, 0xRRGGBB.
 * @return The sparks thrown, 0 to KSTAGE_BURST_SPARKS: fewer when the pool is full.
 */
uint32_t kstage_sparks_burst(kstage_sparks_t *p, float x, float y, uint32_t rgb);

/**
 * @brief Start a shake, or start the one shaking again.
 * @param p The pool.
 */
void kstage_shake_start(kstage_sparks_t *p);

/**
 * @brief Step every spark and the shake by some seconds, never more than
 *        KSTAGE_STEP_MAX_S (kstage_body.h).
 * @param p The pool.
 * @param s The seconds since the last step.
 * @return true while a spark lives or the shake lasts.
 */
bool kstage_sparks_step(kstage_sparks_t *p, float s);

/**
 * @brief Whether a spark lives or the shake lasts.
 * @param p The pool.
 * @return true when one does.
 */
bool kstage_sparks_live(const kstage_sparks_t *p);

/**
 * @brief A spark's radius now: KSTAGE_SPARK_R as it leaves, nothing at its end.
 * @param k The spark.
 * @return Pixels; 0 for a free spark.
 */
float kstage_spark_radius(const kstage_spark_t *k);

/**
 * @brief A spark's opacity now: whole as it leaves, nothing at its end.
 * @param k The spark.
 * @return 0 to 255.
 */
uint8_t kstage_spark_opacity(const kstage_spark_t *k);

/**
 * @brief Where the shake puts the stage now.
 * @param p  The pool.
 * @param dx Receives the offset across, pixels; 0 with no shake.
 * @param dy Receives the offset down.
 */
void kstage_shake_at(const kstage_sparks_t *p, float *dx, float *dy);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_SPARK_H_ */
