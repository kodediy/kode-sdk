/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_net_time.c
 * @brief The network's time, and a real certificate judged with it by mbedTLS.
 */
#include <string.h>

#include "unity.h"

#include "mbedtls/platform_time.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include "fakes.h"
#include "kdrv_clocks.h"
#include "khal_time.h"

#define US_PER_S      1000000ULL    /**< Microseconds in a second. */
#define DAY_S         86400ULL      /**< Seconds in a day. */

#define CERT_FROM_S   1797266040ULL /**< 2026-12-14T16:34:00Z, the first second CERT_PEM is valid. */
#define CERT_TO_S     1805042040ULL /**< 2027-03-14T16:34:00Z, its last. */
#define TRUE_S        (CERT_FROM_S + (3ULL * DAY_S)) /**< The true time of these cases. */

/** @brief A self-signed certificate of 90 days, as a broker renews them. */
static const char CERT_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBQzCB6qADAgECAgEBMAoGCCqGSM49BAMCMCExHzAdBgNVBAMMFmJyb2tlci5l\n"
    "eGFtcGxlLmludmFsaWQwHhcNMjYxMjE0MTYzNDAwWhcNMjcwMzE0MTYzNDAwWjAh\n"
    "MR8wHQYDVQQDDBZicm9rZXIuZXhhbXBsZS5pbnZhbGlkMFkwEwYHKoZIzj0CAQYI\n"
    "KoZIzj0DAQcDQgAEHoI74clnZedku2vBSa3YOK9HkjEvT8fWQUrHz3C9AlrYyYtk\n"
    "VgcUOG0+3jWflmS/qEB2hEy/rUekJH/rH61xaKMTMBEwDwYDVR0TAQH/BAUwAwEB\n"
    "/zAKBggqhkjOPQQDAgNIADBFAiBKFmMWFqndUW4ccBfSMZc4Qlk/mieeHtPGFvk+\n"
    "4U4MNgIhAPRAyInCRK+6qZa3m25CtaS4Ai7AxTaNHkBNMGo13Gky\n"
    "-----END CERTIFICATE-----\n";

/** @brief A board that just started, its wall clock at @p wall_s (0: not set). */
static void board_starts(uint64_t wall_s)
{
    fake_nvs_reset();
    fake_time_reset();
    fake_time_wall_set(wall_s * US_PER_S);
    (void)kdrv_clocks_net_note(KDRV_CLOCKS_NET_NONE, 0U);
}

/**
 * @brief Verify CERT_PEM with mbedTLS, its clock being the driver's.
 * @return The verify flags: 0 for a certificate accepted.
 */
static uint32_t verify(void)
{
    mbedtls_x509_crt crt;
    uint32_t         flags = 0U;

    TEST_ASSERT_EQUAL_INT(PSA_SUCCESS, psa_crypto_init());
    TEST_ASSERT_EQUAL_INT(0, mbedtls_platform_set_time(&kdrv_clocks_tls_time));
    mbedtls_x509_crt_init(&crt);
    TEST_ASSERT_EQUAL_INT(0, mbedtls_x509_crt_parse(&crt, (const unsigned char *)CERT_PEM,
                                                    sizeof(CERT_PEM)));
    (void)mbedtls_x509_crt_verify(&crt, &crt, NULL, NULL, &flags, NULL, NULL);
    mbedtls_x509_crt_free(&crt);
    return flags;
}

TEST_CASE("with no network time a certificate is judged with the wall clock", "[net_time]")
{
    board_starts(TRUE_S);
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_NONE, kdrv_clocks_net_source());
    TEST_ASSERT_EQUAL_HEX32(0U, verify());

    board_starts(TRUE_S - (13ULL * DAY_S));
    TEST_ASSERT_EQUAL_HEX32(MBEDTLS_X509_BADCERT_FUTURE, verify());

    board_starts(0U);
    TEST_ASSERT_EQUAL_HEX32(MBEDTLS_X509_BADCERT_FUTURE, verify());
}

TEST_CASE("a certificate is accepted with a wall clock set behind", "[net_time]")
{
    board_starts(TRUE_S - (13ULL * DAY_S));
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, TRUE_S));
    TEST_ASSERT_EQUAL_HEX32(0U, verify());
    TEST_ASSERT_TRUE((TRUE_S - (13ULL * DAY_S)) == (khal_time_wall_us() / US_PER_S));
}

TEST_CASE("a certificate is accepted with a wall clock set ahead", "[net_time]")
{
    board_starts(TRUE_S + (1000ULL * DAY_S));
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, TRUE_S));
    TEST_ASSERT_EQUAL_HEX32(0U, verify());
    TEST_ASSERT_TRUE((TRUE_S + (1000ULL * DAY_S)) == (khal_time_wall_us() / US_PER_S));
}

TEST_CASE("a certificate is accepted with a wall clock that was never set", "[net_time]")
{
    board_starts(0U);
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, TRUE_S));
    TEST_ASSERT_EQUAL_HEX32(0U, verify());
    TEST_ASSERT_FALSE(kdrv_clocks_wall_known());
}

