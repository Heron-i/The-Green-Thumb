/* Automatic watering detection (see watering_detect.h).
 *
 * Purpose: tell "someone watered the plant" apart from sensor noise, a
 * spike or missing data, so the notifier can confirm a watering exactly
 * once. Pure logic over record timestamps, like analysis.c and
 * soil_summary.c: no clock, no files, no printing. */
#include "watering_detect.h"

#include <stddef.h>
#include <string.h>

void gt_watering_cfg_default(gt_watering_cfg *cfg, uint32_t dry_raw, uint32_t wet_raw)
{
    if (cfg == NULL) {
        return;
    }
    cfg->dry_raw = dry_raw;
    cfg->wet_raw = wet_raw;
    cfg->rise_pct = GT_WATERING_RISE_PCT;
    cfg->baseline_readings = GT_WATERING_BASELINE_READINGS;
    cfg->confirm_readings = GT_WATERING_CONFIRM_READINGS;
    cfg->lockout_us = GT_WATERING_LOCKOUT_US;
}

/* 1 if a window of `readings` fits the fixed arrays and isn't empty. */
static int window_ok(uint32_t readings)
{
    return readings >= 1u && readings <= GT_WATERING_WINDOW_MAX;
}

gt_status gt_watering_init(gt_watering_detector *detector, const gt_watering_cfg *cfg,
                           gt_watered_fn event_fn, void *ctx)
{
    if (detector == NULL || cfg == NULL || event_fn == NULL || cfg->wet_raw <= cfg->dry_raw
        || cfg->rise_pct == 0u || cfg->rise_pct > 100u
        || !window_ok(cfg->baseline_readings) || !window_ok(cfg->confirm_readings)) {
        return GT_ERR_INVAL;
    }
    memset(detector, 0, sizeof *detector);
    detector->cfg = *cfg;
    detector->event_fn = event_fn;
    detector->ctx = ctx;
    detector->rise_raw = (cfg->wet_raw - cfg->dry_raw) * cfg->rise_pct / 100u;
    return GT_OK;
}

/* The median (middle value once sorted) of values[0..count), count >= 1.
 * For an even count it is the lower of the two middle values. Sorts a
 * local copy, so values[] is left as it was. */
static uint32_t median_of(const uint32_t *values, uint32_t count)
{
    uint32_t sorted[GT_WATERING_WINDOW_MAX];
    memcpy(sorted, values, count * sizeof sorted[0]);
    /* Insertion sort. Invariant: sorted[0..next_index) is in ascending order. */
    for (uint32_t next_index = 1; next_index < count; next_index++) {
        uint32_t value = sorted[next_index];
        uint32_t slot = next_index;
        /* Invariant: sorted[slot+1..next_index] are all greater than value. */
        while (slot > 0 && sorted[slot - 1] > value) {
            sorted[slot] = sorted[slot - 1];
            slot--;
        }
        sorted[slot] = value;
    }
    return sorted[(count - 1u) / 2u];
}

/* Add a reading to the baseline ring, dropping the oldest once full. */
static void baseline_push(gt_watering_detector *detector, uint32_t raw)
{
    detector->baseline[detector->baseline_next] = raw;
    detector->baseline_next = (detector->baseline_next + 1u) % detector->cfg.baseline_readings;
    if (detector->baseline_count < detector->cfg.baseline_readings) {
        detector->baseline_count++;
    }
}

/* Forget the baseline: the next readings build a new one. */
static void baseline_clear(gt_watering_detector *detector)
{
    detector->baseline_count = 0;
    detector->baseline_next = 0;
}

/* A candidate is being confirmed and `raw` is the next soil reading. */
static void confirm_reading(gt_watering_detector *detector, uint32_t raw, uint64_t now_us)
{
    if (raw < detector->pending.threshold_raw) {
        /* It didn't stay up: a spike. This reading is ordinary again. */
        detector->candidate = 0;
        detector->spikes_rejected++;
        baseline_push(detector, raw);
        return;
    }
    detector->confirm[detector->confirm_count++] = raw;
    if (detector->confirm_count < detector->cfg.confirm_readings) {
        return;
    }
    gt_watered_event event = detector->pending;
    event.confirmed_us = now_us;
    event.after_raw = median_of(detector->confirm, detector->confirm_count);
    detector->candidate = 0;
    detector->events++;
    /* One session: the old baseline is the dry level, and nothing new may
     * start until the lockout ends. */
    baseline_clear(detector);
    detector->locked = 1;
    detector->lockout_until_us = event.start_us + detector->cfg.lockout_us;
    detector->event_fn(detector->ctx, &event);
}

/* One soil DATA reading. */
static void soil_reading(gt_watering_detector *detector, uint32_t raw, uint64_t now_us)
{
    if (detector->locked && now_us >= detector->lockout_until_us) {
        detector->locked = 0;
    }
    if (detector->candidate) {
        confirm_reading(detector, raw, now_us);
        return;
    }
    if (!detector->locked && detector->baseline_count == detector->cfg.baseline_readings) {
        uint32_t before_raw = median_of(detector->baseline, detector->baseline_count);
        uint32_t threshold_raw = before_raw + detector->rise_raw;
        if (raw >= threshold_raw) {
            detector->candidate = 1;
            detector->confirm_count = 0;
            detector->pending = (gt_watered_event){ .start_us = now_us,
                                                    .before_raw = before_raw,
                                                    .threshold_raw = threshold_raw };
            return;   /* a candidate never joins the baseline */
        }
    }
    baseline_push(detector, raw);
}

void gt_watering_feed(gt_watering_detector *detector, const gt_record *record)
{
    if (detector == NULL || record == NULL) {
        return;
    }
    if (record->type == GT_REC_GAP) {
        if (record->sensor_id == GT_SENSOR_SOIL || record->sensor_id == GT_SENSOR_ALL) {
            /* Missing readings: no rise may be judged across them. */
            baseline_clear(detector);
            detector->candidate = 0;
            detector->gap_resets++;
        }
        return;
    }
    if (record->type != GT_REC_DATA || record->sensor_id != GT_SENSOR_SOIL) {
        return;
    }
    soil_reading(detector, record->value, record->timestamp_us);
}
