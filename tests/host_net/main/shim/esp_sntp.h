/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file esp_sntp.h
 * @brief What kdrv_net.c takes from ESP-IDF's esp_sntp.h, whose own headers
 *        are lwIP's. sntp_stub.c is behind it.
 */
#ifndef KODE_HOST_SHIM_ESP_SNTP_H_
#define KODE_HOST_SHIM_ESP_SNTP_H_

#include <stdbool.h>
#include <stdint.h>
#include <sys/time.h>

/** @brief The state of the time client's last answer, with ESP-IDF's values. */
typedef enum {
    SNTP_SYNC_STATUS_RESET,
    SNTP_SYNC_STATUS_COMPLETED,
    SNTP_SYNC_STATUS_IN_PROGRESS,
} sntp_sync_status_t;

/** @brief What a program is told an answer with. */
typedef void (*sntp_sync_time_cb_t)(struct timeval *tv);

void sntp_sync_time(struct timeval *tv);
void sntp_set_sync_status(sntp_sync_status_t sync_status);
const char *esp_sntp_getservername(uint8_t idx);
bool esp_sntp_enabled(void);

#endif /* KODE_HOST_SHIM_ESP_SNTP_H_ */
