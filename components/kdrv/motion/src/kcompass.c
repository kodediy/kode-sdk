/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * @file kcompass.c
 * @brief kcompass_heading() and kcompass_sphere_fit(): see kcompass.h.
 */
#include "kcompass.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kbsp_board.h"
#include "kdrv_qmc5883p.h"

/** @brief The least acceleration, g, that still says which way is up. */
#define KCOMPASS_G_MIN 0.5F

/** @brief The most acceleration, g, that still says which way is up. */
#define KCOMPASS_G_MAX 1.5F

/** @brief The least horizontal field, mG, that still says which way is north. */
#define KCOMPASS_FIELD_MIN_MG 20.0F

/** @brief Degrees in one radian. */
#define KCOMPASS_DEG_PER_RAD 57.2957795F

/** @brief Degrees in a turn. */
#define KCOMPASS_TURN 360.0F

/** @brief Unknowns of the sphere's least squares: its centre and one more for its radius. */
#define SPHERE_UNKNOWNS 4U

_Static_assert(SPHERE_UNKNOWNS == (KDRV_QMC5883P_AXES + 1U), "a centre on the part's axes, and the radius");

/** @brief Columns of that system: the unknowns and the right-hand side. */
#define SPHERE_COLS (SPHERE_UNKNOWNS + 1U)

/** @brief The least pivot the system is solved with: below it the readings give no sphere. */
#define SPHERE_PIVOT_MIN 1.0e-6F

/** @brief The least spread of the readings about their mean, mG, that is worth fitting. */
#define SPHERE_SCALE_MIN_MG 1.0F

/** @brief Per cent of a whole. */
#define SPHERE_PERCENT 100.0F

/** @brief A third of a turn, rad: between two roots of the covariance's cubic. */
#define SPHERE_THIRD_TURN 2.0943951F

/** @brief The dot product of two vectors of KDRV_QMC5883P_AXES. */
static float vec_dot(const float a[KDRV_QMC5883P_AXES], const float b[KDRV_QMC5883P_AXES])
{
    return (a[0] * b[0]) + (a[1] * b[1]) + (a[2] * b[2]);
}

kcompass_rc_t kcompass_heading(const float field_mg[KDRV_QMC5883P_AXES],
                               const float accel_g[KDRV_QMC5883P_AXES], float *deg)
{
    const float b[KDRV_QMC5883P_AXES] = {
        (float)KBSP_MAG_SIGN_X * field_mg[KBSP_MAG_AXIS_X],
        (float)KBSP_MAG_SIGN_Y * field_mg[KBSP_MAG_AXIS_Y],
        (float)KBSP_MAG_SIGN_Z * field_mg[KBSP_MAG_AXIS_Z]
    };
    const float a[KDRV_QMC5883P_AXES] = {
        (float)KBSP_IMU_SIGN_X * accel_g[KBSP_IMU_AXIS_X],
        (float)KBSP_IMU_SIGN_Y * accel_g[KBSP_IMU_AXIS_Y],
        (float)KBSP_IMU_SIGN_Z * accel_g[KBSP_IMU_AXIS_Z]
    };
    const float    g  = sqrtf(vec_dot(a, a));
    kcompass_rc_t rc = KCOMPASS_MOVING;

    if ( (KCOMPASS_G_MIN <= g) && (KCOMPASS_G_MAX >= g) )
    {
        const float up[KDRV_QMC5883P_AXES] = { a[0] / g, a[1] / g, a[2] / g };
        const float along = vec_dot(b, up);
        const float h[KDRV_QMC5883P_AXES] = {
            b[0] - (along * up[0]), b[1] - (along * up[1]), b[2] - (along * up[2])
        };

        rc = KCOMPASS_WEAK;
        if ( sqrtf(vec_dot(h, h)) >= KCOMPASS_FIELD_MIN_MG )
        {
            /* North is h; east is h x up; the top (board y) is measured on both. */
            const float east_y = (h[2] * up[0]) - (h[0] * up[2]);
            float       turn   = atan2f(east_y, h[1]) * KCOMPASS_DEG_PER_RAD;

            if ( 0.0F > turn )
            {
                turn += KCOMPASS_TURN;
            }
            if ( KCOMPASS_TURN <= turn )
            {
                turn -= KCOMPASS_TURN;
            }
            *deg = turn;
            rc   = KCOMPASS_OK;
        }
    }
    return rc;
}

