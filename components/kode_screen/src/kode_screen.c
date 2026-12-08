/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_screen.c
 * @brief The kept screens on the standard layer's Active Object: kscreen, LVGL and the pages they lay.
 */
#include "kode_screen_priv.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kode.h"
#include "kdrv_compose.h"
#include "kdrv_compose_frame.h"
#include "kode_look.h"
#include "kode_log.h"
#include "kode_stage.h"
#include "kode_stage_screen.h"
#include "kode_screen_stage.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kqp.h"
#include "kbsp_board.h"
#include "kscreen.h"
#include "kui.h"
#include "kui_gesture.h"

#define TAG "kode.screen"

#if !LV_USE_SNAPSHOT
#error "kode_screen draws the widgets over a stage with lv_snapshot: set CONFIG_LV_USE_SNAPSHOT"
#endif

#if !LV_USE_CANVAS
#error "kode_screen draws canvases with lv_canvas: set CONFIG_LV_USE_CANVAS"
#endif

_Static_assert((uint32_t)LV_DRAW_BUF_STRIDE_ALIGN <= KODE_CANVAS_PIXEL_BYTES,
               "an lv_canvas stride must be the canvas's width in pixels times two");
_Static_assert((KODE_CANVAS_ALIGN % (uint32_t)LV_DRAW_BUF_ALIGN) == 0U,
               "a canvas's pixels are aligned as LVGL asks of a draw buffer");
_Static_assert((KODE_CANVAS_WIDTH_MAX == KBSP_LCD_H_RES) && (KODE_CANVAS_HEIGHT_MAX == KBSP_LCD_V_RES),
               "the biggest canvas is the glass");
_Static_assert((KODE_CANVAS_BODY_W + (2U * (uint32_t)KUI_SCREEN_SIDE)) == KBSP_LCD_H_RES,
               "the body stands KUI_SCREEN_SIDE from each side of the glass");
_Static_assert(KODE_CANVAS_BODY_H_BARE == (KBSP_LCD_V_RES - (uint32_t)KUI_SCREEN_TOP - (uint32_t)KUI_SCREEN_BOTTOM),
               "a canvas fits the body of a screen with no header");
_Static_assert(KODE_SCREEN_GAP_H == (uint32_t)KUI_SPACE_LG, "the body's widgets are KUI_SPACE_LG apart");
_Static_assert(((uint32_t)KODE_LOOK_BODY_W == KODE_CANVAS_BODY_W) && (KODE_LOOK_BODY_X == KUI_SCREEN_SIDE),
               "the look's body is the screen's");
_Static_assert(KUI_GLYPH_SIZE_COUNT <= 8U, "an icon's glyph sizes are a bit each of one byte");
_Static_assert(((uint32_t)KODE_LOOK_WIDGET_NAME_GAP == KODE_LOOK_NAME_GAP)
               && ((uint32_t)KODE_LOOK_WIDGET_ROW_SIDE == KODE_LOOK_ROW_PAD_H),
               "a ranged widget's name stands as a value's and a row's do");
_Static_assert(KODE_LOOK_ROW_GAP == (uint32_t)KUI_SPACE_MD, "rows are KUI_SPACE_MD apart");
_Static_assert(KODE_LOOK_BODY_H == (KBSP_LCD_V_RES - KODE_LOOK_BODY_Y - (uint32_t)KUI_SCREEN_BOTTOM),
               "under a title the body runs down to KUI_SCREEN_BOTTOM");
_Static_assert(KODE_LOOK_BODY_H >= KODE_CANVAS_BODY_H_TITLE, "a canvas fits the body of a screen with a title");

/** @brief Alignment of the glass's state and of each kept screen in PSRAM. */
#define SCREEN_ALLOC_ALIGN 16U

/** @brief The look's one colour: a title, a number in a text, a unit. */
#define LOOK_ACCENT lv_color_hex(KUI_PALETTE_BOLD_YELLOW)

/** @brief The parts the room left over a column is split in: above its widgets and below. */
#define LOOK_HALVES ((int32_t)2)

/** @brief Bytes of a text with its numbers marked: every other character a number of its own. */
#define LOOK_MARKED_MAX (KODE_SCREEN_TEXT_MAX + ((KODE_SCREEN_TEXT_MAX / 2U) * KODE_LOOK_MARK_BYTES))

/** @brief The top two bits of a UTF-8 continuation byte. */
#define UTF8_CONT_MASK 0xC0U

/** @brief Their value in a continuation byte. */
#define UTF8_CONT_BITS 0x80U

/** @brief What a widget is. */
#define WIDGET_TEXT   0U  /**< A line of text. */
#define WIDGET_VALUE  1U  /**< A value.        */
#define WIDGET_BUTTON 2U  /**< A button.       */
#define WIDGET_CANVAS 3U  /**< A canvas.       */
#define WIDGET_IMAGE  4U  /**< An image.       */
#define WIDGET_SWITCH 5U  /**< A switch.       */
#define WIDGET_SLIDER 6U  /**< A slider.       */
#define WIDGET_PROGRESS 7U  /**< A progress bar. */
#define WIDGET_LIST   8U  /**< A list.         */
#define WIDGET_ICON   9U  /**< An icon.        */


/** @brief A step back or forward along a list's rows. */
#define LIST_STEP_BACK (-1)
#define LIST_STEP_ON   1

/** @brief A progress bar's unit. */
#define PROGRESS_UNIT "%"

/** @brief Bytes of a progress bar's per cent in words: "100 %" and the NUL, with room. */
#define PROGRESS_WORDS_BYTES 8U

/** @brief Bytes of a slider's number in words: an int32_t's sign and digits, and the NUL. */
#define SLIDER_NUMBER_BYTES 12U

_Static_assert(KODE_LOOK_LEVEL_TRACK == KUI_LEVEL_H, "a slider among few and in a row is the kit's level");
_Static_assert(KODE_LOOK_LEVEL_KNOB_PAD == KUI_LEVEL_KNOB_PAD, "a slider among few and in a row is the kit's level");

/** @brief A widget's colour while it keeps the kit's: no 0xRRGGBB reaches it. */
#define WIDGET_COLOR_KIT UINT32_MAX

/** @brief A button's fill at least this light (lv_color_luminance(), 0 to 255) takes dark letters. */
#define WIDGET_FILL_LIGHT 128U

/** @brief UTF-8: the lead byte's marker bits and masks, per length, and a continuation's. */
#define UTF8_LEAD2_MARK 0xC0U
#define UTF8_LEAD2_MASK 0xE0U
#define UTF8_LEAD2_DATA 0x1FU
#define UTF8_LEAD3_MARK 0xE0U
#define UTF8_LEAD3_MASK 0xF0U
#define UTF8_LEAD3_DATA 0x0FU
#define UTF8_LEAD4_MARK 0xF0U
#define UTF8_LEAD4_MASK 0xF8U
#define UTF8_LEAD4_DATA 0x07U
#define UTF8_ASCII_MAX  0x80U
#define UTF8_DATA_BITS  6U
#define UTF8_DATA_MASK  0x3FU

/** @brief What a byte that starts no character reads as: the replacement character. */
#define UTF8_BAD 0xFFFDU

/** @brief The highest code point searched for the body font's biggest glyph; the font holds nothing above. */
#define GLYPH_SCAN_MAX 0xFFU

/** @brief Alignment of the glyph coverage block. */
#define COVER_ALIGN 16U

/** @brief Bits in a byte. */
#define COVER_BYTE_BITS 8U

/** @brief The largest value of a coverage byte. */
#define COVER_FULL 255U

/** @brief The new-line that ends a line of text. */
#define TEXT_NEWLINE '\n'

/** @brief The space that parts two words. */
#define TEXT_SPACE ' '

#define COMPASS_TITLE "Compass"  /**< The title of the calibration's sheet. */
#define COMPASS_UNIT  "%"        /**< The unit under its progress.          */

/** @brief Bytes of the progress in words: a uint32_t's digits and the NUL. */
#define COMPASS_PCT_BYTES 11U

/** @brief One QP tick, us: a frame's wait in the timer's terms. */
#define FRAME_US_PER_TICK (1000000U / KQP_TICKS_PER_SEC)

/** @brief The most ticks the frame's one-shot is armed for: one refresh, rounded up. */
#define FRAME_TICKS_MAX ((KBSP_LCD_FRAME_US + FRAME_US_PER_TICK - 1U) / FRAME_US_PER_TICK)

/** @brief One button's press, from the landing to the release. */
typedef struct {
    uint32_t      slot;     /**< The kept screen the button is on.          */
    uint32_t      place;    /**< The button's place on the screen.            */
    kui_gesture_t gesture;  /**< Whether the press was a tap.               */
} press_t;

/** @brief A list's rows, as the requests gave them; from khal_alloc_psram() when the list is kept. */
typedef struct {
    uint32_t count;                                       /**< Rows kept.                  */
    char     text[KODE_LIST_ROWS_MAX][KODE_SCREEN_TEXT_MAX]; /**< Each row's text.          */
} list_rows_t;

/** @brief The calibration's page, over the app's screen. */
typedef struct {
    char      line[KODE_SCREEN_TEXT_MAX];  /**< What it says; "" for no page.  */
    uint32_t  pct;                         /**< The progress, per cent.        */
    lv_obj_t *root;                        /**< The page; NULL while down.     */
    lv_obj_t *body;                        /**< Its column.                    */
    lv_obj_t *ask;                         /**< The label of what it says.     */
    lv_obj_t *num;                         /**< The label of the progress.     */
    lv_obj_t *unit;                        /**< The label of its unit.         */
} compass_t;

/** @brief One kept screen, as the requests describe it and as LVGL holds it. */
typedef struct {
    uint32_t  slot;                                          /**< Where it is kept.             */
    uint32_t  gen;                                           /**< The screen's generation.       */
    char      title[KODE_SCREEN_TEXT_MAX];                   /**< "" for no header.            */
    uint32_t  count;                                         /**< Widgets on the screen.          */
    uint8_t   kind[KODE_WIDGETS_MAX];                         /**< WIDGET_* of each.             */
    char      text[KODE_WIDGETS_MAX][KODE_SCREEN_TEXT_MAX];   /**< Each widget's text: a line, a number or a label. */
    char      unit[KODE_WIDGETS_MAX][KODE_VALUE_UNIT_MAX];    /**< A value's unit.              */
    uint32_t  color[KODE_WIDGETS_MAX];                        /**< Each widget's colour, 0xRRGGBB, or WIDGET_COLOR_KIT. */
    uint8_t   flag[KODE_WIDGETS_MAX];                         /**< KODE_LOOK_WIDGET_* of each: hidden, removed, pixels. */
    int32_t   layer[KODE_WIDGETS_MAX];                        /**< Each widget's layer; higher is in front. */
    int32_t   place_x[KODE_WIDGETS_MAX];                      /**< A placed widget's left edge, glass pixels. */
    int32_t   place_y[KODE_WIDGETS_MAX];                      /**< A placed widget's top edge, glass pixels.  */
    int32_t   size_w[KODE_WIDGETS_MAX];                       /**< A placed widget's width; 0 for the room its content needs. */
    int32_t   size_h[KODE_WIDGETS_MAX];                       /**< A placed widget's height; 0 likewise.      */
    int32_t   value[KODE_WIDGETS_MAX];                        /**< A switch's 0 or 1, a slider's number, a list's chosen row or -1; 0 for a widget with no value. */
    int32_t   lo[KODE_WIDGETS_MAX];                           /**< A slider's or a progress bar's lowest value.  */
    int32_t   hi[KODE_WIDGETS_MAX];                           /**< A slider's or a progress bar's highest value. */
    list_rows_t *rows[KODE_WIDGETS_MAX];                      /**< A list's rows; NULL for any other widget. */
    const lv_image_dsc_t *const *icon[KODE_WIDGETS_MAX];      /**< An icon's glyph, one image per kui_glyph_sizes,
                                                               *   the kit's rodata; NULL for any other widget. */
    press_t   press[KODE_WIDGETS_MAX];                     /**< Each button's press.         */
    kode_canvasbuf_t *buf[KODE_WIDGETS_MAX];                  /**< A canvas's or an image's pixels, from its request until its screen is left. */
    uint32_t  bg_color;                                      /**< The background colour, 0xRRGGBB; meaningful when bg_color_set. */
    bool      bg_color_set;                                  /**< A colour was set; else the kit's black shows.   */
    lv_obj_t *bg_obj;                                        /**< The picture's lv_canvas, behind the page, over
                                                               *   the stage's background texture; NULL for none. */
    kode_look_mode_t  mode;                                  /**< How big the widgets on the glass are drawn. */
    kode_look_shape_t shape;                                 /**< What the text alone on the glass was read as. */
    lv_obj_t *scr;                                           /**< Its LVGL screen; NULL until it is first shown. */
    lv_obj_t *root;                                          /**< The page; NULL until built.  */
    lv_obj_t *body;                                          /**< The column of widgets.        */
    lv_obj_t *name;                                          /**< The name over a text read as a number; NULL for none. */
    lv_obj_t *widget[KODE_WIDGETS_MAX];                        /**< The label a change sets: a line, or a number; a button's pill; a canvas's lv_canvas. */
    lv_obj_t *unit_obj[KODE_WIDGETS_MAX];                      /**< The unit beside a number; NULL for a widget with none. */
    kode_stage_screen_t *stage;                              /**< Its stage holder, made by the app's side with the screen. */
} screen_t;

/** @brief The glass: kscreen, the kept screens and what the screen on it shares with the sheet over it. */
typedef struct {
    kscreen_t screen;                                        /**< LVGL on the glass.            */
    bool      open;                                          /**< kscreen_open() worked.         */
    screen_t *block[KODE_SCREENS_MAX];                       /**< Each slot's screen memory, from khal_alloc_psram() in prepare(); never freed. */
    screen_t *kept[KODE_SCREENS_MAX];                        /**< The kept screens by slot, each its slot's block; NULL for none. */
    uint32_t  shown;                                         /**< The slot on the glass, KODE_SLOT_NONE before the first. */
    char      marked[LOOK_MARKED_MAX];                       /**< A text with its numbers marked, on its way to a label. */
    char      part[KODE_SCREEN_TEXT_MAX];                    /**< A name or a number cut out of a text, likewise. */
    compass_t compass;                                       /**< The calibration's page.       */
    QTimeEvt  frame;                                         /**< One-shot: a frame is due to its waiters. */
    bool      frame_armed;                                   /**< The one-shot is armed.        */
    bool      frame_once;                                    /**< A frame has been answered: frame_last holds its due time. */
    uint32_t  frame_last;                                    /**< When the last frame answered was due, khal_time_us() cut to 32 bits. */
    uint32_t  frame_due;                                     /**< While armed: when the next frame is due, the same way. */
    uint32_t  waiters;                                       /**< Callers waiting for the next frame. */
    uint32_t  waiter[KODE_WAIT_SLOTS];                       /**< Their wait words, as their requests carried them; the last is the caller posted last. */
    kode_glass_stage_t st;                                   /**< Its part in the shown screen's stage. */
    screen_t *clear;                                         /**< The screen whose own background gives way to its
                                                              *   stage: the shown one, while staging; NULL for none. */
} glass_t;

/** @brief The glass; taken by prepare(), then the Active Object's thread alone touches it. */
static glass_t *s_glass;

/** @brief The look's styles and the face it builds, made once on the Active Object's thread. */
typedef struct {
    bool       ready;        /**< They are made.                                            */
    lv_font_t  number_64;    /**< kui_font_code, with the title face for what it lacks.     */
    lv_style_t title;        /**< A screen's title.                                         */
    lv_style_t sentence;     /**< A text alone on its screen.                               */
    lv_style_t few;          /**< A text among two or three widgets.                        */
    lv_style_t row;          /**< A text among four or more: a row.                         */
    lv_style_t name;         /**< The name over a number.                                   */
    lv_style_t number;       /**< A number, in whichever face it is given.                  */
    lv_style_t unit;         /**< A unit beside its number.                                 */
    lv_style_t value_row;    /**< A value among four or more: its row.                      */
    lv_style_t button;       /**< A button at rest.                                         */
    lv_style_t button_text;  /**< Its label.                                                */
} look_t;

static uint32_t utf8_next(const char *t, size_t end, size_t *i);
static void value_say(lv_obj_t *num, lv_obj_t *unit, kode_look_mode_t mode, const char *number,
                      const char *words);

/**
 * @brief A style of text: its face, when it has one of its own, its colour and where it stands.
 * @param style The style, made here.
 * @param font  The face; NULL for one set on each label.
 * @param color The colour.
 * @param align Where the lines stand.
 */
static void text_style(lv_style_t *style, const lv_font_t *font, lv_color_t color, lv_text_align_t align)
{
    lv_style_init(style);
    if ( NULL != font )
    {
        lv_style_set_text_font(style, font);
    }
    lv_style_set_text_color(style, color);
    lv_style_set_text_align(style, align);
}

/**
 * @brief Give a style what makes a row: the kit's row colour and round corners.
 * @param style The style, already made.
 */
static void row_style(lv_style_t *style)
{
    lv_style_set_bg_color(style, KUI_COLOR_SURFACE);
    lv_style_set_bg_opa(style, LV_OPA_COVER);
    lv_style_set_radius(style, (int32_t)KODE_LOOK_ROW_RADIUS);
}

/**
 * @brief The look's styles, made on the first call; the Active Object's thread alone asks.
 * @return The look.
 */
