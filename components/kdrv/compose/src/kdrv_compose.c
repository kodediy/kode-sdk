/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_compose.c
 * @brief The P4's pixel accelerator: one blocking hardware pass per call.
 */
#include "kdrv_compose.h"

#include <stddef.h>
#include <string.h>

#include "driver/ppa.h"
#include "esp_cache.h"
#include "hal/ppa_ll.h"
#include "soc/ppa_struct.h"

#include "sdkconfig.h"

#include "kdrv_display.h"
#include "kode_log.h"

#include "kdrv_compose_check.h"
#include "kdrv_compose_frame.h"

#define TAG "kdrv.compose"

_Static_assert((KDRV_COMPOSE_ALIGN >= (uint32_t)CONFIG_CACHE_L1_CACHE_LINE_SIZE)
               && (KDRV_COMPOSE_ALIGN >= (uint32_t)CONFIG_CACHE_L2_CACHE_LINE_SIZE),
               "an output's alignment covers both cache line sizes");
_Static_assert((KDRV_COMPOSE_SIDE_MAX >= KBSP_LCD_H_RES) && (KDRV_COMPOSE_SIDE_MAX >= KBSP_LCD_V_RES),
               "a picture may be the glass, upright or turned");
_Static_assert((KDRV_COMPOSE_ALIGN == KDRV_DISPLAY_CACHE_LINE)
               && (KDRV_COMPOSE_PX24_BYTES == KDRV_DISPLAY_BYTES_PER_PIXEL),
               "a framebuffer is a picture this door can write");
_Static_assert(KDRV_COMPOSE_SIDE_MAX <= (uint32_t)INT16_MAX,
               "a landing point inside any picture is a pass's int16_t");

#define COMPOSE_PASS_BYTES   52U     /**< The size of one pass on the P4: a picture holds a pointer. */
#define COMPOSE_FRAME_BYTES  56736U  /**< The size of a frame on the P4: its passes and its header. */
_Static_assert(sizeof(kdrv_compose_pass_t) == COMPOSE_PASS_BYTES, "a pass is the size the READMEs give");
_Static_assert(sizeof(kdrv_compose_frame_t) == COMPOSE_FRAME_BYTES, "a frame is the size the READMEs give");

#define COMPOSE_CLIENTS      3U     /**< One client per kind of pass. */
#define COMPOSE_PENDING      1U     /**< Passes a client may hold: every pass here blocks. */
#define COMPOSE_SCALE_ONE_F  ((float)KDRV_COMPOSE_SCALE_ONE)  /**< The same size, as the driver's float. */
#define COMPOSE_ALPHA_STEPS  256.0f /**< The driver scales an alpha in 256ths. */
#define COMPOSE_RGB_R_SHIFT  16U    /**< Red's place in 0x00RRGGBB. */
#define COMPOSE_RGB_G_SHIFT  8U     /**< Green's. */
#define COMPOSE_RGB_MASK     0xFFU  /**< One channel. */

/** @brief The kinds of pass, in the order their clients are kept. */
enum {
    COMPOSE_SRM = 0,  /**< Scale. */
    COMPOSE_BLEND,    /**< Blend. */
    COMPOSE_FILL      /**< Fill. */
};

/**
 * @brief The client of one kind of pass, registered the first time it is asked for.
 * @param kind COMPOSE_SRM, COMPOSE_BLEND or COMPOSE_FILL.
 * @return The client, or NULL, logged, when the accelerator gave none.
 */
static ppa_client_handle_t client_get(size_t kind)
{
    static const ppa_operation_t KINDS[COMPOSE_CLIENTS] = {
        [COMPOSE_SRM]   = PPA_OPERATION_SRM,
        [COMPOSE_BLEND] = PPA_OPERATION_BLEND,
        [COMPOSE_FILL]  = PPA_OPERATION_FILL,
    };
    static ppa_client_handle_t s_client[COMPOSE_CLIENTS];   /* each NULL until its first pass */

    if ( NULL == s_client[kind] )
    {
        ppa_client_config_t cfg;

        (void)memset(&cfg, 0, sizeof(cfg));
        cfg.oper_type             = KINDS[kind];
        cfg.max_pending_trans_num = COMPOSE_PENDING;
        if ( ppa_register_client(&cfg, &s_client[kind]) != ESP_OK )
        {
            KLOG_E(TAG, "the PPA would not register client %u", (unsigned)kind);
            s_client[kind] = NULL;
        }
    }
    return s_client[kind];
}

