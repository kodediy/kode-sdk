/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_system_stage.c
 * @brief The system stage, the critical battery notice and the compass card as nodes (kode_system_stage.h).
 */
#include "kode_system_stage.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "kdrv_compose.h"
#include "khal_system.h"
#include "kode_card.h"
#include "kode_glass.h"
#include "kode_log.h"
#include "kui_notice.h"
#include "kui_text.h"

_Static_assert(KODE_SYSTEM_PASSES_MOST == KODE_GLASS_SYSTEM_PASSES, "the glass gives the system stage its passes");

/** @brief Log tag. */
#define TAG "kode.screen"

#define SYSTEM_ALIGN   8U   /**< Alignment asked for the system stage's block. */
#define SYSTEM_HALVES  2    /**< A side in halves: a part is centred by half its width. */
#define GLASS_MID      ((int32_t)KBSP_LCD_H_RES / SYSTEM_HALVES) /**< The glass's middle column. */
#define TITLE_W        370  /**< The title wraps here. */
#define LINE_W         350  /**< The line wraps here. */
#define TEXT_LINES     2U   /**< Lines the title and the line hold at most. */
#define ONE_LINE       1U   /**< A figure, its unit and a button's word are one line. */
#define ALONE_Y        96   /**< The title's top on a card with nothing over it. */
#define HERO_Y         152  /**< With a drawing over it, the words are centred from here... */
#define HERO_H         188  /**< ...on this height. */
#define LINE_GAP       14   /**< Between the title and the line. */
#define FIGURE_BASE    138  /**< The figure's and its unit's baseline. */
#define FIGURE_GAP     6    /**< Between the figure and its unit. */
#define FIGURE_BYTES   8U   /**< Bytes of the figure's text. */
#define FIGURE_MOST    100U /**< The most the figure says. */
#define PERMILLE_PCT   10U  /**< Permille of the border a per cent is. */
#define CARD_MASKS     8U   /**< A card's masks: the track, the border, the figure, its unit, the title, the line and two words. */

/** @brief One card on the stage: its group and the masks its labels name. */
typedef struct {
    uint32_t    group;            /**< Its group; KSTAGE_NODE_NONE while it is down. */
    int32_t     layer;            /**< The layer of its nodes. */
    const char *name;             /**< As the log names it. */
    uint8_t    *mask[CARD_MASKS]; /**< Each mask, its label's by reference; NULL for none. */
    uint32_t    label[CARD_MASKS]; /**< Each mask's label. */
    uint32_t    masks;            /**< How many of them are taken. */
    uint32_t    still;            /**< How many of them, the first ones, no progress changes. */
    uint32_t    refused;          /**< Bytes PSRAM refused while it was built. */
    uint32_t    nodes;            /**< Nodes the stage refused while it was built. */
} layer_t;

/** @brief The system stage. */
struct kode_system {
    kode_stage_t      *stage;  /**< Its stage, of the glass's size. */
    const kode_card_t *card;   /**< The compass card up; NULL while it is down. */
    layer_t            page;   /**< The compass card's nodes. */
    layer_t            notice; /**< The notice's. */
};

/**
 * @brief Add a node under a card's group, on its layer.
 * @param s    The system stage.
 * @param l    The card; its group exists.
 * @param kind What it is.
 * @param node Receives its handle; KSTAGE_NODE_NONE on a refusal.
 * @return KODE_OK, or the first refusal, with no node left.
 */
static kode_status_t card_add(kode_system_t *s, const layer_t *l, kstage_kind_t kind, uint32_t *node)
{
    kode_status_t st = kode_stage_add(s->stage, kind, l->group, node);

    if ( KODE_OK == st )
    {
        st = kode_stage_set_layer(s->stage, *node, l->layer);
        if ( KODE_OK != st )
        {
            (void)kode_stage_remove(s->stage, *node);
            *node = KSTAGE_NODE_NONE;
        }
    }
    return st;
}

/**
 * @brief A rectangle of a card, opaque, with rounded corners.
 * @param s   The system stage.
 * @param l   The card.
 * @param x   Its left edge on the glass.
 * @param y   Its top edge.
 * @param w   Its width.
 * @param h   Its height.
 * @param r   Its corners' radius; the walk clamps it to half the shorter side.
 * @param rgb Its colour, 0xRRGGBB.
 * @return KODE_OK, or the first refusal, with no node left.
 */
