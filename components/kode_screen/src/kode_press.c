/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_press.c
 * @brief One hit test over the system stage, the widgets and the app's
 *        stage, and one press per contact (kode_press.h).
 */
#include "kode_press.h"

#include <stddef.h>
#include <string.h>

#include "kode_look.h"
#include "kode_stage.h"
#include "kstage_node.h"

_Static_assert(KODE_WSTAGE_COLUMN < KODE_PRESS_SCROLLS, "the column's scroller is one of the glass's");

/** @brief The acts of one sample, as they are written. */
typedef struct {
    kode_press_out_t   *out; /**< Where they go. */
    uint32_t            cap; /**< Room there. */
    uint32_t            n;   /**< Written so far. */
    const kode_press_t *p;   /**< The contact: every act names its screen. */
} acts_t;

/**
 * @brief Write one act; one past the room is dropped.
 * @param a      The acts.
 * @param act    What to do.
 * @param widget The widget's place, or the scroller's.
 * @param value  A widget's value.
 * @param down   The press look.
 */
static void act_push(acts_t *a, kode_press_do_t act, uint32_t widget, int32_t value, bool down)
{
    if ( a->n < a->cap )
    {
        kode_press_out_t *const o = &a->out[a->n];

        o->act    = act;
        o->widget = widget;
        o->value  = value;
        o->node   = 0U;
        o->down   = down;
        o->slot   = a->p->slot;
        o->gen    = a->p->gen;
        a->n++;
    }
}

/**
 * @brief Write the act of a landing on the app's stage.
 * @param a    The acts.
 * @param node The node, as the app holds it.
 */
static void act_touched(acts_t *a, uint32_t node)
{
    const uint32_t at = a->n;

    act_push(a, KODE_PRESS_DO_TOUCHED, KODE_WSTAGE_NONE, 0, true);
    if ( at < a->n )
    {
        a->out[at].node = node;
    }
}

/**
 * @brief Whether the contact's screen is the one shown, on a lit glass.
 * @param p The contact.
 * @param g The glass.
 * @return true while it is.
 */
static bool press_shown(const kode_press_t *p, const kode_press_glass_t *g)
{
    return (p->slot == g->slot) && (p->gen == g->gen) && !g->parked;
}

/**
 * @brief Whether the contact's widget still takes what it asks: its screen
 *        shown with nothing of the system over it, the node found still
 *        its, and the widget neither hidden nor removed.
 * @param p The contact, on a widget.
 * @param g The glass.
 * @return true while it does.
 */
static bool press_holds(const kode_press_t *p, const kode_press_glass_t *g)
{
    bool holds = press_shown(p, g) && !g->notice && !g->compass && (NULL != g->ws) && (NULL != g->d);

    if ( holds )
    {
        holds = (p->widget == kode_wstage_widget_of(g->ws, p->node, NULL)) && (p->widget < g->d->count);
    }
    if ( holds )
    {
        holds = (0U == ((uint32_t)g->d->flag[p->widget] & (KODE_LOOK_WIDGET_HIDDEN | KODE_LOOK_WIDGET_GONE)));
    }
    return holds;
}

/**
 * @brief The directions a widget's press may claim, and the scroller a
 *        vertical one feeds.
 * @param p The contact, on a widget; its scroller is set.
 * @param g The glass.
 * @return KUI_GESTURE_DIR_* bits.
 */
static uint8_t press_dirs(kode_press_t *p, const kode_press_glass_t *g)
{
    const uint8_t kind    = g->d->kind[p->widget];
    const float   column  = kode_wstage_scroll_max(g->ws, KODE_WSTAGE_COLUMN);
    uint8_t       allowed = 0U;

    p->scroll   = NULL;
    p->scroller = KODE_WSTAGE_NONE;
    if ( (uint8_t)KODE_WIDGET_KIND_SLIDER == kind )
    {
        allowed = (uint8_t)KUI_GESTURE_DIR_HORZ;
    }
    if ( (NULL != g->scroll) && (0U == ((uint32_t)g->d->flag[p->widget] & KODE_LOOK_WIDGET_PLACED))
         && (0.0f < column) )
    {
        p->scroll   = &g->scroll[KODE_WSTAGE_COLUMN];
        p->scroller = KODE_WSTAGE_COLUMN;
        allowed |= (uint8_t)KUI_GESTURE_DIR_VERT;
    }
    return allowed;
}

