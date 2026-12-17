/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_motion.c
 * @brief The bodies of the kept screens' stages (kstage_body.h): kept by
 *        the app's half, stepped by the Active Object, under a lock of
 *        their own.
 *
 * The app's calls write a body at once, under the lock, before they post the
 * change the glass needs, and its questions read it under the lock: a task
 * always reads what it wrote. What the app changes reaches the glass by its
 * posts alone; what the step changes, by the bodies' dirty marks alone. The
 * Active Object takes the lock to step the shown screen's bodies and to set
 * what moved on its own stage. The lock is
 * held for a read or a write and never across a request, so neither side
 * ever waits behind the other's post.
 */
#include "kode_screen_priv.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kbsp_board.h"
#include "khal_sync.h"
#include "khal_system.h"
#include "kode_stage_screen.h"
#include "kstage_body.h"

#define MOTION_ALIGN 8U    /**< Alignment asked for a table's block. */
#define MOTION_HALF  0.5f  /**< Half a box's side: from its edge to its middle. */

/** @brief The bodies' lock; made by kode_motion_start(). */
static khal_mutex_t s_body_lock;

/** @brief Each slot's bodies, from khal_alloc_psram() with its stage's first node; NULL before. */
static kstage_bodies_t *s_bodies[KODE_SCREENS_MAX];

bool kode_motion_start(void)
{
    if ( NULL == s_body_lock )
    {
        s_body_lock = khal_mutex_create();
    }
    return NULL != s_body_lock;
}

/**
 * @brief A slot's bodies, with the lock taken; release with body_leave().
 * @param slot The kept screen.
 * @return Its table; NULL, with no lock taken, for none.
 */
static kstage_bodies_t *body_enter(uint32_t slot)
{
    kstage_bodies_t *t = NULL;

    if ( (NULL != s_body_lock) && (KODE_SCREENS_MAX > slot) )
    {
        khal_mutex_lock(s_body_lock);
        t = s_bodies[slot];
        if ( NULL == t )
        {
            khal_mutex_unlock(s_body_lock);
        }
    }
    return t;
}

/** @brief Give the bodies' lock back after body_enter() found a table. */
static void body_leave(void)
{
    khal_mutex_unlock(s_body_lock);
}

bool kode_motion_take(uint32_t slot)
{
    bool ok = (NULL != s_body_lock) && (KODE_SCREENS_MAX > slot);

    if ( ok && (NULL == s_bodies[slot]) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block is a table of bodies */
        kstage_bodies_t *const t = (kstage_bodies_t *)khal_alloc_psram(MOTION_ALIGN, sizeof(kstage_bodies_t));

        if ( NULL == t )
        {
            kode_err_set("out of memory (%" PRIu32 " bytes)", (uint32_t)sizeof(kstage_bodies_t));
            ok = false;
        }
        else
        {
            kstage_bodies_init(t, (float)KBSP_LCD_H_RES, (float)KBSP_LCD_V_RES);
            khal_mutex_lock(s_body_lock);
            s_bodies[slot] = t;
            khal_mutex_unlock(s_body_lock);
        }
    }
    else if ( !ok )
    {
        kode_err_set("no memory for the screen lock");
    }
    else
    {
        /* taken already */
    }
    return ok;
}

void kode_motion_add(uint32_t slot, uint32_t place, kstage_kind_t kind, uint32_t parent, float w, float h,
                     bool shown)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        kstage_body_add(t, place, kind, parent);
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].shape.w = w;
            t->body[place].shape.h = h;
            t->body[place].visible = shown;
        }
        body_leave();
    }
}

void kode_motion_drop(uint32_t slot, uint32_t place)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].used = false;
        }
        body_leave();
    }
}

void kode_motion_clear(uint32_t slot)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        kstage_bodies_init(t, (float)KBSP_LCD_H_RES, (float)KBSP_LCD_V_RES);
        body_leave();
    }
}

void kode_motion_size(uint32_t slot, uint32_t w, uint32_t h)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        t->w = (float)w;
        t->h = (float)h;
        body_leave();
    }
}

void kode_motion_prop(uint32_t slot, uint32_t place, uint32_t prop, float a, float b)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            kstage_body_t *const body = &t->body[place];

            switch ( prop )
            {
                case KODE_NODE_PROP_POSITION: {
                    kstage_body_place(t, place, a, b);
                    break;
                }
                case KODE_NODE_PROP_SIZE: {
                    body->shape.w = a;
                    body->shape.h = b;
                    kstage_body_centre(t, place);
                    break;
                }
                case KODE_NODE_PROP_SCALE: {
                    body->shape.sx = a;
                    body->shape.sy = b;
                    break;
                }
                case KODE_NODE_PROP_TURN: {
                    body->shape.turn = a;
                    break;
                }
                case KODE_NODE_PROP_RADIUS: {
                    body->shape.r = a;
                    break;
                }
                case KODE_NODE_PROP_MIRROR: {
                    body->across = (0.0f != a);
                    body->down   = (0.0f != b);
                    break;
                }
                default: {
                    /* no other property shapes a body */
                    break;
                }
            }
        }
        body_leave();
    }
}

