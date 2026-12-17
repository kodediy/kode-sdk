/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode.h
 * @brief The standard layer: blocking calls for an app's own tasks.
 */
#ifndef KODE_H_
#define KODE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"   /* CONFIG_KODE_BLE_APP_VALUE_MAX */

#include "kode_colors.h"
#include "kode_defs.h"
#include "kode_init.h"
#include "kode_http_off.h"   /* kode_http_off_t, KODE_HTTP_OFF_MAX */
#include "kode_http_header.h" /* kode_http_header_t, a request's own headers */
#include "kapp_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KODE_VERSION_MAJOR 4U /**< Major version of the kode API. */
#define KODE_VERSION_MINOR 0U /**< Minor version of the kode API. */

/** @brief A timeout with no limit, for the calls that wait for something. */
#define KODE_FOREVER UINT32_MAX

/** @brief Marks a printf-style call so the compiler checks its arguments. */
#if defined(__GNUC__)
#define KODE_PRINTF_FORMAT(fmt_, args_) __attribute__((format(printf, fmt_, args_)))
#else
#define KODE_PRINTF_FORMAT(fmt_, args_)
#endif

/**
 * @brief Why this task's last kode.h call failed.
 *
 * A failed call sets it, a successful one clears it. Valid until the task's
 * next kode.h call, which may take it as an argument:
 * `kode_print("no file: %s", kode_error())` prints the reason.
 *
 * The first unknown name of each kind (a button, an axis, a vibration, an
 * event...) is also written to the log as a warning, once per boot.
 *
 * kode.h is for tasks. A call from an interrupt returns its failure value at
 * once and does nothing, and the log says so once per boot; a call made
 * before the scheduler runs, from a global's initialiser or a constructor,
 * does the same with a line of its own, so it belongs in setup() or
 * app_main(), and until the scheduler runs this answers a fixed text of its
 * own that says the call came too early; a call from an Active Object is
 * refused, and this says why. Calls that only read are not checked: this
 * one, kode_http_status(), kode_rgb(), kode_ble_hid_ready() and the event
 * names, such as kode_event_wifi_connected(); kode_ble_hid_select() keeps its
 * choice before it checks.
 *
 * @return Short English text; "" when there is none. Never NULL.
 */
const char *kode_error(void);

/* ---- System ---- */

/**
 * @brief Sleep this task.
 * @param ms Milliseconds; under one tick (1 ms) only yields. KODE_FOREVER is
 *           about 49.7 days, not forever.
 */
void kode_delay(uint32_t ms);

/**
 * @brief Milliseconds since boot.
 * @return The count; it wraps after about 49 days, so subtract readings as
 *         uint32_t. 0 when refused.
 */
uint32_t kode_uptime_ms(void);

/**
 * @brief The wall clock, in Unix seconds UTC.
 *
 * Set by SNTP, by `time set`, or restored after a power cut (then it may be
 * behind). kode_time_local() reads it in the board's zone.
 *
 * @return Seconds since 1970-01-01 UTC; -1 while the clock is not set or when
 *         refused.
 */
int64_t kode_time_unix(void);

/** @brief A moment of local time, broken down. */
typedef struct {
    uint16_t year;     /**< The year itself: 2026.                       */
    uint8_t  month;    /**< 1 (January) to 12.                           */
    uint8_t  day;      /**< The day of the month, 1 to 31.               */
    uint8_t  hour;     /**< 0 to 23.                                     */
    uint8_t  minute;   /**< 0 to 59.                                     */
    uint8_t  second;   /**< 0 to 59, 60 for a leap second.               */
    uint8_t  weekday;  /**< 0 = Sunday to 6 = Saturday.                  */
} kode_time_t;

/**
 * @brief The wall clock as local time, in the board's zone.
 *
 * The zone is the setting `config key="zone"`, a POSIX TZ string such as
 * "CET-1CEST,M3.5.0,M10.5.0/3", kept by the system for every app; UTC while
 * none is stored. A change of zone applies at once, and a reading is wholly
 * one zone's.
 *
 * @param[out] out Filled on true only.
 * @return true with @p out filled; false while the clock is not set, for a
 *         NULL @p out, or when refused.
 */
bool kode_time_local(kode_time_t *out);

/**
 * @brief This board's serial, such as "KODE78YR5EEV0XS".
 * @return Owned by kodeOS, valid for the firmware's life; "" when the MAC is
 *         unreadable or when refused. Never NULL.
 */
const char *kode_device_id(void);

/** @brief End the app and go back to kodeOS. Does not return, unless refused. */
void kode_exit(void);

#define KODE_PRINT_MAX 200U  /**< Bytes of one kode_print() text, NUL included. */

/**
 * @brief Print one line on the console, as printf() formats it.
 *
 * The line goes out with kodeOS's own log as `!N <ms> app <text>`, and it is
 * shown whatever `config key="log"` filters, unless the log is off. A text
 * longer than KODE_PRINT_MAX - 1 bytes is cut there; no newline is needed.
 *
 * @param fmt printf()'s format; NULL prints nothing and kode_error() says so.
 */
void kode_print(const char *fmt, ...) KODE_PRINTF_FORMAT(1, 2);

/**
 * @brief A random number from the chip's hardware random generator.
 *
 * Every number from @p min to @p max, both included, is equally likely.
 *
 * @param min The smallest number it may answer.
 * @param max The largest number it may answer; not below @p min.
 * @return The number; @p min when @p max is below it (kode_error() says so)
 *         or when refused.
 */
uint32_t kode_random(uint32_t min, uint32_t max);

/* ---- Buttons ---- */

/*
 * Names: "up", "down", "left", "right", "top", "bottom", any case, no spaces;
 * the KODE_BUTTON_ constants below are the same words. An unknown name or NULL
 * fails and kode_error() names it.
 */

#define KODE_BUTTON_UP     "up"      /**< The pad's up button.            */
#define KODE_BUTTON_DOWN   "down"    /**< The pad's down button.          */
#define KODE_BUTTON_LEFT   "left"    /**< The pad's left button.          */
#define KODE_BUTTON_RIGHT  "right"   /**< The pad's right button.         */
#define KODE_BUTTON_TOP    "top"     /**< The side button at the top.     */
#define KODE_BUTTON_BOTTOM "bottom"  /**< The side button at the bottom.  */

/** @brief Which buttons are down, from one reading. */
typedef struct {
    bool up;     /**< The pad's up button. */
    bool down;   /**< The pad's down button. */
    bool left;   /**< The pad's left button. */
    bool right;  /**< The pad's right button. */
    bool top;    /**< The side button at the top. */
    bool bottom; /**< The side button at the bottom. */
} kode_buttons_t;

/**
 * @brief Whether a button is down now.
 * @param name The button, such as KODE_BUTTON_TOP or "top".
 * @return true while held; false otherwise, on a bad name or when refused.
 */
bool kode_button_is_pressed(const char *name);

/**
 * @brief Whether a button was pressed since the last ask.
 *
 * Shares one count per button with kode_button_get_presses() and with every
 * task: asking either consumes the news. The first ask counts from boot.
 *
 * @param name The button, such as KODE_BUTTON_TOP or "top".
 * @return true after at least one press; false otherwise, on a bad name or
 *         when refused.
 */
bool kode_button_was_pressed(const char *name);

/**
 * @brief How many presses since the last ask; the count then restarts.
 *
 * The same shared count as kode_button_was_pressed().
 *
 * @param name The button, such as KODE_BUTTON_TOP or "top".
 * @return The presses; 0 on a bad name or when refused (kode_error() tells
 *         them from no press).
 */
uint32_t kode_button_get_presses(const char *name);

/**
 * @brief All six buttons from one reading.
 * @return Their states; all false when refused.
 */
kode_buttons_t kode_button_read_all(void);

/* ---- Events ---- */

/*
 * Events, any case: button_<name>_pressed, button_<name>_released, and
 * button_<name>_held for top and bottom; the source is the button's name.
 * Also wifi_connected and wifi_lost; the source is the network's name. A board
 * already online when the layer starts counts as connected: no event for that.
 * Also mqtt_message: the source is the topic, the text the payload, the value
 * its length in bytes.
 * Also battery_low: the value is the level, in percent, as it fell below
 * KODE_BATTERY_LOW_PCT.
 * Also pin_power_5v_cut: the board stopped the 5 V kode_pin_power_5v() put on
 * J3. The source says why: "cell" (the cell under 3.3 V), "fault" (the boost's
 * fault) or "off" (the board switching off); the value is the cell's voltage
 * in mV, 0 when unread. Never sent for the app's own kode_pin_power_5v(false).
 * ir_received: source "NEC" (KODE_IR_NEC), value the command, text the address
 * "0x0004"; "unknown" (KODE_IR_UNKNOWN) for any other frame.
 * A listener or a waiter for it arms the receiver, once the C5 link is up.
 * nfc_tag: source the card, text the UID; also on the app's own NFC reads, with or without kode_nfc_scan_start().
 * touch_pressed, touch_moved and touch_released: the finger's point in x and
 * y (see the touch calls); every other event's point is 0, 0.
 * pin_<n>_changed, n = 8..21, the IO number printed on the case: the value is the pin's new level, 0 or 1. A
 * listener or a waiter for it makes pin n an input with no pull and attaches
 * its interrupt; each change is read KODE_PIN_SETTLE_MS after its edge, so a
 * bounce is one event at the level it settled on, and an edge that settles
 * back at the level last sent sends nothing. While anything listens, the pin
 * stays an input: kode_pin_write(), kode_pin_write_pwm(), kode_pin_read_analog()
 * and a bus's begin on it fail with "pin N is listened to". The last listener
 * removed, or the last wait over, lets the pin go to high impedance. A pin
 * lent to a bus cannot be listened to.
 * The first event call starts the layer's own Active Object at QP level
 * KODE_PRIO_USER_GUI (3), which an app's own AO then cannot take. Refused in
 * the kodeOS image.
 *
 * ble_connected and ble_disconnected: a phone connected or left; any phone,
 * the console's included. ble_written: a phone wrote to the app's own
 * service (KODE_BLE_SERVICE); the source is the characteristic's name, the
 * value how many bytes, and the text the bytes themselves, NULs included,
 * followed by one NUL. ble_taken: a phone's read took a value from a
 * KODE_BLE_QUEUED characteristic; the source is its name, the value how many
 * are still queued. A listener or a waiter for any of the four has the radio
 * send them.
 *
 * ble_pair_code and ble_pair_done: a device is pairing with the board. The
 * first carries the code to show, as the value and, with its leading zeroes,
 * as six digits of text; the second says the pairing ended, value 1 when the
 * device is bonded and 0 when it is not. See kode_ble_pair_open().
 *
 * An event comes only from an owner the app links, and an app links an owner
 * by naming one of its calls. Twelve events have an owner no other call need
 * link: ir_received (the infrared), wifi_connected and wifi_lost (the radio,
 * which joins a remembered network by itself), the three touch events (the
 * touch panel) and the six Bluetooth events (the radio). Name those with
 * KODE_EVENT_IR_RECEIVED, KODE_EVENT_WIFI_CONNECTED, KODE_EVENT_WIFI_LOST, the
 * KODE_EVENT_TOUCH_ constants and the KODE_EVENT_BLE_ constants, which link
 * it. Typed as a string in an app that links no such owner, the event is
 * refused and kode_error() names the constant.
 *
 * The events with no owner to link have a constant each, the same word:
 * KODE_EVENT_BUTTON_<B>_PRESSED and _RELEASED, KODE_EVENT_BUTTON_TOP_HELD and
 * _BOTTOM_HELD, KODE_EVENT_PIN_<N>_CHANGED, KODE_EVENT_MQTT_MESSAGE,
 * KODE_EVENT_BATTERY_LOW, KODE_EVENT_PIN_POWER_5V_CUT, KODE_EVENT_NFC_TAG and
 * the five signals of a screen's nodes below. The words as text, any case,
 * work the same.
 *
 * node_pressed, node_changed, node_selected, screen_shown and screen_hidden:
 * a node of a kept screen sent a signal; the node is the event's node, the
 * value the signal's number (0 for a press, a shown and a hidden screen). A
 * tap on a button is node_pressed; a finger that flips a switch is
 * node_changed with its new 0 or 1, one that moves a slider node_changed with
 * its new number; a list sends node_selected with the row on every tap of a
 * row, the chosen one included, and among many (the one row with chevrons)
 * only when the row changes; a value the app sets sends nothing. A
 * screen put on the glass in place of
 * another sends screen_hidden for the one it covers, then screen_shown.
 * A listener of the event hears every node's; kode_node_connect() hears one
 * node's, after the event's listeners, and takes no place of the
 * KODE_LISTENERS_MAX.
 */

#define KODE_EVENT_BUTTON_UP_PRESSED      "button_up_pressed"       /**< The pad's up button went down.        */
#define KODE_EVENT_BUTTON_UP_RELEASED     "button_up_released"      /**< The pad's up button came up.          */
#define KODE_EVENT_BUTTON_DOWN_PRESSED    "button_down_pressed"     /**< The pad's down button went down.      */
#define KODE_EVENT_BUTTON_DOWN_RELEASED   "button_down_released"    /**< The pad's down button came up.        */
#define KODE_EVENT_BUTTON_LEFT_PRESSED    "button_left_pressed"     /**< The pad's left button went down.      */
#define KODE_EVENT_BUTTON_LEFT_RELEASED   "button_left_released"    /**< The pad's left button came up.        */
#define KODE_EVENT_BUTTON_RIGHT_PRESSED   "button_right_pressed"    /**< The pad's right button went down.     */
#define KODE_EVENT_BUTTON_RIGHT_RELEASED  "button_right_released"   /**< The pad's right button came up.       */
#define KODE_EVENT_BUTTON_TOP_PRESSED     "button_top_pressed"      /**< The top side button went down.        */
#define KODE_EVENT_BUTTON_TOP_RELEASED    "button_top_released"     /**< The top side button came up.          */
#define KODE_EVENT_BUTTON_TOP_HELD        "button_top_held"         /**< The top side button is held.          */
#define KODE_EVENT_BUTTON_BOTTOM_PRESSED  "button_bottom_pressed"   /**< The bottom side button went down.     */
#define KODE_EVENT_BUTTON_BOTTOM_RELEASED "button_bottom_released"  /**< The bottom side button came up.       */
#define KODE_EVENT_BUTTON_BOTTOM_HELD     "button_bottom_held"      /**< The bottom side button is held.       */

#define KODE_EVENT_PIN_8_CHANGED          "pin_8_changed"           /**< IO8 of J3 changed level.          */
#define KODE_EVENT_PIN_9_CHANGED          "pin_9_changed"           /**< IO9 of J3 changed level.          */
#define KODE_EVENT_PIN_10_CHANGED         "pin_10_changed"          /**< IO10 of J3 changed level.         */
#define KODE_EVENT_PIN_11_CHANGED         "pin_11_changed"          /**< IO11 of J3 changed level.         */
#define KODE_EVENT_PIN_12_CHANGED         "pin_12_changed"          /**< IO12 of J3 changed level.         */
#define KODE_EVENT_PIN_13_CHANGED         "pin_13_changed"          /**< IO13 of J3 changed level.         */
#define KODE_EVENT_PIN_14_CHANGED         "pin_14_changed"          /**< IO14 of J3 changed level.         */
#define KODE_EVENT_PIN_15_CHANGED         "pin_15_changed"          /**< IO15 of J3 changed level.         */
#define KODE_EVENT_PIN_16_CHANGED         "pin_16_changed"          /**< IO16 of J3 changed level.         */
#define KODE_EVENT_PIN_17_CHANGED         "pin_17_changed"          /**< IO17 of J3 changed level.         */
#define KODE_EVENT_PIN_18_CHANGED         "pin_18_changed"          /**< IO18 of J3 changed level.         */
#define KODE_EVENT_PIN_19_CHANGED         "pin_19_changed"          /**< IO19 of J3 changed level.         */
#define KODE_EVENT_PIN_20_CHANGED         "pin_20_changed"          /**< IO20 of J3 changed level.         */
#define KODE_EVENT_PIN_21_CHANGED         "pin_21_changed"          /**< IO21 of J3 changed level.         */

#define KODE_EVENT_MQTT_MESSAGE           "mqtt_message"            /**< A broker's message arrived.           */
#define KODE_EVENT_BATTERY_LOW            "battery_low"             /**< The level fell below KODE_BATTERY_LOW_PCT. */
#define KODE_EVENT_PIN_POWER_5V_CUT       "pin_power_5v_cut"        /**< The board stopped J3's 5 V.           */
#define KODE_EVENT_NFC_TAG                "nfc_tag"                 /**< A tag was read.                       */

#define KODE_EVENT_NODE_PRESSED           "node_pressed"            /**< A button of a screen was tapped.      */
#define KODE_EVENT_NODE_CHANGED           "node_changed"            /**< A widget's value changed.             */
#define KODE_EVENT_NODE_SELECTED          "node_selected"           /**< A row of a list was chosen.           */
#define KODE_EVENT_SCREEN_SHOWN           "screen_shown"            /**< A kept screen went on the glass.      */
#define KODE_EVENT_SCREEN_HIDDEN          "screen_hidden"           /**< A kept screen left the glass.         */
#define KODE_EVENT_NODE_TOUCHED           "node_touched"            /**< A finger landed on a stage node.      */

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "ir_received", naming the infrared so the app links it. */
#define KODE_EVENT_IR_RECEIVED    kode_event_ir_received()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "wifi_connected", naming the radio so the app links it. */
#define KODE_EVENT_WIFI_CONNECTED kode_event_wifi_connected()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "wifi_lost", naming the radio so the app links it. */
#define KODE_EVENT_WIFI_LOST      kode_event_wifi_lost()

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "ble_connected", naming the radio so the app links it. */
#define KODE_EVENT_BLE_CONNECTED    kode_event_ble_connected()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "ble_disconnected", naming the radio so the app links it. */
#define KODE_EVENT_BLE_DISCONNECTED kode_event_ble_disconnected()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "ble_written", naming the radio so the app links it. */
#define KODE_EVENT_BLE_WRITTEN      kode_event_ble_written()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "ble_taken", naming the radio so the app links it. */
#define KODE_EVENT_BLE_TAKEN        kode_event_ble_taken()

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "ble_pair_code", naming the radio so the app links it. */
#define KODE_EVENT_BLE_PAIR_CODE    kode_event_ble_pair_code()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "ble_pair_done", naming the radio so the app links it. */
#define KODE_EVENT_BLE_PAIR_DONE    kode_event_ble_pair_done()

/**
 * @brief The radio's event name for a pairing's code; what KODE_EVENT_BLE_PAIR_CODE calls.
 * @return "ble_pair_code".
 */
const char *kode_event_ble_pair_code(void);

/**
 * @brief The radio's event name for a pairing that ended; what KODE_EVENT_BLE_PAIR_DONE calls.
 * @return "ble_pair_done".
 */
const char *kode_event_ble_pair_done(void);

/**
 * @brief The radio's event name for a phone that connected; what KODE_EVENT_BLE_CONNECTED calls.
 * @return "ble_connected".
 */
const char *kode_event_ble_connected(void);

/**
 * @brief The radio's event name for a phone that left; what KODE_EVENT_BLE_DISCONNECTED calls.
 * @return "ble_disconnected".
 */
const char *kode_event_ble_disconnected(void);

/**
 * @brief The radio's event name for a write to the app's service; what KODE_EVENT_BLE_WRITTEN calls.
 * @return "ble_written".
 */
const char *kode_event_ble_written(void);

/**
 * @brief The radio's event name for a read that took a queued value; what KODE_EVENT_BLE_TAKEN calls.
 * @return "ble_taken".
 */
const char *kode_event_ble_taken(void);

/**
 * @brief The infrared's event name; what KODE_EVENT_IR_RECEIVED calls.
 * @return "ir_received".
 */
const char *kode_event_ir_received(void);

/**
 * @brief The radio's event name for an address got; what KODE_EVENT_WIFI_CONNECTED calls.
 * @return "wifi_connected".
 */
const char *kode_event_wifi_connected(void);

/**
 * @brief The radio's event name for the address lost; what KODE_EVENT_WIFI_LOST calls.
 * @return "wifi_lost".
 */
const char *kode_event_wifi_lost(void);

#define KODE_LISTENERS_MAX     32U  /**< Listeners at once, across all events. */
#define KODE_EVENT_QUEUE_DEPTH 16U  /**< Events queued for the listeners; past it they drop. */
#define KODE_EVENT_NAME_MAX    32U  /**< Bytes of an event name, NUL included. */
#define KODE_EVENT_SOURCE_MAX  80U  /**< Bytes of a source, NUL included; longer is cut. */
#define KODE_EVENT_TEXT_MQTT   256U /**< Bytes of one MQTT payload's text, NUL included. */
#if defined(CONFIG_KODE_BLE_APP_VALUE_MAX) && ((CONFIG_KODE_BLE_APP_VALUE_MAX + 1U) > KODE_EVENT_TEXT_MQTT)
#define KODE_EVENT_TEXT_MAX    ((uint32_t)CONFIG_KODE_BLE_APP_VALUE_MAX + 1U) /**< Bytes of a text, NUL included: one Bluetooth value. */
#else
#define KODE_EVENT_TEXT_MAX    KODE_EVENT_TEXT_MQTT /**< Bytes of a text, NUL included: one MQTT payload. */
#endif

/** @brief An event, as a listener or a waiter receives it. */
typedef struct {
    const char *name;   /**< Such as "button_top_pressed", KODE_EVENT_BUTTON_TOP_PRESSED. */
    const char *source; /**< Who sent it; "" when nobody. */
    int32_t     value;  /**< Its number; 0 when it has none. */
    const char *text;   /**< Its payload; "" when it has none. */
    int16_t     x;      /**< A touch event's or KODE_EVENT_NODE_TOUCHED's x, in glass pixels; 0 for every other event. */
    int16_t     y;      /**< A touch event's or KODE_EVENT_NODE_TOUCHED's y, in glass pixels; 0 for every other event. */
    uint32_t    node;   /**< The node that sent a node's signal (kode_node_connect()); 0 for every other event. */
} kode_event_t;

/**
 * @brief A listener.
 *
 * Runs in kodeOS's listener task, one at a time, in event order. The strings
 * live until it returns.
 *
 * kode_event_wait() is refused there, and so are kode_setting_set() and
 * kode_setting_get(), as that task's stack is in PSRAM; every other kode.h
 * call is allowed.
 *
 * The task runs at the priority of an Arduino sketch's loop(), beside the
 * app's own task and not between its calls: data they share needs a lock,
 * an atomic or a queue. kode_error() is per task, so a listener's failure
 * shows in the listener, not in the app's task.
 *
 * @param e The event.
 */
typedef void (*kode_listener_t)(const kode_event_t *e);

/**
 * @brief Call @p fn every time the event happens.
 *
 * Listeners run in the order they were added; adding the same pair twice
 * registers it once. What a listener may call: kode_listener_t.
 *
 * @param event The event's name.
 * @param fn    The listener.
 * @return true when registered; false on a bad name, a NULL @p fn, a full
 *         table, level 3 taken, or when refused.
 */
bool kode_event_add_listener(const char *event, kode_listener_t fn);

/**
 * @brief Stop calling @p fn for the event; a call already running finishes.
 * @param event The event's name, as added.
 * @param fn    The listener, as added.
 * @return true when it was removed; false when it was not registered, on a
 *         NULL argument or when refused.
 */
bool kode_event_remove_listener(const char *event, kode_listener_t fn);

/**
 * @brief Wait for the event.
 *
 * Only an event pushed after the wait began counts. Every waiting task gets
 * it. Refused inside a listener. Never delete a task while it waits.
 *
 * @param event The event's name.
 * @param ms    Milliseconds, or KODE_FOREVER; 0 returns false at once.
 * @param out   Receives the event, its strings valid until this task's next
 *              wait; may be NULL.
 * @return true when it happened; false on timeout, a bad name, level 3 taken,
 *         or when refused.
 */
bool kode_event_wait(const char *event, uint32_t ms, kode_event_t *out);

/* ---- Colours and the LED ---- */

#define KODE_LED_CURRENT_DEFAULT_MA 5U   /**< Current of a colour of the LED at its highest level, mA. */
#define KODE_LED_CURRENT_MAX_MA     24U  /**< The most kode_led_set_max_current() takes, mA.           */

/**
 * @brief A colour from red, green and blue.
 * @param r Red, 0 to 255.
 * @param g Green, 0 to 255.
 * @param b Blue, 0 to 255.
 * @return 0xRRGGBB.
 */
kode_color_t kode_rgb(uint8_t r, uint8_t g, uint8_t b);

/**
 * @brief Light the LED; waits up to 100 ms for the owner to take it.
 * @param c A colour such as KODE_BLUE; the top byte is ignored.
 * @return true when taken; false when not or when refused.
 */
bool kode_led_set_color(kode_color_t c);

/**
 * @brief kode_led_set_color(kode_rgb(r, g, b)).
 * @param r Red, 0 to 255.
 * @param g Green, 0 to 255.
 * @param b Blue, 0 to 255.
 * @return As kode_led_set_color().
 */
bool kode_led_set_rgb(uint8_t r, uint8_t g, uint8_t b);

/**
 * @brief Set how bright the LED can be: the current of a colour at its highest level, 255.
 *
 * A lower level gets its share of it. It is KODE_LED_CURRENT_DEFAULT_MA until
 * the app asks for another, and lasts until the app ends; a lit LED takes it at
 * once. The three colours add up: at KODE_LED_CURRENT_MAX_MA white takes 72 mA
 * from the battery, against 15 mA at the default. Waits like kode_led_set_color().
 *
 * @param ma 1 to KODE_LED_CURRENT_MAX_MA, mA.
 * @return As kode_led_set_color(); false also when @p ma is out of range.
 */
bool kode_led_set_max_current(uint32_t ma);

/**
 * @brief Switch the LED off; waits like kode_led_set_color().
 * @return As kode_led_set_color().
 */
bool kode_led_off(void);

/**
 * @brief Flip the LED: on if it is off, off if it is on; waits like kode_led_set_color().
 * @return As kode_led_set_color().
 */
bool kode_led_toggle(void);

/* ---- Files ---- */