static const look_t *look(void)
{
    static look_t  made;
    look_t *const  l = &made;

    if ( !l->ready )
    {
        /* The big face draws digits and a space only; LVGL asks a face's
         * fallback for any other character, so a copy of it that names the
         * title face draws a minus or a point there, smaller. */
        l->number_64          = kui_font_code;
        l->number_64.fallback = &kui_font_title;

        text_style(&l->title, &kui_font_name, LOOK_ACCENT, LV_TEXT_ALIGN_CENTER);
        text_style(&l->sentence, NULL, KUI_COLOR_TEXT_ON_BG, LV_TEXT_ALIGN_CENTER);
        text_style(&l->few, &kui_font_title, KUI_COLOR_TEXT_ON_BG, LV_TEXT_ALIGN_CENTER);
        text_style(&l->row, &kui_font_name, KUI_COLOR_TEXT_ON_BG, LV_TEXT_ALIGN_LEFT);
        row_style(&l->row);
        lv_style_set_pad_ver(&l->row, (int32_t)KODE_LOOK_ROW_PAD_V);
        lv_style_set_pad_hor(&l->row, (int32_t)KODE_LOOK_ROW_PAD_H);
        text_style(&l->name, &kui_font_name, KUI_COLOR_TEXT_MUTED, LV_TEXT_ALIGN_CENTER);
        text_style(&l->number, NULL, KUI_COLOR_TEXT_ON_BG, LV_TEXT_ALIGN_CENTER);
        text_style(&l->unit, NULL, LOOK_ACCENT, LV_TEXT_ALIGN_LEFT);
        lv_style_init(&l->value_row);
        row_style(&l->value_row);

        lv_style_init(&l->button);
        lv_style_set_bg_color(&l->button, KUI_COLOR_ACTION);
        lv_style_set_bg_opa(&l->button, LV_OPA_COVER);
        lv_style_set_radius(&l->button, LV_RADIUS_CIRCLE);
        lv_style_set_pad_hor(&l->button, (int32_t)KODE_LOOK_BUTTON_PAD_H);
        text_style(&l->button_text, &kui_font_name, KUI_COLOR_ON_ACCENT, LV_TEXT_ALIGN_CENTER);
        l->ready = true;
    }
    return l;
}

/**
 * @brief The face a number is drawn in.
 * @param l    The look.
 * @param face Which of the three.
 * @return The face.
 */
static const lv_font_t *face_font(const look_t *l, kode_look_face_t face)
{
    const lv_font_t *font = &l->number_64;

    if ( KODE_LOOK_FACE_160 == face )
    {
        font = &kui_font_hero_160;
    }
    else if ( KODE_LOOK_FACE_80 == face )
    {
        font = &kui_font_code_80;
    }
    else
    {
        /* the 64 px face */
    }
    return font;
}

/**
 * @brief The face of the unit that stands beside a number.
 * @param face The number's face.
 * @return The unit's.
 */
static const lv_font_t *unit_font(kode_look_face_t face)
{
    const lv_font_t *font = &kui_font_name;

    if ( KODE_LOOK_FACE_160 == face )
    {
        font = &kui_font_display_40;
    }
    return font;
}

/**
 * @brief The width of one line of text in a face.
 * @param font The face.
 * @param text The line's first byte.
 * @param len  Its bytes.
 * @return Pixels, the glyphs' advances with their kerning.
 */
static int32_t text_width(const lv_font_t *font, const char *text, size_t len)
{
    int32_t width = 0;
    size_t  i     = 0U;

    while ( i < len )
    {
        const uint32_t letter = utf8_next(text, len, &i);
        size_t         peek   = i;
        uint32_t       next   = 0U;

        if ( peek < len )
        {
            next = utf8_next(text, len, &peek);
        }
        width += (int32_t)lv_font_get_glyph_width(font, letter, next);
    }
    return width;
}

/**
 * @brief How a number and its unit are drawn in the body's width.
 * @param l      The look.
 * @param mode   The screen's mode: where the search for a face starts.
 * @param number The number.
 * @param unit   Its unit; "" for none.
 * @return The number's face, and whether the unit fits beside it.
 */
static kode_look_fit_t number_fit(const look_t *l, kode_look_mode_t mode, const char *number,
                                  const char *unit)
{
    static const kode_look_face_t FACES[KODE_LOOK_FACE_COUNT] = { KODE_LOOK_FACE_160, KODE_LOOK_FACE_80,
                                                                  KODE_LOOK_FACE_64 };
    const size_t len      = strlen(number);
    const size_t unit_len = strlen(unit);
    int32_t      need[KODE_LOOK_FACE_COUNT];

    for ( uint32_t f = 0U; f < (uint32_t)KODE_LOOK_FACE_COUNT; f++ )
    {
        need[FACES[f]] = text_width(face_font(l, FACES[f]), number, len);
        if ( 0U < unit_len )
        {
            need[FACES[f]] += (int32_t)KODE_LOOK_UNIT_GAP + text_width(unit_font(FACES[f]), unit, unit_len);
        }
    }
    return kode_look_fit(mode, number, len, need, (int32_t)KODE_CANVAS_BODY_W);
}

/**
 * @brief Make switch @p i say its label and its state: on, a yellow toggle
 *        with its dark knob at the right; off, a grey one with its knob at the left.
 * @param s The screen; the switch is on the glass.
 * @param i The switch's place.
 */
static void switch_say(const screen_t *s, uint32_t i)
{
    lv_obj_t *const name   = lv_obj_find_by_name(s->widget[i], "name");
    lv_obj_t *const toggle = lv_obj_find_by_name(s->widget[i], "toggle");
    lv_obj_t *const knob   = lv_obj_find_by_name(s->widget[i], "knob");

    if ( NULL != name )
    {
        lv_label_set_text(name, s->text[i]);
    }
    if ( (NULL != toggle) && (NULL != knob) )
    {
        lv_color_t fill = KUI_COLOR_REST;
        lv_color_t dot  = KUI_COLOR_TEXT_MUTED;
        lv_align_t side = LV_ALIGN_LEFT_MID;

        if ( 0 != s->value[i] )
        {
            fill = KUI_COLOR_LEVEL;
            dot  = KUI_COLOR_ON_ACCENT;
            side = LV_ALIGN_RIGHT_MID;
        }
        lv_obj_set_style_bg_color(toggle, fill, LV_PART_MAIN);
        lv_obj_set_style_bg_color(knob, dot, LV_PART_MAIN);
        lv_obj_align(knob, side, 0, 0);
    }
}

/**
 * @brief A tap on switch @p i: flip it, keep the new state for the app, then send its signal.
 * @param s The screen on the glass.
 * @param i The switch's place.
 */
static void switch_flip(screen_t *s, uint32_t i)
{
    int32_t on = 1;

    if ( 0 != s->value[i] )
    {
        on = 0;
    }
    s->value[i] = on;
    kode_widget_value_changed(s->slot, s->gen, i, on);
    switch_say(s, i);
    (void)kode_event_push_node(KODE_EVENT_NODE_CHANGED, kode_node_make(s->slot, s->gen, i + 1U), on);
}

/**
 * @brief Make slider @p i say its number and stand its knob there.
 * @param s The screen; the slider is on the glass.
 * @param i The slider's place.
 */
static void slider_say(screen_t *s, uint32_t i)
{
    lv_obj_t *const level = lv_obj_find_by_name(s->widget[i], "level");
    lv_obj_t *const num   = lv_obj_find_by_name(s->widget[i], "number");
    char            words[SLIDER_NUMBER_BYTES];

    (void)snprintf(words, sizeof(words), "%" PRId32, s->value[i]);
    if ( NULL != level )
    {
        lv_slider_set_value(level, s->value[i], LV_ANIM_OFF);
    }
    if ( (NULL != num) && (NULL != s->unit_obj[i]) )
    {
        value_say(num, s->unit_obj[i], s->mode, words, "");
    }
    else if ( NULL != num )
    {
        lv_label_set_text(num, words);
    }
    else
    {
        /* no number to say */
    }
}

/**
 * @brief Make progress bar @p i say how far it is, in per cent, and fill its bar to there.
 * @param s The screen; the progress bar is on the glass.
 * @param i The progress bar's place.
 */
static void progress_say(screen_t *s, uint32_t i)
{
    lv_obj_t *const bar = lv_obj_find_by_name(s->widget[i], "bar");
    lv_obj_t *const num = lv_obj_find_by_name(s->widget[i], "number");
    const uint32_t  pct = kode_look_percent(s->lo[i], s->hi[i], s->value[i]);
    char            words[PROGRESS_WORDS_BYTES];

    if ( NULL != bar )
    {
        lv_bar_set_value(bar, (int32_t)pct, LV_ANIM_OFF);
    }
    if ( (NULL != num) && (NULL != s->unit_obj[i]) )
    {
        (void)snprintf(words, sizeof(words), "%" PRIu32, pct);
        value_say(num, s->unit_obj[i], s->mode, words, PROGRESS_UNIT);
    }
    else if ( NULL != num )
    {
        (void)snprintf(words, sizeof(words), "%" PRIu32 " %s", pct, PROGRESS_UNIT);
        lv_label_set_text(num, words);
    }
    else
    {
        /* no number to say */
    }
}

/**
 * @brief A finger moved a slider's knob: when its whole number changed, keep
 *        it for the app, say it and send the slider's signal.
 * @param e The event; its user data is the slider's press_t.
 */
static void slider_cb(lv_event_t *e)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the user data is the press_t slider_create() passed */
    const press_t *const b     = (const press_t *)lv_event_get_user_data(e);
    const lv_obj_t *const level = lv_event_get_target_obj(e);

    /* A finger on a screen since replaced on the glass moves nothing. */
    if ( (NULL != s_glass) && (s_glass->shown == b->slot) && (NULL != s_glass->kept[b->slot]) )
    {
        screen_t *const s = s_glass->kept[b->slot];
        const uint32_t  i = b->place;

        if ( kode_look_value_take(&s->value[i], lv_slider_get_value(level)) )
        {
            kode_widget_value_changed(s->slot, s->gen, i, s->value[i]);
            slider_say(s, i);
            (void)kode_event_push_node(KODE_EVENT_NODE_CHANGED, kode_node_make(s->slot, s->gen, i + 1U),
                                       s->value[i]);
        }
    }
}

/**
 * @brief Paint a list's rows: the chosen one yellow with dark letters, the others dark with light ones.
 * @param s The screen; the list is on the glass and not a stepping row.
 * @param i The list's place.
 */
static void list_paint(const screen_t *s, uint32_t i)
{
    const lv_obj_t *const box = lv_obj_find_by_name(s->widget[i], "rows");

    if ( NULL != box )
    {
        const uint32_t n = lv_obj_get_child_count(box);

        for ( uint32_t r = 0U; r < n; r++ )
        {
            lv_obj_t *const row  = lv_obj_get_child(box, (int32_t)r);
            lv_obj_t *const text = lv_obj_get_child(row, 0);
            lv_color_t      fill = KUI_COLOR_SURFACE;
            lv_color_t      ink  = KUI_COLOR_TEXT_ON_BG;

            if ( (int32_t)r == s->value[i] )
            {
                fill = KUI_COLOR_ACTION;
                ink  = KUI_COLOR_ON_ACCENT;
            }
            lv_obj_set_style_bg_color(row, fill, LV_PART_MAIN);
            if ( NULL != text )
            {
                lv_obj_set_style_text_color(text, ink, LV_PART_MAIN);
            }
        }
    }
}

/**
 * @brief Make a list's stepping row say its row: the chosen one dark on yellow
 *        between dark chevrons; before any is chosen, its first row muted on
 *        the row's colour between muted chevrons; with no rows, nothing.
 * @param s The screen; the list is on the glass, a stepping row, its rows kept.
 * @param i The list's place.
 */
static void list_step_say(const screen_t *s, uint32_t i)
{
    lv_obj_t *const box    = s->widget[i];
    lv_obj_t *const word   = lv_obj_find_by_name(box, "word");
    lv_obj_t *const before = lv_obj_find_by_name(box, "before");
    lv_obj_t *const after  = lv_obj_find_by_name(box, "after");
    bool            dim    = false;
    const int32_t   shown  = kode_look_list_shown(s->value[i], s->rows[i]->count, &dim);
    lv_color_t      fill   = KUI_COLOR_ACTION;
    lv_color_t      ink    = KUI_COLOR_ON_ACCENT;
    const char     *text   = "";

    if ( dim || (0 > shown) )
    {
        fill = KUI_COLOR_SURFACE;
        ink  = KUI_COLOR_TEXT_MUTED;
    }
    if ( 0 <= shown )
    {
        text = s->rows[i]->text[shown];
    }
    lv_obj_set_style_bg_color(box, fill, LV_PART_MAIN);
    if ( NULL != word )
    {
        lv_obj_set_style_text_color(word, ink, LV_PART_MAIN);
        lv_label_set_text(word, text);
    }
    if ( NULL != before )
    {
        lv_obj_set_style_image_recolor(before, ink, LV_PART_MAIN);
    }
    if ( NULL != after )
    {
        lv_obj_set_style_image_recolor(after, ink, LV_PART_MAIN);
    }
}

/**
 * @brief A finger chose row @p row of list @p i: keep it for the app, paint it and send the list's signal.
 * @param s   The screen on the glass.
 * @param i   The list's place.
 * @param row The row, from 0.
 */
static void list_choose(screen_t *s, uint32_t i, int32_t row)
{
    const lv_obj_t *const word = lv_obj_find_by_name(s->widget[i], "word");

    s->value[i] = row;
    kode_widget_value_changed(s->slot, s->gen, i, row);
    if ( NULL != word )
    {
        list_step_say(s, i);
    }
    else
    {
        list_paint(s, i);
    }
    (void)kode_event_push_node(KODE_EVENT_NODE_SELECTED, kode_node_make(s->slot, s->gen, i + 1U), row);
}

/**
 * @brief A press on a list's row or on its stepping row: a tap that did not
 *        travel chooses the row, or steps to the next or the one before.
 *
 * A finger that travels farther scrolls the list, and LVGL sends no click.
 *
 * @param e The event; its user data is the list's press_t.
 */
static void list_cb(lv_event_t *e)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the user data is the press_t list_create() passed */
    press_t *const    b      = (press_t *)lv_event_get_user_data(e);
    const lv_obj_t *const target = lv_event_get_current_target_obj(e);
    const lv_indev_t *indev  = lv_indev_active();
    lv_point_t        at     = { 0, 0 };

    if ( NULL != indev )
    {
        lv_indev_get_point(indev, &at);
    }
    if ( LV_EVENT_PRESSED == lv_event_get_code(e) )
    {
        kui_gesture_press(&b->gesture, at.x, at.y, 0U, false);
    }
    else if ( LV_EVENT_PRESSING == lv_event_get_code(e) )
    {
        (void)kui_gesture_move(&b->gesture, at.x, at.y);
    }
    else if ( (LV_EVENT_CLICKED == lv_event_get_code(e)) && (NULL != s_glass) && (s_glass->shown == b->slot)
              && (NULL != s_glass->kept[b->slot])
              && (kui_gesture_release(&b->gesture, at.x, at.y) == KUI_GESTURE_TAP) )
    {
        screen_t *const s = s_glass->kept[b->slot];
        const uint32_t  i = b->place;

        if ( NULL == s->rows[i] )
        {
            /* a list with no memory for its rows chooses nothing */
        }
        else if ( NULL != lv_obj_find_by_name(s->widget[i], "word") )
        {
            lv_area_t box;
            int32_t   dir = LIST_STEP_ON;

            lv_obj_get_coords(target, &box);
            if ( at.x < (box.x1 + (lv_area_get_width(&box) / 2)) )
            {
                dir = LIST_STEP_BACK;
            }
            const int32_t row = kode_look_list_step(s->value[i], s->rows[i]->count, dir);

            if ( (0 <= row) && (row != s->value[i]) )
            {
                list_choose(s, i, row);
            }
        }
        else
        {
            list_choose(s, i, (int32_t)lv_obj_get_index(target));
        }
    }
    else
    {
        /* nothing else to do */
    }
}

/**
 * @brief Make list @p i show its rows: the rows not on the glass yet are added, then painted;
 *        a stepping row says the chosen row's text.
 * @param s The screen; the list is on the glass.
 * @param i The list's place.
 */
static void list_say(screen_t *s, uint32_t i)
{
    const lv_obj_t *const word = lv_obj_find_by_name(s->widget[i], "word");
    lv_obj_t *const       box  = lv_obj_find_by_name(s->widget[i], "rows");

    if ( NULL == s->rows[i] )
    {
        /* no memory for its rows: it stays empty */
    }
    else if ( NULL != word )
    {
        list_step_say(s, i);
    }
    else if ( NULL != box )
    {
        kode_look_list_t w;
        int32_t          room = (int32_t)KODE_CANVAS_BODY_H_BARE;

        if ( '\0' != s->title[0] )
        {
            room = (int32_t)KODE_LOOK_BODY_H;
        }
        kode_look_list(s->mode, room, &w);
        for ( uint32_t r = lv_obj_get_child_count(box); r < s->rows[i]->count; r++ )
        {
            lv_obj_t *const row  = lv_obj_create(box);
            lv_obj_t *const text = lv_label_create(row);

            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, lv_pct(100), w.row_h);
            lv_obj_set_style_radius(row, w.row_h / 2, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_scrollable(row, false);
            lv_obj_set_scroll_on_focus(row, false);
            lv_obj_set_clickable(row, true);
            (void)lv_obj_add_event_cb(row, &list_cb, LV_EVENT_ALL, &s->press[i]);

            if ( w.big )
            {
                lv_obj_set_style_text_font(text, &kui_font_title, LV_PART_MAIN);
            }
            else
            {
                lv_obj_set_style_text_font(text, &kui_font_name, LV_PART_MAIN);
            }
            lv_obj_set_width(text, lv_pct(100));
            lv_obj_set_style_pad_hor(row, (int32_t)KODE_LOOK_ROW_PAD_H, LV_PART_MAIN);
            lv_obj_set_align(text, LV_ALIGN_LEFT_MID);
            lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_DOTS);
            lv_label_set_text(text, s->rows[i]->text[r]);
            lv_obj_set_clickable(text, false);
        }
        list_paint(s, i);
    }
    else
    {
        /* not built */
    }
}

/**
 * @brief A click on a button or a switch: a tap that did not travel is a tap.
 * @param e The event; its user data is the widget's press_t.
 */
static void button_cb(lv_event_t *e)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the user data is the press_t widget_create() passed */
    press_t *const    b     = (press_t *)lv_event_get_user_data(e);
    const lv_indev_t *indev = lv_indev_active();
    lv_point_t        at    = { 0, 0 };

    if ( NULL != indev )
    {
        lv_indev_get_point(indev, &at);
    }
    switch ( lv_event_get_code(e) )
    {
        case LV_EVENT_PRESSED: {
            kui_gesture_press(&b->gesture, at.x, at.y, 0U, false);
            break;
        }
        case LV_EVENT_PRESSING: {
            (void)kui_gesture_move(&b->gesture, at.x, at.y);
            break;
        }
        case LV_EVENT_CLICKED: {
            /* A finger that landed on a screen since replaced on the glass taps nothing. */
            if ( (NULL != s_glass) && (s_glass->shown == b->slot) && (NULL != s_glass->kept[b->slot])
                && (kui_gesture_release(&b->gesture, at.x, at.y) == KUI_GESTURE_TAP) )
            {
                screen_t *const s   = s_glass->kept[b->slot];
                const uint32_t  gen = s->gen;

                if ( (uint8_t)WIDGET_SWITCH == s->kind[b->place] )
                {
                    switch_flip(s, b->place);
                }
                else
                {
                    kode_widget_tapped(b->slot, gen, b->place);
                    (void)kode_event_push_node(KODE_EVENT_NODE_PRESSED, kode_node_make(b->slot, gen, b->place + 1U),
                                               0);
                }
            }
            break;
        }
        default: {
            break;
        }
    }
}

