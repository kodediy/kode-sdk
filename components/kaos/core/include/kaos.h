/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kaos.h
 * @brief kodeOS: every Active Object in the system, and nothing else.
 */
#ifndef KAOS_H_
#define KAOS_H_

#include <stdbool.h>
#include <stddef.h>

#include "sdkconfig.h" /* CONFIG_KODE_LOWPOWER, CONFIG_KODEOS_DUMP_HTTP */
#include "kqp.h"
#include "khal_sync.h"
#include "kode_log.h"
#include "kdrv_slot.h"
#include "kdrv_qmc5883p.h"
#include "kdrv_radio.h"
#include "kdrv_storage.h"
#include "kdrv_kfw.h"        /* kfw_fl_dest_t: where a files block asks to go */
#include "knfc_emulate.h"
#include "kode_functions.h"  /* function_ticket() and the rest of a function that answers */
#include "kode_config.h"     /* kode_config_post(), kode_config_answer() */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Linked or not --------------------------------------------------------
 * An owner starts only when the app links it: kode_init() names each optional
 * start through a weak reference, NULL when the owner is not linked. A door
 * shares its owner's object, so linking a door links the start
 * (tools/check_starts.sh). In the OS role kode_init() names every start strongly.
 *
 * MISRA C:2012 deviation, the only one in this tree: a weak reference to an
 * unlinked module breaks Rule 1.2 (GCC extension), Rule 8.6 (no external
 * definition) and Rule 1.3 (C11 6.9p5). C has no other way to ask the linker
 * whether a module is in the image; GNU ld resolves an undefined weak symbol
 * to 0, and nothing calls through one without kaos_linked() or equivalent.
 * cppcheck sees none of the three, so no site suppresses them.
 */
#define KAOS_WEAK __attribute__((weak))   /**< A reference that does not link what it names. */

/** @brief An owner's start, as kode_init() and the linked-or-not test name it. */
typedef void (*kaos_start_fn_t)(void);

/**
 * @brief Whether the owner whose start is @p start is in the image.
 *
 * Its doors share its object: when this says yes, every door of that owner
 * named weakly resolves too.
 *
 * @param start The owner's start, through a KAOS_WEAK declaration.
 * @return true when the app linked the owner.
 */
bool kaos_linked(kaos_start_fn_t start);

/**
 * @brief Whether @p who is a started Active Object, one an answer can reach.
 *
 * Every door that takes an asker refuses with KODE_DENIED when this says no.
 *
 * @param who The asking AO.
 * @return false for NULL, or an AO not started (priority 0) or out of range.
 */
bool kaos_asker_started(QActive const *who);

/* ---- Parked: an owner the app did not link --------------------------------
 * kode_init() calls one of these for each optional owner found absent. Each
 * claims the owner's resources as `parked(AO_<x>)`, so `ps` names it and an
 * app's kaos_claim() still fails, and leaves the part in its lowest-power safe
 * state. They live in kaos_park.c: a reference to a park never links an owner.
 */
/** @brief AO_Storage absent: claim the slot and the FAT, and switch the card's supply off. */
void kaos_park_storage(void);
/**
 * @brief AO_Radio absent (KODEOS_RADIO=n included): claim the C5.
 *
 * Held in reset on C5_EN, the amplifier with it. With KODEOS_C5_RUN, or with
 * AO_Audio linked (IO4 is the amplifier's enable), reset once and left running.
 */
void kaos_park_c5(void);
/** @brief AO_LedMgr absent: claim the KTD2026 and bring it up dark. */
void kaos_park_led(void);
/** @brief AO_Ir absent: claim the infrared block; it is the C5's, and idle unless asked. */
void kaos_park_ir(void);
/** @brief AO_Nfc absent: claim the ST25R3916B and put it in power-down, its field off. */
void kaos_park_nfc(void);
/** @brief AO_Rfid absent: claim the LF front end; the carrier down, the receiver at rest. */
void kaos_park_rfid(void);
/** @brief AO_Audio absent: claim the ES8311 and power it down; with AO_Radio linked, ask it for the amplifier off. */
void kaos_park_audio(void);
/** @brief AO_Imu absent: claim the QMI8658A and the QMC5883P and leave both at rest. */
void kaos_park_imu(void);
/** @brief AO_Haptic absent: claim the AW86233 and leave it in standby. */
void kaos_park_haptic(void);
/** @brief AO_AppMgr absent: claim the apps region, the mailbox and the kodeOS slot. */
void kaos_park_appmgr(void);
/** @brief AO_Touch absent: claim the CST820; with no AO_Display either, send it to deep sleep (the panel's bring-up would reset it). */
void kaos_park_touch(void);
/** @brief AO_Display absent: claim the panel and ask AO_IoExp to cut its supply, VCI_EN on P7. */
void kaos_park_display(void);

/* ---- AO_LedMgr: owner of the LED ---------------------------------------
 * Subscribes to every LED signal (see kqp_signals.h), so a publisher needs no
 * reference to it; the facade's LED commands post to it directly, and naming
 * it is what links it into an app.
 */
extern QActive * const AO_LedMgr;   /**< The LED owner AO. */
void LedMgr_ctor(void);             /**< Construct it; kaos_ledmgr_start() calls it. */
/** @brief Construct AO_LedMgr and start it at KODE_PRIO_LED, on the queue and stack its own file holds. */
void kaos_ledmgr_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_ledmgr_start() calls it. */
void kaos_ledmgr_register(void);

/**
 * @brief Ask AO_LedMgr to self-test the LED - `test component=led`.
 *
 * Verdict: a published TEST_RESULT_SIG "led". Red, green and blue are lit in
 * turn as LED_TEST_SIG questions; BUTTON_TOP confirms, BUTTON_BOT denies, and
 * KODE_LED_TEST_STEP_MS with no answer fails. Ends on the first unconfirmed colour.
 * While it runs, other LED signals are refused and button presses are answers:
 * no other listener may act on them between LED_TEST_ASK and LED_TEST_DONE.
 */
void led_test_request(void);

/* ---- AO_Ir: owner of the infrared block ---------------------------------
 * Two emitters and a TSOP75338 receiver, wired to the C5 and driven by its
 * infrared service, so infrared needs KODEOS_RADIO; AO_Ir asks AO_Radio for the
 * link (radio_up_request()) when it is down. The receiver stays armed: a remote's
 * frame arrives as a published IR_RX_SIG. It is deaf to its own transmissions
 * plus KODE_IR_ECHO_TAIL_MS. Raw frames are lent by pointer (ir_send_raw_request()).
 */
extern QActive * const AO_Ir;       /**< The infrared owner AO. */
void Ir_ctor(void);                 /**< Construct it; kaos_ir_start() calls it. */
/** @brief Construct AO_Ir and start it at KODE_PRIO_IR, on the queue and stack its own file holds. */
void kaos_ir_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_ir_start() calls it. */
void kaos_ir_register(void);

/* ---- AO_Autotest: the self-test sequencer --------------------------------
 * Owns no device. Holds the table of self-test rows, asks each of its owner
 * one at a time, and publishes what happened: AUTOTEST_BEGIN_SIG,
 * AUTOTEST_ROW_SIG, AUTOTEST_END_SIG. One run at a time, whoever asked.
 */
extern QActive * const AO_Autotest; /**< The sequencer AO. */
void Autotest_ctor(void);           /**< Construct it; kaos_autotest_start() calls it. */
/** @brief Construct AO_Autotest and start it at KODE_PRIO_AUTOTEST, on the queue and stack its own file holds. */
void kaos_autotest_start(void);
/** @brief Register its self-test rows; kaos_autotest_start() calls it. */
void kaos_autotest_register(void);

/**
 * @brief Ask AO_Autotest for a run (AUTOTEST_RUN_REQ_SIG).
 *
 * Answered with AUTOTEST_BEGIN_SIG: taken, busy, or unknown @p name. A run then
 * publishes AUTOTEST_ROW_SIG at each row's start and end, AUTOTEST_HOLD_SIG where
 * `user` waits, and AUTOTEST_END_SIG. All carry @p client; a client reads only its own.
 *
 * @param client AUTOTEST_CLIENT_*: who asks.
 * @param group  AUTOTEST_G_MAIN or AUTOTEST_G_USER, or
 *               AUTOTEST_G_NONE for one row by name.
 * @param name   The row when @p group is AUTOTEST_G_NONE; NULL otherwise.
 */
void autotest_run_request(uint8_t client, uint8_t group, const char *name);

/**
 * @brief End the run in flight (AUTOTEST_CANCEL_REQ_SIG).
 *
 * Only the run's own client may end it. A row in flight finishes first;
 * AUTOTEST_END_SIG says cancelled, and no report is kept.
 *
 * @param client AUTOTEST_CLIENT_*: who asks.
 */
void autotest_cancel_request(uint8_t client);

/**
 * @brief Answer a hold: the run goes on to the rows that need hands
 *        (AUTOTEST_CONTINUE_SIG).
 *
 * @param client AUTOTEST_CLIENT_*: who answers; the run's own client.
 */
void autotest_continue(uint8_t client);

/**
 * @brief Ask for the report kept from the last whole `user` run
 *        (AUTOTEST_REPORT_REQ_SIG).
 *
 * Published as AUTOTEST_REPORT_SIG: one event per row, then a marker with
 * the count, the problems and the time of the run. No report kept is a
 * marker alone, with no rows.
 *
 * @param client AUTOTEST_CLIENT_*: who asks.
 */
void autotest_report_request(uint8_t client);

/**
 * @brief What a row is, in plain words.
 *
 * A constant string of the table, the same for the life of the image.
 *
 * @param id AUTOTEST_ID_*.
 * @return The label; an empty string for an id this build has no row for.
 */
const char *autotest_row_label(uint8_t id);

/**
 * @brief What to tell somebody when a row fails, in plain words.
 *
 * @param id AUTOTEST_ID_*.
 * @return The line; an empty string for an id this build has no row for.
 */
const char *autotest_row_problem(uint8_t id);

/**
 * @brief The word that selects a row on the console.
 *
 * @param id AUTOTEST_ID_*.
 * @return The name; an empty string for an id this build has no row for.
 */
const char *autotest_row_name(uint8_t id);

/* ---- AO_Audio: owner of the audio path ------------------------------------
 * One ES8311 does both directions: the analog MEMS mic into its ADC, the speaker
 * off its DAC through the amplifier. Nothing here blocks: sample moves run on
 * kdrv_es8311's worker and come back as events (its priority rests on this).
 * The codec is closed at rest, opens on demand and closes a couple of seconds
 * after the last job. One activity at a time, no queue: a second is refused.
 * Without a fitted codec it still starts, and refuses every request.
 */
extern QActive * const AO_Audio;    /**< The audio path's owner AO. */
void Audio_ctor(void);              /**< Construct it; kaos_audio_start() calls it. */
/**
 * @brief Construct AO_Audio and start it at KODE_PRIO_AUDIO, on its own queue and
 *        stack, then register its settings.
 */
void kaos_audio_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_audio_start() calls it. */
void kaos_audio_register(void);

/**
 * @brief Ask AO_Audio to emit one tone (AUDIO_TONE_REQ_SIG).
 *
 * @p hz is snapped to the nearest of the eight detector bins, and the outcome
 * reports the snapped value. Posts and returns - safe from an Active Object.
 *
 * @param hz      What to emit. Snapped.
 * @param ms      How long to hold it.
 * @param amp_pct Peak amplitude as a percentage of full scale.
 */
void audio_tone_request(uint16_t hz, uint16_t ms, uint8_t amp_pct);

/**
 * @brief The event audio_tone_request() posts, built for a caller that posts it itself.
 * @param hz      What to emit; snapped by AO_Audio.
 * @param ms      How long to hold it.
 * @param amp_pct Peak amplitude as a percentage of full scale.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *audio_tone_evt(uint16_t hz, uint16_t ms, uint8_t amp_pct);

/**
 * @brief Read, write or dump one codec field (AUDIO_FIELD_REQ_SIG).
 *
 * The same FIELD_OP_* verbs as the PMIC, the gauge and the expander. Answered
 * with a published AUDIO_FIELD_SIG in every state; a dry pool drops the request.
 *
 * @param op    FIELD_OP_GET, FIELD_OP_SET or FIELD_OP_DUMP.
 * @param field kdrv_es8311_field_t, already resolved from its name.
 * @param value For FIELD_OP_SET, in the field's own unit.
 */
void audio_field_request(uint8_t op, uint16_t field, int32_t value);

/**
 * @brief Set the volume, the mic gain or the mute; only the latest value counts
 *        (AUDIO_SETTING_REQ_SIG).
 *
 * Queues at most one request, which writes the value held when handled, so a
 * loop cannot fill AO_Audio's queue. Answered with AUDIO_FIELD_SIG. Safe from an AO.
 *
 * @param field KDRV_ES_VOL, KDRV_ES_MIC_DB or KDRV_ES_OUT_MUTE; any other is ignored.
 * @param value In the field's own unit.
 * @return true when queued or folded into the queued request; false for another
 *         field or a dry pool, and then nothing applies it until the next call.
 */
bool audio_setting_request(uint16_t field, int32_t value);

/**
 * @brief Take the latest value of a setting and open its door again.
 *
 * FOR AO_AUDIO, and for a stand-in that handles AUDIO_SETTING_REQ_SIG.
 *
 * @param field As for audio_setting_request().
 * @return The latest value; 0 for a field without a door.
 */
int32_t audio_setting_take(uint16_t field);

/**
 * @brief Ask AO_Audio to self-test the audio path - `test component=audio`.
 *
 * Verdict: a published TEST_RESULT_SIG "audio". Step 1 listens in silence and
 * refuses a bench too loud; step 2 emits two random frequencies, each of which
 * must come back above the others and above step 1's floor. Readings are logged.
 */
void audio_test_request(void);

/**
 * @brief Ask what the audio path is and what it is set to (AUDIO_INFO_REQ_SIG).
 *
 * Answered within the step, through @p out, generation stamp included. @p out
 * must outlive the request, which the bounded wait on @p done guarantees.
 *
 * @param out  A kdrv_es8311_info_t to fill in.
 * @param done Signalled once @p out is written.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done.
 */
void audio_info_request(void *out, khal_sem_t done, uint32_t gen,
                        uint32_t *ack);

/**
 * @brief Record for @p ms and put the result in @p path (AUDIO_REC_FILE_REQ_SIG).
 *
 * @p path arrives already resolved: AO_Audio does not know the current directory.
 * The bytes go out through AO_Storage's whole-buffer write, with no size ceiling.
 * The outcome is published (AudioFileRspEvt).
 *
 * @param path Absolute, already resolved.
 * @param ms   How long to record.
 */
void audio_record_file_request(const char *path, uint32_t ms);

/**
 * @brief Open the stream, and wake the caller once it is playing
 *        (AUDIO_STREAM_OPEN_REQ_SIG).
 *
 * From a task, never from an AO. Frames then go straight into the driver's ring
 * with kdrv_es8311_stream_write(); the stream holds the codec until closed, and
 * every other sound is refused meanwhile.
 *
 * @param rc   Where the outcome goes, as a kode_status_t.
 * @param done Signalled once the stream is playing, or refused.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done.
 */
void audio_stream_open_request(uint32_t *rc, khal_sem_t done, uint32_t gen,
                               uint32_t *ack);

/**
 * @brief End the stream, and wake the caller once what it held has been heard
 *        (AUDIO_STREAM_CLOSE_REQ_SIG).
 *
 * The same contract as audio_stream_open_request().
 *
 * @param rc   Where the outcome goes, as a kode_status_t.
 * @param done Signalled once the stream has drained, or when there is none.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done.
 */
void audio_stream_close_request(uint32_t *rc, khal_sem_t done, uint32_t gen,
                                uint32_t *ack);

/**
 * @brief Open the microphone's reader, and wake the caller once it records
 *        (AUDIO_MIC_OPEN_REQ_SIG).
 *
 * The same contract as audio_stream_open_request(). Frames are then taken
 * straight from the driver's ring with kdrv_es8311_mic_read(). The reader
 * holds the codec until it is closed or its recording ends, and every other
 * sound is refused meanwhile.
 *
 * @param id   Where the recording's number goes; meant only with KODE_OK. May be NULL.
 * @param rc   Where the outcome goes, as a kode_status_t.
 * @param done Signalled once the microphone records, or refused.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done.
 */
void audio_mic_open_request(uint32_t *id, uint32_t *rc, khal_sem_t done, uint32_t gen,
                            uint32_t *ack);

/**
 * @brief End the reader's recording, and wake the caller once the codec is
 *        free (AUDIO_MIC_CLOSE_REQ_SIG).
 *
 * The same contract as audio_stream_open_request(). What the ring still holds
 * stays readable until the next reader opens.
 *
 * @param rc   Where the outcome goes: KODE_DENIED when none is recording.
 * @param done Signalled once the recording has ended, or when there is none.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done.
 */
void audio_mic_close_request(uint32_t *rc, khal_sem_t done, uint32_t gen,
                             uint32_t *ack);

/*
 * ---- The asks: kode_sys's requests, answered to the asking AO ----
 * Each posts a request carrying its answer (taken from the pool with it) and
 * returns; AO_Audio posts that answer to @p who exactly once, refusals included,
 * so @p who keeps a slot for it. One ask of each kind per asker at a time.
 * Returns KODE_OK when posted; KODE_DENIED for a NULL or unstarted @p who or one
 * still waiting; KODE_NO_RESOURCES when the pool or queue is short, nothing posted.
 */

/**
 * @brief Ask what the audio path is; answered with AUDIO_INFO_RSP_SIG (AudioInfoRspEvt).
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t audio_info_ask(QActive *who);

/**
 * @brief Play @p frames; answered with AUDIO_DONE_SIG once heard or refused.
 * @param who    The asking AO.
 * @param buf    Mono frames at the board's rate, read in place until the answer.
 * @param frames How many.
 * @return As the asks above.
 */
kode_status_t audio_play_ask(QActive *who, const int16_t *buf, uint32_t frames);

/**
 * @brief Record into @p buf; answered with AUDIO_REC_RSP_SIG, @c frames recorded.
 * @param who    The asking AO.
 * @param buf    Written in place, and never after the answer is posted.
 * @param frames The most to record.
 * @return As the asks above.
 */
kode_status_t audio_record_ask(QActive *who, int16_t *buf, uint32_t frames);

/**
 * @brief Record for @p ms into @p path; answered with AUDIO_FILE_RSP_SIG, posted rather than published.
 * @param who  The asking AO.
 * @param path Absolute, already resolved; copied.
 * @param ms   How long to record.
 * @return As the asks above.
 */
kode_status_t audio_record_file_ask(QActive *who, const char *path, uint32_t ms);

/**
 * @brief Open the stream; answered with AUDIO_STREAM_OPEN_RSP_SIG once it plays, or refused.
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t audio_stream_open_ask(QActive *who);

/**
 * @brief Close the stream @p who opened; answered with AUDIO_STREAM_CLOSE_RSP_SIG once it has drained.
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t audio_stream_close_ask(QActive *who);

/**
 * @brief Whether @p who is the AO whose ask opened the stream now playing.
 * @note Reads one atomic AO_Audio publishes; safe from any task.
 * @param who An AO.
 * @return true only while @p who's open stands.
 */
bool audio_stream_writer_is(QActive const *who);

/**
 * @brief Open the microphone's reader; answered with AUDIO_MIC_OPEN_RSP_SIG once it records, or refused.
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t audio_mic_open_ask(QActive *who);

/**
 * @brief Close the reader @p who opened; answered with AUDIO_MIC_CLOSE_RSP_SIG once the codec is free.
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t audio_mic_close_ask(QActive *who);

/**
 * @brief Whether @p who is the AO whose ask opened the reader last opened.
 * @note Reads one atomic AO_Audio publishes; safe from any task. A number read
 *       with kdrv_es8311_mic_id() BEFORE this says true is @p who's recording.
 * @param who An AO.
 * @return true from its open's answer until it closes it or another opens,
 *         past the end of its recording.
 */
bool audio_mic_reader_is(QActive const *who);

/**
 * @brief End the samples recording, or the reader's, early; what was captured
 *        is kept (AUDIO_REC_STOP_REQ_SIG).
 *
 * One stop is queued at a time. Ignored when none runs, and for a file recording.
 */
void audio_rec_stop_request(void);

/**
 * @brief Open the recording stop's door again, once its request is taken.
 *
 * FOR AO_AUDIO, and for a stand-in that handles AUDIO_REC_STOP_REQ_SIG.
 */
void audio_rec_stop_take(void);

/* ---- AO_Imu: owner of the QMI8658A and the QMC5883P ------------------------
 * The IMU, its FIFO included, and the magnetometer beside it. Draining the FIFO
 * empties it, so nothing else touches either part: the haptic row asks this AO
 * for its witness capture. Nothing blocks: parts rest until asked and go back to
 * standby after KODE_SYS_IMU_REST_AFTER_MS. One capture at a time, no queue; a
 * capture nobody drains is disarmed after KODE_IMU_CAPTURE_MAX_MS. A part not
 * fitted is said once and its reads refused.
 */
extern QActive * const AO_Imu;      /**< The IMU's owner AO. */
void Imu_ctor(void);                /**< Construct it; kaos_imu_start() calls it. */
/**
 * @brief Construct AO_Imu and start it at KODE_PRIO_IMU, on its own queue and
 *        stack, then register its settings.
 */
void kaos_imu_start(void);
/** @brief Register its self-test rows; kaos_imu_start() calls it. */
void kaos_imu_register(void);

/* ---- AO_Haptic: owner of the AW86233 ---------------------------------------
 * The LRA driver on the Antenna PCB; this AO is the only code that speaks to it.
 * A buzz is fed from an RTP FIFO this AO refills on its own tick; the FIFO drains
 * in about 5 ms and an underrun stutters, hence its priority above the IMU's.
 * One buzz at a time, no queue: a second is refused. Without the Antenna PCB it
 * still starts, and refuses every request.
 */
/**
 * @brief Whether AO_Display has finished its first bring-up, well or badly.
 *
 * The panel's reset line is also the touch controller's, and that reset can
 * disturb the shared I2C bus: kode_init() waits for this before the rows that
 * probe the bus.
 */
bool kaos_display_settled(void);

extern QActive * const AO_Haptic;   /**< The haptic's owner AO. */
void Haptic_ctor(void);             /**< Construct it; kaos_haptic_start() calls it. */
/**
 * @brief Construct AO_Haptic and start it at KODE_PRIO_HAPTIC, on its own queue and
 *        stack, then register its settings.
 */
void kaos_haptic_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_haptic_start() calls it. */
void kaos_haptic_register(void);

/**
 * @brief Ask AO_Imu for one sample (IMU_READ_REQ_SIG).
 *
 * Answered within the step while the part is awake, about 200 ms later if it
 * rests. Writes @p out, @p rc, @p ack (a release), then signals @p done. @p out
 * is facade storage, never a stack frame: the wait is bounded. A @p gen that no
 * longer matches @p cur has nobody waiting, and nothing is written. Refused
 * (KODE_IO_ERROR) when not fitted, KODE_DENIED while a row or capture holds it.
 *
 * @param out  A kdrv_qmi8658_sample_t*. Written only on KODE_OK.
 * @param rc   The read's kode_status_t. May be NULL.
 * @param done Signalled once @p out and @p rc are written.
 * @param gen  The requester's tag for this request.
 * @param cur  The requester's current tag; NULL means always answered.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 */
void imu_read_request(void *out, uint32_t *rc, khal_sem_t done, uint32_t gen,
                      uint32_t const *cur, uint32_t *ack);

/**
 * @brief Arm the IMU's FIFO for a witness capture (IMU_CAPTURE_REQ_SIG).
 *
 * Posts and returns - safe from an AO (the caller is AO_Haptic). The outcome
 * comes back to @p who as IMU_ARMED_SIG, KODE_DENIED when another holds it.
 *
 * @param who Where the ImuArmedEvt goes. Never NULL.
 */
void imu_capture_request(QActive *who);

/**
 * @brief Drain the armed window and measure it at @p hz (IMU_DRAIN_REQ_SIG).
 *
 * Posts and returns. Answered to @p who as IMU_ENERGY_SIG: the energy at @p hz,
 * the broadband RMS and the sample count, which the caller judges.
 *
 * @param who Where the ImuEnergyEvt goes. Never NULL.
 * @param hz  The bin to measure.
 */
void imu_drain_request(QActive *who, uint16_t hz);

/**
 * @brief Give back the witness window @p who holds and will not drain
 *        (IMU_RELEASE_REQ_SIG).
 *
 * Posts and returns. A window armed for @p who, or waiting for the gyroscope
 * to be armed for it, is closed at once and the part goes back as it runs;
 * the next window or row need not wait out KODE_IMU_CAPTURE_MAX_MS. A window
 * already coming out, or one @p who does not hold, is left alone. No answer.
 *
 * @param who The holder. Never NULL.
 */
void imu_capture_release(QActive *who);

/**
 * @brief Say how the next drain is taken, before asking for it.
 *
 * A window drained with @p more set leaves the part ready for the next
 * capture with no wait for the gyroscope: the gyroscope stays off and the
 * FIFO is re-armed at once. The chain closes by itself when the last window
 * is drained with @p more clear, or when no capture follows within a few
 * hundred milliseconds. A chain's drain also reads faster than a lone
 * window's. Valid for the one drain that follows.
 *
 * @param more True when another window will be asked for right after.
 * @param skip Samples at the head of the window left out of the measure.
 */
void imu_chain_window(bool more, uint16_t skip);

/**
 * @brief Ask AO_Imu to self-test the IMU - `test component=imu`.
 *
 * Verdict: a published TEST_RESULT_SIG "imu". Checks the part's identity, each
 * sensor's built-in self-test, and at rest one g, no rotation and a plausible
 * die temperature. Every reading is logged before the verdict.
 */
void imu_test_request(void);

/**
 * @brief Ask AO_Imu for one magnetometer sample (MAG_READ_REQ_SIG).
 *
 * imu_read_request()'s contract. The part converts at 50 Hz while awake; a read
 * before its first conversion waits one period inside the step. KODE_IO_ERROR
 * when not fitted, KODE_ERROR when no conversion was ready or one overflowed.
 * Raw milligauss on the chip's own axes, not remapped.
 *
 * @param out  An int32_t[3]. Written only on KODE_OK.
 * @param rc   The read's kode_status_t. May be NULL.
 * @param done Signalled once @p out and @p rc are written.
 * @param gen  The requester's tag for this request.
 * @param cur  The requester's current tag; NULL means always answered.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 * @return true when queued, or answered at once for a dry pool; false when
 *         AO_Imu's queue has no room, nothing written: ask again later.
 */
bool mag_read_request(void *out, uint32_t *rc, khal_sem_t done, uint32_t gen,
                      uint32_t const *cur, uint32_t *ack);

/** @brief What a get of the magnetometer's calibration brings back. */
typedef struct {
    kdrv_qmc5883p_cal_t corr;     /**< The calibration; meaningful when @c present. */
    bool                present;  /**< One is stored.                               */
} MagCalSlot;

/**
 * @brief Ask AO_Imu for the magnetometer's calibration (MAG_CAL_REQ_SIG).
 *
 * mag_read_request()'s contract. The calibration is the `mag_cal` setting,
 * stored by AO_Imu alone; a get with none stored answers KODE_OK, @c present false.
 *
 * @param op   MAG_CAL_OP_GET, MAG_CAL_OP_SET or MAG_CAL_OP_CLEAR.
 * @param corr  SET: the calibration. Otherwise NULL.
 * @param out  GET: a MagCalSlot. Written only on KODE_OK. Otherwise NULL.
 * @param rc   KODE_OK; KODE_DENIED for a set past the limits; KODE_ERROR when
 *             the store refused.
 * @param done Signalled once @p out and @p rc are written.
 * @param gen  The requester's tag for this request.
 * @param cur  The requester's current tag; NULL means always answered.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 * @return As mag_read_request().
 */
bool mag_cal_request(uint8_t op, const kdrv_qmc5883p_cal_t *corr, MagCalSlot *out,
                     uint32_t *rc, khal_sem_t done, uint32_t gen, uint32_t const *cur,
                     uint32_t *ack);

/*
 * ---- The asks: kode_sys's requests, answered to the asking AO ----
 * The audio asks' contract (see audio_info_ask()'s block), with AO_Imu as the
 * owner: one of each kind per asker waits at a time, the answer is posted to
 * @p who exactly once, and the returns are the same three.
 */

/**
 * @brief Ask for one IMU sample; answered with IMU_SAMPLE_RSP_SIG (ImuSampleRspEvt).
 * @param who The asking AO.
 * @return As the audio asks.
 */
kode_status_t imu_read_ask(QActive *who);

/**
 * @brief Ask for one magnetometer sample; answered with MAG_SAMPLE_RSP_SIG (MagSampleRspEvt).
 * @param who The asking AO.
 * @return As the audio asks.
 */
kode_status_t mag_read_ask(QActive *who);

/**
 * @brief Read, store or clear the calibration; answered with MAG_CAL_RSP_SIG (MagCalRspEvt).
 * @param who  The asking AO.
 * @param op   MAG_CAL_OP_GET, MAG_CAL_OP_SET or MAG_CAL_OP_CLEAR.
 * @param corr SET: the calibration, copied. Otherwise NULL.
 * @return As the audio asks.
 */
kode_status_t mag_cal_ask(QActive *who, uint8_t op, const kdrv_qmc5883p_cal_t *corr);

/**
 * @brief Ask AO_Imu to test the magnetometer - `test component=mag`.
 *
 * Verdict: a published TEST_RESULT_SIG "mag", each step a MAG_TEST_SIG record
 * first. The part names itself, then the field at rest is published unjudged;
 * the self-test shift is logged, not judged (no datasheet threshold). While a
 * witness window or the IMU's row holds the part the row waits for it,
 * KODE_MAG_TEST_WAIT_MS at most, and fails past that.
 */
void mag_test_request(void);

/**
 * @brief Ask AO_Haptic for one buzz (HAPTIC_PLAY_REQ_SIG).
 *
 * Posts and returns - safe from an AO. The outcome is the published
 * HAPTIC_DONE_SIG: status, samples taken, and whether the FIFO refused a burst.
 * A board with no driver takes the request and refuses it inside AO_Haptic.
 *
 * @param ms       How long to hold it.
 * @param gain_pct Drive strength as a percentage of the LRA's rating.
 * @return KODE_DENIED while a buzz or the production row is in flight,
 *         KODE_OK when the request was posted.
 */
kode_status_t haptic_play_request(uint16_t ms, uint8_t gain_pct);

/**
 * @brief Post a pattern of on/off segments, on first (HAPTIC_PLAY_REQ_SIG).
 * @param seg_ms   Segment lengths in ms, copied.
 * @param n        How many, 1 to KODE_HAPTIC_SEGMENTS_MAX.
 * @param gain_pct Drive strength, per cent of the LRA's rating.
 * @return KODE_DENIED for NULL, a bad @p n, a zero segment, or during a hold, a
 *         row or another request AO_Haptic has not taken yet; KODE_NO_RESOURCES
 *         for a dry pool; KODE_OK when posted. What plays is cut for it.
 */
kode_status_t haptic_pattern_request(const uint16_t *seg_ms, uint8_t n,
                                     uint8_t gain_pct);

/**
 * @brief Post a vibration step by step, each with a strength and a brake of its own.
 * @param step The steps, copied. A braked one ends in the silence after it, for
 *             as long as kdrv_aw86233_steps_gap() says; a shorter one cuts its stop.
 * @param n    How many, 1 to KODE_HAPTIC_SEGMENTS_MAX.
 * @return As haptic_pattern_request(), KODE_DENIED for a step of 0 ms or a
 *         strength or a brake over 100 included.
 */
kode_status_t haptic_steps_request(const kode_haptic_step_t *step, uint8_t n);

/**
 * @brief Post a buzz that lasts until haptic_stop_request().
 * @param gain_pct Drive strength, per cent of the LRA's rating.
 * @return KODE_DENIED while busy; KODE_NO_RESOURCES for a dry pool;
 *         KODE_OK when posted.
 */
kode_status_t haptic_hold_request(uint8_t gain_pct);

/** @brief End a pattern or a hold early (HAPTIC_STOP_REQ_SIG). At most one stop waits. */
void haptic_stop_request(void);

/** @brief What the motor is doing, as the request door sees it. */
typedef enum {
    HAPTIC_STATE_IDLE = 0,  /**< Free: a request is taken.                 */
    HAPTIC_STATE_PLAYING,   /**< A buzz, a pattern or a hold told to stop: a request cuts it. */
    HAPTIC_STATE_HOLDING,   /**< A hold, until a stop.                     */
    HAPTIC_STATE_ROW        /**< A production row, to its end.             */
} haptic_state_t;

/**
 * @brief The motor's state: claimed by a request's door, freed by the AO.
 * @return HAPTIC_STATE_HOLDING from a hold's door until a stop is requested.
 */
haptic_state_t haptic_state(void);

/**
 * @brief Read, write or dump one haptic field (HAPTIC_FIELD_REQ_SIG).
 *
 * imu_field_request()'s contract, for the AW86233's own field table, and
 * answered with a published HAPTIC_FIELD_SIG.
 *
 * @param op    FIELD_OP_GET, FIELD_OP_SET or FIELD_OP_DUMP.
 * @param field kdrv_aw86233_field_t, already resolved from its name.
 * @param value For FIELD_OP_SET, in the field's own unit.
 */
void haptic_field_request(uint8_t op, uint16_t field, int32_t value);

/**
 * @brief Ask AO_Haptic to self-test the motor - `test component=haptic`.
 *
 * Verdict: a published TEST_RESULT_SIG "haptic", with the IMU as witness. A
 * still window first (refused if it already carries the motor's frequency), then
 * each gain must clear it by KODE_HAPTIC_TEST_RATIO_X10. Readings are logged.
 */
void haptic_test_request(void);

/* ---- AO_Nfc: owner of the NFC reader -------------------------------------
 * The ST25R3916B on the Antenna PCB, its interrupt line and its SPI bus. The
 * 13.56 MHz field is on only while a request is in flight. Without the Antenna
 * PCB it still starts and refuses every request. One request at a time: the
 * answer goes through the requester's memory (generation stamp included), so a
 * second requester is refused with KODE_DENIED.
 */
extern QActive * const AO_Nfc;      /**< The NFC reader's owner AO. */
void Nfc_ctor(void);                /**< Construct it; kaos_nfc_start() calls it. */
/**
 * @brief Construct AO_Nfc and start it at KODE_PRIO_NFC, on its own queue and
 *        stack.
 */
void kaos_nfc_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_nfc_start() calls it. */
void kaos_nfc_register(void);

/**
 * @brief Ask AO_Nfc for the reader's status (NFC_INFO_REQ_SIG).
 *
 * Answered to @p who with an NfcInfoEvt, in every state - with no reader
 * fitted it says so rather than refusing.
 *
 * @param who Where the answer goes.
 */
void nfc_info_request(QActive *who);

/**
 * @brief Ask AO_Nfc to read or write one NDEF message (NFC_NDEF_REQ_SIG).
 *
 * For an Active Object: the answer is an NfcNdefRspEvt posted to @p who; a task
 * calls the facade instead. @p text must outlive the request: written, it is
 * read; read, it is filled and the bytes come back in the answer.
 *
 * @param who   Where the answer goes. NULL is a request nobody hears.
 * @param text  The message to write, or the buffer to read into.
 * @param cap   How many bytes @p text holds, terminator included.
 * @param write true to write @p text to the tag, false to read into it.
 * @param uri   Writing: a URI record rather than a Text record.
 * @param ms    How long to keep the field up looking for a tag.
 */
void nfc_ndef_request(QActive *who, char *text, size_t cap, bool write,
                      bool uri, uint32_t ms);

/**
 * @brief Run `test component=nfc` (NFC_TEST_REQ_SIG).
 *
 * Answered with a published TEST_RESULT_SIG "nfc" within KODE_NFC_TEST_BUDGET_MS.
 * Writes this board's serial to the tag and reads it back, so a stray card on
 * the bench cannot pass it.
 */
void nfc_test_request(void);

/**
 * @brief Run the reader's row in one of its three modes.
 *
 * READER_TEST_ROW is nfc_test_request(). READER_TEST_FIELD passes when the part
 * names itself and its field stands one window with nothing in front of it.
 * READER_TEST_CARD passes when any tag answers, TEST_SKIP_SIG when none does.
 * The last two neither read nor write a tag. All answer under the name "nfc".
 *
 * @param mode READER_TEST_*.
 */
