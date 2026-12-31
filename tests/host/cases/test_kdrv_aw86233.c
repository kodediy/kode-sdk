/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kdrv_aw86233.c
 * @brief The haptic driver, checked by what it says on the bus.
 */
#include <stdlib.h>
#include <string.h>
#include "unity.h"
#include "Mockkhal_i2c.h"
#include "fakes.h"
#include "kbsp.h"
#include "kdrv_aw86233.h"

#define REG_RSTCFG   0x00U
#define REG_SYSST    0x01U
#define REG_PLAYCFG2 0x07U
#define REG_PLAYCFG3 0x08U
#define REG_PLAYCFG4 0x09U
#define REG_RTPDATA  0x32U
#define REG_GLBRD5   0x3FU
#define REG_SYSCTRL2 0x46U
#define REG_VBATCTRL 0x4EU
#define REG_DETCFG1  0x4FU
#define REG_CHIPID_H 0x57U
#define REG_CHIPID_L 0x69U

#define GLB_STANDBY  0x00U
#define GLB_RTP      0x08U

/**
 * @brief Was @p needle in any line klog captured since the last reset?
 *
 * The refusals below are the whole of what the driver says about a part it
 * will not drive, so the line is the assertion: a create that returned
 * KODE_IO_ERROR having said nothing leaves an operator with a silent motor
 * and no reason for it.
 *
 * @param needle A fragment of the line.
 * @return true when some captured line carries it.
 */
static bool logged(const char *needle)
{
    for ( unsigned i = 0U; fake_klog_count() > i; ++i )
    {
        const char * const l = fake_klog_line(i);

        if ( (NULL != l) && (strstr(l, needle) != NULL) )
        {
            return true;
        }
    }
    return false;
}

static uint8_t s_regs[256];
static bool    s_acks = true;
static bool    s_go_takes = true;    /* does GO move GLB_STATE to RTP?   */
static size_t  s_fifo_bytes;         /* what landed on RTPDATA */
static uint8_t s_fifo_last[64];
static unsigned s_resets;

static kode_status_t on_read(khal_i2c_dev_t dev, uint8_t reg, uint8_t *buf, size_t len, int calls)
{
    (void)dev; (void)calls;
    if ( !s_acks ) { return KODE_ERROR; }
    (void)memcpy(buf, &s_regs[reg], len);
    return KODE_OK;
}
static kode_status_t on_write(khal_i2c_dev_t dev, uint8_t reg, uint8_t val, int calls)
{
    (void)dev; (void)calls;
    if ( !s_acks ) { return KODE_ERROR; }
    if ( (REG_RSTCFG == reg) && (0xAAU == val) ) { s_resets++; return KODE_OK; }
    s_regs[reg] = val;
    /* The chip's own state machine, as far as the driver reads it: GO puts
     * it in RTP, STOP puts it back. */
    if ( REG_PLAYCFG4 == reg )
    {
        if ( ((val & 0x01U) != 0U) && s_go_takes ) { s_regs[REG_GLBRD5] = GLB_RTP; }
        if ( (val & 0x02U) != 0U ) { s_regs[REG_GLBRD5] = GLB_STANDBY; }
    }
    return KODE_OK;
}
static kode_status_t on_write_regs(khal_i2c_dev_t dev, uint8_t reg, const uint8_t *buf, size_t len, int calls)
{
    (void)dev; (void)calls;
    if ( !s_acks ) { return KODE_ERROR; }
    TEST_ASSERT_EQUAL_HEX8(REG_RTPDATA, reg);
    TEST_ASSERT_TRUE(64U >= len);
    (void)memcpy(s_fifo_last, buf, len);
    s_fifo_bytes += len;
    return KODE_OK;
}
static void bus_up(bool present)
{
    Mockkhal_i2c_Init();
    khal_i2c_init_IgnoreAndReturn(KODE_OK);
    khal_i2c_probe_IgnoreAndReturn(present);
    khal_i2c_add_IgnoreAndReturn(KODE_OK);
    khal_i2c_read_reg_StubWithCallback(&on_read);
    khal_i2c_write_reg_StubWithCallback(&on_write);
    khal_i2c_write_regs_StubWithCallback(&on_write_regs);
    (void)memset(s_regs, 0, sizeof(s_regs));
    s_regs[REG_CHIPID_H] = 0x23U;    /* an AW86233: 0x2330 */
    s_regs[REG_CHIPID_L] = 0x30U;
    s_regs[REG_PLAYCFG2] = 0x80U;    /* the reset defaults that matter */
    s_regs[REG_SYSST]    = 0x10U;    /* FF_AES: the FIFO starts empty   */
    s_acks = present; s_go_takes = true; s_fifo_bytes = 0U; s_resets = 0U;
}

