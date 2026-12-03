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

/** @brief Media in the order a lookup asks them: the one that wins first. */
#define DATA_LOOK_COUNT 2U

/** @brief Media in the order a first write tries them. */
#define DATA_MAKE_COUNT 2U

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

/** @brief One make-folder. */
/* cppcheck-suppress constParameterCallback ; the signature is the one kode_file_sys() takes */
static kode_status_t data_mkdir_op(void *ctx)
{
    /* cppcheck-suppress misra-c2012-11.5 ; the context is the data_try_t the caller passed */
    const data_try_t *const t = (const data_try_t *)ctx;

    return kode_block_file_create_folder(t->path);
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
    static const AppDataMedium ORDER[DATA_LOOK_COUNT] = { APPDATA_MEDIUM_FS, APPDATA_MEDIUM_SD };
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
    for ( uint32_t i = 0U; ok && (DATA_LOOK_COUNT > i) && (APPDATA_MEDIUM_NONE == found); i++ )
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

/**
 * @brief Make the files folder on @p m, and every folder above it the medium lacks.
 * @param m The medium.
 * @return The last storage answer: KODE_OK when the folder is there.
 */
static kode_status_t data_make_on(AppDataMedium m)
{
    char          folder[APPDATA_FOLDER_MAX];
    char          part[APPDATA_FOLDER_MAX];
    data_try_t    t  = { part, { false, false, 0U } };
    kode_status_t rc = KODE_ERROR;

    if ( app_folder_path(folder, sizeof(folder), m, APP_TREE_FILES, s_project) )
    {
        const uint32_t len = (uint32_t)strlen(folder);
        uint32_t       i   = 1U;

        /* Past the volume's own "/<volume>": that one is there or the medium is not. */
        while ( (len > i) && ('/' != folder[i]) )
        {
            i++;
        }
        rc = KODE_OK;
        while ( (KODE_OK == rc) && (len > i) )
        {
            i++;
            while ( (len > i) && ('/' != folder[i]) )
            {
                i++;
            }
            (void)memcpy(part, folder, i);
            part[i] = '\0';
            rc      = kode_file_sys(&data_mkdir_op, &t);
            if ( KODE_EXISTS == rc )
            {
                rc = KODE_OK;
            }
        }
    }
    return rc;
}

/**
 * @brief The first write's one-shot body: make the folder the lookup did not find.
 * @return true when the folder is there; false with the error set.
 */
static bool data_make(void)
{
    static const AppDataMedium ORDER[DATA_MAKE_COUNT] = { APPDATA_MEDIUM_SD, APPDATA_MEDIUM_FS };
    AppDataMedium              made = atomic_load(&s_medium);
    kode_status_t              rc   = KODE_OK;

    for ( uint32_t i = 0U; (DATA_MAKE_COUNT > i) && (APPDATA_MEDIUM_NONE == made); i++ )
    {
        rc = data_make_on(ORDER[i]);
        if ( KODE_OK == rc )
        {
            made = ORDER[i];
            atomic_store(&s_medium, made);
        }
    }
    if ( APPDATA_MEDIUM_NONE == made )
    {
        kode_err_set("%s: the folder could not be made: %s", KODE_FILE_DATA_NAME, kode_file_why(rc));
    }
    return APPDATA_MEDIUM_NONE != made;
}

bool kode_file_data_make(void)
{
    return khal_once_try(&kode_file_data_make_once, &data_make);
}

bool kode_file_data_is_root(const char *vol)
{
    char folder[APPDATA_FOLDER_MAX];
    bool is = false;

    if ( KHAL_ONCE_DONE == atomic_load(&kode_file_data_once.state) )
    {
        AppDataMedium m = atomic_load(&s_medium);

        if ( APPDATA_MEDIUM_NONE == m )
        {
            m = APPDATA_MEDIUM_FS;
        }
        is = app_folder_path(folder, sizeof(folder), m, APP_TREE_FILES, s_project)
             && (strcmp(folder, vol) == 0);
    }
    return is;
}

#endif /* CONFIG_KODEOS_BOOT_ROLE_OS */
