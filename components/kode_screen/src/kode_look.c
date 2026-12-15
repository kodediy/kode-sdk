/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_look.c
 * @brief How a screen is drawn from what it holds: the decisions.
 */
#include "kode_look.h"

#include <string.h>

#include "kode_glass.h"

/** @brief Halves of a length: what centring splits the room left over in. */
#define LOOK_HALVES ((int32_t)2)

#define LOOK_RED_SHIFT   16U     /**< Where red sits in 0xRRGGBB.   */
#define LOOK_GREEN_SHIFT 8U      /**< Where green sits in 0xRRGGBB. */
#define LOOK_BYTE_MASK   0xFFU   /**< One channel of 0xRRGGBB.      */
#define LOOK_LUM_RED     77U     /**< Red's weight in a colour's luminance, in 256. */
#define LOOK_LUM_GREEN   151U    /**< Green's weight in it.                              */
#define LOOK_LUM_BLUE    28U     /**< Blue's weight in it.                               */
#define LOOK_LUM_SHIFT   8U      /**< The weights add up to 256: the sum's shift back to a byte. */

_Static_assert((LOOK_LUM_RED + LOOK_LUM_GREEN + LOOK_LUM_BLUE) == ((uint32_t)1U << LOOK_LUM_SHIFT),
               "white's luminance is 255");

#define LOOK_COLON ':'  /**< Ends a name, and stands between a clock's digits. */
#define LOOK_SPACE ' '  /**< Follows a name's colon, and parts a number from its unit. */
#define LOOK_MINUS '-'  /**< A number's sign. */
#define LOOK_POINT '.'  /**< A number's decimal point. */

/** @brief What the 160 px face draws besides digits. */
#define LOOK_FACE_160_SIGNS " %"

/** @brief What the 80 px face draws besides digits. */
#define LOOK_FACE_80_SIGNS " %+-./:"

/** @brief Hex digits of a colour in a mark. */
#define LOOK_RGB_DIGITS 6U

/** @brief Bits of one hex digit. */
#define LOOK_NIBBLE_BITS 4U

/** @brief Mask of one hex digit. */
#define LOOK_NIBBLE_MASK 0xFU

/** @brief Bytes a mark puts before its number: the '#', the colour and the space. */
#define LOOK_MARK_OPEN (LOOK_RGB_DIGITS + 2U)

_Static_assert(KODE_LOOK_MARK_BYTES == (LOOK_MARK_OPEN + 1U),
               "a mark is what opens it and the '#' that closes it");

/** @brief What a label's recolour reads as its own. An object and not a macro: in a macro the sign reads
 *         as the preprocessor's operator to the MISRA check. */
static const char s_mark = '#';

/** @brief Whether @p c is an ASCII digit. */
static bool is_digit(char c)
{
    return (c >= '0') && (c <= '9');
}

/** @brief Whether @p c is of a word: an ASCII letter or the underscore that joins two. */
static bool is_word(char c)
{
    return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ('_' == c);
}

/**
 * @brief Whether a character is one of a set.
 * @param c   The character; never the NUL.
 * @param set The set, NUL terminated.
 * @return true when it is.
 */
static bool in_set(char c, const char *set)
{
    bool in = false;

    for ( size_t i = 0U; (!in) && ('\0' != set[i]); i++ )
    {
        in = (set[i] == c);
    }
    return in;
}

/**
 * @brief Where a run of digits ends.
 * @param text The text.
 * @param at   Where to look from.
 * @return The index after the last digit; @p at when none starts there.
 */
static size_t digits_end(const char *text, size_t at)
{
    size_t end = at;

    while ( is_digit(text[end]) )
    {
        end++;
    }
    return end;
}

/**
 * @brief Read a text as `name: number` or `name: number unit`.
 * @param text The text.
 * @param out  Filled when it is one.
 * @return true when it is.
 */
