/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file stage_main.c
 * @brief kodeOS example: two screens drawn on the stage, Kody moved with the pad and a Pong of shapes.
 *
 * The bottom button goes from one screen to the other. Both loops wait for
 * the frame once a pass and scale every move by the seconds it answers.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kode.h"

/* What the launcher shows, and the category it files this app under. */
KODE_APP_MANIFEST("Stage", "example");

/* ---- Kody on the pad: a stage of the glass's size, in its pixels ---- */

#define KODY_PATH       "data/kody.png"   /**< Kody's picture, from the project's data folder. */
#define KODY_STAGE_W    410.0f            /**< The stage's width: the glass's. */
#define KODY_SIZE       96.0f             /**< Kody's picture is this many pixels a side. */
#define KODY_GROUND_Y   360.0f            /**< The ground's top edge. */
#define KODY_GROUND_H   30.0f             /**< The ground's height. */
#define KODY_TOP_Y      (KODY_GROUND_Y - KODY_SIZE) /**< Kody's top edge: he rests on the ground. */
#define KODY_START_X    ((KODY_STAGE_W - KODY_SIZE) / 2.0f) /**< Kody's first left edge: in the middle. */
#define KODY_X_MAX      (KODY_STAGE_W - KODY_SIZE)  /**< The furthest right his left edge goes. */
#define KODY_SPEED      160.0f            /**< How fast Kody slides, in pixels a second. */
#define KODY_WHERE_X    150.0f            /**< Where the line that says his position starts. */
#define KODY_WHERE_Y    90.0f             /**< Its top. */
#define KODY_MISSING_X  40.0f             /**< Where the reason the picture is missing starts. */
#define KODY_WHY_MAX    128U              /**< Bytes of that reason, NUL included: a label's 127 and its end. */
#define KODY_WHY_BREAK  ": "              /**< Where the reason goes onto a second line: its space becomes one. */
#define KODY_WHY_SPACE  (sizeof(KODY_WHY_BREAK) - sizeof(" ")) /**< The place of the break's space, its last character. */

/* ---- Pong of shapes: a stage of half the glass, drawn twice as large ---- */

#define PONG_W          205U              /**< The stage's width, in its pixels. */
#define PONG_H          251U              /**< The stage's height. */
#define PONG_W_F        ((float)PONG_W)   /**< PONG_W, for the arithmetic. */
#define PONG_H_F        ((float)PONG_H)   /**< PONG_H, for the arithmetic. */
#define PONG_MIDDLE_X   (PONG_W_F / 2.0f) /**< The centre line's x, and the width of each bat's half. */
#define PONG_BAT_W      4.0f              /**< A bat's width. */
#define PONG_BAT_H      28.0f             /**< A bat's height. */
#define PONG_BAT_LEFT_X 10.0f             /**< The left bat's left edge. */
#define PONG_BAT_RIGHT_X (PONG_W_F - PONG_BAT_LEFT_X - PONG_BAT_W) /**< The right bat's left edge. */
#define PONG_BAT_TOP    30.0f             /**< A bat's highest top edge, clear of the glass's round corners. */
#define PONG_BAT_BOTTOM (PONG_H_F - PONG_BAT_TOP - PONG_BAT_H) /**< Its lowest top edge. */
#define PONG_WALL_TOP   (PONG_BAT_TOP - PONG_BALL_R) /**< The highest the ball's centre goes: a bat still reaches it. */
#define PONG_WALL_BOTTOM (PONG_BAT_BOTTOM + PONG_BAT_H + PONG_BALL_R) /**< The lowest, likewise. */
#define PONG_BAT_SPEED  120.0f            /**< How fast the pad moves the left bat, in pixels a second. */
#define PONG_FOLLOW_SPEED 70.0f           /**< How fast the right bat follows the ball: slow enough to miss. */
#define PONG_BALL_R     3.0f              /**< The ball's radius. */
#define PONG_BALL_VX    110.0f            /**< The ball's speed across, in pixels a second. */
#define PONG_BALL_VY    50.0f             /**< Its speed down at a serve. */
#define PONG_SPIN       80.0f             /**< The speed down a bat gives the ball at its very end. */
#define PONG_SCORE_LEFT_X  60.0f          /**< Where the left score starts. */
#define PONG_SCORE_RIGHT_X 118.0f         /**< Where the right score starts. */
#define PONG_SCORE_Y    12.0f             /**< The scores' top. */
#define PONG_TOUCH_LAYER 1                /**< The touch halves' layer: in front, so a finger reaches them first. */
#define PONG_SEE_THROUGH 0U               /**< The touch halves' opacity: they draw nothing. */
#define PONG_DT_MAX     0.05f             /**< The longest step the game takes: a slow frame slows the game, not jumps it. */

