/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kui_text_lay.h
 * @brief A text laid in lines with no font: where it breaks, where it is cut
 *        with dots, where each line sits across its box and which of its
 *        bytes a mark covers. A callback gives each character's advance.
 */
#ifndef KUI_TEXT_LAY_H
#define KUI_TEXT_LAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KUI_TEXT_LINES_MAX 32U     /**< Lines a text is laid in at most; past them it is cut with dots. */
#define KUI_TEXT_DOTS      "..."   /**< What a cut line ends in. */
#define KUI_TEXT_BAD_CP    0xFFFDU /**< A byte that starts no character reads as the replacement character. */
#define KUI_TEXT_NO_CP     0U      /**< The character a last one is kerned with when none follows. */

/** @brief Where a text's lines sit across its box. */
typedef enum {
    KUI_TEXT_LEFT = 0, /**< Against the left edge. */
    KUI_TEXT_CENTRE,   /**< In the middle. */
    KUI_TEXT_RIGHT     /**< Against the right edge. */
} kui_text_align_t;

/** @brief The kit's faces a text is written in. */
typedef enum {
    KUI_TEXT_FACE_BODY = 0,    /**< The body face. */
    KUI_TEXT_FACE_NAME,        /**< The name face. */
    KUI_TEXT_FACE_TITLE,       /**< The title face. */
    KUI_TEXT_FACE_DISPLAY_40,  /**< The 40 px display face. */
    KUI_TEXT_FACE_NUMBER_64,   /**< The 64 px number face; it falls back to the title face. */
    KUI_TEXT_FACE_NUMBER_80,   /**< The 80 px number face. */
    KUI_TEXT_FACE_NUMBER_160,  /**< The 160 px number face. */
    KUI_TEXT_FACE_CAPTION,     /**< The caption face: a sheet's sub-title and small print. */
    KUI_TEXT_FACE_COUNT        /**< How many faces there are; also "no face". */
} kui_text_face_t;

/** @brief One line of a laid text. */
typedef struct {
    size_t  at;   /**< Its first byte in the text. */
    size_t  len;  /**< Its bytes written, without the dots, the new-line or the space it broke at. */
    int32_t w;    /**< Its width in px, the dots included. */
    bool    dots; /**< It ends in KUI_TEXT_DOTS. */
} kui_text_line_t;

/** @brief A laid text. */
typedef struct {
    kui_text_line_t line[KUI_TEXT_LINES_MAX]; /**< The lines, top first. */
    uint32_t        count;                    /**< How many of line[] are laid. */
    int32_t         w;                        /**< The widest line's width, px. */
} kui_text_lay_t;

/**
 * @brief A character's advance in px in the face being laid, kerning with
 *        the next one included.
 *
 * @param ctx     What the caller gave kui_text_lay().
 * @param cp      The character.
 * @param next_cp The character after it on its line; 0 when it is the last.
 * @return Its advance in px.
 */
typedef int32_t (*kui_text_advance_t)(void *ctx, uint32_t cp, uint32_t next_cp);

/**
 * @brief Reads the character at a byte of a UTF-8 text.
 *
 * A byte that starts no character, a character the text's end or a wrong
 * byte cuts short, an overlong form, a surrogate or a code point past
 * U+10FFFF reads as KUI_TEXT_BAD_CP and moves on one byte.
 *
 * @param t   The text.
 * @param end Where it ends: the byte after the last.
 * @param i   In: where the character starts; out: where the next one does.
 * @return The code point; KUI_TEXT_BAD_CP for bytes that are no character,
 *         and with t or i NULL or *i at or past end, where i does not move.
 */
uint32_t kui_text_utf8_next(const char *t, size_t end, size_t *i);

/**
 * @brief Reads the character at a byte without moving past it: the one a
 *        character before it is kerned with.
 *
 * @param t   The text.
 * @param end Where it ends: the byte after the last.
 * @param i   Where the character starts.
 * @return The code point, as kui_text_utf8_next() reads it; KUI_TEXT_NO_CP
 *         with t NULL or i at or past end.
 */
uint32_t kui_text_utf8_peek(const char *t, size_t end, size_t i);

/**
 * @brief The face a face falls back to for a character it lacks.
 *
 * @param face The face.
 * @return KUI_TEXT_FACE_TITLE for KUI_TEXT_FACE_NUMBER_64; KUI_TEXT_FACE_COUNT
 *         (none) for every other face.
 */
kui_text_face_t kui_text_face_next(kui_text_face_t face);

/**
 * @brief Lays a text in lines.
 *
 * A new-line always breaks, and a text that ends in one ends in an empty
 * line, kept only while the lines allow it: dropping it is no cut. With
 * width 0 each stretch between new-lines is one line. With a
 * width over 0 a line breaks at the last space that fits, and the space
 * belongs to no line; a word wider than the width breaks between
 * characters, and a character wider than the width takes a line alone.
 * When the text needs more lines than `lines` (or than KUI_TEXT_LINES_MAX,
 * when `lines` is 0 or more than that), the last line kept ends in
 * KUI_TEXT_DOTS, and characters before the dots are dropped until the line
 * and the dots fit the width (all of them, when the dots alone do not).
 *
 * @param text  The text, UTF-8; NULL only with len 0.
 * @param len   Its bytes.
 * @param width The width to wrap to, px; 0 for no wrap.
 * @param lines The most lines; 0 for KUI_TEXT_LINES_MAX.
 * @param adv   Gives each character's advance.
 * @param ctx   Handed to adv.
 * @param out   The lay. An empty text is no line and width 0.
 * @return KODE_OK; KODE_DENIED with adv or out NULL, text NULL and len
 *         over 0, or a width under 0, and out is not written.
 */
kode_status_t kui_text_lay(const char *text, size_t len, int32_t width, uint32_t lines,
                           kui_text_advance_t adv, void *ctx, kui_text_lay_t *out);

/**
 * @brief Where a line starts across its box.
 *
 * @param l     The line.
 * @param box_w The box's width, px.
 * @param align Where it sits.
 * @return The x of its left edge from the box's left, px: 0 at the left,
 *         half the room left over centred, all of it at the right; below 0
 *         for a line wider than the box, centred or at the right. 0 with l
 *         NULL or an align that is none of the three.
 */
int32_t kui_text_line_x(const kui_text_line_t *l, int32_t box_w, kui_text_align_t align);

/**
 * @brief The bytes of a line a mark covers.
 *
 * @param l        The line.
 * @param mark_at  The mark's first byte in the text.
 * @param mark_len Its bytes.
 * @param at       Out: the first byte of the line it covers, in the text.
 * @param len      Out: how many of the line's bytes it covers.
 * @return true when it covers at least one byte of the line; false with
 *         any pointer NULL, mark_len 0 or no byte in common, and at and len
 *         are not written.
 */
bool kui_text_mark_span(const kui_text_line_t *l, size_t mark_at, size_t mark_len, size_t *at, size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* KUI_TEXT_LAY_H */