static bool named_read(const char *text, kode_look_text_t *out)
{
    size_t colon = 0U;

    while ( ('\0' != text[colon]) && (LOOK_COLON != text[colon]) )
    {
        colon++;
    }

    bool ok = (0U < colon) && (LOOK_COLON == text[colon]) && (LOOK_SPACE == text[colon + 1U]);

    if ( ok )
    {
        const size_t from = colon + 2U;
        size_t       at   = from;

        if ( LOOK_MINUS == text[at] )
        {
            at++;
        }

        size_t end = digits_end(text, at);

        ok = (end > at);
        if ( ok && (LOOK_POINT == text[end]) )
        {
            const size_t frac = digits_end(text, end + 1U);

            ok  = (frac > (end + 1U));
            end = frac;
        }
        ok = ok && ((end - from) <= KODE_LOOK_NUMBER_MAX);

        size_t unit_at  = end;
        size_t unit_len = 0U;

        if ( ok && ('\0' != text[end]) )
        {
            ok = (LOOK_SPACE == text[end]);
            if ( ok )
            {
                unit_at = end + 1U;
                while ( ('\0' != text[unit_at + unit_len]) && (LOOK_SPACE != text[unit_at + unit_len]) )
                {
                    unit_len++;
                }
                ok = (0U < unit_len) && (KODE_LOOK_UNIT_MAX >= unit_len)
                     && ('\0' == text[unit_at + unit_len]);
            }
        }
        if ( ok )
        {
            out->shape      = KODE_LOOK_NAMED;
            out->name_len   = colon;
            out->number_at  = from;
            out->number_len = end - from;
            out->unit_at    = unit_at;
            out->unit_len   = unit_len;
        }
    }
    return ok;
}

/**
 * @brief Whether a text is only what the number faces draw, a digit among it.
 * @param text The text.
 * @return true when it is.
 */
static bool bare_number(const char *text)
{
    bool ok    = true;
    bool digit = false;

    for ( size_t i = 0U; ok && ('\0' != text[i]); i++ )
    {
        if ( is_digit(text[i]) )
        {
            digit = true;
        }
        else
        {
            ok = in_set(text[i], LOOK_FACE_80_SIGNS);
        }
    }
    return ok && digit;
}

/**
 * @brief Where the digits that start at a place of a text end, as a number is written.
 *
 * Digits, a point or a colon between digits, and a minus right before them
 * that follows nothing of a word and no digit.
 *
 * @param text The text.
 * @param at   The place.
 * @return The index after them; @p at when none start there.
 */
static size_t digits_run_end(const char *text, size_t at)
{
    size_t from = at;
    size_t end  = at;

    if ( (LOOK_MINUS == text[at]) && is_digit(text[at + 1U])
        && ((0U == at) || ((!is_word(text[at - 1U])) && (!is_digit(text[at - 1U])))) )
    {
        from = at + 1U;
    }
    if ( is_digit(text[from]) )
    {
        end = digits_end(text, from);
        while ( ((LOOK_POINT == text[end]) || (LOOK_COLON == text[end])) && is_digit(text[end + 1U]) )
        {
            end = digits_end(text, end + 1U);
        }
    }
    return end;
}

/**
 * @brief Whether the digits between two places of a text are a number of their own.
 *
 * They are when no ASCII letter and no underscore touches them: the 8 of
 * `IO8` and of `GPIO_8`, the digits of a serial and the 5 of `5V` are part of
 * a word.
 *
 * @param text The text.
 * @param at   Where they start.
 * @param end  The index after them.
 * @return true when they stand alone.
 */
static bool stands_alone(const char *text, size_t at, size_t end)
{
    return ((0U == at) || (!is_word(text[at - 1U]))) && (!is_word(text[end]));
}

/**
 * @brief Write what opens a mark: the '#', the colour and the space.
 * @param out Where it goes: LOOK_MARK_OPEN bytes of room.
 * @param rgb The colour, 0xRRGGBB.
 */
static void mark_open(char *out, uint32_t rgb)
{
    static const char HEX[] = "0123456789ABCDEF";

    out[0] = s_mark;
    for ( uint32_t d = 0U; d < LOOK_RGB_DIGITS; d++ )
    {
        const uint32_t shift = (LOOK_RGB_DIGITS - 1U - d) * LOOK_NIBBLE_BITS;

        out[1U + d] = HEX[(rgb >> shift) & LOOK_NIBBLE_MASK];
    }
    out[1U + LOOK_RGB_DIGITS] = LOOK_SPACE;
}

