/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_kfw_decode.c
 * @brief The decode session: five states, and the gate at the end of it.
 */
#include <stdio.h>
#include <string.h>

#include "unity.h"

#include "esp_app_format.h"

#include "fakes.h"
#include "kdrv_kfw.h"

/* ---- A sink that remembers what it was told -------------------------------- */

#define SINK_LOG_MAX 32
#define SINK_BUF_MAX 4096

typedef enum { SINK_BEGIN, SINK_WRITE, SINK_END, SINK_ABORT } sink_call_t;

static sink_call_t   s_log[SINK_LOG_MAX];
static unsigned      s_log_n;
static uint8_t       s_got[SINK_BUF_MAX];
static uint32_t      s_got_n;
static uint32_t      s_begin_len;
static kode_status_t s_begin_rc;
static kode_status_t s_write_rc;
static kode_status_t s_end_rc;

/** @brief Record one call, dropping the tail if a case goes mad. */
static void note(sink_call_t c)
{
    if ( SINK_LOG_MAX > s_log_n )
    {
        s_log[s_log_n] = c;
    }
    ++s_log_n;
}

static kode_status_t sink_begin(void *ctx, uint32_t img_len)
{
    (void)ctx;
    s_begin_len = img_len;
    note(SINK_BEGIN);
    return s_begin_rc;
}

static kode_status_t sink_write(void *ctx, const void *data, size_t len)
{
    (void)ctx;
    note(SINK_WRITE);
    if ( (KODE_OK == s_write_rc) && ((s_got_n + len) <= SINK_BUF_MAX) )
    {
        (void)memcpy(&s_got[s_got_n], data, len);
        s_got_n += (uint32_t)len;
    }
    return s_write_rc;
}

static kode_status_t sink_end(void *ctx)
{
    (void)ctx;
    note(SINK_END);
    return s_end_rc;
}

static void sink_abort(void *ctx)
{
    (void)ctx;
    note(SINK_ABORT);
}

static const kfw_sink_t RECORDER = {
    .begin = &sink_begin,
    .write = &sink_write,
    .end   = &sink_end,
    .abort = &sink_abort,
};

/** @brief Forget everything the sink was told, and accept everything next. */
static void sink_fresh(void)
{
    kfw_abort();                 /* whatever a previous case left open */
    s_log_n     = 0U;
    s_got_n     = 0U;
    s_begin_len = 0U;
    s_begin_rc  = KODE_OK;
    s_write_rc  = KODE_OK;
    s_end_rc    = KODE_OK;
}

/** @brief Was @p c ever called? */
static bool sink_saw(sink_call_t c)
{
    for ( unsigned i = 0U; (i < s_log_n) && (SINK_LOG_MAX > i); ++i )
    {
        if ( s_log[i] == c )
        {
            return true;
        }
    }
    return false;
}

/* ---- Building a stream ----------------------------------------------------- */

#define HDR_CRC_LEN  offsetof(kfw_hdr_t, crc)

/**
 * @brief Build a complete uncompressed container over @p body.
 * @param out   Receives header + body.
 * @param body  The image bytes.
 * @param len   How many.
 * @param wrong When true, seal a digest that does not match @p body.
 * @return Total stream length.
 */
static size_t build_stream(uint8_t *out, const uint8_t *body, uint32_t len,
                           bool wrong)
{
    kfw_hdr_t h;

    (void)memset(&h, 0, sizeof(h));
    h.magic       = KFW_MAGIC;
    h.hdr_version = 1U;
    h.hdr_len     = KFW_HDR_LEN;
    h.target      = (uint8_t)KFW_TARGET_APP;
    h.comp        = (uint8_t)KFW_COMP_NONE;
    h.payload_len = len;
    h.image_len   = len;
    (void)snprintf(h.name, sizeof(h.name), "%s", "demo");

    kfw_sha256(body, len, h.sha256);
    if ( wrong )
    {
        h.sha256[0] ^= 0xFFU;
    }
    h.crc = kfw_crc32(&h, HDR_CRC_LEN);

    (void)memcpy(out, &h, sizeof(h));
    (void)memcpy(&out[KFW_HDR_LEN], body, len);
    return (size_t)KFW_HDR_LEN + len;
}

/* ---- Telling a container from a raw image ---------------------------------- */

/**
 * @brief Say how long a raw image's first segment is, in its segment header.
 * @param raw The image, already filled.
 * @param seg The length the segment header declares.
 */
static void raw_seg_len(uint8_t *raw, uint32_t seg)
{
    esp_image_segment_header_t h;

    (void)memset(&h, 0, sizeof(h));
    h.load_addr = 0x40000000U;
    h.data_len  = seg;
    (void)memcpy(&raw[sizeof(esp_image_header_t)], &h, sizeof(h));
}

/**
 * @brief Give a stand-in raw image a first segment that fits it.
 *
 * The decoder refuses a raw image whose first segment is longer than the
 * source, so a stand-in that is filler from end to end has to say a length
 * that fits: here, everything behind the two headers.
 *
 * @param raw The image, already filled.
 * @param len Its length, at least the two headers.
 */
static void raw_first_seg(uint8_t *raw, size_t len)
{
    raw_seg_len(raw, (uint32_t)(len - (sizeof(esp_image_header_t)
                                       + sizeof(esp_image_segment_header_t))));
}

/* The first byte settles it. An ESP image starts 0xE9 and has no header to
 * read, so the decoder must not sit waiting for 72 bytes that will never
 * describe anything. */
TEST_CASE("a raw ESP image is recognised from its first byte", "[kfw_decode]")
{
    static uint8_t raw[64];

    sink_fresh();
    (void)memset(raw, 0xAAU, sizeof(raw));
    raw[0] = 0xE9U;
    raw[12] = (uint8_t)ESP_CHIP_ID_ESP32P4;     /* chip_id, little-endian */
    raw[13] = 0U;
    raw_first_seg(raw, sizeof(raw));

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, sizeof(raw), NULL, NULL));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(raw, sizeof(raw)));

    /* The sink was opened for the source's own length, since a raw image has
     * no header to state one. */
    TEST_ASSERT_TRUE(sink_saw(SINK_BEGIN));
    TEST_ASSERT_EQUAL_UINT32(sizeof(raw), s_begin_len);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_TRUE(sink_saw(SINK_END));

    /* Every byte reached the sink, the first one included. */
    TEST_ASSERT_EQUAL_UINT32(sizeof(raw), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(raw, s_got, sizeof(raw));
}

/* An image for another chip is refused from its header, before the sink is
 * opened: opening it is what places an app, and placing one may evict
 * others. The C5's slave image, picked from a card by mistake, is the case. */
TEST_CASE("a raw image built for another chip is refused before it is placed",
          "[kfw_decode]")
{
    static uint8_t raw[64];

    sink_fresh();
    (void)memset(raw, 0xAAU, sizeof(raw));
    raw[0] = 0xE9U;
    raw[12] = (uint8_t)ESP_CHIP_ID_ESP32C5;
    raw[13] = 0U;
    raw_first_seg(raw, sizeof(raw));

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, sizeof(raw), NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(raw, sizeof(raw)));
    TEST_ASSERT_FALSE(sink_saw(SINK_BEGIN));
    kfw_abort();

    /* The same image is the C5 target's own, and goes through. */
    sink_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_C5, sizeof(raw), NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(raw, sizeof(raw)));
    TEST_ASSERT_TRUE(sink_saw(SINK_BEGIN));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
}

/* A file cut short is refused from its header too, when the cut falls inside
 * the first segment: the header says how long that segment is, and the source
 * says how long the file is. The verify at the end would say the same, after
 * the apps the image displaced were gone. */
/** @brief Bytes of the two headers a raw image starts with: its own and its first segment's. */
#define RAW_HEADS_LEN  ((uint32_t)(sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t)))

