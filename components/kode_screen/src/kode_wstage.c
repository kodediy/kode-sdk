/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_wstage.c
 * @brief A kept screen's widgets as stage nodes: the title, the column, the
 *        widgets that take no input - texts, values, icons, pictures and
 *        canvases - the controls: buttons, switches, sliders and progress
 *        bars - and the lists.
 *
 * Each widget's faces, colours, sizes and places are decided by kode_look and
 * measured by kui_text.
 */
#include "kode_wstage.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "kdrv_compose.h"
#include "khal_system.h"
#include "kode_glass.h"
#include "kode_log.h"
#include "kode_look.h"
#include "kode_screen_priv.h"
#include "kstage_item.h"
#include "kui_glyph_names.h"
#include "kui_text.h"
#include "kui_tokens.h"

#define TAG "kode.wstage"

#define WSTAGE_ALIGN 8U /**< Alignment asked for the widget stage's block. */

/* ---- The colours, by the kit's palette: each role's KUI_PALETTE_* ---- */

#define KODE_WSTAGE_RGB_ACTION     KUI_PALETTE_BOLD_YELLOW /**< KUI_COLOR_ACTION: a title, a line's numbers, a unit. */
#define KODE_WSTAGE_RGB_SURFACE    KUI_PALETTE_ROW_DARK    /**< KUI_COLOR_SURFACE: a row. */
#define KODE_WSTAGE_RGB_TEXT_ON_BG KUI_PALETTE_LIGHT_GREY  /**< KUI_COLOR_TEXT_ON_BG: text on the page or a row, an
                                                            *   icon. */
#define KODE_WSTAGE_RGB_TEXT_MUTED KUI_PALETTE_MEDIUM_GREY /**< KUI_COLOR_TEXT_MUTED: the name over a number, a
                                                            *   switch's knob when off. */
#define KODE_WSTAGE_RGB_ON_ACCENT  KUI_PALETTE_SOFT_BLACK  /**< KUI_COLOR_ON_ACCENT: a button's ink on the yellow, a
                                                            *   switch's knob when on. */
#define KODE_WSTAGE_RGB_INK_DARK   KUI_PALETTE_SOFT_BLACK  /**< KUI_COLOR_TEXT: dark ink on a light fill. */
#define KODE_WSTAGE_RGB_REST       KUI_PALETTE_REST_GREY   /**< KUI_COLOR_REST: a track, a switch that is off, a pill
                                                            *   held down. */
#define KODE_WSTAGE_RGB_LEVEL      KUI_PALETTE_BOLD_YELLOW /**< KUI_COLOR_LEVEL: a filled track, a switch that is on. */
#define KODE_WSTAGE_RGB_TRACK      KUI_PALETTE_MEDIUM_GREY /**< KUI_COLOR_TRACK: a list's scrollbar. */
#define KODE_WSTAGE_RGB_PAGE       KUI_PALETTE_PAGE        /**< The page's black: the fade at a list's foot. */

/* ---- The table of nodes ---- */

#define WSTAGE_BYTE_NONE 0xFFU /**< A place of the table that names no widget, or the title's. */

_Static_assert(KODE_WSTAGE_COLUMN < WSTAGE_BYTE_NONE, "the column and every widget fit a byte of the table");
_Static_assert(KODE_WSTAGE_PARTS < WSTAGE_BYTE_NONE, "every part fits a byte of the table");
_Static_assert(0U == KSTAGE_NODE_NONE, "a zeroed handle names no node");
_Static_assert(KODE_WSTAGE_PASSES_MOST <= KODE_GLASS_WIDGET_PASSES, "the densest screen's passes fit the widgets' share of a frame");

/* ---- A widget's labels: one key and its masks each ---- */

#define WSTAGE_LABEL_LINE   0U /**< A line of text: its ink and its mark, one text. */
#define WSTAGE_LABEL_NAME   1U /**< The name over a number. */
#define WSTAGE_LABEL_NUMBER 2U /**< A number. */
#define WSTAGE_LABEL_UNIT   3U /**< Its unit. */
#define WSTAGE_LABELS       4U /**< Labels a widget holds at most. */

/* ---- Where things stand, px ---- */

#define WSTAGE_HALVES        ((int32_t)2)  /**< A centred thing stands half the room left over in. */
#define WSTAGE_CENTRE_SLACK  ((int32_t)2)  /**< Columns a centred mask is widened by: one each side. */
#define WSTAGE_TWO_MASKS     2U            /**< A line with numbers in it holds an ink and a mark mask. */
#define WSTAGE_TITLE_LINES   1U            /**< The title is one line, cut with dots. */
#define WSTAGE_LAYER_ROOT    ((int32_t)1)  /**< The layer of the first widget over the column; each later one is one
                                            *   more. */
/** @brief A row's text: 294. */
#define WSTAGE_ROW_TEXT_W ((int32_t)KODE_LOOK_BODY_W - (WSTAGE_HALVES * (int32_t)KODE_LOOK_ROW_PAD_H))
/** @brief The title's left: 55. */
#define WSTAGE_TITLE_X \
    (((int32_t)KODE_CANVAS_WIDTH_MAX / WSTAGE_HALVES) - ((int32_t)KODE_LOOK_TITLE_W / WSTAGE_HALVES))

/* ---- A text's numbers, as kode_look_mark() writes them ---- */

#define WSTAGE_MARK_CHAR  ((char)0x23)                 /**< What opens and closes a marked number: '#'. */
#define WSTAGE_MARK_OPEN  (KODE_LOOK_MARK_BYTES - 1U)  /**< Bytes that open one: '#', six hex digits and a space. */
#define WSTAGE_SPANS_MAX  (KODE_SCREEN_TEXT_MAX / 2U)  /**< Numbers a text holds at most. */
#define WSTAGE_SPACE      ' '                          /**< What parts two words. */
#define WSTAGE_NEWLINE    '\n'                         /**< What ends a line and parts two words. */

/* ---- The controls' words ---- */

#define WSTAGE_NUMBER_BYTES  12U  /**< A whole number in decimal: a minus, ten digits and the NUL. */
#define WSTAGE_DECIMAL_BASE  10U  /**< The base numbers are written in. */
#define WSTAGE_MINUS         '-'  /**< What opens a number under 0. */
#define WSTAGE_CONTROL_LINES 1U   /**< A button's label, and a ranged control's name alone: one line, cut with dots. */
#define WSTAGE_PERCENT_UNIT  "%"  /**< A progress bar's unit. */
#define WSTAGE_PERCENT_AFTER " " WSTAGE_PERCENT_UNIT /**< What follows its number in a line. */
#define WSTAGE_FILL_HALF     0.5f /**< Half: a dot's radius of its length, its slack each side of the track's height. */
#define WSTAGE_PX_HALF       0.5f /**< Half a pixel: how kstage rounds a box onto whole pixels. */
#define WSTAGE_READ_W_MIN    1    /**< The narrowest track, px, a point is read along. */

/* ---- A list: kui_style_scrollbar's look, and the least scrollbar ---- */

#define WSTAGE_BAR_W      ((int32_t)KUI_SPACE_SM) /**< The scrollbar's width. */
#define WSTAGE_BAR_PAD    ((int32_t)KUI_SPACE_SM) /**< Its room from the list's right edge, top and foot. */
#define WSTAGE_BAR_R      ((int32_t)KUI_SPACE_SM) /**< Its corners' radius, held to half its width. */
#define WSTAGE_BAR_MIN    ((int32_t)8)            /**< Its least length, pixels. */
#define WSTAGE_BAR_OPA    ((uint8_t)204U)         /**< Its opacity: KUI_OPA_PCT(80). */
#define WSTAGE_ROW_NODES  2U                      /**< A list's row: its pill and its text. */
#define WSTAGE_FRONT_FADE 2U                      /**< Nodes in front of a list's rows alone: the fade and the bar. */
#define WSTAGE_FRONT_BAR  1U                      /**< Among few: the bar. */
#define WSTAGE_ROWS_HALF  0.5f                    /**< Added before a scroll is cut to whole pixels: a list scrolls
                                                   *   by them. */
#define WSTAGE_STEP_INSETS 2                      /**< A stepping row's text keeps this many chevron insets at each
                                                   *   side. */
#define WSTAGE_CHEV_L     "chev_l"                /**< The kit's glyph a stepping row shows at its left. */
#define WSTAGE_CHEV_R     "chev_r"                /**< At its right. */

/* ---- What PSRAM refused ---- */

#define WSTAGE_MEM_MASK "a label's mask: the label stays empty" /**< A label's mask was refused. */
#define WSTAGE_MEM_LIST "a list's rows: the list stays empty"   /**< A list's block was refused. */

/** @brief What a label writes: a text and how. */
typedef struct {
    const char      *text;  /**< Its first byte. */
    size_t           len;   /**< Its bytes. */
    kui_text_face_t  face;  /**< The face. */
    int32_t          wrap;  /**< The width it wraps to, px; 0 for none. */
    uint32_t         lines; /**< Its lines at most; 0 for any. */
    kui_text_align_t align; /**< Where its lines sit. */
    int32_t          box_w; /**< The width its lines sit across, px; 0 for the text's own. */
    bool             marks; /**< Its numbers are written in the mark, in the look's colour. */
    int32_t          cut_y; /**< The first row of the text its masks keep, from the text's top, px. */
    int32_t          cut_h; /**< The rows kept from there; 0 keeps every row. */
} wjob_t;

/** @brief A label's text as its masks hold it, and the masks. */
typedef struct {
    char             text[KODE_SCREEN_TEXT_MAX]; /**< The bytes written. */
    size_t           len;   /**< How many. */
    kui_text_face_t  face;  /**< As wjob_t. */
    int32_t          wrap;  /**< As wjob_t. */
    uint32_t         lines; /**< As wjob_t. */
    kui_text_align_t align; /**< As wjob_t. */
    int32_t          box_w; /**< As wjob_t. */
    bool             marks; /**< As wjob_t. */
    int32_t          cut_y; /**< As wjob_t. */
    int32_t          cut_h; /**< As wjob_t. */
    bool             held;  /**< The masks hold this text: the same text a second time writes nothing. */
    kui_text_box_t   box;   /**< The text's boxes, as kui_text_measure() gave them. */
    uint8_t         *px;    /**< The masks, the ink's then the mark's, from khal_alloc_psram(); NULL for none. */
} wlabel_t;

/** @brief A scrolling list's rows and how they stand: a PSRAM block of its own. */
typedef struct {
    uint32_t pill[KODE_LIST_ROWS_MAX];  /**< Each row's pill; KSTAGE_NODE_NONE past @c rows. */
    uint32_t ink[KODE_LIST_ROWS_MAX];   /**< Each row's text; KSTAGE_NODE_NONE past @c rows. */
    wlabel_t label[KODE_LIST_ROWS_MAX]; /**< Each row's text as its mask holds it. */
    uint32_t rows;                      /**< Rows with nodes. */
    int32_t  w;                         /**< The list's width, px. */
    int32_t  h;                         /**< Its height: its view. */
    int32_t  row_h;                     /**< A row's height. */
    int32_t  gap;                       /**< Between two rows. */
    int32_t  over;                      /**< How far its rows are taller than its view; 0 when they fit. */
    float    pos;                       /**< How far they are scrolled. */
    uint8_t *fade;                      /**< The fade's mask, from khal_alloc_psram(); NULL for none. */
    int32_t  fade_w;                    /**< Its width. */
} wlist_t;

/** @brief What a widget is drawn as: its nodes are kept while this stays the same. */
typedef struct {
    uint8_t           kind;   /**< KODE_WIDGET_KIND_*. */
    kode_look_mode_t  mode;   /**< The mode it is drawn in: plain when placed by hand. */
    kode_look_shape_t shape;  /**< A text's shape as drawn. */
    bool              placed; /**< Placed by hand: it hangs from the root, at its place. */
    bool              whole;  /**< A canvas or a picture of the glass's size, not placed: from the root, at (0, 0). */
} wform_t;

/** @brief The box a widget is laid in, px: a width of 0 for its own, a height of 0 for its own. */
typedef struct {
    int32_t w; /**< Across: the column's width, a placed widget's size, or 0. */
    int32_t h; /**< Down: a placed widget's size, or 0. */
} wroom_t;

/** @brief A box in a widget, px, from its parent's corner. */
typedef struct {
    int32_t x; /**< Left. */
    int32_t y; /**< Top. */
    int32_t w; /**< Width. */
    int32_t h; /**< Height. */
} wbox_t;

/** @brief Where a control's line of text stands in the widget and what cuts it, px. */
typedef struct {
    uint32_t slot;     /**< Its label: WSTAGE_LABEL_*. */
    uint32_t part;     /**< Its node: KODE_WSTAGE_PART_*. */
    uint32_t rgb;      /**< Its colour. */
    int32_t  x;        /**< Its left. */
    int32_t  top;      /**< The top of the line it is centred down in; with no line, its own top. */
    int32_t  h;        /**< That line's height; 0 for none: it stands at @c top, uncut. */
    int32_t  clip_top; /**< The top of the box that cuts it: a box cuts what it holds. */
    int32_t  clip_h;   /**< That box's height. */
} wput_t;

/** @brief One widget's nodes. */
typedef struct {
    bool                    made;                      /**< Its nodes are on the stage. */
    wform_t                 form;                      /**< What they were made for. */
    uint32_t                node[KODE_WSTAGE_PARTS];   /**< By part; KSTAGE_NODE_NONE for a part it lacks. */
    wlabel_t                label[WSTAGE_LABELS];      /**< Its labels' texts and masks. */
    const void             *glyph;                     /**< The glyph image its label shows; NULL for none. */
    const kode_canvasbuf_t *buf;                       /**< The pixels its canvas shows; NULL for none. */
    bool                    told;                      /**< An icon that names no glyph was said. */
    bool                    down;                      /**< A button with a finger on it: its pill is grey. */
    bool                    off;                       /**< Hidden or removed at the last build. */
    uint32_t                hides;                     /**< The times it was hidden or removed: kode_wstage_hides(). */
    int32_t                 h;                         /**< Its height, px. */
    wlist_t                *list;                      /**< A scrolling list's rows; NULL for any other widget. */
} wwidget_t;

/** @brief A value's number and unit, and where and how they are drawn. */
typedef struct {
    kode_look_mode_t mode;     /**< The mode the face is searched from. */
    const char      *number;   /**< The number's first byte. */
    size_t           num_len;  /**< Its bytes. */
    const char      *unit;     /**< The unit's first byte. */
    size_t           unit_len; /**< Its bytes; 0 for none. */
    int32_t          top;      /**< Its box's top in the widget, px. */
    int32_t          box_w;    /**< Its box's width; 0 for what it holds. */
    bool             row;      /**< In a row's pill: padded over and under. */
    uint32_t         num_rgb;  /**< The number's colour. */
    uint32_t         unit_rgb; /**< The unit's colour. */
} wvalue_t;

struct kode_wstage {
    kode_stages_t   *e;                              /**< The engine. */
    kode_stage_t    *stage;                          /**< The stage, the glass's size. */
    wwidget_t        title;                          /**< The title: a group and a label. */
    wwidget_t        widget[KODE_WIDGETS_MAX];       /**< The widgets by place. */
    uint32_t         clip;                           /**< The column's group that clips to the body. */
    uint32_t         content;                        /**< The column's group that scrolls. */
    kode_look_mode_t mode;                           /**< The screen's mode at the last build. */
    int32_t          top;                            /**< The body's top, glass pixels. */
    int32_t          body_h;                         /**< Its height. */
    int32_t          pad;                            /**< Its padding on each side: the column's widgets stand there. */
    int32_t          over;                           /**< How far the column is taller than the body; 0 when it fits. */
    float            pos;                            /**< How far it is scrolled. */
    uint8_t          widget_of[KSTAGE_NODES_MAX];    /**< By place: the widget a node is part of; WSTAGE_BYTE_NONE
                                                      *   for none. */
    uint8_t          part_of[KSTAGE_NODES_MAX];      /**< By place: its part. */
    char             marked[KODE_LOOK_MARKED_MAX];      /**< A text with its numbers marked, read for where they
                                                         *   stand. */
    size_t           span_at[WSTAGE_SPANS_MAX];      /**< Where each number of a text starts. */
    size_t           span_len[WSTAGE_SPANS_MAX];     /**< Its bytes. */
    int32_t          stood[KODE_WIDGETS_MAX];        /**< By place: the layer a widget that hangs from the root
                                                      *   stands on. */
    bool             column_owed;                    /**< A widget said grew or shrank: the column is laid out when
                                                      *   the step settles. */
    bool             nodes_told;                     /**< A widget left out for want of nodes was said. */
    bool             mem_told;                       /**< A mask PSRAM refused was said. */
};

/* ---- The table of nodes ---- */

/**
 * @brief A node's place on the stage.
 * @param w    The widget stage.
 * @param node The node's handle.
 * @return Its place; KSTAGE_NODES_MAX for a handle that names no node.
 */
static uint32_t ws_place_of(const kode_wstage_t *w, uint32_t node)
{
    const kstage_t *const      k  = kode_stage_read(w->stage);
    const kstage_node_t *const n  = kstage_node_get(k, node);
    uint32_t                   at = KSTAGE_NODES_MAX;

    for ( uint32_t p = 0U; (NULL != n) && (KSTAGE_NODES_MAX == at) && (p < KSTAGE_NODES_MAX); p++ )
    {
        if ( n == &k->node[p] )
        {
            at = p;
        }
    }
    return at;
}

/**
 * @brief Add a node and note it in the table.
 * @param w      The widget stage.
 * @param kind   What it is.
 * @param parent Its parent, or KSTAGE_NODE_NONE for the root.
 * @param owner  The widget's place, KODE_WSTAGE_COLUMN, or WSTAGE_BYTE_NONE for the title.
 * @param part   Its part.
 * @param node   Receives its handle; KSTAGE_NODE_NONE on a refusal.
 * @return As kode_stage_add().
 */
