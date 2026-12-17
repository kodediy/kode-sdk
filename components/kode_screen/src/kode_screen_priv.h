/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_screen_priv.h
 * @brief What the halves of kode_screen share. Private; never installed.
 */
#ifndef KODE_SCREEN_PRIV_H_
#define KODE_SCREEN_PRIV_H_

/* cppcheck-suppress misra-c2012-17.1 ; the printf-style calls hand their list to kode_text_vformat() */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kdrv_qmc5883p.h"
#include "kode.h"
#include "kode_internal.h"
#include "kstage_body.h"
#include "kstage_node.h"

/** @brief Bits of a node handle that hold its place on the screen: 0 is the screen, 1 and up its widgets. */
#define KODE_WIDGET_PLACE_BITS 6U

/** @brief Mask of those bits. */
#define KODE_WIDGET_PLACE_MASK (((uint32_t)1U << KODE_WIDGET_PLACE_BITS) - 1U)

/** @brief Bits of a node handle that hold the number of the kept screen it belongs to. */
#define KODE_NODE_SLOT_BITS 4U

/** @brief Mask of the slot bits, before they are shifted into a handle. */
#define KODE_NODE_SLOT_MASK (((uint32_t)1U << KODE_NODE_SLOT_BITS) - 1U)

/** @brief Bits of a node handle that say it names a stage node: one, under the slot. */
#define KODE_NODE_STAGE_BITS 1U

/** @brief Bits of a node handle that hold a screen's generation. */
#define KODE_NODE_GEN_BITS (32U - KODE_NODE_SLOT_BITS - KODE_NODE_STAGE_BITS - KODE_WIDGET_PLACE_BITS)

/** @brief Mask of a screen's generation before it is shifted into a node. */
#define KODE_WIDGET_GEN_MASK (((uint32_t)1U << KODE_NODE_GEN_BITS) - 1U)

/** @brief Where the generation sits in a node handle. */
#define KODE_NODE_GEN_SHIFT KODE_WIDGET_PLACE_BITS

/** @brief Where the stage flag sits in a node handle: over the generation. */
#define KODE_NODE_STAGE_SHIFT (KODE_WIDGET_PLACE_BITS + KODE_NODE_GEN_BITS)

/** @brief The stage flag in a node handle: set for a stage node, clear for a screen or a widget. */
#define KODE_NODE_STAGE_FLAG ((uint32_t)1U << KODE_NODE_STAGE_SHIFT)

/** @brief KODE_SCREEN_OP_STAGE_ADD's num[0]: the node's kind in the low byte. */
#define KODE_STAGE_ADD_KIND_MASK 0xFFU

/** @brief KODE_SCREEN_OP_STAGE_ADD's num[0]: the node is added hidden, its showing noted for the frame. */
#define KODE_STAGE_ADD_HIDDEN ((uint32_t)1U << 8U)

_Static_assert((uint32_t)KSTAGE_NODE_KIND_COUNT <= KODE_STAGE_ADD_KIND_MASK, "a kind fits the add's low byte");

/** @brief Where the slot sits in a node handle: the top bits. */
#define KODE_NODE_SLOT_SHIFT (KODE_NODE_STAGE_SHIFT + KODE_NODE_STAGE_BITS)

/** @brief Bits of a stage node's handle that hold its place on its screen's stage. */
#define KODE_STAGE_PLACE_BITS 8U

/** @brief Mask of those bits. */
#define KODE_STAGE_PLACE_MASK (((uint32_t)1U << KODE_STAGE_PLACE_BITS) - 1U)

/** @brief Bits of a stage node's handle that hold its generation. */
#define KODE_STAGE_GEN_BITS (KODE_NODE_STAGE_SHIFT - KODE_STAGE_PLACE_BITS)

/** @brief Mask of a stage node's generation before it is shifted into a handle. */
#define KODE_STAGE_GEN_MASK (((uint32_t)1U << KODE_STAGE_GEN_BITS) - 1U)

/** @brief The place that names the screen itself; its widgets are 1 and up. */
#define KODE_NODE_PLACE_ROOT 0U

_Static_assert(((uint32_t)1U << KODE_NODE_SLOT_BITS) >= KODE_SCREENS_MAX, "a slot fits its bits");
_Static_assert(((uint32_t)1U << KODE_WIDGET_PLACE_BITS) >= (KODE_WIDGETS_MAX + 1U),
               "the root and every widget fit the place bits");
_Static_assert(((uint32_t)1U << KODE_STAGE_PLACE_BITS) == KSTAGE_NODES_MAX, "every stage node fits the place bits");

/** @brief Alignment of a canvas's pixels: a cache line of the PSRAM. */
#define KODE_CANVAS_ALIGN 64U

#define KODE_TEXT_RGB_MASK    0x00FFFFFFU  /**< A request's colour word, a text's or a paint's: 0xRRGGBB in its low bytes. */
#define KODE_TEXT_ALIGN_SHIFT 24U          /**< Where the alignment sits in that word: its top byte.      */

/** @brief Bytes of one canvas pixel (RGB565). */
#define KODE_CANVAS_PIXEL_BYTES 2U

/**
 * @brief The handle of a node of a kept screen.
 * @param slot  The kept screen, from 0 to KODE_SCREENS_MAX - 1.
 * @param gen   The screen's generation.
 * @param place KODE_NODE_PLACE_ROOT for the screen itself, 1 and up for its widgets.
 * @return The handle; 0 only for slot 0, generation 0 and the root, which names nothing.
 */
static inline uint32_t kode_node_make(uint32_t slot, uint32_t gen, uint32_t place)
{
    return ((slot & KODE_NODE_SLOT_MASK) << KODE_NODE_SLOT_SHIFT)
           | ((gen & KODE_WIDGET_GEN_MASK) << KODE_NODE_GEN_SHIFT) | (place & KODE_WIDGET_PLACE_MASK);
}

/**
 * @brief Take a node handle of a screen or a widget apart.
 * @param node  The handle.
 * @param slot  Out: the kept screen; may be NULL.
 * @param gen   Out: the screen's generation; may be NULL.
 * @param place Out: the place, KODE_NODE_PLACE_ROOT for the screen itself; may be NULL.
 * @return false for the handle 0, which names nothing, and for a stage node's;
 *         the outs are then untouched.
 */
static inline bool kode_node_split(uint32_t node, uint32_t *slot, uint32_t *gen, uint32_t *place)
{
    const bool named = (0U != node) && (0U == (node & KODE_NODE_STAGE_FLAG));

    if ( named )
    {
        if ( NULL != slot )
        {
            *slot = (node >> KODE_NODE_SLOT_SHIFT) & KODE_NODE_SLOT_MASK;
        }
        if ( NULL != gen )
        {
            *gen = (node >> KODE_NODE_GEN_SHIFT) & KODE_WIDGET_GEN_MASK;
        }
        if ( NULL != place )
        {
            *place = node & KODE_WIDGET_PLACE_MASK;
        }
    }
    return named;
}

/**
 * @brief The handle of a stage node.
 * @param slot  The kept screen, from 0 to KODE_SCREENS_MAX - 1.
 * @param gen   The node's generation, 1 to KODE_STAGE_GEN_MASK.
 * @param place Its place on the screen's stage, 0 to KSTAGE_NODES_MAX - 1.
 * @return The handle; never 0, since the stage flag is set.
 */
static inline uint32_t kode_stage_node_make(uint32_t slot, uint32_t gen, uint32_t place)
{
    return ((slot & KODE_NODE_SLOT_MASK) << KODE_NODE_SLOT_SHIFT) | KODE_NODE_STAGE_FLAG
           | ((gen & KODE_STAGE_GEN_MASK) << KODE_STAGE_PLACE_BITS) | (place & KODE_STAGE_PLACE_MASK);
}

/**
 * @brief Take a stage node's handle apart.
 * @param node  The handle.
 * @param slot  Out: the kept screen; may be NULL.
 * @param gen   Out: the node's generation; may be NULL.
 * @param place Out: its place on the stage; may be NULL.
 * @return false for a handle that is no stage node's; the outs are then untouched.
 */
static inline bool kode_stage_node_split(uint32_t node, uint32_t *slot, uint32_t *gen, uint32_t *place)
{
    const bool named = (0U != (node & KODE_NODE_STAGE_FLAG));

    if ( named )
    {
        if ( NULL != slot )
        {
            *slot = (node >> KODE_NODE_SLOT_SHIFT) & KODE_NODE_SLOT_MASK;
        }
        if ( NULL != gen )
        {
            *gen = (node >> KODE_STAGE_PLACE_BITS) & KODE_STAGE_GEN_MASK;
        }
        if ( NULL != place )
        {
            *place = node & KODE_STAGE_PLACE_MASK;
        }
    }
    return named;
}