void nfc_test_request_mode(uint8_t mode);

#if CONFIG_KODEOS_NFC_CERT
/**
 * @brief Hold or drop the maximum-drive certification field (NFC_CERT_REQ_SIG).
 *
 * The FCC 15.225 bench path. Posts and returns; the field is held with no
 * timeout until a mode-0 request drops it. @c rc carries the outcome, and @c gen
 * is written into @c ack just before @c done; all three may be NULL. A drop while
 * a listen window holds the reader is refused with KODE_DENIED.
 *
 * @param mode 0 drops the field, 1 raises a bare carrier, 2 a modulated one.
 * @param rc   Out: the outcome as kode_status_t. May be NULL.
 * @param done Signalled once @p rc is written. May be NULL.
 * @param gen  The caller's generation, stamped into @p ack before @p done.
 * @param ack  Where @p gen is written back. May be NULL.
 */
void nfc_cert_request(uint8_t mode, uint32_t *rc, khal_sem_t done,
                      uint32_t gen, uint32_t *ack);

/**
 * @brief Hold or drop the certification field; answered with NFC_CERT_RSP_SIG.
 * @param who  The asking AO.
 * @param mode 0 drops the field, 1 raises a bare carrier, 2 a modulated one.
 * @return As nfc_read_ask().
 */
kode_status_t nfc_cert_ask(QActive *who, uint8_t mode);
#endif

/**
 * @brief Ask AO_Nfc to sweep the public Mifare key dictionary on a block.
 *
 * A deliberate, minutes-long operation, paced one batch per tick so it does
 * not block the AO. Answered to @p who with an NfcKeysRspEvt when a key is
 * found or the dictionary is exhausted, with progress in the log.
 *
 * @param who   Where the answer goes.
 * @param block The block whose sector to open.
 */
void nfc_keys_request(QActive *who, uint8_t block);

/**
 * @brief Ask AO_Nfc to dump a Mifare Classic (NFC_DUMP_REQ_SIG).
 *
 * Reads every sector the fast dictionary opens and streams it to the log,
 * paced one sector per tick. Answered to @p who with an NfcDumpRspEvt.
 *
 * @param who Where the final answer goes.
 */
void nfc_dump_request(QActive *who);

/**
 * @brief Ask AO_Nfc for the next tag's identity, for a caller that can block.
 *
 * The answer goes through @p out and @p rc and is signalled on @p done.
 * Everything named here must outlive the request: a caller that gives up
 * leaves AO_Nfc holding these pointers, so not a stack frame.
 *
 * @param out  knfc_tag_t *, written only when a tag turned up.
 * @param rc   Out: KODE_OK for a tag, KODE_TIMEOUT for none, KODE_DENIED when
 *             refused (no reader, busy, @p ms 0); untouched if dropped. May be NULL.
 * @param done Signalled when the request is over, either way.
 * @param ms   How long to keep the field up.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 */
void nfc_read_request(void *out, uint32_t *rc, khal_sem_t done, uint32_t ms,
                      uint32_t gen, uint32_t *ack);

/**
 * @brief Read a tag's whole NDEF message as it is, for a caller that can block.
 *
 * nfc_read_request()'s rules: everything named here must outlive the request.
 *
 * @param buf  Out: the message; written only on KODE_OK.
 * @param cap  How many bytes @p buf holds.
 * @param n    Out: how many were read.
 * @param rc   Out: kode_status_t of the exchange.
 * @param done Signalled when the request is over, either way.
 * @param ms   How long to keep the field up.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done.
 */
void nfc_message_task_request(uint8_t *buf, size_t cap, size_t *n, uint32_t *rc,
                              khal_sem_t done, uint32_t ms, uint32_t gen,
                              uint32_t *ack);

/**
 * @brief Read or write an NDEF message, for a caller that can block.
 *
 * nfc_read_request()'s rules: everything named here must outlive the request.
 *
 * @param text   The message to write, or the buffer to read into.
 * @param cap    How many bytes @p text holds.
 * @param n      Out: how many were read. May be NULL.
 * @param is_uri Out: reading, true for a URI record, false for Text; written
 *               only on KODE_OK. May be NULL.
 * @param write  true to write @p text to the tag.
 * @param uri    Writing: a URI record rather than a Text record.
 * @param rc     Out: kode_status_t of the exchange.
 * @param done   Signalled when the request is over, either way.
 * @param ms     How long to keep the field up.
 * @param gen    The caller's tag for this request.
 * @param ack    Where @p gen is written back, just before @p done.
 */
void nfc_ndef_task_request(char *text, size_t cap, size_t *n, bool *is_uri,
                           bool write, bool uri, uint32_t *rc, khal_sem_t done,
                           uint32_t ms, uint32_t gen, uint32_t *ack);

/** @brief The longest listen window AO_Nfc runs, in ms; a longer request is
 *         capped at it. */
#define KODE_NFC_FIELD_MS_MAX  200U

/**
 * @brief Listen on the antenna with the reader's own field off, and describe
 *        what was there (NFC_FIELD_REQ_SIG).
 *
 * A burst of measurements every 10 ms for @p ms (at least one), nothing radiated.
 * A task passes @p done and waits; an AO passes @p to for an NfcFieldRspEvt.
 * Status: KODE_IO_ERROR no reader; KODE_DENIED reader busy; KODE_ERROR zero @p ms
 * or a failed window. Everything named must outlive the request (not a stack frame).
 *
 * @param out  knfc_field_t *, written only on KODE_OK. May be NULL.
 * @param rc   Out: the outcome, written before @p done; KODE_NO_RESOURCES when the
 *             event pool was empty (answered at once, nothing posted). May be NULL.
 * @param done Signalled when the request is over, either way. May be NULL.
 * @param ms   How long to listen, 1..KODE_NFC_FIELD_MS_MAX; longer is capped.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 * @param to   Where an NfcFieldRspEvt goes, or NULL for a blocked task.
 */
void nfc_field_request(void *out, uint32_t *rc, khal_sem_t done, uint32_t ms,
                       uint32_t gen, uint32_t *ack, QActive *to);

/**
 * @brief Wait up to @p ms for something to come near the antenna, the field down
 *        (NFC_WATCH_REQ_SIG).
 *
 * The reader watches its antenna by itself and says when it changes: a tag, a
 * hand or a piece of metal, put there or taken away. What it was is the next
 * read's to say. Any other request ends the watch and is served; a second
 * watch takes its place.
 *
 * @param rc   Out: KODE_OK something came near, KODE_TIMEOUT nothing did,
 *             KODE_DENIED another request took the reader, KODE_IO_ERROR no
 *             reader, KODE_ERROR it would not start, KODE_NO_RESOURCES when
 *             the event pool was empty (answered at once). May be NULL.
 * @param done Signalled when the request is over. May be NULL.
 * @param ms   How long to watch, not zero.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 */
void nfc_watch_request(uint32_t *rc, khal_sem_t done, uint32_t ms, uint32_t gen,
                       uint32_t *ack);

/** @brief End the watch there is, which answers KODE_DENIED. Nothing with none, or no event for it. */
void nfc_watch_end_request(void);

/**
 * @brief Present the Dot as a passive NFC-A card (NFC_EMU_REQ_SIG).
 *
 * The field stays off; a driver worker serves Type-2 READs and AO_Nfc publishes
 * NFC_EMU_SIG events. Held until nfc_emulate_stop_request(); every other request
 * is refused meanwhile. Start outcome on @p done or @p to: KODE_OK up; KODE_ERROR
 * no reader or failed; KODE_DENIED busy; KODE_NO_RESOURCES too big, or no event
 * or memory for the request.
 *
 * @param card What to present; copied before this returns.
 * @param rc   Out: the start's outcome. May be NULL.
 * @param done Signalled once @p rc is written. May be NULL.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 * @param to   Where an NfcEmuRspEvt goes, or NULL for a blocked task.
 */
void nfc_emulate_request(const knfc_emu_card_t *card, uint32_t *rc,
                         khal_sem_t done, uint32_t gen, uint32_t *ack,
                         QActive *to);

/**
 * @brief Stop emulating (NFC_EMU_REQ_SIG with a stop).
 *
 * Accepted at once with the READs so far; when the worker releases the reader,
 * AO_Nfc publishes a stopped NFC_EMU_SIG. Refused KODE_DENIED when not emulating.
 *
 * @param rc    Out: KODE_OK when a window was stopping, else KODE_DENIED. May
 *              be NULL.
 * @param reads Out: READs served this session. May be NULL.
 * @param done  Signalled once @p rc is written. May be NULL.
 * @param gen   The caller's tag for this request.
 * @param ack   Where @p gen is written back, just before @p done. May be NULL.
 * @param to    Where an NfcEmuRspEvt goes, or NULL for a blocked task.
 */
void nfc_emulate_stop_request(uint32_t *rc, uint32_t *reads, khal_sem_t done,
                              uint32_t gen, uint32_t *ack, QActive *to);

/**
 * @brief Whether an emulation window is up (never blocks).
 * @return true while the Dot is presenting a card.
 */
bool nfc_is_emulating(void);

/*
 * ---- The asks: kode_sys's requests, answered to the asking AO ----
 * The audio asks' contract, with AO_Nfc as the owner: the answer is posted to
 * @p who exactly once, one ask of each kind per asker, and the same three
 * returns. A buffer an ask lends is the asker's again once answered.
 */

/**
 * @brief Wait up to @p ms for a tag; answered with NFC_READ_RSP_SIG.
 * @param who The asking AO.
 * @param ms  How long to keep the field up.
 * @return As the asks above.
 */
kode_status_t nfc_read_ask(QActive *who, uint32_t ms);

/**
 * @brief Read the NDEF message of the first tag, or write @p text to it;
 *        answered with NFC_NDEF_RSP_SIG.
 * @param who  The asking AO.
 * @param text What to write, copied; NULL to read. At most KQP_NFC_TEXT_MAX - 1
 *             characters: a longer one is refused, never cut.
 * @param uri  Writing: a URI record rather than a Text one.
 * @param ms   How long to keep the field up.
 * @return As the asks above; KODE_DENIED also for a @p text too long, nothing posted.
 */
kode_status_t nfc_ndef_ask(QActive *who, const char *text, bool uri, uint32_t ms);

/**
 * @brief Read the whole NDEF message of the first tag into @p buf, as it is;
 *        answered with NFC_NDEF_RSP_SIG, whose @c len is how many bytes.
 * @param who The asking AO.
 * @param buf Out: the message; written only when the answer is KODE_OK.
 * @param cap How many bytes @p buf holds.
 * @param ms  How long to keep the field up.
 * @return As the asks above; KODE_DENIED also for a NULL @p buf or a zero
 *         @p cap, nothing posted.
 */
kode_status_t nfc_message_ask(QActive *who, uint8_t *buf, size_t cap, uint32_t ms);

/**
 * @brief Present the Dot as a card until nfc_emulate_stop_ask(); answered with
 *        NFC_EMU_RSP_SIG.
 * @param who  The asking AO.
 * @param card The card, copied.
 * @return As the asks above.
 */
kode_status_t nfc_emulate_ask(QActive *who, const NfcCard *card);

/**
 * @brief Stop presenting the card; answered with NFC_EMU_RSP_SIG, the READs served.
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t nfc_emulate_stop_ask(QActive *who);

/**
 * @brief Listen with the reader's field off for @p ms; answered with NFC_FIELD_RSP_SIG.
 * @param who The asking AO.
 * @param ms  The window, 1..KODE_NFC_FIELD_MS_MAX.
 * @return As the asks above.
 */
kode_status_t nfc_field_ask(QActive *who, uint32_t ms);

/* ---- AO_Rfid: owner of the 125 kHz LF front end --------------------------
 * The discrete carrier/demod chain on the Antenna PCB, its LEDC timer and ADC2
 * continuous handle; "off" means the carrier is not driven. The field is up only
 * while asked. Blocking analog work runs on the AO's own worker (kqp_worker,
 * stack in PSRAM). One job at a time: every request is refused with KODE_DENIED
 * until the worker reports its job, even after a deadline answered it.
 * @c gen is written into @c ack immediately before @c done is signalled.
 */
extern QActive * const AO_Rfid;     /**< The LF front end's owner AO. */
void Rfid_ctor(void);               /**< Construct it; kaos_rfid_start() calls it. */
/**
 * @brief Construct AO_Rfid and start it at KODE_PRIO_RFID, on its own queue and
 *        stack.
 */
void kaos_rfid_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_rfid_start() calls it. */
void kaos_rfid_register(void);

/**
 * @brief Ask AO_Rfid for the front end's status (RFID_INFO_REQ_SIG).
 *
 * Answered to @p who with a RfidInfoEvt, in every state - the field is off at
 * rest, so the last decode's age is how an operator tells "no tag" from "no
 * antenna".
 *
 * @param who Where the answer goes.
 */
void rfid_info_request(QActive *who);

/**
 * @brief Run `test component=rfid` (RFID_TEST_REQ_SIG).
 *
 * Answered with a published TEST_RESULT_SIG "rfid" within KODE_RFID_TEST_BUDGET_MS.
 * Passes on a stable EM4100 ID decoded KODE_RFID_TEST_TRIES windows in a row;
 * nothing goes on RFID_TAG_SIG meanwhile. A busy front end fails it at once.
 */
void rfid_test_request(void);

/**
 * @brief Run the 125 kHz row in one of its three modes.
 *
 * READER_TEST_ROW is rfid_test_request(). READER_TEST_FIELD passes when the
 * front end energises and the worker brings one read window back, whatever
 * it held. READER_TEST_CARD passes on a stable EM4100 ID and answers
 * TEST_SKIP_SIG when none is read. All answer under the name "rfid".
 *
 * @param mode READER_TEST_*.
 */
void rfid_test_request_mode(uint8_t mode);

#if CONFIG_KODEOS_NFC_CERT
/**
 * @brief Hold or drop the maximum-drive 125 kHz certification field
 *        (RFID_CERT_REQ_SIG).
 *
 * The FCC §15.209 bench path; held with no timeout until a mode-0 request. The
 * antenna cannot be sensed, so success means commanded, not radiated. @c gen is
 * written into @c ack just before @c done; all three may be NULL. Refused with
 * KODE_DENIED while a read, clone, capture, the row or a worker job holds it.
 *
 * @param mode 0 drops the field, 1 raises a bare carrier, 2 an OOK-modulated one.
 * @param rc   Out: the outcome as kode_status_t. May be NULL.
 * @param done Signalled once @p rc is written. May be NULL.
 * @param gen  The caller's generation, stamped into @p ack before @p done.
 * @param ack  Where @p gen is written back. May be NULL.
 */
void rfid_cert_request(uint8_t mode, uint32_t *rc, khal_sem_t done,
                       uint32_t gen, uint32_t *ack);

/**
 * @brief Hold or drop the 125 kHz certification carrier; answered with RFID_CERT_RSP_SIG.
 * @param who  The asking AO.
 * @param mode 0 drops the field, 1 raises a bare carrier, 2 a modulated one.
 * @return As rfid_read_ask().
 */
kode_status_t rfid_cert_ask(QActive *who, uint8_t mode);
#endif

/**
 * @brief Read the next EM4100 ID, for a caller that can block.
 *
 * Answered through @p id / @p rf_div / @p have, then @p done; never boosts VO4.
 * Everything named must outlive the request (not a stack frame). A zero @p ms
 * or a busy front end is refused at once, @p have false.
 *
 * @param id     5-byte ID buffer, written only when a tag decoded.
 * @param rf_div Out: 16, 32 or 64, the bit rate decoded at.
 * @param have   Out: whether a tag decoded inside the window.
 * @param done   Signalled when the request is over, either way.
 * @param ms     How long to keep the field up.
 * @param gen    The caller's tag for this request.
 * @param ack    Where @p gen is written back, just before @p done. May be NULL.
 */
void rfid_read_request(uint8_t *id, uint8_t *rf_div, bool *have,
                       khal_sem_t done, uint32_t ms, uint32_t gen,
                       uint32_t *ack);

/**
 * @brief Clone a 5-byte ID onto a T5577, for a caller that can block.
 *
 * rfid_read_request()'s ownership rules and refusals, and the write's boost:
 * the clone raises VO4 to 3.3 V for the program and reads the tag back to
 * verify.
 *
 * @param id   The 5-byte ID to write. Must outlive the request.
 * @param ok   Out: whether the read-back matched.
 * @param done Signalled when the request is over, either way.
 * @param ms   How long to keep the field up.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 */
void rfid_write_request(const uint8_t *id, bool *ok, khal_sem_t done,
                        uint32_t ms, uint32_t gen, uint32_t *ack);

/**
 * @brief Read the next EM4100 ID, for an Active Object that must not block.
 *
 * AO_Rfid answers @p who with a RfidOpRspEvt on RFID_OP_RSP_SIG when the window
 * closes; the result is in that event.
 *
 * @param who The AO to answer with RFID_OP_RSP_SIG.
 * @param ms  How long to keep the field up.
 */
void rfid_read_console_request(QActive *who, uint32_t ms);

/**
 * @brief Clone a 5-byte ID onto a T5577, for an Active Object that must not block.
 *
 * The console's half of rfid_write_request(): answered to @p who with a
 * RfidOpRspEvt on RFID_OP_RSP_SIG. The clone boosts VO4 and verifies by
 * read-back.
 *
 * @param who The AO to answer with RFID_OP_RSP_SIG.
 * @param id  The 5-byte ID to write. Must outlive the request (the console's
 *            one-command-at-a-time buffer does).
 * @param ms  How long to keep the field up.
 */
void rfid_clone_console_request(QActive *who, const uint8_t *id, uint32_t ms);

/**
 * @brief Read the 125 kHz demod line with the carrier OFF, describe it, and
 *        optionally copy the waveform out (RFID_FIELD_REQ_SIG).
 *
 * The worker writes @p out, @p wave, @p n before reporting. A deadline may answer
 * first (KODE_ERROR) and the worker still write once, so lend memory kept for these
 * requests alone. Missing front end is not sensed: it answers KODE_OK. Channels as
 * nfc_field_request(). Busy: KODE_DENIED; zero @p ms or failed read: KODE_ERROR.
 *
 * @param out  krfid_field_t *, written only when the window was read. May be NULL.
 * @param wave Where the waveform goes, @p cap points, or NULL for statistics only.
 * @param cap  How many points @p wave holds.
 * @param n    Out: points written to @p wave, 0 with no wave. May be NULL.
 * @param rc   Out: the outcome, written before @p done; KODE_NO_RESOURCES when the
 *             event pool was empty (answered at once, nothing posted). May be NULL.
 * @param done Signalled when the request is over, either way. May be NULL.
 * @param ms   How long to read, 1..150 (KDRV_RFID_LF_CAPTURE_MS_MAX); longer
 *             is capped.
 * @param gen  The caller's tag for this request.
 * @param ack  Where @p gen is written back, just before @p done. May be NULL.
 * @param to   Where a RfidFieldRspEvt goes, or NULL for a blocked task.
 */
void rfid_capture_request(void *out, uint16_t *wave, size_t cap, size_t *n,
                          uint32_t *rc, khal_sem_t done, uint32_t ms,
                          uint32_t gen, uint32_t *ack, QActive *to);

/**
 * @brief Play an EM4100 ID as a tag until rfid_emulate_stop_request().
 *
 * @param id   The 5-byte ID, copied; NULL answers KODE_ERROR.
 * @param rc   Out: KODE_OK with the loop running, the driver's refusal,
 *             KODE_DENIED while the front end is held, KODE_TIMEOUT.
 * @param done Signalled once @p rc is written. May be NULL.
 * @param gen  The caller's generation, stamped into @p ack before @p done.
 * @param ack  Where @p gen is written back. May be NULL.
 */
void rfid_emulate_request(const uint8_t *id, uint32_t *rc, khal_sem_t done,
                          uint32_t gen, uint32_t *ack);

/**
 * @brief End the tag emulation.
 *
 * @param rc   Out: KODE_OK, or KODE_DENIED when none plays.
 * @param done Signalled once @p rc is written. May be NULL.
 * @param gen  The caller's generation, stamped into @p ack before @p done.
 * @param ack  Where @p gen is written back. May be NULL.
 */
void rfid_emulate_stop_request(uint32_t *rc, khal_sem_t done, uint32_t gen,
                               uint32_t *ack);

/**
 * @brief Whether a tag is being emulated; safe from any task.
 *
 * @return true from the start's KODE_OK until the stop ends.
 */
bool rfid_is_emulating(void);

/*
 * ---- The asks: kode_sys's requests, answered to the asking AO ----
 * The audio asks' contract, with AO_Rfid as the owner: the answer is posted to
 * @p who exactly once, one ask of each kind per asker, and the same three
 * returns. A buffer an ask lends is the asker's again once answered.
 */

/**
 * @brief Energise for up to @p ms and read the first EM4100 ID; answered with
 *        RFID_OP_RSP_SIG.
 * @param who The asking AO.
 * @param ms  How long to keep the field up.
 * @return As the asks above.
 */
kode_status_t rfid_read_ask(QActive *who, uint32_t ms);

/**
 * @brief Clone @p id onto a T5577 and read it back; answered with RFID_OP_RSP_SIG.
 * @param who The asking AO.
 * @param id  The 5-byte ID, copied.
 * @param ms  How long to keep the field up.
 * @return As the asks above.
 */
kode_status_t rfid_write_ask(QActive *who, const uint8_t *id, uint32_t ms);

/**
 * @brief Play @p id as a tag until rfid_emulate_stop_ask(); answered with RFID_EMU_RSP_SIG.
 * @param who The asking AO.
 * @param id  The 5-byte ID, copied.
 * @return As the asks above.
 */
kode_status_t rfid_emulate_ask(QActive *who, const uint8_t *id);

/**
 * @brief End the emulation; answered with RFID_EMU_RSP_SIG.
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t rfid_emulate_stop_ask(QActive *who);

/**
 * @brief Read the demod line for @p ms, carrier off; answered with RFID_FIELD_RSP_SIG.
 *
 * The worker writes @p wave while the window runs, so AO_Rfid holds the answer
 * until the worker has let go of it: a deadline that fires first is answered
 * KODE_TIMEOUT once the worker returns.
 * @param who  The asking AO.
 * @param wave A buffer of @p cap points, written in place before the answer and
 *             never after; NULL for statistics only.
 * @param cap  How many points it holds.
 * @param ms   The window, 1..KDRV_RFID_LF_CAPTURE_MS_MAX.
 * @return As the asks above.
 */
kode_status_t rfid_field_ask(QActive *who, uint16_t *wave, size_t cap, uint32_t ms);

/**
 * @brief Ask AO_Ir to transmit one NEC frame (IR_SEND_REQ_SIG).
 *
 * Returns at once; safe from an AO. AO_Ir's worker sends it over the link to the
 * C5's RMT, so AO_Ir never waits the 52 to 86 ms on the wire. A dry pool, or more
 * than KODE_IR_DEFER_DEPTH requests held for the C5, drops it with a log line.
 *
 * @param addr The address.
 * @param cmd  The command.
 */
void ir_send_request(uint16_t addr, uint16_t cmd);

/**
 * @brief The event ir_send_request() posts, built for a caller that posts it itself.
 * @param addr The address.
 * @param cmd  The command.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *ir_send_evt(uint16_t addr, uint16_t cmd);

/**
 * @brief Ask AO_Ir to transmit a frame of raw symbols, lent by pointer.
 *
 * The blocking facade's way in. AO_Ir copies @p sym when it starts the call, so
 * keep it unchanged until answered: status in @p rc, @p gen in @p ack, then
 * @p done. An empty pool writes KODE_NO_RESOURCES and answers at once.
 *
 * @param sym        IrSymbol[], mark first.
 * @param n          How many, 1..KDRV_IR_TX_MAX_SYMBOLS; more is answered
 *                   KODE_DENIED, unsent.
 * @param carrier_hz The carrier.
 * @param start_ms   How long from now AO_Ir may still start the call; later
 *                   it is answered KODE_TIMEOUT, unsent.
 * @param rc         Where the status goes.
 * @param done       Posted once @p rc is written.
 * @param gen        The requester's tag.
 * @param ack        Where @p gen is written back, or NULL.
 */
void ir_send_raw_request(const IrSymbol *sym, uint16_t n, uint32_t carrier_hz,
                         uint32_t start_ms, uint32_t *rc, khal_sem_t done,
                         uint32_t gen, uint32_t *ack);

/**
 * @brief Ask AO_Ir for the symbols of the next frame it hears, within @p ms.
 *
 * Fills the lent memory and signals @p done once: first frame or deadline. A dry
 * pool or a near-full queue answers at once, empty. The request may wait in the
 * queue past a bounded caller's wait, so lend static storage, not a stack frame.
 * @p gen goes into @p ack (release; read it with acquire) just before @p done.
 * A second request displaces the first. Own transmissions and frames heard during
 * `test component=ir` are never offered: a request then is answered empty.
 *
 * @param out  IrSymbol[], at least @p cap entries, outliving the request.
 * @param cap  How many symbols @p out holds; a longer capture is truncated.
 * @param n    Where to write how many were copied; may be NULL.
 * @param done Signalled when @p out and @p n are filled; may be NULL for a
 *             caller that does not wait.
 * @param ms   How long to wait, clamped to KODE_SYS_IR_TIMER_MS_MAX; zero answers
 *             at once. Zero with @p out, @p n, @p done NULL is a listener's arm:
 *             it displaces nothing, answers nobody, arms when the link is up.
 * @param gen  This request's tag, written back to @p ack before @p done.
 * @param ack  Where that tag goes; may be NULL for a caller whose semaphore is
 *             its own.
 */
void ir_capture_request(IrSymbol *out, size_t cap, size_t *n, khal_sem_t done,
                        uint32_t ms, uint32_t gen, uint32_t *ack);

/**
 * @brief Ask AO_Ir to run the infrared row - `test component=ir`.
 *
 * Verdict: a published TEST_RESULT_SIG "ir". The receiver is judged first without
 * emitting, then a NEC frame with a random command must echo back exactly. For up
 * to KODE_IR_TEST_BUDGET_MS the row owns the receiver: nothing on IR_RX_SIG, and
 * a pending capture is answered empty. A second request meanwhile is refused.
 */
void ir_test_request(void);

/**
 * @brief Ask AO_Ir for its own status - the console's `ir`.
 *
 * From AO_Ir's state plus one resting-level read of the receiver
 * (kdrv_ir_rx_idle(), which emits nothing). If that read cannot be had, the line
 * is reported low at once; it never waits for the link. Posted to @p who as
 * IR_INFO_RSP_SIG (IrInfoEvt), in every state.
 *
 * @param who Where the answer goes. A NULL @p who is served and not
 *            answered.
 */
void ir_info_request(QActive *who);

/**
 * @brief Ask AO_Ir for the last frame it heard, into memory that outlives the
 *        call.
 *
 * For a caller that is not an AO (ir_last_ask() is the AO's): the frame the
 * receiver last produced, published or not. Answered within the step, but the
 * request may sit in the queue past a bounded wait, so lend storage that outlives
 * the call. @p gen goes into @p ack (release) just before @p done.
 *
 * @param out  kdrv_ir_frame_t *, filled only when a frame has been heard;
 *             may be NULL. Outlives the request.
 * @param have Where to write whether anything has ever been heard; may be
 *             NULL. False leaves @p out untouched.
 * @param done Signalled once, when @p out and @p have are filled. May be
 *             NULL for a caller that does not wait.
 * @param gen  This request's tag, written back to @p ack before @p done.
 * @param ack  Where that tag goes; may be NULL for a caller whose semaphore is
 *             its own.
 */
void ir_last_request(void *out, bool *have, khal_sem_t done,
                     uint32_t gen, uint32_t *ack);

/*
 * ---- The asks: kode_sys's requests, answered to the asking AO ----
 * The audio asks' contract, with AO_Ir as the owner: the answer is posted to
 * @p who exactly once, one ask of each kind per asker, and the same three
 * returns. A buffer an ask lends is the asker's again once answered.
 */

/**
 * @brief Send the frame @p sym lends; answered with IR_SEND_RAW_RSP_SIG once it
 *        went or was refused.
 * @param who        The asking AO.
 * @param sym        IrSymbol[@p n], mark first, copied when the call starts.
 * @param n          How many, 1..KDRV_IR_TX_MAX_SYMBOLS; more is answered
 *                   KODE_DENIED, unsent.
 * @param carrier_hz The carrier to send on.
 * @param start_ms   How long AO_Ir may hold it before it must start; later it
 *                   is answered KODE_TIMEOUT, unsent.
 * @return As the asks above.
 */
kode_status_t ir_send_raw_ask(QActive *who, const IrSymbol *sym, uint16_t n,
                              uint32_t carrier_hz, uint32_t start_ms);

/**
 * @brief Listen for a frame; answered with IR_CAPTURE_RSP_SIG when one is
 *        heard or @p ms has gone by.
 * @param who The asking AO.
 * @param out IrSymbol[@p cap], filled in place before the answer and never after.
 * @param cap How many it holds.
 * @param ms  How long to listen.
 * @return As the asks above.
 */
kode_status_t ir_capture_ask(QActive *who, IrSymbol *out, size_t cap, uint32_t ms);

/**
 * @brief Ask for the last frame heard; answered with IR_LAST_RSP_SIG.
 * @param who The asking AO.
 * @return As the asks above.
 */
kode_status_t ir_last_ask(QActive *who);

/* ---- AO_Display: owner of the AMOLED panel ------------------------------
 * Owns power, brightness and the pixel path (DISPLAY_FLUSH_SIG). Publishes
 * DISPLAY_STATE_SIG (up, bright) once the panel's fate is known, and on request.
 * Two exceptions to events: flush completion is kdrv_display's semaphore, given
 * from the DMA ISR (cache disabled, so no callback) because LVGL waits inside its
 * render call (kdrv_display_flush_wait()); and kdrv_display's shutdown handler
 * resets the panel inside esp_restart(), in the restarting task. The first
 * covers a compose frame too (display_compose_run()): the renderer hands the
 * frame over by event and waits for its answer on a semaphore, inside its own
 * render work, bounded, and AO_Display never waits for the renderer. Two
 * renderers hold it: kscreen, and kode_screen's glass (kode_glass.h), whose
 * one frame a step waits for its flip and its answer, at most
 * KODE_GLASS_WORST_MS.
 */
extern QActive * const AO_Display;  /**< The panel owner AO. */
void Display_ctor(void);            /**< Construct it; kaos_display_start() calls it. */
/**
 * @brief Construct AO_Display and start it at KODE_PRIO_DISPLAY, on its own queue and
 *        stack, then register its settings.
 */
void kaos_display_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_display_start() calls it. */
void kaos_display_register(void);

/**
 * @brief Ask AO_Display to publish DISPLAY_STATE_SIG again.
 *
 * For an AO started after kode_init()'s announcement: subscribe, then ask. Call
 * it only once kode_init() has returned: before, AO_Display has no queue and the
 * post asserts.
 */
void display_state_request(void);

/**
 * @brief Subscribe @p who to DISPLAY_STATE_SIG, AO_Display's report of the panel.
 *
 * A bare subscription names nobody: this call is what links AO_Display into
 * an app whose AO needs the panel up, so that kode_init() starts it and its
 * bring-up publishes the state. It posts nothing, so an initial transition
 * that runs before AO_Display's start may call it.
 *
 * @param who The listening Active Object.
 */
void display_state_subscribe(QActive const *who);

#if CONFIG_KODE_LOWPOWER
/**
 * @brief Ask AO_Display to light the glass for the minute's glyphs, then let it
 *        go dark.
 *
 * AO_LowPower's minute, while the board is ASLEEP. A static event: nothing to refuse.
 */
void display_minute_request(void);
#endif

/**
 * @brief Ask AO_Display for a panel brightness.
 *
 * @param pct     5..100 for a user setting; AO_Display enforces that floor only
 *                when @p persist, so the black is never stored. Otherwise
 *                @p pct passes through untouched, 0 included.
 * @param persist true: the user's setting, stored for the next boot. false:
 *                transient (a slider mid-drag), nothing written.
 */
void display_brightness_request(uint8_t pct, bool persist);

/* ---- The glass asleep ------------------------------------------------------
 * kode_sys_screen_sleep() posts DISPLAY_SLEEP_REQ_SIG. To sleep, AO_Display
 * parks whoever draws (DISPLAY_PARK_SIG, answered with kode_sys_screen_parked()),
 * puts the panel in sleep-in and takes its link down; to wake, it brings both
 * back, gives the brightness and publishes DISPLAY_REPAINT_SIG. Each request
 * ends in one DISPLAY_SLEEP_SIG. A task hears no event, so the same is kept in
 * two words any thread may read: display_asleep() and display_sleep_last().
 * With AO_LowPower the board's rest outranks the request: a round takes the
 * glass over as it finds it, and the AWAKE that ends the rest wakes it.
 */

/** @brief How the last request to sleep or wake the glass ended. */
typedef struct {
    uint16_t answers;   /**< Requests answered since the boot; it wraps.     */
    uint8_t  rc;        /**< The last answer's kode_status_t.                */
    uint8_t  why;       /**< The last answer's display_sleep_why_t.          */
} display_sleep_last_t;

/**
 * @brief Whether the glass is at rest: its link down, the panel asleep or, in
 *        the board's ASLEEP, dimmed and showing its memory.
 *
 * A plain read of one word, from any thread. True from the moment AO_Display
 * has taken the link down until it has brought the glass back.
 *
 * @return true while the glass is at rest.
 */
bool display_asleep(void);

/**
 * @brief How the last request to sleep or wake the glass ended.
 *
 * A plain read of one word, from any thread. AO_Display writes it just before
 * it publishes DISPLAY_SLEEP_SIG, so a change of @c answers is one more
 * request answered.
 *
 * @param out Filled; all zero before the first answer.
 */
void display_sleep_last(display_sleep_last_t *out);

/**
 * @brief A reason of DisplaySleepEvt in words, for a log line or an error text.
 * @param why A display_sleep_why_t.
 * @return The words; "" for DISPLAY_SLEEP_WHY_NONE and for a value that is no reason.
 */
const char *display_sleep_why_text(uint8_t why);

/**
 * @brief Tell AO_Display the renderer has stopped drawing, and hand it the
 *        glyphs the minute is drawn from.
 *
 * What a renderer answers a round of AO_LowPower with; an app's sleep
 * (DISPLAY_PARK_SIG) is answered with kode_sys_screen_parked(). The hand-over
 * carries no park number, whatever @c park @p e holds. The strip is not
 * copied: it stays the caller's, in PSRAM, until the next AWAKE (see
 * DisplayGlyphsEvt). The event is copied; @p e need not outlive the call.
 *
 * @param e The glyphs and where they go; NULL when the renderer has none to give.
 */
void display_glyphs_hand(const DisplayGlyphsEvt *e);

/* ---- Capture: a picture of the panel ------------------------------------
 * AO_Display owns the panel, so a capture is asked for. The answer is a loan:
 * the 402 KB buffer is collected separately and held until released, like
 * storage_buf(). Every path that begins a capture must end it, or its PSRAM
 * stays held and every later capture is refused.
 */

/**
 * @brief Ask AO_Display for a copy of the frame on the glass.
 *
 * Answered with DISPLAY_CAPTURE_RSP_SIG to @p who: size, and whether anything is
 * drawn. Refused without KODEOS_SCREENSHOT, with no framebuffer or PSRAM for the
 * copy, or while a capture is open.
 */
void display_capture_request(QActive *who);

/**
 * @brief The captured image: a complete BMP, header included.
 *
 * Valid only between a DISPLAY_CAPTURE_RSP_SIG that said KODE_OK and the
 * matching display_capture_release(). Read it, do not keep it.
 */
const uint8_t *display_capture_buf(void);

/** @brief Give the capture back, and its buffer with it. */
void display_capture_release(void);

/* ---- Shot: the glass as one JPEG -----------------------------------------
 * A capture is a 402 KB BMP; a shot is the same frame, top-down, compressed
 * by the P4's codec to a few tens of KB - small enough to upload. The loan
 * works as the capture's does: the buffer is collected with
 * display_shot_buf() and held until display_shot_release(), and every path
 * that begins a shot must end it.
 */

