/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_sys_audio.c
 * @brief Audio through AO_Audio: the commands, the requests and the blocking calls.
 */
#include "kode_sys.h"
#include "kode_sys_internal.h"
#include "kode_sys_priv.h"

#include "kaos.h"
#include "khal_sync.h"
#include "kdrv_es8311.h"
#include "kes_fields.h"
#include "ktone.h"

#include <stddef.h>

_Static_assert(KODE_SYS_AUDIO_RATE_HZ == KDRV_ES8311_RATE_HZ,
               "the facade's sample rate is the codec's");
_Static_assert(KODE_SYS_AUDIO_BUF_SECONDS == KDRV_ES8311_BUF_SECONDS,
               "the facade's longest sound is the codec buffer's");
_Static_assert(KODE_SYS_AUDIO_STREAM_FRAMES == KDRV_ES8311_STREAM_FRAMES,
               "the facade's stream window is the codec ring's");
_Static_assert(KODE_SYS_AUDIO_MIC_FRAMES == KDRV_ES8311_MIC_FRAMES,
               "the facade's reader window is the codec ring's");
_Static_assert(KODE_SYS_AUDIO_HZ_MIN == KTONE_HZ_MIN, "the facade's lowest tone is the detector's");
_Static_assert(KODE_SYS_AUDIO_HZ_MAX == KTONE_HZ_MAX, "the facade's highest tone is the detector's");

/* ---- The answer's payload against the driver's type it carries ---- */
_Static_assert(sizeof(kode_sys_audio_info_t) == sizeof(kdrv_es8311_info_t), "the info is the driver's");
_Static_assert(offsetof(kode_sys_audio_info_t, present) == offsetof(kdrv_es8311_info_t, present),
               "present where the driver's is");
_Static_assert(offsetof(kode_sys_audio_info_t, open) == offsetof(kdrv_es8311_info_t, open),
               "open where the driver's is");
_Static_assert(offsetof(kode_sys_audio_info_t, busy) == offsetof(kdrv_es8311_info_t, busy),
               "busy where the driver's is");
_Static_assert(offsetof(kode_sys_audio_info_t, bits) == offsetof(kdrv_es8311_info_t, bits),
               "bits where the driver's is");
_Static_assert(offsetof(kode_sys_audio_info_t, volume) == offsetof(kdrv_es8311_info_t, volume),
               "volume where the driver's is");
_Static_assert(offsetof(kode_sys_audio_info_t, mic_db) == offsetof(kdrv_es8311_info_t, mic_db),
               "mic_db where the driver's is");
_Static_assert(offsetof(kode_sys_audio_info_t, mute) == offsetof(kdrv_es8311_info_t, mute),
               "mute where the driver's is");
_Static_assert(KODE_SYS_AUDIO_PATH_MAX == KODE_PATH_MAX, "the facade's path is AO_Audio's");

/* ---- Audio state: one claim for the waiting calls ---- */
static khal_mutex_t s_audio_lock;             /**< Guards the busy flags and the generation. */
static khal_sem_t   s_audio_sem;              /**< The waiting calls sleep here.      */
static bool         s_audio_busy;             /**< A waiting audio call holds the claim. */
static uint32_t     s_audio_gen;              /**< Never 0.                           */
static uint32_t     s_audio_rc;               /**< The activity's kode_status_t.      */
static uint32_t     s_audio_ack;              /**< Whose answer that is.              */
static khal_sem_t   s_audio_info_sem;         /**< kode_block_audio_info() sleeps here. */
static bool         s_audio_info_busy;        /**< An info call holds its claim.      */
static uint32_t     s_audio_info_ack;         /**< Whose info answer that is.         */
static kdrv_es8311_info_t s_audio_info;       /**< What AO_Audio answers an info call into. */
static bool         s_stream_on;              /**< The claim is an open stream's. Guarded by s_audio_lock. */
static uint32_t     s_stream_id;              /**< The driver's number of that stream. Guarded by s_audio_lock. */
static uint8_t      s_stream_channels;        /**< What its writer said it writes. Guarded by s_audio_lock. */
static uint32_t     s_mic_id;                 /**< The claim is this reader's; 0: no reader's. Guarded by s_audio_lock. */
static uint32_t     s_audio_mic_open;         /**< The number AO_Audio answers a reader's open with. */

/** @brief How long kode_block_audio_info() waits for AO_Audio: a liveness bound. */
#define KODE_AUDIO_INFO_WAIT_MS  100U
/** @brief On top of a sound's own length: opening the codec and the settling either side of it. */
#define KODE_AUDIO_WAIT_MARGIN_MS  3000U

