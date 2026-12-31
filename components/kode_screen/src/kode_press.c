/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_press.c
 * @brief One hit test over the system stage, the widgets and the app's
 *        stage, and one press per contact (kode_press.h).
 */
#include "kode_press.h"

#include <stddef.h>
#include <string.h>

#include "kode_card.h"
#include "kode_look.h"
#include "kode_stage.h"
#include "kstage_node.h"

#define KODE_PRESS_ROW_NONE (-1) /**< No row of a list: what a landing off its rows holds. */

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
 *        shown with nothing of the system over it, and the widget at its
 *        place neither hidden nor removed. A place names one widget for its
 *        screen's life, so a widget laid out again under the finger is
 *        found at it, whatever nodes draw it.
 * @param p The contact, on a widget.
 * @param g The glass.
 * @return true while it does.
 */
static bool press_holds(const kode_press_t *p, const kode_press_glass_t *g)
{
    bool holds = press_shown(p, g) && !g->notice && !g->compass && (NULL != g->ws) && (NULL != g->d);

    if ( holds )
    {
        holds = (p->widget < g->d->count) && (p->widget < KODE_WIDGETS_MAX);
    }
    if ( holds )
    {
        holds = (kode_wstage_hides(g->ws, p->widget) == p->hides);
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
    const bool    rows    = kode_wstage_list_scrolls(g->d, p->widget);
    const float   list    = kode_wstage_scroll_max(g->ws, p->widget);
    const float   column  = kode_wstage_scroll_max(g->ws, KODE_WSTAGE_COLUMN);
    const bool    laid    = (0U == ((uint32_t)g->d->flag[p->widget] & KODE_LOOK_WIDGET_PLACED));
    uint8_t       allowed = 0U;
    kui_scroll_t *col     = NULL;

    p->scroll   = NULL;
    p->chain    = NULL;
    p->scroller = KODE_WSTAGE_NONE;
    if ( (uint8_t)KODE_WIDGET_KIND_SLIDER == kind )
    {
        allowed = (uint8_t)KUI_GESTURE_DIR_HORZ;
    }
    if ( (NULL != g->scroll) && laid && (0.0f < column) )
    {
        col = &g->scroll[KODE_WSTAGE_COLUMN];
    }
    if ( (NULL != g->scroll) && ((uint8_t)KODE_WIDGET_KIND_LIST == kind) && rows && (0.0f < list) )
    {
        /* A list's own rows take a vertical drag first; the column, when it overflows, may take it at the claim. */
        p->scroll   = &g->scroll[p->widget];
        p->scroller = p->widget;
        p->chain    = col;
        allowed |= (uint8_t)KUI_GESTURE_DIR_VERT;
    }
    else if ( NULL != col )
    {
        p->scroll   = col;
        p->scroller = KODE_WSTAGE_COLUMN;
        allowed |= (uint8_t)KUI_GESTURE_DIR_VERT;
    }
    else
    {
        /* no vertical drag is born here */
    }
    return allowed;
}

/**
 * @brief A tap on a list: a scrolling list chooses the row the finger landed
 *        on, the one already chosen included; a
 *        stepping list steps by the half of its row the finger lifted on, and
 *        sends nothing at either end. A row past the list's rows, as it holds
 *        them at the lift, is never sent.
 * @param p The contact, on a list that holds.
 * @param g The glass.
 * @param x The lift's column.
 * @param a The acts.
 */
static void press_list_tap(const kode_press_t *p, const kode_press_glass_t *g, int32_t x, acts_t *a)
{
    const kode_wrows_t *const rows = g->d->rows[p->widget];
    const int32_t             now  = g->d->value[p->widget];
    int32_t                   row  = KODE_PRESS_ROW_NONE;

    if ( NULL == rows )
    {
        /* a list with no memory for its rows chooses nothing */
    }
    else if ( kode_wstage_list_scrolls(g->d, p->widget) )
    {
        /* The row the finger landed on: a layout moved meanwhile changes nothing. */
        row = p->row;
    }
    else
    {
        const uint32_t node = kode_wstage_part_node(g->ws, p->widget, KODE_WSTAGE_PART_ROW);
        kstage_box_t   box;

        if ( KODE_OK == kstage_node_box(kode_stage_read(kode_wstage_stage(g->ws)), node, &box) )
        {
            const int32_t dir  = kode_look_list_half((int32_t)box.x, (int32_t)box.w, x);
            const int32_t next = kode_look_list_step(now, rows->count, dir);

            if ( next != now )
            {
                row = next;
            }
        }
    }
    if ( (NULL != rows) && (0 <= row) && ((uint32_t)row < rows->count) )
    {
        act_push(a, KODE_PRESS_DO_ROW, p->widget, row, false);
    }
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
        case KODE_WIDGET_KIND_LIST: {
            press_list_tap(p, g, x, a);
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
            p->hides  = kode_wstage_hides(g->ws, w);
            found     = true;
            if ( KODE_WSTAGE_PART_ROW == part )
            {
                p->row = kode_wstage_row_at(g->ws, g->d, w, (int32_t)t->y);
            }
        }
    }
    return found;
}