/**
 * @brief A float's bits, as a request or a frame's change carries them.
 * @param v The value.
 * @return Its bits.
 */
static inline int32_t kode_f32_bits(float v)
{
    int32_t bits = 0;

    /* cppcheck-suppress misra-c2012-21.15 ; a float's bits are copied whole into a word of its size */
    (void)memcpy(&bits, &v, sizeof(bits));
    return bits;
}

/**
 * @brief The float a request's or a change's bits carry.
 * @param bits The bits, from kode_f32_bits().
 * @return The value.
 */
static inline float kode_bits_f32(int32_t bits)
{
    float v = 0.0f;

    /* cppcheck-suppress misra-c2012-21.15 ; a float's bits are copied whole into a word of its size */
    (void)memcpy(&v, &bits, sizeof(v));
    return v;
}

_Static_assert(sizeof(float) == sizeof(int32_t), "a float's bits fit a request's number");

/** @brief No kept screen: none is being built, none is on the glass. */
#define KODE_SLOT_NONE KODE_SCREENS_MAX

/** @brief The screen's half of the standard layer's Active Object (kode_screen.c). */
extern const kode_screen_ops_t kode_screen_ops;

/**
 * @brief The stages' engine, the one of the boot: made by
 *        kode_screen_ops.prepare(), in the first screen call's task, and
 *        handed to every screen's holder and widget stage. The screen's task
 *        alone calls on it after.
 * @return The engine; NULL before prepare() made it.
 */
struct kode_stages *kode_screen_engine(void);

/**
 * @brief Say that the button at @p place of the kept screen @p slot, @p gen was tapped.
 *
 * Called by the screen's half on the Active Object's thread. Takes no lock
 * (the caller's half may hold it while it waits for that very thread). The
 * caller hands over only taps on the screen it shows. A tap counts for nothing
 * when it is meant for an older screen of the slot or for a place past the last.
 *
 * @param slot  The kept screen.
 * @param gen   The screen's generation, as the screen request carried it.
 * @param place The button's place on the screen, from 0.
 */
void kode_widget_tapped(uint32_t slot, uint32_t gen, uint32_t place);

/**
 * @brief Keep the value a finger gave the widget at @p place of the kept screen @p slot, @p gen.
 *
 * Called by the screen's half on the Active Object's thread, before it sends
 * the widget's signal, so the app reads the value its listener hears of.
 * Takes only the connections' lock, which no caller holds across a request.
 * A value for an older screen of the slot is dropped.
 *
 * @param slot  The kept screen.
 * @param gen   The screen's generation, as the screen request carried it.
 * @param place The widget's place on the screen, from 0.
 * @param value Its value: a switch's 0 or 1, a slider's number.
 */
void kode_widget_value_changed(uint32_t slot, uint32_t gen, uint32_t place, int32_t value);

/**
 * @brief The screen being built: the one every add goes to.
 *
 * Called with kode_widget.c's screen lock held. Before any screen was made,
 * the first add makes a screen with no title and shows it, as a screen of
 * kode_screen_new() would be.
 *
 * @param slot Out: the kept screen.
 * @param gen  Out: its generation.
 * @return true when a screen is being built; false with the task's error set
 *         ("no screen is being built" once it was removed).
 */
bool kode_built_slot(uint32_t *slot, uint32_t *gen);

/* ---- The compass ---- */

#define KODE_COMPASS_WHO "kode_mag_calibrate"  /**< The call, as its errors name it. */

#define KODE_COMPASS_STEP_MS     50U    /**< Between two readings: the part converts at 50 Hz.           */
#define KODE_COMPASS_SPAN_MIN_MG 200    /**< The widest span must reach this: the Dot was turned.        */
#define KODE_COMPASS_GROWTH_MG   10     /**< A span grown by more than this found a new extreme, mG.     */
#define KODE_COMPASS_SETTLE_MS   3000U  /**< No span has grown for this long: the spans are complete.    */
#define KODE_COMPASS_AGREE_PCT   80U    /**< Every span is at least this per cent of the widest.         */
#define KODE_COMPASS_COVER_PCT   80U    /**< What the sheet shows once every span agrees; settling gives the rest. */
#define KODE_COMPASS_ROUND_PCT   30U    /**< The corrected readings' lengths fall in a band this many per cent of the field wide. */
#define KODE_COMPASS_ROUND_SHARE_PCT 95U /**< Per cent of the readings that band must hold: a stray few do not count. */
#define KODE_COMPASS_RESULT_MS   1500U  /**< How long the sheet says the compass is ready.               */
#define KODE_COMPASS_WHY_MS      3000U  /**< How long it asks to try again: the reason takes longer to read. */
#define KODE_COMPASS_READS_SLACK 8U     /**< Readings past the time limit's count that the clock may allow. */
#define KODE_COMPASS_READS_MAX   ((KODE_MAG_CALIBRATE_MS / KODE_COMPASS_STEP_MS) + KODE_COMPASS_READS_SLACK) /**< Readings a sweep keeps. */

/**
 * @brief Show the calibration's sheet over the app's screen, change it, or take it down.
 *
 * The app's widgets and canvases stay as they are, hidden while the sheet is up,
 * and its tasks may go on changing them.
 *
 * @param line What it says, shorter than KODE_SCREEN_TEXT_MAX; "" takes it down.
 * @param pct  The progress, per cent; 0 with "".
 * @return true when the screen took it; false with the task's error set.
 */
bool kode_screen_compass(const char *line, uint32_t pct);

/** @brief What the compass calibration reads and stores; kode_mag_calibrate() gives the real ones. */
typedef struct {
    bool (*read)(int32_t mg[KDRV_QMC5883P_AXES]);    /**< One raw reading, mG; false with the error set. */
    bool (*store)(const kdrv_qmc5883p_cal_t *corr);   /**< Keep the result; false with the error set.     */
} kode_compass_io_t;

/**
 * @brief Run the guided calibration on the glass with @p io.
 *
 * Its sheet shows a progress that never falls and is whole only on success; it
 * says the compass is ready for KODE_COMPASS_RESULT_MS, or what to do differently
 * for KODE_COMPASS_WHY_MS, and is then taken down.
 *
 * @param io The readings and the store.
 * @return true when the calibration was stored; false with the task's error set.
 */
bool kode_compass_run(const kode_compass_io_t *io);

/* ---- The rasterizer: RGB565 pixels, no lock ---- */

/** @brief A pixel grid: @c w by @c h halfwords, row after row. */
typedef struct {
    uint16_t *px;  /**< The pixels.  */
    uint32_t  w;   /**< Width.       */
    uint32_t  h;   /**< Height.      */
} kode_raster_t;

/**
 * @brief A colour as the canvas holds it.
 * @param rgb 0xRRGGBB; the top byte is ignored.
 * @return RGB565.
 */
uint16_t kode_raster_rgb565(kode_color_t rgb);

/**
 * @brief Fill the whole grid.
 * @param r The grid.
 * @param c RGB565.
 */
void kode_raster_clear(const kode_raster_t *r, uint16_t c);

/**
 * @brief Set one pixel; one outside the grid is skipped.
 * @param r The grid.
 * @param x Column.
 * @param y Row.
 * @param c RGB565.
 */
void kode_raster_point(const kode_raster_t *r, int32_t x, int32_t y, uint16_t c);

/**
 * @brief Draw a Bresenham line from the first point to the second.
 *
 * Only the part inside the grid. Both points are within +-KODE_DRAW_RANGE.
 *
 * @param r  The grid.
 * @param x0 First point's column.
 * @param y0 First point's row.
 * @param x1 Last point's column.
 * @param y1 Last point's row.
 * @param c  RGB565.
 */
void kode_raster_line(const kode_raster_t *r, int32_t x0, int32_t y0,
                      int32_t x1, int32_t y1, uint16_t c);

/**
 * @brief Draw a rectangle, filled or its one-pixel outline.
 *
 * Coordinates and sizes are within +-KODE_DRAW_RANGE; a size of 0 draws nothing.
 *
 * @param r      The grid.
 * @param x      Left column.
 * @param y      Top row.
 * @param w      Width, 0 or more.
 * @param h      Height, 0 or more.
 * @param c      RGB565.
 * @param filled true for the whole rectangle.
 */
