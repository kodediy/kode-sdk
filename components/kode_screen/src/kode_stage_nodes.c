/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_stage_nodes.c
 * @brief The stage's public calls: sprites, shapes, labels, canvases and groups added, the
 *        stage's size, and the properties only a stage node has. Each checks
 *        what it is given and hands it to the app's half of the stage
 *        (kode_stage_app.c). A sprite's file is read and decoded here, in the
 *        caller's task.
 */
#include "kode.h"

#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "khal_system.h"
#include "kdrv_compose.h"
#include "kode_screen_priv.h"
#include "kode_stage.h"
#include "kstage_node.h"
#include "kstage_px.h"
#include "kstage_tex.h"
#include "kui_tokens.h"

#define SPRITE_WHO        "kode_screen_add_sprite" /**< The sprite call's name, for its errors. */
#define SPRITE_RGBA_BYTES 4U                       /**< Bytes of a decoded pixel. */
#define SPRITE_565_BYTES  2U                       /**< Bytes of an RGB565 pixel. */
#define SPRITE_OPAQUE     0xFFU                    /**< A decoded pixel's alpha that hides what is under it. */
#define SPRITE_R          0U                       /**< Red's byte in a decoded pixel. */
#define SPRITE_G          1U                       /**< Green's byte. */
#define SPRITE_B          2U                       /**< Blue's byte. */
#define SPRITE_A          3U                       /**< Alpha's byte. */
#define BYTE_BITS         8U                       /**< Bits in a byte. */
#define SCALE_MAX         (KDRV_COMPOSE_SCALE_MAX / KDRV_COMPOSE_SCALE_ONE) /**< The largest scale, as a call takes it. */
#define LABEL_WHO         "kode_screen_add_label"  /**< The label call's name, for its errors. */
#define LABEL_SET_WHO     "kode_label_set_text"    /**< The label's text call's name. */
#define LABEL_RGB         KUI_PALETTE_LIGHT_GREY   /**< A new label's colour: the kit's text on the page (KUI_COLOR_TEXT_ON_BG). */
#define IMAGE_WHO         "kode_sprite_set_image"  /**< The sprite's picture call's name. */
#define FRAMES_WHO        "kode_sprite_set_frames" /**< The sprite's cut call's name. */
#define FRAME_WHO         "kode_sprite_set_frame"  /**< The sprite's frame call's name. */

/**
 * @brief Whether a handle names a stage node; when not, say what it names.
 * @param n    The handle.
 * @param what The property, for the error: "a widget has no <what>".
 * @return true for a stage node's handle, live or not; false with the error set.
 */
static bool stage_handle(kode_node_t n, const char *what)
{
    uint32_t   place = KODE_NODE_PLACE_ROOT;
    const bool ok    = kode_stage_node_split(n, NULL, NULL, NULL);

    if ( ok )
    {
        /* the seam checks it is live */
    }
    else if ( !kode_node_split(n, NULL, NULL, &place) )
    {
        kode_err_set("no such stage node");
    }
    else if ( KODE_NODE_PLACE_ROOT == place )
    {
        kode_err_set("a screen has no %s", what);
    }
    else
    {
        kode_err_set("a widget has no %s", what);
    }
    return ok;
}

/**
 * @brief Whether a value is a finite number, 0 or more.
 * @param v The value.
 * @return true when it is.
 */
static bool node_extent_ok(float v)
{
    return (0 != isfinite(v)) && (0.0f <= v);
}

/**
 * @brief Add a shape: the node, its colour, then its size, so it draws nothing until it has both.
 *
 * When the colour or the size cannot be posted the node is removed, the
 * remove retried for up to KODE_SCREEN_BUSY_MS as every post is. A screen
 * still busy after that keeps the node, of size 0 and so drawing nothing, its
 * place counted, until its screen goes.
 *
 * @param who  The public call, for its errors.
 * @param kind A rectangle, a circle or a line.
 * @param prop KODE_NODE_PROP_SIZE, or KODE_NODE_PROP_RADIUS for a circle.
 * @param a    Width, run across or radius.
 * @param b    Height or run down; 0 for a circle.
 * @param c    The colour.
 * @return The node; 0 with the error set.
 */