/**
 * @brief Whether a point is inside a group's clip box.
 * @param k    The stage.
 * @param node The group.
 * @param x    The point's column, glass pixels.
 * @param y    Its row.
 * @return true inside; false outside or for a node that is gone.
 */
static bool press_in_view(const kstage_t *k, uint32_t node, float x, float y)
{
    const kstage_node_t *const n  = kstage_node_get(k, node);
    kstage_box_t               at = { 0 };
    bool                       in = false;

    /* A group's box has no size and sits where it is on the glass; its clip box is its w x h from there. */
    if ( (NULL != n) && (KODE_OK == kstage_node_box(k, node, &at)) )
    {
        in = (at.x <= x) && (x < (at.x + n->w)) && (at.y <= y) && (y < (at.y + n->h));
    }
    return in;
}

/**
 * @brief A landing in the shown body of the column on no node that takes a
 *        touch: the scrolling list whose view holds the point holds it, as
 *        a landing on its rows does but choosing nothing; elsewhere in the
 *        body, the column holds it when it overflows. Either is held for a
 *        vertical drag alone.
 * @param p       The contact, fresh.
 * @param g       The glass, its compass page down.
 * @param t       The sample.
 * @param allowed Out: the directions it may claim; written when held.
 * @return true when a list or the column took it.
 */
static bool press_find_body(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t, uint8_t *allowed)
{
    bool found = false;

    if ( (NULL != g->ws) && (NULL != g->d) && (NULL != g->scroll) )
    {
        const kstage_t *const k    = kode_stage_read(kode_wstage_stage(g->ws));
        const float           x    = (float)t->x;
        const float           y    = (float)t->y;
        const uint32_t        clip = kode_wstage_part_node(g->ws, KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_GROUP);
        const bool            body = press_in_view(k, clip, x, y);
        const bool            over = (0.0f < kode_wstage_scroll_max(g->ws, KODE_WSTAGE_COLUMN));

        for ( uint32_t i = 0U; body && (!found) && (i < g->d->count) && (i < KODE_WIDGETS_MAX); i++ )
        {
            const uint32_t view  = kode_wstage_part_node(g->ws, i, KODE_WSTAGE_PART_GROUP);
            const bool     rows  = kode_wstage_list_scrolls(g->d, i);
            const bool     shown = (0U == ((uint32_t)g->d->flag[i] & (KODE_LOOK_WIDGET_HIDDEN | KODE_LOOK_WIDGET_GONE)));
            const bool     in    = press_in_view(k, view, x, y);

            if ( rows && shown && in )
            {
                p->on     = KODE_PRESS_ON_WIDGET;
                p->widget = i;
                p->part   = KODE_WSTAGE_PART_GROUP;
                p->hides  = kode_wstage_hides(g->ws, i);
                *allowed  = press_dirs(p, g);
                found     = true;
            }
        }
        if ( body && over && (!found) )
        {
            p->on       = KODE_PRESS_ON_WIDGET;
            p->widget   = KODE_WSTAGE_COLUMN;
            p->part     = KODE_WSTAGE_PART_GROUP;
            p->scroll   = &g->scroll[KODE_WSTAGE_COLUMN];
            p->scroller = KODE_WSTAGE_COLUMN;
            *allowed    = (uint8_t)KUI_GESTURE_DIR_VERT;
            found       = true;
        }
    }
    return found;
}

/**
 * @brief Grab a scroller at the landing: a finger on content in flight
 *        catches it where it is, and says so.
 * @param s     The scroller; NULL does nothing.
 * @param place Its place among the glass's scrollers.
 * @param t     The sample.
 * @param t_ms  The clock now.
 * @param a     The acts.
 */
static void scroll_catch(kui_scroll_t *s, uint32_t place, TouchEvt const *t, uint32_t t_ms, acts_t *a)
{
    if ( NULL != s )
    {
        const bool moving = (KUI_SCROLL_THROW == s->phase) || (KUI_SCROLL_SETTLE == s->phase);

        kui_scroll_grab(s, (int32_t)t->y, t_ms);
        if ( moving )
        {
            act_push(a, KODE_PRESS_DO_SCROLL, place, 0, false);
        }
    }
}

