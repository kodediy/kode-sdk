/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_sys.h
 * @brief The system Active Objects' contract with an app's own AOs and tasks.
 */
#ifndef KODE_SYS_H_
#define KODE_SYS_H_

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "kode_defs.h"
#include "kode_log.h"
#include "kapp_desc.h"      /* KODE_APP_MANIFEST */
#include "kode_variables.h"
#include "kode_functions.h"
#include "kode_config.h"
#include "kapp_cat.h"
#include "kqp.h"
#include "kode_init.h"
#include "kode_http_off.h"   /* kode_http_off_t, KODE_HTTP_OFF_MAX */
#include "kode_http_header.h" /* kode_http_header_t, the HTTP calls' own headers */
#include "kode_haptic_step.h" /* kode_haptic_step_t, a step of a vibration */

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Commands
 *
 * A command posts to the device's owner, leaving the owner's command margin of
 * its queue free, and returns:
 *   KODE_OK            the owner's queue took it.
 *   KODE_NO_RESOURCES  the event pool is dry, or the owner's queue is within
 *                      the margin; nothing was posted, so call again later.
 *   anything else      the call's own refusal, named on it; nothing was posted.
 * The margin is KODE_SYS_CMD_MARGIN, or more for an owner that keeps slots for
 * inbound traffic of its own: AO_Net's commands stop above the slots inbound
 * MQTT keeps, so a loop of them never starves the messages. The audio settings
 * and the haptic plays keep one request pending at most instead, as each call
 * says, and so does a command that returns nothing: a call while one is
 * pending adds nothing. So any one command is safe in a loop: it is refused,
 * never QP's assert. Loops of several kinds to one owner share its slots.
 * What the owner then does shows in its log and in the events it publishes.
 * Safe from an AO and from any task.
 *
 * Stops: a command carries no caller, so a stop that is a command
 * (kode_sys_audio_record_stop(), kode_sys_haptic_stop()) ends what runs,
 * whoever started it. A stop that is a request takes @p me and ends only what
 * @p me opened (the stream's close, the emulations' stops).
 * ========================================================================= */

/* cppcheck-suppress misra-c2012-2.5 ; a limit for the apps that read it, never used inside the SDK */
/** @brief Slots a command leaves free in its owner's queue by default: half of the smallest, 8. */
#define KODE_SYS_CMD_MARGIN  KQP_CMD_MARGIN

/* ---- The status LED: to AO_LedMgr ---- */

/**
 * @brief Turn the LED on (last colour, or white) or off.
 * @param on true to light it, false to darken it.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_led_set(bool on);

/**
 * @brief Invert the LED.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_led_toggle(void);

/**
 * @brief Set the colour; (0,0,0) turns the LED off.
 * @param r Red component.
 * @param g Green component.
 * @param b Blue component.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_led_set_rgb(uint8_t r, uint8_t g, uint8_t b);

#define KODE_SYS_LED_MA_DEFAULT 5U   /**< Current of a colour of the LED until it is changed, mA. */
#define KODE_SYS_LED_MA_MAX     24U  /**< The most a colour of the LED takes, mA.                   */

/**
 * @brief Set the current of a colour of the LED at level 255, until the next
 *        call or the app's end.
 *
 * Every colour shown has it, those of the system included; a lit LED takes it
 * at once.
 *
 * @param ma 1 to KODE_SYS_LED_MA_MAX, mA; KODE_SYS_LED_MA_DEFAULT until the first call.
 * @return As the commands' rule above; KODE_DENIED outside the range.
 */
kode_status_t kode_sys_led_set_max_current(uint32_t ma);

/* ---- The screen: to AO_Display ---- */

#define KODE_SYS_SCREEN_BRIGHT_MIN 5U    /**< The lowest lit brightness, per cent; 0 is dark. */
#define KODE_SYS_SCREEN_BRIGHT_MAX 100U  /**< The highest brightness, per cent.               */

/**
 * @brief Set the panel's brightness for as long as the app runs.
 * @note Never stored: the user's own setting comes back when the app ends.
 *       0 darkens the glass and leaves the panel and the touch running.
 * @param pct 0, or KODE_SYS_SCREEN_BRIGHT_MIN to KODE_SYS_SCREEN_BRIGHT_MAX.
 * @return As the commands' rule above; KODE_DENIED for a level out of range.
 */
kode_status_t kode_sys_screen_brightness(uint8_t pct);

/**
 * @brief Put the display to sleep, or wake it.
 *
 * Asleep is the panel in sleep-in and its link to the processor down: the
 * glass is dark, nothing is drawn, and the touch keeps reporting. That is what
 * a brightness of 0 leaves running. The saving is the panel's and the link's
 * own draw.
 *
 * To sleep, AO_Display first asks whoever draws to stop, with
 * DISPLAY_PARK_SIG (DisplayParkEvt): a kscreen renderer answers in
 * kscreen_park(), one of the app's own with kode_sys_screen_parked(), and
 * neither draws again before DISPLAY_REPAINT_SIG. A renderer is whoever has
 * asked for the panel's state (display_state_request()) or flushed, drawn
 * yet or not. Every park carries a number, and only the answer that names
 * the park in hand settles the sleep: one that comes late, or never, leaves
 * the next sleep its own. The link goes down only after that answer, and a
 * renderer that gives none in KODE_LOWPOWER_GLYPHS_WAIT_MS leaves the glass
 * lit. To wake, the link and the panel come back, the brightness is the one
 * the glass had, and DISPLAY_REPAINT_SIG has the renderer paint it whole.
 *
 * Each call that returns KODE_OK ends in one DISPLAY_SLEEP_SIG (DisplaySleepEvt)
 * on the bus: KODE_OK when the glass is as asked, also when it already was;
 * otherwise the reason. A wake the panel refuses is tried again every
 * KODE_DISPLAY_RESTORE_RETRY_MS and answered when it works. With AO_LowPower
 * the board's rest has the glass first: a round takes it as it finds it, and
 * the AWAKE that ends the rest wakes it, with no DISPLAY_SLEEP_SIG of its own:
 * DISPLAY_REPAINT_SIG says the glass is back.
 *
 * @param sleep true to sleep, false to wake.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_screen_sleep(bool sleep);

/**
 * @brief Tell AO_Display the app's renderer has stopped drawing: the answer to DISPLAY_PARK_SIG.
 * @note For a renderer of the app's own. kscreen answers in kscreen_park().
 * @param seq The DisplayParkEvt's @c seq: each park is answered with its own.
 * @return As the commands' rule above; KODE_DENIED for a @p seq of 0, which no
 *         park carries.
 */
kode_status_t kode_sys_screen_parked(uint32_t seq);

/* ---- Infrared: to AO_Ir; without KODEOS_RADIO (the block is on the C5) AO_Ir refuses ----
 * The C5 link, for this command and the infrared requests below: one that
 * finds the link down is held while AO_Ir has AO_Radio bring it up, within its
 * own budget (a raw send its start, a capture its @p ms, the rest about 10 s);
 * a request past it is answered KODE_TIMEOUT. Once AO_Radio has said the link
 * will not come, one is answered KODE_DENIED at once until the link is up
 * again. The last-frame read never waits. */

/**
 * @brief Send one NEC frame.
 * @note AO_Ir drops a frame that finds more requests for the C5 held than it
 *       has room for (KODE_IR_DEFER_DEPTH), with a log line.
 * @param addr The address.
 * @param cmd  The command.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_ir_send_nec(uint16_t addr, uint16_t cmd);

/* ---- Audio: to AO_Audio. The speaker amplifier is the C5's: with another C5 image every call still returns KODE_OK and plays silence ---- */

/** @brief The lowest tone frequency, Hz. */
#define KODE_SYS_AUDIO_HZ_MIN  400U

/** @brief The highest tone frequency, Hz. */
#define KODE_SYS_AUDIO_HZ_MAX  3400U

/** @brief The loudest tone amplitude, per cent of full scale. */
#define KODE_SYS_AUDIO_AMP_MAX_PCT  100U

/**
 * @brief Emit one tone.
 * @param hz      KODE_SYS_AUDIO_HZ_MIN to KODE_SYS_AUDIO_HZ_MAX, snapped to the nearest frequency the board's detector uses.
 * @param ms      How long to hold it.
 * @param amp_pct Peak amplitude, 1 to KODE_SYS_AUDIO_AMP_MAX_PCT.
 * @return As the commands' rule above; KODE_DENIED for an argument out of range.
 *         A codec in use refuses inside AO_Audio, with a log line.
 */
kode_status_t kode_sys_audio_tone(uint16_t hz, uint16_t ms, uint8_t amp_pct);

/**
 * @brief Set the output volume.
 * @note One request per setting is pending at most: a call while it waits
 *       changes the value it will apply, and is taken.
 * @param pct 0 to 100; 100 is 11 dB under the codec's full scale. Only the latest value is kept.
 * @return KODE_OK when taken; KODE_NO_RESOURCES when the pool is dry; KODE_DENIED above 100.
 */
kode_status_t kode_sys_audio_volume(uint8_t pct);

/**
 * @brief Set the microphone gain.
 * @note Pending as kode_sys_audio_volume() is.
 * @param db 0 to 42, rounded down to a 6 dB step. Only the latest value is kept.
 * @return KODE_OK when taken; KODE_NO_RESOURCES when the pool is dry; KODE_DENIED above 42.
 */
kode_status_t kode_sys_audio_mic_gain(uint8_t db);

/**
 * @brief Mute or unmute the output for this boot only.
 * @note Pending as kode_sys_audio_volume() is.
 * @param on true to mute.
 * @return KODE_OK when taken; KODE_NO_RESOURCES when the pool is dry.
 */
kode_status_t kode_sys_audio_mute(bool on);

/**
 * @brief End a recording into memory or the microphone's reader early, whoever
 *        asked for it (the stops' rule above).
 * @note A recording answers KODE_OK with the frames so far; a reader hands out
 *       what it holds and is then KODE_DENIED. One stop waits at most; another
 *       call meanwhile adds nothing. Ignored while nothing records, and for
 *       one of kode_sys_audio_record_file(). The standard layer's recordings,
 *       to a file too, read the microphone's reader: they end.
 */
void kode_sys_audio_record_stop(void);

/* ---- The haptic motor: to AO_Haptic, which drives the LRA ---- */

/** @brief The longest buzz one call asks for, in milliseconds; longer is refused, not cut. */
#define KODE_SYS_HAPTIC_MAX_MS  2000U

/** @brief The strongest drive a caller may ask for, per cent of the LRA's rating. */
#define KODE_SYS_HAPTIC_GAIN_MAX  100U

/** @brief The most segments one pattern holds, and steps one vibration. */
#define KODE_SYS_HAPTIC_SEGMENTS_MAX  32U

/**
 * @brief Buzz the LRA once.
 * @param ms       1 to KODE_SYS_HAPTIC_MAX_MS.
 * @param gain_pct 0 to KODE_SYS_HAPTIC_GAIN_MAX, the LRA's rated 1.8 Vrms, on any cell.
 * @note One play is pending or playing at most: another is refused until it ends.
 * @return KODE_OK once posted. KODE_DENIED for an argument out of range or while a
 *         buzz or the haptic row is playing. KODE_NO_RESOURCES when the event
 *         pool is dry. A board with no haptic logs inside AO_Haptic.
 */
kode_status_t kode_sys_haptic_play_buzz(uint16_t ms, uint8_t gain_pct);

/**
 * @brief Vibrate a pattern of on/off segments, on first.
 * @param seg_ms   Segment lengths in ms, each above 0; copied.
 * @param n        1 to KODE_SYS_HAPTIC_SEGMENTS_MAX.
 * @param gain_pct 0 to KODE_SYS_HAPTIC_GAIN_MAX.
 * @return KODE_OK once posted. KODE_DENIED for a bad argument or while the motor is
 *         in use. KODE_NO_RESOURCES when the event pool is dry.
 */
kode_status_t kode_sys_haptic_play_pattern(const uint16_t *seg_ms, uint8_t n,
                                           uint8_t gain_pct);

/**
 * @brief Vibrate step by step, each with a strength and a brake of its own.
 * @param step The steps; copied. A braked one needs 10 ms of silence after it,
 *             or to be the last: less cuts its stop.
 * @param n    1 to KODE_SYS_HAPTIC_SEGMENTS_MAX.
 * @return As kode_sys_haptic_play_pattern().
 */
kode_status_t kode_sys_haptic_play_steps(const kode_haptic_step_t *step, uint8_t n);

/**
 * @brief Vibrate until kode_sys_haptic_stop().
 * @param gain_pct 0 to KODE_SYS_HAPTIC_GAIN_MAX.
 * @return As kode_sys_haptic_play_pattern().
 */
kode_status_t kode_sys_haptic_hold(uint8_t gain_pct);

/**
 * @brief End a pattern or a hold early, whoever started it (the stops' rule above).
 * @note One stop waits at most; another call meanwhile adds nothing. Ignored
 *       while the motor is idle.
 */
void kode_sys_haptic_stop(void);

/* ---- Firmware images: to AO_AppMgr ---- */

/**
 * @brief Write an image from @p src into @p dst.
 * @param src "fs:<file>", "sd:<file>", a bare file name for the media in their search order,
 *            or an "http://" or "https://" URL of up to 256 characters. A file name has up to 63.
 * @param dst "os" or "app".
 * @param run Boot the image once it is written and verified; ignored for "os", where selecting otadata is the launch.
 * @return As the commands' rule above. KODE_DENIED if this firmware has no
 *         AO_AppMgr, if the arguments do not parse, or if @p src is too long.
 */
kode_status_t kode_sys_flash(const char *src, const char *dst, bool run);

/* ---- MQTT: to AO_Net, which owns the client; needs Wi-Fi joined; DENIED without CONFIG_KODEOS_NET ----
 * A broker, a name, a password and a topic are copied, and a longer one is
 * refused with KODE_DENIED, never cut.
 */

/* cppcheck-suppress misra-c2012-2.5 ; a limit for the apps that read it, never used inside the SDK */
/** @brief The longest broker a connect names, NUL included. */
#define KODE_SYS_MQTT_URI_MAX    KODE_MQTT_URI_MAX
/* cppcheck-suppress misra-c2012-2.5 ; a limit for the apps that read it, never used inside the SDK */
/** @brief The longest user name a connect carries, NUL included. */
#define KODE_SYS_MQTT_USER_MAX   KODE_MQTT_USER_MAX
/* cppcheck-suppress misra-c2012-2.5 ; a limit for the apps that read it, never used inside the SDK */
/** @brief The longest password a connect carries, NUL included. */
#define KODE_SYS_MQTT_PASS_MAX   KODE_MQTT_PASS_MAX
/* cppcheck-suppress misra-c2012-2.5 ; a limit for the apps that read it, never used inside the SDK */
/** @brief The longest topic a publish or a subscription names, NUL included. */
#define KODE_SYS_MQTT_TOPIC_MAX  KODE_MQTT_TOPIC_MAX

/**
 * @brief Ask AO_Net to connect to an MQTT broker.
 * @note Watch kode_sys_mqtt_is_connected() or MQTT_STATE_SIG.
 * @param uri  mqtt://host[:port] or mqtts://host[:port], shorter than KODE_SYS_MQTT_URI_MAX.
 * @param user NULL or "" for an anonymous broker; shorter than KODE_SYS_MQTT_USER_MAX.
 * @param pass NULL or "" likewise; shorter than KODE_SYS_MQTT_PASS_MAX.
 * @return As the commands' rule above; KODE_DENIED for an argument that does
 *         not fit, and in a build without CONFIG_KODEOS_NET.
 */
kode_status_t kode_sys_mqtt_connect(const char *uri, const char *user,
                                    const char *pass);

/**
 * @brief Ask AO_Net to stop the client.
 * @return As the commands' rule above; KODE_DENIED without CONFIG_KODEOS_NET.
 */
kode_status_t kode_sys_mqtt_disconnect(void);

/**
 * @brief Publish @p data to @p topic.
 * @note Accepted, not delivered.
 * @param topic The topic, shorter than KODE_SYS_MQTT_TOPIC_MAX.
 * @param data  The payload, cut to KODE_MQTT_PAYLOAD_MAX bytes; NULL only when @p len is 0.
 * @param len   Its length.
 * @return As the commands' rule above; KODE_DENIED for an argument that does
 *         not fit, and without CONFIG_KODEOS_NET.
 */
kode_status_t kode_sys_mqtt_publish(const char *topic, const void *data,
                                    uint16_t len);

/**
 * @brief Subscribe to @p topic at QoS 0.
 *
 * Messages arrive as MQTT_MSG_SIG on the event bus, so receiving them takes an
 * Active Object of your own, and a full queue is an assert, not a drop. AO_Net
 * runs at KODE_PRIO_NET (2), so a subscriber above it takes each message before
 * the next is read; one at KODE_PRIO_USER_LOW (1), below AO_Net, does not, and
 * must size its queue for the broker's rate.
 *
 * AO_Net subscribes it again after a reconnect, up to KODE_MQTT_SUBS_MAX
 * topics at once; one past them is refused.
 * @param topic The topic filter, shorter than KODE_SYS_MQTT_TOPIC_MAX.
 * @return As the commands' rule above; KODE_DENIED for a topic that does not
 *         fit, and without CONFIG_KODEOS_NET.
 */
kode_status_t kode_sys_mqtt_subscribe(const char *topic);

/**
 * @brief Stop receiving @p topic.
 * @param topic The topic filter given to kode_sys_mqtt_subscribe().
 * @return As the commands' rule above; KODE_DENIED for a topic that does not
 *         fit, and without CONFIG_KODEOS_NET.
 */
kode_status_t kode_sys_mqtt_unsubscribe(const char *topic);

/* ---- Wi-Fi: to AO_Radio; DENIED without CONFIG_KODEOS_WIFI ---- */

#define KODE_SYS_WIFI_SSID_MAX 33U  /**< Bytes of a network name, NUL included. */
#define KODE_SYS_WIFI_PASS_MAX 65U  /**< Bytes of a password, NUL included.     */

