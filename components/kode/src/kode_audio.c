/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_audio.c
 * @brief The standard layer's sound: WAV files, tones and the settings by name.
 */
#include "kode.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "kdrv_es8311.h"
#include "khal_once.h"
#include "khal_sync.h"
#include "khal_system.h"
#include "kode_entry.h"
#include "kode_file.h"
#include "kode_log.h"
#include "kode_sys.h"
#include "kode_sys_internal.h"
#include "kqp.h"
#include "ktone.h"
#include "kwav.h"

/** @brief The log tag. */
#define TAG "kode"

/** @brief Milliseconds in a second. */
#define AUDIO_MS_PER_S 1000U

/** @brief Frames in a millisecond. */
#define AUDIO_FRAMES_PER_MS (KODE_SYS_AUDIO_RATE_HZ / AUDIO_MS_PER_S)

/** @brief Length of the chunk the player hands the stream at a time, ms: a stop is heard within one. */
#define AUDIO_CHUNK_MS 100U

/** @brief Frames in one chunk. */
#define AUDIO_CHUNK_FRAMES (AUDIO_FRAMES_PER_MS * AUDIO_CHUNK_MS)

/** @brief Length of one write to the stream, ms: a stop or the next sound is heard within one. */
#define AUDIO_WRITE_CHUNK_MS 20U

/** @brief Frames in one write. */
#define AUDIO_WRITE_FRAMES (AUDIO_FRAMES_PER_MS * AUDIO_WRITE_CHUNK_MS)

/** @brief Bytes in a KB, for the text of the window's size. */
#define AUDIO_KB 1024U

/** @brief The longest one write waits for room in the stream, ms. */
#define AUDIO_WRITE_MS 1000U

/** @brief Bytes of a background task's stack. */
#define AUDIO_TASK_STACK_BYTES 8192U

/** @brief A background task's level; kqp_config.h says why. */
#define AUDIO_TASK_PRIO KODE_PRIO_STANDARD_AUDIO

/** @brief The name of the player's task. */
#define AUDIO_TASK_NAME "kode_play"

/** @brief Sounds the background player holds: the one it plays and the one handed to it. */
#define AUDIO_BG_SLOTS 2U

/** @brief How long the player waits for the next sound once one has ended, ms: what the stream still holds. */
#define AUDIO_BG_LINGER_MS ((uint32_t)KODE_SYS_AUDIO_STREAM_FRAMES / AUDIO_FRAMES_PER_MS)

/** @brief s_bg_hand: no player takes a sound; there is none, or it is closing. */
#define AUDIO_HAND_SHUT 0U

/** @brief s_bg_hand: the player plays, and nothing is handed to it. */
#define AUDIO_HAND_OPEN 1U

/** @brief s_bg_hand: the sound in slot 0 is handed to the player; slot n is this plus n. */
#define AUDIO_HAND_SLOT 2U

/** @brief Sounds whose first window is kept, so playing one again reads no file. */
#define AUDIO_KEPT_SOUNDS 8U

/** @brief The name of the recorder's task. */
#define AUDIO_REC_TASK_NAME "kode_rec"

/** @brief The longest a recording waits for a chunk of it, ms. */
#define AUDIO_READ_MS 3000U

/** @brief Bytes of a RIFF tag. */
#define AUDIO_RIFF_TAG_BYTES 4U

/** @brief Where the WAVE tag sits in a RIFF file. */
#define AUDIO_RIFF_WAVE_OFF 8U

/** @brief Bytes of the RIFF header: a tag, a size and the WAVE tag. */
#define AUDIO_RIFF_BYTES 12U

/** @brief Bits in a byte. */
#define AUDIO_BYTE_BITS 8U

/** @brief The low byte of a sample. */
#define AUDIO_BYTE_MASK 0xFFU

/** @brief A tone's peak, percent of full scale: the production row's quarter. */
#define AUDIO_TONE_AMP_PCT 25U

/** @brief The peak of a full-scale sample. */
#define AUDIO_FULL_SCALE 32767

/** @brief Percent in the whole. */
#define AUDIO_PERCENT 100

/** @brief A tone's peak, out of 32768. */
#define AUDIO_TONE_AMP_Q15 ((int16_t)(((int32_t)AUDIO_TONE_AMP_PCT * AUDIO_FULL_SCALE) / AUDIO_PERCENT))

/** @brief The highest value of a switch. */
#define AUDIO_SWITCH_MAX 1U

/** @brief Bytes of one mono 16-bit frame. */
#define AUDIO_FRAME_BYTES ((uint32_t)sizeof(int16_t))

/** @brief The requests a piece of a recording to the card is written in. */
#define AUDIO_PIECE_PARTS 4U

/** @brief Frames of a piece: with the file's header it fills its parts. */
#define AUDIO_PIECE_FRAMES (((AUDIO_PIECE_PARTS * KODE_SYS_FILE_READ_MAX) - KWAV_HEADER_BYTES) / AUDIO_FRAME_BYTES)

/** @brief The most a file can be, bytes: the board's file sizes are signed and 32 bits. */
#define AUDIO_FILE_MAX_BYTES 2147483647ULL

/** @brief Channels of a stereo file. */
#define AUDIO_STEREO 2U

/** @brief The extension that is refused for what it is. */
#define AUDIO_MP3_EXT ".mp3"

/** @brief What a .mp3 fails with. */
#define AUDIO_MP3_TEXT "MP3 is not supported yet; use a 48 kHz mono WAV"

/** @brief What a call that never found the speaker free fails with. */
#define AUDIO_BUSY_TEXT "audio is busy"

/** @brief What a call that found a background sound in its way fails with. */
#define AUDIO_PLAYING_TEXT "audio is busy: a sound is playing"

/** @brief What a speaker that stopped answering is called. */
#define AUDIO_DEAF_TEXT "the speaker did not answer"

/** @brief What a microphone that stopped answering is called. */
#define AUDIO_MIC_DEAF_TEXT "the microphone did not answer"

/** @brief What a microphone that failed is called. */
#define AUDIO_MIC_FAIL_TEXT "the microphone failed"

/** @brief What a record call that found a recording in its way fails with. */
#define AUDIO_RECORDING_TEXT "a recording is already running"

/** @brief What a sound that found a recording in its way fails with. */
#define AUDIO_RECORDING_BUSY_TEXT "audio is busy: a recording is running"

/** @brief What a save or a stop with no recording fails with. */
#define AUDIO_NOTHING_TEXT "nothing was recorded"

/** @brief What a call that found the app's own stream in its way fails with. */
#define AUDIO_STREAM_BUSY_TEXT "audio is busy: a stream is open"

/** @brief What a write or a close with no stream fails with. */
#define AUDIO_STREAM_NONE_TEXT "no stream is open"

/** @brief What a call that found the app's own microphone in its way fails with. */
#define AUDIO_MIC_BUSY_TEXT "audio is busy: the microphone is open"

/** @brief What a read or a close with no microphone open fails with. */
#define AUDIO_MIC_NONE_TEXT "the microphone is not open"

/** @brief What a recording read KODE_AUDIO_MIC_LATE_MS late ends with. */
#define AUDIO_MIC_LATE_TEXT "the recording ended: the microphone was not read for 5 s"

/** @brief What a recording somebody else ended reads as. */
#define AUDIO_MIC_ENDED_TEXT "the recording was ended"

/** @brief What a recording another one took the place of reads as. */
#define AUDIO_MIC_TAKEN_TEXT "another recording took the microphone"

/** @brief What a recording whose file took longer to write than it lasted ends with. */
#define AUDIO_SLOW_TEXT "the writing did not keep up"

/** @brief What a record call with no buffer or no room fails with. */
#define AUDIO_NO_ROOM_TEXT "no room to record into"

/** @brief The idle time in seconds, for its text. */
#define AUDIO_STREAM_IDLE_S ((uint32_t)KODE_AUDIO_STREAM_IDLE_MS / AUDIO_MS_PER_S)

_Static_assert(KODE_AUDIO_TONE_HZ_MIN == KTONE_HZ_MIN, "the lowest tone is the board's");
_Static_assert(KODE_AUDIO_STREAM_IDLE_MS == KODE_SYS_AUDIO_STREAM_IDLE_MS, "the stream's idle time is AO_Audio's");
_Static_assert(KODE_SYS_AUDIO_CHANNELS_STEREO == 2U, "a stereo stream is two channels, as kode.h says");
_Static_assert((KODE_AUDIO_MIC_LATE_MS * AUDIO_FRAMES_PER_MS) == KODE_SYS_AUDIO_MIC_FRAMES,
               "the microphone's reader holds what kode.h says");
_Static_assert(KODE_AUDIO_MIC_LATE_MS == (5U * AUDIO_MS_PER_S), "AUDIO_MIC_LATE_TEXT says 5 s");
_Static_assert(KODE_AUDIO_TONE_HZ_MAX == KTONE_HZ_MAX, "the highest tone is the board's");
_Static_assert((KODE_SYS_FILE_READ_MAX % AUDIO_FRAME_BYTES) == 0U, "a read window holds whole frames");
_Static_assert(KODE_SYS_AUDIO_RATE_HZ == KWAV_RATE_HZ, "the stream and the WAV reader speak one rate");
_Static_assert((((uint64_t)KODE_AUDIO_RECORD_MAX_MS * AUDIO_FRAMES_PER_MS * AUDIO_FRAME_BYTES) + KWAV_HEADER_BYTES)
                   <= AUDIO_FILE_MAX_BYTES,
               "the longest recording is a file the card holds");
_Static_assert((AUDIO_CHUNK_FRAMES * (uint32_t)sizeof(int16_t)) <= KODE_SYS_FILE_READ_MAX,
               "a chunk fits the window");

