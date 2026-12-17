/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_storage_ao.c
 * @brief AO_Storage: the one file at a time, and who is allowed to close it.
 */
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "unity.h"

#include "qpc.h"

#include "esp_app_desc.h"

#include "ao_spy.h"
#include "ask_support.h"
#include "fake_khal_worker.h"
#include "fakes.h"
#include "kaos.h"
#include "kapp_data.h"
#include "khal_system.h"
#include "kbsp.h"
#include "kbsp_owners.h"
#include "kdrv_sd.h"
#include "kdrv_storage.h"
#include "Mockkdrv_slot.h"
#include "kode_sys.h"
#include "kqp.h"
#include "kqp_worker.h"
#include "lowpower_cases.h"
#include "qf_support.h"

/** @brief Put AO_Storage back to a freshly-booted state for each case. */
/** @brief 96 KB: more than one 32 KB chunk, so a write stays in flight. */
#define BIG_PAYLOAD  (96U * 1024U)
static uint8_t s_big[BIG_PAYLOAD];

static void storage_fresh(void)
{
    /* The driver keeps one handle for the whole system and the constructor
     * below only clears the AO's view of it. A file left open by the previous
     * case would make the next open refuse for the wrong reason. */
    kdrv_storage_close();

    qf_support_init();
    (void)ao_spy();
    ao_spy_drain();

    /* The case before may have ended on a call's return, which disarms its
     * deadline and leaves the node linked until a tick; the constructor below
     * would cut QF's timer list there. */
    qf_support_disarm_timers(AO_Storage);
    qf_support_reap_timers();
    Storage_ctor();
    qf_support_give_queue(AO_Storage);
    AO_Storage->prio  = KODE_PRIO_STORAGE;
    AO_Storage->pthre = KODE_PRIO_STORAGE;

    qf_support_register(AO_Storage);
    QASM_INIT(AO_Storage, (void *)0, 0U);
}

/** @brief The name AO_Storage gives its card worker. */
#define SD_WORKER  "storage_sd"

/**
 * @brief Run the card worker's oldest job on the case's thread, and let the
 *        AO read its answer.
 * @return true when the worker had a job.
 */
static bool run_sd_job(void)
{
    bool const ran = fake_khal_worker_run_next_for(SD_WORKER);

    (void)qf_support_settle(AO_Storage);
    return ran;
}

/**
 * @brief Let AO_Storage and its card worker finish whatever they hold.
 *
 * A request that waits on the card is a job, and its answer a done event, so
 * a case that asks for one lets both run before it looks at the result.
 */
static void settle_card(void)
{
    for ( unsigned i = 0U; 64U > i; ++i )
    {
        unsigned n = qf_support_pump(AO_Storage, 8U);

        if ( fake_khal_worker_run_next_for(SD_WORKER) )
        {
            ++n;
        }
        if ( 0U == n )
        {
            break;
        }
    }
}

/** @brief Put @p bytes of content in @p name on the internal partition. */
static void make_file(const char *name, size_t bytes)
{
    char  path[512];
    FILE *f;

    (void)snprintf(path, sizeof(path), "%s/%s", fake_media_fs_dir(), name);
    f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    for ( size_t i = 0U; i < bytes; ++i )
    {
        (void)fputc('x', f);
    }
    (void)fclose(f);
}

/** @brief The size of @p rel under the internal fake, or -1 when absent. */
static long fs_size(const char *rel)
{
    char  path[512];
    FILE *f;
    long  n;

    (void)snprintf(path, sizeof(path), "%s/%s", fake_media_fs_dir(), rel);
    f = fopen(path, "rb");
    if ( NULL == f )
    {
        return -1L;
    }
    (void)fseek(f, 0L, SEEK_END);
    n = ftell(f);
    (void)fclose(f);
    return n;
}

/**
 * @brief Read @p rel under the internal fake into @p out.
 * @return The bytes read, or -1 when the file is not there.
 */
static long fs_read(const char *rel, char *out, size_t cap)
{
    char   path[512];
    FILE  *f;
    size_t n;

    (void)snprintf(path, sizeof(path), "%s/%s", fake_media_fs_dir(), rel);
    f = fopen(path, "rb");
    if ( NULL == f )
    {
        return -1L;
    }
    n = fread(out, 1U, cap, f);
    (void)fclose(f);
    return (long)n;
}

/** @brief Dispatch an open request for @p name, from the spy. */
static void ask_open(const char *name)
{
    StorageOpenEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_OPEN_REQ_SIG);
    (void)snprintf(e.name, sizeof(e.name), "%s", name);
    e.who = ao_spy();

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief Dispatch a whole-payload write request with its tag, from the spy. */
static void ask_write_tag(const char *name, const void *data, uint32_t len,
                          uint32_t tag)
{
    StorageWriteEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_WRITE_REQ_SIG);
    (void)snprintf(e.name, sizeof(e.name), "%s", name);
    e.data = data;
    e.len  = len;
    e.who  = ao_spy();
    e.tag  = tag;

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief Dispatch a whole-payload write request, from the spy. */
static void ask_write(const char *name, const void *data, uint32_t len)
{
    ask_write_tag(name, data, len, KODE_STORAGE_TAG_NONE);
}

/**
 * @brief Drive a write in flight to completion, so its pacer is disarmed.
 *
 * A write longer than one chunk arms a QTimeEvt between pieces, and nothing
 * ticks in this tier. Leaving it armed would hand the next case's constructor
 * a timer that is still linked into QF's list.
 */
static void drain_write(void)
{
    for ( unsigned i = 0U; 64U > i; ++i )
    {
        if ( qf_support_pump(AO_Storage, 8U) == 0U )
        {
            break;
        }
    }
}

/**
 * @brief Take the next answer and assert it is an open response.
 * @return Its status, as a kode_status_t.
 */
static kode_status_t take_open_status(void)
{
    const QEvt * const e = ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the request went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_OPEN_RSP_SIG, (int)e->sig);
    return (kode_status_t)((const StorageOpenRspEvt *)e)->status;
}

/* ---- A request that writes or deletes waits for the transfer in flight ------
 * A file held open for reading is a transfer in flight; closing it ends it. */

/** @brief Hold the reader slot the way a transfer does. */
static void hold_reader(void)
{
    make_file("held.bin", 512U);
    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
}

/** @brief End the transfer hold_reader() started, and let what waited run. */
static void release_reader(void)
{
    storage_close_request();
    (void)qf_support_pump(AO_Storage, 32U);
}

/**
 * @brief Take one block of the icon pool, as an icon still on its way to its
 *        reader holds them. The pool has KODE_APP_ICON_PIECES, which is one
 *        icon: with one taken the next icon cannot start.
 */
static AppDataIconEvt *hold_icon_block(void)
{
    AppDataIconEvt *b = Q_NEW_X(AppDataIconEvt, 0U, APPDATA_ICON_SIG);

    TEST_ASSERT_NOT_NULL_MESSAGE(b, "the icon pool is empty at the start");
    return b;
}

/** @brief 10 ms steps in the bound a request waits for its turn. */
#define TURN_STEPS  QF_SUPPORT_STEPS(KODE_STORAGE_TURN_MS)

/** @brief Let the whole bound pass, and a step more. */
static void wait_out_turn(void)
{
    (void)qf_support_tick(AO_Storage, TURN_STEPS + 1U);
}

/* ---- Bring-up -------------------------------------------------------------- */

TEST_CASE("AO_Storage claims both media before it touches either",
          "[storage_ao]")
{
    storage_fresh();

    TEST_ASSERT_EQUAL_STRING("AO_Storage", kbsp_owner_name(KBSP_RES_SDMMC));
    TEST_ASSERT_EQUAL_STRING("AO_Storage", kbsp_owner_name(KBSP_RES_FATFS));
}

/* ---- Opening --------------------------------------------------------------- */

TEST_CASE("an open is answered with the file's size", "[storage_ao]")
{
    storage_fresh();
    make_file("hello.bin", 128U);

    ask_open("hello.bin");

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(STORAGE_OPEN_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        (int)((const StorageOpenRspEvt *)e)->status);
    TEST_ASSERT_EQUAL_UINT32(128U, ((const StorageOpenRspEvt *)e)->size);
}

/* A file that is nowhere is still an answer. The console closes its command
 * on the response, so a silent refusal would leave it waiting out its own
 * deadline for something that was never coming. */
TEST_CASE("a file that is nowhere is refused, and still answered",
          "[storage_ao]")
{
    storage_fresh();

    ask_open("absent.bin");

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, take_open_status());
}

TEST_CASE("a second open while one is held is refused, and answered",
          "[storage_ao]")
{
    storage_fresh();
    make_file("first.bin", 16U);
    make_file("second.bin", 16U);

    ask_open("first.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ask_open("second.bin");
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_open_status());
}

/* ---- The audit's first fix: an open during a write --------------------------- */

/* kdrv_storage keeps one handle for the whole system, and a write session
 * holds it. This path used to look only at the reader, so an open arriving
 * mid-write walked straight into the write's handle and took it - and the
 * write, still believing itself open, carried on into somebody else's file.
 *
 * write_begin() and the manifest read had always asked both halves of the
 * question. This one now does too. */
/** @brief More blocks than the host harness's small pool holds. */
#define POOL_HOLD_MAX 64U

/* An open whose answer the pool could not carry used to keep the reader for a
 * client that never heard it was given one: every later open was refused as
 * busy, and AO_Radio, which has no deadline of its own, waited for good. The
 * answer now goes out anyway, as a static NO_RESOURCES, and the open is
 * undone. */
TEST_CASE("an open the pool cannot answer is undone, and still answered",
          "[storage_ao]")
{
    const QEvt *held[POOL_HOLD_MAX];
    size_t      n = 0U;

    storage_fresh();
    make_file("target.bin", 8U);

    while ( POOL_HOLD_MAX > n )
    {
        StorageOpenRspEvt * const e =
            Q_NEW_X(StorageOpenRspEvt, 0U, STORAGE_OPEN_RSP_SIG);
        if ( NULL == e )
        {
            break;
        }
        held[n] = &e->super;
        ++n;
    }
    ask_open("target.bin");
    for ( size_t i = 0U; i < n; ++i )
    {
        QF_gc(held[i]);
    }

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_NO_RESOURCES, take_open_status(),
                                  "a dry pool must still be answered");

    ask_open("target.bin");
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, take_open_status(),
                                  "the unanswered open kept the reader");

    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);
    QASM_DISPATCH(AO_Storage, &close_evt, 0U);
}

TEST_CASE("an open arriving during a write is refused, not allowed to steal "
          "the handle", "[storage_ao]")
{
    storage_fresh();
    make_file("target.bin", 8U);

    /* Longer than one chunk, so the session is genuinely still open when the
     * open below arrives - the AO paces itself between pieces. */
    ask_write("outgoing.bin", s_big, sizeof(s_big));
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());   /* not finished */

    ask_open("target.bin");
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_open_status());

    drain_write();
}

/* ---- The audit's second fix: closing somebody else's transfer ---------------- */

/* A close carries no `who`, so any AO can post one. It used to close whatever
 * handle was open: with a write in flight that shut the write's file while the
 * session and its pacer stayed live, and the next chunk went into a closed
 * handle. The guard is the only thing standing between one AO and another's
 * transfer. */
TEST_CASE("a close does not end a write that is in flight", "[storage_ao]")
{
    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);

    storage_fresh();
    make_file("target.bin", 8U);

    ask_write("outgoing.bin", s_big, sizeof(s_big));
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    /* Somebody else's close arrives mid-transfer. */
    QASM_DISPATCH(AO_Storage, &close_evt, 0U);

    /* Where it lands is the tell, not whether it finishes. A close that went
     * through shuts the file while the session and its pacer stay live, the
     * next chunk fails - and the AO's own retry then quietly starts the whole
     * transfer again on the *other* medium. So the byte count still comes back
     * whole and only the destination gives it away: the file ends up somewhere
     * nobody asked for, and the half-written one on the first medium is
     * discarded. That is a worse failure than a short write, because nothing
     * about it looks like a failure. */
    drain_write();

    const QEvt * const rsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(rsp, "the write never reported back");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)rsp->sig);

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)rsp;
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_UINT32(sizeof(s_big), w->written);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)KDRV_MEDIUM_SD, (int)w->medium,
                                  "the close forced the transfer onto the "
                                  "other medium");
}

/* A cat opens the reader, reads and closes in one step, and the close it
 * calls ends the writer too. With a write in flight it used to go ahead - only
 * another cat stopped it - and the write lost its file mid-transfer. */
TEST_CASE("a cat does not end a write that is in flight", "[storage_ao]")
{
    storage_fresh();
    make_file("target.bin", 8U);

    ask_write("outgoing.bin", s_big, sizeof(s_big));
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    storage_cat_request(ao_spy(), "/storage/target.bin", 4096U);
    (void)qf_support_pump(AO_Storage, 1U);

    const QEvt * const cat = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(cat, "the cat went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_LINE_SIG, (int)cat->sig);
    const StorageLineEvt * const line = (const StorageLineEvt *)cat;
    TEST_ASSERT_TRUE_MESSAGE(line->eof, "the cat read the file anyway");
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)line->rc);

    /* The same tell as the close case above: a write that lost its file is
     * retried on the other medium, so only the destination gives it away. */
    drain_write();

    const QEvt * const rsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(rsp, "the write never reported back");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)rsp->sig);

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)rsp;
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_UINT32(sizeof(s_big), w->written);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)KDRV_MEDIUM_SD, (int)w->medium,
                                  "the cat forced the transfer onto the "
                                  "other medium");
}

/* A close with nothing in flight is the ordinary path and must still work,
 * or the guard would have traded one bug for another. */
TEST_CASE("a close ends a read, which is what it is for", "[storage_ao]")
{
    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);

    storage_fresh();
    make_file("one.bin", 16U);
    make_file("two.bin", 16U);

    ask_open("one.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    QASM_DISPATCH(AO_Storage, &close_evt, 0U);

    /* The handle is free again. */
    ask_open("two.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
}

/* ---- Writing --------------------------------------------------------------- */

/* A write with nothing to write is refused rather than creating an empty
 * file, and it is answered - the caller is waiting on the response. */
TEST_CASE("a write of nothing is refused, and answered", "[storage_ao]")
{
    storage_fresh();

    ask_write("empty.bin", NULL, 0U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the write went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)e->sig);
}

/* A write arriving while a file is open for reading is refused for the same
 * reason an open during a write is: one handle. */
TEST_CASE("a write while a file is open for reading is refused",
          "[storage_ao]")
{
    static const uint8_t payload[8] = { 0U };

    storage_fresh();
    make_file("held.bin", 16U);

    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ask_write("outgoing.bin", payload, sizeof(payload));

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the write went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)e->sig);
}

/* ---- A writer gives up a write in flight ------------------------------------ */

/* The writer that asked stops its own write between two chunks: the answer
 * comes at once and short, the half-written file is gone, and the handle is
 * free for the next write. */
TEST_CASE("a write its writer abandons is answered short and leaves no file",
          "[storage_ao]")
{
    static const uint8_t payload[8] = { 0U };

    storage_fresh();

    ask_write("/storage/outgoing.bin", s_big, sizeof(s_big));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "the write was over at once");

    storage_write_abandon_request(ao_spy());
    (void)qf_support_pump(AO_Storage, 1U);

    const QEvt * const rsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(rsp, "the abandoned write went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)rsp->sig);
    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)rsp;
    TEST_ASSERT_NOT_EQUAL_INT_MESSAGE(KODE_OK, (int)w->status, "an abandoned write says it is done");
    TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(sizeof(s_big), w->written, "it kept writing");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size("outgoing.bin"), "the half file stayed");

    drain_write();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "a stale chunk answered again");

    ask_write("/storage/next.bin", payload, sizeof(payload));
    const QEvt * const next = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(next, "the handle was not free for the next write");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)next->sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)next)->status);
}

/* A writer that abandons a write tells its late answer from the next one's by
 * the tag, the answer to a refusal included. */
TEST_CASE("a write's answer carries the tag its writer gave it", "[storage_ao]")
{
    static const uint8_t payload[8] = { 0U };

    storage_fresh();

    ask_write_tag("tagged.bin", payload, sizeof(payload), 0x1234U);
    const QEvt * const done = ao_spy_take();
    TEST_ASSERT_NOT_NULL(done);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)done)->status);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(0x1234U, ((const StorageWriteRspEvt *)done)->tag,
        "the answer to a write lost its tag");

    ask_write_tag("empty.bin", payload, 0U, 0x5678U);
    const QEvt * const refused = ao_spy_take();
    TEST_ASSERT_NOT_NULL(refused);
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)refused)->status);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(0x5678U, ((const StorageWriteRspEvt *)refused)->tag,
        "the answer to a refused write lost its tag");
}

/* Only the AO that asked for a write can end it: another's abandon is nothing. */
TEST_CASE("an abandon from an AO that is not the writer leaves the write running",
          "[storage_ao]")
{
    storage_fresh();

    ask_write("/storage/outgoing.bin", s_big, sizeof(s_big));
    storage_write_abandon_request(AO_Storage);
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "a stranger ended the write");

    drain_write();
    const QEvt * const rsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(rsp, "the write never reported back");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)rsp->sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)rsp)->status);
    TEST_ASSERT_EQUAL_INT((int)sizeof(s_big), (int)fs_size("outgoing.bin"));
}

/* A late abandon, after the write ended, finds nothing to end and says nothing. */
TEST_CASE("an abandon with no write in flight is ignored", "[storage_ao]")
{
    static const uint8_t payload[8] = { 0U };

    storage_fresh();

    storage_write_abandon_request(ao_spy());
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    ask_write("/storage/small.bin", payload, sizeof(payload));
    const QEvt * const rsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL(rsp);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)rsp)->status);
    TEST_ASSERT_EQUAL_INT((int)sizeof(payload), (int)fs_size("small.bin"));
}

/* A path goes to the volume it names and to no other: when that volume has
 * less room than the file is long, nothing is written and the answer says so. */
TEST_CASE("a write to a path whose volume has no room for it is refused, and leaves no file",
          "[storage_ao]")
{
    storage_fresh();
    fake_media_set_fs_free(1024U);

    ask_write("/storage/big.bin", s_big, sizeof(s_big));

    const QEvt * const rsp = ao_spy_take();
    fake_media_set_fs_free(8U * 1024U * 1024U);
    TEST_ASSERT_NOT_NULL_MESSAGE(rsp, "the write went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)rsp->sig);
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, (int)((const StorageWriteRspEvt *)rsp)->status);
    TEST_ASSERT_EQUAL_UINT32(0U, ((const StorageWriteRspEvt *)rsp)->written);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size("big.bin"), "a file was begun that cannot be ended");

    /* A write that fits is served as before. */
    ask_write("/storage/small.bin", s_big, 512U);
    const QEvt * const ok = ao_spy_take();
    TEST_ASSERT_NOT_NULL(ok);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)ok)->status);
}

/* ---- The audit's third fix: `write` during a read must not steal it -------- */

/* answer_text_write() - the `write` verb - never checked busy() until now. It
 * never needed to while kdrv kept one handle for the whole system, because
 * kdrv_storage_create_path() refused on its own whenever a read was open; the
 * handle split removed that refusal along with the accident it was, and this
 * was the one opener in the file that never asked busy() for itself, because
 * it never had to. A console `write` arriving while AO_AppMgr holds a read
 * open across many dispatch steps - a GUI-driven `app install`, say - waits
 * for it, is refused when the read outlasts the wait, and the install's own
 * read must still be exactly as usable throughout as if the write had never
 * arrived. */
TEST_CASE("a text write while a file is open for reading never touches it, "
          "and is refused when the read outlasts its wait", "[storage_ao]")
{
    storage_fresh();
    make_file("held.bin", 16U);

    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    storage_text_request(ao_spy(), "/storage/outgoing.txt", "hi", false, 0U);
    (void)qf_support_pump(AO_Storage, 8U);

    /* Waiting, and nothing created: not even the stub a failed create would
     * otherwise leave. */
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the write was answered early");
    TEST_ASSERT_FALSE(
        fake_media_file_exists(fake_media_fs_dir(), "outgoing.txt"));

    /* The read the write waits for still works, exactly as it would have if
     * the write had never arrived. */
    static const QEvt read_evt = QEVT_INITIALIZER(STORAGE_READ_REQ_SIG);
    QASM_DISPATCH(AO_Storage, &read_evt, 0U);

    const QEvt * const rrsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(rrsp, "the read went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_DATA_SIG, (int)rrsp->sig);
    const StorageDataEvt * const d = (const StorageDataEvt *)rrsp;
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)d->status);
    TEST_ASSERT_FALSE(d->eof);
    TEST_ASSERT_EQUAL_UINT16(16U, d->len);

    wait_out_turn();
    const QEvt * const wrsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(wrsp, "the write went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)wrsp->sig);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED,
        (int)((const StoragePathRspEvt *)wrsp)->rc);
    TEST_ASSERT_FALSE(
        fake_media_file_exists(fake_media_fs_dir(), "outgoing.txt"));
}

/* ---- The audit's fourth fix: a copy with nobody to answer ------------------ */

/* storage_pair_request()'s own contract says NULL is served and not answered
 * for MOVE - one rename() and nothing to leak - but COPY's `who` is not just
 * where the answer goes: it is the only flag (busy(), copy_step()'s own
 * stale-tick guard) that says a copy is still running. Serving a COPY with
 * no owner would leave that flag permanently false for a transfer that goes
 * on holding two real kdrv handles and a 32 KB buffer for the rest of the
 * session. Nothing in the tree passes NULL here today - console_fs_pair()
 * always names a real AO - but the header promised it for every op, so this
 * pins the refusal rather than trusting that nobody ever will. */
TEST_CASE("a copy with nobody to answer is refused before it opens anything",
          "[storage_ao]")
{
    StoragePairEvt e;

    storage_fresh();
    make_file("src.bin", 8U);

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_PAIR_REQ_SIG);
    e.op    = (uint8_t)STORAGE_PAIR_COPY;
    (void)snprintf(e.src, sizeof(e.src), "%s", "/storage/src.bin");
    (void)snprintf(e.dst, sizeof(e.dst), "%s", "/storage/dst.bin");
    e.who   = NULL;
    QASM_DISPATCH(AO_Storage, &e.super, 0U);

    /* There was nobody to answer, so nothing was posted - and, more to the
     * point, nothing was left holding the source either: an ordinary open
     * right afterwards still succeeds. Refused, a copy that never started
     * cannot have left kdrv_storage_open_path()'s handle behind; a copy that
     * silently began and then stuck on its own stale-tick guard would leave
     * '/storage/src.bin' open for reading and this open would come back
     * KODE_DENIED instead. */
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    ask_open("src.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
}

/* ---- The audit's fifth fix: a transfer in flight must not lose the ground
 *      underneath it --------------------------------------------------------
 *
 * busy() already refused open/write/copy while something else held the
 * media; it said nothing about the operations that can pull the ground out
 * from under whichever of those IS running - unmounting the very card a cp
 * is reading from, deleting or renaming the file a read has open, rmdir'ing
 * a directory mid-walk, or selftesting a partition a write is still landing
 * on. Same guard, the sites it had not reached yet. */

TEST_CASE("rm is refused when the transfer in flight outlasts its wait, and "
          "the file survives", "[storage_ao]")
{
    storage_fresh();
    make_file("held.bin", 16U);
    make_file("target.bin", 8U);

    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_UNLINK,
                         "/storage/target.bin");
    wait_out_turn();

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the rm went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED,
        (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_TRUE_MESSAGE(
        fake_media_file_exists(fake_media_fs_dir(), "target.bin"),
        "rm ran anyway");
}

TEST_CASE("rmdir is refused when the transfer in flight outlasts its wait",
          "[storage_ao]")
{
    storage_fresh();
    make_file("held.bin", 16U);

    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_RMDIR,
                         "/storage/somedir");
    wait_out_turn();

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the rmdir went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED,
        (int)((const StoragePathRspEvt *)e)->rc);
}

TEST_CASE("mv is refused when the transfer in flight outlasts its wait, and "
          "the source stays put", "[storage_ao]")
{
    storage_fresh();
    make_file("held.bin", 16U);
    make_file("src.bin", 8U);

    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    storage_pair_request(ao_spy(), (uint8_t)STORAGE_PAIR_MOVE,
                         "/storage/src.bin", "/storage/dst.bin");
    wait_out_turn();

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the mv went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED,
        (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_TRUE_MESSAGE(
        fake_media_file_exists(fake_media_fs_dir(), "src.bin"),
        "mv ran anyway");
}

TEST_CASE("rm that meets a transfer waits for it and runs when it ends",
          "[storage_ao][turn]")
{
    storage_fresh();
    hold_reader();
    make_file("target.bin", 8U);

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_UNLINK,
                         "/storage/target.bin");
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the rm was answered while the "
                                            "transfer still ran");
    TEST_ASSERT_TRUE_MESSAGE(
        fake_media_file_exists(fake_media_fs_dir(), "target.bin"),
        "the rm ran over the transfer");

    release_reader();
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the rm never ran");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "target.bin"));
}

TEST_CASE("mv that meets a transfer waits for it and runs when it ends",
          "[storage_ao][turn]")
{
    storage_fresh();
    hold_reader();
    make_file("src.bin", 8U);

    storage_pair_request(ao_spy(), (uint8_t)STORAGE_PAIR_MOVE,
                         "/storage/src.bin", "/storage/dst.bin");
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_NULL(ao_spy_take());

    release_reader();
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the mv never ran");
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(), "dst.bin"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "src.bin"));
}

/* ---- A replacement: a file put on a name that may be taken ------------------
 * FatFs renames onto no name that is there. AO_Storage moves the file on the
 * name to `<name>.bak`, puts the new one on it and unlinks the backup, and
 * puts the original back when a step fails: one request, one answer, and the
 * file on the name is the old one or the new one at every answer. The host's
 * rename overwrites, as POSIX does, so what is checked is the order of the
 * steps and what stays where when one fails. */

/** @brief Ask for the replacement and take its answer's `rc`; the answer's op must be the request's. */
static int replace_answer(const char *src, const char *dst)
{
    storage_pair_request(ao_spy(), (uint8_t)STORAGE_PAIR_REPLACE, src, dst);
    (void)qf_support_pump(AO_Storage, 8U);
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the replacement went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)STORAGE_PAIR_REPLACE,
                            ((const StoragePathRspEvt *)e)->op);
    int const rc = (int)((const StoragePathRspEvt *)e)->rc;
    ao_spy_drain();
    return rc;
}

TEST_CASE("a replacement of a free name is the one rename", "[storage_ao][replace]")
{
    storage_fresh();
    make_file("new.tmp", 9U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, replace_answer("/storage/new.tmp", "/storage/app.bin"));
    TEST_ASSERT_EQUAL_INT(9, (int)fs_size("app.bin"));
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size("new.tmp"));
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size("app.bin.bak"));
}

TEST_CASE("a replacement of a taken name puts the copy there and leaves no backup",
          "[storage_ao][replace]")
{
    storage_fresh();
    make_file("app.bin", 5U);
    make_file("new.tmp", 9U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, replace_answer("/storage/new.tmp", "/storage/app.bin"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(9, (int)fs_size("app.bin"), "the old file is still on the name");
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size("new.tmp"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size("app.bin.bak"), "the backup was left behind");
}

/** @brief Whether a captured log line holds @p words. */
static bool replace_said(const char *words)
{
    bool found = false;

    for ( unsigned i = 0U; (!found) && (fake_klog_count() > i); ++i )
    {
        const char * const line = fake_klog_line(i);
        found = (NULL != line) && (strstr(line, words) != NULL);
    }
    return found;
}

TEST_CASE("a backup already on the card is removed by a replacement, and said",
          "[storage_ao][replace]")
{
    storage_fresh();
    make_file("app.bin", 5U);
    make_file("app.bin.bak", 3U);
    make_file("new.tmp", 9U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, replace_answer("/storage/new.tmp", "/storage/app.bin"));
    TEST_ASSERT_EQUAL_INT(9, (int)fs_size("app.bin"));
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size("app.bin.bak"));
    TEST_ASSERT_TRUE_MESSAGE(replace_said("app.bin.bak' was there and is removed"),
        "a backup that was on the card went without a word");
}

/* What a reset between the two renames leaves: the name free, the file that
 * was there as its backup and the copy under its own name. The next
 * replacement of the name puts its copy there and takes the backup away. */
TEST_CASE("a replacement after one a reset cut puts its copy on the name and removes the backup",
          "[storage_ao][replace]")
{
    storage_fresh();
    make_file("app.bin.bak", 5U);
    make_file("new.tmp", 9U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, replace_answer("/storage/new.tmp", "/storage/app.bin"));
    TEST_ASSERT_EQUAL_INT(9, (int)fs_size("app.bin"));
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size("new.tmp"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size("app.bin.bak"),
        "the backup of the replacement that was cut stayed an orphan");
    TEST_ASSERT_TRUE(replace_said("app.bin.bak' was there and is removed"));
}

TEST_CASE("a replacement of a name a folder is on is refused, and the folder stays",
          "[storage_ao][replace]")
{
    struct stat st;
    char        path[512];

    storage_fresh();
    fake_media_put_fs_dir("app.bin");
    make_file("new.tmp", 9U);

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, replace_answer("/storage/new.tmp", "/storage/app.bin"));
    (void)snprintf(path, sizeof(path), "%s/app.bin", fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, stat(path, &st));
    TEST_ASSERT_TRUE_MESSAGE(S_ISDIR(st.st_mode), "the folder was moved off its name");
    TEST_ASSERT_EQUAL_INT(9, (int)fs_size("new.tmp"));
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size("app.bin.bak"));
}

TEST_CASE("a replacement whose copy is missing leaves the file on the name as it was",
          "[storage_ao][replace]")
{
    storage_fresh();
    make_file("app.bin", 5U);

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, replace_answer("/storage/new.tmp", "/storage/app.bin"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(5, (int)fs_size("app.bin"),
        "the file on the name was lost with the copy");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size("app.bin.bak"),
        "the file was left under its backup name");
}

TEST_CASE("a replacement that cannot move the file aside leaves both files where they were",
          "[storage_ao][replace]")
{
    storage_fresh();
    make_file("app.bin", 5U);
    make_file("new.tmp", 9U);
    fake_media_put_fs_dir("app.bin.bak");        /* a name no file can be moved onto */

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, replace_answer("/storage/new.tmp", "/storage/app.bin"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(5, (int)fs_size("app.bin"),
        "the file on the name changed with its first step failing");
    TEST_ASSERT_EQUAL_INT_MESSAGE(9, (int)fs_size("new.tmp"),
        "the copy was lost with the first step failing");
}

TEST_CASE("a replacement that meets a transfer waits for it and runs when it ends",
          "[storage_ao][replace][turn]")
{
    storage_fresh();
    hold_reader();
    make_file("app.bin", 5U);
    make_file("new.tmp", 9U);

    storage_pair_request(ao_spy(), (uint8_t)STORAGE_PAIR_REPLACE,
                         "/storage/new.tmp", "/storage/app.bin");
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_NULL(ao_spy_take());
    TEST_ASSERT_EQUAL_INT_MESSAGE(5, (int)fs_size("app.bin"),
        "the replacement ran over the transfer");

    release_reader();
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the replacement never ran");
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_EQUAL_INT(9, (int)fs_size("app.bin"));
}

TEST_CASE("a replacement is refused when the transfer outlasts its wait, and both files stay",
          "[storage_ao][replace][turn]")
{
    storage_fresh();
    hold_reader();
    make_file("app.bin", 5U);
    make_file("new.tmp", 9U);

    storage_pair_request(ao_spy(), (uint8_t)STORAGE_PAIR_REPLACE,
                         "/storage/new.tmp", "/storage/app.bin");
    wait_out_turn();
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the replacement went unanswered");
    TEST_ASSERT_EQUAL_UINT8((uint8_t)STORAGE_PAIR_REPLACE, ((const StoragePathRspEvt *)e)->op);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_EQUAL_INT(5, (int)fs_size("app.bin"));
    TEST_ASSERT_EQUAL_INT(9, (int)fs_size("new.tmp"));
}

TEST_CASE("a text write that meets a transfer waits for it and lands when it ends",
          "[storage_ao][turn]")
{
    storage_fresh();
    hold_reader();

    storage_text_request(ao_spy(), "/storage/note.txt", "hi", false, 0U);
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_NULL(ao_spy_take());
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "note.txt"));

    release_reader();
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the write never ran");
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_EQUAL_INT(2, (int)fs_size("note.txt"));
}

/** @brief Whether a captured log line holds @p words. */
static bool log_says(const char *words)
{
    bool found = false;

    for ( unsigned i = 0U; (!found) && (fake_klog_count() > i); ++i )
    {
        found = (strstr(fake_klog_line(i), words) != NULL);
    }
    return found;
}

/** @brief How many captured log lines hold @p words. */
static unsigned log_count(const char *words)
{
    unsigned n = 0U;

    for ( unsigned i = 0U; fake_klog_count() > i; ++i )
    {
        if ( strstr(fake_klog_line(i), words) != NULL )
        {
            ++n;
        }
    }
    return n;
}

/* `appdata_ls` lists .kode/appsdata on both volumes without asking first
 * whether the folder is there, and a board with no app data has none. */
TEST_CASE("a listing of a folder that is not there ends without a warning",
          "[storage_ao]")
{
    storage_fresh();
    ao_spy_subscribe(STORAGE_LIST_END_SIG);
    fake_klog_reset();

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_LIST, "/storage/.kode/appsdata");
    (void)qf_support_pump(AO_Storage, 8U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the listing did not end");
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)e->sig);
    TEST_ASSERT_FALSE_MESSAGE(log_says("cannot list"), "a folder that is not there was a warning");
}

TEST_CASE("a listing of a path that is a file ends and warns",
          "[storage_ao]")
{
    storage_fresh();
    make_file("plain.bin", 16U);
    ao_spy_subscribe(STORAGE_LIST_END_SIG);
    fake_klog_reset();

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_LIST, "/storage/plain.bin");
    (void)qf_support_pump(AO_Storage, 8U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the listing did not end");
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)e->sig);
    TEST_ASSERT_TRUE_MESSAGE(log_says("cannot list '/storage/plain.bin'"), "a listing that failed said nothing");
}

/* A rescan is the case this exists for: storage_list_request()'s own
 * unmount+mount pair is fire-and-forget, and nothing answers it - so the
 * refusal can only be seen in the log, and the thing that must NOT happen is
 * the listing behind it going silent too. Both are posted here in the same
 * order storage_list_request() uses, ahead of a listing, to prove the second
 * half of that pair keeps working when the first half is refused. */
TEST_CASE("unmount is refused while a transfer is in flight, and the "
          "listing behind it still ends", "[storage_ao]")
{
    storage_fresh();
    make_file("held.bin", 16U);

    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ao_spy_subscribe(STORAGE_LIST_END_SIG);
    fake_klog_reset();

    storage_request(KDRV_MEDIUM_FS, STORAGE_OP_UNMOUNT);
    storage_request(KDRV_MEDIUM_FS, STORAGE_OP_MOUNT);
    storage_list_one(KDRV_MEDIUM_FS, true, true);
    (void)qf_support_pump(AO_Storage, 8U);

    /* Not fake_klog_last(): the mount and the listing behind the refusal
     * both log lines of their own, so the refusal is not the last line by
     * the time this checks - it has to be found among all of them. */
    bool found = false;
    for ( unsigned i = 0U; fake_klog_count() > i; ++i )
    {
        if ( strstr(fake_klog_line(i), "unmount is refused") != NULL )
        {
            found = true;
            break;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(found, "the refusal was not logged");

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e,
        "the rescan's listing never ended - a GUI waiting on it would spin "
        "forever");
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)e->sig);
}

/* Every entry of a listing carries its place in it, and the end marker says
 * whether another page follows. A one-medium listing is always one page. */
TEST_CASE("a listing numbers its entries and ends with no more", "[storage_ao]")
{
    storage_fresh();
    make_file("a.bin", 1U);
    make_file("b.bin", 1U);
    make_file("c.bin", 1U);
    ao_spy_subscribe(STORAGE_ENTRY_SIG);
    ao_spy_subscribe(STORAGE_LIST_END_SIG);

    storage_list_one(KDRV_MEDIUM_FS, true, true);
    (void)qf_support_pump(AO_Storage, 8U);

    for ( uint16_t i = 0U; 3U > i; ++i )
    {
        StorageEntryEvt const * const en = (StorageEntryEvt const *)ao_spy_take();
        TEST_ASSERT_NOT_NULL(en);
        TEST_ASSERT_EQUAL_INT(STORAGE_ENTRY_SIG, (int)en->super.sig);
        TEST_ASSERT_EQUAL_UINT16(i, en->pos);
    }
    ListEndEvt const * const end = (ListEndEvt const *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(end);
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)end->super.sig);
    TEST_ASSERT_FALSE(end->more);
}

/* A listing of every file carries any name an entry holds. The listing of the
 * bootable images keeps to KODE_APP_FILE_MAX, the name its readers store. */
TEST_CASE("a 64-character name is in the listing of every file, not of the images",
          "[storage_ao]")
{
    char name[KODE_APP_FILE_MAX + 1U];

    storage_fresh();
    (void)memset(name, 'x', KODE_APP_FILE_MAX);
    (void)memcpy(&name[KODE_APP_FILE_MAX - 4U], ".bin", 5U);   /* KODE_APP_FILE_MAX chars */
    make_file(name, 1U);
    ao_spy_subscribe(STORAGE_ENTRY_SIG);
    ao_spy_subscribe(STORAGE_LIST_END_SIG);

    /* The host's directory may list "." and ".." beside it, in any order. */
    storage_list_one(KDRV_MEDIUM_FS, false, true);
    (void)qf_support_pump(AO_Storage, 8U);
    bool         listed = false;
    QEvt const  *e      = ao_spy_take();
    while ( (NULL != e) && (STORAGE_ENTRY_SIG == e->sig) )
    {
        listed = listed || (strcmp(((StorageEntryEvt const *)e)->name, name) == 0);
        e = ao_spy_take();
    }
    TEST_ASSERT_TRUE_MESSAGE(listed, "the listing of every file left the long name out");
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)e->sig);

    storage_list_one(KDRV_MEDIUM_FS, true, true);
    (void)qf_support_pump(AO_Storage, 8U);
    QEvt const * const images_end = ao_spy_take();
    TEST_ASSERT_NOT_NULL(images_end);
    TEST_ASSERT_EQUAL_INT_MESSAGE(STORAGE_LIST_END_SIG, (int)images_end->sig,
                                  "the images' listing carried the long name");
}

/* ---- The bootable images, in pages -------------------------------------- */

/** @brief The most pages any case below may take before it calls it a loop. */
#define PAGES_MAX  10U

/** @brief Put a one-byte file called @p name on the card. */
static void make_sd_file(const char *name)
{
    char  path[512];
    FILE *f;

    (void)snprintf(path, sizeof(path), "%s/%s", fake_media_sd_dir(), name);
    f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    (void)fputc('x', f);
    (void)fclose(f);
}

/** @brief What read_pages() saw, for the cases to judge. */
typedef struct {
    unsigned total;              /**< Entries over every page.            */
    unsigned pages;              /**< Pages asked.                        */
    unsigned size[PAGES_MAX];    /**< Entries in each page.               */
    unsigned from_sd[PAGES_MAX]; /**< Of those, how many from the card.   */
    char     name[64][KODE_STORAGE_NAME_MAX]; /**< Every entry, by position. */
} pages_t;

/**
 * @brief Read the bootable images page by page, the way an asker does.
 *
 * The spy asks and subscribes to nothing: a page is posted to its asker
 * alone, so everything that arrives here came by that post. Every entry
 * must arrive at the position that follows the last one, and every page but
 * the last must say that more follows.
 */
static void read_pages(pages_t *p)
{
    (void)memset(p, 0, sizeof(*p));

    for ( ;; )
    {
        TEST_ASSERT_TRUE_MESSAGE(PAGES_MAX > p->pages, "the pages do not end");
        ao_spy_drain();
        storage_list_page((uint16_t)p->total, ao_spy());
        (void)qf_support_pump(AO_Storage, 8U);

        bool more = false;
        for ( ;; )
        {
            const QEvt * const e = ao_spy_take();
            TEST_ASSERT_NOT_NULL_MESSAGE(e, "the page never ended");
            if ( (QSignal)STORAGE_LIST_END_SIG == e->sig )
            {
                more = ((ListEndEvt const *)e)->more;
                break;
            }
            StorageEntryEvt const * const en = (StorageEntryEvt const *)e;
            TEST_ASSERT_EQUAL_UINT16((uint16_t)p->total, en->pos);
            TEST_ASSERT_TRUE(64U > p->total);
            (void)snprintf(p->name[p->total], sizeof(p->name[0]), "%s", en->name);
            ++p->total;
            ++p->size[p->pages];
            if ( en->from_sd )
            {
                ++p->from_sd[p->pages];
            }
        }
        ++p->pages;
        if ( !more )
        {
            break;
        }
    }
    ao_spy_drain();
}

/** @brief Whether @p name came exactly once. */
static unsigned seen_times(pages_t const *p, const char *name)
{
    unsigned n = 0U;
    for ( unsigned i = 0U; i < p->total; ++i )
    {
        if ( strcmp(p->name[i], name) == 0 )
        {
            ++n;
        }
    }
    return n;
}

TEST_CASE("no images is one empty page", "[storage_ao][pages]")
{
    static pages_t p;

    storage_fresh();
    read_pages(&p);
    TEST_ASSERT_EQUAL_UINT(0U, p.total);
    TEST_ASSERT_EQUAL_UINT(1U, p.pages);
}

TEST_CASE("exactly a page of images is one page", "[storage_ao][pages]")
{
    static pages_t p;
    char name[16];

    storage_fresh();
    for ( unsigned i = 0U; KODE_STORAGE_LIST_MAX > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%03u.bin", i);
        make_sd_file(name);
    }
    read_pages(&p);
    TEST_ASSERT_EQUAL_UINT(KODE_STORAGE_LIST_MAX, p.total);
    TEST_ASSERT_EQUAL_UINT(1U, p.pages);
}

TEST_CASE("one image past a page is a second page", "[storage_ao][pages]")
{
    static pages_t p;
    char name[16];

    storage_fresh();
    for ( unsigned i = 0U; (KODE_STORAGE_LIST_MAX + 1U) > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%03u.bin", i);
        make_sd_file(name);
    }
    read_pages(&p);
    TEST_ASSERT_EQUAL_UINT(KODE_STORAGE_LIST_MAX + 1U, p.total);
    TEST_ASSERT_EQUAL_UINT(2U, p.pages);
    TEST_ASSERT_EQUAL_UINT(KODE_STORAGE_LIST_MAX, p.size[0]);
    TEST_ASSERT_EQUAL_UINT(1U, p.size[1]);
}

/* A case ported from kshell: no image twice, none missing. */
TEST_CASE("the card's images come in pages past the ceiling",
          "[storage_ao][pages]")
{
    static pages_t p;
    unsigned const total = (2U * KODE_STORAGE_LIST_MAX) + 7U;
    char name[16];

    storage_fresh();
    for ( unsigned i = 0U; i < total; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%03u.bin", i);
        make_sd_file(name);
    }
    read_pages(&p);
    TEST_ASSERT_EQUAL_UINT(total, p.total);
    TEST_ASSERT_EQUAL_UINT(3U, p.pages);
    for ( unsigned i = 0U; i < total; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%03u.bin", i);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, seen_times(&p, name), name);
    }
}

TEST_CASE("the card and the internal partition are one listing",
          "[storage_ao][pages]")
{
    static pages_t p;
    char name[16];

    storage_fresh();
    for ( unsigned i = 0U; 20U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "sd%02u.bin", i);
        make_sd_file(name);
    }
    for ( unsigned i = 0U; 10U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "fs%02u.bin", i);
        make_file(name, 1U);
    }
    read_pages(&p);
    TEST_ASSERT_EQUAL_UINT(30U, p.total);
    TEST_ASSERT_EQUAL_UINT(2U, p.pages);
    TEST_ASSERT_EQUAL_UINT(KODE_STORAGE_LIST_MAX, p.size[0]);
    TEST_ASSERT_EQUAL_UINT(20U, p.from_sd[0]);
    TEST_ASSERT_EQUAL_UINT(6U, p.size[1]);
    TEST_ASSERT_EQUAL_UINT(0U, p.from_sd[1]);
    for ( unsigned i = 0U; 10U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "fs%02u.bin", i);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, seen_times(&p, name), name);
    }
}

TEST_CASE("a name too long for the event is skipped before it is counted",
          "[storage_ao][pages]")
{
    static pages_t p;
    char name[KODE_APP_FILE_MAX + 8U];

    storage_fresh();
    for ( unsigned i = 0U; KODE_STORAGE_LIST_MAX > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%03u.bin", i);
        make_sd_file(name);
    }
    (void)memset(name, 'x', KODE_APP_FILE_MAX);
    (void)memcpy(&name[KODE_APP_FILE_MAX - 4U], ".bin", 5U);
    make_sd_file(name);

    read_pages(&p);
    TEST_ASSERT_EQUAL_UINT(KODE_STORAGE_LIST_MAX, p.total);
    TEST_ASSERT_EQUAL_UINT(1U, p.pages);
}

TEST_CASE("a page past the first does not remount the card",
          "[storage_ao][pages]")
{
    storage_fresh();
    fake_klog_reset();

    storage_list_page(KODE_STORAGE_LIST_MAX, ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);

    for ( unsigned i = 0U; fake_klog_count() > i; ++i )
    {
        TEST_ASSERT_NULL_MESSAGE(strstr(fake_klog_line(i), "mounted"),
                                 fake_klog_line(i));
    }
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)e->sig);
    ao_spy_drain();
}

TEST_CASE("the fs selftest is refused while a transfer is in flight",
          "[storage_ao]")
{
    storage_fresh();
    make_file("held.bin", 16U);

    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ao_spy_subscribe(TEST_RESULT_SIG);
    ao_spy_drain();
    fake_klog_reset();

    storage_request(KDRV_MEDIUM_FS, STORAGE_OP_SELFTEST);
    (void)qf_support_pump(AO_Storage, 8U);

    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(fake_klog_last(), "selftest is refused"),
        "the refusal was not logged");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
        "a verdict was published for a selftest that should have been "
        "refused");
}

/* ---- Reading with nothing open ---------------------------------------------- */

/* A read request that arrives after the file was closed is a straggler from a
 * transfer that has already ended. It must be dropped rather than acted on -
 * and it must not answer, because there is no longer anybody waiting. */
TEST_CASE("a read with no file open is dropped", "[storage_ao]")
{
    static const QEvt read_evt = QEVT_INITIALIZER(STORAGE_READ_REQ_SIG);

    storage_fresh();

    QASM_DISPATCH(AO_Storage, &read_evt, 0U);

    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
}

/* ---- Manifests --------------------------------------------------------------- */

/* The manifest read is deliberately not a transfer: it opens, reads the front
 * of the file and closes inside one step, without taking the reader slot. An
 * open straight afterwards has to succeed, or the launcher's scan would lock
 * out the very file it is scanning. */
TEST_CASE("reading a manifest does not take the reader slot", "[storage_ao]")
{
    StorageDescReqEvt e;

    storage_fresh();
    make_file("app.bin", 512U);

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_DESC_REQ_SIG);
    (void)snprintf(e.name, sizeof(e.name), "%s", "app.bin");
    e.who = ao_spy();

    QASM_DISPATCH(AO_Storage, &e.super, 0U);

    /* It answered. */
    const QEvt * const rsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(rsp, "the manifest request went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_DESC_RSP_SIG, (int)rsp->sig);

    /* And it left the slot free. */
    ask_open("app.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
}

/* ---- The app data folder ----------------------------------------------------- */

/* https://docs.kode.diy/sdk/kdrv/apps: one fields event, then zero or
 * KODE_APP_ICON_PIECES icon events, then the end marker - to whoever asked,
 * never on the bus. The
 * statuses are the whole point of the reply: every case below reads one, and
 * the conversation has to close even when there is nothing to say. */

/** @brief Post APPDATA_REQ_SIG for @p project with the spy as the asker. */
static void ask_appdata(const char *project)
{
    static AppDataReqEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(APPDATA_REQ_SIG);
    (void)snprintf(e.project, sizeof(e.project), "%s", project);
    e.who = ao_spy();

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief The icon as the asker received it: the pieces, laid end to end. */
static uint8_t s_got_icon[KAPP_ICON_BYTES];

/**
 * @brief Take the fields event and assert the conversation closes.
 * @param icons_expected How many icon events must arrive before the end; the
 *        pieces are kept in s_got_icon.
 * @return The fields event, still owned by the spy.
 */
static const AppDataFieldsEvt *take_fields(uint8_t icons_expected)
{
    const QEvt *ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "no fields event");
    TEST_ASSERT_EQUAL_INT(APPDATA_FIELDS_SIG, (int)ev->sig);
    const AppDataFieldsEvt *f = (const AppDataFieldsEvt *)ev;
    (void)memset(s_got_icon, 0, sizeof(s_got_icon));
    for ( uint8_t i = 0U; i < icons_expected; ++i )
    {
        const QEvt *ic = ao_spy_take();
        TEST_ASSERT_NOT_NULL(ic);
        TEST_ASSERT_EQUAL_INT(APPDATA_ICON_SIG, (int)ic->sig);
        TEST_ASSERT_EQUAL_UINT8(i, ((const AppDataIconEvt *)ic)->seq);
        (void)memcpy(&s_got_icon[(size_t)i * KODE_APP_ICON_PIECE],
                     ((const AppDataIconEvt *)ic)->data, KODE_APP_ICON_PIECE);
    }
    const QEvt *end = ao_spy_take();
    TEST_ASSERT_NOT_NULL(end);
    TEST_ASSERT_EQUAL_INT(APPDATA_END_SIG, (int)end->sig);
    return f;
}

static const char JSON_OK[] =
    "{\"kode\":\"1\",\"name\":\"Scope\",\"version\":\"0.4\",\"color\":\"#8E8E93\"}";

TEST_CASE("no folder anywhere answers none and closes", "[storage_ao][appdata]")
{
    storage_fresh();

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_NONE, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_NONE, f->json_status);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_NONE, f->icon_status);
}

TEST_CASE("a folder with app.json and no icon", "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_OK, f->json_status);
    TEST_ASSERT_EQUAL_STRING("Scope", f->name);
    TEST_ASSERT_TRUE(f->color_valid);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_NONE, f->icon_status);
}

TEST_CASE("a folder with a 128 px icon streams it in pieces, byte for byte",
          "[storage_ao][appdata]")
{
    static uint8_t icon[KAPP_ICON_BYTES];

    storage_fresh();
    for ( size_t i = 0U; sizeof(icon) > i; ++i )
    {
        icon[i] = (uint8_t)((i * 31U) + (i >> 8));
    }
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", icon, sizeof(icon));

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_OK, f->icon_status);
    TEST_ASSERT_EQUAL_MEMORY(icon, s_got_icon, sizeof(icon));
}

TEST_CASE("a folder with a 64 px icon answers the 128 px icon it doubles to",
          "[storage_ao][appdata]")
{
    static uint8_t icon[KAPP_ICON_HALF_BYTES];
    uint32_t const colour_bytes = (uint32_t)KAPP_ICON_HALF_W * KAPP_ICON_HALF_H * 2U;

    storage_fresh();
    for ( uint32_t y = 0U; KAPP_ICON_HALF_H > y; ++y )
    {
        for ( uint32_t x = 0U; KAPP_ICON_HALF_W > x; ++x )
        {
            uint32_t const at = (y * KAPP_ICON_HALF_W) + x;
            uint16_t const c  = (uint16_t)(0x1234U + (y * 251U) + (x * 7U));

            icon[at * 2U]          = (uint8_t)(c & 0xFFU);
            icon[(at * 2U) + 1U]   = (uint8_t)(c >> 8);
            icon[colour_bytes + at] = (uint8_t)(0x5AU ^ ((y * 13U) + x));
        }
    }
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", icon, sizeof(icon));

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_OK, f->icon_status);
    for ( uint32_t y = 0U; KAPP_ICON_H > y; ++y )
    {
        for ( uint32_t x = 0U; KAPP_ICON_W > x; ++x )
        {
            uint32_t const at   = (y * KAPP_ICON_W) + x;
            uint32_t const from = ((y / 2U) * KAPP_ICON_HALF_W) + (x / 2U);

            TEST_ASSERT_EQUAL_HEX8_MESSAGE(icon[from * 2U], s_got_icon[at * 2U],
                                           "colour, low byte");
            TEST_ASSERT_EQUAL_HEX8_MESSAGE(icon[(from * 2U) + 1U],
                                           s_got_icon[(at * 2U) + 1U],
                                           "colour, high byte");
            TEST_ASSERT_EQUAL_HEX8_MESSAGE(icon[colour_bytes + from],
                                           s_got_icon[((uint32_t)KAPP_ICON_W * KAPP_ICON_H * 2U) + at],
                                           "alpha");
        }
    }
}

TEST_CASE("an icon of a size that is neither is refused with size",
          "[storage_ao][appdata]")
{
    static uint8_t icon[KAPP_ICON_BYTES + 1U];
    static const size_t BAD[] = { 1U, KAPP_ICON_HALF_BYTES - 1U,
                                  KAPP_ICON_HALF_BYTES + 1U,
                                  (KAPP_ICON_HALF_BYTES + KAPP_ICON_BYTES) / 2U,
                                  KAPP_ICON_BYTES - 1U, KAPP_ICON_BYTES + 1U };

    for ( size_t i = 0U; (sizeof(BAD) / sizeof(BAD[0])) > i; ++i )
    {
        storage_fresh();
        fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                               sizeof(JSON_OK) - 1U);
        fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", icon, BAD[i]);

        ask_appdata("scope");

        TEST_ASSERT_EQUAL_UINT8_MESSAGE(APPDATA_ICON_SIZE,
                                        take_fields(0U)->icon_status,
                                        "a length that is neither size was taken");
    }
}

TEST_CASE("the icon key names a file that is not there",
          "[storage_ao][appdata]")
{
    static const char j[] = "{\"kode\":\"1\",\"icon\":\"images/x.k64\"}";

    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", j, sizeof(j) - 1U);

    ask_appdata("scope");

    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_PATH, take_fields(0U)->icon_status);
}

TEST_CASE("a bad revision and a too-long json are reported, not drawn",
          "[storage_ao][appdata]")
{
    static const char j[] = "{\"kode\":\"9\",\"name\":\"Scope\"}";
    static char       big[KAPP_DATA_JSON_MAX + 8U];

    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", j, sizeof(j) - 1U);

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_REVISION, f->json_status);
    TEST_ASSERT_EQUAL_STRING("", f->name);

    (void)memset(big, ' ', sizeof(big));
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", big, sizeof(big));

    ask_appdata("scope");

    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_SIZE, take_fields(0U)->json_status);
}

TEST_CASE("the internal folder wins over the card's, whole",
          "[storage_ao][appdata]")
{
    static const char card[] = "{\"kode\":\"1\",\"name\":\"Card\",\"version\":\"9\"}";
    static const char fs[]   = "{\"kode\":\"1\",\"name\":\"Board\"}";

    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", card,
                           sizeof(card) - 1U);
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", fs,
                           sizeof(fs) - 1U);

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);
    TEST_ASSERT_EQUAL_STRING("Board", f->name);
    TEST_ASSERT_EQUAL_STRING("", f->version);   /* not merged from the card */
}

/* A folder is there only when it has its app.json: an empty or icon-only one,
 * which a failed put or a copy cut short can leave, is no data, and does not
 * hide a complete folder on the other medium. */
static const uint8_t ICON_STUB[16] = { 0x5AU };

TEST_CASE("an icon-only internal folder does not hide a complete one on the card",
          "[storage_ao][appdata]")
{
    static const char card[] = "{\"kode\":\"1\",\"name\":\"Card\"}";

    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", ICON_STUB, sizeof(ICON_STUB));
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", card,
                           sizeof(card) - 1U);

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_SD, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_OK, f->json_status);
    TEST_ASSERT_EQUAL_STRING("Card", f->name);
}

TEST_CASE("an empty internal folder does not hide a complete one on the card",
          "[storage_ao][appdata]")
{
    static const char card[] = "{\"kode\":\"1\",\"name\":\"Card\"}";
    char              dir[512];

    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/scope/gone", "x", 1U);
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsdata/scope/gone",
                   fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, unlink(dir));
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", card,
                           sizeof(card) - 1U);

    ask_appdata("scope");

    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_SD, take_fields(0U)->medium);
}

TEST_CASE("a folder with no app.json on any medium reads as no data, icon and all",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", ICON_STUB, sizeof(ICON_STUB));
    fake_media_put_sd_path(".kode/appsdata/scope/icon.k64", ICON_STUB, sizeof(ICON_STUB));

    ask_appdata("scope");

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_NONE, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_NONE, f->json_status);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_NONE, f->icon_status);
}

TEST_CASE("a card folder alone is found with medium=sd", "[storage_ao][appdata]")
{
    static const char card[] = "{\"kode\":\"1\",\"name\":\"Card\"}";

    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", card,
                           sizeof(card) - 1U);

    ask_appdata("scope");

    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_SD, take_fields(0U)->medium);
}

TEST_CASE("a folder is not read over a transfer that outlasts its wait",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    make_file("app.bin", 512U);

    ask_open("app.bin");                 /* takes the reader slot */
    (void)take_open_status();

    ask_appdata("scope");
    wait_out_turn();

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_NONE, f->medium);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_BUSY, f->icon_status);
}

/* Every folder question gets its fields and its end marker, even on a dry
 * pool: the launcher asks one folder at a time and starts the next on the end
 * marker, so a question left unanswered stopped its icons for the rest of the
 * boot. The answer is the one a transfer gets - busy, nothing read - so a
 * client never reads the fields of the folder before. */
TEST_CASE("a folder the pool cannot answer is still answered busy, and closes",
          "[storage_ao][appdata]")
{
    const QEvt *held[POOL_HOLD_MAX];
    size_t      n = 0U;

    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    while ( POOL_HOLD_MAX > n )
    {
        AppDataFieldsEvt * const e =
            Q_NEW_X(AppDataFieldsEvt, 0U, APPDATA_FIELDS_SIG);
        if ( NULL == e )
        {
            break;
        }
        held[n] = &e->super;
        ++n;
    }
    ask_appdata("scope");
    for ( size_t i = 0U; i < n; ++i )
    {
        QF_gc(held[i]);
    }

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_NONE, f->medium);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_BUSY, f->icon_status);
}

/* The same promise from the asking side: a question the pool cannot carry
 * never reaches AO_Storage, and is answered busy straight back. */
TEST_CASE("a folder question the pool cannot carry is answered busy at once",
          "[storage_ao][appdata]")
{
    const QEvt *held[POOL_HOLD_MAX];
    size_t      n = 0U;

    storage_fresh();
    while ( POOL_HOLD_MAX > n )
    {
        AppDataReqEvt * const e = Q_NEW_X(AppDataReqEvt, 0U, APPDATA_REQ_SIG);
        if ( NULL == e )
        {
            break;
        }
        held[n] = &e->super;
        ++n;
    }
    appdata_request("scope", ao_spy());
    for ( size_t i = 0U; i < n; ++i )
    {
        QF_gc(held[i]);
    }

    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_BUSY, f->icon_status);
}

/* All the pieces or none: an icon that arrived in pieces would be drawn
 * wrong rather than not drawn, so a short pool is a refusal and not a
 * partial send. Another icon's pieces still held is the same shortage. */
TEST_CASE("an icon is not started when the icon pool is short: the read waits "
          "and is answered busy only after the bound", "[storage_ao][appdata]")
{
    static uint8_t icon[KAPP_ICON_BYTES];

    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", icon, sizeof(icon));

    AppDataIconEvt *held = hold_icon_block();

    ask_appdata("scope");
    (void)qf_support_tick(AO_Storage, TURN_STEPS - 5U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "answered before the bound");

    wait_out_turn();
    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_OK, f->json_status);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_BUSY, f->icon_status);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a read was answered twice");

    QF_gc(&held->super);
}

/* The terminal install's blocks are not the icon's: a transfer holding every
 * jumbo block does not delay a folder's icon at all. */
TEST_CASE("an icon does not wait for the jumbo pool", "[storage_ao][appdata]")
{
    static uint8_t icon[KAPP_ICON_BYTES];
    RecvDataEvt   *held[KQP_JUMBO_POOL_COUNT];

    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", icon, sizeof(icon));
    for ( unsigned i = 0U; KQP_JUMBO_POOL_COUNT > i; ++i )
    {
        held[i] = Q_NEW_X(RecvDataEvt, 0U, RECV_DATA_SIG);
        TEST_ASSERT_NOT_NULL_MESSAGE(held[i], "the jumbo pool is smaller than "
                                              "the board's");
    }

    ask_appdata("scope");

    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_OK,
                            take_fields(KODE_APP_ICON_PIECES)->icon_status);

    for ( unsigned i = 0U; KQP_JUMBO_POOL_COUNT > i; ++i )
    {
        QF_gc(&held[i]->super);
    }
}

/* ---- Deleting one app's data folder ----------------------------------------- */

/** @brief Post APPDATA_RM_REQ_SIG for @p project with the spy as the asker. */
static void ask_appdata_rm(const char *project)
{
    static AppDataReqEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(APPDATA_RM_REQ_SIG);
    (void)snprintf(e.project, sizeof(e.project), "%s", project);
    e.who = ao_spy();

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief Take the delete's verdict; every request is answered. */
static kode_status_t take_rm_status(void)
{
    const QEvt *ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the delete went unanswered");
    TEST_ASSERT_EQUAL_INT(APPDATA_RM_RSP_SIG, (int)ev->sig);
    return (kode_status_t)((const AppDataRmRspEvt *)ev)->status;
}

/* The app data folder (https://docs.kode.diy/sdk/kdrv/apps), and the one rule in it with a bench
 * measurement behind it: the console writes and deletes on the internal
 * partition, because a counterfeit card fails every write and poisons the
 * reads that follow. A card folder of the same name is left exactly where it
 * was, and said so in the log. */
TEST_CASE("appdata_rm removes the internal folder and nothing on the card",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_appdata_rm("scope");

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/scope/app.json"));
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(),
                                            ".kode/appsdata/scope/app.json"));
}

/* An `icon` may point one level down (section B), so the delete reaches one
 * level down - and the folder still goes, which an rmdir of a directory that
 * is not empty would not have done. */
TEST_CASE("appdata_rm empties one level of subfolder as well",
          "[storage_ao][appdata]")
{
    static const uint8_t icon[8] = { 0U };

    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/scope/images/scope.k64", icon,
                           sizeof(icon));

    ask_appdata_rm("scope");

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_FALSE(fake_media_file_exists(
        fake_media_fs_dir(), ".kode/appsdata/scope/images/scope.k64"));
}

/* The same firmware, a delete first: the volume is mounted by the delete. */
TEST_CASE("appdata_rm mounts the internal FAT when nothing has",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    kdrv_storage_unmount(KDRV_MEDIUM_FS);
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_FS));

    ask_appdata_rm("scope");

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_FS));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/scope/app.json"));
}

/* A partition that will not mount is refused, and the folder is not touched. */
TEST_CASE("appdata_rm whose mount fails answers an error and keeps the folder",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    kdrv_storage_unmount(KDRV_MEDIUM_FS);
    fake_fs_mount_set_fails(true);

    ask_appdata_rm("scope");

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, take_rm_status());
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_FS));
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(),
                                            ".kode/appsdata/scope/app.json"));
}

/* The mount formats what will not mount, so a name that cannot be a folder
 * never reaches it. */
TEST_CASE("appdata_rm of a name that cannot be a folder never mounts",
          "[storage_ao][appdata]")
{
    storage_fresh();
    kdrv_storage_unmount(KDRV_MEDIUM_FS);

    ask_appdata_rm("bad/name");

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, take_rm_status());
    TEST_ASSERT_EQUAL_UINT(0U, fake_fs_mount_calls());
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_FS));
}

/* Nothing to delete is still an answer: the console closes its command on
 * this event and on nothing else. */
TEST_CASE("a delete of a folder that is not there is refused, and answered",
          "[storage_ao][appdata]")
{
    storage_fresh();

    ask_appdata_rm("scope");

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, take_rm_status());
}

/* A folder is never worth displacing a transfer, and the delete says which of
 * the two refusals it is - an operator whose `appdata_rm` was refused while a
 * file streamed needs to know to type it again. */
TEST_CASE("a delete is refused when the transfer in flight outlasts its wait",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    make_file("app.bin", 512U);

    ask_open("app.bin");                 /* takes the reader slot */
    (void)take_open_status();

    ask_appdata_rm("scope");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "refused before it had waited");
    wait_out_turn();

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_rm_status());
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(),
                                            ".kode/appsdata/scope/app.json"));
}

TEST_CASE("a delete that meets a transfer waits for it and runs when it ends",
          "[storage_ao][appdata][turn]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    hold_reader();

    ask_appdata_rm("scope");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "answered while the transfer ran");
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(),
                                            ".kode/appsdata/scope/app.json"));

    release_reader();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/scope"));
}

/* An asker with a delete in flight takes only the answer that names it. */
TEST_CASE("appdata_rm answers with the project it was asked about",
          "[storage_ao][appdata]")
{
    storage_fresh();

    ask_appdata_rm("scope");

    const QEvt * const ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL(ev);
    TEST_ASSERT_EQUAL_INT(APPDATA_RM_RSP_SIG, (int)ev->sig);
    TEST_ASSERT_EQUAL_STRING("scope", ((const AppDataRmRspEvt *)ev)->project);
}

/* An app's files lie in a tree of their own beside the data folders, one
 * folder a project, on each medium's root. */
TEST_CASE("the files folder of a project is under .kode/appsfiles on each medium",
          "[storage_ao][appdata]")
{
    char out[APPDATA_FOLDER_MAX];

    TEST_ASSERT_TRUE(app_folder_path(out, sizeof(out), APPDATA_MEDIUM_FS,
                                     APP_TREE_FILES, "scope"));
    TEST_ASSERT_EQUAL_STRING("/storage" APPFILES_TREE "/scope", out);
    TEST_ASSERT_TRUE(app_folder_path(out, sizeof(out), APPDATA_MEDIUM_SD,
                                     APP_TREE_FILES, "scope"));
    TEST_ASSERT_EQUAL_STRING("/sdcard/.kode/appsfiles/scope", out);
    TEST_ASSERT_TRUE(app_folder_path(out, sizeof(out), APPDATA_MEDIUM_FS,
                                     APP_TREE_DATA, "scope"));
    TEST_ASSERT_EQUAL_STRING("/storage/.kode/appsdata/scope", out);
    TEST_ASSERT_FALSE(app_folder_path(out, sizeof(out), APPDATA_MEDIUM_FS,
                                      APP_TREE_FILES, "bad/name"));
}

/* The files tree is one letter longer than the data tree, and the buffer
 * every caller sizes by holds its longest folder to the last byte. */
TEST_CASE("the longest project name fits the folder buffer",
          "[storage_ao][appdata]")
{
    static const char longest[] = "abcdefghijklmnopqrstuvwxyz01234";   /* 31 */
    char out[APPDATA_FOLDER_MAX];

    TEST_ASSERT_TRUE(app_folder_path(out, sizeof(out), APPDATA_MEDIUM_FS,
                                     APP_TREE_FILES, longest));
    TEST_ASSERT_EQUAL_size_t(APPDATA_FOLDER_MAX - 1U, strlen(out));
    TEST_ASSERT_FALSE(app_folder_path(out, sizeof(out) - 1U, APPDATA_MEDIUM_FS,
                                      APP_TREE_FILES, longest));
    TEST_ASSERT_TRUE(appdata_folder_path(out, sizeof(out), APPDATA_MEDIUM_FS,
                                         longest));
}

/* A pass of the delete holds eight entries; a folder holds what its app put
 * there, so the passes repeat until one is not cut. */
TEST_CASE("a folder of 64 files and one subfolder of 10 is removed whole and answers KODE_OK",
          "[storage_ao][appdata]")
{
    char name[64];

    storage_fresh();
    for ( unsigned i = 0U; 64U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), ".kode/appsdata/scope/f%02u.bin", i);
        fake_media_put_fs_path(name, "x", 1U);
    }
    for ( unsigned i = 0U; 10U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), ".kode/appsdata/scope/sub/g%02u.bin", i);
        fake_media_put_fs_path(name, "y", 1U);
    }

    ask_appdata_rm("scope");

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/scope"));
}

/* Any number of entries, still one subfolder deep: a second level is not the
 * format's, and the delete says the folder stayed. */
TEST_CASE("a folder two subfolders deep is still refused as before",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/scope/a/b/deep.bin", "x", 1U);

    ask_appdata_rm("scope");

    TEST_ASSERT_EQUAL_INT(KODE_IO_ERROR, take_rm_status());
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(),
                                            ".kode/appsdata/scope/a/b/deep.bin"));
}

/* ---- Taking every file of one app ------------------------------------------- */

/* An erase leaves nothing of the app on either medium: the images at a
 * medium's root that say they are that project, whatever they are called, and
 * the data folder. One file a step, one answer to whoever asked, and the
 * answer says what went and what stayed on each medium. */

/** @brief ESP_CHIP_ID_ESP32S3: another chip's firmware, for the clear's cases. */
#define CHIP_ESP32S3  0x0009U

/** @brief An image prefix built for @p chip whose IDF descriptor names @p project. */
static const uint8_t *image_for(const char *project, uint16_t chip)
{
    static uint8_t prefix[KAPP_PREFIX_LEN];
    esp_app_desc_t desc;

    (void)memset(prefix, 0xFF, sizeof(prefix));
    prefix[0] = KAPP_IMAGE_MAGIC;
    prefix[KAPP_IMAGE_CHIP_OFF]      = (uint8_t)(chip & 0xFFU);
    prefix[KAPP_IMAGE_CHIP_OFF + 1U] = (uint8_t)(chip >> 8U);
    (void)memset(&desc, 0, sizeof(desc));
    desc.magic_word = ESP_APP_DESC_MAGIC_WORD;
    (void)snprintf(desc.project_name, sizeof(desc.project_name), "%s", project);
    (void)memcpy(&prefix[KAPP_IDF_DESC_OFF], &desc, sizeof(desc));
    return prefix;
}

/** @brief An image prefix of a P4 app whose IDF descriptor names @p project. */
static const uint8_t *image_of(const char *project)
{
    return image_for(project, (uint16_t)KAPP_CHIP_ESP32P4);
}

/** @brief Put an image of @p project at the internal partition's root. */
static void put_fs_image(const char *name, const char *project)
{
    fake_media_put_fs_path(name, image_of(project), KAPP_PREFIX_LEN);
}

/** @brief Put an image of @p project at the card's root. */
static void put_sd_image(const char *name, const char *project)
{
    fake_media_put_sd_path(name, image_of(project), KAPP_PREFIX_LEN);
}

/** @brief Whether @p name is at the internal partition's root. */
static bool on_fs(const char *name)
{
    return fake_media_file_exists(fake_media_fs_dir(), name);
}

/** @brief Whether @p name is at the card's root. */
static bool on_sd(const char *name)
{
    return fake_media_file_exists(fake_media_sd_dir(), name);
}

/** @brief Post STORAGE_APP_WIPE_REQ_SIG for @p project with the spy as the asker. */
static void ask_wipe(const char *project)
{
    static AppDataReqEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_APP_WIPE_REQ_SIG);
    (void)snprintf(e.project, sizeof(e.project), "%s", project);
    e.who = ao_spy();

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief Steps a wipe may take before a case calls it silent: far more than
 *         the files any case plants. */
#define WIPE_STEPS_MAX  64U

/** @brief Let the wipe walk its files, one a step, and take its one answer. */
static const StorageAppWipeRspEvt *take_wipe(void)
{
    for ( uint32_t i = 0U; (WIPE_STEPS_MAX > i) && (0U == ao_spy_count()); ++i )
    {
        (void)qf_support_pump(AO_Storage, 8U);
    }

    const QEvt *ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the wipe went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_APP_WIPE_RSP_SIG, (int)ev->sig);
    return (const StorageAppWipeRspEvt *)ev;
}

/* The file's name says nothing: a copy the person renamed is the app all the
 * same, and a file that carries the app's name with another project inside is
 * not. */
TEST_CASE("an app wipe removes every image of the project on both media, "
          "whatever the file is called", "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_fs_image("demo.bin", "demo");
    put_fs_image("renamed.bin", "demo");
    put_fs_image("other.bin", "other");
    fake_media_put_fs_file("notes.txt", "demo");
    put_sd_image("copy-of-demo.bin", "demo");
    put_sd_image("demo2.bin", "scope");

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_STRING("demo", r->project);
    TEST_ASSERT_TRUE(r->fs.present);
    TEST_ASSERT_EQUAL_UINT8(2U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.left);
    TEST_ASSERT_TRUE(r->sd.present);
    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->sd.left);
    TEST_ASSERT_FALSE(on_fs("demo.bin"));
    TEST_ASSERT_FALSE(on_fs("renamed.bin"));
    TEST_ASSERT_FALSE(on_sd("copy-of-demo.bin"));
    TEST_ASSERT_TRUE_MESSAGE(on_fs("other.bin"), "another app's image went");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("notes.txt"), "a file that is no image went");
    TEST_ASSERT_TRUE_MESSAGE(on_sd("demo2.bin"), "another app's image went");
}

/* An erase asked while a transfer runs - the card's check at start-up, the
 * launcher saving its list - waits for it as a delete does: refused at once
 * it would leave the app's files behind an image that is already gone. */
TEST_CASE("an app wipe that meets a transfer waits for it and runs when it ends",
          "[storage_ao][wipe][turn]")
{
    storage_fresh();
    put_fs_image("demo.bin", "demo");
    hold_reader();

    ask_wipe("demo");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "answered while the transfer ran");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("demo.bin"), "wiped under the transfer");

    release_reader();
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(1U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.left);
    TEST_ASSERT_FALSE(on_fs("demo.bin"));
}

/* The OS image and the coprocessor's are skipped by name before anything is
 * read: no descriptor, however it reads, puts them within reach of an erase. */
TEST_CASE("an app wipe never takes the OS image nor the coprocessor's",
          "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_fs_image("kodeos.bin", "demo");
    put_fs_image("c5_slave.bin", "demo");
    put_sd_image("kodeos.bin", "demo");
    put_sd_image("KODEOS.BIN", "demo");

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->sd.files);
    TEST_ASSERT_TRUE(on_fs("kodeos.bin"));
    TEST_ASSERT_TRUE(on_fs("c5_slave.bin"));
    TEST_ASSERT_TRUE(on_sd("kodeos.bin"));
}

TEST_CASE("an app wipe takes the data folder on both media",
          "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_sd_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_sd_path(".kode/appsdata/other/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->sd.folder);
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_FALSE(on_sd(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_TRUE_MESSAGE(on_sd(".kode/appsdata/other/app.json"),
                             "another app's folder went");
}

/**
 * @brief Let the wipe walk its files while the card's worker runs each call
 *        the wipe asks of it, and take the wipe's one answer.
 */
static const StorageAppWipeRspEvt *take_wipe_with_card(void)
{
    for ( uint32_t i = 0U; (WIPE_STEPS_MAX > i) && (0U == ao_spy_count()); ++i )
    {
        (void)qf_support_pump(AO_Storage, 8U);
        (void)run_sd_job();
    }
    return take_wipe();
}

/** @brief The data lines the card is mounted on now. */
static int32_t sd_width(void)
{
    int32_t width = 0;

    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width));
    return width;
}

/* The counterfeit cards some units shipped with list and read their files on
 * four lines and fail a delete there, and delete on one. The first delete
 * that fails takes the card to one line, and the image is tried once more
 * there: the app goes the first time it is asked to. */
TEST_CASE("an app wipe whose image on the card will not go on four lines takes "
          "it on one", "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_sd_image("demo.bin", "demo");
    fake_sdmmc_fail_removes(4U);

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe_with_card();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0U, r->sd.left, "the image was said as left");
    TEST_ASSERT_FALSE_MESSAGE(on_sd("demo.bin"), "the image stayed on the card");
    TEST_ASSERT_EQUAL_INT32(1, sd_width());
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
}

/* The same card when the first thing to go is the app's data folder. */
TEST_CASE("an app wipe whose data folder on the card will not go on four lines "
          "takes it on one", "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_sdmmc_fail_removes(4U);

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe_with_card();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_NONE, r->fs.folder);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->sd.folder);
    TEST_ASSERT_FALSE(on_sd(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_EQUAL_INT32(1, sd_width());
}

/* One more try, and no more: a card that deletes nothing on one line either
 * keeps the image, said as left, and is not counted as a card that takes a
 * write. */
TEST_CASE("an app wipe whose image on the card will not go on one line either "
          "says it was left", "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_sd_image("demo.bin", "demo");
    fake_sdmmc_fail_removes(1U);
    fake_klog_reset();

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe_with_card();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(0U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.left);
    TEST_ASSERT_TRUE(on_sd("demo.bin"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, log_count("tried once more"),
                                   "the image was tried more than once more");
    TEST_ASSERT_EQUAL_UINT(1U, log_count("would not go"));
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
}

/* A data folder that will not go on one line either leaves the card owing a
 * remount when the wipe ends: the wipe pays it, so no later read of the card
 * meets what the failed delete left in FATFS. */
TEST_CASE("an app wipe whose data folder on the card will not go on one line "
          "either mounts the card again when it ends", "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_sdmmc_fail_removes(1U);
    fake_klog_reset();

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe_with_card();
    settle_card();

    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->sd.folder);
    TEST_ASSERT_TRUE(on_sd(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, log_count("the card is mounted again"),
        "the remount the last failed delete owed was not paid");
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
}

/* Nothing there is an answer too, and not a failure: the asker decides what
 * an app with no file and no folder means. */
TEST_CASE("an app wipe that finds nothing says so on both media",
          "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_fs_image("other.bin", "other");

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_TRUE(r->fs.present);
    TEST_ASSERT_TRUE(r->sd.present);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_NONE, r->fs.folder);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_NONE, r->sd.folder);
    TEST_ASSERT_TRUE(on_fs("other.bin"));
}

/* A board with no card still loses the app: the card is said absent, and the
 * partition is cleaned as if it were the only medium there is. */
TEST_CASE("an app wipe with no card cleans the partition and says the card is absent",
          "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(false);
    put_fs_image("demo.bin", "demo");
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_FALSE(r->sd.present);
    TEST_ASSERT_EQUAL_UINT8(1U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_FALSE(on_fs("demo.bin"));
}

/* A folder the format does not describe (two levels down) does not empty, and
 * the answer says the folder is still there instead of calling the app gone. */
TEST_CASE("an app wipe says a folder that would not empty was left",
          "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/demo/a/b/deep.bin", "x", 1U);

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->fs.folder);
}

/* A file too short to hold a descriptor names no project, so it is nobody's
 * and it stays. */
TEST_CASE("an app wipe leaves a file too short to say what it is",
          "[storage_ao][wipe]")
{
    storage_fresh();
    fake_media_put_fs_path("demo.bin", "demo", 4U);

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_TRUE(on_fs("demo.bin"));
}

/* An image whose descriptor names no project is nobody's: a wipe asked with
 * no name must not take every such file for its own. */
TEST_CASE("an app wipe with no name takes no file", "[storage_ao][wipe]")
{
    storage_fresh();
    put_fs_image("blank.bin", "");
    put_fs_image("demo.bin", "demo");

    ask_wipe("");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_TRUE(on_fs("blank.bin"));
    TEST_ASSERT_TRUE(on_fs("demo.bin"));
}

/* The driver has one reader for the whole system: a wipe under a transfer
 * would read descriptors through the handle the transfer holds. It waits for
 * the transfer, and one that outlasts the bound refuses it. */
TEST_CASE("an app wipe whose transfer never ends is refused, and touches nothing",
          "[storage_ao][wipe][turn]")
{
    storage_fresh();
    put_fs_image("demo.bin", "demo");
    make_file("held.bin", 16U);
    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ask_wipe("demo");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "refused before it had waited");
    wait_out_turn();
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_DENIED, r->status);
    TEST_ASSERT_TRUE(on_fs("demo.bin"));
}

/* One file a step: the request's own step reads nothing, so three images are
 * never three descriptor reads and three deletes in one go. */
TEST_CASE("an app wipe reads no file in the step that asks for it",
          "[storage_ao][wipe]")
{
    storage_fresh();
    put_fs_image("a.bin", "demo");
    put_fs_image("b.bin", "demo");
    put_fs_image("c.bin", "demo");

    ask_wipe("demo");

    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the wipe answered in one step");
    TEST_ASSERT_TRUE(on_fs("a.bin"));
    TEST_ASSERT_TRUE(on_fs("b.bin"));
    TEST_ASSERT_TRUE(on_fs("c.bin"));

    TEST_ASSERT_EQUAL_UINT8(3U, take_wipe()->fs.files);
}

/* While the wipe walks, the reader is its own: a manifest or an open that
 * arrives between two files is refused, as under any transfer. */
TEST_CASE("an open is refused while an app wipe is walking",
          "[storage_ao][wipe]")
{
    storage_fresh();
    put_fs_image("a.bin", "demo");
    put_fs_image("b.bin", "demo");

    ask_wipe("demo");
    ask_open("a.bin");

    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_open_status());
    TEST_ASSERT_EQUAL_UINT8(2U, take_wipe()->fs.files);
}

/* ---- Taking every app's files but one ------------------------------------- */

/* The factory reset's request: the same walk as one app's wipe, with the match
 * turned round. Every image at a medium's root whose descriptor names a
 * project other than the one kept goes, and every data folder but the kept
 * one's, on both media and whether an app is installed behind it or not.
 * What names no project, kodeOS's image and the coprocessor's stay, and so
 * does every file that is no image. */

/** @brief The running image's project the next clear reads; "" fails the read. */
static const char *s_running = "kodeos";

/** @brief kdrv_running_desc() for the clear: names s_running. */
static kode_status_t stub_running_desc(kdrv_slot_desc_t *out, int calls)
{
    (void)calls;
    (void)memset(out, 0, sizeof(*out));
    if ( '\0' == s_running[0] )
    {
        return KODE_ERROR;
    }
    (void)snprintf(out->project, sizeof(out->project), "%s", s_running);
    return KODE_OK;
}

/** @brief Post the clear of every app's files but @p keep's, the spy asking,
 *         with @p running the running image's project ("" for none read). */
static void ask_clear_running(const char *keep, const char *running)
{
    static AppDataReqEvt e;

    s_running = running;
    kdrv_running_desc_Stub(&stub_running_desc);
    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_APP_WIPE_REQ_SIG);
    (void)snprintf(e.project, sizeof(e.project), "%s", keep);
    e.others = true;
    e.who    = ao_spy();

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief Post the clear of every app's files but @p keep's, kodeOS running. */
static void ask_clear(const char *keep)
{
    ask_clear_running(keep, "kodeos");
}

TEST_CASE("a clear takes every app image but the kept one's, on both media",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_fs_image("welcome.bin", "welcome");
    put_fs_image("demo.bin", "demo");
    put_fs_image("blank.bin", "");
    put_fs_image("kodeos.bin", "kodeos");
    put_fs_image("c5_slave.bin", "kode_c5");
    fake_media_put_fs_file("notes.txt", "demo");
    put_sd_image("welcome.bin", "welcome");
    put_sd_image("scope.bin", "scope");
    put_sd_image("renamed.bin", "demo");
    fake_media_put_sd_path("photo.jpg", "jpeg", 4U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_STRING("welcome", r->project);
    TEST_ASSERT_TRUE(r->fs.present);
    TEST_ASSERT_EQUAL_UINT8(1U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.left);
    TEST_ASSERT_TRUE(r->sd.present);
    TEST_ASSERT_EQUAL_UINT8(2U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->sd.left);
    TEST_ASSERT_FALSE(on_fs("demo.bin"));
    TEST_ASSERT_FALSE(on_sd("scope.bin"));
    TEST_ASSERT_FALSE(on_sd("renamed.bin"));
    TEST_ASSERT_TRUE_MESSAGE(on_fs("welcome.bin"), "the kept app's image went");
    TEST_ASSERT_TRUE_MESSAGE(on_sd("welcome.bin"), "the kept app's source went");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("blank.bin"), "an image of nobody went");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("kodeos.bin"), "the OS image went");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("c5_slave.bin"), "the C5 image went");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("notes.txt"), "a file of the user's went");
    TEST_ASSERT_TRUE_MESSAGE(on_sd("photo.jpg"), "a file of the user's went");
}

/* An orphan folder has a name no app holds: the clear lists the two trees
 * instead of asking for names, so it goes as an installed app's does. */
TEST_CASE("a clear takes every data folder but the kept one's, orphans "
          "included, on both media", "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/welcome/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/ghost/notes.txt", "x", 1U);
    fake_media_put_sd_path(".kode/appsdata/welcome/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_sd_path(".kode/appsdata/scope/data/log.txt", "x", 1U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->sd.folder);
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/ghost/notes.txt"));
    TEST_ASSERT_FALSE(on_sd(".kode/appsdata/scope/app.json"));
    TEST_ASSERT_FALSE(on_sd(".kode/appsdata/scope/data/log.txt"));
    TEST_ASSERT_TRUE_MESSAGE(on_fs(".kode/appsdata/welcome/app.json"),
                             "the kept app's folder went");
    TEST_ASSERT_TRUE_MESSAGE(on_sd(".kode/appsdata/welcome/app.json"),
                             "the kept app's card folder went");
}

/* No card is no failure: the partition is cleared and the card said absent. */
TEST_CASE("a clear with no card clears the partition and says the card is absent",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(false);
    put_fs_image("demo.bin", "demo");
    fake_media_put_fs_path(".kode/appsdata/ghost/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_FALSE(r->sd.present);
    TEST_ASSERT_EQUAL_UINT8(1U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_FALSE(on_fs("demo.bin"));
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/ghost/app.json"));
}

/* A reset with no welcome app keeps nothing: every app's image and folder go,
 * and an image that names no project still stays. */
TEST_CASE("a clear that keeps no name takes every app's files",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    put_fs_image("welcome.bin", "welcome");
    put_fs_image("blank.bin", "");
    fake_media_put_fs_path(".kode/appsdata/welcome/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_clear("");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(1U, r->fs.files);
    TEST_ASSERT_FALSE(on_fs("welcome.bin"));
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/welcome/app.json"));
    TEST_ASSERT_TRUE(on_fs("blank.bin"));
}

/* At the pace of a wipe: the asking step touches nothing, and a folder goes in
 * a step of its own, as an image does. */
TEST_CASE("a clear deletes nothing in the step that asks for it",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    put_fs_image("a.bin", "demo");
    fake_media_put_fs_path(".kode/appsdata/ghost/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_clear("welcome");

    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the clear answered in one step");
    TEST_ASSERT_TRUE(on_fs("a.bin"));
    TEST_ASSERT_TRUE(on_fs(".kode/appsdata/ghost/app.json"));

    (void)take_wipe();
    TEST_ASSERT_FALSE(on_fs("a.bin"));
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/ghost/app.json"));
}

/* A folder that will not empty is said: the answer does not call it gone. */
TEST_CASE("a clear says a folder that would not empty was left",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/ghost/a/b/deep.bin", "x", 1U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->fs.folder);
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/demo/app.json"));
}

/* An app's image, to a clear, is one this board could run: a firmware built
 * for another chip is the user's file, whatever project it names. */
TEST_CASE("a clear keeps another chip's firmware", "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_sd_image("demo.bin", "demo");
    fake_media_put_sd_path("esp32-relay.bin", image_for("relay", CHIP_ESP32S3),
                           KAPP_PREFIX_LEN);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->sd.left);
    TEST_ASSERT_FALSE(on_sd("demo.bin"));
    TEST_ASSERT_TRUE_MESSAGE(on_sd("esp32-relay.bin"), "another chip's firmware went");
}

/* A second download of the update is kodeOS all the same: the running
 * system's project keeps it, whatever the file is called. */
TEST_CASE("a clear keeps an image of the running system under any name",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_sd_image("demo.bin", "demo");
    put_sd_image("kodeos-0.1.1.bin", "kodeos");
    put_fs_image("kodeos (1).bin", "kodeos");

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_TRUE_MESSAGE(on_sd("kodeos-0.1.1.bin"), "an update download went");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("kodeos (1).bin"), "an update download went");
}

/* The coprocessor's image is no app either, under any name. */
TEST_CASE("a clear keeps an image of the C5 under any name",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_sd_image("demo.bin", "demo");
    put_sd_image("c5_slave-old.bin", "kode_c5");

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.files);
    TEST_ASSERT_TRUE_MESSAGE(on_sd("c5_slave-old.bin"), "an old C5 image went");
}

/* Without the running system's own name no image can be told from it: the
 * clear takes none and says them left; the folders still go. */
TEST_CASE("a clear that cannot read the running image takes no image and "
          "says them left", "[storage_ao][wipe][clear]")
{
    storage_fresh();
    put_fs_image("demo.bin", "demo");
    put_fs_image("kodeos-copy.bin", "kodeos");
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_clear_running("welcome", "");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(2U, r->fs.left);
    TEST_ASSERT_TRUE(on_fs("demo.bin"));
    TEST_ASSERT_TRUE(on_fs("kodeos-copy.bin"));
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/demo/app.json"));
}

/* A folder the kept app's name in other letters is the kept app's to FAT,
 * and to a delete of it by path. */
TEST_CASE("a clear keeps the kept app's folder whatever its case",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/Welcome/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_TRUE_MESSAGE(on_fs(".kode/appsdata/Welcome/app.json"),
                             "the kept app's folder went");
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/demo/app.json"));
}

/* A name no data folder can have is not tried, and the medium says a folder
 * stayed. */
TEST_CASE("a clear leaves a folder whose name is too long and says so",
          "[storage_ao][wipe][clear]")
{
    static const char long_name[] =
        ".kode/appsdata/a-folder-name-of-thirty-two-chars/app.json";

    storage_fresh();
    fake_media_put_fs_path(long_name, JSON_OK, sizeof(JSON_OK) - 1U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->fs.folder);
    TEST_ASSERT_TRUE(on_fs(long_name));
}

/* An image the clear listed and cannot read may be an app's: it is said as
 * left, never passed over as nobody's. An empty file is what a counterfeit
 * card leaves of one: the name is there and nothing reads. */
TEST_CASE("a clear says an image it cannot read was left",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_sd_image("demo.bin", "demo");
    fake_media_put_sd_path("locked.bin", "", 0U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.files);
    TEST_ASSERT_EQUAL_UINT8(1U, r->sd.left);
}

/* A data tree that is there and will not read was never looked at: its
 * folders are said as left. */
TEST_CASE("a clear says a data tree that would not read was left",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata", "not a folder", 12U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->fs.folder);
}

/* A tree the volume will not resolve is not a missing one: its folders were
 * never looked at. */
TEST_CASE("a clear says a data tree that will not resolve was left and not looked at",
          "[storage_ao][wipe][clear]")
{
    char tree[512];

    storage_fresh();
    fake_media_put_fs_dir(".kode");
    (void)snprintf(tree, sizeof(tree), "%s/.kode/appsdata", fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, symlink("appsdata", tree));

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->fs.folder);
    TEST_ASSERT_TRUE(r->fs.cut);
}

/* An image the clear cannot name in a path is never looked at: said so. */
TEST_CASE("a clear says an image with a name too long was not looked at",
          "[storage_ao][wipe][clear]")
{
    char name[KODE_APP_FILE_MAX + 8U];

    storage_fresh();
    (void)memset(name, 'a', sizeof(name));
    (void)memcpy(&name[KODE_APP_FILE_MAX - 4U], ".bin", 5U);   /* KODE_APP_FILE_MAX chars */
    put_fs_image(name, "demo");

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_TRUE(r->fs.cut);
    TEST_ASSERT_TRUE(on_fs(name));
}

/* A root that will not read was never looked at: the medium is not said
 * present, and is said cut. */
TEST_CASE("a clear says a root that will not read was not present and was cut",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    TEST_ASSERT_EQUAL_INT(0, chmod(fake_media_sd_dir(), 0U));

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();
    (void)chmod(fake_media_sd_dir(), 0755U);

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_TRUE(r->fs.present);
    if ( 0U != geteuid() )   /* root reads whatever the mode says */
    {
        TEST_ASSERT_FALSE(r->sd.present);
        TEST_ASSERT_TRUE(r->sd.cut);
    }
}

/** @brief Steps a clear of many files may take: every step of the files step. */
#define CLEAR_STEPS_MAX  (KODE_RESET_FILES_STEPS + 16U)

/** @brief Let a long clear run to its one answer. */
static const StorageAppWipeRspEvt *take_long_wipe(void)
{
    for ( uint32_t i = 0U; (CLEAR_STEPS_MAX > i) && (0U == ao_spy_count()); ++i )
    {
        (void)qf_support_pump(AO_Storage, 8U);
    }
    const QEvt *ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the clear went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_APP_WIPE_RSP_SIG, (int)ev->sig);
    return (const StorageAppWipeRspEvt *)ev;
}

/** @brief Put @p n images of apps called app<i> at the partition's root. */
static void put_fs_apps(uint32_t n)
{
    char name[KODE_APP_FILE_MAX];
    char project[KODE_APP_PROJECT_MAX];

    for ( uint32_t i = 0U; i < n; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%u.bin", (unsigned)i);
        (void)snprintf(project, sizeof(project), "app%u", (unsigned)i);
        put_fs_image(name, project);
    }
}

/* More images than one walk keeps: the root is walked again once the first
 * walk's are gone, and the answer says the medium was looked at whole. */
TEST_CASE("a clear walks a root again past what one walk keeps",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    put_fs_apps(KODE_APP_LIST_MAX + 1U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_long_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(KODE_APP_LIST_MAX + 1U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.left);
    TEST_ASSERT_FALSE(r->fs.cut);
}

/* The walks are bounded, so the step's budget holds: what is still unseen
 * after the last is said, not passed over. */
TEST_CASE("a clear says a root it did not walk whole after its last walk",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    put_fs_apps((KODE_RESET_FILES_WALKS * KODE_APP_LIST_MAX) + 1U);

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_long_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(KODE_RESET_FILES_WALKS * KODE_APP_LIST_MAX,
                            r->fs.files);
    TEST_ASSERT_TRUE(r->fs.cut);
}

/* A walk full of images the clear keeps takes nothing, so a second walk
 * would find the same: the root is said not looked at whole. */
TEST_CASE("a clear says a root full of kept images was not looked at whole",
          "[storage_ao][wipe][clear]")
{
    char name[KODE_APP_FILE_MAX];

    storage_fresh();
    for ( uint32_t i = 0U; i <= KODE_APP_LIST_MAX; ++i )
    {
        (void)snprintf(name, sizeof(name), "relay%u.bin", (unsigned)i);
        fake_media_put_fs_path(name, image_for("relay", CHIP_ESP32S3),
                               KAPP_PREFIX_LEN);
    }

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_long_wipe();

    TEST_ASSERT_EQUAL_UINT8(0U, r->fs.files);
    TEST_ASSERT_TRUE(r->fs.cut);
}

/** @brief A data folder's file, relative to a medium's root, with room to spare. */
#define TREE_REL_MAX  96U

/* More data folders than one walk keeps: the tree is walked again. */
TEST_CASE("a clear walks a data tree again past what one walk keeps",
          "[storage_ao][wipe][clear]")
{
    char rel[TREE_REL_MAX];

    storage_fresh();
    for ( uint32_t i = 0U; i <= KODE_APP_LIST_MAX; ++i )
    {
        (void)snprintf(rel, sizeof(rel), ".kode/appsdata/app%u/app.json",
                       (unsigned)i);
        fake_media_put_fs_path(rel, JSON_OK, sizeof(JSON_OK) - 1U);
    }

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_long_wipe();

    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_FALSE(r->fs.cut);
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/app0/app.json"));
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/app64/app.json"));
}

/* A tree a walk listed and that will not list on the next was there: the
 * medium stopped answering, and its folders are said left and not looked at,
 * whatever a look at the path says. */
TEST_CASE("a clear says a data tree that vanished between walks was left",
          "[storage_ao][wipe][clear]")
{
    char     rel[TREE_REL_MAX];
    char     tree[512];
    char     away[512];
    uint32_t left = KODE_APP_LIST_MAX + 1U;

    storage_fresh();
    for ( uint32_t i = 0U; i <= KODE_APP_LIST_MAX; ++i )
    {
        (void)snprintf(rel, sizeof(rel), ".kode/appsdata/app%u/app.json",
                       (unsigned)i);
        fake_media_put_fs_path(rel, JSON_OK, sizeof(JSON_OK) - 1U);
    }

    ask_clear("welcome");
    for ( uint32_t i = 0U; (CLEAR_STEPS_MAX > i) && (1U < left); ++i )
    {
        (void)qf_support_pump(AO_Storage, 8U);
        left = 0U;
        for ( uint32_t k = 0U; k <= KODE_APP_LIST_MAX; ++k )
        {
            (void)snprintf(rel, sizeof(rel), ".kode/appsdata/app%u/app.json",
                           (unsigned)k);
            if ( on_fs(rel) )
            {
                ++left;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, left, "the first walk did not end");
    TEST_ASSERT_EQUAL_UINT32(0U, ao_spy_count());
    (void)snprintf(tree, sizeof(tree), "%s/.kode/appsdata", fake_media_fs_dir());
    (void)snprintf(away, sizeof(away), "%s/.kode/away", fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, rename(tree, away));
    TEST_ASSERT_EQUAL_INT(0, symlink("nowhere", tree));   /* reads as missing */

    const StorageAppWipeRspEvt * const r = take_long_wipe();

    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->fs.folder);
    TEST_ASSERT_TRUE(r->fs.cut);
}

/* A clear is refused as a wipe is: while a transfer runs past the turn, and
 * with no memory for its list; nothing is touched either way. */
TEST_CASE("a clear with no memory for its list is refused and touches nothing",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    put_fs_image("demo.bin", "demo");
    fake_psram_refuse(1U);

    ask_clear("welcome");
    const QEvt * const ev = ao_spy_take();

    TEST_ASSERT_NOT_NULL(ev);
    TEST_ASSERT_EQUAL_UINT8(KODE_NO_RESOURCES,
                            ((const StorageAppWipeRspEvt *)ev)->status);
    TEST_ASSERT_TRUE(on_fs("demo.bin"));
}

/* A clear asked while a wipe of one app runs waits its turn, as behind a
 * transfer: the wipe answers first, then the clear runs on what is left. */
TEST_CASE("a clear asked while a wipe runs waits for it, then runs",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    put_fs_image("a.bin", "demo");
    put_fs_image("b.bin", "other");
    settle_card();   /* the card's first look, which a wipe would wait for */

    ask_wipe("demo");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, ao_spy_count(), "the wipe ended at once");
    ask_clear("welcome");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the clear did not wait for the wipe");

    const StorageAppWipeRspEvt * const w = take_wipe();
    TEST_ASSERT_EQUAL_STRING("demo", w->project);
    TEST_ASSERT_EQUAL_UINT8(1U, w->fs.files);
    TEST_ASSERT_TRUE_MESSAGE(on_fs("b.bin"), "the wipe of one app took another");

    const StorageAppWipeRspEvt * const c = take_wipe();
    TEST_ASSERT_EQUAL_STRING("welcome", c->project);
    TEST_ASSERT_EQUAL_UINT8(KODE_OK, c->status);
    TEST_ASSERT_EQUAL_UINT8(1U, c->fs.files);
    TEST_ASSERT_FALSE(on_fs("b.bin"));
}

/* The pool hands the same block back: a wipe of one app asked through its
 * door after a clear must never inherit the clear's `others`, or it would
 * take every app but the one asked for. */
TEST_CASE("a wipe of one app asked after a clear takes only that app",
          "[storage_ao][wipe][clear]")
{
    storage_fresh();
    s_running = "kodeos";
    kdrv_running_desc_Stub(&stub_running_desc);
    /* Each door asks for the card's remount first: the request waits for it. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, storage_apps_clear_request("welcome", ao_spy()));
    settle_card();
    (void)take_wipe();

    put_fs_image("demo.bin", "demo");
    put_fs_image("other.bin", "other");
    TEST_ASSERT_EQUAL_INT(KODE_OK, storage_app_wipe_request("demo", ao_spy()));
    settle_card();
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(1U, r->fs.files);
    TEST_ASSERT_FALSE(on_fs("demo.bin"));
    TEST_ASSERT_TRUE_MESSAGE(on_fs("other.bin"), "a wipe of one app took another");
}

/* ---- Writing one app's data folder ------------------------------------------ */

/* The folder's third writer, the install of a container that carries
 * metadata. Two steps of the AO - app.json, then icon.k64 after a self-post -
 * and one answer to whoever asked, a refusal included. The bytes are handed
 * over with the request: AO_Storage frees the one buffer on every path, and
 * the cases count it (fake_psram_alloc_count() against the frees). */

static const char PUT_JSON[] = "{\"name\":\"Demo\",\"category\":\"tools\"}";
static uint8_t    s_put_icon[KAPP_ICON_BYTES];

/** @brief Dispatch APPDATA_PUT_REQ_SIG for @p project, from the spy, with a
 *         fresh buffer that is AO_Storage's from here.
 *
 * A pool event, put at the front of the queue and taken from it the way the
 * AO's own loop does, so the reference count a wait relies on is the real one:
 * the request is served before whatever else is queued, and one that waits
 * for its turn is held by the pool, not by this frame. */
static void ask_appdata_put(const char *project, uint16_t icon_len)
{
    AppDataPutEvt *e = Q_NEW_X(AppDataPutEvt, 0U, APPDATA_PUT_REQ_SIG);
    uint16_t const jlen = (uint16_t)(sizeof(PUT_JSON) - 1U);

    TEST_ASSERT_NOT_NULL(e);
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    /* cppcheck-suppress misra-c2012-11.5 ; a byte buffer from a void * allocator */
    e->buf = (uint8_t *)khal_realloc_psram(NULL, (size_t)jlen + (size_t)icon_len);
    TEST_ASSERT_NOT_NULL(e->buf);
    (void)memcpy(e->buf, PUT_JSON, jlen);
    if ( 0U != icon_len )
    {
        (void)memcpy(&e->buf[jlen], s_put_icon, icon_len);
    }
    e->json_len = jlen;
    e->icon_len = icon_len;
    e->who      = ao_spy();

    QACTIVE_POST_LIFO(AO_Storage, &e->super);
    (void)qf_support_pump(AO_Storage, 1U);
}

/** @brief Every buffer a put was handed has been given back. */
static void assert_put_bufs_freed(void)
{
    TEST_ASSERT_EQUAL_UINT_MESSAGE(fake_psram_alloc_count(),
                                   fake_psram_free_count(),
        "AO_Storage kept the buffer a put handed it");
}

/** @brief Take the put's answer; every request is answered. */
static const AppDataPutRspEvt *take_put_rsp(void)
{
    const QEvt *ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the put went unanswered");
    TEST_ASSERT_EQUAL_INT(APPDATA_PUT_RSP_SIG, (int)ev->sig);
    return (const AppDataPutRspEvt *)ev;
}

/** @brief Take the put's answer and say how it ended. */
static kode_status_t take_put_status(void)
{
    return take_put_rsp()->rc;
}

TEST_CASE("put writes app.json and icon.k64 into the internal folder",
          "[storage_ao][appdata]")
{
    char   path[512];
    char   got[sizeof(PUT_JSON)];
    FILE  *f;

    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    (void)memset(s_put_icon, 0x5A, sizeof(s_put_icon));

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    (void)snprintf(path, sizeof(path), "%s/.kode/appsdata/demo/app.json",
                   fake_media_fs_dir());
    f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    (void)memset(got, 0, sizeof(got));
    TEST_ASSERT_EQUAL_UINT(sizeof(PUT_JSON) - 1U,
                           fread(got, 1U, sizeof(got), f));
    (void)fclose(f);
    TEST_ASSERT_EQUAL_STRING(PUT_JSON, got);
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_BYTES,
                          (int)fs_size(".kode/appsdata/demo/icon.k64"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo/app.json"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo/icon.k64"));
}

/* A data folder may arrive before its app, and nothing bounds how many do but
 * the partition: a new folder is refused when it would leave the partition
 * under its floor, where Kody's pack is staged beside the one in use.
 *
 * What a put is charged is what it weighs on the volume: the bytes of its json
 * and of its icon, each rounded up to the volume's cluster, and one cluster
 * more for the folder itself when it is new; a replacement writes its pair
 * beside the old one, so it is charged the pair and nothing for the folder.
 * The fake volume's cluster is 4096 bytes. */
#define CL         4096U                          /**< The fake volume's cluster. */
#define FLOOR_B    ((uint64_t)KODE_APPDATA_FREE_MIN_BYTES)
#define PAIR_64    (CL + KAPP_ICON_HALF_BYTES)    /**< json 1 cluster, icon 3.    */
#define PAIR_128   (CL + KAPP_ICON_BYTES)         /**< json 1 cluster, icon 12.   */
#define NEW_64     (PAIR_64 + CL)                 /**< 20 KB.                     */
#define NEW_128    (PAIR_128 + CL)                /**< 56 KB.                     */

TEST_CASE("put refuses a new folder that would leave the partition under its floor",
          "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_free(FLOOR_B + (uint64_t)NEW_128 - 1U);

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size(".kode/appsdata/demo/app.json"),
        "a refused folder was written all the same");
}

TEST_CASE("put takes a new folder that leaves the partition at its floor",
          "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_fs_free(FLOOR_B + (uint64_t)NEW_128);

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
}

TEST_CASE("put takes a 64 px folder for what it weighs, not what a 128 px one does",
          "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_fs_free(FLOOR_B + (uint64_t)NEW_64);

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, take_put_status(),
        "a 64 px folder was charged the room of a 128 px one");
    assert_put_bufs_freed();
}

TEST_CASE("put refuses a 64 px folder one cluster short of its weight",
          "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_free(FLOOR_B + (uint64_t)NEW_64 - 1U);

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
}

TEST_CASE("put refuses a 128 px folder with the room a 64 px one takes",
          "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_free(FLOOR_B + (uint64_t)NEW_64);

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
}

/* A json shorter than a cluster takes the whole cluster, so the rounding is
 * of each file and not of the sum. */
TEST_CASE("put charges a folder with no icon its json's cluster and the folder's",
          "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_fs_free(FLOOR_B + (uint64_t)(2U * CL));

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
}

TEST_CASE("the charge follows the volume's cluster", "[storage_ao][appdata][room]")
{
    /* 512-byte clusters: 512 + 12288 + 512, where 4096-byte ones take 20480. */
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_cluster(512U);
    fake_media_set_fs_free(FLOOR_B + 13312U);

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();

    /* 8192-byte clusters: 8192 + 16384 + 8192, one byte over what is free. */
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_cluster(8192U);
    fake_media_set_fs_free(FLOOR_B + 32768U - 1U);

    ask_appdata_put("other", KAPP_ICON_HALF_BYTES);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
}

/* With 180 KB free, which is what a bench board had left: two 64 px folders
 * fit above the floor, and not one 128 px folder. */
TEST_CASE("180 KB free takes two 64 px folders and no 128 px one",
          "[storage_ao][appdata][room]")
{
    uint64_t free_b = 180ULL * 1024ULL;
    unsigned taken  = 0U;

    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_free(free_b);
    ask_appdata_put("big", KAPP_ICON_BYTES);
    drain_write();
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_NO_RESOURCES, take_put_status(),
        "a 128 px folder fits in 180 KB");

    for ( unsigned i = 0U; 4U > i; ++i )
    {
        char project[8];

        (void)snprintf(project, sizeof(project), "p%u", i);
        fake_media_set_fs_free(free_b);
        ask_appdata_put(project, KAPP_ICON_HALF_BYTES);
        drain_write();
        if ( KODE_OK != take_put_status() )
        {
            break;
        }
        ++taken;
        free_b -= (uint64_t)NEW_64;
    }
    TEST_ASSERT_EQUAL_UINT(2U, taken);
}

/* The new files are written beside the old ones, so a replacement needs the
 * room of its own pair - the clusters of its temporaries - and neither the
 * folder's cluster nor the floor a new folder must leave. */
TEST_CASE("put replaces a folder that is there when its pair fits beside the old",
          "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", "{}", 2U);
    fake_media_set_fs_free((uint64_t)PAIR_64);

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, take_put_status(),
        "a replacement needs no more than its own temporaries");
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
                          (int)fs_size(".kode/appsdata/demo/app.json"));
}

TEST_CASE("put refuses a replacement whose pair does not fit beside the old "
          "files, and leaves them", "[storage_ao][appdata][room]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", "{}", 2U);
    fake_media_set_fs_free((uint64_t)PAIR_64 - 1U);

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, (int)fs_size(".kode/appsdata/demo/app.json"),
        "a refused replacement touched the old app.json");
}

/* The refusal says what it weighed: what the put needs, what the volume has
 * free beyond what it keeps back, and what it keeps. */
TEST_CASE("the refusal of a new folder says the three numbers",
          "[storage_ao][appdata][room][say]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_free(FLOOR_B + 12U * 1024U);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    TEST_ASSERT_TRUE_MESSAGE(log_says("the data folder of 'demo' was not written: "
        "it needs 20 KB and the internal volume has 12 KB free beyond the "
        "128 KB it keeps"), "the refusal does not carry its three numbers");
}

TEST_CASE("the refusal of a replacement says what it needs beside the old files",
          "[storage_ao][appdata][room][say]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", "{}", 2U);
    fake_media_set_fs_free(8U * 1024U);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    TEST_ASSERT_TRUE(log_says("the data folder of 'demo' was not written: "
        "it needs 16 KB beside the old files and the internal volume has "
        "8 KB free"));
}

TEST_CASE("put without an icon writes app.json only and removes an old icon",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/icon.k64", s_put_icon,
                           sizeof(s_put_icon));

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/demo/icon.k64"));
}

TEST_CASE("put replaces a folder that had other files", "[storage_ao][appdata]")
{
    static const uint8_t old_json[3] = { 'o', 'l', 'd' };

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/logo.k64", s_put_icon, 16U);
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", old_json,
                           sizeof(old_json));

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/demo/logo.k64"));
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
                          (int)fs_size(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_BYTES,
                          (int)fs_size(".kode/appsdata/demo/icon.k64"));
}

TEST_CASE("put creates .kode and appsdata when missing", "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(),
                                            ".kode/appsdata/demo/app.json"));
}

/* A firmware that has not scanned the launcher has not mounted the internal
 * FAT: the put mounts it itself. */
TEST_CASE("put mounts the internal FAT when nothing has", "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    kdrv_storage_unmount(KDRV_MEDIUM_FS);
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_FS));

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_FS));
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(),
                                            ".kode/appsdata/demo/app.json"));
}

TEST_CASE("put whose mount fails answers an error and writes nothing",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_psram_reset();
    kdrv_storage_unmount(KDRV_MEDIUM_FS);
    fake_fs_mount_set_fails(true);

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_FS));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));
}

TEST_CASE("put refuses a name that cannot be a folder", "[storage_ao][appdata]")
{
    storage_fresh();
    fake_psram_reset();

    ask_appdata_put("bad/name", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));
}

TEST_CASE("put stores a 64 px icon as it is, and does not widen it on the medium",
          "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    (void)memset(s_put_icon, 0x5A, sizeof(s_put_icon));

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_HALF_BYTES,
                          (int)fs_size(".kode/appsdata/demo/icon.k64"));
}

TEST_CASE("put with an icon length the format does not have is refused",
          "[storage_ao][appdata]")
{
    static const uint16_t BAD[] = { 1U, 100U, (uint16_t)(KAPP_ICON_HALF_BYTES - 1U),
                                    (uint16_t)(KAPP_ICON_HALF_BYTES + 1U),
                                    (uint16_t)(KAPP_ICON_BYTES - 1U) };

    for ( size_t i = 0U; (sizeof(BAD) / sizeof(BAD[0])) > i; ++i )
    {
        storage_fresh();
        fake_psram_reset();

        ask_appdata_put("demo", BAD[i]);
        drain_write();

        TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_put_status());
        assert_put_bufs_freed();
        TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));
    }
}

TEST_CASE("a put that meets a transfer waits for it and lands when it ends",
          "[storage_ao][appdata][turn]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    hold_reader();

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(),
        "the put was answered while the transfer still ran");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size(".kode/appsdata/demo/app.json"),
        "the put ran over the transfer");

    release_reader();
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
                          (int)fs_size(".kode/appsdata/demo/app.json"));
}

TEST_CASE("a put that waits past the bound is refused as busy, and frees its buffer",
          "[storage_ao][appdata][turn]")
{
    storage_fresh();
    fake_psram_reset();
    hold_reader();

    ask_appdata_put("demo", 0U);
    (void)qf_support_tick(AO_Storage, TURN_STEPS - 5U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "refused before the bound");

    wait_out_turn();
    const AppDataPutRspEvt *rsp = take_put_rsp();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, rsp->rc);
    TEST_ASSERT_TRUE_MESSAGE(rsp->busy, "a busy refusal is told apart");
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));

    release_reader();
    drain_write();
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a refused put was answered twice");
}

TEST_CASE("a put refused for another reason is not told as busy",
          "[storage_ao][appdata][turn]")
{
    storage_fresh();
    fake_psram_reset();

    ask_appdata_put("bad/name", 0U);
    drain_write();

    const AppDataPutRspEvt *rsp = take_put_rsp();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, rsp->rc);
    TEST_ASSERT_FALSE(rsp->busy);
    assert_put_bufs_freed();
}

TEST_CASE("a second put while one waits is refused at once",
          "[storage_ao][appdata][turn]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    hold_reader();

    ask_appdata_put("demo", 0U);
    ask_appdata_put("other", 0U);

    const AppDataPutRspEvt *rsp = take_put_rsp();
    TEST_ASSERT_EQUAL_STRING("other", rsp->project);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, rsp->rc);
    TEST_ASSERT_TRUE(rsp->busy);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_psram_free_count(),
        "the refused put's buffer was not given back, or the waiting one's was");

    release_reader();
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size(".kode/appsdata/other/app.json"));
}

/* The bound's timer can fire and queue its event, and the transfer then end
 * before that event is dispatched. The request that waited is taken up and
 * meets another transfer, so it waits again under a new bound; the old
 * timer's event, arriving behind it, must not end that one early. */
TEST_CASE("a wait that ended before its timer was heard does not cut the next "
          "wait short", "[storage_ao][appdata][turn]")
{
    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);

    storage_fresh();
    fake_psram_reset();
    hold_reader();

    ask_appdata_put("demo", 0U);
    qf_support_time_passes(KQP_TICKS_PER_MS(KODE_STORAGE_TURN_MS) + 10U);

    /* The transfer ends with the bound's event queued; another begins before
     * the put is served again. */
    QASM_DISPATCH(AO_Storage, &close_evt, 0U);
    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    (void)qf_support_pump(AO_Storage, 8U);

    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(),
        "the old timer's event refused a put that had begun a new wait");

    wait_out_turn();
    const AppDataPutRspEvt *rsp = take_put_rsp();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, rsp->rc);
    TEST_ASSERT_TRUE(rsp->busy);
    assert_put_bufs_freed();
}

/* Between the two steps the put owns the AO: busy() reads it, so a second put
 * waits for the first to land, and then lands whole itself. */
TEST_CASE("a second put during the first waits for it and lands after",
          "[storage_ao][appdata][turn]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();

    ask_appdata_put("demo", KAPP_ICON_BYTES);   /* step one done, icon pending */
    ask_appdata_put("other", 0U);

    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the second put was answered early");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1,
        (int)fs_size(".kode/appsdata/other/app.json"),
        "the second put ran inside the first");

    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_BYTES,
                          (int)fs_size(".kode/appsdata/demo/icon.k64"));
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/other/app.json") > 0L);
}

/* ---- A folder is replaced whole or not at all ------------------------------
 * The new app.json and icon.k64 are written under temporary names in the
 * folder and put in place only when both are down. A put that fails or never
 * finishes leaves the pair that was there. */

static const char OLD_JSON[] = "{\"kode\":\"1\",\"name\":\"Old\"}";
static uint8_t    s_old_icon[KAPP_ICON_BYTES];

/** @brief Put a pair in demo's folder: OLD_JSON and an icon of 0x11s. */
static void put_old_pair(void)
{
    (void)memset(s_old_icon, 0x11, sizeof(s_old_icon));
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", OLD_JSON,
                           sizeof(OLD_JSON) - 1U);
    fake_media_put_fs_path(".kode/appsdata/demo/icon.k64", s_old_icon,
                           sizeof(s_old_icon));
}

/** @brief Assert demo's folder still holds put_old_pair()'s pair, whole. */
static void assert_old_pair(void)
{
    char got[sizeof(OLD_JSON) + 8U];
    long n = fs_read(".kode/appsdata/demo/app.json", got, sizeof(got));

    TEST_ASSERT_EQUAL_INT_MESSAGE((int)(sizeof(OLD_JSON) - 1U), (int)n,
        "the old app.json is gone or was cut");
    TEST_ASSERT_EQUAL_MEMORY(OLD_JSON, got, sizeof(OLD_JSON) - 1U);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)KAPP_ICON_BYTES,
        (int)fs_size(".kode/appsdata/demo/icon.k64"),
        "the old icon is gone or was cut");
    n = fs_read(".kode/appsdata/demo/icon.k64", (char *)s_put_icon,
                sizeof(s_put_icon));
    TEST_ASSERT_EQUAL_HEX8(0x11, s_put_icon[0]);
}

/** @brief Assert no temporary of demo's folder is left. */
static void assert_no_temporaries(void)
{
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1,
        (int)fs_size(".kode/appsdata/demo/app.json.tmp"),
        "app.json.tmp was left behind");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1,
        (int)fs_size(".kode/appsdata/demo/icon.k64.tmp"),
        "icon.k64.tmp was left behind");
}

TEST_CASE("a put that fails while writing leaves the old json and icon",
          "[storage_ao][appdata][whole]")
{
    char dir[512];

    storage_fresh();
    fake_psram_reset();
    put_old_pair();
    (void)memset(s_put_icon, 0x5A, sizeof(s_put_icon));

    ask_appdata_put("demo", KAPP_ICON_BYTES);   /* the new app.json is down */
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsdata/demo/icon.k64.tmp",
                   fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0755));
    drain_write();

    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    assert_old_pair();
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1,
        (int)fs_size(".kode/appsdata/demo/app.json.tmp"),
        "the failed put left its app.json.tmp");
    TEST_ASSERT_EQUAL_INT(0, rmdir(dir));
}

TEST_CASE("a put that never finishes leaves the old pair, and the next put "
          "cleans the temporaries", "[storage_ao][appdata][whole]")
{
    char got[sizeof(PUT_JSON)];

    storage_fresh();
    fake_psram_reset();
    put_old_pair();
    fake_media_put_fs_path(".kode/appsdata/demo/icon.k64.tmp", "half", 4U);
    (void)memset(s_put_icon, 0x5A, sizeof(s_put_icon));

    ask_appdata_put("demo", KAPP_ICON_BYTES);   /* the new app.json is down */
    TEST_ASSERT_TRUE_MESSAGE(fs_size(".kode/appsdata/demo/app.json.tmp") > 0L,
        "the new app.json was not written under its temporary name");

    /* The board resets here: the AO starts again and nothing finishes the put. */
    storage_fresh();
    fake_psram_reset();
    assert_old_pair();

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    assert_no_temporaries();
    (void)memset(got, 0, sizeof(got));
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
        (int)fs_read(".kode/appsdata/demo/app.json", got, sizeof(got)));
    TEST_ASSERT_EQUAL_STRING(PUT_JSON, got);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1,
        (int)fs_size(".kode/appsdata/demo/icon.k64"),
        "a put without an icon left the old icon");
}

TEST_CASE("a put over a folder that is there shows the new pair and no "
          "temporaries", "[storage_ao][appdata][whole]")
{
    char got[sizeof(PUT_JSON)];

    storage_fresh();
    fake_psram_reset();
    put_old_pair();
    (void)memset(s_put_icon, 0x5A, sizeof(s_put_icon));

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    assert_no_temporaries();
    (void)memset(got, 0, sizeof(got));
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
        (int)fs_read(".kode/appsdata/demo/app.json", got, sizeof(got)));
    TEST_ASSERT_EQUAL_STRING(PUT_JSON, got);
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_BYTES, (int)fs_size(".kode/appsdata/demo/icon.k64"));
    (void)fs_read(".kode/appsdata/demo/icon.k64", (char *)s_old_icon,
                  sizeof(s_old_icon));
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x5A, s_old_icon[0],
        "the folder still shows the old icon");
}

TEST_CASE("a put that fails writing a new folder leaves no folder",
          "[storage_ao][appdata][whole]")
{
    char dir[512];

    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsdata/demo/icon.k64.tmp",
                   fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0755));
    drain_write();

    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/demo"));
}

/* ---- What a put says --------------------------------------------------------
 * One NOTICE line per put, whichever way it ends and whoever asked: an
 * install's tidy step, a fetch or the console. */

/** @brief The one line a put said about @p project, and no other. */
static void assert_said_once(const char *project, const char *words)
{
    char key[256];

    (void)snprintf(key, sizeof(key), "the data folder of '%s'", project);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, log_count(key),
        "a put says one line about its folder");
    (void)snprintf(key, sizeof(key), "the data folder of '%s' %s", project, words);
    TEST_ASSERT_TRUE_MESSAGE(log_says(key), key);
}

TEST_CASE("a put with an icon says the folder is in place, json and icon",
          "[storage_ao][appdata][say]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_said_once("demo", "is in place (json, icon)");
}

TEST_CASE("a put with no icon says so", "[storage_ao][appdata][say]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();
    fake_klog_reset();

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_said_once("demo", "is in place (json, no icon)");
}

TEST_CASE("a put that waited past its bound says why it was not written",
          "[storage_ao][appdata][say]")
{
    storage_fresh();
    fake_psram_reset();
    hold_reader();
    fake_klog_reset();

    ask_appdata_put("demo", 0U);
    wait_out_turn();

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_put_rsp()->rc);
    assert_said_once("demo", "was not written: a transfer is in flight");
}

TEST_CASE("a put that is not one a folder takes says so",
          "[storage_ao][appdata][say]")
{
    storage_fresh();
    fake_psram_reset();
    fake_klog_reset();

    ask_appdata_put("bad/name", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_put_status());
    assert_said_once("bad/name", "was not written: ");
}

TEST_CASE("a put for want of room says how much a folder needs",
          "[storage_ao][appdata][say]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* nowhere else to put it */
    fake_psram_reset();
    fake_media_set_fs_free(0U);
    fake_klog_reset();

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_said_once("demo", "was not written: it needs 8 KB and the internal "
                             "volume has 0 KB free beyond the 128 KB it keeps");
}

TEST_CASE("a put on a partition that will not mount says so",
          "[storage_ao][appdata][say]")
{
    storage_fresh();
    fake_psram_reset();
    kdrv_storage_unmount(KDRV_MEDIUM_FS);
    fake_fs_mount_set_fails(true);
    fake_klog_reset();

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, take_put_status());
    assert_said_once("demo", "was not written: the internal partition would not mount");
}

TEST_CASE("a put that fails writing says so once, and says nothing of the folder "
          "it takes away", "[storage_ao][appdata][say]")
{
    char dir[512];

    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsdata/demo/icon.k64.tmp",
                   fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0755));
    fake_klog_reset();
    drain_write();

    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_put_status());
    assert_said_once("demo", "was not written: a file would not write");
}

TEST_CASE("a put whose files will not go in place says so",
          "[storage_ao][appdata][say]")
{
    char dir[512];

    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsdata/demo/icon.k64",
                   fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0755));
    fake_klog_reset();
    drain_write();

    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_put_status());
    assert_said_once("demo", "was not written: the new files would not go in place");
}

/* A name that is a directory cannot be created as a file, which is how the
 * second write is made to fail here - and a permission trick would not do:
 * CI runs as root. */
TEST_CASE("a failed icon write leaves no folder", "[storage_ao][appdata]")
{
    char dir[512];

    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();

    ask_appdata_put("demo", KAPP_ICON_BYTES);
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsdata/demo/icon.k64",
                   fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0755));
    drain_write();

    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/demo"));
}

TEST_CASE("put answers after two steps", "[storage_ao][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(false);   /* the internal folder: no card */
    fake_psram_reset();

    ask_appdata_put("demo", KAPP_ICON_BYTES);

    /* The json is down under its temporary name, the icon is not, nothing is
     * in place, and nobody has been told. */
    TEST_ASSERT_NULL(ao_spy_take());
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json.tmp") > 0L);
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size(".kode/appsdata/demo/icon.k64.tmp"));
    TEST_ASSERT_EQUAL_INT(-1, (int)fs_size(".kode/appsdata/demo/icon.k64"));

    TEST_ASSERT_EQUAL_UINT(1U, qf_support_pump(AO_Storage, 1U));

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_BYTES,
                          (int)fs_size(".kode/appsdata/demo/icon.k64"));
}

/* ---- Where a new data folder goes -------------------------------------------
 * The reader looks at both media, the internal one first, by app.json, so a
 * folder on the card is found and shown. A new folder goes to a card that took
 * a write at mount. With a card that has proved nothing it goes inside, and to
 * that card when there is no room inside, in the same two steps with the same
 * temporaries; a replacement stays on the medium that holds the folder. */

/**
 * @brief Put a card in the slot that takes no write on four lines nor on one:
 *        the driver mounts it on one line and it has not proved it takes a
 *        write.
 */
static void card_takes_no_write(void)
{
    kdrv_sd_unmount();
    fake_sdmmc_fresh_card();
    fake_sdmmc_fail_writes(true);
    TEST_ASSERT_NOT_NULL(kdrv_sd_mount());
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
}

/** @brief Fill the card so it says it has nothing free. */
static void card_full(void)
{
    static uint8_t fill[1024U * 1024U];

    fake_sdmmc_set_total_mb(1U);
    fake_media_put_sd_path("fill.bin", fill, sizeof(fill));
}

/** @brief The card's copy of "demo"'s app.json, as a file on the card fake. */
#define CARD_DEMO_JSON  ".kode/appsdata/demo/app.json"

TEST_CASE("a new folder with no room inside lands on the card and is read back "
          "from it", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    card_takes_no_write();   /* inside first: the card has proved nothing */
    fake_media_set_fs_free(0U);
    (void)memset(s_put_icon, 0x5A, sizeof(s_put_icon));
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, take_put_status(),
        "a folder with no room inside was not taken by the card");
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), CARD_DEMO_JSON));
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(),
                                            ".kode/appsdata/demo/icon.k64"));
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_fs_dir(),
                                                     ".kode/appsdata/demo"),
        "the folder was written inside as well");
    assert_said_once("demo", "is in place on the card (json, icon)");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, log_count("on the card:"),
        "one put logs one card write line");

    ask_appdata("demo");
    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_SD, f->medium);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_OK, f->icon_status);
}

/* A card that proved at mount that it takes a write is the first place a new
 * data folder and a file with no volume named go. With no card, a card that has
 * not proved it, or a full card, they go inside, and the log says why. */

TEST_CASE("a new folder goes to a card that took a write, and nothing inside",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), CARD_DEMO_JSON));
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(),
                                            ".kode/appsdata/demo/icon.k64"));
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_fs_dir(),
                                                     ".kode/appsdata/demo"),
        "a folder the card took was written inside too");
    assert_said_once("demo", "is in place on the card (json, icon)");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, log_count("on the card:"),
        "a card that took a write is no warning");

    ask_appdata("demo");
    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_SD, f->medium);
}

TEST_CASE("with no card a new folder goes inside, and says so",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_sd_present(false);
    fake_klog_reset();

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    assert_said_once("demo", "is in place (json, no icon), not on the card: "
                             "no card is mounted");
}

TEST_CASE("a card that took no write sends a new folder inside, and says so",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    card_takes_no_write();
    fake_klog_reset();

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo"));
    assert_said_once("demo", "is in place (json, no icon), not on the card: "
                             "the card has not proved it takes a write");
}

TEST_CASE("a full card sends a new folder inside, and says so",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    card_full();
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo"));
    assert_said_once("demo", "is in place (json, icon), not on the card: "
                             "the card has 0 KB free and it needs 20 KB");
}

/* The card proved itself at mount and then would not take the files: the put
 * starts again inside, and what the card got is gone. */
TEST_CASE("a new folder the card will not write goes inside, and says so",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    fake_sdmmc_fail_file_writes(true);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_HALF_BYTES,
                          (int)fs_size(".kode/appsdata/demo/icon.k64"));
    fake_sdmmc_fail_file_writes(false);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo"));
    assert_said_once("demo", "is in place (json, icon), not on the card: "
                             "the card would not take it");
}

/* No app ends with two folders: a folder inside from an older version is found
 * and replaced inside, card or no card. */
TEST_CASE("a folder inside is replaced inside with a card that took a write",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    put_old_pair();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
                          (int)fs_size(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                     ".kode/appsdata/demo"),
        "a second folder was made on the card");

    ask_appdata("demo");
    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);
}

/* A file with no volume named: the card when it took a write and has room. */
TEST_CASE("a bare name goes to a card that took a write", "[storage_ao][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_klog_reset();

    ask_write("shot.bmp", payload, sizeof(payload));
    drain_write();

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)w->super.sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_INT((int)KDRV_MEDIUM_SD, (int)w->medium);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), "shot.bmp"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "shot.bmp"));
    TEST_ASSERT_TRUE(log_says("'shot.bmp' goes to the card"));
}

/** @brief Write a bare name and assert it landed inside, said with @p why. */
static void assert_bare_inside(const char *why)
{
    static const uint8_t payload[64] = { 0x42U };
    char said[160];

    fake_klog_reset();
    ask_write("shot.bmp", payload, sizeof(payload));
    drain_write();

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_INT((int)KDRV_MEDIUM_FS, (int)w->medium);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(), "shot.bmp"));
    (void)snprintf(said, sizeof(said), "'shot.bmp' goes to the internal "
                   "volume: %s", why);
    TEST_ASSERT_TRUE_MESSAGE(log_says(said), said);
}

TEST_CASE("with no card a bare name goes inside, and says so",
          "[storage_ao][first]")
{
    storage_fresh();
    fake_media_set_sd_present(false);
    assert_bare_inside("no card is mounted");
}

TEST_CASE("a card that took no write sends a bare name inside, and says so",
          "[storage_ao][first]")
{
    storage_fresh();
    card_takes_no_write();
    assert_bare_inside("the card has not proved it takes a write");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), "shot.bmp"));
}

TEST_CASE("a full card sends a bare name inside, and says so",
          "[storage_ao][first]")
{
    storage_fresh();
    card_full();
    assert_bare_inside("the card has 0 KB free and it needs 1 KB");
}

TEST_CASE("a put with no card and no room inside is refused full, with the "
          "numbers", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_sd_present(false);
    fake_media_set_fs_free(FLOOR_B + 12U * 1024U);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
    assert_said_once("demo", "was not written: it needs 20 KB and the internal "
                             "volume has 12 KB free beyond the 128 KB it keeps");
}

TEST_CASE("a card that refuses the write leaves nothing behind, and the put "
          "answers full", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    card_takes_no_write();   /* the overflow: inside first */
    fake_media_set_fs_free(0U);
    fake_sdmmc_fail_file_writes(true);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
    assert_said_once("demo", "was not written: it needs 20 KB and the internal "
                             "volume has 0 KB free beyond the 128 KB it keeps; "
                             "the card would not take it either");
    fake_sdmmc_fail_file_writes(false);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/demo"));
}

/* The card says what it has free, and a folder it has no room for is refused
 * without a write. */
TEST_CASE("a card with less free than the folder takes is not written",
          "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_fs_free(0U);
    card_full();
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
    assert_said_once("demo", "was not written: it needs 20 KB and the internal "
                             "volume has 0 KB free beyond the 128 KB it keeps; "
                             "the card has 0 KB free");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo"));
}

TEST_CASE("a replacement of a folder on the card is written on the card",
          "[storage_ao][appdata][card]")
{
    char got[sizeof(PUT_JSON)];

    storage_fresh();
    fake_psram_reset();
    fake_media_put_sd_path(CARD_DEMO_JSON, OLD_JSON, sizeof(OLD_JSON) - 1U);
    (void)memset(s_put_icon, 0x5A, sizeof(s_put_icon));

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, take_put_status(),
        "a folder that lives on the card was not replaced there");
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_fs_dir(),
                                                     ".kode/appsdata/demo"),
        "the replacement of a card folder was written inside");
    (void)memset(got, 0, sizeof(got));
    {
        char   path[512];
        FILE  *f;
        size_t n;

        (void)snprintf(path, sizeof(path), "%s/%s", fake_media_sd_dir(),
                       CARD_DEMO_JSON);
        f = fopen(path, "rb");
        TEST_ASSERT_NOT_NULL(f);
        n = fread(got, 1U, sizeof(got) - 1U, f);
        (void)fclose(f);
        TEST_ASSERT_EQUAL_UINT(strlen(PUT_JSON), n);
    }
    TEST_ASSERT_EQUAL_STRING(PUT_JSON, got);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo/app.json.tmp"));
    assert_said_once("demo", "is in place on the card (json, icon)");
}

/* A replacement of an internal folder with no room inside goes only to a card
 * that took a write: one that has proved nothing is no place to move it. */
TEST_CASE("a replacement of an internal folder never moves to a card that took "
          "no write", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    card_takes_no_write();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", OLD_JSON,
                           sizeof(OLD_JSON) - 1U);
    fake_media_set_fs_free((uint64_t)PAIR_64 - 1U);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo"));
    assert_said_once("demo", "was not written: it needs 16 KB beside the old "
                             "files and the internal volume has 15 KB free");
}

/* A folder on both media is the reader's to choose: the internal one shows, so
 * the internal one is what a put replaces, and the card's is left as it is. */
TEST_CASE("a folder on both media is replaced inside only",
          "[storage_ao][appdata][card]")
{
    static const char card_json[] = "{\"kode\":\"1\",\"name\":\"Card\"}";

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", OLD_JSON,
                           sizeof(OLD_JSON) - 1U);
    fake_media_put_sd_path(CARD_DEMO_JSON, card_json, sizeof(card_json) - 1U);

    ask_appdata_put("demo", 0U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
                          (int)fs_size(".kode/appsdata/demo/app.json"));
    {
        char  path[512];
        FILE *f;

        (void)snprintf(path, sizeof(path), "%s/%s", fake_media_sd_dir(),
                       CARD_DEMO_JSON);
        f = fopen(path, "rb");
        TEST_ASSERT_NOT_NULL(f);
        TEST_ASSERT_EQUAL_UINT(sizeof(card_json) - 1U,
            (unsigned)fseek(f, 0L, SEEK_END) + (unsigned)ftell(f));
        (void)fclose(f);
    }
}

TEST_CASE("appdata_rm removes a folder that is only on the card",
          "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_media_put_sd_path(CARD_DEMO_JSON, OLD_JSON, sizeof(OLD_JSON) - 1U);
    fake_media_put_sd_path(".kode/appsdata/demo/icon.k64", s_put_icon, 16U);

    ask_appdata_rm("demo");

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, take_rm_status(),
        "a folder only on the card was reported missing");
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                     ".kode/appsdata/demo"),
        "the card's folder was left behind");
}

/* ---- Where an app's files would go ------------------------------------------
 * A package's files block asks where its folder would be before a byte is
 * written. A folder that is there keeps its medium; a new one goes to a card
 * that took a write and has room, else inside with the floor left free. The
 * charge on the fake volumes' 4096-byte cluster for 10000 bytes in 3 files:
 * the files 20480 (10000 + 3 x 4095, down to a whole cluster), 3 clusters for
 * subfolders, and the folder's directory past its first cluster: 65 entries of
 * 4 slots and 2 dot slots, 8384 bytes, 3 clusters less 1. A new folder adds
 * its first cluster and one for its entry in the folder above, and one more
 * for each of /.kode and /.kode/appsfiles that is missing. */
#define FL_LEN     10000U                    /**< The files' bytes together.  */
#define FL_COUNT   3U                        /**< How many files.             */
#define FL_TAG     ((uint16_t)0xA51CU)       /**< The asker's tag, any value: every answer echoes it. */
#define FL_GROW    (2U * CL)                 /**< The directory past its first cluster. */
#define FL_OLD     (5U * CL + FL_COUNT * CL + FL_GROW) /**< 40960: a folder that is there. */
#define FL_NEW     (FL_OLD + 2U * CL)        /**< 49152: a new folder in a tree that is there. */
#define FL_BARE    (FL_NEW + 2U * CL)        /**< 57344: a new folder on a medium with no /.kode. */

/** @brief Make the internal partition's files tree, with no folder in it. */
static void fs_files_tree(void)
{
    fake_media_put_fs_dir(".kode");
    fake_media_put_fs_dir(".kode/appsfiles");
}

/** @brief Ask where @p project's files would go, through the door, and settle. */
static void ask_files_plan(const char *project, kfw_fl_dest_t dest)
{
    TEST_ASSERT_EQUAL_INT(KODE_OK, appfiles_plan_request(project, FL_LEN,
                                                         (uint8_t)FL_COUNT,
                                                         dest, ao_spy(), FL_TAG));
    settle_card();
}

/** @brief Take the plan's answer; every request is answered. */
static const AppFilesPlanRspEvt *take_files_plan(void)
{
    const QEvt *ev = ao_spy_take();

    while ( (NULL != ev) && ((enum_t)ev->sig != APPFILES_PLAN_RSP_SIG) )
    {
        ev = ao_spy_take();
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the plan went unanswered");
    TEST_ASSERT_EQUAL_HEX16_MESSAGE(FL_TAG, ((const AppFilesPlanRspEvt *)ev)->tag,
                                    "the answer does not carry its question's tag");
    return (const AppFilesPlanRspEvt *)ev;
}

/** @brief A plan writes nothing: no files tree on either medium. */
static void assert_no_files_tree(void)
{
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsfiles"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsfiles"));
}

TEST_CASE("auto picks the card when it takes writes", "[storage_ao][appfiles]")
{
    storage_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());

    ask_files_plan("demo", KFW_FL_DEST_AUTO);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_STRING("demo", r->project);
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_SD, r->medium);
    TEST_ASSERT_FALSE(r->busy);
    assert_no_files_tree();
}

TEST_CASE("auto picks the internal memory with no card", "[storage_ao][appfiles]")
{
    storage_fresh();
    fake_media_set_sd_present(false);

    ask_files_plan("demo", KFW_FL_DEST_AUTO);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_FS, r->medium);
    assert_no_files_tree();
}

TEST_CASE("auto picks the internal memory when the card refuses writes",
          "[storage_ao][appfiles]")
{
    storage_fresh();
    card_takes_no_write();

    ask_files_plan("demo", KFW_FL_DEST_AUTO);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_FS, r->medium);
    assert_no_files_tree();
}

TEST_CASE("auto fails when neither has room", "[storage_ao][appfiles]")
{
    storage_fresh();
    card_full();
    fake_media_set_fs_free(0U);

    ask_files_plan("demo", KFW_FL_DEST_AUTO);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_NONE, r->medium);
    TEST_ASSERT_FALSE(r->busy);
}

TEST_CASE("internal keeps 128 KiB free", "[storage_ao][appfiles][room]")
{
    storage_fresh();
    fake_media_set_sd_present(false);
    fs_files_tree();
    fake_media_set_fs_free(FLOOR_B + (uint64_t)FL_NEW - 1U);

    ask_files_plan("demo", KFW_FL_DEST_FS);
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_NO_RESOURCES, take_files_plan()->rc,
        "a new folder was let under the floor");

    fake_media_set_fs_free(FLOOR_B + (uint64_t)FL_NEW);
    ask_files_plan("demo", KFW_FL_DEST_FS);
    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_FS, r->medium);
}

TEST_CASE("card alone fails with no card", "[storage_ao][appfiles]")
{
    storage_fresh();
    fake_media_set_sd_present(false);

    ask_files_plan("demo", KFW_FL_DEST_SD);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_NONE, r->medium);
    assert_no_files_tree();
}

TEST_CASE("a folder on the internal memory stays there when the card is asked for",
          "[storage_ao][appfiles]")
{
    storage_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt", "a", 1U);

    ask_files_plan("demo", KFW_FL_DEST_SD);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_FS, r->medium);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsfiles"));
}

TEST_CASE("an existing folder with no room for the files fails",
          "[storage_ao][appfiles][room]")
{
    storage_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt", "a", 1U);
    fake_media_set_fs_free((uint64_t)FL_OLD - 1U);

    ask_files_plan("demo", KFW_FL_DEST_AUTO);
    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_NO_RESOURCES, r->rc,
        "a folder that is there moved to the card");
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_NONE, r->medium);

    /* No floor for a folder that is there: the charge alone. */
    fake_media_set_fs_free((uint64_t)FL_OLD);
    ask_files_plan("demo", KFW_FL_DEST_AUTO);
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_plan()->rc);
}

TEST_CASE("a medium with no /.kode is charged the folders a new one makes",
          "[storage_ao][appfiles][room]")
{
    storage_fresh();
    fake_media_set_sd_present(false);
    fake_media_set_fs_free(FLOOR_B + (uint64_t)FL_BARE - 1U);

    ask_files_plan("demo", KFW_FL_DEST_FS);
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_NO_RESOURCES, take_files_plan()->rc,
        "the missing /.kode and /.kode/appsfiles were not charged");

    fake_media_set_fs_free(FLOOR_B + (uint64_t)FL_BARE);
    ask_files_plan("demo", KFW_FL_DEST_FS);
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_plan()->rc);
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_fs_dir(), ".kode"),
        "a plan made the folders it charged");

    /* With /.kode there, appsfiles alone is missing: one cluster less. */
    fake_media_put_fs_dir(".kode");
    fake_media_set_fs_free(FLOOR_B + (uint64_t)FL_BARE - CL - 1U);
    ask_files_plan("demo", KFW_FL_DEST_FS);
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, take_files_plan()->rc);
    fake_media_set_fs_free(FLOOR_B + (uint64_t)FL_BARE - CL);
    ask_files_plan("demo", KFW_FL_DEST_FS);
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_plan()->rc);
}

TEST_CASE("card alone fails on a card that refuses writes", "[storage_ao][appfiles]")
{
    storage_fresh();
    card_takes_no_write();

    ask_files_plan("demo", KFW_FL_DEST_SD);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_NONE, r->medium);
    assert_no_files_tree();
}

TEST_CASE("the files plan's door refuses a name too long, or nothing to answer",
          "[storage_ao][appfiles]")
{
    char long_name[KDRV_SLOT_PROJECT_MAX + 1U];

    storage_fresh();
    (void)memset(long_name, 'a', KDRV_SLOT_PROJECT_MAX);
    long_name[KDRV_SLOT_PROJECT_MAX] = '\0';

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, appfiles_plan_request(long_name, FL_LEN,
        (uint8_t)FL_COUNT, KFW_FL_DEST_AUTO, ao_spy(), FL_TAG));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, appfiles_plan_request(NULL, FL_LEN,
        (uint8_t)FL_COUNT, KFW_FL_DEST_AUTO, ao_spy(), FL_TAG));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, appfiles_plan_request("demo", FL_LEN,
        (uint8_t)FL_COUNT, KFW_FL_DEST_AUTO, NULL, FL_TAG));
    settle_card();
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a refused ask was answered");

    /* The longest name that fits is asked. */
    long_name[KDRV_SLOT_PROJECT_MAX - 1U] = '\0';
    ask_files_plan(long_name, KFW_FL_DEST_AUTO);
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_plan()->rc);
}

TEST_CASE("a bad project name is denied", "[storage_ao][appfiles]")
{
    storage_fresh();

    ask_files_plan("bad/name", KFW_FL_DEST_AUTO);

    const AppFilesPlanRspEvt *r = take_files_plan();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, r->rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_NONE, r->medium);
    TEST_ASSERT_FALSE(r->busy);
}

/* ---- Writing one app's files folder -----------------------------------------
 * The install hands AO_Storage the files block a package carried, on the medium
 * the plan chose. One file at a time under its temporary name, one chunk a
 * step, its CRC checked, then put in the old file's place; a file the app
 * wrote stays. A failure removes the temporary, and a folder the put made one
 * pass a step. The block is AO_Storage's from the post and given back on every
 * path: the cases count it (fake_psram_alloc_count() against the frees). */

#define FP_ONE_PASS  8U   /**< Entries one pass of the removal takes at most. */
#define FP_CHUNK     (32U * 1024U)   /**< What one step writes at most.        */
#define FP_MANY      40U  /**< Files in the folder a failed put takes away.   */

/** @brief One file of a block a case builds. */
typedef struct {
    const char    *name;     /**< Its name in the folder.                     */
    const uint8_t *data;     /**< Its bytes.                                  */
    uint32_t       len;      /**< How many.                                   */
    bool           bad_crc;  /**< The table says a CRC the bytes do not have. */
} FpFile;

/** @brief A block of @p n files in PSRAM, laid out as the decoder keeps one. */
static kfw_files_t fp_block(const FpFile *f, uint8_t n)
{
    kfw_files_t fl;
    uint32_t    total = (uint32_t)n * KFW_FL_ENTRY_LEN;
    uint32_t    at;

    for ( uint8_t i = 0U; n > i; ++i )
    {
        total += f[i].len;
    }
    /* cppcheck-suppress misra-c2012-11.5 ; a byte buffer from a void * allocator */
    fl.buf = (uint8_t *)khal_alloc_psram(64U, (size_t)total + 1U);
    TEST_ASSERT_NOT_NULL(fl.buf);
    at = (uint32_t)n * KFW_FL_ENTRY_LEN;
    for ( uint8_t i = 0U; n > i; ++i )
    {
        kfw_fl_entry_t e;

        (void)memset(&e, 0, sizeof(e));
        (void)snprintf(e.name, sizeof(e.name), "%s", f[i].name);
        e.len = f[i].len;
        e.crc = kfw_crc32(f[i].data, f[i].len);
        if ( f[i].bad_crc )
        {
            e.crc ^= 1U;
        }
        (void)memcpy(&fl.buf[(uint32_t)i * KFW_FL_ENTRY_LEN], &e, sizeof(e));
        (void)memcpy(&fl.buf[at], f[i].data, f[i].len);
        at += f[i].len;
    }
    fl.len   = total;
    fl.count = n;
    fl.dest  = KFW_FL_DEST_AUTO;
    return fl;
}

/** @brief Post APPFILES_PUT_REQ_SIG as the AO's own loop takes it, and run
 *         its first step only: the folder is made, no file is written. */
static void post_files_put(const char *project, const FpFile *f, uint8_t n,
                           AppDataMedium medium)
{
    AppFilesPutEvt *e = Q_NEW_X(AppFilesPutEvt, 0U, APPFILES_PUT_REQ_SIG);

    TEST_ASSERT_NOT_NULL(e);
    (void)snprintf(e->project, sizeof(e->project), "%s", project);
    e->files  = fp_block(f, n);
    e->medium = medium;
    e->who    = ao_spy();
    e->tag    = FL_TAG;
    QACTIVE_POST_LIFO(AO_Storage, &e->super);
    (void)qf_support_pump(AO_Storage, 1U);
}

/** @brief Take the put's answer; every request is answered. */
static const AppFilesPutRspEvt *take_files_put(void)
{
    const QEvt *ev = ao_spy_take();

    while ( (NULL != ev) && ((enum_t)ev->sig != APPFILES_PUT_RSP_SIG) )
    {
        ev = ao_spy_take();
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the files put went unanswered");
    TEST_ASSERT_EQUAL_HEX16_MESSAGE(FL_TAG, ((const AppFilesPutRspEvt *)ev)->tag,
                                    "the answer does not carry its put's tag");
    return (const AppFilesPutRspEvt *)ev;
}

/** @brief The bytes of @p rel inside demo's files folder are @p want. */
static void assert_fp_file(const char *rel, const void *want, uint32_t len)
{
    char path[256];
    char got[256];

    TEST_ASSERT_TRUE(sizeof(got) >= len);
    (void)snprintf(path, sizeof(path), ".kode/appsfiles/demo/%s", rel);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)len, (int)fs_read(path, got, sizeof(got)),
                                  path);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(want, got, len, path);
}

/** @brief Whether @p rel is inside demo's files folder. */
static bool fp_there(const char *rel)
{
    char path[256];

    if ( '\0' == rel[0] )
    {
        (void)snprintf(path, sizeof(path), ".kode/appsfiles/demo");
    }
    else
    {
        (void)snprintf(path, sizeof(path), ".kode/appsfiles/demo/%s", rel);
    }
    return fake_media_file_exists(fake_media_fs_dir(), path);
}

/** @brief Entries in @p path, and in each directory in it when @p deep; -1
 *         when it is not there. */
static int fp_count(const char *path, bool deep)
{
    char           sub[512];
    DIR           *d;
    struct dirent *de;
    int            n = 0;

    d = opendir(path);
    if ( NULL == d )
    {
        return -1;
    }
    while ( NULL != (de = readdir(d)) )
    {
        if ( (0 == strcmp(de->d_name, ".")) || (0 == strcmp(de->d_name, "..")) )
        {
            continue;
        }
        ++n;
        (void)snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name);
        if ( deep )
        {
            int const in = fp_count(sub, false);

            if ( 0 < in )
            {
                n += in;
            }
        }
    }
    (void)closedir(d);
    return n;
}

/** @brief Entries in demo's files folder, its subfolders' included; -1 with
 *         no folder. */
static int fp_entries(void)
{
    char path[512];

    (void)snprintf(path, sizeof(path), "%s/.kode/appsfiles/demo",
                   fake_media_fs_dir());
    return fp_count(path, true);
}

/** @brief Block the temporary of @p rel in demo's folder with a directory, so
 *         that file fails when the put reaches it. */
static void fp_block_tmp(const char *rel)
{
    char dir[512];

    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsfiles/demo/%s.tmp",
                   fake_media_fs_dir(), rel);
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir, 0755));
}

static const uint8_t FP_A[] = "alpha";
static const uint8_t FP_B[] = "bravo bravo";
static const uint8_t FP_C[] = "charlie";
static const uint8_t FP_OLD[] = "old";

TEST_CASE("two files and one in a subfolder land with their bytes",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = {
        { "a.txt",     FP_A, sizeof(FP_A), false },
        { "b.txt",     FP_B, sizeof(FP_B), false },
        { "sub/c.txt", FP_C, sizeof(FP_C), false },
    };
    kfw_files_t fl;

    storage_fresh();
    fake_media_set_sd_present(false);
    fake_psram_reset();
    fl = fp_block(f, 3U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, appfiles_put_request("demo", &fl,
                                                        APPDATA_MEDIUM_FS,
                                                        ao_spy(), FL_TAG));
    TEST_ASSERT_NULL_MESSAGE(fl.buf, "the block is still the caller's");
    settle_card();
    drain_write();

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_STRING("demo", r->project);
    TEST_ASSERT_EQUAL_UINT8(3U, r->written);
    TEST_ASSERT_EQUAL_STRING("", r->failed);
    TEST_ASSERT_FALSE(r->busy);
    TEST_ASSERT_FALSE(r->damaged);
    assert_put_bufs_freed();
    assert_fp_file("a.txt", FP_A, sizeof(FP_A));
    assert_fp_file("b.txt", FP_B, sizeof(FP_B));
    assert_fp_file("sub/c.txt", FP_C, sizeof(FP_C));
    TEST_ASSERT_EQUAL_INT_MESSAGE(4, fp_entries(), "a temporary was left");
}

TEST_CASE("a file of no bytes is written as an empty file",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = {
        { "a.txt",     FP_A, sizeof(FP_A), false },
        { "empty.txt", FP_A, 0U,           false },
        { "sub/none",  FP_A, 0U,           false },
    };
    char got[8];

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/empty.txt", FP_OLD, sizeof(FP_OLD));

    post_files_put("demo", f, 3U, APPDATA_MEDIUM_FS);
    drain_write();

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_UINT8(3U, r->written);
    assert_put_bufs_freed();
    assert_fp_file("a.txt", FP_A, sizeof(FP_A));
    TEST_ASSERT_TRUE_MESSAGE(fp_there("empty.txt"), "the empty file is not there");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, (int)fs_read(".kode/appsfiles/demo/empty.txt",
                                                  got, sizeof(got)),
                                  "the old bytes stayed");
    TEST_ASSERT_TRUE_MESSAGE(fp_there("sub/none"), "the empty file in a subfolder is not there");
    TEST_ASSERT_EQUAL_INT(0, (int)fs_read(".kode/appsfiles/demo/sub/none", got, sizeof(got)));
    TEST_ASSERT_FALSE_MESSAGE(fp_there("empty.txt.tmp"), "the temporary stayed");
}

TEST_CASE("a file already there under the same name is replaced",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false } };

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt", FP_OLD, sizeof(FP_OLD));

    post_files_put("demo", f, 1U, APPDATA_MEDIUM_FS);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_put()->rc);
    assert_put_bufs_freed();
    assert_fp_file("a.txt", FP_A, sizeof(FP_A));
    TEST_ASSERT_FALSE(fp_there("a.txt.tmp"));
    TEST_ASSERT_FALSE_MESSAGE(fp_there("a.txt.bak"), "the old file stayed aside");
}

/* What a power cut between the two renames leaves: the old bytes aside, the
 * new ones in the temporary and nothing on the name. */
TEST_CASE("a put after one cut at its renames leaves the file alone in place",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false } };

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt.bak", FP_OLD, sizeof(FP_OLD));
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt.tmp", FP_B, sizeof(FP_B));

    post_files_put("demo", f, 1U, APPDATA_MEDIUM_FS);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_put()->rc);
    assert_put_bufs_freed();
    assert_fp_file("a.txt", FP_A, sizeof(FP_A));
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, fp_entries(), "a leftover stayed");
}

/* A folder with something in it on the name the old file is moved to: the move
 * fails, and the old file has not been touched. */
TEST_CASE("a put that cannot move the old file aside leaves it as it was",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false } };

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt", FP_OLD, sizeof(FP_OLD));
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt.bak/in", FP_B, sizeof(FP_B));

    post_files_put("demo", f, 1U, APPDATA_MEDIUM_FS);
    drain_write();

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_STRING("a.txt", r->failed);
    assert_put_bufs_freed();
    assert_fp_file("a.txt", FP_OLD, sizeof(FP_OLD));
    TEST_ASSERT_FALSE_MESSAGE(fp_there("a.txt.tmp"), "the temporary stayed");
}

/* The old file goes back when the new one will not take its name; when it will
 * not go back either, it stays where it was moved, and the log says where. */
TEST_CASE("a put whose temporary will not take the name puts the old file back",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false } };

    for ( uint32_t fails = 1U; 2U >= fails; ++fails )
    {
        bool const back = (1U == fails);

        storage_fresh();
        fake_psram_reset();
        fake_klog_reset();
        fake_media_put_fs_path(".kode/appsfiles/demo/a.txt", FP_OLD, sizeof(FP_OLD));
        fake_storage_libc_renames_fail(1U, fails);

        post_files_put("demo", f, 1U, APPDATA_MEDIUM_FS);
        drain_write();
        fake_storage_libc_renames_fail(0U, 0U);

        TEST_ASSERT_NOT_EQUAL(KODE_OK, take_files_put()->rc);
        assert_put_bufs_freed();
        TEST_ASSERT_EQUAL(back, fp_there("a.txt"));
        TEST_ASSERT_EQUAL(!back, fp_there("a.txt.bak"));
        TEST_ASSERT_EQUAL(!back, log_says("would not go back"));
        if ( back )
        {
            assert_fp_file("a.txt", FP_OLD, sizeof(FP_OLD));
        }
        else
        {
            assert_fp_file("a.txt.bak", FP_OLD, sizeof(FP_OLD));
        }
        TEST_ASSERT_FALSE(fp_there("a.txt.tmp"));
    }
}

TEST_CASE("a put onto a name a folder has fails and the folder stays",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false } };

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/a.txt/in", FP_OLD, sizeof(FP_OLD));

    post_files_put("demo", f, 1U, APPDATA_MEDIUM_FS);
    drain_write();

    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_files_put()->rc);
    assert_put_bufs_freed();
    assert_fp_file("a.txt/in", FP_OLD, sizeof(FP_OLD));
    TEST_ASSERT_FALSE(fp_there("a.txt.bak"));
}

TEST_CASE("a file the app wrote is still there after the put",
          "[storage_ao][appfiles][put]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false } };

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/mine.txt", FP_OLD,
                           sizeof(FP_OLD));
    fake_media_put_fs_path(".kode/appsfiles/demo/keep/mine.txt", FP_OLD,
                           sizeof(FP_OLD));

    post_files_put("demo", f, 1U, APPDATA_MEDIUM_FS);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_put()->rc);
    assert_fp_file("mine.txt", FP_OLD, sizeof(FP_OLD));
    assert_fp_file("keep/mine.txt", FP_OLD, sizeof(FP_OLD));
    assert_fp_file("a.txt", FP_A, sizeof(FP_A));
}

TEST_CASE("a file whose bytes do not match its CRC fails the put, names it, "
          "and leaves the old file", "[storage_ao][appfiles][put]")
{
    FpFile const f[] = {
        { "a.txt", FP_A, sizeof(FP_A), false },
        { "b.txt", FP_B, sizeof(FP_B), true  },
    };

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/b.txt", FP_OLD, sizeof(FP_OLD));

    post_files_put("demo", f, 2U, APPDATA_MEDIUM_FS);
    drain_write();

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_STRING("b.txt", r->failed);
    TEST_ASSERT_EQUAL_UINT8(1U, r->written);
    TEST_ASSERT_FALSE(r->busy);
    TEST_ASSERT_TRUE_MESSAGE(r->damaged, "a CRC that does not match is not "
                             "said to be the block's");
    assert_put_bufs_freed();
    assert_fp_file("b.txt", FP_OLD, sizeof(FP_OLD));
    TEST_ASSERT_FALSE_MESSAGE(fp_there("b.txt.tmp"), "the temporary stayed");
    assert_fp_file("a.txt", FP_A, sizeof(FP_A));
}

TEST_CASE("a write that fails half way removes the temporaries and a folder "
          "the put made", "[storage_ao][appfiles][put]")
{
    FpFile const f[] = {
        { "a.txt",     FP_A, sizeof(FP_A), false },
        { "b.txt",     FP_B, sizeof(FP_B), false },
        { "sub/c.txt", FP_C, sizeof(FP_C), false },
    };

    storage_fresh();
    fake_psram_reset();
    fs_files_tree();

    post_files_put("demo", f, 3U, APPDATA_MEDIUM_FS);
    TEST_ASSERT_TRUE_MESSAGE(fp_there(""), "the put made no folder");
    fp_block_tmp("b.txt");
    drain_write();

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_STRING("b.txt", r->failed);
    TEST_ASSERT_EQUAL_UINT8(1U, r->written);
    TEST_ASSERT_FALSE_MESSAGE(r->damaged, "a write the medium refused was "
                              "said to be the block's");
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE_MESSAGE(fp_there(""), "the folder the put made stayed");
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(),
                                            ".kode/appsfiles"));
}

TEST_CASE("a write that fails half way into a folder that was there leaves its "
          "files", "[storage_ao][appfiles][put]")
{
    FpFile const f[] = {
        { "a.txt",     FP_A, sizeof(FP_A), false },
        { "new/b.txt", FP_B, sizeof(FP_B), false },
    };
    char dir[512];

    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsfiles/demo/mine.txt", FP_OLD,
                           sizeof(FP_OLD));
    fake_media_put_fs_path(".kode/appsfiles/demo/new/b.txt.tmp/x", FP_OLD,
                           sizeof(FP_OLD));
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsfiles/demo/new/b.txt.tmp",
                   fake_media_fs_dir());

    post_files_put("demo", f, 2U, APPDATA_MEDIUM_FS);
    drain_write();

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_STRING("new/b.txt", r->failed);
    TEST_ASSERT_EQUAL_UINT8(1U, r->written);
    TEST_ASSERT_FALSE(r->damaged);
    assert_put_bufs_freed();
    assert_fp_file("mine.txt", FP_OLD, sizeof(FP_OLD));
    assert_fp_file("a.txt", FP_A, sizeof(FP_A));
    assert_fp_file("new/b.txt.tmp/x", FP_OLD, sizeof(FP_OLD));
    TEST_ASSERT_FALSE(fp_there("new/b.txt"));
    (void)snprintf(dir, sizeof(dir), "%s/.kode/appsfiles/demo/new/b.txt.tmp/x",
                   fake_media_fs_dir());
    TEST_ASSERT_EQUAL_INT(0, unlink(dir));
}

TEST_CASE("the buffer is released on success and on each failure",
          "[storage_ao][appfiles][put]")
{
    FpFile const good[] = { { "a.txt", FP_A, sizeof(FP_A), false } };
    FpFile const bad[]  = { { "a.txt", FP_A, sizeof(FP_A), true } };
    FpFile const two[]  = { { "a.txt", FP_A, sizeof(FP_A), false },
                            { "b.txt", FP_B, sizeof(FP_B), false } };

    storage_fresh();
    fake_psram_reset();

    post_files_put("demo", good, 1U, APPDATA_MEDIUM_FS);   /* success */
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_files_put()->rc);
    assert_put_bufs_freed();

    post_files_put("demo", bad, 1U, APPDATA_MEDIUM_FS);    /* its CRC */
    drain_write();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_files_put()->rc);
    assert_put_bufs_freed();

    post_files_put("demo", two, 2U, APPDATA_MEDIUM_FS);    /* the medium */
    fp_block_tmp("b.txt");
    drain_write();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_files_put()->rc);
    assert_put_bufs_freed();

    post_files_put("bad/name", good, 1U, APPDATA_MEDIUM_FS);   /* refused */
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_files_put()->rc);
    assert_put_bufs_freed();

    post_files_put("demo", good, 1U, APPDATA_MEDIUM_NONE);     /* no medium */
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_files_put()->rc);
    assert_put_bufs_freed();

    fake_media_set_sd_present(false);
    post_files_put("demo", good, 1U, APPDATA_MEDIUM_SD);       /* no card */
    drain_write();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, take_files_put()->rc);
    assert_put_bufs_freed();
}

TEST_CASE("64 files are written", "[storage_ao][appfiles][put]")
{
    static char   names[KFW_FL_FILES_MAX][8];
    static uint8_t bytes[KFW_FL_FILES_MAX][4];
    FpFile        f[KFW_FL_FILES_MAX];

    storage_fresh();
    fake_psram_reset();
    for ( uint8_t i = 0U; KFW_FL_FILES_MAX > i; ++i )
    {
        (void)snprintf(names[i], sizeof(names[i]), "f%02u", (unsigned)i);
        (void)memset(bytes[i], (int)i, sizeof(bytes[i]));
        f[i].name    = names[i];
        f[i].data    = bytes[i];
        f[i].len     = (uint32_t)sizeof(bytes[i]);
        f[i].bad_crc = false;
    }

    post_files_put("demo", f, (uint8_t)KFW_FL_FILES_MAX, APPDATA_MEDIUM_FS);
    for ( unsigned i = 0U; (KFW_FL_FILES_MAX + 8U) > i; ++i )
    {
        (void)qf_support_pump(AO_Storage, 8U);
    }

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_UINT8(KFW_FL_FILES_MAX, r->written);
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)KFW_FL_FILES_MAX, fp_entries());
    for ( uint8_t i = 0U; KFW_FL_FILES_MAX > i; ++i )
    {
        assert_fp_file(names[i], bytes[i], sizeof(bytes[i]));
    }
}

TEST_CASE("each step writes at most one chunk", "[storage_ao][appfiles][put]")
{
    static uint8_t big[(2U * FP_CHUNK) + 100U];
    FpFile const   f[] = {
        { "big.bin", big,  (uint32_t)sizeof(big), false },
        { "s.txt",   FP_A, sizeof(FP_A),          false },
    };

    storage_fresh();
    fake_psram_reset();
    (void)memset(big, 0xA5, sizeof(big));

    post_files_put("demo", f, 2U, APPDATA_MEDIUM_FS);
    TEST_ASSERT_FALSE_MESSAGE(fp_there("big.bin.tmp"),
        "the step that made the folder wrote a file too");

    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_TRUE(fs_size(".kode/appsfiles/demo/big.bin.tmp") >= 0L);
    TEST_ASSERT_TRUE(fs_size(".kode/appsfiles/demo/big.bin.tmp") <= (long)FP_CHUNK);
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_TRUE(fs_size(".kode/appsfiles/demo/big.bin.tmp")
                     <= (long)(2U * FP_CHUNK));
    TEST_ASSERT_FALSE(fp_there("big.bin"));
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_EQUAL_INT((int)sizeof(big),
                          (int)fs_size(".kode/appsfiles/demo/big.bin"));
    TEST_ASSERT_FALSE_MESSAGE(fp_there("s.txt"),
        "the step that ended one file began the next");
    TEST_ASSERT_NULL(ao_spy_take());
    (void)qf_support_pump(AO_Storage, 1U);
    assert_fp_file("s.txt", FP_A, sizeof(FP_A));

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_EQUAL_INT(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_UINT8(2U, r->written);
    assert_put_bufs_freed();
}

TEST_CASE("a put that meets a transfer in flight answers busy",
          "[storage_ao][appfiles][put][turn]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false } };

    storage_fresh();
    fake_psram_reset();
    hold_reader();

    post_files_put("demo", f, 1U, APPDATA_MEDIUM_FS);
    wait_out_turn();

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, r->rc);
    TEST_ASSERT_TRUE_MESSAGE(r->busy, "a busy refusal is told apart");
    TEST_ASSERT_FALSE(r->damaged);
    TEST_ASSERT_EQUAL_UINT8(0U, r->written);
    assert_put_bufs_freed();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsfiles"));
    release_reader();
    drain_write();
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a refused put was answered twice");
}

TEST_CASE("a failed put that made a folder of many files removes it over "
          "several steps, at most one pass a step", "[storage_ao][appfiles][put]")
{
    static char names[FP_MANY + 1U][16];
    FpFile      f[FP_MANY + 1U];
    int         was;
    unsigned    removing = 0U;

    storage_fresh();
    fake_psram_reset();
    for ( uint8_t i = 0U; (FP_MANY + 1U) > i; ++i )
    {
        /* Half in a subfolder, so the removal empties both levels. */
        if ( (i % 2U) == 0U )
        {
            (void)snprintf(names[i], sizeof(names[i]), "f%02u", (unsigned)i);
        }
        else
        {
            (void)snprintf(names[i], sizeof(names[i]), "s/f%02u", (unsigned)i);
        }
        f[i].name    = names[i];
        f[i].data    = FP_A;
        f[i].len     = sizeof(FP_A);
        f[i].bad_crc = false;
    }
    (void)snprintf(names[FP_MANY], sizeof(names[FP_MANY]), "zz");

    post_files_put("demo", f, (uint8_t)(FP_MANY + 1U), APPDATA_MEDIUM_FS);
    fp_block_tmp("zz");
    for ( unsigned i = 0U; (FP_MANY + 1U) > i; ++i )
    {
        (void)qf_support_pump(AO_Storage, 1U);
    }
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "answered before the folder went");
    was = fp_entries();
    TEST_ASSERT_TRUE_MESSAGE(was > (int)(2U * FP_ONE_PASS),
                             "the files were not written");

    for ( unsigned i = 0U; (64U > i) && (0 <= fp_entries()); ++i )
    {
        (void)qf_support_pump(AO_Storage, 1U);
        int const now = fp_entries();
        if ( now < was )
        {
            ++removing;
        }
        if ( 0 <= now )
        {
            /* A pass, and the directory it emptied. */
            TEST_ASSERT_TRUE_MESSAGE((was - now) <= (int)(FP_ONE_PASS + 1U),
                                     "one step took more than one pass");
            was = now;
        }
    }
    TEST_ASSERT_FALSE_MESSAGE(fp_there(""), "the folder the put made stayed");
    TEST_ASSERT_TRUE_MESSAGE(removing >= 5U, "the removal ran in too few steps");

    const AppFilesPutRspEvt *r = take_files_put();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, r->rc);
    TEST_ASSERT_EQUAL_STRING("zz", r->failed);
    TEST_ASSERT_EQUAL_UINT8(FP_MANY, r->written);
    assert_put_bufs_freed();
}

/* ---- An app's files folder goes with the app --------------------------------
 * Erasing an app, deleting an evicted app's folders and the factory reset take
 * the files folder too, one pass of the removal a step, as a failed put takes
 * a folder it made; the answer comes once both trees are done. Deleting the
 * data folder alone, as the console and an install's own tidy step do, leaves
 * the files folder where it is. */

#define FR_SUBS       64U   /**< Subfolders of a full folder: a package's 64
                             *   files, one in each.                          */
#define FR_PAST_CAP   66U   /**< Subfolders that take more passes than one
                             *   removal makes: two a subfolder.              */
#define FR_WAIT_SUBS  20U   /**< Subfolders of the folder an erase waits for. */
#define FR_STEPS_MAX  (KODE_APPFILES_RM_PASSES_MAX + 16U) /**< Steps a case
                             *   allows a removal before it calls it silent.  */
#define FR_PATH_MAX   256U  /**< A test path under a files tree.            */
#define FR_REL_MAX    32U   /**< A path inside one files folder.             */
#define FR_SAY_MAX    48U   /**< Words a case looks for in the log.          */

/** @brief Put a one-byte file at @p rel inside @p project's files folder. */
static void fr_put(bool card, const char *project, const char *rel)
{
    char path[FR_PATH_MAX];

    (void)snprintf(path, sizeof(path), ".kode/appsfiles/%s/%s", project, rel);
    if ( card )
    {
        fake_media_put_sd_path(path, "x", 1U);
    }
    else
    {
        fake_media_put_fs_path(path, "x", 1U);
    }
}

/** @brief Whether @p rel ("" for the folder) is inside @p project's files
 *         folder. */
static bool fr_there(bool card, const char *project, const char *rel)
{
    char        path[FR_PATH_MAX];
    const char *dir = fake_media_fs_dir();

    if ( card )
    {
        dir = fake_media_sd_dir();
    }
    if ( '\0' == rel[0] )
    {
        (void)snprintf(path, sizeof(path), ".kode/appsfiles/%s", project);
    }
    else
    {
        (void)snprintf(path, sizeof(path), ".kode/appsfiles/%s/%s", project,
                       rel);
    }
    return fake_media_file_exists(dir, path);
}

/** @brief Fill demo's internal files folder with @p subs subfolders, one file
 *         in each. */
static void fr_put_subs(unsigned subs)
{
    char rel[FR_REL_MAX];

    for ( unsigned i = 0U; subs > i; ++i )
    {
        (void)snprintf(rel, sizeof(rel), "s%02u/f.txt", i);
        fr_put(false, "demo", rel);
    }
}

/** @brief Entries in demo's internal files folder, its subfolders' included;
 *         -1 with no folder. */
static int fr_entries(void)
{
    return fp_entries();
}

/** @brief Ask for demo's folders, data and files, to go, through the door. */
static void ask_folders_rm(const char *project)
{
    TEST_ASSERT_EQUAL_INT(KODE_OK, app_folders_rm_request(project, ao_spy()));
}

/** @brief Run a step at a time until the delete is answered, and take it. */
static const AppDataRmRspEvt *take_folders_rm(void)
{
    for ( unsigned i = 0U; (FR_STEPS_MAX > i) && (0U == ao_spy_count()); ++i )
    {
        (void)qf_support_pump(AO_Storage, 1U);
    }

    const QEvt *ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the delete went unanswered");
    TEST_ASSERT_EQUAL_INT(APPDATA_RM_RSP_SIG, (int)ev->sig);
    return (const AppDataRmRspEvt *)ev;
}

TEST_CASE("erasing an app removes its files folder on both media",
          "[storage_ao][appfiles][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_fs_image("demo.bin", "demo");
    fr_put(false, "demo", "a.txt");
    fr_put(false, "demo", "sub/b.txt");
    fr_put(false, "demo", "log.txt");     /* the app wrote it */
    fr_put(true, "demo", "c.txt");
    fr_put(false, "other", "x.txt");

    ask_wipe("demo");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(1U, r->fs.files);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->sd.folder);
    TEST_ASSERT_FALSE_MESSAGE(fr_there(false, "demo", ""),
                              "the internal files folder stayed");
    TEST_ASSERT_FALSE_MESSAGE(fr_there(true, "demo", ""),
                              "the card's files folder stayed");
    TEST_ASSERT_TRUE_MESSAGE(fr_there(false, "other", "x.txt"),
                             "another app's files went");
}

TEST_CASE("removing an evicted app's data removes its files folder too",
          "[storage_ao][appfiles][appdata]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fr_put(false, "demo", "a.txt");
    fr_put(false, "demo", "sub/b.txt");
    fr_put(true, "demo", "c.txt");

    ask_folders_rm("demo");
    const AppDataRmRspEvt * const r = take_folders_rm();

    TEST_ASSERT_EQUAL_STRING("demo", r->project);
    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/demo"));
    TEST_ASSERT_FALSE_MESSAGE(fr_there(false, "demo", ""),
                              "the internal files folder stayed");
    TEST_ASSERT_FALSE_MESSAGE(fr_there(true, "demo", ""),
                              "the card's files folder stayed");
}

/* The installed app's own tidy step and the console's `appdata_rm` delete the
 * data folder alone: the put before the commit has just written the files. */
TEST_CASE("a delete of the data folder alone leaves the files folder",
          "[storage_ao][appfiles][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fr_put(false, "demo", "a.txt");

    ask_appdata_rm("demo");

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_TRUE(fr_there(false, "demo", "a.txt"));
}

TEST_CASE("the factory reset removes every files folder but the kept app's",
          "[storage_ao][appfiles][wipe][clear]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fr_put(false, "welcome", "a.txt");
    fr_put(false, "demo", "a.txt");
    fr_put(false, "demo", "sub/b.txt");
    fr_put(false, "ghost", "x.txt");      /* no app behind it */
    fr_put(true, "welcome", "a.txt");
    fr_put(true, "scope", "c.txt");

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->sd.folder);
    TEST_ASSERT_FALSE(fr_there(false, "demo", ""));
    TEST_ASSERT_FALSE(fr_there(false, "ghost", ""));
    TEST_ASSERT_FALSE(fr_there(true, "scope", ""));
    TEST_ASSERT_TRUE_MESSAGE(fr_there(false, "welcome", "a.txt"),
                             "the kept app's files went");
    TEST_ASSERT_TRUE_MESSAGE(fr_there(true, "welcome", "a.txt"),
                             "the kept app's card files went");
}

/* With no files folder anywhere an erase and an eviction answer in the step
 * they did before the files tree existed. */
TEST_CASE("an app with a data folder and no files folder erases as before",
          "[storage_ao][appfiles][wipe]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_sd_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);

    ask_wipe("demo");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, ao_spy_count(), "answered at once");
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, ao_spy_count(),
                                     "the wipe took more steps than before");
    const StorageAppWipeRspEvt * const r = take_wipe();
    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->sd.folder);
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_FALSE(on_sd(".kode/appsdata/demo/app.json"));

    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    ask_folders_rm("demo");
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, ao_spy_count(),
                                     "the delete took more steps than before");
    TEST_ASSERT_EQUAL_UINT8(KODE_OK, take_folders_rm()->status);
    TEST_ASSERT_FALSE(on_fs(".kode/appsdata/demo/app.json"));
}

TEST_CASE("a files folder of 64 files in subfolders is removed over several "
          "steps, at most one pass a step", "[storage_ao][appfiles][appdata]")
{
    int      was;
    unsigned removing = 0U;

    storage_fresh();
    fr_put_subs(FR_SUBS);
    was = fr_entries();
    TEST_ASSERT_EQUAL_INT(2 * (int)FR_SUBS, was);

    ask_folders_rm("demo");
    for ( unsigned i = 0U; (FR_STEPS_MAX > i) && (0 <= fr_entries()); ++i )
    {
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, ao_spy_count(),
                                         "answered before the folder went");
        (void)qf_support_pump(AO_Storage, 1U);
        int const now = fr_entries();
        if ( now < was )
        {
            ++removing;
        }
        if ( 0 <= now )
        {
            /* A pass, and the directory it emptied. */
            TEST_ASSERT_TRUE_MESSAGE((was - now) <= (int)(FP_ONE_PASS + 1U),
                                     "one step took more than one pass");
            was = now;
        }
    }
    TEST_ASSERT_FALSE_MESSAGE(fr_there(false, "demo", ""), "the folder stayed");
    TEST_ASSERT_TRUE_MESSAGE(removing >= FR_SUBS, "the removal ran in too few steps");
    TEST_ASSERT_EQUAL_UINT8(KODE_OK, take_folders_rm()->status);
}

/* An evicted app may hold a full files folder on each medium: both go, one
 * pass a step, within the time AO_AppMgr waits for the delete. */
TEST_CASE("a victim with a files folder on each medium is removed inside the "
          "budget", "[storage_ao][appfiles][appdata]")
{
    char     rel[FR_REL_MAX];
    unsigned steps = 0U;

    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    for ( unsigned i = 0U; FR_SUBS > i; ++i )
    {
        (void)snprintf(rel, sizeof(rel), "s%02u/f.txt", i);
        fr_put(false, "demo", rel);
        fr_put(true, "demo", rel);
    }

    ask_folders_rm("demo");
    for ( ; ((2U * FR_STEPS_MAX) > steps) && (0U == ao_spy_count()); ++steps )
    {
        (void)qf_support_pump(AO_Storage, 1U);
    }

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, take_folders_rm()->status);
    TEST_ASSERT_FALSE(fr_there(false, "demo", ""));
    TEST_ASSERT_FALSE(fr_there(true, "demo", ""));
    TEST_ASSERT_TRUE_MESSAGE((APPMGR_TIDY_MS
                              + (steps * KODE_APPFILES_RM_PASS_MS))
                             <= APPMGR_RM_MS,
                             "two folders take longer than AO_AppMgr waits");
}

/* An app may write deeper than the format goes. The removal takes what it
 * reaches, ends, and names the folder that stayed. */
TEST_CASE("a folder deeper than the removal goes ends and says what stayed",
          "[storage_ao][appfiles][appdata]")
{
    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fr_put(false, "demo", "a.txt");
    fr_put(false, "demo", "s/b.txt");
    fr_put(false, "demo", "s/deep/c.txt");
    fake_klog_reset();

    ask_folders_rm("demo");
    const AppDataRmRspEvt * const r = take_folders_rm();

    TEST_ASSERT_EQUAL_UINT8(KODE_IO_ERROR, r->status);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(),
                                             ".kode/appsdata/demo"));
    TEST_ASSERT_FALSE(fr_there(false, "demo", "a.txt"));
    TEST_ASSERT_FALSE(fr_there(false, "demo", "s/b.txt"));
    TEST_ASSERT_TRUE(fr_there(false, "demo", "s/deep/c.txt"));
    TEST_ASSERT_TRUE_MESSAGE(log_says("'/storage/.kode/appsfiles/demo/s' "
                                      "did not empty"),
                             "the log does not name what stayed");
}

/* A file that will not go is named once for its folder, however many passes
 * the removal makes over it. */
TEST_CASE("a file that will not go is said once, not once a pass",
          "[storage_ao][appfiles][appdata]")
{
    char rel[16];

    storage_fresh();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    for ( unsigned i = 0U; i < 10U; ++i )
    {
        (void)snprintf(rel, sizeof(rel), "f%u.txt", i);
        fr_put(false, "demo", rel);
    }
    fr_put(false, "demo", "stuck.txt");
    fake_storage_libc_remove_fails("stuck.txt");
    fake_klog_reset();

    ask_folders_rm("demo");
    const AppDataRmRspEvt * const r = take_folders_rm();
    fake_storage_libc_remove_fails(NULL);

    TEST_ASSERT_EQUAL_UINT8(KODE_IO_ERROR, r->status);
    TEST_ASSERT_TRUE(fr_there(false, "demo", "stuck.txt"));
    TEST_ASSERT_FALSE(fr_there(false, "demo", "f0.txt"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, log_count("stuck.txt' would not go"),
                                   "the file was named once a pass");
}

/* An app may write more than a package carries: past the passes one removal
 * makes, what is left stays and the log says so, so the answer is never held
 * by a folder that keeps growing. */
TEST_CASE("a folder past the passes a removal makes ends and says what stayed",
          "[storage_ao][appfiles][appdata]")
{
    char said[FR_SAY_MAX];

    storage_fresh();
    fr_put_subs(FR_PAST_CAP);
    fake_klog_reset();

    ask_folders_rm("demo");
    const AppDataRmRspEvt * const r = take_folders_rm();
    (void)snprintf(said, sizeof(said), "did not empty in %u passes",
                   (unsigned)KODE_APPFILES_RM_PASSES_MAX);

    TEST_ASSERT_EQUAL_UINT8(KODE_IO_ERROR, r->status);
    TEST_ASSERT_TRUE(fr_there(false, "demo", ""));
    TEST_ASSERT_TRUE_MESSAGE(fr_entries() < (int)(2U * FR_PAST_CAP),
                             "the removal took nothing");
    TEST_ASSERT_TRUE_MESSAGE(log_says(said),
                             "the log does not say the removal stopped");
}

#define FR_RESET_APPS  3U   /**< Apps of a reset whose full files folders
                             *   take more passes than the clear shares.      */

/* Three folders of a package's files each take 128 passes past their first:
 * more than the KODE_RESET_FILES_PASSES a clear shares. The clear ends inside
 * the files step's budget, the folder in hand and the one after it stay, and
 * the log counts them and names the first. */
TEST_CASE("a reset over several large files folders ends inside its budget "
          "and counts what stayed", "[storage_ao][appfiles][wipe][clear]")
{
    static const char *const app[FR_RESET_APPS] = { "a1", "a2", "a3" };
    char     rel[FR_REL_MAX];
    char     first[FR_SAY_MAX];
    unsigned steps  = 0U;
    unsigned stayed = 0U;
    unsigned named  = 0U;

    storage_fresh();
    for ( unsigned a = 0U; FR_RESET_APPS > a; ++a )
    {
        for ( unsigned i = 0U; FR_SUBS > i; ++i )
        {
            (void)snprintf(rel, sizeof(rel), "s%02u/f.txt", i);
            fr_put(false, app[a], rel);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE((FR_RESET_APPS * ((2U * FR_SUBS) + 1U))
                             > KODE_RESET_FILES_PASSES,
                             "the folders fit the shared passes");
    fake_klog_reset();

    ask_clear("welcome");
    for ( ; (CLEAR_STEPS_MAX > steps) && (0U == ao_spy_count()); ++steps )
    {
        (void)qf_support_pump(AO_Storage, 1U);
    }
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_TRUE_MESSAGE(steps <= KODE_RESET_FILES_STEPS,
                             "the clear took more steps than its budget");
    TEST_ASSERT_TRUE(KODE_RESET_FILES_MS
                     >= (KODE_STORAGE_TURN_MS
                         + (steps * KODE_RESET_FILES_STEP_MS)));
    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_LEFT, r->fs.folder);
    for ( unsigned a = 0U; FR_RESET_APPS > a; ++a )
    {
        if ( fr_there(false, app[a], "") )
        {
            ++stayed;
            (void)snprintf(first, sizeof(first), "the first '%s'", app[a]);
            if ( log_says(first) )
            {
                ++named;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, stayed, "not one folder went whole");
    TEST_ASSERT_TRUE_MESSAGE(log_says("2 files folder(s) stay"),
                             "the log does not count what stayed");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, named,
                                   "the log does not name a folder that stayed");
    TEST_ASSERT_TRUE_MESSAGE(r->more, "the answer does not say more is left");

    /* The clears AO_Boot asks for after it take the rest. */
    bool     more   = true;
    unsigned clears = 1U;

    for ( ; more && (KODE_RESET_FILES_CLEARS > clears); ++clears )
    {
        ask_clear("welcome");
        for ( unsigned i = 0U; (CLEAR_STEPS_MAX > i) && (0U == ao_spy_count()); ++i )
        {
            (void)qf_support_pump(AO_Storage, 1U);
        }
        more = take_wipe()->more;
    }
    TEST_ASSERT_FALSE_MESSAGE(more, "the clears ran out with folders left");
    for ( unsigned a = 0U; FR_RESET_APPS > a; ++a )
    {
        TEST_ASSERT_FALSE_MESSAGE(fr_there(false, app[a], ""),
                                  "a files folder stayed after the last clear");
    }
}

#define FR_RESET_SUBS  20U  /**< Subfolders of each folder the reset's clear
                             *   takes whole: three of them fit the passes
                             *   the clear shares.                            */

/* The apps step leaves every files folder to the clear (test_appmgr_ao.c's
 * half of the case): the clear that follows takes them all, the data
 * folders the apps step did not reach with them, and keeps the kept app's. */
TEST_CASE("after a reset over three apps with files folders the clear removes "
          "the folders", "[storage_ao][appfiles][wipe][clear]")
{
    static const char *const app[FR_RESET_APPS] = { "a1", "a2", "a3" };
    char rel[FR_REL_MAX];

    storage_fresh();
    TEST_ASSERT_TRUE_MESSAGE((FR_RESET_APPS * 2U * FR_RESET_SUBS)
                             <= KODE_RESET_FILES_PASSES,
                             "the folders do not fit the shared passes");
    for ( unsigned a = 0U; FR_RESET_APPS > a; ++a )
    {
        for ( unsigned i = 0U; FR_RESET_SUBS > i; ++i )
        {
            (void)snprintf(rel, sizeof(rel), "s%02u/f.txt", i);
            fr_put(false, app[a], rel);
        }
    }
    fr_put(false, "welcome", "a.txt");

    ask_clear("welcome");
    for ( unsigned i = 0U; (CLEAR_STEPS_MAX > i) && (0U == ao_spy_count()); ++i )
    {
        (void)qf_support_pump(AO_Storage, 1U);
    }
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8(APP_WIPE_FOLDER_REMOVED, r->fs.folder);
    TEST_ASSERT_FALSE_MESSAGE(r->more, "more is said left with nothing left");
    for ( unsigned a = 0U; FR_RESET_APPS > a; ++a )
    {
        TEST_ASSERT_FALSE_MESSAGE(fr_there(false, app[a], ""),
                                  "a files folder stayed");
    }
    TEST_ASSERT_TRUE(fr_there(false, "welcome", "a.txt"));
}

TEST_CASE("an erase asked while a files folder is being removed waits its turn",
          "[storage_ao][appfiles][wipe][turn]")
{
    const QEvt *ev;

    storage_fresh();
    fr_put_subs(FR_WAIT_SUBS);
    put_fs_image("other.bin", "other");

    ask_folders_rm("demo");
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, ao_spy_count(), "the removal ended at once");

    ask_wipe("other");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, ao_spy_count(),
                                     "the erase did not wait for the removal");
    TEST_ASSERT_TRUE_MESSAGE(on_fs("other.bin"), "erased under the removal");

    for ( unsigned i = 0U; (FR_STEPS_MAX > i) && (2U > ao_spy_count()); ++i )
    {
        (void)qf_support_pump(AO_Storage, 1U);
    }
    ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL(ev);
    TEST_ASSERT_EQUAL_INT(APPDATA_RM_RSP_SIG, (int)ev->sig);
    TEST_ASSERT_EQUAL_UINT8(KODE_OK, ((const AppDataRmRspEvt *)ev)->status);
    ev = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(ev, "the erase went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_APP_WIPE_RSP_SIG, (int)ev->sig);
    TEST_ASSERT_EQUAL_UINT8(1U, ((const StorageAppWipeRspEvt *)ev)->fs.files);
    TEST_ASSERT_FALSE(on_fs("other.bin"));
    TEST_ASSERT_FALSE(fr_there(false, "demo", ""));
}

TEST_CASE("a write refused while a files folder is being removed names the "
          "removal", "[storage_ao][appfiles][say]")
{
    storage_fresh();
    fr_put_subs(FR_WAIT_SUBS);

    ask_folders_rm("demo");
    (void)qf_support_pump(AO_Storage, 1U);
    fake_klog_reset();
    ask_write("x.bin", s_big, 16U);

    TEST_ASSERT_TRUE_MESSAGE(log_says("the files folder of 'demo'"),
                             "the refusal blames something else");
    ao_spy_drain();
    for ( unsigned i = 0U; (FR_STEPS_MAX > i) && fr_there(false, "demo", ""); ++i )
    {
        (void)qf_support_pump(AO_Storage, 1U);
    }
    TEST_ASSERT_FALSE(fr_there(false, "demo", ""));
}

TEST_CASE("a write refused while a files put runs names the put",
          "[storage_ao][appfiles][say]")
{
    FpFile const f[] = { { "a.txt", FP_A, sizeof(FP_A), false },
                         { "b.txt", FP_B, sizeof(FP_B), false } };

    storage_fresh();
    fake_psram_reset();
    post_files_put("demo", f, 2U, APPDATA_MEDIUM_FS);
    fake_klog_reset();
    ask_write("x.bin", s_big, 16U);

    TEST_ASSERT_TRUE_MESSAGE(log_says("the files of 'demo'"),
                             "the refusal blames something else");
    ao_spy_drain();
    drain_write();
}

/* ---- A folder read during a transfer waits for it ---------------------------
 * The launcher saves its list to the card right after an install, and the
 * console and the launcher ask for folders in that same moment: a read that
 * answered "nothing there" drew a row without its name or its icon. */

static uint8_t s_scope_icon[KAPP_ICON_BYTES];

/** @brief Put "scope"'s folder, json and icon, on the internal partition. */
static void put_scope_folder(void)
{
    fake_media_put_fs_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_media_put_fs_path(".kode/appsdata/scope/icon.k64", s_scope_icon,
                           sizeof(s_scope_icon));
}

/** @brief Ask for @p project's folder as the AO's own loop would deliver it. */
static void post_read(const char *project)
{
    appdata_request(project, ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
}

TEST_CASE("a folder read during a transfer waits for it and is answered with "
          "the real fields", "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_scope_folder();
    hold_reader();

    post_read("scope");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the read was answered during the "
                                            "transfer");

    release_reader();
    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_STRING("scope", f->project);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_OK, f->json_status);
    TEST_ASSERT_EQUAL_STRING("Scope", f->name);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_OK, f->icon_status);
}

TEST_CASE("two folder reads during a transfer are both answered, in order",
          "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_scope_folder();
    hold_reader();

    post_read("other");
    post_read("scope");
    TEST_ASSERT_NULL(ao_spy_take());

    release_reader();
    TEST_ASSERT_EQUAL_STRING("other", take_fields(0U)->project);
    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_STRING("scope", f->project);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a read was answered twice");
}

TEST_CASE("a folder read that waits past the bound is answered as it is "
          "during a transfer", "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_scope_folder();
    hold_reader();

    post_read("scope");
    (void)qf_support_tick(AO_Storage, TURN_STEPS - 5U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "answered before the bound");

    wait_out_turn();
    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_NONE, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_NONE, f->json_status);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_BUSY, f->icon_status);

    release_reader();
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a read was answered twice");
}

TEST_CASE("a read over the room for waiting reads is answered at once, and the "
          "rest in order", "[storage_ao][appdata][read]")
{
    char project[8];

    storage_fresh();
    hold_reader();

    for ( unsigned i = 0U; (KODE_STORAGE_READ_WAIT_DEPTH + 1U) > i; ++i )
    {
        (void)snprintf(project, sizeof(project), "p%u", i);
        post_read(project);
    }
    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("p8", f->project,
        "the read over the room was not the one answered at once");
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_NONE, f->medium);
    TEST_ASSERT_NULL(ao_spy_take());

    release_reader();
    for ( unsigned i = 0U; KODE_STORAGE_READ_WAIT_DEPTH > i; ++i )
    {
        (void)snprintf(project, sizeof(project), "p%u", i);
        TEST_ASSERT_EQUAL_STRING(project, take_fields(0U)->project);
    }
    TEST_ASSERT_NULL(ao_spy_take());
}

/* An icon travels as KODE_APP_ICON_PIECES events from a pool that holds one
 * icon's worth, so the next icon cannot start while the last is still with its
 * reader, and a block that goes back to the pool says nothing: the read tries
 * again after a pause, inside the same bound, and answers `busy` only when that
 * runs out. */
TEST_CASE("a folder read whose icon finds the icon pool short is answered with "
          "the icon once the blocks are free", "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_scope_folder();
    AppDataIconEvt *held = hold_icon_block();

    post_read("scope");
    (void)qf_support_tick(AO_Storage, 5U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(),
        "the read was answered with no icon at once");

    QF_gc(&held->super);
    (void)qf_support_tick(AO_Storage, 5U);

    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);
    TEST_ASSERT_EQUAL_UINT8(KAPP_JSON_OK, f->json_status);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_OK, f->icon_status);
}

/* A retry that finds the pool still short is a look at the pool and nothing
 * more: a pause that read the icon file again would keep this AO, which ranks
 * above the reader that must hand the blocks back, busy for the whole wait. The
 * event pool is emptied here, so a retry that took the fields event first would
 * find none and answer at once. */
TEST_CASE("a read that waits for icon blocks takes nothing while they are short",
          "[storage_ao][appdata][read]")
{
    AppDataFieldsEvt *fill[KQP_MEDIUM_POOL_COUNT];
    unsigned          n = 0U;

    storage_fresh();
    put_scope_folder();
    AppDataIconEvt *held = hold_icon_block();

    post_read("scope");
    while ( KQP_MEDIUM_POOL_COUNT > n )
    {
        fill[n] = Q_NEW_X(AppDataFieldsEvt, 0U, APPDATA_FIELDS_SIG);
        if ( NULL == fill[n] )
        {
            break;
        }
        ++n;
    }
    (void)qf_support_tick(AO_Storage, 10U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(),
        "a retry took what it needs from the event pool before the blocks "
        "were free");

    for ( unsigned i = 0U; n > i; ++i )
    {
        QF_gc(&fill[i]->super);
    }
    QF_gc(&held->super);
    (void)qf_support_tick(AO_Storage, 5U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_ICON_OK,
                            take_fields(KODE_APP_ICON_PIECES)->icon_status);
}

TEST_CASE("a read that waits for an icon block keeps the reads behind it in "
          "order", "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_scope_folder();
    AppDataIconEvt *held = hold_icon_block();

    post_read("scope");
    post_read("other");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a read went ahead of the one "
                                            "that waits for its icon");

    QF_gc(&held->super);
    (void)qf_support_tick(AO_Storage, 5U);
    TEST_ASSERT_EQUAL_STRING("scope", take_fields(KODE_APP_ICON_PIECES)->project);
    TEST_ASSERT_EQUAL_STRING("other", take_fields(0U)->project);
}

/* A manifest read is the same read seen from the listing: a project dropped
 * from `appdata_ls` because its .bin was read during a transfer is the fault a
 * folder read answered "nothing there" is. It waits in the same line. */

/** @brief Take the next answer and assert it is a manifest answer. */
static const StorageDescRspEvt *take_desc(void)
{
    const QEvt * const e = ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the manifest read went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_DESC_RSP_SIG, (int)e->sig);
    return (const StorageDescRspEvt *)e;
}

TEST_CASE("a manifest read during a transfer waits for it and is answered with "
          "the project", "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_fs_image("demo.bin", "demo");
    hold_reader();

    storage_desc_request("demo.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the manifest was answered during "
                                            "the transfer");

    release_reader();
    const StorageDescRspEvt *r = take_desc();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KODE_OK, r->status);
    TEST_ASSERT_EQUAL_STRING("demo", r->project);
    TEST_ASSERT_EQUAL_STRING("demo.bin", r->name);
}

TEST_CASE("a manifest read that waits past the bound is refused as it is during "
          "a transfer", "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_fs_image("demo.bin", "demo");
    hold_reader();

    storage_desc_request("demo.bin", ao_spy());
    (void)qf_support_tick(AO_Storage, TURN_STEPS - 5U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "refused before the bound");

    wait_out_turn();
    const StorageDescRspEvt *r = take_desc();
    TEST_ASSERT_NOT_EQUAL((uint8_t)KODE_OK, r->status);
    TEST_ASSERT_EQUAL_STRING("", r->project);

    release_reader();
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "a manifest was answered twice");
}

/* The answer carries the image's build id: what tells a card's file apart
 * from another build of the same app at the same length. */
TEST_CASE("a manifest read answers with the image's build id",
          "[storage_ao][appdata][read]")
{
    static uint8_t prefix[KAPP_PREFIX_LEN];
    esp_app_desc_t desc;
    uint8_t        want[KAPP_BUILD_LEN];

    storage_fresh();
    (void)memset(prefix, 0xFF, sizeof(prefix));
    (void)memset(&desc, 0, sizeof(desc));
    desc.magic_word = ESP_APP_DESC_MAGIC_WORD;
    (void)snprintf(desc.project_name, sizeof(desc.project_name), "%s", "demo");
    (void)memset(desc.app_elf_sha256, 0x7E, sizeof(desc.app_elf_sha256));
    (void)memcpy(&prefix[KAPP_IDF_DESC_OFF], &desc, sizeof(desc));
    fake_media_put_fs_path("demo.bin", prefix, sizeof(prefix));

    storage_desc_request("demo.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);

    const StorageDescRspEvt *r = take_desc();
    (void)memset(want, 0x7E, sizeof(want));
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KODE_OK, r->status);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, r->build, KAPP_BUILD_LEN);
}

/**
 * @brief Put a file whose front is an ESP image header for @p chip, and a
 *        descriptor naming @p project.
 * @param name    The file, on the internal volume.
 * @param project Its project name.
 * @param chip    The header's chip id.
 */
static void put_chip_image(const char *name, const char *project, uint16_t chip)
{
    static uint8_t prefix[KAPP_PREFIX_LEN];
    esp_app_desc_t desc;

    (void)memset(prefix, 0xFF, sizeof(prefix));
    prefix[0] = KAPP_IMAGE_MAGIC;
    prefix[KAPP_IMAGE_CHIP_OFF]      = (uint8_t)(chip & 0xFFU);
    prefix[KAPP_IMAGE_CHIP_OFF + 1U] = (uint8_t)(chip >> 8U);
    (void)memset(&desc, 0, sizeof(desc));
    desc.magic_word = ESP_APP_DESC_MAGIC_WORD;
    (void)snprintf(desc.project_name, sizeof(desc.project_name), "%s", project);
    (void)memcpy(&prefix[KAPP_IDF_DESC_OFF], &desc, sizeof(desc));
    fake_media_put_fs_path(name, prefix, sizeof(prefix));
}

/* The project names an image; the chip says which processor it is for. A
 * kodeOS image and the radio's are told apart from an app by both. */
TEST_CASE("a manifest read answers with the chip the image is for",
          "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_chip_image("os.bin", "kodeos", (uint16_t)KAPP_CHIP_ESP32P4);
    put_chip_image("radio.bin", "kode_c5", (uint16_t)KAPP_CHIP_ESP32C5);

    storage_desc_request("os.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
    const StorageDescRspEvt *r = take_desc();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KODE_OK, r->status);
    TEST_ASSERT_EQUAL_STRING("kodeos", r->project);
    TEST_ASSERT_EQUAL_HEX16(KAPP_CHIP_ESP32P4, r->chip);

    storage_desc_request("radio.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
    r = take_desc();
    TEST_ASSERT_EQUAL_STRING("kode_c5", r->project);
    TEST_ASSERT_EQUAL_HEX16(KAPP_CHIP_ESP32C5, r->chip);
}

TEST_CASE("a manifest read of a file that is no image answers no chip",
          "[storage_ao][appdata][read]")
{
    static uint8_t junk[KAPP_PREFIX_LEN];

    storage_fresh();
    (void)memset(junk, 0x12, sizeof(junk));
    fake_media_put_fs_path("junk.bin", junk, sizeof(junk));

    storage_desc_request("junk.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_EQUAL_HEX16(0U, take_desc()->chip);
}

/* A path names its volume: the file read is that one, and not the namesake a
 * bare name's search finds first. */
TEST_CASE("a manifest read by path reads that file and no namesake",
          "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_sd_image("demo.bin", "oncard");
    put_fs_image("demo.bin", "inside");

    storage_desc_request("/storage/demo.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);

    const StorageDescRspEvt *r = take_desc();
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KODE_OK, r->status);
    TEST_ASSERT_EQUAL_STRING("inside", r->project);
    TEST_ASSERT_EQUAL_STRING("/storage/demo.bin", r->name);
}

TEST_CASE("a manifest read and a folder read wait in one line, in order",
          "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_fs_image("demo.bin", "demo");
    put_scope_folder();
    hold_reader();

    post_read("scope");
    storage_desc_request("demo.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
    storage_desc_request("demo.bin", ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_NULL(ao_spy_take());

    release_reader();
    TEST_ASSERT_EQUAL_STRING("scope", take_fields(KODE_APP_ICON_PIECES)->project);
    TEST_ASSERT_EQUAL_STRING("demo", take_desc()->project);
    TEST_ASSERT_EQUAL_STRING("demo", take_desc()->project);
    TEST_ASSERT_NULL(ao_spy_take());
}

/* A case that stops where it is, with a read waiting under its bound, leaves
 * that time event armed, and the next case builds the AO again over it: QF's
 * list of armed time events can then run in a cycle that the next tick walks
 * for ever. storage_fresh() disarms the AO's time events first. */
TEST_CASE("disarming the AO's time events leaves none to fire",
          "[storage_ao][appdata][read]")
{
    storage_fresh();
    put_scope_folder();
    hold_reader();
    post_read("scope");              /* its bound is armed */

    qf_support_disarm_timers(AO_Storage);
    qf_support_time_passes(KQP_TICKS_PER_MS(KODE_STORAGE_TURN_MS) + 10U);

    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U,
        qf_support_waiting_of(AO_Storage, STORAGE_READ_TO_SIG),
        "the bound fired after it was disarmed");
    qf_support_reap_timers();
}

/* A write that waits and a read that waits: the write goes first. A read costs
 * nothing and changes nothing, so it can wait for a write a moment; a write
 * served after the read that arrived beside it would leave that read describing
 * the folder the write is about to replace. Reads never starve a write, which
 * is taken up before any of them. */
TEST_CASE("a waiting write is served before a waiting read, which then sees it",
          "[storage_ao][appdata][read]")
{
    storage_fresh();
    fake_psram_reset();
    hold_reader();

    post_read("demo");                 /* the read arrives first */
    ask_appdata_put("demo", 0U);
    TEST_ASSERT_NULL(ao_spy_take());

    release_reader();
    drain_write();
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, take_put_status(),
        "the read was answered before the write");
    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_STRING("demo", f->project);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(APPDATA_MEDIUM_SD, f->medium,
        "the read did not see the folder the write made");
}

/* ---- The card's fields ------------------------------------------------------ */

/** @brief Ask AO_Storage for one field, from the spy. */
static void ask_field(uint8_t op, kdrv_sd_field_t f, int32_t value)
{
    StorageFieldReqEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_FIELD_REQ_SIG);
    e.who   = ao_spy();
    e.op    = op;
    e.field = (uint16_t)f;
    e.value = value;

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief Take the next answer and assert it is a field response. */
static const StorageFieldEvt *take_field(void)
{
    const QEvt * const e = ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the field request went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_FIELD_RSP_SIG, (int)e->sig);
    return (const StorageFieldEvt *)e;
}

/* The console speaks one language to every chip that carries a field table,
 * and the card is one of them now: three verbs, the field already resolved to
 * the driver's own index, and an answer posted back to whoever asked. */
TEST_CASE("a card field is read, written and dumped for whoever asks",
          "[storage_ao]")
{
    storage_fresh();
    fake_psram_reset();

    ask_field(FIELD_OP_GET, KDRV_SD_BUS_WIDTH, 0);
    const StorageFieldEvt *a = take_field();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)a->rc);
    TEST_ASSERT_EQUAL_INT32((int32_t)KDRV_SD_WIDTH_USE, a->value);

    /* A write comes back with what the driver kept, not with what was asked.
     * Four lines, so the answer cannot be the default it started from. */
    ask_field(FIELD_OP_SET, KDRV_SD_WIDTH_REQ, (int32_t)KBSP_SD_WIDTH);
    a = take_field();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)a->rc);
    TEST_ASSERT_EQUAL_INT32((int32_t)KBSP_SD_WIDTH, a->value);

    ask_field(FIELD_OP_DUMP, KDRV_SD_MOUNTED, 0);
    a = take_field();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)a->rc);
}

/* A refusal is an answer. The console closes its command on the response, so
 * a silent refusal would leave it waiting out its own deadline. */
TEST_CASE("a card field that cannot be answered is refused, and still answered",
          "[storage_ao]")
{
    storage_fresh();
    fake_psram_reset();

    ask_field(FIELD_OP_SET, KDRV_SD_CAPACITY_MB, 1);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)take_field()->rc);

    ask_field(FIELD_OP_SET, KDRV_SD_WIDTH_REQ, 3);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)take_field()->rc);

    fake_media_set_sd_present(false);
    ask_field(FIELD_OP_GET, KDRV_SD_MFG_ID, 0);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)take_field()->rc);
}

/* Nothing else in kodeOS asks, but an app could, and an event posted to NULL
 * is an assert rather than a refusal. */
TEST_CASE("a field request with nobody to answer is served and dropped",
          "[storage_ao]")
{
    StorageFieldReqEvt e;

    storage_fresh();
    fake_psram_reset();

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_FIELD_REQ_SIG);
    e.who   = NULL;
    e.op    = FIELD_OP_GET;
    e.field = (uint16_t)KDRV_SD_MOUNTED;

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
}

/* ---- The card test ---------------------------------------------------------- */

/* This row judges THE BOARD, and the difference from judging the card is the
 * whole reason it is shaped the way it is. The counterfeit microSDs shipped
 * with some units read perfectly and refuse to be written to, so a row that
 * failed on a failed write would condemn a good slot for a bad piece of
 * plastic. What is arranged per case is therefore the card, and what is
 * asserted is which tally the failure landed in. */

/** @brief Ask AO_Storage for the card row, the way `test component=sd` does. */
static void ask_sd_test(void)
{
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_SELFTEST);
    (void)qf_support_pump(AO_Storage, 4U);
}

/** @brief Ask for `sd_verify`, the bench verb that judges the card. */
static void ask_sd_verify(void)
{
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_VERIFY);
    (void)qf_support_pump(AO_Storage, 4U);
}

/** @brief How many calls the card worker made in the last run_sd_script(). */
static unsigned sd_jobs_run;

/**
 * @brief Run a script to its verdict, advancing the clock between steps.
 *
 * The host clock only moves when somebody moves it, so a rate measured across
 * one of these loops is exactly what the case put there - and, because the AO
 * times the transfer calls rather than the wall clock, it is the delay inside
 * khal_sdmmc's fake that lands in the number.
 */
static void run_sd_script(void)
{
    sd_jobs_run = 0U;
    for ( unsigned i = 0U; 600U > i; ++i )
    {
        unsigned n = qf_support_pump(AO_Storage, 8U);

        if ( fake_khal_worker_run_next_for(SD_WORKER) )
        {
            ++sd_jobs_run;
            ++n;
        }
        if ( 0U == n )
        {
            break;
        }
    }
}

/** @brief Take the next record and assert it is the phase expected. */
static const StorageTestEvt *take_phase(uint8_t phase)
{
    const QEvt * const e = ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the script stopped short of a record");
    TEST_ASSERT_EQUAL_INT(STORAGE_TEST_SIG, (int)e->sig);

    const StorageTestEvt * const t = (const StorageTestEvt *)e;
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(phase, t->phase, "phases out of order");
    return t;
}

/** @brief Take the verdict that closes a script. */
static bool take_verdict(const char *name)
{
    const QEvt * const e = ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the script never reached a verdict");
    TEST_ASSERT_EQUAL_INT(TEST_RESULT_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_STRING(name, ((const TestResultEvt *)e)->name);
    return ((const TestResultEvt *)e)->ok;
}

/** @brief Put AO_Storage back with the spy listening for a script's events. */
static void sd_script_fresh(void)
{
    storage_fresh();
    fake_psram_reset();
    ao_spy_subscribe(STORAGE_TEST_SIG);
    ao_spy_subscribe(TEST_RESULT_SIG);
    ao_spy_drain();
}

/** @brief Walk the row's five records, keeping each phase's verdict. */
static void take_all_phases(bool *ok)
{
    for ( uint8_t p = SD_TEST_IDENTIFY; SD_TEST_VERIFY >= p; ++p )
    {
        ok[p - 1U] = take_phase(p)->ok;
    }
}

TEST_CASE("the card row walks its five phases and a healthy slot passes",
          "[storage_ao]")
{
    sd_script_fresh();
    ask_sd_test();
    run_sd_script();

    const StorageTestEvt *t = take_phase(SD_TEST_IDENTIFY);
    TEST_ASSERT_TRUE_MESSAGE(t->ok, "a healthy card failed to identify");
    TEST_ASSERT_EQUAL_UINT8(4U, t->width);
    TEST_ASSERT_EQUAL_UINT32(30000U, t->capacity_mb);
    TEST_ASSERT_EQUAL_STRING("KODE1", t->name);

    t = take_phase(SD_TEST_READ4);
    TEST_ASSERT_TRUE(t->ok);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(4U, t->width, "read on four lines");

    t = take_phase(SD_TEST_READ1);
    TEST_ASSERT_TRUE(t->ok);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(1U, t->width, "and again on one");

    TEST_ASSERT_TRUE(take_phase(SD_TEST_WRITE)->ok);
    TEST_ASSERT_TRUE(take_phase(SD_TEST_VERIFY)->ok);
    TEST_ASSERT_TRUE(take_verdict("sd"));
}

/* The row is not allowed to change the card it was handed. */
TEST_CASE("the card row leaves nothing of its own behind and does not format",
          "[storage_ao]")
{
    bool ok[SD_TEST_STEPS];
    char path[512];
    FILE *f;

    sd_script_fresh();
    (void)snprintf(path, sizeof(path), "%s/keep.bin", fake_media_sd_dir());
    f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    (void)fputc('x', f);
    (void)fclose(f);

    ask_sd_test();
    run_sd_script();

    take_all_phases(ok);
    TEST_ASSERT_TRUE(take_verdict("sd"));
    TEST_ASSERT_FALSE(
        fake_media_file_exists(fake_media_sd_dir(), ".kodeos_sdtest"));
    TEST_ASSERT_TRUE_MESSAGE(
        fake_media_file_exists(fake_media_sd_dir(), "keep.bin"),
        "the row wiped a card it was only supposed to read");
}

/* It puts the slot back on the width an everyday mount asks for, whatever the
 * middle of the run did with it: leaving a unit on four data lines after a
 * production test would leave a counterfeit card one failed write away from a
 * controller that only a reset brings back. */
TEST_CASE("the card row hands the slot back on the everyday width",
          "[storage_ao]")
{
    bool    ok[SD_TEST_STEPS];
    int32_t width = 0;

    sd_script_fresh();
    ask_sd_test();
    run_sd_script();

    take_all_phases(ok);
    TEST_ASSERT_TRUE(take_verdict("sd"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width));
    TEST_ASSERT_EQUAL_INT32((int32_t)KDRV_SD_WIDTH_USE, width);
}

/** @brief How many calls the card seam traced whose text starts with @p what. */
static unsigned traced(const char *what)
{
    unsigned n = 0U;

    for ( unsigned i = 0U; fake_sdmmc_trace_count() > i; ++i )
    {
        const char * const line = fake_sdmmc_trace_line(i);

        if ( (NULL != line) && (strncmp(line, what, strlen(what)) == 0) )
        {
            ++n;
        }
    }
    return n;
}

/* The row judges the slot, so its four lines are mounted as asked. The check
 * that keeps a counterfeit card off four lines would narrow the card before
 * the row looked, and a bad card would fail a good board. */
TEST_CASE("the card row's four-line mount does no write check", "[storage_ao]")
{
    sd_script_fresh();
    fake_sdmmc_fail_wide_writes(true);   /* reads on four lines, takes no write */
    fake_sdmmc_fresh_card();
    fake_sdmmc_trace_reset();

    ask_sd_test();
    TEST_ASSERT_TRUE(run_sd_job());      /* the script's remount */

    TEST_ASSERT_EQUAL_UINT(2U, fake_sdmmc_trace_count());
    TEST_ASSERT_EQUAL_STRING("unmount", fake_sdmmc_trace_line(0U));
    TEST_ASSERT_EQUAL_STRING("mount 4", fake_sdmmc_trace_line(1U));

    run_sd_script();
    const StorageTestEvt * const t = take_phase(SD_TEST_IDENTIFY);
    TEST_ASSERT_TRUE_MESSAGE(t->ok, "the card was narrowed before the row looked");
    TEST_ASSERT_EQUAL_UINT8(4U, t->width);
}

/* A card that takes no write on four lines is the card's fault, not the
 * slot's: the row passes it, and the mount that follows the row - the slot
 * handed back on the everyday width - is the checked one, which leaves the
 * card on one line. The row asks for nothing more after that: a card on the
 * line it was judged to need is where an everyday mount puts it. */
TEST_CASE("the card row on a card that takes no write on four lines passes the "
          "slot and hands the card back on one line", "[storage_ao]")
{
    unsigned const chunks = (KODE_SD_TEST_KB * 1024U) / (32U * 1024U);
    int32_t        width  = 0;

    sd_script_fresh();
    fake_sdmmc_fail_wide_writes(true);
    fake_sdmmc_fresh_card();
    fake_sdmmc_trace_reset();

    ask_sd_test();
    run_sd_script();

    const StorageTestEvt *t = take_phase(SD_TEST_IDENTIFY);
    TEST_ASSERT_TRUE(t->ok);
    TEST_ASSERT_EQUAL_UINT8(4U, t->width);
    t = take_phase(SD_TEST_READ4);
    TEST_ASSERT_TRUE(t->ok);
    TEST_ASSERT_EQUAL_UINT8(4U, t->width);
    t = take_phase(SD_TEST_READ1);
    TEST_ASSERT_TRUE(t->ok);
    TEST_ASSERT_EQUAL_UINT8(1U, t->width);
    TEST_ASSERT_TRUE(take_phase(SD_TEST_WRITE)->ok);
    TEST_ASSERT_TRUE(take_phase(SD_TEST_VERIFY)->ok);
    TEST_ASSERT_TRUE_MESSAGE(take_verdict("sd"), "a bad card condemned a good slot");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, traced("write"),
                                   "two writes: the checked mount after the "
                                   "row fails on four lines and proves the "
                                   "card on one");
    TEST_ASSERT_EQUAL_UINT(2U, traced("mount 4"));    /* the row's, the restore's */
    TEST_ASSERT_EQUAL_UINT_MESSAGE((2U * chunks) + 3U, sd_jobs_run,
                                   "a card on one line was remounted for it");
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width));
    TEST_ASSERT_EQUAL_INT32(1, width);
    TEST_ASSERT_TRUE(kdrv_sd_mounted_everyday());
}

/* Three of the four data lines not reaching the slot is a defect of the unit,
 * and every phase below would be measuring the wrong thing. */
TEST_CASE("a card that comes up on one data line fails the board's verdict",
          "[storage_ao]")
{
    sd_script_fresh();
    fake_sdmmc_set_max_width(1U);

    ask_sd_test();
    run_sd_script();

    const StorageTestEvt * const t = take_phase(SD_TEST_IDENTIFY);
    TEST_ASSERT_FALSE(t->ok);
    TEST_ASSERT_EQUAL_UINT8(1U, t->width);
    TEST_ASSERT_FALSE(take_verdict("sd"));
}

TEST_CASE("an empty slot fails the board's verdict", "[storage_ao]")
{
    sd_script_fresh();
    fake_media_set_sd_present(false);

    ask_sd_test();
    run_sd_script();

    TEST_ASSERT_FALSE(take_phase(SD_TEST_IDENTIFY)->ok);
    TEST_ASSERT_FALSE(take_verdict("sd"));
}

/* The heart of the row: a data line that does not carry shows up as a read
 * that will not complete, because the peripheral checks a CRC per line. The
 * one read the mount makes to prove the card passes; the row's are behind it. */
TEST_CASE("a four-line read that will not complete fails the board's verdict",
          "[storage_ao]")
{
    bool ok[SD_TEST_STEPS];

    sd_script_fresh();
    fake_sdmmc_fail_reads_after(1U);

    ask_sd_test();
    run_sd_script();

    take_all_phases(ok);
    TEST_ASSERT_TRUE_MESSAGE(ok[SD_TEST_IDENTIFY - 1U], "the card identified");
    TEST_ASSERT_FALSE_MESSAGE(ok[SD_TEST_READ4 - 1U],
                              "a read that will not complete is a bad line");
    TEST_ASSERT_FALSE(take_verdict("sd"));
}

/* THE case this whole redesign exists for. The counterfeit cards read
 * perfectly and refuse to be written to, and the board they are sitting in is
 * fine. A row that failed here would condemn good hardware. */
TEST_CASE("a card that refuses to be written to does not condemn the slot",
          "[storage_ao]")
{
    bool ok[SD_TEST_STEPS];

    sd_script_fresh();
    fake_sdmmc_fail_file_writes(true);

    ask_sd_test();
    run_sd_script();

    take_all_phases(ok);
    TEST_ASSERT_TRUE_MESSAGE(ok[SD_TEST_IDENTIFY - 1U], "the card identified");
    TEST_ASSERT_TRUE_MESSAGE(ok[SD_TEST_READ4 - 1U], "and read on four lines");
    TEST_ASSERT_FALSE_MESSAGE(ok[SD_TEST_WRITE - 1U], "and refused the file");
    TEST_ASSERT_TRUE_MESSAGE(take_verdict("sd"),
                             "a bad card condemned a good slot");
}

/* The rates are the reason the row is worth running on a board that already
 * mounts: they are measured across the transfers alone, never across the
 * pacing between them, or every number would describe this AO's politeness. */
TEST_CASE("each transfer reports the rate its own transfers took",
          "[storage_ao]")
{
    sd_script_fresh();
    /* Four milliseconds per 32 KB chunk is 128 ms for the megabyte, which is
     * 8000 KB/s. The pacing between chunks is not in it. */
    fake_sdmmc_set_read_ms(4U);

    ask_sd_test();
    run_sd_script();

    TEST_ASSERT_TRUE(take_phase(SD_TEST_IDENTIFY)->ok);

    const StorageTestEvt * const t = take_phase(SD_TEST_READ4);
    TEST_ASSERT_TRUE(t->ok);
    TEST_ASSERT_EQUAL_UINT32(8000U, t->kb_s);
}

/* A clock that did not move says nothing about speed, and must not divide by
 * zero to say it. */
TEST_CASE("a run with a still clock reports no rate rather than a wrong one",
          "[storage_ao]")
{
    bool ok[SD_TEST_STEPS];

    sd_script_fresh();
    ask_sd_test();
    run_sd_script();

    (void)take_phase(SD_TEST_IDENTIFY);
    TEST_ASSERT_EQUAL_UINT32(0U, take_phase(SD_TEST_READ4)->kb_s);
    ok[0] = true;
    (void)ok;
}

/* The row walks the card between widths, so it is not something to start
 * while anything at all has a file open. */
TEST_CASE("the card row is refused while a file is open, and answered",
          "[storage_ao]")
{
    sd_script_fresh();
    make_file("held.bin", 16U);
    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ask_sd_test();
    run_sd_script();

    TEST_ASSERT_FALSE_MESSAGE(take_verdict("sd"), "the row ran with a file open");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "a refused row printed a phase record");
}

/* A rescan from the launcher posts a mount, and a mount or an unmount would
 * pull the card out mid-run. */
TEST_CASE("a mount arriving during the card row is ignored", "[storage_ao]")
{
    bool ok[SD_TEST_STEPS];

    sd_script_fresh();
    ask_sd_test();

    (void)qf_support_pump(AO_Storage, 2U);
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_UNMOUNT);
    run_sd_script();

    take_all_phases(ok);
    for ( unsigned i = 0U; SD_TEST_STEPS > i; ++i )
    {
        TEST_ASSERT_TRUE_MESSAGE(ok[i], "a stray mount broke the run");
    }
    TEST_ASSERT_TRUE(take_verdict("sd"));
}

/* ---- sd_verify: the card, not the slot -------------------------------------- */

TEST_CASE("sd_verify probes the card's far end and formats it", "[storage_ao]")
{
    sd_script_fresh();
    ask_sd_verify();
    run_sd_script();

    TEST_ASSERT_TRUE(take_phase(SD_VERIFY_PROBE)->ok);

    const StorageTestEvt * const t = take_phase(SD_VERIFY_FORMAT);
    TEST_ASSERT_TRUE(t->ok);
    TEST_ASSERT_EQUAL_UINT32(29999U, t->total_mb);
    TEST_ASSERT_TRUE(take_verdict("sd_verify"));
}

TEST_CASE("sd_verify wipes the card, which the row never does", "[storage_ao]")
{
    char  path[512];
    FILE *f;

    sd_script_fresh();
    (void)snprintf(path, sizeof(path), "%s/keep.bin", fake_media_sd_dir());
    f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    (void)fputc('x', f);
    (void)fclose(f);

    ask_sd_verify();
    run_sd_script();

    (void)take_phase(SD_VERIFY_PROBE);
    (void)take_phase(SD_VERIFY_FORMAT);
    TEST_ASSERT_TRUE(take_verdict("sd_verify"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), "keep.bin"));
}

/* The lie sd_verify exists for: a card claiming thirty gigabytes over eight
 * does not refuse the write past its real end - it wraps it. */
TEST_CASE("sd_verify catches a card that wraps its address space",
          "[storage_ao]")
{
    sd_script_fresh();
    fake_sdmmc_set_alias(16777216U);   /* really 8 GB */

    ask_sd_verify();
    run_sd_script();

    TEST_ASSERT_FALSE_MESSAGE(take_phase(SD_VERIFY_PROBE)->ok,
                              "the tail was found where it should not be");
    (void)take_phase(SD_VERIFY_FORMAT);
    TEST_ASSERT_FALSE(take_verdict("sd_verify"));
}

TEST_CASE("sd_verify catches a card whose far end swallows a write",
          "[storage_ao]")
{
    sd_script_fresh();
    fake_sdmmc_fail_writes(true);

    ask_sd_verify();
    run_sd_script();

    TEST_ASSERT_FALSE(take_phase(SD_VERIFY_PROBE)->ok);
    (void)take_phase(SD_VERIFY_FORMAT);
    TEST_ASSERT_FALSE(take_verdict("sd_verify"));
}

/* A filesystem that covers a fraction of the card is a card that did not
 * really format, whatever it answered. */
TEST_CASE("sd_verify catches a filesystem that covers too little",
          "[storage_ao]")
{
    sd_script_fresh();
    fake_sdmmc_set_total_mb(1000U);   /* on a 30000 MB card */

    ask_sd_verify();
    run_sd_script();

    TEST_ASSERT_TRUE(take_phase(SD_VERIFY_PROBE)->ok);
    const StorageTestEvt * const t = take_phase(SD_VERIFY_FORMAT);
    TEST_ASSERT_FALSE(t->ok);
    TEST_ASSERT_EQUAL_UINT32(1000U, t->total_mb);
    TEST_ASSERT_FALSE(take_verdict("sd_verify"));
}

TEST_CASE("sd_verify on a card that will not take a filesystem fails",
          "[storage_ao]")
{
    sd_script_fresh();
    fake_sdmmc_fail_format(true);

    ask_sd_verify();
    run_sd_script();

    TEST_ASSERT_TRUE(take_phase(SD_VERIFY_PROBE)->ok);
    TEST_ASSERT_FALSE(take_phase(SD_VERIFY_FORMAT)->ok);
    TEST_ASSERT_FALSE(take_verdict("sd_verify"));
}

/* The internal partition's row is unchanged: one scratch file, judged on the
 * spot, and no formatting of anything. */
TEST_CASE("the internal partition's self-test is still one scratch file",
          "[storage_ao]")
{
    sd_script_fresh();
    storage_request(KDRV_MEDIUM_FS, STORAGE_OP_SELFTEST);
    (void)qf_support_pump(AO_Storage, 4U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(TEST_RESULT_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_STRING("fs", ((const TestResultEvt *)e)->name);
    TEST_ASSERT_TRUE(((const TestResultEvt *)e)->ok);
}

/* ---- A blocked task's cat, from an offset ---------------------------------- */

/** @brief Bytes of text the offset-cat cases give their waiter. */
#define CAT_CAP  16U

/**
 * @brief Ask for a cat of /storage/digits.txt into a fresh waiter and settle.
 * @param w      The waiter to fill; its semaphore is created here.
 * @param text   Where the bytes land, at least CAT_CAP.
 * @param offset First byte to read.
 * @param max    Ceiling on bytes read.
 */
static void ask_cat_wait(StorageWaiter *w, char *text, uint32_t offset,
                         uint32_t max)
{
    (void)memset(w, 0, sizeof(*w));
    (void)memset(text, 0, CAT_CAP);
    w->done = khal_sem_create();
    w->text = text;
    w->cap  = CAT_CAP;
    w->rc   = 0xFFU;

    storage_cat_request_wait(w, 1U, "/storage/digits.txt", offset, max);
    settle_card();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, w->ack, "AO_Storage never answered");
}

TEST_CASE("a waiter cat reads from the offset it was given", "[storage_ao]")
{
    StorageWaiter w;
    char          text[CAT_CAP];

    storage_fresh();
    fake_media_put_fs_file("digits.txt", "0123456789");

    ask_cat_wait(&w, text, 4U, 3U);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_UINT32(3U, w.got);
    TEST_ASSERT_EQUAL_STRING("456", text);
    TEST_ASSERT_TRUE(w.cut);
}

TEST_CASE("a waiter cat that reaches the end is not cut", "[storage_ao]")
{
    StorageWaiter w;
    char          text[CAT_CAP];

    storage_fresh();
    fake_media_put_fs_file("digits.txt", "0123456789");

    ask_cat_wait(&w, text, 0U, 10U);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_UINT32(10U, w.got);
    TEST_ASSERT_EQUAL_STRING("0123456789", text);
    TEST_ASSERT_FALSE(w.cut);

    /* The tail from the middle ends exactly at the end too. */
    ask_cat_wait(&w, text, 6U, 10U);
    TEST_ASSERT_EQUAL_UINT32(4U, w.got);
    TEST_ASSERT_EQUAL_STRING("6789", text);
    TEST_ASSERT_FALSE(w.cut);
}

TEST_CASE("a waiter cat past the end gets nothing and is not cut",
          "[storage_ao]")
{
    StorageWaiter w;
    char          text[CAT_CAP];

    storage_fresh();
    fake_media_put_fs_file("digits.txt", "0123456789");

    ask_cat_wait(&w, text, 20U, 10U);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_UINT32(0U, w.got);
    TEST_ASSERT_FALSE(w.cut);
}

/* ---- Opening by absolute path ---------------------------------------------- */

TEST_CASE("an absolute path opens that file on that volume, not the card's",
          "[storage_ao]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path("kode/kode.json", "{\"sd\":1}", 8U);
    fake_media_put_fs_path("kode/kode.json", "{\"fs\":22}", 9U);

    ask_open("/storage/kode/kode.json");

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(STORAGE_OPEN_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StorageOpenRspEvt *)e)->status);
    TEST_ASSERT_EQUAL_UINT32(9U, ((const StorageOpenRspEvt *)e)->size);
    TEST_ASSERT_EQUAL_INT(KDRV_MEDIUM_FS, (int)((const StorageOpenRspEvt *)e)->medium);
    fake_media_set_sd_present(false);
}

TEST_CASE("an absolute path that is not there is an error, with no fallback",
          "[storage_ao]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path("kode/kode.json", "{\"sd\":1}", 8U);

    ask_open("/storage/kode/kode.json");

    TEST_ASSERT_EQUAL_INT(KODE_ERROR, (int)take_open_status());
    fake_media_set_sd_present(false);
}

/* ---- The card's worker ------------------------------------------------------ */

/* What waits on the card is a job on a task of its own, and the AO's step is
 * only ever "hand it over" and "read what came back". The cases below pin the
 * seam: which calls are jobs, what the AO does with the requests that arrive
 * while one is out, and what it does with an answer it is no longer waiting
 * for. */

/** @brief Take the card out of its volume, the way a case starts with one
 *         that has to be mounted: setUp leaves it mounted. */
static void card_out(void)
{
    kdrv_storage_unmount(KDRV_MEDIUM_SD);
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
}

/** @brief Ask for the card to be mounted and let the AO hand the call to its
 *         worker - without running it. */
static void ask_mount_job(void)
{
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_MOUNT);
    (void)qf_support_pump(AO_Storage, 4U);
}

/** @brief Ask for the card to be unmounted and let the AO take the request. */
static void ask_unmount(void)
{
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_UNMOUNT);
    (void)qf_support_pump(AO_Storage, 4U);
}

TEST_CASE("AO_Storage starts its card worker on a PSRAM stack",
          "[storage_ao][worker]")
{
    storage_fresh();

    TEST_ASSERT_TRUE(fake_khal_worker_last_psram_for(SD_WORKER));
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));
}

TEST_CASE("an sd mount is a job on the card worker",
          "[storage_ao][worker]")
{
    storage_fresh();
    card_out();
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));

    ask_mount_job();

    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the mount was not handed to the worker");
    TEST_ASSERT_FALSE_MESSAGE(kdrv_storage_mounted(KDRV_MEDIUM_SD),
                              "the AO mounted the card in its own step");

    TEST_ASSERT_TRUE(run_sd_job());

    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
}

TEST_CASE("an sd unmount is a job, and an open file keeps the card mounted",
          "[storage_ao][worker]")
{
    storage_fresh();
    fake_media_put_sd_path("held.bin", "x", 1U);
    ask_mount_job();
    (void)run_sd_job();
    ao_spy_drain();
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));

    /* Idle: the unmount is a call, and the card is up until it returns. */
    ask_unmount();
    TEST_ASSERT_EQUAL_UINT(1U, fake_khal_worker_pending_for(SD_WORKER));
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));

    /* A file open on the card: the unmount is refused and no call is made,
     * so nothing is inside the VFS when the card would have gone. */
    ask_mount_job();
    (void)run_sd_job();
    ao_spy_drain();
    ask_open("/sdcard/held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ask_unmount();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, fake_khal_worker_pending_for(SD_WORKER),
                                   "an unmount was made under an open file");
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
}

TEST_CASE("a card request that arrives while a call to the card is out is "
          "held, then served", "[storage_ao][worker]")
{
    storage_fresh();
    ask_mount_job();

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    (void)qf_support_pump(AO_Storage, 4U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "the card was asked about during the call");

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the held request was never served");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StoragePathRspEvt *)e)->rc);
}

TEST_CASE("a request for the internal partition is served while a call to "
          "the card is out", "[storage_ao][worker]")
{
    storage_fresh();
    ask_mount_job();

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/storage/x");
    (void)qf_support_pump(AO_Storage, 4U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the partition waited for the card");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the call to the card was not left alone");
    TEST_ASSERT_TRUE(run_sd_job());
}

/* A rescan posts the card's listing and the partition's behind it, and the
 * last one ends the burst. The partition's must not end it first. */
TEST_CASE("a listing behind a held one keeps its place", "[storage_ao][worker]")
{
    storage_fresh();
    ao_spy_subscribe(STORAGE_LIST_END_SIG);
    ask_mount_job();

    storage_list_one(KDRV_MEDIUM_SD, true, false);
    storage_list_one(KDRV_MEDIUM_FS, true, true);
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "the burst ended ahead of the card's part");

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the burst never ended");
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)e->sig);
}

TEST_CASE("a card request over the hold queue's room is refused as busy, "
          "and answered", "[storage_ao][worker]")
{
    storage_fresh();
    ask_mount_job();

    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    (void)qf_support_pump(AO_Storage, 16U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "a request that fits was answered early");

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    (void)qf_support_pump(AO_Storage, 4U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the request over the room went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)((const StoragePathRspEvt *)e)->rc);

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        const QEvt * const r = ao_spy_take();

        TEST_ASSERT_NOT_NULL_MESSAGE(r, "a held request was lost");
        TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)r->sig);
        TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StoragePathRspEvt *)r)->rc);
    }
}

TEST_CASE("a worker with no room leaves the mount refused",
          "[storage_ao][worker]")
{
    storage_fresh();
    card_out();
    fake_khal_worker_refuse_for(SD_WORKER, true);

    ask_mount_job();

    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
}

/* The card hangs and the deadline passes; the call returns long after, with
 * the card gone, and its result is nobody's any more. */
TEST_CASE("a result after the card is gone is dropped, and the AO keeps what "
          "it was told last", "[storage_ao][worker]")
{
    unsigned const steps =
        QF_SUPPORT_STEPS(KDRV_SD_MOUNT_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS);

    storage_fresh();
    card_out();
    ask_mount_job();

    fake_klog_reset();
    (void)qf_support_tick(AO_Storage, steps - 1U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, log_count("did not return in time"),
                                   "the deadline passed too early");
    (void)qf_support_tick(AO_Storage, 1U);
    TEST_ASSERT_EQUAL_UINT(1U, log_count("did not return in time"));

    /* While the call is still out its guard holds: a second mount is held. */
    fake_media_set_sd_present(false);
    ask_mount_job();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "a second call queued behind the first");

    /* The late call returns (the card is gone, so it failed); only then is
     * the held mount made, as a fresh call. */
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
    TEST_ASSERT_EQUAL_UINT(1U, fake_khal_worker_pending_for(SD_WORKER));
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    fake_media_set_sd_present(true);
}

TEST_CASE("a done event that is not the call's is dropped by its sequence",
          "[storage_ao][worker]")
{
    KqpWorkerDoneEvt stray;

    storage_fresh();
    card_out();

    /* With no call out. */
    (void)memset(&stray, 0, sizeof(stray));
    stray.super = (QEvt)QEVT_INITIALIZER(STORAGE_SDJOB_DONE_SIG);
    stray.seq    = 0xBEEFU;
    stray.status = (uint8_t)KODE_OK;
    QASM_DISPATCH(AO_Storage, &stray.super, 0U);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    /* With one out, under a sequence number it was not given. */
    ask_mount_job();
    QASM_DISPATCH(AO_Storage, &stray.super, 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "a stray answer was taken for the call's");
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));

    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
}

/* ---- Which calls are jobs, and which stay -------------------------------- */

/* The row's remounts and raw reads are jobs; its test file is not, because
 * create() may place it on the internal partition and a PSRAM stack must not
 * touch that flash. So the count of calls the worker makes is the audit: a
 * remount to start, the four-line chunks, a remount onto one line and its
 * chunks, a remount back onto the everyday width - and no call for the file.
 * The file is written on that width, the one the slot is handed back at, so
 * no remount comes after the verdict. */
TEST_CASE("the card row's remounts and raw reads are jobs; its file is not",
          "[storage_ao][worker]")
{
    unsigned const chunks = (KODE_SD_TEST_KB * 1024U) / (32U * 1024U);

    sd_script_fresh();
    ask_sd_test();
    run_sd_script();

    TEST_ASSERT_EQUAL_UINT((2U * chunks) + 3U, sd_jobs_run);
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));
    TEST_ASSERT_TRUE(take_phase(SD_TEST_IDENTIFY)->ok);
}

/* sd_verify: the remount, a megabyte written and read back in chunks, the
 * wrap scan's five single-sector reads on a 30000 MB claim, and the format. */
TEST_CASE("sd_verify's probe and format are jobs", "[storage_ao][worker]")
{
    unsigned const chunks = (KODE_SD_TEST_KB * 1024U) / (32U * 1024U);

    sd_script_fresh();
    ask_sd_verify();
    run_sd_script();

    TEST_ASSERT_EQUAL_UINT(1U + (2U * chunks) + 5U + 1U, sd_jobs_run);
    TEST_ASSERT_TRUE(take_phase(SD_VERIFY_PROBE)->ok);
    TEST_ASSERT_TRUE(take_phase(SD_VERIFY_FORMAT)->ok);
    TEST_ASSERT_TRUE(take_verdict("sd_verify"));
}

/* sd_verify judges the card on the width it is used at: through the checked
 * mount, whatever an earlier run or a bench session left in the knob. */
TEST_CASE("sd_verify mounts the card the everyday way", "[storage_ao]")
{
    sd_script_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)kdrv_sd_set(KDRV_SD_CHECK_REQ, 0));
    fake_sdmmc_fresh_card();
    fake_sdmmc_trace_reset();

    ask_sd_verify();
    TEST_ASSERT_TRUE(run_sd_job());      /* the script's remount */

    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, traced("write"), "the card was not checked");
    TEST_ASSERT_TRUE(kdrv_sd_mounted_everyday());
    run_sd_script();
}

TEST_CASE("a card row with no room for a call is refused and answered",
          "[storage_ao][worker]")
{
    sd_script_fresh();
    fake_khal_worker_refuse_for(SD_WORKER, true);

    ask_sd_test();
    run_sd_script();

    TEST_ASSERT_FALSE(take_verdict("sd"));
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
}

/* ---- A call that overruns inside a script ----------------------------------- */

/* The deadline passes with the worker still inside the call. The run ends
 * there, with the records a failure makes and a false verdict; nothing runs
 * against the card or reuses its buffers until the call is back; and the next
 * script starts cleanly after that. */
TEST_CASE("a call that overruns inside the card row ends the run with a false "
          "verdict, and the next row runs after the late return",
          "[storage_ao][worker]")
{
    unsigned const steps =
        QF_SUPPORT_STEPS(KDRV_SD_MOUNT_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS);
    unsigned const mounts = fake_sdmmc_mounts();

    sd_script_fresh();
    ask_sd_test();
    TEST_ASSERT_EQUAL_UINT(1U, fake_khal_worker_pending_for(SD_WORKER));

    (void)qf_support_tick(AO_Storage, steps);

    TEST_ASSERT_FALSE_MESSAGE(take_phase(SD_TEST_IDENTIFY)->ok,
                              "the phase that overran was not failed");
    TEST_ASSERT_FALSE(take_verdict("sd"));
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    /* The worker is still inside: nothing touched the card, and nothing that
     * would reuse its buffers or open a file is served. */
    TEST_ASSERT_EQUAL_UINT(mounts, fake_sdmmc_mounts());
    ask_open("/storage/anything.bin");
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_DENIED, take_open_status(),
                                  "a file was opened under a hung call");
    (void)qf_support_tick(AO_Storage, steps);   /* a pacer left behind is a tick */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "the run went on after its verdict");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kodeos_sdtest"));

    /* A row asked meanwhile waits for the call. */
    ask_sd_test();
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    /* The late return: dropped, and the held row starts from a clean AO. */
    TEST_ASSERT_TRUE(run_sd_job());
    run_sd_script();
    TEST_ASSERT_TRUE(take_phase(SD_TEST_IDENTIFY)->ok);
    (void)take_phase(SD_TEST_READ4);
    (void)take_phase(SD_TEST_READ1);
    (void)take_phase(SD_TEST_WRITE);
    (void)take_phase(SD_TEST_VERIFY);
    TEST_ASSERT_TRUE_MESSAGE(take_verdict("sd"),
                             "the AO stayed wedged after the late return");
}

/* An overrun in the four-line read leaves the slot on four lines the row asked
 * for without the write check: it is put back through the checked mount when
 * the call returns, not skipped. */
TEST_CASE("a call that overruns on four data lines puts the slot back through "
          "the checked mount when it returns", "[storage_ao][worker]")
{
    unsigned const steps =
        QF_SUPPORT_STEPS(KDRV_SD_SECTORS_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS);
    int32_t        width = 0;

    sd_script_fresh();
    ask_sd_test();
    TEST_ASSERT_TRUE(run_sd_job());     /* the remount onto four lines... */
    /* ...and the first four-line chunk is out. */
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_EQUAL_UINT(1U, fake_khal_worker_pending_for(SD_WORKER));
    (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
    TEST_ASSERT_EQUAL_INT32((int32_t)KBSP_SD_WIDTH, width);
    TEST_ASSERT_FALSE(kdrv_sd_mounted_everyday());
    ao_spy_drain();

    (void)qf_support_tick(AO_Storage, steps);
    TEST_ASSERT_FALSE(take_phase(SD_TEST_READ4)->ok);
    TEST_ASSERT_FALSE_MESSAGE(take_verdict("sd"),
                              "an overrun is the slot's, not a pass");

    TEST_ASSERT_TRUE(run_sd_job());     /* the late chunk comes back... */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the card was left without its check");
    TEST_ASSERT_TRUE(run_sd_job());     /* ...and the remount puts it right. */
    TEST_ASSERT_TRUE(kdrv_sd_mounted_everyday());
    (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
    TEST_ASSERT_EQUAL_INT32((int32_t)KDRV_SD_WIDTH_USE, width);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
}

/* An overrun in the one-line read leaves the slot on one data line: it is put
 * back on the width it is handed back at when the call returns, not skipped. */
TEST_CASE("a call that overruns on one data line puts the slot back on four "
          "when it returns", "[storage_ao][worker]")
{
    unsigned const steps =
        QF_SUPPORT_STEPS(KDRV_SD_SECTORS_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS);
    unsigned const chunks = (KODE_SD_TEST_KB * 1024U) / (32U * 1024U);
    int32_t        width  = 0;

    sd_script_fresh();
    ask_sd_test();
    /* The remount, the four-line chunks, the remount onto one line... */
    for ( unsigned i = 0U; (chunks + 2U) > i; ++i )
    {
        for ( unsigned k = 0U;
             (4U > k) && (fake_khal_worker_pending_for(SD_WORKER) == 0U); ++k )
        {
            (void)qf_support_pump(AO_Storage, 8U);
        }
        TEST_ASSERT_TRUE(fake_khal_worker_run_next_for(SD_WORKER));
    }
    /* ...and the first one-line chunk is out. */
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_EQUAL_UINT(1U, fake_khal_worker_pending_for(SD_WORKER));
    (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
    TEST_ASSERT_EQUAL_INT32(1, width);
    ao_spy_drain();

    (void)qf_support_tick(AO_Storage, steps);
    TEST_ASSERT_FALSE(take_phase(SD_TEST_READ1)->ok);
    TEST_ASSERT_FALSE_MESSAGE(take_verdict("sd"),
                              "an overrun is the slot's, not a pass");

    TEST_ASSERT_TRUE(run_sd_job());     /* the late chunk comes back... */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the width was not asked for back");
    TEST_ASSERT_TRUE(run_sd_job());     /* ...and the remount puts it right. */
    (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
    TEST_ASSERT_EQUAL_INT32((int32_t)KDRV_SD_WIDTH_USE, width);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
}

TEST_CASE("sd_verify with a call that overruns ends with a false verdict",
          "[storage_ao][worker]")
{
    unsigned const steps =
        QF_SUPPORT_STEPS(KDRV_SD_MOUNT_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS);

    sd_script_fresh();
    ask_sd_verify();
    (void)qf_support_tick(AO_Storage, steps);

    (void)take_phase(SD_VERIFY_PROBE);
    TEST_ASSERT_FALSE(take_verdict("sd_verify"));
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
}

/* ---- A refused info ----------------------------------------------------------- */

TEST_CASE("an info request over the hold queue's room is answered, not lost",
          "[storage_ao][worker]")
{
    storage_fresh();
    ao_spy_subscribe(STORAGE_INFO_SIG);
    ask_mount_job();
    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    (void)qf_support_pump(AO_Storage, 16U);
    ao_spy_drain();

    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_INFO);
    (void)qf_support_pump(AO_Storage, 4U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "sd_info would wait for the console's "
                                    "watchdog");
    TEST_ASSERT_EQUAL_INT(STORAGE_INFO_SIG, (int)e->sig);
    TEST_ASSERT_FALSE(((const StorageInfoEvt *)e)->usage_known);

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    ao_spy_drain();
}

/* ---- Why the card is not mounted ---------------------------------------------- */

/** @brief Mount the card through the worker, the way a rescan does, and
 *         forget the answer. */
static void mount_through_worker(void)
{
    ask_mount_job();
    (void)run_sd_job();
    ao_spy_drain();
}

/**
 * @brief Ask for a medium's info and take the event AO_Storage publishes.
 * @param medium The medium.
 * @return A copy of the event.
 */
static StorageInfoEvt info_of(kdrv_medium_t medium)
{
    StorageInfoEvt out;

    ao_spy_subscribe(STORAGE_INFO_SIG);
    storage_request(medium, STORAGE_OP_INFO);
    settle_card();

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(STORAGE_INFO_SIG, (int)e->sig);
    out = *(const StorageInfoEvt *)(const void *)e;
    QActive_unsubscribe(ao_spy(), STORAGE_INFO_SIG);
    ao_spy_drain();
    return out;
}

/* About and `sd_info` hear the card's state from this event alone: a card in
 * the slot that cannot be read is not an empty slot. */
TEST_CASE("the card's info says why the card is not mounted",
          "[storage_ao][worker]")
{
    StorageInfoEvt i;

    storage_fresh();
    mount_through_worker();
    i = info_of(KDRV_MEDIUM_SD);
    TEST_ASSERT_TRUE(i.mounted);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KDRV_SD_WHY_NONE, i.why);

    card_out();
    fake_sdmmc_set_no_volume(true);
    mount_through_worker();
    i = info_of(KDRV_MEDIUM_SD);
    TEST_ASSERT_FALSE(i.mounted);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KDRV_SD_WHY_NO_FAT, i.why);

    /* A card that answers on neither width. */
    fake_sdmmc_set_no_volume(false);
    fake_sdmmc_set_max_width(0U);
    mount_through_worker();
    i = info_of(KDRV_MEDIUM_SD);
    TEST_ASSERT_FALSE(i.mounted);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KDRV_SD_WHY_FAILED, i.why);

    fake_sdmmc_set_max_width(4U);
    fake_sdmmc_set_present(false);
    mount_through_worker();
    i = info_of(KDRV_MEDIUM_SD);
    TEST_ASSERT_FALSE(i.mounted);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KDRV_SD_WHY_NO_CARD, i.why);

    /* The internal partition has no card to be missing. */
    i = info_of(KDRV_MEDIUM_FS);
    TEST_ASSERT_TRUE(i.mounted);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KDRV_SD_WHY_NONE, i.why);
}

/* Refused while the card is busy, the info still carries what is known
 * without asking the volume, the reason with it. */
TEST_CASE("an info refused while the card is busy still says why it is not "
          "mounted", "[storage_ao][worker]")
{
    storage_fresh();
    card_out();
    fake_sdmmc_set_no_volume(true);
    mount_through_worker();

    ao_spy_subscribe(STORAGE_INFO_SIG);
    ask_mount_job();
    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    (void)qf_support_pump(AO_Storage, 16U);
    ao_spy_drain();

    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_INFO);
    (void)qf_support_pump(AO_Storage, 4U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(STORAGE_INFO_SIG, (int)e->sig);
    TEST_ASSERT_FALSE(((const StorageInfoEvt *)e)->usage_known);
    TEST_ASSERT_FALSE(((const StorageInfoEvt *)e)->mounted);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)KDRV_SD_WHY_NO_FAT,
                            ((const StorageInfoEvt *)e)->why);

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    QActive_unsubscribe(ao_spy(), STORAGE_INFO_SIG);
    ao_spy_drain();
}

/* A card job in flight with the deferred requests full: the delete is
 * refused at once, and the refusal names the project, so the asker matches
 * it to the delete it waits for and asks again. */
TEST_CASE("a delete refused while the card is busy names its project",
          "[storage_ao][appfiles][appdata]")
{
    storage_fresh();
    card_out();
    fake_sdmmc_set_no_volume(true);
    mount_through_worker();

    ask_mount_job();
    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    (void)qf_support_pump(AO_Storage, 16U);
    ao_spy_drain();

    ask_folders_rm("demo");
    (void)qf_support_pump(AO_Storage, 4U);

    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the delete was not answered");
    TEST_ASSERT_EQUAL_INT(APPDATA_RM_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_UINT8(KODE_DENIED, ((const AppDataRmRspEvt *)e)->status);
    TEST_ASSERT_EQUAL_STRING("demo", ((const AppDataRmRspEvt *)e)->project);
    settle_card();
    ao_spy_drain();
}

TEST_CASE("an unmount the worker cannot take leaves the card mounted",
          "[storage_ao][worker]")
{
    storage_fresh();
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
    fake_khal_worker_refuse_for(SD_WORKER, true);

    ask_unmount();

    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
}

/* The remount that hands the width back at the end of a run overruns: every
 * phase has been judged, so no second record is made for a phase that passed
 * (here the identify's, already published), and the width stays owed - also
 * when the call that pays it overruns in turn. The identify ends the run on
 * one line (the card will not come up on more), so the slot has lines to be
 * put back on; the controller then refuses, so no remount reaches the
 * everyday width until it answers again. */
TEST_CASE("an overrun of the final width restore adds no record and keeps the "
          "width owed", "[storage_ao][worker]")
{
    unsigned const steps =
        QF_SUPPORT_STEPS(KDRV_SD_MOUNT_MAX_MS + KODE_STORAGE_JOB_MARGIN_MS);
    int32_t        width = 0;

    sd_script_fresh();
    fake_sdmmc_set_max_width(1U);       /* the identify fails: one line */
    ask_sd_test();

    TEST_ASSERT_TRUE(run_sd_job());     /* the script's remount */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the width restore was not asked for");
    TEST_ASSERT_FALSE(take_phase(SD_TEST_IDENTIFY)->ok);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    fake_sdmmc_set_deny(true);
    (void)qf_support_tick(AO_Storage, steps);   /* the restore overruns */
    TEST_ASSERT_FALSE(take_verdict("sd"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "a phase that had passed was failed again");

    /* It returns late; the width is asked for again, and that overruns too. */
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the owed width was not asked for");
    (void)qf_support_tick(AO_Storage, steps);
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the width was forgotten after an overrun "
                                   "of its own restore");

    /* The controller is back, and the remount that pays the width lands. */
    fake_sdmmc_set_deny(false);
    fake_sdmmc_set_max_width(4U);
    TEST_ASSERT_TRUE(run_sd_job());
    (void)kdrv_sd_get(KDRV_SD_BUS_WIDTH, &width);
    TEST_ASSERT_EQUAL_INT32((int32_t)KDRV_SD_WIDTH_USE, width);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
}

/* A page walks the card, so it waits behind a call to the card like every
 * other card request - the first one comes right behind the remount
 * storage_list_request() asks for. Served at once, it would walk the card
 * while the worker unmounts it. */
TEST_CASE("a page of the image listing waits behind a card call",
          "[storage_ao][worker][pages]")
{
    storage_fresh();
    make_sd_file("a.bin");
    ask_mount_job();

    storage_list_page(0U, ao_spy());
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "the page was served while the card was busy");

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();

    StorageEntryEvt const * const en = (StorageEntryEvt const *)ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(en, "the held page never came");
    TEST_ASSERT_EQUAL_INT(STORAGE_ENTRY_SIG, (int)en->super.sig);
    TEST_ASSERT_EQUAL_STRING("a.bin", en->name);
    ListEndEvt const * const end = (ListEndEvt const *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(end);
    TEST_ASSERT_EQUAL_INT(STORAGE_LIST_END_SIG, (int)end->super.sig);
    TEST_ASSERT_FALSE(end->more);
    ao_spy_drain();
}

/* The rescan's unmount is refused while a transfer holds the card, which is
 * what keeps the card mounted under it - and the listing behind it walks the
 * card as it is mounted. Expected in that window, so it is no warning. */
TEST_CASE("a rescan during a transfer lists the mounted card, and the refused "
          "unmount is no warning", "[storage_ao][worker][pages]")
{
    unsigned entries = 0U;
    unsigned ends    = 0U;
    bool     said    = false;

    storage_fresh();
    make_sd_file("a.bin");
    make_sd_file("held.bin");
    ask_mount_job();
    (void)run_sd_job();
    ao_spy_drain();
    ask_open("/sdcard/held.bin");        /* a transfer on the card */
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    storage_list_request(ao_spy());
    settle_card();
    ao_spy_drain();
    fake_klog_reset();
    storage_list_request(ao_spy());      /* a rescan: it unmounts first */
    settle_card();

    TEST_ASSERT_TRUE_MESSAGE(kdrv_storage_mounted(KDRV_MEDIUM_SD),
        "the refused unmount left the card unmounted");
    for ( const QEvt *e = ao_spy_take(); NULL != e; e = ao_spy_take() )
    {
        if ( STORAGE_ENTRY_SIG == (int)e->sig )
        {
            ++entries;
        }
        if ( STORAGE_LIST_END_SIG == (int)e->sig )
        {
            ++ends;
        }
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, entries, "the listing did not find the "
                                                "card's two images");
    TEST_ASSERT_EQUAL_UINT(1U, ends);
    for ( unsigned i = 0U; fake_klog_count() > i; ++i )
    {
        const char * const line = fake_klog_line(i);

        if ( (NULL != line) && (strstr(line, "unmount is refused") != NULL) )
        {
            said = true;
            TEST_ASSERT_NULL_MESSAGE(strstr(line, "!W"),
                "the refused unmount was a warning");
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(said, "the refused unmount was not logged at all");
}

TEST_CASE("a page over the hold queue's room is answered with its end",
          "[storage_ao][worker][pages]")
{
    storage_fresh();
    make_sd_file("a.bin");   /* served now instead, the page would carry it */
    ask_mount_job();

    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    storage_list_page(0U, ao_spy());
    (void)qf_support_pump(AO_Storage, 16U);

    ListEndEvt const * const end = (ListEndEvt const *)ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(end, "the page over the room went unanswered");
    TEST_ASSERT_EQUAL_INT_MESSAGE(STORAGE_LIST_END_SIG, (int)end->super.sig,
                                  "the page walked the busy card instead");
    TEST_ASSERT_FALSE(end->more);

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    ao_spy_drain();
}

/* A page that names nobody has nobody to answer: refused, it must not
 * publish its end to every subscriber either. */
TEST_CASE("a refused page that names nobody sends no end at all",
          "[storage_ao][worker][pages]")
{
    storage_fresh();
    ask_mount_job();

    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    ao_spy_subscribe(STORAGE_LIST_END_SIG);
    storage_list_page(0U, NULL);
    (void)qf_support_pump(AO_Storage, 16U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "an end went out with nobody to send it to");
    QActive_unsubscribe(ao_spy(), STORAGE_LIST_END_SIG);

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    ao_spy_drain();
}

/* ---- kode_sys's requests: answered to the asking AO ---------------------------
 * The file requests post and return; AO_Storage posts one answer to the AO that
 * asked, the spy here, its status inside. A read's buffer is lent and written
 * before the answer, a write's data read before it; a refusal touches neither.
 */

/** @brief A static event AO_Storage ignores, to fill a queue with. */
static const QEvt s_sys_filler = QEVT_INITIALIZER(IMU_TEST_REQ_SIG);

/** @brief What a lent buffer holds before the owner touches it. */
#define SYS_LENT_FILL  0x5AU

/** @brief Most blocks a case takes out of a pool to leave it dry. */
#define SYS_DRY_MAX  256U

/** @brief The bytes of the lent buffers below. */
#define SYS_BUF  16U

/** @brief Files on a page and one more: what a second page has to bring. */
#define SYS_PAGE_PLUS  (KODE_STORAGE_LIST_MAX + 3U)

/** @brief A fresh AO_Storage with both askers' mailboxes empty. */
static void sys_fresh(void)
{
    storage_fresh();
    ao_spy_drain();
    ao_spy_other_drain();
}

/** @brief The next answer the spy holds, which must be @p sig. */
static const FileRspEvt *sys_take(enum_t sig)
{
    const QEvt *e = ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "every accepted request is answered");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)sig, (uint32_t)e->sig, "the wrong answer");
    return (const FileRspEvt *)(const void *)e;
}

TEST_CASE("kode_sys_file_status answers the asking AO once, and its door opens again",
          "[storage_ao][ask]")
{
    const FileRspEvt *a;

    sys_fresh();
    make_file("here.bin", 7U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/here.bin"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_DENIED, kode_sys_file_status(ao_spy(), "/storage/here.bin"),
                                  "a second request of the kind waits for the first's answer");
    settle_card();
    a = sys_take(FILE_STATUS_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_TRUE(a->stat.exists);
    TEST_ASSERT_FALSE(a->stat.is_dir);
    TEST_ASSERT_EQUAL_UINT32(7U, a->stat.size);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "posted once, not published as well");

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/gone.bin"),
                                  "the answer opens the door again");
    settle_card();
    a = sys_take(FILE_STATUS_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT_MESSAGE((uint32_t)KODE_OK, a->rc, "nothing there is an answer");
    TEST_ASSERT_FALSE(a->stat.exists);
    ao_spy_drain();
}

TEST_CASE("two AOs asking a file's status are both accepted and both answered",
          "[storage_ao][ask]")
{
    const QEvt *o;

    sys_fresh();
    make_file("both.bin", 3U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/both.bin"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_status(ao_spy_other(), "/storage/both.bin"),
                                  "the door is the asker's, not the kind's");
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_STATUS_RSP_SIG)->rc);
    o = ao_spy_other_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(o, "the second asker is answered too");
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FILE_STATUS_RSP_SIG, (uint32_t)o->sig);
    TEST_ASSERT_EQUAL_UINT32(3U, ((const FileRspEvt *)(const void *)o)->stat.size);
    QF_gc(o);
    TEST_ASSERT_NULL(ao_spy_other_take());
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    ao_spy_drain();
}

/** @brief The internal volume's size as the host fake reports it, in kilobytes. */
#define SPACE_FS_TOTAL_KB  (12U * 1024U)

/** @brief What is free of it, in kilobytes. */
#define SPACE_FS_FREE_KB   (8U * 1024U)

TEST_CASE("kode_sys_file_space answers the asking AO once, publishes nothing, and its door opens again",
          "[storage_ao][ask]")
{
    const FileRspEvt *a;

    sys_fresh();
    /* Subscribed, so a published info would arrive as well as the answer. */
    ao_spy_subscribe(STORAGE_INFO_SIG);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy(), "/storage"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_DENIED, kode_sys_file_space(ao_spy(), "/storage"),
                                  "a second request of the kind waits for the first's answer");
    settle_card();
    a = sys_take(FILE_SPACE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT32(SPACE_FS_TOTAL_KB, a->space.total_kb);
    TEST_ASSERT_EQUAL_UINT32(SPACE_FS_FREE_KB, a->space.free_kb);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "posted once, not published as well");

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_space(ao_spy(), "/storage"),
                                  "the answer opens the door again");
    settle_card();
    a = sys_take(FILE_SPACE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    QActive_unsubscribe(ao_spy(), STORAGE_INFO_SIG);
    ao_spy_drain();
}

TEST_CASE("two AOs asking a volume's space are both accepted and both answered",
          "[storage_ao][ask]")
{
    const QEvt *o;

    sys_fresh();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy(), "/storage"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_space(ao_spy_other(), "/storage"),
                                  "the door is the asker's, not the kind's");
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_SPACE_RSP_SIG)->rc);
    o = ao_spy_other_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(o, "the second asker is answered too");
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FILE_SPACE_RSP_SIG, (uint32_t)o->sig);
    TEST_ASSERT_EQUAL_UINT32(SPACE_FS_TOTAL_KB, ((const FileRspEvt *)(const void *)o)->space.total_kb);
    QF_gc(o);
    TEST_ASSERT_NULL(ao_spy_other_take());
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    ao_spy_drain();
}

TEST_CASE("the card's space is asked as the volume's root and is no more than the card",
          "[storage_ao][ask]")
{
    const FileRspEvt *a;

    sys_fresh();
    fake_media_set_sd_present(true);
    (void)kdrv_storage_mount(KDRV_MEDIUM_SD);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy(), "/sdcard"));
    settle_card();
    a = sys_take(FILE_SPACE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_TRUE(0U < a->space.total_kb);
    TEST_ASSERT_TRUE(a->space.free_kb <= a->space.total_kb);
    ao_spy_drain();
}

TEST_CASE("a volume that will not mount answers KODE_ERROR with nothing counted",
          "[storage_ao][ask][worker]")
{
    const FileRspEvt *a;

    sys_fresh();
    fake_media_set_sd_present(false);
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_UNMOUNT);
    settle_card();
    ao_spy_drain();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy(), "/sdcard"));
    settle_card();
    a = sys_take(FILE_SPACE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_ERROR, a->rc);
    TEST_ASSERT_EQUAL_UINT32(0U, a->space.total_kb);
    TEST_ASSERT_EQUAL_UINT32(0U, a->space.free_kb);
    ao_spy_drain();
    fake_media_set_sd_present(true);
}

TEST_CASE("a name that is not a volume's own root is answered KODE_DENIED with nothing counted",
          "[storage_ao][ask]")
{
    static const char *const bad[] = { "/", "/elsewhere", "/storagex", "/storage/", "/storage/sub",
                                       "/sdcard/x", "/storage/.." };
    const FileRspEvt        *a;

    sys_fresh();
    for ( size_t i = 0U; (sizeof(bad) / sizeof(bad[0])) > i; i++ )
    {
        TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_space(ao_spy(), bad[i]), bad[i]);
        settle_card();
        a = sys_take(FILE_SPACE_RSP_SIG);
        TEST_ASSERT_EQUAL_UINT_MESSAGE((uint32_t)KODE_DENIED, a->rc, bad[i]);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, a->space.total_kb, bad[i]);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, a->space.free_kb, bad[i]);
        ao_spy_drain();
    }
}

TEST_CASE("a space ask of the card waits for a call to the card, and the internal volume's does not",
          "[storage_ao][ask][worker]")
{
    sys_fresh();
    fake_media_set_sd_present(true);
    ask_mount_job();
    ao_spy_drain();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy(), "/sdcard"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy_other(), "/storage"));
    (void)qf_support_pump(AO_Storage, 8U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "the card's was served while a call to it was out");
    {
        const QEvt *o = ao_spy_other_take();

        TEST_ASSERT_NOT_NULL_MESSAGE(o, "the internal volume's waited for the card");
        TEST_ASSERT_EQUAL_UINT32((uint32_t)FILE_SPACE_RSP_SIG, (uint32_t)o->sig);
        QF_gc(o);
    }

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_SPACE_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "the held ask was answered or published twice");
    TEST_ASSERT_NULL_MESSAGE(ao_spy_other_take(), "the other asker was answered again");
    ao_spy_drain();
}

TEST_CASE("a space ask refused for want of hold room is answered KODE_DENIED once, with no sizes",
          "[storage_ao][ask][worker]")
{
    const QEvt *o;

    sys_fresh();
    fake_media_set_sd_present(true);
    ask_mount_job();
    for ( uint32_t i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    (void)qf_support_pump(AO_Storage, 16U);
    ao_spy_drain();
    ao_spy_other_drain();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy_other(), "/sdcard"));
    (void)qf_support_pump(AO_Storage, 4U);
    o = ao_spy_other_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(o, "a refused space ask would wait for the console's watchdog");
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FILE_SPACE_RSP_SIG, (uint32_t)o->sig);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, ((const FileRspEvt *)(const void *)o)->rc);
    TEST_ASSERT_EQUAL_UINT32(0U, ((const FileRspEvt *)(const void *)o)->space.total_kb);
    TEST_ASSERT_EQUAL_UINT32(0U, ((const FileRspEvt *)(const void *)o)->space.free_kb);
    QF_gc(o);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_other_take(), "answered twice");

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    ao_spy_drain();
    ao_spy_other_drain();
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_space(ao_spy_other(), "/sdcard"),
                                  "the refusal left the door shut");
    settle_card();
    o = ao_spy_other_take();
    TEST_ASSERT_NOT_NULL(o);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, ((const FileRspEvt *)(const void *)o)->rc);
    QF_gc(o);
    ao_spy_drain();
}

TEST_CASE("a status asked after a space is answered with its own stat, from the same blocks",
          "[storage_ao][ask]")
{
    const FileRspEvt *a;

    sys_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_space(ao_spy(), "/storage"));
    settle_card();
    (void)sys_take(FILE_SPACE_RSP_SIG);
    ao_spy_drain();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/none.bin"));
    settle_card();
    a = sys_take(FILE_STATUS_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_FALSE(a->stat.exists);
    TEST_ASSERT_FALSE(a->stat.is_dir);
    TEST_ASSERT_EQUAL_UINT32(0U, a->stat.size);
    ao_spy_drain();
}

TEST_CASE("a volume's info is still published for the console, with the same sizes",
          "[storage_ao][ask]")
{
    const QEvt           *e;
    StorageInfoEvt const *i;

    sys_fresh();
    ao_spy_subscribe(STORAGE_INFO_SIG);

    storage_request(KDRV_MEDIUM_FS, STORAGE_OP_INFO);
    settle_card();
    e = ao_spy_take();
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT(STORAGE_INFO_SIG, (int)e->sig);
    i = (StorageInfoEvt const *)(const void *)e;
    TEST_ASSERT_TRUE(i->mounted);
    TEST_ASSERT_TRUE(i->usage_known);
    TEST_ASSERT_EQUAL_UINT32(SPACE_FS_TOTAL_KB, i->total_kb);
    TEST_ASSERT_EQUAL_UINT32(SPACE_FS_FREE_KB, i->free_kb);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    QActive_unsubscribe(ao_spy(), STORAGE_INFO_SIG);
    ao_spy_drain();
}

TEST_CASE("a space request that names no asker and no waiter is refused, not dropped",
          "[storage_ao][ask]")
{
    const QEvt *e;

    sys_fresh();
    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_SPACE, "/storage");
    settle_card();
    e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "every request is answered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, ((const StoragePathRspEvt *)(const void *)e)->rc);
    ao_spy_drain();
}

TEST_CASE("a listing arrives as entries then its end, posted to the asker and published nowhere",
          "[storage_ao][ask]")
{
    const FileRspEvt *end;
    unsigned          entries = 0U;
    const QEvt       *e;

    sys_fresh();
    fake_media_put_fs_dir("box");
    fake_media_put_fs_path("box/a.txt", "a", 1U);
    fake_media_put_fs_path("box/b.txt", "bb", 2U);
    fake_media_put_fs_dir("box/sub");
    /* Subscribed, so a published entry would arrive twice. */
    ao_spy_subscribe(STORAGE_ENTRY_SIG);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_list(ao_spy(), "/storage/box", 0U));
    settle_card();
    while ( ((e = ao_spy_take()) != NULL) && ((QSignal)STORAGE_ENTRY_SIG == e->sig) )
    {
        TEST_ASSERT_EQUAL_UINT16((uint16_t)entries, ((const StorageEntryEvt *)(const void *)e)->pos);
        entries++;
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the listing has no end");
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FILE_LIST_END_SIG, (uint32_t)e->sig);
    end = (const FileRspEvt *)(const void *)e;
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, end->rc);
    TEST_ASSERT_EQUAL_UINT(3U, entries);
    TEST_ASSERT_EQUAL_UINT16(3U, end->count);
    TEST_ASSERT_FALSE(end->more);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "an entry was published as well");
    ao_spy_drain();
}

TEST_CASE("a listing longer than a page says more, and the next page brings the rest",
          "[storage_ao][ask]")
{
    char              name[32];
    const FileRspEvt *end;
    unsigned          entries = 0U;
    const QEvt       *e;

    sys_fresh();
    fake_media_put_fs_dir("many");
    for ( unsigned i = 0U; SYS_PAGE_PLUS > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "many/f%02u.txt", i);
        fake_media_put_fs_path(name, "x", 1U);
    }

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_list(ao_spy(), "/storage/many", 0U));
    settle_card();
    while ( ((e = ao_spy_take()) != NULL) && ((QSignal)STORAGE_ENTRY_SIG == e->sig) )
    {
        entries++;
    }
    TEST_ASSERT_NOT_NULL(e);
    end = (const FileRspEvt *)(const void *)e;
    TEST_ASSERT_EQUAL_UINT(KODE_STORAGE_LIST_MAX, entries);
    TEST_ASSERT_EQUAL_UINT16(KODE_STORAGE_LIST_MAX, end->count);
    TEST_ASSERT_TRUE(end->more);
    ao_spy_drain();

    entries = 0U;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_list(ao_spy(), "/storage/many",
                                                      (uint16_t)KODE_STORAGE_LIST_MAX));
    settle_card();
    while ( ((e = ao_spy_take()) != NULL) && ((QSignal)STORAGE_ENTRY_SIG == e->sig) )
    {
        TEST_ASSERT_EQUAL_UINT16((uint16_t)(KODE_STORAGE_LIST_MAX + entries),
                                 ((const StorageEntryEvt *)(const void *)e)->pos);
        entries++;
    }
    TEST_ASSERT_NOT_NULL(e);
    end = (const FileRspEvt *)(const void *)e;
    TEST_ASSERT_EQUAL_UINT(SYS_PAGE_PLUS - KODE_STORAGE_LIST_MAX, entries);
    TEST_ASSERT_FALSE(end->more);
    ao_spy_drain();
}

/** @brief Events put in the spy's queue ahead of a listing, to make it a small one. */
#define SYS_QUEUE_TAKEN  20U

/** @brief Entries that fit the spy's queue past SYS_QUEUE_TAKEN, the free slots kept. */
#define SYS_SMALL_PAGE   (AO_SPY_QUEUE_LEN - SYS_QUEUE_TAKEN - KODE_SYS_LIST_FREE_SLOTS)

TEST_CASE("a listing keeps the documented free slots in a small queue and ends its page early",
          "[storage_ao][ask]")
{
    char              name[32];
    uint32_t          entries = 0U;
    uint32_t          fillers = 0U;
    const QEvt       *e;
    const FileRspEvt *end = NULL;
    const FileRspEvt *st  = NULL;

    sys_fresh();
    fake_media_put_fs_dir("deep");
    for ( uint32_t i = 0U; SYS_PAGE_PLUS > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "deep/f%02u.txt", (unsigned)i);
        fake_media_put_fs_path(name, "x", 1U);
    }
    for ( uint32_t i = 0U; SYS_QUEUE_TAKEN > i; ++i )
    {
        QACTIVE_POST(ao_spy(), &s_sys_filler, NULL);
    }

    /* A second answer in flight beside the listing: it needs one of the free slots. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_list(ao_spy(), "/storage/deep", 0U));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/deep"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(KODE_SYS_LIST_FREE_SLOTS - 2U,
                                     (uint32_t)uxQueueSpacesAvailable(ao_spy()->eQueue),
                                     "the listing took a slot it promised to leave free");

    while ( (e = ao_spy_take()) != NULL )
    {
        if ( (QSignal)STORAGE_ENTRY_SIG == e->sig )
        {
            entries++;
        }
        else if ( (QSignal)FILE_LIST_END_SIG == e->sig )
        {
            end = (const FileRspEvt *)(const void *)e;
        }
        else if ( (QSignal)FILE_STATUS_RSP_SIG == e->sig )
        {
            st = (const FileRspEvt *)(const void *)e;
        }
        else
        {
            fillers++;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(SYS_QUEUE_TAKEN, fillers);
    TEST_ASSERT_NOT_NULL_MESSAGE(end, "the end was lost");
    TEST_ASSERT_NOT_NULL_MESSAGE(st, "the second answer was lost");
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, end->rc);
    TEST_ASSERT_TRUE_MESSAGE(end->more, "a page cut short says more");
    TEST_ASSERT_EQUAL_UINT32(SYS_SMALL_PAGE, entries);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)entries, end->count);
    TEST_ASSERT_TRUE(st->stat.is_dir);
    ao_spy_drain();

    /* The next page continues where this one stopped. */
    entries = 0U;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_list(ao_spy(), "/storage/deep", (uint16_t)SYS_SMALL_PAGE));
    settle_card();
    while ( ((e = ao_spy_take()) != NULL) && ((QSignal)STORAGE_ENTRY_SIG == e->sig) )
    {
        TEST_ASSERT_EQUAL_UINT16((uint16_t)(SYS_SMALL_PAGE + entries),
                                 ((const StorageEntryEvt *)(const void *)e)->pos);
        entries++;
    }
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_UINT32(SYS_PAGE_PLUS - SYS_SMALL_PAGE, entries);
    TEST_ASSERT_FALSE(((const FileRspEvt *)(const void *)e)->more);
    ao_spy_drain();
}

TEST_CASE("a listing into a queue no deeper than the free slots brings nothing and says so",
          "[storage_ao][ask]")
{
    char              name[32];
    const QEvt       *e;
    const FileRspEvt *end;

    sys_fresh();
    fake_media_put_fs_dir("deep");
    for ( uint32_t i = 0U; SYS_PAGE_PLUS > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "deep/f%02u.txt", (unsigned)i);
        fake_media_put_fs_path(name, "x", 1U);
    }

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_list(ao_spy_other(), "/storage/deep", 0U));
    settle_card();
    e = ao_spy_other_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the end was lost to a small queue");
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FILE_LIST_END_SIG, (uint32_t)e->sig);
    end = (const FileRspEvt *)(const void *)e;
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_NO_RESOURCES, end->rc);
    TEST_ASSERT_EQUAL_UINT16(0U, end->count);
    TEST_ASSERT_TRUE(end->more);
    QF_gc(e);
    TEST_ASSERT_NULL(ao_spy_other_take());
}

TEST_CASE("a listing of what is not a directory is refused, with no entries",
          "[storage_ao][ask]")
{
    sys_fresh();
    make_file("flat.bin", 2U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_list(ao_spy(), "/storage/flat.bin", 0U));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, sys_take(FILE_LIST_END_SIG)->rc);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    ao_spy_drain();
}

TEST_CASE("a folder is made, renamed and deleted, each answered to the asker",
          "[storage_ao][ask]")
{
    sys_fresh();
    make_file("doomed.bin", 4U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_create_folder(ao_spy(), "/storage/made"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_FOLDER_RSP_SIG)->rc);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(), "made"));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_rename(ao_spy(), "/storage/made", "/storage/kept"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_RENAME_RSP_SIG)->rc);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(), "kept"));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_delete(ao_spy(), "/storage/kept"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT_MESSAGE((uint32_t)KODE_OK, sys_take(FILE_DELETE_RSP_SIG)->rc,
                                   "an empty directory goes");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "kept"));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_delete(ao_spy(), "/storage/doomed.bin"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT_MESSAGE((uint32_t)KODE_OK, sys_take(FILE_DELETE_RSP_SIG)->rc,
                                   "a file goes");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "doomed.bin"));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_delete(ao_spy(), "/storage/never.bin"));
    settle_card();
    TEST_ASSERT_NOT_EQUAL_UINT_MESSAGE((uint32_t)KODE_OK, sys_take(FILE_DELETE_RSP_SIG)->rc,
                                       "nothing there is a failure, answered");
    ao_spy_drain();
}

TEST_CASE("a read fills the lent window before its answer, and a refused one never touches it",
          "[storage_ao][ask]")
{
    uint8_t           buf[SYS_BUF];
    uint8_t           sentinel[SYS_BUF];
    const FileRspEvt *a;

    sys_fresh();
    fake_media_put_fs_file("digits.txt", "0123456789");
    (void)memset(buf, SYS_LENT_FILL, sizeof(buf));
    (void)memcpy(sentinel, buf, sizeof(buf));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_read(ao_spy(), "/storage/digits.txt", 4U, buf, 3U));
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(sentinel, buf, sizeof(buf), "written before AO_Storage ran");
    settle_card();
    a = sys_take(FILE_READ_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT32(3U, a->got);
    TEST_ASSERT_EQUAL_MEMORY("456", buf, 3U);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(&sentinel[3], &buf[3], sizeof(buf) - 3U,
                                     "written past the window it lent");
    ao_spy_drain();

    /* A file that is not there: answered, the buffer as it was. */
    (void)memcpy(buf, sentinel, sizeof(buf));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_read(ao_spy(), "/storage/none.txt", 0U, buf, SYS_BUF));
    settle_card();
    a = sys_take(FILE_READ_RSP_SIG);
    TEST_ASSERT_NOT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT32(0U, a->got);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(sentinel, buf, sizeof(buf), "a refused read wrote the buffer");
    ao_spy_drain();

    /* Busy with a transfer: refused, the buffer as it was. */
    make_file("held.bin", 16U);
    ask_open("held.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    ao_spy_drain();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_read(ao_spy(), "/storage/digits.txt", 0U, buf, SYS_BUF));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, sys_take(FILE_READ_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(sentinel, buf, sizeof(buf), "a refused read wrote the buffer");
    storage_close_request();
    (void)qf_support_pump(AO_Storage, 8U);
    ao_spy_drain();
}

TEST_CASE("an empty file reads as zero bytes, not as a refusal", "[storage_ao][ask]")
{
    uint8_t           buf[SYS_BUF];
    uint8_t           sentinel[SYS_BUF];
    const FileRspEvt *a;
    StorageWaiter     w;
    char              text[CAT_CAP];

    sys_fresh();
    fake_media_put_fs_file("empty.bin", "");
    (void)memset(buf, SYS_LENT_FILL, sizeof(buf));
    (void)memcpy(sentinel, buf, sizeof(buf));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_read(ao_spy(), "/storage/empty.bin", 0U, buf, SYS_BUF));
    settle_card();
    a = sys_take(FILE_READ_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT32(0U, a->got);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(sentinel, buf, sizeof(buf), "an empty read wrote the buffer");
    ao_spy_drain();

    /* A blocked task's cat of it: the same answer, and not cut. */
    (void)memset(&w, 0, sizeof(w));
    (void)memset(text, 0, sizeof(text));
    w.done = khal_sem_create();
    w.text = text;
    w.cap  = CAT_CAP;
    w.rc   = 0xFFU;
    storage_cat_request_wait(&w, 1U, "/storage/empty.bin", 0U, CAT_CAP);
    settle_card();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, w.ack, "AO_Storage never answered");
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_UINT32(0U, w.got);
    TEST_ASSERT_FALSE(w.cut);
    ao_spy_drain();
}

TEST_CASE("a write puts the lent bytes in the file, appends, and leaves them as they were",
          "[storage_ao][ask]")
{
    static const char data[] = "hello";
    static const char more[] = "!!";
    uint8_t           back[SYS_BUF];
    const FileRspEvt *a;

    sys_fresh();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_write(ao_spy(), "/storage/out.txt", data, 5U, false));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_WRITE_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_STRING("hello", data);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_write(ao_spy(), "/storage/out.txt", more, 2U, true));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_WRITE_RSP_SIG)->rc);
    ao_spy_drain();

    (void)memset(back, 0, sizeof(back));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_read(ao_spy(), "/storage/out.txt", 0U, back, SYS_BUF));
    settle_card();
    a = sys_take(FILE_READ_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT32(7U, a->got);
    TEST_ASSERT_EQUAL_MEMORY("hello!!", back, 7U);
    ao_spy_drain();
}

TEST_CASE("with no card, a file request on the card is answered with a status",
          "[storage_ao][ask][worker]")
{
    sys_fresh();
    fake_media_set_sd_present(false);
    storage_request(KDRV_MEDIUM_SD, STORAGE_OP_UNMOUNT);
    settle_card();
    ao_spy_drain();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_create_folder(ao_spy(), "/sdcard/nope"));
    settle_card();
    TEST_ASSERT_NOT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_FOLDER_RSP_SIG)->rc);
    ao_spy_drain();
    fake_media_set_sd_present(true);
}

TEST_CASE("a plain task's or a badly asked file request is refused at once and posts nothing",
          "[storage_ao][ask]")
{
    char    longpath[KODE_SYS_FILE_PATH_MAX + 8U];
    uint8_t buf[SYS_BUF];

    sys_fresh();
    (void)memset(longpath, 'a', sizeof(longpath));
    longpath[0] = '/';
    longpath[sizeof(longpath) - 1U] = '\0';

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_status(NULL, "/storage/x"));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_status(ao_spy(), NULL));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_status(ao_spy(), longpath));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_space(NULL, "/storage"));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_space(ao_spy(), NULL));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_space(ao_spy(), longpath));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_list(NULL, "/storage", 0U));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_create_folder(ao_spy(), ""));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_delete(NULL, "/storage/x"));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_rename(ao_spy(), "/storage/x", NULL));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_read(ao_spy(), "/storage/x", 0U, NULL, SYS_BUF));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_read(ao_spy(), "/storage/x", 0U, buf, 0U));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_read(ao_spy(), "/storage/x", 0U, buf,
                                                         KODE_SYS_FILE_READ_MAX + 1U));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_write(ao_spy(), "/storage/x", NULL, 1U, false));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_file_write(ao_spy(), "/storage/x", buf,
                                                          KODE_SYS_FILE_READ_MAX + 1U, false));
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Storage->eQueue));

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/x"),
                                  "a refusal takes no door");
    settle_card();
    (void)sys_take(FILE_STATUS_RSP_SIG);
    ao_spy_drain();
}

TEST_CASE("a full AO_Storage queue refuses kode_sys's file requests with no resources",
          "[storage_ao][ask]")
{
    uint8_t buf[SYS_BUF];

    sys_fresh();
    TEST_ASSERT_TRUE_MESSAGE(qf_support_queue_stuff(AO_Storage, &s_sys_filler), "the queue never filled");
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_status(ao_spy(), "/storage/x"));
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_list(ao_spy(), "/storage", 0U));
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_space(ao_spy(), "/storage"));
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_rename(ao_spy(), "/storage/x", "/storage/y"));
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_read(ao_spy(), "/storage/x", 0U, buf, SYS_BUF));
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_write(ao_spy(), "/storage/x", buf, 1U, false));
    (void)qf_support_settle(AO_Storage);

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/x"),
                                  "nothing was posted, so the door is open");
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_space(ao_spy(), "/storage"),
                                  "the refused space ask left its door shut");
    settle_card();
    (void)sys_take(FILE_STATUS_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_SPACE_RSP_SIG)->rc);
    ao_spy_drain();
}

TEST_CASE("a dry pool refuses kode_sys's file request with no resources and posts nothing",
          "[storage_ao][ask]")
{
    static FileRspEvt *held[SYS_DRY_MAX];
    uint32_t           n = 0U;

    sys_fresh();
    while ( SYS_DRY_MAX > n )
    {
        held[n] = Q_NEW_X(FileRspEvt, 0U, FILE_STATUS_RSP_SIG);
        if ( NULL == held[n] )
        {
            break;
        }
        n++;
    }
    TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(SYS_DRY_MAX, n, "the pool never ran dry");
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_status(ao_spy(), "/storage/x"));
    TEST_ASSERT_EQUAL_INT(KODE_NO_RESOURCES, kode_sys_file_space(ao_spy(), "/storage"));
    TEST_ASSERT_EQUAL_UINT32(0U, (uint32_t)uxQueueMessagesWaiting(AO_Storage->eQueue));
    for ( uint32_t i = 0U; i < n; i++ )
    {
        QF_gc(&held[i]->super);
    }

    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_status(ao_spy(), "/storage/x"),
                                  "nothing was posted, so the door is open");
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, kode_sys_file_space(ao_spy(), "/storage"),
                                  "the refused space ask left its door shut");
    settle_card();
    (void)sys_take(FILE_STATUS_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_SPACE_RSP_SIG)->rc);
    ao_spy_drain();
}

/** @brief The body of the full-queue case, run in a child: the asker's queue is full, then AO_Storage answers into it. */
static void sys_full_asker_body(void *arg)
{
    (void)arg;
    (void)qf_support_queue_stuff(ao_spy_other(), &s_sys_filler);
    (void)kode_sys_file_status(ao_spy_other(), "/storage/x");
    settle_card();
}

TEST_CASE("a file answer into an asker's full queue is QP's assert, not a drop",
          "[storage_ao][ask]")
{
    sys_fresh();
    TEST_ASSERT_EQUAL_INT(ASK_CHILD_ABORTED, ask_support_fork_run(&sys_full_asker_body, NULL));
    ao_spy_other_drain();
}

/* ---- The board's rest ------------------------------------------------------- */

/* A file is open only while something is transferring, so with nothing in
 * flight the files are closed and the card idle already: the round is ready,
 * the first time and the second (OFF after ASLEEP). */
TEST_CASE("a round with nothing open is ready, twice", "[storage_ao][lowpower]")
{
    storage_fresh();

    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(false, NULL);
    lp_expect_no_more();

    lp_round(AO_Storage, KODE_LP_OFF);
    lp_expect_answer(false, NULL);
}

/* The board's round leaves the card where it is; an app's rest of the card
 * unmounts it and switches its supply off, on the worker, and answers when
 * both are done. */
TEST_CASE("an app's rest of the card unmounts it on the worker, then answers",
          "[storage_ao][lowpower]")
{
    storage_fresh();
    fake_sdmmc_fresh_card();
    TEST_ASSERT_NOT_NULL(kdrv_storage_mount(KDRV_MEDIUM_SD));

    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(false, NULL);
    TEST_ASSERT_TRUE_MESSAGE(kdrv_storage_mounted(KDRV_MEDIUM_SD),
                             "a round of the board unmounted the card");
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));

    lp_part_round(AO_Storage, KODE_LP_PART_CARD);
    lp_expect_silence();
    TEST_ASSERT_TRUE_MESSAGE(run_sd_job(), "the card's rest is the worker's to do");

    lp_expect_answer(false, NULL);
    lp_expect_no_more();
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
}

/** @brief Put the card away as an app's rest does, the worker doing it. */
static void card_rests(void)
{
    TEST_ASSERT_TRUE_MESSAGE(kdrv_storage_mounted(KDRV_MEDIUM_SD), "no card was mounted to rest");
    lp_part_round(AO_Storage, KODE_LP_PART_CARD);
    TEST_ASSERT_TRUE(run_sd_job());
    lp_expect_answer(false, NULL);
    TEST_ASSERT_FALSE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
    ao_spy_drain();
}

/**
 * @brief Post a whole-payload write request from the pool, and let the AO take it.
 *
 * From the pool, not the stack as ask_write()'s: a request the AO holds for
 * the card outlives the call that made it.
 */
static void post_write(const char *name, const void *data, uint32_t len)
{
    StorageWriteEvt *e = Q_NEW_X(StorageWriteEvt, 0U, STORAGE_WRITE_REQ_SIG);

    TEST_ASSERT_NOT_NULL(e);
    (void)snprintf(e->name, sizeof(e->name), "%s", name);
    e->data = data;
    e->len  = len;
    e->who  = ao_spy();
    QACTIVE_POST_LIFO(AO_Storage, &e->super);
    (void)qf_support_pump(AO_Storage, 1U);
}

/** @brief Take the next answer and insist it is a write that ended on @p medium. */
static void expect_written_on(kdrv_medium_t medium)
{
    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(w, "the write was not answered");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)w->super.sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_INT((int)medium, (int)w->medium);
}

/* Where a write goes is decided by what is mounted. A card at rest is not,
 * so it comes back first: otherwise a file the card holds would get a twin
 * inside, and the read after it would bring the card back and show the old
 * one. */
TEST_CASE("after the card's rest a bare name the card holds is written over on the card",
          "[storage_ao][lowpower][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path("log.csv", "old", 3U);
    TEST_ASSERT_NOT_NULL(kdrv_storage_probe(KDRV_MEDIUM_SD));
    card_rests();
    fake_klog_reset();

    post_write("log.csv", payload, sizeof(payload));
    settle_card();
    drain_write();

    expect_written_on(KDRV_MEDIUM_SD);
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_fs_dir(), "log.csv"),
                              "the file was split between the two volumes");
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
    TEST_ASSERT_TRUE(log_says("'log.csv' is written over on the card, where it is"));
}

TEST_CASE("after the card's rest a new bare name goes to the card", "[storage_ao][lowpower][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_media_set_sd_present(true);
    TEST_ASSERT_NOT_NULL(kdrv_storage_probe(KDRV_MEDIUM_SD));
    card_rests();

    post_write("shot.bmp", payload, sizeof(payload));
    settle_card();
    drain_write();

    expect_written_on(KDRV_MEDIUM_SD);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), "shot.bmp"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "shot.bmp"));
}

TEST_CASE("after the card's rest a new data folder goes to the card, and nothing inside",
          "[storage_ao][lowpower][appdata][first]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_set_sd_present(true);
    TEST_ASSERT_NOT_NULL(kdrv_storage_probe(KDRV_MEDIUM_SD));
    card_rests();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    settle_card();
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), CARD_DEMO_JSON));
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_fs_dir(), ".kode/appsdata/demo"),
                              "a folder the card would take went inside");
}

/* The card comes back on the worker: the request that needs it waits there,
 * and the AO's own step stays short. */
TEST_CASE("the card comes back on the worker, and the write waits for it", "[storage_ao][lowpower][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_media_set_sd_present(true);
    TEST_ASSERT_NOT_NULL(kdrv_storage_probe(KDRV_MEDIUM_SD));
    card_rests();

    post_write("shot.bmp", payload, sizeof(payload));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
                                   "the card was not asked back on the worker");
    TEST_ASSERT_FALSE_MESSAGE(kdrv_storage_mounted(KDRV_MEDIUM_SD), "the AO mounted the card in its own step");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "the write was decided before the card was back");

    settle_card();
    drain_write();
    expect_written_on(KDRV_MEDIUM_SD);
}

/**
 * @brief Whether the last STORAGE_CARD_SIG the spy holds said @p mounted and
 *        @p rested, the spy drained; false when it holds none.
 */
static bool card_last_said(bool mounted, bool rested)
{
    bool seen = false;
    bool m    = false;
    bool r    = false;

    for ( const QEvt *e = ao_spy_take(); NULL != e; e = ao_spy_take() )
    {
        if ( STORAGE_CARD_SIG == (enum_t)e->sig )
        {
            seen = true;
            m    = ((const StorageCardEvt *)e)->mounted;
            r    = ((const StorageCardEvt *)e)->rested;
        }
    }
    return seen && (mounted == m) && (rested == r);
}

/* AO_AppMgr tells a card put away from a card that is gone: the rest is
 * published as a card at rest, the wake as a card mounted, and a wake that
 * finds no card as a card that is not there. */
TEST_CASE("an app's rest of the card is published as a card at rest, and its wake as mounted",
          "[storage_ao][lowpower][card]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    card_out();
    fake_media_set_sd_present(true);
    ao_spy_subscribe(STORAGE_CARD_SIG);
    ask_mount_job();
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_TRUE_MESSAGE(card_last_said(true, false), "the card's mount was not told");

    lp_part_round(AO_Storage, KODE_LP_PART_CARD);
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_TRUE_MESSAGE(card_last_said(false, true), "the card's rest was not published as a card at rest");

    post_write("shot.bmp", payload, sizeof(payload));
    settle_card();
    drain_write();
    TEST_ASSERT_TRUE_MESSAGE(card_last_said(true, false), "the card's wake was not published as mounted");
    QActive_unsubscribe(ao_spy(), STORAGE_CARD_SIG);
}

TEST_CASE("a wake that finds no card is published as no card, not at rest",
          "[storage_ao][lowpower][card]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    card_out();
    fake_media_set_sd_present(true);
    ao_spy_subscribe(STORAGE_CARD_SIG);
    ask_mount_job();
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_TRUE_MESSAGE(card_last_said(true, false), "the card's mount was not told");
    lp_part_round(AO_Storage, KODE_LP_PART_CARD);
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_TRUE(card_last_said(false, true));

    fake_media_set_sd_present(false);           /* taken out while its supply was off */
    post_write("shot.bmp", payload, sizeof(payload));
    settle_card();
    drain_write();
    fake_media_set_sd_present(true);
    TEST_ASSERT_TRUE_MESSAGE(card_last_said(false, false),
        "a card the wake did not find was still told as at rest");
    QActive_unsubscribe(ao_spy(), STORAGE_CARD_SIG);
}

TEST_CASE("a rest with no card in the slot publishes nothing", "[storage_ao][lowpower][card]")
{
    storage_fresh();
    fake_media_set_sd_present(false);
    TEST_ASSERT_NULL(kdrv_storage_probe(KDRV_MEDIUM_SD));
    ao_spy_subscribe(STORAGE_CARD_SIG);
    ao_spy_drain();

    lp_part_round(AO_Storage, KODE_LP_PART_CARD);
    TEST_ASSERT_TRUE(run_sd_job());
    fake_media_set_sd_present(true);
    unsigned said = 0U;
    for ( const QEvt *e = ao_spy_take(); NULL != e; e = ao_spy_take() )
    {
        if ( STORAGE_CARD_SIG == (enum_t)e->sig )
        {
            said++;
        }
    }
    QActive_unsubscribe(ao_spy(), STORAGE_CARD_SIG);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, said, "a rest with no card told some news of the card");
}

/* A slot that held no card was not forgotten as tried: nothing is probed
 * again, and the write goes inside as it did before the rest. */
TEST_CASE("after a rest with no card in the slot a bare name still goes inside", "[storage_ao][lowpower][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_media_set_sd_present(false);
    TEST_ASSERT_NULL(kdrv_storage_probe(KDRV_MEDIUM_SD));
    lp_part_round(AO_Storage, KODE_LP_PART_CARD);
    TEST_ASSERT_TRUE(run_sd_job());
    lp_expect_answer(false, NULL);
    ao_spy_drain();

    post_write("shot.bmp", payload, sizeof(payload));
    settle_card();
    drain_write();

    expect_written_on(KDRV_MEDIUM_FS);
}

TEST_CASE("a write in flight refuses the card's rest, and nothing is unmounted",
          "[storage_ao][lowpower]")
{
    storage_fresh();

    ask_write("outgoing.bin", s_big, sizeof(s_big));
    lp_part_round(AO_Storage, KODE_LP_PART_CARD);
    lp_expect_answer(true, "file write");
    lp_expect_no_more();
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));

    drain_write();
    ao_spy_drain();
}

/* Nothing is restored on AWAKE: the next open mounts nothing and closes
 * nothing, it simply opens. */
TEST_CASE("after the rest AWAKE does nothing and the next open is served",
          "[storage_ao][lowpower]")
{
    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);

    storage_fresh();
    make_file("hello.bin", 64U);
    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(false, NULL);

    lp_awake(AO_Storage);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    ask_open("hello.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    QASM_DISPATCH(AO_Storage, &close_evt, 0U);
}

/* A write in flight is data on its way to a medium. */
TEST_CASE("a write in flight refuses the round and is finished", "[storage_ao][lowpower]")
{
    storage_fresh();

    ask_write("outgoing.bin", s_big, sizeof(s_big));
    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(true, "file write");
    lp_expect_no_more();

    drain_write();
    ao_spy_drain();

    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(false, NULL);
}

/* A file held open for reading is a transfer too, but not a write. */
TEST_CASE("a file open for reading refuses the round until it is closed",
          "[storage_ao][lowpower]")
{
    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);

    storage_fresh();
    make_file("hello.bin", 64U);
    ask_open("hello.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(true, "storage busy");

    QASM_DISPATCH(AO_Storage, &close_evt, 0U);
    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(false, NULL);
}

/* The card is inside a call the worker is making. */
TEST_CASE("a call out to the card refuses the round until it returns",
          "[storage_ao][worker][lowpower]")
{
    storage_fresh();
    fake_media_put_sd_path("held.bin", "x", 1U);
    ask_mount_job();

    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(true, "storage busy");

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    ao_spy_drain();

    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(false, NULL);
}

/* ---- A download into a file -------------------------------------------------
 *
 * kode_sys_http_get_file(): AO_Storage has the file, so it leads. It asks
 * AO_Net for the body from the length the file already has, appends each
 * chunk as it arrives and tells the asker how far it is. AO_Net is a mailbox
 * here: the cases read what AO_Storage asked of it and answer as it would.
 */

#define FETCH_URL    "https://example.invalid/big.bin"  /**< What the cases download.          */
#define FETCH_FILE   "dl.bin"                           /**< Where, under the internal fake.    */
#define FETCH_PATH   "/storage/" FETCH_FILE             /**< The same, as an app names it.      */
#define FETCH_HAD    400U                               /**< Bytes a cut download left behind.  */
#define FETCH_CHUNK  1000U                              /**< Bytes of a chunk AO_Net hands over. */
#define FETCH_TAIL   500U                               /**< Bytes of the last one.             */
#define FETCH_BUF    2048U                              /**< Room of the stand-in stream buffer. */

/** @brief AO_Net's stream buffer 0, which the tests' CMake hands storage_fetch.c. */
static uint8_t s_fetch_buf[FETCH_BUF];

const uint8_t *host_fetch_stream_buf(uint8_t idx);

const uint8_t *host_fetch_stream_buf(uint8_t idx)
{
    const uint8_t *buf = NULL;

    if ( 0U == idx )
    {
        buf = s_fetch_buf;
    }
    return buf;
}

/** @brief AO_Storage fresh, the internal volume empty, AO_Net's mailbox and both spies empty. */
static void fetch_fresh(void)
{
    const QEvt *e = NULL;

    storage_fresh();
    fake_media_reset();
    qf_support_give_queue(AO_Net);
    while ( xQueueReceive(AO_Net->eQueue, &e, 0U) == pdTRUE )
    {
        QF_gc(e);
    }
    ao_spy_drain();
    ao_spy_other_drain();
}

/**
 * @brief The next thing AO_Storage asked of AO_Net.
 * @return The event, to be given back with QF_gc(), or NULL for none.
 */
static const QEvt *net_asked(void)
{
    const QEvt *e = NULL;

    if ( xQueueReceive(AO_Net->eQueue, &e, 0U) != pdTRUE )
    {
        e = NULL;
    }
    return e;
}

/** @brief The next thing asked of AO_Net must be @p sig; it is taken. */
static void net_expect(enum_t sig)
{
    const QEvt * const e = net_asked();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "AO_Net was asked nothing");
    TEST_ASSERT_EQUAL_INT((int)sig, (int)e->sig);
    QF_gc(e);
}

/** @brief AO_Net was asked nothing more. */
static void net_expect_quiet(void)
{
    const QEvt * const e = net_asked();

    if ( NULL != e )
    {
        QF_gc(e);
        TEST_FAIL_MESSAGE("AO_Net was asked something nobody expected");
    }
}

/** @brief The open AO_Storage asked for must be FETCH_URL from @p offset. */
static void net_expect_open(uint32_t offset)
{
    const QEvt * const e = net_asked();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the download asked AO_Net for nothing");
    TEST_ASSERT_EQUAL_INT((int)NET_STREAM_OPEN_FROM_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_STRING(FETCH_URL, ((const NetStreamFromEvt *)(const void *)e)->url);
    TEST_ASSERT_EQUAL_UINT32(offset, ((const NetStreamFromEvt *)(const void *)e)->offset);
    TEST_ASSERT_TRUE(((const NetStreamFromEvt *)(const void *)e)->who == AO_Storage);
    QF_gc(e);
}

/** @brief AO_Net's answer to the open. */
static void net_opens(kode_status_t rc, uint16_t http, uint32_t left)
{
    NetStreamFromRspEvt r;

    (void)memset(&r, 0, sizeof(r));
    r.super  = (QEvt)QEVT_INITIALIZER(NET_STREAM_FROM_RSP_SIG);
    r.status = (uint8_t)rc;
    r.http   = http;
    r.size   = left;
    QASM_DISPATCH(AO_Storage, &r.super, 0U);
}

/** @brief AO_Net hands over @p len bytes of @p fill in buffer 0, or the end, or a failure. */
static void net_gives(kode_status_t rc, uint16_t len, char fill)
{
    StorageDataEvt d;

    (void)memset(s_fetch_buf, fill, len);
    (void)memset(&d, 0, sizeof(d));
    d.super  = (QEvt)QEVT_INITIALIZER(NET_STREAM_DATA_SIG);
    d.len    = len;
    d.idx    = 0U;
    d.status = (uint8_t)rc;
    d.eof    = (KODE_OK == rc) && (0U == len);
    QASM_DISPATCH(AO_Storage, &d.super, 0U);
}

/** @brief The next event the asker holds, which must be @p sig. */
static const HttpFileEvt *fetch_take(enum_t sig)
{
    const QEvt * const e = ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the asker was told nothing");
    TEST_ASSERT_EQUAL_INT((int)sig, (int)e->sig);
    return (const HttpFileEvt *)(const void *)e;
}

/** @brief Ask for the download and let AO_Storage read the request. */
static void fetch_asked(void)
{
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_get_file(ao_spy(), FETCH_URL, FETCH_PATH));
    (void)qf_support_settle(AO_Storage);
}

TEST_CASE("a download into a new file asks for the whole body and appends every chunk",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;
    char               back[FETCH_BUF];

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "nothing is said before AO_Net answers");

    net_opens(KODE_OK, 200U, FETCH_CHUNK + FETCH_TAIL);
    net_expect(NET_STREAM_READ_REQ_SIG);

    net_gives(KODE_OK, FETCH_CHUNK, 'a');
    TEST_ASSERT_EQUAL_INT((long)FETCH_CHUNK, fs_size(FETCH_FILE));
    net_expect(NET_STREAM_NEXT_SIG);
    a = fetch_take(HTTP_FILE_PROGRESS_SIG);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->written);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->size);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK + FETCH_TAIL, a->total);
    ao_spy_release();

    net_gives(KODE_OK, FETCH_TAIL, 'b');
    net_expect(NET_STREAM_NEXT_SIG);
    a = fetch_take(HTTP_FILE_PROGRESS_SIG);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK + FETCH_TAIL, a->written);
    ao_spy_release();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "one progress a chunk, and no end yet");

    net_gives(KODE_OK, 0U, 0);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_FALSE(a->stopped);
    TEST_ASSERT_EQUAL_UINT16(200U, a->status);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK + FETCH_TAIL, a->written);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK + FETCH_TAIL, a->size);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK + FETCH_TAIL, a->total);
    ao_spy_drain();
    net_expect_quiet();

    TEST_ASSERT_EQUAL_INT((long)(FETCH_CHUNK + FETCH_TAIL), fs_read(FETCH_FILE, back, sizeof(back)));
    TEST_ASSERT_EACH_EQUAL_CHAR('a', back, FETCH_CHUNK);
    TEST_ASSERT_EACH_EQUAL_CHAR('b', &back[FETCH_CHUNK], FETCH_TAIL);

    /* The asker's door is open again. */
    fetch_asked();
    net_expect_open(FETCH_CHUNK + FETCH_TAIL);
    net_opens(KODE_ERROR, 416U, 0U);
    ao_spy_drain();
}

/* The offset is the file's own length, read when the download begins: what a
 * cut download left is kept and the rest goes in behind it. */
TEST_CASE("a download into a file that has part of the body asks for the rest",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;
    char               back[FETCH_BUF];

    fetch_fresh();
    make_file(FETCH_FILE, FETCH_HAD);
    fetch_asked();
    net_expect_open(FETCH_HAD);

    net_opens(KODE_OK, 206U, FETCH_CHUNK);
    net_expect(NET_STREAM_READ_REQ_SIG);
    net_gives(KODE_OK, FETCH_CHUNK, 'r');
    net_expect(NET_STREAM_NEXT_SIG);
    a = fetch_take(HTTP_FILE_PROGRESS_SIG);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->written);
    TEST_ASSERT_EQUAL_UINT32(FETCH_HAD + FETCH_CHUNK, a->size);
    TEST_ASSERT_EQUAL_UINT32(FETCH_HAD + FETCH_CHUNK, a->total);
    ao_spy_release();

    net_gives(KODE_OK, 0U, 0);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT16(206U, a->status);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->written);
    TEST_ASSERT_EQUAL_UINT32(FETCH_HAD + FETCH_CHUNK, a->size);
    ao_spy_drain();

    TEST_ASSERT_EQUAL_INT((long)(FETCH_HAD + FETCH_CHUNK), fs_read(FETCH_FILE, back, sizeof(back)));
    TEST_ASSERT_EACH_EQUAL_CHAR('x', back, FETCH_HAD);
    TEST_ASSERT_EACH_EQUAL_CHAR('r', &back[FETCH_HAD], FETCH_CHUNK);
}

/* A server that ignores ranges would send the body from its first byte, and
 * appended to what the file has it would be a file nobody asked for. */
TEST_CASE("a server that ignores the range ends the download and leaves the file as it was",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    make_file(FETCH_FILE, FETCH_HAD);
    fetch_asked();
    net_expect_open(FETCH_HAD);

    net_opens(KODE_ERROR, 200U, 0U);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, a->rc);
    TEST_ASSERT_EQUAL_UINT16(200U, a->status);
    TEST_ASSERT_EQUAL_UINT32(0U, a->written);
    TEST_ASSERT_EQUAL_UINT32(FETCH_HAD, a->size);
    ao_spy_drain();
    TEST_ASSERT_EQUAL_INT((long)FETCH_HAD, fs_size(FETCH_FILE));
    net_expect_quiet();
}

TEST_CASE("a file that is whole already is answered as done, with the server's 416",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    make_file(FETCH_FILE, FETCH_HAD);
    fetch_asked();
    net_expect_open(FETCH_HAD);

    net_opens(KODE_ERROR, 416U, FETCH_HAD);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT16(416U, a->status);
    TEST_ASSERT_EQUAL_UINT32(0U, a->written);
    TEST_ASSERT_EQUAL_UINT32(FETCH_HAD, a->size);
    TEST_ASSERT_EQUAL_UINT32(FETCH_HAD, a->total);
    ao_spy_drain();
    TEST_ASSERT_EQUAL_INT((long)FETCH_HAD, fs_size(FETCH_FILE));
}

/* A 416 also answers a file longer than the resource - one that was cut down,
 * or another file at the same path - and so does one that says no length: the
 * file is not called whole, and is left as it is. */
TEST_CASE("a file longer than the resource, or of a resource of no length, is not whole",
          "[storage_ao][fetch]")
{
    static const uint32_t told[] = { FETCH_HAD - 1U, 0U };
    const HttpFileEvt *a;

    for ( uint32_t i = 0U; (uint32_t)(sizeof(told) / sizeof(told[0])) > i; ++i )
    {
        fetch_fresh();
        make_file(FETCH_FILE, FETCH_HAD);
        fetch_asked();
        net_expect_open(FETCH_HAD);

        net_opens(KODE_ERROR, 416U, told[i]);
        a = fetch_take(HTTP_FILE_RSP_SIG);
        TEST_ASSERT_EQUAL_UINT_MESSAGE((uint32_t)KODE_DENIED, a->rc, "a file the resource does not match was whole");
        TEST_ASSERT_EQUAL_UINT16(416U, a->status);
        TEST_ASSERT_EQUAL_UINT32(0U, a->written);
        TEST_ASSERT_EQUAL_UINT32(FETCH_HAD, a->size);
        TEST_ASSERT_EQUAL_UINT32(told[i], a->total);
        ao_spy_drain();
        TEST_ASSERT_EQUAL_INT((long)FETCH_HAD, fs_size(FETCH_FILE));
        net_expect_quiet();
    }
}

/* An open AO_Net refuses with no server's word - another transfer has the
 * stream, the network is down - is the asker's refusal as it is. */
TEST_CASE("a download AO_Net cannot open answers its status and touches no file",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_DENIED, 0U, 0U);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, a->rc);
    TEST_ASSERT_EQUAL_UINT16(0U, a->status);
    ao_spy_drain();
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1L, fs_size(FETCH_FILE), "no file is made for a body that never came");
}

/* The link drops in the middle: what was appended stays, and asking again
 * takes it up from there. */
TEST_CASE("a body that stops arriving ends the download with what was written kept",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, 0U);
    net_expect(NET_STREAM_READ_REQ_SIG);
    net_gives(KODE_OK, FETCH_CHUNK, 'k');
    net_expect(NET_STREAM_NEXT_SIG);
    a = fetch_take(HTTP_FILE_PROGRESS_SIG);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, a->total, "a body of no declared length has no total");
    ao_spy_release();

    net_gives(KODE_TIMEOUT, 0U, 0);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_TIMEOUT, a->rc);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->written);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->size);
    ao_spy_drain();
    TEST_ASSERT_EQUAL_INT((long)FETCH_CHUNK, fs_size(FETCH_FILE));

    fetch_asked();
    net_expect_open(FETCH_CHUNK);
    net_opens(KODE_ERROR, 416U, 0U);
    ao_spy_drain();
}

TEST_CASE("a chunk the file does not take ends the download and closes the transfer",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kode_sys_http_get_file(ao_spy(), FETCH_URL, "/storage/no_such_folder/dl.bin"));
    (void)qf_support_settle(AO_Storage);
    net_expect(NET_STREAM_OPEN_FROM_SIG);
    net_opens(KODE_OK, 200U, FETCH_CHUNK);
    net_expect(NET_STREAM_READ_REQ_SIG);

    net_gives(KODE_OK, FETCH_CHUNK, 'z');
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_NOT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_EQUAL_UINT32(0U, a->written);
    ao_spy_drain();
    net_expect_quiet();
}

/* AO_Net has one stream, so there is one download: a second asker is told
 * no at once, and the first goes on as if nobody had asked. */
TEST_CASE("a second download while one runs is refused, and the first goes on",
          "[storage_ao][fetch]")
{
    const QEvt        *o;
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, FETCH_TAIL);
    net_expect(NET_STREAM_READ_REQ_SIG);

    TEST_ASSERT_EQUAL_INT(KODE_OK,
        kode_sys_http_get_file(ao_spy_other(), FETCH_URL, "/storage/other.bin"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_DENIED,
        kode_sys_http_get_file(ao_spy(), FETCH_URL, FETCH_PATH),
        "one download an asker at a time, refused where it is asked");
    (void)qf_support_settle(AO_Storage);
    o = ao_spy_other_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(o, "the second asker was told nothing");
    TEST_ASSERT_EQUAL_INT((int)HTTP_FILE_RSP_SIG, (int)o->sig);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, ((const HttpFileEvt *)(const void *)o)->rc);
    QF_gc(o);
    net_expect_quiet();

    net_gives(KODE_OK, FETCH_TAIL, 'f');
    net_expect(NET_STREAM_NEXT_SIG);
    net_gives(KODE_OK, 0U, 0);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    (void)fetch_take(HTTP_FILE_PROGRESS_SIG);
    ao_spy_release();
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    ao_spy_drain();
    TEST_ASSERT_EQUAL_INT((long)FETCH_TAIL, fs_size(FETCH_FILE));
}

/* Like every file request, a download is not begun over a transfer in
 * flight: the asker is told at once, and asks again. */
TEST_CASE("a download asked while a transfer is in flight is refused at once",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    hold_reader();
    ao_spy_drain();
    fetch_asked();
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, a->rc);
    TEST_ASSERT_EQUAL_UINT16(0U, a->status);
    ao_spy_drain();
    net_expect_quiet();

    release_reader();
    ao_spy_drain();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_DENIED, 0U, 0U);
    ao_spy_drain();
}

TEST_CASE("a stop ends the asker's download and keeps what was written",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, 0U);
    net_expect(NET_STREAM_READ_REQ_SIG);
    net_gives(KODE_OK, FETCH_CHUNK, 's');
    net_expect(NET_STREAM_NEXT_SIG);
    ao_spy_drain();

    /* Another AO's stop is not this download's. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_file_stop(ao_spy_other()));
    (void)qf_support_settle(AO_Storage);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    net_expect_quiet();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_file_stop(ao_spy()));
    (void)qf_support_settle(AO_Storage);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_TRUE(a->stopped);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->written);
    ao_spy_drain();
    TEST_ASSERT_EQUAL_INT((long)FETCH_CHUNK, fs_size(FETCH_FILE));

    /* A chunk AO_Net had on its way is nobody's, and a stop with nothing to
     * stop does nothing. */
    net_gives(KODE_OK, FETCH_TAIL, 't');
    TEST_ASSERT_EQUAL_INT((long)FETCH_CHUNK, fs_size(FETCH_FILE));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_file_stop(ao_spy()));
    (void)qf_support_settle(AO_Storage);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    net_expect_quiet();
}

/* AO_Net answers every open, so a stop asked meanwhile waits for that answer:
 * the answer is then this download's and not the next one's. */
TEST_CASE("a stop asked while the open is out ends the download when AO_Net answers",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_file_stop(ao_spy()));
    (void)qf_support_settle(AO_Storage);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "not before the open is answered");
    net_expect_quiet();

    net_opens(KODE_OK, 200U, FETCH_CHUNK);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    TEST_ASSERT_TRUE(a->stopped);
    TEST_ASSERT_EQUAL_UINT32(0U, a->written);
    ao_spy_drain();
    net_expect_quiet();
}

/** @brief 10 ms steps between two tries of a chunk that found the file handle taken. */
#define FETCH_RETRY_STEPS  QF_SUPPORT_STEPS(KODE_HTTP_FILE_RETRY_MS)

/* The download holds no file between chunks, so another transfer can have the
 * one handle when a chunk arrives. The chunk waits for it, in its buffer. */
TEST_CASE("a chunk that finds a transfer in flight waits its turn and is then written",
          "[storage_ao][fetch]")
{
    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, FETCH_CHUNK);
    net_expect(NET_STREAM_READ_REQ_SIG);

    hold_reader();
    ao_spy_drain();
    net_gives(KODE_OK, FETCH_CHUNK, 'w');
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1L, fs_size(FETCH_FILE), "the handle is another transfer's");
    net_expect_quiet();
    (void)qf_support_tick(AO_Storage, 2U * FETCH_RETRY_STEPS);
    TEST_ASSERT_EQUAL_INT(-1L, fs_size(FETCH_FILE));

    release_reader();
    (void)qf_support_tick(AO_Storage, FETCH_RETRY_STEPS + 1U);
    TEST_ASSERT_EQUAL_INT((long)FETCH_CHUNK, fs_size(FETCH_FILE));
    net_expect(NET_STREAM_NEXT_SIG);
    (void)fetch_take(HTTP_FILE_PROGRESS_SIG);
    ao_spy_drain();

    net_gives(KODE_OK, 0U, 0);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    ao_spy_drain();
}

TEST_CASE("a chunk that never gets its turn ends the download as busy",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, FETCH_CHUNK);
    net_expect(NET_STREAM_READ_REQ_SIG);

    hold_reader();
    ao_spy_drain();
    net_gives(KODE_OK, FETCH_CHUNK, 'w');
    wait_out_turn();
    (void)qf_support_tick(AO_Storage, FETCH_RETRY_STEPS + 1U);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, a->rc);
    TEST_ASSERT_EQUAL_UINT32(0U, a->written);
    ao_spy_drain();
    release_reader();
    ao_spy_drain();
}

/* ---- A write that gives way to a download ---------------------------------
 *
 * storage_write_yield_request(): a write that can be made again later, the
 * copy of an app kept on the card, never makes a download wait. While one runs
 * the write is refused; a download asked for while the write is in flight cuts
 * it between two chunks. Every other write is served as before.
 */

#define YIELD_FILE  "copy.bin.tmp"            /**< What the cases write beside the download, on the card. */
#define YIELD_PATH  "/sdcard/" YIELD_FILE      /**< The same, as the copy names it.                         */

/** @brief The size of @p rel under the card fake, or -1 when absent. */
static long card_size(const char *rel)
{
    char  path[512];
    FILE *f;
    long  n;

    (void)snprintf(path, sizeof(path), "%s/%s", fake_media_sd_dir(), rel);
    f = fopen(path, "rb");
    if ( NULL == f )
    {
        return -1L;
    }
    (void)fseek(f, 0L, SEEK_END);
    n = ftell(f);
    (void)fclose(f);
    return n;
}

/** @brief Dispatch a whole-payload write from the second spy, marked to yield or not. */
static void ask_write_other(const void *data, uint32_t len, bool yields)
{
    StorageWriteEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super = (QEvt)QEVT_INITIALIZER(STORAGE_WRITE_REQ_SIG);
    (void)snprintf(e.name, sizeof(e.name), "%s", YIELD_PATH);
    e.data   = data;
    e.len    = len;
    e.who    = ao_spy_other();
    e.tag    = KODE_STORAGE_TAG_NONE;
    e.yields = yields;

    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/**
 * @brief The answer the second spy holds, which must be a write's.
 * @return Its status; @p written receives the bytes it says were put down.
 */
static kode_status_t write_answer_other(uint32_t *written)
{
    const QEvt * const e = ao_spy_other_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the write went unanswered");
    TEST_ASSERT_EQUAL_INT((int)STORAGE_WRITE_RSP_SIG, (int)e->sig);
    kode_status_t const st = (kode_status_t)((const StorageWriteRspEvt *)(const void *)e)->status;
    *written = ((const StorageWriteRspEvt *)(const void *)e)->written;
    QF_gc(e);
    return st;
}

/** @brief The second spy holds nothing, or the case fails with @p msg. */
static void other_quiet(const char *msg)
{
    const QEvt * const e = ao_spy_other_take();

    if ( NULL != e )
    {
        QF_gc(e);
        TEST_FAIL_MESSAGE(msg);
    }
}

/** @brief A download just asked for: opened for a chunk and a tail, the chunk in the file. */
static void fetch_first_chunk(void)
{
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, FETCH_CHUNK + FETCH_TAIL);
    net_expect(NET_STREAM_READ_REQ_SIG);
    net_gives(KODE_OK, FETCH_CHUNK, 'a');
    net_expect(NET_STREAM_NEXT_SIG);
    ao_spy_drain();
}

/** @brief The tail of that download, which must end with the whole body in its file. */
static void fetch_ends_whole(void)
{
    const HttpFileEvt *a;

    net_gives(KODE_OK, FETCH_TAIL, 'b');
    net_expect(NET_STREAM_NEXT_SIG);
    (void)fetch_take(HTTP_FILE_PROGRESS_SIG);
    ao_spy_release();
    net_gives(KODE_OK, 0U, 0);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT_MESSAGE((uint32_t)KODE_OK, a->rc, "the download did not end whole");
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK + FETCH_TAIL, a->written);
    ao_spy_drain();
    net_expect_quiet();
    TEST_ASSERT_EQUAL_INT((long)(FETCH_CHUNK + FETCH_TAIL), fs_size(FETCH_FILE));
}

TEST_CASE("a write that yields is refused while a download runs, and taken once it ends",
          "[storage_ao][fetch][yield]")
{
    static const uint8_t payload[8] = { 0U };
    uint32_t written = 0U;

    fetch_fresh();
    fetch_asked();
    fetch_first_chunk();

    ask_write_other(payload, sizeof(payload), true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_DENIED, write_answer_other(&written),
                                  "a write that yields was begun under a download");
    TEST_ASSERT_EQUAL_UINT32(0U, written);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1L, card_size(YIELD_FILE), "the refused write opened its file");
    net_expect_quiet();

    fetch_ends_whole();

    ask_write_other(payload, sizeof(payload), true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_OK, write_answer_other(&written),
                                  "the write asked again after the download was refused");
    TEST_ASSERT_EQUAL_UINT32(sizeof(payload), written);
    TEST_ASSERT_EQUAL_INT((long)sizeof(payload), card_size(YIELD_FILE));
}

TEST_CASE("a download asked while a write that yields is in flight cuts the write and ends whole",
          "[storage_ao][fetch][yield]")
{
    uint32_t written = 0U;

    fetch_fresh();
    ask_write_other(s_big, sizeof(s_big), true);
    other_quiet("the write was over at once");

    fetch_asked();
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_DENIED, write_answer_other(&written),
                                  "the write in flight was not cut for the download");
    TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(sizeof(s_big), written, "the cut write kept writing");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1L, card_size(YIELD_FILE), "the half file of the cut write stayed");
    TEST_ASSERT_TRUE_MESSAGE(kdrv_sd_took_write(), "a cut took the card's word back");
    TEST_ASSERT_FALSE_MESSAGE(run_sd_job(), "a cut asked the card to be mounted again");

    fetch_first_chunk();
    fetch_ends_whole();
    drain_write();
    other_quiet("the cut write was answered twice");
}

/* The copy given up by its writer is no failure of the card. */
TEST_CASE("a copy abandoned on the card leaves the card's word and mounts nothing again",
          "[storage_ao][yield][card]")
{
    uint32_t written = 0U;

    fetch_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    ask_write_other(s_big, sizeof(s_big), true);
    other_quiet("the write was over at once");

    storage_write_abandon_request(ao_spy_other());
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, write_answer_other(&written));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1L, card_size(YIELD_FILE), "the half copy stayed");
    TEST_ASSERT_TRUE_MESSAGE(kdrv_sd_took_write(), "an abandon took the card's word back");
    TEST_ASSERT_FALSE_MESSAGE(run_sd_job(), "an abandon asked the card to be mounted again");
}

/* A bare name abandoned is not a write that failed: it is not begun again inside. */
TEST_CASE("a bare name abandoned on the card is not written again inside",
          "[storage_ao][yield][card]")
{
    storage_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    ask_write("outgoing.bin", s_big, sizeof(s_big));
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    storage_write_abandon_request(ao_spy());
    (void)qf_support_pump(AO_Storage, 1U);
    const QEvt * const rsp = ao_spy_take();
    TEST_ASSERT_NOT_NULL(rsp);
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)rsp)->status);
    drain_write();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "the abandoned write went on");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), "outgoing.bin"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, (int)fs_size("outgoing.bin"),
                                  "the abandoned write was begun again inside");
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
}

/* What waited for the handle the copy held is served once the cut frees it,
 * not at its bound. */
TEST_CASE("a request that waits for a copy is served as soon as a download cuts it",
          "[storage_ao][yield]")
{
    uint32_t written = 0U;

    fetch_fresh();
    make_file("target.bin", 8U);
    ask_write_other(s_big, sizeof(s_big), true);
    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_UNLINK, "/storage/target.bin");
    (void)qf_support_pump(AO_Storage, 1U);
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the rm did not wait for the copy");

    fetch_asked();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, write_answer_other(&written));
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the rm still waits for a handle the cut freed");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StoragePathRspEvt *)e)->rc);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "target.bin"));

    fetch_first_chunk();
    fetch_ends_whole();
}

/** @brief The card's word taken back by a download, as the download module does. */
void storage_bare_failed(void);

/* ---- A replacement on the card says the card's warning as kodeOS's own --------
 * AO_AppMgr alone asks for a replacement: it puts the copy of an app on its
 * name. Like a data folder, a copy is said only while the card has not proved
 * it takes a write, not once per app on every card. */

/** @brief Put an old copy and its finished replacement on the card, with the log empty. */
static void card_copy_ready(void)
{
    static const char OLD[] = "old";
    static const char NEW[] = "the new copy";

    fake_media_put_sd_path("app.bin", OLD, sizeof(OLD));
    fake_media_put_sd_path("app.bin.tmp", NEW, sizeof(NEW));
    fake_klog_reset();
}

TEST_CASE("a replacement on a card that took a write says no card warning",
          "[storage_ao][replace][card]")
{
    storage_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    card_copy_ready();

    TEST_ASSERT_EQUAL_INT(KODE_OK, replace_answer("/sdcard/app.bin.tmp", "/sdcard/app.bin"));
    TEST_ASSERT_FALSE_MESSAGE(log_says("on the card:"),
        "an app's copy on a card that took a write was warned about");
}

TEST_CASE("a replacement on a card that took no write warns before it is made",
          "[storage_ao][replace][card]")
{
    storage_fresh();
    storage_bare_failed();
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
    card_copy_ready();

    TEST_ASSERT_EQUAL_INT(KODE_OK, replace_answer("/sdcard/app.bin.tmp", "/sdcard/app.bin"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, log_count("replace on the card: /sdcard/app.bin"),
        "a copy on a card that took no write went without its warning");
    settle_card();                             /* the remount the failure owes */
}

/* ---- A change a file request asks for says the card's warning as kodeOS's own --
 * The file requests (kode_sys_file_*(), storage_*_ask()) are made by kodeOS and
 * the apps, not typed: the launcher saves its list in some twenty writes. Like a
 * replacement, they are said only while the card has not proved it takes a
 * write, and a console verb still says every change it makes there. A folder
 * that is already there is answered as taken, and is no failure to warn about. */

/** @brief What every warning before a change on the card says. */
#define CARD_WARNING  "on the card:"

/** @brief The bytes the cases below write. */
static const char s_keep[] = "kept";

TEST_CASE("changes asked on a card that took a write say no card warning",
          "[storage_ao][ask][card]")
{
    StorageWaiter w;

    sys_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    fake_klog_reset();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_create_folder(ao_spy(), "/sdcard/.kode"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_FOLDER_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_write(ao_spy(), "/sdcard/.kode/list.keep",
                                                       s_keep, 4U, false));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_WRITE_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_write(ao_spy(), "/sdcard/.kode/list.keep",
                                                       s_keep, 4U, true));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_WRITE_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_rename(ao_spy(), "/sdcard/.kode/list.keep",
                                                        "/sdcard/.kode/old.keep"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_RENAME_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_delete(ao_spy(), "/sdcard/.kode/old.keep"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_DELETE_RSP_SIG)->rc);

    /* An app's task asks through a wait instead of a queue. */
    (void)memset(&w, 0, sizeof(w));
    w.done = khal_sem_create();
    w.rc   = 0xFFU;
    storage_text_request_wait(&w, 1U, "/sdcard/.kode/task.keep", s_keep, 4U, false);
    settle_card();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, w.ack, "AO_Storage never answered the task");
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);

    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, log_count(CARD_WARNING),
        "a change asked on a card that took a write was warned about");
    ao_spy_drain();
}

TEST_CASE("a change asked on a card that took no write warns before it is made",
          "[storage_ao][ask][card]")
{
    sys_fresh();
    storage_bare_failed();
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
    fake_klog_reset();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_write(ao_spy(), "/sdcard/list.keep",
                                                       s_keep, 4U, false));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_WRITE_RSP_SIG)->rc);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, log_count("write on the card: /sdcard/list.keep"),
        "a write on a card that took no write went without its warning");
    ao_spy_drain();
}

TEST_CASE("a console change on a card that took a write still warns before it is made",
          "[storage_ao][card]")
{
    sys_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    fake_klog_reset();

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_MKDIR, "/sdcard/typed");
    settle_card();
    storage_text_request(ao_spy(), "/sdcard/typed/note.txt", "hi", false, 0U);
    settle_card();

    TEST_ASSERT_EQUAL_UINT(1U, log_count("mkdir on the card: /sdcard/typed"));
    TEST_ASSERT_EQUAL_UINT(1U, log_count("write on the card: /sdcard/typed/note.txt"));
    ao_spy_drain();
}

TEST_CASE("a folder that is already there is answered as taken, with no failure said",
          "[storage_ao][card]")
{
    const QEvt *e;

    sys_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_create_folder(ao_spy(), "/sdcard/.kode"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_FOLDER_RSP_SIG)->rc);
    fake_klog_reset();

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_create_folder(ao_spy(), "/sdcard/.kode"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_EXISTS, sys_take(FILE_FOLDER_RSP_SIG)->rc);

    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_MKDIR, "/sdcard/.kode");
    settle_card();
    e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the console's mkdir went unanswered");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
    TEST_ASSERT_EQUAL_INT(KODE_EXISTS, (int)((const StoragePathRspEvt *)e)->rc);

    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, log_count("failed"),
        "a folder that is there was said to have failed");
    ao_spy_drain();
}

/* A remount owed while the copy held the handle waits for the download that
 * cut the copy to be taken: a remount begun first would refuse it. */
TEST_CASE("a remount owed during a copy goes after the download that cuts it, which is taken",
          "[storage_ao][yield][card]")
{
    uint32_t written = 0U;

    fetch_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    ask_write_other(s_big, sizeof(s_big), true);
    storage_bare_failed();
    TEST_ASSERT_FALSE(kdrv_sd_took_write());

    fetch_asked();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, write_answer_other(&written));
    TEST_ASSERT_NULL_MESSAGE(ao_spy_take(), "the download that cut the copy was refused");
    TEST_ASSERT_TRUE_MESSAGE(run_sd_job(), "the remount owed was never asked");

    fetch_first_chunk();
    fetch_ends_whole();
}

TEST_CASE("a write that does not yield is served during a download as any write is",
          "[storage_ao][fetch][yield]")
{
    static const uint8_t payload[8] = { 0U };
    uint32_t           written = 0U;
    const HttpFileEvt *a;

    /* Between two chunks of a download the handle is free: the write is made. */
    fetch_fresh();
    fetch_asked();
    fetch_first_chunk();
    ask_write_other(payload, sizeof(payload), false);
    TEST_ASSERT_EQUAL_INT(KODE_OK, write_answer_other(&written));
    TEST_ASSERT_EQUAL_UINT32(sizeof(payload), written);
    fetch_ends_whole();

    /* A download asked for while it is in flight is refused at once, and the
     * write goes on to its end. */
    fetch_fresh();
    ask_write_other(s_big, sizeof(s_big), false);
    fetch_asked();
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_DENIED, a->rc);
    ao_spy_drain();
    net_expect_quiet();
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, write_answer_other(&written));
    TEST_ASSERT_EQUAL_UINT32(sizeof(s_big), written);
    TEST_ASSERT_EQUAL_INT((long)sizeof(s_big), card_size(YIELD_FILE));
}

/* AO_Net forgets a transfer when the network goes and tells its reader
 * nothing. The download's own clock ends the wait. */
TEST_CASE("a download AO_Net goes silent on ends with a timeout", "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, 0U);
    net_expect(NET_STREAM_READ_REQ_SIG);
    net_gives(KODE_OK, FETCH_CHUNK, 'q');
    net_expect(NET_STREAM_NEXT_SIG);
    ao_spy_drain();

    (void)qf_support_tick(AO_Storage, QF_SUPPORT_STEPS(KODE_HTTP_FILE_STALL_MS) - 1U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "not a step before");
    (void)qf_support_tick(AO_Storage, 2U);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_TIMEOUT, a->rc);
    TEST_ASSERT_EQUAL_UINT32(FETCH_CHUNK, a->written);
    ao_spy_drain();
}

/* AO_Net answers every open unless it has no event for the answer. The open
 * has the same clock as a chunk, so a lost answer cannot hold the one
 * download's door shut and the board awake. */
TEST_CASE("an open AO_Net never answers ends the download after the same wait as a chunk",
          "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);
    ao_spy_drain();

    (void)qf_support_tick(AO_Storage, QF_SUPPORT_STEPS(KODE_HTTP_FILE_STALL_MS) - 1U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(), "not a step before");
    (void)qf_support_tick(AO_Storage, 2U);
    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_TIMEOUT, a->rc);
    TEST_ASSERT_EQUAL_UINT32(0U, a->written);
    ao_spy_drain();

    /* The door is open again. */
    fetch_asked();
    net_expect_open(0U);
    net_opens(KODE_DENIED, 0U, 0U);
    ao_spy_drain();
}

TEST_CASE("kode_sys_http_get_file refuses what cannot be a download and posts nothing",
          "[storage_ao][fetch]")
{
    char longurl[KODE_SYS_HTTP_FILE_URL_MAX + 1U];
    char longpath[KODE_SYS_FILE_PATH_MAX + 1U];

    fetch_fresh();
    (void)memset(longurl, 'u', sizeof(longurl) - 1U);
    longurl[sizeof(longurl) - 1U] = '\0';
    (void)memset(longpath, 'p', sizeof(longpath) - 1U);
    longpath[sizeof(longpath) - 1U] = '\0';

    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_http_get_file(NULL, FETCH_URL, FETCH_PATH));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_http_get_file(ao_spy(), NULL, FETCH_PATH));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_http_get_file(ao_spy(), longurl, FETCH_PATH));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_http_get_file(ao_spy(), FETCH_URL, NULL));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_http_get_file(ao_spy(), FETCH_URL, longpath));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kode_sys_http_file_stop(NULL));
    (void)qf_support_settle(AO_Storage);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());
    net_expect_quiet();
}

TEST_CASE("a folder is no place to download into", "[storage_ao][fetch]")
{
    const HttpFileEvt *a;

    fetch_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_get_file(ao_spy(), FETCH_URL, "/storage"));
    (void)qf_support_settle(AO_Storage);
    a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_IS_DIR, a->rc);
    ao_spy_drain();
    net_expect_quiet();
}

#if CONFIG_KODE_LOWPOWER
/* The board does not rest in the middle of a download: its radio would, and
 * the body with it. */
TEST_CASE("a round during a download is refused, and is ready once it ends",
          "[storage_ao][fetch][lowpower]")
{
    fetch_fresh();
    fetch_asked();
    net_expect_open(0U);

    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(true, "download");

    net_opens(KODE_DENIED, 0U, 0U);
    ao_spy_drain();
    lp_round(AO_Storage, KODE_LP_ASLEEP);
    lp_expect_answer(false, NULL);
}
#endif

/* ---- A card that fails after it proved itself ------------------------------
 * The proof at mount is one sector written back as it was. The first write
 * AO_Storage sends to the card and the card fails takes that word back for the
 * rest of the boot: what follows goes inside, and the driver says so once. A
 * card pulled out under its mount looks the same from here - nothing detects
 * it - so the same failed write is what stops the card being chosen. */

/** @brief The driver's notice when the card's word is taken back. */
#define CARD_WORD_BACK  "a write on the card failed"

/**
 * @brief Put a card in the slot that the write check took to one line, and
 *        mount it there as a card that takes a write.
 *
 * A write of a file that fails on such a card has no narrower way to go, so
 * the card's word stays taken back for the boot: what a card refused is
 * refused again.
 */
static void card_on_one_line(void)
{
    kdrv_sd_unmount();
    fake_sdmmc_fresh_card();
    fake_sdmmc_fail_wide_writes(true);
    TEST_ASSERT_NOT_NULL(kdrv_sd_mount());
    fake_sdmmc_fail_wide_writes(false);
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
}
#define FILL_FILES  11U   /**< Copies of s_big that fill a one-megabyte card. */

/** @brief A payload two chunks long, the second 16 bytes. */
static uint8_t s_close_payload[(32U * 1024U) + 16U];

/** @brief A payload two whole chunks long. */
static uint8_t s_chunk_payload[64U * 1024U];

/**
 * @brief Make an open file refuse every write from now on.
 *
 * Its descriptor is found by the file's device and inode and replaced by one
 * open for reading only, so the stream's next write to it fails. What the
 * stream holds in its buffer meets that failure at fclose().
 *
 * @param dir The medium's directory.
 * @param rel The file's path in it.
 * @return true when the descriptor was found and replaced.
 */
static bool spoil_open_file(const char *dir, const char *rel)
{
    char        path[512];
    struct stat want;
    bool        found = false;

    (void)snprintf(path, sizeof(path), "%s/%s", dir, rel);
    if ( stat(path, &want) != 0 )
    {
        return false;
    }
    FILE * const null = fopen("/dev/null", "r");
    if ( NULL == null )
    {
        return false;
    }
    int const ro = fileno(null);
    for ( int fd = 3; (256 > fd) && !found; ++fd )
    {
        struct stat got;

        if ( (fd != ro) && (fstat(fd, &got) == 0)
            && (got.st_dev == want.st_dev) && (got.st_ino == want.st_ino) )
        {
            found = (dup2(ro, fd) == fd);
        }
    }
    (void)fclose(null);
    return found;
}

/** @brief Take a write's answer and assert it landed whole inside. */
static void assert_landed_inside(const char *name, uint32_t len)
{
    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();

    TEST_ASSERT_NOT_NULL_MESSAGE(w, "the write never reported back");
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)w->super.sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_INT((int)KDRV_MEDIUM_FS, (int)w->medium);
    TEST_ASSERT_EQUAL_UINT32(len, w->written);
    TEST_ASSERT_EQUAL_INT((int)len, (int)fs_size(name));
}

TEST_CASE("after a put the card refused, the next put and a bare name go "
          "inside, said once", "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    card_on_one_line();
    fake_sdmmc_fail_file_writes(true);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    fake_sdmmc_fail_file_writes(false);
    TEST_ASSERT_FALSE_MESSAGE(kdrv_sd_took_write(),
        "the card kept its word after a write on it failed");
    settle_card();                       /* the card is mounted again */

    ask_appdata_put("other", KAPP_ICON_HALF_BYTES);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/other/app.json") > 0L);
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                     ".kode/appsdata/other"),
        "the second put went to the card that failed the first");
    assert_said_once("other", "is in place (json, icon), not on the card: "
                              "the card has not proved it takes a write");
    TEST_ASSERT_EQUAL_UINT(1U, log_count(CARD_WORD_BACK));

    assert_bare_inside("the card has not proved it takes a write");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), "shot.bmp"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, log_count(CARD_WORD_BACK),
        "the notice was said again");
}

TEST_CASE("a bare name the card would not create goes inside and takes the "
          "card's word back", "[storage_ao][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_sdmmc_fail_file_writes(true);
    fake_klog_reset();

    ask_write("shot.bmp", payload, sizeof(payload));
    drain_write();

    assert_landed_inside("shot.bmp", sizeof(payload));
    TEST_ASSERT_TRUE(log_says("'shot.bmp' goes to the internal volume: the "
                              "card would not create it"));
    fake_sdmmc_fail_file_writes(false);
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
    TEST_ASSERT_EQUAL_UINT(1U, log_count(CARD_WORD_BACK));
}

/* The close is where buffered bytes meet the card. A close that fails takes
 * away what landed, takes the card's word back and starts the write again
 * inside, as a write that failed midway does. */
TEST_CASE("a bare name whose close fails on the card is written again inside",
          "[storage_ao][first]")
{
    storage_fresh();
    (void)memset(s_close_payload, 0x5A, sizeof(s_close_payload));
    fake_klog_reset();

    ask_write("shot.bmp", s_close_payload, sizeof(s_close_payload));
    TEST_ASSERT_TRUE_MESSAGE(spoil_open_file(fake_media_sd_dir(), "shot.bmp"),
                             "the write is not open on the card");
    drain_write();

    assert_landed_inside("shot.bmp", sizeof(s_close_payload));
    TEST_ASSERT_TRUE(log_says("the close failed"));
    TEST_ASSERT_TRUE(log_says("retrying on the internal partition"));
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                     "shot.bmp"),
        "what landed on the card was left there");
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
    TEST_ASSERT_EQUAL_UINT(1U, log_count(CARD_WORD_BACK));
}

TEST_CASE("a bare name whose write fails midway on the card is written again "
          "inside", "[storage_ao][first]")
{
    storage_fresh();
    (void)memset(s_chunk_payload, 0x5A, sizeof(s_chunk_payload));
    fake_klog_reset();

    ask_write("shot.bmp", s_chunk_payload, sizeof(s_chunk_payload));
    TEST_ASSERT_TRUE(spoil_open_file(fake_media_sd_dir(), "shot.bmp"));
    drain_write();

    assert_landed_inside("shot.bmp", sizeof(s_chunk_payload));
    TEST_ASSERT_TRUE(log_says("sd write failed at"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), "shot.bmp"));
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
    TEST_ASSERT_EQUAL_UINT(1U, log_count(CARD_WORD_BACK));
}

/* ---- A copy and the card's word -------------------------------------------
 * A write that gives way is kodeOS's own, the copy of an app: it goes only to
 * a card that took a write, as a bare name does, and a failure there takes the
 * card's word back, so the next copy is refused without a byte written. */

TEST_CASE("a write that gives way is refused on a card that has not proved it takes a write",
          "[storage_ao][yield][card]")
{
    static const uint8_t payload[8] = { 0U };
    uint32_t written = 0U;

    fetch_fresh();
    card_takes_no_write();
    fake_sdmmc_fail_writes(false);      /* it would take this one: the refusal is the word's */
    fake_klog_reset();

    ask_write_other(payload, sizeof(payload), true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_ERROR, write_answer_other(&written),
                                  "a copy was begun on a card that has not proved it takes a write");
    TEST_ASSERT_EQUAL_UINT32(0U, written);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1L, card_size(YIELD_FILE), "the refused copy opened its file");
    TEST_ASSERT_TRUE(log_says("the card has not proved it takes a write"));

    /* A write an app names the card for is its own choice, and is served. */
    ask_write_other(payload, sizeof(payload), false);
    TEST_ASSERT_EQUAL_INT(KODE_OK, write_answer_other(&written));
    TEST_ASSERT_EQUAL_INT((long)sizeof(payload), card_size(YIELD_FILE));
}

TEST_CASE("a write that gives way and fails on the card takes its word back, "
          "and the next is refused", "[storage_ao][yield][card]")
{
    static const uint8_t payload[8] = { 0U };
    uint32_t written = 0U;

    fetch_fresh();
    card_on_one_line();
    fake_klog_reset();

    ask_write_other(s_big, sizeof(s_big), true);
    TEST_ASSERT_TRUE_MESSAGE(spoil_open_file(fake_media_sd_dir(), YIELD_FILE),
                             "the copy is not open on the card");
    drain_write();
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, write_answer_other(&written));
    TEST_ASSERT_FALSE_MESSAGE(kdrv_sd_took_write(),
                              "the card kept its word after a copy failed on it");
    TEST_ASSERT_EQUAL_UINT(1U, log_count(CARD_WORD_BACK));
    settle_card();                       /* the card is mounted again */

    ask_write_other(payload, sizeof(payload), true);
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, write_answer_other(&written));
    TEST_ASSERT_EQUAL_UINT32(0U, written);
    TEST_ASSERT_EQUAL_INT(-1L, card_size(YIELD_FILE));
}

TEST_CASE("a write that gives way and fails on a card with no room left keeps "
          "the card's word, and says the card is full", "[storage_ao][yield][card]")
{
    uint32_t written = 0U;

    fetch_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    fake_klog_reset();

    ask_write_other(s_big, sizeof(s_big), true);
    /* Other files take what was left of a one-megabyte card while the copy
     * runs, and the next chunk fails for want of room. */
    fake_sdmmc_set_total_mb(1U);
    for ( uint32_t i = 0U; FILL_FILES > i; ++i )
    {
        char name[16];

        (void)snprintf(name, sizeof(name), "fill%lu.bin", (unsigned long)i);
        fake_media_put_sd_path(name, s_big, sizeof(s_big));
    }
    TEST_ASSERT_TRUE_MESSAGE(spoil_open_file(fake_media_sd_dir(), YIELD_FILE),
                             "the copy is not open on the card");
    drain_write();
    TEST_ASSERT_EQUAL_INT_MESSAGE(KODE_NO_RESOURCES, write_answer_other(&written),
                                  "a copy that failed on a full card was not told the card is full");
    TEST_ASSERT_TRUE_MESSAGE(kdrv_sd_took_write(),
                             "a card with no room left lost its word as a bad card does");
    TEST_ASSERT_EQUAL_UINT(0U, log_count(CARD_WORD_BACK));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, fake_khal_worker_pending_for(SD_WORKER),
                                   "a full card is mounted again");
    TEST_ASSERT_EQUAL_INT(-1L, card_size(YIELD_FILE));
}

/* ---- A put that waits for the card ---------------------------------------- */

TEST_CASE("a put that arrives while a call to the card is out is held, then "
          "served", "[storage_ao][appdata][worker]")
{
    storage_fresh();
    fake_psram_reset();
    ask_mount_job();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, ao_spy_count(),
                                   "the put was answered during the call");

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), CARD_DEMO_JSON));
}

TEST_CASE("a put over the hold queue's room is refused busy, and its buffer "
          "given back", "[storage_ao][appdata][worker]")
{
    storage_fresh();
    fake_psram_reset();
    ask_mount_job();
    for ( unsigned i = 0U; KODE_STORAGE_DEFER_DEPTH > i; ++i )
    {
        storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    }
    (void)qf_support_pump(AO_Storage, 16U);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);

    const AppDataPutRspEvt * const r = take_put_rsp();
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)r->rc);
    TEST_ASSERT_TRUE_MESSAGE(r->busy, "a put refused for want of a turn is "
                                      "not said to be busy");
    assert_put_bufs_freed();

    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();
    ao_spy_drain();
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/demo"));
}

/* ---- A bare name that is there already ----------------------------------- */

TEST_CASE("a bare name inside is written over inside, with a card that took a "
          "write", "[storage_ao][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_media_put_fs_path("shot.bmp", "old", 3U);
    fake_klog_reset();

    ask_write("shot.bmp", payload, sizeof(payload));
    drain_write();

    assert_landed_inside("shot.bmp", sizeof(payload));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), "shot.bmp"));
    TEST_ASSERT_TRUE(log_says("'shot.bmp' is written over on the internal "
                              "volume, where it is"));
}

TEST_CASE("a bare name on the card is written over on the card",
          "[storage_ao][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    fake_media_set_sd_present(true);
    fake_media_put_sd_path("shot.bmp", "old", 3U);
    fake_klog_reset();

    ask_write("shot.bmp", payload, sizeof(payload));
    drain_write();

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_INT((int)KDRV_MEDIUM_SD, (int)w->medium);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "shot.bmp"));
    TEST_ASSERT_TRUE(log_says("'shot.bmp' is written over on the card, where "
                              "it is"));
}

/* A card that has proved nothing is not written over: on a counterfeit card
 * one failed write poisons every read after it. The name goes inside, and the
 * log says a read still finds the card's copy first. */
TEST_CASE("a bare name on a card that took no write goes inside, and says a "
          "read finds the card's", "[storage_ao][first]")
{
    storage_fresh();
    card_takes_no_write();
    fake_media_put_sd_path("shot.bmp", "old", 3U);

    assert_bare_inside("the card has not proved it takes a write, and a read "
                       "finds the one the card holds");
}

/* ---- The card mounted ahead of the request --------------------------------- */

/** @brief Hand appdata_put_request() a folder of app.json alone. */
static void request_put_json(const char *project)
{
    uint16_t const jlen = (uint16_t)(sizeof(PUT_JSON) - 1U);
    /* cppcheck-suppress misra-c2012-11.5 ; a byte buffer from a void * allocator */
    uint8_t * const buf = (uint8_t *)khal_realloc_psram(NULL, jlen);

    TEST_ASSERT_NOT_NULL(buf);
    (void)memcpy(buf, PUT_JSON, jlen);
    TEST_ASSERT_EQUAL_INT(KODE_OK,
                          appdata_put_request(project, buf, jlen, 0U, ao_spy()));
}

TEST_CASE("a put asked with the card out mounts it first and lands on it",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    card_out();

    request_put_json("demo");
    settle_card();
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                    CARD_DEMO_JSON),
        "the put weighed the card before it was mounted");
}

TEST_CASE("a put asked with no card lands inside", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    card_out();
    fake_media_set_sd_present(false);

    request_put_json("demo");
    settle_card();
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
}

TEST_CASE("a bare name asked with the card out mounts it first and lands on it",
          "[storage_ao][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    card_out();

    storage_write_all_request("shot.bmp", payload, sizeof(payload), ao_spy(),
                              KODE_STORAGE_TAG_NONE);
    settle_card();
    drain_write();

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL_INT(STORAGE_WRITE_RSP_SIG, (int)w->super.sig);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_EQUAL_INT((int)KDRV_MEDIUM_SD, (int)w->medium);
}

TEST_CASE("a bare name asked with no card lands inside", "[storage_ao][first]")
{
    static const uint8_t payload[64] = { 0x42U };

    storage_fresh();
    card_out();
    fake_media_set_sd_present(false);

    storage_write_all_request("shot.bmp", payload, sizeof(payload), ao_spy(),
                              KODE_STORAGE_TAG_NONE);
    settle_card();
    drain_write();

    assert_landed_inside("shot.bmp", sizeof(payload));
}

/* ---- A replacement with no room inside ------------------------------------ */

TEST_CASE("a replacement with no room inside moves to a card that took a "
          "write, and the folder inside goes", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", "{}", 2U);
    fake_media_set_fs_free(15U * 1024U);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), CARD_DEMO_JSON));
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(),
                                            ".kode/appsdata/demo/icon.k64"));
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_fs_dir(),
                                                     ".kode/appsdata/demo"),
        "the folder inside was left to shadow the card's");
    assert_said_once("demo", "is in place on the card (json, icon), not inside: "
                             "it needs 16 KB beside the old files and the "
                             "internal volume has 15 KB free");
    TEST_ASSERT_TRUE(log_says("the old data folder of 'demo' inside is gone"));

    ask_appdata("demo");
    const AppDataFieldsEvt *f = take_fields(KODE_APP_ICON_PIECES);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_SD, f->medium);
}

/* ---- What the review asked to see ------------------------------------------ */

TEST_CASE("a card that fails the second step sends the new folder inside",
          "[storage_ao][appdata][card][first]")
{
    storage_fresh();
    fake_psram_reset();
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    TEST_ASSERT_TRUE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                 ".kode/appsdata/demo/app.json.tmp"),
        "step one did not go to the card");
    fake_sdmmc_fail_file_writes(true);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    TEST_ASSERT_EQUAL_INT((int)KAPP_ICON_HALF_BYTES,
                          (int)fs_size(".kode/appsdata/demo/icon.k64"));
    fake_sdmmc_fail_file_writes(false);
    assert_said_once("demo", "is in place (json, icon), not on the card: "
                             "the card would not take it");
    TEST_ASSERT_EQUAL_UINT(1U, log_count(CARD_WORD_BACK));
}

/* A folder on the card with no app.json is no folder the reader shows: the put
 * is a new one, and falls inside like one, leaving the card's other files. */
TEST_CASE("a card folder with no app.json that fails the second step falls "
          "inside, and its other files stay", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_put_sd_path(".kode/appsdata/demo/notes.txt", "n", 1U);

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    fake_sdmmc_fail_file_writes(true);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);
    fake_sdmmc_fail_file_writes(false);
    TEST_ASSERT_TRUE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                 ".kode/appsdata/demo/notes.txt"),
        "a file the put did not write was taken from the card");
}

/* Neither medium would take it, and the inside had room: that is a write that
 * failed, not a full board. */
TEST_CASE("a card that fails and an inside that fails with room answer an "
          "error, not full", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    /* A file where the folders' parent goes: no folder can be made inside. */
    fake_media_put_fs_path(".kode/appsdata", "x", 1U);
    fake_sdmmc_fail_file_writes(true);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    kode_status_t const rc = take_put_status();
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, rc);
    TEST_ASSERT_NOT_EQUAL_INT_MESSAGE(KODE_NO_RESOURCES, rc,
        "a failed write was answered as no room");
    assert_put_bufs_freed();
    fake_sdmmc_fail_file_writes(false);
    assert_said_once("demo", "was not written: the card would not take it; "
                             "the internal volume would not take it either");
}

/* The card out, a put, the card back: the folder inside is the one the reader
 * finds first, and the next put replaces it there. */
TEST_CASE("a folder on the card, the card out, a put and the card back read "
          "and replace inside", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_put_sd_path(CARD_DEMO_JSON, OLD_JSON, sizeof(OLD_JSON) - 1U);
    card_out();

    ask_appdata_put("demo", 0U);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fs_size(".kode/appsdata/demo/app.json") > 0L);

    ask_mount_job();
    TEST_ASSERT_TRUE(run_sd_job());

    ask_appdata("demo");
    const AppDataFieldsEvt *f = take_fields(0U);
    TEST_ASSERT_EQUAL_UINT8(APPDATA_MEDIUM_FS, f->medium);

    ask_appdata_put("demo", 0U);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_put_bufs_freed();
    TEST_ASSERT_EQUAL_INT((int)(sizeof(PUT_JSON) - 1U),
                          (int)fs_size(".kode/appsdata/demo/app.json"));
    TEST_ASSERT_TRUE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                    CARD_DEMO_JSON),
        "the card's folder was touched");
}

/* One rule for the put and the delete: a card that took a write is where
 * folders live, and removing one there is no warning. */
TEST_CASE("appdata_rm warns about the card only when it has not proved itself",
          "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_klog_reset();

    ask_appdata_rm("scope");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(),
                                             ".kode/appsdata/scope"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, log_count("on the card:"),
        "a card that took a write was warned about");

    card_takes_no_write();
    fake_media_put_sd_path(".kode/appsdata/scope/app.json", JSON_OK,
                           sizeof(JSON_OK) - 1U);
    fake_klog_reset();

    ask_appdata_rm("scope");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_rm_status());
    TEST_ASSERT_EQUAL_UINT(1U, log_count("appdata_rm on the card:"));
}

/* A file on the card takes whole clusters of the card's own size. */
TEST_CASE("the card's cluster counts in what a folder takes there",
          "[storage_ao][appdata][card]")
{
    static uint8_t fill[(1024U - 64U) * 1024U];

    storage_fresh();
    fake_psram_reset();
    fake_sdmmc_set_cluster(32U * 1024U);
    fake_sdmmc_set_total_mb(1U);
    fake_media_put_sd_path("fill.bin", fill, sizeof(fill));
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    assert_said_once("demo", "is in place (json, icon), not on the card: "
                             "the card has 64 KB free and it needs 96 KB");
}

/* ---- What the second review asked to see ---------------------------------- */

/* The folder inside goes only once the card's reads back as written. When it
 * cannot be read back - here, no memory to read it with - the folder inside
 * stays, and the reader keeps finding it first. */
TEST_CASE("a replacement on the card that cannot be read back leaves the "
          "folder inside", "[storage_ao][appdata][card]")
{
    storage_fresh();
    fake_psram_reset();
    fake_media_put_fs_path(".kode/appsdata/demo/app.json", "{}", 2U);
    fake_media_set_fs_free(15U * 1024U);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    fake_psram_refuse(1U);
    drain_write();

    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), CARD_DEMO_JSON));
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, (int)fs_size(".kode/appsdata/demo/app.json"),
        "the only other copy went before the card's was read back");
    TEST_ASSERT_TRUE(log_says("the data folder of 'demo' on the card does not "
                              "read back as written; the one inside stays"));
    TEST_ASSERT_FALSE(log_says("the old data folder of 'demo' inside is gone"));
}

/* On a card that fails a write, FATFS may hold sectors it cannot flush and
 * every later read comes back empty. Once the put is over the card is mounted
 * again, a call on its worker: on one line, after a write that failed on four,
 * where its check says again whether it takes writes. */
TEST_CASE("a put the card fails mounts the card again once it is over",
          "[storage_ao][appdata][card][worker]")
{
    storage_fresh();
    fake_psram_reset();
    fake_sdmmc_fail_file_writes(true);
    fake_klog_reset();

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    fake_sdmmc_fail_file_writes(false);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
        "the card was not asked to mount again");

    /* A request for the card waits for the remount. */
    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_STAT, "/sdcard/x");
    (void)qf_support_pump(AO_Storage, 4U);
    TEST_ASSERT_EQUAL_UINT(0U, ao_spy_count());

    TEST_ASSERT_FALSE_MESSAGE(log_says("the card is mounted again"),
        "the remount was said before it ran");
    unsigned const mounts = fake_sdmmc_mounts();
    TEST_ASSERT_TRUE(run_sd_job());
    settle_card();

    TEST_ASSERT_EQUAL_UINT(mounts + 1U, fake_sdmmc_mounts());
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
    TEST_ASSERT_EQUAL_INT32_MESSAGE(1, sd_width(),
        "a card that failed on four lines came back on four");
    TEST_ASSERT_TRUE_MESSAGE(kdrv_sd_took_write(),
        "the card took the check on one line and was not counted as taking writes");
    TEST_ASSERT_TRUE(log_says("the card is mounted again after the write that "
                              "failed on it"));
    const QEvt * const e = ao_spy_take();
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the held request was never served");
    TEST_ASSERT_EQUAL_INT(STORAGE_PATH_RSP_SIG, (int)e->sig);
}

TEST_CASE("a bare name the card fails mounts the card again once it is over",
          "[storage_ao][first][worker]")
{
    storage_fresh();
    (void)memset(s_close_payload, 0x5A, sizeof(s_close_payload));

    ask_write("shot.bmp", s_close_payload, sizeof(s_close_payload));
    TEST_ASSERT_TRUE(spoil_open_file(fake_media_sd_dir(), "shot.bmp"));
    drain_write();

    assert_landed_inside("shot.bmp", sizeof(s_close_payload));
    TEST_ASSERT_EQUAL_UINT(1U, fake_khal_worker_pending_for(SD_WORKER));
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));
    TEST_ASSERT_EQUAL_INT32(1, sd_width());
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));
}

/* A write that fails inside goes on on the card only when the card took a
 * write: one that has proved nothing is no place to start it again. */
TEST_CASE("a bare name whose close fails inside is not written on a card that "
          "took no write", "[storage_ao][first]")
{
    storage_fresh();
    card_takes_no_write();
    (void)memset(s_close_payload, 0x5A, sizeof(s_close_payload));

    ask_write("shot.bmp", s_close_payload, sizeof(s_close_payload));
    TEST_ASSERT_TRUE(spoil_open_file(fake_media_fs_dir(), "shot.bmp"));
    drain_write();

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                     "shot.bmp"),
        "the write went on on a card that took no write");
}

/* What landed on the card and would not go is what a read of the name finds
 * first: a copy written inside would never be read, so none is written. */
TEST_CASE("a bare name whose stub on the card will not go is not written "
          "again inside", "[storage_ao][first]")
{
    char path[512];
    char moved[520];

    storage_fresh();
    (void)memset(s_close_payload, 0x5A, sizeof(s_close_payload));
    fake_klog_reset();

    ask_write("shot.bmp", s_close_payload, sizeof(s_close_payload));
    TEST_ASSERT_TRUE(spoil_open_file(fake_media_sd_dir(), "shot.bmp"));
    /* A folder that is not empty where the stub is: no remove takes it,
     * whoever runs this. */
    (void)snprintf(path, sizeof(path), "%s/shot.bmp", fake_media_sd_dir());
    (void)snprintf(moved, sizeof(moved), "%s.moved", path);
    TEST_ASSERT_EQUAL_INT(0, rename(path, moved));
    TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0755));
    (void)snprintf(moved, sizeof(moved), "%s/keep", path);
    FILE * const keep = fopen(moved, "w");
    TEST_ASSERT_NOT_NULL(keep);
    TEST_ASSERT_EQUAL_INT(0, fclose(keep));
    drain_write();

    const StorageWriteRspEvt * const w = (const StorageWriteRspEvt *)ao_spy_take();
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, (int)w->status);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), "shot.bmp"));
    TEST_ASSERT_TRUE(log_says("what landed of 'shot.bmp' on the card would not "
                              "go; it is not written again inside"));
    TEST_ASSERT_FALSE(kdrv_sd_took_write());
}

/* ---- A download into a bare name, and the reset, with the card first --------
 * A download names a file as a write does: a bare name goes where a write of
 * that name goes, so a card that took a write gets it, and a chunk the card
 * fails takes the card's word back. The factory reset's clear walks the card
 * as it walks the partition, so what the card got is what it finds. */

#define FETCH_BARE  "dl.bin"   /**< A download named with no volume. */

/** @brief Ask for a download into FETCH_BARE and let AO_Storage read it. */
static void fetch_bare_asked(void)
{
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_get_file(ao_spy(), FETCH_URL,
                                                          FETCH_BARE));
    (void)qf_support_settle(AO_Storage);
}

/** @brief The download opens at @p offset and its first chunk is handed over. */
static void fetch_bare_first_chunk(uint32_t offset)
{
    net_expect_open(offset);
    net_opens(KODE_OK, 206U, FETCH_CHUNK);
    net_expect(NET_STREAM_READ_REQ_SIG);
    net_gives(KODE_OK, FETCH_CHUNK, 'c');
}

TEST_CASE("a download into a bare name goes to a card that took a write",
          "[storage_ao][fetch][card]")
{
    fetch_fresh();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    fake_klog_reset();

    fetch_bare_asked();
    fetch_bare_first_chunk(0U);

    TEST_ASSERT_TRUE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(), FETCH_BARE),
        "the download did not go to the card");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), FETCH_BARE));
    TEST_ASSERT_TRUE(log_says("'dl.bin' goes to the card"));
    net_gives(KODE_OK, 0U, 0);
    ao_spy_drain();
}

TEST_CASE("a download into a bare name goes inside when the card took no write",
          "[storage_ao][fetch][card]")
{
    fetch_fresh();
    card_takes_no_write();
    fake_klog_reset();

    fetch_bare_asked();
    fetch_bare_first_chunk(0U);

    TEST_ASSERT_EQUAL_INT((long)FETCH_CHUNK, fs_size(FETCH_BARE));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), FETCH_BARE));
    TEST_ASSERT_TRUE(log_says("'dl.bin' goes to the internal volume: the card "
                              "has not proved it takes a write"));
    net_gives(KODE_OK, 0U, 0);
    ao_spy_drain();
}

/* What a cut download left is where the rest goes, whichever volume has it. */
TEST_CASE("a download into a bare name the card holds goes on from its length",
          "[storage_ao][fetch][card]")
{
    static const char had[FETCH_HAD] = { 'x' };

    fetch_fresh();
    fake_media_put_sd_path(FETCH_BARE, had, sizeof(had));

    fetch_bare_asked();
    fetch_bare_first_chunk(FETCH_HAD);

    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), FETCH_BARE));
    TEST_ASSERT_TRUE(log_says("'dl.bin' is written over on the card, where it is"));
    net_gives(KODE_OK, 0U, 0);
    ao_spy_drain();
}

TEST_CASE("a download chunk the card fails takes the card's word back and "
          "mounts the card again", "[storage_ao][fetch][card][worker]")
{
    fetch_fresh();
    fake_klog_reset();

    fetch_bare_asked();
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, FETCH_CHUNK);
    net_expect(NET_STREAM_READ_REQ_SIG);
    fake_sdmmc_fail_file_writes(true);
    net_gives(KODE_OK, FETCH_CHUNK, 'c');
    fake_sdmmc_fail_file_writes(false);

    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    const HttpFileEvt * const a = fetch_take(HTTP_FILE_RSP_SIG);
    TEST_ASSERT_NOT_EQUAL_UINT((uint32_t)KODE_OK, a->rc);
    ao_spy_drain();
    TEST_ASSERT_FALSE_MESSAGE(kdrv_sd_took_write(),
        "the card kept its word after a download chunk failed on it");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, fake_khal_worker_pending_for(SD_WORKER),
        "the card was not asked to mount again");
    TEST_ASSERT_TRUE(run_sd_job());
    TEST_ASSERT_TRUE(log_says("the card is mounted again after the write that "
                              "failed on it"));
    TEST_ASSERT_EQUAL_INT32(1, sd_width());
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
}

TEST_CASE("a download into a path on the card leaves the card's word alone when "
          "a chunk fails", "[storage_ao][fetch][card]")
{
    fetch_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_http_get_file(ao_spy(), FETCH_URL,
                                                          "/sdcard/" FETCH_BARE));
    (void)qf_support_settle(AO_Storage);
    net_expect_open(0U);
    net_opens(KODE_OK, 200U, FETCH_CHUNK);
    net_expect(NET_STREAM_READ_REQ_SIG);
    fake_sdmmc_fail_file_writes(true);
    net_gives(KODE_OK, FETCH_CHUNK, 'c');
    fake_sdmmc_fail_file_writes(false);

    net_expect(NET_STREAM_CLOSE_REQ_SIG);
    ao_spy_drain();
    TEST_ASSERT_TRUE_MESSAGE(kdrv_sd_took_write(),
        "a path the app named took the card's word back");
    TEST_ASSERT_EQUAL_UINT(0U, fake_khal_worker_pending_for(SD_WORKER));
}

TEST_CASE("a clear takes the data folder and the image the card got first",
          "[storage_ao][wipe][clear][card]")
{
    storage_fresh();
    fake_psram_reset();
    TEST_ASSERT_TRUE(kdrv_sd_took_write());

    ask_appdata_put("demo", KAPP_ICON_HALF_BYTES);
    drain_write();
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_put_status());
    ask_write("demo.bin", image_of("demo"), KAPP_PREFIX_LEN);
    drain_write();
    ao_spy_drain();
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), CARD_DEMO_JSON));
    TEST_ASSERT_TRUE(on_sd("demo.bin"));

    ask_clear("welcome");
    const StorageAppWipeRspEvt * const r = take_wipe();

    TEST_ASSERT_EQUAL_UINT8(KODE_OK, r->status);
    TEST_ASSERT_FALSE_MESSAGE(fake_media_file_exists(fake_media_sd_dir(),
                                                     CARD_DEMO_JSON),
        "the reset left the folder the card got");
    TEST_ASSERT_FALSE_MESSAGE(on_sd("demo.bin"),
        "the reset left the image the card got");
}

/* ---- The card comes and goes: STORAGE_CARD_SIG ------------------------------- */

/** @brief The spy's next STORAGE_CARD_SIG, past whatever came before it; NULL when none. */
static const StorageCardEvt *take_card(void)
{
    const QEvt *e = ao_spy_take();

    while ( (NULL != e) && (STORAGE_CARD_SIG != (enum_t)e->sig) )
    {
        e = ao_spy_take();
    }
    return (const StorageCardEvt *)e;
}

TEST_CASE("a card that mounts is published once, and one that goes is published",
          "[storage_ao][card]")
{
    storage_fresh();
    card_out();
    ao_spy_subscribe(STORAGE_CARD_SIG);
    ao_spy_drain();

    ask_mount_job();
    TEST_ASSERT_TRUE(run_sd_job());
    const StorageCardEvt *c = take_card();
    TEST_ASSERT_NOT_NULL_MESSAGE(c, "the mount was not published");
    TEST_ASSERT_TRUE(c->mounted);

    /* Mounted already: another mount changes nothing and says nothing. */
    ask_mount_job();
    (void)run_sd_job();
    TEST_ASSERT_NULL_MESSAGE(take_card(), "a card already told was published again");

    ask_unmount();
    TEST_ASSERT_TRUE(run_sd_job());
    c = take_card();
    TEST_ASSERT_NOT_NULL_MESSAGE(c, "the card's going was not published");
    TEST_ASSERT_FALSE(c->mounted);
}

TEST_CASE("a mount that finds no card publishes nothing", "[storage_ao][card]")
{
    storage_fresh();
    card_out();
    fake_media_set_sd_present(false);
    ao_spy_subscribe(STORAGE_CARD_SIG);
    ao_spy_drain();

    ask_mount_job();
    (void)run_sd_job();
    const StorageCardEvt * const c = take_card();
    fake_media_set_sd_present(true);
    TEST_ASSERT_NULL_MESSAGE(c, "a card that is not there was published");
}

/* A script mounts the card again inside one call, and may have formatted it:
 * the mount told before is not this one, though the card never read as gone. */
TEST_CASE("a card a script mounted again is published as mounted again",
          "[storage_ao][card]")
{
    sd_script_fresh();
    ask_mount_job();
    (void)run_sd_job();
    ao_spy_subscribe(STORAGE_CARD_SIG);
    ao_spy_drain();
    TEST_ASSERT_TRUE(kdrv_storage_mounted(KDRV_MEDIUM_SD));

    ask_sd_verify();
    run_sd_script();

    const StorageCardEvt * const c = take_card();
    TEST_ASSERT_NOT_NULL_MESSAGE(c, "the card a script mounted again went untold");
    TEST_ASSERT_TRUE(c->mounted);
    kdrv_storage_unmount(KDRV_MEDIUM_SD);
}

/* ---- A card mounted again after a copy failed on it ------------------------
 * The mount is told, so AO_AppMgr asks about the copies again, and swept; the
 * copies asked again are refused at once, so nothing mounts the card again. */

TEST_CASE("a card mounted again after a copy failed on it is told, swept, and takes no copy",
          "[storage_ao][yield][card][sweep]")
{
    static const uint8_t payload[8] = { 0U };
    uint32_t written = 0U;

    fetch_fresh();
    card_on_one_line();
    fake_media_put_sd_path("dead.bin.tmp", "half", 4U);
    ao_spy_subscribe(STORAGE_CARD_SIG);

    ask_write_other(s_big, sizeof(s_big), true);
    TEST_ASSERT_TRUE(spoil_open_file(fake_media_sd_dir(), YIELD_FILE));
    drain_write();
    TEST_ASSERT_NOT_EQUAL_INT(KODE_OK, write_answer_other(&written));

    ao_spy_drain();
    settle_card();
    const StorageCardEvt * const c = take_card();
    TEST_ASSERT_NOT_NULL_MESSAGE(c, "the card mounted again went untold");
    TEST_ASSERT_TRUE(c->mounted);
    for ( unsigned i = 0U; 32U > i; ++i )
    {
        (void)qf_support_tick(AO_Storage, 2U);
    }
    TEST_ASSERT_FALSE_MESSAGE(on_sd("dead.bin.tmp"), "the card mounted again was not swept");

    ao_spy_drain();
    ask_write_other(payload, sizeof(payload), true);
    TEST_ASSERT_EQUAL_INT(KODE_ERROR, write_answer_other(&written));
    settle_card();
    TEST_ASSERT_NULL_MESSAGE(take_card(), "a refused copy mounted the card again");
}

/* ---- What a cut copy leaves on the card is collected when the card mounts ------
 * A copy of an app is written as `<name>.bin.tmp` and put on `<name>.bin`,
 * the file there moved aside as `<name>.bin.bak` for the moment in between.
 * A reset can leave either behind. */

/** @brief Mount the card from unmounted, and let AO_Storage do what follows a mount. */
static void mount_and_settle(void)
{
    ask_mount_job();
    TEST_ASSERT_TRUE(run_sd_job());
    for ( unsigned i = 0U; 32U > i; ++i )
    {
        (void)qf_support_tick(AO_Storage, 2U);
    }
    ao_spy_drain();
}

TEST_CASE("a card that mounts loses the temporary of a copy cut short, and no other file",
          "[storage_ao][sweep]")
{
    storage_fresh();
    card_out();
    fake_media_put_sd_path("old.bin.tmp", "half", 4U);
    fake_media_put_sd_path("old.bin", "whole", 5U);
    fake_media_put_sd_path("notes.tmp", "mine", 4U);
    fake_media_put_sd_path("song.bin.tmp.txt", "mine", 4U);

    mount_and_settle();

    TEST_ASSERT_FALSE_MESSAGE(on_sd("old.bin.tmp"), "the temporary of a cut copy stayed");
    TEST_ASSERT_TRUE_MESSAGE(on_sd("old.bin"), "an app's copy was taken for a leftover");
    TEST_ASSERT_TRUE_MESSAGE(on_sd("notes.tmp"), "a temporary that is not a copy's was removed");
    TEST_ASSERT_TRUE(on_sd("song.bin.tmp.txt"));
    TEST_ASSERT_TRUE_MESSAGE(log_says("'old.bin.tmp'"), "a file was removed and nothing said");
}

/* A reset between the two renames of a replacement: the name is free and the
 * file that was on it waits as its backup. */
TEST_CASE("a backup whose name is free goes back on its name", "[storage_ao][sweep]")
{
    storage_fresh();
    card_out();
    fake_media_put_sd_path("game.bin.bak", "old", 3U);

    mount_and_settle();

    TEST_ASSERT_TRUE_MESSAGE(on_sd("game.bin"), "the file that was on the name is lost");
    TEST_ASSERT_FALSE(on_sd("game.bin.bak"));
    TEST_ASSERT_TRUE(log_says("'game.bin.bak'"));
}

TEST_CASE("a backup whose name is taken is removed, and the file on the name stays",
          "[storage_ao][sweep]")
{
    char  path[512];
    char  body[8] = { 0 };
    FILE *f;

    storage_fresh();
    card_out();
    fake_media_put_sd_path("game.bin", "new", 3U);
    fake_media_put_sd_path("game.bin.bak", "old", 3U);

    mount_and_settle();

    TEST_ASSERT_FALSE_MESSAGE(on_sd("game.bin.bak"), "a backup nobody needs stayed");
    (void)snprintf(path, sizeof(path), "%s/game.bin", fake_media_sd_dir());
    f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, "the file on the name went with its backup");
    TEST_ASSERT_EQUAL_UINT(3U, fread(body, 1U, 3U, f));
    (void)fclose(f);
    TEST_ASSERT_EQUAL_STRING("new", body);
}

/* The file being written may be a copy's own temporary. */
TEST_CASE("nothing is collected while a transfer is in flight; it is once the transfer ends",
          "[storage_ao][sweep]")
{
    storage_fresh();
    card_out();
    fake_media_put_sd_path("old.bin.tmp", "half", 4U);
    hold_reader();

    mount_and_settle();
    TEST_ASSERT_TRUE_MESSAGE(on_sd("old.bin.tmp"), "the card was swept under a transfer");

    release_reader();
    (void)qf_support_tick(AO_Storage, 4U);
    TEST_ASSERT_FALSE_MESSAGE(on_sd("old.bin.tmp"), "the sweep the transfer held never ran");
}

/* A copy's temporary waits between its write's answer and its move, and a
 * sweep can run in between: the file written last is left alone. */
TEST_CASE("the sweep leaves the temporary written last for its move",
          "[storage_ao][sweep]")
{
    static const uint8_t payload[8] = { 0U };

    storage_fresh();
    card_out();
    mount_and_settle();
    ask_write("/sdcard/live.bin.tmp", payload, sizeof(payload));
    const QEvt * const done = ao_spy_take();
    TEST_ASSERT_NOT_NULL(done);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)((const StorageWriteRspEvt *)done)->status);
    TEST_ASSERT_TRUE(on_sd("live.bin.tmp"));
    fake_media_put_sd_path("dead.bin.tmp", "half", 4U);

    card_out();
    storage_write_abandon_request(ao_spy());    /* any event served: the card is told gone */
    (void)qf_support_pump(AO_Storage, 1U);
    mount_and_settle();

    TEST_ASSERT_TRUE_MESSAGE(on_sd("live.bin.tmp"), "the sweep took a copy's temporary before its move");
    TEST_ASSERT_FALSE_MESSAGE(on_sd("dead.bin.tmp"), "the temporary of a cut copy stayed");
}

/* A file written by path is one too: the facade writes a copy beside the file
 * and puts it on the name with a second request, and the write can be what
 * mounts the card. */
TEST_CASE("the sweep leaves the copy a write by path has just made",
          "[storage_ao][sweep]")
{
    sys_fresh();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_storage_card_rest());   /* the next path asked mounts it */
    storage_write_abandon_request(ao_spy());    /* any event served: the card is told gone */
    (void)qf_support_pump(AO_Storage, 1U);
    ao_spy_drain();
    fake_media_put_sd_path("dead.bin.tmp", "half", 4U);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_write(ao_spy(), "/sdcard/save.bin.tmp",
                                                       s_keep, 4U, false));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_WRITE_RSP_SIG)->rc);
    for ( unsigned i = 0U; 32U > i; ++i )
    {
        (void)qf_support_tick(AO_Storage, 2U);
    }
    ao_spy_drain();

    TEST_ASSERT_TRUE_MESSAGE(on_sd("save.bin.tmp"), "the sweep took the copy of a file being written");
    TEST_ASSERT_FALSE_MESSAGE(on_sd("dead.bin.tmp"), "the temporary of a cut copy stayed");
    TEST_ASSERT_EQUAL_INT(KODE_OK, kode_sys_file_rename(ao_spy(), "/sdcard/save.bin.tmp",
                                                        "/sdcard/save.bin"));
    settle_card();
    TEST_ASSERT_EQUAL_UINT((uint32_t)KODE_OK, sys_take(FILE_RENAME_RSP_SIG)->rc);
    TEST_ASSERT_TRUE(on_sd("save.bin"));
    ao_spy_drain();
}

/* A root of any size is walked a few names a step, so the AOs below this one
 * run between two (rule 5). */
TEST_CASE("the sweep walks the root a few names at a time",
          "[storage_ao][sweep]")
{
    char     name[32];
    unsigned passes = 0U;

    storage_fresh();
    card_out();
    for ( unsigned i = 0U; 100U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "file%03u.txt", i);
        fake_media_put_sd_path(name, "x", 1U);
    }

    mount_and_settle();

    for ( unsigned i = 0U; (0U == passes) && (fake_klog_count() > i); ++i )
    {
        const char * const at = strstr(fake_klog_line(i), "the card's root is walked in ");
        if ( NULL != at )
        {
            passes = (unsigned)strtoul(&at[strlen("the card's root is walked in ")], NULL, 10);
        }
    }
    /* A walk of one pass is not said: no line is one step, or no end. */
    TEST_ASSERT_TRUE_MESSAGE(1U < passes,
        "a hundred names were walked in one step, or the walk never ended");
}

/* More leftovers than one pass takes, among more files than a listing's page:
 * the walk goes on pass after pass to the root's last name. */
TEST_CASE("the sweep walks the whole root, however many files and leftovers it holds",
          "[storage_ao][sweep]")
{
    char name[32];

    storage_fresh();
    card_out();
    for ( unsigned i = 0U; 60U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%02u.bin", i);
        fake_media_put_sd_path(name, "x", 1U);
    }
    for ( unsigned i = 0U; 20U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%02u.bin.tmp", i);
        fake_media_put_sd_path(name, "x", 1U);
    }

    mount_and_settle();

    for ( unsigned i = 0U; 20U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%02u.bin.tmp", i);
        TEST_ASSERT_FALSE_MESSAGE(on_sd(name), "a leftover past the first pass stayed");
    }
    for ( unsigned i = 0U; 60U > i; ++i )
    {
        (void)snprintf(name, sizeof(name), "app%02u.bin", i);
        TEST_ASSERT_TRUE_MESSAGE(on_sd(name), "a file that is no leftover was removed");
    }
}

/* ---- A read again ------------------------------------------------------------
 * A chunk of a card file that fails leaves FATFS in error until the card is
 * mounted again. The reader asks for the file again from a byte: the card is
 * mounted again, the file opened again there and two chunks sent, as after an
 * open and two reads. Anything that does not go ends the read with an error.
 */

/** @brief What AO_Storage reads in one chunk (STORAGE_CHUNK). */
#define REREAD_CHUNK  (32U * 1024U)
/** @brief Bytes of the card file the read again cases use: a chunk and a half. */
#define REREAD_BYTES  (REREAD_CHUNK + (REREAD_CHUNK / 2U))

static uint8_t s_reread_body[REREAD_BYTES];

/** @brief Put a card file whose every byte says where it is. */
static void put_reread_file(void)
{
    for ( uint32_t i = 0U; REREAD_BYTES > i; ++i )
    {
        s_reread_body[i] = (uint8_t)((i * 7U) + (i >> 8));
    }
    fake_media_put_sd_path("again.bin", s_reread_body, REREAD_BYTES);
}

/** @brief Dispatch a read again from @p offset, asked by @p who. */
static void ask_reread(uint32_t offset, QActive *who)
{
    StorageRereadEvt e;

    (void)memset(&e, 0, sizeof(e));
    e.super  = (QEvt)QEVT_INITIALIZER(STORAGE_REREAD_REQ_SIG);
    e.offset = offset;
    e.who    = who;
    QASM_DISPATCH(AO_Storage, &e.super, 0U);
}

/** @brief Take the next chunk the spy holds, past anything else it heard. */
static const StorageDataEvt *take_chunk(void)
{
    for ( ;; )
    {
        const QEvt * const e = ao_spy_take();

        TEST_ASSERT_NOT_NULL_MESSAGE(e, "no chunk came");
        if ( (enum_t)e->sig == STORAGE_DATA_SIG )
        {
            return (const StorageDataEvt *)e;
        }
    }
}

/** @brief How many chunks the spy holds, the rest of what it heard dropped. */
static unsigned chunks_held(void)
{
    const QEvt *got[16];
    unsigned    n = 0U;

    for ( const QEvt *e = ao_spy_take(); NULL != e; e = ao_spy_take() )
    {
        if ( ((enum_t)e->sig == STORAGE_DATA_SIG) && (16U > n) )
        {
            got[n] = e;
            ++n;
        }
    }
    (void)got;
    return n;
}

/** @brief Close the reader, as the reader does. */
static void close_reader(void)
{
    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);

    QASM_DISPATCH(AO_Storage, &close_evt, 0U);
    settle_card();
}

TEST_CASE("a read again mounts the card again and reads on from the byte asked",
          "[storage_ao][reread]")
{
    static const QEvt read_evt = QEVT_INITIALIZER(STORAGE_READ_REQ_SIG);
    uint32_t const    off      = 1000U;

    storage_fresh();
    fake_media_set_sd_present(true);
    put_reread_file();
    ask_open("again.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    QASM_DISPATCH(AO_Storage, &read_evt, 0U);
    TEST_ASSERT_EQUAL_UINT16(REREAD_CHUNK, take_chunk()->len);

    unsigned const mounts = fake_sdmmc_mounts();
    fake_klog_reset();
    ask_reread(off, ao_spy());
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, chunks_held(), "a chunk came before the card was mounted again");
    settle_card();

    TEST_ASSERT_EQUAL_UINT_MESSAGE(mounts + 1U, fake_sdmmc_mounts(), "the card was not mounted again");
    const StorageDataEvt * const a = take_chunk();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)a->status);
    TEST_ASSERT_EQUAL_UINT16(REREAD_CHUNK, a->len);
    TEST_ASSERT_EQUAL_MEMORY(&s_reread_body[off], storage_buf(a->idx), a->len);
    const StorageDataEvt * const b = take_chunk();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)b->status);
    TEST_ASSERT_NOT_EQUAL(a->idx, b->idx);
    TEST_ASSERT_EQUAL_UINT16(REREAD_BYTES - off - REREAD_CHUNK, b->len);
    TEST_ASSERT_EQUAL_MEMORY(&s_reread_body[off + REREAD_CHUNK], storage_buf(b->idx), b->len);
    TEST_ASSERT_EQUAL_UINT(1U, log_count("is read again from 1000"));
    close_reader();
}

TEST_CASE("a buffer handed back while the card is mounted again reads nothing",
          "[storage_ao][reread]")
{
    StorageBufEvt next;

    storage_fresh();
    fake_media_set_sd_present(true);
    put_reread_file();
    ask_open("again.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    ask_reread(0U, ao_spy());
    (void)memset(&next, 0, sizeof(next));
    next.super = (QEvt)QEVT_INITIALIZER(STORAGE_NEXT_SIG);
    next.idx   = 0U;
    QASM_DISPATCH(AO_Storage, &next.super, 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, chunks_held(), "a buffer was read with the card going down");

    settle_card();
    TEST_ASSERT_EQUAL_MEMORY(s_reread_body, storage_buf(take_chunk()->idx), 64U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, chunks_held(), "the read again is two chunks, no more");
    close_reader();
}

TEST_CASE("a read again whose card will not mount again ends the read with an "
          "error, and the reader keeps its turn until it closes", "[storage_ao][reread]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    put_reread_file();
    ask_open("again.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    fake_sdmmc_set_present(false);
    ask_reread(10U, ao_spy());
    settle_card();
    fake_sdmmc_set_present(true);

    const StorageDataEvt * const d = take_chunk();
    TEST_ASSERT_NOT_EQUAL(KODE_OK, (int)d->status);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, chunks_held(), "more than the error came");

    /* The reader's close is what lets the turn go: an open before it waits
     * or is refused, and the close cannot end somebody else's file. */
    ao_spy_drain();
    make_file("next.bin", 8U);
    ask_open("/storage/next.bin");
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, take_open_status());
    close_reader();
    ao_spy_drain();
    ask_open("/storage/next.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    close_reader();
}

#if defined(__APPLE__) && !defined(F_GETPATH)
#define F_GETPATH 50   /* <sys/fcntl.h> hides it under a strict POSIX build */
#endif

/* The host's stand-in for a read the card's driver cuts short: the handle
 * under the reader's FILE is closed, so its next read fails. */
static void break_reader_of(const char *rel)
{
    char want[1024];
    char real_want[PATH_MAX];   /* realpath() writes up to PATH_MAX bytes */
    bool broke = false;

    (void)snprintf(want, sizeof(want), "%s/%s", fake_media_sd_dir(), rel);
    TEST_ASSERT_NOT_NULL(realpath(want, real_want));
    for ( int fd = 3; (1024 > fd) && !broke; ++fd )
    {
        char got[1024];
        char real_got[PATH_MAX];

#ifdef F_GETPATH
        if ( fcntl(fd, F_GETPATH, got) == -1 )
        {
            continue;
        }
#else
        char link[64];
        ssize_t n;

        (void)snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        n = readlink(link, got, sizeof(got) - 1U);
        if ( 0 > n )
        {
            continue;
        }
        got[n] = '\0';
#endif
        if ( (NULL != realpath(got, real_got)) && (0 == strcmp(real_got, real_want)) )
        {
            (void)close(fd);
            broke = true;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(broke, "the reader's handle was not found");
}

TEST_CASE("a chunk that fails stops the reading, and a read again reads on "
          "from the byte asked without telling a new card", "[storage_ao][reread]")
{
    static const QEvt read_evt = QEVT_INITIALIZER(STORAGE_READ_REQ_SIG);
    StorageBufEvt     next;
    unsigned          news = 0U;

    storage_fresh();
    fake_media_set_sd_present(true);
    put_reread_file();
    ask_open("again.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    QASM_DISPATCH(AO_Storage, &read_evt, 0U);
    const StorageDataEvt * const first = take_chunk();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)first->status);

    break_reader_of("again.bin");
    QASM_DISPATCH(AO_Storage, &read_evt, 0U);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(KODE_OK, (int)take_chunk()->status, "the broken read did not fail");

    /* A buffer handed back after the failure reads nothing. */
    (void)memset(&next, 0, sizeof(next));
    next.super = (QEvt)QEVT_INITIALIZER(STORAGE_NEXT_SIG);
    next.idx   = first->idx;
    QASM_DISPATCH(AO_Storage, &next.super, 0U);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, chunks_held(), "a chunk was read after the failure");

    ao_spy_subscribe(STORAGE_CARD_SIG);
    ask_reread(REREAD_CHUNK, ao_spy());
    settle_card();
    const StorageDataEvt *a = NULL;
    for ( const QEvt *e = ao_spy_take(); NULL != e; e = ao_spy_take() )
    {
        if ( (enum_t)e->sig == STORAGE_CARD_SIG )
        {
            ++news;
        }
        if ( ((enum_t)e->sig == STORAGE_DATA_SIG) && (NULL == a) )
        {
            a = (const StorageDataEvt *)e;
        }
    }
    QActive_unsubscribe(ao_spy(), STORAGE_CARD_SIG);
    TEST_ASSERT_NOT_NULL_MESSAGE(a, "nothing came after the read again");
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)a->status);
    TEST_ASSERT_EQUAL_UINT16(REREAD_BYTES - REREAD_CHUNK, a->len);
    TEST_ASSERT_EQUAL_MEMORY(&s_reread_body[REREAD_CHUNK], storage_buf(a->idx), a->len);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, news, "the card mounted again under the read was told as a new card");
    close_reader();
}

/**
 * @brief Ask to open @p name with a pool event, put at the front of the queue
 *        and taken from it the way the AO's own loop does.
 *
 * For an open AO_Storage holds behind a call to the card: a held request is
 * kept by its reference and served later, and ask_open()'s event is its own
 * frame's, gone by then.
 */
static void ask_open_held(const char *name)
{
    StorageOpenEvt *e = Q_NEW_X(StorageOpenEvt, 0U, STORAGE_OPEN_REQ_SIG);

    TEST_ASSERT_NOT_NULL(e);
    (void)snprintf(e->name, sizeof(e->name), "%s", name);
    e->who = ao_spy();

    QACTIVE_POST_LIFO(AO_Storage, &e->super);
    (void)qf_support_pump(AO_Storage, 1U);
}

TEST_CASE("a close after a chunk that failed mounts the card again before the "
          "next open of the card", "[storage_ao][reread]")
{
    static const QEvt read_evt = QEVT_INITIALIZER(STORAGE_READ_REQ_SIG);
    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);

    storage_fresh();
    fake_media_set_sd_present(true);
    put_reread_file();
    fake_media_put_sd_path("pack.bin", s_reread_body, 64U);
    ask_open("again.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    break_reader_of("again.bin");
    QASM_DISPATCH(AO_Storage, &read_evt, 0U);
    TEST_ASSERT_NOT_EQUAL(KODE_OK, (int)take_chunk()->status);

    unsigned const mounts = fake_sdmmc_mounts();
    fake_klog_reset();
    QASM_DISPATCH(AO_Storage, &close_evt, 0U);
    ao_spy_drain();
    ask_open_held("pack.bin");            /* held behind the remount */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, chunks_held() + ao_spy_count(), "the open went before the remount");
    settle_card();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(mounts + 1U, fake_sdmmc_mounts(), "the close did not mount the card again");
    TEST_ASSERT_EQUAL_UINT(1U, log_count("mounted again after a read failed on it"));
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());
    close_reader();
}

TEST_CASE("a read again of a file on the internal partition is refused and "
          "mounts nothing", "[storage_ao][reread]")
{
    storage_fresh();
    fake_media_set_sd_present(true);
    make_file("inside.bin", 64U);
    ask_open("/storage/inside.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    unsigned const mounts = fake_sdmmc_mounts();
    ask_reread(0U, ao_spy());
    settle_card();

    TEST_ASSERT_EQUAL_UINT(mounts, fake_sdmmc_mounts());
    TEST_ASSERT_NOT_EQUAL(KODE_OK, (int)take_chunk()->status);
    close_reader();
}

TEST_CASE("a read again asked by an AO that has no file open is refused, and "
          "the reader keeps its file", "[storage_ao][reread]")
{
    static const QEvt read_evt = QEVT_INITIALIZER(STORAGE_READ_REQ_SIG);

    storage_fresh();
    fake_media_set_sd_present(true);
    put_reread_file();
    ask_open("again.bin");
    TEST_ASSERT_EQUAL_INT(KODE_OK, take_open_status());

    qf_support_give_queue(AO_Log);
    ask_reread(0U, AO_Log);
    settle_card();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, chunks_held(), "the reader was told something");
    const QEvt *refused = NULL;
    TEST_ASSERT_EQUAL_MESSAGE(pdTRUE, xQueueReceive(AO_Log->eQueue, &refused, 0U),
                              "the asker was not told");
    TEST_ASSERT_EQUAL_INT(STORAGE_DATA_SIG, (int)refused->sig);
    QF_gc(refused);

    QASM_DISPATCH(AO_Storage, &read_evt, 0U);
    const StorageDataEvt * const d = take_chunk();
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)d->status);
    TEST_ASSERT_EQUAL_MEMORY(s_reread_body, storage_buf(d->idx), 64U);
    close_reader();
}

/* ---- An open refused for a file already open says whose ------------------- */

TEST_CASE("an open refused for a file already open says which and whose, and "
          "that it may be asked again", "[storage_ao][busy]")
{
    storage_fresh();
    hold_reader();
    fake_klog_reset();
    make_file("other.bin", 8U);
    ask_open("other.bin");

    const QEvt *e = ao_spy_take();
    while ( (NULL != e) && ((enum_t)e->sig != STORAGE_OPEN_RSP_SIG) )
    {
        e = ao_spy_take();
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the open went unanswered");
    StorageOpenRspEvt const * const r = (StorageOpenRspEvt const *)e;
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)r->status);
    TEST_ASSERT_TRUE_MESSAGE(r->busy, "the refusal does not say it is for now");
    TEST_ASSERT_EQUAL_UINT(1U, log_count("a file is already open: '/storage/held.bin', read by"));
    TEST_ASSERT_EQUAL_UINT(1U, log_count("'other.bin' refused"));

    static const QEvt close_evt = QEVT_INITIALIZER(STORAGE_CLOSE_REQ_SIG);
    QASM_DISPATCH(AO_Storage, &close_evt, 0U);
}

TEST_CASE("an open refused for an empty file is not for now", "[storage_ao][busy]")
{
    storage_fresh();
    make_file("empty.bin", 0U);
    ask_open("/storage/empty.bin");

    const QEvt *e = ao_spy_take();
    while ( (NULL != e) && ((enum_t)e->sig != STORAGE_OPEN_RSP_SIG) )
    {
        e = ao_spy_take();
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the open went unanswered");
    StorageOpenRspEvt const * const r = (StorageOpenRspEvt const *)e;
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)r->status);
    TEST_ASSERT_FALSE(r->busy);
}

/* ---- An app's files folder made for its first write ------------------------ */

/**
 * @brief Ask for "demo"'s files folder into a fresh waiter, and settle.
 * @param w The waiter to fill; its semaphore is created here.
 */
static void ask_appfiles_make(StorageWaiter *w)
{
    (void)memset(w, 0, sizeof(*w));
    w->done   = khal_sem_create();
    w->rc     = 0xFFU;
    w->medium = APPDATA_MEDIUM_NONE;

    storage_appfiles_make_wait(w, 1U, "demo");
    settle_card();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, w->ack, "AO_Storage never answered");
}

TEST_CASE("a new files folder goes to a card that took a write",
          "[storage_ao][appfiles]")
{
    StorageWaiter w;

    storage_fresh();
    fake_media_set_sd_present(true);

    ask_appfiles_make(&w);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_SD, (int)w.medium);
    TEST_ASSERT_TRUE(kdrv_sd_took_write());
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_sd_dir(), ".kode/appsfiles/demo"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));
}

TEST_CASE("a new files folder goes inside past a card that has proved nothing",
          "[storage_ao][appfiles]")
{
    StorageWaiter w;

    storage_fresh();
    card_takes_no_write();
    fake_sdmmc_fail_writes(false);

    ask_appfiles_make(&w);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_FS, (int)w.medium);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(), ".kode/appsfiles/demo"));
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_sd_dir(), ".kode"));
    kdrv_sd_unmount();
}

TEST_CASE("a files folder already there keeps its medium",
          "[storage_ao][appfiles]")
{
    StorageWaiter w;

    storage_fresh();
    card_takes_no_write();
    fake_sdmmc_fail_writes(false);
    fake_media_put_sd_path(".kode/appsfiles/demo/a.txt", "a", 1U);

    ask_appfiles_make(&w);
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_SD, (int)w.medium);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));
    kdrv_sd_unmount();
}

TEST_CASE("a files folder asked during a transfer waits for it and is made when it ends",
          "[storage_ao][appfiles][turn]")
{
    StorageWaiter w;

    storage_fresh();
    fake_media_set_sd_present(false);
    hold_reader();
    (void)memset(&w, 0, sizeof(w));
    w.done   = khal_sem_create();
    w.rc     = 0xFFU;
    w.medium = APPDATA_MEDIUM_NONE;

    storage_appfiles_make_wait(&w, 1U, "demo");
    settle_card();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, w.ack, "answered while the transfer ran");
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode/appsfiles/demo"));

    release_reader();
    settle_card();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1U, w.ack, "the held request was never served");
    TEST_ASSERT_EQUAL_INT(KODE_OK, (int)w.rc);
    TEST_ASSERT_EQUAL_INT(APPDATA_MEDIUM_FS, (int)w.medium);
    TEST_ASSERT_TRUE(fake_media_file_exists(fake_media_fs_dir(), ".kode/appsfiles/demo"));
}

TEST_CASE("a files folder asked with no waiter is refused",
          "[storage_ao][appfiles]")
{
    storage_fresh();
    storage_path_request(ao_spy(), (uint8_t)STORAGE_PATH_APPFILES, "demo");
    settle_card();

    const QEvt *e = ao_spy_take();
    while ( (NULL != e) && ((enum_t)e->sig != STORAGE_PATH_RSP_SIG) )
    {
        e = ao_spy_take();
    }
    TEST_ASSERT_NOT_NULL_MESSAGE(e, "the request went unanswered");
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, (int)((StoragePathRspEvt const *)e)->rc);
    TEST_ASSERT_FALSE(fake_media_file_exists(fake_media_fs_dir(), ".kode"));
}