static kode_shape_t shape_add(const char *who, kstage_kind_t kind, uint32_t prop, float a, float b,
                              kode_color_t c)
{
    kode_shape_t n = kode_stage_node_add(who, kind, 0U, NULL);

    if ( 0U != n )
    {
        const uint32_t rgb = c & KODE_TEXT_RGB_MASK;
        bool           ok  = kode_stage_node_set(who, n, KODE_NODE_PROP_COLOR, (int32_t)rgb, 0);

        if ( ok )
        {
            ok = kode_stage_node_setf(who, n, prop, a, b);
        }
        if ( !ok )
        {
            /* The post's error is the one said, or the remove's when that is refused too. */
            (void)kode_stage_node_remove(who, n);
            n = 0U;
        }
    }
    return n;
}

kode_shape_t kode_screen_add_rect(float w, float h, kode_color_t c)
{
    kode_shape_t n  = 0U;
    bool         ok = kode_screen_enter("kode_screen_add_rect");

    if ( ok && (!node_extent_ok(w) || !node_extent_ok(h)) )
    {
        kode_err_set("a size is a finite number, 0 or more");
        ok = false;
    }
    if ( ok )
    {
        n = shape_add("kode_screen_add_rect", KSTAGE_NODE_RECT, KODE_NODE_PROP_SIZE, w, h, c);
    }
    return n;
}

kode_shape_t kode_screen_add_circle(float r, kode_color_t c)
{
    kode_shape_t n  = 0U;
    bool         ok = kode_screen_enter("kode_screen_add_circle");

    if ( ok && !node_extent_ok(r) )
    {
        kode_err_set("a radius is a finite number, 0 or more");
        ok = false;
    }
    if ( ok )
    {
        n = shape_add("kode_screen_add_circle", KSTAGE_NODE_CIRCLE, KODE_NODE_PROP_RADIUS, r, 0.0f, c);
    }
    return n;
}

kode_shape_t kode_screen_add_line(float dx, float dy, kode_color_t c)
{
    kode_shape_t n  = 0U;
    bool         ok = kode_screen_enter("kode_screen_add_line");

    if ( ok && ((0 == isfinite(dx)) || (0 == isfinite(dy))) )
    {
        kode_err_set("a line's run is a finite number");
        ok = false;
    }
    if ( ok )
    {
        n = shape_add("kode_screen_add_line", KSTAGE_NODE_LINE, KODE_NODE_PROP_SIZE, dx, dy, c);
    }
    return n;
}

kode_group_t kode_screen_add_group(void)
{
    return kode_stage_node_add("kode_screen_add_group", KSTAGE_NODE_GROUP, 0U, NULL);
}

kode_label_t kode_screen_add_label(const char *text)
{
    kode_label_t n  = 0U;
    bool         ok = kode_screen_enter(LABEL_WHO);

    if ( ok && (NULL == text) )
    {
        kode_err_set("text is NULL");
        ok = false;
    }
    if ( ok && (KODE_WIDGET_TEXT_MAX <= strlen(text)) )
    {
        kode_text_too_long("text", KODE_WIDGET_TEXT_MAX);
        ok = false;
    }
    if ( ok )
    {
        n = kode_stage_node_add(LABEL_WHO, KSTAGE_NODE_LABEL, 0U, NULL);
    }
    if ( 0U != n )
    {
        /* Its colour, then its text: a post refused removes it, as a shape's. */
        bool posted = kode_stage_node_set(LABEL_WHO, n, KODE_NODE_PROP_COLOR, (int32_t)LABEL_RGB, 0);

        if ( posted )
        {
            posted = kode_stage_label_set(LABEL_WHO, n, text);
        }
        if ( !posted )
        {
            (void)kode_stage_node_remove(LABEL_WHO, n);
            n = 0U;
        }
    }
    return n;
}

bool kode_label_set_text(kode_label_t l, const char *fmt, ...)
{
    uint32_t place = KODE_NODE_PLACE_ROOT;
    bool     ok    = kode_screen_enter(LABEL_SET_WHO);
    char     text[KODE_WIDGET_TEXT_MAX];

    if ( ok && (NULL == fmt) )
    {
        kode_err_set("format is NULL");
        ok = false;
    }
    if ( ok )
    {
        /* cppcheck-suppress misra-c2012-17.1 ; the list is handed straight to kode_text_vformat() */
        va_list ap;
        /* cppcheck-suppress misra-c2012-17.1 ; the same list */
        va_start(ap, fmt);
        ok = kode_text_vformat(text, fmt, ap);
        /* cppcheck-suppress misra-c2012-17.1 ; the same list */
        va_end(ap);
    }
    if ( !ok )
    {
        /* the error is set */
    }
    else if ( kode_stage_node_split(l, NULL, NULL, NULL) )
    {
        ok = kode_stage_label_set(LABEL_SET_WHO, l, text);
    }
    else if ( !kode_node_split(l, NULL, NULL, &place) )
    {
        kode_err_set("no such stage node");
        ok = false;
    }
    else if ( KODE_NODE_PLACE_ROOT == place )
    {
        kode_err_set("a screen is no label");
        ok = false;
    }
    else
    {
        kode_err_set("kode_widget_set_text() changes a widget's text");
        ok = false;
    }
    return ok;
}

