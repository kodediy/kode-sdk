/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_system_stage.c
 * @brief The system stage, the critical battery notice and the compass page as nodes (kode_system_stage.h).
 */
#include "kode_system_stage.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "kdrv_compose.h"
#include "khal_system.h"
#include "kode_glass.h"
#include "kode_log.h"
#include "kode_look.h"
#include "kode_wdesc.h"
#include "kode_wstage.h"
#include "kui_notice.h"
#include "kui_text.h"

_Static_assert(KODE_SYSTEM_PASSES_MOST == KODE_GLASS_SYSTEM_PASSES, "the glass gives the system stage its passes");

/** @brief Log tag. */
#define TAG "kode.screen"

#define SYSTEM_ALIGN    8U /**< Alignment asked for the system stage's block. */
#define SYSTEM_HALVES   2  /**< A side in halves: LVGL centres a child by half the parent's side less half its own. */
#define NOTICE_LINES    5U /**< The notice's lines: `hdr_title`, `hdr_sub`, `line1`, `line2` and `note`. */
#define NOTICE_ONE_LINE 1U /**< `hdr_title` and `hdr_sub` are one line tall: LVGL cuts them with dots. */
#define NOTICE_WRAPPED  0U /**< `line1`, `line2` and `note` wrap at their width, as tall as their lines. */
#define NOTICE_OWN_H    0  /**< A line as tall as its lines, with no height of its own. */
#define PAGE_LINE       0U /**< The compass page's line: its first widget. */
#define PAGE_VALUE      1U /**< Its value: the second. */
#define PAGE_WIDGETS    2U /**< Its widgets. */

/** @brief One line of the notice: its words and the sheet's part it takes the place of. */
typedef struct {
    const char     *text;  /**< Its words, kui_notice.h's. */
    kui_text_face_t face;  /**< The part's face. */
    int32_t         x;     /**< The part's left edge on the glass. */
    int32_t         y;     /**< Its top edge. */
    int32_t         w;     /**< Its width. */
    int32_t         h;     /**< Its height; NOTICE_OWN_H for as tall as its lines. */
    uint32_t        lines; /**< Lines it holds: NOTICE_ONE_LINE or NOTICE_WRAPPED. */
    uint32_t        rgb;   /**< Its colour, 0xRRGGBB. */
} notice_line_t;

/** @brief The system stage. */
struct kode_system {
    kode_stages_t *e;                  /**< The engine. */
    kode_wstage_t *page;               /**< The compass page's widget stage. */
    kode_stage_t  *stage;              /**< Its stage, of the glass's size: the system stage. */
    kode_wdesc_t   desc;               /**< The compass page as a screen of widgets; none while it is down. */
    bool           compass;            /**< The compass page is up. */
    uint32_t       notice;             /**< The notice's group; KSTAGE_NODE_NONE while it is down. */
    uint8_t       *mask[NOTICE_LINES]; /**< Each line's mask, its label's by reference; NULL for none. */
};

/**
 * @brief Add a node under the notice's group, on the notice's layer.
 * @param s    The system stage; its notice's group exists.
 * @param kind What it is.
 * @param node Receives its handle; KSTAGE_NODE_NONE on a refusal.
 * @return KODE_OK, or the first refusal, with no node left.
 */
static kode_status_t notice_add(kode_system_t *s, kstage_kind_t kind, uint32_t *node)
{
    kode_status_t st = kode_stage_add(s->stage, kind, s->notice, node);

    if ( KODE_OK == st )
    {
        st = kode_stage_set_layer(s->stage, *node, KODE_SYSTEM_NOTICE_LAYER);
        if ( KODE_OK != st )
        {
            (void)kode_stage_remove(s->stage, *node);
            *node = KSTAGE_NODE_NONE;
        }
    }
    return st;
}

/**
 * @brief Add a label under the notice's group, at a place, in a colour, drawing a mask.
 * @param s   The system stage; its notice's group exists.
 * @param m   The mask, by reference.
 * @param x   The label's left edge on the glass.
 * @param y   Its top edge.
 * @param ox  Columns from there to the mask's left edge.
 * @param oy  Rows from there to its top edge.
 * @param rgb Its colour, 0xRRGGBB.
 * @return KODE_OK, or the first refusal, with no node left.
 */
static kode_status_t notice_node(kode_system_t *s, const kstage_mask_t *m, int32_t x, int32_t y, int32_t ox,
                                 int32_t oy, uint32_t rgb)
{
    uint32_t      n  = KSTAGE_NODE_NONE;
    kode_status_t st = notice_add(s, KSTAGE_NODE_LABEL, &n);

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
        st = kode_stage_set_mask(s->stage, n, m, ox, oy);
    }
    if ( (KODE_OK != st) && (KSTAGE_NODE_NONE != n) )
    {
        (void)kode_stage_remove(s->stage, n);
    }
    return st;
}

