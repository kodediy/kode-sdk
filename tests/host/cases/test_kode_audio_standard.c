/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_audio_standard.c
 * @brief The standard layer's sound: WAV files, tones and the settings by name.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <unistd.h>

#include "unity.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "qpc.h"
#include "Mockkdrv_es8311.h"
#include "Mockkdrv_slot.h"

#include "ao_spy.h"
#include "fake_khal_worker.h"
#include "fakes.h"
#include "kaos.h"
#include "kbsp_owners.h"
#include "kdrv_es8311.h"
#include "kdrv_storage.h"
#include "kes_fields.h"
#include "khal_once.h"
#include "khal_sync.h"
#include "khal_system.h"
#include "kode.h"
#include "kode_entry.h"
#include "kode_file.h"
#include "kode_sys.h"
#include "kode_sys_internal.h"
#include "kode_sys_priv.h"
#include "kqp.h"
#include "ktone.h"
#include "kwav.h"
#include "qf_support.h"

#define TEST_STACK_BYTES 8192U        /**< Stack of the second task, bytes.                           */
#define TEST_TASK_PRIO 1U              /**< Priority of the second task.                               */
#define TEST_WAIT_MS 4000U             /**< The longest a case waits for the player, ms.               */
#define TEST_CAP_FRAMES 64000U         /**< The most frames the capture holds.                         */
#define TEST_FILE_BYTES 140000U        /**< The most bytes of a WAV file a case builds.                */
#define TEST_CHUNK_FRAMES 4800U        /**< Frames in one chunk the player writes: 100 ms.             */
#define TEST_WRITE_FRAMES 960U         /**< Frames in one write to the stream: 20 ms.                  */
#define TEST_TWO_CHUNKS 7000U          /**< Frames of the shortest file that spans two chunks.         */
#define TEST_TWO_WINDOWS 20000U        /**< Frames of a file that spans two windows of the file read.  */
#define TEST_LONG_FRAMES 30000U        /**< Frames of a file the player can be stopped inside.         */
#define TEST_SEED_A 11U                /**< Pattern seed of one file a case tells apart.               */
#define TEST_SEED_B 5003U              /**< Pattern seed of the other.                                 */
#define TEST_VOLUME_PCT 30U            /**< A volume a case sets, percent.                             */
#define TEST_TONE_AMP 25U              /**< The tone's peak the layer makes, percent.                  */
#define TEST_FULL_SCALE 32767          /**< The peak of a full-scale sample.                           */
#define TEST_PERCENT 100               /**< Percent in the whole.                                      */
#define TEST_TONE_AMP_Q15 ((int16_t)((((int32_t)TEST_TONE_AMP) * TEST_FULL_SCALE) / TEST_PERCENT)) /**< The peak, out of 32768. */
#define TEST_TONE_HZ 1000U             /**< A tone's frequency, Hz.                                    */
#define TEST_TONE_HZ_B 1500U           /**< Another tone's.                                            */
#define TEST_TONE_MS 300U              /**< A tone that spans three chunks, ms.                        */
#define TEST_SHORT_TONE_MS 100U        /**< A tone of one chunk, ms.                                   */
#define TEST_LONG_TONE_MS 1000U        /**< A tone a stop can end, ms.                                 */
#define TEST_TONES 3U                  /**< Tones a loop plays back to back.                           */
#define TEST_CYCLE_MS 500U             /**< A tone whose cycles a case counts, ms.                     */
#define TEST_MS_PER_S 1000U            /**< Milliseconds in a second.                                  */
#define TEST_CYCLE_SLACK 1U            /**< Cycles a count may miss at the ends of a tone: 2 Hz at 500 ms. */
#define TEST_PEAK_SLACK 1              /**< LSB a tone's peak may round by.                            */
#define TEST_LIST_BYTES 7U             /**< Payload of the LIST chunk, pad byte not counted.           */
#define TEST_BIG_LIST_BYTES 40000U     /**< Bytes of a LIST chunk longer than the first read window.   */
#define TEST_MEET_TICKS 5U             /**< Ticks the writer waits for the player to meet its lock.    */
#define TEST_OTHER_BYTES 70000U        /**< Bytes the other task writes: three parts of the file layer. */
#define TEST_RIFF_HEADER 12U           /**< Bytes of the RIFF header: a tag, a size and the WAVE tag.  */
#define TEST_CHUNK_HEADER 8U           /**< Bytes of a chunk's header.                                 */
#define TEST_FMT_BODY 16U              /**< Bytes of the format chunk's body.                          */
#define TEST_SEED_REC 9001U            /**< Pattern seed of the recording AO_Audio brings back.        */
#define TEST_FRAMES_PER_MS 48U         /**< Frames in a millisecond.                                   */
#define TEST_FRAME_BYTES 2U            /**< Bytes of a frame.                                          */
#define TEST_BYTE_BITS 8U              /**< Bits of a byte.                                            */
#define TEST_BYTE_MASK 0xFFU           /**< A byte's mask.                                             */
#define TEST_HIGH_PRIO 20U             /**< A priority above every background task.                    */
#define TEST_BUSY_NAPS 3U              /**< Naps a recorder sleeps while the codec is held.            */
#define TEST_STOP_LOOP 64U             /**< Stops a caller looping on record_stop makes.               */
#define TEST_SET_LOOP 64U              /**< Sets a caller looping on a setting makes.                  */
#define TEST_HOLD_MAX 256U             /**< Most pool blocks the dry-pool case holds.                  */
#define TEST_DRY_FROM 2U               /**< The read of a recording a case takes the event blocks at.  */
#define TEST_DRY_AGAIN 3U              /**< The read another stop comes at, between the two.           */
#define TEST_DRY_READS 4U              /**< The read it gives them back at.                            */
#define TEST_REC_MS 20U                /**< A short recording, ms.                                     */
#define TEST_REC_TINY_MS 10U           /**< A shorter one.                                             */
#define TEST_REC_LONG_MS 100U          /**< A recording that does not end by itself in a case, ms.     */
#define TEST_REC_FULL_MS 500U          /**< A recording a case lets run to its end, ms.                */
#define TEST_ELAPSED_MS 30U            /**< Time a recording has run when its status is read, ms.      */
#define TEST_PAST_END_MS 5000U         /**< Time well past a recording's end, ms.                      */
#define TEST_PARTIAL_FRAMES 1000U      /**< Frames a stopped recording holds.                          */
#define TEST_KEPT_SOUNDS 8U           /**< Sounds the layer keeps the first window of.                 */
#define TEST_KEPT_NAME_BYTES 24U      /**< Bytes of a kept sound's name in a case.                    */
#define TEST_SHORT_FRAMES 240U         /**< Frames a short second recording brings.                    */
#define TEST_SAMPLES_FRAMES 960U       /**< Frames of the caller's own buffer in the samples cases.    */
#define TEST_SAMPLES_SENTINEL ((int16_t)-1) /**< What a frame the recording never wrote still holds.   */
#define TEST_DATA_SIZE_OFF 40U         /**< Where a WAV header says how many bytes of samples follow.  */
#define TEST_RELEASE_MS 300U           /**< How long a helper leaves a parked player, ms.              */
#define TEST_SAMPLES_ROOM 240U         /**< Room in a buffer smaller than the time asked.              */

/* Stand-ins only record: an assertion in the player's task would end the wrong thread. */
/** @brief What the settle hook has seen and been told to do. */
static const char *s_fault;                   /**< A thing a stand-in could not do.            */
static bool        s_answer_audio;            /**< AO_Audio answers (false: it never does).    */
static kode_status_t s_open_rc;               /**< What a stream open answers.                 */
static kode_status_t s_write_rc;              /**< What a stream write answers.                */
static uint32_t    s_opens;                   /**< Stream opens answered.                      */
static uint32_t    s_closes;                  /**< Stream closes answered.                     */
static kdrv_es8311_info_t s_info;             /**< What the codec says it is set to.           */
static uint32_t    s_stream_now;              /**< The driver's number of its open stream; 0: none. */
static uint32_t    s_stream_serial;           /**< The number of the stream it opened last.    */
static kode_status_t s_mic_open_rc;           /**< What the reader's open answers.             */
static uint32_t    s_mic_now;                 /**< The number of the recording that runs; 0: none. */
static uint32_t    s_mic_serial;              /**< The number of the recording opened last.    */
static uint32_t    s_mic_opens;               /**< Readers opened.                             */
static uint32_t    s_mic_closes;              /**< Reader closes answered.                     */
static bool        s_mic_dry;                 /**< A close finds no event to ask with.         */
static bool        s_stop_ok;                 /**< What a stop made from a hook returned.       */
static uint32_t    s_mic_give;                /**< Frames a recording brings in all.           */
static uint32_t    s_mic_held;                /**< Frames not read yet when it is closed.      */
static uint32_t    s_mic_left;                /**< Frames it still brings: no limit until its close. */
static uint32_t    s_mic_steal_at;            /**< The read that finds another recording opened; 0: none. */
static uint32_t    s_mic_pos;                 /**< Frames this recording has brought.          */
static uint32_t    s_mic_reads;               /**< Reads of this recording.                    */
static uint32_t    s_mic_most;                /**< The most frames one read asked for.         */
static uint32_t    s_mic_ms;                  /**< The wait the last read was given.           */
static kode_status_t s_mic_end_rc;            /**< What a read with nothing left to bring says. */
static uint32_t    s_mic_park_at;             /**< The read the recorder parks in; 0: none.    */
static void      (*s_mic_hook)(void);         /**< Run inside each read, before its frames; NULL: nothing. */
static void      (*s_mic_shut_hook)(void);    /**< Run as the microphone is closed; NULL: nothing. */
static void      (*s_mic_open_hook)(void);    /**< Run as the microphone opens, before its answer; NULL: nothing. */
static void      (*s_store_hook)(void);       /**< Run before storage answers a request; NULL: nothing. */
static uint32_t    s_store_waits;             /**< Requests storage has been handed.           */
static uint32_t    s_take_max;                /**< Frames one stream write takes at most.      */
static uint32_t    s_last_ms;                 /**< The wait the last stream write was given.   */
static uint8_t     s_last_channels;           /**< The channels the last stream write named.   */

/** @brief The capture: every frame the stream was given, in order. */
static int16_t  s_cap[TEST_CAP_FRAMES];
static uint32_t s_cap_n;                      /**< Frames captured.                            */
static bool     s_cap_off;                    /**< The capture only counts: a long sound.      */
static uint32_t s_seen;                       /**< Frames the stream was given, kept or not.   */
static uint32_t s_writes;                     /**< Stream write calls seen.                    */
static uint32_t s_drops;                      /**< Stream drops seen.                          */
static uint32_t s_drop_at;                    /**< Frames captured when the last drop came.    */
static uint32_t s_park_at;                    /**< The write call the player parks in; 0: none. */
static SemaphoreHandle_t s_gate;              /**< The parked player waits on it.              */
static SemaphoreHandle_t s_parked;            /**< Given when the player parks.                */
static atomic_bool       s_is_parked;         /**< The player waits on the gate.               */

/** @brief The WAV file a case builds. */
static uint8_t s_file[TEST_FILE_BYTES];

/* ---- The WAV builder ------------------------------------------------------- */

/** @brief What a file is made of. */
typedef struct {
    uint32_t rate;      /**< The format chunk's rate.                          */
    uint16_t channels;  /**< Its channels.                                     */
    uint16_t bits;      /**< Its sample width.                                 */
    uint16_t format;    /**< Its format tag: 1 is PCM.                         */
    uint32_t list_bytes;/**< Payload of a LIST chunk (padded to even) before the data; 0: none. */
    uint32_t declared;  /**< The data chunk's size field, bytes.               */
    uint32_t present;   /**< Sample bytes the file really holds.               */
    uint32_t seed;      /**< The sample pattern's seed.                        */
} wav_t;

/** @brief Sample @p i of the pattern @p seed. */
static int16_t smp(uint32_t seed, uint32_t i)
{
    return (int16_t)((int32_t)((seed + (i * 37U)) % 60001U) - 30000);
}

/** @brief Write @p v into @p out, @p n bytes, low first. */
static void put_le(uint8_t *out, uint32_t v, uint32_t n)
{
    for ( uint32_t i = 0U; i < n; i++ )
    {
        out[i] = (uint8_t)((v >> (8U * i)) & 0xFFU);
    }
}

/** @brief A plain file of @p frames frames of pattern @p seed: 48 kHz, mono, 16-bit PCM. */
static wav_t wav_plain(uint32_t seed, uint32_t frames)
{
    const wav_t w = { 48000U, 1U, 16U, 1U, 0U, frames * 2U, frames * 2U, seed };

    return w;
}

/** @brief Build @p w in s_file. @return Its length. */
static uint32_t wav_build(const wav_t *w)
{
    uint32_t pos = TEST_RIFF_HEADER;

    (void)memset(s_file, 0, sizeof(s_file));
    (void)memcpy(&s_file[0], "RIFF", 4U);
    (void)memcpy(&s_file[8], "WAVE", 4U);
    (void)memcpy(&s_file[pos], "fmt ", 4U);
    put_le(&s_file[pos + 4U], TEST_FMT_BODY, 4U);
    put_le(&s_file[pos + 8U], w->format, 2U);
    put_le(&s_file[pos + 10U], w->channels, 2U);
    put_le(&s_file[pos + 12U], w->rate, 4U);
    put_le(&s_file[pos + 16U], w->rate * w->channels * (w->bits / 8U), 4U);
    put_le(&s_file[pos + 20U], w->channels * (w->bits / 8U), 2U);
    put_le(&s_file[pos + 22U], w->bits, 2U);
    pos += TEST_CHUNK_HEADER + TEST_FMT_BODY;
    if ( 0U != w->list_bytes )
    {
        (void)memcpy(&s_file[pos], "LIST", 4U);
        put_le(&s_file[pos + 4U], w->list_bytes, 4U);
        (void)memset(&s_file[pos + TEST_CHUNK_HEADER], 'x', w->list_bytes);
        pos += TEST_CHUNK_HEADER + w->list_bytes + (w->list_bytes % 2U);
    }
    (void)memcpy(&s_file[pos], "data", 4U);
    put_le(&s_file[pos + 4U], w->declared, 4U);
    pos += TEST_CHUNK_HEADER;
    for ( uint32_t i = 0U; i < w->present; i++ )
    {
        const uint16_t s = (uint16_t)smp(w->seed, i / 2U);

        s_file[pos + i] = (uint8_t)(s >> ((i % 2U) * 8U));
    }
    pos += w->present;
    put_le(&s_file[4], pos - TEST_CHUNK_HEADER, 4U);
    return pos;
}

/** @brief Put @p w on the internal volume as @p name. */
static void put_wav(const char *name, const wav_t *w)
{
    fake_media_put_fs_path(name, s_file, wav_build(w));
    /* Written behind the driver's back: say so, as a write through it does. */
    kdrv_storage_touch();
}

/** @brief Whether capture frames from @p at are pattern @p seed from frame @p from, @p n of them. */
static bool cap_is(uint32_t at, uint32_t seed, uint32_t from, uint32_t n)
{
    bool same = ((at + n) <= s_cap_n);

    for ( uint32_t i = 0U; same && (i < n); i++ )
    {
        same = (smp(seed, from + i) == s_cap[at + i]);
    }
    return same;
}

/* ---- AO_Storage and AO_Audio, by hand ---------------------------------------- */

/** @brief Drop what sits, undispatched, in @p ao's queue. */
static void drain(QActive *ao)
{
    const QEvt *e;

    while ( (NULL != ao->eQueue) && (xQueueReceive(ao->eQueue, &e, 0U) == pdTRUE) )
    {
        QF_gc(e);
    }
}

/** @brief Let AO_Storage answer what is queued, and its worker. */
static void storage_settle(void)
{
    (void)qf_support_pump(AO_Storage, 8U);
    while ( fake_khal_worker_run_next_for("storage_sd") )
    {
        (void)qf_support_pump(AO_Storage, 8U);
    }
}

/** @brief Answer a buffer request: its outcome, its tag, its waiter. */
static void buf_answer(const AudioBufEvt *q, kode_status_t rc)
{
    if ( NULL != q->rc )
    {
        *q->rc = (uint32_t)rc;
    }
    if ( NULL != q->ack )
    {
        *q->ack = q->gen;
        /* The semaphore is NULL on the host, where the extended layer never made one. */
        khal_sem_signal(q->done);
    }
}

/** @brief Apply a setting's value to the codec's info. */
static void setting_apply(uint16_t field, int32_t value)
{
    if ( (uint16_t)KDRV_ES_VOL == field )
    {
        s_info.volume = (uint8_t)value;
    }
    else if ( (uint16_t)KDRV_ES_MIC_DB == field )
    {
        s_info.mic_db = (uint8_t)value;
    }
    else if ( (uint16_t)KDRV_ES_OUT_MUTE == field )
    {
        s_info.mute = (0 != value);
    }
    else
    {
        s_fault = "a field the layer never writes";
    }
}