void kode_raster_rect(const kode_raster_t *r, int32_t x, int32_t y, int32_t w,
                      int32_t h, uint16_t c, bool filled);

/**
 * @brief Draw a midpoint circle, filled or its one-pixel outline.
 *
 * Coordinates and radius are within +-KODE_DRAW_RANGE.
 *
 * @param r      The grid.
 * @param cx     Centre column.
 * @param cy     Centre row.
 * @param rad    Radius, 0 or more; 0 is one pixel.
 * @param c      RGB565.
 * @param filled true for the disc.
 */
void kode_raster_circle(const kode_raster_t *r, int32_t cx, int32_t cy,
                        int32_t rad, uint16_t c, bool filled);

/**
 * @brief Blend a picture of straight-alpha RGBA bytes over the grid.
 *
 * Only the part inside the grid. Each channel is
 * (src * a + dst * (255 - a) + 127) / 255, with the grid's pixel widened to
 * eight bits per channel and packed back; a 0 alpha leaves the pixel alone.
 *
 * @param r    The grid.
 * @param x    Column of the picture's left edge; within +-KODE_DRAW_RANGE.
 * @param y    Row of its top edge; within +-KODE_DRAW_RANGE.
 * @param rgba @p w * @p h pixels of four bytes, red first, rows top to bottom.
 * @param w    Width of the picture.
 * @param h    Height of the picture.
 */
void kode_raster_blend_rgba(const kode_raster_t *r, int32_t x, int32_t y,
                            const uint8_t *rgba, uint32_t w, uint32_t h);

/**
 * @brief Blend one colour over the grid through an eight-bit mask.
 *
 * The same arithmetic as kode_raster_blend_rgba() with the mask as alpha.
 *
 * @param r      The grid.
 * @param x      Column of the mask's left edge; within +-KODE_DRAW_RANGE.
 * @param y      Row of its top edge; within +-KODE_DRAW_RANGE.
 * @param mask   Rows of @p w bytes, @p stride bytes apart, top to bottom.
 * @param stride Bytes from one row of the mask to the next, at least @p w.
 * @param w      Width of the mask.
 * @param h      Height of the mask.
 * @param rgb    The colour, 0xRRGGBB.
 */
void kode_raster_blend_mask(const kode_raster_t *r, int32_t x, int32_t y,
                            const uint8_t *mask, uint32_t stride, uint32_t w,
                            uint32_t h, kode_color_t rgb);

/**
 * @brief Copy a block of RGB565 pixels over the grid; only the part inside it.
 * @param r      The grid.
 * @param x      Column of the block's left edge; within +-KODE_DRAW_RANGE.
 * @param y      Row of its top edge; within +-KODE_DRAW_RANGE.
 * @param px     Rows of @p w pixels, @p stride pixels apart, top to bottom.
 * @param stride Pixels from one row of the block to the next, at least @p w.
 * @param w      Width of the block.
 * @param h      Height of the block.
 */
void kode_raster_copy(const kode_raster_t *r, int32_t x, int32_t y, const uint16_t *px,
                      size_t stride, uint32_t w, uint32_t h);

/**
 * @brief Whether a position is within +-KODE_DRAW_RANGE.
 * @param x Column.
 * @param y Row.
 * @return true when it is; false with the task's error set.
 */
bool kode_draw_coords_ok(int32_t x, int32_t y);

/* ---- A PNG, decoded in the caller's task ---- */

/** @brief A decoded PNG: straight-alpha RGBA, rows top to bottom. */
typedef struct {
    uint32_t w;      /**< Width.                                                   */
    uint32_t h;      /**< Height.                                                  */
    uint8_t *rgba;   /**< w * h * 4 bytes of PSRAM, red first; kode_png_free().    */
} kode_png_t;

/** @brief What reading a PNG found. */
typedef enum {
    KODE_PNG_OK = 0,       /**< Decoded.                                            */
    KODE_PNG_NOT_PNG,      /**< Does not start with the PNG signature.              */
    KODE_PNG_TOO_BIG,      /**< Wider or taller than its room.                      */
    KODE_PNG_DAMAGED,      /**< Cut short, or its data does not add up.             */
    KODE_PNG_UNSUPPORTED,  /**< Valid, but interlaced.                              */
    KODE_PNG_NO_MEMORY     /**< PSRAM has no room for it.                           */
} kode_png_result_t;

/** @brief The room a PNG is read for: its largest sides, and the words that refuse a larger one. */
typedef enum {
    KODE_PNG_ROOM_GLASS = 0, /**< An image, a background or a canvas: up to the glass, 410 x 502. */
    KODE_PNG_ROOM_SHEET      /**< A sprite's or a crowd's sheet: up to KDRV_COMPOSE_SIDE_MAX a side. */
} kode_png_room_t;

/**
 * @brief Read a PNG's signature and header and nothing else.
 *
 * @param data The file.
 * @param len  Its size.
 * @param room The room it is read for.
 * @param w    Out: the width, also for KODE_PNG_TOO_BIG; 0 otherwise.
 * @param h    Out: the height, likewise.
 * @return KODE_PNG_OK when it is a PNG that fits its room;
 *         KODE_PNG_NOT_PNG, KODE_PNG_TOO_BIG, or KODE_PNG_DAMAGED when the
 *         header is cut short or has a zero side.
 */
kode_png_result_t kode_png_size(const uint8_t *data, uint32_t len, kode_png_room_t room, uint32_t *w, uint32_t *h);

/**
 * @brief Decode a PNG into RGBA.
 *
 * Untrusted input: the size is checked before anything is allocated, every
 * chunk is bounds-checked, and the inflated data must be exactly the size the
 * header implies. Handles 1 to 16 bits of gray, gray and alpha, RGB, palette
 * (with its transparency) and RGBA, not interlaced; a 16-bit sample keeps its
 * high byte. A gray or RGB colour key is ignored.
 *
 * @param data The file.
 * @param len  Its size.
 * @param room The room it is read for.
 * @param out  Out: the picture on KODE_PNG_OK; on KODE_PNG_TOO_BIG and
 *             KODE_PNG_NO_MEMORY only the size; zeroed at entry, so empty otherwise.
 * @return The result.
 */
kode_png_result_t kode_png_decode(const uint8_t *data, uint32_t len, kode_png_room_t room, kode_png_t *out);

/**
 * @brief Set the task's error for a PNG that did not decode.
 * @param path The file's path, as the caller typed it.
 * @param r    The result, not KODE_PNG_OK.
 * @param room The room it was read for: KODE_PNG_TOO_BIG's words name it.
 * @param w    The PNG's width, for KODE_PNG_TOO_BIG and KODE_PNG_NO_MEMORY,
 *             whose words name the bytes of its pixels.
 * @param h    Its height.
 */
void kode_png_say(const char *path, kode_png_result_t r, kode_png_room_t room, uint32_t w, uint32_t h);

/**
 * @brief Read a PNG file and decode it.
 * @param name The public call that reads, for its errors.
 * @param path "sd/..." or "flash/...".
 * @param room The room it is read for.
 * @param out  Out: the picture.
 * @return true on success; false with the task's error set.
 */
bool kode_png_load(const char *name, const char *path, kode_png_room_t room, kode_png_t *out);

/**
 * @brief Give back a picture's pixels.
 * @param p The picture; its pixels may be NULL.
 */
void kode_png_free(kode_png_t *p);

/**
 * @brief Swap red and blue in place: RGBA bytes become ARGB8888 as the engine reads it (B, G, R, A).
 * @param p The picture.
 */
void kode_png_swap_rb(kode_png_t *p);

/**
 * @brief Say that the screen has answered a text a caller is waiting for.
 *
 * Called by the screen's half on the Active Object's thread, for every
 * KODE_SCREEN_OP_DRAW_TEXT it takes, drawn or dropped. Takes no lock.
 *
 * @param wait  The request's num[3], as the caller made it.
 * @param drawn true when the text was drawn; false when it was dropped, and
 *              the call fails "the text could not be drawn".
 */
void kode_widget_text_done(uint32_t wait, bool drawn);

/* ---- The callers waiting for the screen's answer: a text drawn, or a frame ---- */

#define KODE_WAIT_SLOTS     4U     /**< Callers waiting at once; each has a semaphore of its own. */
#define KODE_WAIT_SLOT_MASK 0xFFU  /**< A wait word's low byte: the caller's slot.                 */
#define KODE_WAIT_NONE      KODE_WAIT_SLOT_MASK /**< The slot of a request nobody waits for.      */

