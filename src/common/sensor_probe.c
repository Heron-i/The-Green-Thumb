/* Shared on-Pi bring-up checklist for the I2C sensor probes (see
 * sensor_probe.h).
 *
 * Purpose: the unit tests prove the drivers against a fake bus; the probes
 * prove the real hardware path, which no test on a dev machine can reach.
 * light_probe and soil_probe run the same four checks and differ only in
 * the details in their gt_probe_sensor, so the checklist lives here once.
 *
 * Linux model: /dev/i2c-1 exists only once I2C is enabled (raspi-config ->
 * Interface Options -> I2C), and opening it needs root or the `i2c` group.
 * Opening the bus and selecting an address succeed even with nothing wired,
 * so check 2 is the first point that proves a device is really there. */
#include "sensor_probe.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PROBE_DEFAULT_DEV "/dev/i2c-1"

/* Print one checklist line, e.g. "[2/4] BH1750 answers at 0x23 ... PASS". */
static void report(int step, const char *what, int ok)
{
    printf("[%d/4] %-34s %s\n", step, what, ok ? "PASS" : "FAIL");
}

/* optind is getopt's global "next argv index"; 1 restarts it at argv[1]. */
int gt_probe_parse_opts(int argc, char **argv, const gt_probe_sensor *sensor,
                        gt_probe_opts *opts_out)
{
    opts_out->dev = PROBE_DEFAULT_DEV;
    opts_out->samples = sensor->default_samples;
    opts_out->period_ms = GT_PROBE_DEFAULT_PERIOD_MS;
    opts_out->has_ref = 0;
    opts_out->ref = 0.0;
    optind = 1;

    int option;
    /* Invariant: every option before optind has been applied to *opts_out. */
    while ((option = getopt(argc, argv, "d:n:p:r:")) != -1) {
        switch (option) {
        case 'd': opts_out->dev = optarg; break;
        case 'n': opts_out->samples = atoi(optarg); break;
        case 'p': opts_out->period_ms = atol(optarg); break;
        case 'r': {
            /* strtod sets `end` (a char *) to the first character it didn't
             * use: nothing used, or text left over, means not a number. */
            char *end = NULL;
            opts_out->has_ref = 1;
            opts_out->ref = strtod(optarg, &end);
            if (end == optarg || *end != '\0' || !isfinite(opts_out->ref)) {
                goto usage;
            }
            break;
        }
        default:  goto usage;
        }
    }
    if (opts_out->samples < 2 || opts_out->period_ms < sensor->min_period_ms) {
        goto usage;
    }
    /* A reference needs a tolerance to judge it by, and a percent error
     * against 0 or less means nothing. */
    if (opts_out->has_ref && (sensor->ref_tol_pct <= 0.0 || opts_out->ref <= 0.0)) {
        goto usage;
    }
    return 0;

usage:
    fprintf(stderr, "usage: %s [-d %s] [-n samples>=2] [-p period_ms>=%ld]%s\n",
            argv[0], PROBE_DEFAULT_DEV, sensor->min_period_ms,
            sensor->ref_tol_pct > 0.0 ? " [-r reference>0]" : "");
    return -1;
}

void gt_probe_stats_init(gt_probe_stats *stats)
{
    memset(stats, 0, sizeof *stats);
    stats->interval_min_us = INT64_MAX;
    stats->raw_min = UINT32_MAX;
}

void gt_probe_stats_add_wake(gt_probe_stats *stats, int64_t wake_us)
{
    if (stats->wake_count > 0) {
        int64_t interval_us = wake_us - stats->prev_wake_us;
        if (interval_us < stats->interval_min_us) {
            stats->interval_min_us = interval_us;
        }
        if (interval_us > stats->interval_max_us) {
            stats->interval_max_us = interval_us;
        }
        stats->interval_sum_us += interval_us;
    }
    stats->prev_wake_us = wake_us;
    stats->wake_count++;
}

void gt_probe_stats_add_good(gt_probe_stats *stats, uint32_t raw)
{
    stats->good_reads++;
    if (raw < stats->raw_min) {
        stats->raw_min = raw;
    }
    if (raw > stats->raw_max) {
        stats->raw_max = raw;
    }
    stats->raw_sum += raw;
    stats->raw_sq_sum += (double)raw * (double)raw;
}

void gt_probe_stats_add_error(gt_probe_stats *stats)
{
    stats->failed_reads++;
}