/** @brief AO_Audio opening the reader: the driver numbers its recording. */
static void mic_open_answer(const AudioBufEvt *q)
{
    s_mic_opens++;
    if ( NULL != s_mic_open_hook )
    {
        void (* const hook)(void) = s_mic_open_hook;

        s_mic_open_hook = NULL;
        hook();
    }
    if ( KODE_OK == s_mic_open_rc )
    {
        s_mic_serial++;
        s_mic_now   = s_mic_serial;
        s_mic_pos   = 0U;
        s_mic_reads = 0U;
        s_mic_left  = UINT32_MAX;
        if ( NULL != q->got )
        {
            *q->got = s_mic_serial;
        }
    }
    buf_answer(q, s_mic_open_rc);
}

/** @brief AO_Audio, by hand: everything queued is answered. */
static void audio_answer(void)
{
    const QEvt *e = NULL;

    while ( s_answer_audio && (xQueueReceive(AO_Audio->eQueue, &e, 0U) == pdTRUE) )
    {
        switch ( e->sig )
        {
        case AUDIO_STREAM_OPEN_REQ_SIG:
            s_opens++;
            if ( KODE_OK == s_open_rc )
            {
                /* The driver numbers the stream AO_Audio opens. */
                s_stream_serial++;
                s_stream_now = s_stream_serial;
            }
            /* cppcheck-suppress misra-c2012-11.3 ; the signal says which event this is */
            buf_answer((const AudioBufEvt *)e, s_open_rc);
            break;
        case AUDIO_STREAM_CLOSE_REQ_SIG:
            s_closes++;
            s_stream_now = 0U;
            /* cppcheck-suppress misra-c2012-11.3 ; the signal says which event this is */
            buf_answer((const AudioBufEvt *)e, KODE_OK);
            break;
        case AUDIO_MIC_OPEN_REQ_SIG:
            /* cppcheck-suppress misra-c2012-11.3 ; the signal says which event this is */
            mic_open_answer((const AudioBufEvt *)e);
            break;
        case AUDIO_MIC_CLOSE_REQ_SIG: {
            kode_status_t rc = KODE_OK;

            if ( s_mic_dry )
            {
                rc = KODE_NO_RESOURCES;   /* it was never asked */
            }
            else
            {
                if ( 0U == s_mic_now )
                {
                    rc = KODE_DENIED;   /* it had ended by itself */
                }
                s_mic_closes++;
                s_mic_now  = 0U;
                s_mic_left = s_mic_held;
                if ( NULL != s_mic_shut_hook )
                {
                    s_mic_shut_hook();
                }
            }
            /* cppcheck-suppress misra-c2012-11.3 ; the signal says which event this is */
            buf_answer((const AudioBufEvt *)e, rc);
            break;
        }
        case AUDIO_SETTING_REQ_SIG: {
            /* cppcheck-suppress misra-c2012-11.3 ; the signal says which event this is */
            const uint16_t field = ((const AudioSettingReqEvt *)e)->field;

            setting_apply(field, audio_setting_take(field));
            break;
        }
        case AUDIO_INFO_REQ_SIG: {
            /* cppcheck-suppress misra-c2012-11.3 ; the signal says which event this is */
            const AudioInfoReqEvt *const q = (const AudioInfoReqEvt *)e;

            /* cppcheck-suppress misra-c2012-11.5 ; the request lends a kdrv_es8311_info_t */
            *(kdrv_es8311_info_t *)q->out = s_info;
            *q->ack = q->gen;
            khal_sem_signal(q->done);
            break;
        }
        default:
            s_fault = "a request the layer never posts here";
            break;
        }
        QF_gc(e);
    }
}

/** @brief Which stream the codec has open, as the stand-in's opens and closes left it. */
static uint32_t on_stream_id(int ncalls)
{
    (void)ncalls;
    return s_stream_now;
}

static void settle(void);

/** @brief Arm the hook for the next wait of a sys call. */
static void settle_arm(void)
{
    fake_sem_wait_hook(&settle);
}

static atomic_bool s_release_on_wait;  /**< The next wait lets a parked player go, and gives it time to meet a lock. */

static void gate_open(void);

/** @brief Inside a wait: answer storage and the speaker, and stay armed. */
static void settle(void)
{
    if ( atomic_exchange(&s_release_on_wait, false) )
    {
        gate_open();
        vTaskDelay(TEST_MEET_TICKS);
    }
    if ( (NULL != AO_Storage->eQueue) && (0U < uxQueueMessagesWaiting(AO_Storage->eQueue)) )
    {
        s_store_waits++;
        if ( NULL != s_store_hook )
        {
            s_store_hook();
        }
    }
    storage_settle();
    audio_answer();
    settle_arm();
}

/** @brief The stream write of the codec: capture the frames, and park when told to. */
static kode_status_t on_stream_write(uint32_t id, const int16_t *frames, size_t n,
                                     uint8_t channels, uint32_t ms, size_t *taken, int calls)
{
    (void)calls;
    if ( id != s_stream_now )
    {
        s_fault = "a write for a stream that is not the one open";
    }
    s_writes++;
    s_last_ms       = ms;
    s_last_channels = channels;
    if ( s_cap_off && (KODE_OK == s_write_rc) )
    {
        s_seen += (uint32_t)n;
        *taken  = n;
        return KODE_OK;
    }
    if ( (1U != channels) || (NULL == frames) || ((s_cap_n + n) > TEST_CAP_FRAMES) )
    {
        s_fault = "a write that is not mono frames within the capture";
        return KODE_DENIED;
    }
    if ( (KODE_OK == s_write_rc) && (s_take_max < n) )
    {
        /* A ring with room for part of it: that part goes in, and the wait runs out. */
        (void)memcpy(&s_cap[s_cap_n], frames, s_take_max * sizeof(int16_t));
        s_cap_n += s_take_max;
        *taken   = s_take_max;
        return KODE_TIMEOUT;
    }
    if ( KODE_OK == s_write_rc )
    {
        (void)memcpy(&s_cap[s_cap_n], frames, n * sizeof(int16_t));
        s_cap_n += (uint32_t)n;
        *taken   = n;
    }
    else
    {
        *taken = 0U;
    }
    if ( (0U != s_park_at) && (s_writes == s_park_at) )
    {
        atomic_store(&s_is_parked, true);
        (void)xSemaphoreGive(s_parked);
        (void)xSemaphoreTake(s_gate, pdMS_TO_TICKS(TEST_WAIT_MS));
        atomic_store(&s_is_parked, false);
    }
    return s_write_rc;
}

/** @brief The stream drop of the codec: note where in the capture it came. */
static kode_status_t on_stream_drop(uint32_t id, uint32_t ms, int calls)
{
    (void)ms;
    (void)calls;
    if ( id != s_stream_now )
    {
        s_fault = "a drop for a stream that is not the one open";
    }
    s_drops++;
    s_drop_at = s_cap_n;
    return KODE_OK;
}

/** @brief Whether a recording runs, as the stand-in's opens and closes left it. */
static bool on_mic_on(uint32_t id, int ncalls)
{
    (void)ncalls;
    return (0U != id) && (s_mic_now == id);
}

/** @brief Which recording was opened last, as the stand-in's opens left it. */
static uint32_t on_mic_id(int ncalls)
{
    (void)ncalls;
    return s_mic_serial;
}

/** @brief A read of the reader: the next frames of the pattern, and then s_mic_end_rc; a closed one hands out what it
 *         held and is then denied. */
static kode_status_t on_mic_read(uint32_t id, int16_t *frames, size_t n, uint32_t ms, size_t *got,
                                 int calls)
{
    uint32_t      give = 0U;
    kode_status_t rc   = KODE_OK;

    (void)calls;
    s_mic_reads++;
    s_mic_ms = ms;
    if ( s_mic_most < (uint32_t)n )
    {
        s_mic_most = (uint32_t)n;
    }
    if ( NULL != s_mic_hook )
    {
        s_mic_hook();
    }
    if ( (0U != s_mic_park_at) && (s_mic_reads == s_mic_park_at) )
    {
        atomic_store(&s_is_parked, true);
        (void)xSemaphoreGive(s_parked);
        (void)xSemaphoreTake(s_gate, pdMS_TO_TICKS(TEST_WAIT_MS));
        atomic_store(&s_is_parked, false);
    }
    if ( (0U != s_mic_steal_at) && (s_mic_reads == s_mic_steal_at) )
    {
        /* This one ended by itself, and an Active Object opened the next before the read. */
        s_mic_steal_at = 0U;
        s_mic_serial++;
        s_mic_now = s_mic_serial;
    }
    if ( (0U == id) || (id != s_mic_serial) )
    {
        rc = KODE_ERROR;   /* another recording has been opened since */
    }
    else
    {
        give = s_mic_give - s_mic_pos;
        if ( give > s_mic_left )
        {
            give = s_mic_left;
        }
        if ( give > (uint32_t)n )
        {
            give = (uint32_t)n;
        }
        for ( uint32_t f = 0U; f < give; f++ )
        {
            frames[f] = smp(TEST_SEED_REC, s_mic_pos + f);
        }
        s_mic_pos += give;
        if ( UINT32_MAX != s_mic_left )
        {
            s_mic_left -= give;
        }
        if ( (give < (uint32_t)n) && (UINT32_MAX != s_mic_left) )
        {
            rc = KODE_DENIED;   /* closed */
        }
        else if ( give < (uint32_t)n )
        {
            rc = s_mic_end_rc;
        }
        else
        {
            /* All of them. */
        }
    }
    *got = give;
    return rc;
}

/** @brief Let a parked player go. */
static void gate_open(void)
{
    if ( atomic_load(&s_is_parked) )
    {
        (void)xSemaphoreGive(s_gate);
    }
}

static void yield_release(void);

/** @brief The clock hook that lets the task under test wait on the player: release it, yield, stay armed. */
static void yield_release(void)
{
    gate_open();
    vTaskDelay(1U);
    fake_time_delay_hook(&yield_release);
}

/** @brief Wait, bounded, until the background player has ended. */
static void wait_idle(void)
{
    for ( uint32_t i = 0U; (pdMS_TO_TICKS(TEST_WAIT_MS) > i) && kode_audio_is_playing(); i++ )
    {
        vTaskDelay(1U);
    }
}

/** @brief Wait, bounded, until the player is parked. @return true when it is. */
static bool wait_parked(void)
{
    return xSemaphoreTake(s_parked, pdMS_TO_TICKS(TEST_WAIT_MS)) == pdTRUE;
}

/** @brief Let any player of an earlier case end. */
static void player_end(void)
{
    s_park_at     = 0U;
    s_mic_park_at = 0U;
    gate_open();
    fake_time_delay_hook(&yield_release);
    (void)kode_audio_play_stop();
    (void)kode_audio_record_stop();
    fake_time_delay_hook(NULL);
    wait_idle();
}

/** @brief Put a clean sound world together: storage, a speaker that answers, an empty capture. */
static void audio_fresh(void)
{
    /* The locks are made on the first call of the binary: make them real ones. */
    fake_mutex_real(true);
    atomic_store(&kode_sys_init_once.state, KHAL_ONCE_DONE);
    Audio_ctor();
    if ( NULL == s_gate )
    {
        s_gate   = xSemaphoreCreateBinary();
        s_parked = xSemaphoreCreateBinary();
    }
    player_end();

    Mockkdrv_es8311_Init();
    kdrv_es8311_stream_write_StubWithCallback(&on_stream_write);
    kdrv_es8311_stream_id_StubWithCallback(&on_stream_id);
    kdrv_es8311_stream_drop_StubWithCallback(&on_stream_drop);
    kdrv_es8311_mic_on_StubWithCallback(&on_mic_on);
    kdrv_es8311_mic_read_StubWithCallback(&on_mic_read);
    kdrv_es8311_mic_id_StubWithCallback(&on_mic_id);
    (void)kdrv_storage_close();
    qf_support_init();
    (void)ao_spy();
    ao_spy_drain();
    qf_support_reap_timers();
    Storage_ctor();
    qf_support_give_queue(AO_Storage);
    AO_Storage->prio  = KODE_PRIO_STORAGE;
    AO_Storage->pthre = KODE_PRIO_STORAGE;
    QASM_INIT(AO_Storage, (void *)0, 0U);
    kbsp_release(KBSP_RES_SDMMC, AO_Storage);
    kbsp_release(KBSP_RES_FATFS, AO_Storage);
    qf_support_give_queue(AO_Audio);
    drain(AO_Storage);
    drain(AO_Audio);

    fake_media_reset();
    kdrv_storage_touch();
    fake_sem_reset();
    fake_time_reset();
    while ( xSemaphoreTake(s_gate, 0U) == pdTRUE )
    {
    }
    while ( xSemaphoreTake(s_parked, 0U) == pdTRUE )
    {
    }
    atomic_store(&s_is_parked, false);
    atomic_store(&s_release_on_wait, false);
    s_fault        = NULL;
    s_answer_audio = true;
    s_open_rc      = KODE_OK;
    s_write_rc     = KODE_OK;
    s_stream_now   = 0U;
    s_mic_open_rc  = KODE_OK;
    s_mic_now      = 0U;
    s_mic_opens    = 0U;
    s_mic_closes   = 0U;
    s_mic_give     = UINT32_MAX;
    s_mic_held     = 0U;
    s_mic_left     = UINT32_MAX;
    s_mic_steal_at = 0U;
    s_mic_open_hook = NULL;
    s_mic_dry      = false;
    s_mic_pos      = 0U;
    s_mic_reads    = 0U;
    s_mic_most     = 0U;
    s_mic_ms       = 0U;
    s_mic_end_rc   = KODE_DENIED;
    s_mic_park_at  = 0U;
    s_mic_hook     = NULL;
    s_take_max     = UINT32_MAX;
    s_last_ms      = 0U;
    s_last_channels = 0U;
    s_opens        = 0U;
    s_closes       = 0U;
    s_cap_off      = false;
    s_seen         = 0U;
    s_cap_n        = 0U;
    s_writes       = 0U;
    s_drops        = 0U;
    s_drop_at      = 0U;
    s_park_at      = 0U;
    s_mic_shut_hook = NULL;
    s_store_hook   = NULL;
    s_store_waits  = 0U;
    (void)memset(&s_info, 0, sizeof(s_info));
    s_info.present = true;
    s_info.rate    = KWAV_RATE_HZ;
    settle_arm();
}

/** @brief Fail the case if a stand-in saw something it could not do. */
static void fault_verdict(void)
{
    if ( NULL != s_fault )
    {
        TEST_FAIL_MESSAGE(s_fault);
    }
}

/** @brief The case is over: the player ends, nothing is hooked any more. */
static void audio_done(void)
{
    player_end();
    fault_verdict();
    fake_sem_wait_hook(NULL);
    drain(AO_Audio);
}

/* ---- The blocking play ------------------------------------------------------- */

TEST_CASE("a 48 kHz mono WAV with a LIST chunk plays its exact samples through the stream",
          "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, TEST_TWO_CHUNKS);

    audio_fresh();
    w.list_bytes = TEST_LIST_BYTES;
    put_wav("a.wav", &w);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_TWO_CHUNKS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_TWO_CHUNKS));
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    audio_done();
}

TEST_CASE("a WAV longer than one read window plays every sample once", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_B, TEST_TWO_WINDOWS);

    audio_fresh();
    put_wav("b.wav", &w);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/b.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_TWO_WINDOWS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_B, 0U, TEST_TWO_WINDOWS));
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    audio_done();
}

TEST_CASE("a path with another case on the volume plays", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    put_wav("c.wav", &w);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("FLASH/c.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_CHUNK_FRAMES, s_cap_n);
    audio_done();
}

/* ---- What it refuses --------------------------------------------------------- */

/** @brief Expect the file @p name, just put on the volume, to be refused with @p text and nothing streamed. */
static void expect_refused(const char *name, const char *text)
{
    char path[KODE_FILE_PATH_MAX];

    (void)snprintf(path, sizeof(path), "flash/%s", name);
    TEST_ASSERT_FALSE(kode_audio_play(path));
    TEST_ASSERT_EQUAL_STRING(text, kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_start(path));
    TEST_ASSERT_EQUAL_STRING(text, kode_error());
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(0U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, s_cap_n);
}

TEST_CASE("a 44.1 kHz WAV is refused with its rate", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    w.rate = 44100U;
    put_wav("r.wav", &w);
    expect_refused("r.wav", "flash/r.wav: 44100 Hz; only 48000 Hz plays");
    audio_done();
}

TEST_CASE("a stereo WAV is refused", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    w.channels = 2U;
    put_wav("s.wav", &w);
    expect_refused("s.wav", "flash/s.wav: stereo; only mono plays");
    audio_done();
}

TEST_CASE("an 8-bit WAV is refused", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    w.bits = 8U;
    put_wav("e.wav", &w);
    expect_refused("e.wav", "flash/e.wav: 8-bit; only 16-bit plays");
    audio_done();
}

TEST_CASE("a WAV that is not plain PCM is refused", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    w.format = 3U;
    put_wav("f.wav", &w);
    expect_refused("f.wav", "flash/f.wav: not plain PCM; only 16-bit PCM plays");
    audio_done();
}

TEST_CASE("a file that is not a WAV, a stub and an empty file are refused", "[kode_audio_standard]")
{
    static const char junk[] = "this is certainly not a RIFF file, however long it is made to be";
    static const char stub[] = "RIFF";

    audio_fresh();
    fake_media_put_fs_path("g.wav", junk, sizeof(junk));
    fake_media_put_fs_path("t.wav", stub, sizeof(stub) - 1U);
    fake_media_put_fs_path("z.wav", junk, 0U);
    expect_refused("g.wav", "flash/g.wav: not a WAV");
    expect_refused("t.wav", "flash/t.wav: not a WAV");
    expect_refused("z.wav", "flash/z.wav: not a WAV");
    audio_done();
}

TEST_CASE("an mp3 is refused by its name, whatever it holds", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    put_wav("m.mp3", &w);
    put_wav("M.MP3", &w);
    expect_refused("m.mp3", "MP3 is not supported yet; use a 48 kHz mono WAV");
    expect_refused("M.MP3", "MP3 is not supported yet; use a 48 kHz mono WAV");
    audio_done();
}

TEST_CASE("a missing file, a folder and a bad path are refused with the file layer's words",
          "[kode_audio_standard]")
{
    audio_fresh();
    fake_media_put_fs_dir("d");
    expect_refused("none.wav", "flash/none.wav: no such file");
    expect_refused("d", "flash/d: it is a folder");
    TEST_ASSERT_FALSE(kode_audio_play("/flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("bad path '/flash/a.wav': start with sd/, flash/ or data/", kode_error());
    TEST_ASSERT_FALSE(kode_audio_play(NULL));
    TEST_ASSERT_EQUAL_STRING("bad path '(null)': start with sd/, flash/ or data/", kode_error());
    audio_done();
}

/* ---- A file that is not what its header says ---------------------------------- */

TEST_CASE("a file shorter than its header says plays what is there and ends", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, 3000U);

    audio_fresh();
    w.declared = 10000U * 2U;
    put_wav("short.wav", &w);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/short.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(3000U, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, 3000U));
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    audio_done();
}

TEST_CASE("a file shorter than its header says, past the first read window, ends at the file", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_B, TEST_TWO_WINDOWS + 5000U);

    audio_fresh();
    w.declared = 60000U * 2U;
    put_wav("long.wav", &w);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/long.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_TWO_WINDOWS + 5000U, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_B, 0U, TEST_TWO_WINDOWS + 5000U));
    audio_done();
}