static kode_status_t card_rect(kode_system_t *s, const layer_t *l, int32_t x, int32_t y, int32_t w, int32_t h,
                               float r, uint32_t rgb)
{
    uint32_t      n  = KSTAGE_NODE_NONE;
    kode_status_t st = card_add(s, l, KSTAGE_NODE_RECT, &n);

    if ( KODE_OK == st )
    {
        st = kode_stage_set_pos(s->stage, n, (float)x, (float)y);
    }
    if ( KODE_OK == st )
    {
        st = kode_stage_set_shape(s->stage, n, (float)w, (float)h);
    }
    if ( KODE_OK == st )
    {
        st = kode_stage_set_radius(s->stage, n, r);
    }
    if ( KODE_OK == st )
    {
        st = kode_stage_set_rgb(s->stage, n, rgb);
    }
    if ( (KODE_OK != st) && (KSTAGE_NODE_NONE != n) )
    {
        (void)kode_stage_remove(s->stage, n);
    }
    return st;
}

/**
 * @brief A blank mask of a card, not yet one of its own.
 * @param l     The card; counts the bytes when PSRAM refuses them.
 * @param bytes Its size.
 * @return The block; NULL when PSRAM refused it or the card has no place left.
 */
static uint8_t *card_mask(layer_t *l, uint32_t bytes)
{
    uint8_t *mask = NULL;

    if ( CARD_MASKS > l->masks )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the mask is bytes */
        mask = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)bytes);
        if ( NULL == mask )
        {
            l->refused += bytes;
        }
    }
    return mask;
}

/**
 * @brief Put a mask of card_mask() on the card as a label, which keeps it; a
 *        refused label frees it.
 * @param s    The system stage.
 * @param l    The card.
 * @param mask The mask; NULL puts nothing.
 * @param w    Its width.
 * @param h    Its height.
 * @param x    The label's left edge on the glass.
 * @param y    Its top edge.
 * @param ox   Columns from there to the mask's left edge.
 * @param oy   Rows from there to its top edge.
 * @param rgb  Its colour, 0xRRGGBB.
 */
static void card_label(kode_system_t *s, layer_t *l, uint8_t *mask, uint32_t w, uint32_t h, int32_t x, int32_t y,
                       int32_t ox, int32_t oy, uint32_t rgb)
{
    if ( NULL != mask )
    {
        const kstage_mask_t m  = { mask, w, h, w };
        uint32_t            n  = KSTAGE_NODE_NONE;
        kode_status_t       st = card_add(s, l, KSTAGE_NODE_LABEL, &n);

        if ( KODE_OK == st )
        {
            st = kode_stage_set_pos(s->stage, n, (float)x, (float)y);
        }
        if ( KODE_OK == st )
        {
            st = kode_stage_set_rgb(s->stage, n, rgb);
        }
        if ( KODE_OK == st )
        {
            st = kode_stage_set_mask(s->stage, n, &m, ox, oy);
        }
        if ( KODE_OK == st )
        {
            l->mask[l->masks]  = mask;
            l->label[l->masks] = n;
            l->masks++;
        }
        else
        {
            if ( KSTAGE_NODE_NONE != n )
            {
                (void)kode_stage_remove(s->stage, n);
            }
            l->nodes++;
            khal_free(mask);
        }
    }
}

/**
 * @brief Measure a text of a card.
 * @param text  Its words.
 * @param face  Its face.
 * @param wrap  The width it wraps at.
 * @param lines Lines it holds at most.
 * @return Its boxes; empty when the face measures nothing.
 */
static kui_text_box_t text_box(const char *text, kui_text_face_t face, int32_t wrap, uint32_t lines)
{
    const kui_text_style_t style = { face, wrap, lines, KUI_TEXT_CENTRE, 0U, 0U };
    kui_text_box_t         box   = { 0, 0, 0, 0, 0, 0, 0 };

    (void)kui_text_measure(text, strlen(text), &style, &box);
    return box;
}

/**
 * @brief Write a text on a card, its box's top left corner at (x, y), its mask
 *        cut to the box's width and height.
 * @param s     The system stage.
 * @param l     The card.
 * @param text  Its words.
 * @param face  Its face.
 * @param wrap  The width it wraps at.
 * @param lines Lines it holds at most.
 * @param box   text_box()'s of the same.
 * @param x     The box's left edge on the glass.
 * @param y     Its top edge.
 * @param rgb   Its colour, 0xRRGGBB.
 */