/** @brief The settings' names, as the caller types them, in AUDIO_SET_* order. */
enum {
    AUDIO_SET_VOLUME = 0,  /**< volume   */
    AUDIO_SET_MIC_GAIN,    /**< mic_gain */
    AUDIO_SET_MUTE,        /**< mute     */
    AUDIO_SET_COUNT        /**< How many there are. */
};

/** @brief One sound being played, from the file's start to its end. */
typedef struct {
    char               user[KODE_FILE_PATH_MAX];  /**< The path as typed, for the errors.          */
    char               vol[KODE_PATH_MAX];        /**< The volume path.                            */
    void              *buf;                       /**< The window, KODE_SYS_FILE_READ_MAX bytes.   */
    uint32_t           size;                      /**< The file's size when it was asked about.    */
    uint32_t           next;                      /**< Where the file's next window starts.        */
    uint32_t           left;                      /**< Sample bytes still in the file after the window. */
    uint32_t           held;                      /**< Sample bytes in the window not yet written. */
    bool             (*stop)(void);               /**< Ends the sound when true; NULL: never.      */
} play_t;

/** @brief What one try carries. */
typedef struct {
    kode_status_t rc;        /**< The last answer.           */
    uint8_t       channels;  /**< A stream's channels to ask. */
} try_t;

/** @brief The lock every public audio call holds; made on the first call. */
static khal_mutex_t s_audio_lock;

/** @brief The background sounds: a caller fills a slot the player neither plays nor has been handed. */
static play_t s_bg[AUDIO_BG_SLOTS];

/** @brief What the player takes: AUDIO_HAND_SHUT, AUDIO_HAND_OPEN, or AUDIO_HAND_SLOT plus the slot handed. */
static atomic_uint_least32_t s_bg_hand;

/** @brief The slot last filled for the player; the audio lock's. */
static uint32_t s_bg_given;

_Static_assert(AUDIO_BG_SLOTS == 2U, "the slot not given is the other one");

/** @brief The window of the sound a call plays and waits for; PSRAM, taken on first use and kept. */
static void *s_fg_window;

/**
 * @brief A sound's first window as play_header() leaves it, kept in PSRAM.
 *
 * It stands while the storage's change number is the one it was read under,
 * which every write, mount and format on the board moves. A card taken out
 * or swapped moves nothing, so a sound already heard can still play from here
 * after its card left, until a file call fails or a remount moves the number.
 */
typedef struct {
    char     vol[KODE_PATH_MAX];           /**< The volume path.                     */
    uint32_t changes;                      /**< The change number it was read under. */
    uint32_t used;                         /**< s_sound_uses at its last play.       */
    uint32_t size;                         /**< As play_t's.                         */
    uint32_t next;                         /**< As play_t's.                         */
    uint32_t left;                         /**< As play_t's.                         */
    uint32_t held;                         /**< As play_t's.                         */
    uint8_t  win[KODE_SYS_FILE_READ_MAX];  /**< The window's first held bytes.       */
} sound_kept_t;

/** @brief The kept sounds, each taken from PSRAM on first use; the audio lock's. */
static sound_kept_t *s_sounds[AUDIO_KEPT_SOUNDS];

/** @brief Plays of kept sounds so far, which orders them by last use; the audio lock's. */
static uint32_t s_sound_uses;

/** @brief The background task exists, from before it starts to its last statement. */
static atomic_bool s_bg_running;

/** @brief A play or a tone a call waits for is sounding, from its stream opening to its closing. */
static atomic_bool s_fg_running;

/** @brief The sound, background or not, is to end; cleared as a sound arms. */
static atomic_bool s_sound_stop;

/** @brief The app's own stream is open: from kode_audio_stream_open() to its close, or to the call that finds AO_Audio closed it. */
static atomic_bool s_stream_running;

/** @brief The number of the app's own microphone, from kode_audio_mic_open() to its close; 0: none. */
static atomic_uint_least32_t s_mic_app;

/** @brief The recording in memory: a WAV image, the header and then the frames as bytes. */
typedef struct {
    uint8_t *image;  /**< KWAV_HEADER_BYTES and cap frames; NULL: none.  */
    uint32_t cap;    /**< Frames the image holds.                        */
    uint32_t no;     /**< The recording's number.                        */
} rec_t;

/** @brief The number of the recording that runs, in the background or not; 0: none. */
static atomic_uint_least32_t s_rec_now;

/** @brief The number of the recording that is to end. */
static atomic_uint_least32_t s_rec_stop;

/** @brief A recording a call waits for keeps the audio turn. */
static atomic_bool s_rec_turn;

/** @brief A recording has been started, in the background or not, and the last one in the background had its memory. */
static atomic_bool s_rec_any;

/** @brief The recording; the caller sets it, under the audio lock, before the task starts, and the task alone uses it after. */
static rec_t s_rec;

/** @brief The recorder's task has not finished its recording, from before it starts. */
static atomic_bool s_rec_running;

/** @brief Frames the recording brought, set when it ends. */
static atomic_uint_least32_t s_rec_got;

/** @brief The time the recording started, ms. */
static atomic_uint_least32_t s_rec_t0;

/** @brief The length the recording was asked for, ms. */
static atomic_uint_least32_t s_rec_max_ms;

/** @brief Make the audio lock. @return true when it exists. */
static bool audio_lock_make(void)
{
    s_audio_lock = khal_mutex_create();
    return NULL != s_audio_lock;
}

/**
 * @brief Wait for the audio lock, unless another task's recording keeps it.
 *
 * A play keeps it for as long as it sounds, and is waited for. A recording a
 * call waits for can keep it for hours: past KODE_AUDIO_BUSY_MS of one, the
 * wait is given up.
 *
 * @return true with the lock held; false with the error set.
 */
static bool turn_take(void)
{
    bool got  = false;
    bool busy = false;

    while ( !got && !busy )
    {
        got  = khal_mutex_lock_timeout(s_audio_lock, KODE_AUDIO_BUSY_MS);
        busy = !got && atomic_load(&s_rec_turn);
    }
    if ( busy )
    {
        kode_err_set("%s", AUDIO_RECORDING_BUSY_TEXT);
    }
    return got;
}

/**
 * @brief The prologue of a public audio call: kode_enter(), then its turn.
 * @param name The public name of the call.
 * @return true when the call has its turn; false with the error set.
 */
static bool audio_enter(const char *name)
{
    static khal_once_t lock_once;  /* the one-shot the lock is made by */
    bool               ok = kode_enter(name);

    if ( ok )
    {
        ok = khal_once_try(&lock_once, &audio_lock_make);
        if ( ok )
        {
            ok = turn_take();
        }
        else
        {
            kode_err_set("%s: no memory for the audio lock", name);
        }
    }
    return ok;
}

/** @brief Give the turn back, at the end of a call audio_enter() let in. */
static void audio_leave(void)
{
    khal_mutex_unlock(s_audio_lock);
}

/**
 * @brief The window in @p slot, taken from PSRAM the first time.
 * @param slot Where the window is kept.
 * @return The window; NULL with the error set if PSRAM has none to give.
 */
static void *window_get(void **slot)
{
    if ( NULL == *slot )
    {
        *slot = khal_alloc_psram(sizeof(void *), KODE_SYS_FILE_READ_MAX);
        if ( NULL == *slot )
        {
            kode_err_set("%s", kode_file_why(KODE_NO_RESOURCES));
        }
    }
    return *slot;
}

/**
 * @brief Where @p vol is kept or is to be: its own entry, else an empty one, else the one played longest ago.
 * @param vol The volume path.
 * @return An index into s_sounds.
 */
static uint32_t sound_kept_slot(const char *vol)
{
    uint32_t pick  = AUDIO_KEPT_SOUNDS;
    uint32_t empty = AUDIO_KEPT_SOUNDS;
    uint32_t old   = 0U;

    for ( uint32_t i = 0U; (i < AUDIO_KEPT_SOUNDS) && (AUDIO_KEPT_SOUNDS == pick); i++ )
    {
        const sound_kept_t *const k = s_sounds[i];

        if ( NULL == k )
        {
            if ( AUDIO_KEPT_SOUNDS == empty )
            {
                empty = i;
            }
        }
        else if ( strcmp(k->vol, vol) == 0 )
        {
            pick = i;
        }
        else if ( (NULL != s_sounds[old]) && (k->used < s_sounds[old]->used) )
        {
            old = i;
        }
        else
        {
            /* Played later than the oldest so far. */
        }
    }
    if ( AUDIO_KEPT_SOUNDS == pick )
    {
        pick = old;
        if ( AUDIO_KEPT_SOUNDS != empty )
        {
            pick = empty;
        }
    }
    return pick;
}

/**
 * @brief Fill @p p from its kept window, if it is kept and no file changed since.
 * @param p       The sound; its volume path is set, its window taken.
 * @param changes The change number now.
 * @return true when @p p is ready to play; false: read the file.
 */
static bool sound_kept_take(play_t *p, uint32_t changes)
{
    sound_kept_t *const k   = s_sounds[sound_kept_slot(p->vol)];
    bool          hit = false;

    if ( (NULL != k) && (strcmp(k->vol, p->vol) == 0) && (k->changes == changes) )
    {
        s_sound_uses++;
        k->used = s_sound_uses;
        p->size = k->size;
        p->next = k->next;
        p->left = k->left;
        p->held = k->held;
        (void)memcpy(p->buf, k->win, k->held);
        hit = true;
    }
    return hit;
}

/**
 * @brief Keep @p p's first window, read under @p changes; with no PSRAM for it, nothing is kept.
 * @param p       The sound as play_header() left it.
 * @param changes The change number read before the file was.
 */
static void sound_keep(const play_t *p, uint32_t changes)
{
    const uint32_t i = sound_kept_slot(p->vol);

    if ( NULL == s_sounds[i] )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; PSRAM handed for one entry */
        s_sounds[i] = (sound_kept_t *)khal_alloc_psram(sizeof(void *), sizeof(sound_kept_t));
    }
    sound_kept_t *const k = s_sounds[i];

    if ( NULL != k )
    {
        (void)snprintf(k->vol, sizeof(k->vol), "%s", p->vol);
        s_sound_uses++;
        k->used    = s_sound_uses;
        k->changes = changes;
        k->size    = p->size;
        k->next    = p->next;
        k->left    = p->left;
        k->held    = p->held;
        (void)memcpy(k->win, p->buf, p->held);
    }
}