TEST_CASE("no ACK at 0x5A is absent, not an error worth a boot", "[kdrv_aw86233]")
{
    bus_up(false);
    TEST_ASSERT_EQUAL_INT(KODE_IO_ERROR, kdrv_aw86233_create());
    TEST_ASSERT_FALSE(kdrv_aw86233_present());
}

/* 0x5A is also where supplier B's touch controller answers, so an ACK there
 * proves nothing: CHIPID does. The family byte decides, because the three
 * AW8623X members share the map; anything else is refused and never driven. */
TEST_CASE("something else answering at 0x5A is refused by its CHIPID", "[kdrv_aw86233]")
{
    bus_up(true);
    s_regs[REG_CHIPID_H] = 0x00U;
    s_regs[REG_CHIPID_L] = 0x00U;
    TEST_ASSERT_EQUAL_INT(KODE_IO_ERROR, kdrv_aw86233_create());
    TEST_ASSERT_FALSE(kdrv_aw86233_present());
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, s_resets, "a part that is not ours is not reset");
    TEST_ASSERT_TRUE(logged("not an AW8623X"));

    bus_up(true);
    s_regs[REG_CHIPID_L] = 0x50U;    /* an AW86235: same family, same map */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_create());
    TEST_ASSERT_TRUE(kdrv_aw86233_present());
}

/* The run write is not skipped and then undone for nothing: it is what proves
 * the chip leaves standby at all, and bringing a part up only to find at the
 * first buzz that it never drives is a fault reported in the wrong place. So
 * create() runs it, and then parks the driver stage - which is where a board
 * nobody has asked to buzz belongs. The address is the AW8623X's, 0x46: the
 * AW8622X's 0x44 is a register this part does not have, and a driver writing
 * there is acknowledged and ignored. */
TEST_CASE("create proves the chip can run at 12 kHz and then rests it in standby", "[kdrv_aw86233]")
{
    int32_t v = 0;

    bus_up(true);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_create());
    TEST_ASSERT_TRUE(kdrv_aw86233_present());
    TEST_ASSERT_EQUAL_UINT(1U, s_resets);
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x42U, s_regs[REG_SYSCTRL2],
                                   "standby set, WAVDAT_MODE 10 (12 kHz), at 0x46");
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x00U, s_regs[0x44U],
                                   "nothing was written where the AW8622X keeps SYSCTRL2");
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_get(KDRV_AW_CHIPID_FIELD, &v));
    TEST_ASSERT_EQUAL_HEX16(0x2330U, v);
}

/* Standby is the driver stage sleeping, not the chip: I2C stays alive and
 * every register keeps its value. Bit 6 is the owner's; the rate under it is
 * whoever last wrote it, and a rest must not put create()'s own choice back. */
TEST_CASE("standby moves bit 6 and leaves the rate a user chose", "[kdrv_aw86233]")
{
    int32_t v = 0;

    bus_up(true); (void)kdrv_aw86233_create();

    /* A rate that is not the one create() wrote, so a standby that rewrote the
     * whole byte would be visible rather than a coincidence. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_set(KDRV_AW_SYSCTRL2, 0x43));

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_standby(false));
    TEST_ASSERT_EQUAL_HEX8(0x03U, s_regs[REG_SYSCTRL2]);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_standby(true));
    TEST_ASSERT_EQUAL_HEX8(0x43U, s_regs[REG_SYSCTRL2]);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_get(KDRV_AW_STANDBY, &v));
    TEST_ASSERT_EQUAL_INT(1, v);
}

/* Without it 100 per cent is the rating on one cell voltage only, and over it on
 * a full cell. 3.3 V is what the gain's scale is worked out from. */
TEST_CASE("create has the chip correct for the supply, against 3.3 V", "[kdrv_aw86233]")
{
    bus_up(true);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_create());
    TEST_ASSERT_EQUAL_HEX8(0x40U, s_regs[REG_VBATCTRL]);
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0x00U, s_regs[REG_DETCFG1] & 0x70U, "VBAT_REF 000 is 3.3 V");
}

TEST_CASE("standby is refused when there is no chip", "[kdrv_aw86233]")
{
    bus_up(false);
    TEST_ASSERT_EQUAL_INT(KODE_IO_ERROR, kdrv_aw86233_create());
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_aw86233_standby(true));
}