/** @brief The largest JPEG a shot or a frame holds, and the size of its buffer.
 *         A glass that encodes larger is refused with KODE_ERROR. */
#define KSHOT_JPEG_CAP  (64U * 1024U)

/**
 * @brief Ask AO_Display for the glass as one JPEG.
 *
 * Answered with DISPLAY_SHOT_RSP_SIG to @p who: the length and KODE_OK;
 * KODE_DENIED codec busy or a shot or frame already lent; KODE_NO_RESOURCES no
 * codec (no KODEOS_MIRROR, or start-up failed), no framebuffer or no PSRAM; KODE_ERROR
 * larger than KSHOT_JPEG_CAP. Only KODE_OK lends. The buffer is kept after the
 * first shot; a shot touches no mirror credit or dirty range.
 *
 * @param who     The AO the answer goes to.
 * @param quality JPEG quality, 1..100.
 */
void display_shot_request(QActive *who, uint8_t quality);

/**
 * @brief Ask AO_Display for a frame: the glass as one JPEG, only when it changed.
 *
 * Answered with DISPLAY_FRAME_RSP_SIG to @p who. The glass changed when rows
 * reached it since the last request, or when a change is still owed: one whose
 * frame was neither lent nor refused as too big. Not changed and not @p always:
 * @c changed false, KODE_OK, nothing lent. Otherwise @c changed is true and the
 * answer is a shot's, with its statuses and its loan: display_shot_buf(), then
 * display_shot_release(); KODE_DENIED too when the pixel accelerator refuses.
 * While the mirror streams, paused or not, the changed rows are its own: the
 * answer is KODE_DENIED at once with @c changed false, @p always or not, and
 * nothing is read, made or owed. The first request after it must be @p always:
 * the rows that changed under it are not seen. Needs CONFIG_KODEOS_MIRROR.
 *
 * @param who     The AO the answer goes to.
 * @param scale   1 for full size, 2 to also halve both axes. Any other value
 *                is corrected to 1.
 * @param quality JPEG quality, 1..100.
 * @param always  Make the frame even of a glass that did not change.
 */
void display_frame_request(QActive *who, uint8_t scale, uint8_t quality, bool always);

/**
 * @brief The shot, or the frame: a complete JPEG.
 *
 * Valid only between the DISPLAY_SHOT_RSP_SIG or DISPLAY_FRAME_RSP_SIG that lent
 * it and the matching display_shot_release(). Read it, do not keep it.
 *
 * @return The JPEG, or NULL when nothing is lent.
 */
const uint8_t *display_shot_buf(void);

/** @brief Give the shot or the frame back: the buffer is kept for the next one, but it is
 *         no longer lent, and display_shot_buf() answers NULL again. */
void display_shot_release(void);

/* ---- JPEG: the codec, behind its owner -----------------------------------
 * Blocking requests: for a worker task, never an AO but one whose step may
 * wait. A request is either given up before AO_Display takes it (KODE_TIMEOUT:
 * nothing runs for it, then or later) or waited for until it is over, three
 * seconds more at most. Only KODE_IO_ERROR leaves the codec maybe still writing
 * its destination: the buffers of that request are not freed. Built with
 * CONFIG_KODE_JPEG; without it both are refused, logged.
 */

/**
 * @brief Compress a picture of the caller's into a buffer of the caller's.
 *
 * AO_Display owns the codec and encodes in its step. Nothing is kept between
 * two calls.
 *
 * @param ask        The caller's state, in static storage; never shared
 *                   between threads.
 * @param job        The picture (@c src, @c w, @c h, @c quality) and the room
 *                   (@c dst, @c cap); copied into the request.
 * @param timeout_ms How long to wait for AO_Display to take it.
 * @param len        Receives the JPEG's length; 0 unless KODE_OK.
 * @return KODE_OK; KODE_DENIED busy, malformed or a build without
 *         CONFIG_KODE_JPEG; KODE_NO_RESOURCES when the JPEG does not fit its
 *         room; KODE_TIMEOUT when AO_Display did not take the request;
 *         KODE_ERROR when the codec did not start or refused the picture;
 *         KODE_IO_ERROR when it never ended.
 */
kode_status_t display_jpeg_encode(display_ask_t *ask, display_jpeg_t const *job, uint32_t timeout_ms,
                                  uint32_t *len);

/**
 * @brief Decompress a JPEG of the caller's into RGB565, rows packed.
 *
 * AO_Display decodes in its step, into a block this call takes from PSRAM and
 * gives back: the codec makes whole blocks of 8 or 16 pixels, and the rows are
 * copied out of it here, in the caller's thread. A gray JPEG is made RGB565
 * likewise.
 *
 * @param ask        As for display_jpeg_encode().
 * @param jpeg       The file.
 * @param len        Its bytes.
 * @param px         Receives the pixels; may be NULL when @p cap is 0.
 * @param cap        Its room, in pixels.
 * @param timeout_ms As for display_jpeg_encode().
 * @param w          Receives the width; 0 when the file was not read as far.
 * @param h          Receives the height, likewise.
 * @return KODE_OK; KODE_NO_RESOURCES when the picture does not fit @p cap (@p w
 *         and @p h say its size) or there is no memory for the block or the
 *         codec; KODE_ERROR for a file the codec does not decode; the rest as
 *         display_jpeg_encode().
 */
kode_status_t display_jpeg_decode(display_ask_t *ask, const uint8_t *jpeg, uint32_t len, uint16_t *px,
                                  uint32_t cap, uint32_t timeout_ms, uint16_t *w, uint16_t *h);

struct kdrv_compose_frame;  /* kdrv_compose_frame.h's frame: taken by pointer below */

/**
 * @brief Run a frame of the pixel accelerator's passes, and wait for its one answer.
 *
 * AO_Display owns the accelerator. It checks every pass before any runs, then
 * runs them in order into the frame's destination, a picture of the caller's
 * or the panel's back framebuffer, in steps of about one pass over the glass,
 * and with @c flip hands the back framebuffer to the panel once every pass
 * ran. A blocking request, asked by the screen's AO (kode_screen's glass),
 * by kscreen's renderer inside its own pass, by AO_Autotest's bench row or
 * by a worker task; the call holds that AO's step for up to @p timeout_ms
 * plus two seconds.
 * Built with CONFIG_KODE_COMPOSE, which kode_screen selects; without it
 * every frame is refused, logged.
 *
 * The frame is a PSRAM block of the caller's, lent with the request: it and
 * the pictures it names, its scratch pictures included, must outlive the
 * call. A request is either given up before AO_Display takes it
 * (KODE_TIMEOUT: nothing of it is read, then or later) or waited for until
 * its last pass is over, two seconds more at most. Only KODE_IO_ERROR leaves
 * a frame that may still be read and a pass that may still be writing: that
 * frame and its pictures are not freed or reused. Such a frame is marked
 * abandoned: no pass of it runs after the one under way, and it never flips.
 *
 * Frames are run one at a time, in the order asked. A frame into the back
 * framebuffer never draws the buffer on the glass: one that waits behind a
 * flip begins once AO_Display has served that flip, and a frame whose back
 * framebuffer is moved between two of its steps (a renderer's flush served
 * in between) stops there.
 *
 * The answer is written into the frame: @c done, the passes that ran;
 * @c failed, the pass refused or stopped, KDRV_COMPOSE_NO_PASS for the frame
 * itself; @c why; @c owed, a flip whose completion kdrv_display_flush_wait()
 * is to take before the back framebuffer is drawn again; @c us, the
 * microseconds inside the passes.
 *
 * @param ask        The caller's state, in static storage; never shared
 *                   between threads.
 * @param frame      The frame.
 * @param timeout_ms How long to wait for AO_Display to take it.
 * @return KODE_OK; KODE_DENIED for a NULL argument, a frame or a pass
 *         kdrv_compose_frame_check() refuses, a glass that is asleep
 *         (display_asleep()) or a build without CONFIG_KODE_COMPOSE;
 *         KODE_NO_RESOURCES with no event to carry the request, no room in
 *         AO_Display's queue, or as many frames waiting as may wait (all
 *         three KDRV_COMPOSE_WHY_BUSY), no back framebuffer, no frame on
 *         the glass to read, a back framebuffer the panel has not left
 *         since the last flip, a back framebuffer moved under the frame, no
 *         accelerator, or no event or room in the queue for the flip;
 *         KODE_TIMEOUT when AO_Display did not take the request in time;
 *         KODE_ERROR when the accelerator refused a pass; KODE_IO_ERROR when a
 *         frame it took never ended.
 */
kode_status_t display_compose_run(display_ask_t *ask, struct kdrv_compose_frame *frame,
                                  uint32_t timeout_ms);

/**
 * @brief How long display_compose_run() goes on waiting for a frame AO_Display has taken, ms.
 *
 * Far longer than a frame of KDRV_COMPOSE_FRAME_MAX passes, which takes tens
 * of milliseconds: a frame that outlasts it is an accelerator that stopped
 * answering (KODE_IO_ERROR).
 */
#define DISPLAY_COMPOSE_RUN_MAX_MS 2000U

/* ---- Mirror: the panel, live -------------------------------------------
 * A live stream of small JPEG frames from the panel's framebuffer, paced by a
 * credit window the host operates with display_mirror_ack(). AO_Display owns the
 * codec and the PPA scaler because it owns the panel. Compiled under
 * CONFIG_KODEOS_MIRROR (which needs CONFIG_KODEOS_SCREENSHOT): off, these four
 * symbols and display_frame_request(), their two claims and ~530 KB of buffers do not exist.
 */

/** @brief The highest JPEG quality a mirror hands the codec.
 *
 * The verb accepts q=1..100, but a full panel measured 19.7 KB at q70; much
 * higher qualities would overflow the console mirror's 32 KB and drop every frame.
 */
#define KMIRROR_QUALITY_MAX   70U

/**
 * @brief Start streaming the panel.
 *
 * The next frame is always the whole panel. Calling again while streaming is a
 * reattach: it restarts the credit window and forces a full frame.
 *
 * @param scale   1 for full size, 2 to also halve both axes. Any other value
 *                is corrected to 1.
 * @param quality 1..100 for the JPEG encoder. 0 or out of range is corrected
 *                to 70, the mirror spec's own default.
 */
void display_mirror_start(uint8_t scale, uint8_t quality);

/** @brief Stop streaming. A mirror nobody is watching should not hold the
 *         codec, so this disarms the mirror's own pacer outright. */
void display_mirror_stop(void);

/**
 * @brief Tell AO_Display the host has received up to @p seq.
 *
 * Cumulative, like TCP's. A stale or invented sequence is refused, so a bad ack
 * cannot open the credit window without bound.
 */
void display_mirror_ack(uint16_t seq);

/**
 * @brief Ask AO_Display what the mirror is doing right now.
 *
 * Answered with a published DISPLAY_MIRROR_INFO_SIG. The state changes tick to
 * tick, so ask fresh rather than cache it.
 */
void display_mirror_info_request(void);

/**
 * @brief Ask AO_Display to self-test the panel - `test component=display`.
 *
 * Verdict: a published TEST_RESULT_SIG "display". It opens with
 * DISPLAY_TEST_INTRO, the glass still the renderer's to say what is coming,
 * until BUTTON_TOP or KODE_DISPLAY_TEST_INTRO_MS. Then white, red, green, blue,
 * black are painted as DISPLAY_TEST_SIG questions: BUTTON_TOP confirms,
 * BUTTON_BOT denies, KODE_DISPLAY_TEST_STEP_MS fails; no panel answers
 * `panel=absent` at once. Flushes after the opening are completed but not
 * painted, so it ends with DISPLAY_REPAINT_SIG. Presses are answers until
 * DISPLAY_TEST_DONE: do not act on them.
 */
void display_test_request(void);

/* ---- AO_Touch: owner of the touch panel ---------------------------------
 * The controller's IRQ is P6 of the expander, so this AO reads nothing until
 * AO_IoExp publishes that line falling; from then until the release it polls
 * every KODE_TOUCH_POLL_MS, and publishes TOUCH_EVT_SIG on every change.
 * Waits for DISPLAY_STATE_SIG before touching the chip, because panel and
 * touch share a reset line.
 */
extern QActive * const AO_Touch;    /**< The touch owner AO. */
void Touch_ctor(void);              /**< Construct it; kaos_touch_start() calls it. */
/**
 * @brief Construct AO_Touch and start it at KODE_PRIO_TOUCH, on its own queue and
 *        stack.
 */
void kaos_touch_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_touch_start() calls it. */
void kaos_touch_register(void);

/**
 * @brief Ask AO_Touch to read, write or dump one field of the CST820.
 *
 * @p field is a resolved kdrv_cst820_field_t; @p value is read only for
 * FIELD_OP_SET. Answered to @p who as TOUCH_FIELD_RSP_SIG (TouchFieldEvt); a NULL
 * @p who is not answered. No controller: KODE_DENIED. A dry pool drops it.
 */
void touch_field_request(QActive *who, uint8_t op, uint16_t field, int32_t value);

/**
 * @brief Ask AO_Touch to run the guided touch test - `test component=tp`.
 *
 * Checks the identity, then shows two targets as TOUCH_TEST_SIG prompts; a tap's
 * average must land within KODE_TOUCH_TEST_TOL_PX. A miss repeats the target, the
 * KODE_TOUCH_TEST_TRIES-th fails; KODE_TOUCH_TEST_STEP_MS with none times out.
 * Nothing is calibrated. Verdict: TEST_RESULT_SIG "tp"; no controller fails at once.
 */
void touch_test_request(void);

/**
 * @brief Tell the guided touch test about a finger the console injected.
 *
 * The test judges what the panel read, and an injected finger is not read
 * from the panel: without this a station with nobody at it cannot run the row.
 *
 * @param x       Where, in the panel's pixels.
 * @param y       Where.
 * @param pressed true while the finger is down; false is its lift.
 */
void touch_test_inject(int16_t x, int16_t y, bool pressed);

/**
 * @brief Subscribe @p who to TOUCH_EVT_SIG, AO_Touch's report of the finger.
 *
 * A bare subscription names nobody: this call is what links AO_Touch into an
 * app that listens for touch, so that kode_init() starts it.
 *
 * @param who The listening Active Object.
 */
void touch_subscribe(QActive const *who);

/**
 * @brief Ask AO_Touch for the guided touch test on behalf of another client.
 *
 * touch_test_request()'s test; each TOUCH_TEST_SIG step carries @p origin, so
 * AO_Autotest and the console (TEST_ORIGIN_AUTOTEST only) ignore it. A dry pool
 * drops the request.
 *
 * @param origin The client's own number; TEST_ORIGIN_AUTOTEST (0) is the
 *               autotest's, what touch_test_request() uses.
 */
void touch_test_request_from(uint8_t origin);

/**
 * @brief End the guided touch test client @p origin asked for, with no verdict.
 *
 * The same as buttons_test_cancel_request(), for AO_Touch.
 *
 * @param origin The client's own number, as touch_test_request_from() had it.
 */
void touch_test_cancel_request(uint8_t origin);

/**
 * @brief One step of the guided touch test as its record reads on the wire.
 *
 * The one format every client prints: `step=<n> of=<total> target=<x>,<y>` for a
 * prompt, `step=<n> target=<x>,<y> got=<x>,<y> result=pass|fail|miss` for a tap,
 * `step=<n> target=<x>,<y> result=timeout` for none, without the `>|`.
 *
 * @param t    The step, as AO_Touch published it.
 * @param out  Receives the record, NUL-terminated.
 * @param size Bytes at @p out.
 * @return The record's length; 0 for a step with no record (TP_TEST_DONE)
 *         or a NULL argument.
 */
size_t touch_test_record(TouchTestEvt const *t, char *out, size_t size);

/* ---- AO_IoExp: owner of the TCA6408A expander ----------------------------
 * Reads the eight pins on the chip's interrupt (GPIO6) and on request, publishes
 * IOEXP_INPUT_SIG, and drives an output when asked by event (AO_Display's P7
 * supply, the console). Priority above AO_Display: an edge is one read, one publish.
 */
extern QActive * const AO_IoExp;    /**< The expander owner AO. */
void IoExp_ctor(void);              /**< Construct it; kaos_ioexp_start() calls it. */
/**
 * @brief Construct AO_IoExp and start it at KODE_PRIO_IOEXP, on its own queue and
 *        stack.
 */
void kaos_ioexp_start(void);

/**
 * @brief Ask AO_IoExp to read the input register now and publish it.
 *
 * The debounce in AO_Buttons asks for its confirming sample this way, and
 * `btn_read` asks for its snapshot. The answer is a published
 * IOEXP_INPUT_SIG, changed or not.
 */
void ioexp_read_request(void);

/**
 * @brief Ask AO_IoExp to read, write or dump one field of the expander.
 *
 * @p field is a resolved kdrv_tca6408a_field_t; @p value is read only for
 * FIELD_OP_SET. Posted to @p who (not published) as IOEXP_FIELD_RSP_SIG
 * (IoexpFieldEvt); a NULL @p who is not answered. A dry pool drops it.
 */
void ioexp_field_request(QActive *who, uint8_t op, uint16_t field, int32_t value);

/**
 * @brief Ask AO_IoExp to self-test the expander - `test component=ioexp`.
 *
 * The verdict is a published TEST_RESULT_SIG named "ioexp": the chip
 * answers, P0..P6 read as inputs, and reading the input register releases
 * the INT line. Every reading goes out as a log line before the verdict.
 */
void ioexp_test_request(void);

/* ---- AO_Buttons: owner of the six push-buttons --------------------------
 * Five are bits of AO_IoExp's publish, the sixth is GPIO35. Two equal samples
 * KODE_SYS_BUTTON_SETTLE_MS apart move a button; BUTTON_EVT_SIG goes out on change.
 * Top and bottom publish BUTTON_HOLD_SIG after KODE_BUTTON_HOLD_MS, and bottom,
 * held on, BUTTON_HOME_HOLD_SIG after KODE_HOME_HOLD_MS; top publishes
 * BUTTON_DOUBLE_SIG for a second press within KODE_BUTTON_DOUBLE_MS of the first's
 * release (not after a hold).
 */
extern QActive * const AO_Buttons;  /**< The button owner AO. */
void Buttons_ctor(void);            /**< Construct it; kaos_buttons_start() calls it. */
/**
 * @brief Construct AO_Buttons and start it at KODE_PRIO_BUTTONS, on its own queue
 *        and stack.
 */
void kaos_buttons_start(void);

/**
 * @brief Ask AO_Buttons to log what every button reads right now.
 *
 * The console's `btn_read`: tells "nobody pressed" from "the expander is silent".
 */
void buttons_dump_request(void);

/**
 * @brief Ask AO_Buttons to run the guided button test - `test component=buttons`.
 *
 * Six BTN_TEST_SIG prompts, one button each, alternating pad and single buttons to
 * expose bridges. A press passes if alone and released in KODE_BUTTONS_TEST_RELEASE_MS.
 * Wrong button: forgiven twice, then fail. Two at once: forgiven once. Each prompt
 * waits for all released (two held reset the P4). KODE_BUTTONS_TEST_STEP_MS times
 * out. Verdict: TEST_RESULT_SIG "buttons"; a button held at the start fails at once.
 */
void buttons_test_request(void);

/**
 * @brief Ask AO_Buttons for the guided button test on behalf of another client.
 *
 * buttons_test_request()'s test; each BTN_TEST_SIG step carries @p origin, so
 * AO_Autotest and the console (TEST_ORIGIN_AUTOTEST only) ignore it. A dry pool
 * drops the request.
 *
 * @param origin The client's own number; TEST_ORIGIN_AUTOTEST (0) is the
 *               autotest's, what buttons_test_request() uses.
 */
void buttons_test_request_from(uint8_t origin);

/**
 * @brief End the guided button test client @p origin asked for, with no verdict.
 *
 * The prompts stop and nothing more is published for it. A test not running, or
 * another client's, is left alone. A dry pool drops it; the test then times out.
 *
 * @param origin The client's own number, as buttons_test_request_from() had it.
 */
void buttons_test_cancel_request(uint8_t origin);

/**
 * @brief One step of the guided button test as its record reads on the wire.
 *
 * The one format every client prints, the console's `test
 * component=buttons` and AO_TestDot's run alike: `step=<n> of=<total>
 * press=<name>` for a prompt, `step=<n> button=<name> result=pass ms=<ms>`,
 * `step=<n> button=<name> result=timeout`, and for every other outcome
 * `step=<n> button=<name> result=stuck|wrong|double|doublefail|held|giveup
 * pressed=<names joined by '+'> ms=<ms>`, without the `>|`.
 *
 * @param t    The step, as AO_Buttons published it.
 * @param out  Receives the record, NUL-terminated.
 * @param size Bytes at @p out.
 * @return The record's length; 0 for a step with no record (BTN_TEST_DONE),
 *         a button out of range or a NULL argument.
 */
size_t buttons_test_record(ButtonsTestEvt const *t, char *out, size_t size);

/**
 * @brief Which buttons are down: bit (1 << kdrv_button_t) set = pressed.
 *
 * Each button as the last BUTTON_EVT_SIG about it said, injected or confirmed, so
 * a poll and a subscriber agree. Never blocks, touches no bus; safe from any task
 * or AO. What kode_sys_button_read_mask() answers. Ids are the published ones,
 * pad rotation included; `btn_read` and the guided test report them as wired.
 */
uint8_t buttons_down(void);

/**
 * @brief How many times a button has been pressed since boot.
 *
 * Counts up-to-down edges of the same stream as buttons_down(), injected presses
 * included. Monotonic, wraps at 2^32; one atomic 32-bit read, safe from any task
 * or core. What kode_sys_button_read_presses() answers. Ids are the published ones.
 *
 * @param id A kdrv_button_t.
 * @return The presses so far; 0 for an id out of range.
 */
uint32_t buttons_presses(uint8_t id);

/**
 * @brief Publish one button change as though AO_Buttons had confirmed it.
 *
 * The console's `btn`: downstream it reads as a thumb's, but for ButtonEvt's
 * `remote`, and buttons_down() follows it. Stamped with the call's time; safe
 * from any task. It starts no hold clock and feeds no double-press detector: a
 * script publishes hold or double itself (`btn ... state=hold|double`).
 *
 * @param id      A kdrv_button_t.
 * @param pressed The new state.
 * @param remote  What the event's `remote` says: true when a console line
 *                from the Kode channel or a scheduled entry asked for it.
 * @return false for an id out of range or a dry event pool (nothing
 *         published, nothing recorded); true once published.
 */
bool buttons_inject(uint8_t id, bool pressed, bool remote);

/**
 * @brief Turn the pad with the glass, by @p quarter_turns.
 *
 * For kscreen_set_rotation() with CONFIG_KSCREEN_ROTATE_PAD: the four pad buttons
 * publish the direction they point on the rotated glass; TOP and BOT never turn.
 * Applied once no pad button is down, so a press and its release name the same
 * button. Posts a static event: never lost. Safe from any AO.
 *
 * @param quarter_turns 0, 1, 2 or 3 for 0, 90, 180 or 270 degrees, the values
 *                      of lv_display_rotation_t. Anything else is ignored.
 */
void buttons_rotation_request(uint8_t quarter_turns);

/* ---- AO_Power: owner of the PMIC and the fuel gauge ---------------------
 * Two chips, one owner: the BQ25896 knows whether the cell is charging and
 * the CW2217 knows what its voltage is, and neither is useful alone.
 * Publishes POWER_EVT_SIG every couple of seconds.
 */
extern QActive * const AO_Power;    /**< The battery owner AO. */
void Power_ctor(void);              /**< Construct it; kaos_power_start() calls it. */
/**
 * @brief Construct AO_Power and start it at KODE_PRIO_POWER, on its own queue and
 *        stack, then register its settings.
 */
void kaos_power_start(void);

/** @brief Ask AO_Power to log everything both chips say - the console's `bat_info`. */
void power_dump_request(void);

/**
 * @brief Ask AO_Power for one reading, published as POWER_EVT_SIG, and for the
 *        wall clock to be kept if a keep is due. Logs nothing.
 *
 * What AO_LowPower asks once a minute while the board sleeps: the cable shows
 * in the reading, and the poll that keeps the clock does not run asleep.
 */
void power_peek_request(void);

/**
 * @brief Ask AO_Power whether a cable is in: one register of the BQ25896.
 *
 * A whole reading, published as POWER_EVT_SIG, follows only when the answer
 * differs from the last reading published, or when none was. Logs nothing,
 * reads no gauge and keeps no clock: what AO_LowPower asks every
 * KODE_LOWPOWER_CABLE_LOOK_MS while the P4 sleeps, ASLEEP or in the CPU part
 * of an app's rest, where nothing else reads the charger for a cable.
 *
 * @return true when the request was queued; false when the queue is within
 *         KQP_POWER_POST_MARGIN, and nothing was queued.
 */
bool power_cable_request(void);

/**
 * @brief Ask AO_Power to read, write or dump one field of one chip.
 *
 * The console's `pmic` and `gauge`. @p field is the resolved driver enum
 * (kdrv_bq25896_field_t or kdrv_cw2217_field_t); @p value is read only for
 * POWER_OP_SET. Answered with a published POWER_FIELD_SIG. A dry pool drops it.
 */
void power_field_request(uint8_t chip, uint8_t op, uint16_t field, int32_t value);

/**
 * @brief Ask AO_Power to self-test one chip - `test component=pmic|gauge`.
 *
 * Verdict: TEST_RESULT_SIG "pmic" or "gauge"; needs the battery and USB. PMIC: id,
 * boot policy, 5 V USB, a cell voltage, SYS regulated, thermistor in band, no
 * fault, charging. Gauge: id, algorithm up, voltage and current agree with the
 * PMIC's (at least 200 mA). POWER_DEPTH_ANSWER skips SYS, charging and current.
 *
 * @param chip  POWER_CHIP_PMIC or POWER_CHIP_GAUGE.
 * @param depth POWER_DEPTH_FULL or POWER_DEPTH_ANSWER.
 */
void power_test_request(uint8_t chip, uint8_t depth);

/**
 * @brief Run the `power_plug` row: the charger in, both chips judged, the
 *        charger out.
 *
 * Guided, its steps published as POWER_TEST_SIG. No charger within
 * KODE_POWER_PLUG_STEP_MS answers TEST_SKIP_SIG; a charger that is never
 * taken out again publishes a POWER_TEST_TIMEOUT step and fails. The gauge's
 * ammeter is judged only when the cell takes enough current to prove it. The
 * answer is named "power".
 */
void power_plug_test_request(void);

/**
 * @brief Ask AO_Power for one owner-level operation on the PMIC.
 *
 * The console's `boost` and `pmic_reset`; the facade's power calls post
 * power_ctrl_evt() themselves. @p op is POWER_CTRL_*, @p value its argument.
 * Answered with a published POWER_CTRL_SIG. A dry pool drops it.
 */
void power_ctrl_request(uint8_t op, int32_t value);

/**
 * @brief The event power_ctrl_request() posts, built for a caller that posts it itself.
 * @param op    POWER_CTRL_*.
 * @param value Its argument.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *power_ctrl_evt(uint8_t op, int32_t value);

/**
 * @brief Ask AO_Power to cut the battery from VSYS (BQ25896 ship mode).
 *
 * On battery the board powers off while AO_Power handles it, so nothing after
 * runs. Wake: BUTTON_BOT (QON) or USB. With USB present the board stays up and
 * AO_Power logs that. Posts with KQP_POWER_POST_MARGIN.
 *
 * @return true when the request was queued; false when the queue is within
 *         its margin, and nothing was queued.
 */
bool power_ship_request(void);

/** @brief AO_Power's last reading, as the facade needs it. */
typedef struct {
    uint16_t vbat_mv;   /**< The cell, mV: the gauge's, else the PMIC's (20 mV steps). */
    uint8_t  soc_pct;   /**< The level, 0-100; only meaningful when gauge_ok.                          */
    uint8_t  charging;  /**< kdrv_bq25896_chrg_stat_t.                                                 */
    bool     vbus;      /**< The PMIC sees a good input.                                               */
    bool     gauge_ok;  /**< The fuel gauge answered for this reading.                                 */
} power_reading_t;

/**
 * @brief Copy out AO_Power's last reading, whole, from any task.
 * @param out Receives the reading; untouched when there is none.
 * @return false before the first reading, or when @p out is NULL.
 */
bool power_reading(power_reading_t *out);

/**
 * @brief Ask AO_Power to tell @p who when the cable has been out for
 *        KODE_SHIP_UNPLUG_MS.
 *
 * For the factory reset's ship end; AO_Power never ships by itself. Counts from
 * the poll that sees VBUS gone (KODE_POWER_POLL_MS); a poll that sees it back
 * restarts the wait. One POWER_SHIP_DUE_SIG per arming. Not stored. A second call
 * replaces @p who; there is no cancel.
 *
 * @param who The Active Object to receive POWER_SHIP_DUE_SIG. Not NULL.
 * @return false when not posted (dry pool, full queue or NULL @p who), logged;
 *         then nothing is armed.
 */
bool power_ship_on_unplug_request(QActive *who);

/**
 * @brief Ask AO_Power for the pads delivery test's boost, on or off.
 *
 * On: BOOST_LIM to KODE_TEST_DOT_BOOST_LIM_CODE (1.2 A), then the boost on with
 * the usual checks. Off: boost off, KBSP_CELL_BOOST_LIM_CODE back. Never stored;
 * the board's limit also returns on VBUS falling and at start. Answered with one
 * POWER_BOOST_TEST_SIG to @p who, fault and current from the next poll.
 *
 * @param who The Active Object answered. Not NULL.
 * @param on  true for the boost on at the raised limit, false for off.
 * @return false when nothing was posted: the pool was dry, AO_Power's queue
 *         was within KQP_POWER_CMD_MARGIN, or @p who was NULL. No answer is
 *         coming then.
 */
bool power_boost_test_request(QActive *who, bool on);

/* ---- AO_Radio: owner of the ESP32-C5 radio coprocessor ------------------
 * The C5's EN line, the esp-hosted SDIO link, its GPIOs (by RPC) and its flash,
 * all through one sequential RPC channel: one job in flight, blocking work on the
 * AO's workers. With the link off the C5 runs its own firmware (amp power
 * included). The link and AO_Storage's card share the SDMMC controller on two
 * slots, and the card stays mounted as the link comes and goes. Compiled under
 * CONFIG_KODEOS_RADIO;
 * publishes RADIO_STATE_SIG on every change and on request.
 */
extern QActive * const AO_Radio;    /**< The C5 owner AO. */
void Radio_ctor(void);              /**< Construct it; kaos_radio_start() calls it. */
/**
 * @brief Construct AO_Radio and start it at KODE_PRIO_RADIO, on its own queue and
 *        stack, then register its settings.
 */
void kaos_radio_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_radio_start() calls it. */
void kaos_radio_register(void);

/** @brief Where the C5 link is (RadioStateEvt.link). */
typedef enum {
    KRADIO_OFF = 0,   /**< No link. The C5 runs its own firmware unbothered. */
    KRADIO_STARTING,  /**< Bring-up in flight: the C5 is being reset.       */
    KRADIO_UP,        /**< CP_INIT seen; the RPC channel answers.            */
    KRADIO_STOPPING,  /**< Teardown in flight.                               */
    KRADIO_FAILED,    /**< Bring-up failed or the transport dropped. A new
                       *   RADIO_UP_REQ_SIG retries from scratch.            */
} kradio_link_t;

/** @brief How the C5's kode_c5 release meets KDRV_C5_RELEASE_MIN
 *         (RadioStateEvt.c5_fit, radio_c5_fit()). */
typedef enum {
    KRADIO_C5_FIT_UNKNOWN = 0, /**< No link up, a slave that is not kode_c5,
                                *   or a version that is not a release.    */
    KRADIO_C5_FIT_YES,         /**< The minimum or a newer release.         */
    KRADIO_C5_FIT_OLD,         /**< Older than the minimum: the C5 needs a
                                *   newer kode_c5 for this firmware.        */
} kradio_c5_fit_t;

/**
 * @brief Ask AO_Radio to bring the C5 link up. Outcome: RADIO_STATE_SIG.
 *
 * Dropped, with a line, when AO_Radio's queue is within KQP_RADIO_POST_MARGIN
 * of full: the asker's own budget for the link covers a lost ask.
 */
void radio_up_request(void);

/**
 * @brief Ask AO_Radio to tear the link down. The C5 keeps running.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool radio_down_request(void);

/**
 * @brief Ask AO_Radio to publish RADIO_STATE_SIG again.
 *
 * Same contract as display_state_request(): only once kode_init() has
 * returned - posting to an unstarted AO is a FreeRTOS assert, not a no-op.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool radio_state_request(void);

/**
 * @brief Ask AO_Radio to leave the C5 parked for a jump that restarts the board.
 *
 * AO_Boot's request, once before it restarts. With the link up AO_Radio hangs up
 * BLE, asks the C5 to park and, only on its yes, leaves the note for @p target.
 * Always answered with one BOOT_RADIO_PARKED_SIG to AO_Boot; with no link, at once,
 * and so are a dry pool and a queue within KQP_RADIO_POST_MARGIN of full, as a
 * park the C5 refused. Compiled under CONFIG_KODEOS_RADIO; guard the call the
 * same way.
 *
 * @param target The role of the firmware the restart goes to.
 */
void radio_park_request(kdrv_radio_note_t target);

/**
 * @brief The interface reads its first screen off the card: hold the link's
 *        first words.
 *
 * Called before AO_Radio starts. radio_boot_release() ends the hold, and
 * KDRV_RADIO_GATE_MS does if nobody calls it.
 */
void radio_boot_hold(void);

/** @brief The first read is over: the link may speak (radio_boot_hold()). */
void radio_boot_release(void);

/* The wifi_*_request() calls below exist in a firmware built with
 * CONFIG_KODEOS_WIFI, and only there: the declarations stay, as the BLE ones
 * do, and a build without WiFi that calls one fails at link time naming it -
 * which is the answer, since there is no station to ask. */

/**
 * @brief Ask for a WiFi scan through the C5's radio.
 *
 * Answered on the bus: one WIFI_SCAN_ENTRY_SIG per network, then WIFI_SCAN_END_SIG,
 * even with no link (ok=false), so silence never stands for "no networks".
 * The newest Wi-Fi request wins: this one ends a Wi-Fi scan somebody asked for
 * that is in flight, and starts when the worker is back. Behind a listing it
 * publishes WIFI_SCAN_AGAIN_SIG, and the one end closes both; a newer Wi-Fi
 * request (a scan, a join, Wi-Fi switched) ends it in turn, and its end says
 * @c cut. It waits for a join; behind a Bluetooth listen, the board's own
 * round, a row or an install it is answered @c busy. While an app rests the
 * radio (KODE_LP_PART_RADIO) it is answered @c rest at once and ends nothing.
 *
 * Every entry and end of the listing carries the generation of the newest
 * request it answers. A listener that waits for its own request skips the
 * ones older than its generation: they are a listing before it, still in its
 * queue.
 *
 * @param gen Out: this request's generation; NULL when the caller reads none.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full, and then
 *         nothing was asked and nothing answers.
 */
bool wifi_scan_request(uint8_t *gen);

/**
 * @brief Ask AO_Radio to end the listing in flight before its last channel.
 *
 * The sweep wifi_scan_request() started ends after its step on the air, a few
 * seconds at most, and its WIFI_SCAN_END_SIG says @c cut, with the networks
 * heard so far before it. No other sweep is touched: not an asked scan, the
 * automatic join's round or a self-test row. With no listing in flight
 * nothing happens. No answer of its own.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing was asked.
 */
bool wifi_scan_stop_request(void);

/**
 * @brief Scan for the AO @p who; kode_sys_wifi_scan()'s door.
 *
 * Brings the link up if needed. Entries are POSTED to @p who as WIFI_SCAN_ENTRY_SIG
 * while its queue keeps KODE_STORAGE_LIST_FREE_SLOTS free, then one
 * WIFI_SCAN_RSP_SIG (no margin, refusals included): the count, rc (KODE_OK;
 * KODE_ERROR failed or link lost; KODE_NO_RESOURCES radio busy with a Bluetooth
 * listen, the board's own round, the row or an install: ask again;
 * KODE_CANCELLED a newer Wi-Fi request took its place) and whether entries were
 * dropped. It ends the Wi-Fi scan somebody asked for before it, running or
 * waiting, whose asker is told then. An asker that scans again at every answer
 * waits for its own end first: asked again at once after KODE_CANCELLED, it
 * ends the scan that replaced it, and neither ever finishes.
 *
 * @param who The asking AO.
 * @return KODE_OK when posted; KODE_DENIED for a NULL or unstarted @p who,
 *         or its scan still running; KODE_NO_RESOURCES when the pool is dry
 *         or AO_Radio's queue is within KQP_RADIO_CMD_MARGIN, nothing posted.
 */