/**
 * @brief Say that the screen has answered a frame a caller is waiting for.
 *
 * Called by the screen's half on the Active Object's thread, after the
 * frame. Takes no lock. A word whose slot is KODE_WAIT_NONE is nobody's. The
 * wait sets the caller's error once for each refusal it hears: a word it
 * heard already says nothing. One answer's refusal and bytes go to one of
 * its waiters, the one posted last, and 0 to the others.
 *
 * @param wait    The request's num[3], as the caller made it.
 * @param at_us   The frame's time: khal_time_us() when it was answered, cut to 32 bits.
 * @param refused The refusal that kept a stage's frame off the glass since the
 *                last answer, kode_stage_refusal_answer(); 0 for none.
 * @param bytes   The mask a label text refused since the last answer asked
 *                for, bytes, with KODE_STAGE_TEXT_NO_MEMORY for its cause
 *                (kode_stage_refusal_text_take()); 0 for none.
 */
void kode_widget_frame_done(uint32_t wait, uint32_t at_us, uint32_t refused, uint32_t bytes);

/**
 * @brief Forget the frames: the app's changes post one at a time again, as before its first wait.
 *
 * Changes noted and not yet handed over are dropped. The host cases' seam,
 * for a case's setup, which is an app that has not waited yet; the firmware
 * never forgets.
 */
void kode_widget_frame_forget(void);

/* ---- A frame's changes, handed to the Active Object whole ---- */

/** @brief Texts one frame holds: a whole screen's widgets and every node of its
 *         stage, so no text set between two waits sends the frame's changes
 *         ahead; the block is PSRAM (khal_alloc_psram()). */
#define KODE_FRAME_TEXTS_MAX (KODE_WIDGETS_MAX + KODE_STAGE_NODES_MAX)

/** @brief One property change of a frame. */
typedef struct {
    uint32_t node;  /**< The widget or the stage node: kode_node_make() of its screen, generation
                         and place. */
    uint32_t prop;  /**< KODE_NODE_PROP_*.                                                 */
    int32_t  a;     /**< The property's first value.                                       */
    int32_t  b;     /**< Its second value.                                                 */
    uint32_t text;  /**< KODE_NODE_PROP_TEXT: the index of its text in the block.          */
} kode_frame_change_t;

/** @brief A frame's changes: from khal_alloc_psram() on the app's side, freed by the Active Object. */
struct kode_frame {
    uint32_t            count;                                      /**< Changes held.                 */
    uint32_t            texts;                                      /**< Texts held.                   */
    kode_frame_change_t change[KODE_FRAME_CHANGES_MAX];             /**< The changes, in the order noted. */
    char                text[KODE_FRAME_TEXTS_MAX][KODE_SCREEN_TEXT_MAX]; /**< The texts the changes name. */
};

/** @brief A frame's changes; the request carries the pointer (KodeScreenReqEvt.frame). */
typedef struct kode_frame kode_frame_t;

_Static_assert(KODE_FRAME_TEXTS_MAX <= KODE_FRAME_CHANGES_MAX, "every text a frame holds is a change's");

/* ---- Posting to the Active Object, for the app's halves ---- */

/** @brief What one request posts: a KodeScreenReqEvt's fields, the text by pointer. */
typedef struct {
    uint8_t       op;                         /**< KODE_SCREEN_OP_*.                                   */
    uint32_t      slot;                       /**< The kept screen it is for.                          */
    uint32_t      widget;                     /**< The widget's place, or a stage node's.              */
    int32_t       num[KODE_SCREEN_REQ_NUMS];  /**< The request's numbers.                              */
    const char   *text;                       /**< Its text; "" for none.                              */
    const char   *unit;                       /**< Sent after the text's NUL, or NULL.                 */
    kode_frame_t *frame;                      /**< KODE_SCREEN_OP_FRAME's changes, or NULL; the screen's once posted. */
    const void   *glyphs;                     /**< KODE_SCREEN_OP_ICON: the kit's row of the glyph's images, or NULL. */
    uint8_t      *pixels;                     /**< A picture or a texture, or NULL; the screen's once posted. */
    struct kode_stage_screen *stage;          /**< KODE_SCREEN_OP_NEW's and _MAKE's stage holder, or NULL; the
                                                   screen's once posted. */
    struct kode_wstage *widgets;              /**< KODE_SCREEN_OP_NEW's and _MAKE's widget stage, or NULL; the
                                                   screen's once posted. */
} kode_send_t;

/**
 * @brief Whether the app waits for frames: a property change is then noted for the frame.
 * @return true from the app's first kode_screen_wait_frame() until the screen starts over.
 */
bool kode_screen_frames_waited(void);

/**
 * @brief The prologue of a public screen call: kode_enter(), then the screen attached.
 * @param name The public name of the call, for its errors.
 * @return true when the call may go on; false with the error set.
 */
bool kode_screen_enter(const char *name);

/**
 * @brief The prologue of a screen call that posts: kode_enter(), the screen
 *        attached, then the screen lock taken.
 * @param name The public name of the call, for its errors.
 * @return true with the lock held; false with the error set and no lock.
 */
bool kode_screen_lock_enter(const char *name);

/**
 * @brief Take the screen lock for a question that changes nothing, leaving
 *        the caller's kode_error() as it is.
 * @return true when held; false when no screen call has run yet.
 */
bool kode_screen_lock_quiet(void);

/** @brief Give back the lock kode_screen_lock_enter() or kode_screen_lock_quiet() took. */
void kode_screen_lock_leave(void);

/**
 * @brief Post a request in its turn: the changes noted for a frame go first.
 *
 * The caller holds the screen lock.
 *
 * @param s What to post, already checked to fit.
 * @return true when posted; false with the error set ("the screen is busy").
 */
bool kode_screen_send(kode_send_t *s);

/**
 * @brief Send a property change of a stage node (KODE_SCREEN_OP_STAGE_SET):
 *        posted by itself, or noted in the frame once the app has waited for one.
 *
 * The caller holds the screen lock. A change of a property the frame holds
 * already takes its place, except a parent's, which keeps its order.
 *
 * @param s The request, already checked.
 * @return true when posted or noted; false with the error set.
 */
bool kode_screen_change_send(kode_send_t *s);

/* ---- A screen's stage: the app's half (kode_stage_app.c) ----
 *
 * What the app sees of a stage:
 * - Every screen has a stage, made when the screen is first shown on an
 *   open glass, or at its first node if that comes sooner, and kept while
 *   the screen is kept: with no node it draws its background.
 * - What the Active Object alone can refuse (a frame's passes, the display,
 *   the widgets' stage, a node it has no memory for) is said once in
 *   the log and once to a kode_screen_wait_frame(): two refusals between
 *   two waits reach the next wait and the one after it, the node's word
 *   first, then the frame's. A node the Active
 *   Object refused keeps its handle here; its changes are dropped there.
 */

/** @brief A texture handed with a stage node or a background, decoded in the caller's task. */
typedef struct {
    const char  *key;    /**< The file's path; NULL or "" for an anonymous texture, which is never shared. */
    uint8_t     *pixels; /**< @c w by @c h pixels of @c fmt from khal_alloc_psram(), taken on every
                              outcome; NULL to show the texture held under @c key. */
    uint32_t     w;      /**< Width, 1 to KSTAGE_TEX_SIDE_MAX. */
    uint32_t     h;      /**< Height, 1 to KSTAGE_TEX_SIDE_MAX. */
    kstage_fmt_t fmt;    /**< Their layout; a background's is no KSTAGE_FMT_A8. */
} kode_stage_tex_in_t;

/**
 * @brief A decoded picture as a texture: RGB565 when nothing shows through
 *        it, so it lands as a copy; BGRA8888 else.
 * @param path The file's path: the texture's key, and its name in an error.
 * @param png  The picture, its size checked; its pixels are taken on every outcome.
 * @param tex  Out: the texture, its pixels the caller's to hand on.
 * @return true with the texture; false with the error set when PSRAM has no room.
 */
bool kode_stage_tex_pack(const char *path, kode_png_t *png, kode_stage_tex_in_t *tex);

/**
 * @brief Whether the screen holds a texture under a key, so the caller need not decode it again.
 *
 * True from the post that carried it to the last removal of the nodes and
 * backgrounds that show it.
 *
 * @param key The file's path.
 * @return true when a node or a background of a kept screen shows it.
 */
bool kode_stage_tex_held(const char *key);