TEST_CASE("an odd trailing byte is dropped", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, 500U);

    audio_fresh();
    w.declared = (500U * 2U) + 1U;
    w.present  = (500U * 2U) + 1U;
    put_wav("odd.wav", &w);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/odd.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(500U, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, 500U));

    w.declared = 500U * 2U;
    put_wav("odd2.wav", &w);
    s_cap_n = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/odd2.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(500U, s_cap_n);

    w.declared = 2000U;
    put_wav("odd3.wav", &w);
    s_cap_n = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/odd3.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(500U, s_cap_n);
    audio_done();
}

/* ---- The speaker says no ------------------------------------------------------- */

TEST_CASE("a speaker held by another stream is busy past the bound, and nothing is lost", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_play("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    TEST_ASSERT_TRUE(kode_sys_time_ms() >= KODE_AUDIO_BUSY_MS);
    TEST_ASSERT_FALSE(kode_audio_play_start("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(0U, s_cap_n);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());

    /* The speaker is free again. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_CHUNK_FRAMES, s_cap_n);
    audio_done();
}

TEST_CASE("a speaker that never answers is reported, and the claim is given back", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);

    s_answer_audio = false;
    TEST_ASSERT_FALSE(kode_audio_play("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("the speaker did not answer", kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_start("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("the speaker did not answer", kode_error());
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    drain(AO_Audio);

    s_answer_audio = true;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    audio_done();
}

TEST_CASE("a write the speaker does not take ends the sound and closes the stream", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_TWO_CHUNKS);

    audio_fresh();
    put_wav("a.wav", &w);

    s_write_rc = KODE_TIMEOUT;
    TEST_ASSERT_FALSE(kode_audio_play("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("the speaker did not answer", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_writes);
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    audio_done();
}

/* ---- The background play --------------------------------------------------------- */

TEST_CASE("play_start plays in the background; stop ends it and closes the stream", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);

    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(wait_parked());
    TEST_ASSERT_TRUE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, s_closes);

    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_stop(), kode_error());
    fake_time_delay_hook(NULL);
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_WRITE_FRAMES));

    /* The next play works. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES + TEST_LONG_FRAMES, s_cap_n);
    audio_done();
}

TEST_CASE("a background play that is left alone plays to its end and frees the speaker", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_B, TEST_TWO_WINDOWS);

    audio_fresh();
    put_wav("b.wav", &w);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/b.wav"), kode_error());
    wait_idle();
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(TEST_TWO_WINDOWS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_B, 0U, TEST_TWO_WINDOWS));
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_stop(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/b.wav"), kode_error());
    audio_done();
}

TEST_CASE("stop with nothing playing is true", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_stop(), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_closes);
    audio_done();
}

TEST_CASE("a play_start while a sound plays hands it to the player at once: one stream, the old sound dropped",
          "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);
    const wav_t b = wav_plain(TEST_SEED_B, TEST_TWO_WINDOWS);

    audio_fresh();
    put_wav("a.wav", &a);
    put_wav("b.wav", &b);

    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    s_park_at = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/b.wav"), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "the call waited for the player");
    TEST_ASSERT_TRUE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, s_closes);
    gate_open();
    wait_idle();

    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(1U, s_drops);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES, s_drop_at);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES + TEST_TWO_WINDOWS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_WRITE_FRAMES));
    TEST_ASSERT_TRUE(cap_is(TEST_WRITE_FRAMES, TEST_SEED_B, 0U, TEST_TWO_WINDOWS));
    audio_done();
}

TEST_CASE("a sound handed and not yet taken is replaced by the next one asked", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);
    const wav_t b = wav_plain(TEST_SEED_A, TEST_TWO_CHUNKS);
    const wav_t c = wav_plain(TEST_SEED_B, TEST_TWO_CHUNKS);

    audio_fresh();
    put_wav("a.wav", &a);
    put_wav("b.wav", &b);
    put_wav("c.wav", &c);

    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    s_park_at = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/b.wav"), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/c.wav"), kode_error());
    gate_open();
    wait_idle();

    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(1U, s_drops);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES + TEST_TWO_CHUNKS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_WRITE_FRAMES));
    TEST_ASSERT_TRUE(cap_is(TEST_WRITE_FRAMES, TEST_SEED_B, 0U, TEST_TWO_CHUNKS));
    audio_done();
}

TEST_CASE("a play_start of a bad file while a sound plays fails and the sound is stopped", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &a);

    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    s_park_at = 0U;
    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_FALSE(kode_audio_play_start("flash/none.wav"));
    fake_time_delay_hook(NULL);
    TEST_ASSERT_EQUAL_STRING("flash/none.wav: no such file", kode_error());
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(0U, s_drops);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES, s_cap_n);
    audio_done();
}

TEST_CASE("a stop after a sound was handed ends the player and plays neither", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);
    const wav_t b = wav_plain(TEST_SEED_B, TEST_TWO_CHUNKS);

    audio_fresh();
    put_wav("a.wav", &a);
    put_wav("b.wav", &b);

    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    s_park_at = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/b.wav"), kode_error());
    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_stop(), kode_error());
    fake_time_delay_hook(NULL);

    TEST_ASSERT_FALSE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(0U, s_drops);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES, s_cap_n);

    /* The next play_start opens a stream of its own. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/b.wav"), kode_error());
    wait_idle();
    TEST_ASSERT_EQUAL_UINT32(2U, s_opens);
    TEST_ASSERT_TRUE(cap_is(TEST_WRITE_FRAMES, TEST_SEED_B, 0U, TEST_TWO_CHUNKS));
    audio_done();
}

static bool s_tail_started;  /**< What the play_start asked while a sound's tail played answered. */

/** @brief The clock hook the player meets while the last sound's tail plays: the next sound is asked. */
static void tail_start(void)
{
    s_tail_started = kode_audio_play_start("flash/b.wav");
}

TEST_CASE("a sound asked while the last one's tail still plays goes on the same stream", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_TWO_CHUNKS);
    const wav_t b = wav_plain(TEST_SEED_B, TEST_TWO_CHUNKS);

    audio_fresh();
    put_wav("a.wav", &a);
    put_wav("b.wav", &b);

    s_tail_started = false;
    fake_time_delay_hook(&tail_start);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    wait_idle();
    fake_time_delay_hook(NULL);

    TEST_ASSERT_TRUE(s_tail_started);
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(1U, s_drops);
    TEST_ASSERT_EQUAL_UINT32(TEST_TWO_CHUNKS, s_drop_at);
    TEST_ASSERT_EQUAL_UINT32(2U * TEST_TWO_CHUNKS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_TWO_CHUNKS));
    TEST_ASSERT_TRUE(cap_is(TEST_TWO_CHUNKS, TEST_SEED_B, 0U, TEST_TWO_CHUNKS));
    audio_done();
}

TEST_CASE("a sound played again reads no file: its first window is kept", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_SHORT_FRAMES);
    uint32_t    waits;

    audio_fresh();
    put_wav("a.wav", &a);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    waits   = s_store_waits;
    s_cap_n = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(waits, s_store_waits, "storage was asked nothing");
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_SHORT_FRAMES));

    s_cap_n = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    wait_idle();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(waits, s_store_waits, "nor for the background play");
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_SHORT_FRAMES));
    audio_done();
}

TEST_CASE("a sound kept is read again once a file was written", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_SHORT_FRAMES);
    const wav_t b = wav_plain(TEST_SEED_B, TEST_SHORT_FRAMES);
    uint32_t    waits;

    audio_fresh();
    put_wav("a.wav", &a);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    const uint32_t len = wav_build(&b);
    TEST_ASSERT_TRUE_MESSAGE(kode_file_write_bytes("flash/a.wav", s_file, len), kode_error());

    waits   = s_store_waits;
    s_cap_n = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(waits < s_store_waits, "the file was read");
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_B, 0U, TEST_SHORT_FRAMES));
    audio_done();
}

TEST_CASE("the ninth sound kept takes the place of the one played longest ago", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_SHORT_FRAMES);
    char        name[TEST_KEPT_NAME_BYTES];
    uint32_t    waits;

    audio_fresh();
    for ( uint32_t i = 0U; i <= TEST_KEPT_SOUNDS; i++ )
    {
        (void)snprintf(name, sizeof(name), "k%u.wav", (unsigned)i);
        put_wav(name, &a);
    }
    for ( uint32_t i = 0U; i <= TEST_KEPT_SOUNDS; i++ )
    {
        (void)snprintf(name, sizeof(name), "flash/k%u.wav", (unsigned)i);
        TEST_ASSERT_TRUE_MESSAGE(kode_audio_play(name), kode_error());
    }

    waits = s_store_waits;
    for ( uint32_t i = 1U; i <= TEST_KEPT_SOUNDS; i++ )
    {
        (void)snprintf(name, sizeof(name), "flash/k%u.wav", (unsigned)i);
        TEST_ASSERT_TRUE_MESSAGE(kode_audio_play(name), kode_error());
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(waits, s_store_waits, "the last eight are kept");
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/k0.wav"), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(waits < s_store_waits, "the first was let go");
    audio_done();
}

TEST_CASE("a sound with no memory to be kept still plays", "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_SHORT_FRAMES);
    const wav_t b = wav_plain(TEST_SEED_B, TEST_SHORT_FRAMES);

    audio_fresh();
    put_wav("a.wav", &a);
    put_wav("nokeep.wav", &b);
    /* The play's own window is taken first, so only the keeping is refused. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());

    fake_psram_refuse(TEST_KEPT_SOUNDS);
    for ( uint32_t i = 0U; i < 2U; i++ )
    {
        s_cap_n = 0U;
        TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/nokeep.wav"), kode_error());
        TEST_ASSERT_EQUAL_STRING("", kode_error());
        TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, s_cap_n);
        TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_B, 0U, TEST_SHORT_FRAMES));
    }
    fake_psram_refuse(0U);
    audio_done();
}

TEST_CASE("a blocking play during a background play waits its turn and never mixes with it",
          "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);
    const wav_t b = wav_plain(TEST_SEED_B, TEST_TWO_CHUNKS);

    audio_fresh();
    put_wav("a.wav", &a);
    put_wav("b.wav", &b);

    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    s_park_at = 0U;
    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/b.wav"), kode_error());
    fake_time_delay_hook(NULL);
    wait_idle();

    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(2U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(2U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_LONG_FRAMES + TEST_TWO_CHUNKS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_LONG_FRAMES));
    TEST_ASSERT_TRUE(cap_is(TEST_LONG_FRAMES, TEST_SEED_B, 0U, TEST_TWO_CHUNKS));
    audio_done();
}

TEST_CASE("a blocking play that waits out the whole bound while a sound plays in the background is busy",
          "[kode_audio_standard]")
{
    const wav_t a = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);
    const wav_t b = wav_plain(TEST_SEED_B, TEST_CHUNK_FRAMES);

    audio_fresh();
    put_wav("a.wav", &a);
    put_wav("b.wav", &b);

    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_play("flash/b.wav"));
    TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    TEST_ASSERT_TRUE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES, s_cap_n);
    audio_done();
    TEST_ASSERT_FALSE(kode_audio_is_playing());
}

/* ---- The tone ---------------------------------------------------------------------- */

/** @brief Whether capture frames from @p at are tone @p hz from frame @p from, @p n of them. */
static bool cap_is_tone(uint32_t at, uint16_t hz, uint32_t from, uint32_t n)
{
    static int16_t want[TEST_CHUNK_FRAMES];
    bool           same = ((at + n) <= s_cap_n);

    for ( uint32_t i = 0U; same && (i < n); i += TEST_CHUNK_FRAMES )
    {
        uint32_t m = n - i;

        if ( TEST_CHUNK_FRAMES < m )
        {
            m = TEST_CHUNK_FRAMES;
        }
        same = (ktone_fill_hz(hz, from + i, TEST_TONE_AMP_Q15, want, m) == KODE_OK)
               && (memcmp(&s_cap[at + i], want, m * sizeof(int16_t)) == 0);
    }
    return same;
}

TEST_CASE("a tone writes ktone's samples through the stream and returns once it has drained",
          "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_TONE_MS), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_TONE_MS * TEST_FRAMES_PER_MS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is_tone(0U, TEST_TONE_HZ, 0U, s_cap_n));
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    audio_done();
}

TEST_CASE("two tones back to back both reach the stream in full", "[kode_audio_standard]")
{
    const uint32_t frames = TEST_SHORT_TONE_MS * TEST_FRAMES_PER_MS;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ_B, TEST_SHORT_TONE_MS), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_TONES, s_opens);
    TEST_ASSERT_EQUAL_UINT32(TEST_TONES, s_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_TONES * frames, s_cap_n);
    TEST_ASSERT_TRUE(cap_is_tone(0U, TEST_TONE_HZ, 0U, frames));
    TEST_ASSERT_TRUE(cap_is_tone(frames, TEST_TONE_HZ_B, 0U, frames));
    TEST_ASSERT_TRUE(cap_is_tone(2U * frames, TEST_TONE_HZ, 0U, frames));
    audio_done();
}

TEST_CASE("the longest tone and the edges of the range are accepted", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(KODE_AUDIO_TONE_HZ_MIN, 1U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(KODE_AUDIO_TONE_HZ_MAX, 1U), kode_error());
    TEST_ASSERT_EQUAL_UINT32(2U * TEST_FRAMES_PER_MS, s_cap_n);
    s_cap_off = true;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, KODE_AUDIO_TONE_MAX_MS), kode_error());
    TEST_ASSERT_EQUAL_UINT32(KODE_AUDIO_TONE_MAX_MS * TEST_FRAMES_PER_MS, s_seen);
    audio_done();
}

/** @brief Upward zero crossings in the capture from @p at, @p n frames: the cycles of a tone. */
static uint32_t cap_cycles(uint32_t at, uint32_t n)
{
    uint32_t up = 0U;

    for ( uint32_t i = at + 1U; i < (at + n); ++i )
    {
        if ( (s_cap[i - 1U] < 0) && (s_cap[i] >= 0) )
        {
            up++;
        }
    }
    return up;
}

/** @brief The largest sample in the capture from @p at, @p n frames. */
static int16_t cap_peak(uint32_t at, uint32_t n)
{
    int16_t peak = 0;

    for ( uint32_t i = at; i < (at + n); ++i )
    {
        if ( s_cap[i] > peak )
        {
            peak = s_cap[i];
        }
    }
    return peak;
}

TEST_CASE("a tone plays the frequency asked for, at the layer's peak and length", "[kode_audio_standard]")
{
    /* 440 Hz is under the detector's lowest bin and 3400 Hz over its highest:
     * a tone snapped to a bin reads 1020 and 1957 Hz here. */
    static const uint16_t hz[] = { 440U, 1000U, KODE_AUDIO_TONE_HZ_MAX };
    const uint32_t frames = TEST_CYCLE_MS * TEST_FRAMES_PER_MS;

    audio_fresh();
    for ( uint32_t i = 0U; i < (uint32_t)(sizeof(hz) / sizeof(hz[0])); ++i )
    {
        s_cap_n = 0U;
        TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(hz[i], TEST_CYCLE_MS), kode_error());
        TEST_ASSERT_EQUAL_UINT32(frames, s_cap_n);
        TEST_ASSERT_UINT32_WITHIN_MESSAGE(TEST_CYCLE_SLACK, ((uint32_t)hz[i] * TEST_CYCLE_MS) / TEST_MS_PER_S,
                                          cap_cycles(0U, frames), "the tone has the frequency asked for");
        TEST_ASSERT_INT_WITHIN(TEST_PEAK_SLACK, TEST_TONE_AMP_Q15, cap_peak(0U, frames));
    }
    audio_done();
}