/**
 * @brief Make a label say a text, its numbers in the look's colour.
 * @param g       The glass: its room for the marked text is used.
 * @param label   The label.
 * @param text    The text.
 * @param painted true when the app gave the text a colour: it is then one colour, numbers too.
 */
static void label_say(glass_t *g, lv_obj_t *label, const char *text, bool painted)
{
    size_t marked = 0U;

    if ( !painted )
    {
        marked = kode_look_mark(text, KUI_PALETTE_BOLD_YELLOW, g->marked, sizeof(g->marked));
    }
    lv_label_set_recolor(label, 0U < marked);
    if ( 0U < marked )
    {
        lv_label_set_text(label, g->marked);
    }
    else
    {
        lv_label_set_text(label, text);
    }
}

/**
 * @brief Put a label for a text in a column, dressed for the screen's mode.
 * @param body The column.
 * @param mode The screen's mode.
 * @return The label, empty.
 */
static lv_obj_t *line_create(lv_obj_t *body, kode_look_mode_t mode)
{
    const look_t *const l    = look();
    lv_obj_t *const     line = lv_label_create(body);

    if ( KODE_LOOK_MANY == mode )
    {
        lv_obj_add_style(line, &l->row, LV_PART_MAIN);
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        lv_obj_add_style(line, &l->few, LV_PART_MAIN);
    }
    else if ( KODE_LOOK_ONE == mode )
    {
        lv_obj_add_style(line, &l->sentence, LV_PART_MAIN);
    }
    else
    {
        lv_obj_add_style(line, &kui_style_sheet_line_c, LV_PART_MAIN);
    }
    lv_obj_set_width(line, lv_pct(100));
    lv_label_set_long_mode(line, LV_LABEL_LONG_MODE_WRAP);
    return line;
}

/**
 * @brief The width of a text's widest word in a face.
 * @param font The face.
 * @param text The text, NUL terminated; its words are parted by spaces and new-lines.
 * @return Pixels; 0 for a text with no word.
 */
static int32_t word_widest(const lv_font_t *font, const char *text)
{
    int32_t widest = 0;
    size_t  at     = 0U;

    while ( '\0' != text[at] )
    {
        size_t end = at;

        while ( ('\0' != text[end]) && (TEXT_SPACE != text[end]) && (TEXT_NEWLINE != text[end]) )
        {
            end++;
        }

        const int32_t width = text_width(font, &text[at], end - at);

        if ( width > widest )
        {
            widest = width;
        }
        at = end;
        if ( '\0' != text[at] )
        {
            at++;
        }
    }
    return widest;
}

/**
 * @brief Give a sentence alone on its screen the bigger of its two faces, when it fits.
 *
 * It does not when a word of it is wider than the body, which would cut the
 * word in two, or when its lines are taller than the body.
 *
 * @param body  The body.
 * @param label The sentence's label, its text set.
 * @param text  The sentence as the app wrote it.
 */
static void sentence_fit(const lv_obj_t *body, lv_obj_t *label, const char *text)
{
    bool big = (word_widest(&kui_font_display_40, text) <= (int32_t)KODE_CANVAS_BODY_W);

    if ( big )
    {
        lv_obj_set_style_text_font(label, &kui_font_display_40, LV_PART_MAIN);
        lv_obj_update_layout(body);
        big = (lv_obj_get_height(label) <= lv_obj_get_height(body));
    }
    if ( !big )
    {
        lv_obj_set_style_text_font(label, &kui_font_title, LV_PART_MAIN);
    }
}

/**
 * @brief Put a number and the unit beside it in a column, both empty.
 * @param parent The column.
 * @param boxed  true to stand them in a row's box.
 * @param unit   Out: the unit's label.
 * @return The number's label.
 */
