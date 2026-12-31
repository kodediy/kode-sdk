/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file sntp_stub.h
 * @brief The time client's calls, as sntp_stub.c counts them, and the server
 *        and the program a case plays.
 */
#ifndef SNTP_STUB_H_
#define SNTP_STUB_H_

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/** @brief Forget every call made so far, and any client a program runs. */
void sntp_stub_reset(void);

/**
 * @brief How often the client was made.
 * @return esp_netif_sntp_init() calls since sntp_stub_reset().
 */
unsigned sntp_stub_inits(void);

/**
 * @brief How often the client was taken down.
 * @return esp_netif_sntp_deinit() calls since sntp_stub_reset().
 */
unsigned sntp_stub_deinits(void);

/**
 * @brief How often the client was asked again.
 * @return esp_netif_sntp_start() calls since sntp_stub_reset().
 */
unsigned sntp_stub_starts(void);

/**
 * @brief A program starts a client of its own, as Arduino's configTime() does.
 * @param server The server it names.
 * @param cb     Told of each answer; NULL leaves who is told as it is.
 */
void sntp_stub_program_client(const char *server, void (*cb)(struct timeval *tv));

/**
 * @brief The server answers, on lwIP's side of sntp_sync_time().
 * @param unix_s The time it says.
 */
void sntp_stub_answer(uint64_t unix_s);

/**
 * @brief Whether the last answer was marked complete.
 * @return true once sntp_set_sync_status() was told so.
 */
bool sntp_stub_completed(void);

/**
 * @brief The clock mbedTLS was given.
 * @return The function; NULL while there is none.
 */
time_t (*sntp_stub_tls_clock(void))(time_t *);

#endif /* SNTP_STUB_H_ */