kode_canvas_t kode_screen_add_stage_canvas(uint32_t w, uint32_t h)
{
    kode_canvas_t n = 0U;

    if ( kode_screen_enter("kode_screen_add_stage_canvas") )
    {
        n = kode_stage_canvas_add("kode_screen_add_stage_canvas", w, h);
    }
    return n;
}

/**
 * @brief Whether every pixel of a decoded picture hides what is under it.
 * @param png The picture.
 * @return true when none lets anything through.
 */
static bool png_opaque(const kode_png_t *png)
{
    const size_t n      = (size_t)png->w * png->h;
    bool         opaque = true;

    for ( size_t i = 0U; (i < n) && opaque; i++ )
    {
        opaque = (SPRITE_OPAQUE == png->rgba[(i * SPRITE_RGBA_BYTES) + SPRITE_A]);
    }
    return opaque;
}

/**
 * @brief An opaque picture as RGB565, in a block of its own; the decoded one is freed.
 * @param path Names the picture in an error.
 * @param png  The picture; its pixels are freed on every outcome.
 * @return The pixels; NULL with the error set when PSRAM has no room.
 */
static uint8_t *png_to_565(const char *path, kode_png_t *png)
{
    const size_t n     = (size_t)png->w * png->h;
    const size_t bytes = n * SPRITE_565_BYTES;
    /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is RGB565 pixels */
    uint16_t *const px = (uint16_t *)khal_alloc_psram(KDRV_COMPOSE_ALIGN, bytes);

    if ( NULL == px )
    {
        kode_err_set("%s: out of memory (%" PRIu32 " bytes)", path, (uint32_t)bytes);
    }
    else
    {
        for ( size_t i = 0U; i < n; i++ )
        {
            const uint8_t *const in  = &png->rgba[i * SPRITE_RGBA_BYTES];
            const uint32_t       rgb = ((uint32_t)in[SPRITE_R] << (2U * BYTE_BITS))
                                       | ((uint32_t)in[SPRITE_G] << BYTE_BITS) | (uint32_t)in[SPRITE_B];

            px[i] = kstage_px_rgb565(rgb);
        }
    }
    kode_png_free(png);
    /* cppcheck-suppress misra-c2012-11.3 ; the texture's bytes are the same block, read as its layout says */
    return (uint8_t *)px;
}

bool kode_stage_tex_pack(const char *path, kode_png_t *png, kode_stage_tex_in_t *tex)
{
    bool ok = true;

    tex->key = path;
    tex->w   = png->w;
    tex->h   = png->h;
    if ( png_opaque(png) )
    {
        tex->fmt    = KSTAGE_FMT_RGB565;
        tex->pixels = png_to_565(path, png);
        ok          = (NULL != tex->pixels);
    }
    else
    {
        kstage_tex_from_rgba(png->rgba, png->w * png->h);
        tex->fmt    = KSTAGE_FMT_BGRA8888;
        tex->pixels = png->rgba;
        png->rgba   = NULL;
    }
    return ok;
}

/**
 * @brief A decoded picture as a sprite's texture: RGB565 when nothing shows
 *        through it, BGRA8888 else.
 * @param path The file's path: the texture's key, and its name in an error.
 * @param png  The picture; its pixels are taken on every outcome.
 * @param tex  Out: the texture, its pixels the caller's to hand on.
 * @return true with the texture; false with the error set.
 */
static bool sprite_tex(const char *path, kode_png_t *png, kode_stage_tex_in_t *tex)
{
    bool ok = kode_stage_tex_ok(png->w, png->h);

    tex->key    = path;
    tex->pixels = NULL;
    tex->w      = png->w;
    tex->h      = png->h;
    tex->fmt    = KSTAGE_FMT_BGRA8888;
    if ( !ok )
    {
        kode_png_say(path, KODE_PNG_TOO_BIG, KODE_PNG_ROOM_SHEET, png->w, png->h);
        kode_png_free(png);
    }
    else
    {
        ok = kode_stage_tex_pack(path, png, tex);
    }
    return ok;
}

