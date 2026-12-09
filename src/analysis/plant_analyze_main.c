/* plant_analyze: replay a stored log through the analysis engine and the
 * soil summary (SoakTargets.md C3; DESIGN.md "Plant-care alert
 * correctness" and the soil "Watering response" / "Drift" rows).
 *
 * Purpose: the offline check behind the alert and soil-accuracy rows. It
 * reads the log (log_read.c), feeds every record to gt_analysis and
 * gt_soil_summary, and prints what they find. It never writes to the log,
 * so it can run on a copy of the soak log on a dev machine.
 *
 * Output (stdout), one item per line, oldest first:
 *   ALERT timestamp_us=T event=soil_dry sensor=soil value=V
 *   HOUR  timestamp_us=T soil_mean=M count=N min=A max=B
 *   WATERING timestamp_us=T from=A peak=B samples=S halfway_samples=H PASS|FAIL
 *   WATERED timestamp_us=T confirmed_us=C before=A after=B threshold=H
 * WATERING lines are every rise (sensor response, soil_summary.h);
 * WATERED lines are detected waterings (watering_detect.h), the events the
 * notifier texts. Then a SUMMARY block: alert counts per kind, drift
 * totals, watering PASS count, detected waterings, the thresholds used
 * and where they came from, and what the log reader skipped.
 *
 * Usage: plant_analyze [-D water_days] [-L dark|indirect|full]
 *                      [-d dry_raw] [-w wet_raw] [-l lux_hours] [-i pct] /var/lib/plantpi
 *   -D / -L  replay as the web dashboard would for a plant watered every
 *            water_days (1..60) days with that light choice: the soil lines
 *            and light target come from plant_profile.h, as on the page
 *   -d / -w  soil dry / wet alert lines (dry < wet); override -D
 *   -l       low-light threshold, lux-hours per day; overrides -L
 *   -i       insufficient-data limit, % of a day's light readings missing
 * Without any of them: the calibrated defaults (a 7-day "indirect" plant;
 * notes/Calibration.md). Watering rises are always measured against the
 * calibrated dry..wet span, as on the page. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "analysis.h"
#include "log_read.h"
#include "parse_num.h"
#include "plant_profile.h"
#include "soil_summary.h"
#include "storage_io.h"
#include "watering_detect.h"

/* What the record callback feeds: the three pure-logic consumers. */
typedef struct {
    gt_analysis          analysis;
    gt_soil_summary      soil;
    gt_watering_detector watering;
} replay;

static const char *sensor_name(uint8_t sensor_id)
{
    return sensor_id == GT_SENSOR_LIGHT ? "light" : sensor_id == GT_SENSOR_SOIL ? "soil" : "all";
}

/* gt_alert_fn: one ALERT line. */
static void print_alert(void *alert_ctx, const gt_alert *alert)
{
    (void)alert_ctx;
    printf("ALERT timestamp_us=%llu event=%s sensor=%s value=%lu\n",
           (unsigned long long)alert->timestamp_us, gt_alert_name(alert->kind),
           sensor_name(alert->sensor_id), (unsigned long)alert->value);
}

/* gt_soil_hour_fn: one HOUR line. */
static void print_hour(void *ctx, const gt_soil_hour *hour)
{
    (void)ctx;
    printf("HOUR timestamp_us=%llu soil_mean=%.1f count=%lu min=%lu max=%lu\n",
           (unsigned long long)hour->hour_start_us, hour->mean_raw, (unsigned long)hour->count,
           (unsigned long)hour->min_raw, (unsigned long)hour->max_raw);
}

/* gt_watering_fn: one WATERING line with its pass/fail. */
static void print_watering(void *ctx, const gt_watering_event *event)
{
    (void)ctx;
    printf("WATERING timestamp_us=%llu from=%lu peak=%lu samples=%lu halfway_samples=%lu %s\n",
           (unsigned long long)event->start_us, (unsigned long)event->from_raw,
           (unsigned long)event->peak_raw, (unsigned long)event->samples,
           (unsigned long)event->halfway_samples, event->halfway_ok ? "PASS" : "FAIL");
}