/**
 * @brief A slider's value under a point, sent when it differs from the one shown.
 * @param p The contact, on a slider that holds.
 * @param g The glass.
 * @param x The point's column.
 * @param a The acts.
 */
static void press_slide(const kode_press_t *p, const kode_press_glass_t *g, int32_t x, acts_t *a)
{
    const int32_t v = kode_wstage_slider_value(g->ws, g->d, p->widget, x);

    if ( v != g->d->value[p->widget] )
    {
        act_push(a, KODE_PRESS_DO_VALUE, p->widget, v, false);
    }
}

/**
 * @brief A tap on a widget that holds: a button taps, a switch flips, a
 *        slider takes the value under the lift; any other sends nothing.
 * @param p The contact.
 * @param g The glass.
 * @param x The lift's column.
 * @param a The acts.
 */
static void press_tap(const kode_press_t *p, const kode_press_glass_t *g, int32_t x, acts_t *a)
{
    switch ( g->d->kind[p->widget] )
    {
        case KODE_WIDGET_KIND_BUTTON: {
            act_push(a, KODE_PRESS_DO_TAP, p->widget, 0, false);
            break;
        }
        case KODE_WIDGET_KIND_SWITCH: {
            int32_t on = KODE_WIDGET_SWITCH_ON;

            if ( KODE_WIDGET_SWITCH_OFF != g->d->value[p->widget] )
            {
                on = KODE_WIDGET_SWITCH_OFF;
            }
            act_push(a, KODE_PRESS_DO_VALUE, p->widget, on, false);
            break;
        }
        case KODE_WIDGET_KIND_SLIDER: {
            press_slide(p, g, x, a);
            break;
        }
        default: {
            /* takes the touch and sends nothing */
            break;
        }
    }
}

/**
 * @brief A landing on the widget stage: the widget whose node is at the point.
 * @param p The contact, fresh.
 * @param g The glass, its compass page down.
 * @param t The sample.
 * @return true when a widget took it.
 */
static bool press_find_widget(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t)
{
    bool found = false;

    if ( (NULL != g->ws) && (NULL != g->d) )
    {
        uint32_t       part = KODE_WSTAGE_PARTS;
        const uint32_t node = kode_stage_hit(kode_wstage_stage(g->ws), (float)t->x, (float)t->y);
        const uint32_t w    = kode_wstage_widget_of(g->ws, node, &part);

        if ( (w < KODE_WIDGETS_MAX) && (w < g->d->count) )
        {
            p->on     = KODE_PRESS_ON_WIDGET;
            p->widget = w;
            p->part   = part;
            p->node   = node;
            found     = true;
        }
    }
    return found;
}

/**
 * @brief A landing in the shown body of a column that overflows, on no node
 *        that takes a touch: the column holds it for a vertical drag.
 * @param p The contact, fresh.
 * @param g The glass, its compass page down.
 * @param t The sample.
 * @return true when the column took it.
 */
static bool press_find_column(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t)
{
    bool found = false;

    if ( (NULL != g->ws) && (NULL != g->d) && (NULL != g->scroll) )
    {
        const kstage_t *const k     = kode_stage_read(kode_wstage_stage(g->ws));
        const bool            over  = (0.0f < kode_wstage_scroll_max(g->ws, KODE_WSTAGE_COLUMN));
        const uint32_t        count = kstage_count(k);
        uint32_t              clip  = KSTAGE_NODE_NONE;

        for ( uint32_t j = 0U; over && (KSTAGE_NODE_NONE == clip) && (j < count); j++ )
        {
            const uint32_t n    = kstage_node_at(k, j);
            uint32_t       part = KODE_WSTAGE_PARTS;

            if ( (KODE_WSTAGE_COLUMN == kode_wstage_widget_of(g->ws, n, &part)) && (KODE_WSTAGE_PART_GROUP == part) )
            {
                clip = n;
            }
        }

        /* The clipping group hangs from the stage's root: its place is a glass place. */
        const kstage_node_t *const body = kstage_node_get(k, clip);
        const float                x    = (float)t->x;
        const float                y    = (float)t->y;

        if ( (NULL != body) && (body->x <= x) && (x < (body->x + body->w)) && (body->y <= y)
             && (y < (body->y + body->h)) )
        {
            p->on       = KODE_PRESS_ON_WIDGET;
            p->widget   = KODE_WSTAGE_COLUMN;
            p->part     = KODE_WSTAGE_PART_GROUP;
            p->node     = clip;
            p->scroll   = &g->scroll[KODE_WSTAGE_COLUMN];
            p->scroller = KODE_WSTAGE_COLUMN;
            found       = true;
        }
    }
    return found;
}