/*
 * Paths: "sd", "flash" or "data", then nothing or "/" and the rest:
 * "sd/log.txt", "flash/logs/a.csv", "data/level1.json". Any case for the
 * first word; no leading "/", no empty, "." or ".." part, no name FAT does
 * not take (a control character or one of " * : < > ? | \ in it, or only dots
 * and spaces). A bad path fails at once and kode_error() names it. Names are
 * UTF-8, in a path and in a listing, and a path that is not well-formed UTF-8
 * is a bad path; a computer reads the same names off the card. A file call
 * waits for another task's file call to finish.
 *
 * "data" is the app's own folder, on the card or on the internal memory, read
 * and written like the other two. The app's package may bring files into it;
 * an install replaces the files it brings and leaves the rest. With no folder
 * yet, a read finds nothing and makes nothing, and the first write makes the
 * folder on the card when the card took a test write as it was mounted and
 * has room, else on the internal memory. A folder on both is the internal
 * memory's. The folder's place is looked up once a run. "data" itself is
 * neither deleted nor renamed. A path on data
 * takes at most 39 bytes (KODE_FILE_DATA_PATH_MAX with its NUL), where one
 * on sd or flash takes 90; a plain letter, digit or sign is one byte, a
 * letter with an accent or outside the Latin alphabet two to four. kodeOS
 * itself has no data folder.
 */

#define KODE_FILE_PATH_MAX 91U      /**< Bytes of a path, NUL included. */
#define KODE_FILE_DATA_PATH_MAX 40U /**< Bytes of a path on data, NUL included: room for the app's folder and ".tmp". */
#define KODE_FILE_WRITE_PATH_MAX 87U /**< Bytes of a path a whole-file write takes, NUL included: room for ".tmp". */
#define KODE_FILE_NAME_MAX 96U      /**< Bytes of one name in a listing, NUL included. */
#define KODE_FILE_LIST_MAX 24U      /**< Entries one listing carries. */
#define KODE_FILE_READ_MAX 4194304U /**< Largest file a read returns: 4 MiB. */
#define KODE_FILE_BUSY_MS  5000U    /**< How long each storage request waits if storage is busy. */

/** @brief What one path is. */
typedef struct {
    bool     exists;     /**< Something is at the path. */
    bool     is_folder;  /**< It is a folder; false for a file or for nothing. */
    uint32_t size;       /**< Bytes of a file; 0 for a folder or for nothing. */
} kode_file_status_t;

/** @brief One entry of a listing. */
typedef struct {
    char     name[KODE_FILE_NAME_MAX];  /**< Its name, without the folder; cut when name_cut is set. */
    bool     is_folder;                 /**< A folder rather than a file. */
    uint32_t size;                      /**< Bytes of a file; 0 for a folder. */
    bool     name_cut;                  /**< The name is longer than name holds and is cut at a whole
                                         *   UTF-8 character: no call opens the entry by it. */
} kode_file_entry_t;

/** @brief What a listing carries. */
typedef struct {
    uint32_t          count;                       /**< Entries in use. */
    bool              more;                        /**< The folder holds more than were listed. */
    kode_file_entry_t entries[KODE_FILE_LIST_MAX]; /**< The entries, in folder order. */
} kode_file_list_t;

/**
 * @brief Read a whole file as text.
 *
 * Blocks. A file over KODE_FILE_READ_MAX fails. A NUL is added after the
 * last byte; a NUL inside the file ends the text early (kode_file_read_bytes()
 * has every byte).
 *
 * @param path "sd/..." or "flash/...".
 * @return The text, valid until this task's next kode_file_read(); "" on
 *         failure or for an empty file (kode_error() tells them apart).
 */
const char *kode_file_read(const char *path);

/**
 * @brief Read a whole file as bytes.
 *
 * Blocks. A file over KODE_FILE_READ_MAX fails.
 *
 * @param path "sd/..." or "flash/...".
 * @param len  Out: the bytes read; 0 on failure. May be NULL.
 * @return The bytes, valid until this task's next kode_file_read_bytes();
 *         NULL on failure.
 */
const uint8_t *kode_file_read_bytes(const char *path, uint32_t *len);

/**
 * @brief Read up to @p cap bytes of a file, starting at @p offset.
 *
 * Blocks. The file can be of any size FAT32 holds, up to 4 GiB - 1
 * (4,294,967,295 bytes): KODE_FILE_READ_MAX does not limit it.
 * The bytes land in @p buf; the task keeps nothing. A read that ends past the
 * end of the file gives the bytes there are. A read at or past the end, of an
 * empty file, or of 0 bytes gives none and is not an error. A file that is
 * shorter than it was when the read began fails. An Active Object reads with
 * kode_sys_file_read().
 *
 * @param path   "sd/..." or "flash/...".
 * @param offset The first byte to read.
 * @param buf    Where the bytes go: @p cap bytes of room. NULL is refused.
 * @param cap    The most bytes to read.
 * @param got    Out: the bytes read, fewer than @p cap only at the end of the
 *               file; 0 on failure. NULL is refused.
 * @return true when the read was done, even if it gave nothing; false
 *         otherwise, with kode_error() saying why (no such file, a folder, a
 *         bad path, a refused @p buf or @p got).
 */
bool kode_file_read_at(const char *path, uint32_t offset, void *buf, uint32_t cap, uint32_t *got);

/**
 * @brief Create a file with @p text, or replace what it held.
 *
 * Blocks. "" empties the file. The folder must already exist. The text goes
 * to a copy beside the file, its name with ".tmp" added, which takes the
 * file's place once all of it is written. A failure leaves the file as it
 * was and removes the copy, but for one case: the copy cannot take the name
 * and no file is left on it, the old one included. Then the copy stays, any
 * old file is its name with ".bak" added, and kode_error() says so. The
 * volume holds the old file and the copy together until then, so it
 * needs room for both. A path takes at most KODE_FILE_WRITE_PATH_MAX bytes. A
 * reset during the write can leave the copy, or the old file as ".bak" and
 * nothing on the name. The next write of the path that succeeds removes both.
 *
 * @param path "sd/..." or "flash/...".
 * @param text The text to write.
 * @return true when all of it is written; false otherwise, with
 *         kode_error() saying how far it got.
 */
bool kode_file_write(const char *path, const char *text);

/**
 * @brief Add @p text at the end of a file, creating it if it is not there.
 *
 * Blocks. The text goes onto the file itself, in parts: a failure after the
 * first leaves what the parts before it added.
 *
 * @param path "sd/..." or "flash/...".
 * @param text The text to add.
 * @return As kode_file_write().
 */
bool kode_file_append(const char *path, const char *text);

/**
 * @brief Create a file with @p len bytes, or replace what it held.
 *
 * Blocks. A 0 inside @p data is written like any byte. The folder must
 * already exist. @p len is any size the volume can hold beside the file it
 * replaces: as kode_file_write(), the bytes go to a copy that takes the
 * file's place once all of them are written, and a failure leaves what
 * kode_file_write()'s leaves. A @p len of 0 with a @p data that is not NULL
 * empties the file.
 * An Active Object writes with kode_sys_file_write(), which writes in place.
 *
 * @param path "sd/..." or "flash/...".
 * @param data The bytes. NULL is refused, whatever @p len is.
 * @param len  How many.
 * @return true when all of it is written; false otherwise, with
 *         kode_error() saying how far it got.
 */
bool kode_file_write_bytes(const char *path, const void *data, uint32_t len);

/**
 * @brief Add @p len bytes at the end of a file, creating it if it is not there.
 *
 * Blocks. As kode_file_write_bytes(), but what the file held stays.
 *
 * @param path "sd/..." or "flash/...".
 * @param data The bytes. NULL is refused, whatever @p len is.
 * @param len  How many.
 * @return As kode_file_write_bytes().
 */
bool kode_file_append_bytes(const char *path, const void *data, uint32_t len);

/**
 * @brief What a path is.
 *
 * Blocks. A path with nothing at it is an answer, not an error.
 *
 * @param path "sd/..." or "flash/...".
 * @return The status; all false and 0 on failure (kode_error() says why).
 */
kode_file_status_t kode_file_status(const char *path);

/**
 * @brief How big a volume is and how much of it is free.
 *
 * Blocks. On a large card the first count can take hundreds of milliseconds.
 * An Active Object asks with kode_sys_file_space().
 *
 * @param volume       "sd" or "flash", with or without a "/" after it; a path
 *                     inside a volume is refused.
 * @param total_bytes  Out: what the volume's filesystem spans; 0 on failure.
 *                     NULL is refused. A whole number of kilobytes.
 * @param free_bytes   Out: what is left of it; 0 on failure. NULL is refused.
 *                     A whole number of kilobytes.
 * @return true when the volume was counted; false otherwise, with
 *         kode_error() saying why (a bad volume, no card, storage busy or
 *         silent).
 */
bool kode_file_space(const char *volume, uint64_t *total_bytes, uint64_t *free_bytes);

/**
 * @brief Whether anything is at a path.
 *
 * Blocks.
 *
 * @param path "sd/..." or "flash/...".
 * @return true for a file or a folder; false for nothing, with kode_error()
 *         "" for nothing and the reason for a failure.
 */
bool kode_file_exists(const char *path);

/**
 * @brief List one folder: its own entries, one level.
 *
 * Blocks. KODE_FILE_LIST_MAX entries at most; `more` says there were others.
 * A name longer than KODE_FILE_NAME_MAX holds is listed cut, with `name_cut`
 * set; such an entry cannot be opened by that name.
 *
 * @param folder "sd", "flash" or "sd/...", "flash/..." naming a folder.
 * @return The listing, valid until this task's next kode_file_list() or
 *         kode_file_list_from(); never NULL: empty on failure, with
 *         kode_error() saying why.
 */
const kode_file_list_t *kode_file_list(const char *folder);

/**
 * @brief List one folder from its @p skip-th entry on.
 *
 * Blocks. kode_file_list(folder) is kode_file_list_from(folder, 0). A folder
 * of more than KODE_FILE_LIST_MAX entries is read a page at a time: while
 * `more` is set, ask again with the entries read so far. A @p skip at or past
 * the last entry lists nothing and is not an error. Every page walks the
 * folder from its first entry, so a page deep into a large folder takes
 * longer than the first. An entry created or deleted between two pages moves
 * the ones after it, so a page can then repeat an entry or miss one. An
 * Active Object lists with kode_sys_file_list().
 *
 * @param folder As kode_file_list().
 * @param skip   The entries to leave out: the ones earlier pages gave.
 * @return The listing, valid until this task's next kode_file_list() or
 *         kode_file_list_from(); never NULL: empty on failure, with
 *         kode_error() saying why.
 */
const kode_file_list_t *kode_file_list_from(const char *folder, uint32_t skip);

/**
 * @brief Delete a file, or a folder with nothing in it.
 *
 * Blocks. "sd" and "flash" themselves are refused.
 *
 * @param path "sd/..." or "flash/...".
 * @return true when it is gone; false otherwise, with kode_error() saying why.
 */
bool kode_file_delete(const char *path);

/**
 * @brief Make one folder; the folder above must already exist.
 *
 * Blocks. A folder already there counts as made.
 *
 * @param path "sd/..." or "flash/...".
 * @return true when the folder is there; false otherwise, with kode_error()
 *         saying why.
 */
bool kode_file_create_folder(const char *path);

/**
 * @brief Rename a file or folder where it is.
 *
 * Blocks. A volume itself is refused.
 *
 * @param path     "sd/..." or "flash/...".
 * @param new_name One name: not empty, not "." or "..", no '/', one FAT takes.
 * @return true when renamed; false otherwise, with kode_error() saying why.
 */
bool kode_file_rename(const char *path, const char *new_name);

/**
 * @brief Move a file or folder to a new full path.
 *
 * Blocks. Inside a volume a folder moves too; between sd/ and flash/ only a
 * file does, copied and then deleted, and a failed copy leaves the original.
 * The folder above @p to must exist; a path already taken is refused.
 *
 * @param from "sd/..." or "flash/...".
 * @param to   The new full path.
 * @return true when moved; false otherwise, with kode_error() saying why.
 */
bool kode_file_move(const char *from, const char *to);

/* ---- IMU and magnetometer ---- */

/* Axes are the parts' own: QMI8658A for accel and gyro, QMC5883P for the field.
 * The QMI8658A's x points to the glass's left and its y to the glass's bottom;
 * the QMC5883P's x points to the glass's bottom and its y to the glass's right.
 * A failed read answers NAN and kode_error() says why. All four block: a read
 * takes its turn behind other tasks' reads, keeps trying for KODE_MOTION_BUSY_MS,
 * and its last try can take 600 ms more. */

#define KODE_MOTION_BUSY_MS 1000U  /**< How long a read keeps trying once its turn comes. */

/** @brief The IMU's seven readings. */
typedef struct {
    float accel_x;  /**< Acceleration on x, g.               */
    float accel_y;  /**< Acceleration on y, g.               */
    float accel_z;  /**< Acceleration on z, g.               */
    float gyro_x;   /**< Rotation about x, degrees a second. */
    float gyro_y;   /**< Rotation about y, degrees a second. */
    float gyro_z;   /**< Rotation about z, degrees a second. */
    float temp;     /**< Die temperature, degrees C.         */
} kode_imu_t;

/** @brief The magnetic field on the part's three axes. */
typedef struct {
    float x;  /**< Field on x, microtesla. */
    float y;  /**< Field on y, microtesla. */
    float z;  /**< Field on z, microtesla. */
} kode_mag_t;

#define KODE_IMU_ACCEL_X "accel_x"  /**< Acceleration on x, g.          */
#define KODE_IMU_ACCEL_Y "accel_y"  /**< Acceleration on y, g.          */
#define KODE_IMU_ACCEL_Z "accel_z"  /**< Acceleration on z, g.          */
#define KODE_IMU_GYRO_X  "gyro_x"   /**< Rotation about x, degrees/s.   */
#define KODE_IMU_GYRO_Y  "gyro_y"   /**< Rotation about y, degrees/s.   */
#define KODE_IMU_GYRO_Z  "gyro_z"   /**< Rotation about z, degrees/s.   */
#define KODE_IMU_TEMP    "temp"     /**< The IMU's temperature, deg C.  */

/**
 * @brief One IMU reading by name.
 * @param axis A KODE_IMU_ constant, or its word as text in any case: "accel_x",
 *             "accel_y", "accel_z", "gyro_x", "gyro_y", "gyro_z" or "temp".
 * @return The reading; NAN on a bad name, a failure or a refusal.
 */
float kode_imu_read_axis(const char *axis);

/**
 * @brief All seven IMU readings from one sample.
 * @return The readings; every field NAN on failure.
 */
kode_imu_t kode_imu_read(void);

#define KODE_MAG_X "x"  /**< The field on x, microtesla. */
#define KODE_MAG_Y "y"  /**< The field on y, microtesla. */
#define KODE_MAG_Z "z"  /**< The field on z, microtesla. */

/**
 * @brief One magnetometer axis by name.
 * @param axis KODE_MAG_X, KODE_MAG_Y or KODE_MAG_Z, or "x", "y" or "z" as text in any case.
 * @return The field, microtesla; NAN on a bad name, a failure or a refusal.
 */
float kode_mag_read_axis(const char *axis);

/**
 * @brief The three field axes from one reading.
 * @return The field; every field NAN on failure.
 */
kode_mag_t kode_mag_read(void);

/* ---- Compass ---- */

/* The part's own field and the board's are in every reading, so a raw one is
 * no compass. kode_mag_calibrate() measures the correction by having the Dot
 * turned in every direction and stores it, and kode_mag_read_axis() and
 * kode_mag_read() then answer the corrected field. The correction is
 * AO_Imu's `mag_cal` setting, so `config` shows and clears it. The heading
 * follows the Dot's top; hold the Dot roughly flat for the best one, though
 * its tilt is corrected with the accelerometer. All four block, and the
 * first three wait as the reads above do; kode_mag_calibrate() is in the
 * kode_screen component, as it needs the glass. */

#define KODE_MAG_CALIBRATE_MS  60000U  /**< The longest kode_mag_calibrate() asks the user to turn the Dot. */

/**
 * @brief The direction the Dot's top points, from the field and the accelerometer.
 * @return Degrees clockwise from north, 0 up to 360; NAN with kode_error() saying why:
 *         "call kode_mag_calibrate() first" without a calibration;
 *         "the Dot is moving too much to tell which way is up" when it is shaken;
 *         "the field is too weak to give a heading" near no horizontal field.
 */
float kode_mag_heading(void);

/**
 * @brief Whether a magnetometer calibration is stored.
 * @return true when one is; false when not, or when the answer failed
 *         (kode_error() says so).
 */
bool kode_mag_is_calibrated(void);

/**
 * @brief Forget the stored calibration; the field reads raw again.
 * @return true when none is stored any more; false with kode_error() saying why.
 */
bool kode_mag_clear_calibration(void);

/**
 * @brief Guide the user to calibrate the compass, and store the result.
 *
 * Takes the glass: a sheet asks the user to turn the Dot in every direction
 * and shows how far along they are; the number never falls, and is 100 only once
 * the compass is ready. Blocks until the readings cover every direction and lie
 * on one sphere, or KODE_MAG_CALIBRATE_MS have passed; metal or a computer near
 * the Dot bends the field off that sphere: the sheet then asks to keep turning
 * away from them, and the sweep may run out of time. The Dot keeps turning until
 * the sheet says how it went: a second and a half when the compass is ready,
 * three seconds and what to do differently when it is not. Then the app's screen
 * is back: its widgets and canvases are the app's throughout, hidden while the
 * sheet is up. One calibration runs at a time; if two
 * overlap, the last one stored wins. Needs the kode_screen component, and is
 * not available in the kodeOS image.
 *
 * @return true when the calibration is stored; false with kode_error()
 *         saying why, such as "not enough directions were covered" or
 *         "the readings did not form a sphere: turn the Dot in every
 *         direction, away from metal and computers".
 */
bool kode_mag_calibrate(void);

/* ---- Vibration ---- */

/* One motor, one thing at a time: a call whose motor is in use waits up to
 * KODE_HAPTIC_WAIT_MS, but a hold on the motor, whoever started it, fails a
 * play at once. A hold has no time limit and any reset stops the motor.
 * The stored `haptic` setting scales every strength below. kode_haptic_vibrate() and
 * kode_haptic_play() block; kode_haptic_add_profile() never waits for the motor. */

#define KODE_HAPTIC_PROFILES_MAX 8U     /**< Profiles an app can add.                          */
#define KODE_HAPTIC_PATTERN_MAX  16U    /**< Segments in one vibration.                        */
#define KODE_HAPTIC_NAME_MAX     16U    /**< Bytes of a profile name, NUL included.            */
#define KODE_HAPTIC_WAIT_MS      5000U  /**< How long a call waits for a playing profile.      */

/**
 * @brief Vibrate until kode_haptic_vibrate(false).
 * @param on true to start at the strongest the motor allows, false to stop whatever the app plays.
 * @return true when done (already on counts); false if the motor stayed busy
 *         or the call could not start, with kode_error() saying why.
 */
bool kode_haptic_vibrate(bool on);

#define KODE_HAPTIC_CLICK   "click"    /**< One short pulse.                   */
#define KODE_HAPTIC_TICK    "tick"     /**< The lightest pulse.                */
#define KODE_HAPTIC_DOUBLE  "double"   /**< Two pulses.                        */
#define KODE_HAPTIC_SUCCESS "success"  /**< A short pulse, then a longer one.  */
#define KODE_HAPTIC_WARNING "warning"  /**< Three pulses.                      */
#define KODE_HAPTIC_ERROR   "error"    /**< Two short pulses, then a long one. */

/**
 * @brief Play a named vibration: "click", "tick", "double", "success", "warning", "error" or an added one.
 *
 * Returns once the vibration is started, not when it ends.
 *
 * @param profile A KODE_HAPTIC_ constant, or the name as text in any case.
 * @return true when started; false for an unknown name, while kode_haptic_vibrate(true)
 *         holds the motor, or if the motor stayed busy.
 */
bool kode_haptic_play(const char *profile);

/**
 * @brief Add or replace a vibration of the app's own.
 * @param name        1 to KODE_HAPTIC_NAME_MAX - 1 bytes; not a built-in name; any case.
 * @param pattern_ms  Segment lengths in ms, on first, each above 0; copied.
 * @param n           1 to KODE_HAPTIC_PATTERN_MAX segments.
 * @param intensity   0 to 100, spread over the motor's whole range.
 * @return true when stored; false with kode_error() saying why, or when
 *         KODE_HAPTIC_PROFILES_MAX are taken.
 */
bool kode_haptic_add_profile(const char *name, const uint16_t *pattern_ms, uint32_t n, uint8_t intensity);

/* ---- Audio ---- */

/* 48 kHz, 16-bit, mono WAV or samples only; a stream may also be written as
 * left-right pairs. Audio calls take turns, and a play or a recording to a file
 * or a buffer keeps its turn to the end. A call waits for a play's turn until it
 * is over; for a recording's, which can be hours, up to KODE_AUDIO_BUSY_MS, and
 * then it fails with "audio is busy: a recording is running". A call that finds
 * the speaker or microphone held by something else waits as long, then fails
 * with "audio is busy"; a background recording waits the same, then ends with
 * no frames. kode_audio_set(), kode_audio_get(), kode_audio_play_stop(),
 * kode_audio_is_playing(), kode_audio_record_status(), kode_audio_record_stop(),
 * kode_audio_stream_write(), kode_audio_mic_read() and kode_audio_mic_close()
 * take no turn. A setting lasts this boot. A sound is refused while a recording
 * runs, and a recording while a sound plays in the background. The stream
 * (kode_audio_stream_open()) is opened and closed apart from its writes, the
 * microphone (kode_audio_mic_open()) apart from its reads, and while one of them
 * is open every other sound and recording is refused at once.
 *
 * A write to the internal flash stops the codec while it lasts: a file written
 * on "flash/..." while something records takes sound from it, and nothing says
 * so. The card's writes take none. */

#define KODE_AUDIO_BUSY_MS       5000U   /**< How long a call waits for the audio path.  */
#define KODE_AUDIO_TONE_MAX_MS   65535U  /**< The longest tone, ms.                      */
#define KODE_AUDIO_TONE_HZ_MIN   400U    /**< The lowest tone, Hz.                       */
#define KODE_AUDIO_TONE_HZ_MAX   3400U   /**< The highest tone, Hz.                      */
#define KODE_AUDIO_RECORD_MAX_MS 7200000U /**< The longest recording, ms: two hours.      */
#define KODE_AUDIO_STREAM_IDLE_MS 10000U /**< A stream left this long without a write is closed. */
#define KODE_AUDIO_MIC_LATE_MS   5000U   /**< A microphone read this late ends its recording. */

/** @brief What a recording in the background has done. */
typedef struct {
    bool     recording;  /**< It still records.                                        */
    uint32_t ms;         /**< While it records: time since it started, at most the length asked.
                          *   Once it ended: the length recorded.                      */
    uint32_t frames;     /**< Frames recorded; 0 while it records.                     */
} kode_audio_record_status_t;

/**
 * @brief Play a WAV file and wait until it has been heard.
 *
 * Blocks. A file of another rate, width or channel count fails and says which;
 * a .mp3 fails too.
 *
 * @param path "sd/..." or "flash/...", a 48 kHz mono 16-bit WAV.
 * @return true when it played to its end or kode_audio_play_stop() ended it; false with kode_error() saying why.
 */
bool kode_audio_play(const char *path);

/**
 * @brief Play a WAV file in the background; a sound already playing there is stopped first.
 *
 * Returns once the sound has started. The file is checked before it starts,
 * so a bad one fails here. A sound that fails after it started ends, a warning
 * is logged, and kode_audio_is_playing() turns false.
 *
 * @param path As for kode_audio_play().
 * @return true when it started; false with kode_error() saying why.
 */
bool kode_audio_play_start(const char *path);

/**
 * @brief Whether a sound started by kode_audio_play_start() is still playing.
 * @return true while it plays; false once it ended or was stopped.
 */
bool kode_audio_is_playing(void);

/**
 * @brief Stop the sound started by kode_audio_play_start(), or a play or tone another task waits for.
 *
 * Takes no turn, so it works while another task's call blocks.
 *
 * @return true when nothing plays any more; false if it did not stop in time.
 */
bool kode_audio_play_stop(void);

/**
 * @brief Play samples from memory and wait until they have been heard.
 *
 * Blocks. Waits its turn for the speaker like kode_audio_play(). Refused at
 * once while a sound plays in the background or a recording runs.
 *
 * @param samples 48 kHz mono 16-bit samples; read in place until the call returns.
 * @param count   How many, above 0.
 * @return true when they were heard or kode_audio_play_stop() ended them; false with kode_error() saying why.
 */
bool kode_audio_play_samples(const int16_t *samples, uint32_t count);

/**
 * @brief Open the speaker for sound written a piece at a time.
 *
 * Blocks until the speaker plays. Waits its turn for it like
 * kode_audio_play(); refused at once while a sound plays in the background, a
 * recording runs or the stream is open already. The app has one stream. While
 * it is open the speaker is its alone: every other sound and recording is
 * refused at once with "audio is busy: a stream is open". Left
 * KODE_AUDIO_STREAM_IDLE_MS without a write that put frames in, counted from
 * the open while there has been none, the stream is closed for the app: the
 * next write says so, and the other calls have the speaker again.
 *
 * @param channels 1 for mono samples, 2 for left-right pairs, played as their mean.
 * @return true when the stream is open; false with kode_error() saying why.
 */
bool kode_audio_stream_open(uint8_t channels);

/**
 * @brief Write frames to the stream kode_audio_stream_open() opened.
 *
 * Blocks only while the stream is full, @p ms at most; it holds
 * 200 ms of sound. Takes no turn, so the settings and the other calls are not
 * kept waiting behind a writer. One task writes at a time. Like every call of
 * this layer it is for tasks, never for an Active Object.
 *
 * @param frames 48 kHz 16-bit frames of the kind the stream was opened with; read in place until the call returns.
 * @param count  How many frames, above 0: samples for mono, pairs for two channels.
 * @param ms     The longest to wait for room in all; 0 takes what fits and returns.
 * @param taken  Out, may be NULL: the frames that went in, also on failure.
 * @return true when all @p count went in. false with kode_error() saying why:
 *         the stream is full (@p taken says how far it got, and the stream
 *         stays open), no stream is open, or it was closed for silence. A
 *         write in the instant the stream closes for silence may still be
 *         true, its frames unheard; the next write says so.
 */
bool kode_audio_stream_write(const int16_t *frames, uint32_t count, uint32_t ms, uint32_t *taken);

/**
 * @brief Close the stream and wait until what it held has been heard.
 *
 * Blocks. A task that never calls it loses the stream after
 * KODE_AUDIO_STREAM_IDLE_MS without a write.
 *
 * @return true when the speaker is free again; false with kode_error() saying
 *         why, "no stream is open" when it was closed for silence included.
 */
