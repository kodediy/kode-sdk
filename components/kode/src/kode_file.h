/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_file.h
 * @brief Shared by kode.h's file calls. Private to this component.
 */
#ifndef KODE_FILE_H_
#define KODE_FILE_H_

#include <stdbool.h>
#include <stdint.h>

#include "khal_once.h"
#include "kode.h"
#include "kode_sys.h"

/** @brief A task's last read text, read bytes and listing. */
struct kode_file_state;

/**
 * @brief Turn a typed path ("sd/a.txt") into a volume path ("/sdcard/a.txt").
 * @param user What the caller typed; one trailing "/" is dropped.
 * @param out  Receives the volume path.
 * @param cap  Bytes of @p out, NUL included.
 * @return true on success; false with the task's error set for a NULL or empty
 *         path, a leading "/", another volume, an empty, "." or ".." part, a
 *         name FAT does not take, or a path too long for KODE_FILE_PATH_MAX or
 *         @p cap.
 */
bool kode_file_path(const char *user, char *out, uint32_t cap);

/**
 * @brief As kode_file_path(), for a path something will be written at: a
 *        file, a folder, a move's destination. Every writer resolves through
 *        it or kode_file_write_path().
 *
 * On data, the app's folder is made first when the lookup found none
 * (kode_file_data_make()), and the path names it.
 *
 * @param user What the caller typed.
 * @param out  Receives the volume path.
 * @param cap  Bytes of @p out, NUL included.
 * @return true on success; false with the task's error set, as
 *         kode_file_path() fails or when the app's folder cannot be made.
 */
bool kode_file_target_path(const char *user, char *out, uint32_t cap);

/**
 * @brief As kode_file_target_path(), for a path a whole-file write will take.
 * @param user What the caller typed.
 * @param out  Receives the volume path.
 * @param cap  Bytes of @p out, NUL included.
 * @return true on success; false with the task's error set, as
 *         kode_file_target_path() fails or for a path over
 *         KODE_FILE_WRITE_PATH_MAX.
 */
bool kode_file_write_path(const char *user, char *out, uint32_t cap);

/**
 * @brief The calling task's files state, taken from PSRAM on first use.
 * @return The state; NULL if PSRAM has none to give.
 */
struct kode_file_state *kode_file_state_ensure(void);

/**
 * @brief Free a files state and its blocks.
 * @param s The state; NULL does nothing.
 */
void kode_file_state_free(struct kode_file_state *s);

/**
 * @brief Run a storage call, again while it answers KODE_DENIED (busy).
 * @param op  One try.
 * @param ctx Handed to @p op.
 * @return The last answer, after at most KODE_FILE_BUSY_MS; KODE_ERROR if
 *         @p op is NULL.
 */
kode_status_t kode_file_sys(kode_status_t (*op)(void *ctx), void *ctx);

/**
 * @brief What a volume path is, in its turn among the file calls, retrying while storage is busy.
 * @param vol The volume path.
 * @param st  Out: the answer.
 * @return The last storage answer, after at most KODE_FILE_BUSY_MS; KODE_NO_RESOURCES if the lock cannot be made.
 */
kode_status_t kode_file_stat(const char *vol, kode_sys_file_status_t *st);

/**
 * @brief One window of a file, in its turn among the file calls, retrying while storage is busy.
 * @param vol    The volume path.
 * @param size   What the file held when it was asked about.
 * @param offset Where the window starts.
 * @param buf    Out: the bytes.
 * @param cap    Bytes asked for, at most KODE_SYS_FILE_READ_MAX.
 * @param got    Out: bytes read; less than @p cap at the end.
 * @return The last storage answer, after at most KODE_FILE_BUSY_MS; KODE_NO_RESOURCES if the lock cannot be made.
 */
kode_status_t kode_file_window(const char *vol, uint32_t size, uint32_t offset, void *buf,
                               uint32_t cap, uint32_t *got);

/**
 * @brief Write or append bytes to a typed path, in parts, in its turn among the file calls.
 *
 * A write goes to `<path>.tmp` and takes the file's place once all of it is
 * there; a failure leaves what kode_file_write()'s leaves. Its path takes at
 * most KODE_FILE_WRITE_PATH_MAX bytes. An append goes onto the file itself.
 *
 * @param user   The path as typed.
 * @param data   The bytes; NULL is refused.
 * @param len    How many; 0 creates or empties the file.
 * @param append Add at the end rather than replace.
 * @return true when all of it is written; false with the task's error set.
 */
