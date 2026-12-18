/**
 * \file            lwgps.c
 * \brief           GPS main file
 */

/*
 * Copyright (c) 2026 Tilen MAJERLE
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation
 * files (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
 * OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE
 * AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
 * HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * This file is part of LwGPS - Lightweight GPS NMEA parser library.
 *
 * Author:          Tilen MAJERLE <tilen@majerle.eu>
 * Version:         v2.4.1
 */
#include <stdlib.h>
#include <string.h>
#include "lwgps/lwgps.h"
#if LWGPS_CFG_DISTANCE_BEARING
#include <math.h>
#endif

#define FLT(x)             ((lwgps_float_t)(x))
#define D2R(x)             FLT(FLT(x) * FLT(0.01745329251994))  /*!< Degrees to radians */
#define R2D(x)             FLT(FLT(x) * FLT(57.29577951308232)) /*!< Radians to degrees */
#define EARTH_RADIUS       FLT(6371.0)                          /*!< Earth radius in units of kilometers */
#define LWGPS_ARRAYSIZE(x) (sizeof(x) / sizeof((x)[0]))
#define LWGPS_PACE(s, c)   (FLT(s) > FLT(0) ? FLT(FLT(c) / FLT(s)) : FLT(0)) /*!< Pace from speed `s` in knots */

#if LWGPS_CFG_CRC
#define CRC_ADD(_gh, ch) (_gh)->p.crc_calc ^= (uint8_t)(ch)
#else
#define CRC_ADD(_gh, ch)
#endif /* LWGPS_CFG_CRC */
#define TERM_ADD(_gh, ch)                                                                                              \
    do {                                                                                                               \
        if ((_gh)->p.term_pos < (sizeof((_gh)->p.term_str) - 1)) {                                                     \
            (_gh)->p.term_str[(_gh)->p.term_pos] = (ch);                                                               \
            (_gh)->p.term_str[++(_gh)->p.term_pos] = 0;                                                                \
        }                                                                                                              \
    } while (0)
#define TERM_NEXT(_gh)                                                                                                 \
    do {                                                                                                               \
        (_gh)->p.term_str[((_gh)->p.term_pos = 0)] = 0;                                                                \
        ++(_gh)->p.term_num;                                                                                           \
    } while (0)

#define TERM_PARSE(_gh)                                                                                                \
    do {                                                                                                               \
        if (!(_gh)->p.discard && !prv_parse_term(_gh)) {                                                               \
            (_gh)->p.discard = 1; /* Invalid parsing, discard the rest of the statement */                             \
        }                                                                                                              \
    } while (0)

/**
 * \brief           Line framing state, used in `p.state`
 */
typedef enum {
    LINE_STATE_IDLE = 0x00, /*!< Waiting for `$`. Must be `0`, as it is the state after private memory reset */
    LINE_STATE_DATA,        /*!< Receiving statement data, between `$` and `*` */
    LINE_STATE_CRC,         /*!< Receiving checksum, after `*` */
} prv_line_state_t;

/**
 * \brief           Block state of multi-statement data (`GSA`, `GSV`), used in `tmp.gsa.state` and `tmp.gsv.state`
 */
typedef enum {
    BLOCK_STATE_IDLE = 0x00, /*!< No block in progress. Must be `0`, as it is the state after init */
    BLOCK_STATE_ACTIVE,      /*!< Block in progress, all statements so far are valid */
    BLOCK_STATE_ABORTED,     /*!< Invalid statement detected, ignore the rest of the block */
} block_state_t;

#define CIN(x)  ((x) >= '0' && (x) <= '9')
#define CIHN(x) (((x) >= '0' && (x) <= '9') || ((x) >= 'a' && (x) <= 'f') || ((x) >= 'A' && (x) <= 'F'))
#define CTN(x)  ((x) - '0')
#define CHTN(x)                                                                                                        \
    (((x) >= '0' && (x) <= '9')                                                                                        \
         ? ((x) - '0')                                                                                                 \
         : (((x) >= 'a' && (x) <= 'z') ? ((x) - 'a' + 10) : (((x) >= 'A' && (x) <= 'Z') ? ((x) - 'A' + 10) : 0)))

/**
 * \brief           Send the event status in the processing function
 */
#if LWGPS_CFG_STATUS
#define SEND_EVENT_STATUS(value)                                                                                       \
    do {                                                                                                               \
        if (evt_fn != NULL) {                                                                                          \
            evt_fn(value);                                                                                             \
        }                                                                                                              \
    } while (0)
#else
#define SEND_EVENT_STATUS(value)
#endif /* LWGPS_CFG_STATUS */

/**
 * \brief           Parse number as integer
 * \param[in]       ghandle: GPS handle
 * \param[in]       text: Text to parse. Set to `NULL` to parse current GPS term
 * \return          Parsed integer
 *
 * \note            \ref result from this function is never used in the library
 *                  to perform array access or even allocate any memory.
 *                  Some reports have been triggered about *CWE-190*,
 *                  which does not have negative effects in this particular use case.
 *
 *                  Security attacks with invalid input data may trigger
 *                  overflow in the number, which will later be used wrongly in the application,
 *                  but never inside the library itself.
 */
static int32_t
prv_parse_number(lwgps_t* ghandle, const char* text) {
    int32_t res = 0;
    uint8_t minus = 0;

    if (text == NULL) {
        text = ghandle->p.term_str;
    }
    for (; text != NULL && *text == ' '; ++text) {} /* Strip leading spaces */

    minus = (*text == '-' ? (++text, 1) : 0);
    for (; text != NULL && CIN(*text); ++text) {
        res = 10L * res + CTN(*text);
    }
    return minus ? -res : res;
}

/**
 * \brief           Parse number as double and convert it to \ref lwgps_float_t
 * \param[in]       ghandle: GPS handle
 * \param[in]       text: Text to parse. Set to `NULL` to parse current GPS term
 * \return          Parsed double in \ref lwgps_float_t format
 *
 * \note            \ref result from this function is never used in the library
 *                  to perform array access or even allocate any memory.
 *                  Some reports have been triggered about *CWE-190*,
 *                  which does not have negative effects in this particular use case.
 *
 *                  Security attacks with invalid input data may trigger
 *                  overflow in the number, which will later be used wrongly in the application,
 *                  but never inside the library itself.
 */