TEST_CASE("a raw image cut inside its first segment is refused before it is placed",
          "[kfw_decode]")
{
    static uint8_t raw[64];

    sink_fresh();
    (void)memset(raw, 0, sizeof(raw));
    raw[0]  = 0xE9U;
    raw[1]  = 1U;                               /* one segment */
    raw[12] = (uint8_t)ESP_CHIP_ID_ESP32P4;
    raw_seg_len(raw, (uint32_t)sizeof(raw) - RAW_HEADS_LEN + 1U);   /* one byte more than the file has */

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, sizeof(raw), NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(raw, sizeof(raw)));
    TEST_ASSERT_FALSE(sink_saw(SINK_BEGIN));
    kfw_abort();

    /* One byte less and the segment fits: the image goes through. */
    sink_fresh();
    raw_seg_len(raw, (uint32_t)sizeof(raw) - RAW_HEADS_LEN);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, sizeof(raw), NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(raw, sizeof(raw)));
    TEST_ASSERT_TRUE(sink_saw(SINK_BEGIN));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    /* A first chunk that ends before the segment's header does says nothing
     * of its length, and is the end's to judge. */
    sink_fresh();
    raw_seg_len(raw, (uint32_t)sizeof(raw) - RAW_HEADS_LEN + 1U);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, sizeof(raw), NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(raw, RAW_HEADS_LEN - 1U));
    TEST_ASSERT_TRUE(sink_saw(SINK_BEGIN));
    kfw_abort();

    /* A source of no stated length cannot be cut short of it. */
    sink_fresh();
    raw_seg_len(raw, 0x00100000U);                                  /* 1 MB */
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(raw, sizeof(raw)));
    TEST_ASSERT_TRUE(sink_saw(SINK_BEGIN));
    kfw_abort();
}

/* A raw image carries no digest, so there is nothing to check at the end -
 * and the decoder must not invent a failure out of that. */
TEST_CASE("a raw image is not held to a digest it does not carry",
          "[kfw_decode]")
{
    static uint8_t raw[16];

    sink_fresh();
    (void)memset(raw, 0x5AU, sizeof(raw));
    raw[0] = 0xE9U;

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, sizeof(raw), NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(raw, sizeof(raw)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_FALSE(sink_saw(SINK_ABORT));
}

TEST_CASE("a container is decoded and delivered whole", "[kfw_decode]")
{
    static uint8_t body[128];
    static uint8_t stream[KFW_HDR_LEN + 128];
    size_t         n;

    sink_fresh();
    for ( unsigned i = 0U; sizeof(body) > i; ++i )
    {
        body[i] = (uint8_t)(i * 7U);
    }
    n = build_stream(stream, body, sizeof(body), false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, n));

    /* The count is read here rather than after the close: it belongs to the
     * open session, and kfw_end() clears it along with everything else. What
     * it counts is the image, not the stream that carried it - so the 72-byte
     * header is not in this number, which is what makes it the right thing to
     * report progress from. */
    TEST_ASSERT_EQUAL_UINT32(sizeof(body), kfw_produced());

    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT32(0U, kfw_produced());   /* the session is over */

    /* The sink was opened for the image's length, not the stream's. */
    TEST_ASSERT_EQUAL_UINT32(sizeof(body), s_begin_len);
    TEST_ASSERT_EQUAL_UINT32(sizeof(body), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(body, s_got, sizeof(body));
    TEST_ASSERT_TRUE(sink_saw(SINK_END));
    TEST_ASSERT_FALSE(sink_saw(SINK_ABORT));
}

/* ---- The header arriving in pieces ----------------------------------------- */

/* Nothing controls how a stream is chopped: a card reads 32 KB at a time, the
 * console arrives 64 bytes at a time, HTTP arrives however the network felt.
 * The header has to reassemble across any of those, and nothing may reach the
 * sink until it is complete and accepted. */
TEST_CASE("a header split one byte at a time still reassembles",
          "[kfw_decode]")
{
    static uint8_t body[32];
    static uint8_t stream[KFW_HDR_LEN + 32];
    size_t         n;

    sink_fresh();
    (void)memset(body, 0x11U, sizeof(body));
    n = build_stream(stream, body, sizeof(body), false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));

    /* All but the last byte of the header. Nothing may reach the sink yet:
     * opening it is what erases the destination, and 71 bytes do not describe
     * anything worth erasing for. */
    for ( size_t i = 0U; (KFW_HDR_LEN - 1U) > i; ++i )
    {
        TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(&stream[i], 1U));
        TEST_ASSERT_FALSE_MESSAGE(sink_saw(SINK_BEGIN),
            "the sink was opened before the header was complete");
    }

    /* The seventy-second byte is what settles it. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(&stream[KFW_HDR_LEN - 1U],
                                            n - (KFW_HDR_LEN - 1U)));
    TEST_ASSERT_TRUE(sink_saw(SINK_BEGIN));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT32(sizeof(body), s_got_n);
}

/* Every split point, not just the interesting-looking ones: the take/room
 * arithmetic that copies into the header buffer is where an off-by-one would
 * live, and it would only show at one particular boundary. */
TEST_CASE("a header split at every boundary reassembles the same",
          "[kfw_decode]")
{
    static uint8_t body[16];
    static uint8_t stream[KFW_HDR_LEN + 16];
    size_t         n;

    (void)memset(body, 0x22U, sizeof(body));

    for ( size_t cut = 1U; KFW_HDR_LEN > cut; ++cut )
    {
        sink_fresh();
        n = build_stream(stream, body, sizeof(body), false);

        TEST_ASSERT_EQUAL_INT(KODE_OK,
            kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
        TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, cut));
        TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(&stream[cut], n - cut));
        TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

        TEST_ASSERT_EQUAL_UINT32(sizeof(body), s_got_n);
        TEST_ASSERT_EQUAL_MEMORY(body, s_got, sizeof(body));
    }
}

/* ---- The gate at the end --------------------------------------------------- */

/* The case this file exists for. The image is written as it arrives, so when
 * the digest does not match there is a wrong image already in the
 * destination - and the only correct move is to tell the sink to abandon it.
 * Calling end() would commit a corrupted image to a slot the board will boot. */
TEST_CASE("an image that fails its digest is abandoned, never committed",
          "[kfw_decode]")
{
    static uint8_t body[64];
    static uint8_t stream[KFW_HDR_LEN + 64];
    size_t         n;

    sink_fresh();
    (void)memset(body, 0x33U, sizeof(body));
    n = build_stream(stream, body, sizeof(body), true);   /* wrong digest */

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, n));

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_end());

    TEST_ASSERT_TRUE_MESSAGE(sink_saw(SINK_ABORT),
        "the destination was left holding a corrupted image");
    TEST_ASSERT_FALSE_MESSAGE(sink_saw(SINK_END),
        "a corrupted image was committed");
}

/* One flipped byte in the payload is the ordinary corruption - a bad sector, a
 * truncated download that still had the right length - and it has to be caught
 * by the digest rather than by luck. */
TEST_CASE("a single flipped payload byte is caught by the digest",
          "[kfw_decode]")
{
    static uint8_t body[64];
    static uint8_t stream[KFW_HDR_LEN + 64];
    size_t         n;

    sink_fresh();
    (void)memset(body, 0x44U, sizeof(body));
    n = build_stream(stream, body, sizeof(body), false);

    stream[KFW_HDR_LEN + 10U] ^= 0x01U;   /* one bit, in the payload */

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_end());

    TEST_ASSERT_TRUE(sink_saw(SINK_ABORT));
    TEST_ASSERT_FALSE(sink_saw(SINK_END));
}

/* A stream that stopped early has the right digest for nothing: the byte
 * count catches it first, and it is caught rather than committed. */
