/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file storage_ao.c
 * @brief AO_Storage: the Active Object that owns the two media.
 */
#include "sdkconfig.h"
#include "kaos.h"
#include "kaos_ask.h"
#include "kaos_start.h"

#include <string.h>

#include "kqp.h"
#include "kqp_worker.h"
#include "kaos_claim.h"
#include "kverbs.h"
#include "kapp_cat.h"
#include "kapp_data.h"
#include "kapp_desc.h"
#include "kbsp_board.h"
#include "kdrv_kfw.h"        /* KFW_FL_*: the lengths a files block's names are held to; KFW_CRC_SEED */
#include "kdrv_c5.h"         /* KDRV_C5_PROJECT_NAME: the coprocessor's image is no app's */
#include "kdrv_sd.h"
#include "kdrv_slot.h"       /* kdrv_running_desc(): the running system's image is no app's */
#include "kdrv_storage.h"
#include "khal_crc32.h"
#include "khal_system.h"
#include "khal_time.h"
#include "khal_utf8.h"
#include "kode_log.h"
#include "krows.h"
#include "storage_fetch.h"

/* The download module, named weakly (KAOS_WEAK, kaos.h): naming it strongly
 * would link it, and AO_Net with it, into every app that opens a file. */
KAOS_WEAK bool storage_fetch_event(QEvt const * const e, bool busy);
KAOS_WEAK bool storage_fetch_running(void);

#define TAG            "kaos.storage"

/* cppcheck-suppress misra-c2012-5.9 ; QP's module name for Q_ASSERT: one static of that name per file is QP's design */
Q_DEFINE_THIS_MODULE("storage_ao")

#define STORAGE_BUFS   2U
#define STORAGE_CHUNK  (32U * 1024U)
#define STORAGE_PSRAM_ALIGN  64U  /**< Alignment of every PSRAM block this AO takes. */

/* An app folder's two path lengths, spelled out so the compiler can see that
 * neither snprintf below can truncate. The longest folder is
 * "/storage/.kode/appsfiles/" (25) plus a project name (31) plus the
 * terminator, APPDATA_FOLDER_MAX (kaos.h); a path under it adds a separator
 * and at most an `icon` value (KAPP_DATA_ICON_MAX). The worst case is two
 * bytes past KODE_PATH_MAX, and the driver refuses such a path anyway. */
#define APPDATA_TREE        "/.kode/appsdata" /**< Where the data folders lie under a medium's root. */
#define APPDATA_PATH_MAX    (APPDATA_FOLDER_MAX + KAPP_DATA_ICON_MAX)
#define APP_PROJECT_LEN     (KAPP_IDF_NAME_MAX - 1U) /**< The longest project name a folder takes. */

#define APPDATA_KB          1024U   /**< Bytes in the kilobyte a log line counts in. */
#define APPDATA_JSON_NAME   KAPP_DATA_JSON_NAME   /**< The folder's app.json. */
#define APPDATA_ICON_NAME   KAPP_DATA_ICON_NAME   /**< The icon's default file name. */
#define APPDATA_TMP_SUFFIX  ".tmp"   /**< What a put appends to a file's name while it writes it. */
#define STORAGE_FS_ROOT     "/storage"  /**< The internal partition's volume, as a virtual path. */
#define STORAGE_SD_ROOT     "/sdcard"   /**< The card's volume, as a virtual path. */

#define STORAGE_REPLACE_BAK   ".bak"       /**< What a replacement adds to the name of the file it moves aside. */

/* kdrv_kfw.h holds a files block's names to lengths it counts from this
 * layer's strings; each assert ties one of its numbers to the string it means. */
/* The volume root it counts is the longer of the two. */
_Static_assert(((sizeof(STORAGE_FS_ROOT) - 1U) == KFW_FL_ROOT_LEN)
               && (sizeof(STORAGE_SD_ROOT) <= sizeof(STORAGE_FS_ROOT)),
               "KFW_FL_ROOT_LEN is the longer volume root");
/* The tree it counts is the files tree. */
_Static_assert((sizeof(APPFILES_TREE) - 1U) == KFW_FL_TREE_LEN,
               "KFW_FL_TREE_LEN is APPFILES_TREE");
/* The longest folder it counts, separators included, is the one this AO makes. */
_Static_assert(((sizeof(STORAGE_FS_ROOT APPFILES_TREE "/") - 1U)
                + APP_PROJECT_LEN + 1U) == KFW_FL_FOLDER_LEN,
               "KFW_FL_FOLDER_LEN is the longest files folder and its last separator");
/* The folder buffer holds that folder, less its last separator, and its NUL. */
_Static_assert(((sizeof(STORAGE_FS_ROOT APPFILES_TREE "/") - 1U)
                + APP_PROJECT_LEN + 1U) == APPDATA_FOLDER_MAX,
               "APPDATA_FOLDER_MAX holds the longest files folder");
/* The suffix it counts is the one this AO writes under. */
_Static_assert((sizeof(APPDATA_TMP_SUFFIX) - 1U) == KFW_FL_TMP_LEN,
               "KFW_FL_TMP_LEN is APPDATA_TMP_SUFFIX");
/* A path it allows is one the driver takes. */
_Static_assert(KFW_FL_PATH_MAX <= KODE_PATH_MAX,
               "KFW_FL_PATH_MAX does not exceed KODE_PATH_MAX");
/* A path that holds a file's temporary holds the old file moved aside. */
_Static_assert((sizeof(STORAGE_REPLACE_BAK) - 1U) <= KFW_FL_TMP_LEN,
               "a files block's path has room for STORAGE_REPLACE_BAK");

/* ---- What a files folder's directories take ----------------------------------
 * A FAT directory is a file of 32-byte entries: a name takes one short entry
 * and one long-name entry for each 13 characters of it. */
#define APPFILES_SLOT_BYTES  32U  /**< Bytes of one directory entry.                       */
#define APPFILES_LFN_CHARS   13U  /**< Characters one long-name entry holds.               */
#define APPFILES_DOT_SLOTS   2U   /**< The "." and ".." entries a folder starts with.       */
#define APPFILES_ANCESTORS   2U   /**< Folders between a root and a files folder: .kode and appsfiles. */
/** @brief Entries the longest name in a files folder takes, its temporary
 *         suffix included: its long-name entries and its short one. */
#define APPFILES_NAME_SLOTS  (((KFW_FL_NAME_MAX + KFW_FL_TMP_LEN + (APPFILES_LFN_CHARS - 1U)) \
                               / APPFILES_LFN_CHARS) + 1U)
/** @brief Bytes of a files folder's own directory at most: an entry for each
 *         file or subfolder, one temporary and the name an old file is
 *         moved to (FatFs writes it before it drops the old one), each of
 *         the longest name, and the dot entries. */
#define APPFILES_DIR_BYTES   ((((KFW_FL_FILES_MAX + 2U) * APPFILES_NAME_SLOTS) \
                               + APPFILES_DOT_SLOTS) * APPFILES_SLOT_BYTES)

/** @brief Bytes of a file on the card read back at a time, when a put there is
 *         checked before the folder inside is taken away. */
#define APPDATA_CHECK_CHUNK 4096U
#define APPDATA_JSON_TMP    APPDATA_JSON_NAME APPDATA_TMP_SUFFIX   /**< app.json while a put writes it. */
#define APPDATA_ICON_TMP    APPDATA_ICON_NAME APPDATA_TMP_SUFFIX   /**< The icon while a put writes it. */
_Static_assert(sizeof(APPDATA_ICON_TMP) <= KAPP_DATA_ICON_MAX,
               "a temporary's name fits where an icon's path does");
#define STORAGE_ICON_TRIES  (KODE_STORAGE_TURN_MS / KODE_STORAGE_ICON_RETRY_MS) /**< Pauses a folder read waits for the icon pool: what fits in the bound. */
#define APPDATA_WHY_MAX     128U   /**< The words saying why a put was refused, terminator included. */
#define APPDATA_WHY_WRITE   "a file would not write"   /**< Why a put failed while writing a file. */
#define APPDATA_WHY_PLACE   "the new files would not go in place"   /**< Why a put failed putting them in place. */

#define WIPE_FILES_MAX      KODE_APP_LIST_MAX /**< Images the wipe keeps from one medium's root: as many as the launcher lists. */
#define WIPE_NAME_SHOWN     32                /**< Characters of a name too long to look at that the log shows: a printf precision. */
#define WIPE_OS_IMAGE       "kodeos.bin"      /**< kodeOS's own image: never an app's file. */
#define WIPE_C5_IMAGE       "c5_slave.bin"    /**< The coprocessor's image: never an app's file. */
#define WIPE_FS_ROOT        "/storage/"       /**< Where the internal partition's images lie. */
#define WIPE_PATH_MAX       (sizeof(WIPE_FS_ROOT) + KODE_APP_FILE_MAX) /**< A root, a file name and the terminator. */
#define WIPE_DIRS_MAX       KODE_APP_LIST_MAX /**< Folders a clear keeps from one tree of one medium in one walk. */
#define WIPE_TREES          4U                /**< The trees a clear walks: the partition's data and files trees, then the card's. */
#define WIPE_TREE_FS_DATA   0U                /**< The partition's data tree, in WipeScratch.dirs_end. */
#define WIPE_TREE_FS_FILES  1U                /**< The partition's files tree. */
#define WIPE_TREE_SD_DATA   2U                /**< The card's data tree. */
#define WIPE_TREE_SD_FILES  3U                /**< The card's files tree. */
#define WIPE_WALKS_MAX      KODE_RESET_FILES_WALKS /**< Walks a clear makes of the roots, and of the trees. */

/* The files step's budget counts every step a clear may take - an image, a
 * data folder or a files folder's first pass a step, and the further passes
 * of every files folder, which share KODE_RESET_FILES_PASSES - and a clear
 * counts its images in AppWipeMedium's bytes. */
_Static_assert(((WIPE_WALKS_MAX * 2U * (WIPE_FILES_MAX + (2U * WIPE_DIRS_MAX)))
                + KODE_RESET_FILES_PASSES + KODE_RESET_FILES_CUT_STEPS)
               <= KODE_RESET_FILES_STEPS,
               "the files step's budget counts every step of a clear: one a "
               "name a walk keeps, the passes past each files folder's "
               "first, shared, and the step that cuts the one in hand");
_Static_assert(KODE_RESET_FILES_PASSES <= UINT16_MAX,
               "a clear counts its shared passes in 16 bits");
_Static_assert((WIPE_WALKS_MAX * WIPE_FILES_MAX) <= UINT8_MAX,
               "a clear's images fit AppWipeMedium's counts");

/** @brief What a wipe of one app's files, or a clear, holds in PSRAM while it runs. */
typedef struct {
    char     names[2U * WIPE_FILES_MAX][KODE_APP_FILE_MAX]; /**< The images to look at: the internal partition's, then the card's. */
    char     dirs[WIPE_TREES * WIPE_DIRS_MAX][KODE_APP_PROJECT_MAX]; /**< A clear's folders, tree after tree in WIPE_TREE_* order. */
    char     os[KODE_APP_PROJECT_MAX];                      /**< A clear: the running system's own project, never taken; "" when it would not read. */
    uint8_t  prefix[KAPP_PREFIX_LEN];                       /**< The front of the image being looked at. */
    uint16_t dirs_end[WIPE_TREES]; /**< Where each tree's folders end in dirs. */
    bool     listed[WIPE_TREES];   /**< The tree listed in a walk before this one. */
    bool     tree_cut[WIPE_TREES]; /**< The tree's last walk did not keep all it holds. */
    uint16_t dirs_count;   /**< Folders in all.                               */
    uint16_t dirs_next;    /**< The next folder to take.                      */
    uint16_t dirs_gone;    /**< Folders taken since the trees were last walked. */
    uint16_t gone;         /**< Images taken since the roots were last walked. */
    uint8_t  walks;        /**< Walks of the roots made, the first included.  */
    uint8_t  dir_walks;    /**< Walks of the trees made.                      */
    bool     fs_dirs_cut;  /**< The partition's tree held more folders than its last walk kept. */
    bool     sd_dirs_cut;  /**< The card's tree, the same.                    */
    bool     others;       /**< A clear: every app's files but x_project's.   */
    bool     data_done;    /**< A wipe: its data folders are taken.           */
    AppDataMedium files_next; /**< A wipe: the medium whose files folder is
                            *   looked at next; APPDATA_MEDIUM_NONE before the
                            *   data folders are done and after the card.     */
    bool     files_on;     /**< The files folder in me->fr is being removed:
                            *   a wipe's, or for a clear the one at dirs_next. */
    uint16_t passes_left;  /**< A clear: passes past a files folder's first
                            *   still to be made, shared by every folder.     */
    uint16_t files_cut;    /**< A clear: files folders left because those
                            *   passes ran out, the one cut short included.   */
    char     cut_first[KODE_APP_PROJECT_MAX]; /**< The first of them.         */
} WipeScratch;

/** @brief What a wipe makes of one image it listed. */
typedef enum {
    WIPE_PASS = 0,  /**< Not the wipe's: it stays, and is not counted.        */
    WIPE_TAKE,      /**< The wipe's: it goes.                                 */
    WIPE_UNREAD     /**< It would not open or read: whose it is is unknown.   */
} WipeMatch;

/* kqp.c cannot see these two (they live in kaos.h, beside the request that
 * carries them), so their fit in the medium pool, which is as wide as a
 * ConsoleLineEvt, is asserted here. */
_Static_assert(sizeof(AppDataPutEvt) <= sizeof(ConsoleLineEvt),
               "AppDataPutEvt must fit the medium pool");
_Static_assert(sizeof(AppDataPutRspEvt) <= sizeof(ConsoleLineEvt),
               "AppDataPutRspEvt must fit the medium pool");
_Static_assert(sizeof(AppFilesPlanEvt) <= sizeof(ConsoleLineEvt),
               "AppFilesPlanEvt must fit the medium pool");
_Static_assert(sizeof(AppFilesPlanRspEvt) <= sizeof(ConsoleLineEvt),
               "AppFilesPlanRspEvt must fit the medium pool");
_Static_assert(sizeof(AppFilesPutEvt) <= sizeof(ConsoleLineEvt),
               "AppFilesPutEvt must fit the medium pool");
_Static_assert(sizeof(AppFilesPutRspEvt) <= sizeof(ConsoleLineEvt),
               "AppFilesPutRspEvt must fit the medium pool");

/* kqp_config.h cannot see the icon's own size either: the pieces an icon
 * travels in are the whole block this AO reads the file into, and the folder
 * budget counts the same block. */
_Static_assert(KODE_APP_ICON_BYTES == KAPP_ICON_BYTES,
               "KODE_APP_ICON_BYTES twins KAPP_ICON_BYTES");
_Static_assert(KODE_APP_BUILD_LEN == KAPP_BUILD_LEN,
               "KODE_APP_BUILD_LEN twins KAPP_BUILD_LEN");

/* ---- What a cut copy of an app leaves on the card ---------------------------- */
#define STORAGE_SWEEP_TMP     KODE_CARD_APP_SUFFIX KODE_CARD_APP_TMP     /**< The end of the name of a copy being written. */
#define STORAGE_SWEEP_BAK     KODE_CARD_APP_SUFFIX STORAGE_REPLACE_BAK   /**< The end of the name of a copy moved aside. */
#define STORAGE_SWEEP_BATCH   8U           /**< Leftovers one pass over the root sees to; a pass that fills it is followed by another. */
#define STORAGE_SWEEP_NAMES   32U          /**< Names of the root one pass reads, so a step stays short (rule 5). */

/* A listing publishes at most one page plus its end marker at once, all
 * medium-tier events, so the pool must outlive that burst. */
_Static_assert((KODE_STORAGE_LIST_MAX + 1U) < KQP_MEDIUM_POOL_COUNT,
               "the medium pool must outlive a page of a listing");

/** @brief The worker's task name; `ps` prints it. */
#define STORAGE_SD_WORKER_NAME   "storage_sd"

/** @brief The worker's stack, in bytes, in PSRAM. A mount or a format never
 *         reaches the internal flash. An overflow corrupts a neighbour
 *         silently: 8 KB at least, whatever `ps` reads as free. */
#define STORAGE_SD_WORKER_STACK  8192U

/** @brief Jobs that may wait besides the one running: none is ever queued,
 *         because AO_Storage submits only while no call is out. */
#define STORAGE_SD_WORKER_DEPTH  1U

/** @brief The most the AO waits for a mount, a remount or an unmount: the
 *         driver's own bound and the AO's margin. */
#define STORAGE_JOB_MOUNT_MS   (KDRV_SD_MOUNT_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS)
/* AO_AppMgr's open of a card file may wait for a mount; it must not give up
 * on one that is still within its bound. */
_Static_assert(STORAGE_JOB_MOUNT_MS < KODE_APPMGR_OPEN_MS,
               "AO_AppMgr gives up on a card open before a mount may end");
/** @brief The same for a transfer of raw sectors. */
#define STORAGE_JOB_SECTORS_MS (KDRV_SD_SECTORS_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS)
/** @brief The same for a format. */
#define STORAGE_JOB_FORMAT_MS  (KDRV_SD_FORMAT_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS)

/** @brief The calls the worker makes. */
typedef enum {
    SD_OP_MOUNT,      /**< Mount the volume.                                  */
    SD_OP_UNMOUNT,    /**< Unmount it.                                        */
    SD_OP_REMOUNT,    /**< Unmount, then mount: the next width, or a rescan.  */
    SD_OP_READ,       /**< Read raw sectors.                                  */
    SD_OP_WRITE,      /**< Write raw sectors.                                 */
    SD_OP_FORMAT,     /**< Make a fresh filesystem and ask how big it is.     */
    SD_OP_REST,       /**< Unmount it and switch its supply off.              */
    SD_OP_BACK        /**< Bring back a card an app's rest put away: power it
                       *   and mount it, as the first look for a file does.   */
} SdOp;

/** @brief What a call was for: where the AO goes on when it returns. */
typedef enum {
    SD_THEN_MOUNT,         /**< A mount command: say where.                   */
    SD_THEN_UNMOUNT,       /**< An unmount command.                           */
    SD_THEN_REMOUNT,       /**< The remount after a write on the card failed. */
    SD_THEN_SCRIPT,        /**< The remount that starts a card script.        */
    SD_THEN_READ4,         /**< One chunk of the four-line read.              */
    SD_THEN_READ1_MOUNT,   /**< The remount onto one data line.               */
    SD_THEN_READ1,         /**< One chunk of the one-line read.               */
    SD_THEN_WRITE_MOUNT,   /**< The remount back onto the everyday width.   */
    SD_THEN_VERDICT,       /**< The remount that hands the slot back.         */
    SD_THEN_PROBE_WRITE,   /**< One chunk written to the card's far end.      */
    SD_THEN_PROBE_READ,    /**< One chunk of the far end read back.           */
    SD_THEN_ALIAS,         /**< One sector of the wrap scan.                  */
    SD_THEN_FORMAT,        /**< The format.                                   */
    SD_THEN_NONE,          /**< Nothing: the remount a script owed the slot.  */
    SD_THEN_REST,          /**< An app's rest: answer its round.              */
    SD_THEN_BACK,          /**< The card back from an app's rest: nothing to
                            *   answer, the request that wanted it was held.  */
    SD_THEN_REREAD         /**< The remount after a chunk of the reader's file
                            *   failed: open it again and read on.            */
} SdThen;

/**
 * @brief The one call to the card that may be out.
 *
 * From the submit to the done event the first group is the worker's: the AO
 * writes it before the submit and reads the answer after the event, and
 * touches none of it in between. The second group is the AO's alone.
 */
typedef struct {
    SdOp           op;      /**< What to call.                               */
    uint32_t       first;   /**< READ, WRITE: the first sector.              */
    uint32_t       count;   /**< READ, WRITE: how many.                      */
    uint8_t       *buf;     /**< READ, WRITE: the AO's PSRAM buffer.         */
    bool           sized;   /**< FORMAT: the new volume's size was read.     */

    bool           busy;    /**< A call is out; the guard.                   */
    bool           expired; /**< Its deadline passed and its requester has
                             *   been told; the guard stays until it returns. */
    uint16_t       seq;     /**< The call's sequence number.                 */
    SdThen         then;    /**< What it was for.                            */
} SdJob;

/**
 * @brief Requests that wait for the transfer in flight to end, and the bound
 *        of their wait.
 *
 * The bound is counted from the first request that waits; when it passes,
 * everything that still waits is served where it stands, which answers it as a
 * request is answered during a transfer.
 */
typedef struct {
    QEQueue  q;      /**< The requests, oldest first.                         */
    QTimeEvt to;     /**< The bound.                                          */
    bool     live;   /**< `to` is armed and has not been seen to expire.      */
    uint8_t  stale;  /**< Expired bounds still queued.                        */
} StorageWait;

/**
 * @brief Make a wait: an empty queue and a bound that is not armed.
 *
 * @param w     The wait.
 * @param ao    The AO whose queue the bound posts to.
 * @param ring  The queue's ring; NULL for none, which holds one request.
 * @param depth The ring's length: the queue holds one request more.
 * @param sig   The bound's signal.
 */
static void storage_wait_init(StorageWait * const w, QActive * const ao,
                              QEvtPtr * const ring, uint_fast16_t const depth,
                              enum_t const sig)
{
    QEQueue_init(&w->q, ring, depth);
    w->live  = false;
    w->stale = 0U;
    QTimeEvt_ctorX(&w->to, ao, sig, 0U);
}

/**
 * @brief Start the bound, unless a request that waits has started it.
 * @param w The wait.
 */
static void storage_wait_arm(StorageWait * const w)
{
    if ( !w->live )
    {
        (void)QTimeEvt_rearm(&w->to, KQP_TICKS_PER_MS(KODE_STORAGE_TURN_MS));
        w->live = true;
    }
}

/**
 * @brief Keep a request until the transfer in flight ends, and bound the wait.
 *
 * @param ao The AO.
 * @param w  The wait.
 * @param e  The request.
 * @return true when it was kept; false when the wait is full.
 */
static bool storage_wait_hold(QActive const * const ao, StorageWait * const w,
                              QEvt const * const e)
{
    bool const held = QActive_defer(ao, &w->q, e);

    if ( held )
    {
        storage_wait_arm(w);
    }
    return held;
}

/**
 * @brief End the bound, because nothing that waited is left.
 * @param w The wait.
 */
static void storage_wait_stop(StorageWait * const w)
{
    if ( w->live )
    {
        if ( kqp_timer_stale(&w->to, true) )
        {
            w->stale += 1U;
        }
        w->live = false;
    }
}

/**
 * @brief Whether the bound's event that arrived is the live one.
 *
 * One that belongs to a wait that ended first is counted off and dropped.
 *
 * @param w The wait.
 * @return true when the bound has passed for what waits now.
 */
static bool storage_wait_due(StorageWait * const w)
{
    bool due = false;

    if ( 0U < w->stale )
    {
        w->stale -= 1U;
    }
    else if ( w->live )
    {
        w->live = false;
        due     = true;
    }
    else
    {
        /* What it bounded was served first. */
    }
    return due;
}

/** @brief What the next step of a files put does. */
typedef enum {
    APPFILES_WRITE = 0,   /**< Write a chunk of the file in hand.               */
    APPFILES_DROP,        /**< A failure: remove the file in hand's temporary.  */
    APPFILES_RM           /**< A failure in a folder the put made, or a
                           *   removal asked for: one pass of the removal.      */
} AppFilesStage;

/** @brief What the files job in hand is: f_who's answer. */
typedef enum {
    APPFILES_JOB_PUT = 0, /**< A put: APPFILES_PUT_RSP_SIG.                     */
    APPFILES_JOB_RM       /**< An app's folders deleted, data and files:
                           *   APPDATA_RM_RSP_SIG.                              */
} AppFilesJob;

/**
 * @brief The removal of one files folder, one pass a step: which folder, and
 *        how far it has gone. One at a time, for whichever job holds busy().
 */
typedef struct {
    AppDataMedium medium;                     /**< The folder's medium.        */
    char          name[KODE_APP_PROJECT_MAX]; /**< The folder's name: a project. */
    char          sub[KAPP_DATA_ICON_MAX];    /**< The subfolder being emptied;
                                               *   "" for the folder itself.   */
    uint16_t      passes;                     /**< Passes made so far.         */
} AppFilesRm;

/** @brief How a pass of that removal left the folder. */
typedef enum {
    APPFILES_RM_MORE = 0, /**< There is more: another pass, a step later.      */
    APPFILES_RM_GONE,     /**< The folder is gone.                             */
    APPFILES_RM_LEFT      /**< It ended with something left; the log says what. */
} AppFilesRmEnd;

typedef struct {
    QActive  super;
    KqpWorker worker;                   /**< storage_sd.                       */
    SdJob     sdj;                      /**< The call to the card, if one is out. */
    QTimeEvt  sdj_dl;                   /**< Its deadline.                     */
    uint8_t   sdj_stale;                /**< Expired deadlines still queued.   */
    bool      worker_up;                /**< The worker started.               */
    bool      width_owed;               /**< A script ended on a call that
                                         *   overran: the slot goes back onto
                                         *   the everyday width when it returns. */
    bool      remount_owed;             /**< A write on the card failed: it is
                                         *   mounted again once nothing is open
                                         *   and no call to it is out.        */
    QEQueue   deferq;                   /**< Requests held while a call is out. */
    QEvtPtr   defer_sto[KODE_STORAGE_DEFER_DEPTH - 1U]; /**< Its ring; the queue
                                         *   keeps the front event aside.     */
    StorageWait turn;                   /**< The one write or delete that waits
                                         *   for the transfer in flight; no
                                         *   ring, only the queue's front slot. */
    StorageWait reads;                  /**< The reads of a data folder that
                                         *   wait for it, or for an icon block. */
    QEvtPtr   read_sto[KODE_STORAGE_READ_WAIT_DEPTH - 1U]; /**< Their ring.   */
    QTimeEvt  read_retry;               /**< The pause before a read whose icon
                                         *   found no block tries again.      */
    bool      read_pause;               /**< The read at the head of `reads`
                                         *   waits for that pause: no read is
                                         *   served before it.                */
    bool      read_final;               /**< The bound has passed: a read that
                                         *   still finds no block is answered
                                         *   busy, not held again.            */
    uint8_t   read_tries;               /**< Pauses the read at the head has
                                         *   waited for an icon block.        */
    QActive *reader;                    /**< Who has the file open, if anyone. */
    uint8_t *buf[STORAGE_BUFS];         /**< PSRAM, allocated once at startup. */
    bool     lent[STORAGE_BUFS];        /**< Out on loan; do not touch.        */
    char     rd_path[KODE_PATH_MAX];    /**< The reader's file, as a virtual path. */
    uint32_t rd_off;                    /**< Where a read again starts.        */
    bool     rd_sd;                     /**< The reader's file is on the card. */
    bool     rd_failed;                 /**< A chunk failed: no read until the
                                         *   file is read again or closed.     */
    bool     rd_again;                  /**< The remount of a read again is out. */

    /* The write in progress. The payload is somebody else's memory, held for
     * the duration by the promise storage_write_all_request() documents. */
    QActive       *writer;
    const uint8_t *w_data;
    uint32_t       w_len;
    uint32_t       w_done;
    uint8_t        w_medium;
    bool           w_retried;                  /**< One other medium, once.   */
    uint32_t       w_tag;                      /**< The writer's number, for its answer. */
    bool           w_yields;                   /**< The write gives way to a download. */
    char           w_name[KODE_APP_FILE_MAX];  /**< Kept for the retry, and after the
                                                *   write: a copy's temporary waits
                                                *   there for its move, and the sweep
                                                *   leaves it alone. */
    char           by_path[KODE_PATH_MAX];     /**< The file the last write by path went to, which
                                                *   the sweep leaves alone too: a copy of a file
                                                *   being written waits there for its move. */

    /* The card's mount, as STORAGE_CARD_SIG last told it. */
    bool           card_told;                  /**< A mounted card was the last news. */
    bool           card_told_away;             /**< A card at rest for an app, still in, was the last news. */
    bool           card_fresh;                 /**< A call mounted the card again: the mount told is not this one. */

    /* The pass over a card just mounted, for what a cut copy of an app left. */
    QTimeEvt       s_pacer;                    /**< 10 ms between passes.     */
    bool           sweep_owed;                 /**< A card mounted and its root is still to be walked. */
    bool           sweep_paced;                /**< s_pacer is armed: the next pass waits for it. */
    kdrv_names_t   sweep_walk;                 /**< The walk of the root, open between passes. */
    uint16_t       sweep_passes;               /**< Passes the walk has taken so far. */
    QTimeEvt       w_pacer;             /**< 10 ms between chunks.             */

    /* The card test. One chunk per step, paced by its own timer for the same
     * reason the write above has one. */
    QTimeEvt t_pacer;
    uint8_t  t_phase;        /**< SD_TEST_* while running, 0 when idle.     */
    uint16_t t_step;         /**< Which chunk of this phase comes next.     */
    bool     t_ok;           /**< This phase, so far.                       */
    bool     t_verify;       /**< This run is `sd_verify`, not the row.     */
    bool     t_board_failed; /**< A phase that judges the SLOT has failed.  */
    bool     t_card_failed;  /**< A phase that only the card can veto has.  */
    uint32_t t_seed;         /**< This run's pattern, so a stale one from an
                              *   earlier run cannot pass.                  */
    uint32_t t_per_chunk;    /**< Sectors in one 32 KB chunk.               */
    uint32_t t_read_first;   /**< Where the raw reads start, mid-card.      */
    uint32_t t_tail;         /**< First sector of the last megabyte, which is
                              *   where a lied-about capacity shows.        */
    uint32_t t_alias;        /**< The real size the wrap scan looks at next,
                              *   in sectors; 0 once it has run out.        */
    uint32_t t_capacity_mb;
    uint32_t t_total_mb;     /**< The volume, for `sd_verify`.              */
    uint32_t t_read4_kb_s;   /**< Kept so one bit can be compared with four. */
    uint64_t t_busy_us;      /**< Time inside the transfers of this phase,
                              *   never the pacing between them.            */

    /* The `cat` in progress. The file is already closed: do_path_cat() reads it
     * once into a buffer, and these fields track the walk of that buffer across
     * dispatch steps. c_who is the tell: NULL means no cat is mid-walk. */
    QTimeEvt c_pacer;        /**< 10 ms between batches of lines.          */
    QActive *c_who;          /**< Where the lines and the terminator go.    */
    char     c_path[KODE_PATH_MAX]; /**< Kept for the log lines mid-walk.   */
    uint8_t  c_idx;          /**< Which buffer this cat is walking.         */
    size_t   c_got;          /**< Bytes the one read actually returned.     */
    size_t   c_pos;          /**< Where the next batch resumes.             */
    uint32_t c_size;         /**< The file's own size, for the truncation
                              *   log line.                                 */
    uint32_t c_want;         /**< Bytes actually asked of the read, clamped
                              *   to STORAGE_CHUNK - compared against c_got
                              *   to say whether `max` cut the file short.   */
    uint32_t c_max;          /**< What `max=` asked for, unclamped, for the
                              *   same log line.                            */

    /* The `cp` in progress: a reader and a writer open across dispatch steps, the
     * bytes going through one of the two buffers above, lent for the duration.
     * p_who is the tell: NULL means no copy is running. */
    QTimeEvt p_pacer;        /**< 10 ms between chunks.                     */
    QActive *p_who;          /**< Where the one answer goes.                */
    char     p_src[KODE_PATH_MAX]; /**< Kept for the log lines mid-copy.    */
    char     p_dst[KODE_PATH_MAX]; /**< Kept for the same reason.           */
    uint8_t  p_idx;          /**< Which buffer this copy is walking.        */
    uint32_t p_size;         /**< The source's size, for the log line.      */
    uint32_t p_done;         /**< Bytes carried across so far.              */

    /* The `file_put` in progress: a payload arriving one RECV_DATA_SIG at a time,
     * written straight into an open writer. Paced by the host: each chunk is
     * written and acked. r_who is the tell: NULL means nothing is arriving. */
    QTimeEvt r_idle;         /**< No chunk for this long: the host is gone.  */
    QActive *r_who;          /**< Where the whole RECV_* conversation goes.  */
    char     r_path[KODE_PATH_MAX]; /**< Kept for the log lines mid-transfer. */
    uint32_t r_total;        /**< What the host promised on the command line. */
    uint32_t r_wire;         /**< Bytes taken off the wire, and ONLY that:
                              *   a failed write must not hold back the
                              *   completion check, or it ends as a stall
                              *   instead of a write error.                  */
    uint32_t r_owed_ack;     /**< Bytes consumed since the last `>|ack`. One
                              *   ack per whole KODE_RECV_CHUNK; the trailing
                              *   remainder earns none, and the host knows
                              *   not to wait for one.                       */
    uint32_t r_crc;          /**< Running CRC over what has been accepted.   */
    uint32_t r_want;         /**< What that CRC must equal at the end.       */
    bool     r_open;         /**< The destination is open for writing.       */
    bool     r_ok;           /**< false once a write fails mid-stream; the
                              *   draining and the acks carry on, because
                              *   the host still owes the full count.        */

    /* The buffer one APPDATA_REQ_SIG stages an icon in, taken from PSRAM on the
     * first request and held for the life of the firmware, to keep 48 KB out of
     * internal RAM. One icon at a time: one request per dispatch step. */
    uint8_t *icon;           /**< KAPP_ICON_BYTES, NULL until first asked.   */
    bool     icon_warned;    /**< A refusal is logged once, not once per pill
                              *   of every launcher repaint.                 */
#if CONFIG_KODE_LOWPOWER
    uint8_t  lp_who;         /**< The id lowpower_join() gave.               */
    uint32_t lp_round;       /**< The round the card's rest answers.         */
    bool     card_rested;    /**< An app's rest put the card away and nothing
                              *   has brought it back: the next request that
                              *   needs it brings it back first (card_back()). */
#endif

    /* The `appdata_put` in progress, between its two steps (app.json, then the
     * icon): a copy of the request's fields, since QP recycles the event. g_buf
     * is this AO's from the post; appdata_put_finish() frees it. g_who is the
     * tell: NULL means no put is under way, and busy() reads it. */
    QActive       *g_who;          /**< Where the one answer goes.            */
    char           g_project[KDRV_SLOT_PROJECT_MAX]; /**< Whose folder.       */
    uint8_t       *g_buf;          /**< app.json then icon.k64; this AO's.    */
    uint16_t       g_json_len;     /**< Bytes of app.json at the head of g_buf. */
    uint16_t       g_icon_len;     /**< 0 when there is no icon step.         */
    AppDataMedium  g_medium;       /**< Where the folder is written: the
                                    *   internal partition, or the card.      */
    bool           g_spill;        /**< This new folder is on its second
                                    *   medium: inside when the card would not
                                    *   take it, the card when the internal
                                    *   partition had no room.                 */
    char           g_full[APPDATA_WHY_MAX]; /**< Why the folder is not on the
                                    *   other medium, said when the put ends;
                                    *   empty for a folder on its first.       */
    bool           g_fresh;        /**< The folder was not there when the put
                                    *   began: a failed put takes it away.     */
    bool           g_new;          /**< No medium held the folder's app.json
                                    *   when the put began: one the card would
                                    *   not write may start again inside.      */

    /* The wipe of one app's files in progress: the images kept by the walk of
     * each root, read and deleted one a step, then the folders. x_who is the
     * tell: NULL means no wipe is under way, and busy() reads it. */
    QTimeEvt       x_pacer;        /**< 10 ms between files.                  */
    QActive       *x_who;          /**< Where the one answer goes.            */
    char           x_project[KODE_APP_PROJECT_MAX]; /**< Whose files.         */
    WipeScratch   *x;              /**< PSRAM, held for the wipe: the names
                                    *   and the descriptor being read.        */
    uint16_t       x_fs_count;     /**< Names from the internal partition: the
                                    *   first of x->names.                    */
    uint16_t       x_count;        /**< Names in all; the card's follow.      */
    uint16_t       x_next;         /**< The next name to look at.             */
    bool           x_again;        /**< What the wipe looked at last would not
                                    *   go on the card: it is tried once more
                                    *   after the card's remount.             */
    AppWipeMedium  x_fs;           /**< What went on the internal partition.  */
    AppWipeMedium  x_sd;           /**< What went on the card.                */

    /* The files job in progress: the `appfiles_put`, one file of the block at
     * a time, one chunk a step, then after a failure the removal of what the
     * put made, one pass a step; or the delete of an app's folders, its files
     * folders one pass a step. f_who is the tell: NULL means no job is under
     * way, and busy() reads it. */
    QTimeEvt       f_pacer;        /**< 10 ms between steps.                  */
    QActive       *f_who;          /**< Where the one answer goes.            */
    AppFilesJob    f_job;          /**< Which answer that is.                 */
    char           f_project[KDRV_SLOT_PROJECT_MAX]; /**< Whose folder.       */
    kfw_files_t    f_files;        /**< The block: this AO's from the post,
                                    *   released once the last file is in
                                    *   place or the put fails.               */
    AppDataMedium  f_medium;       /**< The medium the folder is on.          */
    AppFilesStage  f_stage;        /**< What the next step does.              */
    uint8_t        f_next;         /**< The file in hand, by its table index. */
    uint8_t        f_written;      /**< Files put in place.                   */
    uint32_t       f_done;         /**< Bytes of the file in hand written.     */
    uint32_t       f_crc;          /**< Their running CRC.                    */
    bool           f_held;         /**< The file in hand's temporary is open. */
    bool           f_fresh;        /**< The put made the folder.              */
    bool           f_sub_made;     /**< The put made the file in hand's
                                    *   subfolder.                             */
    kode_status_t  f_rc;           /**< How the put ended, kept while what it
                                    *   made is removed; a delete: how the
                                    *   data folder's went.                    */
    bool           f_rm_gone;      /**< A delete: a files folder went.        */
    bool           f_rm_left;      /**< A delete: a files folder stayed.      */
    char           f_failed[KFW_FL_NAME_BYTES]; /**< The file it failed on.   */
    bool           f_damaged;      /**< It failed on bytes that do not match
                                    *   their CRC.                             */
    uint16_t       f_tag;          /**< The put's tag, echoed in its answer.  */
    AppFilesRm     fr;             /**< The files folder being removed: the
                                    *   files job's, or a wipe's.              */
} Storage;

/* A timer, not a self-post, between chunks: this AO is priority 5 and AO_Gui,
 * AO_Radio and AO_Net are below it. A self-post keeps the queue non-empty and
 * starves them; going idle for 10 ms lets them run. */
#define STORAGE_WRITE_GAP_TICKS  KQP_TICKS_PER_MS(10U)
/* The card row's own gap: one tick. The 10 ms above would cost the row 1.3 s
 * and time nothing: its rates count the transfers only. The reads go to the
 * worker, so this AO is idle while each chunk moves; the file phases run here
 * and leave the AOs below it a tick between chunks. `sd_verify` keeps the
 * 10 ms. */
#define SD_TEST_GAP_TICKS        KQP_TICKS_PER_MS(1U)

/* How many lines of a `cat` one dispatch step may post before the pacer
 * brings it back for the rest, so lower-priority AOs get the CPU. 24, like
 * KODE_STORAGE_LIST_MAX: under a console queue's depth (32), so one step can
 * never overflow the asker's queue on its own. */
#define STORAGE_CAT_LINES_PER_STEP  24U

/* The between-chunk deadline of a `file_put`, in QP ticks: no chunk for this
 * long and the host is presumed gone. The same KODE_RECV_IDLE_MS as
 * AO_AppMgr's install path. */
#define STORAGE_RECV_IDLE_TICKS  KQP_TICKS_PER_MS(KODE_RECV_IDLE_MS)

/* The long-stop, armed when a transfer is asked for and replaced by the
 * deadline above once the wire is raw. It covers AO_Log failing to allocate
 * its answer to the arming request, which would otherwise leave this AO
 * holding the console for good. Thirty seconds, as in AO_AppMgr. */
#define STORAGE_RECV_LONGSTOP_TICKS  KQP_TICKS_PER_MS(30000U)

static Storage l_storage;
QActive * const AO_Storage = &l_storage.super;

static QState Storage_initial(Storage * const me, void const * const par);
static QState Storage_active(Storage * const me, QEvt const * const e);

/* ---- Request helpers ----------------------------------------------------- */

/**
 * @brief Post a STORAGE_CMD_SIG to AO_Storage.
 *
 * @param medium      The medium it acts on.
 * @param op          What to do.
 * @param images_only LIST: only files that could be booted.
 * @param last        LIST: publish STORAGE_LIST_END_SIG afterwards.
 * @return true when it was posted; false when the event pool was empty.
 */
static bool storage_cmd(kdrv_medium_t medium, storage_op_t op,
                        bool images_only, bool last)
{
    StorageCmdEvt *e = Q_NEW_X(StorageCmdEvt, 0U, STORAGE_CMD_SIG);
    if ( NULL == e )
    {
        return false;
    }
    e->medium      = (uint8_t)medium;
    e->op          = (uint8_t)op;
    e->images_only = images_only;
    e->last        = last;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
    return true;
}

void storage_request(kdrv_medium_t medium, storage_op_t op)
{
    (void)storage_cmd(medium, op, false, false);
}

void storage_field_request(QActive *who, uint8_t op, uint16_t field,
                           int32_t value)
{
    StorageFieldReqEvt *e = Q_NEW_X(StorageFieldReqEvt, 0U,
                                    STORAGE_FIELD_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; field request dropped");
        return;
    }
    e->who   = who;
    e->op    = op;
    e->field = field;
    e->value = value;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

/* ---- The blocked task the request being answered right now belongs to -----
 * NULL for every request an Active Object made. One request is in flight at a
 * time, so file statics stand in for a parameter on every answer site; the
 * three handlers at the bottom set them and clear them as they return.
 * `cp` keeps its own copy across its steps (p_wait/p_gen); a task's `cat` is
 * answered whole inside do_path_cat().
 */
static StorageWaiter *s_waiter;
static uint32_t       s_waiter_gen;

/* ---- The asks: kode_sys's requests, answered to the asking AO --------------
 * The third kind of requester, beside an AO's `who` and a task's waiter: the
 * request carries its answer, taken with it, and the request in hand's is
 * named here the way s_waiter names a waiter's. The answer opens the asker's
 * door just before it is posted.
 */

/** @brief The kinds of ask, one door each per asker. */
enum {
    STORAGE_ASK_STAT = 0,  /**< storage_stat_ask()   */
    STORAGE_ASK_LIST,      /**< storage_list_ask()   */
    STORAGE_ASK_FOLDER,    /**< storage_mkdir_ask()  */
    STORAGE_ASK_DELETE,    /**< storage_delete_ask() */
    STORAGE_ASK_RENAME,    /**< storage_rename_ask() */
    STORAGE_ASK_READ,      /**< storage_read_ask()   */
    STORAGE_ASK_WRITE,     /**< storage_write_ask()  */
    STORAGE_ASK_SPACE,     /**< storage_space_ask()  */
    STORAGE_ASK_KINDS      /**< How many there are.  */
};

/** @brief The doors, one per kind of ask. */
static kaos_ask_door_t s_storage_doors[STORAGE_ASK_KINDS];

/** @brief The request in hand's ask answer, or NULL. */
static FileRspEvt *s_ask_rsp;
/** @brief Where it goes, for the whole step; NULL when no ask is in hand. */
static QActive    *s_ask_who;
/** @brief A read's lent buffer. */
static void       *s_ask_buf;

/**
 * @brief Name the request in hand's requester, whichever kind it is.
 *
 * An ask also fills the event's `who` with the asker: every answer must go
 * through the funnels that read s_ask_rsp first (post_path_rsp(),
 * post_cat_end()), and the `who` branches assert that no ask is in hand.
 *
 * @param wait A task's waiter, or NULL.
 * @param gen  Its tag.
 * @param who  The asking AO, read only with @p rsp.
 * @param rsp  An ask's answer, or NULL.
 * @param buf  A read's lent buffer, or NULL.
 */
static void reply_set(StorageWaiter *wait, uint32_t gen, QActive *who, FileRspEvt *rsp,
                      void *buf)
{
    s_waiter     = wait;
    s_waiter_gen = gen;
    s_ask_rsp    = rsp;
    s_ask_who    = NULL;
    s_ask_buf    = buf;
    if ( NULL != rsp )
    {
        s_ask_who = who;   /* kept until reply_clear(), after the answer too */
    }
}

/** @brief Forget the request in hand's requester. */
static void reply_clear(void)
{
    reply_set(NULL, 0U, NULL, NULL, NULL);
}

/**
 * @brief The door an answer belongs to, by its signal.
 * @param sig The answer's signal.
 * @return STORAGE_ASK_*.
 */
static uint8_t storage_ask_kind(QSignal sig)
{
    uint8_t kind = (uint8_t)STORAGE_ASK_STAT;

    if ( (QSignal)FILE_LIST_END_SIG == sig )
    {
        kind = (uint8_t)STORAGE_ASK_LIST;
    }
    else if ( (QSignal)FILE_FOLDER_RSP_SIG == sig )
    {
        kind = (uint8_t)STORAGE_ASK_FOLDER;
    }
    else if ( (QSignal)FILE_DELETE_RSP_SIG == sig )
    {
        kind = (uint8_t)STORAGE_ASK_DELETE;
    }
    else if ( (QSignal)FILE_RENAME_RSP_SIG == sig )
    {
        kind = (uint8_t)STORAGE_ASK_RENAME;
    }
    else if ( (QSignal)FILE_READ_RSP_SIG == sig )
    {
        kind = (uint8_t)STORAGE_ASK_READ;
    }
    else if ( (QSignal)FILE_WRITE_RSP_SIG == sig )
    {
        kind = (uint8_t)STORAGE_ASK_WRITE;
    }
    else if ( (QSignal)FILE_SPACE_RSP_SIG == sig )
    {
        kind = (uint8_t)STORAGE_ASK_SPACE;
    }
    else
    {
        /* FILE_STATUS_RSP_SIG */
    }
    return kind;
}

/**
 * @brief Answer the request in hand's ask, once: @p rc, and a status's @p st.
 * @param rc The outcome.
 * @param st What is at the path, read only by FILE_STATUS_RSP_SIG; NULL for none.
 */
static void file_ask_answer(kode_status_t rc, FileStat const *st)
{
    FileRspEvt * const a   = s_ask_rsp;
    QActive * const    who = s_ask_who;

    s_ask_rsp = NULL;
    a->rc = (uint8_t)rc;
    if ( (NULL != st) && ((QSignal)FILE_STATUS_RSP_SIG == a->super.sig) )
    {
        a->stat = *st;
    }
    kaos_ask_answer(&s_storage_doors[storage_ask_kind(a->super.sig)], who, &a->super,
                    AO_Storage);
}

/**
 * @brief Write one answer into a blocked task's own storage and wake it.
 *
 * The release store publishes everything written before it to a requester
 * that may read on the other core. The semaphore orders only its token, and a
 * requester may wake on another request's token, hence @c ack.
 *
 * @param wait   Where the answer goes. NULL is an Active Object's request and
 *               does nothing here.
 * @param gen    The answering request's own tag.
 * @param rc     kode_status_t for the round.
 * @param exists STAT only.
 * @param is_dir STAT only.
 * @param size   STAT only.
 */
static void wake_waiter(StorageWaiter *wait, uint32_t gen, kode_status_t rc,
                        bool exists, bool is_dir, uint32_t size)
{
    if ( NULL == wait )
    {
        return;
    }
    wait->rc     = (uint8_t)rc;
    wait->exists = exists;
    wait->is_dir = is_dir;
    wait->size   = size;
    __atomic_store_n(&wait->ack, gen, __ATOMIC_RELEASE);
    /* Not guarded against a NULL semaphore: kaos.h says a waiter names one,
     * and a loud fault is easier to find than a silent stall. */
    khal_sem_signal(wait->done);
}

void storage_path_request(QActive *who, uint8_t op, const char *path)
{
    StoragePathEvt *e = Q_NEW_X(StoragePathEvt, 0U, STORAGE_PATH_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; path request dropped");
        return;
    }
    e->op     = op;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);
    e->who    = who;
    e->max    = 0U;
    e->offset = 0U;
    e->wait   = NULL;
    e->gen    = 0U;
    e->rsp    = NULL;
    e->buf    = NULL;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_cat_request(QActive *who, const char *path, uint32_t max)
{
    StoragePathEvt *e = Q_NEW_X(StoragePathEvt, 0U, STORAGE_PATH_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; cat request dropped");
        return;
    }
    e->op     = (uint8_t)STORAGE_PATH_CAT;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);
    e->who    = who;
    e->max    = max;
    e->offset = 0U;
    e->wait   = NULL;
    e->gen    = 0U;
    e->rsp    = NULL;
    e->buf    = NULL;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

/**
 * @brief Build and post one StoragePathEvt on behalf of a blocked task.
 *
 * Shared by the public wait variants.
 *
 * @param wait Where the answer goes. Not NULL.
 * @param gen  This request's tag.
 * @param op   storage_path_op_t.
 * @param path Absolute, normalised, virtual.
 * @param offset A CAT's first byte, or a LIST's entries to skip; ignored otherwise.
 * @param max  CAT only; ignored otherwise.
 */
static void path_request_wait(StorageWaiter *wait, uint32_t gen, uint8_t op,
                              const char *path, uint32_t offset, uint32_t max)
{
    StoragePathEvt *e = Q_NEW_X(StoragePathEvt, 0U, STORAGE_PATH_REQ_SIG);
    if ( NULL == e )
    {
        /* Answered rather than dropped: the requester is asleep with a
         * deadline and a silence here costs it the whole of that deadline
         * for a failure already known. ir_capture_request() does the same. */
        KLOG_E(TAG, "out of events; path request dropped");
        wake_waiter(wait, gen, KODE_NO_RESOURCES, false, false, 0U);
        return;
    }
    e->op     = op;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);
    e->who    = NULL;
    e->max    = max;
    e->offset = offset;
    e->wait   = wait;
    e->gen    = gen;
    e->rsp    = NULL;
    e->buf    = NULL;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_path_request_wait(StorageWaiter *wait, uint32_t gen, uint8_t op,
                               const char *path)
{
    path_request_wait(wait, gen, op, path, 0U, 0U);
}

void storage_appfiles_make_wait(StorageWaiter *wait, uint32_t gen, const char *project)
{
    /* A card put in since the last listing is mounted before the make weighs
     * it: posted first, so the make waits behind the call to the card. */
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    path_request_wait(wait, gen, (uint8_t)STORAGE_PATH_APPFILES, project, 0U, 0U);
}

void storage_list_request_wait(StorageWaiter *wait, uint32_t gen, const char *path,
                               uint32_t skip)
{
    path_request_wait(wait, gen, (uint8_t)STORAGE_PATH_LIST, path, skip, 0U);
}

void storage_cat_request_wait(StorageWaiter *wait, uint32_t gen,
                              const char *path, uint32_t offset, uint32_t max)
{
    path_request_wait(wait, gen, (uint8_t)STORAGE_PATH_CAT, path, offset, max);
}

void storage_pair_request(QActive *who, uint8_t op, const char *src,
                          const char *dst)
{
    StoragePairEvt *e = Q_NEW_X(StoragePairEvt, 0U, STORAGE_PAIR_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; pair request dropped");
        return;
    }
    e->op   = op;
    (void)snprintf(e->src, sizeof(e->src), "%s", src);
    (void)snprintf(e->dst, sizeof(e->dst), "%s", dst);
    e->who  = who;
    e->wait = NULL;
    e->gen  = 0U;
    e->rsp  = NULL;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_pair_request_wait(StorageWaiter *wait, uint32_t gen, uint8_t op,
                               const char *src, const char *dst)
{
    StoragePairEvt *e = Q_NEW_X(StoragePairEvt, 0U, STORAGE_PAIR_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; pair request dropped");
        wake_waiter(wait, gen, KODE_NO_RESOURCES, false, false, 0U);
        return;
    }
    e->op   = op;
    (void)snprintf(e->src, sizeof(e->src), "%s", src);
    (void)snprintf(e->dst, sizeof(e->dst), "%s", dst);
    e->who  = NULL;
    e->wait = wait;
    e->gen  = gen;
    e->rsp  = NULL;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_text_request(QActive *who, const char *path, const char *text,
                          bool append, uint16_t line)
{
    StorageTextEvt *e = Q_NEW_X(StorageTextEvt, 0U, STORAGE_TEXT_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; write request dropped");
        return;
    }
    e->append = append;
    e->over   = false;
    e->line   = line;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);

    /* snprintf(), not memcpy(): @p text is a C string, cut here to
     * KODE_FS_TEXT_MAX. The clipped return value is the only length
     * AO_Storage may trust afterwards. */
    int const wrote = snprintf(e->text, sizeof(e->text), "%s", text);
    if ( 0 > wrote )
    {
        e->len = 0U;
    }
    else if ( (size_t)wrote >= sizeof(e->text) )
    {
        e->len = (uint16_t)(sizeof(e->text) - 1U);
    }
    else
    {
        e->len = (uint16_t)wrote;
    }

    e->who  = who;
    e->data = NULL;
    e->wait = NULL;
    e->gen  = 0U;
    e->rsp  = NULL;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

/**
 * @brief Post a waiter's write, carrying its bytes by pointer.
 * @param wait   Where the answer goes.
 * @param gen    The request's tag.
 * @param path   The path; copied.
 * @param data   The bytes; lent.
 * @param len    How many.
 * @param append Keep what is there and add after it.
 * @param over   Write over the start of a file that is there.
 */
static void text_request_wait(StorageWaiter *wait, uint32_t gen, const char *path,
                              const void *data, uint32_t len, bool append, bool over)
{
    if ( (uint32_t)UINT16_MAX < len )
    {
        /* StorageTextEvt counts its bytes in a uint16_t: refused whole
         * rather than truncated, which would write a fraction and answer
         * KODE_OK. */
        KLOG_E(TAG, "write of %lu bytes is past what one request carries",
               (unsigned long)len);
        wake_waiter(wait, gen, KODE_NO_RESOURCES, false, false, 0U);
        return;
    }

    StorageTextEvt *e = Q_NEW_X(StorageTextEvt, 0U, STORAGE_TEXT_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; write request dropped");
        wake_waiter(wait, gen, KODE_NO_RESOURCES, false, false, 0U);
        return;
    }
    e->append = append;
    e->over   = over;
    e->line   = 0U;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);

    /* Nothing is copied into `text`: the bytes travel by pointer (see
     * StorageTextEvt.data for what its owner owes). */
    e->text[0] = '\0';
    e->len     = (uint16_t)len;
    e->data    = data;
    e->who     = NULL;
    e->wait    = wait;
    e->gen     = gen;
    e->rsp     = NULL;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_text_request_wait(StorageWaiter *wait, uint32_t gen,
                               const char *path, const void *data,
                               uint32_t len, bool append)
{
    text_request_wait(wait, gen, path, data, len, append, false);
}

void storage_start_request_wait(StorageWaiter *wait, uint32_t gen, const char *path,
                                const void *data, uint32_t len)
{
    text_request_wait(wait, gen, path, data, len, false, true);
}

/**
 * @brief Take an ask's door and its answer from the pool.
 * @param who  The asking AO.
 * @param kind STORAGE_ASK_*.
 * @param sig  The answer's signal.
 * @param out  The answer, cleared; NULL unless KODE_OK.
 * @return KODE_OK; as kaos_ask_take(), or KODE_NO_RESOURCES for a dry pool.
 */
static kode_status_t file_ask_open(QActive const *who, uint8_t kind, enum_t sig,
                                   FileRspEvt **out)
{
    kode_status_t const rc = kaos_ask_take(&s_storage_doors[kind], who);
    FileRspEvt         *a;

    *out = NULL;
    if ( KODE_OK != rc )
    {
        return rc;
    }
    a = Q_NEW_X(FileRspEvt, 0U, sig);
    if ( NULL == a )
    {
        return kaos_ask_cancel(&s_storage_doors[kind], who, NULL);
    }
    a->rc          = (uint8_t)KODE_OK;
    a->more        = false;
    a->count       = 0U;
    a->got         = 0U;
    a->stat.exists = false;
    a->stat.is_dir = false;
    a->stat.size   = 0U;
    /* After the stat, so every byte the two views share is zero. */
    a->space.total_kb = 0U;
    a->space.free_kb  = 0U;
    *out = a;
    return KODE_OK;
}

/**
 * @brief Post one path-shaped ask.
 * @param who    The asking AO.
 * @param kind   STORAGE_ASK_*.
 * @param sig    The answer's signal.
 * @param op     storage_path_op_t.
 * @param path   Absolute, virtual; copied.
 * @param offset A read's first byte, or a listing's entries to skip.
 * @param buf    A read's lent buffer, or NULL.
 * @param max    A read's room.
 * @return As the asks in kaos.h.
 */
static kode_status_t path_ask(QActive *who, uint8_t kind, enum_t sig, uint8_t op,
                              const char *path, uint32_t offset, void *buf, uint32_t max)
{
    FileRspEvt     *a;
    StoragePathEvt *e;
    kode_status_t   rc = file_ask_open(who, kind, sig, &a);

    if ( KODE_OK != rc )
    {
        return rc;
    }
    e = Q_NEW_X(StoragePathEvt, 0U, STORAGE_PATH_REQ_SIG);
    if ( NULL == e )
    {
        return kaos_ask_cancel(&s_storage_doors[kind], who, &a->super);
    }
    e->op     = op;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);
    e->who    = who;
    e->max    = max;
    e->offset = offset;
    e->wait   = NULL;
    e->gen    = 0U;
    e->rsp    = a;
    e->buf    = buf;
    return kaos_ask_post(&s_storage_doors[kind], who, AO_Storage, &e->super, &a->super,
                         KQP_STORAGE_CMD_MARGIN);
}

kode_status_t storage_stat_ask(QActive *who, const char *path)
{
    return path_ask(who, (uint8_t)STORAGE_ASK_STAT, FILE_STATUS_RSP_SIG,
                    (uint8_t)STORAGE_PATH_STAT, path, 0U, NULL, 0U);
}

kode_status_t storage_list_ask(QActive *who, const char *path, uint16_t skip)
{
    return path_ask(who, (uint8_t)STORAGE_ASK_LIST, FILE_LIST_END_SIG,
                    (uint8_t)STORAGE_PATH_LIST, path, (uint32_t)skip, NULL, 0U);
}

kode_status_t storage_mkdir_ask(QActive *who, const char *path)
{
    return path_ask(who, (uint8_t)STORAGE_ASK_FOLDER, FILE_FOLDER_RSP_SIG,
                    (uint8_t)STORAGE_PATH_MKDIR, path, 0U, NULL, 0U);
}

kode_status_t storage_delete_ask(QActive *who, const char *path)
{
    return path_ask(who, (uint8_t)STORAGE_ASK_DELETE, FILE_DELETE_RSP_SIG,
                    (uint8_t)STORAGE_PATH_DELETE, path, 0U, NULL, 0U);
}

kode_status_t storage_read_ask(QActive *who, const char *path, uint32_t offset, void *buf,
                               uint32_t cap)
{
    return path_ask(who, (uint8_t)STORAGE_ASK_READ, FILE_READ_RSP_SIG,
                    (uint8_t)STORAGE_PATH_CAT, path, offset, buf, cap);
}

kode_status_t storage_rename_ask(QActive *who, const char *from, const char *to)
{
    FileRspEvt     *a;
    StoragePairEvt *e;
    kode_status_t   rc = file_ask_open(who, (uint8_t)STORAGE_ASK_RENAME, FILE_RENAME_RSP_SIG, &a);

    if ( KODE_OK != rc )
    {
        return rc;
    }
    e = Q_NEW_X(StoragePairEvt, 0U, STORAGE_PAIR_REQ_SIG);
    if ( NULL == e )
    {
        return kaos_ask_cancel(&s_storage_doors[STORAGE_ASK_RENAME], who, &a->super);
    }
    e->op   = (uint8_t)STORAGE_PAIR_MOVE;
    (void)snprintf(e->src, sizeof(e->src), "%s", from);
    (void)snprintf(e->dst, sizeof(e->dst), "%s", to);
    e->who  = who;
    e->wait = NULL;
    e->gen  = 0U;
    e->rsp  = a;
    return kaos_ask_post(&s_storage_doors[STORAGE_ASK_RENAME], who, AO_Storage, &e->super,
                         &a->super, KQP_STORAGE_CMD_MARGIN);
}

kode_status_t storage_space_ask(QActive *who, const char *path)
{
    return path_ask(who, (uint8_t)STORAGE_ASK_SPACE, FILE_SPACE_RSP_SIG,
                    (uint8_t)STORAGE_PATH_SPACE, path, 0U, NULL, 0U);
}

kode_status_t storage_write_ask(QActive *who, const char *path, const void *data, uint32_t len,
                                bool append)
{
    FileRspEvt     *a;
    StorageTextEvt *e;
    kode_status_t   rc;

    if ( (uint32_t)UINT16_MAX < len )
    {
        return KODE_DENIED;   /* StorageTextEvt counts its bytes in a uint16_t */
    }
    rc = file_ask_open(who, (uint8_t)STORAGE_ASK_WRITE, FILE_WRITE_RSP_SIG, &a);
    if ( KODE_OK != rc )
    {
        return rc;
    }
    e = Q_NEW_X(StorageTextEvt, 0U, STORAGE_TEXT_REQ_SIG);
    if ( NULL == e )
    {
        return kaos_ask_cancel(&s_storage_doors[STORAGE_ASK_WRITE], who, &a->super);
    }
    e->append  = append;
    e->over    = false;
    e->line    = 0U;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);
    e->text[0] = '\0';
    e->len     = (uint16_t)len;
    e->data    = data;
    e->who     = who;
    e->wait    = NULL;
    e->gen     = 0U;
    e->rsp     = a;
    return kaos_ask_post(&s_storage_doors[STORAGE_ASK_WRITE], who, AO_Storage, &e->super,
                         &a->super, KQP_STORAGE_CMD_MARGIN);
}

bool storage_recv_request(QActive *who, const char *path, uint32_t size,
                          uint32_t crc32, uint8_t src)
{
    StorageRecvEvt *e = Q_NEW_X(StorageRecvEvt, 0U, STORAGE_RECV_REQ_SIG);
    if ( NULL == e )
    {
        /* Reported false, unlike the requests above: a console command
         * waits on this, and its watchdog would blame the host. */
        KLOG_E(TAG, "out of events; file_put request dropped");
        return false;
    }
    e->size  = size;
    e->crc32 = crc32;
    (void)snprintf(e->path, sizeof(e->path), "%s", path);
    e->who   = who;
    e->src   = src;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
    return true;
}

void storage_list_one(kdrv_medium_t medium, bool images_only, bool last)
{
    (void)storage_cmd(medium, STORAGE_OP_LIST, images_only, last);
}

void storage_list_request(QActive *who)
{
    /* Remount the card before looking at it: FATFS answers from what it read
     * at mount, so a swapped or PC-written card would list stale. A mount, not
     * the probe, which gives up after one failure per boot. Posted, so these
     * run before the page asked below; nothing has a file open here. The
     * internal partition cannot change behind our back and is left alone. */
    static bool s_listed;   /* one caller, AO_Gui's step */

    /* The first listing of a boot is not a rescan: the mount of a moment ago
     * is as honest as another, and 50 ms sooner. */
    if ( s_listed )
    {
        storage_request(KDRV_MEDIUM_SD, STORAGE_OP_UNMOUNT);
    }
    s_listed = true;
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);

    storage_list_page(0U, who);
}

void storage_list_page(uint16_t skip, QActive *who)
{
    StorageListPageEvt *e =
        Q_NEW_X(StorageListPageEvt, 0U, STORAGE_LIST_PAGE_SIG);
    if ( NULL == e )
    {
        /* An empty pool: the asker's own round window closes the question. */
        return;
    }
    e->skip = skip;
    e->who  = who;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_open_request(const char *name, QActive *who)
{
    StorageOpenEvt *e = Q_NEW_X(StorageOpenEvt, 0U, STORAGE_OPEN_REQ_SIG);
    if ( NULL == e )
    {
        return;
    }
    (void)snprintf(e->name, sizeof(e->name), "%s", name);
    e->who = who;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_desc_request(const char *name, QActive *who)
{
    StorageDescReqEvt *e = Q_NEW_X(StorageDescReqEvt, 0U, STORAGE_DESC_REQ_SIG);
    if ( NULL != e )
    {
        (void)snprintf(e->name, sizeof(e->name), "%s", name);
        e->who = who;
        QACTIVE_POST(AO_Storage, &e->super, (void *)0);
    }
}

/**
 * @brief Answer a folder question that cannot be answered for real: busy,
 *        nothing read, then the end marker.
 *
 * Every folder question gets its fields and its end: the launcher starts the
 * next folder on the end marker. Static events, because this is what is said
 * when the pool is dry; the project is left empty.
 *
 * @param who Where the answer goes; NULL asks for none.
 */
static void appdata_answer_busy(QActive *who)
{
    static const AppDataFieldsEvt fields = {
        .super       = QEVT_INITIALIZER(APPDATA_FIELDS_SIG),
        .medium      = (uint8_t)APPDATA_MEDIUM_NONE,
        .json_status = (uint8_t)KAPP_JSON_NONE,
        .icon_status = (uint8_t)APPDATA_ICON_BUSY,
    };
    static const QEvt end = QEVT_INITIALIZER(APPDATA_END_SIG);

    if ( NULL != who )
    {
        QACTIVE_POST(who, &fields.super, (void *)0);
        QACTIVE_POST(who, &end, (void *)0);
    }
}

void appdata_request(const char *project, QActive *who)
{
    AppDataReqEvt *e = Q_NEW_X(AppDataReqEvt, 0U, APPDATA_REQ_SIG);
    if ( NULL != e )
    {
        (void)snprintf(e->project, sizeof(e->project), "%s", project);
        e->who = who;
        QACTIVE_POST(AO_Storage, &e->super, (void *)0);
    }
    else
    {
        KLOG_E(TAG, "out of events; the folder of '%s' is answered busy",
               project);
        appdata_answer_busy(who);
    }
}

/**
 * @brief Post APPDATA_RM_REQ_SIG for @p project.
 * @param project The app's project name.
 * @param who     Where the answer goes.
 * @param files   Take the files folder too.
 * @return KODE_OK posted; KODE_NO_RESOURCES the pool is dry.
 */
static kode_status_t appdata_rm_post(const char *project, QActive *who,
                                     bool files)
{
    AppDataReqEvt *e = Q_NEW_X(AppDataReqEvt, 0U, APPDATA_RM_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; the data folder of '%s' is not deleted",
               project);
        return KODE_NO_RESOURCES;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->who    = who;
    e->others = false;
    e->files  = files;   /* the pool hands blocks back: said every time */
    QACTIVE_POST(AO_Storage, &e->super, (void *)0);
    return KODE_OK;
}

kode_status_t appdata_rm_request(const char *project, QActive *who)
{
    return appdata_rm_post(project, who, false);
}

kode_status_t app_folders_rm_request(const char *project, QActive *who)
{
    return appdata_rm_post(project, who, true);
}

kode_status_t storage_app_wipe_request(const char *project, QActive *who)
{
    AppDataReqEvt *e = Q_NEW_X(AppDataReqEvt, 0U, STORAGE_APP_WIPE_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; the files of '%s' are not looked at",
               project);
        return KODE_NO_RESOURCES;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->who    = who;
    e->others = false;
    e->files  = false;
    /* A card put in since the last listing is mounted before it is looked
     * at: posted first, so the wipe waits behind the call to the card. */
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    QACTIVE_POST(AO_Storage, &e->super, (void *)0);
    return KODE_OK;
}

kode_status_t storage_apps_clear_request(const char *keep, QActive *who)
{
    AppDataReqEvt *e = Q_NEW_X(AppDataReqEvt, 0U, STORAGE_APP_WIPE_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; the apps' files are not looked at");
        return KODE_NO_RESOURCES;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", keep);
    e->who    = who;
    e->others = true;
    e->files  = false;
    /* As a wipe: a card put in since the last listing is mounted first. */
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    QACTIVE_POST(AO_Storage, &e->super, (void *)0);
    return KODE_OK;
}

kode_status_t appdata_put_request(const char *project, uint8_t *buf,
                                  uint16_t json_len, uint16_t icon_len,
                                  QActive *who)
{
    AppDataPutEvt *e = Q_NEW_X(AppDataPutEvt, 0U, APPDATA_PUT_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; the data folder of '%s' goes unwritten",
               project);
        return KODE_NO_RESOURCES;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->buf      = buf;
    e->json_len = json_len;
    e->icon_len = icon_len;
    e->who      = who;
    /* A card put in since the last listing is mounted before the put weighs
     * it: posted first, so the put waits behind the call to the card. */
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    QACTIVE_POST(AO_Storage, &e->super, (void *)0);
    return KODE_OK;
}

kode_status_t appfiles_plan_request(const char *project, uint32_t files_len,
                                    uint8_t count, kfw_fl_dest_t dest,
                                    QActive *who, uint16_t tag)
{
    AppFilesPlanEvt *e;

    if ( (NULL == project) || (NULL == who)
        || (NULL == memchr(project, (int)'\0', KDRV_SLOT_PROJECT_MAX)) )
    {
        /* Not cut into a name that may be another app's. */
        return KODE_DENIED;
    }
    e = Q_NEW_X(AppFilesPlanEvt, 0U, APPFILES_PLAN_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; where the files of '%s' go is not asked",
               project);
        return KODE_NO_RESOURCES;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->files_len = files_len;
    e->count     = count;
    e->dest      = dest;
    e->who       = who;
    e->tag       = tag;
    /* A card put in since the last listing is mounted before the plan weighs
     * it: posted first, so the plan waits behind the call to the card. */
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    if ( !QACTIVE_POST_X(AO_Storage, &e->super, KQP_STORAGE_CMD_MARGIN,
                         (void *)0) )
    {
        KLOG_E(TAG, "queue full; where the files of '%s' go is not asked",
               project);
        return KODE_NO_RESOURCES;
    }
    return KODE_OK;
}

kode_status_t appfiles_put_request(const char *project, kfw_files_t *files,
                                   AppDataMedium medium, QActive *who,
                                   uint16_t tag)
{
    AppFilesPutEvt *e;

    if ( (NULL == project) || (NULL == files) || (NULL == who)
        || (NULL == memchr(project, (int)'\0', KDRV_SLOT_PROJECT_MAX)) )
    {
        /* Not cut into a name that may be another app's. */
        return KODE_DENIED;
    }
    e = Q_NEW_X(AppFilesPutEvt, 0U, APPFILES_PUT_REQ_SIG);
    if ( NULL == e )
    {
        KLOG_E(TAG, "out of events; the files of '%s' go unwritten", project);
        return KODE_NO_RESOURCES;
    }
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->files  = *files;
    e->medium = medium;
    e->who    = who;
    e->tag    = tag;
    /* A card put in since the last listing is mounted before the put writes
     * on it: posted first, so the put waits behind the call to the card. */
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    if ( !QACTIVE_POST_X(AO_Storage, &e->super, KQP_STORAGE_CMD_MARGIN,
                         (void *)0) )
    {
        KLOG_E(TAG, "queue full; the files of '%s' go unwritten", project);
        return KODE_NO_RESOURCES;
    }
    /* Posted: the buffer is AO_Storage's now, and the caller holds none. */
    files->buf   = NULL;
    files->len   = 0U;
    files->count = 0U;
    return KODE_OK;
}

/** @brief Each AppDataMedium's root, in the enum's order. */
static const char *const APPDATA_ROOT[] = { "", STORAGE_FS_ROOT, STORAGE_SD_ROOT };

/** @brief Each AppTree's tree under a root, in the enum's order. */
static const char *const APP_TREE_DIR[] = { APPDATA_TREE, APPFILES_TREE };
_Static_assert((sizeof(APP_TREE_DIR) / sizeof(APP_TREE_DIR[0]))
               == (size_t)APP_TREE_COUNT, "one tree for each AppTree");

bool appdata_folder_path(char *out, size_t cap, AppDataMedium m,
                         const char *project)
{
    return app_folder_path(out, cap, m, APP_TREE_DATA, project);
}

bool app_folder_path(char *out, size_t cap, AppDataMedium m, AppTree tree,
                     const char *project)
{
    if ( (APP_TREE_COUNT <= tree) || ('\0' == project[0])
         || (strlen(project) > APP_PROJECT_LEN) )
    {
        return false;
    }
    for ( const char *q = project; '\0' != *q; ++q )
    {
        bool const ok = (('A' <= *q) && ('Z' >= *q)) || (('a' <= *q) && ('z' >= *q))
                     || (('0' <= *q) && ('9' >= *q)) || ('_' == *q) || ('-' == *q)
                     || ('.' == *q);
        if ( !ok )
        {
            return false;   /* FAT cannot hold it, so no folder can exist */
        }
    }
    return snprintf(out, cap, "%s%s/%s", APPDATA_ROOT[m], APP_TREE_DIR[tree],
                    project) < (int)cap;
}

void storage_read_request(void)
{
    static const QEvt evt = QEVT_INITIALIZER(STORAGE_READ_REQ_SIG);
    QACTIVE_POST(AO_Storage, &evt, NULL);
}

void storage_next_request(uint8_t idx)
{
    StorageBufEvt *e = Q_NEW_X(StorageBufEvt, 0U, STORAGE_NEXT_SIG);
    if ( NULL != e )
    {
        e->idx = idx;
        QACTIVE_POST(AO_Storage, &e->super, NULL);
    }
}

void storage_close_request(void)
{
    static const QEvt evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);
    QACTIVE_POST(AO_Storage, &evt, NULL);
}

void storage_reread_request(uint32_t offset, QActive *who)
{
    StorageRereadEvt *e = Q_NEW_X(StorageRereadEvt, 0U, STORAGE_REREAD_REQ_SIG);

    if ( NULL == e )
    {
        /* The reader's chunk deadline ends the transfer: nothing comes. */
        KLOG_E(TAG, "out of events; the read again was not asked");
        return;
    }
    e->offset = offset;
    e->who    = who;
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

const uint8_t *storage_buf(uint8_t idx)
{
    return (STORAGE_BUFS > idx) ? l_storage.buf[idx] : NULL;
}

/**
 * @brief Post a whole-buffer write to AO_Storage.
 * @param name   Where the bytes go.
 * @param data   The bytes, the caller's until the answer.
 * @param len    How many.
 * @param who    Receives STORAGE_WRITE_RSP_SIG.
 * @param tag    Given back in that answer.
 * @param yields The write gives way to a download.
 */
static void write_post(const char *name, const void *data, uint32_t len,
                       QActive *who, uint32_t tag, bool yields)
{
    StorageWriteEvt *e = Q_NEW_X(StorageWriteEvt, 0U, STORAGE_WRITE_REQ_SIG);
    if ( NULL == e )
    {
        return;
    }
    (void)snprintf(e->name, sizeof(e->name), "%s", name);
    e->data   = data;
    e->len    = len;
    e->who    = who;
    e->tag    = tag;
    e->yields = yields;
    if ( '/' != name[0] )
    {
        /* A bare name may go to the card: one put in since the last listing
         * is mounted first, and the write waits behind the call to it. */
        storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    }
    QACTIVE_POST(AO_Storage, &e->super, NULL);
}

void storage_write_all_request(const char *name, const void *data,
                               uint32_t len, QActive *who, uint32_t tag)
{
    write_post(name, data, len, who, tag, false);
}

void storage_write_yield_request(const char *name, const void *data,
                                 uint32_t len, QActive *who, uint32_t tag)
{
    write_post(name, data, len, who, tag, true);
}

void storage_write_abandon_request(QActive *who)
{
    StorageWriteAbandonEvt *e = Q_NEW_X(StorageWriteAbandonEvt, 0U,
                                        STORAGE_WRITE_ABANDON_REQ_SIG);
    if ( NULL != e )
    {
        e->who = who;
        QACTIVE_POST(AO_Storage, &e->super, NULL);
    }
}

/* ---- Listing ------------------------------------------------------------- */

/**
 * @brief Send one event of a listing: to its asker, or to every subscriber.
 *
 * A page of bootable images goes to the AO that asked, so it sets the pace.
 * The one-medium listings (`sd_ls`, `fs_ls`) and a path listing asked with
 * storage_path_request() are published.
 *
 * @param who The asker, or NULL to publish.
 * @param e   The event.
 */
static void list_send(QActive *who, QEvt const *e)
{
    if ( NULL != who )
    {
        QACTIVE_POST(who, e, AO_Storage);
    }
    else
    {
        QACTIVE_PUBLISH(e, AO_Storage);
    }
}

/**
 * @brief Send the end of a page of a listing.
 *
 * Two static events rather than one taken from a pool: the end of a page is
 * what its asker is waiting on, and an empty pool must not be able to lose it.
 *
 * @param who  The asker, or NULL to publish.
 * @param more Another page follows this one.
 */
static void list_end(QActive *who, bool more)
{
    static const ListEndEvt end_more = {
        .super = QEVT_INITIALIZER(STORAGE_LIST_END_SIG), .more = true };
    static const ListEndEvt end_last = {
        .super = QEVT_INITIALIZER(STORAGE_LIST_END_SIG), .more = false };

    if ( more )
    {
        list_send(who, &end_more.super);
    }
    else
    {
        list_send(who, &end_last.super);
    }
}

typedef struct {
    kdrv_medium_t medium;
    bool          images_only;
    QActive      *who;         /**< The asker, or NULL to publish.      */
    uint32_t      base;        /**< Position of the page's first entry. */
    uint32_t      skip;        /**< Entries still to leave out: what
                                 *   earlier pages sent.                 */
    uint32_t      published;
    bool          truncated;   /**< Ran out of events part-way through. */
    bool          capped;      /**< Hit KODE_STORAGE_LIST_MAX.           */
} ListCtx;

/**
 * @brief Whether two names are the same to FAT, which keeps no case.
 * @param a One name.
 * @param b The other.
 * @return true when they differ in case at most.
 */
static bool name_is(const char *a, const char *b)
{
    return strcasecmp(a, b) == 0;
}

/** Anything not ending in .bin cannot possibly be booted. */
static bool is_app_image(const char *name)
{
    const char *dot = strrchr(name, '.');
    return (NULL != dot) && name_is(dot, ".bin");
}

/**
 * @brief Bytes a listed name may take, NUL included.
 * @param images_only The listing of the bootable images, whose readers keep a
 *                    name in KODE_APP_FILE_MAX.
 * @return KODE_APP_FILE_MAX for the images, KODE_STORAGE_NAME_MAX for any
 *         other listing.
 */
static size_t list_name_max(bool images_only)
{
    size_t max = KODE_STORAGE_NAME_MAX;

    if ( images_only )
    {
        max = KODE_APP_FILE_MAX;
    }
    return max;
}

/** Publish one entry. Runs inside kdrv_storage_list, on this AO's thread. */
static bool publish_entry(const char *name, uint32_t size, void *ctx)
{
    ListCtx *c = (ListCtx *)ctx;

    if ( c->images_only && !is_app_image(name) )
    {
        return true;
    }

    /* Skip rather than truncate: a name that does not fit the event would come
     * back as a request nobody could resolve to a file. */
    size_t const len = strlen(name);
    size_t const max = list_name_max(c->images_only);
    if ( max <= len )
    {
        KLOG_W(TAG, "ignoring '%s': name longer than %u chars",
               name, (unsigned)(max - 1U));
        return true;
    }

    /* Counted after both filters, so a skip lands on the file it landed on
     * when the earlier page was walked. */
    if ( 0U < c->skip )
    {
        --c->skip;
        return true;
    }

    if ( KODE_STORAGE_LIST_MAX <= c->published )
    {
        c->capped = true;
        return false;
    }

    StorageEntryEvt *ev = Q_NEW_X(StorageEntryEvt, 0U, STORAGE_ENTRY_SIG);
    if ( NULL == ev )
    {
        /* Out of pool blocks. End the walk rather than assert - but say so,
         * because a listing that quietly stops short is a listing that lies.
         * The usual cause is AO_Gui: it subscribes to these and is their
         * lowest-priority subscriber, so it can be holding a whole
         * listing's worth of events while everything above it runs. */
        c->truncated = true;
        return false;
    }
    (void)memcpy(ev->name, name, len + 1U);
    ev->size    = size;
    ev->from_sd = (KDRV_MEDIUM_SD == c->medium);
    ev->pos     = (uint16_t)(c->base + c->published);
    /* kdrv_storage_entry_cb above carries no is_dir argument - this walk
     * genuinely does not know, and false is said outright rather than left
     * to whatever the pool block last held. */
    ev->is_dir  = false;
    ev->name_cut = false;
    list_send(c->who, &ev->super);
    ++c->published;
    return true;
}

/** @brief Walk one medium, publishing an entry per file, and say so when the listing was cut. */
static void do_list(kdrv_medium_t medium, bool images_only)
{
    ListCtx ctx = { .medium = medium, .images_only = images_only,
                    .who = NULL, .base = 0U, .skip = 0U, .published = 0U,
                    .truncated = false, .capped = false };
    (void)kdrv_storage_list(medium, &publish_entry, &ctx);
    if ( ctx.capped )
    {
        KLOG_W(TAG, "listing stopped at %u entries (the ceiling)",
               (unsigned)KODE_STORAGE_LIST_MAX);
    }
    else if ( ctx.truncated )
    {
        KLOG_W(TAG, "listing cut short: no event blocks left");
    }
}

/**
 * @brief Publish one page of the bootable images on every medium.
 *
 * The card, then the internal partition, as one listing: `published` carries
 * on from one medium to the next. A page cut by an empty pool also says more
 * follows, so the asker asks again from what it holds.
 *
 * @param skip Images to leave out: the ones earlier pages sent.
 * @param who  The asker; the page is posted to it alone.
 */
static void do_list_apps(uint32_t skip, QActive *who)
{
    static const kdrv_medium_t order[] = { KDRV_MEDIUM_SD, KDRV_MEDIUM_FS };
    ListCtx ctx = { .medium = KDRV_MEDIUM_SD, .images_only = true,
                    .who = who, .base = skip, .skip = skip, .published = 0U,
                    .truncated = false, .capped = false };

    for ( size_t i = 0U; (sizeof(order) / sizeof(order[0])) > i; ++i )
    {
        ctx.medium = order[i];
        (void)kdrv_storage_list(order[i], &publish_entry, &ctx);
        if ( ctx.capped || ctx.truncated )
        {
            break;
        }
    }
    if ( ctx.truncated )
    {
        KLOG_W(TAG, "listing cut short: no event blocks left");
    }
    else if ( ctx.capped )
    {
        KLOG_D(TAG, "page from %u: %u entries, more",
               (unsigned)skip, (unsigned)ctx.published);
    }
    else
    {
        /* The last page: nothing to say. */
    }
    list_end(who, ctx.capped || ctx.truncated);
}

/**
 * @brief Which medium a STORAGE_ENTRY_SIG born of a path walk should claim.
 *
 * kdrv_storage_medium_of() answers for the walked path. "/" names no volume,
 * so its children ("sdcard", "storage") are asked about instead.
 */
static bool path_entry_from_sd(const char *dir_path, const char *name)
{
    if ( strcmp(dir_path, "/") != 0 )
    {
        return (kdrv_storage_medium_of(dir_path) == KDRV_MEDIUM_SD);
    }

    char root_child[KODE_PATH_MAX];
    (void)snprintf(root_child, sizeof(root_child), "/%s", name);
    return (kdrv_storage_medium_of(root_child) == KDRV_MEDIUM_SD);
}

typedef struct {
    const char *dir_path;      /**< What was asked for; feeds from_sd above. */
    uint32_t    published;
    bool        truncated;     /**< Ran out of events part-way through.     */
    bool        capped;        /**< Hit KODE_STORAGE_LIST_MAX, or the
                                 *   requester's own array filled up.       */
    StorageWaiter *wait;       /**< A blocked task's rows, or NULL to
                                 *   publish the walk as events.            */
    QActive    *ask;           /**< An asking AO the page is posted to, or
                                 *   NULL.                                  */
    uint32_t    skip;          /**< An ask's or a blocked task's entries
                                 *   still to leave out.                    */
    uint32_t    base;          /**< An ask's first entry's position.        */
} PathListCtx;

/**
 * @brief Copy a listed name into an entry's KODE_STORAGE_NAME_MAX bytes, cut
 *        at a whole UTF-8 character when it is longer.
 * @param out  The entry's name.
 * @param name The name the walk found.
 * @return true when the name was cut.
 */
static bool entry_name_copy(char *out, const char *name)
{
    size_t const len = khal_utf8_fit(name, KODE_STORAGE_NAME_MAX - 1U);

    (void)memcpy(out, name, len);
    out[len] = '\0';
    return '\0' != name[len];
}

/**
 * @brief Post one entry of an ask's page, leaving KODE_STORAGE_LIST_FREE_SLOTS
 *        free in the asker's queue; an entry that does not fit ends the page.
 * @param c      The walk.
 * @param name   The entry's name, of any length.
 * @param is_dir A directory.
 * @param size   Its bytes.
 * @return false to end the walk: the page is full, or the pool or the asker's queue is.
 */
static bool ask_path_entry(PathListCtx *c, const char *name, bool is_dir, uint32_t size)
{
    StorageEntryEvt *ev;

    if ( 0U < c->skip )
    {
        --c->skip;
        return true;
    }
    if ( KODE_STORAGE_LIST_MAX <= c->published )
    {
        c->capped = true;
        return false;
    }
    ev = Q_NEW_X(StorageEntryEvt, 0U, STORAGE_ENTRY_SIG);
    if ( NULL == ev )
    {
        c->truncated = true;
        return false;
    }
    ev->name_cut = entry_name_copy(ev->name, name);
    ev->size     = size;
    ev->from_sd  = path_entry_from_sd(c->dir_path, name);
    ev->is_dir   = is_dir;
    ev->pos      = (uint16_t)(c->base + c->published);
    if ( !QACTIVE_POST_X(c->ask, &ev->super, KODE_STORAGE_LIST_FREE_SLOTS, AO_Storage) )
    {
        c->truncated = true;   /* QP took the entry back; the page ends here */
        return false;
    }
    ++c->published;
    return true;
}

/**
 * @brief Publish one entry of a path walk. Runs inside
 *        kdrv_storage_list_path(), on this AO's thread.
 *
 * Only the path walk knows `is_dir`, which `ls` prints as `type=file|dir`.
 * A name longer than an entry holds is listed cut and marked `name_cut`: the
 * entry is there, and a page counts it like any other.
 */
static bool publish_path_entry(const char *name, bool is_dir, uint32_t size,
                               void *ctx)
{
    PathListCtx *c = (PathListCtx *)ctx;

    if ( NULL != c->ask )
    {
        return ask_path_entry(c, name, is_dir, size);
    }
    if ( NULL != c->wait )
    {
        /* A blocked task asked: the row goes straight into its own array and
         * nothing is published. Its array's size is the ceiling, not
         * KODE_STORAGE_LIST_MAX, and it is told when there was more. The
         * entries earlier pages gave are left out first. */
        if ( 0U < c->skip )
        {
            --c->skip;
            return true;
        }
        if ( c->published >= c->wait->cap )
        {
            c->capped = true;
            return false;
        }
        StorageRow * const row = &c->wait->rows[c->published];
        row->name_cut = entry_name_copy(row->name, name);
        row->is_dir   = is_dir;
        row->size     = size;
        ++c->published;
        return true;
    }

    if ( KODE_STORAGE_LIST_MAX <= c->published )
    {
        c->capped = true;
        return false;
    }

    StorageEntryEvt *ev = Q_NEW_X(StorageEntryEvt, 0U, STORAGE_ENTRY_SIG);
    if ( NULL == ev )
    {
        /* Out of pool blocks - end the walk and say so, exactly as
         * publish_entry() does and for the same reason: AO_Gui subscribes to
         * this signal too, its lowest-priority subscriber. */
        c->truncated = true;
        return false;
    }
    ev->name_cut = entry_name_copy(ev->name, name);
    ev->size     = size;
    ev->from_sd  = path_entry_from_sd(c->dir_path, name);
    ev->is_dir   = is_dir;
    ev->pos      = (uint16_t)c->published;
    QACTIVE_PUBLISH(&ev->super, &l_storage.super);
    ++c->published;
    return true;
}

/**
 * @brief Answer an ask's STORAGE_PATH_LIST: a page of entries posted to the
 *        asker, then its end, FILE_LIST_END_SIG with the count and whether more
 *        follow. A path that is not a directory is KODE_DENIED, not an empty page;
 *        a page that finds no room for its first entry is KODE_NO_RESOURCES.
 * @param path The directory.
 * @param skip Entries earlier pages sent.
 */
static void list_ask(const char *path, uint32_t skip)
{
    kdrv_stat_t   st  = { .exists = false, .is_dir = false, .size = 0U };
    kode_status_t rc  = kdrv_storage_stat(path, &st);
    PathListCtx   ctx = { .dir_path = path, .published = 0U,
                          .truncated = false, .capped = false, .wait = NULL,
                          .ask = s_ask_who, .skip = skip, .base = skip };

    if ( (KODE_OK == rc) && (!st.exists || !st.is_dir) )
    {
        rc = KODE_DENIED;
    }
    if ( KODE_OK == rc )
    {
        rc = kdrv_storage_list_path(path, &publish_path_entry, &ctx);
    }
    if ( (KODE_OK == rc) && ctx.truncated && (0U == ctx.published) )
    {
        /* Not one entry found room: the asker asking again would get the same. */
        rc = KODE_NO_RESOURCES;
    }
    s_ask_rsp->count = (uint16_t)ctx.published;
    s_ask_rsp->more  = ctx.capped || ctx.truncated;
    file_ask_answer(rc, NULL);
}

/**
 * @brief Answer a STORAGE_PATH_LIST request.
 *
 * Same ceiling (KODE_STORAGE_LIST_MAX), "!" line and event shape as sd_ls.
 * The terminator is unconditional, even on a refusal from
 * kdrv_storage_list_path(): the requester waits on STORAGE_LIST_END_SIG.
 * An ask's listing is list_ask()'s.
 *
 * @param path The directory.
 * @param skip An ask's or a blocked task's entries to skip; 0 for a published
 *             listing, which takes none.
 */
static void do_path_list(const char *path, uint32_t skip)
{
    PathListCtx ctx = { .dir_path = path, .published = 0U,
                        .truncated = false, .capped = false,
                        .wait = s_waiter, .ask = NULL, .skip = skip, .base = 0U };

    if ( NULL != s_ask_rsp )
    {
        list_ask(path, skip);
        return;
    }
    kode_status_t const rc =
        kdrv_storage_list_path(path, &publish_path_entry, &ctx);
    if ( ctx.capped )
    {
        /* A blocked task reads a long folder a page at a time and is told
         * there is more (`cut`): a full page is no fault of its own. A
         * listing published whole has met its ceiling, and that is said. */
        if ( NULL == s_waiter )
        {
            KLOG_W(TAG, "listing stopped at %u entries (the ceiling)",
                   (unsigned)ctx.published);
        }
    }
    else if ( ctx.truncated )
    {
        KLOG_W(TAG, "listing cut short: no event blocks left");
    }
    else if ( KODE_OK != rc )
    {
        /* A folder that is not there is an answer, not a fault: `appdata_ls`
         * lists two that a board with no app data never made. */
        kdrv_stat_t st = { .exists = false, .is_dir = false, .size = 0U };

        if ( (kdrv_storage_stat(path, &st) == KODE_OK) && !st.exists )
        {
            KLOG_D(TAG, "nothing at '%s' to list", path);
        }
        else
        {
            KLOG_W(TAG, "cannot list '%s'", path);
        }
    }
    else
    {
        /* Listed whole. */
    }

    if ( NULL != s_waiter )
    {
        /* Written before the wake, never after: wake_waiter()'s release store
         * is what publishes these two to the other core along with the rows
         * themselves. `cut` is the whole reason a caller can tell a directory
         * of exactly `cap` entries from one that had more - the count alone
         * cannot say it. */
        s_waiter->got = (uint32_t)ctx.published;
        s_waiter->cut = ctx.capped || ctx.truncated;
        wake_waiter(s_waiter, s_waiter_gen, rc, false, false, 0U);
        return;
    }
    list_end(NULL, false);
}

/* ---- Reading ------------------------------------------------------------- */

/** Find a buffer nobody is holding. @return STORAGE_BUFS when they are all out. */
static uint8_t free_buf(Storage * const me)
{
    for ( uint8_t i = 0U; STORAGE_BUFS > i; ++i )
    {
        if ( !me->lent[i] )
        {
            return i;
        }
    }
    return STORAGE_BUFS;
}

/** Fill a free buffer and send it to the reader. */
static void serve_read(Storage * const me)
{
    if ( NULL == me->reader )
    {
        return;                       /* nothing open; a stale request */
    }
    if ( me->rd_failed || me->rd_again )
    {
        /* After a failed chunk the file's position is not known: nothing is
         * read until the reader asks for the file again or closes it. */
        return;
    }
    uint8_t const idx = free_buf(me);
    if ( STORAGE_BUFS <= idx )
    {
        KLOG_W(TAG, "both buffers are out on loan; read request ignored");
        return;
    }

    size_t got = 0U;
    kode_status_t const st =
        kdrv_storage_read(me->buf[idx], STORAGE_CHUNK, &got);

    if ( KODE_OK != st )
    {
        me->rd_failed = true;
    }

    StorageDataEvt *ev = Q_NEW_X(StorageDataEvt, 0U, STORAGE_DATA_SIG);
    if ( NULL == ev )
    {
        /* Bounded: without an event the reader would wait forever, so say so
         * loudly rather than stalling in silence. */
        KLOG_E(TAG, "out of events mid-read; the transfer will stall");
        return;
    }
    me->lent[idx] = (KODE_OK == st) && (0U < got);

    ev->idx    = idx;
    ev->len    = (uint16_t)got;
    ev->eof    = (0U == got);
    ev->status = (uint8_t)st;
    QACTIVE_POST(me->reader, &ev->super, &me->super);
}

/** @brief End the read conversation: close the reader and take back every lent buffer. */
static void close_file(Storage * const me)
{
    /* Always a read (the close handler refuses during a write), so
     * the close status, about a writer's buffered bytes, is ignored. */
    (void)kdrv_storage_close();
    me->reader = NULL;
    for ( uint8_t i = 0U; STORAGE_BUFS > i; ++i )
    {
        me->lent[i] = false;
    }
    me->rd_failed = false;
    me->rd_again  = false;
}

/**
 * @brief Note the file a reader opened, for a read again.
 *
 * @param me     The AO.
 * @param name   What the opener asked for: a virtual path or a bare name.
 * @param medium Where it was found.
 */
static void reader_note(Storage * const me, const char *name, kdrv_medium_t medium)
{
    int n;

    if ( '/' == name[0] )
    {
        n = snprintf(me->rd_path, sizeof(me->rd_path), "%s", name);
    }
    else if ( KDRV_MEDIUM_SD == medium )
    {
        n = snprintf(me->rd_path, sizeof(me->rd_path), "%s/%s", STORAGE_SD_ROOT, name);
    }
    else
    {
        n = snprintf(me->rd_path, sizeof(me->rd_path), "%s/%s", STORAGE_FS_ROOT, name);
    }
    me->rd_sd     = (KDRV_MEDIUM_SD == medium) && (0 < n) && ((size_t)n < sizeof(me->rd_path));
    me->rd_off    = 0U;
    me->rd_failed = false;
    me->rd_again  = false;
}

/**
 * @brief Tell @p who that its read again did not happen: one chunk with an error.
 *
 * @param who The reader.
 */
static void reread_refused(QActive *who)
{
    StorageDataEvt *ev = NULL;

    if ( NULL != who )
    {
        ev = Q_NEW_X(StorageDataEvt, 0U, STORAGE_DATA_SIG);
    }
    if ( NULL == ev )
    {
        KLOG_E(TAG, "a read again could not be answered");
        return;
    }
    ev->idx    = 0U;
    ev->len    = 0U;
    ev->eof    = false;
    ev->status = (uint8_t)KODE_ERROR;
    QACTIVE_POST(who, &ev->super, &l_storage.super);
}

/**
 * @brief The read again failed: the handle is closed, every buffer is back and
 *        the reader gets one chunk with an error, as for a chunk that failed.
 *
 * The reader keeps its turn until its own close: a close carries no asker, and
 * an open held meanwhile and served now would be the file that close ends.
 * Nothing more is read, and nothing more is read again.
 *
 * @param me The AO.
 */
static void reread_fail(Storage * const me)
{
    (void)kdrv_storage_close();
    for ( uint8_t i = 0U; STORAGE_BUFS > i; ++i )
    {
        me->lent[i] = false;
    }
    me->rd_again  = false;
    me->rd_failed = true;
    me->rd_sd     = false;   /* no remount owed at the close: this one was tried */
    reread_refused(me->reader);
}

/**
 * @brief Is anything already using a file handle, or one of the two
 *        streaming buffers behind them?
 *
 * kdrv_storage has one reader and one writer for the whole system, and every
 * path that opens anything, or uses buf[0]/buf[1], asks this first. The card
 * test, a mid-walk `cat`, a `cp`, a `file_put`, an `appdata_put`, the wipe of
 * an app's files, the put of an app's files or the removal of a files folder
 * and a card call past its deadline (sdj.expired) all hold a handle, a buffer
 * or the volume.
 */
static bool busy(const Storage * const me)
{
    return (NULL != me->reader) || (NULL != me->writer) || (0U != me->t_phase)
        || (NULL != me->c_who) || (NULL != me->p_who) || (NULL != me->r_who)
        || (NULL != me->g_who) || (NULL != me->x_who) || (NULL != me->f_who)
        || me->sdj.expired;
}

/** @brief The task name of @p ao, for a log line; "?" when it has none. */
static const char *ao_name(QActive const *ao)
{
    const char *name = "?";

    if ( NULL != ao )
    {
        (void)kqp_prio_taken((uint8_t)ao->prio, &name);
    }
    return name;
}

/**
 * @brief Say why busy() holds, naming the file and who holds it, and that
 *        @p refused is refused for it.
 *
 * @param me      The AO, busy.
 * @param refused What was asked for.
 */
static void busy_say(Storage const * const me, const char *refused)
{
    if ( NULL != me->reader )
    {
        KLOG_W(TAG, "a file is already open: '%s', read by %s; '%s' refused",
               me->rd_path, ao_name(me->reader), refused);
    }
    else if ( NULL != me->writer )
    {
        KLOG_W(TAG, "a file is already open: '%s', written by %s; '%s' refused",
               me->w_name, ao_name(me->writer), refused);
    }
    else if ( NULL != me->p_who )
    {
        KLOG_W(TAG, "a file is already open: the copy to '%s' by %s; '%s' refused",
               me->p_dst, ao_name(me->p_who), refused);
    }
    else if ( NULL != me->r_who )
    {
        KLOG_W(TAG, "a file is already open: '%s', arriving for %s; '%s' refused",
               me->r_path, ao_name(me->r_who), refused);
    }
    else if ( NULL != me->c_who )
    {
        KLOG_W(TAG, "a file is already open: '%s', read out for %s; '%s' refused",
               me->c_path, ao_name(me->c_who), refused);
    }
    else if ( NULL != me->g_who )
    {
        KLOG_W(TAG, "a file is already open: the data folder of '%s' for %s; '%s' refused",
               me->g_project, ao_name(me->g_who), refused);
    }
    else if ( NULL != me->x_who )
    {
        KLOG_W(TAG, "a file is already open: the wipe of '%s' for %s; '%s' refused",
               me->x_project, ao_name(me->x_who), refused);
    }
    else if ( (NULL != me->f_who) && (APPFILES_JOB_RM == me->f_job) )
    {
        KLOG_W(TAG, "a file is already open: the files folder of '%s' being "
                    "removed for %s; '%s' refused", me->f_project,
               ao_name(me->f_who), refused);
    }
    else if ( NULL != me->f_who )
    {
        KLOG_W(TAG, "a file is already open: the files of '%s' being put for "
                    "%s; '%s' refused", me->f_project, ao_name(me->f_who),
               refused);
    }
    else if ( 0U != me->t_phase )
    {
        KLOG_W(TAG, "a file is already open: the card test; '%s' refused", refused);
    }
    else
    {
        KLOG_W(TAG, "a file is already open: a call to the card past its "
                    "deadline; '%s' refused", refused);
    }
}

/**
 * @brief Read up to @p max bytes of @p path in one step, reader slot untouched.
 *
 * Open, read and close in one dispatch step, so the one handle is never left held.
 *
 * @param path Absolute, virtual: "/storage/..." or "/sdcard/...".
 * @param buf  Where the bytes go.
 * @param max  How many at most.
 * @param[out] got   How many arrived.
 * @param[out] size  The file's whole length, which may exceed @p max.
 * @return false when the file is not there or cannot be opened.
 */
static bool appdata_read_file(const char *path, void *buf, size_t max,
                              size_t *got, uint32_t *size)
{
    if ( kdrv_storage_open_path(path, size) != KODE_OK )
    {
        return false;
    }
    kode_status_t const st = kdrv_storage_read(buf, max, got);
    (void)kdrv_storage_close();
    return KODE_OK == st;
}

/* ---- Deleting one app's data folder ---------------------------------------
 * kdrv_storage has no recursive delete; this is a bounded one, two levels deep,
 * for the app folder layout (https://docs.kode.diy/sdk/kdrv/apps).
 * Names are collected first and deleted afterwards, never inside the walk:
 * FAT makes no promise about readdir() after the current entry is removed.
 * A pass holds APPDATA_RM_MAX entries; a level is emptied by passes repeated
 * while a pass is cut and removes something.
 */

#define APPDATA_RM_MAX  8U   /**< Entries one pass collects; see `cut`. */

/** @brief One directory level, read into names before anything is removed. */
typedef struct {
    char    name[APPDATA_RM_MAX][KAPP_DATA_ICON_MAX];
    bool    is_dir[APPDATA_RM_MAX];
    uint8_t n;
    uint8_t gone;  /**< Files the pass removed. */
    bool    cut;   /**< More entries than a pass holds, or a name too long. */
    bool    keep_pair; /**< Leave app.json and icon.k64 out of the pass. */
    bool    said;  /**< A file of the folder in hand that would not go is
                    *   named already: kept across the folder's passes. */
} AppDataRmList;

/** @brief The one pass's scratch: a delete or a put's sweep runs one at a time. */
static AppDataRmList l_appdata_list;

/** @brief kdrv_path_entry_cb: remember one entry, delete nothing. */
static bool appdata_rm_entry(const char *name, bool is_dir, uint32_t size,
                             void *ctx)
{
    AppDataRmList * const l = (AppDataRmList *)ctx;
    (void)size;

    if ( l->keep_pair && ((strcmp(name, APPDATA_JSON_NAME) == 0)
                          || (strcmp(name, APPDATA_ICON_NAME) == 0)) )
    {
        return true;
    }
    if ( (APPDATA_RM_MAX <= l->n) || (strlen(name) >= sizeof(l->name[0])) )
    {
        l->cut = true;
        return true;   /* keep walking: `cut` is what the caller acts on */
    }
    (void)snprintf(l->name[l->n], sizeof(l->name[0]), "%s", name);
    l->is_dir[l->n] = is_dir;
    ++l->n;
    return true;
}

/**
 * @brief One pass over a directory: remove the files it lists.
 *
 * @param dir   Absolute path of the directory to empty.
 * @param l     Scratch, filled by the walk; caller's, so the two levels
 *              below can share one.
 * @param[in,out] sub  The one subdirectory, "" until a pass finds it - only
 *              the top level wants it. NULL when subdirectories are of no
 *              interest, which is the case one level down, where they are
 *              simply left.
 * @param sub_cap Size of @p sub.
 * @param keep_pair Leave app.json and icon.k64 where they are: what a put
 *              has just put in place.
 * @return true when everything the pass listed is gone and it was not cut.
 *         The first file that would not go is named in the log once for the
 *         folder (AppDataRmList.said).
 */
static bool appdata_rm_files(const char *dir, AppDataRmList *l, char *sub,
                             size_t sub_cap, bool keep_pair)
{
    char       path[APPDATA_PATH_MAX];
    bool       all  = true;
    bool const said = l->said;

    (void)memset(l, 0, sizeof(*l));
    l->keep_pair = keep_pair;
    l->said      = said;
    if ( kdrv_storage_list_path(dir, &appdata_rm_entry, l) != KODE_OK )
    {
        return false;
    }
    for ( uint8_t i = 0U; i < l->n; ++i )
    {
        if ( snprintf(path, sizeof(path), "%s/%s", dir, l->name[i])
            >= (int)sizeof(path) )
        {
            all = false;
            continue;
        }
        if ( l->is_dir[i] )
        {
            if ( (NULL != sub) && ('\0' == sub[0]) )
            {
                (void)snprintf(sub, sub_cap, "%s", l->name[i]);
            }
            else if ( (NULL != sub) && (strcmp(sub, l->name[i]) == 0) )
            {
                /* The subdirectory an earlier pass found. */
            }
            else
            {
                all = false;   /* deeper than the format goes */
            }
        }
        else if ( kdrv_storage_unlink(path) != KODE_OK )
        {
            if ( !l->said )
            {
                KLOG_W(TAG, "'%s' would not go", path);
                l->said = true;
            }
            all = false;
        }
        else
        {
            ++l->gone;
        }
    }
    return all && !l->cut;
}

/**
 * @brief Empty one directory of its files, whatever their number: passes
 *        repeat while a pass is cut and removes something.
 *
 * Each pass removes at least one file or is the last, so the passes end.
 *
 * @param dir   Absolute path of the directory to empty.
 * @param l     Scratch for each pass.
 * @param[out] sub  The one subdirectory found, or "": see appdata_rm_files().
 *              NULL one level down.
 * @param sub_cap Size of @p sub.
 * @param keep_pair Leave app.json and icon.k64 where they are.
 * @return true when everything the directory held is gone.
 */
static bool appdata_rm_level(const char *dir, AppDataRmList *l, char *sub,
                             size_t sub_cap, bool keep_pair)
{
    bool all;
    bool again;

    if ( NULL != sub )
    {
        sub[0] = '\0';
    }
    l->said = false;
    do
    {
        all   = appdata_rm_files(dir, l, sub, sub_cap, keep_pair);
        again = l->cut && (0U < l->gone);
    } while ( again );
    return all;
}

/**
 * @brief Delete one app folder, of either tree, whatever medium it is on.
 *
 * @param folder Absolute path of the folder: what app_folder_path() wrote.
 * @return KODE_OK the folder is gone, KODE_ERROR there was none,
 *         KODE_IO_ERROR it is there and something in it would not go.
 */
static kode_status_t appdata_rm_tree(const char *folder)
{
    AppDataRmList * const list = &l_appdata_list;
    char        sub[KAPP_DATA_ICON_MAX];
    char        path[APPDATA_PATH_MAX];
    kdrv_stat_t st;

    if ( (kdrv_storage_stat(folder, &st) != KODE_OK) || !st.exists || !st.is_dir )
    {
        return KODE_ERROR;
    }

    bool all = appdata_rm_level(folder, list, sub, sizeof(sub), false);
    if ( '\0' != sub[0] )
    {
        if ( snprintf(path, sizeof(path), "%s/%s", folder, sub)
            < (int)sizeof(path) )
        {
            all = appdata_rm_level(path, list, NULL, 0U, false) && all;
            all = (kdrv_storage_rmdir(path) == KODE_OK) && all;
        }
        else
        {
            all = false;
        }
    }
    if ( !all || (kdrv_storage_rmdir(folder) != KODE_OK) )
    {
        KLOG_W(TAG, "'%s' did not empty", folder);
        return KODE_IO_ERROR;
    }
    return KODE_OK;
}

/* ---- Removing one files folder, one pass a step ----------------------------
 * A files folder holds what a package carried, up to 64 files in subfolders
 * one level deep, and whatever the app wrote: removed whole in one step it
 * could hold this AO for seconds. Every job that removes one (a failed put,
 * a delete of an app's folders, a wipe, a clear) keeps an AppFilesRm and runs
 * appfiles_rm_pass() once a tick of its pacer, until the folder is gone or
 * the removal ends with something left.
 */

_Static_assert(KODE_APPFILES_RM_PASSES_MAX >= ((2U * KFW_FL_FILES_MAX) + 1U),
               "a folder of a package's files, each in its own subfolder, is "
               "removed within the passes");
_Static_assert(KODE_APPFILES_RM_PASSES_MAX <= UINT16_MAX,
               "AppFilesRm counts its passes in 16 bits");

/**
 * @brief Begin the removal of @p name's files folder on @p m, when there is
 *        one.
 *
 * @param r    The removal; set only when this returns true.
 * @param m    The medium.
 * @param name The folder's name: a project.
 * @return true when the folder is there and the first pass may run.
 */
static bool appfiles_rm_start(AppFilesRm * const r, AppDataMedium m,
                              const char *name)
{
    char        folder[APPDATA_FOLDER_MAX];
    kdrv_stat_t st;
    bool const  there = app_folder_path(folder, sizeof(folder), m,
                                        APP_TREE_FILES, name)
        && (kdrv_storage_stat(folder, &st) == KODE_OK) && st.exists && st.is_dir;

    if ( there )
    {
        r->medium = m;
        (void)snprintf(r->name, sizeof(r->name), "%s", name);
        r->sub[0] = '\0';
        r->passes = 0U;
        l_appdata_list.said = false;   /* the passes share the list, one removal at a time */
    }
    return there;
}

/**
 * @brief One pass of the removal of a files folder.
 *
 * A pass is one appdata_rm_files(): one walk of a directory and at most
 * APPDATA_RM_MAX entries removed, and the directory itself when that emptied
 * it. The folder's top level is walked until it names a subfolder, which is
 * then emptied and removed, until the top level is empty and the folder goes.
 * Each pass that does not end the removal removes an entry or names the
 * subfolder the next one empties, so it ends: when a pass removes nothing,
 * when a subfolder holds a folder of its own, or after
 * KODE_APPFILES_RM_PASSES_MAX passes. Then the log names the directory that
 * stayed.
 *
 * @param r The removal, begun by appfiles_rm_start().
 * @return What the pass left.
 */
static AppFilesRmEnd appfiles_rm_pass(AppFilesRm * const r)
{
    AppDataRmList * const list = &l_appdata_list;
    char                  folder[APPDATA_FOLDER_MAX];
    char                  path[APPDATA_PATH_MAX];
    const char           *stuck = folder;
    bool                  more  = false;
    AppFilesRmEnd         end   = APPFILES_RM_LEFT;

    if ( !app_folder_path(folder, sizeof(folder), r->medium, APP_TREE_FILES,
                          r->name) )
    {
        KLOG_W(TAG, "'%s' cannot be a files folder; it stays", r->name);
        return APPFILES_RM_LEFT;
    }
    ++r->passes;
    if ( '\0' != r->sub[0] )
    {
        stuck = path;
        if ( snprintf(path, sizeof(path), "%s/%s", folder, r->sub)
             < (int)sizeof(path) )
        {
            if ( appdata_rm_files(path, list, NULL, 0U, false) )
            {
                /* Emptied: the subfolder goes, and the top level is next. */
                more = (kdrv_storage_rmdir(path) == KODE_OK);
                if ( more )
                {
                    r->sub[0] = '\0';
                }
            }
            else
            {
                more = (0U < list->gone);
            }
        }
    }
    else
    {
        bool const all = appdata_rm_files(folder, list, r->sub,
                                          sizeof(r->sub), false);

        if ( '\0' != r->sub[0] )
        {
            more = true;   /* the subfolder it named, next */
        }
        else if ( all && (kdrv_storage_rmdir(folder) == KODE_OK) )
        {
            end = APPFILES_RM_GONE;
        }
        else
        {
            more = (0U < list->gone);
        }
    }
    if ( more && (KODE_APPFILES_RM_PASSES_MAX > r->passes) )
    {
        end = APPFILES_RM_MORE;
    }
    else if ( more )
    {
        KLOG_W(TAG, "'%s' did not empty in %u passes; what is left in it stays",
               folder, (unsigned)KODE_APPFILES_RM_PASSES_MAX);
    }
    else if ( APPFILES_RM_LEFT == end )
    {
        KLOG_W(TAG, "'%s' did not empty: a folder in it, or a file that would "
                    "not go, stays", stuck);
    }
    else
    {
        /* Gone. */
    }
    return end;
}

static void warn_if_card(const char *verb, const char *path);
static void warn_if_unproven_card(const char *verb, const char *path);
static const char *appdata_medium_name(AppDataMedium medium);
static bool card_write_failed(Storage * const me);
static void card_remount_owed(Storage * const me);
static void card_remount(Storage * const me);

/**
 * @brief Delete @p project's data folder, from the medium that holds it, and
 *        say so.
 *
 * The internal partition first: a folder there is the one the reader shows,
 * so it is the one removed, and a card folder of the same name is left where
 * it is and said so. A folder only on the card is removed from the card.
 *
 * @param me      The AO, for busy().
 * @param project The app's project name.
 * @return What AppDataRmRspEvt.status carries; see its own documentation.
 */
static kode_status_t appdata_rm(const Storage * const me, const char *project)
{
    char        folder[APPDATA_FOLDER_MAX];
    char        card[APPDATA_FOLDER_MAX];
    kdrv_stat_t st;
    bool const  on_card = kdrv_storage_mounted(KDRV_MEDIUM_SD)
        && appdata_folder_path(card, sizeof(card), APPDATA_MEDIUM_SD, project)
        && (kdrv_storage_stat(card, &st) == KODE_OK) && st.exists && st.is_dir;

    if ( busy(me) )
    {
        KLOG_W(TAG, "a transfer is already in flight; the folder of '%s' "
                    "stays", project);
        return KODE_DENIED;
    }
    /* A name that cannot be a folder is refused before anything is mounted:
     * the mount below formats a partition that will not mount. */
    if ( !appdata_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                             project) )
    {
        return KODE_ERROR;
    }
    /* Nothing may have mounted the internal FAT yet (no launcher scan has
     * run): mount it here; a volume that will not mount is formatted first,
     * as the boot scan does, and refused only when that fails too. */
    if ( kdrv_storage_mount(KDRV_MEDIUM_FS) == NULL )
    {
        return KODE_ERROR;
    }

    kode_status_t rc = appdata_rm_tree(folder);
    if ( (KODE_ERROR == rc) && on_card )
    {
        /* Nothing inside: the folder is the card's. */
        warn_if_unproven_card("appdata_rm", card);
        rc = appdata_rm_tree(card);
        if ( KODE_OK == rc )
        {
            KLOG_N(TAG, "the data folder of '%s' is gone from the card",
                   project);
        }
        return rc;
    }
    if ( KODE_OK == rc )
    {
        KLOG_N(TAG, "the data folder of '%s' is gone", project);
    }
    if ( on_card )
    {
        /* Said whatever became of the internal one: an operator who copied a
         * folder onto a card and then deletes "it" has to be told which one
         * this verb reached. */
        KLOG_N(TAG, "card folder for '%s' left alone", project);
    }
    return rc;
}

/* ---- Taking every file of one app ------------------------------------------
 * An erase's share of this AO: the images at a medium's root whose descriptor
 * names the project, whatever the files are called, and the app's data folder,
 * on the internal partition and on the card. The request's step walks each
 * root once and keeps the names, since FAT makes no promise about readdir()
 * across an unlink; each file then has a step of its own, paced as a copy's
 * chunks are; the last step takes the folders and answers.
 *
 * A clear (`others`, the factory reset's) turns the match round: every image
 * of a P4 app whose project is not the one kept, the running system's or the
 * coprocessor's, and every data folder under each medium's tree but the kept
 * one's, orphans included. The trees are walked with the roots and each folder
 * has a step of its own after the images; the answer comes after the last
 * folder. A root or a tree that held more than its walk keeps is walked again
 * once the names are spent, while the pass took something, up to
 * WIPE_WALKS_MAX walks; what is still unseen then is said as `cut`.
 */

/** @brief One root's walk: where the names go and how many it has kept. */
typedef struct {
    Storage *me;     /**< The AO: its scratch takes the names.               */
    uint16_t kept;   /**< Names kept from this medium.                       */
    bool     cut;    /**< The medium holds more images than a walk keeps.    */
} WipeWalk;

/** @brief kdrv_storage_entry_cb: keep the name of an image an app may own. */
static bool wipe_collect(const char *name, uint32_t size, void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the walk wipe_walk() handed the listing */
    WipeWalk * const w  = (WipeWalk *)ctx;
    Storage * const  me = w->me;
    (void)size;

    /* The OS image and the coprocessor's are left out by name, before any
     * descriptor is read: what they say they are never puts them in reach. */
    if ( !is_app_image(name) || name_is(name, WIPE_OS_IMAGE)
        || name_is(name, WIPE_C5_IMAGE) )
    {
        return true;
    }
    if ( strlen(name) >= (size_t)KODE_APP_FILE_MAX )
    {
        /* No path here holds it, so it is never looked at: said so. */
        KLOG_W(TAG, "'%.*s...' has a name too long to look at; it stays",
               WIPE_NAME_SHOWN, name);
        w->cut = true;
        return true;
    }
    if ( WIPE_FILES_MAX <= w->kept )
    {
        w->cut = true;
        return false;
    }
    (void)snprintf(me->x->names[me->x_count], sizeof(me->x->names[0]), "%s",
                   name);
    ++me->x_count;
    ++w->kept;
    return true;
}

/**
 * @brief Keep the names of the images at one medium's root.
 *
 * @param me     The AO, with its scratch taken.
 * @param medium Which medium.
 * @param m      What the wipe says of it: present once its root read; cut when
 *               its root would not read, held more images than a walk keeps
 *               or held one whose name is too long to look at.
 */
static void wipe_walk(Storage * const me, kdrv_medium_t medium,
                      AppWipeMedium * const m)
{
    WipeWalk            walk = { .me = me, .kept = 0U, .cut = false };
    kode_status_t const rc   = kdrv_storage_list(medium, &wipe_collect, &walk);

    if ( KODE_DENIED == rc )
    {
        return;                       /* not there: no medium to look at */
    }
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "a root would not read; its images and data folders are "
                    "not looked at");
        m->present = false;
        m->cut     = true;
        return;
    }
    m->present = true;
    m->cut     = walk.cut;
}

/**
 * @brief Walk again the roots a clear's last walk cut short, once their names
 *        are spent, while that walk's pass took something.
 *
 * What stayed is listed again, so a cut root's `left` starts over: the walk
 * counts what it finds. A root that was not cut is not walked.
 *
 * @param me The AO, with a clear's names spent.
 * @return true when a walk was made and there are names to look at.
 */
static bool wipe_rewalk(Storage * const me)
{
    WipeScratch * const x = me->x;

    if ( !x->others || (0U == x->gone) || (WIPE_WALKS_MAX <= x->walks)
        || (!me->x_fs.cut && !me->x_sd.cut) )
    {
        return false;
    }
    ++x->walks;
    x->gone     = 0U;
    me->x_count = 0U;
    me->x_next  = 0U;
    if ( me->x_fs.cut )
    {
        me->x_fs.left = 0U;
        wipe_walk(me, KDRV_MEDIUM_FS, &me->x_fs);
    }
    me->x_fs_count = me->x_count;
    if ( me->x_sd.cut )
    {
        me->x_sd.left = 0U;
        wipe_walk(me, KDRV_MEDIUM_SD, &me->x_sd);
    }
    KLOG_I(TAG, "the roots walked again (%u of %u): %u image(s) to look at",
           (unsigned)x->walks, (unsigned)WIPE_WALKS_MAX, (unsigned)me->x_count);
    return 0U != me->x_count;
}

/** @brief One tree's walk for a clear: the medium and the folders kept. */
typedef struct {
    Storage       *me;      /**< The AO: its scratch takes the names.        */
    AppWipeMedium *m;       /**< What the clear says of the medium.          */
    bool          *cut;     /**< Set when the tree holds more than a walk keeps. */
    uint8_t        t;       /**< The tree's WIPE_TREE_* index.               */
    uint16_t       kept;    /**< Folders kept from this tree.                */
} ClearWalk;

/** @brief kdrv_path_entry_cb: keep the name of a data or files folder that goes. */
static bool clear_collect(const char *name, bool is_dir, uint32_t size,
                          void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the walk clear_walk_tree() handed the listing */
    ClearWalk * const   w = (ClearWalk *)ctx;
    WipeScratch * const x = w->me->x;
    (void)size;

    /* FAT keeps no case: a folder the kept app's name in other letters is its
     * own, as a delete of it by path would find. */
    if ( !is_dir || name_is(name, w->me->x_project)
        || (strcmp(name, ".") == 0) || (strcmp(name, "..") == 0) )
    {
        return true;
    }
    if ( strlen(name) >= sizeof(x->dirs[0]) )
    {
        /* No app's folder has such a name, and no path here can hold it. */
        KLOG_W(TAG, "the folder '%s' is not an app's; it stays", name);
        w->m->folder = (uint8_t)APP_WIPE_FOLDER_LEFT;
        return true;
    }
    if ( WIPE_DIRS_MAX <= w->kept )
    {
        *w->cut            = true;
        x->tree_cut[w->t]  = true;
        return false;
    }
    (void)snprintf(x->dirs[x->dirs_count], sizeof(x->dirs[0]), "%s", name);
    ++x->dirs_count;
    ++w->kept;
    return true;
}

/**
 * @brief Keep the names of the folders under one of a medium's two trees.
 *
 * An absent tree has no folders. A tree that is there and would not read, one
 * the volume will not say anything of, and one an earlier walk listed are said
 * as a folder left and as cut: what they hold was never looked at. A files
 * tree is not walked again once the clear's passes of files folders are
 * spent (clear_files_step()).
 *
 * @param me     The AO, with a clear's scratch taken.
 * @param medium Whose tree.
 * @param which  The data tree or the files tree.
 * @param t      The tree's WIPE_TREE_* index.
 * @param m      What the clear says of the medium.
 * @param cut    Set when the tree holds more folders than a walk keeps; left
 *               as it is otherwise, so the medium's two trees share it.
 */
static void clear_walk_tree(Storage * const me, AppDataMedium medium,
                            AppTree which, uint8_t t, AppWipeMedium * const m,
                            bool * const cut)
{
    char        tree[APPDATA_FOLDER_MAX];
    kdrv_stat_t st;
    ClearWalk   walk = { .me = me, .m = m, .cut = cut, .t = t, .kept = 0U };

    if ( snprintf(tree, sizeof(tree), "%s%s", APPDATA_ROOT[medium],
                  APP_TREE_DIR[which]) >= (int)sizeof(tree) )
    {
        return;
    }
    if ( (APP_TREE_FILES == which) && (0U != me->x->files_cut) )
    {
        /* The passes of files folders are spent: what the tree holds stays,
         * counted where the walk before met it. Folders that walk could not
         * keep were never looked at. */
        if ( me->x->tree_cut[t] )
        {
            *cut = true;
        }
        return;
    }
    me->x->tree_cut[t] = false;
    if ( kdrv_storage_list_path(tree, &clear_collect, &walk) == KODE_OK )
    {
        me->x->listed[t] = true;
        return;
    }
    /* A walk before this one listed it: it was there, the medium stopped
     * answering, whatever a look at the path says now. */
    (void)memset(&st, 0, sizeof(st));
    if ( me->x->listed[t] || (kdrv_storage_stat(tree, &st) != KODE_OK)
        || st.exists )
    {
        KLOG_W(TAG, "'%s' would not read; the folders in it stay", tree);
        m->folder = (uint8_t)APP_WIPE_FOLDER_LEFT;
        *cut      = true;
    }
}

/**
 * @brief Walk the four trees afresh: the folders a clear takes, the
 *        partition's data and files trees first, then the card's.
 * @param me The AO, with a clear's scratch taken.
 */
static void clear_walk_trees(Storage * const me)
{
    WipeScratch * const x = me->x;

    ++x->dir_walks;
    x->dirs_count  = 0U;
    x->dirs_next   = 0U;
    x->dirs_gone   = 0U;
    x->files_on    = false;
    x->fs_dirs_cut = false;
    x->sd_dirs_cut = false;
    if ( me->x_fs.present )
    {
        clear_walk_tree(me, APPDATA_MEDIUM_FS, APP_TREE_DATA,
                        (uint8_t)WIPE_TREE_FS_DATA, &me->x_fs,
                        &x->fs_dirs_cut);
    }
    x->dirs_end[WIPE_TREE_FS_DATA] = x->dirs_count;
    if ( me->x_fs.present )
    {
        clear_walk_tree(me, APPDATA_MEDIUM_FS, APP_TREE_FILES,
                        (uint8_t)WIPE_TREE_FS_FILES, &me->x_fs,
                        &x->fs_dirs_cut);
    }
    x->dirs_end[WIPE_TREE_FS_FILES] = x->dirs_count;
    if ( me->x_sd.present )
    {
        clear_walk_tree(me, APPDATA_MEDIUM_SD, APP_TREE_DATA,
                        (uint8_t)WIPE_TREE_SD_DATA, &me->x_sd,
                        &x->sd_dirs_cut);
    }
    x->dirs_end[WIPE_TREE_SD_DATA] = x->dirs_count;
    if ( me->x_sd.present )
    {
        clear_walk_tree(me, APPDATA_MEDIUM_SD, APP_TREE_FILES,
                        (uint8_t)WIPE_TREE_SD_FILES, &me->x_sd,
                        &x->sd_dirs_cut);
    }
    x->dirs_end[WIPE_TREE_SD_FILES] = x->dirs_count;
}

/**
 * @brief Walk the trees again once their folders are spent, when a tree held
 *        more than the last walk kept and that walk's folders went in part.
 * @param me The AO, with a clear's folders spent.
 * @return true when a walk was made.
 */
static bool clear_rewalk(Storage * const me)
{
    WipeScratch * const x = me->x;

    if ( (0U == x->dirs_gone) || (WIPE_WALKS_MAX <= x->dir_walks)
        || (!x->fs_dirs_cut && !x->sd_dirs_cut) )
    {
        return false;
    }
    clear_walk_trees(me);
    KLOG_I(TAG, "the app trees walked again (%u of %u): %u folder(s) to take",
           (unsigned)x->dir_walks, (unsigned)WIPE_WALKS_MAX,
           (unsigned)x->dirs_count);
    return true;
}

/**
 * @brief Count a files folder a clear leaves because its shared passes ran
 *        out, and keep the first one's name for the log.
 * @param x    The clear's scratch.
 * @param name The folder's name.
 */
static void clear_files_cut(WipeScratch * const x, const char *name)
{
    if ( 0U == x->files_cut )
    {
        (void)snprintf(x->cut_first, sizeof(x->cut_first), "%s", name);
    }
    ++x->files_cut;
}

/**
 * @brief Take a step of the clear's files folder at dirs_next: begin its
 *        removal, or one more pass of it, and say it on its medium when it
 *        ends.
 *
 * dirs_next moves on only when the removal ends, so the steps that follow
 * come back here for the same folder. A folder's first pass is one step of
 * the walk that listed it; each pass after it takes one of the clear's
 * KODE_RESET_FILES_PASSES, shared by every folder. Once they are spent the
 * folder in hand stops where it is, and every files folder after it is not
 * begun: each is said as left and counted in files_cut. A folder the walk
 * listed and the removal does not find is said as left, as a data folder is.
 *
 * @param me The AO, with a files folder left to take.
 * @param md Its medium.
 * @param m  What the clear says of that medium.
 */
static void clear_files_step(Storage * const me, AppDataMedium md,
                             AppWipeMedium * const m)
{
    WipeScratch * const x    = me->x;
    const char * const  name = x->dirs[x->dirs_next];
    AppFilesRmEnd       end  = APPFILES_RM_LEFT;
    bool                cut  = false;

    if ( x->files_on && (0U == x->passes_left) )
    {
        cut = true;   /* the passes are spent: it stops where it is */
    }
    else if ( x->files_on )
    {
        --x->passes_left;
    }
    else if ( 0U != x->files_cut )
    {
        cut = true;   /* the passes ran out before it: never begun */
    }
    else
    {
        x->files_on = appfiles_rm_start(&me->fr, md, name);
        if ( !x->files_on )
        {
            KLOG_W(TAG, "the files folder '%s' was listed and is not found "
                        "now; said as left", name);
        }
    }
    if ( cut )
    {
        clear_files_cut(x, name);
    }
    else if ( x->files_on )
    {
        end = appfiles_rm_pass(&me->fr);
        if ( APPFILES_RM_MORE == end )
        {
            return;   /* its next pass, a step later */
        }
    }
    else
    {
        /* Not found: said above. */
    }
    x->files_on = false;
    ++x->dirs_next;
    if ( APPFILES_RM_GONE == end )
    {
        KLOG_N(TAG, "the files folder '%s' removed from the %s", name,
               appdata_medium_name(md));
        ++x->dirs_gone;
        if ( (uint8_t)APP_WIPE_FOLDER_LEFT != m->folder )
        {
            m->folder = (uint8_t)APP_WIPE_FOLDER_REMOVED;
        }
    }
    else
    {
        m->folder = (uint8_t)APP_WIPE_FOLDER_LEFT;
        if ( (!cut) && (APPDATA_MEDIUM_SD == md) )
        {
            (void)card_write_failed(me);   /* the card's remount is the next step */
        }
    }
}

/**
 * @brief Take the next folder of a clear, and say it on its medium: a data
 *        folder whole, a files folder one pass a step (clear_files_step()).
 *
 * A data folder the walk listed and the delete does not find was there a
 * moment ago, and nobody else writes while this AO walks: the medium stopped
 * answering, and the folder is said as left.
 *
 * @param me The AO, with a folder left to take.
 */
static void clear_folder_step(Storage * const me)
{
    WipeScratch * const   x  = me->x;
    AppDataMedium         md = APPDATA_MEDIUM_SD;
    AppWipeMedium        *m  = &me->x_sd;
    char                  folder[APPDATA_FOLDER_MAX];
    const char * const    name = x->dirs[x->dirs_next];
    kode_status_t         rc   = KODE_IO_ERROR;

    if ( x->dirs_next < x->dirs_end[WIPE_TREE_FS_FILES] )
    {
        md = APPDATA_MEDIUM_FS;
        m  = &me->x_fs;
    }
    if ( ((x->dirs_next >= x->dirs_end[WIPE_TREE_FS_DATA])
          && (x->dirs_next < x->dirs_end[WIPE_TREE_FS_FILES]))
        || (x->dirs_next >= x->dirs_end[WIPE_TREE_SD_DATA]) )
    {
        clear_files_step(me, md, m);
        return;
    }
    ++x->dirs_next;
    if ( appdata_folder_path(folder, sizeof(folder), md, name) )
    {
        rc = appdata_rm_tree(folder);
    }
    if ( KODE_OK == rc )
    {
        KLOG_N(TAG, "'%s' removed: a data folder", folder);
        ++x->dirs_gone;
        if ( (uint8_t)APP_WIPE_FOLDER_LEFT != m->folder )
        {
            m->folder = (uint8_t)APP_WIPE_FOLDER_REMOVED;
        }
    }
    else if ( KODE_ERROR == rc )
    {
        KLOG_W(TAG, "the data folder '%s' was listed and is not found now; "
                    "said as left", name);
        m->folder = (uint8_t)APP_WIPE_FOLDER_LEFT;
    }
    else
    {
        KLOG_W(TAG, "the data folder '%s' would not go", name);
        m->folder = (uint8_t)APP_WIPE_FOLDER_LEFT;
        if ( APPDATA_MEDIUM_SD == md )
        {
            (void)card_write_failed(me);   /* the card's remount is the next step */
        }
    }
}

/**
 * @brief Answer a wipe that did not run. Bounded, never asserts.
 * @param who     The asker.
 * @param project The project the wipe was for.
 * @param rc      Why it did not run.
 */
static void wipe_refuse(QActive *who, const char *project, kode_status_t rc)
{
    StorageAppWipeRspEvt *rsp = Q_NEW_X(StorageAppWipeRspEvt, 0U,
                                        STORAGE_APP_WIPE_RSP_SIG);

    if ( NULL == rsp )
    {
        KLOG_E(TAG, "out of events; the wipe of '%s' goes unanswered", project);
        return;
    }
    (void)memset(&rsp->fs, 0, sizeof(rsp->fs));
    (void)memset(&rsp->sd, 0, sizeof(rsp->sd));
    (void)snprintf(rsp->project, sizeof(rsp->project), "%s", project);
    rsp->status = (uint8_t)rc;
    rsp->more   = false;
    QACTIVE_POST(who, &rsp->super, AO_Storage);
}

/**
 * @brief Say why a wipe or a clear does not run, and whose files stay.
 * @param req The request.
 * @param why Why, a phrase.
 */
static void wipe_say_stay(AppDataReqEvt const * const req, const char *why)
{
    if ( req->others )
    {
        KLOG_W(TAG, "%s; every app's files stay", why);
    }
    else
    {
        KLOG_W(TAG, "%s; the files of '%s' stay", why, req->project);
    }
}

/**
 * @brief Start the wipe of one app's files, or a clear: keep the names, arm
 *        the first step.
 *
 * @param me  The AO.
 * @param req The request: the project, the asker and whether it is a clear.
 */
static void wipe_begin(Storage * const me, AppDataReqEvt const * const req)
{
    kdrv_slot_desc_t self;

    if ( NULL == req->who )
    {
        KLOG_W(TAG, "the wipe of '%s' names nobody to answer; refused",
               req->project);
        return;
    }
    if ( busy(me) )
    {
        wipe_say_stay(req, "a transfer is already in flight");
        wipe_refuse(req->who, req->project, KODE_DENIED);
        return;
    }
    /* cppcheck-suppress misra-c2012-11.5 ; a struct from a void * allocator */
    me->x = (WipeScratch *)khal_alloc_psram(STORAGE_PSRAM_ALIGN, sizeof(WipeScratch));
    if ( NULL == me->x )
    {
        wipe_say_stay(req, "no memory for the list of images");
        wipe_refuse(req->who, req->project, KODE_NO_RESOURCES);
        return;
    }
    (void)memset(&me->x_fs, 0, sizeof(me->x_fs));
    (void)memset(&me->x_sd, 0, sizeof(me->x_sd));
    (void)snprintf(me->x_project, sizeof(me->x_project), "%s", req->project);
    (void)memset(me->x, 0, sizeof(*me->x));
    me->x->others      = req->others;
    me->x->walks       = 1U;
    me->x->passes_left = (uint16_t)KODE_RESET_FILES_PASSES;
    me->x_who   = req->who;
    me->x_count = 0U;
    me->x_next  = 0U;
    me->x_again = false;

    if ( me->x->others )
    {
        /* The running system's own image is never an app's, whatever the
         * file is called. Unknown, no image can be told from it: the clear
         * takes none, and says so in `left`. */
        (void)memset(&self, 0, sizeof(self));
        if ( kdrv_running_desc(&self) == KODE_OK )
        {
            (void)snprintf(me->x->os, sizeof(me->x->os), "%s", self.project);
        }
        if ( '\0' == me->x->os[0] )
        {
            KLOG_W(TAG, "the running image names no project; no app image "
                        "is taken");
        }
    }

    /* Nothing may have mounted the internal FAT yet: mount it here, as
     * appdata_rm() does. */
    if ( kdrv_storage_mount(KDRV_MEDIUM_FS) != NULL )
    {
        wipe_walk(me, KDRV_MEDIUM_FS, &me->x_fs);
    }
    me->x_fs_count = me->x_count;
    wipe_walk(me, KDRV_MEDIUM_SD, &me->x_sd);
    if ( me->x->others )
    {
        clear_walk_trees(me);
    }

    QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/**
 * @brief Whether a clear takes an image whose descriptor is read: an image of
 *        a P4 app whose project is not the one kept, the running system's or
 *        the coprocessor's.
 *
 * @param me      The AO, with a clear under way and the image's front read.
 * @param project The project the image's descriptor names; never empty.
 * @param got     How many bytes of the front were read.
 * @return What the clear makes of it.
 */
static WipeMatch clear_match(const Storage * const me, const char *project,
                             size_t got)
{
    WipeScratch const * const x = me->x;
    uint16_t                  chip = 0U;

    /* Another chip's firmware is the user's file, not an app of this board. */
    if ( (kapp_image_chip(x->prefix, got, &chip) != KODE_OK)
        || ((uint16_t)KAPP_CHIP_ESP32P4 != chip) )
    {
        return WIPE_PASS;
    }
    if ( (strcmp(project, me->x_project) == 0)
        || (strcmp(project, KDRV_C5_PROJECT_NAME) == 0)
        || (strcmp(project, x->os) == 0) )
    {
        return WIPE_PASS;
    }
    if ( '\0' == x->os[0] )
    {
        return WIPE_UNREAD;
    }
    return WIPE_TAKE;
}

/**
 * @brief What the wipe makes of the image at @p path: whether its descriptor
 *        names the project being wiped, or for a clear, an app's project
 *        other than the one kept (clear_match()).
 *
 * Open, read the front and close within this step: the one reader is the
 * wipe's while it runs, and is never left held. A file too short to hold a
 * descriptor is no image; one that is long enough and will not open or read
 * is WIPE_UNREAD.
 *
 * @param me   The AO, with a wipe under way.
 * @param path Absolute, virtual: "/storage/..." or "/sdcard/...".
 * @return What the wipe makes of it.
 */
static WipeMatch wipe_is_of(Storage * const me, const char *path)
{
    WipeScratch * const x = me->x;
    char                project[KODE_APP_PROJECT_MAX];
    uint32_t            size = 0U;
    size_t              got  = 0U;
    kode_status_t       st;

    if ( kdrv_storage_open_path(path, &size) != KODE_OK )
    {
        return WIPE_UNREAD;
    }
    if ( (uint32_t)sizeof(x->prefix) > size )
    {
        (void)kdrv_storage_close();
        return WIPE_PASS;
    }
    st = kdrv_storage_read(x->prefix, sizeof(x->prefix), &got);
    (void)kdrv_storage_close();
    if ( (KODE_OK != st) || (sizeof(x->prefix) > got) )
    {
        return WIPE_UNREAD;
    }
    /* An image that names no project is nobody's, whatever was asked. */
    if ( (kapp_project_name(x->prefix, got, project, sizeof(project))
          != KODE_OK) || ('\0' == project[0]) )
    {
        return WIPE_PASS;
    }
    if ( x->others )
    {
        return clear_match(me, project, got);
    }
    if ( strcmp(project, me->x_project) == 0 )
    {
        return WIPE_TAKE;
    }
    return WIPE_PASS;
}

/**
 * @brief Take @p project's data folder off one medium.
 *
 * @param m       Which medium's tree.
 * @param project The app's project name.
 * @return What became of it.
 */
static AppWipeFolder wipe_folder(AppDataMedium m, const char *project)
{
    char          folder[APPDATA_FOLDER_MAX];
    AppWipeFolder end = APP_WIPE_FOLDER_NONE;

    /* A name FAT cannot hold has no folder to take. */
    if ( appdata_folder_path(folder, sizeof(folder), m, project) )
    {
        kode_status_t const rc = appdata_rm_tree(folder);

        if ( KODE_OK == rc )
        {
            end = APP_WIPE_FOLDER_REMOVED;
        }
        else if ( KODE_ERROR != rc )
        {
            end = APP_WIPE_FOLDER_LEFT;
        }
        else
        {
            /* There was none. */
        }
    }
    return end;
}

/**
 * @brief After a delete failed: on the card, tell the driver, and say whether
 *        what would not go is tried once more after the remount that follows.
 *
 * The first delete that fails on a card mounted on four lines takes it to one
 * (kdrv_sd_write_failed()), where the counterfeit cards shipped with some
 * units write, so it is tried once more there. A try that was that one more
 * is not repeated, and nor is one on the internal partition.
 *
 * @param me      The AO.
 * @param on_card Whether the delete was on the card.
 * @param again   Whether the delete was already the one more try.
 * @return true when it is tried once more: x_again is set and the remount is
 *         owed.
 */
static bool wipe_card_again(Storage * const me, bool on_card, bool again)
{
    bool owed = false;

    if ( on_card )
    {
        owed = card_write_failed(me);
    }
    me->x_again = owed && (!again);
    return me->x_again;
}

/**
 * @brief Take the wiped app's data folders, the card's once more after its
 *        remount when it would not go there.
 *
 * @param me The AO, with every kept name looked at.
 * @return true when the card's folder waits for the remount: the wipe goes on
 *         a step later and comes back here for that folder alone.
 */
static bool wipe_folders(Storage * const me)
{
    bool const again = me->x_again;
    bool       waits = false;

    me->x_again = false;
    if ( me->x_fs.present && (!again) )
    {
        me->x_fs.folder = (uint8_t)wipe_folder(APPDATA_MEDIUM_FS,
                                               me->x_project);
    }
    if ( me->x_sd.present )
    {
        me->x_sd.folder = (uint8_t)wipe_folder(APPDATA_MEDIUM_SD,
                                               me->x_project);
        if ( (uint8_t)APP_WIPE_FOLDER_LEFT == me->x_sd.folder )
        {
            waits = wipe_card_again(me, true, again);
        }
    }
    return waits;
}

/**
 * @brief Begin the removal of the wiped app's next files folder: the internal
 *        partition's, then the card's, each when its medium is present and
 *        the folder is there.
 * @param me The AO, with the wipe's data folders taken.
 * @return true when a removal is under way.
 */
static bool wipe_files_start(Storage * const me)
{
    WipeScratch * const x = me->x;

    if ( APPDATA_MEDIUM_FS == x->files_next )
    {
        x->files_next = APPDATA_MEDIUM_SD;
        x->files_on   = me->x_fs.present
            && appfiles_rm_start(&me->fr, APPDATA_MEDIUM_FS, me->x_project);
    }
    if ( (!x->files_on) && (APPDATA_MEDIUM_SD == x->files_next) )
    {
        x->files_next = APPDATA_MEDIUM_NONE;
        x->files_on   = me->x_sd.present
            && appfiles_rm_start(&me->fr, APPDATA_MEDIUM_SD, me->x_project);
    }
    return x->files_on;
}

/**
 * @brief One step of the wiped app's files folders: one pass of the one in
 *        hand, said in its medium's `folder` when it ends.
 *
 * The folder's medium says LEFT when either of the app's folders stayed, and
 * REMOVED when one went and none stayed. One left on the card tells the
 * driver, as a data folder there does, and the card is mounted again when the
 * wipe ends.
 *
 * @param me The AO, with the wipe's data folders taken.
 * @return true when a step was taken and the wipe goes on a step later;
 *         false when both media are done.
 */
static bool wipe_files_step(Storage * const me)
{
    AppFilesRmEnd  end;
    AppWipeMedium *m = &me->x_sd;

    if ( (!me->x->files_on) && (!wipe_files_start(me)) )
    {
        return false;
    }
    end = appfiles_rm_pass(&me->fr);
    if ( APPFILES_RM_MORE == end )
    {
        return true;
    }
    me->x->files_on = false;
    if ( APPDATA_MEDIUM_FS == me->fr.medium )
    {
        m = &me->x_fs;
    }
    if ( APPFILES_RM_GONE == end )
    {
        KLOG_N(TAG, "the files folder of '%s' is gone from the %s",
               me->x_project, appdata_medium_name(me->fr.medium));
        if ( (uint8_t)APP_WIPE_FOLDER_LEFT != m->folder )
        {
            m->folder = (uint8_t)APP_WIPE_FOLDER_REMOVED;
        }
    }
    else
    {
        m->folder = (uint8_t)APP_WIPE_FOLDER_LEFT;
        if ( &me->x_sd == m )
        {
            (void)card_write_failed(me);
        }
    }
    return true;
}

/**
 * @brief End the wipe: the folders, the answer, and the scratch given back.
 *
 * A wipe of one app takes its data folders here, then its files folders one
 * pass a step; each step that leaves work comes back here a tick later, and
 * the answer goes when both trees are done.
 *
 * @param me The AO, with every kept name looked at.
 */
static void wipe_finish(Storage * const me)
{
    StorageAppWipeRspEvt *rsp = NULL;

    if ( !me->x->others )
    {
        if ( (!me->x->data_done) && wipe_folders(me) )
        {
            QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
            return;   /* the card's folder once more, after its remount */
        }
        if ( !me->x->data_done )
        {
            me->x->data_done  = true;
            me->x->files_next = APPDATA_MEDIUM_FS;
        }
        if ( wipe_files_step(me) )
        {
            QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
            return;   /* the files folders, a pass a step */
        }
    }
    rsp = Q_NEW_X(StorageAppWipeRspEvt, 0U, STORAGE_APP_WIPE_RSP_SIG);
    if ( me->x->others )
    {
        /* The folders went a step each; the kept one's is never touched. */
        if ( me->x->fs_dirs_cut )
        {
            me->x_fs.cut = true;
        }
        if ( me->x->sd_dirs_cut )
        {
            me->x_sd.cut = true;
        }
        KLOG_N(TAG, "every app's files but '%s': %u image(s) gone and %u left "
                    "on the partition, %u gone and %u left on the card",
               me->x_project, (unsigned)me->x_fs.files,
               (unsigned)me->x_fs.left, (unsigned)me->x_sd.files,
               (unsigned)me->x_sd.left);
        KLOG_N(TAG, "kept by rule: the kept app's files, kodeOS's and the C5's "
                    "images, other chips' firmware, images that name no project, "
                    "and every file that is neither a .bin at a root nor in a "
                    "data folder (.bin.tmp, .bin.bak and .kfw among them)");
    }
    else
    {
        KLOG_N(TAG, "the files of '%s': %u gone and %u left on the partition, "
                    "%u gone and %u left on the card", me->x_project,
               (unsigned)me->x_fs.files, (unsigned)me->x_fs.left,
               (unsigned)me->x_sd.files, (unsigned)me->x_sd.left);
    }
    if ( 0U != me->x->files_cut )
    {
        KLOG_W(TAG, "the clear's %u passes of files folders ran out: %u files "
                    "folder(s) stay, the first '%s'",
               (unsigned)KODE_RESET_FILES_PASSES,
               (unsigned)me->x->files_cut, me->x->cut_first);
    }
    if ( me->x_fs.cut )
    {
        KLOG_W(TAG, "some of the partition was not looked at: a root or a "
                    "tree would not read, or held more than the walks keep");
    }
    if ( me->x_sd.cut )
    {
        KLOG_W(TAG, "some of the card was not looked at: a root or a tree "
                    "would not read, or held more than the walks keep");
    }

    if ( NULL == rsp )
    {
        KLOG_E(TAG, "out of events; the wipe of '%s' goes unanswered",
               me->x_project);
    }
    else
    {
        (void)snprintf(rsp->project, sizeof(rsp->project), "%s", me->x_project);
        rsp->status = (uint8_t)KODE_OK;
        rsp->more   = (0U != me->x->files_cut);
        rsp->fs     = me->x_fs;
        rsp->sd     = me->x_sd;
        QACTIVE_POST(me->x_who, &rsp->super, &me->super);
    }
    khal_free(me->x);
    me->x     = NULL;
    me->x_who = NULL;
    card_remount_owed(me);   /* one a folder's last try left owed */
}

/**
 * @brief The step after the last kept image: walk again, take a folder, or
 *        finish.
 * @param me The AO, with its names spent.
 */
static void wipe_after_names(Storage * const me)
{
    WipeScratch const * const x = me->x;

    if ( wipe_rewalk(me) )
    {
        QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    if ( x->others && (x->dirs_next >= x->dirs_count) )
    {
        (void)clear_rewalk(me);
    }
    if ( x->others && (x->dirs_next < x->dirs_count) )
    {
        clear_folder_step(me);
        QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    wipe_finish(me);
}

/**
 * @brief Look at one kept image and delete it when the wipe takes it, then
 *        arm the next step or finish.
 * @param me The AO.
 */
static void wipe_step(Storage * const me)
{
    char           path[WIPE_PATH_MAX];
    const char    *root = KODE_CARD_APP_PREFIX;
    AppWipeMedium *m    = &me->x_sd;
    WipeMatch      match;
    bool           again;

    if ( NULL == me->x_who )
    {
        return;                       /* nothing being wiped; a stale tick */
    }
    if ( me->sdj.busy )
    {
        /* A call to the card is out on the worker: the volume is its own
         * until it returns. */
        QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    if ( me->remount_owed )
    {
        /* A delete failed on the card: it goes down and up again before the
         * next file, nothing being open on it between two steps. */
        card_remount(me);
        QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    if ( me->x_next >= me->x_count )
    {
        wipe_after_names(me);
        return;
    }
    if ( me->x_next < me->x_fs_count )
    {
        root = WIPE_FS_ROOT;
        m    = &me->x_fs;
    }
    (void)snprintf(path, sizeof(path), "%s%s", root, me->x->names[me->x_next]);
    ++me->x_next;
    again       = me->x_again;
    me->x_again = false;

    match = wipe_is_of(me, path);
    if ( WIPE_TAKE == match )
    {
        if ( kdrv_storage_unlink(path) == KODE_OK )
        {
            if ( me->x->others )
            {
                KLOG_N(TAG, "'%s' removed: an app's image", path);
            }
            else
            {
                KLOG_N(TAG, "'%s' removed: an image of '%s'", path,
                       me->x_project);
            }
            ++m->files;
            ++me->x->gone;
        }
        else if ( wipe_card_again(me, (&me->x_sd == m), again) )
        {
            KLOG_N(TAG, "'%s' did not go; it is tried once more once the card "
                        "is mounted again", path);
            --me->x_next;
        }
        else
        {
            KLOG_W(TAG, "'%s' would not go", path);
            ++m->left;
        }
    }
    else if ( (WIPE_UNREAD == match) && me->x->others )
    {
        /* A clear cannot say a medium is clean of apps past a file it could
         * not read. */
        KLOG_W(TAG, "'%s' would not read; it stays, said as left", path);
        ++m->left;
    }
    else
    {
        /* Not the wipe's. */
    }
    QTimeEvt_armX(&me->x_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/* ---- Writing one app's data folder -----------------------------------------
 * The install of a container that carries metadata. Two steps of this AO, one
 * file each, with a self-post between so 13 KB of FAT never holds the AO in
 * one go; the request's fields and bytes are kept in g_* for the second step,
 * and appdata_put_finish() frees g_buf. Each file is written under a temporary
 * name beside the old one, and the second step, with both down, puts them in
 * the old files' place: a folder is replaced whole or not at all. The folder
 * is on the internal partition or on the card, as appdata_plan() decides.
 */

/**
 * @brief A data folder's medium, in the words the log says it in.
 * @param medium APPDATA_MEDIUM_FS or APPDATA_MEDIUM_SD.
 * @return "card" for the card, "internal volume" for anything else.
 */
static const char *appdata_medium_name(AppDataMedium medium)
{
    const char *name = "internal volume";

    if ( APPDATA_MEDIUM_SD == medium )
    {
        name = "card";
    }
    return name;
}

/**
 * @brief Say how a put ended: the one line about its folder, at NOTICE.
 *
 * Every put ends in exactly one of its two places, a refusal in
 * appdata_put_begin() or the end in appdata_put_finish(), and each says it here.
 *
 * @param project The project the put was for.
 * @param rc      How it ended.
 * @param icon    The folder has an icon: read only when @p rc is KODE_OK.
 * @param medium  Where the folder was written: the card is said, the internal
 *                partition is the default and is not.
 * @param why     Read only when @p rc is not KODE_OK: why it was not written.
 * @param aside   Read only when @p rc is KODE_OK: why the folder is not on the
 *                other medium, or empty when it is where it goes first.
 */
static void appdata_put_say(const char *project, kode_status_t rc, bool icon,
                            AppDataMedium medium, const char *why,
                            const char *aside)
{
    const char *what  = "json, no icon";
    const char *where = "";
    const char *other = "";

    if ( KODE_OK != rc )
    {
        KLOG_N(TAG, "the data folder of '%s' was not written: %s", project, why);
        return;
    }
    if ( icon )
    {
        what = "json, icon";
    }
    if ( APPDATA_MEDIUM_SD == medium )
    {
        where = " on the card";
    }
    if ( '\0' != aside[0] )
    {
        other = ", not on the card: ";
        if ( APPDATA_MEDIUM_SD == medium )
        {
            other = ", not inside: ";
        }
    }
    KLOG_N(TAG, "the data folder of '%s' is in place%s (%s)%s%s", project,
           where, what, other, aside);
}

/**
 * @brief Answer a put to its asker. Bounded, never asserts.
 * @param who     The asker.
 * @param project The project the put was for.
 * @param rc      The outcome.
 * @param no_turn The put got no turn within KODE_STORAGE_TURN_MS: the answer
 *                is KODE_DENIED and the same put may be asked again.
 */
static void appdata_put_answer(QActive *who, const char *project,
                               kode_status_t rc, bool no_turn)
{
    AppDataPutRspEvt *rsp = Q_NEW_X(AppDataPutRspEvt, 0U, APPDATA_PUT_RSP_SIG);
    if ( NULL == rsp )
    {
        KLOG_E(TAG, "out of events; the put of '%s' goes unanswered", project);
        return;
    }
    (void)snprintf(rsp->project, sizeof(rsp->project), "%s", project);
    rsp->rc   = rc;
    rsp->busy = no_turn;
    QACTIVE_POST(who, &rsp->super, NULL);
}

/**
 * @brief Give back the buffer a put was handed, and forget it.
 * @param me The AO.
 */
static void appdata_put_free(Storage * const me)
{
    if ( NULL != me->g_buf )
    {
        khal_free(me->g_buf);
    }
    me->g_buf      = NULL;
    me->g_json_len = 0U;
    me->g_icon_len = 0U;
}

/**
 * @brief Write one file of a folder: create, write, close, all in this step.
 *
 * @param path Absolute virtual path, on either medium.
 * @param data The bytes.
 * @param len  How many.
 * @return KODE_OK, or what the medium said; the stub is discarded on failure.
 */
static kode_status_t appdata_put_file(const char *path, const uint8_t *data,
                                      uint16_t len)
{
    kode_status_t st = kdrv_storage_create_path(path, false);
    if ( KODE_OK != st )
    {
        return st;
    }
    st = kdrv_storage_write(data, (size_t)len);
    if ( KODE_OK != st )
    {
        kdrv_storage_discard();
        return st;
    }
    return kdrv_storage_close();
}

/** @brief Make one directory; one that already exists is as good as new. */
static kode_status_t appdata_put_mkdir(const char *path)
{
    kode_status_t const st = kdrv_storage_mkdir(path);
    if ( KODE_EXISTS == st )
    {
        return KODE_OK;
    }
    return st;
}

/**
 * @brief Make the two levels above an app's folder, on whichever medium it is
 *        on: `.kode` and `.kode/appsdata` or `.kode/appsfiles`. One that is
 *        there is as good as new.
 *
 * @param folder The folder's path, `<root>/.kode/<tree>/<project>`.
 * @return KODE_OK, or what the medium said.
 */
static kode_status_t appdata_put_make_tree(const char *folder)
{
    char          tree[APPDATA_FOLDER_MAX];
    char          top[APPDATA_FOLDER_MAX];
    char         *cut;
    kode_status_t rc = KODE_ERROR;

    (void)snprintf(tree, sizeof(tree), "%s", folder);
    cut = strrchr(tree, '/');
    if ( NULL != cut )
    {
        *cut = '\0';
        (void)snprintf(top, sizeof(top), "%s", tree);
        cut = strrchr(top, '/');
    }
    if ( NULL != cut )
    {
        *cut = '\0';
        rc = appdata_put_mkdir(top);
        if ( KODE_OK == rc )
        {
            rc = appdata_put_mkdir(tree);
        }
    }
    return rc;
}

/**
 * @brief The path of one file of a data folder, or of its temporary.
 *
 * @param out    Where it goes: APPDATA_PATH_MAX bytes.
 * @param folder The folder's path.
 * @param name   The file's name: APPDATA_JSON_NAME, APPDATA_JSON_TMP...
 * @return false when it would not fit.
 */
static bool appdata_file_path(char *out, const char *folder, const char *name)
{
    size_t const cap = APPDATA_PATH_MAX;
    int const    n   = snprintf(out, cap, "%s/%s", folder, name);

    return (0 <= n) && ((size_t)n < cap);
}

/**
 * @brief Remove the temporaries a put writes, wherever they are left.
 *
 * A put that fails, or never finishes because the board reset, leaves them;
 * a put removes them when it begins, and when it fails.
 *
 * @param folder The data folder's path.
 */
static void appdata_put_drop_tmps(const char *folder)
{
    static const char *const TMP[] = { APPDATA_JSON_TMP, APPDATA_ICON_TMP };
    char                     path[APPDATA_PATH_MAX];

    for ( uint8_t i = 0U; Q_DIM(TMP) > i; ++i )
    {
        if ( appdata_file_path(path, folder, TMP[i]) )
        {
            (void)kdrv_storage_unlink(path);   /* not there is as good as gone */
        }
    }
}

/**
 * @brief Put a finished temporary in place of the file it replaces.
 *
 * FAT never renames onto a name that is there, so the old file goes first.
 * That is the one moment the folder is neither the old pair nor the new:
 * without its app.json it reads as no data.
 *
 * @param folder The data folder's path.
 * @param name   The file's final name: APPDATA_JSON_NAME or APPDATA_ICON_NAME.
 * @return KODE_OK, or what the medium said.
 */
static kode_status_t appdata_put_swap(const char *folder, const char *name)
{
    char path[APPDATA_PATH_MAX];
    char tmp[APPDATA_PATH_MAX];

    if ( !appdata_file_path(path, folder, name)
        || (snprintf(tmp, sizeof(tmp), "%s" APPDATA_TMP_SUFFIX, path)
            >= (int)sizeof(tmp)) )
    {
        return KODE_ERROR;
    }
    (void)kdrv_storage_unlink(path);
    return kdrv_storage_rename(tmp, path);
}

/**
 * @brief Put the new pair in place of the old, once both files are written.
 *
 * The icon first and app.json last: a reset in between leaves the old
 * description beside the new icon, never a description of something else.
 * A put with no icon removes the old one.
 *
 * @param me     The AO, with its put under way.
 * @param folder The data folder's path.
 * @return KODE_OK, or what the medium said.
 */
static kode_status_t appdata_put_commit(const Storage * const me,
                                        const char *folder)
{
    kode_status_t rc = KODE_OK;
    char          path[APPDATA_PATH_MAX];

    if ( 0U != me->g_icon_len )
    {
        rc = appdata_put_swap(folder, APPDATA_ICON_NAME);
    }
    else if ( appdata_file_path(path, folder, APPDATA_ICON_NAME) )
    {
        (void)kdrv_storage_unlink(path);
    }
    else
    {
        rc = KODE_ERROR;
    }
    if ( KODE_OK == rc )
    {
        rc = appdata_put_swap(folder, APPDATA_JSON_NAME);
    }
    return rc;
}

/**
 * @brief Remove what else the folder held, once the new pair is in place.
 *
 * The folder is replaced whole: a file or a subfolder an older folder carried
 * goes with it. A sweep that leaves something is said and is no failure of
 * the put.
 *
 * @param folder The data folder's path.
 */
static void appdata_put_sweep(const char *folder)
{
    AppDataRmList * const list = &l_appdata_list;
    char                  sub[KAPP_DATA_ICON_MAX];
    char                  path[APPDATA_PATH_MAX];
    bool                  gone = appdata_rm_level(folder, list, sub,
                                                  sizeof(sub), true);

    if ( '\0' != sub[0] )
    {
        if ( appdata_file_path(path, folder, sub) )
        {
            gone = appdata_rm_level(path, list, NULL, 0U, false) && gone;
            gone = (kdrv_storage_rmdir(path) == KODE_OK) && gone;
        }
        else
        {
            gone = false;
        }
    }
    if ( !gone )
    {
        KLOG_W(TAG, "the old files of '%s' did not all go", folder);
    }
}

static bool appdata_put_inside(Storage * const me, kode_status_t *rc,
                               const char **why);
static kode_status_t appdata_put_start(Storage * const me);

/**
 * @brief Whether a file reads back as exactly @p len bytes equal to @p data.
 *
 * @param path  Absolute, virtual.
 * @param data  What was written.
 * @param len   How many bytes.
 * @param chunk A buffer of APPDATA_CHECK_CHUNK bytes.
 * @return true when the file is there, of that length, with those bytes.
 */
static bool appdata_reads_back(const char *path, const uint8_t *data,
                               uint32_t len, uint8_t *chunk)
{
    uint32_t size = 0U;
    bool     same = false;

    if ( kdrv_storage_open_path(path, &size) == KODE_OK )
    {
        uint32_t done = 0U;

        same = (size == len);
        while ( same && (done < len) )
        {
            size_t got = 0U;

            if ( (kdrv_storage_read(chunk, APPDATA_CHECK_CHUNK, &got) != KODE_OK)
                || (0U == got) || (got > (size_t)(len - done))
                || (memcmp(chunk, &data[done], got) != 0) )
            {
                same = false;
            }
            else
            {
                done += (uint32_t)got;
            }
        }
        if ( kdrv_storage_close() != KODE_OK )
        {
            same = false;
        }
    }
    return same;
}

/**
 * @brief Whether the folder just written on the card reads back as the put
 *        wrote it: app.json, and the icon when there is one.
 *
 * The check at mount proves a write reaches the card, not that the card keeps
 * it; this is read before the only other copy goes.
 *
 * @param me The AO, with the put's buffer still held.
 * @return true when every file reads back whole; false when one does not, or
 *         when there is no memory to read it with.
 */
static bool appdata_put_reads_back(const Storage * const me)
{
    char      folder[APPDATA_FOLDER_MAX];
    char      path[APPDATA_PATH_MAX];
    bool      whole = false;
    /* cppcheck-suppress misra-c2012-11.5 ; a byte buffer from a void * allocator */
    uint8_t * const chunk = (uint8_t *)khal_alloc_psram(STORAGE_PSRAM_ALIGN,
                                                         APPDATA_CHECK_CHUNK);

    if ( NULL == chunk )
    {
        KLOG_W(TAG, "no memory to read back the data folder of '%s' on the "
                    "card", me->g_project);
        return false;
    }
    if ( appdata_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_SD,
                             me->g_project)
        && appdata_file_path(path, folder, APPDATA_JSON_NAME) )
    {
        whole = appdata_reads_back(path, me->g_buf, me->g_json_len, chunk);
        if ( whole && (0U != me->g_icon_len) )
        {
            whole = appdata_file_path(path, folder, APPDATA_ICON_NAME)
                 && appdata_reads_back(path, &me->g_buf[me->g_json_len],
                                       me->g_icon_len, chunk);
        }
    }
    khal_free(chunk);
    return whole;
}

/**
 * @brief Take away the folder inside that a folder just written whole on the
 *        card replaces: the reader looks inside first and would show the old.
 *
 * Only once the card's folder reads back as the put wrote it
 * (appdata_put_reads_back()): when it does not, or cannot be read, the folder
 * inside stays. Its app.json goes first, so that whatever else stays is no
 * folder the reader shows. Nothing happens when there is no app.json inside.
 *
 * @param me The AO, with the put's buffer still held.
 */
static void appdata_put_unshadow(const Storage * const me)
{
    const char * const project = me->g_project;
    char        folder[APPDATA_FOLDER_MAX];
    char        path[APPDATA_PATH_MAX];
    kdrv_stat_t st;

    if ( kdrv_storage_mounted(KDRV_MEDIUM_FS)
        && appdata_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                               project)
        && appdata_file_path(path, folder, APPDATA_JSON_NAME)
        && (kdrv_storage_stat(path, &st) == KODE_OK) && st.exists )
    {
        if ( !appdata_put_reads_back(me) )
        {
            KLOG_W(TAG, "the data folder of '%s' on the card does not read back "
                        "as written; the one inside stays", project);
        }
        else if ( (kdrv_storage_unlink(path) == KODE_OK)
            && (appdata_rm_tree(folder) == KODE_OK) )
        {
            KLOG_N(TAG, "the old data folder of '%s' inside is gone", project);
        }
        else
        {
            KLOG_W(TAG, "the old data folder of '%s' inside did not all go",
                   project);
        }
    }
}

/**
 * @brief End a put: forget it, remove what a failure left, answer.
 *
 * The state goes first because g_who is part of busy(), and what a failure
 * removes is removed with the AO free.
 *
 * A failed put on the card tells the driver (card_write_failed()), so the
 * card is not chosen again while it is in, and it is mounted again once the
 * put is over (card_remount_owed()). A failed put leaves the folder that was
 * there as it was, less the temporaries; a folder the put made is taken away
 * again. A new folder the card would not write starts again inside
 * (appdata_put_inside()). A put on its second medium that failed there says
 * both, and is answered KODE_NO_RESOURCES when the internal partition had no
 * room for it, as with no card. A folder written whole on the card replaces
 * the one inside, which is taken away once the card's reads back as written
 * (appdata_put_unshadow()).
 *
 * @param me  The AO.
 * @param rc  How it ended.
 * @param why Why it failed, in words; read only when @p rc is not KODE_OK.
 */
static void appdata_put_finish(Storage * const me, kode_status_t rc,
                               const char *why)
{
    kode_status_t end    = rc;
    const char   *reason = why;

    if ( (KODE_OK != rc) && (APPDATA_MEDIUM_SD == me->g_medium) )
    {
        (void)card_write_failed(me);
    }
    if ( (KODE_OK != rc) && appdata_put_inside(me, &end, &reason) )
    {
        return;   /* the put goes on inside */
    }

    QActive * const     who    = me->g_who;
    bool const          fresh  = me->g_fresh;
    bool const          icon   = (0U != me->g_icon_len);
    bool const          spill  = me->g_spill;
    AppDataMedium const medium = me->g_medium;
    kode_status_t       answer = end;
    char                project[KDRV_SLOT_PROJECT_MAX];
    char                folder[APPDATA_FOLDER_MAX];
    char                told[APPDATA_WHY_MAX + 64U];

    (void)snprintf(project, sizeof(project), "%s", me->g_project);
    if ( (KODE_OK == end) && (APPDATA_MEDIUM_SD == medium) )
    {
        appdata_put_unshadow(me);
    }
    me->g_who      = NULL;
    appdata_put_free(me);
    if ( (KODE_OK != end)
        && appdata_folder_path(folder, sizeof(folder), medium, project) )
    {
        appdata_put_drop_tmps(folder);
        if ( fresh )
        {
            (void)appdata_rm_tree(folder);
        }
    }
    if ( (KODE_OK != end) && spill )
    {
        /* Neither medium would take the folder, and both are said. */
        (void)snprintf(told, sizeof(told), "%s; the %s would not take it "
                       "either", me->g_full, appdata_medium_name(medium));
        reason = told;
        if ( APPDATA_MEDIUM_SD == medium )
        {
            /* The card was the second because the internal partition had no
             * room: that is `full`, as it is without a card. */
            answer = KODE_NO_RESOURCES;
        }
    }
    appdata_put_say(project, answer, icon, medium, reason, me->g_full);
    if ( NULL != who )
    {
        appdata_put_answer(who, project, answer, false);
    }
    card_remount_owed(me);
}

/**
 * @brief The driver's name for a data folder's medium.
 * @param medium APPDATA_MEDIUM_FS or APPDATA_MEDIUM_SD.
 * @return KDRV_MEDIUM_SD for the card, KDRV_MEDIUM_FS for anything else.
 */
static kdrv_medium_t appdata_kdrv_medium(AppDataMedium medium)
{
    kdrv_medium_t km = KDRV_MEDIUM_FS;

    if ( APPDATA_MEDIUM_SD == medium )
    {
        km = KDRV_MEDIUM_SD;
    }
    return km;
}

/** @brief What a put weighs on a medium, and what is free for it. */
typedef struct {
    bool     there;  /**< The folder is there already: a replacement.          */
    uint32_t need;   /**< Bytes it takes: its files in whole clusters, and for a
                      *   new folder the folder's own cluster.                  */
    uint32_t keep;   /**< Bytes a new folder must leave free: the floor; 0 for a
                      *   replacement, and on the card.                         */
    uint64_t avail;  /**< Bytes free on the volume, 0 when it cannot say.       */
} AppDataRoom;

/** @brief Where a put goes. */
typedef struct {
    AppDataMedium medium;  /**< The medium the folder is written on.            */
    AppDataRoom   weight;  /**< What it weighs there, and what is free.         */
    bool          spill;   /**< A folder that had no room inside: the card.     */
    bool          held;    /**< A medium held the folder's app.json.            */
} AppDataPlan;

/** @brief What a put brings to one of an app's folders, and where it asks to
 *         go. */
typedef struct {
    AppTree       tree;  /**< Which of the app's two folders.                   */
    uint32_t      len;   /**< APP_TREE_DATA: app.json's bytes. APP_TREE_FILES:
                          *   the files' bytes together.                        */
    uint32_t      more;  /**< APP_TREE_DATA: the icon's bytes, 0 for none.
                          *   APP_TREE_FILES: how many files.                   */
    kfw_fl_dest_t dest;  /**< Where a new folder may go; KFW_FL_DEST_AUTO for
                          *   a data folder.                                    */
} AppLoad;

/**
 * @brief Round a size up to whole clusters: what a file of that size takes.
 *
 * @param len     The file's bytes; 0 takes nothing.
 * @param cluster The volume's allocation unit, not 0.
 * @return The bytes the file takes.
 */
static uint32_t appdata_clusters(uint32_t len, uint32_t cluster)
{
    return ((len + (cluster - 1U)) / cluster) * cluster;
}

/**
 * @brief A data folder's load: app.json and its icon.
 *
 * @param json_len Bytes of the app.json.
 * @param icon_len Bytes of the icon: 0 for none.
 * @return The load, asking for no medium.
 */
static AppLoad appdata_load(uint32_t json_len, uint32_t icon_len)
{
    AppLoad const load = { APP_TREE_DATA, json_len, icon_len,
                           KFW_FL_DEST_AUTO };

    return load;
}

/**
 * @brief The bytes a load takes on a volume, the folder's own first cluster
 *        and the folders above it left out.
 *
 * A data folder: app.json and the icon, each rounded up to the cluster. A
 * files folder, whose files are not each known here: the files' bytes and
 * (cluster - 1) for each file, down to a whole cluster, which is no less than
 * every file rounded up on its own; one cluster for each file, the most
 * subfolders there can be; and the clusters past its first that the folder's
 * own directory may grow to, APPFILES_DIR_BYTES rounded up.
 *
 * @param load    The load.
 * @param cluster The volume's allocation unit, not 0.
 * @return The bytes the load takes.
 */
static uint64_t app_load_need(const AppLoad *load, uint32_t cluster)
{
    uint64_t const c    = (uint64_t)cluster;
    uint64_t       need = 0U;

    if ( APP_TREE_FILES == load->tree )
    {
        uint64_t const n   = (uint64_t)load->more;
        uint32_t const dir = APPFILES_DIR_BYTES;

        need = (((uint64_t)load->len + (n * (c - 1U))) / c) * c;
        need += n * c;
        need += ((((uint64_t)dir + (c - 1U)) / c) * c) - c;
    }
    else
    {
        need = (uint64_t)appdata_clusters(load->len, cluster)
             + (uint64_t)appdata_clusters(load->more, cluster);
    }
    return need;
}

/**
 * @brief The clusters a new files folder makes above itself: one for each
 *        folder of the tree that is missing, found by stat, and one for the
 *        entry the first folder made adds to the folder above it. Nothing is
 *        made.
 *
 * @param folder The files folder's path.
 * @param c      The volume's allocation unit.
 * @return The bytes they take.
 */
static uint64_t app_files_made(const char *folder, uint64_t c)
{
    char     dir[APPDATA_FOLDER_MAX];
    uint64_t made = c;
    bool     up   = true;

    (void)snprintf(dir, sizeof(dir), "%s", folder);
    for ( uint8_t i = 0U; (APPFILES_ANCESTORS > i) && up; ++i )
    {
        char * const cut = strrchr(dir, '/');
        kdrv_stat_t  st;

        up = false;
        if ( (NULL != cut) && (cut != dir) )
        {
            *cut = '\0';
            if ( !((kdrv_storage_stat(dir, &st) == KODE_OK) && st.exists) )
            {
                /* Missing: made, and the one above may be missing too. */
                made += c;
                up    = true;
            }
        }
    }
    return made;
}

/**
 * @brief Whether the put fits on a medium, and what it weighs.
 *
 * A put is charged what it takes on the volume: the bytes of its app.json and
 * of its icon, each rounded up to the volume's cluster. On the internal
 * partition a new folder is charged one cluster more, its own, and must leave
 * KODE_APPDATA_FREE_MIN_BYTES free besides: a data folder may arrive before
 * its app, and nothing else bounds how many do. A folder that is there is
 * replaced by writing the new pair beside the old, so it is charged the pair,
 * which is the room of its temporaries, and no floor. The card is the user's:
 * it keeps no floor of ours, and a put is refused there only when the card
 * says it has less free than the charge. A volume that cannot say lets the
 * write decide.
 *
 * A files folder is charged the same way, its files and its directory as
 * app_load_need() bounds them; a new one is charged besides the folders of
 * the tree it makes above itself (app_files_made()).
 *
 * @param medium   The medium: the internal partition or the card, mounted.
 * @param folder   The folder's path on it.
 * @param load     What the put brings.
 * @param[out] r   What the put weighs and what is free.
 * @return false when the medium cannot take the put.
 */
static bool appdata_room(AppDataMedium medium, const char *folder,
                         const AppLoad *load, AppDataRoom *r)
{
    kdrv_medium_t const km = appdata_kdrv_medium(medium);
    kdrv_stat_t    st;
    uint64_t       total   = 0U;
    uint64_t       freeb   = 0U;
    uint64_t       need    = 0U;
    uint32_t       cluster = kdrv_storage_cluster_bytes(km);
    bool           room    = true;

    if ( 0U == cluster )
    {
        cluster = KODE_APPDATA_CLUSTER_BYTES;
    }
    r->there = (kdrv_storage_stat(folder, &st) == KODE_OK) && st.exists;
    need     = app_load_need(load, cluster);
    r->keep  = 0U;
    if ( !r->there )
    {
        need += (uint64_t)cluster;
        if ( APP_TREE_FILES == load->tree )
        {
            need += app_files_made(folder, (uint64_t)cluster);
        }
        if ( APPDATA_MEDIUM_FS == medium )
        {
            r->keep = KODE_APPDATA_FREE_MIN_BYTES;
        }
    }
    if ( (uint64_t)UINT32_MAX < need )
    {
        need = (uint64_t)UINT32_MAX;   /* no volume has that free */
    }
    r->need  = (uint32_t)need;
    r->avail = 0U;
    if ( kdrv_storage_usage(km, &total, &freeb) == KODE_OK )
    {
        uint64_t const want = (uint64_t)r->need + (uint64_t)r->keep;

        r->avail = freeb;
        room     = (want <= freeb);
    }
    return room;
}

/**
 * @brief Whether @p project's folder in @p tree is there on a mounted medium:
 *        a data folder by its app.json, a files folder by the folder itself.
 *
 * @param m       The medium.
 * @param tree    Which of the app's two folders.
 * @param project The app's project name.
 * @return true when the folder is there.
 */
static bool app_folder_there(AppDataMedium m, AppTree tree,
                             const char *project)
{
    char        folder[APPDATA_FOLDER_MAX];
    kdrv_stat_t st;
    bool        there = false;

    if ( kdrv_storage_mounted(appdata_kdrv_medium(m))
        && app_folder_path(folder, sizeof(folder), m, tree, project) )
    {
        if ( APP_TREE_FILES == tree )
        {
            there = (kdrv_storage_stat(folder, &st) == KODE_OK) && st.exists
                 && st.is_dir;
        }
        else
        {
            char path[APPDATA_PATH_MAX];

            there = appdata_file_path(path, folder, APPDATA_JSON_NAME)
                 && (kdrv_storage_stat(path, &st) == KODE_OK) && st.exists
                 && !st.is_dir;
        }
    }
    return there;
}

/**
 * @brief Which medium holds @p project's folder in @p tree, by the rule the
 *        reader uses: the first, the internal partition before the card,
 *        where app_folder_there() finds it.
 *
 * A folder on both media is the internal one's: a put replaces it, and the
 * card's is left as it is. Reading inside first keeps a folder inside the one
 * that is found and replaced, whatever the card holds.
 *
 * @param tree    Which of the app's two folders.
 * @param project The app's project name.
 * @return APPDATA_MEDIUM_FS, APPDATA_MEDIUM_SD, or APPDATA_MEDIUM_NONE.
 */
static AppDataMedium app_holder(AppTree tree, const char *project)
{
    static const AppDataMedium ORDER[] = { APPDATA_MEDIUM_FS,
                                           APPDATA_MEDIUM_SD };
    uint8_t const              count   = (uint8_t)(sizeof(ORDER) / sizeof(ORDER[0]));
    AppDataMedium              found   = APPDATA_MEDIUM_NONE;

    for ( uint8_t i = 0U; (count > i) && (APPDATA_MEDIUM_NONE == found); ++i )
    {
        if ( app_folder_there(ORDER[i], tree, project) )
        {
            found = ORDER[i];
        }
    }
    return found;
}

/**
 * @brief Say in words what a put needs and what the medium has.
 *
 * @param out    Where the words go.
 * @param cap    Its size.
 * @param medium The medium the numbers are of.
 * @param w      What the put weighs there.
 */
static void appdata_room_words(char *out, size_t cap, AppDataMedium medium,
                               const AppDataRoom *w)
{
    uint32_t const need_kb = (w->need + (APPDATA_KB - 1U)) / APPDATA_KB;
    const char    *name    = appdata_medium_name(medium);

    if ( w->there )
    {
        (void)snprintf(out, cap, "it needs %lu KB beside the old files and the "
                       "%s has %lu KB free", (unsigned long)need_kb, name,
                       (unsigned long)(w->avail / APPDATA_KB));
    }
    else
    {
        /* What is free beyond what a new folder keeps: the number to set
         * beside what it needs. */
        uint64_t spare = 0U;

        if ( w->avail > (uint64_t)w->keep )
        {
            spare = w->avail - (uint64_t)w->keep;
        }
        (void)snprintf(out, cap, "it needs %lu KB and the %s has %lu KB free "
                       "beyond the %lu KB it keeps", (unsigned long)need_kb,
                       name, (unsigned long)(spare / APPDATA_KB),
                       (unsigned long)(w->keep / APPDATA_KB));
    }
}

/**
 * @brief Whether the card is where kodeOS puts what it writes by its own
 *        choice, and why not.
 *
 * It is when it is mounted, took the write check at mount and no write of a
 * file on it has failed since (kdrv_sd_took_write()); room is the caller's to
 * weigh.
 *
 * @param[out] why Why not, in words; written only when the answer is false.
 * @param cap      The size of @p why.
 * @return true when the card goes first.
 */
static bool card_takes_writes(char *why, size_t cap)
{
    bool takes = false;

    if ( !kdrv_storage_mounted(KDRV_MEDIUM_SD) )
    {
        (void)snprintf(why, cap, "no card is mounted");
    }
    else if ( !kdrv_sd_took_write() )
    {
        (void)snprintf(why, cap, "the card has not proved it takes a write");
    }
    else
    {
        takes = true;
    }
    return takes;
}

/**
 * @brief Say that the card has less free than something it was weighed for.
 *
 * @param why     Where the words go.
 * @param cap     Its size.
 * @param avail   Bytes the card has free.
 * @param need    Bytes it would take.
 */
static void card_full_words(char *why, size_t cap, uint64_t avail,
                            uint64_t need)
{
    (void)snprintf(why, cap, "the card has %lu KB free and it needs %lu KB",
                   (unsigned long)(avail / APPDATA_KB),
                   (unsigned long)((need + (APPDATA_KB - 1U)) / APPDATA_KB));
}

/**
 * @brief Decide where a put goes, or say why it goes nowhere.
 *
 * A folder that is there is replaced where it is, whichever medium holds it
 * (app_holder()), whatever the load asks. A data folder's replacement that
 * does not fit inside goes to a card that took a write at mount and has room
 * for it, and the folder inside goes once the new one is whole
 * (appdata_put_unshadow()); any other replacement that does not fit is
 * refused, and a folder on the card is never moved inside. A new folder goes
 * to a card that took a write at mount and has room for it; with no such card
 * it goes inside, and @p why says why not the card. When the internal
 * partition has no room either and a card is mounted that has not proved it
 * takes a write but has room, a data folder goes there. A files folder's
 * KFW_FL_DEST_SD weighs the card alone, and only a card that took a write
 * at mount: a failed write on a card that did not spoils the session's
 * reads. Its KFW_FL_DEST_FS weighs the internal partition alone.
 *
 * @param project   The app's project name.
 * @param load      What the put brings, and where it asks to go.
 * @param[out] plan Where it goes, when it goes anywhere.
 * @param[out] why  Why it goes nowhere; with a place, why it is not on the
 *                  other medium, or empty when it is on its first.
 * @param cap       The size of @p why.
 * @return true when the put has a place.
 */
static bool appdata_plan(const char *project, const AppLoad *load,
                         AppDataPlan *plan, char *why, size_t cap)
{
    AppDataMedium const holder  = app_holder(load->tree, project);
    bool const          spill   = (APP_TREE_DATA == load->tree);
    bool const          card_ok = (KFW_FL_DEST_FS != load->dest);
    bool const          fs_ok   = (KFW_FL_DEST_SD != load->dest);
    char                folder[APPDATA_FOLDER_MAX];
    AppDataRoom         card;
    bool                weighed = false;

    plan->medium = APPDATA_MEDIUM_FS;
    plan->spill  = false;
    plan->held   = (APPDATA_MEDIUM_NONE != holder);
    (void)memset(&plan->weight, 0, sizeof(plan->weight));
    (void)memset(&card, 0, sizeof(card));
    why[0] = '\0';
    if ( plan->held )
    {
        char not_card[APPDATA_WHY_MAX];

        plan->medium = holder;
        if ( app_folder_path(folder, sizeof(folder), holder, load->tree,
                             project)
            && appdata_room(holder, folder, load, &plan->weight) )
        {
            return true;
        }
        appdata_room_words(why, cap, holder, &plan->weight);
        if ( spill && (APPDATA_MEDIUM_FS == holder)
            && card_takes_writes(not_card, sizeof(not_card))
            && app_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_SD,
                               load->tree, project) )
        {
            /* No room inside for the replacement: a folder on the card. */
            if ( appdata_room(APPDATA_MEDIUM_SD, folder, load, &card) )
            {
                plan->medium = APPDATA_MEDIUM_SD;
                plan->weight = card;
                plan->spill  = true;
                return true;
            }
            (void)snprintf(&why[strlen(why)], cap - strlen(why),
                           "; the card has %lu KB free",
                           (unsigned long)(card.avail / APPDATA_KB));
        }
        return false;
    }

    /* A new folder: the card first, when it took a write and has room. */
    if ( card_ok && card_takes_writes(why, cap)
        && app_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_SD,
                           load->tree, project) )
    {
        weighed = true;
        if ( appdata_room(APPDATA_MEDIUM_SD, folder, load, &card) )
        {
            plan->medium = APPDATA_MEDIUM_SD;
            plan->weight = card;
            return true;
        }
        card_full_words(why, cap, card.avail, (uint64_t)card.need);
    }
    if ( fs_ok )
    {
        if ( app_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                             load->tree, project)
            && appdata_room(APPDATA_MEDIUM_FS, folder, load, &plan->weight) )
        {
            return true;   /* inside; @p why says why not the card */
        }
        appdata_room_words(why, cap, APPDATA_MEDIUM_FS, &plan->weight);
    }
    if ( spill && (!weighed)
        && kdrv_storage_mounted(KDRV_MEDIUM_SD)
        && app_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_SD,
                           load->tree, project) )
    {
        /* A card that has not proved it takes a write, for a data folder
         * that has no room inside. */
        weighed = true;
        if ( appdata_room(APPDATA_MEDIUM_SD, folder, load, &card) )
        {
            plan->medium = APPDATA_MEDIUM_SD;
            plan->weight = card;
            plan->spill  = true;
            return true;
        }
    }
    if ( weighed && fs_ok )
    {
        /* The card says it has less free than the folder takes. */
        (void)snprintf(&why[strlen(why)], cap - strlen(why),
                       "; the card has %lu KB free",
                       (unsigned long)(card.avail / APPDATA_KB));
    }
    return false;
}

/**
 * @brief Answer a files plan to its asker. Bounded, never asserts: an asker
 *        whose queue is full loses the answer, and the log says so.
 * @param who     The asker.
 * @param project The project the plan was for.
 * @param rc      The outcome.
 * @param medium  With KODE_OK, where the folder goes.
 * @param no_turn The plan got no turn within KODE_STORAGE_TURN_MS: the answer
 *                is KODE_DENIED and the same plan may be asked again.
 * @param tag     The question's tag, echoed.
 */
static void appfiles_plan_answer(QActive *who, const char *project,
                                 kode_status_t rc, AppDataMedium medium,
                                 bool no_turn, uint16_t tag)
{
    AppFilesPlanRspEvt *rsp = Q_NEW_X(AppFilesPlanRspEvt, 0U,
                                      APPFILES_PLAN_RSP_SIG);
    if ( NULL == rsp )
    {
        KLOG_E(TAG, "out of events; the plan of '%s' goes unanswered",
               project);
        return;
    }
    (void)snprintf(rsp->project, sizeof(rsp->project), "%s", project);
    rsp->rc     = rc;
    rsp->medium = APPDATA_MEDIUM_NONE;
    if ( KODE_OK == rc )
    {
        rsp->medium = medium;
    }
    rsp->busy = no_turn;
    rsp->tag  = tag;
    if ( !QACTIVE_POST_X(who, &rsp->super, 0U, AO_Storage) )
    {
        KLOG_E(TAG, "the asker's queue is full; the plan of '%s' goes "
                    "unanswered", project);
    }
}

/**
 * @brief Say where an app's files folder would go, and write nothing.
 *
 * The folder is weighed by appdata_plan() for APP_TREE_FILES; the charge is
 * app_load_need()'s bound, and appdata_room() adds the folder's own cluster
 * and the internal partition's floor for a new folder.
 *
 * @param me  The AO.
 * @param req The request.
 */
static void appfiles_plan_begin(const Storage * const me,
                                AppFilesPlanEvt const * const req)
{
    char          folder[APPDATA_FOLDER_MAX];
    char          room[APPDATA_WHY_MAX];
    kode_status_t rc      = KODE_DENIED;
    bool          no_turn = false;
    AppDataPlan   plan    = { APPDATA_MEDIUM_FS, { false, 0U, 0U, 0U }, false,
                              false };
    AppLoad const load    = { APP_TREE_FILES, req->files_len,
                              (uint32_t)req->count, req->dest };

    room[0] = '\0';
    if ( busy(me) )
    {
        no_turn = true;
        KLOG_W(TAG, "a transfer is in flight; where the files of '%s' go is "
                    "not weighed", req->project);
    }
    else if ( !app_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                               APP_TREE_FILES, req->project)
             || (KFW_FL_BYTES_MAX < req->files_len) || (0U == req->count)
             || (KFW_FL_FILES_MAX < req->count)
             || (KFW_FL_DEST_COUNT <= req->dest) )
    {
        KLOG_W(TAG, "the files of '%s' are not a name, a size or a place a "
                    "files folder takes", req->project);
    }
    else if ( kdrv_storage_mount(KDRV_MEDIUM_FS) == NULL )
    {
        rc = KODE_ERROR;
        KLOG_W(TAG, "the internal partition would not mount; where the files "
                    "of '%s' go is not weighed", req->project);
    }
    else if ( !appdata_plan(req->project, &load, &plan, room, sizeof(room)) )
    {
        rc = KODE_NO_RESOURCES;
        KLOG_N(TAG, "the files of '%s' fit nowhere: %s", req->project, room);
    }
    else
    {
        rc = KODE_OK;
        KLOG_D(TAG, "the files of '%s' go on the %s", req->project,
               appdata_medium_name(plan.medium));
    }
    appfiles_plan_answer(req->who, req->project, rc, plan.medium, no_turn,
                         req->tag);
}

/* ---- Writing one app's files folder -------------------------------------------
 * A put writes the files block a package carried into the folder the plan
 * chose, one file at a time in table order: its temporary (its name and
 * APPDATA_TMP_SUFFIX) opened, then one STORAGE_CHUNK a step with the running
 * CRC, then closed, checked against the table and put in the old file's place.
 * Each step is a tick of f_pacer, so the AOs below this one run between them.
 * A failure releases the block at once and removes what the put made the same
 * way, one bounded step a tick: the temporary of the file in hand (and a
 * subfolder made for it alone), then, for a folder the put made, one pass of
 * appdata_rm_files() a step. The answer goes when that is done.
 */

/**
 * @brief The path of a file of a files folder, or of its temporary.
 *
 * @param out    Where it goes: KFW_FL_PATH_MAX bytes.
 * @param folder The folder's path.
 * @param name   The file's name in it, a subfolder included.
 * @param tmp    The temporary the file is written under.
 * @return false when it would not fit.
 */
static bool appfiles_path(char *out, const char *folder, const char *name,
                          bool tmp)
{
    size_t const cap = KFW_FL_PATH_MAX;
    int          n;

    if ( tmp )
    {
        n = snprintf(out, cap, "%s/%s" APPDATA_TMP_SUFFIX, folder, name);
    }
    else
    {
        n = snprintf(out, cap, "%s/%s", folder, name);
    }
    return (0 <= n) && ((size_t)n < cap);
}

/**
 * @brief The subfolder a file's name puts it in.
 *
 * @param out  Where its name goes: KAPP_DATA_ICON_MAX bytes.
 * @param name The file's name.
 * @return true when the name has a subfolder that fits @p out.
 */
static bool appfiles_sub_of(char *out, const char *name)
{
    size_t const len = strcspn(name, "/");
    bool         has = false;

    if ( ('/' == name[len]) && (0U < len) && (len < (size_t)KAPP_DATA_ICON_MAX) )
    {
        (void)memcpy(out, name, len);
        out[len] = '\0';
        has = true;
    }
    return has;
}

/**
 * @brief Answer a files put to its asker. Bounded, never asserts: an asker
 *        whose queue is full loses the answer, and the log says so.
 * @param who     The asker.
 * @param project The project the put was for.
 * @param rc      The outcome.
 * @param written Files put in place.
 * @param failed  The file the put failed on, or "".
 * @param no_turn The put got no turn within KODE_STORAGE_TURN_MS: the answer
 *                is KODE_DENIED and the same put may be asked again.
 * @param damaged The put failed on bytes that do not match their CRC.
 * @param tag     The put's tag, echoed.
 */
static void appfiles_put_answer(QActive *who, const char *project,
                                kode_status_t rc, uint8_t written,
                                const char *failed, bool no_turn,
                                bool damaged, uint16_t tag)
{
    AppFilesPutRspEvt *rsp = Q_NEW_X(AppFilesPutRspEvt, 0U,
                                     APPFILES_PUT_RSP_SIG);
    if ( NULL == rsp )
    {
        KLOG_E(TAG, "out of events; the files put of '%s' goes unanswered",
               project);
        return;
    }
    (void)snprintf(rsp->project, sizeof(rsp->project), "%s", project);
    rsp->rc      = rc;
    rsp->written = written;
    (void)snprintf(rsp->failed, sizeof(rsp->failed), "%s", failed);
    rsp->busy    = no_turn;
    rsp->damaged = damaged;
    rsp->tag     = tag;
    if ( !QACTIVE_POST_X(who, &rsp->super, 0U, AO_Storage) )
    {
        KLOG_E(TAG, "the asker's queue is full; the files put of '%s' goes "
                    "unanswered", project);
    }
}

/**
 * @brief Whether a put asks for something a files folder takes: a medium, a
 *        name, and a block whose table adds up to its bytes.
 *
 * The decoder judged the names; what is read here is what the writer leans on.
 *
 * @param req        The request.
 * @param[out] folder The folder's path, APPDATA_FOLDER_MAX bytes, when sound.
 * @return true when the put may begin.
 */
static bool appfiles_put_sound(AppFilesPutEvt const * const req, char *folder)
{
    kfw_files_t const * const fl  = &req->files;
    uint64_t                  sum = (uint64_t)KFW_FL_ENTRY_LEN * (uint64_t)fl->count;
    bool                      ok  = ((APPDATA_MEDIUM_FS == req->medium)
                                     || (APPDATA_MEDIUM_SD == req->medium))
        && (NULL != fl->buf) && (0U < fl->count) && (KFW_FL_FILES_MAX >= fl->count)
        && (KFW_FL_BYTES_MAX >= fl->len) && (sum <= (uint64_t)fl->len)
        && app_folder_path(folder, APPDATA_FOLDER_MAX, req->medium,
                           APP_TREE_FILES, req->project);

    for ( uint8_t i = 0U; ok && (fl->count > i); ++i )
    {
        kfw_fl_entry_t const * const e = kfw_files_entry(fl, i);

        ok = (NULL != e) && ('\0' != e->name[0])
          && (NULL != memchr(e->name, (int)'\0', sizeof(e->name)));
        if ( ok )
        {
            sum += e->len;
        }
    }
    return ok && (sum == (uint64_t)fl->len);
}

/**
 * @brief Make the folder, and the tree above it, on the put's medium.
 *
 * @param me     The AO, with the put's fields set; f_fresh says whether the
 *               folder is the put's own.
 * @param folder The folder's path.
 * @return KODE_OK, or what the medium said.
 */
static kode_status_t appfiles_put_folder(Storage * const me, const char *folder)
{
    kdrv_stat_t   st;
    kode_status_t rc;

    warn_if_unproven_card("appfiles_put", folder);
    rc = appdata_put_make_tree(folder);
    if ( (KODE_OK == rc)
        && ((kdrv_storage_stat(folder, &st) != KODE_OK) || !st.exists) )
    {
        rc = kdrv_storage_mkdir(folder);
        me->f_fresh = (KODE_OK == rc);
    }
    return rc;
}

static void appfiles_put_fail(Storage * const me, kode_status_t rc,
                              const char *name, bool by_medium);
static void appfiles_put_finish(Storage * const me);

/**
 * @brief Step one of a files put: refuse, or make the folder and pace the
 *        first file.
 *
 * The block is this AO's from the post (appfiles_put_request()): a refusal
 * releases it here, and a put that begins keeps it in f_files.
 *
 * @param me  The AO.
 * @param req The request; its fields are copied before this returns.
 */
static void appfiles_put_begin(Storage * const me,
                               AppFilesPutEvt const * const req)
{
    char          folder[APPDATA_FOLDER_MAX];
    kfw_files_t   files   = req->files;
    kode_status_t rc      = KODE_DENIED;
    bool          no_turn = false;

    if ( busy(me) )
    {
        no_turn = true;
        KLOG_W(TAG, "a transfer is in flight; the files of '%s' are not "
                    "written", req->project);
    }
    else if ( !appfiles_put_sound(req, folder) )
    {
        KLOG_W(TAG, "the files of '%s' are not a name, a medium or a block a "
                    "files folder takes", req->project);
    }
    else if ( ((APPDATA_MEDIUM_FS == req->medium)
               && (kdrv_storage_mount(KDRV_MEDIUM_FS) == NULL))
             || ((APPDATA_MEDIUM_SD == req->medium)
                 && !kdrv_storage_mounted(KDRV_MEDIUM_SD)) )
    {
        rc = KODE_ERROR;
        KLOG_W(TAG, "the %s is not mounted; the files of '%s' are not written",
               appdata_medium_name(req->medium), req->project);
    }
    else
    {
        rc = KODE_OK;
    }
    if ( KODE_OK != rc )
    {
        kfw_files_release(&files);
        appfiles_put_answer(req->who, req->project, rc, 0U, "", no_turn, false,
                            req->tag);
        return;
    }

    /* From here the put owns the AO. */
    me->f_who      = req->who;
    me->f_job      = APPFILES_JOB_PUT;
    me->f_tag      = req->tag;
    (void)snprintf(me->f_project, sizeof(me->f_project), "%s", req->project);
    me->f_files    = files;
    me->f_medium   = req->medium;
    me->f_stage    = APPFILES_WRITE;
    me->f_next     = 0U;
    me->f_written  = 0U;
    me->f_done     = 0U;
    me->f_crc      = KFW_CRC_SEED;
    me->f_held     = false;
    me->f_fresh    = false;
    me->f_sub_made = false;
    me->f_rc       = KODE_OK;
    me->f_failed[0] = '\0';
    me->f_damaged  = false;

    rc = appfiles_put_folder(me, folder);
    if ( KODE_OK != rc )
    {
        appfiles_put_fail(me, rc, "", true);
        return;
    }
    QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/**
 * @brief Open the temporary of the file in hand, making its subfolder first
 *        when it has one that is not there.
 *
 * @param me     The AO.
 * @param folder The folder's path.
 * @param name   The file's name.
 * @return KODE_OK with the temporary open; what the medium said otherwise.
 */
static kode_status_t appfiles_put_open(Storage * const me, const char *folder,
                                       const char *name)
{
    char          sub[KAPP_DATA_ICON_MAX];
    char          path[KFW_FL_PATH_MAX];
    kdrv_stat_t   st;
    kode_status_t rc = KODE_OK;

    me->f_sub_made = false;
    if ( appfiles_sub_of(sub, name) )
    {
        if ( !appfiles_path(path, folder, sub, false) )
        {
            rc = KODE_ERROR;
        }
        else if ( (kdrv_storage_stat(path, &st) != KODE_OK) || !st.exists )
        {
            rc = kdrv_storage_mkdir(path);
            me->f_sub_made = (KODE_OK == rc);
        }
        else
        {
            /* There already: the app's, or an earlier file's. */
        }
    }
    if ( KODE_OK == rc )
    {
        if ( appfiles_path(path, folder, name, true) )
        {
            rc = kdrv_storage_create_path(path, false);
        }
        else
        {
            rc = KODE_ERROR;
        }
    }
    if ( KODE_OK == rc )
    {
        me->f_held = true;
        me->f_done = 0U;
        me->f_crc  = KFW_CRC_SEED;
    }
    return rc;
}

/**
 * @brief Put a file's written temporary in the old file's place, the old one
 *        kept until it is.
 *
 * FAT never renames onto a name that is there, so the old file is moved aside
 * to its name and STORAGE_REPLACE_BAK, the temporary takes the name, and the
 * old file goes last. A rename that fails puts the old file back. A power cut
 * between the two renames leaves no file on the name, the old bytes in the
 * one moved aside and the new ones in the temporary; the next put of the file
 * takes both away. A file already on either of those names is lost: the packer
 * orders a block so that a name comes before any that extends it.
 *
 * @param folder The folder's path.
 * @param name   The file's name.
 * @return KODE_OK with the new file in place; KODE_ERROR when a path would not
 *         fit or a folder is on the name; what the medium said otherwise.
 */
static kode_status_t appfiles_put_swap(const char *folder, const char *name)
{
    char          path[KFW_FL_PATH_MAX];
    char          tmp[KFW_FL_PATH_MAX];
    char          bak[KFW_FL_PATH_MAX];
    kdrv_stat_t   st    = { .exists = false, .is_dir = false, .size = 0U };
    kode_status_t rc    = KODE_OK;
    bool          aside = false;

    if ( !appfiles_path(path, folder, name, false)
        || !appfiles_path(tmp, folder, name, true)
        || (snprintf(bak, sizeof(bak), "%s" STORAGE_REPLACE_BAK, path)
            >= (int)sizeof(bak)) )
    {
        return KODE_ERROR;
    }
    if ( (kdrv_storage_stat(path, &st) == KODE_OK) && st.exists )
    {
        if ( st.is_dir )
        {
            KLOG_W(TAG, "a folder is on the name '%s'", path);
            return KODE_ERROR;
        }
        (void)kdrv_storage_unlink(bak);   /* not there is as good as gone */
        rc    = kdrv_storage_rename(path, bak);
        aside = (KODE_OK == rc);
    }
    if ( KODE_OK == rc )
    {
        rc = kdrv_storage_rename(tmp, path);
        if ( KODE_OK == rc )
        {
            (void)kdrv_storage_unlink(bak);
        }
        else if ( aside && (kdrv_storage_rename(bak, path) != KODE_OK) )
        {
            KLOG_E(TAG, "the old '%s' would not go back: it stays as '%s'",
                   path, bak);
        }
        else
        {
            /* the old file is back, or there was none */
        }
    }
    return rc;
}

/**
 * @brief Close the written temporary, check its CRC, and put it in the old
 *        file's place (appfiles_put_swap()).
 *
 * @param me     The AO.
 * @param folder The folder's path.
 * @param e      The file's table entry.
 * @param[out] bad The bytes do not match the table's CRC.
 * @return KODE_OK with the file in place; KODE_ERROR for a CRC that does not
 *         match; what the medium said otherwise.
 */
static kode_status_t appfiles_put_place(Storage * const me, const char *folder,
                                        kfw_fl_entry_t const * const e,
                                        bool *bad)
{
    kode_status_t rc;

    me->f_held = false;
    rc = kdrv_storage_close();
    if ( (KODE_OK == rc) && (me->f_crc != e->crc) )
    {
        KLOG_W(TAG, "'%s' of '%s' does not match its CRC: 0x%08lx, the table "
                    "says 0x%08lx", e->name, me->f_project,
               (unsigned long)me->f_crc, (unsigned long)e->crc);
        *bad = true;
        rc   = KODE_ERROR;
    }
    if ( KODE_OK == rc )
    {
        rc = appfiles_put_swap(folder, e->name);
    }
    return rc;
}

/**
 * @brief One step of the file in hand: open it on its first, write one
 *        chunk, and on its last put it in place.
 *
 * @param me The AO.
 */
static void appfiles_put_write(Storage * const me)
{
    char                         folder[APPDATA_FOLDER_MAX];
    kfw_fl_entry_t const * const e     = kfw_files_entry(&me->f_files, me->f_next);
    uint8_t const * const        bytes = kfw_files_bytes(&me->f_files, me->f_next);
    kode_status_t                rc    = KODE_ERROR;
    bool                         bad   = false;

    if ( (NULL == e) || (NULL == bytes)
        || !app_folder_path(folder, sizeof(folder), me->f_medium,
                            APP_TREE_FILES, me->f_project) )
    {
        appfiles_put_fail(me, KODE_ERROR, "", false);
        return;
    }
    rc = KODE_OK;
    if ( !me->f_held )
    {
        rc = appfiles_put_open(me, folder, e->name);
    }
    if ( KODE_OK == rc )
    {
        uint32_t const most = STORAGE_CHUNK;
        uint32_t       now  = e->len - me->f_done;

        if ( most < now )
        {
            now = most;
        }
        rc = kdrv_storage_write(&bytes[me->f_done], (size_t)now);
        if ( KODE_OK == rc )
        {
            me->f_crc   = khal_crc32(me->f_crc, &bytes[me->f_done], (size_t)now);
            me->f_done += now;
        }
    }
    if ( (KODE_OK == rc) && (me->f_done == e->len) )
    {
        rc = appfiles_put_place(me, folder, e, &bad);
        if ( KODE_OK == rc )
        {
            ++me->f_written;
            ++me->f_next;
            me->f_sub_made = false;
        }
    }
    if ( KODE_OK != rc )
    {
        me->f_damaged = bad;
        appfiles_put_fail(me, rc, e->name, !bad);
    }
    else if ( me->f_next == me->f_files.count )
    {
        appfiles_put_finish(me);
    }
    else
    {
        QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
    }
}

/**
 * @brief End a files put: forget it, say how it ended, answer.
 *
 * The state goes first because f_who is part of busy(); a remount owed since
 * a write failed on the card is paid with the AO free.
 *
 * @param me The AO.
 */
static void appfiles_put_finish(Storage * const me)
{
    QActive * const     who     = me->f_who;
    kode_status_t const rc      = me->f_rc;
    uint8_t const       written = me->f_written;
    bool const          damaged = me->f_damaged;
    uint16_t const      tag     = me->f_tag;
    char                project[KDRV_SLOT_PROJECT_MAX];
    char                failed[KFW_FL_NAME_BYTES];

    (void)snprintf(project, sizeof(project), "%s", me->f_project);
    (void)snprintf(failed, sizeof(failed), "%s", me->f_failed);
    me->f_who = NULL;
    kfw_files_release(&me->f_files);
    if ( KODE_OK == rc )
    {
        KLOG_N(TAG, "the files of '%s' are in place on the %s: %u", project,
               appdata_medium_name(me->f_medium), (unsigned)written);
    }
    else
    {
        KLOG_N(TAG, "the files of '%s' stopped at '%s' (%d) with %u in place",
               project, failed, (int)rc, (unsigned)written);
    }
    appfiles_put_answer(who, project, rc, written, failed, false, damaged, tag);
    card_remount_owed(me);
}

/**
 * @brief Stop a files put at a failure: the block goes back now, and what the
 *        put made is removed one step a tick before the answer.
 *
 * A failure the medium gave on the card tells the driver
 * (card_write_failed()), so the card is not chosen again while it is in and is
 * mounted again once the put is over; a CRC that does not match is the
 * block's, not the card's.
 *
 * @param me        The AO.
 * @param rc        How it failed.
 * @param name      The file it failed on, or "".
 * @param by_medium The medium refused something.
 */
static void appfiles_put_fail(Storage * const me, kode_status_t rc,
                              const char *name, bool by_medium)
{
    if ( me->f_held )
    {
        kdrv_storage_discard();
        me->f_held = false;
    }
    if ( by_medium && (APPDATA_MEDIUM_SD == me->f_medium) )
    {
        (void)card_write_failed(me);
    }
    me->f_rc = rc;
    (void)snprintf(me->f_failed, sizeof(me->f_failed), "%s", name);
    kfw_files_release(&me->f_files);
    me->f_stage  = APPFILES_DROP;
    QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/**
 * @brief The first step after a failure: the file in hand's temporary goes,
 *        and the subfolder made for it alone; then the folder, when the put
 *        made it.
 *
 * @param me The AO.
 */
static void appfiles_put_drop(Storage * const me)
{
    char       folder[APPDATA_FOLDER_MAX];
    bool const there = app_folder_path(folder, sizeof(folder), me->f_medium,
                                       APP_TREE_FILES, me->f_project);

    if ( there && ('\0' != me->f_failed[0]) )
    {
        char path[KFW_FL_PATH_MAX];
        char sub[KAPP_DATA_ICON_MAX];

        if ( appfiles_path(path, folder, me->f_failed, true) )
        {
            (void)kdrv_storage_unlink(path);   /* not there is as good as gone */
        }
        if ( me->f_sub_made && appfiles_sub_of(sub, me->f_failed)
            && appfiles_path(path, folder, sub, false) )
        {
            (void)kdrv_storage_rmdir(path);
        }
    }
    if ( there && me->f_fresh
        && appfiles_rm_start(&me->fr, me->f_medium, me->f_project) )
    {
        me->f_stage = APPFILES_RM;
        QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
    }
    else
    {
        appfiles_put_finish(me);
    }
}

/**
 * @brief One pass of the removal of a folder the failed put made
 *        (appfiles_rm_pass()); the answer when it ends.
 *
 * @param me The AO.
 */
static void appfiles_put_rm(Storage * const me)
{
    if ( APPFILES_RM_MORE == appfiles_rm_pass(&me->fr) )
    {
        QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    appfiles_put_finish(me);
}

/* ---- Deleting an app's folders, data and files ------------------------------
 * What an app evicted with no copy on the card leaves: its data folder goes in
 * the step that serves the request, as appdata_rm() takes it; then its files
 * folder on the internal partition and on the card, each one pass a tick of
 * f_pacer as a failed put's folder goes. The one answer comes once both trees
 * are done. While the files folders go the job holds f_who, so busy() holds
 * and a write or a delete asked meanwhile waits its turn.
 */

/**
 * @brief Answer a delete of an app's folders. Bounded, never asserts.
 * @param who     The asker.
 * @param project The project the delete was for.
 * @param rc      The outcome, as AppDataRmRspEvt reads it.
 */
static void appdata_rm_answer(QActive *who, const char *project,
                              kode_status_t rc)
{
    AppDataRmRspEvt *rsp = Q_NEW_X(AppDataRmRspEvt, 0U, APPDATA_RM_RSP_SIG);

    if ( NULL == rsp )
    {
        KLOG_E(TAG, "out of events; the delete of '%s' goes unanswered",
               project);
        return;
    }
    (void)snprintf(rsp->project, sizeof(rsp->project), "%s", project);
    rsp->status = (uint8_t)rc;
    QACTIVE_POST(who, &rsp->super, AO_Storage);
}

/**
 * @brief Begin the removal of the delete's next files folder: the internal
 *        partition's, mounted here when nothing has yet, as a put mounts it,
 *        then the card's when it is mounted, each when the folder is there.
 *
 * @param me The AO, with the delete's fields set; f_medium is the medium
 *           looked at last, APPDATA_MEDIUM_NONE before the first.
 * @return true when a removal is begun.
 */
static bool appfiles_rm_next(Storage * const me)
{
    bool begun = false;

    if ( APPDATA_MEDIUM_NONE == me->f_medium )
    {
        me->f_medium = APPDATA_MEDIUM_FS;
        begun = (kdrv_storage_mount(KDRV_MEDIUM_FS) != NULL)
             && appfiles_rm_start(&me->fr, APPDATA_MEDIUM_FS, me->f_project);
    }
    if ( (!begun) && (APPDATA_MEDIUM_FS == me->f_medium) )
    {
        me->f_medium = APPDATA_MEDIUM_SD;
        begun = kdrv_storage_mounted(KDRV_MEDIUM_SD)
             && appfiles_rm_start(&me->fr, APPDATA_MEDIUM_SD, me->f_project);
    }
    return begun;
}

/**
 * @brief The delete's answer from both trees: KODE_IO_ERROR when a folder
 *        stayed, else KODE_OK when one went, else the data folder's own.
 * @param me The AO, with the delete's files folders done.
 * @return What AppDataRmRspEvt carries.
 */
static kode_status_t appfiles_rm_status(const Storage * const me)
{
    kode_status_t rc = me->f_rc;

    if ( (KODE_IO_ERROR == me->f_rc) || me->f_rm_left )
    {
        rc = KODE_IO_ERROR;
    }
    else if ( me->f_rm_gone )
    {
        rc = KODE_OK;
    }
    else
    {
        /* No files folder went: the data folder's answer stands. */
    }
    return rc;
}

/**
 * @brief Serve a delete of an app's folders: the data folder now, then the
 *        files folders one pass a step, or the answer at once when there
 *        are none.
 *
 * @param me  The AO.
 * @param req The request; its fields are copied before this returns.
 */
static void appdata_rm_begin(Storage * const me, AppDataReqEvt const * const req)
{
    kode_status_t const rc = appdata_rm(me, req->project);

    if ( (!req->files) || (KODE_DENIED == rc) )
    {
        appdata_rm_answer(req->who, req->project, rc);
        return;
    }
    (void)snprintf(me->f_project, sizeof(me->f_project), "%s", req->project);
    me->f_medium  = APPDATA_MEDIUM_NONE;
    if ( !appfiles_rm_next(me) )
    {
        appdata_rm_answer(req->who, req->project, rc);   /* no files folder */
        return;
    }
    me->f_who     = req->who;
    me->f_job     = APPFILES_JOB_RM;
    me->f_stage   = APPFILES_RM;
    me->f_rc      = rc;
    me->f_rm_gone = false;
    me->f_rm_left = false;
    QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/**
 * @brief One pass of the delete's files folder in hand; the next folder, or
 *        the answer, when it ends.
 * @param me The AO.
 */
static void appfiles_rm_step(Storage * const me)
{
    AppFilesRmEnd const end = appfiles_rm_pass(&me->fr);
    QActive * const     who = me->f_who;

    if ( APPFILES_RM_MORE == end )
    {
        QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    if ( APPFILES_RM_GONE == end )
    {
        KLOG_N(TAG, "the files folder of '%s' is gone from the %s",
               me->f_project, appdata_medium_name(me->fr.medium));
        me->f_rm_gone = true;
    }
    else
    {
        me->f_rm_left = true;
    }
    if ( appfiles_rm_next(me) )
    {
        QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    me->f_who = NULL;   /* first: f_who is part of busy() */
    appdata_rm_answer(who, me->f_project, appfiles_rm_status(me));
}

/**
 * @brief The files job's next step, on f_pacer's tick.
 * @param me The AO.
 */
static void appfiles_put_step(Storage * const me)
{
    if ( NULL == me->f_who )
    {
        return;   /* a stale tick: no job is under way */
    }
    if ( (APPFILES_RM == me->f_stage) && me->sdj.busy )
    {
        /* A call to the card is out on the worker: the volume is its own
         * until it returns. */
        QTimeEvt_armX(&me->f_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    if ( APPFILES_JOB_RM == me->f_job )
    {
        appfiles_rm_step(me);
    }
    else if ( APPFILES_WRITE == me->f_stage )
    {
        appfiles_put_write(me);
    }
    else if ( APPFILES_DROP == me->f_stage )
    {
        appfiles_put_drop(me);
    }
    else
    {
        appfiles_put_rm(me);
    }
}

/**
 * @brief Step one of a put: refuse, make the path, write the new app.json.
 *
 * The files are written under temporary names beside the old ones: nothing
 * that was there is touched until step two has both. The request's buffer is
 * this AO's from the post: a refusal frees it here, and a put that begins
 * keeps it in g_buf for appdata_put_finish().
 *
 * @param me  The AO.
 * @param req The request; its fields are copied before this returns.
 */
static void appdata_put_begin(Storage * const me, AppDataPutEvt const * const req)
{
    char          folder[APPDATA_FOLDER_MAX];
    char          room[APPDATA_WHY_MAX];
    const char   *why = "it is not a name or a size a data folder takes";
    kode_status_t rc = KODE_DENIED;
    bool          no_turn = false;
    AppDataPlan   plan    = { APPDATA_MEDIUM_FS, { false, 0U, 0U, 0U }, false,
                              false };
    AppLoad const data    = appdata_load(req->json_len, req->icon_len);

    if ( busy(me) )
    {
        why     = "a transfer is in flight";
        no_turn = true;
    }
    else if ( !appdata_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                                  req->project)
             || (NULL == req->buf) || (0U == req->json_len)
             || (KAPP_DATA_JSON_MAX < req->json_len)
             || ((0U != req->icon_len) && !kapp_icon_len_ok(req->icon_len)) )
    {
        /* Not a name or a size a folder takes. */
    }
    else if ( kdrv_storage_mount(KDRV_MEDIUM_FS) == NULL )
    {
        why = "the internal partition would not mount";
        rc  = KODE_ERROR;
    }
    else if ( !appdata_plan(req->project, &data, &plan, room, sizeof(room)) )
    {
        why = room;
        rc  = KODE_NO_RESOURCES;
    }
    else
    {
        rc = KODE_OK;
    }
    if ( KODE_OK != rc )
    {
        if ( NULL != req->buf )
        {
            khal_free(req->buf);
        }
        appdata_put_say(req->project, rc, false, APPDATA_MEDIUM_FS, why, "");
        appdata_put_answer(req->who, req->project, rc, no_turn);
        return;
    }

    /* From here the put owns the AO. */
    me->g_who      = req->who;
    (void)snprintf(me->g_project, sizeof(me->g_project), "%s", req->project);
    me->g_buf      = req->buf;
    me->g_json_len = req->json_len;
    me->g_icon_len = req->icon_len;
    me->g_medium   = plan.medium;
    me->g_spill    = plan.spill;
    me->g_fresh    = !plan.weight.there;
    me->g_new      = !plan.held;
    (void)snprintf(me->g_full, sizeof(me->g_full), "%s", room);

    rc = appdata_put_start(me);
    if ( KODE_OK != rc )
    {
        appdata_put_finish(me, rc, APPDATA_WHY_WRITE);
    }
}

/**
 * @brief Make the folder on g_medium and write its new app.json, then post
 *        step two.
 *
 * @param me The AO, with the put's fields set.
 * @return KODE_OK with step two posted; the failure otherwise.
 */
static kode_status_t appdata_put_start(Storage * const me)
{
    char          folder[APPDATA_FOLDER_MAX];
    kode_status_t rc = KODE_ERROR;

    if ( !appdata_folder_path(folder, sizeof(folder), me->g_medium,
                              me->g_project) )
    {
        return rc;
    }
    /* One line for the whole put. */
    warn_if_unproven_card("appdata_put", folder);

    rc = appdata_put_make_tree(folder);
    if ( KODE_OK == rc )
    {
        rc = appdata_put_mkdir(folder);
    }
    if ( KODE_OK == rc )
    {
        char path[APPDATA_PATH_MAX];

        appdata_put_drop_tmps(folder);
        if ( !appdata_file_path(path, folder, APPDATA_JSON_TMP) )
        {
            rc = KODE_ERROR;
        }
        else
        {
            rc = appdata_put_file(path, me->g_buf, me->g_json_len);
        }
    }
    if ( KODE_OK == rc )
    {
        static const QEvt next = QEVT_INITIALIZER(APPDATA_PUT_NEXT_SIG);
        QACTIVE_POST(&me->super, &next, &me->super);
    }
    return rc;
}

/**
 * @brief Start a new folder the card would not write again, inside.
 *
 * Only a folder whose app.json no medium held, on its first medium, the card:
 * what the put wrote there is taken away (the folder too when the put made
 * it) and the put begins again on the internal partition when it has room, as
 * a put with no card would. Called from appdata_put_finish() before it ends
 * the put.
 *
 * @param me       The AO.
 * @param[in,out] rc  How the put ended; how it ends now, when it does.
 * @param[in,out] why Why, in words; replaced when the put ends otherwise.
 * @return true when the put goes on inside; false when it ends.
 */
static bool appdata_put_inside(Storage * const me, kode_status_t *rc,
                               const char **why)
{
    char          folder[APPDATA_FOLDER_MAX];
    AppDataRoom   room;
    bool          goes = false;
    AppLoad const data = appdata_load(me->g_json_len, me->g_icon_len);

    if ( (APPDATA_MEDIUM_SD != me->g_medium) || me->g_spill || !me->g_new )
    {
        return false;
    }
    if ( appdata_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_SD,
                             me->g_project) )
    {
        appdata_put_drop_tmps(folder);
        if ( me->g_fresh )
        {
            (void)appdata_rm_tree(folder);
        }
    }
    (void)memset(&room, 0, sizeof(room));
    me->g_spill = true;
    if ( appdata_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                             me->g_project)
        && appdata_room(APPDATA_MEDIUM_FS, folder, &data, &room) )
    {
        me->g_medium = APPDATA_MEDIUM_FS;
        me->g_fresh  = !room.there;
        (void)snprintf(me->g_full, sizeof(me->g_full),
                       "the card would not take it");
        *rc  = appdata_put_start(me);
        *why = APPDATA_WHY_WRITE;
        goes = (KODE_OK == *rc);
    }
    else
    {
        /* No room inside either: ended as a folder that went to the card for
         * want of room, which says both. */
        appdata_room_words(me->g_full, sizeof(me->g_full), APPDATA_MEDIUM_FS,
                           &room);
    }
    return goes;
}

/**
 * @brief Step two of a put: the new icon when there is one, then both files
 *        in place of the old pair, then the answer.
 *
 * @param me The AO.
 */
static void appdata_put_icon(Storage * const me)
{
    kode_status_t rc  = KODE_OK;
    const char   *why = APPDATA_WHY_WRITE;
    char          folder[APPDATA_FOLDER_MAX];
    char          path[APPDATA_PATH_MAX];

    if ( NULL == me->g_who )
    {
        return;   /* a stale tick: no put is under way */
    }
    if ( !appdata_folder_path(folder, sizeof(folder), me->g_medium,
                              me->g_project) )
    {
        rc = KODE_ERROR;
    }
    else
    {
        if ( 0U != me->g_icon_len )
        {
            if ( appdata_file_path(path, folder, APPDATA_ICON_TMP) )
            {
                rc = appdata_put_file(path, &me->g_buf[me->g_json_len],
                                      me->g_icon_len);
            }
            else
            {
                rc = KODE_ERROR;
            }
        }
        if ( KODE_OK == rc )
        {
            why = APPDATA_WHY_PLACE;
            rc  = appdata_put_commit(me, folder);
        }
        if ( KODE_OK == rc )
        {
            appdata_put_sweep(folder);
        }
    }
    appdata_put_finish(me, rc, why);
}

/* ---- The card's field table ----------------------------------------------- */

/** @brief Answer a field request to whoever asked. Bounded, never asserts. */
static void field_answer(StorageFieldReqEvt const *q, kode_status_t rc,
                         int32_t value)
{
    if ( NULL == q->who )
    {
        return;
    }
    StorageFieldEvt *ev = Q_NEW_X(StorageFieldEvt, 0U, STORAGE_FIELD_RSP_SIG);
    if ( NULL == ev )
    {
        KLOG_E(TAG, "out of events; a field answer is lost");
        return;
    }
    ev->op    = q->op;
    ev->field = q->field;
    ev->rc    = (uint8_t)rc;
    ev->value = value;
    QACTIVE_POST(q->who, &ev->super, NULL);
}

/**
 * @brief One field of the card, as asked.
 *
 * SET is followed by a GET so the answer carries what the driver kept: a
 * width the slot cannot do is refused, so this is what the next mount uses.
 */
static kode_status_t field_do(StorageFieldReqEvt const *q, int32_t *value)
{
    kdrv_sd_field_t const f = (kdrv_sd_field_t)q->field;
    kode_status_t rc = KODE_DENIED;

    switch ( q->op )
    {
        case FIELD_OP_GET: {
            rc = kdrv_sd_get(f, value);
            break;
        }
        case FIELD_OP_SET: {
            rc = kdrv_sd_set(f, *value);
            if ( KODE_OK == rc )
            {
                rc = kdrv_sd_get(f, value);
            }
            break;
        }
        case FIELD_OP_DUMP: {
            kdrv_sd_dump();
            rc = KODE_OK;
            break;
        }
        default: {
            break;
        }
    }
    return rc;
}

/* ---- Path requests --------------------------------------------------------
 * AO_Storage is the only code that opens a file, so the console's stat,
 * listing and `cat` are requests. STAT answers once; LIST answers as the
 * burst do_path_list() drives; CAT answers one line at a time, straight
 * back to the asker (do_path_cat()).
 */

/**
 * @brief Answer one path-shaped request: a StoragePathRspEvt posted to @p who,
 *        or a blocked task's own storage written and its semaphore signalled.
 *        Bounded, never asserts.
 *
 * The request said which; the blocked task is s_waiter, not a parameter.
 */
static void post_path_rsp(QActive *who, uint8_t op, kode_status_t rc,
                          bool exists, bool is_dir, uint32_t size)
{
    if ( NULL != s_ask_rsp )
    {
        FileStat const st = { .exists = exists, .is_dir = is_dir, .size = size };

        file_ask_answer(rc, &st);
        return;
    }
    if ( NULL != s_waiter )
    {
        wake_waiter(s_waiter, s_waiter_gen, rc, exists, is_dir, size);
        return;
    }
    if ( NULL == who )
    {
        return;
    }
    Q_ASSERT(NULL == s_ask_who);   /* an ask in hand is answered by its funnel, once */
    StoragePathRspEvt *ev = Q_NEW_X(StoragePathRspEvt, 0U, STORAGE_PATH_RSP_SIG);
    if ( NULL == ev )
    {
        KLOG_E(TAG, "out of events; a path answer is lost");
        return;
    }
    ev->op     = op;
    ev->rc     = (uint8_t)rc;
    ev->exists = exists;
    ev->is_dir = is_dir;
    ev->size   = size;
    QACTIVE_POST(who, &ev->super, NULL);
}

/** @brief Bytes in the kilobyte StorageInfoEvt and FileSpace count in. */
#define STORAGE_KB_BYTES  1024ULL

/**
 * @brief A byte count in whole kilobytes, cut down: what `sd_info` and `fs_info` print.
 * @param bytes The count.
 * @return Its kilobytes.
 */
static uint32_t kb_of(uint64_t bytes)
{
    return (uint32_t)(bytes / STORAGE_KB_BYTES);
}

/**
 * @brief Why @p medium is not mounted, as StorageInfoEvt carries it.
 * @param medium The medium asked about.
 * @return kdrv_sd_why_t: what the card's last bring-up found; none for the
 *         internal partition, which has no card to be missing.
 */
static uint8_t info_why(kdrv_medium_t medium)
{
    uint8_t why = (uint8_t)KDRV_SD_WHY_NONE;

    if ( KDRV_MEDIUM_SD == medium )
    {
        why = (uint8_t)kdrv_sd_why();
    }
    return why;
}

/**
 * @brief Answer a STORAGE_PATH_SPACE request: the ask's @c space, or a blocked
 *        task's waiter.
 *
 * Nothing else has a shape of answer for it, so a request that names neither
 * is refused as every path op is.
 *
 * @param who      The requester, read only when it is neither.
 * @param op       storage_path_op_t, for that refusal.
 * @param rc       kode_status_t for the round.
 * @param total_kb The volume's kilobytes; 0 unless @p rc is KODE_OK.
 * @param free_kb  What is left of them; 0 unless @p rc is KODE_OK.
 */
static void post_space_rsp(QActive *who, uint8_t op, kode_status_t rc, uint32_t total_kb,
                           uint32_t free_kb)
{
    if ( NULL != s_ask_rsp )
    {
        s_ask_rsp->space.total_kb = total_kb;
        s_ask_rsp->space.free_kb  = free_kb;
        file_ask_answer(rc, NULL);
        return;
    }
    if ( NULL != s_waiter )
    {
        s_waiter->total_kb = total_kb;
        s_waiter->free_kb  = free_kb;
        wake_waiter(s_waiter, s_waiter_gen, rc, false, false, 0U);
        return;
    }
    post_path_rsp(who, op, KODE_DENIED, false, false, 0U);
}

/**
 * @brief Whether @p path is a volume's own root: "/sdcard" or "/storage", and nothing after it.
 *
 * Both roots are one path part, so a further '/' makes a path inside a volume.
 *
 * @param path A virtual path, not NULL.
 * @return true for a root.
 */
static bool path_is_volume_root(const char *path)
{
    return (KDRV_MEDIUM_COUNT != kdrv_storage_medium_of(path)) && (NULL == strchr(&path[1], '/'));
}

/**
 * @brief Answer a STORAGE_PATH_SPACE request.
 *
 * The count is the one `sd_info` and `fs_info` print, taken in this step; the
 * volume is probed as a path call probes it. KODE_DENIED is a @p path that is
 * not a volume's root, KODE_ERROR a volume that will not mount or be counted.
 *
 * @param who  The requester, for the refusal of a request with no asker.
 * @param op   storage_path_op_t, for that refusal.
 * @param path The virtual path asked about.
 */
static void answer_path_space(QActive *who, uint8_t op, const char *path)
{
    kdrv_medium_t const medium = kdrv_storage_medium_of(path);
    uint64_t            total  = 0U;
    uint64_t            freeb  = 0U;
    kode_status_t       rc     = KODE_DENIED;

    if ( path_is_volume_root(path) )
    {
        rc = KODE_ERROR;
        if ( (NULL != kdrv_storage_probe(medium))
            && (KODE_OK == kdrv_storage_usage(medium, &total, &freeb)) )
        {
            rc = KODE_OK;
        }
        else
        {
            total = 0U;
            freeb = 0U;
        }
    }
    post_space_rsp(who, op, rc, kb_of(total), kb_of(freeb));
}

/**
 * @brief Answer a STORAGE_PATH_STAT request.
 *
 * "Not there" is KODE_OK with `exists` false; KODE_ERROR is a volume that
 * will not mount, and KODE_DENIED a malformed path or one naming no volume.
 */
static void answer_path_stat(QActive *who, uint8_t op, const char *path)
{
    kdrv_stat_t   st = { .exists = false, .is_dir = false, .size = 0U };
    kode_status_t rc = kdrv_storage_stat(path, &st);

    post_path_rsp(who, op, rc, st.exists, st.is_dir, st.size);
}

/**
 * @brief Warn that the card is about to be changed, naming the verb and the
 *        path.
 *
 * Called before every kdrv call that might change the card at a path someone
 * gave, even if it then refuses: on counterfeit cards one failed write leaves
 * every later open on /sdcard reading length 0, and the log must say a write
 * was tried. A spare line is cheap. Keep it here, in the card's owner, not in
 * the driver or the console: writes nobody typed (`install dst=app`) pass
 * through here too. The data folders and the apps' copies, which kodeOS places
 * itself, call warn_if_unproven_card() instead, and so do the changes the file
 * calls ask for, through warn_change().
 *
 * @param verb What is about to be attempted, as an operator would name it -
 *             "mkdir", "rm", "mv", "write". It goes on the wire verbatim, so
 *             it is a literal at every call site and never a path.
 * @param path The path about to be changed. Warned about only when it names
 *             the card.
 */
static void warn_if_card(const char *verb, const char *path)
{
    if ( kdrv_storage_medium_of(path) == KDRV_MEDIUM_SD )
    {
        KLOG_W(TAG, "%s on the card: %s", verb, path);
    }
}

/**
 * @brief warn_if_card() for a change kodeOS makes on the card by its own
 *        choice: said only when the card has not proved it takes a write.
 *
 * On a card that has, a data folder or an app's copy is where it belongs, and
 * a line for each would bury the log.
 *
 * @param verb As warn_if_card() takes it.
 * @param path As warn_if_card() takes it.
 */
static void warn_if_unproven_card(const char *verb, const char *path)
{
    if ( !kdrv_sd_took_write() )
    {
        warn_if_card(verb, path);
    }
}

/**
 * @brief The card's warning for the request in hand, as its asker calls for.
 *
 * A request made through kode_sys's file calls - an Active Object's ask or an
 * app task's wait - is a change kodeOS or an app chose, like a data folder:
 * the launcher saves its list in some twenty writes. It is said only while the
 * card has not proved it takes a write. A console verb is said every time.
 * Reads the requester reply_set() noted, so it is called before reply_clear().
 *
 * @param verb As warn_if_card() takes it.
 * @param path As warn_if_card() takes it.
 */
static void warn_change(const char *verb, const char *path)
{
    if ( (NULL != s_ask_who) || (NULL != s_waiter) )
    {
        warn_if_unproven_card(verb, path);
    }
    else
    {
        warn_if_card(verb, path);
    }
}

/**
 * @brief Answer a STORAGE_PATH_MKDIR request.
 *
 * One level: kdrv_storage_mkdir() itself has no `-p`, and neither does this -
 * a missing parent comes back as KODE_ERROR unchanged, not silently repaired.
 * A name already taken is answered as KODE_EXISTS and not said as a failure:
 * a folder that is there is what the asker wanted, and the console says
 * `exists` itself.
 */
static void answer_path_mkdir(QActive *who, uint8_t op, const char *path)
{
    warn_change("mkdir", path);
    kode_status_t const rc = kdrv_storage_mkdir(path);
    if ( (KODE_OK != rc) && (KODE_EXISTS != rc) )
    {
        KLOG_W(TAG, "mkdir '%s' failed", path);
    }
    /* `exists` here says whether the volume mounted: kdrv_storage_mkdir()
     * gives the same KODE_ERROR for a dead mount and a missing parent, and
     * path_answer() needs it to answer `volume` or `noparent`. */
    bool const mounted = kdrv_storage_mounted(kdrv_storage_medium_of(path));
    post_path_rsp(who, op, rc, mounted, false, 0U);
}

/**
 * @brief Answer a STORAGE_PATH_UNLINK request.
 *
 * The console's STAT phase has already said @p path is a file, but
 * kdrv_storage_unlink() checks again for callers that skip it.
 * warn_change() fires first, whether or not the delete reaches remove().
 */
static void answer_path_unlink(QActive *who, uint8_t op, const char *path)
{
    warn_change("rm", path);
    kode_status_t const rc = kdrv_storage_unlink(path);
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "rm '%s' failed", path);
    }
    post_path_rsp(who, op, rc, false, false, 0U);
}

/**
 * @brief Answer a STORAGE_PATH_RMDIR request.
 *
 * The console's STAT phase has said @p path is a directory; what can still
 * fail is rmdir() refusing a non-empty one.
 */
static void answer_path_rmdir(QActive *who, uint8_t op, const char *path)
{
    warn_change("rmdir", path);
    kode_status_t const rc = kdrv_storage_rmdir(path);
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "rmdir '%s' failed", path);
    }
    /* `exists` says whether the volume mounted, as in answer_path_mkdir():
     * path_answer() answers `volume` or `notempty` from it. */
    bool const mounted = kdrv_storage_mounted(kdrv_storage_medium_of(path));
    post_path_rsp(who, op, rc, mounted, false, 0U);
}

/**
 * @brief Answer a STORAGE_PATH_DELETE request: whichever of a file or an empty
 *        directory is at @p path goes, in one step.
 */
static void answer_path_delete(Storage const * const me, QActive *who, uint8_t op,
                               const char *path)
{
    kdrv_stat_t   st = { .exists = false, .is_dir = false, .size = 0U };
    kode_status_t rc;

    if ( busy(me) )
    {
        KLOG_W(TAG, "a transfer is already in flight; delete of '%s' refused",
               path);
        post_path_rsp(who, op, KODE_DENIED, false, false, 0U);
        return;
    }
    rc = kdrv_storage_stat(path, &st);
    if ( KODE_OK != rc )
    {
        post_path_rsp(who, op, rc, false, false, 0U);
    }
    else if ( st.exists && st.is_dir )
    {
        answer_path_rmdir(who, op, path);
    }
    else
    {
        answer_path_unlink(who, op, path);
    }
}

/**
 * @brief Whether @p src is the reason a pair op's KODE_ERROR just fired.
 *
 * kdrv_storage_rename() and kdrv_storage_copy_open() give one KODE_ERROR for
 * a dead source volume, a missing source and a destination that will not
 * open. A stat of @p src returning KODE_OK with `exists` false singles out the
 * missing source, the usual typo. One synchronous call in the same step.
 */
static bool pair_src_missing(const char *src)
{
    kdrv_stat_t st = { .exists = false, .is_dir = false, .size = 0U };
    return (kdrv_storage_stat(src, &st) == KODE_OK) && !st.exists;
}

/**
 * @brief Answer a STORAGE_PAIR_REQ_SIG move.
 *
 * warn_change() fires on @p dst before the rename, even one about to be
 * refused for crossing volumes. On a KODE_ERROR, `exists` in the response says
 * whether pair_src_missing() found the source missing.
 */
static void answer_pair_move(QActive *who, uint8_t op, const char *src,
                             const char *dst)
{
    warn_change("mv", dst);
    kode_status_t const rc = kdrv_storage_rename(src, dst);
    bool                src_missing = false;
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "mv '%s' -> '%s' failed", src, dst);
        if ( KODE_ERROR == rc )
        {
            src_missing = pair_src_missing(src);
        }
    }
    post_path_rsp(who, op, rc, src_missing, false, 0U);
}

/**
 * @brief Answer a STORAGE_PAIR_REPLACE: put @p src on @p dst, which may be taken.
 *
 * FatFs f_rename() will not overwrite, so a taken name is moved aside to
 * `<dst>.bak`, @p src is put on it and the backup unlinked, as
 * answer_text_line_write() does for a rewrite; a step that fails puts the
 * original back. One dispatch step, one answer. A reset between the two
 * renames leaves the name free, the original as `<dst>.bak` and @p src where it
 * was: the next replacement of the name puts its copy there and removes that
 * backup. A `<dst>.bak` that is there is removed, and said. On the card it is
 * said only while the card has not proved it takes a write, whoever asks.
 */
static void answer_pair_replace(QActive *who, uint8_t op, const char *src,
                                const char *dst)
{
    char          bak[KODE_PATH_MAX];
    kdrv_stat_t   st   = { .exists = false, .is_dir = false, .size = 0U };
    kode_status_t rc;

    warn_if_unproven_card("replace", dst);
    int const wrote = snprintf(bak, sizeof(bak), "%s" STORAGE_REPLACE_BAK, dst);
    if ( (0 > wrote) || ((size_t)wrote >= sizeof(bak)) )
    {
        KLOG_W(TAG, "replace '%s': no room for a backup name", dst);
        post_path_rsp(who, op, KODE_DENIED, false, false, 0U);
        return;
    }
    if ( (kdrv_storage_stat(dst, &st) != KODE_OK) || !st.exists )
    {
        /* The name is free (or the volume is not there, which the rename
         * says): the one rename is the whole replacement. */
        rc = kdrv_storage_rename(src, dst);
        if ( KODE_OK != rc )
        {
            KLOG_W(TAG, "replace '%s' -> '%s' failed", src, dst);
        }
        else if ( kdrv_storage_unlink(bak) == KODE_OK )
        {
            KLOG_N(TAG, "replace '%s': '%s' was there and is removed", dst, bak);
        }
        else
        {
            /* no backup in the way: the usual case */
        }
        post_path_rsp(who, op, rc, false, false, 0U);
        return;
    }
    if ( st.is_dir )
    {
        KLOG_W(TAG, "replace '%s': a folder is on the name", dst);
        post_path_rsp(who, op, KODE_DENIED, false, false, 0U);
        return;
    }
    if ( kdrv_storage_unlink(bak) == KODE_OK )
    {
        KLOG_N(TAG, "replace '%s': '%s' was there and is removed", dst, bak);
    }
    rc = kdrv_storage_rename(dst, bak);
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "replace '%s': could not move the file there aside", dst);
        post_path_rsp(who, op, KODE_ERROR, false, false, 0U);
        return;
    }
    rc = kdrv_storage_rename(src, dst);
    if ( KODE_OK != rc )
    {
        if ( kdrv_storage_rename(bak, dst) == KODE_OK )
        {
            KLOG_W(TAG, "replace '%s' -> '%s' failed; the file there is put back",
                   src, dst);
        }
        else
        {
            KLOG_E(TAG, "replace '%s' failed and the file there would not go "
                        "back: it stays as '%s', the copy as '%s'", dst, bak, src);
        }
        post_path_rsp(who, op, KODE_ERROR, false, false, 0U);
        return;
    }
    if ( kdrv_storage_unlink(bak) != KODE_OK )
    {
        KLOG_W(TAG, "replace '%s' done, backup '%s' left behind", dst, bak);
    }
    post_path_rsp(who, op, KODE_OK, false, false, 0U);
}

/* ---- cp -------------------------------------------------------------------
 * The only thing in kodeOS that holds a reader and a writer at once. One
 * 32 KB chunk per dispatch step with a QTimeEvt between, so AO_Gui, AO_Radio
 * and AO_Net below this AO keep the CPU. One answer, at the end: a caller's
 * deadline must cover the whole transfer (KCLI_CP_TIMEOUT_MS in console_ao.c).
 */

/**
 * @brief End the copy: hand the buffer back, keep or remove the destination,
 *        and tell whoever asked.
 *
 * @param st KODE_OK when every step succeeded and the source ran out.
 *           Anything else removes the destination.
 *
 * A failed close (what fclose() said about the destination) overrides
 * KODE_OK: bytes the card refused at the flush were never copied.
 */
static void copy_finish(Storage * const me, kode_status_t st)
{
    (void)QTimeEvt_disarm(&me->p_pacer);

    kode_status_t const closed = kdrv_storage_copy_end(KODE_OK == st);
    if ( (KODE_OK == st) && (KODE_OK != closed) )
    {
        st = closed;
    }

    if ( KODE_OK != st )
    {
        KLOG_W(TAG, "cp '%s' -> '%s' failed at %lu of %lu bytes",
               me->p_src, me->p_dst, (unsigned long)me->p_done,
               (unsigned long)me->p_size);
    }
    else
    {
        KLOG_D(TAG, "cp '%s' -> '%s': %lu bytes",
               me->p_src, me->p_dst, (unsigned long)me->p_done);
    }

    me->lent[me->p_idx] = false;
    QActive * const who = me->p_who;
    me->p_who = NULL;
    post_path_rsp(who, (uint8_t)STORAGE_PAIR_COPY, st, false, false, 0U);
}

/** @brief Carry one chunk across and arm the next, or finish. */
static void copy_step(Storage * const me)
{
    if ( NULL == me->p_who )
    {
        return;                       /* nothing copying; a stale tick */
    }

    size_t              done = 0U;
    kode_status_t const rc   =
        kdrv_storage_copy_step(me->buf[me->p_idx], (size_t)STORAGE_CHUNK,
                               &done);
    if ( KODE_OK != rc )
    {
        copy_finish(me, rc);
        return;
    }
    if ( 0U == done )
    {
        /* The source ran out - kdrv_storage_read()'s own end-of-file signal,
         * a successful step that moved nothing, carried up unchanged. */
        copy_finish(me, KODE_OK);
        return;
    }

    me->p_done += (uint32_t)done;
    QTimeEvt_armX(&me->p_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/**
 * @brief Answer a STORAGE_PAIR_REQ_SIG copy.
 *
 * No STAT phase: kdrv_storage_copy_open() refuses a missing source, a
 * destination that will not open and a copy onto itself. warn_if_card() fires
 * on @p dst only. A NULL @p who is refused first: p_who is also the flag that
 * a copy is running, and a copy without it would hold both handles for good.
 * On a KODE_ERROR, `exists` says whether pair_src_missing() found the source missing.
 */
static void answer_pair_copy(Storage * const me, QActive *who, uint8_t op,
                             const char *src, const char *dst)
{
    if ( NULL == who )
    {
        KLOG_W(TAG, "cp '%s' -> '%s' has nobody to answer; refused",
              src, dst);
        /* A blocked task asleep on this is told, which post_path_rsp() does;
         * with no task it does nothing. `cp` is never served to a task, for
         * the reason above. The facade's rename asks for MOVE instead. */
        post_path_rsp(NULL, op, KODE_DENIED, false, false, 0U);
        return;
    }

    warn_if_card("cp", dst);

    if ( busy(me) )
    {
        KLOG_W(TAG, "a transfer is already in flight; cp of '%s' refused", src);
        post_path_rsp(who, op, KODE_DENIED, false, false, 0U);
        return;
    }

    uint8_t const idx = free_buf(me);
    if ( STORAGE_BUFS <= idx )
    {
        /* Unreachable while busy() is false, but said, in case a future
         * buffer holder forgets to join busy(). */
        KLOG_W(TAG, "both buffers are out on loan; cp of '%s' refused", src);
        post_path_rsp(who, op, KODE_DENIED, false, false, 0U);
        return;
    }

    uint32_t            size = 0U;
    kode_status_t const rc   = kdrv_storage_copy_open(src, dst, &size);
    if ( KODE_OK != rc )
    {
        bool src_missing = false;
        if ( KODE_ERROR == rc )
        {
            src_missing = pair_src_missing(src);
        }
        KLOG_W(TAG, "cp '%s' -> '%s' could not start", src, dst);
        post_path_rsp(who, op, rc, src_missing, false, 0U);
        return;
    }

    me->lent[idx] = true;
    me->p_who     = who;
    me->p_idx     = idx;
    me->p_size    = size;
    me->p_done    = 0U;
    (void)snprintf(me->p_src, sizeof(me->p_src), "%s", src);
    (void)snprintf(me->p_dst, sizeof(me->p_dst), "%s", dst);

    /* The first chunk runs in this step, the rest on the pacer. */
    copy_step(me);
}

/**
 * @brief Answer a STORAGE_TEXT_REQ_SIG.
 *
 * One round trip: KODE_FS_TEXT_MAX bounds a `write` to about a hundred bytes.
 * A failed write calls kdrv_storage_discard(): a truncating create leaves no
 * file, an append keeps what it managed to add, and a write over the start
 * keeps the file. busy() comes first: closing here closes both handles and
 * would end another transfer's read.
 */
static void answer_text_write(Storage * const me, const StorageTextEvt *q)
{
    /* `data` when the requester had more bytes than the event carries,
     * `text` otherwise (see StorageTextEvt.data); `len` counts both. */
    const char   *bytes = q->text;
    kode_status_t rc;

    if ( NULL != q->data )
    {
        bytes = (const char *)q->data;
    }
    if ( busy(me) )
    {
        KLOG_W(TAG, "a transfer is already in flight; write '%s' refused",
              q->path);
        post_path_rsp(q->who, (uint8_t)STORAGE_PATH_WRITE, KODE_DENIED, false, false, 0U);
        return;
    }

    warn_change("write", q->path);
    /* Before the write: it may be what mounts the card, and the pass over the
     * card's root runs at the end of this event. */
    (void)snprintf(me->by_path, sizeof(me->by_path), "%s", q->path);
    if ( q->over )
    {
        rc = kdrv_storage_over_path(q->path);
    }
    else
    {
        rc = kdrv_storage_create_path(q->path, q->append);
    }

    if ( KODE_OK == rc )
    {
        rc = kdrv_storage_write(bytes, (size_t)q->len);
        if ( KODE_OK != rc )
        {
            KLOG_W(TAG, "write '%s' failed", q->path);
            kdrv_storage_discard();
        }
        else
        {
            /* The close is checked: fclose() is where buffered bytes meet the
             * card, and an unlanded `write` must not answer `>ok`. */
            rc = kdrv_storage_close();
            if ( KODE_OK != rc )
            {
                /* Said, not undone: an append may sit on a file that held good
                 * data, so the file is not removed. */
                KLOG_W(TAG, "write '%s' did not land", q->path);
            }
        }
    }
    else
    {
        KLOG_W(TAG, "write '%s' could not open", q->path);
    }
    post_path_rsp(q->who, (uint8_t)STORAGE_PATH_WRITE, rc, false, false, 0U);
}

/**
 * @brief Answer a STORAGE_TEXT_REQ_SIG whose `line` names one line to
 *        replace, rather than the whole file.
 *
 * Read the file into buf[0], rebuild it with one line swapped into buf[1],
 * write it to `<path>.tmp`, then rename <path> -> .bak, .tmp -> <path>, and
 * unlink .bak. FatFs f_rename() will not overwrite, and a complete file exists
 * at every instant; on failure the original is put back. A leftover .tmp or
 * .bak from a reset is not swept. One dispatch step, at most 32 KB each way.
 *
 * @param line 1-based. Zero never reaches here - handle_text_req() below is
 *             what tells the two shapes of a STORAGE_TEXT_REQ_SIG apart.
 */
static void answer_text_line_write(Storage * const me, QActive *who,
                                   const char *path, const char *text,
                                   uint16_t len, uint16_t line)
{
    if ( busy(me) )
    {
        KLOG_W(TAG, "a transfer is already in flight; write '%s' refused",
              path);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_DENIED,
                      false, false, 0U);
        return;
    }

    warn_if_card("write", path);

    uint32_t      size = 0U;
    kode_status_t rc   = kdrv_storage_open_path(path, &size);
    if ( KODE_OK != rc )
    {
        /* KODE_DENIED with size 0 on a file that is there is an empty
         * file: answered as `noline`, like a line past the end. A
         * malformed path (a name FAT will not take among them) or one
         * naming no volume stays a bad path. */
        kdrv_stat_t st = { .exists = false, .is_dir = false, .size = 0U };
        if ( (KODE_DENIED == rc) && (0U == size)
            && (kdrv_storage_stat(path, &st) == KODE_OK) && st.exists
            && !st.is_dir )
        {
            KLOG_W(TAG, "write '%s' line=%u: file is empty, no line to "
                        "replace", path, (unsigned)line);
            post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_DENIED,
                          true, false, 0U);
            return;
        }
        KLOG_W(TAG, "write '%s' line=%u: cannot open", path, (unsigned)line);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, rc, false,
                      false, 0U);
        return;
    }

    if ( (uint32_t)STORAGE_CHUNK < size )
    {
        (void)kdrv_storage_close();
        KLOG_W(TAG, "write '%s' line=%u: %lu bytes is over the %u KB line "
                    "edit ceiling; use file_get, edit, file_put",
              path, (unsigned)line, (unsigned long)size,
              (unsigned)((uint32_t)STORAGE_CHUNK / 1024U));
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE,
                      KODE_NO_RESOURCES, false, false, size);
        return;
    }

    size_t got = 0U;
    rc = kdrv_storage_read(me->buf[0], (size_t)STORAGE_CHUNK, &got);
    (void)kdrv_storage_close();
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "write '%s' line=%u: read failed", path, (unsigned)line);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, rc, false,
                      false, 0U);
        return;
    }

    /* Rebuild into buf[1], swapping @p text for line @p line. Split on
     * '\n' alone, as cat_step() does, and keep whether the last line
     * had a trailing '\n': no other byte of the file may change. */
    const char *const src      = (const char *)me->buf[0];
    char       *const dst      = (char *)me->buf[1];
    size_t            dst_used = 0U;
    size_t            src_pos  = 0U;
    uint16_t          cur_line = 0U;
    bool              found    = false;

    while ( src_pos < got )
    {
        size_t const       left = got - src_pos;
        const void *const  nl   = memchr(&src[src_pos], '\n', left);
        size_t             seg_len;
        bool               has_nl;

        if ( NULL != nl )
        {
            seg_len = (size_t)((const char *)nl - &src[src_pos]);
            has_nl  = true;
        }
        else
        {
            seg_len = left;
            has_nl  = false;
        }
        ++cur_line;

        const char *put     = &src[src_pos];
        size_t      put_len = seg_len;
        if ( cur_line == line )
        {
            put     = text;
            put_len = (size_t)len;
            found   = true;
        }

        /* A longer replacement can push the rebuilt file past buf[1]
         * (STORAGE_CHUNK): rewrite what fits whole, or refuse, never half. */
        size_t need = put_len;
        if ( has_nl )
        {
            need += 1U;
        }
        if ( (dst_used + need) > (size_t)STORAGE_CHUNK )
        {
            KLOG_W(TAG, "write '%s' line=%u: the replacement makes '%s' too "
                        "large to rewrite in place",
                  path, (unsigned)line, path);
            post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE,
                          KODE_NO_RESOURCES, false, false, 0U);
            return;
        }
        (void)memcpy(&dst[dst_used], put, put_len);
        dst_used += put_len;
        if ( has_nl )
        {
            dst[dst_used] = '\n';
            ++dst_used;
        }

        src_pos += seg_len;
        if ( has_nl )
        {
            ++src_pos;
        }
    }

    if ( !found )
    {
        /* `exists` true says @p line named no line in the file, unlike the
         * busy refusal above; `size` carries the line count found. */
        const char *plural = "s";
        if ( 1U == cur_line )
        {
            plural = "";
        }
        KLOG_W(TAG, "write '%s': line=%u is past the end (%u line%s)",
              path, (unsigned)line, (unsigned)cur_line, plural);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_DENIED,
                      true, false, (uint32_t)cur_line);
        return;
    }

    /* The temporary is @p path with ".tmp" appended: same directory, same
     * volume, since kdrv_storage_rename() refuses a crossing. */
    char      tmp_path[KODE_PATH_MAX];
    int const wrote = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if ( (0 > wrote) || ((size_t)wrote >= sizeof(tmp_path)) )
    {
        KLOG_W(TAG, "write '%s' line=%u: no room for a temporary name",
              path, (unsigned)line);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_DENIED,
                      false, false, 0U);
        return;
    }

    rc = kdrv_storage_create_path(tmp_path, false);
    if ( KODE_OK == rc )
    {
        rc = kdrv_storage_write(dst, dst_used);
        if ( KODE_OK == rc )
        {
            /* Checked: fclose() is where buffered bytes meet the card, and the
             * original must not be replaced on a write that did not land. */
            rc = kdrv_storage_close();
        }
        if ( KODE_OK != rc )
        {
            /* The temporary was a truncating create, so discard() removes it
             * whole. */
            kdrv_storage_discard();
        }
    }

    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "write '%s' line=%u: could not stage the rewrite",
              path, (unsigned)line);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, rc, false,
                      false, 0U);
        return;
    }

    /* The backup name for step 1 of the dance, same construction as the
     * temporary above and on the same volume for the same reason. */
    char      bak_path[KODE_PATH_MAX];
    int const bwrote = snprintf(bak_path, sizeof(bak_path), "%s.bak", path);
    if ( (0 > bwrote) || ((size_t)bwrote >= sizeof(bak_path)) )
    {
        KLOG_W(TAG, "write '%s' line=%u: no room for a backup name",
              path, (unsigned)line);
        (void)kdrv_storage_unlink(tmp_path);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_DENIED,
                      false, false, 0U);
        return;
    }

    /* Step 1: move the original aside; FatFs accepts it, the target is
     * absent. On failure the original is untouched; drop the temporary. */
    rc = kdrv_storage_rename(path, bak_path);
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "write '%s' line=%u: could not move the original aside",
              path, (unsigned)line);
        (void)kdrv_storage_unlink(tmp_path);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_IO_ERROR,
                      false, false, 0U);
        return;
    }

    /* Step 2: put the rewrite in place. On failure roll `<path>.bak` back
     * to @p path and drop the temporary. */
    rc = kdrv_storage_rename(tmp_path, path);
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "write '%s' line=%u: could not put the rewrite in place",
              path, (unsigned)line);
        (void)kdrv_storage_rename(bak_path, path);
        (void)kdrv_storage_unlink(tmp_path);
        post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_IO_ERROR,
                      false, false, 0U);
        return;
    }

    /* Step 3: the rewrite is in place. A backup that will not go is
     * logged, not reported as a failure. */
    if ( kdrv_storage_unlink(bak_path) != KODE_OK )
    {
        KLOG_W(TAG, "write '%s' line=%u: rewrite done, backup '%s' left behind",
              path, (unsigned)line, bak_path);
    }

    post_path_rsp(who, (uint8_t)STORAGE_PATH_WRITE_LINE, KODE_OK, false,
                  false, 0U);
}

/**
 * @brief Dispatch one StorageTextEvt: a whole-file write when `line` is
 *        zero, a one-line replace otherwise.
 */
static void handle_text_req(Storage * const me, const StorageTextEvt *q)
{
    reply_set(q->wait, q->gen, q->who, q->rsp, NULL);

    if ( 0U == q->line )
    {
        answer_text_write(me, q);
    }
    else
    {
        answer_text_line_write(me, q->who, q->path, q->text, q->len,
                               q->line);
    }

    reply_clear();
}

/** @brief Post one line of a `cat`. Bounded, never asserts. */
static void post_cat_line(QActive *who, const char *text, size_t len)
{
    if ( NULL == who )
    {
        return;
    }
    Q_ASSERT(NULL == s_ask_who);   /* an ask in hand is answered by its funnel, once */
    StorageLineEvt *ev = Q_NEW_X(StorageLineEvt, 0U, STORAGE_LINE_SIG);
    if ( NULL == ev )
    {
        KLOG_E(TAG, "out of events; a cat line is lost");
        return;
    }
    (void)memcpy(ev->text, text, len);
    ev->text[len] = '\0';
    ev->rc  = (uint8_t)KODE_OK;
    ev->eof = false;
    QACTIVE_POST(who, &ev->super, NULL);
}

/**
 * @brief Close a `cat`: the terminator posted to @p who, or the blocked task
 *        that asked woken with @p rc. Bounded, never asserts.
 *
 * Every early refusal in do_path_cat() comes through here; a blocked task's
 * successful `cat` is answered in do_path_cat() itself.
 */
static void post_cat_end(QActive *who, kode_status_t rc)
{
    if ( NULL != s_ask_rsp )
    {
        file_ask_answer(rc, NULL);   /* a refused read writes nothing */
        return;
    }
    if ( NULL != s_waiter )
    {
        wake_waiter(s_waiter, s_waiter_gen, rc, false, false, 0U);
        return;
    }
    if ( NULL == who )
    {
        return;
    }
    Q_ASSERT(NULL == s_ask_who);   /* an ask in hand is answered by its funnel, once */
    StorageLineEvt *ev = Q_NEW_X(StorageLineEvt, 0U, STORAGE_LINE_SIG);
    if ( NULL == ev )
    {
        KLOG_E(TAG, "out of events; a cat terminator is lost");
        return;
    }
    ev->text[0] = '\0';
    ev->rc  = (uint8_t)rc;
    ev->eof = true;
    QACTIVE_POST(who, &ev->super, NULL);
}

/**
 * @brief Post one line of a `cat`, cut to KODE_FS_CAT_LINE_MAX-1 bytes and
 *        said so in the log when the file's own line was longer.
 *
 * @param text The line as do_path_cat() found it, `\n` not included - this
 *             only ever cuts on byte count, never looks for one itself.
 */
static void emit_cat_line(QActive *who, const char *path, const char *text,
                          size_t len)
{
    size_t use = len;
    bool   cut = false;

    if ( (size_t)KODE_FS_CAT_LINE_MAX <= use )
    {
        use = (size_t)KODE_FS_CAT_LINE_MAX - 1U;
        cut = true;
    }
    post_cat_line(who, text, use);
    if ( cut )
    {
        KLOG_W(TAG, "cat: '%s' has a line longer than %u chars; cut",
              path, (unsigned)((size_t)KODE_FS_CAT_LINE_MAX - 1U));
    }
}

/**
 * @brief Walk the buffer one STORAGE_PATH_CAT already read, one batch of
 *        lines at a time, and either re-arm c_pacer for the rest or close
 *        the round.
 *
 * Runs inline from do_path_cat() for the first batch, then once per
 * STORAGE_CAT_NEXT_SIG, so AO_Gui, AO_Radio and AO_Net below get the CPU.
 * Splits on '\n' alone: CRLF is not translated, a '\r' stays in the record.
 */
static void cat_step(Storage * const me)
{
    const char *const buf     = (const char *)me->buf[me->c_idx];
    uint32_t          emitted = 0U;

    while ( (me->c_pos < me->c_got)
           && ((uint32_t)STORAGE_CAT_LINES_PER_STEP > emitted) )
    {
        size_t const start = me->c_pos;
        size_t const left  = me->c_got - start;
        const void  *nl    = memchr(&buf[start], '\n', left);
        size_t       len;

        if ( NULL != nl )
        {
            len       = (size_t)((const char *)nl - &buf[start]);
            me->c_pos = start + len + 1U;
        }
        else
        {
            /* The buffer stopped mid-line - either the file itself ends
             * there with no trailing newline, or `max` did. Either way
             * there is text to show, and it goes out like any other line. */
            len       = left;
            me->c_pos = me->c_got;
        }
        emit_cat_line(me->c_who, me->c_path, &buf[start], len);
        ++emitted;
    }

    if ( me->c_pos < me->c_got )
    {
        QTimeEvt_armX(&me->c_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }

    if ( ((size_t)me->c_want <= me->c_got) && ((size_t)me->c_size > me->c_got) )
    {
        KLOG_W(TAG, "cat: '%s' stopped at %lu of %lu bytes (max=%lu)",
              me->c_path, (unsigned long)me->c_got, (unsigned long)me->c_size,
              (unsigned long)me->c_max);
    }

    me->lent[me->c_idx] = false;
    QActive * const who = me->c_who;
    me->c_who = NULL;
    post_cat_end(who, KODE_OK);
}

/**
 * @brief Whether @p path is a file that is there and zero bytes long.
 *
 * kdrv_storage_open_path() answers such a file KODE_DENIED, as it answers a
 * bad path or a handle already open; asking the volume tells them apart.
 *
 * @param path Absolute, virtual: "/storage/..." or "/sdcard/...".
 * @return true for an empty file; false for anything else or no answer.
 */
static bool path_is_empty_file(const char *path)
{
    kdrv_stat_t st    = { 0 };
    bool        empty = false;

    if ( KODE_OK == kdrv_storage_stat(path, &st) )
    {
        empty = st.exists && !st.is_dir && (0U == st.size);
    }
    return empty;
}

/**
 * @brief Answer a STORAGE_PATH_CAT request.
 *
 * Opens, reads once (at most KODE_FS_CAT_MAX_CEIL, one buffer) and closes in
 * this dispatch step; cat_step() then paces the lines out. @p offset moves the
 * reader before the read, so a blocked task can walk a file in slices; the
 * console's CAT passes 0. Failures here are logged and told to the asker.
 */
static void do_path_cat(Storage * const me, QActive *who, const char *path,
                        uint32_t offset, uint32_t max)
{
    if ( busy(me) )
    {
        /* Any transfer: the read below ends with kdrv_storage_close(), which
         * closes the writer too. A second cat is covered by c_who. */
        KLOG_W(TAG, "a transfer is already in flight; cat of '%s' refused",
               path);
        post_cat_end(who, KODE_DENIED);
        return;
    }

    uint32_t      size = 0U;
    kode_status_t rc   = kdrv_storage_open_path(path, &size);
    bool          open = (KODE_OK == rc);

    if ( (KODE_DENIED == rc) && path_is_empty_file(path) )
    {
        /* kdrv_storage_open_path() refuses an empty file with the status a
         * busy store answers too. kode_sys.h promises `got` below `cap` at
         * the end of the file, so an empty one reads as zero bytes. */
        rc = KODE_OK;
    }
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "cat: cannot open '%s'", path);
        post_cat_end(who, rc);
        return;
    }

    uint8_t const idx = free_buf(me);
    if ( STORAGE_BUFS <= idx )
    {
        KLOG_W(TAG, "both buffers are out on loan; cat of '%s' refused", path);
        if ( open )
        {
            (void)kdrv_storage_close();
        }
        post_cat_end(who, KODE_DENIED);
        return;
    }

    uint32_t want = max;
    if ( (uint32_t)STORAGE_CHUNK < want )
    {
        want = (uint32_t)STORAGE_CHUNK;
    }

    size_t got = 0U;
    rc = KODE_OK;
    if ( open )
    {
        if ( 0U < offset )
        {
            rc = kdrv_storage_seek(offset);
        }
        if ( KODE_OK == rc )
        {
            rc = kdrv_storage_read(me->buf[idx], (size_t)want, &got);
        }
        (void)kdrv_storage_close();
    }

    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "cat: read of '%s' failed", path);
        post_cat_end(who, rc);
        return;
    }

    if ( NULL != s_ask_rsp )
    {
        /* The asker's lent buffer, written here, in this step, before the
         * answer and never after: `want` is at most its room. */
        if ( 0U < got )
        {
            (void)memcpy(s_ask_buf, me->buf[idx], got);
        }
        s_ask_rsp->got = (uint32_t)got;
        file_ask_answer(KODE_OK, NULL);
        return;
    }
    if ( NULL != s_waiter )
    {
        /* A blocked task asked: the bytes go across raw, not split, cut or
         * NUL-terminated, up to its own ceiling, and the round ends here. */
        size_t take = got;
        if ( (size_t)s_waiter->cap < take )
        {
            take = (size_t)s_waiter->cap;
        }
        if ( 0U < take )
        {
            (void)memcpy(s_waiter->text, me->buf[idx], take);
        }
        s_waiter->got = (uint32_t)take;
        s_waiter->cut = (((uint64_t)offset + (uint64_t)take) < (uint64_t)size);
        if ( s_waiter->cut )
        {
            KLOG_D(TAG, "cat: '%s' handed back %lu of %lu bytes",
                   path, (unsigned long)take, (unsigned long)size);
        }
        wake_waiter(s_waiter, s_waiter_gen, KODE_OK, false, false, 0U);
        return;
    }

    /* Lent for the whole walk, so no read or card test takes the slot
     * while cat walks it; busy() covers the rest via c_who. */
    me->lent[idx] = true;
    me->c_who     = who;
    (void)snprintf(me->c_path, sizeof(me->c_path), "%s", path);
    me->c_idx  = idx;
    me->c_got  = got;
    me->c_pos  = 0U;
    me->c_size = size;
    me->c_want = want;
    me->c_max  = max;

    cat_step(me);
}

/**
 * @brief Answer a STORAGE_PATH_APPFILES request: make @p project's files
 *        folder where a new one goes, or name the medium of the one there.
 *
 * The medium is appdata_plan()'s for an empty files folder with
 * KFW_FL_DEST_AUTO: the folder that is there, else a card that took a write
 * at mount and has room, else the internal partition. Only a blocked task's
 * waiter has a shape for the answer; a request that names none is refused
 * as every path op is.
 *
 * @param me      The AO.
 * @param who     The requester, for the refusal of a request with no waiter.
 * @param op      storage_path_op_t, for that refusal.
 * @param project The app's project name.
 */
static void answer_path_appfiles(const Storage * const me, QActive *who,
                                 uint8_t op, const char *project)
{
    AppLoad const load   = { APP_TREE_FILES, 0U, 0U, KFW_FL_DEST_AUTO };
    AppDataPlan   plan   = { APPDATA_MEDIUM_FS, { false, 0U, 0U, 0U }, false,
                             false };
    AppDataMedium medium = APPDATA_MEDIUM_NONE;
    kode_status_t rc     = KODE_DENIED;
    char          folder[APPDATA_FOLDER_MAX];
    char          why[APPDATA_WHY_MAX];

    if ( NULL == s_waiter )
    {
        post_path_rsp(who, op, KODE_DENIED, false, false, 0U);
        return;
    }
    if ( busy(me) )
    {
        KLOG_W(TAG, "a transfer is in flight; the files folder of '%s' is not "
                    "made", project);
    }
    else if ( !app_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS,
                               APP_TREE_FILES, project) )
    {
        KLOG_W(TAG, "'%s' is not a name a files folder takes", project);
    }
    else if ( kdrv_storage_mount(KDRV_MEDIUM_FS) == NULL )
    {
        rc = KODE_ERROR;
        KLOG_W(TAG, "the internal partition would not mount; the files folder "
                    "of '%s' is not made", project);
    }
    else if ( !appdata_plan(project, &load, &plan, why, sizeof(why)) )
    {
        rc = KODE_NO_RESOURCES;
        KLOG_N(TAG, "the files folder of '%s' fits nowhere: %s", project, why);
    }
    else if ( !app_folder_path(folder, sizeof(folder), plan.medium,
                               APP_TREE_FILES, project) )
    {
        rc = KODE_ERROR;
    }
    else
    {
        warn_if_unproven_card("appfiles_make", folder);
        rc = appdata_put_make_tree(folder);
        if ( KODE_OK == rc )
        {
            rc = appdata_put_mkdir(folder);
        }
        if ( KODE_OK == rc )
        {
            medium = plan.medium;
            KLOG_D(TAG, "the files folder of '%s' is on the %s", project,
                   appdata_medium_name(medium));
        }
        else
        {
            KLOG_W(TAG, "the files folder of '%s' would not be made on the %s",
                   project, appdata_medium_name(plan.medium));
        }
    }
    s_waiter->medium = medium;
    wake_waiter(s_waiter, s_waiter_gen, rc, false, false, 0U);
}

/**
 * @brief Dispatch one StoragePathEvt by storage_path_op_t.
 *
 * The default case is unreachable today, but every request is answered, so a
 * corrupted or future op still gets a refusal.
 */
static void handle_path_req(Storage * const me, const StoragePathEvt *q)
{
    reply_set(q->wait, q->gen, q->who, q->rsp, q->buf);

    switch ( (storage_path_op_t)q->op )
    {
        case STORAGE_PATH_STAT: {
            answer_path_stat(q->who, q->op, q->path);
            break;
        }
        case STORAGE_PATH_LIST: {
            do_path_list(q->path, q->offset);
            break;
        }
        case STORAGE_PATH_CAT: {
            do_path_cat(me, q->who, q->path, q->offset, q->max);
            break;
        }
        case STORAGE_PATH_MKDIR: {
            answer_path_mkdir(q->who, q->op, q->path);
            break;
        }
        case STORAGE_PATH_UNLINK: {
            if ( busy(me) )
            {
                KLOG_W(TAG, "a transfer is already in flight; rm of '%s' "
                            "refused", q->path);
                post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
                break;
            }
            answer_path_unlink(q->who, q->op, q->path);
            break;
        }
        case STORAGE_PATH_RMDIR: {
            if ( busy(me) )
            {
                KLOG_W(TAG, "a transfer is already in flight; rmdir of '%s' "
                            "refused", q->path);
                post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
                break;
            }
            answer_path_rmdir(q->who, q->op, q->path);
            break;
        }
        case STORAGE_PATH_DELETE: {
            answer_path_delete(me, q->who, q->op, q->path);
            break;
        }
        case STORAGE_PATH_SPACE: {
            answer_path_space(q->who, q->op, q->path);
            break;
        }
        case STORAGE_PATH_APPFILES: {
            answer_path_appfiles(me, q->who, q->op, q->path);
            break;
        }
        default: {
            KLOG_W(TAG, "unknown path op %u", (unsigned)q->op);
            post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
            break;
        }
    }

    reply_clear();
}

/**
 * @brief Dispatch one StoragePairEvt by storage_pair_op_t.
 *
 * MOVE and REPLACE are renames answered in this step; COPY holds two handles
 * and answers many steps later. The default refuses, as in handle_path_req().
 */
static void handle_pair_req(Storage * const me, const StoragePairEvt *q)
{
    reply_set(q->wait, q->gen, q->who, q->rsp, NULL);

    switch ( (storage_pair_op_t)q->op )
    {
        case STORAGE_PAIR_MOVE: {
            if ( busy(me) )
            {
                KLOG_W(TAG, "a transfer is already in flight; mv of '%s' "
                            "refused", q->src);
                post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
                break;
            }
            answer_pair_move(q->who, q->op, q->src, q->dst);
            break;
        }
        case STORAGE_PAIR_REPLACE: {
            if ( busy(me) )
            {
                KLOG_W(TAG, "a transfer is already in flight; replace of '%s' "
                            "refused", q->dst);
                post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
                break;
            }
            answer_pair_replace(q->who, q->op, q->src, q->dst);
            break;
        }
        case STORAGE_PAIR_COPY: {
            answer_pair_copy(me, q->who, q->op, q->src, q->dst);
            break;
        }
        default: {
            KLOG_W(TAG, "unknown pair op %u", (unsigned)q->op);
            post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
            break;
        }
    }

    reply_clear();
}

/* ---- Receiving a file on the console --------------------------------------
 * `file_put`, on the console's receive protocol shared with AO_AppMgr. This
 * AO POSTS the five control signals to the console instead of publishing
 * them, so AO_Gui does not take the screen over with "Installing...".
 * Bytes arrive as RECV_DATA_SIG from AO_Log's reader task, at most
 * KODE_RECV_CHUNK each, and go straight to fwrite(); only the ack counts to a
 * chunk boundary. Built and verified for the cable; never tried over BLE.
 */

/* Posted, not published. Static, so they cannot fail to allocate:
 * AO_Console has no watchdog during a transfer, so a verdict must ALWAYS
 * be able to arrive. */
static const QEvt s_recv_ready_evt = QEVT_INITIALIZER(RECV_READY_SIG);
static const QEvt s_recv_ack_evt   = QEVT_INITIALIZER(RECV_ACK_SIG);
static const QEvt s_recv_done_evt  = QEVT_INITIALIZER(RECV_DONE_SIG);
static const QEvt s_recv_fail_evt  = QEVT_INITIALIZER(RECV_FAIL_SIG);
static const QEvt s_recv_stall_evt = QEVT_INITIALIZER(RECV_STALL_SIG);

/* Posted to AO_Log, and only ever an abort: a transfer that reached its
 * byte count has left raw mode already. */
static const QEvt s_raw_end_evt    = QEVT_INITIALIZER(CONSOLE_RAW_END_SIG);

/**
 * @brief Put the receive state back to "nothing is arriving".
 *
 * Disarms the deadline and clears @c r_who, which busy(), the stale-chunk
 * check and the idle timer's handler all read.
 */
static void recv_reset(Storage * const me)
{
    (void)QTimeEvt_disarm(&me->r_idle);
    me->r_who  = NULL;
    me->r_open = false;
}

/**
 * @brief Close a transfer: finish or discard the destination, then answer.
 *
 * @param ok      Every byte the host promised arrived, was written, and
 *                checksummed. False if anything at all refused along the way.
 * @param stalled Only meaningful when @p ok is false: distinguishes kcli
 *                error 6 (the host went quiet) from error 5 (everything else).
 *
 * A failed close turns success into failure. A failure removes the
 * destination (a truncating create): kdrv_storage_discard() while the file is
 * open, kdrv_storage_unlink() after a failed close, which forgets the name.
 */
static void recv_close(Storage * const me, bool ok, bool stalled)
{
    QActive * const who = me->r_who;

    if ( me->r_open )
    {
        if ( ok )
        {
            kode_status_t const closed = kdrv_storage_close();
            if ( KODE_OK != closed )
            {
                ok = false;
                KLOG_E(TAG, "file_put '%s' did not land: %lu bytes were "
                            "written and the close failed",
                       me->r_path, (unsigned long)me->r_wire);
                /* Do not claim the stub is removed: the unlink can fail on the
                 * same card. If it does, name the file for a delete by hand. */
                if ( kdrv_storage_unlink(me->r_path) != KODE_OK )
                {
                    KLOG_E(TAG, "file_put '%s': the stub could not be removed "
                                "either - delete it by hand", me->r_path);
                }
            }
        }
        else
        {
            kdrv_storage_discard();
        }
    }

    recv_reset(me);

    if ( NULL == who )
    {
        return;
    }
    if ( ok )
    {
        /* recv_reset() leaves the path and the count to report. */
        KLOG_D(TAG, "file_put '%s': %lu bytes", me->r_path,
               (unsigned long)me->r_wire);
        QACTIVE_POST(who, &s_recv_done_evt, &me->super);
    }
    else if ( stalled )
    {
        QACTIVE_POST(who, &s_recv_stall_evt, &me->super);
    }
    else
    {
        QACTIVE_POST(who, &s_recv_fail_evt, &me->super);
    }
}

/**
 * @brief Refuse a transfer that never started, answering @p who anyway.
 *
 * Every request is answered: the console hands its own watchdog over on
 * `>|ready`, so a silent refusal could leave the command in flight for good.
 */
static void recv_deny(QActive *who)
{
    if ( NULL != who )
    {
        QACTIVE_POST(who, &s_recv_fail_evt, NULL);
    }
}

/**
 * @brief Refuse a transfer because the one in flight outlasted its wait,
 *        answering @p who anyway.
 *
 * Its own signal, so the host is told `busy` and not that the bytes failed.
 */
static void recv_busy(QActive *who)
{
    static const QEvt busy_evt = QEVT_INITIALIZER(RECV_BUSY_SIG);

    if ( NULL != who )
    {
        QACTIVE_POST(who, &busy_evt, NULL);
    }
}

/**
 * @brief Start a transfer: arm the wire, then wait to be told it is armed.
 *
 * Nothing is opened before the arming: an arming that lands after slow work
 * cannot tell the command line's trailing newline from the payload's first byte.
 */
static void recv_begin(Storage * const me, const StorageRecvEvt *q)
{
    if ( NULL == q->who )
    {
        /* Refused, as in answer_pair_copy(): `r_who` is also the flag that a
         * transfer is running, and without it the writer and the console
         * would stay held until a reset. */
        KLOG_W(TAG, "file_put '%s' has nobody to answer; refused", q->path);
        return;
    }
    if ( busy(me) )
    {
        KLOG_W(TAG, "a transfer is already in flight; file_put of '%s' refused",
               q->path);
        recv_busy(q->who);
        return;
    }
    if ( 0U == q->size )
    {
        /* Unreachable from a prompt (the key spec refuses `size=0`), but a
         * zero-byte transfer would wait for a completion that never fires. */
        KLOG_W(TAG, "file_put '%s' of nothing; refused", q->path);
        recv_deny(q->who);
        return;
    }

    me->r_who      = q->who;
    me->r_total    = q->size;
    me->r_want     = q->crc32;
    me->r_crc      = KHAL_CRC32_INIT;
    me->r_wire     = 0U;
    me->r_owed_ack = 0U;
    me->r_ok       = true;
    me->r_open     = false;
    (void)snprintf(me->r_path, sizeof(me->r_path), "%s", q->path);

    ConsoleRawReqEvt *raw = Q_NEW_X(ConsoleRawReqEvt, 0U, CONSOLE_RAW_REQ_SIG);
    if ( NULL == raw )
    {
        KLOG_E(TAG, "file_put '%s' failed: out of events arming the console",
               me->r_path);
        recv_reset(me);
        recv_deny(q->who);
        return;
    }
    raw->size = q->size;
    raw->who  = &me->super;
    raw->src  = q->src;
    QACTIVE_POST(AO_Log, &raw->super, &me->super);

    QTimeEvt_armX(&me->r_idle, STORAGE_RECV_LONGSTOP_TICKS, 0U);
}

/**
 * @brief AO_Log has answered whether the wire is ours; open and say ready.
 *
 * The host waits for `>|ready`, so the destination is opened here, and one
 * that will not open is refused before the host hears anything; raw mode goes
 * straight back.
 */
static void recv_armed(Storage * const me, uint8_t status)
{
    if ( NULL == me->r_who )
    {
        /* A stale answer to a transfer that already ended - its own long-stop
         * fired, or a NULL-`who` request was refused before this arrived. */
        return;
    }
    if ( (uint8_t)KODE_OK != status )
    {
        /* AO_Log refused to arm, which today means raw mode was somehow
         * already on. Nothing is open and nothing was streamed. */
        KLOG_E(TAG, "file_put '%s' failed: the console would not go raw",
               me->r_path);
        recv_close(me, false, false);
        return;
    }

    warn_if_card("file_put", me->r_path);

    /* Truncating, never appending: `file_put` replaces what is at the path,
     * and recv_close()'s discard then removes the file whole. */
    if ( kdrv_storage_create_path(me->r_path, false) != KODE_OK )
    {
        KLOG_E(TAG, "file_put '%s' failed: the destination would not open",
               me->r_path);
        QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
        recv_close(me, false, false);
        return;
    }
    me->r_open = true;

    /* Tighten the long-stop to the real between-chunk deadline. rearm, not
     * armX - armX asserts on a timer that is already ticking (Q_REQUIRE 450
     * in qf_time.c), and this one always is by now. */
    (void)QTimeEvt_rearm(&me->r_idle, STORAGE_RECV_IDLE_TICKS);

    /* The host may start streaming. This is `>|ready`. */
    QACTIVE_POST(me->r_who, &s_recv_ready_evt, &me->super);
}

/**
 * @brief One piece of the arriving payload: check it, write it, ack it.
 *
 * A failed write stops the WRITING and nothing else: the host still owes the
 * full count, so draining and acks carry on. @c r_wire counts what left the
 * wire, so the completion check still fires and reports the write error.
 */
static void recv_data(Storage * const me, const RecvDataEvt *d)
{
    if ( NULL == me->r_who )
    {
        return;                       /* nothing arriving; a stale chunk */
    }

    /* Still hearing from the host: push the deadline out. */
    (void)QTimeEvt_rearm(&me->r_idle, STORAGE_RECV_IDLE_TICKS);

    uint16_t off = 0U;
    while ( off < d->len )
    {
        uint32_t const owed = me->r_total - me->r_wire;
        if ( 0U == owed )
        {
            /* The host talked past its own `size`: unreachable, since AO_Log stops
             * at the count, but the CRC covers only the promised bytes. */
            KLOG_W(TAG, "file_put '%s': %u bytes past the promised %lu; "
                        "ignored", me->r_path, (unsigned)(d->len - off),
                   (unsigned long)me->r_total);
            break;
        }

        uint32_t const room = (uint32_t)KODE_RECV_CHUNK - me->r_owed_ack;
        uint32_t       take = (uint32_t)(d->len - off);
        if ( room < take )
        {
            take = room;
        }
        if ( owed < take )
        {
            take = owed;
        }

        /* The CRC covers exactly what was accepted, the prefix the host
         * described. */
        me->r_crc = khal_crc32(me->r_crc, &d->data[off], (size_t)take);

        if ( me->r_ok
            && (kdrv_storage_write(&d->data[off], (size_t)take) != KODE_OK) )
        {
            me->r_ok = false;
            KLOG_E(TAG, "file_put '%s': write failed at %lu/%lu bytes; "
                        "draining the rest of the transfer",
                   me->r_path, (unsigned long)me->r_wire,
                   (unsigned long)me->r_total);
        }

        me->r_owed_ack += take;
        me->r_wire     += take;
        off            += (uint16_t)take;

        if ( (uint32_t)KODE_RECV_CHUNK <= me->r_owed_ack )
        {
            /* The transfer's whole flow control: the host waits for this before
             * the next chunk. A final partial chunk earns none. */
            me->r_owed_ack = 0U;
            QACTIVE_POST(me->r_who, &s_recv_ack_evt, &me->super);
        }
    }

    if ( me->r_wire < me->r_total )
    {
        return;
    }

    bool const crc_ok = (me->r_crc == me->r_want);
    if ( me->r_ok && !crc_ok )
    {
        KLOG_E(TAG, "file_put '%s' failed: CRC mismatch (got 0x%08lx, "
                    "wanted 0x%08lx)", me->r_path,
               (unsigned long)me->r_crc, (unsigned long)me->r_want);
    }
    recv_close(me, me->r_ok && crc_ok, false);
}

/** @brief The between-chunk deadline expired: the host is presumed gone. */
static void recv_stall(Storage * const me)
{
    if ( NULL == me->r_who )
    {
        return;                       /* a stale tick; nothing is arriving */
    }
    KLOG_E(TAG, "file_put '%s' failed: no data for %u ms at %lu/%lu bytes; "
                "the host is presumed gone",
           me->r_path, (unsigned)KODE_RECV_IDLE_MS,
           (unsigned long)me->r_wire, (unsigned long)me->r_total);

    /* The reader task may still be sitting in raw mode waiting for bytes that
     * are never coming; a transfer that died is the one that has to say so. */
    QACTIVE_POST(AO_Log, &s_raw_end_evt, &me->super);
    recv_close(me, false, true);
}

/* ---- Writing ------------------------------------------------------------- */

static bool write_elsewhere(Storage * const me);
static kode_status_t write_yielding_failed(Storage * const me, kode_status_t st);

/**
 * @brief Close the write, tell the writer how it went, and free the handle.
 *
 * A failed close demotes the whole write: fclose() is the first flush of
 * hundreds of kilobytes (`screenshot dst=file`), and KODE_OK over bytes that
 * never reached the card is the counterfeit-card failure. A bare name's stub
 * is removed and the write starts once on the other medium, as a failed chunk
 * does (write_elsewhere()); a path's stub is left where it fell, and the
 * status tells the writer. A remount owed is left to the caller
 * (write_finish()).
 */
static void write_end(Storage * const me, kode_status_t st)
{
    kode_status_t rc = st;

    (void)QTimeEvt_disarm(&me->w_pacer);
    if ( KODE_OK == rc )
    {
        rc = kdrv_storage_close();
        if ( KODE_OK != rc )
        {
            KLOG_E(TAG, "'%s' did not land: %lu bytes were written and the "
                        "close failed", me->w_name, (unsigned long)me->w_done);
            if ( '/' != me->w_name[0] )
            {
                bool const gone = (kdrv_storage_remove(me->w_name,
                                      (kdrv_medium_t)me->w_medium) == KODE_OK);

                if ( gone || ((uint8_t)KDRV_MEDIUM_FS == me->w_medium) )
                {
                    if ( write_elsewhere(me) )
                    {
                        return;   /* the write goes on on the other medium */
                    }
                }
                else
                {
                    /* A read of the name looks at the card first and would
                     * find what stayed there, never a copy written inside. */
                    (void)card_write_failed(me);
                    KLOG_W(TAG, "what landed of '%s' on the card would not go; "
                                "it is not written again inside", me->w_name);
                }
            }
            else
            {
                rc = write_yielding_failed(me, rc);
            }
        }
    }
    else
    {
        /* Already discarded on the retry path; harmless a second time, and
         * it is what closes the handle when the failure came from elsewhere. */
        kdrv_storage_discard();
    }

    StorageWriteRspEvt *rsp = Q_NEW_X(StorageWriteRspEvt, 0U,
                                      STORAGE_WRITE_RSP_SIG);
    if ( NULL != rsp )
    {
        rsp->written = me->w_done;
        rsp->status  = (uint8_t)rc;
        rsp->medium  = me->w_medium;
        rsp->tag     = me->w_tag;
        QACTIVE_POST(me->writer, &rsp->super, &me->super);
    }
    else
    {
        /* The file is written either way; what is lost is the news of it.
         * Say so here, because the writer is about to time out instead. */
        KLOG_E(TAG, "out of events; the write result was lost");
    }

    me->writer = NULL;
    me->w_data = NULL;
    me->w_len  = 0U;
    me->w_done = 0U;
}

/**
 * @brief End the write as write_end() does, then begin a remount it owes.
 *
 * @param me The AO.
 * @param st How the write went.
 */
static void write_finish(Storage * const me, kode_status_t st)
{
    write_end(me, st);
    card_remount_owed(me);
}

/**
 * @brief Open the file a whole-buffer write goes to, in either vocabulary.
 *
 * A name starting with '/' is a virtual path, opened only on the volume it
 * names, which @p first must be. A bare name goes to kdrv_storage_create(),
 * which places it on @p first and falls over to the other medium.
 *
 * @param name   The bare name or the absolute virtual path.
 * @param first  The medium to try first (the only one, for a path).
 * @param medium Receives the medium the file was opened on.
 * @return KODE_OK with the write handle open, or the refusal.
 */
static kode_status_t write_open(const char *name, kdrv_medium_t first,
                                kdrv_medium_t *medium)
{
    if ( '/' != name[0] )
    {
        return kdrv_storage_create(name, first, medium);
    }
    kdrv_medium_t const m = kdrv_storage_medium_of(name);
    if ( (KDRV_MEDIUM_COUNT <= m) || (m != first) )
    {
        return KODE_ERROR;
    }
    *medium = m;
    return kdrv_storage_create_path(name, false);
}

/**
 * @brief Start a write that failed on one medium again on the other, once.
 *
 * A bare name only: a path names its volume. A bare name that failed on the
 * card tells the driver first (card_write_failed()), so the card is not
 * chosen again while it is in. One that failed inside goes on on the card only when
 * the card took a write. The payload is still whole in memory.
 *
 * @param me The AO, with the failed write's stub already discarded.
 * @return true when the write goes on on the other medium; false when it ends.
 */
static bool write_elsewhere(Storage * const me)
{
    kdrv_medium_t next  = KDRV_MEDIUM_FS;
    kdrv_medium_t other = KDRV_MEDIUM_SD;
    bool          goes  = false;

    if ( '/' == me->w_name[0] )
    {
        return false;
    }
    if ( (uint8_t)KDRV_MEDIUM_SD == me->w_medium )
    {
        (void)card_write_failed(me);
        other = KDRV_MEDIUM_FS;
    }
    else if ( !kdrv_sd_took_write() )
    {
        return false;   /* a card that took no write is no place to go on */
    }
    else
    {
        /* inside, onto a card that took a write */
    }
    /* Not onto the card while a call to it is out: opening a file there may
     * mount it, and the worker is doing that. */
    if ( !me->w_retried
        && !((KDRV_MEDIUM_SD == other) && me->sdj.busy)
        && (write_open(me->w_name, other, &next) == KODE_OK) )
    {
        const char *where = "internal partition";

        if ( KDRV_MEDIUM_SD == next )
        {
            where = "card";
        }
        KLOG_W(TAG, "retrying on the %s", where);
        me->w_retried = true;
        me->w_medium  = (uint8_t)next;
        me->w_done    = 0U;
        QTimeEvt_armX(&me->w_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        goes = true;
    }
    return goes;
}

/**
 * @brief A write that gives way failed on the card: the card is full, or it
 *        loses its word.
 *
 * A write that gives way is kodeOS's own, the copy of an app, and is begun
 * only on a card that took a write (write_begin()). A card with less room left
 * than one chunk and the cluster it may start is full, which is no fault of
 * the card: the write is told KODE_NO_RESOURCES and the card keeps its word.
 * Any other failure there is the card's, as for a bare name: the card is not
 * chosen again while it is in, and is mounted again once the write is over.
 * A counterfeit card claims room it does not have, so its failure stays its
 * own. Any other write to a path tells only its writer.
 *
 * @param me The AO, with the failed write's file still on the medium.
 * @param st How the write failed.
 * @return KODE_NO_RESOURCES for a full card, else @p st.
 */
static kode_status_t write_yielding_failed(Storage * const me, kode_status_t st)
{
    kode_status_t rc = st;

    if ( me->w_yields && ((uint8_t)KDRV_MEDIUM_SD == me->w_medium) )
    {
        uint64_t       total = 0U;
        uint64_t       room  = 0U;
        uint32_t const chunk = STORAGE_CHUNK;
        uint64_t const need  = (uint64_t)chunk
                             + (uint64_t)kdrv_storage_cluster_bytes(KDRV_MEDIUM_SD);

        if ( (kdrv_storage_usage(KDRV_MEDIUM_SD, &total, &room) == KODE_OK)
            && (need > room) )
        {
            KLOG_W(TAG, "the card is full: '%s' is not written", me->w_name);
            rc = KODE_NO_RESOURCES;
        }
        else
        {
            (void)card_write_failed(me);
        }
    }
    return rc;
}

/** @brief Put one chunk on the medium and arm the next, or finish. */
static void write_chunk(Storage * const me)
{
    if ( NULL == me->writer )
    {
        return;                       /* nothing open; a stale tick */
    }
    uint32_t const left = me->w_len - me->w_done;
    uint32_t const now  = ((uint32_t)STORAGE_CHUNK < left)
                        ? (uint32_t)STORAGE_CHUNK : left;

    kode_status_t st = kdrv_storage_write(&me->w_data[me->w_done],
                                          (size_t)now);
    if ( KODE_OK != st )
    {
        KLOG_W(TAG, "%s failed at %lu/%lu bytes",
               ((uint8_t)KDRV_MEDIUM_SD == me->w_medium) ? "sd write"
                                                         : "fs write",
               (unsigned long)me->w_done, (unsigned long)me->w_len);
        /* The card's room is judged while the stub still holds it; then the
         * stub goes before anything else: a name in the listing that promises
         * bytes it does not have is worse than no file at all. */
        st = write_yielding_failed(me, st);
        kdrv_storage_discard();

        /* One failure earns one retry on the other medium. */
        if ( !write_elsewhere(me) )
        {
            KLOG_E(TAG, "nowhere left to write '%s'", me->w_name);
            write_finish(me, st);
        }
        return;
    }
    me->w_done += now;

    if ( me->w_done >= me->w_len )
    {
        write_finish(me, KODE_OK);
    }
    else
    {
        QTimeEvt_armX(&me->w_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
    }
}

/**
 * @brief Which mounted medium holds a file of a bare name, in the order a read
 *        of it looks: the card, then the internal partition.
 *
 * @param name The bare name.
 * @param[out] held The medium, when one holds it.
 * @return true when a medium holds a file of that name.
 */
static bool write_holder(const char *name, kdrv_medium_t *held)
{
    /* The volumes' virtual roots, in the order a read looks. */
    static const kdrv_medium_t ORDER[KDRV_MEDIUM_COUNT] = { KDRV_MEDIUM_SD,
                                                            KDRV_MEDIUM_FS };
    static const char *const   ROOT[KDRV_MEDIUM_COUNT]  = { STORAGE_SD_ROOT,
                                                            STORAGE_FS_ROOT };
    bool found = false;

    for ( size_t i = 0U; ((sizeof(ORDER) / sizeof(ORDER[0])) > i) && !found;
          ++i )
    {
        char        path[KODE_PATH_MAX];
        kdrv_stat_t st;
        int const   n = snprintf(path, sizeof(path), "%s/%s", ROOT[i], name);

        if ( kdrv_storage_mounted(ORDER[i]) && (0 <= n)
            && ((size_t)n < sizeof(path))
            && (kdrv_storage_stat(path, &st) == KODE_OK) && st.exists
            && !st.is_dir )
        {
            *held = ORDER[i];
            found = true;
        }
    }
    return found;
}

/**
 * @brief Where a file with no volume named goes first, and why not the card.
 *
 * A name a medium holds is written over where it is, so a read finds the new
 * one; but not on a card that has not proved it takes a write, where it goes
 * inside and the card keeps its own. A new name goes to the card when it took
 * a write at mount and says it has room, inside otherwise.
 *
 * @param name      The bare name.
 * @param len       The bytes it will hold.
 * @param[out] over true when the name is written over where it is.
 * @param[out] why  Why not the card, when the answer is the internal partition
 *                  for a new name; empty otherwise.
 * @param cap       The size of @p why.
 * @return KDRV_MEDIUM_SD or KDRV_MEDIUM_FS.
 */
static kdrv_medium_t write_first(const char *name, uint32_t len, bool *over,
                                 char *why, size_t cap)
{
    kdrv_medium_t first = KDRV_MEDIUM_FS;
    kdrv_medium_t held  = KDRV_MEDIUM_FS;
    bool const    takes = card_takes_writes(why, cap);
    bool const    there = write_holder(name, &held);

    *over = false;
    if ( takes )
    {
        why[0] = '\0';
    }
    if ( there && (takes || (KDRV_MEDIUM_FS == held)) )
    {
        *over = true;
        first = held;
    }
    else if ( there )
    {
        /* On a card that has not proved it takes a write: not written over. */
        (void)snprintf(&why[strlen(why)], cap - strlen(why),
                       ", and a read finds the one the card holds");
    }
    else if ( takes )
    {
        uint64_t total = 0U;
        uint64_t freeb = 0U;

        if ( (kdrv_storage_usage(KDRV_MEDIUM_SD, &total, &freeb) == KODE_OK)
            && ((uint64_t)len > freeb) )
        {
            card_full_words(why, cap, freeb, (uint64_t)len);
        }
        else
        {
            first = KDRV_MEDIUM_SD;
        }
    }
    else
    {
        /* inside; @p why says why not the card */
    }
    return first;
}

/**
 * @brief Say, at NOTICE, where a file with no volume named was opened.
 *
 * @param name   The bare name.
 * @param first  The medium it was meant for.
 * @param medium The medium it was opened on.
 * @param over   The name is written over where it is.
 * @param why    write_first()'s words: why not the card.
 */
static void write_say(const char *name, kdrv_medium_t first,
                      kdrv_medium_t medium, bool over, const char *why)
{
    const char *where = "the internal volume";
    const char *other = "the card";

    if ( KDRV_MEDIUM_SD == medium )
    {
        where = "the card";
        other = "the internal volume";
    }
    if ( first != medium )
    {
        KLOG_N(TAG, "'%s' goes to %s: %s would not create it", name, where,
               other);
    }
    else if ( over )
    {
        KLOG_N(TAG, "'%s' is written over on %s, where it is", name, where);
    }
    else if ( KDRV_MEDIUM_SD == medium )
    {
        KLOG_N(TAG, "'%s' goes to %s", name, where);
    }
    else
    {
        KLOG_N(TAG, "'%s' goes to %s: %s", name, where, why);
    }
}

bool storage_bare_path(const char *name, char *out, size_t cap)
{
    char                why[APPDATA_WHY_MAX];
    bool                over  = false;
    kdrv_medium_t const first = write_first(name, 0U, &over, why, sizeof(why));
    const char         *root  = STORAGE_FS_ROOT;
    int                 n;

    if ( KDRV_MEDIUM_SD == first )
    {
        root = STORAGE_SD_ROOT;
    }
    n = snprintf(out, cap, "%s/%s", root, name);
    if ( (0 > n) || ((size_t)n >= cap) )
    {
        return false;
    }
    write_say(name, first, first, over, why);
    return true;
}

void storage_bare_failed(void)
{
    (void)card_write_failed(&l_storage);
}

/**
 * @brief The writer ends its write: drop the file and answer short.
 *
 * Between two chunks, so the writer waits for at most the chunk in hand. Only
 * the AO that asked can end its write; anyone else's request, or one that
 * comes after the write ended, is ignored.
 *
 * @param me  The AO.
 * @param req The request: who is giving up.
 */
static void write_abandon(Storage * const me, StorageWriteAbandonEvt const * const req)
{
    if ( (NULL != me->writer) && (req->who == me->writer) )
    {
        KLOG_N(TAG, "the write of '%s' is abandoned at %lu/%lu bytes",
               me->w_name, (unsigned long)me->w_done, (unsigned long)me->w_len);
        write_finish(me, KODE_ERROR);
    }
}

/**
 * @brief A download is asked for: a write in flight that gives way to one is
 *        cut between two chunks, its half file removed and the writer answered
 *        KODE_DENIED with the bytes put down, so the download finds the handle free.
 *
 * KODE_DENIED and not the KODE_ERROR an abandon gives: the card refused
 * nothing, and the writer makes the write again later. A remount owed meanwhile
 * is not begun here, where it would make the download wait: it goes after the
 * download's event (Storage_active()).
 *
 * @param me The AO.
 * @return true when a write was cut.
 */
static bool write_yield(Storage * const me)
{
    bool cut = false;

    if ( (NULL != me->writer) && me->w_yields )
    {
        KLOG_N(TAG, "the write of '%s' gives way to a download at %lu/%lu bytes",
               me->w_name, (unsigned long)me->w_done, (unsigned long)me->w_len);
        write_end(me, KODE_DENIED);
        cut = true;
    }
    return cut;
}

/**
 * @brief Start a write, or refuse it because the one handle is taken, because
 *        it gives way to the download that runs, or because it gives way and
 *        its card has not proved it takes a write.
 */
static void write_begin(Storage * const me, StorageWriteEvt const * const req)
{
    kdrv_medium_t medium = KDRV_MEDIUM_FS;
    kode_status_t st     = KODE_DENIED;
    char          why[APPDATA_WHY_MAX];

    if ( busy(me) )
    {
        busy_say(me, req->name);
    }
    else if ( req->yields && (NULL != storage_fetch_running)
             && storage_fetch_running() )
    {
        /* Between two chunks a download holds no file, so the handle is
         * free; a write that yields waits for the download's end instead. */
        KLOG_I(TAG, "'%s' gives way to the download that runs", req->name);
    }
    else if ( (NULL == req->data) || (0U == req->len) )
    {
        KLOG_W(TAG, "nothing to write to '%s'", req->name);
    }
    else if ( req->yields && ('/' == req->name[0])
             && (KDRV_MEDIUM_SD == kdrv_storage_medium_of(req->name))
             && !card_takes_writes(why, sizeof(why)) )
    {
        /* kodeOS's own write goes only to a card that took a write, as a bare
         * name does: one that has not proved it may lose what it is given. */
        KLOG_W(TAG, "'%s' is not written: %s", req->name, why);
        medium = KDRV_MEDIUM_SD;
        st     = KODE_ERROR;
    }
    else if ( '/' == req->name[0] )
    {
        /* A path goes where it says, and to no other volume: one that has no
         * room for it is not begun. */
        uint64_t            total = 0U;
        uint64_t            room  = 0U;
        kdrv_medium_t const first = kdrv_storage_medium_of(req->name);

        medium = first;
        if ( (KDRV_MEDIUM_COUNT > first)
            && (kdrv_storage_usage(first, &total, &room) == KODE_OK)
            && (room < (uint64_t)req->len) )
        {
            KLOG_W(TAG, "'%s' does not fit its volume: %lu bytes, and %lu KB are free",
                   req->name, (unsigned long)req->len, (unsigned long)kb_of(room));
            st = KODE_NO_RESOURCES;
        }
        else
        {
            st = write_open(req->name, first, &medium);
        }
    }
    else
    {
        bool                over  = false;
        kdrv_medium_t const first = write_first(req->name, req->len, &over,
                                                why, sizeof(why));

        st = write_open(req->name, first, &medium);
        if ( (KDRV_MEDIUM_SD == first) && (KDRV_MEDIUM_SD != medium) )
        {
            /* The card it chose would not create the file. */
            (void)card_write_failed(me);
        }
        if ( KODE_OK == st )
        {
            write_say(req->name, first, medium, over, why);
        }
    }

    if ( KODE_OK != st )
    {
        StorageWriteRspEvt *rsp = Q_NEW_X(StorageWriteRspEvt, 0U,
                                          STORAGE_WRITE_RSP_SIG);
        if ( NULL != rsp )
        {
            rsp->written = 0U;
            rsp->status  = (uint8_t)st;
            rsp->medium  = (uint8_t)medium;
            rsp->tag     = req->tag;
            QACTIVE_POST(req->who, &rsp->super, &me->super);
        }
        return;
    }

    me->writer   = req->who;
    me->w_tag    = req->tag;
    me->w_yields = req->yields;
    (void)snprintf(me->w_name, sizeof(me->w_name), "%s", req->name);
    me->w_data   = (const uint8_t *)req->data;
    me->w_len    = req->len;
    me->w_done   = 0U;
    me->w_medium  = (uint8_t)medium;
    me->w_retried = false;
    write_chunk(me);
}
/* ---- The card's worker ----------------------------------------------------
 * One call to the card is out at a time: the AO fills `sdj` and submits, the
 * worker makes the kdrv call, and the done event brings the AO to
 * sd_job_complete(). Past the deadline the waiter is told it failed, but the
 * guard stays up until the call returns: the worker still holds `sdj` and
 * the PSRAM buffer.
 */

static void sd_job_complete(Storage * const me, kode_status_t rc,
                            uint32_t value);
static void sweep_stop(Storage * const me);
static void sd_script_overrun(Storage * const me);
static void sd_test_finish(Storage * const me);
static bool sd_test_restore_width(Storage * const me, SdThen then);

/**
 * @brief Whether a call was made for the card script.
 * @param then What the call is for.
 * @return true for the script's calls; false for a command's.
 */
static bool sd_then_is_script(SdThen then)
{
    return (SD_THEN_SCRIPT <= then) && (SD_THEN_NONE != then);
}

/**
 * @brief The call as the worker makes it.
 *
 * Runs on the worker's task and touches only its SdJob. Each case is one call
 * into the SD driver or the card's FAT volume, never the internal flash (the
 * stack is in PSRAM). The word handed back is the microseconds a sector
 * transfer took, or the megabytes of a new volume.
 *
 * @param arg   The SdJob.
 * @param value Receives that word.
 * @return What the driver returned.
 */
static kode_status_t sd_job_run(void *arg, uint32_t *value)
{
    /* cppcheck-suppress misra-c2012-11.5 ; arg is the SdJob that was submitted */
    SdJob * const j = (SdJob *)arg;
    kode_status_t rc = KODE_OK;
    uint32_t      v  = 0U;

    switch ( j->op )
    {
        case SD_OP_MOUNT: {
            if ( kdrv_storage_mount(KDRV_MEDIUM_SD) == NULL )
            {
                rc = KODE_ERROR;
            }
            break;
        }
        case SD_OP_UNMOUNT: {
            kdrv_storage_unmount(KDRV_MEDIUM_SD);
            break;
        }
        case SD_OP_REST: {
            rc = kdrv_storage_card_rest();
            break;
        }
        case SD_OP_BACK: {
            /* A slot that held no card stays as it was: not asked again. */
            (void)kdrv_storage_probe(KDRV_MEDIUM_SD);
            break;
        }
        case SD_OP_REMOUNT: {
            kdrv_storage_unmount(KDRV_MEDIUM_SD);
            if ( kdrv_storage_mount(KDRV_MEDIUM_SD) == NULL )
            {
                rc = KODE_ERROR;
            }
            break;
        }
        case SD_OP_READ: {
            uint64_t const t0 = khal_time_us();

            rc = kdrv_sd_read_sectors(j->first, j->count, j->buf);
            v  = (uint32_t)(khal_time_us() - t0);
            break;
        }
        case SD_OP_WRITE: {
            uint64_t const t0 = khal_time_us();

            rc = kdrv_sd_write_sectors(j->first, j->count, j->buf);
            v  = (uint32_t)(khal_time_us() - t0);
            break;
        }
        case SD_OP_FORMAT: {
            int32_t total = 0;

            j->sized = false;
            rc = kdrv_sd_format();
            if ( (KODE_OK == rc)
                && (kdrv_sd_get(KDRV_SD_TOTAL_MB, &total) == KODE_OK) )
            {
                j->sized = true;
                v        = (uint32_t)total;
            }
            break;
        }
        default: {
            rc = KODE_DENIED;
            break;
        }
    }
    *value = v;
    return rc;
}

/**
 * @brief How long the AO waits for @p op.
 * @param op The call.
 * @return Milliseconds.
 */
static uint32_t sd_job_deadline_ms(SdOp op)
{
    uint32_t ms = STORAGE_JOB_MOUNT_MS;

    switch ( op )
    {
        case SD_OP_READ:
        case SD_OP_WRITE: {
            ms = STORAGE_JOB_SECTORS_MS;
            break;
        }
        case SD_OP_FORMAT: {
            ms = STORAGE_JOB_FORMAT_MS;
            break;
        }
        default: {
            break;
        }
    }
    return ms;
}

/**
 * @brief Hand the worker a call, with its deadline, and raise the guard.
 *
 * Only while no call is out. The caller has written what the call carries
 * into @c sdj already (and checked the guard first, because those fields are
 * the worker's while a call is out).
 *
 * @param me   The AO.
 * @param op   The call.
 * @param then What it is for.
 * @return true when the worker has it; false when a call is out, the worker
 *         did not start or it has no room, and nothing changed.
 */
static bool sd_job_submit(Storage * const me, SdOp op, SdThen then)
{
    uint16_t seq = 0U;

    if ( (!me->worker_up) || me->sdj.busy )
    {
        return false;
    }
    if ( (SD_OP_READ != op) && (SD_OP_WRITE != op) )
    {
        sweep_stop(me);   /* no directory stays open across a mount, an unmount or a format */
    }
    me->sdj.op   = op;
    me->sdj.then = then;
    if ( kqp_worker_submit(&me->worker, &sd_job_run, &me->sdj,
                          STORAGE_SDJOB_DONE_SIG, &seq) != KODE_OK )
    {
        return false;
    }
    me->sdj.seq     = seq;
    me->sdj.busy    = true;
    me->sdj.expired = false;
    QTimeEvt_armX(&me->sdj_dl,
                  (QTimeEvtCtr)KQP_TICKS_PER_MS(sd_job_deadline_ms(op)), 0U);
    return true;
}

/**
 * @brief A write AO_Storage sent to the card failed: take the card's word
 *        back, and owe it a remount the first time.
 *
 * @param me The AO.
 * @return true when this call took the card's word back and a remount is owed
 *         for it; false when it had been taken back already.
 */
static bool card_write_failed(Storage * const me)
{
    bool const owed = kdrv_sd_write_failed();

    if ( owed )
    {
        me->remount_owed = true;
    }
    return owed;
}

/**
 * @brief Mount the card again after a write on it failed, once nothing is
 *        open and no call to it is out.
 *
 * A card that fails a write may leave FATFS holding sectors it can never
 * flush, and every later read of the volume comes back empty. An unmount and
 * a mount, one call on the card's worker, give the reads back. A card that
 * failed on four lines comes back on one, where its check says again whether
 * it takes writes; one that failed on one line stays one that took no write
 * (kdrv_sd_took_write()) until the boot ends or a mount finds the slot empty.
 *
 * @param me The AO.
 */
static void card_remount_owed(Storage * const me)
{
    if ( (!me->remount_owed) || busy(me) || me->sdj.busy )
    {
        return;   /* asked again when the transfer or the call ends */
    }
    card_remount(me);
}

/**
 * @brief Pay the remount owed since a write failed on the card, now.
 *
 * The caller has seen that nothing is open on the card and no call to it is
 * out: card_remount_owed() between transfers, wipe_step() between two of a
 * wipe's files.
 *
 * @param me The AO.
 */
static void card_remount(Storage * const me)
{
    me->remount_owed = false;
    if ( !kdrv_storage_mounted(KDRV_MEDIUM_SD) )
    {
        return;   /* gone already: its next mount is a fresh one */
    }
    if ( !sd_job_submit(me, SD_OP_REMOUNT, SD_THEN_REMOUNT) )
    {
        KLOG_W(TAG, "the card could not be mounted again after the write that "
                    "failed on it");
    }
}

/**
 * @brief Submit a raw sector transfer.
 *
 * @param me    The AO.
 * @param op    SD_OP_READ or SD_OP_WRITE.
 * @param first First sector.
 * @param count How many.
 * @param buf   The AO's buffer.
 * @param then  What it is for.
 * @return As sd_job_submit().
 */
static bool sd_job_sectors(Storage * const me, SdOp op, uint32_t first,
                           uint32_t count, uint8_t *buf, SdThen then)
{
    if ( me->sdj.busy )
    {
        return false;
    }
    me->sdj.first = first;
    me->sdj.count = count;
    me->sdj.buf   = buf;
    return sd_job_submit(me, op, then);
}

/**
 * @brief The worker's call returned.
 *
 * A done event with the wrong sequence number, or with no call out, is
 * dropped. A call that returns after its deadline only lowers the guard: its
 * waiter was told already.
 *
 * @param me The AO.
 * @param e  The done event.
 */
static void sd_job_done(Storage * const me, KqpWorkerDoneEvt const * const e)
{
    kode_status_t const rc = (kode_status_t)e->status;
    bool                late;

    if ( (!me->sdj.busy) || (e->seq != me->sdj.seq) )
    {
        KLOG_D(TAG, "worker answer seq %u is not the call's (%u); dropped",
               (unsigned)e->seq, (unsigned)me->sdj.seq);
        return;
    }
    late = me->sdj.expired;
    if ( (!late) && kqp_timer_stale(&me->sdj_dl, true) )
    {
        me->sdj_stale += 1U;
    }
    me->sdj.busy    = false;
    me->sdj.expired = false;
    if ( ((SD_OP_REMOUNT == me->sdj.op) && (SD_THEN_REREAD != me->sdj.then))
        || (SD_OP_FORMAT == me->sdj.op) )
    {
        /* Another mount, or another filesystem. Not the remount of a read
         * again: the same card, mounted again under a file being read, is no
         * news; a card it lost is told all the same (card_note()). */
        me->card_fresh = true;
    }
    if ( late )
    {
        KLOG_W(TAG, "the call to the card returned after its deadline "
                    "(rc=%d); its answer is dropped", (int)rc);
        if ( me->width_owed )
        {
            /* The script that was running when it overran could not put the
             * slot back on the everyday width with the call still out; it can
             * now. Asked directly, so a later script starts from it. */
            me->width_owed = false;
            if ( !sd_test_restore_width(me, SD_THEN_NONE) )
            {
                KLOG_D(TAG, "the slot is on the everyday width already");
            }
        }
        return;
    }
    sd_job_complete(me, rc, e->value);
}

/**
 * @brief The call has been out for its deadline.
 *
 * Whoever waits for it is told it failed, and the guard stays up: the worker
 * still holds @c sdj, and the next call must not be written over it.
 *
 * @param me The AO.
 */
static void sd_job_deadline(Storage * const me)
{
    if ( 0U < me->sdj_stale )
    {
        me->sdj_stale -= 1U;
        return;
    }
    if ( me->sdj.busy && (!me->sdj.expired) )
    {
        me->sdj.expired = true;
        KLOG_E(TAG, "a call to the card did not return in time; its "
                    "requester is told it failed");
        if ( (0U != me->t_phase) && (SD_THEN_VERDICT == me->sdj.then) )
        {
            /* The remount that hands the width back overran: every phase has
             * been judged already, so the verdict stands as it is and no
             * record is added for a phase that passed. The width is owed. */
            me->width_owed = true;
            sd_test_finish(me);
        }
        else if ( (0U != me->t_phase) && sd_then_is_script(me->sdj.then) )
        {
            sd_script_overrun(me);
        }
        else if ( SD_THEN_NONE == me->sdj.then )
        {
            /* The width a script owed was being put back and that overran
             * too: still owed, and asked for again when this one returns. */
            me->width_owed = true;
        }
        else
        {
            sd_job_complete(me, KODE_TIMEOUT, 0U);
        }
    }
}

/* ---- The card test --------------------------------------------------------
 * This row judges THE BOARD (card supply, CLK, CMD, four data lines at
 * 40 MHz), not the card: some units shipped with counterfeit microSDs. The
 * data lines are proved by READING a megabyte (SDMMC checks a CRC per line
 * per block), then again on one line: a healthy board is markedly faster on
 * four. A file is then written and read back for the write speed, the one
 * part the card can veto: a failed write after good reads is the card's fault.
 * One 32 KB chunk per step on its own pacer; rates time the transfers only.
 */

#define SD_TEST_FILE     ".kodeos_sdtest"
#define SD_TEST_BYTES    (KODE_SD_TEST_KB * 1024U)
#define SD_TEST_CHUNKS   (SD_TEST_BYTES / STORAGE_CHUNK)

/** @brief How much of the card the filesystem must reach after a format. */
#define SD_TEST_MIN_PCT   95U
/** @brief Smallest real size the alias scan looks for: one gigabyte. */
#define SD_TEST_ALIAS_MIN_SECTORS (2U * 1024U * 1024U)

/**
 * @brief Fill @p buf with chunk @p idx of the run seeded @p seed.
 *
 * Regenerable from the seed and the index alone, so the read side keeps no copy.
 */
static void fill_pattern(uint8_t *buf, size_t len, uint32_t seed, uint32_t idx)
{
    uint32_t x = seed ^ (idx * 0x9E3779B9U);

    if ( 0U == x )
    {
        x = 1U;                      /* xorshift has one fixed point */
    }
    for ( size_t i = 0U; (i + 4U) <= len; i += 4U )
    {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        (void)memcpy(&buf[i], &x, sizeof(x));
    }
}

/** @brief Publish this phase's record. @param kb_s 0 when nothing was timed. */
static void sd_test_publish(Storage * const me, uint32_t kb_s)
{
    StorageTestEvt *ev = Q_NEW_X(StorageTestEvt, 0U, STORAGE_TEST_SIG);

    if ( NULL == ev )
    {
        KLOG_E(TAG, "out of events; a card test record is lost");
        return;
    }
    (void)memset(ev->name, 0, sizeof(ev->name));

    int32_t width = 0;
    int32_t freq  = 0;
    if ( !me->sdj.expired )
    {
        /* Not while the worker is still inside the driver: the identity it
         * would read is the one that call may be rewriting. */
        (void)kdrv_sd_name(ev->name, sizeof(ev->name));
        (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
        (void)kdrv_sd_get(KDRV_SD_FREQ_KHZ, &freq);
    }

    ev->phase = me->t_phase;
    if ( me->t_verify )
    {
        ev->total = SD_VERIFY_STEPS;
    }
    else
    {
        ev->total = SD_TEST_STEPS;
    }
    ev->ok          = me->t_ok;
    ev->width       = (uint8_t)width;
    ev->freq_khz    = (uint32_t)freq;
    ev->capacity_mb = me->t_capacity_mb;
    ev->total_mb    = me->t_total_mb;
    ev->kb_s        = kb_s;
    QACTIVE_PUBLISH(&ev->super, &me->super);
}

/**
 * @brief Put the slot back on the everyday width, whatever the run did.
 *
 * Asking costs nothing. A card that is not mounted the way an everyday mount
 * mounts it - on one line by request, or on four without the write check - is
 * remounted, and that is a call to the card. A card the driver keeps on one
 * line, because it took no write on four, is where an everyday mount puts it.
 *
 * @param me   The AO.
 * @param then What to go on with when the remount returns.
 * @return true when a remount is out and @p then runs when it returns; false
 *         when the slot was already on the everyday width or the call could not
 *         be made, and the caller goes on at once.
 */
static bool sd_test_restore_width(Storage * const me, SdThen then)
{
    (void)kdrv_sd_set(KDRV_SD_WIDTH_REQ, (int32_t)KDRV_SD_WIDTH_USE);
    (void)kdrv_sd_set(KDRV_SD_CHECK_REQ, 1);
    if ( kdrv_sd_mounted_everyday() )
    {
        return false;
    }
    if ( sd_job_submit(me, SD_OP_REMOUNT, then) )
    {
        return true;
    }
    KLOG_W(TAG, "test sd: the slot could not be put back on the everyday "
                "width (no call to the card could be made)");
    if ( me->sdj.busy )
    {
        /* A call that overran is still out: the remount waits for it. */
        me->width_owed = true;
    }
    return false;
}

/** @brief Publish the row's verdict. The console closes `test` on this. */
static void sd_test_result(Storage * const me, bool ok)
{
    TestResultEvt *ev = Q_NEW_X(TestResultEvt, 0U, TEST_RESULT_SIG);

    if ( NULL == ev )
    {
        KLOG_E(TAG, "out of events; the card test's verdict was lost");
        return;
    }
    (void)snprintf(ev->name, sizeof(ev->name), "%s", "sd");
    ev->ok = ok;
    ev->origin = TEST_ORIGIN_AUTOTEST;
    QACTIVE_PUBLISH(&ev->super, &me->super);
}

/** @brief Publish `sd_verify`'s verdict. Named apart so `test` ignores it. */
static void sd_verify_result(Storage * const me, bool ok)
{
    TestResultEvt *ev = Q_NEW_X(TestResultEvt, 0U, TEST_RESULT_SIG);

    if ( NULL == ev )
    {
        KLOG_E(TAG, "out of events; sd_verify's verdict was lost");
        return;
    }
    (void)snprintf(ev->name, sizeof(ev->name), "%s", "sd_verify");
    ev->ok = ok;
    ev->origin = TEST_ORIGIN_AUTOTEST;
    QACTIVE_PUBLISH(&ev->super, &me->super);
}

/**
 * @brief Let go of the run's state and say what the SLOT is worth.
 *
 * The verdict is the two board phases and nothing else. A card that reads
 * perfectly and then refuses to be written to is a bad card in a good slot,
 * and saying so is the whole point of separating them.
 */
static void sd_test_finish(Storage * const me)
{
    bool const verify = me->t_verify;
    bool       ok     = !me->t_board_failed;

    if ( verify )
    {
        /* Nothing in `sd_verify` is the board's, so its verdict is simply
         * whether every phase passed. */
        ok = !me->t_card_failed;
    }
    me->t_phase  = 0U;
    me->t_verify = false;

    if ( !verify && ok && me->t_card_failed )
    {
        KLOG_W(TAG, "test sd: the slot is good; this CARD refused to be "
                    "written to, which is what the counterfeit ones do");
    }
    if ( verify )
    {
        sd_verify_result(me, ok);
        return;
    }
    sd_test_result(me, ok);
}

/**
 * @brief A call to the card overran its deadline in the middle of a script:
 *        end the run here with a failed verdict.
 *
 * Not fail-and-advance: the worker is still inside this call, so every later
 * call would be refused. The phase is published as failed, the verdict follows,
 * and the width is put back when the call returns (@c width_owed).
 *
 * @param me The AO.
 */
static void sd_script_overrun(Storage * const me)
{
    KLOG_E(TAG, "test sd: FAIL - a call to the card did not return in time; "
                "the run ends here");
    (void)QTimeEvt_disarm(&me->t_pacer);
    me->t_ok = false;
    if ( me->t_verify )
    {
        me->t_card_failed = true;
    }
    else
    {
        me->t_board_failed = true;
    }
    sd_test_publish(me, 0U);
    me->width_owed = true;
    sd_test_finish(me);
}

/**
 * @brief End the run: hand the slot back on the everyday width, then say
 *        what it is worth.
 *
 * The run stays open - and so does everything that checks it - until a remount
 * that puts the width back has returned.
 */
static void sd_test_verdict(Storage * const me)
{
    (void)QTimeEvt_disarm(&me->t_pacer);
    if ( sd_test_restore_width(me, SD_THEN_VERDICT) )
    {
        return;
    }
    sd_test_finish(me);
}

/** @brief The pause between two steps: the row's tick, or `sd_verify`'s 10 ms. */
static uint32_t sd_test_gap(Storage const * const me)
{
    uint32_t gap = SD_TEST_GAP_TICKS;

    if ( me->t_verify )
    {
        gap = STORAGE_WRITE_GAP_TICKS;
    }
    return gap;
}

/** @brief Close this phase and start the next, or finish the run. */
static void sd_test_advance(Storage * const me, uint32_t kb_s)
{
    sd_test_publish(me, kb_s);
    if ( !me->t_ok )
    {
        /* Which tally a failure lands in is what separates a bad slot from a
         * bad card: in the row, the first two phases are the board's and the
         * rest are not; in `sd_verify` nothing is. */
        if ( !me->t_verify && (SD_TEST_READ4 >= me->t_phase) )
        {
            me->t_board_failed = true;
        }
        else
        {
            me->t_card_failed = true;
        }
    }
    uint8_t last = SD_TEST_VERIFY;
    if ( me->t_verify )
    {
        last = SD_VERIFY_FORMAT;
    }
    if ( me->t_phase >= last )
    {
        sd_test_verdict(me);
        return;
    }
    ++me->t_phase;
    me->t_step    = 0U;
    me->t_ok      = true;
    me->t_busy_us = 0U;
    QTimeEvt_armX(&me->t_pacer, sd_test_gap(me), 0U);
}

/** @brief Fail this phase, naming what failed, and go on to the next. */
static void sd_test_fail(Storage * const me, const char *why)
{
    KLOG_E(TAG, "test sd: FAIL - %s", why);
    /* The card is somebody's: the megabyte the row put on it does not stay
     * there because the row failed. Every failure of the two file phases
     * has closed or discarded the file by now; a file that never came to be
     * is not there to remove, and that refusal is nothing to report. */
    if ( (SD_TEST_WRITE <= me->t_phase) && (!me->sdj.busy) )
    {
        (void)kdrv_storage_remove(SD_TEST_FILE, KDRV_MEDIUM_SD);
    }
    me->t_ok = false;
    sd_test_advance(me, 0U);
}

/**
 * @brief Fail this phase and end the run.
 *
 * Only the identify uses this: without a card the later phases are impossible.
 * Every other phase runs whatever the one before did.
 */
static void sd_test_abort(Storage * const me, const char *why)
{
    KLOG_E(TAG, "sd: FAIL - %s", why);
    me->t_ok           = false;
    me->t_board_failed = true;
    me->t_card_failed  = true;
    sd_test_publish(me, 0U);
    sd_test_verdict(me);
}

/** @brief The rate a phase moved SD_TEST_BYTES at, in KB per second. */
static uint32_t sd_test_rate(uint64_t busy_us)
{
    if ( 0U == busy_us )
    {
        return 0U;      /* a clock that did not move says nothing about speed */
    }
    return (uint32_t)(((uint64_t)KODE_SD_TEST_KB * 1000000ULL) / busy_us);
}

/* ---- Phases 2 and 3: the data lines, at four bits and at one ------------- */

/**
 * @brief Hand the worker this step's chunk of raw sectors to read.
 *
 * The content is never looked at: SDMMC checks a CRC per data line, so a
 * chunk without an error is one every line carried. The worker times it.
 *
 * @param me   The AO.
 * @param then What to go on with when the chunk is in.
 * @return true when the call is out.
 */
static bool sd_test_read_chunk(Storage * const me, SdThen then)
{
    uint32_t const first = me->t_read_first + (me->t_step * me->t_per_chunk);

    return sd_job_sectors(me, SD_OP_READ, first, me->t_per_chunk, me->buf[1],
                          then);
}

/** @brief One step of the 4-bit read: the phase the four data lines live in. */
static void sd_test_read4_step(Storage * const me)
{
    if ( !sd_test_read_chunk(me, SD_THEN_READ4) )
    {
        sd_test_fail(me, "the card could not be asked for the four-line read");
    }
}

/** @brief The chunk of the 4-bit read is in. */
static void sd_test_read4_done(Storage * const me, kode_status_t rc,
                               uint32_t us)
{
    me->t_busy_us += us;
    if ( KODE_OK != rc )
    {
        sd_test_fail(me, "the card would not read at four data lines; one of "
                         "D0..D3 is not carrying");
        return;
    }
    ++me->t_step;
    if ( SD_TEST_CHUNKS <= me->t_step )
    {
        uint32_t const kb_s = sd_test_rate(me->t_busy_us);
        me->t_read4_kb_s = kb_s;
        KLOG_N(TAG, "test sd: %uKB read on four data lines at %luKB/s",
               (unsigned)KODE_SD_TEST_KB, (unsigned long)kb_s);
        sd_test_advance(me, kb_s);
        return;
    }
    QTimeEvt_armX(&me->t_pacer, SD_TEST_GAP_TICKS, 0U);
}

/** @brief Ask for the next chunk of the 1-bit read. */
static void sd_test_read1_chunk(Storage * const me)
{
    if ( !sd_test_read_chunk(me, SD_THEN_READ1) )
    {
        sd_test_fail(me, "the card could not be asked for the one-line read");
    }
}

/**
 * @brief One step of the 1-bit read, which exists to be compared with the one
 *        above.
 *
 * A slot with dead extra lines still negotiates four and passes the CRC by
 * retrying, but it cannot be faster than one line: the comparison sees it.
 */
static void sd_test_read1_step(Storage * const me)
{
    if ( 0U == me->t_step )
    {
        /* The knob only names the next mount's width; the remount is the
         * call. */
        (void)kdrv_sd_set(KDRV_SD_WIDTH_REQ, 1);
        if ( !sd_job_submit(me, SD_OP_REMOUNT, SD_THEN_READ1_MOUNT) )
        {
            sd_test_fail(me, "the card could not be asked to come back on "
                             "one data line");
        }
        return;
    }
    sd_test_read1_chunk(me);
}

/** @brief The card is back, on the one line it was asked for (or not). */
static void sd_test_read1_mounted(Storage * const me, kode_status_t rc)
{
    int32_t width = 0;

    if ( KODE_OK != rc )
    {
        sd_test_fail(me, "the card would not come back on one data line");
        return;
    }
    (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
    if ( 1 != width )
    {
        sd_test_fail(me, "the slot would not be held to one data line");
        return;
    }
    sd_test_read1_chunk(me);
}

/** @brief The chunk of the 1-bit read is in. */
static void sd_test_read1_done(Storage * const me, kode_status_t rc,
                               uint32_t us)
{
    me->t_busy_us += us;
    if ( KODE_OK != rc )
    {
        sd_test_fail(me, "the card would not read on one data line");
        return;
    }
    ++me->t_step;
    if ( SD_TEST_CHUNKS <= me->t_step )
    {
        uint32_t const kb_s = sd_test_rate(me->t_busy_us);

        KLOG_N(TAG, "test sd: %uKB read on one data line at %luKB/s",
               (unsigned)KODE_SD_TEST_KB, (unsigned long)kb_s);
        if ( (0U != kb_s) && (0U != me->t_read4_kb_s) )
        {
            KLOG_N(TAG, "test sd: four lines are %lu%% of one - a healthy slot "
                        "is well past 200",
                   (unsigned long)(((uint64_t)me->t_read4_kb_s * 100ULL)
                                   / (uint64_t)kb_s));
        }
        sd_test_advance(me, kb_s);
        return;
    }
    QTimeEvt_armX(&me->t_pacer, SD_TEST_GAP_TICKS, 0U);
}

/* ---- Phases 4 and 5: a file there and back, for the write speed ---------- */

/*
 * The file phases stay in the AO: kdrv_storage_create() can fall back to the
 * internal flash, which the worker's PSRAM stack must not touch.
 */

/**
 * @brief Open the test file on the card.
 * @param me The AO.
 * @return true with the file open; false after the phase has been failed.
 */
static bool sd_test_write_open(Storage * const me)
{
    kdrv_medium_t medium = KDRV_MEDIUM_FS;

    if ( kdrv_storage_create(SD_TEST_FILE, KDRV_MEDIUM_SD, &medium)
        != KODE_OK )
    {
        sd_test_fail(me, "no medium would take the test file");
        return false;
    }
    if ( KDRV_MEDIUM_SD != medium )
    {
        /* create() falls back to the other medium, and a megabyte written
         * to the internal partition would time the wrong thing entirely. */
        kdrv_storage_discard();
        sd_test_fail(me, "the card refused the file and it went to the "
                         "internal partition");
        return false;
    }
    return true;
}

/** @brief One chunk of the test file, and the close after the last. */
static void sd_test_write_chunk(Storage * const me)
{
    fill_pattern(me->buf[0], STORAGE_CHUNK, me->t_seed, me->t_step);

    uint64_t const t0 = khal_time_us();
    kode_status_t const st = kdrv_storage_write(me->buf[0], STORAGE_CHUNK);
    me->t_busy_us += (khal_time_us() - t0);

    if ( KODE_OK != st )
    {
        kdrv_storage_discard();
        sd_test_fail(me, "the card stopped taking the file");
        return;
    }
    ++me->t_step;
    if ( SD_TEST_CHUNKS <= me->t_step )
    {
        /* The close is part of the write and is timed: FATFS holds the last
         * sectors until then, and it is where a card that cannot take the
         * megabyte finally refuses. */
        uint64_t const t1 = khal_time_us();
        kode_status_t const closed = kdrv_storage_close();
        me->t_busy_us += (khal_time_us() - t1);

        if ( KODE_OK != closed )
        {
            sd_test_fail(me, "the card would not flush the file it had taken");
            return;
        }

        uint32_t const kb_s = sd_test_rate(me->t_busy_us);
        KLOG_N(TAG, "test sd: %uKB written at %luKB/s",
               (unsigned)KODE_SD_TEST_KB, (unsigned long)kb_s);
        sd_test_advance(me, kb_s);
        return;
    }
    QTimeEvt_armX(&me->t_pacer, SD_TEST_GAP_TICKS, 0U);
}

/** @brief One step of the write phase. */
static void sd_test_write_step(Storage * const me)
{
    if ( 0U == me->t_step )
    {
        /* Back on the everyday width first: the file is written the way the
         * product writes it, which keeps a counterfeit card off a 4-bit
         * write. */
        if ( sd_test_restore_width(me, SD_THEN_WRITE_MOUNT) )
        {
            return;
        }
        if ( !sd_test_write_open(me) )
        {
            return;
        }
    }
    sd_test_write_chunk(me);
}

/** @brief The card is back on the everyday width; the file can be made. */
static void sd_test_write_mounted(Storage * const me, kode_status_t rc)
{
    if ( KODE_OK != rc )
    {
        sd_test_fail(me, "the card would not come back on the everyday width");
        return;
    }
    if ( sd_test_write_open(me) )
    {
        sd_test_write_chunk(me);
    }
}

/** @brief One step of the verify phase: read one chunk back and compare it with the pattern. */
static void sd_test_verify_step(Storage * const me)
{
    if ( 0U == me->t_step )
    {
        uint32_t      size   = 0U;
        kdrv_medium_t medium = KDRV_MEDIUM_FS;

        if ( kdrv_storage_open(SD_TEST_FILE, &size, &medium) != KODE_OK )
        {
            sd_test_fail(me, "the file that was just written cannot be opened");
            return;
        }
        if ( (KDRV_MEDIUM_SD != medium) || (SD_TEST_BYTES != size) )
        {
            (void)kdrv_storage_close();
            sd_test_fail(me, "the file came back the wrong size or from the "
                             "wrong medium");
            return;
        }
    }
    size_t got = 0U;

    uint64_t const t0 = khal_time_us();
    kode_status_t const st = kdrv_storage_read(me->buf[1], STORAGE_CHUNK, &got);
    me->t_busy_us += (khal_time_us() - t0);

    if ( (KODE_OK != st) || ((size_t)STORAGE_CHUNK != got) )
    {
        (void)kdrv_storage_close();
        sd_test_fail(me, "the file stopped reading back");
        return;
    }
    fill_pattern(me->buf[0], STORAGE_CHUNK, me->t_seed, me->t_step);
    if ( memcmp(me->buf[0], me->buf[1], STORAGE_CHUNK) != 0 )
    {
        (void)kdrv_storage_close();
        sd_test_fail(me, "the file read back as something else");
        return;
    }
    ++me->t_step;
    if ( SD_TEST_CHUNKS <= me->t_step )
    {
        uint32_t const kb_s = sd_test_rate(me->t_busy_us);

        (void)kdrv_storage_close();
        (void)kdrv_storage_remove(SD_TEST_FILE, KDRV_MEDIUM_SD);
        KLOG_N(TAG, "test sd: %uKB read back through the filesystem at "
                    "%luKB/s", (unsigned)KODE_SD_TEST_KB,
               (unsigned long)kb_s);
        sd_test_advance(me, kb_s);
        return;
    }
    QTimeEvt_armX(&me->t_pacer, SD_TEST_GAP_TICKS, 0U);
}

/* ---- sd_verify: is the CARD what it says it is? -------------------------- */

/**
 * @brief Look for the tail's pattern at every power-of-two size below the
 *        capacity the card claims.
 *
 * A card that lies about its size wraps a write past its real end to near the
 * beginning. One single-sector read per power-of-two size catches it: buf[0]
 * keeps the pattern, buf[1] takes each sector, and sd_verify_alias_done()
 * judges one and asks for the next.
 */
static void sd_verify_alias_next(Storage * const me)
{
    if ( (0U == me->t_alias) || (me->t_alias > me->t_tail) )
    {
        KLOG_N(TAG, "sd_verify: the last megabyte of %luMB is real",
               (unsigned long)me->t_capacity_mb);
        sd_test_advance(me, 0U);
        return;
    }
    if ( !sd_job_sectors(me, SD_OP_READ, me->t_tail % me->t_alias, 1U,
                        me->buf[1], SD_THEN_ALIAS) )
    {
        sd_test_fail(me, "the card could not be asked for the wrap scan");
    }
}

/** @brief Put the pattern in place and start the wrap scan. */
static void sd_verify_alias_begin(Storage * const me)
{
    uint32_t const ssz = STORAGE_CHUNK / me->t_per_chunk;

    fill_pattern(me->buf[0], (size_t)ssz, me->t_seed, 0U);
    me->t_alias = SD_TEST_ALIAS_MIN_SECTORS;
    sd_verify_alias_next(me);
}

/** @brief One sector of the wrap scan is in. */
static void sd_verify_alias_done(Storage * const me, kode_status_t rc)
{
    uint32_t const real  = me->t_alias;
    uint32_t const where = me->t_tail % real;
    uint32_t const ssz   = STORAGE_CHUNK / me->t_per_chunk;

    me->t_alias = real << 1;
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "sd_verify: sector %lu would not read",
               (unsigned long)where);
    }
    else if ( memcmp(me->buf[1], me->buf[0], (size_t)ssz) == 0 )
    {
        KLOG_E(TAG, "sd_verify: the tail also appears at sector %lu - the "
                    "card really holds %luMB, not %luMB",
               (unsigned long)where,
               (unsigned long)(((uint64_t)real * ssz) / (1024ULL * 1024ULL)),
               (unsigned long)me->t_capacity_mb);
        sd_test_fail(me, "the card is smaller than it says it is");
        return;
    }
    else
    {
        /* the tail is not here; the next size */
    }
    sd_verify_alias_next(me);
}

/** @brief One step of the probe: a chunk written, a chunk checked, or the scan. */
static void sd_verify_probe_step(Storage * const me)
{
    bool out = true;

    if ( SD_TEST_CHUNKS > me->t_step )
    {
        uint32_t const first = me->t_tail + (me->t_step * me->t_per_chunk);

        fill_pattern(me->buf[0], STORAGE_CHUNK, me->t_seed, me->t_step);
        out = sd_job_sectors(me, SD_OP_WRITE, first, me->t_per_chunk,
                             me->buf[0], SD_THEN_PROBE_WRITE);
    }
    else if ( (SD_TEST_CHUNKS * 2U) > me->t_step )
    {
        uint32_t const idx   = me->t_step - SD_TEST_CHUNKS;
        uint32_t const first = me->t_tail + (idx * me->t_per_chunk);

        out = sd_job_sectors(me, SD_OP_READ, first, me->t_per_chunk,
                             me->buf[1], SD_THEN_PROBE_READ);
    }
    else
    {
        sd_verify_alias_begin(me);
    }
    if ( !out )
    {
        sd_test_fail(me, "the card could not be asked for the last megabyte");
    }
}

/** @brief A chunk of the far end was written (or was not). */
static void sd_verify_probe_written(Storage * const me, kode_status_t rc)
{
    if ( KODE_OK != rc )
    {
        sd_test_fail(me, "the last megabyte of the card would not take a "
                         "write");
        return;
    }
    ++me->t_step;
    QTimeEvt_armX(&me->t_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/** @brief A chunk of the far end was read back. */
static void sd_verify_probe_read(Storage * const me, kode_status_t rc)
{
    uint32_t const idx = me->t_step - SD_TEST_CHUNKS;

    if ( KODE_OK != rc )
    {
        sd_test_fail(me, "the last megabyte of the card would not read "
                         "back");
        return;
    }
    fill_pattern(me->buf[0], STORAGE_CHUNK, me->t_seed, idx);
    if ( memcmp(me->buf[0], me->buf[1], STORAGE_CHUNK) != 0 )
    {
        sd_test_fail(me, "the last megabyte read back as something else");
        return;
    }
    ++me->t_step;
    QTimeEvt_armX(&me->t_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
}

/** @brief Ask for the format. */
static void sd_verify_format_step(Storage * const me)
{
    if ( !sd_job_submit(me, SD_OP_FORMAT, SD_THEN_FORMAT) )
    {
        sd_test_fail(me, "the card could not be asked for a filesystem");
    }
}

/** @brief The format is done: did the volume it made cover the card? */
static void sd_verify_format_done(Storage * const me, kode_status_t rc,
                                  uint32_t total_mb)
{
    if ( KODE_OK != rc )
    {
        sd_test_fail(me, "the card would not take a filesystem");
        return;
    }
    if ( !me->sdj.sized )
    {
        sd_test_fail(me, "the new filesystem would not say how big it is");
        return;
    }
    me->t_total_mb = total_mb;
    KLOG_N(TAG, "sd_verify: formatted; %luMB of filesystem on a %luMB card",
           (unsigned long)me->t_total_mb, (unsigned long)me->t_capacity_mb);

    if ( ((uint64_t)me->t_total_mb * 100ULL)
        < ((uint64_t)me->t_capacity_mb * SD_TEST_MIN_PCT) )
    {
        sd_test_fail(me, "the filesystem covers less of the card than it "
                         "should");
        return;
    }
    sd_test_advance(me, 0U);
}

/* ---- Phase 1, and the way in --------------------------------------------- */

/** @brief One step of whichever phase is running. */
static void sd_test_step(Storage * const me)
{
    if ( me->sdj.busy )
    {
        /* A tick with a call out cannot be a live run's: a script arms its
         * pacer only between calls, and one that overran ended where it
         * stood (sd_script_overrun()). A run still open here would wait for
         * a tick that this return never re-arms, so it is ended. */
        if ( 0U != me->t_phase )
        {
            sd_script_overrun(me);
        }
        return;
    }
    if ( me->t_verify )
    {
        if ( SD_VERIFY_PROBE == me->t_phase )
        {
            sd_verify_probe_step(me);
        }
        else
        {
            sd_verify_format_step(me);
        }
        return;
    }
    switch ( me->t_phase )
    {
        case SD_TEST_READ4:  sd_test_read4_step(me);  break;
        case SD_TEST_READ1:  sd_test_read1_step(me);  break;
        case SD_TEST_WRITE:  sd_test_write_step(me);  break;
        case SD_TEST_VERIFY: sd_test_verify_step(me); break;
        default:                                      break;
    }
}

/**
 * @brief The remount that starts a script has returned: identify the card and
 *        set the geometry both scripts need.
 *
 * @param me The AO.
 * @param rc What the remount returned.
 */
static void sd_script_identify(Storage * const me, kode_status_t rc)
{
    int32_t width    = 0;
    int32_t freq     = 0;
    int32_t sectors  = 0;
    int32_t ssz      = 0;
    int32_t capacity = 0;
    char    name[9]  = { 0 };

    if ( KODE_OK != rc )
    {
        sd_test_abort(me, "there is no card in the slot");
        return;
    }
    kdrv_sd_dump();

    (void)kdrv_sd_name(name, sizeof(name));
    (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
    (void)kdrv_sd_get(KDRV_SD_FREQ_KHZ, &freq);
    (void)kdrv_sd_get(KDRV_SD_SECTORS, &sectors);
    (void)kdrv_sd_get(KDRV_SD_SECTOR_SIZE, &ssz);
    (void)kdrv_sd_get(KDRV_SD_CAPACITY_MB, &capacity);

    me->t_capacity_mb = (uint32_t)capacity;
    KLOG_N(TAG, "test sd: '%s', %luMB, %d-bit at %lukHz",
           name, (unsigned long)me->t_capacity_mb, (int)width,
           (unsigned long)freq);

    if ( (0 >= ssz) || ((STORAGE_CHUNK % (uint32_t)ssz) != 0U) )
    {
        sd_test_abort(me, "the card's sector size is not one this test can "
                          "chunk");
        return;
    }
    me->t_per_chunk = STORAGE_CHUNK / (uint32_t)ssz;

    if ( (uint32_t)sectors <= (2U * (SD_TEST_BYTES / (uint32_t)ssz)) )
    {
        sd_test_abort(me, "the card is smaller than the test");
        return;
    }
    /* Read from the middle of the card rather than the front: the front is
     * the filesystem's own metadata, which the card may well be holding in a
     * cache of its own, and a cached read measures nothing. */
    me->t_read_first = ((uint32_t)sectors / 2U) & ~(me->t_per_chunk - 1U);
    me->t_tail = (uint32_t)sectors - (SD_TEST_BYTES / (uint32_t)ssz);

    if ( me->t_verify )
    {
        /* Straight into the probe: the identify is bring-up here, not a
         * phase, because nothing sd_verify asks is about the board. */
        me->t_phase = SD_VERIFY_PROBE;
        QTimeEvt_armX(&me->t_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
        return;
    }
    if ( (int32_t)KBSP_SD_WIDTH != width )
    {
        sd_test_abort(me, "the card came up on one data line; three of the "
                          "four are not reaching the slot");
        return;
    }
    sd_test_advance(me, 0U);
}

/**
 * @brief Start one of the two scripts: remount, then identify (the rest is
 *        sd_script_identify(), when the remount returns).
 *
 * @param verify false for `test component=sd`, which judges the slot and ends
 *        at the identify unless the card came up on four data lines. true for
 *        `sd_verify`, which judges the card on however many lines it got.
 */
static void sd_script_start(Storage * const me, bool verify)
{
    if ( 0U != me->t_phase )
    {
        /* Nothing typed can arrive here - the console is busy for the whole
         * run - so this is somebody asking twice from inside the firmware. */
        KLOG_W(TAG, "a card script is already running");
        return;
    }
    if ( busy(me) )
    {
        /* Answered rather than dropped: whoever asked is waiting on a
         * verdict, and both scripts walk the card, so neither is something to
         * start while anything at all has a file open. */
        KLOG_E(TAG, "sd: FAIL - a file is open");
        if ( verify )
        {
            sd_verify_result(me, false);
        }
        else
        {
            sd_test_result(me, false);
        }
        return;
    }

    me->t_verify       = verify;
    me->t_phase        = SD_TEST_IDENTIFY;
    me->t_step         = 0U;
    me->t_ok           = true;
    me->t_board_failed = false;
    me->t_card_failed  = false;
    me->t_busy_us      = 0U;
    me->t_read4_kb_s   = 0U;
    me->t_total_mb     = 0U;
    me->t_capacity_mb  = 0U;
    me->t_seed         = (uint32_t)khal_time_us();

    /* Whatever an earlier run or a bench session left in the knobs: the row
     * judges the slot's four lines, mounted as asked with no write check -
     * a card that takes no write there would otherwise be narrowed before the
     * row looked, and the slot failed for the card's fault - and sd_verify the
     * card on the width it is used at, checked as every everyday mount is. */
    if ( verify )
    {
        (void)kdrv_sd_set(KDRV_SD_WIDTH_REQ, (int32_t)KDRV_SD_WIDTH_USE);
        (void)kdrv_sd_set(KDRV_SD_CHECK_REQ, 1);
    }
    else
    {
        (void)kdrv_sd_set(KDRV_SD_WIDTH_REQ, (int32_t)KBSP_SD_WIDTH);
        (void)kdrv_sd_set(KDRV_SD_CHECK_REQ, 0);
    }

    /* Mount semantics rather than the probe's: somebody just asked for this
     * test, and on this board asking usually means a card has just gone in. */
    if ( !sd_job_submit(me, SD_OP_REMOUNT, SD_THEN_SCRIPT) )
    {
        /* No room to ask: the same word a file left open gets, since the
         * asker is waiting on a verdict either way. */
        KLOG_E(TAG, "sd: FAIL - the card could not be asked for");
        me->t_phase  = 0U;
        me->t_verify = false;
        if ( verify )
        {
            sd_verify_result(me, false);
        }
        else
        {
            sd_test_result(me, false);
        }
    }
}

/**
 * @brief The call to the card has returned: go on with what it was for.
 *
 * Also the deadline's way in, with KODE_TIMEOUT: the caller of the call is
 * told it failed, and the guard is still up.
 *
 * @param me    The AO.
 * @param rc    The status the call returned.
 * @param value What it measured or found; see sd_job_run().
 */
/**
 * @brief A chunk of the reader's card file failed: close the file, take every
 *        buffer back and mount the card again; reread_mounted() reads on.
 *
 * A failed read leaves FATFS in error until the card is mounted again, and
 * the file's position unknown: the reader names where to start.
 *
 * @param me     The AO.
 * @param who    The reader that asks.
 * @param offset The file's byte the next chunk starts at.
 */
static void reread_begin(Storage * const me, QActive *who, uint32_t offset)
{
    if ( (NULL == who) || (who != me->reader) || (!me->rd_sd) || me->rd_again
        || (!kdrv_storage_mounted(KDRV_MEDIUM_SD)) )
    {
        KLOG_W(TAG, "a read again from %lu was asked with no card file open "
                    "for it", (unsigned long)offset);
        if ( (NULL != who) && (who == me->reader) )
        {
            reread_fail(me);
        }
        else
        {
            reread_refused(who);
        }
        return;
    }
    (void)kdrv_storage_close();
    for ( uint8_t i = 0U; STORAGE_BUFS > i; ++i )
    {
        me->lent[i] = false;
    }
    me->rd_failed = false;
    me->rd_off    = offset;
    if ( !sd_job_submit(me, SD_OP_REMOUNT, SD_THEN_REREAD) )
    {
        KLOG_W(TAG, "'%s' cannot be read again: no call to the card could "
                    "be made", me->rd_path);
        reread_fail(me);
        return;
    }
    me->rd_again = true;
    KLOG_W(TAG, "'%s': a chunk did not read; the card is mounted again to "
                "read from %lu once more", me->rd_path, (unsigned long)offset);
}

/**
 * @brief The remount of a read again returned: open the file again where the
 *        reader left it and send it two chunks, as its open and two reads would.
 *
 * With the reader gone meanwhile, or for the remount a close owed, there is
 * nothing to read: only the card's state is said.
 *
 * @param me The AO.
 * @param rc What the remount returned.
 */
static void reread_mounted(Storage * const me, kode_status_t rc)
{
    uint32_t size = 0U;

    if ( !me->rd_again )
    {
        if ( KODE_OK == rc )
        {
            KLOG_N(TAG, "the card is mounted again after a read failed on it");
        }
        else
        {
            KLOG_W(TAG, "the card did not mount again after a read failed on "
                        "it (rc=%d)", (int)rc);
        }
        return;
    }
    me->rd_again = false;
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "'%s' cannot be read again: the card did not mount again "
                    "(rc=%d)", me->rd_path, (int)rc);
        reread_fail(me);
        return;
    }
    if ( (kdrv_storage_open_path(me->rd_path, &size) != KODE_OK)
        || (kdrv_storage_seek(me->rd_off) != KODE_OK) )
    {
        KLOG_W(TAG, "'%s' cannot be read again: it would not open at %lu",
               me->rd_path, (unsigned long)me->rd_off);
        reread_fail(me);
        return;
    }
    KLOG_N(TAG, "'%s' is read again from %lu", me->rd_path, (unsigned long)me->rd_off);
    for ( uint8_t i = 0U; STORAGE_BUFS > i; ++i )
    {
        serve_read(me);
    }
}

static void sd_job_complete(Storage * const me, kode_status_t rc,
                            uint32_t value)
{
    switch ( me->sdj.then )
    {
        case SD_THEN_MOUNT: {
            if ( KODE_OK == rc )
            {
                KLOG_N(TAG, "sd mounted at %s",
                       kdrv_storage_mount_point(KDRV_MEDIUM_SD));
            }
            /* else: the driver already said why, and "no card" and "the
             * partition will not mount" are very different problems. */
            break;
        }
        case SD_THEN_UNMOUNT: {
            break;   /* the card's state says how it went */
        }
        case SD_THEN_SCRIPT: {
            sd_script_identify(me, rc);
            break;
        }
        case SD_THEN_READ4: {
            sd_test_read4_done(me, rc, value);
            break;
        }
        case SD_THEN_READ1_MOUNT: {
            sd_test_read1_mounted(me, rc);
            break;
        }
        case SD_THEN_READ1: {
            sd_test_read1_done(me, rc, value);
            break;
        }
        case SD_THEN_WRITE_MOUNT: {
            sd_test_write_mounted(me, rc);
            break;
        }
        case SD_THEN_VERDICT: {
            sd_test_finish(me);
            break;
        }
        case SD_THEN_PROBE_WRITE: {
            sd_verify_probe_written(me, rc);
            break;
        }
        case SD_THEN_PROBE_READ: {
            sd_verify_probe_read(me, rc);
            break;
        }
        case SD_THEN_ALIAS: {
            sd_verify_alias_done(me, rc);
            break;
        }
        case SD_THEN_FORMAT: {
            sd_verify_format_done(me, rc, value);
            break;
        }
        case SD_THEN_REMOUNT: {
            if ( KODE_OK == rc )
            {
                KLOG_N(TAG, "the card is mounted again after the write that "
                            "failed on it");
            }
            else
            {
                KLOG_W(TAG, "the card did not mount again (rc=%d)", (int)rc);
            }
            break;
        }
        case SD_THEN_NONE: {
            break;
        }
        case SD_THEN_REREAD: {
            reread_mounted(me, rc);
            break;
        }
#ifdef CONFIG_KODE_LOWPOWER
        case SD_THEN_REST: {
            if ( KODE_OK == rc )
            {
                KLOG_N(TAG, "card at rest for the app: unmounted, supply off");
            }
            /* Unmounted whatever the supply did: what is decided by a
             * mounted card must not be decided before it is back. */
            me->card_rested = true;
            lowpower_ready(me->lp_who, me->lp_round, KODE_OK != rc, "card supply");
            break;
        }
        case SD_THEN_BACK: {
            if ( kdrv_storage_mounted(KDRV_MEDIUM_SD) )
            {
                KLOG_N(TAG, "card back from the app's rest: mounted at %s",
                       kdrv_storage_mount_point(KDRV_MEDIUM_SD));
            }
            break;
        }
#endif
        default: {
            break;
        }
    }
}

/* ---- The AO -------------------------------------------------------------- */

void Storage_ctor(void)
{
    Storage * const me = &l_storage;
    QActive_ctor(&me->super, Q_STATE_CAST(&Storage_initial));
    me->reader = NULL;
    me->writer = NULL;
    me->rd_path[0] = '\0';
    me->rd_off     = 0U;
    me->rd_sd      = false;
    me->rd_failed  = false;
    me->rd_again   = false;
    me->card_told  = false;
    me->card_told_away = false;
    me->card_fresh = false;
    me->sweep_owed  = false;
    me->sweep_paced = false;
    kdrv_storage_names_close(&me->sweep_walk);    /* none open in a fresh AO */
    me->sweep_passes = 0U;
    me->t_phase = 0U;
    me->c_who  = NULL;
    me->p_who  = NULL;
    me->r_who  = NULL;
    me->r_open = false;
    me->g_who      = NULL;
    me->g_buf      = NULL;     /* a constructor over a used AO: the heap's now */
    me->g_json_len = 0U;
    me->g_icon_len = 0U;
    me->g_fresh    = false;
    me->g_medium   = APPDATA_MEDIUM_FS;
    me->g_spill    = false;
    me->g_full[0]  = '\0';
    me->x_who      = NULL;
    me->x_again    = false;
    me->x          = NULL;     /* as g_buf: the heap's now */
    me->f_who      = NULL;
    me->f_job      = APPFILES_JOB_PUT;
    (void)memset(&me->f_files, 0, sizeof(me->f_files));   /* as g_buf */
    (void)memset(&me->fr, 0, sizeof(me->fr));
    me->f_stage    = APPFILES_WRITE;
    me->f_held     = false;
    me->worker_up  = false;
    me->width_owed = false;
    me->remount_owed = false;
    me->sdj_stale  = 0U;
    (void)memset(&me->worker, 0, sizeof(me->worker));
    (void)memset(&me->sdj, 0, sizeof(me->sdj));
    QEQueue_init(&me->deferq, me->defer_sto, Q_DIM(me->defer_sto));
    storage_wait_init(&me->turn, &me->super, NULL, 0U, STORAGE_TURN_TO_SIG);
    storage_wait_init(&me->reads, &me->super, me->read_sto, Q_DIM(me->read_sto),
                      STORAGE_READ_TO_SIG);
    QTimeEvt_ctorX(&me->read_retry, &me->super, STORAGE_READ_RETRY_SIG, 0U);
    me->read_pause = false;
    me->read_final = false;
    me->read_tries = 0U;
    QTimeEvt_ctorX(&me->sdj_dl, &me->super, STORAGE_SDJOB_TO_SIG, 0U);
    QTimeEvt_ctorX(&me->w_pacer, &me->super, STORAGE_WRITE_NEXT_SIG, 0U);
    QTimeEvt_ctorX(&me->t_pacer, &me->super, STORAGE_TEST_NEXT_SIG, 0U);
    QTimeEvt_ctorX(&me->c_pacer, &me->super, STORAGE_CAT_NEXT_SIG, 0U);
    QTimeEvt_ctorX(&me->p_pacer, &me->super, STORAGE_COPY_NEXT_SIG, 0U);
    QTimeEvt_ctorX(&me->s_pacer, &me->super, STORAGE_SWEEP_NEXT_SIG, 0U);
    QTimeEvt_ctorX(&me->r_idle,  &me->super, STORAGE_RECV_IDLE_SIG, 0U);
    QTimeEvt_ctorX(&me->x_pacer, &me->super, STORAGE_APP_WIPE_NEXT_SIG, 0U);
    QTimeEvt_ctorX(&me->f_pacer, &me->super, APPFILES_PUT_NEXT_SIG, 0U);
#if CONFIG_KODE_LOWPOWER
    me->lp_who = KODE_LOWPOWER_WHO_NONE;
    me->lp_round    = 0U;
    me->card_rested = false;
#endif
}

AO_STORAGE(storage, KQP_AO_QUEUE_LEN, KQP_AO_STACK_LARGE);

#if CONFIG_KODEOS_AUTOTEST
/* ---- The self-test rows: registered by kaos_storage_register() ---------------- */

/** @brief The internal volume's row: AO_Storage judges it and answers TEST_RESULT_SIG. */
static bool storage_row_fs(void)
{
    storage_request(KDRV_MEDIUM_FS, STORAGE_OP_SELFTEST);
    return false;   /* the answer comes back as TEST_RESULT_SIG */
}

/**
 * @brief The card's row: AO_Storage judges it and answers TEST_RESULT_SIG.
 *
 * The card read on four data lines and again on one, then a
 * megabyte written to a file, read back and removed. Each phase is a record
 * of its own, and nothing already on the card is touched.
 *
 * @return false: the answer comes back as TEST_RESULT_SIG.
 */
static bool storage_row_sd(void)
{
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_SELFTEST);
    return false;
}
#endif

void kaos_storage_register(void)
{
#if CONFIG_KODEOS_AUTOTEST
    static const krow_t STORAGE_ROWS[] = {
        { "fs", AUTOTEST_ID_FS, storage_row_fs, KROW_ASYNC, AUTOTEST_G_NONE, KODE_TEST_ROW_BUDGET_MS,
          NULL, 0U, "Internal storage",
          "Storage not working",
          AUTOTEST_ORDER_FS },
        { "sd", AUTOTEST_ID_SD, storage_row_sd, KROW_ASYNC, AUTOTEST_G_NONE, KODE_SD_TEST_BUDGET_MS,
          NULL, 0U, "Card slot",
          "Slot not working",
          AUTOTEST_ORDER_SD },
        { "sd_user", AUTOTEST_ID_SD_USER, storage_row_sd, KROW_ASYNC, AUTOTEST_G_NONE,
          KODE_SD_TEST_BUDGET_MS,
          "sd", KROW_F_SKIP_NO_CARD, "Card slot",
          "Restart, then retry",
          AUTOTEST_ORDER_SD_USER },
    };

    kaos_require(krows_add(STORAGE_ROWS, sizeof(STORAGE_ROWS) / sizeof(STORAGE_ROWS[0])),
                 "storage rows");
#endif
#if CONFIG_KODEOS_CONSOLE
    kaos_require(kverbs_add(&storage_verbs), "storage verbs");
#endif
}

void kaos_storage_start(void)
{
    Storage_ctor();
    kaos_storage_register();
    AO_START(AO_Storage, storage, KODE_PRIO_STORAGE);
}

/**
 * @brief Claim the card and the filesystem, take the PSRAM buffers, start the card worker.
 *
 * @param me  The AO.
 * @param par Unused.
 * @return The transition to Storage_active.
 */
static QState Storage_initial(Storage * const me, void const * const par)
{
    (void)par;

    kaos_claim(KBSP_RES_SDMMC, me, "AO_Storage");
    kaos_claim(KBSP_RES_FATFS, me, "AO_Storage");
#if CONFIG_KODE_LOWPOWER
    me->lp_who = lowpower_join(&me->super, "storage");
    if ( KODE_LOWPOWER_WHO_NONE != me->lp_who )
    {
        QActive_subscribe(&me->super, LOWPOWER_ROUND_SIG);
    }
#endif

    /* PSRAM, and aligned: these are the source of DMA'd flash writes, and 64 KB
     * of internal RAM is not something to spend on a buffer that is idle most
     * of the time. */
    for ( uint8_t i = 0U; STORAGE_BUFS > i; ++i )
    {
        me->buf[i]  = khal_alloc_psram(STORAGE_PSRAM_ALIGN, STORAGE_CHUNK);
        me->lent[i] = false;
        if ( NULL == me->buf[i] )
        {
            KLOG_E(TAG, "no PSRAM for the streaming buffers; reads will fail");
        }
    }
    if ( kqp_worker_start(&me->worker, &me->super, STORAGE_SD_WORKER_NAME,
                         STORAGE_SD_WORKER_STACK, KODE_PRIO_STORAGE,
                         STORAGE_SD_WORKER_DEPTH, true) == KODE_OK )
    {
        me->worker_up = true;
    }
    else
    {
        KLOG_E(TAG, "the card worker would not start; the card cannot be "
                    "mounted or tested");
    }
    KLOG_I(TAG, "up; %ux%uKB streaming buffers in PSRAM",
           (unsigned)STORAGE_BUFS, (unsigned)(STORAGE_CHUNK / 1024U));
    return Q_TRAN(&Storage_active);
}

/**
 * @brief Hand the worker a mount or an unmount that a command asked for.
 *
 * @param me   The AO.
 * @param op   SD_OP_MOUNT or SD_OP_UNMOUNT.
 * @param then The matching SdThen.
 */
static void cmd_job(Storage * const me, SdOp op, SdThen then)
{
    if ( !sd_job_submit(me, op, then) )
    {
        KLOG_W(TAG, "the card could not be asked for; the request is refused");
    }
}

/**
 * @brief Do one command.
 *
 * @param me The AO.
 * @param c  The command.
 */
static void handle_cmd(Storage * const me, const StorageCmdEvt *c)
{
    kdrv_medium_t const medium = (kdrv_medium_t)c->medium;
    const char *const   what   = (KDRV_MEDIUM_SD == medium) ? "sd" : "fs";

    /* The card test walks the card between phases, and a rescan from the
     * launcher posts a mount or an unmount without knowing that. Dropping
     * those for the length of the run is what stops the card being pulled
     * out from under it; the console is busy for the same duration, so
     * nothing typed can arrive here either. */
    if ( (0U != me->t_phase) && (KDRV_MEDIUM_SD == medium)
        && ((storage_op_t)c->op != STORAGE_OP_SELFTEST)
        && ((storage_op_t)c->op != STORAGE_OP_VERIFY) )
    {
        KLOG_W(TAG, "the card test is running; the card is not free");
        return;
    }

    switch ( (storage_op_t)c->op )
    {
        case STORAGE_OP_MOUNT: {
            if ( KDRV_MEDIUM_SD == medium )
            {
                cmd_job(me, SD_OP_MOUNT, SD_THEN_MOUNT);
                break;
            }
            const char *mount = kdrv_storage_mount(medium);
            if ( NULL != mount )
            {
                KLOG_N(TAG, "%s mounted at %s", what, mount);
            }
            /* else: the driver already said why, and "no card" and "the
             * partition will not mount" are very different problems. */
            break;
        }
        case STORAGE_OP_UNMOUNT: {
            if ( busy(me) )
            {
                /* Usually a rescan's unmount+mount, which is fire-and-forget:
                 * refusing it stalls nothing, keeps the card mounted under the
                 * transfer already touching it, and is what the rescan of an
                 * install's own aftermath meets. */
                KLOG_D(TAG, "a transfer is in flight; %s unmount is refused",
                       what);
                break;
            }
            if ( KDRV_MEDIUM_SD == medium )
            {
                cmd_job(me, SD_OP_UNMOUNT, SD_THEN_UNMOUNT);
                break;
            }
            kdrv_storage_unmount(medium);
            break;
        }
        case STORAGE_OP_INFO: {
            /* The card/partition detail stays in the log (kdrv dumps it);
             * the mount state and usage go out as the event the console
             * closes `sd_info`/`fs_info` with. */
            kdrv_storage_dump(medium);
            StorageInfoEvt *ev = Q_NEW_X(StorageInfoEvt, 0U, STORAGE_INFO_SIG);
            if ( NULL != ev )
            {
                uint64_t total = 0U;
                uint64_t freeb = 0U;
                int32_t  mb    = 0;
                ev->medium      = (uint8_t)medium;
                ev->mounted     = kdrv_storage_mounted(medium);
                ev->why         = info_why(medium);
                ev->usage_known = (kdrv_storage_usage(medium, &total, &freeb)
                                   == KODE_OK);
                ev->total_kb    = kb_of(total);
                ev->free_kb     = kb_of(freeb);
                /* THE CARD, not the volume on it: the two match only when the
                 * card is formatted end to end. */
                ev->card_mb     = 0U;
                if ( (KDRV_MEDIUM_SD == medium)
                    && (kdrv_sd_get(KDRV_SD_CAPACITY_MB, &mb) == KODE_OK)
                    && (0 < mb) )
                {
                    ev->card_mb = (uint32_t)mb;
                }
                QACTIVE_PUBLISH(&ev->super, &me->super);
            }
            break;
        }
        case STORAGE_OP_LIST: {
            do_list(medium, c->images_only);
            if ( c->last )
            {
                list_end(NULL, false);
            }
            break;
        }
        case STORAGE_OP_VERIFY: {
            if ( KDRV_MEDIUM_SD != medium )
            {
                break;      /* the internal partition has no capacity to lie about */
            }
            sd_script_start(me, true);
            break;
        }
        case STORAGE_OP_SELFTEST: {
            if ( KDRV_MEDIUM_SD == medium )
            {
                /* The card's is the production row: five phases, its own
                 * records, and its own verdict when it is done. */
                sd_script_start(me, false);
                break;
            }
            if ( busy(me) )
            {
                /* Silent, like every other row this AO cannot start: the
                 * console's own budget turns an unanswered `test` into
                 * `result=timeout`, which is the honest word for "the
                 * partition is in use, ask again" here too. */
                KLOG_W(TAG, "a transfer is in flight; fs selftest is refused");
                break;
            }
            bool const ok = (kdrv_storage_selftest(medium) == KODE_OK);
            TestResultEvt *ev = Q_NEW_X(TestResultEvt, 0U, TEST_RESULT_SIG);
            if ( NULL != ev )
            {
                (void)snprintf(ev->name, sizeof(ev->name), "%s", what);
                ev->ok = ok;
                ev->origin = TEST_ORIGIN_AUTOTEST;
                QACTIVE_PUBLISH(&ev->super, &me->super);
            }
            break;
        }
        default: {
            break;
        }
    }
}

#if CONFIG_KODE_LOWPOWER
/**
 * @brief LOWPOWER_ROUND_SIG: files closed and the card idle, or busy; answer once.
 *
 * A round of the board leaves the card as it is. An app's rest (the round's
 * @c parts) also unmounts it and switches its supply off, and is answered
 * when the worker has done both.
 *
 * @param me The AO.
 * @param r  The round.
 */
static void storage_round(Storage * const me, const LowPowerRoundEvt * const r)
{
    if ( (NULL != me->writer) || me->r_open )
    {
        lowpower_ready(me->lp_who, r->round, true, "file write");
    }
    else if ( (NULL != storage_fetch_running) && storage_fetch_running() )
    {
        /* The radio would rest with the board, and the body with it. */
        lowpower_ready(me->lp_who, r->round, true, "download");
    }
    else if ( busy(me) || me->sdj.busy )
    {
        lowpower_ready(me->lp_who, r->round, true, "storage busy");
    }
    else if ( 0U == r->parts )
    {
        lowpower_ready(me->lp_who, r->round, false, NULL);
    }
    else if ( sd_job_submit(me, SD_OP_REST, SD_THEN_REST) )
    {
        me->lp_round = r->round;
    }
    else
    {
        lowpower_ready(me->lp_who, r->round, true, "storage busy");
    }
}
#endif /* CONFIG_KODE_LOWPOWER */

/**
 * @brief Give back the pieces of an icon that were taken, and forget them.
 * @param ic The pieces: KODE_APP_ICON_PIECES slots, NULL where none is held.
 */
static void icon_pieces_give(AppDataIconEvt **ic)
{
    for ( uint8_t s = 0U; KODE_APP_ICON_PIECES > s; ++s )
    {
        if ( NULL != ic[s] )
        {
            QF_gc(&ic[s]->super);
            ic[s] = NULL;
        }
    }
}

/**
 * @brief Take every piece of an icon from the icon pool, or none.
 *
 * Half an icon would be drawn wrong rather than not drawn. The pool holds one
 * icon's pieces, so they are short whenever the last icon is still with its
 * reader.
 *
 * @param ic The pieces: KODE_APP_ICON_PIECES slots; every one is NULL on a
 *           failure.
 * @return true when all were taken.
 */
static bool icon_pieces_take(AppDataIconEvt **ic)
{
    bool taken = true;

    for ( uint8_t s = 0U; KODE_APP_ICON_PIECES > s; ++s )
    {
        ic[s] = Q_NEW_X(AppDataIconEvt, 0U, APPDATA_ICON_SIG);
        taken = taken && (NULL != ic[s]);
    }
    if ( !taken )
    {
        icon_pieces_give(ic);
    }
    return taken;
}

/**
 * @brief Keep the folder read being served to try again, at the head of the
 *        reads that wait, because the icon pool had no room for its icon.
 *
 * It goes back to the front so the reads behind it keep their order, and the
 * reads wait with it until the pause is over. The reader of the last icon
 * hands the pieces back without a word, so it tries again after each pause, as
 * many times as fit in KODE_STORAGE_TURN_MS; a try that finds the pieces still
 * short looks at the pool and nothing else, so it does not keep this AO from
 * the reader that has to free them. The reads that wait behind it have the
 * bound of their own.
 *
 * @param me The AO.
 * @param e  The request being served.
 * @return true when it is kept; false when the tries are used up, the bound
 *         has passed or the wait has no room, and it has to be answered busy.
 */
static bool read_retry_hold(Storage * const me, QEvt const * const e)
{
    bool kept = false;

    if ( !me->read_final && (STORAGE_ICON_TRIES > me->read_tries)
        && (0U < QEQueue_getFree(&me->reads.q)) )
    {
        QEQueue_postLIFO(&me->reads.q, e, (uint_fast8_t)me->super.prio);
        (void)QTimeEvt_rearm(&me->read_retry,
                             KQP_TICKS_PER_MS(KODE_STORAGE_ICON_RETRY_MS));
        me->read_tries += 1U;
        me->read_pause  = true;
        kept            = true;
    }
    return kept;
}

/** @brief Serve one event. */
static QState Storage_serve(Storage * const me, QEvt const * const e)
{
    QState status;
    switch ( e->sig )
    {
        case STORAGE_LIST_PAGE_SIG: {
            StorageListPageEvt const * const pg = Q_EVT_CAST(StorageListPageEvt);
            if ( NULL == pg->who )
            {
                KLOG_W(TAG, "a page of the image listing named nobody to send it to");
            }
            else
            {
                do_list_apps(pg->skip, pg->who);
            }
            status = Q_HANDLED();
            break;
        }
        case STORAGE_CMD_SIG: {
            StorageCmdEvt const * const c = Q_EVT_CAST(StorageCmdEvt);

            handle_cmd(me, c);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_SDJOB_DONE_SIG: {
            sd_job_done(me, Q_EVT_CAST(KqpWorkerDoneEvt));
            card_remount_owed(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_SDJOB_TO_SIG: {
            sd_job_deadline(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_OPEN_REQ_SIG: {
            StorageOpenEvt const * const req = Q_EVT_CAST(StorageOpenEvt);
            uint32_t      size   = 0U;
            kdrv_medium_t medium = KDRV_MEDIUM_FS;
            kode_status_t st     = KODE_DENIED;
            bool const    held   = busy(me);

            if ( held )
            {
                busy_say(me, req->name);
            }
            else if ( '/' == req->name[0] )
            {
                /* An absolute path names its volume: open exactly that file,
                 * as write_begin() writes exactly where a path says. */
                st = kdrv_storage_open_path(req->name, &size);
                medium = kdrv_storage_medium_of(req->name);
                if ( KODE_OK == st )
                {
                    me->reader = req->who;
                    reader_note(me, req->name, medium);
                }
            }
            else
            {
                st = kdrv_storage_open(req->name, &size, &medium);
                if ( KODE_OK == st )
                {
                    me->reader = req->who;
                    reader_note(me, req->name, medium);
                }
            }

            StorageOpenRspEvt *rsp = Q_NEW_X(StorageOpenRspEvt, 0U,
                                             STORAGE_OPEN_RSP_SIG);
            if ( NULL != rsp )
            {
                rsp->size   = size;
                rsp->status = (uint8_t)st;
                rsp->medium = (uint8_t)medium;
                rsp->busy   = held;
                QACTIVE_POST(req->who, &rsp->super, &me->super);
            }
            else
            {
                /* Answered all the same, from a static event: an open nobody
                 * heard would keep the reader for a client that never knew it
                 * had it, and AO_Radio has no deadline of its own to give up
                 * by. So the open is undone and refused. */
                static const StorageOpenRspEvt s_open_dry_evt = {
                    QEVT_INITIALIZER(STORAGE_OPEN_RSP_SIG), 0U,
                    (uint8_t)KODE_NO_RESOURCES, (uint8_t)KDRV_MEDIUM_FS, false
                };
                KLOG_E(TAG, "out of events; the open of '%s' is undone",
                       req->name);
                if ( KODE_OK == st )
                {
                    close_file(me);
                }
                QACTIVE_POST(req->who, &s_open_dry_evt.super, &me->super);
            }
            status = Q_HANDLED();
            break;
        }
        case STORAGE_DESC_REQ_SIG: {
            StorageDescReqEvt const * const req = Q_EVT_CAST(StorageDescReqEvt);
            static uint8_t prefix[KAPP_PREFIX_LEN];
            kode_status_t  st = KODE_DENIED;
            uint32_t       size = 0U;
            kdrv_medium_t  medium = KDRV_MEDIUM_FS;
            size_t         got = 0U;

            /* A manifest is never worth displacing a transfer in flight, in
             * either direction: it waits for it (Storage_active), and is
             * refused like this only when the wait is full or has run out. */
            if ( busy(me) )
            {
                KLOG_D(TAG, "busy; manifest of '%s' refused", req->name);
            }
            else
            {
                /* A path names its volume; a bare name is searched for. */
                if ( '/' == req->name[0] )
                {
                    st = kdrv_storage_open_path(req->name, &size);
                }
                else
                {
                    st = kdrv_storage_open(req->name, &size, &medium);
                }
                if ( KODE_OK == st )
                {
                    /* Read and close inside this one step. The reader slot is
                     * deliberately not taken: nothing outside this case can leave
                     * the file open, so nothing outside it can strand the system. */
                    st = kdrv_storage_read(prefix, sizeof(prefix), &got);
                    (void)kdrv_storage_close();
                }
            }

            StorageDescRspEvt *rsp = Q_NEW_X(StorageDescRspEvt, 0U,
                                             STORAGE_DESC_RSP_SIG);
            if ( NULL != rsp )
            {
                (void)memset(rsp->project, 0, sizeof(rsp->project));
                (void)memset(rsp->version, 0, sizeof(rsp->version));
                (void)memset(rsp->display, 0, sizeof(rsp->display));
                (void)memset(rsp->category, 0, sizeof(rsp->category));
                (void)memset(rsp->build, 0, sizeof(rsp->build));
                rsp->chip = 0U;
                (void)snprintf(rsp->name, sizeof(rsp->name), "%s", req->name);
                rsp->status = (uint8_t)st;

                if ( (KODE_OK == st) && (KAPP_PREFIX_LEN <= got) )
                {
                    (void)kapp_project_name(prefix, got, rsp->project,
                                            sizeof(rsp->project));
                    /* The version beside the name, from the same descriptor:
                     * what `app_list files=on` prints for a file. */
                    (void)kapp_idf_desc(prefix, got, NULL, 0U, rsp->version,
                                        sizeof(rsp->version), NULL, 0U, NULL, 0U);
                    (void)kapp_build_id(prefix, got, rsp->build);
                    /* Left at 0 when the front is no image header. */
                    (void)kapp_image_chip(prefix, got, &rsp->chip);
                    kapp_desc_t man;
                    if ( kapp_desc_parse(prefix, got, &man) == KODE_OK )
                    {
                        (void)snprintf(rsp->display, sizeof(rsp->display), "%s",
                                       man.name);
                        (void)snprintf(rsp->category, sizeof(rsp->category), "%s",
                                       man.category);
                    }
                    /* As in kdrv_apps.c: the override wins over what the image
                     * says. rsp->project comes from IDF's own descriptor, so this
                     * runs even when the parse above failed. */
                    (void)kapp_cat_resolve(rsp->project, rsp->category,
                                           sizeof(rsp->category));
                }
                QACTIVE_POST(req->who, &rsp->super, &me->super);
            }
            status = Q_HANDLED();
            break;
        }
        case APPDATA_REQ_SIG: {
            AppDataReqEvt const * const req = Q_EVT_CAST(AppDataReqEvt);
            AppDataFieldsEvt *f = NULL;
            /* A static: 1 KB the parser walks wants internal RAM. The
             * 48 KB icon is only copied out of, so it is in PSRAM. */
            static char     json[KAPP_DATA_JSON_MAX + 1U];
            AppDataIconEvt *ic[KODE_APP_ICON_PIECES] = { NULL };
            char            folder[APPDATA_FOLDER_MAX];
            char            path[APPDATA_PATH_MAX];
            kapp_data_t     d;

            /* A read that waited for the pieces of an icon looks at the pool
             * before it does anything else: nothing is read, and no event is
             * taken, until the pieces are there. They are kept from here. */
            if ( (0U < me->read_tries) && !me->read_final
                && !icon_pieces_take(ic) && read_retry_hold(me, e) )
            {
                status = Q_HANDLED();
                break;
            }
            f = Q_NEW_X(AppDataFieldsEvt, 0U, APPDATA_FIELDS_SIG);
            if ( NULL == f )
            {
                icon_pieces_give(ic);
                KLOG_E(TAG, "out of events; the folder of '%s' is answered busy",
                       req->project);
                appdata_answer_busy(req->who);
                status = Q_HANDLED();
                break;
            }
            /* From the first payload field, never from the top: the header
             * Q_NEW_X just wrote is what makes this event recyclable. */
            (void)memset(f->project, 0,
                         sizeof(*f) - offsetof(AppDataFieldsEvt, project));
            (void)snprintf(f->project, sizeof(f->project), "%s", req->project);
            f->medium      = (uint8_t)APPDATA_MEDIUM_NONE;
            f->json_status = (uint8_t)KAPP_JSON_NONE;
            f->icon_status = (uint8_t)APPDATA_ICON_NONE;
            (void)memset(&d, 0, sizeof(d));
            folder[0] = '\0';

            /* First ask, and only then: a firmware whose launcher never
             * opens an app folder never pays the 48 KB. Never released -
             * the next request would only take it again, and a buffer that
             * comes and goes is a fragmentation source for no gain. */
            if ( NULL == me->icon )
            {
                me->icon = (uint8_t *)khal_alloc_psram(STORAGE_PSRAM_ALIGN, KAPP_ICON_BYTES);
                if ( (NULL == me->icon) && !me->icon_warned )
                {
                    me->icon_warned = true;
                    KLOG_W(TAG, "no PSRAM for the icon buffer; "
                                "icons go unanswered");
                }
            }

            if ( busy(me) )
            {
                /* A folder is never worth displacing a transfer: a read
                 * waits for it (Storage_active), and is answered like this
                 * only when the wait is full or has run out. */
                KLOG_D(TAG, "busy; the folder of '%s' is refused", req->project);
                f->icon_status = (uint8_t)APPDATA_ICON_BUSY;
            }
            else
            {
                /* Internal first, card second, the first folder found used
                 * whole (https://docs.kode.diy/sdk/kdrv/apps). A folder is
                 * found when it has its app.json: an empty or icon-only one
                 * is no data, and hides nothing. */
                static const AppDataMedium ORDER[2] = { APPDATA_MEDIUM_FS,
                                                        APPDATA_MEDIUM_SD };
                for ( uint8_t i = 0U;
                     (2U > i) && ((uint8_t)APPDATA_MEDIUM_NONE == f->medium);
                     ++i )
                {
                    kdrv_stat_t         st;
                    kdrv_medium_t const km = (APPDATA_MEDIUM_FS == ORDER[i])
                                           ? KDRV_MEDIUM_FS : KDRV_MEDIUM_SD;
                    if ( !kdrv_storage_mounted(km)
                        || !appdata_folder_path(folder, sizeof(folder), ORDER[i],
                                                req->project) )
                    {
                        continue;
                    }
                    if ( appdata_file_path(path, folder, APPDATA_JSON_NAME)
                        && (kdrv_storage_stat(path, &st) == KODE_OK)
                        && st.exists && !st.is_dir )
                    {
                        f->medium = (uint8_t)ORDER[i];
                    }
                }
            }

            if ( (uint8_t)APPDATA_MEDIUM_NONE != f->medium )
            {
                size_t   got  = 0U;
                uint32_t size = 0U;

                (void)snprintf(path, sizeof(path), "%s/" APPDATA_JSON_NAME, folder);
                if ( appdata_read_file(path, json, sizeof(json), &got, &size) )
                {
                    f->json_status = (KAPP_DATA_JSON_MAX < size)
                                   ? (uint8_t)KAPP_JSON_SIZE
                                   : (uint8_t)kapp_data_parse(json, got, &d);
                }
                if ( (uint8_t)KAPP_JSON_OK == f->json_status )
                {
                    (void)snprintf(f->name, sizeof(f->name), "%s", d.name);
                    (void)snprintf(f->category, sizeof(f->category), "%s",
                                   d.category);
                    (void)snprintf(f->version, sizeof(f->version), "%s",
                                   d.version);
                    (void)snprintf(f->description, sizeof(f->description), "%s",
                                   d.description);
                    f->color_valid = d.color_valid;
                    (void)memcpy(f->color, d.color, sizeof(f->color));
                }

                /* The icon: the path the file names, else icon.k64 beside it. */
                (void)snprintf(path, sizeof(path), "%s/%s", folder,
                               ('\0' != d.icon[0]) ? d.icon : APPDATA_ICON_NAME);
                if ( NULL == me->icon )
                {
                    /* The same answer a transfer gets: nothing is wrong with
                     * the folder, this AO just cannot read it right now. */
                    f->icon_status = (uint8_t)APPDATA_ICON_BUSY;
                }
                else if ( !appdata_read_file(path, me->icon, KAPP_ICON_BYTES,
                                            &got, &size) )
                {
                    f->icon_status = ('\0' != d.icon[0])
                                   ? (uint8_t)APPDATA_ICON_PATH
                                   : (uint8_t)APPDATA_ICON_NONE;
                }
                else if ( size != got )
                {
                    /* Longer than the block: not all of it was read. */
                    f->icon_status = (uint8_t)APPDATA_ICON_SIZE;
                }
                else if ( !kapp_icon_widen(me->icon, got) )
                {
                    /* Neither size. A file of either is brought up to
                     * KAPP_ICON_BYTES by this call, here and nowhere else. */
                    f->icon_status = (uint8_t)APPDATA_ICON_SIZE;
                }
                else
                {
                    f->icon_status = (uint8_t)APPDATA_ICON_OK;
                }
            }

            /* All the pieces or none, and taken BEFORE the fields event
             * goes out: half an icon would be drawn wrong rather than not
             * drawn, and the status has to be true when the asker reads it.
             * Pieces taken at the top of a retry are used, or given back when
             * there turned out to be no icon. */
            if ( (uint8_t)APPDATA_ICON_OK != f->icon_status )
            {
                icon_pieces_give(ic);
            }
            else if ( (NULL == ic[0]) && !icon_pieces_take(ic) )
            {
                /* The last icon is still with its reader and its pieces go
                 * back without a word, so the read waits for a pause and
                 * tries again, within the bound; the fields event was not
                 * posted and goes back. */
                if ( read_retry_hold(me, e) )
                {
                    QF_gc(&f->super);
                    status = Q_HANDLED();
                    break;
                }
                f->icon_status = (uint8_t)APPDATA_ICON_BUSY;
            }
            else
            {
                /* The icon has its pieces. */
            }

            QACTIVE_POST(req->who, &f->super, &me->super);

            for ( uint8_t s = 0U; (KODE_APP_ICON_PIECES > s) && (NULL != ic[s]); ++s )
            {
                (void)memset(ic[s]->project, 0, sizeof(ic[s]->project));
                (void)snprintf(ic[s]->project, sizeof(ic[s]->project), "%s",
                               req->project);
                ic[s]->seq = s;
                (void)memcpy(ic[s]->data,
                             &me->icon[(size_t)s * KODE_APP_ICON_PIECE],
                             KODE_APP_ICON_PIECE);
                QACTIVE_POST(req->who, &ic[s]->super, &me->super);
            }
            {
                static const QEvt end = QEVT_INITIALIZER(APPDATA_END_SIG);
                QACTIVE_POST(req->who, &end, &me->super);
            }
            me->read_tries = 0U;
            status = Q_HANDLED();
            break;
        }
        case APPDATA_RM_REQ_SIG: {
            appdata_rm_begin(me, Q_EVT_CAST(AppDataReqEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_APP_WIPE_REQ_SIG: {
            wipe_begin(me, Q_EVT_CAST(AppDataReqEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_APP_WIPE_NEXT_SIG: {
            wipe_step(me);
            status = Q_HANDLED();
            break;
        }
        case APPDATA_PUT_REQ_SIG: {
            appdata_put_begin(me, Q_EVT_CAST(AppDataPutEvt));
            status = Q_HANDLED();
            break;
        }
        case APPDATA_PUT_NEXT_SIG: {
            appdata_put_icon(me);
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PLAN_REQ_SIG: {
            appfiles_plan_begin(me, Q_EVT_CAST(AppFilesPlanEvt));
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PUT_REQ_SIG: {
            appfiles_put_begin(me, Q_EVT_CAST(AppFilesPutEvt));
            status = Q_HANDLED();
            break;
        }
        case APPFILES_PUT_NEXT_SIG: {
            appfiles_put_step(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_READ_REQ_SIG: {
            serve_read(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_NEXT_SIG: {
            uint8_t const idx = Q_EVT_CAST(StorageBufEvt)->idx;
            if ( STORAGE_BUFS > idx )
            {
                me->lent[idx] = false;
            }
            serve_read(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_CLOSE_REQ_SIG: {
            /* This ends a read, and only a read. Any AO can post it, so the
             * guard is all that stops one AO ending another's transfer: closing
             * under a write or a copy would leave the asker, the pacer and the
             * lent buffer dangling, which only write_finish()/copy_finish()
             * clean up. */
            if ( NULL != me->writer )
            {
                KLOG_W(TAG, "close ignored: a write to '%s' is in flight",
                       me->w_name);
            }
            else if ( NULL != me->p_who )
            {
                KLOG_W(TAG, "close ignored: a copy to '%s' is in flight",
                       me->p_dst);
            }
            else if ( NULL != me->r_who )
            {
                /* Closing under a `file_put` would write every chunk still
                 * to arrive into a closed handle, and end with `>ok`. */
                KLOG_W(TAG, "close ignored: a file is arriving at '%s'",
                       me->r_path);
            }
            else
            {
                /* A card file that failed a chunk leaves FATFS in error until
                 * the card is mounted again: the next read of the card would
                 * meet it, so the remount is paid now. */
                bool const owed = me->rd_failed && me->rd_sd
                                  && kdrv_storage_mounted(KDRV_MEDIUM_SD);

                close_file(me);
                if ( owed && !sd_job_submit(me, SD_OP_REMOUNT, SD_THEN_REREAD) )
                {
                    me->remount_owed = true;
                }
            }
            status = Q_HANDLED();
            break;
        }
        case STORAGE_REREAD_REQ_SIG: {
            StorageRereadEvt const * const q = Q_EVT_CAST(StorageRereadEvt);

            reread_begin(me, q->who, q->offset);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_FIELD_REQ_SIG: {
            StorageFieldReqEvt const * const q = Q_EVT_CAST(StorageFieldReqEvt);
            int32_t value = q->value;

            /* Two statements: field_do() writes `value`, and C leaves the order
             * of argument evaluation unspecified. Do not merge them. */
            kode_status_t const rc = field_do(q, &value);
            field_answer(q, rc, value);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_PATH_REQ_SIG: {
            handle_path_req(me, Q_EVT_CAST(StoragePathEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_PAIR_REQ_SIG: {
            handle_pair_req(me, Q_EVT_CAST(StoragePairEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_TEXT_REQ_SIG: {
            handle_text_req(me, Q_EVT_CAST(StorageTextEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_WRITE_REQ_SIG: {
            write_begin(me, Q_EVT_CAST(StorageWriteEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_WRITE_NEXT_SIG: {
            write_chunk(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_SWEEP_NEXT_SIG: {
            /* The pause is over: the pass is made when this event has been served. */
            me->sweep_paced = false;
            status = Q_HANDLED();
            break;
        }
        case STORAGE_WRITE_ABANDON_REQ_SIG: {
            write_abandon(me, Q_EVT_CAST(StorageWriteAbandonEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_TEST_NEXT_SIG: {
            sd_test_step(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_CAT_NEXT_SIG: {
            cat_step(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_COPY_NEXT_SIG: {
            copy_step(me);
            status = Q_HANDLED();
            break;
        }
        case STORAGE_RECV_REQ_SIG: {
            recv_begin(me, Q_EVT_CAST(StorageRecvEvt));
            status = Q_HANDLED();
            break;
        }
        case CONSOLE_RAW_RSP_SIG: {
            recv_armed(me, Q_EVT_CAST(ConsoleRawRspEvt)->status);
            status = Q_HANDLED();
            break;
        }
        case RECV_DATA_SIG: {
            /* Posted by AO_Log's reader task, not by an Active Object - the
             * one signal in this file that does not come from a peer. */
            recv_data(me, Q_EVT_CAST(RecvDataEvt));
            status = Q_HANDLED();
            break;
        }
        case STORAGE_RECV_IDLE_SIG: {
            recv_stall(me);
            status = Q_HANDLED();
            break;
        }
#if CONFIG_KODE_LOWPOWER
        case LOWPOWER_ROUND_SIG: {
            storage_round(me, Q_EVT_CAST(LowPowerRoundEvt));
            status = Q_HANDLED();
            break;
        }
#endif
        default: {
            status = Q_SUPER(&QHsm_top);
            break;
        }
    }
    return status;
}

/* ---- Requests held while a call to the card is out ------------------------
 * A request that could touch the card waits for the call to return, so the
 * card is never mounted, unmounted or read raw while something else walks its
 * volume, and the VFS never sees a task inside it when the card goes. A
 * request for the internal partition is served at once.
 */

/**
 * @brief Whether @p path is on the internal partition and nowhere else.
 * @param path A virtual path.
 * @return true for a path under the partition's prefix; false for the card's,
 *         for the root (which lists both) and for anything that names neither.
 */
static bool path_is_fs(const char *path)
{
    return kdrv_storage_medium_of(path) == KDRV_MEDIUM_FS;
}

/**
 * @brief Whether serving @p e could touch the card.
 *
 * A bare file name is the flat vocabulary, which may go to the card first,
 * so it is the card's, and so is a data folder's put. A listing of the partition
 * is the card's too while one of the card's is held: a rescan posts the two in
 * order and the second ends the burst, so it must not overtake the first.
 *
 * @param me The AO.
 * @param e  The event.
 * @return true when it must wait for a call to the card to return.
 */
static bool needs_card(const Storage * const me, QEvt const * const e)
{
    bool card = false;

    switch ( e->sig )
    {
        case STORAGE_CMD_SIG: {
            StorageCmdEvt const * const c = Q_EVT_CAST(StorageCmdEvt);

            card = ((uint8_t)KDRV_MEDIUM_SD == c->medium)
                || (((storage_op_t)c->op == STORAGE_OP_LIST)
                    && !QEQueue_isEmpty(&me->deferq));
            break;
        }
        case STORAGE_OPEN_REQ_SIG: {
            const char *const name = Q_EVT_CAST(StorageOpenEvt)->name;

            card = ('/' != name[0]) || !path_is_fs(name);
            break;
        }
        case STORAGE_REREAD_REQ_SIG: {
            card = true;   /* it mounts the card again */
            break;
        }
        case STORAGE_WRITE_REQ_SIG: {
            const char *const name = Q_EVT_CAST(StorageWriteEvt)->name;

            card = ('/' != name[0]) || !path_is_fs(name);
            break;
        }
        case STORAGE_DESC_REQ_SIG:
        case APPDATA_REQ_SIG:
        case APPDATA_PUT_REQ_SIG:
        case APPFILES_PLAN_REQ_SIG:
        case APPFILES_PUT_REQ_SIG:
        case APPDATA_RM_REQ_SIG:
        case STORAGE_APP_WIPE_REQ_SIG:
        case STORAGE_FIELD_REQ_SIG:
        case STORAGE_LIST_PAGE_SIG: {
            /* A page walks the card first, and the first one comes right
             * behind the remount storage_list_request() asked for. */
            card = true;
            break;
        }
        case STORAGE_PATH_REQ_SIG: {
            card = !path_is_fs(Q_EVT_CAST(StoragePathEvt)->path);
            break;
        }
        case STORAGE_PAIR_REQ_SIG: {
            StoragePairEvt const * const q = Q_EVT_CAST(StoragePairEvt);

            card = !path_is_fs(q->src) || !path_is_fs(q->dst);
            break;
        }
        case STORAGE_TEXT_REQ_SIG: {
            card = !path_is_fs(Q_EVT_CAST(StorageTextEvt)->path);
            break;
        }
        case STORAGE_RECV_REQ_SIG: {
            card = !path_is_fs(Q_EVT_CAST(StorageRecvEvt)->path);
            break;
        }
        case CONSOLE_RAW_RSP_SIG: {
            /* The console has armed the wire for a file_put: the destination
             * is opened now, and on the card that may mount it. */
            card = (NULL != me->r_who) && !path_is_fs(me->r_path);
            break;
        }
        default: {
            break;
        }
    }
    return card;
}

/**
 * @brief Refuse a request the hold queue has no room for, the way this AO
 *        refuses what it cannot serve now: an answer that says no, never a
 *        silence.
 *
 * @param me The AO.
 * @param e  The request.
 * @return true when it was refused and answered; false for an event that has
 *         no refusal (the console's arming answer), which is then served.
 */
static bool card_refuse(Storage * const me, QEvt const * const e)
{
    bool refused = true;

    switch ( e->sig )
    {
        case STORAGE_CMD_SIG: {
            StorageCmdEvt const * const c = Q_EVT_CAST(StorageCmdEvt);

            KLOG_W(TAG, "the card is busy; the request is refused");
            if ( ((storage_op_t)c->op == STORAGE_OP_SELFTEST)
                && ((uint8_t)KDRV_MEDIUM_SD == c->medium) )
            {
                sd_test_result(me, false);
            }
            else if ( (storage_op_t)c->op == STORAGE_OP_VERIFY )
            {
                sd_verify_result(me, false);
            }
            else if ( (storage_op_t)c->op == STORAGE_OP_INFO )
            {
                /* `sd_info` closes on this event: the card's state as far as
                 * it can be known without asking the volume, and no usage. */
                StorageInfoEvt *ev = Q_NEW_X(StorageInfoEvt, 0U,
                                             STORAGE_INFO_SIG);

                if ( NULL != ev )
                {
                    ev->medium      = c->medium;
                    ev->mounted     = kdrv_storage_mounted(
                                          (kdrv_medium_t)c->medium);
                    ev->why         = info_why((kdrv_medium_t)c->medium);
                    ev->usage_known = false;
                    ev->total_kb    = 0U;
                    ev->free_kb     = 0U;
                    ev->card_mb     = 0U;
                    QACTIVE_PUBLISH(&ev->super, &me->super);
                }
            }
            else if ( ((storage_op_t)c->op == STORAGE_OP_LIST) && c->last )
            {
                static const QEvt end_evt = QEVT_INITIALIZER(STORAGE_LIST_END_SIG);

                QACTIVE_PUBLISH(&end_evt, &me->super);
            }
            else
            {
                /* nothing to say: the medium's state says it */
            }
            break;
        }
        case STORAGE_OPEN_REQ_SIG: {
            StorageOpenEvt const * const req = Q_EVT_CAST(StorageOpenEvt);
            StorageOpenRspEvt *rsp = Q_NEW_X(StorageOpenRspEvt, 0U,
                                             STORAGE_OPEN_RSP_SIG);

            KLOG_W(TAG, "the card is busy; '%s' refused", req->name);
            if ( NULL != rsp )
            {
                rsp->size   = 0U;
                rsp->status = (uint8_t)KODE_DENIED;
                rsp->medium = (uint8_t)KDRV_MEDIUM_FS;
                QACTIVE_POST(req->who, &rsp->super, &me->super);
            }
            break;
        }
        case STORAGE_LIST_PAGE_SIG: {
            /* The asker is waiting on the page's end: the end of an empty
             * page is the answer, and the listing stops there. A page that
             * names nobody has nobody to answer, and list_end() would
             * publish it to every subscriber instead. */
            QActive * const who = Q_EVT_CAST(StorageListPageEvt)->who;

            KLOG_W(TAG, "the card is busy; a page of the image listing is refused");
            if ( NULL != who )
            {
                list_end(who, false);
            }
            break;
        }
        case STORAGE_DESC_REQ_SIG: {
            StorageDescReqEvt const * const req = Q_EVT_CAST(StorageDescReqEvt);
            StorageDescRspEvt *rsp = Q_NEW_X(StorageDescRspEvt, 0U,
                                             STORAGE_DESC_RSP_SIG);

            KLOG_D(TAG, "the card is busy; manifest of '%s' refused", req->name);
            if ( NULL != rsp )
            {
                (void)memset(rsp->project, 0, sizeof(rsp->project));
                (void)memset(rsp->version, 0, sizeof(rsp->version));
                (void)memset(rsp->display, 0, sizeof(rsp->display));
                (void)memset(rsp->category, 0, sizeof(rsp->category));
                (void)memset(rsp->build, 0, sizeof(rsp->build));
                (void)snprintf(rsp->name, sizeof(rsp->name), "%s", req->name);
                rsp->status = (uint8_t)KODE_DENIED;
                QACTIVE_POST(req->who, &rsp->super, &me->super);
            }
            break;
        }
        case APPDATA_REQ_SIG: {
            AppDataReqEvt const * const req = Q_EVT_CAST(AppDataReqEvt);
            AppDataFieldsEvt *f = Q_NEW_X(AppDataFieldsEvt, 0U,
                                          APPDATA_FIELDS_SIG);

            KLOG_D(TAG, "the card is busy; the folder of '%s' is refused",
                   req->project);
            if ( NULL != f )
            {
                static const QEvt end = QEVT_INITIALIZER(APPDATA_END_SIG);

                (void)memset(f->project, 0,
                             sizeof(*f) - offsetof(AppDataFieldsEvt, project));
                (void)snprintf(f->project, sizeof(f->project), "%s",
                               req->project);
                f->medium      = (uint8_t)APPDATA_MEDIUM_NONE;
                f->json_status = (uint8_t)KAPP_JSON_NONE;
                f->icon_status = (uint8_t)APPDATA_ICON_BUSY;
                QACTIVE_POST(req->who, &f->super, &me->super);
                QACTIVE_POST(req->who, &end, &me->super);
            }
            break;
        }
        case APPDATA_RM_REQ_SIG: {
            AppDataReqEvt const * const req = Q_EVT_CAST(AppDataReqEvt);
            AppDataRmRspEvt *rsp = Q_NEW_X(AppDataRmRspEvt, 0U,
                                           APPDATA_RM_RSP_SIG);

            KLOG_W(TAG, "the card is busy; the folder of '%s' stays",
                   req->project);
            if ( NULL != rsp )
            {
                /* Named, as every answer is: the asker takes only the one
                 * for the delete it has in flight. */
                (void)snprintf(rsp->project, sizeof(rsp->project), "%s",
                               req->project);
                rsp->status = (uint8_t)KODE_DENIED;
                QACTIVE_POST(req->who, &rsp->super, &me->super);
            }
            break;
        }
        case APPDATA_PUT_REQ_SIG: {
            AppDataPutEvt const * const req = Q_EVT_CAST(AppDataPutEvt);

            /* The buffer is this AO's from the post; busy, so it is asked
             * again. */
            KLOG_W(TAG, "the card is busy; the data folder of '%s' is not "
                        "written", req->project);
            if ( NULL != req->buf )
            {
                khal_free(req->buf);
            }
            appdata_put_answer(req->who, req->project, KODE_DENIED, true);
            break;
        }
        case APPFILES_PLAN_REQ_SIG: {
            AppFilesPlanEvt const * const req = Q_EVT_CAST(AppFilesPlanEvt);

            KLOG_W(TAG, "the card is busy; where the files of '%s' go is not "
                        "weighed", req->project);
            appfiles_plan_answer(req->who, req->project, KODE_DENIED,
                                 APPDATA_MEDIUM_NONE, true, req->tag);
            break;
        }
        case APPFILES_PUT_REQ_SIG: {
            AppFilesPutEvt const * const req = Q_EVT_CAST(AppFilesPutEvt);
            kfw_files_t files = req->files;

            /* The buffer is this AO's from the post; busy, so it is asked
             * again. */
            KLOG_W(TAG, "the card is busy; the files of '%s' are not written",
                   req->project);
            kfw_files_release(&files);
            appfiles_put_answer(req->who, req->project, KODE_DENIED, 0U, "",
                                true, false, req->tag);
            break;
        }
        case STORAGE_APP_WIPE_REQ_SIG: {
            AppDataReqEvt const * const req = Q_EVT_CAST(AppDataReqEvt);

            wipe_say_stay(req, "the card is busy");
            if ( NULL != req->who )
            {
                wipe_refuse(req->who, req->project, KODE_DENIED);
            }
            break;
        }
        case STORAGE_WRITE_REQ_SIG: {
            StorageWriteEvt const * const req = Q_EVT_CAST(StorageWriteEvt);
            StorageWriteRspEvt *rsp = Q_NEW_X(StorageWriteRspEvt, 0U,
                                              STORAGE_WRITE_RSP_SIG);

            KLOG_W(TAG, "the card is busy; the write of '%s' is refused",
                   req->name);
            if ( NULL != rsp )
            {
                rsp->written = 0U;
                rsp->status  = (uint8_t)KODE_DENIED;
                rsp->medium  = (uint8_t)KDRV_MEDIUM_FS;
                rsp->tag     = req->tag;
                QACTIVE_POST(req->who, &rsp->super, &me->super);
            }
            break;
        }
        case STORAGE_FIELD_REQ_SIG: {
            field_answer(Q_EVT_CAST(StorageFieldReqEvt), KODE_DENIED, 0);
            break;
        }
        case STORAGE_PATH_REQ_SIG: {
            StoragePathEvt const * const q = Q_EVT_CAST(StoragePathEvt);

            reply_set(q->wait, q->gen, q->who, q->rsp, NULL);
            KLOG_W(TAG, "the card is busy; '%s' refused", q->path);
            post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
            reply_clear();
            break;
        }
        case STORAGE_PAIR_REQ_SIG: {
            StoragePairEvt const * const q = Q_EVT_CAST(StoragePairEvt);

            reply_set(q->wait, q->gen, q->who, q->rsp, NULL);
            KLOG_W(TAG, "the card is busy; '%s' refused", q->src);
            post_path_rsp(q->who, q->op, KODE_DENIED, false, false, 0U);
            reply_clear();
            break;
        }
        case STORAGE_TEXT_REQ_SIG: {
            StorageTextEvt const * const q = Q_EVT_CAST(StorageTextEvt);

            reply_set(q->wait, q->gen, q->who, q->rsp, NULL);
            KLOG_W(TAG, "the card is busy; '%s' refused", q->path);
            post_path_rsp(q->who, (uint8_t)STORAGE_PATH_WRITE, KODE_DENIED,
                          false, false, 0U);
            reply_clear();
            break;
        }
        case STORAGE_RECV_REQ_SIG: {
            StorageRecvEvt const * const q = Q_EVT_CAST(StorageRecvEvt);

            KLOG_W(TAG, "the card is busy; file_put of '%s' refused", q->path);
            recv_deny(q->who);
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
 * @brief Keep a request for later, or refuse it for want of room.
 *
 * @param me The AO.
 * @param e  The request.
 * @return true when it was held or refused; false when it could be neither
 *         and has to be served now.
 */
static bool card_hold(Storage * const me, QEvt const * const e)
{
    if ( QActive_defer(&me->super, &me->deferq, e) )
    {
        return true;
    }
    return card_refuse(me, e);
}

#ifdef CONFIG_KODE_LOWPOWER
/**
 * @brief Whether a request is decided by what the card holds or by whether it
 *        is mounted, so that a card at rest has to come back before it.
 *
 * Everything needs_card() names, and a download: with no volume named it
 * goes where a write of that name goes.
 *
 * @param me The AO.
 * @param e  The event.
 * @return true for a request that wants the card back first.
 */
static bool card_wanted(const Storage * const me, QEvt const * const e)
{
    return needs_card(me, e) || ((QSignal)HTTP_FILE_REQ_SIG == e->sig);
}

/**
 * @brief Bring back the card an app's rest put away, and keep the request
 *        that wants it until it is back.
 *
 * Where a write, a data folder or a download with no volume named goes is
 * decided by whether the card is mounted, and only a read or a path on the
 * card mounts it. Decided with the card away, a file the card holds would get
 * a twin inside, and the read after it would mount the card and find the old
 * one. So the card comes back first, on the worker, and the request is
 * recalled once it has (card_pump()).
 *
 * @param me The AO, the card at rest and no call to it out.
 * @param e  The request.
 * @return true when the request was held or refused; false when it has to be
 *         served now, as the card stands.
 */
static bool card_back(Storage * const me, QEvt const * const e)
{
    bool kept = false;

    me->card_rested = false;
    if ( !sd_job_submit(me, SD_OP_BACK, SD_THEN_BACK) )
    {
        KLOG_W(TAG, "the card could not be asked back from the app's rest; "
                    "it is used as it stands");
    }
    else
    {
        kept = card_hold(me, e);
    }
    return kept;
}
#endif /* CONFIG_KODE_LOWPOWER */

/**
 * @brief Take up what was held, once no call to the card is out.
 *
 * Run at the end of every event. ONE held request is recalled to the front of
 * the queue, so held requests keep their order ahead of later arrivals; the
 * next waits for the end of that event, which may put a call out.
 *
 * @param me The AO.
 */
static void card_pump(Storage * const me)
{
    if ( !me->sdj.busy )
    {
        (void)QActive_recall(&me->super, &me->deferq);
    }
}

/* ---- A request that writes, deletes or reads a folder waits for the transfer ---
 * A host that makes a folder, puts two files and removes a third sends each
 * request the moment the one before it is answered, and the launcher saves its
 * own list a moment after any change: a request that meets that transfer is
 * served when it ends, not lost to it. One write or delete waits at a time,
 * for at most KODE_STORAGE_TURN_MS; a second, or one whose wait runs out, is
 * refused by its own handler, as busy() makes every handler do. Reads of an
 * app's data folder and of a manifest wait the same way, up to
 * KODE_STORAGE_READ_WAIT_DEPTH of them in one line, in arrival order and
 * bounded from the first; one over that, or past the bound, is answered
 * "nothing read", as a read is during a transfer.
 */

/**
 * @brief Whether @p e writes or deletes, and its handler refuses while
 *        busy() is true.
 *
 * Opens, reads, listings and a copy are not here: they are not metadata, and
 * their askers retry on their own.
 *
 * @param e The event.
 * @return true when it is held for the transfer in flight.
 */
static bool turn_wanted(QEvt const * const e)
{
    bool wanted = false;

    switch ( e->sig )
    {
        case STORAGE_RECV_REQ_SIG:
        case APPDATA_PUT_REQ_SIG:
        case APPFILES_PLAN_REQ_SIG:
        case APPFILES_PUT_REQ_SIG:
        case APPDATA_RM_REQ_SIG:
        case STORAGE_APP_WIPE_REQ_SIG:
        case STORAGE_TEXT_REQ_SIG: {
            wanted = true;
            break;
        }
        case STORAGE_PATH_REQ_SIG: {
            storage_path_op_t const op =
                (storage_path_op_t)Q_EVT_CAST(StoragePathEvt)->op;

            wanted = (STORAGE_PATH_UNLINK == op) || (STORAGE_PATH_RMDIR == op)
                  || (STORAGE_PATH_DELETE == op) || (STORAGE_PATH_APPFILES == op);
            break;
        }
        case STORAGE_PAIR_REQ_SIG: {
            storage_pair_op_t const op =
                (storage_pair_op_t)Q_EVT_CAST(StoragePairEvt)->op;

            wanted = (STORAGE_PAIR_MOVE == op) || (STORAGE_PAIR_REPLACE == op);
            break;
        }
        default: {
            break;
        }
    }
    return wanted;
}

/**
 * @brief Keep a write or a delete until the transfer in flight ends.
 *
 * @param me The AO.
 * @param e  The request.
 * @return true when it was kept; false when one waits already and this one
 *         has to be served, which refuses it.
 */
static bool turn_hold(Storage * const me, QEvt const * const e)
{
    bool const held = storage_wait_hold(&me->super, &me->turn, e);

    if ( held )
    {
        KLOG_D(TAG, "a transfer is in flight; a request waits for it");
    }
    return held;
}

/**
 * @brief Keep a read of a data folder, or of a manifest, until the transfer
 *        in flight ends.
 *
 * @param me The AO.
 * @param e  The request.
 * @return true when it was kept; false when KODE_STORAGE_READ_WAIT_DEPTH
 *         reads wait already and this one has to be served, which answers it
 *         as a read is answered during a transfer.
 */
static bool read_hold(Storage * const me, QEvt const * const e)
{
    bool const held = storage_wait_hold(&me->super, &me->reads, e);

    if ( held )
    {
        KLOG_D(TAG, "a transfer is in flight; a read waits for it");
    }
    return held;
}

/**
 * @brief Take up what waits once no transfer is in flight.
 *
 * Run at the end of every event; what is taken up goes to the front of the
 * queue, so nothing that arrived later is served before it. A write or delete
 * that waits goes first, and then the reads, one at a time in arrival order:
 * a read costs nothing and changes nothing, so it can wait a moment for a
 * write, and a write served after the read that arrived beside it would leave
 * that read describing the folder the write is about to replace. Reads cannot
 * starve a write, which is taken up before any of them, and a read that waits
 * is answered when its bound passes, whatever the writes do.
 *
 * @param me The AO.
 */
static void wait_pump(Storage * const me)
{
    if ( busy(me) )
    {
        return;
    }
    if ( QActive_recall(&me->super, &me->turn.q) )
    {
        storage_wait_stop(&me->turn);
    }
    else if ( !me->read_pause && QActive_recall(&me->super, &me->reads.q) )
    {
        if ( QEQueue_isEmpty(&me->reads.q) )
        {
            storage_wait_stop(&me->reads);
        }
    }
    else
    {
        /* Nothing waits, or the read at the head waits for its pause. */
    }
}

/**
 * @brief The bound has passed: serve the write that waits, which refuses it.
 *
 * It is served where it stands, so the refusal is its handler's own - the
 * answer it gave before it could wait - and the only trace of the wait is the
 * time it took.
 *
 * @param me The AO.
 */
static void turn_expired(Storage * const me)
{
    if ( storage_wait_due(&me->turn) )
    {
        QEvt const * const held = QEQueue_get(&me->turn.q,
                                              (uint_fast8_t)me->super.prio);

        if ( NULL != held )
        {
            (void)Storage_serve(me, held);
            QF_gc(held);
        }
    }
}

/**
 * @brief The bound has passed: answer every read that waits as it is answered
 *        during a transfer, or with what it found when nothing is in flight.
 *
 * Each is served where it stands, in arrival order; `read_final` keeps a read
 * that still finds no block for its icon from waiting again.
 *
 * @param me The AO.
 */
static void read_expired(Storage * const me)
{
    if ( storage_wait_due(&me->reads) )
    {
        QEvt const *held = QEQueue_get(&me->reads.q,
                                       (uint_fast8_t)me->super.prio);

        me->read_final = true;
        while ( NULL != held )
        {
            (void)Storage_serve(me, held);
            QF_gc(held);
            held = QEQueue_get(&me->reads.q, (uint_fast8_t)me->super.prio);
        }
        me->read_final = false;
        me->read_pause = false;
        me->read_tries = 0U;
    }
}

/**
 * @brief Whether the card is away for an app's rest and still in, as far as
 *        is known.
 *
 * Put away by the rest and not yet brought back, and mounted when it went: a
 * rest with no card in the slot puts nothing away.
 *
 * @param me The AO.
 * @return true for a card at rest.
 */
static bool card_away(const Storage * const me)
{
#if defined(CONFIG_KODE_LOWPOWER)
    return me->card_rested && (me->card_told || me->card_told_away);
#else
    (void)me;
    return false;
#endif
}

/**
 * @brief Publish STORAGE_CARD_SIG when the card's mount is not the one last told.
 *
 * A card that mounts, one mounted again by a single call, one that is mounted
 * no more, one an app's rest put away, and one whose wake found no card. Run at
 * the end of every event served. While a call to the card is out the driver's
 * answer is the worker's to change, so it is read when the call has returned.
 *
 * @param me The AO.
 */
static void card_note(Storage * const me)
{
    if ( !me->sdj.busy )
    {
        bool const now  = kdrv_storage_mounted(KDRV_MEDIUM_SD);
        bool const away = (!now) && card_away(me);

        if ( (now != me->card_told) || (away != me->card_told_away)
            || (now && me->card_fresh) )
        {
            StorageCardEvt *ev = Q_NEW_X(StorageCardEvt, 0U, STORAGE_CARD_SIG);

            if ( NULL != ev )
            {
                ev->mounted    = now;
                ev->rested     = away;
                me->card_told  = now;
                me->card_told_away = away;
                me->card_fresh = false;
                me->sweep_owed = now;      /* a card just mounted has its root walked */
                sweep_stop(me);            /* from its first name */
                QACTIVE_PUBLISH(&ev->super, &me->super);
            }
            /* else: told at the next event served, the news still owed. */
        }
        else
        {
            me->card_fresh = false;
        }
    }
}

/* ---- What a cut copy of an app leaves on the card ----------------------------
 * A copy is written as `<name>.bin.tmp` and put on `<name>.bin`, the file
 * there moved aside as `<name>.bin.bak` between the two renames. A reset can
 * leave either. A card that mounts has its root walked by name for them, with
 * no transfer in flight: the file being written may be a copy's own temporary.
 */

/** @brief The leftovers one pass found, by name. */
typedef struct {
    char    name[STORAGE_SWEEP_BATCH][KODE_APP_FILE_MAX];  /**< Names in the root, each with its NUL. */
    uint8_t count;                                         /**< How many.                            */
} sweep_found_t;

/**
 * @brief Whether @p name ends in @p end and has something before it.
 * @param name A file's name.
 * @param end  The ending looked for.
 * @return true when it does.
 */
static bool name_ends(const char *name, const char *end)
{
    size_t const n = strlen(name);
    size_t const e = strlen(end);

    return (n > e) && (strcmp(&name[n - e], end) == 0);
}

/**
 * @brief One name of the card's root: keep it when it is a leftover.
 *
 * A name too long for the path of an app's copy is no leftover of one.
 *
 * @param name The name.
 * @param ctx  The sweep_found_t of the pass.
 * @return false when the pass has all it sees to.
 */
static bool sweep_cb(const char *name, void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; ctx is the sweep_found_t the pass handed the walk */
    sweep_found_t * const f = (sweep_found_t *)ctx;

    if ( (strlen(name) < sizeof(f->name[0]))
        && (name_ends(name, STORAGE_SWEEP_TMP) || name_ends(name, STORAGE_SWEEP_BAK)) )
    {
        (void)snprintf(f->name[f->count], sizeof(f->name[0]), "%s", name);
        f->count += 1U;
    }
    return STORAGE_SWEEP_BATCH > f->count;
}

/**
 * @brief See to one leftover: a temporary goes, a backup goes back on its
 *        name when the name is free and goes when it is taken.
 * @param name Its name in the card's root.
 * @return true when it is no longer there under that name.
 */
static bool sweep_leftover(const char *name)
{
    char          path[KODE_PATH_MAX];
    kode_status_t rc;

    (void)snprintf(path, sizeof(path), STORAGE_SD_ROOT "/%s", name);
    if ( name_ends(name, STORAGE_SWEEP_TMP) )
    {
        rc = kdrv_storage_unlink(path);
        if ( KODE_OK == rc )
        {
            KLOG_N(TAG, "'%s' is what a copy cut short left on the card; removed", name);
        }
    }
    else
    {
        /* The name the backup was moved aside from: its path less the ending. */
        char         dst[KODE_PATH_MAX];
        kdrv_stat_t  st   = { .exists = false, .is_dir = false, .size = 0U };
        size_t const keep = strlen(path) - strlen(STORAGE_REPLACE_BAK);

        (void)snprintf(dst, sizeof(dst), "%.*s", (int)keep, path);
        if ( (kdrv_storage_stat(dst, &st) == KODE_OK) && st.exists )
        {
            rc = kdrv_storage_unlink(path);
            if ( KODE_OK == rc )
            {
                KLOG_N(TAG, "'%s' is the backup of a name that is taken; removed", name);
            }
        }
        else
        {
            rc = kdrv_storage_rename(path, dst);
            if ( KODE_OK == rc )
            {
                KLOG_N(TAG, "'%s' is the backup of a name left free; put back on it", name);
            }
        }
    }
    if ( KODE_OK != rc )
    {
        KLOG_W(TAG, "'%s' on the card could not be collected", name);
    }
    return KODE_OK == rc;
}

/**
 * @brief End the walk of the root, where it is: a mount, an unmount or a
 *        format comes, and a walk that goes on starts from the first name.
 * @param me The AO.
 */
static void sweep_stop(Storage * const me)
{
    kdrv_storage_names_close(&me->sweep_walk);
    me->sweep_passes = 0U;
}

/**
 * @brief Whether a name of the card's root is the file this AO wrote last, as
 *        a whole file or by path.
 *
 * A copy's temporary is written whole, then put on its name by a second
 * request: a pass can come between the two, and the file is not a leftover.
 * kode_file_write() does the same a part at a time.
 *
 * @param me   The AO.
 * @param name A name of the card's root.
 * @return true for the file either write went to.
 */
static bool sweep_is_live(const Storage * const me, const char *name)
{
    char path[KODE_PATH_MAX];

    (void)snprintf(path, sizeof(path), STORAGE_SD_ROOT "/%s", name);
    return (strcmp(path, me->w_name) == 0) || (strcmp(path, me->by_path) == 0);
}

/**
 * @brief One pass over the next names of the card's root, and what it found
 *        seen to.
 *
 * A pass reads STORAGE_SWEEP_NAMES names at most, and stops at
 * STORAGE_SWEEP_BATCH leftovers: the next pass goes on a pacer tick later, so
 * the AOs below this one run between two (rule 5). The walk ends at the last
 * name, or when the card goes. A walk of more than one pass says how many
 * it took.
 *
 * @param me The AO, with no transfer in flight and no call to the card out.
 */
static void sweep_pass(Storage * const me)
{
    sweep_found_t found;
    bool          more = false;

    found.count = 0U;
    if ( !kdrv_storage_mounted(KDRV_MEDIUM_SD) )
    {
        /* the card went: there is nothing left to walk */
    }
    else if ( (NULL == me->sweep_walk.dir)
             && (kdrv_storage_names_open(STORAGE_SD_ROOT, &me->sweep_walk) != KODE_OK) )
    {
        KLOG_W(TAG, "the card's root could not be read for what a cut copy left");
    }
    else
    {
        me->sweep_passes = (uint16_t)(me->sweep_passes + 1U);
        more = kdrv_storage_names_next(&me->sweep_walk, STORAGE_SWEEP_NAMES, sweep_cb, &found);
        for ( uint8_t i = 0U; i < found.count; ++i )
        {
            if ( sweep_is_live(me, found.name[i]) )
            {
                KLOG_D(TAG, "'%s' is the file written last; it waits for its move", found.name[i]);
            }
            else
            {
                (void)sweep_leftover(found.name[i]);
            }
        }
    }
    if ( more )
    {
        me->sweep_paced = true;
        QTimeEvt_armX(&me->s_pacer, STORAGE_WRITE_GAP_TICKS, 0U);
    }
    else
    {
        if ( (NULL != me->sweep_walk.dir) && (1U < me->sweep_passes) )
        {
            /* Said only for a root of many names: a mount stays quiet. */
            KLOG_I(TAG, "the card's root is walked in %u passes", (unsigned)me->sweep_passes);
        }
        sweep_stop(me);
        me->sweep_owed = false;
    }
}

/**
 * @brief Walk the root of a card just mounted, once nothing is in flight.
 *
 * Run at the end of every event served.
 *
 * @param me The AO.
 */
static void sweep_pump(Storage * const me)
{
    if ( me->sweep_owed && (!me->sweep_paced) && (!busy(me)) && (!me->sdj.busy) )
    {
        sweep_pass(me);
    }
}

/**
 * @brief The only state: hold what needs the card while a call to it is out,
 *        hold what writes or reads a data folder while a transfer is in
 *        flight, serve the rest.
 *
 * @param me The AO.
 * @param e  The event.
 * @return The QP status.
 */
static QState Storage_active(Storage * const me, QEvt const * const e)
{
    QState status;

    if ( (QSignal)HTTP_FILE_REQ_SIG == e->sig )
    {
        /* Before the download is judged busy: a write that yields is not.
         * What waited for the handle the cut frees is served next. */
        if ( write_yield(me) )
        {
            wait_pump(me);
        }
    }

    if ( (QSignal)STORAGE_TURN_TO_SIG == e->sig )
    {
        turn_expired(me);
        status = Q_HANDLED();
    }
    else if ( (QSignal)STORAGE_READ_TO_SIG == e->sig )
    {
        read_expired(me);
        status = Q_HANDLED();
    }
    else if ( (QSignal)STORAGE_READ_RETRY_SIG == e->sig )
    {
        me->read_pause = false;
        wait_pump(me);
        status = Q_HANDLED();
    }
#ifdef CONFIG_KODE_LOWPOWER
    else if ( me->card_rested && (!me->sdj.busy) && card_wanted(me, e)
             && card_back(me, e) )
    {
        /* Held until the card an app's rest put away is back. */
        status = Q_HANDLED();
    }
#endif
    else if ( (NULL != storage_fetch_event)
             && storage_fetch_event(e, busy(me) || me->sdj.busy) )
    {
        /* A download's own event, in an image whose app asks for one: the
         * module keeps no file open between chunks, so it takes no turn, and
         * a remount owed since its chunk failed on the card may go now. */
        card_remount_owed(me);
        status = Q_HANDLED();
    }
    else if ( me->sdj.busy && needs_card(me, e) && card_hold(me, e) )
    {
        status = Q_HANDLED();
    }
    else if ( turn_wanted(e) && busy(me) && turn_hold(me, e) )
    {
        status = Q_HANDLED();
    }
    else if ( (((QSignal)APPDATA_REQ_SIG == e->sig)
               || ((QSignal)STORAGE_DESC_REQ_SIG == e->sig))
             && (busy(me) || me->read_pause) && read_hold(me, e) )
    {
        status = Q_HANDLED();
    }
    else
    {
        status = Storage_serve(me, e);
        if ( Q_HANDLED() == status )
        {
            card_pump(me);
            wait_pump(me);
            card_note(me);
            sweep_pump(me);
        }
    }
    return status;
}
