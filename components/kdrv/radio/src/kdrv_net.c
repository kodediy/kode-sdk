/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kdrv_net.c
 * @brief lwIP, ICMP, HTTP(S) and MQTT - the only file that speaks any of them.
 */
#include "kdrv_net.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "sdkconfig.h"
#include "khal_identity.h"
#include "khal_system.h"
#include "khal_time.h"
#include "kdrv_clocks.h"
#include "kode_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* Nothing here touches internal flash (NVS, a partition, FAT): AO_Net runs it on PSRAM stacks. */
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/x509.h"

#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "ping/ping_sock.h"

#if CONFIG_KODEOS_MQTT
#include "mqtt_client.h"
#include "mqtt5_client.h"

/* The channel's session is MQTT 5 (a persistent session with an expiry), and
 * esp-mqtt compiles that code only with this option: a project that does not
 * read the board's sdkconfig first would link without it and find out on a
 * bench. It finds out here instead. */
#if !defined(CONFIG_MQTT_PROTOCOL_5)
#error "the Kode channel speaks MQTT 5: read sdk/components/kbsp/sdkconfig.board before your own sdkconfig defaults (CONFIG_MQTT_PROTOCOL_5=y)"
#endif
#endif

#if !defined(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
#error "KODEOS_NET verifies https:// against the Mozilla bundle: enable CONFIG_MBEDTLS_CERTIFICATE_BUNDLE (kodeOS pins it in sdkconfig.defaults)"
#endif

/* mbedTLS reads a certificate's dates only with this option, which ESP-IDF
 * leaves off: without it an expired certificate is accepted. A generated
 * sdkconfig keeps the value it was made with over any new default, so a
 * project made before the board file said so would build without the check.
 * It finds out here instead. */
#if !defined(CONFIG_MBEDTLS_HAVE_TIME_DATE)
#error "KODEOS_NET checks a certificate's dates: read sdk/components/kbsp/sdkconfig.board before your own sdkconfig defaults (CONFIG_MBEDTLS_HAVE_TIME_DATE=y), and delete a generated sdkconfig that says it is not set"
#endif

/* And it reads them with the clock it is given only with this one: without it
 * the dates are judged with the wall clock, which a person may have set to any
 * hour. */
#if !defined(CONFIG_MBEDTLS_PLATFORM_TIME_ALT)
#error "KODEOS_NET judges a certificate's dates with the network's time: read sdk/components/kbsp/sdkconfig.board before your own sdkconfig defaults (CONFIG_MBEDTLS_PLATFORM_TIME_ALT=y), and delete a generated sdkconfig that says it is not set"
#endif

/* mbedTLS allocates in PSRAM. Its default is the internal pool, and an MQTT
 * session that stays up holds about 30 KB of it while a renewal opens two more
 * handshakes: a project that does not read the board's sdkconfig first finds
 * out on a bench, at the pool's floor. It finds out here instead. */
#if defined(CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC)
#error "this project keeps mbedTLS's buffers in internal RAM: read sdk/components/kbsp/sdkconfig.board before your own sdkconfig defaults (CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y)"
#endif

#define TAG "kdrv.net"

/** One echo per second, the interval every ping tool on earth uses - and the
 *  reason `net_ping` outlasts the console's 5 s deadline at four echoes. */
#define NET_PING_INTERVAL_MS   1000U
/** How long one echo waits for its reply before being called a loss. */
#define NET_PING_TIMEOUT_MS    1000U
/** Whole-session ceiling, so a session that never ends cannot hold the worker
 *  forever: every echo's interval and timeout, plus generous slack. The slack
 *  is deliberately large because expiring here is not a clean outcome - the
 *  ping task cannot be joined, so the session's context has to be abandoned
 *  (see kdrv_net_ping). A busy LAN can stretch a receive well past its own
 *  socket timeout: esp_ping_receive keeps reading while foreign ICMP traffic
 *  keeps arriving. */
#define NET_PING_SESSION_MS(count_) \
    (((uint32_t)(count_) * (NET_PING_INTERVAL_MS + NET_PING_TIMEOUT_MS)) + 5000U)

/** What one read() off the body pulls. Also the discard buffer for the part
 *  past the caller's cap: the bytes are counted, not kept. */
#define NET_HTTP_READ_CHUNK    256U

/** @brief The status of a body sent whole. */
#define NET_HTTP_OK            200U

/** @brief The status of the part of a body a Range asked for. */
#define NET_HTTP_PARTIAL       206U

/** @brief The status of a Range that starts past the resource's end. */
#define NET_HTTP_RANGE_PAST    416U

/** @brief Room for a Range header's value: "bytes=", two numbers of 64 bits, the dash and the NUL. */
#define NET_RANGE_TEXT_MAX     48U

/** @brief The base the numbers of a Content-Range are written in. */
#define NET_DECIMAL            10U
/* Generous, because the far end is a server and the near end is a board that
 * would rather wait than restart a 1.5 MB download. */
#define KDRV_NET_STREAM_TIMEOUT_MS  15000U

/* KDRV_NET_STREAM_OPEN_MAX_MS and KDRV_NET_STREAM_READ_MAX_MS, the most one
 * open or one read may spend in total, are in kdrv_net.h: AO_Net's guards on
 * the jobs that run them are built on them. Each I/O gets the smaller of
 * KDRV_NET_STREAM_TIMEOUT_MS and the time left, so the cap is a real budget. */

/** How long the worker's GET may take, headers and body together. Long
 *  enough for a TLS handshake over a tired access point, short enough that a
 *  server which accepted the connection and then went quiet still answers the
 *  console this side of anyone's patience. */
#define NET_HTTP_TIMEOUT_MS  15000U

/** The most the first secure connection on an address waits for the network's
 *  time, never past half of its call's own budget: the time server has the
 *  first half of it, a web server's Date the rest. A time server answers in a
 *  few hundred milliseconds. */
#define NET_TIME_WAIT_MS     5000U
/** How often that wait looks for the answer. */
#define NET_TIME_POLL_MS     20U
/** The budget an MQTT start's wait is a half of. The wait is inside
 *  AO_Net's deadline for the broker (KODE_MQTT_CONNECT_MS). */
#define NET_TIME_MQTT_MS     10000U
/** The web server asked for its Date when no time server answers. Plain HTTP,
 *  because the time is what TLS waits for: it is trusted as much as SNTP,
 *  which nothing signs either. The answer is a redirect, not followed. */
#define NET_DATE_URL         "http://app.kode.diy/"

/** The scheme a PUT's or a feed's URL must start with: its bearer travels in
 *  the clear on anything else. */
#define NET_PUT_SCHEME        "https://"
/** What a log line names when the URL's host cannot be cut out of it. */
#define NET_HOST_UNKNOWN      "?"
/** Room for the clock as kdrv_clocks_wall_iso() writes it, terminator included. */
#define NET_CLOCK_TEXT_MAX    21U
/** The header value's scheme word, space included. */
#define NET_AUTH_SCHEME       "Bearer "
/** ESP-IDF's HTTP client's log tag. At DEBUG it writes a request's headers
 *  whole - the request line with the token in its path, and the bearer - so a
 *  PUT holds it at INFO for as long as its exchange runs, a feed from its open
 *  to its close, and a request with headers of the caller's own while it goes
 *  out (net_quiet_take()). */
#define NET_HTTP_LOG_TAG      "HTTP_CLIENT"
/** The header a ranged request names its bytes in. */
#define NET_RANGE_HEADER      "Range"
/** What a header's name may not hold: a colon ends the name, a CR or a LF the line. */
#define NET_HEADER_NAME_STOP  ":\r\n"
/** What a header's value may not hold: a CR or a LF would end the line there. */
#define NET_HEADER_VALUE_STOP "\r\n"
/** The client's request buffer for a request with a bearer of this driver's,
 *  or with headers of the caller's own: it writes each header whole into it, and with
 *  CONFIG_ESP_HTTP_CLIENT_STRICT_HEADER_BUFFER fails a request whose header
 *  does not fit. Taken from the heap for the request alone. */
#define NET_HEADER_TX_BYTES   4096U
/** What the client adds to a header's name and value in its buffer: ": ",
 *  the CRLF, and the 3 bytes it keeps free. */
#define NET_HEADER_OVERHEAD   7U

_Static_assert((KDRV_NET_HEADER_MAX + NET_HEADER_OVERHEAD) <= NET_HEADER_TX_BYTES,
               "the longest header kdrv_net_headers_ok() lets through fits the client's buffer");
_Static_assert((KDRV_NET_AUTH_MAX + sizeof("Authorization") + NET_HEADER_OVERHEAD)
               <= NET_HEADER_TX_BYTES,
               "the longest bearer a PUT or a feed takes fits the client's buffer");

/** What tells ESP-IDF's client that a body goes out in chunks. */
#define NET_BODY_CHUNKED       (-1)
/** The last chunk of a chunked body, and its end. */
#define NET_CHUNKS_END         "0\r\n\r\n"
/** The most of a part one write is handed. The client's write loops until all
 *  of it is taken, each turn with the whole timeout, so a small one is what
 *  lets the next be given only what is left. A TLS record of this much is under
 *  the room lwIP's poll says a socket has (TCP_SNDLOWAT, half its buffer), so
 *  the send after the poll has nothing to wait for. */
#define NET_FEED_PIECE         2048U
/** The most a TLS record adds to what it carries: its header of 5, an IV of 16,
 *  a MAC of 48 and 16 of padding. */
#define NET_TLS_RECORD_EXTRA   85U
/** How long an answer's headers are waited for once there is a byte to read,
 *  which need not be an answer: with TLS 1.3 a session ticket is one. */
#define NET_FEED_LOOK_MS       200U
/** How long the end of a healthy request may wait for the socket. */
#define NET_FEED_END_MS        1000U
/** The shortest wait a call is given. A socket reads a timeout of 0 as none. */
#define NET_FEED_WAIT_MIN_MS   1U
/** A second in milliseconds, and a millisecond in microseconds. */
#define NET_MS_PER_S           1000U
#define NET_US_PER_MS          1000U
/** A second in microseconds. */
#define NET_US_PER_S           1000000ULL

/** What a part has to write in: a look may run to its end after it. */
#define NET_FEED_WRITE_MS      (KDRV_NET_FEED_TIMEOUT_MS - NET_FEED_LOOK_MS)

#if defined(TCP_SNDLOWAT)
/* The host's sockets.h is not lwIP's and has no such name. */
_Static_assert((NET_FEED_PIECE + NET_TLS_RECORD_EXTRA) <= (uint32_t)TCP_SNDLOWAT,
               "a piece of a part fits what the poll before it waits for");
#endif

/** The first 1xx, which comes before an answer. */
#define NET_STATUS_INTERIM_MIN 100
/** The first status past the 1xx. */
#define NET_STATUS_FINAL_MIN   200

/** The last job's results. Written by the job, read by AO_Net between the
 *  done event and the next job - a window the AO controls. */
typedef struct {
    uint8_t                 ping_n;
    kdrv_net_ping_reply_t   ping_rows[KDRV_NET_PING_MAX];
    kdrv_net_ping_stats_t   ping_stats;
    kdrv_net_http_result_t  http;
    uint8_t                 body[KDRV_NET_BODY_MAX];
    uint16_t                udp_sent;
} NetResults;

/** The results, in PSRAM: 1.6 KB that a board with no network job never
 *  needs. Taken by the first job that writes them, never freed; a reader
 *  that finds none reads "nothing was kept". */
static NetResults *s_net;

/**
 * @brief The results block, taken on first use.
 * @return The block, zeroed; NULL when PSRAM cannot give it.
 */
static NetResults *net_results(void)
{
    if ( NULL == s_net )
    {
        s_net = (NetResults *)khal_alloc_psram(1U, sizeof(*s_net));
    }
    return s_net;
}

/* ---- Names and addresses ------------------------------------------------ */

kode_status_t kdrv_net_lookup(const char *host, uint32_t *ip4)
{
    if ( (NULL == host) || ('\0' == host[0]) || (NULL == ip4) )
    {
        return KODE_ERROR;
    }

    struct addrinfo hints;
    (void)memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;      /* IPv4 only: see the spec's scope. */
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if ( (getaddrinfo(host, NULL, &hints, &res) != 0) || (NULL == res) )
    {
        KLOG_W(TAG, "'%s' does not resolve", host);
        return KODE_ERROR;
    }

    struct sockaddr_in const * const in = (struct sockaddr_in *)res->ai_addr;
    *ip4 = in->sin_addr.s_addr;
    freeaddrinfo(res);
    return KODE_OK;
}

kode_status_t kdrv_net_info(kdrv_net_info_t *out)
{
    if ( NULL == out )
    {
        return KODE_ERROR;
    }
    (void)memset(out, 0, sizeof(*out));

    /* By key rather than by a handle someone hands us: the station netif is
     * kdrv_wifi's to create (lazily, on the first join), and asking the
     * registry means this file does not have to be told when that happened. */
    esp_netif_t * const sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if ( NULL == sta )
    {
        return KODE_DENIED;   /* no station yet: "not connected" is an answer */
    }

    esp_netif_ip_info_t ip;
    if ( esp_netif_get_ip_info(sta, &ip) != ESP_OK )
    {
        return KODE_ERROR;
    }
    out->ip4   = ip.ip.addr;
    out->gw4   = ip.gw.addr;
    out->mask4 = ip.netmask.addr;

    esp_netif_dns_info_t dns;
    if ( esp_netif_get_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK )
    {
        out->dns4 = dns.ip.u_addr.ip4.addr;
    }
    return KODE_OK;
}

/* ---- Ping ---------------------------------------------------------------
 * esp_ping runs its own task and calls back into ours, which makes the
 * lifetime of the context the whole problem here.
 *
 * esp_ping_stop() and esp_ping_delete_session() only clear flags - neither
 * joins the ping task (IDF's ping_sock.c). So a session that outlives our
 * wait still calls on_ping_timeout() and on_ping_end() afterwards, with the
 * cb_args we gave it. If that context were a local of the waiting function -
 * the obvious way to write this, and the way it was written first - those
 * late callbacks would write through a pointer into a stack frame that no
 * longer exists, and give a semaphore that had been deleted.
 *
 * So the context is heap-allocated and, when we give up on a session, it is
 * deliberately *abandoned* rather than freed: rows is cleared so nothing is
 * written through it, and the block plus its semaphore are left to the
 * session that still owns them. That leaks about fifty bytes on a path that
 * should never run, which is the right trade against a use-after-free that
 * would corrupt whichever task's memory happened to be there.
 *
 * Everything the callbacks touch lives in this struct, including the stats,
 * so the caller's own buffer is only ever written on the path where the
 * caller is still there to own it. Two sessions at once each get their own
 * block, so this stays reentrant.
 */

typedef struct {
    kdrv_net_ping_reply_t *rows;    /**< NULL once abandoned.               */
    uint8_t                cap;
    uint8_t                n;       /**< Rows the callbacks have written.   */
    uint32_t               sum_ms;
    kdrv_net_ping_stats_t  stats;   /**< By value: outlives the caller.     */
    SemaphoreHandle_t      done;
} ping_ctx_t;

