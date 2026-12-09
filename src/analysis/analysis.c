/* The plant-care analysis engine (see analysis.h).
 *
 * Purpose: turn the stored record stream into plant-care alerts with the
 * rules analysis.h lists. Everything is driven by record timestamps, so a
 * replay of a 72 h log runs in well under a second and gives the same
 * alerts every time. Nothing here reads a clock or a file: log_read.c
 * walks the log and plant_analyze_main.c prints the alerts. */
#include "analysis.h"

#include <stddef.h>
#include <string.h>

#include "light_sensor.h"   /* gt_light_raw_to_lux: the one raw -> lux formula */

/* Most empty days reported for one jump in time (a clock that leapt
 * ahead), so a bad timestamp can't flood the output. */
#define MAX_SKIPPED_DAYS 31u

/* Alert names, in gt_alert_kind order. */
static const char *const alert_names[GT_ALERT_KIND_COUNT] = {
    "soil_dry", "soil_dry_cleared", "soil_overwatered", "soil_overwatered_cleared",
    "low_light", "analysis_insufficient_data", "sensor_offline", "sensor_online",
};

const char *gt_alert_name(gt_alert_kind kind)
{
    return (unsigned)kind < GT_ALERT_KIND_COUNT ? alert_names[kind] : NULL;
}

void gt_analysis_cfg_default(gt_analysis_cfg *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->soil_dry_raw = GT_ANALYSIS_SOIL_DRY_RAW;
    cfg->soil_wet_raw = GT_ANALYSIS_SOIL_WET_RAW;
    cfg->hysteresis_raw = GT_ANALYSIS_HYSTERESIS_RAW;
    cfg->confirm_readings = GT_ANALYSIS_CONFIRM_READINGS;
    cfg->overwatered_us = GT_ANALYSIS_OVERWATERED_US;
    cfg->low_light_lux_hours = GT_ANALYSIS_LOW_LIGHT_LUX_HOURS;
    cfg->insufficient_pct = GT_ANALYSIS_INSUFFICIENT_PCT;
    cfg->light_period_us = GT_ANALYSIS_LIGHT_PERIOD_US;
    cfg->soil_period_us = GT_ANALYSIS_SOIL_PERIOD_US;
    cfg->light_timeout_us = GT_ANALYSIS_LIGHT_TIMEOUT_US;
    cfg->soil_timeout_us = GT_ANALYSIS_SOIL_TIMEOUT_US;
}

gt_status gt_analysis_init(gt_analysis *analysis, const gt_analysis_cfg *cfg,
                           gt_alert_fn alert_fn, void *alert_ctx)
{
    if (analysis == NULL || cfg == NULL || alert_fn == NULL
        || cfg->soil_wet_raw <= cfg->soil_dry_raw || cfg->confirm_readings == 0
        || cfg->insufficient_pct > 100u || cfg->light_period_us == 0
        || cfg->soil_period_us == 0) {
        return GT_ERR_INVAL;
    }
    memset(analysis, 0, sizeof *analysis);
    analysis->cfg = *cfg;
    analysis->alert_fn = alert_fn;
    analysis->alert_ctx = alert_ctx;
    return GT_OK;
}

/* Count an alert and hand it to the caller. */
static void raise_alert(gt_analysis *analysis, gt_alert_kind kind, uint8_t sensor_id,
                        uint64_t timestamp_us, uint32_t value)
{
    const gt_alert alert = { .kind = kind, .sensor_id = sensor_id,
                             .timestamp_us = timestamp_us, .value = value };
    analysis->alert_counts[kind]++;
    analysis->alert_fn(analysis->alert_ctx, &alert);
}

/* sensor_offline for a sensor whose last DATA is older than its timeout
 * at now_us; raised at the moment the timeout ran out. */