static void card_text(kode_system_t *s, layer_t *l, const char *text, kui_text_face_t face, int32_t wrap,
                      uint32_t lines, kui_text_box_t box, int32_t x, int32_t y, uint32_t rgb)
{
    const kui_text_style_t style = { face, wrap, lines, KUI_TEXT_CENTRE, 0U, 0U };
    int32_t                x0    = box.ink_x;
    int32_t                y0    = box.ink_y;
    int32_t                x1    = box.ink_x + box.ink_w;
    int32_t                y1    = box.ink_y + box.ink_h;

    if ( 0 > x0 )
    {
        x0 = 0;
    }
    if ( 0 > y0 )
    {
        y0 = 0;
    }
    if ( x1 > box.w )
    {
        x1 = box.w;
    }
    if ( y1 > box.h )
    {
        y1 = box.h;
    }
    if ( (x1 > x0) && (y1 > y0) )
    {
        const int32_t  wide = x1 - x0;
        const int32_t  high = y1 - y0;
        const uint32_t w    = (uint32_t)wide;
        const uint32_t h    = (uint32_t)high;
        uint8_t       *mask = card_mask(l, w * h);

        box.ink_x = x0;
        box.ink_y = y0;
        box.ink_w = wide;
        box.ink_h = high;
        if ( (NULL != mask) && (KODE_OK != kui_text_write(text, strlen(text), &style, &box, mask, NULL, w)) )
        {
            khal_free(mask);
            mask = NULL;
        }
        card_label(s, l, mask, w, h, x, y, x0, y0, rgb);
    }
}

/**
 * @brief The border round the glass, as much of it as @p permille.
 * @param s        The system stage.
 * @param l        The card.
 * @param permille Up to KODE_CARD_RING_FULL; 0 puts nothing.
 * @param rgb      Its colour, 0xRRGGBB.
 */
static void card_ring(kode_system_t *s, layer_t *l, uint32_t permille, uint32_t rgb)
{
    if ( 0U < permille )
    {
        uint8_t *mask = card_mask(l, KODE_CARD_RING_W * KODE_CARD_RING_H);

        if ( NULL != mask )
        {
            kode_card_ring(mask, permille);
        }
        card_label(s, l, mask, KODE_CARD_RING_W, KODE_CARD_RING_H, 0, 0, 0, 0, rgb);
    }
}

/**
 * @brief The progress in figures and its unit, centred together.
 * @param s   The system stage.
 * @param l   The card.
 * @param pct The progress, per cent.
 */
static void card_figure(kode_system_t *s, layer_t *l, uint32_t pct)
{
    char                 figure[FIGURE_BYTES];
    uint32_t             said = pct;
    kui_text_box_t       num;
    kui_text_box_t       unit;
    int32_t              x;

    if ( FIGURE_MOST < said )
    {
        said = FIGURE_MOST;
    }
    (void)snprintf(figure, sizeof(figure), "%" PRIu32, said);
    num  = text_box(figure, KUI_TEXT_FACE_NUMBER_80, TITLE_W, ONE_LINE);
    unit = text_box("%", KUI_TEXT_FACE_DISPLAY_40, TITLE_W, ONE_LINE);
    x    = GLASS_MID - ((num.w + FIGURE_GAP + unit.w) / SYSTEM_HALVES);
    card_text(s, l, figure, KUI_TEXT_FACE_NUMBER_80, TITLE_W, ONE_LINE, num, x, FIGURE_BASE - num.baseline,
              KUI_PALETTE_LIGHT_GREY);
    card_text(s, l, "%", KUI_TEXT_FACE_DISPLAY_40, TITLE_W, ONE_LINE, unit, x + num.w + FIGURE_GAP,
              FIGURE_BASE - unit.baseline, KUI_PALETTE_MEDIUM_GREY);
}

/**
 * @brief The title and the line, centred: under the drawing, or near the top
 *        of a card with none.
 * @param s    The system stage.
 * @param l    The card's nodes.
 * @param card Its words.
 * @param hero It has a drawing or a figure over them.
 */