/** @brief Record one row, if there is room for it. */
static void ping_row(ping_ctx_t *c, uint16_t seq, uint16_t ms, uint8_t ttl,
                     bool ok)
{
    if ( (NULL != c->rows) && (c->n < c->cap) )
    {
        c->rows[c->n].seq     = seq;
        c->rows[c->n].time_ms = ms;
        c->rows[c->n].ttl     = ttl;
        c->rows[c->n].ok      = ok;
    }
    if ( 0xFFU > c->n )
    {
        ++c->n;
    }
}

/** Runs on esp_ping's task: a reply came back. */
static void ping_on_success(esp_ping_handle_t hdl, void *args)
{
    ping_ctx_t * const c = (ping_ctx_t *)args;
    uint16_t seq = 0U;
    uint32_t ms  = 0U;
    uint8_t  ttl = 0U;

    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_SEQNO, &seq, sizeof(seq));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &ms, sizeof(ms));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_TTL, &ttl, sizeof(ttl));

    c->sum_ms += ms;
    if ( (0U == c->stats.min_ms) || ((uint16_t)ms < c->stats.min_ms) )
    {
        c->stats.min_ms = (uint16_t)ms;
    }
    if ( (uint16_t)ms > c->stats.max_ms )
    {
        c->stats.max_ms = (uint16_t)ms;
    }
    ping_row(c, seq, (uint16_t)ms, ttl, true);
}

/** Runs on esp_ping's task: one echo went unanswered. */
static void ping_on_timeout(esp_ping_handle_t hdl, void *args)
{
    ping_ctx_t * const c = (ping_ctx_t *)args;
    uint16_t seq = 0U;

    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_SEQNO, &seq, sizeof(seq));
    /* Recorded rather than skipped: a session of four with one row missing
     * makes the reader count, and counting is how a loss goes unnoticed. */
    ping_row(c, seq, 0U, 0U, false);
}

/** Runs on esp_ping's task: the session is over. Release the caller. */
static void ping_on_end(esp_ping_handle_t hdl, void *args)
{
    ping_ctx_t * const c = (ping_ctx_t *)args;
    uint32_t tx = 0U;
    uint32_t rx = 0U;

    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_REQUEST, &tx, sizeof(tx));
    (void)esp_ping_get_profile(hdl, ESP_PING_PROF_REPLY, &rx, sizeof(rx));
    c->stats.tx = (uint16_t)tx;
    c->stats.rx = (uint16_t)rx;
    c->stats.avg_ms = (0U < rx) ? (uint16_t)(c->sum_ms / rx) : 0U;
    (void)xSemaphoreGive(c->done);
}

kode_status_t kdrv_net_ping(const char *host, uint8_t count,
                            kdrv_net_ping_reply_t *rows, uint8_t cap,
                            uint8_t *rows_written,
                            kdrv_net_ping_stats_t *stats)
{
    if ( (NULL == stats) || (0U == count) )
    {
        return KODE_ERROR;
    }
    (void)memset(stats, 0, sizeof(*stats));
    if ( NULL != rows_written )
    {
        *rows_written = 0U;
    }

    uint32_t ip4 = 0U;
    if ( kdrv_net_lookup(host, &ip4) != KODE_OK )
    {
        return KODE_ERROR;
    }

    ping_ctx_t * const ctx = calloc(1U, sizeof(ping_ctx_t));
    if ( NULL == ctx )
    {
        return KODE_NO_RESOURCES;
    }
    ctx->rows      = rows;
    ctx->cap       = cap;
    ctx->stats.ip4 = ip4;
    ctx->done      = xSemaphoreCreateBinary();
    if ( NULL == ctx->done )
    {
        free(ctx);
        return KODE_NO_RESOURCES;
    }

    ip_addr_t target;
    (void)memset(&target, 0, sizeof(target));
    target.type = IPADDR_TYPE_V4;
    target.u_addr.ip4.addr = ip4;

    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.target_addr = target;
    cfg.count       = count;
    cfg.interval_ms = NET_PING_INTERVAL_MS;
    cfg.timeout_ms  = NET_PING_TIMEOUT_MS;

    esp_ping_callbacks_t cbs = {
        .cb_args         = ctx,
        .on_ping_success = &ping_on_success,
        .on_ping_timeout = &ping_on_timeout,
        .on_ping_end     = &ping_on_end,
    };

    esp_ping_handle_t hdl = NULL;
    kode_status_t     rc  = KODE_OK;
    bool              abandoned = false;

    if ( esp_ping_new_session(&cfg, &cbs, &hdl) != ESP_OK )
    {
        rc = KODE_ERROR;
    }
    else if ( esp_ping_start(hdl) != ESP_OK )
    {
        rc = KODE_ERROR;
    }
    else if ( xSemaphoreTake(ctx->done,
                            pdMS_TO_TICKS(NET_PING_SESSION_MS(count)))
             != pdTRUE )
    {
        /* The session outlived its own arithmetic, which means the ping task
         * is still in a receive we cannot interrupt. Stopping and deleting
         * only ask it to wind down; they do not wait for it. So the context
         * goes with it: rows first, so nothing is written through a pointer
         * the caller is about to take back. */
        ctx->rows = NULL;
        abandoned = true;
        (void)esp_ping_stop(hdl);
        rc = KODE_TIMEOUT;
        KLOG_E(TAG, "a ping session to %s outstayed its welcome; abandoning "
                    "its context rather than freeing memory it still uses",
               host);
    }
    else
    {
        /* on_ping_end filled the summary, and it did so before giving the
         * semaphore - so this read cannot race it. */
        *stats = ctx->stats;
        if ( NULL != rows_written )
        {
            *rows_written = (ctx->n > cap) ? cap : ctx->n;
        }
    }

    if ( NULL != hdl )
    {
        (void)esp_ping_delete_session(hdl);
    }
    if ( !abandoned )
    {
        vSemaphoreDelete(ctx->done);
        free(ctx);
    }
    return rc;
}

/** @brief A ranged GET: the first byte it asks for, and what the server says of the whole. */
typedef struct {
    uint64_t first;  /**< The offset of the first byte asked for.                       */
    int64_t  total;  /**< Out: the resource's length, from Content-Range; -1 for none. */
} net_range_t;

/**
 * @brief The length of the whole resource, from a Content-Range value.
 *
 * "bytes 1000-1299/5000" says 5000, and so does the form a 416 carries, with
 * a star for the range it could not serve. A total written as a star, or as
 * anything that is not a number, is no answer.
 *
 * @param value The header's value.
 * @return The length, or -1 when the value does not say one.
 */
static int64_t content_range_total(const char *value)
{
    const char *p     = strchr(value, '/');
    uint64_t    total = 0U;
    bool        ok    = false;

    if ( NULL != p )
    {
        p  = &p[1];
        ok = ('0' <= *p) && ('9' >= *p);
        while ( ok && ('0' <= *p) && ('9' >= *p) )
        {
            uint64_t const digit = (uint64_t)(*p) - (uint64_t)'0';

            if ( total > (((uint64_t)INT64_MAX - digit) / NET_DECIMAL) )
            {
                ok = false;   /* longer than a length can be */
            }
            else
            {
                total = (total * NET_DECIMAL) + digit;
                p     = &p[1];
            }
        }
        if ( ok && ('\0' != *p) && (' ' != *p) && ('\r' != *p) )
        {
            ok = false;
        }
    }
    if ( !ok )
    {
        return -1;
    }
    return (int64_t)total;
}

/**
 * @brief The client's event hook of a ranged GET: keep the Content-Range's total.
 *
 * Runs on the requesting task, inside the call that reads the headers.
 *
 * @param evt The client's event; its user data is the request's net_range_t.
 * @return ESP_OK, always: a header this does not read is not an error.
 */
static esp_err_t range_on_event(esp_http_client_event_t *evt)
{
    if ( (NULL != evt) && (HTTP_EVENT_ON_HEADER == evt->event_id)
        && (NULL != evt->user_data) && (NULL != evt->header_key)
        && (NULL != evt->header_value)
        && (strcasecmp(evt->header_key, "Content-Range") == 0) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the client hands back the context it was configured with */
        net_range_t * const r = (net_range_t *)evt->user_data;

        r->total = content_range_total(evt->header_value);
    }
    return ESP_OK;
}

/* ---- A URL as a medium --------------------------------------------------- */

static esp_http_client_handle_t s_stream_h;

/**
 * @brief The timeout the next I/O of a capped call may have.
 *
 * The smaller of the normal per-I/O timeout and what is left of the call's
 * total budget, so the budget is a real one: no single wait can carry the
 * call past it. The stream's open and an HTTP exchange are both such calls.
 *
 * @param t0     khal_time_ms() when the call began.
 * @param cap_ms The call's total budget.
 * @return Milliseconds for the next I/O; 0 when the budget is spent.
 */
static uint32_t net_time_left(uint32_t t0, uint32_t cap_ms)
{
    uint32_t const waited = khal_time_ms() - t0;
    uint32_t       left   = 0U;

    if ( waited < cap_ms )
    {
        left = cap_ms - waited;
        if ( KDRV_NET_STREAM_TIMEOUT_MS < left )
        {
            left = KDRV_NET_STREAM_TIMEOUT_MS;
        }
    }
    return left;
}

/**
 * @brief Say that a server's certificate was refused, and what the clock read.
 *
 * mbedTLS judges a certificate's dates with the network's time, or with the
 * wall clock while there is none (kdrv_clocks_tls_time()), and a wrong clock
 * refuses a good certificate as surely as a bad certificate is refused. The
 * line names the one used; "could not open" alone reads as a dead server.
 *
 * The line cannot say why. esp-tls keeps the verify flags only while mbedTLS
 * still holds the peer's certificate, and after a refused first handshake it
 * holds none: the flags always read 0 there. The error code is kept.
 *
 * @param stack_err The TLS stack's last error, as esp-tls keeps it (mbedTLS's
 *                  code negated); anything but a refused certificate says
 *                  nothing.
 * @param url       The address asked; the line names its host alone.
 */
static void net_cert_refused_say(int stack_err, const char *url)
{
    if ( (-MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) == stack_err )
    {
        char        host[KDRV_NET_HOST_MAX];
        char        clock[NET_CLOCK_TEXT_MAX];
        const char *which  = "the clock ";
        const char *reads  = "reads ";
        const char *source = "";

        if ( kdrv_net_url_host(url, host, sizeof(host)) != KODE_OK )
        {
            (void)snprintf(host, sizeof(host), "%s", NET_HOST_UNKNOWN);
        }
        if ( KDRV_CLOCKS_NET_NONE != kdrv_clocks_net_source() )
        {
            which = "the network's time ";
            reads = "is ";
            (void)kdrv_clocks_iso((uint64_t)kdrv_clocks_tls_time(NULL), clock, sizeof(clock));
        }
        else if ( kdrv_clocks_wall_iso(clock, sizeof(clock)) != KODE_OK )
        {
            reads = "is not set";
            clock[0] = '\0';
        }
        else if ( kdrv_clocks_wall_approx() )
        {
            source = ", put back after a power cut";
        }
        else
        {
            /* Set by the network or by a person. */
        }
        KLOG_W(TAG, "%s: its certificate was refused; %s%s%s%s", host,
               which, reads, clock, source);
    }
}

/**
 * @brief After a request that could not be sent: say whether the server's
 *        certificate was refused (net_cert_refused_say()).
 *
 * @param h   The client the request failed on, before its cleanup.
 * @param url The address asked.
 */
static void net_http_cert_say(esp_http_client_handle_t h, const char *url)
{
    int tls_code  = 0;
    int tls_flags = 0;

    /* What it returns is the last error itself, not whether it could be read:
     * after a refused handshake it is never ESP_OK. The code stays 0 when
     * nothing was kept. */
    (void)esp_http_client_get_and_clear_last_tls_error(h, &tls_code, &tls_flags);
    net_cert_refused_say(tls_code, url);
}

/* ---- The time a certificate is judged with -------------------------------- */

/** @brief Whether the time client runs (kdrv_net_sntp_start()). */
static atomic_bool s_sntp_up;

/** @brief Counts the addresses the time client was told of. */
static atomic_uint s_time_round;

/** @brief The @c s_time_round whose wait ended with no time server's answer. */
static atomic_uint s_time_waited;

/**
 * @brief The client's event hook of the request for a Date: keep the time.
 *
 * Runs on the requesting task, inside the call that reads the headers.
 *
 * @param evt The client's event; its user data is the uint64_t to write.
 * @return ESP_OK, always: a header this does not read is not an error.
 */
static esp_err_t date_on_event(esp_http_client_event_t *evt)
{
    if ( (NULL != evt) && (HTTP_EVENT_ON_HEADER == evt->event_id)
        && (NULL != evt->user_data) && (NULL != evt->header_key)
        && (NULL != evt->header_value)
        && (strcasecmp(evt->header_key, "Date") == 0) )
    {
        /* cppcheck-suppress misra-c2012-11.5 ; the client hands back the context it was configured with */
        (void)kdrv_clocks_http_date(evt->header_value, (uint64_t *)evt->user_data);
    }
    return ESP_OK;
}

/**
 * @brief Take the network's time from a web server's Date header. Blocks.
 *
 * For a network that lets no time server through. The wall clock is not
 * written. The name's lookup is the one wait the budget does not bound.
 *
 * @param most_ms What the connection and the headers may take together.
 */
static void net_date_ask(uint32_t most_ms)
{
    uint32_t const           t0     = khal_time_ms();
    uint64_t                 unix_s = 0U;
    char                     iso[NET_CLOCK_TEXT_MAX];
    esp_http_client_config_t cfg;

    (void)memset(&cfg, 0, sizeof(cfg));
    cfg.url                   = NET_DATE_URL;
    cfg.method                = HTTP_METHOD_HEAD;
    cfg.timeout_ms            = (int)most_ms;
    cfg.disable_auto_redirect = true;
    cfg.event_handler         = &date_on_event;
    cfg.user_data             = &unix_s;

    esp_http_client_handle_t const h = esp_http_client_init(&cfg);
    if ( NULL != h )
    {
        if ( esp_http_client_open(h, 0) == ESP_OK )
        {
            uint32_t const waited = khal_time_ms() - t0;

            if ( waited < most_ms )
            {
                (void)esp_http_client_set_timeout_ms(h, (int)(most_ms - waited));
                (void)esp_http_client_fetch_headers(h);
            }
            (void)esp_http_client_close(h);
        }
        (void)esp_http_client_cleanup(h);
    }
    if ( kdrv_clocks_net_note(KDRV_CLOCKS_NET_HTTP, unix_s)
        && (kdrv_clocks_iso(unix_s, iso, sizeof(iso)) == KODE_OK) )
    {
        KLOG_N(TAG, "no time server answered; a web server says %s", iso);
    }
}

/**
 * @brief Whether a URL opens a TLS connection.
 * @param url The URL.
 * @return true for https:// and mqtts://.
 */
static bool net_url_tls(const char *url)
{
    return (strncasecmp(url, "https://", strlen("https://")) == 0)
           || (strncasecmp(url, "mqtts://", strlen("mqtts://")) == 0);
}

/**
 * @brief Before a TLS connection, wait for the network's time. Blocks.
 *
 * A board just started, or just joined, reaches its first request before the
 * time server's answer, and with a wall clock that is wrong or not set every
 * certificate would be refused. It waits only while no time server has
 * answered since the start, and once an address: when that wait ends with
 * none, a web server's Date is asked, and later connections do not wait.
 * With no time at all the connection goes on and the wall clock judges it.
 *
 * @param url    The connection's URL; one without TLS does not wait.
 * @param cap_ms The budget of the call it belongs to; the wait takes half of
 *               it at the most, and NET_TIME_WAIT_MS.
 * @return How long it took, in ms.
 */
