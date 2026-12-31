/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kcompass_iron.c
 * @brief kcompass_poses_add() and kcompass_iron_fit(): see kcompass_iron.h.
 */
#include "kcompass_iron.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kbsp_board.h"

/** @brief Axes of a vector. */
#define AXES KDRV_QMC5883P_AXES

/** @brief The unknowns: the centre, one more for the radius and the field along gravity. */
#define UNKNOWNS (AXES + 2U)

/** @brief The unknown that goes with the radius: (r^2 - |c|^2) / 2. */
#define U_RADIUS AXES

/** @brief The unknown that is the field along gravity. */
#define U_ALONG (AXES + 1U)

/** @brief Columns of the system: the unknowns, the right-hand side and the inverse. */
#define COLS (UNKNOWNS + 1U + UNKNOWNS)

/** @brief The unit the system is worked in, mG: about the Earth's field, so every term is near 1. */
#define UNIT_MG 450.0F

/** @brief The least pivot the system is solved with. */
#define PIVOT_MIN 1.0e-5F

/** @brief How many times it is worked out, leaving out each time what the last one shows to be far. */
#define PASSES 3U

/** @brief A reading this many times the rms off is left out. */
#define FAR_RMS 2.5F

/** @brief One nearer than this is never left out, mG. */
#define FAR_MIN_MG 25.0F

/** @brief The least and the most acceleration, mg, of a Dot still enough to say which way is up. */
#define STILL_MIN_MG 900.0F
#define STILL_MAX_MG 1100.0F

/** @brief A solved system. */
typedef struct {
    float x[UNKNOWNS];  /**< The answer; the centre is about @c mean, in UNIT_MG. */
    float mean[AXES];   /**< The mean of the readings, mG.                        */
    float off_mg;       /**< The rms of the lengths, mG.                          */
    float along_mg;     /**< The rms of the parts along gravity, mG.              */
    float doubt_mg;     /**< The centre's standard error, mG.                     */
} iron_pass_t;

/** @brief The length of a vector. */
static float vec_len(const float v[AXES])
{
    return sqrtf((v[0] * v[0]) + (v[1] * v[1]) + (v[2] * v[2]));
}

/**
 * @brief Which way is up, on the QMC5883P's axes.
 * @param p The reading.
 * @param[out] up A vector of length 1; written on true only.
 * @return false while the Dot moves too much to say.
 */
static bool pose_up(const kcompass_pose_t *p, float up[AXES])
{
    const float board[AXES] = {
        (float)KBSP_IMU_SIGN_X * (float)p->accel_mg[KBSP_IMU_AXIS_X],
        (float)KBSP_IMU_SIGN_Y * (float)p->accel_mg[KBSP_IMU_AXIS_Y],
        (float)KBSP_IMU_SIGN_Z * (float)p->accel_mg[KBSP_IMU_AXIS_Z]
    };
    const float g     = vec_len(board);
    const bool  still = (STILL_MIN_MG <= g) && (STILL_MAX_MG >= g);

    if ( still )
    {
        up[KBSP_MAG_AXIS_X] = ((float)KBSP_MAG_SIGN_X * board[0]) / g;
        up[KBSP_MAG_AXIS_Y] = ((float)KBSP_MAG_SIGN_Y * board[1]) / g;
        up[KBSP_MAG_AXIS_Z] = ((float)KBSP_MAG_SIGN_Z * board[2]) / g;
    }
    return still;
}

/**
 * @brief Solve the system in place, and invert it, by Gauss with pivoting.
 * @param a One row per unknown: the matrix, the right-hand side and the identity.
 * @return false when a pivot is below PIVOT_MIN.
 */
static bool iron_solve(float a[UNKNOWNS][COLS])
{
    bool ok = true;

    for ( uint32_t i = 0U; ok && (UNKNOWNS > i); i++ )
    {
        uint32_t pivot = i;

        for ( uint32_t r = i + 1U; UNKNOWNS > r; r++ )
        {
            if ( fabsf(a[r][i]) > fabsf(a[pivot][i]) )
            {
                pivot = r;
            }
        }
        if ( PIVOT_MIN > fabsf(a[pivot][i]) )
        {
            ok = false;
        }
        else
        {
            const float lead = a[pivot][i];

            for ( uint32_t c = 0U; COLS > c; c++ )
            {
                const float swap = a[pivot][c] / lead;

                a[pivot][c] = a[i][c];
                a[i][c]     = swap;
            }
            for ( uint32_t r = 0U; UNKNOWNS > r; r++ )
            {
                if ( r != i )
                {
                    const float by = a[r][i];

                    for ( uint32_t c = 0U; COLS > c; c++ )
                    {
                        a[r][c] -= by * a[i][c];
                    }
                }
            }
        }
    }
    return ok;
}

