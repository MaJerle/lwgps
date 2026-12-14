/**
 * \file            test_speed.c
 * \brief           Test speed and pace conversion from knots
 */

#include <stdio.h>
#include "lwgps/lwgps.h"
#include "test.h"

/* Library constants are rounded to 3-4 digits, compare with 0.1% tolerance */
#define REL_IS_EQUAL(x, y) (fabs((double)(x) - (double)(y)) <= 0.001 * fabs((double)(y)))

/**
 * \brief           Run the speed conversion test
 */
int
test_run(void) {
    /* 10 knots = 18.52 km/h = 11.5078 mph (1 knot = 1852 m/h, 1 mile = 1609.344 m, 1 yard = 0.9144 m) */
    const lwgps_float_t sik = 10;

    /* Speed units */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_KPH), 18.52));
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_MPS), 18520.0 / 3600.0));
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_MPH), 18520.0 / 1609.344));
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_SMPH), 10.0));

    /* Pace units: time per distance, so a faster speed gives a smaller value */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_MPK), 60.0 / 18.52));                /* 3.24 min/km */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_SPK), 3600.0 / 18.52));              /* 194.4 s/km */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_SP100M), 360.0 / 18.52));            /* 19.44 s/100 m */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_MIPM), 60.0 * 1609.344 / 18520.0));  /* 5.21 min/mi */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_SPM), 3600.0 * 1609.344 / 18520.0)); /* 312.8 s/mi */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(sik, LWGPS_SPEED_SP100Y), 3600.0 * 91.44 / 18520.0)); /* 17.78 s/100 yd */

    /* Doubling the speed halves the pace */
    RUN_TEST(REL_IS_EQUAL(lwgps_to_speed(2 * sik, LWGPS_SPEED_MPK), lwgps_to_speed(sik, LWGPS_SPEED_MPK) / 2));

    /* Pace is undefined when standing still: reported as 0, never a division by zero */
    RUN_TEST(lwgps_to_speed(0, LWGPS_SPEED_MPK) == 0);
    RUN_TEST(lwgps_to_speed(0, LWGPS_SPEED_SP100Y) == 0);

    return 0;
}