static kode_status_t ws_node_add(kode_wstage_t *w, kstage_kind_t kind, uint32_t parent, uint32_t owner, uint32_t part,
                              uint32_t *node)
{
    const kode_status_t st = kode_stage_add(w->stage, kind, parent, node);

    if ( KODE_OK == st )
    {
        const uint32_t at = ws_place_of(w, *node);

        if ( KSTAGE_NODES_MAX > at )
        {
            w->widget_of[at] = (uint8_t)owner;
            w->part_of[at]   = (uint8_t)part;
        }
    }
    return st;
}

/**
 * @brief Take a node out of the table, before it is removed.
 * @param w    The widget stage.
 * @param node The node; KSTAGE_NODE_NONE does nothing.
 */
static void ws_node_forget(kode_wstage_t *w, uint32_t node)
{
    const uint32_t at = ws_place_of(w, node);

    if ( KSTAGE_NODES_MAX > at )
    {
        w->widget_of[at] = (uint8_t)WSTAGE_BYTE_NONE;
        w->part_of[at]   = (uint8_t)WSTAGE_BYTE_NONE;
    }
}

/* ---- Text ---- */

/**
 * @brief The bytes of a text kept for a screen, its NUL not counted.
 * @param text The text.
 * @param cap  Its room, bytes, its NUL included.
 * @return Its bytes, at most @p cap - 1.
 */
static size_t ws_text_len(const char *text, size_t cap)
{
    size_t n = 0U;

    while ( ((n + 1U) < cap) && ('\0' != text[n]) )
    {
        n++;
    }
    return n;
}

/**
 * @brief The width of one line of text in a face.
 * @param face The face.
 * @param text The line's first byte.
 * @param len  Its bytes.
 * @return Pixels, the glyphs' advances; 0 when it cannot be measured.
 */
static int32_t ws_text_width(kui_text_face_t face, const char *text, size_t len)
{
    const kui_text_style_t style = { face, 0, 0U, KUI_TEXT_LEFT, 0U, 0U };
    kui_text_box_t         box   = { 0, 0, 0, 0, 0, 0, 0 };
    int32_t                width = 0;

    if ( KODE_OK == kui_text_measure(text, len, &style, &box) )
    {
        width = box.w;
    }
    return width;
}

/**
 * @brief The width of a text's widest word in a face.
 * @param face The face.
 * @param text The text; its words are parted by spaces and new-lines.
 * @param len  Its bytes.
 * @return Pixels; 0 for a text with no word.
 */
static int32_t ws_word_widest(kui_text_face_t face, const char *text, size_t len)
{
    int32_t widest = 0;
    size_t  at     = 0U;

    while ( at < len )
    {
        size_t end = at;

        while ( (end < len) && (WSTAGE_SPACE != text[end]) && (WSTAGE_NEWLINE != text[end]) )
        {
            end++;
        }

        const int32_t width = ws_text_width(face, &text[at], end - at);

        if ( width > widest )
        {
            widest = width;
        }
        at = end + 1U;
    }
    return widest;
}

/**
 * @brief The face of a sentence alone on its screen: the 40 px display face
 *        when no word of it is wider than the body and its lines are no
 *        taller than the body, else the title face.
 * @param text   The sentence.
 * @param len    Its bytes.
 * @param body_h The body's height, px.
 * @return The face.
 */
static kui_text_face_t ws_sentence_face(const char *text, size_t len, int32_t body_h)
{
    kui_text_face_t face = KUI_TEXT_FACE_TITLE;

    if ( ws_word_widest(KUI_TEXT_FACE_DISPLAY_40, text, len) <= (int32_t)KODE_LOOK_BODY_W )
    {
        const kui_text_style_t style = { KUI_TEXT_FACE_DISPLAY_40, (int32_t)KODE_LOOK_BODY_W, 0U, KUI_TEXT_CENTRE, 0U, 0U };
        kui_text_box_t         box   = { 0, 0, 0, 0, 0, 0, 0 };

        if ( (KODE_OK == kui_text_measure(text, len, &style, &box)) && (box.h <= body_h) )
        {
            face = KUI_TEXT_FACE_DISPLAY_40;
        }
    }
    return face;
}

/**
 * @brief The kit's face a number is drawn in.
 * @param face Which of kode_look's three.
 * @return The face.
 */
static kui_text_face_t ws_number_face(kode_look_face_t face)
{
    kui_text_face_t f = KUI_TEXT_FACE_NUMBER_64;

    if ( KODE_LOOK_FACE_160 == face )
    {
        f = KUI_TEXT_FACE_NUMBER_160;
    }
    else if ( KODE_LOOK_FACE_80 == face )
    {
        f = KUI_TEXT_FACE_NUMBER_80;
    }
    else
    {
        /* the 64 px face */
    }
    return f;
}

/**
 * @brief The kit's face of the unit by a number.
 * @param face The number's face.
 * @return The unit's.
 */
static kui_text_face_t ws_unit_face(kode_look_face_t face)
{
    kui_text_face_t f = KUI_TEXT_FACE_NAME;

    if ( KODE_LOOK_FACE_160 == face )
    {
        f = KUI_TEXT_FACE_DISPLAY_40;
    }
    return f;
}

/**
 * @brief How a number and its unit are drawn in the body's width.
 * @param mode     The screen's mode: where the search for a face starts.
 * @param number   The number's first byte.
 * @param num_len  Its bytes.
 * @param unit     The unit's first byte.
 * @param unit_len Its bytes; 0 for none.
 * @return The number's face, and whether the unit fits beside it.
 */
static kode_look_fit_t ws_number_fit(kode_look_mode_t mode, const char *number, size_t num_len, const char *unit,
                                  size_t unit_len)
{
    static const kode_look_face_t FACES[KODE_LOOK_FACE_COUNT] = { KODE_LOOK_FACE_160, KODE_LOOK_FACE_80,
                                                                  KODE_LOOK_FACE_64 };
    int32_t need[KODE_LOOK_FACE_COUNT];

    for ( uint32_t f = 0U; f < (uint32_t)KODE_LOOK_FACE_COUNT; f++ )
    {
        need[FACES[f]] = ws_text_width(ws_number_face(FACES[f]), number, num_len);
        if ( 0U < unit_len )
        {
            need[FACES[f]] += (int32_t)KODE_LOOK_UNIT_GAP + ws_text_width(ws_unit_face(FACES[f]), unit, unit_len);
        }
    }
    return kode_look_fit(mode, number, num_len, need, (int32_t)KODE_CANVAS_BODY_W);
}

/**
 * @brief What a text alone is drawn as: a sentence, unless it is alone on
 *        its screen and reads as a number that fits the body in the smallest
 *        number face.
 * @param text The text.
 * @param mode The mode it is drawn in.
 * @param t    Out: what it reads as, its shape the one drawn.
 */
static void ws_text_drawn(const char *text, kode_look_mode_t mode, kode_look_text_t *t)
{
    kode_look_read(text, t);
    if ( KODE_LOOK_ONE != mode )
    {
        t->shape = KODE_LOOK_SENTENCE;
    }
    else if ( (KODE_LOOK_SENTENCE != t->shape)
              && (ws_text_width(KUI_TEXT_FACE_NUMBER_64, &text[t->number_at], t->number_len) > (int32_t)KODE_LOOK_BODY_W) )
    {
        t->shape = KODE_LOOK_SENTENCE;
    }
    else
    {
        /* a number that fits, or a sentence */
    }
}

/* ---- A label's masks ---- */

/**
 * @brief Whether a label's masks hold what a job writes.
 * @param lab The label.
 * @param job The job.
 * @return true when they do.
 */
static bool ws_label_same(const wlabel_t *lab, const wjob_t *job)
{
    bool same = lab->held && (lab->len == job->len) && (lab->face == job->face) && (lab->wrap == job->wrap)
                && (lab->lines == job->lines) && (lab->align == job->align) && (lab->box_w == job->box_w)
                && (lab->marks == job->marks) && (lab->cut_y == job->cut_y) && (lab->cut_h == job->cut_h);

    for ( size_t b = 0U; same && (b < job->len); b++ )
    {
        same = (lab->text[b] == job->text[b]);
    }
    return same;
}

/**
 * @brief Take a label's masks off its nodes and free them.
 *
 * Between two frames, so no frame names them.
 *
 * @param w    The widget stage.
 * @param lab  The label.
 * @param ink  Its ink node; KSTAGE_NODE_NONE for none.
 * @param mark Its mark node; KSTAGE_NODE_NONE for none.
 */
static void ws_label_off(kode_wstage_t *w, wlabel_t *lab, uint32_t ink, uint32_t mark)
{
    if ( NULL != lab->px )
    {
        if ( KSTAGE_NODE_NONE != ink )
        {
            (void)kode_stage_set_mask(w->stage, ink, NULL, 0, 0);
        }
        if ( KSTAGE_NODE_NONE != mark )
        {
            (void)kode_stage_set_mask(w->stage, mark, NULL, 0, 0);
        }
        khal_free(lab->px);
        lab->px = NULL;
    }
    lab->held = false;
}

/**
 * @brief Say once that PSRAM refused a block.
 * @param w     The widget stage.
 * @param bytes The bytes asked.
 * @param what  What it was for and what is left out: WSTAGE_MEM_*.
 */
static void ws_mem_tell(kode_wstage_t *w, size_t bytes, const char *what)
{
    if ( !w->mem_told )
    {
        KLOG_W(TAG, "PSRAM refused %" PRIu32 " bytes for %s", (uint32_t)bytes, what);
        w->mem_told = true;
    }
}

/**
 * @brief Find where a text's numbers stand, as kode_look_mark() marks them.
 * @param w    The widget stage: its room for the marked text and the spans.
 * @param text The text, NUL terminated.
 * @return How many numbers; their spans are in w's span_at and span_len.
 */
static uint32_t ws_marks_find(kode_wstage_t *w, const char *text)
{
    const size_t marked = kode_look_mark(text, KODE_WSTAGE_RGB_ACTION, w->marked, sizeof(w->marked));
    uint32_t     n      = 0U;
    size_t       at     = 0U;
    size_t       j      = 0U;

    while ( (j < marked) && (n < WSTAGE_SPANS_MAX) )
    {
        if ( WSTAGE_MARK_CHAR == w->marked[j] )
        {
            j            += WSTAGE_MARK_OPEN;
            w->span_at[n] = at;
            while ( (j < marked) && (WSTAGE_MARK_CHAR != w->marked[j]) )
            {
                j++;
                at++;
            }
            w->span_len[n] = at - w->span_at[n];
            n++;
            j++;
        }
        else
        {
            j++;
            at++;
        }
    }
    return n;
}

/**
 * @brief Write a text into its masks: its numbers into the mark, the rest
 *        and the dots of a cut line into the ink.
 *
 * kui_text_write() writes one span in the second colour; a text with more
 * numbers is written a span at a time, everything else of each pass going to
 * a sink: each gap between numbers into the ink, the tail and the dots into
 * the ink, each number into the mark.
 *
 * @param w    The widget stage: the spans.
 * @param job  The text and how.
 * @param box  Where, as kui_text_write() takes it.
 * @param ink  The ink mask.
 * @param mark The mark mask; NULL with @p n 0.
 * @param sink A mask as large, written and thrown away; NULL with @p n 0.
 * @param n    The numbers.
 * @return As kui_text_write().
 */
static kode_status_t ws_label_write(const kode_wstage_t *w, const wjob_t *job, const kui_text_box_t *box, uint8_t *ink,
                                 uint8_t *mark, uint8_t *sink, uint32_t n)
{
    kui_text_style_t style  = { job->face, job->wrap, job->lines, job->align, 0U, 0U };
    const uint32_t   stride = (uint32_t)box->ink_w;
    kode_status_t    st     = KODE_OK;

    if ( 0U == n )
    {
        st = kui_text_write(job->text, job->len, &style, box, ink, NULL, stride);
    }
    else
    {
        size_t tail = 0U;

        for ( uint32_t j = 0U; (j < n) && (KODE_OK == st); j++ )
        {
            if ( w->span_at[j] > tail )
            {
                style.mark_at  = tail;
                style.mark_len = w->span_at[j] - tail;
                st             = kui_text_write(job->text, job->len, &style, box, sink, ink, stride);
            }
            tail = w->span_at[j] + w->span_len[j];
        }
        if ( KODE_OK == st )
        {
            style.mark_at  = 0U;
            style.mark_len = tail;
            st             = kui_text_write(job->text, job->len, &style, box, ink, sink, stride);
        }
        for ( uint32_t j = 0U; (j < n) && (KODE_OK == st); j++ )
        {
            style.mark_at  = w->span_at[j];
            style.mark_len = w->span_len[j];
            st             = kui_text_write(job->text, job->len, &style, box, sink, mark, stride);
        }
    }
    return st;
}

/**
 * @brief The box a label's masks are written in.
 *
 * A centred text written across a box wider or narrower than its own puts
 * each line half the room over: a line moves by half the difference, a pixel
 * more or less by its own width's parity, so its ink box widens by a column
 * on each side. A job that cuts its rows keeps only the ink inside them: a
 * text is cut to the box that holds it. A mask past KSTAGE_SIDE_MAX keeps
 * its first rows and columns.
 *
 * @param job The job.
 * @param box In: the text's boxes; out: the ones its masks are written in.
 */
static void ws_label_across(const wjob_t *job, kui_text_box_t *box)
{
    if ( (KUI_TEXT_CENTRE == job->align) && (0 < job->box_w) && (job->box_w != box->w) )
    {
        box->ink_x += ((job->box_w - box->w) / WSTAGE_HALVES) - (WSTAGE_CENTRE_SLACK / WSTAGE_HALVES);
        box->ink_w += WSTAGE_CENTRE_SLACK;
        box->w      = job->box_w;
    }
    if ( 0 < job->cut_h )
    {
        int32_t top  = box->ink_y;
        int32_t foot = box->ink_y + box->ink_h;

        if ( job->cut_y > top )
        {
            top = job->cut_y;
        }
        if ( (job->cut_y + job->cut_h) < foot )
        {
            foot = job->cut_y + job->cut_h;
        }
        box->ink_y = top;
        box->ink_h = 0;
        if ( foot > top )
        {
            box->ink_h = foot - top;
        }
    }
    if ( box->ink_w > (int32_t)KSTAGE_SIDE_MAX )
    {
        box->ink_w = (int32_t)KSTAGE_SIDE_MAX;
    }
    if ( box->ink_h > (int32_t)KSTAGE_SIDE_MAX )
    {
        box->ink_h = (int32_t)KSTAGE_SIDE_MAX;
    }
}

/**
 * @brief Write a label's masks and give them to its nodes; its box is measured.
 * @param w    The widget stage.
 * @param lab  The label, its masks off.
 * @param ink  Its ink node.
 * @param mark Its mark node; KSTAGE_NODE_NONE for none.
 * @param job  What it writes.
 */
static void ws_label_masks(kode_wstage_t *w, wlabel_t *lab, uint32_t ink, uint32_t mark, const wjob_t *job)
{
    kui_text_box_t box = lab->box;
    uint32_t       n   = 0U;

    ws_label_across(job, &box);
    if ( job->marks && (KSTAGE_NODE_NONE != mark) )
    {
        n = ws_marks_find(w, job->text);
    }
    if ( (0 >= box.ink_w) || (0 >= box.ink_h) )
    {
        /* Nothing to draw: the labels hold no mask. */
        lab->held = true;
    }
    else
    {
        const size_t bytes = (size_t)box.ink_w * (size_t)box.ink_h;
        size_t       sum   = bytes;
        uint8_t     *sink  = NULL;

        if ( 0U < n )
        {
            sum = bytes * WSTAGE_TWO_MASKS;
        }
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the masks are bytes */
        lab->px = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, sum);
        if ( NULL == lab->px )
        {
            ws_mem_tell(w, sum, WSTAGE_MEM_MASK);
        }
        else if ( 0U < n )
        {
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the sink is bytes */
            sink = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, bytes);
            if ( NULL == sink )
            {
                ws_mem_tell(w, bytes, WSTAGE_MEM_MASK);
                khal_free(lab->px);
                lab->px = NULL;
            }
        }
        else
        {
            /* one colour: no sink */
        }
        if ( NULL != lab->px )
        {
            uint8_t *mk = NULL;

            if ( 0U < n )
            {
                mk = &lab->px[bytes];
            }
            if ( KODE_OK == ws_label_write(w, job, &box, lab->px, mk, sink, n) )
            {
                const kstage_mask_t m = { lab->px, (uint32_t)box.ink_w, (uint32_t)box.ink_h, (uint32_t)box.ink_w };

                (void)kode_stage_set_mask(w->stage, ink, &m, box.ink_x, box.ink_y);
                if ( NULL != mk )
                {
                    const kstage_mask_t k = { mk, (uint32_t)box.ink_w, (uint32_t)box.ink_h, (uint32_t)box.ink_w };

                    (void)kode_stage_set_mask(w->stage, mark, &k, box.ink_x, box.ink_y);
                }
                lab->held = true;
            }
            else
            {
                /* The face writes nothing: the label stays empty. */
                khal_free(lab->px);
                lab->px = NULL;
            }
        }
        if ( NULL != sink )
        {
            khal_free(sink);
        }
    }
}

/**
 * @brief Make a label say a text: its box measured and its masks written,
 *        only when what it says, its face or its width changed.
 * @param w    The widget stage.
 * @param lab  The label.
 * @param ink  Its ink node.
 * @param mark Its mark node; KSTAGE_NODE_NONE for none.
 * @param job  What it writes.
 */
static void ws_label_say(kode_wstage_t *w, wlabel_t *lab, uint32_t ink, uint32_t mark, const wjob_t *job)
{
    if ( !ws_label_same(lab, job) )
    {
        const kui_text_style_t style = { job->face, job->wrap, job->lines, job->align, 0U, 0U };

        ws_label_off(w, lab, ink, mark);
        (void)memset(lab->text, 0, sizeof(lab->text));
        if ( (0U < job->len) && (job->len < sizeof(lab->text)) )
        {
            (void)memcpy(lab->text, job->text, job->len);
        }
        lab->len   = job->len;
        lab->face  = job->face;
        lab->wrap  = job->wrap;
        lab->lines = job->lines;
        lab->align = job->align;
        lab->box_w = job->box_w;
        lab->marks = job->marks;
        lab->cut_y = job->cut_y;
        lab->cut_h = job->cut_h;
        (void)memset(&lab->box, 0, sizeof(lab->box));
        if ( KODE_OK == kui_text_measure(job->text, job->len, &style, &lab->box) )
        {
            ws_label_masks(w, lab, ink, mark, job);
        }
    }
}

