/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_button.c
 * @brief The standard layer's buttons, read by name.
 */
#include "kode.h"

#include <stdatomic.h>

#include "kdrv_buttons.h"
#include "kode_button.h"
#include "kode_entry.h"
#include "kode_internal.h"
#include "kode_sys.h"

/** @brief What a name lookup answers for a name that is no button: an id past the last. */
#define KODE_BUTTON_NONE ((uint8_t)KDRV_BTN_COUNT)

/** @brief The suggestion offered for the name people expect: "bot". */
static const char s_short_bottom[] = "bot";

/** @brief The buttons' names, indexed by kdrv_button_t. */
static const char *const s_names[KDRV_BTN_COUNT] = {
    KODE_BUTTON_UP, KODE_BUTTON_DOWN, KODE_BUTTON_LEFT, KODE_BUTTON_RIGHT, KODE_BUTTON_TOP,
    KODE_BUTTON_BOTTOM
};

/** @brief The press count each button had when it was last asked for. */
static atomic_uint_least32_t s_seen[KDRV_BTN_COUNT];

/** @brief Who holds the buttons from the app, KODE_BUTTONS_ bits; 0 for nobody. */
static atomic_uint_least32_t s_holders;

/** @brief The buttons that were down when they were given back and have been neither seen up nor pressed again. */
static atomic_uint_least32_t s_muted;

/** @brief The buttons whose press the app was not sent; the events' task alone. */
static uint32_t s_unsent;

/**
 * @brief The buttons down, as the app is to see them.
 * @return A bit per button, by its id; 0 while anyone holds them.
 */
static uint32_t button_mask(void)
{
    uint32_t mask = 0U;

    if ( 0U == atomic_load(&s_holders) )
    {
        mask = kode_sys_button_read_mask();
        /* A muted button that is up is muted no more. */
        const uint32_t muted = (uint32_t)atomic_fetch_and(&s_muted, (uint_least32_t)mask) & mask;

        mask &= ~muted;
    }
    return mask;
}

/** @brief Count every press up to now as asked for. */
static void button_spend(void)
{
    for ( uint8_t id = 0U; (uint8_t)KDRV_BTN_COUNT > id; id++ )
    {
        (void)kode_button_take(id, &kode_sys_button_read_presses);
    }
}

void kode_buttons_hold(uint32_t who, bool held)
{
    if ( held )
    {
        (void)atomic_fetch_or(&s_holders, (uint_least32_t)who);
    }
    else if ( 0U != ((uint32_t)atomic_load(&s_holders) & who) )
    {
        /* Spent and muted first: from the clear on, the buttons may be the app's. */
        button_spend();
        atomic_store(&s_muted, (uint_least32_t)kode_sys_button_read_mask());
        (void)atomic_fetch_and(&s_holders, ~(uint_least32_t)who);
    }
    else
    {
        /* not one of the holders */
    }
}

bool kode_button_event_passes(uint8_t id, bool pressed, bool release)
{
    const uint32_t bit    = 1UL << id;
    bool           passes = true;

    if ( pressed )
    {
        /* A press of its own, not the one that was down at the give back. */
        (void)atomic_fetch_and(&s_muted, ~(uint_least32_t)bit);
        s_unsent &= ~bit;
        if ( 0U != atomic_load(&s_holders) )
        {
            s_unsent |= bit;
            passes = false;
        }
    }
    else if ( 0U != (s_unsent & bit) )
    {
        passes = false;
        if ( release )
        {
            s_unsent &= ~bit;
        }
    }
    else
    {
        /* the app was sent its press */
    }
    return passes;
}

/**
 * @brief The presses of a button since the last time anyone asked, as the app
 *        is to count them.
 * @param id The button; below the number of buttons.
 * @return The presses; 0 while anyone holds the buttons.
 */
