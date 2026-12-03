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
} gt_probe_opts;

/* Parse -d/-n/-p into *opts_out, starting from the defaults (sample count
 * from `sensor`). Returns 0, or -1 after printing usage to stderr (fewer
 * than 2 samples, a period below sensor->min_period_ms, or an unknown
 * option). Resets getopt's position (optind) first, so it can be called
 * more than once. */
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

/* Nearest-rank percentile of `count` ascending values, e.g. pct = 99. */
int64_t gt_probe_percentile(const int64_t *sorted, int count, int pct);

/* Run the whole checklist for `sensor` (parse options, checks 1-4, close).
 * Returns the exit code: 0 all passed, 1 a check failed, 2 bad usage. */
int gt_probe_run(int argc, char **argv, const gt_probe_sensor *sensor);

#endif