/* ---- A widget's nodes ---- */

/**
 * @brief Give a widget back its empty state: no node, no mask. What its
 *        place carries across its nodes stays: a finger's look and its
 *        hides (kode_wstage_hides()).
 * @param wd The widget.
 */
static void ws_widget_clear(wwidget_t *wd)
{
    const bool     down  = wd->down;
    const bool     off   = wd->off;
    const uint32_t hides = wd->hides;

    (void)memset(wd, 0, sizeof(*wd));
    wd->down  = down;
    wd->off   = off;
    wd->hides = hides;
    for ( uint32_t p = 0U; p < KODE_WSTAGE_PARTS; p++ )
    {
        wd->node[p] = KSTAGE_NODE_NONE;
    }
}

/**
 * @brief Free a widget's masks and its list's block, its nodes already gone:
 *        between two frames, so no frame names them.
 * @param wd The widget.
 */
static void ws_widget_release(wwidget_t *wd)
{
    for ( uint32_t l = 0U; l < WSTAGE_LABELS; l++ )
    {
        if ( NULL != wd->label[l].px )
        {
            khal_free(wd->label[l].px);
        }
    }
    if ( NULL != wd->list )
    {
        for ( uint32_t r = 0U; r < KODE_LIST_ROWS_MAX; r++ )
        {
            if ( NULL != wd->list->label[r].px )
            {
                khal_free(wd->list->label[r].px);
            }
        }
        if ( NULL != wd->list->fade )
        {
            khal_free(wd->list->fade);
        }
        khal_free(wd->list);
    }
}

/**
 * @brief Remove a widget's nodes, then free its masks: the stage names them
 *        no more, and no frame does between two frames.
 * @param w  The widget stage.
 * @param wd The widget.
 */
static void ws_widget_drop(kode_wstage_t *w, wwidget_t *wd)
{
    if ( wd->made )
    {
        for ( uint32_t p = 0U; p < KODE_WSTAGE_PARTS; p++ )
        {
            if ( KSTAGE_NODE_NONE != wd->node[p] )
            {
                ws_node_forget(w, wd->node[p]);
            }
        }
        for ( uint32_t r = 0U; (NULL != wd->list) && (r < wd->list->rows); r++ )
        {
            ws_node_forget(w, wd->list->pill[r]);
            ws_node_forget(w, wd->list->ink[r]);
        }
        (void)kode_stage_remove(w->stage, wd->node[KODE_WSTAGE_PART_GROUP]);
    }
    ws_widget_release(wd);
    ws_widget_clear(wd);
}

/**
 * @brief Whether a canvas or a picture is the glass's size.
 * @param b Its pixels; NULL for none.
 * @return true when it is.
 */
static bool ws_pixels_whole(const kode_canvasbuf_t *b)
{
    bool whole = false;

    if ( NULL != b )
    {
        uint32_t  w  = 0U;
        uint32_t  h  = 0U;
        const uint8_t *px = kode_canvasbuf_image_view(b, &w, &h);

        if ( NULL == px )
        {
            const kode_raster_t r = kode_canvasbuf_view(b);

            w = r.w;
            h = r.h;
        }
        whole = (KODE_CANVAS_WIDTH_MAX == w) && (KODE_CANVAS_HEIGHT_MAX == h);
    }
    return whole;
}

/**
 * @brief Move a node to whole pixels from its parent.
 * @param w    The widget stage.
 * @param node The node.
 * @param x    Its left, px.
 * @param y    Its top, px.
 */
static void ws_move(kode_wstage_t *w, uint32_t node, int32_t x, int32_t y)
{
    (void)kode_stage_set_pos(w->stage, node, (float)x, (float)y);
}

/**
 * @brief Give a node its colour and whether it takes a touch.
 * @param w     The widget stage.
 * @param node  The node; KSTAGE_NODE_NONE does nothing.
 * @param rgb   0xRRGGBB.
 * @param takes Whether it takes a touch.
 */
static void ws_node_dress(kode_wstage_t *w, uint32_t node, uint32_t rgb, bool takes)
{
    if ( KSTAGE_NODE_NONE != node )
    {
        (void)kode_stage_set_rgb(w->stage, node, rgb);
        (void)kode_stage_set_touch(w->stage, node, takes);
    }
}

/**
 * @brief Give a rounded rectangle its box, its corners and its look. The
 *        engine holds the corners to half its shorter side, so a radius too
 *        large for its box draws a round end; its mask is the engine's, shared by
 *        size and radius.
 * @param w     The widget stage.
 * @param node  The rectangle; KSTAGE_NODE_NONE does nothing.
 * @param b     Its box in its parent, px.
 * @param r     Its corners' radius, px.
 * @param rgb   Its colour, 0xRRGGBB.
 * @param takes Whether it takes a touch.
 */
static void ws_rect_dress(kode_wstage_t *w, uint32_t node, const wbox_t *b, int32_t r, uint32_t rgb, bool takes)
{
    if ( KSTAGE_NODE_NONE != node )
    {
        (void)kode_stage_set_pos(w->stage, node, (float)b->x, (float)b->y);
        (void)kode_stage_set_shape(w->stage, node, (float)b->w, (float)b->h);
        (void)kode_stage_set_radius(w->stage, node, (float)r);
        ws_node_dress(w, node, rgb, takes);
    }
}

/**
 * @brief Give a row's pill its box and look: the widget's box, from its corner.
 * @param w     The widget stage.
 * @param node  The pill.
 * @param rw    Its width.
 * @param h     Its height.
 * @param takes Whether it takes a touch.
 */
static void ws_row_dress(kode_wstage_t *w, uint32_t node, int32_t rw, int32_t h, bool takes)
{
    const wbox_t b = { 0, 0, rw, h };

    ws_rect_dress(w, node, &b, (int32_t)KODE_LOOK_ROW_RADIUS, KODE_WSTAGE_RGB_SURFACE, takes);
}

/* ---- What each widget says ---- */

/**
 * @brief Lay a value's number and unit in their box and write them.
 * @param w        The widget stage.
 * @param wd       The widget: its number and unit labels.
 * @param v        What they say, where and how.
 * @param centre_h Out: the height it centres in a box of the app's height,
 *                 kode_look_value_centre_h()'s.
 * @return The box's height, px, its row's padding included.
 */
static int32_t ws_value_dress(kode_wstage_t *w, wwidget_t *wd, const wvalue_t *v, int32_t *centre_h)
{
    const kode_look_fit_t fit = ws_number_fit(v->mode, v->number, v->num_len, v->unit, v->unit_len);
    const wjob_t num_job  = { v->number, v->num_len, ws_number_face(fit.face), 0, 0U, KUI_TEXT_LEFT, 0, false, 0, 0 };
    const wjob_t unit_job = { v->unit, v->unit_len, ws_unit_face(fit.face), 0, 0U, KUI_TEXT_LEFT, 0, false, 0, 0 };
    const kui_text_box_t *nb;
    const kui_text_box_t *ub;
    kode_look_value_at_t  at;
    int32_t               box_w = v->box_w;
    int32_t               pad   = 0;
    int32_t               uw    = 0;

    ws_label_say(w, &wd->label[WSTAGE_LABEL_NUMBER], wd->node[KODE_WSTAGE_PART_NUMBER], KSTAGE_NODE_NONE, &num_job);
    ws_label_say(w, &wd->label[WSTAGE_LABEL_UNIT], wd->node[KODE_WSTAGE_PART_UNIT], KSTAGE_NODE_NONE, &unit_job);
    nb = &wd->label[WSTAGE_LABEL_NUMBER].box;
    ub = &wd->label[WSTAGE_LABEL_UNIT].box;
    if ( 0U < v->unit_len )
    {
        uw = ub->w;
    }
    if ( 0 >= box_w )
    {
        box_w = nb->w;
        if ( fit.beside && (0 < uw) )
        {
            box_w += (int32_t)KODE_LOOK_UNIT_GAP + uw;
        }
        else if ( uw > box_w )
        {
            box_w = uw;
        }
        else
        {
            /* the number is the widest */
        }
    }
    kode_look_value_place(fit, box_w, nb->w, nb->h, nb->baseline, uw, ub->baseline, &at);
    if ( v->row )
    {
        /* KODE_LOOK_VALUE_PAD_V over and under a row's labels. */
        pad = (int32_t)KODE_LOOK_VALUE_PAD_V;
    }
    ws_move(w, wd->node[KODE_WSTAGE_PART_NUMBER], at.num_x, v->top + pad + at.num_y);
    ws_move(w, wd->node[KODE_WSTAGE_PART_UNIT], at.unit_x, v->top + pad + at.unit_y);
    ws_node_dress(w, wd->node[KODE_WSTAGE_PART_NUMBER], v->num_rgb, true);
    ws_node_dress(w, wd->node[KODE_WSTAGE_PART_UNIT], v->unit_rgb, true);
    *centre_h = kode_look_value_centre_h(v->row, nb->h, uw, ub->h, &at);
    return kode_look_value_h(v->mode, v->row, fit, nb->h, uw, ub->h, &at);
}

/**
 * @brief Make a line of text say what it holds: in the mode's face, wrapped
 *        and cut with dots in its box, its numbers in the look's colour
 *        unless the app gave it a colour.
 * @param w  The widget stage.
 * @param d  The description.
 * @param i    The text's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_line_dress(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    const kode_look_mode_t mode    = wd->form.mode;
    const size_t           len     = ws_text_len(d->text[i], KODE_SCREEN_TEXT_MAX);
    const bool             painted = (KODE_WIDGET_COLOR_KIT != d->color[i]);
    wjob_t                 job     = { d->text[i], len, KUI_TEXT_FACE_BODY, (int32_t)KODE_LOOK_BODY_W, 0U,
                                       KUI_TEXT_CENTRE, (int32_t)KODE_LOOK_BODY_W, !painted, 0, 0 };
    kode_look_text_t       read;
    uint32_t               ink_rgb = KODE_WSTAGE_RGB_TEXT_ON_BG;
    float                  x       = 0.0f;
    float                  y       = 0.0f;

    kode_look_read(d->text[i], &read);
    if ( KODE_LOOK_MANY == mode )
    {
        job.face  = KUI_TEXT_FACE_NAME;
        job.wrap  = WSTAGE_ROW_TEXT_W;
        job.align = KUI_TEXT_LEFT;
        job.box_w = 0;
        x         = (float)KODE_LOOK_ROW_PAD_H;
        y         = (float)KODE_LOOK_ROW_PAD_V;
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        job.face = KUI_TEXT_FACE_TITLE;
    }
    else if ( KODE_LOOK_ONE == mode )
    {
        job.face = ws_sentence_face(d->text[i], len, w->body_h);
    }
    else
    {
        /* Plain: the body face, centred, wrapped across its room; with none, as wide as it is. */
        job.wrap  = room->w;
        job.box_w = room->w;
    }
    if ( painted )
    {
        ink_rgb = d->color[i];
    }
    ws_label_say(w, &wd->label[WSTAGE_LABEL_LINE], wd->node[KODE_WSTAGE_PART_INK], wd->node[KODE_WSTAGE_PART_MARK], &job);
    wd->h = wd->label[WSTAGE_LABEL_LINE].box.h;
    (void)kode_stage_set_pos(w->stage, wd->node[KODE_WSTAGE_PART_INK], x, y);
    (void)kode_stage_set_pos(w->stage, wd->node[KODE_WSTAGE_PART_MARK], x, y);
    ws_node_dress(w, wd->node[KODE_WSTAGE_PART_INK], ink_rgb, KODE_LOOK_SENTENCE != read.shape);
    ws_node_dress(w, wd->node[KODE_WSTAGE_PART_MARK], KODE_WSTAGE_RGB_ACTION, KODE_LOOK_SENTENCE != read.shape);
    if ( KODE_LOOK_MANY == mode )
    {
        wd->h += WSTAGE_HALVES * (int32_t)KODE_LOOK_ROW_PAD_V;
        ws_row_dress(w, wd->node[KODE_WSTAGE_PART_ROW], (int32_t)KODE_LOOK_BODY_W, wd->h, KODE_LOOK_SENTENCE != read.shape);
    }
}

/**
 * @brief Make a text alone that reads as a number say it: its name over it,
 *        then the number and its unit as a value.
 * @param w  The widget stage.
 * @param d  The description.
 * @param i  The text's place.
 * @param wd Its nodes.
 */
static void ws_stack_dress(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd)
{
    const char *const text    = d->text[i];
    const bool        painted = (KODE_WIDGET_COLOR_KIT != d->color[i]);
    kode_look_text_t  t;
    wvalue_t          v;
    int32_t           centre_h = 0;

    kode_look_read(text, &t);
    (void)memset(&v, 0, sizeof(v));
    v.mode     = wd->form.mode;
    v.number   = &text[t.number_at];
    v.num_len  = t.number_len;
    v.unit     = &text[t.unit_at];
    v.unit_len = t.unit_len;
    v.box_w    = (int32_t)KODE_LOOK_BODY_W;
    v.num_rgb  = KODE_WSTAGE_RGB_TEXT_ON_BG;
    v.unit_rgb = KODE_WSTAGE_RGB_ACTION;
    if ( painted )
    {
        v.num_rgb  = d->color[i];
        v.unit_rgb = d->color[i];
    }
    if ( KODE_LOOK_NAMED == t.shape )
    {
        const wjob_t job = { text, t.name_len, KUI_TEXT_FACE_NAME, (int32_t)KODE_LOOK_BODY_W, 0U, KUI_TEXT_CENTRE,
                             (int32_t)KODE_LOOK_BODY_W, false, 0, 0 };

        ws_label_say(w, &wd->label[WSTAGE_LABEL_NAME], wd->node[KODE_WSTAGE_PART_NAME], KSTAGE_NODE_NONE, &job);
        (void)kode_stage_set_pos(w->stage, wd->node[KODE_WSTAGE_PART_NAME], 0.0f, 0.0f);
        ws_node_dress(w, wd->node[KODE_WSTAGE_PART_NAME], KODE_WSTAGE_RGB_TEXT_MUTED, true);
        v.top = wd->label[WSTAGE_LABEL_NAME].box.h + (int32_t)KODE_LOOK_NAME_GAP;
    }
    wd->h = v.top + ws_value_dress(w, wd, &v, &centre_h);
}

/**
 * @brief Make a value say its number and unit: in the biggest face that
 *        fits, the unit beside it on its baseline or under it; in a row's
 *        pill among many.
 *        A box taller or shorter than the value holds it in its middle, as
 *        the flex row's centred track does, the padding under it left out.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The value's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_value_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    wvalue_t v;
    int32_t  centre_h = 0;

    (void)memset(&v, 0, sizeof(v));
    v.mode     = wd->form.mode;
    v.number   = d->text[i];
    v.num_len  = ws_text_len(d->text[i], KODE_SCREEN_TEXT_MAX);
    v.unit     = d->unit[i];
    v.unit_len = ws_text_len(d->unit[i], KODE_VALUE_UNIT_MAX);
    v.box_w    = room->w;
    v.row      = (KODE_LOOK_MANY == wd->form.mode);
    v.num_rgb  = KODE_WSTAGE_RGB_TEXT_ON_BG;
    v.unit_rgb = KODE_WSTAGE_RGB_ACTION;
    if ( KODE_WIDGET_COLOR_KIT != d->color[i] )
    {
        v.num_rgb = d->color[i];
    }
    wd->h = ws_value_dress(w, wd, &v, &centre_h);
    if ( v.row )
    {
        ws_row_dress(w, wd->node[KODE_WSTAGE_PART_ROW], (int32_t)KODE_LOOK_BODY_W, wd->h, true);
    }
    if ( 0 < room->h )
    {
        v.top = (room->h - centre_h) / WSTAGE_HALVES;
        wd->h = ws_value_dress(w, wd, &v, &centre_h);
    }
}

/**
 * @brief Make an icon show its glyph: light grey, centred in the room its
 *        mode gives it, at the largest size the kit draws it up to that room.
 *        The glyph is the engine's shared copy.
 *        A kit row with no size it can pick is said once, until one shows.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The icon's place.
 * @param wd   Its nodes.
 * @param room Its box: its glyph stands in its middle.
 */
static void ws_icon_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    const uint32_t   node  = wd->node[KODE_WSTAGE_PART_GLYPH];
    const void      *glyph = NULL;
    kode_look_icon_t ic;

    kode_look_icon(wd->form.mode, &ic);
    if ( NULL != d->icon[i] )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the description keeps kui_glyph_row()'s array of image pointers as void */
        const void *const *const row   = (const void *const *)d->icon[i];
        uint8_t                  drawn = 0U;

        for ( uint32_t z = 0U; z < KUI_GLYPH_SIZE_COUNT; z++ )
        {
            if ( NULL != row[z] )
            {
                drawn |= (uint8_t)(1U << z);
            }
        }

        const int32_t at = kode_look_icon_pick(drawn, kui_glyph_sizes, KUI_GLYPH_SIZE_COUNT, ic.at_most);

        if ( 0 <= at )
        {
            glyph = row[at];
        }
    }
    if ( NULL == glyph )
    {
        if ( !wd->told )
        {
            KLOG_W(TAG, "icon %" PRIu32 " names no glyph; it stays empty", i);
            wd->told = true;
        }
    }
    else
    {
        wd->told = false;
    }
    if ( glyph != wd->glyph )
    {
        const uint8_t *a8     = NULL;
        uint32_t       gw     = 0U;
        uint32_t       gh     = 0U;
        uint32_t       stride = 0U;
        kstage_mask_t  m;

        (void)kode_stage_set_mask(w->stage, node, NULL, 0, 0);
        wd->glyph = NULL;
        if ( NULL == glyph )
        {
            /* said above */
        }
        else if ( (KODE_OK == kui_text_glyph(glyph, &a8, &gw, &gh, &stride))
                  && (KODE_OK == kode_stage_glyph(w->e, glyph, a8, gw, gh, stride, &m)) )
        {
            (void)kode_stage_set_mask(w->stage, node, &m, 0, 0);
            wd->glyph = glyph;
        }
        else
        {
            /* The engine said why once: the icon stays empty. */
        }
    }

    const kstage_node_t *const k  = kstage_node_get(kode_stage_read(w->stage), node);
    int32_t                    gw = 0;
    int32_t                    gh = 0;
    int32_t                    bw = room->w;

    if ( NULL != k )
    {
        gw = (int32_t)k->w;
        gh = (int32_t)k->h;
    }
    if ( 0 >= bw )
    {
        bw = gw;
    }
    wd->h = ic.h;
    if ( 0 < room->h )
    {
        wd->h = room->h;
    }
    ws_move(w, node, (bw / WSTAGE_HALVES) - (gw / WSTAGE_HALVES), (wd->h / WSTAGE_HALVES) - (gh / WSTAGE_HALVES));
    ws_node_dress(w, node, KODE_WSTAGE_RGB_TEXT_ON_BG, false);
}