double gt_probe_mean(const gt_probe_stats *stats)
{
    if (stats->good_reads == 0) {
        return 0.0;
    }
    return (double)stats->raw_sum / stats->good_reads;
}

double gt_probe_stddev(const gt_probe_stats *stats)
{
    if (stats->good_reads < 2) {
        return -1.0;
    }
    double count = stats->good_reads;
    double mean = gt_probe_mean(stats);
    /* Sample variance: (sum of squares - count * mean^2) / (count - 1). */
    double variance = (stats->raw_sq_sum - count * mean * mean) / (count - 1.0);
    if (variance < 0.0) {
        variance = 0.0;   /* rounding on identical reads can dip just below 0 */
    }
    return sqrt(variance);
}

double gt_probe_cv_percent(const gt_probe_stats *stats)
{
    if (stats->good_reads < 2 || stats->raw_sum == 0) {
        return -1.0;
    }
    return gt_probe_stddev(stats) / gt_probe_mean(stats) * 100.0;
}

int gt_probe_repeat_passes(double cv_pct, double limit_pct)
{
    return cv_pct < limit_pct;
}

int gt_probe_accuracy_passes(double error_pct, double tol_pct)
{
    return fabs(error_pct) <= tol_pct;
}

double gt_probe_error_percent(double measured, double reference)
{
    if (reference == 0.0) {
        return 0.0;
    }
    return (measured - reference) / reference * 100.0;
}

int64_t gt_probe_percentile(const int64_t *sorted, int count, int pct)
{
    int rank = (pct * count + 99) / 100;   /* ceil(pct/100 * count) */
    return sorted[rank > 0 ? rank - 1 : 0];
}

/* Check 1: open the bus and bind the sensor's address. On failure, explain
 * the likely cause from errno (open() is the call that fails here). */
static int check_bus(const char *dev, uint8_t i2c_addr, gt_i2c_bus *bus)
{
    errno = 0;
    int ok = gt_i2c_linux_open(dev, i2c_addr, bus) == GT_OK;
    report(1, "I2C bus opens", ok);
    if (!ok) {
        int open_errno = errno;
        fprintf(stderr, "      %s: %s\n", dev, open_errno ? strerror(open_errno) : "open failed");
        if (open_errno == ENOENT) {
            fprintf(stderr, "      hint: enable I2C (sudo raspi-config -> Interface Options -> I2C), reboot\n");
        } else if (open_errno == EACCES) {
            fprintf(stderr, "      hint: sudo usermod -aG i2c $USER, then log out and back in\n");
        }
    }
    return ok;
}

/* Check 2: initialise the sensor; its first write is the first real bus
 * transaction. The driver owns `bus` from here on and closes it on failure. */
static void *check_device(const gt_probe_sensor *sensor, gt_i2c_bus bus)
{
    void *device = sensor->open_bus(bus);
    report(2, sensor->device_label, device != NULL);
    if (device == NULL) {
        fprintf(stderr, "%s", sensor->device_hint);
    }
    return device;
}

/* Check 3: one measurement through the driver, printed as raw (and in the
 * sensor's unit, if it has one). */
static int check_read(const gt_probe_sensor *sensor, void *device)
{
    uint32_t raw = 0;
    int ok = sensor->read(device, &raw) == GT_OK;
    report(3, "single read", ok);
    if (!ok) {
        fprintf(stderr, "      read failed after %d retries%s\n", sensor->retries,
                sensor->read_fail_note);
        return 0;
    }
    printf("      raw=%u", (unsigned)raw);
    if (sensor->convert_raw != NULL) {
        printf("  %s=%.1f", sensor->converted_name, sensor->convert_raw(raw));
    }
    printf("%s\n", sensor->raw_note);
    return 1;
}

static int64_t mono_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* Sleep until absolute CLOCK_MONOTONIC time `deadline_us`. Absolute
 * deadlines keep the schedule from drifting: a late wake-up doesn't push
 * later samples back, as a relative sleep(period) after each read would. */
static void sleep_until_us(int64_t deadline_us)
{
    struct timespec deadline = { .tv_sec = deadline_us / 1000000,
                                 .tv_nsec = (long)(deadline_us % 1000000) * 1000 };
    /* clock_nanosleep returns the error number itself, not -1/errno. */
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL) == EINTR) {
    }
}

/* qsort's comparison: negative, zero or positive as left <, == or > right. */
static int compare_int64(const void *left, const void *right)
{
    int64_t left_value = *(const int64_t *)left, right_value = *(const int64_t *)right;
    return (left_value > right_value) - (left_value < right_value);
}

