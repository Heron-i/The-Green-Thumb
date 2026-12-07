#ifndef SENSOR_PROBE_H
#define SENSOR_PROBE_H

#include <stdint.h>
#include "i2c_bus.h"

/* Shared on-Pi bring-up checklist for the I2C sensor probes (light_probe,
 * soil_probe). Each probe describes its sensor in one gt_probe_sensor and
 * hands it to gt_probe_run, which prints a PASS/FAIL checklist:
 *   1. the I2C bus device opens        (I2C enabled, permissions OK)
 *   2. the sensor answers              (wiring, power, right chip)
 *   3. one measurement reads
 *   4. N samples on a fixed period     (sampling interval and jitter)
 * Under check 4's summary it also prints the evaluation lines for the
 * DESIGN.md "Sensor accuracy" rows: repeatability (coefficient of
 * variation against the sensor's limit) and, with -r, accuracy (% error
 * of the mean against a reference meter reading). Those lines say PASS or
 * FAIL but don't change the exit code: the checklist is the bring-up check.
 * The option parser, sampling statistics and percentile are exposed so
 * they can be unit-tested without a bus or a real clock. */

#define GT_PROBE_DEFAULT_PERIOD_MS 1000
/* Sampling jitter target from DESIGN.md ("Sampling jitter": p99 < 10 ms). */
#define GT_PROBE_JITTER_P99_LIMIT_US 10000

/* Everything that differs between the light and soil probes. The three
 * driver calls are function pointers that take the sensor as void *
 * (C's "pointer to any type"), so the runner works with either driver;
 * each probe passes small adapters that call its own driver. */
typedef struct {
    uint8_t     i2c_addr;
    int         default_samples;
    long        min_period_ms;
    int         retries;            /* for the "read failed after N retries" line */
    const char *device_label;       /* check 2's line, e.g. "BH1750 answers at 0x23" */
    const char *device_hint;        /* printed when check 2 fails */
    const char *read_fail_note;     /* appended to check 3's failure line; "" for none */
    const char *raw_note;           /* appended to check 3's raw= line; "" for none */
    const char *sampling_prompt;    /* what to do while check 4 samples */
    const char *stuck_hint;         /* how to vary the reading if it never moves */
    const char *converted_name;     /* extra column, e.g. "lux"; NULL for raw only */
    double      cv_limit_pct;       /* repeatability limit (DESIGN.md: 2 light, 5 soil);
                                     * 0 prints the CV with no PASS/FAIL */
    double      ref_tol_pct;        /* accuracy tolerance against -r (DESIGN.md: 20 for
                                     * light); 0: -r is refused for this sensor */
    double    (*convert_raw)(uint32_t raw);   /* raw -> that unit; NULL for raw only */
    void     *(*open_bus)(gt_i2c_bus bus);    /* takes ownership; NULL on failure */
    gt_status (*read)(void *sensor, uint32_t *raw_out);
    void      (*close)(void *sensor);
} gt_probe_sensor;

/* The -d/-n/-p options, after parsing. */
typedef struct {
    const char *dev;         /* I2C bus device, default "/dev/i2c-1" */
    int         samples;     /* check 4's sample count, >= 2 */
    long        period_ms;   /* check 4's period, >= the sensor's min_period_ms */
    int         has_ref;     /* 1 if -r was given */
    double      ref;         /* -r: the reference meter's reading, in the sensor's
                              * converted unit (lux for light) */
} gt_probe_opts;

/* Parse -d/-n/-p/-r into *opts_out, starting from the defaults (sample count
 * from `sensor`). Returns 0, or -1 after printing usage to stderr (fewer
 * than 2 samples, a period below sensor->min_period_ms, -r on a sensor
 * with no ref_tol_pct, a reference that isn't wholly a finite number or
 * is <= 0, or an unknown option). Resets getopt's position (optind) first,
 * so it can be called more than once. */
int gt_probe_parse_opts(int argc, char **argv, const gt_probe_sensor *sensor,
                        gt_probe_opts *opts_out);

/* Running totals for check 4, updated once per sample. An interval is the
 * time between one sample's wake-up and the next one's, in us. */
typedef struct {
    int64_t  prev_wake_us;      /* wake-up time of the previous sample */
    int      wake_count;        /* wake-ups so far; intervals = wake_count - 1 */
    int64_t  interval_min_us, interval_max_us, interval_sum_us;
    uint32_t raw_min, raw_max;  /* over good reads only */
    uint64_t raw_sum;           /* uint64_t: an unsigned 64-bit integer, so
                                 * many 16-bit counts can't overflow it */
    double   raw_sq_sum;        /* sum of raw * raw over good reads, for the
                                 * standard deviation; double: a 64-bit
                                 * floating-point number */
    int      good_reads, failed_reads;
} gt_probe_stats;

/* Zero every total; each min starts at its type's largest value so the
 * first sample always replaces it. */
void gt_probe_stats_init(gt_probe_stats *stats);

/* Record a wake-up at wake_us; from the second one on, fold the interval
 * since the previous wake-up into the interval totals. */
void gt_probe_stats_add_wake(gt_probe_stats *stats, int64_t wake_us);

/* Fold one good read's raw count into the raw totals. */
void gt_probe_stats_add_good(gt_probe_stats *stats, uint32_t raw);

/* Count one failed read; the raw totals are untouched. */
void gt_probe_stats_add_error(gt_probe_stats *stats);

/* Mean of the good reads' raw counts: raw_sum / good_reads. 0.0 with no
 * good reads. */
double gt_probe_mean(const gt_probe_stats *stats);

/* Sample standard deviation of the good reads' raw counts (divides by
 * good_reads - 1, since the reads are a sample of the sensor's output).
 * -1.0 with fewer than 2 good reads. */
double gt_probe_stddev(const gt_probe_stats *stats);

/* Coefficient of variation of the good reads' raw counts, in percent:
 * sample standard deviation / mean * 100 (the spread DESIGN.md's
 * repeatability rows limit). A linear unit like lux = raw / 1.2 has the
 * same CV, so raw is enough. -1.0 with fewer than 2 good reads or a zero
 * mean. */
double gt_probe_cv_percent(const gt_probe_stats *stats);

/* Percent error of `measured` against `reference`:
 * (measured - reference) / reference * 100. Negative reads low. 0.0 when
 * reference is 0 (parse_opts refuses that). */
double gt_probe_error_percent(double measured, double reference);

/* Repeatability verdict: 1 if cv_pct is strictly below limit_pct
 * (DESIGN.md: CV < 2% light, < 5% soil), else 0. */
int gt_probe_repeat_passes(double cv_pct, double limit_pct);

/* Accuracy verdict: 1 if error_pct is within +/-tol_pct, the ends
 * included (DESIGN.md: within +/-20% of the reference), else 0. */
int gt_probe_accuracy_passes(double error_pct, double tol_pct);

/* Nearest-rank percentile of `count` ascending values, e.g. pct = 99. */
int64_t gt_probe_percentile(const int64_t *sorted, int count, int pct);

/* Run the whole checklist for `sensor` (parse options, checks 1-4, close).
 * Returns the exit code: 0 all passed, 1 a check failed, 2 bad usage. */
int gt_probe_run(int argc, char **argv, const gt_probe_sensor *sensor);

#endif