/**
 * @brief Ask AO_Radio to join a network; it is remembered once it has worked.
 * @param ssid The network, 1 to 32 bytes; NULL for a remembered one (@p pass ignored).
 * @param pass Its password, up to 64 bytes; NULL or "" for an open or remembered network.
 * @return As the commands' rule above; KODE_DENIED for an empty or too long
 *         @p ssid, a too long @p pass, or a build without CONFIG_KODEOS_WIFI.
 */
kode_status_t kode_sys_wifi_connect(const char *ssid, const char *pass);

/**
 * @brief Ask AO_Radio to leave the network; the credentials stay remembered.
 *
 * Asked while a join runs or waits, during the round over the remembered
 * networks or while the link is down, the leave is kept and made as soon as
 * AO_Radio can; kode_sys_wifi_left() says when it is.
 *
 * @return As the commands' rule above; KODE_DENIED without CONFIG_KODEOS_WIFI.
 */
kode_status_t kode_sys_wifi_disconnect(void);

/**
 * @brief Whether a leave is made and nobody has asked for a network since:
 *        AO_Radio joins none by itself until somebody does. Never waits.
 * @note Naming it links AO_Radio, as the commands do.
 * @return true when it is; false before the first leave, and without
 *         CONFIG_KODEOS_WIFI.
 */
bool kode_sys_wifi_left(void);

/**
 * @brief Whether the C5 is known to remember no network: a join with a NULL
 *        name has nothing to try. Never waits.
 * @note Naming it links AO_Radio, as the commands do.
 * @return true once the radio has read an empty list of remembered networks on
 *         the link that is up; false when it remembers one, while that list is
 *         not read yet or a network is being saved, and without
 *         CONFIG_KODEOS_WIFI.
 */
bool kode_sys_wifi_none_remembered(void);

/* ---- Bluetooth: to AO_Radio; DENIED without CONFIG_KODEOS_BLE ----
 * The board's advert carries the console's service and is never changed; an
 * app's name and maker data ride in the scan response, together at most
 * KODE_SYS_BLE_SCAN_RSP_MAX bytes, and what does not fit is refused, not cut.
 * Neither is stored: every boot starts from the board's serial and no data.
 * AO_Radio keeps them while Bluetooth is off in Settings, the user's switch
 * that an app never changes, and they go on the air once it is on.
 */

#define KODE_SYS_BLE_NAME_MAX     30U  /**< Bytes of a name, NUL included.              */
#define KODE_SYS_BLE_SCAN_RSP_MAX 31U  /**< Bytes the scan response holds, two of them a
                                        *   length and a type per part.                 */
#define KODE_SYS_BLE_DATA_MIN     2U   /**< The least maker data: its company id.       */

/**
 * @brief The name the scan response carries.
 * @param name 1 to KODE_SYS_BLE_NAME_MAX - 1 bytes; NULL or "" for the board's serial.
 * @return As the commands' rule above; KODE_DENIED for a name too long, or one that
 *         does not fit beside the data set last, or without CONFIG_KODEOS_BLE.
 */
kode_status_t kode_sys_ble_set_name(const char *name);

/**
 * @brief The maker data the scan response carries.
 * @param data The bytes, the company id first, little-endian, as Bluetooth defines it;
 *             NULL when @p len is 0.
 * @param len  0 for none, or KODE_SYS_BLE_DATA_MIN up to what fits beside the name.
 * @return As the commands' rule above; KODE_DENIED for data that does not fit beside
 *         the name set last, a @p len of 1, or without CONFIG_KODEOS_BLE.
 */
kode_status_t kode_sys_ble_set_data(const uint8_t *data, size_t len);

/* ---- Bluetooth: the values of the app's own service, to AO_Radio ----
 * The service and its rules are in the immediate calls, beside
 * KODE_SYS_BLE_SERVICE(). Each call checks the declared table at once and is
 * DENIED, posting nothing, for a service left out or not declared, a name no
 * characteristic has, a notify of one without KODE_SYS_BLE_NOTIFY, more than
 * KODE_SYS_BLE_VALUE_MAX bytes or NULL data with a length, and without
 * CONFIG_KODEOS_BLE. Otherwise it posts a copy of the bytes to AO_Radio,
 * which owns the service, as the commands' rule above says. Both work before
 * the host has started and while Bluetooth is off in Settings: the value
 * waits for the first read. What AO_Radio then refuses has nobody to tell: a
 * notification the full ring has no room for is not sent, the value is set
 * all the same, and PSRAM refusing the values leaves it unset; a task that
 * needs to know uses kode.h's kode_ble_notify(), which waits for AO_Radio's
 * answer.
 */

/**
 * @brief Set what a read of characteristic @p chr gets. Nothing is sent.
 * @param chr  The characteristic's name.
 * @param data The value; NULL when @p len is 0.
 * @param len  0 to KODE_SYS_BLE_VALUE_MAX bytes.
 * @return As the commands' rule above; KODE_DENIED as the section says.
 */
kode_status_t kode_sys_ble_set_value(const char *chr, const void *data, size_t len);

/**
 * @brief Set characteristic @p chr's value, and notify a subscribed central.
 *
 * With nobody subscribed the value is set and nothing is sent. A
 * notification longer than the link's MTU less 3 is not sent; the value
 * stays for a read.
 *
 * @param chr  The characteristic's name; it carries KODE_SYS_BLE_NOTIFY.
 * @param data The bytes; NULL when @p len is 0.
 * @param len  0 to KODE_SYS_BLE_VALUE_MAX bytes.
 * @return As the commands' rule above; KODE_DENIED as the section says.
 */
kode_status_t kode_sys_ble_notify(const char *chr, const void *data, size_t len);

/**
 * @brief Push one value on queued characteristic @p chr, for a central's reads.
 *
 * Each read takes the oldest value pushed, and BLE_APP_TAKEN_SIG says what is
 * left. A full queue (KODE_SYS_BLE_QUEUE_SLOTS values) refuses the value in
 * AO_Radio, with nobody to tell: check kode_sys_ble_queue_room() first, or
 * push again on BLE_APP_TAKEN_SIG. A link that begins or ends empties the
 * queue: its values are for the central connected.
 *
 * @param chr  The characteristic's name; it carries KODE_SYS_BLE_QUEUED.
 * @param data The bytes.
 * @param len  1 to KODE_SYS_BLE_VALUE_MAX bytes.
 * @return As the commands' rule above; KODE_DENIED as the section says, or
 *         for 0 bytes or a characteristic without KODE_SYS_BLE_QUEUED.
 */
kode_status_t kode_sys_ble_queue_push(const char *chr, const void *data, size_t len);

/**
 * @brief Empty queued characteristic @p chr.
 * @param chr The characteristic's name; it carries KODE_SYS_BLE_QUEUED.
 * @return As the commands' rule above; KODE_DENIED as the section says, or
 *         for a characteristic without KODE_SYS_BLE_QUEUED.
 */
kode_status_t kode_sys_ble_queue_clear(const char *chr);

/* ---- Resting the board: to AO_LowPower ----
 * AO_LowPower asks every started owner to put its device away before the board
 * changes state, and an owner with work in hand can refuse. Both calls are
 * commands: the answer is the state the board ends up in, published as
 * LOWPOWER_STATE_SIG, or the refusal, published as LOWPOWER_REFUSED_SIG (an
 * app with an AO of its own subscribes to them). The same signal also says
 * DARK when a dark wake runs in ASLEEP: ignore any state that is not
 * AWAKE, ASLEEP or OFF. While a cable is in the board does not sleep or switch
 * off: the request is refused and the board stays awake.
 *
 * Neither reaches the battery's ship mode. That is a console verb,
 * `ship_mode`, and the only door to it.
 */

/**
 * @brief Take the board to ASLEEP: light sleep with the radios kept up.
 *
 * Every owner puts its device at rest, the glass goes dark (it shows the
 * minute once a minute), and the P4 light-sleeps whenever every task is idle.
 * BOT, a message on BLE, a message on the Kode channel or a cable wakes it,
 * and every owner restores its device. After the off-after time
 * (`config key="off_after"`) the board goes on to OFF by itself.
 * @return As the commands' rule above; KODE_DENIED in a build without
 *         CONFIG_KODE_LOWPOWER, which logs `low power not built`.
 */
kode_status_t kode_sys_power_sleep(void);

/**
 * @brief Take the board to OFF: deep sleep, the pins held at rest.
 *
 * The sessions close, the C5 is put in reset and the P4 enters deep sleep;
 * only BOT wakes it, and the boot that follows is a normal one (the clock
 * kept counting).
 * @return As kode_sys_power_sleep().
 */
kode_status_t kode_sys_power_off(void);

/* ---- An app's rest, part by part: to AO_LowPower ----
 * The app names the parts it does not use and AO_LowPower puts them away one
 * at a time, asking each owner alone. The board stays AWAKE for everything
 * else: LOWPOWER_STATE_SIG says nothing and the owners that are not named
 * go on as they were. The parts stay away until kode_sys_rest_end(), until
 * the board reaches a state of its own, or until a restart. A round of the
 * board that may be given up asks the owners of those parts last: one that
 * another owner refuses leaves the rest as it was, and one that goes through
 * says KODE_LP_PART_TAKEN before it asks them. An order for OFF, and a round
 * begun while a rest is being arranged, take the rest at once. So does a
 * request for AWAKE, which AO_Radio makes when the C5 stays up through its
 * rest: KODE_LP_PART_TAKEN, then LOWPOWER_STATE_SIG says AWAKE over AWAKE and
 * every part comes back. While a round runs a request is answered
 * KODE_DENIED, `board: not awake`.
 *
 * Both calls are commands. Each one that returns KODE_OK ends in exactly one
 * LOWPOWER_PART_SIG (LowPowerPartEvt) with what KODE_LP_PART_ANSWER: its rc,
 * the parts at rest now and, when it did not go through, "part: why". The
 * parts that had rested before a part refused stay at rest. The same signal
 * says, unasked, KODE_LP_PART_WOKE when a wake ends the CPU part, and
 * KODE_LP_PART_TAKEN when the board takes the rest over.
 *
 * kode_sys_screen_sleep(false) wakes a glass the rest put to sleep, and its
 * supply with it: the screen and the panel are then no longer held, and
 * LowPowerPartEvt::parts says so at the next answer. With the radio at rest
 * AO_Radio goes on as with the board AWAKE: Wi-Fi joins its network again
 * and a C5 link that fell is built again; only the C5 sleeps between wakes.
 * A scan, Wi-Fi or BLE, would fail on a C5 asleep between wakes, so it is
 * answered KODE_DENIED at once instead.
 */

#define KODE_SYS_REST_SCREEN 0x01U /**< The panel in sleep-in and its link down, as kode_sys_screen_sleep().        */
#define KODE_SYS_REST_PANEL  0x02U /**< And the panel's supply off: reset low, then the supply. Takes the screen
                                    *   and the touch with it, whose reset line it shares.                        */
#define KODE_SYS_REST_TOUCH  0x04U /**< The touch controller in auto-sleep, with no interrupt.                      */
#define KODE_SYS_REST_SOUND  0x08U /**< The amplifier off and the codec closed, once: the next sound opens them
                                    *   again, so it is never among the parts held at rest.                        */
#define KODE_SYS_REST_CARD   0x10U /**< The card unmounted and its supply off, once: the next file on it mounts it
                                    *   again, so it is never among the parts held at rest.                        */
#define KODE_SYS_REST_RADIO  0x20U /**< The C5 asleep between wakes, its sessions kept. Needs the sound in the same
                                    *   request: the amplifier's enable is a line of the C5.                       */
#define KODE_SYS_REST_CPU    0x40U /**< The P4 light-sleeps when every task is idle. Needs the screen at rest, and
                                    *   no cable.                                                                  */

/** @brief What ends the CPU part of a rest, besides the buttons. */
typedef struct {
    bool     touch;     /**< A touch; refused with the touch or the panel at rest.          */
    uint8_t  pin;       /**< A J3 pin by its IO number, KODE_SYS_EXP_IO_FIRST to
                         *   KODE_SYS_EXP_IO_LAST; 0 for none. It must be free or an input
                         *   with no interrupt attached: an output, a PWM, an analog input, a
                         *   loan or an input somebody listens to refuses the request,
                         *   `pin: in use`. It becomes an input pulled toward the other level;
                         *   when the CPU part ends it is free again, or an input with the
                         *   pull it had.                                                     */
    bool     pin_level; /**< The level of that position that wakes.                         */
    uint32_t after_ms;  /**< A time from the answer, in ms; 0 for none.                     */
} kode_sys_rest_wake_t;

/**
 * @brief Put the named parts away, in the order sound, card, touch, screen, panel, radio, CPU.
 *
 * A request that cannot be is refused whole and nothing moves: no part or an
 * unknown one, KODE_SYS_REST_RADIO without KODE_SYS_REST_SOUND beside it, and
 * KODE_SYS_REST_CPU with the screen up, on a cable, with a touch asked as a
 * wake source while the touch rests, or with a position the header does not
 * have or that is in use. Asked again while parts rest, it adds the ones that
 * are missing and takes the new wake sources. It brings no device back, but
 * any request ends the CPU part, as every request to AO_LowPower does: the P4
 * sleeps again only when the request names KODE_SYS_REST_CPU.
 * A request made while another is being arranged is answered KODE_DENIED,
 * `rest: underway`, and the one in hand goes on to its own answer. One asker
 * at a time: the answer carries no number, so two of the app's that ask at
 * once cannot tell their answers apart. An owner that answers busy is asked
 * again KODE_LOWPOWER_REQUEST_RETRY_MS later, as a requested round is begun
 * again, while that ask falls inside KODE_LOWPOWER_REQUEST_RETRY_WINDOW_MS of
 * the request; busy past it, the answer is KODE_DENIED with `part: why`, and
 * the parts that rested stay at rest. An owner that does not answer in
 * KODE_LOWPOWER_PART_STEP_MS is answered `part: no answer`, and not asked again.
 *
 * With KODE_SYS_REST_CPU the system's clock stops, as in the board's ASLEEP:
 * no Active Object counts time, so work in flight in an owner that was not
 * named stands still until the wake, and a QTimeEvt of the app's does not
 * expire. What always ends the CPU part, whatever @p wake says: any button,
 * a console line, an MQTT message, a request to AO_LowPower, and what the
 * minute AO_LowPower keeps meanwhile finds - a cable, the cell at its cut
 * (AO_Power's ship mode), an entry of the scheduler or an owner's time that
 * has come. That minute also counts `off_after` from the moment the P4 went
 * to rest and takes the board OFF when it is reached. The other parts stay
 * away after a wake. Ask again to let the P4 sleep again.
 *
 * @param parts A mask of KODE_SYS_REST_*.
 * @param wake  What ends the CPU part besides the buttons; NULL for nothing
 *              more. Not read without KODE_SYS_REST_CPU.
 * @return As the commands' rule above; KODE_DENIED in a build without
 *         CONFIG_KODE_LOWPOWER, which logs `low power not built`.
 */
kode_status_t kode_sys_rest(uint32_t parts, const kode_sys_rest_wake_t *wake);

/**
 * @brief Bring back what kode_sys_rest() put away: the CPU first, then the radio, the glass and the touch.
 *
 * The sound and the card are not held: they come back at their next use.
 * With nothing at rest the answer is KODE_OK at once. An owner with no room
 * for its wake is asked again as one that answers busy is (kode_sys_rest());
 * past the window the answer is KODE_DENIED, `part: out of events`, and the
 * part stays at rest.
 *
 * @return As kode_sys_rest().
 */
kode_status_t kode_sys_rest_end(void);

/* ---- Power: to AO_Power, which owns the PMIC; the outcome shows in its log and in POWER_CTRL_SIG / POWER_EVT_SIG ---- */

#define KODE_SYS_CHARGE_LIMIT_MIN_MA 64U   /**< The smallest fast-charge current, mA: the chip's step.   */
#define KODE_SYS_CHARGE_LIMIT_MAX_MA 896U  /**< The largest, the pack's ceiling, mA.                     */
#define KODE_SYS_BOOST_MIN_MV        3600U /**< The cell voltage under which the boost is refused, mV.   */

/**
 * @brief 5 V on the expansion header from the battery, or not.
 * @note 0.5 A, not persisted.
 *
 * Refused while USB is present, while the cell is under the pack's floor
 * and from a round for OFF until the board is awake; AO_Power stops it on a
 * low cell, a boost fault and the round for OFF, and says so with
 * POWER_BOOST_CUT_SIG.
 * @param on true to switch it on.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_power_boost(bool on);

/**
 * @brief Allow or forbid charging the cell.
 *
 * AO_Power also holds charging outside the pack's 10 to 45 C window; a request
 * to charge while held takes effect when the window returns.
 * @param on true to allow charging.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_power_charge(bool on);

/**
 * @brief The fast-charge current, 64 mA steps up to the pack's ceiling.
 *
 * The chip keeps the nearest step; above the ceiling nothing is written. The
 * board's input limit may hold the real current lower.
 * @param ma The current in milliamps.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_power_charge_limit(uint16_t ma);

/* ---- J3's module supply: to AO_Radio ---- */

/* cppcheck-suppress misra-c2012-2.3 ; an announcement's name for the apps that read it, never used inside the SDK */
/**
 * @brief Says a switch of J3's supply is over (EXP_POWER_SIG, published):
 *        @c on, the switch, and @c rc, a kode_status_t that says how it went.
 */
typedef ExpPowerDoneEvt kode_sys_exp_power_done_t;