void kode_sys_audio_init(void)
{
    s_audio_sem       = khal_sem_create();
    s_audio_lock      = khal_mutex_create();
    s_audio_busy      = false;
    s_audio_gen       = 0U;
    s_audio_info_sem  = khal_sem_create();
    s_audio_info_busy = false;
    s_audio_info_ack  = 0U;
    s_mic_id          = 0U;
}

/*
 * ---- Audio ----
 * The calls that wait share one claim, one semaphore and one generation counter.
 */

/** @brief Frames per millisecond at the one sample rate. */
#define KODE_AUDIO_FRAMES_PER_MS  (KODE_SYS_AUDIO_RATE_HZ / KODE_SYS_MS_PER_S)

/** @brief The longest sound one call carries, in milliseconds. */
#define KODE_AUDIO_MS_MAX  (KODE_SYS_AUDIO_BUF_SECONDS * KODE_SYS_MS_PER_S)

/**
 * @brief Draw the next audio generation. Call with s_audio_lock held.
 * @return A tag that is never 0.
 */
static uint32_t audio_gen_bump(void)
{
    s_audio_gen += 1U;
    if ( 0U == s_audio_gen )
    {
        s_audio_gen = 1U;
    }
    return s_audio_gen;
}

/**
 * @brief Whether the stream this file opened is the one the driver has open.
 *        Call with s_audio_lock held.
 *
 * The driver numbers its streams: one that ended has no number, and one an
 * Active Object opened afterwards has another.
 *
 * @return true while that stream takes writes.
 */
static bool stream_alive(void)
{
    uint32_t const now = kdrv_es8311_stream_id();

    return (0U != now) && (s_stream_id == now);
}

/**
 * @brief Take the audio claim and draw a generation for this call.
 *
 * A stream holds the claim from its open to its close. AO_Audio closes one
 * nobody writes to (KODE_SYS_AUDIO_STREAM_IDLE_MS) and cannot say so here, so
 * a claim whose stream is no longer the one the driver has open is nobody's,
 * and this call takes it. kode_block_audio_stream_close() gives up the
 * stream's mark before it shuts the ring, so a close that is draining is
 * never read that way. A reader's claim goes the same way once its recording
 * has ended by itself.
 *
 * @param[out] gen This call's own tag.
 * @return true when this caller took it, and must release it again.
 */
static bool audio_claim(uint32_t *gen)
{
    bool took = false;

    khal_mutex_lock(s_audio_lock);
    if ( s_audio_busy && s_stream_on && !stream_alive() )
    {
        s_stream_on  = false;
        s_audio_busy = false;
    }
    if ( s_audio_busy && (0U != s_mic_id) && !kdrv_es8311_mic_on(s_mic_id) )
    {
        s_mic_id     = 0U;
        s_audio_busy = false;
    }
    if ( !s_audio_busy )
    {
        s_audio_busy = true;
        took         = true;
        *gen         = audio_gen_bump();
    }
    khal_mutex_unlock(s_audio_lock);
    return took;
}

/** @brief Give the audio claim back. */
static void audio_release(void)
{
    khal_mutex_lock(s_audio_lock);
    s_audio_busy = false;
    khal_mutex_unlock(s_audio_lock);
}

/**
 * @brief Take the info claim and draw a generation for this call.
 * @param[out] gen This call's own tag.
 * @return true when this caller took it, and must release it again.
 */
static bool audio_info_claim(uint32_t *gen)
{
    bool took = false;

    khal_mutex_lock(s_audio_lock);
    if ( !s_audio_info_busy )
    {
        s_audio_info_busy = true;
        took              = true;
        *gen              = audio_gen_bump();
    }
    khal_mutex_unlock(s_audio_lock);
    return took;
}

/** @brief Give the info claim back. */
static void audio_info_release(void)
{
    khal_mutex_lock(s_audio_lock);
    s_audio_info_busy = false;
    khal_mutex_unlock(s_audio_lock);
}

/**
 * @brief How long to wait for @p frames to move: their own length plus KODE_AUDIO_WAIT_MARGIN_MS.
 * @param frames How many.
 * @return Milliseconds.
 */
static uint32_t audio_wait_ms(uint32_t frames)
{
    return (frames / KODE_AUDIO_FRAMES_PER_MS) + KODE_AUDIO_WAIT_MARGIN_MS;
}