static lv_obj_t *value_create(lv_obj_t *parent, bool boxed, lv_obj_t **unit)
{
    const look_t *const l   = look();
    lv_obj_t *const     box = kui_flex_create(parent, LV_FLEX_FLOW_ROW, (int32_t)KODE_LOOK_UNIT_GAP, 0U,
                                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END,
                                              LV_FLEX_ALIGN_CENTER);
    lv_obj_t *const     num = lv_label_create(box);
    lv_obj_t *const     u   = lv_label_create(box);

    lv_obj_set_width(box, lv_pct(100));
    lv_obj_set_scrollable(box, false);
    lv_obj_set_style_pad_row(box, 0, LV_PART_MAIN);
    if ( boxed )
    {
        /* The room over and under is set on the box itself: the kit's box
         * sets its own pads there, and a style's would lose to them. */
        lv_obj_add_style(box, &l->value_row, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(box, (int32_t)KODE_LOOK_VALUE_PAD_V, LV_PART_MAIN);
    }
    lv_obj_add_style(num, &l->number, LV_PART_MAIN);
    lv_obj_add_style(u, &l->unit, LV_PART_MAIN);
    *unit = u;
    return num;
}

/**
 * @brief Make a value say its number and unit, in the biggest face that fits.
 *
 * Beside the number the unit sits on its baseline: the two labels share their
 * bottom edge, so the unit moves by the difference of the faces' descents,
 * and the box grows under them by as much when that is downwards, or the unit
 * would be drawn past its edge and cut. That room is inside what a value with
 * a unit is counted for, KODE_SCREEN_NUMBER_H and KODE_SCREEN_LINE_H. A unit
 * that does not fit beside the number, even in the smallest face, goes under
 * it.
 *
 * @param num    The number's label.
 * @param unit   The unit's label, in the same box.
 * @param mode   The screen's mode.
 * @param number The number.
 * @param words  The unit; "" hides it.
 */
static void value_say(lv_obj_t *num, lv_obj_t *unit, kode_look_mode_t mode, const char *number,
                      const char *words)
{
    const look_t *const    l    = look();
    const kode_look_fit_t  fit  = number_fit(l, mode, number, words);
    const lv_font_t *const nf   = face_font(l, fit.face);
    const lv_font_t *const uf   = unit_font(fit.face);
    lv_obj_t *const        box  = lv_obj_get_parent(num);
    const bool             bare = ('\0' == words[0]);
    int32_t                down = 0;

    lv_obj_set_style_text_font(num, nf, LV_PART_MAIN);
    lv_label_set_text(num, number);
    lv_obj_set_style_text_font(unit, uf, LV_PART_MAIN);
    lv_label_set_text(unit, words);
    lv_obj_set_hidden(unit, bare);
    if ( fit.beside )
    {
        if ( !bare )
        {
            down = (int32_t)uf->base_line - (int32_t)nf->base_line;
        }
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_flex_main_place(box, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_style_flex_cross_place(box, LV_FLEX_ALIGN_END, LV_PART_MAIN);
    }
    else
    {
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_flex_main_place(box, LV_FLEX_ALIGN_START, LV_PART_MAIN);
        lv_obj_set_style_flex_cross_place(box, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);
    }
    lv_obj_set_style_translate_y(unit, down, LV_PART_MAIN);
    if ( KODE_LOOK_MANY != mode )
    {
        /* A row keeps KODE_LOOK_VALUE_PAD_V under its number, more than a unit moves. */
        int32_t under = 0;

        if ( 0 < down )
        {
            under = down;
        }
        lv_obj_set_style_pad_bottom(box, under, LV_PART_MAIN);
    }
}

/**
 * @brief Put a button on the glass: a pill in the look's colour, its label centred.
 * @param s The screen; s->body exists.
 * @param i The widget's place.
 */
static void button_create(screen_t *s, uint32_t i)
{
    const look_t *const l      = look();
    lv_obj_t *const     button = lv_obj_create(s->body);
    lv_obj_t *const     name   = lv_label_create(button);
    int32_t             height = (int32_t)KODE_LOOK_BUTTON_H;

    if ( KODE_LOOK_PLAIN == s->mode )
    {
        height = (int32_t)KODE_SCREEN_BUTTON_H;
    }
    lv_obj_remove_style_all(button);
    lv_obj_add_style(button, &l->button, LV_PART_MAIN);
    lv_obj_add_style(button, &kui_style_pill_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(button, lv_pct(100), height);
    lv_obj_set_scrollable(button, false);
    lv_obj_set_scroll_on_focus(button, false);

    lv_obj_set_name(name, "name");
    lv_obj_add_style(name, &l->button_text, LV_PART_MAIN);
    lv_obj_set_size(name, lv_pct(100), lv_font_get_line_height(&kui_font_name));
    lv_obj_set_align(name, LV_ALIGN_CENTER);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(name, s->text[i]);

    s->press[i].slot  = s->slot;
    s->press[i].place = i;
    (void)lv_obj_add_event_cb(button, &button_cb, LV_EVENT_ALL, &s->press[i]);
    s->widget[i] = button;
}

/**
 * @brief Put a switch on the glass as its mode draws it: alone, its label over
 *        a big toggle; among few, a line with the toggle at its right; else a row.
 *        A tap anywhere on it flips it.
 * @param s The screen; s->body exists.
 * @param i The switch's place.
 */
static void switch_create(screen_t *s, uint32_t i)
{
    const look_t *const l    = look();
    kode_look_switch_t  w;
    lv_obj_t           *box  = NULL;
    lv_obj_t           *name = NULL;

    kode_look_switch(s->mode, &w);
    if ( w.stacked )
    {
        box  = kui_flex_create(s->body, LV_FLEX_FLOW_COLUMN, w.gap, 0U, LV_FLEX_ALIGN_START,
                               LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        name = lv_label_create(box);
        lv_obj_add_style(name, &l->sentence, LV_PART_MAIN);
        lv_obj_set_style_text_font(name, &kui_font_display_40, LV_PART_MAIN);
        lv_obj_set_width(name, lv_pct(100));
    }
    else
    {
        box = kui_flex_create(s->body, LV_FLEX_FLOW_ROW, (int32_t)KODE_LOOK_ROW_GAP, 0U,
                              LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_height(box, w.h);
        name = lv_label_create(box);
        if ( w.row )
        {
            lv_obj_add_style(box, &l->row, LV_PART_MAIN);
            lv_obj_set_style_pad_left(box, (int32_t)KODE_LOOK_ROW_PAD_H, LV_PART_MAIN);
            lv_obj_set_style_pad_right(box, w.end, LV_PART_MAIN);
        }
        else
        {
            lv_obj_add_style(name, &l->few, LV_PART_MAIN);
            lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
        }
        lv_obj_set_flex_grow(name, 1U);
    }
    lv_obj_set_width(box, lv_pct(100));
    lv_obj_set_scrollable(box, false);
    lv_obj_set_scroll_on_focus(box, false);
    lv_obj_set_clickable(box, true);
    lv_obj_set_name(name, "name");
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);

    lv_obj_t *const toggle = lv_obj_create(box);
    lv_obj_t *const knob   = lv_obj_create(toggle);

    lv_obj_remove_style_all(toggle);
    lv_obj_set_name(toggle, "toggle");
    lv_obj_set_size(toggle, w.toggle_w, w.toggle_h);
    lv_obj_set_style_radius(toggle, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(toggle, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_all(toggle, w.pad, LV_PART_MAIN);
    lv_obj_set_clickable(toggle, false);
    lv_obj_set_scrollable(toggle, false);

    lv_obj_remove_style_all(knob);
    lv_obj_set_name(knob, "knob");
    lv_obj_set_size(knob, w.toggle_h - (2 * w.pad), w.toggle_h - (2 * w.pad));
    lv_obj_set_style_radius(knob, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(knob, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_clickable(knob, false);

    s->press[i].slot  = s->slot;
    s->press[i].place = i;
    (void)lv_obj_add_event_cb(box, &button_cb, LV_EVENT_ALL, &s->press[i]);
    s->widget[i] = box;
}

/**
 * @brief Put a ranged widget's name and number in @p box as its mode draws
 *        them: alone, the name over the number in the biggest face; among few,
 *        or in a row of its own, a line with the name at the left and the
 *        number at the right; else both straight in @p box, the name taking
 *        the room the rest leaves. An empty name keeps its room.
 * @param s      The screen.
 * @param i      The widget's place.
 * @param box    Where they go.
 * @param name_h Alone: the name's line; 0 otherwise.
 * @param gap    Alone: between the name and the number.
 * @param line_h Among few or in a line: the line's height.
 * @param inline_row Both straight in @p box, a row.
 * @return The number.
 */
static lv_obj_t *ranged_words(screen_t *s, uint32_t i, lv_obj_t *box, int32_t name_h, int32_t gap,
                              int32_t line_h, bool inline_row)
{
    const look_t *const l    = look();
    lv_obj_t           *num  = NULL;
    lv_obj_t           *name = NULL;

    if ( KODE_LOOK_ONE == s->mode )
    {
        lv_obj_t *const head = kui_flex_create(box, LV_FLEX_FLOW_COLUMN, gap, 0U, LV_FLEX_ALIGN_START,
                                               LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        lv_obj_set_width(head, lv_pct(100));
        lv_obj_set_scrollable(head, false);
        name = lv_label_create(head);
        lv_obj_add_style(name, &l->name, LV_PART_MAIN);
        lv_obj_set_size(name, lv_pct(100), name_h);
        /* The number in the biggest face that fits, as a value alone. */
        num = value_create(head, false, &s->unit_obj[i]);
    }
    else
    {
        lv_obj_t *line = box;

        if ( !inline_row )
        {
            line = kui_flex_create(box, LV_FLEX_FLOW_ROW, (int32_t)KODE_LOOK_ROW_GAP, 0U, LV_FLEX_ALIGN_START,
                                   LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_size(line, lv_pct(100), line_h);
            lv_obj_set_scrollable(line, false);
        }
        name = lv_label_create(line);
        num  = lv_label_create(line);
        if ( KODE_LOOK_FEW == s->mode )
        {
            lv_obj_add_style(name, &l->few, LV_PART_MAIN);
            lv_obj_add_style(num, &l->few, LV_PART_MAIN);
        }
        else
        {
            lv_obj_set_style_text_font(name, &kui_font_name, LV_PART_MAIN);
            lv_obj_set_style_text_font(num, &kui_font_name, LV_PART_MAIN);
        }
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
        lv_obj_set_style_text_align(num, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
        lv_obj_set_style_text_color(num, LOOK_ACCENT, LV_PART_MAIN);
        lv_obj_set_flex_grow(name, 1U);
    }
    lv_obj_set_name(name, "name");
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(name, s->text[i]);
    lv_obj_set_name(num, "number");
    return num;
}

/**
 * @brief Put a progress bar on the glass as its mode draws it: alone, its
 *        name over a big per cent over a bar as wide as the body; among few, a
 *        line of the name and the per cent over that bar; else a row with that
 *        line over a bar along its foot. It takes no touch.
 * @param s The screen; s->body exists.
 * @param i The progress bar's place.
 */
static void progress_create(screen_t *s, uint32_t i)
{
    const look_t *const  l = look();
    kode_look_progress_t w;

    kode_look_progress(s->mode, &w);

    lv_obj_t *const box = kui_flex_create(s->body, LV_FLEX_FLOW_COLUMN, w.gap, 0U, LV_FLEX_ALIGN_START,
                                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_set_width(box, lv_pct(100));
    lv_obj_set_scrollable(box, false);
    if ( w.row )
    {
        lv_obj_add_style(box, &l->row, LV_PART_MAIN);
        lv_obj_set_style_pad_top(box, w.top, LV_PART_MAIN);
        lv_obj_set_style_pad_bottom(box, w.foot, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(box, w.side, LV_PART_MAIN);
        lv_obj_set_height(box, w.h);
    }
    (void)ranged_words(s, i, box, w.name_h, w.name_gap, w.number_h, false);

    lv_obj_t *const bar = lv_bar_create(box);

    lv_obj_remove_style_all(bar);
    lv_obj_set_name(bar, "bar");
    lv_obj_set_size(bar, lv_pct(100), w.bar);
    lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, KUI_COLOR_REST, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, KUI_COLOR_LEVEL, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_bar_set_range(bar, 0, KODE_LOOK_PERCENT_FULL);
    lv_obj_set_clickable(bar, false);
    s->widget[i] = box;
}

/**
 * @brief A chevron of a list's stepping row, its middle @p at from the row's end; list_step_say() colours it.
 * @param row  The row.
 * @param src  The glyph.
 * @param side LV_ALIGN_LEFT_MID or LV_ALIGN_RIGHT_MID.
 * @param at   From that side to the glyph's middle; negative from the right.
 * @param name Its name, for list_step_say() to find it.
 */
static void list_chevron(lv_obj_t *row, const lv_image_dsc_t *src, lv_align_t side, int32_t at, const char *name)
{
    lv_obj_t *const img  = lv_image_create(row);
    const int32_t   half = (int32_t)src->header.w / 2;
    int32_t         x    = at - half;

    if ( 0 > at )
    {
        x = at + half;
    }
    lv_image_set_src(img, src);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_align(img, side, x, 0);
    lv_obj_set_clickable(img, false);
    lv_obj_set_name(img, name);
}

/**
 * @brief Put an icon on the glass: its glyph bare, light grey, centred in the
 *        room its mode gives it, at the largest size the kit draws it up to
 *        that room. It takes no touch.
 * @param s The screen; s->body exists.
 * @param i The icon's place; s->icon[i] is its glyph's row of images.
 */
static void icon_create(screen_t *s, uint32_t i)
{
    const lv_image_dsc_t *const *const row = s->icon[i];
    kode_look_icon_t                   w;
    lv_obj_t *const                    box = lv_obj_create(s->body);
    int32_t                            at  = -1;

    kode_look_icon(s->mode, &w);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, lv_pct(100), w.h);
    lv_obj_set_scrollable(box, false);
    lv_obj_set_clickable(box, false);
    if ( NULL != row )
    {
        uint8_t drawn = 0U;

        for ( uint32_t z = 0U; z < KUI_GLYPH_SIZE_COUNT; z++ )
        {
            if ( NULL != row[z] )
            {
                drawn |= (uint8_t)(1U << z);
            }
        }
        at = kode_look_icon_pick(drawn, kui_glyph_sizes, KUI_GLYPH_SIZE_COUNT, w.at_most);
        if ( 0 <= at )
        {
            lv_obj_t *const img = lv_image_create(box);

            lv_obj_set_name(img, "glyph");
            lv_image_set_src(img, row[at]);
            lv_obj_set_style_image_recolor(img, KUI_COLOR_TEXT_ON_BG, LV_PART_MAIN);
            lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_align(img, LV_ALIGN_CENTER);
            lv_obj_set_clickable(img, false);
        }
    }
    if ( 0 > at )
    {
        KLOG_W(TAG, "icon %" PRIu32 " names no glyph; it stays empty", i);
    }
    s->widget[i] = box;
}

/**
 * @brief Put a list on the glass as its mode draws it: alone, filling the
 *        body and scrolling, its foot fading to black; among few, three rows
 *        in view; else one yellow row with the chosen row's text between chevrons.
 * @param s The screen; s->body exists.
 * @param i The list's place.
 */
static void list_create(screen_t *s, uint32_t i)
{
    kode_look_list_t w;
    int32_t          room = (int32_t)KODE_CANVAS_BODY_H_BARE;
    lv_obj_t *const  box  = lv_obj_create(s->body);

    if ( '\0' != s->title[0] )
    {
        room = (int32_t)KODE_LOOK_BODY_H;
    }
    kode_look_list(s->mode, room, &w);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, lv_pct(100), w.h);
    lv_obj_set_scroll_on_focus(box, false);
    s->press[i].slot  = s->slot;
    s->press[i].place = i;
    if ( w.stepper )
    {
        lv_obj_t *const word = lv_label_create(box);

        /* Its colours are list_step_say()'s: chosen or not. */
        lv_obj_set_style_radius(box, w.h / 2, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_scrollable(box, false);
        lv_obj_set_clickable(box, true);
        (void)lv_obj_add_event_cb(box, &list_cb, LV_EVENT_ALL, &s->press[i]);
        list_chevron(box, &kui_glyph_chev_l_30, LV_ALIGN_LEFT_MID, w.chevron_at, "before");
        list_chevron(box, &kui_glyph_chev_r_30, LV_ALIGN_RIGHT_MID, -w.chevron_at, "after");

        lv_obj_set_name(word, "word");
        lv_obj_set_style_text_font(word, &kui_font_name, LV_PART_MAIN);
        lv_obj_set_style_text_align(word, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_width(word, lv_pct(100));
        lv_obj_set_style_pad_hor(word, 2 * w.chevron_at, LV_PART_MAIN);
        lv_obj_set_align(word, LV_ALIGN_CENTER);
        lv_label_set_long_mode(word, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_clickable(word, false);
    }
    else
    {
        lv_obj_t *const rows = kui_flex_create(box, LV_FLEX_FLOW_COLUMN, w.gap, 0U, LV_FLEX_ALIGN_START,
                                               LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

        lv_obj_set_name(rows, "rows");
        lv_obj_set_width(rows, lv_pct(100));
        lv_obj_set_scrollable(rows, false);
        lv_obj_set_style_pad_left(box, w.inset_l, LV_PART_MAIN);
        lv_obj_set_style_pad_right(box, w.inset_r, LV_PART_MAIN);
        lv_obj_set_scroll_dir(box, LV_DIR_VER);
        lv_obj_add_style(box, &kui_style_scrollbar, LV_PART_SCROLLBAR);
        if ( 0 < w.fade )
        {
            /* The foot fades to black over the rows, still while they scroll. */
            lv_obj_t *const fade = lv_obj_create(box);

            lv_obj_remove_style_all(fade);
            lv_obj_set_floating(fade, true);
            lv_obj_set_clickable(fade, false);
            lv_obj_set_size(fade, lv_pct(100), w.fade);
            lv_obj_set_align(fade, LV_ALIGN_BOTTOM_MID);
            lv_obj_set_style_bg_opa(fade, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_bg_color(fade, lv_color_black(), LV_PART_MAIN);
            lv_obj_set_style_bg_grad_color(fade, lv_color_black(), LV_PART_MAIN);
            lv_obj_set_style_bg_main_opa(fade, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_bg_grad_opa(fade, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_bg_grad_dir(fade, LV_GRAD_DIR_VER, LV_PART_MAIN);
        }
    }
    s->widget[i] = box;
}

/**
 * @brief Put a slider on the glass as its mode draws it: alone, its name over
 *        a big number over a level as wide as the body; among few, a line of
 *        the name and the number over that level; else a row of the name, the
 *        number and a short level at its end.
 * @param s The screen; s->body exists.
 * @param i The slider's place.
 */
static void slider_create(screen_t *s, uint32_t i)
{
    const look_t *const l   = look();
    kode_look_slider_t  w;
    lv_obj_t           *box = NULL;

    kode_look_slider(s->mode, &w);
    if ( w.stacked )
    {
        box = kui_flex_create(s->body, LV_FLEX_FLOW_COLUMN, w.gap, 0U, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        /* The track is the body's width; the box and the body are wider by the knob's overhang. */
        lv_obj_set_width(box, w.box_w);
        lv_obj_set_style_pad_hor(box, w.overhang, LV_PART_MAIN);
    }
    else
    {
        box = kui_flex_create(s->body, LV_FLEX_FLOW_ROW, w.gap, 0U, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_style(box, &l->row, LV_PART_MAIN);
        lv_obj_set_style_pad_left(box, w.side, LV_PART_MAIN);
        lv_obj_set_style_pad_right(box, w.end, LV_PART_MAIN);
        lv_obj_set_size(box, lv_pct(100), w.h);
    }
    lv_obj_set_scrollable(box, false);
    (void)ranged_words(s, i, box, w.name_h, w.name_gap, w.number_h, w.row);

    lv_obj_t *const level = kui_level_create(box, KUI_COLOR_LEVEL);

    lv_obj_set_name(level, "level");
    lv_slider_set_range(level, s->lo[i], s->hi[i]);
    lv_obj_set_height(level, w.track);
    lv_obj_set_style_pad_all(level, w.knob_pad, LV_PART_KNOB);
    if ( w.stacked )
    {
        lv_obj_set_width(level, w.track_w);
    }
    else
    {
        lv_obj_set_width(level, w.level_w);
    }
    s->press[i].slot  = s->slot;
    s->press[i].place = i;
    (void)lv_obj_add_event_cb(level, &slider_cb, LV_EVENT_VALUE_CHANGED, &s->press[i]);
    s->widget[i] = box;
}

/**
 * @brief Give widget @p i the colour kept for it, if it has one.
 *
 * Set on the default state, so the kit's held style still greys a button
 * under a finger. A text is one colour then, its numbers too; a number that
 * stands for its text takes the colour with its unit.
 *
 * @param s The screen; widget @p i is on the glass.
 * @param i The widget's place.
 */
static void widget_paint(screen_t *s, uint32_t i)
{
    if ( (WIDGET_COLOR_KIT != s->color[i]) && (NULL != s->widget[i]) )
    {
        const lv_color_t c = lv_color_hex(s->color[i]);

        if ( (uint8_t)WIDGET_BUTTON == s->kind[i] )
        {
            lv_obj_t *const name = lv_obj_find_by_name(s->widget[i], "name");
            lv_color_t      ink  = KUI_COLOR_TEXT_ON_BG;

            if ( lv_color_luminance(c) >= WIDGET_FILL_LIGHT )
            {
                ink = KUI_COLOR_TEXT;
            }
            lv_obj_set_style_bg_color(s->widget[i], c, LV_PART_MAIN);
            if ( NULL != name )
            {
                lv_obj_set_style_text_color(name, ink, LV_PART_MAIN);
            }
        }
        else
        {
            lv_obj_set_style_text_color(s->widget[i], c, LV_PART_MAIN);
            if ( ((uint8_t)WIDGET_TEXT == s->kind[i]) && (NULL != s->unit_obj[i]) )
            {
                lv_obj_set_style_text_color(s->unit_obj[i], c, LV_PART_MAIN);
            }
        }
    }
}

/**
 * @brief Put a canvas or an image on the glass: over its pixels, among the
 *        widgets or, at the glass's own size, over the whole page.
 * @param s The screen; s->body exists.
 * @param i The widget's place.
 */
static void canvas_create(screen_t *s, uint32_t i)
{
    s->widget[i] = NULL;
    if ( NULL != s->buf[i] )
    {
        uint32_t           w      = 0U;
        uint32_t           h      = 0U;
        void              *pixels = kode_canvasbuf_image_view(s->buf[i], &w, &h);
        lv_color_format_t  cf     = LV_COLOR_FORMAT_ARGB8888;

        if ( NULL == pixels )
        {
            const kode_raster_t grid = kode_canvasbuf_view(s->buf[i]);

            pixels = grid.px;
            w      = grid.w;
            h      = grid.h;
            cf     = LV_COLOR_FORMAT_RGB565;
        }
        const bool whole = (KODE_CANVAS_WIDTH_MAX == w) && (KODE_CANVAS_HEIGHT_MAX == h);
        lv_obj_t  *parent = s->body;

        if ( whole )
        {
            parent = s->root;
        }
        lv_obj_t *const cv = lv_canvas_create(parent);

        lv_canvas_set_buffer(cv, pixels, (int32_t)w, (int32_t)h, cf);
        lv_obj_set_scrollable(cv, false);
        if ( whole )
        {
            lv_obj_set_pos(cv, 0, 0);
        }
        s->widget[i] = cv;
    }
}

/**
 * @brief Read text @p i as the screen's mode draws it.
 *
 * A sentence, unless the text is alone on its screen and reads as a number
 * that fits the body's width in the smallest number face: a date with its
 * time is digits and their signs too, and wraps as a sentence.
 *
 * @param s The screen.
 * @param i The text's place.
 * @param t Out: what the text is drawn as.
 */
static void text_look(const screen_t *s, uint32_t i, kode_look_text_t *t)
{
    kode_look_read(s->text[i], t);
    if ( KODE_LOOK_ONE != s->mode )
    {
        t->shape = KODE_LOOK_SENTENCE;
    }
    else if ( (KODE_LOOK_SENTENCE != t->shape)
             && (text_width(&look()->number_64, &s->text[i][t->number_at], t->number_len)
                 > (int32_t)KODE_CANVAS_BODY_W) )
    {
        t->shape = KODE_LOOK_SENTENCE;
    }
    else
    {
        /* a number that fits, or a sentence */
    }
}

/**
 * @brief Make text @p i say what is kept for it, in the labels it was given.
 * @param s The screen; the text's labels are those of its shape.
 * @param i The text's place.
 */
static void text_say(screen_t *s, uint32_t i)
{
    kode_look_text_t t;

    text_look(s, i, &t);
    if ( KODE_LOOK_SENTENCE == t.shape )
    {
        label_say(s_glass, s->widget[i], s->text[i], WIDGET_COLOR_KIT != s->color[i]);
        if ( KODE_LOOK_ONE == s->mode )
        {
            sentence_fit(s->body, s->widget[i], s->text[i]);
        }
    }
    else
    {
        char *const part = s_glass->part;
        char        unit[KODE_LOOK_UNIT_MAX + 1U];

        (void)memcpy(unit, &s->text[i][t.unit_at], t.unit_len);
        unit[t.unit_len] = '\0';
        if ( NULL != s->name )
        {
            (void)memcpy(part, s->text[i], t.name_len);
            part[t.name_len] = '\0';
            lv_label_set_text(s->name, part);
        }
        (void)memcpy(part, &s->text[i][t.number_at], t.number_len);
        part[t.number_len] = '\0';
        value_say(s->widget[i], s->unit_obj[i], s->mode, part, unit);
    }
}

/**
 * @brief Put text @p i on the glass: a line, or alone and read as a number,
 *        its name over the number and its unit.
 * @param s The screen; s->body exists.
 * @param i The text's place.
 */
static void text_create(screen_t *s, uint32_t i)
{
    kode_look_text_t t;

    text_look(s, i, &t);
    if ( KODE_LOOK_ONE == s->mode )
    {
        s->shape = t.shape;
    }
    if ( KODE_LOOK_SENTENCE == t.shape )
    {
        s->widget[i] = line_create(s->body, s->mode);
    }
    else
    {
        const look_t *const l   = look();
        lv_obj_t *const     box = kui_flex_create(s->body, LV_FLEX_FLOW_COLUMN, (int32_t)KODE_LOOK_NAME_GAP,
                                                  0U, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                                                  LV_FLEX_ALIGN_CENTER);

        lv_obj_set_width(box, lv_pct(100));
        lv_obj_set_scrollable(box, false);
        s->name = NULL;
        if ( KODE_LOOK_NAMED == t.shape )
        {
            s->name = lv_label_create(box);
            lv_obj_add_style(s->name, &l->name, LV_PART_MAIN);
            lv_obj_set_width(s->name, lv_pct(100));
            lv_label_set_long_mode(s->name, LV_LABEL_LONG_MODE_WRAP);
        }
        s->widget[i] = value_create(box, false, &s->unit_obj[i]);
    }
}

/**
 * @brief Make widget @p i say what is kept for it, in the screen's mode.
 * @param s The screen; the widget is on the glass.
 * @param i The widget's place.
 */
static void widget_say_in(screen_t *s, uint32_t i)
{
    if ( (uint8_t)WIDGET_TEXT == s->kind[i] )
    {
        text_say(s, i);
    }
    else if ( (uint8_t)WIDGET_VALUE == s->kind[i] )
    {
        value_say(s->widget[i], s->unit_obj[i], s->mode, s->text[i], s->unit[i]);
    }
    else if ( (uint8_t)WIDGET_SWITCH == s->kind[i] )
    {
        switch_say(s, i);
    }
    else if ( (uint8_t)WIDGET_SLIDER == s->kind[i] )
    {
        slider_say(s, i);
    }
    else if ( (uint8_t)WIDGET_PROGRESS == s->kind[i] )
    {
        progress_say(s, i);
    }
    else if ( (uint8_t)WIDGET_LIST == s->kind[i] )
    {
        list_say(s, i);
    }
    else
    {
        /* a button keeps its label, a canvas its pixels */
    }
}

/**
 * @brief Whether widget @p i is placed by hand.
 * @param s The screen.
 * @param i The widget's place.
 * @return true when it is.
 */
static bool widget_placed(const screen_t *s, uint32_t i)
{
    return 0U != (s->flag[i] & KODE_LOOK_WIDGET_PLACED);
}

/**
 * @brief Make widget @p i say what is kept for it: a placed one in the face a screen with a canvas gets.
 * @param s The screen; the widget is on the glass.
 * @param i The widget's place.
 */
static void widget_say(screen_t *s, uint32_t i)
{
    const kode_look_mode_t mode = s->mode;

    if ( widget_placed(s, i) )
    {
        s->mode = KODE_LOOK_PLAIN;
    }
    widget_say_in(s, i);
    s->mode = mode;
}

/**
 * @brief Stand a placed widget where it was put: the last object its page's root got.
 * @param s The screen; its page exists.
 * @param i The widget's place.
 */
static void widget_stand(const screen_t *s, uint32_t i)
{
    lv_obj_t *const top = lv_obj_get_child(s->root, -1);

    if ( NULL != top )
    {
        lv_obj_set_pos(top, s->place_x[i], s->place_y[i]);
        if ( (0 < s->size_w[i]) && (0 < s->size_h[i]) )
        {
            lv_obj_set_size(top, s->size_w[i], s->size_h[i]);
        }
        else if ( ((uint8_t)WIDGET_SWITCH == s->kind[i]) || ((uint8_t)WIDGET_SLIDER == s->kind[i])
                  || ((uint8_t)WIDGET_PROGRESS == s->kind[i]) || ((uint8_t)WIDGET_LIST == s->kind[i]) )
        {
            /* a row holds its label or number at the left and its control at the right */
            lv_obj_set_width(top, (int32_t)KODE_CANVAS_BODY_W);
        }
        else if ( ((uint8_t)WIDGET_CANVAS != s->kind[i]) && ((uint8_t)WIDGET_IMAGE != s->kind[i]) )
        {
            /* cppcheck-suppress [misra-c2012-10.1, misra-c2012-12.2] ; LVGL's macro, a shifted constant of its own */
            lv_obj_set_width(top, LV_SIZE_CONTENT);
        }
        else
        {
            /* a picture keeps its own size */
        }
    }
}

/**
 * @brief Put widget @p i on the glass, under the ones before it.
 * @param s The screen; s->body exists.
 * @param i The widget's place.
 */
static void widget_create(screen_t *s, uint32_t i)
{
    lv_obj_t *const        column = s->body;
    const kode_look_mode_t mode   = s->mode;
    const bool             placed = widget_placed(s, i);

    if ( placed )
    {
        /* A placed widget hangs from the page, in the plain face. */
        s->body = s->root;
        s->mode = KODE_LOOK_PLAIN;
    }
    s->widget[i]   = NULL;
    s->unit_obj[i] = NULL;
    if ( (uint8_t)WIDGET_VALUE == s->kind[i] )
    {
        s->widget[i] = value_create(s->body, KODE_LOOK_MANY == s->mode, &s->unit_obj[i]);
    }
    else if ( (uint8_t)WIDGET_BUTTON == s->kind[i] )
    {
        button_create(s, i);
    }
    else if ( (uint8_t)WIDGET_SWITCH == s->kind[i] )
    {
        switch_create(s, i);
    }
    else if ( (uint8_t)WIDGET_SLIDER == s->kind[i] )
    {
        slider_create(s, i);
    }
    else if ( (uint8_t)WIDGET_PROGRESS == s->kind[i] )
    {
        progress_create(s, i);
    }
    else if ( (uint8_t)WIDGET_LIST == s->kind[i] )
    {
        list_create(s, i);
    }
    else if ( (uint8_t)WIDGET_ICON == s->kind[i] )
    {
        icon_create(s, i);
    }
    else if ( ((uint8_t)WIDGET_CANVAS == s->kind[i]) || ((uint8_t)WIDGET_IMAGE == s->kind[i]) )
    {
        canvas_create(s, i);
    }
    else
    {
        text_create(s, i);
    }
    widget_paint(s, i);
    widget_say_in(s, i);
    s->body = column;
    s->mode = mode;
    if ( placed )
    {
        widget_stand(s, i);
    }
}

/**
 * @brief Stand a column's widgets in the middle of it, or at its top when they are taller.
 *
 * The column lays from its top, so one taller than it scrolls from its first
 * widget; the room left over is split by a pad above them. How tall the
 * widgets are does not depend on that pad, so it is measured as they stand
 * and the pad changes only when it must.
 *
 * @param body The column.
 */
static void body_center(lv_obj_t *body)
{
    lv_obj_update_layout(body);

    const uint32_t count  = lv_obj_get_child_count(body);
    int32_t        top    = 0;
    int32_t        bottom = 0;
    int32_t        pad    = 0;
    bool           any    = false;

    for ( uint32_t n = 0U; n < count; n++ )
    {
        const lv_obj_t *const child = lv_obj_get_child(body, (int32_t)n);
        const int32_t         y     = lv_obj_get_y(child);
        const int32_t         end   = y + lv_obj_get_height(child);

        if ( (!any) || (y < top) )
        {
            top = y;
        }
        if ( (!any) || (end > bottom) )
        {
            bottom = end;
        }
        any = true;
    }

    const int32_t spare = lv_obj_get_height(body) - (bottom - top);

    if ( any && (0 < spare) )
    {
        pad = spare / LOOK_HALVES;
    }
    if ( lv_obj_get_style_pad_top(body, LV_PART_MAIN) != pad )
    {
        lv_obj_set_style_pad_top(body, pad, LV_PART_MAIN);
    }
}

/**
 * @brief Put an empty page on an LVGL screen: its title, when it has one, and the column under it.
 * @param parent The LVGL screen.
 * @param title  The title; "" for none.
 * @param mode   How its widgets will be drawn: rows stand closer than lines.
 * @param body   Out: the column its widgets go in.
 * @return The page.
 */
static lv_obj_t *page_create(lv_obj_t *parent, const char *title, kode_look_mode_t mode, lv_obj_t **body)
{
    const look_t *const l    = look();
    /* The root and the column are the page frame page_frame() lets a touch through; a new full-glass
     * clickable container joins that list. */
    lv_obj_t *const     root = lv_obj_create(parent);
    int32_t             top  = KUI_SCREEN_TOP;
    int32_t             tall = (int32_t)KODE_CANVAS_BODY_H_BARE;
    int32_t             gap  = (int32_t)KODE_SCREEN_GAP_H;

    lv_obj_remove_style_all(root);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, (int32_t)KBSP_LCD_H_RES, (int32_t)KBSP_LCD_V_RES);
    lv_obj_set_scrollable(root, false);
    if ( '\0' != title[0] )
    {
        lv_obj_t *const head = lv_label_create(root);

        lv_obj_add_style(head, &l->title, LV_PART_MAIN);
        lv_obj_set_align(head, LV_ALIGN_TOP_MID);
        lv_obj_set_y(head, (int32_t)KODE_LOOK_TITLE_Y);
        lv_obj_set_size(head, (int32_t)KODE_LOOK_TITLE_W, lv_font_get_line_height(&kui_font_name));
        lv_label_set_long_mode(head, LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(head, title);
        top  = (int32_t)KODE_LOOK_BODY_Y;
        tall = (int32_t)KODE_LOOK_BODY_H;
    }
    if ( KODE_LOOK_MANY == mode )
    {
        gap = (int32_t)KODE_LOOK_ROW_GAP;
    }

    lv_obj_t *const column = kui_flex_create(root, LV_FLEX_FLOW_COLUMN, gap, 0U, LV_FLEX_ALIGN_START,
                                             LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    kode_look_body_t across;

    kode_look_body(mode, &across);
    lv_obj_set_pos(column, across.x, top);
    lv_obj_set_size(column, across.w, tall);
    lv_obj_set_style_pad_hor(column, across.pad, LV_PART_MAIN);
    lv_obj_set_scroll_dir(column, LV_DIR_VER);
    lv_obj_add_style(column, &kui_style_scrollbar_hidden, LV_PART_SCROLLBAR);
    *body = column;
    return root;
}

/**
 * @brief How the screen kept is drawn.
 * @param s The screen.
 * @return Its mode.
 */
static kode_look_mode_t screen_mode(const screen_t *s)
{
    return kode_look_mode_of(s->flag, s->count);
}

/**
 * @brief Whether widget @p i is on the page: kept, not hidden, not removed.
 * @param s The screen.
 * @param i The widget's place.
 * @return true when it is.
 */
static bool widget_live(const screen_t *s, uint32_t i)
{
    return (i < s->count) && (0U == (s->flag[i] & (KODE_LOOK_WIDGET_HIDDEN | KODE_LOOK_WIDGET_GONE)));
}

/**
 * @brief Whether the widgets that are seen stand in some order other than the one they were made in.
 * @param s The screen.
 * @return true when a seen widget has a layer other than 0.
 */
static bool layers_apart(const screen_t *s)
{
    bool apart = false;

    for ( uint32_t i = 0U; i < s->count; i++ )
    {
        apart = apart || (widget_live(s, i) && (0 != s->layer[i]));
    }
    return apart;
}

/**
 * @brief Build the whole page of a kept screen from what is kept, in place of its last one.
 *
 * Hidden while the calibration's page is up.
 *
 * @param s The screen; LVGL is open and s->scr exists.
 */
static void screen_build(screen_t *s)
{
    if ( NULL != s->root )
    {
        lv_obj_delete(s->root);
    }
    s->mode  = screen_mode(s);
    s->shape = KODE_LOOK_SENTENCE;
    s->name  = NULL;
    (void)memset(s->widget, 0, sizeof(s->widget));
    (void)memset(s->unit_obj, 0, sizeof(s->unit_obj));
    s->root = page_create(s->scr, s->title, s->mode, &s->body);
    uint8_t        order[KODE_WIDGETS_MAX];
    const uint32_t n = kode_look_order(s->layer, s->flag, s->count, order);

    for ( uint32_t k = 0U; k < n; k++ )
    {
        widget_create(s, order[k]);
    }
    body_center(s->body);
    lv_obj_set_hidden(s->root, NULL != s_glass->compass.root);
}

/**
 * @brief Put the widget just kept on the glass: under the others, or with all
 *        of them drawn again when it changes how big they are.
 * @param s The screen; LVGL is open.
 * @param i The widget's place, the last.
 */
static void widget_added(screen_t *s, uint32_t i)
{
    if ( (screen_mode(s) != s->mode) || layers_apart(s) )
    {
        screen_build(s);
    }
    else
    {
        widget_create(s, i);
        body_center(s->body);
    }
}

/**
 * @brief Show what widget @p i now says: in its labels, or with the screen
 *        built again when a text alone stops or starts reading as a number.
 * @param s The screen; LVGL is open.
 * @param i The widget's place.
 */
static void widget_changed(screen_t *s, uint32_t i)
{
    bool same = true;

    if ( !widget_live(s, i) )
    {
        /* off the page: it says what it now holds when it is back on it */
    }
    else if ( ((uint8_t)WIDGET_TEXT == s->kind[i]) && (KODE_LOOK_ONE == s->mode) && (!widget_placed(s, i)) )
    {
        kode_look_text_t t;

        text_look(s, i, &t);
        same = (t.shape == s->shape);
    }
    else
    {
        /* any other widget keeps the screen as it is */
    }
    if ( !widget_live(s, i) )
    {
        /* nothing to show */
    }
    else if ( same )
    {
        widget_say(s, i);
        body_center(s->body);
    }
    else
    {
        screen_build(s);
    }
}

/**
 * @brief The kept screen at @p slot.
 * @param g    The glass.
 * @param slot The slot; KODE_SLOT_NONE for none.
 * @return The screen; NULL when the slot keeps none.
 */
static screen_t *screen_at(const glass_t *g, uint32_t slot)
{
    screen_t *s = NULL;

    if ( KODE_SCREENS_MAX > slot )
    {
        s = g->kept[slot];
    }
    return s;
}

/**
 * @brief Make the glass show what is kept of the calibration's page: up over
 *        the screen on the glass, or down with that screen back.
 * @param g The glass; LVGL is open and the screen on it, if any, is built.
 */
static void compass_show(glass_t *g)
{
    compass_t *const      k    = &g->compass;
    const screen_t *const s    = screen_at(g, g->shown);
    lv_obj_t             *page = NULL;

    if ( NULL != s )
    {
        page = s->root;
    }
    if ( '\0' == k->line[0] )
    {
        if ( NULL != k->root )
        {
            lv_obj_delete(k->root);
            if ( NULL != page )
            {
                lv_obj_set_hidden(page, false);
                body_center(s->body);
            }
        }
        k->root = NULL;
        k->body = NULL;
        k->ask  = NULL;
        k->num  = NULL;
        k->unit = NULL;
    }
    else
    {
        char pct[COMPASS_PCT_BYTES];

        (void)snprintf(pct, sizeof(pct), "%" PRIu32, k->pct);
        if ( NULL == k->root )
        {
            k->root = page_create(lv_screen_active(), COMPASS_TITLE, KODE_LOOK_FEW, &k->body);
            k->ask  = line_create(k->body, KODE_LOOK_FEW);
            k->num  = value_create(k->body, false, &k->unit);
            if ( NULL != page )
            {
                lv_obj_set_hidden(page, true);
            }
        }
        label_say(g, k->ask, k->line, false);
        value_say(k->num, k->unit, KODE_LOOK_FEW, pct, COMPASS_UNIT);
        body_center(k->body);
    }
}

/**
 * @brief Let go of the rows of every list a screen kept.
 * @param s The screen.
 */
static void rows_free(screen_t *s)
{
    for ( uint32_t i = 0U; KODE_WIDGETS_MAX > i; i++ )
    {
        if ( NULL != s->rows[i] )
        {
            khal_free(s->rows[i]);
            s->rows[i] = NULL;
        }
    }
}

/**
 * @brief Keep a new widget under the others and put it on its page once that is built.
 * @param s    The screen.
 * @param r    The request; r->widget is the place it must take.
 * @param kind WIDGET_*.
 */
static void widget_keep(screen_t *s, KodeScreenReqEvt const *r, uint8_t kind)
{
    const uint32_t i = r->widget;

    if ( (i == s->count) && (KODE_WIDGETS_MAX > i) )
    {
        (void)memcpy(s->text[i], r->text, sizeof(s->text[i]));
        s->text[i][KODE_SCREEN_TEXT_MAX - 1U] = '\0';
        (void)memset(s->unit[i], 0, sizeof(s->unit[i]));
        if ( (uint8_t)WIDGET_VALUE == kind )
        {
            /* The unit follows the number's NUL, inside the request. */
            const size_t from = strlen(s->text[i]) + 1U;

            for ( size_t n = 0U; ((from + n) < KODE_SCREEN_TEXT_MAX) && ((n + 1U) < sizeof(s->unit[i]))
                                && ('\0' != r->text[from + n]); n++ )
            {
                s->unit[i][n] = r->text[from + n];
            }
        }
        s->value[i] = 0;
        s->lo[i]    = 0;
        s->hi[i]    = 0;
        s->icon[i]  = NULL;
        if ( (uint8_t)WIDGET_SWITCH == kind )
        {
            /* The app's side sent 0 or 1. */
            s->value[i] = r->num[0];
        }
        else if ( ((uint8_t)WIDGET_SLIDER == kind) || ((uint8_t)WIDGET_PROGRESS == kind) )
        {
            /* The app's side held the value between the ends. */
            s->lo[i]    = r->num[0];
            s->hi[i]    = r->num[1];
            s->value[i] = r->num[2];
        }
        else if ( (uint8_t)WIDGET_ICON == kind )
        {
            /* The kit's const row of images, not the app's state: the app's side found it by name. */
            /* cppcheck-suppress misra-c2012-11.5 ; the request carries kui_glyph_row(), an array of image pointers */
            s->icon[i] = (const lv_image_dsc_t *const *)r->glyphs;
        }
        else if ( (uint8_t)WIDGET_LIST == kind )
        {
            s->value[i] = -1;
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a list's rows */
            s->rows[i] = (list_rows_t *)khal_alloc_psram(SCREEN_ALLOC_ALIGN, sizeof(list_rows_t));
            if ( NULL == s->rows[i] )
            {
                KLOG_E(TAG, "no memory for the rows of list %" PRIu32 "; they are dropped", i);
            }
        }
        else
        {
            /* no value */
        }
        s->kind[i]  = kind;
        s->color[i] = WIDGET_COLOR_KIT;
        s->flag[i]  = 0U;
        s->layer[i] = 0;
        s->size_w[i] = 0;
        s->size_h[i] = 0;
        s->count++;
        if ( NULL != s->body )
        {
            widget_added(s, i);
        }
    }
    else
    {
        KLOG_W(TAG, "widget %" PRIu32 " is not the next one; dropped", i);
    }
}

/**
 * @brief Keep a new canvas or image under the others and put it on its page once that is built.
 * @param s    The screen.
 * @param r    The request; r->widget is the place it must take, r->num[0] its screen.
 * @param kind WIDGET_CANVAS or WIDGET_IMAGE.
 */
static void canvas_keep(screen_t *s, KodeScreenReqEvt const *r, uint8_t kind)
{
    const uint32_t i = r->widget;

    if ( (i == s->count) && (KODE_WIDGETS_MAX > i) )
    {
        s->buf[i] = kode_canvasbuf_get(s->slot, (uint32_t)r->num[0], i);
        if ( NULL == s->buf[i] )
        {
            KLOG_W(TAG, "widget %" PRIu32 " has no pixels; it stays empty", i);
        }
        s->kind[i]  = kind;
        s->color[i] = WIDGET_COLOR_KIT;
        s->flag[i]  = KODE_LOOK_WIDGET_PIXELS;
        s->layer[i] = 0;
        s->size_w[i] = 0;
        s->size_h[i] = 0;
        s->widget[i] = NULL;
        s->count++;
        if ( NULL != s->body )
        {
            widget_added(s, i);
        }
    }
    else
    {
        KLOG_W(TAG, "widget %" PRIu32 " is not the next one; dropped", i);
    }
}

/**
 * @brief Invalidate each canvas a draw marked since the last pass, once.
 * @param s The screen.
 */
static void canvases_invalidate(const screen_t *s)
{
    for ( uint32_t i = 0U; i < s->count; i++ )
    {
        kode_canvasbuf_t *const b = s->buf[i];

        if ( ((uint8_t)WIDGET_CANVAS == s->kind[i]) && (NULL != b) && (NULL != s->widget[i])
            && kode_canvasbuf_take_dirty(b) )
        {
            (void)lv_obj_invalidate(s->widget[i]);
        }
    }
}

/**
 * @brief The next character of a text.
 * @param t   The text.
 * @param end Where it ends (the byte after the last).
 * @param i   In: where the character starts; out: where the next one does.
 * @return The code point; UTF8_BAD for bytes that are no character.
 */
static uint32_t utf8_next(const char *t, size_t end, size_t *i)
{
    const uint32_t b0    = (uint8_t)t[*i];
    uint32_t       cp    = b0;
    uint32_t       extra = 0U;

    if ( UTF8_ASCII_MAX > b0 )
    {
        extra = 0U;
    }
    else if ( (b0 & UTF8_LEAD2_MASK) == UTF8_LEAD2_MARK )
    {
        cp    = b0 & UTF8_LEAD2_DATA;
        extra = 1U;
    }
    else if ( (b0 & UTF8_LEAD3_MASK) == UTF8_LEAD3_MARK )
    {
        cp    = b0 & UTF8_LEAD3_DATA;
        extra = 2U;
    }
    else if ( (b0 & UTF8_LEAD4_MASK) == UTF8_LEAD4_MARK )
    {
        cp    = b0 & UTF8_LEAD4_DATA;
        extra = 3U;
    }
    else
    {
        cp = UTF8_BAD;
    }
    *i += 1U;
    for ( uint32_t n = 0U; n < extra; n++ )
    {
        if ( (*i >= end) || (((uint32_t)(uint8_t)t[*i] & UTF8_CONT_MASK) != UTF8_CONT_BITS) )
        {
            cp = UTF8_BAD;
            break;
        }
        cp = (cp << UTF8_DATA_BITS) | ((uint32_t)(uint8_t)t[*i] & UTF8_DATA_MASK);
        *i += 1U;
    }
    return cp;
}

/**
 * @brief The width of a line of text in the kit's body font.
 * @param line The line.
 * @param n    Its bytes, without the new-line.
 * @return Pixels, the glyphs' advances with their kerning.
 */
static int32_t line_width(const char *line, size_t n)
{
    int32_t width = 0;
    size_t  i     = 0U;

    while ( i < n )
    {
        const uint32_t letter = utf8_next(line, n, &i);
        size_t         peek   = i;
        uint32_t       next   = 0U;
        lv_font_glyph_dsc_t g;

        if ( i < n )
        {
            next = utf8_next(line, n, &peek);
        }
        if ( lv_font_get_glyph_dsc(&kui_font_body, &g, letter, next) )
        {
            width += (int32_t)g.adv_w;
        }
    }
    return width;
}

/** @brief The block one glyph's coverage is unpacked into, one for all glyphs. */
typedef struct {
    uint8_t *px;     /**< w * h bytes of PSRAM; NULL when there is none.       */
    uint32_t w;      /**< Widest glyph box of the body font.                   */
    uint32_t h;      /**< Tallest.                                             */
} cover_t;

/** @brief The coverage block; taken by prepare(), then the Active Object's thread alone uses it. */
static cover_t s_cover;

/**
 * @brief Whether the body font and its fallbacks are fonts of plain bitmaps this code unpacks.
 * @return true when every one of them is.
 */
static bool fonts_plain(void)
{
    bool ok = true;

    for ( const lv_font_t *f = &kui_font_body; (NULL != f) && ok; f = f->fallback )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a font whose bitmaps are lv_font_get_bitmap_fmt_txt()'s keeps an lv_font_fmt_txt_dsc_t */
        const lv_font_fmt_txt_dsc_t *const d = (const lv_font_fmt_txt_dsc_t *)f->dsc;

        ok = (0U != f->static_bitmap) && (f->get_glyph_bitmap == &lv_font_get_bitmap_fmt_txt)
             && (NULL != d) && ((uint32_t)d->bitmap_format == (uint32_t)LV_FONT_FMT_TXT_PLAIN);
    }
    return ok;
}

/**
 * @brief Take the block for glyph coverage, in the caller's task.
 *
 * Sized for the biggest glyph box the body font and its fallbacks hold, found
 * in their tables with no LVGL state, so text written before the panel is up,
 * and before lv_init(), draws. Fonts this code cannot unpack, or with no glyph,
 * leave no block: the screen goes on and a text on a canvas fails "could not be drawn".
 *
 * @return false when PSRAM has no room for it.
 */
static bool cover_prepare(void)
{
    bool ok = true;

    if ( NULL == s_cover.px )
    {
        if ( fonts_plain() )
        {
            s_cover.w = 0U;
            s_cover.h = 0U;
            for ( uint32_t cp = 0U; GLYPH_SCAN_MAX >= cp; cp++ )
            {
                lv_font_glyph_dsc_t g;

                if ( lv_font_get_glyph_dsc(&kui_font_body, &g, cp, 0U) )
                {
                    if ( g.box_w > s_cover.w )
                    {
                        s_cover.w = g.box_w;
                    }
                    if ( g.box_h > s_cover.h )
                    {
                        s_cover.h = g.box_h;
                    }
                }
            }
            if ( (s_cover.w * s_cover.h) == 0U )
            {
                KLOG_E(TAG, "the body font has no glyph; text on a canvas is dropped");
            }
            else
            {
                /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is bytes */
                s_cover.px = (uint8_t *)khal_alloc_psram(COVER_ALIGN, (size_t)s_cover.w * s_cover.h);
                ok         = (NULL != s_cover.px);
            }
        }
        else
        {
            KLOG_E(TAG, "the body font is not plain bitmaps; text on a canvas is dropped");
        }
    }
    return ok;
}

/**
 * @brief Unpack a glyph's packed bits to eight-bit coverage, rows tight.
 *
 * A glyph with no stride has its rows packed one after the other; with one,
 * each row starts on a byte.
 *
 * @param g   The glyph, found in the font.
 * @param raw Its bitmap, as the font stores it.
 * @param bpp Bits per pixel: 1, 2, 4 or 8.
 */
static void cover_unpack(const lv_font_glyph_dsc_t *g, const uint8_t *raw, uint32_t bpp)
{
    const uint32_t top = (1U << bpp) - 1U;

    for ( uint32_t row = 0U; row < g->box_h; row++ )
    {
        for ( uint32_t col = 0U; col < g->box_w; col++ )
        {
            uint32_t bit = ((row * g->box_w) + col) * bpp;

            if ( 0U != g->stride )
            {
                bit = (row * g->stride * COVER_BYTE_BITS) + (col * bpp);
            }
            const uint32_t from = COVER_BYTE_BITS - bpp - (bit % COVER_BYTE_BITS);
            const uint32_t v    = ((uint32_t)raw[bit / COVER_BYTE_BITS] >> from) & top;

            s_cover.px[(row * g->box_w) + col] = (uint8_t)((v * COVER_FULL) / top);
        }
    }
}

/** @brief What a text is written into: a canvas in a colour, a label's mask, or nothing, to measure its ink. */
typedef struct {
    kode_canvasbuf_t *b;     /**< The canvas; NULL for a mask or a measure.       */
    kode_color_t      color; /**< The canvas's colour.                            */
    uint8_t          *mask;  /**< The mask, w * h bytes; NULL for a canvas or a measure. */
    uint32_t          w;     /**< The mask's width.                               */
    uint32_t          h;     /**< Its height.                                     */
    int32_t           x0;    /**< A measure: the box's left edge; 0 or less.      */
    int32_t           y0;    /**< Its top edge; 0 or less.                        */
    int32_t           x1;    /**< Its right edge, past the last column.           */
    int32_t           y1;    /**< Its bottom edge, past the last row.             */
} ink_t;

/**
 * @brief Find the next line of a text.
 * @param text The text, NUL-terminated within KODE_SCREEN_TEXT_MAX bytes.
 * @param from Where the line starts.
 * @param to   Out: where it ends, at its new-line, its NUL or the limit.
 * @return true when another line follows it, at @p to + 1.
 */
static bool line_next(const char *text, size_t from, size_t *to)
{
    size_t end = from;

    while ( (KODE_SCREEN_TEXT_MAX > end) && ('\0' != text[end]) && (TEXT_NEWLINE != text[end]) )
    {
        end++;
    }
    *to = end;
    return (KODE_SCREEN_TEXT_MAX > end) && (TEXT_NEWLINE == text[end]);
}

/**
 * @brief Lay the coverage block's glyph into a mask, the stronger coverage
 *        kept where glyphs meet, cut at the mask's edges.
 * @param k  The mask.
 * @param gx Column of the glyph's box.
 * @param gy Row of the glyph's box.
 * @param w  The box's width.
 * @param h  Its height.
 */
static void cover_mask(const ink_t *k, int32_t gx, int32_t gy, uint32_t w, uint32_t h)
{
    for ( uint32_t row = 0U; row < h; row++ )
    {
        const int32_t y = gy + (int32_t)row;

        if ( (0 <= y) && (y < (int32_t)k->h) )
        {
            for ( uint32_t col = 0U; col < w; col++ )
            {
                const int32_t x = gx + (int32_t)col;

                if ( (0 <= x) && (x < (int32_t)k->w) )
                {
                    uint8_t *const at = &k->mask[((uint32_t)y * k->w) + (uint32_t)x];
                    const uint8_t  v  = s_cover.px[(row * w) + col];

                    if ( v > *at )
                    {
                        *at = v;
                    }
                }
            }
        }
    }
}

/**
 * @brief Widen a measure's box to take a span.
 * @param k  The measure.
 * @param x0 The span's left edge.
 * @param y0 Its top edge.
 * @param x1 Its right edge, past the last column.
 * @param y1 Its bottom edge, past the last row.
 */
static void ink_take(ink_t *k, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if ( x0 < k->x0 )
    {
        k->x0 = x0;
    }
    if ( y0 < k->y0 )
    {
        k->y0 = y0;
    }
    if ( x1 > k->x1 )
    {
        k->x1 = x1;
    }
    if ( y1 > k->y1 )
    {
        k->y1 = y1;
    }
}

/**
 * @brief Write one glyph's coverage, or take its box into a measure.
 * @param k     Where.
 * @param g     The glyph, found in the font.
 * @param pen_x Column where the glyph's advance starts.
 * @param top   Row of the line's top.
 */
static void glyph_blend(ink_t *k, lv_font_glyph_dsc_t *g, int32_t pen_x, int32_t top)
{
    const uint32_t bpp = (uint32_t)g->format;
    const bool     fits = (0U < g->box_w) && (0U < g->box_h) && (g->box_w <= s_cover.w)
                          && (g->box_h <= s_cover.h);
    const bool     packed = (1U == bpp) || (2U == bpp) || (4U == bpp) || (8U == bpp);
    const int32_t  gx     = pen_x + g->ofs_x;
    const int32_t  gy     = top + (kui_font_body.line_height - kui_font_body.base_line) - (int32_t)g->box_h
                            - g->ofs_y;

    if ( (NULL == k->b) && (NULL == k->mask) )
    {
        /* A measure: the ink as the font places it, past the advance or above the line too. */
        if ( fits && packed )
        {
            ink_take(k, gx, gy, gx + (int32_t)g->box_w, gy + (int32_t)g->box_h);
        }
    }
    else if ( fits && packed )
    {
        /* The bits as the font keeps them: no draw buffer, no LVGL state. */
        /* cppcheck-suppress misra-c2012-11.5 ; a plain font's bitmap is bytes, returned as void * */
        const uint8_t *const raw = lv_font_get_glyph_static_bitmap(g);

        if ( NULL != raw )
        {
            cover_unpack(g, raw, bpp);
            if ( NULL != k->b )
            {
                (void)kode_canvasbuf_blend_mask(k->b, gx, gy, s_cover.px, g->box_w, g->box_w, g->box_h,
                                                k->color);
            }
            else
            {
                cover_mask(k, gx, gy, g->box_w, g->box_h);
            }
        }
    }
    else
    {
        /* a glyph this code does not unpack */
    }
}

/**
 * @brief Write one line of text, or measure it.
 * @param k     Where.
 * @param line  The line.
 * @param n     Its bytes, without the new-line.
 * @param x     Column the alignment is measured from.
 * @param top   Row of the line's top.
 * @param align Where x sits on the line.
 */
static void line_draw(ink_t *k, const char *line, size_t n, int32_t x, int32_t top, kode_align_t align)
{
    const int32_t width = line_width(line, n);
    int32_t       pen   = x;
    size_t        i     = 0U;

    if ( KODE_ALIGN_CENTER == align )
    {
        pen = x - (width / 2);
    }
    else if ( KODE_ALIGN_RIGHT == align )
    {
        pen = x - width;
    }
    else
    {
        /* left: the pen starts at x */
    }
    if ( (NULL == k->b) && (NULL == k->mask) )
    {
        /* The advances count with the ink: a space is part of the label. */
        ink_take(k, pen, top, pen + width, top + lv_font_get_line_height(&kui_font_body));
    }
    while ( i < n )
    {
        const uint32_t letter = utf8_next(line, n, &i);
        size_t         peek   = i;
        uint32_t       next   = 0U;
        lv_font_glyph_dsc_t g;

        if ( i < n )
        {
            next = utf8_next(line, n, &peek);
        }
        if ( lv_font_get_glyph_dsc(&kui_font_body, &g, letter, next) )
        {
            glyph_blend(k, &g, pen, top);
            pen += (int32_t)g.adv_w;
        }
    }
}

/**
 * @brief Write a text a line at a time, or measure it.
 * @param k     Where.
 * @param text  The text, NUL-terminated within KODE_SCREEN_TEXT_MAX bytes.
 * @param x     Column the alignment is measured from.
 * @param y     Row of the first line's top.
 * @param align Where x sits on each line.
 */
static void text_write(ink_t *k, const char *text, int32_t x, int32_t y, kode_align_t align)
{
    int32_t top  = y;
    size_t  from = 0U;
    bool    more = true;

    while ( more )
    {
        size_t to = from;

        more = line_next(text, from, &to);
        line_draw(k, &text[from], to - from, x, top, align);
        from = to + 1U;
        top += lv_font_get_line_height(&kui_font_body);
    }
}

/**
 * @brief Write a text on a canvas, a line at a time.
 * @param s The kept screen at the request's slot; NULL for none.
 * @param r The request: the canvas's whole number in widget, x, y, colour and alignment in num.
 */
static void text_request(screen_t *s, KodeScreenReqEvt const *r)
{
    uint32_t          place = 0U;
    uint32_t          gen   = 0U;
    bool              drawn = false;
    kode_canvasbuf_t *b     = NULL;

    if ( kode_stage_node_split(r->widget, NULL, NULL, NULL) )
    {
        /* A stage canvas: its pixels are found by its handle. */
        b = kode_canvasbuf_find(r->widget);
    }
    else if ( kode_node_split(r->widget, NULL, &gen, &place) && (NULL != s) && (gen == s->gen) && (1U <= place)
              && (place <= s->count) && ((uint8_t)WIDGET_CANVAS == s->kind[place - 1U]) )
    {
        b = s->buf[place - 1U];
    }
    else
    {
        /* no canvas */
    }
    if ( (NULL != b) && (NULL != s_cover.px) )
    {
        const uint32_t     shade = (uint32_t)r->num[2];
        const uint32_t     side  = shade >> KODE_TEXT_ALIGN_SHIFT;
        const kode_align_t align = (kode_align_t)side;
        ink_t              k     = { b, shade & KODE_TEXT_RGB_MASK, NULL, 0U, 0U, 0, 0, 0, 0 };

        text_write(&k, r->text, r->num[0], r->num[1], align);
        drawn = true;
    }
    else
    {
        KLOG_W(TAG, "no canvas %" PRIu32 " or no text block to write on; dropped", r->widget);
    }
    /* Drawn or dropped, the caller is waiting, and is told which. */
    kode_widget_text_done((uint32_t)r->num[3], drawn);
}

/**
 * @brief Give a stage label the mask of its new text.
 *
 * The glyphs come from the body font's own bitmaps, unpacked as a text on a
 * canvas is: no LVGL object and no draw pass, so no screen of LVGL's moves.
 * The mask is the box of the lines' advances and of every glyph's ink, ink
 * left of or above the text's origin included; its corner's offset from the
 * origin goes with it, so the text stays where the app put it. A text with
 * no glyph and no advance takes the mask off. One whose mask is larger than
 * the accelerator reads, or has no PSRAM, is refused with the mask's size.
 *
 * @param g    The glass.
 * @param h    The screen's stage; NULL for none.
 * @param node The label's handle.
 * @param text The text, NUL-terminated within KODE_SCREEN_TEXT_MAX bytes.
 */
static void label_text(glass_t *g, kode_stage_screen_t *h, uint32_t node, const char *text)
{
    ink_t box = { NULL, 0U, NULL, 0U, 0U, 0, 0, 0, 0 };

    if ( !kode_stage_screen_is_label(h, node) )
    {
        /* A label removed since, or of a stage gone: dropped as any change to it is. */
        KLOG_D(TAG, "the text of label %08" PRIx32 " finds no label; dropped", node);
    }
    else if ( NULL == s_cover.px )
    {
        kode_glass_stage_refuse(&g->st, KODE_STAGE_REFUSED_NODE);
    }
    else
    {
        text_write(&box, text, 0, 0, KODE_ALIGN_LEFT);
        const int32_t  wide = box.x1 - box.x0;
        const int32_t  high = box.y1 - box.y0;
        const uint32_t w    = (uint32_t)wide;
        const uint32_t tall = (uint32_t)high;
        kode_status_t  st   = KODE_OK;

        if ( (0U == w) || (0U == tall) )
        {
            st = kode_stage_screen_label(h, node, NULL, 0U, 0U, 0, 0);
        }
        else if ( !kode_stage_tex_ok(w, tall) )
        {
            kode_glass_stage_refuse_text(&g->st, w, tall, false);
        }
        else
        {
            /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the mask is bytes */
            uint8_t *const mask = (uint8_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, (size_t)w * tall);

            if ( NULL == mask )
            {
                kode_glass_stage_refuse_text(&g->st, w, tall, true);
            }
            else
            {
                ink_t k = { NULL, 0U, mask, w, tall, 0, 0, 0, 0 };

                /* Blank from the allocator. The pen starts where the ink left of the origin fits. */
                text_write(&k, text, -box.x0, -box.y0, KODE_ALIGN_LEFT);
                st = kode_stage_screen_label(h, node, mask, w, tall, box.x0, box.y0);
            }
        }
        if ( (KODE_OK != st) && (KODE_ERROR != st) )
        {
            KLOG_D(TAG, "the mask of label %08" PRIx32 " is refused (status %d)", node, (int)st);
            kode_glass_stage_refuse(&g->st, KODE_STAGE_REFUSED_NODE);
        }
    }
}

/**
 * @brief Take the picture's object off a screen's LVGL screen, before the
 *        texture it draws can go.
 * @param s The screen.
 */
static void background_hide(screen_t *s)
{
    if ( NULL != s->bg_obj )
    {
        lv_obj_delete(s->bg_obj);
        s->bg_obj = NULL;
    }
}

/**
 * @brief Draw a screen's background on its LVGL screen: the colour, and the
 *        picture in the middle over it, behind the page. A screen whose
 *        stage draws the glass has none: the stage is under its widgets.
 *
 * The picture is the stage's background texture (kode_stage_screen_bg_pic()),
 * read in place: the page and the stage show one block.
 *
 * @param s The screen; its LVGL screen exists.
 */
static void background_show(screen_t *s)
{
    const bool                staged = (NULL != s_glass) && (s_glass->clear == s);
    const kstage_tex_t *const pic    = kode_stage_screen_bg_pic(s->stage);

    background_hide(s);
    if ( staged )
    {
        lv_obj_set_style_bg_opa(s->scr, LV_OPA_TRANSP, LV_PART_MAIN);
    }
    else
    {
        (void)lv_obj_remove_local_style_prop(s->scr, LV_STYLE_BG_OPA, LV_PART_MAIN);
    }
    if ( s->bg_color_set )
    {
        lv_obj_set_style_bg_color(s->scr, lv_color_hex(s->bg_color), LV_PART_MAIN);
    }
    else
    {
        (void)lv_obj_remove_local_style_prop(s->scr, LV_STYLE_BG_COLOR, LV_PART_MAIN);
    }
    if ( (NULL != pic) && !staged )
    {
        lv_obj_t *const   cv  = lv_canvas_create(s->scr);
        lv_color_format_t fmt = LV_COLOR_FORMAT_ARGB8888;

        /* An opaque file a sprite read first is held as RGB565; BGRA8888 is LVGL's ARGB8888 in memory. */
        if ( KSTAGE_FMT_RGB565 == pic->fmt )
        {
            fmt = LV_COLOR_FORMAT_RGB565;
        }
        lv_canvas_set_buffer(cv, pic->pixels, (int32_t)pic->w, (int32_t)pic->h, fmt);
        lv_obj_set_scrollable(cv, false);
        lv_obj_set_clickable(cv, false);
        lv_obj_align(cv, LV_ALIGN_CENTER, 0, 0);
        lv_obj_move_to_index(cv, 0);
        s->bg_obj = cv;
    }
}

/**
 * @brief Take a screen's background colour away; its picture went with its stage.
 * @param s The screen.
 */
static void background_reset(screen_t *s)
{
    background_hide(s);
    s->bg_color_set = false;
    s->bg_color     = 0U;
    if ( NULL != s->scr )
    {
        background_show(s);
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_BACKGROUND: a colour, which takes the picture away.
 *
 * The picture is the stage's background texture (KODE_SCREEN_OP_STAGE_BG):
 * the page's object goes first, then the texture it drew.
 *
 * @param s The kept screen; NULL when the slot keeps none.
 * @param r The request: its generation in num[0], the colour in num[1].
 */
static void background_request(screen_t *s, KodeScreenReqEvt const *r)
{
    if ( (NULL == s) || ((uint32_t)r->num[0] != s->gen) )
    {
        KLOG_W(TAG, "no screen to take the background; dropped");
    }
    else
    {
        background_hide(s);
        s->bg_color     = (uint32_t)r->num[1] & KODE_TEXT_RGB_MASK;
        s->bg_color_set = true;
        /* The stage's first layer, and no picture over it. */
        (void)kode_stage_screen_bg_rgb(s->stage, s->bg_color);
        (void)kode_stage_screen_bg_tex(s->stage, KSTAGE_TEX_NONE);
        if ( NULL != s->scr )
        {
            background_show(s);
        }
    }
}

/**
 * @brief The kept screen at @p slot, its slot's block cleared and kept when
 *        the slot keeps none yet.
 * @param g    The glass.
 * @param slot The slot, below KODE_SCREENS_MAX.
 * @return The screen.
 */
static screen_t *screen_take(glass_t *g, uint32_t slot)
{
    screen_t *s = g->kept[slot];

    if ( NULL == s )
    {
        s = g->block[slot];
        (void)memset(s, 0, sizeof(*s));
        s->slot       = slot;
        g->kept[slot] = s;
    }
    return s;
}

/**
 * @brief Free a screen's stage, the glass forgetting it drew it, and give its
 *        background back.
 * @param s The kept screen.
 */
static void screen_stage_free(screen_t *s)
{
    /* The picture's object draws the stage's background texture: it goes first. */
    background_hide(s);
    if ( NULL != s_glass )
    {
        kode_glass_stage_forget(&s_glass->st, s->stage);
        if ( s_glass->clear == s )
        {
            s_glass->clear = NULL;
        }
    }
    kode_stage_screen_free(s->stage);
    s->stage = NULL;
}

/**
 * @brief Start a kept screen over as the request describes it: its title and
 *        generation, no widget, and the stage holder it carries.
 * @param s The screen.
 * @param r The request: the title in text, the generation in num[0], the holder in stage.
 */
static void screen_start(screen_t *s, KodeScreenReqEvt const *r)
{
    rows_free(s);
    screen_stage_free(s);
    s->stage = r->stage;
    background_reset(s);
    (void)memcpy(s->title, r->text, sizeof(s->title));
    s->title[KODE_SCREEN_TEXT_MAX - 1U] = '\0';
    s->gen   = (uint32_t)r->num[0];
    s->count = 0U;
}

/**
 * @brief Put a kept screen on the glass: its LVGL screen made and its page
 *        built the first time, the calibration's page over it while that is up.
 * @param g The glass; LVGL is open.
 * @param s The screen.
 */
static void screen_glass(glass_t *g, screen_t *s)
{
    lv_obj_t *const sheet = g->compass.root;

    if ( NULL == s->scr )
    {
        s->scr = lv_obj_create(NULL);
        lv_obj_add_style(s->scr, &kui_style_screen, LV_PART_MAIN);
        background_show(s);
        screen_build(s);
    }
    lv_obj_set_hidden(s->root, NULL != sheet);
    if ( NULL != sheet )
    {
        lv_obj_set_parent(sheet, s->scr);
    }
    lv_screen_load(s->scr);
}

/**
 * @brief Say that the glass changed screen: the one it left is hidden, then
 *        the one it took is shown; nothing when it is the same screen.
 * @param left_slot The slot the glass showed, KODE_SLOT_NONE for none.
 * @param left_gen  That screen's generation.
 * @param slot      The slot it shows now.
 * @param gen       That screen's generation.
 */
static void glass_turned(uint32_t left_slot, uint32_t left_gen, uint32_t slot, uint32_t gen)
{
    if ( (left_slot != slot) || (left_gen != gen) )
    {
        if ( KODE_SLOT_NONE != left_slot )
        {
            (void)kode_event_push_node(KODE_EVENT_SCREEN_HIDDEN,
                                       kode_node_make(left_slot, left_gen, KODE_NODE_PLACE_ROOT), 0);
        }
        (void)kode_event_push_node(KODE_EVENT_SCREEN_SHOWN, kode_node_make(slot, gen, KODE_NODE_PLACE_ROOT), 0);
    }
}

/**
 * @brief The generation of the screen on the glass.
 * @param g The glass.
 * @return It; 0 when the glass shows none.
 */
static uint32_t shown_gen(const glass_t *g)
{
    const screen_t *const s   = screen_at(g, g->shown);
    uint32_t              gen = 0U;

    if ( NULL != s )
    {
        gen = s->gen;
    }
    return gen;
}

/**
 * @brief kode_screen_new(): the screen at the request's slot starts over as a
 *        new one and goes on the glass, and what the slot held is let go.
 * @param g The glass.
 * @param r The request.
 */
static void screen_new(glass_t *g, KodeScreenReqEvt const *r)
{
    screen_t *const s         = screen_take(g, r->slot);
    const uint32_t  left      = s->gen;
    const uint32_t  left_slot = g->shown;
    const uint32_t  left_gen  = shown_gen(g);

    screen_start(s, r);
    g->shown = r->slot;
    glass_turned(left_slot, left_gen, r->slot, s->gen);
    if ( g->open )
    {
        if ( NULL != s->scr )
        {
            screen_build(s);
        }
        screen_glass(g, s);
    }
    /* The old screen's lv_canvas objects are deleted: its pixels go. */
    kode_canvasbuf_retire(r->slot, left);
    (void)memset(s->buf, 0, sizeof(s->buf));
}

/**
 * @brief Keep a new screen at the request's slot, not shown.
 * @param g The glass.
 * @param r The request.
 */
static void screen_make(glass_t *g, KodeScreenReqEvt const *r)
{
    if ( NULL != screen_at(g, r->slot) )
    {
        KLOG_W(TAG, "screen %" PRIu32 " is kept already; dropped", (uint32_t)r->slot);
        kode_stage_screen_free(r->stage);
    }
    else
    {
        screen_start(screen_take(g, r->slot), r);
    }
}

/**
 * @brief Put the screen at @p slot on the glass; the one it replaces stays kept.
 * @param g    The glass.
 * @param slot The slot.
 */
static void screen_show(glass_t *g, uint32_t slot)
{
    screen_t *const s = screen_at(g, slot);

    if ( NULL == s )
    {
        KLOG_W(TAG, "no screen %" PRIu32 " to show; dropped", slot);
    }
    else
    {
        const uint32_t left_slot = g->shown;
        const uint32_t left_gen  = shown_gen(g);

        g->shown = slot;
        glass_turned(left_slot, left_gen, slot, s->gen);
        if ( g->open )
        {
            screen_glass(g, s);
        }
    }
}

/**
 * @brief Let the screen at @p slot go: its LVGL screen, its pixels and its memory.
 * @param g    The glass.
 * @param slot The slot; not the one on the glass.
 */
static void screen_remove(glass_t *g, uint32_t slot)
{
    screen_t *const s = screen_at(g, slot);

    if ( (NULL == s) || (g->shown == slot) )
    {
        KLOG_W(TAG, "screen %" PRIu32 " is not kept, or is on the glass; not removed", slot);
    }
    else
    {
        if ( NULL != s->scr )
        {
            lv_obj_delete(s->scr);
            s->bg_obj = NULL;
        }
        /* Its lv_canvas objects are deleted: its pixels go. */
        kode_canvasbuf_retire(slot, s->gen);
        rows_free(s);
        screen_stage_free(s);
        g->kept[slot] = NULL;
    }
}

/**
 * @brief Keep what a KODE_SCREEN_OP_NODE asks: a widget hidden or shown, its layer, its place or size, or its removal.
 *
 * Nothing is drawn: node_settle() lays the page out again.
 *
 * @param s The kept screen.
 * @param r The request: the widget's place in widget, KODE_NODE_PROP_* in num[0], the value in num[1].
 * @return true when the screen changed; false when the request was dropped.
 */
static bool node_set(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i       = r->widget;
    const uint32_t prop    = (uint32_t)r->num[0];
    bool           applied = true;

    if ( (i >= s->count) || (0U != (s->flag[i] & KODE_LOOK_WIDGET_GONE)) )
    {
        KLOG_W(TAG, "no widget %" PRIu32 " for property %" PRIu32 "; dropped", i, prop);
        applied = false;
    }
    else if ( KODE_NODE_PROP_VISIBLE == prop )
    {
        if ( 0 != r->num[1] )
        {
            s->flag[i] &= (uint8_t)~KODE_LOOK_WIDGET_HIDDEN;
        }
        else
        {
            s->flag[i] |= KODE_LOOK_WIDGET_HIDDEN;
        }
    }
    else if ( KODE_NODE_PROP_LAYER == prop )
    {
        s->layer[i] = r->num[1];
    }
    else if ( KODE_NODE_PROP_REMOVE == prop )
    {
        s->flag[i] |= KODE_LOOK_WIDGET_GONE;
    }
    else if ( KODE_NODE_PROP_POSITION == prop )
    {
        s->place_x[i] = r->num[1];
        s->place_y[i] = r->num[2];
        s->flag[i]   |= KODE_LOOK_WIDGET_PLACED;
    }
    else if ( KODE_NODE_PROP_SIZE == prop )
    {
        s->size_w[i] = r->num[1];
        s->size_h[i] = r->num[2];
    }
    else
    {
        KLOG_W(TAG, "unknown node property %" PRIu32 "; dropped", prop);
        applied = false;
    }
    return applied;
}

/**
 * @brief Lay a screen out again after node_set(), so what is seen counts for
 *        the look and the layers are in front of one another; a removed
 *        widget's object goes with the page, then its pixels.
 * @param s The kept screen.
 */
static void node_settle(screen_t *s)
{
    if ( NULL != s->body )
    {
        screen_build(s);
    }
    for ( uint32_t i = 0U; i < s->count; i++ )
    {
        if ( (0U != (s->flag[i] & KODE_LOOK_WIDGET_GONE)) && (NULL != s->buf[i]) )
        {
            /* Its object went with the page: the pixels can go. */
            s->buf[i] = NULL;
            kode_canvasbuf_retire_one(s->slot, s->gen, i);
        }
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_NODE: hide or show a widget, set its layer, place or size it, or remove it.
 * @param s The kept screen.
 * @param r The request.
 */
static void node_request(screen_t *s, KodeScreenReqEvt const *r)
{
    if ( node_set(s, r) )
    {
        node_settle(s);
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_ROW: keep a row at the end of a list and show it.
 * @param s The kept screen.
 * @param r The request: the list's place in widget, the row's number in num[0], its text.
 */
static void row_request(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i = r->widget;

    if ( (i < s->count) && (0U == (s->flag[i] & KODE_LOOK_WIDGET_GONE)) && ((uint8_t)WIDGET_LIST == s->kind[i])
         && (NULL != s->rows[i]) && (KODE_LIST_ROWS_MAX > s->rows[i]->count)
         && ((uint32_t)r->num[0] == s->rows[i]->count) )
    {
        list_rows_t *const rows = s->rows[i];

        (void)memcpy(rows->text[rows->count], r->text, sizeof(rows->text[rows->count]));
        rows->text[rows->count][KODE_SCREEN_TEXT_MAX - 1U] = '\0';
        rows->count++;
        if ( NULL != s->body )
        {
            widget_changed(s, i);
        }
    }
    else
    {
        KLOG_W(TAG, "no list %" PRIu32 " to take row %" PRId32 "; dropped", i, r->num[0]);
    }
}

/**
 * @brief Apply a KODE_SCREEN_OP_VALUE_SET: give a widget with a value the one the app set.
 *
 * The app's side sent the value as the widget takes it: a switch's 0 or 1, a
 * slider's or a progress bar's number between its ends, a list's row between
 * -1 and its last. The app's copy is set to it too, and nothing is sent.
 *
 * @param s The kept screen.
 * @param r The request: the widget's place in widget, the value in num[0].
 */
static void value_request(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i = r->widget;

    if ( (i < s->count) && (0U == (s->flag[i] & KODE_LOOK_WIDGET_GONE))
         && (((uint8_t)WIDGET_SWITCH == s->kind[i]) || ((uint8_t)WIDGET_SLIDER == s->kind[i])
             || ((uint8_t)WIDGET_PROGRESS == s->kind[i]) || ((uint8_t)WIDGET_LIST == s->kind[i])) )
    {
        s->value[i] = r->num[0];
        /* The app's copy follows the value the glass shows, in the one order
         * the Active Object applies them: a finger's change that came between
         * the set and its arrival is overtaken here, on both sides. */
        kode_widget_value_changed(s->slot, s->gen, i, s->value[i]);
        if ( NULL != s->body )
        {
            widget_changed(s, i);
        }
    }
    else
    {
        KLOG_W(TAG, "no widget %" PRIu32 " with a value to set; dropped", i);
    }
}

/**
 * @brief Apply one request about a widget to its kept screen, and to its page once that is built.
 * @param s The kept screen at the request's slot; NULL for none.
 * @param r The request.
 */
static void widget_request(screen_t *s, KodeScreenReqEvt const *r)
{
    const uint32_t i = r->widget;

    if ( KODE_SCREEN_OP_DRAW_TEXT == r->op )
    {
        /* Answered whether the screen is there or not: its caller waits. */
        text_request(s, r);
    }
    else if ( NULL == s )
    {
        KLOG_W(TAG, "no screen %" PRIu32 " for request %" PRIu32 "; dropped", (uint32_t)r->slot,
               (uint32_t)r->op);
    }
    else
    {
        switch ( r->op )
        {
            case KODE_SCREEN_OP_TEXT: {
                widget_keep(s, r, (uint8_t)WIDGET_TEXT);
                break;
            }
            case KODE_SCREEN_OP_VALUE: {
                widget_keep(s, r, (uint8_t)WIDGET_VALUE);
                break;
            }
            case KODE_SCREEN_OP_BUTTON: {
                widget_keep(s, r, (uint8_t)WIDGET_BUTTON);
                break;
            }
            case KODE_SCREEN_OP_SWITCH: {
                widget_keep(s, r, (uint8_t)WIDGET_SWITCH);
                break;
            }
            case KODE_SCREEN_OP_SLIDER: {
                widget_keep(s, r, (uint8_t)WIDGET_SLIDER);
                break;
            }
            case KODE_SCREEN_OP_PROGRESS: {
                widget_keep(s, r, (uint8_t)WIDGET_PROGRESS);
                break;
            }
            case KODE_SCREEN_OP_LIST: {
                widget_keep(s, r, (uint8_t)WIDGET_LIST);
                break;
            }
            case KODE_SCREEN_OP_ROW: {
                row_request(s, r);
                break;
            }
            case KODE_SCREEN_OP_ICON: {
                widget_keep(s, r, (uint8_t)WIDGET_ICON);
                break;
            }
            case KODE_SCREEN_OP_VALUE_SET: {
                value_request(s, r);
                break;
            }
            case KODE_SCREEN_OP_CANVAS: {
                canvas_keep(s, r, (uint8_t)WIDGET_CANVAS);
                break;
            }
            case KODE_SCREEN_OP_IMAGE: {
                canvas_keep(s, r, (uint8_t)WIDGET_IMAGE);
                break;
            }
            case KODE_SCREEN_OP_SET: {
                if ( (i < s->count) && (0U == (s->flag[i] & KODE_LOOK_WIDGET_GONE))
                    && (((uint8_t)WIDGET_TEXT == s->kind[i])
                                       || ((uint8_t)WIDGET_VALUE == s->kind[i])) )
                {
                    (void)memcpy(s->text[i], r->text, sizeof(s->text[i]));
                    s->text[i][KODE_SCREEN_TEXT_MAX - 1U] = '\0';
                    if ( NULL != s->body )
                    {
                        widget_changed(s, i);
                    }
                }
                else
                {
                    KLOG_W(TAG, "no widget %" PRIu32 " to change; dropped", i);
                }
                break;
            }
            case KODE_SCREEN_OP_COLOR: {
                if ( (i < s->count) && (0U == (s->flag[i] & KODE_LOOK_WIDGET_GONE))
                    && ((uint8_t)WIDGET_CANVAS != s->kind[i]) && ((uint8_t)WIDGET_IMAGE != s->kind[i])
                    && ((uint8_t)WIDGET_SWITCH != s->kind[i]) && ((uint8_t)WIDGET_SLIDER != s->kind[i])
                    && ((uint8_t)WIDGET_PROGRESS != s->kind[i]) && ((uint8_t)WIDGET_LIST != s->kind[i])
                    && ((uint8_t)WIDGET_ICON != s->kind[i]) )
                {
                    s->color[i] = (uint32_t)r->num[0] & KODE_TEXT_RGB_MASK;
                    if ( (NULL != s->body) && widget_live(s, i) )
                    {
                        widget_paint(s, i);
                        widget_say(s, i);
                    }
                }
                else
                {
                    KLOG_W(TAG, "no widget %" PRIu32 " to paint; dropped", i);
                }
                break;
            }
            case KODE_SCREEN_OP_NODE: {
                node_request(s, r);
                break;
            }
            default: {
                KLOG_W(TAG, "unknown screen request %" PRIu32 "; dropped", (uint32_t)r->op);
                break;
            }
        }
    }
}

/* ---- A screen's stage: its requests ---- */

/**
 * @brief Apply a request for a kept screen's stage (kode_glass_stage_request()).
 * @param g The glass.
 * @param r The request.
 */
static void stage_request(glass_t *g, KodeScreenReqEvt const *r)
{
    screen_t *const      s = screen_at(g, r->slot);
    kode_stage_screen_t *h = NULL;

    if ( NULL != s )
    {
        h = s->stage;
        if ( KODE_SCREEN_OP_STAGE_BG == r->op )
        {
            /* The page's picture draws the texture this replaces: it goes first. */
            background_hide(s);
        }
    }
    if ( (KODE_SCREEN_OP_STAGE_SET == r->op) && ((int32_t)KODE_NODE_PROP_TEXT == r->num[0]) )
    {
        label_text(g, h, (uint32_t)r->num[3], r->text);
    }
    else
    {
        kode_glass_stage_request(&g->st, h, (uint32_t)r->slot, r);
    }
    if ( (KODE_SCREEN_OP_STAGE_BG == r->op) && (NULL != s) && (NULL != s->scr) )
    {
        background_show(s);
    }
}

/**
 * @brief Apply one change of a frame through the request it stands for.
 *
 * A change for a screen that is no longer kept, or for an older screen of the
 * slot, is dropped; a widget's removal is dropped by node_set()'s own check. A
 * stage node's goes to its screen's stage.
 *
 * @param g       The glass.
 * @param f       The frame.
 * @param c       The change.
 * @param settled Out: a bit per slot whose page node_settle() must lay out again.
 */
static void change_apply(glass_t *g, const kode_frame_t *f, const kode_frame_change_t *c, uint32_t *settled)
{
    uint32_t         slot  = KODE_SLOT_NONE;
    uint32_t         gen   = 0U;
    uint32_t         place = KODE_NODE_PLACE_ROOT;
    screen_t        *s     = NULL;
    KodeScreenReqEvt r;

    if ( kode_node_split(c->node, &slot, &gen, &place) )
    {
        s = screen_at(g, slot);
    }
    if ( kode_stage_node_split(c->node, &slot, NULL, NULL) )
    {
        const screen_t *const owner = screen_at(g, slot);
        kode_stage_screen_t  *h     = NULL;

        if ( NULL != owner )
        {
            h = owner->stage;
        }
        if ( (KODE_NODE_PROP_TEXT == c->prop) && (KODE_FRAME_TEXTS_MAX > c->text) )
        {
            label_text(g, h, c->node, f->text[c->text]);
        }
        else
        {
            kode_glass_stage_change(h, c->node, c->prop, c->a, c->b);
        }
    }
    else if ( (NULL == s) || (gen != s->gen) || (KODE_NODE_PLACE_ROOT == place) )
    {
        KLOG_D(TAG, "a frame's change for node %" PRIu32 " finds no screen of it; dropped", c->node);
    }
    else
    {
        (void)memset(&r, 0, sizeof(r));
        r.slot   = (uint8_t)slot;
        r.widget = place - 1U;
        if ( (KODE_NODE_PROP_TEXT == c->prop) && (KODE_FRAME_TEXTS_MAX <= c->text) )
        {
            KLOG_W(TAG, "a frame's text for node %" PRIu32 " names no text of the frame; dropped", c->node);
        }
        else if ( KODE_NODE_PROP_TEXT == c->prop )
        {
            r.op = KODE_SCREEN_OP_SET;
            (void)memcpy(r.text, f->text[c->text], sizeof(r.text));
            r.text[KODE_SCREEN_TEXT_MAX - 1U] = '\0';
            widget_request(s, &r);
        }
        else if ( KODE_NODE_PROP_COLOR == c->prop )
        {
            r.op     = KODE_SCREEN_OP_COLOR;
            r.num[0] = c->a;
            widget_request(s, &r);
        }
        else if ( KODE_NODE_PROP_VALUE == c->prop )
        {
            r.op     = KODE_SCREEN_OP_VALUE_SET;
            r.num[0] = c->a;
            widget_request(s, &r);
        }
        else
        {
            r.op     = KODE_SCREEN_OP_NODE;
            r.num[0] = (int32_t)c->prop;
            r.num[1] = c->a;
            r.num[2] = c->b;
            if ( node_set(s, &r) )
            {
                *settled |= ((uint32_t)1U << slot);
            }
        }
    }
}

static void frame_fired(glass_t *g);

/**
 * @brief Arm the frame's one-shot for the next frame's due time on the
 *        frames' grid (kode_look_frame_due()), a stage's frame's length
 *        apart (kode_look_pace_period()); one already due is run now.
 * @param g The glass.
 */
static void frame_arm(glass_t *g)
{
    if ( !g->frame_armed )
    {
        g->frame_due   = kode_look_frame_due(g->frame_last, (uint32_t)khal_time_us(), g->frame_once,
                                             kode_glass_stage_period(&g->st));
        g->frame_armed = true;
        frame_fired(g);
    }
}

/**
 * @brief Answer every caller waiting for a frame with the time it is answered
 *        at; the refusal said since the last answer or lasting still, and a
 *        refused text's bytes, go to the caller posted last alone, so one
 *        answer is said once however many wait for it.
 * @param g The glass.
 */
static void glass_frame_answer(glass_t *g)
{
    const uint32_t at   = (uint32_t)khal_time_us();
    uint32_t       told  = 0U;
    uint32_t       bytes = 0U;

    if ( 0U != g->waiters )
    {
        /* Taken only for someone to hear it. */
        told = kode_glass_stage_answer(&g->st, &bytes);
    }
    for ( uint32_t i = 0U; i < g->waiters; i++ )
    {
        if ( (i + 1U) == g->waiters )
        {
            kode_widget_frame_done(g->waiter[i], at, told, bytes);
        }
        else
        {
            kode_widget_frame_done(g->waiter[i], at, 0U, 0U);
        }
    }
    g->waiters = 0U;
}

/**
 * @brief Apply a KODE_SCREEN_OP_FRAME: its changes in order, each page laid
 *        out once, the block freed, and its waiter kept for the next frame.
 * @param g The glass.
 * @param r The request.
 */
static void frame_request(glass_t *g, KodeScreenReqEvt const *r)
{
    kode_frame_t *const f    = r->frame;
    const uint32_t      wait = (uint32_t)r->num[3];
    uint32_t            settled = 0U;

    if ( NULL != f )
    {
        for ( uint32_t i = 0U; (i < f->count) && (KODE_FRAME_CHANGES_MAX > i); i++ )
        {
            change_apply(g, f, &f->change[i], &settled);
        }
        khal_free(f);
    }
    for ( uint32_t slot = 0U; KODE_SCREENS_MAX > slot; slot++ )
    {
        if ( 0U != ((settled >> slot) & 1U) )
        {
            node_settle(g->kept[slot]);
        }
    }
    if ( KODE_WAIT_SLOTS > (wait & KODE_WAIT_SLOT_MASK) )
    {
        uint32_t at = g->waiters;

        /* A word of the same slot is a caller that gave up: it goes, and the last word moves to its place. */
        for ( uint32_t i = 0U; i < g->waiters; i++ )
        {
            if ( (g->waiter[i] & KODE_WAIT_SLOT_MASK) == (wait & KODE_WAIT_SLOT_MASK) )
            {
                at = i;
            }
        }
        if ( at == g->waiters )
        {
            g->waiters++;
        }
        else
        {
            g->waiter[at] = g->waiter[g->waiters - 1U];
        }
        /* The last word is the caller posted last: the one the answer's refusal goes to. */
        g->waiter[g->waiters - 1U] = wait;
        frame_arm(g);
    }
}

/**
 * @brief The render pass: the canvases drawn on since the last marked, then kscreen's pass.
 *
 * kscreen_tick() draws nothing before the glass is open or while it is parked.
 *
 * @param g The glass.
 */
static void render_pass(glass_t *g)
{
    const screen_t *const shown = screen_at(g, g->shown);

    if ( NULL != shown )
    {
        canvases_invalidate(shown);
    }
    kscreen_tick(&g->screen);
}

/* ---- A screen's stage on the glass ---- */

/**
 * @brief The stage of the screen on the glass.
 * @param g The glass.
 * @return Its holder, once a node made its stage; NULL otherwise.
 */
static kode_stage_screen_t *stage_shown(const glass_t *g)
{
    const screen_t *const s = screen_at(g, g->shown);
    kode_stage_screen_t  *h = NULL;

    if ( (NULL != s) && (NULL != kode_stage_screen_stage(s->stage)) )
    {
        h = s->stage;
    }
    return h;
}

/**
 * @brief Whether the screen over a stage shows anything LVGL draws: a title,
 *        a widget, the calibration's page or the critical notice.
 * @param g The glass.
 * @param s The screen on it.
 * @return true when the frame needs the widget layer.
 */
static bool stage_layer_needed(const glass_t *g, const screen_t *s)
{
    bool need = ('\0' != s->title[0]) || (NULL != g->compass.root) || (NULL != g->screen.critical);

    for ( uint32_t i = 0U; (!need) && (i < s->count); i++ )
    {
        need = widget_live(s, i);
    }
    return need;
}

/**
 * @brief Give the shown screen's own background way to its stage while the
 *        stage draws the glass, and back to it once LVGL has the glass again.
 * @param g The glass.
 */
static void stage_clear(glass_t *g)
{
    screen_t *want = NULL;

    if ( g->screen.staging && (NULL != stage_shown(g)) )
    {
        want = screen_at(g, g->shown);
    }
    if ( want != g->clear )
    {
        screen_t *const left = g->clear;

        g->clear = want;
        if ( (NULL != left) && (NULL != left->scr) )
        {
            background_show(left);
        }
        if ( (NULL != want) && (NULL != want->scr) )
        {
            background_show(want);
        }
    }
}

/**
 * @brief Draw and show the shown screen's stage (kode_glass_stage_present()).
 * @param g The glass.
 */
static void stage_present(glass_t *g)
{
    kode_stage_screen_t *const h = stage_shown(g);

    if ( NULL != h )
    {
        screen_t *const s = screen_at(g, g->shown);

        kode_glass_stage_present(&g->st, &g->screen, h, stage_layer_needed(g, s), s->scr);
        stage_clear(g);
    }
}

/**
 * @brief Whether an object is the page of @p s rather than one of its
 *        widgets: the LVGL screen, the page or the column of widgets.
 * @param s The screen.
 * @param o The object.
 * @return true for the page.
 */
static bool page_frame(const screen_t *s, const lv_obj_t *o)
{
    return (s->scr == o) || (s->root == o) || (s->body == o);
}

/**
 * @brief The widget layer of the shown screen at a finger's landing
 *        (kode_stage_widget_at_t). The search is LVGL 9.6's own pointer
 *        search (lv_indev_search_obj()), in the order its indev resolves a
 *        press: the system layer, the top layer, then the active screen,
 *        the one a press lands on; the bottom layer lies under the screen
 *        and is never reached. Anything found on a layer takes the landing,
 *        and on the screen anything but the page itself. LVGL finds only
 *        clickable objects, so a label, an image or a canvas alone on the
 *        page is passed through. The compass's page takes every landing.
 * @param ctx The glass.
 * @param x   The point's column on the glass.
 * @param y   Its row.
 * @return true when the widget layer takes it.
 */
static bool stage_widget_at(const void *ctx, int32_t x, int32_t y)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the glass stage_touch() passed */
    const glass_t *const  g     = (const glass_t *)ctx;
    const screen_t *const s     = screen_at(g, g->shown);
    lv_point_t            p     = { x, y };
    bool                  taken = (NULL != g->compass.root) || (NULL == s) || (NULL == s->scr);

    if ( !taken )
    {
        taken = (NULL != lv_indev_search_obj(lv_layer_sys(), &p));
    }
    if ( !taken )
    {
        taken = (NULL != lv_indev_search_obj(lv_layer_top(), &p));
    }
    if ( !taken )
    {
        const lv_obj_t *const o = lv_indev_search_obj(lv_screen_active(), &p);

        taken = (NULL != o) && !page_frame(s, o);
    }
    return taken;
}

/**
 * @brief A finger on the glass and the shown stage: a landing on one of its
 *        nodes, with no widget taking it, sends the node's
 *        KODE_EVENT_NODE_TOUCHED. Called before LVGL reads the sample, while
 *        the renderer still holds the sample before it.
 * @param g The glass.
 * @param t The sample.
 */
static void stage_touch(glass_t *g, TouchEvt const *t)
{
    const kode_stage_glass_t at = {
        .open        = g->open,
        .parked      = g->screen.parked,
        .staging     = g->screen.staging,
        .was_pressed = g->screen.pressed,
        .widget_at   = &stage_widget_at,
        .ctx         = g,
        .glass_w     = (uint32_t)KBSP_LCD_H_RES,
        .glass_h     = (uint32_t)KBSP_LCD_V_RES,
    };

    (void)kode_stage_screen_touch(stage_shown(g), t, &at);
}

/**
 * @brief After every step: the glass taken for a shown stage or given back,
 *        the screen's background with it, and a stage's frame owed armed.
 * @param g The glass.
 */
static void stage_owe(glass_t *g)
{
    const bool arm = kode_glass_stage_owe(&g->st, &g->screen, stage_shown(g), g->open);

    stage_clear(g);
    if ( arm )
    {
        frame_arm(g);
    }
}

/**
 * @brief The frame's one-shot, or a frame due when it was asked for: before
 *        its due time, armed again for it; at or past it, a render pass and
 *        the stage's frame, then the waiters answered once they return, also
 *        while the glass draws nothing.
 * @param g The glass.
 */
static void frame_fired(glass_t *g)
{
    uint32_t ticks = kode_look_frame_ticks(g->frame_due, (uint32_t)khal_time_us(), FRAME_US_PER_TICK);

    if ( FRAME_TICKS_MAX < ticks )
    {
        /* A due time is never more than a refresh ahead; a later one is armed for a refresh and checked again. */
        ticks = FRAME_TICKS_MAX;
    }
    if ( 0U != ticks )
    {
        QTimeEvt_armX(&g->frame, ticks, 0U);
    }
    else
    {
        g->frame_armed = false;
        g->frame_last  = g->frame_due;
        g->frame_once  = true;
        render_pass(g);
        stage_present(g);
        glass_frame_answer(g);
    }
}

/**
 * @brief Apply one request: to the glass, or to the kept screen at its slot.
 * @param g The glass.
 * @param r The request.
 */
static void request_apply(glass_t *g, KodeScreenReqEvt const *r)
{
    switch ( r->op )
    {
        case KODE_SCREEN_OP_NEW: {
            screen_new(g, r);
            break;
        }
        case KODE_SCREEN_OP_MAKE: {
            screen_make(g, r);
            break;
        }
        case KODE_SCREEN_OP_SHOW: {
            screen_show(g, r->slot);
            break;
        }
        case KODE_SCREEN_OP_REMOVE: {
            screen_remove(g, r->slot);
            break;
        }
        case KODE_SCREEN_OP_BACKGROUND: {
            background_request(screen_at(g, r->slot), r);
            break;
        }
        case KODE_SCREEN_OP_FRAME: {
            frame_request(g, r);
            break;
        }
        case KODE_SCREEN_OP_STAGE_ADD:
        case KODE_SCREEN_OP_STAGE_SET:
        case KODE_SCREEN_OP_STAGE_SIZE:
        case KODE_SCREEN_OP_STAGE_BG: {
            stage_request(g, r);
            break;
        }
        case KODE_SCREEN_OP_COMPASS: {
            (void)memcpy(g->compass.line, r->text, sizeof(g->compass.line));
            g->compass.line[KODE_SCREEN_TEXT_MAX - 1U] = '\0';
            g->compass.pct = (uint32_t)r->num[0];
            if ( g->open )
            {
                compass_show(g);
            }
            break;
        }
        default: {
            widget_request(screen_at(g, r->slot), r);
            break;
        }
    }
}

/**
 * @brief The table's prepare(): take the glass's memory and every slot's
 *        screen, in the caller's task, so the Active Object never allocates one.
 * @return true when the glass and every screen have their memory (also when
 *         they already had).
 */
static bool screen_prepare(void)
{
    bool ok = false;

    if ( (lv_font_get_line_height(&kui_font_body) != (int32_t)KODE_SCREEN_LINE_H)
        || (lv_font_get_line_height(&kui_font_code) != (int32_t)KODE_SCREEN_NUMBER_H) )
    {
        KLOG_E(TAG, "the kit's faces are not %" PRIu32 " and %" PRIu32 " px tall; a canvas under text may scroll",
               (uint32_t)KODE_SCREEN_LINE_H, (uint32_t)KODE_SCREEN_NUMBER_H);
    }
    if ( NULL == s_glass )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a glass_t */
        s_glass = (glass_t *)khal_alloc_psram(SCREEN_ALLOC_ALIGN, sizeof(glass_t));
        if ( NULL != s_glass )
        {
            s_glass->shown = KODE_SLOT_NONE;
            kode_glass_stage_init(&s_glass->st);
        }
    }
    if ( NULL != s_glass )
    {
        ok = true;
        for ( uint32_t i = 0U; i < (uint32_t)KODE_SCREENS_MAX; i++ )
        {
            if ( NULL == s_glass->block[i] )
            {
                /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a screen_t */
                s_glass->block[i] = (screen_t *)khal_alloc_psram(SCREEN_ALLOC_ALIGN, sizeof(screen_t));
            }
            if ( NULL == s_glass->block[i] )
            {
                ok = false;
            }
        }
    }
    if ( ok )
    {
        ok = cover_prepare();
    }
    return ok;
}

/**
 * @brief The table's attach(): start kscreen on the memory prepare() took.
 * @param ao The standard layer's Active Object.
 */
static void screen_attach(QActive *ao)
{
    kscreen_ctor(&s_glass->screen, ao, (enum_t)KODE_SCREEN_TICK_SIG);
    QTimeEvt_ctorX(&s_glass->frame, ao, (enum_t)KODE_SCREEN_FRAME_SIG, 0U);
    kscreen_start(&s_glass->screen);
}

/**
 * @brief The table's event(): kscreen's signals and the screen's requests.
 * @param e The event.
 * @return true when handled.
 */
static bool screen_event(QEvt const *e)
{
    /* Events come only after attach(), and prepare() took the glass before it: g is never NULL. */
    glass_t *const g       = s_glass;
    bool           handled = true;

    switch ( e->sig )
    {
        case DISPLAY_STATE_SIG: {
            if ( (!g->open)
                && (kscreen_open(&g->screen, Q_EVT_CAST(DisplayStateEvt)) == KODE_OK) )
            {
                g->open = true;
                /* LVGL's own screen is on the glass until the first kept
                 * screen is shown, and carries the compass sheet then. */
                lv_obj_add_style(lv_screen_active(), &kui_style_screen, LV_PART_MAIN);
                if ( NULL != screen_at(g, g->shown) )
                {
                    screen_glass(g, g->kept[g->shown]);
                }
                compass_show(g);
            }
            break;
        }
        case TOUCH_EVT_SIG: {
            stage_touch(g, Q_EVT_CAST(TouchEvt));
            kscreen_touch(&g->screen, Q_EVT_CAST(TouchEvt));
            break;
        }
        case DISPLAY_REPAINT_SIG: {
            kscreen_repaint(&g->screen);
            /* The panel's memory was lost: the stage is drawn whole again. */
            g->st.framed = NULL;
            break;
        }
        case DISPLAY_PARK_SIG: {
            kscreen_park(&g->screen, Q_EVT_CAST(DisplayParkEvt)->seq);
            break;
        }
        case POWER_CRITICAL_SIG: {
            kscreen_critical(&g->screen, Q_EVT_CAST(PowerCriticalEvt));
            break;
        }
        case KODE_SCREEN_TICK_SIG: {
            render_pass(g);
            break;
        }
        case KODE_SCREEN_FRAME_SIG: {
            frame_fired(g);
            break;
        }
        case KODE_SCREEN_REQ_SIG: {
            request_apply(g, Q_EVT_CAST(KodeScreenReqEvt));
            break;
        }
        default: {
            handled = false;
            break;
        }
    }
    if ( handled )
    {
        stage_owe(g);
    }
    return handled;
}

const kode_screen_ops_t kode_screen_ops = { &screen_prepare, &screen_attach, &screen_event };
