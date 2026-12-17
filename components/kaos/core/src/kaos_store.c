/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kaos_store.c
 * @brief The apps' store: an app's own namespace, the common one, the share.
 */
#include "kaos_store.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "kdrv_slot.h"
#include "khal_nvs.h"
#include "kqp_config.h"
#include "sdkconfig.h"

_Static_assert(KAOS_STORE_NS_SIZE <= KHAL_NVS_NS_SIZE,
               "an app's namespace is one the store takes");
_Static_assert((sizeof(KAOS_STORE_PREFIX) - 1U) == KAOS_STORE_PREFIX_LEN,
               "KAOS_STORE_PREFIX_LEN is the prefix's length");
_Static_assert(KAOS_STORE_PROJECT_MAX == KDRV_SLOT_PROJECT_MAX,
               "a project name is hashed as long as an image carries it");

#define STORE_DIGITS   10U   /**< The hex digits 0-9. */
#define STORE_LETTERS  6U    /**< The hex digits a-f. */

kode_status_t kaos_store_ns(const char *project, char *out, size_t cap)
{
    uint32_t hash = KAOS_STORE_FNV_BASIS;

    if ( (NULL == project) || (NULL == out) || (KAOS_STORE_NS_SIZE > cap) )
    {
        return KODE_ERROR;
    }
    for ( size_t i = 0U; ((KAOS_STORE_PROJECT_MAX - 1U) > i) && ('\0' != project[i]); ++i )
    {
        hash ^= (uint32_t)(uint8_t)project[i];
        hash *= KAOS_STORE_FNV_PRIME;
    }
    (void)snprintf(out, cap, "%s%08" PRIx32, KAOS_STORE_PREFIX, hash);
    return KODE_OK;
}

/**
 * @brief Whether @p c is a lowercase hex digit.
 * @param c A character.
 * @return true for 0-9 and a-f.
 */
static bool store_hex(char c)
{
    return (((unsigned)c - (unsigned)'0') < STORE_DIGITS)
           || (((unsigned)c - (unsigned)'a') < STORE_LETTERS);
}

bool kaos_store_in_share(const char *ns)
{
    bool in = false;

    if ( NULL == ns )
    {
        in = false;
    }
    else if ( strcmp(ns, KODE_NVS_NAMESPACE) == 0 )
    {
        in = true;
    }
    else if ( strncmp(ns, KAOS_STORE_PREFIX, KAOS_STORE_PREFIX_LEN) == 0 )
    {
        /* The digits, then the end: nothing past a character that is no digit is read. */
        in = true;
        for ( size_t i = KAOS_STORE_PREFIX_LEN; in && ((KAOS_STORE_NS_SIZE - 1U) > i); ++i )
        {
            in = store_hex(ns[i]);
        }
        in = in && ('\0' == ns[KAOS_STORE_NS_SIZE - 1U]);
    }
    else
    {
        in = false;
    }
    return in;
}

/**
 * @brief The running firmware's own namespace: the common one for kodeOS, the
 *        app's for an app.
 *
 * @param out Where it goes; KAOS_STORE_NS_SIZE bytes.
 * @return KODE_OK; KODE_ERROR when the app's name cannot be read.
 */
static kode_status_t store_own(char out[KAOS_STORE_NS_SIZE])
{
#ifdef CONFIG_KODEOS_BOOT_ROLE_OS
    (void)snprintf(out, KAOS_STORE_NS_SIZE, "%s", KODE_NVS_NAMESPACE);
    return KODE_OK;
#else
    kdrv_slot_desc_t desc;

    if ( kdrv_running_desc(&desc) != KODE_OK )
    {
        return KODE_ERROR;
    }
    return kaos_store_ns(desc.project, out, KAOS_STORE_NS_SIZE);
#endif
}

kode_status_t kaos_store_get(const char *key, char *out, size_t cap)
{
    char          own[KAOS_STORE_NS_SIZE];
    kode_status_t rc = store_own(own);

    /* cppcheck-suppress knownConditionTrueFalse ; always true in kodeOS, whose store needs no name */
    if ( KODE_OK == rc )
    {
        rc = khal_nvs_get_str(own, key, out, cap);
        /* An app reads the common store under what it never kept itself. */
        if ( (KODE_DENIED == rc) && (strcmp(own, KODE_NVS_NAMESPACE) != 0) )
        {
            rc = khal_nvs_get_str(KODE_NVS_NAMESPACE, key, out, cap);
        }
    }
    return rc;
}

kode_status_t kaos_store_set(const char *key, const char *value)
{
    char          own[KAOS_STORE_NS_SIZE];
    kode_status_t rc = store_own(own);

    /* cppcheck-suppress knownConditionTrueFalse ; always true in kodeOS, whose store needs no name */
    if ( KODE_OK == rc )
    {
        rc = khal_nvs_set_str_within(own, key, value, KODE_NVS_SHARE_MAX,
                                     kaos_store_in_share);
    }
    return rc;
}

kode_status_t kaos_store_del(const char *key)
{
    char          own[KAOS_STORE_NS_SIZE];
    kode_status_t rc = store_own(own);

    /* cppcheck-suppress knownConditionTrueFalse ; always true in kodeOS, whose store needs no name */
    if ( KODE_OK == rc )
    {
        rc = khal_nvs_erase(own, key);
    }
    return rc;
}

kode_status_t kaos_store_key(uint16_t idx, char *out, size_t cap)
{
    char          own[KAOS_STORE_NS_SIZE];
    kode_status_t rc = store_own(own);

    /* cppcheck-suppress knownConditionTrueFalse ; always true in kodeOS, whose store needs no name */
    if ( KODE_OK == rc )
    {
        rc = khal_nvs_key(own, idx, out, cap);
    }
    return rc;
}

kode_status_t kaos_store_forget(const char *project)
{
    char          ns[KAOS_STORE_NS_SIZE];
    kode_status_t rc = kaos_store_ns(project, ns, sizeof(ns));

    if ( KODE_OK == rc )
    {
        char key[KODE_SYS_NVS_KEY_MAX];   /* the first key: one is enough to say it kept some */

        rc = khal_nvs_key(ns, 0U, key, sizeof(key));
        if ( KODE_OK == rc )
        {
            rc = khal_nvs_erase_namespace(ns);
        }
    }
    return rc;
}
