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
        kode_err_set("%s is %" PRIu32 " x %" PRIu32 ": a sprite is 1 to %" PRIu32 " pixels a side", path, png->w,
                     png->h, (uint32_t)KDRV_COMPOSE_SIDE_MAX);
        kode_png_free(png);
    }
    else if ( png_opaque(png) )
    {
        tex->fmt    = KSTAGE_FMT_RGB565;
        tex->pixels = png_to_565(path, png);
        ok          = (NULL != tex->pixels);
    }
    else
    {
        kstage_tex_from_rgba(png->rgba, png->w * png->h);
        tex->pixels = png->rgba;
        png->rgba   = NULL;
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
        if ( kode_png_load(SPRITE_WHO, path, &png) )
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
        ok = kode_png_load(IMAGE_WHO, path, &png);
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
