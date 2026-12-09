#ifndef WEB_FIXTURE_H
#define WEB_FIXTURE_H

/* Shared helpers for the web dashboard tests (tests/web/): build scripted
 * records and feed them to a gt_web_status, so each test reads as a short
 * story of readings instead of struct literals. Times are µs since the
 * epoch; WEB_T0 is a UTC midnight, so day boundaries are easy to place. */
#include <string.h>

#include "analysis.h"
#include "web_status.h"

#define WEB_SEC_US   1000000ull
#define WEB_MIN_US   (60ull * WEB_SEC_US)
#define WEB_HOUR_US  (60ull * WEB_MIN_US)
#define WEB_DAY_US   GT_ANALYSIS_DAY_US
#define WEB_T0       (20000ull * WEB_DAY_US)   /* 2024-10-04 00:00 UTC */

/* The light raw count that reads as exactly `lux` (lux = raw / 1.2). */
#define WEB_RAW_FOR_LUX(lux) ((uint32_t)((lux) * 6u / 5u))

static uint32_t web_fixture_seq;   /* each record gets the next seq, like the hub */

static inline gt_record web_data(uint8_t sensor_id, uint64_t timestamp_us, uint32_t raw)
{
    gt_record record = { .type = GT_REC_DATA, .sensor_id = sensor_id, .seq = ++web_fixture_seq,
                         .timestamp_us = timestamp_us, .value = raw };
    return record;
}

static inline gt_record web_gap(uint8_t sensor_id, uint64_t timestamp_us, uint32_t missed)
{
    gt_record record = { .type = GT_REC_GAP, .sensor_id = sensor_id, .seq = ++web_fixture_seq,
                         .timestamp_us = timestamp_us, .value = missed };
    return record;
}

static inline void web_feed_data(gt_web_status *status, uint8_t sensor_id, uint64_t timestamp_us,
                                 uint32_t raw)
{
    gt_record record = web_data(sensor_id, timestamp_us, raw);
    gt_web_status_feed(status, &record);
}

/* `count` soil readings of `raw`, one per minute from start_us. */
static inline void web_feed_soil_run(gt_web_status *status, uint64_t start_us, uint32_t count,
                                     uint32_t raw)
{
    /* Invariant: readings 0..reading-1 have been fed. */
    for (uint32_t reading = 0; reading < count; reading++) {
        web_feed_data(status, GT_SENSOR_SOIL, start_us + reading * WEB_MIN_US, raw);
    }
}

/* `count` light readings of `raw`, one per second from start_us. */
static inline void web_feed_light_run(gt_web_status *status, uint64_t start_us, uint32_t count,
                                      uint32_t raw)
{
    /* Invariant: readings 0..reading-1 have been fed. */
    for (uint32_t reading = 0; reading < count; reading++) {
        web_feed_data(status, GT_SENSOR_LIGHT, start_us + reading * WEB_SEC_US, raw);
    }
}

/* Fixed soil thresholds the scripted readings here are written against
 * (dry below 400, wet above 1200, hysteresis 40), like analysis_harness.h.
 * Not the calibrated defaults (notes/Calibration.md), so a recalibration
 * doesn't change what these tests prove. */
#define WEB_TEST_DRY_RAW        400u
#define WEB_TEST_WET_RAW        1200u
#define WEB_TEST_HYSTERESIS_RAW 40u

/* A status with the engine defaults and the fixed test soil thresholds. */
static inline void web_status_default(gt_web_status *status)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.soil_dry_raw = WEB_TEST_DRY_RAW;
    cfg.soil_wet_raw = WEB_TEST_WET_RAW;
    cfg.hysteresis_raw = WEB_TEST_HYSTERESIS_RAW;
    gt_web_status_init(status, &cfg);
}

/* 1 if `text` starts with `prefix`. */
static inline int web_starts_with(const char *text, const char *prefix)
{
    return text != NULL && strncmp(text, prefix, strlen(prefix)) == 0;
}

#endif