TEST_CASE("a stream that ends early is abandoned", "[kfw_decode]")
{
    static uint8_t body[128];
    static uint8_t stream[KFW_HDR_LEN + 128];
    size_t         n;

    sink_fresh();
    (void)memset(body, 0x55U, sizeof(body));
    n = build_stream(stream, body, sizeof(body), false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));

    /* Everything but the last sixteen bytes. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, n - 16U));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_end());

    TEST_ASSERT_TRUE(sink_saw(SINK_ABORT));
    TEST_ASSERT_FALSE(sink_saw(SINK_END));
}

/* The stream ended inside the header: there is not even a description, let
 * alone an image. */
TEST_CASE("a stream that ends inside the header is an error", "[kfw_decode]")
{
    static uint8_t body[16];
    static uint8_t stream[KFW_HDR_LEN + 16];

    sink_fresh();
    (void)memset(body, 0x66U, sizeof(body));
    (void)build_stream(stream, body, sizeof(body), false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, 40U));

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_end());
    TEST_ASSERT_FALSE(sink_saw(SINK_BEGIN));
}

/* ---- Refusing before a byte is written ------------------------------------- */

/* The command line decides where an image goes; the file only agrees or does
 * not. A container declaring the OS slot when the operator asked for an app
 * must be refused the instant its header completes - before the sink is
 * opened, because opening it is what erases the destination. */
TEST_CASE("a container for another destination is refused before the erase",
          "[kfw_decode]")
{
    static uint8_t body[32];
    static uint8_t stream[KFW_HDR_LEN + 32];
    size_t         n;

    sink_fresh();
    (void)memset(body, 0x77U, sizeof(body));
    n = build_stream(stream, body, sizeof(body), false);   /* declares APP */

    /* The operator asked for the OS slot. */
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_OS, 0U, NULL, NULL));

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(stream, n));

    TEST_ASSERT_FALSE_MESSAGE(sink_saw(SINK_BEGIN),
        "the destination was opened for an image that was never going there");
}

/* A sink that refuses to open kills the session rather than letting the
 * stream run on into nothing. */
TEST_CASE("a destination that will not open ends the session", "[kfw_decode]")
{
    static uint8_t body[32];
    static uint8_t stream[KFW_HDR_LEN + 32];
    size_t         n;

    sink_fresh();
    s_begin_rc = KODE_ERROR;
    (void)memset(body, 0x88U, sizeof(body));
    n = build_stream(stream, body, sizeof(body), false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(stream, n));

    /* And it stays dead: a later chunk is refused rather than acted on. */
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(stream, 8U));
    TEST_ASSERT_FALSE(sink_saw(SINK_WRITE));
}

/* ---- Whose fault: the image or its destination ------------------------------
 * The install record says `corrupt` for an image at fault and `write` for a
 * destination that failed; these two answers are what it reads. */

/** @brief The faults kfw_end() lays at the image's door, by how the stream ends. */
typedef enum {
    END_SHORT = 0,      /**< Short of what the header declared. */
    END_DIGEST,         /**< Whole, with the wrong digest. */
    END_IN_HEADER,      /**< Inside the header. */
    END_UNVERIFIED,     /**< Whole and right, and the destination does not verify it. */
    END_KINDS
} end_fault_t;

/**
 * @brief Run one container to kfw_end() with @p f, and say how it ended.
 * @param f The fault.
 * @return What kfw_end() answered.
 */
static kode_status_t end_with(end_fault_t f)
{
    static uint8_t body[64];
    static uint8_t stream[KFW_HDR_LEN + 64];
    size_t         n;

    sink_fresh();
    (void)memset(body, 0x5AU, sizeof(body));
    n = build_stream(stream, body, sizeof(body), END_DIGEST == f);
    if ( END_SHORT == f )
    {
        n -= 16U;
    }
    else if ( END_IN_HEADER == f )
    {
        n = KFW_HDR_LEN / 2U;
    }
    else if ( END_UNVERIFIED == f )
    {
        s_end_rc = KODE_ERROR;
    }
    else
    {
        /* the wrong digest is in the stream */
    }
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, n));
    return kfw_end();
}

TEST_CASE("an image that ends short, fails its digest, ends in its header or does "
          "not verify where it lies is the image's fault", "[kfw_decode]")
{
    static const char *const names[END_KINDS] = {
        "short", "digest", "in the header", "unverified" };

    for ( end_fault_t f = END_SHORT; END_KINDS > f; ++f )
    {
        TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_ERROR, end_with(f), names[f]);
        TEST_ASSERT_TRUE_MESSAGE(kfw_malformed(), names[f]);
        TEST_ASSERT_FALSE_MESSAGE(kfw_sink_failed(), names[f]);
    }
}

TEST_CASE("a destination that will not open or refuses a write is the destination's "
          "fault, and a full buffer is nobody's", "[kfw_decode]")
{
    static uint8_t body[32];
    static uint8_t stream[KFW_HDR_LEN + 32];
    size_t         n;
    bool           begin_sink;
    bool           begin_image;
    bool           write_sink;
    bool           write_image;
    bool           full_sink;

    (void)memset(body, 0x99U, sizeof(body));
    n = build_stream(stream, body, sizeof(body), false);

    sink_fresh();
    s_begin_rc = KODE_ERROR;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(stream, n));
    begin_sink  = kfw_sink_failed();
    begin_image = kfw_malformed();

    sink_fresh();
    s_write_rc = KODE_ERROR;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(stream, n));
    write_sink  = kfw_sink_failed();
    write_image = kfw_malformed();

    sink_fresh();
    s_write_rc = KODE_NO_RESOURCES;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kfw_feed(stream, n));
    full_sink = kfw_sink_failed();
    sink_fresh();

    TEST_ASSERT_TRUE_MESSAGE(begin_sink, "a refused open was not the destination's");
    TEST_ASSERT_FALSE(begin_image);
    TEST_ASSERT_TRUE_MESSAGE(write_sink, "a refused write was not the destination's");
    TEST_ASSERT_FALSE(write_image);
    TEST_ASSERT_FALSE_MESSAGE(full_sink, "a full buffer was taken for a failure");
}

/* ---- The session's own rules ----------------------------------------------- */

TEST_CASE("a second session is refused while one is open", "[kfw_decode]")
{
    sink_fresh();

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_TRUE(kfw_busy());

    TEST_ASSERT_EQUAL_INT(KODE_DENIED,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_OS, 0U, NULL, NULL));
}

TEST_CASE("feeding with no session open is refused", "[kfw_decode]")
{
    static const uint8_t byte = 0xE9U;

    sink_fresh();
    TEST_ASSERT_FALSE(kfw_busy());

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kfw_feed(&byte, 1U));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kfw_end());
}

/* Abandoning is safe wherever it happens, including before the sink was ever
 * opened - which is the state a transfer refused at the header dies in. */
TEST_CASE("abandoning is safe at any point, and frees the session",
          "[kfw_decode]")
{
    sink_fresh();

    kfw_abort();   /* nothing open at all */

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    kfw_abort();
    TEST_ASSERT_FALSE(kfw_busy());

    /* And the next session starts clean. */
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    kfw_abort();
}

/* AO_AppMgr and AO_Radio share the one decoder, and either one's cleanup may
 * run while the other holds it: an abort on someone else's behalf must leave
 * the open session and its sink alone. */
TEST_CASE("an abort by another owner leaves the session alone",
          "[kfw_decode]")
{
    static int mine;
    static int theirs;

    sink_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, &mine, KFW_TARGET_APP, 0U, NULL, NULL));

    kfw_abort_owned(&theirs);
    TEST_ASSERT_TRUE_MESSAGE(kfw_busy(), "another owner ended this session");
    TEST_ASSERT_FALSE(sink_saw(SINK_ABORT));

    kfw_abort_owned(&mine);
    TEST_ASSERT_FALSE(kfw_busy());
    TEST_ASSERT_TRUE(sink_saw(SINK_ABORT));

    kfw_abort_owned(&mine);   /* nothing open: a no-op */
    TEST_ASSERT_FALSE(kfw_busy());
}

