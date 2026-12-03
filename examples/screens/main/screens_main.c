/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file screens_main.c
 * @brief kodeOS example: two screens kept at once and a button on each that switches to the other.
 */
#include "kode.h"

/* What the launcher shows, and the category it files this app under. */
KODE_APP_MANIFEST("Screens", "example");

/** @brief How long the loop sleeps between two looks at the buttons, in ms. */
#define SCREENS_LOOK_MS 20U

void app_main(void)
{
    /* Brings up logging, QF, the event pools, the core AOs and every owner
     * this app calls. Returns rather than blocking. */
    kode_init();

    /* A made screen is built, not shown: the adds that follow go to it. */
    kode_screen_t const home = kode_screen_make("Home");
    (void)kode_screen_add_text("This is the first screen");
    kode_widget_t const to_other = kode_screen_add_button("Next");

    kode_screen_t const other = kode_screen_make("Other");
    (void)kode_screen_add_text("This is the second screen");
    kode_widget_t const to_home = kode_screen_add_button("Back");

    /* Put the first one on the glass. The one it leaves stays kept as it was. */
    (void)kode_screen_show(home);

    for ( ;; )
    {
        if ( kode_widget_was_pressed(to_other) )
        {
            (void)kode_screen_show(other);
        }
        if ( kode_widget_was_pressed(to_home) )
        {
            (void)kode_screen_show(home);
        }
        kode_delay(SCREENS_LOOK_MS);
    }
}
