/* Soil drift and watering response (see soil_summary.h).
 *
 * Purpose: the two soil accuracy rows that need readings over time rather
 * than one probe run. Hourly means show drift and step changes; rises
 * between consecutive readings show how fast watering reaches the sensor.
 * Pure logic over record timestamps, like analysis.c. */
#include "soil_summary.h"

#include <stddef.h>
#include <string.h>

gt_status gt_soil_summary_init(gt_soil_summary *summary, uint32_t dry_raw, uint32_t wet_raw,
                               gt_soil_hour_fn hour_fn, gt_watering_fn watering_fn, void *ctx)
{
    if (summary == NULL || wet_raw <= dry_raw) {
        return GT_ERR_INVAL;
    }
    memset(summary, 0, sizeof *summary);
    summary->dry_raw = dry_raw;
    summary->wet_raw = wet_raw;
    summary->hour_fn = hour_fn;
    summary->watering_fn = watering_fn;
    summary->ctx = ctx;
    return GT_OK;
}

/* Report the open hour's mean and fold it into the drift totals. */
static void close_hour(gt_soil_summary *summary)
{
    if (!summary->hour_open || summary->hour_count == 0) {
        summary->hour_open = 0;
        return;
    }
    gt_soil_hour hour = { .hour_start_us = summary->hour_index * GT_SOIL_HOUR_US,
                          .mean_raw = summary->hour_sum / summary->hour_count,
                          .count = summary->hour_count,
                          .min_raw = summary->hour_min,
                          .max_raw = summary->hour_max };
    if (summary->hours == 0) {
        summary->first_mean = hour.mean_raw;
    } else {
        double step = hour.mean_raw - summary->last_mean;
        if (step < 0.0) {
            step = -step;
        }
        if (step > summary->max_step) {
            summary->max_step = step;
        }
    }
    summary->last_mean = hour.mean_raw;
    summary->hours++;
    if (summary->hour_fn != NULL) {
        summary->hour_fn(summary->ctx, &hour);
    }
    summary->hour_open = 0;
}

/* Add one reading to its UTC hour (sum, count, lowest and highest),
 * closing the previous hour first. */
static void add_to_hour(gt_soil_summary *summary, uint32_t raw, uint64_t now_us)
{
    uint64_t now_hour = now_us / GT_SOIL_HOUR_US;
    if (summary->hour_open && now_hour != summary->hour_index) {
        close_hour(summary);
    }
    if (!summary->hour_open) {
        summary->hour_open = 1;
        summary->hour_index = now_hour;
        summary->hour_sum = 0.0;
        summary->hour_count = 0;
        summary->hour_min = raw;   /* the first reading is both extremes so far */
        summary->hour_max = raw;
    }
    if (raw < summary->hour_min) {
        summary->hour_min = raw;
    }
    if (raw > summary->hour_max) {
        summary->hour_max = raw;
    }
    summary->hour_sum += raw;
    summary->hour_count++;
}

/* Report the rise in progress, if any, and stop tracking it. */
static void end_rise(gt_soil_summary *summary)
{
    if (!summary->rising) {
        return;
    }
    gt_watering_event *rise = &summary->rise;
    rise->halfway_ok = rise->halfway_samples >= 1
                       && rise->halfway_samples <= GT_SOIL_HALFWAY_SAMPLES;
    summary->watering_events++;
    summary->watering_ok += (uint32_t)rise->halfway_ok;
    if (summary->watering_fn != NULL) {
        summary->watering_fn(summary->ctx, rise);
    }
    summary->rising = 0;
}

/* Follow rises from one reading to the next (soil_summary.h). */
static void track_rise(gt_soil_summary *summary, uint32_t raw, uint64_t now_us)
{
    uint32_t span = summary->wet_raw - summary->dry_raw;
    uint32_t start_step = span * GT_SOIL_RISE_START_PCT / 100u;
    uint32_t half_span = span / 2u;

    if (summary->rising) {
        gt_watering_event *rise = &summary->rise;
        if (raw < rise->peak_raw) {
            end_rise(summary);
        } else {
            rise->samples++;
            rise->peak_raw = raw;
            if (rise->halfway_samples == 0 && raw >= rise->from_raw + half_span) {
                rise->halfway_samples = rise->samples;
            }
            if (rise->samples >= GT_SOIL_RISE_MAX_SAMPLES) {
                end_rise(summary);
            }
        }
    } else if (summary->has_prev && raw >= summary->prev_raw + start_step) {
        summary->rising = 1;
        summary->rise = (gt_watering_event){ .start_us = summary->prev_us,
                                             .from_raw = summary->prev_raw,
                                             .peak_raw = raw, .samples = 1 };
        if (raw >= summary->prev_raw + half_span) {
            summary->rise.halfway_samples = 1;
        }
    }
    summary->has_prev = 1;
    summary->prev_raw = raw;
    summary->prev_us = now_us;
}

void gt_soil_summary_feed(gt_soil_summary *summary, const gt_record *record)
{
    if (summary == NULL || record == NULL) {
        return;
    }
    if (record->type == GT_REC_GAP) {
        if (record->sensor_id == GT_SENSOR_SOIL || record->sensor_id == GT_SENSOR_ALL) {
            /* Missing readings: a rise can't be followed across them. */
            end_rise(summary);
            summary->has_prev = 0;
        }
        return;
    }
    if (record->sensor_id != GT_SENSOR_SOIL) {
        return;
    }
    add_to_hour(summary, record->value, record->timestamp_us);
    track_rise(summary, record->value, record->timestamp_us);
}

void gt_soil_summary_finish(gt_soil_summary *summary)
{
    if (summary == NULL) {
        return;
    }
    close_hour(summary);
    end_rise(summary);
}