/** @brief The Kody screen. */
typedef struct {
    kode_screen_t screen;      /**< The screen. */
    kode_sprite_t kody;        /**< Kody; 0 when his picture could not be read. */
    kode_label_t  where;       /**< Says where he stands. */
    float         x;           /**< His left edge. */
    bool          facing_left; /**< Whether he is mirrored. */
    bool          ready;       /**< The screen was built. */
} kody_scene_t;

/** @brief The Pong screen. */
typedef struct {
    kode_screen_t screen;       /**< The screen. */
    kode_shape_t  bat_left;     /**< The pad's bat. */
    kode_shape_t  bat_right;    /**< The bat that follows the ball. */
    kode_shape_t  ball;         /**< The ball; its position is its centre. */
    kode_label_t  score_left;   /**< The left bat's points. */
    kode_label_t  score_right;  /**< The right bat's points. */
    float         left_y;       /**< The left bat's top edge. */
    float         right_y;      /**< The right bat's top edge. */
    float         ball_x;       /**< The ball's centre across. */
    float         ball_y;       /**< Its centre down. */
    float         ball_vx;      /**< Its speed across, in pixels a second. */
    float         ball_vy;      /**< Its speed down. */
    uint32_t      points_left;  /**< The left bat's points. */
    uint32_t      points_right; /**< The right bat's points. */
    bool          waiting;      /**< The ball waits in the middle for a serve. */
    bool          serve_down;   /**< The next serve goes down; each serve turns it. */
    bool          ready;        /**< The screen was built. */
} pong_t;

static kody_scene_t s_kody; /**< The Kody screen. */
static pong_t       s_pong; /**< The Pong screen. */

/* Set by the touch halves' listeners, which run in the listener task, and read by the loop. */
static volatile bool s_serve_from_left  = false; /**< A finger landed on the left bat's half. */
static volatile bool s_serve_from_right = false; /**< A finger landed on the right bat's half. */

/**
 * @brief A number brought into a range.
 * @param v  The number.
 * @param lo The range's low end.
 * @param hi Its high end.
 * @return v, or the end it passed.
 */
static float clamp(float v, float lo, float hi)
{
    float out = v;

    if ( lo > out )
    {
        out = lo;
    }
    else if ( hi < out )
    {
        out = hi;
    }
    else
    {
        /* In the range already. */
    }
    return out;
}

/**
 * @brief Write why Kody's picture is missing on a label, on two lines at its first ": ": a label does not wrap.
 * @param label The label.
 * @param why   A copy of the reason kode_error() said, which this breaks in place.
 */
static void kody_say_missing(kode_label_t label, char *why)
{
    char *const cut = strstr(why, KODY_WHY_BREAK);

    if ( NULL != cut )
    {
        cut[KODY_WHY_SPACE] = '\n';
    }
    (void)kode_label_set_text(label, "%s", why);
}

/**
 * @brief Say in the log why a screen could not be built.
 * @param what The screen.
 */
static void say_unbuilt(const char *what)
{
    kode_print("%s: not built: %s", what, kode_error());
}

/**
 * @brief Fill the Kody screen, the one being built: the ground, Kody, and the line that says where he is.
 * @param k The screen's state.
 */
static void kody_fill(kody_scene_t *k)
{
    kode_shape_t const ground = kode_screen_add_rect(KODY_STAGE_W, KODY_GROUND_H, KODE_WARM_GREY);
    (void)kode_node_set_position(ground, 0.0f, KODY_GROUND_Y);

    k->kody = kode_screen_add_sprite(KODY_PATH);
    if ( 0U != k->kody )
    {
        (void)kode_node_set_position(k->kody, k->x, KODY_TOP_Y);
    }
    else
    {
        /* The reason first: the next call sets kode_error() again. */
        char why[KODY_WHY_MAX];
        (void)snprintf(why, sizeof(why), "%s", kode_error());

        kode_label_t const missing = kode_screen_add_label("");
        kody_say_missing(missing, why);
        (void)kode_node_set_color(missing, KODE_YELLOW);
        (void)kode_node_set_position(missing, KODY_MISSING_X, KODY_TOP_Y);
    }

    k->where = kode_screen_add_label("");
    (void)kode_node_set_position(k->where, KODY_WHERE_X, KODY_WHERE_Y);
}