/* What check 4 carries from sample to sample, grouped so each helper takes
 * one argument instead of five. */
typedef struct {
    const gt_probe_sensor *sensor;
    void                  *device;
    int64_t                start_us;        /* when sample 0 was due */
    gt_probe_stats         stats;
    double                 converted_sum;   /* sum of convert_raw over good reads */
} sampling_run;

/* Print check 4's column headings; the unit column only if the sensor has one. */
static void print_sample_header(const gt_probe_sensor *sensor)
{
    printf("      %4s %10s %7s", "i", "t_ms", "raw");
    if (sensor->convert_raw != NULL) {
        printf(" %9s", sensor->converted_name);
    }
    printf(" %8s\n", "dev_us");
}

/* Sleep until `deadline_us`, then take and print one sample, folding it
 * into run->stats. Returns how late the wake-up was, in us. */
static int64_t read_scheduled_sample(sampling_run *run, int sample_index, int64_t deadline_us)
{
    const gt_probe_sensor *sensor = run->sensor;
    sleep_until_us(deadline_us);
    int64_t now_us = mono_us();
    int64_t dev_us = now_us - deadline_us;   /* >= 0: wake-ups are never early */
    gt_probe_stats_add_wake(&run->stats, now_us);

    uint32_t raw;
    double t_ms = (double)(now_us - run->start_us) / 1000.0;
    int read_ok = sensor->read(run->device, &raw) == GT_OK;
    printf("      %4d %10.1f ", sample_index, t_ms);
    if (!read_ok) {
        gt_probe_stats_add_error(&run->stats);
        printf("%7s", "ERR");
        if (sensor->convert_raw != NULL) {
            printf(" %9s", "-");
        }
    } else {
        gt_probe_stats_add_good(&run->stats, raw);
        printf("%7u", (unsigned)raw);
        if (sensor->convert_raw != NULL) {
            double converted = sensor->convert_raw(raw);
            run->converted_sum += converted;
            printf(" %9.1f", converted);
        }
    }
    printf(" %8lld\n", (long long)dev_us);
    return dev_us;
}

/* Print the min/mean/max of the good reads: in the sensor's unit if it has
 * one, otherwise as raw counts. */
static void print_reading_summary(const sampling_run *run)
{
    const gt_probe_sensor *sensor = run->sensor;
    const gt_probe_stats *stats = &run->stats;
    if (sensor->convert_raw != NULL) {
        char label[16];
        snprintf(label, sizeof label, "%s:", sensor->converted_name);
        printf("      %-10smin %.1f  mean %.1f  max %.1f\n", label,
               sensor->convert_raw(stats->raw_min), run->converted_sum / stats->good_reads,
               sensor->convert_raw(stats->raw_max));
    } else {
        printf("      raw:      min %u  mean %.1f  max %u\n", (unsigned)stats->raw_min,
               (double)stats->raw_sum / stats->good_reads, (unsigned)stats->raw_max);
    }
}

/* Print the evaluation lines (DESIGN.md "Sensor accuracy"): the
 * repeatability CV against the sensor's limit, then, with -r, the mean's
 * % error against the reference. Each says PASS / FAIL when there is a
 * limit to judge by. Needs at least one good read. */
static void print_evaluation(const sampling_run *run, const gt_probe_opts *opts)
{
    const gt_probe_sensor *sensor = run->sensor;
    double cv_pct = gt_probe_cv_percent(&run->stats);
    if (cv_pct >= 0.0) {
        printf("      repeat:   cv %.2f%%", cv_pct);
        if (sensor->cv_limit_pct > 0.0) {
            printf(" (limit %.0f%%) %s", sensor->cv_limit_pct,
                   gt_probe_repeat_passes(cv_pct, sensor->cv_limit_pct) ? "PASS" : "FAIL");
        }
        printf("\n");
    }
    if (opts->has_ref) {
        double mean = sensor->convert_raw != NULL
                          ? run->converted_sum / run->stats.good_reads
                          : (double)run->stats.raw_sum / run->stats.good_reads;
        double error_pct = gt_probe_error_percent(mean, opts->ref);
        printf("      accuracy: mean %.1f vs reference %.1f: %+.1f%% (limit +/-%.0f%%) %s\n",
               mean, opts->ref, error_pct, sensor->ref_tol_pct,
               gt_probe_accuracy_passes(error_pct, sensor->ref_tol_pct) ? "PASS" : "FAIL");
    }
}