static void check_timeout(gt_analysis *analysis, gt_analysis_track *track, uint8_t sensor_id,
                          uint64_t timeout_us, uint64_t now_us)
{
    if (track->has_data && !track->offline && now_us > track->last_data_us + timeout_us) {
        track->offline = 1;
        raise_alert(analysis, GT_ALERT_SENSOR_OFFLINE, sensor_id,
                    track->last_data_us + timeout_us, 0);
    }
}

/* Judge a partial UTC day (the log started or stopped during it), whose
 * observation window is window_us long: insufficient data when light
 * readings are missing inside the window, otherwise nothing is raised and
 * the day is only counted. Never scaled up to a full day. */
static void judge_partial_day(gt_analysis *analysis, uint64_t day_end_us, uint64_t covered_us,
                              uint64_t window_us)
{
    if (window_us == 0) {
        return;   /* nothing of this day was observed */
    }
    uint64_t window_pct = covered_us >= window_us ? 100u : covered_us * 100u / window_us;
    if (window_pct < 100u - analysis->cfg.insufficient_pct) {
        raise_alert(analysis, GT_ALERT_INSUFFICIENT_DATA, GT_SENSOR_LIGHT, day_end_us,
                    (uint32_t)window_pct);
        return;
    }
    analysis->partial_days++;
}

/* Judge one finished UTC day's light. The day's observation window ends
 * at the earlier of the day's end and window_end_us (where the log got
 * to). A partial day goes to judge_partial_day. A complete day gives
 * insufficient data when too little of it was covered, otherwise
 * low_light when its total (scaled up for the missing part) is under the
 * threshold. Alerts are stamped at the day's end, when the answer became
 * known. */
static void judge_day(gt_analysis *analysis, uint64_t day_index, double lux_hours,
                      uint64_t covered_us, uint64_t window_end_us)
{
    uint64_t day_start_us = day_index * GT_ANALYSIS_DAY_US;
    uint64_t day_end_us = day_start_us + GT_ANALYSIS_DAY_US;
    uint64_t window_start_us = analysis->first_us > day_start_us ? analysis->first_us : day_start_us;
    uint64_t window_stop_us = window_end_us < day_end_us ? window_end_us : day_end_us;
    /* Compared before subtracting: uint64_t can't go negative, it would wrap. */
    uint64_t window_us = window_stop_us > window_start_us ? window_stop_us - window_start_us : 0;
    if (window_us + analysis->cfg.light_period_us < GT_ANALYSIS_DAY_US) {
        judge_partial_day(analysis, day_end_us, covered_us, window_us);
        return;
    }

    uint64_t covered_pct = covered_us >= GT_ANALYSIS_DAY_US
                               ? 100u : covered_us * 100u / GT_ANALYSIS_DAY_US;
    if (covered_us == 0 || covered_pct < 100u - analysis->cfg.insufficient_pct) {
        raise_alert(analysis, GT_ALERT_INSUFFICIENT_DATA, GT_SENSOR_LIGHT, day_end_us,
                    (uint32_t)covered_pct);
        return;
    }
    double day_fraction = (double)covered_us / (double)GT_ANALYSIS_DAY_US;
    double estimate = day_fraction < 1.0 ? lux_hours / day_fraction : lux_hours;
    if (estimate < analysis->cfg.low_light_lux_hours) {
        raise_alert(analysis, GT_ALERT_LOW_LIGHT, GT_SENSOR_LIGHT, day_end_us,
                    (uint32_t)(estimate + 0.5));
    }
}

/* Start totalling `day_index` from zero. */
static void open_day(gt_analysis *analysis, uint64_t day_index)
{
    analysis->day_open = 1;
    analysis->day_index = day_index;
    analysis->day_lux_hours = 0.0;
    analysis->day_covered_us = 0;
}

/* Move the day totals up to now_us's UTC day: judge the open day, report
 * any whole days in between with no records as insufficient data (at most
 * MAX_SKIPPED_DAYS), then open the new day. The log has reached now_us, so
 * every day judged here was observed to its end (only the log's first day
 * can be partial here). A record from an earlier day (the clock stepped
 * back) leaves the open day as it is. */