kode_node_t kode_stage_sprite_add(const char *path, kode_png_t *png)
{
    kode_node_t         node = 0U;
    kode_stage_tex_in_t tex;

    if ( sprite_tex(path, png, &tex) )
    {
        node = kode_stage_node_add(SPRITE_WHO, KSTAGE_NODE_SPRITE, 0U, &tex);
    }
    return node;
}

bool kode_stage_sprite_image(kode_node_t n, const char *path, kode_png_t *png)
{
    bool                ok = false;
    kode_stage_tex_in_t tex;

    if ( sprite_tex(path, png, &tex) )
    {
        ok = kode_stage_image_set(IMAGE_WHO, n, &tex);
    }
    return ok;
}

kode_sprite_t kode_screen_add_sprite(const char *path)
{
    kode_sprite_t node = 0U;
    bool          held = false;
    bool          load = false;
    bool          ok   = kode_screen_enter(SPRITE_WHO);

    if ( ok && (NULL == path) )
    {
        kode_err_set("path is NULL");
        ok = false;
    }
    if ( ok )
    {
        held = kode_stage_tex_held(path);
        load = !held;
    }
    if ( held )
    {
        /* One file, one texture: the sprite shows the one held. */
        kode_stage_tex_in_t tex = { path, NULL, 0U, 0U, KSTAGE_FMT_BGRA8888 };

        node = kode_stage_node_add(SPRITE_WHO, KSTAGE_NODE_SPRITE, 0U, &tex);
        if ( 0U == node )
        {
            /* The texture may have gone between the question and the add: read the file after all. */
            load = !kode_stage_tex_held(path);
        }
    }
    if ( load )
    {
        kode_png_t png = { 0U, 0U, NULL };

        /* The file is read and decoded before the screen's lock is taken. */
        if ( kode_png_load(SPRITE_WHO, path, KODE_PNG_ROOM_SHEET, &png) )
        {
            node = kode_stage_sprite_add(path, &png);
        }
    }
    return node;
}

/**
 * @brief Whether a handle names a stage node; when not, say it is no sprite.
 * @param n The handle.
 * @return true for a stage node's handle, live or not; false with the error set.
 */
static bool sprite_handle(kode_node_t n)
{
    uint32_t   place = KODE_NODE_PLACE_ROOT;
    const bool ok    = kode_stage_node_split(n, NULL, NULL, NULL);

    if ( ok )
    {
        /* the app's half checks it is a live sprite */
    }
    else if ( !kode_node_split(n, NULL, NULL, &place) )
    {
        kode_err_set("no such stage node");
    }
    else if ( KODE_NODE_PLACE_ROOT == place )
    {
        kode_err_set("a screen is no sprite");
    }
    else
    {
        kode_err_set("a widget is no sprite");
    }
    return ok;
}

bool kode_sprite_set_image(kode_sprite_t s, const char *path)
{
    bool same = false;
    bool load = false;
    bool ok   = kode_screen_enter(IMAGE_WHO);

    if ( ok && (NULL == path) )
    {
        kode_err_set("path is NULL");
        ok = false;
    }
    if ( ok )
    {
        ok = sprite_handle(s);
    }
    if ( ok )
    {
        ok = kode_stage_sprite_shows(IMAGE_WHO, s, path, &same);
    }
    if ( ok && !same )
    {
        load = !kode_stage_tex_held(path);
        if ( !load )
        {
            /* One file, one texture: the sprite shows the one held. */
            kode_stage_tex_in_t tex = { path, NULL, 0U, 0U, KSTAGE_FMT_BGRA8888 };

            ok = kode_stage_image_set(IMAGE_WHO, s, &tex);
            if ( !ok )
            {
                /* The texture may have gone between the question and the post: read the file after all. */
                load = !kode_stage_tex_held(path);
            }
        }
    }
    if ( load )
    {
        kode_png_t png = { 0U, 0U, NULL };

        /* The file is read and decoded before the screen's lock is taken. */
        ok = kode_png_load(IMAGE_WHO, path, KODE_PNG_ROOM_SHEET, &png);
        if ( ok )
        {
            ok = kode_stage_sprite_image(s, path, &png);
        }
    }
    return ok;
}