/**
 * @brief The notice's glyph, centred where the sheet centres `hdr_img` in `hdr_disc`.
 *
 * Its mask is the engine's shared copy, which the engine keeps; a glyph the
 * engine cannot copy is said in the log by the engine, with the bytes.
 *
 * @param s The system stage; its notice's group exists.
 * @return 1 when the stage refused its node, else 0.
 */
static uint32_t notice_glyph(kode_system_t *s)
{
    const void *const image  = kui_notice_glyph();
    const uint8_t    *a8     = NULL;
    uint32_t          w      = 0U;
    uint32_t          h      = 0U;
    uint32_t          stride = 0U;
    uint32_t          nodes  = 0U;
    kstage_mask_t     m;

    if ( KODE_OK != kui_text_glyph(image, &a8, &w, &h, &stride) )
    {
        KLOG_W(TAG, "critical notice: its glyph is no A8 image; it shows without it");
    }
    else if ( KODE_OK == kode_stage_glyph(s->e, image, a8, w, h, stride, &m) )
    {
        const int32_t half = (int32_t)KODE_SYSTEM_DISC_SIDE / SYSTEM_HALVES;
        const int32_t x    = (KODE_SYSTEM_DISC_X + half) - ((int32_t)w / SYSTEM_HALVES);
        const int32_t y    = (KODE_SYSTEM_DISC_Y + half) - ((int32_t)h / SYSTEM_HALVES);

        if ( KODE_OK != notice_node(s, &m, x, y, 0, 0, KODE_SYSTEM_DANGER_RGB) )
        {
            nodes = 1U;
        }
    }
    else
    {
        /* said by the engine, with the bytes */
    }
    return nodes;
}

/**
 * @brief One line of the notice, its mask cut to the part's box as LVGL cuts
 *        a label to its own: the part's width, and its height or its lines'.
 * @param s     The system stage; its notice's group exists.
 * @param i     The line.
 * @param nodes Counts 1 more when the stage refused the line's node.
 * @return The bytes PSRAM refused for its mask; 0 when it was given them, or
 *         when the line writes nothing.
 */
static uint32_t notice_line(kode_system_t *s, uint32_t i, uint32_t *nodes)
{
    /* The notice's lines, in the faces kui_styles.c gives the sheet's parts and kscreen's colours. */
    static const notice_line_t NOTICE[NOTICE_LINES] = {
        { KUI_NOTICE_CRIT_TITLE, KUI_TEXT_FACE_TITLE, KODE_SYSTEM_HDR_X, KODE_SYSTEM_TITLE_Y, KODE_SYSTEM_HDR_W,
          KODE_SYSTEM_TITLE_H, NOTICE_ONE_LINE, KODE_SYSTEM_TEXT_RGB },
        { KUI_NOTICE_CRIT_SUB, KUI_TEXT_FACE_CAPTION, KODE_SYSTEM_HDR_X, KODE_SYSTEM_SUB_Y, KODE_SYSTEM_HDR_W,
          KODE_SYSTEM_SUB_H, NOTICE_ONE_LINE, KODE_SYSTEM_DANGER_RGB },
        { KUI_NOTICE_CRIT_LINE1, KUI_TEXT_FACE_BODY, KODE_SYSTEM_LINE_X, KODE_SYSTEM_LINE1_Y, KODE_SYSTEM_LINE_W,
          NOTICE_OWN_H, NOTICE_WRAPPED, KODE_SYSTEM_TEXT_RGB },
        { KUI_NOTICE_CRIT_LINE2, KUI_TEXT_FACE_BODY, KODE_SYSTEM_LINE_X, KODE_SYSTEM_LINE2_Y, KODE_SYSTEM_LINE_W,
          NOTICE_OWN_H, NOTICE_WRAPPED, KODE_SYSTEM_TEXT_RGB },
        { KUI_NOTICE_CRIT_NOTE, KUI_TEXT_FACE_CAPTION, KODE_SYSTEM_LINE_X, KODE_SYSTEM_NOTE_Y, KODE_SYSTEM_LINE_W,
          NOTICE_OWN_H, NOTICE_WRAPPED, KODE_SYSTEM_MUTED_RGB },
    };
    const notice_line_t *const ln      = &NOTICE[i];
    const size_t               len     = strlen(ln->text);
    const kui_text_style_t     style   = { ln->face, ln->w, ln->lines, KUI_TEXT_LEFT, 0U, 0U };
    kui_text_box_t             box     = { 0, 0, 0, 0, 0, 0, 0 };
    uint32_t                   refused = 0U;

    if ( KODE_OK == kui_text_measure(ln->text, len, &style, &box) )
    {
        int32_t bottom = ln->h;
        int32_t x0     = box.ink_x;
        int32_t y0     = box.ink_y;
        int32_t x1     = box.ink_x + box.ink_w;
        int32_t y1     = box.ink_y + box.ink_h;

        if ( NOTICE_OWN_H == bottom )
        {
            bottom = box.h;
        }
        if ( 0 > x0 )
        {
            x0 = 0;
        }
        if ( 0 > y0 )
        {
            y0 = 0;
        }
        if ( x1 > ln->w )
        {
            x1 = ln->w;
        }
        if ( y1 > bottom )
        {
            y1 = bottom;
        }
        if ( (x1 > x0) && (y1 > y0) )
        {
            const int32_t  wide  = x1 - x0;
            const int32_t  high  = y1 - y0;
            const uint32_t w     = (uint32_t)wide;
            const uint32_t tall  = (uint32_t)high;
            const uint32_t bytes = w * tall;
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the mask is bytes */
            uint8_t *mask = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)bytes);

            if ( NULL == mask )
            {
                refused = bytes;
            }
            else
            {
                /* Blank from the allocator; the box moves to the part LVGL shows. */
                box.ink_x = x0;
                box.ink_y = y0;
                box.ink_w = (int32_t)w;
                box.ink_h = (int32_t)tall;
                if ( KODE_OK == kui_text_write(ln->text, len, &style, &box, mask, NULL, w) )
                {
                    const kstage_mask_t m = { mask, w, tall, w };

                    if ( KODE_OK == notice_node(s, &m, ln->x, ln->y, x0, y0, ln->rgb) )
                    {
                        s->mask[i] = mask;
                        mask       = NULL;
                    }
                    else
                    {
                        *nodes += 1U;
                    }
                }
                khal_free(mask);
            }
        }
    }
    return refused;
}

