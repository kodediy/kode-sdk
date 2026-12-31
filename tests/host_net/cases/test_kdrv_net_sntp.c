/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_net_sntp.c
 * @brief The time client: its start and stop, whose clock an answer writes,
 *        and the first secure request, which waits for one.
 */
#include <stdio.h>

#include "unity.h"

#include "Mockesp_http_client.h"

#include "kdrv_clocks.h"
#include "kdrv_net.h"
#include "khal_time.h"
#include "sntp_stub.h"
#include "time_stub.h"

/** @brief An answer nobody gives here. */
static void never_synced(uint64_t unix_s)
{
    (void)unix_s;
}

/* A stop with no client is nothing, and a client stopped is one sync_now
 * refuses, as before it was ever started. */
TEST_CASE("the time client stops once, and a start after the stop makes it again",
          "[kdrv_net_sntp]")
{
    sntp_stub_reset();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_stop());
    TEST_ASSERT_EQUAL_UINT(0U, sntp_stub_deinits());

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_start(&never_synced));
    TEST_ASSERT_EQUAL_UINT(1U, sntp_stub_inits());

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_stop());
    TEST_ASSERT_EQUAL_UINT(1U, sntp_stub_deinits());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_stop());
    TEST_ASSERT_EQUAL_UINT(1U, sntp_stub_deinits());
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_net_sntp_sync_now());

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_start(&never_synced));
    TEST_ASSERT_EQUAL_UINT(2U, sntp_stub_inits());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_sync_now());

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_stop());
}

/* ---- Whose clock an answer writes ------------------------------------------ */

#define NET_S    1797500000ULL   /**< What the time server says: 2026-12-17. */
#define HAND_S   1796400000ULL   /**< An hour a person set: 13 days behind. */

static unsigned s_synced;        /**< Calls of the driver's own hook. */
static uint64_t s_synced_s;      /**< The second the last one was told. */
static unsigned s_told;          /**< Calls of a program's hook. */

/** @brief AO_Net's side of an answer. */
static void on_synced(uint64_t unix_s)
{
    ++s_synced;
    s_synced_s = unix_s;
}

/** @brief A program's own hook, given to lwIP's client. */
static void program_told(struct timeval *tv)
{
    TEST_ASSERT_TRUE((time_t)NET_S == tv->tv_sec);
    ++s_told;
}

/** @brief A board just started: no client, no network time, its wall clock at @p wall_s. */
static void clock_fresh(uint64_t wall_s, bool set_by_network)
{
    (void)kdrv_net_sntp_stop();
    sntp_stub_reset();
    (void)kdrv_clocks_net_note(KDRV_CLOCKS_NET_NONE, 0U);
    time_stub_set_ms(1000U);
    time_stub_at(0U, NULL);
    time_stub_wall(wall_s, set_by_network);
    s_synced   = 0U;
    s_synced_s = 0U;
    s_told     = 0U;
}

TEST_CASE("an answer is kept for TLS and leaves a person's clock alone", "[kdrv_net_sntp]")
{
    clock_fresh(HAND_S, false);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_start(&on_synced));
    sntp_stub_answer(NET_S);

    TEST_ASSERT_EQUAL_UINT64(HAND_S, time_stub_wall_s());
    TEST_ASSERT_EQUAL_UINT(0U, s_synced);
    TEST_ASSERT_TRUE(sntp_stub_completed());
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_SNTP, kdrv_clocks_net_source());
    TEST_ASSERT_NOT_NULL(sntp_stub_tls_clock());
    TEST_ASSERT_TRUE((time_t)NET_S == sntp_stub_tls_clock()(NULL));
    (void)kdrv_net_sntp_stop();
}

TEST_CASE("an answer sets the network's clock and says so once", "[kdrv_net_sntp]")
{
    clock_fresh(0U, true);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_start(&on_synced));
    sntp_stub_answer(NET_S);

    TEST_ASSERT_EQUAL_UINT64(NET_S, time_stub_wall_s());
    TEST_ASSERT_EQUAL_UINT(1U, s_synced);
    TEST_ASSERT_EQUAL_UINT64(NET_S, s_synced_s);
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_SNTP, kdrv_clocks_net_source());
    (void)kdrv_net_sntp_stop();
}

/* Arduino's configTime() names servers of its own and expects the clock set,
 * whatever `time_auto` says: the sketch asked for it. */
TEST_CASE("a program's own time client sets the clock and is told", "[kdrv_net_sntp]")
{
    clock_fresh(HAND_S, false);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_start(&on_synced));
    sntp_stub_program_client("time.example.invalid", &program_told);
    sntp_stub_answer(NET_S);

    TEST_ASSERT_EQUAL_UINT64(NET_S, time_stub_wall_s());
    TEST_ASSERT_EQUAL_UINT(1U, s_told);
    TEST_ASSERT_EQUAL_UINT(0U, s_synced);
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_SNTP, kdrv_clocks_net_source());
    (void)kdrv_net_sntp_stop();
}

