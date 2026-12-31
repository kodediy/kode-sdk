/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file test_kcompass_iron.c
 * @brief kcompass_poses_add() and kcompass_iron_fit(): the board's own field, from made-up poses and from a real Dot's.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "unity.h"

#include "kbsp_board.h"
#include "kcompass_iron.h"

#define AXES       3U
#define PI_F       3.14159265F
#define FIELD_H_MG 250.0F   /**< Madrid's field, its horizontal part. */
#define FIELD_V_MG 370.0F   /**< Its downward part.                   */
#define ONE_G_MG   1000.0F

/** @brief A board's own field, on the QMC5883P's axes. */
static const float s_iron[AXES] = { 565.0F, -614.0F, 159.0F };

/**
 * @brief Add the readings of a Dot held at rest, on the board's axes and then on each chip's.
 * @param set     The set.
 * @param heading Degrees clockwise from north.
 * @param pitch   Degrees the top is raised.
 * @param roll    Degrees the right side is lowered.
 * @param bend_mg Added to the field's x, as metal near it does.
 * @param g_mg    The size of the acceleration.
 * @return What kcompass_poses_add() answers.
 */
static bool pose(kcompass_poses_t *set, float heading, float pitch, float roll, float bend_mg, float g_mg)
{
    const float h = (heading * PI_F) / 180.0F;
    const float p = (pitch * PI_F) / 180.0F;
    const float r = (roll * PI_F) / 180.0F;
    const float x = -sinf(h) * FIELD_H_MG;
    const float n = cosf(h) * FIELD_H_MG;
    const float y = (cosf(p) * n) - (sinf(p) * FIELD_V_MG);
    const float z = (-sinf(p) * n) - (cosf(p) * FIELD_V_MG);
    const float field[AXES] = { ((cosf(r) * x) - (sinf(r) * z)) + bend_mg, y, (sinf(r) * x) + (cosf(r) * z) };
    const float up[AXES]    = { -sinf(r) * cosf(p), sinf(p), cosf(r) * cosf(p) };
    int32_t     mag[AXES];
    int32_t     acc[AXES];

    mag[KBSP_MAG_AXIS_X] = (int32_t)lroundf(((float)KBSP_MAG_SIGN_X * field[0]) + s_iron[KBSP_MAG_AXIS_X]);
    mag[KBSP_MAG_AXIS_Y] = (int32_t)lroundf(((float)KBSP_MAG_SIGN_Y * field[1]) + s_iron[KBSP_MAG_AXIS_Y]);
    mag[KBSP_MAG_AXIS_Z] = (int32_t)lroundf(((float)KBSP_MAG_SIGN_Z * field[2]) + s_iron[KBSP_MAG_AXIS_Z]);
    acc[KBSP_IMU_AXIS_X] = (int32_t)lroundf((float)KBSP_IMU_SIGN_X * up[0] * g_mg);
    acc[KBSP_IMU_AXIS_Y] = (int32_t)lroundf((float)KBSP_IMU_SIGN_Y * up[1] * g_mg);
    acc[KBSP_IMU_AXIS_Z] = (int32_t)lroundf((float)KBSP_IMU_SIGN_Z * up[2] * g_mg);
    return kcompass_poses_add(set, mag, acc);
}

/** @brief The poses of a Dot looked at in the hand: turned some 60 degrees, raised and leaned some 30. */
static void in_the_hand(kcompass_poses_t *set, float g_mg)
{
    for ( uint32_t i = 0U; 24U > i; i++ )
    {
        const float a = (float)i;

        (void)pose(set, 30.0F * sinf(a * 0.7F), 40.0F + (20.0F * sinf(a * 1.9F)), 20.0F * cosf(a * 1.3F), 0.0F, g_mg);
    }
}

/** @brief The centre is the board's within @p tol_mg on every axis. */
static void centre_is(const kcompass_iron_t *iron, float tol_mg)
{
    for ( uint32_t i = 0U; AXES > i; i++ )
    {
        TEST_ASSERT_FLOAT_WITHIN(tol_mg, s_iron[i], iron->centre_mg[i]);
    }
}