/** @brief Whether @p path ends in ".mp3", in any case. */
static bool is_mp3(const char *path)
{
    const uint32_t len = (uint32_t)strlen(path);
    const uint32_t ext = (uint32_t)strlen(AUDIO_MP3_EXT);
    bool           same = (len >= ext);

    for ( uint32_t i = 0U; same && (i < ext); i++ )
    {
        same = (kode_ascii_lower(path[(len - ext) + i]) == AUDIO_MP3_EXT[i]);
    }
    return same;
}

/**
 * @brief Whether the four bytes at @p bytes are the tag @p tag.
 * @param bytes At least AUDIO_RIFF_TAG_BYTES bytes.
 * @param tag   AUDIO_RIFF_TAG_BYTES characters.
 * @return true when they match.
 */
static bool tag_is(const uint8_t *bytes, const char *tag)
{
    bool same = true;

    for ( uint32_t i = 0U; same && (AUDIO_RIFF_TAG_BYTES > i); i++ )
    {
        same = ((uint8_t)tag[i] == bytes[i]);
    }
    return same;
}

/**
 * @brief Whether the window starts a RIFF/WAVE file.
 * @param p   The sound, its window just read.
 * @param got Bytes read.
 * @return true when the file's first twelve bytes say so.
 */
static bool riff_seen(const play_t *p, uint32_t got)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the window holds the file's bytes */
    const uint8_t *const bytes = (const uint8_t *)p->buf;

    return (AUDIO_RIFF_BYTES <= got) && tag_is(&bytes[0], "RIFF") && tag_is(&bytes[AUDIO_RIFF_WAVE_OFF], "WAVE");
}

/**
 * @brief Keep why a file was refused as the task's error.
 * @param p      The sound.
 * @param got    Bytes of the first window read.
 * @param reason What kwav_parse() said.
 * @param info   What it found.
 */
static void wav_refused(const play_t *p, uint32_t got, kwav_reason_t reason, const kwav_info_t *info)
{
    const char *const user = p->user;

    switch ( reason )
    {
    case KWAV_BAD_RATE:
        kode_err_set("%s: %" PRIu32 " Hz; only %" PRIu32 " Hz plays", user, info->rate,
                     (uint32_t)KWAV_RATE_HZ);
        break;
    case KWAV_BAD_BITS:
        kode_err_set("%s: %" PRIu32 "-bit; only %" PRIu32 "-bit plays", user, (uint32_t)info->bits,
                     (uint32_t)KWAV_BITS);
        break;
    case KWAV_BAD_CHANNELS:
        if ( (uint16_t)AUDIO_STEREO == info->channels )
        {
            kode_err_set("%s: stereo; only mono plays", user);
        }
        else
        {
            kode_err_set("%s: %" PRIu32 " channels; only mono plays", user, (uint32_t)info->channels);
        }
        break;
    case KWAV_BAD_FORMAT:
        kode_err_set("%s: not plain PCM; only %" PRIu32 "-bit PCM plays", user, (uint32_t)KWAV_BITS);
        break;
    case KWAV_NO_FMT:
    case KWAV_NO_DATA:
    case KWAV_TRUNCATED:
        if ( riff_seen(p, got) && (KODE_SYS_FILE_READ_MAX == got) && (p->size > got) )
        {
            const uint32_t window_kb = KODE_SYS_FILE_READ_MAX / AUDIO_KB;

            kode_err_set("%s: its header is longer than %" PRIu32 " KB", user, window_kb);
        }
        else
        {
            kode_err_set("%s: not a WAV", user);
        }
        break;
    default:
        kode_err_set("%s: not a WAV", user);
        break;
    }
}

/**
 * @brief Read the file's first window, check its header and leave the first samples at its start.
 * @param p The sound; its volume path and size are set, its window is taken.
 * @return true when the window holds the first samples; false with the error set.
 */
static bool play_header(play_t *p)
{
    uint32_t    got = 0U;
    uint32_t    cap = p->size;
    bool        ok  = false;

    if ( KODE_SYS_FILE_READ_MAX < cap )
    {
        cap = KODE_SYS_FILE_READ_MAX;
    }
    const kode_status_t rc = kode_file_window(p->vol, p->size, 0U, p->buf, cap, &got);

    if ( KODE_OK != rc )
    {
        kode_err_set("%s: %s", p->user, kode_file_why(rc));
    }
    else
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the window holds the file's bytes */
        uint8_t *const bytes = (uint8_t *)p->buf;
        kwav_info_t    info;
        kwav_reason_t  reason;

        (void)memset(&info, 0, sizeof(info));
        reason = kwav_parse(bytes, got, &info);
        /* Truncated with a data chunk found: the format is good, the samples run past the window. */
        if ( (KWAV_TRUNCATED == reason) && (0U != info.data_off) )
        {
            reason = KWAV_OK;
        }
        if ( KWAV_OK == reason )
        {
            const uint32_t declared = info.frames * AUDIO_FRAME_BYTES;
            uint32_t       total    = p->size - info.data_off;
            uint32_t       avail    = got - info.data_off;

            if ( declared < total )
            {
                total = declared;
            }
            if ( total < avail )
            {
                avail = total;
            }
            (void)memmove(bytes, &bytes[info.data_off], avail);
            p->held = avail;
            p->left = total - avail;
            p->next = info.data_off + avail;
            if ( got < cap )
            {
                /* A short read is the file's end, as in play_more(). */
                p->left = 0U;
            }
            ok = true;
        }
        else
        {
            wav_refused(p, got, reason, &info);
        }
    }
    return ok;
}

/**
 * @brief Check the file @p user and read what its header says, ready to play.
 * @param p    The sound to fill; its window is already taken.
 * @param user The path as typed.
 * @return true when the file is a WAV that plays; false with the error set.
 */
static bool play_load(play_t *p, const char *user)
{
    kode_sys_file_status_t st      = { false, false, 0U };
    bool                   ok      = false;
    const uint32_t         changes = kode_sys_files_changes();  /* before the file is read */

    p->stop = NULL;
    if ( kode_file_path(user, p->vol, sizeof(p->vol)) )
    {
        (void)snprintf(p->user, sizeof(p->user), "%s", user);
        if ( is_mp3(user) )
        {
            kode_err_set("%s", AUDIO_MP3_TEXT);
        }
        else if ( sound_kept_take(p, changes) )
        {
            ok = true;
        }
        else
        {
            const kode_status_t rc = kode_file_stat(p->vol, &st);

            if ( KODE_OK != rc )
            {
                kode_err_set("%s: %s", user, kode_file_why(rc));
            }
            else if ( !st.exists )
            {
                kode_err_set("%s: no such file", user);
            }
            else if ( st.is_dir )
            {
                kode_err_set("%s: it is a folder", user);
            }
            else if ( KWAV_HEADER_BYTES > st.size )
            {
                kode_err_set("%s: not a WAV", user);
            }
            else
            {
                p->size = st.size;
                ok      = play_header(p);
                if ( ok )
                {
                    sound_keep(p, changes);
                }
            }
        }
    }
    return ok;
}

/** @brief Whether the sound is to end. */
static bool play_stopped(const play_t *p)
{
    return (NULL != p->stop) && p->stop();
}

/** @brief Whether a play, a tone or samples are to end. */
static bool sound_stopped(void)
{
    return atomic_load(&s_sound_stop);
}

/**
 * @brief Write @p total frames to the stream, a chunk at a time.
 * @param frames The samples.
 * @param total  How many.
 * @param stop   Ends the writing when true; NULL: never.
 * @return true when they were all written or the sound was stopped; false with the error set.
 */
static bool frames_write(const int16_t *frames, uint32_t total, bool (*stop)(void))
{
    uint32_t done = 0U;
    bool     ok   = true;

    while ( ok && (done < total) && ((NULL == stop) || !stop()) )
    {
        uint32_t n     = total - done;
        size_t   taken = 0U;

        if ( AUDIO_WRITE_FRAMES < n )
        {
            n = AUDIO_WRITE_FRAMES;
        }
        const kode_status_t rc = kode_block_audio_stream_write(&frames[done], n, AUDIO_WRITE_MS, &taken);

        if ( KODE_OK == rc )
        {
            done += n;
        }
        else if ( (KODE_TIMEOUT == rc) && (0U < taken) )
        {
            done += (uint32_t)taken;
        }
        else
        {
            kode_err_set("%s", AUDIO_DEAF_TEXT);
            ok = false;
        }
    }
    return ok;
}

/**
 * @brief Write the window's samples to the stream, a chunk at a time.
 * @param p The sound.
 * @return true when they were all written or the sound was stopped; false with the error set.
 */
static bool play_write(play_t *p)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the window holds 16-bit samples */
    const int16_t *const frames = (const int16_t *)p->buf;
    /* an odd last byte is half a sample: dropped */
    const bool ok = frames_write(frames, p->held / AUDIO_FRAME_BYTES, p->stop);

    p->held = 0U;
    return ok;
}

/**
 * @brief Read the file's next window into the sound; a file that ends early ends the sound.
 * @param p The sound.
 * @return true when the window was read or there was none to read; false with the error set.
 */
static bool play_more(play_t *p)
{
    uint32_t want = p->left;
    uint32_t got  = 0U;
    bool     ok   = true;

    if ( KODE_SYS_FILE_READ_MAX < want )
    {
        want = KODE_SYS_FILE_READ_MAX;
    }
    if ( 0U < want )
    {
        const kode_status_t rc = kode_file_window(p->vol, p->size, p->next, p->buf, want, &got);

        if ( KODE_OK != rc )
        {
            kode_err_set("%s: %s", p->user, kode_file_why(rc));
            ok = false;
        }
        else if ( got < want )
        {
            p->left = 0U;
        }
        else
        {
            p->left -= got;
        }
        p->next += got;
        p->held  = got;
    }
    return ok;
}