kode_look_mode_t kode_look_mode(uint32_t count, bool pixels)
{
    kode_look_mode_t mode = KODE_LOOK_MANY;

    if ( pixels )
    {
        mode = KODE_LOOK_PLAIN;
    }
    else if ( 1U >= count )
    {
        mode = KODE_LOOK_ONE;
    }
    else if ( KODE_LOOK_FEW_MAX >= count )
    {
        mode = KODE_LOOK_FEW;
    }
    else
    {
        /* four or more: rows */
    }
    return mode;
}

kode_look_mode_t kode_look_mode_of(const uint8_t *flags, uint32_t count)
{
    uint32_t seen   = 0U;
    bool     pixels = false;

    for ( uint32_t i = 0U; i < count; i++ )
    {
        if ( 0U == (flags[i] & (KODE_LOOK_WIDGET_HIDDEN | KODE_LOOK_WIDGET_GONE | KODE_LOOK_WIDGET_PLACED)) )
        {
            seen++;
            pixels = pixels || (0U != (flags[i] & KODE_LOOK_WIDGET_PIXELS));
        }
    }
    return kode_look_mode(seen, pixels);
}

uint32_t kode_look_order(const int32_t *layer, const uint8_t *flags, uint32_t count, uint8_t *order)
{
    uint32_t n = 0U;

    for ( uint32_t i = 0U; i < count; i++ )
    {
        if ( 0U == (flags[i] & (KODE_LOOK_WIDGET_HIDDEN | KODE_LOOK_WIDGET_GONE)) )
        {
            /* Insertion: after every place whose layer is not above this one. */
            uint32_t at = n;

            while ( (0U < at) && (layer[order[at - 1U]] > layer[i]) )
            {
                order[at] = order[at - 1U];
                at--;
            }
            order[at] = (uint8_t)i;
            n++;
        }
    }
    return n;
}

void kode_look_read(const char *text, kode_look_text_t *out)
{
    out->shape      = KODE_LOOK_SENTENCE;
    out->name_len   = 0U;
    out->number_at  = 0U;
    out->number_len = 0U;
    out->unit_at    = 0U;
    out->unit_len   = 0U;
    if ( named_read(text, out) )
    {
        /* named_read() filled it */
    }
    else if ( bare_number(text) )
    {
        out->shape      = KODE_LOOK_NUMBER;
        out->number_len = strlen(text);
    }
    else
    {
        /* a sentence */
    }
}

kode_look_face_t kode_look_face_first(kode_look_mode_t mode)
{
    kode_look_face_t face = KODE_LOOK_FACE_64;

    if ( KODE_LOOK_ONE == mode )
    {
        face = KODE_LOOK_FACE_160;
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        face = KODE_LOOK_FACE_80;
    }
    else
    {
        /* rows, and a screen with a canvas: the face the room is counted for */
    }
    return face;
}

kode_look_fit_t kode_look_fit(kode_look_mode_t mode, const char *number, size_t len,
                              const int32_t need[KODE_LOOK_FACE_COUNT], int32_t room)
{
    kode_look_fit_t  fit   = { KODE_LOOK_FACE_64, false };
    kode_look_face_t face  = kode_look_face_first(mode);
    bool             found = false;

    while ( !found )
    {
        if ( kode_look_face_has(face, number, len) && (need[face] <= room) )
        {
            fit.face   = face;
            fit.beside = true;
            found      = true;
        }
        else if ( KODE_LOOK_FACE_160 == face )
        {
            face = KODE_LOOK_FACE_80;
        }
        else if ( KODE_LOOK_FACE_80 == face )
        {
            face = KODE_LOOK_FACE_64;
        }
        else
        {
            /* not even the smallest holds the two side by side */
            found = true;
        }
    }
    return fit;
}