static void roll_day(gt_analysis *analysis, uint64_t now_us)
{
    uint64_t now_day = now_us / GT_ANALYSIS_DAY_US;
    if (!analysis->day_open) {
        open_day(analysis, now_day);
        return;
    }
    if (now_day <= analysis->day_index) {
        return;
    }
    judge_day(analysis, analysis->day_index, analysis->day_lux_hours, analysis->day_covered_us,
              now_us);
    uint64_t empty_days = now_day - analysis->day_index - 1u;
    if (empty_days > MAX_SKIPPED_DAYS) {
        empty_days = MAX_SKIPPED_DAYS;
    }
    /* Invariant: the first empty_index days after the judged one were reported. */
    for (uint64_t empty_index = 0; empty_index < empty_days; empty_index++) {
        judge_day(analysis, analysis->day_index + 1u + empty_index, 0.0, 0, now_us);
    }
    open_day(analysis, now_day);
}

/* One soil reading against the dry and overwatered rules (analysis.h). */
static void soil_reading(gt_analysis *analysis, uint32_t raw, uint64_t now_us)
{
    const gt_analysis_cfg *cfg = &analysis->cfg;

    if (raw < cfg->soil_dry_raw) {
        analysis->clear_run = 0;
        if (analysis->dry_run < UINT32_MAX) {
            analysis->dry_run++;
        }
        if (!analysis->dry_active && analysis->dry_run >= cfg->confirm_readings) {
            analysis->dry_active = 1;
            raise_alert(analysis, GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, now_us, raw);
        }
    } else if (raw > cfg->soil_dry_raw + cfg->hysteresis_raw) {
        analysis->dry_run = 0;
        if (analysis->clear_run < UINT32_MAX) {
            analysis->clear_run++;
        }
        if (analysis->dry_active && analysis->clear_run >= cfg->confirm_readings) {
            analysis->dry_active = 0;
            raise_alert(analysis, GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL, now_us, raw);
        }
    } else {
        /* Inside the hysteresis band: no evidence either way, so both runs restart. */
        analysis->dry_run = 0;
        analysis->clear_run = 0;
    }

    if (raw > cfg->soil_wet_raw) {
        if (!analysis->wet_spell) {
            analysis->wet_spell = 1;
            analysis->wet_since_us = now_us;
        }
        if (!analysis->wet_active && now_us - analysis->wet_since_us >= cfg->overwatered_us) {
            analysis->wet_active = 1;
            raise_alert(analysis, GT_ALERT_OVERWATERED, GT_SENSOR_SOIL, now_us, raw);
        }
    } else if (raw + cfg->hysteresis_raw < cfg->soil_wet_raw) {
        analysis->wet_spell = 0;
        if (analysis->wet_active) {
            analysis->wet_active = 0;
            raise_alert(analysis, GT_ALERT_OVERWATERED_CLEARED, GT_SENSOR_SOIL, now_us, raw);
        }
    }
}

/* A GAP: missing readings are not data. For one sensor, a GAP longer than
 * that sensor's timeout means it was offline; a soil GAP also restarts the
 * soil_dry runs, so a confirmation never spans missing readings. A GAP for
 * all sensors (storage refused records) restarts the runs too. */
static void gap_record(gt_analysis *analysis, const gt_record *record)
{
    const gt_analysis_cfg *cfg = &analysis->cfg;
    if (record->sensor_id == GT_SENSOR_LIGHT) {
        if ((uint64_t)record->value * cfg->light_period_us > cfg->light_timeout_us
            && analysis->light.has_data && !analysis->light.offline) {
            analysis->light.offline = 1;
            raise_alert(analysis, GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_LIGHT,
                        record->timestamp_us, 0);
        }
        return;
    }
    if (record->sensor_id == GT_SENSOR_SOIL
        && (uint64_t)record->value * cfg->soil_period_us > cfg->soil_timeout_us
        && analysis->soil.has_data && !analysis->soil.offline) {
        analysis->soil.offline = 1;
        raise_alert(analysis, GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_SOIL, record->timestamp_us, 0);
    }
    analysis->dry_run = 0;
    analysis->clear_run = 0;
}