TEST_CASE("a session with no sink is refused", "[kfw_decode]")
{
    sink_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED,
        kfw_begin(NULL, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_FALSE(kfw_busy());
}

/* Feeding nothing is not an error - a source that returns zero bytes is
 * waiting, not finished. */
TEST_CASE("a chunk of no bytes is accepted and changes nothing",
          "[kfw_decode]")
{
    sink_fresh();

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(NULL, 0U));
    TEST_ASSERT_EQUAL_UINT(0U, s_log_n);

    kfw_abort();
}

/* ---- The app-data block ----------------------------------------------------
 * A container for an app may carry app.json and an icon between its header
 * and its payload. The decoder checks the block, keeps it in PSRAM and hands
 * it to the session's owner after kfw_end(); it never acts on it. A block that
 * fails a check is dropped and the image installs as if it had none.
 */

#define AD_BODY_LEN   128U
#define AD_STREAM_MAX (KFW_HDR_LEN + KFW_AD_HDR_LEN + KFW_AD_JSON_MAX + KFW_AD_ICON_LEN + AD_BODY_LEN)
#define AD_ICON_FILL  0x5AU
#define AD_JSON       "{\"kode\":\"1\",\"name\":\"Demo\"}"

static uint8_t s_ad_stream[AD_STREAM_MAX];
static uint8_t s_ad_body[AD_BODY_LEN];
static uint8_t s_ad_icon[KFW_AD_ICON_LEN];

/**
 * @brief Build a container for an app with an app-data block before the payload.
 * @param out       Receives header + block + body.
 * @param body      The image bytes.
 * @param len       How many.
 * @param json      The block's app.json bytes.
 * @param json_len  How many.
 * @param icon      The block's icon bytes, or NULL.
 * @param icon_len  How many.
 * @param bad_crc   When true, seal a block CRC that does not match.
 * @return Total stream length.
 */
static size_t build_stream_ad(uint8_t *out, const uint8_t *body, uint32_t len,
                              const char *json, uint16_t json_len,
                              const uint8_t *icon, uint16_t icon_len,
                              bool bad_crc)
{
    kfw_hdr_t    h;
    kfw_ad_hdr_t ad;
    size_t       at = KFW_HDR_LEN;

    (void)memset(&h, 0, sizeof(h));
    h.magic       = KFW_MAGIC;
    h.hdr_version = 1U;
    h.hdr_len     = KFW_HDR_LEN;
    h.target      = (uint8_t)KFW_TARGET_APP;
    h.comp        = (uint8_t)KFW_COMP_NONE;
    h.flags       = KFW_FLAG_APPDATA;
    h.payload_len = len;
    h.image_len   = len;
    (void)snprintf(h.name, sizeof(h.name), "%s", "demo");
    kfw_sha256(body, len, h.sha256);
    h.crc = kfw_crc32(&h, HDR_CRC_LEN);
    (void)memcpy(out, &h, sizeof(h));

    (void)memset(&ad, 0, sizeof(ad));
    ad.magic    = KFW_AD_MAGIC;
    ad.json_len = json_len;
    ad.icon_len = icon_len;

    /* The CRC runs over json then icon, so lay them down first. */
    (void)memcpy(&out[at + KFW_AD_HDR_LEN], json, json_len);
    if ( 0U < icon_len )
    {
        (void)memcpy(&out[at + KFW_AD_HDR_LEN + json_len], icon, icon_len);
    }
    ad.crc = kfw_crc32(&out[at + KFW_AD_HDR_LEN], (size_t)json_len + icon_len);
    if ( bad_crc )
    {
        ad.crc ^= 1U;
    }
    (void)memcpy(&out[at], &ad, sizeof(ad));
    at += KFW_AD_HDR_LEN + json_len + icon_len;

    (void)memcpy(&out[at], body, len);
    return at + len;
}

/** @brief Fresh sink, fresh PSRAM counters, a body and an icon to carry. */
static void ad_fresh(void)
{
    sink_fresh();
    fake_psram_reset();
    for ( unsigned i = 0U; sizeof(s_ad_body) > i; ++i )
    {
        s_ad_body[i] = (uint8_t)(i * 5U);
    }
    (void)memset(s_ad_icon, AD_ICON_FILL, sizeof(s_ad_icon));
}

/** @brief Assert @p ad carries exactly the demo block, then release it. */
static void ad_expect_demo(kfw_appdata_t *ad, uint16_t icon_len)
{
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BLOCK, (int)ad->kind);
    TEST_ASSERT_NOT_NULL(ad->buf);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)strlen(AD_JSON), ad->json_len);
    TEST_ASSERT_EQUAL_UINT16(icon_len, ad->icon_len);
    TEST_ASSERT_EQUAL_MEMORY(AD_JSON, ad->buf, ad->json_len);
    if ( 0U < icon_len )
    {
        TEST_ASSERT_EQUAL_MEMORY(s_ad_icon, &ad->buf[ad->json_len], icon_len);
    }
    kfw_appdata_release(ad);
    TEST_ASSERT_NULL(ad->buf);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

/** @brief Assert the session handed over nothing, and nothing is held. */
static void ad_expect_none(void)
{
    kfw_appdata_t ad;

    kfw_appdata_take(&ad);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_NONE, (int)ad.kind);
    TEST_ASSERT_NULL(ad.buf);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

/** @brief Assert the session dropped its block: nothing to take, and the folder is not its to touch. */
static void ad_expect_dropped(void)
{
    kfw_appdata_t ad;

    kfw_appdata_take(&ad);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)KFW_AD_DROPPED, (int)ad.kind,
        "a dropped block was reported as no block, and the folder would go");
    TEST_ASSERT_NULL(ad.buf);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

TEST_CASE("a container with a block installs and hands the block over",
          "[kfw_decode]")
{
    kfw_appdata_t ad;
    size_t        n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));
    TEST_ASSERT_TRUE(sink_saw(SINK_END));

    kfw_appdata_take(&ad);
    ad_expect_demo(&ad, (uint16_t)KFW_AD_ICON_LEN);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BLOCK, (int)ad.kind);   /* kind stays */
}

TEST_CASE("a container with a 64 px icon in its block hands it over as it is",
          "[kfw_decode]")
{
    kfw_appdata_t ad;
    size_t        n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN_HALF, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    kfw_appdata_take(&ad);
    ad_expect_demo(&ad, (uint16_t)KFW_AD_ICON_LEN_HALF);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BLOCK, (int)ad.kind);
}

TEST_CASE("the block arrives one byte at a time", "[kfw_decode]")
{
    kfw_appdata_t ad;
    size_t        n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    for ( size_t i = 0U; i < n; ++i )
    {
        TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(&s_ad_stream[i], 1U));
    }
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));
    kfw_appdata_take(&ad);
    ad_expect_demo(&ad, (uint16_t)KFW_AD_ICON_LEN);
}

TEST_CASE("a block without an icon", "[kfw_decode]")
{
    kfw_appdata_t ad;
    size_t        n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), NULL, 0U, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    kfw_appdata_take(&ad);
    TEST_ASSERT_EQUAL_UINT16(0U, ad.icon_len);
    ad_expect_demo(&ad, 0U);
}

TEST_CASE("a block with a bad crc is dropped and the image still installs",
          "[kfw_decode]")
{
    size_t n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, true);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));
    ad_expect_dropped();
}

TEST_CASE("a block whose json is not kode 1 is dropped", "[kfw_decode]")
{
    static const char json[] = "{\"kode\":\"2\"}";
    size_t            n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), json,
                        (uint16_t)strlen(json), NULL, 0U, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    ad_expect_dropped();
}

/* The size is read before anything is allocated, and a block that cannot be
 * believed is stepped over by the length it states, not read. */