/* The register byte is reported rather than recomputed by the caller: the
 * percentage a caller asks for does not survive the round trip through
 * PLAYCFG2 - it is scaled to the rating and truncates - so a
 * log line or a production record that quotes the request is quoting a number
 * the chip never saw. */
TEST_CASE("rtp_begin clamps the gain at the LRA's rating, reports the byte it wrote "
          "and issues GO in RTP mode", "[kdrv_aw86233]")
{
    uint8_t reg = 0U;
    int32_t v   = 0;

    bus_up(true); (void)kdrv_aw86233_create();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_begin(100U, 0U, &reg));
    TEST_ASSERT_EQUAL_HEX8(99U, s_regs[REG_PLAYCFG2]);   /* 2.53 V of 3.3 V */
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(99U, reg,
                                   "it reported the gain that was asked for, not "
                                   "the one the motor got");
    TEST_ASSERT_EQUAL_HEX8(0x01U, s_regs[REG_PLAYCFG3] & 0x03U);
    TEST_ASSERT_EQUAL_HEX8(0x01U, s_regs[REG_PLAYCFG4]);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_get(KDRV_AW_GLB_STATE, &v));
    TEST_ASSERT_EQUAL_INT(GLB_RTP, v);

    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_begin(50U, 0U, &reg));
    TEST_ASSERT_EQUAL_HEX8(49U, s_regs[REG_PLAYCFG2]);
    TEST_ASSERT_EQUAL_HEX8(49U, reg);

    /* Over the ceiling is not granted. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_begin(200U, 0U, &reg));
    TEST_ASSERT_EQUAL_HEX8(99U, reg);

    /* The out-parameter is an offer, not an obligation. */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_begin(25U, 0U, NULL));
    TEST_ASSERT_EQUAL_HEX8(24U, s_regs[REG_PLAYCFG2]);
}

/* BRK_EN is on from a reset and shares its register with the play mode: a
 * driver that writes the mode alone turns the brake off. */
TEST_CASE("the chip's own brake is on for a buzz that asks for it and off for one "
          "that does not", "[kdrv_aw86233]")
{
    bus_up(true); (void)kdrv_aw86233_create();
    TEST_ASSERT_EQUAL_HEX8(0x5AU, s_regs[0x19U]);
    TEST_ASSERT_EQUAL_HEX8(0x06U, s_regs[0x50U]);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_begin(100U, 100U, NULL));
    TEST_ASSERT_EQUAL_HEX8(0x05U, s_regs[REG_PLAYCFG3]);
    TEST_ASSERT_EQUAL_HEX8(8U, s_regs[0x1BU]);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_begin(100U, 33U, NULL));
    TEST_ASSERT_EQUAL_HEX8(0x05U, s_regs[REG_PLAYCFG3]);
    TEST_ASSERT_EQUAL_HEX8(3U, s_regs[0x1BU]);
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_begin(100U, 0U, NULL));
    TEST_ASSERT_EQUAL_HEX8(0x01U, s_regs[REG_PLAYCFG3]);
}

/** @brief The most samples of a push a case looks at. */
#define PUSH_MAX 1024U