kode_status_t wifi_scan_ask(QActive *who);

/**
 * @brief Scan for a blocked task; kode_block_wifi_scan()'s request.
 *
 * As wifi_scan_ask(), answered in @p wait instead: the rows the sweep kept
 * copied into @c wait->rows, @c rc, @c got and @c rest set, @p gen stamped into
 * @c wait->ack, then @c wait->done signalled. With the pool dry or AO_Radio's
 * queue within KQP_RADIO_CMD_MARGIN it is answered the same way at once,
 * KODE_NO_RESOURCES. @p wait must outlive the answer.
 *
 * @param wait Where the answer goes; its @c done, @c rows and @c cap set.
 * @param gen  The task's tag for this request, never 0.
 */
void wifi_scan_request_wait(ScanWaiter *wait, uint32_t gen);

/**
 * @brief Ask AO_Radio to start or stop telling @p who about Wi-Fi frames.
 *
 * Posts and returns. Always answered to @p who with WIFI_FRAMES_STATE_SIG, in
 * every state of the link: with it down the answer is KWIFI_FRAMES_NO_LINK.
 * While on, @p who gets one WIFI_FRAMES_TICK_SIG per period in which the C5
 * heard a frame, and after it one WIFI_FRAME_SIG per frame handed over; all of
 * them are posted to @p who with a margin, never published, and what its queue
 * has no room for is counted in the next tick's @c dropped. Receive only.
 * Starts nothing that was off and never leaves a network: joined, only channel
 * 0 or the network's. One asker listens at a time: another is answered
 * KWIFI_FRAMES_BUSY, and its stop changes nothing.
 *
 * @param who     Where the answers go. Never NULL.
 * @param on      true to listen, false to stop.
 * @param channel 1..KWIFI_FRAMES_CHANNEL_MAX, or 0 to stay where the radio is.
 *                Ignored for a stop.
 * @return true when the request was posted; false when the event pool was dry
 *         or AO_Radio's queue is within KQP_RADIO_CMD_MARGIN of full, and then
 *         nothing answers.
 */
bool wifi_frames_request(QActive *who, bool on, uint8_t channel);

/**
 * @brief Ask AO_Radio to start or stop telling @p who about BLE advertisements.
 *
 * Posts and returns. Always answered to @p who with BLE_HEARD_STATE_SIG, in
 * every state of the link: with it down the answer is KBLE_HEARD_NO_LINK. A
 * stop asked again while the first is still being served shares its answer.
 * While on, @p who gets one BLE_HEARD_SIG per advertisement handed over, the
 * first of them after the answer that says on. All of them are posted to
 * @p who, never published, and leave half of its queue free (KQP_HEARD_MARGIN
 * slots at least): what its queue or the pool has no room for is counted in
 * the next one's @c dropped. Passive: nothing is sent. Never brings Bluetooth
 * up: with it off in Settings, or its stack down, the answer is
 * KBLE_HEARD_BLE_OFF.
 *
 * The newest Bluetooth request wins, as ble_scan_request() says of a listen.
 * A start ends the Bluetooth listen somebody asked for, running or waiting,
 * whose asker is told then, and goes when the worker is back; another
 * asker's start takes the stream. A newer listen ends the stream in turn,
 * and so do the radio check's name find and the production row's scan as
 * they start: @p who is told KBLE_HEARD_CANCELLED at once. A Wi-Fi request
 * ends nothing of it. Behind what is not cut (a Wi-Fi scan somebody asked
 * for, the board's own round, the radio check, the production row, an
 * install, an update) a start is answered KBLE_HEARD_BUSY. Bluetooth
 * switched off, the board's rest, a C5 update and the link going end the
 * stream too, each with its reason. A stream that was ended does not come
 * back by itself: @p who asks again. Exists only in a build with
 * CONFIG_KODEOS_BLE, as the other ble_* doors do.
 *
 * @param who Where the answers go. Never NULL.
 * @param on  true to listen, false to stop.
 * @return true when the request was posted; false when the event pool was dry
 *         or AO_Radio's queue is within KQP_RADIO_CMD_MARGIN of full, and then
 *         nothing answers.
 */
bool ble_heard_request(QActive *who, bool on);

#define KODE_WIFI_PASS_MIN  8U  /**< Bytes of a Wi-Fi password that is not empty, at least (WPA2 passphrase). */

/**
 * @brief Ask AO_Radio to join @p ssid.
 *
 * Answered with WIFI_STATE_SIG: got-ip, or the refusal. Passwords live in the C5's
 * vault: a saved network asked with an empty @p pass is joined without a password
 * crossing the link; otherwise @p pass is sent once and kept if @p remember.
 * The join carries no generation (KQP_SCAN_GEN_NONE); wifi_join_request_gen()
 * gives it one.
 *
 * @param ssid     The network to join.
 * @param pass     Its password; empty for a saved network or an open one.
 * @param remember Save the network in the vault once it has worked.
 * @return true when the request was posted; false when the event pool was
 *         dry or AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full,
 *         and then nothing answers.
 */
bool wifi_join_request(const char *ssid, const char *pass, bool remember);

/**
 * @brief Ask AO_Radio to join @p ssid, as wifi_join_request(), with a
 *        generation that tells its answer from every other state.
 *
 * Exactly one WIFI_STATE_SIG carries the generation in WifiStateEvt.join_gen:
 * the one that ends this join. That is its outcome, the refusal, or, with
 * WifiStateEvt.join_dropped, the news that it never ran (a newer join or the
 * automatic round took its place, or Wi-Fi switched off, a leave or the
 * link's end dropped it while it waited). Every state published for another
 * reason carries KQP_SCAN_GEN_NONE. The generation comes from the count
 * wifi_scan_request() takes its own from.
 *
 * @param ssid     The network to join.
 * @param pass     Its password; empty for a saved network or an open one.
 * @param remember Save the network in the vault once it has worked.
 * @param gen      Out: this request's generation; NULL for none, and then the
 *                 join carries KQP_SCAN_GEN_NONE, as wifi_join_request()'s.
 * @return true when the request was posted; false when the event pool was
 *         dry or AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full,
 *         and then nothing answers.
 */
bool wifi_join_request_gen(const char *ssid, const char *pass, bool remember,
                           uint8_t *gen);

/**
 * @brief The event wifi_join_request() posts, built for a caller that posts it itself.
 * @param ssid     The network; NULL for none.
 * @param pass     Its password; NULL or empty for a saved or an open network.
 * @param remember Save the network in the vault once it has worked.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *wifi_join_evt(const char *ssid, const char *pass, bool remember);

/**
 * @brief Leave the network. The credentials stay remembered.
 *
 * wifi_forget_request() forgets them. A leave that comes while a join runs or
 * waits, during the round over the remembered networks or while the link is
 * down is kept and made as soon as AO_Radio can; from then on nothing joins a
 * network by itself until somebody asks for one.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool wifi_leave_request(void);

/**
 * @brief Whether a leave is made and nobody has asked for a network since,
 *        as AO_Radio last wrote it. Never waits; false before the first leave.
 * @return true when the board stays off Wi-Fi networks until somebody asks.
 */
bool wifi_leave_done(void);

/**
 * @brief Whether the C5's vault is known to keep no network, as AO_Radio last
 *        wrote it. Never waits.
 *
 * True once the vault's listing on the link that is up says it keeps none:
 * an autojoin round then has nothing to try and starts nothing. False when it
 * keeps one, and while nothing is known: before the link's first listing,
 * with the link down, and from a join's REMEMBER to the listing after it.
 *
 * @return true when no remembered network can be joined.
 */
bool wifi_none_remembered(void);

/**
 * @brief The event wifi_leave_request() posts, for a caller that posts it itself.
 * @return A static event; never NULL.
 */
QEvt const *wifi_leave_evt(void);

/**
 * @brief Switch the WiFi service on, and remember that it is on.
 *
 * Persists the wish, then delivers it: link up, hand off to wifi_auto_request().
 * The flag is the wish, not the outcome: a call refused while the C5 is busy is
 * still delivered by the next reconcile or boot. WIFI_STATE_SIG answers every call
 * (`enabled` is the flag). wifi_stop_request() is the opposite.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool wifi_start_request(void);

/**
 * @brief Switch the WiFi service off, and remember that it is off.
 *
 * Takes the station all the way down and clears the stored flag. The link stays
 * up: esp-hosted cannot rebuild its transport within a boot (an idle link costs
 * ~27 mA). Answered with WIFI_STATE_SIG, even when it waits for a job in flight.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool wifi_stop_request(void);

/**
 * @brief Ask AO_Radio to publish WIFI_STATE_SIG now. Answered whenever it is posted.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool wifi_state_request(void);

/**
 * @brief Ask AO_Radio to refresh the current association's signal strength.
 *
 * `wifi_info` reports the last known value without waiting. Answered with
 * WIFI_STATE_SIG once measured, or at once with no link or no association.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool wifi_rssi_request(void);

/**
 * @brief Ask AO_Radio for the station's fast mode, or for the default back.
 *
 * On: no power save, every frame answered at once, about 27 mA more. Off (default)
 * is modem save. Applied while connected; a (re)connect or stop resets it. No
 * answer: a missed fast mode is only a slow reply. AO_Net is the one caller: it
 * asks while the Kode channel receives command lines and while a job is with one
 * of its workers, and gives the default back when the last of them ends.
 *
 * @param on true for fast, false for the default.
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing was asked.
 */
bool wifi_fast_request(bool on);

/**
 * @brief Ask AO_Radio to get onto a remembered network by itself.
 *
 * Scans first and tries only the saved networks in range, strongest first (each
 * absent one would cost a 20 s timeout). Answered with WIFI_STATE_SIG. AO_Radio
 * also runs it when the link comes up with WiFi on, unless `wifi_join` is off.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool wifi_auto_request(void);

/**
 * @brief The event wifi_auto_request() posts, for a caller that posts it itself.
 * @return A static event; never NULL.
 */
QEvt const *wifi_auto_evt(void);

/**
 * @brief Ask for the remembered networks.
 *
 * Answered on the bus: one WIFI_SAVED_ENTRY_SIG per network, most recently
 * used first, then WIFI_SAVED_END_SIG. Names only - a stored password is
 * never handed back.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool wifi_list_request(void);

/**
 * @brief Ask AO_Radio to forget @p ssid. Does not disconnect.
 *
 * Answered with one published WIFI_FORGET_SIG once the forget has ended: the
 * C5's vault forgot the network or refused it, no answer came, or the link
 * went. A vault busy with another request, or no link, is answered at once
 * and forgets nothing. A forget the vault answered is followed by the saved
 * networks read again.
 *
 * @param ssid The network.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full - nothing
 *         is coming, and the caller must not wait.
 */
bool wifi_forget_request(const char *ssid);

/* ---- BLE: a host here, the controller on the C5 -------------------------
 * The radio is the coprocessor's and the stack above HCI is the P4's, so a
 * BLE connection costs the link - which is why AO_Radio owns this too, and
 * why it takes BLE down before anything that resets the C5.
 */

/**
 * @brief Switch the BLE service on, and remember that it is on.
 *
 * On means advertising whenever the flag is set and nobody is connected. The
 * pairing gate on the console service bounds exposure. As wifi_start_request():
 * persisted, link brought up, restored after reboot. Answered with BLE_STATE_SIG.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool ble_start_request(void);

/**
 * @brief Ask for a BLE scan that listens for @p ms.
 *
 * Answered on the bus: one BLE_SCAN_ENTRY_SIG per device (once, at its strongest),
 * then BLE_SCAN_END_SIG. A length out of range gets `ok = false` and no scan.
 * The newest Bluetooth request wins, as wifi_scan_request() says of Wi-Fi: a
 * listen cut for a newer listen publishes nothing and the one end closes both;
 * cut for Bluetooth switched or an asked listen, its end says @c cut and lists
 * no device. Behind a Wi-Fi sweep it is answered @c busy; while an app rests
 * the radio, @c rest. Entries and ends carry the request's generation, as the
 * Wi-Fi listing's do.
 *
 * @param ms  How long to listen; 0 for KODE_BLE_SCAN_MS.
 * @param gen Out: this request's generation; NULL when the caller reads none.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full, and then
 *         nothing was asked and nothing answers.
 */
bool ble_scan_request(uint32_t ms, uint8_t *gen);

/**
 * @brief Ask for the listen ble_scan_request() runs, for an AO; the door
 *        kode_sys_ble_scan() opens.
 *
 * Posts and answers as wifi_scan_ask() (BLE_SCAN_ENTRY_SIG, then BLE_SCAN_RSP_SIG),
 * sharing its one slot. rc: KODE_OK; KODE_ERROR failed or link lost; KODE_DENIED
 * Bluetooth off; KODE_NO_RESOURCES radio busy (a Wi-Fi scan, the round, the row,
 * an install), ask again; KODE_CANCELLED a newer Bluetooth request took its
 * place. The autojoin round on a cold link with Wi-Fi on makes the first listen
 * nearly always busy.
 *
 * @param who The asking AO.
 * @param ms  How long to listen, KODE_BLE_SCAN_MIN_MS..KODE_BLE_SCAN_MAX_MS.
 * @return KODE_OK when posted; KODE_DENIED for a NULL or unstarted @p who,
 *         its scan still running, or @p ms out of range; KODE_NO_RESOURCES
 *         when the pool is dry or AO_Radio's queue is within
 *         KQP_RADIO_CMD_MARGIN, nothing posted.
 */
kode_status_t ble_scan_ask(QActive *who, uint32_t ms);

/**
 * @brief Listen for a blocked task; kode_block_ble_scan()'s request.
 *
 * As ble_scan_ask(), answered in @p wait: devices (kdrv_ble_dev_t) in @c wait->rows,
 * @c rc, @c got and @c rest set, @p gen in @c wait->ack, then @c wait->done. A dry pool or
 * full queue answers at once KODE_NO_RESOURCES; @p ms out of range, KODE_DENIED.
 * @p wait must outlive the answer.
 *
 * @param wait Where the answer goes; its @c done, @c rows and @c cap set.
 * @param gen  The task's tag for this request, never 0.
 * @param ms   As ble_scan_ask().
 */
void ble_scan_request_wait(ScanWaiter *wait, uint32_t gen, uint32_t ms);

/**
 * @brief The request that sets the scan response's name and maker data.
 *
 * Both together. AO_Radio keeps them for the boot (never stored) and hands them to
 * the radio whenever BLE is up; the advert never changes. A pair that does not fit
 * KDRV_BLE_ADV_MAX is refused there with a log line.
 *
 * @param name The name, shorter than KQP_BLE_NAME_MAX; NULL or "" for the
 *             board's serial.
 * @param data The maker data, company id (little-endian) first; NULL when
 *             @p len is 0.
 * @param len  Its bytes, 0 or 2 to KQP_BLE_DATA_MAX.
 * @return The event, for kode_sys_cmd_post(); NULL when the pool is dry or an
 *         argument does not fit the event.
 */
QEvt const *ble_rsp_evt(const char *name, const uint8_t *data, size_t len);

/**
 * @brief The request that sets, or sets and notifies, one value of the app's
 *        own service, or pushes a value on a queued characteristic or empties
 *        it: AO_Radio, its owner, hands the copy to the driver.
 *
 * A command carries no waiter and has no answer; a blocked task passes its
 * waiter and its tag, and AO_Radio writes the driver's status into it in the
 * step that receives it.
 *
 * @param chr  The characteristic's name, shorter than KQP_BLE_APP_NAME_MAX.
 * @param op   KQP_BLE_APP_OP_SET, _NOTIFY, _PUSH or _CLEAR.
 * @param data The bytes; NULL when @p len is 0.
 * @param len  Their count, 0 to KQP_BLE_APP_VALUE_MAX.
 * @param wait A blocked task's waiter; NULL for a command.
 * @param gen  The task's tag; 0 for a command.
 * @return The event, for kode_sys_cmd_post(); NULL when the pool is dry or an
 *         argument does not fit the event.
 */
QEvt const *ble_value_evt(const char *chr, uint8_t op, const void *data, size_t len,
                          BleValueWaiter *wait, uint32_t gen);

/**
 * @brief Whether Bluetooth is on in Settings: the `ble` flag, as AO_Radio
 *        last wrote it. Never waits; false before AO_Radio has started.
 * @return true when it is on.
 */
bool ble_enabled(void);

/**
 * @brief Switch the BLE service off, and remember that it is off.
 *
 * Takes the host down and disables the C5's controller and clears the
 * stored flag. The link itself stays up for the rest of the boot, for the
 * reason wifi_stop_request() gives. Answered with BLE_STATE_SIG.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool ble_stop_request(void);

/**
 * @brief How many console lines the event pool could not carry.
 *
 * Dropping is deliberate; `ps` reports the count so a lost terminator is not
 * mistaken for a board that stopped answering.
 */
uint32_t log_dropped(void);

/**
 * @brief Bytes the console's input side lost outright.
 *
 * Bytes that never became an event on the way in, past the reader's bounded
 * retry. On the way out, log_dropped() counts the lines AO_Log could not take
 * and khal_console_tx_dropped() the bytes the cable dropped while its host was
 * not reading. `ps` reports all three.
 *
 * @return How many bytes were lost since boot. Only ever grows.
 */
uint32_t console_rx_dropped(void);

/**
 * @brief Whether a producer of many records should wait before the next slice.
 *
 * Output is paced by the slowest attached port: BLE carries far less than the
 * cable, and a listing at full speed would lose its tail there. AO_Log owns the
 * ports, so it answers.
 *
 * @return true while the output is backed up; ask again shortly.
 */
bool console_congested(void);

/**
 * @brief Ask AO_Radio to publish BLE_STATE_SIG now. Always answered.
 *
 * A knock, as the BLE state change is: asks that pile up fold into one
 * BLE_STATE_SIG, and a queue too full for it owes the ask and posts it again
 * before the next event AO_Radio handles.
 */
void ble_state_request(void);

/**
 * @brief Ask AO_Radio to forget every bonded peer.
 *
 * Refused while a central is attached: its link would outlive its key. Use
 * ble_stop_request() to disconnect.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool ble_unpair_request(void);

/**
 * @brief Ask AO_Radio to show the board for five minutes, so a new device can
 *        pair.
 *
 * With bonds, the board is nameless, not discoverable and refuses new pairings;
 * this lifts that until the time runs out or a device pairs. Answered by
 * BLE_STATE_SIG (`pair_open`); refused, with a log line, while Bluetooth is off.
 * In an app a device pairs in that time only when the app serves the HID
 * service (kdrv_ble_hid_select()). Any task: the post leaves
 * KQP_RADIO_POST_MARGIN of AO_Radio's queue free.
 *
 * @return false when AO_Radio's queue had no room; nothing was asked.
 */
bool ble_pair_open_request(void);

/**
 * @brief Refuse the pairing whose code is currently on the glass.
 *
 * The peer is hung up on rather than left for the security manager's 30 s.
 * Answered by BLE_PAIR_SIG (DONE, REJECTED); nothing in flight, nothing published.
 * The refusal is said at once, so a peer that finishes typing the code
 * afterwards is not bonded. The hang-up is the radio worker's, after the job in
 * flight; with the link down it waits for the link, and it hangs up on nobody
 * once that link or its code is gone.
 * Compiled under CONFIG_KODEOS_BLE_PAIRING_PASSKEY (default on). kodeOS shows a
 * code, and so does an app that serves the HID service; any other app refuses
 * new pairings first.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full: the code stays up until the
 *         security manager gives up on the peer.
 */
bool ble_pair_reject_request(void);

/**
 * @brief Send an image to the coprocessor from @p src.
 *
 * Reported as every flash write: APP_FLASH_PROGRESS_SIG from 0 % once the medium
 * opens, then APP_FLASH_DONE_SIG or APP_FLASH_FAIL_SIG.
 *
 * @param src_kind  KFW_SRC_FS, KFW_SRC_SD or KFW_SRC_HTTP. The image is decoded
 *                  whole into PSRAM and verified before the C5's session opens.
 * @param src       File name, or URL.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full - nothing
 *         is coming, and the caller must not wait.
 */
bool c5_flash_request(uint8_t src_kind, const char *src);

/**
 * @brief Ask AO_Radio to install a coprocessor image arriving on the console.
 *
 * `install src="terminal" dst=c5`: AO_Log hands AO_Radio exactly @p size raw bytes,
 * which are CRC'd, decoded to PSRAM and fully verified (digest, header, chip id)
 * before the C5 is asked; the link is brought up then if off. Answered with
 * RECV_READY_SIG, RECV_ACK_SIG per chunk, then RECV_DONE_SIG (the C5 checked and
 * activated it) / RECV_FAIL_SIG / RECV_STALL_SIG, plus APP_FLASH_* progress.
 * The link stays down for the rest of the boot.
 *
 * @param size  Payload length in bytes.
 * @param crc32 What khal_crc32() over the whole payload must equal.
 * @param src   KODE_CONSOLE_SRC_*: the port the payload follows on.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full - nothing
 *         is coming, and the caller must not wait.
 */
bool c5_recv_request(uint32_t size, uint32_t crc32, uint8_t src);

/* ---- The unit's identity, held by the C5 --------------------------------- */

/**
 * @brief Ask the C5 to sign the cloud's challenge with the unit's key.
 *
 * The C5 signs only "kode-auth/v1\n" + nonce, so the key proves the unit and
 * nothing else. Always answered by one ID_SIGN_RSP_SIG: KODE_ST_OK with the DER
 * signature, KODE_ST_BAD_REQUEST bad nonce, KODE_ST_NOT_FOUND no key yet, or
 * KODE_ST_REFUSED (link down, busy, or no answer within 3 s).
 *
 * @param who   Where the answer goes.
 * @param nonce 1..KODE_ID_NONCE_MAX characters of [A-Za-z0-9._-].
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full - nothing
 *         is coming, and the caller must not wait.
 */
bool id_sign_request(QActive *who, const char *nonce);

/**
 * @brief Ask for one identity operation that is not a signature.
 *
 * Answered to @p who by ID_PART_SIG records - the certificate pair for
 * ID_OP_CERT, the CSR for ID_OP_CSR - then one ID_END_SIG, always.
 * ID_OP_CERT_PUT parts go in order from 1; each is answered by its own end,
 * and the last one's end says whether the C5 kept the pair (it refuses a
 * certificate for another key).
 *
 * @param who Where the answer goes.
 * @param op  IdOp.
 * @param n   ID_OP_CERT_PUT: this part, 1..of; 0 otherwise.
 * @param of  ID_OP_CERT_PUT: parts in all, 1..KODE_ID_PARTS_MAX; 0 otherwise.
 * @param der ID_OP_CERT_PUT: the part's DER; NULL otherwise.
 * @param len Bytes of der, 1..KODE_ID_PART_BYTES; 0 otherwise.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full - nothing
 *         is coming, and the caller must not wait.
 */
bool id_request(QActive *who, uint8_t op, uint8_t n, uint8_t of,
                const uint8_t *der, size_t len);

/**
 * @brief Forget the user's secrets: the C5's saved networks, then its BLE
 *        keys, then this chip's bond store. The unit's identity stays - it
 *        belongs to the board, not to the user.
 *
 * Answered to @p who by one C5_WIPE_RSP_SIG, always: C5_WIPE_DONE, or the
 * step that failed and why (KODE_ST_REFUSED for the link down, a step busy
 * or no answer within 3 s). A failed step stops the wipe there.
 *
 * @param who Where the answer goes.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full - nothing
 *         is coming, and the caller must not wait.
 */
bool c5_wipe_request(QActive *who);

/**
 * @brief Run the coprocessor's production row - `test component=c5`.
 *
 * Brings the link up if down (never resets it if up), snapshots, scans. Verdict:
 * TEST_RESULT_SIG "c5": an ESP32-C5 on the host's esp-hosted version and a Kode
 * slave build, SDIO at four lines and board clock, card supply on, strongest
 * network above KODE_C5_TEST_RSSI_MIN_DBM. Readings are logged; `wifi` and `ble`
 * flags untouched. Waits for a job; fails at once during an update or after `radio_down`.
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool c5_test_request(void);

/**
 * @brief The same row as the owner of a unit runs it.
 *
 * The link, the snapshot, a WiFi sweep that completes and the BLE
 * controller, with no floor on what either scan hears: what is in range
 * depends on where the unit is. Answers TEST_RESULT_SIG named "c5".
 *
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing answers.
 */
bool c5_test_request_user(void);

/**
 * @brief Read, write or dump one field of the coprocessor - the console's `c5`.
 *
 * @p field is a resolved kdrv_c5_field_t. Answered to @p who as RADIO_FIELD_RSP_SIG
 * (RadioFieldEvt) from the last bring-up's snapshot: no link crossed, answered in
 * every state, refusals included. A NULL @p who is not answered.
 *
 * @param who   Where the answer goes.
 * @param op    FIELD_OP_GET, _SET or _DUMP.
 * @param field The field.
 * @param value What a set writes.
 * @return true when the request was posted; false when the pool is dry or
 *         AO_Radio's queue is within KQP_RADIO_POST_MARGIN of full - nothing
 *         is coming, and the caller must not wait.
 */
bool c5_field_request(QActive *who, uint8_t op, uint16_t field, int32_t value);

/**
 * @brief Ask AO_Radio for the expansion header's +3.3V_EXT on or off.
 *
 * The enable is the C5's IO5 (pulled up by R72). The wish is kept for the boot,
 * off by default, and applied when the C5 can: link up, as a job after the one in
 * flight; no link, "on" resets the C5 for RADIO_EXP_PULSE_MS, "off" waits. kodeOS
 * never asks, so its link-up switches the rail off. No answer: the end is published
 * as EXP_POWER_SIG (ExpPowerDoneEvt); `c5` reads back `pwr_ext`.
 *
 * @param on true for the rail on, false for off.
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing was asked.
 */
bool exp_power_request(bool on);

/**
 * @brief Tell AO_Radio a station's pass begins or ends.
 *
 * AO_TestDot asks it from the first station verb to `test_dot_end`. While the
 * pass runs nothing joins a network by itself (the boot's round, the waits to
 * get back on one, a `wifi_auto`) and a network the board is on is left once,
 * at the worker's next free moment. The network stays remembered and no
 * setting is written; a network asked for by name is joined as always. At the
 * end the `wifi_join` rule is back: a board that would be looking for a
 * network starts its round. The radio check (`test_dot_radio`) is not
 * touched. No answer.
 *
 * @param on true when the pass begins, false when it ends.
 * @return true when the request was posted; false when AO_Radio's queue is
 *         within KQP_RADIO_POST_MARGIN of full, and then nothing was asked.
 */
bool radio_quiet_request(bool on);

/**
 * @brief The event exp_power_request() posts, for a caller that posts it itself.
 * @param on true for the rail on, false for off.
 * @return A static event; never NULL.
 */
QEvt const *exp_power_evt(bool on);

/**
 * @brief Ask AO_Radio for the radio check, in a few seconds.
 *
 * One run at a time; only what @p req asks, in order: the C5's card (fresh chip,
 * esp-hosted and MAC snapshot); the 2.4 and 5 GHz networks (KODE_RADIO_PROBE_TRIES
 * passes each, strongest kept) or, with @c discover, one sweep of every channel;
 * then the BLE name (KODE_RADIO_FIND_MS). A running sweep is cut (KODE_DENIED),
 * except the production row's. Bounded by KODE_RADIO_PROBE_MS between jobs.
 *
 * @param who The AO the answer goes to: one RADIO_PROBE_SIG with the readings and
 *            KODE_DENIED no link, KODE_NO_RESOURCES busy or updating, KODE_TIMEOUT,
 *            or a failed job's status.
 * @param req What to check.
 * @return true when the request was posted and will be answered; false when
 *         the pool is dry, AO_Radio's queue is within KQP_RADIO_CMD_MARGIN
 *         or an argument is NULL, nothing posted.
 */
bool radio_probe_request(QActive *who, const radio_probe_t *req);

/**
 * @brief Ask AO_Radio for the speaker amplifier on or off.
 *
 * The NS4150B's enable is the C5's IO4, raised by the C5 at its boot. On: a held
 * C5 (KODEOS_C5_HOLD) is let go, C5_RUNNING_SIG once booted; over the link IO4 is
 * driven high. Off: IO4 low now or at the next link-up. AO_Audio asks on before its
 * first sound. Published (C5_RUN_REQ_SIG, C5_AMP_OFF_SIG), never blocks, no answer.
 *
 * @param on true for the amplifier on.
 */
void radio_amp_request(bool on);

/**
 * @brief Subscribe @p who to the pairings: BLE_PAIR_SIG, a code to show, how
 *        each pairing ended, and a pairing refused with no code.
 *
 * Beside AO_Radio's start, so the call links AO_Radio (tools/check_starts.sh).
 *
 * @param who The listening Active Object.
 */
void ble_pair_subscribe(QActive const *who);

/**
 * @brief The kode_c5 release the C5 runs ("0.1.3"), as its image descriptor
 *        said when the link came up.
 *
 * Reads the snapshot kdrv_c5 keeps: no link is crossed and nothing blocks.
 * `info`'s `>|fw` record asks it. The version the link negotiates is
 * esp-hosted's, the `c5` verb's fw_* rows; this is the image's own, and a
 * descriptor that carries that same version is a kode_c5 from before its
 * own releases, so it gives none. Beside AO_Radio's start, so the call links
 * AO_Radio (tools/check_starts.sh).
 *
 * @param out Where the release goes, NUL-terminated.
 * @param len Room there; KDRV_C5_VERSION_MAX holds any release.
 * @return KODE_OK; KODE_DENIED with no link up now (the snapshot goes when
 *         the link drops or is taken down), for a slave that is not kode_c5
 *         or has no descriptor, for a version that is esp-hosted's, or when
 *         @p len cannot hold the whole release.
 */
kode_status_t radio_c5_release(char *out, size_t len);

/**
 * @brief Whether the C5's kode_c5 release is one this firmware works with.
 *
 * Reads the same snapshot as radio_c5_release(), and nothing blocks. The
 * release is compared with KDRV_C5_RELEASE_MIN; a kode_c5 from before its own
 * releases counts as KDRV_C5_RELEASE_UNSTAMPED. RadioStateEvt carries the same
 * answer while the link is up, and `info`'s `>|fw` record prints it. Beside
 * AO_Radio's start, so the call links AO_Radio (tools/check_starts.sh).
 *
 * @return KRADIO_C5_FIT_YES or KRADIO_C5_FIT_OLD while the link is up to a
 *         kode_c5; KRADIO_C5_FIT_UNKNOWN with no link up, for a slave that
 *         is not kode_c5, and for a version that is not a release.
 */
kradio_c5_fit_t radio_c5_fit(void);

/**
 * @brief Send AO_Radio one input report of the HID service, for its host.
 *
 * Claims the driver's ring and posts the report; never blocks. The HID
 * service is served only when asked (kdrv_ble_hid_select()). A report of
 * zeroes, which lets every key or button go, is never refused for want of
 * room: with none, the driver owes it to the host and sends it once the
 * reports of its kind ahead of it have gone.
 *
 * @param kind KDRV_BLE_HID_MOUSE or KDRV_BLE_HID_KEYBOARD.
 * @param data The report, as kdrv_ble_hid_mouse_pack() or kdrv_ble_hid_keys_pack() wrote it.
 * @param len  Its bytes.
 * @param tap  true to follow it with a report of zeroes: a key or a button
 *             pressed and let go, both queued or neither.
 * @return KODE_OK when queued for the link; KODE_DENIED when that kind is not
 *         served, no host is subscribed to it or the report is malformed;
 *         KODE_NO_RESOURCES when the ring, the pool or AO_Radio's queue is
 *         full: send it again.
 */
kode_status_t ble_hid_report_post(uint8_t kind, const uint8_t *data, size_t len, bool tap);

/**
 * @brief Subscribe @p who to the app's own Bluetooth service: BLE_APP_WRITE_SIG,
 *        a copy of each write a central makes, BLE_APP_LINK_SIG, each edge of
 *        the link, and BLE_APP_TAKEN_SIG, each value a read takes from a queue.
 *
 * Beside AO_Radio's start, so the call links AO_Radio (tools/check_starts.sh).
 * The service itself is the app's KODE_SYS_BLE_SERVICE() or KODE_BLE_SERVICE().
 *
 * @param who The listening Active Object.
 */
void ble_app_subscribe(QActive const *who);

/* ---- AO_Net: owner of the host's network services -----------------------
 * lwIP runs on the P4 and the C5 only carries frames, so these are not AO_Radio's:
 * a GET must not queue behind a 13 s WiFi scan (https://docs.kode.diy/sdk/kaos/net).
 * It owns the MQTT client and sequences one blocking job at a time on its worker,
 * answering every request, refusals included. Compiled under CONFIG_KODEOS_NET
 * (needs KODEOS_WIFI). An app that only fetches uses kode_sys.h's blocking helpers.
 */
extern QActive * const AO_Net;      /**< The network services AO. */
void Net_ctor(void);                /**< Construct it; kaos_net_start() calls it. */
/**
 * @brief Construct AO_Net and start it at KODE_PRIO_NET, on its own queue and
 *        stack, then register its settings.
 */
void kaos_net_start(void);
/** @brief Register its console verbs and its self-test rows; kaos_net_start() calls it. */
void kaos_net_register(void);

/**
 * @brief Ask for an ICMP ping of @p host.
 *
 * Answered on the bus: one NET_PING_ENTRY_SIG per echo, timeouts included, then
 * NET_PING_END_SIG, even with no network (ok false). While AO_Net's worker
 * runs another job the end comes alone with busy true: ask again.
 *
 * @param host  Name or dotted-quad literal.
 * @param count Echoes to send, one per second, capped at KODE_NET_PING_MAX.
 */
void net_ping_request(const char *host, uint8_t count);

/**
 * @brief Ask for an HTTP(S) GET of @p url.
 *
 * Answered with up to KODE_NET_HTTP_CHUNKS NET_HTTP_DATA_SIG events carrying
 * a *printable preview* of the body, then NET_HTTP_DONE_SIG with the status
 * and the real lengths. While AO_Net's worker runs another job the
 * terminator comes alone with busy true: ask again. Something that wants the
 * bytes themselves wants kode_sys_http_get(), which puts them in its
 * caller's buffer.
 */
void net_http_get_request(const char *url);

/**
 * @brief Ask for one UDP datagram. Answered with NET_UDP_DONE_SIG, busy true
 *        while AO_Net's worker runs another job: ask again.
 *
 * @param len Cut to KODE_NET_UDP_MAX, because the payload rides in an event
 *        and events are bounded. An app with more to send calls
 *        kode_sys_udp_send(), which lends its own buffer to AO_Net's worker
 *        and has no such ceiling.
 */
void net_udp_send_request(const char *host, uint16_t port,
                          const void *data, uint16_t len);

/*
 * ---- The asks: kode_sys's requests, answered to the asking AO ----
 * The audio asks' contract, with AO_Net as the owner: the answer is posted to
 * @p who exactly once, one ask of each kind per asker, and the same three
 * returns. I/O runs on AO_Net's worker; a lent buffer is the asker's again at the
 * answer. No address: KODE_IO_ERROR; worker busy: KODE_DENIED. kode_sys checks
 * the arguments.
 */

/**
 * @brief Resolve @p host; answered with NET_LOOKUP_RSP_SIG.
 * @param who  The asking AO.
 * @param host Name or dotted quad, shorter than KODE_NET_HOST_MAX; copied.
 * @return As the asks above.
 */
kode_status_t net_lookup_ask(QActive *who, const char *host);

/**
 * @brief Ping @p host; answered with NET_PING_RSP_SIG.
 * @param who   The asking AO.
 * @param host  As net_lookup_ask().
 * @param count Echoes, 1..KODE_NET_PING_MAX.
 * @return As the asks above.
 */
kode_status_t net_ping_ask(QActive *who, const char *host, uint8_t count);