/**
 * @brief Switch J3's +3.3V_EXT, the module's supply (the C5's IO5), on or off.
 *
 * Its state at boot is not promised: a C5 that the last firmware parked, held
 * in reset or never linked lets go of IO5, and R72 then holds the rail on;
 * one whose link drove it off leaves it off. The wish starts off. A link-up
 * drives the pin to the wish as it is at that moment, not as it was when the
 * link was asked for, so an "on" asked while the link comes up is not undone
 * by it. A wish that comes after the connect has read it is carried out by a
 * job once the link is up: the job cannot run while the connect does.
 * AO_Radio takes the rail as unknown until the C5 has driven or let go of
 * the pin, and again after a failed bring-up, a lost link or a C5 update, so
 * a request is carried out, never
 * said done because the rail looked as asked; whoever needs a state asks for
 * it. The rail follows once the C5 can
 * carry the request out: a Wi-Fi sweep delays it by up to its ceiling,
 * KDRV_WIFI_SCAN_TIMEOUT_MS, and an autojoin round by that sweep and up to
 * 20 s for each remembered network that will not have the board (kode.h's
 * KODE_PIN_POWER_MS is the bound). Taking over the network a parked C5
 * kept, at the link-up, is two jobs, the station's start and the wait for
 * its address (up to 20 s): a switch owed at the link-up goes before both,
 * and one asked during either goes when that one ends. With no C5 link,
 * "on" resets the C5 for about 10 ms to release the pin: the speaker
 * amplifier is off meanwhile and during its boot. "Off" brings the link up,
 * as an asked Wi-Fi scan does: no
 * service is switched on and nothing is stored, and the C5 then stays up for
 * the rest of the boot (about 85 mA). Claims nothing; J3's 5 V (pins 1 and
 * 20) is not switched.
 *
 * AO_Radio publishes EXP_POWER_SIG (kode_sys_exp_power_done_t) when the
 * switch is over, with one of three codes in @c rc:
 * - KODE_OK: the rail is as asked. The C5 drove the pin, the reset with no
 *   link put the rail on, or the rail was known to be as asked already.
 * - KODE_IO_ERROR: the C5 refused to drive the pin. The wish is dropped and
 *   the rail stays as it was; a new request asks again.
 * - KODE_DENIED: the link to the C5 would not come up, or went with the
 *   switch, so the C5 was not asked. The wish stays and the next link-up
 *   carries it out.
 *
 * An AO that waits subscribes to it before the call; one that does not hears
 * nothing.
 * @param on true for on, false for off.
 * @return As the commands' rule above; KODE_DENIED in an image built without
 *         KODEOS_RADIO.
 */
kode_status_t kode_sys_exp_power(bool on);

/* ---- Going home: to AO_Boot ---- */

/**
 * @brief Ask AO_Boot to reset the board into kodeOS.
 * @note AO_Boot leaves the network, parks the C5 and resets within
 *       KODE_LEAVE_BUDGET_MS; the caller runs on until then. The reset lands
 *       in kodeOS: an app that came through the mailbox, which every other
 *       software reset starts again, has its boot request retired first.
 *       kode.h's kode_exit() is this call, asked again until taken, and that
 *       wait.
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_exit_to_os(void);

/*
 * With CONFIG_KODEOS_HOME_HOLD (on by default in an app) holding BOT for
 * KODE_HOME_HOLD_MS publishes HOME_SIG and resets the board
 * KODE_SYS_HOME_GRACE_MS later, as kode_sys_exit_to_os() does. The ordinary
 * hold of the same press, KODE_BUTTON_HOLD_MS in, is BUTTON_HOLD_SIG and the
 * app's own. An app with something to save defers from its HOME_SIG handler,
 * writes, then resets; the wait is capped at KODE_SYS_HOME_DEFER_MAX_MS from
 * HOME_SIG. Without the option HOME_SIG goes out at the ordinary hold and
 * nothing resets.
 */

/**
 * @brief Ask AO_Boot for a moment before it resets the board on a BOT hold.
 *
 * Granted while AO_Boot's KODE_SYS_HOME_GRACE_MS window after a hold is open.
 * HOME_SIG goes out just before that window opens, so an AO that answers it
 * at once from the other core can be early: on KODE_DENIED, ask again a few
 * milliseconds later.
 *
 * @return As the commands' rule above; KODE_DENIED when no hold is pending.
 */
kode_status_t kode_sys_home_defer(void);

/**
 * @brief Reset the board now (after a deferral, or whenever the app decides).
 * @return As the commands' rule above.
 */
kode_status_t kode_sys_home_now(void);

/* ---- The store: to AO_Boot, which writes it from its own thread ---- */

/**
 * @brief Store @p value under @p key, for kode_sys_nvs_get() to read back.
 *
 * An app stores in its own part of the store; kodeOS in the common one. The
 * call waits on no flash, so an Active Object and a kode_worker job may
 * make it. Both strings are copied before it returns. Nobody is answered: a
 * pair the store refuses is a warning in the log, and so is one that would
 * take the apps' keys past their share of the store, KODE_NVS_SHARE_MAX
 * bytes, which is not written. The pairs are written in
 * the order they are asked, and one asked before kode_sys_exit_to_os() or
 * kode_sys_home_now() is written before the board leaves; one that reaches
 * AO_Boot once the board is leaving, or during a factory reset, is dropped
 * with a notice in the log.
 * @param key   At most KODE_SYS_NVS_KEY_MAX - 1 characters, not empty.
 * @param value At most KODE_SYS_NVS_VALUE_MAX - 1 characters; may be empty.
 * @return As the commands' rule above; KODE_DENIED for an unusable @p key or
 *         @p value.
 */
kode_status_t kode_sys_nvs_set(const char *key, const char *value);

/* =========================================================================
 * Requests
 *
 * A request takes the asking Active Object, @p me, posts to the device's
 * owner and returns at once. Its answer arrives to @p me later, as an event
 * carrying a copy: each call names the answer's signal, and the answer's
 * type, a kode_sys_*_answer_t, names its fields.
 *
 * Immediate returns:
 *   KODE_OK            taken; the answer will come.
 *   KODE_DENIED        @p me is NULL or not started (a plain task asks through
 *                      kode.h), an argument is bad, @p me's door of that kind is
 *                      busy, or the build has no such owner. Nothing was posted.
 *   KODE_NO_RESOURCES  the owner's queue is within its margin, or the event
 *                      pool is dry. Nothing was posted.
 *
 * Doors: each asker has one door per kind of request, and each section names
 * its kinds. A request holds its door until its answer; a second request of
 * the same kind before then is refused at once. The door is free again just
 * before the answer is posted, so @p me may ask again from the answer's
 * handler.
 *
 * Who calls: any thread may make a request in @p me's name, @p me's own or a
 * task's, as long as @p me is started. The answer arrives at @p me, never at
 * the task: @p me's handler hands it on. The doors are @p me's, so a task and
 * @p me share them: while one holds the door of a kind, the other asking that
 * kind is refused at once. Two threads asking at the same moment get the same:
 * one is taken, the other refused. A task adds no door, so it adds no slot to
 * @p me's queue. The lent-buffer rule binds whichever thread made the call.
 * The audio stream's ring has one writer: one thread at a time calls
 * kode_sys_audio_stream_write().
 *
 * Answers: a request taken is answered exactly once, posted to @p me with no
 * margin and never published, with the final status in @c rc. The owner's
 * refusals (the device busy, absent or failed) arrive in the answer, not as a
 * return: an owner whose device is not fitted still answers.
 *
 * Lent buffers: a payload too big for an event stays in the caller's buffer,
 * marked LENT on the call. Keep it valid, and leave it alone, from the call
 * until the answer arrives. The owner never writes it after the answer, and
 * never writes it at all for a request refused, at once or in the answer.
 *
 * Queue depth, the one rule for every asker: an answer that finds @p me's
 * queue full is QP's assert, so the queue holds everything that can wait in
 * it at once:
 *   - one slot for each request waiting for its answer: one per door open;
 *   - @p me's own events: its timers, the signals it subscribes to (a button
 *     press and its release are two) and whatever else is posted to it;
 *   - during a listing, its entries: AO_Storage posts them until only
 *     KODE_SYS_LIST_FREE_SLOTS are free, then the end in one of those.
 * So while a listing runs, the rest must fit in KODE_SYS_LIST_FREE_SLOTS - 1.
 * Priority changes the count: an asker above AO_Storage (KODE_PRIO_STORAGE)
 * takes each entry as it is posted, so entries never pile up and only the
 * rest counts. KQP_AO_QUEUE_LEN (16) suits an asker above AO_Storage, or one
 * whose rest stays within KODE_SYS_LIST_FREE_SLOTS - 1 while it lists. A
 * busier asker below AO_Storage takes a queue of KODE_SYS_FILE_LIST_MAX +
 * KODE_SYS_LIST_FREE_SLOTS (32) plus every slot its rest needs.
 * For example, an AO at KODE_PRIO_USER_LOW with 16 slots, a 1 s timer and
 * BUTTON_EVT_SIG asks on one tick for a listing, a file write, an HTTP GET,
 * an IMU and a magnetometer sample. AO_Storage runs first: 8 entries leave 8
 * free, the end 7, the four answers 3, the next tick 2, a press and release
 * 0, and the next event asserts. The same AO at KODE_PRIO_USER_HIGH is fine,
 * and so is one at KODE_PRIO_USER_LOW with 32 + 7 = 39 slots or more.
 *
 * Answer signals: the signals the answers arrive on (named on each call) are
 * also published or posted for the console and kodeOS's own screens, so an
 * AO never subscribes to one: it would receive answers that are not its own
 * and could not tell them apart.
 * ========================================================================= */

/* ---- Infrared, AO_Ir: three kinds, a raw send, a capture and a last-frame read ----
 * The C5 link: as the infrared command's section says. */

/** @brief The most symbols one raw infrared frame carries. */
#define KODE_SYS_IR_RAW_MAX_SYMBOLS  256U

/** @brief The most symbols one capture holds. */
#define KODE_SYS_IR_RX_MAX_SYMBOLS   256U

/** @brief The lowest carrier a raw frame is sent on, Hz: the driver's limit. */
#define KODE_SYS_IR_CARRIER_MIN_HZ   20000U

/** @brief The highest carrier a raw frame is sent on, Hz: the driver's limit. */
#define KODE_SYS_IR_CARRIER_MAX_HZ   2000000U

/** @brief The longest mark or space of a raw frame, us: the C5's RMT symbol, as the driver says. */
#define KODE_SYS_IR_DURATION_MAX_US  32767U

/** @brief The longest raw frame, ms, a zero space counted as KODE_SYS_IR_DURATION_MAX_US:
 *         one the C5 says the end of, as the driver says. */
#define KODE_SYS_IR_FRAME_MAX_MS     1500U

/** @brief One mark (carrier on) and the space after it: @c mark_us, @c space_us. */
typedef IrSymbol kode_sys_ir_symbol_t;

/** @brief What one received frame amounted to: @c addr, @c cmd (when @c nec), @c symbols, @c nec. */
typedef IrFrame kode_sys_ir_frame_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_ir_send_raw() (IR_SEND_RAW_RSP_SIG): @c rc. */
typedef StatusRspEvt kode_sys_ir_send_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_ir_capture() (IR_CAPTURE_RSP_SIG): @c rc, and @c n, the symbols written to the lent buffer. */
typedef IrCaptureRspEvt kode_sys_ir_capture_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_ir_last() (IR_LAST_RSP_SIG): @c rc, @c have and @c frame, zero unless @c have. */
typedef IrLastRspEvt kode_sys_ir_last_answer_t;

/**
 * @brief Send a raw frame.
 * @note LENT: AO_Ir copies @p sym as the call starts; keep it valid and unchanged
 *       until IR_SEND_RAW_RSP_SIG arrives: once the frame went, or once the C5
 *       call has returned after a stall. A frame that waited too long to start
 *       is answered KODE_TIMEOUT, unsent.
 * @param me         The asking AO; IR_SEND_RAW_RSP_SIG answers it.
 * @param sym        Symbols, mark first; no mark or space over KODE_SYS_IR_DURATION_MAX_US,
 *                   and KODE_SYS_IR_FRAME_MAX_MS at most in all, a zero space counted as
 *                   KODE_SYS_IR_DURATION_MAX_US.
 * @param n          1 to KODE_SYS_IR_RAW_MAX_SYMBOLS.
 * @param carrier_hz KODE_SYS_IR_CARRIER_MIN_HZ to KODE_SYS_IR_CARRIER_MAX_HZ; 38000 is what
 *                   the board's own receiver hears.
 * @return As the requests' rules above; KODE_DENIED for a count, a carrier, a duration or
 *         the frame's length out of range. The answer's @c rc is KODE_OK once the C5 says
 *         the frame went out, KODE_ERROR when it says the frame failed, KODE_TIMEOUT when it
 *         said nothing.
 */
kode_status_t kode_sys_ir_send_raw(QActive *me, const kode_sys_ir_symbol_t *sym, size_t n,
                                   uint32_t carrier_hz);

/**
 * @brief Listen for the next frame.
 * @note LENT: AO_Ir fills @p out in place just before IR_CAPTURE_RSP_SIG and never
 *       after; keep it valid until then. A longer capture is truncated to @p cap.
 *       KODE_OK: a frame, @c n symbols. KODE_TIMEOUT: @p ms went by in silence.
 *       KODE_IO_ERROR: no infrared block. KODE_DENIED: AO_Ir was busy, or a
 *       later capture displaced this one: whoever asks (kode.h, another AO, the
 *       console), the newest capture is the one AO_Ir keeps.
 * @param me  The asking AO; IR_CAPTURE_RSP_SIG answers it.
 * @param out Where the symbols go; not NULL.
 * @param cap How many it holds, not 0; at most KODE_SYS_IR_RX_MAX_SYMBOLS are used.
 * @param ms  How long to listen, not 0; longer than ten minutes is ten minutes.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_ir_capture(QActive *me, kode_sys_ir_symbol_t *out, size_t cap,
                                  uint32_t ms);

/**
 * @brief Ask for the last frame AO_Ir heard.
 * @param me The asking AO; IR_LAST_RSP_SIG answers it, @c have false when none was heard.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_ir_last(QActive *me);

/* ---- Audio, AO_Audio: eight kinds, the info, a play, a recording, a recording
 *      into a file, the stream's open and its close, and the microphone's
 *      reader's open and its close ---- */

/** @brief The one sample rate: everything is 48 kHz, 16-bit, mono; resample before calling. */
#define KODE_SYS_AUDIO_RATE_HZ     48000U

/** @brief The longest sound one call carries, in seconds. */
#define KODE_SYS_AUDIO_BUF_SECONDS   30U

/** @brief The longest sound one call takes, in frames; longer is KODE_DENIED, never truncated. */
#define KODE_SYS_AUDIO_MAX_FRAMES  (KODE_SYS_AUDIO_BUF_SECONDS * KODE_SYS_AUDIO_RATE_HZ)

/** @brief The channel count of a mono stream. */
#define KODE_SYS_AUDIO_CHANNELS_MONO    1U

/** @brief The channel count of a stereo stream. */
#define KODE_SYS_AUDIO_CHANNELS_STEREO  2U

/** @brief The frames the stream holds ahead of the speaker (200 ms); it holds the codec from open to close. */
#define KODE_SYS_AUDIO_STREAM_FRAMES  9600U

/* The canonical value is kqp_config.h's; guarded so a file seeing both has one. */
#ifndef KODE_SYS_AUDIO_STREAM_IDLE_MS
/** @brief How long an open stream may go without a write before AO_Audio closes it. */
#define KODE_SYS_AUDIO_STREAM_IDLE_MS  10000U
#endif

/** @brief The frames the microphone's reader holds (5 s): how far behind an app may fall. */
#define KODE_SYS_AUDIO_MIC_FRAMES  240000U

/** @brief The longest path a recording into a file names, NUL included. */
#define KODE_SYS_AUDIO_PATH_MAX  96U

/**
 * @brief What the audio path is and what it is set to: @c rate, @c present,
 *        @c open, @c busy, @c bits, @c volume, @c mic_db, @c mute.
 */
typedef AudioInfo kode_sys_audio_info_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_audio_info_read() (AUDIO_INFO_RSP_SIG): @c rc and @c info. */
typedef AudioInfoRspEvt kode_sys_audio_info_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers a play (AUDIO_DONE_SIG), a recording (AUDIO_REC_RSP_SIG, with
 *        @c frames written), the stream's open and close
 *        (AUDIO_STREAM_OPEN_RSP_SIG, AUDIO_STREAM_CLOSE_RSP_SIG) and the
 *        reader's (AUDIO_MIC_OPEN_RSP_SIG, AUDIO_MIC_CLOSE_RSP_SIG): @c rc.
 */
typedef AudioDoneEvt kode_sys_audio_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_audio_record_file() (AUDIO_FILE_RSP_SIG): @c rc, @c path, @c bytes, @c ms. */
typedef AudioFileRspEvt kode_sys_audio_file_answer_t;