kode_status_t kdrv_compose_init(void)
{
    kode_status_t rc = KODE_OK;

    if ( NULL == client_get(COMPOSE_SRM) )
    {
        rc = KODE_NO_RESOURCES;
    }
    return rc;
}

/**
 * @brief Write back what the CPU still holds of the rows a scale is about to write.
 *
 * For a scale the driver only drops the cache's copy of every whole row its
 * output block touches, and of the cache lines those rows end in. Pixels the
 * CPU drew beside the block and has not written back would go with it. A
 * fill and a blend are written back by the driver itself.
 *
 * @param dst  The picture written, already checked.
 * @param y    The block's first row.
 * @param rows How many rows it has.
 */
static void out_rows_write_back(const kdrv_compose_pic_t *dst, uint32_t y, uint32_t rows)
{
    uint32_t const row   = (uint32_t)dst->w * kdrv_compose_px_bytes(dst->fmt);
    uint32_t const first = ((y * row) / KDRV_COMPOSE_ALIGN) * KDRV_COMPOSE_ALIGN;
    uint32_t       end   = ((((y + rows) * row) + (KDRV_COMPOSE_ALIGN - 1U))
                            / KDRV_COMPOSE_ALIGN) * KDRV_COMPOSE_ALIGN;

    if ( end > dst->bytes )
    {
        end = dst->bytes;
    }
    if ( esp_cache_msync(&dst->px[first], (size_t)end - (size_t)first,
                         ESP_CACHE_MSYNC_FLAG_DIR_C2M) != ESP_OK )
    {
        KLOG_W(TAG, "rows %u..%u were not written back before a pass", (unsigned)y,
               (unsigned)(y + rows));
    }
}

/**
 * @brief Describe @p dst as a pass's output, its block starting at @p x, @p y.
 * @param out Filled in.
 * @param dst The picture written.
 * @param x   The block's first column.
 * @param y   The block's first row.
 */
static void out_of(ppa_out_pic_blk_config_t *out, const kdrv_compose_pic_t *dst, uint32_t x,
                   uint32_t y)
{
    out->buffer         = dst->px;
    out->buffer_size    = dst->bytes;
    out->pic_w          = dst->w;
    out->pic_h          = dst->h;
    out->block_offset_x = x;
    out->block_offset_y = y;
}

/**
 * @brief Describe a block of @p src as a pass's input.
 * @param in  Filled in.
 * @param src The picture read.
 * @param x   The block's first column.
 * @param y   The block's first row.
 * @param w   Its columns.
 * @param h   Its rows.
 */
static void in_of(ppa_in_pic_blk_config_t *in, const kdrv_compose_pic_t *src, uint32_t x,
                  uint32_t y, uint32_t w, uint32_t h)
{
    in->buffer         = src->px;
    in->pic_w          = src->w;
    in->pic_h          = src->h;
    in->block_w        = w;
    in->block_h        = h;
    in->block_offset_x = x;
    in->block_offset_y = y;
}

/**
 * @brief The accelerator's colour mode of a format.
 *
 * Every input is read with both of the accelerator's swaps off. Its 32-bit
 * mode reads memory blue, green, red, alpha, and its two input swaps cannot
 * make it read red, green, blue, alpha: the RGB swap reverses all four bytes,
 * the byte swap changes byte 0 with 1 and byte 2 with 3, and the four
 * settings read the bytes 0..3 of memory as
 *
 *     RGB swap  byte swap  memory order read
 *     off       off        B, G, R, A
 *     on        off        A, R, G, B
 *     off       on         G, B, A, R
 *     on        on         R, A, B, G
 *
 * So a 32-bit picture is kept in the first order, KDRV_COMPOSE_FMT_BGRA8888,
 * converted once when it is loaded. A 24-bit one is read and written blue,
 * green, red, KDRV_COMPOSE_FMT_RGB888. A board checks it with one frame that
 * blends each of these over black (white for the last) into RGB565:
 *
 *     red      memory 00,00,FF,FF              0xF800
 *     green    memory 00,FF,00,FF              0x07E0
 *     blue     memory FF,00,00,FF              0x001F
 *     white    memory FF,FF,FF,FF              0xFFFF
 *     half red memory 00,00,FF,80, over white  0xFBEF
 *
 * @param fmt A KDRV_COMPOSE_FMT_*, checked.
 * @return The mode, as a four character code; every pass's union takes it.
 */