/**
 * @brief Grab the contact's scroller at the landing: a finger on content in
 *        flight catches it where it is.
 * @param p    The contact; nothing is done with no scroller.
 * @param t    The sample.
 * @param t_ms The clock now.
 * @param a    The acts.
 */
static void press_grab(const kode_press_t *p, TouchEvt const *t, uint32_t t_ms, acts_t *a)
{
    if ( NULL != p->scroll )
    {
        const bool moving = (KUI_SCROLL_THROW == p->scroll->phase) || (KUI_SCROLL_SETTLE == p->scroll->phase);

        kui_scroll_grab(p->scroll, (int32_t)t->y, t_ms);
        if ( moving )
        {
            act_push(a, KODE_PRESS_DO_SCROLL, p->scroller, 0, false);
        }
    }
}

/**
 * @brief Let the contact's scroller go as a lift with no speed does: it
 *        rests where it is, or springs back to an end it was pulled past.
 *        The contact holds no scroller afterwards.
 * @param p    The contact.
 * @param t_ms The clock now.
 */
static void press_let_go(kode_press_t *p, uint32_t t_ms)
{
    if ( NULL != p->scroll )
    {
        kui_scroll_grab(p->scroll, p->scroll->last_y, t_ms);
        kui_scroll_release(p->scroll, t_ms);
        p->scroll = NULL;
    }
}

/**
 * @brief Whether the contact is dropped: another screen shown, the
 *        glass parked, or the notice or the compass page up over it.
 * @param p The contact.
 * @param g The glass.
 * @return true when it is.
 */
static bool press_dropped(const kode_press_t *p, const kode_press_glass_t *g)
{
    return (!press_shown(p, g)) || g->notice || g->compass;
}

/**
 * @brief A landing: find what holds the contact and say what it asks at once.
 * @param p    The contact, with no finger down.
 * @param g    The glass.
 * @param t    The sample.
 * @param t_ms The clock now.
 * @param a    The acts.
 */
static void press_land(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t, uint32_t t_ms, acts_t *a)
{
    uint8_t allowed = 0U;

    (void)memset(p, 0, sizeof(*p));
    p->live     = true;
    p->on       = KODE_PRESS_ON_NONE;
    p->slot     = g->slot;
    p->gen      = g->gen;
    p->widget   = KODE_WSTAGE_NONE;
    p->scroller = KODE_WSTAGE_NONE;
    if ( g->parked )
    {
        act_push(a, KODE_PRESS_DO_WAKE, KODE_WSTAGE_NONE, 0, false);
    }
    else if ( g->notice )
    {
        p->on   = KODE_PRESS_ON_SYSTEM;
        p->part = KODE_PRESS_PART_NOTICE;
    }
    else if ( g->compass )
    {
        p->on   = KODE_PRESS_ON_SYSTEM;
        p->part = KODE_PRESS_PART_COMPASS;
    }
    else if ( press_find_widget(p, g, t) )
    {
        allowed = press_dirs(p, g);
        press_grab(p, t, t_ms, a);
        if ( (uint8_t)KODE_WIDGET_KIND_BUTTON == g->d->kind[p->widget] )
        {
            p->looked = true;
            act_push(a, KODE_PRESS_DO_LOOK, p->widget, 0, true);
        }
    }
    else
    {
        p->node = kode_stage_screen_hit(g->app, (int32_t)t->x, (int32_t)t->y, g->glass_w, g->glass_h);
        if ( 0U != p->node )
        {
            p->on = KODE_PRESS_ON_STAGE;
            act_touched(a, p->node);
        }
        else if ( press_find_column(p, g, t) )
        {
            allowed = (uint8_t)KUI_GESTURE_DIR_VERT;
            press_grab(p, t, t_ms, a);
        }
        else
        {
            /* nothing takes it */
        }
    }
    kui_gesture_press(&p->gesture, (int32_t)t->x, (int32_t)t->y, allowed, g->parked);
}