bool kode_audio_stream_close(void);

/**
 * @brief Play a tone and wait until it has been heard.
 *
 * Blocks. Waits its turn for the speaker like kode_audio_play(), so tones in
 * a loop each play in full. Refused at once while a sound plays in the
 * background or a recording runs.
 *
 * @param hz KODE_AUDIO_TONE_HZ_MIN to KODE_AUDIO_TONE_HZ_MAX; the tone plays at this frequency.
 * @param ms 1 to KODE_AUDIO_TONE_MAX_MS.
 * @return true when it was heard or kode_audio_play_stop() ended it; false with kode_error() saying why.
 */
bool kode_audio_tone(uint16_t hz, uint32_t ms);

#define KODE_AUDIO_VOLUME   "volume"    /**< The speaker's volume, 0 to 100.            */
#define KODE_AUDIO_MIC_GAIN "mic_gain"  /**< The microphone's gain, 0 to 42 dB by 6.    */
#define KODE_AUDIO_MUTE     "mute"      /**< The speaker muted, 0 or 1.                 */

/**
 * @brief Change an audio setting for this boot.
 * @param setting KODE_AUDIO_VOLUME "volume" (0 to 100), KODE_AUDIO_MIC_GAIN
 *                "mic_gain" (0 to 42 dB, in steps of 6) or KODE_AUDIO_MUTE "mute"
 *                (0 or 1); the words as text in any case work the same.
 * @param value   The new value.
 * @return true when sent; false for an unknown name, a value out of range, or no
 *         room for the request (no event block free), with kode_error() saying which.
 */
bool kode_audio_set(const char *setting, uint32_t value);

/**
 * @brief Read an audio setting. Blocks briefly.
 * @param setting As for kode_audio_set().
 * @return The value; 0 on failure, so read kode_error() to tell it from a real 0.
 */
uint32_t kode_audio_get(const char *setting);

/**
 * @brief Record the microphone into a WAV file and wait until it is written.
 *
 * Blocks. Refused while a recording or a sound runs in the background.
 * kode_audio_record_stop() from another task ends it early, and the file holds
 * what was recorded.
 *
 * To the card it is written as it is recorded, a piece of 1.4 seconds at a
 * time, and the file is a whole WAV after each one. To the flash it is recorded
 * in PSRAM, 96 KB a second, and written at the end. A file of that name is
 * replaced at the first write, so a microphone that cannot be opened leaves it.
 * A failure after that, such as a card that is full, keeps what the file holds,
 * and kode_error() says how much of the time it is. So does the writing falling
 * KODE_AUDIO_MIC_LATE_MS behind the sound: a slow card, or another task's file
 * call that takes that long. Until the call returns another task may read the
 * file, and must not write, move or remove it.
 *
 * @param path "sd/..." or "flash/...", whose folder exists.
 * @param ms   1 to KODE_AUDIO_RECORD_MAX_MS.
 * @return true when the file holds the recording, one ended early included;
 *         false with kode_error() saying why.
 */
bool kode_audio_record_file(const char *path, uint32_t ms);

/**
 * @brief Record the microphone into a buffer of the caller's own and wait until it is full or the time is up.
 *
 * Blocks. Waits its turn for the microphone like kode_audio_record_file():
 * a microphone another task holds fails with "audio is busy" after
 * KODE_AUDIO_BUSY_MS. Refused while a recording or a sound runs in the
 * background. Like every call of this layer it is for tasks, never for an
 * Active Object.
 *
 * The frames are 48 kHz mono 16-bit samples. The recording lasts @p ms or
 * until @p cap frames are in, whichever is first, so a buffer smaller than the
 * time asked ends it early. kode_audio_record_stop() from another task ends it
 * too: it is true, and @p frames says how many are in. Frames past @p frames
 * are not written.
 *
 * @param buf    Where the frames go; what it holds after a failure is unspecified.
 * @param cap    Its room, in frames, above 0.
 * @param ms     1 to KODE_AUDIO_RECORD_MAX_MS: how long to record.
 * @param frames Out, may be NULL: the frames written; 0 on failure.
 * @return true when the recording arrived; false with kode_error() saying why.
 */
bool kode_audio_record_samples(int16_t *buf, uint32_t cap, uint32_t ms, uint32_t *frames);

/**
 * @brief Record the microphone into memory in the background; the previous recording is dropped.
 *
 * Returns once the recording has started. It takes the PSRAM for all of
 * @p max_ms, 96 KB a second, and fails if there is not that much. A recording
 * that fails later keeps the frames it has, down to none, and a warning is
 * logged.
 *
 * @param max_ms 1 to KODE_AUDIO_RECORD_MAX_MS: the longest it records.
 * @return true when it started; false with kode_error() saying why.
 */
bool kode_audio_record_start(uint32_t max_ms);

/**
 * @brief What the recording started by kode_audio_record_start() has done.
 * @return The status; all zero before the first recording.
 */
kode_audio_record_status_t kode_audio_record_status(void);

/**
 * @brief End the recording early and keep what it has, also one of
 *        kode_audio_record_file() or kode_audio_record_samples() another task waits for.
 *
 * Takes no turn, so it works while another task's call blocks. It returns once
 * the microphone is closed: what it held is still being read and written then,
 * and the file is whole when the call that records it returns.
 *
 * @return true when no recording runs any more; false when none was ever
 *         started, the last kode_audio_record_start() failed and none has
 *         begun since, or it did not end in time, with kode_error() saying why.
 */
bool kode_audio_record_stop(void);

/**
 * @brief Write the recording to a WAV file.
 *
 * Blocks. The recording stays in PSRAM until the next kode_audio_record_start(),
 * so it can be saved again. The file is written as kode_file_write_bytes()
 * writes one, and a failure leaves what kode_file_write()'s leaves.
 *
 * @param path As for kode_audio_record_file(), at most KODE_FILE_WRITE_PATH_MAX bytes.
 * @return true when the file is written; false with kode_error() saying why.
 */
bool kode_audio_record_save(const char *path);

/**
 * @brief Open the microphone for sound read a piece at a time.
 *
 * Blocks until the microphone records. Waits its turn for it like
 * kode_audio_record_file(); refused at once while a sound plays or a recording
 * runs in the background, the stream is open or the microphone is open
 * already. The app has one. It records with no limit of time until it is
 * closed, and while it does every other sound and recording is refused at once
 * with "audio is busy: the microphone is open". What is read has no holes but
 * those of a write to the internal flash: a task that falls
 * KODE_AUDIO_MIC_LATE_MS behind ends the recording, what it held until then is
 * still read unless another recording opens, and the read after it says so.
 * The other calls have the codec again from that end.
 *
 * @return true when the microphone records; false with kode_error() saying why.
 */
bool kode_audio_mic_open(void);

/**
 * @brief Read frames from the microphone kode_audio_mic_open() opened.
 *
 * Blocks until @p count have arrived, @p ms at most. Takes no turn, so the
 * settings and the other calls are not kept waiting behind a reader. One task
 * reads at a time. Like every call of this layer it is for tasks, never for an
 * Active Object.
 *
 * @param frames Where the 48 kHz mono 16-bit frames go: room for @p count.
 * @param count  How many, above 0.
 * @param ms     The longest to wait for them; 0 takes what there is and returns.
 * @param got    Out, may be NULL: the frames that arrived, also on failure.
 * @return true when all @p count arrived. false with kode_error() saying why:
 *         fewer have arrived (@p got says how many, and the microphone stays
 *         open), it is not open, or its recording ended because nobody read
 *         it, the microphone failed, something else ended it or another
 *         recording opened before the rest of it was read.
 */
bool kode_audio_mic_read(int16_t *frames, uint32_t count, uint32_t ms, uint32_t *got);

/**
 * @brief Close the microphone.
 *
 * Blocks, and takes no turn. What was not read is lost.
 *
 * @return true when the codec is free again, its recording ended before
 *         included; false with kode_error() saying why.
 */
bool kode_audio_mic_close(void);

/* ---- Wi-Fi ---- */

/* The calls block, one task at a time. Joins and drops are also events. */

#define KODE_WIFI_CONNECT_MS 30000U  /**< How long kode_wifi_connect() waits for an address. */
#define KODE_WIFI_LEAVE_MS   5000U   /**< How long kode_wifi_disconnect() waits. */

/**
 * @brief Join a network and wait until the board has an address.
 *
 * Returns at once when the board already has an address on that network.
 * A network that joined is remembered. With no name, it fails at once when the
 * radio has read that it remembers no network and no join is under way; until
 * the radio has read its list (its link just coming up), or while a join runs,
 * it waits as any join does.
 *
 * @param ssid     The network's name, 1 to 32 bytes, case matters; NULL for a
 *                 network the board remembers.
 * @param password Its password, up to 64 bytes; NULL or "" for none.
 * @return true when the board has an address; false with kode_error() saying why.
 */
bool kode_wifi_connect(const char *ssid, const char *password);

/**
 * @brief Whether the board has an address on a network now. Never waits.
 * @return true when it has.
 */
bool kode_wifi_is_connected(void);

/**
 * @brief Leave the network; its password stays remembered.
 *
 * A join under way, the board's own search for a remembered network and its
 * retries end too, and the board joins nothing by itself until a
 * kode_wifi_connect() or Settings asks. Returns at once when the board is off
 * already and nothing has asked for a network since the last leave.
 *
 * @return true when the board has no address and nothing is about to give it
 *         one; false with kode_error() saying why, after KODE_WIFI_LEAVE_MS at
 *         most: a leave the radio has not made by then is still made.
 */
bool kode_wifi_disconnect(void);

#define KODE_WIFI_SCAN_MS  110000U  /**< How long kode_wifi_scan() waits for the sweep: its 90 s ceiling, a step's 12 s and room. */
#define KODE_WIFI_SSID_MAX 33U      /**< Bytes of a network's name, NUL included. */
#define KODE_WIFI_SCAN_MAX 24U      /**< The most networks one scan returns: the strongest access points, hidden ones included. */

/** @brief One network kode_wifi_scan() found. */
typedef struct {
    char    ssid[KODE_WIFI_SSID_MAX];  /**< Its name; "" for a hidden one. */
    int8_t  rssi;                      /**< Strength, dBm.                 */
    uint8_t channel;                   /**< Its channel.                   */
    bool    open;                      /**< No password.                   */
} kode_wifi_network_t;

/**
 * @brief Scan the air for networks, both bands, and wait for the sweep.
 *
 * Brings the radio's link up first when it is down, and switches Wi-Fi on for
 * nobody; the call can wait for that bring-up plus one sweep. The newest Wi-Fi
 * request wins: this scan ends the Wi-Fi scan that is in flight (another
 * app's, the console's `wifi_scan`) and runs in its place, and a newer one -
 * another Wi-Fi scan, kode_wifi_connect(), Wi-Fi switched - ends this one: it
 * fails and kode_error() says a newer request ended it early. Do not scan
 * again at once then: whoever ended it has the radio, and two callers that
 * each scan again the moment they are ended never let a sweep finish. Scan
 * again after a pause, or when the app next needs the list. While the radio
 * listens for Bluetooth devices, runs the boot's own search for a known
 * network, a self-test or an install, or sleeps between wakes for the board's
 * rest, it fails at once and kode_error() says the radio is busy; ask again
 * later. A join in flight is waited for. One
 * task at a time.
 *
 * @param out Where the networks go, the strongest first.
 * @param cap How many @p out holds. A sweep keeps at most KODE_WIFI_SCAN_MAX,
 *            the strongest access points, hidden ones included: a network
 *            on several access points takes several. The strongest @p cap of
 *            those are written.
 * @return How many were written, 0 when the air is empty; -1 with
 *         kode_error() saying why.
 */
int kode_wifi_scan(kode_wifi_network_t *out, size_t cap);

/* ---- Bluetooth ---- */

/* The board stays on the air for the console as it always is; an app adds a
 * name and maker data to what a phone sees when it looks, and listens for the
 * devices nearby. Bluetooth on and off is the user's, in Settings: an app
 * never switches it, and while it is off every call here fails with
 * kode_error() saying so. */

#define KODE_BLE_NAME_MAX     30U     /**< Bytes of a name, NUL included.                       */
#define KODE_BLE_ADDR_MAX     18U     /**< Bytes of an address as text, NUL included.           */
#define KODE_BLE_SCAN_RSP_MAX 31U     /**< Bytes the name and the data share, two of them a
                                       *   length and a type per part.                          */
#define KODE_BLE_DATA_MIN     2U      /**< The least maker data: its company id.                */
#define KODE_BLE_SCAN_MS_MIN  500U    /**< The shortest listen, ms.                             */
#define KODE_BLE_SCAN_MS_MAX  30000U  /**< The longest listen, ms.                              */
#define KODE_BLE_SCAN_MAX     24U     /**< The most devices one listen returns: the first heard. */

/**
 * @brief Name the board for the phones that look: the name in the scan response.
 *
 * Not stored: every boot starts from the board's serial. The console's own
 * service stays in the advert whatever the name. The device's GAP name (the
 * Device Name characteristic, 0x2A00) takes the same name, so a phone that
 * has connected shows it too.
 *
 * @param name Up to KODE_BLE_NAME_MAX - 1 bytes; NULL or "" for the serial.
 * @return true when the radio has the name; false with kode_error() saying why:
 *         Bluetooth off in Settings, or a name that does not fit beside the data
 *         (KODE_BLE_SCAN_RSP_MAX bytes for both).
 */
bool kode_ble_set_name(const char *name);

/**
 * @brief Maker data for the phones that look, beside the name.
 *
 * Not stored. The data starts with the company id, two bytes little-endian, as
 * Bluetooth defines it: the call adds none.
 *
 * @param data The bytes; NULL when @p len is 0.
 * @param len  0 for none, or KODE_BLE_DATA_MIN up to what fits beside the name.
 * @return true when the radio has the data; false with kode_error() saying why.
 */
bool kode_ble_set_manufacturer_data(const uint8_t *data, size_t len);

/** @brief One device kode_ble_scan() heard. */
typedef struct {
    char   name[KODE_BLE_NAME_MAX];     /**< Its name, cut to fit; "" when it gave none. */
    char   address[KODE_BLE_ADDR_MAX];  /**< "c0:00:00:00:00:01".                        */
    int8_t rssi;                        /**< Strength, dBm.                              */
} kode_ble_device_t;

/**
 * @brief Listen for Bluetooth devices for @p ms and wait for the end.
 *
 * Brings the radio's link up first when it is down. As kode_wifi_scan() does
 * for Wi-Fi, it ends the Bluetooth listen that is in flight and runs in its
 * place, and a newer Bluetooth request ends it the same way: it fails, and
 * the caller does not listen again at once. While the radio sweeps for Wi-Fi
 * networks, runs its own search for a known network, a self-test or an
 * install, or sleeps between wakes for the board's rest, it fails at once and
 * kode_error() says the radio is busy. That
 * search runs each time the link comes up with Wi-Fi on, so the first listen
 * on a link that was down nearly always fails busy; ask again once the search
 * is over. One task at a time.
 *
 * @param out Where the devices go, the strongest first.
 * @param cap How many @p out holds. A listen keeps at most KODE_BLE_SCAN_MAX
 *            devices, the first heard, each at the strongest it was heard; a
 *            device heard after those is left out. The strongest @p cap of
 *            those are written.
 * @param ms  How long to listen, KODE_BLE_SCAN_MS_MIN to KODE_BLE_SCAN_MS_MAX.
 * @return How many were written, 0 when nothing was heard; -1 with kode_error()
 *         saying why.
 */
int kode_ble_scan(kode_ble_device_t *out, size_t cap, uint32_t ms);

/* One GATT service of the app's own, beside the console's, declared at file
 * scope in the file that holds app_main() (or in one the app otherwise
 * links):
 *
 *     static const kode_ble_characteristic_t s_chars[] = {
 *         { "temp", "6e400002-b5a3-f393-e0a9-e50e24dcca9e", KODE_BLE_READ | KODE_BLE_NOTIFY },
 *         { "cmd",  "6e400003-b5a3-f393-e0a9-e50e24dcca9e", KODE_BLE_WRITE },
 *     };
 *     KODE_BLE_SERVICE("6e400001-b5a3-f393-e0a9-e50e24dcca9e", s_chars);
 *
 * The radio finds it when its Bluetooth starts; an app without it pays
 * nothing. Security is the console's, whatever the firmware makes it: with
 * console pairing and the passkey on, the default, every characteristic
 * needs an encrypted, authenticated, bonded link, so only a phone bonded in
 * kodeOS with the code on the glass reads, writes or subscribes; with pairing
 * but no passkey (Just Works) the link is encrypted and bonded, not
 * authenticated; with console pairing off the service is as open as the
 * console. A table the radio cannot serve (a UUID that is not 128 bits as
 * 8-4-4-4-12 hex, no characteristics or more than KODE_BLE_CHARACTERISTICS_MAX, a name
 * missing, too long or used twice, no property) is left out with one log
 * line, and
 * kode_ble_set_value() and kode_ble_notify() fail saying why. A write arrives
 * as ble_written, and a central that connects or leaves as ble_connected and
 * ble_disconnected (see the events). Throughput is not promised: the
 * notifications share the link with the console.
 *
 * The service needs CONFIG_KODEOS_BLE_CONSOLE=y, whose pairing it uses.
 * CONFIG_KODE_BLE_APP_VALUE_MAX sets the longest value (244 by default, up to
 * 512). A read or a write carries a whole value; a notification carries at
 * most 448 bytes, and a longer one is dropped while the value stays for a
 * read. CONFIG_KODE_BLE_ADVERTISE_APP_SERVICE puts the service's UUID in
 * the advert instead of the console's, for the phone apps that scan with a
 * filter on it. KODE_BLE_BATTERY_SERVICE() adds the standard Battery service.
 *
 * A KODE_BLE_QUEUED characteristic gives each read the next value instead of
 * the same one, for a phone that drains it by reading until a read comes
 * back empty:
 *
 *     { "from_radio", "2c55e69e-4993-11ed-b878-0242ac120002", KODE_BLE_QUEUED },
 *
 * kode_ble_queue_push() puts values behind the others, each read takes the
 * oldest, and ble_taken says how many are left, so the app refills without
 * looking. A value longer than one read is read in parts and taken with its
 * last part. A phone that connects or leaves empties the queue. */

#define KODE_BLE_CHARACTERISTICS_MAX      4U     /**< Characteristics one service may have.            */
#ifdef CONFIG_KODE_BLE_APP_VALUE_MAX
#define KODE_BLE_VALUE_MAX      ((uint32_t)CONFIG_KODE_BLE_APP_VALUE_MAX) /**< Bytes of a value: CONFIG_KODE_BLE_APP_VALUE_MAX, 244 by default. */
#else
#define KODE_BLE_VALUE_MAX      244U   /**< Bytes of a value, with Bluetooth left out: one notification at an MTU of 247. */
#endif
#define KODE_BLE_CHARACTERISTIC_NAME_MAX  16U    /**< Bytes of a characteristic's name, NUL included.  */
#define KODE_BLE_READ           0x01U  /**< A phone may read the value.                      */
#define KODE_BLE_WRITE          0x02U  /**< A phone may write it: ble_written.               */
#define KODE_BLE_NOTIFY         0x04U  /**< A phone may subscribe: kode_ble_notify().        */
#define KODE_BLE_QUEUED         0x08U  /**< Reads take the values kode_ble_queue_push() queued,
                                        *   oldest first; a read with none left gets 0 bytes.
                                        *   A phone may read it.                              */
#define KODE_BLE_QUEUE_SLOTS    8U     /**< Values one queued characteristic holds.          */

/** @brief One characteristic of the app's service. */
typedef struct {
    const char *name;   /**< 1 to KODE_BLE_CHARACTERISTIC_NAME_MAX - 1 bytes, unique in the service.  */
    const char *uuid;   /**< 128 bits as text, "6e400002-b5a3-f393-e0a9-e50e24dcca9e".       */
    uint8_t     props;  /**< KODE_BLE_READ, _WRITE, _NOTIFY and _QUEUED, at least one. */
} kode_ble_characteristic_t;

/** @brief The app's service: what KODE_BLE_SERVICE() defines. */
typedef struct {
    const char            *uuid;   /**< 128 bits as text, as a characteristic's. */
    const kode_ble_characteristic_t *chars;  /**< Its characteristics, in table order.     */
    size_t                 count;  /**< How many; 1 to KODE_BLE_CHARACTERISTICS_MAX.        */
} kode_ble_service_t;

/* The constant's linkage: C's, in C++ too, which the radio's reference has. */
#ifdef __cplusplus
#define KODE_BLE_LINKAGE_ extern "C"   /**< The constant's linkage in C++. */
#else
/* cppcheck-suppress misra-c2012-2.5 ; an app expands it, through KODE_BLE_SERVICE() */
#define KODE_BLE_LINKAGE_ extern       /**< The constant's linkage in C.   */
#endif

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that declare a service, never used inside the SDK */
/**
 * @brief Declare the app's service: @p uuid_ and the array @p chars_ of
 *        kode_ble_characteristic_t, at file scope, followed by a semicolon.
 *
 * Defines the constant kode_ble_app_service, the one name the radio looks
 * for; a second service in the same app is a link error.
 */
#define KODE_BLE_SERVICE(uuid_, chars_) \
    KODE_BLE_LINKAGE_ const kode_ble_service_t kode_ble_app_service; \
    const kode_ble_service_t kode_ble_app_service = { \
        (uuid_), (chars_), sizeof(chars_) / sizeof((chars_)[0]) }

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that declare a service, never used inside the SDK */
/**
 * @brief Declare one of several services the app may serve: the constant
 *        @p name_, with @p uuid_ and the array @p chars_ of
 *        kode_ble_characteristic_t, at file scope, followed by a semicolon.
 *
 * Nobody serves it until kode_ble_service_select() names it.
 */
/* cppcheck-suppress misra-c2012-20.7 ; name_ is the name of the object declared, which no parenthesis can wrap */
#define KODE_BLE_SERVICE_NAMED(name_, uuid_, chars_) \
    const kode_ble_service_t name_ = { \
        (uuid_), (chars_), sizeof(chars_) / sizeof((chars_)[0]) }

/**
 * @brief Choose the service the app serves, in place of KODE_BLE_SERVICE()'s, or none.
 *
 * The radio reads the choice once, when it registers its table at
 * Bluetooth's first start in the boot, so make the call at the app's start,
 * before that. Not stored: the app keeps its own choice and makes this call
 * at each start. The names kode_ble_set_value(), kode_ble_notify() and
 * kode_ble_queue_push() take are the characteristics of the service chosen.
 * Bluetooth off in Settings is not an error: the choice is kept for when it
 * comes on.
 *
 * @param service A constant KODE_BLE_SERVICE_NAMED() declared, which must
 *                outlive the app; NULL to serve no service of the app's.
 * @return true when the choice is kept; false with kode_error() saying why:
 *         the table is registered already, and nothing changes until the
 *         next boot.
 */
bool kode_ble_service_select(const kode_ble_service_t *service);

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that serve the battery, never used inside the SDK */
/**
 * @brief Serve the standard Battery service, at file scope, followed by a semicolon.
 *
 * The Bluetooth SIG's Battery (0x180F) with Battery Level (0x2A19): the
 * charge AO_Power reads, in percent, which a phone reads or subscribes to
 * and shows. Beside the app's own service, behind the same security. Defines
 * the constant kode_ble_battery_service, the name the radio looks for.
 */
#define KODE_BLE_BATTERY_SERVICE() \
    KODE_BLE_LINKAGE_ const uint8_t kode_ble_battery_service; \
    const uint8_t kode_ble_battery_service = 1U

/**
 * @brief Set what a phone that reads characteristic @p chr gets. Nothing is sent.
 *
 * Works before Bluetooth has started: the value waits for the first read.
 * Waits for the radio to take it: a step of the radio's, and a second at
 * most with its queue full or other tasks' values ahead of this one.
 *
 * @param chr  The characteristic's name.
 * @param data The value; NULL when @p len is 0.
 * @param len  0 to KODE_BLE_VALUE_MAX bytes.
 * @return true when it is set; false with kode_error() saying why: Bluetooth
 *         off in Settings, the service left out or not declared, no
 *         characteristic of that name, a value too long, or the radio not
 *         taking it in time.
 */
bool kode_ble_set_value(const char *chr, const void *data, size_t len);

/**
 * @brief Set characteristic @p chr's value and notify the phone subscribed to it.
 *
 * With nobody subscribed the value is set, nothing is sent, and the call
 * answers true. A notification longer than the link takes in one packet is
 * not sent; the value stays for a read. Waits for the radio's answer, as
 * kode_ble_set_value() does.
 *
 * @param chr  The characteristic's name; it has KODE_BLE_NOTIFY.
 * @param data The bytes; NULL when @p len is 0.
 * @param len  0 to KODE_BLE_VALUE_MAX bytes.
 * @return true when it is set and, with a phone subscribed, queued; false
 *         with kode_error() saying why: as kode_ble_set_value(), a
 *         characteristic without KODE_BLE_NOTIFY, or the notifications
 *         waiting for the link already filling their ring (the value is set;
 *         try again), or the radio not taking it in time.
 */
bool kode_ble_notify(const char *chr, const void *data, size_t len);

/**
 * @brief Queue one value for the reads of characteristic @p chr, behind the others.
 *
 * Each read a phone makes takes the oldest value queued, and ble_taken says
 * how many are left. Waits for the radio to take it, as kode_ble_set_value()
 * does.
 *
 * @param chr  The characteristic's name; it has KODE_BLE_QUEUED.
 * @param data The value.
 * @param len  1 to KODE_BLE_VALUE_MAX bytes.
 * @return true when it is queued; false with kode_error() saying why: as
 *         kode_ble_set_value(), a characteristic without KODE_BLE_QUEUED, no
 *         bytes, or the queue full (KODE_BLE_QUEUE_SLOTS values).
 */
bool kode_ble_queue_push(const char *chr, const void *data, size_t len);

/**
 * @brief How many more values characteristic @p chr's queue takes now.
 *
 * Does not wait: a read the phone makes may change it the next moment.
 *
 * @param chr The characteristic's name; it has KODE_BLE_QUEUED.
 * @return 0 to KODE_BLE_QUEUE_SLOTS; 0 with kode_error() saying why when it
 *         cannot be told: Bluetooth off in Settings, the service left out or
 *         not declared, no characteristic of that name, or one without
 *         KODE_BLE_QUEUED.
 */
size_t kode_ble_queue_room(const char *chr);