TEST_CASE("a tone out of range is refused naming the range and touches nothing", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_tone(KODE_AUDIO_TONE_HZ_MIN - 1U, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("tone frequency is 400 to 3400 Hz", kode_error());
    TEST_ASSERT_FALSE(kode_audio_tone(KODE_AUDIO_TONE_HZ_MAX + 1U, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("tone frequency is 400 to 3400 Hz", kode_error());
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, KODE_AUDIO_TONE_MAX_MS + 1U));
    TEST_ASSERT_EQUAL_STRING("tone length is 1 to 65535 ms", kode_error());
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, 0U));
    TEST_ASSERT_EQUAL_STRING("tone length is 1 to 65535 ms", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_sys_time_ms());
    audio_done();
}

TEST_CASE("samples from memory reach the stream exactly and return once they have drained",
          "[kode_audio_standard]")
{
    static int16_t samples[TEST_SHORT_FRAMES];

    for ( uint32_t i = 0U; TEST_SHORT_FRAMES > i; ++i )
    {
        samples[i] = (int16_t)((int32_t)(i * 37U) - 4000);
    }
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_samples(samples, TEST_SHORT_FRAMES), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, s_cap_n);
    TEST_ASSERT_EQUAL_INT16_ARRAY(samples, s_cap, TEST_SHORT_FRAMES);
    audio_done();
}

TEST_CASE("no samples, or samples during a background play, are refused", "[kode_audio_standard]")
{
    static int16_t one[1];
    const wav_t    w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_play_samples(NULL, 1U));
    TEST_ASSERT_EQUAL_STRING("no samples to play", kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_samples(one, 0U));
    TEST_ASSERT_EQUAL_UINT32(0U, s_opens);

    put_wav("a.wav", &w);
    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());
    TEST_ASSERT_FALSE(kode_audio_play_samples(one, 1U));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a sound is playing", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    audio_done();
}

TEST_CASE("a tone during a background play is refused", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a sound is playing", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    audio_done();
}

TEST_CASE("a tone waits for a speaker held by another stream, is busy past the bound, and works after",
          "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    TEST_ASSERT_TRUE(kode_sys_time_ms() >= KODE_AUDIO_BUSY_MS);
    TEST_ASSERT_EQUAL_UINT32(0U, s_cap_n);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_TONE_MS * TEST_FRAMES_PER_MS, s_cap_n);
    audio_done();
}

TEST_CASE("a speaker that does not answer or take the tone is reported and the stream is closed",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_answer_audio = false;
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("the speaker did not answer", kode_error());
    drain(AO_Audio);

    s_answer_audio = true;
    s_write_rc     = KODE_TIMEOUT;
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("the speaker did not answer", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);

    s_write_rc = KODE_OK;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    audio_done();
}

/* ---- The settings -------------------------------------------------------------------- */

/** @brief Expect the next request to AO_Audio to be a write of @p field to @p value. */
static void expect_field(uint16_t field, int32_t value)
{
    const QEvt *e = NULL;

    TEST_ASSERT_TRUE(xQueueReceive(AO_Audio->eQueue, &e, 0U) == pdTRUE);
    TEST_ASSERT_EQUAL_INT((int32_t)AUDIO_SETTING_REQ_SIG, (int32_t)e->sig);
    /* cppcheck-suppress misra-c2012-11.3 ; the signal says which event this is */
    TEST_ASSERT_EQUAL_UINT16(field, ((const AudioSettingReqEvt *)e)->field);
    TEST_ASSERT_EQUAL_INT32(value, audio_setting_take(field));
    QF_gc(e);
}

TEST_CASE("set posts the three settings as setting requests", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", 40U), kode_error());
    expect_field((uint16_t)KDRV_ES_VOL, 40);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mic_gain", 18U), kode_error());
    expect_field((uint16_t)KDRV_ES_MIC_DB, 18);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mute", 1U), kode_error());
    expect_field((uint16_t)KDRV_ES_OUT_MUTE, 1);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mute", 0U), kode_error());
    expect_field((uint16_t)KDRV_ES_OUT_MUTE, 0);
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    audio_done();
}

TEST_CASE("the settings read back what was set", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", 73U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mic_gain", 30U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mute", 1U), kode_error());
    TEST_ASSERT_EQUAL_UINT32(73U, kode_audio_get("volume"));
    TEST_ASSERT_EQUAL_UINT32(30U, kode_audio_get("mic_gain"));
    TEST_ASSERT_EQUAL_UINT32(1U, kode_audio_get("mute"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mute", 0U), kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_get("mute"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    audio_done();
}

TEST_CASE("a setting is named in any case", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("Volume", 12U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("MIC_GAIN", 6U), kode_error());
    TEST_ASSERT_EQUAL_UINT32(12U, kode_audio_get("VOLUME"));
    TEST_ASSERT_EQUAL_UINT32(6U, kode_audio_get("Mic_Gain"));
    audio_done();
}

TEST_CASE("the setting constants name the settings as the words do", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set(KODE_AUDIO_VOLUME, 12U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set(KODE_AUDIO_MIC_GAIN, 6U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set(KODE_AUDIO_MUTE, 0U), kode_error());
    TEST_ASSERT_EQUAL_UINT32(12U, kode_audio_get(KODE_AUDIO_VOLUME));
    TEST_ASSERT_EQUAL_UINT32(6U, kode_audio_get(KODE_AUDIO_MIC_GAIN));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_get(KODE_AUDIO_MUTE));
    audio_done();
}

TEST_CASE("an unknown or NULL setting is refused", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_set("bass", 1U));
    TEST_ASSERT_EQUAL_STRING("unknown setting 'bass'", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_get("bass"));
    TEST_ASSERT_EQUAL_STRING("unknown setting 'bass'", kode_error());
    TEST_ASSERT_FALSE(kode_audio_set(NULL, 1U));
    TEST_ASSERT_EQUAL_STRING("setting name is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_get(NULL));
    TEST_ASSERT_EQUAL_STRING("setting name is NULL", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    audio_done();
}

TEST_CASE("a value over the limit is refused naming the limit and posts nothing", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_set("volume", KDRV_ES8311_VOL_MAX + 1U));
    TEST_ASSERT_EQUAL_STRING("volume is 0 to 100", kode_error());
    TEST_ASSERT_FALSE(kode_audio_set("mic_gain", KDRV_ES8311_MIC_DB_MAX + 1U));
    TEST_ASSERT_EQUAL_STRING("mic_gain is 0 to 42 dB", kode_error());
    TEST_ASSERT_FALSE(kode_audio_set("mute", 2U));
    TEST_ASSERT_EQUAL_STRING("mute is 0 or 1", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", KDRV_ES8311_VOL_MAX), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mic_gain", KDRV_ES8311_MIC_DB_MAX), kode_error());
    TEST_ASSERT_EQUAL_UINT32(2U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    audio_done();
}

TEST_CASE("64 sets of one setting queue one request and the last value is applied", "[kode_audio_standard]")
{
    audio_fresh();
    for ( uint32_t i = 0U; TEST_SET_LOOP > i; i++ )
    {
        TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", i), kode_error());
        TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("mute", i % 2U), kode_error());
    }
    TEST_ASSERT_EQUAL_UINT32(2U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    expect_field((uint16_t)KDRV_ES_VOL, (int32_t)(TEST_SET_LOOP - 1U));
    expect_field((uint16_t)KDRV_ES_OUT_MUTE, 1);
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    audio_done();
}

TEST_CASE("a setting with no event block free is refused and says so", "[kode_audio_standard]")
{
    static const QEvt *held[TEST_HOLD_MAX];
    uint32_t           n = 0U;
    QEvt              *e;

    audio_fresh();
    e = QF_newX_((uint_fast16_t)sizeof(AudioSettingReqEvt), 0U, (enum_t)Q_USER_SIG);
    while ( (NULL != e) && (TEST_HOLD_MAX > n) )
    {
        held[n] = e;
        ++n;
        e = QF_newX_((uint_fast16_t)sizeof(AudioSettingReqEvt), 0U, (enum_t)Q_USER_SIG);
    }
    TEST_ASSERT_TRUE_MESSAGE(TEST_HOLD_MAX > n, "the pool ran dry");

    TEST_ASSERT_FALSE(kode_audio_set("volume", 20U));
    TEST_ASSERT_EQUAL_STRING("audio did not take the request", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));

    while ( 0U < n )
    {
        --n;
        QF_gc(held[n]);
    }
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", 20U), kode_error());
    expect_field((uint16_t)KDRV_ES_VOL, 20);
    audio_done();
}

TEST_CASE("a setting reads while a stream is open", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", 55U), kode_error());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    TEST_ASSERT_EQUAL_UINT32(55U, kode_audio_get("volume"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    audio_done();
}

TEST_CASE("the sys info answers while a stream is open", "[kode_audio_standard]")
{
    kdrv_es8311_info_t info;

    audio_fresh();
    s_info.volume = 66U;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    (void)memset(&info, 0, sizeof(info));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_info(&info));
    TEST_ASSERT_EQUAL_UINT8(66U, info.volume);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    audio_done();
}

TEST_CASE("reading a setting with no answer from the speaker says so", "[kode_audio_standard]")
{
    audio_fresh();
    s_answer_audio = false;
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_get("volume"));
    TEST_ASSERT_EQUAL_STRING("the speaker did not answer", kode_error());
    drain(AO_Audio);
    audio_done();
}

TEST_CASE("a setting reads and writes during a background play", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", 20U), kode_error());
    TEST_ASSERT_EQUAL_UINT32(20U, kode_audio_get("volume"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE(kode_audio_is_playing());
    audio_done();
}

TEST_CASE("a header longer than the first read window is refused saying so", "[kode_audio_standard]")
{
    wav_t w = wav_plain(TEST_SEED_A, TEST_CHUNK_FRAMES);

    audio_fresh();
    w.list_bytes = TEST_BIG_LIST_BYTES;
    put_wav("h.wav", &w);
    expect_refused("h.wav", "flash/h.wav: its header is longer than 32 KB");
    audio_done();
}

TEST_CASE("a file over the first read window that is not a WAV is not called a long header", "[kode_audio_standard]")
{
    static uint8_t junk[TEST_BIG_LIST_BYTES];

    audio_fresh();
    (void)memset(junk, 'x', sizeof(junk));
    fake_media_put_fs_path("big.wav", junk, sizeof(junk));
    expect_refused("big.wav", "flash/big.wav: not a WAV");
    audio_done();
}

TEST_CASE("a background sound that fails ends, logs the file and the reason, and stops playing",
          "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_TWO_CHUNKS);
    const char *line;

    audio_fresh();
    put_wav("a.wav", &w);
    fake_klog_reset();
    s_write_rc = KODE_TIMEOUT;

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    wait_idle();
    TEST_ASSERT_FALSE(kode_audio_is_playing());
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    line = fake_klog_line(0U);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_NOT_NULL(strstr(line, "flash/a.wav"));
    TEST_ASSERT_NOT_NULL(strstr(line, "the speaker did not answer"));
    audio_done();
}

/* ---- Two tasks ------------------------------------------------------------------------ */

static SemaphoreHandle_t s_task_go;                    /**< Lets the second task begin.      */
static SemaphoreHandle_t s_task_done;                  /**< Given when its call returned.    */
static bool              s_task_ok;                    /**< What its call answered.          */
static char              s_task_error[KODE_ERROR_MAX]; /**< Its error after the call.        */
static const char       *s_task_text;                  /**< What the writer writes.          */

/** @brief The second task: write a long file, taking the file layer's turn for all of it. */
static void writer_task(void *arg)
{
    (void)arg;
    (void)xSemaphoreTake(s_task_go, pdMS_TO_TICKS(TEST_WAIT_MS));
    s_task_ok = kode_file_write("flash/other.txt", s_task_text);
    (void)snprintf(s_task_error, sizeof(s_task_error), "%s", kode_error());
    (void)xSemaphoreGive(s_task_done);
}

/** @brief The second task: a blocking play of a.wav. */
static void play_task(void *arg)
{
    (void)arg;
    (void)xSemaphoreTake(s_task_go, pdMS_TO_TICKS(TEST_WAIT_MS));
    s_task_ok = kode_audio_play("flash/a.wav");
    (void)snprintf(s_task_error, sizeof(s_task_error), "%s", kode_error());
    (void)xSemaphoreGive(s_task_done);
}

/** @brief The second task: a blocking tone. */
static void tone_task(void *arg)
{
    (void)arg;
    (void)xSemaphoreTake(s_task_go, pdMS_TO_TICKS(TEST_WAIT_MS));
    s_task_ok = kode_audio_tone(TEST_TONE_HZ, TEST_LONG_TONE_MS);
    (void)snprintf(s_task_error, sizeof(s_task_error), "%s", kode_error());
    (void)xSemaphoreGive(s_task_done);
}

/** @brief Start @p entry waiting for s_task_go. */
static void task_begin(void (*entry)(void *arg))
{
    s_task_go   = xSemaphoreCreateBinary();
    s_task_done = xSemaphoreCreateBinary();
    s_task_ok   = false;
    s_task_error[0] = '\0';
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_task_start(entry, "t_audio2", TEST_STACK_BYTES, TEST_TASK_PRIO, NULL));
}

/** @brief Let the second task go and wait for its call to return. */
static void task_end(void)
{
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
}

TEST_CASE("a background play reading windows and another task's file write both finish, neither busy",
          "[kode_audio_standard]")
{
    const wav_t w     = wav_plain(TEST_SEED_B, TEST_TWO_WINDOWS);
    char *const text  = (char *)malloc(TEST_OTHER_BYTES + 1U);

    TEST_ASSERT_NOT_NULL(text);
    (void)memset(text, 'W', TEST_OTHER_BYTES);
    text[TEST_OTHER_BYTES] = '\0';
    s_task_text = text;

    audio_fresh();
    put_wav("b.wav", &w);
    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/b.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    /* The writer's first wait lets the player go; the player meets the file layer's turn at its
     * second window, while the writer still holds it. */
    task_begin(&writer_task);
    atomic_store(&s_release_on_wait, true);
    task_end();
    wait_idle();

    TEST_ASSERT_TRUE(s_task_ok);
    TEST_ASSERT_EQUAL_STRING("", s_task_error);
    TEST_ASSERT_EQUAL_UINT32(TEST_OTHER_BYTES, kode_file_status("flash/other.txt").size);
    TEST_ASSERT_EQUAL_UINT32(TEST_TWO_WINDOWS, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_B, 0U, TEST_TWO_WINDOWS));
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    free(text);
    audio_done();
}

TEST_CASE("a setting is written while another task's play holds the audio turn", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    task_begin(&play_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", TEST_VOLUME_PCT), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "the set waited for the play to end");

    gate_open();
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    TEST_ASSERT_TRUE(s_task_ok);
    TEST_ASSERT_EQUAL_UINT32(TEST_VOLUME_PCT, kode_audio_get("volume"));
    audio_done();
}

TEST_CASE("a setting reads while another task's play holds the audio turn", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    task_begin(&play_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", TEST_VOLUME_PCT), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_VOLUME_PCT, kode_audio_get("volume"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "the read waited for the play to end");

    gate_open();
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    audio_done();
}

TEST_CASE("a stop from another task ends a blocking play within one write and the next play is whole",
          "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    task_begin(&play_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_stop(), kode_error());
    fake_time_delay_hook(NULL);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    TEST_ASSERT_TRUE(s_task_ok);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, TEST_WRITE_FRAMES));
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);

    s_park_at = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play("flash/a.wav"), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES + TEST_LONG_FRAMES, s_cap_n);
    audio_done();
}

TEST_CASE("a stop from another task ends a blocking tone", "[kode_audio_standard]")
{
    audio_fresh();
    s_park_at = 1U;
    task_begin(&tone_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_stop(), kode_error());
    fake_time_delay_hook(NULL);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    TEST_ASSERT_TRUE(s_task_ok);
    TEST_ASSERT_EQUAL_UINT32(TEST_WRITE_FRAMES, s_cap_n);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    audio_done();
}

TEST_CASE("a stop with the speaker held by another stream and nothing playing is true", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_stop(), kode_error());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    audio_done();
}

/* ---- Recording -----------------------------------------------------------------------
 *
 * Every recording reads the microphone a tenth of a second at a time. One into
 * memory goes straight where it stays. One to the card is written a piece at a
 * time with the file's header right after each, so what is on the card is
 * always a whole WAV; the internal flash is written once the microphone is
 * closed, since a flash write takes sound from a recording.
 */