/* Print the reads / reading / interval / jitter summary under check 4's
 * PASS/FAIL line. `sorted_dev_us` is every sample's lateness, ascending. */
static void print_sampling_summary(const sampling_run *run, const int64_t *sorted_dev_us,
                                   const gt_probe_opts *opts)
{
    int sample_count = opts->samples;
    long period_ms = opts->period_ms;
    const gt_probe_stats *stats = &run->stats;
    int64_t p50 = gt_probe_percentile(sorted_dev_us, sample_count, 50);
    int64_t p99 = gt_probe_percentile(sorted_dev_us, sample_count, 99);
    int64_t dev_max = sorted_dev_us[sample_count - 1];

    printf("      reads:    %d ok, %d failed\n", stats->good_reads, stats->failed_reads);
    if (stats->good_reads > 0) {
        print_reading_summary(run);
        print_evaluation(run, opts);
    }
    printf("      interval: min %.3f  mean %.3f  max %.3f ms (target %ld)\n",
           stats->interval_min_us / 1000.0, stats->interval_sum_us / 1000.0 / (sample_count - 1),
           stats->interval_max_us / 1000.0, period_ms);
    printf("      jitter:   p50 %lld  p99 %lld  max %lld us (p99 limit %d)\n",
           (long long)p50, (long long)p99, (long long)dev_max, GT_PROBE_JITTER_P99_LIMIT_US);

    /* Not a FAIL: a steady plant really is steady. But a reading that never
     * moves can mean a dead or saturated sensor, so make the user look. */
    if (stats->good_reads >= 2 && stats->raw_min == stats->raw_max) {
        printf("      warning: every sample read raw=%u; %s and rerun\n",
               (unsigned)stats->raw_min, run->sensor->stuck_hint);
    }
}

/* Check 4: take opts->samples samples, one per opts->period_ms, on an
 * absolute schedule. Each sample is timestamped just before its I2C read,
 * which is the point DESIGN.md measures jitter at. Prints every sample so
 * the reading can be watched live, then a summary. Passes if every read
 * succeeded and p99 deviation from the schedule is under 10 ms. */
static int check_sampling(const gt_probe_sensor *sensor, void *device, const gt_probe_opts *opts)
{
    /* int64_t: a signed 64-bit integer, wide enough for microsecond times. */
    int64_t *dev_us = malloc((size_t)opts->samples * sizeof *dev_us);
    if (dev_us == NULL) {
        report(4, "sampling interval", 0);
        return 0;
    }

    int64_t period_us = (int64_t)opts->period_ms * 1000;
    sampling_run run = { .sensor = sensor, .device = device,
                         .start_us = mono_us() + period_us, .converted_sum = 0.0 };
    gt_probe_stats_init(&run.stats);

    printf("      sampling %d x %ld ms (%s)\n", opts->samples, opts->period_ms,
           sensor->sampling_prompt);
    print_sample_header(sensor);

    /* Invariant: dev_us[0..sample_index-1] hold the earlier samples' lateness. */
    for (int sample_index = 0; sample_index < opts->samples; sample_index++) {
        dev_us[sample_index] = read_scheduled_sample(&run, sample_index,
                                                     run.start_us + sample_index * period_us);
    }

    qsort(dev_us, (size_t)opts->samples, sizeof *dev_us, compare_int64);
    int64_t p99 = gt_probe_percentile(dev_us, opts->samples, 99);
    int ok = run.stats.failed_reads == 0 && p99 < GT_PROBE_JITTER_P99_LIMIT_US;
    report(4, "sampling interval", ok);
    print_sampling_summary(&run, dev_us, opts);
    free(dev_us);
    return ok;
}

int gt_probe_run(int argc, char **argv, const gt_probe_sensor *sensor)
{
    /* Line-buffer stdout so PASS/FAIL lines and stderr hints stay in order
     * even when the output is piped to a log (e.g. `| tee probe.log`). */
    setvbuf(stdout, NULL, _IOLBF, 0);

    gt_probe_opts opts;
    if (gt_probe_parse_opts(argc, argv, sensor, &opts) != 0) {
        return 2;
    }

    gt_i2c_bus bus;
    if (!check_bus(opts.dev, sensor->i2c_addr, &bus)) {
        return 1;
    }
    void *device = check_device(sensor, bus);
    if (device == NULL) {
        return 1;
    }
    int ok = check_read(sensor, device) && check_sampling(sensor, device, &opts);

    sensor->close(device);
    return ok ? 0 : 1;
}