/**
 * @brief Make a canvas or a picture show its pixels, at their own size:
 *        RGB565 for a canvas, BGRA8888 for a picture.
 *
 * In the column it is centred across. Placed and given a size, it is centred
 * in that box: the box's half less the picture's half, each cut to whole
 * pixels.
 * Placed with no size, and of the glass's size, it starts at its box's
 * corner.
 *
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The widget's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_pixels_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    const uint32_t node = wd->node[KODE_WSTAGE_PART_PIXELS];
    kstage_canvas_t c;

    (void)memset(&c, 0, sizeof(c));
    if ( NULL != d->buf[i] )
    {
        c.px  = kode_canvasbuf_image_view(d->buf[i], &c.w, &c.h);
        c.fmt = KSTAGE_FMT_BGRA8888;
        if ( NULL == c.px )
        {
            const kode_raster_t r = kode_canvasbuf_view(d->buf[i]);

            c.px  = r.px;
            c.w   = r.w;
            c.h   = r.h;
            c.fmt = KSTAGE_FMT_RGB565;
        }
        c.stride = c.w;
        c.lock   = &kode_canvasbuf_hold;
        c.ctx    = d->buf[i];
    }
    if ( (d->buf[i] != wd->buf) && (NULL != c.px) )
    {
        if ( KODE_OK == kode_stage_set_canvas(w->stage, node, &c) )
        {
            wd->buf = d->buf[i];
        }
    }
    wd->h = (int32_t)c.h;
    if ( !wd->form.placed && (0 < room->w) )
    {
        ws_move(w, node, (room->w - (int32_t)c.w) / WSTAGE_HALVES, 0);
    }
    else if ( (0 < room->w) && (0 < room->h) )
    {
        ws_move(w, node, (room->w / WSTAGE_HALVES) - ((int32_t)c.w / WSTAGE_HALVES),
                (room->h / WSTAGE_HALVES) - ((int32_t)c.h / WSTAGE_HALVES));
    }
    else
    {
        ws_move(w, node, 0, 0);
    }
    (void)kode_stage_set_touch(w->stage, node, false);
}

/**
 * @brief Make a text say what it holds: a line, or a number alone on its
 *        screen with its name over it.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The text's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_text_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    if ( KODE_LOOK_SENTENCE == wd->form.shape )
    {
        ws_line_dress(w, d, i, wd, room);
    }
    else
    {
        ws_stack_dress(w, d, i, wd);
    }
}

/* ---- Each kind: what its form reads, its parts, what it says ---- */

/**
 * @brief Note one part a widget is drawn with.
 * @param n     Parts noted so far.
 * @param part  KODE_WSTAGE_PART_*.
 * @param kind  Its node's kind.
 * @param parts The parts.
 * @param kinds Their kinds.
 * @return Parts noted.
 */
static uint32_t ws_part(uint32_t n, uint32_t part, kstage_kind_t kind, uint32_t *parts, kstage_kind_t *kinds)
{
    parts[n] = part;
    kinds[n] = kind;
    return n + 1U;
}

/**
 * @brief A text's form: the shape it is drawn as.
 * @param d The description.
 * @param i The text's place.
 * @param f Its form, its mode set.
 */
static void ws_text_form(const kode_wdesc_t *d, uint32_t i, wform_t *f)
{
    kode_look_text_t t;

    ws_text_drawn(d->text[i], f->mode, &t);
    f->shape = t.shape;
}

/**
 * @brief The form of a kind whose nodes do not depend on what it holds.
 * @param d Unused.
 * @param i Unused.
 * @param f Unused.
 */
static void ws_plain_form(const kode_wdesc_t *d, uint32_t i, wform_t *f)
{
    (void)d;
    (void)i;
    (void)f;
}

/**
 * @brief A canvas's or a picture's form: whether, not placed, it is the
 *        glass's size and stands at (0, 0) over the column.
 * @param d The description.
 * @param i The widget's place.
 * @param f Its form, placed set.
 */
static void ws_pixels_form(const kode_wdesc_t *d, uint32_t i, wform_t *f)
{
    f->whole = !f->placed && ws_pixels_whole(d->buf[i]);
}

/**
 * @brief A text's parts: a line's ink and mark, in a row among many; or a
 *        number alone, with its name when it has one, and its unit.
 * @param f     Its form.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_text_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    uint32_t n = 0U;

    if ( KODE_LOOK_SENTENCE == f->shape )
    {
        if ( KODE_LOOK_MANY == f->mode )
        {
            n = ws_part(n, KODE_WSTAGE_PART_ROW, KSTAGE_NODE_RECT, parts, kinds);
        }
        n = ws_part(n, KODE_WSTAGE_PART_INK, KSTAGE_NODE_LABEL, parts, kinds);
        n = ws_part(n, KODE_WSTAGE_PART_MARK, KSTAGE_NODE_LABEL, parts, kinds);
    }
    else
    {
        if ( KODE_LOOK_NAMED == f->shape )
        {
            n = ws_part(n, KODE_WSTAGE_PART_NAME, KSTAGE_NODE_LABEL, parts, kinds);
        }
        n = ws_part(n, KODE_WSTAGE_PART_NUMBER, KSTAGE_NODE_LABEL, parts, kinds);
        n = ws_part(n, KODE_WSTAGE_PART_UNIT, KSTAGE_NODE_LABEL, parts, kinds);
    }
    return n;
}

/**
 * @brief A value's parts: its number and unit, in a row among many.
 * @param f     Its form.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_value_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    uint32_t n = 0U;

    if ( KODE_LOOK_MANY == f->mode )
    {
        n = ws_part(n, KODE_WSTAGE_PART_ROW, KSTAGE_NODE_RECT, parts, kinds);
    }
    n = ws_part(n, KODE_WSTAGE_PART_NUMBER, KSTAGE_NODE_LABEL, parts, kinds);
    return ws_part(n, KODE_WSTAGE_PART_UNIT, KSTAGE_NODE_LABEL, parts, kinds);
}

/**
 * @brief An icon's parts: its glyph.
 * @param f     Unused.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_icon_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    (void)f;
    return ws_part(0U, KODE_WSTAGE_PART_GLYPH, KSTAGE_NODE_LABEL, parts, kinds);
}

/**
 * @brief A canvas's or a picture's parts: its pixels.
 * @param f     Unused.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_pixels_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    (void)f;
    return ws_part(0U, KODE_WSTAGE_PART_PIXELS, KSTAGE_NODE_CANVAS, parts, kinds);
}

/* ---- The controls ---- */

/**
 * @brief A count of pixels or of characters held to one at least: a width a
 *        text wraps to, which 0 would read as no wrap at all.
 * @param v The count.
 * @return @p v, or 1 when it is less.
 */
static int32_t ws_one_or_more(int32_t v)
{
    int32_t held = v;

    if ( 1 > held )
    {
        held = 1;
    }
    return held;
}

/**
 * @brief Write a whole number in decimal.
 * @param v   The number.
 * @param out Where, NUL terminated.
 * @param cap Its room, bytes, the NUL included; WSTAGE_NUMBER_BYTES holds any.
 * @return The bytes written, the NUL not counted.
 */
static size_t ws_decimal(int32_t v, char *out, size_t cap)
{
    static const char DIGITS[WSTAGE_DECIMAL_BASE + 1U] = "0123456789";
    char              rev[WSTAGE_NUMBER_BYTES];
    uint32_t          mag = (uint32_t)v;
    size_t            n   = 0U;
    size_t            len = 0U;

    if ( 0 > v )
    {
        mag = (uint32_t)(-((int64_t)v));
    }
    do
    {
        rev[n] = DIGITS[mag % WSTAGE_DECIMAL_BASE];
        mag   /= WSTAGE_DECIMAL_BASE;
        n++;
    } while ( (0U != mag) && (n < sizeof(rev)) );
    if ( (0 > v) && ((len + 1U) < cap) )
    {
        out[len] = WSTAGE_MINUS;
        len++;
    }
    while ( (0U < n) && ((len + 1U) < cap) )
    {
        n--;
        out[len] = rev[n];
        len++;
    }
    out[len] = '\0';
    return len;
}

/**
 * @brief Add a text to the end of one being written.
 * @param out  The text, NUL terminated.
 * @param len  Its bytes so far.
 * @param cap  Its room, bytes, the NUL included.
 * @param more What is added, NUL terminated.
 * @return Its bytes after.
 */
static size_t ws_append(char *out, size_t len, size_t cap, const char *more)
{
    size_t n = len;

    for ( size_t j = 0U; ('\0' != more[j]) && ((n + 1U) < cap); j++ )
    {
        out[n] = more[j];
        n++;
    }
    out[n] = '\0';
    return n;
}

/**
 * @brief A text's size as a label shows it: its width, and its height, one
 *        line of its face for an empty text.
 * @param job The text and how.
 * @param tw  Out: its width, px.
 * @param th  Out: its height, px.
 */
static void ws_text_size(const wjob_t *job, int32_t *tw, int32_t *th)
{
    const kui_text_style_t style = { job->face, job->wrap, job->lines, job->align, 0U, 0U };
    kui_text_box_t         box   = { 0, 0, 0, 0, 0, 0, 0 };
    const int32_t          line  = kui_text_line_h(job->face);

    (void)kui_text_measure(job->text, job->len, &style, &box);
    *tw = box.w;
    *th = box.h;
    if ( *th < line )
    {
        *th = line;
    }
}

/**
 * @brief Make one of a control's labels say a text where it stands: at its
 *        top, or centred down in its line and cut to the box that holds it.
 *        It takes a touch, as the control does.
 * @param w   The widget stage.
 * @param wd  The control's nodes.
 * @param job The text and how; its rows kept are set here.
 * @param at  Where it stands.
 */
static void ws_text_put(kode_wstage_t *w, wwidget_t *wd, wjob_t *job, const wput_t *at)
{
    const uint32_t node = wd->node[at->part];
    int32_t        tw   = 0;
    int32_t        th   = 0;
    int32_t        y    = at->top;

    if ( 0 < at->h )
    {
        ws_text_size(job, &tw, &th);
        y          = at->top + ((at->h - th) / WSTAGE_HALVES);
        job->cut_y = at->clip_top - y;
        job->cut_h = at->clip_h;
    }
    ws_label_say(w, &wd->label[at->slot], node, KSTAGE_NODE_NONE, job);
    ws_move(w, node, at->x, y);
    ws_node_dress(w, node, at->rgb, true);
}

/**
 * @brief Give a circle its centre, its radius and its look; it takes a touch.
 * @param w    The widget stage.
 * @param node The circle.
 * @param cx   Its centre's x in its parent, px.
 * @param cy   Its centre's y.
 * @param r    Its radius, px.
 * @param rgb  Its colour, 0xRRGGBB.
 */
static void ws_circle_dress(kode_wstage_t *w, uint32_t node, int32_t cx, int32_t cy, int32_t r, uint32_t rgb)
{
    (void)kode_stage_set_pos(w->stage, node, (float)cx, (float)cy);
    (void)kode_stage_set_radius(w->stage, node, (float)r);
    ws_node_dress(w, node, rgb, true);
}

/**
 * @brief How far along a track a value fills it: the track's length times
 *        the value's part of the range,
 *        rounded down; a value past an end fills to that end.
 * @param len The track's length, px.
 * @param lo  The lowest value.
 * @param hi  The highest; a range with no width fills nothing.
 * @param v   The value.
 * @return The fill's length, 0 to @p len.
 */
static int32_t ws_along(int32_t len, int32_t lo, int32_t hi, int32_t v)
{
    int32_t run = 0;

    if ( lo < hi )
    {
        const int64_t part  = (int64_t)kode_look_value_clamp(lo, hi, v) - (int64_t)lo;
        const int64_t range = (int64_t)hi - (int64_t)lo;

        run = (int32_t)(((int64_t)len * part) / range);
    }
    return run;
}

/**
 * @brief Give a track's fill its box and look, from the track's left end. As
 *        long as the track is high or longer, it is the track's height, its
 *        ends round; shorter, it is a dot as high as it is long, centred on
 *        the track's height, so it lies inside the track's rounded end at
 *        every length. Its mask is the engine's: each new length takes one
 *        from the table shared by size and radius.
 * @param w     The widget stage.
 * @param node  The fill.
 * @param track The track's box in the widget.
 * @param len   The fill's length, px, 0 to the track's.
 */
static void ws_fill_dress(kode_wstage_t *w, uint32_t node, const wbox_t *track, int32_t len)
{
    float high = (float)track->h;
    float top  = (float)track->y;

    if ( len < track->h )
    {
        high = (float)len;
        top  = (float)track->y + (((float)track->h - high) * WSTAGE_FILL_HALF);
    }
    (void)kode_stage_set_pos(w->stage, node, (float)track->x, top);
    (void)kode_stage_set_shape(w->stage, node, (float)len, high);
    (void)kode_stage_set_radius(w->stage, node, high * WSTAGE_FILL_HALF);
    ws_node_dress(w, node, KODE_WSTAGE_RGB_LEVEL, true);
}

/**
 * @brief How far a stacked slider's knob stands below the room it takes in
 *        the column: its pad below the track, which the column's room leaves
 *        out and this stage draws whole.
 * @param w The widget stage.
 * @param i The widget's place.
 * @return The pad, px; 0 for any other widget.
 */
static int32_t ws_knob_foot(const kode_wstage_t *w, uint32_t i)
{
    const wwidget_t *const wd   = &w->widget[i];
    int32_t                foot = 0;

    if ( wd->made && ((uint8_t)KODE_WIDGET_KIND_SLIDER == wd->form.kind) )
    {
        kode_look_slider_t look;

        kode_look_slider(wd->form.mode, &look);
        if ( look.stacked )
        {
            foot = look.knob_pad;
        }
    }
    return foot;
}

/**
 * @brief The width a slider, a switch or a progress bar is laid across: its
 *        room, or the body's for one placed with no size, as widget_stand()
 *        gives its row.
 * @param room Its box.
 * @return The width, px.
 */
static int32_t ws_control_w(const wroom_t *room)
{
    int32_t cw = room->w;

    if ( 0 >= cw )
    {
        cw = (int32_t)KODE_CANVAS_BODY_W;
    }
    return cw;
}

/**
 * @brief A button's pill colour: grey under a finger, else the app's colour
 *        or the kit's yellow.
 * @param d    The description.
 * @param i    The button's place.
 * @param down A finger is on it.
 * @return 0xRRGGBB.
 */
static uint32_t ws_button_rgb(const kode_wdesc_t *d, uint32_t i, bool down)
{
    uint32_t rgb = KODE_WSTAGE_RGB_ACTION;

    if ( down )
    {
        rgb = KODE_WSTAGE_RGB_REST;
    }
    else if ( KODE_WIDGET_COLOR_KIT != d->color[i] )
    {
        rgb = d->color[i];
    }
    else
    {
        /* the kit's yellow */
    }
    return rgb;
}

/**
 * @brief Make a button show its label on its pill: the pill KODE_LOOK_BUTTON_H
 *        tall, KODE_SCREEN_BUTTON_H on a screen with a canvas or an image,
 *        across its room, its corners half its height; the label one line in
 *        the name face, centred in the room kode_look_button_room() gives it
 *        and cut with dots there. The kit's yellow takes dark ink; an app's colour
 *        takes the ink kode_look_ink_dark() picks. Placed with no size, it is
 *        as wide as its label and its sides.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The button's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_button_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    const size_t  len   = ws_text_len(d->text[i], KODE_SCREEN_TEXT_MAX);
    const int32_t sides = WSTAGE_HALVES * (int32_t)KODE_LOOK_BUTTON_PAD_H;
    const int32_t need  = ws_text_width(KUI_TEXT_FACE_NAME, d->text[i], len);
    int32_t       bw    = room->w;
    int32_t       bh    = (int32_t)KODE_LOOK_BUTTON_H;
    uint32_t      ink   = KODE_WSTAGE_RGB_ON_ACCENT;

    if ( KODE_LOOK_PLAIN == wd->form.mode )
    {
        bh = (int32_t)KODE_SCREEN_BUTTON_H;
    }
    if ( 0 < room->h )
    {
        bh = room->h;
    }
    if ( 0 >= bw )
    {
        bw = need + sides;
    }
    if ( (KODE_WIDGET_COLOR_KIT != d->color[i]) && kode_look_ink_dark(d->color[i]) )
    {
        ink = KODE_WSTAGE_RGB_INK_DARK;
    }
    else if ( KODE_WIDGET_COLOR_KIT != d->color[i] )
    {
        ink = KODE_WSTAGE_RGB_TEXT_ON_BG;
    }
    else
    {
        /* the kit's ink on its yellow */
    }

    const int32_t inner = ws_one_or_more(kode_look_button_room(bw, bh, need));
    const wbox_t  shape = { 0, 0, bw, bh };
    wjob_t        job   = { d->text[i], len, KUI_TEXT_FACE_NAME, inner, WSTAGE_CONTROL_LINES, KUI_TEXT_CENTRE,
                            inner, false, 0, 0 };
    const wput_t  at    = { WSTAGE_LABEL_NAME, KODE_WSTAGE_PART_NAME, ink, (bw - inner) / WSTAGE_HALVES, 0, bh, 0, bh };

    ws_rect_dress(w, wd->node[KODE_WSTAGE_PART_PILL], &shape, bh / WSTAGE_HALVES, ws_button_rgb(d, i, wd->down), true);
    ws_text_put(w, wd, &job, &at);
    wd->h = bh;
}

