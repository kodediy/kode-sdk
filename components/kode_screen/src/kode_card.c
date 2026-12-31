/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_card.c
 * @brief The system's cards over an app (kode_card.h).
 */
#include "kode_card.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define CARD_ONE_X   117 /**< A lone button's left edge: centred.   */
#define CARD_ONE_W   175 /**< Its width.                            */
#define CARD_LEFT_X  24  /**< The left of two buttons.              */
#define CARD_RIGHT_X 213 /**< The right of two.                     */
#define CARD_TWO_W   173 /**< The width of each of two.             */

#define CARD_PIXEL_MID 0.5F   /**< A pixel is judged at its middle.    */
#define CARD_FULL      255.0F /**< Coverage of a whole pixel.          */

#define RING_HALF    12.0F /**< Half the border's width.                               */
#define RING_X0      12.0F /**< The border's middle line: its left...                  */
#define RING_X1      ((float)KODE_CARD_RING_W - RING_X0) /**< ...its right...             */
#define RING_Y0      12.0F /**< ...its top...                                          */
#define RING_Y1      ((float)KODE_CARD_RING_H - RING_Y0) /**< ...and its bottom.          */
#define RING_R       ((float)KBSP_LCD_CORNER_R_PX - RING_HALF) /**< Its corners' radius. */
#define RING_QUARTER 1.57079632679F /**< A quarter turn, rad.                          */

/* The battery, in the pixels of its mask. */
#define CASE_W     142.0F /**< The case's width.            */
#define CASE_H     80.0F  /**< Its height.                  */
#define CASE_R     22.0F  /**< Its corners.                 */
#define CASE_LINE  7.0F   /**< Its wall.                    */
#define NUB_X      145.0F /**< The terminal's left edge.    */
#define NUB_Y      26.0F  /**< Its top.                     */
#define NUB_W      9.0F   /**< Its width.                   */
#define NUB_H      28.0F  /**< Its height.                  */
#define NUB_R      4.0F   /**< Its corners.                 */
#define CHARGE_X   13.0F  /**< The charge's left edge.      */
#define CHARGE_Y   13.0F  /**< Its top.                     */
#define CHARGE_W   10.0F  /**< Its width: nearly empty.     */
#define CHARGE_H   54.0F  /**< Its height.                  */
#define CHARGE_R   5.0F   /**< Its corners.                 */

/** @brief The compass cards, each after the line that names it. */
static const struct {
    const char *key;  /**< The line that names it. */
    kode_card_t card; /**< The card.               */
} s_compass[] = {
    { KODE_CARD_ASK,    { "Set the compass", KODE_CARD_ASK, "Close", NULL, KODE_CARD_EDGE_ARC, true } },
    { KODE_CARD_METAL,  { "Metal nearby", KODE_CARD_METAL, "Close", NULL, KODE_CARD_EDGE_ARC, true } },
    { KODE_CARD_READY,  { KODE_CARD_READY, NULL, NULL, NULL, KODE_CARD_EDGE_OK, true } },
    { KODE_CARD_MORE,   { KODE_CARD_FAILED, KODE_CARD_MORE, "Close", "Retry", KODE_CARD_EDGE_NONE, false } },
    { KODE_CARD_AWAY,   { KODE_CARD_FAILED, KODE_CARD_AWAY, "Close", "Retry", KODE_CARD_EDGE_NONE, false } },
    { KODE_CARD_FAILED, { KODE_CARD_FAILED, NULL, "OK", NULL, KODE_CARD_EDGE_NONE, false } },
};

/** @brief How many compass cards there are. */
#define CARD_COUNT (sizeof(s_compass) / sizeof(s_compass[0]))

const kode_card_t *kode_card_of(const char *line)
{
    const kode_card_t *card = &s_compass[CARD_COUNT - 1U].card;

    for ( uint32_t i = 0U; (NULL != line) && (CARD_COUNT > i); i++ )
    {
        if ( 0 == strcmp(line, s_compass[i].key) )
        {
            card = &s_compass[i].card;
        }
    }
    return card;
}

uint32_t kode_card_buttons(const kode_card_t *card)
{
    uint32_t n = 0U;

    if ( (NULL != card) && (NULL != card->left) )
    {
        n++;
    }
    if ( (NULL != card) && (NULL != card->right) )
    {
        n++;
    }
    return n;
}

void kode_card_button(uint32_t buttons, uint32_t which, int32_t *x, int32_t *w)
{
    if ( KODE_CARD_RIGHT > buttons )
    {
        *x = CARD_ONE_X;
        *w = CARD_ONE_W;
    }
    else if ( KODE_CARD_LEFT == which )
    {
        *x = CARD_LEFT_X;
        *w = CARD_TWO_W;
    }
    else
    {
        *x = CARD_RIGHT_X;
        *w = CARD_TWO_W;
    }
}

