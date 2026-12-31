/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file sntp_stub.c
 * @brief The time client kdrv_net drives, counted: esp_netif's mock covers
 *        esp_netif.h alone, not esp_netif_sntp.h.
 */
#include <stddef.h>

#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "mbedtls/platform_time.h"

#include "sntp_stub.h"

/** @brief kdrv_net's, which the linker puts before ESP-IDF's on the board. */
void __wrap_sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback);
void __real_sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback);

/** @brief How many times each call was made since sntp_stub_reset(). */
static unsigned s_inits;
static unsigned s_deinits;
static unsigned s_starts;

static const char         *s_server;      /**< The server the client asks; NULL with no client. */
static esp_sntp_time_cb_t  s_netif_cb;    /**< What esp_netif was given to call. */
static bool                s_completed;   /**< The last answer was marked complete. */
static time_t            (*s_tls_clock)(time_t *);   /**< What mbedTLS was given. */

/** @brief esp_netif's own hook, which calls the one it was given. */
static void netif_synced(struct timeval *tv)
{
    if ( NULL != s_netif_cb )
    {
        s_netif_cb(tv);
    }
}

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    ++s_inits;
    s_server   = config->servers[0];
    s_netif_cb = config->sync_cb;
    __wrap_sntp_set_time_sync_notification_cb(&netif_synced);
    return ESP_OK;
}

void esp_netif_sntp_deinit(void)
{
    ++s_deinits;
    s_server   = NULL;
    s_netif_cb = NULL;
    __wrap_sntp_set_time_sync_notification_cb(NULL);
}

esp_err_t esp_netif_sntp_start(void)
{
    ++s_starts;
    return ESP_OK;
}

void __real_sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback)
{
    (void)callback;
}

void sntp_set_sync_status(sntp_sync_status_t sync_status)
{
    s_completed = (SNTP_SYNC_STATUS_COMPLETED == sync_status);
}

const char *esp_sntp_getservername(uint8_t idx)
{
    (void)idx;
    return s_server;
}

bool esp_sntp_enabled(void)
{
    return NULL != s_server;
}

int mbedtls_platform_set_time(mbedtls_time_t (*time_func)(mbedtls_time_t *time))
{
    s_tls_clock = time_func;
    return 0;
}

void sntp_stub_reset(void)
{
    s_inits     = 0U;
    s_deinits   = 0U;
    s_starts    = 0U;
    s_server    = NULL;
    s_netif_cb  = NULL;
    s_completed = false;
}

unsigned sntp_stub_inits(void)
{
    return s_inits;
}

unsigned sntp_stub_deinits(void)
{
    return s_deinits;
}

unsigned sntp_stub_starts(void)
{
    return s_starts;
}

void sntp_stub_program_client(const char *server, void (*cb)(struct timeval *tv))
{
    s_server = server;
    if ( NULL != cb )
    {
        __wrap_sntp_set_time_sync_notification_cb(cb);
    }
}

void sntp_stub_answer(uint64_t unix_s)
{
    struct timeval tv = { .tv_sec = (time_t)unix_s, .tv_usec = 0 };

    s_completed = false;
    sntp_sync_time(&tv);
}

bool sntp_stub_completed(void)
{
    return s_completed;
}

time_t (*sntp_stub_tls_clock(void))(time_t *)
{
    return s_tls_clock;
}