/**
 * @brief Make a switch show its label and its state, as kode_look_switch()
 *        sizes it: alone, the label in the 40 px face over a toggle centred
 *        under it; among few, the label in the title face at the left of a
 *        line the toggle's height, the toggle at its right; else a row, the
 *        label in the name face. On, the toggle is yellow and its knob dark at
 *        the right; off, grey with its knob muted at the left.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The switch's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_switch_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    const size_t  len = ws_text_len(d->text[i], KODE_SCREEN_TEXT_MAX);
    const int32_t bw  = ws_control_w(room);
    kode_look_switch_t sw;
    int32_t            bh = 0;
    int32_t            tw = 0;
    int32_t            th = 0;
    uint32_t           track_rgb = KODE_WSTAGE_RGB_REST;
    uint32_t           knob_rgb  = KODE_WSTAGE_RGB_TEXT_MUTED;

    kode_look_switch(wd->form.mode, &sw);
    bh = sw.h;
    if ( 0 < room->h )
    {
        bh = room->h;
    }

    wjob_t job = { d->text[i], len, KUI_TEXT_FACE_TITLE, ws_one_or_more(bw - (int32_t)KODE_LOOK_ROW_GAP - sw.toggle_w),
                   0U, KUI_TEXT_LEFT, 0, false, 0, 0 };
    wput_t at  = { WSTAGE_LABEL_NAME, KODE_WSTAGE_PART_NAME, KODE_WSTAGE_RGB_TEXT_ON_BG, 0, 0, bh, 0, bh };
    wbox_t tog = { bw - sw.toggle_w, (bh - sw.toggle_h) / WSTAGE_HALVES, sw.toggle_w, sw.toggle_h };

    if ( sw.stacked )
    {
        job.face  = KUI_TEXT_FACE_DISPLAY_40;
        job.wrap  = bw;
        job.align = KUI_TEXT_CENTRE;
        job.box_w = bw;
        at.h      = 0;
        ws_text_size(&job, &tw, &th);
        tog.x = (bw - sw.toggle_w) / WSTAGE_HALVES;
        tog.y = th + sw.gap;
        bh    = tog.y + sw.toggle_h;
    }
    else if ( sw.row )
    {
        const int32_t inside = bh - (WSTAGE_HALVES * (int32_t)KODE_LOOK_ROW_PAD_V);

        job.face = KUI_TEXT_FACE_NAME;
        job.wrap = ws_one_or_more(bw - (int32_t)KODE_LOOK_ROW_PAD_H - sw.end - sw.toggle_w - (int32_t)KODE_LOOK_ROW_GAP);
        at.x     = (int32_t)KODE_LOOK_ROW_PAD_H;
        at.top   = (int32_t)KODE_LOOK_ROW_PAD_V;
        at.h     = inside;
        if ( KODE_WIDGET_COLOR_KIT != d->color[i] )
        {
            /* The row's label takes the colour its box is given. */
            at.rgb = d->color[i];
        }
        tog.x = bw - sw.end - sw.toggle_w;
        tog.y = (int32_t)KODE_LOOK_ROW_PAD_V + ((inside - sw.toggle_h) / WSTAGE_HALVES);
        ws_row_dress(w, wd->node[KODE_WSTAGE_PART_ROW], bw, bh, true);
    }
    else
    {
        /* among few: a line the toggle's height */
    }
    ws_text_put(w, wd, &job, &at);

    const int32_t r  = (sw.toggle_h - (WSTAGE_HALVES * sw.pad)) / WSTAGE_HALVES;
    int32_t       cx = tog.x + sw.pad + r;

    if ( 0 != d->value[i] )
    {
        track_rgb = KODE_WSTAGE_RGB_LEVEL;
        knob_rgb  = KODE_WSTAGE_RGB_ON_ACCENT;
        cx        = (tog.x + sw.toggle_w) - sw.pad - r;
    }
    ws_rect_dress(w, wd->node[KODE_WSTAGE_PART_TRACK], &tog, sw.toggle_h / WSTAGE_HALVES, track_rgb, true);
    ws_circle_dress(w, wd->node[KODE_WSTAGE_PART_KNOB], cx, tog.y + (sw.toggle_h / WSTAGE_HALVES), r, knob_rgb);
    wd->h = bh;
}

/**
 * @brief Make a slider's or a progress bar's words stand in a line: its name
 *        at the left, taking the room the number leaves, and its number in the
 *        look's yellow at the right, both centred down in the line and cut to
 *        the box that holds them.
 * @param w      The widget stage.
 * @param wd     Its nodes.
 * @param name   The name and how; its face is the number's.
 * @param number The number's text.
 * @param box    The line's box in the widget.
 * @param clip   The box that cuts them.
 * @param gap    Between the name and the number, px.
 * @param rgb    The name's colour.
 */
static void ws_ranged_line(kode_wstage_t *w, wwidget_t *wd, wjob_t *name, const char *number, const wbox_t *box,
                           const wbox_t *clip, int32_t gap, uint32_t rgb)
{
    wjob_t  num = { number, ws_text_len(number, WSTAGE_NUMBER_BYTES), name->face, 0, 0U, KUI_TEXT_LEFT, 0, false, 0, 0 };
    int32_t nw  = 0;
    int32_t nh  = 0;

    ws_text_size(&num, &nw, &nh);
    name->wrap = ws_one_or_more(box->w - nw - gap);

    const wput_t name_at = { WSTAGE_LABEL_NAME, KODE_WSTAGE_PART_NAME, rgb, box->x, box->y, box->h, clip->y, clip->h };
    const wput_t num_at  = { WSTAGE_LABEL_NUMBER, KODE_WSTAGE_PART_NUMBER, KODE_WSTAGE_RGB_ACTION,
                             (box->x + box->w) - nw, box->y, box->h, clip->y, clip->h };

    ws_text_put(w, wd, name, &name_at);
    ws_text_put(w, wd, &num, &num_at);
}

/**
 * @brief Make a slider's or a progress bar's name and number stand alone on
 *        their screen: the name, muted, one line in a fixed line over the
 *        number in the biggest face that fits, with its unit, as a value.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The widget's place.
 * @param wd   Its nodes.
 * @param v    The number and its unit; its box's top and width are set here.
 * @param bw   The width, px.
 * @return The head's height: the name, the gap and the number.
 */
static int32_t ws_ranged_head(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, wvalue_t *v,
                              int32_t bw)
{
    wjob_t       job = { d->text[i], ws_text_len(d->text[i], KODE_SCREEN_TEXT_MAX), KUI_TEXT_FACE_NAME, bw,
                         WSTAGE_CONTROL_LINES, KUI_TEXT_CENTRE, bw, false, 0, 0 };
    const wput_t at  = { WSTAGE_LABEL_NAME, KODE_WSTAGE_PART_NAME, KODE_WSTAGE_RGB_TEXT_MUTED, 0, 0, 0, 0, 0 };
    int32_t      centre_h = 0;

    ws_text_put(w, wd, &job, &at);
    v->mode     = KODE_LOOK_ONE;
    v->top      = (int32_t)KODE_LOOK_WIDGET_NAME_H + (int32_t)KODE_LOOK_WIDGET_NAME_GAP;
    v->box_w    = bw;
    v->num_rgb  = KODE_WSTAGE_RGB_TEXT_ON_BG;
    v->unit_rgb = KODE_WSTAGE_RGB_ACTION;
    return v->top + ws_value_dress(w, wd, v, &centre_h);
}

/**
 * @brief Make a slider show its name, its number and its level, as
 *        kode_look_slider() sizes it: alone, the name over the number in the
 *        biggest face that fits over the level; among few, a line of the name
 *        and the number over it; else a row of the name, the number and a
 *        short level at its end. The track is grey, its fill yellow to the
 *        value, the knob light grey at the fill's end; a value past an end is
 *        drawn at it.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The slider's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_slider_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    const int32_t      bw = ws_control_w(room);
    kode_look_slider_t look;
    char               words[WSTAGE_NUMBER_BYTES];
    int32_t            v  = d->value[i];
    wbox_t             track = { 0, 0, 0, 0 };

    kode_look_slider(wd->form.mode, &look);
    if ( d->lo[i] < d->hi[i] )
    {
        v = kode_look_value_clamp(d->lo[i], d->hi[i], v);
    }
    (void)ws_decimal(v, words, sizeof(words));

    wjob_t name = { d->text[i], ws_text_len(d->text[i], KODE_SCREEN_TEXT_MAX), KUI_TEXT_FACE_TITLE, 0, 0U,
                    KUI_TEXT_LEFT, 0, false, 0, 0 };

    if ( look.stacked )
    {
        int32_t head = look.number_h;

        if ( KODE_LOOK_ONE == wd->form.mode )
        {
            wvalue_t value;

            (void)memset(&value, 0, sizeof(value));
            value.number  = words;
            value.num_len = ws_text_len(words, sizeof(words));
            value.unit    = "";
            head          = ws_ranged_head(w, d, i, wd, &value, bw);
        }
        else
        {
            const wbox_t line = { 0, 0, bw, look.number_h };

            ws_ranged_line(w, wd, &name, words, &line, &line, (int32_t)KODE_LOOK_ROW_GAP, KODE_WSTAGE_RGB_TEXT_ON_BG);
        }
        track.x = 0;
        track.y = head + look.gap;
        track.w = look.track_w;
        track.h = look.track;
        wd->h   = track.y + track.h;
    }
    else
    {
        int32_t  bh  = look.h;
        uint32_t rgb = KODE_WSTAGE_RGB_TEXT_ON_BG;

        if ( 0 < room->h )
        {
            bh = room->h;
        }
        if ( KODE_WIDGET_COLOR_KIT != d->color[i] )
        {
            /* The row's name takes the colour its box is given. */
            rgb = d->color[i];
        }

        const int32_t inside = bh - (WSTAGE_HALVES * (int32_t)KODE_LOOK_ROW_PAD_V);
        const int32_t right  = bw - look.end - look.level_w;
        const wbox_t  line   = { look.side, (int32_t)KODE_LOOK_ROW_PAD_V, (right - look.gap) - look.side, inside };
        const wbox_t  clip   = { 0, 0, bw, bh };

        name.face = KUI_TEXT_FACE_NAME;
        ws_row_dress(w, wd->node[KODE_WSTAGE_PART_ROW], bw, bh, true);
        /* The row is one line: the same gap stands between the name, the number and the level. */
        ws_ranged_line(w, wd, &name, words, &line, &clip, look.gap, rgb);
        track.x = right;
        track.y = (int32_t)KODE_LOOK_ROW_PAD_V + ((inside - look.track) / WSTAGE_HALVES);
        track.w = look.level_w;
        track.h = look.track;
        wd->h   = bh;
    }

    const int32_t fill_w = ws_along(track.w, d->lo[i], d->hi[i], v);
    const int32_t half   = track.h / WSTAGE_HALVES;

    ws_rect_dress(w, wd->node[KODE_WSTAGE_PART_TRACK], &track, half, KODE_WSTAGE_RGB_REST, true);
    ws_fill_dress(w, wd->node[KODE_WSTAGE_PART_FILL], &track, fill_w);
    ws_circle_dress(w, wd->node[KODE_WSTAGE_PART_KNOB], track.x + fill_w, track.y + half, half + look.knob_pad,
                    KODE_WSTAGE_RGB_TEXT_ON_BG);
}

/**
 * @brief Make a progress bar show its name, its per cent and its bar, as
 *        kode_look_progress() sizes it: alone, the name over the per cent in
 *        the biggest face that fits, its unit beside, over the bar; among few,
 *        a line of the name and the per cent over the bar; else a row with
 *        that line over a bar along its foot. The bar is grey, filled yellow
 *        to the per cent; a value past an end is drawn at it.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The progress bar's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_progress_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    const int32_t        bw = ws_control_w(room);
    kode_look_progress_t pr;
    char                 words[WSTAGE_NUMBER_BYTES];
    uint32_t             pct = 0U;
    wbox_t               bar = { 0, 0, 0, 0 };

    kode_look_progress(wd->form.mode, &pr);
    if ( d->lo[i] < d->hi[i] )
    {
        pct = kode_look_percent(d->lo[i], d->hi[i], kode_look_value_clamp(d->lo[i], d->hi[i], d->value[i]));
    }

    size_t len  = ws_decimal((int32_t)pct, words, sizeof(words));
    wjob_t name = { d->text[i], ws_text_len(d->text[i], KODE_SCREEN_TEXT_MAX), KUI_TEXT_FACE_TITLE, 0, 0U,
                    KUI_TEXT_LEFT, 0, false, 0, 0 };

    if ( KODE_LOOK_ONE == wd->form.mode )
    {
        wvalue_t value;

        (void)memset(&value, 0, sizeof(value));
        value.number   = words;
        value.num_len  = len;
        value.unit     = WSTAGE_PERCENT_UNIT;
        value.unit_len = ws_text_len(WSTAGE_PERCENT_UNIT, sizeof(WSTAGE_PERCENT_UNIT));
        bar.y          = ws_ranged_head(w, d, i, wd, &value, bw) + pr.gap;
        bar.x          = 0;
        bar.w          = bw;
        wd->h          = bar.y + pr.bar;
    }
    else
    {
        (void)ws_append(words, len, sizeof(words), WSTAGE_PERCENT_AFTER);
        if ( pr.row )
        {
            int32_t  bh  = pr.h;
            uint32_t rgb = KODE_WSTAGE_RGB_TEXT_ON_BG;

            if ( 0 < room->h )
            {
                bh = room->h;
            }
            if ( KODE_WIDGET_COLOR_KIT != d->color[i] )
            {
                /* The row's name takes the colour its box is given. */
                rgb = d->color[i];
            }

            const wbox_t line = { pr.side, pr.top, bw - (WSTAGE_HALVES * pr.side), pr.number_h };

            name.face = KUI_TEXT_FACE_NAME;
            ws_row_dress(w, wd->node[KODE_WSTAGE_PART_ROW], bw, bh, true);
            ws_ranged_line(w, wd, &name, words, &line, &line, (int32_t)KODE_LOOK_ROW_GAP, rgb);
            bar.x = line.x;
            bar.w = line.w;
            wd->h = bh;
        }
        else
        {
            const wbox_t line = { 0, 0, bw, pr.number_h };

            ws_ranged_line(w, wd, &name, words, &line, &line, (int32_t)KODE_LOOK_ROW_GAP, KODE_WSTAGE_RGB_TEXT_ON_BG);
            bar.x = 0;
            bar.w = bw;
            wd->h = pr.number_h + pr.gap + pr.bar;
        }
        bar.y = pr.top + pr.number_h + pr.gap;
    }
    bar.h = pr.bar;

    ws_rect_dress(w, wd->node[KODE_WSTAGE_PART_TRACK], &bar, bar.h / WSTAGE_HALVES, KODE_WSTAGE_RGB_REST, true);
    ws_fill_dress(w, wd->node[KODE_WSTAGE_PART_FILL], &bar,
                  ws_along(bar.w, 0, KODE_LOOK_PERCENT_FULL, (int32_t)pct));
}

/* ---- The lists ---- */

/**
 * @brief How many rows a list holds: what its description keeps, up to
 *        KODE_LIST_ROWS_MAX; 0 with no memory for them.
 * @param d The description.
 * @param i The list's place.
 * @return Its rows.
 */
static uint32_t ws_list_count(const kode_wdesc_t *d, uint32_t i)
{
    uint32_t n = 0U;

    if ( NULL != d->rows[i] )
    {
        n = d->rows[i]->count;
        if ( KODE_LIST_ROWS_MAX < n )
        {
            n = KODE_LIST_ROWS_MAX;
        }
    }
    return n;
}

/**
 * @brief Make a label of a list say a text at its row's left or centre: half
 *        its line less half the text, down; cut to that line, as a row cuts
 *        the text it holds. It takes
 *        no touch: the row under it does.
 * @param w   The widget stage.
 * @param lab The label.
 * @param node Its node.
 * @param job The text and how; its rows kept are set here.
 * @param x   Its left, px.
 * @param top The line's top.
 * @param h   The line's height.
 * @param rgb Its colour.
 */
static void ws_list_put(kode_wstage_t *w, wlabel_t *lab, uint32_t node, wjob_t *job, int32_t x, int32_t top, int32_t h,
                        uint32_t rgb)
{
    int32_t tw = 0;
    int32_t th = 0;

    ws_text_size(job, &tw, &th);

    const int32_t y = top + ((h / WSTAGE_HALVES) - (th / WSTAGE_HALVES));

    job->cut_y = top - y;
    job->cut_h = h;
    ws_label_say(w, lab, node, KSTAGE_NODE_NONE, job);
    ws_move(w, node, x, y);
    ws_node_dress(w, node, rgb, false);
}

/**
 * @brief Take a list's row off the stage, then free its mask: no frame names
 *        it between two frames.
 * @param w The widget stage.
 * @param ls The list; its last row with nodes is @p r.
 * @param r The row.
 */
static void ws_list_row_drop(kode_wstage_t *w, wlist_t *ls, uint32_t r)
{
    ws_node_forget(w, ls->pill[r]);
    ws_node_forget(w, ls->ink[r]);
    (void)kode_stage_remove(w->stage, ls->ink[r]);
    (void)kode_stage_remove(w->stage, ls->pill[r]);
    if ( NULL != ls->label[r].px )
    {
        khal_free(ls->label[r].px);
    }
    (void)memset(&ls->label[r], 0, sizeof(ls->label[r]));
    ls->pill[r] = KSTAGE_NODE_NONE;
    ls->ink[r]  = KSTAGE_NODE_NONE;
}