static esp_color_fourcc_t mode_of(uint8_t fmt)
{
    esp_color_fourcc_t cm = (esp_color_fourcc_t)PPA_BLEND_COLOR_MODE_RGB565;

    if ( KDRV_COMPOSE_FMT_BGRA8888 == fmt )
    {
        cm = (esp_color_fourcc_t)PPA_BLEND_COLOR_MODE_ARGB8888;
    }
    else if ( KDRV_COMPOSE_FMT_A8 == fmt )
    {
        cm = (esp_color_fourcc_t)PPA_BLEND_COLOR_MODE_A8;
    }
    else if ( KDRV_COMPOSE_FMT_RGB888 == fmt )
    {
        cm = (esp_color_fourcc_t)PPA_BLEND_COLOR_MODE_RGB888;
    }
    else
    {
        /* RGB565 */
    }
    return cm;
}

/**
 * @brief The client of a kind of pass, when the arithmetic let it run.
 * @param kind   The kind of pass.
 * @param client Receives the kind's client.
 * @return KODE_OK; KODE_NO_RESOURCES with no client.
 */
static kode_status_t client_ready(size_t kind, ppa_client_handle_t *client)
{
    kode_status_t rc = KODE_OK;

    *client = client_get(kind);
    if ( NULL == *client )
    {
        rc = KODE_NO_RESOURCES;
    }
    return rc;
}

/**
 * @brief The rows of the scaler's macro block, as the driver reads them; the accelerator is clocked.
 * @return KDRV_COMPOSE_MB_ROWS16 or KDRV_COMPOSE_MB_ROWS32.
 */
static uint32_t mb_rows(void)
{
    uint32_t rows = KDRV_COMPOSE_MB_ROWS32;

    if ( PPA_LL_SRM_MB_SIZE_16_16 == ppa_ll_srm_get_mb_size(&PPA) )
    {
        rows = KDRV_COMPOSE_MB_ROWS16;
    }
    return rows;
}

/**
 * @brief One piece of a copy: scaled, turned and mirrored.
 * @param client The scaler's client.
 * @param dst    The destination.
 * @param pass   The pass, checked.
 * @param src    The picture it reads.
 * @param cut    The piece written.
 * @param whole  The copy it is a piece of, for the log.
 * @return KODE_OK; KODE_ERROR when refused.
 */
static kode_status_t copy_run(ppa_client_handle_t client, const kdrv_compose_pic_t *dst,
                              const kdrv_compose_pass_t *pass, const kdrv_compose_pic_t *src,
                              kdrv_compose_cut_t const *cut, kdrv_compose_cut_t const *whole)
{
    /* The driver's angles, by quarter turns counter-clockwise. */
    static const ppa_srm_rotation_angle_t ANGLES[KDRV_COMPOSE_TURNS] = {
        PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_90,
        PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_270,
    };
    kode_status_t         rc = KODE_OK;
    ppa_srm_oper_config_t cfg;

    (void)memset(&cfg, 0, sizeof(cfg));
    in_of(&cfg.in, src, cut->from.x, cut->from.y, cut->from.w, cut->from.h);
    cfg.in.cm          = mode_of(src->fmt);
    cfg.rgb_swap       = false;  /* Both swaps off: see mode_of(). */
    cfg.byte_swap      = false;
    out_of(&cfg.out, dst, cut->x, cut->y);
    cfg.out.cm         = mode_of(dst->fmt);
    cfg.rotation_angle = ANGLES[pass->turns];
    cfg.scale_x        = (float)pass->sx / COMPOSE_SCALE_ONE_F;
    cfg.scale_y        = (float)pass->sy / COMPOSE_SCALE_ONE_F;
    cfg.mirror_x       = (0U != (pass->flags & KDRV_COMPOSE_MIRROR_X));
    cfg.mirror_y       = (0U != (pass->flags & KDRV_COMPOSE_MIRROR_Y));
    cfg.mode           = PPA_TRANS_MODE_BLOCKING;

    out_rows_write_back(dst, cut->y, cut->h);
    if ( ppa_do_scale_rotate_mirror(client, &cfg) != ESP_OK )
    {
        KLOG_W(TAG, "the PPA refused a %ux%u piece of a %ux%u copy at %u/16 by %u/16, %u turn(s)",
               (unsigned)cut->from.w, (unsigned)cut->from.h, (unsigned)whole->from.w,
               (unsigned)whole->from.h, (unsigned)pass->sx, (unsigned)pass->sy, (unsigned)pass->turns);
        rc = KODE_ERROR;
    }
    return rc;
}