bool kode_look_face_has(kode_look_face_t face, const char *number, size_t len)
{
    const char *signs = NULL;
    bool        has   = true;

    if ( KODE_LOOK_FACE_160 == face )
    {
        signs = LOOK_FACE_160_SIGNS;
    }
    else if ( KODE_LOOK_FACE_80 == face )
    {
        signs = LOOK_FACE_80_SIGNS;
    }
    else
    {
        /* the 64 px face draws anything */
    }
    if ( NULL != signs )
    {
        for ( size_t i = 0U; has && (i < len); i++ )
        {
            has = is_digit(number[i]) || (('\0' != number[i]) && in_set(number[i], signs));
        }
    }
    return has;
}

size_t kode_look_mark(const char *text, uint32_t rgb, char *out, size_t cap)
{
    size_t   n       = 0U;
    size_t   i       = 0U;
    uint32_t numbers = 0U;
    bool     marked  = (0U < cap);

    while ( marked && ('\0' != text[i]) )
    {
        const size_t end = digits_run_end(text, i);

        if ( s_mark == text[i] )
        {
            marked = false;
        }
        else if ( (end > i) && stands_alone(text, i, end) )
        {
            const size_t len = end - i;

            marked = ((n + KODE_LOOK_MARK_BYTES + len) < cap);
            if ( marked )
            {
                mark_open(&out[n], rgb);
                n += LOOK_MARK_OPEN;
                (void)memcpy(&out[n], &text[i], len);
                n += len;
                out[n] = s_mark;
                n++;
                numbers++;
                i = end;
            }
        }
        else
        {
            /* One character, or digits that are part of a word, whole. */
            size_t len = 1U;

            if ( end > i )
            {
                len = end - i;
            }
            marked = ((n + len) < cap);
            if ( marked )
            {
                (void)memcpy(&out[n], &text[i], len);
                n += len;
                i += len;
            }
        }
    }
    if ( (!marked) || (0U == numbers) )
    {
        n = 0U;
    }
    if ( 0U < cap )
    {
        out[n] = '\0';
    }
    return n;
}

uint32_t kode_look_frame_due(uint32_t last_due, uint32_t now, bool known, const kode_look_refresh_t *r,
                             uint32_t pace)
{
    const uint32_t len = r->len;
    uint32_t       due = now;

    if ( 0U != len )
    {
        uint32_t anchor = now;
        uint32_t wait   = 0U;

        if ( r->seen )
        {
            anchor = r->at;
        }
        else if ( known )
        {
            anchor = last_due;
        }
        else
        {
            /* the first frame, with no refresh seen: now */
        }
        wait = (len - ((now - anchor) % len)) % len;
        due  = now + wait;
        if ( known )
        {
            uint32_t refreshes = pace;

            if ( 0U == refreshes )
            {
                refreshes = 1U;
            }
            if ( KODE_LOOK_PACE_DIV_MAX < refreshes )
            {
                refreshes = KODE_LOOK_PACE_DIV_MAX;
            }
            /* Unsigned: a gap of any length, wrapped or not, is a number of us;
             * a due time at or a moment before the last, as a one-shot fired
             * early leaves it, is no gap at all. */
            const uint32_t need = (refreshes * len) - (len / KODE_LOOK_REFRESH_TOL_DIV);
            uint32_t       gap  = due - last_due;

            if ( kode_glass_before(due, last_due) )
            {
                gap = 0U;
            }

            if ( gap < need )
            {
                due += len * (((need - gap) + (len - 1U)) / len);
            }
        }
    }
    return due;
}

uint32_t kode_look_frame_ticks(uint32_t due, uint32_t now, uint32_t us_per_tick, bool flip)
{
    const uint32_t wait  = due - now;
    uint32_t       ticks = 0U;

    if ( (0U != wait) && (KODE_GLASS_TIME_HALF > wait) && (0U != us_per_tick) )
    {
        ticks = wait / us_per_tick;
        if ( (!flip) && (0U != (wait % us_per_tick)) )
        {
            ticks++;
        }
    }
    return ticks;
}

void kode_look_pace_init(kode_look_pace_t *p)
{
    p->div   = 1U;
    p->fits  = 0U;
    p->rises = 0U;
    p->low   = 1U;
}