kode_status_t kode_sys_audio_tone(uint16_t hz, uint16_t ms, uint8_t amp_pct)
{
    if ( (KODE_SYS_AUDIO_HZ_MIN > hz) || (KODE_SYS_AUDIO_HZ_MAX < hz) )
    {
        return KODE_DENIED;
    }
    if ( (0U == ms) || (0U == amp_pct) || (KODE_SYS_AUDIO_AMP_MAX_PCT < amp_pct) )
    {
        return KODE_DENIED;
    }
    return kode_sys_cmd_post(AO_Audio, audio_tone_evt(hz, ms, amp_pct),
                             KQP_AUDIO_CMD_MARGIN);
}

/**
 * @brief What a setting's request came to.
 * @param taken What audio_setting_request() answered.
 * @return KODE_OK when taken, KODE_NO_RESOURCES when the pool was dry.
 */
static kode_status_t audio_setting_rc(bool taken)
{
    kode_status_t rc = KODE_NO_RESOURCES;

    if ( taken )
    {
        rc = KODE_OK;
    }
    return rc;
}

kode_status_t kode_sys_audio_volume(uint8_t pct)
{
    if ( KDRV_ES8311_VOL_MAX < pct )
    {
        return KODE_DENIED;
    }
    return audio_setting_rc(audio_setting_request((uint16_t)KDRV_ES_VOL, (int32_t)pct));
}

kode_status_t kode_sys_audio_mic_gain(uint8_t db)
{
    if ( KDRV_ES8311_MIC_DB_MAX < db )
    {
        return KODE_DENIED;
    }
    return audio_setting_rc(audio_setting_request((uint16_t)KDRV_ES_MIC_DB, (int32_t)db));
}