/**
 * @brief Make the Kody screen and fill it; the log says why when it cannot be made.
 * @param k The screen's state; its ready says whether the screen was made.
 */
static void kody_build(kody_scene_t *k)
{
    k->screen      = kode_screen_make(NULL);
    k->x           = KODY_START_X;
    k->facing_left = false;
    k->ready       = (0U != k->screen);
    if ( k->ready )
    {
        kody_fill(k);
    }
    else
    {
        say_unbuilt("Kody");
    }
}

/**
 * @brief One pass of the Kody screen: the pad's left and right slide him, mirrored when he goes left.
 * @param k       The screen's state.
 * @param buttons The buttons, from one reading.
 * @param dt      The seconds since the frame before.
 */
static void kody_step(kody_scene_t *k, const kode_buttons_t *buttons, float dt)
{
    float step = 0.0f;

    if ( buttons->left )
    {
        step -= KODY_SPEED * dt;
    }
    if ( buttons->right )
    {
        step += KODY_SPEED * dt;
    }
    if ( 0.0f > step )
    {
        k->facing_left = true;
    }
    else if ( 0.0f < step )
    {
        k->facing_left = false;
    }
    else
    {
        /* Standing still: he keeps the way he faced. */
    }
    k->x = clamp(k->x + step, 0.0f, KODY_X_MAX);
    if ( 0U != k->kody )
    {
        /* His picture looks right: mirrored across, he looks left. */
        (void)kode_node_set_mirror(k->kody, k->facing_left, false);
        (void)kode_node_set_position(k->kody, k->x, KODY_TOP_Y);
    }
    (void)kode_label_set_text(k->where, "Kody at x %" PRId32, (int32_t)k->x);
}

/**
 * @brief The left half's listener: a finger landed on it.
 * @param e The event; its node is the half.
 */
static void pong_left_touched(const kode_event_t *e)
{
    (void)e;
    s_serve_from_left = true;
}

/**
 * @brief The right half's listener: a finger landed on it.
 * @param e The event; its node is the half.
 */
static void pong_right_touched(const kode_event_t *e)
{
    (void)e;
    s_serve_from_right = true;
}

/**
 * @brief Add one bat's half of the field: a rectangle that draws nothing and hears a finger.
 * @param x  Its left edge.
 * @param fn What runs when a finger lands on it.
 * @return true when a finger reaches it; false with kode_error() saying why.
 */
static bool pong_add_half(float x, kode_listener_t fn)
{
    kode_shape_t const half = kode_screen_add_rect(PONG_MIDDLE_X, PONG_H_F, KODE_WHITE);

    (void)kode_node_set_position(half, x, 0.0f);
    (void)kode_node_set_opacity(half, PONG_SEE_THROUGH);
    (void)kode_node_set_layer(half, PONG_TOUCH_LAYER);
    return kode_node_connect(half, KODE_EVENT_NODE_TOUCHED, fn);
}

/**
 * @brief Put the ball in the middle to wait for a serve.
 * @param p The screen's state.
 */
static void pong_wait(pong_t *p)
{
    p->ball_x  = PONG_MIDDLE_X;
    p->ball_y  = PONG_H_F / 2.0f;
    p->ball_vx = 0.0f;
    p->ball_vy = 0.0f;
    p->waiting = true;
}

/**
 * @brief Fill the Pong screen, the one being built: the centre line, two bats, the ball, two scores and the
 *        touch halves.
 * @param p The screen's state.
 * @return true when both halves hear a finger; false with kode_error() saying why.
 */
static bool pong_fill(pong_t *p)
{
    (void)kode_screen_set_stage_size(PONG_W, PONG_H);

    kode_shape_t const line = kode_screen_add_line(0.0f, PONG_H_F, KODE_WARM_GREY);
    (void)kode_node_set_position(line, PONG_MIDDLE_X, 0.0f);

    p->left_y    = (PONG_H_F - PONG_BAT_H) / 2.0f;
    p->right_y   = p->left_y;
    p->bat_left  = kode_screen_add_rect(PONG_BAT_W, PONG_BAT_H, KODE_LIGHT_GREY);
    p->bat_right = kode_screen_add_rect(PONG_BAT_W, PONG_BAT_H, KODE_LIGHT_GREY);
    p->ball      = kode_screen_add_circle(PONG_BALL_R, KODE_YELLOW);

    p->points_left  = 0U;
    p->points_right = 0U;
    p->score_left   = kode_screen_add_label("0");
    p->score_right  = kode_screen_add_label("0");
    (void)kode_node_set_position(p->score_left, PONG_SCORE_LEFT_X, PONG_SCORE_Y);
    (void)kode_node_set_position(p->score_right, PONG_SCORE_RIGHT_X, PONG_SCORE_Y);

    p->serve_down = true;
    pong_wait(p);

    bool heard = pong_add_half(0.0f, pong_left_touched);
    if ( heard )
    {
        heard = pong_add_half(PONG_MIDDLE_X, pong_right_touched);
    }
    return heard;
}