/**
 * @brief Ask what the audio path is and what it is set to.
 * @param me The asking AO; AUDIO_INFO_RSP_SIG answers it.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_info_read(QActive *me);

/**
 * @brief Play a whole sound.
 * @note LENT: @p frames is played in place, so keep it valid and unchanged
 *       until AUDIO_DONE_SIG arrives: once the sound was heard, or once the
 *       codec's worker has let go of it after a stall (KODE_TIMEOUT).
 * @param me     The asking AO; AUDIO_DONE_SIG answers it, KODE_DENIED while the codec is busy.
 * @param frames Mono 16-bit samples at KODE_SYS_AUDIO_RATE_HZ.
 * @param n      1 to KODE_SYS_AUDIO_MAX_FRAMES.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_play(QActive *me, const int16_t *frames, size_t n);

/**
 * @brief Record a whole sound into @p buf.
 * @note LENT: the codec writes @p buf in place until AUDIO_REC_RSP_SIG arrives.
 *       kode_sys_audio_record_stop() ends it early. A stalled codec is
 *       answered KODE_TIMEOUT once its worker returns, which each I2S
 *       transfer's own one-second wait bounds.
 * @param me  The asking AO; AUDIO_REC_RSP_SIG answers it, with the frames written.
 * @param buf Where the frames go.
 * @param cap Its capacity in frames; above 0.
 * @param ms  How long to record, above 0; capped at @p cap and KODE_SYS_AUDIO_BUF_SECONDS.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_record(QActive *me, int16_t *buf, size_t cap, uint32_t ms);

/**
 * @brief Record for @p ms into a WAV file at @p path.
 * @param me   The asking AO; AUDIO_FILE_RSP_SIG answers it.
 * @param path Absolute and virtual, shorter than KODE_SYS_AUDIO_PATH_MAX; copied.
 * @param ms   How long to record, above 0; capped at KODE_SYS_AUDIO_BUF_SECONDS.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_record_file(QActive *me, const char *path, uint32_t ms);

/**
 * @brief Open the stream at KODE_SYS_AUDIO_RATE_HZ; it holds the codec until closed.
 * @note Only @p me writes (kode_sys_audio_stream_write()) and closes the stream it opened.
 * @note AO_Audio closes a stream that goes KODE_SYS_AUDIO_STREAM_IDLE_MS
 *       without a write that put frames in, counted from the open while there
 *       has been none. Nobody is answered: @p me stops being its writer, so
 *       its next write is KODE_DENIED. A close asked while that close drains
 *       is answered with it; one asked after it is KODE_DENIED.
 * @param me The asking AO; AUDIO_STREAM_OPEN_RSP_SIG answers it once the stream plays.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_stream_open(QActive *me);

/**
 * @brief Close the stream once what the ring holds has been heard.
 * @param me The asking AO; AUDIO_STREAM_CLOSE_RSP_SIG answers it once drained,
 *           with KODE_DENIED when no stream is open, another opened it, or
 *           its open is not answered yet.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_stream_close(QActive *me);

/**
 * @brief Open the microphone's reader; it holds the codec until it ends.
 * @note Only @p me reads (kode_sys_audio_mic_read()) and closes the reader it opened.
 * @note The recording ends by itself once KODE_SYS_AUDIO_MIC_FRAMES wait to be
 *       read: what is read has no holes but those of a write to the internal
 *       flash, which stops the codec. Nobody is answered: the read after the
 *       last of them is KODE_NO_RESOURCES.
 * @param me The asking AO; AUDIO_MIC_OPEN_RSP_SIG answers it once the microphone records.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_mic_open(QActive *me);

/**
 * @brief Close the reader and give the codec back; what was not read is lost.
 * @param me The asking AO; AUDIO_MIC_CLOSE_RSP_SIG answers it, with KODE_DENIED
 *           when its recording has ended, another opened the reader, or its
 *           open is not answered yet.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_audio_mic_close(QActive *me);

/* ---- Motion, AO_Imu (the QMI8658A and the QMC5883P): three kinds, an IMU
 *      sample, a magnetometer sample and the calibration (get, set and clear) ---- */

/** @brief The axes of a magnetometer reading. */
#define KODE_SYS_MAG_AXES  3U

/** @brief The axes of each IMU sensor. */
#define KODE_SYS_IMU_AXES  3U

/** @brief One IMU sample: @c a_mg, @c w_mdps (KODE_SYS_IMU_AXES each), @c temp_dc. */
typedef ImuSample kode_sys_imu_sample_t;

/** @brief A magnetometer calibration, AO_Imu's `mag_cal` setting: @c offset_mg and @c scale_milli. */
typedef MagCorr kode_sys_mag_corr_t;

#define KODE_SYS_MAG_CAL_GET    0U  /**< The answer to kode_sys_mag_cal_get().   */
#define KODE_SYS_MAG_CAL_SET    1U  /**< The answer to kode_sys_mag_cal_set().   */
#define KODE_SYS_MAG_CAL_CLEAR  2U  /**< The answer to kode_sys_mag_cal_clear(). */

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_imu_read() (IMU_SAMPLE_RSP_SIG): @c rc and @c sample, zero unless KODE_OK. */
typedef ImuSampleRspEvt kode_sys_imu_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_mag_read() (MAG_SAMPLE_RSP_SIG): @c rc and @c mg, raw mG on the chip's axes. */
typedef MagSampleRspEvt kode_sys_mag_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers the calibration requests (MAG_CAL_RSP_SIG): @c rc, @c op (a
 *        KODE_SYS_MAG_CAL_x), @c present and, when present, @c corr.
 */
typedef MagCalRspEvt kode_sys_mag_cal_answer_t;

/**
 * @brief Ask for one IMU sample; a resting IMU wakes first, about 200 ms.
 * @param me The asking AO; IMU_SAMPLE_RSP_SIG answers it, KODE_IO_ERROR with no IMU.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_imu_read(QActive *me);

/**
 * @brief Ask for one raw magnetometer sample.
 * @param me The asking AO; MAG_SAMPLE_RSP_SIG answers it, KODE_IO_ERROR with no magnetometer.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_mag_read(QActive *me);

/**
 * @brief Ask for the stored calibration.
 * @param me The asking AO; MAG_CAL_RSP_SIG answers it.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_mag_cal_get(QActive *me);

/**
 * @brief Store a calibration; AO_Imu judges its limits.
 * @param me   The asking AO; MAG_CAL_RSP_SIG answers it, KODE_DENIED past the limits.
 * @param corr The calibration; copied.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_mag_cal_set(QActive *me, const kode_sys_mag_corr_t *corr);

/**
 * @brief Forget the stored calibration.
 * @param me The asking AO; MAG_CAL_RSP_SIG answers it.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_mag_cal_clear(QActive *me);

/* ---- NFC, AO_Nfc (the ST25R3916B on the Antenna PCB): three kinds, a tag
 *      read, an NDEF read or write, and the emulation's start and stop ----
 * The reader is the one device and its field is up only while a request
 * waits: a request it cannot take is answered KODE_DENIED, no reader fitted
 * KODE_IO_ERROR. A text or a link travels by value, in the request and in the
 * answer, at most KODE_SYS_NFC_TEXT_MAX - 1 characters; a longer one is
 * refused, never cut. kode_sys_nfc_ndef_read_message() alone lends memory: the
 * message goes into the asker's buffer, the request's until its answer.
 */

/** @brief The longest message the NFC requests carry either way, NUL included. */
#define KODE_SYS_NFC_TEXT_MAX  KQP_NFC_TEXT_MAX

/* cppcheck-suppress misra-c2012-2.5 ; a limit for the apps that read it, never used inside the SDK */
/** @brief The longest @c ndef an emulated card carries, NUL excluded. */
#define KODE_SYS_NFC_EMU_NDEF_MAX  KQP_NFC_EMU_NDEF_MAX

/** @brief The longest message a tag gives or an emulated card carries in @c raw, in bytes. */
#define KODE_SYS_NFC_MESSAGE_MAX  KQP_NFC_EMU_RAW_MAX

/* What a record of a message is: a record's @c kind. */
#define KODE_SYS_NFC_RECORD_OTHER  0U  /**< Neither of the two below: its payload as it is. */
#define KODE_SYS_NFC_RECORD_URI    1U  /**< A link: its @c prefix, then its @c data.        */
#define KODE_SYS_NFC_RECORD_TEXT   2U  /**< A text in UTF-8, without its language.          */

/** @brief The longest NFCID1 a tag or a card carries, in bytes. */
#define KODE_SYS_NFC_UID_MAX  KQP_NFC_UID_MAX

/* What kind of tag activated: a tag's and an NDEF answer's @c type. */
#define KODE_SYS_NFC_TYPE_UNKNOWN  0U  /**< NFC-A, and nothing the reader can read.                    */
#define KODE_SYS_NFC_TYPE_T2T      1U  /**< Type-2: NTAG and its relatives.                            */
#define KODE_SYS_NFC_TYPE_T4T      2U  /**< Type-4: ISO-DEP, as a phone or a DESFire presents.         */
#define KODE_SYS_NFC_TYPE_MIFARE   3U  /**< Mifare Classic: its NDEF opens only with a key kodeOS knows. */

/*
 * What an NDEF answer's @c rc says when @c have_tag is true: the tag was there
 * and the exchange failed. With @c have_tag false, KODE_TIMEOUT is no tag in
 * the window, KODE_DENIED a reader held by another request and KODE_IO_ERROR
 * no reader fitted.
 */
#define KODE_SYS_NFC_NDEF_NO_MESSAGE  KODE_ERROR         /**< A read: no readable message on the tag. A write: any other failure. */
#define KODE_SYS_NFC_NDEF_LOCKED      KODE_DENIED        /**< A tag type that cannot be read or written (a Mifare Classic whose key is not known), or a read-only tag. */
#define KODE_SYS_NFC_NDEF_TOO_LONG    KODE_NO_RESOURCES  /**< A read: the message is longer than KODE_SYS_NFC_TEXT_MAX - 1. A write: it does not fit the tag, nothing written. */
#define KODE_SYS_NFC_NDEF_LOST        KODE_TIMEOUT       /**< The tag stopped answering; a write may have written part of it. */

/** @brief One tag as it identified itself: @c uid (KODE_SYS_NFC_UID_MAX), @c uid_len, @c atqa, @c sak, @c type (a KODE_SYS_NFC_TYPE_x). */
typedef NfcTag kode_sys_nfc_tag_t;

/**
 * @brief The card to present: @c uid, @c uid_len (4 or 7), @c atqa and @c sak
 *        to clone (zero to synthesise), and @c ndef with @c uri, or @c raw_len
 *        bytes of a ready-made @c raw message. The tag is an NTAG213, or an
 *        NTAG215 when the message needs more than its 144 bytes.
 */
typedef NfcCard kode_sys_nfc_card_t;

/** @brief One record of a message; its pointers are into the message. */
typedef struct {
    uint8_t        tnf;       /**< NDEF's TNF, what @c type is: 1 a well-known one,
                               *   2 a media type, 4 an external one.              */
    uint8_t        kind;      /**< A KODE_SYS_NFC_RECORD_x.                        */
    const uint8_t *type;      /**< Its type; no NUL ends it.                       */
    uint32_t       type_len;  /**< Bytes of @c type.                               */
    const char    *prefix;    /**< A link: what goes before @c data; else "".      */
    const uint8_t *data;      /**< A link after @c prefix, a text after its
                               *   language, any other payload whole.              */
    uint32_t       len;       /**< Bytes of @c data.                               */
} kode_sys_nfc_record_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_nfc_read_tag() (NFC_READ_RSP_SIG): @c rc and @c tag, zero unless KODE_OK. */
typedef NfcReadRspEvt kode_sys_nfc_read_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers the NDEF requests (NFC_NDEF_RSP_SIG): @c rc (KODE_OK, or a
 *        KODE_SYS_NFC_NDEF_x when @c have_tag), @c have_tag and the tag's
 *        @c uid, @c uid_len, @c atqa, @c sak and @c type; a read's @c uri and
 *        @c text, @c len bytes; @c text is empty on a write, and on a message
 *        read, whose @c len is the message's bytes.
 */
typedef NfcNdefRspEvt kode_sys_nfc_ndef_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers the emulation requests (NFC_EMU_RSP_SIG): @c rc and, for a stop, the @c reads served. */
typedef NfcEmuRspEvt kode_sys_nfc_emu_answer_t;

/**
 * @brief Wait up to @p ms for a tag.
 * @param me The asking AO; NFC_READ_RSP_SIG answers it. KODE_TIMEOUT: none turned up.
 * @param ms How long to keep the field up, not 0.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_nfc_read_tag(QActive *me, uint32_t ms);

/**
 * @brief Wait for a tag and read its NDEF message as text (a URI record as its full URI).
 * @param me The asking AO; NFC_NDEF_RSP_SIG answers it. A message that does not fit
 *           KODE_SYS_NFC_TEXT_MAX is KODE_SYS_NFC_NDEF_TOO_LONG.
 * @param ms How long to keep the field up, not 0.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_nfc_ndef_read(QActive *me, uint32_t ms);

/**
 * @brief Wait for a tag and read its whole NDEF message, as it is, into @p buf.
 * @param me  The asking AO; NFC_NDEF_RSP_SIG answers it, @c len the message's
 *            bytes. KODE_SYS_NFC_NDEF_TOO_LONG: it does not fit, @p buf untouched.
 * @param buf Where the message goes; the request's until its answer.
 * @param cap Bytes of @p buf, not 0; no message is past KODE_SYS_NFC_MESSAGE_MAX.
 * @param ms  How long to keep the field up, not 0.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_nfc_ndef_read_message(QActive *me, void *buf, size_t cap, uint32_t ms);

/**
 * @brief Take the next record out of a message, one call after another.
 * @param msg The message.
 * @param len Its bytes.
 * @param pos In and out: where the record starts, 0 for the first; moved past it on KODE_OK.
 * @param rec Out: the record, written only on KODE_OK; good while @p msg is.
 * @return KODE_OK, KODE_ERROR when there are no more or the next is not whole,
 *         KODE_DENIED for a NULL argument.
 */
kode_status_t kode_sys_nfc_record(const void *msg, size_t len, uint32_t *pos,
                                  kode_sys_nfc_record_t *rec);

/**
 * @brief Wait for a tag and write @p uri to it as an NDEF URI record.
 * @param me  The asking AO; NFC_NDEF_RSP_SIG answers it.
 * @param uri The link, copied; shorter than KODE_SYS_NFC_TEXT_MAX.
 * @param ms  How long to keep the field up, not 0.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_nfc_ndef_write_uri(QActive *me, const char *uri, uint32_t ms);

/**
 * @brief Wait for a tag and write @p text to it as an NDEF Text record.
 * @param me   The asking AO; NFC_NDEF_RSP_SIG answers it.
 * @param text The text, copied; shorter than KODE_SYS_NFC_TEXT_MAX.
 * @param ms   How long to keep the field up, not 0.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_nfc_ndef_write_text(QActive *me, const char *text, uint32_t ms);

/**
 * @brief Present the Dot as a passive NFC-A card until kode_sys_nfc_emulate_stop().
 * @param me   The asking AO; NFC_EMU_RSP_SIG answers it once the window is armed
 *             or refused: KODE_ERROR with no reader fitted (not KODE_IO_ERROR)
 *             or a driver that will not emulate, KODE_DENIED while the reader
 *             is held or for a @c uid_len that is not 0, 4 or 7. Every other NFC request is KODE_DENIED meanwhile, and
 *             only @p me may stop the card.
 * @param card What to present; copied.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_nfc_emulate_start(QActive *me, const kode_sys_nfc_card_t *card);

/**
 * @brief Stop presenting the card.
 * @param me The asking AO; NFC_EMU_RSP_SIG answers it, KODE_DENIED when nothing
 *           played or another opened it (the card plays on).
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_nfc_emulate_stop(QActive *me);

/* ---- RFID (125 kHz LF), AO_Rfid (the front end on the Antenna PCB): two
 *      kinds, a read or a write, and the emulation's start and stop ----
 * The field is up only while a request waits: a request the front end cannot
 * take is answered KODE_DENIED. A missing front end is not detected: a read
 * times out. Nothing is lent: an ID travels by value.
 */

/** @brief The bytes of an EM4100 ID. */
#define KODE_SYS_RFID_ID_BYTES  5U

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers kode_sys_rfid_read() and _write() (RFID_OP_RSP_SIG): @c write,
 *        @c rc, @c id (read, or written back) and a read's @c rf_div.
 */
typedef RfidOpRspEvt kode_sys_rfid_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers the emulation requests (RFID_EMU_RSP_SIG): @c rc, and @c stop for a stop's answer. */
typedef RfidEmuRspEvt kode_sys_rfid_emu_answer_t;

/**
 * @brief Energise for up to @p ms and read the first EM4100 ID. A read never boosts VO4.
 * @param me The asking AO; RFID_OP_RSP_SIG answers it, KODE_TIMEOUT when nothing was decoded.
 * @param ms How long to keep the field up, not 0.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_rfid_read(QActive *me, uint32_t ms);

/**
 * @brief Write an ID onto a T5577 and read it back; the write raises VO4 to 3.3 V.
 * @param me The asking AO; RFID_OP_RSP_SIG answers it, KODE_OK when the read-back matched.
 * @param id The 40-bit ID, most-significant nibble first; copied.
 * @param ms How long to keep the field up, not 0.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_rfid_write(QActive *me, const uint8_t id[KODE_SYS_RFID_ID_BYTES],
                                  uint32_t ms);

/**
 * @brief Play an EM4100 ID as a tag until kode_sys_rfid_emulate_stop().
 * @param me The asking AO; RFID_EMU_RSP_SIG answers it once the tag plays or is
 *           refused, however long the front end takes; only @p me may stop it.
 * @param id The 40-bit ID, most-significant nibble first; copied.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_rfid_emulate_start(QActive *me,
                                          const uint8_t id[KODE_SYS_RFID_ID_BYTES]);

/**
 * @brief Stop playing the tag.
 * @param me The asking AO; RFID_EMU_RSP_SIG answers it, KODE_DENIED when none
 *           played or another opened it (the tag plays on).
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_rfid_emulate_stop(QActive *me);

/* ---- Files, AO_Storage: eight kinds, a status, a listing, a folder, a
 *      delete, a rename, a read, a write and a volume's space ----
 * Paths are absolute and virtual ("/sdcard/...", "/storage/..."), copied,
 * shorter than KODE_SYS_FILE_PATH_MAX. Every answer is a
 * kode_sys_file_answer_t; its @c rc is KODE_DENIED for a bad path or a
 * transfer in flight, and KODE_ERROR for a volume that will not mount (no
 * card) or a call that failed.
 */

/**
 * @brief The most bytes one call moves, for a read and for a write alike.
 * @note A bigger file is read in windows and written in parts, each with append.
 */
#define KODE_SYS_FILE_READ_MAX  32768U

/** @brief The most entries one directory listing carries. */
#define KODE_SYS_FILE_LIST_MAX  24U

/* cppcheck-suppress misra-c2012-2.5 ; a limit for the apps that read it, never used inside the SDK */
/**
 * @brief Slots a listing leaves free in the asker's queue, its end's among them;
 *        the requests' queue rule above says what else must fit in them.
 */
#define KODE_SYS_LIST_FREE_SLOTS  KODE_STORAGE_LIST_FREE_SLOTS

