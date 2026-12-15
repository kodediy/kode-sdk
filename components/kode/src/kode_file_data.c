/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kode_file_data.c
 * @brief data/: where the app's own files folder is, looked up once a run.
 *
 * The folder is AO_Storage's files folder of the running image's project
 * (app_folder_path(), APP_TREE_FILES). A folder on both media is the internal
 * memory's, as AO_Storage's own rule for these folders has it, so the file
 * calls and the installer agree on which one is the app's.
 */
#include "kode_file.h"

#include <stdatomic.h>
#include <string.h>

#include "kaos.h"
#include "kdrv_slot.h"
#include "kode_entry.h"
#include "kode_sys_internal.h"

/* cppcheck-suppress misra-c2012-8.7 ; external so a host case can clear it, as kode_sys_init_once is */
khal_once_t kode_file_data_once;

#if CONFIG_KODEOS_BOOT_ROLE_OS

bool kode_file_data_on(void)
{
    return false;
}

const char *kode_file_data_words(void)
{
    return "sd/ or flash/";
}

bool kode_file_data_root(char *out, uint32_t cap)
{
    (void)out;
    (void)cap;
    return false;
}

bool kode_file_data_make(void)
{
    return false;
}

bool kode_file_data_is_root(const char *vol)
{
    (void)vol;
    return false;
}

#else /* an app */

/* cppcheck-suppress misra-c2012-8.7 ; external so a host case can clear it, as kode_sys_init_once is */
khal_once_t kode_file_data_make_once;

/** @brief The running image's project, kept by the lookup. */
static char s_project[KDRV_SLOT_PROJECT_MAX];

/** @brief Where the folder is: APPDATA_MEDIUM_FS, _SD, or _NONE for nowhere yet. */
static _Atomic AppDataMedium s_medium;

/** @brief What one status or make-folder try carries. */
typedef struct {
    const char            *path;  /**< The volume path.        */
    kode_sys_file_status_t st;    /**< Out: what storage said. */
} data_try_t;

/** @brief One status of a volume path. */
static kode_status_t data_stat_op(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the data_try_t the caller passed */
    data_try_t *const t = (data_try_t *)ctx;

    return kode_block_file_status(t->path, &t->st);
}

/**
 * @brief Ask whether the files folder is on @p m.
 * @param m     The medium.
 * @param there Out: true when a folder is there.
 * @return true when storage answered, a medium that will not mount included;
 *         false with the error set when it did not.
 */
static bool data_there(AppDataMedium m, bool *there)
{
    char       folder[APPDATA_FOLDER_MAX];
    data_try_t t  = { folder, { false, false, 0U } };
    bool       ok = true;

    *there = false;
    if ( app_folder_path(folder, sizeof(folder), m, APP_TREE_FILES, s_project) )
    {
        const kode_status_t rc = kode_file_sys(&data_stat_op, &t);

        if ( KODE_OK == rc )
        {
            *there = t.st.exists && t.st.is_dir;
        }
        else if ( KODE_ERROR != rc )
        {
            /* KODE_ERROR is a medium that will not mount: no folder there. */
            kode_err_set("%s: %s", KODE_FILE_DATA_NAME, kode_file_why(rc));
            ok = false;
        }
        else
        {
            /* Not there. */
        }
    }
    return ok;
}

/**
 * @brief The lookup: the project, then the internal memory, then the card.
 * @return true when the answer is known; false with the error set, and the
 *         next data path looks again.
 */
