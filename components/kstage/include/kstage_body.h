/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kstage_body.h
 * @brief Bodies: what a stage's nodes are for a game - where each is, its
 *        shape, its speed and what it does at the stage's edges - and the
 *        arithmetic over them: the step, the meeting, the bounce and the
 *        crowds.
 *
 * A table holds one body for each place of a stage (KSTAGE_NODES_MAX), so a
 * node's place on its stage is its body's index. Its owner writes a body when
 * its node changes and asks the table its questions; the step moves every
 * body by its speeds over the seconds given, never more than
 * KSTAGE_STEP_MAX_S, so a distance is the same at any frame rate.
 *
 * Every question about a meeting is swept: it looks along the last step of
 * both bodies, cut into substeps no longer than half the smaller side met,
 * so a fast body never passes through a thin one between two steps. A circle
 * scaled the same on both axes meets as a circle; every other shape as its
 * box (kstage_shape_box()), turned to the nearest quarter.
 *
 * A crowd is a group whose children are copies of one picture: a copy is out
 * once taken (kstage_crowd_take()) and goes back in, hidden and still, when
 * it is put back or when, having been on the stage, it leaves it.
 *
 * No allocation and no RTOS: the table is its owner's block.
 */
#ifndef KSTAGE_BODY_H_
#define KSTAGE_BODY_H_

#include <stdbool.h>
#include <stdint.h>

#include "kstage_node.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KSTAGE_BODY_NONE     0xFFFFU /**< No body: a body's parent that is the stage, or its crowd when it is in none. */
#define KSTAGE_STEP_MAX_S    0.05f   /**< The longest step, in seconds: a late frame moves no further than this. */
#define KSTAGE_SWEEP_MAX     64U     /**< The most substeps a swept question takes. */
#define KSTAGE_ANIMATE_MAX   1000.0f /**< The most frames a second an animation goes round at. */

#define KSTAGE_BODY_MOVED    0x01U   /**< kstage_body_t's @c dirty: its position changed. */
#define KSTAGE_BODY_FRAMED   0x02U   /**< Its frame changed. */
#define KSTAGE_BODY_SHOWN    0x04U   /**< Its visibility changed. */

/* What a body does at the stage's edges, its edge field. */
#define KSTAGE_EDGE_NONE   0U /**< Nothing: it goes past them. */
#define KSTAGE_EDGE_STAY   1U /**< Its box stops at them; its speed is kept. */
#define KSTAGE_EDGE_BOUNCE 2U /**< Its box stops at them and its speed turns back inward. */

/** @brief One node's body. */
typedef struct {
    float          x;       /**< Its position across, from its parent's. */
    float          y;       /**< Its position down. */
    float          x0;      /**< Where its last step began across: the sweep's start. */
    float          y0;      /**< Where it began down. */
    kstage_shape_t shape;   /**< Its size, radius, offset, scales and turn. */
    float          vx;      /**< Its speed across, stage pixels a second. */
    float          vy;      /**< Its speed down. */
    float          pad_x;   /**< Its speed across while the pad's left or right is held; 0 for none. */
    float          pad_y;   /**< Its speed down while the pad's up or down is held; 0 for none. */
    float          fps;     /**< The frames a second its animation goes round at; 0 for none. */
    float          phase;   /**< The part of a frame its animation has gone, 0 to 1. */
    uint32_t       frames;  /**< A sprite's frames; 1 for every other kind. */
    uint32_t       frame;   /**< The frame it shows. */
    uint16_t       parent;  /**< Its parent's place; KSTAGE_BODY_NONE for the stage. */
    uint16_t       crowd;   /**< Its crowd's place; KSTAGE_BODY_NONE for none. */
    uint8_t        kind;    /**< Its kstage_kind_t. */
    uint8_t        edge;    /**< KSTAGE_EDGE_*. */
    uint8_t        dirty;   /**< KSTAGE_BODY_* the step changed since its owner last cleared them. */
    bool           used;    /**< A node holds the place. */
    bool           visible; /**< It is shown, its parents aside. */
    bool           out;     /**< A crowd's copy that is out. */
    bool           seen;    /**< A copy out that has been on the stage since it came out. */
    bool           once;    /**< Its animation hides it at the end of its last frame, and stops there. */
    bool           across;  /**< It is mirrored left for right. */
    bool           down;    /**< It is mirrored top for bottom. */
    kstage_box_t   hit;     /**< A sprite's hit box in one frame's pixels, from the frame's top-left; w or h 0 for the whole frame. */
    bool           centred; /**< Kept with its box's centre at (@c cx, @c cy): a box that changes moves it. */
    float          cx;      /**< The centre kept across, on the stage; its steps carry it. */
    float          cy;      /**< The centre kept down. */
} kstage_body_t;

/** @brief Every body of one stage, and the stage's size. */
typedef struct {
    float         w;                        /**< The stage's width. */
    float         h;                        /**< The stage's height. */
    kstage_body_t body[KSTAGE_NODES_MAX];   /**< By place. */
} kstage_bodies_t;

/** @brief The pad held: each axis -1, 0 or 1. */
typedef struct {
    int32_t x; /**< -1 left, 1 right, 0 neither or both. */
    int32_t y; /**< -1 up, 1 down, 0 neither or both. */
} kstage_pad_t;

/**
 * @brief Empty a table for a stage of a size.
 * @param t The table.
 * @param w The stage's width.
 * @param h The stage's height.
 */
void kstage_bodies_init(kstage_bodies_t *t, float w, float h);

/**
 * @brief Give a place a new body: at (0, 0), still, shown, its own size.
 * @param t      The table.
 * @param at     The place, below KSTAGE_NODES_MAX.
 * @param kind   Its kstage_kind_t.
 * @param parent Its parent's place; KSTAGE_BODY_NONE for the stage.
 */