#define TEST_REC_READ_MS     3000U    /**< The longest one read of a recording waits, ms.               */
#define TEST_REC_CARD_MS     3000U    /**< A recording of two pieces on the card and the rest of one.   */
#define TEST_PIECE_FRAMES    65514U   /**< Frames of a piece: with the header, four parts of 32768 B.   */
#define TEST_PIECE_READS     14U      /**< Reads a piece takes.                                         */
#define TEST_PIECE_REQS      5U       /**< Storage requests a piece takes: four parts and the header.   */
#define TEST_PART_FRAMES     16384U   /**< Frames one part of the file holds.                           */
#define TEST_FIRST_FRAMES    16362U   /**< Frames the first part holds, after the header.               */
#define TEST_LONG_TAKE       70000U   /**< Frames a microphone that fails in the second piece brought.  */
#define TEST_PATH_BYTES      512U     /**< Bytes of the longest path on the host's own disk.            */
#define TEST_OLD_TEXT        "what was there"   /**< What a file held before a recording.               */
#define TEST_LIMIT_TEXT      "record length is 1 to 7200000 ms"  /**< A length that is not one.         */

/** @brief Wait, bounded, until the background recording has ended. */
static void wait_rec_idle(void)
{
    for ( uint32_t i = 0U; (pdMS_TO_TICKS(TEST_WAIT_MS) > i) && kode_audio_record_status().recording; i++ )
    {
        vTaskDelay(1U);
    }
}

/** @brief Whether the file holds a header of @p frames frames and then the recording's pattern, as bytes. */
static bool wav_is_recording(const uint8_t *bytes, uint32_t len, uint32_t frames)
{
    kwav_info_t info;
    bool        same = ((KWAV_HEADER_BYTES + (frames * TEST_FRAME_BYTES)) == len);

    (void)memset(&info, 0, sizeof(info));
    same = same && (kwav_parse(bytes, len, &info) == KWAV_OK) && (info.frames == frames);
    for ( uint32_t f = 0U; same && (f < frames); f++ )
    {
        const uint16_t want = (uint16_t)smp(TEST_SEED_REC, f);

        const uint32_t at = KWAV_HEADER_BYTES + (f * TEST_FRAME_BYTES);

        same = ((uint8_t)(want & TEST_BYTE_MASK) == bytes[at])
               && ((uint8_t)(want >> TEST_BYTE_BITS) == bytes[at + 1U]);
    }
    return same;
}

/** @brief Read @p path and expect it to be the recording of @p frames frames. */
static void expect_recording_file(const char *path, uint32_t frames)
{
    uint32_t       len   = 0U;
    const uint8_t *bytes = kode_file_read_bytes(path, &len);

    TEST_ASSERT_NOT_NULL_MESSAGE(bytes, kode_error());
    TEST_ASSERT_EQUAL_UINT32(KWAV_HEADER_BYTES + (frames * TEST_FRAME_BYTES), len);
    TEST_ASSERT_TRUE_MESSAGE(wav_is_recording(bytes, len, frames), "the file is not the recording");
}

/**
 * @brief The frames of r.wav in @p dir, on the host's own disk.
 * @return What its header says, when that is what it holds; 0: not there; UINT32_MAX: a header that is wrong.
 */
static uint32_t disk_frames(const char *dir)
{
    char        path[TEST_PATH_BYTES];
    uint8_t     head[KWAV_HEADER_BYTES];
    kwav_info_t info;
    uint32_t    frames = 0U;
    FILE       *f;

    (void)snprintf(path, sizeof(path), "%s/r.wav", dir);
    f = fopen(path, "rb");
    if ( NULL != f )
    {
        const size_t got = fread(head, 1U, sizeof(head), f);
        long         len = 0;

        (void)fseek(f, 0L, SEEK_END);
        len = ftell(f);
        (void)fclose(f);
        (void)memset(&info, 0, sizeof(info));
        (void)kwav_parse(head, got, &info);
        frames = info.frames;
        if ( (KWAV_HEADER_BYTES != got)
            || ((long)(KWAV_HEADER_BYTES + (frames * TEST_FRAME_BYTES)) != len) )
        {
            frames = UINT32_MAX;
        }
    }
    return frames;
}

static const char *s_disk;                      /**< The directory the next hooks look into.          */
static uint32_t    s_disk_last;                 /**< Frames the file held when it was last looked at. */
static uint32_t    s_disk_steps;                /**< Times it was found to have grown.                */
static uint32_t    s_disk_at_close;             /**< Frames it held when the microphone was closed.   */

/** @brief In each read and at the close: look at the file, which is whole whenever it is there. */
static void disk_look(void)
{
    const uint32_t now = disk_frames(s_disk);

    if ( UINT32_MAX == now )
    {
        s_fault = "a file whose header is not what it holds";
    }
    if ( now != s_disk_last )
    {
        s_disk_steps++;
        s_disk_last = now;
    }
}

/** @brief At the microphone's close: keep what the file holds. */
static void disk_at_close(void)
{
    disk_look();
    s_disk_at_close = s_disk_last;
}

/** @brief Look at the file in @p dir in each read and at the close from here on. */
static void disk_watch(const char *dir)
{
    s_disk          = dir;
    s_disk_last     = 0U;
    s_disk_steps    = 0U;
    s_disk_at_close = UINT32_MAX;
    s_mic_hook      = &disk_look;
    s_mic_shut_hook = &disk_at_close;
}

TEST_CASE("record_file reads the microphone and the WAV it makes holds ms x 48 frames", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("flash/r.wav", TEST_REC_FULL_MS), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_FULL_MS * TEST_FRAMES_PER_MS, s_mic_pos);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(TEST_CHUNK_FRAMES, s_mic_most, "a stop is heard within a tenth of a second");
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_READ_MS, s_mic_ms);
    expect_recording_file("flash/r.wav", TEST_REC_FULL_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

/** @brief kdrv_running_desc() for the recording into data: the app is "demo". */
static kode_status_t rec_running_desc(kdrv_slot_desc_t *out, int calls)
{
    (void)calls;
    (void)memset(out, 0, sizeof(*out));
    (void)snprintf(out->project, sizeof(out->project), "%s", "demo");
    return KODE_OK;
}

TEST_CASE("record_file into data as the app's first write makes the app's folder", "[kode_audio_standard]")
{
    char dir[TEST_PATH_BYTES];

    audio_fresh();
    Mockkdrv_slot_Init();
    kdrv_running_desc_StubWithCallback(&rec_running_desc);
    atomic_store(&kode_file_data_once.state, KHAL_ONCE_IDLE);
    atomic_store(&kode_file_data_make_once.state, KHAL_ONCE_IDLE);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("data/r.wav", TEST_REC_CARD_MS), kode_error());
    (void)snprintf(dir, sizeof(dir), "%s%s/%s", fake_media_sd_dir(), APPFILES_TREE, "demo");
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_CARD_MS * TEST_FRAMES_PER_MS, disk_frames(dir));
    expect_recording_file("data/r.wav", TEST_REC_CARD_MS * TEST_FRAMES_PER_MS);
    Mockkdrv_slot_Destroy();
    audio_done();
}

TEST_CASE("record_file on the flash writes nothing until the microphone is closed", "[kode_audio_standard]")
{
    audio_fresh();
    disk_watch(fake_media_fs_dir());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("flash/r.wav", TEST_REC_CARD_MS), kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_disk_at_close);
    expect_recording_file("flash/r.wav", TEST_REC_CARD_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

TEST_CASE("record_file on the card writes piece by piece, the header right after each, and the last once closed",
          "[kode_audio_standard]")
{
    audio_fresh();
    disk_watch(fake_media_sd_dir());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2U, s_disk_steps, "two pieces while it recorded");
    TEST_ASSERT_EQUAL_UINT32(2U * TEST_PIECE_FRAMES, s_disk_at_close);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    expect_recording_file("sd/r.wav", TEST_REC_CARD_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

TEST_CASE("record_file on the card keeps one piece in memory and gives it back", "[kode_audio_standard]")
{
    audio_fresh();
    /* The first recording leaves what the layer keeps for good; the next ones leave nothing. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_MS), kode_error());
    fake_psram_reset();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS), kode_error());
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());

    /* A failure gives it back too. */
    fake_psram_reset();
    s_mic_open_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    audio_done();
}

TEST_CASE("record_file with no memory for the sound says so and opens nothing", "[kode_audio_standard]")
{
    audio_fresh();
    (void)kode_audio_record_status();
    fake_psram_refuse(1U);
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("out of memory", kode_error());
    fake_psram_refuse(0U);
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    audio_done();
}

TEST_CASE("record_file refuses a length of 0 or over the limit naming it, and asks for nothing",
          "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", 0U));
    TEST_ASSERT_EQUAL_STRING(TEST_LIMIT_TEXT, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", KODE_AUDIO_RECORD_MAX_MS + 1U));
    TEST_ASSERT_EQUAL_STRING(TEST_LIMIT_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));

    /* The limit itself is accepted; somebody ends this one early. */
    s_mic_give = TEST_SHORT_FRAMES;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", KODE_AUDIO_RECORD_MAX_MS), kode_error());
    expect_recording_file("sd/r.wav", TEST_SHORT_FRAMES);
    audio_done();
}

TEST_CASE("record_file refuses a bad path with the file layer's words and asks for nothing",
          "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/../a.wav", TEST_REC_MS));
    TEST_ASSERT_TRUE(strlen(kode_error()) > 0U);
    TEST_ASSERT_FALSE(kode_audio_record_file(NULL, TEST_REC_MS));
    TEST_ASSERT_TRUE(strlen(kode_error()) > 0U);
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    audio_done();
}

TEST_CASE("record_file says why the volume refused the file, and the microphone is closed",
          "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/nodir/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("sd/nodir/r.wav: the folder above does not exist", kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(TEST_PIECE_FRAMES, s_mic_pos, "it ends with the first piece");
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/nodir/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("flash/nodir/r.wav: the folder above does not exist", kode_error());
    TEST_ASSERT_EQUAL_UINT32(2U, s_mic_closes);
    audio_done();
}

TEST_CASE("record_file says why the microphone would not open and leaves the file that was there",
          "[kode_audio_standard]")
{
    audio_fresh();
    fake_media_put_fs_path("r.wav", TEST_OLD_TEXT, sizeof(TEST_OLD_TEXT));
    s_mic_open_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("the microphone failed", kode_error());
    TEST_ASSERT_EQUAL_STRING(TEST_OLD_TEXT, kode_file_read("flash/r.wav"));

    s_mic_open_rc  = KODE_OK;
    s_answer_audio = false;
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("the microphone did not answer", kode_error());
    TEST_ASSERT_EQUAL_STRING(TEST_OLD_TEXT, kode_file_read("flash/r.wav"));
    audio_done();
}

TEST_CASE("record_file that got no sound at all writes no file and says why", "[kode_audio_standard]")
{
    audio_fresh();
    fake_media_put_fs_path("r.wav", TEST_OLD_TEXT, sizeof(TEST_OLD_TEXT));
    s_mic_give   = 0U;
    s_mic_end_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("the microphone failed", kode_error());
    s_mic_end_rc = KODE_TIMEOUT;
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("the microphone did not answer", kode_error());
    s_mic_end_rc = KODE_DENIED;
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());
    TEST_ASSERT_EQUAL_STRING(TEST_OLD_TEXT, kode_file_read("flash/r.wav"));
    TEST_ASSERT_EQUAL_UINT32(3U, s_mic_closes);
    audio_done();
}

TEST_CASE("record_file whose recording somebody else ends keeps it all and is true", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_give = TEST_LONG_TAKE;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS), kode_error());
    expect_recording_file("sd/r.wav", TEST_LONG_TAKE);
    audio_done();
}

TEST_CASE("record_file whose microphone fails midway keeps what it has, and says how much", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_give   = TEST_LONG_TAKE;
    s_mic_end_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("sd/r.wav: 1458 of 3000 ms kept: the microphone failed", kode_error());
    expect_recording_file("sd/r.wav", TEST_LONG_TAKE);

    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("flash/r.wav: 1458 of 3000 ms kept: the microphone failed", kode_error());
    expect_recording_file("flash/r.wav", TEST_LONG_TAKE);
    audio_done();
}

TEST_CASE("record_file on a card that does not keep up keeps what it has and says so", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_give   = TEST_LONG_TAKE;
    s_mic_end_rc = KODE_NO_RESOURCES;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("sd/r.wav: 1458 of 3000 ms kept: the writing did not keep up", kode_error());
    expect_recording_file("sd/r.wav", TEST_LONG_TAKE);

    /* In memory, to the flash: nothing was being written. */
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("flash/r.wav: 1458 of 3000 ms kept: the recording ended: the microphone was not read "
                             "for 5 s", kode_error());
    expect_recording_file("flash/r.wav", TEST_LONG_TAKE);
    audio_done();
}

static uint32_t s_break_at;   /**< The storage request whose path is made a folder; the next gets its file back. */

/** @brief Put r.wav aside and a folder in its place. */
static void path_break(void)
{
    char from[TEST_PATH_BYTES];
    char aside[TEST_PATH_BYTES];

    (void)snprintf(from, sizeof(from), "%s/r.wav", fake_media_sd_dir());
    (void)snprintf(aside, sizeof(aside), "%s/r.sav", fake_media_sd_dir());
    if ( (0 != rename(from, aside)) || (0 != mkdir(from, S_IRWXU)) )
    {
        s_fault = "the file could not be put aside";
    }
}

/** @brief Put r.wav back where the folder is. */
static void path_mend(void)
{
    char from[TEST_PATH_BYTES];
    char aside[TEST_PATH_BYTES];

    (void)snprintf(from, sizeof(from), "%s/r.wav", fake_media_sd_dir());
    (void)snprintf(aside, sizeof(aside), "%s/r.sav", fake_media_sd_dir());
    if ( (0 != rmdir(from)) || (0 != rename(aside, from)) )
    {
        s_fault = "the file could not be put back";
    }
}

/** @brief Before storage answers: request s_break_at finds a folder on the path, and the next one the file. */
static void one_write_fails(void)
{
    if ( s_store_waits == s_break_at )
    {
        path_break();
    }
    else if ( s_store_waits == (s_break_at + 1U) )
    {
        path_mend();
    }
    else
    {
        /* Left alone. */
    }
}

TEST_CASE("record_file whose file fails in a later piece ends and keeps the parts that went in", "[kode_audio_standard]")
{
    audio_fresh();
    s_break_at   = TEST_PIECE_REQS + 2U;   /* the second part of the second piece */
    s_store_hook = &one_write_fails;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("sd/r.wav: 1706 of 3000 ms kept: it is a folder", kode_error());
    s_store_hook = NULL;
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2U * TEST_PIECE_FRAMES, s_mic_pos, "it ends there");
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    expect_recording_file("sd/r.wav", TEST_PIECE_FRAMES + TEST_PART_FRAMES);
    audio_done();
}

TEST_CASE("record_file whose file fails within the first piece keeps the parts that went in", "[kode_audio_standard]")
{
    audio_fresh();
    s_break_at   = 2U;
    s_store_hook = &one_write_fails;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("sd/r.wav: 340 of 3000 ms kept: it is a folder", kode_error());
    s_store_hook = NULL;
    expect_recording_file("sd/r.wav", TEST_FIRST_FRAMES);
    audio_done();
}

TEST_CASE("record_file whose header cannot be rewritten keeps what the header says", "[kode_audio_standard]")
{
    audio_fresh();
    s_break_at   = 2U * TEST_PIECE_REQS;   /* the header, after the second piece */
    s_store_hook = &one_write_fails;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("sd/r.wav: 1364 of 3000 ms kept: it is a folder", kode_error());
    s_store_hook = NULL;
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    audio_done();
}

static uint32_t s_card_until;   /**< The last storage request the card takes. */

/** @brief Before storage answers: the card is out past request s_card_until. */
static void card_leaves(void)
{
    if ( s_card_until < s_store_waits )
    {
        fake_media_set_sd_present(false);
    }
}

TEST_CASE("record_file whose card is pulled out leaves a whole WAV of the pieces written", "[kode_audio_standard]")
{
    audio_fresh();
    s_card_until = TEST_PIECE_REQS;
    s_store_hook = &card_leaves;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(kode_error(), "sd/r.wav: 1364 of 3000 ms kept: "), kode_error());
    s_store_hook = NULL;
    TEST_ASSERT_EQUAL_UINT32(TEST_PIECE_FRAMES, disk_frames(fake_media_sd_dir()));
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    audio_done();
}

/** @brief The frames the header of r.wav in @p dir says; UINT32_MAX if there is none. */
static uint32_t head_frames(const char *dir)
{
    char     path[TEST_PATH_BYTES];
    uint8_t  head[KWAV_HEADER_BYTES];
    uint32_t bytes = UINT32_MAX;
    FILE    *f;

    (void)snprintf(path, sizeof(path), "%s/r.wav", dir);
    f = fopen(path, "rb");
    if ( NULL != f )
    {
        if ( (fread(head, 1U, sizeof(head), f) == sizeof(head)) && (memcmp(head, "RIFF", 4U) == 0) )
        {
            bytes = 0U;
            for ( uint32_t i = 0U; sizeof(uint32_t) > i; i++ )
            {
                bytes |= (uint32_t)head[TEST_DATA_SIZE_OFF + i] << (TEST_BYTE_BITS * i);
            }
            bytes /= TEST_FRAME_BYTES;
        }
        (void)fclose(f);
    }
    return bytes;
}

TEST_CASE("record_file cut off within its first piece has no header that says more than it holds",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_card_until = 1U;
    s_store_hook = &card_leaves;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    s_store_hook = NULL;
    TEST_ASSERT_EQUAL_UINT32(0U, head_frames(fake_media_sd_dir()));
    audio_done();
}