kode_status_t kode_sys_audio_mute(bool on)
{
    int32_t value = 0;

    if ( on )
    {
        value = 1;
    }
    return audio_setting_rc(audio_setting_request((uint16_t)KDRV_ES_OUT_MUTE, value));
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
void kode_sys_audio_record_stop(void)
{
    audio_rec_stop_request();
}

kode_status_t kode_block_audio_info(kdrv_es8311_info_t *out)
{
    kode_status_t rc  = KODE_TIMEOUT;
    uint32_t      gen = 0U;

    if ( NULL == out )
    {
        return KODE_DENIED;
    }
    if ( !audio_info_claim(&gen) )
    {
        return KODE_DENIED;
    }
    /* AO_Audio fills this file's struct, not the caller's: the wait is bounded and can end first. */
    audio_info_request((void *)&s_audio_info, s_audio_info_sem, gen, &s_audio_info_ack);
    if ( kode_sys_answer_await(s_audio_info_sem, &s_audio_info_ack, gen, KODE_AUDIO_INFO_WAIT_MS) )
    {
        *out = s_audio_info;
        rc   = KODE_OK;
    }
    audio_info_release();
    return rc;
}

/* ---- The stream: the open takes the audio claim and the close gives it back ---- */

kode_status_t kode_block_audio_stream_open(uint32_t rate_hz, uint8_t channels)
{
    kode_status_t rc  = KODE_TIMEOUT;
    uint32_t      gen = 0U;

    if ( (KODE_SYS_AUDIO_RATE_HZ != rate_hz)
        || ((KODE_SYS_AUDIO_CHANNELS_MONO != channels)
            && (KODE_SYS_AUDIO_CHANNELS_STEREO != channels)) )
    {
        return KODE_DENIED;
    }
    if ( !audio_claim(&gen) )
    {
        return KODE_DENIED;
    }
    s_audio_rc = (uint32_t)KODE_ERROR;
    audio_stream_open_request(&s_audio_rc, s_audio_sem, gen, &s_audio_ack);
    if ( kode_sys_answer_await(s_audio_sem, &s_audio_ack, gen, KODE_AUDIO_WAIT_MARGIN_MS) )
    {
        rc = (kode_status_t)s_audio_rc;
    }
    else
    {
        /* A stream that starts after this gives up has nobody to close it: the queued close shuts it down. */
        audio_stream_close_request(NULL, NULL, 0U, NULL);
    }
    if ( KODE_OK == rc )
    {
        khal_mutex_lock(s_audio_lock);
        s_stream_on       = true;
        s_stream_id       = kdrv_es8311_stream_id();
        s_stream_channels = channels;
        khal_mutex_unlock(s_audio_lock);
    }
    else
    {
        audio_release();
    }
    return rc;
}

kode_status_t kode_block_audio_stream_write(const int16_t *frames, size_t n,
                                      uint32_t ms, size_t *taken)
{
    bool     on;
    uint8_t  channels;
    uint32_t id;

    if ( NULL != taken )
    {
        *taken = 0U;
    }
    /* A stream AO_Audio closed for silence is not this file's any more, and
     * neither is the one an Active Object opened after it. */
    khal_mutex_lock(s_audio_lock);
    on       = s_stream_on && stream_alive();
    channels = s_stream_channels;
    id       = s_stream_id;
    khal_mutex_unlock(s_audio_lock);
    if ( !on )
    {
        return KODE_DENIED;
    }
    /* The driver asks for the number again while it waits for room. */
    return kdrv_es8311_stream_write(id, frames, n, channels, ms, taken);
}

kode_status_t kode_block_audio_stream_drop(uint32_t ms)
{
    bool     on;
    uint32_t id;

    khal_mutex_lock(s_audio_lock);
    on = s_stream_on && stream_alive();
    id = s_stream_id;
    khal_mutex_unlock(s_audio_lock);
    if ( !on )
    {
        return KODE_DENIED;
    }
    return kdrv_es8311_stream_drop(id, ms);
}

kode_status_t kode_block_audio_stream_close(void)
{
    kode_status_t rc  = KODE_TIMEOUT;
    uint32_t      gen = 0U;
    bool          on;

    /* The stream's mark goes first: from here the claim is this call's until
     * it returns, whatever the ring says while it drains (audio_claim()). A
     * generation of its own, so the open's answer is never taken for this one. */
    khal_mutex_lock(s_audio_lock);
    on          = s_stream_on;
    s_stream_on = false;
    if ( on )
    {
        gen = audio_gen_bump();
    }
    khal_mutex_unlock(s_audio_lock);
    if ( !on )
    {
        return KODE_DENIED;
    }

    s_audio_rc = (uint32_t)KODE_ERROR;
    audio_stream_close_request(&s_audio_rc, s_audio_sem, gen, &s_audio_ack);
    /* What the ring still holds, the drain behind it, and the usual margin. */
    if ( kode_sys_answer_await(s_audio_sem, &s_audio_ack, gen,
                              audio_wait_ms((uint32_t)KODE_SYS_AUDIO_STREAM_FRAMES)) )
    {
        rc = (kode_status_t)s_audio_rc;
    }
    audio_release();
    return rc;
}

bool kode_block_audio_stream_is_open(void)
{
    bool on;

    khal_mutex_lock(s_audio_lock);
    on = s_stream_on && stream_alive();
    khal_mutex_unlock(s_audio_lock);
    return on;
}

/* ---- The microphone's reader: the open takes the audio claim, the close or the recording's end gives it back ---- */

kode_status_t kode_block_audio_mic_open(uint32_t *id)
{
    kode_status_t rc  = KODE_TIMEOUT;
    uint32_t      gen = 0U;

    if ( NULL == id )
    {
        return KODE_DENIED;
    }
    *id = 0U;
    if ( !audio_claim(&gen) )
    {
        return KODE_DENIED;
    }
    /* The number is lent from this file's storage: the wait is bounded and can end first. */
    s_audio_rc       = (uint32_t)KODE_ERROR;
    s_audio_mic_open = 0U;
    audio_mic_open_request(&s_audio_mic_open, &s_audio_rc, s_audio_sem, gen, &s_audio_ack);
    if ( kode_sys_answer_await(s_audio_sem, &s_audio_ack, gen, KODE_AUDIO_WAIT_MARGIN_MS) )
    {
        rc = (kode_status_t)s_audio_rc;
    }
    else
    {
        /* A recording that starts after this gives up has nobody to read it: the queued close ends it. */
        audio_mic_close_request(NULL, NULL, 0U, NULL);
    }
    if ( KODE_OK == rc )
    {
        *id = s_audio_mic_open;
        khal_mutex_lock(s_audio_lock);
        s_mic_id = s_audio_mic_open;
        khal_mutex_unlock(s_audio_lock);
    }
    else
    {
        audio_release();
    }
    return rc;
}

kode_status_t kode_block_audio_mic_read(uint32_t id, int16_t *frames, size_t n,
                                        uint32_t ms, size_t *got)
{
    /* The driver asks for the number again at every take. */
    return kdrv_es8311_mic_read(id, frames, n, ms, got);
}

kode_status_t kode_block_audio_mic_close(uint32_t id)
{
    kode_status_t rc  = KODE_TIMEOUT;
    uint32_t      gen = 0U;
    bool          on;

    if ( 0U == id )
    {
        return KODE_DENIED;
    }
    /* The number goes first: from here the claim is this call's until it
     * returns, whatever the driver says of the recording (audio_claim()). */
    khal_mutex_lock(s_audio_lock);
    on = (s_mic_id == id);
    if ( on )
    {
        s_mic_id = 0U;
        gen      = audio_gen_bump();
    }
    khal_mutex_unlock(s_audio_lock);
    if ( !on )
    {
        /* Its recording had ended and the next call took the claim over. */
        return KODE_OK;
    }

    s_audio_rc = (uint32_t)KODE_ERROR;
    audio_mic_close_request(&s_audio_rc, s_audio_sem, gen, &s_audio_ack);
    if ( kode_sys_answer_await(s_audio_sem, &s_audio_ack, gen, KODE_AUDIO_WAIT_MARGIN_MS) )
    {
        rc = (kode_status_t)s_audio_rc;
        if ( KODE_DENIED == rc )
        {
            /* It had ended by itself: there is nothing to close, and the codec is free. */
            rc = KODE_OK;
        }
    }
    if ( KODE_NO_RESOURCES == rc )
    {
        /* Nothing was asked: it still records, and the claim is its own again. */
        khal_mutex_lock(s_audio_lock);
        s_mic_id = id;
        khal_mutex_unlock(s_audio_lock);
    }
    else
    {
        audio_release();
    }
    return rc;
}

bool kode_block_audio_mic_is_open(uint32_t id)
{
    return kdrv_es8311_mic_on(id);
}

/* ---- kode_sys's requests: AO_Audio answers the asking AO; frames are lent ---- */

kode_status_t kode_sys_audio_info_read(QActive *me)
{
    return audio_info_ask(me);
}

kode_status_t kode_sys_audio_play(QActive *me, const int16_t *frames, size_t n)
{
    if ( (NULL == frames) || (0U == n) || ((size_t)KODE_SYS_AUDIO_MAX_FRAMES < n) )
    {
        return KODE_DENIED;
    }
    return audio_play_ask(me, frames, (uint32_t)n);
}

/**
 * @brief @p ms capped at the longest sound one call carries.
 * @param ms Milliseconds asked for.
 * @return At most KODE_AUDIO_MS_MAX.
 */
static uint32_t audio_ms_capped(uint32_t ms)
{
    uint32_t capped = ms;

    if ( KODE_AUDIO_MS_MAX < capped )
    {
        capped = KODE_AUDIO_MS_MAX;
    }
    return capped;
}

kode_status_t kode_sys_audio_record(QActive *me, int16_t *buf, size_t cap, uint32_t ms)
{
    uint32_t want;

    if ( (NULL == buf) || (0U == cap) || (0U == ms) )
    {
        return KODE_DENIED;
    }
    want = audio_ms_capped(ms) * KODE_AUDIO_FRAMES_PER_MS;
    if ( (size_t)want > cap )
    {
        want = (uint32_t)cap;
    }
    return audio_record_ask(me, buf, want);
}

kode_status_t kode_sys_audio_record_file(QActive *me, const char *path, uint32_t ms)
{
    if ( !kode_sys_text_fits(path, KODE_SYS_AUDIO_PATH_MAX) || (0U == ms) )
    {
        return KODE_DENIED;
    }
    return audio_record_file_ask(me, path, audio_ms_capped(ms));
}

kode_status_t kode_sys_audio_stream_open(QActive *me)
{
    return audio_stream_open_ask(me);
}

kode_status_t kode_sys_audio_stream_write(QActive const *me, const int16_t *frames, size_t n,
                                          uint8_t channels, size_t *taken)
{
    if ( NULL != taken )
    {
        *taken = 0U;
    }
    /* The opener is AO_Audio's to say; the ring is the driver's. */
    if ( !audio_stream_writer_is(me) )
    {
        return KODE_DENIED;
    }
    /* An Active Object never waits, so the stream open now is the one. */
    return kdrv_es8311_stream_write(kdrv_es8311_stream_id(), frames, n, channels, 0U, taken);
}

kode_status_t kode_sys_audio_stream_close(QActive *me)
{
    return audio_stream_close_ask(me);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
kode_status_t kode_sys_audio_mic_open(QActive *me)
{
    return audio_mic_open_ask(me);
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
kode_status_t kode_sys_audio_mic_read(QActive const *me, int16_t *frames, size_t n, size_t *got)
{
    /* The number first: a reader opened after it is another's, and the opener
     * is asked after the number is in hand. */
    uint32_t const id = kdrv_es8311_mic_id();
    kode_status_t  rc = KODE_DENIED;

    if ( NULL != got )
    {
        *got = 0U;
    }
    if ( audio_mic_reader_is(me) )
    {
        rc = kdrv_es8311_mic_read(id, frames, n, 0U, got);
        if ( KODE_ERROR == rc )
        {
            /* Another reader opened inside this call. */
            rc = KODE_DENIED;
        }
    }
    return rc;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
kode_status_t kode_sys_audio_mic_close(QActive *me)
{
    return audio_mic_close_ask(me);
}