TEST_CASE("a push is whole half cycles, and its stop pushes the other way for two "
          "fifths of it, four half cycles at most", "[kdrv_aw86233]")
{
    /* Asked for in ms; the half cycles it becomes; where it stops; its whole length. */
    static const struct { uint32_t ms; uint32_t halves; uint32_t push; uint32_t len; } CASES[] = {
        { 1U,  1U,  26U,  52U },     /* never none                          */
        { 6U,  3U,  77U,  128U },    /* "tick": 3 and 1.2                   */
        { 12U, 6U,  154U, 230U },    /* "click": 6 and 2.4                  */
        { 21U, 10U, 256U, 358U },    /* 10 and 4                            */
        { 40U, 19U, 486U, 588U },    /* 19 and still 4                      */
    };
    int8_t whole[PUSH_MAX];
    int8_t part[PUSH_MAX];

    for ( size_t c = 0U; c < (sizeof(CASES) / sizeof(CASES[0])); ++c )
    {
        kode_haptic_step_t const step = { (uint16_t)CASES[c].ms, 100U, 100U };
        uint32_t       phase = 0U;
        size_t         at    = 0U;

        TEST_ASSERT_EQUAL_UINT32(CASES[c].len, kdrv_aw86233_steps_len(&step, 1U));
        kdrv_aw86233_steps_fill(whole, PUSH_MAX, 0U, &step, 1U, 100U);
        kdrv_aw86233_sine_fill(part, PUSH_MAX, &phase);
        TEST_ASSERT_EQUAL_INT8_ARRAY(part, whole, CASES[c].push);
        for ( uint32_t i = CASES[c].push; CASES[c].len > i; ++i )
        {
            /* Never with the sine, never harder than it, and no step where they meet. */
            TEST_ASSERT_TRUE(((int32_t)whole[i] * part[i]) <= 0);
            TEST_ASSERT_TRUE(abs(whole[i]) <= abs(part[i]));
        }
        TEST_ASSERT_INT_WITHIN(16, 0, whole[CASES[c].push]);
        for ( uint32_t i = CASES[c].len; PUSH_MAX > i; ++i )
        {
            TEST_ASSERT_EQUAL_INT8(0, whole[i]);
        }
        /* The same in bursts as in one piece. */
        for ( at = 0U; PUSH_MAX > at; at += KDRV_AW_BURST )
        {
            kdrv_aw86233_steps_fill(&part[at], KDRV_AW_BURST, (uint32_t)at, &step, 1U, 100U);
        }
        TEST_ASSERT_EQUAL_INT8_ARRAY(whole, part, PUSH_MAX);
    }
    TEST_ASSERT_EQUAL_UINT32(0U, kdrv_aw86233_steps_len(NULL, 1U));
    kdrv_aw86233_steps_fill(NULL, 1U, 0U, NULL, 1U, 100U);
}

TEST_CASE("steps with no silence between them are one sine that changes strength, and the "
          "brake is that of the last", "[kdrv_aw86233]")
{
    static const kode_haptic_step_t grows[] = {
        { 10U, 25U, 0U }, { 10U, 50U, 0U }, { 10U, 100U, 0U }, { 20U, 0U, 0U }, { 10U, 100U, 0U }
    };
    static const kode_haptic_step_t braked[] = { { 10U, 50U, 0U }, { 32U, 100U, 50U }, { 10U, 0U, 0U } };
    int8_t   sine[PUSH_MAX];
    int8_t   got[PUSH_MAX];
    uint32_t phase = 0U;

    kdrv_aw86233_sine_fill(sine, PUSH_MAX, &phase);
    kdrv_aw86233_steps_fill(got, PUSH_MAX, 0U, grows, 5U, 100U);
    TEST_ASSERT_EQUAL_UINT32(720U, kdrv_aw86233_steps_len(grows, 5U));
    for ( uint32_t i = 0U; PUSH_MAX > i; ++i )
    {
        int32_t want = 0;

        if ( 360U > i )
        {
            want = ((int32_t)sine[i] * (int32_t)grows[i / 120U].strength) / 100;
        }
        else if ( (600U <= i) && (720U > i) )
        {
            want = sine[i - 600U];   /* After a silence it starts over. */
        }
        else
        {
            /* Silence. */
        }
        TEST_ASSERT_EQUAL_INT8(want, got[i]);
    }

    /* 42 ms are 20 half cycles, 511 samples; the stop is 4 of them, half as strong. */
    kdrv_aw86233_steps_fill(got, PUSH_MAX, 0U, braked, 3U, 100U);
    for ( uint32_t i = 511U; 613U > i; ++i )
    {
        TEST_ASSERT_EQUAL_INT8(-(int32_t)sine[i] / 2, got[i]);
    }
    TEST_ASSERT_EQUAL_INT8(0, got[613]);
    TEST_ASSERT_EQUAL_UINT32(0U, kdrv_aw86233_steps_gap(braked, 3U, 0U));
    TEST_ASSERT_EQUAL_UINT32(10U, kdrv_aw86233_steps_gap(braked, 3U, 1U));
    TEST_ASSERT_EQUAL_UINT32(0U, kdrv_aw86233_steps_gap(braked, 3U, 3U));
}

