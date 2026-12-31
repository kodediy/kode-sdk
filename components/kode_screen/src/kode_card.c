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
#define RING_MID_X   ((float)KODE_CARD_RING_W * CARD_PIXEL_MID) /**< The glass's middle column. */
#define RING_MID_Y   ((float)KODE_CARD_RING_H * CARD_PIXEL_MID) /**< Its middle row.       */
#define RING_HALVES  2.0F  /**< Halves in a whole.                                     */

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

bool kode_card_ok(const kode_card_t *card)
{
    return (KODE_CARD_LEFT == kode_card_buttons(card)) && (KODE_CARD_EDGE_NONE == card->edge);
}

uint32_t kode_card_key(const kode_card_t *card, bool top)
{
    const uint32_t buttons = kode_card_buttons(card);
    uint32_t       key     = 0U;

    if ( top && (KODE_CARD_RIGHT == buttons) )
    {
        key = KODE_CARD_RIGHT;
    }
    else if ( (0U < buttons) && ((!top) || kode_card_ok(card)) )
    {
        key = KODE_CARD_LEFT;
    }
    else
    {
        /* no button, or a way out that is BOT's alone */
    }
    return key;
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
    float top;     /**< Half the top's straight run.                                  */
    float arc;     /**< One corner's run.                                             */
    float quarter; /**< From the middle of the top to the middle of the right side.   */
    float lit;     /**< How much of it is drawn.                                      */
    float end_x;   /**< The column where that ends.                                   */
    float end_y;   /**< Its row.                                                      */
    bool  whole;   /**< All of it is drawn.                                           */
} ring_t;

/**
 * @brief The distance between two points.
 * @param dx Their columns apart.
 * @param dy Their rows apart.
 * @return The distance.
 */
static float card_away(float dx, float dy)
{
    return sqrtf((dx * dx) + (dy * dy));
}

/**
 * @brief The point of the middle line @p along of the way round.
 * @param k     The line; its runs are set.
 * @param along From the middle of the top, clockwise.
 * @param x     Receives its column.
 * @param y     Receives its row.
 */
static void ring_point(const ring_t *k, float along, float *x, float *y)
{
    const float half   = RING_HALVES * k->quarter;
    float       q      = along;
    bool        right  = true;
    bool        bottom = false;

    if ( half < q )
    {
        q     = (RING_HALVES * half) - q;
        right = false;
    }
    if ( k->quarter < q )
    {
        q      = half - q;
        bottom = true;
    }
    if ( k->top >= q )
    {
        *x = RING_MID_X + q;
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

/**
 * @brief The coverage of one pixel of the border.
 *
 * The pixel is folded onto the top right quarter, where its nearest point of
 * the middle line gives how far it is from it and how far round it stands.
 *
 * @param k  The line.
 * @param px The pixel's middle: its column.
 * @param py Its row.
 * @return 0 to 255.
 */
static uint8_t ring_cover(const ring_t *k, float px, float py)
{
    const bool  right  = (RING_MID_X <= px);
    const bool  bottom = (RING_MID_Y <= py);
    const float cx     = RING_X1 - RING_R;
    const float cy     = RING_Y0 + RING_R;
    float       fx     = px;
    float       fy     = py;
    float       along  = 0.0F;
    float       away   = 0.0F;
    uint8_t     cover  = 0U;

    if ( !right )
    {
        fx = (float)KODE_CARD_RING_W - px;
    }
    if ( bottom )
    {
        fy = (float)KODE_CARD_RING_H - py;
    }

    const bool corner = (fx > cx) && (fy < cy);
    const bool side   = (!corner) && ((RING_X1 - fx) < (fy - RING_Y0));

    if ( corner )
    {
        away = fabsf(card_away(fx - cx, cy - fy) - RING_R);
    }
    else if ( side )
    {
        away = fabsf(RING_X1 - fx);
    }
    else
    {
        away = fabsf(fy - RING_Y0);
    }
    if ( (RING_HALF + CARD_PIXEL_MID) > away )
    {
        if ( corner )
        {
            along = k->top + (atan2f(fx - cx, cy - fy) * RING_R);
        }
        else if ( side )
        {
            along = k->top + k->arc + (fy - cy);
        }
        else
        {
            along = fx - RING_MID_X;
        }
        if ( bottom )
        {
            along = (RING_HALVES * k->quarter) - along;
        }
        if ( !right )
        {
            along = (RING_HALVES * RING_HALVES * k->quarter) - along;
        }
        if ( (!k->whole) && (along > k->lit) )
        {
            /* Past the end: the round caps at both ends of what is lit. */
            away = fminf(card_away(px - RING_MID_X, py - RING_Y0), card_away(px - k->end_x, py - k->end_y));
        }
        cover = card_cover(away - RING_HALF);
    }
    return cover;
}

void kode_card_ring(uint8_t *a8, uint32_t permille)
{
    const int32_t wide   = (int32_t)KODE_CARD_RING_W;
    const int32_t high   = (int32_t)KODE_CARD_RING_H;
    const int32_t corner = (int32_t)KBSP_LCD_CORNER_R_PX;
    const int32_t band   = (int32_t)(RING_HALVES * RING_HALF);
    ring_t        k;

    k.top     = (RING_X1 - RING_R) - RING_MID_X;
    k.arc     = RING_QUARTER * RING_R;
    k.quarter = k.top + k.arc + (RING_MID_Y - (RING_Y0 + RING_R));
    k.whole   = (KODE_CARD_RING_FULL <= permille);
    k.lit     = (RING_HALVES * RING_HALVES * k.quarter * (float)permille) / (float)KODE_CARD_RING_FULL;
    k.end_x   = RING_MID_X;
    k.end_y   = RING_Y0;
    if ( !k.whole )
    {
        ring_point(&k, k.lit, &k.end_x, &k.end_y);
    }

    for ( int32_t y = 0; (0U < permille) && (y < high); y++ )
    {
        /* How far in from each side the row holds ink: all of it along the top
         * and the bottom, the corner beside them, the border's width between. */
        const float py    = (float)y + CARD_PIXEL_MID;
        int32_t     reach = band;

        if ( (band > y) || ((high - band) <= y) )
        {
            reach = wide / 2;
        }
        else if ( (corner > y) || ((high - corner) <= y) )
        {
            reach = corner;
        }
        else
        {
            /* between the corners */
        }
        for ( int32_t x = 0; x < reach; x++ )
        {
            const int32_t left  = (y * wide) + x;
            const int32_t right = ((y + 1) * wide) - 1 - x;

            a8[left]  = ring_cover(&k, (float)x + CARD_PIXEL_MID, py);
            a8[right] = ring_cover(&k, (float)(wide - 1 - x) + CARD_PIXEL_MID, py);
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

    return (card_away(fmaxf(qx, 0.0F), fmaxf(qy, 0.0F)) + fminf(fmaxf(qx, qy), 0.0F)) - r;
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