/**
 * @brief Add a node to the stage of the screen being built: a stage not
 *        made yet is made with it.
 *
 * Posted to the Active Object; it does not wait for a frame. A sprite
 * carries its texture; any other kind carries none. A label starts with no
 * text, and counts no texture: the mask of its text is its own.
 *
 * @param who    The public call, for its errors.
 * @param kind   What the node is; a canvas is refused (kode_stage_canvas_add()).
 * @param parent Its parent, a node of the same stage; 0 for the stage.
 * @param tex    A sprite's texture, its pixels taken on every outcome; NULL
 *               for any other kind.
 * @return The node's handle; 0 with kode_error() saying why: no screen, a
 *         stage that holds KODE_STAGE_NODES_MAX nodes already, a parent that
 *         names no node of it, a texture missing, of a size past
 *         KSTAGE_TEX_SIDE_MAX, one more than the KSTAGE_TEX_MAX textures the
 *         screens hold, no memory, or a busy screen.
 */
kode_node_t kode_stage_node_add(const char *who, kstage_kind_t kind, kode_node_t parent,
                                kode_stage_tex_in_t *tex);

/**
 * @brief Add a canvas node to the stage of the screen being built: RGB565
 *        pixels in PSRAM, opened under the node's handle, which the draw
 *        calls take. Posted; it does not wait for a frame.
 * @param who The public call, for its errors.
 * @param w   Width, 1 to KODE_CANVAS_WIDTH_MAX.
 * @param h   Height, 1 to KODE_CANVAS_HEIGHT_MAX.
 * @return The node's handle; 0 with kode_error() saying why: a size out of
 *         range, no memory (the bytes named), or a refusal of
 *         kode_stage_node_add().
 */
kode_node_t kode_stage_canvas_add(const char *who, uint32_t w, uint32_t h);

/**
 * @brief Give a stage label a new text, posted or noted for the next frame
 *        as kode_stage_node_set(); the text it has already posts nothing.
 * @param who  The public call, for its errors.
 * @param n    The label.
 * @param text The text, shorter than KODE_WIDGET_TEXT_MAX bytes.
 * @return true when posted, noted or the same; false with kode_error() saying
 *         why: no such node, a node that is no label, or a busy screen.
 */
bool kode_stage_label_set(const char *who, kode_node_t n, const char *text);

/**
 * @brief Say that a text is longer than its call takes:
 *        "<what> is too long (<max - 1> bytes at most)".
 * @param what "text", "title", "number", "unit" or "label".
 * @param max  The bytes it may take, NUL included.
 */
void kode_text_too_long(const char *what, uint32_t max);

/**
 * @brief Print a printf-style call's text, whole or not at all.
 * @param text Out: KODE_WIDGET_TEXT_MAX bytes.
 * @param fmt  The format, not NULL.
 * @param ap   Its arguments.
 * @return true when it fit; false with kode_error() set ("the format could
 *         not be printed", or "text is too long (127 bytes at most)").
 */
/* cppcheck-suppress misra-c2012-17.1 ; the list a printf-style call was given */
bool kode_text_vformat(char *text, const char *fmt, va_list ap);

/**
 * @brief Forget which text each label shows: a label's text was refused at a
 *        frame, which one is not said, so each label posts its next text even
 *        when it is the same. The caller holds the screen lock.
 */
void kode_stage_label_texts_forget(void);

/**
 * @brief The kind of the live stage node a handle names; the caller holds the screen lock.
 * @param n    The handle.
 * @param kind Out: the node's kstage_kind_t, untouched on false.
 * @return true when the handle names one; false with kode_error() "no such stage node".
 */
bool kode_stage_node_kind(kode_node_t n, uint32_t *kind);

/**
 * @brief Drop the connections of the stage node at @p place of the kept
 *        screen @p slot: the node is gone, and a node made in its place
 *        starts with none.
 *
 * Called by the app's half of the stage with the screen lock held; takes the
 * connections' lock. A slot with no kept screen does nothing.
 *
 * @param slot  The kept screen.
 * @param place The node's place on its stage.
 */
void kode_widget_stage_dropped(uint32_t slot, uint32_t place);

/**
 * @brief Whether a handle names a live stage canvas; the caller holds the screen lock.
 * @param n The handle.
 * @return true when it does; false with kode_error() "no such canvas".
 */
bool kode_stage_canvas_named(kode_node_t n);

/**
 * @brief Remove a stage node and every node under it. Posted; it does not wait for a frame.
 * @param who The public call, for its errors.
 * @param n   The node.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_node_remove(const char *who, kode_node_t n);

/**
 * @brief Change a stage node's property of whole numbers: VISIBLE, LAYER,
 *        COLOR, PARENT, MIRROR or OPACITY.
 *
 * Posted by itself, or noted for the next frame once the app has waited for one.
 * A colour is refused on a sprite, a group or a canvas.
 *
 * @param who  The public call, for its errors.
 * @param n    The node.
 * @param prop The KODE_NODE_PROP_*.
 * @param a    Its first value.
 * @param b    Its second value.
 * @return true when posted or noted; false with kode_error() saying why.
 */
bool kode_stage_node_set(const char *who, kode_node_t n, uint32_t prop, int32_t a, int32_t b);

/**
 * @brief Change a stage node's property of floats: POSITION, SIZE, SCALE, TURN or RADIUS.
 *
 * As kode_stage_node_set(). The values are finite; a rectangle's size and a
 * circle's radius are 0 or more, a line's run takes either sign, and the
 * other kinds have neither. A position is kept for kode_stage_node_move()
 * and kode_stage_node_get(); any other check is the caller's.
 *
 * @param who  The public call, for its errors.
 * @param n    The node.
 * @param prop The KODE_NODE_PROP_*.
 * @param a    Its first value.
 * @param b    Its second value; 0 for a property of one.
 * @return true when posted or noted; false with kode_error() saying why.
 */
bool kode_stage_node_setf(const char *who, kode_node_t n, uint32_t prop, float a, float b);

/**
 * @brief Move a stage node by a distance from the position kept for it, as
 *        kode_stage_node_setf() sets one; a new node's is (0, 0).
 * @param who The public call, for its errors.
 * @param n   The node.
 * @param dx  Stage pixels to the right; negative to the left.
 * @param dy  Stage pixels down; negative up.
 * @return true when posted or noted; false with kode_error() saying why.
 */
bool kode_stage_node_move(const char *who, kode_node_t n, float dx, float dy);

/**
 * @brief What a stage node's body holds of a property now (kode_motion_get()):
 *        its position, its speed, its size...
 * @param who  The public call, for its errors.
 * @param n    The node.
 * @param prop A property kode_motion_get() reads.
 * @param a    Out: its first value; untouched on a refusal.
 * @param b    Out: its second, likewise.
 * @return true when it names a node; false with kode_error() saying why.
 */
bool kode_stage_node_get(const char *who, kode_node_t n, uint32_t prop, float *a, float *b);

/**
 * @brief Add a decoded PNG to the stage of the screen being built as a sprite.
 *
 * kode_screen_add_sprite() after the file is read. A picture with no
 * transparency becomes KSTAGE_FMT_RGB565, any other KSTAGE_FMT_BGRA8888.
 *
 * @param path The file's path: the texture's key, and its name in an error.
 * @param png  The picture; its pixels are taken on every outcome.
 * @return The node; 0 with kode_error() saying why: a picture
 *         kode_stage_tex_ok() refuses, no memory, or a refusal of
 *         kode_stage_node_add().
 */
kode_node_t kode_stage_sprite_add(const char *path, kode_png_t *png);

/**
 * @brief Give a sprite a decoded PNG as its picture.
 *
 * kode_sprite_set_image() after the file is read, as kode_stage_sprite_add()
 * makes its texture.
 *
 * @param n    The sprite.
 * @param path The file's path: the texture's key, and its name in an error.
 * @param png  The picture; its pixels are taken on every outcome.
 * @return true when posted, or when the sprite shows @p path already; false
 *         with kode_error() saying why: a picture kode_stage_tex_ok()
 *         refuses, no memory, or a refusal of kode_stage_image_set().
 */
bool kode_stage_sprite_image(kode_node_t n, const char *path, kode_png_t *png);

/**
 * @brief Whether a sprite shows a file, so it need not be read again.
 * @param who  The public call, for its errors.
 * @param n    The sprite.
 * @param path The file's path.
 * @param same Out: true when the sprite shows it; untouched on a refusal.
 * @return true when @p n names a live sprite; false with kode_error() saying
 *         why ("no such stage node", "this stage node is not a sprite").
 */