TEST_CASE("a block with icon_len 100 is dropped without allocating",
          "[kfw_decode]")
{
    static const uint8_t icon[100] = { 0U };
    size_t               n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), icon, (uint16_t)sizeof(icon),
                        false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_alloc_count());
    ad_expect_dropped();
}

TEST_CASE("a block with an icon between the two sizes is dropped without allocating",
          "[kfw_decode]")
{
    static const uint8_t icon[KFW_AD_ICON_LEN_HALF + 1U] = { 0U };
    size_t               n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), icon, (uint16_t)sizeof(icon),
                        false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_alloc_count());
    ad_expect_dropped();
}

TEST_CASE("a block that cannot get PSRAM is dropped and the image installs",
          "[kfw_decode]")
{
    size_t n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, false);

    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));
    ad_expect_dropped();
}

TEST_CASE("a block that does not start with its magic ends the transfer",
          "[kfw_decode]")
{
    size_t n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), NULL, 0U, false);
    s_ad_stream[KFW_HDR_LEN] ^= 0xFFU;      /* the block's first byte */

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kfw_end());
    ad_expect_none();
}

TEST_CASE("a container without the flag reports none", "[kfw_decode]")
{
    static uint8_t stream[KFW_HDR_LEN + AD_BODY_LEN];
    size_t         n;

    ad_fresh();
    n = build_stream(stream, s_ad_body, sizeof(s_ad_body), false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    ad_expect_none();
}

TEST_CASE("a raw image reports raw", "[kfw_decode]")
{
    static uint8_t raw[64];
    kfw_appdata_t  ad;

    ad_fresh();
    (void)memset(raw, 0x5AU, sizeof(raw));
    raw[0]  = 0xE9U;
    raw[12] = (uint8_t)ESP_CHIP_ID_ESP32P4;     /* chip_id, little-endian */
    raw[13] = 0U;
    raw_first_seg(raw, sizeof(raw));

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, sizeof(raw), NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(raw, sizeof(raw)));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    kfw_appdata_take(&ad);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_RAW, (int)ad.kind);
    TEST_ASSERT_NULL(ad.buf);
}

TEST_CASE("a failed digest leaves nothing to take", "[kfw_decode]")
{
    size_t n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, false);
    s_ad_stream[n - 1U] ^= 0xFFU;           /* the image no longer matches */

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kfw_end());
    ad_expect_none();
}

TEST_CASE("an abandoned session leaves nothing to take", "[kfw_decode]")
{
    size_t n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n / 2U));
    kfw_abort();
    ad_expect_none();
}

TEST_CASE("a stream that ends inside the block is refused", "[kfw_decode]")
{
    size_t n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), NULL, 0U, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, KFW_HDR_LEN + 20U));
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kfw_end());
    (void)n;
    ad_expect_none();
}

TEST_CASE("kfw_begin frees a block nobody took", "[kfw_decode]")
{
    static uint8_t stream[KFW_HDR_LEN + AD_BODY_LEN];
    size_t         n;

    ad_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, false);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_free_count());   /* still held */

    /* A second session, with no block: the first one's is freed at begin. */
    n = build_stream(stream, s_ad_body, sizeof(s_ad_body), false);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, NULL, NULL));
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_feed(stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    ad_expect_none();
}

/* ---- The block's own check, with no session ---------------------------------- */

/** @brief Lay a block's header and body for kfw_ad_check(). */
static void ad_block(kfw_ad_hdr_t *h, uint8_t *body, const char *json,
                     uint16_t json_len, uint16_t icon_len)
{
    (void)memset(body, AD_ICON_FILL, (size_t)json_len + icon_len);
    (void)memcpy(body, json, json_len);
    h->magic    = KFW_AD_MAGIC;
    h->json_len = json_len;
    h->icon_len = icon_len;
    h->crc      = kfw_crc32(body, (size_t)json_len + icon_len);
}

TEST_CASE("kfw_ad_check judges a block with no session", "[kfw_decode]")
{
    static uint8_t body[KFW_AD_JSON_MAX + KFW_AD_ICON_LEN];
    uint16_t const jl = (uint16_t)strlen(AD_JSON);
    kfw_ad_hdr_t   h;

    ad_block(&h, body, AD_JSON, jl, (uint16_t)KFW_AD_ICON_LEN);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_OK, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, (uint16_t)KFW_AD_ICON_LEN_HALF);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_OK, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_OK, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    h.magic ^= 1U;
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_MAGIC, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    h.json_len = 0U;
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_SIZE, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    h.json_len = (uint16_t)(KFW_AD_JSON_MAX + 1U);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_SIZE, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    h.icon_len = 1U;
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_SIZE, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    h.icon_len = (uint16_t)(KFW_AD_ICON_LEN_HALF + 1U);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_SIZE, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    h.icon_len = (uint16_t)(KFW_AD_ICON_LEN - 1U);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_SIZE, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, AD_JSON, jl, 0U);
    h.crc ^= 1U;
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_CRC, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, "{\"kode\":", 8U, 0U);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_SYNTAX, (int)kfw_ad_check(&h, body));

    ad_block(&h, body, "{\"kode\":\"2\"}", 12U, 0U);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BAD_REVISION, (int)kfw_ad_check(&h, body));
}

TEST_CASE("every block status has a name", "[kfw_decode]")
{
    TEST_ASSERT_EQUAL_STRING("ok",       kfw_ad_status_name(KFW_AD_OK));
    TEST_ASSERT_EQUAL_STRING("magic",    kfw_ad_status_name(KFW_AD_BAD_MAGIC));
    TEST_ASSERT_EQUAL_STRING("size",     kfw_ad_status_name(KFW_AD_BAD_SIZE));
    TEST_ASSERT_EQUAL_STRING("crc",      kfw_ad_status_name(KFW_AD_BAD_CRC));
    TEST_ASSERT_EQUAL_STRING("syntax",   kfw_ad_status_name(KFW_AD_BAD_SYNTAX));
    TEST_ASSERT_EQUAL_STRING("revision", kfw_ad_status_name(KFW_AD_BAD_REVISION));
}

/* ---- The files block -------------------------------------------------------
 * With KFW_FLAG_FILES a container for an app carries the files of its data/
 * folder right after its header, before any app-data block and the payload.
 * The decoder judges the block's header and tells the owner at once, so the
 * owner hears within the stream's first 88 bytes; the table is judged when it
 * is in, and the block is kept whole in PSRAM for the owner after kfw_end().
 * A block it cannot believe ends the session.
 */

#define FL_DATA_MAX    256U    /**< Bytes of file data the cases' blocks carry at most. */
#define FL_STREAM_MAX  (AD_STREAM_MAX + KFW_FL_HDR_LEN \
                        + (KFW_FL_ENTRY_LEN * KFW_FL_FILES_MAX) + FL_DATA_MAX)
#define FL_AT          KFW_HDR_LEN   /**< Where the files block starts: right after the header. */
#define FL_CB_AT       (KFW_HDR_LEN + KFW_FL_HDR_LEN)   /**< Stream bytes in when the callback fires. */

/** @brief One file a case packs. */
typedef struct {
    const char    *name;   /**< Written into the 40-byte field as it is. */
    const uint8_t *data;   /**< Its bytes. */
    uint32_t       len;    /**< How many. */
} fl_file_t;

static uint8_t s_fl_stream[FL_STREAM_MAX];

static const uint8_t FL_A[] = { 'a', 'l', 'p', 'h', 'a' };
static const uint8_t FL_B[] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U };
static const uint8_t FL_C[] = { 0xC0U, 0xFFU, 0xEEU };