uint32_t kode_look_pace_note(kode_look_pace_t *p, uint32_t cost_us, uint32_t period)
{
    if ( 0U != period )
    {
        uint32_t need = cost_us / period;

        if ( (0U == need) || (0U != (cost_us % period)) )
        {
            need++;
        }
        if ( KODE_LOOK_PACE_DIV_MAX < need )
        {
            need = KODE_LOOK_PACE_DIV_MAX;
        }
        if ( need > p->div )
        {
            p->fits = 0U;
            if ( (0U == p->rises) || (need < p->low) )
            {
                p->low = need;
            }
            p->rises++;
            if ( KODE_LOOK_PACE_RISE <= p->rises )
            {
                p->div   = p->low;
                p->rises = 0U;
            }
        }
        else if ( need == p->div )
        {
            p->fits  = 0U;
            p->rises = 0U;
        }
        else
        {
            p->rises = 0U;
            p->fits++;
            if ( KODE_LOOK_PACE_SETTLE <= p->fits )
            {
                p->div  = need;
                p->fits = 0U;
            }
        }
    }
    return p->div;
}

void kode_look_switch(kode_look_mode_t mode, kode_look_switch_t *out)
{
    out->gap     = 0;
    out->end     = 0;
    out->stacked = false;
    out->row     = false;
    if ( KODE_LOOK_ONE == mode )
    {
        out->toggle_w = KODE_LOOK_SWITCH_ONE_W;
        out->toggle_h = KODE_LOOK_SWITCH_ONE_H;
        out->pad      = KODE_LOOK_SWITCH_ONE_PAD;
        out->gap      = KODE_LOOK_SWITCH_ONE_GAP;
        out->stacked  = true;
        out->h        = KODE_LOOK_SWITCH_ONE_LABEL_H + KODE_LOOK_SWITCH_ONE_GAP + KODE_LOOK_SWITCH_ONE_H;
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        out->toggle_w = KODE_LOOK_SWITCH_FEW_W;
        out->toggle_h = KODE_LOOK_SWITCH_FEW_H;
        out->pad      = KODE_LOOK_SWITCH_FEW_PAD;
        out->h        = KODE_LOOK_SWITCH_FEW_H;
    }
    else
    {
        /* rows, a screen with a canvas or an image, and a placed switch */
        out->toggle_w = KODE_LOOK_SWITCH_ROW_W;
        out->toggle_h = KODE_LOOK_SWITCH_ROW_H;
        out->pad      = KODE_LOOK_SWITCH_ROW_PAD;
        out->end      = KODE_LOOK_SWITCH_ROW_END;
        out->row      = true;
        out->h        = KODE_LOOK_LINE_ROW_H;
    }
}

void kode_look_slider(kode_look_mode_t mode, kode_look_slider_t *out)
{
    out->end      = 0;
    out->number_h = 0;
    out->track_w  = 0;
    out->overhang = 0;
    out->box_w    = 0;
    out->level_w  = 0;
    out->side     = 0;
    out->name_h   = 0;
    out->name_gap = 0;
    out->stacked  = false;
    out->row      = false;
    out->track    = KODE_LOOK_LEVEL_TRACK;
    out->knob_pad = KODE_LOOK_LEVEL_KNOB_PAD;
    if ( KODE_LOOK_ONE == mode )
    {
        out->name_h   = KODE_LOOK_WIDGET_NAME_H;
        out->name_gap = KODE_LOOK_WIDGET_NAME_GAP;
        out->number_h = KODE_LOOK_SLIDER_ONE_NUMBER;
        out->gap      = KODE_LOOK_SLIDER_ONE_GAP;
        out->track    = KODE_LOOK_SLIDER_ONE_TRACK;
        out->knob_pad = KODE_LOOK_SLIDER_ONE_KNOB_PAD;
        out->stacked  = true;
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        out->number_h = KODE_LOOK_SLIDER_FEW_NUMBER;
        out->gap      = KODE_LOOK_SLIDER_FEW_GAP;
        out->stacked  = true;
    }
    else
    {
        /* rows, a screen with a canvas or an image, and a placed slider */
        out->gap     = KODE_LOOK_SLIDER_ROW_GAP;
        out->end     = KODE_LOOK_SLIDER_ROW_END;
        out->level_w = KODE_LOOK_SLIDER_ROW_LEVEL_W;
        out->side    = KODE_LOOK_WIDGET_ROW_SIDE;
        out->row     = true;
    }
    if ( out->stacked )
    {
        out->h        = out->name_h + out->name_gap + out->number_h + out->gap + out->track + (2 * out->knob_pad);
        out->track_w  = KODE_LOOK_SLIDER_TRACK_W;
        out->overhang = (out->track / 2) + out->knob_pad;
        out->box_w    = out->track_w + (2 * out->overhang);
    }
    else
    {
        out->h = KODE_LOOK_LINE_ROW_H;
    }
}

