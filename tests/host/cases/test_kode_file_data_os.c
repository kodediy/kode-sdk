/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kode_file_data_os.c
 * @brief In the kodeOS image data/ is no path word and names no folder.
 */
#include <stdio.h>
#include <string.h>

#include "unity.h"

#define kode_file_data_once    kode_file_data_once_os_build
#define kode_file_data_on      kode_file_data_on_os_build
#define kode_file_data_words   kode_file_data_words_os_build
#define kode_file_data_root    kode_file_data_root_os_build
#define kode_file_data_make    kode_file_data_make_os_build
#define kode_file_data_is_root kode_file_data_is_root_os_build
#include "kode_file_data.c"
#undef kode_file_data_is_root
#undef kode_file_data_make
#undef kode_file_data_root
#undef kode_file_data_words
#undef kode_file_data_on
#undef kode_file_data_once

#include "kode_entry.h"

TEST_CASE("in the OS role data is a bad path", "[kode_file]")
{
    char out[KODE_PATH_MAX];

#if !CONFIG_KODEOS_BOOT_ROLE_OS
    TEST_FAIL_MESSAGE("CONFIG_KODEOS_BOOT_ROLE_OS is not set: this case would be "
                      "asserting about the app build");
#endif
    (void)memset(out, 'x', sizeof(out));
    kode_err_set("%s", "");
    TEST_ASSERT_FALSE(kode_file_data_on_os_build());
    TEST_ASSERT_FALSE(kode_file_data_root_os_build(out, sizeof(out)));
    TEST_ASSERT_FALSE(kode_file_data_make_os_build());
    TEST_ASSERT_FALSE(kode_file_data_is_root_os_build("/storage"));
    TEST_ASSERT_EQUAL_STRING("", kode_error());
}

TEST_CASE("in the OS role a bad path says to start with sd/ or flash/", "[kode_file]")
{
    char said[KODE_PATH_MAX];

    (void)snprintf(said, sizeof(said), "start with %s", kode_file_data_words_os_build());
    TEST_ASSERT_EQUAL_STRING("start with sd/ or flash/", said);
}