/**
 * @brief A copy, run as the pieces the accelerator ends.
 *
 * The accelerator may never end a copy whose last unit holds exactly its
 * FIFO's 1,536 bits and is not the only one (kdrv_compose_unended()): one
 * such copy ends a thousand times running and another hangs on its first,
 * and then its wait never returns and every later pass waits behind it.
 * Such a copy runs as two pieces (kdrv_compose_pieces()), which write the
 * whole's pixels but, scaled up, those within half a source pixel of the cut.
 *
 * @param dst  The destination.
 * @param pass The pass, checked.
 * @param src  The picture it reads.
 * @param cut  What of it is written.
 * @return KODE_OK; KODE_NO_RESOURCES with no client; KODE_ERROR when refused, or
 *         when no cut leaves both pieces ended and nothing is drawn, said once.
 */
static kode_status_t copy_cut(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                              const kdrv_compose_pic_t *src, kdrv_compose_cut_t const *cut)
{
    ppa_client_handle_t client = NULL;
    kode_status_t       rc     = client_ready(COMPOSE_SRM, &client);

    if ( KODE_OK == rc )
    {
        kdrv_compose_cut_t piece[KDRV_COMPOSE_PIECES];
        uint32_t const     n = kdrv_compose_pieces(pass, cut, dst->fmt, mb_rows(), piece);

        if ( 0U == n )
        {
            static bool said = false;  /* the left-out copy is said once a boot */

            if ( !said )
            {
                said = true;
                KLOG_W(TAG, "a %ux%u copy at %u/16 by %u/16 is left out: the accelerator may never end it",
                       (unsigned)cut->from.w, (unsigned)cut->from.h, (unsigned)pass->sx, (unsigned)pass->sy);
            }
            rc = KODE_ERROR;
        }
        for ( uint32_t i = 0U; (i < n) && (KODE_OK == rc); i++ )
        {
            rc = copy_run(client, dst, pass, src, &piece[i], cut);
        }
    }
    return rc;
}

#if defined(CONFIG_KODE_COMPOSE)
/**
 * @brief A fill.
 * @param dst  The destination.
 * @param pass The pass, checked.
 * @param cut  The block written.
 * @return As copy_run().
 */
static kode_status_t fill_run(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                              kdrv_compose_cut_t const *cut)
{
    ppa_client_handle_t client = NULL;
    kode_status_t       rc     = client_ready(COMPOSE_FILL, &client);

    if ( KODE_OK == rc )
    {
        ppa_fill_oper_config_t cfg;

        (void)memset(&cfg, 0, sizeof(cfg));
        out_of(&cfg.out, dst, cut->x, cut->y);
        cfg.out.cm              = mode_of(dst->fmt);
        cfg.fill_block_w        = cut->w;
        cfg.fill_block_h        = cut->h;
        cfg.fill_argb_color.val = pass->colour;
        cfg.mode                = PPA_TRANS_MODE_BLOCKING;

        /* The driver writes the block's rows back before it fills them. */
        if ( ppa_do_fill(client, &cfg) != ESP_OK )
        {
            KLOG_W(TAG, "the PPA refused a %ux%u fill", (unsigned)cut->w, (unsigned)cut->h);
            rc = KODE_ERROR;
        }
    }
    return rc;
}

/**
 * @brief A blend: the source over the destination, by its own alpha and the pass's opacity.
 * @param dst  The destination, also the background.
 * @param pass The pass, checked; its opacity is not 0.
 * @param cut  What of it is written.
 * @return As copy_run().
 */