uint32_t kode_card_hit(uint32_t buttons, int32_t x, int32_t y)
{
    uint32_t hit = 0U;

    if ( (KODE_CARD_BUTTON_Y <= y) && ((KODE_CARD_BUTTON_Y + KODE_CARD_BUTTON_H) > y) )
    {
        for ( uint32_t which = KODE_CARD_LEFT; (which <= buttons) && (KODE_CARD_RIGHT >= which); which++ )
        {
            int32_t at = 0;
            int32_t w  = 0;

            kode_card_button(buttons, which, &at, &w);
            if ( (at <= x) && ((at + w) > x) )
            {
                hit = which;
            }
        }
    }
    return hit;
}

/**
 * @brief The coverage of a pixel @p d pixels outside a shape's edge; inside is negative.
 * @param d The distance.
 * @return 0 to 255.
 */
static uint8_t card_cover(float d)
{
    float c = CARD_PIXEL_MID - d;

    if ( 0.0F > c )
    {
        c = 0.0F;
    }
    if ( 1.0F < c )
    {
        c = 1.0F;
    }
    return (uint8_t)(c * CARD_FULL);
}

/** @brief The border's middle line, measured from the middle of its top, clockwise. */
typedef struct {
    float top;    /**< Half the top's straight run.    */
    float side;   /**< A side's straight run.          */
    float across; /**< The bottom's straight run.      */
    float arc;    /**< One corner's run.               */
    float whole;  /**< The whole way round.            */
} ring_t;

/** @brief The point of the middle line nearest a pixel: how far round, and how far away. */
typedef struct {
    float along; /**< From the middle of the top, clockwise. */
    float away;  /**< The pixel's distance to it.            */
} ring_at_t;

/**
 * @brief Find the point of the middle line nearest (x, y).
 * @param k The line.
 * @param x The point's column.
 * @param y Its row.
 * @return Where.
 */
static ring_at_t ring_nearest(const ring_t *k, float x, float y)
{
    const bool  right  = ((float)KODE_CARD_RING_W * CARD_PIXEL_MID) <= x;
    const bool  bottom = ((float)KODE_CARD_RING_H * CARD_PIXEL_MID) <= y;
    const float mx     = (float)KODE_CARD_RING_W - x;
    const float fx     = right ? x : mx;                              /* folded onto the right half */
    const float fy     = bottom ? ((float)KODE_CARD_RING_H - y) : y;  /* and onto the top one       */
    const float cx     = RING_X1 - RING_R;
    const float cy     = RING_Y0 + RING_R;
    float       along  = 0.0F;  /* in the top right quarter, from the middle of the top */
    float       away   = 0.0F;
    const float quarter = k->top + k->arc + (k->side * CARD_PIXEL_MID);
    ring_at_t   at;

    if ( (fx > cx) && (fy < cy) )
    {
        const float dx = fx - cx;
        const float dy = cy - fy;

        along = k->top + (atan2f(dx, dy) * RING_R);
        away  = fabsf(sqrtf((dx * dx) + (dy * dy)) - RING_R);
    }
    else if ( (RING_X1 - fx) < (fy - RING_Y0) )
    {
        along = k->top + k->arc + (fy - cy);
        away  = fabsf(RING_X1 - fx);
    }
    else
    {
        along = fx - ((float)KODE_CARD_RING_W * CARD_PIXEL_MID);
        away  = fabsf(fy - RING_Y0);
    }
    if ( right && !bottom )
    {
        at.along = along;
    }
    else if ( right )
    {
        at.along = (2.0F * quarter) - along;
    }
    else if ( bottom )
    {
        at.along = (2.0F * quarter) + along;
    }
    else
    {
        at.along = k->whole - along;
    }
    at.away = away;
    return at;
}

/**
 * @brief The point of the middle line @p along of the way round.
 * @param k     The line.
 * @param along From the middle of the top, clockwise.
 * @param x     Receives its column.
 * @param y     Receives its row.
 */
static void ring_point(const ring_t *k, float along, float *x, float *y)
{
    const float quarter = k->whole / 4.0F;
    float       q       = along;
    bool        right   = true;
    bool        bottom  = false;

    if ( (2.0F * quarter) < q )
    {
        q     = k->whole - q;
        right = false;
    }
    if ( quarter < q )
    {
        q      = (2.0F * quarter) - q;
        bottom = true;
    }
    if ( k->top >= q )
    {
        *x = ((float)KODE_CARD_RING_W * CARD_PIXEL_MID) + q;
        *y = RING_Y0;
    }
    else if ( (k->top + k->arc) >= q )
    {
        const float turn = (q - k->top) / RING_R;

        *x = (RING_X1 - RING_R) + (sinf(turn) * RING_R);
        *y = (RING_Y0 + RING_R) - (cosf(turn) * RING_R);
    }
    else
    {
        *x = RING_X1;
        *y = RING_Y0 + RING_R + (q - k->top - k->arc);
    }
    if ( !right )
    {
        *x = (float)KODE_CARD_RING_W - *x;
    }
    if ( bottom )
    {
        *y = (float)KODE_CARD_RING_H - *y;
    }
}

