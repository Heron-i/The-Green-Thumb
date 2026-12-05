/* The log verifier's spacing check (see verify_cadence.h).
 *
 * Purpose: turn the stored log into evidence that each sensor kept its
 * schedule: count the read-to-read spacings of one sensor and how many
 * fell outside period ± tolerance, skipping spacings that cross a GAP.
 * Tested by tests/verify/test_verify_cadence.c (VCD); log_verify_main.c
 * prints the result with --cadence. */
#include "verify_cadence.h"

#include <string.h>

#define US_PER_MS 1000

/* Start an empty tracker (see verify_cadence.h). */
void gt_verify_cadence_init(gt_verify_cadence *tracker, uint8_t sensor_id, uint32_t period_ms,
                            uint32_t tolerance_ms)
{
    if (tracker == NULL) {
        return;
    }
    memset(tracker, 0, sizeof *tracker);
    tracker->sensor_id = sensor_id;
    tracker->period_ms = period_ms;
    tracker->tolerance_ms = tolerance_ms;
}

/* 1 if `spacing_us` is within period ± tolerance, both ends included. */
static int on_period(const gt_verify_cadence *tracker, int64_t spacing_us)
{
    int64_t low_us = ((int64_t)tracker->period_ms - (int64_t)tracker->tolerance_ms) * US_PER_MS;
    int64_t high_us = ((int64_t)tracker->period_ms + (int64_t)tracker->tolerance_ms) * US_PER_MS;
    return spacing_us >= low_us && spacing_us <= high_us;
}

/* Count one measured spacing, ended by `record`. */
static void note_spacing(gt_verify_cadence *tracker, int64_t spacing_us, const gt_record *record)
{
    if (tracker->intervals == 0 || spacing_us < tracker->min_us) {
        tracker->min_us = spacing_us;
    }
    if (tracker->intervals == 0 || spacing_us > tracker->max_us) {
        tracker->max_us = spacing_us;
    }
    tracker->intervals++;
    if (!on_period(tracker, spacing_us)) {
        tracker->off_period++;
        if (!tracker->has_off) {
            tracker->has_off = 1;
            tracker->first_off_seq = record->seq;
        }
    }
}

/* Take the log's next record (see verify_cadence.h). */
void gt_verify_cadence_add(gt_verify_cadence *tracker, const gt_record *record)
{
    if (tracker == NULL || record == NULL) {
        return;
    }
    if (record->type == GT_REC_GAP) {
        /* Readings of this sensor are knowingly missing: don't measure across. */
        if (record->sensor_id == tracker->sensor_id || record->sensor_id == GT_SENSOR_ALL) {
            tracker->gap_since_prev = 1;
        }
        return;
    }
    if (record->type != GT_REC_DATA || record->sensor_id != tracker->sensor_id) {
        return;
    }
    tracker->data_records++;
    if (tracker->has_prev) {
        if (tracker->gap_since_prev) {
            tracker->skipped_pairs++;
        } else {
            /* Unsigned difference, then cast: a timestamp that went
             * backwards comes out negative instead of huge. */
            note_spacing(tracker, (int64_t)(record->timestamp_us - tracker->prev_us), record);
        }
    }
    tracker->has_prev = 1;
    tracker->gap_since_prev = 0;
    tracker->prev_us = record->timestamp_us;
}