/**
 * @brief Take the notice down: its nodes, then its lines' masks, which no
 *        node names and, between two frames, no frame names.
 * @param s The system stage.
 */
static void notice_down(kode_system_t *s)
{
    if ( KSTAGE_NODE_NONE != s->notice )
    {
        (void)kode_stage_remove(s->stage, s->notice);
        s->notice = KSTAGE_NODE_NONE;
    }
    for ( uint32_t i = 0U; i < NOTICE_LINES; i++ )
    {
        khal_free(s->mask[i]);
        s->mask[i] = NULL;
    }
}

/**
 * @brief A rectangle under the notice's group, opaque, with rounded corners.
 * @param s   The system stage; its notice's group exists.
 * @param x   Its left edge on the glass.
 * @param y   Its top edge.
 * @param w   Its width.
 * @param h   Its height.
 * @param r   Its corners' radius; the walk clamps it to half the shorter side.
 * @param rgb Its colour, 0xRRGGBB.
 * @return KODE_OK, or the first refusal, with no node left.
 */
static kode_status_t notice_rect(kode_system_t *s, float x, float y, float w, float h, float r, uint32_t rgb)
{
    uint32_t      n  = KSTAGE_NODE_NONE;
    kode_status_t st = notice_add(s, KSTAGE_NODE_RECT, &n);

    if ( KODE_OK == st )
    {
        st = kode_stage_set_pos(s->stage, n, x, y);
    }
    if ( KODE_OK == st )
    {
        st = kode_stage_set_shape(s->stage, n, w, h);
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
 * @brief The header's disc, behind the glyph.
 * @param s The system stage; its notice's group exists.
 * @return 1 when the stage refused its node, else 0.
 */
static uint32_t notice_disc(kode_system_t *s)
{
    uint32_t nodes = 0U;

    if ( KODE_OK != notice_rect(s, (float)KODE_SYSTEM_DISC_X, (float)KODE_SYSTEM_DISC_Y, (float)KODE_SYSTEM_DISC_SIDE,
                                (float)KODE_SYSTEM_DISC_SIDE, KODE_SYSTEM_DISC_RADIUS, KODE_SYSTEM_DISC_RGB) )
    {
        nodes = 1U;
    }
    return nodes;
}

/**
 * @brief Build the notice: the group and the sheet, then the disc, the glyph
 *        and the lines, each left out when the stage or PSRAM refuses it.
 * @param s The system stage; the notice is down.
 * @return KODE_OK; KODE_NO_RESOURCES when the group or the sheet is refused,
 *         with nothing of the notice left.
 */
static kode_status_t notice_up(kode_system_t *s)
{
    kode_status_t st = kode_stage_add(s->stage, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE, &s->notice);

    if ( KODE_OK == st )
    {
        st = kode_stage_set_layer(s->stage, s->notice, KODE_SYSTEM_NOTICE_LAYER);
    }
    if ( KODE_OK == st )
    {
        /* The sheet: a black rectangle the glass's size with the glass's corners. */
        st = notice_rect(s, 0.0f, 0.0f, (float)KBSP_LCD_H_RES, (float)KBSP_LCD_V_RES, KODE_SYSTEM_SHEET_RADIUS,
                         KODE_SYSTEM_SHEET_RGB);
    }
    if ( KODE_OK == st )
    {
        uint32_t refused = 0U;
        uint32_t nodes   = notice_disc(s);

        nodes += notice_glyph(s);
        for ( uint32_t i = 0U; i < NOTICE_LINES; i++ )
        {
            refused += notice_line(s, i, &nodes);
        }
        if ( 0U != nodes )
        {
            KLOG_W(TAG, "critical notice: the stage refused %" PRIu32 " of its nodes; it shows without them", nodes);
        }
        if ( 0U != refused )
        {
            KLOG_W(TAG, "critical notice: no PSRAM for %" PRIu32 " bytes of its lines' masks; it shows without them",
                   refused);
        }
    }
    else
    {
        notice_down(s);
        st = KODE_NO_RESOURCES;
    }
    return st;
}

/**
 * @brief Describe the compass page: a screen of few widgets titled
 *        KODE_SYSTEM_COMPASS_TITLE, a line painted KODE_SYSTEM_COMPASS_RGB and
 *        a value of the progress with KODE_SYSTEM_COMPASS_UNIT.
 * @param s    The system stage.
 * @param line What it asks.
 * @param pct  The progress, per cent.
 */
static void page_describe(kode_system_t *s, const char *line, uint32_t pct)
{
    kode_wdesc_t *const d = &s->desc;

    (void)memset(d, 0, sizeof(*d));
    (void)snprintf(d->title, sizeof(d->title), "%s", KODE_SYSTEM_COMPASS_TITLE);
    for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
    {
        d->color[i] = KODE_WIDGET_COLOR_KIT;
    }
    d->count             = PAGE_WIDGETS;
    d->mode              = KODE_LOOK_FEW;
    d->kind[PAGE_LINE]   = (uint8_t)KODE_WIDGET_KIND_TEXT;
    d->color[PAGE_LINE]  = KODE_SYSTEM_COMPASS_RGB;
    d->kind[PAGE_VALUE]  = (uint8_t)KODE_WIDGET_KIND_VALUE;
    (void)snprintf(d->text[PAGE_LINE], sizeof(d->text[PAGE_LINE]), "%s", line);
    (void)snprintf(d->text[PAGE_VALUE], sizeof(d->text[PAGE_VALUE]), "%" PRIu32, pct);
    (void)snprintf(d->unit[PAGE_VALUE], sizeof(d->unit[PAGE_VALUE]), "%s", KODE_SYSTEM_COMPASS_UNIT);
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
        /* Zeroed by the allocator: no notice, no mask, no page. */
        s->e     = e;
        s->page  = kode_wstage_create(e);
        s->stage = kode_wstage_stage(s->page);
        if ( NULL == s->page )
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
        notice_down(s);
        kode_wstage_free(s->page);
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
        if ( up && (KSTAGE_NODE_NONE == s->notice) )
        {
            st = notice_up(s);
        }
        else if ( (!up) && (KSTAGE_NODE_NONE != s->notice) )
        {
            notice_down(s);
        }
        else
        {
            /* as asked already */
        }
    }
    return st;
}

kode_status_t kode_system_compass(kode_system_t *s, const char *line, uint32_t pct, bool up)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s) && ((!up) || (NULL != line)) )
    {
        st = KODE_OK;
        if ( up )
        {
            page_describe(s, line, pct);
            s->compass = true;
            st         = kode_wstage_build(s->page, &s->desc);
        }
        else if ( s->compass )
        {
            /* A screen with no title and no widget: the widget stage takes the page's nodes and masks away. */
            (void)memset(&s->desc, 0, sizeof(s->desc));
            s->compass = false;
            st         = kode_wstage_build(s->page, &s->desc);
        }
        else
        {
            /* down already */
        }
    }
    return st;
}

bool kode_system_compass_up(const kode_system_t *s)
{
    return (NULL != s) && s->compass;
}

bool kode_system_notice_up(const kode_system_t *s)
{
    return (NULL != s) && (KSTAGE_NODE_NONE != s->notice);
}
