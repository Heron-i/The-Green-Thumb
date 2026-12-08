#ifndef NOTIFY_RUNNER_HARNESS_H
#define NOTIFY_RUNNER_HARNESS_H

/* Shared setup for the notifier runner tests
 * (tests/notify/test_notify_runner_*.c).
 *
 * The runner (src/notify/notify_runner.c) reads the log through gt_file_ops,
 * saves its state through gt_file_ops and sends through
 * gt_sms_transport_ops, so a test gives it two fake directories (the log
 * and the state; tests/fake_file.h), a fake phone (tests/fake_sms.h) and a
 * log-line recorder, and drives it with scripted clocks:
 *
 *   minute M   wall clock RUNNER_T0_US + M minutes, monotonic clock
 *              RUNNER_MONO0_US + M minutes (they move together)
 *   records    soil DATA appended to the day's segment, one a minute
 *              (runner_soil: values and record times chosen by the test)
 *   settle     runner_settle(runner, M): at minute M, passes until the log
 *              is read, then ticks until nothing is in flight or due
 *
 * Every fake and the runner are file-level statics (a fake_fs is about
 * 70 KB, the runner keeps a day of light readings). Header-only. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "analysis.h"
#include "check.h"
#include "fake_file.h"
#include "fake_sms.h"
#include "gt_log.h"
#include "ipc.h"
#include "log_record.h"
#include "notify_runner.h"

#define RUNNER_T0_US     (20000ull * 86400ull * 1000000ull)   /* 2024-10-04 00:00 UTC */
#define RUNNER_MONO0_US  1000000000ull
#define RUNNER_MIN_US    (60ull * 1000000u)
#define RUNNER_SEGMENT   "log-20241004.bin"
#define RUNNER_LOG_MAX   64
#define RUNNER_FIELDS_MAX 200

static fake_fs  runner_log_fs;
static fake_fs  runner_state_fs;
static fake_sms runner_sms;
static const gt_file_ops *runner_log_ops;
static const gt_file_ops *runner_state_ops;
static const gt_sms_transport_ops *runner_sms_ops;
static uint32_t runner_next_seq;

/* Every log line the runner wrote: event name and fields. */
typedef struct {
    char         events[RUNNER_LOG_MAX][40];
    char         fields[RUNNER_LOG_MAX][RUNNER_FIELDS_MAX];
    gt_log_level levels[RUNNER_LOG_MAX];
    size_t       count;
} runner_log_capture;

static runner_log_capture runner_logged;

static inline void runner_record_log(void *log_ctx, gt_log_level level, const char *event,
                                     const char *fields)
{
    runner_log_capture *capture = log_ctx;
    if (capture->count < RUNNER_LOG_MAX) {
        snprintf(capture->events[capture->count], sizeof capture->events[0], "%s", event);
        snprintf(capture->fields[capture->count], sizeof capture->fields[0], "%s",
                 fields != NULL ? fields : "");
        capture->levels[capture->count] = level;
    }
    capture->count++;
}

/* How many lines of `event` were logged. */
static inline unsigned runner_log_count(const char *event)
{
    unsigned count = 0;
    size_t kept = runner_logged.count < RUNNER_LOG_MAX ? runner_logged.count : RUNNER_LOG_MAX;
    /* Invariant: count = lines below line_index named event. */
    for (size_t line_index = 0; line_index < kept; line_index++) {
        if (strcmp(runner_logged.events[line_index], event) == 0) {
            count++;
        }
    }
    return count;
}

/* The fields of the first line of `event`, or "" if none. */
static inline const char *runner_log_fields(const char *event)
{
    size_t kept = runner_logged.count < RUNNER_LOG_MAX ? runner_logged.count : RUNNER_LOG_MAX;
    /* Invariant: no line below line_index is named event. */
    for (size_t line_index = 0; line_index < kept; line_index++) {
        if (strcmp(runner_logged.events[line_index], event) == 0) {
            return runner_logged.fields[line_index];
        }
    }
    return "";
}

/* Empty both directories, the phone and the log capture; the log directory
 * gets today's segment with just its header. */