/**
 * @brief Play the sound through the open stream, window by window, until it ends or is stopped.
 * @param p The sound, loaded.
 * @return true when it ended or was stopped; false with the error set.
 */
static bool play_pump(play_t *p)
{
    bool ok = true;

    while ( ok && (0U < p->held) && !play_stopped(p) )
    {
        ok = play_write(p) && (play_stopped(p) || play_more(p));
    }
    return ok;
}

/** @brief One try of opening the stream: true unless another task holds the speaker. */
static bool open_attempt(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the try_t stream_begin() passed */
    try_t *const t = (try_t *)ctx;

    t->rc = kode_block_audio_stream_open(KODE_SYS_AUDIO_RATE_HZ, t->channels);
    return KODE_DENIED != t->rc;
}

/**
 * @brief Open the stream, waiting its turn.
 * @param channels KODE_SYS_AUDIO_CHANNELS_MONO or KODE_SYS_AUDIO_CHANNELS_STEREO.
 * @return true when it is open; false with the error set.
 */
static bool stream_begin(uint8_t channels)
{
    try_t t = { KODE_ERROR, channels };

    (void)kode_retry(&open_attempt, &t, KODE_AUDIO_BUSY_MS);
    switch ( t.rc )
    {
    case KODE_OK:
        break;
    case KODE_DENIED:
        kode_err_set("%s", AUDIO_BUSY_TEXT);
        break;
    case KODE_TIMEOUT:
        kode_err_set("%s", AUDIO_DEAF_TEXT);
        break;
    case KODE_NO_RESOURCES:
        kode_err_set("%s", kode_file_why(KODE_NO_RESOURCES));
        break;
    default:
        kode_err_set("the speaker could not be opened");
        break;
    }
    return KODE_OK == t.rc;
}

/**
 * @brief Whether the app's own stream holds the speaker.
 *
 * A stream AO_Audio closed for silence holds nothing: its mark is dropped
 * here, so the task that forgot it does not keep the speaker from the rest.
 *
 * @return true while kode_audio_stream_open()'s stream is open.
 */
static bool stream_held(void)
{
    bool held = atomic_load(&s_stream_running);

    if ( held && !kode_block_audio_stream_is_open() )
    {
        atomic_store(&s_stream_running, false);
        held = false;
    }
    return held;
}

/**
 * @brief Whether the app's own microphone holds the codec.
 *
 * One whose recording ended by itself holds nothing, though its reader still
 * takes what it held.
 *
 * @return true while kode_audio_mic_open()'s recording runs.
 */
static bool mic_held(void)
{
    return kode_block_audio_mic_is_open(atomic_load(&s_mic_app));
}

/**
 * @brief Whether the app's own stream or microphone holds the codec; the error is set if so.
 * @return true while one of them does.
 */
static bool opened_busy(void)
{
    bool busy = true;

    if ( stream_held() )
    {
        kode_err_set("%s", AUDIO_STREAM_BUSY_TEXT);
    }
    else if ( mic_held() )
    {
        kode_err_set("%s", AUDIO_MIC_BUSY_TEXT);
    }
    else
    {
        busy = false;
    }
    return busy;
}

/**
 * @brief What a microphone that could not be opened is called.
 * @param rc The sys answer.
 * @return The phrase; never NULL.
 */
static const char *mic_why(kode_status_t rc)
{
    const char *why = NULL;

    switch ( rc )
    {
    case KODE_DENIED:
        why = AUDIO_BUSY_TEXT;
        break;
    case KODE_TIMEOUT:
        why = AUDIO_MIC_DEAF_TEXT;
        break;
    case KODE_NO_RESOURCES:
        why = kode_file_why(rc);
        break;
    default:
        why = AUDIO_MIC_FAIL_TEXT;
        break;
    }
    return why;
}

/**
 * @brief What ended a recording that was being read.
 * @param rc What the read answered.
 * @return The phrase; never NULL.
 */
static const char *mic_end_why(kode_status_t rc)
{
    const char *why = NULL;

    switch ( rc )
    {
    case KODE_DENIED:
        why = AUDIO_MIC_ENDED_TEXT;
        break;
    case KODE_TIMEOUT:
        why = AUDIO_MIC_DEAF_TEXT;
        break;
    case KODE_NO_RESOURCES:
        why = AUDIO_MIC_LATE_TEXT;
        break;
    case KODE_ERROR:
        why = AUDIO_MIC_TAKEN_TEXT;
        break;
    default:
        why = AUDIO_MIC_FAIL_TEXT;
        break;
    }
    return why;
}

/** @brief Whether the recording with this number was asked to end; 0, the number of none, never was. */
static bool rec_stopped(uint32_t no)
{
    return (0U != no) && (atomic_load(&s_rec_stop) == no);
}

/** @brief What one try of opening the microphone carries. */
typedef struct {
    uint32_t      no;  /**< The recording it is for, whose stop ends the wait; 0: none. */
    uint32_t      id;  /**< The microphone's number.                                    */
    kode_status_t rc;  /**< The last answer.                                            */
} mic_try_t;

/** @brief One try of opening the microphone: true unless another task holds the codec; a stop ends the wait. */
static bool mic_attempt(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the mic_try_t the caller passed */
    mic_try_t *const t = (mic_try_t *)ctx;

    t->rc = KODE_DENIED;
    if ( !rec_stopped(t->no) )
    {
        t->rc = kode_block_audio_mic_open(&t->id);
    }
    return (KODE_DENIED != t->rc) || rec_stopped(t->no);
}

/**
 * @brief Open the app's microphone, waiting its turn.
 * @param id Out: its recording's number.
 * @return true when it records; false with the error set.
 */
static bool mic_begin(uint32_t *id)
{
    mic_try_t t = { 0U, 0U, KODE_ERROR };

    (void)kode_retry(&mic_attempt, &t, KODE_AUDIO_BUSY_MS);
    *id = t.id;
    if ( KODE_OK != t.rc )
    {
        kode_err_set("%s", mic_why(t.rc));
    }
    return KODE_OK == t.rc;
}

/**
 * @brief A sound has its stream: clear the stop and say it sounds.
 * @param running The flag of the kind of sound.
 */
static void sound_arm(atomic_bool *running)
{
    atomic_store(&s_sound_stop, false);
    atomic_store(running, true);
}

/** @brief Whether no sound sounds. */
static bool sound_ended(void *ctx)
{
    (void)ctx;
    return !atomic_load(&s_bg_running) && !atomic_load(&s_fg_running);
}

/**
 * @brief Ask the sound to end, and wait for it to. Takes no lock.
 * @return true when nothing sounds; false if it did not end within KODE_AUDIO_BUSY_MS.
 */
static bool sound_halt(void)
{
    bool idle = sound_ended(NULL);

    if ( !idle )
    {
        atomic_store(&s_sound_stop, true);
        idle = kode_retry(&sound_ended, NULL, KODE_AUDIO_BUSY_MS);
    }
    return idle;
}

bool kode_audio_play(const char *path)
{
    bool played = false;

    if ( audio_enter("kode_audio_play") )
    {
        play_t p;

        (void)memset(&p, 0, sizeof(p));
        if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_BUSY_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else
        {
            p.buf = window_get(&s_fg_window);
            if ( (NULL != p.buf) && play_load(&p, path) && stream_begin(KODE_SYS_AUDIO_CHANNELS_MONO) )
            {
                sound_arm(&s_fg_running);
                p.stop = &sound_stopped;
                played = play_pump(&p);
                (void)kode_block_audio_stream_close();
                atomic_store(&s_fg_running, false);
            }
        }
        audio_leave();
    }
    return played;
}

/** @brief Whether the background sound is to end: stopped, or another sound handed in its place. */
static bool bg_cut(void)
{
    return atomic_load(&s_sound_stop) || (AUDIO_HAND_SLOT <= atomic_load(&s_bg_hand));
}

/** @brief bg_cut() as kode_retry() asks it. */
static bool bg_called(void *ctx)
{
    (void)ctx;
    return bg_cut();
}

/**
 * @brief The player's next sound: one handed to it, waited for while the last one still sounds.
 *
 * With none, or once stopped, the player says it takes no more in the same
 * step that finds none handed, so a sound handed meanwhile is never lost.
 *
 * @return The sound handed; NULL when the player is to end.
 */
static play_t *bg_next(void)
{
    play_t *next = NULL;
    bool    shut = false;

    (void)kode_retry(&bg_called, NULL, AUDIO_BG_LINGER_MS);
    while ( (NULL == next) && !shut )
    {
        uint32_t open = AUDIO_HAND_OPEN;

        if ( atomic_load(&s_sound_stop) )
        {
            atomic_store(&s_bg_hand, AUDIO_HAND_SHUT);
            shut = true;
        }
        else if ( atomic_compare_exchange_strong(&s_bg_hand, &open, AUDIO_HAND_SHUT) )
        {
            shut = true;
        }
        else
        {
            const uint32_t hand = atomic_exchange(&s_bg_hand, AUDIO_HAND_OPEN);

            if ( AUDIO_HAND_SLOT <= hand )
            {
                next = &s_bg[hand - AUDIO_HAND_SLOT];
            }
        }
    }
    return next;
}

/**
 * @brief The background player's task: play each sound handed to it in place of the last, then close
 *        the stream and say it is over.
 */
static void bg_task(void *arg)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the argument is the slot the caller filled */
    play_t *p = (play_t *)arg;

    while ( NULL != p )
    {
        if ( !play_pump(p) )
        {
            KLOG_W(TAG, "%s: the sound ended early: %s", p->user, kode_error());
        }
        p = bg_next();
        if ( NULL != p )
        {
            (void)kode_block_audio_stream_drop(AUDIO_WRITE_MS);
        }
    }
    (void)kode_block_audio_stream_close();
    atomic_store(&s_bg_running, false);
}

