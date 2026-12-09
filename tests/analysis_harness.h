#ifndef ANALYSIS_HARNESS_H
#define ANALYSIS_HARNESS_H

/* Shared setup for the analysis engine tests (tests/analysis/test_analysis_*.c).
 *
 * The engine (src/analysis/analysis.c) is pure logic: records go in with
 * gt_analysis_feed, alerts come out through a callback. So a test needs no
 * fakes: it builds gt_record structs by hand, feeds them, and checks what
 * the recorder below caught.
 *
 * A test declares a gt_analysis and an alert_recorder on the stack, calls
 * harness_start, feeds records (data_rec / gap_rec, or the feed_*_run
 * helpers), then checks the counts with EXPECT_ALERTS and the details in
 * rec.alerts[].
 *
 * Header-only (static inline) like the other test helpers, so each test
 * binary gets its own copy and nothing extra has to be linked. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "analysis.h"
#include "check.h"
#include "ipc.h"
#include "log_record.h"

/* Most alerts one test keeps. Every script here raises far fewer; the
 * overflowed flag catches a runaway (e.g. an alert raised on every record). */
#define HARNESS_ALERT_MAX 64

/* A base time at UTC midnight: day 20000 since 1970 (2024-10-04). Starting
 * every script here means a test knows exactly where day boundaries fall:
 * T0 + n * GT_ANALYSIS_DAY_US is always a midnight. */
#define HARNESS_T0_US (20000ull * GT_ANALYSIS_DAY_US)

/* Every alert the engine raised, in order, plus a count per kind.
 * by_kind is indexed by gt_alert_kind: by_kind[GT_ALERT_SOIL_DRY] is how
 * many soil_dry alerts were raised. */
typedef struct {
    gt_alert alerts[HARNESS_ALERT_MAX];
    size_t   total;                          /* size_t: an unsigned count type */
    uint32_t by_kind[GT_ALERT_KIND_COUNT];
    int      overflowed;                     /* 1 if more than HARNESS_ALERT_MAX arrived */
} alert_recorder;

/* The engine's alert callback (a gt_alert_fn). The engine stores a function
 * pointer to this and calls it for each alert. `alert_ctx` is a `void *`, a
 * pointer to anything: harness_start passes the recorder's address, and
 * here it is turned back into an alert_recorder pointer. */
static inline void record_alert(void *alert_ctx, const gt_alert *alert)
{
    alert_recorder *rec = alert_ctx;
    if ((unsigned)alert->kind < GT_ALERT_KIND_COUNT) {
        rec->by_kind[alert->kind]++;
    }
    if (rec->total < HARNESS_ALERT_MAX) {
        rec->alerts[rec->total] = *alert;
    } else {
        rec->overflowed = 1;
    }
    rec->total++;
}

/* Fixed soil thresholds the rule tests are written against: dry below
 * 400, cleared above 440; wet above 1200, cleared below 1160. They are
 * not the calibrated defaults (analysis.h, notes/Calibration.md), so a
 * recalibration doesn't change what these tests prove about the rules. */
#define HARNESS_DRY_RAW        400u
#define HARNESS_WET_RAW        1200u
#define HARNESS_HYSTERESIS_RAW 40u

/* The engine defaults (analysis.h) with the fixed test soil thresholds above. */
static inline void harness_test_cfg(gt_analysis_cfg *cfg)
{
    gt_analysis_cfg_default(cfg);
    cfg->soil_dry_raw = HARNESS_DRY_RAW;
    cfg->soil_wet_raw = HARNESS_WET_RAW;
    cfg->hysteresis_raw = HARNESS_HYSTERESIS_RAW;
}

/* Empty the recorder and start the engine with `cfg`, or harness_test_cfg
 * when cfg is NULL. Returns gt_analysis_init's status. */
static inline gt_status harness_start(gt_analysis *analysis, alert_recorder *rec,
                                      const gt_analysis_cfg *cfg)
{
    gt_analysis_cfg default_cfg;
    memset(rec, 0, sizeof *rec);
    if (cfg == NULL) {
        harness_test_cfg(&default_cfg);
        cfg = &default_cfg;
    }
    return gt_analysis_init(analysis, cfg, record_alert, rec);
}

/* A DATA record: one reading `raw` from `sensor_id` at `timestamp_us`.
 * The `(gt_record){ .field = ... }` form builds a struct with the named
 * fields set and every other field 0. seq is left 0: the engine ignores it. */
static inline gt_record data_rec(uint8_t sensor_id, uint64_t timestamp_us, uint32_t raw)
{
    return (gt_record){ .type = GT_REC_DATA, .sensor_id = sensor_id,
                        .timestamp_us = timestamp_us, .value = raw };
}