static lwgps_float_t
prv_parse_float_number(lwgps_t* ghandle, const char* text) {
    lwgps_float_t value = (lwgps_float_t)0, power = (lwgps_float_t)1, sign = (lwgps_float_t)1;

    if (text == NULL) {
        text = ghandle->p.term_str;
    }
    for (; text != NULL && *text == ' '; ++text) {} /* Strip leading spaces */

    if (*text == '-') { /* Check sign */
        sign = -1;
        ++text;
    }
    while (CIN(*text)) { /* Convert main part */
        value = value * (lwgps_float_t)10 + CTN(*text);
        ++text;
    }
    if (*text == '.') { /* Skip the dot character */
        ++text;
    }
    while (CIN(*text)) { /* Get the power */
        value = value * (lwgps_float_t)10 + CTN(*text);
        power *= (lwgps_float_t)10;
        ++text;
    }
    return sign * value / power;
}

/**
 * \brief           Parse latitude/longitude NMEA format to double
 *
 *                  NMEA output for latitude is ddmm.sss and longitude is dddmm.sss
 * \param[in]       ghandle: GPS handle
 * \return          Latitude/Longitude value in degrees
 */
static lwgps_float_t
prv_parse_lat_long(lwgps_t* ghandle) {
    lwgps_float_t llong, deg, min;

    llong = prv_parse_float_number(ghandle, NULL); /* Parse value as double */
    if (llong > FLT(100000000) || llong < FLT(-100000000)) {
        return FLT(0);
    }
    deg = FLT((int)((int)llong / 100));            /* Get absolute degrees value, interested in integer part only */
    min = llong - (deg * FLT(100));                /* Get remaining part from full number, minutes */
    llong = deg + (min / FLT(60));                 /* Calculate latitude/longitude */

    return llong;
}

/**
 * \brief           Update `GSA` or `GSV` block states at the end of statement, before its data are copied
 *
 *                  Multi-GNSS receivers send one `GSA` statement and one `GSV` series per constellation.
 *                  User-facing satellite data is updated at once, when the block is complete and valid,
 *                  so the application never reads half-collected or inconsistent lists.
 *
 *                  - Checksum failure aborts any active block, as statement type cannot be trusted
 *                  - Invalid statement of the block type aborts the block
 *                  - Valid statement of another type ends the block. Active block is published,
 *                      aborted block is discarded. Both go back to idle state
 *
 * \note            It is assumed that statements of the same type come in a sequence
 *
 * \param[in]       ghandle: GPS handle
 * \param[in]       crc_valid: `1` if statement checksum is valid, `0` otherwise
 */
static void
prv_update_blocks(lwgps_t* ghandle, uint8_t crc_valid) {
#if LWGPS_CFG_STATEMENT_GPGSA
    /*
     * GSA block decision, made once per statement:
     *
     * - Checksum failed: statement type is unknown, it could have been a corrupted GSA.
     *      Active block is aborted to never publish an incomplete list of satellites in use.
     *      Idle or aborted block stays as is
     * - Valid checksum, GSA statement: invalid one aborts the block.
     *      Valid one is accumulated to working list later in the copy from temporary memory
     * - Valid checksum, another statement type: GSA block has possibly ended.
     *      Active block is complete and its working list is published to the user,
     *      aborted block is discarded and user keeps previous data.
     *      Both go back to idle, so that next GSA statement starts a new block
     */
    if (!crc_valid) {
        if (ghandle->tmp.gsa.state == BLOCK_STATE_ACTIVE) {
            ghandle->tmp.gsa.state = BLOCK_STATE_ABORTED;
        }
    } else if (ghandle->p.stat == STAT_GSA) {
        if (ghandle->p.discard) {
            ghandle->tmp.gsa.state = BLOCK_STATE_ABORTED;
        }
    } else {
        if (ghandle->tmp.gsa.state == BLOCK_STATE_ACTIVE) {
            LWGPS_MEMCPY(ghandle->satellites_ids, ghandle->tmp.gsa.satellites_ids, sizeof(ghandle->satellites_ids));
        }
        ghandle->tmp.gsa.state = BLOCK_STATE_IDLE;
    }
#endif /* LWGPS_CFG_STATEMENT_GPGSA */
#if LWGPS_CFG_STATEMENT_GPGSV
    /*
     * GSV block decision, made once per statement:
     *
     * - Checksum failed: statement type is unknown, it could have been a corrupted GSV.
     *      Active block is aborted, as one of its messages may be lost.
     *      Idle or aborted block stays as is
     * - Valid checksum, GSV statement: invalid one (wrong term or out of series sequence) aborts the block,
     *      all following GSV statements are ignored until the block ends.
     *      Valid one is accumulated to working data later, in `prv_copy_from_tmp_memory`
     * - Valid checksum, another statement type: GSV block has ended.
     *      Active block is published to the user only if its last series is complete (no message expected),
     *      otherwise it is discarded together with aborted block, and user keeps previous data.
     *      Both go back to idle, so that next GSV statement starts a new block
     */
    if (!crc_valid) {
        if (ghandle->tmp.gsv.state == BLOCK_STATE_ACTIVE) {
            ghandle->tmp.gsv.state = BLOCK_STATE_ABORTED;
        }
    } else if (ghandle->p.stat == STAT_GSV) {
        if (ghandle->p.discard) {
            ghandle->tmp.gsv.state = BLOCK_STATE_ABORTED;
        }
    } else {
        /* Publish only if last series is complete */
        if (ghandle->tmp.gsv.state == BLOCK_STATE_ACTIVE && ghandle->tmp.gsv.next_num == 0) {
            ghandle->sats_in_view = ghandle->tmp.gsv.sats_in_view;
#if LWGPS_CFG_STATEMENT_GPGSV_SAT_DET
            LWGPS_MEMCPY(ghandle->sats_in_view_desc, ghandle->tmp.gsv.sats_in_view_desc,
                         sizeof(ghandle->sats_in_view_desc));
#endif /* LWGPS_CFG_STATEMENT_GPGSV_SAT_DET */
        }
        ghandle->tmp.gsv.state = BLOCK_STATE_IDLE;
    }
#endif /* LWGPS_CFG_STATEMENT_GPGSV */

    /* Might be unused in some configurations */
    (void)ghandle;
    (void)crc_valid;
}