static uint32_t net_time_await(const char *url, uint32_t cap_ms)
{
    uint32_t const t0    = khal_time_ms();
    unsigned const round = atomic_load(&s_time_round);

    if ( net_url_tls(url) && atomic_load(&s_sntp_up)
        && (KDRV_CLOCKS_NET_SNTP != kdrv_clocks_net_source())
        && (round != atomic_load(&s_time_waited)) )
    {
        uint32_t each = cap_ms / 4U;

        if ( (NET_TIME_WAIT_MS / 2U) < each )
        {
            each = NET_TIME_WAIT_MS / 2U;
        }
        while ( (KDRV_CLOCKS_NET_SNTP != kdrv_clocks_net_source())
               && ((khal_time_ms() - t0) < each) )
        {
            khal_delay_ms(NET_TIME_POLL_MS);
        }
        if ( (KDRV_CLOCKS_NET_SNTP != kdrv_clocks_net_source()) && (0U < each) )
        {
            net_date_ask(each);
            atomic_store(&s_time_waited, round);
            if ( KDRV_CLOCKS_NET_NONE == kdrv_clocks_net_source() )
            {
                KLOG_W(TAG, "the network gave no time; the wall clock judges certificates");
            }
        }
    }
    return khal_time_ms() - t0;
}

/** @brief The open stream's Content-Range, kept by its event hook: one stream at a time. */
static net_range_t s_stream_range;

kode_status_t kdrv_net_stream_open(const char *url, uint32_t offset,
                                   uint32_t *total, uint16_t *status)
{
    if ( (NULL == url) || ('\0' == url[0]) )
    {
        return KODE_ERROR;
    }
    if ( NULL != s_stream_h )
    {
        KLOG_E(TAG, "a transfer is already open");
        return KODE_DENIED;
    }
    /* What a log line shows of the URL: everything before the query or the
     * fragment, where a token usually rides. */
    int const shown = (int)strcspn(url, "?#");

    /* The open as a whole spends at most KDRV_NET_STREAM_OPEN_MAX_MS: the
     * connection and the headers each get the time that is left, the way the
     * read gives each of its rounds. A server that accepts the connection and
     * then says nothing used to hold a full per-I/O timeout for each step. */
    uint32_t const t0 = khal_time_ms();

    if ( KDRV_NET_STREAM_OPEN_MAX_MS <= net_time_await(url, KDRV_NET_STREAM_OPEN_MAX_MS) )
    {
        KLOG_W(TAG, "GET %.*s: the wait for the time took the open's budget", shown, url);
        return KODE_TIMEOUT;
    }

    esp_http_client_config_t cfg;
    (void)memset(&cfg, 0, sizeof(cfg));
    cfg.url                   = url;
    cfg.method                = HTTP_METHOD_GET;
    cfg.timeout_ms            = (int)net_time_left(t0,
                                    KDRV_NET_STREAM_OPEN_MAX_MS);
    /* The same bundle http_get attaches, so https:// behaves identically to
     * the run net.md recorded rather than merely similarly. */
    cfg.crt_bundle_attach     = esp_crt_bundle_attach;
    /* A 416 says the resource's length in its Content-Range, which the
     * client hands out only through its event hook. */
    s_stream_range.first      = offset;
    s_stream_range.total      = -1;
    cfg.event_handler         = &range_on_event;
    cfg.user_data             = &s_stream_range;

    esp_http_client_handle_t const h = esp_http_client_init(&cfg);
    if ( NULL == h )
    {
        return KODE_ERROR;
    }
    /* What the body must start with to be read as asked: the whole of it, or
     * the rest from the offset on. */
    uint16_t want = NET_HTTP_OK;
    if ( 0U < offset )
    {
        char range[NET_RANGE_TEXT_MAX];

        (void)snprintf(range, sizeof(range), "bytes=%lu-", (unsigned long)offset);
        (void)esp_http_client_set_header(h, NET_RANGE_HEADER, range);
        want = NET_HTTP_PARTIAL;
    }
    if ( esp_http_client_open(h, 0) != ESP_OK )
    {
        KLOG_W(TAG, "GET %.*s: could not open", shown, url);
        net_http_cert_say(h, url);
        esp_http_client_cleanup(h);
        return KODE_ERROR;
    }

    uint32_t const left = net_time_left(t0, KDRV_NET_STREAM_OPEN_MAX_MS);
    if ( 0U == left )
    {
        KLOG_W(TAG, "GET %.*s: the open outlasted its %lu ms", shown, url,
               (unsigned long)KDRV_NET_STREAM_OPEN_MAX_MS);
        esp_http_client_close(h);
        esp_http_client_cleanup(h);
        return KODE_TIMEOUT;
    }
    (void)esp_http_client_set_timeout_ms(h, (int)left);

    int64_t  const cl = esp_http_client_fetch_headers(h);
    uint16_t const st = (uint16_t)esp_http_client_get_status_code(h);
    if ( NULL != status )
    {
        *status = st;
    }
    if ( want != st )
    {
        /* A 200 to a request for the rest is a server that ignores the range:
         * its body starts at the first byte, which is not what was asked. */
        KLOG_E(TAG, "GET %.*s from %lu: HTTP %u", shown, url,
               (unsigned long)offset, (unsigned)st);
        if ( (NET_HTTP_RANGE_PAST == st) && (NULL != total) && (0 <= s_stream_range.total)
            && ((int64_t)UINT32_MAX >= s_stream_range.total) )
        {
            /* Nothing past the offset: the resource's whole length, for the
             * opener to hold against what it has. */
            *total = (uint32_t)s_stream_range.total;
        }
        esp_http_client_close(h);
        esp_http_client_cleanup(h);
        return KODE_ERROR;
    }
    if ( NULL != total )
    {
        /* 0 also for a length past what 32 bits hold, which no FAT32 file
         * reaches: no length is better than one that wrapped. */
        *total = 0U;
        if ( (0 < cl) && ((int64_t)UINT32_MAX >= cl) )
        {
            *total = (uint32_t)cl;
        }
    }
    /* The body is read with the normal timeout (each read sets its own). */
    (void)esp_http_client_set_timeout_ms(h, (int)KDRV_NET_STREAM_TIMEOUT_MS);
    s_stream_h = h;
    KLOG_N(TAG, "GET %.*s: %ld bytes", shown, url, (long)cl);
    return KODE_OK;
}

/**
 * @brief The rounds of kdrv_net_stream_read(), each given only the time left.
 *
 * Leaves the client's timeout at whatever the last round needed; the caller
 * puts the configured one back.
 *
 * @param buf Where the bytes go.
 * @param max Room in @p buf.
 * @param got Out: bytes read; 0 with KODE_OK is the real end of the body.
 * @return KODE_OK, or KODE_TIMEOUT when the body stopped or the budget ran out.
 */
static kode_status_t stream_read_rounds(void *buf, size_t max, size_t *got)
{
    /* A read of 0 is NOT end-of-body. esp_http_client_read() returns 0
     * whenever the socket has nothing ready, and with a flash write between
     * one chunk and the next it very often does. kdrv_net_http_get() never
     * notices because it reads in a tight loop with nothing in between; this
     * one paid for the difference by reporting a 232 KB download as finished
     * after zero bytes. The library's own completion check is the only
     * honest end-of-body test.
     *
     * So: keep asking until there are bytes, until the client says the body
     * is complete, or until the budget runs out. The call as a whole spends
     * at most KDRV_NET_STREAM_READ_MAX_MS, which AO_Net's guard on the read
     * job exceeds, however many quick empty rounds it takes: before each
     * round the client is given the smaller of its normal timeout and what is
     * left. */
    uint32_t const t0 = khal_time_ms();
    for ( ;; )
    {
        uint32_t const waited = khal_time_ms() - t0;
        if ( KDRV_NET_STREAM_READ_MAX_MS <= waited )
        {
            KLOG_W(TAG, "the body stalled for %lu ms", (unsigned long)waited);
            return KODE_TIMEOUT;
        }
        uint32_t round_ms = KDRV_NET_STREAM_READ_MAX_MS - waited;
        if ( KDRV_NET_STREAM_TIMEOUT_MS < round_ms )
        {
            round_ms = KDRV_NET_STREAM_TIMEOUT_MS;
        }
        (void)esp_http_client_set_timeout_ms(s_stream_h, (int)round_ms);

        int const n = esp_http_client_read(s_stream_h, (char *)buf, (int)max);
        if ( 0 > n )
        {
            /* Not the end of the body - the end of our patience with it.
             * Calling this EOF is how a download cut short by the network
             * gets reported as a complete one, and then written to a slot. */
            KLOG_W(TAG, "the body stopped arriving");
            return KODE_TIMEOUT;
        }
        if ( 0 < n )
        {
            *got = (size_t)n;
            return KODE_OK;
        }
        if ( esp_http_client_is_complete_data_received(s_stream_h) )
        {
            return KODE_OK;      /* *got stays 0: this is the real EOF */
        }
        /* Nothing ready yet: the server is slow rather than gone. Go round
         * again; the budget at the top of the loop is what gives up. */
    }
}

kode_status_t kdrv_net_stream_read(void *buf, size_t max, size_t *got)
{
    if ( (NULL == s_stream_h) || (NULL == buf) || (NULL == got) )
    {
        return KODE_DENIED;
    }
    *got = 0U;

    kode_status_t const st = stream_read_rounds(buf, max, got);
    /* Whatever the outcome, the next call and the rest of the stream start
     * from the normal timeout. */
    (void)esp_http_client_set_timeout_ms(s_stream_h,
                                         (int)KDRV_NET_STREAM_TIMEOUT_MS);
    return st;
}

void kdrv_net_stream_close(void)
{
    if ( NULL != s_stream_h )
    {
        (void)esp_http_client_close(s_stream_h);
        (void)esp_http_client_cleanup(s_stream_h);
        s_stream_h = NULL;
    }
}

/* ---- HTTP --------------------------------------------------------------- */

/** What net_put_t holds, and so the one job that may use it. */
typedef enum {
    PUT_HOLDS_NONE = 0,   /**< Nothing.                                       */
    PUT_HOLDS_PUT,        /**< A PUT: its body, URL, type and bearer.         */
    PUT_HOLDS_FEED,       /**< What a feed opens with: URL, type and bearer.  */
    PUT_HOLDS_PART        /**< A part of the feed's: its bytes.               */
} put_holds_t;

/** The PUT's buffers, which are the feed's too. One block in PSRAM, taken by
 *  the first setter and never freed: the body alone is past KDRV_NET_PUT_MAX
 *  bytes, which internal RAM does not have to give. A setter writes it and the
 *  worker reads it; the job wipes the bytes it used when it ends, and
 *  kdrv_net_http_forget() those of a PUT whose job never ran (put_drop()). A
 *  setter keeps no record of a job and refuses nothing for one: AO_Net calls it
 *  only while its worker is idle. What one setter stored over another's is the
 *  last one's alone, by @c holds: the other's job finds none of its own. */
typedef struct {
    uint8_t     body[KDRV_NET_PUT_MAX + KDRV_NET_FEED_EXTRA_MAX];
    size_t      len;
    put_holds_t holds;
    char        url[KDRV_NET_PUT_URL_MAX];
    char        type[KDRV_NET_PUT_TYPE_MAX];
    char        auth[KDRV_NET_AUTH_MAX];      /**< "Bearer <jwt>", wiped by the
                                               *   job that used it.           */
} net_put_t;

static net_put_t *s_put;

/** Wipe what the block holds: the body's bytes that were used and its length,
 *  the URL (the token is in its path), the type and the bearer. The body can
 *  be a core dump, which no console can read. Only the bytes used are written,
 *  so a capture pays for its own bytes alone. */
static void put_wipe(void)
{
    if ( NULL != s_put )
    {
        size_t used = sizeof(s_put->body);

        if ( s_put->len < used )
        {
            used = s_put->len;
        }
        (void)memset(s_put->body, 0, used);
        s_put->len = 0U;
        (void)memset(s_put->url, 0, sizeof(s_put->url));
        (void)memset(s_put->type, 0, sizeof(s_put->type));
        (void)memset(s_put->auth, 0, sizeof(s_put->auth));
        s_put->holds = PUT_HOLDS_NONE;
    }
}

/** @brief Whether the block holds @p what. */
static bool put_holds(put_holds_t what)
{
    bool held = false;

    if ( NULL != s_put )
    {
        held = (what == s_put->holds);
    }
    return held;
}

/** @brief Wipe the block when it holds @p what, and leave anything else. */
static void put_drop(put_holds_t what)
{
    if ( put_holds(what) )
    {
        put_wipe();
    }
}

/**
 * @brief An empty block to store in, whatever it held.
 * @return true; false when PSRAM cannot give it.
 */
static bool put_take(void)
{
    if ( NULL == s_put )
    {
        s_put = (net_put_t *)khal_alloc_psram(1U, sizeof(*s_put));
        if ( NULL != s_put )
        {
            (void)memset(s_put, 0, sizeof(*s_put));
        }
    }
    put_wipe();
    return (NULL != s_put);
}

/**
 * @brief Whether a URL, a type and a bearer are there, fit and may go out.
 * @param url    Target.
 * @param type   Content-Type.
 * @param bearer The token alone.
 * @return true when they do.
 */
static bool put_target_ok(const char *url, const char *type, const char *bearer)
{
    bool ok = (NULL != url) && (NULL != type) && (NULL != bearer);

    if ( ok )
    {
        size_t const type_len   = strlen(type);
        size_t const bearer_len = strlen(bearer);

        ok = (strlen(url) < KDRV_NET_PUT_URL_MAX)
             && (strncmp(url, NET_PUT_SCHEME, strlen(NET_PUT_SCHEME)) == 0)
             && (0U < type_len) && (KDRV_NET_PUT_TYPE_MAX > type_len)
             && (0U < bearer_len)
             && ((strlen(NET_AUTH_SCHEME) + bearer_len) < KDRV_NET_AUTH_MAX);
    }
    return ok;
}

/**
 * @brief Store a target put_target_ok() passed in the block.
 * @param url    Target.
 * @param type   Content-Type.
 * @param bearer The token alone; the scheme is added here.
 */
static void put_target_set(const char *url, const char *type, const char *bearer)
{
    (void)memcpy(s_put->url, url, strlen(url) + 1U);
    (void)memcpy(s_put->type, type, strlen(type) + 1U);
    (void)snprintf(s_put->auth, sizeof(s_put->auth), "%s%s", NET_AUTH_SCHEME,
                   bearer);
}

kode_status_t kdrv_net_url_host(const char *url, char *out, size_t cap)
{
    if ( (NULL == out) || (0U == cap) )
    {
        return KODE_ERROR;
    }
    out[0] = '\0';
    if ( NULL == url )
    {
        return KODE_ERROR;
    }
    const char *const sep = strstr(url, "://");
    if ( NULL == sep )
    {
        return KODE_ERROR;
    }
    const char *const host = &sep[3];
    size_t n = 0U;
    while ( ('\0' != host[n]) && ('/' != host[n]) && ('?' != host[n])
           && ('#' != host[n]) )
    {
        ++n;
    }
    if ( (0U == n) || (n >= cap) )
    {
        return KODE_ERROR;
    }
    (void)memcpy(out, host, n);
    out[n] = '\0';
    return KODE_OK;
}

