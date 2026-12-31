/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_press.h
 * @brief One hit test over the system stage, the widgets and the app's
 *        stage, and one press per contact, with no Active Object call. Private to kode_screen; never installed.
 *
 * Given what the glass shows and a touch sample, kode_press_sample() answers
 * the acts the sample asks, in order; the caller turns each into what the
 * screen does (an app's event, a look, a scroll). The feed has one contact: a
 * sample pressed after one pressed is the same finger moving, wherever it is,
 * and a remote sample counts as a thumb's.
 *
 * A landing is tested once, in this order, and what it finds holds the
 * contact until the lift:
 *
 * 1. A parked glass: the landing wakes it and its contact acts on nothing,
 *    the wake included.
 * 2. The system stage: the critical notice and the compass card take every
 *    landing, the notice over the card. A tap acts when it lands and lifts on
 *    the same button (kode_card_hit()): the notice's closes it, the card's is
 *    answered (KODE_PRESS_DO_ANSWER). A tap anywhere else does nothing.
 * 3. The widget stage, unless the compass card shows: the node kstage_hit()
 *    finds at the glass point, mapped to its widget by
 *    kode_wstage_widget_of(). A node that takes no touch is passed over.
 * 4. The app's stage: kode_stage_screen_hit(), whose node is sent at the
 *    landing (KODE_PRESS_DO_TOUCHED).
 * 5. The widget stage's body, when the landing is inside the column's
 *    shown body: a scrolling list whose view holds the point (a gap
 *    between its rows, the room beside them) holds the contact as a landing
 *    on its rows does, and chooses nothing; elsewhere the column holds it
 *    when it overflows. Either takes a vertical drag alone and taps
 *    nothing, so a page of lines that take no touch scrolls.
 *
 * A widget's press is a kui_gesture_t started at the landing with the
 * directions its place allows: vertical where its column or the list itself
 * scrolls, horizontal for a slider. A claimed vertical drag goes to one
 * scroller and ends the widget's press with no tap: on a list that scrolls,
 * the list's when it can move the drag's way (it overflows and is not at
 * that end), else the column's when the column overflows; the one chosen at
 * the claim keeps the drag. A list placed by hand is one stepping row and
 * passes no drag to the column. A claimed horizontal drag on a slider sends
 * its value at each sample that changes it. A lift within KUI_GESTURE_TAP_PX
 * of the landing that no drag claimed is a tap: a button taps, a switch
 * flips, a slider takes the value at the lift, a scrolling list sends the
 * row the finger landed on (the one chosen already included; a landing
 * off its rows sends nothing), a stepping list steps by the half of its row the
 * lift is on and sends nothing at either end. No row past the list's rows
 * as it holds them at the lift is sent. A button looks pressed from the
 * landing until the lift or the claim.
 *
 * A contact is dropped when its screen (slot, gen) is another than the one
 * shown, when the notice or the compass page is up over it, or when the
 * glass is parked; a contact on a widget also when that widget is hidden or
 * removed. A widget is found by its place, which names it for its screen's
 * life: a layout that remakes its nodes (another widget made, hidden or
 * removed, the mode changed) keeps the contact, its tap at the lift, its
 * slider's drag from where the finger is, and its button's look. A dropped
 * contact taps and sends nothing,
 * and a lift the touch feed calls stale taps nothing. A dropped or stale
 * contact lets its scroller go at once, as a lift with no speed does: it
 * rests where it is, or springs back to an end it was pulled past, and is
 * not followed after. A button whose look went down always gets it back,
 * at the claim or the lift; every act names the contact's own screen, so
 * the look goes back to that screen's widget stage whichever is shown.
 */
#ifndef KODE_PRESS_H_
#define KODE_PRESS_H_

#include <stdbool.h>
#include <stdint.h>

#include "kode_stage_screen.h"
#include "kode_wdesc.h"
#include "kode_wstage.h"
#include "kqp_signals.h"
#include "kui_gesture.h"
#include "kui_scroll.h"

#define KODE_PRESS_OUT_MAX 2U                        /**< Acts one sample can ask: a look and a tap, a scroll and a look, or two scrolls (a list and its column caught at one landing). */
#define KODE_PRESS_SCROLLS (KODE_WSTAGE_COLUMN + 1U) /**< A screen's scrollers, by widget place, the column's at KODE_WSTAGE_COLUMN. */

#define KODE_PRESS_PART_NOTICE  0U /**< A contact the system stage holds: the critical notice took it. */
#define KODE_PRESS_PART_COMPASS 1U /**< A contact the system stage holds: the compass page took it.    */

/** @brief What holds a contact. */
typedef enum {
    KODE_PRESS_ON_NONE = 0, /**< Nothing: no contact, a landing on nothing, or one that only woke the glass. */
    KODE_PRESS_ON_SYSTEM,   /**< The system stage: the notice or the compass page. */
    KODE_PRESS_ON_WIDGET,   /**< A widget of the widget stage, or its column (widget KODE_WSTAGE_COLUMN). */
    KODE_PRESS_ON_STAGE     /**< A node of the app's stage. */
} kode_press_on_t;

/** @brief What one act asks of the screen. */
typedef enum {
    KODE_PRESS_DO_NONE = 0, /**< Nothing. */
    KODE_PRESS_DO_WAKE,     /**< Wake the parked glass. */
    KODE_PRESS_DO_TAP,      /**< Button @c widget was tapped. */
    KODE_PRESS_DO_VALUE,    /**< Widget @c widget takes @c value: a switch flipped, a slider moved. */
    KODE_PRESS_DO_ROW,      /**< List @c widget chose row @c value. */
    KODE_PRESS_DO_LOOK,     /**< Button @c widget looks pressed while @c down, of the contact's own screen. */
    KODE_PRESS_DO_SCROLL,   /**< Scroller @c widget moved: its content goes to kui_scroll_pos(). */
    KODE_PRESS_DO_CLOSE,    /**< Close the critical notice. */
    KODE_PRESS_DO_ANSWER,   /**< The compass card's button @c value was tapped. */
    KODE_PRESS_DO_TOUCHED   /**< Stage node @c node was landed on: send KODE_EVENT_NODE_TOUCHED at the sample's point. */
} kode_press_do_t;

/** @brief One act a sample asks. */
typedef struct {
    kode_press_do_t act;    /**< What to do. */
    uint32_t        widget; /**< The widget's place, or KODE_WSTAGE_COLUMN for the column's scroller. */
    int32_t         value;  /**< The value a widget takes; the row a list chose. */
    uint32_t        node;   /**< The app's stage node, as the app holds it (kode_stage_node_make()). */
    bool            down;   /**< The press look: true while down. */
    uint32_t        slot;   /**< The slot of the contact's screen: the one a LOOK or a SCROLL belongs to. */
    uint32_t        gen;    /**< That screen's generation. */
} kode_press_out_t;

/** @brief What the glass shows, handed with every sample. */
typedef struct {
    bool                       parked;  /**< The glass is dark: a landing only wakes it. */
    bool                       notice;  /**< The critical notice is up. */
    bool                       compass; /**< The compass card is up. */
    uint32_t                   buttons; /**< How many buttons the compass card has. */
    kode_wstage_t             *ws;      /**< The shown screen's widget stage; NULL for none. */
    const kode_wdesc_t        *d;       /**< Its description; NULL for none. */
    const kode_stage_screen_t *app;     /**< The shown screen's stage holder; NULL for none. */
    kui_scroll_t              *scroll;  /**< Its scrollers, KODE_PRESS_SCROLLS of them by widget place; NULL for none. */
    uint32_t                   slot;    /**< The shown screen's slot. */
    uint32_t                   gen;     /**< Its generation. */
    uint32_t                   glass_w; /**< The glass's width. */
    uint32_t                   glass_h; /**< Its height. */
} kode_press_glass_t;

/** @brief One contact, from its landing to its lift. Zero it before the first sample. */
typedef struct kode_press {
    kode_press_on_t on;       /**< What holds it. */
    uint32_t        slot;     /**< The screen shown at the landing. */
    uint32_t        gen;      /**< Its generation. */
    uint32_t        widget;   /**< The widget's place; KODE_WSTAGE_COLUMN for the column; KODE_WSTAGE_NONE for none. */
    uint32_t        part;     /**< The widget's part (KODE_WSTAGE_PART_*), or KODE_PRESS_PART_* on the system stage. */
    uint32_t        node;     /**< On the stage, the app's node as the app holds it; else 0. */
    uint32_t        hides;    /**< The widget's kode_wstage_hides() at the landing. */
    uint32_t        button;   /**< The button of a system card the finger landed on; 0 for none. */
    kui_gesture_t   gesture;  /**< The finger's gesture since the landing. */
    kui_scroll_t   *scroll;   /**< The scroller a vertical drag feeds; NULL for none. */
    uint32_t        scroller; /**< Its place among the glass's scrollers; KODE_WSTAGE_NONE for none. */
    kui_scroll_t   *chain;    /**< The column a list's drag may pass to at the claim; NULL for none. */
    int32_t         row;      /**< The scrolling list's row the finger landed on, from 0; -1 for none. */
    bool            claimed;  /**< A drag was claimed. */
    bool            looked;   /**< The button's look is down. */
    bool            live;     /**< A finger is down. */
} kode_press_t;

/**
 * @brief Take one touch sample and say the acts it asks.
 *
 * A sample pressed with no finger down is a landing, tested as the file says;
 * pressed with one down, a move; released with one down, the lift. A release
 * with no finger down asks nothing. The press calls the scroller's grab,
 * follow and release itself; every other change is the caller's, by the
 * acts. A scroller the press holds stays valid until the lift: the
 * caller keeps a screen's scrollers while one of its contacts is down,
 * whether or not the screen is still shown, and a caller that frees a
 * screen mid-contact sends a stale lift first.
 *
 * @param p    The contact.
 * @param g    What the glass shows now.
 * @param t    The sample.
 * @param t_ms The clock now.
 * @param out  Receives the acts, in order.
 * @param cap  Room in @p out; acts past it are dropped. A sample asks
 *             KODE_PRESS_OUT_MAX at most, and no more are written.
 * @return How many acts were written; 0 for a NULL argument.
 */
uint32_t kode_press_sample(kode_press_t *p, const kode_press_glass_t *g, TouchEvt const *t, uint32_t t_ms,
                           kode_press_out_t out[], uint32_t cap);

#endif /* KODE_PRESS_H_ */