/**
 * @brief Take the fade and the bar off the stage; the fade's mask is kept
 *        for the one made in its place.
 * @param w  The widget stage.
 * @param wd The list.
 */
static void ws_list_front_drop(kode_wstage_t *w, wwidget_t *wd)
{
    static const uint32_t FRONT[WSTAGE_FRONT_FADE] = { KODE_WSTAGE_PART_FADE, KODE_WSTAGE_PART_BAR };

    for ( uint32_t f = 0U; f < WSTAGE_FRONT_FADE; f++ )
    {
        if ( KSTAGE_NODE_NONE != wd->node[FRONT[f]] )
        {
            ws_node_forget(w, wd->node[FRONT[f]]);
            (void)kode_stage_remove(w->stage, wd->node[FRONT[f]]);
            wd->node[FRONT[f]] = KSTAGE_NODE_NONE;
        }
    }
}

/**
 * @brief Say once that a list's nodes find no room on the stage.
 * @param w The widget stage.
 * @param i The list's place.
 */
static void ws_list_room_tell(kode_wstage_t *w, uint32_t i)
{
    if ( !w->nodes_told )
    {
        KLOG_W(TAG, "the widget stage has no room for list %" PRIu32 "'s rows (%" PRIu32 " held): the rest are left out",
               i, kstage_count(kode_stage_read(w->stage)));
        w->nodes_told = true;
    }
}

/**
 * @brief Keep a list's rows on the stage as many as it holds, and the fade,
 *        alone, and the bar in front of them: the stage draws what was made
 *        later in front, so rows added take the fade and the bar off first
 *        and make them again after. A row the stage has no room for is left
 *        out with the ones after it, the fade and the bar kept room for.
 * @param w     The widget stage.
 * @param wd    The list; its block is made.
 * @param i     The list's place.
 * @param count The rows it holds.
 * @param fade  It is alone: its foot fades.
 */
static void ws_list_rows(kode_wstage_t *w, wwidget_t *wd, uint32_t i, uint32_t count, bool fade)
{
    wlist_t *const ls    = wd->list;
    uint32_t       front = WSTAGE_FRONT_BAR;

    if ( fade )
    {
        front = WSTAGE_FRONT_FADE;
    }
    while ( ls->rows > count )
    {
        ls->rows--;
        ws_list_row_drop(w, ls, ls->rows);
    }
    if ( ls->rows < count )
    {
        ws_list_front_drop(w, wd);
    }

    bool room = true;

    while ( room && (ls->rows < count) )
    {
        const uint32_t r    = ls->rows;
        uint32_t       pill = KSTAGE_NODE_NONE;
        uint32_t       ink  = KSTAGE_NODE_NONE;

        room = (kstage_count(kode_stage_read(w->stage)) + WSTAGE_ROW_NODES + front) <= KSTAGE_NODES_MAX;
        if ( room )
        {
            room = (KODE_OK == ws_node_add(w, KSTAGE_NODE_RECT, wd->node[KODE_WSTAGE_PART_CONTENT], i,
                                           KODE_WSTAGE_PART_ROW, &pill));
        }
        if ( room )
        {
            room = (KODE_OK == ws_node_add(w, KSTAGE_NODE_LABEL, wd->node[KODE_WSTAGE_PART_CONTENT], i,
                                           KODE_WSTAGE_PART_INK, &ink));
            if ( !room )
            {
                ws_node_forget(w, pill);
                (void)kode_stage_remove(w->stage, pill);
            }
        }
        if ( room )
        {
            ls->pill[r] = pill;
            ls->ink[r]  = ink;
            ls->rows++;
        }
        else
        {
            ws_list_room_tell(w, i);
        }
    }
    if ( fade && (KSTAGE_NODE_NONE == wd->node[KODE_WSTAGE_PART_FADE]) )
    {
        if ( KODE_OK != ws_node_add(w, KSTAGE_NODE_LABEL, wd->node[KODE_WSTAGE_PART_GROUP], i, KODE_WSTAGE_PART_FADE,
                                    &wd->node[KODE_WSTAGE_PART_FADE]) )
        {
            ws_list_room_tell(w, i);
        }
    }
    if ( KSTAGE_NODE_NONE == wd->node[KODE_WSTAGE_PART_BAR] )
    {
        if ( KODE_OK != ws_node_add(w, KSTAGE_NODE_RECT, wd->node[KODE_WSTAGE_PART_GROUP], i, KODE_WSTAGE_PART_BAR,
                                    &wd->node[KODE_WSTAGE_PART_BAR]) )
        {
            ws_list_room_tell(w, i);
        }
    }
}

/**
 * @brief Make a list's row show its text on its pill: the chosen one dark on
 *        yellow, the others light on a row's dark; one label, in the title
 *        face alone and the name face among few, centred down the pill and
 *        cut to it.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The list's place.
 * @param ls   Its rows.
 * @param r    The row.
 * @param look How the list is drawn.
 */
static void ws_list_row(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wlist_t *ls, uint32_t r,
                        const kode_look_list_t *look)
{
    const int32_t     rows_w = ws_one_or_more((ls->w - look->inset_l) - look->inset_r);
    const int32_t     y      = (int32_t)r * (look->row_h + look->gap);
    const wbox_t      pill   = { look->inset_l, y, rows_w, look->row_h };
    const char *const text   = d->rows[i]->text[r];
    uint32_t          fill   = KODE_WSTAGE_RGB_SURFACE;
    uint32_t          ink    = KODE_WSTAGE_RGB_TEXT_ON_BG;
    wjob_t            job    = { text, ws_text_len(text, KODE_SCREEN_TEXT_MAX), KUI_TEXT_FACE_NAME,
                                 ws_one_or_more(rows_w - (WSTAGE_HALVES * (int32_t)KODE_LOOK_ROW_PAD_H)), 0U,
                                 KUI_TEXT_LEFT, 0, false, 0, 0 };

    if ( look->big )
    {
        job.face = KUI_TEXT_FACE_TITLE;
    }
    if ( (int32_t)r == d->value[i] )
    {
        fill = KODE_WSTAGE_RGB_ACTION;
        ink  = KODE_WSTAGE_RGB_ON_ACCENT;
    }
    ws_rect_dress(w, ls->pill[r], &pill, look->row_h / WSTAGE_HALVES, fill, true);
    ws_list_put(w, &ls->label[r], ls->ink[r], &job, look->inset_l + (int32_t)KODE_LOOK_ROW_PAD_H, y, look->row_h, ink);
}

/**
 * @brief Write the fade's mask when the list's width changes and give it to
 *        its node: black over the rows' width at the list's foot, its
 *        coverage rising from 0 on its first row to KSTAGE_OPAQUE on its
 *        last: a vertical gradient from transparent to cover.
 * @param w    The widget stage.
 * @param wd   The list.
 * @param look How it is drawn.
 */
static void ws_list_fade(kode_wstage_t *w, wwidget_t *wd, const kode_look_list_t *look)
{
    wlist_t *const ls     = wd->list;
    const uint32_t node   = wd->node[KODE_WSTAGE_PART_FADE];
    const int32_t  rows_w = ws_one_or_more((ls->w - look->inset_l) - look->inset_r);

    if ( (KSTAGE_NODE_NONE != node) && ((NULL == ls->fade) || (ls->fade_w != rows_w)) )
    {
        const size_t bytes = (size_t)rows_w * (size_t)look->fade;

        (void)kode_stage_set_mask(w->stage, node, NULL, 0, 0);
        if ( NULL != ls->fade )
        {
            khal_free(ls->fade);
        }
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the mask is bytes */
        ls->fade   = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, bytes);
        ls->fade_w = rows_w;
        if ( NULL == ls->fade )
        {
            ws_mem_tell(w, bytes, WSTAGE_MEM_MASK);
        }
        for ( int32_t y = 0; (NULL != ls->fade) && (y < look->fade); y++ )
        {
            uint32_t cover = KSTAGE_OPAQUE;

            if ( 1 < look->fade )
            {
                cover = ((uint32_t)KSTAGE_OPAQUE * (uint32_t)y) / ((uint32_t)look->fade - 1U);
            }
            (void)memset(&ls->fade[(size_t)y * (size_t)rows_w], (int32_t)cover, (size_t)rows_w);
        }
    }
    if ( KSTAGE_NODE_NONE != node )
    {
        const kstage_node_t *const k = kstage_node_get(kode_stage_read(w->stage), node);

        if ( (NULL != ls->fade) && (NULL != k) && (k->mask.a8 != ls->fade) )
        {
            const kstage_mask_t m = { ls->fade, (uint32_t)rows_w, (uint32_t)look->fade, (uint32_t)rows_w };

            (void)kode_stage_set_mask(w->stage, node, &m, 0, 0);
        }
        ws_move(w, node, look->inset_l, ls->h - look->fade);
        ws_node_dress(w, node, KODE_WSTAGE_RGB_PAGE, false);
    }
}

/**
 * @brief Where a list's scrollbar stands, with kui_style_scrollbar's look:
 *        at the right less its padding, as
 *        long as the view is of the rows, its padding over and under, at
 *        least WSTAGE_BAR_MIN; along the rest of its track by how far the
 *        rows are scrolled in whole pixels, shorter past an end.
 * @param ls The list; it overflows.
 * @param b Out: the bar's box in the list.
 */
static void ws_list_bar_box(const wlist_t *ls, wbox_t *b)
{
    const int64_t whole = (int64_t)ls->h + (int64_t)ls->over;
    const int32_t track = ls->h - (WSTAGE_HALVES * WSTAGE_BAR_PAD);
    const int32_t foot  = (ls->h - 1) - WSTAGE_BAR_PAD;
    float         pos   = ls->pos;
    int32_t       len   = (int32_t)(((int64_t)track * (int64_t)ls->h) / whole);

    /* Past either end by more than the list and its overflow the bar stands as it does there. */
    if ( pos < -(float)whole )
    {
        pos = -(float)whole;
    }
    if ( pos > ((float)ls->over + (float)whole) )
    {
        pos = (float)ls->over + (float)whole;
    }
    if ( len < WSTAGE_BAR_MIN )
    {
        len = WSTAGE_BAR_MIN;
    }
    if ( len > ls->h )
    {
        len = ls->h;
    }

    const int32_t rem   = track - len;
    const int64_t below = (int64_t)ls->over - (int64_t)floorf(pos + WSTAGE_ROWS_HALF);
    int32_t       y1    = (rem - (int32_t)(((int64_t)rem * below) / (int64_t)ls->over)) + WSTAGE_BAR_PAD;
    int32_t       y2    = (y1 + len) - 1;

    if ( y1 < WSTAGE_BAR_PAD )
    {
        y1 = WSTAGE_BAR_PAD;
        if ( (y1 + WSTAGE_BAR_MIN) > y2 )
        {
            y2 = y1 + WSTAGE_BAR_MIN;
        }
    }
    if ( y2 > foot )
    {
        y2 = foot;
        if ( (y2 - WSTAGE_BAR_MIN) < y1 )
        {
            y1 = y2 - WSTAGE_BAR_MIN;
        }
    }
    b->x = (ls->w - WSTAGE_BAR_PAD) - WSTAGE_BAR_W;
    b->y = y1;
    b->w = WSTAGE_BAR_W;
    b->h = (y2 - y1) + 1;
}

/**
 * @brief Stand a list's rows where it is scrolled, and its bar, shown while
 *        the rows overflow.
 * @param w  The widget stage.
 * @param wd The list; its block is made.
 */
static void ws_list_place(kode_wstage_t *w, const wwidget_t *wd)
{
    const wlist_t *const ls  = wd->list;
    const uint32_t       bar = wd->node[KODE_WSTAGE_PART_BAR];

    (void)kode_stage_set_pos(w->stage, wd->node[KODE_WSTAGE_PART_CONTENT], 0.0f, -ls->pos);
    if ( KSTAGE_NODE_NONE != bar )
    {
        (void)kode_stage_set_visible(w->stage, bar, 0 < ls->over);
        if ( 0 < ls->over )
        {
            wbox_t b = { 0, 0, 0, 0 };

            ws_list_bar_box(ls, &b);
            ws_rect_dress(w, bar, &b, WSTAGE_BAR_R, KODE_WSTAGE_RGB_TRACK, false);
            (void)kode_stage_set_opacity(w->stage, bar, WSTAGE_BAR_OPA);
        }
    }
}

/**
 * @brief Make a list show its rows that scroll, as kode_look_list() sizes
 *        it: a group that clips to its view, the rows in a group that moves
 *        as they are scrolled, the bar while they overflow and, alone, the
 *        fade at its foot. It keeps how far it is scrolled, held within its
 *        overflow, as kui_scroll_set_max() holds a scroller.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The list's place.
 * @param wd   Its nodes.
 * @param room Its box.
 * @param look How it is drawn.
 */
static void ws_list_scroll_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room,
                               const kode_look_list_t *look)
{
    const uint32_t count = ws_list_count(d, i);

    wd->h = look->h;
    (void)kode_stage_set_shape(w->stage, wd->node[KODE_WSTAGE_PART_GROUP], (float)ws_control_w(room), (float)look->h);
    (void)kode_stage_set_clip(w->stage, wd->node[KODE_WSTAGE_PART_GROUP], true);
    if ( NULL == wd->list )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a list's rows */
        wd->list = (wlist_t *)khal_alloc_psram(WSTAGE_ALIGN, sizeof(wlist_t));
        if ( NULL == wd->list )
        {
            ws_mem_tell(w, sizeof(wlist_t), WSTAGE_MEM_LIST);
        }
        else
        {
            (void)memset(wd->list, 0, sizeof(*wd->list));
        }
    }
    if ( NULL != wd->list )
    {
        wlist_t *const ls = wd->list;

        ls->w     = ws_control_w(room);
        ls->h     = look->h;
        ls->row_h = look->row_h;
        ls->gap   = look->gap;
        ws_list_rows(w, wd, i, count, 0 < look->fade);
        for ( uint32_t r = 0U; r < ls->rows; r++ )
        {
            ws_list_row(w, d, i, ls, r, look);
        }
        ls->over = 0;
        if ( 0U < ls->rows )
        {
            const int32_t rows_h = ((int32_t)ls->rows * look->row_h) + (((int32_t)ls->rows - 1) * look->gap);

            if ( rows_h > look->h )
            {
                ls->over = rows_h - look->h;
            }
        }
        if ( ls->pos > (float)ls->over )
        {
            ls->pos = (float)ls->over;
        }
        if ( ls->pos < 0.0f )
        {
            ls->pos = 0.0f;
        }
        ws_list_fade(w, wd, look);
        ws_list_place(w, wd);
    }
}

/**
 * @brief A stepping row's chevron as the kit draws it: its glyph's row from
 *        kui_glyph_row(), by name, at the one size it is drawn at.
 * @param right The one at the right end.
 * @return The image, as kui_text_glyph() takes it; NULL when the kit lacks it.
 */
static const void *ws_chevron_image(bool right)
{
    const char *name  = WSTAGE_CHEV_L;
    const void *image = NULL;

    if ( right )
    {
        name = WSTAGE_CHEV_R;
    }
    for ( uint32_t g = 0U; (NULL == image) && (g < KUI_GLYPH_COUNT); g++ )
    {
        if ( 0 == strcmp(name, kui_glyph_names[g].name) )
        {
            /* Its smallest size: a chevron is drawn at one. */
            const int32_t at = kode_look_icon_pick(kui_glyph_names[g].drawn, kui_glyph_sizes, KUI_GLYPH_SIZE_COUNT, 0);

            if ( 0 <= at )
            {
                /* cppcheck-suppress misra-c2012-11.5 ; kui_glyph_row() hands its array of image pointers as void */
                const void *const *const row = (const void *const *)kui_glyph_row(g);

                image = row[at];
            }
        }
    }
    return image;
}

/**
 * @brief Make a chevron of a stepping row show: the engine's shared copy of
 *        the kit's chevron, its middle KODE_LOOK_LIST_CHEVRON from its end
 *        and centred down in the row's ink.
 * @param w     The widget stage.
 * @param node  The chevron.
 * @param right The one at the right end.
 * @param look  How the list is drawn.
 * @param bw    The row's width, px.
 * @param bh    Its height.
 * @param rgb   The ink.
 */
static void ws_chevron(kode_wstage_t *w, uint32_t node, bool right, const kode_look_list_t *look, int32_t bw,
                       int32_t bh, uint32_t rgb)
{
    const void *const image  = ws_chevron_image(right);
    const uint8_t    *a8     = NULL;
    uint32_t          gw     = 0U;
    uint32_t          gh     = 0U;
    uint32_t          stride = 0U;
    kstage_mask_t     m;
    kode_status_t     st     = kui_text_glyph(image, &a8, &gw, &gh, &stride);

    if ( KODE_OK == st )
    {
        st = kode_stage_glyph(w->e, image, a8, gw, gh, stride, &m);
    }
    if ( KODE_OK == st )
    {
        const kstage_node_t *const k    = kstage_node_get(kode_stage_read(w->stage), node);
        const int32_t              half = (int32_t)gw / WSTAGE_HALVES;
        int32_t                    x    = look->chevron_at - half;

        if ( (NULL != k) && (k->mask.a8 != m.a8) )
        {
            (void)kode_stage_set_mask(w->stage, node, &m, 0, 0);
        }
        if ( right )
        {
            x = ((bw - (int32_t)gw) - look->chevron_at) + half;
        }
        ws_move(w, node, x, (bh / WSTAGE_HALVES) - ((int32_t)gh / WSTAGE_HALVES));
    }
    else
    {
        /* The engine said why once: the chevron stays empty. */
    }
    ws_node_dress(w, node, rgb, false);
}

/**
 * @brief Make a list drawn as one stepping row show its row, as
 *        kode_look_list_shown() picks it: the chosen one dark on yellow
 *        between dark chevrons; before any is chosen, its first row muted on
 *        a row's dark between muted chevrons; with no rows, nothing on the
 *        dark. The text is centred between two chevron spans at each side.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The list's place.
 * @param wd   Its nodes.
 * @param room Its box.
 * @param look How it is drawn.
 */