/**
 * @brief GET @p url, or POST @p body to it; answered with NET_HTTP_RSP_SIG.
 * @param who   The asking AO.
 * @param post  POST @p body; false GETs and ignores it.
 * @param url   Shorter than KODE_NET_URL_MAX; copied.
 * @param body  A POST's body, lent; NULL only when @p len is 0.
 * @param len   Its bytes.
 * @param ctype A POST's Content-Type, shorter than KODE_NET_CTYPE_MAX, copied; NULL for none.
 * @param headers Headers of the asker's own, a list in kdrv_net_header_t's
 *              layout ended by a NULL name, lent until the answer; NULL for
 *              none. AO_Net copies the list when the job starts, not the
 *              strings, and its driver refuses a list kdrv_net_headers_ok()
 *              refuses, with KODE_ERROR in the answer.
 * @param buf   Where the answer's body goes, lent; NULL keeps none.
 * @param cap   Its room.
 * @return As the asks above.
 */
kode_status_t net_http_ask(QActive *who, bool post, const char *url, const void *body,
                           uint32_t len, const char *ctype,
                           const void *headers, void *buf, uint32_t cap);

/**
 * @brief GET the @p cap bytes of @p url from @p offset on; answered with
 *        NET_HTTP_RSP_SIG, as a GET, and through the same door: one at a time.
 *
 * The answer's status is 206 for a range the server served and 200 when it
 * ignored the range and sent the body from its first byte, of which only
 * @p cap bytes are read; @c range_total is the length of the whole resource
 * when the server says it.
 *
 * @param who    The asking AO.
 * @param url    Shorter than KODE_NET_URL_MAX; copied.
 * @param offset The first byte wanted.
 * @param headers As net_http_ask(); a Range among them is refused.
 * @param buf    Where the bytes go, lent.
 * @param cap    Its room, above 0.
 * @return As the asks above.
 */
kode_status_t net_http_range_ask(QActive *who, const char *url, uint64_t offset,
                                 const void *headers, void *buf, uint32_t cap);

/**
 * @brief Send one datagram; answered with NET_UDP_RSP_SIG.
 * @param who  The asking AO.
 * @param host As net_lookup_ask().
 * @param port The port.
 * @param data Lent.
 * @param len  Its bytes.
 * @return As the asks above.
 */
kode_status_t net_udp_ask(QActive *who, const char *host, uint16_t port, const void *data,
                          uint16_t len);

/** @brief Ask AO_Net to publish NET_INFO_SIG now. Always answered. */
void net_info_request(void);

/** @brief Ask AO_Net to run its self-test. Answered with TEST_RESULT_SIG. */
void net_test_request(void);

/**
 * @brief Ask AO_Net to leave the Kode channel before a restart.
 *
 * AO_Boot's request. A mirror over HTTP ends. With the channel live AO_Net
 * publishes the replies that wait, says "offline" and stops the client cleanly
 * (no last will); then, the mirror's request closed too, one BOOT_NET_LEFT_SIG
 * to AO_Boot. No new session or mirror starts for the rest of the boot. A second
 * request while one is owed is dropped. Compiled under CONFIG_KODEOS_NET; guard
 * the call the same way.
 */
void net_leave_request(void);

/**
 * @brief Tell AO_Net a station's pass begins or ends.
 *
 * AO_TestDot asks it beside radio_quiet_request(). While the pass runs, with
 * an address or without, a request that would start network work (an app's
 * lookup, HTTP or UDP ask, a ping, a transfer, MQTT's start, a screenshot's
 * upload) is answered refused, as the board's rest refuses it, and the Kode
 * channel does not start; what runs already goes on. At the end the channel
 * starts if it waited for it. No answer.
 *
 * @param on true when the pass begins, false when it ends.
 * @return true when the request was posted; false when AO_Net's queue is
 *         within KQP_NET_CMD_MARGIN of full, and then nothing was asked.
 */
bool net_quiet_request(bool on);

/**
 * @brief Tell AO_Net when the scheduler's `mqtt` entry next falls due.
 *
 * The dark wake that lets held messages in while the board sleeps. AO_Net keeps
 * one time, gives AO_LowPower the earlier of it and the channel's deadline, and
 * holds the wake KODE_NET_CHECK_DWELL_MS (an ASLEEP round meanwhile is "check
 * dwell"). Nothing to listen to: passed at once. Each check is told to AO_Scheduler
 * (sched_check_done()). CONFIG_KODEOS_NET only; acts only with CONFIG_KODE_LOWPOWER.
 *
 * @param due_wall_s Unix seconds (UTC) of the minute the check falls due; -1
 *                   for none (the entry is off, or the clock is not set).
 *                   Posts NET_CHECK_AT_SIG.
 * @return true when the note is on its way; false when no event was left or
 *         AO_Net's queue would not take it.
 */
bool net_check_at(int64_t due_wall_s);

/* ---- MQTT: AO_Net owns the client; the doors post with KQP_NET_CMD_MARGIN and answer false when full ---- */

/**
 * @brief Ask AO_Net to connect to @p uri (mqtt:// or mqtts://).
 *
 * @param uri  The broker.
 * @param user NULL or "" for an anonymous broker.
 * @param pass NULL or "" likewise.
 * @return true when the request was queued.
 */
bool mqtt_up_request(const char *uri, const char *user, const char *pass);

/**
 * @brief The event mqtt_up_request() posts, built for a caller that posts it itself.
 * @param uri  The broker.
 * @param user NULL or "" for an anonymous broker.
 * @param pass NULL or "" likewise.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *mqtt_up_evt(const char *uri, const char *user, const char *pass);

/**
 * @brief Ask AO_Net to stop the client. Answered with MQTT_STATE_SIG.
 *
 * @return true when the request was queued.
 */
bool mqtt_down_request(void);

/**
 * @brief The event mqtt_down_request() posts, for a caller that posts it itself.
 * @return A static event; never NULL.
 */
QEvt const *mqtt_down_evt(void);

/**
 * @brief Publish @p data to @p topic.
 *
 * Fire-and-forget, like appmgr_flash_request(): queued in the client's
 * outbox and reported in '!' lines. A payload longer than
 * KODE_MQTT_PAYLOAD_MAX is cut to it. AO_Net answers with MQTT_STATE_SIG:
 * no error when the client took it, KDRV_MQTT_ERR_REFUSED when no client is
 * up, KDRV_MQTT_ERR_NO_NET with no address, KDRV_MQTT_ERR_BUSY while the Kode
 * channel holds the client. mqtt_sub_request() and mqtt_unsub_request() are
 * answered the same way.
 *
 * @param topic The topic.
 * @param data  The payload.
 * @param len   Its length in bytes.
 * @return true when the request was queued.
 */
bool mqtt_pub_request(const char *topic, const void *data, uint16_t len);

/**
 * @brief The event mqtt_pub_request() posts, built for a caller that posts it itself.
 * @param topic The topic.
 * @param data  The payload.
 * @param len   Its length; cut to KODE_MQTT_PAYLOAD_MAX.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *mqtt_pub_evt(const char *topic, const void *data, uint16_t len);

/**
 * @brief Subscribe to @p topic at QoS 0.
 *
 * Messages arrive as MQTT_MSG_SIG on the bus, so receiving them means being
 * an Active Object. They are bounded and say when they were cut.
 *
 * AO_Net keeps the topic and subscribes it again whenever the client
 * reconnects without its session, up to KODE_MQTT_SUBS_MAX topics at once;
 * one past them is answered KDRV_MQTT_ERR_REFUSED. The list empties when the
 * client stops.
 *
 * @param topic The topic.
 * @return true when the request was queued.
 */
bool mqtt_sub_request(const char *topic);

/**
 * @brief The event mqtt_sub_request() posts, built for a caller that posts it itself.
 * @param topic The topic filter.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *mqtt_sub_evt(const char *topic);

/**
 * @brief Stop receiving @p topic; AO_Net stops keeping it for a reconnect.
 *
 * @param topic The topic.
 * @return true when the request was queued.
 */
bool mqtt_unsub_request(const char *topic);

/**
 * @brief The event mqtt_unsub_request() posts, built for a caller that posts it itself.
 * @param topic The topic filter.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *mqtt_unsub_evt(const char *topic);

/**
 * @brief How many MQTT_STATE_SIG answers AO_Net has published since boot.
 *
 * @param err Out: the last answer's kdrv_mqtt_err_t; NULL to skip.
 * @return The count; a change means a new answer. Any task.
 */
uint32_t mqtt_answers(uint8_t *err);

/** @brief Whether the Kode channel holds the MQTT client. Any task. */
bool mqtt_channel_holds(void);

/** @brief Whether AO_Net has an address to work with: it has taken in the join AO_Radio published. Any task. */
bool net_online(void);

/** @brief Ask AO_Net to publish MQTT_STATE_SIG now. Always answered. */
void mqtt_state_request(void);

/* ---- The Kode channel, run by AO_Net --------------------------------------
 * With Wi-Fi and a certificate on the C5, AO_Net joins the Kode channel by itself
 * and stays joined, unless the `chan` setting is off. This is a window onto it
 * (CONFIG_KODEOS_CHANNEL, which needs MQTT and the console).
 */

/** @brief Where the Kode channel stands (ChannelStateEvt.state). */
typedef enum {
    CHAN_OFF = 0,       /**< Not part of this firmware, or `chan` is off.   */
    CHAN_NO_NET,        /**< No address: Wi-Fi is off or not joined.        */
    CHAN_NO_IDENTITY,   /**< The C5 holds no certificate. No try until a new address or `chan=on`. */
    CHAN_JOINING,       /**< Challenge, signature, connect, broker.         */
    CHAN_UP,            /**< Connected: commands may arrive.                */
    CHAN_WAITING,       /**< A try failed; the next one is on a timer, or at `chan=on`. */
    CHAN_REFUSED        /**< The api refused the certificate. No try until a new address or `chan=on`. */
} chan_state_t;

/** @brief What the broker did with the channel's session (ChannelStateEvt.session). */
/* cppcheck-suppress misra-c2012-2.4 ; the type names the values of a uint8_t event field, which keeps ChannelStateEvt small */
typedef enum {
    CHAN_SESSION_NONE = 0,  /**< Not up: no connect to speak of.            */
    CHAN_SESSION_NEW,       /**< The broker held nothing for this Kode.     */
    CHAN_SESSION_RESUMED    /**< The broker resumed the session it kept.    */
/* cppcheck-suppress misra-c2012-2.3 ; the type names the values of a uint8_t event field, which keeps ChannelStateEvt small */
} chan_session_t;

/**
 * @brief Ask AO_Net to publish CHANNEL_STATE_SIG now, with CHAN_OFF in a
 *        firmware built without the channel. Always answered.
 *
 * Posted with KQP_NET_CMD_MARGIN, as AO_Net's other doors are. A queue too
 * full for it owes the ask, and AO_Net answers it before the next event it
 * handles; asks owed together are answered once.
 *
 * @return true when the ask was posted; false when it is owed.
 */
bool channel_state_request(void);

/**
 * @brief The console has answered the line AO_Net gave it from the Kode
 *        channel's cmd/in (`>ok` or `>err`): the next one may go. Posts
 *        NET_LINE_DONE_SIG.
 *
 * AO_Console calls it once per NET line at its terminator, with the line's
 * ConsoleLineEvt::seq. A sequence that is not the line out runs nothing, so a verb
 * ending after KODE_CHAN_LINE_BOUND_MS cannot end its successor. A failed post is
 * logged. Safe from any task. CONFIG_KODEOS_CHANNEL only; guard the call the same way.
 *
 * @param seq The sequence of the line that ended.
 */
void net_line_done(uint8_t seq);

/**
 * @brief The console was busy when AO_Net's channel line arrived: it was not
 *        taken, and AO_Net offers it again shortly. Posts NET_LINE_BUSY_SIG.
 *
 * AO_Console calls it instead of refusing a NET line as busy. Safe from any task.
 * CONFIG_KODEOS_CHANNEL only; guard the call the same way.
 */
void net_line_busy(void);

/* ---- Screen uploads, over the Kode channel's session ---------------------
 * The connect answer names an HTTPS prefix, `shots`; an order names a token.
 * AO_Net PUTs the glass as JPEG to `shots` + token with the channel's JWT
 * (CONFIG_KODEOS_SHOT_HTTP). KSHOT_TOKEN_MAX and KSHOT_ID_MAX are in kqp_config.h.
 */
#define KSHOT_QUALITY       80U   /**< JPEG quality of every upload.           */

/** @brief How an upload ended (NetShotRspEvt.result). */
typedef enum {
    KSHOT_R_OK = 0,      /**< The server took the capture (201).            */
    KSHOT_R_REFUSED,     /**< Any other answer, `http` says which; no
                          *   redirect is followed.                          */
    KSHOT_R_NO_ANSWER,   /**< No answer: TLS, socket or timeout.            */
    KSHOT_R_BUSY,        /**< The codec or the network worker was taken, or
                          *   an upload is already under way.                */
    KSHOT_R_SIZE,        /**< The glass encodes past KSHOT_JPEG_CAP.        */
    KSHOT_R_CHANNEL      /**< Channel down, no `shots` link, or link and
                          *   token too long for one URL.                    */
} kshot_result_t;

/** @brief Which upload runs now (ChannelStateEvt.shot). */
/* cppcheck-suppress misra-c2012-2.4 ; the type names the values of a uint8_t event field, which keeps ChannelStateEvt small */
typedef enum {
    KSHOT_IDLE = 0,      /**< None.                                          */
    KSHOT_ONE            /**< A capture, until it is answered.               */
/* cppcheck-suppress misra-c2012-2.3 ; the type names the values of a uint8_t event field, which keeps ChannelStateEvt small */
} kshot_mode_t;

/**
 * @brief Whether @p token may name an upload.
 *
 * 1 to KSHOT_TOKEN_MAX characters of `[A-Za-z0-9_-]`: nothing that could
 * leave the link's last path segment or start a query.
 *
 * @param token The token; NULL is refused.
 * @return true when the token is acceptable.
 */
bool kshot_token_valid(const char *token);

/**
 * @brief Ask AO_Net to upload the glass to the Kode channel's `shots` link.
 *
 * Answered with one NET_SHOT_RSP_SIG (NetShotRspEvt) to @p who. The token is
 * copied and never logged. A full pool drops the request with an error line.
 *
 * @param who   The AO the answer goes to.
 * @param token The upload token (kshot_token_valid()).
 */
void net_shot_request(QActive *who, const char *token);

#if CONFIG_KODEOS_DUMP_HTTP
/* ---- Fault reports, over the Kode channel's session ----------------------
 * The connect answer may name an HTTPS prefix, `dumps`. AO_Net PUTs the core
 * dump of a kodeOS fault to `dumps` + kdump_name() with the channel's JWT and
 * erases it once the service has stored it (CONFIG_KODEOS_DUMP_HTTP).
 */
#define KDUMP_CRC_HEX   8U   /**< Hex digits of the image's CRC32 in a dump's name. */

/** @brief Characters of a dump's name, without its terminator: the SHA, a
 *         dash, the CRC. */
#define KDUMP_NAME_MAX  (KDRV_COREDUMP_SHA_HEX + 1U + KDUMP_CRC_HEX)

/** @brief How a fault report ended (NetDumpRspEvt.result). */
typedef enum {
    KDUMP_R_OK = 0,      /**< The service took it (201); the dump is erased. */
    KDUMP_R_REFUSED,     /**< Any other answer; `http` says which. The dump
                          *   stays.                                         */
    KDUMP_R_NO_ANSWER,   /**< TLS, socket or timeout. The dump stays.        */
    KDUMP_R_BUSY,        /**< The worker or another upload holds the network,
                          *   or there is no memory for the dump.            */
    KDUMP_R_CHANNEL,     /**< The channel is down or names no `dumps` link.  */
    KDUMP_R_NONE         /**< No dump of a kodeOS image is in flash, or it
                          *   cannot be read.                                */
} kdump_result_t;

/**
 * @brief The name a core dump is uploaded under: `<sha>-<crc>`.
 *
 * @param out Receives the name and a terminator.
 * @param cap Bytes @p out holds; KDUMP_NAME_MAX + 1 fits any dump.
 * @param sha The image's SHA prefix: 1 to KDRV_COREDUMP_SHA_HEX characters of
 *            `[0-9a-f]`.
 * @param crc The dump's CRC32, written as eight lowercase hex digits.
 * @return true when @p out holds the name; false for a NULL or empty @p sha,
 *         a byte outside `[0-9a-f]`, or too little room.
 */
bool kdump_name(char *out, size_t cap, const char *sha, uint32_t crc);

/**
 * @brief Ask AO_Net to send the core dump of a kodeOS fault to the Kode
 *        channel's `dumps` link.
 *
 * A 201 erases the dump, also one that comes after AO_Net's guard answered;
 * anything else leaves it in flash. Never asserts, neither the request nor
 * its answer.
 *
 * @param who The AO the answer goes to.
 * @return true when the request is in AO_Net's queue: one NET_DUMP_RSP_SIG
 *         (NetDumpRspEvt) normally comes to @p who. An answer that finds no
 *         event block or no slot in @p who's queue is lost with a WARN, so
 *         the asker keeps a guard of its own on the wait. false when nothing
 *         was asked and no answer will come: @p who is NULL, the event pool
 *         has no block, or AO_Net's queue is within KQP_NET_CMD_MARGIN of
 *         full.
 */
bool net_dump_request(QActive *who);
#endif /* CONFIG_KODEOS_DUMP_HTTP */

/* ---- The mirror, over the Kode channel's session -------------------------
 * The connect answer may name an HTTPS prefix, `mirror`; an order names a
 * token. AO_Net streams the glass as JPEG parts to `mirror` + token
 * (CONFIG_KODEOS_MIRROR_HTTP).
 */
#define KMIRROR_HTTP_SECS_MAX      3600U /**< The longest a stream is ordered for, in seconds. */
#define KMIRROR_HTTP_SECS_DEFAULT  300U  /**< How long one runs when the order says nothing.   */
#define KMIRROR_HTTP_FPS_MAX       15U   /**< The most frames a second asked of AO_Display.    */
#define KMIRROR_HTTP_IDLE_MS       2000U /**< With no part sent for this long, the next frame
                                          *   is sent whether the glass changed or not.        */
#define KMIRROR_HTTP_SCALE_DEFAULT 1U    /**< The scale when the order says nothing.           */

/** @brief Why a mirror over HTTP ended. */
typedef enum {
    KMIRROR_W_NONE = 0,   /**< It did not end.                              */
    KMIRROR_W_STOPPED,    /**< `mirror_stop`.                               */
    KMIRROR_W_TIME,       /**< The time it was ordered for ran out.         */
    KMIRROR_W_EXPIRED,    /**< The service ended the stream.                */
    KMIRROR_W_REFUSED,    /**< The service refused the order.               */
    KMIRROR_W_NETWORK,    /**< The connection or a write failed.            */
    KMIRROR_W_CHANNEL,    /**< The channel left.                            */
    KMIRROR_W_REPLACED,   /**< Another mirror was started.                  */
    KMIRROR_W_DISPLAY,    /**< AO_Display gave no frame.                    */
    KMIRROR_W_RESTING     /**< The board went to rest.                      */
} kmirror_why_t;

/**
 * @brief The word the console and the log say for a reason.
 *
 * @param why A kmirror_why_t.
 * @return The word; `-` for KMIRROR_W_NONE and for a value that is none.
 */
const char *kmirror_why_word(uint8_t why);

/** @brief Whether AO_Net took an order (NetMirrorRspEvt.result). */
/* cppcheck-suppress misra-c2012-2.4 ; the type names the values of a uint8_t event field, which keeps its event small */
typedef enum {
    KMIRROR_R_OK = 0,     /**< Taken: the stream opens.                     */
    KMIRROR_R_CHANNEL,    /**< The channel is down or names no `mirror` link. */
    KMIRROR_R_BUSY        /**< What the stream needs is taken.              */
/* cppcheck-suppress misra-c2012-2.3 ; the type names the values of a uint8_t event field, which keeps its event small */
} kmirror_result_t;

/** @brief What the mirror over HTTP is doing (NetMirrorInfoEvt.state). */
/* cppcheck-suppress misra-c2012-2.4 ; the type names the values of a uint8_t event field, which keeps its event small */
typedef enum {
    KMIRROR_S_IDLE = 0,   /**< Nothing.                                     */
    KMIRROR_S_OPENING,    /**< Its connection is being opened.              */
    KMIRROR_S_RUNNING     /**< Frames leave.                                */
/* cppcheck-suppress misra-c2012-2.3 ; the type names the values of a uint8_t event field, which keeps its event small */
} kmirror_state_t;

/**
 * @brief Ask AO_Net to stream the glass to the Kode channel's `mirror` link.
 *
 * Answered with one NET_MIRROR_RSP_SIG (NetMirrorRspEvt) to @p who. The token is
 * copied and never logged. Never asserts.
 *
 * @param who     The AO the answer goes to.
 * @param token   The stream's token (kshot_token_valid()).
 * @param scale   1 for the whole glass, 2 to halve both axes.
 * @param quality 1 to KMIRROR_QUALITY_MAX.
 * @param secs    How long it runs: 1 to KMIRROR_HTTP_SECS_MAX.
 * @return true when the request is in AO_Net's queue. false when no answer
 *         will come: the event pool has no block, or AO_Net's queue is within
 *         KQP_NET_CMD_MARGIN of full.
 */
bool net_mirror_request(QActive *who, const char *token, uint8_t scale,
                        uint8_t quality, uint16_t secs);

/**
 * @brief Ask AO_Net to end the stream. Answers nobody, never asserts.
 *
 * With no stream it changes nothing, the last stream's reason included.
 *
 * @param why A kmirror_why_t: why the stream ended, as NetMirrorInfoEvt tells it.
 * @return true when the request is in AO_Net's queue. false, and a stream goes
 *         on, when the event pool has no block or AO_Net's queue is within
 *         KQP_NET_CMD_MARGIN of full.
 */
bool net_mirror_stop(uint8_t why);

/**
 * @brief Ask AO_Net what the stream is doing, or how the last one ended.
 *
 * Answered with one NET_MIRROR_INFO_SIG (NetMirrorInfoEvt) to @p who. Never asserts.
 *
 * @param who The AO the answer goes to.
 * @return true when the request is in AO_Net's queue. false when no answer
 *         will come: the event pool has no block, or AO_Net's queue is within
 *         KQP_NET_CMD_MARGIN of full.
 */
bool net_mirror_info_request(QActive *who);

/* ---- AO_Storage: owner of the microSD and the internal FAT --------------
 * The only code in kodeOS that opens a file. Listing is published on the bus
 * (STORAGE_ENTRY_SIG then STORAGE_LIST_END_SIG) so each subscriber ends up
 * with its own copy; reading is a loan of one of this AO's own buffers.
 */
extern QActive * const AO_Storage;  /**< The media owner AO. */
void Storage_ctor(void);            /**< Construct it; kaos_storage_start() calls it. */
/**
 * @brief Construct AO_Storage and start it at KODE_PRIO_STORAGE, on its own queue
 *        and stack.
 */
void kaos_storage_start(void);
/** @brief Register its self-test rows; kaos_storage_start() calls it. */
void kaos_storage_register(void);

/** @brief What to ask a medium to do (STORAGE_CMD_SIG). */
typedef enum {
    STORAGE_OP_MOUNT = 0,
    STORAGE_OP_UNMOUNT,
    STORAGE_OP_INFO,
    STORAGE_OP_LIST,       /**< Publish this medium's entries.               */
    STORAGE_OP_SELFTEST,   /**< Answers with TEST_RESULT_SIG: one scratch file
                            *   internally; on the card the production row,
                            *   which judges the slot and leaves the card.   */
    STORAGE_OP_VERIFY,     /**< The card: real capacity, full-size filesystem.
                            *   DESTRUCTIVE: writes the far end, then formats.
                            *   Answers with TEST_RESULT_SIG `sd_verify`.     */
} storage_op_t;

/**
 * @brief What to do to a path (STORAGE_PATH_REQ_SIG).
 *
 * Separate from storage_op_t, which is about a whole volume.
 */
typedef enum {
    STORAGE_PATH_STAT = 0,  /**< Answers with StoragePathRspEvt.            */
    STORAGE_PATH_LIST,      /**< Answers as entries then STORAGE_LIST_END.  */
    STORAGE_PATH_CAT,       /**< Answers as StorageLineEvt records then its
                             *   own terminator. Only via storage_cat_request()
                             *   (it carries a `max`).                       */
    STORAGE_PATH_MKDIR,     /**< Make one directory; the parent must exist
                             *   (no `-p`). Answers with StoragePathRspEvt.  */
    STORAGE_PATH_UNLINK,    /**< Delete a file. Files only: kdrv_storage_unlink()
                             *   refuses a directory, which remove() may not. */
    STORAGE_PATH_RMDIR,     /**< Remove an empty directory; no recursive form.
                             *   Answers with StoragePathRspEvt.             */
    STORAGE_PATH_WRITE,     /**< Not a request op: `write` travels as
                             *   StorageTextEvt. Names the `op` of its
                             *   StoragePathRspEvt answer.                   */
    STORAGE_PATH_WRITE_LINE, /**< As STORAGE_PATH_WRITE, for `line=<n>`: its
                             *   own failures (line past the end, file over
                             *   32 KB) must be told apart by path_answer(). */
    STORAGE_PATH_DELETE,    /**< UNLINK or RMDIR, whichever the path is, in
                             *   one step: storage_delete_ask()'s. Answered
                             *   with StoragePathRspEvt's shape.             */
    STORAGE_PATH_SPACE,     /**< How big the volume at the path is and how much
                             *   of it is free; the path is the volume's root.
                             *   Answered to storage_space_ask() and to a
                             *   blocked task's waiter only: a request that
                             *   names neither is refused with
                             *   StoragePathRspEvt's KODE_DENIED.            */
    STORAGE_PATH_APPFILES,  /**< Make an app's files folder where a new one
                             *   goes, or keep the one that is there; the path
                             *   is the project's name. Answered to a blocked
                             *   task's waiter only, with the medium:
                             *   storage_appfiles_make_wait().               */
} storage_path_op_t;

/** @brief Ask AO_Storage to do @p op to @p medium. */
void storage_request(kdrv_medium_t medium, storage_op_t op);

/**
 * @brief What to do to a pair of paths (STORAGE_PAIR_REQ_SIG).
 *
 * Answered like the path ops, with StoragePathRspEvt, but it takes two paths,
 * hence its own event (StoragePairEvt) and enum.
 */
typedef enum {
    STORAGE_PAIR_MOVE = 0,  /**< Rename @p src to @p dst. Same volume only:
                             *   a crossing is KODE_DENIED, untouched; use COPY. */
    STORAGE_PAIR_COPY,      /**< Copy @p src to @p dst across either volume, one
                             *   32 KB chunk per step paced by a QTimeEvt, so
                             *   lower AOs keep running. Answered once at the
                             *   end; a failed copy leaves no destination.   */
    STORAGE_PAIR_REPLACE,   /**< Put @p src on @p dst, which may be taken: the
                             *   file there goes to `<dst>.bak` first, is put
                             *   back if a step fails and is unlinked when the
                             *   copy is in place, all in one step with one
                             *   answer. Same volume only. @p src stays where it
                             *   was when the replacement fails. A `<dst>.bak`
                             *   already there is removed. A reset between the
                             *   steps leaves the file that was there as
                             *   `<dst>.bak` and @p src where it was, never a
                             *   cut file on @p dst. On the card it is warned
                             *   about only while the card has not proved it
                             *   takes a write, whoever asks.                   */
} storage_pair_op_t;

/**
 * @brief Ask AO_Storage about one path: STAT, LIST, MKDIR, UNLINK or RMDIR it.
 *
 * Every request is answered, refusals included: the console closes on it.
 * UNLINK and RMDIR, and the delete that tries either, wait for the transfer
 * AO_Storage has in flight to end, KODE_STORAGE_TURN_MS at most, and are refused
 * with KODE_DENIED after it; one request waits at a time, and a second is refused
 * at once.
 *
 * @param who  Where the response is posted. NULL is served and not answered.
 * @param op   storage_path_op_t, any but STORAGE_PATH_CAT (storage_cat_request()).
 * @param path Absolute, normalised, virtual. Copied into the event.
 */
void storage_path_request(QActive *who, uint8_t op, const char *path);

/**
 * @brief Ask AO_Storage to move or copy @p src to @p dst, or to replace @p dst by it.
 *
 * Answered once with StoragePathRspEvt; `rc` says how it went. On KODE_ERROR,
 * `exists` true means the source was checked afterwards and is missing.
 * MOVE waits for a transfer in flight like storage_path_request()'s deletes.
 * MOVE: KODE_DENIED malformed, no volume, two volumes, or a transfer that outlasted
 * the wait; KODE_ERROR no mount or rename failed. REPLACE waits for a transfer in
 * flight as MOVE does and is refused as it is, and with KODE_DENIED when a folder
 * is on @p dst; KODE_ERROR when a step failed, the file on @p dst then as it was
 * unless it would not go back, which the log says with both names. COPY: KODE_DENIED malformed, no volume, same file, or a transfer in
 * flight; KODE_ERROR otherwise. COPY answers at its end: size deadlines for it.
 *
 * @param who Where the response is posted. NULL is served and not answered for
 *            MOVE and REPLACE; refused for COPY, whose only sign of life is @p who.
 * @param op  storage_pair_op_t: STORAGE_PAIR_MOVE, _COPY or _REPLACE. The answer's
 *            `op` is the same.
 * @param src Absolute, normalised, virtual. Copied into the event.
 * @param dst Absolute, normalised, virtual. Copied into the event.
 */
void storage_pair_request(QActive *who, uint8_t op, const char *src,
                          const char *dst);

/**
 * @brief Ask AO_Storage to put @p text in @p path, or to replace one line
 *        of it.
 *
 * @p line 0: whole-file write, truncating unless @p append; answered with
 * StoragePathRspEvt tagged STORAGE_PATH_WRITE. @p line n: replaces line n (1-based)
 * via a temporary renamed over the original, so a failure leaves it untouched; the
 * file must fit a 32 KB buffer (else KODE_NO_RESOURCES); tagged
 * STORAGE_PATH_WRITE_LINE so path_answer() can tell the failures apart. Either waits
 * for a transfer in flight like storage_path_request()'s deletes.
 *
 * @param who    Where the response is posted. NULL is served and not
 *               answered.
 * @param path   Absolute, normalised, virtual. Copied into the event.
 * @param text   The bytes to write, already unescaped. Copied, cut to
 *               KODE_FS_TEXT_MAX-1 bytes if longer (not a refusal).
 * @param append Keep what is there and add after it. Otherwise truncate.
 *               Ignored when @p line is nonzero.
 * @param line   0 replaces the whole file; n replaces line n of it.
 */
void storage_text_request(QActive *who, const char *path, const char *text,
                          bool append, uint16_t line);

/**
 * @brief Ask AO_Storage to `cat` one path.
 *
 * console_fs_cat_begin() calls it after its STAT said @p path is a file, so a
 * refusal means that changed, or another transfer is in flight (KODE_DENIED).
 *
 * @param who  Where STORAGE_LINE_SIG lands, records and terminator alike.
 *             NULL is served and not answered.
 * @param path Absolute, normalised, virtual. Copied into the event.
 * @param max  Ceiling on bytes read; the console bounds it to KODE_FS_CAT_MAX_CEIL
 *             and this clips again only to its own buffer.
 */
void storage_cat_request(QActive *who, const char *path, uint32_t max);

/* ---- The same four requests, asked by a task instead of an Active Object ---
 * For the `kode_sys_file_*()` facade, which runs on an app's task with no queue:
 * the answer goes into a StorageWaiter (kqp_signals.h) and its semaphore is
 * signalled. Each is answered exactly once, refusals included; a dry pool writes
 * KODE_NO_RESOURCES straight into the waiter. @p wait must outlive the request:
 * it may still be queued after a caller's deadline, so not a stack frame.
 */

/**
 * @brief storage_path_request(), answered into @p wait.
 *
 * LIST is answered into @p wait->rows and published nowhere.
 *
 * @param wait Where the answer goes, and the semaphore to signal. Not NULL.
 * @param gen  This request's tag, echoed into @p wait->ack just before the
 *             signal, to tell its own answer from an abandoned one.
 * @param op   storage_path_op_t, any member but STORAGE_PATH_CAT.
 * @param path Absolute, normalised, virtual. Copied into the event.
 */
void storage_path_request_wait(StorageWaiter *wait, uint32_t gen, uint8_t op,
                               const char *path);

/**
 * @brief Make @p project's files folder, `/.kode/appsfiles/<project>/`, where
 *        a new one goes, answered into @p wait; a folder that is there is kept.
 *
 * A card put in since the last listing is mounted first. A folder that is
 * there keeps its medium, the internal partition before the card as the
 * reader chooses. A new one goes where appfiles_plan_request() sends a new
 * folder with KFW_FL_DEST_AUTO and nothing in it: to a card that took the
 * write check (kdrv_sd_took_write()) and has room, else to the internal
 * partition when it keeps KODE_APPDATA_FREE_MIN_BYTES free besides. The
 * folders above it that the medium lacks are made too. A card that has not
 * proved it takes a write is never written.
 *
 * Answered once: @p wait->rc KODE_OK and @p wait->medium; KODE_DENIED for a
 * name no folder takes, or busy with a transfer; KODE_ERROR when the internal
 * partition will not mount; KODE_NO_RESOURCES when the folder fits nowhere;
 * what the medium said when a folder would not be made.
 *
 * @param wait    Where the answer goes, and the semaphore to signal. Not NULL.
 * @param gen     This request's tag, as storage_path_request_wait() takes it.
 * @param project The app's project name. Copied into the event.
 */
void storage_appfiles_make_wait(StorageWaiter *wait, uint32_t gen, const char *project);

/**
 * @brief A STORAGE_PATH_LIST answered into @p wait, from the @p skip-th entry on.
 *
 * storage_path_request_wait() with STORAGE_PATH_LIST is this with a @p skip
 * of 0. The entries left out are counted as the walk finds them, after the
 * names it never lists, so a page starts where the one before it ended.
 *
 * @param wait See storage_path_request_wait().
 * @param gen  See storage_path_request_wait().
 * @param path Absolute, normalised, virtual. Copied into the event.
 * @param skip Entries to leave out: the ones earlier pages gave.
 */
void storage_list_request_wait(StorageWaiter *wait, uint32_t gen, const char *path,
                               uint32_t skip);

/**
 * @brief storage_cat_request(), answered into @p wait.
 *
 * The bytes land in @p wait->text verbatim: not split on newlines, not cut at
 * KODE_FS_CAT_LINE_MAX, NULs kept. A file is bytes, not the text wire.
 *
 * @param wait Where the answer goes. @c text and @c cap must be set.
 * @param gen  See storage_path_request_wait().
 * @param path Absolute, normalised, virtual. Copied into the event.
 * @param offset First byte to read; at or past the end reads nothing.
 * @param max  Ceiling on bytes read from the file, counted from @p offset.
 */
void storage_cat_request_wait(StorageWaiter *wait, uint32_t gen,
                              const char *path, uint32_t offset, uint32_t max);

/**
 * @brief storage_pair_request()'s MOVE, answered into @p wait.
 *
 * COPY is refused with KODE_DENIED: AO_Storage tracks a copy by the `who` it
 * answers, so a task's copy could never be seen running.
 *
 * @param wait Where the answer goes. Not NULL.
 * @param gen  See storage_path_request_wait().
 * @param op   storage_pair_op_t. STORAGE_PAIR_MOVE is served; COPY is
 *             refused, and told so rather than left unanswered.
 * @param src  Absolute, normalised, virtual. Copied into the event.
 * @param dst  Absolute, normalised, virtual. Copied into the event.
 */
void storage_pair_request_wait(StorageWaiter *wait, uint32_t gen, uint8_t op,
                               const char *src, const char *dst);

/**
 * @brief storage_text_request()'s whole-file write, answered into @p wait
 *        and carrying its bytes by pointer rather than in the event.
 *
 * A counted buffer, so no KODE_FS_TEXT_MAX ceiling and NULs are written as bytes.
 * No @p line form: replacing a line is an operator's edit.
 *
 * @param wait   Where the answer goes. Not NULL.
 * @param gen    See storage_path_request_wait().
 * @param path   Absolute, normalised, virtual. Copied into the event.
 * @param data   The bytes to write. NOT copied: must outlive the request.
 *               NULL only when @p len is zero.
 * @param len    How many bytes at @p data.
 * @param append Keep what is there and add after it. Otherwise truncate.
 */