/**
 * @brief The slot to fill for the player: the one handed and not taken yet, taken back; else the other.
 * @return The slot, which the player neither plays nor will take.
 */
static uint32_t bg_slot(void)
{
    uint32_t handed = AUDIO_HAND_SLOT + s_bg_given;
    uint32_t slot   = (AUDIO_BG_SLOTS - 1U) - s_bg_given;

    if ( atomic_compare_exchange_strong(&s_bg_hand, &handed, AUDIO_HAND_OPEN) )
    {
        slot = s_bg_given;
    }
    return slot;
}

/**
 * @brief Hand the sound in @p slot to the player, if it plays and is not stopping.
 * @param slot A slot bg_slot() gave, filled.
 * @return true when the player takes it in place of its sound.
 */
static bool bg_hand(uint32_t slot)
{
    uint32_t open   = AUDIO_HAND_OPEN;
    bool     handed = false;

    if ( !atomic_load(&s_sound_stop) )
    {
        handed = atomic_compare_exchange_strong(&s_bg_hand, &open, AUDIO_HAND_SLOT + slot);
    }
    if ( handed )
    {
        s_bg_given = slot;
    }
    return handed;
}

/**
 * @brief Start the player on the sound in @p slot, once whatever sounded has ended.
 * @param slot A slot bg_slot() gave, filled.
 * @return true when it plays; false with the error set.
 */
static bool bg_launch(uint32_t slot)
{
    bool started = false;

    if ( !sound_halt() )
    {
        kode_err_set("%s", AUDIO_BUSY_TEXT);
    }
    else if ( stream_begin(KODE_SYS_AUDIO_CHANNELS_MONO) )
    {
        sound_arm(&s_bg_running);
        atomic_store(&s_bg_hand, AUDIO_HAND_OPEN);
        s_bg_given = slot;
        if ( khal_task_start(&bg_task, AUDIO_TASK_NAME, AUDIO_TASK_STACK_BYTES, AUDIO_TASK_PRIO, &s_bg[slot])
             == KODE_OK )
        {
            started = true;
        }
        else
        {
            atomic_store(&s_bg_hand, AUDIO_HAND_SHUT);
            atomic_store(&s_bg_running, false);
            (void)kode_block_audio_stream_close();
            kode_err_set("no memory for the sound's task");
        }
    }
    else
    {
        /* stream_begin() said why */
    }
    return started;
}

bool kode_audio_play_start(const char *path)
{
    bool started = false;

    if ( audio_enter("kode_audio_play_start") )
    {
        if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_BUSY_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else
        {
            static void   *window[AUDIO_BG_SLOTS];  /* a slot's each, taken on its first play, kept */
            const uint32_t slot = bg_slot();
            play_t *const  p    = &s_bg[slot];

            (void)memset(p, 0, sizeof(*p));
            p->buf = window_get(&window[slot]);
            if ( (NULL != p->buf) && play_load(p, path) )
            {
                p->stop = &bg_cut;
                started = bg_hand(slot);
                if ( !started )
                {
                    started = bg_launch(slot);
                }
            }
            else
            {
                /* A sound playing is stopped first, whatever the file. */
                (void)sound_halt();
            }
        }
        audio_leave();
    }
    return started;
}

bool kode_audio_is_playing(void)
{
    bool playing = false;

    if ( kode_enter("kode_audio_is_playing") )
    {
        playing = atomic_load(&s_bg_running);
    }
    return playing;
}

bool kode_audio_play_stop(void)
{
    bool idle = false;

    if ( kode_enter("kode_audio_play_stop") )
    {
        idle = sound_halt();
        if ( !idle )
        {
            kode_err_set("%s", AUDIO_BUSY_TEXT);
        }
    }
    return idle;
}

/**
 * @brief Write @p ms of a tone at @p hz to the open stream, a chunk at a time.
 * @param p  The sound; its window is taken.
 * @param hz The frequency, valid.
 * @param ms The length.
 * @return true when it was all written or the sound was stopped; false with the error set.
 */
static bool tone_pump(play_t *p, uint16_t hz, uint32_t ms)
{
    const uint32_t total = ms * AUDIO_FRAMES_PER_MS;
    uint32_t       done  = 0U;
    bool           ok    = true;

    while ( ok && (done < total) && !play_stopped(p) )
    {
        uint32_t n = total - done;

        if ( AUDIO_CHUNK_FRAMES < n )
        {
            n = AUDIO_CHUNK_FRAMES;
        }
        /* cppcheck-suppress misra-c2012-11.5 ; the window holds 16-bit samples */
        if ( ktone_fill_hz(hz, done, AUDIO_TONE_AMP_Q15, (int16_t *)p->buf, n) != KODE_OK )
        {
            kode_err_set("the tone could not be made");
            ok = false;
        }
        else
        {
            p->held = n * AUDIO_FRAME_BYTES;
            ok      = play_write(p);
            done += n;
        }
    }
    return ok;
}

/**
 * @brief Play the tone through the stream and wait until it has drained.
 * @param hz The frequency, valid.
 * @param ms The length, valid.
 * @return true when it was heard; false with the error set.
 */
static bool tone_play(uint16_t hz, uint32_t ms)
{
    play_t p;
    bool   heard = false;

    (void)memset(&p, 0, sizeof(p));
    p.buf = window_get(&s_fg_window);
    if ( (NULL != p.buf) && stream_begin(KODE_SYS_AUDIO_CHANNELS_MONO) )
    {
        sound_arm(&s_fg_running);
        p.stop = &sound_stopped;
        heard  = tone_pump(&p, hz, ms);
        (void)kode_block_audio_stream_close();
        atomic_store(&s_fg_running, false);
    }
    return heard;
}