static void ws_list_step_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room,
                             const kode_look_list_t *look)
{
    const int32_t bw    = ws_control_w(room);
    const int32_t pad   = WSTAGE_STEP_INSETS * look->chevron_at;
    const int32_t inner = ws_one_or_more((bw - pad) - pad);
    bool          dim   = false;
    const int32_t shown = kode_look_list_shown(d->value[i], ws_list_count(d, i), &dim);
    int32_t       bh    = look->h;
    uint32_t      fill  = KODE_WSTAGE_RGB_ACTION;
    uint32_t      ink   = KODE_WSTAGE_RGB_ON_ACCENT;
    const char   *text  = "";

    if ( 0 < room->h )
    {
        bh = room->h;
    }
    if ( dim || (0 > shown) )
    {
        fill = KODE_WSTAGE_RGB_SURFACE;
        ink  = KODE_WSTAGE_RGB_TEXT_MUTED;
    }
    if ( 0 <= shown )
    {
        text = d->rows[i]->text[shown];
    }

    const wbox_t pill = { 0, 0, bw, bh };
    wjob_t       job  = { text, ws_text_len(text, KODE_SCREEN_TEXT_MAX), KUI_TEXT_FACE_NAME, inner, 0U,
                          KUI_TEXT_CENTRE, inner, false, 0, 0 };

    ws_rect_dress(w, wd->node[KODE_WSTAGE_PART_ROW], &pill, look->h / WSTAGE_HALVES, fill, true);
    ws_list_put(w, &wd->label[WSTAGE_LABEL_LINE], wd->node[KODE_WSTAGE_PART_INK], &job, pad, 0, bh,
                ink);
    ws_chevron(w, wd->node[KODE_WSTAGE_PART_BEFORE], false, look, bw, bh, ink);
    ws_chevron(w, wd->node[KODE_WSTAGE_PART_AFTER], true, look, bw, bh, ink);
    wd->h = bh;
}

/**
 * @brief Make a list show its rows as its mode draws it: alone or among few,
 *        rows that scroll; else one stepping row.
 * @param w    The widget stage.
 * @param d    The description.
 * @param i    The list's place.
 * @param wd   Its nodes.
 * @param room Its box.
 */
static void ws_list_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room)
{
    kode_look_list_t look;

    kode_look_list(wd->form.mode, w->body_h, &look);
    if ( look.stepper )
    {
        ws_list_step_say(w, d, i, wd, room, &look);
    }
    else
    {
        ws_list_scroll_say(w, d, i, wd, room, &look);
    }
}

/* ---- The controls' parts ---- */

/**
 * @brief A button's parts: its pill and its label.
 * @param f     Unused.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_button_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    (void)f;
    const uint32_t n = ws_part(0U, KODE_WSTAGE_PART_PILL, KSTAGE_NODE_RECT, parts, kinds);

    return ws_part(n, KODE_WSTAGE_PART_NAME, KSTAGE_NODE_LABEL, parts, kinds);
}

/**
 * @brief A switch's parts: in a row its pill, then its label, its toggle and its knob.
 * @param f     Its form.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_switch_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    kode_look_switch_t sw;
    uint32_t           n = 0U;

    kode_look_switch(f->mode, &sw);
    if ( sw.row )
    {
        n = ws_part(n, KODE_WSTAGE_PART_ROW, KSTAGE_NODE_RECT, parts, kinds);
    }
    n = ws_part(n, KODE_WSTAGE_PART_NAME, KSTAGE_NODE_LABEL, parts, kinds);
    n = ws_part(n, KODE_WSTAGE_PART_TRACK, KSTAGE_NODE_RECT, parts, kinds);
    return ws_part(n, KODE_WSTAGE_PART_KNOB, KSTAGE_NODE_CIRCLE, parts, kinds);
}

/**
 * @brief A slider's parts: in a row its pill, then its name, its number, its
 *        track, its fill and its knob.
 * @param f     Its form.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_slider_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    kode_look_slider_t look;
    uint32_t           n = 0U;

    kode_look_slider(f->mode, &look);
    if ( look.row )
    {
        n = ws_part(n, KODE_WSTAGE_PART_ROW, KSTAGE_NODE_RECT, parts, kinds);
    }
    n = ws_part(n, KODE_WSTAGE_PART_NAME, KSTAGE_NODE_LABEL, parts, kinds);
    n = ws_part(n, KODE_WSTAGE_PART_NUMBER, KSTAGE_NODE_LABEL, parts, kinds);
    n = ws_part(n, KODE_WSTAGE_PART_TRACK, KSTAGE_NODE_RECT, parts, kinds);
    n = ws_part(n, KODE_WSTAGE_PART_FILL, KSTAGE_NODE_RECT, parts, kinds);
    return ws_part(n, KODE_WSTAGE_PART_KNOB, KSTAGE_NODE_CIRCLE, parts, kinds);
}

/**
 * @brief A progress bar's parts: in a row its pill, then its name, its
 *        number, alone its unit, its bar and its fill.
 * @param f     Its form.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_progress_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    kode_look_progress_t pr;
    uint32_t             n = 0U;

    kode_look_progress(f->mode, &pr);
    if ( pr.row )
    {
        n = ws_part(n, KODE_WSTAGE_PART_ROW, KSTAGE_NODE_RECT, parts, kinds);
    }
    n = ws_part(n, KODE_WSTAGE_PART_NAME, KSTAGE_NODE_LABEL, parts, kinds);
    n = ws_part(n, KODE_WSTAGE_PART_NUMBER, KSTAGE_NODE_LABEL, parts, kinds);
    if ( KODE_LOOK_ONE == f->mode )
    {
        n = ws_part(n, KODE_WSTAGE_PART_UNIT, KSTAGE_NODE_LABEL, parts, kinds);
    }
    n = ws_part(n, KODE_WSTAGE_PART_TRACK, KSTAGE_NODE_RECT, parts, kinds);
    return ws_part(n, KODE_WSTAGE_PART_FILL, KSTAGE_NODE_RECT, parts, kinds);
}

/**
 * @brief A list's parts: one stepping row - its pill, its text and its two
 *        chevrons - or, scrolling, the group its rows move in; the rows, the
 *        fade and the bar are made by what it says, as many as it holds.
 * @param f     Its form.
 * @param parts Out: the parts.
 * @param kinds Out: their kinds.
 * @return How many.
 */
static uint32_t ws_list_parts(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds)
{
    kode_look_list_t look;
    uint32_t         n = 0U;

    kode_look_list(f->mode, 0, &look);
    if ( look.stepper )
    {
        n = ws_part(n, KODE_WSTAGE_PART_ROW, KSTAGE_NODE_RECT, parts, kinds);
        n = ws_part(n, KODE_WSTAGE_PART_INK, KSTAGE_NODE_LABEL, parts, kinds);
        n = ws_part(n, KODE_WSTAGE_PART_BEFORE, KSTAGE_NODE_LABEL, parts, kinds);
        n = ws_part(n, KODE_WSTAGE_PART_AFTER, KSTAGE_NODE_LABEL, parts, kinds);
    }
    else
    {
        n = ws_part(n, KODE_WSTAGE_PART_CONTENT, KSTAGE_NODE_GROUP, parts, kinds);
    }
    return n;
}

/** @brief One kind of widget this stage draws. */
typedef struct {
    uint8_t kind;   /**< KODE_WIDGET_KIND_*. */
    bool    pixels; /**< Drawn from a buffer: with none it has no nodes and no slot. */
    void (*form)(const kode_wdesc_t *d, uint32_t i, wform_t *f);                /**< Fills what its nodes depend on. */
    uint32_t (*parts)(const wform_t *f, uint32_t *parts, kstage_kind_t *kinds); /**< Its parts under its group. */
    /** @brief Says what it holds. */
    void (*say)(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, wwidget_t *wd, const wroom_t *room);
} wkind_t;

#define WSTAGE_KIND_COUNT 10U /**< Kinds this stage draws: the rows of ws_kind_of()'s table. */

/**
 * @brief A kind's row in the table of the kinds this stage draws, one row
 *        each: a kind more is a row and its three functions.
 * @param kind KODE_WIDGET_KIND_*.
 * @return Its row; NULL for a kind this stage draws none of.
 */
static const wkind_t *ws_kind_of(uint8_t kind)
{
    static const wkind_t WSTAGE_KINDS[WSTAGE_KIND_COUNT] = {
        { (uint8_t)KODE_WIDGET_KIND_TEXT, false, &ws_text_form, &ws_text_parts, &ws_text_say },
        { (uint8_t)KODE_WIDGET_KIND_VALUE, false, &ws_plain_form, &ws_value_parts, &ws_value_say },
        { (uint8_t)KODE_WIDGET_KIND_ICON, false, &ws_plain_form, &ws_icon_parts, &ws_icon_say },
        { (uint8_t)KODE_WIDGET_KIND_IMAGE, true, &ws_pixels_form, &ws_pixels_parts, &ws_pixels_say },
        { (uint8_t)KODE_WIDGET_KIND_CANVAS, true, &ws_pixels_form, &ws_pixels_parts, &ws_pixels_say },
        { (uint8_t)KODE_WIDGET_KIND_BUTTON, false, &ws_plain_form, &ws_button_parts, &ws_button_say },
        { (uint8_t)KODE_WIDGET_KIND_SWITCH, false, &ws_plain_form, &ws_switch_parts, &ws_switch_say },
        { (uint8_t)KODE_WIDGET_KIND_SLIDER, false, &ws_plain_form, &ws_slider_parts, &ws_slider_say },
        { (uint8_t)KODE_WIDGET_KIND_PROGRESS, false, &ws_plain_form, &ws_progress_parts, &ws_progress_say },
        { (uint8_t)KODE_WIDGET_KIND_LIST, false, &ws_plain_form, &ws_list_parts, &ws_list_say },
    };
    const wkind_t *k = NULL;

    for ( uint32_t r = 0U; (NULL == k) && (r < WSTAGE_KIND_COUNT); r++ )
    {
        if ( kind == WSTAGE_KINDS[r].kind )
        {
            k = &WSTAGE_KINDS[r];
        }
    }
    return k;
}

/**
 * @brief Whether widget @p i has nodes to show: a kind this stage draws,
 *        with its pixels when it is drawn from them.
 * @param d The description.
 * @param i The widget's place.
 * @return true when it does.
 */
static bool ws_widget_shows(const kode_wdesc_t *d, uint32_t i)
{
    const wkind_t *const k = ws_kind_of(d->kind[i]);

    return (NULL != k) && (!k->pixels || (NULL != d->buf[i]));
}

/**
 * @brief What widget @p i is drawn as in a mode.
 * @param d    The description.
 * @param i    The widget's place; ws_widget_shows() holds for it.
 * @param mode The screen's mode.
 * @param f    Out: its form.
 */
static void ws_form_of(const kode_wdesc_t *d, uint32_t i, kode_look_mode_t mode, wform_t *f)
{
    const wkind_t *const k = ws_kind_of(d->kind[i]);

    (void)memset(f, 0, sizeof(*f));
    f->kind   = d->kind[i];
    f->mode   = mode;
    f->shape  = KODE_LOOK_SENTENCE;
    f->placed = (0U != (d->flag[i] & KODE_LOOK_WIDGET_PLACED));
    if ( f->placed )
    {
        f->mode = KODE_LOOK_PLAIN;
    }
    if ( NULL != k )
    {
        k->form(d, i, f);
    }
}

/**
 * @brief Whether two forms are the same.
 * @param a One.
 * @param b The other.
 * @return true when nodes made for one draw the other.
 */
static bool ws_form_same(const wform_t *a, const wform_t *b)
{
    return (a->kind == b->kind) && (a->mode == b->mode) && (a->shape == b->shape) && (a->placed == b->placed)
           && (a->whole == b->whole);
}

/**
 * @brief Make a widget's nodes: its group, from the column or the root, and
 *        its kind's parts under it. With no room for all of them it has
 *        none, and that is said once.
 * @param w The widget stage.
 * @param i The widget's place.
 * @param f What it is drawn as; its kind has a row.
 */
static void ws_widget_make(kode_wstage_t *w, uint32_t i, const wform_t *f)
{
    wwidget_t *const     wd = &w->widget[i];
    const wkind_t *const k  = ws_kind_of(f->kind);
    uint32_t             parts[KODE_WSTAGE_PARTS];
    kstage_kind_t        kinds[KODE_WSTAGE_PARTS];
    uint32_t             n      = ws_part(0U, KODE_WSTAGE_PART_GROUP, KSTAGE_NODE_GROUP, parts, kinds);
    uint32_t             parent = w->content;
    kode_status_t        st     = KODE_OK;

    ws_widget_clear(wd);
    if ( NULL != k )
    {
        n += k->parts(f, &parts[n], &kinds[n]);
        if ( f->placed || f->whole )
        {
            parent = KSTAGE_NODE_NONE;
        }
        for ( uint32_t p = 0U; (p < n) && (KODE_OK == st); p++ )
        {
            uint32_t node = KSTAGE_NODE_NONE;

            st = ws_node_add(w, kinds[p], parent, i, parts[p], &node);
            if ( KODE_OK == st )
            {
                wd->node[parts[p]] = node;
                parent             = wd->node[KODE_WSTAGE_PART_GROUP];
            }
        }
        wd->made = true;
        wd->form = *f;
    }
    if ( KODE_OK != st )
    {
        if ( !w->nodes_told )
        {
            KLOG_W(TAG, "the widget stage has no room for widget %" PRIu32 "'s nodes (%" PRIu32 " held): it is left out",
                   i, kstage_count(kode_stage_read(w->stage)));
            w->nodes_told = true;
        }
        ws_widget_drop(w, wd);
    }
}

/**
 * @brief The box widget @p i is laid in: the column's width; placed, the
 *        size it was given when it was given both sides, else its own; of
 *        the glass's size, its own.
 * @param d    The description.
 * @param i    The widget's place.
 * @param f    Its form.
 * @param room Out: its box.
 */
static void ws_room_of(const kode_wdesc_t *d, uint32_t i, const wform_t *f, wroom_t *room)
{
    room->w = (int32_t)KODE_LOOK_BODY_W;
    room->h = 0;
    if ( f->placed || f->whole )
    {
        room->w = 0;
        if ( f->placed && (0 < d->size_w[i]) && (0 < d->size_h[i]) )
        {
            room->w = d->size_w[i];
            room->h = d->size_h[i];
        }
    }
}

/**
 * @brief Make a widget say what it holds, its height noted for the column.
 * @param w The widget stage.
 * @param d The description.
 * @param i The widget's place; its nodes are made.
 */
static void ws_widget_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i)
{
    wwidget_t *const     wd = &w->widget[i];
    const wkind_t *const k  = ws_kind_of(wd->form.kind);
    wroom_t              room;

    ws_room_of(d, i, &wd->form, &room);
    if ( NULL != k )
    {
        k->say(w, d, i, wd, &room);
    }
}

/* ---- The title and the column ---- */

/**
 * @brief Make the title say the screen's: one line in the name face, yellow,
 *        centred in KODE_LOOK_TITLE_W at KODE_LOOK_TITLE_Y and cut with dots;
 *        a screen with none has no title nodes.
 * @param w The widget stage.
 * @param d The description.
 */
static void ws_title_say(kode_wstage_t *w, const kode_wdesc_t *d)
{
    wwidget_t *const t = &w->title;

    if ( '\0' == d->title[0] )
    {
        ws_widget_drop(w, t);
    }
    else
    {
        if ( !t->made )
        {
            uint32_t      group = KSTAGE_NODE_NONE;
            uint32_t      ink   = KSTAGE_NODE_NONE;
            kode_status_t st    = ws_node_add(w, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE, WSTAGE_BYTE_NONE,
                                           KODE_WSTAGE_PART_GROUP, &group);

            if ( KODE_OK == st )
            {
                t->made                          = true;
                t->node[KODE_WSTAGE_PART_GROUP] = group;
                st = ws_node_add(w, KSTAGE_NODE_LABEL, group, WSTAGE_BYTE_NONE, KODE_WSTAGE_PART_INK, &ink);
                t->node[KODE_WSTAGE_PART_INK] = ink;
            }
            if ( KODE_OK != st )
            {
                ws_widget_drop(w, t);
            }
        }
        if ( t->made )
        {
            const wjob_t job = { d->title, ws_text_len(d->title, KODE_SCREEN_TEXT_MAX), KUI_TEXT_FACE_NAME, (int32_t)KODE_LOOK_TITLE_W,
                                 WSTAGE_TITLE_LINES, KUI_TEXT_CENTRE, (int32_t)KODE_LOOK_TITLE_W, false, 0, 0 };

            ws_move(w, t->node[KODE_WSTAGE_PART_GROUP], WSTAGE_TITLE_X, (int32_t)KODE_LOOK_TITLE_Y);
            ws_label_say(w, &t->label[WSTAGE_LABEL_LINE], t->node[KODE_WSTAGE_PART_INK], KSTAGE_NODE_NONE, &job);
            ws_node_dress(w, t->node[KODE_WSTAGE_PART_INK], KODE_WSTAGE_RGB_ACTION, false);
        }
    }
}

/**
 * @brief Stand a widget that hangs from the root, one way for every kind:
 *        at its place, or a canvas of the glass's size at (0, 0); given a
 *        size, its group is that box and cuts what it holds to it; each of
 *        its nodes on its layer.
 * @param w     The widget stage.
 * @param d     The description.
 * @param i     The widget's place.
 * @param layer Its layer.
 */
static void ws_root_stand(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, int32_t layer)
{
    const wwidget_t *const wd    = &w->widget[i];
    const uint32_t         group = wd->node[KODE_WSTAGE_PART_GROUP];
    wroom_t                room;

    w->stood[i] = layer;
    ws_room_of(d, i, &wd->form, &room);
    if ( wd->form.whole )
    {
        ws_move(w, group, 0, 0);
    }
    else
    {
        ws_move(w, group, d->place_x[i], d->place_y[i]);
    }
    if ( 0 < room.h )
    {
        (void)kode_stage_set_shape(w->stage, group, (float)room.w, (float)room.h);
    }
    (void)kode_stage_set_clip(w->stage, group, 0 < room.h);
    for ( uint32_t p = 0U; p < KODE_WSTAGE_PARTS; p++ )
    {
        if ( KSTAGE_NODE_NONE != wd->node[p] )
        {
            (void)kode_stage_set_layer(w->stage, wd->node[p], layer);
        }
    }
}