/**
 * @brief Make the Pong screen and fill it; the log says why when it cannot be made or hears no finger.
 * @param p The screen's state; its ready says whether the screen was made and hears a finger.
 */
static void pong_build(pong_t *p)
{
    p->screen = kode_screen_make(NULL);
    p->ready  = (0U != p->screen);
    if ( p->ready )
    {
        p->ready = pong_fill(p);
    }
    if ( !p->ready )
    {
        say_unbuilt("Pong");
    }
}

/**
 * @brief Send the waiting ball away from the bat whose half a finger touched.
 *
 * A touch is taken only while the ball waits: one made in play waits for
 * the next serve.
 *
 * @param p The screen's state.
 */
static void pong_serve(pong_t *p)
{
    bool served = false;

    if ( p->waiting && s_serve_from_left )
    {
        s_serve_from_left = false;
        p->ball_vx        = PONG_BALL_VX;
        served            = true;
    }
    else if ( p->waiting && s_serve_from_right )
    {
        s_serve_from_right = false;
        p->ball_vx         = -PONG_BALL_VX;
        served             = true;
    }
    else
    {
        /* In play, or no finger yet. */
    }
    if ( served )
    {
        p->ball_vy = PONG_BALL_VY;
        if ( !p->serve_down )
        {
            p->ball_vy = -PONG_BALL_VY;
        }
        p->serve_down = !p->serve_down;
        p->waiting    = false;
    }
}

/**
 * @brief Forget the touches made while the Pong screen was away.
 */
static void pong_shown(void)
{
    s_serve_from_left  = false;
    s_serve_from_right = false;
}

/**
 * @brief Send the ball back off a bat it reached in the step.
 *
 * Swept, so no step is too long: the ball's leading edge was on the near
 * side of the bat's face before the step and is at or past it after, and
 * where it crossed the face the ball was level with the bat. It leaves the
 * face faster down the further from the bat's middle it met it.
 *
 * @param p        The screen's state, the ball moved by the step.
 * @param before_x The ball's centre across before the step.
 * @param before_y Its centre down before the step.
 * @param bat_y    The bat's top edge.
 * @param to_right true for the left bat, which sends the ball right.
 */
static void pong_hit(pong_t *p, float before_x, float before_y, float bat_y, bool to_right)
{
    float edge   = PONG_BALL_R;     /* From the centre to the leading edge, across. */
    float face   = PONG_BAT_RIGHT_X;
    bool  moving = (0.0f < p->ball_vx);

    if ( to_right )
    {
        edge   = -PONG_BALL_R;
        face   = PONG_BAT_LEFT_X + PONG_BAT_W;
        moving = (0.0f > p->ball_vx);
    }

    const float lead_0 = before_x + edge;
    const float lead_1 = p->ball_x + edge;
    bool        across = false;

    if ( moving && to_right )
    {
        across = (lead_0 >= face) && (lead_1 <= face);
    }
    else if ( moving )
    {
        across = (lead_0 <= face) && (lead_1 >= face);
    }
    else
    {
        /* Going away from this bat. */
    }
    if ( across )
    {
        /* The share of the step taken when the leading edge met the face, and the ball's height then. */
        float part = 1.0f;

        if ( lead_0 != lead_1 )
        {
            part = (face - lead_0) / (lead_1 - lead_0);
        }

        const float met_y = before_y + ((p->ball_y - before_y) * part);
        const bool  level = ((bat_y - PONG_BALL_R) <= met_y) && ((bat_y + PONG_BAT_H + PONG_BALL_R) >= met_y);

        if ( level )
        {
            const float off_middle = (met_y - (bat_y + (PONG_BAT_H / 2.0f))) / (PONG_BAT_H / 2.0f);

            p->ball_x  = face - edge;
            p->ball_y  = met_y;
            p->ball_vx = -p->ball_vx;
            p->ball_vy = PONG_SPIN * off_middle;
        }
    }
}