static void card_words(kode_system_t *s, layer_t *l, const kode_card_t *card, bool hero)
{
    const kui_text_box_t title = text_box(card->title, KUI_TEXT_FACE_DISPLAY_40, TITLE_W, TEXT_LINES);
    kui_text_box_t       line  = { 0, 0, 0, 0, 0, 0, 0 };
    int32_t              high  = title.h;
    int32_t              y     = ALONE_Y;

    if ( NULL != card->line )
    {
        line = text_box(card->line, KUI_TEXT_FACE_BODY, LINE_W, TEXT_LINES);
        high += LINE_GAP + line.h;
    }
    if ( hero )
    {
        y = HERO_Y + ((HERO_H - high) / SYSTEM_HALVES);
    }
    card_text(s, l, card->title, KUI_TEXT_FACE_DISPLAY_40, TITLE_W, TEXT_LINES, title,
              GLASS_MID - (title.w / SYSTEM_HALVES), y, KUI_PALETTE_LIGHT_GREY);
    if ( NULL != card->line )
    {
        card_text(s, l, card->line, KUI_TEXT_FACE_BODY, LINE_W, TEXT_LINES, line,
                  GLASS_MID - (line.w / SYSTEM_HALVES), y + title.h + LINE_GAP, KUI_PALETTE_MEDIUM_GREY);
    }
}

/**
 * @brief The card's buttons: the one that acts yellow, the one that only
 *        leaves grey, a lone "OK" yellow.
 * @param s    The system stage.
 * @param l    The card's nodes.
 * @param card Its words.
 */
static void card_buttons(kode_system_t *s, layer_t *l, const kode_card_t *card)
{
    const uint32_t buttons = kode_card_buttons(card);
    const bool     ok      = kode_card_ok(card);

    for ( uint32_t which = KODE_CARD_LEFT; which <= buttons; which++ )
    {
        const char *word = card->left;
        uint32_t    rgb  = KUI_PALETTE_LIGHT_GREY;
        int32_t     x    = 0;
        int32_t     w    = 0;

        if ( KODE_CARD_RIGHT == which )
        {
            word = card->right;
        }
        if ( ok || (KODE_CARD_RIGHT == which) )
        {
            rgb = KUI_PALETTE_BOLD_YELLOW;
        }
        kode_card_button(buttons, which, &x, &w);
        if ( KODE_OK == card_rect(s, l, x, KODE_CARD_BUTTON_Y, w, KODE_CARD_BUTTON_H,
                                  (float)(KODE_CARD_BUTTON_H / SYSTEM_HALVES), rgb) )
        {
            const kui_text_box_t box = text_box(word, KUI_TEXT_FACE_DISPLAY_40, w, ONE_LINE);

            card_text(s, l, word, KUI_TEXT_FACE_DISPLAY_40, w, ONE_LINE, box, x + ((w - box.w) / SYSTEM_HALVES),
                      KODE_CARD_BUTTON_Y + ((KODE_CARD_BUTTON_H - box.h) / SYSTEM_HALVES), KUI_PALETTE_SOFT_BLACK);
        }
        else
        {
            l->nodes++;
        }
    }
}

/**
 * @brief Take a card down: its nodes, then its masks, which no node names and,
 *        between two frames, no frame names.
 * @param s The system stage.
 * @param l The card.
 */
static void card_down(kode_system_t *s, layer_t *l)
{
    if ( KSTAGE_NODE_NONE != l->group )
    {
        (void)kode_stage_remove(s->stage, l->group);
        l->group = KSTAGE_NODE_NONE;
    }
    for ( uint32_t i = 0U; i < CARD_MASKS; i++ )
    {
        khal_free(l->mask[i]);
        l->mask[i] = NULL;
    }
    l->masks = 0U;
    l->still = 0U;
}

/**
 * @brief Show a card, or hide it with all it holds.
 * @param s    The system stage.
 * @param l    The card; down, nothing changes.
 * @param show true to show it.
 */
static void card_show(kode_system_t *s, const layer_t *l, bool show)
{
    if ( KSTAGE_NODE_NONE != l->group )
    {
        (void)kode_stage_set_visible(s->stage, l->group, show);
    }
}

/**
 * @brief Start a card: its group and its black sheet.
 * @param s The system stage.
 * @param l The card; it is down.
 * @return KODE_OK; KODE_NO_RESOURCES when the group or the sheet is refused,
 *         with nothing of the card left.
 */