TEST_CASE("a Dot looked at in the hand says what its magnets add", "[kcompass_iron]")
{
    kcompass_poses_t set  = { 0 };
    kcompass_iron_t  iron = { 0 };

    in_the_hand(&set, ONE_G_MG);
    TEST_ASSERT_TRUE(kcompass_iron_fit(&set, &iron));
    centre_is(&iron, 6.0F);
    TEST_ASSERT_FLOAT_WITHIN(6.0F, sqrtf((FIELD_H_MG * FIELD_H_MG) + (FIELD_V_MG * FIELD_V_MG)), iron.radius_mg);
    TEST_ASSERT_TRUE(3.0F > iron.off_mg);
    TEST_ASSERT_TRUE(6.0F > iron.doubt_mg);
}

TEST_CASE("a Dot never still is judged by the field's strength alone", "[kcompass_iron]")
{
    kcompass_poses_t set  = { 0 };
    kcompass_iron_t  iron = { 0 };

    in_the_hand(&set, 2.0F * ONE_G_MG);
    TEST_ASSERT_TRUE(kcompass_iron_fit(&set, &iron));
    centre_is(&iron, 12.0F);
}

TEST_CASE("readings that metal bent are left out", "[kcompass_iron]")
{
    kcompass_poses_t set  = { 0 };
    kcompass_iron_t  iron = { 0 };

    in_the_hand(&set, ONE_G_MG);
    TEST_ASSERT_TRUE(pose(&set, 10.0F, 30.0F, 0.0F, 400.0F, ONE_G_MG));
    TEST_ASSERT_TRUE(pose(&set, 90.0F, 50.0F, 10.0F, -300.0F, ONE_G_MG));
    TEST_ASSERT_TRUE(kcompass_iron_fit(&set, &iron));
    centre_is(&iron, 10.0F);
}

TEST_CASE("a Dot turned on a table never says how much its magnets add upright", "[kcompass_iron]")
{
    kcompass_poses_t set  = { 0 };
    kcompass_iron_t  iron = { 0 };

    for ( uint32_t i = 0U; 24U > i; i++ )
    {
        (void)pose(&set, 15.0F * (float)i, 0.0F, 0.0F, 0.0F, ONE_G_MG);
    }
    if ( kcompass_iron_fit(&set, &iron) )
    {
        TEST_ASSERT_TRUE(20.0F < iron.doubt_mg);
    }
}

TEST_CASE("a set keeps what is apart, and the newest", "[kcompass_iron]")
{
    kcompass_poses_t set      = { 0 };
    kcompass_iron_t  iron     = { 0 };
    const int32_t    acc[]    = { 0, 0, 1000 };
    const int32_t    at[]     = { 100, 0, 0 };
    const int32_t    near[]   = { 100 + KCOMPASS_IRON_APART_MG - 1, 0, 0 };
    const int32_t    past[]   = { 40000, 0, 0 };

    TEST_ASSERT_TRUE(kcompass_poses_add(&set, at, acc));
    TEST_ASSERT_FALSE(kcompass_poses_add(&set, near, acc));
    TEST_ASSERT_FALSE(kcompass_poses_add(&set, past, acc));
    TEST_ASSERT_FALSE(kcompass_poses_add(NULL, at, acc));
    TEST_ASSERT_FALSE(kcompass_poses_add(&set, NULL, acc));
    TEST_ASSERT_FALSE(kcompass_poses_add(&set, at, NULL));
    TEST_ASSERT_EQUAL_UINT8(1U, set.n);
    TEST_ASSERT_FALSE(kcompass_iron_fit(&set, &iron));
    TEST_ASSERT_FALSE(kcompass_iron_fit(NULL, &iron));
    TEST_ASSERT_FALSE(kcompass_iron_fit(&set, NULL));
    for ( uint32_t i = 1U; (KCOMPASS_IRON_POSES + 2U) > i; i++ )
    {
        const int32_t field[] = { 100 + ((int32_t)i * 100), 0, 0 };

        TEST_ASSERT_TRUE(kcompass_poses_add(&set, field, acc));
    }
    TEST_ASSERT_EQUAL_UINT8(KCOMPASS_IRON_POSES, set.n);
    TEST_ASSERT_EQUAL_INT16(5000, set.pose[1].field_mg[0]);
    TEST_ASSERT_FALSE(kcompass_iron_fit(&set, &iron));   /* all on one line */
}