void kode_look_body(kode_look_mode_t mode, kode_look_body_t *out)
{
    kode_look_slider_t sl;

    kode_look_slider(mode, &sl);
    out->pad = sl.overhang;
    out->x   = KODE_LOOK_BODY_X - sl.overhang;
    out->w   = KODE_LOOK_BODY_W + (2 * sl.overhang);
}

int32_t kode_look_button_room(int32_t bw, int32_t bh, int32_t need)
{
    int32_t room = bw - (LOOK_HALVES * (int32_t)KODE_LOOK_BUTTON_PAD_H);

    if ( (need > room) && ((bw - bh) > room) )
    {
        room = bw - bh;
    }
    return room;
}

int32_t kode_look_value_clamp(int32_t min, int32_t max, int32_t v)
{
    int32_t held = v;

    if ( v < min )
    {
        held = min;
    }
    else if ( v > max )
    {
        held = max;
    }
    else
    {
        /* between its ends */
    }
    return held;
}

bool kode_look_value_take(int32_t *shown, int32_t now)
{
    const bool moved = (*shown != now);

    if ( moved )
    {
        *shown = now;
    }
    return moved;
}

void kode_look_progress(kode_look_mode_t mode, kode_look_progress_t *out)
{
    out->top      = 0;
    out->foot     = 0;
    out->side     = 0;
    out->name_h   = 0;
    out->name_gap = 0;
    out->row      = false;
    if ( KODE_LOOK_ONE == mode )
    {
        out->name_h   = KODE_LOOK_WIDGET_NAME_H;
        out->name_gap = KODE_LOOK_WIDGET_NAME_GAP;
        out->number_h = KODE_LOOK_SLIDER_ONE_NUMBER;
        out->gap      = KODE_LOOK_SLIDER_ONE_GAP;
        out->bar      = KODE_LOOK_PROGRESS_ONE_BAR;
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        out->number_h = KODE_LOOK_SLIDER_FEW_NUMBER;
        out->gap      = KODE_LOOK_SLIDER_FEW_GAP;
        out->bar      = KODE_LOOK_PROGRESS_FEW_BAR;
    }
    else
    {
        /* rows, a screen with a canvas or an image, and a placed progress bar */
        out->number_h = KODE_LOOK_PROGRESS_ROW_LINE;
        out->gap      = KODE_LOOK_PROGRESS_ROW_GAP;
        out->bar      = KODE_LOOK_PROGRESS_ROW_BAR;
        out->top      = KODE_LOOK_PROGRESS_ROW_TOP;
        out->foot     = KODE_LOOK_PROGRESS_ROW_FOOT;
        out->side     = KODE_LOOK_WIDGET_ROW_SIDE;
        out->row      = true;
    }
    out->h = out->top + out->name_h + out->name_gap + out->number_h + out->gap + out->bar + out->foot;
}

uint32_t kode_look_percent(int32_t min, int32_t max, int32_t v)
{
    /* In 64 bits: the whole range of an int32_t, times a hundred, still fits. */
    const int64_t along = (int64_t)v - (int64_t)min;
    const int64_t range = (int64_t)max - (int64_t)min;

    const int64_t pct   = (along * (int64_t)KODE_LOOK_PERCENT_FULL) / range;

    return (uint32_t)pct;
}