bool kode_sprite_set_frames(kode_sprite_t s, uint32_t columns, uint32_t rows)
{
    bool ok = kode_screen_enter(FRAMES_WHO);

    if ( ok )
    {
        ok = sprite_handle(s);
    }
    if ( ok )
    {
        ok = kode_stage_frames_set(FRAMES_WHO, s, columns, rows);
    }
    return ok;
}

bool kode_sprite_set_frame(kode_sprite_t s, uint32_t frame)
{
    bool ok = kode_screen_enter(FRAME_WHO);

    if ( ok )
    {
        ok = sprite_handle(s);
    }
    if ( ok )
    {
        ok = kode_stage_frame_show(FRAME_WHO, s, frame);
    }
    return ok;
}

bool kode_screen_set_stage_size(uint32_t w, uint32_t h)
{
    uint32_t sw = w;
    uint32_t sh = h;
    bool     ok = kode_screen_enter("kode_screen_set_stage_size");

    if ( ok && (0U == w) && (0U == h) )
    {
        sw = KODE_CANVAS_WIDTH_MAX;
        sh = KODE_CANVAS_HEIGHT_MAX;
    }
    if ( ok && ((0U == sw) || (0U == sh) || (KODE_CANVAS_WIDTH_MAX < sw) || (KODE_CANVAS_HEIGHT_MAX < sh)) )
    {
        kode_err_set("a stage is 1 to %" PRIu32 " wide and 1 to %" PRIu32 " high, or 0 x 0 for the glass",
                     (uint32_t)KODE_CANVAS_WIDTH_MAX, (uint32_t)KODE_CANVAS_HEIGHT_MAX);
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_size_set("kode_screen_set_stage_size", sw, sh);
    }
    return ok;
}

bool kode_node_set_parent(kode_node_t n, kode_node_t parent)
{
    bool ok = kode_screen_enter("kode_node_set_parent");

    if ( ok )
    {
        ok = stage_handle(n, "parent");
    }
    if ( ok )
    {
        ok = kode_stage_node_set("kode_node_set_parent", n, KODE_NODE_PROP_PARENT, (int32_t)parent, 0);
    }
    return ok;
}

bool kode_node_set_scale(kode_node_t n, float sx, float sy)
{
    bool ok = kode_screen_enter("kode_node_set_scale");

    if ( ok )
    {
        ok = stage_handle(n, "scale");
    }
    if ( ok && !kode_stage_scale_ok(sx, sy) )
    {
        const uint32_t most = SCALE_MAX;

        kode_err_set("a scale is a finite number from 0 to %" PRIu32, most);
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_node_setf("kode_node_set_scale", n, KODE_NODE_PROP_SCALE, sx, sy);
    }
    return ok;
}

bool kode_node_set_mirror(kode_node_t n, bool across, bool down)
{
    bool ok = kode_screen_enter("kode_node_set_mirror");

    if ( ok )
    {
        ok = stage_handle(n, "mirror");
    }
    if ( ok )
    {
        int32_t a = 0;
        int32_t b = 0;

        if ( across )
        {
            a = 1;
        }
        if ( down )
        {
            b = 1;
        }
        ok = kode_stage_node_set("kode_node_set_mirror", n, KODE_NODE_PROP_MIRROR, a, b);
    }
    return ok;
}

bool kode_node_set_turn(kode_node_t n, float degrees)
{
    bool ok = kode_screen_enter("kode_node_set_turn");

    if ( ok )
    {
        ok = stage_handle(n, "turn");
    }
    if ( ok && (0 == isfinite(degrees)) )
    {
        kode_err_set("a turn is a finite number of degrees");
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_node_setf("kode_node_set_turn", n, KODE_NODE_PROP_TURN, degrees, 0.0f);
    }
    return ok;
}

bool kode_node_set_opacity(kode_node_t n, uint8_t opacity)
{
    bool ok = kode_screen_enter("kode_node_set_opacity");

    if ( ok )
    {
        ok = stage_handle(n, "opacity");
    }
    if ( ok )
    {
        ok = kode_stage_node_set("kode_node_set_opacity", n, KODE_NODE_PROP_OPACITY, (int32_t)opacity, 0);
    }
    return ok;
}