/**
 * @brief Stack the column's widgets and stand the others over it.
 *
 * The widgets that are seen, in kode_look_order()'s order: one that hangs
 * from the root goes over the column, in front of the ones before it; the
 * rest are stacked by kode_look_column(). The column keeps how far it is
 * scrolled; @p hold holds that within its overflow, which a build does and a
 * property said does not, so a pull past an end stays where the finger has
 * it.
 *
 * @param w    The widget stage.
 * @param d    The description.
 * @param hold Hold the scroll within the overflow.
 */
static void ws_column_lay(kode_wstage_t *w, const kode_wdesc_t *d, bool hold)
{
    uint8_t            order[KODE_WIDGETS_MAX];
    uint8_t            stacked[KODE_WIDGETS_MAX];
    int32_t            hs[KODE_WIDGETS_MAX];
    kode_look_column_t places;
    uint32_t           count = d->count;
    uint32_t           m     = 0U;

    w->column_owed = false;
    (void)memset(order, 0, sizeof(order));
    (void)memset(stacked, 0, sizeof(stacked));
    (void)memset(hs, 0, sizeof(hs));
    if ( KODE_WIDGETS_MAX < count )
    {
        count = KODE_WIDGETS_MAX;
    }

    const uint32_t n = kode_look_order(d->layer, d->flag, count, order);

    for ( uint32_t k = 0U; k < n; k++ )
    {
        const wwidget_t *const wd = &w->widget[order[k]];

        if ( !wd->made )
        {
            /* a kind this stage draws none of, a picture with no pixels, or one left out: no room */
        }
        else if ( wd->form.placed || wd->form.whole )
        {
            ws_root_stand(w, d, order[k], WSTAGE_LAYER_ROOT + (int32_t)k);
        }
        else
        {
            hs[m]      = wd->h;
            stacked[m] = order[k];
            m++;
        }
    }
    kode_look_column(w->mode, w->top, w->body_h, hs, m, &places);
    for ( uint32_t j = 0U; j < m; j++ )
    {
        ws_move(w, w->widget[stacked[j]].node[KODE_WSTAGE_PART_GROUP], w->pad, places.y[j] - w->top);
    }
    w->over = 0;
    if ( 0U < m )
    {
        /* From the body's top to the lowest drawn point: the last widget's foot, a stacked slider's knob below it. */
        const int32_t low = (places.y[m - 1U] - w->top) + hs[m - 1U] + ws_knob_foot(w, stacked[m - 1U]);

        if ( low > w->body_h )
        {
            w->over = low - w->body_h;
        }
    }
    if ( hold && (w->pos > (float)w->over) )
    {
        w->pos = (float)w->over;
    }
    if ( hold && (w->pos < 0.0f) )
    {
        w->pos = 0.0f;
    }
    (void)kode_stage_set_pos(w->stage, w->content, 0.0f, -w->pos);
}

/**
 * @brief Keep widget @p i's nodes in step with what it is: removed, hidden,
 *        or seen and made for its form, saying what it holds.
 * @param w The widget stage.
 * @param d The description.
 * @param i The widget's place.
 */
static void ws_widget_keep(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i)
{
    wwidget_t *const wd    = &w->widget[i];
    bool             shows = false;
    const bool       off   = (i >= d->count) || (0U != (d->flag[i] & (KODE_LOOK_WIDGET_HIDDEN | KODE_LOOK_WIDGET_GONE)));

    if ( off && !wd->off )
    {
        wd->hides++;
    }
    wd->off = off;
    if ( (i < d->count) && (0U == (d->flag[i] & KODE_LOOK_WIDGET_GONE)) )
    {
        shows = ws_widget_shows(d, i);
    }
    if ( !shows )
    {
        ws_widget_drop(w, wd);
    }
    else if ( 0U != (d->flag[i] & KODE_LOOK_WIDGET_HIDDEN) )
    {
        if ( wd->made )
        {
            (void)kode_stage_set_visible(w->stage, wd->node[KODE_WSTAGE_PART_GROUP], false);
        }
    }
    else
    {
        wform_t f;

        ws_form_of(d, i, w->mode, &f);
        if ( wd->made && !ws_form_same(&wd->form, &f) )
        {
            ws_widget_drop(w, wd);
        }
        if ( !wd->made )
        {
            ws_widget_make(w, i, &f);
        }
        if ( wd->made )
        {
            (void)kode_stage_set_visible(w->stage, wd->node[KODE_WSTAGE_PART_GROUP], true);
            ws_widget_say(w, d, i);
        }
    }
}

/* ---- The calls ---- */

kode_wstage_t *kode_wstage_hold(kode_stages_t *e)
{
    kode_wstage_t *w = NULL;

    if ( NULL != e )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a widget stage */
        w = (kode_wstage_t *)khal_alloc_psram(WSTAGE_ALIGN, sizeof(kode_wstage_t));
    }
    if ( NULL != w )
    {
        (void)memset(w, 0, sizeof(*w));
        (void)memset(w->widget_of, (int32_t)WSTAGE_BYTE_NONE, sizeof(w->widget_of));
        (void)memset(w->part_of, (int32_t)WSTAGE_BYTE_NONE, sizeof(w->part_of));
        ws_widget_clear(&w->title);
        for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
        {
            ws_widget_clear(&w->widget[i]);
        }
        w->e = e;
    }
    return w;
}

/**
 * @brief Make a held widget stage's stage and its column, once.
 * @param w The widget stage.
 * @return KODE_OK, also when it is made already; KODE_NO_RESOURCES when the
 *         engine has no room or PSRAM refuses: no stage is kept.
 */
static kode_status_t ws_start(kode_wstage_t *w)
{
    kode_status_t st = KODE_OK;

    if ( NULL == w->stage )
    {
        st       = KODE_NO_RESOURCES;
        w->stage = kode_stage_make(w->e, KODE_CANVAS_WIDTH_MAX, KODE_CANVAS_HEIGHT_MAX);
        if ( NULL != w->stage )
        {
            st = ws_node_add(w, KSTAGE_NODE_GROUP, KSTAGE_NODE_NONE, KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_GROUP,
                             &w->clip);
        }
        if ( KODE_OK == st )
        {
            st = ws_node_add(w, KSTAGE_NODE_GROUP, w->clip, KODE_WSTAGE_COLUMN, KODE_WSTAGE_PART_CONTENT, &w->content);
        }
        if ( KODE_OK == st )
        {
            st = kode_stage_set_clip(w->stage, w->clip, true);
        }
        if ( KODE_OK != st )
        {
            kode_stage_free(w->stage);
            w->stage = NULL;
            (void)memset(w->widget_of, (int32_t)WSTAGE_BYTE_NONE, sizeof(w->widget_of));
            (void)memset(w->part_of, (int32_t)WSTAGE_BYTE_NONE, sizeof(w->part_of));
        }
    }
    return st;
}

kode_wstage_t *kode_wstage_create(kode_stages_t *e)
{
    kode_wstage_t *w = kode_wstage_hold(e);

    if ( NULL != w )
    {
        if ( KODE_OK != ws_start(w) )
        {
            khal_free(w);
            w = NULL;
        }
    }
    return w;
}

uint32_t kode_wstage_bytes(void)
{
    return (uint32_t)sizeof(kode_wstage_t);
}

void kode_wstage_free(kode_wstage_t *w)
{
    if ( NULL != w )
    {
        /* Between two frames: no frame names a mask freed here. */
        kode_stage_free(w->stage);
        ws_widget_release(&w->title);
        for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
        {
            ws_widget_release(&w->widget[i]);
        }
        khal_free(w);
    }
}

kode_stage_t *kode_wstage_stage(kode_wstage_t *w)
{
    kode_stage_t *s = NULL;

    if ( NULL != w )
    {
        s = w->stage;
    }
    return s;
}

void kode_wstage_canvases(kode_wstage_t *w, kode_wdesc_t *d)
{
    if ( (NULL != w) && (NULL != w->stage) && (NULL != d) )
    {
        for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
        {
            const wwidget_t *const wd = &w->widget[i];

            if ( wd->made && (NULL != d->buf[i]) && (wd->buf == d->buf[i]) )
            {
                if ( kode_canvasbuf_take_dirty(d->buf[i]) )
                {
                    (void)kode_stage_redraw(w->stage, wd->node[KODE_WSTAGE_PART_PIXELS]);
                }
            }
        }
    }
}

kode_status_t kode_wstage_build(kode_wstage_t *w, const kode_wdesc_t *d)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != w) && (NULL != d) )
    {
        st = ws_start(w);
    }
    if ( KODE_OK == st )
    {
        kode_look_body_t across;

        w->mode   = d->mode;
        w->top    = KUI_SCREEN_TOP;
        w->body_h = (int32_t)KODE_CANVAS_BODY_H_BARE;
        if ( '\0' != d->title[0] )
        {
            w->top    = (int32_t)KODE_LOOK_BODY_Y;
            w->body_h = (int32_t)KODE_LOOK_BODY_H;
        }
        kode_look_body(w->mode, &across);
        w->pad = across.pad;
        (void)kode_stage_set_pos(w->stage, w->clip, (float)across.x, (float)w->top);
        (void)kode_stage_set_shape(w->stage, w->clip, (float)across.w, (float)w->body_h);
        ws_title_say(w, d);
        for ( uint32_t i = 0U; i < KODE_WIDGETS_MAX; i++ )
        {
            ws_widget_keep(w, d, i);
        }
        ws_column_lay(w, d, true);
        st = KODE_OK;
    }
    return st;
}

kode_status_t kode_wstage_say(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != w) && (NULL != d) && (KODE_WIDGETS_MAX > i) )
    {
        const bool live = (i < d->count) && (0U == (d->flag[i] & (KODE_LOOK_WIDGET_HIDDEN | KODE_LOOK_WIDGET_GONE)));

        st = KODE_OK;
        if ( live && w->widget[i].made )
        {
            wform_t f;

            ws_form_of(d, i, w->mode, &f);
            if ( ws_form_same(&w->widget[i].form, &f) )
            {
                const wwidget_t *const wd = &w->widget[i];
                const int32_t          h  = wd->h;

                ws_widget_say(w, d, i);
                if ( wd->form.placed || wd->form.whole )
                {
                    /* Over the column: its own place and layer, the others untouched. */
                    ws_root_stand(w, d, i, w->stood[i]);
                }
                else if ( h != wd->h )
                {
                    w->column_owed = true;
                }
                else
                {
                    /* Its height and place as they were: the column stands as it is. */
                }
            }
            else
            {
                st = kode_wstage_build(w, d);
            }
        }
    }
    return st;
}

void kode_wstage_settle(kode_wstage_t *w, const kode_wdesc_t *d)
{
    if ( (NULL != w) && (NULL != d) && w->column_owed )
    {
        ws_column_lay(w, d, false);
    }
}

uint32_t kode_wstage_widget_of(const kode_wstage_t *w, uint32_t node, uint32_t *part)
{
    uint32_t found = KODE_WSTAGE_NONE;

    if ( NULL != w )
    {
        const uint32_t at = ws_place_of(w, node);

        if ( (KSTAGE_NODES_MAX > at) && ((uint8_t)WSTAGE_BYTE_NONE != w->widget_of[at]) )
        {
            found = w->widget_of[at];
            if ( NULL != part )
            {
                *part = w->part_of[at];
            }
        }
    }
    return found;
}

uint32_t kode_wstage_hides(const kode_wstage_t *w, uint32_t i)
{
    uint32_t n = 0U;

    if ( (NULL != w) && (i < KODE_WIDGETS_MAX) )
    {
        n = w->widget[i].hides;
    }
    return n;
}

uint32_t kode_wstage_part_node(const kode_wstage_t *w, uint32_t i, uint32_t part)
{
    uint32_t node = KSTAGE_NODE_NONE;

    if ( (NULL == w) || (KODE_WSTAGE_PARTS <= part) )
    {
        /* no such part */
    }
    else if ( KODE_WSTAGE_COLUMN == i )
    {
        if ( KODE_WSTAGE_PART_GROUP == part )
        {
            node = w->clip;
        }
        else if ( KODE_WSTAGE_PART_CONTENT == part )
        {
            node = w->content;
        }
        else
        {
            /* the column has its two groups alone */
        }
    }
    else if ( (i < KODE_WIDGETS_MAX) && w->widget[i].made )
    {
        node = w->widget[i].node[part];
    }
    else
    {
        /* no widget there */
    }
    return node;
}

float kode_wstage_scroll_max(const kode_wstage_t *w, uint32_t i)
{
    float over = 0.0f;

    if ( (NULL != w) && (KODE_WSTAGE_COLUMN == i) )
    {
        over = (float)w->over;
    }
    else if ( (NULL != w) && (KODE_WIDGETS_MAX > i) && (NULL != w->widget[i].list) )
    {
        over = (float)w->widget[i].list->over;
    }
    else
    {
        /* no content that scrolls */
    }
    return over;
}

void kode_wstage_scroll_to(kode_wstage_t *w, uint32_t i, float pos)
{
    if ( (NULL != w) && (KODE_WSTAGE_COLUMN == i) )
    {
        if ( KODE_OK == kode_stage_set_pos(w->stage, w->content, 0.0f, -pos) )
        {
            w->pos = pos;
        }
    }
    else if ( (NULL != w) && (KODE_WIDGETS_MAX > i) && (NULL != w->widget[i].list) && isfinite(pos) )
    {
        w->widget[i].list->pos = pos;
        ws_list_place(w, &w->widget[i]);
    }
    else
    {
        /* no content that scrolls */
    }
}

void kode_wstage_press_look(kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, bool down)
{
    if ( (NULL != w) && (NULL != d) && (KODE_WIDGETS_MAX > i) )
    {
        wwidget_t *const wd = &w->widget[i];

        if ( (i < d->count) && ((uint8_t)KODE_WIDGET_KIND_BUTTON == d->kind[i]) )
        {
            /* Kept also with no nodes: a remake refused now makes it grey at the next. */
            wd->down = down;
        }
        if ( wd->made && ((uint8_t)KODE_WIDGET_KIND_BUTTON == wd->form.kind) )
        {
            (void)kode_stage_set_rgb(w->stage, wd->node[KODE_WSTAGE_PART_PILL], ws_button_rgb(d, i, down));
        }
    }
}

int32_t kode_wstage_slider_value(const kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, int32_t x)
{
    int32_t v = 0;

    if ( (NULL != d) && (KODE_WIDGETS_MAX > i) )
    {
        v = d->value[i];
    }
    if ( (NULL != w) && (NULL != d) && (KODE_WIDGETS_MAX > i) && w->widget[i].made
         && ((uint8_t)KODE_WIDGET_KIND_SLIDER == w->widget[i].form.kind) && (d->lo[i] < d->hi[i]) )
    {
        kstage_box_t box = { 0.0f, 0.0f, 0.0f, 0.0f };

        const kode_status_t st =
            kstage_node_box(kode_stage_read(w->stage), w->widget[i].node[KODE_WSTAGE_PART_TRACK], &box);
        /* The track's edges in whole pixels, as the drawn item lands them. */
        const int64_t left   = (int64_t)ceilf(box.x - WSTAGE_PX_HALF);
        const int64_t across = (int64_t)floorf(box.w + WSTAGE_PX_HALF);

        if ( (KODE_OK == st) && ((int64_t)WSTAGE_READ_W_MIN <= across) )
        {
            /* A point read from the track's left edge, rounded to the nearest step. */
            const int64_t range = (int64_t)d->hi[i] - (int64_t)d->lo[i];
            int64_t       along = (int64_t)x - left;

            if ( 0 > along )
            {
                along = 0;
            }
            if ( across < along )
            {
                along = across;
            }

            const int64_t got = (((along * range) + (across / (int64_t)WSTAGE_HALVES)) / across) + (int64_t)d->lo[i];

            v = (int32_t)got;
        }
    }
    return v;
}

int32_t kode_wstage_row_at(const kode_wstage_t *w, const kode_wdesc_t *d, uint32_t i, int32_t gy)
{
    int32_t row = -1;

    if ( (NULL != w) && (NULL != d) && (KODE_WIDGETS_MAX > i) && (NULL != w->widget[i].list) )
    {
        const wwidget_t *const wd    = &w->widget[i];
        const wlist_t *const   ls    = wd->list;
        const int32_t          pitch = ls->row_h + ls->gap;
        uint32_t               count = ws_list_count(d, i);
        kstage_box_t           box   = { 0.0f, 0.0f, 0.0f, 0.0f };

        if ( count > ls->rows )
        {
            count = ls->rows;
        }

        const kode_status_t st = kstage_node_box(kode_stage_read(w->stage), wd->node[KODE_WSTAGE_PART_GROUP], &box);

        if ( (0 < pitch) && (KODE_OK == st) )
        {
            const float local = (float)gy - box.y;
            const float along = local + ls->pos;

            /* Inside the view, and on the rows: past the last one's foot is no row. */
            if ( (0.0f <= local) && (local < (float)ls->h) && (0.0f <= along) && (along < ((float)count * (float)pitch)) )
            {
                const int32_t at = (int32_t)floorf(along);

                if ( (at % pitch) < ls->row_h )
                {
                    row = at / pitch;
                }
            }
        }
    }
    return row;
}

bool kode_wstage_list_scrolls(const kode_wdesc_t *d, uint32_t i)
{
    bool scrolls = false;

    if ( (NULL != d) && (KODE_WIDGETS_MAX > i) && (i < d->count) && ((uint8_t)KODE_WIDGET_KIND_LIST == d->kind[i]) )
    {
        wform_t          f;
        kode_look_list_t look;

        /* The form decides, as it does for the nodes: a placed list is drawn in PLAIN. */
        ws_form_of(d, i, d->mode, &f);
        kode_look_list(f.mode, 0, &look);
        scrolls = !look.stepper;
    }
    return scrolls;
}