void kode_look_list(kode_look_mode_t mode, int32_t room, kode_look_list_t *out)
{
    out->gap        = KODE_LOOK_LIST_GAP;
    out->inset_l    = KODE_LOOK_LIST_INSET_L;
    out->inset_r    = KODE_LOOK_LIST_INSET_R;
    out->fade       = 0;
    out->chevron_at = 0;
    out->big        = false;
    out->stepper    = false;
    out->row_h      = KODE_LOOK_LINE_ROW_H;
    if ( KODE_LOOK_ONE == mode )
    {
        out->row_h = KODE_LOOK_LIST_ONE_ROW;
        out->fade  = KODE_LOOK_LIST_FADE;
        out->big   = true;
        out->h     = room;
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        out->h = (KODE_LOOK_LIST_FEW_SHOWN * KODE_LOOK_LINE_ROW_H)
                 + ((KODE_LOOK_LIST_FEW_SHOWN - 1) * KODE_LOOK_LIST_GAP);
    }
    else
    {
        /* rows, a screen with a canvas or an image, and a placed list */
        out->inset_l    = 0;
        out->inset_r    = 0;
        out->chevron_at = KODE_LOOK_LIST_CHEVRON;
        out->stepper    = true;
        out->h          = KODE_LOOK_LINE_ROW_H;
    }
}

int32_t kode_look_list_step(int32_t chosen, uint32_t rows, int32_t dir)
{
    int32_t next = -1;

    if ( 0U == rows )
    {
        /* nothing to step to */
    }
    else if ( 0 > chosen )
    {
        next = 0;
    }
    else
    {
        next = kode_look_value_clamp(0, (int32_t)rows - 1, chosen + dir);
    }
    return next;
}

void kode_look_icon(kode_look_mode_t mode, kode_look_icon_t *out)
{
    if ( KODE_LOOK_ONE == mode )
    {
        out->at_most = KODE_LOOK_ICON_ONE;
        out->h       = KODE_LOOK_ICON_ONE;
    }
    else if ( KODE_LOOK_FEW == mode )
    {
        out->at_most = KODE_LOOK_ICON_FEW;
        out->h       = KODE_LOOK_ICON_FEW;
    }
    else
    {
        /* rows, a screen with a canvas or an image, and a placed icon */
        out->at_most = KODE_LOOK_ICON_ROW;
        out->h       = KODE_LOOK_LINE_ROW_H;
    }
}

int32_t kode_look_icon_pick(uint8_t drawn, const uint16_t sizes[], uint32_t n, int32_t at_most)
{
    int32_t best     = -1;
    int32_t smallest = -1;

    for ( uint32_t z = 0U; z < n; z++ )
    {
        if ( 0U != (drawn & (uint8_t)(1U << z)) )
        {
            if ( 0 > smallest )
            {
                smallest = (int32_t)z;
            }
            if ( (int32_t)sizes[z] <= at_most )
            {
                best = (int32_t)z;
            }
        }
    }
    if ( 0 > best )
    {
        best = smallest;
    }
    return best;
}

int32_t kode_look_list_shown(int32_t chosen, uint32_t rows, bool *dim)
{
    int32_t shown = -1;

    *dim = false;
    if ( (0 <= chosen) && ((uint32_t)chosen < rows) )
    {
        shown = chosen;
    }
    else if ( 0U < rows )
    {
        shown = 0;
        *dim  = true;
    }
    else
    {
        /* no rows: nothing to show */
    }
    return shown;
}

void kode_look_column(kode_look_mode_t mode, int32_t top, int32_t body_h, const int32_t *h, uint32_t count,
                      kode_look_column_t *out)
{
    uint32_t n   = count;
    int32_t  gap = (int32_t)KODE_SCREEN_GAP_H;
    int32_t  sum = 0;
    int32_t  at  = top;

    if ( KODE_WIDGETS_MAX < n )
    {
        n = KODE_WIDGETS_MAX;
    }
    if ( KODE_LOOK_MANY == mode )
    {
        gap = (int32_t)KODE_LOOK_ROW_GAP;
    }
    for ( uint32_t i = 0U; i < n; i++ )
    {
        if ( 0U < i )
        {
            sum += gap;
        }
        sum += h[i];
    }
    out->content_h = sum;
    out->overflows = (sum > body_h);
    if ( !out->overflows )
    {
        at += (body_h - sum) / LOOK_HALVES;
    }
    for ( uint32_t i = 0U; i < n; i++ )
    {
        out->y[i] = at;
        at       += h[i] + gap;
    }
}