/**
 * @brief Move the ball one step: off the walls, off the bats, and a point when it leaves the field.
 * @param p  The screen's state.
 * @param dt The seconds of the step.
 */
static void pong_ball(pong_t *p, float dt)
{
    const float before_x = p->ball_x;
    const float before_y = p->ball_y;

    p->ball_x += p->ball_vx * dt;
    p->ball_y += p->ball_vy * dt;
    if ( PONG_WALL_TOP > p->ball_y )
    {
        p->ball_y  = PONG_WALL_TOP;
        p->ball_vy = -p->ball_vy;
    }
    else if ( PONG_WALL_BOTTOM < p->ball_y )
    {
        p->ball_y  = PONG_WALL_BOTTOM;
        p->ball_vy = -p->ball_vy;
    }
    else
    {
        /* Between the walls. */
    }
    pong_hit(p, before_x, before_y, p->left_y, true);
    pong_hit(p, before_x, before_y, p->right_y, false);
    if ( 0.0f > (p->ball_x + PONG_BALL_R) )
    {
        p->points_right++;
        (void)kode_label_set_text(p->score_right, "%" PRIu32, p->points_right);
        pong_wait(p);
    }
    else if ( PONG_W_F < (p->ball_x - PONG_BALL_R) )
    {
        p->points_left++;
        (void)kode_label_set_text(p->score_left, "%" PRIu32, p->points_left);
        pong_wait(p);
    }
    else
    {
        /* Still in the field. */
    }
}

/**
 * @brief One pass of the Pong screen: the pad's up and down move the left bat, the right one follows the ball.
 * @param p       The screen's state.
 * @param buttons The buttons, from one reading.
 * @param dt      The seconds since the frame before.
 */
static void pong_step(pong_t *p, const kode_buttons_t *buttons, float dt)
{
    const float step   = clamp(dt, 0.0f, PONG_DT_MAX);
    const float follow = clamp(p->ball_y - (p->right_y + (PONG_BAT_H / 2.0f)), -PONG_FOLLOW_SPEED * step,
                               PONG_FOLLOW_SPEED * step);

    if ( buttons->up )
    {
        p->left_y -= PONG_BAT_SPEED * step;
    }
    if ( buttons->down )
    {
        p->left_y += PONG_BAT_SPEED * step;
    }
    p->left_y  = clamp(p->left_y, PONG_BAT_TOP, PONG_BAT_BOTTOM);
    p->right_y = clamp(p->right_y + follow, PONG_BAT_TOP, PONG_BAT_BOTTOM);

    pong_serve(p);
    if ( !p->waiting )
    {
        pong_ball(p, step);
    }
    (void)kode_node_set_position(p->bat_left, PONG_BAT_LEFT_X, p->left_y);
    (void)kode_node_set_position(p->bat_right, PONG_BAT_RIGHT_X, p->right_y);
    (void)kode_node_set_position(p->ball, p->ball_x, p->ball_y);
}

void app_main(void)
{
    /* Brings up logging, QF, the event pools, the core AOs and every owner
     * this app calls. Returns rather than blocking. */
    kode_init();

    /* Each screen is made, its stage filled, and kept; neither is shown yet. */
    kody_build(&s_kody);
    pong_build(&s_pong);

    bool on_kody = s_kody.ready;
    if ( on_kody )
    {
        (void)kode_screen_show(s_kody.screen);
    }
    else if ( s_pong.ready )
    {
        pong_shown();
        (void)kode_screen_show(s_pong.screen);
    }
    else
    {
        /* Neither screen was built. */
    }

    /* With neither screen built there is nothing to show, and the log says why. */
    while ( s_kody.ready || s_pong.ready )
    {
        /* One wait a pass: the changes below reach the glass together at the next one. */
        const float dt = kode_screen_wait_frame();

        if ( kode_button_was_pressed(KODE_BUTTON_BOTTOM) && s_kody.ready && s_pong.ready )
        {
            on_kody = !on_kody;
            if ( on_kody )
            {
                (void)kode_screen_show(s_kody.screen);
            }
            else
            {
                pong_shown();
                (void)kode_screen_show(s_pong.screen);
            }
        }
        if ( 0.0f < dt )
        {
            const kode_buttons_t buttons = kode_button_read_all();

            if ( on_kody )
            {
                kody_step(&s_kody, &buttons, dt);
            }
            else
            {
                pong_step(&s_pong, &buttons, dt);
            }
        }
    }
}