static kode_status_t card_open(kode_system_t *s, layer_t *l)
{
    kode_status_t st = kode_stage_add(s->stage, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE, &l->group);

    l->refused = 0U;
    l->nodes   = 0U;
    if ( KODE_OK == st )
    {
        st = kode_stage_set_layer(s->stage, l->group, l->layer);
    }
    if ( KODE_OK == st )
    {
        st = card_rect(s, l, 0, 0, (int32_t)KBSP_LCD_H_RES, (int32_t)KBSP_LCD_V_RES, KODE_SYSTEM_SHEET_RADIUS,
                       KUI_PALETTE_PAGE);
    }
    if ( KODE_OK != st )
    {
        card_down(s, l);
        st = KODE_NO_RESOURCES;
    }
    return st;
}

/**
 * @brief Say what a card was built without.
 * @param l The card.
 */
static void card_said(const layer_t *l)
{
    if ( 0U != l->nodes )
    {
        KLOG_W(TAG, "%s: the stage refused %" PRIu32 " of its nodes; it shows without them", l->name, l->nodes);
    }
    if ( 0U != l->refused )
    {
        KLOG_W(TAG, "%s: no PSRAM for %" PRIu32 " bytes of its masks; it shows without them", l->name, l->refused);
    }
}

/**
 * @brief Build the critical battery notice.
 * @param s The system stage; the notice is down.
 * @return As card_open().
 */
static kode_status_t notice_up(kode_system_t *s)
{
    static const kode_card_t NOTICE = {
        KUI_NOTICE_CRIT_TITLE, KUI_NOTICE_CRIT_LINE1, KUI_NOTICE_CRIT_OK, NULL, KODE_CARD_EDGE_NONE, false
    };
    layer_t *const      l  = &s->notice;
    const kode_status_t st = card_open(s, l);

    if ( KODE_OK == st )
    {
        uint8_t *mask = card_mask(l, KODE_CARD_BATTERY_W * KODE_CARD_BATTERY_H);

        if ( NULL != mask )
        {
            kode_card_battery(mask);
        }
        card_label(s, l, mask, KODE_CARD_BATTERY_W, KODE_CARD_BATTERY_H, KODE_CARD_BATTERY_X, KODE_CARD_BATTERY_Y,
                   0, 0, KUI_PALETTE_DANGER_RED);
        card_words(s, l, &NOTICE, true);
        card_buttons(s, l, &NOTICE);
        card_said(l);
    }
    return st;
}

/**
 * @brief Put on the compass card what its progress changes: the border's run and the figure.
 * @param s    The system stage.
 * @param card Which card is up.
 * @param pct  The progress, per cent.
 */
static void page_progress(kode_system_t *s, const kode_card_t *card, uint32_t pct)
{
    layer_t *const l = &s->page;

    if ( KODE_CARD_EDGE_ARC == card->edge )
    {
        uint32_t permille = pct * PERMILLE_PCT;

        if ( KODE_CARD_RING_FULL < permille )
        {
            permille = KODE_CARD_RING_FULL;
        }
        card_ring(s, l, permille, KUI_PALETTE_BOLD_YELLOW);
    }
    if ( card->figure )
    {
        card_figure(s, l, pct);
    }
}

/**
 * @brief Build the compass card, hidden while the notice is up.
 * @param s    The system stage; the card is down.
 * @param card Which one.
 * @param pct  The progress, per cent.
 * @return As card_open().
 */
static kode_status_t page_up(kode_system_t *s, const kode_card_t *card, uint32_t pct)
{
    layer_t *const      l  = &s->page;
    const kode_status_t st = card_open(s, l);

    if ( KODE_OK == st )
    {
        if ( KODE_CARD_EDGE_OK == card->edge )
        {
            card_ring(s, l, KODE_CARD_RING_FULL, KUI_PALETTE_OK_GREEN);
        }
        else if ( KODE_CARD_EDGE_ARC == card->edge )
        {
            card_ring(s, l, KODE_CARD_RING_FULL, KUI_PALETTE_SOFT_BLACK);
        }
        else
        {
            /* no border */
        }
        card_words(s, l, card, card->figure);
        card_buttons(s, l, card);
        l->still = l->masks;
        page_progress(s, card, pct);
        card_show(s, l, !kode_system_notice_up(s));
        card_said(l);
    }
    return st;
}