void storage_text_request_wait(StorageWaiter *wait, uint32_t gen,
                               const char *path, const void *data,
                               uint32_t len, bool append);

/**
 * @brief Put bytes over the start of a file that is there, answered into @p wait.
 *
 * What lies past them stays. Otherwise as storage_text_request_wait().
 *
 * @param wait Where the answer goes. Not NULL.
 * @param gen  See storage_path_request_wait().
 * @param path Absolute, normalised, virtual. Copied into the event.
 * @param data The bytes to write. NOT copied: must outlive the request.
 * @param len  How many bytes at @p data.
 */
void storage_start_request_wait(StorageWaiter *wait, uint32_t gen, const char *path,
                                const void *data, uint32_t len);

/*
 * ---- The asks: kode_sys's requests, answered to the asking AO ----
 * The audio asks' contract, with AO_Storage as the owner: the answer is posted to
 * @p who exactly once, one ask of each kind per asker, and the same three
 * returns. A lent buffer is the asker's again once answered. Paths are copied,
 * shorter than KODE_PATH_MAX; kode_sys checks the arguments.
 */

/**
 * @brief Ask what is at @p path; answered with FILE_STATUS_RSP_SIG.
 * @param who  The asking AO.
 * @param path Absolute, virtual.
 * @return As the asks above.
 */
kode_status_t storage_stat_ask(QActive *who, const char *path);

/**
 * @brief List a page of @p path: up to KODE_STORAGE_LIST_MAX STORAGE_ENTRY_SIG, then
 *        FILE_LIST_END_SIG.
 *
 * Each entry leaves KODE_STORAGE_LIST_FREE_SLOTS free in @p who's queue; no room
 * ends the page early with @c more set, or KODE_NO_RESOURCES if nothing fit.
 * The console's `ls` reads a folder through it too, page after page, with a
 * path it has resolved itself.
 * @param who  The asking AO.
 * @param path A directory, absolute and virtual.
 * @param skip Entries earlier pages sent.
 * @return As the asks above.
 */
kode_status_t storage_list_ask(QActive *who, const char *path, uint16_t skip);

/**
 * @brief Make one directory; answered with FILE_FOLDER_RSP_SIG.
 * @param who  The asking AO.
 * @param path Its parent must exist.
 * @return As the asks above.
 */
kode_status_t storage_mkdir_ask(QActive *who, const char *path);

/**
 * @brief Delete a file or an empty directory; answered with FILE_DELETE_RSP_SIG.
 * @param who  The asking AO.
 * @param path Absolute, virtual.
 * @return As the asks above.
 */
kode_status_t storage_delete_ask(QActive *who, const char *path);

/**
 * @brief Rename @p from to @p to on one volume; answered with FILE_RENAME_RSP_SIG.
 * @param who  The asking AO.
 * @param from Absolute, virtual.
 * @param to   On the same volume.
 * @return As the asks above.
 */
kode_status_t storage_rename_ask(QActive *who, const char *from, const char *to);

/**
 * @brief Read up to @p cap bytes from @p offset into @p buf; answered with FILE_READ_RSP_SIG.
 * @param who    The asking AO.
 * @param path   A file, absolute and virtual.
 * @param offset The first byte; at or past the end reads nothing.
 * @param buf    Lent: written in place before the answer, never after.
 * @param cap    1..KODE_FS_CAT_MAX_CEIL.
 * @return As the asks above.
 */
kode_status_t storage_read_ask(QActive *who, const char *path, uint32_t offset, void *buf,
                               uint32_t cap);

/**
 * @brief Write @p len bytes of @p data to @p path; answered with FILE_WRITE_RSP_SIG.
 * @param who    The asking AO.
 * @param path   Absolute, virtual.
 * @param data   Lent: read in place before the answer.
 * @param len    0..UINT16_MAX.
 * @param append Keep what is there and add after it; otherwise truncate.
 * @return As the asks above.
 */
kode_status_t storage_write_ask(QActive *who, const char *path, const void *data, uint32_t len,
                                bool append);

/**
 * @brief Ask how big the volume at @p path is and how much of it is free;
 *        answered with FILE_SPACE_RSP_SIG.
 *
 * The answer's @c rc is KODE_DENIED when @p path is not a volume's root,
 * KODE_ERROR when the volume will not mount or cannot be counted, and its
 * @c space is zero then.
 * @param who  The asking AO.
 * @param path A volume's root, absolute and virtual: "/sdcard" or "/storage".
 * @return As the asks above.
 */
kode_status_t storage_space_ask(QActive *who, const char *path);

/**
 * @brief Ask AO_Storage to receive a file arriving on the console.
 *
 * `file_put`: AO_Log hands over exactly @p size raw bytes, written to @p path
 * (truncating). Answered by RECV_READY_SIG, RECV_ACK_SIG per KODE_RECV_CHUNK, then
 * one of RECV_DONE_SIG / RECV_FAIL_SIG / RECV_STALL_SIG, POSTED to @p who; no
 * APP_FLASH_* reporting. A transfer already in flight is waited for,
 * KODE_STORAGE_TURN_MS at most; past it, and for a second request while one
 * waits, the answer is RECV_BUSY_SIG and nothing was armed. Any failure removes
 * the file, so `app_run` never boots a stub. Designed and verified on the cable;
 * over BLE it is untried, not refused.
 *
 * @param who   Where the RECV_* conversation is posted. NULL is refused: it is
 *              AO_Storage's only sign the transfer is alive.
 * @param path  Absolute, normalised, virtual. Copied into the event.
 * @param size  Payload length in bytes. Zero is refused.
 * @param crc32 What khal_crc32() over the whole payload must equal.
 * @param src   KODE_CONSOLE_SRC_* of the port the payload follows on.
 * @return false if the request event could not be allocated: no RECV_* signal is
 *         coming, and the caller must close its own command.
 */
bool storage_recv_request(QActive *who, const char *path, uint32_t size,
                          uint32_t crc32, uint8_t src);

/**
 * @brief Read, write or dump one field of the microSD card.
 *
 * The console's `sd`. @p field is a resolved kdrv_sd_field_t, so a misspelling is
 * refused before the card is asked. Every request is answered, refusals included.
 *
 * @param who   Where STORAGE_FIELD_RSP_SIG is posted. NULL is served and not
 *              answered.
 * @param op    FIELD_OP_GET, _SET or _DUMP.
 * @param field kdrv_sd_field_t.
 * @param value For FIELD_OP_SET, in the field's own unit.
 */
void storage_field_request(QActive *who, uint8_t op, uint16_t field,
                           int32_t value);

/**
 * @brief Ask for one medium's entries.
 *
 * @param images_only Only bootable files (.bin): `app_list` yes, `sd_ls` no.
 * @param last        Publish STORAGE_LIST_END_SIG when this medium is done.
 */
void storage_list_one(kdrv_medium_t medium, bool images_only, bool last);

/**
 * @brief Ask for the bootable images on every medium, card first: remount the
 *        card, then the first page (storage_list_page(0, who)).
 * @param who The asker; the pages are posted to it alone.
 */
void storage_list_request(QActive *who);

/**
 * @brief Ask for one page of the bootable images on every medium.
 *
 * One listing, card first: from position @p skip, at most KODE_STORAGE_LIST_MAX
 * STORAGE_ENTRY_SIG (with `pos`), then STORAGE_LIST_END_SIG (`more`), posted to
 * @p who alone. Nothing is remounted, so the order holds across pages.
 *
 * @param skip Images to leave out: the ones earlier pages sent.
 * @param who  The asker.
 */
void storage_list_page(uint16_t skip, QActive *who);

/**
 * @brief Ask AO_Storage to open @p name for reading.
 *
 * A bare name is searched card first, then internal; a name starting with '/' is
 * an absolute virtual path on the volume it names. One open file system-wide: a
 * second is refused. Answered to @p who as STORAGE_OPEN_RSP_SIG.
 */
void storage_open_request(const char *name, QActive *who);

/**
 * @brief Ask what one file says it is, without opening it for reading.
 *
 * Open, read the first KAPP_PREFIX_LEN bytes, parse and close within one step.
 * It does not take the reader slot, so it can never strand the one open file.
 *
 * A read that meets a transfer in flight waits for it, in the same line as the
 * reads of appdata_request() and by the same rules, and is answered with a
 * failed status only when that wait is full or has run out.
 *
 * @param name The file, as a listing named it.
 * @param who  Where STORAGE_DESC_RSP_SIG is posted. Never NULL.
 */
void storage_desc_request(const char *name, QActive *who);

/**
 * @brief Ask AO_Storage what the app data folder says about @p project.
 *
 * Posted to @p who: APPDATA_FIELDS_SIG once, APPDATA_ICON_SIG zero or
 * KODE_APP_ICON_PIECES times (the icon, always the 128x128 block, whichever
 * size the file has), APPDATA_END_SIG once. No reader slot taken. The folder
 * is on the first medium, the internal one before the card, that holds its
 * app.json: a folder with no app.json is no data, and does not hide a folder
 * on the other medium that has one.
 * A read that meets a transfer in flight waits for it, with up to
 * KODE_STORAGE_READ_WAIT_DEPTH others and in arrival order, behind a write or
 * delete that waits; it is answered when the transfer ends. One that waits
 * KODE_STORAGE_TURN_MS from the first, or finds the wait full, is refused
 * (medium=none, json_status=none). An icon whose pieces the icon pool cannot
 * all take, because the last icon is still with its reader, is tried again every
 * KODE_STORAGE_ICON_RETRY_MS within the same bound, and then answered
 * icon_status=busy with the medium and the json it found; no event at all gives
 * icon_status=busy and an empty project.
 * Fields and end always arrive. See https://docs.kode.diy/sdk/kdrv/apps.
 *
 * @param project The app's project name, as the binary declares it.
 * @param who     Where the three signals are posted. Never NULL.
 */
void appdata_request(const char *project, QActive *who);

/**
 * @brief Delete @p project's data folder, from the medium that holds it.
 *
 * The one recursive delete, bounded to `<root>/.kode/appsdata/<project>` and one
 * subfolder level (https://docs.kode.diy/sdk/kdrv/apps). The internal partition's
 * folder is the one removed; a card folder of that name is then left where it is
 * and logged. A folder only on the card is removed from the card. Always answered once posted, refusals
 * included, with an AppDataRmRspEvt naming @p project. It waits for a transfer in
 * flight like storage_path_request()'s deletes; a transfer that outlasts the wait
 * is KODE_DENIED.
 *
 * @param project The app's project name, as the binary declares it.
 * @param who     Where APPDATA_RM_RSP_SIG is posted. Never NULL.
 * @return KODE_OK when the request is posted and an answer is owed;
 *         KODE_NO_RESOURCES when the event pool is dry: nothing was posted and
 *         no answer will come.
 */
kode_status_t appdata_rm_request(const char *project, QActive *who);

/**
 * @brief Delete @p project's data folder as appdata_rm_request() does, and
 *        its files folder on both media: what an app evicted with no copy on
 *        the card leaves.
 *
 * The data folder goes in the step that serves the request; the files folder
 * of the internal partition, then the card's, one pass a step of at most
 * eight entries and one subfolder level, KODE_APPFILES_RM_PASSES_MAX passes
 * a folder at most: what is deeper, or past that, stays and the log names
 * the folder. The one answer, an AppDataRmRspEvt naming @p project, comes
 * once both trees are done; it may take KODE_APPFILES_RM_MS for each files
 * folder. A request that writes or deletes waits behind it as behind any
 * transfer. What a removal cut short leaves (too deep, past its passes, or a
 * file that would not go) stays until an erase of the app by name
 * (storage_app_wipe_request()) or the factory reset
 * (storage_apps_clear_request()) takes it.
 *
 * @param project The app's project name, as the binary declares it.
 * @param who     Where APPDATA_RM_RSP_SIG is posted. Never NULL.
 * @return KODE_OK when the request is posted and an answer is owed;
 *         KODE_NO_RESOURCES when the event pool is dry: nothing was posted and
 *         no answer will come.
 */
kode_status_t app_folders_rm_request(const char *project, QActive *who);

/**
 * @brief Take every file of @p project off both media.
 *
 * The images at the root of the internal partition and of the card whose
 * descriptor names @p project, whatever the files are called, and the app's
 * data folder and files folder on each. `kodeos.bin` and `c5_slave.bin` are
 * never opened. One file a step, and one pass of a files folder a step, as
 * app_folders_rm_request() takes it, so the walk never holds AO_Storage. One asked while a transfer
 * is in flight waits for it, KODE_STORAGE_TURN_MS at most, and is refused with
 * KODE_DENIED after it. Always answered once posted, with a
 * StorageAppWipeRspEvt naming @p project; an absent card is said there, and is
 * no failure.
 *
 * @param project The app's project name, as the binary declares it.
 * @param who     Where STORAGE_APP_WIPE_RSP_SIG is posted. Never NULL.
 * @return KODE_OK when the request is posted and an answer is owed;
 *         KODE_NO_RESOURCES when the event pool is dry: nothing was posted and
 *         no answer will come.
 */
kode_status_t storage_app_wipe_request(const char *project, QActive *who);

/**
 * @brief Take every app's files off both media but @p keep's: the factory
 *        reset's share of this AO.
 *
 * An app's image, to a clear, is a file at the root of the internal partition
 * or of the card, called `*.bin`, whose ESP image header names the ESP32-P4
 * and whose descriptor names a project other than @p keep, the running
 * system's own (kodeOS's, whatever the file is called) and the C5's
 * (KDRV_C5_PROJECT_NAME). Every such image goes, and every data folder under
 * `<root>/.kode/appsdata/` and files folder under `<root>/.kode/appsfiles/`
 * but @p keep's (compared as FAT does, without case), whether an app is
 * installed behind it or not. When the running image's
 * descriptor names no project, no image can be told from it: none is taken,
 * and every P4 image that would have gone is said left.
 *
 * What stays: `kodeos.bin` and `c5_slave.bin`, never opened; an image that
 * names no project or another chip; every file that is no `.bin` image, which
 * takes in an install's `.bin.tmp`, a replace's `.bin.bak` and a `.kfw`
 * container; every other file, at a root or deeper, outside the data trees.
 * A folder out of the data
 * folder's format (more files than it holds, a second sub-folder, a deeper
 * level) loses what the delete reaches and is said left.
 *
 * Paced as a wipe, one image, one data folder or one pass of a files folder a
 * step, and refused or kept waiting as a wipe is. A root or a tree that holds more than one walk keeps is walked
 * again once its names are spent, while that walk's pass took something, up to
 * KODE_RESET_FILES_WALKS walks. Every files folder's passes past its first
 * share KODE_RESET_FILES_PASSES: once they are spent, the folder in hand and
 * every files folder after it stay, said as left, and the log counts them
 * and names the first. Answered once posted with a
 * StorageAppWipeRspEvt naming @p keep, per medium:
 * - `files` the images removed; `left` the images that would not go, and
 *   those listed that would not open or read;
 * - `folder` APP_WIPE_FOLDER_LEFT when a folder would not go, when one listed
 *   is no longer found, when a tree that is there would not read, or when a
 *   files folder stays because the shared passes ran out; else
 *   APP_WIPE_FOLDER_REMOVED when one went;
 * - `cut` when some of the medium was never looked at: a root or a tree that
 *   would not read (a tree a walk listed and the next could not included), a
 *   root or a tree with more than the walks keep, or an image whose name is
 *   too long to look at;
 * - `present` true once the medium mounted and its root read: false for an
 *   absent card, which is no failure, and for a root that would not read,
 *   said `cut` too.
 *
 * A request is not withdrawn once posted: an asker that stopped waiting still
 * has it run to its end and its answer arrive, and a clear or a wipe asked
 * meanwhile waits for the turn or is refused with KODE_DENIED.
 *
 * @param keep The one app whose files stay, "" for none.
 * @param who  Where STORAGE_APP_WIPE_RSP_SIG is posted. Never NULL.
 * @return KODE_OK when the request is posted and an answer is owed;
 *         KODE_NO_RESOURCES when the event pool is dry: nothing was posted and
 *         no answer will come.
 */
kode_status_t storage_apps_clear_request(const char *keep, QActive *who);

/** @brief Write one app's data folder (APPDATA_PUT_REQ_SIG). */
typedef struct {
    QEvt            super;
    char            project[KDRV_SLOT_PROJECT_MAX]; /**< The app's project name. */
    uint8_t        *buf;       /**< json_len bytes of app.json, then icon_len of
                                *   icon.k64. AO_Storage owns it from the post
                                *   and khal_free()s it on every path.          */
    uint16_t        json_len;  /**< Bytes of app.json, 1..KAPP_DATA_JSON_MAX.     */
    uint16_t        icon_len;  /**< Bytes of icon.k64 after it: 0, KAPP_ICON_BYTES or
                                *   KAPP_ICON_HALF_BYTES.                           */
    QActive        *who;       /**< Where APPDATA_PUT_RSP_SIG is posted.          */
} AppDataPutEvt;

/** @brief How a put of one app's data folder ended (APPDATA_PUT_RSP_SIG). */
typedef struct {
    QEvt          super;
    char          project[KDRV_SLOT_PROJECT_MAX]; /**< Echoed: answers can cross. */
    kode_status_t rc;      /**< KODE_OK, KODE_DENIED, KODE_ERROR, KODE_IO_ERROR,
                            *   or KODE_NO_RESOURCES: no room for the put.     */
    bool          busy;    /**< With KODE_DENIED: the put was good but AO_Storage
                            *   had no turn for it within KODE_STORAGE_TURN_MS,
                            *   so nothing was written and the same put may be
                            *   asked again. False for every other answer.   */
} AppDataPutRspEvt;

/**
 * @brief Write @p project's data folder, replacing whatever folder was there
 *        whole, or not at all.
 *
 * A card put in since the last listing is mounted first (a mount is posted
 * ahead of the put). A folder that is there is replaced on the medium that
 * holds its app.json, the internal partition before the card as the reader
 * chooses. One inside whose replacement has no room there goes to a card that
 * took the write check (kdrv_sd_took_write()) and has room, and the folder
 * inside is removed once the new one reads back as written; a folder on the
 * card is never moved inside. A new folder goes to a card that took the write
 * check and has room for it, and stays there; a card that then will not take
 * the write is not chosen again while it is in (kdrv_sd_write_failed()) and is
 * mounted again, leaves none of the folder behind, and the folder goes
 * inside. With no such card, or a full one,
 * it goes inside and the log says why; when the internal partition has no room
 * either and a card is mounted that has, it goes to the card. A folder that
 * fits on neither is answered KODE_NO_RESOURCES.
 *
 * Makes missing parents, writes `app.json` and, if @p icon_len, `icon.k64` in two
 * steps under temporary names beside the old files, and only when both are down
 * puts them in the old files' place and removes whatever else the folder held. A
 * put that fails, or never finishes, leaves the folder that was there as it was;
 * one it made is removed. Once posted, AO_Storage owns @p buf and
 * frees it on every path. A put that meets a transfer in flight waits for it
 * (KODE_STORAGE_TURN_MS). Always answered with an AppDataPutRspEvt: KODE_OK;
 * KODE_DENIED bad name, length, NULL buffer or busy (AppDataPutRspEvt.busy tells
 * the last apart; a put that meets a call to the card waits for it, and is busy
 * when the line of those waiting is full); KODE_ERROR not mounted; KODE_IO_ERROR,
 * also when the card would not write it and the internal partition, with room,
 * would not either; KODE_NO_RESOURCES when the put does not fit. It is charged what it weighs on the volume: its app.json
 * and its icon, each rounded up to the volume's cluster (kdrv_storage_cluster_bytes()).
 * A new folder is charged one cluster more, its own, and on the internal partition
 * must leave KODE_APPDATA_FREE_MIN_BYTES free besides; a folder that is there is
 * charged only that pair, the room of the temporaries it is written under beside
 * the old files. The card keeps no floor: it refuses only when it says it has less
 * free than the charge. The refusal is told in the log with the numbers.
 *
 * @param project  The app's project name, as the binary declares it.
 * @param buf      app.json then icon.k64, one allocation from khal_alloc_psram()
 *                 or khal_realloc_psram() (what kfw_appdata_take() gives).
 * @param json_len Bytes of app.json, 1 to KAPP_DATA_JSON_MAX.
 * @param icon_len Bytes of icon.k64 after it: 0 for none, else KAPP_ICON_BYTES or
 *                 KAPP_ICON_HALF_BYTES; the file is written as it is.
 * @param who      Where APPDATA_PUT_RSP_SIG is posted. Never NULL.
 * @return KODE_OK when the request is posted: @p buf is AO_Storage's and an
 *         answer is owed. KODE_NO_RESOURCES when the event pool is dry:
 *         nothing was posted, @p buf is still the caller's to free, and no
 *         answer will come.
 */
kode_status_t appdata_put_request(const char *project, uint8_t *buf,
                                  uint16_t json_len, uint16_t icon_len,
                                  QActive *who);

/** @brief Ask where one app's files folder would go (APPFILES_PLAN_REQ_SIG). */
typedef struct {
    QEvt          super;
    char          project[KDRV_SLOT_PROJECT_MAX]; /**< The app's project name. */
    uint32_t      files_len; /**< The block's total length, its header and
                              *   table included, 0..KFW_FL_BYTES_MAX: no less
                              *   than the files' bytes together.             */
    uint8_t       count;     /**< How many files: 1..KFW_FL_FILES_MAX.          */
    kfw_fl_dest_t dest;      /**< Where the block asks its files to go.         */
    QActive      *who;       /**< Where APPFILES_PLAN_RSP_SIG is posted.        */
    uint16_t      tag;       /**< The asker's own number for this question,
                              *   echoed in the answer.                         */
} AppFilesPlanEvt;

/** @brief Where one app's files folder goes (APPFILES_PLAN_RSP_SIG). */
typedef struct {
    QEvt          super;
    char          project[KDRV_SLOT_PROJECT_MAX]; /**< Echoed: answers can cross. */
    kode_status_t rc;      /**< KODE_OK, KODE_DENIED, KODE_ERROR, or
                            *   KODE_NO_RESOURCES: the files fit nowhere asked. */
    AppDataMedium medium;  /**< With KODE_OK, the medium the folder goes on;
                            *   APPDATA_MEDIUM_NONE with any other answer.      */
    bool          busy;    /**< With KODE_DENIED: the request was good but
                            *   AO_Storage had no turn for it within
                            *   KODE_STORAGE_TURN_MS, and it may be asked again.
                            *   False for every other answer.                   */
    uint16_t      tag;     /**< The question's tag: the answer finds its own
                            *   question by it, not by the project.             */
} AppFilesPlanRspEvt;

/**
 * @brief Say where @p project's files folder, `/.kode/appsfiles/<project>/`,
 *        would go, before anything is written. Nothing is written, made or
 *        removed.
 *
 * A card put in since the last listing is mounted first. A folder that is
 * there keeps its medium, the internal partition before the card as the
 * reader chooses, whatever @p dest says, and is answered KODE_NO_RESOURCES
 * when the files do not fit there. A new folder: KFW_FL_DEST_AUTO goes to a
 * card that took the write check (kdrv_sd_took_write()) and has room, else to
 * the internal partition when it keeps KODE_APPDATA_FREE_MIN_BYTES free
 * besides, else nowhere; KFW_FL_DEST_SD and KFW_FL_DEST_FS weigh that medium
 * alone, and the card alone only when it took the write check too.
 *
 * The charge is a bound taken without the table of files, c being the
 * volume's cluster (kdrv_storage_cluster_bytes()):
 * - the files: (@p files_len + @p count x (c - 1)) down to a whole cluster,
 *   which is no less than each file rounded up to c;
 * - @p count x c, the most subfolders there can be;
 * - the folder's directory past its first cluster: KFW_FL_FILES_MAX + 1
 *   entries (the files and subfolders, and one temporary) of the longest name
 *   with its ".tmp" (one short entry and a long-name entry per 13
 *   characters), and the two dot entries, 32 bytes each, rounded up to c,
 *   less c;
 * - for a new folder: its first cluster, one cluster for each of
 *   `/.kode` and `/.kode/appsfiles` that is missing, and one for the entry
 *   the first folder made adds to the folder above it.
 * A file is written under a temporary name that replaces the old one, so a
 * file adds no more than its own clusters to what is there: the temporary is
 * not charged again. The sum is held at UINT32_MAX.
 *
 * A NULL @p project or @p who, or a @p project of KDRV_SLOT_PROJECT_MAX
 * characters or more, is refused here with KODE_DENIED and nothing posted.
 * Otherwise always answered with an AppFilesPlanRspEvt: KODE_OK and the medium;
 * KODE_DENIED for a bad name, length, count or destination, or busy
 * (AppFilesPlanRspEvt.busy); KODE_ERROR when the internal partition will not
 * mount; KODE_NO_RESOURCES when the files fit nowhere asked.
 *
 * @param project   The app's project name, as the binary declares it.
 * @param files_len The block's total length, its header and table included,
 *                  0..KFW_FL_BYTES_MAX: no less than the files' bytes together.
 * @param count     How many files, 1..KFW_FL_FILES_MAX.
 * @param dest      Where the block asks its files to go.
 * @param who       Where APPFILES_PLAN_RSP_SIG is posted. Never NULL.
 * @param tag       The asker's number for this question, any value; the
 *                  answer carries it back (AppFilesPlanRspEvt.tag).
 * @return KODE_OK when the request is posted and an answer is owed;
 *         KODE_DENIED for a bad argument and KODE_NO_RESOURCES when the event
 *         pool or AO_Storage's queue is full: nothing was posted and no
 *         answer will come.
 */
kode_status_t appfiles_plan_request(const char *project, uint32_t files_len,
                                    uint8_t count, kfw_fl_dest_t dest,
                                    QActive *who, uint16_t tag);

/** @brief Write the files a package carried into one app's files folder
 *         (APPFILES_PUT_REQ_SIG). */
typedef struct {
    QEvt          super;
    char          project[KDRV_SLOT_PROJECT_MAX]; /**< The app's project name. */
    kfw_files_t   files;   /**< The block, as kfw_files_take() gave it; its
                            *   buffer is AO_Storage's from the post.          */
    AppDataMedium medium;  /**< Where the folder goes: what the plan answered,
                            *   APPDATA_MEDIUM_FS or APPDATA_MEDIUM_SD.         */
    QActive      *who;     /**< Where APPFILES_PUT_RSP_SIG is posted.          */
    uint16_t      tag;     /**< The asker's own number for this put, echoed in
                            *   the answer.                                     */
} AppFilesPutEvt;

/** @brief How the put of one app's files ended (APPFILES_PUT_RSP_SIG). */
typedef struct {
    QEvt          super;
    char          project[KDRV_SLOT_PROJECT_MAX]; /**< Echoed: answers can cross. */
    kode_status_t rc;      /**< KODE_OK, KODE_DENIED, KODE_ERROR (the medium is
                            *   not mounted, or a file's bytes do not match its
                            *   CRC), or what the medium said of a write.      */
    uint8_t       written; /**< Files put in place, in table order.            */
    char          failed[KFW_FL_NAME_BYTES]; /**< The file the put failed on;
                            *   "" on KODE_OK and on a failure before the first
                            *   file.                                           */
    bool          busy;    /**< With KODE_DENIED: the put was good but
                            *   AO_Storage had no turn for it within
                            *   KODE_STORAGE_TURN_MS, and it may be asked again.
                            *   False for every other answer.                   */
    bool          damaged; /**< With KODE_ERROR: the bytes of `failed` do not
                            *   match its CRC, so the package is at fault, not
                            *   the medium. False for every other answer.       */
    uint16_t      tag;     /**< The put's tag: the answer finds its own put by
                            *   it, not by the project.                         */
} AppFilesPutRspEvt;

/**
 * @brief Write the files of @p files into @p project's files folder,
 *        `/.kode/appsfiles/<project>/`, on @p medium.
 *
 * Asked after appfiles_plan_request(), with the medium it answered: the put
 * weighs no room of its own. A card put in since the last listing is mounted
 * first. Makes `/.kode`, `/.kode/appsfiles`, the folder and each subfolder a
 * name has. Each file, in table order, is written one 32 KB chunk a step
 * under its name and ".tmp", its CRC32 checked against the table, then put in
 * the old file's place: the old file is removed and the temporary renamed, and
 * a removed old file is kept nowhere. A file the put does not bring is never
 * touched: what the app wrote in the folder stays. On a failure the put stops
 * at that file: its temporary is removed, a subfolder made for it alone is
 * removed, and a folder the put made is removed with everything in it, one
 * pass of at most eight entries a step; the files placed before it in a
 * folder that was there stay as they were written. The answer comes when that
 * is done.
 *
 * Ownership of @p files->buf passes to AO_Storage when this answers KODE_OK,
 * and only then: @p files is emptied (kfw_files_release() leaves nothing to
 * free) and AO_Storage releases the buffer on every path, a refusal of the
 * request, a busy answer and each failure included. On any other answer
 * nothing was posted, the buffer is still the caller's and no answer comes.
 *
 * A request that meets a transfer in flight waits for it (KODE_STORAGE_TURN_MS).
 * Always answered with an AppFilesPutRspEvt: KODE_OK; KODE_DENIED for a bad
 * name, medium or block, or busy (AppFilesPutRspEvt.busy); KODE_ERROR when the
 * medium is not mounted or a file's bytes do not match its CRC; what the
 * medium said when a write, a folder or a rename fails. AO_AppMgr waits for it
 * KODE_APPFILES_PUT_MS.
 *
 * @param project The app's project name, as the binary declares it.
 * @param files   The block kfw_files_take() gave.
 * @param medium  Where the plan put the folder.
 * @param who     Where APPFILES_PUT_RSP_SIG is posted. Never NULL.
 * @param tag     The asker's number for this put, any value; the answer
 *                carries it back (AppFilesPutRspEvt.tag).
 * @return KODE_OK when the request is posted: the buffer is AO_Storage's and
 *         an answer is owed. KODE_DENIED for a NULL argument or a @p project of
 *         KDRV_SLOT_PROJECT_MAX characters or more, and KODE_NO_RESOURCES when
 *         the event pool or AO_Storage's queue is full.
 */
kode_status_t appfiles_put_request(const char *project, kfw_files_t *files,
                                   AppDataMedium medium, QActive *who,
                                   uint16_t tag);

/** @brief How long AO_AppMgr waits for AO_Storage's answer to one data-folder
 *         request of an install, in ms: a put of 13 KB onto the FAT, or one
 *         recursive delete. */
#define APPMGR_TIDY_MS      (5000U)

/** @brief Files folders one app may have: one on each medium. */
#define APPMGR_FILES_FOLDERS (2U)

/** @brief How long AO_AppMgr waits for AO_Storage to delete an evicted app's
 *         folders (app_folders_rm_request()), in ms: the data folder's
 *         APPMGR_TIDY_MS, and a files folder on each medium taken one pass a
 *         step. */
#define APPMGR_RM_MS        (APPMGR_TIDY_MS \
                             + (APPMGR_FILES_FOLDERS * KODE_APPFILES_RM_MS))

/** @brief How much longer an install that ends in a boot waits, in ms, for the
 *         answer to the last data-folder request that went unanswered for
 *         APPMGR_TIDY_MS: the board resets right after, and a write AO_Storage
 *         is still making would be cut. */
#define APPMGR_TIDY_LATE_MS (5000U)

/* ---- What an install evicted, kept in NVS until the install ends --------------
 * An install takes its victims out of the directory before the first byte
 * arrives. AO_AppMgr records them first, in its own namespace, so a reset in
 * the middle of the install does not cost them: the next boot puts back the
 * ones whose bytes are as they were, which each record says by a CRC-32 of the
 * image's extent taken when the victim was evicted. One blob, a header and one
 * record per victim; absent when no install is evicting. A boot takes the table
 * out of NVS before it checks anything.
 */
#define APPMGR_UNDO_NS       "kappmgr"  /**< The namespace AO_AppMgr keeps its records in.      */
#define APPMGR_UNDO_KEY      "undo"     /**< The table of the victims of the install in hand.   */
#define APPMGR_UNDO_VERSION  2U         /**< The layout below; any other is ignored and erased. */
#define APPMGR_UNDO_MAX      64U        /**< Records in a table: every slot of the directory.   */
#define APPMGR_UNDO_HDR_LEN  4U         /**< Bytes of appmgr_undo_hdr_t.                         */
#define APPMGR_UNDO_REC_LEN  52U        /**< Bytes of appmgr_undo_rec_t.                         */

/** @brief The head of the blob. */
typedef struct {
    uint8_t version;       /**< APPMGR_UNDO_VERSION.                          */
    uint8_t count;         /**< Records that follow: 1..APPMGR_UNDO_MAX.       */
    uint8_t reserved[2];   /**< Zero.                                         */
} appmgr_undo_hdr_t;

/** @brief One victim: its directory entry as it stood, field for field, its name and the CRC of its extent. */
typedef struct {
    uint32_t offset;       /**< Region-relative, a multiple of 64 KB.          */
    uint32_t size;         /**< The image's exact length in bytes.             */
    uint32_t seq;          /**< Its install number.                            */
    uint32_t flags;        /**< The entry's flags.                             */
    char     project[KODE_APP_PROJECT_MAX]; /**< Its name, read before the install could overwrite it. */
    uint32_t crc;          /**< khal_crc32() over [offset, offset + size), taken before the eviction. */
} appmgr_undo_rec_t;

/* ---- An app's two folders --------------------------------------------------
 * Each medium keeps two trees of per-app folders, one folder a project: the
 * data folder (app.json and its icon) and the files folder (what the app's
 * package carries for it).
 */
#define APPFILES_TREE       "/.kode/appsfiles" /**< Where the files folders lie under a medium's root. */
/** @brief Bytes of the longest folder path, NUL included:
 *         "/storage" APPFILES_TREE "/" (25) and a project of 31. */
#define APPDATA_FOLDER_MAX  57U

/** @brief Which of an app's two folders. */
typedef enum {
    APP_TREE_DATA = 0,   /**< The data folder: app.json and its icon.   */
    APP_TREE_FILES,      /**< The files folder: what the package carries. */
    APP_TREE_COUNT       /**< How many trees: not a tree.                 */
} AppTree;

/**
 * @brief The path of @p project's folder in @p tree on @p m, or false when
 *        the name cannot be a folder.
 *
 * @param out     Where the path goes.
 * @param cap     Size of @p out; APPDATA_FOLDER_MAX (57) bytes hold the
 *                longest folder there is.
 * @param m       Which medium's trees.
 * @param tree    Which of the two folders.
 * @param project The app's project name.
 * @return true when @p out holds a path worth asking about.
 */
bool app_folder_path(char *out, size_t cap, AppDataMedium m, AppTree tree,
                     const char *project);

/**
 * @brief The data folder's path on @p m, or false when the name cannot be a
 *        folder: app_folder_path() for APP_TREE_DATA.
 *
 * @param out     Where the path goes.
 * @param cap     Size of @p out; APPDATA_FOLDER_MAX (57) bytes hold the
 *                longest folder there is.
 * @param m       Which medium's tree.
 * @param project The app's project name.
 * @return true when @p out holds a path worth asking about.
 */
bool appdata_folder_path(char *out, size_t cap, AppDataMedium m,
                         const char *project);

/** @brief Ask for a chunk. The answer is STORAGE_DATA_SIG. */
void storage_read_request(void);

/** @brief Hand buffer @p idx back and ask for the next chunk in it. */
void storage_next_request(uint8_t idx);

/** @brief Close the open file and release any buffers still on loan. */
void storage_close_request(void);

/**
 * @brief Read the card file @p who has open again, from byte @p offset.
 *
 * For a chunk that came back with an error: the card is mounted again, the file
 * opened again and read from @p offset (StorageRereadEvt). Every buffer lent
 * before is taken back. Only a file found on the card is read again; anything
 * else is answered with a STORAGE_DATA_SIG error at once.
 */
void storage_reread_request(uint32_t offset, QActive *who);

/** @brief The tag of a write whose answer needs no number of its own. */
#define KODE_STORAGE_TAG_NONE  0U