/**
 * @brief One reading's two equations, about the mean and in UNIT_MG.
 *
 * On the sphere, |u - c|^2 = r^2 is u.c + (r^2 - |c|^2)/2 = |u|^2/2; along
 * gravity, (u - c).up = d is up.c + d = u.up. Both are linear in the unknowns.
 *
 * @param p    The reading.
 * @param mean The mean of the readings, mG.
 * @param[out] row  The two rows; the right-hand side is each one's last.
 * @return true when the second stands: the Dot was still enough.
 */
static bool iron_rows(const kcompass_pose_t *p, const float mean[AXES], float row[2][UNKNOWNS + 1U])
{
    float up[AXES] = { 0.0F, 0.0F, 0.0F };
    float u[AXES];
    bool  still = pose_up(p, up);

    for ( uint32_t i = 0U; AXES > i; i++ )
    {
        u[i]      = ((float)p->field_mg[i] - mean[i]) / UNIT_MG;
        row[0][i] = u[i];
        row[1][i] = up[i];
    }
    row[0][U_RADIUS] = 1.0F;
    row[0][U_ALONG]  = 0.0F;
    row[0][UNKNOWNS] = ((u[0] * u[0]) + (u[1] * u[1]) + (u[2] * u[2])) / 2.0F;
    row[1][U_RADIUS] = 0.0F;
    row[1][U_ALONG]  = 1.0F;
    row[1][UNKNOWNS] = (u[0] * up[0]) + (u[1] * up[1]) + (u[2] * up[2]);
    return still;
}

/** @brief How far one equation is from a pass's answer, mG. */
static float iron_miss(const iron_pass_t *of, const float row[UNKNOWNS + 1U])
{
    float miss = -row[UNKNOWNS];

    for ( uint32_t i = 0U; UNKNOWNS > i; i++ )
    {
        miss += row[i] * of->x[i];
    }
    return fabsf(miss) * UNIT_MG;
}

/** @brief The most an equation may be off and still count, for an rms of @p rms_mg. */
static float iron_far(float rms_mg)
{
    float far = FAR_RMS * rms_mg;

    if ( FAR_MIN_MG > far )
    {
        far = FAR_MIN_MG;
    }
    return far;
}

/**
 * @brief Which of a reading's equations count against the last pass.
 * @param last The last pass; NULL when this is the first.
 * @param p    The reading.
 * @param mean This pass's mean, mG.
 * @param[out] row The two rows, about @p mean.
 * @param[out] use Whether each counts.
 */
static void iron_use(const iron_pass_t *last, const kcompass_pose_t *p, const float mean[AXES],
                     float row[2][UNKNOWNS + 1U], bool use[2])
{
    use[0] = true;
    use[1] = iron_rows(p, mean, row);
    if ( NULL != last )
    {
        use[0] = iron_miss(last, row[0]) <= iron_far(last->off_mg);
        use[1] = use[1] && (iron_miss(last, row[1]) <= iron_far(last->along_mg));
    }
}

/**
 * @brief Work the unknowns out of the readings that agree with the last pass.
 * @param set  The readings.
 * @param last The last pass; NULL when this is the first, and all count.
 * @param[out] out Written on true only, and never @p last itself.
 * @return false when they give no answer.
 */