/**
 * @brief Say another progress on the compass card up: its labels past the
 *        still ones go with their masks, and new ones take their place.
 * @param s   The system stage; the card is up and whole.
 * @param pct The progress, per cent.
 */
static void page_again(kode_system_t *s, uint32_t pct)
{
    layer_t *const l = &s->page;

    while ( l->masks > l->still )
    {
        l->masks--;
        (void)kode_stage_remove(s->stage, l->label[l->masks]);
        khal_free(l->mask[l->masks]);
        l->mask[l->masks] = NULL;
    }
    page_progress(s, s->card, pct);
    card_said(l);
}

kode_system_t *kode_system_create(kode_stages_t *e)
{
    kode_system_t *s = NULL;

    if ( NULL != e )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void * */
        s = (kode_system_t *)khal_alloc_psram(SYSTEM_ALIGN, sizeof(kode_system_t));
    }
    if ( NULL != s )
    {
        /* Zeroed by the allocator: no card, no mask. */
        s->stage        = kode_stage_make(e, KBSP_LCD_H_RES, KBSP_LCD_V_RES);
        s->page.group   = KSTAGE_NODE_NONE;
        s->page.name    = "compass card";
        s->notice.group = KSTAGE_NODE_NONE;
        s->notice.layer = KODE_SYSTEM_NOTICE_LAYER;
        s->notice.name  = "critical notice";
        if ( NULL == s->stage )
        {
            khal_free(s);
            s = NULL;
        }
    }
    return s;
}

uint32_t kode_system_bytes(void)
{
    return (uint32_t)sizeof(kode_system_t);
}

void kode_system_free(kode_system_t *s)
{
    if ( NULL != s )
    {
        card_down(s, &s->notice);
        card_down(s, &s->page);
        kode_stage_free(s->stage);
        khal_free(s);
    }
}

kode_stage_t *kode_system_stage(kode_system_t *s)
{
    kode_stage_t *st = NULL;

    if ( NULL != s )
    {
        st = s->stage;
    }
    return st;
}

kode_status_t kode_system_critical(kode_system_t *s, bool up)
{
    kode_status_t st = KODE_DENIED;

    if ( NULL != s )
    {
        st = KODE_OK;
        if ( up && (KSTAGE_NODE_NONE == s->notice.group) )
        {
            st = notice_up(s);
        }
        else if ( (!up) && (KSTAGE_NODE_NONE != s->notice.group) )
        {
            card_down(s, &s->notice);
        }
        else
        {
            /* as asked already */
        }
        /* The notice covers the glass: the card under it is not drawn. */
        card_show(s, &s->page, !kode_system_notice_up(s));
    }
    return st;
}

kode_status_t kode_system_compass(kode_system_t *s, const char *line, uint32_t pct, bool up)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && ((!up) || (NULL != line)) )
    {
        const kode_card_t *card = NULL;

        st = KODE_OK;
        if ( up )
        {
            card = kode_card_of(line);
        }
        if ( up && (card == s->card) && (0U == s->page.refused) && (0U == s->page.nodes) )
        {
            page_again(s, pct);
        }
        else
        {
            /* Another card, or one with a part refused: built whole. */
            card_down(s, &s->page);
            s->card = NULL;
            if ( up )
            {
                st = page_up(s, card, pct);
            }
            if ( KODE_OK == st )
            {
                s->card = card;
            }
        }
    }
    return st;
}

bool kode_system_compass_up(const kode_system_t *s)
{
    return (NULL != s) && (NULL != s->card);
}

uint32_t kode_system_buttons(const kode_system_t *s)
{
    uint32_t n = 0U;

    if ( NULL != s )
    {
        n = kode_card_buttons(s->card);
    }
    return n;
}

uint32_t kode_system_key(const kode_system_t *s, bool top)
{
    uint32_t key = 0U;

    if ( (NULL != s) && (!kode_system_notice_up(s)) )
    {
        key = kode_card_key(s->card, top);
    }
    return key;
}

bool kode_system_notice_up(const kode_system_t *s)
{
    return (NULL != s) && (KSTAGE_NODE_NONE != s->notice.group);
}