/**
 * @brief Empty characteristic @p chr's queue. Waits for the radio, as kode_ble_set_value() does.
 * @param chr The characteristic's name; it has KODE_BLE_QUEUED.
 * @return true when it is empty; false with kode_error() saying why: as
 *         kode_ble_queue_room(), or the radio not taking it in time.
 */
bool kode_ble_queue_clear(const char *chr);

/* The board as a Bluetooth mouse and keyboard, which a computer or a phone
 * pairs with from its own Bluetooth settings, with nothing to install:
 *
 *     kode_ble_hid_select(KODE_BLE_HID_MOUSE);       // at the app's start
 *     ...
 *     if ( kode_ble_hid_ready() )
 *     {
 *         kode_ble_hid_mouse(0, dx, dy, 0);
 *     }
 *
 * Nothing of it exists until the app asks: kode_ble_hid_select() adds the
 * HID service, with the SDK's own report map, the battery and the device's
 * information to what the radio serves, and from then on the board
 * advertises as a mouse or a keyboard. The board takes one link: while a
 * computer uses it, neither the console nor a phone gets in, and a computer
 * bonded as a host comes back by itself whenever it sees the board. An app
 * or a kodeOS that does not ask hangs up on that computer, so the link stays
 * free for everything else.
 *
 * The reports reach only a device that paired with the board while it was a
 * mouse or a keyboard. The phone paired for the console is never typed at,
 * and a computer paired as a host never reaches the console: a device has
 * one use or the other, and changes it by pairing again.
 *
 * A computer pairs with a code. The app opens the time to pair with
 * kode_ble_pair_open() and shows the code ble_pair_code brings; ble_pair_done
 * says how it ended. The bond is kept, so the computer pairs once.
 *
 * A report never waits: it is queued for the link, KODE_BLE_HID_RING_SLOTS
 * at most, and a full queue fails the call. A keyboard report says which
 * keys are down now, so the one that lets them go follows it; that one, with
 * nothing down, never fails for a full queue. kode_ble_hid_tap() and
 * kode_ble_hid_click() press and let go in one call, which is how a key is
 * typed. Needs CONFIG_KODEOS_BLE_CONSOLE_PAIRING=y, the default. */

#define KODE_BLE_HID_MOUSE       0x01U  /**< A mouse: three buttons, x, y and a wheel.  */
#define KODE_BLE_HID_KEYBOARD    0x02U  /**< A keyboard: eight modifiers and six keys.  */
#define KODE_BLE_HID_KEYS_MAX    6U     /**< Keys one keyboard report holds down.       */
#define KODE_BLE_HID_KEY_MAX     101U   /**< The last key the board can press, a usage ID. */
#define KODE_BLE_HID_RING_SLOTS  16U    /**< Reports that wait for the link.            */
#define KODE_BLE_HID_BUTTONS     0x07U  /**< The mouse's buttons: bit 0 left, 1 right, 2 middle. */

/**
 * @brief Make the board a Bluetooth mouse, a keyboard, both, or neither.
 *
 * The radio reads the choice once, when it registers its table at
 * Bluetooth's first start in the boot, so make this the app's first call to
 * the SDK: the choice is then kept before anything starts. Not stored: the
 * app makes this call at each start. Bluetooth off in Settings is not an
 * error: the choice is kept for when it comes on.
 *
 * @param kinds KODE_BLE_HID_MOUSE, KODE_BLE_HID_KEYBOARD, both, or 0 for neither.
 * @return true when the choice is kept; false with kode_error() saying why:
 *         a kind that does not exist, or the table registered already, and
 *         nothing changes until the next boot. A firmware without the
 *         pairing HID needs refuses every kind.
 */
bool kode_ble_hid_select(uint8_t kinds);

/**
 * @brief Whether a computer is connected and takes the reports of every kind chosen.
 * @return true when a report sent now reaches it. Does not wait and sets no error.
 */
bool kode_ble_hid_ready(void);

/**
 * @brief Send one mouse report. Movement and wheel are relative.
 * @param buttons Bit 0 left, bit 1 right, bit 2 middle; 0 lets them go.
 * @param dx      Right, -127 to 127.
 * @param dy      Down, -127 to 127.
 * @param wheel   Up, -127 to 127.
 * @return true when it is queued for the link; false with kode_error() saying
 *         why: Bluetooth off in Settings, the mouse not chosen, no computer
 *         taking its reports, or the queue full (send it again, or the sum).
 *         A report of no button and no movement never fails for a full queue.
 */
bool kode_ble_hid_mouse(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel);

/**
 * @brief Click: press the mouse's buttons and let them go, both or neither.
 * @param buttons Bit 0 left, bit 1 right, bit 2 middle; at least one.
 * @return As kode_ble_hid_mouse(); false for no button too.
 */
bool kode_ble_hid_click(uint8_t buttons);

/**
 * @brief Send one keyboard report: the keys held down now.
 * @param modifiers The eight modifier bits, left Control first.
 * @param keys      KODE_BLE_HID_KEYS_MAX usage IDs up to KODE_BLE_HID_KEY_MAX,
 *                  0 for none; copied. NULL lets every key go.
 * @return As kode_ble_hid_mouse(), for the keyboard. Letting every key go
 *         never fails for a full queue.
 */
bool kode_ble_hid_keys(uint8_t modifiers, const uint8_t *keys);

/**
 * @brief Type one key: press it with its modifiers and let it go, both or neither.
 * @param modifiers The eight modifier bits, left Control first.
 * @param key       A usage ID, 1 to KODE_BLE_HID_KEY_MAX: 4 is `a`.
 * @return As kode_ble_hid_mouse(), for the keyboard; false for a key out of
 *         range too.
 */
bool kode_ble_hid_tap(uint8_t modifiers, uint8_t key);

/**
 * @brief Open the time to pair a new computer or phone: five minutes.
 *
 * Only an app that chose a kind with kode_ble_hid_select() pairs a device;
 * any other app serves the phones bonded in kodeOS. The board shows itself
 * while the time runs, and the code to show arrives as ble_pair_code. With a
 * device connected, the time starts when it leaves.
 *
 * @return true when the time is asked for; false with kode_error() saying
 *         why: Bluetooth off in Settings, no kind chosen, or the radio too
 *         busy to take the request now.
 */
bool kode_ble_pair_open(void);

/* ---- HTTP ---- */

/* The calls block, one task at a time. A redirect is not followed: it comes back
 * as the answer, and kode_http_status() says 301 or 302.
 *
 * Each call takes the request's own headers last: a kode_http_header_t list
 * ended by a NULL name, or NULL for none. They go out as written, after the
 * call's own, and one of the same name replaces the call's (a Content-Type
 * replaces the one kode_http_post() picks; the Content-Length is always the
 * body's). A list is refused whole, never cut, and the call fails with
 * kode_error() saying which header: more than KODE_HTTP_HEADERS_MAX of them,
 * an empty name, a name with a colon, a NULL value, a CR or a LF in a name or
 * a value, or a name and a value longer than KODE_HTTP_HEADER_MAX together.
 * The board's log never shows them, so a token among them stays out of it.
 *
 *     static const kode_http_header_t auth[] = {
 *         { "Authorization", "Bearer abc123" },
 *         { NULL, NULL },
 *     };
 *     const char *me = kode_http_get("https://api.example.com/me", auth);
 */

#define KODE_HTTP_BODY_MAX 65536U  /**< Largest answer a request returns, bytes. */
#define KODE_HTTP_URL_MAX  256U    /**< Bytes of a URL, NUL included.            */

/**
 * @brief GET a page and return the answer's body as text.
 *
 * A page that answers 404 is not a failure: its body comes back and
 * kode_http_status() says 404.
 *
 * An https:// server's certificate is checked against the wall clock, so
 * every https:// call fails while kode_time_unix() answers -1. Ask again once
 * the clock is set; the board sets it from the network soon after it joins.
 *
 * @param url     An http:// or https:// address, under KODE_HTTP_URL_MAX bytes.
 * @param headers The request's own, ended by a NULL name; NULL for none.
 * @return The body, valid until this task's next kode_http_get() or
 *         kode_http_post(); "" with kode_error() saying why when there is no
 *         answer, one over KODE_HTTP_BODY_MAX, or a header that cannot be sent.
 */
const char *kode_http_get(const char *url, const kode_http_header_t *headers);

/**
 * @brief POST @p body to a page and return the answer's body as text.
 *
 * The body is sent as application/json when its first character that is not
 * a space starts a JSON object or array, as text/plain otherwise.
 *
 * @param url     As for kode_http_get().
 * @param body    The text to send; "" sends an empty body.
 * @param headers As for kode_http_get().
 * @return As for kode_http_get().
 */
const char *kode_http_post(const char *url, const char *body, const kode_http_header_t *headers);

/**
 * @brief Fetch the @p cap bytes of @p url from @p offset on, into a buffer of
 *        the caller's own: a resource too big for kode_http_get(), a range at
 *        a time.
 *
 * Blocks. Each call is a connection of its own, and a redirect is not
 * followed. The call is true whenever the server answered, and
 * kode_http_status() says what @p buf holds: 206, the bytes from @p offset;
 * 200, the resource from byte 0 - the server ignores ranges - of which only
 * @p cap bytes were read, and only when @p offset is 0: to a later @p offset
 * a 200 leaves @p got 0, since its bytes are not the ones asked for; 416,
 * nothing - @p offset is past the end. Any other status (a 404, a 403, a 302)
 * is the server's page about the request, not the resource, and @p got is 0
 * for it too. A file is put together by appending each range with
 * kode_file_append_bytes() and asking the next from the size the file has,
 * for as long as the answer is a 206 (or a 200 to the first range, which has
 * the whole resource when @p got is under @p cap).
 *
 * @param url    As for kode_http_get().
 * @param offset The first byte wanted.
 * @param buf    Where the bytes go; what it holds after a failure is unspecified.
 * @param cap    Its room, above 0.
 * @param got    Out, may be NULL: the bytes written; 0 on failure.
 * @param total  Out, may be NULL: the length of the whole resource when the
 *               server says it (a 206 and a 416 do), else 0; one longer than
 *               the type holds reads as KODE_HTTP_OFF_MAX.
 * @param headers As for kode_http_get(); a Range among them is refused too,
 *               since the call's own says which bytes come back.
 * @return true when the server answered; false with kode_error() saying why.
 */
bool kode_http_get_range(const char *url, kode_http_off_t offset, void *buf, uint32_t cap,
                         uint32_t *got, kode_http_off_t *total,
                         const kode_http_header_t *headers);

/**
 * @brief The status this task's last request was answered with.
 * @return The HTTP status, such as 200 or 404; 0 when the task has made no
 *         request, or the last one failed before an answer.
 */
uint16_t kode_http_status(void);

/* ---- Ping, name lookup and UDP ---- */

/* The calls block the calling task, need an address (kode_wifi_connect()) and
 * fail with kode_error() saying why. Tasks may call them at once. */

#define KODE_NET_HOST_LIMIT  63U     /**< Longest host name or address, bytes. */
#define KODE_PING_COUNT_MAX  10U     /**< The most echoes one ping sends.     */
#define KODE_UDP_DATA_MAX    65535U  /**< Longest datagram, bytes.            */

/** @brief What a ping added up to. */
typedef struct {
    bool     ok;        /**< The ping ran; false with kode_error() saying why. */
    uint32_t sent;      /**< Echoes sent.                                       */
    uint32_t received;  /**< Echoes answered; 0 when nothing answered.          */
    uint32_t min_ms;    /**< Shortest round trip.                               */
    uint32_t avg_ms;    /**< Mean round trip.                                   */
    uint32_t max_ms;    /**< Longest round trip.                                */
} kode_net_ping_t;

/**
 * @brief Ping a host, one echo a second.
 *
 * Blocks for about @p count seconds. A host that never answers is not a
 * failure: ok is true and received 0.
 *
 * @param host  A name or a dotted address, up to KODE_NET_HOST_LIMIT bytes.
 * @param count 1 to KODE_PING_COUNT_MAX.
 * @return The counts; ok false with kode_error() saying why.
 */
kode_net_ping_t kode_net_ping(const char *host, uint32_t count);

/**
 * @brief Resolve a host name to its IPv4 address.
 * @param host A name or a dotted address, up to KODE_NET_HOST_LIMIT bytes.
 * @param ip4  Receives the address in network byte order; untouched on failure.
 * @return true when it resolved; false with kode_error() saying why.
 */
bool kode_net_resolve(const char *host, uint32_t *ip4);

/**
 * @brief Send one UDP datagram; it is on its way, not known to have arrived.
 * @param host A name or a dotted address, up to KODE_NET_HOST_LIMIT bytes.
 * @param port The destination port, above 0.
 * @param data The bytes; NULL only when @p len is 0.
 * @param len  0 to KODE_UDP_DATA_MAX.
 * @return true when it left; false with kode_error() saying why.
 */
bool kode_udp_send(const char *host, uint16_t port, const void *data, uint32_t len);

/* ---- MQTT ---- */

/* The calls block, one task at a time. Messages arrive as "mqtt_message" events. */

#define KODE_MQTT_WAIT_MS     20000U /**< How long kode_mqtt_connect() and kode_mqtt_disconnect() wait. */
#define KODE_MQTT_BUSY_MS     5000U  /**< How long a call waits for room in the network's queue. */
#define KODE_MQTT_URI_LIMIT   95U    /**< Longest broker address, bytes. */
#define KODE_MQTT_TOPIC_LIMIT 79U    /**< Longest topic, bytes. */
#define KODE_MQTT_SUBS_LIMIT  16U    /**< Topics subscribed at once. */
#define KODE_MQTT_TEXT_LIMIT  240U   /**< Longest message, bytes. */

/**
 * @brief Connect to a broker and wait until it accepts.
 *
 * An mqtts:// broker's certificate is checked against the wall clock, as for
 * kode_http_get(): it fails while kode_time_unix() answers -1.
 *
 * @param uri mqtt://host[:port] or mqtts://host[:port], up to KODE_MQTT_URI_LIMIT bytes.
 * @return true when connected, or already connected to @p uri; false with kode_error() saying why.
 */
bool kode_mqtt_connect(const char *uri);

/**
 * @brief Queue a message for a topic; true does not mean the broker has it.
 * @param topic 1 to KODE_MQTT_TOPIC_LIMIT bytes.
 * @param text  Up to KODE_MQTT_TEXT_LIMIT bytes; "" sends none.
 * @return true when queued; false with kode_error() saying why.
 */
bool kode_mqtt_publish(const char *topic, const char *text);

/**
 * @brief Ask the broker for a topic; its messages arrive as "mqtt_message" events.
 *
 * The board asks again by itself after a reconnect. Up to KODE_MQTT_SUBS_LIMIT
 * topics at once: one past them is refused.
 * @param topic 1 to KODE_MQTT_TOPIC_LIMIT bytes.
 * @return true when queued; false with kode_error() saying why.
 */
bool kode_mqtt_subscribe(const char *topic);

/**
 * @brief Stop receiving a topic; the broker stops sending it.
 * @param topic The filter given to kode_mqtt_subscribe(), 1 to KODE_MQTT_TOPIC_LIMIT bytes.
 * @return true when queued; false with kode_error() saying why. Waits for
 *         room in the network's queue like kode_mqtt_subscribe().
 */
bool kode_mqtt_unsubscribe(const char *topic);

/**
 * @brief Whether the app's client is connected to a broker now. Never waits.
 *
 * False while the Kode channel holds the client: the app cannot use it.
 * @return true when it is.
 */
bool kode_mqtt_is_connected(void);

/**
 * @brief Leave the broker.
 * @return true when the board is no longer connected; false with kode_error() saying why.
 */
bool kode_mqtt_disconnect(void);

/* ---- Battery and power ---- */

/* The calls block, one task at a time. A fall below the low mark is also an event. */

#define KODE_BATTERY_LOW_PCT   15U   /**< battery_low fires when the level drops below this. */
#define KODE_BATTERY_REARM_PCT 5U    /**< It fires again once the level climbed this far above it. */
#define KODE_BATTERY_WAIT_MS   3000U /**< How long a call waits for the first reading. */
#define KODE_CHARGE_CURRENT_MIN_MA 64U  /**< The smallest fast-charge current kode_power_set_charge_current() takes, mA. */
#define KODE_CHARGE_CURRENT_MAX_MA 896U /**< The largest, the pack's ceiling, mA. */

/**
 * @brief The charge left in the cell, in percent.
 *
 * Needs the fuel gauge: without it the number would be a guess.
 *
 * @return 0 to 100; 0 with kode_error() saying why when the battery has not
 *         been read within KODE_BATTERY_WAIT_MS or the gauge does not answer.
 */
uint8_t kode_battery_level(void);

/**
 * @brief Whether the charger is charging the cell, in pre-charge or fast charge.
 * @return true when it is; false when it is not, or is done, or when the
 *         battery has not been read (kode_error() says so).
 */
bool kode_battery_is_charging(void);

/**
 * @brief The cell's voltage in millivolts; without the gauge, the charger's, in 20 mV steps.
 * @return The voltage; 0 with kode_error() saying why when the battery has
 *         not been read within KODE_BATTERY_WAIT_MS.
 */
uint32_t kode_battery_voltage_mv(void);

/**
 * @brief Whether USB power is plugged in, judged from the last battery reading.
 * @return true when it is; false when it is not, or when the battery has not
 *         been read within KODE_BATTERY_WAIT_MS (kode_error() says so).
 */
bool kode_power_is_usb_connected(void);

/**
 * @brief Switch the board off: deep sleep, and only the bottom button wakes it.
 *
 * Every owner puts its device away first. It is an order, not a request: an
 * owner with work in hand is given up to KODE_LOWPOWER_ORDER_MS to finish it,
 * and the board goes off when that runs out, done or not. USB is judged from the last
 * battery reading, and nothing is asked while it is plugged in: on a cable
 * the board does not switch off. The battery's ship mode is not reached
 * from here; it is the console's `ship_mode`.
 *
 * Needs CONFIG_KODE_LOWPOWER: without it the call is refused and says so.
 *
 * @return false with kode_error() saying why; on battery it does not return.
 */
bool kode_power_off(void);

/* ---- Rest: the parts the app does not use ---- */

/*
 * The app names the parts it does not use and the board puts them away, one
 * at a time, while everything else keeps running. They stay away until
 * kode_rest_end(). The board keeps the last word: when it goes to sleep or
 * switches off by itself, when the radio chip cannot sleep through its rest,
 * or the user holds the bottom button to go home, the rest is over and every
 * part comes back. A sleep the board begins by itself and gives up, because
 * something is busy, leaves the rest as it was. One task asks at a time: two
 * that ask at once can each take the other's answer.
 */

/** @brief The parts kode_rest() can put away. */
/* cppcheck-suppress misra-c2012-2.4 ; the tag of a public enum: the apps outside this tree name its constants */
typedef enum {
    KODE_REST_SCREEN = 1U << 0, /**< The display asleep, as kode_display_sleep(true).                       */
    KODE_REST_PANEL  = 1U << 1, /**< And the display's supply off. Takes the screen and the touch with it.  */
    KODE_REST_TOUCH  = 1U << 2, /**< The touch asleep: it reports nothing.                                  */
    KODE_REST_SOUND  = 1U << 3, /**< The speaker's amplifier and the audio chip off, once: the next sound
                                 *   brings them back, and kode_rest() asked again puts them away again.   */
    KODE_REST_CARD   = 1U << 4, /**< The card unmounted and unpowered, once: the next file on it brings it
                                 *   back, and kode_rest() asked again puts it away again. In kodeOS, an
                                 *   install that would evict an app brings the card back to check or
                                 *   make that app's copy first, and the card then stays awake.            */
    KODE_REST_RADIO  = 1U << 5, /**< The radio chip asleep; Wi-Fi and Bluetooth keep their connections.
                                 *   A scan, Wi-Fi or Bluetooth, is refused while it rests: the radio
                                 *   sleeps between wakes too long for one. Needs KODE_REST_SOUND with it. */
    KODE_REST_CPU    = 1U << 6  /**< The processor sleeps whenever the app is waiting. Needs the screen at
                                 *   rest, and no USB cable.                                               */
/* cppcheck-suppress misra-c2012-2.3 ; a public enum: an app names the type, and nothing in this tree does */
} kode_rest_part_t;

/** @brief What wakes the processor from KODE_REST_CPU, besides the buttons. */
typedef struct {
    bool     touch;     /**< A touch. Not with KODE_REST_TOUCH or KODE_REST_PANEL.            */
    uint8_t  pin;       /**< A pin, KODE_PIN_FIRST to KODE_PIN_LAST; 0 for none. It must be free,
                         *   or an input nothing listens to: a pin with a listener is refused.
                         *   For the rest it is an input pulled to the other level; afterwards
                         *   it is what it was, free or an input with the pull it had.            */
    bool     pin_level; /**< The level of that pin that wakes.                                */
    uint32_t after_ms;  /**< A time, in ms from the moment kode_rest() returns; 0 for none.   */
} kode_rest_wake_t;

/** @brief How long kode_rest() and kode_rest_end() wait for the board, in ms: three
 *         seconds a part, the ten seconds a busy part is asked again for, and three
 *         seconds of margin. */
#define KODE_REST_BOUND_MS 37000U

/**
 * @brief Put the named parts away and keep them away until kode_rest_end().
 *
 * Returns once every part named is at rest, which takes up to three seconds a
 * part. A part that is busy is asked again every second, for up to ten
 * seconds from the call, as a sleep the board is asked for is; still busy
 * then, it stops the call there: it returns false, the parts that had rested
 * stay at rest, and kode_error() names the one that did not. A part that does
 * not answer in its three seconds stops the call the same way, and is not
 * asked again.
 * Called again, it adds parts and takes the new wake sources; it also wakes
 * a processor asleep for KODE_REST_CPU, which sleeps again only when the call
 * names that part. While another request is being arranged, the console's
 * included, it returns false at once and says so.
 *
 * kode_display_sleep(false) wakes a display the rest put to sleep. From then
 * the screen is not at rest, and KODE_REST_CPU is refused until it is again.
 * With the radio at rest Wi-Fi still joins its network again by itself, but
 * kode_wifi_scan() and kode_ble_scan() fail at once and say the radio is at
 * rest: kode_rest_end() first.
 *
 * With KODE_REST_CPU the board's own clock stops as well, so the system does
 * nothing that takes time until a wake: finish file and network work first,
 * and wait for the wake with kode_event_wait() or a button, not by asking the
 * board for things. Whatever @p wake says, these always wake it: every
 * button, a USB cable (looked for every KODE_LOWPOWER_CABLE_LOOK_MS, 2 s), a
 * console line, an MQTT message, and the battery at the level where the
 * board protects it. And a processor left asleep for the user's `off_after`
 * time switches the board off, as a board asleep does. A wake ends only the
 * CPU part: the other parts stay away, and calling kode_rest() again lets
 * the processor sleep again. What the rest saves is not a measured figure.
 *
 * Needs CONFIG_KODE_LOWPOWER: without it the call is refused and says so.
 *
 * @param parts A mask of kode_rest_part_t.
 * @param wake  What wakes the processor besides the buttons; NULL for nothing more.
 * @return true when every named part is at rest; false with kode_error() naming the one that is not.
 */
bool kode_rest(uint32_t parts, const kode_rest_wake_t *wake);

/**
 * @brief Bring back what kode_rest() put away.
 *
 * The display comes back as kode_display_sleep(false) leaves it. The sound
 * and the card come back by themselves at their next use.
 *
 * @return true when all of it is back; false with kode_error() saying why.
 */
bool kode_rest_end(void);

/**
 * @brief Allow or forbid charging the cell. Not stored: the next boot
 *        goes back to the stored `charge` setting (on unless it was set off).
 *
 * The charger still holds charging outside the pack's 10 to 45 C window; a
 * request to charge while held takes effect when the window returns.
 * @param on true to allow charging.
 * @return true when the power manager took the request; false with
 *         kode_error() saying why. Waits up to KODE_BATTERY_WAIT_MS for room.
 */
bool kode_power_set_charging(bool on);

/**
 * @brief Set the fast-charge current. Not stored: the next boot goes
 *        back to the stored `charge_ma` setting.
 *
 * The charger keeps the nearest 64 mA step. The board's input limit may hold
 * the real current lower.
 * @param ma KODE_CHARGE_CURRENT_MIN_MA to KODE_CHARGE_CURRENT_MAX_MA; 0 is not
 *           "off": use kode_power_set_charging().
 * @return true when the power manager took the request; false with
 *         kode_error() saying why, the range included.
 */
bool kode_power_set_charge_current(uint16_t ma);

/* ---- Settings ---- */

/* A few strings the board keeps by name across resets and visits to kodeOS.
 * Names are exact: "Name" and "name" are two settings. The calls block, one
 * task at a time, and fail on a task whose stack is in PSRAM: use app_main or
 * a task of your own. Every app's settings share one part of the store, so
 * kodeOS keeps room for its own: a set past it fails, and kode_error() says
 * how big it is. Anyone who can read this board can read them: keep no
 * secrets here. */

#define KODE_SETTING_KEY_MAX   16U   /**< Bytes of a name, NUL included.  */
#define KODE_SETTING_VALUE_MAX 192U  /**< Bytes of a value, NUL included. */

/**
 * @brief Keep @p value under @p key, replacing what was there.
 *
 * @param key   1 to KODE_SETTING_KEY_MAX - 1 bytes.
 * @param value Up to KODE_SETTING_VALUE_MAX - 1 bytes; "" is a value.
 * @return true when it is kept; false with kode_error() saying why.
 */
bool kode_setting_set(const char *key, const char *value);

/**
 * @brief The value kept under @p key.
 *
 * @param key As for kode_setting_set().
 * @return The value, valid until this task's next kode_setting_get(); ""
 *         with kode_error() saying why when nothing is kept under @p key or
 *         it cannot be read. A kept "" is "" with no error.
 */
const char *kode_setting_get(const char *key);

/* ---- Expansion pins ---- */

/* The fourteen pins of the expansion header J3, by the IO number printed on
 * the case next to each hole: IO8 is 8, IO21 is 21. They are the P4's GPIO
 * numbers, 8 to 21 with none missing, so every number in KODE_PIN_FIRST to
 * KODE_PIN_LAST is a pin. A pin is configured by the call that uses it, and switched to
 * the mode the next call needs. The calls block, one task at a time. They fail
 * with kode_error() saying why when the pin does not exist, a module holds it
 * or something else in this image owns the header. A pin something listens
 * to (pin_<n>_changed, see the events) is read, never driven. */