bool kode_audio_tone(uint16_t hz, uint32_t ms)
{
    bool heard = false;

    if ( audio_enter("kode_audio_tone") )
    {
        if ( (KODE_AUDIO_TONE_HZ_MIN > hz) || (KODE_AUDIO_TONE_HZ_MAX < hz) )
        {
            kode_err_set("tone frequency is %" PRIu32 " to %" PRIu32 " Hz", (uint32_t)KODE_AUDIO_TONE_HZ_MIN,
                         (uint32_t)KODE_AUDIO_TONE_HZ_MAX);
        }
        else if ( (0U == ms) || (KODE_AUDIO_TONE_MAX_MS < ms) )
        {
            kode_err_set("tone length is 1 to %" PRIu32 " ms", (uint32_t)KODE_AUDIO_TONE_MAX_MS);
        }
        else if ( atomic_load(&s_bg_running) )
        {
            kode_err_set("%s", AUDIO_PLAYING_TEXT);
        }
        else if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_BUSY_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else
        {
            heard = tone_play(hz, ms);
        }
        audio_leave();
    }
    return heard;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_audio_play_samples(const int16_t *samples, uint32_t count)
{
    bool heard = false;

    if ( audio_enter("kode_audio_play_samples") )
    {
        if ( (NULL == samples) || (0U == count) )
        {
            kode_err_set("no samples to play");
        }
        else if ( atomic_load(&s_bg_running) )
        {
            kode_err_set("%s", AUDIO_PLAYING_TEXT);
        }
        else if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_BUSY_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else if ( stream_begin(KODE_SYS_AUDIO_CHANNELS_MONO) )
        {
            sound_arm(&s_fg_running);
            heard = frames_write(samples, count, &sound_stopped);
            (void)kode_block_audio_stream_close();
            atomic_store(&s_fg_running, false);
        }
        else
        {
            /* stream_begin() said why */
        }
        audio_leave();
    }
    return heard;
}

/**
 * @brief The index of the setting called @p setting, or AUDIO_SET_COUNT with the error set.
 * @param setting What the caller typed.
 * @return An AUDIO_SET_* value, or AUDIO_SET_COUNT.
 */
static uint32_t setting_find(const char *setting)
{
    static const char *const names[AUDIO_SET_COUNT] = {
        [AUDIO_SET_VOLUME] = KODE_AUDIO_VOLUME, [AUDIO_SET_MIC_GAIN] = KODE_AUDIO_MIC_GAIN,
        [AUDIO_SET_MUTE] = KODE_AUDIO_MUTE
    };
    uint32_t found = (uint32_t)AUDIO_SET_COUNT;

    if ( NULL == setting )
    {
        kode_err_set("setting name is NULL");
    }
    else
    {
        for ( uint32_t i = 0U; ((uint32_t)AUDIO_SET_COUNT > i) && ((uint32_t)AUDIO_SET_COUNT == found); i++ )
        {
            if ( kode_name_is(setting, names[i]) )
            {
                found = i;
            }
        }
        if ( (uint32_t)AUDIO_SET_COUNT == found )
        {
            kode_err_set("unknown setting '%s'", setting);
        }
    }
    return found;
}

/**
 * @brief Send setting @p idx to the speaker.
 * @param idx   An AUDIO_SET_* value.
 * @param value The new value; the error is set if it is out of range.
 * @return The sys answer; KODE_DENIED for a value out of range.
 */
static kode_status_t setting_send(uint32_t idx, uint32_t value)
{
    kode_status_t rc = KODE_DENIED;

    switch ( idx )
    {
    case (uint32_t)AUDIO_SET_VOLUME:
        if ( KDRV_ES8311_VOL_MAX < value )
        {
            kode_err_set("volume is 0 to %" PRIu32, (uint32_t)KDRV_ES8311_VOL_MAX);
        }
        else
        {
            rc = kode_sys_audio_volume((uint8_t)value);
        }
        break;
    case (uint32_t)AUDIO_SET_MIC_GAIN:
        if ( KDRV_ES8311_MIC_DB_MAX < value )
        {
            kode_err_set("mic_gain is 0 to %" PRIu32 " dB", (uint32_t)KDRV_ES8311_MIC_DB_MAX);
        }
        else
        {
            rc = kode_sys_audio_mic_gain((uint8_t)value);
        }
        break;
    case (uint32_t)AUDIO_SET_MUTE:
        if ( AUDIO_SWITCH_MAX < value )
        {
            kode_err_set("mute is 0 or %" PRIu32, (uint32_t)AUDIO_SWITCH_MAX);
        }
        else
        {
            rc = kode_sys_audio_mute(0U != value);
        }
        break;
    default:
        /* Not a setting. */
        break;
    }
    return rc;
}

bool kode_audio_set(const char *setting, uint32_t value)
{
    bool sent = false;

    if ( kode_enter("kode_audio_set") )
    {
        const uint32_t idx = setting_find(setting);

        if ( (uint32_t)AUDIO_SET_COUNT > idx )
        {
            kode_status_t const rc = setting_send(idx, value);

            if ( KODE_OK == rc )
            {
                sent = true;
            }
            else if ( KODE_NO_RESOURCES == rc )
            {
                kode_err_set("audio did not take the request");
            }
            else
            {
                /* setting_send() said why. */
            }
        }
    }
    return sent;
}

/** @brief What one try of the info carries. */
typedef struct {
    kdrv_es8311_info_t info;  /**< What the codec said.      */
    kode_status_t      rc;    /**< The last answer.          */
} info_try_t;

/** @brief One try of the info: true unless another task holds the speaker. */
static bool info_attempt(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the info_try_t kode_audio_get() passed */
    info_try_t *const t = (info_try_t *)ctx;

    t->rc = kode_block_audio_info(&t->info);
    return KODE_DENIED != t->rc;
}

/**
 * @brief The value of setting @p idx in @p info.
 * @param info What the codec said.
 * @param idx  An AUDIO_SET_* value.
 * @return The value; 0 past the last.
 */
static uint32_t setting_pick(const kdrv_es8311_info_t *info, uint32_t idx)
{
    uint32_t value = 0U;

    switch ( idx )
    {
    case (uint32_t)AUDIO_SET_VOLUME:
        value = info->volume;
        break;
    case (uint32_t)AUDIO_SET_MIC_GAIN:
        value = info->mic_db;
        break;
    case (uint32_t)AUDIO_SET_MUTE:
        if ( info->mute )
        {
            value = 1U;
        }
        break;
    default:
        /* Not a setting. */
        break;
    }
    return value;
}

uint32_t kode_audio_get(const char *setting)
{
    uint32_t value = 0U;

    if ( kode_enter("kode_audio_get") )
    {
        const uint32_t idx = setting_find(setting);

        if ( (uint32_t)AUDIO_SET_COUNT > idx )
        {
            info_try_t t;

            (void)memset(&t, 0, sizeof(t));
            t.rc = KODE_ERROR;
            (void)kode_retry(&info_attempt, &t, KODE_AUDIO_BUSY_MS);
            if ( KODE_OK == t.rc )
            {
                value = setting_pick(&t.info, idx);
            }
            else if ( KODE_DENIED == t.rc )
            {
                kode_err_set("%s", AUDIO_BUSY_TEXT);
            }
            else
            {
                kode_err_set("%s", AUDIO_DEAF_TEXT);
            }
        }
    }
    return value;
}

/**
 * @brief Whether @p ms is a length a recording can have; the error is set if not.
 * @param ms The length asked for.
 * @return true when it is 1 to KODE_AUDIO_RECORD_MAX_MS.
 */
static bool rec_length_ok(uint32_t ms)
{
    const bool ok = (0U != ms) && (KODE_AUDIO_RECORD_MAX_MS >= ms);

    if ( !ok )
    {
        kode_err_set("record length is 1 to %" PRIu32 " ms", (uint32_t)KODE_AUDIO_RECORD_MAX_MS);
    }
    return ok;
}

/**
 * @brief Turn the frames in the image into little-endian bytes, in place.
 * @param image The recording's image.
 * @param frames How many frames follow its header.
 */
static void rec_pack(uint8_t *image, uint32_t frames)
{
    /* cppcheck-suppress misra-c2012-11.3 ; the image holds 16-bit samples after its header */
    const int16_t *const samples = (const int16_t *)&image[KWAV_HEADER_BYTES];

    for ( uint32_t i = 0U; i < frames; i++ )
    {
        const uint16_t value = (uint16_t)samples[i];
        uint8_t *const out   = &image[KWAV_HEADER_BYTES + (i * AUDIO_FRAME_BYTES)];

        out[0] = (uint8_t)(value & AUDIO_BYTE_MASK);
        out[1] = (uint8_t)(value >> AUDIO_BYTE_BITS);
    }
}

/**
 * @brief An image for @p frames frames, from PSRAM.
 * @param frames How many it holds.
 * @return The header's room and the frames'; NULL with the error set if PSRAM has none to give.
 */
static uint8_t *rec_image(uint32_t frames)
{
    const size_t bytes = (size_t)KWAV_HEADER_BYTES + ((size_t)frames * AUDIO_FRAME_BYTES);
    uint8_t     *image = NULL;

    /* cppcheck-suppress misra-c2012-11.5 ; the allocator returns void *; the block holds bytes */
    image = (uint8_t *)khal_alloc_psram(sizeof(void *), bytes);
    if ( NULL == image )
    {
        kode_err_set("%s", kode_file_why(KODE_NO_RESOURCES));
    }
    return image;
}

/** @brief A recording being read from the microphone. */
typedef struct {
    uint32_t      no;    /**< Its number, which a stop names.                                 */
    uint32_t      id;    /**< The microphone's number; 0: it was not opened.                  */
    bool          bg;    /**< The recorder's task reads it, and says itself when it is over.  */
    bool          over;  /**< Nothing more of it comes.                                       */
    kode_status_t rc;    /**< What ended it if it failed; KODE_OK: it did not, a stop included. */
} take_t;

/** @brief A recording's number: never 0, and never the last one's. The caller holds the audio lock. */
static uint32_t rec_number(void)
{
    static uint32_t s_rec_serial;  /* the last number given */

    s_rec_serial++;
    if ( 0U == s_rec_serial )
    {
        s_rec_serial = 1U;
    }
    return s_rec_serial;
}

/**
 * @brief The recording is over: a stop does not wait for it any more.
 * @param no Its number; the recording that runs, if it is another, is left alone.
 */
static void rec_over(uint32_t no)
{
    uint_least32_t mine = no;

    (void)atomic_compare_exchange_strong(&s_rec_now, &mine, 0U);
}

/**
 * @brief Open the recording's microphone, waiting its turn.
 *
 * A stop ends the wait, and the recording with it: nothing of it comes.
 *
 * @param t The recording, its number set.
 * @return true unless it could not be opened, with @c rc saying why.
 */
static bool take_open(take_t *t)
{
    mic_try_t m = { t->no, 0U, KODE_ERROR };

    (void)kode_retry(&mic_attempt, &m, KODE_AUDIO_BUSY_MS);
    t->id   = m.id;
    t->rc   = m.rc;
    t->over = (KODE_OK != m.rc);
    if ( (KODE_DENIED == m.rc) && rec_stopped(t->no) )
    {
        t->rc = KODE_OK;
    }
    return KODE_OK == t->rc;
}

/**
 * @brief Close the recording's microphone; what it held can still be read. Closed already, it does nothing.
 *
 * With no event to ask with it records on, and the next call closes it.
 *
 * @param t The recording. One a call waits for is over for a stop once it is closed.
 */
static void take_close(const take_t *t)
{
    if ( (kode_block_audio_mic_close(t->id) != KODE_NO_RESOURCES) && !t->bg )
    {
        rec_over(t->no);
    }
}

/**
 * @brief Read @p want frames of the recording, a chunk at a time, until they are in or it ends.
 *
 * A stop closes the microphone, and the frames it held are read as the rest.
 *
 * @param t      The recording.
 * @param frames Where they go.
 * @param want   How many.
 * @return How many came.
 */
static uint32_t take_frames(take_t *t, int16_t *frames, uint32_t want)
{
    uint32_t have = 0U;

    while ( !t->over && (have < want) )
    {
        uint32_t      n   = want - have;
        size_t        got = 0U;
        kode_status_t rc  = KODE_ERROR;

        if ( AUDIO_CHUNK_FRAMES < n )
        {
            n = AUDIO_CHUNK_FRAMES;
        }
        if ( rec_stopped(t->no) )
        {
            take_close(t);
        }
        rc = kode_block_audio_mic_read(t->id, &frames[have], n, AUDIO_READ_MS, &got);
        have += (uint32_t)got;
        t->over = (KODE_OK != rc);
        if ( (KODE_OK != rc) && (KODE_DENIED != rc) )
        {
            t->rc = rc;
        }
    }
    return have;
}

/**
 * @brief End a recording a call waits for: no stop and no turn waits for it any more.
 * @param t The recording.
 */
static void rec_end(const take_t *t)
{
    rec_over(t->no);
    atomic_store(&s_rec_turn, false);
}

/**
 * @brief Begin a recording a call waits for: a stop finds it from here, also while its microphone opens.
 * @param t The recording.
 * @return true when it began, until rec_end(); false with the error set.
 */
static bool rec_begin(take_t *t)
{
    bool ok = false;

    t->no = rec_number();
    atomic_store(&s_rec_turn, true);
    atomic_store(&s_rec_now, t->no);
    ok = take_open(t);
    if ( ok )
    {
        atomic_store(&s_rec_any, true);
    }
    else
    {
        rec_end(t);
        kode_err_set("%s", mic_why(t->rc));
    }
    return ok;
}

/** @brief A recording to a file. */
typedef struct {
    const char   *user;   /**< The path as typed, for the errors.              */
    const char   *vol;    /**< The volume path.                                */
    uint8_t      *image;  /**< The header's room and cap frames.               */
    uint32_t      cap;    /**< Frames a piece holds.                           */
    uint32_t      want;   /**< Frames asked for.                               */
    uint32_t      kept;   /**< Frames the file holds and its header says.      */
    take_t        take;   /**< The recording.                                  */
} rec_file_t;

/**
 * @brief Say why a recording to a file ended before its time, and how much of it there is.
 * @param r   The recording.
 * @param why The reason.
 */
static void rec_file_cut(const rec_file_t *r, const char *why)
{
    kode_err_set("%s: %" PRIu32 " of %" PRIu32 " ms kept: %s", r->user, r->kept / AUDIO_FRAMES_PER_MS,
                 r->want / AUDIO_FRAMES_PER_MS, why);
}

/**
 * @brief Write the image's first @p n frames to the file, and then make its header say so.
 *
 * The first piece makes the file, with a header that says nothing follows; a
 * later one goes after what is there. The header is written again once the
 * frames are in, so it never says more than the file holds.
 *
 * @param r The recording.
 * @param n How many frames, above 0.
 * @return true when the file holds them; false with the error set.
 */
static bool rec_file_piece(rec_file_t *r, uint32_t n)
{
    const bool    first = (0U == r->kept);
    uint32_t      from  = KWAV_HEADER_BYTES;
    uint32_t      done  = 0U;
    kode_status_t rc    = KODE_OK;

    rec_pack(r->image, n);
    if ( first )
    {
        from = 0U;
        (void)kwav_build(0U, r->image, KWAV_HEADER_BYTES);
    }
    rc = kode_file_put_vol(r->user, r->vol, &r->image[from],
                           (KWAV_HEADER_BYTES - from) + (n * AUDIO_FRAME_BYTES), !first, &done);
    if ( (KWAV_HEADER_BYTES - from) < done )
    {
        const uint32_t in = (done - (KWAV_HEADER_BYTES - from)) / AUDIO_FRAME_BYTES;
        uint8_t        head[KWAV_HEADER_BYTES];

        (void)kwav_build(r->kept + in, head, sizeof(head));
        const kode_status_t patched = kode_file_put_start(r->vol, head, sizeof(head));

        if ( KODE_OK == patched )
        {
            r->kept += in;
        }
        else if ( KODE_OK == rc )
        {
            rc = patched;
            kode_err_set("%s: %s", r->user, kode_file_why(rc));
        }
        else
        {
            /* What stopped the frames is the reason. */
        }
    }
    if ( (KODE_OK != rc) && (0U < r->kept) )
    {
        rec_file_cut(r, kode_file_why(rc));
    }
    return KODE_OK == rc;
}

/**
 * @brief Record into the file until it holds what was asked, the recording ends or it is stopped.
 *
 * The microphone is closed before the last piece is written: the codec is
 * free while the volume works.
 *
 * @param r The recording, its microphone open.
 * @return true when the file holds what was recorded; false with the error set.
 */
static bool rec_file_run(rec_file_t *r)
{
    /* cppcheck-suppress misra-c2012-11.3 ; the image holds 16-bit samples after its header */
    int16_t *const samples = (int16_t *)&r->image[KWAV_HEADER_BYTES];
    uint32_t       taken   = 0U;
    bool           last    = false;
    bool           ok      = true;

    while ( ok && !last )
    {
        uint32_t n = r->want - taken;

        if ( r->cap < n )
        {
            n = r->cap;
        }
        const uint32_t got = take_frames(&r->take, samples, n);

        taken += got;
        last = r->take.over || (taken >= r->want);
        if ( last )
        {
            take_close(&r->take);
        }
        ok = (0U == got) || rec_file_piece(r, got);
    }
    take_close(&r->take);
    if ( ok && (KODE_OK != r->take.rc) )
    {
        const char *why = mic_end_why(r->take.rc);

        if ( 0U == r->kept )
        {
            kode_err_set("%s", why);
        }
        else
        {
            if ( (KODE_NO_RESOURCES == r->take.rc) && (r->cap < r->want) )
            {
                why = AUDIO_SLOW_TEXT;
            }
            rec_file_cut(r, why);
        }
        ok = false;
    }
    else if ( ok && (0U == r->kept) )
    {
        kode_err_set("%s", AUDIO_NOTHING_TEXT);
        ok = false;
    }
    else
    {
        /* All of it is there, or the error is set. */
    }
    return ok;
}

/**
 * @brief Record @p ms into the file at @p vol.
 *
 * To the card, a piece at a time. To the flash, all of it in memory first: a
 * write there loses sound of a recording.
 *
 * @param user The path as typed.
 * @param vol  Its volume path.
 * @param ms   The length, valid.
 * @return true when the file holds what was recorded; false with the error set.
 */
static bool rec_file(const char *user, const char *vol, uint32_t ms)
{
    rec_file_t r  = { user, vol, NULL, AUDIO_PIECE_FRAMES, ms * AUDIO_FRAMES_PER_MS, 0U,
                      { 0U, 0U, false, false, KODE_OK } };
    bool       ok = false;

    if ( kode_file_on_flash(vol) || (r.want < r.cap) )
    {
        r.cap = r.want;
    }
    r.image = rec_image(r.cap);
    if ( (NULL != r.image) && rec_begin(&r.take) )
    {
        ok = rec_file_run(&r);
        rec_end(&r.take);
    }
    khal_free(r.image);
    return ok;
}

bool kode_audio_record_file(const char *path, uint32_t ms)
{
    bool saved = false;

    if ( audio_enter("kode_audio_record_file") )
    {
        char vol[KODE_PATH_MAX];

        if ( !rec_length_ok(ms) )
        {
            /* The error is set. */
        }
        else if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_TEXT);
        }
        else if ( atomic_load(&s_bg_running) )
        {
            kode_err_set("%s", AUDIO_PLAYING_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else if ( kode_file_target_path(path, vol, sizeof(vol)) )
        {
            saved = rec_file(path, vol, ms);
        }
        else
        {
            /* The error is set. */
        }
        audio_leave();
    }
    return saved;
}

/**
 * @brief Record @p want frames into the caller's buffer.
 * @param buf    Where they go.
 * @param want   How many.
 * @param frames Out: how many came; left alone on a failure.
 * @return true when the recording did not fail; false with the error set.
 */
static bool rec_samples(int16_t *buf, uint32_t want, uint32_t *frames)
{
    take_t t  = { 0U, 0U, false, false, KODE_OK };
    bool   ok = false;

    if ( rec_begin(&t) )
    {
        const uint32_t got = take_frames(&t, buf, want);

        take_close(&t);
        if ( KODE_OK == t.rc )
        {
            *frames = got;
            ok      = true;
        }
        else
        {
            kode_err_set("%s", mic_end_why(t.rc));
        }
        rec_end(&t);
    }
    return ok;
}

bool kode_audio_record_samples(int16_t *buf, uint32_t cap, uint32_t ms, uint32_t *frames)
{
    bool     recorded = false;
    uint32_t got      = 0U;

    if ( audio_enter("kode_audio_record_samples") )
    {
        if ( (NULL == buf) || (0U == cap) )
        {
            kode_err_set("%s", AUDIO_NO_ROOM_TEXT);
        }
        else if ( !rec_length_ok(ms) )
        {
            /* The error is set. */
        }
        else if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_TEXT);
        }
        else if ( atomic_load(&s_bg_running) )
        {
            kode_err_set("%s", AUDIO_PLAYING_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else
        {
            uint32_t want = ms * AUDIO_FRAMES_PER_MS;

            if ( cap < want )
            {
                want = cap;
            }
            recorded = rec_samples(buf, want, &got);
        }
        audio_leave();
    }
    if ( NULL != frames )
    {
        *frames = got;
    }
    return recorded;
}

/** @brief The recorder's task: record into the image, make it a WAV, say it is over. */
static void rec_task(void *arg)
{
    /* cppcheck-suppress misra-c2012-11.3 ; the image holds 16-bit samples after its header */
    int16_t *const samples = (int16_t *)&s_rec.image[KWAV_HEADER_BYTES];
    take_t         t       = { s_rec.no, 0U, true, false, KODE_OK };
    uint32_t       got     = 0U;

    (void)arg;
    if ( !take_open(&t) )
    {
        KLOG_W(TAG, "the recording ended early: %s", mic_why(t.rc));
    }
    else
    {
        got = take_frames(&t, samples, s_rec.cap);
        take_close(&t);
        if ( KODE_OK != t.rc )
        {
            KLOG_W(TAG, "the recording ended early: %s", mic_end_why(t.rc));
        }
    }
    if ( 0U < got )
    {
        (void)kwav_build(got, s_rec.image, KWAV_HEADER_BYTES);
        rec_pack(s_rec.image, got);
    }
    atomic_store(&s_rec_got, got);
    atomic_store(&s_rec_running, false);
    rec_over(t.no);
}

/** @brief Whether the recording with the number in @p ctx is over; it is asked to end if not. */
/* cppcheck-suppress constParameterCallback ; the signature is the one kode_retry() takes */
static bool rec_ended(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the number rec_halt() passed */
    const uint32_t no    = *(const uint32_t *)ctx;
    const bool     ended = (atomic_load(&s_rec_now) != no);

    if ( !ended )
    {
        atomic_store(&s_rec_stop, no);
    }
    return ended;
}

/**
 * @brief Ask the recording that runs to end, and wait for it to. Takes no lock.
 * @return true when it is over or none ran; false if it did not end within KODE_AUDIO_BUSY_MS.
 */
static bool rec_halt(void)
{
    uint32_t no   = (uint32_t)atomic_load(&s_rec_now);
    bool     idle = (0U == no);

    if ( !idle )
    {
        idle = kode_retry(&rec_ended, &no, KODE_AUDIO_BUSY_MS);
    }
    return idle;
}

/**
 * @brief Take a new image for @p max_ms and start the recorder's task. The previous recording is dropped.
 * @param max_ms The length, valid.
 * @return true when the recorder runs; false with the error set.
 */
static bool rec_launch(uint32_t max_ms)
{
    const uint32_t cap = max_ms * AUDIO_FRAMES_PER_MS;
    bool           ok  = false;

    khal_free(s_rec.image);
    s_rec.cap = 0U;
    atomic_store(&s_rec_got, 0U);
    s_rec.image = rec_image(cap);
    if ( NULL != s_rec.image )
    {
        s_rec.cap = cap;
        s_rec.no  = rec_number();
        atomic_store(&s_rec_max_ms, max_ms);
        atomic_store(&s_rec_t0, kode_sys_time_ms());
        atomic_store(&s_rec_running, true);
        atomic_store(&s_rec_now, s_rec.no);
        if ( khal_task_start(&rec_task, AUDIO_REC_TASK_NAME, AUDIO_TASK_STACK_BYTES, AUDIO_TASK_PRIO,
                            NULL) == KODE_OK )
        {
            ok = true;
        }
        else
        {
            rec_over(s_rec.no);
            atomic_store(&s_rec_running, false);
            khal_free(s_rec.image);
            s_rec.image = NULL;
            s_rec.cap   = 0U;
            kode_err_set("no memory for the recording's task");
        }
    }
    atomic_store(&s_rec_any, ok);
    return ok;
}

bool kode_audio_record_start(uint32_t max_ms)
{
    bool started = false;

    if ( audio_enter("kode_audio_record_start") )
    {
        if ( !rec_length_ok(max_ms) )
        {
            /* The error is set. */
        }
        else if ( atomic_load(&s_bg_running) )
        {
            kode_err_set("%s", AUDIO_PLAYING_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else if ( !rec_halt() )
        {
            kode_err_set("%s", AUDIO_BUSY_TEXT);
        }
        else
        {
            started = rec_launch(max_ms);
        }
        audio_leave();
    }
    return started;
}

kode_audio_record_status_t kode_audio_record_status(void)
{
    kode_audio_record_status_t st = { false, 0U, 0U };

    if ( kode_enter("kode_audio_record_status") )
    {
        if ( atomic_load(&s_rec_running) )
        {
            const uint32_t spent = kode_sys_time_ms() - atomic_load(&s_rec_t0);
            const uint32_t max   = atomic_load(&s_rec_max_ms);

            st.recording = true;
            st.ms        = spent;
            if ( st.ms > max )
            {
                st.ms = max;
            }
        }
        else
        {
            st.frames = atomic_load(&s_rec_got);
            st.ms     = st.frames / AUDIO_FRAMES_PER_MS;
        }
    }
    return st;
}

bool kode_audio_record_stop(void)
{
    bool idle = false;

    if ( kode_enter("kode_audio_record_stop") )
    {
        if ( (0U == atomic_load(&s_rec_now)) && !atomic_load(&s_rec_any) )
        {
            kode_err_set("%s", AUDIO_NOTHING_TEXT);
        }
        else
        {
            idle = rec_halt();
            if ( !idle )
            {
                kode_err_set("%s", AUDIO_BUSY_TEXT);
            }
        }
    }
    return idle;
}

bool kode_audio_record_save(const char *path)
{
    bool saved = false;

    if ( audio_enter("kode_audio_record_save") )
    {
        /* Whether it runs is read first: what it brought is set before that. */
        const bool     running = atomic_load(&s_rec_running);
        const uint32_t got     = atomic_load(&s_rec_got);

        if ( running )
        {
            kode_err_set("%s", AUDIO_RECORDING_TEXT);
        }
        else if ( (NULL == s_rec.image) || (0U == got) )
        {
            kode_err_set("%s", AUDIO_NOTHING_TEXT);
        }
        else
        {
            saved = kode_file_put_bytes(path, s_rec.image, KWAV_HEADER_BYTES + (got * AUDIO_FRAME_BYTES), false);
        }
        audio_leave();
    }
    return saved;
}

/* ---- The stream a task writes itself ---------------------------------------- */

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_audio_stream_open(uint8_t channels)
{
    bool opened = false;

    if ( audio_enter("kode_audio_stream_open") )
    {
        if ( (KODE_SYS_AUDIO_CHANNELS_MONO != channels) && (KODE_SYS_AUDIO_CHANNELS_STEREO != channels) )
        {
            kode_err_set("a stream has 1 or 2 channels");
        }
        else if ( atomic_load(&s_bg_running) )
        {
            kode_err_set("%s", AUDIO_PLAYING_TEXT);
        }
        else if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_BUSY_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else if ( stream_begin(channels) )
        {
            atomic_store(&s_stream_running, true);
            opened = true;
        }
        else
        {
            /* stream_begin() said why */
        }
        audio_leave();
    }
    return opened;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_audio_stream_write(const int16_t *frames, uint32_t count, uint32_t ms, uint32_t *taken)
{
    bool   written = false;
    size_t got     = 0U;

    if ( NULL != taken )
    {
        *taken = 0U;
    }
    /* No turn is taken: a writer may wait for room, and the calls that take
     * a turn are refused by the open stream, not kept waiting behind it. */
    if ( kode_enter("kode_audio_stream_write") )
    {
        if ( !atomic_load(&s_stream_running) )
        {
            kode_err_set("%s", AUDIO_STREAM_NONE_TEXT);
        }
        else if ( (NULL == frames) || (0U == count) )
        {
            kode_err_set("no frames to write");
        }
        else
        {
            const kode_status_t rc = kode_block_audio_stream_write(frames, (size_t)count, ms, &got);

            if ( KODE_OK == rc )
            {
                written = true;
            }
            else if ( KODE_TIMEOUT == rc )
            {
                kode_err_quiet("the stream is full: %" PRIu32 " of %" PRIu32 " frames written",
                               (uint32_t)got, count);
            }
            else
            {
                /* Closed while this write waited, by a close or for silence:
                 * from here on there is no stream. */
                atomic_store(&s_stream_running, false);
                kode_err_set("the stream is no longer open: it was closed, or went %" PRIu32
                             " s without a write", AUDIO_STREAM_IDLE_S);
            }
            if ( NULL != taken )
            {
                *taken = (uint32_t)got;
            }
        }
    }
    return written;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_audio_stream_close(void)
{
    bool closed = false;

    if ( audio_enter("kode_audio_stream_close") )
    {
        if ( !stream_held() )
        {
            kode_err_set("%s", AUDIO_STREAM_NONE_TEXT);
        }
        else
        {
            const kode_status_t rc = kode_block_audio_stream_close();

            atomic_store(&s_stream_running, false);
            if ( KODE_OK == rc )
            {
                closed = true;
            }
            else if ( KODE_DENIED == rc )
            {
                kode_err_set("%s", AUDIO_STREAM_NONE_TEXT);
            }
            else
            {
                kode_err_set("%s", AUDIO_DEAF_TEXT);
            }
        }
        audio_leave();
    }
    return closed;
}

/* ---- The microphone a task reads itself ------------------------------------- */

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_audio_mic_open(void)
{
    bool opened = false;

    if ( audio_enter("kode_audio_mic_open") )
    {
        uint32_t id = 0U;

        if ( atomic_load(&s_bg_running) )
        {
            kode_err_set("%s", AUDIO_PLAYING_TEXT);
        }
        else if ( atomic_load(&s_rec_running) )
        {
            kode_err_set("%s", AUDIO_RECORDING_BUSY_TEXT);
        }
        else if ( opened_busy() )
        {
            /* The error is set. */
        }
        else if ( mic_begin(&id) )
        {
            atomic_store(&s_mic_app, id);
            opened = true;
        }
        else
        {
            /* mic_begin() said why */
        }
        audio_leave();
    }
    return opened;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_audio_mic_read(int16_t *frames, uint32_t count, uint32_t ms, uint32_t *got)
{
    bool   whole = false;
    size_t some  = 0U;

    /* No turn is taken, as in kode_audio_stream_write(). */
    if ( kode_enter("kode_audio_mic_read") )
    {
        const uint32_t id = atomic_load(&s_mic_app);

        if ( 0U == id )
        {
            kode_err_set("%s", AUDIO_MIC_NONE_TEXT);
        }
        else if ( (NULL == frames) || (0U == count) )
        {
            kode_err_set("%s", AUDIO_NO_ROOM_TEXT);
        }
        else
        {
            const kode_status_t rc = kode_block_audio_mic_read(id, frames, (size_t)count, ms, &some);

            if ( KODE_OK == rc )
            {
                whole = true;
            }
            else if ( KODE_TIMEOUT == rc )
            {
                kode_err_quiet("%" PRIu32 " of %" PRIu32 " frames have arrived", (uint32_t)some, count);
            }
            else
            {
                kode_err_set("%s", mic_end_why(rc));
            }
        }
    }
    if ( NULL != got )
    {
        *got = (uint32_t)some;
    }
    return whole;
}

/* cppcheck-suppress misra-c2012-8.7 ; a facade call: the apps outside this tree call it */
bool kode_audio_mic_close(void)
{
    bool closed = false;

    /* No turn is taken: another task's recording may keep it, over a
     * microphone that ended by itself. */
    if ( kode_enter("kode_audio_mic_close") )
    {
        const uint32_t id = atomic_exchange(&s_mic_app, 0U);

        if ( 0U == id )
        {
            kode_err_set("%s", AUDIO_MIC_NONE_TEXT);
        }
        else
        {
            const kode_status_t rc = kode_block_audio_mic_close(id);

            closed = (KODE_OK == rc);
            if ( KODE_NO_RESOURCES == rc )
            {
                /* It still records: it can be closed again. */
                uint_least32_t none = 0U;

                (void)atomic_compare_exchange_strong(&s_mic_app, &none, id);
            }
            if ( !closed )
            {
                kode_err_set("%s", mic_why(rc));
            }
        }
    }
    return closed;
}
