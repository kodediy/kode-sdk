/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kaos_store.h
 * @brief The apps' store: each app's own namespace, the common one behind it,
 *        and the share of the store they all count toward.
 */
#ifndef KAOS_STORE_H_
#define KAOS_STORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kode_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Names ---- */

#define KAOS_STORE_PREFIX       "kapp."      /**< What every app's own namespace starts with. */
#define KAOS_STORE_PREFIX_LEN   5U           /**< Characters of KAOS_STORE_PREFIX. */
#define KAOS_STORE_HASH_DIGITS  8U           /**< Hex digits of the project name's hash after the prefix. */
#define KAOS_STORE_NS_SIZE      (KAOS_STORE_PREFIX_LEN + KAOS_STORE_HASH_DIGITS + 1U) /**< Room for an app's namespace, NUL included. */
#define KAOS_STORE_FNV_BASIS    2166136261U  /**< FNV-1a's 32-bit offset basis. */
#define KAOS_STORE_FNV_PRIME    16777619U    /**< FNV-1a's 32-bit prime. */
#define KAOS_STORE_PROJECT_MAX  32U          /**< Bytes of a project name hashed at most, NUL included: esp_app_desc_t's. */

/**
 * @brief The namespace of the app named @p project: KAOS_STORE_PREFIX and the
 *        FNV-1a hash of the name in lowercase hex.
 *
 * @param project The project name; at most KAOS_STORE_PROJECT_MAX - 1 bytes
 *                of it are hashed. "" is a name like any other.
 * @param out     Where the namespace goes, NUL-terminated.
 * @param cap     Size of @p out; at least KAOS_STORE_NS_SIZE.
 * @return KODE_OK; KODE_ERROR when an argument is NULL or @p cap is short.
 */
kode_status_t kaos_store_ns(const char *project, char *out, size_t cap);

/**
 * @brief Whether @p ns counts toward the apps' share of the store.
 *
 * @param ns A namespace.
 * @return true for KODE_NVS_NAMESPACE and for KAOS_STORE_PREFIX followed by
 *         exactly KAOS_STORE_HASH_DIGITS lowercase hex digits.
 */
bool kaos_store_in_share(const char *ns);

/* ---- The running firmware's store ----
 * kodeOS (role OS) uses KODE_NVS_NAMESPACE; an app (role APP) uses its own
 * namespace, kaos_store_ns() of its project name. */

/**
 * @brief Read the string under @p key: the firmware's own namespace first,
 *        then KODE_NVS_NAMESPACE.
 *
 * @param key Key, at most 15 characters.
 * @param out Destination, NUL-terminated on KODE_OK.
 * @param cap Size of @p out.
 * @return KODE_OK; KODE_DENIED when neither holds @p key; KODE_ERROR when the
 *         store refused or the app's name cannot be read.
 */
kode_status_t kaos_store_get(const char *key, char *out, size_t cap);

/**
 * @brief Write @p value under @p key in the firmware's own namespace, held to
 *        KODE_NVS_SHARE_MAX over every namespace kaos_store_in_share() takes.
 *
 * @param key   Key, at most 15 characters.
 * @param value The string; NULL is refused.
 * @return KODE_OK; KODE_NO_RESOURCES when the share would be passed, with
 *         nothing written; KODE_DENIED when the caller's stack is in PSRAM;
 *         KODE_ERROR when the store refused or the app's name cannot be read.
 */
kode_status_t kaos_store_set(const char *key, const char *value);

/**
 * @brief Forget @p key in the firmware's own namespace.
 *
 * @param key Key, at most 15 characters.
 * @return KODE_OK, also when it was not there; KODE_ERROR when the store
 *         refused or the app's name cannot be read.
 */
kode_status_t kaos_store_del(const char *key);

/**
 * @brief The name of key @p idx of the firmware's own namespace.
 *
 * @param idx Which key, counting from zero.
 * @param out Destination, NUL-terminated on KODE_OK.
 * @param cap Size of @p out.
 * @return KODE_OK; KODE_DENIED past the last key; KODE_ERROR when the store
 *         refused or the app's name cannot be read.
 */
kode_status_t kaos_store_key(uint16_t idx, char *out, size_t cap);

/* ---- An app's whole store ---- */

/**
 * @brief Erase the namespace of the app named @p project.
 *
 * @param project The project name.
 * @return KODE_OK when it held keys and they are gone; KODE_DENIED when it
 *         held none; KODE_ERROR when the store refused.
 */
kode_status_t kaos_store_forget(const char *project);

#ifdef __cplusplus
}
#endif

#endif /* KAOS_STORE_H_ */