TEST_CASE("a brake never needs more silence than the header says, and the longest vibration "
          "there is counts right", "[kdrv_aw86233]")
{
    kode_haptic_step_t most[UINT8_MAX];
    uint32_t           worst = 0U;

    for ( uint16_t ms = 1U; 2000U >= ms; ++ms )
    {
        kode_haptic_step_t const step = { ms, 100U, 1U };
        uint32_t const           gap  = kdrv_aw86233_steps_gap(&step, 1U, 0U);

        if ( worst < gap )
        {
            worst = gap;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(10U, worst);
    for ( size_t i = 0U; 32U > i; ++i )
    {
        most[i] = (kode_haptic_step_t){ UINT16_MAX, 100U, 100U };
    }
    TEST_ASSERT_UINT32_WITHIN(120U, 32U * KDRV_AW_SAMPLES(65535U), kdrv_aw86233_steps_len(most, 32U));
}

/* The datasheet's playback sequence checks GLB_STATE after GO, and so does the
 * driver: a chip that acknowledges GO and stays in standby is exactly how a
 * parked driver stage - or the wrong register map - fails, and a buzz nobody
 * can feel is worth a reported error. */
TEST_CASE("a GO the chip does not act on is reported, not fed", "[kdrv_aw86233]")
{
    uint8_t reg = 0xEEU;

    bus_up(true); (void)kdrv_aw86233_create();
    s_go_takes = false;
    TEST_ASSERT_EQUAL_INT(KODE_IO_ERROR, kdrv_aw86233_rtp_begin(50U, 0U, &reg));
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0xEEU, reg, "nothing is reported for a buzz that did not start");
    TEST_ASSERT_TRUE(logged("did not enter RTP"));
}

TEST_CASE("feed writes at most 64 bytes and nothing while the FIFO is almost full", "[kdrv_aw86233]")
{
    int8_t pcm[100]; size_t acc = 99U;
    bus_up(true); (void)kdrv_aw86233_create();
    (void)memset(pcm, 7, sizeof(pcm));
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_feed(pcm, 100U, &acc));
    TEST_ASSERT_EQUAL_UINT(64U, acc);
    TEST_ASSERT_EQUAL_UINT(64U, s_fifo_bytes);
    s_regs[REG_SYSST] = 0x08U;   /* FF_AFS */
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_feed(pcm, 100U, &acc));
    TEST_ASSERT_EQUAL_UINT(0U, acc);
    TEST_ASSERT_EQUAL_UINT(64U, s_fifo_bytes);
    s_regs[REG_SYSST] = 0x00U;
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_feed(pcm, 10U, &acc));
    TEST_ASSERT_EQUAL_UINT(10U, acc);
}

TEST_CASE("rtp_end is STOP", "[kdrv_aw86233]")
{
    bus_up(true); (void)kdrv_aw86233_create();
    TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_rtp_end());
    TEST_ASSERT_EQUAL_HEX8(0x02U, s_regs[REG_PLAYCFG4]);
}

TEST_CASE("the sine is continuous across bursts and peaks at a sample's full scale", "[kdrv_aw86233]")
{
    int8_t a[64], b[64], whole[128]; uint32_t ph = 0U, ph2 = 0U; int8_t peak = 0;
    kdrv_aw86233_sine_fill(a, 64U, &ph);
    kdrv_aw86233_sine_fill(b, 64U, &ph);
    kdrv_aw86233_sine_fill(whole, 128U, &ph2);
    TEST_ASSERT_EQUAL_INT8_ARRAY(whole, a, 64);
    TEST_ASSERT_EQUAL_INT8_ARRAY(&whole[64], b, 64);
    for ( unsigned i = 0U; 128U > i; ++i ) { if ( whole[i] > peak ) { peak = whole[i]; } }
    TEST_ASSERT_INT_WITHIN(1, 127, peak);
}

TEST_CASE("playing_ms is the chip's clock, not the bus's", "[kdrv_aw86233]")
{
    TEST_ASSERT_EQUAL_UINT32(200U, kdrv_aw86233_playing_ms(2400U));
    TEST_ASSERT_EQUAL_UINT32(1U, kdrv_aw86233_playing_ms(1U));
    TEST_ASSERT_EQUAL_UINT32(0U, kdrv_aw86233_playing_ms(0U));
}

TEST_CASE("every field has a name and the identity is read-only", "[kdrv_aw86233]")
{
    kdrv_aw86233_field_t f;
    for ( uint32_t i = 0U; (uint32_t)KDRV_AW_FIELD_MAX > i; ++i )
    {
        const kdrv_aw86233_field_info_t *info = kdrv_aw86233_field_info((kdrv_aw86233_field_t)i);
        TEST_ASSERT_NOT_NULL(info);
        TEST_ASSERT_EQUAL_INT(KODE_OK, kdrv_aw86233_field_by_name(info->name, &f));
        TEST_ASSERT_EQUAL_UINT(i, (uint32_t)f);
    }
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_aw86233_set(KDRV_AW_CHIPID_FIELD, 1));
    TEST_ASSERT_EQUAL_INT(KODE_DENIED, kdrv_aw86233_set(KDRV_AW_GLB_STATE, 8));
}