/**
 * @brief The host a log line names, "?" when there is none to cut out.
 * @param url  The URL.
 * @param host Out: the name, KDRV_NET_HOST_MAX bytes.
 */
static void net_host_shown(const char *url, char *host)
{
    if ( kdrv_net_url_host(url, host, KDRV_NET_HOST_MAX) != KODE_OK )
    {
        (void)snprintf(host, KDRV_NET_HOST_MAX, "%s", NET_HOST_UNKNOWN);
    }
}

/** Guards s_quiet_users: a request from AO_Net's worker and one from an
 *  app's task can go out at once. */
/* cppcheck-suppress misra-c2012-7.2 ; IDF's initialiser macro, no suffix to give it */
static portMUX_TYPE s_quiet_lock = portMUX_INITIALIZER_UNLOCKED;
/** Requests that need the client's log held quiet now. */
static uint32_t     s_quiet_users;

/**
 * @brief Hold the HTTP client's log at INFO for one more request.
 *
 * Counted, so the first request to end does not lift the hold from under
 * another one still going out.
 *
 * @return true when the hold stands; false when klog has no slot for it.
 */
static bool net_quiet_take(void)
{
    bool held = true;

    taskENTER_CRITICAL(&s_quiet_lock);
    if ( 0U == s_quiet_users )
    {
        held = kode_log_hold(NET_HTTP_LOG_TAG, KODE_LOG_INFO);
    }
    if ( held )
    {
        s_quiet_users++;
    }
    taskEXIT_CRITICAL(&s_quiet_lock);
    return held;
}

/** @brief One request less needs the hold; the last lifts it. */
static void net_quiet_give(void)
{
    taskENTER_CRITICAL(&s_quiet_lock);
    if ( 0U < s_quiet_users )
    {
        s_quiet_users--;
        if ( 0U == s_quiet_users )
        {
            kode_log_release(NET_HTTP_LOG_TAG);
        }
    }
    taskEXIT_CRITICAL(&s_quiet_lock);
}

/**
 * @brief Can one header go out as written?
 * @param hd     The header; its name is not NULL.
 * @param ranged It goes with a ranged GET.
 * @return true when it can.
 */
static bool net_header_ok(const kdrv_net_header_t *hd, bool ranged)
{
    size_t const name_len = strlen(hd->name);
    bool         ok       = (0U < name_len) && (NULL != hd->value);

    if ( ok )
    {
        ok = (strcspn(hd->name, NET_HEADER_NAME_STOP) == name_len);
    }
    if ( ok )
    {
        size_t const value_len = strlen(hd->value);

        ok = (strcspn(hd->value, NET_HEADER_VALUE_STOP) == value_len)
             && ((name_len + value_len) <= (size_t)KDRV_NET_HEADER_MAX);
    }
    if ( ok && ranged )
    {
        /* cppcheck-suppress misra-c2012-17.3 ; a POSIX call: the compiler sees picolibc declare it, cppcheck does not */
        ok = (strcasecmp(hd->name, NET_RANGE_HEADER) != 0);
    }
    return ok;
}

bool kdrv_net_headers_ok(const kdrv_net_header_t *headers, bool ranged, uint32_t *bad)
{
    uint32_t n  = 0U;
    bool     ok = true;

    if ( NULL == headers )
    {
        return true;   /* none: nothing to refuse */
    }
    while ( ok && (NULL != headers[n].name) )
    {
        if ( KDRV_NET_HEADERS_MAX <= n )
        {
            ok = false;
        }
        else
        {
            ok = net_header_ok(&headers[n], ranged);
        }
        if ( !ok )
        {
            if ( NULL != bad )
            {
                *bad = n;
            }
        }
        else
        {
            n++;
        }
    }
    return ok;
}

/**
 * @brief Give the client's next wait only what is left of the exchange's time.
 *
 * esp_http_client applies its timeout to each wait on the socket, not to the
 * exchange: a read that runs out of time after some bytes hands those back,
 * and the next read waits the whole timeout again. A server that sent part
 * of a body and then went quiet held the worker for two timeouts. Each wait
 * of the exchange is given what is left instead.
 *
 * @param h          The exchange's client.
 * @param t0         khal_time_ms() when the exchange began.
 * @param timeout_ms The exchange's budget.
 * @return true when time is left and the client was given it, false when
 *         the budget is spent.
 */
static bool exchange_time_set(esp_http_client_handle_t h, uint32_t t0,
                              uint32_t timeout_ms)
{
    uint32_t const left = net_time_left(t0, timeout_ms);

    if ( 0U < left )
    {
        (void)esp_http_client_set_timeout_ms(h, (int)left);
    }
    return (0U < left);
}

/**
 * @brief The client's settings every request shares.
 *
 * @param cfg        Out: the settings, whatever it held.
 * @param url        Target.
 * @param method     The request's method.
 * @param timeout_ms The client's first timeout.
 * @param bearer     The request carries a bearer of this driver's, which goes
 *                   to its target and nowhere else.
 */
static void net_client_cfg(esp_http_client_config_t *cfg, const char *url,
                           esp_http_client_method_t method,
                           uint32_t timeout_ms, bool bearer)
{
    (void)memset(cfg, 0, sizeof(*cfg));
    cfg->url        = url;
    cfg->method     = method;
    cfg->timeout_ms = (int)timeout_ms;
    if ( bearer )
    {
        /* A redirect would carry the bearer to wherever it points, and
         * max_redirection_count = 0 does not mean none: esp_http_client
         * reads it as its default of ten. */
        cfg->disable_auto_redirect = true;
        cfg->buffer_size_tx        = (int)NET_HEADER_TX_BYTES;
    }
    /* The Mozilla bundle, so https:// against a public host works with no
     * certificate to ship. Harmless on plain http, which never asks for
     * it. */
    cfg->crt_bundle_attach = esp_crt_bundle_attach;
}

/**
 * @brief The two headers of this driver's own.
 * @param h     The request's client.
 * @param ctype Content-Type; NULL sends none.
 * @param auth  Authorization; NULL sends none.
 */
static void net_client_headers(esp_http_client_handle_t h, const char *ctype,
                               const char *auth)
{
    if ( NULL != ctype )
    {
        (void)esp_http_client_set_header(h, "Content-Type", ctype);
    }
    if ( NULL != auth )
    {
        (void)esp_http_client_set_header(h, "Authorization", auth);
    }
}

/**
 * @brief One request, one response: what GET, POST and PUT have in common.
 *
 * @param url      Target.
 * @param method   HTTP_METHOD_GET, _POST or _PUT.
 * @param body     POST and PUT: what to send. GET: NULL.
 * @param body_len Bytes of @p body.
 * @param ctype    Content-Type to send; NULL sends none.
 * @param auth     Authorization value to send; NULL sends none.
 * @param headers  Headers of the caller's own, ended by a NULL name; NULL
 *                 sends none. Sent last, so one of them replaces a header of
 *                 the same name set before it.
 * @param range    A GET of one range: the bytes from @c first on, as many
 *                 as @p cap, and the body is read no further than @p cap
 *                 whatever the server sends. NULL asks for the whole body.
 * @param buf      Where the response body goes; NULL keeps nothing.
 * @param cap      Room in @p buf.
 * @param out      Out: status and lengths.
 * @param timeout_ms The most the whole exchange may wait on the network:
 *                 the connection, the request, the answer's headers and its
 *                 body together.
 * @return KODE_OK once the response was read to its end, or to @p cap for a
 *         range; KODE_ERROR when the request could not be sent, its headers
 *         were refused or no answer came, KODE_TIMEOUT when the body stopped
 *         or outlasted the budget.
 */
static kode_status_t http_exchange(const char *url,
                                   esp_http_client_method_t method,
                                   const char *body, size_t body_len,
                                   const char *ctype, const char *auth,
                                   const kdrv_net_header_t *headers,
                                   net_range_t *range,
                                   uint8_t *buf, uint32_t cap,
                                   kdrv_net_http_result_t *out,
                                   uint32_t timeout_ms)
{
    /* The budget runs from here: every wait below gets what is left of it. */
    uint32_t const t0 = khal_time_ms();

    (void)memset(out, 0, sizeof(*out));
    out->content_length = -1;
    out->range_total    = -1;

    /* What the log may say about the target. A PUT's URL carries a token in
     * its path, so its lines name the host and nothing after it. */
    char        host[KDRV_NET_HOST_MAX];
    const char *shown = url;
    if ( HTTP_METHOD_PUT == method )
    {
        shown = host;
        net_host_shown(url, host);
    }

    /* Headers of the caller's own: checked here too, since a driver caller
     * need not have asked kdrv_net_headers_ok() first. */
    bool const own = (NULL != headers) && (NULL != headers[0].name);
    if ( !kdrv_net_headers_ok(headers, (NULL != range), NULL) )
    {
        KLOG_W(TAG, "%s: a header cannot be sent as it is", shown);
        return KODE_ERROR;
    }

    uint32_t const waited = net_time_await(url, timeout_ms);
    if ( timeout_ms <= waited )
    {
        KLOG_W(TAG, "%s: the wait for the time took the request's budget", shown);
        return KODE_ERROR;
    }

    esp_http_client_config_t cfg;
    net_client_cfg(&cfg, url, method, timeout_ms - waited, (HTTP_METHOD_PUT == method));
    if ( own )
    {
        /* Room for the longest header kdrv_net_headers_ok() lets through. */
        cfg.buffer_size_tx = (int)NET_HEADER_TX_BYTES;
    }
    if ( NULL != range )
    {
        /* The total rides in a response header, which the client hands
         * out only through its event hook. */
        cfg.event_handler = &range_on_event;
        cfg.user_data     = range;
    }

    esp_http_client_handle_t const h = esp_http_client_init(&cfg);
    if ( NULL == h )
    {
        return KODE_ERROR;
    }

    kode_status_t rc = KODE_OK;
    if ( NULL != range )
    {
        char text[NET_RANGE_TEXT_MAX];

        range->total = -1;
        (void)snprintf(text, sizeof(text), "bytes=%llu-%llu",
                       (unsigned long long)range->first,
                       (unsigned long long)(range->first + ((uint64_t)cap - 1U)));
        (void)esp_http_client_set_header(h, NET_RANGE_HEADER, text);
    }
    net_client_headers(h, ctype, auth);
    for ( uint32_t i = 0U; own && (NULL != headers[i].name); i++ )
    {
        (void)esp_http_client_set_header(h, headers[i].name, headers[i].value);
    }
    /* open() writes the request line and the headers, and at DEBUG the client
     * logs them whole: a bearer among them is held out of the log. */
    esp_err_t err   = ESP_ERR_INVALID_STATE;
    bool      quiet = true;
    if ( own )
    {
        quiet = net_quiet_take();
    }
    if ( !quiet )
    {
        KLOG_W(TAG, "%s: the HTTP client's log could not be held quiet", shown);
    }
    else
    {
        err = esp_http_client_open(h, (int)body_len);
        if ( own )
        {
            net_quiet_give();
        }
    }
    if ( (ESP_OK == err) && (NULL != body) )
    {
        /* open() sent the headers with the length; the body is ours to write,
         * and a short write is a request the server will never answer. */
        if ( !exchange_time_set(h, t0, timeout_ms) )
        {
            err = ESP_ERR_TIMEOUT;
        }
        else if ( esp_http_client_write(h, body, (int)body_len)
                  != (int)body_len )
        {
            err = ESP_FAIL;
        }
        else
        {
            /* Written whole: the answer is next. */
        }
    }
    /* The answer's headers wait with what is left, like every wait here. */
    if ( (ESP_OK == err) && !exchange_time_set(h, t0, timeout_ms) )
    {
        err = ESP_ERR_TIMEOUT;
    }
    const char *verb = "GET";
    if ( HTTP_METHOD_POST == method )
    {
        verb = "POST";
    }
    if ( HTTP_METHOD_PUT == method )
    {
        verb = "PUT";
    }
    if ( ESP_OK != err )
    {
        KLOG_W(TAG, "%s %s: %s", verb, shown, esp_err_to_name(err));
        net_http_cert_say(h, url);
        rc = KODE_ERROR;
    }
    else
    {
        int64_t const cl = esp_http_client_fetch_headers(h);
        if ( 0 > cl )
        {
            /* No answer came: the server ended the connection before a
             * status line. Reading on would report a status nobody sent. */
            KLOG_W(TAG, "%s %s: no answer", verb, shown);
            rc = KODE_ERROR;
        }
        else
        {
            out->status = (uint16_t)esp_http_client_get_status_code(h);
        }
        /* A chunked response has no declared length and fetch_headers reports
         * that as 0, which is also what an empty body reports. Asking the
         * client which one it is keeps -1 meaning "undeclared" rather than
         * quietly turning every chunked page into content_len=0. */
        if ( ((0 < cl) && ((int64_t)INT32_MAX >= cl))
            || ((0 == cl) && !esp_http_client_is_chunked_response(h)) )
        {
            /* A length past INT32_MAX stays -1, undeclared, rather than wrap. */
            out->content_length = (int32_t)cl;
        }

        /* Read the whole body even past the caller's room for it: the bytes
         * beyond cap are counted and dropped, so body_len is the truth and
         * `truncated` is not a guess. */
        uint8_t scratch[NET_HTTP_READ_CHUNK];
        bool    cut       = false;
        bool    body_read = true;
        if ( NULL != range )
        {
            /* Only a 206, or a 200 to a range from byte 0, carries the bytes
             * asked for. A 200 to a range further in is the resource from its
             * start, and any other answer's body is the server's page about
             * it (a 416's, a 404's): a caller that appends what it got would
             * write either into its file, so it is left unread and kept is 0. */
            bool const partial = (NET_HTTP_PARTIAL == out->status);
            bool const whole   = (NET_HTTP_OK == out->status) && (0U == range->first);

            if ( !partial && !whole )
            {
                body_read = false;
            }
        }
        while ( (KODE_OK == rc) && body_read )
        {
            int want = (int)sizeof(scratch);

            if ( NULL != range )
            {
                /* A range is read no further than the buffer: a server that
                 * ignores it sends the whole resource, and that can be
                 * hundreds of megabytes nobody asked for. */
                uint32_t const room = cap - out->kept;

                if ( 0U == room )
                {
                    cut = true;
                    break;
                }
                if ( room < (uint32_t)want )
                {
                    want = (int)room;
                }
            }
            if ( !exchange_time_set(h, t0, timeout_ms) )
            {
                /* The budget is spent with the body unfinished: it stopped
                 * after some bytes, or came too slowly. */
                KLOG_W(TAG, "%s: the body outlasted its %lu ms", shown,
                       (unsigned long)timeout_ms);
                rc = KODE_TIMEOUT;
                break;
            }
            int const n = esp_http_client_read(h, (char *)scratch, want);
            if ( 0 > n )
            {
                /* Not the end of the body - the end of our patience with it.
                 * Treating this as EOF is how a download cut short by the
                 * network gets reported as a complete one. */
                KLOG_W(TAG, "%s: the body stopped arriving", shown);
                rc = KODE_TIMEOUT;
                break;
            }
            if ( 0 == n )
            {
                /* Not end-of-body on its own. The stream reader beside this
                 * one carries the same lesson at length: treating a
                 * zero-length read as the end reported a 232 KB download as
                 * finished after zero bytes, and the library's own completion
                 * check is the only honest test. This loop was excused on the
                 * grounds that it is tight enough never to see one, which is
                 * a statement about timing rather than about correctness. */
                if ( esp_http_client_is_complete_data_received(h) )
                {
                    break;
                }
                continue;
            }
            uint32_t const got = (uint32_t)n;
            if ( (NULL != buf) && (out->kept < cap) )
            {
                uint32_t room = cap - out->kept;
                if ( room > got )
                {
                    room = got;
                }
                (void)memcpy(&buf[out->kept], scratch, room);
                out->kept += room;
            }
            out->body_len += got;
        }
        out->truncated = (out->body_len > out->kept);
        if ( NULL != range )
        {
            /* Stopped at the buffer's end: more follows unless the declared
             * length says the buffer holds it all. */
            out->truncated   = cut && ((0 > out->content_length)
                                       || ((uint32_t)out->content_length > out->kept));
            out->range_total = range->total;
        }
        (void)esp_http_client_close(h);
    }

    (void)esp_http_client_cleanup(h);
    return rc;
}