bool kode_stage_sprite_shows(const char *who, kode_node_t n, const char *path, bool *same);

/**
 * @brief Give a sprite another texture. Posted; it does not wait for a frame.
 *
 * The sprite keeps its cut and the frame it shows; the texture it showed is
 * given back. A texture it shows already posts nothing.
 *
 * @param who The public call, for its errors.
 * @param n   The sprite.
 * @param tex The texture, its pixels taken on every outcome; NULL pixels for
 *            the one held under its key.
 * @return true when posted or the same; false with kode_error() saying why:
 *         no such sprite, a texture its frames do not cut evenly, or a
 *         refusal of kode_stage_node_add() for a texture.
 */
bool kode_stage_image_set(const char *who, kode_node_t n, kode_stage_tex_in_t *tex);

/**
 * @brief Cut a sprite's picture into equal frames and show the first.
 *        Posted, or noted for the next frame, as kode_stage_node_set().
 * @param who  The public call, for its errors.
 * @param n    The sprite.
 * @param cols Frames across.
 * @param rows Frames down.
 * @return true when posted or noted; false with kode_error() saying why.
 */
bool kode_stage_frames_set(const char *who, kode_node_t n, uint32_t cols, uint32_t rows);

/**
 * @brief Show one of a sprite's frames. Posted, or noted for the next
 *        frame, as kode_stage_node_set(): one change a frame, the last
 *        noted kept.
 * @param who   The public call, for its errors.
 * @param n     The sprite.
 * @param frame The frame.
 * @return true when posted or noted; false with kode_error() saying why.
 */
bool kode_stage_frame_show(const char *who, kode_node_t n, uint32_t frame);

/**
 * @brief Set the size of the stage of the screen being built. Posted.
 * @param who The public call, for its errors.
 * @param w   Width, 1 to KSTAGE_SIDE_MAX.
 * @param h   Height, 1 to KSTAGE_SIDE_MAX.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_size_set(const char *who, uint32_t w, uint32_t h);


/**
 * @brief Set the picture behind the screen being built: the texture over
 *        the background of its stage, made now or later. Posted.
 * @param who The public call, for its errors.
 * @param tex The texture, its pixels taken on every outcome; not a mask.
 * @return true when posted; false with kode_error() saying why, as kode_stage_node_add().
 */
bool kode_stage_bg_tex_set(const char *who, kode_stage_tex_in_t *tex);

/**
 * @brief Give back the reference a slot's background texture held: a colour
 *        set on its screen took the picture away.
 *
 * Called with the screen lock held.
 *
 * @param slot The kept screen.
 */
void kode_stage_app_bg_drop(uint32_t slot);

/**
 * @brief Forget a slot's stage nodes and give back the textures they held:
 *        the slot's screen started over or went.
 *
 * Called with the screen lock held.
 *
 * @param slot The kept screen.
 */
void kode_stage_app_screen_changed(uint32_t slot);

/* ---- A screen's bodies: the motion (kode_motion.c) ----
 *
 * One table of bodies per kept screen (kstage_body.h), by place, under a lock
 * of its own: the app's calls write it at once and ask it questions, the
 * Active Object steps the shown screen's. The app's half calls these with the
 * screen lock held; the lock is taken inside each, for a read or a write. */

/** @brief What kode_motion_set() sets. */
typedef enum {
    KODE_MOTION_SPEED = 0, /**< Its speed: @c a across, @c b down. */
    KODE_MOTION_PAD,       /**< Its speeds under the pad: @c a across, @c b down. */
    KODE_MOTION_STAY,      /**< It stays on the stage. */
    KODE_MOTION_BOUNCE,    /**< It bounces on the stage's edges. */
    KODE_MOTION_ANIMATE,   /**< Its frames a second: @c a; it goes round with no end. */
    KODE_MOTION_ONCE       /**< Its frames once at @c a a second, from frame 0, shown, hidden at the end. */
} kode_motion_t;

/** @brief What kode_motion_ask() asks or does. */
typedef enum {
    KODE_ASK_OFF = 0,      /**< Is @c a off the stage. */
    KODE_ASK_TOUCH,        /**< Does @c a touch @c b. */
    KODE_ASK_BOUNCE,       /**< Bounce @c a off @c b. */
    KODE_ASK_CROWD_TOUCH,  /**< The copy of crowd @c a that touches @c b. */
    KODE_ASK_CROWD_BOUNCE, /**< Bounce @c a off a copy of crowd @c b. */
    KODE_ASK_CROWD_PUT,    /**< Put copy @c a back. */
    KODE_ASK_CROWD,        /**< Is @c a a crowd: has it a copy. */
    KODE_ASK_COPY,         /**< Is @c a a crowd's copy. */
    KODE_ASK_IN            /**< Is @c a a crowd's copy that is in: its handle names nothing. */
} kode_ask_t;

/**
 * @brief Make the bodies' lock: the first screen call's.
 * @return true when it is made, also when it was already.
 */
bool kode_motion_start(void);

/**
 * @brief A slot's bodies, taken with its stage's first node.
 * @param slot The kept screen.
 * @return true when it has them; false with the error set.
 */
bool kode_motion_take(uint32_t slot);

/**
 * @brief A new node's body: at (0, 0), still.
 * @param slot   The kept screen.
 * @param place  Its place.
 * @param kind   Its kind.
 * @param parent Its parent's place; KSTAGE_BODY_NONE for the stage.
 * @param w      A sprite's frame's, or a canvas's, width; 0 for the other kinds.
 * @param h      Its height.
 * @param shown  It is shown, as the app sees it.
 */
void kode_motion_add(uint32_t slot, uint32_t place, kstage_kind_t kind, uint32_t parent, float w, float h,
                     bool shown);

/**
 * @brief A node's body gone with its place.
 * @param slot  The kept screen.
 * @param place Its place.
 */
void kode_motion_drop(uint32_t slot, uint32_t place);

/**
 * @brief Every body of a slot gone: its screen started over or went.
 * @param slot The kept screen.
 */
void kode_motion_clear(uint32_t slot);

/**
 * @brief The size of a slot's stage, for its edges.
 * @param slot The kept screen.
 * @param w    Width.
 * @param h    Height.
 */
void kode_motion_size(uint32_t slot, uint32_t w, uint32_t h);

/**
 * @brief A float property set on a node: a position (with no step behind
 *        it), a size, scales, a turn or a radius; any other changes nothing.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param prop  The KODE_NODE_PROP_*.
 * @param a     Its first value.
 * @param b     Its second value.
 */
void kode_motion_prop(uint32_t slot, uint32_t place, uint32_t prop, float a, float b);

/**
 * @brief A node shown or hidden.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param shown true when shown.
 */
void kode_motion_shown(uint32_t slot, uint32_t place, bool shown);

/**
 * @brief A node's new parent.
 * @param slot   The kept screen.
 * @param place  Its place.
 * @param parent The parent's place; KSTAGE_BODY_NONE for the stage.
 */
void kode_motion_parent(uint32_t slot, uint32_t place, uint32_t parent);

/**
 * @brief A sprite's frame's size, its frames and the one it shows.
 * @param slot   The kept screen.
 * @param place  Its place.
 * @param w      A frame's width.
 * @param h      Its height.
 * @param frames Its frames.
 * @param frame  The one shown.
 */
void kode_motion_cut(uint32_t slot, uint32_t place, float w, float h, uint32_t frames, uint32_t frame);

/**
 * @brief Make a sprite a crowd's copy.
 * @param slot  The kept screen.
 * @param place The copy's place.
 * @param crowd The crowd's place.
 */
void kode_motion_crowd(uint32_t slot, uint32_t place, uint32_t crowd);

/**
 * @brief Where a node is now, from its parent.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param x     Receives across.
 * @param y     Receives down.
 * @return true; false when the slot has no bodies.
 */
bool kode_motion_at(uint32_t slot, uint32_t place, float *x, float *y);

/**
 * @brief What a body holds of a property: a position, a size, scales, a
 *        turn, a radius, whether it is shown (1 or 0), or its speed.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param prop  KODE_NODE_PROP_POSITION, _SIZE, _SCALE, _TURN, _RADIUS,
 *              _VISIBLE, _MIRROR (1 or 0 each way), _CENTRE (1 when kept
 *              centred), _MOTION for its speed
 *              across and down, or _FRAME for the frame it shows and the
 *              frames it is cut into.
 * @param a     Receives its first value.
 * @param b     Receives its second; 0 for one that has none.
 * @return true; false when the slot has no bodies or the body has no such property.
 */