/** @brief The longest path a request names, NUL included. */
#define KODE_SYS_FILE_PATH_MAX  96U

/** @brief What one path is: @c exists, @c is_dir, @c size. */
typedef FileStat kode_sys_file_status_t;

/** @brief How big a volume is: @c total_kb, and @c free_kb of it, in whole kilobytes. */
typedef FileSpace kode_sys_file_space_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers the file requests: @c rc; a status's @c stat (FILE_STATUS_RSP_SIG);
 *        a space's @c space (FILE_SPACE_RSP_SIG); a read's @c got
 *        (FILE_READ_RSP_SIG); a listing's end, @c count and @c more
 *        (FILE_LIST_END_SIG); the rest @c rc alone (FILE_FOLDER_RSP_SIG,
 *        FILE_DELETE_RSP_SIG, FILE_RENAME_RSP_SIG, FILE_WRITE_RSP_SIG).
 */
typedef FileRspEvt kode_sys_file_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief One entry of a listing (STORAGE_ENTRY_SIG): @c name, @c size, @c is_dir,
 *        @c pos, its place in the listing, and @c name_cut, set when the name
 *        is longer than @c name holds and is cut at a whole UTF-8 character
 *        (no path opens the entry by it).
 */
typedef StorageEntryEvt kode_sys_file_entry_t;

/**
 * @brief Ask what is at @p path.
 * @param me   The asking AO; FILE_STATUS_RSP_SIG answers it. Nothing there is
 *             KODE_OK with @c stat.exists false.
 * @param path Absolute, virtual.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_status(QActive *me, const char *path);

/**
 * @brief Ask how big a volume is and how much of it is free.
 * @note On a large card the first count can take hundreds of milliseconds; the
 *       answer is an event, so nothing waits for it.
 * @param me     The asking AO; FILE_SPACE_RSP_SIG answers it, @c space filled
 *               in whole kilobytes on KODE_OK and zero otherwise. A volume that will not mount (no
 *               card) is KODE_ERROR, and @p volume that is not a volume's own
 *               root is KODE_DENIED.
 * @param volume A volume's root: "/sdcard" or "/storage".
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_space(QActive *me, const char *volume);

/**
 * @brief List a page of a directory.
 * @note Up to KODE_SYS_FILE_LIST_MAX STORAGE_ENTRY_SIG arrive, then
 *       FILE_LIST_END_SIG with @c count; @c more asks for the next page from
 *       @p skip + @c count. The listing always leaves KODE_SYS_LIST_FREE_SLOTS
 *       slots free in @p me's queue, the end's among them: an entry that would
 *       take one ends the page early, @c more set, and a page with no room for
 *       its first entry ends at once, KODE_NO_RESOURCES. Size @p me's queue by
 *       the requests' queue rule above.
 * @param me   The asking AO. A path that is no directory is KODE_DENIED.
 * @param path Absolute, virtual.
 * @param skip Entries earlier pages brought.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_list(QActive *me, const char *path, uint16_t skip);

/**
 * @brief Make one directory; its parent must exist.
 * @param me   The asking AO; FILE_FOLDER_RSP_SIG answers it.
 * @param path Absolute, virtual.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_create_folder(QActive *me, const char *path);

/**
 * @brief Delete a file or an empty directory.
 * @param me   The asking AO; FILE_DELETE_RSP_SIG answers it.
 * @param path Absolute, virtual.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_delete(QActive *me, const char *path);

/**
 * @brief Rename a path within its volume.
 * @param me   The asking AO; FILE_RENAME_RSP_SIG answers it, KODE_DENIED across volumes.
 * @param from Absolute, virtual.
 * @param to   On the same volume.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_rename(QActive *me, const char *from, const char *to);

/**
 * @brief Read a window of a file.
 * @note LENT: AO_Storage writes @p buf in place just before FILE_READ_RSP_SIG.
 *       @c got below @p cap is the end of the file, and an empty file is
 *       KODE_OK with @c got 0.
 * @param me     The asking AO; FILE_READ_RSP_SIG answers it.
 * @param path   Absolute, virtual.
 * @param offset The first byte; at or past the end reads nothing.
 * @param buf    Where the bytes go.
 * @param cap    1 to KODE_SYS_FILE_READ_MAX.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_read(QActive *me, const char *path, uint32_t offset, void *buf,
                                 uint32_t cap);

/**
 * @brief Write bytes to a file.
 * @note LENT: @p data is read in place, so keep it valid and unchanged until
 *       FILE_WRITE_RSP_SIG arrives.
 * @param me     The asking AO; FILE_WRITE_RSP_SIG answers it.
 * @param path   Absolute, virtual.
 * @param data   The bytes; NULL only when @p len is 0.
 * @param len    0 to KODE_SYS_FILE_READ_MAX.
 * @param append Keep what is there and add after it; otherwise truncate.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_file_write(QActive *me, const char *path, const void *data, uint32_t len,
                                  bool append);

/* ---- The network, AO_Net: four kinds, a lookup, a ping, an HTTP request
 *      (GET or POST) and a UDP send ----
 * Needs Wi-Fi joined. AO_Net's one worker does the I/O, one job at a time.
 * Names and URLs are copied, and a longer one is refused, never cut. In the
 * answer, KODE_IO_ERROR is no network, KODE_DENIED the worker busy with
 * another job (ask again), KODE_ERROR a name that does not resolve or a
 * server that refused, KODE_TIMEOUT a job past its guard. Without
 * CONFIG_KODEOS_NET every request is refused at once with KODE_DENIED.
 */

/** @brief What a ping session added up to: @c ip4, @c tx, @c rx, @c min_ms, @c avg_ms, @c max_ms. */
typedef NetPingStats kode_sys_ping_stats_t;

/** @brief What an HTTP request came back with: @c status, @c content_length, @c body_len, @c kept, @c truncated, @c range_total. */
typedef NetHttpResult kode_sys_http_result_t;

/** @brief The longest host a request names, NUL included. */
#define KODE_SYS_NET_HOST_MAX   64U
/** @brief The longest URL a request names, NUL included. */
#define KODE_SYS_NET_URL_MAX    80U
/** @brief The longest Content-Type a POST names, NUL included. */
#define KODE_SYS_NET_CTYPE_MAX  48U
/** @brief The most echoes one ping sends. */
#define KODE_SYS_NET_PING_MAX   10U

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers kode_sys_net_lookup() (NET_LOOKUP_RSP_SIG, the address in @c stats.ip4)
 *        and kode_sys_net_ping() (NET_PING_RSP_SIG): @c rc, @c stats.
 */
typedef NetHostRspEvt kode_sys_net_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_http_get() and _post() (NET_HTTP_RSP_SIG): @c rc, @c post, @c result. */
typedef NetHttpRspEvt kode_sys_http_answer_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers kode_sys_udp_send() (NET_UDP_RSP_SIG): @c rc, @c sent. */
typedef NetUdpDoneEvt kode_sys_udp_answer_t;

/**
 * @brief Resolve a host name to an IPv4 address.
 * @param me   The asking AO; NET_LOOKUP_RSP_SIG answers it, network byte order.
 * @param host Name or dotted quad, shorter than KODE_SYS_NET_HOST_MAX.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_net_lookup(QActive *me, const char *host);

/**
 * @brief Ping a host, one echo a second.
 * @param me    The asking AO; NET_PING_RSP_SIG answers it, KODE_OK with @c rx 0 when
 *              nothing answered.
 * @param host  As kode_sys_net_lookup().
 * @param count 1 to KODE_SYS_NET_PING_MAX.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_net_ping(QActive *me, const char *host, uint8_t count);

/**
 * @brief GET a URL into @p buf; https:// is verified.
 * @note LENT: AO_Net's worker reads @p headers and writes @p buf until
 *       NET_HTTP_RSP_SIG arrives. A 404 is KODE_OK with @c result.status 404.
 * @note Headers of the app's own are sent as written, after the call's own; one
 *       of the same name replaces the call's (the User-Agent, say). A list is
 *       refused whole, never cut: more than KODE_HTTP_HEADERS_MAX headers, an
 *       empty name, a name with a colon, a NULL value, a CR or a LF in a name
 *       or a value, or a name and a value longer than KODE_HTTP_HEADER_MAX
 *       together. While they go out the HTTP client's log stays at INFO, so a
 *       bearer among them is never written to the log.
 * @param me      The asking AO; NET_HTTP_RSP_SIG answers it.
 * @param url     Shorter than KODE_SYS_NET_URL_MAX.
 * @param buf     Where the body goes, its first @p cap bytes; NULL keeps none.
 * @param cap     Its room.
 * @param headers The app's own, ended by a NULL name; NULL sends none.
 * @return As the requests' rules above; KODE_DENIED also for @p headers that
 *         are refused.
 */
kode_status_t kode_sys_http_get(QActive *me, const char *url, void *buf, uint32_t cap,
                                const kode_http_header_t *headers);

/**
 * @brief GET the @p cap bytes of a URL from @p offset on: a resource too big
 *        for one buffer, a range at a time.
 * @note LENT: AO_Net's worker reads @p headers and writes @p buf until
 *       NET_HTTP_RSP_SIG arrives.
 * @note The answer's @c result.status says where the bytes start: 206, at
 *       @p offset, and @c range_total is then the length of the whole
 *       resource when the server says it; 200, at byte 0 - the server ignores
 *       ranges and sent the body from its start, of which only @p cap bytes
 *       were read (@c truncated says more followed), kept only when @p offset
 *       is 0; 416, nowhere - @p offset is past the end. Any other status (a
 *       404, a 403, a redirect, which is not followed) is the server's page,
 *       not the resource: its body is left unread and @c kept is 0, as for a
 *       416 and for a 200 to an @p offset above 0. Each range is a connection of its own, and shares
 *       kode_sys_http_get()'s turn: one GET or range per AO at a time.
 * @param me     The asking AO; NET_HTTP_RSP_SIG answers it.
 * @param url    Shorter than KODE_SYS_NET_URL_MAX.
 * @param offset The first byte wanted.
 * @param buf    Where the bytes go.
 * @param cap    Its room, above 0.
 * @param headers As kode_sys_http_get(); a Range among them is refused too,
 *               since the call's own says which bytes come back.
 * @return As the requests' rules above; KODE_DENIED also for a NULL @p buf, a
 *         zero @p cap, a range that runs past KODE_HTTP_OFF_MAX, or @p headers
 *         that are refused.
 */
kode_status_t kode_sys_http_get_range(QActive *me, const char *url, kode_http_off_t offset,
                                      void *buf, uint32_t cap,
                                      const kode_http_header_t *headers);

/** @brief The longest URL a download into a file names, NUL included. */
#define KODE_SYS_HTTP_FILE_URL_MAX  256U

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief A download's progress (HTTP_FILE_PROGRESS_SIG) and its end (HTTP_FILE_RSP_SIG):
 *         @c rc, @c stopped, @c status, @c written, @c size, @c total. */
typedef HttpFileEvt kode_sys_http_file_answer_t;

/**
 * @brief Download a URL into a file, however big, and take it up again where
 *        a cut left it.
 *
 * AO_Storage asks for the body from the length the file at @p path already
 * has - nothing, for a new file - and appends what arrives, 32 KiB at a time,
 * over one connection. @p me is posted one HTTP_FILE_PROGRESS_SIG per chunk
 * in the file and one HTTP_FILE_RSP_SIG at the end. If the link drops or the
 * medium refuses a chunk, the end says so and the file keeps what it has:
 * the same call again goes on from there. To start over, delete the file
 * first.
 *
 * @note The end's @c status says how the server took it: 200, the body from
 *       its start; 206, the rest of it; 416 with KODE_OK, the file is as long
 *       as the resource already; 416 with KODE_DENIED, the file is longer, or
 *       the server did not say how long the resource is; 200 with
 *       KODE_DENIED, a server that ignores ranges was asked for the rest. A
 *       refusal leaves the file as it was. A redirect is not followed: it
 *       ends the download with KODE_ERROR and its status.
 * @note The rest is asked for by length alone: a file that is not the start
 *       of this resource is taken up all the same.
 * @note One download at a time on the board: a second, and kodeOS's install
 *       from a URL while one runs, are refused KODE_DENIED. The board does not
 *       rest while one runs. A file can hold 4 GB at most (FAT32).
 * @param me   The asking AO.
 * @param url  http:// or https://, shorter than KODE_SYS_HTTP_FILE_URL_MAX.
 * @param path Where it goes: absolute and virtual, in a folder that exists,
 *             or a bare name, which goes on the card when the card has
 *             proved it takes a write and inside otherwise; shorter than
 *             KODE_SYS_FILE_PATH_MAX with the volume's root in front.
 * @return As the requests' rules above; KODE_DENIED without CONFIG_KODEOS_NET.
 */
kode_status_t kode_sys_http_get_file(QActive *me, const char *url, const char *path);

/**
 * @brief End the download @p me started; its HTTP_FILE_RSP_SIG follows with
 *        @c stopped true and what was written kept.
 * @param me The AO that called kode_sys_http_get_file().
 * @return KODE_OK when AO_Storage took it, also with no download to end;
 *         KODE_DENIED for a NULL @p me or without CONFIG_KODEOS_NET;
 *         KODE_NO_RESOURCES when its queue has no room.
 */
kode_status_t kode_sys_http_file_stop(QActive *me);

/**
 * @brief POST @p body to a URL and keep the answer's body in @p buf.
 * @note LENT: @p body and @p headers are read and @p buf written in place until
 *       NET_HTTP_RSP_SIG.
 * @param me    The asking AO; NET_HTTP_RSP_SIG answers it, @c post true.
 * @param url   Shorter than KODE_SYS_NET_URL_MAX.
 * @param body  The body; NULL only when @p len is 0.
 * @param len   Its bytes.
 * @param ctype Content-Type, not empty, shorter than KODE_SYS_NET_CTYPE_MAX; NULL sends none.
 * @param buf   Where the answer's body goes; NULL keeps none.
 * @param cap   Its room.
 * @param headers As kode_sys_http_get(); a Content-Type among them replaces
 *              @p ctype, and the Content-Length is always the body's.
 * @return As the requests' rules above; KODE_DENIED also for @p headers that
 *         are refused.
 */
kode_status_t kode_sys_http_post(QActive *me, const char *url, const void *body, uint32_t len,
                                 const char *ctype, void *buf, uint32_t cap,
                                 const kode_http_header_t *headers);

/**
 * @brief Send one UDP datagram.
 * @note LENT: @p data is read in place until NET_UDP_RSP_SIG.
 * @param me   The asking AO; NET_UDP_RSP_SIG answers it, @c sent the bytes that left.
 * @param host As kode_sys_net_lookup().
 * @param port The port.
 * @param data The datagram; NULL only when @p len is 0.
 * @param len  Its bytes.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_udp_send(QActive *me, const char *host, uint16_t port, const void *data,
                                uint16_t len);

/* ---- Wi-Fi, AO_Radio: one kind, a scan ----
 * The sweep the console's `wifi_scan` runs, over every channel of both bands
 * (KDRV_WIFI_SCAN_TIMEOUT_MS at most). With no link AO_Radio brings it up
 * first, as a join does, and switches no service on. The networks are a listing: AO_Radio posts one
 * WIFI_SCAN_ENTRY_SIG per network to @p me while its queue keeps
 * KODE_SYS_LIST_FREE_SLOTS free - the queue rule above, with AO_Radio
 * (KODE_PRIO_RADIO) in AO_Storage's place - then the answer. The newest
 * Wi-Fi request wins: a Wi-Fi scan somebody asked for that is in flight or
 * waiting (another asked scan, of any AO or task, the console's `wifi_scan`)
 * ends for this one, and its asker is told at once; this one ends the same
 * way for a newer Wi-Fi request - a scan, a join, Wi-Fi switched - with
 * @c rc KODE_CANCELLED. An asker answered KODE_CANCELLED does not scan again
 * at once: whoever ended its scan has the radio, and two askers that each
 * scan again the moment they are ended never let a sweep finish. It scans
 * again after a pause, or when it next needs the list. A scan waits for the
 * link's bring-up, the reconcile chain, a join and the scan it replaces to
 * leave the radio, seconds, and nothing longer: while a Bluetooth listen,
 * the boot's autojoin round (running or owed), the production row or an
 * install holds the radio it is answered at once with @c rc
 * KODE_NO_RESOURCES. While an app's rest has the radio (KODE_SYS_REST_RADIO)
 * it is answered at once with @c rc KODE_DENIED: the C5 sleeps between wakes
 * too long for a sweep, and kode_sys_rest_end() brings it back. Without
 * CONFIG_KODEOS_WIFI the request is refused at once with KODE_DENIED.
 */

/** @brief The most networks one sweep keeps: the strongest access points,
 *         hidden ones included, the rest dropped. */
#define KODE_SYS_WIFI_SCAN_MAX  24U

/** @brief One network a sweep found, as the standard layer hands it on. */
typedef struct {
    char    ssid[KODE_SYS_WIFI_SSID_MAX];  /**< The name, NUL-terminated; "" when hidden. */
    int8_t  rssi;                          /**< Strength, dBm.                            */
    uint8_t channel;                       /**< Primary channel.                          */
    bool    open;                          /**< No password.                              */
} kode_sys_wifi_ap_t;

/* cppcheck-suppress misra-c2012-2.3 ; an entry's name for the apps that read it, never used inside the SDK */
/** @brief One network (WIFI_SCAN_ENTRY_SIG): @c ssid, @c rssi, @c channel, @c authmode (0 = open), @c bssid. */
typedef WifiScanEntryEvt kode_sys_wifi_scan_entry_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers kode_sys_wifi_scan() (WIFI_SCAN_RSP_SIG): @c rc, KODE_OK when the sweep
 *        ended, KODE_ERROR when it failed or the link went, KODE_NO_RESOURCES when the
 *        radio was busy (ask again), KODE_DENIED with the radio at rest for the app
 *        (@c rest true; ask again after kode_sys_rest_end()), KODE_CANCELLED when a newer
 *        Wi-Fi request took its place (do not ask again at once); @c seen, the networks the
 *        sweep handed over; @c more, entries left out.
 */