kode_status_t kdrv_net_http_get(const char *url, const kdrv_net_header_t *headers,
                                uint8_t *buf, uint32_t cap,
                                kdrv_net_http_result_t *out,
                                uint32_t timeout_ms)
{
    if ( (NULL == url) || ('\0' == url[0]) || (NULL == out) )
    {
        return KODE_ERROR;
    }
    return http_exchange(url, HTTP_METHOD_GET, NULL, 0U, NULL, NULL, headers, NULL,
                         buf, cap, out, timeout_ms);
}

kode_status_t kdrv_net_http_get_range(const char *url, uint64_t offset,
                                      const kdrv_net_header_t *headers,
                                      uint8_t *buf, uint32_t cap,
                                      kdrv_net_http_result_t *out,
                                      uint32_t timeout_ms)
{
    net_range_t range = { offset, -1 };

    if ( (NULL == url) || ('\0' == url[0]) || (NULL == out) || (NULL == buf)
        || (0U == cap) || (offset > (UINT64_MAX - ((uint64_t)cap - 1U))) )
    {
        return KODE_ERROR;
    }
    return http_exchange(url, HTTP_METHOD_GET, NULL, 0U, NULL, NULL, headers, &range,
                         buf, cap, out, timeout_ms);
}

kode_status_t kdrv_net_http_post(const char *url, const char *body,
                                 uint32_t len, const char *ctype,
                                 const kdrv_net_header_t *headers,
                                 uint8_t *buf, uint32_t cap,
                                 kdrv_net_http_result_t *out,
                                 uint32_t timeout_ms)
{
    if ( (NULL == url) || ('\0' == url[0]) || (NULL == out) )
    {
        return KODE_ERROR;
    }
    if ( (NULL == body) && (0U < len) )
    {
        return KODE_ERROR;
    }
    if ( 0U == len )
    {
        body = NULL;   /* nothing to write after the headers */
    }
    return http_exchange(url, HTTP_METHOD_POST, body, (size_t)len, ctype,
                         NULL, headers, NULL, buf, cap, out, timeout_ms);
}

/** The next POST's body. Allocated on first use; a job reads it, the setter
 *  writes it, and AO_Net calls the setter only while its worker is idle. */
static struct {
    char   *body;
    size_t  len;
} s_post;

kode_status_t kdrv_net_http_post_body(const char *json, size_t len)
{
    if ( (NULL == json) || (0U == len) || (KDRV_NET_POST_MAX < len) )
    {
        return KODE_ERROR;
    }
    if ( NULL == s_post.body )
    {
        s_post.body = (char *)khal_alloc_psram(1U, KDRV_NET_POST_MAX);
        if ( NULL == s_post.body )
        {
            return KODE_NO_RESOURCES;
        }
    }
    (void)memcpy(s_post.body, json, len);
    s_post.len = len;
    return KODE_OK;
}

kode_status_t kdrv_net_http_put_prepare(const char *url, const uint8_t *body,
                                        size_t len, const char *content_type,
                                        const char *bearer)
{
    if ( (NULL == body) || (0U == len) || (KDRV_NET_PUT_MAX < len)
        || !put_target_ok(url, content_type, bearer) )
    {
        return KODE_ERROR;
    }
    if ( !put_take() )
    {
        return KODE_NO_RESOURCES;
    }
    (void)memcpy(s_put->body, body, len);
    s_put->len = len;
    put_target_set(url, content_type, bearer);
    s_put->holds = PUT_HOLDS_PUT;
    return KODE_OK;
}

/* ---- The feed -------------------------------------------------------------
 * One request over many jobs. Its three jobs run on AO_Net's worker, one at a
 * time, so what is below has no lock.
 *
 * esp_http_client_set_timeout_ms() bounds only the poll before a read or a
 * write. The call after it waits on the socket itself, up to the timeouts the
 * connection gave it, so every wait here sets both (feed_wait()).
 */

/** The open request; NULL when there is none. */
static esp_http_client_handle_t s_feed_h;
/** It may take more: no answer came and no write failed. */
static bool                     s_feed_live;
/** When the job that opens it began. */
static uint32_t                 s_feed_t0;

/** What is there to read on the feed's connection. */
typedef enum {
    FEED_QUIET = 0,   /**< No answer yet: the request goes on.                */
    FEED_INTERIM,     /**< A 1xx, which comes before an answer.               */
    FEED_ANSWER,      /**< The service's answer; the client has its status.   */
    FEED_END          /**< The connection is over, with no answer.            */
} feed_look_t;

kode_status_t kdrv_net_feed_prepare(const char *url, const char *content_type,
                                    const char *bearer)
{
    if ( !put_target_ok(url, content_type, bearer) )
    {
        return KODE_ERROR;
    }
    if ( !put_take() )
    {
        return KODE_NO_RESOURCES;
    }
    put_target_set(url, content_type, bearer);
    s_put->holds = PUT_HOLDS_FEED;
    return KODE_OK;
}

kode_status_t kdrv_net_feed_part(const char *head, size_t head_len,
                                 const uint8_t *body, size_t len,
                                 const char *tail, size_t tail_len)
{
    size_t const cap = sizeof(s_put->body);

    /* Each length alone first: a sum of three could wrap. */
    if ( (NULL == head) || (NULL == body) || (NULL == tail) || (0U == len)
        || (cap < head_len) || (cap < len) || (cap < tail_len)
        || (cap < (head_len + len + tail_len)) )
    {
        return KODE_ERROR;
    }
    if ( !put_take() )
    {
        return KODE_NO_RESOURCES;
    }
    (void)memcpy(s_put->body, head, head_len);
    (void)memcpy(&s_put->body[head_len], body, len);
    (void)memcpy(&s_put->body[head_len + len], tail, tail_len);
    s_put->len   = head_len + len + tail_len;
    s_put->holds = PUT_HOLDS_PART;
    return KODE_OK;
}

/**
 * @brief Bound the next wait of a feed's client and of its socket.
 * @param h  The client.
 * @param ms The bound; a 0 is raised to the shortest there is.
 */
static void feed_wait(esp_http_client_handle_t h, uint32_t ms)
{
    uint32_t       bound = ms;
    struct timeval tv;

    if ( 0U == bound )
    {
        bound = NET_FEED_WAIT_MIN_MS;
    }
    (void)memset(&tv, 0, sizeof(tv));

    uint32_t const s  = bound / NET_MS_PER_S;
    uint32_t const us = (bound % NET_MS_PER_S) * NET_US_PER_MS;
    int const      fd = esp_http_client_get_socket(h);

    tv.tv_sec  = (time_t)s;
    tv.tv_usec = (suseconds_t)us;
    (void)esp_http_client_set_timeout_ms(h, (int)bound);
    if ( 0 <= fd )
    {
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, (socklen_t)sizeof(tv));
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, (socklen_t)sizeof(tv));
    }
}

/**
 * @brief The client's event hook of a feed: its headers wait what is left.
 *
 * Runs on the worker, inside esp_http_client_open(), once the connection is
 * made and before the headers are written.
 *
 * @param evt The client's event.
 * @return ESP_OK, always.
 */
static esp_err_t feed_on_event(esp_http_client_event_t *evt)
{
    if ( NULL != evt )
    {
        if ( HTTP_EVENT_ON_CONNECTED == evt->event_id )
        {
            feed_wait(evt->client,
                      net_time_left(s_feed_t0, KDRV_NET_FEED_TIMEOUT_MS));
        }
    }
    return ESP_OK;
}

/**
 * @brief Connect and send the headers of what kdrv_net_feed_prepare() stored.
 * @return KODE_OK with s_feed_h open; KODE_ERROR with nothing open.
 */
static kode_status_t feed_connect(void)
{
    esp_http_client_config_t cfg;
    char                     host[KDRV_NET_HOST_MAX];
    kode_status_t            rc = KODE_ERROR;

    net_host_shown(s_put->url, host);

    uint32_t const waited = net_time_await(s_put->url, KDRV_NET_FEED_TIMEOUT_MS);

    if ( KDRV_NET_FEED_TIMEOUT_MS <= waited )
    {
        KLOG_W(TAG, "POST %s: the wait for the time took the open's budget", host);
        return KODE_ERROR;
    }
    net_client_cfg(&cfg, s_put->url, HTTP_METHOD_POST, KDRV_NET_FEED_TIMEOUT_MS - waited,
                   true);
    cfg.event_handler = &feed_on_event;

    esp_http_client_handle_t const h = esp_http_client_init(&cfg);

    if ( NULL == h )
    {
        KLOG_W(TAG, "POST %s: no client", host);
    }
    else
    {
        net_client_headers(h, s_put->type, s_put->auth);

        esp_err_t const err = esp_http_client_open(h, NET_BODY_CHUNKED);

        if ( ESP_OK == err )
        {
            s_feed_h    = h;
            s_feed_live = true;
            rc          = KODE_OK;
        }
        else
        {
            KLOG_W(TAG, "POST %s: %s", host, esp_err_to_name(err));
            net_http_cert_say(h, s_put->url);
            (void)esp_http_client_cleanup(h);
        }
    }
    return rc;
}

/** The FEED_OPEN job. What it opens with is wiped whatever it came to, and the
 *  client's log, which at DEBUG writes the headers whole, is held from here to
 *  the close. */
static kode_status_t net_do_feed_open(void)
{
    kode_status_t rc = KODE_ERROR;

    s_feed_t0 = khal_time_ms();
    if ( NULL != s_feed_h )
    {
        KLOG_W(TAG, "the feed is open already");
        rc = KODE_DENIED;
    }
    else if ( !put_holds(PUT_HOLDS_FEED) )
    {
        KLOG_W(TAG, "the feed: nothing was prepared");
    }
    else if ( !net_quiet_take() )
    {
        KLOG_W(TAG, "the feed: the HTTP client's log could not be held quiet");
    }
    else
    {
        rc = feed_connect();
        if ( KODE_OK != rc )
        {
            net_quiet_give();
        }
    }
    put_drop(PUT_HOLDS_FEED);
    return rc;
}

/**
 * @brief Read what is on the feed's connection, with no wait when nothing is.
 *
 * A byte on the socket need not be an answer (NET_FEED_LOOK_MS): one whose
 * headers do not follow is none yet, and the request goes on. A socket that
 * ended is read too, for an answer that came before its end.
 *
 * @param ms How long the headers are waited for.
 * @return What there is.
 */
static feed_look_t feed_read(uint32_t ms)
{
    feed_look_t look = FEED_END;
    uint8_t     byte = 0U;
    int const   fd   = esp_http_client_get_socket(s_feed_h);

    if ( 0 <= fd )
    {
        ssize_t const n     = recv(fd, &byte, sizeof(byte), MSG_PEEK | MSG_DONTWAIT);
        int const     error = errno;

        /* cppcheck-suppress misra-config ; the toolchain's errno.h names it, cppcheck does not read it */
        if ( (0 > n) && (EWOULDBLOCK == error) )
        {
            look = FEED_QUIET;
        }
        else
        {
            feed_wait(s_feed_h, ms);

            int64_t const got = esp_http_client_fetch_headers(s_feed_h);

            if ( 0 <= got )
            {
                int const status = esp_http_client_get_status_code(s_feed_h);

                if ( (NET_STATUS_INTERIM_MIN <= status) && (NET_STATUS_FINAL_MIN > status) )
                {
                    look = FEED_INTERIM;
                }
                else if ( 0 < status )
                {
                    look = FEED_ANSWER;
                }
                else
                {
                    /* No status: no answer. */
                }
            }
            else if ( (0 < n) && ((int64_t)(-ESP_ERR_HTTP_EAGAIN) == got) )
            {
                look = FEED_QUIET;
            }
            else
            {
                /* The end, or an error: no answer. */
            }
        }
    }
    return look;
}

/**
 * @brief Look for the service's answer, past any 1xx that comes before it.
 *
 * NET_FEED_LOOK_MS bounds the whole look, however many come.
 *
 * @return FEED_QUIET, FEED_ANSWER or FEED_END.
 */
static feed_look_t feed_look(void)
{
    uint32_t const t0   = khal_time_ms();
    feed_look_t    look = FEED_INTERIM;

    while ( FEED_INTERIM == look )
    {
        uint32_t const left = net_time_left(t0, NET_FEED_LOOK_MS);

        if ( 0U < left )
        {
            look = feed_read(left);
        }
        else
        {
            look = FEED_QUIET;
        }
    }
    return look;
}

/**
 * @brief Give the next wait of a part what is left of its time.
 * @param t0 khal_time_ms() when the part's job began.
 * @return false when nothing is left.
 */
static bool feed_time_set(uint32_t t0)
{
    uint32_t const left = net_time_left(t0, NET_FEED_WRITE_MS);

    if ( 0U < left )
    {
        feed_wait(s_feed_h, left);
    }
    return (0U < left);
}

/**
 * @brief Write the stored part as one chunk.
 * @param t0 khal_time_ms() when the part's job began.
 * @return true when all of it went out.
 */
static bool feed_chunk(uint32_t t0)
{
    size_t done = 0U;
    bool   ok   = feed_time_set(t0);

    if ( ok )
    {
        ok = (esp_http_client_chunk_write_begin(s_feed_h, (int)s_put->len) >= 0);
    }
    while ( ok && (done < s_put->len) )
    {
        size_t piece = s_put->len - done;

        if ( NET_FEED_PIECE < piece )
        {
            piece = NET_FEED_PIECE;
        }
        ok = feed_time_set(t0);
        if ( ok )
        {
            int const n = esp_http_client_write(
                s_feed_h, (const char *)&s_put->body[done], (int)piece);

            ok = (0 < n);
            if ( ok )
            {
                done += (size_t)n;
            }
        }
    }
    if ( ok )
    {
        ok = feed_time_set(t0);
    }
    if ( ok )
    {
        ok = (esp_http_client_chunk_write_end(s_feed_h, false) >= 0);
    }
    return ok;
}

/** The FEED_PART job. An answer ends the request, so it is looked for before
 *  the part is written and, when the write fails, after it: a service that
 *  refuses answers and closes. Its body is not read. */