static bool iron_pass(const kcompass_poses_t *set, const iron_pass_t *last, iron_pass_t *out)
{
    float       a[UNKNOWNS][COLS];
    uint32_t    used[2] = { 0U, 0U };
    float       row[2][UNKNOWNS + 1U];
    bool        use[2];
    iron_pass_t got;
    bool        ok;

    (void)memset(a, 0, sizeof(a));
    (void)memset(&got, 0, sizeof(got));
    for ( uint32_t k = 0U; set->n > k; k++ )
    {
        for ( uint32_t i = 0U; AXES > i; i++ )
        {
            got.mean[i] += (float)set->pose[k].field_mg[i] / (float)set->n;
        }
    }
    for ( uint32_t k = 0U; set->n > k; k++ )
    {
        iron_use(last, &set->pose[k], got.mean, row, use);
        for ( uint32_t e = 0U; 2U > e; e++ )
        {
            if ( use[e] )
            {
                used[e] += 1U;
                for ( uint32_t i = 0U; UNKNOWNS > i; i++ )
                {
                    for ( uint32_t j = 0U; (UNKNOWNS + 1U) > j; j++ )
                    {
                        a[i][j] += row[e][i] * row[e][j];
                    }
                }
            }
        }
    }
    if ( 0U == used[1] )
    {
        a[U_ALONG][U_ALONG] = 1.0F;   /* Never still: only the sphere speaks. */
    }
    for ( uint32_t i = 0U; UNKNOWNS > i; i++ )
    {
        a[i][UNKNOWNS + 1U + i] = 1.0F;
    }
    ok = (KCOMPASS_IRON_POSES_MIN <= used[0]) && iron_solve(a);
    if ( ok )
    {
        uint32_t spare = used[0] + used[1];
        float    miss2[2] = { 0.0F, 0.0F };
        float    trace    = 0.0F;

        for ( uint32_t i = 0U; UNKNOWNS > i; i++ )
        {
            got.x[i] = a[i][UNKNOWNS];
        }
        for ( uint32_t i = 0U; AXES > i; i++ )
        {
            trace += a[i][UNKNOWNS + 1U + i];
        }
        for ( uint32_t k = 0U; set->n > k; k++ )
        {
            iron_use(last, &set->pose[k], got.mean, row, use);
            for ( uint32_t e = 0U; 2U > e; e++ )
            {
                if ( use[e] )
                {
                    const float miss = iron_miss(&got, row[e]);

                    miss2[e] += miss * miss;
                }
            }
        }
        got.off_mg = sqrtf(miss2[0] / (float)used[0]);
        if ( 0U < used[1] )
        {
            got.along_mg = sqrtf(miss2[1] / (float)used[1]);
        }
        /* KCOMPASS_IRON_POSES_MIN is above UNKNOWNS, so there is always one to spare. */
        spare        -= UNKNOWNS;
        got.doubt_mg  = sqrtf(((miss2[0] + miss2[1]) / (float)spare) * trace);
        *out          = got;
    }
    return ok;
}

_Static_assert(KCOMPASS_IRON_POSES_MIN > UNKNOWNS, "more readings than unknowns");
_Static_assert(KCOMPASS_IRON_POSES <= UINT8_MAX, "a set's counts are bytes");

bool kcompass_poses_add(kcompass_poses_t *set, const int32_t field_mg[KDRV_QMC5883P_AXES],
                        const int32_t accel_mg[KDRV_QMC5883P_AXES])
{
    bool keep = (NULL != set) && (NULL != field_mg) && (NULL != accel_mg);

    for ( uint32_t i = 0U; keep && (AXES > i); i++ )
    {
        keep = (INT16_MIN <= field_mg[i]) && (INT16_MAX >= field_mg[i])
               && (INT16_MIN <= accel_mg[i]) && (INT16_MAX >= accel_mg[i]);
    }
    for ( uint32_t k = 0U; keep && (set->n > k); k++ )
    {
        float d[AXES];

        for ( uint32_t i = 0U; AXES > i; i++ )
        {
            d[i] = (float)field_mg[i] - (float)set->pose[k].field_mg[i];
        }
        keep = ((float)KCOMPASS_IRON_APART_MG <= vec_len(d));
    }
    if ( keep )
    {
        kcompass_pose_t * const p = &set->pose[set->next];

        for ( uint32_t i = 0U; AXES > i; i++ )
        {
            p->field_mg[i] = (int16_t)field_mg[i];
            p->accel_mg[i] = (int16_t)accel_mg[i];
        }
        set->next = (uint8_t)((set->next + 1U) % KCOMPASS_IRON_POSES);
        if ( KCOMPASS_IRON_POSES > set->n )
        {
            set->n += 1U;
        }
    }
    return keep;
}

bool kcompass_iron_fit(const kcompass_poses_t *set, kcompass_iron_t *iron)
{
    iron_pass_t pass[2];
    bool        ok = (NULL != set) && (NULL != iron) && (KCOMPASS_IRON_POSES_MIN <= set->n)
                     && iron_pass(set, NULL, &pass[0]);

    for ( uint32_t i = 1U; ok && (PASSES > i); i++ )
    {
        ok = iron_pass(set, &pass[(i - 1U) % 2U], &pass[i % 2U]);
    }
    if ( ok )
    {
        const iron_pass_t * const got = &pass[(PASSES - 1U) % 2U];
        const float               c   = vec_len(got->x);
        const float               r2  = (2.0F * got->x[U_RADIUS]) + (c * c);

        ok = (0.0F < r2);
        if ( ok )
        {
            for ( uint32_t i = 0U; AXES > i; i++ )
            {
                iron->centre_mg[i] = got->mean[i] + (got->x[i] * UNIT_MG);
            }
            iron->radius_mg = sqrtf(r2) * UNIT_MG;
            iron->off_mg    = got->off_mg;
            iron->doubt_mg  = got->doubt_mg;
        }
    }
    return ok;
}