bool kode_file_put_bytes(const char *user, const uint8_t *data, uint32_t len, bool append);

/**
 * @brief Write or append bytes to a volume path, in parts, in its turn among the file calls.
 *
 * Straight onto the file, with no copy first: a failure leaves the parts that
 * went in.
 *
 * @param user   The path as typed, for the error text.
 * @param vol    Its volume path.
 * @param data   The bytes.
 * @param len    How many.
 * @param append Add at the end rather than replace.
 * @param done   Out: the bytes of the parts that went in.
 * @return KODE_OK when all of it is written; the last storage answer, with the
 *         task's error set, otherwise. KODE_NO_RESOURCES if the lock cannot be made.
 */
kode_status_t kode_file_put_vol(const char *user, const char *vol, const uint8_t *data, uint32_t len,
                                bool append, uint32_t *done);

/**
 * @brief Write bytes over a file's first ones, in its turn among the file calls.
 * @param vol  The volume path of a file that is there.
 * @param data The bytes.
 * @param len  How many, 1 to KODE_SYS_FILE_READ_MAX.
 * @return The last storage answer, after at most KODE_FILE_BUSY_MS; KODE_NO_RESOURCES if the lock cannot be made.
 */
kode_status_t kode_file_put_start(const char *vol, const uint8_t *data, uint32_t len);

/**
 * @brief Whether a volume path is on the internal flash.
 * @param vol A path kode_file_path() made.
 * @return true on the flash; false on the card.
 */
bool kode_file_on_flash(const char *vol);

/**
 * @brief A short phrase for a failed status.
 * @param rc The status.
 * @return The phrase; never NULL.
 */
const char *kode_file_why(kode_status_t rc);

/* ---- data/: the app's own files folder (kode_file_data.c) ---- */

/** @brief What the user types for the app's own folder. */
#define KODE_FILE_DATA_NAME "data"

/** @brief What data is, in the errors that name it: the app's folder, not a volume. */
#define KODE_FILE_DATA_WHAT "the app's folder"

/** @brief The lookup's one-shot; external so a host case can clear it. */
extern khal_once_t kode_file_data_once;

/** @brief The first write's one-shot, which makes the folder; external so a host case can clear it. */
extern khal_once_t kode_file_data_make_once;

/**
 * @brief Whether this build takes "data" as a path word.
 * @return true in an app; false in kodeOS, where "data" is a bad path.
 */
bool kode_file_data_on(void);

/**
 * @brief The words that end a bad path's error: the first words a path takes.
 * @return "sd/, flash/ or data/" in an app; "sd/ or flash/" in kodeOS.
 */
const char *kode_file_data_words(void);

/**
 * @brief The volume path of the app's files folder.
 *
 * The first call looks the folder up, the internal memory first, then the
 * card; the answer is kept for the run, and two tasks at the first call get
 * the same one. With no folder on either, the path is where the internal
 * memory's would be: a read there finds nothing.
 *
 * @param out Receives the folder's volume path.
 * @param cap Bytes of @p out; APPDATA_FOLDER_MAX holds any.
 * @return true with @p out set; false with the task's error set when the
 *         app's name names no folder, storage did not answer, or in kodeOS.
 */
bool kode_file_data_root(char *out, uint32_t cap);

/**
 * @brief Make the app's files folder if the lookup found none, where
 *        AO_Storage puts a new one (kode_block_appfiles_make()).
 *
 * Called by kode_file_target_path(), after kode_file_data_root(), with or
 * without the files lock. One task asks; another that asks meanwhile waits
 * for that one and has its answer, so the medium is picked once. A make that
 * fails is tried again by the next write.
 *
 * @return true when the folder is there; false with the task's error set.
 */
bool kode_file_data_make(void);

/**
 * @brief Whether a volume path is the app's files folder itself.
 * @param vol A volume path.
 * @return true for the folder kode_file_data_root() names; false otherwise
 *         and before the first lookup.
 */
bool kode_file_data_is_root(const char *vol);

#endif /* KODE_FILE_H_ */