static kode_status_t net_do_feed_part(void)
{
    uint32_t const       t0   = khal_time_ms();
    NetResults * const   r    = net_results();
    kode_status_t        rc   = KODE_ERROR;

    if ( NULL == r )
    {
        rc = KODE_NO_RESOURCES;
    }
    else
    {
        (void)memset(&r->http, 0, sizeof(r->http));
        r->http.content_length = -1;
        r->http.range_total    = -1;
        if ( !put_holds(PUT_HOLDS_PART) )
        {
            KLOG_W(TAG, "the feed: no part was stored");
        }
        else if ( (NULL == s_feed_h) || !s_feed_live )
        {
            KLOG_W(TAG, "the feed takes no part");
        }
        else
        {
            feed_look_t look = feed_look();

            if ( FEED_QUIET == look )
            {
                if ( feed_chunk(t0) )
                {
                    rc = KODE_OK;
                }
                else
                {
                    look = feed_look();
                }
            }
            if ( FEED_ANSWER == look )
            {
                r->http.status = (uint16_t)esp_http_client_get_status_code(s_feed_h);
                s_feed_live    = false;
                rc             = KODE_OK;
            }
            if ( KODE_OK != rc )
            {
                KLOG_W(TAG, "the feed's connection ended, or took too long");
                s_feed_live = false;
            }
        }
    }
    put_drop(PUT_HOLDS_PART);
    return rc;
}

/** The FEED_CLOSE job. A request that is still healthy is ended as one, with a
 *  short wait; any other is only let go of. The close itself is given the same
 *  short wait, because a socket's can wait as long as a write. A PUT prepared
 *  meanwhile is another job's and stays. */
static kode_status_t net_do_feed_close(void)
{
    if ( NULL != s_feed_h )
    {
        feed_wait(s_feed_h, NET_FEED_END_MS);
        if ( s_feed_live )
        {
            size_t const len = sizeof(NET_CHUNKS_END) - 1U;

            (void)esp_http_client_write(s_feed_h, NET_CHUNKS_END, (int)len);
        }
        (void)esp_http_client_close(s_feed_h);
        (void)esp_http_client_cleanup(s_feed_h);
        s_feed_h    = NULL;
        s_feed_live = false;
        net_quiet_give();
    }
    put_drop(PUT_HOLDS_FEED);
    put_drop(PUT_HOLDS_PART);
    return KODE_OK;
}

/* ---- UDP ---------------------------------------------------------------- */

kode_status_t kdrv_net_udp_send(const char *host, uint16_t port,
                                const void *data, uint16_t len)
{
    if ( (NULL == host) || (NULL == data) || (0U == len) || (0U == port) )
    {
        return KODE_ERROR;
    }

    char portstr[6];
    (void)snprintf(portstr, sizeof(portstr), "%u", (unsigned)port);

    struct addrinfo hints;
    (void)memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo *res = NULL;
    if ( (getaddrinfo(host, portstr, &hints, &res) != 0) || (NULL == res) )
    {
        KLOG_W(TAG, "'%s' does not resolve", host);
        return KODE_ERROR;
    }

    kode_status_t rc = KODE_OK;
    int const     s  = socket(res->ai_family, res->ai_socktype, 0);
    if ( 0 > s )
    {
        rc = KODE_NO_RESOURCES;
    }
    else
    {
        int const sent = sendto(s, data, len, 0, res->ai_addr,
                                (socklen_t)res->ai_addrlen);
        if ( (int)len != sent )
        {
            KLOG_W(TAG, "datagram to %s:%u went nowhere (errno %d)",
                   host, (unsigned)port, errno);
            rc = KODE_ERROR;
        }
        (void)close(s);
    }
    freeaddrinfo(res);
    return rc;
}

/* ---- MQTT ---------------------------------------------------------------- */

#if CONFIG_KODEOS_MQTT

/** @brief The error cause of a transport failure; a refusal is its return code. */
#define MQTT_ERR_KEY_TRANSPORT  (-1)

/** @brief The highest QoS a subscribe asks for. */
#define KDRV_MQTT_SUB_QOS_MAX   2U

static struct {
    esp_mqtt_client_handle_t client;
    kdrv_net_mqtt_cb_t       cb;
    volatile kdrv_mqtt_state_t state;
    char                     uri[KDRV_MQTT_URI_MAX];
    kdrv_mqtt_session_t     *session;      /**< PSRAM, taken on first use.   */
    bool                     session_set;  /**< Whether START uses it.       */
    int                      sub_qos;      /**< The QoS of a subscribe: the
                                            *   live client's session set it,
                                            *   0 for a bench client.        */
    bool                     channel;      /**< The live client was started with a
                                            *   session: its messages are tagged
                                            *   as the channel's.             */
    bool                     redials;      /**< esp-mqtt reconnects by itself;
                                            *   false when the owner of the
                                            *   session paces the retries.   */
    int                      err_key;      /**< The cause last logged as an
                                            *   error; 0 when none since the
                                            *   last CONNECTED.              */
    kdrv_mqtt_msg_t         *rx;           /**< The receive ring, PSRAM,
                                            *   KDRV_MQTT_RX_RING slots;
                                            *   taken by the first START.   */
    uint8_t                  rx_head;      /**< Oldest message (s_rx_lock).  */
    uint8_t                  rx_len;       /**< Messages held (s_rx_lock).   */
    bool                     rx_owed;      /**< A notice is owed (one was refused,
                                            *   or the owner asked for the next
                                            *   message to send one): the next
                                            *   push sends it (s_rx_lock).   */
    uint32_t                 rx_dropped;   /**< Messages dropped because the
                                            *   ring was full, since boot.   */
    int  ack_id;     /**< The QoS 1 publish whose PUBACK is awaited; 0 for none
                      *   (s_rx_lock).                                        */
    int  acked_id;   /**< The last PUBACK nobody awaited yet: one that beat its
                      *   publish's return (s_rx_lock).                       */
} s_mqtt;

/**
 * @brief The most unacknowledged QoS 1 and 2 messages the broker may have in
 *        flight to the channel's client (MQTT 5 `receive_maximum`).
 *
 * esp-mqtt acknowledges a message as the data callback returns, and the
 * callback never waits (it copies into the ring and returns), so the window
 * reopens at once and this cannot hold the broker back from a slow consumer;
 * it bounds what is on the wire unacknowledged, and nothing more.
 */
#define KDRV_MQTT_RECEIVE_MAX  4U

/** @brief The drop of a message is logged when the count's low bits equal 1: the first, then every 64th. */
#define KDRV_MQTT_DROP_LOG_MASK  0x3FU

/* The ring's indices are bytes. */
_Static_assert(KDRV_MQTT_RX_RING <= UINT8_MAX,
               "the receive ring's head and length are bytes");

/** @brief Guards the receive ring and nothing else: held for a copy of one message, never across a publish
 *         or a post. Two tasks meet here: esp-mqtt's, which pushes, and AO_Net's, which takes. */
static portMUX_TYPE s_rx_lock = portMUX_INITIALIZER_UNLOCKED;

void kdrv_net_mqtt_set_cb(kdrv_net_mqtt_cb_t cb)
{
    s_mqtt.cb = cb;
}

bool kdrv_net_mqtt_rx_take(kdrv_mqtt_msg_t *out)
{
    bool taken = false;

    portENTER_CRITICAL(&s_rx_lock);
    if ( (NULL != s_mqtt.rx) && (0U != s_mqtt.rx_len) )
    {
        *out = s_mqtt.rx[s_mqtt.rx_head];
        s_mqtt.rx_head = (uint8_t)(((uint32_t)s_mqtt.rx_head + 1U) % (uint32_t)KDRV_MQTT_RX_RING);
        s_mqtt.rx_len--;
        taken = true;
    }
    portEXIT_CRITICAL(&s_rx_lock);
    return taken;
}

void kdrv_net_mqtt_rx_owe(void)
{
    portENTER_CRITICAL(&s_rx_lock);
    s_mqtt.rx_owed = true;
    portEXIT_CRITICAL(&s_rx_lock);
}

uint32_t kdrv_net_mqtt_rx_dropped(void)
{
    return s_mqtt.rx_dropped;
}

kdrv_mqtt_state_t kdrv_net_mqtt_state(void)
{
    return s_mqtt.state;
}

/** @brief Guards the broker URI: written by the net worker, read from any core. */
/* cppcheck-suppress misra-c2012-7.2 ; IDF's initialiser macro, no suffix to give it */
static portMUX_TYPE s_mqtt_uri_mux = portMUX_INITIALIZER_UNLOCKED;

/**
 * @brief Replace the broker URI, whole, under the lock.
 * @param uri The new URI, cut to the field.
 */
static void mqtt_uri_set(const char *uri)
{
    char fresh[KDRV_MQTT_URI_MAX];

    (void)memset(fresh, 0, sizeof(fresh));
    (void)snprintf(fresh, sizeof(fresh), "%s", uri);
    taskENTER_CRITICAL(&s_mqtt_uri_mux);
    (void)memcpy(s_mqtt.uri, fresh, sizeof(s_mqtt.uri));
    taskEXIT_CRITICAL(&s_mqtt_uri_mux);
}

void kdrv_net_mqtt_uri_copy(char *out, size_t cap)
{
    if ( (NULL == out) || (0U == cap) )
    {
        return;
    }
    size_t n = 0U;

    taskENTER_CRITICAL(&s_mqtt_uri_mux);
    while ( ((cap - 1U) > n) && (sizeof(s_mqtt.uri) > n) && ('\0' != s_mqtt.uri[n]) )
    {
        out[n] = s_mqtt.uri[n];
        ++n;
    }
    taskEXIT_CRITICAL(&s_mqtt_uri_mux);
    out[n] = '\0';
}

/** @brief Forget the session and wipe the token: a session serves one START. */
static void mqtt_session_spent(void)
{
    if ( NULL != s_mqtt.session )
    {
        (void)memset(s_mqtt.session, 0, sizeof(*s_mqtt.session));
    }
    s_mqtt.session_set = false;
}

kode_status_t kdrv_net_mqtt_session(const kdrv_mqtt_session_t *s)
{
    if ( NULL == s )
    {
        mqtt_session_spent();   /* the token does not linger in a free buffer */
        return KODE_OK;
    }
    if ( '\0' == s->client_id[0] )
    {
        return KODE_ERROR;    /* esp-mqtt would invent one: not what was asked */
    }
    if ( NULL == s_mqtt.session )
    {
        s_mqtt.session = (kdrv_mqtt_session_t *)
            khal_alloc_psram(sizeof(void *), sizeof(*s_mqtt.session));
        if ( NULL == s_mqtt.session )
        {
            return KODE_NO_RESOURCES;
        }
    }
    *s_mqtt.session = *s;
    /* A caller's unterminated array must not become esp-mqtt's overrun. */
    s_mqtt.session->client_id[sizeof(s_mqtt.session->client_id) - 1U]   = '\0';
    s_mqtt.session->user[sizeof(s_mqtt.session->user) - 1U]             = '\0';
    s_mqtt.session->pass[sizeof(s_mqtt.session->pass) - 1U]             = '\0';
    s_mqtt.session->will_topic[sizeof(s_mqtt.session->will_topic) - 1U] = '\0';
    s_mqtt.session->will_msg[sizeof(s_mqtt.session->will_msg) - 1U]     = '\0';
    s_mqtt.session_set = true;
    return KODE_OK;
}

/** @brief Tell AO_Net, if it is listening. */
static void mqtt_report(kdrv_net_mqtt_evt_t evt, const kdrv_mqtt_msg_t *msg,
                        bool session_present)
{
    if ( NULL != s_mqtt.cb )
    {
        (void)s_mqtt.cb(evt, msg, session_present);
    }
}

/**
 * @brief Keep one arriving message for the owner and tell it, without waiting.
 *
 * Runs on esp-mqtt's task, inside its API lock, where the owner may itself be
 * blocked in a publish: nothing here may wait for the owner, so the message is
 * copied into the ring and the callback returns at once, which is also what
 * sends the PUBACK. The owner is told by an event (the callback is a post)
 * when the ring goes from empty to holding something, or when a notice is
 * owed: one it refused, or one it asked for with kdrv_net_mqtt_rx_owe(). It
 * empties the ring with kdrv_net_mqtt_rx_take() and does not need one notice
 * a message. A full ring drops the message, with a WARN and a count
 * (kdrv_net_mqtt_rx_dropped()); a notice that is owed still goes then. The
 * ring is shared by the channel's client and the bench client, which are never
 * alive together (AO_Net answers a bench request busy while the channel holds
 * the client), so there is one stream and the owner tells it apart by topic.
 */
static void mqtt_rx_push(const kdrv_mqtt_msg_t *msg)
{
    bool stored = false;
    bool notify = false;

    portENTER_CRITICAL(&s_rx_lock);
    if ( (NULL != s_mqtt.rx) && ((uint8_t)KDRV_MQTT_RX_RING > s_mqtt.rx_len) )
    {
        uint8_t const at = (uint8_t)(((uint32_t)s_mqtt.rx_head + (uint32_t)s_mqtt.rx_len)
                                     % (uint32_t)KDRV_MQTT_RX_RING);

        s_mqtt.rx[at] = *msg;
        notify        = (0U == s_mqtt.rx_len);
        s_mqtt.rx_len++;
        stored        = true;
    }
    else
    {
        s_mqtt.rx_dropped++;
    }
    if ( s_mqtt.rx_owed )
    {
        notify         = true;
        s_mqtt.rx_owed = false;
    }
    portEXIT_CRITICAL(&s_rx_lock);

    if ( !stored )
    {
        /* Once, then every 64th: a flood must not become a log flood. */
        if ( (s_mqtt.rx_dropped & KDRV_MQTT_DROP_LOG_MASK) == 1U )
        {
            KLOG_W(TAG, "mqtt: the receive ring is full; a message was dropped (%lu so far)",
                   (unsigned long)s_mqtt.rx_dropped);
        }
    }
    if ( notify )
    {
        bool posted = false;

        if ( NULL != s_mqtt.cb )
        {
            posted = s_mqtt.cb(KDRV_NET_MQTT_MSG, NULL, false);
        }
        if ( !posted )
        {
            kdrv_net_mqtt_rx_owe();
        }
    }
}

/**
 * @brief Copy one arriving message into a bounded struct.
 *
 * esp-mqtt splits a payload larger than its buffer across several DATA
 * events; only the first piece is carried and @c data_cut says so. The
 * alternative - reassembling into a growing buffer - would put an unbounded
 * allocation on the path a stranger controls.
 */
static void mqtt_copy_msg(const esp_mqtt_event_t *ev, kdrv_mqtt_msg_t *msg)
{
    (void)memset(msg, 0, sizeof(*msg));

    uint32_t tlen = (0 < ev->topic_len) ? (uint32_t)ev->topic_len : 0U;
    if ( sizeof(msg->topic) <= tlen )
    {
        tlen           = sizeof(msg->topic) - 1U;
        msg->topic_cut = true;
    }
    if ( (NULL != ev->topic) && (0U < tlen) )
    {
        (void)memcpy(msg->topic, ev->topic, tlen);
    }
    msg->topic[tlen] = '\0';

    uint32_t dlen = (0 < ev->data_len) ? (uint32_t)ev->data_len : 0U;
    if ( sizeof(msg->data) < dlen )
    {
        dlen = sizeof(msg->data);
    }
    if ( (NULL != ev->data) && (0U < dlen) )
    {
        (void)memcpy(msg->data, ev->data, dlen);
    }
    msg->len      = (uint16_t)dlen;
    msg->data_cut = ((uint32_t)ev->total_data_len > dlen);
    msg->retained = (0 != ev->retain);
}