/**
 * @brief Write @p len bytes of @p data to a file called @p name.
 *
 * One call, since the caller already holds the whole buffer: @p data must stay
 * valid and unchanged until the answer. AO_Storage chunks the write with self-posts.
 * A bare name is written over where a read finds it, unless that is a card that
 * has not taken the write check (kdrv_sd_took_write()); a new one goes to a card
 * that took it and has room, and inside otherwise, the log saying where and why.
 * A card put in since the last listing is mounted first. A bare name whose write
 * or close fails on one medium is removed there and tried once on the other: on
 * the card only when it took the write check, and not at all when what landed
 * on the card would not go, which a read of the name would find first. A card
 * it failed on is not chosen again while it is in (kdrv_sd_write_failed()) and is
 * mounted again once the write is over. A name starting with '/' goes to the
 * volume it names only, and is refused with KODE_NO_RESOURCES, nothing
 * written, when that volume says it has less room than @p len.
 *
 * @param name Where the bytes go.
 * @param data The bytes.
 * @param len  How many.
 * @param who  Receives STORAGE_WRITE_RSP_SIG when it is over, either way.
 * @param tag  Given back in that answer, so a writer that abandons a write
 *             tells its late answer from the next write's;
 *             KODE_STORAGE_TAG_NONE otherwise.
 */
void storage_write_all_request(const char *name, const void *data,
                               uint32_t len, QActive *who, uint32_t tag);

/**
 * @brief Write as storage_write_all_request() does, giving way to a download.
 *
 * For a write that can be made again later, such as a copy kept on the card.
 * While a download into a file runs (storage_fetch_ask()) the write is refused
 * with KODE_DENIED and nothing opened. A download asked for while the write is
 * in flight cuts it between two chunks: the half-written file is removed and
 * the answer is KODE_DENIED with the bytes put down so far. A path on a card
 * that has not proved it takes a write, the way a bare name's card must, is
 * refused with KODE_ERROR and nothing written; one that fails on the card
 * takes the card's word back, as a bare name's failure does.
 *
 * @param name Where the bytes go.
 * @param data The bytes; valid and unchanged until the answer.
 * @param len  How many.
 * @param who  Receives STORAGE_WRITE_RSP_SIG when it is over, either way.
 * @param tag  Given back in that answer, as for storage_write_all_request().
 */
void storage_write_yield_request(const char *name, const void *data,
                                 uint32_t len, QActive *who, uint32_t tag);

/**
 * @brief End the write @p who asked for, between two of its chunks.
 *
 * AO_Storage stops, removes the half-written file and answers
 * STORAGE_WRITE_RSP_SIG with a status other than KODE_OK and the bytes put down
 * so far; the writer's buffer is its own again from that answer. A request
 * from an AO that has no write in flight is ignored, so a late one is harmless.
 *
 * @param who The AO that called storage_write_all_request().
 */
void storage_write_abandon_request(QActive *who);

/**
 * @brief Download @p url into the file at @p path; answered to @p who with one
 *        HTTP_FILE_PROGRESS_SIG per chunk in the file and one HTTP_FILE_RSP_SIG.
 *
 * AO_Storage leads: it asks AO_Net for the body from the length the file has
 * (0 for a new one), so asking again after a cut takes the download up where
 * it stopped. One download at a time on the board, and one ask per AO.
 *
 * A bare name goes where storage_write_all_request() puts one: on the card
 * when the card took the write check, inside otherwise, and written over where
 * it is. The card is not mounted for it first: a download asked while the
 * card is out on a call is refused. A chunk the card fails ends the download
 * with that error and takes the card's word back, as a write's does.
 *
 * @param who  The asking AO.
 * @param url  Shorter than KODE_NET_FETCH_URL_MAX; copied.
 * @param path Absolute and virtual, or a bare name; shorter than KODE_PATH_MAX
 *             once a volume's root is put in front of a bare name; copied.
 * @return As the asks above; KODE_NO_RESOURCES also when PSRAM has no room
 *         for the download's record.
 */
kode_status_t storage_fetch_ask(QActive *who, const char *url, const char *path);

/**
 * @brief End the download @p who asked for; its HTTP_FILE_RSP_SIG follows,
 *        @c stopped true. With no download of @p who's running nothing happens.
 * @param who The AO that asked for the download.
 * @return KODE_OK when AO_Storage's queue took it; KODE_NO_RESOURCES otherwise.
 */
kode_status_t storage_fetch_stop(QActive *who);

/**
 * @brief The buffer a STORAGE_DATA_SIG is talking about.
 *
 * Valid only between receiving that event and handing the index back with
 * storage_next_request(). Read it, do not keep it.
 */
const uint8_t *storage_buf(uint8_t idx);

/* ---- A URL as a medium ---------------------------------------------------
 * storage_open_request()'s conversation with a URL for the name; the response,
 * data events and loan are identical.
 */

/** @brief Open @p url for reading; the answer goes to @p who. */
void net_stream_open_request(const char *url, QActive *who);

/**
 * @brief Open @p url for reading from @p offset on: the rest of a download
 *        that was cut. The answer goes to @p who, as net_stream_open_request()'s.
 *
 * The answer is NET_STREAM_FROM_RSP_SIG (NetStreamFromRspEvt), KODE_OK only
 * when the body starts at @p offset. It carries the server's status either
 * way: 206 for the rest, 200 with KODE_ERROR for a server that ignores ranges
 * and would send the body from its first byte, 416 with KODE_ERROR when
 * nothing lies past @p offset.
 *
 * @param url    Shorter than KODE_NET_FETCH_URL_MAX; copied.
 * @param offset The bytes already had; 0 asks for the whole body.
 * @param who    Where the response and the data go.
 * @return false when there is no event for it or @p url is too long: nothing
 *         was posted and no answer follows.
 */
bool net_stream_open_from_request(const char *url, uint32_t offset, QActive *who);

/** @brief Ask for the next chunk (NET_STREAM_DATA_SIG). */
void net_stream_read_request(void);

/** @brief Hand a borrowed buffer back so it can be refilled. */
void net_stream_return(uint8_t idx);

/** @brief Close the transfer. */
void net_stream_close_request(void);

/** @brief The bytes of a borrowed stream buffer. */
const uint8_t *net_stream_buf(uint8_t idx);

/* ---- AO_AppMgr: owner of the apps region --------------------------------
 * Copies a .bin from a medium into the apps region (evicting the oldest install
 * when short of room), lists, launches and removes apps by name. An install that
 * fails gives back every app it evicted whose flash its write never reached, and
 * so does the next boot after a reset in the middle of one (the table below).
 * An app's settings (kaos_store.h) go with its folders: an erase and an
 * eviction with no copy on the card take them, an update and an eviction
 * with a copy keep them, and a copy later deleted from the card leaves them
 * until a factory reset.
 * Which firmware boots is AO_Boot's; the two write different flash regions.
 */
extern QActive * const AO_AppMgr;   /**< The apps-region AO. */
void AppMgr_ctor(void);             /**< Construct it; kaos_appmgr_start() calls it. */
/**
 * @brief Construct AO_AppMgr and start it at KODE_PRIO_APPMGR, on its own queue and
 *        stack.
 */
void kaos_appmgr_start(void);
/** @brief Register its console verbs; kaos_appmgr_start() calls it. */
void kaos_appmgr_register(void);

/**
 * @brief Ask AO_AppMgr to write "<medium>/<file>" into the apps region.
 *
 * Fire-and-forget: posts FLASH_REQ_SIG. Progress is logged; the outcome is published
 * as APP_FLASH_DONE_SIG (AppFlashDoneEvt naming the app, "" if unreadable or the pool
 * was dry) or APP_FLASH_FAIL_SIG. A same-name app is replaced in one directory
 * commit, keeping its eviction order.
 *
 * @param file   Storage-relative file name.
 * @param launch Boot the newly-installed app as soon as the write verifies.
 */
void appmgr_flash_request(const char *file, bool launch);

/**
 * @brief Ask AO_AppMgr to boot the installed app named @p name.
 *
 * The board resets; the custom bootloader jumps straight to that app's
 * extent. Logged and ignored if no installed app has that name - `app_list`
 * says what does.
 */
void appmgr_run_request(const char *name);

/**
 * @brief Leave the install in hand: nothing is committed, and it ends as
 *        APP_FLASH_FAIL_SIG.
 *
 * While the CRC of its victims is being taken it ends when the one in hand is
 * done. With no install, nothing happens.
 */
void appmgr_cancel_request(void);

/**
 * @brief Ask AO_AppMgr to take everything of the app named @p name off the
 *        board.
 *
 * The installed image and its directory entry, its category override, its
 * settings, a mailbox image of that project, and through AO_Storage every image file of
 * the project and its data folder on both media. The app need not be
 * installed: its files alone are removed the same way. The end is published
 * as APP_ERASE_DONE_SIG (AppEraseDoneEvt), a refusal included.
 *
 * @param name The app's project name.
 */
void appmgr_erase_request(const char *name);

/** @brief How long AO_AppMgr waits for AO_Storage to take an erased app's
 *         images and data folders off both media, in ms: one descriptor read
 *         per image file there is, and the deletes. */
#define APPMGR_WIPE_FILES_MS (20000U)

/** @brief How long AO_AppMgr waits for AO_Storage to take an erased app's
 *         files off both media, in ms: APPMGR_WIPE_FILES_MS, then one files
 *         folder taken one pass a step (KODE_APPFILES_RM_MS). One folder, not
 *         one on each medium: `app_erase` waits this and its margin, and a
 *         line from the Kode channel is answered within
 *         KODE_CHAN_LINE_BOUND_MS. A second large folder outlasts it, and
 *         the erase ends while AO_Storage goes on removing it. */
#define APPMGR_WIPE_MS      (APPMGR_WIPE_FILES_MS + KODE_APPFILES_RM_MS)

/**
 * @brief Ask AO_AppMgr to assign or drop an app's categories.
 *
 * @param project The app's project name.
 * @param cats    A comma-separated list; ignored when @p clear is true.
 * @param clear   Drop the row rather than write one.
 */
void appmgr_cat_request(const char *project, const char *cats, bool clear);

/**
 * @brief Ask AO_AppMgr to install an image arriving on the console.
 *
 * `install src="terminal"`: AO_Log hands AO_AppMgr exactly @p size raw bytes; the
 * install is the same as from a file. @p dst: KFW_TARGET_APP the region,
 * KFW_TARGET_OS the inactive kodeOS slot (AO_Boot switches and resets), or
 * KODE_FLASH_DST_PENDING the mailbox (undecoded). Answered with RECV_READY_SIG,
 * then RECV_DONE_SIG / RECV_FAIL_SIG / RECV_STALL_SIG, plus APP_FLASH_* progress.
 *
 * An image for the region that would evict an app with no copy on the card
 * yet is held back before the wire is taken: that app is copied first, with
 * RECV_WAIT_SIG and APP_FLASH_PROGRESS_SIG at 0 % at once and every second of
 * it, and the ready follows by itself. RECV_AGAIN_SIG ends a stream whose
 * copy the card stayed busy for, and a compressed one whose image evicts an
 * app with no copy that its wire length did not: nothing changed, ask again.
 *
 * An image for the region that evicts anything is held whole in PSRAM and
 * checked as it arrives; nothing is evicted before the wire has ended and the
 * image holds together. The write follows the last `>|ack`, with
 * RECV_WAIT_SIG every second of it, and RECV_DONE_SIG or RECV_FAIL_SIG at its
 * end. No room in PSRAM, a cut wire or an image that does not hold together
 * ends the install with every app in place.
 *
 * @param dst    KFW_TARGET_APP or KFW_TARGET_OS.
 * @param size   Payload length in bytes.
 * @param crc32  What khal_crc32() over the whole payload must equal.
 * @param launch Boot the app as soon as the install verifies (region only).
 * @param src    KODE_CONSOLE_SRC_*: the port the payload follows on.
 * @param name   The image's project name as the host read it, or "" (NULL too):
 *               room is made first, and an app of that name gives its place first.
 * @return false if the request event could not be allocated: no RECV_* signal is
 *         coming, and the caller must not wait for one.
 */
bool appmgr_recv_request(uint8_t dst, uint32_t size, uint32_t crc32,
                         bool launch, uint8_t src, const char *name);

/**
 * @brief Write an image from one source into one destination.
 *
 * The grammar behind `install src= dst=`, and the only way to ask AO_AppMgr to
 * write an image.
 *
 * An install into the region that evicts anything reads its source through
 * first, and gives nothing up unless the image holds together: a file is read
 * again where it lies, a URL is downloaded again and held whole in PSRAM, and
 * the install then reads that copy. No room in PSRAM ends a URL's install
 * with every app in place.
 *
 * @param src_kind  kfw_src_t as a plain integer (kdrv_kfw.h).
 * @param src       File name for fs/sd, URL for http, ignored otherwise.
 * @param dst_kind  kfw_target_t as a plain integer.
 * @param launch    Boot the image once it is written and verified.
 */
void appmgr_image_request(uint8_t src_kind, const char *src,
                          uint8_t dst_kind, bool launch);

/**
 * @brief appmgr_image_request(), asking AO_AppMgr for its verdict.
 *
 * AO_AppMgr posts @p who one APP_REQ_RSP_SIG (AppReqRspEvt) once it has
 * decided: taken (an `https` source as soon as it starts opening, a file on a
 * medium once the medium has opened it, the mailbox at once), busy, missing (no
 * such file on the medium), empty (nothing in the mailbox) or refused. What
 * goes wrong after that, a download that fails, is published as
 * APP_FLASH_FAIL_SIG and says nothing here.
 *
 * @param src_kind kfw_src_t as a plain integer.
 * @param src      File name for fs/sd, URL for http, ignored otherwise.
 * @param dst_kind kfw_target_t as a plain integer.
 * @param launch   Boot the image once it is written and verified.
 * @param who      Where the verdict is posted.
 * @return false when the pool was dry and nothing was posted: no verdict
 *         will come.
 */
bool appmgr_image_ask(uint8_t src_kind, const char *src, uint8_t dst_kind,
                      bool launch, QActive *who);

/**
 * @brief Hold or release a write off a medium between two chunks.
 *
 * Set by AO_TestDot while a station verb times something a flash write would
 * slow down (the pads); the write goes on when it is released.
 *
 * @param on true to hold, false to release.
 */
void appmgr_hold(bool on);

/**
 * @brief Write off a medium without the GUI's gap between chunks.
 *
 * Set by AO_TestDot for the installs it starts, when nobody uses the glass.
 *
 * @param on true for no gap, false for the usual one.
 */
void appmgr_fast(bool on);

/**
 * @brief appmgr_image_ask() for a console command: the install's record names
 *        the port it came on.
 *
 * @param src_kind kfw_src_t as a plain integer.
 * @param src      File name for fs/sd, URL for http, ignored otherwise.
 * @param dst_kind kfw_target_t as a plain integer.
 * @param launch   Boot the image once it is written and verified.
 * @param who      Where the verdict is posted.
 * @param asker    KODE_CONSOLE_SRC_* of the command that asked: once the
 *                 install is taken, its record (`>|install`) goes there, before
 *                 the verdict and again when the install ends.
 * @return false when the pool was dry and nothing was posted: no verdict
 *         will come.
 */
bool appmgr_image_ask_from(uint8_t src_kind, const char *src, uint8_t dst_kind,
                           bool launch, QActive *who, uint8_t asker);

/**
 * @brief Ask AO_AppMgr for the records of the last app install and the last
 *        kodeOS update (`install_info`).
 *
 * AO_AppMgr writes the two `>|install` records to @p asker, then posts @p who
 * one APP_REQ_RSP_SIG, always APP_REQ_TAKEN.
 *
 * @param who   Where the end is posted.
 * @param asker KODE_CONSOLE_SRC_* of the command that asked.
 * @return false when the pool was dry or AO_AppMgr's queue had no room past
 *         KQP_APPMGR_CMD_MARGIN, and nothing was posted: no answer will come.
 */
bool appmgr_install_info_ask(QActive *who, uint8_t asker);

/**
 * @brief appmgr_run_request(), asking AO_AppMgr for its verdict.
 *
 * AO_AppMgr posts @p who one APP_REQ_RSP_SIG: taken when an installed app has
 * that name (the boot request is on its way to AO_Boot), missing when none
 * does, busy when it has work in hand.
 *
 * @param name The installed app's project name.
 * @param who  Where the verdict is posted.
 * @return false when the pool was dry and nothing was posted: no verdict
 *         will come.
 */
bool appmgr_run_ask(const char *name, QActive *who);

/**
 * @brief The event appmgr_image_request() posts, built for a caller that posts it itself.
 * @param src_kind kfw_src_t as a plain integer.
 * @param src      File name for fs/sd, URL for http; NULL for none.
 * @param dst_kind kfw_target_t as a plain integer.
 * @param launch   Boot the image once it is written and verified.
 * @return The event, or NULL when the pool is dry.
 */
QEvt const *appmgr_image_evt(uint8_t src_kind, const char *src,
                             uint8_t dst_kind, bool launch);

/**
 * @brief Ask AO_AppMgr for the first page of the installed apps
 *        (appmgr_list_page(0, who)).
 * @param who The asker; the pages are posted to it alone.
 */
void appmgr_list_request(QActive *who);

/**
 * @brief Ask AO_AppMgr for one page of the installed apps.
 *
 * As AO_Storage's listing: from @p skip, at most KODE_STORAGE_LIST_MAX APP_ENTRY_SIG
 * (with `pos`), then APP_LIST_END_SIG (`more`), posted to @p who alone.
 *
 * @param skip Entries to leave out: the ones earlier pages sent.
 * @param who  The asker.
 */
void appmgr_list_page(uint16_t skip, QActive *who);

/**
 * @brief Ask AO_AppMgr which installed apps an install of @p size bytes would
 *        evict, and whether each already has a copy on the card.
 *
 * Changes nothing. Posted to @p who: up to KODE_APP_EVICT_MAX APP_EVICT_ENTRY_SIG in
 * eviction order (`on_card`: `/sdcard/<name>.bin` exists), then APP_EVICT_END_SIG
 * (`victims`, `fits`). Exact only with @p project. When not idle it answers at once
 * with `busy` set; while a query is open other requests are treated as busy. No
 * answer is guaranteed: keep a deadline. Any task or AO.
 *
 * @param size    Bytes the image takes in the region: the file's size for a raw
 *                image, the header's `image_len` (kfw_hdr_t) for a KFW1 container.
 * @param project The project name the image will carry (its descriptor's), or
 *                NULL or "" if unknown. Cut to KODE_APP_PROJECT_MAX - 1.
 * @param who     The Active Object the answer is posted to. Not NULL.
 * @return false when the request could not be posted - the pool was dry, the
 *         queue was full or @p who was NULL; no answer is coming.
 */
bool appmgr_evict_query(uint32_t size, const char *project, QActive *who);

/**
 * @brief Ask AO_AppMgr where the app named @p project is.
 *
 * One APP_FIND_RSP_SIG (AppFindRspEvt) posted to @p who: an installed app's extent
 * (`offset`, `size`), or else `on_card` for `/sdcard/<project>.bin`. When not idle,
 * `busy` at once; ask again. Any task or AO; keep a deadline of your own.
 *
 * @param project The app's project name. Longer than KODE_APP_PROJECT_MAX - 1
 *                is cut.
 * @param who     The Active Object the answer is posted to. Not NULL.
 * @return false when the request could not be posted - the pool was dry, the
 *         queue was full, or @p project or @p who was NULL; no answer is
 *         coming.
 */
bool appmgr_find_request(const char *project, QActive *who);

/**
 * @brief Ask AO_AppMgr to remove every installed app but @p project.
 *
 * One directory commit, then each image header erased and data folder deleted
 * (appdata_rm_request(), under APPMGR_TIDY_MS each). The files folders are not
 * this request's: in the factory reset, the one caller, AO_Boot's next step,
 * the clear (storage_apps_clear_request()), takes every files folder but the
 * kept app's under its one shared pass budget.
 * One APP_KEEP_ONLY_RSP_SIG to @p who: `status` KODE_OK; KODE_DENIED busy or not
 * installed, KODE_ERROR commit failed (nothing erased either way); `erased` counts
 * removals. A folder not deleted is only logged. Any task or AO; keep a deadline.
 *
 * @param project The one app that stays, "" for none (then never KODE_DENIED for
 *                not installed). Cut to KODE_APP_PROJECT_MAX - 1.
 * @param who     The Active Object the answer is posted to. Not NULL.
 * @return false when the request could not be posted - the pool was dry, the
 *         queue was full, or @p project or @p who was NULL; no answer is
 *         coming.
 */
bool appmgr_keep_only_request(const char *project, QActive *who);

/** @brief How a fetch of an app's data folder ended (AppDataGetRspEvt.why). */
typedef enum {
    APPDATA_GET_OK = 0,   /**< The folder is written.                           */
    APPDATA_GET_BUSY,     /**< AO_AppMgr or AO_Storage was busy with a write.   */
    APPDATA_GET_NAME,     /**< The project cannot name a folder.                */
    APPDATA_GET_FETCH,    /**< app.json did not come: no network, no 200, no
                           *   Content-Length, fewer bytes than it said, or
                           *   silence.                                         */
    APPDATA_GET_JSON,     /**< app.json is longer than KAPP_DATA_JSON_MAX, is
                           *   not what the board reads, or names an icon
                           *   other than icon.k64.                             */
    APPDATA_GET_FULL,     /**< The internal partition has no room for it.       */
    APPDATA_GET_STORE     /**< The folder could not be written.                 */
} appdata_get_why_t;

/** @brief Fetch one app's data folder from a URL (APPDATA_GET_REQ_SIG). */
typedef struct {
    QEvt     super;
    char     project[KDRV_SLOT_PROJECT_MAX]; /**< The app's project name.       */
    char     url[KODE_APPDATA_URL_MAX];      /**< The base URL; the two file
                                              *   names are added to it.        */
    QActive *who;                            /**< Where APPDATA_GET_RSP_SIG is
                                              *   posted.                       */
    bool     install;                        /**< An install of the app follows:
                                              *   the card stays up for it.     */
} AppDataGetReqEvt;

/** @brief How a fetch of one app's data folder ended (APPDATA_GET_RSP_SIG). */
typedef struct {
    QEvt    super;
    char    project[KDRV_SLOT_PROJECT_MAX]; /**< Echoed.                        */
    uint8_t why;                            /**< appdata_get_why_t.             */
    bool    icon;                           /**< The folder holds an icon.      */
} AppDataGetRspEvt;

/**
 * @brief Ask AO_AppMgr to fetch @p project's data folder from @p url and write it.
 *
 * An app's data travels apart from its image and may be on the board before the
 * app is. Two files are read, `<url>app.json` and, when that names an icon,
 * `<url>icon.k64`; both must come with a Content-Length, and they are checked
 * as the folder's own reader checks them before AO_Storage writes the folder
 * (appdata_put_request()), replacing one that was there. An icon that does not
 * come whole, or is neither of the two sizes, costs the icon alone: app.json is
 * written without it, and the answer says the folder holds none. One APPDATA_GET_RSP_SIG
 * to @p who, refusals included: AO_AppMgr does one thing at a time and answers
 * APPDATA_GET_BUSY while it writes an image. Any task or AO.
 *
 * A fetch that began shows like a write: APP_FLASH_PROGRESS_SIG at 0 % at once
 * and again every second while it waits on the network, ended by an unnamed
 * APP_FLASH_DONE_SIG or by APP_FLASH_FAIL_SIG with KFAIL_DATA.
 *
 * A fetch asked with @p install is the first step of an install, and its card
 * is the install's: whatever the fetch's end, neither event goes out. The card
 * stays at 0 %, said again every second, until the next install from a medium
 * or a URL takes it over - its own reports carry it from there, so the glass
 * never empties between the two - or until AO_AppMgr turns to anything else,
 * a refused install and a terminal install included, or KODE_APPMGR_HOLD_MS
 * goes by; then the unnamed APP_FLASH_DONE_SIG ends it. A terminal install
 * raises its own card at its ready. The reports of the install that took the
 * card name no project until its image is read. The answer to the fetch is
 * the same either way.
 *
 * @param project The app's project name, as its image declares it.
 * @param url     The base URL, ending where the file names begin; shorter than
 *                KODE_APPDATA_URL_MAX.
 * @param install true when an install of the app follows the fetch.
 * @param who     The Active Object the answer is posted to. Not NULL.
 * @return KODE_OK when the request is posted and an answer is owed; KODE_ERROR
 *         for a NULL argument or a URL that does not fit; KODE_NO_RESOURCES when
 *         the pool is dry or the queue full. Nothing was posted for the last two.
 */
kode_status_t appmgr_appdata_get_request(const char *project, const char *url,
                                         bool install, QActive *who);

/* ---- AO_Boot: owner of otadata AND the apps boot request ----------------
 * kodeOS lives in `factory` or its OTA slot; apps live in the `apps` region.
 *   1. BOOT_OS_SWITCH_SIG points otadata at the inactive kodeOS slot and resets;
 *      the bootloader marks it PENDING_VERIFY until kdrv_slot_confirm_self(),
 *      and a reset before that goes back to the previous slot.
 *   2. BOOT_APP_RUN_SIG writes a boot request (kdrv_apps_req_set) and resets; the
 *      bootloader marks it TRIED before jumping, so the next reset is kodeOS.
 */
extern QActive * const AO_Boot;     /**< The otadata + apps-bootreq owner AO. */
void Boot_ctor(void);               /**< Construct it; start FIRST of all. */
/**
 * @brief Construct AO_Boot and start it at KODE_PRIO_BOOT, on its own queue and
 *        stack, then register its settings.
 */
void kaos_boot_start(void);

/** @brief How this boot of kodeOS came to be. */
typedef enum {
    KBOOT_COLD,       /**< Power-on or a plain reset; no app request was pending. */
    KBOOT_FROM_APP,   /**< We are back from a user app (the bootloader tried it). */
    KBOOT_UNEXPECTED, /**< otadata held a stale entry on factory; it has been cleared. */
} kboot_reason_t;

/** @brief Why we booted, as AO_Boot worked it out on the way up. */
kboot_reason_t boot_reason(void);

/**
 * @brief What became of the kodeOS slot that is not running, as AO_Boot read
 *        otadata on the way up, before the rescue clears it
 *        (BootStableEvt.other).
 *
 * Running from factory after the rescue took over, the other slot was
 * launched whatever otadata says of it, so it never reads as never launched.
 */
typedef enum {
    KBOOT_OTHER_NEVER_RAN,     /**< Never launched: no switch to it took effect. */
    KBOOT_OTHER_UNCONFIRMED,   /**< Launched and never confirmed itself; the
                                *   bootloader brought the board back.          */
    KBOOT_OTHER_GIVEN_UP       /**< Launched, then given up on after it kept
                                *   crashing.                                   */
} kboot_other_t;

/**
 * @brief How the app before this boot ended.
 *
 * From the chip's reset reason. Clean is every way back that is not panic,
 * watchdog or brownout, the person's own (BOT+LEFT, USB port opening) included.
 */
typedef enum {
    KBOOT_APP_END_NONE,      /**< This boot is not back from an app.            */
    KBOOT_APP_END_CLEAN,     /**< The app left or was left; any other reason.   */
    KBOOT_APP_END_PANIC,     /**< The app panicked, or the CPU locked up.       */
    KBOOT_APP_END_WATCHDOG,  /**< A watchdog ended the app.                     */
    KBOOT_APP_END_BROWNOUT   /**< The supply dipped under the app.              */
} kboot_app_end_t;

/**
 * @brief How the app before this boot ended, as AO_Boot worked it out on the
 *        way up.
 *
 * @return KBOOT_APP_END_NONE when this boot is not back from an app.
 */
kboot_app_end_t boot_app_end(void);

/**
 * @brief How the kodeOS that ran before this boot ended, whichever slot it ran
 *        from.
 *
 * From the chip's reset reason, and only when no app ran in between: a fault
 * after an app is the app's (kboot_app_end_t).
 */
typedef enum {
    KBOOT_OS_END_NONE = 0,   /**< No fault of kodeOS's own before this boot.    */
    KBOOT_OS_END_PANIC,      /**< A panic or a CPU lockup.                      */
    KBOOT_OS_END_WATCHDOG    /**< Any watchdog.                                 */
} kboot_os_end_t;

/**
 * @brief How kodeOS ended before this boot, as AO_Boot worked it out on the
 *        way up.
 *
 * @return KBOOT_OS_END_NONE when no fault of kodeOS's own came before this
 *         boot; always KBOOT_OS_END_NONE in the app role.
 */
kboot_os_end_t boot_os_end(void);

/**
 * @brief Whether the fault before this boot left a core dump of a kodeOS image.
 *
 * Read once, on the way up, and only when boot_os_end() is a fault whose reset
 * boot_dump_explains(): the coredump partition then holds a dump whose ELF
 * SHA-256 is that of a kodeOS image in flash (kdrv_coredump_t.kodeos).
 *
 * @return true when that dump is waiting; false on every other boot, and
 *         always in the app role.
 */
bool boot_os_dump(void);

/**
 * @brief What boot_app_offset() answers when no app ran before this boot.
 *
 * No image sits here: every one starts on a KAPPS_ALIGN page of the apps
 * region, so this word is never an app's offset.
 */
#define KODE_APP_OFFSET_NONE  UINT32_MAX

/**
 * @brief Where, in the apps region, the app that ran before this boot sits.
 *
 * Read once from the bootloader's request; matches AppEntryEvt.offset. Named when
 * the request is TRIED or ARMED (launched); NEW or ALWAYS (refused) name nobody.
 * Independent of boot_reason(); in the app role always KODE_APP_OFFSET_NONE.
 *
 * @return The app's offset in the apps region, or KODE_APP_OFFSET_NONE when
 *         no app ran before this boot.
 */
uint32_t boot_app_offset(void);

/**
 * @brief Classify the end of an app from the boot and the chip's reset reason.
 *
 * Pure, so a table test holds the whole mapping. An unknown reason reads as
 * CLEAN, never PANIC: a false panic would blame a healthy app.
 *
 * @param r      What kind of boot this is.
 * @param reason What the chip says reset it: a KDRV_RESET_ value (kdrv_slot.h),
 *               or any other number.
 * @return KBOOT_APP_END_NONE unless @p r is KBOOT_FROM_APP; then PANIC (panic, CPU
 *         lockup), WATCHDOG (any watchdog), BROWNOUT (brownout, power glitch) or
 *         CLEAN for every other reason.
 */
kboot_app_end_t boot_app_end_of(kboot_reason_t r, int reason);

/**
 * @brief Classify how kodeOS ended before this boot from the chip's reset reason.
 *
 * Pure, so a table test holds the whole mapping. An unknown reason reads as
 * NONE: a false fault would blame a healthy kodeOS.
 *
 * @param reason    What the chip says reset it: a KDRV_RESET_ value (kdrv_slot.h),
 *                  or any other number.
 * @param after_app An app ran before this boot, so the reason is the app's.
 * @return KBOOT_OS_END_NONE when @p after_app; otherwise PANIC (panic, CPU
 *         lockup), WATCHDOG (any watchdog) or NONE for every other reason.
 */
kboot_os_end_t boot_os_end_of(int reason, bool after_app);

/**
 * @brief Whether a core dump can explain a reset of this reason.
 *
 * Pure. The panic handler writes the dump on a panic and on the interrupt and
 * task watchdogs; any other reset leaves the partition as it was.
 *
 * @param reason What the chip says reset it: a KDRV_RESET_ value, or any other number.
 * @return true for KDRV_RESET_PANIC, KDRV_RESET_INT_WDT and KDRV_RESET_TASK_WDT;
 *         false otherwise.
 */
bool boot_dump_explains(int reason);

/**
 * @brief The crashes in a row of the running kodeOS slot, this boot counted.
 *
 * Pure, with boot_os_end_of()'s classes: a panic or watchdog adds one, up to
 * KODE_BOOT_CRASHES_MAX; a brownout or glitch changes nothing; anything else resets
 * the count to none.
 *
 * @param crashes   What was kept for this slot.
 * @param reason    What the chip says reset it: a KDRV_RESET_ value, or any other number.
 * @param after_app An app ran before this boot, so the reason is the app's, not
 *                  kodeOS's, and changes nothing.
 * @return The crashes to keep.
 */
uint32_t boot_crashes_next(uint32_t crashes, int reason, bool after_app);

/**
 * @brief The interface's first frame has reached the glass: a kodeOS update has
 *        shown it works, and confirms itself.
 *
 * Any task or AO, any number of times; it posts and returns. A lost post is
 * covered by AO_Boot's own timer. Does nothing in an app's firmware.
 */
void boot_first_frame(void);

/**
 * @brief Every row of kode_init() has been walked: AO_Boot's counts start.
 *
 * After KODE_BOOT_CONFIRM_MS an update with no first frame confirms itself; after
 * KODE_BOOT_STABLE_MS the crash count resets. Called once by kode_init(), after the
 * rows. Does nothing in an app's firmware.
 */
void boot_system_up(void);

/**
 * @brief The word for an app end, as the log and `boot_info` print it.
 *
 * @param e The class.
 * @return "none", "clean", "panic", "watchdog" or "brownout"; "?" for a value
 *         that is none of them. Never NULL.
 */
const char *boot_app_end_name(kboot_app_end_t e);

/**
 * @brief The word for how kodeOS ended, as the log prints it.
 *
 * @param e The class.
 * @return "none", "panic" or "watchdog"; "?" for a value that is none of them.
 *         Never NULL.
 */
const char *boot_os_end_name(kboot_os_end_t e);

/** @brief Ask AO_Boot to switch kodeOS to its other OTA slot. The board resets. */
void boot_os_switch_request(void);

/**
 * @brief Ask AO_Boot to boot the app extent at @p offset/@p size. The board
 *        resets; the bootloader jumps there directly.
 *
 * @param offset Region-relative offset of the image.
 * @param size   Image length in bytes.
 * @param mode   KBOOT_RUN_ONCE for one boot, then back to kodeOS (launcher,
 *               console). KBOOT_RUN_STICKY survives the USB port's resets, and
 *               is for mailbox adoption only.
 */
void boot_app_run_request(uint32_t offset, uint32_t size,
                          kboot_run_mode_t mode);

/** @brief Ask AO_Boot to log the boot state - what `boot_info` prints. */
void boot_info_request(void);

/**
 * @brief The request that has AO_Boot reset the board (BOOT_EXIT_REQ_SIG); it
 *        does not touch otadata.
 *
 * How an app goes home (kode_sys_exit_to_os()): AO_Boot retires a sticky boot
 * request first (a mailbox install's), so the next boot is kodeOS.
 * @return A static event; never NULL.
 */
QEvt const *boot_exit_evt(void);

/** @brief How a factory reset ends once everything is erased (FactoryResetReqEvt.end). */
typedef enum {
    KBOOT_RESET_RESTART = 0,  /**< The board restarts into the welcome app.     */
    KBOOT_RESET_SHIP          /**< The board waits for the cable to leave for
                               *   KODE_SHIP_UNPLUG_MS, then switches off.      */
} kboot_reset_end_t;

/* What is most likely to fail comes before what cannot be undone. From the
 * wipe on, a step that fails leaves the steps before it done and the settings
 * where they were. */
/** @brief The steps of a factory reset, in order (FactoryResetRspEvt.step). */
typedef enum {
    KBOOT_RESET_STEP_FIND = 0,  /**< Where the welcome app is.                  */
    KBOOT_RESET_STEP_LINK,      /**< The C5 link up.                            */
    KBOOT_RESET_STEP_INSTALL,   /**< The welcome app written from the card.     */
    KBOOT_RESET_STEP_WIPE,      /**< The C5's networks and BLE keys, and this
                                 *   chip's bond store.                         */
    KBOOT_RESET_STEP_APPS,      /**< Every other app removed.                   */
    KBOOT_RESET_STEP_FILES,     /**< Every other app's images and data folders,
                                 *   orphans included, on both media.           */
    KBOOT_RESET_STEP_NVS,       /**< Every other NVS namespace.                 */
    KBOOT_RESET_STEP_REQUEST,   /**< The closing request: the welcome app's boot
                                 *   request or AO_Power's cable arm. Only ever
                                 *   a failure step: all is erased by then.     */
    KBOOT_RESET_STEP_DONE       /**< Everything is erased.                      */
} kboot_reset_step_t;