/** @brief Three files, one in a subfolder: the block the good cases carry. */
static const fl_file_t FL_THREE[] = {
    { "config.txt",     FL_A, (uint32_t)sizeof(FL_A) },
    { "levels/one.bin", FL_B, (uint32_t)sizeof(FL_B) },
    { "z.dat",          FL_C, (uint32_t)sizeof(FL_C) },
};
#define FL_THREE_N     3U
#define FL_THREE_DATA  ((uint32_t)(sizeof(FL_A) + sizeof(FL_B) + sizeof(FL_C)))
#define FL_THREE_TOTAL (KFW_FL_HDR_LEN + (KFW_FL_ENTRY_LEN * FL_THREE_N) + FL_THREE_DATA)

/* What the header callback was told, and when. */
static unsigned      s_cb_n;          /**< Times it fired. */
static uint32_t      s_cb_img;        /**< img_len. */
static uint32_t      s_cb_files_len;  /**< files_len. */
static uint8_t       s_cb_count;      /**< files_count. */
static kfw_fl_dest_t s_cb_dest;       /**< dest. */
static unsigned      s_cb_sink_calls; /**< Sink calls made before it fired. */
static size_t        s_cb_fed;        /**< Stream bytes fed when it fired. */
static size_t        s_fed;           /**< Stream bytes fed so far, kept by the case. */

static kode_status_t on_hdr_rec(void *ctx, uint32_t img_len, const char *name,
                                uint32_t files_len, uint8_t files_count,
                                kfw_fl_dest_t dest)
{
    (void)ctx;
    (void)name;
    ++s_cb_n;
    s_cb_img        = img_len;
    s_cb_files_len  = files_len;
    s_cb_count      = files_count;
    s_cb_dest       = dest;
    s_cb_sink_calls = s_log_n;
    s_cb_fed        = s_fed;
    return KODE_OK;
}

/** @brief Fresh sink, PSRAM counters and callback record. */
static void fl_fresh(void)
{
    ad_fresh();
    s_cb_n          = 0U;
    s_cb_img        = 0U;
    s_cb_files_len  = 0xFFFFFFFFU;
    s_cb_count      = 0xFFU;
    s_cb_dest       = KFW_FL_DEST_COUNT;
    s_cb_sink_calls = 0U;
    s_cb_fed        = 0U;
    s_fed           = 0U;
}

/**
 * @brief Build a container for an app: header, files block, app-data block
 *        when asked for, payload.
 * @param out     Receives the stream.
 * @param body    The image bytes.
 * @param len     How many.
 * @param with_ad Put an app-data block (AD_JSON, no icon) after the files.
 * @param dest    The block's dest byte.
 * @param files   The files, in table order; names are not judged here.
 * @param count   How many.
 * @return Total stream length.
 */
static size_t build_stream_fl(uint8_t *out, const uint8_t *body, uint32_t len,
                              bool with_ad, uint8_t dest,
                              const fl_file_t *files, uint8_t count)
{
    kfw_hdr_t      h;
    kfw_fl_hdr_t   fh;
    size_t const   table = FL_AT + KFW_FL_HDR_LEN;
    size_t         data  = table + ((size_t)KFW_FL_ENTRY_LEN * count);

    (void)memset(&h, 0, sizeof(h));
    h.magic       = KFW_MAGIC;
    h.hdr_version = 1U;
    h.hdr_len     = KFW_HDR_LEN;
    h.target      = (uint8_t)KFW_TARGET_APP;
    h.comp        = (uint8_t)KFW_COMP_NONE;
    h.flags       = KFW_FLAG_FILES;
    if ( with_ad )
    {
        h.flags = (uint16_t)(KFW_FLAG_APPDATA | KFW_FLAG_FILES);
    }
    h.payload_len = len;
    h.image_len   = len;
    (void)snprintf(h.name, sizeof(h.name), "%s", "demo");
    kfw_sha256(body, len, h.sha256);
    h.crc = kfw_crc32(&h, HDR_CRC_LEN);
    (void)memcpy(out, &h, sizeof(h));

    for ( uint8_t i = 0U; count > i; ++i )
    {
        kfw_fl_entry_t e;

        (void)memset(&e, 0, sizeof(e));
        (void)memcpy(e.name, files[i].name,
                     strnlen(files[i].name, sizeof(e.name)));
        e.len = files[i].len;
        e.crc = kfw_crc32(files[i].data, files[i].len);
        (void)memcpy(&out[table + ((size_t)KFW_FL_ENTRY_LEN * i)], &e, sizeof(e));
        (void)memcpy(&out[data], files[i].data, files[i].len);
        data += files[i].len;
    }

    (void)memset(&fh, 0, sizeof(fh));
    fh.magic     = KFW_FL_MAGIC;
    fh.dest      = dest;
    fh.count     = count;
    fh.total_len = (uint32_t)(data - FL_AT);
    fh.crc       = kfw_crc32(&out[table], (size_t)KFW_FL_ENTRY_LEN * count);
    (void)memcpy(&out[FL_AT], &fh, sizeof(fh));

    if ( with_ad )
    {
        kfw_ad_hdr_t   ad;
        uint16_t const jl = (uint16_t)strlen(AD_JSON);

        (void)memcpy(&out[data + KFW_AD_HDR_LEN], AD_JSON, jl);
        (void)memset(&ad, 0, sizeof(ad));
        ad.magic    = KFW_AD_MAGIC;
        ad.json_len = jl;
        ad.icon_len = 0U;
        ad.crc      = kfw_crc32(&out[data + KFW_AD_HDR_LEN], jl);
        (void)memcpy(&out[data], &ad, sizeof(ad));
        data += KFW_AD_HDR_LEN + jl;
    }

    (void)memcpy(&out[data], body, len);
    return data + len;
}

/** @brief Re-seal the table CRC of a block a case changed. */
static void fl_reseal(uint8_t *out)
{
    kfw_fl_hdr_t fh;

    (void)memcpy(&fh, &out[FL_AT], sizeof(fh));
    fh.crc = kfw_crc32(&out[FL_AT + KFW_FL_HDR_LEN],
                       (size_t)KFW_FL_ENTRY_LEN * fh.count);
    (void)memcpy(&out[FL_AT], &fh, sizeof(fh));
}

/** @brief Feed @p n bytes of @p s one at a time, keeping s_fed. */
static kode_status_t fl_feed_bytes(const uint8_t *s, size_t n)
{
    kode_status_t rc = KODE_OK;

    for ( size_t i = 0U; (n > i) && (KODE_OK == rc); ++i )
    {
        ++s_fed;                 /* the byte the callback may fire on counts */
        rc = kfw_feed(&s[i], 1U);
    }
    return rc;
}

/** @brief Assert the session handed over no files, and nothing is held. */
static void fl_expect_none(void)
{
    kfw_files_t fl;

    kfw_files_take(&fl);
    TEST_ASSERT_NULL(fl.buf);
    TEST_ASSERT_EQUAL_UINT32(0U, fl.len);
    TEST_ASSERT_EQUAL_UINT8(0U, fl.count);
    TEST_ASSERT_EQUAL_UINT(fake_psram_alloc_count(), fake_psram_free_count());
}

/** @brief Run a whole stream through a session; return what kfw_feed() said. */
static kode_status_t fl_run(const uint8_t *s, size_t n)
{
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, on_hdr_rec, NULL));
    s_fed = n;
    return kfw_feed(s, n);
}