/* A GAP record: `missed` readings from `sensor_id` (or GT_SENSOR_ALL)
 * never arrived, starting at `timestamp_us`. */
static inline gt_record gap_rec(uint8_t sensor_id, uint64_t timestamp_us, uint32_t missed)
{
    return (gt_record){ .type = GT_REC_GAP, .sensor_id = sensor_id,
                        .timestamp_us = timestamp_us, .value = missed };
}

/* Feed one record (a shorthand so tests read as a script). */
static inline void feed(gt_analysis *analysis, gt_record record)
{
    gt_analysis_feed(analysis, &record);
}

/* Feed `count` readings of `raw` from `sensor_id`, `period_us` apart,
 * the first at start_us. Returns the time the next reading would be due,
 * so runs chain: t = feed_run(...); t = feed_run(..., t, ...). */
static inline uint64_t feed_run(gt_analysis *analysis, uint8_t sensor_id, uint64_t start_us,
                                uint32_t count, uint32_t raw, uint64_t period_us)
{
    uint64_t reading_us = start_us;
    /* Invariant: reading_index readings have been fed; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < count; reading_index++) {
        feed(analysis, data_rec(sensor_id, reading_us, raw));
        reading_us += period_us;
    }
    return reading_us;
}

/* feed_run for soil at the engine's soil period (60 s by default). */
static inline uint64_t feed_soil_run(gt_analysis *analysis, uint64_t start_us, uint32_t count,
                                     uint32_t raw)
{
    return feed_run(analysis, GT_SENSOR_SOIL, start_us, count, raw,
                    analysis->cfg.soil_period_us);
}

/* feed_run for light at the engine's light period (1 s by default). */
static inline uint64_t feed_light_run(gt_analysis *analysis, uint64_t start_us, uint32_t count,
                                      uint32_t raw)
{
    return feed_run(analysis, GT_SENSOR_LIGHT, start_us, count, raw,
                    analysis->cfg.light_period_us);
}

/* The nth (0 = first) alert of `kind` the recorder kept, or NULL if there
 * are fewer. For scripts where other alerts (e.g. a day's
 * analysis_insufficient_data) are mixed in, so the index isn't fixed. */
static inline const gt_alert *harness_find_alert(const alert_recorder *rec, gt_alert_kind kind,
                                                 unsigned nth)
{
    size_t kept = rec->total < HARNESS_ALERT_MAX ? rec->total : HARNESS_ALERT_MAX;
    /* Invariant: `nth` more alerts of `kind` are still to be skipped past alert_index. */
    for (size_t alert_index = 0; alert_index < kept; alert_index++) {
        if (rec->alerts[alert_index].kind == kind) {
            if (nth == 0) {
                return &rec->alerts[alert_index];
            }
            nth--;
        }
    }
    return NULL;
}

/* Check the recorder against `expected`, one count per alert kind
 * (index by gt_alert_kind; kinds left out of an initializer are 0). Every
 * kind is checked, so an extra or duplicate alert of any kind fails the
 * test, and the total and overflow flag are checked too. Use it through
 * EXPECT_ALERTS so a failure names the test's line, not this one. */
static inline void expect_alerts_at(const alert_recorder *rec,
                                    const uint32_t expected[GT_ALERT_KIND_COUNT],
                                    const char *file, int line)
{
    size_t expected_total = 0;
    /* Invariant: kinds below kind_index are checked; expected_total sums their counts. */
    for (unsigned kind_index = 0; kind_index < GT_ALERT_KIND_COUNT; kind_index++) {
        expected_total += expected[kind_index];
        if (rec->by_kind[kind_index] != expected[kind_index]) {
            fprintf(stderr, "    %s:%d: %s alerts: got %u, expected %u\n", file, line,
                    gt_alert_name((gt_alert_kind)kind_index),
                    (unsigned)rec->by_kind[kind_index], (unsigned)expected[kind_index]);
            check_failures++;
        }
    }
    if (rec->total != expected_total) {
        fprintf(stderr, "    %s:%d: total alerts: got %zu, expected %zu\n", file, line,
                rec->total, expected_total);
        check_failures++;
    }
    if (rec->overflowed) {
        fprintf(stderr, "    %s:%d: more than %d alerts raised\n", file, line,
                HARNESS_ALERT_MAX);
        check_failures++;
    }
}

#define EXPECT_ALERTS(rec, expected) expect_alerts_at((rec), (expected), __FILE__, __LINE__)

#endif
