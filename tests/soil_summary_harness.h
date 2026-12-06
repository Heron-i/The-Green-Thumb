#ifndef SOIL_SUMMARY_HARNESS_H
#define SOIL_SUMMARY_HARNESS_H

/* Shared setup for the soil summary tests (tests/analysis/test_soil_summary_*.c).
 *
 * soil_summary (src/analysis/soil_summary.c) is pure logic: records go in
 * with gt_soil_summary_feed, hourly means and watering rises come out
 * through two callbacks. So a test needs no fakes: it builds gt_record
 * structs by hand, feeds them, and checks what the recorder below caught
 * plus the drift totals kept in the gt_soil_summary itself.
 *
 * A test declares a gt_soil_summary and a soil_recorder on the stack,
 * calls soil_summary_start, feeds readings (feed_soil_readings for a run
 * of one value, feed_soil_values for a scripted list), then checks
 * rec.hours[] / rec.events[] and the summary's totals.
 *
 * Synthetic calibration: dry 400, wet 1200, so the dry..wet span is 800,
 * a rise starts on a step of 80 (10%) and "halfway" is a climb of 400.
 * Readings are 60 s apart (the soil period) from a UTC midnight base.
 *
 * Header-only (static inline) like analysis_harness.h. Its record
 * builders have different names from that header's, so a test could
 * include both. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "log_record.h"
#include "soil_summary.h"

#define SOIL_HARNESS_DRY_RAW   400u
#define SOIL_HARNESS_WET_RAW   1200u
#define SOIL_HARNESS_PERIOD_US 60000000ull                    /* 60 s */
#define SOIL_HARNESS_HOUR_US   GT_SOIL_HOUR_US
/* Day 20000 since 1970 at 00:00 UTC, so T0 + n hours is always an hour start. */
#define SOIL_HARNESS_T0_US     (20000ull * 86400ull * 1000000ull)
/* Most hours / rises one test keeps (the longest script has 72 hours). */
#define SOIL_HARNESS_MAX       128

/* Every hour and rise the summary reported, in order. */
typedef struct {
    gt_soil_hour      hours[SOIL_HARNESS_MAX];
    size_t            hour_total;           /* size_t: an unsigned count type */
    int               hours_overflowed;     /* 1 if more than SOIL_HARNESS_MAX hours arrived */
    gt_watering_event events[SOIL_HARNESS_MAX];
    size_t            event_total;
    int               events_overflowed;
} soil_recorder;

/* The gt_soil_hour_fn callback: keep a copy of the hour. `ctx` is the
 * recorder's address, passed as a `void *` (a pointer to anything). */
static inline void record_soil_hour(void *ctx, const gt_soil_hour *hour)
{
    soil_recorder *rec = ctx;
    if (rec->hour_total < SOIL_HARNESS_MAX) {
        rec->hours[rec->hour_total] = *hour;
    } else {
        rec->hours_overflowed = 1;
    }
    rec->hour_total++;
}

/* The gt_watering_fn callback: keep a copy of the rise. */
static inline void record_watering(void *ctx, const gt_watering_event *event)
{
    soil_recorder *rec = ctx;
    if (rec->event_total < SOIL_HARNESS_MAX) {
        rec->events[rec->event_total] = *event;
    } else {
        rec->events_overflowed = 1;
    }
    rec->event_total++;
}

/* Empty the recorder and start the summary with dry 400 / wet 1200 and
 * both callbacks going to it. Returns gt_soil_summary_init's status. */
static inline gt_status soil_summary_start(gt_soil_summary *summary, soil_recorder *rec)
{
    memset(rec, 0, sizeof *rec);
    return gt_soil_summary_init(summary, SOIL_HARNESS_DRY_RAW, SOIL_HARNESS_WET_RAW,
                                record_soil_hour, record_watering, rec);
}

/* A soil DATA record: one reading `raw` at `timestamp_us`. The
 * `(gt_record){ .field = ... }` form sets the named fields and zeroes the rest. */
static inline gt_record soil_reading_rec(uint64_t timestamp_us, uint32_t raw)
{
    return (gt_record){ .type = GT_REC_DATA, .sensor_id = GT_SENSOR_SOIL,
                        .timestamp_us = timestamp_us, .value = raw };
}

/* A GAP record: `missed` readings from `sensor_id` (or GT_SENSOR_ALL)
 * never arrived, starting at `timestamp_us`. */
static inline gt_record soil_gap_rec(uint8_t sensor_id, uint64_t timestamp_us, uint32_t missed)
{
    return (gt_record){ .type = GT_REC_GAP, .sensor_id = sensor_id,
                        .timestamp_us = timestamp_us, .value = missed };
}

/* Feed one record (a shorthand so tests read as a script). */
static inline void feed_soil_record(gt_soil_summary *summary, gt_record record)
{
    gt_soil_summary_feed(summary, &record);
}

/* Feed `count` soil readings of `raw`, one soil period apart, the first at
 * start_us. Returns the time the next reading would be due, so runs chain. */
static inline uint64_t feed_soil_readings(gt_soil_summary *summary, uint64_t start_us,
                                          uint32_t count, uint32_t raw)
{
    uint64_t reading_us = start_us;
    /* Invariant: reading_index readings have been fed; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < count; reading_index++) {
        feed_soil_record(summary, soil_reading_rec(reading_us, raw));
        reading_us += SOIL_HARNESS_PERIOD_US;
    }
    return reading_us;
}

/* Feed the `count` readings in values[], one soil period apart, the first
 * at start_us. Returns the time the next reading would be due. */
static inline uint64_t feed_soil_values(gt_soil_summary *summary, uint64_t start_us,
                                        const uint32_t *values, size_t count)
{
    uint64_t reading_us = start_us;
    /* Invariant: values[0..value_index) have been fed; reading_us is the next one's time. */
    for (size_t value_index = 0; value_index < count; value_index++) {
        feed_soil_record(summary, soil_reading_rec(reading_us, values[value_index]));
        reading_us += SOIL_HARNESS_PERIOD_US;
    }
    return reading_us;
}

/* How many entries a fixed-size array has (sizeof whole / sizeof one). */
#define SOIL_COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

#endif
