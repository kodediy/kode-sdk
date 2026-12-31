/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file platform_time.h
 * @brief The clock mbedTLS is given, as its own platform_time.h declares it.
 *
 * This binary has no mbedTLS: sntp_stub.c keeps the function handed over. The
 * main suite verifies a certificate through it (test_net_time.c).
 */
#ifndef KODE_HOST_SHIM_MBEDTLS_PLATFORM_TIME_H_
#define KODE_HOST_SHIM_MBEDTLS_PLATFORM_TIME_H_

#include <time.h>

typedef time_t mbedtls_time_t;

int mbedtls_platform_set_time(mbedtls_time_t (*time_func)(mbedtls_time_t *time));

#endif /* KODE_HOST_SHIM_MBEDTLS_PLATFORM_TIME_H_ */