bool kode_motion_get(uint32_t slot, uint32_t place, uint32_t prop, float *a, float *b);

/**
 * @brief The middle of a body's box on the stage, as it is drawn: its
 *        parents' positions, its offset, scales and turn counted.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param x     Receives across.
 * @param y     Receives down.
 * @return true; false when the slot has no bodies.
 */
bool kode_motion_middle(uint32_t slot, uint32_t place, float *x, float *y);

/**
 * @brief Take a crowd's copy out at a place, in one hold of the lock, so no
 *        step sees it anywhere else (kstage_crowd_take()); its marks are
 *        cleared, as the caller posts the copy itself.
 * @param slot  The kept screen.
 * @param crowd The crowd's place.
 * @param x     Across.
 * @param y     Down.
 * @return The copy's place; KSTAGE_BODY_NONE when every copy is out or the slot has no bodies.
 */
uint32_t kode_motion_spawn(uint32_t slot, uint32_t crowd, float x, float y);

/**
 * @brief Set a node's motion.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param what  What is set.
 * @param a     Its first value, as kode_motion_t says.
 * @param b     Its second.
 * @return true; false when the slot has no bodies.
 */
bool kode_motion_set(uint32_t slot, uint32_t place, kode_motion_t what, float a, float b);

/**
 * @brief Ask the bodies a question, or have a crowd or a bounce act.
 * @param slot The kept screen.
 * @param ask  What, as kode_ask_t says.
 * @param a    Its first place.
 * @param b    Its second place, where it takes one.
 * @return @p a for a yes, the copy's place for a crowd's answer;
 *         KSTAGE_BODY_NONE for a no, none, or a slot with no bodies.
 */
uint32_t kode_motion_ask(uint32_t slot, kode_ask_t ask, uint32_t a, uint32_t b);

/**
 * @brief A label's box, once its text is drawn: the Active Object's.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param w     The mask's width; 0 for no text.
 * @param h     Its height.
 * @param ox    Its left edge from the label's position.
 * @param oy    Its top edge from it.
 * @return true when the label is kept centred and moved for its new box.
 */
bool kode_motion_label(uint32_t slot, uint32_t place, uint32_t w, uint32_t h, int32_t ox, int32_t oy);

/**
 * @brief Keep a body's box centred at a point, and put it there now.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param x     The centre across, on the stage.
 * @param y     Down.
 */
void kode_motion_centre(uint32_t slot, uint32_t place, float x, float y);

/**
 * @brief Whether a slot's next step can move anything (kstage_bodies_live()).
 * @param slot The kept screen.
 * @param pad  The pad held.
 * @return true when it can.
 */
bool kode_motion_live(uint32_t slot, kstage_pad_t pad);

/**
 * @brief Step a slot's bodies and set what moved on its stage: the Active Object's.
 * @param slot The kept screen.
 * @param s    The seconds since the last step.
 * @param pad  The pad held.
 * @param h    Its stage holder.
 * @return true when a body changed.
 */
bool kode_motion_step(uint32_t slot, float s, kstage_pad_t pad, struct kode_stage_screen *h);

/* ---- A screen's stage: the games' calls of the app's half (kode_stage_app.c) ---- */

/**
 * @brief Set a stage node's motion, and post that it changed. Takes the screen lock.
 * @param who  The public call, for its errors.
 * @param n    The node.
 * @param what What is set.
 * @param a    Its first value, checked.
 * @param b    Its second.
 * @return true when posted or noted; false with kode_error() saying why.
 */
bool kode_stage_motion(const char *who, kode_node_t n, kode_motion_t what, float a, float b);

/**
 * @brief Ask a question of one stage node or two, or bounce one off another;
 *        a bounce posts where it put the node. Takes the screen lock.
 * @param who The public call, for its errors.
 * @param ask KODE_ASK_OFF, _TOUCH, _BOUNCE, _CROWD_TOUCH or _CROWD_BOUNCE.
 * @param a   The first node, or the crowd for KODE_ASK_CROWD_TOUCH.
 * @param b   The second, or the crowd for KODE_ASK_CROWD_BOUNCE; 0 for KODE_ASK_OFF.
 * @param out Receives the answer: @p a for a yes, a copy's handle for a
 *            crowd's; 0 for a no or none.
 * @return true when asked; false with kode_error() saying why.
 */
bool kode_stage_ask(const char *who, kode_ask_t ask, kode_node_t a, kode_node_t b, kode_node_t *out);

/**
 * @brief Add a hidden sprite to a crowd's group. Takes the screen lock.
 * @param who   The public call, for its errors.
 * @param crowd The crowd's group.
 * @param tex   The texture, its pixels taken on every outcome.
 * @return The copy; 0 with kode_error() saying why.
 */
kode_node_t kode_stage_copy_add(const char *who, kode_node_t crowd, kode_stage_tex_in_t *tex);

/**
 * @brief Bring a crowd's copy out, clean, at a place, and post it. Takes the screen lock.
 * @param who   The public call, for its errors.
 * @param crowd The crowd.
 * @param x     Across.
 * @param y     Down.
 * @return The copy; 0 with kode_error() saying why.
 */
kode_node_t kode_stage_spawn(const char *who, kode_node_t crowd, float x, float y);

/**
 * @brief A crowd's frames, for every copy: posted at frame 0 for the copies
 *        out, kept for the spawns to come. Checked as a sprite's cut.
 * @param who  The public call, for its errors.
 * @param c    The crowd.
 * @param cols Frames across, 1 or more.
 * @param rows Frames down, 1 or more.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_crowd_frames(const char *who, kode_node_t c, uint32_t cols, uint32_t rows);

/**
 * @brief A crowd's frames a second, for every copy: set on the copies out,
 *        kept for the spawns to come. The caller checks the rate.
 * @param who        The public call, for its errors.
 * @param c          The crowd.
 * @param per_second Frames a second; 0 stops them.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_crowd_animate(const char *who, kode_node_t c, float per_second);

/**
 * @brief Put every copy of a crowd that is out back in, as a remove puts one.
 * @param who The public call, for its errors.
 * @param c   The crowd.
 * @return true when every one is on its way back; false with kode_error() saying why.
 */
bool kode_stage_crowd_clear(const char *who, kode_node_t c);

/**
 * @brief Play a sprite's frames once, shown from frame 0, hidden at the end.
 * @param who        The public call, for its errors.
 * @param n          The sprite.
 * @param per_second Frames a second, checked.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_play_once(const char *who, kode_node_t n, float per_second);

/**
 * @brief Give a sprite's body its hit box.
 * @param who The public call, for its errors.
 * @param n   The sprite.
 * @param box The box in one frame's pixels, checked; w or h 0 for the whole picture.
 * @return true; false with kode_error() saying why.
 */
bool kode_stage_hit_box(const char *who, kode_node_t n, const kstage_box_t *box);

/**
 * @brief Keep a stage node's box centred at a point.
 * @param who The public call, for its errors.
 * @param n   The node.
 * @param x   The centre across, checked.
 * @param y   Down.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_centre(const char *who, kode_node_t n, float x, float y);

/**
 * @brief Write a body's hit box.
 * @param slot  The kept screen.
 * @param place Its place.
 * @param box   The box in one frame's pixels.
 */
void kode_motion_hit(uint32_t slot, uint32_t place, const kstage_box_t *box);

/**
 * @brief Post sparks or a shake for the stage of the screen being built. Takes the screen lock.
 * @param who The public call, for its errors.
 * @param op  KODE_SCREEN_OP_STAGE_BURST or KODE_SCREEN_OP_STAGE_SHAKE.
 * @param x   The burst's point across.
 * @param y   Its point down.
 * @param rgb Its colour.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_flourish(const char *who, uint8_t op, float x, float y, uint32_t rgb);

/**
 * @brief Post sparks out of the middle of a stage node as it is drawn, read
 *        once now, for the node's own stage. Takes the screen lock.
 * @param who The public call, for its errors.
 * @param n   The node.
 * @param rgb Their colour.
 * @return true when posted; false with kode_error() saying why.
 */
bool kode_stage_burst_from(const char *who, kode_node_t n, uint32_t rgb);

/**
 * @brief Add a decoded picture to the screen as an image widget.
 *
 * kode_screen_add_image() after the file is read: the pixels become the screen's on
 * success and are freed here on failure.
 *
 * @param path Names the picture in an error.
 * @param png  The picture; its pixels are taken on every outcome.
 * @return The widget; 0 with the error set.
 */
