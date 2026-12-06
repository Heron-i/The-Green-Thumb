#ifndef SOIL_SUMMARY_H
#define SOIL_SUMMARY_H

#include <stdint.h>
#include "ipc.h"
#include "log_record.h"

/* Soil drift and watering response from the stored log (DESIGN.md
 * "Sensor accuracy": Watering response and Drift rows). Pure logic like
 * analysis.h: feed records in log order, results come out through two
 * callbacks.
 *
 * Drift: one gt_soil_hour per UTC hour with soil readings (the hour's mean,
 * lowest and highest raw count), plus totals over the run: first and last hour's mean and the
 * largest change between two consecutive hours, so a step change stands
 * out. Whether a step is "explained by the environment" is a person's
 * call; this only finds it.
 *
 * Watering response: a rise starts when a reading is at least
 * GT_SOIL_RISE_START_PCT of the dry..wet span above the one before it. It
 * runs while readings keep going up (at most GT_SOIL_RISE_MAX_SAMPLES) and
 * ends at the first lower reading, a soil GAP, or the cap. Each rise is
 * reported with how many samples it took to climb half the dry..wet span
 * from its starting reading. DESIGN.md's target: halfway within 2 samples
 * (<= 2 min). A watering that never shows up as a rise is a failure too,
 * so check the rise list against when the pot was actually watered. */

#define GT_SOIL_RISE_START_PCT   10u   /* of the dry..wet span, between two readings */
#define GT_SOIL_RISE_MAX_SAMPLES 10u
#define GT_SOIL_HALFWAY_SAMPLES  2u    /* DESIGN.md: halfway within 2 soil samples */

#define GT_SOIL_HOUR_US (3600ull * 1000000u)

typedef struct {
    uint64_t hour_start_us;
    double   mean_raw;
    uint32_t count;
    uint32_t min_raw;           /* the hour's lowest reading */
    uint32_t max_raw;           /* the hour's highest reading */
} gt_soil_hour;

typedef struct {
    uint64_t start_us;          /* the reading before the rise */
    uint32_t from_raw;
    uint32_t peak_raw;
    uint32_t samples;           /* readings in the rise after start */
    uint32_t halfway_samples;   /* readings to climb half the span; 0 = never did */
    int      halfway_ok;        /* 1 if 1 <= halfway_samples <= GT_SOIL_HALFWAY_SAMPLES */
} gt_watering_event;

typedef void (*gt_soil_hour_fn)(void *ctx, const gt_soil_hour *hour);
typedef void (*gt_watering_fn)(void *ctx, const gt_watering_event *event);

/* The summary's state: public, no malloc. Declare, init, feed, finish. */
typedef struct {
    uint32_t          dry_raw, wet_raw;
    gt_soil_hour_fn   hour_fn;
    gt_watering_fn    watering_fn;
    void             *ctx;
    /* the open hour */
    int               hour_open;
    uint64_t          hour_index;
    double            hour_sum;
    uint32_t          hour_count;
    uint32_t          hour_min, hour_max;   /* lowest / highest reading this hour */
    /* drift totals over the hours reported so far */
    uint32_t          hours;
    double            first_mean, last_mean, max_step;
    /* watering */
    int               has_prev;     /* prev_raw is the reading just before, no gap since */
    uint32_t          prev_raw;
    uint64_t          prev_us;
    int               rising;
    gt_watering_event rise;
    uint32_t          watering_events, watering_ok;
} gt_soil_summary;

/* Start a summary for the calibration constants dry_raw < wet_raw.
 * Either callback may be NULL (that output is skipped). GT_ERR_INVAL,
 * with *summary untouched, for NULL summary or wet_raw <= dry_raw. */
gt_status gt_soil_summary_init(gt_soil_summary *summary, uint32_t dry_raw, uint32_t wet_raw,
                               gt_soil_hour_fn hour_fn, gt_watering_fn watering_fn, void *ctx);

/* Take the next record in log order; only soil records (and GAPs for all
 * sensors) matter. NULL is a no-op. */
void gt_soil_summary_feed(gt_soil_summary *summary, const gt_record *record);

/* End of log: report the open hour and any rise still in progress. A
 * second call does nothing. NULL is a no-op. */
void gt_soil_summary_finish(gt_soil_summary *summary);

#endif