/* gt_watered_fn: one WATERED line per detected watering. */
static void print_watered(void *ctx, const gt_watered_event *event)
{
    (void)ctx;
    printf("WATERED timestamp_us=%llu confirmed_us=%llu before=%lu after=%lu threshold=%lu\n",
           (unsigned long long)event->start_us, (unsigned long long)event->confirmed_us,
           (unsigned long)event->before_raw, (unsigned long)event->after_raw,
           (unsigned long)event->threshold_raw);
}

/* gt_log_record_fn: hand the record to every consumer. Never stops. */
static int feed_record(void *fn_ctx, const gt_record *record)
{
    replay *run = fn_ctx;
    gt_analysis_feed(&run->analysis, record);
    gt_soil_summary_feed(&run->soil, record);
    gt_watering_feed(&run->watering, record);
    return 0;
}

/* Where the soil lines and the light target came from, for the SUMMARY. */
static const char *soil_source = "calibrated default";
static const char *light_source = "calibrated default";

/* Command-line values, applied in a fixed order once all are read, so
 * -d/-w/-l win over -D/-L whatever order they were typed in. 0 = not given
 * (the *_given flags say whether -d / -l were, since 0 is a valid value). */
typedef struct {
    unsigned long  water_days;
    gt_plant_light light;
    int            light_given;
    unsigned long  dry_raw, wet_raw, lux_hours, insufficient_pct;
    int            dry_given, lux_given, insufficient_given;
} cli_values;

/* Read one option into *values. 1, or 0 for a bad value or option. */
static int read_option(int option, const char *text, cli_values *values)
{
    switch (option) {
    case 'D': return gt_parse_ulong(text, GT_PLANT_WATER_DAYS_MIN, GT_PLANT_WATER_DAYS_MAX,
                                    &values->water_days);
    case 'L': return values->light_given = gt_plant_light_parse(text, &values->light);
    case 'd': return values->dry_given = gt_parse_ulong(text, 0, 65535, &values->dry_raw);
    case 'w': return gt_parse_ulong(text, 1, 65535, &values->wet_raw);
    case 'l': return values->lux_given = gt_parse_ulong(text, 0, 10000000, &values->lux_hours);
    case 'i': return values->insufficient_given = gt_parse_ulong(text, 0, 100,
                                                                 &values->insufficient_pct);
    default:  return 0;
    }
}

/* Parse the options into *cfg (already holding the defaults) and return
 * the log directory, or NULL after printing usage. */
static const char *parse_args(int argc, char **argv, gt_analysis_cfg *cfg)
{
    cli_values values;
    memset(&values, 0, sizeof values);
    int option;
    int ok = 1;
    /* Invariant: every option before optind has been read into values. */
    while (ok && (option = getopt(argc, argv, "D:L:d:w:l:i:")) != -1) {
        ok = read_option(option, optarg, &values);
    }
    if (ok && values.water_days != 0) {
        uint32_t dry_raw = 0, wet_raw = 0;
        ok = gt_plant_soil_lines((uint32_t)values.water_days, &dry_raw, &wet_raw) == GT_OK;
        cfg->soil_dry_raw = dry_raw;
        cfg->soil_wet_raw = wet_raw;
        soil_source = "plant profile (-D)";
    }
    if (values.light_given) {
        cfg->low_light_lux_hours = gt_plant_light_target(values.light);
        light_source = "plant profile (-L)";
    }
    if (values.dry_given || values.wet_raw != 0) {
        cfg->soil_dry_raw = values.dry_given ? (uint32_t)values.dry_raw : cfg->soil_dry_raw;
        cfg->soil_wet_raw = values.wet_raw != 0 ? (uint32_t)values.wet_raw : cfg->soil_wet_raw;
        soil_source = "command line (-d/-w)";
    }
    if (values.lux_given) {
        cfg->low_light_lux_hours = (double)values.lux_hours;
        light_source = "command line (-l)";
    }
    if (values.insufficient_given) {
        cfg->insufficient_pct = (uint32_t)values.insufficient_pct;
    }
    if (!ok || optind != argc - 1 || cfg->soil_wet_raw <= cfg->soil_dry_raw) {
        fprintf(stderr, "usage: %s [-D water_days] [-L dark|indirect|full] [-d dry_raw] "
                        "[-w wet_raw] [-l lux_hours] [-i pct] /var/lib/plantpi   (dry < wet)\n",
                argv[0]);
        return NULL;
    }
    return argv[optind];
}