TEST_CASE("a files block is taken whole and the image still decodes",
          "[kfw_decode]")
{
    kfw_files_t fl;
    size_t      n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_SD, FL_THREE, FL_THREE_N);

    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(s_fl_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_got_n);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));
    TEST_ASSERT_TRUE(sink_saw(SINK_END));

    kfw_files_take(&fl);
    TEST_ASSERT_NOT_NULL(fl.buf);
    TEST_ASSERT_EQUAL_UINT32(FL_THREE_TOTAL - KFW_FL_HDR_LEN, fl.len);
    TEST_ASSERT_EQUAL_UINT8(FL_THREE_N, fl.count);
    TEST_ASSERT_EQUAL_INT((int)KFW_FL_DEST_SD, (int)fl.dest);
    for ( uint8_t i = 0U; FL_THREE_N > i; ++i )
    {
        const kfw_fl_entry_t *const e = kfw_files_entry(&fl, i);
        TEST_ASSERT_NOT_NULL(e);
        TEST_ASSERT_EQUAL_STRING(FL_THREE[i].name, e->name);
        TEST_ASSERT_EQUAL_UINT32(FL_THREE[i].len, e->len);
        TEST_ASSERT_EQUAL_HEX32(kfw_crc32(FL_THREE[i].data, FL_THREE[i].len),
                                e->crc);
        TEST_ASSERT_EQUAL_MEMORY(FL_THREE[i].data, kfw_files_bytes(&fl, i),
                                 FL_THREE[i].len);
    }
    TEST_ASSERT_NULL(kfw_files_entry(&fl, FL_THREE_N));
    TEST_ASSERT_NULL(kfw_files_bytes(&fl, FL_THREE_N));

    kfw_files_release(&fl);
    TEST_ASSERT_NULL(fl.buf);
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    fl_expect_none();     /* taken once: a second take gets nothing */
}

TEST_CASE("the callback gets the block's length, count and destination",
          "[kfw_decode]")
{
    static uint8_t stream[KFW_HDR_LEN + AD_BODY_LEN];
    size_t         n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_FS, FL_THREE, FL_THREE_N);
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(s_fl_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT(1U, s_cb_n);
    TEST_ASSERT_EQUAL_UINT32(sizeof(s_ad_body), s_cb_img);
    TEST_ASSERT_EQUAL_UINT32(FL_THREE_TOTAL, s_cb_files_len);
    TEST_ASSERT_EQUAL_UINT8(FL_THREE_N, s_cb_count);
    TEST_ASSERT_EQUAL_INT((int)KFW_FL_DEST_FS, (int)s_cb_dest);

    /* With no block: no length, no files, automatic. */
    fl_fresh();
    n = build_stream(stream, s_ad_body, sizeof(s_ad_body), false);
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT(1U, s_cb_n);
    TEST_ASSERT_EQUAL_UINT32(0U, s_cb_files_len);
    TEST_ASSERT_EQUAL_UINT8(0U, s_cb_count);
    TEST_ASSERT_EQUAL_INT((int)KFW_FL_DEST_AUTO, (int)s_cb_dest);
    fl_expect_none();
}

TEST_CASE("the callback fires after the files header and before the table",
          "[kfw_decode]")
{
    kfw_files_t fl;
    size_t      n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, on_hdr_rec, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_feed_bytes(s_fl_stream, FL_CB_AT - 1U));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, s_cb_n, "fired before the files header was in");
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_feed_bytes(&s_fl_stream[s_fed], 1U));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, s_cb_n, "did not fire on the files header's last byte");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, s_cb_sink_calls,
                                   "the sink was called before the callback");
    TEST_ASSERT_TRUE(sink_saw(SINK_BEGIN));
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_feed_bytes(&s_fl_stream[s_fed], n - s_fed));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());

    TEST_ASSERT_EQUAL_UINT(1U, s_cb_n);
    TEST_ASSERT_EQUAL_UINT(FL_CB_AT, s_cb_fed);
    TEST_ASSERT_EQUAL_INT((int)SINK_BEGIN, (int)s_log[0]);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));

    kfw_files_take(&fl);
    TEST_ASSERT_EQUAL_MEMORY(FL_C, kfw_files_bytes(&fl, 2U), sizeof(FL_C));
    kfw_files_release(&fl);
}

/** @brief When a broken block is found: at its header, or at its table after the callback. */
typedef enum { FL_BAD_AT_HDR, FL_BAD_AT_TABLE } fl_bad_at_t;

/**
 * @brief Run a broken stream: the feed ends the session as malformed, the
 *        owner's abort aborts the sink, and nothing is held.
 * @param n     The stream's length.
 * @param at    Where the block is found broken.
 * @param what  The case's name, for the messages.
 */
static void fl_expect_malformed(size_t n, fl_bad_at_t at, const char *what)
{
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_ERROR, fl_run(s_fl_stream, n), what);
    TEST_ASSERT_TRUE_MESSAGE(kfw_malformed(), what);
    if ( FL_BAD_AT_HDR == at )
    {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, s_cb_n, what);
        TEST_ASSERT_FALSE_MESSAGE(sink_saw(SINK_BEGIN), what);
    }
    else
    {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, s_cb_n, what);
        TEST_ASSERT_TRUE_MESSAGE(sink_saw(SINK_BEGIN), what);
    }
    TEST_ASSERT_FALSE_MESSAGE(sink_saw(SINK_WRITE), what);
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_ERROR, kfw_feed(s_ad_body, 1U), what);
    kfw_abort();                               /* what an owner does with a refused feed */
    TEST_ASSERT_TRUE_MESSAGE(sink_saw(SINK_ABORT), what);
    TEST_ASSERT_FALSE(kfw_busy());
    fl_expect_none();
}

TEST_CASE("a bad table CRC after the callback ends the session and aborts the sink",
          "[kfw_decode]")
{
    size_t n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    s_fl_stream[FL_AT + KFW_FL_HDR_LEN + 2U] ^= 0x01U;   /* a name byte */
    fl_expect_malformed(n, FL_BAD_AT_TABLE, "table crc");
}

TEST_CASE("a count over 64 ends the session", "[kfw_decode]")
{
    size_t n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    s_fl_stream[FL_AT + KFW_FL_OFS_COUNT] = (uint8_t)(KFW_FL_FILES_MAX + 1U);
    fl_expect_malformed(n, FL_BAD_AT_HDR, "count 65");
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_alloc_count());

    /* And none at all is no block. */
    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    s_fl_stream[FL_AT + KFW_FL_OFS_COUNT] = 0U;
    fl_expect_malformed(n, FL_BAD_AT_HDR, "count 0");
}

TEST_CASE("a total over 4 MiB ends the session", "[kfw_decode]")
{
    uint32_t const big = KFW_FL_BYTES_MAX + 1U;
    size_t         n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    (void)memcpy(&s_fl_stream[FL_AT + KFW_FL_OFS_TOTAL], &big, sizeof(big));
    fl_expect_malformed(n, FL_BAD_AT_HDR, "total");
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_alloc_count());
}

TEST_CASE("a bad magic, destination or reserved field ends the session at the header",
          "[kfw_decode]")
{
    size_t n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_COUNT, FL_THREE, FL_THREE_N);
    fl_expect_malformed(n, FL_BAD_AT_HDR, "dest");

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    s_fl_stream[FL_AT + KFW_FL_OFS_RESERVED] = 1U;
    fl_expect_malformed(n, FL_BAD_AT_HDR, "reserved");

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    s_fl_stream[FL_AT + KFW_FL_OFS_MAGIC] ^= 0xFFU;
    fl_expect_malformed(n, FL_BAD_AT_HDR, "magic");
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_alloc_count());
}

TEST_CASE("a name with no NUL, a leading slash, a .. part or two slashes ends the session",
          "[kfw_decode]")
{
    static const char *const bad[] = {
        "0123456789012345678901234567890123456789",   /* 40 bytes, no NUL */
        "/abs.txt",
        "../up.txt",
        "a/../b.txt",
        "a/b/c.txt",
        "a//b.txt",
        "dir/",
        "./a.txt",
        "a\\b.txt",
        "",
        "01234567890123456789012345678901234",        /* KFW_FL_NAME_MAX + 1 */
    };

    for ( size_t k = 0U; (sizeof(bad) / sizeof(bad[0])) > k; ++k )
    {
        fl_file_t files[FL_THREE_N];
        size_t    n;

        (void)memcpy(files, FL_THREE, sizeof(files));
        files[1].name = bad[k];
        fl_fresh();
        n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                            (uint8_t)KFW_FL_DEST_AUTO, files, FL_THREE_N);
        fl_expect_malformed(n, FL_BAD_AT_TABLE, bad[k]);
    }

    /* The longest name that fits is taken. */
    {
        static const char longest[] = "0123456789012345678901234567890123";
        fl_file_t   files[FL_THREE_N];
        kfw_files_t fl;
        size_t      n;

        TEST_ASSERT_EQUAL_UINT(KFW_FL_NAME_MAX, strlen(longest));
        (void)memcpy(files, FL_THREE, sizeof(files));
        files[1].name = longest;
        fl_fresh();
        n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                            (uint8_t)KFW_FL_DEST_AUTO, files, FL_THREE_N);
        TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(s_fl_stream, n));
        TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
        kfw_files_take(&fl);
        TEST_ASSERT_EQUAL_STRING(longest, kfw_files_entry(&fl, 1U)->name);
        kfw_files_release(&fl);
    }
}