static uint32_t button_news(uint8_t id)
{
    const bool held    = (0U != atomic_load(&s_holders));
    uint32_t   presses = kode_button_take(id, &kode_sys_button_read_presses);

    /* Asked on both sides of the count: the buttons may change hands meanwhile. */
    if ( held || (0U != atomic_load(&s_holders)) )
    {
        presses = 0U;
    }
    return presses;
}

/**
 * @brief The id of the button called @p name, or KODE_BUTTON_NONE with the
 *        task's error set.
 */
static uint8_t button_find(const char *name)
{
    uint8_t found = KODE_BUTTON_NONE;

    if ( NULL == name )
    {
        kode_err_set("button name is NULL");
    }
    else
    {
        for ( uint8_t i = 0U; ((uint8_t)KDRV_BTN_COUNT > i) && (KODE_BUTTON_NONE == found); i++ )
        {
            if ( kode_name_is(name, s_names[i]) )
            {
                found = i;
            }
        }
        if ( KODE_BUTTON_NONE != found )
        {
            /* a button: nothing to say */
        }
        else if ( kode_name_is(name, s_short_bottom) )
        {
            kode_err_set("unknown button '%s' (did you mean '%s'?)", name, KODE_BUTTON_BOTTOM);
        }
        else
        {
            kode_err_set("unknown button '%s'", name);
        }
    }
    return found;
}

/* cppcheck-suppress misra-c2012-8.7 ; kode_standard_ao.c calls it */
const char *kode_button_name(uint8_t id)
{
    const char *name = NULL;

    if ( (uint8_t)KDRV_BTN_COUNT > id )
    {
        name = s_names[id];
    }
    return name;
}

uint32_t kode_button_take(uint8_t id, kode_button_reader_t read)
{
    uint32_t delta = 0U;

    if ( (uint8_t)KDRV_BTN_COUNT > id )
    {
        uint_least32_t seen = atomic_load(&s_seen[id]);
        uint_least32_t now  = (uint_least32_t)read(id);

        while ( !atomic_compare_exchange_weak(&s_seen[id], &seen, now) )
        {
            now = (uint_least32_t)read(id);
        }
        delta = (uint32_t)now - (uint32_t)seen;
    }
    return delta;
}

bool kode_button_is_pressed(const char *name)
{
    bool down = false;

    if ( kode_enter("kode_button_is_pressed") )
    {
        const uint8_t id = button_find(name);

        if ( KODE_BUTTON_NONE != id )
        {
            down = ((button_mask() >> id) & 1U) != 0U;
        }
    }
    return down;
}

bool kode_button_was_pressed(const char *name)
{
    bool news = false;

    if ( kode_enter("kode_button_was_pressed") )
    {
        const uint8_t id = button_find(name);

        if ( KODE_BUTTON_NONE != id )
        {
            news = (0U != button_news(id));
        }
    }
    return news;
}

uint32_t kode_button_get_presses(const char *name)
{
    uint32_t presses = 0U;

    if ( kode_enter("kode_button_get_presses") )
    {
        const uint8_t id = button_find(name);

        if ( KODE_BUTTON_NONE != id )
        {
            presses = button_news(id);
        }
    }
    return presses;
}

kode_buttons_t kode_button_read_all(void)
{
    kode_buttons_t pad = { false, false, false, false, false, false };

    if ( kode_enter("kode_button_read_all") )
    {
        const uint32_t mask = button_mask();

        pad.up     = ((mask >> (uint32_t)KDRV_BTN_UP) & 1U) != 0U;
        pad.down   = ((mask >> (uint32_t)KDRV_BTN_DOWN) & 1U) != 0U;
        pad.left   = ((mask >> (uint32_t)KDRV_BTN_LEFT) & 1U) != 0U;
        pad.right  = ((mask >> (uint32_t)KDRV_BTN_RIGHT) & 1U) != 0U;
        pad.top    = ((mask >> (uint32_t)KDRV_BTN_TOP) & 1U) != 0U;
        pad.bottom = ((mask >> (uint32_t)KDRV_BTN_BOT) & 1U) != 0U;
    }
    return pad;
}
