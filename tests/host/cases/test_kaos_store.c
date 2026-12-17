/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kaos_store.c
 * @brief The apps' store as kodeOS sees it: the names, the share's rule, the
 *        common namespace and an app's erase.
 */
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "kaos_store.h"
#include "khal_nvs.h"
#include "kqp_config.h"

#define OUT_CAP  32U   /**< Room for any value these cases read back. */

/* ---- Names ---------------------------------------------------------------- */

TEST_CASE("an app's namespace is the prefix and its name's hash", "[kaos_store]")
{
    char ns[KAOS_STORE_NS_SIZE];

    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("alpha", ns, sizeof(ns)));
    TEST_ASSERT_EQUAL_STRING("kapp.5d8b6dab", ns);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("", ns, sizeof(ns)));
    TEST_ASSERT_EQUAL_STRING("kapp.811c9dc5", ns);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("arduino-lib-builder", ns, sizeof(ns)));
    TEST_ASSERT_EQUAL_STRING("kapp.7c99a9e3", ns);
}

TEST_CASE("two names make two namespaces, one name always the same", "[kaos_store]")
{
    char a[KAOS_STORE_NS_SIZE];
    char b[KAOS_STORE_NS_SIZE];
    char again[KAOS_STORE_NS_SIZE];

    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("SettingA", a, sizeof(a)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("SettingB", b, sizeof(b)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("SettingA", again, sizeof(again)));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(a, b));
    TEST_ASSERT_EQUAL_STRING(a, again);
}

/* A name runs to esp_app_desc_t's 31 characters; past them nothing counts. */
TEST_CASE("a name is hashed up to a project name's length", "[kaos_store]")
{
    char thirty_one[KAOS_STORE_NS_SIZE];
    char longer[KAOS_STORE_NS_SIZE];

    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("0123456789012345678901234567890",
                                                 thirty_one, sizeof(thirty_one)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_ns("0123456789012345678901234567890xyz",
                                                 longer, sizeof(longer)));
    TEST_ASSERT_EQUAL_STRING(thirty_one, longer);
}

TEST_CASE("a namespace with no room or no name is refused", "[kaos_store]")
{
    char ns[KAOS_STORE_NS_SIZE];

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kaos_store_ns("alpha", ns, sizeof(ns) - 1U));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kaos_store_ns(NULL, ns, sizeof(ns)));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kaos_store_ns("alpha", NULL, sizeof(ns)));
}

TEST_CASE("the share takes the common namespace and every app's, no other",
          "[kaos_store]")
{
    TEST_ASSERT_TRUE(kaos_store_in_share(KODE_NVS_NAMESPACE));
    TEST_ASSERT_TRUE(kaos_store_in_share("kapp.5d8b6dab"));
    TEST_ASSERT_TRUE(kaos_store_in_share("kapp.00000000"));
    TEST_ASSERT_FALSE(kaos_store_in_share("kappmgr"));
    TEST_ASSERT_FALSE(kaos_store_in_share("kapp."));
    TEST_ASSERT_FALSE(kaos_store_in_share("kapp.5d8b6da"));
    TEST_ASSERT_FALSE(kaos_store_in_share("kapp.5d8b6dabc"));
    TEST_ASSERT_FALSE(kaos_store_in_share("kapp.5D8B6DAB"));
    TEST_ASSERT_FALSE(kaos_store_in_share("kapp.5d8b6dag"));
    TEST_ASSERT_FALSE(kaos_store_in_share("kgui"));
    TEST_ASSERT_FALSE(kaos_store_in_share(NULL));
}

/* ---- kodeOS's own store: the common one --------------------------------- */

TEST_CASE("kodeOS writes and reads the common namespace", "[kaos_store]")
{
    char out[OUT_CAP];

    fake_nvs_reset();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_set("room", "kitchen"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_get_str(KODE_NVS_NAMESPACE, "room",
                                                    out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("kitchen", out);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_get("room", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("kitchen", out);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)KODE_NVS_SHARE_MAX, (uint32_t)fake_nvs_last_share());
    TEST_ASSERT_TRUE(kaos_store_in_share == fake_nvs_last_in_share());
}

TEST_CASE("kodeOS lists and deletes in the common namespace", "[kaos_store]")
{
    char key[OUT_CAP];

    fake_nvs_reset();
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str(KODE_NVS_NAMESPACE, "netid", "7"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_key(0U, key, sizeof(key)));
    TEST_ASSERT_EQUAL_STRING("netid", key);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kaos_store_key(1U, key, sizeof(key)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_del("netid"));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kaos_store_get("netid", key, sizeof(key)));
}

TEST_CASE("a set past the share is refused", "[kaos_store]")
{
    fake_nvs_reset();
    fake_nvs_full(true);
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kaos_store_set("room", "kitchen"));
    fake_nvs_full(false);
}

/* ---- An app's whole store ------------------------------------------------- */

TEST_CASE("forgetting an app erases its namespace and nobody else's", "[kaos_store]")
{
    char out[OUT_CAP];

    fake_nvs_reset();
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str("kapp.5d8b6dab", "best", "10"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str("kapp.5d8b6dab", "name", "x"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str("kapp.af81e4c7", "best", "20"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str(KODE_NVS_NAMESPACE, "best", "30"));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kaos_store_forget("alpha"));

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, khal_nvs_get_str("kapp.5d8b6dab", "best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, khal_nvs_get_str("kapp.5d8b6dab", "name", out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_get_str("kapp.af81e4c7", "best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_get_str(KODE_NVS_NAMESPACE, "best", out, sizeof(out)));
}

TEST_CASE("forgetting an app that kept nothing says so", "[kaos_store]")
{
    fake_nvs_reset();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kaos_store_forget("alpha"));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kaos_store_forget(NULL));
}