TEST_CASE("record_file is busy past the bound while another holds the codec, and works after",
          "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    TEST_ASSERT_TRUE(kode_sys_time_ms() >= KODE_AUDIO_BUSY_MS);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("flash/r.wav", TEST_REC_MS), kode_error());
    audio_done();
}

/** @brief The caller's buffer in the samples cases. */
static int16_t s_samples[TEST_SAMPLES_FRAMES];

/** @brief The second task: a recording to the card. */
static void rec_sd_task(void *arg)
{
    (void)arg;
    (void)xSemaphoreTake(s_task_go, pdMS_TO_TICKS(TEST_WAIT_MS));
    s_task_ok = kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS);
    (void)snprintf(s_task_error, sizeof(s_task_error), "%s", kode_error());
    (void)xSemaphoreGive(s_task_done);
}

static int16_t  s_task_samples[TEST_CAP_FRAMES];  /**< What the second task records into. */
static uint32_t s_task_frames;                    /**< How many frames it was given.      */

/** @brief The second task: a recording into a buffer. */
static void rec_samples_task(void *arg)
{
    (void)arg;
    (void)xSemaphoreTake(s_task_go, pdMS_TO_TICKS(TEST_WAIT_MS));
    s_task_ok = kode_audio_record_samples(s_task_samples, TEST_CAP_FRAMES, TEST_REC_CARD_MS, &s_task_frames);
    (void)snprintf(s_task_error, sizeof(s_task_error), "%s", kode_error());
    (void)xSemaphoreGive(s_task_done);
}

/** @brief Stop, from here, the recording the second task is parked in, and wait for its call to return. */
static void task_stop(void)
{
    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    fake_time_delay_hook(NULL);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
}

TEST_CASE("a stop from another task ends a record_file within a read, and the file holds what it had",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = TEST_PIECE_READS + 2U;   /* the second read of the second piece */
    task_begin(&rec_sd_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());
    task_stop();

    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
    TEST_ASSERT_EQUAL_STRING("", s_task_error);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    expect_recording_file("sd/r.wav", TEST_PIECE_FRAMES + (2U * TEST_CHUNK_FRAMES));

    /* The next recording is not cut short by it. */
    s_mic_park_at = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("flash/r.wav", TEST_REC_FULL_MS), kode_error());
    expect_recording_file("flash/r.wav", TEST_REC_FULL_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

TEST_CASE("a stop from another task ends a record_samples within a read, and it holds what it had",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 2U;
    task_begin(&rec_samples_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());
    task_stop();

    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
    TEST_ASSERT_EQUAL_UINT32(2U * TEST_CHUNK_FRAMES, s_task_frames);
    for ( uint32_t f = 0U; (2U * TEST_CHUNK_FRAMES) > f; f++ )
    {
        TEST_ASSERT_EQUAL_INT16(smp(TEST_SEED_REC, f), s_task_samples[f]);
    }
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    audio_done();
}

TEST_CASE("a stop keeps what the microphone held when it came", "[kode_audio_standard]")
{
    /* More than a piece: the card was behind. */
    const uint32_t held = TEST_PIECE_FRAMES + TEST_SHORT_FRAMES;

    audio_fresh();
    s_mic_park_at = TEST_PIECE_READS + 2U;
    s_mic_held    = held;
    task_begin(&rec_sd_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());
    task_stop();
    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    expect_recording_file("sd/r.wav", TEST_PIECE_FRAMES + (2U * TEST_CHUNK_FRAMES) + held);

    s_mic_park_at = 2U;
    s_mic_held    = TEST_SHORT_FRAMES;
    task_begin(&rec_samples_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());
    task_stop();
    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
    TEST_ASSERT_EQUAL_UINT32((2U * TEST_CHUNK_FRAMES) + TEST_SHORT_FRAMES, s_task_frames);

    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_FULL_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());
    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    fake_time_delay_hook(NULL);
    TEST_ASSERT_EQUAL_UINT32(TEST_CHUNK_FRAMES + TEST_SHORT_FRAMES, kode_audio_record_status().frames);
    audio_done();
}

/** @brief As the microphone opens, or in a nap before it does: a stop. */
static void stop_now(void)
{
    (void)kode_audio_record_stop();
}

TEST_CASE("a stop that comes while a recording opens its microphone is not lost", "[kode_audio_standard]")
{
    uint32_t frames = 1U;

    /* The codec is being opened: the recording ends as it starts, with what it already held. */
    audio_fresh();
    s_mic_held      = TEST_SHORT_FRAMES;
    s_mic_open_hook = &stop_now;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS), kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    expect_recording_file("sd/r.wav", TEST_SHORT_FRAMES);
    s_mic_open_hook = &stop_now;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_CARD_MS, &frames),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, frames);

    /* The codec is another's: the wait for it ends. */
    s_mic_opens = 0U;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_time_delay_hook(&stop_now);
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());
    fake_time_delay_hook(&stop_now);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_CARD_MS, &frames),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);
    fake_time_delay_hook(NULL);
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());

    /* The next one is not cut short by it. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_FULL_MS), kode_error());
    expect_recording_file("sd/r.wav", TEST_REC_FULL_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

TEST_CASE("a recording whose microphone would not open is no recording to stop", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_open_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_MS));
    fake_time_reset();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_sys_time_ms() < KODE_AUDIO_BUSY_MS, "nothing to wait for");
    audio_done();
}

/** @brief While a stop waits: the recording it stops ends, and another task's begins. */
static void next_recording(void)
{
    gate_open();
    wait_rec_idle();
    (void)xSemaphoreGive(s_task_go);
    (void)wait_parked();
}

TEST_CASE("a stop waits for the recording it stops, and the next one records on", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 1U;
    task_begin(&rec_sd_task);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_LONG_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    fake_time_delay_hook(&next_recording);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "the other task's records");
    gate_open();
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
    expect_recording_file("sd/r.wav", TEST_REC_CARD_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

TEST_CASE("a recording an Active Object's takes the place of before it is read is not whole", "[kode_audio_standard]")
{
    uint32_t frames = 1U;

    audio_fresh();
    s_mic_steal_at = 2U;
    TEST_ASSERT_FALSE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS));
    TEST_ASSERT_EQUAL_STRING("sd/r.wav: 100 of 3000 ms kept: another recording took the microphone", kode_error());
    expect_recording_file("sd/r.wav", TEST_CHUNK_FRAMES);

    s_mic_steal_at = 1U;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("another recording took the microphone", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);
    s_mic_now = 0U;
    audio_done();
}

/** @brief The helper's task: let a parked player go a while later. */
static void release_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(TEST_RELEASE_MS));
    gate_open();
}

TEST_CASE("a call whose turn another task's recording keeps is refused, and the recording goes on",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 2U;
    task_begin(&rec_sd_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a recording is running", kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a recording is running", kode_error());
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "it waited for the recording to end");
    task_stop();
    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);

    /* The turn is there again. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    audio_done();
}

/** @brief Storage is asked to write once the microphone is closed: park. */
static void park_last_write(void)
{
    if ( 0U != s_mic_closes )
    {
        s_store_hook = NULL;
        atomic_store(&s_is_parked, true);
        (void)xSemaphoreGive(s_parked);
        (void)xSemaphoreTake(s_gate, pdMS_TO_TICKS(TEST_WAIT_MS));
        atomic_store(&s_is_parked, false);
    }
}

TEST_CASE("a call whose turn a recording keeps is refused also while its last piece is written",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_store_hook = &park_last_write;
    task_begin(&rec_sd_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_task_start(&release_task, "t_audio3", TEST_STACK_BYTES, TEST_TASK_PRIO, NULL));

    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a recording is running", kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), "its microphone is closed");
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
    audio_done();
}

/** @brief A stop with no event block free, at one read, until a later one. Between the two, another stop. */
static void stop_while_dry(void)
{
    if ( TEST_DRY_FROM == s_mic_reads )
    {
        s_mic_dry = true;
        (void)kode_audio_record_stop();
    }
    else if ( TEST_DRY_AGAIN == s_mic_reads )
    {
        s_stop_ok = kode_audio_record_stop();
    }
    else if ( TEST_DRY_READS == s_mic_reads )
    {
        s_mic_dry = false;
    }
    else
    {
        /* As it is. */
    }
}

TEST_CASE("a stop with no event block free ends the recording once there is one", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_hook = &stop_while_dry;
    s_stop_ok  = true;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_CARD_MS), kode_error());
    TEST_ASSERT_FALSE_MESSAGE(s_stop_ok, "its microphone still records");
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    expect_recording_file("sd/r.wav", TEST_DRY_READS * TEST_CHUNK_FRAMES);
    s_mic_hook = NULL;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    audio_done();
}

TEST_CASE("a close of the microphone with no event block free can be asked again", "[kode_audio_standard][mic]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    s_mic_dry = true;
    TEST_ASSERT_FALSE(kode_audio_mic_close());
    TEST_ASSERT_EQUAL_STRING("out of memory", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_closes);
    s_mic_dry = false;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    audio_done();
}

/** @brief A tone while another task's play keeps the turn: it waits for it to end, and sounds. */
static void expect_a_play_waited_for(void)
{
    const wav_t w = wav_plain(1U, TEST_CHUNK_FRAMES);

    put_wav("a.wav", &w);
    s_park_at = 1U;
    task_begin(&play_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_task_start(&release_task, "t_audio3", TEST_STACK_BYTES, TEST_TASK_PRIO, NULL));

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
}

TEST_CASE("a call whose turn another task's play keeps waits for it to end", "[kode_audio_standard]")
{
    audio_fresh();
    expect_a_play_waited_for();
    audio_done();
}

TEST_CASE("a play is waited for after a recording, also one that failed", "[kode_audio_standard]")
{
    uint32_t frames = 0U;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_file("sd/r.wav", TEST_REC_MS), kode_error());
    expect_a_play_waited_for();
    audio_done();

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames),
                             kode_error());
    expect_a_play_waited_for();
    audio_done();

    audio_fresh();
    s_mic_open_rc = KODE_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    s_mic_open_rc = KODE_OK;
    expect_a_play_waited_for();
    audio_done();
}

TEST_CASE("a setting and a status answer while another task's record_file holds the audio turn",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 2U;
    task_begin(&rec_sd_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", TEST_VOLUME_PCT), kode_error());
    TEST_ASSERT_FALSE_MESSAGE(kode_audio_record_status().recording, "it is not the one in the background");
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "one of them waited for the recording to end");
    task_stop();
    audio_done();
}

/** @brief Fill the caller's buffer with the sentinel. */
static void samples_clear(void)
{
    for ( uint32_t i = 0U; TEST_SAMPLES_FRAMES > i; i++ )
    {
        s_samples[i] = TEST_SAMPLES_SENTINEL;
    }
}

/** @brief Whether the first @p frames of the buffer are the recording's pattern and the rest is untouched. */
static bool samples_are_recording(uint32_t frames)
{
    bool same = true;

    for ( uint32_t i = 0U; same && (TEST_SAMPLES_FRAMES > i); i++ )
    {
        if ( i < frames )
        {
            same = (smp(TEST_SEED_REC, i) == s_samples[i]);
        }
        else
        {
            same = (TEST_SAMPLES_SENTINEL == s_samples[i]);
        }
    }
    return same;
}

TEST_CASE("record_samples fills the caller's buffer and says how many frames it holds",
          "[kode_audio_standard]")
{
    uint32_t frames = UINT32_MAX;

    audio_fresh();
    samples_clear();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_TINY_MS, &frames),
                             kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_TINY_MS * TEST_FRAMES_PER_MS, s_mic_pos);
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_TINY_MS * TEST_FRAMES_PER_MS, frames);
    TEST_ASSERT_TRUE_MESSAGE(samples_are_recording(frames), "the buffer is not the recording");
    audio_done();
}

TEST_CASE("record_samples longer than a read brings every frame once", "[kode_audio_standard]")
{
    uint32_t frames = 0U;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(
        kode_audio_record_samples(s_task_samples, TEST_CAP_FRAMES, TEST_REC_FULL_MS, &frames), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_FULL_MS * TEST_FRAMES_PER_MS, frames);
    TEST_ASSERT_EQUAL_UINT32(TEST_CHUNK_FRAMES, s_mic_most);
    for ( uint32_t f = 0U; f < frames; f++ )
    {
        TEST_ASSERT_EQUAL_INT16(smp(TEST_SEED_REC, f), s_task_samples[f]);
    }
    audio_done();
}

TEST_CASE("record_samples takes no more than the room given and ignores a NULL count",
          "[kode_audio_standard]")
{
    audio_fresh();
    samples_clear();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_ROOM, TEST_REC_LONG_MS, NULL),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_SAMPLES_ROOM, s_mic_pos);
    TEST_ASSERT_TRUE_MESSAGE(samples_are_recording(TEST_SAMPLES_ROOM), "the buffer is not the recording");

    /* The longest recording is accepted. */
    samples_clear();
    TEST_ASSERT_TRUE_MESSAGE(
        kode_audio_record_samples(s_samples, TEST_SAMPLES_ROOM, KODE_AUDIO_RECORD_MAX_MS, NULL), kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_SAMPLES_ROOM, s_mic_pos);
    audio_done();
}

TEST_CASE("record_samples whose recording somebody else ends reports the frames it brought",
          "[kode_audio_standard]")
{
    uint32_t frames = UINT32_MAX;

    audio_fresh();
    samples_clear();
    s_mic_give = TEST_SHORT_FRAMES;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, frames);
    TEST_ASSERT_TRUE_MESSAGE(samples_are_recording(TEST_SHORT_FRAMES), "the buffer is not the recording");
    audio_done();
}

TEST_CASE("record_samples refuses no buffer, no room and a length of 0 or over the limit, and asks for nothing",
          "[kode_audio_standard]")
{
    uint32_t frames = UINT32_MAX;

    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_record_samples(NULL, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("no room to record into", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);

    frames = UINT32_MAX;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, 0U, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("no room to record into", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);

    frames = UINT32_MAX;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, 0U, &frames));
    TEST_ASSERT_EQUAL_STRING(TEST_LIMIT_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);

    frames = UINT32_MAX;
    TEST_ASSERT_FALSE(
        kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, KODE_AUDIO_RECORD_MAX_MS + 1U, &frames));
    TEST_ASSERT_EQUAL_STRING(TEST_LIMIT_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);

    TEST_ASSERT_FALSE(kode_audio_record_samples(NULL, 0U, 0U, NULL));
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    audio_done();
}

TEST_CASE("record_samples is refused while a recording runs in the background and asks for nothing more",
          "[kode_audio_standard]")
{
    uint32_t frames = UINT32_MAX;

    audio_fresh();
    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_LONG_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("a recording is already running", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);
    TEST_ASSERT_TRUE(kode_audio_record_status().recording);
    audio_done();
}

TEST_CASE("record_samples is refused while a sound plays in the background", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a sound is playing", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    audio_done();
}

TEST_CASE("record_samples says why the microphone would not open and reports no frames", "[kode_audio_standard]")
{
    uint32_t frames = UINT32_MAX;

    audio_fresh();
    s_mic_open_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("the microphone failed", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);

    s_mic_open_rc  = KODE_OK;
    s_answer_audio = false;
    frames         = UINT32_MAX;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("the microphone did not answer", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);
    audio_done();
}

TEST_CASE("record_samples whose microphone fails midway reports no frames and says why", "[kode_audio_standard]")
{
    uint32_t frames = UINT32_MAX;

    audio_fresh();
    s_mic_give   = TEST_SHORT_FRAMES;
    s_mic_end_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("the microphone failed", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);
    frames       = UINT32_MAX;
    s_mic_end_rc = KODE_TIMEOUT;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_EQUAL_STRING("the microphone did not answer", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, frames);
    TEST_ASSERT_EQUAL_UINT32(2U, s_mic_closes);
    audio_done();
}

TEST_CASE("record_samples is busy past the bound while another holds the codec, and works after",
          "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    TEST_ASSERT_TRUE(kode_sys_time_ms() >= KODE_AUDIO_BUSY_MS);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, NULL),
                             kode_error());
    audio_done();
}

TEST_CASE("record_start records in the background; stop keeps the frames so far; save writes the WAV",
          "[kode_audio_standard]")
{
    kode_audio_record_status_t st;

    audio_fresh();
    s_mic_park_at = 2U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_FULL_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    st = kode_audio_record_status();
    TEST_ASSERT_TRUE(st.recording);
    TEST_ASSERT_EQUAL_UINT32(0U, st.ms);
    TEST_ASSERT_EQUAL_UINT32(0U, st.frames);
    fake_time_advance_ms(TEST_ELAPSED_MS);
    TEST_ASSERT_EQUAL_UINT32(TEST_ELAPSED_MS, kode_audio_record_status().ms);
    fake_time_advance_ms(TEST_PAST_END_MS);
    st = kode_audio_record_status();
    TEST_ASSERT_TRUE(st.recording);
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_FULL_MS, st.ms);

    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    fake_time_delay_hook(NULL);
    st = kode_audio_record_status();
    TEST_ASSERT_FALSE(st.recording);
    TEST_ASSERT_EQUAL_UINT32(2U * TEST_CHUNK_FRAMES, st.frames);
    TEST_ASSERT_EQUAL_UINT32((2U * TEST_CHUNK_FRAMES) / TEST_FRAMES_PER_MS, st.ms);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_save("flash/mem.wav"), kode_error());
    expect_recording_file("flash/mem.wav", 2U * TEST_CHUNK_FRAMES);
    audio_done();
}