#define KODE_PIN_FIRST      8U      /**< First pin: IO8, as printed on the case. */
#define KODE_PIN_LAST       21U     /**< Last pin: IO21. */
#define KODE_PIN_PWM_HZ_MIN 1U      /**< Lowest PWM frequency, Hz. */
#define KODE_PIN_PWM_HZ_MAX 40000U  /**< Highest PWM frequency, Hz. */
/* cppcheck-suppress misra-c2012-2.5 ; the app build of kode_standard_ao.c uses it, and the kodeOS image builds only its refusal */
#define KODE_PIN_SETTLE_MS  30U     /**< From a pin's edge to the read of its level, ms (pin_<n>_changed). */
#define KODE_PIN_POWER_MS   300000U /**< How long kode_pin_power_3v3() waits for J3's supply to switch, ms: a sweep at its 90 s ceiling, an autojoin round's joins and room. */
#define KODE_PIN_POWER_5V_MS 1000U  /**< How long kode_pin_power_5v() waits for the power manager's answer, ms: the boost's start and room. */

/**
 * @brief Make @p pin an output and drive it high or low.
 * @param pin   KODE_PIN_FIRST to KODE_PIN_LAST.
 * @param level true for high.
 * @return true when it is driven; false with kode_error() saying why.
 */
bool kode_pin_write(uint8_t pin, bool level);

/**
 * @brief The level of @p pin; a pin that is neither an input nor an output becomes an input with no pull.
 * @param pin KODE_PIN_FIRST to KODE_PIN_LAST.
 * @return true for high; false for low, or with kode_error() saying why.
 */
bool kode_pin_read(uint8_t pin);

/**
 * @brief The voltage on @p pin, which becomes an analog input.
 * @param pin IO16 to IO21: the ones with an analog input.
 * @return Millivolts; 0 with kode_error() saying why when the pin cannot be read.
 */
uint32_t kode_pin_read_analog(uint8_t pin);

/**
 * @brief Run @p pin as a PWM output, or retune it.
 * @param pin      KODE_PIN_FIRST to KODE_PIN_LAST.
 * @param hz       KODE_PIN_PWM_HZ_MIN to KODE_PIN_PWM_HZ_MAX.
 * @param duty_pct 0 to 100, the share of each period the pin is high.
 * @return true when it runs; false with kode_error() saying why.
 */
bool kode_pin_write_pwm(uint8_t pin, uint32_t hz, uint8_t duty_pct);

/**
 * @brief Switch the 3.3 V on J3's two 3V3 holes on or off, and wait until it is.
 *
 * Its state when the app starts is not promised: a C5 that kodeOS parked for
 * the jump, held in reset or never linked lets go of the pin, and the board's
 * pull-up then holds the supply on; one whose link drove it off leaves it
 * off. It is unknown until the C5 reports it, so an app asks for the state it
 * needs, and a first call always switches it, never takes it as already
 * done. Its switch is a pin of the radio chip, the C5, so the call asks the
 * radio. With the link up and the radio idle it returns within
 * milliseconds; with no link, an "off" waits a few seconds for the C5's boot
 * and its link. It waits up to KODE_PIN_POWER_MS while the radio finishes the
 * job it is on, never one asked after it: a Wi-Fi sweep holds the C5 for
 * up to 90 s, and the boot's search for a known network holds
 * it for that sweep and then up to 20 s for each remembered network that will
 * not have the board. Taking over the network kodeOS left the C5 on, as the
 * app starts, is two jobs, the station's start and the wait for its address
 * (up to 20 s), and the call waits only for the one in hand.
 * With no link to the C5, "on" resets the C5 for about 10 ms, and the speaker is off
 * meanwhile and while the C5 boots; "off" brings the link up first, as
 * kode_wifi_scan() does, with nothing switched on in Settings, and the C5
 * then stays up for the rest of the boot, drawing about 85 mA. Two calls take
 * turns. The first call starts the standard layer's Active Object, as the
 * first event call does (level 3, KODE_PRIO_USER_GUI), and fails while an
 * Active Object of the app's own holds that level. J3's 5 V is not switched:
 * that is kode_pin_power_5v(). An app that calls it links the radio.
 * @param on true for on.
 * @return true when the supply is as asked; false with kode_error() saying
 *         why: "the C5 would not switch J3's supply", "the C5's link would
 *         not come up or went down: J3's supply switches at its next
 *         link-up", "J3's
 *         supply did not switch within 300 s", the radio not there or busy,
 *         or the level taken.
 */
bool kode_pin_power_3v3(bool on);

/**
 * @brief Put 5 V from the cell on J3, up to 0.5 A, and wait until the power
 *        manager says they are on; or ask for them off. Not stored.
 *
 * Switching it on is refused while USB is plugged in, while the cell is
 * under the 3.6 V the boost needs and while the board is switching off
 * (until it is awake again), and fails when the charger's boost does not
 * start: a boost fault (an overload or an over-voltage on the 5 V, or the
 * cell too low), the cell under -10 C or over 55 C or no pack fitted, USB
 * plugged in meanwhile, or the charger's OTG pin low. Switching it off is
 * always asked: it needs no reading, waits for no answer and starts no
 * Active Object. Once on, the 5 V stay on while the board is asleep, and the
 * power manager stops them by itself, sending pin_power_5v_cut (see the
 * events): when the cell falls under 3.3 V, on the boost's fault, and before
 * the board switches off. Asleep it looks once a minute. A boot always
 * starts with the 5 V off. The call returns within milliseconds, and waits
 * up to KODE_BATTERY_WAIT_MS for the first battery reading and for room and,
 * switching on, up to KODE_PIN_POWER_5V_MS for the answer. The first call
 * that switches on starts the standard layer's Active Object, as the first
 * event call does (level 3, KODE_PRIO_USER_GUI), and fails while an Active
 * Object of the app's own holds that level.
 * @param on true to switch it on.
 * @return On: true when the power manager says the 5 V are on; false with
 *         kode_error() saying why: "the boost cannot start while USB is
 *         plugged in", the cell under the boost's floor, "the board is
 *         switching off", "the boost did not start: " and the charger's
 *         reason, "the power manager is busy", "the power manager did not
 *         answer within 1000 ms", or the level taken. Off: true when the
 *         power manager took the request; false with kode_error() saying why.
 */
bool kode_pin_power_5v(bool on);

/* ---- Buses ---- */

/* A bus on any of J3's pins, by the numbers kode_pin_* uses: every pin is
 * routed through the chip's matrix. One bus of each kind for the whole app,
 * held from its begin to its end and shared by every task. begin lends the
 * pins and takes the controller under the kind's tag (KODE_BUS_TAG_I2C...); a
 * pin the app drove with kode_pin_* is released first, and while the bus
 * holds a pin, kode_pin_* on it fails with "pin N is lent to i2c". end gives
 * the pins back, at high impedance. The calls block. Calls on one bus take
 * turns: a transfer waits while another task's transfer on the same bus moves
 * its bytes (an I2C transfer its bytes' time, the wire silent at most
 * KODE_I2C_TIMEOUT_MS within each part; an SPI transfer its bytes' time).
 * The UART's two directions take turns apart: a read waits only for another
 * task's read and its wait, a write only for another write, so a reader and
 * a writer go at once. A transfer never holds up kode_pin_* or another bus;
 * a begin or an end takes turns with kode_pin_* too, and with both of the
 * UART's directions. They fail with kode_error() saying why. */

#define KODE_BUS_TAG_I2C    "i2c"    /**< Who holds the I2C bus's pins, as kode_sys_exp_info() names it. */
#define KODE_BUS_TAG_SPI    "spi"    /**< Who holds the SPI bus's pins.                                  */
#define KODE_BUS_TAG_UART   "uart"   /**< Who holds the UART's pins.                                     */

#define KODE_I2C_HZ_MIN      10000U  /**< Slowest I2C clock, Hz.                                   */
#define KODE_I2C_HZ_MAX      400000U /**< Fastest I2C clock, Hz.                                   */
#define KODE_I2C_TIMEOUT_MS  100U    /**< Longest the wire may stay silent within each command segment of an I2C transfer, ms. */
#define KODE_I2C_ADDR_MAX    0x7FU   /**< The highest 7-bit address.                               */

/**
 * @brief Begin the I2C bus with its data on @p sda and its clock on @p scl.
 *
 * The internal pull-ups are on; a module with its own pull-ups needs nothing
 * else. All or nothing: a refusal leaves no pin lent and no controller taken.
 * @param sda The data pin, KODE_PIN_FIRST to KODE_PIN_LAST.
 * @param scl The clock pin, another one.
 * @param hz  KODE_I2C_HZ_MIN to KODE_I2C_HZ_MAX.
 * @return true when the bus is up; false with kode_error() saying why (also
 *         when it is already begun).
 */
bool kode_i2c_begin(uint8_t sda, uint8_t scl, uint32_t hz);

/**
 * @brief Whether a device answers at @p addr.
 * @param addr 0 to KODE_I2C_ADDR_MAX.
 * @return true when one answers. false with kode_error() empty when none
 *         does, or saying why when the bus could not be asked: a line held
 *         low (no pull-ups, a device holding SDA) says the bus is stuck.
 */
bool kode_i2c_probe(uint8_t addr);

/**
 * @brief Write @p len bytes to the device at @p addr.
 * @param addr 0 to KODE_I2C_ADDR_MAX.
 * @param data The bytes.
 * @param len  How many; at least one.
 * @return true when the device took them; false with kode_error() saying why.
 */
bool kode_i2c_write(uint8_t addr, const uint8_t *data, size_t len);

/**
 * @brief Read @p len bytes from the device at @p addr.
 * @param addr 0 to KODE_I2C_ADDR_MAX.
 * @param data Where they go.
 * @param len  How many; at least one.
 * @return true when @p data holds them; false with kode_error() saying why.
 */
bool kode_i2c_read(uint8_t addr, uint8_t *data, size_t len);

/**
 * @brief Write @p out, then read @p in_len bytes back, in one transfer with no stop between.
 *
 * What a register read is: the register's number out, its value in.
 * @param addr    0 to KODE_I2C_ADDR_MAX.
 * @param out     The bytes to write.
 * @param out_len How many; at least one.
 * @param in      Where the bytes read go.
 * @param in_len  How many; at least one.
 * @return true when @p in holds them; false with kode_error() saying why.
 */
bool kode_i2c_write_read(uint8_t addr, const uint8_t *out, size_t out_len, uint8_t *in,
                         size_t in_len);

/**
 * @brief End the I2C bus: the driver closes, then the pins and the controller go back.
 * @return true when it is ended; false with kode_error() saying why (also
 *         when it was not begun).
 */
bool kode_i2c_end(void);

#define KODE_SPI_HZ_MIN      100000U   /**< Slowest SPI clock, Hz: from here up the bus runs at the nearest divider value. */
#define KODE_SPI_HZ_MAX      10000000U /**< Fastest SPI clock, Hz.                                   */
#define KODE_SPI_MODE_MAX    3U        /**< The highest SPI mode: CPOL 1, CPHA 1.                    */
#define KODE_SPI_XFER_MAX    64U       /**< Bytes one SPI transfer moves: the controller's FIFO, no DMA. */

/**
 * @brief Begin the SPI bus with one device on @p cs.
 *
 * The bus is full duplex: every byte out on @p mosi brings one in on @p miso.
 * @p cs goes low for each transfer and high between them. All or nothing: a
 * refusal leaves no pin lent and no controller taken.
 * @param sck  The clock pin, KODE_PIN_FIRST to KODE_PIN_LAST.
 * @param miso The data-in pin, another one.
 * @param mosi The data-out pin, another one.
 * @param cs   The chip-select pin, another one.
 * @param hz   KODE_SPI_HZ_MIN to KODE_SPI_HZ_MAX; the bus runs at the
 *             nearest clock the chip's dividers make, which they can do from
 *             KODE_SPI_HZ_MIN up.
 * @param mode 0 to KODE_SPI_MODE_MAX, the device's datasheet says which: bit 1
 *             the clock's idle level (CPOL), bit 0 the edge data is read on
 *             (CPHA).
 * @return true when the bus is up; false with kode_error() saying why (also
 *         when it is already begun).
 */
bool kode_spi_begin(uint8_t sck, uint8_t miso, uint8_t mosi, uint8_t cs, uint32_t hz,
                    uint8_t mode);

/**
 * @brief Send @p len bytes from @p out while @p len bytes come in to @p in, under one chip select.
 *
 * To read, send what the device wants meanwhile, often 0x00 or 0xFF. The bus
 * clocks whether or not a device is there, so a transfer never times out:
 * with nothing on the bus, @p in holds whatever the data-in pin floated at.
 * @param out The bytes to send; never NULL, even to read (the call refuses it).
 * @param in  Where the bytes received go; NULL only sends.
 * @param len 1 to KODE_SPI_XFER_MAX. A longer exchange is several transfers,
 *            each under its own chip select.
 * @return true when the transfer ran; false with kode_error() saying why.
 */
bool kode_spi_transfer(const uint8_t *out, uint8_t *in, size_t len);

/**
 * @brief End the SPI bus: the driver closes, then the pins and the controller go back.
 * @return true when it is ended; false with kode_error() saying why (also
 *         when it was not begun).
 */
bool kode_spi_end(void);

#define KODE_UART_BAUD_MIN   1200U   /**< Slowest UART rate, baud.                       */
#define KODE_UART_BAUD_MAX   921600U /**< Fastest UART rate, baud.                       */
#define KODE_UART_RX_BYTES   1024U   /**< The UART's receive ring: what waits for a read. */

/**
 * @brief Begin a UART sending on @p tx and receiving on @p rx: 8 data bits, no parity, 1 stop bit.
 *
 * Takes the lowest UART the app may have. From here on, what arrives waits in
 * a ring of KODE_UART_RX_BYTES for kode_uart_read(); bytes past a full ring
 * are lost. During a flash write (an install, a setting stored, a file
 * written to the internal storage) the UART's interrupt cannot run unless the
 * image sets CONFIG_UART_ISR_IN_IRAM, and bytes past the 128 its FIFO holds
 * are lost then; with the option set, the UART's driver and its ring sit in
 * internal RAM. All or nothing: a refusal leaves no pin lent and no
 * controller taken.
 * @param tx   The transmit pin, KODE_PIN_FIRST to KODE_PIN_LAST: the other
 *             side's receive.
 * @param rx   The receive pin, another one: the other side's transmit.
 * @param baud KODE_UART_BAUD_MIN to KODE_UART_BAUD_MAX.
 * @return true when the UART is up; false with kode_error() saying why (also
 *         when it is already begun).
 */
bool kode_uart_begin(uint8_t tx, uint8_t rx, uint32_t baud);

/**
 * @brief Send @p len bytes; returns once the last of them is queued in the UART.
 *
 * Blocks for about the time the bytes take on the line, less the last 128.
 * @param data The bytes.
 * @param len  How many; at least one.
 * @return How many were queued: @p len; 0 with kode_error() saying why.
 */
size_t kode_uart_write(const uint8_t *data, size_t len);

/**
 * @brief What came in: up to @p cap bytes, waiting up to @p ms for them.
 *
 * Returns as soon as @p cap bytes are in @p data, or when @p ms have gone by
 * since the call, with what came. 0 takes only what is already in the ring.
 * @param data Where the bytes go.
 * @param cap  Room in @p data; at least one.
 * @param ms   The longest wait, ms.
 * @return How many bytes are in @p data; 0 with kode_error() empty when
 *         nothing came, or saying why when the UART could not be read.
 */
size_t kode_uart_read(uint8_t *data, size_t cap, uint32_t ms);

/**
 * @brief End the UART: the driver closes and its ring goes, then the pins and the controller go back.
 * @return true when it is ended; false with kode_error() saying why (also
 *         when it was not begun).
 */
bool kode_uart_end(void);

/* ---- Infrared ---- */

/* 38 kHz infrared. Calls take turns; a path held from outside the standard layer is
 * waited for up to KODE_IR_BUSY_MS (or the read's own time), then the call fails.
 * The block is behind the C5 link: the first call of a boot that needs it (any
 * but kode_ir_last()) waits for the link to come up, and a read or a raw send
 * that cannot finish in its own time fails. */

#define KODE_IR_PROTOCOL_MAX 8U     /**< Bytes of a protocol name, NUL included.       */
#define KODE_IR_RAW_MAX      512U   /**< Durations in one raw frame: 256 marks and spaces. */
#define KODE_IR_BUSY_MS      5000U  /**< How long a call waits for the infrared path.  */
#define KODE_IR_CARRIER_MIN_HZ  20000U   /**< The lowest carrier a raw send takes, Hz: below every remote's.      */
#define KODE_IR_CARRIER_MAX_HZ  2000000U /**< The highest carrier a raw send takes, Hz: past every remote's, 1.25 MHz included. */
#define KODE_IR_DURATION_MAX_US 32767U   /**< The longest mark or space a raw send takes, us: the C5's RMT's.     */
#define KODE_IR_FRAME_MAX_MS    1500U    /**< The longest frame a raw send takes, ms, a final or zero space counted as KODE_IR_DURATION_MAX_US. */

#define KODE_IR_NEC     "NEC"      /**< The NEC protocol: what a heard frame says, and what kode_ir_send() takes, any case. */
#define KODE_IR_UNKNOWN "unknown"  /**< A heard frame that did not decode.  */

/** @brief One frame that was heard and read as a protocol. */
typedef struct {
    bool     ok;                              /**< A frame was heard.                          */
    char     protocol[KODE_IR_PROTOCOL_MAX];  /**< KODE_IR_NEC, or KODE_IR_UNKNOWN for any other frame. */
    uint32_t address;                         /**< The address; 0 for "unknown".               */
    uint32_t command;                         /**< The command; 0 for "unknown".               */
} kode_ir_code_t;

/** @brief One frame that was heard, as the lengths of its marks and spaces. */
typedef struct {
    uint32_t count;                 /**< Durations in @c us; 0 when nothing was heard.        */
    uint32_t carrier_hz;            /**< 38000: the receiver cannot measure a carrier; 0 when nothing was heard. */
    uint16_t us[KODE_IR_RAW_MAX];   /**< Microseconds: mark, space, mark, space, ...          */
} kode_ir_raw_t;

/**
 * @brief Send a frame of a protocol the board encodes, and wait until it went out.
 *
 * Blocks. Only NEC is encoded. For anything else encode the frame
 * yourself and use kode_ir_send_raw().
 *
 * @param protocol KODE_IR_NEC, or "nec" as text in any case.
 * @param address  0 to 65535.
 * @param command  0 to 65535.
 * @return true when the frame went out; false with kode_error() saying why.
 */
bool kode_ir_send(const char *protocol, uint32_t address, uint32_t command);

/**
 * @brief Wait for one frame and read it as a protocol.
 *
 * Blocks for up to @p ms. A frame that is not NEC reads ok with the protocol
 * "unknown"; kode_ir_receive_raw() has its lengths.
 *
 * @param ms Milliseconds to wait, or KODE_FOREVER.
 * @return The frame; ok false with kode_error() saying why when none was heard.
 */
kode_ir_code_t kode_ir_receive(uint32_t ms);

/**
 * @brief The last frame the receiver heard, read as a protocol, without waiting for one.
 *
 * Blocks only while it asks. The frame may be one another task, an Active
 * Object or the console listened for.
 *
 * @return The frame; ok false with kode_error() saying why when none was heard yet.
 */
kode_ir_code_t kode_ir_last(void);

/**
 * @brief Wait for one frame and give the lengths of its marks and spaces.
 *
 * Blocks for up to @p ms. The result belongs to the calling task and is valid
 * until its next raw read; it is never NULL.
 *
 * @param ms Milliseconds to wait, or KODE_FOREVER.
 * @return The durations; count 0 with kode_error() saying why when none were heard.
 */
const kode_ir_raw_t *kode_ir_receive_raw(uint32_t ms);

/**
 * @brief Send a frame as the lengths of its marks and spaces, and wait until it went out.
 *
 * Blocks until the radio says the frame went out. The durations alternate
 * mark, space, mark first; an odd count ends on a mark.
 *
 * @param us         Microseconds, mark first; 0 to KODE_IR_DURATION_MAX_US each, and
 *                   KODE_IR_FRAME_MAX_MS at most in all: a zero space, and the one after
 *                   an odd count's last mark, count as KODE_IR_DURATION_MAX_US.
 * @param n          1 to KODE_IR_RAW_MAX.
 * @param carrier_hz KODE_IR_CARRIER_MIN_HZ to KODE_IR_CARRIER_MAX_HZ; 38000 for most remotes.
 * @return true when the frame went out; false with kode_error() saying why,
 *         also when a carrier, a duration or the frame's length is out of range
 *         (nothing is sent).
 */
bool kode_ir_send_raw(const uint16_t *us, uint32_t n, uint32_t carrier_hz);

/* Capture to a file and play it back. The file is text: "# kode ir capture v1", then a
 * blank line and one block per signal, "nec 0x0012 0x0034" or "raw 38000" and its durations. */

#define KODE_IR_FILE_SIGNALS_MAX 32U   /**< Signals one capture keeps and one file carries. */
#define KODE_IR_FILE_GAP_MS      100U  /**< Pause between two signals of a file, ms.        */

/**
 * @brief Start listening in the background and keep the first KODE_IR_FILE_SIGNALS_MAX signals.
 *
 * Blocks only for its turn. Until kode_ir_capture_stop(), reads fail at once
 * and sends still work.
 *
 * @param path "sd/..." or "flash/..." the capture is written to by the stop, as
 *             kode_file_write() writes; the folder must exist. A path over
 *             KODE_FILE_WRITE_PATH_MAX bytes is refused here.
 * @return true when the capture runs; false with kode_error() saying why.
 */
bool kode_ir_capture_start(const char *path);

/**
 * @brief End the capture and write the file.
 *
 * Blocks until the listening ends, about half a second, longer behind a send
 * in progress. Signals kept before a receiver error are still saved. If the
 * file cannot be written the capture is kept: fix the cause and stop again.
 *
 * @return true when the file is written; false with kode_error() saying why (no file when nothing was heard).
 */
bool kode_ir_capture_stop(void);

/**
 * @brief Send every signal of a capture file in order, KODE_IR_FILE_GAP_MS apart.
 *
 * Blocks. The whole file is read first: if any line is wrong nothing is sent.
 * A raw signal longer than KODE_IR_FRAME_MAX_MS is not sent, and the send ends there.
 *
 * @param path "sd/..." or "flash/...".
 * @return true when all went out; false with kode_error() saying why.
 */
bool kode_ir_send_file(const char *path);

/* ---- NFC and RFID ---- */

/* 13.56 MHz tags. Calls take turns; a reader held from outside the standard layer is
 * waited for up to KODE_NFC_BUSY_MS, then the call fails. A call with a long wait holds
 * the reader, so a start, stop, emulation or profile call waits behind it. */

#define KODE_TAG_ID_MAX            32U   /**< Bytes of a tag's ID text, NUL included.          */
#define KODE_TAG_NAME_MAX          32U   /**< Bytes of a tag's model or protocol name, NUL included. */
#define KODE_NFC_TEXT_MAX          256U  /**< Bytes of an NFC text or link, NUL included.       */
#define KODE_NFC_TAG_DATA_MAX      255U  /**< Bytes of a text or link read from or written to a tag, NUL excluded. */
#define KODE_NFC_MESSAGE_MAX       491U  /**< Bytes of the longest message read from a tag or presented. */
#define KODE_NFC_PROFILES_MAX      8U    /**< Emulation profiles an app can add.               */
#define KODE_NFC_PROFILE_NAME_MAX  16U   /**< Bytes of a profile name, NUL included.           */
#define KODE_NFC_BUSY_MS           5000U /**< How long a call waits for the reader.            */

/* The NFC types a call takes; the words as text, any case, work the same. */
#define KODE_NFC_TEXT "text"  /**< A text a phone reads.                 */
#define KODE_NFC_URI  "uri"   /**< A link a phone opens.                 */
#define KODE_NFC_UID  "uid"   /**< A card clone for an access reader.    */

/** @brief One tag that was found. */
typedef struct {
    bool ok;                       /**< A tag was found.                                    */
    char id[KODE_TAG_ID_MAX];      /**< Its ID as hex bytes, "04:A2:3B:91".                  */
    char name[KODE_TAG_NAME_MAX];  /**< Its model, such as "Ultralight / NTAG (Type-2)".     */
} kode_tag_t;

/** @brief One record of a message; its pointers are into the message. */
typedef struct {
    bool           ok;        /**< The message has this record, and it is whole.             */
    const char    *kind;      /**< KODE_NFC_TEXT, KODE_NFC_URI, or "" for any other.         */
    const uint8_t *type;      /**< Its type, "text/vcard"; no NUL ends it.                   */
    uint32_t       type_len;  /**< Bytes of @c type.                                         */
    const char    *prefix;    /**< A link: what goes before @c data, "https://"; else "".    */
    const uint8_t *data;      /**< A link after @c prefix, a text in UTF-8, any other payload
                               *   whole; no NUL ends it.                                    */
    uint32_t       len;       /**< Bytes of @c data.                                         */
} kode_nfc_record_t;

/**
 * @brief Read a tag in the background: a task keeps looking, and every tag it finds is an "nfc_tag" event.
 *
 * A tag left on the antenna is heard once a second. Calls that read or write
 * still work meanwhile and wait up to half a second for their turn. A second
 * start does nothing and answers true.
 *
 * @return true when it runs; false with kode_error() saying why (the Dot is emulating a card).
 */
bool kode_nfc_scan_start(void);

/**
 * @brief End the background reading.
 *
 * Blocks until the task ends, up to about 5 seconds. A second stop made
 * while one waits fails.
 *
 * @return true when nothing runs any more; false with kode_error() saying why.
 */
bool kode_nfc_scan_stop(void);

/**
 * @brief Wait for a tag and say which one it is.
 *
 * Blocks for up to @p ms. Fails at once while the Dot emulates a card.
 *
 * @param ms Milliseconds to wait, or KODE_FOREVER; 0 looks for none.
 * @return The tag; ok false with kode_error() saying why when none was found.
 */
kode_tag_t kode_nfc_read_id(uint32_t ms);

/**
 * @brief Wait for a tag and read the text or the link it carries.
 *
 * Blocks for up to @p ms. Fails at once while the Dot emulates a card. The text
 * belongs to the calling task and is valid until its next kode_nfc_read(); it is never NULL.
 *
 * @param type KODE_NFC_TEXT or KODE_NFC_URI ("text" or "uri", any case): what the tag must carry.
 * @param ms   Milliseconds to wait, or KODE_FOREVER.
 * @return The text or link, at most KODE_NFC_TAG_DATA_MAX bytes; "" with
 *         kode_error() saying why on failure, also when the tag carries the
 *         other type, a longer message, or a card that cannot be read (a
 *         Mifare Classic).
 */