/**
 * @brief Grab the contact's scrollers at the landing, a list's before the
 *        column it chains to.
 * @param p    The contact.
 * @param t    The sample.
 * @param t_ms The clock now.
 * @param a    The acts.
 */
static void press_grab(const kode_press_t *p, TouchEvt const *t, uint32_t t_ms, acts_t *a)
{
    scroll_catch(p->scroll, p->scroller, t, t_ms, a);
    scroll_catch(p->chain, KODE_WSTAGE_COLUMN, t, t_ms, a);
}

/**
 * @brief Let a scroller go as a lift with no speed does: it rests where it
 *        is, or springs back to an end it was pulled past.
 * @param s    The scroller; NULL does nothing.
 * @param t_ms The clock now.
 */
static void scroll_let_go(kui_scroll_t *s, uint32_t t_ms)
{
    if ( NULL != s )
    {
        kui_scroll_grab(s, s->last_y, t_ms);
        kui_scroll_release(s, t_ms);
    }
}

/**
 * @brief Let every scroller of the contact go with no speed (scroll_let_go()).
 *        The contact holds none afterwards.
 * @param p    The contact.
 * @param t_ms The clock now.
 */
static void press_let_go(kode_press_t *p, uint32_t t_ms)
{
    scroll_let_go(p->scroll, t_ms);
    scroll_let_go(p->chain, t_ms);
    p->scroll = NULL;
    p->chain  = NULL;
}

/**
 * @brief A vertical drag claimed on a list that chains to the column: the
 *        list keeps it when it can move that way (it overflows and is not
 *        at that end), else the column takes it; the other is let go with
 *        no speed. Once decided, it stays.
 * @param p    The contact, its drag just claimed vertical.
 * @param t_ms The clock now.
 */
static void press_chain(kode_press_t *p, uint32_t t_ms)
{
    if ( NULL != p->chain )
    {
        const float max   = p->scroll->max;
        const float pos   = kui_scroll_pos(p->scroll);
        bool        moves = (0.0f < pos);

        if ( 0U != ((uint32_t)p->gesture.dir & KUI_GESTURE_DIR_UP) )
        {
            /* A finger going up scrolls toward the far end. */
            moves = (pos < max);
        }
        if ( moves && (0.0f < max) )
        {
            scroll_let_go(p->chain, t_ms);
        }
        else
        {
            scroll_let_go(p->scroll, t_ms);
            p->scroll   = p->chain;
            p->scroller = KODE_WSTAGE_COLUMN;
        }
        p->chain = NULL;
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
    p->row      = KODE_PRESS_ROW_NONE;
    if ( g->parked )
    {
        act_push(a, KODE_PRESS_DO_WAKE, KODE_WSTAGE_NONE, 0, false);
    }
    else if ( g->notice )
    {
        p->on     = KODE_PRESS_ON_SYSTEM;
        p->part   = KODE_PRESS_PART_NOTICE;
        p->button = kode_card_hit(1U, (int32_t)t->x, (int32_t)t->y);
    }
    else if ( g->compass )
    {
        p->on     = KODE_PRESS_ON_SYSTEM;
        p->part   = KODE_PRESS_PART_COMPASS;
        p->button = kode_card_hit(g->buttons, (int32_t)t->x, (int32_t)t->y);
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
        else if ( press_find_body(p, g, t, &allowed) )
        {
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
            if ( vertical )
            {
                press_chain(p, t_ms);
            }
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
 * @brief A tap on a system card: act on the button it landed and lifted on.
 * @param p The contact, held by the system stage.
 * @param g The glass.
 * @param t The lift.
 * @param a The acts.
 */
static void press_answer(const kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t, acts_t *a)
{
    const bool     notice = (KODE_PRESS_PART_NOTICE == p->part);
    uint32_t       count  = g->buttons;

    if ( notice )
    {
        count = 1U;
    }
    if ( (0U != p->button) && (kode_card_hit(count, (int32_t)t->x, (int32_t)t->y) == p->button) )
    {
        if ( notice && g->notice )
        {
            act_push(a, KODE_PRESS_DO_CLOSE, KODE_WSTAGE_NONE, 0, false);
        }
        else if ( (!notice) && g->compass && (!g->notice) )
        {
            act_push(a, KODE_PRESS_DO_ANSWER, KODE_WSTAGE_NONE, (int32_t)p->button, false);
        }
        else
        {
            /* the card it landed on is gone or covered */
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
        /* A column still chained was never claimed: it rests where the landing caught it. */
        kui_scroll_release(p->scroll, t_ms);
        scroll_let_go(p->chain, t_ms);
    }
    else
    {
        /* no scroller held */
    }
    if ( (KODE_PRESS_ON_SYSTEM == p->on) && tap && !g->parked )
    {
        press_answer(p, g, t, a);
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