TEST_CASE("a recording left alone fills its time, saves in several parts and stop is then true",
          "[kode_audio_standard]")
{
    const uint32_t frames = TEST_REC_FULL_MS * TEST_FRAMES_PER_MS;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_FULL_MS), kode_error());
    wait_rec_idle();
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_EQUAL_UINT32(frames, kode_audio_record_status().frames);
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_FULL_MS, kode_audio_record_status().ms);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_save("flash/long.wav"), kode_error());
    TEST_ASSERT_TRUE(KODE_SYS_FILE_READ_MAX < kode_file_status("flash/long.wav").size);
    expect_recording_file("flash/long.wav", frames);

    /* The recording is kept: it saves again, to another file. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_save("flash/again.wav"), kode_error());
    expect_recording_file("flash/again.wav", frames);
    audio_done();
}

TEST_CASE("stop and save with nothing recorded are false with a reason and write no file",
          "[kode_audio_standard]")
{
    audio_fresh();

    /* The memory for the recording is refused: the recording that was is dropped and none is there. */
    (void)kode_audio_record_status();
    fake_psram_refuse(1U);
    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("out of memory", kode_error());
    fake_psram_refuse(0U);
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);

    TEST_ASSERT_FALSE(kode_audio_record_stop());
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_save("flash/n.wav"));
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());
    TEST_ASSERT_FALSE(kode_file_status("flash/n.wav").exists);
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_record_status().frames);
    audio_done();
}

TEST_CASE("a recording whose task has no memory says so and leaves nothing running", "[kode_audio_standard]")
{
    uint32_t frames = 0U;

    audio_fresh();
    fake_task_refuse(1U);
    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("no memory for the recording's task", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);

    /* Nothing is there to stop, and the next recording is not refused. */
    TEST_ASSERT_FALSE(kode_audio_record_stop());
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames),
                             kode_error());
    audio_done();
}

TEST_CASE("a stop while the first recording opens its microphone ends it", "[kode_audio_standard]")
{
    uint32_t frames = 0U;

    /* No recording was made before it: the one before was refused. */
    audio_fresh();
    (void)kode_audio_record_status();
    fake_psram_refuse(1U);
    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    fake_psram_refuse(0U);

    s_mic_held      = TEST_SHORT_FRAMES;
    s_mic_open_hook = &stop_now;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_CARD_MS, &frames),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, frames);
    audio_done();
}

TEST_CASE("a stop is true after a recording a call waited for, if it began", "[kode_audio_standard]")
{
    uint32_t frames = 0U;

    audio_fresh();
    (void)kode_audio_record_status();
    fake_psram_refuse(1U);
    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    fake_psram_refuse(0U);

    s_mic_open_rc = KODE_ERROR;
    TEST_ASSERT_FALSE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames));
    TEST_ASSERT_FALSE_MESSAGE(kode_audio_record_stop(), "its microphone never opened");
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());

    s_mic_open_rc = KODE_OK;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_samples(s_samples, TEST_SAMPLES_FRAMES, TEST_REC_MS, &frames),
                             kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_stop(), kode_error());
    audio_done();
}

TEST_CASE("a recording that brought no frames cannot be saved", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_give = 0U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_record_status().frames);
    TEST_ASSERT_FALSE(kode_audio_record_save("flash/n.wav"));
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());
    TEST_ASSERT_FALSE(kode_file_status("flash/n.wav").exists);
    audio_done();
}

TEST_CASE("record_start refuses a length of 0 or over the limit naming it", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_record_start(0U));
    TEST_ASSERT_EQUAL_STRING(TEST_LIMIT_TEXT, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_start(KODE_AUDIO_RECORD_MAX_MS + 1U));
    TEST_ASSERT_EQUAL_STRING(TEST_LIMIT_TEXT, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    audio_done();
}

TEST_CASE("a second record_start drops the first recording", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_MS * TEST_FRAMES_PER_MS, kode_audio_record_status().frames);

    s_mic_give = TEST_SHORT_FRAMES;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_TINY_MS), kode_error());
    wait_rec_idle();
    TEST_ASSERT_EQUAL_UINT32(2U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(TEST_SHORT_FRAMES, kode_audio_record_status().frames);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_save("flash/two.wav"), kode_error());
    expect_recording_file("flash/two.wav", TEST_SHORT_FRAMES);
    audio_done();
}

TEST_CASE("record_start while one still records stops it and starts the new one", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_FULL_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    s_mic_park_at = 0U;
    fake_time_delay_hook(&yield_release);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_TINY_MS), kode_error());
    fake_time_delay_hook(NULL);
    wait_rec_idle();
    TEST_ASSERT_EQUAL_UINT32(2U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(2U, s_mic_closes);
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_TINY_MS * TEST_FRAMES_PER_MS, kode_audio_record_status().frames);
    audio_done();
}

TEST_CASE("record_file during a background recording is refused and asks for nothing",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_LONG_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("a recording is already running", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);
    TEST_ASSERT_TRUE(kode_audio_record_status().recording);
    audio_done();
}

TEST_CASE("save during a background recording is refused and writes no file", "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_LONG_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_record_save("flash/s.wav"));
    TEST_ASSERT_EQUAL_STRING("a recording is already running", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Storage->eQueue));
    audio_done();
}

TEST_CASE("a recording that finds the codec held past the bound ends with no frames and a warning",
          "[kode_audio_standard]")
{
    const char *line;

    audio_fresh();
    fake_klog_reset();
    s_mic_open_rc = KODE_DENIED;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_record_status().frames);
    line = fake_klog_line(0U);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_NOT_NULL(strstr(line, "the recording ended early"));
    TEST_ASSERT_NOT_NULL(strstr(line, "audio is busy"));
    TEST_ASSERT_FALSE(kode_audio_record_save("flash/n.wav"));
    audio_done();
}

TEST_CASE("a recording the codec fails reads as the microphone failing, not as a storage error",
          "[kode_audio_standard]")
{
    const char *line;

    audio_fresh();
    fake_klog_reset();
    s_mic_open_rc = KODE_IO_ERROR;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();
    line = fake_klog_line(0U);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_NOT_NULL(strstr(line, "the microphone failed"));
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_record_status().frames);
    audio_done();
}

TEST_CASE("a recording that fails midway keeps what it has and warns", "[kode_audio_standard]")
{
    const char *line;

    audio_fresh();
    fake_klog_reset();
    s_mic_give   = TEST_PARTIAL_FRAMES;
    s_mic_end_rc = KODE_IO_ERROR;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_FULL_MS), kode_error());
    wait_rec_idle();
    line = fake_klog_line(0U);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_NOT_NULL(strstr(line, "the recording ended early: the microphone failed"));
    TEST_ASSERT_EQUAL_UINT32(TEST_PARTIAL_FRAMES, kode_audio_record_status().frames);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_save("flash/part.wav"), kode_error());
    expect_recording_file("flash/part.wav", TEST_PARTIAL_FRAMES);
    audio_done();
}

TEST_CASE("a recording somebody else ends keeps what it has and does not warn", "[kode_audio_standard]")
{
    audio_fresh();
    fake_klog_reset();
    s_mic_give = TEST_PARTIAL_FRAMES;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_FULL_MS), kode_error());
    wait_rec_idle();
    TEST_ASSERT_NULL(fake_klog_line(0U));
    TEST_ASSERT_EQUAL_UINT32(TEST_PARTIAL_FRAMES, kode_audio_record_status().frames);
    audio_done();
}

TEST_CASE("a recording cannot start while a sound plays in the background", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a sound is playing", kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a sound is playing", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    audio_done();
}

TEST_CASE("a save to a bad path fails and the recording is kept", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();

    TEST_ASSERT_FALSE(kode_audio_record_save("sd/../a.wav"));
    TEST_ASSERT_TRUE(strlen(kode_error()) > 0U);
    TEST_ASSERT_FALSE(kode_audio_record_save("flash/nodir/a.wav"));
    TEST_ASSERT_NOT_NULL(strstr(kode_error(), "flash/nodir/a.wav"));
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_save("flash/ok.wav"), kode_error());
    expect_recording_file("flash/ok.wav", TEST_REC_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

TEST_CASE("the status reads while another task's play holds the audio turn", "[kode_audio_standard]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    put_wav("a.wav", &w);
    s_park_at = 1U;
    task_begin(&play_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "the status waited for the play to end");

    gate_open();
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_task_done, pdMS_TO_TICKS(TEST_WAIT_MS)));
    vSemaphoreDelete(s_task_go);
    vSemaphoreDelete(s_task_done);
    audio_done();
}

TEST_CASE("64 record_stop calls against a recording that does not end post nothing, and each wait is bounded",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_LONG_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    fake_time_reset();
    for ( uint32_t i = 0U; TEST_STOP_LOOP > i; i++ )
    {
        TEST_ASSERT_FALSE(kode_audio_record_stop());
        TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    }
    TEST_ASSERT_TRUE(kode_sys_time_ms() >= (TEST_STOP_LOOP * KODE_AUDIO_BUSY_MS));
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    TEST_ASSERT_TRUE(kode_audio_record_status().recording);
    audio_done();
}

TEST_CASE("a stop that comes before the recorder asks the codec ends the recording with no frames",
          "[kode_audio_standard]")
{
    audio_fresh();

    /* This task outranks the recorder until the stop is asked, so the recorder cannot run before it. */
    const UBaseType_t prio = uxTaskPriorityGet(NULL);

    vTaskPrioritySet(NULL, TEST_HIGH_PRIO);
    TEST_ASSERT_TRUE(kode_audio_record_start(TEST_REC_LONG_MS));
    TEST_ASSERT_FALSE(kode_audio_record_stop());
    vTaskPrioritySet(NULL, prio);

    wait_rec_idle();
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_record_status().frames);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, s_mic_opens, "the codec was never asked to record");
    TEST_ASSERT_FALSE(kode_audio_record_save("flash/n.wav"));
    TEST_ASSERT_EQUAL_STRING("nothing was recorded", kode_error());

    /* The next recording is not cut short by it. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_MS * TEST_FRAMES_PER_MS, kode_audio_record_status().frames);
    audio_done();
}

/* ---- Waiting for the codec, and ending a recording that waits ---------------------------- */

static uint32_t s_naps;  /**< Naps the hook below has seen. */

/** @brief A nap with the codec held: after TEST_BUSY_NAPS of them, give the codec back. */
static void free_codec_hook(void)
{
    s_naps++;
    if ( TEST_BUSY_NAPS == s_naps )
    {
        (void)kode_block_audio_stream_close();
    }
    fake_time_delay_hook(&free_codec_hook);
}

TEST_CASE("a recording started while the codec is held waits for it and then records", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    s_naps = 0U;
    fake_time_delay_hook(&free_codec_hook);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();
    fake_time_delay_hook(NULL);

    TEST_ASSERT_TRUE(TEST_BUSY_NAPS <= s_naps);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(TEST_REC_MS * TEST_FRAMES_PER_MS, kode_audio_record_status().frames);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_save("flash/w.wav"), kode_error());
    expect_recording_file("flash/w.wav", TEST_REC_MS * TEST_FRAMES_PER_MS);
    audio_done();
}

/** @brief A nap with the codec held: stop the recording that waits for it. */
static void stop_waiting_hook(void)
{
    s_naps++;
    if ( 1U == s_naps )
    {
        (void)kode_audio_record_stop();
    }
    fake_time_delay_hook(&stop_waiting_hook);
}

TEST_CASE("a recording that waits for the codec gives up at once when it is stopped", "[kode_audio_standard]")
{
    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_klog_reset();
    s_naps = 0U;
    fake_time_delay_hook(&stop_waiting_hook);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    wait_rec_idle();
    fake_time_delay_hook(NULL);

    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_EQUAL_UINT32(0U, kode_audio_record_status().frames);
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    /* The stop runs in the recorder's own nap here, so it waits for itself and
     * says it is busy, a line of its own; the recorder says nothing. */
    for ( uint32_t i = 0U; fake_klog_count() > i; i++ )
    {
        TEST_ASSERT_NULL_MESSAGE(strstr(fake_klog_line(i), "the recording ended early"),
                                 "a stopped recording is not a failed one");
    }
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    audio_done();
}

/** @brief The clock hook of two tasks that nap: yield, armed all along. */
static void yield_nap(void)
{
    fake_time_delay_hook(&yield_nap);
    vTaskDelay(1U);
}

TEST_CASE("a stop does not wait for a recording's own wait for the codec", "[kode_audio_standard]")
{
    uint32_t t0    = 0U;
    uint32_t spent = 0U;
    bool     idle  = false;

    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_time_delay_hook(&yield_nap);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_MS), kode_error());
    t0    = kode_sys_time_ms();
    idle  = kode_audio_record_stop();
    spent = kode_sys_time_ms() - t0;
    fake_time_delay_hook(NULL);

    TEST_ASSERT_TRUE(idle);
    TEST_ASSERT_LESS_THAN_UINT32(KODE_AUDIO_BUSY_MS / 2U, spent);
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    audio_done();
}

/** @brief The clock hook of a stop: the recorder leaves its first read, and, naps later, the one after the close. */
static void two_gates(void)
{
    s_naps++;
    if ( 1U == s_naps )
    {
        s_mic_park_at = 2U;
        gate_open();
    }
    else if ( TEST_BUSY_NAPS == s_naps )
    {
        gate_open();
    }
    else
    {
        /* It stays where it is. */
    }
    vTaskDelay(TEST_MEET_TICKS);
    fake_time_delay_hook(&two_gates);
}

TEST_CASE("a stop waits until what the microphone held is in the memory", "[kode_audio_standard]")
{
    bool idle = false;

    audio_fresh();
    s_mic_held    = TEST_SHORT_FRAMES;
    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_FULL_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());
    s_naps = 0U;
    fake_time_delay_hook(&two_gates);
    idle = kode_audio_record_stop();
    fake_time_delay_hook(NULL);

    TEST_ASSERT_TRUE(idle);
    TEST_ASSERT_FALSE(kode_audio_record_status().recording);
    TEST_ASSERT_EQUAL_UINT32(TEST_CHUNK_FRAMES + TEST_SHORT_FRAMES, kode_audio_record_status().frames);
    audio_done();
}

TEST_CASE("a sound or a tone during a background recording is refused at once and the recording goes on",
          "[kode_audio_standard]")
{
    audio_fresh();
    s_mic_park_at = 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_record_start(TEST_REC_LONG_MS), kode_error());
    TEST_ASSERT_TRUE(wait_parked());

    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_play("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a recording is running", kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_start("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a recording is running", kode_error());
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING("audio is busy: a recording is running", kode_error());
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING("audio is busy: a recording is running", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, kode_sys_time_ms());
    TEST_ASSERT_EQUAL_UINT32(0U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);

    /* Settings still work, and the recording is still there. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", TEST_VOLUME_PCT), kode_error());
    TEST_ASSERT_TRUE(kode_audio_record_status().recording);
    audio_done();
}

/* ---- The stream a task writes itself -------------------------------------------
 *
 * kode_audio_stream_open(), _write() and _close(): the speaker stays open
 * between the writes, so sound made a piece at a time has no gap in it. The
 * stream is the app's one: while it is open every other sound is refused at
 * once, and AO_Audio closes it after KODE_AUDIO_STREAM_IDLE_MS without a write.
 */

#define TEST_STREAM_FRAMES 960U   /**< Frames one write of a stream case carries: 20 ms. */
#define TEST_STREAM_MS     250U   /**< How long such a write may wait for room, ms.      */
#define TEST_STREAM_FITS   100U   /**< Frames a ring that is nearly full still takes.    */

/** @brief What every call fails with while the app's stream is open. */
#define TEST_STREAM_BUSY "audio is busy: a stream is open"

/** @brief What a write or a close fails with when there is no stream. */
#define TEST_STREAM_NONE "no stream is open"

/** @brief What the first write into a stream AO_Audio closed fails with. */
#define TEST_STREAM_GONE "the stream is no longer open: it was closed, or went 10 s without a write"

/** @brief Fill @p out with @p n frames of pattern @p seed, from frame @p from on. */
static void stream_fill(int16_t *out, uint32_t seed, uint32_t from, uint32_t n)
{
    for ( uint32_t i = 0U; i < n; i++ )
    {
        out[i] = smp(seed, from + i);
    }
}

TEST_CASE("a stream written in two pieces plays them in order through one open and one close",
          "[kode_audio_standard][stream]")
{
    static int16_t a[TEST_STREAM_FRAMES];
    static int16_t b[TEST_STREAM_FRAMES];
    uint32_t       taken = 0U;

    stream_fill(a, TEST_SEED_A, 0U, TEST_STREAM_FRAMES);
    stream_fill(b, TEST_SEED_A, TEST_STREAM_FRAMES, TEST_STREAM_FRAMES);
    audio_fresh();

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_write(a, TEST_STREAM_FRAMES, TEST_STREAM_MS, &taken),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_STREAM_FRAMES, taken);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(TEST_STREAM_MS, s_last_ms, "the wait is the caller's");
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_write(b, TEST_STREAM_FRAMES, TEST_STREAM_MS, NULL),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, s_opens, "the speaker stays open between writes");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, s_closes, "and is not closed between them");

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_closes);
    TEST_ASSERT_EQUAL_UINT32(2U, s_writes);
    TEST_ASSERT_EQUAL_UINT32(2U * TEST_STREAM_FRAMES, s_cap_n);
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_A, 0U, 2U * TEST_STREAM_FRAMES));
    audio_done();
}