void kode_card_ring(uint8_t *a8, uint32_t permille)
{
    ring_t k;
    float  end_x = 0.0F;
    float  end_y = 0.0F;
    float  lit;
    const float start_x = (float)KODE_CARD_RING_W * CARD_PIXEL_MID;
    const int32_t corner = (int32_t)KBSP_LCD_CORNER_R_PX;
    const int32_t reach  = (int32_t)(2.0F * RING_HALF) + 1;

    k.top    = (RING_X1 - RING_R) - start_x;
    k.across = 2.0F * k.top;
    k.side   = (RING_Y1 - RING_Y0) - (2.0F * RING_R);
    k.arc    = RING_QUARTER * RING_R;
    k.whole  = (2.0F * k.across) + (2.0F * k.side) + (4.0F * k.arc);
    lit      = (k.whole * (float)permille) / (float)KODE_CARD_RING_FULL;
    ring_point(&k, fminf(lit, k.whole), &end_x, &end_y);

    for ( int32_t y = 0; (0U < permille) && (y < (int32_t)KODE_CARD_RING_H); y++ )
    {
        /* Between the corners only the two sides hold ink: the middle is stepped over. */
        const bool straight = (corner <= y) && (((int32_t)KODE_CARD_RING_H - corner) > y);

        for ( int32_t x = 0; x < (int32_t)KODE_CARD_RING_W; x++ )
        {
            if ( straight && (reach == x) )
            {
                x = (int32_t)KODE_CARD_RING_W - reach;
            }
            const float     px = (float)x + CARD_PIXEL_MID;
            const float     py = (float)y + CARD_PIXEL_MID;
            const ring_at_t at = ring_nearest(&k, px, py);
            float           d  = at.away;

            if ( (KODE_CARD_RING_FULL > permille) && (at.along > lit) )
            {
                /* Past the end: the round caps at both ends of what is lit. */
                d = fminf(hypotf(px - start_x, py - RING_Y0), hypotf(px - end_x, py - end_y));
            }
            a8[((uint32_t)y * KODE_CARD_RING_W) + (uint32_t)x] = card_cover(d - RING_HALF);
        }
    }
}

/**
 * @brief The distance of a point outside a rounded rectangle; inside is negative.
 * @param px The point's column.
 * @param py Its row.
 * @param x  The rectangle's left edge.
 * @param y  Its top.
 * @param w  Its width.
 * @param h  Its height.
 * @param r  Its corners.
 * @return The distance.
 */
static float rrect_away(float px, float py, float x, float y, float w, float h, float r)
{
    const float half_w = w * CARD_PIXEL_MID;
    const float half_h = h * CARD_PIXEL_MID;
    const float qx     = fabsf(px - (x + half_w)) - (half_w - r);
    const float qy     = fabsf(py - (y + half_h)) - (half_h - r);

    return (hypotf(fmaxf(qx, 0.0F), fmaxf(qy, 0.0F)) + fminf(fmaxf(qx, qy), 0.0F)) - r;
}

void kode_card_battery(uint8_t *a8)
{
    for ( uint32_t y = 0U; y < KODE_CARD_BATTERY_H; y++ )
    {
        for ( uint32_t x = 0U; x < KODE_CARD_BATTERY_W; x++ )
        {
            const float px   = (float)x + CARD_PIXEL_MID;
            const float py   = (float)y + CARD_PIXEL_MID;
            const float shut = rrect_away(px, py, 0.0F, 0.0F, CASE_W, CASE_H, CASE_R);
            const float wall = fmaxf(shut, -rrect_away(px, py, CASE_LINE, CASE_LINE, CASE_W - (2.0F * CASE_LINE),
                                                       CASE_H - (2.0F * CASE_LINE), CASE_R - CASE_LINE));
            const float nub  = rrect_away(px, py, NUB_X, NUB_Y, NUB_W, NUB_H, NUB_R);
            const float full = rrect_away(px, py, CHARGE_X, CHARGE_Y, CHARGE_W, CHARGE_H, CHARGE_R);

            a8[(y * KODE_CARD_BATTERY_W) + x] = card_cover(fminf(wall, fminf(nub, full)));
        }
    }
}