bool kode_node_set_color(kode_node_t n, kode_color_t c)
{
    uint32_t place = KODE_NODE_PLACE_ROOT;
    bool     ok    = kode_screen_enter("kode_node_set_color");

    if ( ok )
    {
        if ( kode_node_split(n, NULL, NULL, &place) && (KODE_NODE_PLACE_ROOT != place) )
        {
            kode_err_set("kode_widget_set_color() paints a widget");
            ok = false;
        }
    }
    if ( ok )
    {
        ok = stage_handle(n, "colour");
    }
    if ( ok )
    {
        const uint32_t rgb = c & KODE_TEXT_RGB_MASK;

        ok = kode_stage_node_set("kode_node_set_color", n, KODE_NODE_PROP_COLOR, (int32_t)rgb, 0);
    }
    return ok;
}

/* ---- Games ---- */

/**
 * @brief Whether a handle names a stage node, the only node that moves.
 * @param n The handle.
 * @return true when it does; false with kode_error() saying why ("a widget
 *         does not move by itself" or "no such stage node").
 */
static bool mover(kode_node_t n)
{
    bool const ok = kode_stage_node_split(n, NULL, NULL, NULL);

    if ( ok )
    {
        /* a stage node's handle */
    }
    else if ( kode_node_split(n, NULL, NULL, NULL) )
    {
        kode_err_set("a widget does not move by itself");
    }
    else
    {
        kode_err_set("no such stage node");
    }
    return ok;
}

/**
 * @brief Set a stage node's motion: the prologue, the handle and the values checked.
 * @param who   The public call.
 * @param n     The node.
 * @param what  What is set.
 * @param a     Its first value.
 * @param b     Its second value.
 * @return As kode_stage_motion().
 */