TEST_CASE("a client a program runs already is left to it on a person's clock",
          "[kdrv_net_sntp]")
{
    clock_fresh(HAND_S, false);
    sntp_stub_program_client("time.example.invalid", &program_told);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_start(&on_synced));
    TEST_ASSERT_EQUAL_UINT(0U, sntp_stub_inits());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_sync_now());
    sntp_stub_answer(NET_S);

    TEST_ASSERT_EQUAL_UINT64(NET_S, time_stub_wall_s());
    TEST_ASSERT_EQUAL_UINT(1U, s_told);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_stop());
    TEST_ASSERT_EQUAL_UINT(0U, sntp_stub_deinits());
}

/* ---- The first secure request ---------------------------------------------- */

#define T0_MS        1000U    /**< khal_time_ms() when each request begins. */
#define BUDGET_MS    15000U   /**< What each request may take. */
#define ANSWER_MS    300U     /**< How long the time server takes to answer. */

static int         s_client;              /**< The client every request is given. */
static unsigned    s_date_asks;           /**< Requests for a Date. */
static unsigned    s_requests;            /**< The others. */
static uint32_t    s_request_ms;          /**< khal_time_ms() when the last of them was made. */
static int         s_request_timeout;     /**< The timeout it was given. */
static const char *s_date;                /**< The Date the web server sends; NULL for no answer. */
static uint32_t    s_date_takes_ms;       /**< How long it takes. */
static esp_http_client_config_t s_cfg;    /**< The configuration of the client in hand. */
static bool        s_is_date;             /**< The client in hand asks for a Date. */

/** @brief Stands in for init: counts what is asked. */
static esp_http_client_handle_t req_init(const esp_http_client_config_t *cfg, int calls)
{
    (void)calls;
    s_cfg     = *cfg;
    s_is_date = (HTTP_METHOD_HEAD == cfg->method);
    if ( s_is_date )
    {
        ++s_date_asks;
        TEST_ASSERT_EQUAL_STRING("http://app.kode.diy/", cfg->url);
        TEST_ASSERT_TRUE(cfg->disable_auto_redirect);
    }
    else
    {
        ++s_requests;
        s_request_ms      = khal_time_ms();
        s_request_timeout = cfg->timeout_ms;
    }
    return (esp_http_client_handle_t)&s_client;
}

/** @brief Stands in for the connect: refused, but for a Date that will come. */
static esp_err_t req_open(esp_http_client_handle_t h, int len, int calls)
{
    esp_err_t err = ESP_FAIL;

    (void)h; (void)len; (void)calls;
    if ( s_is_date )
    {
        time_stub_advance_ms(s_date_takes_ms);
        if ( NULL != s_date )
        {
            err = ESP_OK;
        }
    }
    return err;
}

/** @brief Stands in for the headers: the Date goes through the client's hook. */
static int64_t req_headers(esp_http_client_handle_t h, int calls)
{
    char key[]     = "Date";
    char value[64] = "";
    esp_http_client_event_t evt = {
        .event_id = HTTP_EVENT_ON_HEADER, .client = h, .user_data = s_cfg.user_data,
        .header_key = key, .header_value = value,
    };

    (void)calls;
    TEST_ASSERT_TRUE(s_is_date);
    (void)snprintf(value, sizeof(value), "%s", s_date);
    TEST_ASSERT_NOT_NULL(s_cfg.event_handler);
    (void)s_cfg.event_handler(&evt);
    return 0;
}

/** @brief The time server's answer, while a request waits. */
static void server_answers(void)
{
    sntp_stub_answer(NET_S);
}

/** @brief Online with a person's clock and no network time yet. */
static void request_fresh(void)
{
    clock_fresh(HAND_S, false);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_start(&on_synced));
    s_date_asks     = 0U;
    s_requests      = 0U;
    s_request_ms    = 0U;
    s_date          = NULL;
    s_date_takes_ms = 0U;
    Mockesp_http_client_Init();
    esp_http_client_init_Stub(&req_init);
    esp_http_client_open_Stub(&req_open);
    esp_http_client_fetch_headers_Stub(&req_headers);
    esp_http_client_set_timeout_ms_IgnoreAndReturn(ESP_OK);
    esp_http_client_set_header_IgnoreAndReturn(ESP_OK);
    esp_http_client_close_IgnoreAndReturn(ESP_OK);
    esp_http_client_cleanup_IgnoreAndReturn(ESP_OK);
    esp_http_client_get_and_clear_last_tls_error_IgnoreAndReturn(ESP_OK);
}

/** @brief One GET of @p url; its own connection always fails here. */
static void get(const char *url)
{
    kdrv_net_http_result_t r;

    TEST_ASSERT_EQUAL_INT(KODE_ERROR,
                          kdrv_net_http_get(url, NULL, NULL, 0U, &r, BUDGET_MS));
}

/** @brief Leave no client and no mock behind. */
static void request_done(void)
{
    Mockesp_http_client_Destroy();
    (void)kdrv_net_sntp_stop();
    (void)kdrv_clocks_net_note(KDRV_CLOCKS_NET_NONE, 0U);
}