const char *kode_nfc_read(const char *type, uint32_t ms);

/**
 * @brief Wait for a tag and write a text or a link to it.
 *
 * Blocks for up to @p ms. Fails at once while the Dot emulates a card. Nothing is
 * written if it does not fit; a write that times out may have written part of the tag.
 *
 * @param type KODE_NFC_TEXT or KODE_NFC_URI ("text" or "uri", any case).
 * @param data At most KODE_NFC_TAG_DATA_MAX (255) bytes; a longer one is refused, never cut.
 * @param ms   Milliseconds to wait, or KODE_FOREVER.
 * @return true when written; false with kode_error() saying why.
 */
bool kode_nfc_write(const char *type, const char *data, uint32_t ms);

/**
 * @brief Wait for a tag and read its whole message: every record, as it is on the tag.
 *
 * Blocks for up to @p ms. Fails at once while the Dot emulates a card.
 * kode_nfc_record() says what is in it.
 *
 * @param buf Receives the message; untouched on failure.
 * @param cap Bytes of @p buf; KODE_NFC_MESSAGE_MAX holds any message a tag gives.
 * @param len Receives its bytes; 0 on failure.
 * @param ms  Milliseconds to wait, or KODE_FOREVER.
 * @return true when read; false with kode_error() saying why (the tag carries
 *         none, it does not fit @p cap, or the card cannot be read).
 */
bool kode_nfc_read_message(void *buf, uint32_t cap, uint32_t *len, uint32_t ms);

/**
 * @brief One record of a message.
 * @param message The message, from kode_nfc_read_message().
 * @param len     Its bytes.
 * @param index   Which, from 0.
 * @return The record, good while @p message is; ok false when there is none.
 */
kode_nfc_record_t kode_nfc_record(const void *message, uint32_t len, uint32_t index);

/**
 * @brief Present the Dot as the card of a profile until kode_nfc_emulate_stop().
 *
 * Returns once the card is up. A card already presented is replaced. Refused
 * while kode_nfc_scan_start() reads.
 *
 * @param profile A name given to kode_nfc_add_profile().
 * @return true when the card is up; false with kode_error() saying why.
 */
bool kode_nfc_emulate_start(const char *profile);

/**
 * @brief Stop presenting the card; returns once the reader is free again.
 * @return true when nothing is presented any more (also when none was); false with kode_error() saying why.
 */
bool kode_nfc_emulate_stop(void);

/**
 * @brief Name a card the Dot can present.
 *
 * A profile with the same name, in any case, is replaced. There are no profiles to begin with.
 *
 * @param name KODE_NFC_PROFILE_NAME_MAX - 1 bytes at most; any case.
 * @param type KODE_NFC_TEXT or KODE_NFC_URI: a tag a phone reads; KODE_NFC_UID: a card
 *             clone for an access reader. The words as text, any case, work the same.
 * @param data The text or link, 1 to KODE_NFC_TEXT_MAX - 1 bytes; or for "uid" the ID as 4 or 7 hex bytes, "04:A2:3B:91".
 * @return true when added; false with kode_error() saying why.
 */
bool kode_nfc_add_profile(const char *name, const char *type, const char *data);

/**
 * @brief Name a card the Dot can present that carries a ready-made message: a contact, a Wi-Fi network.
 *
 * As kode_nfc_add_profile(); the two share their names and their room.
 *
 * @param name    KODE_NFC_PROFILE_NAME_MAX - 1 bytes at most; any case.
 * @param message The message's records, without the tag's own framing; copied.
 * @param len     Its bytes, 1 to KODE_NFC_MESSAGE_MAX.
 * @return true when added; false with kode_error() saying why.
 */
bool kode_nfc_add_message_profile(const char *name, const void *message, uint32_t len);

/* 125 kHz tags (EM4100). Calls take turns; a front end held from outside the standard layer
 * is waited for up to KODE_RFID_BUSY_MS, then the call fails. A call with a long wait holds
 * the front end, so an emulation call waits behind it. */

#define KODE_RFID_BUSY_MS  5000U  /**< How long a call waits for the LF front end.  */

/**
 * @brief Wait for an EM4100 tag and say which one it is.
 *
 * Blocks for up to @p ms. Fails at once while the Dot emulates a tag.
 *
 * @param ms Milliseconds to wait, or KODE_FOREVER; 0 looks for none.
 * @return The tag, its id as five hex bytes "01:02:03:04:05" and its name "EM4100";
 *         ok false with kode_error() saying why when none was found.
 */
kode_tag_t kode_rfid_read_id(uint32_t ms);

/**
 * @brief Write an ID onto a T5577 tag and read it back.
 *
 * Blocks for up to @p ms. Fails at once while the Dot emulates a tag.
 *
 * @param id Five hex bytes, "01:02:03:04:05"; ':', '-' and ' ' between them are optional.
 * @param ms Milliseconds the field stays up, one minute at most for any value; 0 writes none.
 * @return true when the tag read back the ID; false with kode_error() saying why.
 */
bool kode_rfid_write(const char *id, uint32_t ms);

/**
 * @brief Play an ID as an EM4100 tag until kode_rfid_emulate_stop().
 *
 * Returns once the tag plays. A tag already played is replaced.
 *
 * @param id Five hex bytes, "01:02:03:04:05".
 * @return true when the tag plays; false with kode_error() saying why.
 */
bool kode_rfid_emulate_start(const char *id);

/**
 * @brief Stop playing the tag; returns once the front end is free again.
 * @return true when nothing is played any more (also when none was); false with kode_error() saying why.
 */
bool kode_rfid_emulate_stop(void);

/* ---- Display brightness ---- */

/* The panel's level for as long as the app runs. It lives in the kode
 * component, so an app with no screen can set it and links no screen code. */

#define KODE_DISPLAY_BRIGHTNESS_MIN 5U    /**< The lowest lit brightness, per cent; 0 is dark. */
#define KODE_DISPLAY_BRIGHTNESS_MAX 100U  /**< The highest brightness, per cent.               */

/**
 * @brief Set the display's brightness.
 *
 * Never stored: the brightness the user chose comes back when the app ends.
 * 0 darkens the glass; the panel and the touch keep running, so a touch still
 * reads. Waits its turn when the system is busy, up to 100 ms.
 *
 * @param pct 0, or KODE_DISPLAY_BRIGHTNESS_MIN to KODE_DISPLAY_BRIGHTNESS_MAX per cent.
 * @return true when the level is on its way; false with kode_error() saying why.
 */
bool kode_display_set_brightness(uint8_t pct);

/** @brief How long kode_display_sleep() waits for the display, in ms. */
#define KODE_DISPLAY_SLEEP_BOUND_MS 2000U

/**
 * @brief Put the display to sleep, or wake it.
 *
 * Asleep, the panel and its link to the processor are off: the glass is dark
 * and the board draws less than at a brightness of 0, which leaves both
 * running. The touch keeps reading, so a touch event can be what wakes it.
 * On waking, the screen comes back as the app last left it, at the brightness
 * it had; what the app draws while it sleeps shows then.
 *
 * Waits until the display is as asked, up to KODE_DISPLAY_SLEEP_BOUND_MS: a
 * sleep waits for the screen to finish the frame it draws, up to 1.5 s, then
 * puts the panel to sleep and takes its link down. Already asleep, or already
 * awake, is true at once. One task at a time.
 *
 * @param sleep true to sleep, false to wake.
 * @return true when the display is as asked; false with kode_error() saying
 *         why: a screenshot is being read, the display did not answer in time.
 */
bool kode_display_sleep(bool sleep);

/* ---- Touch ---- */

/*
 * The finger on the glass, in glass pixels: 410 x 502, origin top-left, as
 * the touch panel reports it. Three events, each with the point in x and y:
 * touch_pressed when a finger lands, touch_moved while it slides and
 * touch_released when it lifts. A drag reports up to about 100 points a
 * second, so the moves are coalesced: at most one touch_moved of a stroke
 * waits for the listeners, and a newer point takes its place: a drag never
 * fills the queue, and the other events still arrive.
 *
 * Linking the touch panel links the display too, which brings the panel up at
 * boot: the touch controller shares the panel's supply and reset line.
 *
 * Nothing is asked of the touch panel until the first touch listener, wait or
 * kode_touch_read(); the points start then. With a screen on the glass a finger
 * gives both the screen's tap (kode_widget_was_pressed()) and these
 * events, which say nothing about what is under it.
 */

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "touch_pressed", naming the touch panel so the app links it. */
#define KODE_EVENT_TOUCH_PRESSED  kode_event_touch_pressed()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "touch_moved", naming the touch panel so the app links it. */
#define KODE_EVENT_TOUCH_MOVED    kode_event_touch_moved()
/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that listen, never used inside the SDK */
/** @brief "touch_released", naming the touch panel so the app links it. */
#define KODE_EVENT_TOUCH_RELEASED kode_event_touch_released()

/**
 * @brief The touch panel's event name for a finger that lands; what KODE_EVENT_TOUCH_PRESSED calls.
 * @return "touch_pressed".
 */
const char *kode_event_touch_pressed(void);

/**
 * @brief The touch panel's event name for a finger that slides; what KODE_EVENT_TOUCH_MOVED calls.
 * @return "touch_moved".
 */
const char *kode_event_touch_moved(void);

/**
 * @brief The touch panel's event name for a finger that lifts; what KODE_EVENT_TOUCH_RELEASED calls.
 * @return "touch_released".
 */
const char *kode_event_touch_released(void);

/**
 * @brief Whether a finger is on the glass, and where.
 *
 * The first call asks for the touch panel's reports, so it reads no finger
 * until the panel reports one after that. Starts the layer's Active Object,
 * as the first event call does.
 *
 * @param x Receives the finger's x while one is down; untouched otherwise. May be NULL.
 * @param y Receives the finger's y while one is down; untouched otherwise. May be NULL.
 * @return true while a finger is down; false when none is, and when refused
 *         (kode_error() tells the two apart).
 */
bool kode_touch_read(int16_t *x, int16_t *y);

/* ---- Screen ---- */

/* The app keeps up to KODE_SCREENS_MAX screens and shows one at a time. A
 * screen kode_screen_make() builds is kept, with its widgets and what they
 * say, until kode_screen_remove(); kode_screen_show() switches between them.
 * Every add goes to the screen being built: the one made last, or the one
 * kode_screen_edit() names, shown or not; once that screen is removed an add
 * fails, "no screen is being built". kode_screen_new() is the short way for
 * one screen at a time: it shows a new screen in place of the one it made
 * before.
 * A screen has its title at the top, or none, and its
 * widgets under it in the order they are added, in the middle of the glass.
 * The less a screen holds, the bigger it is drawn: one widget as big as the
 * glass allows, two or three as big lines, four or more as rows. A screen that
 * holds a canvas or an image draws its other widgets at one size, so the room
 * a canvas is promised holds.
 * Widgets added before any screen is made go on one with no title, on the glass. A call
 * checks what it is given, hands the screen a copy and returns; while the
 * screen is behind it waits up to KODE_SCREEN_BUSY_MS, after any screen calls
 * of other tasks ahead of it, so a wait can be longer. The calls live in the
 * kode_screen component: an app that draws adds it to its REQUIRES, and one
 * that does not links none of it. Not available in the kodeOS image.
 * When the cell is critical on battery, before the board switches itself off,
 * a notice covers the screen until a tap closes it or a cable comes. */

#define KODE_NODE_POSITION_MAX 4096U /**< The farthest a placed widget is put from the glass's corner, px. */
#define KODE_WIDGETS_MAX      32U    /**< Widgets on one screen.                              */
#define KODE_WIDGET_TEXT_MAX  128U   /**< Bytes of a title or a widget's text, NUL included.  */
#define KODE_SCREEN_BUSY_MS   2000U  /**< How long a call waits while the screen is behind.   */
#define KODE_VALUE_NUMBER_MAX 10U    /**< Bytes of a value's number, NUL included.            */
#define KODE_VALUE_UNIT_MAX   16U    /**< Bytes of a value's unit, NUL included.              */
#define KODE_BUTTON_LABEL_MAX 32U    /**< Bytes of a button's label, NUL included.            */
#define KODE_LIST_ROWS_MAX    32U    /**< Rows of one list.                                   */

#define KODE_SCREENS_MAX      16U    /**< Screens kept at once.                               */
#define KODE_FRAME_CHANGES_MAX 512U  /**< Property changes one frame carries; one more sends them ahead.
                                          Of them, 288 texts across every kept screen: one screen's
                                          KODE_WIDGETS_MAX widgets and KODE_STAGE_NODES_MAX stage nodes;
                                          one more text sends them ahead too. */
#define KODE_FRAME_HOLD_MS    100U   /**< How long after a wait the waiter's changes still wait for the next frame. */

/** @brief A node of a kept screen: the screen itself or one of its widgets, 0 for none. */
typedef uint32_t kode_node_t;

/** @brief A kept screen, 0 for none. */
typedef uint32_t kode_screen_t;

/** @brief A widget of a kept screen, 0 for none; valid until its screen is removed. */
typedef uint32_t kode_widget_t;

/**
 * @brief Put a new screen on the glass in place of the one the last kode_screen_new() made.
 *
 * The new screen is the one being built. A screen kode_screen_make() built
 * is never removed by this call: it stays kept, and the glass leaves it.
 *
 * @param title The header's title, at most KODE_WIDGET_TEXT_MAX - 1 bytes;
 *              NULL or "" for a screen with no header.
 * @return true when the screen is on its way; false with kode_error() saying
 *         why, also "no memory for the screen's stage (<n> bytes)" when PSRAM
 *         has no room for its stage's holder, which every screen takes, with
 *         or without stage nodes, or had none for the glass, the screens'
 *         engine or a slot's screen when the screen started, and "no memory
 *         for the screen's widgets (<n> bytes)" when it has none for its
 *         widgets' block.
 */
bool kode_screen_new(const char *title);

/**
 * @brief Build a screen and keep it, not shown; it becomes the screen being built.
 * @param title The header's title, at most KODE_WIDGET_TEXT_MAX - 1 bytes;
 *              NULL or "" for a screen with no header.
 * @return The screen; 0 with kode_error() saying why, also when the app keeps
 *         KODE_SCREENS_MAX already or there is no memory for one: "no memory
 *         for the screen's stage (<n> bytes)" when PSRAM has no room for its
 *         stage's holder, which every screen takes, with or without stage
 *         nodes, or had none for the glass, the screens' engine or a slot's
 *         screen when the screen started, and "no memory for the screen's
 *         widgets (<n> bytes)" when it has none for its widgets' block.
 */
kode_screen_t kode_screen_make(const char *title);

/**
 * @brief Make a kept screen the screen being built again: the next adds go to it.
 * @param s A kept screen.
 * @return true when it is; false with kode_error() saying why ("no such
 *         screen" for one that was removed).
 */
bool kode_screen_edit(kode_screen_t s);

/**
 * @brief Put a kept screen on the glass.
 *
 * The screen it replaces stays kept as it was left, its widgets and what they
 * say. A finger resting on a button of the screen left behind is no tap.
 * Waits for a free slot and the screen's queue in turn, each up to
 * KODE_SCREEN_BUSY_MS: at worst twice that.
 *
 * @param s A kept screen.
 * @return true when the screen is on its way; false with kode_error() saying
 *         why ("no such screen" for one that was removed).
 */
bool kode_screen_show(kode_screen_t s);

/**
 * @brief Let a kept screen go: its widgets, their pixels and its memory.
 *
 * Its handle and its widgets' handles name nothing afterwards. When it was
 * the screen being built, no screen is, until the next kode_screen_make(),
 * kode_screen_new() or kode_screen_edit().
 *
 * @param s A kept screen, not the one on the glass.
 * @return true when it is on its way out; false with kode_error() saying why
 *         ("no such screen", or "the screen is on the glass").
 */
bool kode_screen_remove(kode_screen_t s);

/**
 * @brief Wait for the next frame; the time since the frame before.
 *
 * Call it once in the app's loop. From the app's first call on, a widget's
 * property changes - its text, value, colour, visibility, layer, position and size -
 * that the loop's task makes within KODE_FRAME_HOLD_MS of its last wait
 * wait for the frame: those made between two waits reach the glass
 * together, sent at the next wait, and a property changed twice keeps the
 * last. A change another task makes, a listener's, or one the loop's task
 * makes KODE_FRAME_HOLD_MS or more after its last wait, goes at once with
 * the ones waiting. Making, adding, showing and removing a screen or a
 * widget, and drawing on a canvas, never wait, and the changes waiting go
 * ahead of them. The change past KODE_FRAME_CHANGES_MAX in one frame, or
 * the text past 288, sends the ones before it ahead. A loop that makes a change within
 * KODE_FRAME_HOLD_MS of its wait and never waits again has stopped: that
 * change waits for the next request that goes at once.
 *
 * Frames fall on the panel's refreshes, 59.4 a second, and two answers
 * never fall in one refresh: a loop that keeps up is answered at every
 * refresh, and one that misses a refresh, or waits again after a pause, at
 * the next, also while the glass sleeps. The answer comes once the frame is
 * built, while the display draws it: the loop's next step runs beside the
 * drawing, and its changes reach the frame after. A screen whose frames
 * take longer than a refresh is answered every second, third or fourth
 * refresh instead, the same length each time, and back at every refresh once
 * its frames fit again; one frame that takes longer costs one refresh.
 *
 * A frame the screen could not show leaves the last one on the glass; the
 * wait still answers, and sets kode_error() to why, once for each such
 * refusal: the frames after it that the same refusal keeps off the glass say
 * nothing more. A frame the screen could not build is told by the answer
 * for that frame; one the display could not draw, by the next answer. A
 * refused change is told before a refused frame, which waits for the next
 * answer; of two of one kind, the newer is told. An
 * app that never waits finds each refusal in the log, once.
 *
 * @return The seconds since the frame before the one this wait returns for,
 *         never 0 for a frame, also for one not shown; one refresh for the
 *         app's first wait; 0 with kode_error() saying why ("the screen is
 *         busy").
 */
float kode_screen_wait_frame(void);

/**
 * @brief Show or hide a widget or a stage node.
 *
 * A hidden widget takes no room and is not drawn; the screen is laid out
 * again with the widgets that are seen. It keeps what it says and its
 * handle, and a hidden button cannot be tapped. A hidden stage node is not
 * drawn, nor are the nodes under it.
 *
 * @param n       A widget or a stage node of a kept screen.
 * @param visible true to show it, false to hide it.
 * @return true when the screen has it on its way; false with kode_error()
 *         saying why ("no such widget", "no such stage node", or "a screen
 *         has no visibility").
 */
bool kode_node_set_visible(kode_node_t n, bool visible);

/**
 * @brief Put a widget in front of or behind the others.
 *
 * A higher layer is in front; widgets of one layer stand in the order they
 * were added. The first layer of every widget is 0. A layer orders the placed
 * widgets among themselves and the laid-out widgets among themselves: a placed
 * widget (see kode_node_set_position()) draws over the laid-out ones. Stage
 * nodes are ordered among themselves, all under the widgets.
 *
 * @param n     A widget or a stage node of a kept screen.
 * @param layer Its layer, any value.
 * @return true when the screen has it on its way; false with kode_error()
 *         saying why ("no such widget", "no such stage node", or "a screen
 *         has no layer").
 */
bool kode_node_set_layer(kode_node_t n, int32_t layer);

/**
 * @brief Take a node off its screen for good.
 *
 * A widget's handle names nothing afterwards and its place is not used
 * again on that screen; the other widgets keep theirs. A canvas's or an
 * image's pixels go with it. A stage node takes the nodes under it along, and
 * a sprite's pixels go with the last node that shows them. Given a screen,
 * this is kode_screen_remove(). It never waits for a frame (see
 * kode_screen_wait_frame()).
 *
 * @param n A widget or a stage node of a kept screen, or a kept screen not on the glass.
 * @return true when it is on its way out; false with kode_error() saying why
 *         ("no such widget", "no such stage node", "no such screen" or "the
 *         screen is on the glass").
 */
bool kode_node_remove(kode_node_t n);

/**
 * @brief Call @p fn when the node sends @p signal.
 *
 * A signal is one of the node's events: KODE_EVENT_NODE_PRESSED,
 * KODE_EVENT_NODE_CHANGED and KODE_EVENT_NODE_SELECTED for a widget,
 * KODE_EVENT_SCREEN_SHOWN and KODE_EVENT_SCREEN_HIDDEN for a screen,
 * KODE_EVENT_NODE_TOUCHED for a stage node of any kind but a group or a
 * line, the words in any case.
 *
 * KODE_EVENT_NODE_TOUCHED, "node_touched", is a finger landing on the glass:
 * the landing alone, not its travel and not its lift, from a thumb or
 * injected alike. It goes to the front-most stage node of the screen on the
 * glass drawn in the pixel under the point, after the point is brought
 * back from glass pixels to stage pixels by the fit that puts a smaller
 * stage on the glass; a point beside a smaller stage's picture touches
 * nothing. These widgets take the touch first, and then no node hears it: a
 * button, a switch, a slider, a list, a value, a progress bar and a text
 * shown as a number, named or not. A text shown as words, the title, an
 * icon, a picture and a canvas widget pass it to the stage. The system's
 * notices over the screen take it too, and so do the compass's page and a
 * glass gone dark, which the finger only wakes. A node at opacity 0 still
 * takes it where it would be drawn: an invisible touch area. Any other node
 * that is not drawn is passed through: hidden, under a hidden parent, with
 * no area (scaled to 0) or off the stage. A group is never touched itself:
 * connect its children. A line is never touched: a touch finds what lies
 * under it. A circle is found in the whole square box around it. A sprite or
 * a label turned by an angle that is no quarter turn is found in the box
 * around its turned picture.
 *
 * @p fn runs in the listener task, as a kode_listener_t, after the event's
 * own listeners, with the node in the event's node. KODE_EVENT_NODE_TOUCHED
 * also carries the landing in the event's x and y, in glass pixels, the
 * point the touch events give for that landing, on a smaller stage too; every
 * other signal has x and y at 0. A node holds one
 * listener per signal: connecting another takes its place. The connection
 * goes with the node, removed or its screen removed (a group removed takes
 * its children's), and an event still queued for it then reaches nobody. A
 * connection takes no place of the KODE_LISTENERS_MAX.
 *
 * @param n      A widget of a kept screen, a kept screen, or a stage node.
 * @param signal The signal's event name.
 * @param fn     The listener.
 * @return true when connected; false with kode_error() saying why ("no such
 *         widget", "no such screen", "no such stage node", "listener is
 *         NULL", "signal is NULL", "unknown signal '<as typed>'", "a widget
 *         does not send '<signal>'", "a screen does not send '<signal>'",
 *         "a stage node does not send '<signal>'", "a group is not
 *         touched: connect its children" or "a line is not touched").
 */
bool kode_node_connect(kode_node_t n, const char *signal, kode_listener_t fn);

/**
 * @brief Stop calling the listener connected to @p signal of the node; a call already running finishes.
 *
 * @param n      A widget of a kept screen, a kept screen, or a stage node.
 * @param signal The signal's event name, as connected.
 * @return true when it was connected; false with kode_error() saying why
 *         ("no listener is connected to '<signal>' of this node", or a
 *         refusal of kode_node_connect()).
 */
bool kode_node_disconnect(kode_node_t n, const char *signal);

/**
 * @brief Place a widget by hand.
 *
 * The widget leaves the layout and stays where it is put: its top-left
 * corner at (@p x, @p y) in glass pixels, the glass being 410 by 502. The
 * others are laid out as if it were not there and it does not count when the
 * look picks their size. It is drawn at one size, the face a screen with a
 * canvas or an image gives (see kode_node_set_size()). The position is kept
 * as a float and drawn rounded to the nearest pixel. A placed widget draws
 * over the laid-out ones; kode_node_set_layer() orders it among the placed ones.
 *
 * A stage node's position is in stage pixels, any finite number, kept as
 * given: its top-left corner, a circle's centre, a line's first end; under a
 * parent, counted from the parent's. With a stage smaller than the glass
 * (kode_screen_set_stage_size()) the two grids differ.
 *
 * @param n A widget or a stage node of a kept screen.
 * @param x Left edge, glass pixels, within plus or minus KODE_NODE_POSITION_MAX;
 *          a stage node's, stage pixels.
 * @param y Top edge, likewise.
 * @return true when the screen has it on its way; false with kode_error()
 *         saying why ("no such widget", "no such stage node", "a screen has
 *         no position", "a position is a number" or "a position is within
 *         KODE_NODE_POSITION_MAX pixels of the corner", which a stage node
 *         never is told).
 */
bool kode_node_set_position(kode_node_t n, float x, float y);

/**
 * @brief Move a placed widget or a stage node by a distance, so a speed times a step adds up.
 *
 * @param n  A placed widget, or a stage node: from (0, 0) until it is placed.
 * @param dx Pixels to the right; negative to the left.
 * @param dy Pixels down; negative up.
 * @return true when the screen has it on its way; false with kode_error()
 *         saying why ("this widget is laid out" before its first
 *         kode_node_set_position(), or the reasons of that call).
 */
bool kode_node_move(kode_node_t n, float dx, float dy);

/**
 * @brief Where a placed widget or a stage node stands: its left edge, a circle's centre, a line's first end.
 * @param n A placed widget, or a stage node.
 * @return The x last set, fractions included, a stage node's 0 until it is
 *         placed; 0 with kode_error() saying why when the widget is laid out
 *         or the handle names no node.
 */
float kode_node_get_x(kode_node_t n);

/**
 * @brief Where a placed widget or a stage node stands: its top edge, a circle's centre, a line's first end.
 * @param n A placed widget, or a stage node.
 * @return The y last set, as kode_node_get_x().
 */
float kode_node_get_y(kode_node_t n);

/**
 * @brief Give a placed widget a width and a height, in glass pixels, rounded.
 *
 * Without a call a placed widget takes the room its content needs. On the
 * stage, a rectangle's size is in stage pixels, 0 or more, not rounded, and a
 * line's is where its other end lies from its first, either sign; a sprite,
 * a circle and a group have no size to set.
 *
 * @param n A placed widget, a rectangle or a line.
 * @param w Width, 1 to KODE_NODE_POSITION_MAX; a rectangle's, stage pixels,
 *          0 or more; a line's run across, any finite number.
 * @param h Height, likewise; a rectangle's 0 or more; a line's run down, any finite number.
 * @return true when the screen has it on its way; false with kode_error()
 *         saying why ("this widget is laid out", "no such widget",
 *         "a screen has no size", "a size is a number from 1 to
 *         KODE_NODE_POSITION_MAX", "a size is a finite number", "a
 *         rectangle's size is 0 or more" or "a circle has no size of its own").
 */