/**
 * \brief           Parse received term
 * \param[in]       ghandle: GPS handle
 * \return          `1` on success, `0` otherwise
 */
static uint8_t
prv_parse_term(lwgps_t* ghandle) {
    uint8_t retval = 1;

    /*
     * Check for statement type,
     * on match it will early return no matter the result
     */
    if (ghandle->p.term_num == 0) {
        if (0) {
#if LWGPS_CFG_STATEMENT_GPGGA
        } else if (ghandle->p.term_str[0] == '$' && (ghandle->p.term_str[1] == 'G' || ghandle->p.term_str[1] == 'B')
                   && !strncmp(&ghandle->p.term_str[3], "GGA", 3)) {
            ghandle->p.stat = STAT_GGA;
#endif /* LWGPS_CFG_STATEMENT_GPGGA */
#if LWGPS_CFG_STATEMENT_GPGSA
        } else if (ghandle->p.term_str[0] == '$' && (ghandle->p.term_str[1] == 'G' || ghandle->p.term_str[1] == 'B')
                   && !strncmp(&ghandle->p.term_str[3], "GSA", 3)) {
            ghandle->p.stat = STAT_GSA;
#endif /* LWGPS_CFG_STATEMENT_GPGSA */
#if LWGPS_CFG_STATEMENT_GPGSV
        } else if (ghandle->p.term_str[0] == '$' && (ghandle->p.term_str[1] == 'G' || ghandle->p.term_str[1] == 'B')
                   && !strncmp(&ghandle->p.term_str[3], "GSV", 3)) {
            ghandle->p.stat = STAT_GSV;
            ghandle->p.data.gsv.talker[0] = ghandle->p.term_str[1];
            ghandle->p.data.gsv.talker[1] = ghandle->p.term_str[2];
#endif /* LWGPS_CFG_STATEMENT_GPGSV */
#if LWGPS_CFG_STATEMENT_GPRMC
        } else if (ghandle->p.term_str[0] == '$' && (ghandle->p.term_str[1] == 'G' || ghandle->p.term_str[1] == 'B')
                   && !strncmp(&ghandle->p.term_str[3], "RMC", 3)) {
            ghandle->p.stat = STAT_RMC;
#endif /* LWGPS_CFG_STATEMENT_GPRMC */
#if LWGPS_CFG_STATEMENT_PUBX
        } else if (!strncmp(ghandle->p.term_str, "$PUBX", 5)) {
            ghandle->p.stat = STAT_UBX;
#endif /* LWGPS_CFG_STATEMENT_PUBX */
        } else {
            ghandle->p.stat = STAT_UNKNOWN; /* Invalid statement for library */
        }
        return 1;
    }

    /* Start parsing terms */
    if (ghandle->p.stat == STAT_UNKNOWN) {
#if LWGPS_CFG_STATEMENT_GPGGA
    } else if (ghandle->p.stat == STAT_GGA) { /* Process GPGGA statement */
        switch (ghandle->p.term_num) {
#if !LWGPS_CFG_STATEMENT_GPRMC
            case 1: {
                /* Process UTC time */
                if (ghandle->p.term_pos >= 6) {
                    ghandle->p.data.gga.hours = 10 * CTN(ghandle->p.term_str[0]) + CTN(ghandle->p.term_str[1]);
                    ghandle->p.data.gga.minutes = 10 * CTN(ghandle->p.term_str[2]) + CTN(ghandle->p.term_str[3]);
                    ghandle->p.data.gga.seconds = 10 * CTN(ghandle->p.term_str[4]) + CTN(ghandle->p.term_str[5]);
                    ghandle->p.data.gga.time_valid = 1;
                } else {
                    ghandle->p.data.gga.time_valid = 0;
                }
                break;
            }
#endif /* !LWGPS_CFG_STATEMENT_GPRMC */
            case 2: {
                /* Parse latitude */
                ghandle->p.data.gga.latitude = prv_parse_lat_long(ghandle);
                break;
            }
            case 3: {
                /* Latitude north/south information */
                if (ghandle->p.term_str[0] == 'S' || ghandle->p.term_str[0] == 's') {
                    ghandle->p.data.gga.latitude = -ghandle->p.data.gga.latitude;
                }
                break;
            }
            case 4: {
                /* Parse longitude */
                ghandle->p.data.gga.longitude = prv_parse_lat_long(ghandle);
                break;
            }
            case 5: {
                /* Longitude east/west information */
                if (ghandle->p.term_str[0] == 'W' || ghandle->p.term_str[0] == 'w') {
                    ghandle->p.data.gga.longitude = -ghandle->p.data.gga.longitude;
                }
                break;
            }
            case 6: {
                /* Fix status */
                ghandle->p.data.gga.fix = (uint8_t)prv_parse_number(ghandle, NULL);
                break;
            }
            case 7: {
                /* Satellites in use */
                ghandle->p.data.gga.sats_in_use = (uint8_t)prv_parse_number(ghandle, NULL);
                break;
            }
            case 9: {
                /* Altitude */
                ghandle->p.data.gga.altitude = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 11: {
                /* Altitude above ellipsoid */
                ghandle->p.data.gga.geo_sep = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 13: {
                /* Age of differential GPS correction data */
                ghandle->p.data.gga.dgps_age = prv_parse_float_number(ghandle, NULL);
                break;
            }
            default: break;
        }
#endif /* LWGPS_CFG_STATEMENT_GPGGA */
#if LWGPS_CFG_STATEMENT_GPGSA
    } else if (ghandle->p.stat == STAT_GSA) { /* Process GPGSA statement */
        switch (ghandle->p.term_num) {
            case 2: {
                ghandle->p.data.gsa.fix_mode = (uint8_t)prv_parse_number(ghandle, NULL);
                break;
            }
            case 15: {
                ghandle->p.data.gsa.dop_p = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 16: {
                ghandle->p.data.gsa.dop_h = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 17: {
                ghandle->p.data.gsa.dop_v = prv_parse_float_number(ghandle, NULL);
                break;
            }
            default: {
                /* Parse satellite IDs */
                if (ghandle->p.term_num >= 3 && ghandle->p.term_num <= 14) {
                    ghandle->p.data.gsa.satellites_ids[ghandle->p.term_num - 3] = (uint8_t)prv_parse_number(ghandle,
                                                                                                            NULL);
                }
                break;
            }
        }
#endif /* LWGPS_CFG_STATEMENT_GPGSA */
#if LWGPS_CFG_STATEMENT_GPGSV
    } else if (ghandle->p.stat == STAT_GSV) { /* Process GPGSV statement */
        switch (ghandle->p.term_num) {
            case 1: {
                /* Total number of messages in this GSV series */
                ghandle->p.data.gsv.num_msgs = (uint8_t)prv_parse_number(ghandle, NULL);
                break;
            }
            case 2: {
                /* Current message number within this GSV series */
                ghandle->p.data.gsv.stat_num = (uint8_t)prv_parse_number(ghandle, NULL);
                if (ghandle->p.data.gsv.stat_num == 0 || ghandle->p.data.gsv.stat_num > ghandle->p.data.gsv.num_msgs) {
                    retval = 0; /* Invalid message */
                } else if (ghandle->tmp.gsv.state == BLOCK_STATE_ACTIVE) {
                    /*
                     * Must be the next message of the open series, or the first message of a new series.
                     *
                     * - Check that it is first one if the series is just starting
                     * - Check that it is the next message if the series is already active
                     */
                    if (ghandle->tmp.gsv.next_num == 0) {
                        if (ghandle->p.data.gsv.stat_num != 1) {
                            retval = 0;
                        }
                    } else if (ghandle->p.data.gsv.stat_num != ghandle->tmp.gsv.next_num
                               || ghandle->p.data.gsv.num_msgs != ghandle->tmp.gsv.num_msgs
                               || ghandle->p.data.gsv.talker[0] != ghandle->tmp.gsv.talker[0]
                               || ghandle->p.data.gsv.talker[1] != ghandle->tmp.gsv.talker[1]) {
                        retval = 0;
                    }
                }
                break;
            }
            case 3: {
                /* Process satellites in view */
                ghandle->p.data.gsv.sats_in_view = (uint8_t)prv_parse_number(ghandle, NULL);
                if (ghandle->p.data.gsv.sats_in_view > (4U * ghandle->p.data.gsv.num_msgs)) {
                    retval = 0; /* More satellites than the series can describe */
                } else if (ghandle->tmp.gsv.state == BLOCK_STATE_ACTIVE && ghandle->tmp.gsv.next_num != 0
                           && ghandle->p.data.gsv.sats_in_view != ghandle->tmp.gsv.series_sats) {
                    retval = 0; /* Must be the same in all messages of the series */
                }
                break;
            }
            default: {
#if LWGPS_CFG_STATEMENT_GPGSV_SAT_DET
                if (ghandle->p.term_num >= 4 && ghandle->p.term_num <= 19) { /* Check current term number */
                    uint8_t term_num = ghandle->p.term_num - 4; /* Normalize term number from 4-19 to 0-15 */
                    uint8_t sat_offset = term_num >> 2;         /* Satellite offset within this message (0-3) */
                    lwgps_sat_t* sat = NULL;
                    uint16_t value = 0;

                    /*
                     * Reject terms beyond the declared satellite count (e.g. NMEA 4.10+ signal ID field).
                     * `stat_num` is at least `1` here, invalid value discards the statement before
                     */
                    size_t sat_in_series = ((size_t)(ghandle->p.data.gsv.stat_num - 1) << 0x02) + sat_offset;
                    if (sat_in_series >= ghandle->p.data.gsv.sats_in_view) {
                        break;
                    }

                    /* Store to statement memory, copied to working list only if checksum is valid */
                    sat = &ghandle->p.data.gsv.sats[sat_offset];
                    value = (uint16_t)prv_parse_number(ghandle, NULL); /* Parse number as integer */
                    switch (term_num & 0x03) {
                        case 0: sat->num = (uint8_t)value; break;
                        case 1: sat->elevation = (uint8_t)value; break;
                        case 2: sat->azimuth = value; break;
                        case 3: sat->snr = (uint8_t)value; break;
                        default: break;
                    }
                }
#endif /* LWGPS_CFG_STATEMENT_GPGSV_SAT_DET */
                break;
            }
        }
#endif /* LWGPS_CFG_STATEMENT_GPGSV */
#if LWGPS_CFG_STATEMENT_GPRMC
    } else if (ghandle->p.stat == STAT_RMC) { /* Process GPRMC statement */
        switch (ghandle->p.term_num) {
            case 1: {
                /* Process UTC time */
                if (ghandle->p.term_pos >= 6) {
                    ghandle->p.data.rmc.hours = 10U * CTN(ghandle->p.term_str[0]) + CTN(ghandle->p.term_str[1]);
                    ghandle->p.data.rmc.minutes = 10U * CTN(ghandle->p.term_str[2]) + CTN(ghandle->p.term_str[3]);
                    ghandle->p.data.rmc.seconds = 10U * CTN(ghandle->p.term_str[4]) + CTN(ghandle->p.term_str[5]);
                    ghandle->p.data.rmc.time_valid = 1;
                } else {
                    ghandle->p.data.rmc.time_valid = 0;
                }
                break;
            }
            case 2: {
                /* Process valid status */
                ghandle->p.data.rmc.is_valid = (ghandle->p.term_str[0] == 'A');
                break;
            }
            case 7: {
                /* Process ground speed in knots */
                ghandle->p.data.rmc.speed = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 8: {
                /* Process true ground coarse */
                ghandle->p.data.rmc.course = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 9: {
                /* Process date */
                if (ghandle->p.term_pos >= 6) {
                    ghandle->p.data.rmc.date = (uint8_t)(10U * CTN(ghandle->p.term_str[0])
                                                         + CTN(ghandle->p.term_str[1]));
                    ghandle->p.data.rmc.month = (uint8_t)(10U * CTN(ghandle->p.term_str[2])
                                                          + CTN(ghandle->p.term_str[3]));
                    ghandle->p.data.rmc.year = (uint8_t)(10U * CTN(ghandle->p.term_str[4])
                                                         + CTN(ghandle->p.term_str[5]));
                    ghandle->p.data.rmc.date_valid = 1;
                } else {
                    ghandle->p.data.rmc.date_valid = 0;
                }
                break;
            }
            case 10: {
                /* Process magnetic variation */
                ghandle->p.data.rmc.variation = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 11: {
                /* Process magnetic variation east/west */
                if (ghandle->p.term_str[0] == 'W' || ghandle->p.term_str[0] == 'w') {
                    ghandle->p.data.rmc.variation = -ghandle->p.data.rmc.variation;
                }
                break;
            }
            default: break;
        }
#endif /* LWGPS_CFG_STATEMENT_GPRMC */
#if LWGPS_CFG_STATEMENT_PUBX
    } else if (ghandle->p.stat == STAT_UBX) { /* Disambiguate generic PUBX statement */
        if (ghandle->p.term_str[0] == '0' && ghandle->p.term_str[1] == '4') {
            ghandle->p.stat = STAT_UBX_TIME;
        }
#if LWGPS_CFG_STATEMENT_PUBX_TIME
    } else if (ghandle->p.stat == STAT_UBX_TIME) { /* Process PUBX (uBlox) TIME statement */
        switch (ghandle->p.term_num) {
            case 2: {
                /* Process UTC time; ignore fractions of seconds */
                if (ghandle->p.term_pos >= 6) {
                    ghandle->p.data.time.hours = 10U * CTN(ghandle->p.term_str[0]) + CTN(ghandle->p.term_str[1]);
                    ghandle->p.data.time.minutes = 10U * CTN(ghandle->p.term_str[2]) + CTN(ghandle->p.term_str[3]);
                    ghandle->p.data.time.seconds = 10U * CTN(ghandle->p.term_str[4]) + CTN(ghandle->p.term_str[5]);
                } else {
                    ghandle->p.data.time.hours = 0;
                    ghandle->p.data.time.minutes = 0;
                    ghandle->p.data.time.seconds = 0;
                }
                break;
            }
            case 3: {
                /* Process UTC date */
                if (ghandle->p.term_pos >= 6) {
                    ghandle->p.data.time.date = 10U * CTN(ghandle->p.term_str[0]) + CTN(ghandle->p.term_str[1]);
                    ghandle->p.data.time.month = 10U * CTN(ghandle->p.term_str[2]) + CTN(ghandle->p.term_str[3]);
                    ghandle->p.data.time.year = 10U * CTN(ghandle->p.term_str[4]) + CTN(ghandle->p.term_str[5]);
                } else {
                    ghandle->p.data.time.date = 0;
                    ghandle->p.data.time.month = 0;
                    ghandle->p.data.time.year = 0;
                }
                break;
            }
            case 4: {
                /* Process UTC TimeOfWeek */
                ghandle->p.data.time.utc_tow = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 5: {
                /* Process UTC WeekNumber */
                ghandle->p.data.time.utc_wk = prv_parse_number(ghandle, NULL);
                break;
            }
            case 6: {
                /* Process UTC leap seconds */
                /*
                 * Accomodate a 2- or 3-digit leap second count
                 * a trailing 'D' means this is the firmware's default value.
                 */
                if (ghandle->p.term_pos < 2) {
                    ghandle->p.data.time.leap_sec = 0;
                } else if (ghandle->p.term_str[2] == 'D' || ghandle->p.term_str[2] == '\0') {
                    ghandle->p.data.time.leap_sec = 10U * CTN(ghandle->p.term_str[0]) + CTN(ghandle->p.term_str[1]);
                } else {
                    ghandle->p.data.time.leap_sec = 100U * CTN(ghandle->p.term_str[0])
                                                    + 10U * CTN(ghandle->p.term_str[1]) + CTN(ghandle->p.term_str[2]);
                }
                break;
            }
            case 7: {
                /* Process clock bias */
                ghandle->p.data.time.clk_bias = prv_parse_number(ghandle, NULL);
                break;
            }
            case 8: {
                /* Process clock drift */
                ghandle->p.data.time.clk_drift = prv_parse_float_number(ghandle, NULL);
                break;
            }
            case 9: {
                /* Process time pulse granularity */
                ghandle->p.data.time.tp_gran = prv_parse_number(ghandle, NULL);
                break;
            }
            default: break;
        }
#endif /* LWGPS_CFG_STATEMENT_PUBX_TIME */
#endif /* LWGPS_CFG_STATEMENT_PUBX */
    }
    return retval;
}

#if LWGPS_CFG_CRC
/**
 * \brief           Compare calculated CRC with received CRC
 * \param[in]       ghandle: GPS handle
 * \return          `1` on success, `0` otherwise
 */
static uint8_t
prv_check_crc(lwgps_t* ghandle) {
    uint8_t crc;

    /* Checksum must be present, with exactly 2 hex characters after the star */
    if (ghandle->p.state != LINE_STATE_CRC || ghandle->p.term_pos != 2 || !CIHN(ghandle->p.term_str[0])
        || !CIHN(ghandle->p.term_str[1])) {
        return 0;
    }
    crc = (uint8_t)((CHTN(ghandle->p.term_str[0]) & 0x0FU) << 0x04U)
          | (CHTN(ghandle->p.term_str[1]) & 0x0FU); /* Convert received CRC from string (hex) to number */
    if (ghandle->p.crc_calc != crc) {
        return 0;
    }
    return 1; /* They must match! */
}
#else
#define prv_check_crc(ghandle) (1)
#endif /* LWGPS_CFG_CRC */

/**
 * \brief           Copy temporary memory to user memory.
 *
 * \note            This function is called after a complete and valid NMEA sentence has been parsed.
 *                  It is always called, even during mid sequence of multiple lines of the same message block
 *                  (for example GSV or GSA messages)
 *
 * \param[in]       ghandle: GPS handle
 * \return          `1` on success, `0` otherwise
 */
static uint8_t
prv_copy_from_tmp_memory(lwgps_t* ghandle) {
    if (0) {
#if LWGPS_CFG_STATEMENT_GPGGA
    } else if (ghandle->p.stat == STAT_GGA) {
        ghandle->latitude = ghandle->p.data.gga.latitude;
        ghandle->longitude = ghandle->p.data.gga.longitude;
        ghandle->altitude = ghandle->p.data.gga.altitude;
        ghandle->geo_sep = ghandle->p.data.gga.geo_sep;
        ghandle->sats_in_use = ghandle->p.data.gga.sats_in_use;
        ghandle->fix = ghandle->p.data.gga.fix;
#if !LWGPS_CFG_STATEMENT_GPRMC
        ghandle->hours = ghandle->p.data.gga.hours;
        ghandle->minutes = ghandle->p.data.gga.minutes;
        ghandle->seconds = ghandle->p.data.gga.seconds;
        ghandle->time_valid = ghandle->p.data.gga.time_valid;
#endif /* !LWGPS_CFG_STATEMENT_GPRMC */
        ghandle->dgps_age = ghandle->p.data.gga.dgps_age;
#endif /* LWGPS_CFG_STATEMENT_GPGGA */
#if LWGPS_CFG_STATEMENT_GPGSA
    } else if (ghandle->p.stat == STAT_GSA) {
        ghandle->dop_h = ghandle->p.data.gsa.dop_h;
        ghandle->dop_p = ghandle->p.data.gsa.dop_p;
        ghandle->dop_v = ghandle->p.data.gsa.dop_v;
        ghandle->fix_mode = ghandle->p.data.gsa.fix_mode;

        /* First GSA of the block starts a new working list */
        if (ghandle->tmp.gsa.state == BLOCK_STATE_IDLE) {
            LWGPS_MEMSET(ghandle->tmp.gsa.satellites_ids, 0x00, sizeof(ghandle->tmp.gsa.satellites_ids));
            ghandle->tmp.gsa.satellites_ids_cnt = 0;
            ghandle->tmp.gsa.state = BLOCK_STATE_ACTIVE;
        }

        /* Append non-empty IDs of this statement (one statement per constellation) */
        if (ghandle->tmp.gsa.state == BLOCK_STATE_ACTIVE) {
            for (size_t idx = 0; idx < sizeof(ghandle->p.data.gsa.satellites_ids); ++idx) {
                if (ghandle->p.data.gsa.satellites_ids[idx] != 0
                    && ghandle->tmp.gsa.satellites_ids_cnt < sizeof(ghandle->tmp.gsa.satellites_ids)) {
                    ghandle->tmp.gsa.satellites_ids[ghandle->tmp.gsa.satellites_ids_cnt++] =
                        ghandle->p.data.gsa.satellites_ids[idx];
                }
            }
        }
#endif /* LWGPS_CFG_STATEMENT_GPGSA */
#if LWGPS_CFG_STATEMENT_GPGSV
    } else if (ghandle->p.stat == STAT_GSV) {
        /*
         * First message of the first series in the block starts new working data.
         * Block starting with any other message (e.g. after power-up) is aborted
         */
        if (ghandle->tmp.gsv.state == BLOCK_STATE_IDLE) {
            if (ghandle->p.data.gsv.stat_num == 1) {
#if LWGPS_CFG_STATEMENT_GPGSV_SAT_DET
                LWGPS_MEMSET(ghandle->tmp.gsv.sats_in_view_desc, 0x00, sizeof(ghandle->tmp.gsv.sats_in_view_desc));
#endif /* LWGPS_CFG_STATEMENT_GPGSV_SAT_DET */
                ghandle->tmp.gsv.sats_in_view = 0;
                ghandle->tmp.gsv.next_num = 0;
                ghandle->tmp.gsv.state = BLOCK_STATE_ACTIVE;
            } else {
                ghandle->tmp.gsv.state = BLOCK_STATE_ABORTED;
            }
        }

        /*
         * When we are active, process the current GSV message that has been parsed,
         * into the temporary storage with the list of all satellites in view so far.
         *
         * This gets accumulated across multiple GSV messages until the entire block is received,
         * and also across multiple series within the block (GPS, Glonass, ...).
         */
        if (ghandle->tmp.gsv.state == BLOCK_STATE_ACTIVE) {
#if LWGPS_CFG_STATEMENT_GPGSV_SAT_DET
            for (size_t idx = 0; idx < LWGPS_ARRAYSIZE(ghandle->p.data.gsv.sats); ++idx) {
                size_t sat_in_series = ((size_t)(ghandle->p.data.gsv.stat_num - 1) << 0x02U) + idx;
                size_t index = ghandle->tmp.gsv.sats_in_view + sat_in_series; /* Absolute index across all series */
                if (sat_in_series < ghandle->p.data.gsv.sats_in_view
                    && index < LWGPS_ARRAYSIZE(ghandle->tmp.gsv.sats_in_view_desc)) {
                    ghandle->tmp.gsv.sats_in_view_desc[index] = ghandle->p.data.gsv.sats[idx];
                }
            }
#endif /* LWGPS_CFG_STATEMENT_GPGSV_SAT_DET */

            /* Add this series' count once (when its last message completes), or expect the next message */
            if (ghandle->p.data.gsv.stat_num == ghandle->p.data.gsv.num_msgs) {
                ghandle->tmp.gsv.sats_in_view += ghandle->p.data.gsv.sats_in_view;
                ghandle->tmp.gsv.next_num = 0;
            } else {
                ghandle->tmp.gsv.next_num = ghandle->p.data.gsv.stat_num + 1;
                ghandle->tmp.gsv.num_msgs = ghandle->p.data.gsv.num_msgs;
                ghandle->tmp.gsv.series_sats = ghandle->p.data.gsv.sats_in_view;
                ghandle->tmp.gsv.talker[0] = ghandle->p.data.gsv.talker[0];
                ghandle->tmp.gsv.talker[1] = ghandle->p.data.gsv.talker[1];
            }
        }
#endif /* LWGPS_CFG_STATEMENT_GPGSV */
#if LWGPS_CFG_STATEMENT_GPRMC
    } else if (ghandle->p.stat == STAT_RMC) {
        ghandle->course = ghandle->p.data.rmc.course;
        ghandle->is_valid = ghandle->p.data.rmc.is_valid;
        ghandle->hours = ghandle->p.data.rmc.hours;
        ghandle->minutes = ghandle->p.data.rmc.minutes;
        ghandle->seconds = ghandle->p.data.rmc.seconds;
        ghandle->time_valid = ghandle->p.data.rmc.time_valid;
        ghandle->speed = ghandle->p.data.rmc.speed;
        ghandle->variation = ghandle->p.data.rmc.variation;
        ghandle->date = ghandle->p.data.rmc.date;
        ghandle->month = ghandle->p.data.rmc.month;
        ghandle->year = ghandle->p.data.rmc.year;
        ghandle->date_valid = ghandle->p.data.rmc.date_valid;
#endif /* LWGPS_CFG_STATEMENT_GPRMC */
#if LWGPS_CFG_STATEMENT_PUBX_TIME
    } else if (ghandle->p.stat == STAT_UBX_TIME) {
        ghandle->hours = ghandle->p.data.time.hours;
        ghandle->minutes = ghandle->p.data.time.minutes;
        ghandle->seconds = ghandle->p.data.time.seconds;
        ghandle->date = ghandle->p.data.time.date;
        ghandle->month = ghandle->p.data.time.month;
        ghandle->year = ghandle->p.data.time.year;
        ghandle->utc_tow = ghandle->p.data.time.utc_tow;
        ghandle->utc_wk = ghandle->p.data.time.utc_wk;
        ghandle->leap_sec = ghandle->p.data.time.leap_sec;
        ghandle->clk_bias = ghandle->p.data.time.clk_bias;
        ghandle->clk_drift = ghandle->p.data.time.clk_drift;
        ghandle->tp_gran = ghandle->p.data.time.tp_gran;
#endif /* LWGPS_CFG_STATEMENT_PUBX_TIME */
    }
    return 1;
}

/**
 * \brief           Init GPS handle
 * \param[in]       ghandle: GPS handle structure
 * \return          `1` on success, `0` otherwise
 */
uint8_t
lwgps_init(lwgps_t* ghandle) {
    LWGPS_MEMSET(ghandle, 0x00, sizeof(*ghandle)); /* Reset structure */
    return 1;
}

/**
 * \brief           Process NMEA data from GPS receiver
 * \param[in]       ghandle: GPS handle structure
 * \param[in]       data: Received data
 * \param[in]       len: Number of bytes to process
 * \param[in]       evt_fn: Event function to notify application layer.
 *                      This parameter is available only when \ref LWGPS_CFG_STATUS is enabled
 * \return          `1` on success, `0` otherwise
 */
uint8_t
lwgps_process(lwgps_t* ghandle, const void* data, size_t len
#if LWGPS_CFG_STATUS || __DOXYGEN__
              ,
              lwgps_process_fn evt_fn
#endif /* !LWGPS_CFG_STATUS */
) {
    const uint8_t* d_ptr = data;

    for (; len > 0; ++d_ptr, --len) {
        if (*d_ptr == '$') { /* Beginning of an entry? */
            LWGPS_MEMSET(&ghandle->p, 0x00, sizeof(ghandle->p));
            ghandle->p.state = LINE_STATE_DATA;
            TERM_ADD(ghandle, *d_ptr);
        } else if (ghandle->p.state == LINE_STATE_IDLE) {
            /* Ignore everything until start of next statement,
                we wait until valid $ sign starts */
        } else if (*d_ptr == '\r' || *d_ptr == '\n') { /* End of statement */
            /* No checksum field, last term is not yet parsed */
            if (ghandle->p.state == LINE_STATE_DATA) {
                TERM_PARSE(ghandle);
            }

            /* Checksum has priority over invalid data, as it may be the reason for it */
            if (!prv_check_crc(ghandle)) {
                prv_update_blocks(ghandle, 0);
                SEND_EVENT_STATUS(STAT_CHECKSUM_FAIL);
            } else if (ghandle->p.discard) {
                prv_update_blocks(ghandle, 1);
                SEND_EVENT_STATUS(STAT_INVALID_DATA);
            } else {
                /* All good = Copy memory from temporary to user memory */
                prv_update_blocks(ghandle, 1);
                prv_copy_from_tmp_memory(ghandle);
                SEND_EVENT_STATUS(ghandle->p.stat);
            }
            ghandle->p.state = LINE_STATE_IDLE; /* Statement is processed only once */
        } else if (ghandle->p.state == LINE_STATE_CRC) {
            /* Collect checksum, verified at the end of statement */
            TERM_ADD(ghandle, *d_ptr);
        } else if (*d_ptr == ',') { /* Term separator character */
            /*
             * Term separator indicates the end of the current term.
             * We need to:
             * - parse current term
             * - add char to CRC
             * - move to the next term.
             */
            TERM_PARSE(ghandle);
            CRC_ADD(ghandle, *d_ptr);
            TERM_NEXT(ghandle);
        } else if (*d_ptr == '*') {
            /*
             * Star indicates end of data that goes into CRC computation.
             * This is also end of the current term, so we:
             *
             * - Parse the current term
             * - Set state to CRC and start processing the data which will be computed
             *      at the "line end" character
             */
            TERM_PARSE(ghandle);
            ghandle->p.state = LINE_STATE_CRC;
            TERM_NEXT(ghandle);
        } else {
            /*
             * Regular character within a term
             * Add to CRC and term memory
             */
            CRC_ADD(ghandle, *d_ptr);
            TERM_ADD(ghandle, *d_ptr);
        }
    }
    return 1;
}

#if LWGPS_CFG_DISTANCE_BEARING || __DOXYGEN__

/**
 * \brief           Calculate distance and bearing between `2` latitude and longitude coordinates
 * \param[in]       las: Latitude start coordinate, in units of degrees
 * \param[in]       los: Longitude start coordinate, in units of degrees
 * \param[in]       lae: Latitude end coordinate, in units of degrees
 * \param[in]       loe: Longitude end coordinate, in units of degrees
 * \param[out]      d: Pointer to output distance in units of meters
 * \param[out]      b: Pointer to output bearing between start and end coordinate in relation to north in units of
 * degrees
 * \return          `1` on success, `0` otherwise
 */
uint8_t
lwgps_distance_bearing(lwgps_float_t las, lwgps_float_t los, lwgps_float_t lae, lwgps_float_t loe, lwgps_float_t* d,
                       lwgps_float_t* b) {
    lwgps_float_t df, dfi, a;

    if (d == NULL && b == NULL) {
        return 0;
    }

    /* Convert degrees to radians */
    df = D2R(lae - las);
    dfi = D2R(loe - los);
    las = D2R(las);
    los = D2R(los);
    lae = D2R(lae);
    loe = D2R(loe);

    /*
     * Calculate distance
     *
     * Calculated distance is absolute value in meters between 2 points on earth.
     */
    if (d != NULL) {
        /*
         * a = sin(df / 2)^2 + cos(las) * cos(lae) * sin(dfi / 2)^2
         * *d = RADIUS * 2 * atan(sqrt(a) / sqrt(1 - a)) * 1000 (for meters)
         */
#if LWGPS_CFG_DOUBLE
        a = FLT(sin(df * 0.5) * sin(df * 0.5) + sin(dfi * 0.5) * sin(dfi * 0.5) * cos(las) * cos(lae));
        *d = FLT(EARTH_RADIUS * 2.0 * atan2(sqrt(a), sqrt(1.0 - a)) * 1000.0);
#else  /* LWGPS_CFG_DOUBLE */
        a = FLT(sinf(df * 0.5f) * sinf(df * 0.5f) + sinf(dfi * 0.5f) * sinf(dfi * 0.5f) * cosf(las) * cosf(lae));
        *d = FLT(EARTH_RADIUS * 2.0f * atan2f(sqrtf(a), sqrtf(1.0f - a)) * 1000.0f);
#endif /* !LWGPS_CFG_DOUBLE */
    }

    /*
     * Calculate bearing
     *
     * Bearing is calculated from point 1 to point 2.
     * Result will tell us in which direction (according to north) we should move,
     * to reach point 2.
     *
     * Example:
     *      Bearing is 0 => move to north
     *      Bearing is 90 => move to east
     *      Bearing is 180 => move to south
     *      Bearing is 270 => move to west
     */
    if (b != NULL) {
#if LWGPS_CFG_DOUBLE
        df = FLT(sin(loe - los) * cos(lae));
        dfi = FLT(cos(las) * sin(lae) - sin(las) * cos(lae) * cos(loe - los));

        *b = R2D(atan2(df, dfi)); /* Calculate bearing and convert to degrees */
#else                             /* LWGPS_CFG_DOUBLE */
        df = FLT(sinf(loe - los) * cosf(lae));
        dfi = FLT(cosf(las) * sinf(lae) - sinf(las) * cosf(lae) * cosf(loe - los));

        *b = R2D(atan2f(df, dfi)); /* Calculate bearing and convert to degrees */
#endif                            /* !LWGPS_CFG_DOUBLE */
        if (*b < 0) {             /* Check for negative angle */
            *b += FLT(360);       /* Make bearing always positive */
        }
    }
    return 1;
}

#endif /* LWGPS_CFG_DISTANCE_BEARING || __DOXYGEN__ */

/**
 * \brief           Convert NMEA GPS speed (in knots = nautical mile per hour) to different speed format
 * \param[in]       sik: Speed in knots, received from GPS NMEA statement
 * \param[in]       ts: Target speed to convert to from knots
 * \return          Speed calculated from knots.
 *                  Pace units (time per distance) are inversely proportional to speed
 *                  and return `0` when speed is `0` (not moving)
 */
lwgps_float_t
lwgps_to_speed(lwgps_float_t sik, lwgps_speed_t ts) {
    switch (ts) {
        case LWGPS_SPEED_KPS: return FLT(sik * FLT(0.000514));
        case LWGPS_SPEED_KPH: return FLT(sik * FLT(1.852));
        case LWGPS_SPEED_MPS: return FLT(sik * FLT(0.5144));
        case LWGPS_SPEED_MPM: return FLT(sik * FLT(30.87));
        case LWGPS_SPEED_MIPS: return FLT(sik * FLT(0.0003197));
        case LWGPS_SPEED_MPH: return FLT(sik * FLT(1.151));
        case LWGPS_SPEED_FPS: return FLT(sik * FLT(1.688));
        case LWGPS_SPEED_FPM: return FLT(sik * FLT(101.3));
        case LWGPS_SPEED_MPK: return LWGPS_PACE(sik, 32.4);
        case LWGPS_SPEED_SPK: return LWGPS_PACE(sik, 1944.0);
        case LWGPS_SPEED_SP100M: return LWGPS_PACE(sik, 194.4);
        case LWGPS_SPEED_MIPM: return LWGPS_PACE(sik, 52.14);
        case LWGPS_SPEED_SPM: return LWGPS_PACE(sik, 3128.0);
        case LWGPS_SPEED_SP100Y: return LWGPS_PACE(sik, 177.7);
        case LWGPS_SPEED_SMPH: return FLT(sik * FLT(1.0));
        default: return 0;
    }
}