/** Runs on esp-mqtt's own task: record, report, return. */
static void mqtt_event(void *args, esp_event_base_t base, int32_t id,
                       void *data)
{
    (void)args; (void)base;
    esp_mqtt_event_t const * const ev = (esp_mqtt_event_t *)data;

    switch ( (esp_mqtt_event_id_t)id )
    {
        case MQTT_EVENT_CONNECTED:
            s_mqtt.state   = KDRV_MQTT_UP;
            s_mqtt.err_key = 0;
            KLOG_N(TAG, "mqtt connected to %s", s_mqtt.uri);
            mqtt_report(KDRV_NET_MQTT_CONNECTED, NULL, 0 != ev->session_present);
            break;
        case MQTT_EVENT_DISCONNECTED:
            /* Saying it out loud is what keeps `mqtt_info` from claiming a
             * broker that is not there. A client that redials by itself is
             * still connecting; one whose owner paces the retries is down
             * until the owner starts another. A PUBACK awaited is never
             * coming. */
            portENTER_CRITICAL(&s_rx_lock);
            s_mqtt.ack_id   = 0;
            s_mqtt.acked_id = 0;
            portEXIT_CRITICAL(&s_rx_lock);
            if ( s_mqtt.redials )
            {
                s_mqtt.state = KDRV_MQTT_CONNECTING;
                KLOG_W(TAG, "mqtt disconnected (retrying)");
            }
            else
            {
                s_mqtt.state = KDRV_MQTT_DOWN;
                KLOG_W(TAG, "mqtt disconnected");
            }
            mqtt_report(KDRV_NET_MQTT_DISCONNECTED, NULL, false);
            break;
        case MQTT_EVENT_ERROR: {
            /* A refusal (bad or expired token) carries the broker's own
             * code; saying it is what tells "not authorized" from a TLS or
             * socket failure when the channel goes to waiting. */
            int  refused = 0;
            int  key     = MQTT_ERR_KEY_TRANSPORT;
            bool cert    = false;
            if ( (NULL != ev->error_handle) &&
                (ev->error_handle->error_type ==
                 MQTT_ERROR_TYPE_CONNECTION_REFUSED) )
            {
                refused = (int)ev->error_handle->connect_return_code;
                key     = refused;
            }
            else if ( NULL != ev->error_handle )
            {
                cert = ((-MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)
                        == ev->error_handle->esp_tls_stack_err);
            }
            else
            {
                /* Nothing was kept about it. */
            }
            /* Once per cause: a client that redials every few seconds
             * against a dead broker would otherwise write the same line for
             * as long as the outage lasts. The next CONNECTED, or a new
             * client, starts the count again. */
            if ( key != s_mqtt.err_key )
            {
                s_mqtt.err_key = key;
                KLOG_E(TAG, "mqtt error from %s (refused code %d)", s_mqtt.uri,
                       refused);
                if ( NULL != ev->error_handle )
                {
                    net_cert_refused_say(ev->error_handle->esp_tls_stack_err,
                                         s_mqtt.uri);
                }
            }
            if ( 0 != refused )
            {
                mqtt_report(KDRV_NET_MQTT_REFUSED, NULL, false);
            }
            else if ( cert )
            {
                mqtt_report(KDRV_NET_MQTT_CERT_REFUSED, NULL, false);
            }
            else
            {
                mqtt_report(KDRV_NET_MQTT_ERROR, NULL, false);
            }
            break;
        }
        case MQTT_EVENT_PUBLISHED: {
            /* The broker's PUBACK. Only the last acked publish is waited
             * for: an earlier one's is late, and the later covers it. One
             * that arrives before its publish has returned is kept for the
             * publish to find. */
            bool ours = false;
            portENTER_CRITICAL(&s_rx_lock);
            if ( (0 != s_mqtt.ack_id) && (ev->msg_id == s_mqtt.ack_id) )
            {
                s_mqtt.ack_id = 0;
                ours = true;
            }
            else
            {
                s_mqtt.acked_id = ev->msg_id;
            }
            portEXIT_CRITICAL(&s_rx_lock);
            if ( ours )
            {
                mqtt_report(KDRV_NET_MQTT_ACKED, NULL, false);
            }
            break;
        }
        case MQTT_EVENT_DATA: {
            /* One message may arrive as several events; the later pieces
             * carry an offset and are dropped rather than reported as new
             * messages of their own. */
            if ( 0 == ev->current_data_offset )
            {
                kdrv_mqtt_msg_t msg;
                mqtt_copy_msg(ev, &msg);
                msg.channel = s_mqtt.channel;
                mqtt_rx_push(&msg);
            }
            break;
        }
        default:
            break;
    }
}

/** The MQTT_START job: create the client and let it dial. */
static kode_status_t mqtt_do_start(const kdrv_net_req_t *req)
{
    if ( NULL != s_mqtt.client )
    {
        mqtt_session_spent();
        return KODE_DENIED;   /* one client; AO_Net stops it before restarting */
    }

    if ( NULL == s_mqtt.rx )
    {
        /* PSRAM, rule 8, and only once: the ring outlives every client, so
         * what one received and AO_Net has not taken is still there. */
        /* cppcheck-suppress misra-c2012-11.5 ; PSRAM storage aligned for any object, and sized for this one */
        s_mqtt.rx = (kdrv_mqtt_msg_t *)khal_alloc_psram(sizeof(void *),
                                                        sizeof(kdrv_mqtt_msg_t) * KDRV_MQTT_RX_RING);
        if ( NULL == s_mqtt.rx )
        {
            mqtt_session_spent();
            return KODE_NO_RESOURCES;
        }
    }

    esp_mqtt_client_config_t cfg;
    (void)memset(&cfg, 0, sizeof(cfg));
    cfg.broker.address.uri = req->uri;

    bool     want_mqtt5 = false;
    uint32_t expiry_s   = 0U;

    kdrv_mqtt_session_t const * const sess = s_mqtt.session;
    if ( s_mqtt.session_set && (NULL != sess) )
    {
        /* The channel's session: the caller names the client and holds the
         * token, and the broker is told when we vanish. esp-mqtt copies every
         * string at init, so the buffer is free to be replaced afterwards. */
        cfg.credentials.client_id = sess->client_id;
        if ( '\0' != sess->user[0] )
        {
            cfg.credentials.username = sess->user;
        }
        if ( '\0' != sess->pass[0] )
        {
            cfg.credentials.authentication.password = sess->pass;
        }
        if ( '\0' != sess->will_topic[0] )
        {
            cfg.session.last_will.topic  = sess->will_topic;
            cfg.session.last_will.msg    = sess->will_msg;
            cfg.session.last_will.msg_len = (int)strlen(sess->will_msg);
            cfg.session.last_will.qos    = 0;
            if ( sess->will_retain )
            {
                cfg.session.last_will.retain = 1;
            }
        }
        cfg.session.keepalive = (int)sess->keepalive_s;
        /* Whether the broker keeps what was queued while the Kode was away:
         * a stable client id, no clean start and, in MQTT 5, an expiry. */
        cfg.session.disable_clean_session = sess->keep_session;
        if ( sess->mqtt5 )
        {
            cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
        }
        want_mqtt5 = sess->mqtt5;
        expiry_s   = sess->session_expiry_s;
        s_mqtt.sub_qos = (int)sess->sub_qos;
        if ( (uint8_t)KDRV_MQTT_SUB_QOS_MAX < sess->sub_qos )
        {
            s_mqtt.sub_qos = (int)KDRV_MQTT_SUB_QOS_MAX;
        }
        /* A dead broker is retried on the owner's back-off - doubling, with
         * jitter - not on esp-mqtt's flat ten seconds, which every Kode
         * would keep up in step for as long as the outage lasts. A drop
         * is reported and the client waits to be stopped. */
        cfg.network.disable_auto_reconnect = true;
        s_mqtt.redials = false;
        s_mqtt.channel = true;
    }
    else
    {
        s_mqtt.redials = true;
        s_mqtt.channel = false;
        s_mqtt.sub_qos = 0;
        /* The broker files sessions under this. Left unset, esp-mqtt invents
         * one from the chip id and two Kodes on one broker become
         * indistinguishable to anybody reading its logs. The canonical form,
         * not the printed one: this is a wire identifier, and nothing here is
         * read by a person. */
        if ( khal_identity_valid() )
        {
            cfg.credentials.client_id = khal_identity_serial();
        }
        if ( '\0' != req->user[0] )
        {
            cfg.credentials.username = req->user;
        }
        if ( '\0' != req->pass[0] )
        {
            cfg.credentials.authentication.password = req->pass;
        }
    }
    /* mqtts:// verifies against the same bundle HTTPS uses; plain mqtt://
     * never reaches for it. */
    cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;

    mqtt_uri_set(req->uri);
    s_mqtt.err_key = 0;

    /* The client dials on its own task as soon as it starts, and a broker
     * whose certificate is refused is a whole back-off for the channel. */
    (void)net_time_await(req->uri, NET_TIME_MQTT_MS);

    s_mqtt.client = esp_mqtt_client_init(&cfg);
    /* esp-mqtt has copied every string by now (or has refused): the session
     * has done its one job, and a bench `mqtt_up` after it must not inherit
     * the channel's identity or find its token lying in memory. */
    mqtt_session_spent();
    if ( NULL == s_mqtt.client )
    {
        KLOG_E(TAG, "mqtt client refused '%s'", req->uri);
        return KODE_ERROR;
    }
    if ( want_mqtt5 )
    {
        /* The age the broker may keep the session for. Zero is not sent, and
         * means the session ends with the connection. */
        esp_mqtt5_connection_property_config_t prop;
        (void)memset(&prop, 0, sizeof(prop));
        prop.session_expiry_interval = expiry_s;
        prop.receive_maximum         = (uint16_t)KDRV_MQTT_RECEIVE_MAX;
        if ( esp_mqtt5_client_set_connect_property(s_mqtt.client, &prop) != ESP_OK )
        {
            KLOG_E(TAG, "mqtt5 connect property refused");
            (void)esp_mqtt_client_destroy(s_mqtt.client);
            s_mqtt.client = NULL;
            return KODE_ERROR;
        }
    }
    if ( esp_mqtt_client_register_event(s_mqtt.client, ESP_EVENT_ANY_ID,
                                       &mqtt_event, NULL) != ESP_OK )
    {
        (void)esp_mqtt_client_destroy(s_mqtt.client);
        s_mqtt.client = NULL;
        return KODE_ERROR;
    }

    s_mqtt.state = KDRV_MQTT_CONNECTING;
    if ( esp_mqtt_client_start(s_mqtt.client) != ESP_OK )
    {
        (void)esp_mqtt_client_destroy(s_mqtt.client);
        s_mqtt.client = NULL;
        s_mqtt.state  = KDRV_MQTT_DOWN;
        return KODE_ERROR;
    }
    /* Started, not connected: MQTT_EVENT_CONNECTED is the answer, and
     * AO_Net's deadline is what guarantees one either way. */
    return KODE_OK;
}

/** The MQTT_STOP job. Runs as a job because destroy joins esp-mqtt's
 *  task, which is not something an AO step may wait for. */
static kode_status_t mqtt_do_stop(void)
{
    if ( NULL == s_mqtt.client )
    {
        s_mqtt.state = KDRV_MQTT_DOWN;
        return KODE_OK;
    }
    (void)esp_mqtt_client_stop(s_mqtt.client);
    (void)esp_mqtt_client_destroy(s_mqtt.client);
    s_mqtt.client = NULL;
    s_mqtt.state  = KDRV_MQTT_DOWN;
    KLOG_N(TAG, "mqtt client stopped");
    return KODE_OK;
}

kode_status_t kdrv_net_mqtt_publish(const char *topic, const void *data,
                                    uint16_t len, bool retain)
{
    if ( (NULL == s_mqtt.client) || (KDRV_MQTT_UP != s_mqtt.state) )
    {
        return KODE_DENIED;
    }
    /* esp-mqtt reads len==0 as "this payload is a C string, measure it" - so
     * passing a caller's zero length straight through would make it strlen()
     * a buffer that is not a string. In this system that buffer is a pooled
     * event whose tail is whatever event used the block last, so an empty
     * publish would put a stranger's leftovers on the wire. An empty payload
     * is spelled out instead, and it is a legitimate MQTT message. */
    const char *payload = "";
    if ( 0U < len )
    {
        payload = (const char *)data;
    }
    int retain_flag = 0;
    if ( retain )
    {
        retain_flag = 1;
    }

    /* Sent inline, not stored: esp_mqtt_client_enqueue() hands the message to
     * esp-mqtt's task, which takes ONE outbox item per pass and ends each pass
     * in a one-second poll - a burst of reply lines would leave a line a
     * second, and the outbox silently drops what is older than 30 s or still
     * there when the client stops. A QoS 0 publish is written to the socket
     * before it returns and says -1 when it could not be, so a failure is
     * known now and counted by the caller. It may wait on the socket, which
     * AO_Net, the lowest-priority AO, can afford. */
    int const id = esp_mqtt_client_publish(s_mqtt.client, topic, payload,
                                           (int)len, 0, retain_flag);
    return (0 <= id) ? KODE_OK : KODE_NO_RESOURCES;
}

kode_status_t kdrv_net_mqtt_publish_acked(const char *topic, const void *data,
                                          uint16_t len)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s_mqtt.client) && (KDRV_MQTT_UP == s_mqtt.state) )
    {
        const char *payload = "";   /* see kdrv_net_mqtt_publish() */
        if ( 0U < len )
        {
            payload = (const char *)data;
        }
        /* Written to the socket now, as QoS 0 is; esp-mqtt also keeps it
         * until the PUBACK, which MQTT_EVENT_PUBLISHED reports. */
        int const id = esp_mqtt_client_publish(s_mqtt.client, topic, payload,
                                               (int)len, 1, 0);
        st = KODE_NO_RESOURCES;
        if ( 0 < id )
        {
            /* esp-mqtt's task may have heard the PUBACK already. */
            bool early = false;
            portENTER_CRITICAL(&s_rx_lock);
            if ( id == s_mqtt.acked_id )
            {
                s_mqtt.acked_id = 0;
                early = true;
            }
            else
            {
                s_mqtt.ack_id = id;
            }
            portEXIT_CRITICAL(&s_rx_lock);
            if ( early )
            {
                mqtt_report(KDRV_NET_MQTT_ACKED, NULL, false);
            }
            st = KODE_OK;
        }
    }
    return st;
}

kode_status_t kdrv_net_mqtt_subscribe(const char *topic)
{
    kode_status_t st = KODE_DENIED;

    if ( (NULL != s_mqtt.client) && (KDRV_MQTT_UP == s_mqtt.state) )
    {
        st = KODE_OK;
        if ( esp_mqtt_client_subscribe(s_mqtt.client, topic, s_mqtt.sub_qos) < 0 )
        {
            st = KODE_ERROR;
        }
    }
    return st;
}