kode_widget_t kode_screen_image_add(const char *path, kode_png_t *png);

/**
 * @brief Set a decoded PNG as the background picture of the screen being built.
 *
 * The pixels are the screen's once it is posted, which frees them when the
 * picture is replaced or its screen goes; the caller's side never reads them
 * again. They are freed here when the post is refused.
 *
 * @param path Names the picture in an error.
 * @param png  The picture; its pixels are taken on every outcome.
 * @return true when posted; false with the error set.
 */
bool kode_screen_background_image_add(const char *path, kode_png_t *png);

/* ---- The canvases kept for the screen ---- */

/** @brief A canvas's pixels, kept until the screen has let go of them. */
typedef struct kode_canvasbuf kode_canvasbuf_t;

/**
 * @brief Take a canvas's black pixels and keep them under @p handle.
 * @param handle The canvas's number: kode_node_make() of its screen and place.
 * @param w      Width, 1 to KODE_CANVAS_WIDTH_MAX.
 * @param h      Height, 1 to KODE_CANVAS_HEIGHT_MAX.
 * @param refused Out: on NULL, the bytes of the block PSRAM refused, the
 *               canvas's record or its pixels; may be NULL.
 * @return The canvas; NULL when PSRAM has no room.
 */
kode_canvasbuf_t *kode_canvasbuf_open(kode_canvas_t handle, uint32_t w, uint32_t h, uint32_t *refused);

/**
 * @brief Keep a picture's pixels under @p handle: an image the screen shows.
 *
 * An image cannot be drawn on.
 *
 * @param handle The widget's number.
 * @param argb   @p w * @p h * 4 bytes from khal_alloc_psram() with
 *               KODE_CANVAS_ALIGN, ARGB8888 as the engine reads it.
 * @param w      Width.
 * @param h      Height.
 * @return The image, which now owns @p argb; NULL when there is no room for
 *         its record, and @p argb is still the caller's.
 */
kode_canvasbuf_t *kode_canvasbuf_adopt(kode_canvas_t handle, uint8_t *argb, uint32_t w, uint32_t h);

/**
 * @brief Free a canvas or image whose post was refused, or a stage canvas
 *        whose node is gone.
 * @param b The buffer from kode_canvasbuf_open() or kode_canvasbuf_adopt(); NULL does nothing.
 */
void kode_canvasbuf_drop(kode_canvasbuf_t *b);

/**
 * @brief The canvas kept under a handle: a stage canvas's, which the Active
 *        Object looks up by its node's handle.
 * @param handle The handle it was opened under.
 * @return The canvas, closed or not; NULL when none is kept under it.
 */
kode_canvasbuf_t *kode_canvasbuf_find(kode_canvas_t handle);

/**
 * @brief Close a stage canvas to the draw calls: its node is removed. The
 *        Active Object frees it (kode_canvasbuf_drop()) once the node is gone there.
 * @param handle The canvas's handle; one that names none does nothing.
 */
void kode_canvasbuf_close(kode_canvas_t handle);

/**
 * @brief The canvases' lock, as a stage canvas node takes it (kstage_lock_fn_t):
 *        the lock every draw holds, held while a frame copies the pixels.
 * @param ctx  The canvas; unused, the lock is every canvas's.
 * @param hold true to take it, false to give it back.
 */
void kode_canvasbuf_hold(void *ctx, bool hold);

/**
 * @brief Ask for a stage canvas's second buffer, for frames to read while the
 *        app draws on the other (kode_canvasbuf_front()). It is taken at the
 *        canvas's first draw, so pictures loaded after the canvas is added
 *        find the memory as one buffer left it; until then frames copy the
 *        canvas. Both buffers start with the canvas's pixels. With no memory
 *        for it the canvas keeps one buffer, which frames copy, and the log
 *        says so once for the canvas.
 * @param b The canvas, from kode_canvasbuf_open(); NULL, an image, or a canvas
 *          paired already does nothing.
 */
void kode_canvasbuf_pair(kode_canvasbuf_t *b);

/**
 * @brief The buffer a frame reads, as a stage canvas node asks for it
 *        (kstage_front_fn_t), called under the lock: when the canvas was
 *        drawn on since the last call, the rows it still owes are copied
 *        into it and it becomes the one frames read; the other comes back to
 *        the draws, owing the rows drawn since the last swap.
 * @param ctx The canvas.
 * @return Pixels no draw writes until the next call; NULL for a canvas with
 *         one buffer.
 */
const void *kode_canvasbuf_front(void *ctx);

/**
 * @brief Copy into every canvas drawn on since its last swap the rows it
 *        still owes, so the frame that swaps it copies none: the app's side
 *        of the swap, run before it waits for a frame.
 */
void kode_canvasbuf_settle(void);

/**
 * @brief Say which screen a slot holds now; a canvas of any other screen of the slot fails its draws.
 * @param slot The kept screen's slot.
 * @param gen  The screen's generation; 0 for a slot that holds none.
 */
void kode_canvasbuf_screen_changed(uint32_t slot, uint32_t gen);

/**
 * @brief Find the canvas at @p place of screen @p slot, @p gen (valid until that screen is retired).
 * @param slot  The kept screen's slot.
 * @param gen   The screen's generation.
 * @param place The canvas's place on the screen, from 0.
 * @return The canvas; NULL when there is none.
 */
kode_canvasbuf_t *kode_canvasbuf_get(uint32_t slot, uint32_t gen, uint32_t place);

/**
 * @brief The pixels of an image.
 * @param b A buffer the screen holds.
 * @param w Out: the width, 0 for a canvas.
 * @param h Out: the height, 0 for a canvas.
 * @return The ARGB8888 bytes; NULL for a canvas.
 */
uint8_t *kode_canvasbuf_image_view(const kode_canvasbuf_t *b, uint32_t *w, uint32_t *h);

/**
 * @brief Blend a colour through a mask into a canvas, as the screen's text does.
 *
 * Takes the same lock a draw does, so it waits for a draw in progress and a
 * draw waits for it; each holds it for one blend only. Marks the canvas drawn.
 *
 * @param b      A canvas the screen holds.
 * @param x      Column of the mask's left edge.
 * @param y      Row of its top edge.
 * @param mask   Eight-bit coverage, rows @p stride bytes apart.
 * @param stride Bytes from a row to the next.
 * @param w      Width.
 * @param h      Height.
 * @param color  The colour, 0xRRGGBB.
 * @return true when blended; false when there is no memory for the lock.
 */
bool kode_canvasbuf_blend_mask(kode_canvasbuf_t *b, int32_t x, int32_t y,
                               const uint8_t *mask, uint32_t stride, uint32_t w,
                               uint32_t h, kode_color_t color);

/**
 * @brief The pixels of a canvas.
 * @param b A canvas the screen holds.
 * @return Its grid; tasks may change the pixels under the reader, a halfword at a time.
 */
kode_raster_t kode_canvasbuf_view(const kode_canvasbuf_t *b);

/**
 * @brief Whether the canvas was drawn on since the last call; clears the mark (no lock).
 *
 * @param b A canvas the screen holds.
 * @return true when something was drawn.
 */
bool kode_canvasbuf_take_dirty(kode_canvasbuf_t *b);

/**
 * @brief Free every canvas of screen @p slot, @p gen, once the screen's objects for it are deleted.
 * @param slot The kept screen's slot.
 * @param gen  The generation of the screen that is gone from the slot.
 */
void kode_canvasbuf_retire(uint32_t slot, uint32_t gen);

/**
 * @brief Free the canvas or image at @p place of screen @p slot, @p gen, once its object is deleted.
 * @param slot  The kept screen's slot.
 * @param gen   The screen's generation.
 * @param place The widget's place on the screen, from 0.
 */
void kode_canvasbuf_retire_one(uint32_t slot, uint32_t gen, uint32_t place);

/**
 * @brief Change a property of a node of a kept screen: the one request every property rides on.
 *
 * Checks the handle, posts KODE_SCREEN_OP_NODE with @p prop and the values,
 * and keeps what the app's side must know (a removed widget's handle goes
 * stale).
 *
 * @param n    The node: a widget. A screen has none of these properties.
 * @param prop KODE_NODE_PROP_*.
 * @param a    The property's first value.
 * @param b    Its second value.
 * @return true when the screen has it on its way; false with kode_error() saying why.
 */
bool kode_node_post(kode_node_t n, uint32_t prop, int32_t a, int32_t b);

#endif /* KODE_SCREEN_PRIV_H_ */