void kode_motion_shown(uint32_t slot, uint32_t place, bool shown)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].visible = shown;
        }
        body_leave();
    }
}

void kode_motion_parent(uint32_t slot, uint32_t place, uint32_t parent)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].parent = (uint16_t)parent;
        }
        body_leave();
    }
}

void kode_motion_cut(uint32_t slot, uint32_t place, float w, float h, uint32_t frames, uint32_t frame)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            kstage_body_t *const body = &t->body[place];

            body->shape.w = w;
            body->shape.h = h;
            body->frames  = frames;
            body->frame   = frame;
            body->phase   = 0.0f;
        }
        body_leave();
    }
}

void kode_motion_hit(uint32_t slot, uint32_t place, const kstage_box_t *box)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].hit = *box;
        }
        body_leave();
    }
}

void kode_motion_crowd(uint32_t slot, uint32_t place, uint32_t crowd)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].crowd = (uint16_t)crowd;
        }
        body_leave();
    }
}

bool kode_motion_at(uint32_t slot, uint32_t place, float *x, float *y)
{
    kstage_bodies_t *const t  = body_enter(slot);
    bool                   ok = false;

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            *x = t->body[place].x;
            *y = t->body[place].y;
            ok = true;
        }
        body_leave();
    }
    return ok;
}

bool kode_motion_get(uint32_t slot, uint32_t place, uint32_t prop, float *a, float *b)
{
    const kstage_bodies_t *const t  = body_enter(slot);
    bool                         ok = false;

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            const kstage_body_t *const body = &t->body[place];

            ok = true;
            *b = 0.0f;
            switch ( prop )
            {
                case KODE_NODE_PROP_POSITION: {
                    *a = body->x;
                    *b = body->y;
                    break;
                }
                case KODE_NODE_PROP_SIZE: {
                    *a = body->shape.w;
                    *b = body->shape.h;
                    break;
                }
                case KODE_NODE_PROP_SCALE: {
                    *a = body->shape.sx;
                    *b = body->shape.sy;
                    break;
                }
                case KODE_NODE_PROP_TURN: {
                    *a = body->shape.turn;
                    break;
                }
                case KODE_NODE_PROP_RADIUS: {
                    *a = body->shape.r;
                    break;
                }
                case KODE_NODE_PROP_FRAME: {
                    *a = (float)body->frame;
                    *b = (float)body->frames;
                    break;
                }
                case KODE_NODE_PROP_MOTION: {
                    *a = body->vx;
                    *b = body->vy;
                    break;
                }
                case KODE_NODE_PROP_VISIBLE: {
                    *a = 0.0f;
                    if ( body->visible )
                    {
                        *a = 1.0f;
                    }
                    break;
                }
                case KODE_NODE_PROP_CENTRE: {
                    *a = 0.0f;
                    if ( body->centred )
                    {
                        *a = 1.0f;
                    }
                    break;
                }
                case KODE_NODE_PROP_MIRROR: {
                    *a = 0.0f;
                    *b = 0.0f;
                    if ( body->across )
                    {
                        *a = 1.0f;
                    }
                    if ( body->down )
                    {
                        *b = 1.0f;
                    }
                    break;
                }
                default: {
                    /* no other property is a body's */
                    ok = false;
                    break;
                }
            }
        }
        body_leave();
    }
    return ok;
}

bool kode_motion_middle(uint32_t slot, uint32_t place, float *x, float *y)
{
    const kstage_bodies_t *const t  = body_enter(slot);
    bool                         ok = false;

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            kstage_box_t box;

            kstage_body_box(t, place, &box);
            *x = box.x + (box.w * MOTION_HALF);
            *y = box.y + (box.h * MOTION_HALF);
            ok = true;
        }
        body_leave();
    }
    return ok;
}

uint32_t kode_motion_spawn(uint32_t slot, uint32_t crowd, float x, float y)
{
    kstage_bodies_t *const t  = body_enter(slot);
    uint32_t               at = KSTAGE_BODY_NONE;

    if ( NULL != t )
    {
        at = kstage_crowd_take(t, crowd, x, y);
        if ( KSTAGE_NODES_MAX > at )
        {
            /* The caller posts the copy: the step's marks would say it twice. */
            t->body[at].dirty = 0U;
        }
        body_leave();
    }
    return at;
}