/* The dates are still checked: the network's time refuses what is expired or
 * not valid yet, whatever the wall clock says. */
TEST_CASE("a certificate out of its dates is refused with a wall clock inside them",
          "[net_time]")
{
    board_starts(TRUE_S);
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, CERT_TO_S + 1U));
    TEST_ASSERT_EQUAL_HEX32(MBEDTLS_X509_BADCERT_EXPIRED, verify());
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, CERT_FROM_S - 1U));
    TEST_ASSERT_EQUAL_HEX32(MBEDTLS_X509_BADCERT_FUTURE, verify());
}

/* The hour a person sets, and the one a new zone moves, are the wall clock's. */
TEST_CASE("setting the wall clock does not move the network's time", "[net_time]")
{
    time_t out = 0;

    board_starts(0U);
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, TRUE_S));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_clocks_wall_set_iso("2031-01-01T00:00:00Z"));
    TEST_ASSERT_TRUE((time_t)TRUE_S == kdrv_clocks_tls_time(&out));
    TEST_ASSERT_TRUE((time_t)TRUE_S == out);
}

/* The monotonic time carries what the board slept in light sleep, so the
 * network's time is right on the wake with nobody asked. */
TEST_CASE("the network's time goes on through a rest", "[net_time]")
{
    board_starts(0U);
    fake_time_advance_ms(90U * 1000U);
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, CERT_FROM_S - 3600U));
    TEST_ASSERT_EQUAL_HEX32(MBEDTLS_X509_BADCERT_FUTURE, verify());

    fake_time_advance_ms(8U * 3600U * 1000U);
    TEST_ASSERT_TRUE((time_t)(CERT_FROM_S + (7U * 3600U)) == kdrv_clocks_tls_time(NULL));
    TEST_ASSERT_EQUAL_HEX32(0U, verify());
}

TEST_CASE("a restart forgets the network's time rather than keep an old one", "[net_time]")
{
    board_starts(0U);
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, TRUE_S));
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_SNTP, kdrv_clocks_net_source());

    board_starts(TRUE_S + 60U);
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_NONE, kdrv_clocks_net_source());
    TEST_ASSERT_TRUE((time_t)(TRUE_S + 60U) == kdrv_clocks_tls_time(NULL));
}

TEST_CASE("a time server's answer is not replaced by a web server's", "[net_time]")
{
    board_starts(0U);
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_HTTP, TRUE_S));
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_HTTP, kdrv_clocks_net_source());
    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_HTTP, TRUE_S + 5U));
    TEST_ASSERT_TRUE((time_t)(TRUE_S + 5U) == kdrv_clocks_tls_time(NULL));

    TEST_ASSERT_TRUE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, TRUE_S + 9U));
    TEST_ASSERT_FALSE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_HTTP, TRUE_S));
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_SNTP, kdrv_clocks_net_source());
    TEST_ASSERT_TRUE((time_t)(TRUE_S + 9U) == kdrv_clocks_tls_time(NULL));
}

TEST_CASE("a second no server can mean is not the network's time", "[net_time]")
{
    board_starts(TRUE_S);
    TEST_ASSERT_FALSE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, 0U));
    TEST_ASSERT_FALSE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, 1577836800U));
    TEST_ASSERT_FALSE(kdrv_clocks_net_note(KDRV_CLOCKS_NET_HTTP, (uint64_t)UINT32_MAX + 1U));
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_NONE, kdrv_clocks_net_source());
}

/* ---- The Date of an HTTP answer ------------------------------------------- */

TEST_CASE("the Date of an HTTP answer is read", "[net_time]")
{
    uint64_t s = 0U;

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_clocks_http_date("Mon, 14 Dec 2026 16:34:00 GMT", &s));
    TEST_ASSERT_TRUE(CERT_FROM_S == s);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_clocks_http_date("Tue, 29 Feb 2028 23:59:59 GMT", &s));
    TEST_ASSERT_TRUE(1835481599ULL == s);
}

TEST_CASE("a Date of any other shape is refused and writes nothing", "[net_time]")
{
    static const char *const BAD[] = {
        "", "14 Dec 2026 16:34:00 GMT", "Mon, 14 Dec 2026 16:34:00 UTC",
        "Mon, 14 Dec 2026 16:34:00 GMT ", "Mon, 14 dec 2026 16:34:00 GMT",
        "Mon, 14 anF 2026 16:34:00 GMT", "Monday, 14-Dec-26 16:34:00 GMT",
        "Mon Dec 14 16:34:00 2026", "Mon, 31 Feb 2026 16:34:00 GMT",
        "Mon, 14 Dec 2026 24:00:00 GMT", "Mon, 1x Dec 2026 16:34:00 GMT",
    };
    uint64_t s = 7U;

    for ( size_t i = 0U; (sizeof(BAD) / sizeof(BAD[0])) > i; i++ )
    {
        TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_DENIED, kdrv_clocks_http_date(BAD[i], &s), BAD[i]);
    }
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_clocks_http_date(NULL, &s));
    TEST_ASSERT_TRUE(7U == s);
}