static bool motion_set(const char *who, kode_node_t n, kode_motion_t what, float a, float b)
{
    bool ok = kode_screen_enter(who);

    if ( ok )
    {
        ok = mover(n);
    }
    if ( ok && (KODE_MOTION_SPEED == what) && ((0 == isfinite(a)) || (0 == isfinite(b))) )
    {
        kode_err_set("a speed is a finite number");
        ok = false;
    }
    if ( ok && (KODE_MOTION_PAD == what) && ((!node_extent_ok(a)) || (!node_extent_ok(b))) )
    {
        kode_err_set("a pad's speed is a finite number, 0 or more");
        ok = false;
    }
    if ( ok && (KODE_MOTION_ANIMATE == what) && ((!node_extent_ok(a)) || (KODE_ANIMATE_MAX < a)) )
    {
        kode_err_set("a rate is 0 to %" PRIu32 " frames a second", (uint32_t)KSTAGE_ANIMATE_MAX);
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_motion(who, n, what, a, b);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_set_speed(kode_node_t n, float x, float y)
{
    return motion_set("kode_node_set_speed", n, KODE_MOTION_SPEED, x, y);
}

/**
 * @brief Read a stage node's speed: the prologue and the handle checked.
 * @param who   The public call.
 * @param n     The node.
 * @param which 0 across, 1 down.
 * @return The speed; 0 with kode_error() saying why for a handle that names no stage node.
 */
static float speed_get(const char *who, kode_node_t n, uint32_t which)
{
    float x = 0.0f;
    float y = 0.0f;
    float v = 0.0f;

    if ( !kode_screen_enter(who) || !mover(n) )
    {
        /* the prologue or the handle said why */
    }
    else if ( kode_stage_node_get(who, n, KODE_NODE_PROP_MOTION, &x, &y) )
    {
        v = x;
        if ( 0U != which )
        {
            v = y;
        }
    }
    else
    {
        /* kode_stage_node_get() said why */
    }
    return v;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
float kode_node_get_speed_x(kode_node_t n)
{
    return speed_get("kode_node_get_speed_x", n, 0U);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
float kode_node_get_speed_y(kode_node_t n)
{
    return speed_get("kode_node_get_speed_y", n, 1U);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_move_with_pad(kode_node_t n, float x, float y)
{
    return motion_set("kode_node_move_with_pad", n, KODE_MOTION_PAD, x, y);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_stay_on_screen(kode_node_t n)
{
    return motion_set("kode_node_stay_on_screen", n, KODE_MOTION_STAY, 0.0f, 0.0f);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_bounce_on_edges(kode_node_t n)
{
    return motion_set("kode_node_bounce_on_edges", n, KODE_MOTION_BOUNCE, 0.0f, 0.0f);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_sprite_animate(kode_sprite_t s, float per_second)
{
    return motion_set("kode_sprite_animate", s, KODE_MOTION_ANIMATE, per_second, 0.0f);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_set_centre(kode_node_t n, float x, float y)
{
    bool ok = kode_screen_enter("kode_node_set_centre");

    if ( ok )
    {
        ok = stage_handle(n, "centre");
    }
    if ( ok && ((0 == isfinite(x)) || (0 == isfinite(y))) )
    {
        kode_err_set("a centre is a finite number");
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_centre("kode_node_set_centre", n, x, y);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_sprite_set_hit_box(kode_sprite_t s, float x, float y, float w, float h)
{
    bool ok = kode_screen_enter("kode_sprite_set_hit_box");

    if ( ok )
    {
        ok = sprite_handle(s);
    }
    if ( ok && ((0 == isfinite(x)) || (0 == isfinite(y)) || (!node_extent_ok(w)) || (!node_extent_ok(h))) )
    {
        kode_err_set("a hit box is finite, its width and height 0 or more");
        ok = false;
    }
    if ( ok )
    {
        const kstage_box_t box = { x, y, w, h };

        ok = kode_stage_hit_box("kode_sprite_set_hit_box", s, &box);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_sprite_play_once(kode_sprite_t s, float per_second)
{
    bool ok = kode_screen_enter("kode_sprite_play_once");

    if ( ok )
    {
        ok = sprite_handle(s);
    }
    if ( ok && ((!(0.0f < per_second)) || (KODE_ANIMATE_MAX < per_second)) )
    {
        kode_err_set("a rate to play once is more than 0 and %" PRIu32 " at most frames a second",
                     (uint32_t)KSTAGE_ANIMATE_MAX);
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_play_once("kode_sprite_play_once", s, per_second);
    }
    return ok;
}

/**
 * @brief Ask a question of stage nodes: the prologue and the handles checked.
 * @param who The public call.
 * @param ask What.
 * @param a   The first node or crowd.
 * @param b   The second, or 0 for none.
 * @return The answer, as kode_stage_ask() gives it; 0 for a no, none or an error.
 */
static kode_node_t motion_ask(const char *who, kode_ask_t ask, kode_node_t a, kode_node_t b)
{
    kode_node_t out = 0U;
    bool        ok  = kode_screen_enter(who);

    if ( ok )
    {
        ok = stage_handle(a, "box");
    }
    if ( ok && (KODE_ASK_OFF != ask) )
    {
        ok = stage_handle(b, "box");
    }
    if ( ok )
    {
        (void)kode_stage_ask(who, ask, a, b, &out);
    }
    return out;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_is_off_screen(kode_node_t n)
{
    bool off = true;
    bool ok  = kode_screen_enter("kode_node_is_off_screen");

    if ( ok )
    {
        ok = stage_handle(n, "box");
    }
    if ( ok )
    {
        kode_node_t out = 0U;

        if ( kode_stage_ask("kode_node_is_off_screen", KODE_ASK_OFF, n, 0U, &out) )
        {
            off = (0U != out);
        }
    }
    return off;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_touches(kode_node_t a, kode_node_t b)
{
    return 0U != motion_ask("kode_node_touches", KODE_ASK_TOUCH, a, b);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_node_bounce_off(kode_node_t a, kode_node_t b)
{
    return 0U != motion_ask("kode_node_bounce_off", KODE_ASK_BOUNCE, a, b);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
kode_sprite_t kode_crowd_touched_by(kode_crowd_t c, kode_node_t n)
{
    return motion_ask("kode_crowd_touched_by", KODE_ASK_CROWD_TOUCH, c, n);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
kode_sprite_t kode_crowd_bounce_off(kode_node_t a, kode_crowd_t c)
{
    return motion_ask("kode_crowd_bounce_off", KODE_ASK_CROWD_BOUNCE, a, c);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
kode_crowd_t kode_screen_add_crowd(const char *path, uint32_t most)
{
    const char *const who   = "kode_screen_add_crowd";
    kode_crowd_t      crowd = 0U;
    uint32_t          made  = 0U;
    bool              ok    = kode_screen_enter(who);

    if ( ok && (NULL == path) )
    {
        kode_err_set("path is NULL");
        ok = false;
    }
    if ( ok && (0U == most) )
    {
        kode_err_set("a crowd holds 1 copy or more");
        ok = false;
    }
    if ( ok )
    {
        crowd = kode_stage_node_add(who, KSTAGE_NODE_GROUP, 0U, NULL);
        ok    = (0U != crowd);
    }
    if ( ok && !kode_stage_tex_held(path) )
    {
        /* The first copy reads the file; the rest share its texture. */
        kode_png_t          png = { 0U, 0U, NULL };
        kode_stage_tex_in_t tex;

        ok = kode_png_load(who, path, KODE_PNG_ROOM_SHEET, &png);
        if ( ok )
        {
            ok = sprite_tex(path, &png, &tex);
        }
        if ( ok )
        {
            ok = (0U != kode_stage_copy_add(who, crowd, &tex));
            made++;
        }
    }
    for ( uint32_t i = made; ok && (i < most); i++ )
    {
        kode_stage_tex_in_t tex = { path, NULL, 0U, 0U, KSTAGE_FMT_BGRA8888 };

        ok = (0U != kode_stage_copy_add(who, crowd, &tex));
    }
    if ( (!ok) && (0U != crowd) )
    {
        /* Its copies go with it; the error said is the refusal's, which the removal's prologue forgets. */
        const char *const said = kode_error();
        char              why[KODE_WIDGET_TEXT_MAX];
        size_t            n    = 0U;

        while ( (n < (sizeof(why) - 1U)) && ('\0' != said[n]) )
        {
            why[n] = said[n];
            n++;
        }
        why[n] = '\0';
        (void)kode_stage_node_remove(who, crowd);
        kode_err_set("%s", why);
        crowd = 0U;
    }
    return crowd;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_crowd_set_frames(kode_crowd_t c, uint32_t columns, uint32_t rows)
{
    bool ok = kode_screen_enter("kode_crowd_set_frames");

    if ( ok )
    {
        ok = stage_handle(c, "frames");
    }
    if ( ok )
    {
        ok = kode_stage_crowd_frames("kode_crowd_set_frames", c, columns, rows);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_crowd_animate(kode_crowd_t c, float per_second)
{
    bool ok = kode_screen_enter("kode_crowd_animate");

    if ( ok )
    {
        ok = stage_handle(c, "frames");
    }
    if ( ok && ((!node_extent_ok(per_second)) || (KODE_ANIMATE_MAX < per_second)) )
    {
        kode_err_set("a rate is 0 to %" PRIu32 " frames a second", (uint32_t)KSTAGE_ANIMATE_MAX);
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_crowd_animate("kode_crowd_animate", c, per_second);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_crowd_remove_all(kode_crowd_t c)
{
    bool ok = kode_screen_enter("kode_crowd_remove_all");

    if ( ok )
    {
        ok = stage_handle(c, "copies");
    }
    if ( ok )
    {
        ok = kode_stage_crowd_clear("kode_crowd_remove_all", c);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
kode_sprite_t kode_crowd_spawn(kode_crowd_t c, float x, float y)
{
    kode_sprite_t copy = 0U;
    bool          ok   = kode_screen_enter("kode_crowd_spawn");

    if ( ok )
    {
        ok = stage_handle(c, "copies");
    }
    if ( ok && ((0 == isfinite(x)) || (0 == isfinite(y))) )
    {
        kode_err_set("a position is a number");
        ok = false;
    }
    if ( ok )
    {
        copy = kode_stage_spawn("kode_crowd_spawn", c, x, y);
    }
    return copy;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_screen_burst(float x, float y, kode_color_t color)
{
    bool ok = kode_screen_enter("kode_screen_burst");

    if ( ok && ((0 == isfinite(x)) || (0 == isfinite(y))) )
    {
        kode_err_set("a point is a finite number");
        ok = false;
    }
    if ( ok )
    {
        ok = kode_stage_flourish("kode_screen_burst", (uint8_t)KODE_SCREEN_OP_STAGE_BURST, x, y,
                                 color & KODE_TEXT_RGB_MASK);
    }
    return ok;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_screen_burst_from(kode_node_t n, kode_color_t color)
{
    return kode_stage_burst_from("kode_screen_burst_from", n, color & KODE_TEXT_RGB_MASK);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_screen_shake(void)
{
    bool ok = kode_screen_enter("kode_screen_shake");

    if ( ok )
    {
        ok = kode_stage_flourish("kode_screen_shake", (uint8_t)KODE_SCREEN_OP_STAGE_SHAKE, 0.0f, 0.0f, 0U);
    }
    return ok;
}