bool kode_motion_set(uint32_t slot, uint32_t place, kode_motion_t what, float a, float b)
{
    kstage_bodies_t *const t  = body_enter(slot);
    bool                   ok = false;

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            kstage_body_t *const body = &t->body[place];

            ok = true;
            if ( KODE_MOTION_SPEED == what )
            {
                body->vx = a;
                body->vy = b;
            }
            else if ( KODE_MOTION_PAD == what )
            {
                body->pad_x = a;
                body->pad_y = b;
            }
            else if ( KODE_MOTION_STAY == what )
            {
                body->edge = (uint8_t)KSTAGE_EDGE_STAY;
            }
            else if ( KODE_MOTION_BOUNCE == what )
            {
                body->edge = (uint8_t)KSTAGE_EDGE_BOUNCE;
            }
            else if ( KODE_MOTION_ANIMATE == what )
            {
                body->fps   = a;
                body->phase = 0.0f;
                body->once  = false;
            }
            else
            {
                body->fps     = a;
                body->phase   = 0.0f;
                body->frame   = 0U;
                body->once    = true;
                body->visible = true;
            }
        }
        body_leave();
    }
    return ok;
}

uint32_t kode_motion_ask(uint32_t slot, kode_ask_t ask, uint32_t a, uint32_t b)
{
    kstage_bodies_t *const t      = body_enter(slot);
    uint32_t               answer = KSTAGE_BODY_NONE;

    if ( NULL != t )
    {
        bool yes = false;

        switch ( ask )
        {
            case KODE_ASK_OFF: {
                yes = kstage_body_off(t, a);
                break;
            }
            case KODE_ASK_TOUCH: {
                yes = kstage_body_touch(t, a, b);
                break;
            }
            case KODE_ASK_BOUNCE: {
                yes = kstage_body_bounce(t, a, b);
                break;
            }
            case KODE_ASK_CROWD_TOUCH: {
                answer = kstage_crowd_touched(t, a, b);
                break;
            }
            case KODE_ASK_CROWD_BOUNCE: {
                answer = kstage_crowd_bounce(t, a, b);
                break;
            }
            case KODE_ASK_CROWD_PUT: {
                yes = kstage_crowd_put(t, a);
                break;
            }
            case KODE_ASK_CROWD: {
                for ( uint32_t i = 0U; (i < KSTAGE_NODES_MAX) && !yes; i++ )
                {
                    yes = t->body[i].used && ((uint32_t)t->body[i].crowd == a);
                }
                break;
            }
            case KODE_ASK_IN: {
                yes = (KSTAGE_NODES_MAX > a) && t->body[a].used && ((uint16_t)KSTAGE_BODY_NONE != t->body[a].crowd)
                      && !t->body[a].out;
                break;
            }
            default: {
                /* KODE_ASK_COPY: is it a crowd's copy */
                yes = (KSTAGE_NODES_MAX > a) && ((uint16_t)KSTAGE_BODY_NONE != t->body[a].crowd);
                break;
            }
        }
        if ( yes )
        {
            answer = a;
        }
        /* What a call changes it posts itself: only the step's own changes go by the bodies. */
        if ( (KSTAGE_NODES_MAX > a) &&
                  ((KODE_ASK_BOUNCE == ask) || (KODE_ASK_CROWD_BOUNCE == ask) || (KODE_ASK_CROWD_PUT == ask)) )
        {
            t->body[a].dirty = 0U;
        }
        else
        {
            /* a question changes nothing */
        }
        body_leave();
    }
    return answer;
}

/* ---- The Active Object's side ---- */

bool kode_motion_label(uint32_t slot, uint32_t place, uint32_t w, uint32_t h, int32_t ox, int32_t oy)
{
    kstage_bodies_t *const t     = body_enter(slot);
    bool                   moved = false;

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].shape.w  = (float)w;
            t->body[place].shape.h  = (float)h;
            t->body[place].shape.ox = ox;
            t->body[place].shape.oy = oy;
            moved                   = t->body[place].centred;
            kstage_body_centre(t, place);
        }
        body_leave();
    }
    return moved;
}

void kode_motion_centre(uint32_t slot, uint32_t place, float x, float y)
{
    kstage_bodies_t *const t = body_enter(slot);

    if ( NULL != t )
    {
        if ( KSTAGE_NODES_MAX > place )
        {
            t->body[place].centred = true;
            t->body[place].cx      = x;
            t->body[place].cy      = y;
            kstage_body_centre(t, place);
        }
        body_leave();
    }
}

bool kode_motion_live(uint32_t slot, kstage_pad_t pad)
{
    const kstage_bodies_t *const t    = body_enter(slot);
    bool                         live = false;

    if ( NULL != t )
    {
        live = kstage_bodies_live(t, pad);
        body_leave();
    }
    return live;
}

bool kode_motion_step(uint32_t slot, float s, kstage_pad_t pad, kode_stage_screen_t *h)
{
    kstage_bodies_t *const t     = body_enter(slot);
    bool                   moved = false;

    if ( NULL != t )
    {
        moved = kstage_bodies_step(t, s, pad);
        /* The step's marks alone: what the app's calls changed went by their posts. */
        for ( uint32_t i = 0U; i < KSTAGE_NODES_MAX; i++ )
        {
            kstage_body_t *const b = &t->body[i];

            if ( b->used && (0U != b->dirty) )
            {
                kode_stage_screen_body(h, i, b);
                b->dirty = 0U;
            }
        }
        body_leave();
    }
    return moved;
}