TEST_CASE("a stream opened with two channels hands the speaker left-right pairs",
          "[kode_audio_standard][stream]")
{
    static int16_t pairs[2U * TEST_STREAM_FRAMES];

    audio_fresh();
    s_cap_off = true;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(2U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_write(pairs, TEST_STREAM_FRAMES, TEST_STREAM_MS, NULL),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT8(2U, s_last_channels);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(TEST_STREAM_FRAMES, s_seen, "frames, not samples");
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    audio_done();
}

TEST_CASE("a stream of neither one nor two channels is refused before anything is asked",
          "[kode_audio_standard][stream]")
{
    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_stream_open(0U));
    TEST_ASSERT_EQUAL_STRING("a stream has 1 or 2 channels", kode_error());
    TEST_ASSERT_FALSE(kode_audio_stream_open(3U));
    TEST_ASSERT_EQUAL_STRING("a stream has 1 or 2 channels", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Audio->eQueue));
    audio_done();
}

TEST_CASE("a write or a close with no stream open is refused and reaches nothing",
          "[kode_audio_standard][stream]")
{
    static int16_t frames[TEST_STREAM_FRAMES];
    uint32_t       taken = TEST_STREAM_FRAMES;

    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_stream_write(frames, TEST_STREAM_FRAMES, TEST_STREAM_MS, &taken));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_NONE, kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, taken, "a refused write took nothing");
    TEST_ASSERT_FALSE(kode_audio_stream_close());
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_NONE, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_writes);
    TEST_ASSERT_EQUAL_UINT32(0U, s_closes);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());
    TEST_ASSERT_FALSE(kode_audio_stream_write(NULL, TEST_STREAM_FRAMES, TEST_STREAM_MS, &taken));
    TEST_ASSERT_EQUAL_STRING("no frames to write", kode_error());
    TEST_ASSERT_FALSE(kode_audio_stream_write(frames, 0U, TEST_STREAM_MS, &taken));
    TEST_ASSERT_EQUAL_STRING("no frames to write", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_writes);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    audio_done();
}

TEST_CASE("a second open while the stream is open is refused at once",
          "[kode_audio_standard][stream]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());

    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_stream_open(1U));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, kode_sys_time_ms(), "it does not wait for the speaker");
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    TEST_ASSERT_EQUAL_UINT32(2U, s_opens);
    audio_done();
}

/* A writer that does not wait reads how much went in and keeps the rest: the
 * stream stays open, and what follows goes in behind what was taken. */
TEST_CASE("a full stream takes what fits, says how much, and stays open",
          "[kode_audio_standard][stream]")
{
    static int16_t frames[TEST_STREAM_FRAMES];
    uint32_t       taken = 0U;

    stream_fill(frames, TEST_SEED_B, 0U, TEST_STREAM_FRAMES);
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());

    s_take_max = TEST_STREAM_FITS;
    TEST_ASSERT_FALSE(kode_audio_stream_write(frames, TEST_STREAM_FRAMES, 0U, &taken));
    TEST_ASSERT_EQUAL_UINT32(TEST_STREAM_FITS, taken);
    TEST_ASSERT_EQUAL_STRING("the stream is full: 100 of 960 frames written", kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, s_last_ms, "no wait was asked for");

    s_take_max = UINT32_MAX;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_write(&frames[taken], TEST_STREAM_FRAMES - taken,
                                                     TEST_STREAM_MS, &taken),
                             kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_STREAM_FRAMES - TEST_STREAM_FITS, taken);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, s_opens, "the stream was not opened again");
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    TEST_ASSERT_TRUE(cap_is(0U, TEST_SEED_B, 0U, TEST_STREAM_FRAMES));
    audio_done();
}

TEST_CASE("every other sound and recording is refused at once while the stream is open",
          "[kode_audio_standard][stream]")
{
    static int16_t buf[TEST_SAMPLES_FRAMES];

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());

    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_play("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_start("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_samples(buf, TEST_SAMPLES_FRAMES));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_samples(buf, TEST_SAMPLES_FRAMES, TEST_REC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, kode_sys_time_ms(), "none of them waited");
    TEST_ASSERT_EQUAL_UINT32(1U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);

    /* The settings take no turn, and the speaker is free once it is closed. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", TEST_VOLUME_PCT), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    audio_done();
}

/* AO_Audio closes a stream nobody writes to. The task that left it finds out
 * on its next write, once, and from then on there is no stream. */
TEST_CASE("a stream closed for silence says so on the next write, and a new one opens",
          "[kode_audio_standard][stream]")
{
    static int16_t frames[TEST_STREAM_FRAMES];
    uint32_t       taken = TEST_STREAM_FRAMES;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());

    s_stream_now = 0U;   /* AO_Audio closed it */
    TEST_ASSERT_FALSE(kode_audio_stream_write(frames, TEST_STREAM_FRAMES, TEST_STREAM_MS, &taken));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_GONE, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, taken);
    TEST_ASSERT_FALSE(kode_audio_stream_write(frames, TEST_STREAM_FRAMES, TEST_STREAM_MS, &taken));
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_NONE, kode_error());
    TEST_ASSERT_FALSE(kode_audio_stream_close());
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_NONE, kode_error());

    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, s_writes, "nothing reached the speaker");
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());
    TEST_ASSERT_EQUAL_UINT32(2U, s_opens);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_write(frames, TEST_STREAM_FRAMES, TEST_STREAM_MS, &taken),
                             kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    audio_done();
}

/* The task that forgot its stream never writes again and never closes: the
 * speaker is everybody's again all the same. */
TEST_CASE("a forgotten stream closed for silence does not keep the speaker",
          "[kode_audio_standard][stream]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());

    s_stream_now = 0U;   /* AO_Audio closed it */
    fake_time_reset();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2U, s_opens, "the tone had the speaker");
    TEST_ASSERT_TRUE_MESSAGE(kode_sys_time_ms() < KODE_AUDIO_BUSY_MS, "without waiting for it");

    TEST_ASSERT_FALSE(kode_audio_stream_close());
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_NONE, kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    audio_done();
}

TEST_CASE("a speaker that never answers a stream's open is reported, and the next open works",
          "[kode_audio_standard][stream]")
{
    audio_fresh();
    s_answer_audio = false;
    TEST_ASSERT_FALSE(kode_audio_stream_open(1U));
    TEST_ASSERT_EQUAL_STRING("the speaker did not answer", kode_error());
    TEST_ASSERT_FALSE(kode_audio_stream_close());
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_NONE, kode_error());
    drain(AO_Audio);

    s_answer_audio = true;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());
    audio_done();
}

/* ---- The microphone a task reads itself ----------------------------------------
 *
 * kode_audio_mic_open(), _read() and _close(): the stream turned round. The
 * recording has no length of its own, what is read has no holes, and while it
 * runs every other sound and recording is refused at once. One that ended by
 * itself leaves the codec to the rest and what it held to its reader.
 */

#define TEST_MIC_FRAMES 960U  /**< Frames one read of a microphone case asks for: 20 ms. */
#define TEST_MIC_MS     250U  /**< How long such a read may wait for them, ms.           */
#define TEST_MIC_SOME   100U  /**< Frames that had arrived when a wait ran out.          */

/** @brief What every call fails with while the app's microphone records. */
#define TEST_MIC_BUSY "audio is busy: the microphone is open"

/** @brief What a read or a close fails with when the microphone is not open. */
#define TEST_MIC_NONE "the microphone is not open"

/** @brief What the read that finds a reader too slow fails with. */
#define TEST_MIC_LATE "the recording ended: the microphone was not read for 5 s"

/** @brief Whether @p frames hold @p n frames of the recording from frame @p from on. */
static bool mic_is(const int16_t *frames, uint32_t from, uint32_t n)
{
    bool same = true;

    for ( uint32_t i = 0U; same && (i < n); i++ )
    {
        same = (smp(TEST_SEED_REC, from + i) == frames[i]);
    }
    return same;
}

TEST_CASE("a microphone read in two pieces hands them over in order through one open and one close",
          "[kode_audio_standard][mic]")
{
    static int16_t frames[TEST_MIC_FRAMES];
    uint32_t       got = 0U;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, &got), kode_error());
    TEST_ASSERT_EQUAL_STRING("", kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_MIC_FRAMES, got);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(TEST_MIC_MS, s_mic_ms, "the wait is the caller's");
    TEST_ASSERT_TRUE(mic_is(frames, 0U, TEST_MIC_FRAMES));
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, 0U, NULL), kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_ms);
    TEST_ASSERT_TRUE(mic_is(frames, TEST_MIC_FRAMES, TEST_MIC_FRAMES));
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_closes);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_closes);
    audio_done();
}

TEST_CASE("a read or a close with no microphone open is refused and reaches nothing",
          "[kode_audio_standard][mic]")
{
    static int16_t frames[TEST_MIC_FRAMES];
    uint32_t       got = TEST_MIC_FRAMES;

    audio_fresh();
    TEST_ASSERT_FALSE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, &got));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_NONE, kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, got, "a refused read brought nothing");
    TEST_ASSERT_FALSE(kode_audio_mic_close());
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_NONE, kode_error());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_FALSE(kode_audio_mic_read(NULL, TEST_MIC_FRAMES, TEST_MIC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING("no room to record into", kode_error());
    TEST_ASSERT_FALSE(kode_audio_mic_read(frames, 0U, TEST_MIC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING("no room to record into", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_reads);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    TEST_ASSERT_FALSE(kode_audio_mic_close());
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_NONE, kode_error());
    audio_done();
}

TEST_CASE("a read whose wait runs out says how far it got, and the microphone stays open",
          "[kode_audio_standard][mic]")
{
    static int16_t frames[TEST_MIC_FRAMES];
    uint32_t       got = 0U;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    s_mic_give   = TEST_MIC_SOME;
    s_mic_end_rc = KODE_TIMEOUT;
    TEST_ASSERT_FALSE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, &got));
    TEST_ASSERT_EQUAL_STRING("100 of 960 frames have arrived", kode_error());
    TEST_ASSERT_EQUAL_UINT32(TEST_MIC_SOME, got);
    TEST_ASSERT_TRUE(mic_is(frames, 0U, TEST_MIC_SOME));

    s_mic_give = UINT32_MAX;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, &got), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(mic_is(frames, TEST_MIC_SOME, TEST_MIC_FRAMES), "with no hole after it");
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}

TEST_CASE("a second open while the microphone is open is refused at once",
          "[kode_audio_standard][mic]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, kode_sys_time_ms(), "it does not wait for the microphone");
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}

TEST_CASE("every other sound and recording is refused at once while the microphone is open",
          "[kode_audio_standard][mic]")
{
    static int16_t buf[TEST_SAMPLES_FRAMES];

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());

    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_play("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_start("flash/a.wav"));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_play_samples(buf, TEST_SAMPLES_FRAMES));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_stream_open(1U));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_file("flash/r.wav", TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_samples(buf, TEST_SAMPLES_FRAMES, TEST_REC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_FALSE(kode_audio_record_start(TEST_REC_MS));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_BUSY, kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, kode_sys_time_ms(), "none of them waited");
    TEST_ASSERT_EQUAL_UINT32(0U, s_opens);
    TEST_ASSERT_EQUAL_UINT32(1U, s_mic_opens);

    /* The settings take no turn, and the codec is free once it is closed. */
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_set("volume", TEST_VOLUME_PCT), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    audio_done();
}

TEST_CASE("the microphone is refused at once while the stream is open, a sound plays or a recording runs",
          "[kode_audio_standard][mic]")
{
    const wav_t w = wav_plain(TEST_SEED_A, TEST_LONG_FRAMES);

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_open(1U), kode_error());
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING(TEST_STREAM_BUSY, kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_stream_close(), kode_error());

    put_wav("a.wav", &w);
    s_park_at = s_writes + 1U;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_play_start("flash/a.wav"), kode_error());
    TEST_ASSERT_TRUE(wait_parked());
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING("audio is busy: a sound is playing", kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, s_mic_opens);
    audio_done();
}

/* A reader that falls behind loses no frame of what it was given: the ring
 * ends the recording, and the codec is the others' before the last is read. */
TEST_CASE("a microphone read too late ends, and what it held is still read",
          "[kode_audio_standard][mic]")
{
    static int16_t frames[TEST_MIC_FRAMES];
    uint32_t       got = 0U;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    s_mic_now    = 0U;   /* its ring ran full */
    s_mic_give   = TEST_MIC_FRAMES + TEST_MIC_SOME;
    s_mic_end_rc = KODE_NO_RESOURCES;

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, &got), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());

    TEST_ASSERT_FALSE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, &got));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_LATE, kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(TEST_MIC_SOME, got, "the last of them came with the reason");
    TEST_ASSERT_TRUE(mic_is(frames, TEST_MIC_FRAMES, TEST_MIC_SOME));
    TEST_ASSERT_FALSE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, &got));
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_LATE, kode_error());
    TEST_ASSERT_EQUAL_UINT32(0U, got);

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, s_mic_closes, "there was nothing left to close");
    audio_done();
}

TEST_CASE("a microphone that failed and one that was ended say so on the read",
          "[kode_audio_standard][mic]")
{
    static int16_t frames[TEST_MIC_FRAMES];

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    s_mic_give   = 0U;
    s_mic_end_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING("the microphone failed", kode_error());
    s_mic_end_rc = KODE_DENIED;
    TEST_ASSERT_FALSE(kode_audio_mic_read(frames, TEST_MIC_FRAMES, TEST_MIC_MS, NULL));
    TEST_ASSERT_EQUAL_STRING("the recording was ended", kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}

/* The task that forgot its microphone never reads again and never closes: its
 * ring ran full, and the codec is everybody's again all the same. */
TEST_CASE("a forgotten microphone does not keep the codec, and a new one opens",
          "[kode_audio_standard][mic]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    s_mic_now = 0U;
    fake_time_reset();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_tone(TEST_TONE_HZ, TEST_SHORT_TONE_MS), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_sys_time_ms() < KODE_AUDIO_BUSY_MS, "without waiting for it");
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_EQUAL_UINT32(2U, s_mic_opens);
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}

TEST_CASE("a microphone that ended by itself closes while another task's recording keeps the turn",
          "[kode_audio_standard][mic]")
{
    uint32_t got = 1U;

    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    s_mic_now     = 0U;   /* nobody read it */
    s_mic_park_at = 2U;
    task_begin(&rec_sd_task);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_task_go));
    TEST_ASSERT_TRUE(wait_parked());

    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(atomic_load(&s_is_parked), "the other task's records on");
    TEST_ASSERT_FALSE(kode_audio_mic_read(s_samples, TEST_MIC_FRAMES, 0U, &got));
    TEST_ASSERT_EQUAL_STRING("the microphone is not open", kode_error());
    task_stop();
    TEST_ASSERT_TRUE_MESSAGE(s_task_ok, s_task_error);
    audio_done();
}

TEST_CASE("the microphone's open says why it was refused, and the next one works",
          "[kode_audio_standard][mic]")
{
    audio_fresh();
    s_mic_open_rc = KODE_NO_RESOURCES;
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING("out of memory", kode_error());
    s_mic_open_rc = KODE_IO_ERROR;
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING("the microphone failed", kode_error());
    TEST_ASSERT_FALSE(kode_audio_mic_close());
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_NONE, kode_error());

    s_mic_open_rc = KODE_OK;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}

TEST_CASE("a microphone that never answers its open is reported, and the next open works",
          "[kode_audio_standard][mic]")
{
    audio_fresh();
    s_answer_audio = false;
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING("the microphone did not answer", kode_error());
    drain(AO_Audio);

    s_answer_audio = true;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}

TEST_CASE("a microphone that never answers its close is reported, and is not the app's any more",
          "[kode_audio_standard][mic]")
{
    audio_fresh();
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    s_answer_audio = false;
    TEST_ASSERT_FALSE(kode_audio_mic_close());
    TEST_ASSERT_EQUAL_STRING("the microphone did not answer", kode_error());
    drain(AO_Audio);
    TEST_ASSERT_FALSE(kode_audio_mic_close());
    TEST_ASSERT_EQUAL_STRING(TEST_MIC_NONE, kode_error());

    s_answer_audio = true;
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}

TEST_CASE("the microphone is busy past the bound while another holds the codec, and works after",
          "[kode_audio_standard][mic]")
{
    audio_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, 1U));
    fake_time_reset();
    TEST_ASSERT_FALSE(kode_audio_mic_open());
    TEST_ASSERT_EQUAL_STRING("audio is busy", kode_error());
    TEST_ASSERT_TRUE(kode_sys_time_ms() >= KODE_AUDIO_BUSY_MS);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_block_audio_stream_close());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_open(), kode_error());
    TEST_ASSERT_TRUE_MESSAGE(kode_audio_mic_close(), kode_error());
    audio_done();
}