void kode_look_value_place(kode_look_fit_t fit, int32_t box_w, int32_t num_w, int32_t num_h,
                           int32_t num_base, int32_t unit_w, int32_t unit_base, kode_look_value_at_t *out)
{
    if ( !fit.beside )
    {
        out->num_x  = (box_w - num_w) / LOOK_HALVES;
        out->num_y  = 0;
        out->unit_x = (box_w - unit_w) / LOOK_HALVES;
        out->unit_y = num_h;
    }
    else if ( 0 == unit_w )
    {
        out->num_x  = (box_w - num_w) / LOOK_HALVES;
        out->num_y  = 0;
        out->unit_x = out->num_x + num_w;
        out->unit_y = 0;
    }
    else
    {
        const int32_t gap = (int32_t)KODE_LOOK_UNIT_GAP;

        out->num_x  = (box_w - (num_w + gap + unit_w)) / LOOK_HALVES;
        out->unit_x = out->num_x + num_w + gap;
        out->num_y  = 0;
        if ( unit_base > num_base )
        {
            out->num_y = unit_base - num_base;
        }
        out->unit_y = (out->num_y + num_base) - unit_base;
    }
}

/**
 * @brief How far down a value's lowest label reaches, px: the number's line,
 *        or the unit's where it is drawn, its move included.
 * @param num_h  The number's line height.
 * @param unit_w The unit's width; 0 for none.
 * @param unit_h The unit's line height.
 * @param at     The places kode_look_value_place() gave.
 * @return The lowest bottom, from the box's top.
 */
static int32_t look_value_low(int32_t num_h, int32_t unit_w, int32_t unit_h, const kode_look_value_at_t *at)
{
    int32_t low = at->num_y + num_h;

    if ( (0 < unit_w) && ((at->unit_y + unit_h) > low) )
    {
        low = at->unit_y + unit_h;
    }
    return low;
}

int32_t kode_look_value_h(kode_look_mode_t mode, bool row, kode_look_fit_t fit, int32_t num_h, int32_t unit_w,
                          int32_t unit_h, const kode_look_value_at_t *at)
{
    const int32_t num_low = at->num_y + num_h;
    const int32_t low     = look_value_low(num_h, unit_w, unit_h, at);
    int32_t       h       = low;

    if ( row )
    {
        h = kode_look_value_centre_h(row, num_h, unit_w, unit_h, at);
    }
    else if ( (KODE_LOOK_MANY != mode) && fit.beside )
    {
        /* The unit's move under the number, padded under once more. */
        h = (low + low) - num_low;
    }
    else
    {
        /* Down to the lowest label, no padding. */
    }
    return h;
}

int32_t kode_look_value_centre_h(bool row, int32_t num_h, int32_t unit_w, int32_t unit_h,
                                 const kode_look_value_at_t *at)
{
    int32_t h = look_value_low(num_h, unit_w, unit_h, at);

    if ( row )
    {
        h += LOOK_HALVES * (int32_t)KODE_LOOK_VALUE_PAD_V;
    }
    return h;
}

int32_t kode_look_list_half(int32_t row_x, int32_t row_w, int32_t x)
{
    int32_t dir = KODE_LOOK_LIST_STEP_ON;

    if ( x < (row_x + (row_w / LOOK_HALVES)) )
    {
        dir = KODE_LOOK_LIST_STEP_BACK;
    }
    return dir;
}

uint8_t kode_look_luminance(uint32_t rgb)
{
    const uint32_t r = (rgb >> LOOK_RED_SHIFT) & LOOK_BYTE_MASK;
    const uint32_t g = (rgb >> LOOK_GREEN_SHIFT) & LOOK_BYTE_MASK;
    const uint32_t b = rgb & LOOK_BYTE_MASK;

    return (uint8_t)(((LOOK_LUM_RED * r) + (LOOK_LUM_GREEN * g) + (LOOK_LUM_BLUE * b)) >> LOOK_LUM_SHIFT);
}

bool kode_look_ink_dark(uint32_t fill_rgb)
{
    return ((uint32_t)kode_look_luminance(fill_rgb) >= KODE_LOOK_FILL_LIGHT);
}