kode_status_t kdrv_net_mqtt_unsubscribe(const char *topic)
{
    if ( (NULL == s_mqtt.client) || (KDRV_MQTT_UP != s_mqtt.state) )
    {
        return KODE_DENIED;
    }
    return (esp_mqtt_client_unsubscribe(s_mqtt.client, topic) >= 0)
           ? KODE_OK : KODE_ERROR;
}

#else  /* !CONFIG_KODEOS_MQTT - the surface still links, and refuses */

/* The two jobs keep their shape so kdrv_net_run() below needs no #if: a build
 * without MQTT still answers a START it should never have been sent, and an
 * unanswered job is an AO waiting forever. */
/** @brief The MQTT_START job without MQTT: refused. */
static kode_status_t mqtt_do_start(const kdrv_net_req_t *req)
{
    (void)req;
    return KODE_DENIED;
}

/** @brief The MQTT_STOP job without MQTT: there is no client, so it is done. */
static kode_status_t mqtt_do_stop(void)
{
    return KODE_OK;
}

kode_status_t kdrv_net_mqtt_session(const kdrv_mqtt_session_t *s)
{
    (void)s;
    return KODE_DENIED;
}

void kdrv_net_mqtt_set_cb(kdrv_net_mqtt_cb_t cb)                { (void)cb; }
bool kdrv_net_mqtt_rx_take(kdrv_mqtt_msg_t *out)               { (void)out; return false; }
void kdrv_net_mqtt_rx_owe(void)                                 { }
uint32_t kdrv_net_mqtt_rx_dropped(void)                         { return 0U; }
kdrv_mqtt_state_t kdrv_net_mqtt_state(void)      { return KDRV_MQTT_DOWN; }

void kdrv_net_mqtt_uri_copy(char *out, size_t cap)
{
    if ( (NULL != out) && (0U < cap) )
    {
        out[0] = '\0';
    }
}

kode_status_t kdrv_net_mqtt_publish(const char *topic, const void *data,
                                    uint16_t len, bool retain)
{
    (void)topic; (void)data; (void)len; (void)retain;
    return KODE_DENIED;
}

kode_status_t kdrv_net_mqtt_publish_acked(const char *topic, const void *data,
                                          uint16_t len)
{
    (void)topic; (void)data; (void)len;
    return KODE_DENIED;
}

kode_status_t kdrv_net_mqtt_subscribe(const char *topic)
{
    (void)topic;
    return KODE_DENIED;
}

kode_status_t kdrv_net_mqtt_unsubscribe(const char *topic)
{
    (void)topic;
    return KODE_DENIED;
}
#endif /* CONFIG_KODEOS_MQTT */

/* ---- The jobs ------------------------------------------------------------ */

uint8_t kdrv_net_ping_count(void)
{
    if ( NULL == s_net )
    {
        return 0U;
    }
    return s_net->ping_n;
}

bool kdrv_net_ping_get(uint8_t idx, kdrv_net_ping_reply_t *out)
{
    if ( (NULL == s_net) || (idx >= s_net->ping_n) || (NULL == out) )
    {
        return false;
    }
    *out = s_net->ping_rows[idx];
    return true;
}

void kdrv_net_ping_stats(kdrv_net_ping_stats_t *out)
{
    if ( NULL == out )
    {
        return;
    }
    if ( NULL == s_net )
    {
        (void)memset(out, 0, sizeof(*out));
        return;
    }
    *out = s_net->ping_stats;
}

void kdrv_net_http_result(kdrv_net_http_result_t *out)
{
    if ( NULL == out )
    {
        return;
    }
    if ( NULL == s_net )
    {
        (void)memset(out, 0, sizeof(*out));
        return;
    }
    *out = s_net->http;
}

void kdrv_net_http_forget(void)
{
    put_drop(PUT_HOLDS_PUT);   /* a PUT prepared whose job never ran */
    if ( NULL == s_net )
    {
        return;
    }
    (void)memset(s_net->body, 0, sizeof(s_net->body));
    s_net->http.kept = 0U;
}

uint32_t kdrv_net_http_body(uint32_t off, uint8_t *dst, uint32_t cap)
{
    if ( (NULL == s_net) || (NULL == dst) || (off >= s_net->http.kept) )
    {
        return 0U;
    }
    uint32_t n = s_net->http.kept - off;
    if ( n > cap )
    {
        n = cap;
    }
    (void)memcpy(dst, &s_net->body[off], n);
    return n;
}

uint16_t kdrv_net_udp_sent(void)
{
    if ( NULL == s_net )
    {
        return 0U;
    }
    return s_net->udp_sent;
}

/** The PING job: run the session into this driver's table. */
static kode_status_t net_do_ping(const kdrv_net_req_t *req)
{
    uint8_t count = req->count;
    NetResults * const r = net_results();

    if ( NULL == r )
    {
        return KODE_NO_RESOURCES;
    }
    if ( KDRV_NET_PING_MAX < count )
    {
        count = KDRV_NET_PING_MAX;
    }
    r->ping_n = 0U;
    /* The row count comes from the session itself, not from stats.tx: an
     * echo whose send failed - no route, the AP gone a moment ago - is a row
     * that tx never counted, and reporting tx rows would drop precisely the
     * losses somebody ran this command to see. */
    return kdrv_net_ping(req->host, count, r->ping_rows,
                         (uint8_t)KDRV_NET_PING_MAX, &r->ping_n,
                         &r->ping_stats);
}

/** The HTTP_GET job. */
static kode_status_t net_do_http(const kdrv_net_req_t *req)
{
    NetResults * const r = net_results();

    if ( NULL == r )
    {
        return KODE_NO_RESOURCES;
    }
    return kdrv_net_http_get(req->url, NULL, r->body, (uint32_t)KDRV_NET_BODY_MAX,
                             &r->http, NET_HTTP_TIMEOUT_MS);
}

/** The HTTP_POST job. A POST nobody gave a body to is refused here, with the
 *  result table cleared so a stale GET's answer is not read as its own. */
static kode_status_t net_do_http_post(const kdrv_net_req_t *req)
{
    NetResults * const r = net_results();

    if ( NULL == r )
    {
        return KODE_NO_RESOURCES;
    }
    if ( (NULL == s_post.body) || (0U == s_post.len) )
    {
        (void)memset(&r->http, 0, sizeof(r->http));
        r->http.content_length = -1;
        KLOG_W(TAG, "POST %s: no body was set", req->url);
        return KODE_ERROR;
    }
    return http_exchange(req->url, HTTP_METHOD_POST, s_post.body, s_post.len,
                         "application/json", NULL, NULL, NULL,
                         r->body, (uint32_t)KDRV_NET_BODY_MAX, &r->http,
                         NET_HTTP_TIMEOUT_MS);
}

/** The HTTP_PUT job. A PUT with nothing prepared - or whose bearer the last
 *  job already wiped - is refused here, with the result table cleared so a
 *  stale answer is not read as its own. The body, the bearer and the URL (the
 *  token is in its path) are wiped as soon as the job is over, whatever it
 *  came to (put_drop()): the body can be a core dump. ESP-IDF's HTTP client is
 *  held at INFO for the exchange, because at DEBUG it logs the headers whole. */
static kode_status_t net_do_http_put(void)
{
    kode_status_t rc = KODE_ERROR;
    NetResults * const r = net_results();

    if ( NULL == r )
    {
        rc = KODE_NO_RESOURCES;
    }
    else if ( !put_holds(PUT_HOLDS_PUT) )
    {
        (void)memset(&r->http, 0, sizeof(r->http));
        r->http.content_length = -1;
        KLOG_W(TAG, "PUT: nothing was prepared");
    }
    else if ( !net_quiet_take() )
    {
        /* Sent unheld, the headers would reach the log at DEBUG. */
        (void)memset(&r->http, 0, sizeof(r->http));
        r->http.content_length = -1;
        KLOG_W(TAG, "PUT: the HTTP client's log could not be held quiet");
    }
    else
    {
        rc = http_exchange(
            s_put->url, HTTP_METHOD_PUT, (const char *)s_put->body, s_put->len,
            s_put->type, s_put->auth, NULL, NULL,
            r->body, (uint32_t)KDRV_NET_BODY_MAX, &r->http,
            NET_HTTP_TIMEOUT_MS);
        net_quiet_give();
    }
    put_drop(PUT_HOLDS_PUT);
    return rc;
}

/** The UDP_SEND job. */
static kode_status_t net_do_udp(const kdrv_net_req_t *req)
{
    NetResults * const r = net_results();

    if ( NULL == r )
    {
        return KODE_NO_RESOURCES;
    }
    r->udp_sent = 0U;
    kode_status_t const rc = kdrv_net_udp_send(req->host, req->port,
                                               req->data, req->len);
    if ( KODE_OK == rc )
    {
        r->udp_sent = req->len;
    }
    return rc;
}

kode_status_t kdrv_net_run(const kdrv_net_req_t *req)
{
    kode_status_t rc = KODE_DENIED;

    if ( NULL == req )
    {
        return KODE_DENIED;
    }
    switch ( req->type )
    {
        case KDRV_NET_JOB_PING:
            rc = net_do_ping(req);
            break;
        case KDRV_NET_JOB_HTTP_GET:
            rc = net_do_http(req);
            break;
        case KDRV_NET_JOB_HTTP_POST:
            rc = net_do_http_post(req);
            break;
        case KDRV_NET_JOB_HTTP_PUT:
            rc = net_do_http_put();
            break;
        case KDRV_NET_JOB_UDP_SEND:
            rc = net_do_udp(req);
            break;
        case KDRV_NET_JOB_MQTT_START:
            rc = mqtt_do_start(req);
            break;
        case KDRV_NET_JOB_MQTT_STOP:
            rc = mqtt_do_stop();
            break;
        case KDRV_NET_JOB_FEED_OPEN:
            rc = net_do_feed_open();
            break;
        case KDRV_NET_JOB_FEED_PART:
            rc = net_do_feed_part();
            break;
        case KDRV_NET_JOB_FEED_CLOSE:
            rc = net_do_feed_close();
            break;
        default:
            /* Refused, not skipped: a job that answers nobody leaves the
             * Active Object that ran it waiting out its own deadline. */
            KLOG_E(TAG, "job %d is not one of ours", (int)req->type);
            break;
    }
    return rc;
}

/* ---- The time -----------------------------------------------------------
 * A client that runs itself once started: it asks, it retries, and it calls
 * back on its own thread whenever a server answers. What this file adds is
 * the guard that makes starting it twice harmless, because AO_Net calls in
 * on every address it is given and does not count them, and what an answer
 * does: it is kept for TLS always, and written to the wall clock only when
 * that clock is the network's.
 */

/** @brief The time server asked. An array, so its address is no other's: that
 *         is what tells this file's client from a program's. */
static const char s_sntp_server[] = "pool.ntp.org";

/** @brief esp_netif's client was made here, and is taken down here. */
static bool s_sntp_made;

/** @brief What to call when a server's answer sets the clock. */
static void (*s_sntp_cb)(uint64_t unix_s);

/** @brief Who lwIP's client tells of an answer: esp_netif, or a program. */
static _Atomic(sntp_sync_time_cb_t) s_sntp_told;

void __real_sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback);
void __wrap_sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback);

/**
 * @brief ESP-IDF's setter, which the linker brings here: keep who to tell.
 *
 * ESP-IDF calls it from the sntp_sync_time() of its own that the one below
 * replaces, and keeps it where nobody else can read it.
 *
 * @param callback Told of each answer; NULL for nobody.
 */
void __wrap_sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback)
{
    atomic_store(&s_sntp_told, callback);
    __real_sntp_set_time_sync_notification_cb(callback);
}

/**
 * @brief A time server answered: ESP-IDF's weak function, replaced.
 *
 * Runs on lwIP's thread. The answer is kept for TLS whoever the wall clock
 * belongs to. The wall clock is written when it is the network's
 * (kdrv_clocks_wall_auto()), and when a program runs a time client of its
 * own, as Arduino's configTime() does: it asked for the clock to be set.
 * It is written at once: SNTP_SYNC_MODE_SMOOTH is not followed.
 *
 * @param[in] tv What the server said.
 */
void sntp_sync_time(struct timeval *tv)
{
    sntp_sync_time_cb_t const told = atomic_load(&s_sntp_told);
    bool const                ours = (esp_sntp_getservername(0U) == s_sntp_server);

    (void)kdrv_clocks_net_note(KDRV_CLOCKS_NET_SNTP, (uint64_t)tv->tv_sec);
    if ( kdrv_clocks_wall_auto() || (!ours) )
    {
        khal_time_wall_set(((uint64_t)tv->tv_sec * NET_US_PER_S) + (uint64_t)tv->tv_usec);
    }
    sntp_set_sync_status(SNTP_SYNC_STATUS_COMPLETED);
    if ( NULL != told )
    {
        told(tv);
    }
}

/**
 * @brief The time client's own callback, on the client's thread.
 *
 * @param[in] tv What the server said.
 */
static void sntp_synced(struct timeval *tv)
{
    if ( (NULL != tv) && (NULL != s_sntp_cb) && kdrv_clocks_wall_auto() )
    {
        s_sntp_cb((uint64_t)tv->tv_sec);
    }
}

kode_status_t kdrv_net_sntp_start(void (*on_sync)(uint64_t unix_s))
{
    /* Idempotent by an explicit flag rather than by asking the library: its
     * state is not a question you can ask cheaply, and a second init is not
     * a no-op. */
    if ( atomic_load(&s_sntp_up) )
    {
        return KODE_OK;
    }

    /* Every TLS client in the image reads it, a program's own included. */
    (void)mbedtls_platform_set_time(&kdrv_clocks_tls_time);

    /* On a person's clock, a client the program started before this one is
     * left with its own servers: its answers set the clock, as it asked, and
     * are kept for TLS like any. */
    if ( kdrv_clocks_wall_auto() || (!esp_sntp_enabled()) )
    {
        s_sntp_cb = on_sync;

        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_sntp_server);
        cfg.sync_cb = sntp_synced;

        if ( esp_netif_sntp_init(&cfg) != ESP_OK )
        {
            s_sntp_cb = NULL;
            return KODE_ERROR;
        }
        s_sntp_made = true;
        KLOG_I(TAG, "asking %s what time it is", s_sntp_server);
    }
    (void)atomic_fetch_add(&s_time_round, 1U);
    atomic_store(&s_sntp_up, true);

    return KODE_OK;
}

kode_status_t kdrv_net_sntp_stop(void)
{
    if ( !atomic_load(&s_sntp_up) )
    {
        return KODE_OK;
    }

    /* The deinit runs on lwIP's own thread, as the client's answers do, so no
     * answer lands after it returns. */
    if ( s_sntp_made )
    {
        esp_netif_sntp_deinit();
        s_sntp_made = false;
    }
    atomic_store(&s_sntp_up, false);
    s_sntp_cb = NULL;

    KLOG_I(TAG, "the time client is stopped");

    return KODE_OK;
}

kode_status_t kdrv_net_sntp_sync_now(void)
{
    if ( !atomic_load(&s_sntp_up) )
    {
        return KODE_DENIED;
    }

    /* esp_netif_sntp_start() is a stop followed by an init, which is exactly
     * "ask again now" rather than "start", and is why the flag above and not
     * this call is what says whether the client exists. */
    (void)atomic_fetch_add(&s_time_round, 1U);
    if ( esp_netif_sntp_start() != ESP_OK )
    {
        return KODE_ERROR;
    }

    return KODE_OK;
}