static inline void runner_reset(void)
{
    runner_log_ops = fake_fs_ops(&runner_log_fs);
    runner_state_ops = fake_fs_ops(&runner_state_fs);
    runner_sms_ops = fake_sms_ops(&runner_sms);
    memset(&runner_logged, 0, sizeof runner_logged);
    runner_next_seq = 1;
    uint8_t header_bytes[GT_SEG_HEADER_SZ];
    const gt_seg_header header = { .created_at_us = RUNNER_T0_US };
    CHECK_EQ(gt_seg_header_encode(&header, header_bytes), GT_OK);
    CHECK_EQ(fake_fs_put(&runner_log_fs, RUNNER_SEGMENT, header_bytes, sizeof header_bytes),
             GT_OK);
}

/* Forget the log capture only (a restart's lines start afresh). */
static inline void runner_clear_log(void)
{
    memset(&runner_logged, 0, sizeof runner_logged);
}

/* Args for a runner over the fakes: default thresholds, the fake phone
 * (dry_run: none), the state directory (with_state: else none). */
static inline gt_notify_runner_args runner_args(int with_state, int dry_run)
{
    gt_notify_runner_args args;
    memset(&args, 0, sizeof args);
    gt_analysis_cfg_default(&args.analysis_cfg);
    args.log_ops = runner_log_ops;
    args.log_dir = &runner_log_fs;
    args.state_ops = with_state ? runner_state_ops : NULL;
    args.state_dir = with_state ? &runner_state_fs : NULL;
    args.transport = dry_run ? NULL : runner_sms_ops;
    args.transport_ctx = dry_run ? NULL : &runner_sms;
    args.log = runner_record_log;
    args.log_ctx = &runner_logged;
    return args;
}

static inline uint64_t runner_wall(uint32_t minute)
{
    return RUNNER_T0_US + (uint64_t)minute * RUNNER_MIN_US;
}

static inline uint64_t runner_mono(uint32_t minute)
{
    return RUNNER_MONO0_US + (uint64_t)minute * RUNNER_MIN_US;
}

/* Append `count` soil readings of `value`, at minutes first_minute,
 * first_minute + 1, ... (record time), with the next seqs. */
static inline void runner_soil(uint32_t first_minute, uint32_t count, uint32_t value)
{
    fake_file *file = NULL;
    int slot = fake_fs_find_slot(&runner_log_fs, RUNNER_SEGMENT);
    CHECK(slot >= 0);
    if (slot < 0) {
        return;
    }
    file = &runner_log_fs.files[slot];
    /* Invariant: readings 0 .. reading_index - 1 are appended. */
    for (uint32_t reading_index = 0; reading_index < count; reading_index++) {
        gt_record record = { .type = GT_REC_DATA, .sensor_id = GT_SENSOR_SOIL,
                             .seq = runner_next_seq++,
                             .timestamp_us = runner_wall(first_minute + reading_index),
                             .value = value };
        if (file->len + GT_REC_SIZE > FAKE_FILE_MAX_BYTES) {
            CHECK(0);   /* a test sizing bug */
            return;
        }
        CHECK_EQ(gt_record_encode(&record, &file->data[file->len]), GT_OK);
        file->len += GT_REC_SIZE;
    }
}

/* At `minute`: read everything new, then tick until nothing is in flight
 * or due (at most 20 ticks, all at the same minute). */
static inline void runner_settle(gt_notify_runner *runner, uint32_t minute)
{
    int passes = 0;
    /* Invariant: each pass so far reported more records waiting. */
    while (gt_notify_runner_pass(runner, runner_wall(minute), runner_mono(minute)) && passes < 50) {
        passes++;
    }
    /* Invariant: tick_count ticks have run at this minute. */
    for (int tick_count = 0; tick_count < 20; tick_count++) {
        gt_notify_runner_tick(runner, runner_wall(minute), runner_mono(minute));
        if (!gt_notify_runner_busy(runner, runner_wall(minute))) {
            break;
        }
    }
}

#endif