bool kode_node_set_size(kode_node_t n, float w, float h);

/**
 * @brief Add a line of text under the last widget of the screen being built; a long one wraps.
 *
 * A number that stands by itself in the text is drawn in yellow; digits a
 * letter or an underscore touches, as in `IO8`, `GPIO_8` or a serial, are
 * not. Alone on its screen, a text of the form `name: number` or
 * `name: number unit`, or one made only of digits, spaces and `% + - . / :`,
 * is drawn as that number, as kode_screen_add_value() draws one; when the
 * number is too wide for the screen, as a date with its time is, the text
 * stays a sentence.
 *
 * @param text At most KODE_WIDGET_TEXT_MAX - 1 bytes; copied.
 * @return The widget; 0 with kode_error() saying why, also when the screen
 *         already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_text(const char *text);

/**
 * @brief Add a value: a number in the biggest face that fits, its unit beside it.
 *
 * The kit has three faces for a number. The biggest draws digits, a space and
 * `%`; the next those and `+ - . / :`; the smallest draws digits and a space,
 * and any other character comes out in the kit's title face, smaller. Alone
 * on its screen a number is tried in the biggest first, with one or two other
 * widgets in the next, and on any other screen it is drawn in the smallest.
 * It takes the first of them that has all its characters and fits the
 * screen's width with its unit beside it. When none does, the unit goes under
 * the number in the smallest; a number too wide for that face by itself is
 * clipped.
 *
 * @param number At most KODE_VALUE_NUMBER_MAX - 1 bytes; copied.
 * @param unit   At most KODE_VALUE_UNIT_MAX - 1 bytes; copied. NULL for none.
 * @return The widget; 0 with kode_error() saying why, also when the screen
 *         already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_value(const char *number, const char *unit);

/**
 * @brief Add a button: a yellow pill with the label on it.
 * @param label At most KODE_BUTTON_LABEL_MAX - 1 bytes; copied. One too long
 *              for the pill ends in dots. Another button of the screen may
 *              not spell it the same apart from ASCII case.
 * @return The widget; 0 with kode_error() saying why, also when the screen
 *         already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_button(const char *label);

/**
 * @brief Add a switch: its label and a toggle a tap turns on or off.
 *
 * Alone on its screen the label stands over a big toggle; with one or two
 * other widgets the label is on the left and the toggle on the right; among
 * more, and on a screen with a canvas or an image, it is a row. A tap
 * anywhere on it flips it and sends KODE_EVENT_NODE_CHANGED with its new
 * value, 1 for on and 0 for off; kode_widget_get_value() reads it. The label
 * does not change and the switch keeps the kit's colours.
 *
 * @param label At most KODE_WIDGET_TEXT_MAX - 1 bytes; copied.
 * @param on    true to start on.
 * @return The widget; 0 with kode_error() saying why, also when the screen
 *         already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_switch(const char *label, bool on);

/**
 * @brief Add a slider: its label, its number and a level a finger drags between two ends.
 *
 * Alone on its screen the label stands over a big number and a big level;
 * with one or two other widgets the label is on the left and the number on
 * the right, over the level; among more, and on a screen with a canvas or an
 * image, it is a row: the label, the number, then a short level at its end. A
 * drag sends KODE_EVENT_NODE_CHANGED each time the whole number under the
 * finger changes, with that number; kode_widget_get_value() reads it. The
 * label does not change and the slider keeps the kit's colours.
 *
 * @param label At most KODE_WIDGET_TEXT_MAX - 1 bytes; copied. NULL or ""
 *              draws no label and keeps its room.
 * @param min   The lowest value.
 * @param max   The highest; more than @p min.
 * @param value The first value; one past an end starts at that end.
 * @return The widget; 0 with kode_error() saying why ("min must be less than
 *         max"), also when the screen already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_slider(const char *label, int32_t min, int32_t max, int32_t value);

/**
 * @brief Add a progress bar: its label and how far a value is between two ends, in per cent over a bar.
 *
 * Alone on its screen the label stands over a big per cent and the bar; with
 * one or two other widgets the label is on the left and the per cent on the
 * right, over the bar; among more, and on a screen with a canvas or an image,
 * it is a row with both over a bar along its foot. It starts at @p min;
 * kode_widget_set_value() moves it. A finger does nothing to it and it sends
 * no signal. The label does not change and the bar keeps the kit's colours.
 *
 * @param label At most KODE_WIDGET_TEXT_MAX - 1 bytes; copied. NULL or ""
 *              draws no label and keeps its room.
 * @param min The lowest value: 0 %.
 * @param max The highest: 100 %; more than @p min.
 * @return The widget; 0 with kode_error() saying why ("min must be less than
 *         max"), also when the screen already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_progress(const char *label, int32_t min, int32_t max);

/**
 * @brief Add a list: rows of text a finger chooses one of.
 *
 * Alone on its screen the list fills it and scrolls; with one or two other
 * widgets three rows show at a time; among more, and on a screen with a
 * canvas or an image, it is one row with the chosen row's text between two
 * chevrons that step to the row before or after; until a row is chosen it
 * shows the first row's text dimmed, and a chevron then chooses. The chosen
 * row is yellow.
 * A tap on a row chooses it and sends KODE_EVENT_NODE_SELECTED with its
 * number, the first row being 0; a finger that travels more than 16 px
 * scrolls the list and chooses nothing. kode_widget_get_value() reads the
 * chosen row, -1 before any. Rows are added with kode_widget_add_row().
 *
 * @return The widget, with no rows; 0 with kode_error() saying why, also
 *         when the screen already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_list(void);

/**
 * @brief Add a row at the end of a list.
 *
 * @param list A list of a kept screen.
 * @param text At most KODE_WIDGET_TEXT_MAX - 1 bytes; copied. One too long
 *             for its row ends in dots.
 * @return true when the row is on its way; false with kode_error() saying why
 *         ("no such widget", "this widget is not a list", "text is NULL",
 *         "text is too long", or "a list holds at most 32 rows").
 */
bool kode_widget_add_row(kode_widget_t list, const char *text);

/**
 * @brief Add an icon: one of the kit's line glyphs, bare, in the kit's light grey.
 *
 * It is drawn at the largest size the kit draws its glyph up to the room it
 * has: 96 px alone on its screen, 72 with one or two other widgets, 52 among
 * more and on a screen with a canvas or an image, in a slot of a row's
 * height. It takes no touch, sends no signal and has no text, colour or
 * value of its own.
 *
 * @param name The glyph's name, one of the kit's glyph names
 *             (components/kui/core/src/kui_glyph_names.c, written by the kit's
 *             tools/glyphgen.py), such as "wifi", "bt" or "power".
 * @return The widget; 0 with kode_error() saying why ("no such icon: <name>"),
 *         also when the screen already holds KODE_WIDGETS_MAX.
 */
kode_widget_t kode_screen_add_icon(const char *name);

/**
 * @brief Set a widget's value: a switch's on (any number but 0) or off (0); a
 *        slider's or a progress bar's number, held between its ends; a list's
 *        chosen row, held between -1 (none) and its last.
 *
 * The screen shows it as kode_widget_set_text() changes go, waiting for the
 * frame when the app waits for frames. It sends no signal.
 * kode_widget_get_value() answers it at once, and then follows the values
 * the screen applies, the app's and a finger's, in the screen's order.
 *
 * @param w     A switch, a slider, a progress bar or a list of a kept screen.
 * @param value The value.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such widget", or "this widget has no value").
 */
bool kode_widget_set_value(kode_widget_t w, int32_t value);

/**
 * @brief A widget's value: a switch's 1 for on and 0 for off; a slider's or a progress bar's
 *        number; a list's chosen row, from 0, or -1 before any.
 *
 * It is the value the app set with kode_widget_set_value() until the screen
 * applies another value, the app's or a finger's; the copy follows the
 * screen's order, so once the screen has applied everything sent it is the
 * value on the glass.
 *
 * @param w A switch, a slider, a progress bar or a list of a kept screen.
 * @return The value; 0 with kode_error() saying why ("no such widget", or
 *         "this widget has no value").
 */
int32_t kode_widget_get_value(kode_widget_t w);

/**
 * @brief Change what a text widget says, or a value's number, printf style.
 *
 * The text is at most KODE_WIDGET_TEXT_MAX - 1 bytes, and a value's number
 * at most KODE_VALUE_NUMBER_MAX - 1. A button's label does not change.
 *
 * @param p   A widget of a kept screen.
 * @param fmt The format of the text.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such widget" for a widget of a removed screen).
 */
bool kode_widget_set_text(kode_widget_t p, const char *fmt, ...) KODE_PRINTF_FORMAT(2, 3);

/**
 * @brief Paint a widget: a button's fill, a text's letters or a value's number.
 *
 * A button keeps its label readable: dark letters on a light fill, light ones
 * on a dark fill, and it still greys while a finger holds it. A text is drawn
 * whole in its colour, its numbers too. The colour stays
 * until its screen is removed. A canvas or an image has no colour of its own.
 *
 * @param p     A widget of a kept screen.
 * @param color The colour, such as KODE_BLUE or kode_rgb(r, g, b); the top byte is ignored.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such widget" for a widget of a removed screen).
 */
bool kode_widget_set_color(kode_widget_t p, kode_color_t color);

/**
 * @brief Whether a button was tapped since the last ask.
 *
 * Like kode_button_was_pressed(): taps between two asks are one answer, and
 * the first ask counts from the moment the button was added. A press that
 * travelled more than a tap's radius is no tap.
 *
 * @param w A button of a kept screen.
 * @return true when it was tapped; false when not, or when @p w is not a
 *         button of a kept screen (kode_error() says so: "no such
 *         widget", or "this widget is not a button").
 */
bool kode_widget_was_pressed(kode_widget_t w);

/* ---- Canvas ---- */

/* A canvas is a widget with pixels of its own: (0, 0) is its top-left corner.
 * It is any size up to the whole glass (header and all); one larger than the
 * screen's body that stays laid out is clipped by the body. The draw
 * calls run in the caller's task, clip to the canvas and show what was drawn
 * within a frame; draw over the old frame, as clearing first can show a blank
 * one. They fail, with kode_error() saying why, for a canvas of a removed screen.
 * A canvas starts black and lasts until its screen is removed. */

#define KODE_CANVAS_WIDTH_MAX  410U  /**< Width of the glass: the full-screen canvas.          */
#define KODE_CANVAS_HEIGHT_MAX 502U  /**< Height of the glass.                                 */
#define KODE_CANVAS_BODY_W     346U  /**< Widest canvas among the widgets.                     */
#define KODE_CANVAS_BODY_H_TITLE 264U /**< Tallest among the widgets of a screen with a title.  */
#define KODE_CANVAS_BODY_H_BARE  422U /**< Tallest among the widgets of a screen with no header. */
#define KODE_CANVAS_MAX        4U    /**< Canvases on one screen.                              */
#define KODE_IMAGE_MAX         4U    /**< Images on one screen.                                */
#define KODE_DRAW_RANGE        ((int32_t)32767)  /**< Largest coordinate, size or radius, either way. */

/** @brief A canvas of a kept screen, 0 for none. */
typedef uint32_t kode_canvas_t;

/** @brief Where text sits on its x. */
typedef enum {
    KODE_ALIGN_LEFT = 0,  /**< x is the text's left edge.  */
    KODE_ALIGN_CENTER,    /**< x is the text's middle.     */
    KODE_ALIGN_RIGHT      /**< x is the text's right edge. */
} kode_align_t;

/**
 * @brief Add a canvas under the screen's last widget.
 * @param width  1 to KODE_CANVAS_WIDTH_MAX.
 * @param height 1 to KODE_CANVAS_HEIGHT_MAX.
 * @return The canvas; 0 with kode_error() saying why, also when the screen
 *         already holds KODE_WIDGETS_MAX widgets or KODE_CANVAS_MAX canvases.
 */
kode_canvas_t kode_screen_add_canvas(uint32_t width, uint32_t height);

/**
 * @brief Fill the whole canvas.
 * @param c     A canvas of a kept screen.
 * @param color The colour, such as KODE_BLUE; the top byte is ignored.
 * @return true when drawn; false with kode_error() saying why.
 */
bool kode_canvas_fill(kode_canvas_t c, kode_color_t color);

/**
 * @brief Set one pixel; one off the canvas is skipped.
 * @param c     A canvas of a kept screen.
 * @param x     Column.
 * @param y     Row.
 * @param color The colour.
 * @return true when drawn; false with kode_error() saying why, also when a
 *         coordinate is beyond KODE_DRAW_RANGE.
 */
bool kode_draw_pixel(kode_canvas_t c, int32_t x, int32_t y, kode_color_t color);

/**
 * @brief Draw a line from (x0, y0) to (x1, y1), one pixel wide.
 *
 * Only the part on the canvas shows. Where the line is half way between two
 * pixels it takes the one further along from (x0, y0).
 *
 * @param c     A canvas of a kept screen.
 * @param x0    First point's column.
 * @param y0    First point's row.
 * @param x1    Last point's column.
 * @param y1    Last point's row.
 * @param color The colour.
 * @return true when drawn; false as kode_draw_pixel().
 */
bool kode_draw_line(kode_canvas_t c, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                    kode_color_t color);

/**
 * @brief Draw a rectangle's one-pixel outline, its top-left corner at (x, y).
 * @param c     A canvas of a kept screen.
 * @param x     Left column.
 * @param y     Top row.
 * @param w     Width in pixels; 0 draws nothing.
 * @param h     Height in pixels; 0 draws nothing.
 * @param color The colour.
 * @return true when drawn; false as kode_draw_pixel(), also for a negative
 *         width or height.
 */
bool kode_draw_rect(kode_canvas_t c, int32_t x, int32_t y, int32_t w, int32_t h,
                    kode_color_t color);

/**
 * @brief Fill a rectangle, its top-left corner at (x, y).
 * @param c     A canvas of a kept screen.
 * @param x     Left column.
 * @param y     Top row.
 * @param w     Width in pixels; 0 draws nothing.
 * @param h     Height in pixels; 0 draws nothing.
 * @param color The colour.
 * @return true when drawn; false as kode_draw_rect().
 */
bool kode_fill_rect(kode_canvas_t c, int32_t x, int32_t y, int32_t w, int32_t h,
                    kode_color_t color);

/**
 * @brief Draw a circle's one-pixel outline around (x, y).
 * @param c     A canvas of a kept screen.
 * @param x     Centre column.
 * @param y     Centre row.
 * @param r     Radius in pixels; 0 is one pixel.
 * @param color The colour.
 * @return true when drawn; false as kode_draw_pixel(), also for a negative
 *         radius.
 */
bool kode_draw_circle(kode_canvas_t c, int32_t x, int32_t y, int32_t r, kode_color_t color);

/**
 * @brief Fill the disc of radius @p r around (x, y).
 * @param c     A canvas of a kept screen.
 * @param x     Centre column.
 * @param y     Centre row.
 * @param r     Radius in pixels; 0 is one pixel.
 * @param color The colour.
 * @return true when drawn; false as kode_draw_circle().
 */
bool kode_fill_circle(kode_canvas_t c, int32_t x, int32_t y, int32_t r, kode_color_t color);

/**
 * @brief Write a line of text on a canvas, in the kit's body font.
 *
 * The screen draws the text and the call returns once it has, so a shape
 * drawn after the call lands on top of the text. A new line in @p text ('\n')
 * starts the next line under the last, lined up as the first is. Only the
 * part on the canvas shows. The font has ASCII, the middle dot and the degree
 * sign. Waits for a free slot, the screen's queue and the drawing in turn, each
 * up to KODE_SCREEN_BUSY_MS: at worst about three times that.
 *
 * @param c     A canvas of a kept screen.
 * @param x     Column of the text's left edge, middle or right edge, by @p align.
 * @param y     Row of the top of the first line.
 * @param text  At most KODE_WIDGET_TEXT_MAX - 1 bytes; copied.
 * @param color The colour, such as KODE_WHITE; the top byte is ignored.
 * @param align Where @p x sits on each line.
 * @return true when the text is drawn; false with kode_error() saying why,
 *         also when a coordinate is beyond KODE_DRAW_RANGE, "the text could not
 *         be drawn" when the screen dropped it, and "the screen is busy" when
 *         it was not drawn in time (it may still appear).
 */
bool kode_draw_text(kode_canvas_t c, int32_t x, int32_t y, const char *text, kode_color_t color,
                    kode_align_t align);

/**
 * @brief Draw a PNG file on a canvas, blending its transparency.
 *
 * Reads and decodes the file in the caller's task, which waits for it; then
 * draws it with its top-left corner at (x, y), only the part on the canvas
 * showing. Handles gray, gray and alpha, RGB, palette and RGBA PNGs of 1 to 16
 * bits that are not interlaced, no wider than KODE_CANVAS_WIDTH_MAX or taller
 * than KODE_CANVAS_HEIGHT_MAX.
 *
 * @param c    A canvas of a kept screen.
 * @param x    Column of the picture's left edge.
 * @param y    Row of its top edge.
 * @param path "sd/..." or "flash/...".
 * @return true when drawn; false with kode_error() saying why: the file's own
 *         error, "<path>: not a PNG", "<path>: too big for the glass (WxH)"
 *         with the picture's size, "<path>: damaged PNG", "<path>: interlaced
 *         PNGs are not supported", "<path>: out of memory", or a stale canvas.
 */
bool kode_draw_png(kode_canvas_t c, int32_t x, int32_t y, const char *path);

/**
 * @brief Copy a block of pixels the app already holds onto a canvas.
 *
 * The pixels are RGB565, as the glass takes them (red in the top five bits,
 * green in six, blue in the low five), and replace what is there: no
 * transparency. The top-left one lands at (x, y) and only the part on the
 * canvas shows. They are copied before the call returns, so the buffer can be
 * written again at once.
 *
 * @param c         A canvas of a kept screen.
 * @param x         Column of the block's left edge.
 * @param y         Row of its top edge.
 * @param w         Width in pixels; 0 draws nothing.
 * @param h         Height in pixels; 0 draws nothing.
 * @param rgb565    @p h rows of @p w pixels, top to bottom, not NULL.
 * @param stride_px Pixels from the start of a row to the start of the next, at
 *                  least @p w; those past @p w are not read.
 * @return true when drawn; false as kode_draw_rect(), also for a NULL buffer
 *         or a stride under the width.
 */
bool kode_draw_pixels(kode_canvas_t c, int32_t x, int32_t y, int32_t w, int32_t h,
                      const uint16_t *rgb565, size_t stride_px);

/* ---- Image ---- */

/**
 * @brief Add a PNG file to the screen as a picture under the last widget.
 *
 * Reads and decodes the file in the caller's task, which waits for it. It
 * is no bigger than the glass (KODE_CANVAS_WIDTH_MAX by KODE_CANVAS_HEIGHT_MAX),
 * as a canvas is; transparency shows the screen. The same PNGs as
 * kode_draw_png().
 *
 * @param path "sd/..." or "flash/...".
 * @return The widget; 0 with kode_error() saying why, as kode_draw_png() does
 *         for the file, also when the screen already holds KODE_WIDGETS_MAX
 *         widgets or KODE_IMAGE_MAX images, or the picture is the wrong size.
 */
kode_widget_t kode_screen_add_image(const char *path);

/* ---- Stage ---- */

/* A screen's stage is a picture behind its widgets, drawn by the chip's pixel
 * accelerator: sprites, rectangles, circles, lines, labels, canvases and
 * groups, placed by
 * hand in stage pixels, as floats, so a speed times kode_screen_wait_frame()'s
 * answer adds up. A node is added to the screen being built, as a widget is,
 * and a screen with one has a stage, under every widget, whose first layer is
 * the screen's background colour (kode_screen_set_background()). A node's
 * position is its top-left corner, a circle's its centre and a line's its
 * first end; a new node stands at (0, 0). Scale, mirror and turn keep the
 * node's centre still. A higher layer is in front; nodes of one layer draw in
 * the order they were made. Nothing farther than 8192 stage pixels from the
 * stage's corner is drawn. kode_node_set_position(), kode_node_move(),
 * kode_node_get_x(), kode_node_get_y(), kode_node_set_size(),
 * kode_node_set_visible(), kode_node_set_layer() and kode_node_remove() take a
 * stage node too; the calls below take only stage nodes. Each refuses at the
 * call what the stage cannot draw. A node's properties wait for the frame as
 * a widget's do (see kode_screen_wait_frame()); adding and removing never
 * wait. A finger landing on a node, but a group or a line, sends its
 * KODE_EVENT_NODE_TOUCHED (see kode_node_connect()). A frame holds two accelerator passes a node: a node
 * scaled or cut past the accelerator's side takes more, so a stage near
 * KODE_STAGE_NODES_MAX nodes, or a smaller stage, may ask more than a frame
 * holds; that frame is not shown and kode_screen_wait_frame() says "the stage
 * draws more passes than a frame holds". */

#define KODE_STAGE_NODES_MAX 256U /**< Stage nodes on one screen. */

/** @brief A sprite of a kept screen's stage, 0 for none; valid until it or its screen is removed. */
typedef uint32_t kode_sprite_t;

/** @brief A rectangle, a circle or a line of a kept screen's stage, 0 for none; valid likewise. */
typedef uint32_t kode_shape_t;

/** @brief A group of a kept screen's stage, 0 for none; valid likewise. */
typedef uint32_t kode_group_t;

/** @brief A label of a kept screen's stage, 0 for none; valid likewise. */
typedef uint32_t kode_label_t;

/**
 * @brief Add a PNG file to the stage as a sprite, at its own size.
 *
 * Reads and decodes the file in the caller's task, which waits for it. A file
 * a node of any kept screen already shows is not read again: the sprites of
 * one path share its pixels until the last of them goes. A picture with no
 * transparency takes 2 bytes a pixel, any other 4. The same PNGs as
 * kode_draw_png(), at most the glass's size.
 *
 * @param path "sd/..." or "flash/...".
 * @return The sprite; 0 with kode_error() saying why, as kode_draw_png() does
 *         for the file, "<path>: out of memory (<n> bytes)", also "a stage
 *         holds 256 nodes at most" or "no screen is being built".
 */
kode_sprite_t kode_screen_add_sprite(const char *path);

/**
 * @brief Show another PNG file in a sprite; the file it shows already changes nothing.
 *
 * Read and decoded as kode_screen_add_sprite() reads one, and shared by its
 * path the same way. The sprite keeps its position, scale, mirror, turn,
 * layer, opacity, parent, connections and frames: the picture given is cut
 * into the same columns and rows and shows the same frame, and its size is
 * a frame's of it. The picture changes as a node is added, not with the
 * frame. A refusal leaves the picture the sprite had.
 *
 * A file no sprite shows any more is read and decoded again, which takes
 * about a frame's time for a small picture. Pictures a sprite changes between
 * during play go in one sheet instead, shown with kode_sprite_set_frames()
 * and kode_sprite_set_frame(), which read no file.
 *
 * A sheet cut otherwise takes three calls: kode_sprite_set_frames() with 1
 * and 1, this one, then kode_sprite_set_frames() with its cut. A frame drawn
 * between the last two shows the whole sheet, so hide the sprite across the
 * three (kode_node_set_visible()), or give the sheets one sprite shows the
 * same cut.
 *
 * @param s    A sprite.
 * @param path "sd/..." or "flash/...".
 * @return true when the change is on its way, or the sprite shows @p path;
 *         false with kode_error() saying why, as kode_screen_add_sprite()
 *         does for the file ("path is NULL", "<path>: out of memory (<n>
 *         bytes)", "<path> is <w> x <h>: a sprite is 1 to 502 pixels a
 *         side"), also "<path> is <w> x <h>: it does not cut into the
 *         sprite's <c> x <r> frames", "the screens hold 64 textures at most",
 *         "no such stage node", "this stage node is not a sprite", "a screen
 *         is no sprite", "a widget is no sprite" or "the screen is busy".
 */
bool kode_sprite_set_image(kode_sprite_t s, const char *path);

/**
 * @brief Cut a sprite's picture into equal frames and show the first.
 *
 * Frame 0 is the top-left one; they count left to right and then down, so
 * a strip of four across is frames 0 to 3. The sprite's own size is a
 * frame's: its position, scale, mirror, turn and a finger landing on it
 * follow the frame, and no pixel of another frame shows. 1 x 1 is the whole
 * picture, as kode_screen_add_sprite() shows it. Sprites of one file keep
 * sharing its pixels; each has its own frames. The pictures a sprite changes
 * between during play (a paddle's two colours, a heart full and empty) go in
 * one sheet: kode_sprite_set_frame() then changes the picture with no file
 * read, where kode_sprite_set_image() reads one.
 *
 * @param s       A sprite.
 * @param columns Frames across, 1 or more, dividing the picture's width.
 * @param rows    Frames down, 1 or more, dividing its height.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("a sprite's columns and rows are 1 or more", "a picture of
 *         <w> x <h> does not cut into <c> x <r> equal frames", "no such stage
 *         node", "this stage node is not a sprite", "a screen is no sprite",
 *         "a widget is no sprite" or "the screen is busy").
 */
bool kode_sprite_set_frames(kode_sprite_t s, uint32_t columns, uint32_t rows);

/**
 * @brief Show one of a sprite's frames (kode_sprite_set_frames()).
 *
 * One property change, which waits for the frame as a position does; no
 * picture is read again. A changed frame is drawn in the next frame; the
 * frame shown already draws nothing.
 *
 * @param s     A sprite.
 * @param frame From 0, left to right and then down, below columns times rows.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("frame <f> is past the sprite's last, <n>", "no such stage
 *         node", "this stage node is not a sprite", "a screen is no sprite",
 *         "a widget is no sprite" or "the screen is busy").
 */
bool kode_sprite_set_frame(kode_sprite_t s, uint32_t frame);

/**
 * @brief Add a filled rectangle to the stage.
 * @param w Width, stage pixels, 0 or more; 0 draws nothing.
 * @param h Height, likewise.
 * @param c The colour, such as KODE_BLUE or kode_rgb(r, g, b); the top byte is ignored.
 * @return The rectangle; 0 with kode_error() saying why ("a size is a finite
 *         number, 0 or more", "a stage holds 256 nodes at most", "no screen
 *         is being built" or "the screen is busy").
 */
kode_shape_t kode_screen_add_rect(float w, float h, kode_color_t c);