static bool data_look(void)
{
    /* Media in the order a lookup asks them: the one that wins first. */
    static const AppDataMedium ORDER[] = { APPDATA_MEDIUM_FS, APPDATA_MEDIUM_SD };
    uint32_t const             count   = (uint32_t)(sizeof(ORDER) / sizeof(ORDER[0]));
    kdrv_slot_desc_t           desc;
    char                       folder[APPDATA_FOLDER_MAX];
    AppDataMedium              found = APPDATA_MEDIUM_NONE;
    bool                       ok    = (kdrv_running_desc(&desc) == KODE_OK);

    if ( !ok )
    {
        kode_err_set("%s: the app's name could not be read", KODE_FILE_DATA_NAME);
    }
    else
    {
        (void)memcpy(s_project, desc.project, sizeof(s_project));
        s_project[sizeof(s_project) - 1U] = '\0';
        ok = app_folder_path(folder, sizeof(folder), APPDATA_MEDIUM_FS, APP_TREE_FILES, s_project);
        if ( !ok )
        {
            kode_err_set("%s: the app's name '%s' names no folder", KODE_FILE_DATA_NAME, s_project);
        }
    }
    for ( uint32_t i = 0U; ok && (count > i) && (APPDATA_MEDIUM_NONE == found); i++ )
    {
        bool there = false;

        ok = data_there(ORDER[i], &there);
        if ( ok && there )
        {
            found = ORDER[i];
        }
    }
    if ( ok )
    {
        atomic_store(&s_medium, found);
    }
    return ok;
}

bool kode_file_data_on(void)
{
    return true;
}

const char *kode_file_data_words(void)
{
    return "sd/, flash/ or " KODE_FILE_DATA_NAME "/";
}

bool kode_file_data_root(char *out, uint32_t cap)
{
    bool ok = khal_once_try(&kode_file_data_once, &data_look);

    if ( ok )
    {
        AppDataMedium m = atomic_load(&s_medium);

        /* No folder yet: where the internal memory's would be, so a read finds nothing. */
        if ( APPDATA_MEDIUM_NONE == m )
        {
            m = APPDATA_MEDIUM_FS;
        }
        ok = app_folder_path(out, (size_t)cap, m, APP_TREE_FILES, s_project);
        if ( !ok )
        {
            kode_err_set("%s: no room for the folder's path", KODE_FILE_DATA_NAME);
        }
    }
    return ok;
}

/** @brief What the make request carries. */
typedef struct {
    const char   *project;  /**< The app's project name.        */
    AppDataMedium medium;   /**< Out: where AO_Storage made it. */
} data_make_t;

/** @brief Ask AO_Storage to make the folder where a new one goes. */
static kode_status_t data_make_op(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the data_make_t the caller passed */
    data_make_t *const t = (data_make_t *)ctx;

    return kode_block_appfiles_make(t->project, &t->medium);
}

/**
 * @brief The first write's one-shot body: have AO_Storage make the folder the
 *        lookup did not find, on the medium it picks for a new one.
 * @return true when the folder is there; false with the error set.
 */
static bool data_make(void)
{
    data_make_t   t  = { s_project, APPDATA_MEDIUM_NONE };
    kode_status_t rc = KODE_OK;
    bool          ok = (APPDATA_MEDIUM_NONE != atomic_load(&s_medium));

    if ( !ok )
    {
        rc = kode_file_sys(&data_make_op, &t);
        ok = (KODE_OK == rc) && (APPDATA_MEDIUM_NONE != t.medium);
    }
    if ( ok )
    {
        if ( APPDATA_MEDIUM_NONE != t.medium )
        {
            atomic_store(&s_medium, t.medium);
        }
    }
    else if ( KODE_NO_RESOURCES == rc )
    {
        kode_err_set("%s: the folder could not be made: no medium has room for it",
                     KODE_FILE_DATA_NAME);
    }
    else
    {
        kode_err_set("%s: the folder could not be made: %s", KODE_FILE_DATA_NAME, kode_file_why(rc));
    }
    return ok;
}

bool kode_file_data_make(void)
{
    return khal_once_try(&kode_file_data_make_once, &data_make);
}

bool kode_file_data_is_root(const char *vol)
{
    char folder[APPDATA_FOLDER_MAX];
    bool is = false;

    if ( khal_once_done(&kode_file_data_once) )
    {
        AppDataMedium m = atomic_load(&s_medium);

        if ( APPDATA_MEDIUM_NONE == m )
        {
            m = APPDATA_MEDIUM_FS;
        }
        if ( app_folder_path(folder, sizeof(folder), m, APP_TREE_FILES, s_project) )
        {
            is = (strcmp(folder, vol) == 0);
        }
    }
    return is;
}

#endif /* CONFIG_KODEOS_BOOT_ROLE_OS */
