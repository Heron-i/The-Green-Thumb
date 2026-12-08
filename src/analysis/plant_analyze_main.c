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
 * (PLACEHOLDERs until calibration), and what the log reader skipped.
 *
 * Usage: plant_analyze [-d dry_raw] [-w wet_raw] [-l lux_hours] [-i pct] /var/lib/plantpi
 *   -d / -w  soil calibration constants (dry < wet); hysteresis follows them
 *   -l       low-light threshold, lux-hours per day
 *   -i       insufficient-data limit, % of a day's light readings missing */
#include <stdio.h>
#include <unistd.h>

#include "analysis.h"
#include "log_read.h"
#include "parse_num.h"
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

/* Parse -d/-w/-l/-i into *cfg (already holding the defaults) and return
 * the log directory, or NULL after printing usage. */
static const char *parse_args(int argc, char **argv, gt_analysis_cfg *cfg)
{
    int option;
    unsigned long value = 0;
    int ok = 1;
    /* Invariant: every option before optind has been applied to *cfg. */
    while (ok && (option = getopt(argc, argv, "d:w:l:i:")) != -1) {
        switch (option) {
        case 'd': ok = gt_parse_ulong(optarg, 0, 65535, &value); cfg->soil_dry_raw = (uint32_t)value; break;
        case 'w': ok = gt_parse_ulong(optarg, 1, 65535, &value); cfg->soil_wet_raw = (uint32_t)value; break;
        case 'l': ok = gt_parse_ulong(optarg, 0, 10000000, &value); cfg->low_light_lux_hours = (double)value; break;
        case 'i': ok = gt_parse_ulong(optarg, 0, 100, &value); cfg->insufficient_pct = (uint32_t)value; break;
        default:  ok = 0; break;
        }
    }
    if (!ok || optind != argc - 1 || cfg->soil_wet_raw <= cfg->soil_dry_raw) {
        fprintf(stderr, "usage: %s [-d dry_raw] [-w wet_raw] [-l lux_hours] [-i pct] "
                        "/var/lib/plantpi   (dry < wet)\n", argv[0]);
        return NULL;
    }
    /* The hysteresis band follows the calibration constants. */
    cfg->hysteresis_raw = (cfg->soil_wet_raw - cfg->soil_dry_raw) * GT_ANALYSIS_HYSTERESIS_PCT / 100u;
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
    printf("  thresholds dry_raw=%lu wet_raw=%lu hysteresis_raw=%lu low_light_lux_hours=%.0f "
           "insufficient_pct=%lu (PLACEHOLDER unless set with -d/-w/-l/-i)\n",
           (unsigned long)cfg->soil_dry_raw, (unsigned long)cfg->soil_wet_raw,
           (unsigned long)cfg->hysteresis_raw, cfg->low_light_lux_hours,
           (unsigned long)cfg->insufficient_pct);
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
        || gt_soil_summary_init(&run.soil, cfg.soil_dry_raw, cfg.soil_wet_raw, print_hour,
                                print_watering, NULL) != GT_OK) {
        fprintf(stderr, "plant_analyze: bad thresholds\n");
        return 2;
    }
    gt_watering_cfg watering_cfg;
    gt_watering_cfg_default(&watering_cfg, cfg.soil_dry_raw, cfg.soil_wet_raw);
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