/** @brief A real Dot turned by hand for 16 s: the field at 3750 counts a gauss, the acceleration at 4096 a g. */
static const int16_t s_turned[][6] = {
    { 3862, -3352, 836, 740, -4196, 995 },      { 3881, -3277, 886, 307, -4455, 825 },
    { 3817, -3093, 1285, 2125, -4239, 916 },    { 3037, -3596, 1777, 295, -3516, -1897 },
    { 1890, -3873, 1832, -1919, -2120, -1591 }, { 1012, -3798, 1302, -4048, -954, -1357 },
    { 746, -3690, 711, -4068, -45, -493 },      { 933, -3828, 173, -4447, -424, 500 },
    { 1556, -4053, -156, -3524, -1021, 826 },   { 2670, -4200, 70, -2861, -3891, 64 },
    { 3742, -3562, 653, 392, -3839, -355 },     { 4121, -2692, 806, 1706, -3506, -26 },
    { 4087, -1878, 732, 3065, -2725, 1436 },    { 3911, -1455, 856, 3743, -2223, 1789 },
    { 3585, -1631, 1762, 5001, -731, 927 },     { 2895, -3011, 2317, 1483, -1790, -1897 },
    { 1563, -3768, 1798, -1989, -1399, -3420 }, { 348, -3086, 1008, -2361, 1795, -2019 },
    { 195, -2576, 1243, -761, 2574, -3132 },    { 56, -2141, 666, 1219, 2685, -2393 },
    { 168, -2058, 670, 2108, 2076, -1286 },     { 303, -1916, 1263, 3414, 2680, 599 },
    { 915, -1121, 1638, 2970, 2130, 314 },      { 1822, -375, 688, 2895, 1520, 1854 },
    { 2122, -393, -34, 2372, 1212, 3207 },      { 2257, -1443, -1217, 677, 2409, 3481 },
    { 2100, -2220, -1392, -440, 2805, 3497 },   { 3247, -2175, -1032, 985, 1018, 3292 },
    { 3877, -2028, -136, 2644, -578, 4787 },    { 3802, -2568, 1604, 1840, -3100, 339 },
    { 1638, -3626, 1967, -1542, -841, -2487 },  { 367, -2883, 1313, -1530, 2351, -2316 },
    { 285, -1578, 76, 501, 3981, -1933 },       { 502, -1293, -309, 528, 3983, -687 },
    { -56, -1788, -15, 2353, 4209, -2711 },     { 341, -1522, 1175, 3144, 1839, -1407 },
    { 1721, -408, 243, 3744, -848, 2934 },      { 2520, -1770, -1322, -519, 2307, 3761 },
    { 4057, -1867, 576, 3068, -1887, 1739 },    { 1252, -3468, 1936, 392, 559, -4193 },
};

TEST_CASE("a real Dot turned by hand: its magnets, by an ellipsoid through all of its readings", "[kcompass_iron]")
{
    kcompass_poses_t set  = { 0 };
    kcompass_iron_t  iron = { 0 };

    for ( uint32_t k = 0U; (sizeof(s_turned) / sizeof(s_turned[0])) > k; k++ )
    {
        int32_t mag[AXES];
        int32_t acc[AXES];

        for ( uint32_t i = 0U; AXES > i; i++ )
        {
            mag[i] = ((int32_t)s_turned[k][i] * 1000) / 3750;
            acc[i] = ((int32_t)s_turned[k][i + AXES] * 1000) / 4096;
        }
        (void)kcompass_poses_add(&set, mag, acc);
    }
    TEST_ASSERT_TRUE(kcompass_iron_fit(&set, &iron));
    centre_is(&iron, 15.0F);
    TEST_ASSERT_FLOAT_WITHIN(20.0F, 535.0F, iron.radius_mg);
    TEST_ASSERT_TRUE(20.0F > iron.doubt_mg);
}