/* The SUMMARY block after the itemised lines. */
static void print_summary(const replay *run, const gt_log_read_report *report)
{
    const gt_analysis_cfg *cfg = &run->analysis.cfg;
    const gt_soil_summary *soil = &run->soil;
    printf("SUMMARY\n");
    /* Invariant: alert kinds 0..kind-1 have been printed. */
    for (int kind = 0; kind < GT_ALERT_KIND_COUNT; kind++) {
        printf("  alerts %-28s %lu\n", gt_alert_name((gt_alert_kind)kind),
               (unsigned long)run->analysis.alert_counts[kind]);
    }
    printf("  light  partial_days=%lu (log started or ended mid-day; not judged)\n",
           (unsigned long)run->analysis.partial_days);
    if (soil->hours > 0) {
        printf("  drift  hours=%lu first_mean=%.1f last_mean=%.1f change=%+.1f max_hourly_step=%.1f\n",
               (unsigned long)soil->hours, soil->first_mean, soil->last_mean,
               soil->last_mean - soil->first_mean, soil->max_step);
    } else {
        printf("  drift  no soil readings\n");
    }
    printf("  watering events=%lu halfway_within_%u_samples=%lu\n",
           (unsigned long)soil->watering_events, GT_SOIL_HALFWAY_SAMPLES,
           (unsigned long)soil->watering_ok);
    printf("  watered detected=%lu spikes_rejected=%lu gap_resets=%lu\n",
           (unsigned long)run->watering.events, (unsigned long)run->watering.spikes_rejected,
           (unsigned long)run->watering.gap_resets);
    printf("  soil   out_of_range=%lu (above %u, skipped)\n",
           (unsigned long)run->analysis.soil_out_of_range, GT_SOIL_RAW_VALID_MAX);
    printf("  thresholds dry_raw=%lu wet_raw=%lu hysteresis_raw=%lu low_light_lux_hours=%.0f "
           "insufficient_pct=%lu\n",
           (unsigned long)cfg->soil_dry_raw, (unsigned long)cfg->soil_wet_raw,
           (unsigned long)cfg->hysteresis_raw, cfg->low_light_lux_hours,
           (unsigned long)cfg->insufficient_pct);
    printf("  thresholds soil from %s, light from %s (notes/Calibration.md)\n",
           soil_source, light_source);
    printf("  log segments=%zu records=%llu bad_segments=%zu bad_records=%llu partial_tails=%llu\n",
           report->segments, (unsigned long long)report->records, report->bad_segments,
           (unsigned long long)report->bad_records, (unsigned long long)report->partial_tails);
}

int main(int argc, char **argv)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    const char *dir = parse_args(argc, argv, &cfg);
    if (dir == NULL) {
        return 2;
    }

    static replay run;   /* static: zeroed and kept off the stack */
    if (gt_analysis_init(&run.analysis, &cfg, print_alert, NULL) != GT_OK
        || gt_soil_summary_init(&run.soil, GT_SOIL_CAL_DRY_RAW, GT_SOIL_CAL_WET_RAW, print_hour,
                                print_watering, NULL) != GT_OK) {
        fprintf(stderr, "plant_analyze: bad thresholds\n");
        return 2;
    }
    /* Rises are measured against the pot's calibrated span, not the
     * plant's alert lines, as on the web dashboard (web_status.c). */
    gt_watering_cfg watering_cfg;
    gt_watering_cfg_default(&watering_cfg, GT_SOIL_CAL_DRY_RAW, GT_SOIL_CAL_WET_RAW);
    if (gt_watering_init(&run.watering, &watering_cfg, print_watered, NULL) != GT_OK) {
        fprintf(stderr, "plant_analyze: bad thresholds\n");
        return 2;
    }

    const gt_file_ops *ops = NULL;
    void *ctx = NULL;
    if (gt_file_ops_linux(dir, &ops, &ctx) != GT_OK) {
        fprintf(stderr, "plant_analyze: can't open %s\n", dir);
        return 1;
    }
    gt_log_read_report report;
    gt_status status = gt_log_read_dir_ops(ops, ctx, feed_record, &run, &report);
    ops->destroy(ctx);
    if (status != GT_OK) {
        fprintf(stderr, "plant_analyze: reading %s failed\n", dir);
        return 1;
    }
    gt_analysis_finish(&run.analysis);
    gt_soil_summary_finish(&run.soil);
    print_summary(&run, &report);
    return 0;
}