void kstage_body_add(kstage_bodies_t *t, uint32_t at, kstage_kind_t kind, uint32_t parent);

/**
 * @brief Put a centred body (its @c centred set) where its box's centre is
 *        at (@c cx, @c cy), with no step behind it.
 * @param t  The table.
 * @param at The place.
 */
void kstage_body_centre(kstage_bodies_t *t, uint32_t at);

/**
 * @brief Put a body somewhere: its position, with no step behind it, so no
 *        sweep reaches back to where it was. It is no longer kept centred.
 * @param t  The table.
 * @param at The place.
 * @param x  Across.
 * @param y  Down.
 */
void kstage_body_place(kstage_bodies_t *t, uint32_t at, float x, float y);

/**
 * @brief A body still and plain again: no speed, no pad, no edges, no
 *        animation, frame 0, its own scale, no turn, no mirror and not
 *        centred. Its hit
 *        box stays: it describes its picture.
 * @param t  The table.
 * @param at The place.
 */
void kstage_body_clean(kstage_bodies_t *t, uint32_t at);

/**
 * @brief A body's box on the stage, its parents' positions added.
 * @param t   The table.
 * @param at  The place.
 * @param box Receives the box.
 */
void kstage_body_box(const kstage_bodies_t *t, uint32_t at, kstage_box_t *box);

/**
 * @brief The box a body meets others with: a sprite's hit box, mirrored,
 *        scaled and turned about its picture's centre as the picture is;
 *        kstage_body_box() for a body with none.
 * @param t   The table.
 * @param at  The place.
 * @param box Receives the box.
 */
void kstage_body_hit(const kstage_bodies_t *t, uint32_t at, kstage_box_t *box);

/**
 * @brief Whether a body is shown: it and every parent visible.
 * @param t  The table.
 * @param at The place.
 * @return true when it is.
 */
bool kstage_body_shown(const kstage_bodies_t *t, uint32_t at);

/**
 * @brief Whether no part of a body's box lies on the stage.
 * @param t  The table.
 * @param at The place.
 * @return true when none does.
 */
bool kstage_body_off(const kstage_bodies_t *t, uint32_t at);

/**
 * @brief Whether two bodies met: both shown, and overlapping now or at any
 *        point of their last steps.
 * @param t The table.
 * @param a One place.
 * @param b The other.
 * @return true when they met; false for a body with itself.
 */
bool kstage_body_touch(const kstage_bodies_t *t, uint32_t a, uint32_t b);

/**
 * @brief Bounce a body off another it met: its speed turned back on the side
 *        it met, away from the other, and the body put clear of it, with no
 *        step behind it, so the same meeting answers once.
 *
 * A circle off a circle turns back along the line between their centres; any
 * other pair on the side of the box it crossed first.
 *
 * @param t The table.
 * @param a The body that bounces.
 * @param b The body it bounces off, which stays as it is.
 * @return true when they met and @p a bounced.
 */
bool kstage_body_bounce(kstage_bodies_t *t, uint32_t a, uint32_t b);

/**
 * @brief Whether anything moves, for the step: a body with a speed, one whose
 *        pad axis is held with a speed on it, or one that animates.
 * @param t   The table.
 * @param pad The pad held.
 * @return true when the next step can change something.
 */
bool kstage_bodies_live(const kstage_bodies_t *t, kstage_pad_t pad);

/**
 * @brief Step every body: its speeds and the pad's over the seconds, never
 *        more than KSTAGE_STEP_MAX_S; a diagonal of the pad as fast as a
 *        straight line; then the edges; then its animation; then a crowd's
 *        copy that has been on the stage and left it goes back in. What
 *        changes is marked in each body's @c dirty.
 * @param t   The table.
 * @param s   The seconds since the last step.
 * @param pad The pad held.
 * @return true when any body changed, or an animation went on between two
 *         of its frames: the next step may change something.
 */
bool kstage_bodies_step(kstage_bodies_t *t, float s, kstage_pad_t pad);

/**
 * @brief Take a crowd's copy out: the first one in, made still and plain
 *        (kstage_body_clean()), shown and put at a place.
 * @param t     The table.
 * @param crowd The crowd's place.
 * @param x     Where across.
 * @param y     Where down.
 * @return The copy's place; KSTAGE_BODY_NONE when every copy is out.
 */
uint32_t kstage_crowd_take(kstage_bodies_t *t, uint32_t crowd, float x, float y);

/**
 * @brief Put a crowd's copy back in: hidden and still.
 * @param t  The table.
 * @param at The copy's place.
 * @return true for a copy; false for a body in no crowd.
 */
bool kstage_crowd_put(kstage_bodies_t *t, uint32_t at);

/**
 * @brief The first copy out of a crowd that a body met (kstage_body_touch()).
 * @param t     The table.
 * @param crowd The crowd's place.
 * @param b     The body.
 * @return The copy's place; KSTAGE_BODY_NONE for none.
 */
uint32_t kstage_crowd_touched(const kstage_bodies_t *t, uint32_t crowd, uint32_t b);

/**
 * @brief Bounce a body off the copy out of a crowd it met first along its
 *        step (kstage_body_bounce()); the first in place order of those met
 *        at once.
 * @param t     The table.
 * @param a     The body that bounces.
 * @param crowd The crowd's place.
 * @return The copy's place; KSTAGE_BODY_NONE when it met none.
 */
uint32_t kstage_crowd_bounce(kstage_bodies_t *t, uint32_t a, uint32_t crowd);

#ifdef __cplusplus
}
#endif

#endif /* KSTAGE_BODY_H_ */