TEST_CASE("the first https request waits for the time server's answer", "[kdrv_net_sntp]")
{
    request_fresh();
    time_stub_at(T0_MS + ANSWER_MS, &server_answers);
    get("https://example.invalid/");

    TEST_ASSERT_EQUAL_UINT(1U, s_requests);
    TEST_ASSERT_EQUAL_UINT(0U, s_date_asks);
    TEST_ASSERT_UINT32_WITHIN(50U, T0_MS + ANSWER_MS, s_request_ms);
    TEST_ASSERT_EQUAL_INT((int)(BUDGET_MS - (s_request_ms - T0_MS)), s_request_timeout);
    TEST_ASSERT_TRUE((time_t)NET_S == kdrv_clocks_tls_time(NULL));

    get("https://example.invalid/");
    TEST_ASSERT_EQUAL_UINT32(khal_time_ms(), s_request_ms);
    TEST_ASSERT_EQUAL_INT((int)BUDGET_MS, s_request_timeout);
    request_done();
}

TEST_CASE("a plain http request waits for no time", "[kdrv_net_sntp]")
{
    request_fresh();
    get("http://example.invalid/");
    TEST_ASSERT_EQUAL_UINT32(T0_MS, s_request_ms);
    TEST_ASSERT_EQUAL_UINT(0U, s_date_asks);
    request_done();
}

TEST_CASE("with no time client an https request waits for nothing", "[kdrv_net_sntp]")
{
    request_fresh();
    (void)kdrv_net_sntp_stop();
    get("https://example.invalid/");
    TEST_ASSERT_EQUAL_UINT32(T0_MS, s_request_ms);
    TEST_ASSERT_EQUAL_UINT(0U, s_date_asks);
    request_done();
}

/* A network that drops NTP: the web server's Date stands in, asked over plain
 * HTTP because TLS is what waits for it, and the wall clock is not touched. */
TEST_CASE("with no answer from the time server a web server's Date is used",
          "[kdrv_net_sntp]")
{
    request_fresh();
    s_date          = TIME_STUB_DATE;
    s_date_takes_ms = 200U;
    get("https://example.invalid/");

    TEST_ASSERT_EQUAL_UINT(1U, s_date_asks);
    TEST_ASSERT_EQUAL_UINT(1U, s_requests);
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_HTTP, kdrv_clocks_net_source());
    TEST_ASSERT_TRUE((time_t)TIME_STUB_DATE_S == kdrv_clocks_tls_time(NULL));
    TEST_ASSERT_EQUAL_UINT64(HAND_S, time_stub_wall_s());
    TEST_ASSERT_TRUE(s_request_ms <= (T0_MS + (BUDGET_MS / 2U)));

    sntp_stub_answer(NET_S);
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_SNTP, kdrv_clocks_net_source());
    request_done();
}

/* Nobody says the time: the request goes out all the same, to be judged with
 * the wall clock, and the next one does not wait again on this address. */
TEST_CASE("with no time at all a request goes out, and only the first one waits",
          "[kdrv_net_sntp]")
{
    uint32_t t;

    request_fresh();
    get("https://example.invalid/");
    TEST_ASSERT_EQUAL_UINT(1U, s_requests);
    TEST_ASSERT_EQUAL_UINT(1U, s_date_asks);
    TEST_ASSERT_EQUAL_INT(KDRV_CLOCKS_NET_NONE, kdrv_clocks_net_source());
    TEST_ASSERT_TRUE((time_t)HAND_S == kdrv_clocks_tls_time(NULL));

    t = khal_time_ms();
    get("https://example.invalid/");
    TEST_ASSERT_EQUAL_UINT32(t, s_request_ms);
    TEST_ASSERT_EQUAL_UINT(1U, s_date_asks);

    /* A new address is a new network: it is asked again. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_net_sntp_sync_now());
    t = khal_time_ms();
    get("https://example.invalid/");
    TEST_ASSERT_TRUE(s_request_ms > t);
    TEST_ASSERT_EQUAL_UINT(2U, s_date_asks);
    request_done();
}

/* A name server that answers nobody can hold the Date's request past every
 * timeout it was given: the call's budget still counts it. */
TEST_CASE("a budget spent on the time sends no request", "[kdrv_net_sntp]")
{
    request_fresh();
    s_date_takes_ms = BUDGET_MS;
    get("https://example.invalid/");
    TEST_ASSERT_EQUAL_UINT(1U, s_date_asks);
    TEST_ASSERT_EQUAL_UINT(0U, s_requests);
    request_done();
}

TEST_CASE("a download's open waits for the time as a request does", "[kdrv_net_sntp]")
{
    request_fresh();
    time_stub_at(T0_MS + ANSWER_MS, &server_answers);
    TEST_ASSERT_EQUAL_INT(KODE_ERROR,
                          kdrv_net_stream_open("https://example.invalid/a.kfw", 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_UINT(1U, s_requests);
    TEST_ASSERT_UINT32_WITHIN(50U, T0_MS + ANSWER_MS, s_request_ms);
    request_done();
}