/**
 * @brief Add a filled circle to the stage; its position is its centre.
 *
 * Scaled by two different scales it is an ellipse.
 *
 * @param r The radius, stage pixels, 0 or more; 0 draws nothing.
 * @param c The colour.
 * @return The circle; 0 with kode_error() saying why ("a radius is a finite
 *         number, 0 or more", or as kode_screen_add_rect()).
 */
kode_shape_t kode_screen_add_circle(float r, kode_color_t c);

/**
 * @brief Add a line one pixel wide to the stage, from its position to its position plus (dx, dy).
 * @param dx Stage pixels across to its other end; negative to the left.
 * @param dy Stage pixels down; negative up.
 * @param c  The colour.
 * @return The line; 0 with kode_error() saying why ("a line's run is a finite
 *         number", or as kode_screen_add_rect()).
 */
kode_shape_t kode_screen_add_line(float dx, float dy, kode_color_t c);

/**
 * @brief Add a group to the stage: it draws nothing, and moves and hides the nodes under it.
 * @return The group; 0 with kode_error() saying why, as kode_screen_add_rect().
 */
kode_group_t kode_screen_add_group(void);

/**
 * @brief Add a label to the stage: a text in the kit's body face, in the
 *        light grey the interface writes its words in, 0xDED7CD.
 *
 * A new-line starts a line under the last; nothing wraps. A text of more
 * than 32 lines is cut after the 32nd, which ends in dots. The label's
 * position is where its first line starts, at the line's top; a glyph that
 * reaches left of it or above it still draws. An empty text draws nothing. A
 * label takes a colour (kode_node_set_color()), a scale, a turn by any angle,
 * a mirror and an opacity. Scaled, turned or mirrored, it keeps the centre
 * of the box its ink covers still, so a new text that changes that box moves
 * where its text starts. A text wider or taller than 502 pixels is refused
 * at the frame, as kode_label_set_text() says.
 *
 * @param text The text, at most 127 bytes; "" for none yet.
 * @return The label; 0 with kode_error() saying why ("text is NULL", "text
 *         is too long (127 bytes at most)", "out of memory (128 bytes)", or
 *         as kode_screen_add_rect()).
 */
kode_label_t kode_screen_add_label(const char *text);

/**
 * @brief Give a label a new text, printf-style; the text it shows already changes nothing.
 *
 * Formatted in the caller's task; the new text waits for the frame as a
 * widget's does. A text whose lines are wider or taller than 502 pixels, or
 * one no memory is free for, is refused at the frame, and the label keeps
 * what it showed. The next kode_screen_wait_frame() says which ("a label's
 * text was not drawn: its mask of <n> bytes is wider or taller than 502
 * pixels", or "a label's text was not drawn: no memory was free for its mask
 * of <n> bytes"; another refusal heard with it is said at the next wait,
 * one at a time), and
 * the next text set on any label is posted even when it is the same.
 *
 * @param l   A label.
 * @param fmt A printf format.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("format is NULL", "text is too long (127 bytes at most)", "no
 *         such stage node", "this stage node is not a label", "a screen is no
 *         label" or "kode_widget_set_text() changes a widget's text").
 */
bool kode_label_set_text(kode_label_t l, const char *fmt, ...) KODE_PRINTF_FORMAT(2, 3);

/**
 * @brief Add a canvas to the stage: pixels the draw calls take, as a widget
 *        canvas's. It starts black.
 *
 * kode_draw_*() take its handle and never wait for a frame. What is drawn is
 * copied into the next frame once; a canvas left alone costs no copy. It is
 * no widget: a finger on it is its KODE_EVENT_NODE_TOUCHED, as any stage
 * node's. It takes w * h * 2 bytes of PSRAM.
 *
 * @param w Width, 1 to KODE_CANVAS_WIDTH_MAX.
 * @param h Height, 1 to KODE_CANVAS_HEIGHT_MAX.
 * @return The canvas; 0 with kode_error() saying why ("a stage canvas is 1 to
 *         410 wide and 1 to 502 high", "out of memory (<n> bytes)", or as
 *         kode_screen_add_rect()).
 */
kode_canvas_t kode_screen_add_stage_canvas(uint32_t w, uint32_t h);

/**
 * @brief Give the stage of the screen being built a size smaller than the glass.
 *
 * The stage is drawn scaled up by the largest scale in sixteenths that fits
 * it on the glass, in the middle; the glass's own size scales by one. The
 * nodes keep their positions in stage pixels, so they move on the glass with
 * the scale. Widgets stay in glass pixels.
 *
 * @param w Width, 1 to KODE_CANVAS_WIDTH_MAX; 0 with @p h 0 for the glass's size.
 * @param h Height, 1 to KODE_CANVAS_HEIGHT_MAX; 0 with @p w 0 likewise.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("a stage is 1 to 410 wide and 1 to 502 high, or 0 x 0 for the
 *         glass", or "no screen is being built").
 */
bool kode_screen_set_stage_size(uint32_t w, uint32_t h);

/**
 * @brief Put a stage node under another, or back on the stage.
 *
 * A child's position counts from its parent's, and it is hidden while its
 * parent is; it does not take its parent's scale, turn or opacity. Removing a
 * parent removes the nodes under it.
 *
 * A node set under a refused part of the screen (the wait said "the screen
 * refused part of what it shows: ...") is a refused part with it, with every
 * node under it, and stays one wherever it is set afterwards; removing it,
 * or the refused part it was set under, frees it.
 *
 * @param n      A stage node.
 * @param parent A stage node of the same screen, not @p n or one under it; 0 for the stage.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", "a widget has no parent", "the parent is
 *         no node of this screen's stage" or "a node cannot go under itself").
 */
bool kode_node_set_parent(kode_node_t n, kode_node_t parent);

/**
 * @brief Scale a stage node about its centre, across and down by themselves.
 *
 * A scale of 0 on either axis draws nothing; the node is still there. A
 * scale under one sixteenth draws nothing either. The mirror flips a node,
 * not a negative scale.
 *
 * @param n  A stage node.
 * @param sx Scale across, 0 to 16; 1 for its own size.
 * @param sy Scale down, likewise.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", "a widget has no scale" or "a scale is
 *         a finite number from 0 to 16").
 */
bool kode_node_set_scale(kode_node_t n, float sx, float sy);

/**
 * @brief Put a stage node with the centre of its box at a point, and keep it
 *        there: a label's new text or a new size moves it so the centre
 *        stays (a scale or a turn keeps the centre by itself), and its speed
 *        carries the centre with it.
 *
 * kode_node_set_position() ends it. A label's box is its ink's, known once
 * its text is drawn: a text set just before is centred all the same. A
 * circle's position is its centre already.
 *
 * @param n A stage node with a box: any but a group.
 * @param x The centre across, in stage pixels.
 * @param y The centre down.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", "a widget has no centre", "a screen has
 *         no centre", "a group has no box to centre" or "a centre is a finite
 *         number").
 */
bool kode_node_set_centre(kode_node_t n, float x, float y);

/**
 * @brief Flip a stage node about its centre.
 * @param n      A stage node.
 * @param across true to flip it left for right.
 * @param down   true to flip it top for bottom.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", or "a widget has no mirror").
 */
bool kode_node_set_mirror(kode_node_t n, bool across, bool down);

/**
 * @brief Turn a stage node about its centre, clockwise.
 *
 * A sprite or a label turns by any angle. A rectangle, a circle, a line or a
 * stage canvas turns by the nearest quarter turn. A group draws nothing, and its children do not turn
 * with it.
 *
 * @param n       A stage node.
 * @param degrees The angle, any finite number; 360 is a whole turn.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", "a widget has no turn" or "a turn is a
 *         finite number of degrees").
 */
bool kode_node_set_turn(kode_node_t n, float degrees);

/**
 * @brief Make a stage node see-through.
 * @param n       A stage node.
 * @param opacity 0, which draws nothing yet still takes a touch where the node would be drawn (an invisible touch area), to 255, whole.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", or "a widget has no opacity").
 */
bool kode_node_set_opacity(kode_node_t n, uint8_t opacity);

/**
 * @brief Paint a rectangle, a circle, a line or a label.
 * @param n A shape or a label of a kept screen's stage.
 * @param c The colour, such as KODE_BLUE or kode_rgb(r, g, b); the top byte is ignored.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", "a sprite has no colour", "a group has
 *         no colour", "a canvas has no colour", or "kode_widget_set_color()
 *         paints a widget").
 */
bool kode_node_set_color(kode_node_t n, kode_color_t c);

/* ---- Games ---- */

/* Motion lives in the screen: a node given a speed, or moved by the pad,
 * goes on moving by itself, stepped once a frame by the seconds really gone,
 * never more than 50 ms at once, so a game covers the same distance at any
 * frame rate. Frames are drawn only while something moves, animates, sparks
 * or shakes; a still stage costs nothing. Speeds are in stage pixels a
 * second.
 *
 * The questions (kode_node_touches(), kode_node_is_off_screen(),
 * kode_node_bounce_off(), a crowd's) and kode_node_get_x() answer from where
 * the nodes are now: what the calling task set with kode_node_set_position(),
 * kode_node_set_speed(), kode_node_remove() or kode_crowd_spawn() is counted
 * at once, before any frame is drawn. A meeting is looked for along both
 * nodes' last steps, so a fast node never passes through a thin one between
 * two frames. A circle scaled the same both ways meets as a circle; every
 * other node as its box after its scale, turned to the nearest quarter. A
 * sprite given a hit box (kode_sprite_set_hit_box()) meets with that box
 * alone; the edges, kode_node_is_off_screen() and a crowd's copy leaving the
 * stage still go by its whole picture. A label's box is its ink's, known once
 * its text is drawn. A group covers nothing.
 *
 * With kode_screen_wait_frame() in use, the motion is stepped with the frame
 * that carries the loop's own changes, so a frame never shows one without
 * the other. */

#define KODE_STAGE_SPARKS_MAX 16U  /**< Of a screen's KODE_STAGE_NODES_MAX nodes, the ones its sparks keep:
                                        a stage holds KODE_STAGE_NODES_MAX - KODE_STAGE_SPARKS_MAX of its own. */
#define KODE_BURST_SPARKS     8U   /**< The sparks one kode_screen_burst() throws. */
#define KODE_ANIMATE_MAX      1000.0f /**< The most frames a second kode_sprite_animate() takes. */

/** @brief A crowd of a kept screen's stage: a group of copies of one picture, 0 for none; valid likewise. */
typedef uint32_t kode_crowd_t;

/**
 * @brief Set a stage node moving: it goes on by itself, a frame at a time.
 * @param n A stage node.
 * @param x Speed across, stage pixels a second; negative to the left.
 * @param y Speed down, likewise; negative up. (0, 0) stops it.
 * @return true when it moves so; false with kode_error() saying why ("no
 *         such stage node", "a widget does not move by itself" or "a speed
 *         is a finite number").
 */
bool kode_node_set_speed(kode_node_t n, float x, float y);

/**
 * @brief A stage node's speed across now: the one kode_node_set_speed() gave
 *        it, turned back by any bounce since; the pad's is not counted.
 * @param n A stage node.
 * @return Stage pixels a second, negative to the left; 0 for a node given
 *         none, and 0 with kode_error() saying why ("no such stage node" or
 *         "a widget does not move by itself").
 */
float kode_node_get_speed_x(kode_node_t n);

/**
 * @brief A stage node's speed down now, as kode_node_get_speed_x().
 * @param n A stage node.
 * @return Stage pixels a second, negative up; 0 as kode_node_get_speed_x().
 */
float kode_node_get_speed_y(kode_node_t n);

/**
 * @brief Let the pad move a stage node while it is held, on top of its own speed.
 *
 * Left and right move it across at @p x, up and down at @p y; both held at
 * once on one axis cancel. Held on a diagonal with @p x and @p y equal, it
 * goes as fast as along a straight line.
 *
 * @param n A stage node.
 * @param x Speed across while left or right is held, stage pixels a second, 0 or more; 0 ignores them.
 * @param y Speed down while up or down is held, likewise. (0, 0) ends it.
 * @return true when it moves so; false with kode_error() saying why ("no
 *         such stage node", "a widget does not move by itself" or "a pad's
 *         speed is a finite number, 0 or more").
 */
bool kode_node_move_with_pad(kode_node_t n, float x, float y);

/**
 * @brief Keep a stage node's box on the stage: it stops at the edges and
 *        keeps its speed. Takes the place of kode_node_bounce_on_edges().
 * @param n A stage node.
 * @return true; false with kode_error() saying why ("no such stage node" or
 *         "a widget does not move by itself").
 */
bool kode_node_stay_on_screen(kode_node_t n);

/**
 * @brief Bounce a stage node on the stage's edges: its box stops at them and
 *        its speed turns back inward. Takes the place of kode_node_stay_on_screen().
 * @param n A stage node.
 * @return true; false with kode_error() saying why, as kode_node_stay_on_screen().
 */
bool kode_node_bounce_on_edges(kode_node_t n);

/**
 * @brief Whether no part of a stage node's box is on the stage.
 * @param n A stage node.
 * @return true when none is, and with kode_error() saying why for a handle
 *         that names no stage node ("no such stage node").
 */
bool kode_node_is_off_screen(kode_node_t n);

/**
 * @brief Whether two stage nodes of one screen touch: both shown, and
 *        overlapping now or anywhere along their last steps.
 * @param a A stage node.
 * @param b Another of the same stage.
 * @return true when they touch; false, with kode_error() saying why for a
 *         handle that names no stage node ("no such stage node", "the two
 *         nodes are on different stages").
 */
bool kode_node_touches(kode_node_t a, kode_node_t b);

/**
 * @brief Give a sprite a smaller (or larger) box to meet others with than its
 *        picture: what kode_node_touches(), kode_crowd_touched_by() and
 *        kode_node_bounce_off() use for it.
 *
 * It is in the picture's own pixels, one frame's, from the frame's top-left,
 * and follows the sprite's mirror, scale and turn as the drawing does. The
 * stage's edges (kode_node_stay_on_screen(), kode_node_bounce_on_edges()),
 * kode_node_is_off_screen() and a crowd's copy leaving the stage go by the
 * whole picture still, so what stays on the glass is what is drawn. A crowd's
 * copy keeps its hit box when it goes back and comes out again.
 *
 * @param s A sprite.
 * @param x The box's left, in the frame's pixels.
 * @param y Its top.
 * @param w Its width; 0 with @p h 0 gives the whole picture back.
 * @param h Its height.
 * @return true; false with kode_error() saying why ("no such stage node",
 *         "this stage node is not a sprite" or "a hit box is finite, its
 *         width and height 0 or more").
 */
bool kode_sprite_set_hit_box(kode_sprite_t s, float x, float y, float w, float h);

/**
 * @brief Bounce a stage node off another it reached: its speed turns back
 *        on the side it met, and it is put clear of the other, which stays
 *        as it is. The same meeting answers true once.
 *
 * Two circles turn back along the line between their centres.
 *
 * @param a The stage node that bounces.
 * @param b The one it bounces off.
 * @return true when @p a reached @p b and bounced; false, with kode_error()
 *         saying why, as kode_node_touches().
 */
bool kode_node_bounce_off(kode_node_t a, kode_node_t b);

/**
 * @brief Go round a sprite's frames (kode_sprite_set_frames()) by itself,
 *        from the one it shows, back to frame 0 after the last.
 * @param s          A sprite.
 * @param per_second Frames a second, 0 to KODE_ANIMATE_MAX; 0 stops it at the frame it shows.
 * @return true; false with kode_error() saying why ("no such stage node",
 *         "this stage node is not a sprite" or "a rate is 0 to 1000 frames a second").
 */
bool kode_sprite_animate(kode_sprite_t s, float per_second);

/**
 * @brief Play a sprite's frames once: shown at frame 0, each frame shown for
 *        its time, then hidden at the end of the last, where it stops.
 *
 * Called again, even half way, it starts over from frame 0. A
 * kode_sprite_animate() after it goes round instead, with no end; a
 * kode_node_set_visible() or kode_sprite_set_frame() leaves it playing.
 *
 * @param s          A sprite.
 * @param per_second Frames a second, more than 0 and KODE_ANIMATE_MAX at most.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no such stage node", "this stage node is not a sprite" or "a
 *         rate to play once is more than 0 and 1000 at most frames a second").
 */
bool kode_sprite_play_once(kode_sprite_t s, float per_second);

/**
 * @brief Add a crowd to the stage: a group of copies of one PNG file,
 *        hidden until kode_crowd_spawn() brings one out.
 *
 * The file is read once, as kode_screen_add_sprite() reads it, and every
 * copy shares its pixels. A copy is a sprite: every sprite and node call
 * takes it, kode_node_remove() puts it back in the crowd, and a copy that has
 * been on the stage and leaves it goes back by itself. Removing the crowd
 * removes its copies. The crowd and its copies count against the stage's
 * nodes.
 *
 * @param path "sd/..." or "flash/...".
 * @param most How many copies, 1 or more.
 * @return The crowd; 0 with kode_error() saying why, as
 *         kode_screen_add_sprite() does, also "a crowd holds 1 copy or more"
 *         or "a stage holds 240 nodes at most".
 */
kode_crowd_t kode_screen_add_crowd(const char *path, uint32_t most);

/**
 * @brief Cut every copy of a crowd into frames, as kode_sprite_set_frames()
 *        cuts a sprite: the copies out now, at frame 0, and each copy as it
 *        comes out. A copy's own kode_sprite_set_frames() holds for its time
 *        out; the next time it comes out it has the crowd's again.
 * @param c       A crowd.
 * @param columns Frames across the picture, 1 or more; with @p rows 1 and 1, the whole picture.
 * @param rows    Frames down, 1 or more.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("a sprite's columns and rows are 1 or more", "a picture of
 *         <w> x <h> does not cut into <c> x <r> equal frames", "no such stage
 *         node" or "this stage node is not a crowd").
 */
bool kode_crowd_set_frames(kode_crowd_t c, uint32_t columns, uint32_t rows);

/**
 * @brief Go round every copy's frames by itself, as kode_sprite_animate()
 *        does a sprite's: the copies out now, from the frame each shows, and
 *        each copy as it comes out, from frame 0. A copy's own
 *        kode_sprite_animate() holds for its time out.
 * @param c          A crowd.
 * @param per_second Frames a second, 0 to KODE_ANIMATE_MAX; 0 stops them at the frame each shows.
 * @return true; false with kode_error() saying why ("no such stage node",
 *         "this stage node is not a crowd" or "a rate is 0 to 1000 frames a second").
 */
bool kode_crowd_animate(kode_crowd_t c, float per_second);

/**
 * @brief Put every copy of a crowd that is out back in, as kode_node_remove()
 *        puts one: hidden and still, its handle naming nothing from then on.
 * @param c A crowd.
 * @return true, also when no copy was out; false with kode_error() saying
 *         why ("no such stage node" or "this stage node is not a crowd").
 */
bool kode_crowd_remove_all(kode_crowd_t c);

/**
 * @brief Bring a copy out of a crowd: still, shown, at a place, clean of
 *        what it did before (no speed, no pad, no edges, frame 0, its own
 *        scale, no turn, no mirror, whole), cut and going round its frames
 *        as its crowd says (kode_crowd_set_frames(), kode_crowd_animate()).
 * @param c A crowd.
 * @param x Where across, from the crowd's position.
 * @param y Where down.
 * @return The copy; 0 with kode_error() saying why ("every copy of the crowd
 *         is out", "no such stage node", "this stage node is not a crowd" or
 *         "the screen is busy").
 */
kode_sprite_t kode_crowd_spawn(kode_crowd_t c, float x, float y);

/**
 * @brief The first copy out of a crowd that touches a node (kode_node_touches()).
 * @param c A crowd.
 * @param n A stage node of the same stage.
 * @return The copy; 0 for none, and with kode_error() saying why for a
 *         handle that names no crowd or no stage node.
 */
kode_sprite_t kode_crowd_touched_by(kode_crowd_t c, kode_node_t n);

/**
 * @brief Bounce a node off the first copy out of a crowd it reached (kode_node_bounce_off()).
 * @param a The stage node that bounces.
 * @param c A crowd of the same stage.
 * @return The copy it bounced off; 0 for none, and with kode_error() saying
 *         why for a handle that names no crowd or no stage node.
 */
kode_sprite_t kode_crowd_bounce_off(kode_node_t a, kode_crowd_t c);

/**
 * @brief Throw KODE_BURST_SPARKS sparks out of a point of the stage of the
 *        screen being built; they fly out, shrink, fade and go in under half
 *        a second, in front of every node. With KODE_STAGE_SPARKS_MAX in the
 *        air already, the newest are dropped.
 * @param x     The point across, stage pixels.
 * @param y     The point down.
 * @param color Their colour, such as KODE_YELLOW; the top byte is ignored.
 * @return true when they are on their way; false with kode_error() saying why
 *         ("a point is a finite number", "no screen is being built" or "the
 *         screen is busy").
 */
bool kode_screen_burst(float x, float y, kode_color_t color);

/**
 * @brief Throw KODE_BURST_SPARKS sparks out of the middle of a stage node as
 *        it is drawn (a sprite, a shape, a label, a crowd's copy), its
 *        parents, scales and turn counted, as kode_screen_burst() throws
 *        them out of a point. The middle is read once, when called: the node
 *        may be removed or come out again on the next line.
 * @param n     A stage node of any kept screen; its own stage gets the sparks.
 * @param color Their colour, such as KODE_YELLOW; the top byte is ignored.
 * @return true when they are on their way; false with kode_error() saying why,
 *         and no spark thrown ("no such stage node" for 0, a widget, a
 *         removed node or a copy back in its crowd, or "the screen is busy").
 */
bool kode_screen_burst_from(kode_node_t n, kode_color_t color);

/**
 * @brief Knock the stage of the screen being built: every node shakes to and
 *        fro for a fifth of a second, the background still.
 * @return true when it is on its way; false with kode_error() saying why
 *         ("no screen is being built" or "the screen is busy").
 */
bool kode_screen_shake(void);

/* ---- Background ---- */

/**
 * @brief Set the colour behind the screen being built.
 *
 * It is behind every widget and is no widget: the widgets keep their colours
 * and the layout does not count it. A picture the screen had is taken away.
 * Each screen keeps its own. It is also the first layer of the screen's
 * stage, made now or later; a screen with no stage makes none for it.
 *
 * @param color The colour, such as KODE_BLUE or kode_rgb(r, g, b); the top byte is ignored.
 * @return true when the change is on its way; false with kode_error() saying
 *         why ("no screen is being built" once it was removed, or "the screen
 *         is busy", when nothing changed and the call may be made again).
 */
bool kode_screen_set_background(kode_color_t color);

/**
 * @brief Set a PNG file as the picture behind the screen being built.
 *
 * Reads and decodes the file in the caller's task, which waits for it. The
 * picture is the glass's size (KODE_CANVAS_WIDTH_MAX by KODE_CANVAS_HEIGHT_MAX)
 * or smaller. Every screen draws it one way: in the middle of the screen's
 * stage at its own size, over the screen's colour and under every node and
 * widget. The colour shows around a picture smaller than the stage and
 * through its transparency; the stage's edges cut one larger than a stage
 * made smaller (kode_screen_set_stage_size()). A picture of the glass's size
 * on a stage of the glass's size covers it. It is one texture, shared by its
 * path with the sprites of the same file, and counts one of the 64 textures
 * the screens hold. A picture the screen had is let go, and
 * kode_screen_set_background() takes it away. The same PNGs as kode_draw_png().
 *
 * @param path "sd/..." or "flash/...".
 * @return true when the change is on its way; false with kode_error() saying
 *         why, as kode_draw_png() does for the file, also when the picture is
 *         bigger than the glass, no screen is being built or the screens hold
 *         64 textures already.
 */
bool kode_screen_set_background_image(const char *path);

/* ---- JPEG ---- */

/* The chip's codec: a picture the size of the glass takes some 3 ms to compress
 * and 15 ms to decompress. Built with CONFIG_KODE_JPEG, which an app sets in its
 * sdkconfig.defaults. Pixels are RGB565, row after row, as kode_draw_pixels()
 * takes them, and neither they nor the JPEG need any alignment. Both calls
 * block; a second task waits its turn. */

#define KODE_JPEG_SIDE_MAX    16383U  /**< The longest side of a picture, pixels.       */
#define KODE_JPEG_QUALITY_MAX 100U    /**< The best quality, and the largest file.      */
#define KODE_JPEG_BYTES_MIN   1280U   /**< The least room an encode takes, bytes.       */

/**
 * @brief Compress a picture into a JPEG.
 *
 * The file needs its room in one block, and how large it is depends on the
 * picture: at quality 80, a photo takes about a quarter of a byte a pixel, and
 * noise three quarters of one.
 *
 * @param rgb565  The pixels, @p w * @p h of them.
 * @param w       Its width, 1 to KODE_JPEG_SIDE_MAX.
 * @param h       Its height, likewise.
 * @param quality 1 to KODE_JPEG_QUALITY_MAX.
 * @param jpeg    Receives the file; what it held is lost even when the call fails.
 * @param cap     Its room, KODE_JPEG_BYTES_MIN bytes or more.
 * @return The file's bytes; 0 with kode_error() saying why: it does not fit in
 *         @p cap, the codec is busy or not built.
 */
size_t kode_jpeg_encode(const uint16_t *rgb565, uint32_t w, uint32_t h, uint32_t quality, uint8_t *jpeg,
                        size_t cap);

/**
 * @brief Decompress a JPEG into a picture.
 *
 * Takes memory for the picture and the file once more while it lasts. The chip
 * decodes a whole baseline JPEG, gray or with its colours at 4:4:4, 4:2:2 or
 * 4:2:0, and no progressive one; a picture under 32 x 32 pixels may be refused.
 * A gray one comes out gray, in RGB565.
 *
 * @param jpeg   The file.
 * @param len    Its bytes.
 * @param rgb565 Receives the pixels; NULL with @p cap 0 to ask for the size alone.
 * @param cap    Its room, in pixels.
 * @param w      Receives the width, also when the picture does not fit; 0 when
 *               the file is not a JPEG. May be NULL.
 * @param h      Receives the height, likewise.
 * @return true when @p rgb565 holds the picture; false with kode_error() saying
 *         why: it does not fit in @p cap, it is not a JPEG the chip decodes, no
 *         memory, the codec is busy or not built.
 */
bool kode_jpeg_decode(const uint8_t *jpeg, size_t len, uint16_t *rgb565, size_t cap, uint32_t *w,
                      uint32_t *h);

#ifdef __cplusplus
}
#endif

#endif /* KODE_H_ */