typedef ScanRspEvt kode_sys_wifi_scan_answer_t;

/**
 * @brief Scan for Wi-Fi networks.
 * @param me The asking AO; WIFI_SCAN_ENTRY_SIG brings each network, then
 *           WIFI_SCAN_RSP_SIG the answer, its @c rc as kode_sys_wifi_scan_answer_t says.
 * @return As the requests' rules above.
 */
kode_status_t kode_sys_wifi_scan(QActive *me);

/* ---- Wi-Fi frames, AO_Radio: hearing them on one channel ----
 * The C5 can listen on one channel and say what it hears: for each period in
 * which it heard a frame, a count and the strongest level, and a summary of
 * each frame (kind, levels, addresses and the first bytes after the header).
 * Receive only: nothing is sent, and the station is never moved: joined, it
 * listens on the network's own channel or refuses. One AO listens at a time.
 * AO_Radio posts the answers to @p me, never publishes them, and keeps
 * KQP_FRAMES_MARGIN slots of its queue free: what does not fit is counted in
 * the next tick's @c dropped, as are the records of a batch that did not come
 * whole. That count is this chip's alone: a frame the
 * C5 could not queue or fit in a batch is in @c heard and in no drop count,
 * and a tick this chip could not post is counted nowhere. A tick's
 * @c channel is the radio's when the batch was sent, so frames heard while a
 * scan visited other channels carry the channel at the period's end. The
 * board's rest, Wi-Fi stopped, a join and a C5 update end a stream, and @p me
 * is told why. Without CONFIG_KODEOS_WIFI the request is refused at once
 * with KODE_DENIED.
 */

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers every request (WIFI_FRAMES_STATE_SIG): @c on, @c channel, @c joined and @c why (kwifi_frames_why_t). */
typedef WifiFramesStateEvt kode_sys_wifi_frames_state_t;

/* cppcheck-suppress misra-c2012-2.3 ; a tick's name for the apps that read it, never used inside the SDK */
/** @brief One period's counts (WIFI_FRAMES_TICK_SIG): @c heard since the start, @c mgmt and @c data in the period, @c rssi_max, @c dropped. */
typedef WifiFramesTickEvt kode_sys_wifi_frames_tick_t;

/* cppcheck-suppress misra-c2012-2.3 ; a frame's name for the apps that read it, never used inside the SDK */
/** @brief One frame heard (WIFI_FRAME_SIG): @c channel, @c rssi, @c fc, @c addr1, @c addr2, @c addr3, @c len,
 *         @c head_len and @c head.
 *
 * @c head is the first KWIFI_FRAME_HEAD_LEN bytes after the MAC header of a
 * management or a control frame. In a beacon and a probe response that is the
 * 12 fixed bytes - the capabilities at 10, privacy their bit 4 - and the first
 * element, the network's name, whole up to its 32 bytes. A data frame's
 * @c head is zeros and its @c head_len 0, from any C5: what follows its
 * header is a third party's traffic.
 * @c addr3 is the network's address in a management frame, a
 * deauthentication among them; in a data frame it is the address its To DS
 * and From DS bits (@c fc[1], bits 0 and 1) give it. @c head_len says how
 * many bytes of @c head are kept: 8, with @c addr3 zeros, from a C5 older
 * than the longer head - the name is not in those. */
typedef WifiFrameEvt kode_sys_wifi_frame_t;

/**
 * @brief Start or stop hearing Wi-Fi frames on one channel. Receive only.
 * @param me      The asking AO; the three signals above come to it, the
 *                answer always, in every state of the link.
 * @param on      true to listen, false to stop.
 * @param channel 1..177, or 0 to stay where the radio is. Ignored for a stop.
 * @return As the requests' rules of this header: KODE_DENIED without
 *         CONFIG_KODEOS_WIFI or for a NULL @p me, KODE_NO_RESOURCES when the
 *         request could not be posted.
 */
kode_status_t kode_sys_wifi_frames(QActive *me, bool on, uint8_t channel);

/* ---- Bluetooth, AO_Radio: one kind, a scan ----
 * The listen the console's `ble_scan` runs, for @p ms. A device that
 * advertises repeatedly is listed once, at its strongest. The devices are a
 * listing: AO_Radio posts one BLE_SCAN_ENTRY_SIG per device to @p me while
 * its queue keeps KODE_SYS_LIST_FREE_SLOTS free, then the answer. It shares
 * the Wi-Fi scan's one slot and rules, for its own radio: the newest
 * Bluetooth request wins, and a newer one - a listen, Bluetooth switched -
 * ends this one with @c rc KODE_CANCELLED, after which its asker does not
 * listen again at once; it waits for the link's bring-up, the reconcile
 * chain, a join and the listen it replaces, and nothing longer; with a Wi-Fi
 * scan, the autojoin round, the production row or an install holding the
 * radio, it is answered at once with @c rc
 * KODE_NO_RESOURCES. The autojoin round runs each time the link comes up with
 * Wi-Fi on, and a listen owed behind that bring-up is refused when the round
 * starts, so the first listen asked on a cold link with Wi-Fi on is nearly
 * always busy: ask again once the round ends. With Bluetooth off in Settings
 * it is answered at once with @c rc KODE_DENIED, in every state, and so it is
 * while the app's rest has the radio (KODE_SYS_REST_RADIO). Without
 * CONFIG_KODEOS_BLE the request is refused at once with KODE_DENIED.
 */

#define KODE_SYS_BLE_SCAN_MAX     24U     /**< The most devices one listen keeps: the first heard. */
#define KODE_SYS_BLE_SCAN_MS_MIN  500U    /**< The shortest listen, ms.                 */
#define KODE_SYS_BLE_SCAN_MS_MAX  30000U  /**< The longest listen, ms.                  */
#define KODE_SYS_BLE_ADDR_MAX     18U     /**< Bytes of an address as text, NUL included. */

/** @brief One device a listen heard, as the standard layer hands it on. */
typedef struct {
    char   name[KODE_SYS_BLE_NAME_MAX];     /**< Its name, cut to fit; "" when it gave none. */
    char   address[KODE_SYS_BLE_ADDR_MAX];  /**< "c0:00:00:00:00:01", as `ble_scan` prints it. */
    int8_t rssi;                            /**< Strength, dBm.                              */
} kode_sys_ble_device_t;

/* cppcheck-suppress misra-c2012-2.3 ; an entry's name for the apps that read it, never used inside the SDK */
/** @brief One device (BLE_SCAN_ENTRY_SIG): @c addr, @c rssi, @c name, @c addr_type, @c mfg_len, @c mfg, @c svc_n, @c svc16. */
typedef BleScanEvt kode_sys_ble_scan_entry_t;

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/**
 * @brief Answers kode_sys_ble_scan() (BLE_SCAN_RSP_SIG): @c rc, KODE_OK when the listen
 *        ended, KODE_ERROR when it failed or the link went, KODE_NO_RESOURCES when the
 *        radio was busy (ask again), KODE_DENIED with the radio at rest for the app
 *        (@c rest true) or Bluetooth off in Settings (@c rest false), KODE_CANCELLED when a
 *        newer Bluetooth request took its place (do not ask again at once); @c seen, the
 *        devices handed over; @c more, entries left out.
 */
typedef ScanRspEvt kode_sys_ble_scan_answer_t;

/**
 * @brief Listen for Bluetooth devices.
 * @param me The asking AO; BLE_SCAN_ENTRY_SIG brings each device, then BLE_SCAN_RSP_SIG
 *           the answer, its @c rc as kode_sys_ble_scan_answer_t says.
 * @param ms How long, KODE_SYS_BLE_SCAN_MS_MIN to KODE_SYS_BLE_SCAN_MS_MAX.
 * @return As the requests' rules above; KODE_DENIED also for @p ms out of range.
 */
kode_status_t kode_sys_ble_scan(QActive *me, uint32_t ms);

/* ---- Bluetooth advertisements, AO_Radio: hearing every one around ----
 * The host stack can listen passively, with no end, and say what it hears:
 * one record per advertisement, as the stack reported it (the advertiser's
 * address and its kind, the level and the payload as on the air). Nothing is
 * sent, no device is connected to and none is listed once: a device that
 * advertises ten times a second is ten records. The radio listens all the
 * time while the stream is on, so a BLE console goes slower meanwhile.
 * AO_Radio posts the records to @p me, never publishes them, the first
 * after the answer that says on, and keeps half of its queue free
 * (KQP_HEARD_MARGIN slots at least, so @p me needs a queue longer than
 * that): what does not fit is dropped and counted in the next record's
 * @c dropped and in the stream's last answer, never asserted. It never
 * brings Bluetooth up: with it off in Settings, or its stack down, the
 * answer is KBLE_HEARD_BLE_OFF.
 *
 * One AO listens at a time, and the newest Bluetooth request wins, as it
 * does between two listens (kode_sys_ble_scan()). A start ends the listen
 * somebody asked for, whose answer says KODE_CANCELLED, and another AO's
 * request takes the stream. A newer listen ends the stream in turn, and so
 * do the radio check's name find and the production row's scan as they
 * start: @p me is told KBLE_HEARD_CANCELLED at once. A Wi-Fi request ends
 * nothing of it. Behind what is not cut (a Wi-Fi scan somebody asked for,
 * the board's own round, the radio check, the production row, an install,
 * an update) a start is answered KBLE_HEARD_BUSY: ask again. So the radio
 * check and the production row end a stream, and a stream never ends them:
 * the host has one scan, and a check of the board does not wait on an app. Bluetooth switched off, the board's rest, a C5 update and the link
 * going end the stream too, each with its reason. A stream that was ended
 * does not come back by itself: ask again. For an Active Object only: a
 * task has no such call. Without CONFIG_KODEOS_BLE the request is refused at
 * once with KODE_DENIED.
 */

/* cppcheck-suppress misra-c2012-2.3 ; an answer's name for the apps that read it, never used inside the SDK */
/** @brief Answers every request and ends every stream (BLE_HEARD_STATE_SIG): @c on, @c why (kble_heard_why_t), @c heard since the start and @c dropped. A stop the worker could not take is @c on with @c why KBLE_HEARD_BUSY: ask again. A stop asked again while the first is still being served shares its answer. */
typedef BleHeardStateEvt kode_sys_ble_heard_state_t;

/* cppcheck-suppress misra-c2012-2.3 ; a record's name for the apps that read it, never used inside the SDK */
/** @brief One advertisement heard (BLE_HEARD_SIG): @c addr, @c addr_type (KBLE_HEARD_ADDR_*), @c rssi (KBLE_HEARD_RSSI_NONE when not measured), @c pdu (KBLE_HEARD_PDU_*), @c len, @c data and @c dropped, the stream's total so far. */
typedef BleHeardEvt kode_sys_ble_heard_t;

/**
 * @brief Start or stop hearing every BLE advertisement around. Passive: nothing is sent.
 * @param me The asking AO; the two signals above come to it, the answer
 *           always, in every state of the link.
 * @param on true to listen, false to stop.
 * @return As the requests' rules of this header: KODE_DENIED without
 *         CONFIG_KODEOS_BLE or for a NULL @p me, KODE_NO_RESOURCES when the
 *         request could not be posted, KODE_OK.
 */
kode_status_t kode_sys_ble_heard(QActive *me, bool on);

/* =========================================================================
 * Immediate calls
 *
 * Each reads a copy, a flag or a pin, or subscribes the calling AO, and
 * returns: it posts nothing, and waits on nothing but a lock held for
 * microseconds, except kode_sys_nvs_get(), whose lock a flash write elsewhere
 * holds for milliseconds. Safe from an AO and from any task, except where the
 * call says otherwise.
 * ========================================================================= */

/* ---- Time ---- */

/**
 * @brief Milliseconds since boot.
 * @return The count, wrapping after roughly 49 days.
 */
uint32_t kode_sys_time_ms(void);

/**
 * @brief This board's serial, "KODE78YR5EEV0XS": no separators, safe in a topic, a filename or a URL.
 * @return A string owned by kodeOS, valid for the life of the firmware; never
 *         NULL, and empty when the board could not read its factory MAC.
 */
const char *kode_sys_device_id(void);

/**
 * @brief The wall clock as Unix seconds (UTC).
 * @note A time restored after a power cut counts as known and can lag by as long as the board had no power.
 * @param[out] unix_s Filled on KODE_OK only.
 * @return KODE_OK on a known clock; KODE_ERROR while it is unknown (no SNTP,
 *         `time set` or saved value); KODE_DENIED if @p unix_s is NULL.
 */
kode_status_t kode_sys_clock_read(int64_t *unix_s);

/** @brief A moment of local time, broken down; the extended layer's kode_time_t. */
typedef struct {
    uint16_t year;     /**< The year itself: 2026.                       */
    uint8_t  month;    /**< 1 (January) to 12.                           */
    uint8_t  day;      /**< The day of the month, 1 to 31.               */
    uint8_t  hour;     /**< 0 to 23.                                     */
    uint8_t  minute;   /**< 0 to 59.                                     */
    uint8_t  second;   /**< 0 to 59, 60 for a leap second.               */
    uint8_t  weekday;  /**< 0 = Sunday to 6 = Saturday.                  */
} kode_sys_time_t;

/**
 * @brief The wall clock as local time, in the zone the system keeps.
 *
 * The zone is the setting `config key="zone"`, a POSIX TZ string AO_Boot
 * applies at boot and on every change; UTC while none is stored. A reading
 * takes the C library's environment lock for one conversion, the lock a change
 * of zone takes too, so it is wholly one zone's.
 *
 * @note A time restored after a power cut counts as known and can lag by as long as the board had no power.
 * @param[out] out Filled on KODE_OK only.
 * @return KODE_OK on a known clock; KODE_ERROR while it is unknown (no SNTP,
 *         `time set` or saved value); KODE_DENIED if @p out is NULL.
 */
kode_status_t kode_sys_clock_local(kode_sys_time_t *out);

/* ---- The buttons: for a polling app; an AO subscribes to BUTTON_EVT_SIG ---- */

#define KODE_SYS_BUTTON_UP     0U  /**< Pad up.                                */
#define KODE_SYS_BUTTON_DOWN   1U  /**< Pad down.                              */
#define KODE_SYS_BUTTON_LEFT   2U  /**< Pad left.                              */
#define KODE_SYS_BUTTON_RIGHT  3U  /**< Pad right.                             */
#define KODE_SYS_BUTTON_TOP    4U  /**< The upper individual button.           */
#define KODE_SYS_BUTTON_BOT    5U  /**< The lower individual button.           */
#define KODE_SYS_BUTTON_COUNT  6U  /**< How many buttons there are.            */

/**
 * @brief Which buttons are down: bit (1U << KODE_SYS_BUTTON_x) set = pressed.
 *
 * Bits 0 to 5 are UP, DOWN, LEFT, RIGHT, TOP and BOT; the rest are clear. A
 * press shows after KODE_SYS_BUTTON_SETTLE_MS and a shorter tap shows nowhere,
 * so find an edge by comparing with the previous call. A press injected with
 * `btn` reads as down until the next word about that button.
 * @note Touches no bus.
 * @return The mask; 0 whenever nothing is pressed, and before kode_init().
 */
uint32_t kode_sys_button_read_mask(void);

/**
 * @brief How many presses AO_Buttons has confirmed since boot, injected ones included.
 * @note Unlike the mask it misses no tap between two polls.
 * @param id A KODE_SYS_BUTTON_x, the bit position in kode_sys_button_read_mask().
 * @return The presses since boot; 0 for an id out of range, and before kode_init().
 */
uint32_t kode_sys_button_read_presses(uint8_t id);

/* ---- The audio stream, the haptic hold, the emulations ---- */

/**
 * @brief Put frames into the open stream's ring, as many as fit now.
 * @note From the AO that opened the stream (kode_sys_audio_stream_open()), or its own task.
 * @param me       The AO the open answered.
 * @param frames   16-bit samples; left-right pairs for stereo.
 * @param n        Frames (pairs for stereo).
 * @param channels KODE_SYS_AUDIO_CHANNELS_MONO, or _STEREO played as their mean.
 * @param taken    Out, may be NULL: the frames the ring took.
 * @return KODE_OK when all fitted; KODE_TIMEOUT when the ring took fewer;
 *         KODE_DENIED when @p me did not open the stream, or a bad argument.
 */
kode_status_t kode_sys_audio_stream_write(QActive const *me, const int16_t *frames, size_t n,
                                          uint8_t channels, size_t *taken);

/**
 * @brief Take the frames the reader @p me opened has for it. Never waits.
 * @note A recording that has ended still hands out what it holds, until @p me
 *       closes it or another reader opens.
 * @param me     The AO that opened it.
 * @param frames Where they go: room for @p n.
 * @param n      The most to take.
 * @param got    Out: how many arrived; may be NULL.
 * @return KODE_OK when @p n arrived, KODE_TIMEOUT when fewer have so far;
 *         once the recording has ended and what it held is read,
 *         KODE_NO_RESOURCES when @p me fell KODE_SYS_AUDIO_MIC_FRAMES behind,
 *         KODE_IO_ERROR when the codec failed, KODE_DENIED when it was
 *         stopped. KODE_DENIED too when @p me has no reader or @p frames is
 *         NULL.
 */
kode_status_t kode_sys_audio_mic_read(QActive const *me, int16_t *frames, size_t n, size_t *got);

/**
 * @brief Whether a hold is on, whoever started it.
 * @return true from a hold's request until its stop is requested, or it ends.
 */
bool kode_sys_haptic_is_holding(void);

/**
 * @brief Whether the Dot is presenting an emulated card.
 * @return true from the window coming up until its reader is released.
 */
bool kode_sys_nfc_is_emulating(void);

/**
 * @brief Whether a tag is being emulated.
 * @return true from the start's KODE_OK until the stop ends.
 */
bool kode_sys_rfid_is_emulating(void);

/* ---- The screen: AO_Display's word on the glass ---- */

