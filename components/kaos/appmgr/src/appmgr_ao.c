/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file appmgr_ao.c
 * @brief AO_AppMgr: owner of the apps region.
 */
#include "kaos.h"
#include "kaos_start.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "kqp.h"
#include "kaos_claim.h"
#include "kaos_store.h"
#include "kapp_cat.h"
#include "kdrv_apps.h"
#include "appmgr_backup.h"
#include "kdrv_kfw.h"
#include "kdrv_image_check.h"
#include "kapp_data.h"
#if CONFIG_KODEOS_BLE_CONSOLE
#include "kdrv_ble.h"      /* the console's second port: its backlog, before a launch */
#endif
#include "sdkconfig.h"
#include "kode_log.h"
#include "khal_crc32.h"
#include "khal_nvs.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kaos_claim.h"
#include "kverbs.h"

#include "appmgr_outcome.h"

#define TAG               "kaos.appmgr"
#define APPMGR_PROGRESS   (10U)          /* log every N percent; see progress_report() */
/* Idle time between chunks. AppMgr outranks the GUI, so without a gap it
 * would hold the CPU for the whole write and the interface would crawl. 10 ms
 * costs ~1.6s over a 5MB image - cheap for a UI that stays alive. */
#define APPMGR_CHUNK_GAP_TICKS KQP_TICKS_PER_MS(10U)

/* Set while a station verb times something a flash write would upset: a
 * write off a medium holds its next chunk until it clears. */
static volatile bool s_hold;

void appmgr_hold(bool on)
{
    s_hold = on;
}

/* Set while the station installs: nobody is using the glass, so a write off a
 * medium takes its next chunk at once instead of leaving the GUI a gap. */
static volatile bool s_fast;

void appmgr_fast(bool on)
{
    s_fast = on;
}

/** @brief The gap before the next chunk of a write off a medium. */
static uint32_t chunk_gap(void)
{
    uint32_t ticks = APPMGR_CHUNK_GAP_TICKS;

    if ( s_fast )
    {
        ticks = 1U;
    }
    return ticks;
}
/* No chunk for this long during an install and the host is presumed gone -
 * KODE_RECV_IDLE_MS (kqp_config.h) in ticks - KODE_RECV_IDLE_BLE_MS when the
 * payload rides BLE - this AO's own watchdog on the
 * command (README.md "The console": AO_Console disarms its 5 s one for the
 * length of this command and trusts this one instead - a 5 MB image over a
 * slow link runs for far longer than 5 s, and only the AO watching the
 * stream can tell "slow" from "dead"). */
#define APPMGR_RECV_IDLE_TICKS  KQP_TICKS_PER_MS(KODE_RECV_IDLE_MS)
/* The same watchdog for a transfer that rides BLE: a link that stalls for a
 * few seconds is slow, and the phone app waits 10 s for an ack. */
#define APPMGR_RECV_IDLE_BLE_TICKS  KQP_TICKS_PER_MS(KODE_RECV_IDLE_BLE_MS)
/* Insurance on the arming handshake itself, armed at the moment this AO
 * enters AppMgr_receiving: if the console's yes never arrives (its answer
 * event could not be allocated - the one path with nobody left to speak),
 * this is what gets the AO back to idle instead of stranding it forever.
 * Generous on purpose: the region work that runs before the deadline is
 * re-tightened takes seconds at worst, never half a minute. */
#define APPMGR_RECV_LONGSTOP_TICKS KQP_TICKS_PER_MS(30000U)
/* The same long-stop for AppMgr_opening, which waits on AO_Storage or AO_Net:
 * a lost answer must not leave the AO busy until a reset. Generous, because an
 * HTTP open can spend real time in DNS and a TLS handshake. */
#define APPMGR_OPEN_TICKS          KQP_TICKS_PER_MS(KODE_APPMGR_OPEN_MS)
/* The same long-stop again, between two chunks of a write off a medium. A
 * chunk that never arrives - a request or a data event lost on a dry pool -
 * left AppMgr_flashing writing forever, with the reader still held. Above
 * the network stream's own 15 s, so a server that went quiet is reported
 * by AO_Net first, as what it is. */
#define APPMGR_CHUNK_TICKS         KQP_TICKS_PER_MS(30000U)
/* How many times in a row a chunk the card failed to give is read again. */
#define APPMGR_CHUNK_AGAIN         2U
/* Between "the image is installed" and the reset that boots it: long enough
 * for AO_Log's lower-priority task to put `>ok` on the wire first. */
#define APPMGR_ANSWER_DRAIN_TICKS KQP_TICKS_PER_MS(50U)
/* Over BLE the answer may still be queued for the link after that wait: the
 * launch looks again every APPMGR_ANSWER_DRAIN_TICKS, up to this long. */
#define APPMGR_ANSWER_BLE_TICKS   KQP_TICKS_PER_MS(KODE_RECV_DRAIN_BLE_MS)
/* Region bytes read per step while an evicted app is copied out of the
 * region: the same 32 KB the writes use, so a step stays short (rule 5). */
#define APPMGR_KEEP_CHUNK      (32U * 1024U)
/* The wait before an idle AO_AppMgr looks at the copies of its apps, and the
 * pause after a copy was written before the next app. */
#define APPMGR_BACKUP_IDLE_TICKS KQP_TICKS_PER_MS(KODE_APP_BACKUP_IDLE_MS)
#define APPMGR_BACKUP_GAP_TICKS  KQP_TICKS_PER_MS(KODE_APP_BACKUP_GAP_MS)
_Static_assert(UINT8_MAX > KODE_APP_COPY_BUSY_TRIES,
               "the busy answers of a copy an install waits for are counted in a byte");
#define APPMGR_NO_SEQ            0U       /**< No install number: install numbers start at 1. */
#define APPMGR_US_PER_MS         1000ULL   /**< Microseconds in a millisecond: a wake's time is in microseconds. */
#define APPMGR_KEEP_TMP_SUFFIX KODE_CARD_APP_TMP   /**< What a copy's name carries while it is written. */
#define APPMGR_LOAN_BITS       8U       /**< Bits of to_return: one per buffer a medium can lend. */
#define APPMGR_STAGE_PIECE     (32U * 1024U)   /**< Bytes of the held image one APP_STAGE_DATA_SIG serves: a medium's chunk. */
#define APPMGR_STAGE_GROW      (1024U * 1024U) /**< Bytes the held copy grows by when a download did not say its length. */
/* Re-publish the percent this often while the AO waits on the network: the
 * open of a download, a file that stops arriving, a data folder being fetched.
 * AO_Power takes the LED's orange pulse back after three seconds without a
 * report, and the glass's write card has nothing to follow between two. */
#define APPMGR_WAIT_BEAT_MS    1000U
#define APPMGR_WAIT_BEAT_TICKS KQP_TICKS_PER_MS(APPMGR_WAIT_BEAT_MS)
/* How many of those beats a fetch's card waits for the install the fetch
 * announced (appmgr_appdata_get_request()'s `install`): the beat that says the
 * card again is the one that counts its time. */
#define APPMGR_HOLD_BEATS      (KODE_APPMGR_HOLD_MS / APPMGR_WAIT_BEAT_MS)
_Static_assert(((KODE_APPMGR_HOLD_MS % APPMGR_WAIT_BEAT_MS) == 0U)
               && (0U < APPMGR_HOLD_BEATS) && (UINT8_MAX >= APPMGR_HOLD_BEATS),
               "a held card's wait is a whole number of beats that fits its count");
/* How long the card may take over one copy before it is given up on: a base
 * that covers mounting and a slow counterfeit card, plus a second for every
 * 128 KB, so a 13 MB extent gets nearly three minutes and a small one a
 * minute. The state has no other way out of a request AO_Storage dropped on
 * a dry pool, which it does without an answer. */
#define APPMGR_KEEP_WRITE_BASE_S   (60U)          /**< Seconds any copy gets.  */
#define APPMGR_KEEP_WRITE_PER_S_B  (128U * 1024U) /**< Bytes per extra second. */
#define APPMGR_KEEP_WRITE_TICKS(len_) \
    KQP_TICKS_PER_MS((APPMGR_KEEP_WRITE_BASE_S \
                      + ((len_) / APPMGR_KEEP_WRITE_PER_S_B)) * 1000U)

/* The events carry copies of strings whose arrays belong to kdrv, which kqp
 * sits below and cannot include: the sizes are twinned in kqp_config.h, and
 * this is the layer that sees both. */
_Static_assert(KODE_APP_PROJECT_MAX == KDRV_SLOT_PROJECT_MAX,
               "KODE_APP_PROJECT_MAX twins KDRV_SLOT_PROJECT_MAX");
_Static_assert(KODE_APP_DATE_MAX == KAPP_IDF_DATE_MAX,
               "KODE_APP_DATE_MAX twins KAPP_IDF_DATE_MAX");
_Static_assert(KODE_APP_TIME_MAX == KAPP_IDF_TIME_MAX,
               "KODE_APP_TIME_MAX twins KAPP_IDF_TIME_MAX");
/* The entry's date and time are copied out of the slot descriptor
 * kdrv_apps_desc() fills, and a descriptor field of another size would cut
 * them or leave room unused without a word. */
_Static_assert(KODE_APP_DATE_MAX == sizeof(((kdrv_slot_desc_t *)NULL)->date),
               "AppEntryEvt.build_date is the size of kdrv_slot_desc_t.date");
_Static_assert(KODE_APP_TIME_MAX == sizeof(((kdrv_slot_desc_t *)NULL)->time),
               "AppEntryEvt.build_time is the size of kdrv_slot_desc_t.time");
/* A fetch request carries a base URL: it has to stay out of the jumbo pool,
 * which a FlashReqEvt, the widest request of this AO, is asserted to (kqp.c). */
_Static_assert(sizeof(AppDataGetReqEvt) <= sizeof(FlashReqEvt),
               "AppDataGetReqEvt must not reach the jumbo pool");
_Static_assert(sizeof(AppDataGetRspEvt) <= sizeof(AppFindRspEvt),
               "AppDataGetRspEvt must fit the pool an AppFindRspEvt fits");
/* What a listing and an eviction answer hold at once, in medium-tier events:
 * AO_Gui can hold a page of apps and a page of files (KODE_STORAGE_LIST_MAX
 * entries and an end each) while an eviction answer (KODE_APP_EVICT_MAX and an
 * end) arrives. The pool must outlive the three together. */
_Static_assert(((2U * (KODE_STORAGE_LIST_MAX + 1U)) + (KODE_APP_EVICT_MAX + 1U))
               < KQP_MEDIUM_POOL_COUNT,
               "the medium pool must outlive two pages and an eviction answer");
/* AppEvictEndEvt.victims is a byte: every directory slot, and the one the
 * directory itself would take once it is full. */
_Static_assert((KAPPS_MAX_ENTRIES + 1U) <= UINT8_MAX,
               "AppEvictEndEvt.victims must hold every victim of a plan");

/* The recovery of an install a reset cut runs one step at a time, each step
 * started by a one-shot timer rather than posted at once, so everything else
 * on the board runs between two. A step folds at most this many bytes of an
 * image into its CRC: the read through the flash is the cost, and the time it
 * takes is kept to a few tens of milliseconds, whatever the image's size. */
#define APPMGR_UNDO_PACE_MS     50U                 /**< Between two steps of the recovery.        */
#define APPMGR_UNDO_PACE_TICKS  KQP_TICKS_PER_MS(APPMGR_UNDO_PACE_MS) /**< The same in ticks.      */
#define APPMGR_UNDO_STEP_BYTES  (512U * 1024U)      /**< Bytes of an image one step folds into its CRC. */

/** Listings a start-up recovery holds for after it ends: the launcher's and the console's, and room. */
#define APPMGR_REC_LIST_MAX  4U

/* How long AO_Storage gets to answer one folder request of the tidy step
 * (APPMGR_TIDY_MS, kaos.h) before this AO gives up on it and goes on. The
 * install has already succeeded when the wait starts, so the budget only
 * bounds how long a silent AO_Storage can hold the apps region's owner and
 * the install's end. */
#define APPMGR_TIDY_TICKS   KQP_TICKS_PER_MS(APPMGR_TIDY_MS)   /**< APPMGR_TIDY_MS (kaos.h) in ticks. */
#define APPMGR_WIPE_TICKS   KQP_TICKS_PER_MS(APPMGR_WIPE_MS)   /**< APPMGR_WIPE_MS (kaos.h) in ticks. */
#define APPMGR_RM_TICKS     KQP_TICKS_PER_MS(APPMGR_RM_MS)     /**< APPMGR_RM_MS (kaos.h) in ticks. */
#define APPMGR_RM_RETRY_TICKS KQP_TICKS_PER_MS(KODE_APPMGR_RM_RETRY_MS) /**< The pause before an evicted app's folders are asked again, in ticks. */
_Static_assert(UINT8_MAX > KODE_APPMGR_RM_TRIES,
               "the busy answers of an evicted app's delete are counted in a byte");
#define APPMGR_PUT_RETRY_TICKS KQP_TICKS_PER_MS(KODE_APPMGR_PUT_RETRY_MS) /**< The pause before a fetched folder's put is asked again, in ticks. */
#define APPMGR_TIDY_LATE_TICKS KQP_TICKS_PER_MS(APPMGR_TIDY_LATE_MS) /**< APPMGR_TIDY_LATE_MS (kaos.h) in ticks. */

/* Where a package's files go is asked of AO_Storage before the install gives
 * anything up (AppMgr_planning). A card put in since the last listing is
 * mounted for the answer, so it gets the long-stop of an open. */
#define APPMGR_FILES_PLAN_TICKS  KQP_TICKS_PER_MS(KODE_APPMGR_OPEN_MS) /**< The longest the answer is waited for, in ticks. */
#define APPMGR_FILES_PLAN_TRIES  KODE_APPMGR_PUT_TRIES   /**< Busy answers asked again before the install ends busy. */
#define APPMGR_FILES_RETRY_TICKS APPMGR_PUT_RETRY_TICKS  /**< The pause before each of those, in ticks. */
_Static_assert(UINT8_MAX > APPMGR_FILES_PLAN_TRIES,
               "the busy answers of the question about the files are counted in a byte");

/* The files themselves are written once the image is in and verified, before
 * the directory is committed (AppMgr_putting). */
#define APPMGR_FILES_PUT_TICKS   KQP_TICKS_PER_MS(KODE_APPFILES_PUT_MS) /**< The longest the put's answer is waited for, in ticks. */
#define APPMGR_PUT_PHRASE_WORDS  80U    /**< Bytes of that phrase's own words and its two numbers, beside the two names. */
#define APPMGR_PUT_PHRASE_MAX    (KDRV_SLOT_PROJECT_MAX + KFW_FL_NAME_BYTES + APPMGR_PUT_PHRASE_WORDS) /**< Bytes of the log's phrase for a put that ended the install: the project and the file it stopped at, whole. */
#define APPMGR_TAG_NONE          (0U) /**< No question about the files: never handed out as a tag. */
#define APPMGR_MISNAMED_SAID     "the package's files are named for another app" /**< The refusal of such a package, said once. */
#define APPMGR_CUT_SAID          "the package's image ends before its descriptor" /**< The refusal of a package with files whose image is cut, said once. */
#define APPMGR_GATE_HEAD_LEN     ((uint32_t)KAPP_DESC_OFF) /**< Bytes of an image that hold IDF's descriptor: it ends where the manifest begins. */

/* An app's data folder fetched from a URL (APPDATA_GET_REQ_SIG): its two
 * files, by the names the folder gives them. */
#define GET_JSON_NAME   KAPP_DATA_JSON_NAME   /**< The folder's first file.               */
#define GET_ICON_NAME   KAPP_DATA_ICON_NAME   /**< Its second, and what app.json calls it. */

/* Which part of a fetch is out. */
enum {
    GET_STEP_JSON = 0,   /**< app.json is being read from the URL.   */
    GET_STEP_ICON,       /**< icon.k64 is.                           */
    GET_STEP_PUT,        /**< AO_Storage is writing the folder.      */
    GET_STEP_RETRY       /**< AO_Storage had no turn for the put: the
                          *   next try waits for the timer.            */
};

/* Immutable (statically allocated) outcome events, published on the QF bus.
 * Static events are never garbage-collected, so publishing them repeatedly is
 * safe. The done is the exception: it names what was installed, so
 * flash_done_publish() allocates one, and this unnamed instance goes out only
 * when the pool is dry - the end of a write still has to arrive. */
static const AppFlashDoneEvt s_flash_done_evt = {
    QEVT_INITIALIZER(APP_FLASH_DONE_SIG), ""
};
static const AppFlashFailEvt s_flash_fail_evt = {
    QEVT_INITIALIZER(APP_FLASH_FAIL_SIG), (uint8_t)KFAIL_WRITE
};
/* An install refused for now: the card stayed busy while an app it evicts
 * was copied to it, or AO_Storage had another file open when the install's
 * own was to open. */
static const AppFlashFailEvt s_flash_busy_fail_evt = {
    QEVT_INITIALIZER(APP_FLASH_FAIL_SIG), (uint8_t)KFAIL_BUSY
};
/* An install ended over its files: they fit nowhere, the medium would not
 * take them, or they are not sound. */
static const AppFlashFailEvt s_flash_files_room_evt = {
    QEVT_INITIALIZER(APP_FLASH_FAIL_SIG), (uint8_t)KFAIL_FILES_ROOM
};
static const AppFlashFailEvt s_flash_files_write_evt = {
    QEVT_INITIALIZER(APP_FLASH_FAIL_SIG), (uint8_t)KFAIL_FILES_WRITE
};
static const AppFlashFailEvt s_flash_files_damaged_evt = {
    QEVT_INITIALIZER(APP_FLASH_FAIL_SIG), (uint8_t)KFAIL_FILES_DAMAGED
};
static const QEvt s_recv_again_evt = QEVT_INITIALIZER(RECV_AGAIN_SIG);
/* Posted to self, one per removed app's header (AppMgr_scrubbing): each erase
 * is a step of its own, so a request that arrives between two is answered. */
static const QEvt s_keep_only_step_evt = QEVT_INITIALIZER(APP_KEEP_ONLY_STEP_SIG);
static const QEvt s_recv_ready_evt = QEVT_INITIALIZER(RECV_READY_SIG);
static const QEvt s_recv_ack_evt   = QEVT_INITIALIZER(RECV_ACK_SIG);
static const QEvt s_recv_done_evt  = QEVT_INITIALIZER(RECV_DONE_SIG);
static const QEvt s_recv_fail_evt  = QEVT_INITIALIZER(RECV_FAIL_SIG);
static const QEvt s_recv_stall_evt = QEVT_INITIALIZER(RECV_STALL_SIG);
/* Posted to AO_Log, not published: only AppMgr_receiving's idle watchdog
 * sends this, to abandon raw mode when the reader task may still be mid-
 * transfer (a transfer that finished on the wire disarms raw mode itself). */
static const QEvt s_raw_end_evt    = QEVT_INITIALIZER(CONSOLE_RAW_END_SIG);

/* Where the install in hand came from (spec, "Sources"): what AppMgr.origin
 * holds. Constants and no type of their own - the field is a uint8_t, as the
 * events' enums are, and a type nothing names is MISRA 2.3. */
enum {
    APPMGR_ORIGIN_FILE = 0,  /**< A file on the internal FAT.                 */
    APPMGR_ORIGIN_CARD,      /**< A file on the card: a failed copy cancels.  */
    APPMGR_ORIGIN_NET,       /**< A URL.                                      */
    APPMGR_ORIGIN_MAILBOX,   /**< app_pending.                                */
    APPMGR_ORIGIN_CONSOLE    /**< A terminal install: cannot restart, copies
                              *   nothing.                                    */
};

/* How an install ends once its folders are in order (tidy_begin()). Constants
 * and no type, as the origins above. */
enum {
    TIDY_AFTER_FLASH = 0,    /**< From a medium: the done, then the launch.   */
    TIDY_AFTER_RECV,         /**< From the console: the done, the `>ok`, then
                              *   the launch.                                 */
    TIDY_AFTER_ADOPT,        /**< From the mailbox: the boot request.        */
    TIDY_AFTER_ERASE,        /**< An app erased: its files and its folder go
                              *   with it, on both media.                    */
    TIDY_AFTER_KEEP          /**< Every app but one erased: the data folders
                              *   go (the reset's clear takes the files
                              *   folders), then the asker is answered.       */
};

/* Which folder request is out, and so which answer settles it. */
enum {
    TIDY_STEP_NONE = 0,      /**< None: nothing is owed.                      */
    TIDY_STEP_PUT,           /**< The installed app's folder is being written. */
    TIDY_STEP_RM_OWN,        /**< The installed app's folder is being deleted. */
    TIDY_STEP_RM_VICTIM,     /**< An evicted app's folder is being deleted.   */
    TIDY_STEP_RM_AGAIN,      /**< AO_Storage refused that delete as busy: it
                              *   is asked again when `tidy` fires.           */
    TIDY_STEP_WIPE           /**< An erased app's files are being taken off
                              *   both media.                                 */
};

/** @brief Which way an app an install evicted went (undo_table_t.fate). */
enum {
    UNDO_STAYS = 0,   /**< Never left the directory, or could not be put back. */
    UNDO_CHECK,       /**< A reset cut the install: its image is still to be verified. */
    UNDO_GONE,        /**< Overwritten, and gone.                               */
    UNDO_BACK         /**< Put back.                                            */
};

/**
 * @brief AO_AppMgr's table of what an install evicted.
 *
 * Its head is the blob kept in NVS, byte for byte: the header and the first
 * `count` records. What became of each victim follows it and never leaves
 * RAM: it lives and dies with the table, in the same PSRAM block.
 */
typedef struct {
    appmgr_undo_hdr_t hdr;                       /**< Version and count.        */
    appmgr_undo_rec_t rec[KAPPS_MAX_ENTRIES];    /**< One per victim, the first `count` of them. */
    uint8_t           fate[KAPPS_MAX_ENTRIES];   /**< UNDO_*: what became of each; not in the blob. */
} undo_table_t;

/** @brief The CRC-32 of each victim's extent, taken by the install's round (PSRAM, like the undo table). */
typedef struct {
    uint32_t seq[KAPPS_MAX_ENTRIES];   /**< The victims, by install number, in eviction order. */
    uint32_t crc[KAPPS_MAX_ENTRIES];   /**< Of each one's extent, in the order of seq[]. */
    bool     ok[KAPPS_MAX_ENTRIES];    /**< crc[] holds that victim's.                 */
    uint32_t done;                     /**< Bytes of the extent in hand already folded in. */
    uint32_t run;                      /**< The running CRC of that extent.            */
} keep_crcs_t;

/* A record is a directory entry and a name with nothing between, and a table
 * has a slot for every entry of the directory: the layout in NVS is this one. */
_Static_assert(sizeof(appmgr_undo_hdr_t) == APPMGR_UNDO_HDR_LEN,
               "the table's header is a frozen NVS layout");
_Static_assert(sizeof(appmgr_undo_rec_t) == APPMGR_UNDO_REC_LEN,
               "the table's record is a frozen NVS layout");
_Static_assert(sizeof(appmgr_undo_rec_t)
               == (sizeof(kapps_entry_t) + KDRV_SLOT_PROJECT_MAX + sizeof(uint32_t)),
               "a record is a directory entry, a name and a CRC");
_Static_assert(APPMGR_UNDO_MAX == KAPPS_MAX_ENTRIES,
               "a table holds every slot of the directory");

/** @brief The apps-region AO, plus the state of one in-flight copy. */
typedef struct {
    QActive  super;
    QTimeEvt pacer;          /**< Spaces the chunk requests; see above.      */
    char     file[KODE_APP_FILE_MAX];
    bool     writing;        /**< kdrv_apps holds an open write session.     */
    /* Which borrowed buffers are waiting to go back, and whether the pacer is
     * already counting. Two buffers can be in flight, so one index is not
     * enough: the pacer would be armed twice and one buffer refilled twice. */
    uint8_t  to_return;      /**< Bitmask of buffer indices to hand back.    */
    bool     pacing;         /**< The pacer is armed; do not arm it again.   */
    /* A chunk read from the card that comes back with an error is read again
     * from where it starts, with the card mounted again (chunk_again()). */
    bool     rd_card;        /**< The file being written is on the card.     */
    uint8_t  rd_again;       /**< Reads again of the chunk now due.          */
    uint32_t rd_off;         /**< The file's bytes delivered so far.         */
    size_t   total;
    /* What the sink has produced: kfw_produced(), or the fed length in bypass
     * mode. region_install() records it as the extent's size, and every
     * progress percentage is taken from it. AppMgr_receiving counts the wire
     * apart, in recv_wire. */
    size_t   written;
    unsigned next_report;    /**< Next percentage worth logging.             */
    unsigned reported;       /**< Last percentage published on the bus.      */
    bool     launch;         /**< Boot the slot once written.                */
    uint32_t dst_offset;     /**< Region-relative offset this write targets. */
    /* Which of the two destinations this conversation with AO_Storage is
     * feeding: the apps region (false, the default) or the inactive kodeOS
     * OTA slot (true). One conversation, one struct, two
     * places the bytes can land - see the four branch points in
     * AppMgr_opening/consume_chunk/flash_finish/flash_cleanup. */
    bool     os_target;
    /* The destination the four write sites call. os_target still decides what
     * happens after the write (AO_Boot selects otadata and resets) and what the
     * progress event reports. */
    const kfw_sink_t     *sink;      /**< Never NULL while writing.          */
    kdrv_apps_sink_ctx_t  sink_ctx;  /**< Only the region sink reads it.     */
    /* dst=pending parks the container verbatim, so the decoder is out of the
     * path for that one destination - see kdrv_apps_pending_sink(). Reading
     * it back later is what verifies it, which is the point. */
    bool                  bypass;
    /* src=pending with an explicit dst: the intent sector is the host tool's
     * way of saying where an image goes, and an operator who typed dst=
     * has already said it more clearly. */
    bool                  dst_forced;
    /* What an adoption the console asked for does once the app is in:
     * `install src="pending" dst=app`'s `run`. Read only when keep_forced
     * says the console asked; a boot-time adoption is always sticky. */
    bool                  adopt_run;
    char                  own[KDRV_SLOT_PROJECT_MAX]; /**< The project of the kodeOS running:
                                                       *   no app's. "" in an app, and when the
                                                       *   image cannot say. */
    /* Which medium the chunks come from. A URL and a file are the same
     * conversation - open, response, data with a lent buffer, return - so
     * this only decides which AO to talk to, not how. */
    bool                  from_net;
    /* AO_Net's transfer is this install's: its open was asked for and not
     * refused. A refused or failed open leaves AO_Net holding nothing, and a
     * close then would end whoever holds its one transfer next. */
    bool                  net_held;
    /* The mailbox copy reads by offset, so it needs to count what it has
     * CONSUMED from the source - which since the decoder arrived is no
     * longer the same number as what has been produced into the sink. One
     * field doing both jobs read the container back from the wrong offset
     * the first time a compressed one was parked. */
    uint32_t              src_len;    /**< Bytes the mailbox holds.        */
    uint32_t              consumed;   /**< Bytes read out of it so far.    */

    /* ---- An image arriving on the console (APP_RECV_REQ_SIG) ------------ */
    QTimeEvt idle;           /**< No chunk for this long: the host is gone.  */
    QTimeEvt beat;           /**< Says the percent again once a second while the
                              *   network is waited on (APP_BEAT_SIG).        */
    QTimeEvt answer;         /**< Lets the `>ok` reach the wire before the
                              *   board resets into the new app; see
                              *   AppMgr_launching.                          */
    uint8_t  recv_src;       /**< KODE_CONSOLE_SRC_*: the port the payload
                              *   rides, which sets the idle bound and
                              *   whether the launch waits for the link.      */
    uint32_t answer_polls;   /**< Times the launch has looked at the BLE
                              *   console's backlog and found it not empty.   */
    uint32_t recv_crc;       /**< Running CRC over what has arrived.         */
    char     recv_name[KODE_APP_PROJECT_MAX]; /**< The project the host says
                              *   the image is, or "": the app it replaces. */
    char     project[KODE_APP_PROJECT_MAX];   /**< The app being written, by
                              *   its project name, for the reports; ""
                              *   until it is known (project_note()).       */
    uint32_t recv_want;      /**< What that CRC must equal at the end.       */
    /* The chunk buffer of the two transfers that bring their own bytes,
     * adoption and a console stream. A stream fills a whole KODE_RECV_CHUNK
     * before each flash write, because a write freezes the reader task. PSRAM,
     * taken once by AppMgr_initial; one buffer serves both, since neither
     * starts while the other runs. NULL if PSRAM had no 4 KB at boot: both
     * transfers are refused. */
    uint8_t *chunk;
    uint32_t recv_fill;      /**< Bytes staged in `chunk`, not yet written. */
    /* Bytes the host has put on the wire this transfer, counted as they are
     * copied into `chunk`. The completion check compares this, not `written`,
     * with the announced size: a failed flash write does not move `written`,
     * and the transfer would end as a stall instead of a write error. */
    uint32_t recv_wire;
    /* The size the console announced: what the wire carries, and the only
     * number recv_wire is counted against. `total` is the image's length once
     * the decoder has placed it (appmgr_place()), which is shorter than the
     * wire for a container (its header, its block) and longer for a deflated
     * one; the two were one field, and a container ended its transfer at the
     * wrong byte. */
    uint32_t recv_size;
    bool     recv_ok;        /**< false once a write fails mid-stream; the
                              *   remaining chunks are still drained (the
                              *   host's byte count is the wire's only
                              *   boundary) but no longer written.           */

    /* ---- Reading the source through before an install gives anything up --
     * An install whose plan evicts stops at that plan and its source is read
     * through once, through the decoder into kdrv_image_check's sink: a bare
     * image as it is, a .kfw container as the image its payload decodes to,
     * the container's digest compared at its end. A source that does not hold
     * together ends the install with nothing given up; one that does starts
     * the install again from the top with verify_done set, as the keep round
     * does. A file is read again from where it lies (AppMgr_verifying). A URL
     * and a terminal install cannot be read twice, so their read-through keeps
     * every byte in `stage`, in PSRAM, and the install reads that copy: a URL
     * is downloaded again into it by AppMgr_verifying, a terminal's wire goes
     * into it from its first chunk (AppMgr_receiving, `staging`) and is
     * written once the wire has ended. No PSRAM for the copy ends the install
     * with nothing given up. The mailbox is verified in place. */
    bool        verify_pending;                /**< appmgr_place() deferred: read the source through first. */
    bool        verify_done;                   /**< The source was read through, or needs no reading. */
    bool        verify_restart;                /**< The next FLASH_REQ_SIG, or the mailbox's next APP_ADOPT_SIG,
                                                *   goes on with this install: its source was read through,
                                                *   the copy it waited for is seen to, or its files have
                                                *   somewhere to go. */
    bool        verify_opened;                 /**< The read-through's own open has answered. */
    uint8_t    *stage;                         /**< PSRAM: a URL's or a terminal's image, held whole;
                                                *   NULL when none. Freed by keep_clear(). */
    uint32_t    stage_cap;                     /**< Bytes `stage` has room for.               */
    uint32_t    stage_len;                     /**< Bytes `stage` holds.                      */
    uint32_t    stage_said;                    /**< Bytes the download said it holds; 0 for none. */
    uint32_t    stage_at;                      /**< The first byte not yet served.            */
    uint32_t    stage_off[APPMGR_LOAN_BITS];   /**< Where each piece lent out starts.         */
    uint8_t     stage_lent;                    /**< Bit n: piece n is lent, not yet returned. */
    uint8_t     stage_asked;                   /**< Pieces asked for and not yet served.     */
    bool        from_stage;                    /**< The install reads `stage`, not a medium.  */
    bool        staging;                       /**< A terminal's wire goes into `stage` and the check. */
    bool        recv_owed;                     /**< A terminal install written from `stage`: the
                                                *   console's `>ok` or `>err` is still owed. */

    /* ---- Where the package's files go, asked before anything is given up --
     * A package with a files block stops at its header the first time, as
     * the read-through does, and AO_Storage is asked where the files fit
     * (AppMgr_planning). KODE_OK starts the install again from the top with
     * the medium remembered in files_medium; any other answer ends it with
     * nothing given up. A terminal's wire is held in `stage` first, as one
     * that evicts is, and asked about once it has ended. The mailbox is asked
     * from APP_ADOPT_SIG, before its plan. keep_clear() forgets all but
     * files_stale at the end of every install. */
    bool        files_pending;                 /**< appmgr_place() deferred: ask where the files go first. */
    bool        files_asked;                   /**< This install's answer is in: files_medium holds it. */
    bool        files_out;                     /**< A question is posted and its answer not yet in. */
    AppDataMedium files_medium;                /**< Where the answer puts the files; APPDATA_MEDIUM_NONE
                                                *   while there is none. */
    uint8_t     files_count;                   /**< The block's count, as asked.               */
    kfw_fl_dest_t files_dest;                  /**< Where the block asks its files to go.      */
    uint8_t     files_tries;                   /**< Busy answers of the question in hand.      */
    uint16_t    files_tag;                     /**< The tag of the question out.               */
    uint16_t    files_stale;                   /**< The tag of a question given up on, whose
                                                *   answer may still come; APPMGR_TAG_NONE
                                                *   for none.                                   */
    uint32_t    files_len;                     /**< The block's total_len, as asked.           */
    char        files_project[KDRV_SLOT_PROJECT_MAX]; /**< The name asked with: the package's own. */

    /* ---- The files written before the commit -----------------------------
     * Once the image is in and verified, the files block goes to AO_Storage
     * and AppMgr_putting waits for it to be in place; only then is the
     * directory committed. A put that fails or runs out of time ends the
     * install with nothing committed. A package with no files never waits. */
    bool        put_on;                        /**< AppMgr_putting owns the install.            */
    bool        put_out;                       /**< The put is posted and its answer not yet in. */
    uint8_t     put_after;                     /**< TIDY_AFTER_FLASH or TIDY_AFTER_ADOPT: how the
                                                *   commit ends once the files are in.          */
    uint16_t    put_tag;                       /**< The tag of the put out.                    */
    uint16_t    put_stale;                     /**< The tag of a put given up on, whose answer
                                                *   may still come; APPMGR_TAG_NONE for none.   */
    uint16_t    tag_last;                      /**< The last tag handed out, plan or put.      */
    bool        idle_stale;                    /**< An expiry of idle from the flashing that
                                                *   handed over is still queued: AppMgr_planning
                                                *   or AppMgr_putting drops it.                 */

    /* ---- The image's own name, against the name its files go by --------
     * Every decode session of an app goes through the gate (gate_sink()):
     * with a files block the image's first APPMGR_GATE_HEAD_LEN bytes are held
     * in PSRAM until IDF's descriptor in them is read, and an image whose
     * project is not files_project is refused before a byte of it reaches its
     * sink. */
    const kfw_sink_t *gate_inner;              /**< The sink behind the gate.                   */
    uint8_t    *gate_head;                     /**< PSRAM: the image's first APPMGR_GATE_HEAD_LEN
                                                *   bytes, held while judged; NULL otherwise.   */
    uint32_t    gate_fill;                     /**< Bytes held in gate_head.                    */
    bool        gate_check;                    /**< This session's image is judged.             */
    bool        gate_judged;                   /**< This session's image has been judged.       */
    bool        gate_misnamed;                 /**< The image's project is not files_project,
                                                *   or it ends before its descriptor.           */
    bool        gate_cut;                      /**< With gate_misnamed: the image ends before
                                                *   its descriptor.                             */
    bool        name_pass;                     /**< AppMgr_adopting reads the mailbox through
                                                *   the gate alone, before the plan.            */
    bool        name_read;                     /**< The mailbox's image is the app its files are
                                                *   named for: the plan may commit.             */

    /* ---- The CRC of the victims before an eviction ----------------------
     * One round per install: the first plan that names victims abandons the
     * transfer, AppMgr_keeping takes the CRC of each one's extent a piece a
     * step, and the install starts again from the top with keep_round set,
     * so the second plan notes them and evicts. Victims are known by seq:
     * unique, and the directory cannot change between the two plans - this
     * AO is its only writer, and it is busy. The copies of the apps are not
     * made here: AppMgr_backing makes them ahead of the install, and
     * AppMgr_copying the one an install finds missing. */
    uint8_t     origin;                        /**< APPMGR_ORIGIN_*          */
    bool        busy_pending;                  /**< appmgr_place() stopped: an app this install
                                                *   evicts has no copy on the card yet, and is
                                                *   copied first (AppMgr_copying). */
    bool        keep_round;                    /**< The CRCs were taken; the
                                                *   install running now is the
                                                *   restart.                  */
    bool        keep_cancel;                   /**< The person went back: the round ends the install. */
    bool        keep_pending;                  /**< appmgr_place() deferred:
                                                *   the feed failure that
                                                *   follows is not a failure. */
    bool        keep_forced;                   /**< Adoption had dst forced.   */
    /* Answers still owed for requests to the card given up on. AO_Storage
     * answers in order and its path answers carry no path, so the next that
     * many answers of that kind are the abandoned requests', not the one in
     * hand. A late answer can outlive what it belonged to. A write's answer
     * carries its tag instead (struct appmgr_bk's wtag). */
    uint8_t     keep_stale_stat;               /**< STATs abandoned, owed.     */
    uint8_t     keep_stale_move;               /**< Replacements abandoned, owed. */
    uint8_t    *keep_orphan;                   /**< The buffer of the abandoned
                                                *   write, freed when its answer
                                                *   comes: one at a time.      */
    uint32_t    keep_count;                    /**< Victims in the round.      */
    uint32_t    keep_idx;                      /**< The victim in hand.        */
    uint32_t    keep_len;                      /**< Its extent's length.       */
    uint32_t    keep_off;                      /**< Its region offset.         */
    keep_crcs_t *keep_crcs;                    /**< PSRAM: the round's victims and their CRCs; NULL when no round. */
    bool        keep_hashing;                  /**< The victim in hand's CRC is being taken, in keep_crcs. */

    /* ---- Copies to the card ahead of an eviction (AppMgr_backing) ------
     * An idle AO copies its apps to the card one at a time, oldest first,
     * so an install finds the copy of what it evicts already made. Only the
     * one-shot is here, because the tick reads it: the rest is in PSRAM. */
    QTimeEvt    bk_tmo;                        /**< APP_BACKUP_TMO_SIG: the wait, the pace or the deadline of the step in hand. */
    bool        bk_live;                       /**< bk_tmo is armed and its expiry not yet seen. */
    uint8_t     bk_stale;                      /**< Expiries of bk_tmo still queued from an earlier arming. */
    struct appmgr_bk *bk;                      /**< PSRAM: the copies' state; NULL when there was no memory for it. */
    FlashReqEvt keep_req;                      /**< The request to restart.    */

    /* ---- A question about the next install (APP_EVICT_REQ_SIG) -----------
     * Asked and answered inside AppMgr_asking, without touching anything the
     * fields above hold: the victims are known by where they lie, and the
     * card is asked with the same STAT, so a late answer is owed through
     * keep_stale_stat like any other. */
    QActive    *ask_who;                       /**< Who asked; NULL between
                                                *   questions.                */
    uint32_t    ask_off[KODE_APP_EVICT_MAX];   /**< Where the victims to report
                                                *   lie, in the order they
                                                *   would go.                 */
    uint32_t    ask_count;                     /**< How many of them.          */
    uint32_t    ask_victims;                   /**< Every victim, reported or
                                                *   not: the end's count.     */
    uint32_t    ask_idx;                       /**< The victim in hand.        */
    bool        ask_stat;                      /**< A STAT is out, unanswered. */
    bool        ask_mute;                      /**< The card let a STAT go
                                                *   unanswered: the victims
                                                *   still to report are not
                                                *   asked about.              */
    char        ask_name[KDRV_SLOT_PROJECT_MAX]; /**< The victim in hand.      */
#if CONFIG_KODE_LOWPOWER
    uint8_t     lp_who;                        /**< The id lowpower_join_dark() gave. */
#endif

    /* ---- A question about where an app is (APP_FIND_REQ_SIG) --------------
     * Asked and answered inside AppMgr_finding, which only an app that is not
     * installed enters: the card is asked with the same STAT, so a late answer
     * is owed through keep_stale_stat like any other. */
    QActive    *find_who;                      /**< Who asked; NULL between
                                                *   questions.                */
    bool        find_stat;                     /**< A STAT is out, unanswered. */
    char        find_name[KDRV_SLOT_PROJECT_MAX]; /**< The app asked after.    */

    /* ---- Keep only one app (APP_KEEP_ONLY_REQ_SIG) -----------------------
     * The directory is committed in one step, each victim's image header is
     * erased in a step of its own, and the victims' folders are what is left
     * for the tidy step, which deletes them one at a time. */
    QActive    *keep_only_who;                 /**< Who asked; answered when the
                                                *   last folder is dealt with. */
    uint8_t     keep_only_erased;              /**< Apps removed from the
                                                *   directory.                 */
    uint8_t     keep_only_next;                /**< The next removed app whose
                                                *   header is still to erase.  */
    uint32_t    keep_only_off[KAPPS_MAX_ENTRIES]; /**< Where the removed apps lay. */
    char        keep_only_name[KDRV_SLOT_PROJECT_MAX]; /**< The app that stays. */

    /* ---- Tidying: the folders, between the commit and the end -----------
     * The image is in the directory, but the install has not ended: the
     * app's metadata folder has to match what the container carried, and the
     * folders of the apps it evicted without a copy on the card have to go,
     * or the launcher would show the new app with the old one's icon (or an
     * orphan with no binary). One request is out at a time, under `tidy`. */
    QTimeEvt      tidy;            /**< Deadline of the request in flight.     */
    bool          tidy_on;         /**< AppMgr_tidying owns this install now.   */
    bool          tidy_launch;     /**< Finished: go to AppMgr_launching.       */
    bool          tidy_own_asked;  /**< The installed app's own request is made. */
    uint8_t       tidy_after;      /**< TIDY_AFTER_*: how the install ends.     */
    uint8_t       tidy_step;       /**< TIDY_STEP_*: which request is out.      */
    kfw_appdata_t tidy_ad;         /**< What the container said about the folder. */
    char          tidy_name[KDRV_SLOT_PROJECT_MAX]; /**< The project; "" when unreadable. */
    /* Nothing is held across a wait: a put hands its buffer to AO_Storage,
     * which frees it on every path, and an answer is taken only when it names
     * the request in flight (tidy_step and tidy_who()). */
    bool          tidy_swallow;    /**< A deadline already queued is stale: swallow it. */
    bool          tidy_late;       /**< The last request went unanswered and the install ends in a
                                    *   boot: its answer gets APPMGR_TIDY_LATE_MS more. */
    uint8_t       tidy_tries;      /**< Busy refusals of the evicted app's delete in flight. */
    /* The evicted apps whose folders go, by project name: they are read off
     * the images before the install overwrites them. PSRAM, taken when the
     * first one is recorded (rule 8: KAPPS_MAX_ENTRIES names would be 2 KB of
     * internal RAM held for an event that rarely happens). */
    char        (*victims)[KDRV_SLOT_PROJECT_MAX];
    uint32_t      victim_count;    /**< Names recorded in victims[].            */
    uint32_t      victim_next;     /**< The next one to ask AO_Storage about.   */

    /* ---- What an install evicted, to give back if it fails ---------------
     * The plan takes its victims out of the directory before the first byte
     * arrives, but the region erases 64 KB as the data gets there: an install
     * that stops early has erased only what it reached. Each victim is noted
     * as the plan takes it, and a failed install puts back every one whose
     * extent was not reached (undo_restore()); a landed one discards them.
     * PSRAM, taken with the first victim (rule 8). */
    undo_table_t *undo;            /**< The evicted entries; NULL when none are held. */
    uint32_t      undo_count;      /**< Records noted in undo->rec[].            */
    bool          undo_stored;     /**< The table is in NVS, so a reset in the middle
                                    *   of the install gives the victims back. */

    /* ---- Recovering what a reset cut out of an install (AppMgr_recovering)
     * At start-up a table in NVS names apps a reset took out of the directory
     * and never gave back. Each is checked by the CRC of its extent, a step at a
     * time, and nothing is
     * answered until the last is settled; a listing asked meanwhile waits. */
    QTimeEvt      undo_tmo;        /**< Starts each step of the recovery (APP_UNDO_STEP_SIG). */
    uint32_t      rec_next;        /**< The next record to look at.             */
    uint32_t      rec_done;        /**< Bytes of that record's extent already folded into rec_crc. */
    uint32_t      rec_crc;         /**< The running CRC of that extent.         */
    bool          rec_adopt;       /**< The mailbox holds an image: adopt it once the recovery ends. */
    uint8_t       rec_list_n;      /**< Listings asked during the recovery.     */
    QActive      *rec_list_who[APPMGR_REC_LIST_MAX];  /**< Who asked.          */
    uint16_t      rec_list_skip[APPMGR_REC_LIST_MAX]; /**< From which entry.   */

    /* ---- A verdict still owed (FlashReqEvt.who) ----------------------------
     * An install off a medium is taken once the medium has opened its file, so
     * the asker is remembered from the request to that answer. NULL between
     * installs, and for a request that asked for none. */
    QActive      *req_who;

    /* ---- The erase in hand (APP_ERASE_REQ_SIG) ----------------------------
     * What its end says (AppEraseDoneEvt), kept from the idle step that took
     * the image to the answer of AO_Storage's wipe; the name is tidy_name. */
    bool          erase_image;     /**< An installed image was removed.         */
    bool          erase_extra;     /**< Its override or a mailbox image went.   */
    uint8_t       erase_status;    /**< kode_status_t the end carries.          */
    AppWipeMedium erase_fs;        /**< What went on the internal partition.    */
    AppWipeMedium erase_sd;        /**< What went on the card.                  */

    /* ---- An app's data folder fetched from a URL (APPDATA_GET_REQ_SIG) ---
     * One buffer for both files, app.json then icon.k64, which is what
     * appdata_put_request() takes: PSRAM, this AO's for the whole fetch, since
     * AO_Storage is handed a copy of it for each try.
     * The base URL is kept in PSRAM too, for the icon's open (rule 8: 200
     * bytes of internal RAM held for a fetch that rarely happens). */
    bool          get_install;     /**< An install follows: the card is its.    */
    QActive      *get_who;         /**< Who asked.                              */
    char          get_project[KODE_APP_PROJECT_MAX]; /**< Whose folder.         */
    char         *get_url;         /**< The base URL, KODE_APPDATA_URL_MAX of
                                    *   PSRAM; NULL outside a fetch.            */
    uint8_t      *get_buf;         /**< The two files; NULL outside a fetch.   */
    uint16_t      get_json_len;    /**< Bytes of app.json in it.                */
    uint16_t      get_icon_len;    /**< Bytes of icon.k64 after them.           */
    uint32_t      get_want;        /**< What the file in hand said it brings.   */
    uint32_t      get_fill;        /**< How much of it has arrived.             */
    uint8_t       get_step;        /**< GET_STEP_*: which part is out.          */
    uint8_t       get_tries;       /**< Times the put was asked again after a
                                    *   busy refusal.                          */
    bool          get_open;        /**< A transfer is open with AO_Net.         */

    /* ---- The card a fetch kept up for the install it announced -----------
     * Between `appdata_get` and the install the host sends next, the card
     * would close whole and open again at 0 %: the fetch's card stays at 0 %,
     * said again every second on `beat`, while AppMgr_idle waits. An
     * install from a medium or a URL that begins takes the card over
     * (hold_release()); anything else that idle turns to, a terminal install
     * included, or APPMGR_HOLD_BEATS beats with no install, ends it
     * (hold_end()). */
    uint8_t       hold_left;       /**< Beats the held card still waits; 0 when
                                    *   no card is held.                       */
} AppMgr;

/**
 * @brief The copies' state, in PSRAM: only this AO's own steps read it.
 *
 * A late answer of a request given up on is counted in the AO's keep_stale_*
 * fields: AO_Storage's answers carry no path.
 */
struct appmgr_bk {
    appmgr_backup_t table;                 /**< What is known of each app's copy. */
    bool        on;                        /**< The AO is in AppMgr_backing. */
    bool        nocard;                    /**< No card answers: nothing is tried until one mounts. */
    bool        away;                      /**< The card is at rest for an app, still in: only an
                                            *   install that waits for a copy wakes it. */
    bool        rest;                      /**< The board rests: no copy is begun outside a dark wake. */
    bool        lp_dark;                   /**< A dark wake is on and this AO has not said it is done. */
    bool        dark_off;                  /**< A dark wake's end cut a copy: no other is asked for until AWAKE. */
    bool        full_told;                 /**< The card mounted was said to be full. */
    bool        front_on;                  /**< An install waits for the copy of the app @c front: it is seen to next. */
    bool        adopt_owed;                /**< The mailbox waits for that app's copy: adopted again once it is seen to. */
    bool        held;                      /**< The AO is in AppMgr_copying: a request waits for that app's copy. */
    bool        held_said;                 /**< A stream held back said its 0 %: an end before its ready ends that card. */
    uint8_t     busy_tries;                /**< Steps of that copy the card refused as busy. */
    AppRecvReqEvt recv;                    /**< The stream held back, asked for again once the app is seen to. */
    uint32_t    front;                     /**< That app, by install number.  */
    uint8_t     step;                      /**< backup_step_t: what the app in hand waits for. */
    uint32_t    seq;                       /**< The app in hand, by install number. */
    uint32_t    off;                       /**< Its region offset.            */
    uint32_t    len;                       /**< Its image's length.           */
    uint32_t    fill;                      /**< Bytes of it read so far.      */
    uint32_t    owed_ticks;                /**< How long its write has waited for an abandoned one's answer. */
    uint32_t    wtag;                      /**< The tag of the last write asked for; never KODE_STORAGE_TAG_NONE once one was. */
    uint32_t    slot_seq;                  /**< The app the install's plan takes a slot from, or APPMGR_NO_SEQ. */
    uint8_t    *buf;                       /**< PSRAM: its image, for the write. */
    uint8_t     build[KAPP_BUILD_LEN];     /**< Its build id.                 */
    char        name[KDRV_SLOT_PROJECT_MAX]; /**< Its project name.           */
    char        path[KODE_APP_FILE_MAX];   /**< Its copy's path on the card.  */
    uint32_t    card_len;                  /**< The length of the file found at that path. */
    appmgr_written_t written;              /**< The copies this board put on a card: the only files it writes over. */
};

static AppMgr l_appMgr;
QActive * const AO_AppMgr = &l_appMgr.super;

static QState AppMgr_initial(AppMgr * const me, void const * const par);
static QState AppMgr_idle(AppMgr * const me, QEvt const * const e);
static unsigned progress_pct(const AppMgr * const me);
static QState AppMgr_opening(AppMgr * const me, QEvt const * const e);
static QState AppMgr_flashing(AppMgr * const me, QEvt const * const e);
static QState AppMgr_adopting(AppMgr * const me, QEvt const * const e);
static QState AppMgr_keeping(AppMgr * const me, QEvt const * const e);
static QState AppMgr_verifying(AppMgr * const me, QEvt const * const e);
static QState AppMgr_planning(AppMgr * const me, QEvt const * const e);
static QState AppMgr_putting(AppMgr * const me, QEvt const * const e);
static QState AppMgr_busy(AppMgr * const me, QEvt const * const e);
static QState AppMgr_asking(AppMgr * const me, QEvt const * const e);
static QState AppMgr_finding(AppMgr * const me, QEvt const * const e);
static QState AppMgr_scrubbing(AppMgr * const me, QEvt const * const e);
static QState AppMgr_tidying(AppMgr * const me, QEvt const * const e);
static QState AppMgr_recovering(AppMgr * const me, QEvt const * const e);
#if CONFIG_KODEOS_NET
static QState AppMgr_fetching(AppMgr * const me, QEvt const * const e);
#endif

/* The four transfer wrappers are used by flash_cleanup(), which is declared
 * ahead of them because it is what every failure path calls. */
static void          medium_read(AppMgr * const me);
static void          medium_close(AppMgr * const me);
static void          project_note(AppMgr * const me, const char *name);
static QState        get_begin(AppMgr * const me, AppDataGetReqEvt const * const req);
static const uint8_t *medium_buf(AppMgr * const me, uint8_t idx);
static void          medium_return(AppMgr * const me, uint8_t idx);
static kode_status_t xfer_begin(AppMgr * const me, uint8_t want, uint32_t src_len);
static kode_status_t xfer_feed(AppMgr * const me, const void *d, size_t len);
static kode_status_t xfer_end(AppMgr * const me);
static void          xfer_abort(AppMgr * const me);
static void          keep_pause(AppMgr * const me);
static void          keep_clear(AppMgr * const me);
static QState        files_ask(AppMgr * const me, bool live);
static QState        files_resume(AppMgr * const me);
static kode_status_t verify_begin(AppMgr * const me, uint32_t file_len);
static bool          files_owed_answer(AppMgr * const me,
                                       AppFilesPlanRspEvt const * const rsp);
static bool          files_put_first(AppMgr * const me, uint8_t after);
static bool          put_owed_answer(AppMgr * const me, AppFilesPutRspEvt const * const rsp);
static void          flash_commit(AppMgr * const me);
static void          adopt_commit(AppMgr * const me);
static const kapps_entry_t *keep_entry(uint32_t seq);
static bool          keep_owed_answer(AppMgr * const me, QEvt const * const e);
static QState        evict_ask(AppMgr * const me, QEvt const * const e);
static QState        find_ask(AppMgr * const me, QEvt const * const e);
static QState        keep_only_ask(AppMgr * const me, QEvt const * const e);
static void          backup_init(AppMgr * const me);
static uint64_t      backup_copied(const AppMgr * const me, const kapps_dir_t *d);
static void          backup_numbered(AppMgr * const me, uint32_t seq);
static bool          backup_blocks(AppMgr * const me, const kapps_dir_t *d,
                                   const kapps_plan_t *plan);
static void          adopt_wait(AppMgr * const me);
#if CONFIG_KODE_LOWPOWER
static void          backup_round(AppMgr * const me, const LowPowerRoundEvt * const r);
static void          backup_lp_state(AppMgr * const me, const LowPowerStateEvt * const s);
static void          backup_lp_busy(AppMgr * const me, const LowPowerStateEvt * const s);
#endif
static void          backup_schedule(AppMgr * const me);
static void          backup_stop(AppMgr * const me);
static bool          backup_tick(AppMgr * const me);
static bool          backup_wanted(const AppMgr * const me);
static void          backup_card(AppMgr * const me, const StorageCardEvt * const c);
static QState AppMgr_backing(AppMgr * const me, QEvt const * const e);
static QState AppMgr_copying(AppMgr * const me, QEvt const * const e);
static QState        copy_hold_stream(AppMgr * const me, const AppRecvReqEvt * const req);
static void          copy_card_end(AppMgr * const me);
static QState AppMgr_receiving(AppMgr * const me, QEvt const * const e);
static QState AppMgr_launching(AppMgr * const me, QEvt const * const e);

/* ---- Request helpers (what the console and the GUI call) ----------------- */

bool appmgr_recv_request(uint8_t dst, uint32_t size, uint32_t crc32,
                         bool launch, uint8_t src, const char *name)
{
    AppRecvReqEvt *e = Q_NEW_X(AppRecvReqEvt, 0U, APP_RECV_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; install request dropped");
        return false;
    }
    e->dst    = dst;
    e->size   = size;
    e->crc32  = crc32;
    e->launch = launch;
    e->src    = src;
    e->name[0] = '\0';
    if ( NULL != name )
    {
        (void)snprintf(e->name, sizeof(e->name), "%s", name);
    }
    QACTIVE_POST(AO_AppMgr, &e->super, NULL);
    return true;
}

void appmgr_flash_request(const char *file, bool launch)
{
    appmgr_image_request((uint8_t)KFW_SRC_FS, file,
                         (uint8_t)KFW_TARGET_APP, launch);
}

void appmgr_cancel_request(void)
{
    static const QEvt cancel = QEVT_INITIALIZER(APP_CANCEL_REQ_SIG);

    QACTIVE_POST(AO_AppMgr, &cancel, NULL);
}

bool appmgr_run_ask(const char *name, QActive *who)
{
    AppFlashEvt *e = Q_NEW_X(AppFlashEvt, 0U, APP_RUN_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; run request dropped");
        return false;
    }
    (void)snprintf(e->file, sizeof(e->file), "%s", name);
    e->launch = false;
    e->who    = who;
    QACTIVE_POST(AO_AppMgr, &e->super, NULL);
    return true;
}

void appmgr_run_request(const char *name)
{
    (void)appmgr_run_ask(name, NULL);
}

void appmgr_erase_request(const char *name)
{
    AppFlashEvt *e = Q_NEW_X(AppFlashEvt, 0U, APP_ERASE_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; erase request dropped");
        return;
    }
    (void)snprintf(e->file, sizeof(e->file), "%s", name);
    e->launch = false;
    e->who    = NULL;
    QACTIVE_POST(AO_AppMgr, &e->super, NULL);
}

bool appmgr_find_request(const char *project, QActive *who)
{
    if ( (NULL == project) || (NULL == who) )
    {
        return false;
    }
    AppFindReqEvt *e = Q_NEW_X(AppFindReqEvt, 0U, APP_FIND_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_W(TAG, "out of events; find request dropped");
        return false;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->who = who;
    if ( !QACTIVE_POST_X(AO_AppMgr, &e->super, 0U, NULL) )
    {
        KLOG_W(TAG, "AO_AppMgr's queue is full; find request dropped");
        return false;
    }
    return true;
}

bool appmgr_keep_only_request(const char *project, QActive *who)
{
    if ( (NULL == project) || (NULL == who) )
    {
        return false;
    }
    AppKeepOnlyReqEvt *e = Q_NEW_X(AppKeepOnlyReqEvt, 0U, APP_KEEP_ONLY_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_W(TAG, "out of events; keep-only request dropped");
        return false;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->who = who;
    if ( !QACTIVE_POST_X(AO_AppMgr, &e->super, 0U, NULL) )
    {
        KLOG_W(TAG, "AO_AppMgr's queue is full; keep-only request dropped");
        return false;
    }
    return true;
}

kode_status_t appmgr_appdata_get_request(const char *project, const char *url,
                                         bool install, QActive *who)
{
    if ( (NULL == project) || (NULL == url) || (NULL == who)
        || (strlen(url) >= (size_t)KODE_APPDATA_URL_MAX) )
    {
        return KODE_ERROR;
    }
    AppDataGetReqEvt *e = Q_NEW_X(AppDataGetReqEvt, 0U, APPDATA_GET_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_W(TAG, "out of events; the fetch of a data folder is dropped");
        return KODE_NO_RESOURCES;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    (void)snprintf(e->url, sizeof(e->url), "%s", url);
    e->who     = who;
    e->install = install;
    if ( !QACTIVE_POST_X(AO_AppMgr, &e->super, 0U, NULL) )
    {
        KLOG_W(TAG, "AO_AppMgr's queue is full; the fetch of a data folder "
                    "is dropped");
        return KODE_NO_RESOURCES;
    }
    return KODE_OK;
}

void appmgr_cat_request(const char *project, const char *cats, bool clear)
{
    AppCatReqEvt *e = Q_NEW_X(AppCatReqEvt, 0U, APP_CAT_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; category request dropped");
        return;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    (void)snprintf(e->cats, sizeof(e->cats), "%s", clear ? "" : cats);
    e->clear = clear;
    QACTIVE_POST(AO_AppMgr, &e->super, NULL);
}

/**
 * @brief Refuse an app_cat write while AO_AppMgr is busy with a transfer.
 *
 * The console waits on app_cat (KCLI_APP_CAT), so the refusal is answered
 * rather than dropped. Callers log their own busy line first.
 */
static void app_cat_deny(AppMgr * const me)
{
    AppCatRspEvt *rsp = Q_NEW_X(AppCatRspEvt, 0U, APP_CAT_RSP_SIG);
    if ( NULL != rsp )
    {
        rsp->status = (uint8_t)KODE_DENIED;
        QACTIVE_PUBLISH(&rsp->super, &me->super);
    }
}

/**
 * @brief Build the request for one transfer: where the bytes come from, where
 *        they go.
 *
 * @param src_kind kfw_src_t as a plain integer.
 * @param src      File name for fs/sd, URL for http; NULL for none.
 * @param dst_kind kfw_target_t as a plain integer.
 * @param launch   Boot the image once it is written and verified.
 * @param who      Where AO_AppMgr's verdict is posted, or NULL for none.
 * @return The event, or NULL when the pool is dry.
 */
static FlashReqEvt *flash_req_new(uint8_t src_kind, const char *src,
                                  uint8_t dst_kind, bool launch, QActive *who)
{
    FlashReqEvt *e = Q_NEW_X(FlashReqEvt, 0U, FLASH_REQ_SIG);

    if ( NULL != e )
    {
        e->src_kind = src_kind;
        e->dst_kind = dst_kind;
        e->launch   = launch;
        e->who      = who;
        e->asker_src = KODE_LOG_SRC_NONE;
        e->src[0]   = '\0';
        if ( NULL != src )
        {
            (void)snprintf(e->src, sizeof(e->src), "%s", src);
        }
    }
    return e;
}

/**
 * @brief One transfer: where the bytes come from, where they go.
 *
 * The only way to ask AO_AppMgr to write an image. appmgr_flash_request() is
 * the shorthand for "this file, as an app, and boot it".
 */
QEvt const *appmgr_image_evt(uint8_t src_kind, const char *src,
                             uint8_t dst_kind, bool launch)
{
    FlashReqEvt * const e   = flash_req_new(src_kind, src, dst_kind, launch, NULL);
    QEvt const         *evt = NULL;

    if ( NULL != e )
    {
        evt = &e->super;
    }
    return evt;
}

bool appmgr_image_ask(uint8_t src_kind, const char *src, uint8_t dst_kind,
                      bool launch, QActive *who)
{
    return appmgr_image_ask_from(src_kind, src, dst_kind, launch, who,
                                 KODE_LOG_SRC_NONE);
}

bool appmgr_image_ask_from(uint8_t src_kind, const char *src, uint8_t dst_kind,
                           bool launch, QActive *who, uint8_t asker)
{
    FlashReqEvt * const e = flash_req_new(src_kind, src, dst_kind, launch, who);

    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; flash request dropped");
        return false;
    }
    e->asker_src = asker;
    QACTIVE_POST(AO_AppMgr, &e->super, NULL);
    return true;
}

void appmgr_image_request(uint8_t src_kind, const char *src,
                          uint8_t dst_kind, bool launch)
{
    (void)appmgr_image_ask(src_kind, src, dst_kind, launch, NULL);
}

bool appmgr_install_info_ask(QActive *who, uint8_t asker)
{
    InstallInfoReqEvt * const e = Q_NEW_X(InstallInfoReqEvt, 0U,
                                          INSTALL_INFO_REQ_SIG);

    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; install_info dropped");
        return false;
    }
    e->who = who;
    e->src = asker;
    if ( !QACTIVE_POST_X(AO_AppMgr, &e->super, KQP_APPMGR_CMD_MARGIN, NULL) )
    {
        KLOG_W(TAG, "AO_AppMgr's queue is full; install_info dropped");
        return false;
    }
    return true;
}

/* A reader that keeps KODE_APP_LIST_MAX rows of the installed list holds
 * every app the region can: nothing installed is ever out of its reach. */
_Static_assert(KODE_APP_LIST_MAX >= KAPPS_MAX_ENTRIES,
               "a list reader must hold the whole apps region");

void appmgr_list_request(QActive *who)
{
    appmgr_list_page(0U, who);
}

void appmgr_list_page(uint16_t skip, QActive *who)
{
    AppListReqEvt * const e = Q_NEW_X(AppListReqEvt, 0U, APP_LIST_REQ_SIG);

    if ( NULL == e )
    {
        /* An empty pool: the asker's own round window closes the question. */
        return;
    }
    e->skip = skip;
    e->who  = who;
    QACTIVE_POST(AO_AppMgr, &e->super, NULL);
}

bool appmgr_evict_query(uint32_t size, const char *project, QActive *who)
{
    if ( NULL == who )
    {
        return false;
    }
    AppEvictReqEvt *e = Q_NEW_X(AppEvictReqEvt, 0U, APP_EVICT_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_W(TAG, "out of events; eviction question dropped");
        return false;
    }
    e->size = size;
    e->who  = who;
    e->project[0] = '\0';
    if ( NULL != project )
    {
        /* A name longer than the array is cut by the bound, and stays ended. */
        (void)snprintf(e->project, sizeof(e->project), "%s", project);
    }
    if ( !QACTIVE_POST_X(AO_AppMgr, &e->super, KQP_APPMGR_ASK_MARGIN, NULL) )
    {
        KLOG_W(TAG, "AO_AppMgr's queue is full; eviction question dropped");
        return false;
    }
    return true;
}

/**
 * @brief Post the end of a page of the installed apps to its asker.
 *
 * Two static events, for the reason storage_ao.c's list_end() gives: the end
 * of a page is what its asker is waiting on.
 *
 * @param who  The asker.
 * @param more Another page follows this one.
 */
static void app_list_end(QActive *who, bool more)
{
    static const ListEndEvt end_more = {
        .super = QEVT_INITIALIZER(APP_LIST_END_SIG), .more = true };
    static const ListEndEvt end_last = {
        .super = QEVT_INITIALIZER(APP_LIST_END_SIG), .more = false };

    if ( more )
    {
        QACTIVE_POST(who, &end_more.super, AO_AppMgr);
    }
    else
    {
        QACTIVE_POST(who, &end_last.super, AO_AppMgr);
    }
}


/* ---- Keeping the victims of an eviction -----------------------------------
 * What the round records and how a plan's victims are told apart; the copies
 * themselves are AppMgr_keeping's.
 */

/** @brief Forget the evicted apps whose folders were still to go. */
static void victims_clear(AppMgr * const me)
{
    if ( NULL != me->victims )
    {
        khal_free(me->victims);
        me->victims = NULL;
    }
    me->victim_count = 0U;
    me->victim_next  = 0U;
}

/**
 * @brief Forget the apps the install evicted: it landed, or they were given back.
 *
 * The table in NVS goes with it, after whatever made it unnecessary.
 */
static void undo_clear(AppMgr * const me)
{
    if ( me->undo_stored )
    {
        me->undo_stored = false;
        if ( khal_nvs_erase(APPMGR_UNDO_NS, APPMGR_UNDO_KEY) != KODE_OK )
        {
            KLOG_W(TAG, "cannot erase the record of the apps an install evicted");
        }
    }
    if ( NULL != me->undo )
    {
        khal_free(me->undo);
        me->undo = NULL;
    }
    me->undo_count = 0U;
}

/** @brief Let go of the image held in PSRAM, and of every piece lent from it. */
static void stage_free(AppMgr * const me)
{
    if ( NULL != me->stage )
    {
        khal_free(me->stage);
        me->stage = NULL;
    }
    me->stage_cap   = 0U;
    me->stage_len   = 0U;
    me->stage_said  = 0U;
    me->stage_at    = 0U;
    me->stage_lent  = 0U;
    me->stage_asked = 0U;
    me->from_stage  = false;
    me->staging     = false;
    me->recv_owed   = false;
}

/** @brief Forget the round: the install it belonged to has ended. */
static void keep_clear(AppMgr * const me)
{
    if ( NULL != me->keep_crcs )
    {
        khal_free(me->keep_crcs);
        me->keep_crcs = NULL;
    }
    stage_free(me);         /* the image held for the install goes with it */
    victims_clear(me);      /* an install that ends owes no folder to anyone */
    undo_clear(me);         /* nor is anything left to give back */
    me->keep_round   = false;
    me->keep_pending = false;
    me->busy_pending = false;
    me->keep_forced  = false;
    me->verify_pending = false;
    me->verify_done    = false;
    me->verify_restart = false;
    me->keep_hashing = false;
    me->keep_count   = 0U;
    me->keep_idx     = 0U;
    me->files_pending    = false;   /* the next install asks for itself */
    me->files_asked      = false;
    me->files_out        = false;
    me->files_medium     = APPDATA_MEDIUM_NONE;
    me->files_tries      = 0U;
    me->files_len        = 0U;
    me->files_count      = 0U;
    me->files_dest       = KFW_FL_DEST_AUTO;
    me->files_project[0] = '\0';
    me->put_on           = false;   /* put_stale outlives the install */
    me->put_out          = false;
    me->name_pass        = false;
    me->name_read        = false;
}

/** @return The victim's index in the round, or -1. */
static int keep_find(const AppMgr * const me, uint32_t seq)
{
    if ( NULL != me->keep_crcs )
    {
        for ( uint32_t i = 0U; i < me->keep_count; ++i )
        {
            if ( me->keep_crcs->seq[i] == seq )
            {
                return (int)i;
            }
        }
    }
    return -1;
}

/**
 * @brief The directory index of the plan's @p n-th victim: evict[] in order,
 *        then the slot victim. KAPPS_NO_VICTIM past the end.
 */
static uint8_t plan_victim(const kapps_plan_t *plan, uint32_t n)
{
    if ( n < plan->evict_count )
    {
        return plan->evict[n];
    }
    if ( n == plan->evict_count )
    {
        return plan->slot_victim;
    }
    return KAPPS_NO_VICTIM;
}

/**
 * @brief The name an app goes by when its image cannot be read: where it is.
 * @param out    Receives the name.
 * @param cap    Its size in bytes.
 * @param offset The extent's region-relative offset.
 */
static void unnamed_label(char *out, size_t cap, uint32_t offset)
{
    (void)snprintf(out, cap, "@0x%06lx", (unsigned long)offset);
}

/**
 * @brief Post one page of the installed apps to the asker that named itself.
 *
 * Served in AppMgr_idle and in AppMgr_tidying alike: the directory is
 * committed before a tidy starts, so it already says what the listing must.
 *
 * @param req The request: who asks, and how many entries to skip.
 */
static void app_list_page(AppListReqEvt const * const req)
{
    kapps_dir_t const *d = kdrv_apps_dir();
    if ( NULL == req->who )
    {
        KLOG_W(TAG, "a page of the app listing named nobody to send it to");
        return;
    }
    /* One page, posted to the asker alone: a page bigger than its queue would
     * meet QP's guaranteed delivery and reset the board. KODE_STORAGE_LIST_MAX
     * is sized against that queue. */
    uint32_t end = (uint32_t)req->skip + KODE_STORAGE_LIST_MAX;
    if ( end > d->count )
    {
        end = d->count;
    }
    uint32_t i = (uint32_t)req->skip;
    for ( ; i < end; ++i )
    {
        AppEntryEvt *ev = Q_NEW_X(AppEntryEvt, 0U, APP_ENTRY_SIG);
        if ( NULL == ev ) { KLOG_W(TAG, "listing cut short"); break; }
        kdrv_slot_desc_t desc;
        kapp_desc_t      man;
        if ( kdrv_apps_desc(&d->e[i], &desc, &man) == KODE_OK )
        {
            (void)snprintf(ev->name, sizeof(ev->name), "%s", desc.project);
            /* desc.version is 32 bytes, ev->version only 16: an
             * explicit precision (rather than plain "%s") tells the
             * compiler this truncation is bounded and intentional. */
            (void)snprintf(ev->version, sizeof(ev->version), "%.15s", desc.version);
            /* man is zeroed by kdrv_apps_desc when the image carries
             * no manifest, so this copies empty strings and the
             * reader decides what an empty category means. This AO
             * does not: it publishes the directory as it stands and
             * groups nothing. */
            (void)snprintf(ev->display, sizeof(ev->display), "%s", man.name);
            (void)snprintf(ev->category, sizeof(ev->category), "%s", man.category);
            (void)snprintf(ev->build_date, sizeof(ev->build_date), "%s",
                           desc.date);
            (void)snprintf(ev->build_time, sizeof(ev->build_time), "%s",
                           desc.time);
        }
        else
        {
            unnamed_label(ev->name, sizeof(ev->name), d->e[i].offset);
            ev->version[0] = '\0';
            ev->display[0] = '\0';
            ev->category[0] = '\0';
            ev->build_date[0] = '\0';
            ev->build_time[0] = '\0';
        }
        ev->size   = d->e[i].size;
        ev->seq    = d->e[i].seq;
        ev->offset = d->e[i].offset;
        ev->pos    = (uint16_t)i;
        QACTIVE_POST(req->who, &ev->super, AO_AppMgr);
    }
    if ( i < d->count )
    {
        KLOG_D(TAG, "page from %u: %u entries, more",
               (unsigned)req->skip, (unsigned)(i - req->skip));
    }
    app_list_end(req->who, i < d->count);
}

/**
 * @brief Decide whether the source must be read through before this plan is acted on.
 *
 * Only an install that evicts needs it. A file is read again where it lies, a
 * URL and a terminal's wire into the copy held in PSRAM; the mailbox is
 * verified in place.
 *
 * @param me   The AO.
 * @param plan The plan the decoder's header made.
 * @return true to defer the install.
 */
static bool verify_defer(const AppMgr * const me, const kapps_plan_t *plan)
{
    bool const mailbox = ((uint8_t)APPMGR_ORIGIN_MAILBOX == me->origin);

    return (!mailbox) && !me->verify_done && !me->bypass && (0U < plan->evict_count);
}

/**
 * @brief Decide whether the CRC of this plan's victims is taken before it is acted on.
 *
 * Records every victim not yet in the round, the app the install replaces
 * included. Answers true when there is at least one and the install can
 * restart; the caller then abandons the transfer before anything is
 * committed. A terminal install cannot pause, and a dry PSRAM costs the
 * pieces, never the install: undo_note() reads those victims in one step.
 *
 * @return true to defer the install.
 */
static bool keep_defer(AppMgr * const me, const kapps_dir_t *d,
                       const kapps_plan_t *plan)
{
    uint32_t fresh = 0U;

    if ( me->keep_round || ((uint8_t)APPMGR_ORIGIN_CONSOLE == me->origin) )
    {
        return false;    /* one round per install; the console cannot pause */
    }
    if ( NULL == me->keep_crcs )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a table from a void * allocator */
        me->keep_crcs = (keep_crcs_t *)khal_realloc_psram(NULL, sizeof(*me->keep_crcs));
        if ( NULL != me->keep_crcs )
        {
            (void)memset(me->keep_crcs, 0, sizeof(*me->keep_crcs));
        }
    }
    if ( NULL != me->keep_crcs )
    {
        for ( uint32_t n = 0U; n <= plan->evict_count; ++n )
        {
            uint8_t const idx = plan_victim(plan, n);

            if ( (KAPPS_NO_VICTIM != idx) && (keep_find(me, d->e[idx].seq) < 0)
                && (KAPPS_MAX_ENTRIES > me->keep_count) )
            {
                me->keep_crcs->seq[me->keep_count] = d->e[idx].seq;
                ++me->keep_count;
                ++fresh;
            }
        }
    }
    return 0U < fresh;
}

/**
 * @brief Decide whether AO_Storage is asked where the package's files go before
 *        this install goes on, and note the question.
 *
 * Only a package with a files block whose answer this install does not hold
 * yet is stopped.
 *
 * @param me        The AO.
 * @param name      The package's name: what the files folder is asked by.
 * @param files_len The block's total_len; 0 when the package brings none.
 * @param count     The block's count.
 * @param dest      Where the block asks its files to go.
 * @return true to defer the install.
 */
static bool files_defer(AppMgr * const me, const char *name, uint32_t files_len,
                        uint8_t count, kfw_fl_dest_t dest)
{
    if ( (0U == files_len) || me->files_asked )
    {
        return false;
    }
    me->files_len   = files_len;
    me->files_count = count;
    me->files_dest  = dest;
    me->files_project[0] = '\0';
    if ( NULL != name )
    {
        (void)snprintf(me->files_project, sizeof(me->files_project), "%s", name);
    }
    return true;
}

/**
 * @brief Say what the round about to start is for.
 * @param me     The AO, with the round's victims noted.
 * @param before What the round comes before, in the log's words.
 */
static void keep_say(const AppMgr * const me, const char *before)
{
    KLOG_I(TAG, "the CRC of %lu app(s) is taken before %s evicts them",
           (unsigned long)me->keep_count, before);
}

/**
 * @brief Remember an evicted app, by name, so the install's tidy step deletes
 *        its folder.
 *
 * Silent about a name already held. A dry PSRAM costs the folder, never the
 * install: the app's folder stays as an orphan the launcher ignores.
 *
 * @param me      The AO.
 * @param project The evicted app's project name.
 */
static void victim_add(AppMgr * const me, const char *project)
{
    for ( uint32_t i = 0U; i < me->victim_count; ++i )
    {
        if ( strcmp(me->victims[i], project) == 0 )
        {
            return;
        }
    }
    if ( NULL == me->victims )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a table from a void * allocator */
        me->victims = (char (*)[KDRV_SLOT_PROJECT_MAX])
            khal_realloc_psram(NULL, (size_t)KAPPS_MAX_ENTRIES
                                     * (size_t)KDRV_SLOT_PROJECT_MAX);
    }
    if ( (NULL == me->victims) || (KAPPS_MAX_ENTRIES <= me->victim_count) )
    {
        KLOG_W(TAG, "no room to note '%s'; its data folder stays", project);
        return;
    }
    (void)snprintf(me->victims[me->victim_count], KDRV_SLOT_PROJECT_MAX, "%s",
                   project);
    ++me->victim_count;
}

/**
 * @brief Say that one app is evicted, in the log and to every subscriber.
 *
 * Called before the entry is zeroed. A victim kept on the card keeps its data
 * folder; any other loses it in the install's tidy step.
 *
 * @param me  The AO, whose table says whether the card holds the victim's copy.
 * @param d   The working directory copy.
 * @param idx The victim's entry in @p d.
 */
static void evict_one(AppMgr * const me, const kapps_dir_t *d, uint8_t idx)
{
    bool const kept = ((backup_copied(me, d) >> idx) & 1U) != 0U;
    kdrv_slot_desc_t vd;
    AppEvictedEvt *ev = Q_NEW_X(AppEvictedEvt, 0U, APP_EVICTED_SIG);

    if ( kdrv_apps_desc(&d->e[idx], &vd, NULL) != KODE_OK )
    {
        unnamed_label(vd.project, sizeof(vd.project), d->e[idx].offset);
    }
    else if ( !kept )
    {
        victim_add(me, vd.project);
    }
    else
    {
        /* kept on the card: its folder stays with its copy */
    }
    if ( kept )
    {
        KLOG_N(TAG, "evicting '%s' to make room; its copy is on the card",
               vd.project);
    }
    else
    {
        KLOG_W(TAG, "evicting '%s' to make room; no copy kept", vd.project);
    }
    if ( NULL == ev )
    {
        KLOG_W(TAG, "out of events; the eviction of '%s' goes unpublished",
               vd.project);
        return;
    }
    (void)snprintf(ev->name, sizeof(ev->name), "%s", vd.project);
    ev->kept = kept;
    QACTIVE_PUBLISH(&ev->super, &me->super);
}

/* ---- Directory helpers ----------------------------------------------------
 * Shared by the write path (install is upsert-by-name) and by run/erase
 * (both look an app up by the name it prints, not by directory index - the
 * index moves under appdir_compact).
 */

/** Drop the entries whose flags were zeroed (the evicted ones). */
static void appdir_compact(kapps_dir_t *d)
{
    uint32_t w = 0U;
    for ( uint32_t r = 0U; r < d->count; ++r )
    {
        if ( 0U != d->e[r].flags )
        {
            d->e[w++] = d->e[r];
        }
    }
    d->count = w;
}

/**
 * @brief Take a plan's victims out of the working directory copy.
 *
 * Every victim is said (evict_one()) before its entry is zeroed, except the
 * app the install replaces, whose new version is the install itself; then the
 * copy is compacted. Nothing is committed here: the caller persists the copy
 * before any flash the victims held is erased.
 *
 * @param me   The AO.
 * @param d    The working directory copy the plan was made on.
 * @param plan The plan.
 */
static void plan_evict(AppMgr * const me, kapps_dir_t *d,
                       const kapps_plan_t *plan)
{
    for ( uint32_t i = 0U; i < plan->evict_count; ++i )
    {
        uint8_t const idx = plan->evict[i];
        if ( plan->replaced == idx )
        {
            KLOG_I(TAG, "the old copy of the app being replaced makes room "
                        "for its new version");
        }
        else
        {
            evict_one(me, d, idx);
        }
        d->e[idx].flags = 0U;                     /* dead entry */
    }
    appdir_compact(d);
}

/**
 * @brief Note an app the plan is about to take out of the directory.
 *
 * Its entry and its name, read before the write that follows, which may erase
 * the header the name is in. A dry PSRAM costs the way back, never the
 * install: the app is lost with the failure, as it was before apps were
 * noted.
 *
 * @param me  The AO.
 * @param d   The working directory copy the plan was made on, not yet edited.
 * @param idx The victim's entry in @p d.
 */
static void undo_note(AppMgr * const me, const kapps_dir_t *d, uint8_t idx)
{
    kdrv_slot_desc_t vd;

    if ( NULL == me->undo )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a table from a void * allocator */
        me->undo = (undo_table_t *)khal_realloc_psram(NULL, sizeof(undo_table_t));
        me->undo_count = 0U;
    }
    if ( (NULL == me->undo) || (KAPPS_MAX_ENTRIES <= me->undo_count) )
    {
        KLOG_W(TAG, "no room to remember an app this install evicts; a failure "
                    "of the install costs it");
        return;
    }
    appmgr_undo_rec_t * const r = &me->undo->rec[me->undo_count];

    (void)memset(r, 0, sizeof(*r));
    r->offset = d->e[idx].offset;
    r->size   = d->e[idx].size;
    r->seq    = d->e[idx].seq;
    r->flags  = d->e[idx].flags;
    if ( kdrv_apps_desc(&d->e[idx], &vd, NULL) == KODE_OK )
    {
        (void)snprintf(r->project, sizeof(r->project), "%s", vd.project);
    }
    else
    {
        unnamed_label(r->project, sizeof(r->project), d->e[idx].offset);
    }
    /* The digest the next boot checks the image against: of the bytes as they
     * lie now, before the install's first erase can reach them. The keep round
     * took it in pieces, the app replaced included; a victim it did not reach
     * (the terminal's, which cannot pause) is read here in one step, a few tens
     * of ms per MB. */
    uint32_t  crc = KHAL_CRC32_INIT;
    int const k   = keep_find(me, d->e[idx].seq);

    if ( (0 <= k) && (NULL != me->keep_crcs) && me->keep_crcs->ok[k] )
    {
        crc = me->keep_crcs->crc[k];
    }
    else if ( kdrv_apps_extent_crc(d->e[idx].offset, d->e[idx].size, &crc) != KODE_OK )
    {
        KLOG_W(TAG, "cannot read '%s' to record it; a reset in the middle of "
                    "the install costs it", r->project);
        crc = 0U;
    }
    else
    {
        /* read in one step: nothing took it before */
    }
    r->crc = crc;
    me->undo->fate[me->undo_count] = (uint8_t)UNDO_STAYS;
    ++me->undo_count;
}

/**
 * @brief The directory entry a record holds.
 *
 * @param r The record.
 * @return The entry as it stood.
 */
static kapps_entry_t undo_entry(const appmgr_undo_rec_t *r)
{
    kapps_entry_t const e = {
        .offset = r->offset, .size = r->size, .seq = r->seq, .flags = r->flags,
    };

    return e;
}

/**
 * @brief Write the table of the victims noted so far into NVS.
 *
 * Before the eviction is committed, so a reset between the two loses nothing:
 * the table is the only place the victims' entries are kept. One blob, so a
 * power cut leaves the old table or the new. A write that fails costs the way
 * back from a reset, never the install.
 *
 * @param me The AO, with its victims noted.
 */
static void undo_store(AppMgr * const me)
{
    if ( (NULL == me->undo) || (0U == me->undo_count) )
    {
        return;
    }
    me->undo->hdr.version     = (uint8_t)APPMGR_UNDO_VERSION;
    me->undo->hdr.count       = (uint8_t)me->undo_count;
    me->undo->hdr.reserved[0] = 0U;
    me->undo->hdr.reserved[1] = 0U;
    size_t const len = sizeof(me->undo->hdr)
                     + ((size_t)me->undo_count * sizeof(appmgr_undo_rec_t));
    if ( khal_nvs_set_blob(APPMGR_UNDO_NS, APPMGR_UNDO_KEY, me->undo, len) == KODE_OK )
    {
        me->undo_stored = true;
    }
    else
    {
        KLOG_W(TAG, "cannot record the apps this install evicts; a reset in the "
                    "middle of it costs them");
    }
}

/**
 * @brief Take a plan's victims out of the working copy and commit it.
 *
 * Each victim is noted first (undo_note()), so a failed install can give back
 * the ones its write never reaches. Nothing is committed when the plan names
 * none.
 *
 * @param me   The AO.
 * @param d    The working directory copy the plan was made on.
 * @param plan The plan.
 * @return true when the directory is as the plan wants it; false when the
 *         commit failed, with nothing evicted.
 */
static bool plan_commit(AppMgr * const me, kapps_dir_t *d,
                        const kapps_plan_t *plan)
{
    if ( NULL != me->bk )
    {
        /* Judged with the plan (backup_blocks()): appdir_make_room() takes it. */
        me->bk->slot_seq = APPMGR_NO_SEQ;
        if ( KAPPS_NO_VICTIM != plan->slot_victim )
        {
            me->bk->slot_seq = d->e[plan->slot_victim].seq;
        }
    }
    for ( uint32_t i = 0U; i < plan->evict_count; ++i )
    {
        undo_note(me, d, plan->evict[i]);
    }
    if ( 0U < plan->evict_count )
    {
        undo_store(me);
    }
    plan_evict(me, d, plan);
    return (0U == plan->evict_count) || (kdrv_apps_dir_commit(d) == KODE_OK);
}

/**
 * @brief Whether the directory holds an entry with install number @p seq.
 *
 * @param d   The directory.
 * @param seq The install number: unique to an entry.
 * @return true when one does.
 */
static bool appdir_has_seq(const kapps_dir_t *d, uint32_t seq)
{
    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( d->e[i].seq == seq )
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief Put an entry into the directory where its install number belongs.
 *
 * The directory is in install order; the caller has made sure it has room.
 *
 * @param d   The working directory copy.
 * @param ent The entry to add.
 */
static void appdir_insert(kapps_dir_t *d, const kapps_entry_t *ent)
{
    uint32_t at = d->count;

    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( d->e[i].seq > ent->seq )
        {
            at = i;
            break;
        }
    }
    for ( uint32_t j = d->count; j > at; --j )
    {
        d->e[j] = d->e[j - 1U];
    }
    d->e[at] = *ent;
    ++d->count;
}

/**
 * @brief An install failed: give back the apps its write did not reach.
 *
 * An app whose extent the write erased any part of is gone, and the log says
 * so; every other one has its entry put back in one directory commit, because
 * its flash is as it was. A victim whose eviction never reached the flash (the
 * commit failed) is still in the directory and is left alone. The data
 * folders of the apps given back are not this step's: nothing deletes a
 * folder for a failed install.
 *
 * @param me The AO.
 */
static void undo_restore(AppMgr * const me)
{
    if ( 0U == me->undo_count )
    {
        undo_clear(me);
        return;
    }

    kapps_dir_t dir = *kdrv_apps_dir();
    bool        changed = false;

    for ( uint32_t i = 0U; i < me->undo_count; ++i )
    {
        kapps_entry_t const ent = undo_entry(&me->undo->rec[i]);

        me->undo->fate[i] = (uint8_t)UNDO_STAYS;
        if ( kdrv_apps_write_reached(ent.offset, ent.size) )
        {
            me->undo->fate[i] = (uint8_t)UNDO_GONE;
        }
        else if ( !appdir_has_seq(&dir, ent.seq) && (KAPPS_MAX_ENTRIES > dir.count) )
        {
            appdir_insert(&dir, &ent);
            me->undo->fate[i] = (uint8_t)UNDO_BACK;
            changed = true;
        }
        else
        {
            /* Its eviction never reached the flash: it never left. */
        }
    }
    if ( changed && (kdrv_apps_dir_commit(&dir) != KODE_OK) )
    {
        KLOG_E(TAG, "cannot update the directory; the apps the failed install "
                    "evicted stay out");
    }
    for ( uint32_t i = 0U; i < me->undo_count; ++i )
    {
        appmgr_undo_rec_t const * const r = &me->undo->rec[i];

        if ( (uint8_t)UNDO_GONE == me->undo->fate[i] )
        {
            KLOG_N(TAG, "'%s' was overwritten and is gone", r->project);
        }
        else if ( ((uint8_t)UNDO_BACK == me->undo->fate[i])
                 && appdir_has_seq(kdrv_apps_dir(), r->seq) )
        {
            KLOG_N(TAG, "kept '%s' after the failed install", r->project);
        }
        else
        {
            /* Never left the directory, or could not be put back (said above). */
        }
    }
    undo_clear(me);
}

/**
 * @brief Whether two extents share a 64 KB block of the region.
 *
 * An extent holds the blocks its length reaches into, so an image of 100 KB
 * holds two.
 *
 * @param a_off  First extent's region-relative offset.
 * @param a_size Its length in bytes.
 * @param b_off  The second's offset.
 * @param b_size Its length.
 * @return true when they share a block.
 */
static bool extents_overlap(uint32_t a_off, uint32_t a_size, uint32_t b_off,
                            uint32_t b_size)
{
    uint64_t const mask  = (uint64_t)KAPPS_ALIGN - 1U;
    uint64_t const a_end = (uint64_t)a_off + (((uint64_t)a_size + mask) & ~mask);
    uint64_t const b_end = (uint64_t)b_off + (((uint64_t)b_size + mask) & ~mask);

    return ((uint64_t)a_off < b_end) && ((uint64_t)b_off < a_end);
}

/**
 * @brief Whether the directory holds an entry that lies over @p r's blocks.
 *
 * @param d The directory.
 * @param r The record of an app the directory no longer holds.
 * @return true when a live entry shares a block with it.
 */
static bool appdir_overlaps(const kapps_dir_t *d, const appmgr_undo_rec_t *r)
{
    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( ((d->e[i].flags & KAPPS_ENTRY_VALID) != 0U)
            && extents_overlap(d->e[i].offset, d->e[i].size, r->offset, r->size) )
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief Settle the table a start-up found: put back what verified, say what
 *        became of every victim, and take the table out of NVS.
 *
 * One directory commit for every app that comes back, in install order. A
 * commit that fails leaves the table where it is, for the next boot to try
 * again.
 *
 * @param me The AO, with its fates decided.
 */
static void undo_recover_end(AppMgr * const me)
{
    kapps_dir_t dir = *kdrv_apps_dir();
    bool        changed = false;

    for ( uint32_t i = 0U; i < me->undo_count; ++i )
    {
        kapps_entry_t const ent = undo_entry(&me->undo->rec[i]);

        if ( ((uint8_t)UNDO_BACK == me->undo->fate[i])
            && !appdir_has_seq(&dir, ent.seq) && (KAPPS_MAX_ENTRIES > dir.count) )
        {
            appdir_insert(&dir, &ent);
            changed = true;
        }
        else if ( (uint8_t)UNDO_BACK == me->undo->fate[i] )
        {
            me->undo->fate[i] = (uint8_t)UNDO_STAYS;
        }
        else
        {
            /* Held already, overwritten or refused: nothing to add. */
        }
    }
    /* No path here brings the table back: it left NVS before the first check,
     * and a recovery that fails, or that dies on the next boot, must not be
     * asked for again by a table that is still there - the board would take
     * the same road at every boot. An app the commit fails to put back is
     * lost, and the board is not. */
    if ( changed && (kdrv_apps_dir_commit(&dir) != KODE_OK) )
    {
        KLOG_E(TAG, "cannot update the directory; the apps a reset cut out of "
                    "an install stay out");
        for ( uint32_t i = 0U; i < me->undo_count; ++i )
        {
            if ( (uint8_t)UNDO_BACK == me->undo->fate[i] )
            {
                me->undo->fate[i] = (uint8_t)UNDO_STAYS;
            }
        }
    }
    for ( uint32_t i = 0U; i < me->undo_count; ++i )
    {
        appmgr_undo_rec_t const * const r = &me->undo->rec[i];

        if ( (uint8_t)UNDO_GONE == me->undo->fate[i] )
        {
            KLOG_N(TAG, "'%s' was overwritten by an install a reset cut and is gone",
                   r->project);
        }
        else if ( (uint8_t)UNDO_BACK == me->undo->fate[i] )
        {
            KLOG_N(TAG, "kept '%s' after an install a reset cut", r->project);
        }
        else
        {
            /* Held, or not put back (said above). */
        }
    }
    undo_clear(me);
}

/**
 * @brief Look for the table of an install a reset cut, take it out of NVS, and
 *        decide what is to be checked.
 *
 * The table is read into RAM and erased before anything else is done with it.
 * One that is not this build's is ignored. Each victim the directory no longer
 * holds, and that no entry the directory holds lies over, is a candidate; the
 * others are settled here. This is all the initial transition pays for.
 *
 * @param me The AO, at start-up.
 * @return true when there are candidates: AppMgr_recovering verifies them one
 *         a step. false when there was no table, or nothing to verify.
 */
static bool undo_recover_begin(AppMgr * const me)
{
    size_t len = offsetof(undo_table_t, fate);   /* the blob's room: the fates are not in it */
    /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() hands back an untyped block aligned for any type */
    undo_table_t * const t = (undo_table_t *)khal_alloc_psram(sizeof(uint32_t),
                                                              sizeof(undo_table_t));

    if ( NULL == t )
    {
        KLOG_W(TAG, "no PSRAM to look for the apps a reset cut out of an install");
        return false;
    }
    kode_status_t const st = khal_nvs_get_blob(APPMGR_UNDO_NS, APPMGR_UNDO_KEY, t, &len);

    if ( KODE_DENIED == st )
    {
        khal_free(t);                       /* no table: nothing was cut */
        return false;
    }
    /* Out of NVS before anything is checked: whatever the checking does, the
     * next boot finds no table. See undo_recover_end(). A table that cannot be
     * taken out is not worked on, for the same reason. */
    if ( khal_nvs_erase(APPMGR_UNDO_NS, APPMGR_UNDO_KEY) != KODE_OK )
    {
        KLOG_W(TAG, "cannot erase the record of the apps an install evicted; "
                    "they are not looked for");
        khal_free(t);
        return false;
    }
    if ( (KODE_OK != st) || (sizeof(t->hdr) > len)
        || ((uint8_t)APPMGR_UNDO_VERSION != t->hdr.version)
        || (0U == t->hdr.count) || (KAPPS_MAX_ENTRIES < t->hdr.count)
        || (len != (sizeof(t->hdr) + ((size_t)t->hdr.count * sizeof(appmgr_undo_rec_t)))) )
    {
        KLOG_W(TAG, "the record of the apps an install evicted is not this "
                    "build's; it is ignored");
        khal_free(t);
        return false;
    }
    me->undo       = t;
    me->undo_count = t->hdr.count;
    me->rec_next   = 0U;
    me->rec_done   = 0U;
    me->rec_crc    = KHAL_CRC32_INIT;

    kapps_dir_t const * const d = kdrv_apps_dir();
    bool work = false;

    for ( uint32_t i = 0U; i < me->undo_count; ++i )
    {
        appmgr_undo_rec_t const * const r = &t->rec[i];

        me->undo->fate[i] = (uint8_t)UNDO_STAYS;
        if ( appdir_has_seq(d, r->seq) )
        {
            /* Still in the directory: the eviction never reached it. */
        }
        else if ( appdir_overlaps(d, r) )
        {
            me->undo->fate[i] = (uint8_t)UNDO_GONE;
        }
        else
        {
            me->undo->fate[i] = (uint8_t)UNDO_CHECK;
            work = true;
        }
    }
    if ( !work )
    {
        undo_recover_end(me);
    }
    return work;
}

/**
 * @brief One step of the recovery: fold the next part of a candidate's extent into
 *        its CRC, or end.
 *
 * The image is not parsed: what a reset left in an extent may be another
 * image's header, whose lengths no parser can be trusted to stop at. The CRC
 * of the extent as it lies now is compared with the one taken when the app was
 * evicted. At most APPMGR_UNDO_STEP_BYTES a step, and the next step waits for
 * the timer, so the AO answers what arrives between two and the other tasks
 * run.
 *
 * @param me The AO, recovering.
 * @return The state's answer: handled while there is more, idle at the end.
 */
static QState undo_step(AppMgr * const me)
{
    while ( (me->rec_next < me->undo_count)
           && ((uint8_t)UNDO_CHECK != me->undo->fate[me->rec_next]) )
    {
        ++me->rec_next;
    }
    if ( me->rec_next < me->undo_count )
    {
        appmgr_undo_rec_t const * const r = &me->undo->rec[me->rec_next];
        uint32_t n = r->size - me->rec_done;

        if ( APPMGR_UNDO_STEP_BYTES < n )
        {
            n = APPMGR_UNDO_STEP_BYTES;
        }
        KLOG_D(TAG, "checking '%s': %u bytes from %u of %u", r->project,
               (unsigned)n, (unsigned)me->rec_done, (unsigned)r->size);
        if ( kdrv_apps_extent_crc(r->offset + me->rec_done, n, &me->rec_crc) != KODE_OK )
        {
            me->undo->fate[me->rec_next] = (uint8_t)UNDO_GONE;   /* not readable where it lay */
            ++me->rec_next;
            me->rec_done = 0U;
            me->rec_crc  = KHAL_CRC32_INIT;
        }
        else
        {
            me->rec_done += n;
            if ( me->rec_done >= r->size )
            {
                me->undo->fate[me->rec_next] = (uint8_t)UNDO_GONE;
                if ( me->rec_crc == r->crc )
                {
                    me->undo->fate[me->rec_next] = (uint8_t)UNDO_BACK;
                }
                ++me->rec_next;
                me->rec_done = 0U;
                me->rec_crc  = KHAL_CRC32_INIT;
            }
        }
        (void)QTimeEvt_rearm(&me->undo_tmo, APPMGR_UNDO_PACE_TICKS);
        return Q_HANDLED();
    }
    undo_recover_end(me);
    for ( uint8_t k = 0U; k < me->rec_list_n; ++k )
    {
        AppListReqEvt req;

        (void)memset(&req, 0, sizeof(req));
        req.skip = me->rec_list_skip[k];
        req.who  = me->rec_list_who[k];
        app_list_page(&req);
    }
    me->rec_list_n = 0U;
    if ( me->rec_adopt )
    {
        static const QEvt adopt = QEVT_INITIALIZER(APP_ADOPT_SIG);

        me->rec_adopt = false;
        QACTIVE_POST(&me->super, &adopt, &me->super);
    }
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief Free one directory slot by evicting the app the install's plan
 *        named; with none, the oldest app with its copy on the card, or the
 *        oldest of all when none has one.
 *
 * The plan's victim was judged when the plan was made: what is known of the
 * copies may have changed while the image was written. The rest is the order
 * kdrv_apps_plan() evicts in when the region is full. The evicted image's
 * bytes stay where they are, for a later plan to reclaim.
 *
 * @param me The AO, whose round says whether the victim was kept on the card.
 * @param d  The working directory copy to edit.
 * @return true when a slot was freed, false when there was nothing to evict.
 */
static bool appdir_make_room(AppMgr * const me, kapps_dir_t *d)
{
    uint64_t const copied = backup_copied(me, d);
    uint32_t       named  = APPMGR_NO_SEQ;
    uint32_t       oldest = KAPPS_MAX_ENTRIES;

    if ( NULL != me->bk )
    {
        named = me->bk->slot_seq;
        me->bk->slot_seq = APPMGR_NO_SEQ;
    }
    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( ((d->e[i].flags & KAPPS_ENTRY_VALID) != 0U) && (APPMGR_NO_SEQ != named)
            && (named == d->e[i].seq) )
        {
            oldest = i;
        }
    }
    bool const by_plan = (KAPPS_MAX_ENTRIES != oldest);   /* a namesake may have freed it */

    for ( uint32_t i = 0U; (i < d->count) && (!by_plan); ++i )
    {
        if ( (d->e[i].flags & KAPPS_ENTRY_VALID) != 0U )
        {
            bool first = (KAPPS_MAX_ENTRIES == oldest);

            if ( !first )
            {
                bool const i_copied = ((copied >> i) & 1U) != 0U;
                bool const o_copied = ((copied >> oldest) & 1U) != 0U;

                if ( i_copied != o_copied )
                {
                    first = i_copied;
                }
                else
                {
                    first = d->e[i].seq < d->e[oldest].seq;
                }
            }
            if ( first )
            {
                oldest = i;
            }
        }
    }
    if ( KAPPS_MAX_ENTRIES == oldest )
    {
        return false;
    }
    KLOG_W(TAG, "the directory is full; an app goes to make a place");
    evict_one(me, d, (uint8_t)oldest);
    d->e[oldest].flags = 0U;
    appdir_compact(d);
    return true;
}

/** The next install sequence number: one past the highest in use. */
static uint32_t next_seq(const kapps_dir_t *d)
{
    uint32_t hi = 0U;
    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( d->e[i].seq > hi )
        {
            hi = d->e[i].seq;
        }
    }
    return hi + 1U;
}

/** Directory index of the VALID entry whose project name is `name`, or -1. */
static int appmgr_find_idx(const kapps_dir_t *d, const char *name)
{
    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( (d->e[i].flags & KAPPS_ENTRY_VALID) == 0U )
        {
            continue;
        }
        kdrv_slot_desc_t desc;
        if ( (kdrv_apps_desc(&d->e[i], &desc, NULL) == KODE_OK)
            && (strcmp(desc.project, name) == 0) )
        {
            return (int)i;
        }
    }
    return -1;
}

/**
 * @brief The entry of the app an install replaces, for kdrv_apps_plan().
 * @param d    The directory the plan is made on.
 * @param name The project name the image goes by; "" or NULL when unknown.
 * @return Its index, or KAPPS_NO_VICTIM when no installed app has that name.
 */
static uint8_t replacing_idx(const kapps_dir_t *d, const char *name)
{
    uint8_t idx = KAPPS_NO_VICTIM;

    if ( (NULL != name) && ('\0' != name[0]) )
    {
        int const i = appmgr_find_idx(d, name);
        if ( 0 <= i )
        {
            idx = (uint8_t)i;
        }
    }
    return idx;
}

/**
 * @brief The project name the mailbox's image goes by, read before its plan.
 *
 * A bare image says it in IDF's descriptor; a container only in its header's
 * name, which mkkfw.py leaves empty unless asked. Read into the chunk buffer,
 * which no transfer holds while an adoption is being planned.
 *
 * @param me  The AO; its chunk buffer is not NULL.
 * @param out Receives the name, or "" when the image does not say.
 * @param max Its size in bytes.
 */
static void pending_project(AppMgr * const me, char *out, size_t max)
{
    kfw_hdr_t hdr;

    out[0] = '\0';
    if ( kdrv_apps_pending_read(0U, me->chunk, KAPP_PREFIX_LEN) != KODE_OK )
    {
        return;
    }
    if ( kfw_hdr_parse(me->chunk, KAPP_PREFIX_LEN, &hdr) == KODE_OK )
    {
        (void)snprintf(out, max, "%.*s", (int)KFW_NAME_MAX, hdr.name);
    }
    else
    {
        (void)kapp_project_name(me->chunk, KAPP_PREFIX_LEN, out, max);
    }
}

/**
 * @brief Keep the project of the kodeOS running; an app that runs AO_AppMgr keeps "".
 * @param me The AO.
 */
static void own_note(AppMgr * const me)
{
    me->own[0] = '\0';
#if CONFIG_KODEOS_BOOT_ROLE_OS
    kdrv_slot_desc_t run;

    if ( kdrv_running_desc(&run) == KODE_OK )
    {
        (void)snprintf(me->own, sizeof(me->own), "%s", run.project);
    }
#endif
}

/**
 * @brief Is this image another kodeOS? It runs from a slot alone, never from the region.
 * @param me   The AO.
 * @param name The project the image names, "" or NULL when it names none.
 * @return true, with an error in the log, when it names the project that runs.
 */
static bool own_refuse(AppMgr const * const me, const char *name)
{
    bool const own = (NULL != name) && ('\0' != me->own[0])
                  && (strcmp(me->own, name) == 0);

    if ( own )
    {
        KLOG_E(TAG, "'%s' is kodeOS, not an app: it is installed with dst=os", name);
    }
    return own;
}

/**
 * @brief own_refuse() of what the mailbox holds.
 * @param me The AO; its chunk buffer may be NULL, and then nothing is refused.
 */
static bool pending_refuse(AppMgr * const me)
{
    char project[KDRV_SLOT_PROJECT_MAX];

    project[0] = '\0';
    if ( NULL != me->chunk )
    {
        pending_project(me, project, sizeof(project));
    }
    return own_refuse(me, project);
}

/**
 * @brief Post the answer to a find request to its asker.
 *
 * @param who       The asker. Not NULL.
 * @param project   The name that was asked.
 * @param ent       The app's directory entry, or NULL when it is not installed.
 * @param on_card   Its copy is on the card; only meaningful when not installed.
 * @param busy      The question could not be looked at now.
 */
static void find_reply(QActive * const who, const char *project,
                       const kapps_entry_t *ent, bool on_card, bool busy)
{
    AppFindRspEvt * const ev = Q_NEW_X(AppFindRspEvt, 0U, APP_FIND_RSP_SIG);

    if ( NULL == ev )
    {
        KLOG_W(TAG, "out of events; the answer to a find request is lost");
        return;
    }
    (void)snprintf(ev->project, sizeof(ev->project), "%s", project);
    ev->installed = (NULL != ent);
    ev->offset    = 0U;
    ev->size      = 0U;
    if ( NULL != ent )
    {
        ev->offset = ent->offset;
        ev->size   = ent->size;
    }
    ev->on_card = on_card;
    ev->busy    = busy;
    if ( !QACTIVE_POST_X(who, &ev->super, 0U, AO_AppMgr) )
    {
        KLOG_W(TAG, "the asker's queue is full; the answer to a find request "
                    "is lost");
    }
}

/**
 * @brief Post the answer to a keep-only request to its asker.
 *
 * @param who    The asker. Not NULL.
 * @param st     KODE_OK, KODE_DENIED or KODE_ERROR.
 * @param erased How many apps were removed.
 */
static void keep_only_reply(QActive * const who, kode_status_t st,
                            uint8_t erased)
{
    AppKeepOnlyRspEvt * const ev = Q_NEW_X(AppKeepOnlyRspEvt, 0U,
                                           APP_KEEP_ONLY_RSP_SIG);

    if ( NULL == ev )
    {
        KLOG_W(TAG, "out of events; the answer to a keep-only request is lost");
        return;
    }
    ev->status = (uint8_t)st;
    ev->erased = erased;
    if ( !QACTIVE_POST_X(who, &ev->super, 0U, AO_AppMgr) )
    {
        KLOG_W(TAG, "the asker's queue is full; the answer to a keep-only "
                    "request is lost");
    }
}

/* ---- Copy machinery ------------------------------------------------------ */

/**
 * @brief Reset every flag that selects how the next transfer runs.
 *
 * Called on cleanup and at the top of every request that begins a transfer,
 * so a transfer that fails early cannot leave its bypass, destination, medium
 * or launch flag to the next one.
 *
 * @param me The active object.
 * @return Nothing.
 */
static void xfer_reset(AppMgr * const me)
{
    me->bypass     = false;
    me->dst_forced = false;
    me->from_net   = false;
    me->net_held   = false;
    me->from_stage = false;
    me->launch     = false;
}

/**
 * @brief Post the verdict on a request to the asker that named itself.
 *
 * A request that named nobody asked for none. An answer that cannot be posted
 * is lost, and the asker's own watchdog says so.
 *
 * @param who     The asker; NULL for none.
 * @param verdict What AO_AppMgr made of the request.
 */
static void req_verdict(QActive * const who, app_req_verdict_t verdict)
{
    if ( NULL == who )
    {
        return;
    }
    AppReqRspEvt * const ev = Q_NEW_X(AppReqRspEvt, 0U, APP_REQ_RSP_SIG);

    if ( NULL == ev )
    {
        KLOG_W(TAG, "out of events; the verdict on a request is lost");
        return;
    }
    ev->verdict = (uint8_t)verdict;
    if ( !QACTIVE_POST_X(who, &ev->super, 0U, AO_AppMgr) )
    {
        KLOG_W(TAG, "the asker's queue is full; the verdict on a request is "
                    "lost");
    }
}

/**
 * @brief Give the verdict still owed for the install in hand, once.
 *
 * @param me      The AO.
 * @param verdict What AO_AppMgr made of the request.
 */
static void req_settle(AppMgr * const me, app_req_verdict_t verdict)
{
    QActive * const who = me->req_who;

    me->req_who = NULL;
    req_verdict(who, verdict);
}

/**
 * @brief What the install records wait on, in whichever state the AO is.
 *
 * `install_info` is answered here: the records go to the asker's port first,
 * then the end of the command.
 *
 * @param me The AO.
 * @param e  The event.
 * @return true when @p e was the records'.
 */
static bool inst_event(const AppMgr * const me, QEvt const * const e)
{
    bool handled = true;

    if ( (QSignal)INSTALL_INFO_REQ_SIG == e->sig )
    {
        InstallInfoReqEvt const * const req = Q_EVT_CAST(InstallInfoReqEvt);

        appmgr_inst_info(req->src, (uint32_t)progress_pct(me));
        req_verdict(req->who, APP_REQ_TAKEN);
    }
    else
    {
        handled = appmgr_inst_on(e);
    }
    return handled;
}

/** Release everything an in-flight copy owns. Safe to call twice. */
static void flash_cleanup(AppMgr * const me)
{
    (void)QTimeEvt_disarm(&me->pacer);
    me->pacing    = false;
    me->to_return = 0U;
    if ( me->writing )
    {
        xfer_abort(me);
        me->writing = false;
    }
    me->os_target = false;   /* back to idle: next request picks its own target */
    me->sink      = NULL;
    /* The medium first: from_net says which one is open, and xfer_reset()
     * clears it. Closing storage's reader instead leaves the download open,
     * and the next https install is told a transfer is already open. */
    medium_close(me);
    xfer_reset(me);          /* clear bypass/dst_forced/from_net/launch too */
}

/**
 * @brief The static failure that tells the glass @p reason.
 * @param reason Why the write failed; KFAIL_BUSY is published by its own
 *               callers and reads as KFAIL_WRITE here.
 * @return The immutable event to publish.
 */
static const AppFlashFailEvt *fail_evt_of(kfail_t reason)
{
    const AppFlashFailEvt *evt = &s_flash_fail_evt;

    if ( KFAIL_FILES_ROOM == reason )
    {
        evt = &s_flash_files_room_evt;
    }
    else if ( KFAIL_FILES_WRITE == reason )
    {
        evt = &s_flash_files_write_evt;
    }
    else if ( KFAIL_FILES_DAMAGED == reason )
    {
        evt = &s_flash_files_damaged_evt;
    }
    else
    {
        /* the write itself */
    }
    return evt;
}

/**
 * @brief Unwind the transfer and say it failed, and why.
 * @param me     The AO.
 * @param why    The log's phrase.
 * @param reason What the glass is told (kfail_t).
 */
static void flash_fail(AppMgr * const me, const char *why, kfail_t reason)
{
    bool const owed = me->recv_owed;   /* keep_clear() below forgets it */

    if ( KFAIL_BUSY == reason )
    {
        KLOG_N(TAG, "install refused for now: %s", why);
        appmgr_inst_why(APPMGR_WHY_KEEP);
    }
    else
    {
        KLOG_E(TAG, "install failed: %s", why);
    }
    appmgr_inst_failed((uint32_t)progress_pct(me));   /* before the cleanup forgets the counts */
    flash_cleanup(me);
    /* An install that never began: its asker is owed an answer. */
    if ( KFAIL_BUSY == reason )
    {
        req_settle(me, APP_REQ_BUSY);
    }
    else
    {
        req_settle(me, APP_REQ_REFUSED);
    }
    undo_restore(me);        /* the apps its write never reached come back */
    keep_clear(me);          /* the install ends here; so does its round */
    if ( KFAIL_BUSY == reason )
    {
        if ( owed )
        {
            QACTIVE_PUBLISH(&s_recv_again_evt, &me->super);   /* the console's `>err` */
        }
        QACTIVE_PUBLISH(&s_flash_busy_fail_evt.super, &me->super);
    }
    else
    {
        if ( owed )
        {
            QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);    /* the console's `>err` */
        }
        QACTIVE_PUBLISH(&fail_evt_of(reason)->super, &me->super);
    }
}

/**
 * @brief Publish the end of a write that installed @p name (APP_FLASH_DONE_SIG).
 *
 * A pool event, because it carries the name. On a dry pool it publishes
 * s_flash_done_evt, the same event with an empty name, so the end is not lost.
 *
 * @param me   The AO.
 * @param name The installed app's project name; "" when the written image's
 *             descriptor could not be read.
 */
static void flash_done_publish(AppMgr * const me, const char *name)
{
    kapps_dir_t const * const d   = kdrv_apps_dir();
    int const                 idx = appmgr_find_idx(d, name);
    kdrv_slot_desc_t          desc;
    const char               *version = "";

    if ( (0 <= idx) && (kdrv_apps_desc(&d->e[idx], &desc, NULL) == KODE_OK) )
    {
        version = desc.version;
    }
    appmgr_inst_installed(name, version, me->launch);   /* told before the end is published */
    keep_clear(me);          /* the install ends here; so does its round */
    AppFlashDoneEvt *ev = Q_NEW_X(AppFlashDoneEvt, 0U, APP_FLASH_DONE_SIG);
    if ( NULL != ev )
    {
        (void)snprintf(ev->name, sizeof(ev->name), "%s", name);
        QACTIVE_PUBLISH(&ev->super, &me->super);
    }
    else
    {
        KLOG_W(TAG, "out of events; '%s' is installed, but its done goes out "
                    "unnamed", name);
        QACTIVE_PUBLISH(&s_flash_done_evt.super, &me->super);
    }
}

/**
 * @brief Put a written, verified extent in the directory, replacing a namesake.
 *
 * A name already installed has its old entry zeroed in the same commit, so
 * reflashing one app never evicts the others. Shared by flash_finish() and
 * recv_close().
 *
 * @param len  The extent's length.
 * @param name Filled with the installed app's own name.
 * @param cap  sizeof(@p name).
 * @return NULL on success, with the directory committed and nothing yet
 *         announced (the install ends in tidy_begin()), else one phrase
 *         saying what went wrong.
 */
static const char *region_install(AppMgr * const me, uint32_t len,
                                  char *name, size_t cap)
{
    kapps_entry_t const probe = {
        .offset = me->dst_offset,
        .size   = len,
        .seq    = 0U,               /* placeholder; kdrv_apps_desc only reads .offset */
        .flags  = KAPPS_ENTRY_VALID,
    };
    kdrv_slot_desc_t desc;
    kode_status_t const dst = kdrv_apps_desc(&probe, &desc, NULL);

    kapps_dir_t dir = *kdrv_apps_dir();     /* work on a copy */
    if ( KODE_OK == dst )
    {
        int const old = appmgr_find_idx(&dir, desc.project);
        if ( 0 <= old )
        {
            dir.e[old].flags = 0U;          /* dead entry: superseded */
        }
    }
    /* Right after zeroing, before appdir_compact removes it: the superseded
     * entry's seq is still sitting in the array here (only its flags
     * changed), so it still counts toward the max and is not handed to the
     * new entry as a "free" reuse - same reasoning adopt_finish uses. */
    uint32_t const seq = next_seq(&dir);
    backup_numbered(me, seq);
    appdir_compact(&dir);
    if ( KAPPS_MAX_ENTRIES <= dir.count )
    {
        /* Every slot holds a live app of a different name (an upsert would
         * have freed one above). Evict the oldest so the install the user
         * asked for is not silently thrown away - the byte planner already
         * evicts by the same FIFO when the region runs out of space. */
        (void)appdir_make_room(me, &dir);
    }
    if ( KAPPS_MAX_ENTRIES <= dir.count )
    {
        /* Cannot happen after make_room freed a slot; kept as the guard that
         * dir.e[dir.count++] below never writes into .crc and beyond. */
        KLOG_E(TAG, "directory full (%u entries); not installing", (unsigned)dir.count);
        appmgr_inst_why(APPMGR_WHY_NO_ROOM);
        return "directory full";
    }
    kapps_entry_t const written = {
        .offset = me->dst_offset,
        .size   = len,
        .seq    = seq,
        .flags  = KAPPS_ENTRY_VALID,
    };
    dir.e[dir.count++] = written;

    if ( kdrv_apps_dir_commit(&dir) != KODE_OK )
    {
        appmgr_inst_why(APPMGR_WHY_WRITE);   /* the flash refused the directory */
        return "cannot update the directory";
    }
    undo_clear(me);          /* the install landed: its victims are gone for good */

    name[0] = '\0';
    if ( KODE_OK == dst )
    {
        (void)snprintf(name, cap, "%s", desc.project);
        KLOG_N(TAG, "installed '%s' v%s (%s %s) @0x%06lx",
               desc.project, desc.version, desc.date, desc.time,
               (unsigned long)me->dst_offset);
    }
    KLOG_N(TAG, "install complete (%u bytes)", (unsigned)len);
    return NULL;
}

/**
 * @brief Boot the app just installed under @p name.
 *
 * Resolves the extent from the directory, the same path APP_RUN_REQ_SIG takes.
 */
static void region_launch(const char *name)
{
    int const idx = ('\0' != name[0])
                    ? appmgr_find_idx(kdrv_apps_dir(), name) : -1;
    if ( 0 > idx )
    {
        KLOG_E(TAG, "installed but could not resolve its name; not booting");
        return;
    }
    kapps_dir_t const *d = kdrv_apps_dir();
    boot_app_run_request(d->e[idx].offset, d->e[idx].size, KBOOT_RUN_ONCE);
}

/* ---- The erase: everything of one app, and an end that says so --------------
 * The image and its directory entry go in the idle step that takes the
 * request, with the app's category override and a mailbox image of the same
 * project; the files and the folders are AO_Storage's, asked in the tidy step.
 * Every erase ends with one published AppEraseDoneEvt, a refusal included:
 * the console and the launcher both wait on it.
 */

/**
 * @brief Publish the end of an erase.
 *
 * @param name   The project the erase was about.
 * @param st     How it ended; see AppEraseDoneEvt.
 * @param image  An installed image was removed.
 * @param fs     What went on the internal partition; NULL when it was not
 *               looked at.
 * @param sd     What went on the card; NULL when it was not looked at.
 */
static void erase_publish(const char *name, kode_status_t st, bool image,
                          const AppWipeMedium *fs, const AppWipeMedium *sd)
{
    AppEraseDoneEvt *e = Q_NEW_X(AppEraseDoneEvt, 0U, APP_ERASE_DONE_SIG);
    /* A request carries a file's name, longer than a project's: what does
     * not fit is cut, and said to the format so the compiler knows. */
    size_t const room = sizeof(e->name) - 1U;

    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; the end of the erase of '%s' goes unsaid",
               name);
        return;
    }
    (void)snprintf(e->name, sizeof(e->name), "%.*s", (int)room, name);
    e->status = (uint8_t)st;
    e->image  = image;
    (void)memset(&e->fs, 0, sizeof(e->fs));
    (void)memset(&e->sd, 0, sizeof(e->sd));
    if ( NULL != fs )
    {
        e->fs = *fs;
    }
    if ( NULL != sd )
    {
        e->sd = *sd;
    }
    QACTIVE_PUBLISH(&e->super, AO_AppMgr);
}

/**
 * @brief Answer a request that arrives while the AO is busy, so nobody waits
 *        on one that will not run.
 *
 * An erase is answered KODE_DENIED, published; an install or a run that asked
 * for a verdict is told busy; a terminal install is failed on the bus, which
 * is what its console waits for.
 *
 * @param e  The request refused; any other signal is left alone.
 */
static void busy_deny(QEvt const * const e)
{
    switch ( e->sig )
    {
        case APP_ERASE_REQ_SIG: {
            erase_publish(Q_EVT_CAST(AppFlashEvt)->file, KODE_DENIED, false,
                          NULL, NULL);
            break;
        }
        case FLASH_REQ_SIG: {
            req_verdict(Q_EVT_CAST(FlashReqEvt)->who, APP_REQ_BUSY);
            break;
        }
        case APP_RUN_REQ_SIG: {
            req_verdict(Q_EVT_CAST(AppFlashEvt)->who, APP_REQ_BUSY);
            break;
        }
        case APP_RECV_REQ_SIG: {
            QACTIVE_PUBLISH(&s_recv_fail_evt, AO_AppMgr);
            break;
        }
        default: {
            break;
        }
    }
}

/**
 * @brief Whether a medium's share of a wipe left something of the app behind.
 * @param m The medium's result.
 * @return true for an image or a folder that would not go.
 */
static bool erase_left(const AppWipeMedium *m)
{
    return (0U != m->left) || ((uint8_t)APP_WIPE_FOLDER_LEFT == m->folder);
}

/**
 * @brief Whether a medium's share of a wipe found anything of the app.
 * @param m The medium's result.
 * @return true for an image or a folder, gone or not.
 */
static bool erase_found(const AppWipeMedium *m)
{
    return (0U != m->files) || (0U != m->left)
        || ((uint8_t)APP_WIPE_FOLDER_NONE != m->folder);
}

/**
 * @brief Take AO_Storage's answer into what the erase's end will say.
 *
 * @param me  The AO, with an erase in hand.
 * @param rsp The wipe's answer.
 */
static void erase_take_wipe(AppMgr * const me, StorageAppWipeRspEvt const * const rsp)
{
    if ( (uint8_t)KODE_OK != rsp->status )
    {
        /* Refused: the files were not looked at. */
        me->erase_status = rsp->status;
        return;
    }
    me->erase_fs = rsp->fs;
    me->erase_sd = rsp->sd;
    if ( erase_left(&rsp->fs) || erase_left(&rsp->sd) )
    {
        me->erase_status = (uint8_t)KODE_IO_ERROR;
    }
    else if ( me->erase_image || me->erase_extra || erase_found(&rsp->fs)
             || erase_found(&rsp->sd) )
    {
        me->erase_status = (uint8_t)KODE_OK;
    }
    else
    {
        me->erase_status = (uint8_t)KODE_ERROR;   /* nothing of that name */
    }
}

/* ---- Tidying: the folders, then the end ------------------------------------
 * After region_install() commits, the app's metadata folder is made to match
 * the container, and the folders of evicted apps with no copy on the card are
 * deleted, data and files folders both, one request at a time. The installed
 * app's own files folder is never asked for here: the put before the commit
 * wrote it. The install ends (done, launch, `>ok`, boot) only when
 * AO_Storage has answered each one or its deadline ran out; an
 * install that ends in a boot waits once more, for APPMGR_TIDY_LATE_MS, for
 * the last request it gave, so the reset does not cut a write under way.
 */

/** @brief The project the request in flight is about, for the log. */
static const char *tidy_who(const AppMgr * const me)
{
    if ( (((uint8_t)TIDY_STEP_RM_VICTIM == me->tidy_step)
          || ((uint8_t)TIDY_STEP_RM_AGAIN == me->tidy_step))
        && (0U < me->victim_next) )
    {
        return me->victims[me->victim_next - 1U];
    }
    return me->tidy_name;
}

/**
 * @brief Ask AO_Storage to make the installed app's own folder match the
 *        container: the put of its block, or the delete when it carried none.
 *
 * Nothing is asked of a bare image (its folder stays) or of a name that
 * cannot be a folder, which is one warning and no request.
 *
 * @param me The AO.
 * @return true when a request is out.
 */
static bool tidy_ask_own(AppMgr * const me)
{
    char path[KODE_APP_FILE_MAX];

    if ( KFW_AD_RAW == me->tidy_ad.kind )
    {
        return false;
    }
    if ( KFW_AD_DROPPED == me->tidy_ad.kind )
    {
        /* The container carried a block that could not be read: it said
         * nothing of the folder, which is left as a bare image leaves it. */
        KLOG_I(TAG, "the data block of '%s' was dropped; its data folder is "
                    "left as it is", me->tidy_name);
        return false;
    }
    if ( '\0' == me->tidy_name[0] )
    {
        KLOG_W(TAG, "the installed app's name could not be read; its data "
                    "folder is left as it is");
        return false;
    }
    if ( !appdata_folder_path(path, sizeof(path), APPDATA_MEDIUM_FS,
                             me->tidy_name) )
    {
        KLOG_W(TAG, "'%s' cannot be the name of a data folder; the folder is "
                    "left as it is", me->tidy_name);
        return false;
    }
    if ( (KFW_AD_BLOCK == me->tidy_ad.kind) && (NULL != me->tidy_ad.buf) )
    {
        if ( appdata_put_request(me->tidy_name, me->tidy_ad.buf,
                                me->tidy_ad.json_len, me->tidy_ad.icon_len,
                                &me->super) != KODE_OK )
        {
            KLOG_W(TAG, "the data folder of '%s' could not be asked for; the "
                        "rest goes on", me->tidy_name);
            return false;       /* not posted: the buffer is still ours */
        }
        me->tidy_ad.buf = NULL;  /* posted: AO_Storage owns it now */
        me->tidy_step = (uint8_t)TIDY_STEP_PUT;
    }
    else
    {
        if ( appdata_rm_request(me->tidy_name, &me->super) != KODE_OK )
        {
            KLOG_W(TAG, "the data folder of '%s' could not be asked for; the "
                        "rest goes on", me->tidy_name);
            return false;
        }
        me->tidy_step = (uint8_t)TIDY_STEP_RM_OWN;
    }
    return true;
}

/**
 * @brief Erase the settings of the app named @p project, and say so.
 *
 * An evicted app's are asked again with its folders after a busy refusal:
 * the second ask finds nothing and says nothing.
 *
 * @param project The app's project name.
 * @return true when it kept settings and they are gone.
 */
static bool settings_forget(const char *project)
{
    kode_status_t const rc = kaos_store_forget(project);

    if ( KODE_OK == rc )
    {
        KLOG_N(TAG, "the settings of '%s' are erased", project);
    }
    else if ( KODE_DENIED != rc )
    {
        KLOG_W(TAG, "the settings of '%s' would not erase; they stay", project);
    }
    else
    {
        /* It kept none. */
    }
    return KODE_OK == rc;
}

/**
 * @brief Ask AO_Storage to delete an evicted app's folders, under their
 *        deadline.
 *
 * An install's victim loses its data folder, its files folders (APPMGR_RM_MS)
 * and its settings.
 * A keep-only's, the factory reset's apps step, loses its data folder alone
 * (APPMGR_TIDY_MS): the clear AO_Boot asks for next takes every files folder
 * but the kept app's, under the one pass budget the reset's files step has.
 *
 * @param me     The AO, in its tidy step.
 * @param victim The evicted app's project.
 * @return true when the request is out and its answer is awaited.
 */
static bool tidy_rm_victim(AppMgr * const me, const char *victim)
{
    kode_status_t rc;
    QTimeEvtCtr   ticks = APPMGR_RM_TICKS;

    if ( (uint8_t)TIDY_AFTER_KEEP == me->tidy_after )
    {
        rc    = appdata_rm_request(victim, &me->super);
        ticks = APPMGR_TIDY_TICKS;
    }
    else
    {
        (void)settings_forget(victim);
        rc = app_folders_rm_request(victim, &me->super);
    }
    if ( KODE_OK != rc )
    {
        return false;
    }
    me->tidy_step = (uint8_t)TIDY_STEP_RM_VICTIM;
    (void)QTimeEvt_rearm(&me->tidy, ticks);
    return true;
}

/**
 * @brief Send the next folder request there is, under its deadline.
 *
 * The installed app's own first, then one delete per evicted app. A victim
 * with the installed app's own name is skipped: it is the app being replaced,
 * and its folder is the one just written. An erase has one request, the wipe
 * of the app's files.
 *
 * @param me The AO.
 * @return true when a request is out and its answer is awaited.
 */
static bool tidy_advance(AppMgr * const me)
{
    me->tidy_step = (uint8_t)TIDY_STEP_NONE;
    if ( !me->tidy_own_asked )
    {
        me->tidy_own_asked = true;
        if ( (uint8_t)TIDY_AFTER_ERASE == me->tidy_after )
        {
            /* An erase asks for more than the folder: every file of the app,
             * on both media, under a deadline of its own. */
            if ( storage_app_wipe_request(me->tidy_name, &me->super) == KODE_OK )
            {
                me->tidy_step = (uint8_t)TIDY_STEP_WIPE;
                (void)QTimeEvt_rearm(&me->tidy, APPMGR_WIPE_TICKS);
                return true;
            }
            me->erase_status = (uint8_t)KODE_NO_RESOURCES;
        }
        else if ( tidy_ask_own(me) )
        {
            (void)QTimeEvt_rearm(&me->tidy, APPMGR_TIDY_TICKS);
            return true;
        }
        else
        {
            /* Nothing to ask for the installed app's own folder. */
        }
    }
    while ( me->victim_next < me->victim_count )
    {
        const char * const victim = me->victims[me->victim_next];

        ++me->victim_next;
        if ( strcmp(victim, me->tidy_name) == 0 )
        {
            continue;
        }
        if ( tidy_rm_victim(me, victim) )
        {
            me->tidy_tries = 0U;
            return true;
        }
        KLOG_W(TAG, "the data folder of '%s' could not be asked for; the "
                    "rest goes on", victim);
    }
    return false;
}

/**
 * @brief Hold an evicted app's delete that AO_Storage refused as busy, to ask
 *        for it again after KODE_APPMGR_RM_RETRY_MS.
 *
 * AO_Storage refuses a delete it could not serve within its turn; it is still
 * removing the folders of an app before, whose deadline ran out here. Asked
 * again KODE_APPMGR_RM_TRIES times at most, said once in the log.
 *
 * @param me The AO, with the delete's answer taken.
 * @return true when it is asked again later; false when the tries are spent.
 */
static bool tidy_rm_later(AppMgr * const me)
{
    uint32_t const tries = KODE_APPMGR_RM_TRIES;

    if ( tries <= me->tidy_tries )
    {
        KLOG_W(TAG, "AO_Storage stayed busy for the folders of '%s' after %u "
                    "tries; they stay, and the rest goes on", tidy_who(me),
               (unsigned)tries);
        return false;
    }
    if ( 0U == me->tidy_tries )
    {
        KLOG_N(TAG, "AO_Storage is busy; the folders of '%s' are asked for "
                    "again every %u ms, %u times at most", tidy_who(me),
               (unsigned)KODE_APPMGR_RM_RETRY_MS, (unsigned)tries);
    }
    ++me->tidy_tries;
    me->tidy_step = (uint8_t)TIDY_STEP_RM_AGAIN;
    (void)QTimeEvt_rearm(&me->tidy, APPMGR_RM_RETRY_TICKS);
    return true;
}

/**
 * @brief Ask again for the evicted app's delete tidy_rm_later() held.
 *
 * @param me The AO, its pause over.
 * @return true when the request is out and its answer is awaited.
 */
static bool tidy_rm_again(AppMgr * const me)
{
    if ( !tidy_rm_victim(me, tidy_who(me)) )
    {
        KLOG_W(TAG, "the folders of '%s' could not be asked for again; the "
                    "rest goes on", tidy_who(me));
        return false;
    }
    return true;
}

/**
 * @brief Every folder is settled: release what the tidy step held and end the
 *        install the way @c tidy_after says.
 *
 * Runs in whichever state the last answer found this AO in; a launch that
 * must wait for the console's answer to drain says so in @c tidy_launch and
 * the caller moves to AppMgr_launching.
 *
 * @param me The AO.
 */
static void tidy_finish(AppMgr * const me)
{
    (void)QTimeEvt_disarm(&me->tidy);
    me->tidy_on      = false;
    me->tidy_swallow = false;
    me->tidy_late    = false;
    me->tidy_step    = (uint8_t)TIDY_STEP_NONE;
    kfw_appdata_release(&me->tidy_ad);

    switch ( me->tidy_after )
    {
        case TIDY_AFTER_FLASH: {
            flash_done_publish(me, me->tidy_name);
            if ( me->launch )
            {
                region_launch(me->tidy_name);
            }
            break;
        }
        case TIDY_AFTER_RECV: {
            flash_done_publish(me, me->tidy_name);
            QACTIVE_PUBLISH(&s_recv_done_evt, &me->super);
            if ( me->launch )
            {
                (void)snprintf(me->file, sizeof(me->file), "%s", me->tidy_name);
                me->tidy_launch = true;
            }
            break;
        }
        case TIDY_AFTER_ADOPT: {
            /* At the console, `install src="pending"` boots the app once. At
             * boot it is sticky: the app keeps running across the resets a
             * working app or its host make, until power-on, a hardware
             * watchdog or a brownout. The mailbox is already consumed. */
            if ( me->keep_forced )
            {
                if ( me->adopt_run )
                {
                    boot_app_run_request(me->dst_offset, me->total,
                                         KBOOT_RUN_ONCE);
                }
            }
            else
            {
                boot_app_run_request(me->dst_offset, me->total,
                                     KBOOT_RUN_STICKY);
            }
            keep_clear(me);        /* every way adoption ends ends its round */
            break;
        }
        case TIDY_AFTER_KEEP: {
            KLOG_N(TAG, "only '%s' is left; %u app(s) removed", me->tidy_name,  /* '' for none */
                   (unsigned)me->keep_only_erased);
            victims_clear(me);
            keep_only_reply(me->keep_only_who, KODE_OK, me->keep_only_erased);
            me->keep_only_who = NULL;
            break;
        }
        default: {
            /* TIDY_AFTER_ERASE: said in the log, then to whoever waits. */
            if ( (uint8_t)KODE_OK == me->erase_status )
            {
                KLOG_N(TAG, "'%s' removed", me->tidy_name);
            }
            else
            {
                KLOG_W(TAG, "the erase of '%s' ended with code %u", me->tidy_name,
                       (unsigned)me->erase_status);
            }
            erase_publish(me->tidy_name, (kode_status_t)me->erase_status,
                          me->erase_image, &me->erase_fs, &me->erase_sd);
            break;
        }
    }
}

/**
 * @brief Whether the install ends in a reset: a launch, or an adoption's boot request.
 *
 * @param me The AO, in its tidy step.
 * @return true when finishing the tidy step is followed by the board resetting.
 */
static bool tidy_boots(const AppMgr * const me)
{
    bool boots = false;

    switch ( me->tidy_after )
    {
        case TIDY_AFTER_FLASH:
        case TIDY_AFTER_RECV: {
            boots = me->launch;
            break;
        }
        case TIDY_AFTER_ADOPT: {
            boots = (!me->keep_forced) || me->adopt_run;
            break;
        }
        default: {
            break;
        }
    }
    return boots;
}

/**
 * @brief Start the tidy step of an install that has just committed.
 *
 * Takes the block the decoder kept, and sends the first request or ends the
 * install at once when there is none. @c tidy_on then says whether
 * AppMgr_tidying owns the install; the caller transitions with tidy_state().
 *
 * @param me    The AO.
 * @param name  The project installed or erased; "" when it could not be read.
 * @param after TIDY_AFTER_*: how the install ends.
 */
static void tidy_begin(AppMgr * const me, const char *name, uint8_t after)
{
    me->tidy_after     = after;
    me->tidy_launch    = false;
    me->tidy_own_asked = false;
    me->tidy_swallow   = false;
    me->tidy_late      = false;
    me->victim_next    = 0U;
    (void)snprintf(me->tidy_name, sizeof(me->tidy_name), "%.*s", (int)(sizeof(me->tidy_name) - 1U), name);
    if ( (uint8_t)TIDY_AFTER_ERASE == after )
    {
        me->tidy_ad.kind     = KFW_AD_NONE;
        me->tidy_ad.buf      = NULL;
        me->tidy_ad.json_len = 0U;
        me->tidy_ad.icon_len = 0U;
    }
    else if ( (uint8_t)TIDY_AFTER_KEEP == after )
    {
        /* The name is the app that stays: its own folder is left as it is,
         * which is what a bare image's block says. */
        me->tidy_ad.kind     = KFW_AD_RAW;
        me->tidy_ad.buf      = NULL;
        me->tidy_ad.json_len = 0U;
        me->tidy_ad.icon_len = 0U;
    }
    else
    {
        kfw_appdata_take(&me->tidy_ad);
    }
    if ( tidy_advance(me) )
    {
        me->tidy_on = true;
    }
    else
    {
        tidy_finish(me);
    }
}

/**
 * @brief Give back the blocks the decoder kept, the app-data block and the
 *        files block, for a session whose blocks nobody uses: an install that
 *        ends between kfw_end() and tidy_begin(), or a read-through.
 *
 * A block nobody takes stays in the decoder until the next kfw_begin() or
 * kfw_abort(), so a session that ended with KODE_OK and is not installed takes
 * both and frees them on the spot. A files block already handed to AO_Storage
 * is not the decoder's any more, and is not touched.
 */
static void block_discard(void)
{
    kfw_appdata_t ad;
    kfw_files_t   fl;

    kfw_appdata_take(&ad);
    kfw_appdata_release(&ad);
    kfw_files_take(&fl);
    kfw_files_release(&fl);
}

/** @brief Where the AO goes once tidy_begin(), a put of files or an answer has been dealt with. */
static QState tidy_state(AppMgr * const me)
{
    if ( me->put_on )
    {
        return Q_TRAN(&AppMgr_putting);
    }
    if ( me->tidy_on )
    {
        return Q_TRAN(&AppMgr_tidying);
    }
    if ( me->tidy_launch )
    {
        me->tidy_launch = false;
        return Q_TRAN(&AppMgr_launching);
    }
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief Whether @p e answers the request in flight: its signal, and the
 *        project it names.
 *
 * A put or a delete is answered once, and the answer names the project, so an
 * answer that matches neither the step nor the project is not this install's
 * and is not handled.
 *
 * @param me The AO.
 * @param e  APPDATA_PUT_RSP_SIG, APPDATA_RM_RSP_SIG or STORAGE_APP_WIPE_RSP_SIG.
 * @return true when it is the answer awaited.
 */
static bool tidy_awaited(const AppMgr * const me, QEvt const * const e)
{
    bool awaited = false;

    if ( (QSignal)APPDATA_PUT_RSP_SIG == e->sig )
    {
        awaited = ((uint8_t)TIDY_STEP_PUT == me->tidy_step)
               && (strcmp(Q_EVT_CAST(AppDataPutRspEvt)->project,
                          tidy_who(me)) == 0);
    }
    else if ( (QSignal)APPDATA_RM_RSP_SIG == e->sig )
    {
        awaited = (((uint8_t)TIDY_STEP_RM_OWN == me->tidy_step)
                   || ((uint8_t)TIDY_STEP_RM_VICTIM == me->tidy_step))
               && (strcmp(Q_EVT_CAST(AppDataRmRspEvt)->project,
                          tidy_who(me)) == 0);
    }
    else if ( (QSignal)STORAGE_APP_WIPE_RSP_SIG == e->sig )
    {
        awaited = ((uint8_t)TIDY_STEP_WIPE == me->tidy_step)
               && (strcmp(Q_EVT_CAST(StorageAppWipeRspEvt)->project,
                          tidy_who(me)) == 0);
    }
    else
    {
        /* not a folder answer */
    }
    return awaited;
}

/**
 * @brief An answer was taken: stop the deadline, and remember if it had
 *        already fired.
 *
 * A deadline that expired while the answer was queued behind it is in the
 * queue now; the flag makes the AO swallow exactly that one.
 *
 * @param me The AO.
 */
static void tidy_answered(AppMgr * const me)
{
    if ( !QTimeEvt_disarm(&me->tidy) )
    {
        me->tidy_swallow = true;
    }
}

/**
 * @brief Place the image now that its real length is known (kfw_hdr_cb_t).
 *
 * The decoder calls it before it opens the sink. A compressed container's file
 * size is not the image's, so the region cannot be planned any earlier. A
 * package with files whose answer this install does not hold stops here
 * before its plan (files_defer()).
 */
static kode_status_t appmgr_place(void *ctx, uint32_t img_len, const char *name,
                                  uint32_t files_len, uint8_t files_count,
                                  kfw_fl_dest_t dest)
{
    AppMgr * const me = (AppMgr *)ctx;

    if ( 0U == img_len )
    {
        KLOG_E(TAG, "the source could not say how long the image is");
        return KODE_ERROR;
    }
    /* The true total, so the progress percentages count the image rather
     * than the bytes that happened to carry it. */
    me->total = img_len;

    if ( me->os_target )
    {
        if ( kdrv_slot_size() < img_len )
        {
            KLOG_E(TAG, "%lu bytes will not fit the kodeOS slot (%lu bytes)",
                   (unsigned long)img_len, (unsigned long)kdrv_slot_size());
            appmgr_inst_why(APPMGR_WHY_NO_ROOM);
            return KODE_ERROR;
        }
        me->dst_offset = kdrv_slot_address();
        KLOG_I(TAG, "a %lu byte image for the kodeOS slot at 0x%06lx",
               (unsigned long)img_len, (unsigned long)me->dst_offset);
        return KODE_OK;   /* one image, one slot: nothing to place */
    }
    project_note(me, name);   /* the image's own word for what it is */
    if ( own_refuse(me, name) )
    {
        appmgr_inst_why(APPMGR_WHY_WRONG_BOARD);
        return KODE_ERROR;       /* the decoder stops before the sink opens */
    }
    if ( files_defer(me, name, files_len, files_count, dest) )
    {
        if ( ((uint8_t)APPMGR_ORIGIN_CONSOLE == me->origin) && !me->from_stage )
        {
            /* A stream cannot wait for the answer: it is held whole and
             * asked about once it has ended (recv_stage()). */
            me->verify_pending = true;
        }
        else
        {
            me->files_pending = true;
            KLOG_I(TAG, "AO_Storage is asked where the files of '%s' go before "
                        "this install gives anything up", me->files_project);
        }
        return KODE_ERROR;       /* the decoder stops before the sink opens */
    }

    kapps_plan_t plan;
    kapps_dir_t  dir = *kdrv_apps_dir();          /* work on a copy */
    if ( kdrv_apps_plan(&dir, kdrv_apps_region_size(), img_len,
                        replacing_idx(&dir, name), backup_copied(me, &dir),
                        &plan) != KODE_OK )
    {
        KLOG_E(TAG, "%lu bytes will not fit the region even after evicting "
                    "everything", (unsigned long)img_len);
        appmgr_inst_why(APPMGR_WHY_NO_ROOM);
        return KODE_ERROR;
    }
    if ( backup_blocks(me, &dir, &plan) )
    {
        me->busy_pending = true;
        return KODE_ERROR;       /* the decoder stops before the sink opens */
    }
    if ( verify_defer(me, &plan) )
    {
        me->verify_pending = true;
        KLOG_I(TAG, "the image is to be read through before this install gives "
                    "anything up");
        return KODE_ERROR;       /* the decoder stops before the sink opens */
    }
    if ( keep_defer(me, &dir, &plan) )
    {
        me->keep_pending = true;
        keep_say(me, "this install");
        return KODE_ERROR;       /* the decoder stops before the sink opens */
    }
    /* Evictions, loudly and before any flash is touched; the copy is
     * persisted BEFORE anything the victims occupied is erased. */
    if ( !plan_commit(me, &dir, &plan) )
    {
        KLOG_E(TAG, "cannot update the directory");
        appmgr_inst_why(APPMGR_WHY_WRITE);
        return KODE_ERROR;
    }
    me->sink_ctx.offset = plan.offset;
    me->dst_offset      = plan.offset;
    KLOG_I(TAG, "placing a %lu byte image at 0x%06lx in the region",
           (unsigned long)img_len, (unsigned long)plan.offset);
    return KODE_OK;
}

/* ---- One transfer, with or without the decoder ---------------------------
 * Everything goes through the decoder except a park into the mailbox, which
 * must keep the container intact. Four wrappers rather than four conditionals
 * spread across the state machine.
 */

/* ---- The image held in PSRAM ----------------------------------------------
 * A URL's or a terminal's image kept whole, so an install that evicts reads
 * it twice: once into the check, once into the region. Served to
 * AppMgr_flashing as a third medium, a piece per APP_STAGE_DATA_SIG.
 */

_Static_assert(UINT16_MAX >= APPMGR_STAGE_PIECE,
               "a piece of the held image fits StorageDataEvt.len");

/**
 * @brief Give the held image room for @p want bytes.
 *
 * Never more than the apps region: an image bigger than that could not be
 * installed, so it is not held either.
 *
 * @param me   The AO.
 * @param want Bytes `stage` must have room for.
 * @return true when it has; false when PSRAM had not, or @p want is too big.
 */
static bool stage_room(AppMgr * const me, uint32_t want)
{
    if ( want <= me->stage_cap )
    {
        return true;
    }
    if ( kdrv_apps_region_size() < want )
    {
        return false;
    }
    /* cppcheck-suppress misra-c2012-11.5 ; a byte buffer from a void * allocator */
    uint8_t * const grown = (uint8_t *)khal_realloc_psram(me->stage, (size_t)want);
    if ( NULL == grown )
    {
        return false;
    }
    me->stage     = grown;
    me->stage_cap = want;
    return true;
}

/**
 * @brief Add @p len bytes at the end of the held image, growing it if need be.
 *
 * @param me   The AO.
 * @param data The bytes.
 * @param len  How many.
 * @return true when they are held; false when there was no room for them.
 */
static bool stage_put(AppMgr * const me, const uint8_t *data, uint32_t len)
{
    uint32_t const end = me->stage_len + len;

    if ( end > me->stage_cap )
    {
        uint32_t want = me->stage_cap + APPMGR_STAGE_GROW;

        if ( want < end )
        {
            want = end;
        }
        if ( (kdrv_apps_region_size() < want) && (kdrv_apps_region_size() >= end) )
        {
            want = kdrv_apps_region_size();   /* the last step stops at the region */
        }
        if ( !stage_room(me, want) )
        {
            return false;
        }
    }
    (void)memcpy(&me->stage[me->stage_len], data, (size_t)len);
    me->stage_len = end;
    return true;
}

/**
 * @brief Take an APP_STAGE_DATA_SIG: the next piece of the held image, as a
 *        medium's chunk.
 *
 * The piece is chosen here, not when it was asked for, so an ask left over
 * from a transfer given up (medium_close() forgets every ask) serves nothing.
 *
 * @param me  The AO.
 * @param out Receives the piece: a lent index and its length, or the end.
 * @return true when @p out is a piece to consume; false for a stale ask.
 */
static bool stage_serve(AppMgr * const me, StorageDataEvt * const out)
{
    uint8_t idx = 0U;

    if ( (!me->from_stage) || (0U == me->stage_asked) )
    {
        return false;
    }
    while ( (APPMGR_LOAN_BITS > idx) && ((me->stage_lent & (uint8_t)(1U << idx)) != 0U) )
    {
        ++idx;
    }
    if ( APPMGR_LOAN_BITS <= idx )
    {
        return false;   /* every piece is out: an ask no medium would answer */
    }
    --me->stage_asked;
    (void)memset(out, 0, sizeof(*out));
    out->status = (uint8_t)KODE_OK;
    if ( me->stage_at >= me->stage_len )
    {
        out->eof = true;
        return true;
    }
    uint32_t n = me->stage_len - me->stage_at;
    if ( APPMGR_STAGE_PIECE < n )
    {
        n = APPMGR_STAGE_PIECE;
    }
    me->stage_off[idx] = me->stage_at;
    me->stage_lent    |= (uint8_t)(1U << idx);
    me->stage_at      += n;
    out->idx = idx;
    out->len = (uint16_t)n;
    return true;
}

/* ---- The medium, whichever it is ------------------------------------------
 * A file and a URL are the same conversation; only the AO on the other end
 * differs. The image held in PSRAM is served the same way, by this AO to
 * itself. Four wrappers keep that fact in one place instead of at every call
 * site.
 */

/**
 * @brief Ask the medium in use for a chunk: the held image, AO_Net's stream
 *        or AO_Storage's file.
 *
 * @param me The AO.
 */
static void medium_read(AppMgr * const me)
{
    if ( me->from_stage )
    {
        /* Bare and static: the piece is chosen when it is taken. */
        static const QEvt piece = QEVT_INITIALIZER(APP_STAGE_DATA_SIG);

        ++me->stage_asked;
        QACTIVE_POST(&me->super, &piece, &me->super);
        return;
    }
#if CONFIG_KODEOS_NET
    if ( me->from_net )
    {
        net_stream_read_request();
        return;
    }
#endif
    storage_read_request();
}

/**
 * @brief Close the medium in use: AO_Net's stream, when this install holds
 *        it, or AO_Storage's file; the held image is kept.
 *
 * @param me The AO.
 */
static void medium_close(AppMgr * const me)
{
    if ( me->from_stage )
    {
        /* Nothing to close: the image stays held for a restart, and every
         * ask still queued now serves nothing (stage_serve()). */
        me->stage_lent  = 0U;
        me->stage_asked = 0U;
        return;
    }
#if CONFIG_KODEOS_NET
    if ( me->from_net )
    {
        if ( me->net_held )
        {
            net_stream_close_request();
            me->net_held = false;
        }
        return;
    }
#endif
    storage_close_request();
}

/**
 * @brief The bytes of lent buffer @p idx, from the medium in use.
 *
 * @param me  The AO.
 * @param idx The buffer's index, from the data event.
 * @return Its bytes; read them, do not keep them past medium_return().
 */
static const uint8_t *medium_buf(AppMgr * const me, uint8_t idx)
{
    if ( me->from_stage )
    {
        if ( (APPMGR_LOAN_BITS <= idx) || ((me->stage_lent & (uint8_t)(1U << idx)) == 0U) )
        {
            return NULL;
        }
        return &me->stage[me->stage_off[idx]];
    }
#if CONFIG_KODEOS_NET
    if ( me->from_net )
    {
        return net_stream_buf(idx);
    }
#endif
    return storage_buf(idx);
}

/**
 * @brief Hand lent buffer @p idx back to the medium in use, to be refilled.
 *
 * @param me  The AO.
 * @param idx The buffer's index, from the data event.
 */
static void medium_return(AppMgr * const me, uint8_t idx)
{
    if ( me->from_stage )
    {
        me->stage_lent &= (uint8_t)~(uint8_t)(1U << idx);
        medium_read(me);      /* as a medium refills what it is handed back */
        return;
    }
#if CONFIG_KODEOS_NET
    if ( me->from_net )
    {
        net_stream_return(idx);
        return;
    }
#endif
    storage_next_request(idx);
}

/**
 * @brief Hand back every buffer the medium lent since the last pacer tick.
 *
 * The pacer's gap is what lets the glass and the log run between two chunks;
 * one tick returns however many buffers are waiting.
 *
 * @param me The AO, in a state that reads the medium.
 */
static void loans_return(AppMgr * const me)
{
    uint8_t const mask = me->to_return;

    me->pacing    = false;
    me->to_return = 0U;
    for ( uint8_t i = 0U; APPMGR_LOAN_BITS > i; ++i )
    {
        if ( (mask & (uint8_t)(1U << i)) != 0U )
        {
            medium_return(me, i);
        }
    }
}

/* ---- The gate: the image's own name, against its files' ------------------
 * A sink in front of the one a decode session writes to. With no files block
 * it hands every byte straight on. With one, it holds the image's first
 * APPMGR_GATE_HEAD_LEN bytes, reads IDF's descriptor in them, and refuses an image
 * whose project is not the name its files were asked by: the files are put
 * under that name, and the app is installed under the descriptor's. The
 * session's context is the sink's behind it, so a session is still known by
 * its owner's context (kfw_abort_owned()).
 */

/**
 * @brief Judge the held head of the image: its descriptor's project against
 *        files_project.
 * @param me The AO, its gate holding APPMGR_GATE_HEAD_LEN bytes.
 * @return true when they are the same.
 */
static bool gate_judge(AppMgr * const me)
{
    char       project[KDRV_SLOT_PROJECT_MAX];
    bool const read = (kapp_project_name(me->gate_head, (size_t)APPMGR_GATE_HEAD_LEN,
                                         project, sizeof(project)) == KODE_OK);
    bool       same = false;

    if ( read && (strcmp(project, me->files_project) == 0) )
    {
        same = true;
    }
    else
    {
        if ( !read )
        {
            project[0] = '\0';    /* no descriptor where IDF puts it */
        }
        me->gate_misnamed = true;
        appmgr_inst_why(APPMGR_WHY_CORRUPT);    /* the package is not sound */
        KLOG_N(TAG, "the package names its files for '%s', and its image is '%s'",
               me->files_project, project);
    }
    me->gate_judged = true;
    return same;
}

/** @brief Give back the held head of the image, if one is held. */
static void gate_release(AppMgr * const me)
{
    if ( NULL != me->gate_head )
    {
        khal_free(me->gate_head);
        me->gate_head = NULL;
    }
}

/**
 * @brief The refusal of a package the gate judged against its files.
 * @param me The AO, gate_misnamed set.
 * @return APPMGR_CUT_SAID for an image that ends before its descriptor,
 *         APPMGR_MISNAMED_SAID otherwise.
 */
static const char *gate_said(const AppMgr * const me)
{
    const char *said = APPMGR_MISNAMED_SAID;

    if ( me->gate_cut )
    {
        said = APPMGR_CUT_SAID;
    }
    return said;
}

/** @brief Open the sink behind the gate; the image is judged when the package brings files. */
static kode_status_t gate_begin(void *ctx, uint32_t img_len)
{
    AppMgr * const me = &l_appMgr;

    gate_release(me);
    me->gate_fill     = 0U;
    me->gate_judged   = false;
    me->gate_misnamed = false;
    me->gate_cut      = false;
    me->gate_check    = (0U < me->files_len);
    if ( me->gate_check )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; a byte buffer from a void * allocator */
        me->gate_head = (uint8_t *)khal_realloc_psram(NULL, (size_t)APPMGR_GATE_HEAD_LEN);
        if ( NULL == me->gate_head )
        {
            appmgr_inst_why(APPMGR_WHY_OTHER);
            KLOG_E(TAG, "no PSRAM to hold the image's head while its name is read");
            return KODE_NO_RESOURCES;
        }
    }
    return me->gate_inner->begin(ctx, img_len);
}

/** @brief Hand bytes on, the image's head held until it is judged. */
static kode_status_t gate_write(void *ctx, const void *data, size_t len)
{
    AppMgr * const        me  = &l_appMgr;
    /* cppcheck-suppress misra-c2012-11.5 ; the sink's bytes come as void *, as kfw_sink_t's write takes them */
    const uint8_t * const src = (const uint8_t *)data;
    size_t                at  = 0U;

    if ( me->gate_check && (APPMGR_GATE_HEAD_LEN > me->gate_fill) )
    {
        size_t take = (size_t)APPMGR_GATE_HEAD_LEN - (size_t)me->gate_fill;

        if ( len < take )
        {
            take = len;
        }
        (void)memcpy(&me->gate_head[me->gate_fill], src, take);
        me->gate_fill += (uint32_t)take;
        at = take;
        if ( APPMGR_GATE_HEAD_LEN > me->gate_fill )
        {
            return KODE_OK;        /* held: the descriptor is not whole yet */
        }
        if ( !gate_judge(me) )
        {
            gate_release(me);
            return KODE_ERROR;     /* nothing of the image reached the sink */
        }
        kode_status_t const st = me->gate_inner->write(ctx, me->gate_head,
                                                       (size_t)APPMGR_GATE_HEAD_LEN);
        gate_release(me);
        if ( (KODE_OK != st) || (at == len) )
        {
            return st;
        }
    }
    return me->gate_inner->write(ctx, &src[at], len - at);
}

/** @brief Close the sink behind the gate; an image too short to be judged is refused. */
static kode_status_t gate_end(void *ctx)
{
    AppMgr * const me = &l_appMgr;

    if ( me->gate_check && (0U < me->gate_fill)
        && (APPMGR_GATE_HEAD_LEN > me->gate_fill) )
    {
        me->gate_misnamed = true;
        me->gate_cut      = true;
        me->gate_judged   = true;
        appmgr_inst_why(APPMGR_WHY_CORRUPT);    /* the package is not sound */
        KLOG_N(TAG, "the package names its files for '%s', and its image ends "
                    "before its descriptor", me->files_project);
        gate_release(me);
        me->gate_inner->abort(ctx);
        return KODE_ERROR;
    }
    gate_release(me);
    return me->gate_inner->end(ctx);
}

/** @brief Abandon the sink behind the gate. */
static void gate_abort(void *ctx)
{
    gate_release(&l_appMgr);
    l_appMgr.gate_inner->abort(ctx);
}

/**
 * @brief Put the gate in front of @p inner for the next decode session.
 * @param me    The AO.
 * @param inner The sink the session writes to; may be NULL.
 * @return The gate, or NULL for a NULL @p inner, which the decoder refuses.
 */
static const kfw_sink_t *gate_sink(AppMgr * const me, const kfw_sink_t *inner)
{
    /* The gate, as a decoder's sink. */
    static const kfw_sink_t s_gate = { gate_begin, gate_write, gate_end, gate_abort };

    if ( NULL == inner )
    {
        return NULL;
    }
    me->gate_inner    = inner;
    me->gate_fill     = 0U;
    me->gate_judged   = false;
    me->gate_misnamed = false;
    me->gate_cut      = false;
    return &s_gate;
}

/**
 * @brief Open the transfer: the sink itself for a park, otherwise a decode session.
 *
 * @param me      The AO, whose sink and sink context are set.
 * @param want    The destination asked for, as a kfw_target_t; the decoder's only.
 * @param src_len Total bytes the source will deliver, or 0 when unknown.
 * @return KODE_OK, or the sink's or the decoder's error.
 */
static kode_status_t xfer_begin(AppMgr * const me, uint8_t want, uint32_t src_len)
{
    if ( me->bypass )
    {
        return me->sink->begin(&me->sink_ctx, src_len);
    }
    return kfw_begin(gate_sink(me, me->sink), &me->sink_ctx, (kfw_target_t)want,
                     src_len, appmgr_place, me);
}

/**
 * @brief Note why the decoder refused the image: the install record's `why`.
 *
 * Another board's image, an image at fault, a destination that would not
 * take it, or none of those (no PSRAM for the inflater, no hash): `other`.
 * A cause noted before stands.
 */
static void xfer_why(void)
{
    if ( kfw_foreign() )
    {
        appmgr_inst_why(APPMGR_WHY_WRONG_BOARD);
    }
    else if ( kfw_malformed() )
    {
        appmgr_inst_why(APPMGR_WHY_CORRUPT);
    }
    else if ( kfw_sink_failed() )
    {
        appmgr_inst_why(APPMGR_WHY_WRITE);
    }
    else
    {
        appmgr_inst_why(APPMGR_WHY_OTHER);
    }
}

/**
 * @brief Push one chunk into the transfer and count what it produced in written.
 *
 * @param me  The AO.
 * @param d   The chunk.
 * @param len Its length in bytes.
 * @return KODE_OK, or the sink's or the decoder's error.
 */
static kode_status_t xfer_feed(AppMgr * const me, const void *d, size_t len)
{
    if ( me->bypass )
    {
        kode_status_t const st = me->sink->write(&me->sink_ctx, d, len);
        if ( KODE_OK == st )
        {
            me->written += (uint32_t)len;   /* parked: produced == fed */
        }
        return st;
    }
    kode_status_t const st = kfw_feed(d, len);
    /* What the decoder produced, not what it was fed: a compressed container
     * produces more than it consumes, and every progress report and
     * end-of-stream check counts the image rather than what carried it. */
    me->written = kfw_produced();
    return st;
}

/**
 * @brief Close the transfer: the sink itself for a park, otherwise the decoder.
 *
 * @param me The AO.
 * @return KODE_OK, or the sink's or the decoder's error.
 */
static kode_status_t xfer_end(AppMgr * const me)
{
    return me->bypass ? me->sink->end(&me->sink_ctx) : kfw_end();
}

/**
 * @brief Abandon the transfer: the sink for a park, else only this AO's decode session.
 *
 * @param me The AO.
 */
static void xfer_abort(AppMgr * const me)
{
    if ( me->bypass )
    {
        if ( NULL != me->sink )
        {
            me->sink->abort(&me->sink_ctx);
        }
    }
    else
    {
        kfw_abort_owned(&me->sink_ctx);
    }
}

/**
 * @brief Close the write session, verify it, and install what it wrote.
 *
 * A package with files has them put first (files_put_first()); the commit
 * then waits in AppMgr_putting.
 */
static void flash_finish(AppMgr * const me)
{
    kode_status_t const st = xfer_end(me);
    me->writing = false;
    medium_close(me);

    if ( KODE_OK != st )
    {
        xfer_why();
        if ( me->gate_misnamed )
        {
            flash_fail(me, gate_said(me), KFAIL_WRITE);
            return;
        }
        flash_fail(me, "the written image did not verify", KFAIL_WRITE);
        return;
    }

    if ( me->os_target )
    {
        /* No directory: the slot holds one image, and the bootloader's
         * PENDING_VERIFY and confirm protect it. */
        kdrv_slot_desc_t desc;
        if ( kdrv_slot_desc(&desc) == KODE_OK )
        {
            KLOG_N(TAG, "kodeOS slot now holds '%s' v%s (%s %s, IDF %s)",
                   desc.project, desc.version, desc.date, desc.time,
                   desc.idf_ver);
        }
        KLOG_N(TAG, "install complete (%u bytes)", (unsigned)me->written);
        appmgr_inst_os_installed();    /* on its way before the switch is asked */
        me->os_target = false;      /* back to idle before AO_Boot resets us */
        boot_os_switch_request();   /* AO_Boot selects otadata and resets */
        return;
    }

    if ( me->bypass )
    {
        /* Parked, not installed. The mailbox has no directory and what is in
         * it is a container, not an image - asking region_install() to
         * describe it produced an entry named after an offset that was never
         * allocated, which is how this branch came to exist. The storage
         * partition has none either: its image is the volume itself. */
        if ( kdrv_apps_storage_sink() == me->sink )
        {
            KLOG_N(TAG, "wrote %u bytes into the storage partition",
                   (unsigned)me->written);
        }
        else
        {
            KLOG_N(TAG, "parked %u bytes in the mailbox; `install src=\"pending\" "
                        "dst=...` installs it", (unsigned)me->written);
        }
        me->bypass = false;
        /* The card that rose for the write ends on the done, which names no
         * app: none was installed. */
        QACTIVE_PUBLISH(&s_flash_done_evt.super, &me->super);
        return;
    }

    if ( files_put_first(me, (uint8_t)TIDY_AFTER_FLASH) )
    {
        return;      /* the commit waits for the files, or the put was refused */
    }
    flash_commit(me);
}

/**
 * @brief Put a written, verified image in the directory and start its tidy step.
 *
 * The package's files, when it brings any, are in place already
 * (AppMgr_putting).
 *
 * @param me The AO.
 */
static void flash_commit(AppMgr * const me)
{
    char name[32];   /* esp_app_desc_t.project_name is 32 bytes */
    const char *const why = region_install(me, (uint32_t)me->written,
                                           name, sizeof(name));
    if ( NULL != why )
    {
        block_discard();
        flash_fail(me, why, KFAIL_WRITE);
        return;
    }
    /* The done and the launch come after the folders (tidy_finish()); a
     * terminal's image written from memory also owes the console its `>ok`. */
    if ( me->recv_owed )
    {
        tidy_begin(me, name, (uint8_t)TIDY_AFTER_RECV);
    }
    else
    {
        tidy_begin(me, name, (uint8_t)TIDY_AFTER_FLASH);
    }
}

/**
 * @brief Publish how far the write has got (APP_FLASH_PROGRESS_SIG).
 *
 * @param me  The AO.
 * @param pct The percentage of the image written, 0..100.
 */
static void progress_publish(AppMgr * const me, unsigned pct)
{
    if ( (uint8_t)APPMGR_ORIGIN_MAILBOX == me->origin )
    {
        /* Adoption has no Opening card and no end event to close one: it
         * stays silent, as it always was. */
        me->reported = pct;
        return;
    }
    AppProgressEvt *ev = Q_NEW_X(AppProgressEvt, 0U, APP_FLASH_PROGRESS_SIG);
    if ( NULL != ev )
    {
        /* What it is and how it ends: the slot always ends in AO_Boot's
         * switch, an app only when a launch was asked for. */
        ev->what = (uint8_t)KWRITE_APP;
        if ( me->os_target )
        {
            ev->what = (uint8_t)KWRITE_OS;
        }
        else if ( me->launch )
        {
            ev->what = (uint8_t)KWRITE_APP_RUN;
        }
        else
        {
            /* An app that stays installed, or a park in the mailbox. */
        }
        ev->percent = (uint8_t)pct;
        (void)snprintf(ev->file, sizeof(ev->file), "%s", me->file);
        ev->project[0] = '\0';
        if ( !me->os_target )
        {
            (void)snprintf(ev->project, sizeof(ev->project), "%s", me->project);
        }
        QACTIVE_PUBLISH(&ev->super, &me->super);
        me->reported = pct;
    }
    else
    {
        /* Not counted as said: the next chunk or beat says it again. */
        KLOG_D(TAG, "out of events; %u%% goes unreported", pct);
    }
}

/**
 * @brief Note which project is being written and, when that is news, say it.
 *
 * The reports name the project so the Opening sheet can show the app's own
 * data folder. A write already announced learns the name later than its 0 %
 * (a file's or a URL's first chunk carries it), and the same percent is then
 * reported again at once: a big image would otherwise keep the sheet
 * nameless for a whole percent of its bytes.
 *
 * @param me   The AO.
 * @param name The project name; NULL or the one already noted changes nothing.
 */
static void project_note(AppMgr * const me, const char *name)
{
    if ( (NULL != name) && (strcmp(me->project, name) != 0) )
    {
        (void)snprintf(me->project, sizeof(me->project), "%s", name);
        appmgr_inst_named(name);
        if ( me->writing && !me->os_target )
        {
            progress_publish(me, me->reported);
        }
    }
}

/** @brief Percent of the install: the bytes of the image written. */
static unsigned progress_pct(const AppMgr * const me)
{
    uint64_t const whole = (uint64_t)me->total;
    uint64_t const done  = (uint64_t)me->written;
    unsigned pct = 0U;

    if ( 0U < whole )
    {
        pct = (unsigned)((done * 100U) / whole);
    }
    if ( 100U < pct )
    {
        pct = 100U;
    }
    return pct;
}

/**
 * @brief Report a write's progress after a chunk: on the bus at every whole
 *        percent, in the log every APPMGR_PROGRESS, to the install's port
 *        every APPMGR_INST_PCT_STEP (appmgr_inst_progress()).
 *
 * A medium's chunks and the console's both come through here. The bus needs
 * the percent step: the Opening pill moves by it, and AO_Power drops its orange
 * pulse after POWER_LED_WRITE_MS without a report.
 *
 * @param me The AO.
 */
static void progress_report(AppMgr * const me)
{
    unsigned const pct = progress_pct(me);

    if ( pct > me->reported )
    {
        progress_publish(me, pct);
    }
    appmgr_inst_progress(pct);
    if ( pct >= me->next_report )
    {
        KLOG_N(TAG, "  %u%% (%u/%u bytes)", pct,
               (unsigned)me->written, (unsigned)me->total);
        me->next_report = pct + APPMGR_PROGRESS;
    }
}

/**
 * @brief A second of waiting on the network has gone by: say the percent again.
 *
 * The write card and the LED follow the reports alone; a download that is
 * still opening, or has stopped sending, makes none of its own.
 *
 * @param me The AO.
 */
static void beat_say(AppMgr * const me)
{
    progress_publish(me, progress_pct(me));
    (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
}

/**
 * @brief Let go of the card a fetch kept up, publishing nothing.
 *
 * What the install that took it over says from here is what the glass shows:
 * from the fetch's 0 % to the install's, the card never empties.
 *
 * @param me The AO.
 */
static void hold_release(AppMgr * const me)
{
    me->hold_left = 0U;
    (void)QTimeEvt_disarm(&me->beat);
}

/**
 * @brief End the card a fetch kept up, when it is still up.
 *
 * The done names no app, as the fetch's own would have: nothing was installed.
 *
 * @param me The AO.
 */
static void hold_end(AppMgr * const me)
{
    if ( 0U < me->hold_left )
    {
        hold_release(me);
        QACTIVE_PUBLISH(&s_flash_done_evt.super, &me->super);
    }
}

/**
 * @brief Count a chunk from the card, and read a failed one again.
 *
 * A chunk the card failed to give is read again from where it starts, with
 * the card mounted again (storage_reread_request()), up to
 * APPMGR_CHUNK_AGAIN times in a row: a read that fails while the flash erases
 * a block of an apps region already written is cut short by the card's
 * driver, not by the card. Every buffer goes back to AO_Storage with the
 * request, so the ones held for the pacer are let go here.
 *
 * @param me The AO, writing.
 * @param d  The chunk.
 * @return true when the chunk is to be read again and nothing else is done
 *         with it; false when consume_chunk() takes it as it is.
 */
static bool chunk_again(AppMgr * const me, const StorageDataEvt *d)
{
    if ( (uint8_t)KODE_OK == d->status )
    {
        if ( !d->eof )
        {
            me->rd_off += (uint32_t)d->len;
            me->rd_again = 0U;
        }
        return false;
    }
    if ( (!me->rd_card) || (APPMGR_CHUNK_AGAIN <= me->rd_again) )
    {
        return false;
    }
    me->rd_again++;
    (void)QTimeEvt_disarm(&me->pacer);
    me->pacing    = false;
    me->to_return = 0U;
    KLOG_W(TAG, "'%s': the chunk at %lu did not read; it is read again with "
                "the card mounted again (%u of %u)", me->file,
           (unsigned long)me->rd_off, (unsigned)me->rd_again,
           (unsigned)APPMGR_CHUNK_AGAIN);
    storage_reread_request(me->rd_off, &me->super);
    (void)QTimeEvt_rearm(&me->idle, APPMGR_CHUNK_TICKS);
    return true;
}

/**
 * @brief Write one delivered chunk into the region.
 * @return true while more chunks are wanted.
 */
static bool consume_chunk(AppMgr * const me, const StorageDataEvt *d)
{
    if ( (uint8_t)KODE_OK != d->status )
    {
        appmgr_inst_why(APPMGR_WHY_CUT);
        flash_fail(me, "read from storage failed", KFAIL_WRITE);
        return false;
    }
    if ( d->eof )
    {
        if ( me->written < me->total )
        {
            appmgr_inst_why(APPMGR_WHY_CUT);
            flash_fail(me, "the file ended early", KFAIL_WRITE);
            return false;
        }
        flash_finish(me);
        return false;
    }

    const uint8_t *buf = medium_buf(me, d->idx);
    if ( NULL == buf )
    {
        flash_fail(me, "storage handed back a buffer that does not exist",
                   KFAIL_WRITE);
        return false;
    }

    /* The cheapest possible sanity gate, and it belongs on the first chunk:
     * every ESP-IDF image starts with 0xE9, and a container with "KFW1".
     * Deciding which - or that it is neither - is the decoder's job now, in
     * kfw_feed(): it is the only place that can tell the two formats apart,
     * and doing it here as well would be a second mechanism for one job. */

    kode_status_t const wst = xfer_feed(me, buf, d->len);
    if ( me->busy_pending )
    {
        return false;            /* stopped at its plan: the caller copies the app first */
    }
    /* The image's first bytes are in and its plan was made: the verdict a
     * file's asker waited for. Nothing once it is given. */
    req_settle(me, APP_REQ_TAKEN);
    if ( KODE_OK != wst )
    {
        if ( me->keep_pending || me->verify_pending || me->files_pending )
        {
            return false;        /* deferred, not failed: the caller moves on */
        }
        xfer_why();
        if ( me->gate_misnamed )
        {
            flash_fail(me, gate_said(me), KFAIL_WRITE);
            return false;
        }
        flash_fail(me, me->os_target ? "write to the kodeOS slot failed"
                                      : "write to the region failed",
                   KFAIL_WRITE);
        return false;
    }

    progress_report(me);
    return true;
}

/* ---- The mailbox: app_pending -> the region -------------------------------
 * AppMgr_adopting's copy is fed by kdrv_apps_pending_read rather than by
 * AO_Storage - the mailbox is already a partition, so there is no medium to
 * open and no reason to make Storage a party to it.
 */

/**
 * @brief Close the adoption write session, verify it, and upsert the directory.
 *
 * An image that fails to verify consumes the mailbox: the same bytes fail the
 * same way at every boot. A package with files has them put first
 * (files_put_first()); the commit then waits in AppMgr_putting.
 */
static void adopt_finish(AppMgr * const me)
{
    kode_status_t const st = xfer_end(me);
    if ( KODE_OK != st )
    {          /* verify in place */
        /* idempotent: end() already closed the session it belongs to. */
        xfer_abort(me);
        KLOG_E(TAG, "adopted image does not verify; discarding the mailbox");
        (void)kdrv_apps_pending_consume();
        me->os_target = false;
        return;
    }

    if ( me->os_target )
    {
        /* No directory, no upsert: the slot holds exactly one image, and
         * the bootloader's own PENDING_VERIFY/confirm dance
         * (kdrv_slot_confirm_self(), AO_Boot's) is what protects
         * it - not this function's commit protocol. Mirrors flash_finish()'s
         * own os_target branch exactly; only the trigger differs (the
         * mailbox instead of the console's `os update`). */
        kdrv_slot_desc_t desc;
        if ( kdrv_slot_desc(&desc) == KODE_OK )
        {
            KLOG_N(TAG, "kodeOS slot now holds '%s' v%s (%s %s, IDF %s) - "
                        "adopted from the mailbox",
                   desc.project, desc.version, desc.date, desc.time,
                   desc.idf_ver);
        }
        /* Before the reset, not after: otherwise the kodeOS now running
         * from the new slot finds the same mailbox at its next boot and
         * tries to adopt it all over again. */
        (void)kdrv_apps_pending_consume();
        me->os_target = false;
        boot_os_switch_request();   /* AO_Boot selects otadata and resets */
        return;
    }

    if ( files_put_first(me, (uint8_t)TIDY_AFTER_ADOPT) )
    {
        return;      /* the commit waits for the files, or the put was refused */
    }
    adopt_commit(me);
}

/**
 * @brief Upsert the adopted image in the directory, consume the mailbox and
 *        start the tidy step.
 *
 * The package's files, when it brings any, are in place already
 * (AppMgr_putting). A failed directory write leaves the mailbox, so the next
 * boot tries again.
 *
 * @param me The AO.
 */
static void adopt_commit(AppMgr * const me)
{
    /* upsert by name, ONE commit - same block flash_finish uses */
    kapps_entry_t const probe = {
        .offset = me->dst_offset,
        .size   = (uint32_t)me->total,
        .seq    = 0U,               /* placeholder; kdrv_apps_desc only reads .offset */
        .flags  = KAPPS_ENTRY_VALID,
    };
    kdrv_slot_desc_t desc;
    kode_status_t const dst = kdrv_apps_desc(&probe, &desc, NULL);

    kapps_dir_t dir = *kdrv_apps_dir();
    if ( KODE_OK == dst )
    {
        int const old = appmgr_find_idx(&dir, desc.project);
        if ( 0 <= old )
        {
            dir.e[old].flags = 0U;          /* dead entry: superseded */
        }
    }
    /* Right after zeroing, before appdir_compact removes it: see
     * flash_finish - same reasoning, same order, so the two read alike. */
    uint32_t const seq = next_seq(&dir);
    backup_numbered(me, seq);
    appdir_compact(&dir);
    if ( KAPPS_MAX_ENTRIES <= dir.count )
    {
        /* Every slot holds a live app of a different name: evict the oldest
         * rather than discard an upload the host already believes succeeded
         * (esptool printed "Hash of data verified"). Same FIFO as the byte
         * planner. */
        (void)appdir_make_room(me, &dir);
    }
    if ( KAPPS_MAX_ENTRIES <= dir.count )
    {
        /* Cannot happen after make_room; the guard against dir.e[dir.count++]
         * corrupting the record stays. */
        KLOG_E(TAG, "directory full (%u entries); not installing", (unsigned)dir.count);
        block_discard();
        (void)kdrv_apps_pending_consume();
        return;
    }
    kapps_entry_t const fresh = {
        .offset = me->dst_offset,
        .size   = (uint32_t)me->total,
        .seq    = seq,
        .flags  = KAPPS_ENTRY_VALID,
    };
    dir.e[dir.count++] = fresh;

    if ( kdrv_apps_dir_commit(&dir) != KODE_OK )
    {
        KLOG_E(TAG, "cannot commit the directory; mailbox left intact");
        block_discard();
        return;
    }
    undo_clear(me);          /* adopted: the apps it evicted are gone for good */
    (void)kdrv_apps_pending_consume();               /* only after the commit */
    KLOG_N(TAG, "dev app '%s' v%s adopted from the mailbox",
           desc.project, desc.version);

    /* The boot request - once for a console's `install src="pending"`,
     * sticky at boot - is tidy_finish()'s, after the app's folder. */
    const char *name = "";
    if ( KODE_OK == dst )
    {
        name = desc.project;
    }
    tidy_begin(me, name, (uint8_t)TIDY_AFTER_ADOPT);
}

/* ---- The AO -------------------------------------------------------------- */

void AppMgr_ctor(void)
{
    AppMgr * const me = &l_appMgr;
    QActive_ctor(&me->super, Q_STATE_CAST(&AppMgr_initial));
    QTimeEvt_ctorX(&me->pacer, &me->super, APP_FLASH_CHUNK_SIG, 0U);
    QTimeEvt_ctorX(&me->idle, &me->super, APP_RECV_IDLE_SIG, 0U);
    QTimeEvt_ctorX(&me->beat, &me->super, APP_BEAT_SIG, 0U);
    QTimeEvt_ctorX(&me->undo_tmo, &me->super, APP_UNDO_STEP_SIG, 0U);
    QTimeEvt_ctorX(&me->answer, &me->super, APP_RECV_LAUNCH_SIG, 0U);
    QTimeEvt_ctorX(&me->tidy, &me->super, APP_TIDY_TIMEOUT_SIG, 0U);
    QTimeEvt_ctorX(&me->bk_tmo, &me->super, APP_BACKUP_TMO_SIG, 0U);
    me->bk_live   = false;
    me->bk_stale  = 0U;
    me->bk        = NULL;     /* a used AO's block is the heap's now */
    me->writing   = false;
    me->pacing    = false;
    me->to_return = 0U;
    me->os_target = false;
    me->sink      = NULL;
    me->chunk     = NULL;
    me->keep_crcs        = NULL;
    me->keep_stale_stat  = 0U;
    me->keep_stale_move  = 0U;
    me->keep_orphan      = NULL;
    me->ask_who          = NULL;
    me->ask_count        = 0U;
    me->ask_victims      = 0U;
    me->ask_idx          = 0U;
    me->ask_stat         = false;
    me->ask_mute         = false;
    me->find_who         = NULL;
    me->find_stat        = false;
    me->keep_only_who    = NULL;
    me->keep_only_erased = 0U;
    me->keep_only_next   = 0U;
    me->tidy_on          = false;
    me->tidy_launch      = false;
    me->tidy_step        = (uint8_t)TIDY_STEP_NONE;
    me->tidy_ad.kind     = KFW_AD_RAW;
    me->tidy_ad.buf      = NULL;
    me->tidy_ad.json_len = 0U;
    me->tidy_ad.icon_len = 0U;
    me->tidy_swallow     = false;
    me->tidy_tries       = 0U;
    me->victims          = NULL;     /* a used AO's table is the heap's now */
    me->undo             = NULL;     /* and so is the one an install gives back from */
    me->undo_count       = 0U;
    me->undo_stored      = false;
    me->rec_next         = 0U;
    me->rec_done         = 0U;
    me->rec_crc          = KHAL_CRC32_INIT;
    me->rec_adopt        = false;
    me->rec_list_n       = 0U;
    me->req_who          = NULL;
    keep_clear(me);   /* no round: a constructor over a used AO frees its buffer */
    me->origin    = (uint8_t)APPMGR_ORIGIN_FILE;
#if CONFIG_KODE_LOWPOWER
    me->lp_who    = KODE_LOWPOWER_WHO_NONE;
#endif
}

AO_STORAGE(appmgr, KQP_AO_QUEUE_LEN, KQP_AO_STACK_BYTES);   /* the install path needs the default stack */

void kaos_appmgr_register(void)
{
#if CONFIG_KODEOS_CONSOLE
    kaos_require(kverbs_add(&appmgr_verbs), "appmgr verbs");
#endif
}

void kaos_appmgr_start(void)
{
    AppMgr_ctor();
    kaos_appmgr_register();
    AO_START(AO_AppMgr, appmgr, KODE_PRIO_APPMGR);
}

/**
 * @brief Claim the region, the mailbox and the OTA slot, take the chunk buffer, go idle.
 *
 * An image waiting in the mailbox is not adopted here: APP_ADOPT_SIG is posted
 * to self, and idle takes it.
 *
 * @param me  The AO.
 * @param par Unused.
 * @return The transition to AppMgr_idle.
 */
static QState AppMgr_initial(AppMgr * const me, void const * const par)
{
    (void)par;
    /* All three are flash: the apps region, the mailbox and the OTA slot. The
     * category table is not claimed: kapp_cat.c's own lock protects it. */
    kaos_claim(KBSP_RES_APPS_REGION, me, "AO_AppMgr");
    kaos_claim(KBSP_RES_APP_PENDING, me, "AO_AppMgr");
    kaos_claim(KBSP_RES_OTA_SLOT,    me, "AO_AppMgr");
#if CONFIG_KODE_LOWPOWER
    /* A dark-wake owner: the copies of the apps are made with the glass asleep. */
    me->lp_who = lowpower_join_dark(&me->super, "appmgr");
    if ( KODE_LOWPOWER_WHO_NONE != me->lp_who )
    {
        QActive_subscribe(&me->super, LOWPOWER_ROUND_SIG);
        QActive_subscribe(&me->super, LOWPOWER_STATE_SIG);
    }
#endif
    (void)kdrv_apps_init();
    own_note(me);
    /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() hands back an untyped block aligned for any type */
    me->chunk = (uint8_t *)khal_alloc_psram(sizeof(uint32_t), (size_t)KODE_RECV_CHUNK);
    if ( NULL == me->chunk )
    {
        KLOG_E(TAG, "no PSRAM for the chunk buffer; installs over the wire "
                    "and the mailbox are off");
    }
    (void)khal_nvs_init();
    backup_init(me);

    /* The mailbox: if the host left an image at the fixed address, adopt it.
     * Posted to self rather than done here - a multi-MB flash copy has no
     * business inside an initial transition. */
    uint32_t img_len = 0U;
    /* A table in NVS is an install a reset cut: its apps are looked at before
     * anything is served, the adoption included. */
    appmgr_inst_init(&me->super);
    bool const recovering = undo_recover_begin(me);
    if ( kdrv_apps_pending_present(&img_len, NULL) )
    {
        static const QEvt adopt_evt = QEVT_INITIALIZER(APP_ADOPT_SIG);

        if ( recovering )
        {
            me->rec_adopt = true;
        }
        else
        {
            QACTIVE_POST(&me->super, &adopt_evt, me);
        }
    }

    if ( recovering )
    {
        KLOG_N(TAG, "verifying the apps a reset cut out of an install");
        return Q_TRAN(&AppMgr_recovering);
    }
    KLOG_D(TAG, "FSM start: initial -> idle");
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief Name a download by its URL's last path segment.
 *
 * The label is what the log and the progress events show. The query and the
 * fragment are left out, because that is where a token usually rides, and
 * the segment is cut to fit @p out.
 *
 * @param out  Where the label goes.
 * @param size Its size, terminator included.
 * @param url  The URL.
 */
static void url_label(char *out, size_t size, const char *url)
{
    size_t start = 0U;
    size_t end   = 0U;

    while ( ('\0' != url[end]) && ('?' != url[end]) && ('#' != url[end]) )
    {
        if ( '/' == url[end] )
        {
            start = end + 1U;
        }
        ++end;
    }
    size_t len = end - start;
    if ( len >= size )
    {
        len = size - 1U;
    }
    (void)memcpy(out, &url[start], len);
    out[len] = '\0';
}

/**
 * @brief Take the erase in hand: the image, the override, the mailbox, then
 *        AO_Storage for the files.
 *
 * An app that is not installed is not the end of it: a file or a folder of
 * that name may still be on a medium, and AO_Storage is asked all the same. A
 * directory that will not commit ends the erase with nothing removed, and so
 * does an empty name.
 *
 * @param me  The AO, idle.
 * @param req The request: the project's name.
 * @return The QP status: tidying while AO_Storage works, idle otherwise.
 */
static QState erase_begin(AppMgr * const me, AppFlashEvt const * const req)
{
    kapps_dir_t dir = *kdrv_apps_dir();
    int const   idx = appmgr_find_idx(&dir, req->file);  /* -1 if absent */
    char        cats[KODE_APP_CATEGORY_MAX];
    uint32_t    img_len     = 0U;
    uint32_t    decoded_len = 0U;

    me->erase_image  = false;
    me->erase_extra  = false;
    me->erase_status = (uint8_t)KODE_TIMEOUT;   /* until AO_Storage answers */
    (void)memset(&me->erase_fs, 0, sizeof(me->erase_fs));
    (void)memset(&me->erase_sd, 0, sizeof(me->erase_sd));

    if ( '\0' == req->file[0] )
    {
        /* No name is no app: nothing is looked for. */
        erase_publish(req->file, KODE_ERROR, false, NULL, NULL);
        return Q_HANDLED();
    }

    if ( 0 <= idx )
    {
        uint32_t const off = dir.e[idx].offset;

        dir.e[idx].flags = 0U;
        appdir_compact(&dir);
        if ( kdrv_apps_dir_commit(&dir) != KODE_OK )
        {
            KLOG_E(TAG, "cannot update the directory; nothing erased");
            erase_publish(req->file, KODE_IO_ERROR, false, NULL, NULL);
            return Q_HANDLED();
        }
        /* Erase the image header too, so no stale 0xE9 is left at a
         * bootable offset. The directory is what counts. */
        (void)kdrv_apps_erase_header(off);   /* kdrv: erase first 4 KB */
        me->erase_image = true;
    }
    else
    {
        KLOG_N(TAG, "'%s' is not installed; its files are looked for",
               req->file);
    }

    /* The person's categories for the app go with it: one NVS write, made
     * only when there is a row to drop. */
    if ( kapp_cat_resolve(req->file, cats, sizeof(cats)) )
    {
        (void)kapp_cat_clear(req->file);
        me->erase_extra = true;
    }
    /* Its settings go with it. */
    if ( settings_forget(req->file) )
    {
        me->erase_extra = true;
    }
    /* A mailbox that still holds the app would bring it back at the next
     * boot. */
    if ( (NULL != me->chunk) && kdrv_apps_pending_present(&img_len, &decoded_len) )
    {
        char held[KDRV_SLOT_PROJECT_MAX];

        pending_project(me, held, sizeof(held));
        if ( strcmp(held, req->file) == 0 )
        {
            KLOG_N(TAG, "the mailbox held '%s'; emptied", req->file);
            (void)kdrv_apps_pending_consume();
            me->erase_extra = true;
        }
    }

    victims_clear(me);
    tidy_begin(me, req->file, (uint8_t)TIDY_AFTER_ERASE);
    return tidy_state(me);
}

/**
 * @brief The source is open: start the transfer, prime the medium, and write.
 *
 * Shared by the answer to an open (AppMgr_opening) and by an install that
 * reads the image it holds in PSRAM, which has nothing to open. Placement,
 * eviction and the sink all happen inside the decoder's header callback: only
 * there is the image's real length known, and for a compressed container it
 * is not the source's.
 *
 * @param me     The AO, its medium chosen (from_net, from_stage).
 * @param size   The bytes the source will deliver.
 * @param medium Where a file was found (kdrv_medium_t); read for a file only.
 * @return AppMgr_flashing, or AppMgr_idle when the transfer would not start.
 */
static QState transfer_start(AppMgr * const me, uint32_t size, uint8_t medium)
{
    bool const  file   = (!me->from_net) && (!me->from_stage);
    const char *from   = "the network";
    const char *what   = me->file;
    const char *into   = "the apps region";
    uint8_t     target = (uint8_t)KFW_TARGET_APP;

    if ( me->os_target )
    {
        into   = "the kodeOS slot";
        target = (uint8_t)KFW_TARGET_OS;
    }
    /* Not in bypass: there the destination was chosen when the request
     * arrived and must not be second-guessed here. */
    if ( !me->bypass )
    {
        if ( me->os_target )
        {
            me->sink = kdrv_slot_sink();
        }
        else
        {
            me->sink = kdrv_apps_sink();
        }
    }
    if ( file && ((uint8_t)KDRV_MEDIUM_SD == medium) )
    {
        me->origin = (uint8_t)APPMGR_ORIGIN_CARD;
    }
    me->rd_card  = file && ((uint8_t)KDRV_MEDIUM_SD == medium);
    me->rd_again = 0U;
    me->rd_off   = 0U;
    me->stage_at = 0U;     /* every pass reads the held image from its first byte */
    if ( xfer_begin(me, target, size) != KODE_OK )
    {
        flash_fail(me, "cannot start a transfer", KFAIL_WRITE);
        return Q_TRAN(&AppMgr_idle);
    }
    appmgr_inst_taken();   /* its record goes out before the verdict */
    if ( me->os_target || me->bypass )
    {
        /* The slot and the mailbox are planned by nobody: the file is open
         * and the write has begun. An app's verdict waits for its plan, at
         * the first chunk (consume_chunk()). */
        req_settle(me, APP_REQ_TAKEN);
    }

    me->writing     = true;
    me->pacing      = false;
    me->to_return   = 0U;

    /* Announce the start, not just the first percent. Subscribers use this
     * to know a write is happening at all - it is what raises the Opening
     * sheet and the LED's pulse - and the medium has not delivered a byte
     * yet. The console's road announces at its ready (AppMgr_receiving). */
    me->total       = (size_t)size;
    me->written     = 0U;
    me->next_report = APPMGR_PROGRESS;
    progress_publish(me, progress_pct(me));   /* a restart resumes where the
                                               * copies left the bar */
    /* The source's size and not the image's, and no offset: with a container
     * neither is known until the header is parsed, and appmgr_place() logs
     * the real ones the moment they are. Naming a number here that the next
     * line might contradict is worse than naming none. */
    if ( me->from_stage )
    {
        from = "the copy held in memory";
    }
    else if ( file )
    {
        from = kdrv_storage_mount_point((kdrv_medium_t)medium);
    }
    else
    {
        /* a URL: the network */
    }
    if ( '\0' == what[0] )
    {
        what = me->project;   /* a stream has no file name */
    }
    KLOG_N(TAG, "writing %s from %s (%u bytes on the medium) into %s",
           what, from, (unsigned)size, into);

    /* Prime both buffers: from here on one is being written to flash while
     * the other is being filled from the medium. */
    medium_read(me);
    medium_read(me);
    return Q_TRAN(&AppMgr_flashing);
}

/**
 * @brief Nothing in flight: installs, runs, erases, listings and the other requests.
 *
 * @param me The AO.
 * @param e  The event.
 * @return The QP status.
 */
static QState AppMgr_idle(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            /* What an install, an erase or an eviction removed is known no
             * more; what is left to copy starts after the wait. */
            if ( NULL != me->bk )
            {
                appmgr_backup_prune(&me->bk->table, kdrv_apps_dir());
            }
            backup_schedule(me);
            if ( 0U < me->hold_left )
            {
                /* A fetch that announced an install ended on the way here. */
                (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            }
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            backup_stop(me);
            /* Whatever else takes this AO out of idle - a question about the
             * card, an adoption - is not the install the card waited for:
             * one that was took the card over below. The requests that
             * publish on their way in end the hold in their own case. */
            hold_end(me);
            status = Q_HANDLED();
            break;
        }
        case APP_BACKUP_TMO_SIG: {
            /* The wait is over and nothing came: see to the copies. */
            if ( backup_tick(me) && backup_wanted(me) )
            {
                status = Q_TRAN(&AppMgr_backing);
            }
            else
            {
                status = Q_HANDLED();
            }
            break;
        }
        case STORAGE_CARD_SIG: {
            backup_card(me, Q_EVT_CAST(StorageCardEvt));
            if ( (NULL == me->bk) || (!me->bk->on) )
            {
                backup_schedule(me);
                status = Q_HANDLED();
            }
            else if ( me->bk->nocard )
            {
                /* The card went with an app in hand: its copy is given up. */
                status = Q_TRAN(&AppMgr_idle);
            }
            else
            {
                status = Q_HANDLED();
            }
            break;
        }
        case APP_RECV_REQ_SIG: {
            AppRecvReqEvt const * const req = Q_EVT_CAST(AppRecvReqEvt);
            bool const to_os      = ((uint8_t)KFW_TARGET_OS == req->dst);
            bool const to_pending =
                ((uint8_t)KODE_FLASH_DST_PENDING == req->dst);

            /* A terminal install announces itself at its ready, not before:
             * it raises its own card there, and one it took over would have
             * nobody to end it if the wire were refused. */
            hold_end(me);
            if ( NULL == me->chunk )
            {
                KLOG_E(TAG, "install failed: no chunk buffer (see the boot)");
                QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
                status = Q_HANDLED();
                break;
            }
            /* The sanity checks are the destination's: the region has to
             * exist and fit the image, and so does the slot. Refused here,
             * before the console is armed, so a transfer that cannot end
             * well never takes the wire. The mailbox's own size is its
             * sink's to check, when it opens. */
            if ( (!to_os) && (!to_pending)
                && ((uint8_t)KFW_TARGET_APP != req->dst) )
            {
                KLOG_E(TAG, "install failed: the coprocessor is AO_Radio's, "
                            "not this AO's");
                QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
                status = Q_HANDLED();
                break;
            }
            if ( to_os )
            {
                if ( !kdrv_slot_present() )
                {
                    KLOG_E(TAG, "install dst=os failed: no kodeOS OTA slot "
                                "in the partition table");
                    QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
                    status = Q_HANDLED();
                    break;
                }
                if ( (0U == req->size) || (kdrv_slot_size() < req->size) )
                {
                    KLOG_E(TAG, "install dst=os failed: %lu bytes will not "
                                "fit the slot", (unsigned long)req->size);
                    QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
                    status = Q_HANDLED();
                    break;
                }
            }
            else if ( to_pending )
            {
                /* Nothing to check before the wire: see above. */
            }
            else
            {
                if ( !kdrv_apps_present() )
                {
                    KLOG_E(TAG, "install failed: no apps region in the "
                                "partition table");
                    QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
                    status = Q_HANDLED();
                    break;
                }
                if ( (0U == req->size) || (kdrv_apps_region_size() < req->size) )
                {
                    KLOG_E(TAG, "install failed: %lu bytes will not fit the "
                                "region", (unsigned long)req->size);
                    QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
                    status = Q_HANDLED();
                    break;
                }
                /* A stream cannot be stopped at its plan once the host
                 * sends: the plan it will make when the wire is taken is made
                 * here first, and an app it evicts with no copy yet holds the
                 * stream back before the console is armed. The app is copied
                 * at once, and the request comes back by itself. */
                kapps_plan_t plan;
                kapps_dir_t  dir = *kdrv_apps_dir();
                if ( (kdrv_apps_plan(&dir, kdrv_apps_region_size(), req->size,
                                     replacing_idx(&dir, req->name),
                                     backup_copied(me, &dir), &plan) == KODE_OK)
                    && backup_blocks(me, &dir, &plan) )
                {
                    status = copy_hold_stream(me, req);
                    break;
                }
            }

            xfer_reset(me);   /* a leaked bypass from a failed park must not
                               * make this install skip the decoder */
            me->origin   = (uint8_t)APPMGR_ORIGIN_CONSOLE;
            me->recv_src = req->src;
            keep_clear(me);
            me->os_target  = to_os;
            me->total      = req->size;
            me->recv_size  = req->size;
            me->written    = 0U;
            (void)snprintf(me->recv_name, sizeof(me->recv_name), "%s",
                           req->name);
            /* What the reports call it until the image says so itself. */
            (void)snprintf(me->project, sizeof(me->project), "%s", req->name);
            /* The ready publishes 0 % and the reports count on from there.
             * A stream has no file name, and one left over from the last
             * write would name a stranger on the card. */
            me->next_report = APPMGR_PROGRESS;
            me->reported    = 0U;
            me->file[0]     = '\0';
            /* The slot has no launch of its own: AO_Boot's switch is it.
             * The mailbox has none at all: what is parked there is still a
             * container, installed only by `install src="pending"`. */
            me->launch     = false;
            if ( (!to_os) && (!to_pending) )
            {
                me->launch = req->launch;
            }
            if ( to_pending )
            {
                me->bypass = true;
                me->sink   = kdrv_apps_pending_sink();
            }
            me->writing    = false;
            me->recv_ok    = true;
            me->recv_crc   = KHAL_CRC32_INIT;
            me->recv_want  = req->crc32;
            me->recv_fill  = 0U;
            me->recv_wire  = 0U;

            /* Arm the console first, before making room in the region: an
             * erase freezes the reader task, and an arming inside that freeze
             * cannot tell the command's newline from the payload's first byte.
             * AO_Log owns the console device; ask it. */
            ConsoleRawReqEvt *raw = Q_NEW_X(ConsoleRawReqEvt, 0U, CONSOLE_RAW_REQ_SIG);
            if ( NULL == raw )
            {
                KLOG_E(TAG, "install failed: out of events arming the console");
                QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
                status = Q_HANDLED();
                break;
            }
            raw->size = req->size;
            raw->who  = &me->super;
            raw->src  = req->src;
            /* The record reaches AO_Log before the request that turns the
             * console raw. */
            appmgr_inst_prepare((uint8_t)KFW_SRC_SERIAL, req->dst, req->src);
            appmgr_inst_taken();
            appmgr_inst_named(req->name);   /* the host read it from the image */
            QACTIVE_POST(AO_Log, &raw->super, &me->super);
            status = Q_TRAN(&AppMgr_receiving);
            break;
        }
        case FLASH_REQ_SIG: {
            /* The general form the two verbs above are special cases of.
             * Both axes arrive in the event instead of being implied by the
             * signal, which is the whole point - but the conversation with
             * AO_Storage from here on is the same one, because it always
             * was: only the destination ever differed. */
            FlashReqEvt const * const req = Q_EVT_CAST(FlashReqEvt);

            xfer_reset(me);
            me->recv_src = (uint8_t)KODE_LOG_SRC_NONE;   /* no stream: no link to drain */
            /* A restart goes on with its install: after the round of the
             * CRCs, the read-through, or the copy the install waited for. */
            if ( !me->keep_round && !me->verify_restart )
            {
                keep_clear(me);
                me->keep_req = *req;   /* what a restart would send again */
                appmgr_inst_prepare(req->src_kind, req->dst_kind, req->asker_src);
            }
            me->verify_restart = false;
            me->req_who = req->who;    /* owed a verdict, settled below or in AppMgr_opening */
            me->origin = (uint8_t)APPMGR_ORIGIN_FILE;
            if ( (uint8_t)KFW_SRC_HTTP == req->src_kind )
            {
                me->origin = (uint8_t)APPMGR_ORIGIN_NET;
            }

            /* src=pending is the boot-time adoption with the destination
             * typed out instead of read from the intent sector. Same copy,
             * same verification, same consume-on-success; only the boot
             * after it is the request's `run` (adopt_finish()). */
            if ( (uint8_t)KFW_SRC_PENDING == req->src_kind )
            {
                if ( (uint8_t)KODE_FLASH_DST_STORAGE == req->dst_kind )
                {
                    KLOG_E(TAG, "dst=storage takes a file, not the mailbox");
                    req_settle(me, APP_REQ_REFUSED);
                    status = Q_HANDLED();
                    break;
                }
                if ( (uint8_t)KFW_TARGET_C5 == req->dst_kind )
                {
                    KLOG_E(TAG, "dst=c5 belongs to AO_Radio; the console routes it there");
                    req_settle(me, APP_REQ_REFUSED);
                    status = Q_HANDLED();
                    break;
                }
                if ( !kdrv_apps_pending_present(NULL, NULL) )
                {
                    /* Said here, where the asker can be told: the adoption
                     * would find the same and could only log it. */
                    KLOG_W(TAG, "the mailbox is empty: nothing to install");
                    req_settle(me, APP_REQ_EMPTY);
                    status = Q_HANDLED();
                    break;
                }
                if ( ((uint8_t)KFW_TARGET_APP == req->dst_kind) && pending_refuse(me) )
                {
                    req_settle(me, APP_REQ_REFUSED);
                    status = Q_HANDLED();
                    break;
                }
                me->os_target  = ((uint8_t)KFW_TARGET_OS == req->dst_kind);
                me->dst_forced = true;
                me->adopt_run  = req->launch;
                static const QEvt adopt = QEVT_INITIALIZER(APP_ADOPT_SIG);
                QACTIVE_POST(&me->super, &adopt, &me->super);
                req_settle(me, APP_REQ_TAKEN);
                status = Q_HANDLED();
                break;
            }

            me->from_net = ((uint8_t)KFW_SRC_HTTP == req->src_kind);
            if ( !me->from_net
                && ((uint8_t)KFW_SRC_FS != req->src_kind)
                && ((uint8_t)KFW_SRC_SD != req->src_kind) )
            {
                KLOG_E(TAG, "that source is not wired up yet");
                req_settle(me, APP_REQ_REFUSED);
                status = Q_HANDLED();
                break;
            }
#if !CONFIG_KODEOS_NET
            if ( me->from_net )
            {
                KLOG_E(TAG, "this firmware has no network services");
                req_settle(me, APP_REQ_REFUSED);
                status = Q_HANDLED();
                break;
            }
#endif

            /* dst=pending: park what arrives, container and all, without
             * decoding it. Reading it back is what checks it. */
            if ( (uint8_t)KODE_FLASH_DST_PENDING == req->dst_kind )
            {
                me->os_target = false;
                me->bypass    = true;
                me->launch    = false;
                me->sink      = kdrv_apps_pending_sink();
            }
            else if ( (uint8_t)KODE_FLASH_DST_STORAGE == req->dst_kind )
            {
                /* The file goes into the partition as it is, like the
                 * mailbox's park: the sink checks the size, takes the FAT
                 * and reads the partition back when it ends. */
                me->os_target = false;
                me->bypass    = true;
                me->launch    = false;
                me->sink      = kdrv_apps_storage_sink();
            }
            else if ( (uint8_t)KFW_TARGET_OS == req->dst_kind )
            {
                if ( !kdrv_slot_present() )
                {
                    flash_fail(me, "no kodeOS OTA slot in the partition table",
                               KFAIL_WRITE);
                    status = Q_HANDLED();
                    break;
                }
                me->os_target = true;
                me->launch    = false;  /* boot_os_switch_request() launches */
            }
            else if ( (uint8_t)KFW_TARGET_APP == req->dst_kind )
            {
                if ( !kdrv_apps_present() )
                {
                    flash_fail(me, "no apps region in the partition table",
                               KFAIL_WRITE);
                    status = Q_HANDLED();
                    break;
                }
                me->os_target = false;
                me->launch    = req->launch;
            }
            else
            {
                /* Only reachable from kode_sys_flash() or a stale caller: the
                 * console routes dst=c5 straight to AO_Radio. */
                KLOG_E(TAG, "the coprocessor is AO_Radio's, not this AO's");
                req_settle(me, APP_REQ_REFUSED);
                status = Q_HANDLED();
                break;
            }
            /* A file's name is not its project's, nor is a URL's: the
             * reports name none until the first chunk is read. */
            me->project[0] = '\0';
            /* A URL fits KODE_FLASH_SRC_MAX and travels whole; me->file
             * only names it. A file name has to fit me->file, which is the
             * shorter of the two. Refuse rather than truncate: a silently
             * shortened name would look for the wrong file and report it
             * missing. */
            if ( me->from_net )
            {
                url_label(me->file, sizeof(me->file), req->src);
            }
            else if ( strlen(req->src) >= sizeof(me->file) )
            {
                KLOG_E(TAG, "'%s' is longer than a file name may be (%u)",
                       req->src, (unsigned)(sizeof(me->file) - 1U));
                req_settle(me, APP_REQ_REFUSED);
                status = Q_HANDLED();
                break;
            }
            else
            {
                /* The precision is what tells the compiler the bound the
                 * check above already guarantees; without it
                 * -Wformat-truncation cannot see that these two buffers
                 * differ in size on purpose. */
                (void)snprintf(me->file, sizeof(me->file), "%.*s",
                               (int)(sizeof(me->file) - 1U), req->src);
            }
            if ( NULL != me->stage )
            {
                /* A restart of an install whose image is held whole: it reads
                 * that copy, and a URL is not downloaded again. A fresh
                 * request finds none: keep_clear() above let it go. */
                me->from_net   = false;
                me->from_stage = true;
                status = transfer_start(me, me->stage_len, (uint8_t)KDRV_MEDIUM_COUNT);
                break;
            }
            /* Never true without CONFIG_KODEOS_NET (refused above), but the
             * guard stays: without it the call does not link. */
#if CONFIG_KODEOS_NET
            if ( me->from_net )
            {
                if ( !me->keep_round )
                {
                    me->total       = 0U;
                    me->written     = 0U;
                    me->reported    = 0U;
                    me->next_report = APPMGR_PROGRESS;
                }
                /* The card and the LED from this moment, not from the first
                 * byte: DNS, TLS and the headers come before it. */
                progress_publish(me, progress_pct(me));
                net_stream_open_request(req->src, &me->super);
                me->net_held = true;
                /* The download's own failures are asynchronous: the verdict
                 * is that it has begun, not that it will end well. */
                appmgr_inst_taken();   /* its record goes out before the verdict */
                req_settle(me, APP_REQ_TAKEN);
            }
            else
            {
                storage_open_request(me->file, &me->super);
            }
#else
            storage_open_request(me->file, &me->super);
#endif
            status = Q_TRAN(&AppMgr_opening);
            break;
        }
        case STORAGE_PATH_RSP_SIG:
        case STORAGE_WRITE_RSP_SIG: {
            /* Only a late answer to a copy given up on reaches this state:
             * settle what it owes, or the next round would take it. */
            (void)keep_owed_answer(me, e);
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PLAN_RSP_SIG: {
            /* Only a late answer about files given up on reaches this state:
             * spent here, or the next install's question would take it. */
            (void)files_owed_answer(me, Q_EVT_CAST(AppFilesPlanRspEvt));
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PUT_RSP_SIG: {
            /* Likewise for the put of files given up on. */
            (void)put_owed_answer(me, Q_EVT_CAST(AppFilesPutRspEvt));
            status = Q_HANDLED();
            break;
        }
        case APP_RUN_REQ_SIG: {
            AppFlashEvt const * const req = Q_EVT_CAST(AppFlashEvt);
            kapps_dir_t const *d = kdrv_apps_dir();
            int const idx = appmgr_find_idx(d, req->file);

            hold_end(me);   /* before anything this request publishes */
            if ( 0 > idx )
            {
                KLOG_E(TAG, "'%s' is not installed - `app list` knows what is",
                       req->file);
                req_verdict(req->who, APP_REQ_MISSING);
            }
            else
            {
                req_verdict(req->who, APP_REQ_TAKEN);   /* before the board resets */
                boot_app_run_request(d->e[idx].offset, d->e[idx].size,
                                     KBOOT_RUN_ONCE);
            }                                          /* AO_Boot resets */
            status = Q_HANDLED();
            break;
        }
        case APP_ERASE_REQ_SIG: {
            hold_end(me);   /* before anything this request publishes */
            status = erase_begin(me, Q_EVT_CAST(AppFlashEvt));
            break;
        }
        case APPDATA_GET_REQ_SIG: {
            /* Another fetch is another app's, and raises its own card: the
             * held one ends first, or the new 0 % would reach the glass
             * under the old face and the done after it would close it. */
            hold_end(me);
            status = get_begin(me, Q_EVT_CAST(AppDataGetReqEvt));
            break;
        }
        case APP_FIND_REQ_SIG: {
            status = find_ask(me, e);
            break;
        }
        case APP_KEEP_ONLY_REQ_SIG: {
            hold_end(me);   /* before anything this request publishes */
            status = keep_only_ask(me, e);
            break;
        }
        case APP_CAT_REQ_SIG: {
            AppCatReqEvt const * const r = Q_EVT_CAST(AppCatReqEvt);
            /* One synchronous NVS write of 12 + 96 bytes per row, made here
             * because the table has one writer. Measured at a few ms for 1-3
             * rows; a full table and NVS page compaction are not measured. If
             * it ever stalls, pace it as a self-posted step. */
            kode_status_t const st = r->clear
                                     ? kapp_cat_clear(r->project)
                                     : kapp_cat_set(r->project, r->cats);
            AppCatRspEvt *rsp = Q_NEW_X(AppCatRspEvt, 0U, APP_CAT_RSP_SIG);
            if ( NULL != rsp )
            {
                rsp->status = (uint8_t)st;
                QACTIVE_PUBLISH(&rsp->super, &me->super);
            }
            else
            {
                KLOG_W(TAG, "out of events; app_cat answer dropped "
                            "(the console's watchdog will time it out)");
            }
            status = Q_HANDLED();
            break;
        }
        case APP_LIST_REQ_SIG: {
            app_list_page(Q_EVT_CAST(AppListReqEvt));
            status = Q_HANDLED();
            break;
        }
        case APP_EVICT_REQ_SIG: {
            status = evict_ask(me, e);
            break;
        }
        case APP_ADOPT_SIG: {
            if ( NULL == me->chunk )
            {
                KLOG_E(TAG, "no chunk buffer (see the boot); mailbox left intact");
                keep_clear(me);
                status = Q_HANDLED();
                break;
            }
            /* Ask again rather than trust the img_len AppMgr_initial saw -
             * the truth may have changed (nothing else writes the mailbox
             * between boot and here, but "trust the driver, not a stale
             * local" costs nothing). */
            uint32_t img_len     = 0U;
            uint32_t decoded_len = 0U;
            if ( !kdrv_apps_pending_present(&img_len, &decoded_len) )
            {
                /* Gone, or the driver just found it broken and consumed it,
                 * and then it said why. An empty one says nothing by itself:
                 * every boot looks, so only an install that was asked for is
                 * told there was nothing to install. What the request set is
                 * dropped with it, or the next adoption would take it. */
                if ( me->dst_forced )
                {
                    KLOG_W(TAG, "the mailbox is empty: nothing to install");
                }
                me->dst_forced = false;
                me->adopt_run  = false;
                keep_clear(me);
                status = Q_HANDLED();
                break;
            }
            /* A round that is running, or an answer about the files, was
             * had by this adoption's first pass, which asked for it again;
             * any other is somebody else's and over. */
            if ( !me->keep_round && !me->verify_restart )
            {
                keep_clear(me);
            }
            me->verify_restart = false;
            me->origin = (uint8_t)APPMGR_ORIGIN_MAILBOX;

            /* The host tool's own signal, not a guess from the image's
             * bytes: KAPPS_PENDING_INTENT_OFF, written separately, before
             * the image (see kapps_fmt.h and the design doc). Absent or
             * anything else there: adopt as an app, today's default. */
            if ( !me->dst_forced )
            {
                me->os_target = kdrv_apps_pending_os_intent();
            }
            me->keep_forced = me->dst_forced;   /* a restart asks the same again */
            me->dst_forced  = false;

            if ( me->os_target )
            {
                /* No plan, no evictions, no directory: the slot holds
                 * exactly one image, same as the slot's own path -
                 * mirrors AppMgr_opening's STORAGE_OPEN_RSP_SIG branch. */
                if ( !kdrv_slot_present() )
                {
                    KLOG_E(TAG, "mailbox flagged as a kodeOS OTA candidate "
                                "but no inactive slot exists in the "
                                "partition table; discarding");
                    (void)kdrv_apps_pending_consume();
                    me->os_target = false;
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
                if ( kdrv_slot_size() < img_len )
                {
                    KLOG_E(TAG, "mailbox image (%lu bytes) will not fit the "
                                "kodeOS slot (%lu bytes); discarding",
                                (unsigned long)img_len,
                                (unsigned long)kdrv_slot_size());
                    (void)kdrv_apps_pending_consume();
                    me->os_target = false;
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
                me->sink = kdrv_slot_sink();
                if ( xfer_begin(me, (uint8_t)KFW_TARGET_OS, img_len) != KODE_OK )
                {
                    KLOG_E(TAG, "cannot open the kodeOS slot for writing; "
                                "mailbox left intact");
                    me->os_target = false;
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
            }
            else
            {
                /* Same plan/evict/compact/commit block STORAGE_OPEN_RSP_SIG
                 * runs in AppMgr_opening - the mailbox needs the identical
                 * room to be made for it. */
                kapps_plan_t plan;
                kapps_dir_t  dir = *kdrv_apps_dir();      /* work on a copy */
                /* Planned for the decoded image, the length the decoder's
                 * own appmgr_place() plans with on the first chunk: a
                 * deflated container holds fewer bytes than it places, and a
                 * plan made for the smaller number would leave victims for
                 * the decoder's plan to name after the round was over. The
                 * copy loop below still runs over what the mailbox holds. */
                char project[KDRV_SLOT_PROJECT_MAX];
                pending_project(me, project, sizeof(project));
                /* A kodeOS parked for `install src="pending" dst=os`, met by the
                 * boot first: as an app it would restart the board for ever, its
                 * request being sticky. It waits where it is. */
                if ( own_refuse(me, project) )
                {
                    KLOG_W(TAG, "the mailbox keeps it: install src=\"pending\" dst=os");
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
                /* Where its files go is asked before the plan: an answer that
                 * they fit nowhere costs no app. */
                uint32_t      fl_len   = 0U;
                uint8_t       fl_count = 0U;
                kfw_fl_dest_t fl_dest  = KFW_FL_DEST_AUTO;
                kode_status_t const fst = kdrv_apps_pending_files(&fl_len, &fl_count,
                                                                  &fl_dest);
                if ( KODE_OK != fst )
                {
                    if ( KODE_ERROR == fst )
                    {
                        KLOG_E(TAG, "the mailbox's files block is not sound; "
                                    "discarded (no app evicted)");
                    }
                    else
                    {
                        KLOG_E(TAG, "the mailbox's files block cannot be read; "
                                    "mailbox left intact");
                    }
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
                if ( files_defer(me, project, fl_len, fl_count, fl_dest) )
                {
                    KLOG_I(TAG, "AO_Storage is asked where the files of '%s' go "
                                "before the mailbox is adopted", me->files_project);
                    status = files_ask(me, false);
                    break;
                }
                /* The mailbox has no read-through: a package with files has
                 * its image's name read through the gate first, so one whose
                 * files are named for another app is refused before the plan
                 * commits anything. */
                if ( (0U < me->files_len) && !me->name_read )
                {
                    if ( verify_begin(me, img_len) != KODE_OK )
                    {
                        KLOG_E(TAG, "the decoder is busy; the mailbox's name is "
                                    "not read (mailbox left intact)");
                        keep_clear(me);
                        status = Q_HANDLED();
                        break;
                    }
                    me->name_pass = true;
                    me->bypass    = false;
                    me->total     = img_len;
                    me->written   = 0U;
                    me->src_len   = img_len;
                    me->consumed  = 0U;
                    (void)QTimeEvt_rearm(&me->pacer, APPMGR_CHUNK_GAP_TICKS);
                    status = Q_TRAN(&AppMgr_adopting);
                    break;
                }
                if ( kdrv_apps_plan(&dir, kdrv_apps_region_size(), decoded_len,
                                   replacing_idx(&dir, project),
                                   backup_copied(me, &dir), &plan)
                    != KODE_OK )
                {
                    KLOG_E(TAG, "mailbox image (%lu bytes) will not fit the "
                                "region even after evicting everything",
                                (unsigned long)decoded_len);
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
                if ( 0U < plan.evict_count )
                {
                    /* Eviction is about to delete a live app, and a torn
                     * upload only fails the full verify, which runs after the
                     * copy. Verify the mailbox in place first. Without
                     * eviction the post-copy verify is enough. */
                    if ( kdrv_apps_pending_verify() != KODE_OK )
                    {
                        KLOG_E(TAG, "mailbox image does not verify; discarding "
                                    "it (no app evicted)");
                        (void)kdrv_apps_pending_consume();
                        keep_clear(me);
                        status = Q_HANDLED();
                        break;
                    }
                }
                if ( backup_blocks(me, &dir, &plan) )
                {
                    adopt_wait(me);
                    if ( !me->bk->on )
                    {
                        backup_schedule(me);
                    }
                    status = Q_HANDLED();
                    break;
                }
                /* The image is known good (or nothing is evicted): take the
                 * CRC of the victims, then come back here from the top. The
                 * mailbox is a partition, so there is no medium to close. */
                if ( keep_defer(me, &dir, &plan) )
                {
                    keep_say(me, "adopting the mailbox");
                    keep_pause(me);
                    status = Q_TRAN(&AppMgr_keeping);
                    break;
                }
                if ( !plan_commit(me, &dir, &plan) )
                {
                    KLOG_E(TAG, "cannot update the directory; mailbox left intact");
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
                me->sink            = kdrv_apps_sink();
                me->sink_ctx.offset = plan.offset;
                if ( xfer_begin(me, (uint8_t)KFW_TARGET_APP, img_len) != KODE_OK )
                {
                    KLOG_E(TAG, "cannot open the region for writing; mailbox left intact");
                    keep_clear(me);
                    status = Q_HANDLED();
                    break;
                }
            }
            me->total      = img_len;   /* replaced by appmgr_place() for a
                                         * container, which knows better */
            me->written    = 0U;
            me->src_len    = img_len;
            me->consumed   = 0U;
            /* rearm, not armX: a heartbeat queued behind the last copy's
             * answer can reach the adopting state after this armed the
             * pacer, and armX on an armed timer asserts. */
            (void)QTimeEvt_rearm(&me->pacer, APPMGR_CHUNK_GAP_TICKS);
            status = Q_TRAN(&AppMgr_adopting);
            break;
        }
        case APP_BEAT_SIG: {
            /* Only the held card's: a beat queued behind another state's
             * last disarm has nothing to say here. Each beat says the card
             * again, and the last one of its wait ends it. */
            if ( 1U == me->hold_left )
            {
                KLOG_W(TAG, "the install '%s' was fetched for did not come; "
                            "its card ends", me->project);
                hold_end(me);
            }
            else if ( 1U < me->hold_left )
            {
                --me->hold_left;
                progress_publish(me, 0U);
                (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            }
            else
            {
                /* No card is held. */
            }
            status = Q_HANDLED();
            break;
        }
#if CONFIG_KODE_LOWPOWER
        case LOWPOWER_ROUND_SIG: {
            /* Idle: no image is being written, kept, received or launched;
             * a card waiting for its install is the one thing that refuses
             * the round. Otherwise the copies make way for the rest. */
            const LowPowerRoundEvt * const r = Q_EVT_CAST(LowPowerRoundEvt);

            if ( 0U < me->hold_left )
            {
                lowpower_ready(me->lp_who, r->round, true, "install announced");
            }
            else
            {
                backup_round(me, r);
            }
            status = Q_HANDLED();
            break;
        }
        case LOWPOWER_STATE_SIG: {
            backup_lp_state(me, Q_EVT_CAST(LowPowerStateEvt));
            status = Q_HANDLED();
            break;
        }
#endif
        default: {
            status = Q_SUPER(&QHsm_top);
            if ( inst_event(me, e) )
            {
                status = Q_HANDLED();
            }
            break;
        }
    }
    /* A stream a copy held back said its 0 % while it waited: one refused
     * on its way back to the wire has that card to end. */
    if ( ((QSignal)APP_RECV_REQ_SIG == e->sig) && (Q_RET_TRAN != status) )
    {
        copy_card_end(me);
    }
    /* The card a fetch kept up is the next install's from a medium or a URL,
     * and only one that begins takes it over; one refused before it began
     * ends it here, where the refusal is known, rather than at the deadline. */
    if ( (0U < me->hold_left) && ((QSignal)FLASH_REQ_SIG == e->sig) )
    {
        if ( Q_RET_TRAN == status )
        {
            hold_release(me);
        }
        else
        {
            hold_end(me);
        }
    }
    return status;
}

/** Waiting for AO_Storage to say whether the file is there. */
static QState AppMgr_opening(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->idle, APPMGR_OPEN_TICKS, 0U);
            if ( me->from_net )
            {
                (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            }
            status = Q_HANDLED();
            break;
        }
        case APP_BEAT_SIG: {
            if ( me->from_net )
            {
                beat_say(me);
            }
            status = Q_HANDLED();
            break;
        }
        case APP_CANCEL_REQ_SIG: {
            appmgr_inst_why(APPMGR_WHY_CANCELLED);
            flash_fail(me, "the person went back", KFAIL_WRITE);
            status = Q_TRAN(&AppMgr_idle);
            break;
        }
        case Q_EXIT_SIG: {
            QTimeEvt_disarm(&me->idle);
            (void)QTimeEvt_disarm(&me->beat);
            status = Q_HANDLED();
            break;
        }
        case APP_RECV_IDLE_SIG: {
            /* Shares the deadline timer with AppMgr_receiving, AppMgr_flashing
             * and the keep round: the states are mutually exclusive and each
             * disarms it on the way out. */
            KLOG_E(TAG, "'%s' was never answered; giving up on it", me->file);
            appmgr_inst_why(APPMGR_WHY_CUT);
            flash_fail(me, "the medium did not answer", KFAIL_WRITE);
            status = Q_TRAN(&AppMgr_idle);
            break;
        }
        case STORAGE_OPEN_RSP_SIG:
        case NET_STREAM_OPEN_RSP_SIG: {
            StorageOpenRspEvt const * const rsp = Q_EVT_CAST(StorageOpenRspEvt);
            if ( (uint8_t)KODE_OK != rsp->status )
            {
                me->net_held = false;            /* nothing was opened */
                if ( (uint8_t)KODE_ERROR == rsp->status )
                {
                    KLOG_E(TAG, me->from_net
                                ? "'%s' did not come back from the server"
                                : "'%s' is not on the SD card nor in the "
                                  "internal storage", me->file);
                    appmgr_inst_why(APPMGR_WHY_MISSING);
                    req_settle(me, APP_REQ_MISSING);   /* a URL's was settled when it opened */
                    flash_fail(me, me->from_net ? "the server said no"
                                                : "file not found",
                               KFAIL_WRITE);
                }
                else if ( (!me->from_net) && rsp->busy )
                {
                    /* AO_Storage has one file open, and it is someone else's
                     * (a scene the face streams, a copy to the card): the
                     * file may well be there, the handle is not free yet.
                     * Its asker may ask again. */
                    KLOG_W(TAG, "'%s' cannot open yet: the storage has another "
                                "file open", me->file);
                    appmgr_inst_why(APPMGR_WHY_BUSY);
                    flash_fail(me, "the storage is busy with another file", KFAIL_BUSY);
                }
                else if ( me->from_net
                          && (((uint8_t)KODE_DENIED == rsp->status)
                              || ((uint8_t)KODE_NO_RESOURCES == rsp->status)) )
                {
                    /* AO_Net has one download, and it is someone else's: an
                     * app's file or GET. */
                    KLOG_E(TAG, "'%s' cannot start: the network is busy with "
                                "another download", me->file);
                    appmgr_inst_why(APPMGR_WHY_BUSY);
                    flash_fail(me, "the network is busy", KFAIL_WRITE);
                }
                else
                {
                    /* Found but unusable - AO_Storage already logged what was
                     * wrong with it, and repeating "not found" would
                     * contradict it. */
                    flash_fail(me, "unusable file", KFAIL_WRITE);
                }
                status = Q_TRAN(&AppMgr_idle);
                break;
            }
            status = transfer_start(me, rsp->size, rsp->medium);
            break;
        }
        /* A request arriving now would interleave with the one in flight. */
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy opening '%s'; request ignored", me->file);
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy opening '%s'; app_cat request denied", me->file);
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/* ---- The CRC of the victims, before the install evicts them -------------------
 * The install is stopped at its plan, the CRC of each extent it would evict
 * is taken a piece a step, and it starts again from the top: why, and for
 * which sources, is the block comment on AppMgr's keep fields.
 */

/** @brief Abandon the transfer in hand, before anything was committed. */
static void keep_pause(AppMgr * const me)
{
    (void)QTimeEvt_disarm(&me->pacer);
    me->pacing    = false;
    me->to_return = 0U;
    if ( me->writing )
    {
        xfer_abort(me);
        me->writing = false;
    }
    me->written = 0U;
    if ( (uint8_t)APPMGR_ORIGIN_MAILBOX != me->origin )
    {
        medium_close(me);        /* from_net still says which medium */
    }
    me->keep_pending = false;
    me->keep_idx     = 0U;
}

static void install_again(AppMgr * const me);

/**
 * @brief Stop the install at its plan and open its source again, to read it through.
 *
 * Nothing was committed: the transfer is abandoned, the file or the download
 * closed and opened anew for AppMgr_verifying. A download is kept whole in
 * PSRAM as it is read.
 *
 * @param me The AO, with verify_pending set.
 * @return The state to go on in.
 */
static QState verify_start(AppMgr * const me)
{
    keep_pause(me);
    me->verify_pending = false;
    me->verify_opened  = false;
#if CONFIG_KODEOS_NET
    if ( me->from_net )
    {
        net_stream_open_request(me->keep_req.src, &me->super);
        me->net_held = true;
        return Q_TRAN(&AppMgr_verifying);
    }
#endif
    storage_open_request(me->file, &me->super);
    return Q_TRAN(&AppMgr_verifying);
}

/** @brief Start the same install again from the top; the round is done. */
static void keep_restart(AppMgr * const me)
{
    me->keep_round = true;
    if ( (uint8_t)APPMGR_ORIGIN_MAILBOX == me->origin )
    {
        static const QEvt adopt = QEVT_INITIALIZER(APP_ADOPT_SIG);
        me->dst_forced = me->keep_forced;
        me->os_target  = false;
        QACTIVE_POST_LIFO(&me->super, &adopt);
        return;
    }
    install_again(me);
}

/**
 * @brief Start the same install again from the top, ahead of any request
 *        already queued.
 *
 * LIFO: a request already queued must not run between what was done for the
 * install and the install it was done for. A failure to post ends the install.
 *
 * @param me The AO, whose keep_req is the request.
 */
static void install_again(AppMgr * const me)
{
    FlashReqEvt * const r = Q_NEW_X(FlashReqEvt, 0U, FLASH_REQ_SIG);
    if ( NULL == r )
    {
        flash_fail(me, "out of events to restart the install", KFAIL_WRITE);
        return;
    }
    r->src_kind = me->keep_req.src_kind;
    r->dst_kind = me->keep_req.dst_kind;
    r->launch   = me->keep_req.launch;
    r->who      = NULL;               /* the verdict was given with the first open */
    r->asker_src = me->keep_req.asker_src;
    (void)snprintf(r->src, sizeof(r->src), "%s", me->keep_req.src);
    QACTIVE_POST_LIFO(&me->super, &r->super);
}

/* ---- Where the package's files go, before anything is given up -------------
 * Why, and for which sources, is the block comment on AppMgr's files fields.
 */

/**
 * @brief Spend an answer owed to a question about the files given up on.
 *
 * Only an answer that carries the tag of the question given up on is spent:
 * one AO_Storage never sent leaves the next install's own answer alone, the
 * same app's included.
 *
 * @param me  The AO.
 * @param rsp An APPFILES_PLAN_RSP_SIG just in.
 * @return true when @p rsp was such a late answer, and is now spent.
 */
static bool files_owed_answer(AppMgr * const me, AppFilesPlanRspEvt const * const rsp)
{
    bool spent = false;

    if ( ((uint16_t)APPMGR_TAG_NONE != me->files_stale) && (rsp->tag == me->files_stale) )
    {
        me->files_stale = (uint16_t)APPMGR_TAG_NONE;
        spent = true;
    }
    return spent;
}

/**
 * @brief The next tag for a question about the files, plan or put; never
 *        APPMGR_TAG_NONE.
 * @param me The AO.
 * @return The tag.
 */
static uint16_t files_tag_next(AppMgr * const me)
{
    ++me->tag_last;
    if ( (uint16_t)APPMGR_TAG_NONE == me->tag_last )
    {
        ++me->tag_last;
    }
    return me->tag_last;
}

/**
 * @brief Post the question noted by files_defer() to AO_Storage.
 * @param me The AO.
 * @return What appfiles_plan_request() answered.
 */
static kode_status_t files_post(AppMgr * const me)
{
    me->files_tag = files_tag_next(me);

    kode_status_t const st = appfiles_plan_request(me->files_project, me->files_len,
                                                   me->files_count, me->files_dest,
                                                   &me->super, me->files_tag);

    me->files_out = (KODE_OK == st);
    return st;
}

/**
 * @brief What the glass is told of an install that ended over its files.
 * @param why The install record's cause.
 * @return KFAIL_BUSY for a busy AO_Storage, the files' own reason for room,
 *         a write or files that are not sound, KFAIL_WRITE for the rest.
 */
static kfail_t files_reason(appmgr_inst_why_t why)
{
    kfail_t reason = KFAIL_WRITE;

    if ( APPMGR_WHY_BUSY == why )
    {
        reason = KFAIL_BUSY;
    }
    else if ( APPMGR_WHY_FILES_ROOM == why )
    {
        reason = KFAIL_FILES_ROOM;
    }
    else if ( APPMGR_WHY_FILES_WRITE == why )
    {
        reason = KFAIL_FILES_WRITE;
    }
    else if ( (APPMGR_WHY_FILES_DAMAGED == why) || (APPMGR_WHY_CORRUPT == why) )
    {
        reason = KFAIL_FILES_DAMAGED;
    }
    else
    {
        /* a refusal, a silence or a cancel: the write's own reason */
    }
    return reason;
}

/**
 * @brief End the install over its files, with nothing given up.
 *
 * Nothing was planned or committed. A mailbox package is discarded when it is
 * at fault and left for the next boot when AO_Storage was not; any other
 * install ends as flash_fail() ends it.
 *
 * @param me      The AO.
 * @param why     The install record's cause; the glass is told files_reason()
 *                of it.
 * @param phrase  The log's phrase.
 * @param consume The mailbox is discarded.
 * @return AppMgr_idle.
 */
static QState files_fail(AppMgr * const me, appmgr_inst_why_t why,
                         const char *phrase, bool consume)
{
    appmgr_inst_why(why);
    if ( (uint8_t)APPMGR_ORIGIN_MAILBOX == me->origin )
    {
        if ( consume )
        {
            KLOG_E(TAG, "adoption failed: %s; mailbox discarded (no app evicted)",
                   phrase);
            (void)kdrv_apps_pending_consume();
        }
        else
        {
            KLOG_E(TAG, "adoption failed: %s; mailbox left intact (no app evicted)",
                   phrase);
        }
        appmgr_inst_failed((uint32_t)progress_pct(me));
        keep_clear(me);
        return Q_TRAN(&AppMgr_idle);
    }
    flash_fail(me, phrase, files_reason(why));
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief AO_Storage had no turn for the question: ask again after a pause, or
 *        end the install as busy once it has been asked often enough.
 * @param me The AO, in AppMgr_planning, no question out.
 * @return The QP status.
 */
static QState files_busy(AppMgr * const me)
{
    if ( APPMGR_FILES_PLAN_TRIES <= me->files_tries )
    {
        return files_fail(me, APPMGR_WHY_BUSY, "AO_Storage had no turn to say where "
                                               "the app's files go; ask again",
                          false);
    }
    ++me->files_tries;
    KLOG_N(TAG, "AO_Storage had no turn for the files of '%s'; asking again "
                "(%u of %u)", me->files_project, (unsigned)me->files_tries,
           (unsigned)APPMGR_FILES_PLAN_TRIES);
    (void)QTimeEvt_rearm(&me->idle, APPMGR_FILES_RETRY_TICKS);
    return Q_HANDLED();
}

/**
 * @brief Note whether the deadline of the state that hands over to
 *        AppMgr_planning or AppMgr_putting expired with its event still queued.
 * @param me   The AO.
 * @param live The deadline was armed and its expiry not yet dispatched: true
 *             from AppMgr_flashing, false from a state that does not arm it.
 */
static void idle_hand_over(AppMgr * const me, bool live)
{
    me->idle_stale = kqp_timer_stale(&me->idle, live);
}

/**
 * @brief Whether the deadline's expiry just dispatched is the one the state
 *        that handed over left queued; it is spent.
 * @param me The AO.
 * @return true when the expiry is not the waiting state's own.
 */
static bool idle_was_stale(AppMgr * const me)
{
    bool const stale = me->idle_stale;

    me->idle_stale = false;
    return stale;
}

/**
 * @brief Stop the install at its header and ask AO_Storage where its files go.
 *
 * The transfer was let go before the call (keep_pause()), or never began (the
 * mailbox).
 *
 * @param me   The AO, with the question noted by files_defer().
 * @param live The caller's deadline is armed (idle_hand_over()).
 * @return AppMgr_planning; AppMgr_idle when the question is refused.
 */
static QState files_ask(AppMgr * const me, bool live)
{
    me->files_pending = false;
    me->files_tries   = 0U;
    kode_status_t const st = files_post(me);
    if ( KODE_DENIED == st )
    {
        return files_fail(me, APPMGR_WHY_OTHER, "AO_Storage refused the question "
                                                "about the app's files", true);
    }
    if ( KODE_OK != st )
    {
        me->files_tries = 1U;    /* no event to ask with: the pause counts as a try */
    }
    idle_hand_over(me, live);
    return Q_TRAN(&AppMgr_planning);
}

/**
 * @brief The files have somewhere to go: start the install again from the top.
 *
 * The mailbox is adopted again, a terminal's held image written again from
 * `stage`, any other source asked for again; verify_restart keeps the answer.
 *
 * @param me The AO, its answer in files_medium.
 * @return The QP status.
 */
static QState files_resume(AppMgr * const me)
{
    if ( (uint8_t)APPMGR_ORIGIN_MAILBOX == me->origin )
    {
        static const QEvt adopt = QEVT_INITIALIZER(APP_ADOPT_SIG);

        me->verify_restart = true;
        me->dst_forced     = me->keep_forced;
        me->os_target      = false;
        QACTIVE_POST_LIFO(&me->super, &adopt);
        return Q_TRAN(&AppMgr_idle);
    }
    if ( (uint8_t)APPMGR_ORIGIN_CONSOLE == me->origin )
    {
        return transfer_start(me, me->stage_len, (uint8_t)KDRV_MEDIUM_COUNT);
    }
    me->verify_restart = true;
    install_again(me);           /* a failed post calls flash_fail() itself */
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief Judge AO_Storage's answer about the files.
 * @param me  The AO, in AppMgr_planning, the answer's question no longer out.
 * @param rsp The answer.
 * @return The QP status.
 */
static QState files_judge(AppMgr * const me, AppFilesPlanRspEvt const * const rsp)
{
    if ( KODE_OK == rsp->rc )
    {
        const char *where = "the internal memory";

        if ( APPDATA_MEDIUM_SD == rsp->medium )
        {
            where = "the card";
        }
        me->files_medium = rsp->medium;
        me->files_asked  = true;
        KLOG_N(TAG, "the files of '%s' go to %s", me->files_project, where);
        return files_resume(me);
    }
    if ( (KODE_DENIED == rsp->rc) && rsp->busy )
    {
        return files_busy(me);
    }
    if ( KODE_NO_RESOURCES == rsp->rc )
    {
        return files_fail(me, APPMGR_WHY_FILES_ROOM, "the app's files do not fit "
                                                     "anywhere they may go", true);
    }
    if ( KODE_ERROR == rsp->rc )
    {
        return files_fail(me, APPMGR_WHY_FILES_WRITE, "the memory the app's files "
                                                      "would go to cannot be used", true);
    }
    return files_fail(me, APPMGR_WHY_OTHER, "AO_Storage refused the question "
                                            "about the app's files", true);
}

/**
 * @brief Waiting for AO_Storage to say where the package's files go.
 *
 * Nothing was planned, evicted or committed. The answer has
 * APPMGR_FILES_PLAN_TICKS; a busy one is asked again APPMGR_FILES_PLAN_TRIES
 * times, APPMGR_FILES_RETRY_TICKS apart, on the same timer. An answer given up
 * on is owed (files_stale) and spent when it comes, wherever the AO is. Every
 * other request is refused as busy.
 *
 * @param me The AO.
 * @param e  The event.
 * @return The QP status.
 */
static QState AppMgr_planning(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            uint32_t ticks = APPMGR_FILES_PLAN_TICKS;

            if ( !me->files_out )
            {
                ticks = APPMGR_FILES_RETRY_TICKS;
            }
            (void)QTimeEvt_rearm(&me->idle, ticks);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->idle);
            me->idle_stale = false;
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PLAN_RSP_SIG: {
            AppFilesPlanRspEvt const * const rsp = Q_EVT_CAST(AppFilesPlanRspEvt);

            status = Q_HANDLED();
            if ( files_owed_answer(me, rsp) )
            {
                /* the answer of a question given up on */
            }
            else if ( me->files_out && (rsp->tag == me->files_tag) )
            {
                me->files_out = false;
                status = files_judge(me, rsp);
            }
            else
            {
                KLOG_W(TAG, "an answer about the files of '%s' nobody asked for "
                            "is ignored", rsp->project);
            }
            break;
        }
        case APP_RECV_IDLE_SIG: {
            if ( idle_was_stale(me) )
            {
                status = Q_HANDLED();    /* the flashing's, not this wait's */
            }
            else if ( me->files_out )
            {
                me->files_stale = me->files_tag;    /* its answer may still come */
                me->files_out = false;
                status = files_fail(me, APPMGR_WHY_OTHER, "AO_Storage did not say "
                                                          "where the app's files go", false);
            }
            else
            {
                kode_status_t const st = files_post(me);

                status = Q_HANDLED();
                if ( KODE_OK == st )
                {
                    (void)QTimeEvt_rearm(&me->idle, APPMGR_FILES_PLAN_TICKS);
                }
                else if ( KODE_DENIED == st )
                {
                    status = files_fail(me, APPMGR_WHY_OTHER, "AO_Storage refused "
                                        "the question about the app's files", true);
                }
                else
                {
                    status = files_busy(me);
                }
            }
            break;
        }
        case APP_CANCEL_REQ_SIG: {
            if ( (uint8_t)APPMGR_ORIGIN_MAILBOX == me->origin )
            {
                status = Q_SUPER(&AppMgr_busy);   /* an adoption is nobody's to cancel */
                break;
            }
            if ( me->files_out )
            {
                me->files_stale = me->files_tag;
                me->files_out = false;
            }
            status = files_fail(me, APPMGR_WHY_CANCELLED, "the person went back", false);
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy asking where the files of '%s' go; request ignored",
                   me->files_project);
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy asking where the files of '%s' go; app_cat request "
                        "denied", me->files_project);
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/* ---- The files, written before the install is committed --------------------
 * Why is the block comment on AppMgr's put fields.
 */

/**
 * @brief Spend an answer owed to a put of files given up on.
 * @param me  The AO.
 * @param rsp An APPFILES_PUT_RSP_SIG just in.
 * @return true when @p rsp carries the tag of the put given up on, and is now
 *         spent.
 */
static bool put_owed_answer(AppMgr * const me, AppFilesPutRspEvt const * const rsp)
{
    bool spent = false;

    if ( ((uint16_t)APPMGR_TAG_NONE != me->put_stale) && (rsp->tag == me->put_stale) )
    {
        me->put_stale = (uint16_t)APPMGR_TAG_NONE;
        spent = true;
    }
    return spent;
}

/**
 * @brief End the install over its files, with nothing committed.
 *
 * The image's extent was never put in the directory, so its room is free
 * again; the apps its write never reached come back. A mailbox package is
 * consumed; any other install ends as flash_fail() ends it.
 *
 * @param me     The AO.
 * @param why    The install record's cause; the glass is told files_reason()
 *               of it.
 * @param phrase The log's phrase.
 */
static void put_fail(AppMgr * const me, appmgr_inst_why_t why, const char *phrase)
{
    me->put_on  = false;
    me->put_out = false;
    block_discard();         /* the app-data block nobody installs */
    appmgr_inst_why(why);
    if ( (uint8_t)TIDY_AFTER_ADOPT == me->put_after )
    {
        KLOG_E(TAG, "adoption failed: %s; mailbox discarded (nothing installed)",
               phrase);
        (void)kdrv_apps_pending_consume();
        appmgr_inst_failed((uint32_t)progress_pct(me));
        me->os_target = false;
        undo_restore(me);
        keep_clear(me);
        return;
    }
    flash_fail(me, phrase, files_reason(why));
}

/**
 * @brief Hand the package's files to AO_Storage before its install is committed.
 *
 * Called once the image is in and verified. The decoder's files block is put
 * under files_project, which is the image's own project (gate_judge()), on the
 * medium the plan answered; the install then waits in AppMgr_putting. A put
 * the door refuses ends the install here (put_fail()).
 *
 * @param me    The AO.
 * @param after TIDY_AFTER_FLASH or TIDY_AFTER_ADOPT: how the commit ends.
 * @return false when the package brings no files and the caller commits now;
 *         true otherwise, put_on saying whether the commit waits or the
 *         install has ended.
 */
static bool files_put_first(AppMgr * const me, uint8_t after)
{
    kfw_files_t fl;

    if ( !me->files_asked )
    {
        return false;
    }
    me->put_after = after;
    kfw_files_take(&fl);
    if ( NULL == fl.buf )
    {
        put_fail(me, APPMGR_WHY_FILES_DAMAGED, "the decoder kept none of the "
                                               "package's files");
        return true;
    }
    uint8_t const       count = fl.count;
    me->put_tag = files_tag_next(me);

    kode_status_t const st    = appfiles_put_request(me->files_project, &fl,
                                                     me->files_medium, &me->super,
                                                     me->put_tag);
    if ( KODE_OK != st )
    {
        kfw_files_release(&fl);       /* a refusing door leaves the block here */
        if ( KODE_NO_RESOURCES == st )
        {
            put_fail(me, APPMGR_WHY_BUSY, "AO_Storage had no room to take the "
                                          "app's files; ask again");
        }
        else
        {
            put_fail(me, APPMGR_WHY_OTHER, "AO_Storage refused the app's files");
        }
        return true;
    }
    me->put_on  = true;
    me->put_out = true;
    idle_hand_over(me, (uint8_t)TIDY_AFTER_FLASH == after);
    KLOG_I(TAG, "the %u files of '%s' are written before the install is committed",
           (unsigned)count, me->files_project);
    return true;
}

/**
 * @brief Why a put of files that did not end in KODE_OK ended the install.
 *
 * Busy: AO_Storage had no turn. Denied: a block or a name a files folder does
 * not take, so the package is not sound. No room: the medium filled. Damaged (AppFilesPutRspEvt.damaged):
 * a file's bytes do not match its CRC. Anything else, a file named or not:
 * the medium would not take a write.
 *
 * @param rsp The answer.
 * @return The install record's cause.
 */
static appmgr_inst_why_t put_why(AppFilesPutRspEvt const * const rsp)
{
    appmgr_inst_why_t why = APPMGR_WHY_FILES_WRITE;

    if ( KODE_DENIED == rsp->rc )
    {
        why = APPMGR_WHY_CORRUPT;
        if ( rsp->busy )
        {
            why = APPMGR_WHY_BUSY;
        }
    }
    else if ( KODE_NO_RESOURCES == rsp->rc )
    {
        why = APPMGR_WHY_FILES_ROOM;
    }
    else if ( rsp->damaged )
    {
        why = APPMGR_WHY_FILES_DAMAGED;
    }
    else
    {
        /* the medium's own refusal */
    }
    return why;
}

/**
 * @brief Judge AO_Storage's answer to the put: commit, or end the install.
 * @param me  The AO, in AppMgr_putting, the put no longer out.
 * @param rsp The answer.
 * @return The QP status.
 */
static QState put_judge(AppMgr * const me, AppFilesPutRspEvt const * const rsp)
{
    char phrase[APPMGR_PUT_PHRASE_MAX];

    if ( KODE_OK == rsp->rc )
    {
        me->put_on = false;
        KLOG_N(TAG, "the %u files of '%s' are in place; the install is committed",
               (unsigned)rsp->written, me->files_project);
        if ( (uint8_t)TIDY_AFTER_ADOPT == me->put_after )
        {
            adopt_commit(me);
            if ( !me->tidy_on )
            {
                undo_restore(me);   /* as AppMgr_adopting ends a failed adoption */
                keep_clear(me);
            }
        }
        else
        {
            flash_commit(me);
        }
        return tidy_state(me);
    }
    appmgr_inst_why_t const why = put_why(rsp);

    if ( '\0' != rsp->failed[0] )
    {
        (void)snprintf(phrase, sizeof(phrase), "the files of '%s' stopped at '%s' "
                       "(code %d, %u in place before it)", me->files_project,
                       rsp->failed, (int)rsp->rc, (unsigned)rsp->written);
    }
    else
    {
        (void)snprintf(phrase, sizeof(phrase), "the files of '%s' were not written "
                       "(code %d)", me->files_project, (int)rsp->rc);
    }
    put_fail(me, why, phrase);
    return tidy_state(me);
}

/**
 * @brief Waiting for AO_Storage to write the package's files, before the commit.
 *
 * The image is written and verified; its extent is not in the directory yet.
 * The answer has APPMGR_FILES_PUT_TICKS: KODE_OK commits the install as an
 * install with no files is committed, anything else or the budget running out
 * ends it with nothing committed. A put given up on is remembered by its
 * tag (put_stale) and its answer spent wherever it arrives. Every other
 * request is refused as busy; a cancel is not taken, the files being already
 * AO_Storage's.
 *
 * @param me The AO.
 * @param e  The event.
 * @return The QP status.
 */
static QState AppMgr_putting(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            (void)QTimeEvt_rearm(&me->idle, APPMGR_FILES_PUT_TICKS);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->idle);
            me->idle_stale = false;
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PUT_RSP_SIG: {
            AppFilesPutRspEvt const * const rsp = Q_EVT_CAST(AppFilesPutRspEvt);

            status = Q_HANDLED();
            if ( put_owed_answer(me, rsp) )
            {
                /* the answer of a put given up on */
            }
            else if ( me->put_out && (rsp->tag == me->put_tag) )
            {
                me->put_out = false;
                status = put_judge(me, rsp);
            }
            else
            {
                KLOG_W(TAG, "an answer about the files of '%s' nobody put is "
                            "ignored", rsp->project);
            }
            break;
        }
        case APP_RECV_IDLE_SIG: {
            char phrase[APPMGR_PUT_PHRASE_MAX];

            if ( idle_was_stale(me) )
            {
                status = Q_HANDLED();    /* the flashing's, not this wait's */
            }
            else
            {
                me->put_stale = me->put_tag;    /* its answer may still come */
                (void)snprintf(phrase, sizeof(phrase), "AO_Storage did not answer "
                               "the put of the files of '%s'", me->files_project);
                put_fail(me, APPMGR_WHY_FILES_WRITE, phrase);
                status = tidy_state(me);
            }
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy writing the files of '%s'; request ignored",
                   me->files_project);
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy writing the files of '%s'; app_cat request denied",
                   me->files_project);
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/** @brief The victim's directory entry, found again by seq; NULL if gone. */
static const kapps_entry_t *keep_entry(uint32_t seq)
{
    kapps_dir_t const * const d = kdrv_apps_dir();

    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( ((d->e[i].flags & KAPPS_ENTRY_VALID) != 0U) && (d->e[i].seq == seq) )
        {
            return &d->e[i];
        }
    }
    return NULL;
}

/**
 * @brief Settle an answer owed to a STAT, a replacement or a write given up
 *        on, if @p e is one; the caller has checked it is a path or write
 *        answer.
 * @return true when @p e was such a late answer and is now spent.
 */
static bool keep_owed_answer(AppMgr * const me, QEvt const * const e)
{
    bool spent = false;

    if ( ((QSignal)STORAGE_PATH_RSP_SIG == e->sig)
        && ((uint8_t)STORAGE_PATH_STAT == Q_EVT_CAST(StoragePathRspEvt)->op)
        && (0U < me->keep_stale_stat) )
    {
        --me->keep_stale_stat;
        spent = true;
    }
    else if ( ((QSignal)STORAGE_PATH_RSP_SIG == e->sig)
             && ((uint8_t)STORAGE_PAIR_REPLACE == Q_EVT_CAST(StoragePathRspEvt)->op)
             && (0U < me->keep_stale_move) )
    {
        --me->keep_stale_move;
        spent = true;
    }
    else if ( ((QSignal)STORAGE_WRITE_RSP_SIG == e->sig) && (NULL != me->bk) )
    {
        /* No write is asked for while an abandoned one is owed
         * (backup_write_owed()), so the last tag is the orphan's while it is
         * held. Any other tag is a write given up on and done with: its
         * buffer is freed, and the answer touches nothing. */
        if ( Q_EVT_CAST(StorageWriteRspEvt)->tag != me->bk->wtag )
        {
            spent = true;
        }
        else if ( NULL != me->keep_orphan )
        {
            /* AO_Storage is done with the abandoned buffer now. */
            khal_free(me->keep_orphan);
            me->keep_orphan = NULL;
            spent = true;
        }
        else
        {
            /* the answer to the write in hand */
        }
    }
    else
    {
        /* not a late answer */
    }
    if ( spent )
    {
        KLOG_D(TAG, "a late answer to an abandoned copy");
    }
    return spent;
}

/**
 * @brief Write the path of @p project's copy on the card into @p out.
 * @param out     Receives `/sdcard/<project>.bin`.
 * @param cap     Its size in bytes.
 * @param project The app's project name.
 */
static void card_copy_path(char *out, size_t cap, const char *project)
{
    (void)snprintf(out, cap, KODE_CARD_APP_PREFIX "%s" KODE_CARD_APP_SUFFIX,
                   project);
}

/**
 * @brief Write the path a copy of @p project is written to before it is put
 *        on its name into @p out.
 * @param out     Receives `/sdcard/<project>.bin.tmp`.
 * @param cap     Its size in bytes.
 * @param project The app's project name.
 */
static void card_tmp_path(char *out, size_t cap, const char *project)
{
    (void)snprintf(out, cap,
                   KODE_CARD_APP_PREFIX "%s" KODE_CARD_APP_SUFFIX
                   APPMGR_KEEP_TMP_SUFFIX, project);
}

/**
 * @brief Ask AO_Storage whether @p path is on the card, and start the clock
 *        on its answer.
 *
 * The answer is STORAGE_PATH_RSP_SIG, in order and without the path. The
 * caller owns the flag that says a STAT is out; the deadline runs on the
 * timer both AppMgr_keeping and AppMgr_asking use for it.
 *
 * @param me   The AO.
 * @param path Absolute and virtual: what card_copy_path() wrote.
 */
static void card_stat(AppMgr * const me, const char *path)
{
    storage_path_request(&me->super, (uint8_t)STORAGE_PATH_STAT, path);
    (void)QTimeEvt_rearm(&me->idle, APPMGR_OPEN_TICKS);
}

/**
 * @brief Does a STAT's answer say a file of the name is on the card?
 * @param r The answer.
 * @return true for a file that is there; false for no card, a failed STAT,
 *         nothing at the path, or a folder where the file would be.
 */
static bool card_has_file(const StoragePathRspEvt *r)
{
    return ((uint8_t)KODE_OK == r->rc) && r->exists && !r->is_dir;
}

/**
 * @brief Does a STAT's answer say the card holds a copy of an installed image?
 *
 * A file of the app's name is its copy only at the image's length. An older
 * version of the app, kept by an earlier eviction, or another file of that
 * name, is something else: the app evicted on its account would be lost.
 *
 * @param r         The answer.
 * @param image_len The installed image's length in bytes.
 * @return true for a file that is there and as long as the image.
 */
static bool card_has_copy(const StoragePathRspEvt *r, uint32_t image_len)
{
    return card_has_file(r) && (r->size == image_len);
}

/**
 * @brief Start on the CRC of the victim in hand: a piece a step, from the pacer.
 * @param me The AO, with its block for the round's CRCs (keep_crcs) had.
 */
static void keep_hash_begin(AppMgr * const me)
{
    me->keep_hashing    = true;
    me->keep_crcs->done = 0U;
    me->keep_crcs->run  = KHAL_CRC32_INIT;
    (void)QTimeEvt_rearm(&me->pacer, APPMGR_CHUNK_GAP_TICKS);
}

/**
 * @brief Start on the CRC of the next victim of the round.
 * @return true when one was started, false when none is left.
 */
static bool keep_next(AppMgr * const me)
{
    bool begun = false;

    while ( (!begun) && (me->keep_idx < me->keep_count) )
    {
        kapps_entry_t const * const ent = keep_entry(me->keep_crcs->seq[me->keep_idx]);

        if ( NULL != ent )
        {
            me->keep_len = ent->size;
            me->keep_off = ent->offset;
            keep_hash_begin(me);
            begun = true;
        }
        else
        {
            ++me->keep_idx;        /* gone since the plan: nothing to take */
        }
    }
    return begun;
}

/** @brief Count an answer given up on, never past the count's end. */
static void stale_add(uint8_t * const count)
{
    if ( UINT8_MAX > *count )
    {
        ++*count;
    }
}

/**
 * @brief Fold the next piece of the victim in hand's extent into its CRC.
 *
 * At most APPMGR_UNDO_STEP_BYTES a step, the next one a pacer tick later, as
 * the recovery at start-up takes the same CRC. An extent that cannot be read
 * leaves the victim with no CRC: undo_note() reads it again when it notes it.
 *
 * @param me The AO, with keep_hashing set.
 * @return true when the victim in hand is done with and the round goes on.
 */
static bool keep_hash_step(AppMgr * const me)
{
    uint32_t n    = me->keep_len - me->keep_crcs->done;
    bool     done = false;

    if ( APPMGR_UNDO_STEP_BYTES < n )
    {
        n = APPMGR_UNDO_STEP_BYTES;
    }
    if ( kdrv_apps_extent_crc(me->keep_off + me->keep_crcs->done, n,
                              &me->keep_crcs->run) != KODE_OK )
    {
        me->keep_crcs->done = me->keep_len;          /* no CRC: the note reads it again */
    }
    else
    {
        me->keep_crcs->done += n;
        if ( me->keep_crcs->done >= me->keep_len )
        {
            me->keep_crcs->crc[me->keep_idx] = me->keep_crcs->run;
            me->keep_crcs->ok[me->keep_idx]  = true;
        }
    }
    if ( me->keep_crcs->done < me->keep_len )
    {
        (void)QTimeEvt_rearm(&me->pacer, APPMGR_CHUNK_GAP_TICKS);
    }
    else
    {
        me->keep_hashing = false;
        ++me->keep_idx;
        done = true;
    }
    return done;
}

/** @brief Every victim's CRC taken: cancel (rule 5) or restart. */
static QState keep_finish(AppMgr * const me)
{
    if ( me->keep_cancel )
    {
        me->keep_cancel = false;
        appmgr_inst_why(APPMGR_WHY_CANCELLED);
        flash_fail(me, "the person went back", KFAIL_WRITE);
    }
    else
    {
        keep_restart(me);     /* a failed restart calls flash_fail() itself */
    }
    return Q_TRAN(&AppMgr_idle);
}

/** @brief Go on to the next victim after one is done with, or finish the round. */
static QState keep_on(AppMgr * const me)
{
    if ( !keep_next(me) )
    {
        return keep_finish(me);
    }
    return Q_HANDLED();
}

/* ---- Copies to the card ahead of an eviction ----------------------------------
 * Background work under AppMgr_idle: every request is still idle's, and
 * leaving the state gives up the copy in hand. One app at a time, oldest
 * first: a STAT of its name on the card, the build id of a file found there,
 * and when the card has no copy the image is read out of the region and
 * written under a temporary name, then put on the app's name. A file at the
 * name is written over only when it is a copy this board put there (the
 * record in NVS, appmgr_written_t); anyone else's file, a newer build of the
 * app among them, is left as it is. Nothing is shown while it runs.
 */

/** @brief What the copy in hand waits for; the one-shot's meaning goes with it. */
typedef enum {
    BK_WAIT = 0,   /**< No app in hand: the wait before the next one.          */
    BK_STAT,       /**< The card's answer about the app's name.                */
    BK_DESC,       /**< The build id of the file at its name.                  */
    BK_READ,       /**< The next piece of the image out of the region.         */
    BK_WRITE,      /**< AO_Storage's write of the copy's temporary.            */
    BK_MOVE        /**< AO_Storage putting the finished copy on the app's name. */
} backup_step_t;

/**
 * @brief Arm the one-shot for the step in hand.
 * @param me    The AO.
 * @param ticks How long, in QP ticks.
 */
static void backup_arm(AppMgr * const me, uint32_t ticks)
{
    if ( kqp_timer_stale(&me->bk_tmo, me->bk_live) )
    {
        stale_add(&me->bk_stale);
    }
    QTimeEvt_armX(&me->bk_tmo, ticks, 0U);
    me->bk_live = true;
}

/**
 * @brief Stop the one-shot; an expiry already queued is counted and dropped.
 * @param me The AO.
 */
static void backup_stop(AppMgr * const me)
{
    if ( kqp_timer_stale(&me->bk_tmo, me->bk_live) )
    {
        stale_add(&me->bk_stale);
    }
    me->bk_live = false;
}

/**
 * @brief Take an expiry of the one-shot.
 * @param me The AO.
 * @return true when it is the arming in force; false for one stopped or armed again since.
 */
static bool backup_tick(AppMgr * const me)
{
    bool fresh = false;

    if ( 0U < me->bk_stale )
    {
        --me->bk_stale;
    }
    else if ( me->bk_live )
    {
        me->bk_live = false;
        fresh       = true;
    }
    else
    {
        /* an expiry of an arming that was stopped */
    }
    return fresh;
}

/**
 * @brief Whether there is a copy to see to and a card to ask.
 *
 * A card at rest for an app is asked only for the copy an install waits for:
 * the idle copies and the dark wake begin nothing on it. A step already out
 * when the rest lands may still bring it back.
 *
 * @param me The AO.
 * @return true when an installed app is unseen, and a card may answer.
 */
static bool backup_wanted(const AppMgr * const me)
{
    return (NULL != me->bk) && (!me->bk->nocard)
        && ((!me->bk->away) || me->bk->front_on)
        && (appmgr_backup_next(&me->bk->table, kdrv_apps_dir()) != NULL);
}

/**
 * @brief Which entries of @p d have their copy on the card, for kdrv_apps_plan().
 * @param me The AO.
 * @param d  The directory the plan is made on.
 * @return Bit n set for entry n when the card holds its copy.
 */
static uint64_t backup_copied(const AppMgr * const me, const kapps_dir_t *d)
{
    uint64_t copied = 0U;

    if ( NULL != me->bk )
    {
        for ( uint32_t i = 0U; (i < d->count) && (i < KAPPS_MAX_ENTRIES); ++i )
        {
            if ( ((d->e[i].flags & KAPPS_ENTRY_VALID) != 0U)
                && (appmgr_backup_get(&me->bk->table, d->e[i].seq) == APPMGR_BACKUP_COPIED) )
            {
                copied |= ((uint64_t)1U << i);
            }
        }
    }
    return copied;
}

/**
 * @brief Forget what is known of the copy of the app numbered @p seq.
 *
 * An install number is handed out again once the app that had it is gone: the
 * new app is not the copy the card holds of the old one.
 *
 * @param me  The AO.
 * @param seq The number an install was just given.
 */
static void backup_numbered(AppMgr * const me, uint32_t seq)
{
    if ( NULL != me->bk )
    {
        appmgr_backup_forget(&me->bk->table, seq);
    }
}

/**
 * @brief Start the wait of an idle AO before its copies, or stop it when there are none.
 * @param me The AO, idle with no app in hand.
 */
static void backup_schedule(AppMgr * const me)
{
    if ( !backup_wanted(me) )
    {
        backup_stop(me);
    }
    else if ( me->bk->rest && (!me->bk->lp_dark) )
    {
        backup_stop(me);     /* asleep: the tick is stopped, and a dark wake brings it back */
    }
    else if ( me->bk->front_on || me->bk->lp_dark )
    {
        /* The mailbox waits for it, or a dark wake is held for the copies:
         * no wait. */
        backup_arm(me, APPMGR_CHUNK_GAP_TICKS);
    }
    else
    {
        backup_arm(me, APPMGR_BACKUP_IDLE_TICKS);
    }
}

/**
 * @brief Whether an app's copy is still to be asked about or made.
 * @param state What is known of it.
 * @return true for an app the card was not asked about.
 */
static bool backup_owed(appmgr_backup_state_t state)
{
    return APPMGR_BACKUP_UNSEEN == state;
}

/**
 * @brief Whether this plan evicts an app whose copy the card could still take.
 *
 * Such an install waits: the first such app goes to the front of the copies
 * and is copied at once (AppMgr_copying), and the install goes on by itself.
 * A card at rest for an app counts as in: the copy's first request brings it
 * back. An app the card has, one
 * whose copy could not be made, and every app when no card answers, are
 * evicted as the plan says. The app the install replaces is not lost by it.
 *
 * @param me   The AO.
 * @param d    The directory the plan was made on.
 * @param plan The plan.
 * @return true to hold the install back until that app is seen to.
 */
static bool backup_blocks(AppMgr * const me, const kapps_dir_t *d,
                          const kapps_plan_t *plan)
{
    bool blocks = false;

    if ( (NULL != me->bk) && (!me->bk->nocard) )
    {
        for ( uint32_t n = 0U; (n <= plan->evict_count) && (!blocks); ++n )
        {
            uint8_t const idx = plan_victim(plan, n);

            if ( (KAPPS_NO_VICTIM != idx) && (plan->replaced != idx)
                && backup_owed(appmgr_backup_get(&me->bk->table, d->e[idx].seq)) )
            {
                me->bk->front    = d->e[idx].seq;
                me->bk->front_on = true;
                blocks = true;
            }
        }
    }
    return blocks;
}

/**
 * @brief The app an install waits for is seen to, or no card answers: let the
 *        mailbox be adopted again when it waited too.
 * @param me The AO.
 */
static void backup_front_done(AppMgr * const me)
{
    static const QEvt adopt = QEVT_INITIALIZER(APP_ADOPT_SIG);

    me->bk->front_on = false;
    if ( me->bk->adopt_owed )
    {
        me->bk->adopt_owed = false;
        QACTIVE_POST(&me->super, &adopt, &me->super);
    }
}

/**
 * @brief The mailbox's image evicts an app with no copy yet: leave it where it
 *        is until that app is seen to.
 *
 * Nothing was committed. The adoption is asked for again, as it was asked,
 * by backup_front_done().
 *
 * @param me The AO, with the app at the front of the copies.
 */
static void adopt_wait(AppMgr * const me)
{
    KLOG_N(TAG, "the mailbox waits: an app its image would evict has no copy "
                "on the card yet");
    keep_pause(me);
    me->dst_forced = me->keep_forced;
    me->os_target  = false;
    keep_clear(me);
    me->bk->adopt_owed = true;
}

/**
 * @brief STORAGE_CARD_SIG: what was known of the copies was true of another mount.
 *
 * An image in hand, being read or kept for a write refused as busy, is let go
 * on a mount: the app is asked about again on the card now in. A card at rest
 * for an app is in, put away: what was known of it is forgotten all the same,
 * since a card can be changed while its supply is off.
 *
 * @param me The AO.
 * @param c  The card's news.
 */
static void backup_card(AppMgr * const me, const StorageCardEvt * const c)
{
    if ( NULL != me->bk )
    {
        appmgr_backup_reset(&me->bk->table);
        me->bk->nocard    = (!c->mounted) && (!c->rested);
        me->bk->away      = c->rested;
        me->bk->full_told = false;
        if ( me->bk->nocard )
        {
            backup_front_done(me);     /* nothing to wait for */
        }
        else if ( me->bk->on && ((uint8_t)BK_READ == me->bk->step) )
        {
            /* An image read for the last mount, or kept for a write the card
             * refused as busy: let go, and the app asked about again after
             * the pause. */
            khal_free(me->bk->buf);
            me->bk->buf  = NULL;
            me->bk->step = (uint8_t)BK_WAIT;
            backup_arm(me, APPMGR_BACKUP_GAP_TICKS);
        }
        else
        {
            /* a step in flight goes on: its answer is this card's */
        }
    }
}

#if CONFIG_KODE_LOWPOWER
/**
 * @brief Say a dark wake is held for nothing more, once, when no copy is owed.
 * @param me The AO.
 */
static void backup_dark_check(AppMgr * const me)
{
    if ( (NULL != me->bk) && me->bk->lp_dark && (!backup_wanted(me)) )
    {
        me->bk->lp_dark = false;
        lowpower_dark_done(me->lp_who);
    }
}

/**
 * @brief LOWPOWER_ROUND_SIG with nothing in flight: ready, and for ASLEEP a
 *        dark wake when copies are owed.
 *
 * A copy never refuses the round. The wake is asked a wait after the board
 * falls asleep; it is not asked again once a wake's end has cut a copy,
 * which is then made when the board is awake.
 *
 * @param me The AO, idle, the copy in hand given up.
 * @param r  The round.
 */
static void backup_round(AppMgr * const me, const LowPowerRoundEvt * const r)
{
    if ( NULL != me->bk )
    {
        me->bk->rest    = true;
        me->bk->lp_dark = false;       /* a round ends the dark wake's work */
        backup_stop(me);
        if ( ((uint8_t)KODE_LP_ASLEEP == r->target) && backup_wanted(me) && (!me->bk->dark_off) )
        {
            (void)lowpower_wake_at(me->lp_who,
                                   khal_time_us() + ((uint64_t)KODE_APP_BACKUP_DARK_MS * APPMGR_US_PER_MS));
        }
    }
    lowpower_ready(me->lp_who, r->round, false, NULL);
}

/**
 * @brief LOWPOWER_STATE_SIG: the copies go on when the board is awake, and in
 *        a dark wake with no wait.
 *
 * Only the wait between two apps is cut short: a step out to the card keeps
 * its own deadline, and a read its pace.
 *
 * @param me The AO, idle, in AppMgr_backing or not.
 * @param s  The board's state.
 */
static void backup_lp_state(AppMgr * const me, const LowPowerStateEvt * const s)
{
    bool const awake = ((uint8_t)KODE_LP_AWAKE == s->state);
    bool const dark  = ((uint8_t)KODE_LP_DARK == s->state);

    if ( NULL == me->bk )
    {
        if ( dark )
        {
            lowpower_dark_done(me->lp_who);    /* nothing is copied: nothing to hold it for */
        }
    }
    else if ( awake || dark )
    {
        me->bk->lp_dark = dark;
        if ( awake )
        {
            me->bk->rest     = false;
            me->bk->dark_off = false;
        }
        if ( !me->bk->on )
        {
            backup_schedule(me);
        }
        else if ( (uint8_t)BK_WAIT != me->bk->step )
        {
            /* a step in flight keeps its own deadline, and a read its pace */
        }
        else if ( backup_wanted(me) )
        {
            backup_arm(me, APPMGR_CHUNK_GAP_TICKS);   /* in the state, between two apps */
        }
        else
        {
            /* in the state with nothing owed: its next tick leaves it */
        }
        backup_dark_check(me);
    }
    else
    {
        /* ASLEEP and OFF: the round did it all */
    }
}

/**
 * @brief LOWPOWER_STATE_SIG with work in hand: no copy is begun from here, and
 *        what was noted of the board's rest is brought up to date.
 *
 * A dark wake is held for nothing. An AWAKE that comes during an install ends
 * the rest all the same: left noted, no copy would be begun until the board
 * had slept and woken again.
 *
 * @param me The AO, in a state under AppMgr_busy.
 * @param s  The board's state.
 */
static void backup_lp_busy(AppMgr * const me, const LowPowerStateEvt * const s)
{
    if ( (uint8_t)KODE_LP_DARK == s->state )
    {
        if ( NULL != me->bk )
        {
            me->bk->lp_dark = false;
        }
        lowpower_dark_done(me->lp_who);
    }
    else if ( ((uint8_t)KODE_LP_AWAKE == s->state) && (NULL != me->bk) )
    {
        me->bk->rest     = false;
        me->bk->lp_dark  = false;
        me->bk->dark_off = false;
    }
    else
    {
        /* ASLEEP and OFF: a state under AppMgr_busy refused the round */
    }
}
#endif /* CONFIG_KODE_LOWPOWER */

/**
 * @brief Take the record of the copies this board put on a card out of NVS.
 *
 * No record, or one that is not a whole number of build ids, is an empty one:
 * a file at an app's name is then written over only once the board has
 * written or found that app's copy itself.
 *
 * @param me The AO, with the copies' state had and NVS ready.
 */
static void backup_written_load(AppMgr * const me)
{
    size_t len = sizeof(me->bk->written.build);

    me->bk->written.count = 0U;
    if ( (khal_nvs_get_blob(APPMGR_UNDO_NS, APPMGR_WRITTEN_KEY, me->bk->written.build, &len)
          == KODE_OK)
        && (0U == (len % KAPP_BUILD_LEN)) )
    {
        me->bk->written.count = (uint32_t)(len / KAPP_BUILD_LEN);
    }
}

/**
 * @brief Note the build of the app in hand as a copy of this board's, and store
 *        the record when that changed it.
 *
 * A record NVS refuses costs the next boot that copy: it is taken for someone's
 * file and left as it is.
 *
 * @param me The AO, with the app in hand's copy on the card, written or found.
 */
static void backup_written_note(AppMgr * const me)
{
    if ( appmgr_written_add(&me->bk->written, me->bk->build)
        && (khal_nvs_set_blob(APPMGR_UNDO_NS, APPMGR_WRITTEN_KEY, me->bk->written.build,
                              (size_t)me->bk->written.count * KAPP_BUILD_LEN) != KODE_OK) )
    {
        KLOG_W(TAG, "the copy of '%s' could not be noted; after a reboot the board "
                    "leaves it as someone's file", me->bk->name);
    }
}

/**
 * @brief Take the PSRAM the copies' state lives in, read the record of the
 *        copies this board wrote, and listen for the card's news.
 *
 * With no memory for it nothing is copied to the card ahead of an eviction.
 *
 * @param me The AO, in its initial transition, with NVS ready.
 */
static void backup_init(AppMgr * const me)
{
    /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() hands back an untyped block aligned for any type */
    me->bk = (struct appmgr_bk *)khal_alloc_psram(sizeof(uint32_t), sizeof(*me->bk));
    if ( NULL == me->bk )
    {
        KLOG_E(TAG, "no PSRAM for the state of the copies; apps are not "
                    "copied to the card ahead of an eviction");
    }
    else
    {
        (void)memset(me->bk, 0, sizeof(*me->bk));   /* every app unseen, BK_WAIT */
        backup_written_load(me);
        QActive_subscribe(&me->super, STORAGE_CARD_SIG);
    }
}

/**
 * @brief Ask the card to remove the temporary a failed copy left of the app in hand.
 *
 * Its answer is not waited for: a temporary that stays is written over by the
 * app's next copy and is never taken for one.
 *
 * @param me The AO.
 */
static void backup_drop_tmp(AppMgr * const me)
{
    char tmp[KODE_APP_FILE_MAX];

    card_tmp_path(tmp, sizeof(tmp), me->bk->name);
    storage_path_request(&me->super, (uint8_t)STORAGE_PATH_UNLINK, tmp);
}

/**
 * @brief Give up the app in hand: what AO_Storage still owes is counted, the write is ended.
 *
 * A write in flight is abandoned, and its buffer is kept until AO_Storage has
 * answered for it. What is known of the app stays as it was.
 *
 * @param me The AO.
 */
static void backup_release(AppMgr * const me)
{
    switch ( (backup_step_t)me->bk->step )
    {
        case BK_STAT: {
            stale_add(&me->keep_stale_stat);
            break;
        }
        case BK_MOVE: {
            stale_add(&me->keep_stale_move);
            break;
        }
        case BK_WRITE: {
            storage_write_abandon_request(&me->super);
            /* Not freed: the write's data stays valid until its answer. No
             * other is out (backup_write_owed()), so the slot is free. */
            me->keep_orphan = me->bk->buf;
            me->bk->buf = NULL;
            break;
        }
        default: {
            /* A build id's answer names its file, and a read is this AO's own. */
            break;
        }
    }
    if ( NULL != me->bk->buf )
    {
        khal_free(me->bk->buf);
        me->bk->buf = NULL;
    }
    me->bk->step = (uint8_t)BK_WAIT;
    backup_stop(me);
}

/**
 * @brief The app in hand is seen to: note what is known and pause before the next.
 * @param me    The AO.
 * @param state What is known of its copy now.
 * @param pause How long before the next app, in QP ticks: the pause after a
 *              copy the card was asked to write, a short one after a copy
 *              that was only found.
 */
static void backup_settle(AppMgr * const me, appmgr_backup_state_t state, uint32_t pause)
{
    appmgr_backup_set(&me->bk->table, me->bk->seq, state);
    if ( me->bk->front_on && (me->bk->front == me->bk->seq) && (!backup_owed(state)) )
    {
        backup_front_done(me);
    }
    if ( NULL != me->bk->buf )
    {
        khal_free(me->bk->buf);
        me->bk->buf = NULL;
    }
    me->bk->step = (uint8_t)BK_WAIT;
    backup_arm(me, pause);
}

/**
 * @brief Count a step the card refused as busy while an install waits for the copy.
 * @param me The AO.
 */
static void backup_busy_count(AppMgr * const me)
{
    if ( me->bk->held && (UINT8_MAX > me->bk->busy_tries) )
    {
        ++me->bk->busy_tries;
    }
}

/**
 * @brief A step of the app in hand could not be made for now: the app stays
 *        unseen, and is seen to again after the pause.
 *
 * Nothing that passes makes an app SKIPPED, so an install never evicts it
 * without its copy while a good card is in: KODE_DENIED is AO_Storage busy
 * with another asker's file or its queue of held requests full, the PSRAM
 * may be free at the next try, and a replacement that failed is made again
 * from its STAT. While an install waits for the copy each such step is
 * counted, so the install is not held without end (AppMgr_copying).
 *
 * @param me  The AO.
 * @param why What stopped the step, for the log.
 */
static void backup_later(AppMgr * const me, const char *why)
{
    KLOG_I(TAG, "'%s' is seen to again after the pause: %s", me->bk->name, why);
    backup_busy_count(me);
    if ( NULL != me->bk->buf )
    {
        khal_free(me->bk->buf);
        me->bk->buf = NULL;
    }
    me->bk->step = (uint8_t)BK_WAIT;
    backup_arm(me, APPMGR_BACKUP_GAP_TICKS);
}

/**
 * @brief Take the next app in hand and ask the card about it.
 *
 * An app whose image has no name or no build id cannot have a copy told from
 * another file: it is skipped, and the one after it is taken. While an install
 * waits for a copy (AppMgr_copying) only the app at the front is taken.
 *
 * @param me The AO, with no app in hand.
 * @return true when a STAT is out; false when no app is left to see to.
 */
static bool backup_begin(AppMgr * const me)
{
    bool begun = false;
    bool more  = !me->bk->nocard;

    /* One pass at most over the apps: each turn either begins or skips one. */
    for ( uint32_t turn = 0U; (turn < KAPPS_MAX_ENTRIES) && more && (!begun); ++turn )
    {
        const kapps_entry_t *ent = NULL;
        kdrv_slot_desc_t     vd;

        if ( me->bk->front_on )
        {
            /* The app an install waits for, when it is still there and owed. */
            ent = keep_entry(me->bk->front);
            if ( (NULL == ent)
                || (!backup_owed(appmgr_backup_get(&me->bk->table, me->bk->front))) )
            {
                backup_front_done(me);
                ent = NULL;
            }
        }
        if ( (NULL == ent) && (!me->bk->away) && (!me->bk->held) )
        {
            /* At rest for an app, the card is woken for an install's app alone. */
            ent = appmgr_backup_next(&me->bk->table, kdrv_apps_dir());
        }
        if ( NULL == ent )
        {
            more = false;
        }
        else if ( (kdrv_apps_desc(ent, &vd, NULL) != KODE_OK)
                 || (kdrv_apps_build_id(ent, me->bk->build) != KODE_OK) )
        {
            KLOG_W(TAG, "an app with no readable name cannot be copied to the card");
            appmgr_backup_set(&me->bk->table, ent->seq, APPMGR_BACKUP_SKIPPED);
        }
        else
        {
            me->bk->seq = ent->seq;
            me->bk->off = ent->offset;
            me->bk->len = ent->size;
            (void)snprintf(me->bk->name, sizeof(me->bk->name), "%s", vd.project);
            card_copy_path(me->bk->path, sizeof(me->bk->path), vd.project);
            if ( me->bk->away )
            {
                KLOG_N(TAG, "an install wakes the card from its rest to copy '%s' first",
                       vd.project);
            }
            storage_path_request(&me->super, (uint8_t)STORAGE_PATH_STAT, me->bk->path);
            me->bk->step = (uint8_t)BK_STAT;
            backup_arm(me, APPMGR_OPEN_TICKS);
            begun = true;
        }
    }
    return begun;
}

/**
 * @brief The card has no copy of the app in hand: start reading its image.
 * @param me The AO.
 */
static void backup_copy(AppMgr * const me)
{
    /* Not zeroed: every byte is read from the region before it is written. */
    /* cppcheck-suppress misra-c2012-11.5 ; a byte buffer from a void * allocator */
    me->bk->buf = (uint8_t *)khal_realloc_psram(NULL, me->bk->len);
    if ( NULL == me->bk->buf )
    {
        backup_later(me, "no memory for its image");
    }
    else
    {
        me->bk->owed_ticks = 0U;
        me->bk->fill       = 0U;
        me->bk->step = (uint8_t)BK_READ;
        backup_arm(me, APPMGR_CHUNK_GAP_TICKS);
    }
}

/**
 * @brief Whether the copy's write waits for an abandoned write's answer.
 *
 * The abandoned write's buffer is AO_Storage's until that answer, and one is
 * held at a time: the next write is asked for once it is freed. AO_Storage
 * ends an abandoned write at its next chunk, so an answer that has not come
 * after KODE_APPMGR_OPEN_MS was dropped on a dry pool: the write is done
 * with, and its buffer is freed.
 *
 * @param me The AO, with the image in hand read.
 * @return true while the write waits.
 */
static bool backup_write_owed(AppMgr * const me)
{
    bool owed = false;

    if ( NULL != me->keep_orphan )
    {
        me->bk->owed_ticks += APPMGR_BACKUP_GAP_TICKS;
        if ( me->bk->owed_ticks < APPMGR_OPEN_TICKS )
        {
            owed = true;
        }
        else
        {
            /* An answer that comes after this carries a tag no write has. */
            KLOG_W(TAG, "the answer to an abandoned write never came; its buffer is freed");
            khal_free(me->keep_orphan);
            me->keep_orphan = NULL;
        }
    }
    if ( !owed )
    {
        me->bk->owed_ticks = 0U;
    }
    return owed;
}

/**
 * @brief Read the next piece of the image in hand; after the last, ask for the write.
 * @param me The AO, with the image's buffer allocated.
 */
static void backup_read_step(AppMgr * const me)
{
    uint32_t n = me->bk->len - me->bk->fill;

    if ( APPMGR_KEEP_CHUNK < n )
    {
        n = APPMGR_KEEP_CHUNK;
    }
    if ( (0U < n)
        && (kdrv_apps_read(me->bk->off + me->bk->fill, &me->bk->buf[me->bk->fill], n) != KODE_OK) )
    {
        KLOG_W(TAG, "'%s' could not be read out of the region", me->bk->name);
        backup_settle(me, APPMGR_BACKUP_SKIPPED, APPMGR_BACKUP_GAP_TICKS);
    }
    else
    {
        me->bk->fill += n;
        if ( me->bk->fill < me->bk->len )
        {
            backup_arm(me, APPMGR_CHUNK_GAP_TICKS);
        }
        else if ( backup_write_owed(me) )
        {
            backup_arm(me, APPMGR_BACKUP_GAP_TICKS);   /* read again with nothing left: the wait */
        }
        else
        {
            char tmp[KODE_APP_FILE_MAX];

            card_tmp_path(tmp, sizeof(tmp), me->bk->name);
            ++me->bk->wtag;
            if ( KODE_STORAGE_TAG_NONE == me->bk->wtag )
            {
                ++me->bk->wtag;
            }
            storage_write_yield_request(tmp, me->bk->buf, me->bk->len, &me->super,
                                        me->bk->wtag);
            me->bk->step = (uint8_t)BK_WRITE;
            backup_arm(me, APPMGR_KEEP_WRITE_TICKS(me->bk->len));
        }
    }
}

/**
 * @brief The card's answer about the name of the app in hand.
 * @param me The AO.
 * @param r  The STAT's answer.
 * @return The QP status: a transition to idle when no card answers.
 */
static QState backup_on_stat(AppMgr * const me, const StoragePathRspEvt * const r)
{
    QState status = Q_HANDLED();

    backup_stop(me);
    if ( (uint8_t)KODE_DENIED == r->rc )
    {
        backup_later(me, "the card is busy");
    }
    else if ( (uint8_t)KODE_OK != r->rc )
    {
        /* No card, or one that will not mount. */
        KLOG_I(TAG, "no card to copy the apps to");
        me->bk->nocard = true;
        me->bk->step   = (uint8_t)BK_WAIT;
        backup_front_done(me);
        status = Q_TRAN(&AppMgr_idle);
    }
    else if ( r->exists && r->is_dir )
    {
        KLOG_W(TAG, "'%s' on the card is a folder; '%s' cannot be copied there",
               me->bk->path, me->bk->name);
        backup_settle(me, APPMGR_BACKUP_SKIPPED, APPMGR_BACKUP_GAP_TICKS);
    }
    else if ( card_has_file(r) )
    {
        /* A file at the app's name, of any length: its build id says whose it is. */
        me->bk->card_len = r->size;
        storage_desc_request(me->bk->path, &me->super);
        me->bk->step = (uint8_t)BK_DESC;
        backup_arm(me, APPMGR_OPEN_TICKS);
    }
    else
    {
        backup_copy(me);
    }
    return status;
}

/**
 * @brief The build id of the file at the app's name.
 *
 * The installed image's copy is found. An older copy this board put there is
 * written over. Any other file is someone's - a newer build put on the card
 * to be installed from, or not an app at all - and is left as it is: the app
 * has no copy on this card, and an install evicts it without waiting.
 *
 * @param me The AO.
 * @param d  The answer, for the path of the app in hand.
 */
static void backup_on_desc(AppMgr * const me, const StorageDescRspEvt * const d)
{
    backup_stop(me);
    if ( (uint8_t)KODE_DENIED == d->status )
    {
        backup_later(me, "the card is busy");
    }
    else if ( ((uint8_t)KODE_OK == d->status)
             && appmgr_backup_same(me->bk->card_len, d->build, me->bk->len, me->bk->build) )
    {
        /* Found, not written: the card answered a STAT and a short read, and
         * the next app is looked at without the pause. */
        KLOG_D(TAG, "'%s' has its copy on the card", me->bk->name);
        backup_written_note(me);
        backup_settle(me, APPMGR_BACKUP_COPIED, APPMGR_CHUNK_GAP_TICKS);
    }
    else if ( ((uint8_t)KODE_OK == d->status) && appmgr_written_has(&me->bk->written, d->build) )
    {
        KLOG_N(TAG, "'%s' is an older copy of '%s'; the app is copied over it",
               me->bk->path, me->bk->name);
        backup_copy(me);
    }
    else
    {
        KLOG_N(TAG, "'%s' is not a copy this board wrote; it is left as it is, and "
                    "'%s' has no copy on the card", me->bk->path, me->bk->name);
        backup_settle(me, APPMGR_BACKUP_SKIPPED, APPMGR_CHUNK_GAP_TICKS);
    }
}

/**
 * @brief AO_Storage's answer to the write of the copy's temporary.
 * @param me The AO.
 * @param w  The answer.
 */
static void backup_on_write(AppMgr * const me, const StorageWriteRspEvt * const w)
{
    backup_stop(me);
    if ( (uint8_t)KODE_DENIED == w->status )
    {
        /* Refused before the file was opened, or cut to give way to a
         * download: nothing of it stays on the card. The image read stays in
         * hand and only the write is asked again after the pause, so a long
         * download costs the copy a refused request a pause, not a read of
         * the region. A request, or a card mounted again, gives it up. */
        KLOG_I(TAG, "'%s' is written again after the pause: the card is busy",
               me->bk->name);
        backup_busy_count(me);
        me->bk->step = (uint8_t)BK_READ;    /* read whole: the next step asks the write */
        backup_arm(me, APPMGR_BACKUP_GAP_TICKS);
    }
    else
    {
        /* The answer says AO_Storage is done with the buffer. */
        khal_free(me->bk->buf);
        me->bk->buf = NULL;
        if ( (uint8_t)KODE_NO_RESOURCES == w->status )
        {
            /* Refused before the open, or the card filled during the write:
             * what landed of it goes. The person is told once for the card
             * mounted. */
            if ( 0U != w->written )
            {
                backup_drop_tmp(me);
            }
            if ( !me->bk->full_told )
            {
                static const QEvt full_evt = QEVT_INITIALIZER(APP_CARD_FULL_SIG);

                me->bk->full_told = true;
                KLOG_N(TAG, "the card is full: '%s' has no copy on it. Free space on "
                            "the card for the apps to be kept", me->bk->name);
                QACTIVE_PUBLISH(&full_evt, &me->super);
            }
            backup_settle(me, APPMGR_BACKUP_SKIPPED, APPMGR_BACKUP_GAP_TICKS);
        }
        else if ( (uint8_t)KODE_OK != w->status )
        {
            KLOG_W(TAG, "'%s' could not be copied to the card: %lu of %lu bytes written",
                   me->bk->name, (unsigned long)w->written, (unsigned long)me->bk->len);
            backup_drop_tmp(me);
            backup_settle(me, APPMGR_BACKUP_SKIPPED, APPMGR_BACKUP_GAP_TICKS);
        }
        else
        {
            char tmp[KODE_APP_FILE_MAX];

            card_tmp_path(tmp, sizeof(tmp), me->bk->name);
            storage_pair_request(&me->super, (uint8_t)STORAGE_PAIR_REPLACE, tmp, me->bk->path);
            me->bk->step = (uint8_t)BK_MOVE;
            backup_arm(me, APPMGR_OPEN_TICKS);
        }
    }
}

/**
 * @brief AO_Storage's answer to putting the finished copy on the app's name.
 * @param me The AO.
 * @param r  The answer.
 */
static void backup_on_move(AppMgr * const me, const StoragePathRspEvt * const r)
{
    backup_stop(me);
    if ( (uint8_t)KODE_OK == r->rc )
    {
        KLOG_N(TAG, "'%s' copied to %s", me->bk->name, me->bk->path);
        backup_written_note(me);
        backup_settle(me, APPMGR_BACKUP_COPIED, APPMGR_BACKUP_GAP_TICKS);
    }
    else if ( (uint8_t)KODE_DENIED == r->rc )
    {
        /* The temporary stays: the copy made again writes over it. */
        backup_later(me, "the card is busy");
    }
    else
    {
        /* The temporary may be gone, or cut: the copy is made again from its
         * STAT, never given up while the card is in. */
        KLOG_W(TAG, "the copy of '%s' could not be put on its name", me->bk->name);
        backup_drop_tmp(me);
        backup_later(me, "its copy is made again");
    }
}

/**
 * @brief Take an event that moves the copy in hand on: its one-shot, or an
 *        answer of AO_Storage's.
 *
 * What AppMgr_backing and AppMgr_copying do with the same four signals: the
 * card is asked about the app, its image is read a piece a step, written
 * under a temporary name and put on its own.
 *
 * @param me The AO, with the copies' state had and bk->on set.
 * @param e  APP_BACKUP_TMO_SIG, STORAGE_PATH_RSP_SIG, STORAGE_DESC_RSP_SIG or
 *           STORAGE_WRITE_RSP_SIG.
 * @return The QP status: handled, or a transition to AppMgr_idle when no app
 *         is left to see to or no card answers.
 */
static QState backup_step(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case APP_BACKUP_TMO_SIG: {
            status = Q_HANDLED();
            if ( !backup_tick(me) )
            {
                /* an expiry of an arming that was stopped or replaced */
            }
            else if ( (uint8_t)BK_WAIT == me->bk->step )
            {
                if ( !backup_begin(me) )
                {
                    status = Q_TRAN(&AppMgr_idle);
                }
            }
            else if ( (uint8_t)BK_READ == me->bk->step )
            {
                backup_read_step(me);
            }
            else
            {
                /* The step's deadline: AO_Storage dropped the request on a dry
                 * pool, or the card never answered. */
                KLOG_W(TAG, "the card did not answer about '%s'; no copy is made "
                            "until a card mounts", me->bk->name);
                me->bk->nocard = true;
                backup_front_done(me);
                status = Q_TRAN(&AppMgr_idle);
            }
            break;
        }
        case STORAGE_PATH_RSP_SIG: {
            StoragePathRspEvt const * const r = Q_EVT_CAST(StoragePathRspEvt);

            status = Q_HANDLED();
            if ( keep_owed_answer(me, e) )
            {
                /* a STAT or a replacement given up on, not the one in hand */
            }
            else if ( ((uint8_t)STORAGE_PATH_STAT == r->op)
                     && ((uint8_t)BK_STAT == me->bk->step) )
            {
                status = backup_on_stat(me, r);
            }
            else if ( ((uint8_t)STORAGE_PAIR_REPLACE == r->op)
                     && ((uint8_t)BK_MOVE == me->bk->step) )
            {
                backup_on_move(me, r);
            }
            else
            {
                KLOG_D(TAG, "a path answer no copy is waiting for");
            }
            break;
        }
        case STORAGE_DESC_RSP_SIG: {
            StorageDescRspEvt const * const d = Q_EVT_CAST(StorageDescRspEvt);

            if ( ((uint8_t)BK_DESC == me->bk->step) && (strcmp(d->name, me->bk->path) == 0) )
            {
                backup_on_desc(me, d);
            }
            else
            {
                KLOG_D(TAG, "a build id no copy is waiting for");
            }
            status = Q_HANDLED();
            break;
        }
        case STORAGE_WRITE_RSP_SIG: {
            if ( keep_owed_answer(me, e) )
            {
                /* a write given up on, not the one in hand */
            }
            else if ( (uint8_t)BK_WRITE == me->bk->step )
            {
                backup_on_write(me, Q_EVT_CAST(StorageWriteRspEvt));
            }
            else
            {
                KLOG_D(TAG, "an answer to a write no copy is waiting for");
            }
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_HANDLED();
            break;
        }
    }
    return status;
}

/**
 * @brief Background work of an idle AO: copy the apps to the card, one at a time.
 *
 * A request idle answers by doing something to the region or the card first
 * gives up the copy in hand, so the write's abandon reaches AO_Storage ahead
 * of whatever the request asks of it.
 *
 * @param me The AO.
 * @param e  The event.
 * @return The QP status.
 */
static QState AppMgr_backing(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            me->bk->on   = true;
            me->bk->step = (uint8_t)BK_WAIT;
            if ( !backup_begin(me) )
            {
                /* Nothing could be begun: the next tick leaves the state,
                 * which an entry action cannot. */
                backup_arm(me, 1U);
            }
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            backup_release(me);
            me->bk->on = false;
#if CONFIG_KODE_LOWPOWER
            backup_dark_check(me);     /* left with nothing owed: the dark wake is done with */
#endif
            status = Q_HANDLED();
            break;
        }
        case APP_BACKUP_TMO_SIG:
        case STORAGE_PATH_RSP_SIG:
        case STORAGE_DESC_RSP_SIG:
        case STORAGE_WRITE_RSP_SIG: {
            status = backup_step(me, e);
            break;
        }
        case APP_RECV_REQ_SIG:
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APPDATA_GET_REQ_SIG:
        case APP_FIND_REQ_SIG:
        case APP_KEEP_ONLY_REQ_SIG:
        case APP_EVICT_REQ_SIG:
        case APP_ADOPT_SIG: {
            /* Idle's to answer, once the copy in hand is given up. Should
             * idle stay, the copies go on after the pause. */
            backup_release(me);
            backup_arm(me, APPMGR_BACKUP_GAP_TICKS);
            status = Q_SUPER(&AppMgr_idle);
            break;
        }
#if CONFIG_KODE_LOWPOWER
        case LOWPOWER_ROUND_SIG: {
            /* A copy never keeps the board awake: the one in hand is given
             * up, and idle answers ready. One that the end of a dark wake
             * cuts would be cut at the next too. */
            if ( me->bk->lp_dark && ((uint8_t)BK_WAIT != me->bk->step) )
            {
                KLOG_N(TAG, "the copy of '%s' does not fit a dark wake; it is made "
                            "when the board is awake", me->bk->name);
                me->bk->dark_off = true;
            }
            backup_release(me);
            status = Q_SUPER(&AppMgr_idle);
            break;
        }
#endif
        default: {
            status = Q_SUPER(&AppMgr_idle);
            break;
        }
    }
    return status;
}

/* ---- An install that waits for a copy ---------------------------------------
 * An install whose plan evicts an app the card could still take a copy of is
 * stopped before anything is committed. That app is copied at once, with the
 * steps the idle copies use, and the request starts again from the top: a
 * stream from its request, an install off a medium from its open.
 */

/**
 * @brief Say the install waits: its 0 %, and for a stream the host's wait.
 *
 * The write card and the LED follow the reports alone, and AO_Console gives a
 * stream's command its time again on each wait.
 *
 * @param me The AO, in AppMgr_copying.
 */
static void copy_say(AppMgr * const me)
{
    /* Bare and static, as the endings of the receive protocol are. */
    static const QEvt wait = QEVT_INITIALIZER(RECV_WAIT_SIG);

    progress_publish(me, 0U);
    if ( (uint8_t)APPMGR_ORIGIN_CONSOLE == me->origin )
    {
        me->bk->held_said = true;
        QACTIVE_PUBLISH(&wait, &me->super);
    }
}

/**
 * @brief End the card a stream raised while it waited for a copy, when it is
 *        still that stream's to end.
 * @param me The AO.
 */
static void copy_card_end(AppMgr * const me)
{
    if ( (NULL != me->bk) && me->bk->held_said )
    {
        me->bk->held_said = false;
        QACTIVE_PUBLISH(&s_flash_fail_evt.super, &me->super);
    }
}

/**
 * @brief Hold a stream back before the console is armed: an app its plan
 *        evicts has no copy on the card yet.
 *
 * The request is kept to be asked for again, and what the reports of the
 * wait name is the stream's: no file, the project the host read.
 *
 * @param me  The AO, idle, with the app at the front of the copies.
 * @param req The stream's request.
 * @return The transition to AppMgr_copying.
 */
static QState copy_hold_stream(AppMgr * const me, const AppRecvReqEvt * const req)
{
    me->bk->recv   = *req;
    me->origin     = (uint8_t)APPMGR_ORIGIN_CONSOLE;
    me->os_target  = false;
    me->launch     = req->launch;
    me->total      = 0U;
    me->written    = 0U;
    me->file[0]    = '\0';
    (void)snprintf(me->project, sizeof(me->project), "%s", req->name);
    return Q_TRAN(&AppMgr_copying);
}

/**
 * @brief End the install that waited, with nothing changed.
 *
 * A stream had armed nothing and opened no record: its console is answered,
 * and the card its wait raised is ended. An install off a medium ends as any
 * other that fails.
 *
 * @param me     The AO, in AppMgr_copying.
 * @param why    The log's phrase.
 * @param reason What the glass is told (kfail_t): KFAIL_BUSY to ask again.
 */
static void copy_fail(AppMgr * const me, const char *why, kfail_t reason)
{
    if ( (uint8_t)APPMGR_ORIGIN_CONSOLE != me->origin )
    {
        flash_fail(me, why, reason);
    }
    else if ( KFAIL_BUSY == reason )
    {
        KLOG_N(TAG, "install refused for now: %s", why);
        me->bk->held_said = false;
        keep_clear(me);
        QACTIVE_PUBLISH(&s_recv_again_evt, &me->super);
        QACTIVE_PUBLISH(&s_flash_busy_fail_evt.super, &me->super);
    }
    else
    {
        KLOG_E(TAG, "install failed: %s", why);
        me->bk->held_said = false;
        keep_clear(me);
        QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
        QACTIVE_PUBLISH(&s_flash_fail_evt.super, &me->super);
    }
}

/**
 * @brief The app the install waited for is seen to: start the request again
 *        from the top, ahead of any request already queued.
 *
 * LIFO, as install_again() posts: nothing runs between the copy and the
 * install it was made for.
 *
 * @param me The AO, in AppMgr_copying.
 */
static void copy_resume(AppMgr * const me)
{
    KLOG_I(TAG, "the install goes on");
    if ( (uint8_t)APPMGR_ORIGIN_CONSOLE != me->origin )
    {
        me->verify_restart = true;    /* the next FLASH_REQ_SIG is this install's */
        install_again(me);            /* a failed post calls flash_fail() itself */
    }
    else
    {
        AppRecvReqEvt * const r = Q_NEW_X(AppRecvReqEvt, 0U, APP_RECV_REQ_SIG);

        if ( NULL == r )
        {
            copy_fail(me, "out of events to take the stream", KFAIL_WRITE);
        }
        else
        {
            r->dst    = me->bk->recv.dst;
            r->size   = me->bk->recv.size;
            r->crc32  = me->bk->recv.crc32;
            r->launch = me->bk->recv.launch;
            r->src    = me->bk->recv.src;
            (void)snprintf(r->name, sizeof(r->name), "%s", me->bk->recv.name);
            QACTIVE_POST_LIFO(&me->super, &r->super);
        }
    }
}

/**
 * @brief After a step of the copy an install waits for: go on, or end the wait.
 *
 * The wait ends when the app is seen to - copied, found copied, one the card
 * takes no copy of - or when no card answers: the plan made again then evicts
 * as it finds things. A card that refused as busy more than
 * KODE_APP_COPY_BUSY_TRIES steps ends the install as busy, nothing changed.
 *
 * @param me   The AO, in AppMgr_copying.
 * @param step What the step returned.
 * @return The QP status: handled while the copy goes on, else the transition
 *         to AppMgr_idle.
 */
static QState copy_judge(AppMgr * const me, QState step)
{
    QState status = step;

    if ( (!me->bk->front_on) || me->bk->nocard || (Q_RET_TRAN == step) )
    {
        copy_resume(me);
        status = Q_TRAN(&AppMgr_idle);
    }
    else if ( (uint8_t)KODE_APP_COPY_BUSY_TRIES < me->bk->busy_tries )
    {
        copy_fail(me, "the card stayed busy while an app the install would evict "
                      "was copied to it; ask again", KFAIL_BUSY);
        status = Q_TRAN(&AppMgr_idle);
    }
    else
    {
        /* the copy goes on */
    }
    return status;
}

/**
 * @brief An install waits while an app it would evict is copied to the card.
 *
 * Entered with that app at the front of the copies (backup_blocks()) and
 * nothing committed. The install's 0 % is said at once and again every
 * second, so the write card and the LED have something to follow, and a
 * stream's host is told to wait. Every other request is refused as busy, as
 * during any install, and so is a round of rest.
 *
 * @param me The AO.
 * @param e  The event.
 * @return The QP status.
 */
static QState AppMgr_copying(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            me->bk->on         = true;
            me->bk->held       = true;
            me->bk->busy_tries = 0U;
            me->bk->step       = (uint8_t)BK_WAIT;
            copy_say(me);
            (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            if ( backup_begin(me) )
            {
                KLOG_N(TAG, "the install waits: '%s', which it would evict, is "
                            "copied to the card first", me->bk->name);
            }
            else
            {
                /* Nothing could be begun: the next tick ends the wait, which
                 * an entry action cannot. */
                backup_arm(me, 1U);
            }
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            backup_release(me);
            me->bk->on   = false;
            me->bk->held = false;
            (void)QTimeEvt_disarm(&me->beat);
            status = Q_HANDLED();
            break;
        }
        case APP_BEAT_SIG: {
            copy_say(me);
            (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            status = Q_HANDLED();
            break;
        }
        case APP_BACKUP_TMO_SIG:
        case STORAGE_PATH_RSP_SIG:
        case STORAGE_DESC_RSP_SIG:
        case STORAGE_WRITE_RSP_SIG: {
            status = copy_judge(me, backup_step(me, e));
            break;
        }
        case STORAGE_CARD_SIG: {
            /* A card that goes ends the wait; one that mounts is asked about
             * the app again. */
            backup_card(me, Q_EVT_CAST(StorageCardEvt));
            status = copy_judge(me, Q_HANDLED());
            break;
        }
        case APP_CANCEL_REQ_SIG: {
            appmgr_inst_why(APPMGR_WHY_CANCELLED);
            copy_fail(me, "the person went back", KFAIL_WRITE);
            status = Q_TRAN(&AppMgr_idle);
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy copying an app an install evicts; request ignored");
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy copying an app an install evicts; app_cat request "
                        "denied");
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/**
 * @brief Take the CRC of each victim's extent, one at a time, then restart.
 *
 * A piece of APPMGR_UNDO_STEP_BYTES a pacer tick, so the Active Objects below
 * this one run between two. The card is not asked anything here.
 */
static QState AppMgr_keeping(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            if ( !keep_next(me) )
            {
                /* No victim left in the directory: decide at once. A transition
                 * cannot be taken from an entry action, so post to self. */
                static const QEvt done = QEVT_INITIALIZER(APP_FLASH_CHUNK_SIG);
                QACTIVE_POST(&me->super, &done, &me->super);
            }
            status = Q_HANDLED();
            break;
        }
        case APP_CANCEL_REQ_SIG: {
            /* The CRC in hand ends first: nothing was evicted yet. */
            me->keep_cancel = true;
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->pacer);
            status = Q_HANDLED();
            break;
        }
        case APP_FLASH_CHUNK_SIG: {
            status = Q_HANDLED();
            if ( me->keep_hashing )
            {
                if ( keep_hash_step(me) )
                {
                    status = keep_on(me);
                }
            }
            else if ( me->keep_idx >= me->keep_count )
            {
                /* The entry's own "nothing to do" post. */
                status = keep_finish(me);
            }
            else
            {
                /* a tick of the pacer from before the round */
            }
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy with the CRC of the apps an install evicts; request ignored");
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy with the CRC of the apps an install evicts; app_cat "
                        "request denied");
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/* ---- Asking what the next install would evict --------------------------------
 * Answered without doing any of it: the plan is made on a copy of the
 * directory, and the card is asked whether each victim has its copy. Only idle
 * answers; a busy state answers at once with `busy` set.
 */

/**
 * @brief Post an eviction answer's end to its asker.
 *
 * @param who     The asker. Not NULL.
 * @param victims Every app the install would evict.
 * @param fits    The image fits the region once they are gone.
 * @param busy    The question could not be looked at now.
 */
static void evict_end(QActive * const who, uint32_t victims, bool fits,
                      bool busy)
{
    AppEvictEndEvt * const ev = Q_NEW_X(AppEvictEndEvt, 0U, APP_EVICT_END_SIG);

    if ( NULL == ev )
    {
        KLOG_W(TAG, "out of events; the end of an eviction answer is lost");
        return;
    }
    ev->victims = (uint8_t)victims;
    ev->fits    = fits;
    ev->busy    = busy;
    if ( !QACTIVE_POST_X(who, &ev->super, 0U, AO_AppMgr) )
    {
        KLOG_W(TAG, "the asker's queue is full; the end of an eviction answer "
                    "is lost");
    }
}

/**
 * @brief Post one app the install would evict to its asker.
 *
 * @param who     The asker. Not NULL.
 * @param name    The app's project name.
 * @param on_card Its copy is already on the card.
 */
static void evict_entry(QActive * const who, const char *name, bool on_card)
{
    AppEvictEntryEvt * const ev = Q_NEW_X(AppEvictEntryEvt, 0U,
                                          APP_EVICT_ENTRY_SIG);

    if ( NULL == ev )
    {
        KLOG_W(TAG, "out of events; an app of an eviction answer is lost");
        return;
    }
    (void)snprintf(ev->name, sizeof(ev->name), "%s", name);
    ev->on_card = on_card;
    if ( !QACTIVE_POST_X(who, &ev->super, 0U, AO_AppMgr) )
    {
        KLOG_W(TAG, "the asker's queue is full; an app of an eviction answer "
                    "is lost");
    }
}

/**
 * @brief Report the victims from ask_idx on, until one needs the card's word.
 *
 * A victim with no readable name is reported with no copy. Once the card has
 * let one STAT go unanswered (ask_mute), the rest are reported at once with no
 * copy. With every victim reported the end is posted.
 *
 * @param me The AO.
 * @return true when a STAT is out; false when the end was posted.
 */
static bool evict_next(AppMgr * const me)
{
    while ( me->ask_idx < me->ask_count )
    {
        /* kdrv_apps_desc() reads only the offset of its entry, as
         * region_install()'s probe relies on. */
        kapps_entry_t const probe = {
            .offset = me->ask_off[me->ask_idx],
            .size   = 0U,
            .seq    = 0U,
            .flags  = KAPPS_ENTRY_VALID,
        };
        kdrv_slot_desc_t vd;

        if ( kdrv_apps_desc(&probe, &vd, NULL) == KODE_OK )
        {
            (void)snprintf(me->ask_name, sizeof(me->ask_name), "%s",
                           vd.project);
            if ( !me->ask_mute )
            {
                char path[KODE_APP_FILE_MAX];

                card_copy_path(path, sizeof(path), vd.project);
                card_stat(me, path);
                me->ask_stat = true;
                return true;
            }
        }
        else
        {
            unnamed_label(me->ask_name, sizeof(me->ask_name), probe.offset);
        }
        evict_entry(me->ask_who, me->ask_name, false);
        ++me->ask_idx;
    }
    evict_end(me->ask_who, me->ask_victims, true, false);
    me->ask_who = NULL;
    return false;
}

/**
 * @brief Take a question put to an idle AO_AppMgr.
 *
 * Plans an install of the request's size on a copy of the directory, as
 * appmgr_place() will, and notes up to KODE_APP_EVICT_MAX victims. An app with
 * the install's own name is no victim: the install replaces it.
 *
 * @param me The AO.
 * @param e  The request (AppEvictReqEvt).
 * @return AppMgr_asking while a STAT is out; otherwise the question is
 *         already answered and the AO stays idle.
 */
static QState evict_ask(AppMgr * const me, QEvt const * const e)
{
    AppEvictReqEvt const * const req = Q_EVT_CAST(AppEvictReqEvt);
    kapps_plan_t plan;
    kapps_dir_t  dir = *kdrv_apps_dir();     /* a copy: planning writes nothing */
    uint32_t     victims = 0U;
    int          same = -1;                  /* the install's namesake, if any */

    if ( NULL == req->who )
    {
        KLOG_W(TAG, "an eviction question with no asker; ignored");
        return Q_HANDLED();
    }
    if ( kdrv_apps_plan(&dir, kdrv_apps_region_size(), req->size,
                        replacing_idx(&dir, req->project), backup_copied(me, &dir),
                        &plan) != KODE_OK )
    {
        evict_end(req->who, 0U, false, false);
        return Q_HANDLED();
    }
    if ( '\0' != req->project[0] )
    {
        same = appmgr_find_idx(&dir, req->project);
    }

    me->ask_who   = req->who;
    me->ask_mute  = false;
    me->ask_count = 0U;
    me->ask_idx   = 0U;
    for ( uint32_t n = 0U; n <= plan.evict_count; ++n )
    {
        uint8_t const idx = plan_victim(&plan, n);
        bool const    slot = (n == plan.evict_count);   /* the directory's own */

        if ( KAPPS_NO_VICTIM == idx )
        {
            continue;
        }
        if ( (0 <= same) && (slot || ((int)idx == same)) )
        {
            continue;        /* replaced by the install, not lost to it */
        }
        ++victims;
        if ( KODE_APP_EVICT_MAX > me->ask_count )
        {
            me->ask_off[me->ask_count] = dir.e[idx].offset;
            ++me->ask_count;
        }
    }
    me->ask_victims = victims;

    if ( evict_next(me) )
    {
        return Q_TRAN(&AppMgr_asking);
    }
    return Q_HANDLED();
}

/**
 * @brief Refuse a request that arrives while a state with an answer to give is
 *        busy with it.
 *
 * What AppMgr_asking, AppMgr_finding and AppMgr_scrubbing all do: an install,
 * run, listing or receive request is logged and dropped, and an erase or an
 * app_cat request is answered KODE_DENIED, so nobody waits on it.
 *
 * @param me    The AO.
 * @param e     The event.
 * @param doing What the AO is busy with, for the log.
 * @return true when @p e was such a request and is dealt with.
 */
static bool busy_refused(AppMgr * const me, QEvt const * const e,
                         const char *doing)
{
    bool refused = true;

    switch ( e->sig )
    {
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy %s; request ignored", doing);
            busy_deny(e);
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy %s; app_cat request denied", doing);
            app_cat_deny(me);
            break;
        }
        default: {
            refused = false;
            break;
        }
    }
    return refused;
}

/**
 * @brief Take the answer to the STAT a question has out, if @p e is it.
 *
 * Settles an answer owed to a STAT given up on first, and an unlink's answer
 * is no STAT's. When it is the awaited one the flag is cleared and the
 * deadline stopped.
 *
 * @param me   The AO.
 * @param e    STORAGE_PATH_RSP_SIG.
 * @param stat The question's "a STAT is out" flag.
 * @return true when @p e answers the question's STAT.
 */
static bool card_answer_taken(AppMgr * const me, QEvt const * const e,
                              bool * const stat)
{
    StoragePathRspEvt const * const r = Q_EVT_CAST(StoragePathRspEvt);

    if ( keep_owed_answer(me, e) )
    {
        return false;            /* a STAT or replacement given up on, not this question's */
    }
    if ( ((uint8_t)STORAGE_PATH_STAT != r->op) || (!*stat) )
    {
        return false;
    }
    *stat = false;
    (void)QTimeEvt_disarm(&me->idle);
    return true;
}

/**
 * @brief The card let the question's STAT go unanswered: give up on it.
 *
 * The late answer that may still come is owed, as keeping owes it.
 *
 * @param me   The AO.
 * @param stat The question's "a STAT is out" flag.
 * @param name The app asked about, for the log.
 * @return true when a STAT was out and is now given up on; false for a stale
 *         expiry.
 */
static bool card_answer_lapsed(AppMgr * const me, bool * const stat,
                               const char *name)
{
    if ( !*stat )
    {
        return false;
    }
    KLOG_W(TAG, "nothing answered about '%s' on the card", name);
    if ( UINT8_MAX > me->keep_stale_stat )
    {
        ++me->keep_stale_stat;
    }
    *stat = false;
    return true;
}

/**
 * @brief Take a find request put to an idle AO_AppMgr.
 *
 * An installed app is answered from the directory at once. Any other is
 * looked for on the card: a STAT goes out, and AppMgr_finding waits for it.
 *
 * @param me The AO.
 * @param e  The request (AppFindReqEvt).
 * @return AppMgr_finding while a STAT is out; otherwise the question is
 *         already answered and the AO stays idle.
 */
static QState find_ask(AppMgr * const me, QEvt const * const e)
{
    AppFindReqEvt const * const req = Q_EVT_CAST(AppFindReqEvt);
    kapps_dir_t const * const   dir = kdrv_apps_dir();
    int const                   idx = appmgr_find_idx(dir, req->project);

    if ( NULL == req->who )
    {
        KLOG_W(TAG, "a find request with no asker; ignored");
        return Q_HANDLED();
    }
    if ( 0 <= idx )
    {
        find_reply(req->who, req->project, &dir->e[idx], false, false);
        return Q_HANDLED();
    }
    char path[KODE_APP_FILE_MAX];

    me->find_who = req->who;
    (void)snprintf(me->find_name, sizeof(me->find_name), "%s", req->project);
    card_copy_path(path, sizeof(path), me->find_name);
    card_stat(me, path);
    me->find_stat = true;
    return Q_TRAN(&AppMgr_finding);
}

/**
 * @brief Take a keep-only request put to an idle AO_AppMgr.
 *
 * Clears every other app from the directory in one commit, erases each one's
 * image header (AppMgr_scrubbing), then deletes each one's data folder.
 * Nothing changes when the app named is not installed.
 *
 * @param me The AO.
 * @param e  The request (AppKeepOnlyReqEvt).
 * @return AppMgr_scrubbing while headers are being erased, AppMgr_tidying if
 *         only folders are left; otherwise the question is already answered
 *         and the AO stays idle.
 */
static QState keep_only_ask(AppMgr * const me, QEvt const * const e)
{
    AppKeepOnlyReqEvt const * const req = Q_EVT_CAST(AppKeepOnlyReqEvt);
    kapps_dir_t  dir = *kdrv_apps_dir();
    uint32_t     erased = 0U;
    bool const   none = ('\0' == req->project[0]);   /* no app stays */
    int const    keep = none ? -1 : appmgr_find_idx(&dir, req->project);

    if ( NULL == req->who )
    {
        KLOG_W(TAG, "a keep-only request with no asker; ignored");
        return Q_HANDLED();
    }
    if ( (0 > keep) && !none )
    {
        KLOG_W(TAG, "'%s' is not installed; nothing erased", req->project);
        keep_only_reply(req->who, KODE_DENIED, 0U);
        return Q_HANDLED();
    }
    victims_clear(me);
    for ( uint32_t i = 0U; i < dir.count; ++i )
    {
        kdrv_slot_desc_t vd;

        if ( ((dir.e[i].flags & KAPPS_ENTRY_VALID) == 0U) || ((uint32_t)keep == i) )
        {
            continue;
        }
        if ( kdrv_apps_desc(&dir.e[i], &vd, NULL) == KODE_OK )
        {
            victim_add(me, vd.project);
        }
        me->keep_only_off[erased] = dir.e[i].offset;
        ++erased;
        dir.e[i].flags = 0U;
    }
    me->keep_only_who    = req->who;
    me->keep_only_erased = (uint8_t)erased;
    me->keep_only_next   = 0U;
    (void)snprintf(me->keep_only_name, sizeof(me->keep_only_name), "%s",
                   req->project);
    if ( 0U == erased )
    {
        tidy_begin(me, me->keep_only_name, (uint8_t)TIDY_AFTER_KEEP);
        return tidy_state(me);          /* nothing to remove: the answer is OK */
    }
    appdir_compact(&dir);
    if ( kdrv_apps_dir_commit(&dir) != KODE_OK )
    {
        KLOG_E(TAG, "cannot update the directory; nothing erased");
        victims_clear(me);
        me->keep_only_who = NULL;
        keep_only_reply(req->who, KODE_ERROR, 0U);
        return Q_HANDLED();
    }
    /* The headers one step at a time (rule 5): up to 63 NOR erases are not
     * one dispatch's work. */
    QACTIVE_POST(&me->super, &s_keep_only_step_evt, me);
    return Q_TRAN(&AppMgr_scrubbing);
}

/* ---- An app's data folder fetched from a URL -------------------------------
 * An app's data travels apart from its image and may come first. This AO reads
 * the folder's two files from a base URL into one buffer and hands it to
 * AO_Storage, which is the folder's only writer. One fetch at a time, and none
 * while an image is written: the transfer is AO_Net's one.
 */

/**
 * @brief Say that a fetch ended without a folder: the one line about it.
 *
 * A fetch that ends in AO_Storage's put is told by AO_Storage, which knows what
 * it wrote; every other end is told here.
 *
 * @param project Whose folder.
 * @param why     What went wrong.
 */
static void get_say(const char *project, appdata_get_why_t why)
{
    const char *words = "AO_Storage did not say how it went";

    switch ( why )
    {
        case APPDATA_GET_BUSY: {
            words = "it could not be carried on for want of memory";
            break;
        }
        case APPDATA_GET_NAME: {
            words = "it is not a name a data folder takes";
            break;
        }
        case APPDATA_GET_FETCH: {
            words = "its app.json could not be fetched";
            break;
        }
        case APPDATA_GET_JSON: {
            words = "its app.json is not one the board reads";
            break;
        }
        default: {
            break;
        }
    }
    KLOG_N(TAG, "the data folder of '%s' was not written: %s", project, words);
}

/**
 * @brief Answer a fetch.
 *
 * @param who     The asker.
 * @param project Whose folder.
 * @param why     How it ended.
 * @param icon    Whether the folder written holds an icon.
 */
static void get_reply(QActive * const who, const char *project,
                      appdata_get_why_t why, bool icon)
{
    AppDataGetRspEvt * const ev = Q_NEW_X(AppDataGetRspEvt, 0U,
                                          APPDATA_GET_RSP_SIG);

    if ( NULL == ev )
    {
        KLOG_W(TAG, "out of events; the answer to a data folder's fetch is lost");
        return;
    }
    (void)snprintf(ev->project, sizeof(ev->project), "%s", project);
    ev->why  = (uint8_t)why;
    ev->icon = icon;
    if ( !QACTIVE_POST_X(who, &ev->super, 0U, AO_AppMgr) )
    {
        KLOG_W(TAG, "the asker's queue is full; the answer to a data folder's "
                    "fetch is lost");
    }
}

#if CONFIG_KODEOS_NET
/**
 * @brief Give back what a fetch still holds: the files' buffer and the base URL.
 *
 * @param me The AO.
 */
static void get_release(AppMgr * const me)
{
    if ( NULL != me->get_buf )
    {
        khal_free(me->get_buf);
        me->get_buf = NULL;
    }
    if ( NULL != me->get_url )
    {
        khal_free(me->get_url);
        me->get_url = NULL;
    }
}

/* A base URL with either file name after it is a URL a transfer takes whole. */
_Static_assert((KODE_APPDATA_URL_MAX + sizeof(GET_JSON_NAME)) <= KODE_FLASH_SRC_MAX,
               "a data folder's base URL and a file name fit a transfer's URL");
_Static_assert(sizeof(GET_ICON_NAME) == sizeof(GET_JSON_NAME),
               "the folder's two file names are the same length");

/**
 * @brief Open one of the folder's two files at the base URL.
 *
 * The answer's deadline is the caller's to arm: the first file is opened on
 * the way into the state, whose entry arms it.
 *
 * @param me   The AO.
 * @param file The file's name.
 */
static void get_open_file(AppMgr * const me, const char *file)
{
    char url[KODE_FLASH_SRC_MAX];

    (void)snprintf(url, sizeof(url), "%s%s", me->get_url, file);
    me->get_want = 0U;
    me->get_fill = 0U;
    me->get_open = true;
    net_stream_open_request(url, &me->super);
}

/**
 * @brief End the card a fetch raised, or leave it up for the install it
 *        announced.
 *
 * The done names no app, as a park's does: nothing was installed. A fetch
 * that made no folder ends with KFAIL_DATA, which no install's failure
 * carries, so the glass can let the card go without telling of a failed
 * install. A fetch asked with `install` publishes neither, whatever its end:
 * the folder is what the install looks like, never what lets it happen, and
 * the host sends the install all the same. AppMgr_idle keeps the card up for
 * it.
 *
 * @param me The AO.
 * @param ok The folder was written.
 */
static void get_card_end(AppMgr * const me, bool ok)
{
    /* Nothing was installed or touched: the folder is not the app. */
    static const AppFlashFailEvt data_fail = {
        QEVT_INITIALIZER(APP_FLASH_FAIL_SIG), (uint8_t)KFAIL_DATA
    };

    if ( me->get_install )
    {
        me->get_install = false;
        /* AppMgr_idle's entry arms the beat that counts it down. */
        me->hold_left   = (uint8_t)APPMGR_HOLD_BEATS;
        KLOG_N(TAG, "the card of '%s' waits for its install", me->get_project);
    }
    else if ( ok )
    {
        QACTIVE_PUBLISH(&s_flash_done_evt.super, &me->super);
    }
    else
    {
        QACTIVE_PUBLISH(&data_fail.super, &me->super);
    }
}

/**
 * @brief End a fetch that did not make a folder.
 *
 * @param me  The AO.
 * @param why What went wrong.
 * @return The transition to idle.
 */
static QState get_fail(AppMgr * const me, appdata_get_why_t why)
{
    if ( me->get_open )
    {
        net_stream_close_request();
        me->get_open = false;
    }
    get_say(me->get_project, why);
    get_reply(me->get_who, me->get_project, why, false);
    get_card_end(me, false);
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief Hand the fetched folder to AO_Storage, as a copy of the files.
 *
 * AO_Storage frees the buffer it is handed on every path, a refusal included,
 * so a put that may be asked again is never given the fetch's own.
 *
 * @param me The AO.
 * @return The state's answer: it stays for AO_Storage's, or ends busy.
 */
static QState get_put(AppMgr * const me)
{
    size_t const len = (size_t)me->get_json_len + (size_t)me->get_icon_len;
    /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() answers void *: PSRAM is taken by name (rule 8) */
    uint8_t * const copy = (uint8_t *)khal_alloc_psram(1U, len);

    if ( NULL == copy )
    {
        KLOG_W(TAG, "no PSRAM to hand the data folder of '%s' over",
               me->get_project);
        return get_fail(me, APPDATA_GET_BUSY);
    }
    (void)memcpy(copy, me->get_buf, len);
    if ( appdata_put_request(me->get_project, copy, me->get_json_len,
                             me->get_icon_len, &me->super) != KODE_OK )
    {
        khal_free(copy);                         /* not posted: still ours */
        return get_fail(me, APPDATA_GET_BUSY);
    }
    me->get_step = (uint8_t)GET_STEP_PUT;
    (void)QTimeEvt_rearm(&me->idle, APPMGR_TIDY_TICKS);
    return Q_HANDLED();
}

/**
 * @brief The file in hand did not come whole.
 *
 * Without app.json there is no folder. The icon is only how the app looks,
 * so losing it costs the icon alone: app.json is written without it, and the
 * app wears the letters of its name. The transfer is closed and get_want
 * set to 0, so a chunk of the lost icon still on its way is taken for
 * nothing.
 *
 * @param me  The AO.
 * @param why What went wrong, said when it was app.json.
 * @return The state's answer.
 */
static QState get_lost(AppMgr * const me, appdata_get_why_t why)
{
    QState status;

    if ( (uint8_t)GET_STEP_ICON == me->get_step )
    {
        if ( me->get_open )
        {
            net_stream_close_request();
            me->get_open = false;
        }
        me->get_want     = 0U;
        me->get_icon_len = 0U;
        KLOG_W(TAG, "the icon of '%s' did not come; its app.json is written "
                    "alone", me->get_project);
        status = get_put(me);
    }
    else
    {
        status = get_fail(me, why);
    }
    return status;
}

/**
 * @brief The file in hand has arrived whole: check it and go on.
 *
 * app.json is read with the folder's own parser, so a file AO_Storage would
 * refuse to show is never written. It says whether there is an icon: one it
 * names must be icon.k64, the name the folder gives it, and is fetched next.
 *
 * @param me The AO.
 * @return The state's answer.
 */
static QState get_file_done(AppMgr * const me)
{
    net_stream_close_request();
    me->get_open = false;

    if ( (uint8_t)GET_STEP_ICON == me->get_step )
    {
        me->get_icon_len = (uint16_t)me->get_fill;
        return get_put(me);
    }

    kapp_json_status_t why = KAPP_JSON_NONE;
    kapp_fetch_t const ask = kapp_data_fetched((const char *)me->get_buf,
                                               me->get_fill, &why);
    if ( KAPP_FETCH_REFUSED == ask )
    {
        KLOG_W(TAG, "the app.json fetched for '%s' is refused (%s); it must be "
                    "one the board reads, and name no icon but "
                    GET_ICON_NAME, me->get_project, kapp_json_status_name(why));
        return get_fail(me, APPDATA_GET_JSON);
    }
    me->get_json_len = (uint16_t)me->get_fill;
    if ( KAPP_FETCH_NO_ICON == ask )
    {
        return get_put(me);                      /* an app with no icon */
    }
    me->get_step = (uint8_t)GET_STEP_ICON;
    get_open_file(me, GET_ICON_NAME);
    (void)QTimeEvt_rearm(&me->idle, APPMGR_OPEN_TICKS);
    return Q_HANDLED();
}

/**
 * @brief The open of the file in hand was answered.
 *
 * The length is judged before a byte is read: app.json may be anything up to
 * the reader's limit, an icon is one of two sizes.
 *
 * @param me  The AO.
 * @param rsp The answer.
 * @return The state's answer.
 */
static QState get_opened(AppMgr * const me, StorageOpenRspEvt const * const rsp)
{
    if ( ((uint8_t)GET_STEP_JSON != me->get_step)
        && ((uint8_t)GET_STEP_ICON != me->get_step) )
    {
        /* An icon given up on at its deadline, answered on the way to the
         * close that went with it: no file is in hand. */
        return Q_HANDLED();
    }
    if ( (uint8_t)KODE_OK != rsp->status )
    {
        me->get_open = false;                    /* nothing was opened */
        return get_lost(me, APPDATA_GET_FETCH);
    }
    if ( 0U == rsp->size )
    {
        KLOG_W(TAG, "the server gave no length for a file of '%s'",
               me->get_project);
        return get_lost(me, APPDATA_GET_FETCH);
    }
    if ( (uint8_t)GET_STEP_JSON == me->get_step )
    {
        if ( KAPP_DATA_JSON_MAX < rsp->size )
        {
            return get_fail(me, APPDATA_GET_JSON);
        }
    }
    else if ( !kapp_icon_len_ok(rsp->size) )
    {
        KLOG_W(TAG, "the icon fetched for '%s' is %lu bytes, not %lu or %lu",
               me->get_project, (unsigned long)rsp->size,
               (unsigned long)KAPP_ICON_HALF_BYTES, (unsigned long)KAPP_ICON_BYTES);
        return get_lost(me, APPDATA_GET_FETCH);
    }
    else
    {
        /* An icon of a size the folder's reader takes. */
    }
    me->get_want = rsp->size;
    (void)QTimeEvt_rearm(&me->idle, APPMGR_OPEN_TICKS);
    net_stream_read_request();
    return Q_HANDLED();
}

/**
 * @brief A chunk of the file in hand arrived.
 *
 * get_want is the file's length from its open's answer, and 0 between a
 * file's end and the next one's open.
 *
 * @param me The AO.
 * @param d  The chunk.
 * @return The state's answer.
 */
static QState get_chunk(AppMgr * const me, StorageDataEvt const * const d)
{
    if ( 0U == me->get_want )
    {
        /* No file is open: the open in flight has not been answered. This is
         * a chunk of the file before it, sent before its close was read, and
         * taking it for the new file's would end that file empty. */
        return Q_HANDLED();
    }
    if ( (uint8_t)KODE_OK != d->status )
    {
        return get_lost(me, APPDATA_GET_FETCH);
    }
    if ( (uint32_t)d->len > (me->get_want - me->get_fill) )
    {
        KLOG_W(TAG, "a file of '%s' brought more than it said", me->get_project);
        return get_lost(me, APPDATA_GET_FETCH);
    }
    /* app.json fills the buffer's start; the icon goes right after it. */
    size_t at = (size_t)me->get_fill;
    if ( (uint8_t)GET_STEP_ICON == me->get_step )
    {
        at += (size_t)me->get_json_len;
    }
    const uint8_t * const src = net_stream_buf(d->idx);
    if ( NULL == src )
    {
        return get_lost(me, APPDATA_GET_FETCH);  /* a buffer AO_Net has not got */
    }
    (void)memcpy(&me->get_buf[at], src, d->len);
    me->get_fill += (uint32_t)d->len;

    if ( me->get_fill == me->get_want )
    {
        return get_file_done(me);
    }
    if ( d->eof )
    {
        KLOG_W(TAG, "a file of '%s' ended %lu bytes short", me->get_project,
               (unsigned long)(me->get_want - me->get_fill));
        return get_lost(me, APPDATA_GET_FETCH);
    }
    (void)QTimeEvt_rearm(&me->idle, APPMGR_OPEN_TICKS);
    net_stream_return(d->idx);                   /* and asks for the next */
    return Q_HANDLED();
}
#endif /* CONFIG_KODEOS_NET */

/**
 * @brief Begin a fetch: refuse what cannot be one, take the buffer, open app.json.
 *
 * @param me  The AO, idle.
 * @param req The request.
 * @return The transition to AppMgr_fetching, or handled when it was refused.
 */
static QState get_begin(AppMgr * const me, AppDataGetReqEvt const * const req)
{
    char folder[KODE_PATH_MAX];

    if ( NULL == req->who )
    {
        return Q_HANDLED();
    }
    if ( !appdata_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                              req->project) )
    {
        get_say(req->project, APPDATA_GET_NAME);
        get_reply(req->who, req->project, APPDATA_GET_NAME, false);
        return Q_HANDLED();
    }
#if CONFIG_KODEOS_NET
    /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() answers void *: PSRAM is taken by name (rule 8) */
    me->get_buf = (uint8_t *)khal_alloc_psram(1U, (size_t)KAPP_DATA_JSON_MAX
                                                  + (size_t)KAPP_ICON_BYTES);
    /* cppcheck-suppress misra-c2012-11.5 ; khal_alloc_psram() answers void *: PSRAM is taken by name (rule 8) */
    me->get_url = (char *)khal_alloc_psram(1U, (size_t)KODE_APPDATA_URL_MAX);
    if ( (NULL == me->get_buf) || (NULL == me->get_url) )
    {
        get_say(req->project, APPDATA_GET_BUSY);
        get_release(me);
        get_reply(req->who, req->project, APPDATA_GET_BUSY, false);
        return Q_HANDLED();
    }
    me->get_who      = req->who;
    me->get_step     = (uint8_t)GET_STEP_JSON;
    me->get_json_len = 0U;
    me->get_icon_len = 0U;
    me->get_tries    = 0U;
    me->get_open     = false;
    me->get_install  = req->install;
    (void)snprintf(me->get_project, sizeof(me->get_project), "%s", req->project);
    (void)snprintf(me->get_url, (size_t)KODE_APPDATA_URL_MAX, "%s", req->url);
    KLOG_N(TAG, "fetching the data folder of '%s'", me->get_project);
    /* The card and the LED from this moment: the first file's open can take
     * as long as a download's. The reports name the folder's app. */
    me->origin      = (uint8_t)APPMGR_ORIGIN_NET;
    me->os_target   = false;
    me->launch      = false;
    me->file[0]     = '\0';
    (void)snprintf(me->project, sizeof(me->project), "%s", me->get_project);
    me->total       = 0U;
    me->written     = 0U;
    me->reported    = 0U;
    me->next_report = APPMGR_PROGRESS;
    progress_publish(me, 0U);
    get_open_file(me, GET_JSON_NAME);
    return Q_TRAN(&AppMgr_fetching);
#else
    KLOG_E(TAG, "this firmware has no network services");
    get_say(req->project, APPDATA_GET_FETCH);
    get_reply(req->who, req->project, APPDATA_GET_FETCH, false);
    return Q_HANDLED();
#endif
}

#if CONFIG_KODEOS_NET
/**
 * @brief Reading an app's data folder from a URL, then waiting for AO_Storage
 *        to write it.
 *
 * Every wait has the deadline timer the other transfers use; the states are
 * mutually exclusive and each disarms it on the way out. The same timer paces
 * the put's tries: a put AO_Storage refuses as busy is asked again after
 * KODE_APPMGR_PUT_RETRY_MS, KODE_APPMGR_PUT_TRIES times. The buffer is this
 * AO's throughout, and whatever is still held is freed on the way out.
 */
static QState AppMgr_fetching(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->idle, APPMGR_OPEN_TICKS, 0U);
            (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            status = Q_HANDLED();
            break;
        }
        case APP_BEAT_SIG: {
            beat_say(me);
            status = Q_HANDLED();
            break;
        }
        case NET_STREAM_OPEN_RSP_SIG: {
            status = get_opened(me, Q_EVT_CAST(StorageOpenRspEvt));
            break;
        }
        case NET_STREAM_DATA_SIG: {
            status = get_chunk(me, Q_EVT_CAST(StorageDataEvt));
            break;
        }
        case APPDATA_PUT_RSP_SIG: {
            AppDataPutRspEvt const * const rsp = Q_EVT_CAST(AppDataPutRspEvt);

            status = Q_HANDLED();
            if ( ((uint8_t)GET_STEP_PUT == me->get_step)
                && (strcmp(rsp->project, me->get_project) == 0) )
            {
                if ( (KODE_DENIED == rsp->rc) && rsp->busy
                    && (KODE_APPMGR_PUT_TRIES > me->get_tries) )
                {
                    /* Nothing was written, and the files are still here. */
                    ++me->get_tries;
                    me->get_step = (uint8_t)GET_STEP_RETRY;
                    (void)QTimeEvt_rearm(&me->idle, APPMGR_PUT_RETRY_TICKS);
                    KLOG_N(TAG, "AO_Storage had no turn for the data folder of "
                                "'%s'; asking again (%u of %u)", me->get_project,
                           (unsigned)me->get_tries,
                           (unsigned)KODE_APPMGR_PUT_TRIES);
                }
                else
                {
                    appdata_get_why_t why = APPDATA_GET_STORE;

                    if ( KODE_OK == rsp->rc )
                    {
                        why = APPDATA_GET_OK;
                    }
                    else if ( KODE_NO_RESOURCES == rsp->rc )
                    {
                        why = APPDATA_GET_FULL;
                    }
                    else if ( KODE_DENIED == rsp->rc )
                    {
                        why = APPDATA_GET_BUSY;
                    }
                    else
                    {
                        /* The folder could not be written. */
                    }
                    get_reply(me->get_who, me->get_project, why,
                              (APPDATA_GET_OK == why)
                              && (0U != me->get_icon_len));
                    get_card_end(me, APPDATA_GET_OK == why);
                    status = Q_TRAN(&AppMgr_idle);
                }
            }
            break;
        }
        case APP_RECV_IDLE_SIG: {
            if ( (uint8_t)GET_STEP_RETRY == me->get_step )
            {
                status = get_put(me);
            }
            else if ( (uint8_t)GET_STEP_PUT == me->get_step )
            {
                KLOG_W(TAG, "AO_Storage never said how the data folder of '%s' "
                            "went", me->get_project);
                status = get_fail(me, APPDATA_GET_STORE);
            }
            else
            {
                KLOG_W(TAG, "the data folder of '%s' was never answered",
                       me->get_project);
                status = get_lost(me, APPDATA_GET_FETCH);
            }
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->idle);
            (void)QTimeEvt_disarm(&me->beat);
            get_release(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            if ( busy_refused(me, e, "fetching an app's data folder") )
            {
                status = Q_HANDLED();
            }
            else
            {
                status = Q_SUPER(&AppMgr_busy);
            }
            break;
        }
    }
    return status;
}
#endif /* CONFIG_KODEOS_NET */

/**
 * @brief What a request that asks for an install or a run is called in the log.
 *
 * @param sig FLASH_REQ_SIG, APP_RUN_REQ_SIG or APP_RECV_REQ_SIG.
 * @return "install", "run" or "terminal install".
 */
static const char *request_name(QSignal sig)
{
    const char *name = "terminal install";

    if ( (QSignal)FLASH_REQ_SIG == sig )
    {
        name = "install";
    }
    else if ( (QSignal)APP_RUN_REQ_SIG == sig )
    {
        name = "run";
    }
    else
    {
        /* APP_RECV_REQ_SIG. */
    }
    return name;
}

/**
 * @brief The parent of every state with work in hand.
 *
 * Answers a question about the next install with `busy`, and settles the late
 * AO_Storage answers owed to a STAT, a replacement or a write given up on, for
 * every child that does not take them itself.
 */
static QState AppMgr_busy(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case STORAGE_CARD_SIG: {
            /* The copies start again from idle, with what this says. */
            backup_card(me, Q_EVT_CAST(StorageCardEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_PATH_RSP_SIG:
        case STORAGE_WRITE_RSP_SIG: {
            (void)keep_owed_answer(me, e);
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PLAN_RSP_SIG: {
            (void)files_owed_answer(me, Q_EVT_CAST(AppFilesPlanRspEvt));   /* only a late answer reaches here */
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PUT_RSP_SIG: {
            (void)put_owed_answer(me, Q_EVT_CAST(AppFilesPutRspEvt));
            status = Q_HANDLED();
            break;
        }
        case APP_ERASE_REQ_SIG: {
            /* A state under this one that names no refusal of its own. */
            KLOG_W(TAG, "busy; the erase of '%s' is refused",
                   Q_EVT_CAST(AppFlashEvt)->file);
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            /* Likewise: an install or a run is told it was not taken. */
            KLOG_W(TAG, "busy; the %s request is refused", request_name(e->sig));
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_EVICT_REQ_SIG: {
            AppEvictReqEvt const * const req = Q_EVT_CAST(AppEvictReqEvt);

            if ( NULL != req->who )
            {
                evict_end(req->who, 0U, false, true);
            }
            status = Q_HANDLED();
            break;
        }
#if CONFIG_KODE_LOWPOWER
        case LOWPOWER_ROUND_SIG: {
            /* Every state under this one holds work that must not be cut. */
            lowpower_ready(me->lp_who, Q_EVT_CAST(LowPowerRoundEvt)->round,
                           true, "app write");
            status = Q_HANDLED();
            break;
        }
        case LOWPOWER_STATE_SIG: {
            backup_lp_busy(me, Q_EVT_CAST(LowPowerStateEvt));
            status = Q_HANDLED();
            break;
        }
#endif
        case APP_FIND_REQ_SIG: {
            AppFindReqEvt const * const req = Q_EVT_CAST(AppFindReqEvt);

            if ( NULL != req->who )
            {
                find_reply(req->who, req->project, NULL, false, true);
            }
            status = Q_HANDLED();
            break;
        }
        case APP_KEEP_ONLY_REQ_SIG: {
            AppKeepOnlyReqEvt const * const req = Q_EVT_CAST(AppKeepOnlyReqEvt);

            if ( NULL != req->who )
            {
                KLOG_W(TAG, "busy; keep-only request for '%s' denied",
                       req->project);
                keep_only_reply(req->who, KODE_DENIED, 0U);
            }
            status = Q_HANDLED();
            break;
        }
        case APPDATA_GET_REQ_SIG: {
            AppDataGetReqEvt const * const req = Q_EVT_CAST(AppDataGetReqEvt);

            if ( NULL != req->who )
            {
                KLOG_W(TAG, "busy; the fetch of the data folder of '%s' is "
                            "refused", req->project);
                get_reply(req->who, req->project, APPDATA_GET_BUSY, false);
            }
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&QHsm_top);
            if ( inst_event(me, e) )
            {
                status = Q_HANDLED();
            }
            break;
        }
    }
    return status;
}

/**
 * @brief Verifying the apps a reset cut out of an install, before anything is served.
 *
 * Entered from the initial transition when NVS held the table of an install
 * that did not end. A step, started by a timer, folds a part of one image's
 * extent into its CRC; every request but a listing is
 * refused as busy, and a listing waits for the directory the recovery leaves,
 * so the launcher is never given a list that is about to change.
 */
static QState AppMgr_recovering(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            /* The first step is the timer's: the initial transition, which a
             * boot task runs for every owner, has done nothing but read NVS. */
            (void)QTimeEvt_rearm(&me->undo_tmo, APPMGR_UNDO_PACE_TICKS);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->undo_tmo);
            status = Q_HANDLED();
            break;
        }
        case APP_UNDO_STEP_SIG: {
            status = undo_step(me);
            break;
        }
        case APP_LIST_REQ_SIG: {
            AppListReqEvt const * const req = Q_EVT_CAST(AppListReqEvt);

            if ( NULL != req->who )
            {
                if ( APPMGR_REC_LIST_MAX > me->rec_list_n )
                {
                    me->rec_list_who[me->rec_list_n]  = req->who;
                    me->rec_list_skip[me->rec_list_n] = req->skip;
                    ++me->rec_list_n;
                }
                else
                {
                    KLOG_W(TAG, "too many listings asked while the apps a reset "
                                "cut out of an install are verified; one is dropped");
                }
            }
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy verifying the apps a reset cut out of an install; "
                        "app_cat request denied");
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/**
 * @brief Whether the victim in hand is kept on the card, from the STAT's answer
 *        and what the copies' table knows of it.
 *
 * The file must be there at the image's length. The table, once it has seen
 * to the app, also knows whether that file is of the image's build: an app it
 * could not copy is not kept, whatever lies under its name. A copy the table
 * counted on that is gone (deleted by hand) makes the app unseen again, so the
 * install that evicts it waits for a new copy. An app the table has not seen
 * to yet is judged by its length; the install waits for it all the same.
 *
 * @param me The AO, asking about the victim at ask_off[ask_idx].
 * @param r  The STAT's answer.
 * @return true when the victim's copy is on the card.
 */
static bool asking_kept(AppMgr * const me, const StoragePathRspEvt *r)
{
    const kapps_dir_t * const d = kdrv_apps_dir();
    bool kept = false;

    for ( uint32_t i = 0U; i < d->count; ++i )
    {
        if ( ((d->e[i].flags & KAPPS_ENTRY_VALID) != 0U)
            && (d->e[i].offset == me->ask_off[me->ask_idx]) )
        {
            appmgr_backup_state_t state = APPMGR_BACKUP_UNSEEN;

            kept = card_has_copy(r, d->e[i].size);
            if ( NULL != me->bk )
            {
                state = appmgr_backup_get(&me->bk->table, d->e[i].seq);
            }
            if ( APPMGR_BACKUP_SKIPPED == state )
            {
                kept = false;
            }
            else if ( (APPMGR_BACKUP_COPIED == state) && (!kept) )
            {
                KLOG_N(TAG, "the copy of '%s' is no longer on the card", me->ask_name);
                appmgr_backup_forget(&me->bk->table, d->e[i].seq);
            }
            else
            {
                /* the table agrees, or has not seen to the app yet */
            }
        }
    }
    return kept;
}

/**
 * @brief Waiting for AO_Storage to say whether the victim in hand has its copy
 *        on the card.
 *
 * Each answer is reported and the next victim asked about, until the end. A
 * STAT nobody answers within the deadline reads as no copy and is owed, as
 * keeping owes it, to the late answer that may still come.
 */
static QState AppMgr_asking(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->idle);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_PATH_RSP_SIG: {
            status = Q_HANDLED();
            if ( card_answer_taken(me, e, &me->ask_stat) )
            {
                evict_entry(me->ask_who, me->ask_name,
                            asking_kept(me, Q_EVT_CAST(StoragePathRspEvt)));
                ++me->ask_idx;
                if ( !evict_next(me) )
                {
                    status = Q_TRAN(&AppMgr_idle);
                }
            }
            break;
        }
        case APP_RECV_IDLE_SIG: {
            status = Q_HANDLED();
            if ( card_answer_lapsed(me, &me->ask_stat, me->ask_name) )
            {
                me->ask_mute = true; /* the rest are not asked: one debt, not many */
                evict_entry(me->ask_who, me->ask_name, false);
                ++me->ask_idx;
                if ( !evict_next(me) )
                {
                    status = Q_TRAN(&AppMgr_idle);
                }
            }
            break;
        }
        default: {
            if ( busy_refused(me, e, "answering which apps an install would "
                                    "evict") )
            {
                status = Q_HANDLED();
            }
            else
            {
                status = Q_SUPER(&AppMgr_busy);
            }
            break;
        }
    }
    return status;
}

/**
 * @brief Waiting for AO_Storage to say whether an app that is not installed
 *        has its copy on the card.
 *
 * The answer is posted to the asker and the AO goes back to idle. A STAT
 * nobody answers within the deadline reads as no copy and is owed, as keeping
 * owes it, to the late answer that may still come.
 */
static QState AppMgr_finding(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->idle);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_PATH_RSP_SIG: {
            status = Q_HANDLED();
            if ( card_answer_taken(me, e, &me->find_stat) )
            {
                /* By name alone: the app is not installed, so there is no
                 * image whose length the file could be held to. */
                find_reply(me->find_who, me->find_name, NULL,
                           card_has_file(Q_EVT_CAST(StoragePathRspEvt)), false);
                me->find_who = NULL;
                status = Q_TRAN(&AppMgr_idle);
            }
            break;
        }
        case APP_RECV_IDLE_SIG: {
            status = Q_HANDLED();
            if ( card_answer_lapsed(me, &me->find_stat, me->find_name) )
            {
                find_reply(me->find_who, me->find_name, NULL, false, false);
                me->find_who = NULL;
                status = Q_TRAN(&AppMgr_idle);
            }
            break;
        }
        default: {
            if ( busy_refused(me, e, "looking for an app") )
            {
                status = Q_HANDLED();
            }
            else
            {
                status = Q_SUPER(&AppMgr_busy);
            }
            break;
        }
    }
    return status;
}

/**
 * @brief Erasing the image headers of the apps a keep-only request removed.
 *
 * One header a step, each step a self-posted event, so the AO answers what
 * arrives in between (a refusal, as the other states give). The directory is
 * already committed. With the last header gone the data folders are next.
 */
static QState AppMgr_scrubbing(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case APP_KEEP_ONLY_STEP_SIG: {
            /* kdrv logs a failed erase; the directory no longer names the app. */
            (void)kdrv_apps_erase_header(me->keep_only_off[me->keep_only_next]);
            ++me->keep_only_next;
            if ( me->keep_only_next < me->keep_only_erased )
            {
                QACTIVE_POST(&me->super, &s_keep_only_step_evt, me);
                status = Q_HANDLED();
            }
            else
            {
                tidy_begin(me, me->keep_only_name, (uint8_t)TIDY_AFTER_KEEP);
                status = tidy_state(me);
            }
            break;
        }
        default: {
            if ( busy_refused(me, e, "erasing apps") )
            {
                status = Q_HANDLED();
            }
            else
            {
                status = Q_SUPER(&AppMgr_busy);
            }
            break;
        }
    }
    return status;
}

/**
 * @brief Waiting for AO_Storage to put the installed app's folders in order.
 *
 * One request at a time, each under its deadline (APPMGR_TIDY_MS, an evicted
 * app's folders APPMGR_RM_MS, an erase APPMGR_WIPE_MS); a refused or timed-out
 * folder is a warning, never a failure. An evicted app's delete refused as
 * busy, behind a removal whose deadline ran out, is asked again
 * (tidy_rm_later()). Other requests are refused, except a
 * listing, which the committed directory answers.
 */
static QState AppMgr_tidying(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->tidy);
            status = Q_HANDLED();
            break;
        }
        case APPDATA_PUT_RSP_SIG: {
            AppDataPutRspEvt const * const rsp = Q_EVT_CAST(AppDataPutRspEvt);
            status = Q_HANDLED();
            if ( !tidy_awaited(me, e) )
            {
                KLOG_D(TAG, "an answer to a put nobody is waiting for");
                break;
            }
            tidy_answered(me);
            if ( KODE_OK != rsp->rc )
            {
                KLOG_W(TAG, "the data folder of '%s' was not written (code "
                            "%d); the rest goes on", me->tidy_name,
                       (int)rsp->rc);
            }
            if ( !tidy_advance(me) )
            {
                tidy_finish(me);
                status = tidy_state(me);
            }
            break;
        }
        case APPDATA_RM_RSP_SIG: {
            AppDataRmRspEvt const * const rsp = Q_EVT_CAST(AppDataRmRspEvt);
            status = Q_HANDLED();
            if ( !tidy_awaited(me, e) )
            {
                KLOG_D(TAG, "an answer to a delete nobody is waiting for");
                break;
            }
            tidy_answered(me);
            /* A busy victim's delete is asked again, except in the one
             * bounded wait before a boot (tidy_late), which stays one. */
            bool const again = ((uint8_t)TIDY_STEP_RM_VICTIM == me->tidy_step)
                && ((uint8_t)KODE_DENIED == rsp->status) && (!me->tidy_late);
            if ( again && tidy_rm_later(me) )
            {
                break;
            }
            /* KODE_ERROR says there was no folder: what a delete is for. A
             * delete whose tries ran out is said by tidy_rm_later(). */
            if ( (!again) && ((uint8_t)KODE_OK != rsp->status)
                && ((uint8_t)KODE_ERROR != rsp->status) )
            {
                KLOG_W(TAG, "the data folder of '%s' was not deleted (code "
                            "%u); the rest goes on", tidy_who(me),
                       (unsigned)rsp->status);
            }
            if ( !tidy_advance(me) )
            {
                tidy_finish(me);
                status = tidy_state(me);
            }
            break;
        }
        case STORAGE_APP_WIPE_RSP_SIG: {
            status = Q_HANDLED();
            if ( !tidy_awaited(me, e) )
            {
                KLOG_D(TAG, "an answer to a wipe nobody is waiting for");
                break;
            }
            tidy_answered(me);
            erase_take_wipe(me, Q_EVT_CAST(StorageAppWipeRspEvt));
            if ( !tidy_advance(me) )
            {
                tidy_finish(me);
                status = tidy_state(me);
            }
            break;
        }
        case APP_TIDY_TIMEOUT_SIG: {
            status = Q_HANDLED();
            if ( me->tidy_swallow )
            {
                me->tidy_swallow = false;   /* the deadline of an answered request */
                break;
            }
            if ( ((uint8_t)TIDY_STEP_RM_AGAIN == me->tidy_step)
                && tidy_rm_again(me) )
            {
                break;
            }
            if ( (uint8_t)TIDY_STEP_RM_AGAIN == me->tidy_step )
            {
                if ( !tidy_advance(me) )
                {
                    tidy_finish(me);
                    status = tidy_state(me);
                }
                break;
            }
            if ( me->tidy_late )
            {
                KLOG_W(TAG, "AO_Storage still has not answered for the data "
                            "folder of '%s'; the install goes on", tidy_who(me));
                tidy_finish(me);
                status = tidy_state(me);
                break;
            }
            KLOG_W(TAG, "AO_Storage did not answer for the data folder of "
                        "'%s'; the rest goes on", tidy_who(me));
            /* Nothing to free: a put's buffer is AO_Storage's. */
            uint8_t const owed = me->tidy_step;
            if ( tidy_advance(me) )
            {
                break;
            }
            if ( tidy_boots(me) )
            {
                /* Nothing more is asked, and the board resets right after:
                 * the request that went unanswered may still be a write, and
                 * AO_Storage answers in order, so its answer is the last
                 * word. Awaited once more, under its own bound. */
                me->tidy_step = owed;
                me->tidy_late = true;
                (void)QTimeEvt_rearm(&me->tidy, APPMGR_TIDY_LATE_TICKS);
                break;
            }
            tidy_finish(me);
            status = tidy_state(me);
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy tidying the data folder of '%s'; request ignored",
                   me->tidy_name);
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_LIST_REQ_SIG: {
            /* The directory is committed before the tidy starts. */
            app_list_page(Q_EVT_CAST(AppListReqEvt));
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy tidying the data folder of '%s'; app_cat request "
                        "denied", me->tidy_name);
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/**
 * @brief Write one chunk of the medium in use, and say where the install goes on.
 *
 * @param me   The AO, in AppMgr_flashing.
 * @param d    The chunk: a medium's data event, or a piece of the held image.
 * @param card The chunk came from AO_Storage, which can read a failed one again.
 * @return The QP status.
 */
static QState flashing_chunk(AppMgr * const me, StorageDataEvt const * const d, bool card)
{
    uint8_t const idx = d->idx;

    if ( card && chunk_again(me, d) )
    {
        return Q_HANDLED();
    }
    if ( !consume_chunk(me, d) )
    {
        if ( me->busy_pending && me->recv_owed )
        {
            /* A terminal's image held in memory has no request to start
             * again from: the host asks again, as when its stream was held
             * back before the wire. Nothing was committed. */
            me->busy_pending = false;
            flash_fail(me, "an app it would evict has no copy on the card yet; "
                           "ask again", KFAIL_BUSY);
            return Q_TRAN(&AppMgr_idle);
        }
        if ( me->busy_pending )
        {
            /* Nothing was committed: the transfer and its medium are let go,
             * the app is copied, and the install starts again. Its asker is
             * told now that it is taken. */
            keep_pause(me);
            me->busy_pending = false;
            req_settle(me, APP_REQ_TAKEN);
            return Q_TRAN(&AppMgr_copying);
        }
        if ( me->files_pending )
        {
            keep_pause(me);
            return files_ask(me, true);
        }
        if ( me->verify_pending )
        {
            return verify_start(me);
        }
        if ( me->keep_pending )
        {
            keep_pause(me);
            return Q_TRAN(&AppMgr_keeping);
        }
        return tidy_state(me);   /* tidying after a commit, else idle */
    }
    (void)QTimeEvt_rearm(&me->idle, APPMGR_CHUNK_TICKS);
    /* Remember the buffer rather than returning it now: the gap is what keeps
     * the GUI alive across the erase. One pacer for however many buffers are
     * waiting - arming it per buffer is what produced two "next" requests for
     * one loan. */
    me->to_return |= (uint8_t)(1U << idx);
    if ( !me->pacing )
    {
        me->pacing = true;
        QTimeEvt_armX(&me->pacer, chunk_gap(), 0U);
    }
    return Q_HANDLED();
}

/**
 * @brief Say, once a second, that a terminal's image held in memory is being
 *        written: the host waits for its `>ok` on each.
 *
 * @param me The AO, writing from `stage` with recv_owed set.
 */
static void recv_wait_say(AppMgr * const me)
{
    /* Bare and static, as the endings of the receive protocol are. */
    static const QEvt wait = QEVT_INITIALIZER(RECV_WAIT_SIG);

    QACTIVE_PUBLISH(&wait, &me->super);
    (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
}

/**
 * @brief Writing a file's, a URL's or the held image's chunks, each buffer
 *        handed back after a gap.
 *
 * @param me The AO.
 * @param e  The event.
 * @return The QP status.
 */
static QState AppMgr_flashing(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->idle, APPMGR_CHUNK_TICKS, 0U);
            if ( me->from_net || me->recv_owed )
            {
                (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            }
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->idle);
            (void)QTimeEvt_disarm(&me->beat);
            status = Q_HANDLED();
            break;
        }
        case APP_BEAT_SIG: {
            /* A download that stops sending makes no report of its own, and
             * a terminal's host hears nothing between its last byte and the
             * `>ok` unless it is told. */
            if ( me->from_net )
            {
                beat_say(me);
            }
            else if ( me->recv_owed )
            {
                recv_wait_say(me);
            }
            else
            {
                /* nobody waits on a file's write */
            }
            status = Q_HANDLED();
            break;
        }
        case APP_CANCEL_REQ_SIG: {
            appmgr_inst_why(APPMGR_WHY_CANCELLED);
            flash_fail(me, "the person went back", KFAIL_WRITE);
            status = Q_TRAN(&AppMgr_idle);
            break;
        }
        case APP_RECV_IDLE_SIG: {
            /* The deadline timer AppMgr_opening shares; see there. */
            appmgr_inst_why(APPMGR_WHY_CUT);
            flash_fail(me, "the medium stopped sending", KFAIL_WRITE);
            status = Q_TRAN(&AppMgr_idle);
            break;
        }
        case STORAGE_DATA_SIG:
        case NET_STREAM_DATA_SIG: {
            status = flashing_chunk(me, Q_EVT_CAST(StorageDataEvt),
                                    (QSignal)STORAGE_DATA_SIG == e->sig);
            break;
        }
        case APP_STAGE_DATA_SIG: {
            StorageDataEvt piece;

            status = Q_HANDLED();      /* an ask left over serves nothing */
            if ( stage_serve(me, &piece) )
            {
                status = flashing_chunk(me, &piece, false);
            }
            break;
        }
        case APP_FLASH_CHUNK_SIG: {
            if ( s_hold )
            {
                /* A station verb is timing something: the next chunk waits. */
                (void)QTimeEvt_rearm(&me->pacer, APPMGR_CHUNK_GAP_TICKS);
            }
            else
            {
                loans_return(me);
            }
            status = Q_HANDLED();
            break;
        }
        /* Serialising for free: a second request while a copy is in flight is
         * refused rather than queued, so two images can never interleave in
         * the same slot. */
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy writing %s (%u%%); request ignored",
                   me->os_target ? "the kodeOS slot" : "the region",
                   (unsigned)((me->written * 100U) / me->total));
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy writing %s (%u%%); app_cat request denied",
                   me->os_target ? "the kodeOS slot" : "the region",
                   (unsigned)((me->written * 100U) / me->total));
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/**
 * @brief Open the read-through's decode session: the file into the check, written nowhere.
 * @param me       The AO; the session is known by it.
 * @param file_len The file's length.
 * @return KODE_OK, or the decoder's refusal (a session already open).
 */
static kode_status_t verify_begin(AppMgr * const me, uint32_t file_len)
{
    return kfw_begin(gate_sink(me, kdrv_image_check_sink()), me, KFW_TARGET_APP,
                     file_len, NULL, NULL);
}

/**
 * @brief End the read-through: the file does not hold together, nothing was given up.
 * @param me  The AO.
 * @param why The log's phrase.
 * @return AppMgr_idle.
 */
static QState verify_fail(AppMgr * const me, const char *why)
{
    kfw_abort_owned(me);
    appmgr_inst_why(APPMGR_WHY_CORRUPT);
    flash_fail(me, why, KFAIL_WRITE);
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief Note why the check refused the image read through, and name it.
 *
 * An image at fault, or one the check refused, is the source's; a decoder that
 * could not run (no PSRAM for the inflater) is not, and says so.
 *
 * @return The log's phrase.
 */
static const char *check_why(void)
{
    const char *why = "the image is cut or damaged; nothing was given up";

    if ( l_appMgr.gate_misnamed && l_appMgr.gate_cut )
    {
        why = APPMGR_CUT_SAID "; nothing was given up";        /* the cause is noted */
    }
    else if ( l_appMgr.gate_misnamed )
    {
        why = APPMGR_MISNAMED_SAID "; nothing was given up";   /* the cause is noted */
    }
    else if ( kfw_foreign() )
    {
        appmgr_inst_why(APPMGR_WHY_WRONG_BOARD);
    }
    else if ( (!kfw_malformed()) && (!kfw_sink_failed()) )
    {
        appmgr_inst_why(APPMGR_WHY_OTHER);
        why = "the image could not be read through; nothing was given up";
    }
    else
    {
        appmgr_inst_why(APPMGR_WHY_CORRUPT);
    }
    return why;
}

/**
 * @brief End the read-through on the decoder's refusal, named for its cause.
 *
 * @param me The AO.
 * @return AppMgr_idle.
 */
static QState verify_refused(AppMgr * const me)
{
    return verify_fail(me, check_why());
}

/**
 * @brief The file reads through whole, or needs no reading: go on with the install.
 * @param me The AO.
 * @return AppMgr_idle.
 */
static QState verify_resume(AppMgr * const me)
{
    me->verify_done    = true;
    me->verify_restart = true;
    medium_close(me);
    install_again(me);        /* a failed post calls flash_fail() itself */
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief Read the file or the download through once, then start the install again.
 *
 * The chunks are the install's own, one buffer at a time, paced like
 * AppMgr_flashing's; they go through the decoder into kdrv_image_check's sink
 * and are written nowhere, but a download's are also kept whole in `stage`,
 * which the install then reads. A .kfw container is judged as the image it
 * carries, and its digest is compared before the source is called whole: the
 * install's own pass places the image, and so evicts, at the header.
 */
static QState AppMgr_verifying(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->idle, APPMGR_OPEN_TICKS, 0U);
            (void)QTimeEvt_rearm(&me->beat, APPMGR_WAIT_BEAT_TICKS);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->idle);
            (void)QTimeEvt_disarm(&me->beat);
            (void)QTimeEvt_disarm(&me->pacer);
            me->pacing    = false;
            me->to_return = 0U;
            kfw_abort_owned(me);
            status = Q_HANDLED();
            break;
        }
        case APP_BEAT_SIG: {
            /* The read makes no report of its own: say the same percent again. */
            beat_say(me);
            status = Q_HANDLED();
            break;
        }
        case APP_CANCEL_REQ_SIG: {
            status = verify_fail(me, "the person went back");
            break;
        }
        case APP_RECV_IDLE_SIG: {
            status = verify_fail(me, "the medium stopped sending");
            break;
        }
        case STORAGE_OPEN_RSP_SIG:
        case NET_STREAM_OPEN_RSP_SIG: {
            StorageOpenRspEvt const * const rsp = Q_EVT_CAST(StorageOpenRspEvt);

            if ( (uint8_t)KODE_OK != rsp->status )
            {
                me->net_held = false;            /* nothing was opened */
                status = verify_fail(me, "the image could not be read through; "
                                         "nothing was given up");
                break;
            }
            if ( me->from_net && (0U < rsp->size) && !stage_room(me, rsp->size) )
            {
                /* Not the image's fault: there is nowhere to hold it whole. */
                appmgr_inst_why(APPMGR_WHY_OTHER);
                status = verify_fail(me, "no room in PSRAM to hold the image "
                                         "whole; nothing was given up");
                break;
            }
            me->stage_len  = 0U;
            me->stage_said = rsp->size;
            if ( verify_begin(me, rsp->size) != KODE_OK )
            {
                /* Another owner holds the one decoder: not the file's fault. */
                appmgr_inst_why(APPMGR_WHY_OTHER);
                status = verify_fail(me, "the decoder is busy; nothing was given up");
                break;
            }
            me->verify_opened = true;
            (void)QTimeEvt_rearm(&me->idle, APPMGR_CHUNK_TICKS);
            medium_read(me);
            medium_read(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_DATA_SIG:
        case NET_STREAM_DATA_SIG: {
            StorageDataEvt const * const d = Q_EVT_CAST(StorageDataEvt);

            if ( !me->verify_opened )
            {
                /* The install's own second read, asked before it was stopped
                 * at its plan: AO_Storage serves it while the first reader is
                 * still open, ahead of the close and the open this state
                 * asked for, so its chunk (or its end of file) lands here
                 * before the open's answer. It is nobody's: AO_Storage's close
                 * takes every buffer back, and a NEXT would only start a read
                 * on the reader that is opened next. */
                KLOG_D(TAG, "a chunk of the first reader, before the source was opened again");
                status = Q_HANDLED();
                break;
            }
            if ( (uint8_t)KODE_OK != d->status )
            {
                const char *why = "read from storage failed";

                if ( me->from_net )
                {
                    appmgr_inst_why(APPMGR_WHY_CUT);
                    why = "the download stopped; nothing was given up";
                }
                status = verify_fail(me, why);
                break;
            }
            if ( d->eof )
            {
                if ( me->from_net && (me->stage_len < me->stage_said) )
                {
                    /* The check judges the image, not what trails it: the
                     * write from the copy would take it as whole. */
                    appmgr_inst_why(APPMGR_WHY_CUT);
                    status = verify_fail(me, "the download ended before its "
                                             "length; nothing was given up");
                    break;
                }
                if ( kfw_end() != KODE_OK )
                {
                    status = verify_refused(me);
                    break;
                }
                /* A container's blocks are the install's to take, on its
                 * own pass: the ones this pass kept go now, not at the next
                 * session's begin. */
                block_discard();
                KLOG_I(TAG, "'%s' reads through whole", me->file);
                if ( me->from_net )
                {
                    KLOG_I(TAG, "%lu bytes held in memory for the install",
                           (unsigned long)me->stage_len);
                }
                status = verify_resume(me);
                break;
            }
            const uint8_t * const buf = medium_buf(me, d->idx);
            if ( NULL == buf )
            {
                status = verify_fail(me, "the medium handed back a buffer that "
                                         "does not exist");
                break;
            }
            if ( me->from_net && !stage_put(me, buf, (uint32_t)d->len) )
            {
                appmgr_inst_why(APPMGR_WHY_OTHER);
                status = verify_fail(me, "no room in PSRAM to hold the image "
                                         "whole; nothing was given up");
                break;
            }
            if ( kfw_feed(buf, d->len) != KODE_OK )
            {
                status = verify_refused(me);
                break;
            }
            (void)QTimeEvt_rearm(&me->idle, APPMGR_CHUNK_TICKS);
            /* The buffer goes back after the pacer's gap, as AppMgr_flashing's
             * does: the glass and the log run between two chunks. */
            me->to_return |= (uint8_t)(1U << d->idx);
            if ( !me->pacing )
            {
                me->pacing = true;
                QTimeEvt_armX(&me->pacer, APPMGR_CHUNK_GAP_TICKS, 0U);
            }
            status = Q_HANDLED();
            break;
        }
        case APP_FLASH_CHUNK_SIG: {
            loans_return(me);
            status = Q_HANDLED();
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy reading '%s' through; request ignored", me->file);
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy reading '%s' through; app_cat request denied", me->file);
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/**
 * @brief One chunk of the mailbox's name pass: read through the gate alone,
 *        until the gate has judged the image.
 *
 * Nothing is planned or committed. A right name starts the adoption again
 * from the top (files_resume()), its plan now free to commit. Only the
 * package's own fault consumes the mailbox, since the same bytes fail the
 * same way at every boot: a wrong name or a cut image (the gate), a container
 * that is not well formed or a digest that does not match (kfw_malformed()).
 * Anything else - a mailbox that cannot be read, no PSRAM for the gate's head
 * or the inflater - leaves it for the next boot, as AppMgr_adopting leaves it
 * after a failure mid-copy. The mailbox has no install record, so no why= is
 * kept, as for the adoption itself.
 *
 * @param me  The AO, its name pass open (verify_begin()).
 * @param rst What the mailbox's read answered.
 * @param wst What the decoder made of the chunk; KODE_ERROR when not read.
 * @param n   The chunk's length.
 * @return The QP status.
 */
static QState adopt_name_step(AppMgr * const me, kode_status_t rst,
                              kode_status_t wst, size_t n)
{
    kode_status_t st = wst;

    if ( (KODE_OK == rst) && (KODE_OK == st) && !me->gate_judged )
    {
        me->consumed += (uint32_t)n;
        if ( me->consumed < me->src_len )
        {
            (void)QTimeEvt_rearm(&me->pacer, APPMGR_CHUNK_GAP_TICKS);
            return Q_HANDLED();
        }
        st = kfw_end();         /* the stream ended unjudged: its end judges */
    }
    bool const at_fault = (KODE_OK == rst) && (KODE_OK != st)
                          && (me->gate_misnamed || kfw_malformed());

    kfw_abort_owned(me);        /* stopped as soon as the gate has judged */
    block_discard();
    me->name_pass = false;
    if ( (KODE_OK == rst) && (KODE_OK == st) && !me->gate_misnamed )
    {
        me->name_read = true;
        return files_resume(me);
    }
    if ( me->gate_misnamed )
    {
        KLOG_E(TAG, "adoption refused: %s; mailbox discarded (no app evicted)",
               gate_said(me));
        (void)kdrv_apps_pending_consume();
    }
    else if ( at_fault )
    {
        KLOG_E(TAG, "adoption refused: %s; mailbox discarded", check_why());
        (void)kdrv_apps_pending_consume();
    }
    else if ( KODE_OK != rst )
    {
        KLOG_E(TAG, "the mailbox could not be read for its image's name; "
                    "mailbox left intact");
    }
    else
    {
        KLOG_E(TAG, "the image's name could not be read through: the decoder "
                    "or the gate could not run; mailbox left intact");
    }
    keep_clear(me);
    return Q_TRAN(&AppMgr_idle);
}

/** One chunk per APP_FLASH_CHUNK_SIG, paced like the file path. Sibling of
 *  AppMgr_flashing, but its source is kdrv_apps_pending_read - it never
 *  talks to AO_Storage. */
static QState AppMgr_adopting(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case APP_FLASH_CHUNK_SIG: {
            size_t const left = me->src_len - me->consumed;
            size_t       n    = (size_t)KODE_RECV_CHUNK;
            if ( left < n )
            {
                n = left;
            }
            /* Read into `chunk` FIRST, then feed only what the read
             * just filled: the write must never run on a stale buffer, so a
             * failed read leaves wst at KODE_ERROR and skips the feed. */
            kode_status_t const rst = kdrv_apps_pending_read(me->consumed, me->chunk, n);
            kode_status_t wst = KODE_ERROR;
            if ( KODE_OK == rst )
            {
                wst = xfer_feed(me, me->chunk, n);
            }
            if ( me->name_pass )
            {
                status = adopt_name_step(me, rst, wst, n);
                break;
            }
            if ( (KODE_OK == rst) && (KODE_OK != wst) && me->busy_pending )
            {
                /* The decoder's own plan, made with the container's real
                 * length, evicts an app with no copy yet. Nothing was
                 * committed. The session is closed here because the mailbox
                 * never sets `writing`, which is what keep_pause() closes it by. */
                xfer_abort(me);
                adopt_wait(me);
                status = Q_TRAN(&AppMgr_idle);
                break;
            }
            if ( (KODE_OK == rst) && (KODE_OK != wst) && me->keep_pending )
            {
                /* The same plan found victims the walk of the mailbox did
                 * not: take their CRC, then adopt again. Nothing was
                 * committed, and the session is closed as above. */
                xfer_abort(me);
                KLOG_I(TAG, "adoption paused for the CRC of the apps it evicts");
                keep_pause(me);
                status = Q_TRAN(&AppMgr_keeping);
                break;
            }
            if ( (KODE_OK == rst) && (KODE_OK != wst) && me->gate_misnamed )
            {
                /* Its files are named for another app: the same bytes fail
                 * the same way at every boot. Nothing of the image reached
                 * the region, so every app the plan evicted comes back. */
                xfer_abort(me);
                me->os_target = false;
                undo_restore(me);
                keep_clear(me);
                KLOG_E(TAG, "adoption refused: %s; mailbox discarded",
                       gate_said(me));
                (void)kdrv_apps_pending_consume();
                status = Q_TRAN(&AppMgr_idle);
                break;
            }
            if ( (KODE_OK != rst) || (KODE_OK != wst) )
            {
                /* An I/O failure mid-copy says nothing of the image: the
                 * mailbox stays, and the next boot copies it again. */
                xfer_abort(me);
                me->os_target = false;
                undo_restore(me);
                keep_clear(me);
                KLOG_E(TAG, "adoption failed mid-copy; mailbox left intact");
                status = Q_TRAN(&AppMgr_idle);
                break;
            }
            me->consumed += (uint32_t)n;
            if ( me->consumed < me->src_len )
            {
                /* rearm: a stale chunk may have found the pacer armed. */
                (void)QTimeEvt_rearm(&me->pacer, APPMGR_CHUNK_GAP_TICKS);
                status = Q_HANDLED();
                break;
            }
            adopt_finish(me);
            if ( (!me->tidy_on) && (!me->put_on) )
            {
                undo_restore(me);  /* a failed adoption gives back what its write never reached */
                keep_clear(me);    /* every way adoption ends ends its round;
                                    * a tidying one ends it in tidy_finish() */
            }
            status = tidy_state(me);
            break;
        }
        /* Anything else waits: adoption runs once, at boot, briefly. */
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_ERASE_REQ_SIG:
        case APP_LIST_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "adopting the mailbox app; request ignored");
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "adopting the mailbox app; app_cat request denied");
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/**
 * @brief The silence a terminal transfer may keep, in QP ticks, by the port it rides.
 *
 * @param me The AO, with the request's port noted.
 * @return APPMGR_RECV_IDLE_BLE_TICKS over BLE, APPMGR_RECV_IDLE_TICKS otherwise.
 */
static uint32_t recv_idle_ticks(const AppMgr * const me)
{
    uint32_t ticks = APPMGR_RECV_IDLE_TICKS;

    if ( (uint8_t)KODE_CONSOLE_SRC_BLE == me->recv_src )
    {
        ticks = APPMGR_RECV_IDLE_BLE_TICKS;
    }
    return ticks;
}

/**
 * @brief The same bound in milliseconds, for the log.
 *
 * @param me The AO, with the request's port noted.
 * @return KODE_RECV_IDLE_BLE_MS over BLE, KODE_RECV_IDLE_MS otherwise.
 */
static uint32_t recv_idle_ms(const AppMgr * const me)
{
    uint32_t ms = KODE_RECV_IDLE_MS;

    if ( (uint8_t)KODE_CONSOLE_SRC_BLE == me->recv_src )
    {
        ms = KODE_RECV_IDLE_BLE_MS;
    }
    return ms;
}

/**
 * @brief Whether the launch must wait, because the answer to a BLE install is
 *        still queued for the link.
 *
 * The `>ok` the host waits for goes out before the board resets into the new
 * app; one still queued then is lost, and the phone retries against a running
 * app. The wait is bounded: a link that never drains does not hold the board.
 *
 * @param me The AO.
 * @return true to look again after another APPMGR_ANSWER_DRAIN_TICKS.
 */
static bool launch_waits(AppMgr * const me)
{
    bool waits = false;

#if CONFIG_KODEOS_BLE_CONSOLE
    if ( ((uint8_t)KODE_CONSOLE_SRC_BLE == me->recv_src)
        && (0U < kdrv_ble_console_backlog()) )
    {
        if ( me->answer_polls < (APPMGR_ANSWER_BLE_TICKS / APPMGR_ANSWER_DRAIN_TICKS) )
        {
            ++me->answer_polls;
            waits = true;
        }
        else
        {
            KLOG_W(TAG, "the BLE console still holds %u bytes after %u ms; "
                        "launching anyway",
                   (unsigned)kdrv_ble_console_backlog(),
                   (unsigned)KODE_RECV_DRAIN_BLE_MS);
        }
    }
#else
    (void)me;
#endif
    return waits;
}

/**
 * @brief Put the chunk staged in `chunk` into the held image and the check.
 *
 * @param me The AO, in AppMgr_receiving, staging.
 * @return KODE_OK, or an error that stops the holding (the wire still drains).
 */
static kode_status_t recv_stage_feed(AppMgr * const me)
{
    if ( !stage_put(me, me->chunk, me->recv_fill) )
    {
        appmgr_inst_why(APPMGR_WHY_OTHER);
        KLOG_E(TAG, "install: no room in PSRAM to hold the image whole; "
                    "draining the rest of the transfer");
        return KODE_ERROR;
    }
    if ( kfw_feed(me->chunk, me->recv_fill) != KODE_OK )
    {
        KLOG_E(TAG, "install: %s (at %u/%u bytes); draining the rest of the "
                    "transfer", check_why(),
               (unsigned)me->recv_wire, (unsigned)me->recv_size);
        return KODE_ERROR;
    }
    return KODE_OK;
}

/**
 * @brief Hold a terminal's wire in PSRAM from its first chunk: its plan evicts.
 *
 * appmgr_place() stopped at the header, before the sink opened, so nothing
 * was written or given up. The region's session is let go, and the first
 * chunk, which carries the header, goes into `stage` and into the check;
 * every later chunk follows it, and the image is written once the wire has
 * ended and the check has passed (recv_held()). A header past the first chunk
 * would leave bytes neither held nor checked: the install ends instead.
 *
 * @param me The AO, in AppMgr_receiving, the first chunk staged in `chunk`.
 * @return KODE_OK when the wire is held; an error stops the writing.
 */
static kode_status_t recv_stage(AppMgr * const me)
{
    me->verify_pending = false;
    xfer_abort(me);
    me->writing = false;
    if ( me->recv_wire != me->recv_fill )
    {
        appmgr_inst_why(APPMGR_WHY_OTHER);
        KLOG_E(TAG, "install: the image's header came after its first chunk; "
                    "draining the rest of the transfer");
        return KODE_ERROR;
    }
    if ( !stage_room(me, me->recv_size) )
    {
        appmgr_inst_why(APPMGR_WHY_OTHER);
        KLOG_E(TAG, "install: no room in PSRAM to hold the image whole; "
                    "draining the rest of the transfer");
        return KODE_ERROR;
    }
    if ( verify_begin(me, me->recv_size) != KODE_OK )
    {
        appmgr_inst_why(APPMGR_WHY_OTHER);
        KLOG_E(TAG, "install: the decoder is busy; draining the rest of the "
                    "transfer");
        return KODE_ERROR;
    }
    me->staging   = true;
    me->stage_len = 0U;
    KLOG_I(TAG, "the image is held in memory and read through before this "
                "install gives anything up");
    return recv_stage_feed(me);
}

/**
 * @brief Take the chunk staged in `chunk`: into the region, or into the held
 *        image and the check.
 *
 * @param me The AO, in AppMgr_receiving.
 * @return KODE_OK, or an error that stops the writing (the wire still drains).
 */
static kode_status_t recv_feed(AppMgr * const me)
{
    if ( me->staging )
    {
        return recv_stage_feed(me);
    }
    kode_status_t const st = xfer_feed(me, me->chunk, me->recv_fill);
    if ( (KODE_OK != st) && me->verify_pending )
    {
        return recv_stage(me);   /* the header's plan evicts */
    }
    if ( KODE_OK != st )
    {
        xfer_why();
        KLOG_E(TAG, "install: write failed at %u/%u bytes; "
                    "draining the rest of the transfer",
               (unsigned)me->recv_wire, (unsigned)me->recv_size);
    }
    return st;
}

/**
 * @brief Close an install: verify or abort the write session, publish the
 *        outcome, and say what to do next.
 *
 * @param me      The AO.
 * @param ok      Every byte the host promised arrived and checksummed.
 * @param stalled When @p ok is false: the host went quiet (kcli error 6), not
 *                a refused or damaged transfer (error 5).
 * @return AppMgr_launching when the install succeeded and a boot was asked
 *         for, AppMgr_idle otherwise.
 */
static QState recv_close(AppMgr * const me, bool ok, bool stalled)
{
    bool good = ok;   /* the install's outcome, as each step below finds it */

    /* Open means announced: the session opens in the same step that
     * publishes the ready and its 0 %, so only an install the glass has
     * already seen start owes it a failure. A stream held back for a copy
     * said its 0 % while it waited. */
    bool announced = me->writing || me->staging;

    if ( (NULL != me->bk) && me->bk->held_said )
    {
        me->bk->held_said = false;
        announced = true;
    }

    QTimeEvt_disarm(&me->idle);

    if ( me->writing )
    {
        if ( good )
        {
            kode_status_t const st = xfer_end(me);
            me->writing = false;
            if ( KODE_OK != st )
            {
                good = false;
                xfer_why();
                KLOG_E(TAG, "install failed: the written image did not verify");
            }
        }
        else
        {
            xfer_abort(me);
            me->writing = false;
        }
    }
    if ( me->staging )
    {
        kfw_abort_owned(me);    /* the check's session; nothing was given up */
        me->staging = false;
    }

    if ( good && me->os_target )
    {
        /* No directory, no upsert: the slot holds exactly one image, and
         * the bootloader's own PENDING_VERIFY/confirm dance protects it.
         * The `>ok` goes out first and the switch waits for the drain, the
         * way an app's launch does - AO_Boot resets the board, and an answer
         * still in AO_Log's queue would die with it. */
        kdrv_slot_desc_t desc;
        if ( kdrv_slot_desc(&desc) == KODE_OK )
        {
            KLOG_N(TAG, "kodeOS slot now holds '%s' v%s (%s %s, IDF %s)",
                   desc.project, desc.version, desc.date, desc.time,
                   desc.idf_ver);
        }
        KLOG_N(TAG, "install dst=os complete (%u bytes); switching to the "
                    "new kodeOS", (unsigned)me->written);
        appmgr_inst_os_installed();   /* told before the `>ok` */
        QACTIVE_PUBLISH(&s_recv_done_evt, &me->super);
        return Q_TRAN(&AppMgr_launching);
    }
    if ( good && me->bypass )
    {
        /* Parked, not installed, as flash_finish() says for a medium: the
         * mailbox has no directory and holds a container, not an image. */
        KLOG_N(TAG, "parked %u bytes in the mailbox; `install src=\"pending\" "
                    "dst=...` installs it", (unsigned)me->written);
        me->bypass = false;
        QACTIVE_PUBLISH(&s_flash_done_evt.super, &me->super);   /* names no app */
        QACTIVE_PUBLISH(&s_recv_done_evt, &me->super);
        return Q_TRAN(&AppMgr_idle);
    }
    if ( good && me->files_asked )
    {
        /* Cannot happen: a wire whose package carries files is held in
         * `stage` and written from there (files_resume()), so the stream
         * never closes with its files' answer in. Kept as the guard that a
         * package with files is never committed without its files. */
        KLOG_E(TAG, "install failed: a streamed package reached its files; "
                    "nothing committed");
        appmgr_inst_why(APPMGR_WHY_OTHER);
        block_discard();
        good = false;
    }
    if ( good )
    {
        char name[32];   /* esp_app_desc_t.project_name is 32 bytes */
        const char *const why = region_install(me, (uint32_t)me->written,
                                               name, sizeof(name));
        if ( NULL != why )
        {
            KLOG_E(TAG, "install failed: %s", why);
            block_discard();
            good = false;
        }
        else
        {
            /* The done, the `>ok` and the launch wait for the folders. */
            tidy_begin(me, name, (uint8_t)TIDY_AFTER_RECV);
            return tidy_state(me);
        }
    }

    /* Refused for now, not failed: an app the image evicts has no copy yet
     * (appmgr_place() plans a compressed image for more than its wire). */
    bool const busy = me->busy_pending && (!stalled);

    if ( stalled )
    {
        appmgr_inst_why(APPMGR_WHY_STALLED);
    }
    else if ( busy )
    {
        appmgr_inst_why(APPMGR_WHY_KEEP);
    }
    else
    {
        /* the reason was given where the install failed */
    }
    appmgr_inst_failed((uint32_t)progress_pct(me));   /* told before the `>err` */
    me->os_target = false;
    me->bypass    = false;
    undo_restore(me);   /* the apps its write never reached come back */
    keep_clear(me);     /* a failed install owes no folder to the apps it evicted */
    if ( busy )
    {
        KLOG_N(TAG, "install refused for now: an app it would evict has no copy "
                    "on the card yet; ask again");
        QACTIVE_PUBLISH(&s_recv_again_evt, &me->super);
        if ( announced )
        {
            QACTIVE_PUBLISH(&s_flash_busy_fail_evt.super, &me->super);
        }
    }
    else
    {
        if ( stalled )
        {
            QACTIVE_PUBLISH(&s_recv_stall_evt, &me->super);
        }
        else
        {
            QACTIVE_PUBLISH(&s_recv_fail_evt, &me->super);
        }
        if ( announced )
        {
            QACTIVE_PUBLISH(&s_flash_fail_evt.super, &me->super);
        }
    }
    return Q_TRAN(&AppMgr_idle);
}

/**
 * @brief The held wire has ended and its CRC holds: close the check, then
 *        write the image from memory.
 *
 * The write's own pass places the image, and so evicts, at its header; the
 * console's `>ok` or `>err` comes at its end (recv_owed).
 *
 * @param me The AO, in AppMgr_receiving, staging.
 * @return AppMgr_flashing; recv_close()'s state when the check refuses it.
 */
static QState recv_held(AppMgr * const me)
{
    if ( kfw_end() != KODE_OK )
    {
        KLOG_E(TAG, "install failed: %s", check_why());
        return recv_close(me, false, false);
    }
    /* The blocks are the write's to take, on its own pass. */
    block_discard();
    me->staging     = false;
    me->verify_done = true;
    me->recv_owed   = true;
    me->from_stage  = true;
    (void)QTimeEvt_disarm(&me->idle);
    KLOG_I(TAG, "the image reads through whole (%u bytes); writing it from memory",
           (unsigned)me->stage_len);
    return transfer_start(me, me->stage_len, (uint8_t)KDRV_MEDIUM_COUNT);
}

/**
 * @brief Receiving an image the console streams in (`install src="terminal"`).
 *
 * RECV_DATA_SIG comes from the console reader task, one KODE_RECV_CHUNK at a
 * time. Each is CRC'd and written; after a failed write the rest is still
 * drained, because the host sends @c me->recv_size bytes whatever happens. An
 * image whose plan evicts is held in PSRAM and checked instead, and written
 * once the wire has ended (recv_stage(), recv_held()).
 */
static QState AppMgr_receiving(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->idle, APPMGR_RECV_LONGSTOP_TICKS, 0U);
            status = Q_HANDLED();
            break;
        }
        case CONSOLE_RAW_RSP_SIG: {
            ConsoleRawRspEvt const * const rsp = Q_EVT_CAST(ConsoleRawRspEvt);
            if ( (uint8_t)KODE_OK != rsp->status )
            {
                /* AO_Log refused to arm (raw mode was somehow already on).
                 * Nothing is open and nothing was streamed; just close. */
                status = recv_close(me, false, false);
                break;
            }

            /* The console is raw and the host waits for `>|ready`: now make
             * room in the region and open the write session, the same way the
             * mailbox path does. The slot and the mailbox need no room: each
             * holds one image. */
            if ( me->os_target || me->bypass )
            {
                const char *what = "mailbox";
                if ( me->os_target )
                {
                    me->sink = kdrv_slot_sink();
                    what     = "slot";
                }
                if ( xfer_begin(me, (uint8_t)KFW_TARGET_OS,
                               (uint32_t)me->total) != KODE_OK )
                {
                    KLOG_E(TAG, "install failed: cannot open the %s for "
                                "writing", what);
                    QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
                    status = recv_close(me, false, false);
                    break;
                }
                me->writing = true;
                (void)QTimeEvt_rearm(&me->idle, recv_idle_ticks(me));
                QACTIVE_PUBLISH(&s_recv_ready_evt, &me->super);
                progress_publish(me, 0U);
                status = Q_HANDLED();
                break;
            }
            kapps_plan_t plan;
            kapps_dir_t  dir = *kdrv_apps_dir();
            if ( kdrv_apps_plan(&dir, kdrv_apps_region_size(),
                               (uint32_t)me->total,
                               replacing_idx(&dir, me->recv_name),
                               backup_copied(me, &dir), &plan)
                != KODE_OK )
            {
                KLOG_E(TAG, "install failed: %lu bytes will not fit even "
                            "after evicting everything",
                            (unsigned long)me->total);
                appmgr_inst_why(APPMGR_WHY_NO_ROOM);
                QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
                status = recv_close(me, false, false);
                break;
            }
            /* The request was refused while an app this plan evicts had no
             * copy the card could take; what is known of a copy may have
             * changed since (a card mounted), so the plan is judged again
             * before the wire is taken. */
            if ( backup_blocks(me, &dir, &plan) )
            {
                QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
                me->busy_pending = true;
                status = recv_close(me, false, false);
                break;
            }
            /* A plan that evicts commits nothing here: the decoder's header
             * stops it (verify_defer()), and the wire is held whole in
             * memory from its first chunk (recv_stage()). */
            if ( (0U == plan.evict_count) && !plan_commit(me, &dir, &plan) )
            {
                KLOG_E(TAG, "install failed: cannot update the directory");
                appmgr_inst_why(APPMGR_WHY_WRITE);
                QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
                status = recv_close(me, false, false);
                break;
            }
            me->sink            = kdrv_apps_sink();
            me->sink_ctx.offset = plan.offset;
            if ( xfer_begin(me, (uint8_t)KFW_TARGET_APP,
                           (uint32_t)me->total) != KODE_OK )
            {
                KLOG_E(TAG, "install failed: cannot open the region for writing");
                QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
                status = recv_close(me, false, false);
                break;
            }
            me->dst_offset = plan.offset;
            me->writing    = true;

            /* Tighten the watchdog from the long-stop insurance to the
             * real between-chunk deadline - only now, because armed at 5 s
             * from the start it would have been counting through the erases
             * above, and a big extent erases for longer than the whole
             * deadline. */
            (void)QTimeEvt_rearm(&me->idle, recv_idle_ticks(me));
            /* The host may start streaming. This is `>|ready`, and the 0 %
             * that raises the Opening sheet and the LED's pulse - the write
             * is announced with the wire, never before it. */
            QACTIVE_PUBLISH(&s_recv_ready_evt, &me->super);
            progress_publish(me, 0U);
            status = Q_HANDLED();
            break;
        }
        case RECV_DATA_SIG: {
            RecvDataEvt const * const d = Q_EVT_CAST(RecvDataEvt);
            /* Still hearing from the host: push the deadline out. rearm, not
             * armX - armX asserts on a timer that is already ticking
             * (Q_REQUIRE 450 in qf_time.c), and this one always is here. */
            (void)QTimeEvt_rearm(&me->idle, recv_idle_ticks(me));

            me->recv_crc = khal_crc32(me->recv_crc, d->data, d->len);

            /* Stage; write only whole chunks (see AppMgr.chunk). The write
             * grants the `>|ack`, so it falls while the host is silent. A
             * failed write stops the writing, never the draining or the acks:
             * the host still owes the full count. */
            uint16_t off = 0U;
            while ( off < d->len )
            {
                uint32_t const room = (uint32_t)KODE_RECV_CHUNK - me->recv_fill;
                uint32_t const left = (uint32_t)(d->len - off);
                uint32_t const take = (left < room) ? left : room;
                (void)memcpy(&me->chunk[me->recv_fill], &d->data[off], take);
                me->recv_fill += take;
                off           += (uint16_t)take;
                me->recv_wire += take;

                if ( ((uint32_t)KODE_RECV_CHUNK > me->recv_fill)
                    && (me->recv_wire < me->recv_size) )
                {
                    continue;              /* chunk still filling */
                }
                bool const whole = ((uint32_t)KODE_RECV_CHUNK == me->recv_fill);
                if ( me->recv_ok && (recv_feed(me) != KODE_OK) )
                {
                    me->recv_ok = false;   /* recv_feed() said why */
                }
                /* A failed write stops `written`, and the reports with it. */
                progress_report(me);
                me->recv_fill = 0U;
                if ( whole )
                {
                    /* Also for the final chunk when it lands exactly full:
                     * the host waits for this ack before it starts listening
                     * for the terminator. A final *partial* chunk earns none,
                     * and the host knows not to expect one. */
                    QACTIVE_PUBLISH(&s_recv_ack_evt, &me->super);
                }
            }

            if ( me->recv_wire < me->recv_size )
            {
                status = Q_HANDLED();
                break;
            }

            bool const crc_ok = (me->recv_crc == me->recv_want);
            if ( me->recv_ok && !crc_ok )
            {
                appmgr_inst_why(APPMGR_WHY_CORRUPT);
                KLOG_E(TAG, "install failed: CRC mismatch (got 0x%08lx, "
                            "wanted 0x%08lx)",
                       (unsigned long)me->recv_crc, (unsigned long)me->recv_want);
            }
            if ( me->staging && me->recv_ok && crc_ok )
            {
                status = recv_held(me);
                break;
            }
            status = recv_close(me, me->recv_ok && crc_ok, false);
            break;
        }
        case APP_RECV_IDLE_SIG: {
            KLOG_E(TAG, "install failed: no data for %u ms at %u/%u bytes; "
                        "the host is presumed gone",
                   (unsigned)recv_idle_ms(me),
                   (unsigned)me->recv_wire, (unsigned)me->recv_size);
            /* The reader task may still be mid-transfer; tell AO_Log to
             * abandon raw mode rather than leave it waiting for bytes that
             * are never coming. A transfer that finished on the wire never
             * reaches here - the reader already disarmed itself. */
            QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
            status = recv_close(me, false, true);
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy receiving an installed image; request ignored");
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        /* app_cat is a request a console command waits synchronously on, so
         * it must not be dropped without an answer while an image is
         * streaming in. */
        case APP_CAT_REQ_SIG: {
            KLOG_W(TAG, "busy receiving an installed image; "
                        "app_cat request denied");
            app_cat_deny(me);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}

/**
 * @brief The pause between "installed" and "booting", after a terminal install
 *        that boots.
 *
 * Gives AO_Log's lower-priority task time to put `>ok` on the wire before
 * AO_Boot resets the board.
 */
static QState AppMgr_launching(AppMgr * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case Q_ENTRY_SIG: {
            me->answer_polls = 0U;
            QTimeEvt_armX(&me->answer, APPMGR_ANSWER_DRAIN_TICKS, 0U);
            status = Q_HANDLED();
            break;
        }
        case APP_RECV_LAUNCH_SIG: {
            if ( launch_waits(me) )
            {
                (void)QTimeEvt_rearm(&me->answer, APPMGR_ANSWER_DRAIN_TICKS);
                status = Q_HANDLED();
                break;
            }
            if ( me->os_target )
            {
                /* `dst=os`: the launch is AO_Boot's switch. Back to
                 * idle first, exactly as flash_finish() does, so a refused
                 * switch leaves this AO ready rather than half-way. */
                me->os_target = false;
                boot_os_switch_request();   /* AO_Boot selects otadata and resets */
            }
            else
            {
                region_launch(me->file);   /* resets on success */
            }
            status = Q_TRAN(&AppMgr_idle); /* only reached if it could not */
            break;
        }
        case FLASH_REQ_SIG:
        case APP_RUN_REQ_SIG:
        case APP_RECV_REQ_SIG: {
            KLOG_W(TAG, "busy launching an installed app; request ignored");
            busy_deny(e);
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&AppMgr_busy);
            break;
        }
    }
    return status;
}