/**
 * @brief The finger moved: a claimed vertical drag scrolls, a claimed
 *        horizontal one moves a slider.
 * @param p    The contact, a finger down.
 * @param g    The glass.
 * @param t    The sample.
 * @param t_ms The clock now.
 * @param a    The acts.
 */
static void press_move(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t, uint32_t t_ms, acts_t *a)
{
    const kui_gesture_state_t st = kui_gesture_move(&p->gesture, (int32_t)t->x, (int32_t)t->y);

    if ( press_dropped(p, g) )
    {
        press_let_go(p, t_ms);
    }
    if ( (KODE_PRESS_ON_WIDGET == p->on) && (KUI_GESTURE_CLAIMED == st) )
    {
        const bool vertical = (0U != ((uint32_t)p->gesture.dir & KUI_GESTURE_DIR_VERT));

        if ( !p->claimed )
        {
            p->claimed = true;
            if ( vertical && p->looked )
            {
                p->looked = false;
                act_push(a, KODE_PRESS_DO_LOOK, p->widget, 0, false);
            }
        }
        if ( vertical )
        {
            if ( NULL != p->scroll )
            {
                kui_scroll_follow(p->scroll, (int32_t)t->y, t_ms);
                act_push(a, KODE_PRESS_DO_SCROLL, p->scroller, 0, false);
            }
        }
        else if ( press_holds(p, g) )
        {
            press_slide(p, g, (int32_t)t->x, a);
        }
        else
        {
            /* a dropped slider moves nothing */
        }
    }
}

/**
 * @brief The finger lifted: the look comes back, the scroller is let go,
 *        and a tap acts on what still holds the contact.
 * @param p    The contact, a finger down; ends with none.
 * @param g    The glass.
 * @param t    The sample.
 * @param t_ms The clock now.
 * @param a    The acts.
 */
static void press_lift(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t, uint32_t t_ms, acts_t *a)
{
    const kui_gesture_state_t st  = kui_gesture_release(&p->gesture, (int32_t)t->x, (int32_t)t->y);
    const bool                tap = (KUI_GESTURE_TAP == st) && !t->stale;

    if ( p->looked )
    {
        act_push(a, KODE_PRESS_DO_LOOK, p->widget, 0, false);
    }
    const bool dropped = press_dropped(p, g);

    if ( t->stale || dropped )
    {
        press_let_go(p, t_ms);
    }
    else if ( NULL != p->scroll )
    {
        kui_scroll_release(p->scroll, t_ms);
    }
    else
    {
        /* no scroller held */
    }
    if ( (KODE_PRESS_ON_SYSTEM == p->on) && tap && (KODE_PRESS_PART_NOTICE == p->part) && g->notice && !g->parked )
    {
        act_push(a, KODE_PRESS_DO_CLOSE, KODE_WSTAGE_NONE, 0, false);
    }
    else if ( KODE_PRESS_ON_WIDGET != p->on )
    {
        /* the app's stage was sent the landing alone */
    }
    else if ( !press_holds(p, g) )
    {
        /* a dropped widget taps nothing */
    }
    else
    {
        if ( tap )
        {
            press_tap(p, g, (int32_t)t->x, a);
        }
        else if ( p->claimed && !t->stale && (0U != ((uint32_t)p->gesture.dir & KUI_GESTURE_DIR_HORZ)) )
        {
            press_slide(p, g, (int32_t)t->x, a);
        }
        else
        {
            /* a drag claimed for the scroller, or one rejected, taps nothing */
        }
    }
    (void)memset(p, 0, sizeof(*p));
    p->on     = KODE_PRESS_ON_NONE;
    p->widget = KODE_WSTAGE_NONE;
}

uint32_t kode_press_sample(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t, uint32_t t_ms,
                           kode_press_out_t out[], uint32_t cap)
{
    acts_t a = { out, cap, 0U, p };

    if ( KODE_PRESS_OUT_MAX < cap )
    {
        a.cap = KODE_PRESS_OUT_MAX;
    }
    if ( (NULL != p) && (NULL != g) && (NULL != t) && (NULL != out) )
    {
        if ( t->pressed && !p->live )
        {
            press_land(p, g, t, t_ms, &a);
        }
        else if ( t->pressed )
        {
            press_move(p, g, t, t_ms, &a);
        }
        else if ( p->live )
        {
            press_lift(p, g, t, t_ms, &a);
        }
        else
        {
            /* a release with no finger down */
        }
    }
    return a.n;
}