/* A DATA: the sensor is online again if it wasn't, then the reading goes
 * to its rules (light into the day's total, soil to the soil rules). */
static void data_record(gt_analysis *analysis, const gt_record *record)
{
    int is_light = record->sensor_id == GT_SENSOR_LIGHT;
    if (!is_light && record->sensor_id != GT_SENSOR_SOIL) {
        return;
    }
    gt_analysis_track *track = is_light ? &analysis->light : &analysis->soil;
    if (track->offline) {
        track->offline = 0;
        raise_alert(analysis, GT_ALERT_SENSOR_ONLINE, record->sensor_id, record->timestamp_us, 0);
    }
    track->has_data = 1;
    track->last_data_us = record->timestamp_us;

    if (is_light) {
        double lux = gt_light_raw_to_lux(record->value);
        double period_hours = (double)analysis->cfg.light_period_us / 3600e6;
        analysis->day_lux_hours += lux * period_hours;
        analysis->day_covered_us += analysis->cfg.light_period_us;
    } else if (record->value > GT_SOIL_RAW_VALID_MAX) {
        /* Not a moisture reading: skipped, so it neither counts toward a
         * run nor breaks one. */
        analysis->soil_out_of_range++;
    } else {
        soil_reading(analysis, record->value, record->timestamp_us);
    }
}

/* The time up to which `record` shows the log was running: a light DATA
 * covers one light period, a GAP for one sensor its missed readings x that
 * sensor's period (the hub writes it only once readings resume, so the
 * log ran through it). A soil DATA covers only its own timestamp: it
 * proves the log was running then, not for the 60 s until the next soil
 * reading would be due (counting those made a healthy short run look like
 * missing light). A GAP for all sensors, or an unknown sensor, also covers
 * only its own timestamp. Capped at UINT64_MAX instead of wrapping. */
static uint64_t record_end_us(const gt_analysis *analysis, const gt_record *record)
{
    uint64_t period_us;
    if (record->sensor_id == GT_SENSOR_LIGHT) {
        period_us = analysis->cfg.light_period_us;
    } else if (record->sensor_id == GT_SENSOR_SOIL && record->type == GT_REC_GAP) {
        period_us = analysis->cfg.soil_period_us;
    } else {
        return record->timestamp_us;
    }
    uint64_t readings = record->type == GT_REC_GAP ? record->value : 1u;
    if (readings != 0 && period_us > (UINT64_MAX - record->timestamp_us) / readings) {
        return UINT64_MAX;
    }
    return record->timestamp_us + readings * period_us;
}

void gt_analysis_feed(gt_analysis *analysis, const gt_record *record)
{
    if (analysis == NULL || record == NULL) {
        return;
    }
    uint64_t now_us = record->timestamp_us;
    if (now_us > analysis->last_us) {
        analysis->last_us = now_us;
    }
    if (!analysis->has_first) {
        analysis->has_first = 1;
        analysis->first_us = now_us;
    }
    uint64_t covers_to_us = record_end_us(analysis, record);
    if (covers_to_us > analysis->end_us) {
        analysis->end_us = covers_to_us;
    }
    check_timeout(analysis, &analysis->light, GT_SENSOR_LIGHT, analysis->cfg.light_timeout_us,
                  now_us);
    check_timeout(analysis, &analysis->soil, GT_SENSOR_SOIL, analysis->cfg.soil_timeout_us,
                  now_us);
    roll_day(analysis, now_us);
    if (record->type == GT_REC_GAP) {
        gap_record(analysis, record);
    } else {
        data_record(analysis, record);
    }
}

void gt_analysis_finish(gt_analysis *analysis)
{
    if (analysis == NULL || !analysis->day_open) {
        return;
    }
    judge_day(analysis, analysis->day_index, analysis->day_lux_hours, analysis->day_covered_us,
              analysis->end_us);
    analysis->day_open = 0;
}