TEST_CASE("lengths that do not add up to the total end the session",
          "[kfw_decode]")
{
    kfw_fl_entry_t e;
    size_t const   ent = FL_AT + KFW_FL_HDR_LEN + KFW_FL_ENTRY_LEN;
    size_t         n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    (void)memcpy(&e, &s_fl_stream[ent], sizeof(e));
    e.len += 1U;
    (void)memcpy(&s_fl_stream[ent], &e, sizeof(e));
    fl_reseal(s_fl_stream);
    fl_expect_malformed(n, FL_BAD_AT_TABLE, "one byte more");

    /* A total shorter than the table itself is refused at the header. */
    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    {
        uint32_t const short_total = KFW_FL_HDR_LEN + KFW_FL_ENTRY_LEN;
        (void)memcpy(&s_fl_stream[FL_AT + KFW_FL_OFS_TOTAL], &short_total,
                     sizeof(short_total));
    }
    fl_expect_malformed(n, FL_BAD_AT_HDR, "total under the table");
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_alloc_count());
}

TEST_CASE("a stream that ends inside the table or inside a file is refused by "
          "kfw_end and frees the buffer", "[kfw_decode]")
{
    size_t const in_table = FL_AT + KFW_FL_HDR_LEN + 10U;
    size_t const in_file  = FL_AT + KFW_FL_HDR_LEN
                          + (KFW_FL_ENTRY_LEN * FL_THREE_N) + 7U;

    fl_fresh();
    (void)build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                          (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(s_fl_stream, in_table));
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kfw_end());
    TEST_ASSERT_TRUE(kfw_malformed());
    TEST_ASSERT_TRUE(sink_saw(SINK_ABORT));
    fl_expect_none();

    fl_fresh();
    (void)build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                          (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(s_fl_stream, in_file));
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kfw_end());
    TEST_ASSERT_TRUE(kfw_malformed());
    TEST_ASSERT_TRUE(sink_saw(SINK_ABORT));
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    fl_expect_none();
}

/* Inside the block's 16-byte header the sink has not been begun yet: there is
 * nothing to abort, only a malformed stream. */
TEST_CASE("a stream that ends inside the files header is malformed and aborts no sink",
          "[kfw_decode]")
{
    for ( size_t n = FL_AT; FL_CB_AT > n; ++n )
    {
        fl_fresh();
        (void)build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                              (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
        TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(s_fl_stream, n));
        TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_end());
        TEST_ASSERT_TRUE(kfw_malformed());
        TEST_ASSERT_EQUAL_UINT(0U, s_cb_n);
        TEST_ASSERT_FALSE(sink_saw(SINK_BEGIN));
        TEST_ASSERT_FALSE(sink_saw(SINK_ABORT));
        TEST_ASSERT_EQUAL_UINT(0U, fake_psram_alloc_count());
        fl_expect_none();
    }
}

TEST_CASE("a refused PSRAM allocation ends the session with KODE_NO_RESOURCES",
          "[kfw_decode]")
{
    size_t n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    fake_psram_refuse(1U);
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, fl_run(s_fl_stream, n));
    TEST_ASSERT_EQUAL_UINT(0U, s_cb_n);
    TEST_ASSERT_FALSE(sink_saw(SINK_BEGIN));
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, kfw_feed(s_ad_body, 1U));   /* the session is over */
    TEST_ASSERT_NOT_EQUAL(KODE_OK, kfw_end());
    fl_expect_none();
}

TEST_CASE("a block nobody took is freed by the next kfw_begin", "[kfw_decode]")
{
    static uint8_t stream[KFW_HDR_LEN + AD_BODY_LEN];
    size_t         n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), false,
                        (uint8_t)KFW_FL_DEST_AUTO, FL_THREE, FL_THREE_N);
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(s_fl_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(0U, fake_psram_free_count());   /* still held */

    n = build_stream(stream, s_ad_body, sizeof(s_ad_body), false);
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_run(stream, n));
    TEST_ASSERT_EQUAL_UINT(1U, fake_psram_free_count());
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    fl_expect_none();
}

TEST_CASE("app data and files together are both taken", "[kfw_decode]")
{
    kfw_appdata_t ad;
    kfw_files_t   fl;
    size_t        n;

    fl_fresh();
    n = build_stream_fl(s_fl_stream, s_ad_body, sizeof(s_ad_body), true,
                        (uint8_t)KFW_FL_DEST_SD, FL_THREE, FL_THREE_N);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, on_hdr_rec, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_feed_bytes(s_fl_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT(1U, s_cb_n);
    TEST_ASSERT_EQUAL_UINT(FL_CB_AT, s_cb_fed);
    TEST_ASSERT_EQUAL_UINT32(FL_THREE_TOTAL, s_cb_files_len);
    TEST_ASSERT_EQUAL_MEMORY(s_ad_body, s_got, sizeof(s_ad_body));

    kfw_appdata_take(&ad);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BLOCK, (int)ad.kind);
    TEST_ASSERT_EQUAL_MEMORY(AD_JSON, ad.buf, ad.json_len);
    kfw_appdata_release(&ad);

    kfw_files_take(&fl);
    TEST_ASSERT_EQUAL_UINT8(FL_THREE_N, fl.count);
    TEST_ASSERT_EQUAL_STRING("levels/one.bin", kfw_files_entry(&fl, 1U)->name);
    TEST_ASSERT_EQUAL_MEMORY(FL_B, kfw_files_bytes(&fl, 1U), sizeof(FL_B));
    kfw_files_release(&fl);
    TEST_ASSERT_EQUAL_UINT(2U, fake_psram_alloc_count());
    TEST_ASSERT_EQUAL_UINT(2U, fake_psram_free_count());
}

/* A container with no files block tells its owner at the header, before the
 * app-data block, as it always has: an owner that places the image on the
 * first chunk still can, whatever the icon's size. */
TEST_CASE("an app-data-only package fires the callback at the header as before",
          "[kfw_decode]")
{
    kfw_appdata_t ad;
    size_t        n;

    fl_fresh();
    n = build_stream_ad(s_ad_stream, s_ad_body, sizeof(s_ad_body), AD_JSON,
                        (uint16_t)strlen(AD_JSON), s_ad_icon,
                        (uint16_t)KFW_AD_ICON_LEN, false);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kfw_begin(&RECORDER, NULL, KFW_TARGET_APP, 0U, on_hdr_rec, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_OK, fl_feed_bytes(s_ad_stream, n));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kfw_end());
    TEST_ASSERT_EQUAL_UINT(1U, s_cb_n);
    TEST_ASSERT_EQUAL_UINT(KFW_HDR_LEN, s_cb_fed);
    TEST_ASSERT_EQUAL_UINT32(0U, s_cb_files_len);
    TEST_ASSERT_EQUAL_UINT(0U, s_cb_sink_calls);

    kfw_appdata_take(&ad);
    TEST_ASSERT_EQUAL_INT((int)KFW_AD_BLOCK, (int)ad.kind);
    kfw_appdata_release(&ad);
    fl_expect_none();
}