/**
 * @brief Whether the display is asleep: by kode_sys_screen_sleep(), or by the board's own rest.
 * @return true from the moment the link is down until the glass is back.
 */
bool kode_sys_screen_is_asleep(void);

/* ---- Touch: AO_Touch's reports of the finger ---- */

/**
 * @brief Subscribe @p me to TOUCH_EVT_SIG, AO_Touch's report of the finger, and link AO_Touch.
 *
 * Each press, each move while pressed and each release arrives as a
 * TouchEvt: the point, whether the finger is down, the time it was read,
 * whether a release is a still contact that stopped counting as a finger
 * (`stale`), and whether a console line from the Kode channel or a cron entry
 * injected it (`remote`).
 * A bare subscription to TOUCH_EVT_SIG links nothing, so no AO_Touch starts
 * and nothing arrives: this call is that subscription with its owner linked.
 * kscreen subscribes its own owner; an AO that reads touch by hand calls this.
 * @param me The listening AO, started.
 * @return KODE_OK; KODE_DENIED when @p me is NULL or not started.
 */
kode_status_t kode_sys_touch_subscribe(QActive *me);

/* ---- The console's output: AO_Log's count of lines waiting for its ports ---- */

/**
 * @brief Whether the console is behind, so a producer of many records waits before its next slice.
 * @note The slowest attached port decides: BLE carries far fewer lines than the
 *       cable. kodeOS's own listings pace themselves on the same answer.
 * @return true while the output is backed up, so ask again shortly; false
 *         when the console keeps up.
 */
bool kode_sys_console_congested(void);

/* ---- The store: strings kept across resets under keys you choose; plain flash, readable by any console and app, not a vault ---- */

/* The canonical values are kqp_config.h's; guarded so a file seeing both has one. */
#ifndef KODE_SYS_NVS_KEY_MAX
#define KODE_SYS_NVS_KEY_MAX    16U   /**< Key ceiling, terminator included. */
#endif
#ifndef KODE_SYS_NVS_VALUE_MAX
#define KODE_SYS_NVS_VALUE_MAX 192U   /**< Value ceiling, terminator included. */
#endif

/**
 * @brief Read back what is stored under @p key: an app's own value, else the
 *        common one kodeOS's console sets with `nvs_set`.
 * @note Waits on the store's lock while another task writes or erases flash.
 *       Not from a kode_worker job. The command kode_sys_nvs_set() stores a
 *       value from an Active Object, kode.h's kode_setting_set() from a task.
 * @param key At most KODE_SYS_NVS_KEY_MAX - 1 characters, not empty.
 * @param out Destination, NUL-terminated on KODE_OK and untouched otherwise.
 * @param cap Size of @p out; a value that does not fit is an error, not a truncation. KODE_SYS_NVS_VALUE_MAX always fits.
 * @return KODE_OK. KODE_DENIED when nothing is stored under @p key (an
 *         unprovisioned board, not a fault), from a kode_worker job, and for
 *         an unusable @p key, a NULL @p out or a zero @p cap. Otherwise the
 *         store's status.
 */
kode_status_t kode_sys_nvs_get(const char *key, char *out, size_t cap);

/* ---- MQTT and Wi-Fi state ---- */

/**
 * @brief Whether the client is connected right now.
 * @return true when connected; false otherwise, and in a build without CONFIG_KODEOS_NET.
 */
bool kode_sys_mqtt_is_connected(void);

#define KODE_SYS_MQTT_STATE_DOWN        0U  /**< No client, or it has been stopped.  */
#define KODE_SYS_MQTT_STATE_CONNECTING  1U  /**< Started; waiting for the broker.    */
#define KODE_SYS_MQTT_STATE_UP          2U  /**< Connected.                          */

#define KODE_SYS_MQTT_ERR_NONE     0U  /**< No failure.                                  */
#define KODE_SYS_MQTT_ERR_NO_NET   1U  /**< The board has no address.                    */
#define KODE_SYS_MQTT_ERR_REFUSED  2U  /**< The broker or the transport said no, or no client was up to take a publish, subscribe or unsubscribe. */
#define KODE_SYS_MQTT_ERR_TIMEOUT  3U  /**< Nothing answered in time.                    */
#define KODE_SYS_MQTT_ERR_BUSY     4U  /**< The Kode channel holds the client.           */

/** @brief Where the MQTT client stands and AO_Net's last answer about it. */
typedef struct {
    uint8_t  state;                      /**< KODE_SYS_MQTT_STATE_x.                          */
    uint8_t  err;                        /**< KODE_SYS_MQTT_ERR_x of the last answer.         */
    uint32_t answers;                    /**< Answers since boot; a change means a new one.   */
    char     uri[KODE_MQTT_URI_MAX];     /**< The broker; "" before the first connect.        */
    bool     channel;                    /**< The Kode channel holds the client.              */
} kode_sys_mqtt_status_t;

/**
 * @brief Read where the client stands.
 * @note The fields are read one by one, so an answer between them can pair a
 *       state with the next answer's error.
 * @param out The status.
 * @return KODE_OK; KODE_DENIED for a NULL @p out, and without CONFIG_KODEOS_NET.
 */
kode_status_t kode_sys_mqtt_status(kode_sys_mqtt_status_t *out);

#define KODE_SYS_WIFI_STATE_IDLE          0U  /**< Nothing tried yet.                    */
#define KODE_SYS_WIFI_STATE_CONNECTING    1U  /**< Joining a network.                    */
#define KODE_SYS_WIFI_STATE_GOT_IP        2U  /**< Joined, with an address.              */
#define KODE_SYS_WIFI_STATE_DISCONNECTED  3U  /**< Left or lost the network.             */

/** @brief Where the Wi-Fi connection stands. */
typedef struct {
    uint8_t  state;                          /**< KODE_SYS_WIFI_STATE_x.                           */
    uint32_t ip4;                            /**< Network byte order; 0 without an address.        */
    char     ssid[KODE_SYS_WIFI_SSID_MAX];   /**< The network joined or being joined; "" for none. */
} kode_sys_wifi_status_t;

/**
 * @brief Read where the connection stands.
 * @note The state and the name are read one by one, so a drop between them can
 *       read GOT_IP with an empty name.
 * @param out The status; address and name are 0 and "" unless connecting (name)
 *            or connected (both).
 * @return KODE_OK; KODE_DENIED for a NULL @p out, and without CONFIG_KODEOS_WIFI.
 */
kode_status_t kode_sys_wifi_status(kode_sys_wifi_status_t *out);

/* ---- Bluetooth: the user's switch ---- */

/**
 * @brief Whether Bluetooth is on in Settings, the `ble` flag AO_Radio keeps.
 * @note Naming it links AO_Radio, as every Bluetooth call does.
 * @return true when it is on; false when it is off, or without CONFIG_KODEOS_BLE.
 */
bool kode_sys_ble_enabled(void);

/* ---- Bluetooth: the app's own GATT service, served by AO_Radio's driver ----
 * One service, declared at file scope with KODE_SYS_BLE_SERVICE(): it defines
 * the one constant the driver finds by name each time it builds the
 * attribute table, at the host's start. An app that declares none pays
 * nothing, and the table is the console's alone. Declare it in the file that
 * holds app_main(), or in one the app otherwise links: the driver's reference
 * is weak, and a weak reference does not pull an object out of a library.
 *
 * Security is the console's, whatever the build makes it: with console
 * pairing and the passkey on, the default, every characteristic needs an
 * encrypted, authenticated, bonded link, so only a phone bonded in kodeOS
 * with the code on the glass reads, writes or subscribes; with Just Works
 * pairing (no passkey) the link is encrypted and bonded, not authenticated;
 * with console pairing off the service is as open as the console. The
 * console's service stays in the table and in the advert, where
 * CONFIG_KODE_BLE_ADVERTISE_APP_SERVICE puts the app's UUID instead; the
 * service needs CONFIG_KODEOS_BLE_CONSOLE=y. A table the driver
 * cannot serve (a UUID that is not 128 bits as 8-4-4-4-12 hex, no
 * characteristics or more than KODE_SYS_BLE_CHARS_MAX, a name missing, too
 * long or used twice, properties that are none of the three) is left out
 * whole with one log line;
 * kode_sys_ble_service_fault() says why, and every call below is DENIED.
 * Without CONFIG_KODEOS_BLE_CONSOLE, whose pairing it needs, it is always
 * left out.
 *
 * A value is what a read gets. A notification goes into a ring in PSRAM that
 * NimBLE's host task drains, and shares the link with the console. A
 * characteristic with KODE_SYS_BLE_QUEUED has a queue instead of a value:
 * each read takes the oldest value pushed, so a central that reads until it
 * gets 0 bytes drains it. A value longer than one read is read in parts, and
 * taken with its last part. The set, the notify, the push and the clear are
 * commands to AO_Radio (above, beside the scan response's name). A write
 * arrives as a copy in BLE_APP_WRITE_SIG, each edge of the link as
 * BLE_APP_LINK_SIG, and each value a read takes as BLE_APP_TAKEN_SIG, to the
 * AOs subscribed with kode_sys_ble_subscribe().
 */

#define KODE_SYS_BLE_CHARS_MAX      4U     /**< Characteristics one service may have.            */
#define KODE_SYS_BLE_VALUE_MAX      KQP_BLE_APP_VALUE_MAX  /**< Bytes of a value: CONFIG_KODE_BLE_APP_VALUE_MAX, 244 by default. */
#define KODE_SYS_BLE_CHAR_NAME_MAX  16U    /**< Bytes of a characteristic's name, NUL included.  */
#define KODE_SYS_BLE_FAULT_MAX      80U    /**< Bytes of the reason a service is left out, NUL included. */
#define KODE_SYS_BLE_READ           0x01U  /**< A central may read the value.                    */
#define KODE_SYS_BLE_WRITE          0x02U  /**< A central may write it.                          */
#define KODE_SYS_BLE_NOTIFY         0x04U  /**< A central may subscribe to its notifications.    */
#define KODE_SYS_BLE_QUEUED         0x08U  /**< Reads take the values pushed, oldest first; a read of
                                            *   an empty queue gets 0 bytes. A read.              */
#define KODE_SYS_BLE_QUEUE_SLOTS    8U     /**< Values one queued characteristic holds.          */

/** @brief One characteristic of the app's service. */
typedef struct {
    const char *name;   /**< 1 to KODE_SYS_BLE_CHAR_NAME_MAX - 1 bytes, unique in the service. */
    const char *uuid;   /**< 128 bits as text, "6e400002-b5a3-f393-e0a9-e50e24dcca9e".          */
    uint8_t     props;  /**< KODE_SYS_BLE_READ, _WRITE, _NOTIFY and _QUEUED, at least one.     */
} kode_sys_ble_char_t;

/** @brief The app's service: what KODE_SYS_BLE_SERVICE() defines. */
typedef struct {
    const char                *uuid;   /**< 128 bits as text, as a characteristic's.   */
    const kode_sys_ble_char_t *chars;  /**< Its characteristics, in table order.       */
    size_t                     count;  /**< How many; 1 to KODE_SYS_BLE_CHARS_MAX.      */
} kode_sys_ble_service_t;

/* The constant's linkage: C's, in C++ too, which the driver's reference has. */
#ifdef __cplusplus
#define KODE_SYS_BLE_LINKAGE_ extern "C"   /**< The constant's linkage in C++. */
#else
/* cppcheck-suppress misra-c2012-2.5 ; an app expands it, through KODE_SYS_BLE_SERVICE() */
#define KODE_SYS_BLE_LINKAGE_ extern       /**< The constant's linkage in C.   */
#endif

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that declare a service, never used inside the SDK */
/**
 * @brief Declare the app's service: @p uuid_ and the array @p chars_ of
 *        kode_sys_ble_char_t, at file scope, followed by a semicolon.
 *
 * Defines the constant kode_ble_app_service, the one name the driver looks
 * for; a second service in the same app is a link error.
 */
#define KODE_SYS_BLE_SERVICE(uuid_, chars_) \
    KODE_SYS_BLE_LINKAGE_ const kode_sys_ble_service_t kode_ble_app_service; \
    const kode_sys_ble_service_t kode_ble_app_service = { \
        (uuid_), (chars_), sizeof(chars_) / sizeof((chars_)[0]) }

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that declare a service, never used inside the SDK */
/**
 * @brief Declare one of several services the app may serve: the constant
 *        @p name_, with @p uuid_ and the array @p chars_ of
 *        kode_sys_ble_char_t, at file scope, followed by a semicolon.
 *
 * Nobody serves it until kode_sys_ble_service_select() names it.
 */
/* cppcheck-suppress misra-c2012-20.7 ; name_ is the name of the object declared, which no parenthesis can wrap */
#define KODE_SYS_BLE_SERVICE_NAMED(name_, uuid_, chars_) \
    const kode_sys_ble_service_t name_ = { \
        (uuid_), (chars_), sizeof(chars_) / sizeof((chars_)[0]) }

/* cppcheck-suppress misra-c2012-2.5 ; a name for the apps that serve the battery, never used inside the SDK */
/**
 * @brief Serve the standard Battery service, at file scope, followed by a semicolon.
 *
 * The Bluetooth SIG's Battery (0x180F) with Battery Level (0x2A19), from
 * AO_Power's readings (POWER_EVT_SIG), beside the app's own service and
 * behind the same security. Defines the constant kode_ble_battery_service,
 * the name the driver looks for.
 */
#define KODE_SYS_BLE_BATTERY_SERVICE() \
    KODE_SYS_BLE_LINKAGE_ const uint8_t kode_ble_battery_service; \
    const uint8_t kode_ble_battery_service = 1U

/* cppcheck-suppress misra-c2012-2.3 ; an event's name for the apps that read it, never used inside the SDK */
/**
 * @brief A central wrote to the app's service (BLE_APP_WRITE_SIG): @c chr, its place in
 *        the table; @c name; @c len and @c data, the bytes, NULs included.
 */
typedef BleAppWriteEvt kode_sys_ble_written_t;

/* cppcheck-suppress misra-c2012-2.3 ; an event's name for the apps that read it, never used inside the SDK */
/** @brief A central connected or left (BLE_APP_LINK_SIG): @c connected. */
typedef BleAppLinkEvt kode_sys_ble_link_t;

/* cppcheck-suppress misra-c2012-2.3 ; an event's name for the apps that read it, never used inside the SDK */
/**
 * @brief A read took the oldest value of a queued characteristic
 *        (BLE_APP_TAKEN_SIG): @c chr, its place in the table; @c name; @c left,
 *        the values still queued.
 */
typedef BleAppTakenEvt kode_sys_ble_taken_t;

/**
 * @brief Subscribe @p me to the app's service: BLE_APP_WRITE_SIG,
 *        BLE_APP_LINK_SIG and BLE_APP_TAKEN_SIG, and link AO_Radio.
 *
 * A bare subscription to any of the three links nothing; this call is that
 * subscription with its owner linked.
 *
 * @param me The listening AO, started.
 * @return KODE_OK; KODE_DENIED when @p me is NULL or not started, or without
 *         CONFIG_KODEOS_BLE.
 */
kode_status_t kode_sys_ble_subscribe(QActive *me);

/**
 * @brief Whether the app's service is declared and left out, and why.
 * @param why Receives the reason as a sentence when this answers true; may be NULL.
 * @param cap Bytes @p why holds; KODE_SYS_BLE_FAULT_MAX holds every reason.
 * @return true when it is left out; false when it is served or not declared,
 *         and always without CONFIG_KODEOS_BLE.
 */
bool kode_sys_ble_service_fault(char *why, size_t cap);

/**
 * @brief Choose the service the app serves, in place of KODE_SYS_BLE_SERVICE()'s, or none.
 *
 * Read once, when the radio registers its GATT table at Bluetooth's first
 * start in the boot: call it before that, at the app's start. Not stored:
 * the app keeps its own choice and makes this call at each start. Once the
 * table is registered the choice is fixed until the next boot.
 *
 * @param svc A constant KODE_SYS_BLE_SERVICE_NAMED() declared; NULL to serve
 *            no service of the app's.
 * @return KODE_OK when the choice is kept; KODE_DENIED when the table is
 *         registered already (nothing changes, and the log says why once).
 */
kode_status_t kode_sys_ble_service_select(const kode_sys_ble_service_t *svc);

/**
 * @brief How many more values queued characteristic @p chr takes now.
 *
 * A read of the queue's count under its lock, from any task: a push from
 * another task, or a central's read, may change it the next moment.
 *
 * @param chr  The characteristic's name; it carries KODE_SYS_BLE_QUEUED.
 * @param room Receives the count, 0 to KODE_SYS_BLE_QUEUE_SLOTS.
 * @return KODE_OK; KODE_DENIED for a service left out or not declared, a name
 *         no characteristic has, one without KODE_SYS_BLE_QUEUED, a NULL
 *         @p room, or without CONFIG_KODEOS_BLE.
 */
kode_status_t kode_sys_ble_queue_room(const char *chr, size_t *room);

/* ---- The board as a Bluetooth mouse and keyboard --------------------------
 * HID over GATT, served only when asked: kode_sys_ble_hid_select() names the
 * kinds before Bluetooth registers its GATT table, and the table then
 * carries the HID service (0x1812) with the SDK's own report map, Battery
 * and Device Information after the console's and the app's services. A
 * computer or a phone pairs with the board from its own Bluetooth settings.
 * While HID is served the advert carries 0x1812 and the appearance beside
 * the console's UUID, in place of its transmit power. The board takes one
 * link: while a host uses it as a mouse, neither the console nor a phone
 * gets in, and a host bonded as one comes back by itself whenever it sees
 * the board. A firmware that serves no HID hangs up on such a host, so the
 * link stays free.
 *
 * A bond is the console's or the HID service's, by what the board was when
 * it was made, and opens that one alone. A device paired while HID is served
 * is a host: it gets the reports and never the console. A device paired
 * while it is not, the phone for one, has the console and is never sent a
 * report, whichever image made the bond. To use the console from a computer
 * that is a host, forget the board on it and pair again while no HID is
 * served.
 *
 * Security is the console's, so with the passkey (the default) a host pairs
 * with a code. In an app that is the one case a new device pairs outside
 * kodeOS: kode_sys_ble_pair_open() opens the time to pair, the code arrives
 * as BLE_PAIR_SIG to the AOs subscribed with kode_sys_ble_pair_subscribe(),
 * and the app shows it. HID needs CONFIG_KODEOS_BLE_CONSOLE_PAIRING.
 *
 * A report is a command to AO_Radio that never blocks: it waits in a ring of
 * KODE_SYS_BLE_HID_RING_SLOTS for the link, and a full ring refuses it. A
 * keyboard report says which keys are down now, so the one that lets them go
 * follows it. That one, a report with nothing down, is never refused for
 * want of room: it is sent behind what is queued. kode_sys_ble_hid_tap() and
 * kode_sys_ble_hid_click() press and let go in one call, both or neither. */