/**
 * @brief Solve the sphere's normal equations in place, by Gauss with pivoting.
 * @param a The system, one row per unknown; its last column ends as the answer.
 * @return false when a pivot is below SPHERE_PIVOT_MIN.
 */
static bool sphere_solve(float a[SPHERE_UNKNOWNS][SPHERE_COLS])
{
    bool ok = true;

    for ( uint32_t i = 0U; ok && (SPHERE_UNKNOWNS > i); i++ )
    {
        uint32_t pivot = i;

        for ( uint32_t r = i + 1U; SPHERE_UNKNOWNS > r; r++ )
        {
            if ( fabsf(a[r][i]) > fabsf(a[pivot][i]) )
            {
                pivot = r;
            }
        }
        if ( SPHERE_PIVOT_MIN > fabsf(a[pivot][i]) )
        {
            ok = false;
        }
        else
        {
            for ( uint32_t c = 0U; SPHERE_COLS > c; c++ )
            {
                const float swap = a[i][c];

                a[i][c]     = a[pivot][c];
                a[pivot][c] = swap;
            }
            const float lead = a[i][i];

            for ( uint32_t c = i; SPHERE_COLS > c; c++ )
            {
                a[i][c] /= lead;
            }
            for ( uint32_t r = 0U; SPHERE_UNKNOWNS > r; r++ )
            {
                if ( r != i )
                {
                    const float by = a[r][i];

                    for ( uint32_t c = i; SPHERE_COLS > c; c++ )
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
 * @brief The least eigenvalue of a symmetric matrix of KDRV_QMC5883P_AXES, by the cubic's trigonometric roots.
 * @param m The matrix.
 * @return The eigenvalue; never below 0 for a covariance, bar rounding.
 */
static float sym_least(const float m[KDRV_QMC5883P_AXES][KDRV_QMC5883P_AXES])
{
    const float mean = (m[0][0] + m[1][1] + m[2][2]) / (float)KDRV_QMC5883P_AXES;
    float       b[KDRV_QMC5883P_AXES][KDRV_QMC5883P_AXES];
    float       sum   = 0.0F;
    float       least = mean;

    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        for ( uint32_t j = 0U; KDRV_QMC5883P_AXES > j; j++ )
        {
            b[i][j] = m[i][j];
            if ( i == j )
            {
                b[i][j] -= mean;
            }
            sum += b[i][j] * b[i][j];
        }
    }
    const float p = sqrtf(sum / 6.0F);

    if ( SPHERE_PIVOT_MIN <= p )
    {
        float half_det;

        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            for ( uint32_t j = 0U; KDRV_QMC5883P_AXES > j; j++ )
            {
                b[i][j] /= p;
            }
        }
        half_det = ((b[0][0] * ((b[1][1] * b[2][2]) - (b[1][2] * b[2][1])))
                    - (b[0][1] * ((b[1][0] * b[2][2]) - (b[1][2] * b[2][0])))
                    + (b[0][2] * ((b[1][0] * b[2][1]) - (b[1][1] * b[2][0])))) / 2.0F;
        if ( -1.0F > half_det )
        {
            half_det = -1.0F;
        }
        if ( 1.0F < half_det )
        {
            half_det = 1.0F;
        }
        least = mean + (2.0F * p * cosf((acosf(half_det) / 3.0F) + SPHERE_THIRD_TURN));
    }
    return least;
}

/** @brief Deviations from the mean distance past which a reading is a stray one. */
#define SPHERE_STRAY_DEVS 3.0F

/**
 * @brief Whether reading @p k counts: every one without @p trim, else those on its sphere.
 * @param mg   The readings.
 * @param k    Which one.
 * @param trim The sphere of a first pass, or NULL.
 * @return false for a reading whose distance to @p trim's centre is more than
 *         SPHERE_STRAY_DEVS deviations from the radius.
 */
static bool sphere_counts(const int16_t *mg, uint32_t k, const kcompass_sphere_t *trim)
{
    bool counts = true;

    if ( NULL != trim )
    {
        float d2 = 0.0F;

        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            const float d = (float)mg[(k * KDRV_QMC5883P_AXES) + i] - trim->centre_mg[i];

            d2 += d * d;
        }
        counts = fabsf(sqrtf(d2) - trim->radius_mg)
                 <= ((SPHERE_STRAY_DEVS * trim->off_pct * trim->radius_mg) / SPHERE_PERCENT);
    }
    return counts;
}

/**
 * @brief The mean of the readings that count and their root mean square distance to it.
 * @param mg   The readings.
 * @param n    How many.
 * @param trim The sphere of a first pass, or NULL.
 * @param[out] mean  The mean, mG.
 * @param[out] used  How many counted.
 * @return The distance, mG; 0 when none counted.
 */
static float sphere_mean(const int16_t *mg, uint32_t n, const kcompass_sphere_t *trim,
                         float mean[KDRV_QMC5883P_AXES], uint32_t *used)
{
    float    sum = 0.0F;
    float    rms = 0.0F;
    uint32_t in  = 0U;

    for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
    {
        mean[i] = 0.0F;
    }
    for ( uint32_t k = 0U; n > k; k++ )
    {
        if ( sphere_counts(mg, k, trim) )
        {
            for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
            {
                mean[i] += (float)mg[(k * KDRV_QMC5883P_AXES) + i];
            }
            in++;
        }
    }
    if ( 0U < in )
    {
        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            mean[i] /= (float)in;
        }
        for ( uint32_t k = 0U; n > k; k++ )
        {
            if ( sphere_counts(mg, k, trim) )
            {
                for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
                {
                    const float d = (float)mg[(k * KDRV_QMC5883P_AXES) + i] - mean[i];

                    sum += d * d;
                }
            }
        }
        rms = sqrtf(sum / (float)in);
    }
    *used = in;
    return rms;
}

/**
 * @brief How far the readings that count are from the fitted sphere, into @p sphere->off_pct.
 * @param mg   The readings.
 * @param n    How many.
 * @param trim The sphere of a first pass, or NULL.
 * @param sphere The sphere: its centre is read, its off_pct written.
 * @return false when their mean distance to the centre is nothing.
 */
static bool sphere_off(const int16_t *mg, uint32_t n, const kcompass_sphere_t *trim, kcompass_sphere_t *sphere)
{
    float    sum  = 0.0F;
    float    sum2 = 0.0F;
    uint32_t in   = 0U;
    bool     ok   = false;

    for ( uint32_t k = 0U; n > k; k++ )
    {
        if ( sphere_counts(mg, k, trim) )
        {
            float d2 = 0.0F;

            for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
            {
                const float d = (float)mg[(k * KDRV_QMC5883P_AXES) + i] - sphere->centre_mg[i];

                d2 += d * d;
            }
            sum  += sqrtf(d2);
            sum2 += d2;
            in++;
        }
    }
    if ( 0U < in )
    {
        const float mean = sum / (float)in;

        if ( SPHERE_SCALE_MIN_MG <= mean )
        {
            float var = (sum2 / (float)in) - (mean * mean);

            if ( 0.0F > var )
            {
                var = 0.0F;
            }
            sphere->off_pct = (SPHERE_PERCENT * sqrtf(var)) / mean;
            ok              = true;
        }
    }
    return ok;
}

/**
 * @brief Fit the sphere to the readings that count.
 * @param mg   The readings.
 * @param n    How many.
 * @param trim The sphere of a first pass, whose stray readings are left out, or NULL for all.
 * @param[out] sphere Written on true only.
 * @return false when fewer than KCOMPASS_SPHERE_READS_MIN count or they give no sphere.
 */
static bool sphere_pass(const int16_t *mg, uint32_t n, const kcompass_sphere_t *trim, kcompass_sphere_t *sphere)
{
    float             a[SPHERE_UNKNOWNS][SPHERE_COLS] = { { 0.0F } };
    float             cov[KDRV_QMC5883P_AXES][KDRV_QMC5883P_AXES] = { { 0.0F } };
    float             mean[KDRV_QMC5883P_AXES];
    kcompass_sphere_t got;
    uint32_t          used  = 0U;
    const float       scale = sphere_mean(mg, n, trim, mean, &used);
    bool              ok    = (KCOMPASS_SPHERE_READS_MIN <= used) && (SPHERE_SCALE_MIN_MG <= scale);

    if ( ok )
    {
        /* About the mean and in units of the spread, |u - c|^2 = r^2 is linear in c and k = r^2 - |c|^2:
         * 2 u.c + k = |u|^2. */
        for ( uint32_t k = 0U; n > k; k++ )
        {
            if ( sphere_counts(mg, k, trim) )
            {
                float row[SPHERE_UNKNOWNS];
                float len2 = 0.0F;

                for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
                {
                    const float u = ((float)mg[(k * KDRV_QMC5883P_AXES) + i] - mean[i]) / scale;

                    row[i] = 2.0F * u;
                    len2  += u * u;
                }
                row[KDRV_QMC5883P_AXES] = 1.0F;
                for ( uint32_t i = 0U; SPHERE_UNKNOWNS > i; i++ )
                {
                    for ( uint32_t j = 0U; SPHERE_UNKNOWNS > j; j++ )
                    {
                        a[i][j] += row[i] * row[j];
                    }
                    a[i][SPHERE_UNKNOWNS] += row[i] * len2;
                }
                for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
                {
                    for ( uint32_t j = 0U; KDRV_QMC5883P_AXES > j; j++ )
                    {
                        cov[i][j] += (row[i] * row[j]) / (4.0F * (float)used);
                    }
                }
            }
        }
        ok = sphere_solve(a);
    }
    if ( ok )
    {
        float r2 = a[KDRV_QMC5883P_AXES][SPHERE_UNKNOWNS];

        for ( uint32_t i = 0U; KDRV_QMC5883P_AXES > i; i++ )
        {
            r2 += a[i][SPHERE_UNKNOWNS] * a[i][SPHERE_UNKNOWNS];
            got.centre_mg[i] = mean[i] + (a[i][SPHERE_UNKNOWNS] * scale);
        }
        ok = (0.0F < r2);
        if ( ok )
        {
            float least = sym_least(cov);

            if ( 0.0F > least )
            {
                least = 0.0F;
            }
            got.radius_mg  = sqrtf(r2) * scale;
            got.spread_pct = (SPHERE_PERCENT * sqrtf(least) * scale) / got.radius_mg;
            ok             = sphere_off(mg, n, trim, &got);
        }
    }
    if ( ok )
    {
        *sphere = got;
    }
    return ok;
}

bool kcompass_sphere_fit(const int16_t *mg, uint32_t n, kcompass_sphere_t *sphere)
{
    kcompass_sphere_t first;
    bool              ok = (NULL != mg) && (NULL != sphere) && (KCOMPASS_SPHERE_READS_MIN <= n);

    if ( ok )
    {
        ok = sphere_pass(mg, n, NULL, &first);
    }
    if ( ok )
    {
        /* A second pass without the stray readings of the first; the first stands when it gives none. */
        if ( !sphere_pass(mg, n, &first, sphere) )
        {
            *sphere = first;
        }
    }
    return ok;
}
