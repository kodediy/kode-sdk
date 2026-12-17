/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kaos_store_app.c
 * @brief The apps' store as an app sees it: its own namespace first, the
 *        common one behind it.
 *
 * The suite builds kodeOS's role; the app's is kaos_store.c compiled again
 * here, under its own names, with the role flag taken away.
 */
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "fakes.h"
#include "khal_nvs.h"
#include "kqp_config.h"
#include "Mockkdrv_slot.h"

#undef CONFIG_KODEOS_BOOT_ROLE_OS
#define kaos_store_ns       app_store_ns
#define kaos_store_in_share app_store_in_share
#define kaos_store_get      app_store_get
#define kaos_store_set      app_store_set
#define kaos_store_del      app_store_del
#define kaos_store_key      app_store_key
#define kaos_store_forget   app_store_forget
#include "kaos_store.c"
#undef kaos_store_ns
#undef kaos_store_in_share
#undef kaos_store_get
#undef kaos_store_set
#undef kaos_store_del
#undef kaos_store_key
#undef kaos_store_forget

#define OUT_CAP   32U               /**< Room for any value these cases read back. */
#define NS_ALPHA  "kapp.5d8b6dab"   /**< The namespace of the app "alpha". */
#define NS_BETA   "kapp.af81e4c7"   /**< The namespace of the app "beta". */

/** @brief The running app's project name; "" fails the read. */
static const char *s_project = "alpha";

/** @brief kdrv_running_desc(): names s_project. */
static kode_status_t stub_running(kdrv_slot_desc_t *out, int calls)
{
    (void)calls;
    (void)memset(out, 0, sizeof(*out));
    if ( '\0' == s_project[0] )
    {
        return KODE_ERROR;
    }
    (void)snprintf(out->project, sizeof(out->project), "%s", s_project);
    return KODE_OK;
}

/** @brief An empty store, with the app @p project running. */
static void app_running(const char *project)
{
    fake_nvs_reset();
    s_project = project;
    kdrv_running_desc_Stub(&stub_running);
}

TEST_CASE("an app's write lands in its own namespace", "[kaos_store]")
{
    char out[OUT_CAP];

    app_running("alpha");
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_set("best", "10"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_get_str(NS_ALPHA, "best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("10", out);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED,
                          khal_nvs_get_str(KODE_NVS_NAMESPACE, "best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)KODE_NVS_SHARE_MAX, (uint32_t)fake_nvs_last_share());
    TEST_ASSERT_TRUE(app_store_in_share == fake_nvs_last_in_share());
}

TEST_CASE("two apps keep two values under one key", "[kaos_store]")
{
    char out[OUT_CAP];

    app_running("alpha");
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_set("best", "10"));
    s_project = "beta";
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_set("best", "20"));

    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_get("best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("20", out);
    s_project = "alpha";
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_get("best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("10", out);
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_get_str(NS_BETA, "best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("20", out);
}

/* What an earlier SDK kept, and what kodeOS's console provisions. */
TEST_CASE("an app reads the common namespace when it kept nothing of its own",
          "[kaos_store]")
{
    char out[OUT_CAP];

    app_running("alpha");
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str(KODE_NVS_NAMESPACE, "netid", "7"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_get("netid", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("7", out);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, app_store_get("other", out, sizeof(out)));
}

TEST_CASE("an app's own value comes before the common one", "[kaos_store]")
{
    char out[OUT_CAP];

    app_running("alpha");
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str(KODE_NVS_NAMESPACE, "best", "1"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_set("best", "10"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_get("best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("10", out);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
                          khal_nvs_get_str(KODE_NVS_NAMESPACE, "best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("1", out);
}

TEST_CASE("an app lists and deletes its own keys alone", "[kaos_store]")
{
    char key[OUT_CAP];
    char out[OUT_CAP];

    app_running("alpha");
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str(KODE_NVS_NAMESPACE, "netid", "7"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, khal_nvs_set_str(NS_BETA, "theirs", "2"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_set("mine", "1"));

    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_key(0U, key, sizeof(key)));
    TEST_ASSERT_EQUAL_STRING("mine", key);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, app_store_key(1U, key, sizeof(key)));

    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_del("mine"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_store_del("netid"));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, khal_nvs_get_str(NS_ALPHA, "mine", out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(KODE_OK,
                          khal_nvs_get_str(KODE_NVS_NAMESPACE, "netid", out, sizeof(out)));
}

TEST_CASE("an app whose name cannot be read reaches no store", "[kaos_store]")
{
    char out[OUT_CAP];

    app_running("");
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, app_store_set("best", "10"));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, app_store_get("best", out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, app_store_del("best"));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, app_store_key(0U, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT32(0U, fake_nvs_count());
}