/**
 * @brief The word for a step of the factory reset, as the console prints it.
 *
 * @param step A kboot_reset_step_t.
 * @return "find", "link", "install", "wipe", "apps", "files", "nvs",
 *         "request" or "done"; "?" for a value that is none of them. Never
 *         NULL.
 */
const char *boot_reset_step_name(uint8_t step);

/**
 * @brief Ask AO_Boot to forget everything the board remembers.
 *
 * Keeps the identity cache, the station lock and the welcome app. Steps, each with
 * a KODE_RESET_*_MS budget: find, link, install the welcome app, wipe the C5 and
 * bonds, remove apps, take every other app's images and data folders off both
 * media (storage_apps_clear_request()), erase NVS. A C5 that will not answer
 * stops the reset before anything is erased. From the wipe on each step
 * erases, and one that fails stops the reset with the steps before it done and
 * the settings kept; the files step asks again for a clear refused for a
 * transfer, inside its budget. Then RESTART writes the welcome app's boot
 * request and restarts at once (no radio park, no clean channel leave); SHIP waits
 * for the cable out KODE_SHIP_UNPLUG_MS, erases NVS again and ships. kodeOS role only.
 *
 * @param end How the reset ends: KBOOT_RESET_RESTART or KBOOT_RESET_SHIP. With no
 *            welcome app, RESTART goes on into kodeOS; SHIP refuses (FIND,
 *            KODE_DENIED, nothing erased) or fails at INSTALL.
 * @param who The Active Object answered with one FACTORY_RESET_RSP_SIG: `step` that
 *            stopped it or DONE, and `status` (success only when KODE_OK). FIND with
 *            KODE_NO_RESOURCES: busy, nothing changed; ask again later. Not NULL.
 * @return false when the request could not be posted - the pool was dry, the
 *         queue was full, @p who was NULL or @p end names no end; no answer
 *         is coming.
 */
bool boot_factory_reset_request(kboot_reset_end_t end, QActive *who);

/**
 * @brief Tell AO_Boot that AO_Radio has done with the C5 for the jump.
 *
 * AO_Radio's answer to radio_park_request(), exactly once per request: the C5
 * is parked and the note left, or AO_Radio gave up on it and no note was left.
 * Either way the jump may go on.
 */
void boot_radio_parked(void);

/**
 * @brief Tell AO_Boot that AO_Net has left the Kode channel for the jump.
 *
 * AO_Net's answer to net_leave_request(), exactly once per request: the
 * replies that could go are out, the client is stopped cleanly (the broker
 * discards the last will) and the mirror's request closed, or there was none.
 * The jump may go on.
 */
void boot_net_left(void);

/**
 * @brief Tell AO_Boot that AO_Log has written what was posted to it before
 *        the leave. AO_Log's answer to log_flush_request(), exactly once.
 *
 * Posted with KQP_BOOT_CMD_MARGIN. A queue too full for it drops the answer,
 * and the leave goes on at its KODE_LEAVE_LOG_MS bound.
 */
void boot_log_flushed(void);

/**
 * @brief Whether a held bottom button is still waiting to reset the board,
 *        and a deferral would still be honoured.
 *
 * False once deferred (capped at KODE_SYS_HOME_DEFER_MAX_MS; no second ask), and
 * always without CONFIG_KODEOS_HOME_HOLD.
 *
 * @return true while the grace is running.
 */
bool boot_home_pending(void);

/**
 * @brief The request for a moment before AO_Boot resets on a held bottom button
 *        (BOOT_HOME_DEFER_SIG).
 *
 * The facade (kode_sys_home_defer()) is what an app calls; this is the event
 * behind it. Ignored unless boot_home_pending() is true.
 * @return A static event; never NULL.
 */
QEvt const *boot_home_defer_evt(void);

/**
 * @brief The request that tells AO_Boot the app is ready to go home (BOOT_HOME_NOW_SIG).
 * @return A static event; never NULL.
 */
QEvt const *boot_home_now_evt(void);

/* ---- AO_Log: owner of the console device --------------------------------
 * The transport, the character echo and the prompt: one device, one owner. klog
 * posts formatted lines here and the reader task posts bytes; nothing else writes
 * to the console, so no lock is needed.
 */
extern QActive * const AO_Log;      /**< The console device owner AO. */
void Log_ctor(void);                /**< Construct it; start EARLY. */
/**
 * @brief Construct AO_Log and start it at KODE_PRIO_LOG, on its own queue and
 *        stack, then register its settings.
 */
void kaos_log_start(void);

/** @brief Start the reader task that feeds AO_Log bytes. Call after QF_run. */
void log_start_reader(void);

/**
 * @brief Ask AO_Log to apply a log level (LOG_LEVEL_SET_SIG).
 *
 * The global default is stored under the `log` key, so it survives the reset that
 * opening the port causes; a value equal to CONFIG_KLOG_DEFAULT_LEVEL erases the
 * key. Per-tag levels are never stored. Applied before AO_Log's next line.
 *
 * @param tag   The tag, copied; NULL for the global default. A tag of
 *              sixteen characters or more is refused by klog, with a line.
 * @param level The minimum level; KODE_LOG_OFF suppresses every log line.
 */
void log_level_request(const char *tag, kode_log_lvl_t level);

/**
 * @brief Ask AO_Log to lend the dock console's pins (the magnetic pads,
 *        GPIO26 and GPIO27), or to take them back.
 *
 * For the pads delivery test's UART. Lend stops the dock's USB console
 * (CONFIG_KHAL_CONSOLE_DOCK) and frees the pins; take back restarts it. Answered
 * with one LOG_DOCK_SIG (LogDockEvt) to @p who; without the dock, KODE_OK at once.
 *
 * @param who  The Active Object answered. Not NULL.
 * @param lend true to lend the pins, false to take them back.
 * @return false when nothing was posted: the pool was dry, AO_Log's queue
 *         was within KQP_CMD_MARGIN, or @p who was NULL.
 */
bool log_dock_lend_request(QActive *who, bool lend);

/**
 * @brief Ask AO_Log to answer AO_Boot once the lines already posted to it are
 *        written to their ports (LOG_FLUSH_REQ_SIG, boot_log_flushed()).
 *
 * The first step of a leave: a line handed to AO_Log before the jump (an
 * install's last record) reaches the Kode channel's and the BLE console's
 * rings before AO_Net and AO_Radio take those ports down. AO_Log writes, it
 * waits for nothing.
 *
 * @return false when nothing was posted: AO_Log's queue was within
 *         KQP_LOG_CMD_MARGIN.
 */
bool log_flush_request(void);

/**
 * @brief Ask AO_Log to show a host the cable port again (LOG_BOUNCE_REQ_SIG).
 *
 * For a cable that came while the P4 slept: each light sleep takes the cable
 * port's pad off the bus, and a host that failed to enumerate it then may have
 * given the port up for good. AO_Log waits KHAL_CONSOLE_FRAME_WAIT_MS for a
 * frame from the host. With none, the pad leaves the bus for
 * KHAL_CONSOLE_OFF_BUS_MS and comes back, which the host takes for a new
 * device; a port that gets frames is left on the bus. Either way AO_Log says
 * so at NOTICE. A request while one runs does nothing. The waits run on the
 * QP tick, so the asker holds the P4 awake.
 *
 * @return false when nothing was posted: AO_Log's queue was within
 *         KQP_LOG_CMD_MARGIN.
 */
bool log_bounce_request(void);

/* ---- AO_Console: the command line ---------------------------------------
 * Owns no hardware. It receives whole lines from AO_Log, parses them
 * run-to-completion, and drives everything else by posting the events those
 * modules already understand.
 */
extern QActive * const AO_Console;  /**< The parser AO. */
void Console_ctor(void);            /**< Construct it; kaos_console_start() calls it. */
/**
 * @brief Construct AO_Console and start it at KODE_PRIO_CONSOLE, on its own queue
 *        and stack.
 */
void kaos_console_start(void);

/**
 * @brief Whether every row of the command table declares its keys legally.
 *
 * A row with more than KCLI_MAX_KEYS keys writes past console_exec()'s value
 * array, and a verb, key or member past KVERB_NAME_MAX, KARG_KEY_NAME_MAX or
 * KARG_MEMBER_NAME_MAX outruns its `help` record. Console_ctor() asserts this
 * before the console takes a line.
 *
 * @return true when every row fits.
 */
bool console_specs_ok(void);

/* ---- AO_LowPower: the board's three states -------------------------------
 * AWAKE, ASLEEP and OFF (kode_lp_state_t). AO_LowPower owns no device: it
 * runs a round of readiness among the owners that joined, and each owner
 * rests its own device on the state it publishes. The calls below that exist
 * without the option are the facade's: with it off they refuse and log.
 */

#if CONFIG_KODE_LOWPOWER
extern QActive * const AO_LowPower;  /**< The low-power AO. */
void LowPower_ctor(void);            /**< Construct it; kaos_lowpower_start() calls it. */
/**
 * @brief Construct, register and start AO_LowPower, before every owner that joins
 *        its rounds, then register its settings.
 */
void kaos_lowpower_start(void);
/** @brief Register its console verbs; kaos_lowpower_start() calls it. */
void kaos_lowpower_register(void);

/**
 * @brief The event lowpower_request() posts, for a door that posts it with its
 *        own margin (kode_sys_power_sleep(), kode_sys_power_off()).
 *
 * @param target The state wanted.
 * @param src    Who asked, for the log.
 * @return A pool event; NULL when the pool is dry.
 */
QEvt const *lowpower_req_evt(kode_lp_state_t target, uint8_t src);
#endif

/**
 * @brief Ask AO_LowPower to take the board to @p target.
 *
 * The request is judged by a round of readiness; a participant that is busy
 * refuses it, and lowpower_last_refusal() says who and why. With the option
 * off it logs a refusal and does nothing.
 *
 * A request for AWAKE gives up a round under way and ends an app's rest
 * (KODE_LP_PART_TAKEN); with the board AWAKE already, STATE(AWAKE) goes out
 * over AWAKE so the owners of that rest restore. AO_Radio asks for it when
 * its sleep sentinel stands down with the bus up.
 *
 * @param target The state wanted.
 * @param src    Who asked, for the log: KODE_CONSOLE_SRC_* for a command.
 */
void lowpower_request(kode_lp_state_t target, uint8_t src);

/* cppcheck-suppress misra-c2012-2.5 ; the public name of a refusal lowpower_request_rest() documents, for a caller to compare with; nothing in the SDK compares with it */
#define KODE_LOWPOWER_WHY_USED  "input: board used" /**< A rest refused as
                                                     *   the board was used
                                                     *   since its last wake:
                                                     *   it is a person's. */

/** @brief The refusal of a rest that yields to another's request waiting to begin
 *         again: it passes within the retry window, so the scheduler may ask again. */
#define KODE_LOWPOWER_WHY_PENDING  "request: request pending"

/** @brief The refusal of a request or a rest asked while a round runs: it
 *         passes by itself when the round ends, so the scheduler may ask
 *         again. */
#define KODE_LOWPOWER_WHY_RUNNING  "request: a round is running"

/**
 * @brief Ask AO_LowPower to put the board back to sleep once an owner's work
 *        is done, unless somebody is using it.
 *
 * For AO_Scheduler, which cannot know who is at the board. AWAKE with no input
 * since the last wake (button, touch, console line not from KODE_CONSOLE_SRC_SCHED,
 * cable), it is lowpower_request(KODE_LP_ASLEEP, @p src); otherwise, or if a person
 * comes during the round, refused with KODE_LOWPOWER_WHY_USED. Answered exactly once:
 * LOWPOWER_STATE_SIG, or LOWPOWER_REFUSED_SIG with @p src. Safe from any task.
 *
 * @param src Who asks, for the log and the answer: KODE_LOWPOWER_SRC_SCHED
 *            for the scheduler.
 * @return true when the request was posted and an answer will follow; false
 *         when no event was left to post it with, or the option is off, and
 *         none will.
 */
bool lowpower_request_rest(uint8_t src);

/**
 * @brief Tell AO_LowPower a console line came in.
 *
 * Restarts the idle time; asleep, it wakes the board (MQTT, BLE or cable wake by
 * @p src); while a round runs, it abandons the round unless it is an order for
 * OFF, so the command the line asks for is not begun on a board about to rest.
 * Buttons and touches need no call. KODE_CONSOLE_SRC_SCHED lines are not input:
 * they abandon a round too, and nothing else. Safe from any task: it posts a
 * static event.
 *
 * @param src The KODE_CONSOLE_SRC_* port the line came on.
 */
void lowpower_input_note(uint8_t src);

/**
 * @brief The last refusal or busy reason a round met.
 * @return "who: why", or "" when none; "not built" in a build without the
 *         option. Valid until the next round; the console reads it from
 *         another task, so a round beginning at that instant can tear it.
 */
const char *lowpower_last_refusal(void);

/* ---- An app's rest, part by part ------------------------------------------
 * An app names the parts it does not use (KODE_LP_PART_*) and AO_LowPower puts
 * them away one at a time, asking each owner alone, while the board stays
 * AWAKE for everything else. The order is fixed: sound, card, touch, screen,
 * panel, radio, CPU; back, the CPU first. A request that asks for what cannot
 * be is refused whole: the radio without the sound in the same request (the
 * amplifier's enable is a line of the C5), the CPU with the glass up or on a
 * cable, a touch as a wake source with the touch at rest, a line of the
 * header that is in use or has an interrupt attached. The panel brings the
 * screen and the touch with it.
 * The sound and the card are put away once and come back at their next use:
 * they are never among the parts held, and asking again asks their owners
 * again. An owner that answers busy is asked again
 * KODE_LOWPOWER_REQUEST_RETRY_MS later, as a requested round asks its own,
 * while that ask falls inside KODE_LOWPOWER_REQUEST_RETRY_WINDOW_MS of the
 * request; busy past it, or silent for KODE_LOWPOWER_PART_STEP_MS, it ends
 * the request there. An owner with no room for the AWAKE that brings its
 * part back is busy the same way, and its part stays held until it has it.
 *
 * With KODE_LP_PART_CPU the QP tick stops and the awake lock goes, as in
 * ASLEEP: no Active Object counts time until a wake. AO_LowPower keeps the
 * minute it keeps asleep: it reads the charger, counts off_after and serves
 * the owners' times. Any button, a console line, an MQTT message, a request
 * to AO_LowPower, a cable, the cell at its cut, an owner's time and what the
 * request names (a touch, a line of the expansion header, a time) end the CPU
 * part alone; the other parts stay away until the request to end.
 *
 * Each request is answered once, with LOWPOWER_PART_SIG (ANSWER). The same
 * signal says, unasked, that a wake ended the CPU part (WOKE) and that the
 * board has every part for a state of its own (TAKEN). A task hears no event
 * and reads the same in lowpower_part_last().
 *
 * A round of the board that an owner may refuse asks the owners of the
 * devices held at rest last, each with its own copy of the round, and takes
 * the rest (TAKEN) only when every other owner is ready. Given up before
 * that, it tells AWAKE to the owners it did ask and to nobody else, and the
 * rest is as it was, less the CPU part, which the round's clock ended. An
 * order for OFF, and a round begun while a rest is being arranged, take the
 * rest at once and are published as any round. A request for AWAKE takes it
 * whenever it comes (lowpower_request()).
 */

/** @brief What lowpower_part_req_evt() asks for. */
typedef struct {
    uint8_t  parts;          /**< The KODE_LP_PART_* to put away; unused when @c end. */
    bool     end;            /**< true: bring every part back.                  */
    bool     wake_touch;     /**< A touch ends the CPU part.                    */
    bool     wake_level;     /**< The level of @c wake_pin that ends it.        */
    uint8_t  wake_pin;       /**< A position of the expansion header; 0 for none. */
    uint32_t wake_after_ms;  /**< A time that ends the CPU part; 0 for none.    */
} lowpower_part_req_t;

/** @brief How the facade's last request for parts ended, and what is at rest now. */
typedef struct {
    uint16_t answers;   /**< The facade's requests answered since the boot; it wraps. */
    uint8_t  rc;        /**< The last of those answers' kode_status_t.       */
    uint8_t  parts;     /**< The KODE_LP_PART_* held at rest now.            */
    bool     open;      /**< A request, anybody's, is being arranged: another
                         *   is refused until it is answered.                */
} lowpower_part_last_t;

#ifdef CONFIG_KODE_LOWPOWER
/**
 * @brief The event that asks AO_LowPower for parts, for a door that posts it
 *        with its own margin (LOWPOWER_PART_REQ_SIG).
 *
 * @param req What is asked; NULL makes no event.
 * @param src Who asks, for the log and the answer.
 * @return The event, to post to AO_LowPower; NULL when the pool had none.
 */
QEvt const *lowpower_part_req_evt(const lowpower_part_req_t *req, uint8_t src);
#endif

/**
 * @brief How the facade's last request for parts ended, and the parts at rest now.
 *
 * A plain read of one word, from any thread. AO_LowPower writes it just
 * before it publishes LOWPOWER_PART_SIG. Only the answers to requests with
 * the source KODE_LOWPOWER_SRC_APP are counted, so a task waiting for its own
 * never takes the console's for it; a request refused because another is
 * being arranged is answered on the bus and counted nowhere. Without
 * CONFIG_KODE_LOWPOWER it is all zero.
 *
 * @param out Filled; all zero before the first answer.
 */
void lowpower_part_last(lowpower_part_last_t *out);

/**
 * @brief Why the last request for parts was refused, "part: why".
 *
 * @return The text; "" when the last one stood. Read from another task, so a
 *         request answered at that instant can tear it.
 */
const char *lowpower_part_why(void);

#if CONFIG_KODE_LOWPOWER
/** @brief What `lowpower_info` prints of AO_LowPower itself. */
typedef struct {
    uint8_t  state;          /**< The kode_lp_state_t now.                          */
    uint8_t  cause;          /**< The kode_lp_cause_t of the last change of state.  */
    uint32_t for_s;          /**< Seconds in the state.                             */
    uint32_t sleep_after_s;  /**< The idle time before ASLEEP; 0 is never.          */
    uint32_t off_after_s;    /**< The time asleep before OFF; 0 is never.          */
    uint32_t wakes_bot;      /**< Wakes from ASLEEP by BOT.                         */
    uint32_t wakes_ble;      /**< Wakes from ASLEEP by a line on BLE.               */
    uint32_t wakes_mqtt;     /**< Wakes from ASLEEP by the Kode channel.            */
    uint32_t wakes_timer;    /**< Wakes from ASLEEP for an owner's time, dark
                              *   wakes included.                             */
    uint8_t  parts;          /**< The KODE_LP_PART_* an app's rest has put away.    */
    const char *part_why;    /**< Why the last request for parts was refused,
                              *   whoever asked; "" when it stood.            */
} lowpower_info_t;

/**
 * @brief AO_LowPower's state and counters, for `lowpower_info`.
 *
 * Read from another task, a word at a time: a change of state at that instant
 * can leave the seconds one state behind. Counters are since boot.
 *
 * @param out Receives them; untouched when NULL.
 */
void lowpower_info_get(lowpower_info_t *out);

/** @brief The bytes of the summary's fixed part, before the samples. */
#define KODE_LOWPOWER_LAST_HEAD_BYTES  32U
/** @brief The bytes of one sample. */
#define KODE_LOWPOWER_LAST_SAMPLE_BYTES 8U

/** @brief One gauge reading taken at a minute of a rest. */
typedef struct {
    uint32_t t_s;   /**< Seconds from the start of the rest.                      */
    int16_t  ma;    /**< The cell's current, into it positive (PowerEvt).         */
    uint16_t mv;    /**< The cell's voltage.                                      */
} lowpower_sample_t;

/**
 * @brief The summary of the last rest, the record kept under the store's `lp_last`.
 *
 * The totals are those of the rest and not of the boot: the light sleeps and
 * the C5's wakes are counted from the rest's start. Written as it stands, so
 * the layout is the store's; @c version tells a record of another layout.
 */
typedef struct {
    uint8_t  version;       /**< KODE_LOWPOWER_LAST_VERSION.                          */
    uint8_t  end_cause;     /**< The kode_lp_cause_t that ended the rest, or
                             *   KODE_LOWPOWER_LAST_OPEN when none was written.       */
    uint8_t  slept_pct;     /**< The share of the rest spent in light sleep, 0..100.  */
    uint8_t  count;         /**< Samples held, at most KODE_LOWPOWER_LAST_SAMPLES.    */
    uint8_t  next;          /**< The slot the next sample takes; the oldest sample
                             *   once the ring is full.                               */
    uint8_t  reserved[3];   /**< Zero.                                                */
    uint32_t start_s;       /**< The wall clock when the rest began, in Unix seconds;
                             *   0 when the clock was not set.                        */
    uint32_t duration_s;    /**< How long the rest had lasted at the last write.      */
    uint32_t sleeps;        /**< Light sleeps entered and left in it.                 */
    uint32_t wakes_c5;      /**< Wakes of the P4 by the C5's line in it.              */
    uint32_t wakes_tx;      /**< Wakes of the P4 by its own traffic for the C5.       */
    uint32_t deaf;          /**< Wakes the C5 never answered.                         */
    lowpower_sample_t samples[KODE_LOWPOWER_LAST_SAMPLES]; /**< The ring.             */
} lowpower_last_t;

_Static_assert(sizeof(lowpower_sample_t) == KODE_LOWPOWER_LAST_SAMPLE_BYTES,
               "a sample has no padding: the store holds it as it stands");
_Static_assert(sizeof(lowpower_last_t) == (KODE_LOWPOWER_LAST_HEAD_BYTES
                   + (KODE_LOWPOWER_LAST_SAMPLES * KODE_LOWPOWER_LAST_SAMPLE_BYTES)),
               "the summary has no padding: the store holds it as it stands");

/**
 * @brief Read the summary of the last rest from the store.
 *
 * Safe from any task: the store hands over a whole record or none. A record
 * of another layout (version or size) reads as none.
 *
 * @param out Receives the summary; written only when true is returned.
 * @return true when a summary was there; false for none, a record of another
 *         layout or a NULL @p out.
 */
bool lowpower_last_read(lowpower_last_t *out);

/**
 * @brief The @p i-th sample of a summary, oldest first.
 *
 * @param l The summary.
 * @param i The place in the order, 0 the oldest.
 * @return The sample, or NULL past the last one.
 */
const lowpower_sample_t *lowpower_last_sample(const lowpower_last_t *l, uint8_t i);

/**
 * @brief Join the rounds of readiness.
 *
 * Once, from the owner's initial transition; it then subscribes to
 * LOWPOWER_ROUND_SIG and LOWPOWER_STATE_SIG. It rests its device on a round and
 * answers exactly once; restores on STATE(AWAKE), idempotently (it may repeat);
 * ignores KODE_LP_DARK; arms no QTimeEvt on ASLEEP (the tick is stopped): work
 * due asleep is timed with khal_time_us() and given with lowpower_wake_at().
 *
 * @param ao   The participant's Active Object.
 * @param name Short name for the log and for `lowpower_info`.
 * @return The participant's id; KODE_LOWPOWER_WHO_NONE when the table
 *         (KODE_LOWPOWER_PARTICIPANTS) is full.
 */
uint8_t lowpower_join(QActive *ao, const char *name);

/**
 * @brief Join the rounds like lowpower_join(), and take part in dark wakes.
 *
 * A dark wake (from one of these owners' lowpower_wake_at() times) runs the tick
 * for them alone. On STATE(KODE_LP_DARK) restore as for AWAKE, work, then call
 * lowpower_dark_done() once; when all are done, or after KODE_LOWPOWER_DARK_MAX_MS,
 * a round for ASLEEP goes to them alone. A busy or silent owner, BOT, a console
 * line, a broker message or a cable turns it into a full AWAKE.
 *
 * @param ao   The participant's Active Object.
 * @param name Short name for the log and for `lowpower_info`.
 * @return The participant's id; KODE_LOWPOWER_WHO_NONE when the table is full.
 */
uint8_t lowpower_join_dark(QActive *ao, const char *name);

/**
 * @brief Say that the owner's work in a dark wake is finished (posts
 *        LOWPOWER_DARK_DONE_SIG).
 *
 * Once for each LOWPOWER_STATE_SIG with state KODE_LP_DARK. Outside a dark
 * wake it is dropped. Safe from any task.
 *
 * @param who The id lowpower_join_dark() gave.
 */
void lowpower_dark_done(uint8_t who);

/**
 * @brief Say when the owner's work next needs the board awake (posts
 *        LOWPOWER_WAKE_AT_SIG).
 *
 * Before answering a round for ASLEEP (also taken while asleep). AO_LowPower wakes
 * at the earliest time given (KODE_LP_CAUSE_TIMER), a dark wake for a dark-wake owner;
 * a past time wakes at once. Times are forgotten at each round and wake, so say it
 * every round; a dark wake forgets only dark-wake owners' times.
 *
 * @param who    The id lowpower_join() gave.
 * @param due_us khal_time_us() when the work is due; 0 asks for nothing.
 * @return true when the note is on its way; false when no event was left to
 *         carry it, and the owner should answer the round busy.
 */
bool lowpower_wake_at(uint8_t who, uint64_t due_us);

/**
 * @brief Answer a round of readiness (posts LOWPOWER_READY_SIG).
 *
 * Exactly once per round the owner hears, ready or busy; a second answer, or
 * one for an earlier round, is dropped. Ready means the work in hand is
 * finished and the device is at rest.
 *
 * @param who   The id lowpower_join() gave.
 * @param round LowPowerRoundEvt::round of the round answered.
 * @param busy  true to refuse the state change.
 * @param why   Why, at most KODE_LOWPOWER_WHY_MAX - 1 characters; NULL for none.
 */
void lowpower_ready(uint8_t who, uint32_t round, bool busy, const char *why);

/**
 * @brief Tell AO_Radio that AO_Net has closed its sessions for an OFF round.
 *
 * AO_Radio answers its own part of the round only after this, so no session is
 * cut by the power-off. Safe from any task: it posts.
 *
 * @param round LowPowerRoundEvt::round of the OFF round AO_Net answered.
 */
void radio_net_left(uint32_t round);

/**
 * @brief Say whether AO_Net takes part in the rounds, so an OFF round knows
 *        whether to wait for radio_net_left().
 *
 * AO_Net calls it from its initial transition once joined; without it AO_Radio
 * does not wait. Call it only from an initial transition, before any round.
 *
 * @param expected true when AO_Net will answer rounds and call
 *                 radio_net_left().
 */
void radio_lp_expect_net(bool expected);

/**
 * @brief The last wake note the C5 sentinel reported, for `lowpower_info`.
 *
 * @param out Receives a copy of the note (its QEvt header is not set).
 * @return false when no wake has been noted since boot. The console reads it
 *         from another task, so a note arriving at that instant can tear it.
 */
bool radio_sleep_last_note(RadioSleepNoteEvt *out);
#endif

/* ---- AO_Scheduler: entries that fire at a cron minute --------------------
 * One table, three owners (SCHED_BY_*): an entry is a name, five cron fields on
 * the UTC epoch clock, and work (a console line as source SCHED, or an event to an
 * AO). The built-in `mqtt` entry always holds the first slot; the console may
 * retime or switch it off. CONFIG_KODE_SCHEDULER (kodeOS only): off, the calls
 * refuse and log. Runs at KODE_PRIO_SCHEDULER, taking KODE_PRIO_USER_HIGH's level.
 *
 * Every request is answered by post: SCHED_ENTRY_SIG*, then SCHED_END_SIG with
 * KODE_OK, KODE_DENIED and a reason ("args", "name", "when", "cmd", "fields",
 * "range", "step", "syntax", "never", "full", "owner", "unknown", "memory"), or
 * KODE_ERROR "partial" with the count delivered (KODE_SCHED_END_MARGIN is kept).
 *
 * With CONFIG_KODE_LOWPOWER it joins the rounds: it gives the earliest entry
 * minute as a wake time, and after a timer wake's work asks lowpower_request_rest().
 * An entry still running at its minute is skipped. Nothing is posted before
 * sched_system_up(). `mqtt` minutes go to AO_Net (net_check_at()), a dark wake.
 */

#define KODE_SCHED_MQTT_NAME     "mqtt"           /**< The built-in entry's name, reserved. */
#define KODE_SCHED_MQTT_DEFAULT  "*/15 * * * *"   /**< Its time on a board with nothing stored. */
#define KODE_SCHED_WHEN_OFF      "off"            /**< The console's word for "remove this" and "switch `mqtt` off". */

/** @brief Who made an entry, and so who may change it. */
typedef enum {
    SCHED_BY_CONSOLE = 0,   /**< The console verb: stored across a reset.       */
    SCHED_BY_CODE,          /**< An app's call: made again by it at each boot.  */
    SCHED_BY_BUILTIN        /**< `mqtt`: stored its time or its being off.      */
} sched_owner_t;

#if CONFIG_KODE_SCHEDULER
extern QActive * const AO_Scheduler;   /**< The scheduler AO. */
void Scheduler_ctor(void);             /**< Construct it; kaos_scheduler_start() calls it. */
/** @brief Construct, register and start AO_Scheduler. */
void kaos_scheduler_start(void);
/** @brief Register its console verbs; kaos_scheduler_start() calls it. */
void kaos_scheduler_register(void);

/**
 * @brief Every AO has its queue: AO_Scheduler may post to them. Posts
 *        SCHED_UP_SIG, a static event.
 *
 * kode_init()'s call, once, after the last AO started. A refused post is logged.
 */
void sched_system_up(void);
#endif

/**
 * @brief Set an entry of the console: a name, a time, a line to run.
 *
 * Stored in kodeOS; in an app the entry lives in RAM until the next reset.
 * @p when "off" removes the entry, or switches `mqtt` off (whose @p cmd
 * must be NULL or empty). Answered with the entry, then the end; the end alone
 * when it is gone. Safe from any task.
 *
 * @param who  Who is answered; NULL for nobody.
 * @param name The entry's name, at most KODE_SCHED_NAME_MAX characters.
 * @param when Five cron fields, or "off".
 * @param cmd  The console line, shorter than KODE_SCHED_CMD_MAX.
 * @return true when the request was posted and, with @p who, an answer
 *         follows; false when no event was left to carry it, AO_Scheduler's
 *         queue had fewer than KODE_SCHED_REQ_MARGIN slots free, or the
 *         option is off.
 */
bool sched_request_set(QActive *who, const char *name, const char *when,
                       const char *cmd);

/**
 * @brief Set an entry of code: an event posted to @p target at each match.
 *
 * Not stored: the code makes it again at every boot. The event is a
 * SchedFireEvt with signal @p sig. Answered as sched_request_set().
 *
 * @param who    Who is answered; NULL for nobody.
 * @param name   The entry's name.
 * @param when   Five cron fields.
 * @param target The AO each fire is posted to.
 * @param sig    The signal of that event.
 * @return true when the request was posted; false when no event was left,
 *         AO_Scheduler's queue had fewer than KODE_SCHED_REQ_MARGIN slots
 *         free, or the option is off.
 */
bool sched_request_set_ao(QActive *who, const char *name, const char *when,
                          QActive *target, enum_t sig);

/**
 * @brief Remove an entry of code.
 *
 * Another door's entry, and `mqtt`, answer "owner"; the console removes its
 * own with sched_request_set() and "off". Answered with the end alone.
 *
 * @param who  Who is answered; NULL for nobody.
 * @param name The entry's name.
 * @return true when the request was posted; false when @p name is NULL, no
 *         event was left, AO_Scheduler's queue had fewer than
 *         KODE_SCHED_REQ_MARGIN slots free, or the option is off.
 */
bool sched_request_remove(QActive *who, const char *name);

/**
 * @brief List one entry or all of them.
 *
 * One SCHED_ENTRY_SIG per entry in table order (`mqtt` first), then the end.
 * A list of everything is KODE_OK even when empty; a name that is not in
 * the table is "unknown".
 *
 * @param who  Who is answered; a list with nobody to hear it is refused.
 * @param name The entry, or NULL for every one.
 * @return true when the request was posted; false when @p who is NULL, no
 *         event was left, AO_Scheduler's queue had fewer than
 *         KODE_SCHED_REQ_MARGIN slots free, or the option is off.
 */
bool sched_request_list(QActive *who, const char *name);

/**
 * @brief The console has answered the line AO_Scheduler gave it (`>ok` or
 *        `>err`): the next one may go. Posts SCHED_LINE_DONE_SIG.
 *
 * Safe from any task; with no line out it runs nothing. It carries no name, so a
 * late answer is taken for the line now out. A refused post is logged.
 */
void sched_line_done(void);

/**
 * @brief The console was busy when AO_Scheduler's line arrived: it was not taken.
 *        AO_Scheduler gives it again every KODE_SCHED_RETRY_MS until taken or
 *        KODE_SCHED_WORK_BOUND_MS pass. Posts SCHED_LINE_BUSY_SIG.
 *
 * AO_Console calls it instead of refusing a SCHED line as busy. Safe from any
 * task. A refused post is logged.
 */
void sched_line_busy(void);

/**
 * @brief AO_Net made the check it was given the time of: AO_Scheduler gives it
 *        the next. Posts SCHED_CHECK_DONE_SIG.
 *
 * AO_Net's call, after the dwell of a dark wake, or at once when it had
 * nothing to wake or the board was awake. Safe from any task. Without
 * CONFIG_KODE_SCHEDULER it does nothing.
 *
 * @param passed_s The time (Unix seconds) the check was given for.
 */
void sched_check_done(int64_t passed_s);

/* ---- AO_TestDot: the E5 final test ---------------------------------------
 * CONFIG_KODE_TEST_DOT (kodeOS only). Dormant, holding nothing, until a station
 * verb arrives on the cable; the first wakes it (J3 rail, camera, station I2C).
 * `test component=all` is the run, `test_dot_end` gives everything back. Runs at
 * KODE_PRIO_TEST_DOT, taking KODE_PRIO_USER_LOW's level. The LVGL owner draws its
 * screens (TEST_DOT_SCREEN_REQ_SIG) and answers test_dot_screen_done().
 */
#if CONFIG_KODE_TEST_DOT
extern QActive * const AO_TestDot;   /**< The E5 final test's AO. */
void TestDot_ctor(void);             /**< Construct it; kaos_testdot_start() calls it. */
/** @brief Construct AO_TestDot, register its verbs and start it, dormant. */
void kaos_testdot_start(void);
/** @brief Register its console verbs; kaos_testdot_start() calls it. */
void kaos_test_dot_register(void);

/**
 * @brief Hand the console's `test component=all` to AO_TestDot.
 *
 * The console's call, from its `test` handler, with the command in flight and
 * its owner set to the station's verbs: the run's records and its end come
 * back to the console like any station verb's. A request that cannot be
 * posted closes the command with `>err code=5 msg=test`.
 */
void test_dot_run_request(void);

/**
 * @brief Whether a run is going: from `test component=all` until its end.
 *
 * For the console's `factory_reset`, refused `busy` while a run goes. Read
 * from another task, so it can be one step late.
 *
 * @return true while a run goes.
 */
bool test_dot_busy(void);

/**
 * @brief Whether a station's pass runs: from its first verb to `test_dot_end`
 *        (or its idle bound), as AO_TestDot tells AO_Radio and AO_Net.
 *
 * What a row does differently for the station reads this, so a Kode with no
 * station behaves as it always has. Read from other AOs, so it can be one
 * step late.
 *
 * @return true while a pass runs.
 */
bool test_dot_session(void);

/**
 * @brief The screen host has @p kind on the panel: posts
 *        TEST_DOT_SCREEN_DONE_SIG to AO_TestDot.
 *
 * The LVGL owner's answer to TEST_DOT_SCREEN_REQ_SIG, once the frame that
 * shows it is flushed. A late answer, for a request no longer waited on, is
 * ignored: the request's number tells it from the one waited on now.
 *
 * @param kind TEST_DOT_SCR_* or TEST_DOT_PAT_*, as the request named it.
 * @param seq  The request's @c seq, echoed.
 */
void test_dot_screen_done(uint8_t kind, uint8_t seq);

/**
 * @brief The console has sent the blob TEST_DOT_LEND_SIG lent it and reads
 *        it no more: posts TEST_DOT_BACK_SIG to AO_TestDot.
 */
void test_dot_blob_back(void);
#endif

/* AO_Gui is not here: it lives in kgui and uses the app's public API. The console
 * reaches it by publishing GUI_DUMP_REQ_SIG, so nothing here links against it.
 */

#ifdef __cplusplus
}
#endif

#endif /* KAOS_H_ */
