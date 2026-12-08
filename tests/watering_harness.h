#ifndef WATERING_HARNESS_H
#define WATERING_HARNESS_H

/* Shared setup for the watering detector tests
 * (tests/analysis/test_watering_*.c).
 *
 * The detector (src/analysis/watering_detect.c) is pure logic: records go
 * in with gt_watering_feed, watering events come out through a callback.
 * A test declares a gt_watering_detector and a watering_recorder, calls
 * watering_start, feeds readings (watering_feed_values for a scripted
 * list, watering_feed_readings for a run of one value), then checks
 * rec.events[] and the detector's totals.
 *
 * It reuses soil_summary_harness.h's synthetic calibration and record
 * builders: dry 400, wet 1200 (span 800), readings 60 s apart from a UTC
 * midnight. With the default 30% rise, a watering must climb 240 above
 * the baseline median. Header-only (static inline). */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "log_record.h"
#include "soil_summary_harness.h"
#include "watering_detect.h"

/* 30% of the 800 span: the climb above the baseline that counts. */
#define WATERING_HARNESS_RISE_RAW 240u
/* Most events one test keeps. */
#define WATERING_HARNESS_MAX      16

/* Every event the detector raised, in order. */
typedef struct {
    gt_watered_event events[WATERING_HARNESS_MAX];
    size_t           event_total;
    int              overflowed;     /* 1 if more than WATERING_HARNESS_MAX arrived */
} watering_recorder;

/* The gt_watered_fn callback: keep a copy of the event. */
static inline void record_watered(void *ctx, const gt_watered_event *event)
{
    watering_recorder *rec = ctx;
    if (rec->event_total < WATERING_HARNESS_MAX) {
        rec->events[rec->event_total] = *event;
    } else {
        rec->overflowed = 1;
    }
    rec->event_total++;
}

/* Empty the recorder and start the detector with the defaults for dry 400
 * / wet 1200, events going to the recorder. Returns gt_watering_init's
 * status. */
static inline gt_status watering_start(gt_watering_detector *detector, watering_recorder *rec)
{
    memset(rec, 0, sizeof *rec);
    gt_watering_cfg cfg;
    gt_watering_cfg_default(&cfg, SOIL_HARNESS_DRY_RAW, SOIL_HARNESS_WET_RAW);
    return gt_watering_init(detector, &cfg, record_watered, rec);
}

/* Feed one record (a shorthand so tests read as a script). */
static inline void watering_feed_record(gt_watering_detector *detector, gt_record record)
{
    gt_watering_feed(detector, &record);
}

/* Feed `count` soil readings of `raw`, one soil period apart, the first at
 * start_us. Returns the time the next reading would be due, so runs chain. */
static inline uint64_t watering_feed_readings(gt_watering_detector *detector, uint64_t start_us,
                                              uint32_t count, uint32_t raw)
{
    uint64_t reading_us = start_us;
    /* Invariant: reading_index readings have been fed; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < count; reading_index++) {
        watering_feed_record(detector, soil_reading_rec(reading_us, raw));
        reading_us += SOIL_HARNESS_PERIOD_US;
    }
    return reading_us;
}

/* Feed the `count` readings in values[], one soil period apart, the first
 * at start_us. Returns the time the next reading would be due. */
static inline uint64_t watering_feed_values(gt_watering_detector *detector, uint64_t start_us,
                                            const uint32_t *values, size_t count)
{
    uint64_t reading_us = start_us;
    /* Invariant: values[0..value_index) have been fed; reading_us is the next one's time. */
    for (size_t value_index = 0; value_index < count; value_index++) {
        watering_feed_record(detector, soil_reading_rec(reading_us, values[value_index]));
        reading_us += SOIL_HARNESS_PERIOD_US;
    }
    return reading_us;
}

#endif