static kode_status_t blend_run(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                               kdrv_compose_cut_t const *cut)
{
    ppa_client_handle_t client = NULL;
    kode_status_t       rc     = client_ready(COMPOSE_BLEND, &client);

    if ( KODE_OK == rc )
    {
        ppa_blend_oper_config_t cfg;

        /* The background is the destination itself: the driver writes its
         * rows back before the pass, so nothing beside the block is lost. */
        (void)memset(&cfg, 0, sizeof(cfg));
        in_of(&cfg.in_bg, dst, cut->x, cut->y, cut->from.w, cut->from.h);
        cfg.in_bg.cm = mode_of(dst->fmt);
        if ( KDRV_COMPOSE_FMT_BGRA8888 != dst->fmt )
        {
            cfg.bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE;
            cfg.bg_alpha_fix_val     = KDRV_COMPOSE_OPA_MAX;
        }
        in_of(&cfg.in_fg, &pass->src, cut->from.x, cut->from.y, cut->from.w, cut->from.h);
        cfg.in_fg.cm     = mode_of(pass->src.fmt);
        cfg.fg_rgb_swap  = false;  /* Both swaps off: see mode_of(). */
        cfg.fg_byte_swap = false;
        if ( (KDRV_COMPOSE_FMT_RGB565 == pass->src.fmt) || (KDRV_COMPOSE_FMT_RGB888 == pass->src.fmt) )
        {
            /* No alpha of its own: the opacity is its alpha. */
            cfg.fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE;
            cfg.fg_alpha_fix_val     = pass->opa;
        }
        else if ( KDRV_COMPOSE_OPA_MAX != pass->opa )
        {
            /* Each pixel's own alpha, scaled by the opacity. */
            cfg.fg_alpha_update_mode = PPA_ALPHA_SCALE;
            cfg.fg_alpha_scale_ratio = (float)pass->opa / COMPOSE_ALPHA_STEPS;
        }
        else
        {
            cfg.fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE;
        }
        cfg.fg_fix_rgb_val.r = (uint8_t)((pass->colour >> COMPOSE_RGB_R_SHIFT) & COMPOSE_RGB_MASK);
        cfg.fg_fix_rgb_val.g = (uint8_t)((pass->colour >> COMPOSE_RGB_G_SHIFT) & COMPOSE_RGB_MASK);
        cfg.fg_fix_rgb_val.b = (uint8_t)(pass->colour & COMPOSE_RGB_MASK);
        out_of(&cfg.out, dst, cut->x, cut->y);
        cfg.out.cm = mode_of(dst->fmt);
        cfg.mode   = PPA_TRANS_MODE_BLOCKING;

        if ( ppa_do_blend(client, &cfg) != ESP_OK )
        {
            KLOG_W(TAG, "the PPA refused a %ux%u blend", (unsigned)cut->from.w,
                   (unsigned)cut->from.h);
            rc = KODE_ERROR;
        }
    }
    return rc;
}
#endif /* CONFIG_KODE_COMPOSE */

kode_status_t kdrv_compose_pass_run(const kdrv_compose_pic_t *dst, const kdrv_compose_pass_t *pass,
                                    const kdrv_compose_pic_t *glass)
{
    kode_status_t      rc = kdrv_compose_pass_check(dst, pass, glass, NULL);
    kdrv_compose_cut_t cut;

    (void)memset(&cut, 0, sizeof(cut));
    if ( KODE_OK != rc )
    {
        /* refused as it stands */
    }
    else if ( (KDRV_COMPOSE_PASS_BLEND == pass->kind) && (0U == pass->opa) )
    {
        /* Nothing of it shows. */
    }
    else if ( !kdrv_compose_cut(pass, &cut) )
    {
        /* Nothing of it lands inside its clip. */
    }
    else if ( KDRV_COMPOSE_PASS_COPY == pass->kind )
    {
        const kdrv_compose_pic_t *src = &pass->src;

        if ( 0U != (pass->flags & KDRV_COMPOSE_GLASS) )
        {
            src = glass;
        }
        rc = copy_cut(dst, pass, src, &cut);
    }
    else
    {
#if defined(CONFIG_KODE_COMPOSE)
        if ( KDRV_COMPOSE_PASS_FILL == pass->kind )
        {
            rc = fill_run(dst, pass, &cut);
        }
        else
        {
            rc = blend_run(dst, pass, &cut);
        }
#else
        KLOG_W(TAG, "a fill or a blend needs CONFIG_KODE_COMPOSE");
        rc = KODE_DENIED;
#endif
    }
    return rc;
}

kode_status_t kdrv_compose_scale(const kdrv_compose_pic_t *dst, uint16_t x, uint16_t y,
                                 const kdrv_compose_pic_t *src, const kdrv_compose_rect_t *from,
                                 uint16_t sx, uint16_t sy, uint8_t turns)
{
    kdrv_compose_pass_t pass;
    kode_status_t       rc = KODE_DENIED;

    if ( (NULL != src) && kdrv_compose_pass_make(&pass, KDRV_COMPOSE_PASS_COPY, x, y, src, from) )
    {
        pass.sx    = sx;
        pass.sy    = sy;
        pass.turns = turns;
        if ( kdrv_compose_pass_whole(&pass) )
        {
            rc = kdrv_compose_pass_run(dst, &pass, NULL);
        }
    }
    return rc;
}