#define KODE_SYS_BLE_HID_MOUSE       0x01U  /**< A mouse: three buttons, x, y and a wheel.     */
#define KODE_SYS_BLE_HID_KEYBOARD    0x02U  /**< A keyboard: eight modifiers and six keys.     */
#define KODE_SYS_BLE_HID_KEYS_MAX    6U     /**< Keys one keyboard report holds down.          */
#define KODE_SYS_BLE_HID_KEY_MAX     101U   /**< The last key the report map declares, a usage ID. */
#define KODE_SYS_BLE_HID_RING_SLOTS  16U    /**< Reports that wait for the link.               */
#define KODE_SYS_BLE_PAIR_SHOW       1U     /**< kode_sys_ble_pair_t.phase: show @c passkey.   */
#define KODE_SYS_BLE_PAIR_DONE       2U     /**< kode_sys_ble_pair_t.phase: it ended, @c outcome says how. */
#define KODE_SYS_BLE_PAIR_REFUSED    3U     /**< kode_sys_ble_pair_t.phase: a device asked outside the time to pair and was hung up on, with no code. */
#define KODE_SYS_BLE_PAIR_OK         0U     /**< kode_sys_ble_pair_t.outcome: bonded.          */

/* cppcheck-suppress misra-c2012-2.3 ; an event's name for the apps that read it, never used inside the SDK */
/**
 * @brief A pairing wants a code shown, has ended, or was refused (BLE_PAIR_SIG):
 *        @c phase; @c passkey, six digits, in SHOW; @c outcome in DONE. A
 *        refusal is told at most once in KODE_BLE_PAIR_REFUSED_QUIET_MS.
 */
typedef BlePairEvt kode_sys_ble_pair_t;

/**
 * @brief Choose the kinds of HID device the board is; 0 for none.
 *
 * Read once, when the radio registers its GATT table at Bluetooth's first
 * start in the boot: call it before that, at the app's start. Not stored:
 * the app makes this call at each start.
 *
 * @param kinds KODE_SYS_BLE_HID_MOUSE, KODE_SYS_BLE_HID_KEYBOARD, both, or 0.
 * @return KODE_OK when the choice is kept; KODE_DENIED for a kind that does
 *         not exist, once the table is registered, or in a build without
 *         CONFIG_KODEOS_BLE_CONSOLE_PAIRING.
 */
kode_status_t kode_sys_ble_hid_select(uint8_t kinds);

/**
 * @brief Whether a host is subscribed to the reports of every kind served.
 * @return true when a report sent now reaches the host; from any task.
 */
bool kode_sys_ble_hid_ready(void);

/**
 * @brief Send one mouse report. Movement and wheel are relative.
 * @param buttons Bit 0 left, bit 1 right, bit 2 middle.
 * @param dx      Right, -127 to 127.
 * @param dy      Down, -127 to 127.
 * @param wheel   Up, -127 to 127.
 * @return KODE_OK when queued for the link; KODE_DENIED when the mouse is not
 *         served or no host is subscribed to it; KODE_NO_RESOURCES when the
 *         ring is full: send it again, or the sum. A report of no button and
 *         no movement is never refused for want of room.
 */
kode_status_t kode_sys_ble_hid_mouse(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel);

/**
 * @brief Press the mouse's buttons and let them go: two reports, both queued or neither.
 * @param buttons Bit 0 left, bit 1 right, bit 2 middle; at least one.
 * @return As kode_sys_ble_hid_mouse(); KODE_DENIED for no button too.
 */
kode_status_t kode_sys_ble_hid_click(uint8_t buttons);

/**
 * @brief Send one keyboard report: the keys held down now.
 * @param modifiers The eight modifier bits, left Control first.
 * @param keys      KODE_SYS_BLE_HID_KEYS_MAX usage IDs up to
 *                  KODE_SYS_BLE_HID_KEY_MAX, 0 for none; copied. NULL for no
 *                  key down.
 * @return As kode_sys_ble_hid_mouse(), for the keyboard. A report with
 *         nothing down is never refused for want of room.
 */
kode_status_t kode_sys_ble_hid_keys(uint8_t modifiers, const uint8_t *keys);

/**
 * @brief Press one key with its modifiers and let it go: two reports, both queued or neither.
 * @param modifiers The eight modifier bits, left Control first.
 * @param key       A usage ID, 1 to KODE_SYS_BLE_HID_KEY_MAX.
 * @return As kode_sys_ble_hid_mouse(), for the keyboard; KODE_DENIED for a
 *         key out of range too.
 */
kode_status_t kode_sys_ble_hid_tap(uint8_t modifiers, uint8_t key);

/**
 * @brief Open the time to pair a new device: five minutes, as kodeOS's Pair new device.
 *
 * In an app only while the HID service is served; the code to show arrives
 * as BLE_PAIR_SIG. With a device connected the time starts when it leaves.
 *
 * @return KODE_OK when asked; KODE_DENIED in an app that serves no HID, or
 *         without CONFIG_KODEOS_BLE; KODE_NO_RESOURCES when AO_Radio's
 *         queue had no room, and nothing was asked.
 */
kode_status_t kode_sys_ble_pair_open(void);

/**
 * @brief Subscribe @p me to the pairings: BLE_PAIR_SIG, and link AO_Radio.
 * @param me The listening AO, started.
 * @return KODE_OK; KODE_DENIED when @p me is NULL or not started, or without
 *         CONFIG_KODEOS_BLE.
 */
kode_status_t kode_sys_ble_pair_subscribe(QActive *me);

/* ---- The battery: AO_Power's last reading ---- */

#define KODE_SYS_CHARGE_NONE  0U  /**< Not charging.                     */
#define KODE_SYS_CHARGE_PRE   1U  /**< Pre-charge, the cell is very low. */
#define KODE_SYS_CHARGE_FAST  2U  /**< Constant current or voltage.      */
#define KODE_SYS_CHARGE_DONE  3U  /**< Termination reached.              */

/** @brief AO_Power's last reading. */
typedef struct {
    uint16_t vbat_mv;   /**< The cell, mV: the gauge's when it answers, else the PMIC's in 20 mV steps. */
    uint8_t  soc_pct;   /**< The level, 0-100; only meaningful when gauge_ok.                          */
    uint8_t  charging;  /**< KODE_SYS_CHARGE_x.                                                        */
    bool     vbus;      /**< The PMIC sees a good input.                                               */
    bool     gauge_ok;  /**< The fuel gauge answered for this reading.                                 */
} kode_sys_battery_t;

/**
 * @brief The battery as AO_Power last read it.
 * @param out Receives the reading.
 * @return KODE_OK with a copy; KODE_DENIED before AO_Power's first reading,
 *         and when @p out is NULL.
 */
kode_status_t kode_sys_battery_read(kode_sys_battery_t *out);

/* cppcheck-suppress misra-c2012-2.3 ; an announcement's name for the apps that read it, never used inside the SDK */
/**
 * @brief Says the cell is critical on battery, or no longer
 *        (POWER_CRITICAL_SIG, published): @c critical.
 *
 * Once per fall, at KODE_POWER_CRITICAL_PCT or under, and always before the
 * readings that switch the board off; over when a cable comes or the level
 * climbs back. AO_Power always runs, so subscribing is all it takes. A
 * kscreen app shows kscreen's notice by handing the event to
 * kscreen_critical(), or its own by handling it itself.
 */
typedef PowerCriticalEvt kode_sys_battery_critical_t;

/* ---- The expansion header J3: pins IO8 to IO21 ----------------------------
 * A pin is named by the IO number the case prints next to its hole, which is
 * the P4 GPIO behind it: IO8 is 8. The first call below claims J3 for the app.
 * None switches the module's supply: that is kode_sys_exp_power(), a command.
 */

#define KODE_SYS_EXP_IO_FIRST       8U      /**< IO8, the first pin.                           */
#define KODE_SYS_EXP_IO_LAST        21U     /**< IO21, the last pin.                           */
#define KODE_SYS_EXP_PWM_HZ_MIN     1U      /**< Lowest PWM frequency, Hz.                     */
#define KODE_SYS_EXP_PWM_HZ_MAX     40000U  /**< Highest PWM frequency, Hz.                    */
#define KODE_SYS_EXP_PWM_DUTY_MAX   1000U   /**< Full duty, in tenths of a percent.            */

/** @brief What an input is pulled to, if anything. */
typedef enum {
    KODE_SYS_GPIO_PULL_NONE = 0,  /**< Leave the net to what the board put on it. */
    KODE_SYS_GPIO_PULL_UP,        /**< The internal pull-up.                      */
    KODE_SYS_GPIO_PULL_DOWN,      /**< The internal pull-down.                    */
} kode_sys_gpio_pull_t;

/** @brief What an interrupt reacts to. */
typedef enum {
    KODE_SYS_GPIO_IRQ_LOW_LEVEL = 0,  /**< While low: a request line held until served.  */
    KODE_SYS_GPIO_IRQ_ANY_EDGE,       /**< On every change: a contact.                   */
    KODE_SYS_GPIO_IRQ_HIGH_LEVEL,     /**< While high: a request line held until served. */
} kode_sys_gpio_irq_t;

/** @brief An interrupt callback. Runs in interrupt context. */
typedef void (*kode_sys_gpio_cb_t)(void *arg);

/** @brief What a pin is doing. */
typedef enum {
    KODE_SYS_EXP_FREE = 0,  /**< High-Z, nobody's.                       */
    KODE_SYS_EXP_IN,        /**< Digital input, with or without a pull.  */
    KODE_SYS_EXP_OUT,       /**< Digital output.                         */
    KODE_SYS_EXP_ADC,       /**< Analog input.                           */
    KODE_SYS_EXP_PWM,       /**< PWM output.                             */
    KODE_SYS_EXP_LENT,      /**< Handed to a peripheral driver, by tag.  */
} kode_sys_exp_mode_t;

/** @brief What a pin is. */
typedef struct {
    uint8_t             gpio;  /**< The GPIO behind the pin: its IO number. */
    bool                adc;   /**< It has an ADC channel.               */
    bool                lp;    /**< It is an LP pin.                     */
    kode_sys_exp_mode_t mode;  /**< What it is doing.                    */
    const char         *tag;   /**< LENT: who holds it. NULL otherwise.  */
} kode_sys_exp_info_t;

/** @brief The kinds of controller an app may take for J3. */
typedef enum {
    KODE_SYS_EXP_I2C = 0,  /**< An I2C controller.   */
    KODE_SYS_EXP_SPI,      /**< A general SPI host.  */
    KODE_SYS_EXP_UART,     /**< A UART.              */
} kode_sys_exp_bus_t;

/**
 * @brief Make @p io a digital input, pulled as @p bias says.
 * @param io   The pin, by IO number.
 * @param bias The pull-up or pull-down, or none.
 * @return KODE_OK. KODE_EXISTS when something else in this image owns J3 (`ps`
 *         says who; the console's `exp` takes it for the boot). KODE_DENIED when
 *         @p io is out of range or lent. KODE_ERROR when the pin refused.
 */
kode_status_t kode_sys_exp_input(uint8_t io, kode_sys_gpio_pull_t bias);

/**
 * @brief Make @p io an output driven to @p level.
 * @param io    The pin, by IO number.
 * @param level The level to drive.
 * @return As kode_sys_exp_input().
 */
kode_status_t kode_sys_exp_output(uint8_t io, bool level);

/**
 * @brief Drive @p io, which must already be an output.
 * @param io    The pin, by IO number.
 * @param level The level to drive.
 * @return KODE_OK. KODE_EXISTS as kode_sys_exp_input(). KODE_DENIED when @p io is
 *         out of range or not an output. Otherwise what the pin answered.
 */
kode_status_t kode_sys_exp_write(uint8_t io, bool level);

/**
 * @brief The level of an input or output pin.
 * @param io The pin, by IO number.
 * @return The level; false for any other pin, and when J3 is not the app's.
 */
bool kode_sys_exp_level(uint8_t io);

/**
 * @brief Read an analog pin, configuring it on the first call.
 * @param io        The pin, by IO number.
 * @param raw        Out: the 12-bit count.
 * @param mv         Out: millivolts.
 * @param calibrated Out: whether @p mv came through the chip's calibration.
 * @return KODE_OK. KODE_EXISTS as kode_sys_exp_input(). KODE_DENIED when @p io has
 *         no ADC channel or is lent, or a pointer is NULL. Otherwise what the
 *         conversion answered.
 */
kode_status_t kode_sys_exp_adc(uint8_t io, uint16_t *raw, int32_t *mv, bool *calibrated);

/**
 * @brief Make @p io a PWM output, or retune one that already is.
 * @param io       The pin, by IO number.
 * @param hz       The frequency.
 * @param duty_x10 The duty in tenths of a percent.
 * @return KODE_OK. KODE_EXISTS as kode_sys_exp_input(). KODE_DENIED for an
 *         argument out of range or a lent pin. KODE_NO_RESOURCES when no
 *         channel or timer is free. KODE_ERROR when the PWM refused.
 */
kode_status_t kode_sys_exp_pwm(uint8_t io, uint32_t hz, uint16_t duty_x10);

/**
 * @brief Attach an interrupt to a pin that is already an input.
 * @param io   The pin, by IO number.
 * @param kind What the interrupt reacts to.
 * @param cb   Runs in interrupt context: it may post a static event with kqp_post_from_isr() or give a semaphore, nothing else.
 * @param arg  Handed back to @p cb.
 * @return KODE_OK. KODE_EXISTS as kode_sys_exp_input(). KODE_DENIED when @p io is
 *         not an input or @p cb is NULL.
 */
kode_status_t kode_sys_exp_irq(uint8_t io, kode_sys_gpio_irq_t kind, kode_sys_gpio_cb_t cb,
                               void *arg);

/**
 * @brief Re-enable @p io's interrupt once it has been served.
 * @note Does nothing when J3 is not the app's.
 * @param io The pin, by IO number.
 */
void kode_sys_exp_irq_enable(uint8_t io);

/**
 * @brief Put @p io back to free and high-Z.
 * @param io The pin, by IO number.
 * @return KODE_OK. KODE_EXISTS as kode_sys_exp_input(). KODE_DENIED when @p io is
 *         out of range or lent.
 */
kode_status_t kode_sys_exp_release(uint8_t io);

/**
 * @brief What @p io is: its GPIO, capabilities, mode and, when lent, who holds it.
 * @param io The pin, KODE_SYS_EXP_IO_FIRST to KODE_SYS_EXP_IO_LAST.
 * @param out Filled; untouched when this does not return KODE_OK.
 * @return KODE_OK; KODE_DENIED when @p io is not on the header or @p out is NULL;
 *         KODE_EXISTS while something else in the image owns the header.
 */
kode_status_t kode_sys_exp_info(uint8_t io, kode_sys_exp_info_t *out);

/**
 * @brief Take pins for a peripheral you drive with ESP-IDF yourself.
 * @note The other kode_sys_exp_* calls on lent pins are refused.
 * @note A UART on lent pins loses bytes during flash writes unless the image sets CONFIG_UART_ISR_IN_IRAM.
 * @param io  The pins.
 * @param n    How many.
 * @param tag  The module's name; a string that outlives the loan.
 * @param gpio Out: the GPIO numbers, one per pin, in the same order.
 * @return KODE_OK. KODE_EXISTS as kode_sys_exp_input(). KODE_DENIED for a bad
 *         argument or a pin that is not free; nothing is lent then.
 */
kode_status_t kode_sys_exp_lend(const uint8_t *io, size_t n, const char *tag, uint8_t *gpio);

/**
 * @brief Give back every pin lent under @p tag, and every controller taken under it (kode_sys_exp_ctrl()).
 * @param tag The loan's name.
 * @return KODE_OK, also when @p tag holds nothing. KODE_EXISTS as
 *         kode_sys_exp_input(). KODE_DENIED for a NULL @p tag.
 */
kode_status_t kode_sys_exp_return(const char *tag);

/**
 * @brief Take an I2C, SPI or UART controller for a module on J3, recorded under @p tag.
 *
 * An app may take the I2C and the SPI host kbsp_exp.h offers (I2C1 and SPI3,
 * or I2C0 and SPI2 with CONFIG_KBSP_APP_LOW_BUSES) and UART0..4 (UART0 only
 * while the console is not a UART); the lowest free one is answered, in IDF's
 * numbering (SPI3 is 2).
 * Books only: install IDF's driver yourself. Call it from one task.
 * @param bus KODE_SYS_EXP_I2C, KODE_SYS_EXP_SPI or KODE_SYS_EXP_UART.
 * @param tag The tag given to kode_sys_exp_lend(); a string that outlives the loan.
 * @param id  Out: the controller's number.
 * @return KODE_OK. KODE_NO_RESOURCES when every one of that kind is held.
 *         KODE_DENIED for a bad argument. KODE_EXISTS while an Active Object
 *         owns the header.
 */
kode_status_t kode_sys_exp_ctrl(kode_sys_exp_bus_t bus, const char *tag, uint8_t *id);

#ifdef __cplusplus
}
#endif

#endif /* KODE_SYS_H_ */
