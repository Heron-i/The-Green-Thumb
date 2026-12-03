/* Unit tests for storage_main's heartbeat values and clock wait
 * (src/storage/storage_clock_wait.c): gt_storage_beat_values,
 * gt_storage_clock_plausible and gt_storage_wait_for_clock.
 *
 * Purpose: prove what each heartbeat reports (Mechanism E, PF-10):
 * progress is the records committed so far, and stall_ms is how long the
 * flush thread has gone without finishing a pass: 0 before storage is
 * open or before its first pass, and capped at UINT32_MAX rather than
 * wrapping. Also proves the date half of the clock check (no reading
 * before the project start is trusted), and that the clock wait (PF-20)
 * returns at once, logging nothing, when the log already holds a segment
 * or cannot be listed. Uses tests/fake_file.h for storage; SCW-07 and
 * SCW-08 use a real directory under /tmp. Run under make test / asan /
 * memcheck. Implements SCW-01 through SCW-08.
 *
 * What these tests cannot prove: the adjtimex half of
 * gt_storage_clock_synced, or the 120 s wait on an unsynced Pi (both
 * checked on the Pi with the network unplugged). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "fake_file.h"
#include "log_record.h"
#include "storage.h"
#include "storage_clock_wait.h"

#define TODAY_US     ((uint64_t)(1792972800u + 3600u) * 1000000u)   /* 2026-10-26 01:00 UTC */
#define PASS_MS      5000u

static fake_fs fs;   /* static: a fake_fs is about 70 KB (see fake_file.h) */

/* How many times the code under test called the log callback. */
static size_t log_calls;

/* The log callback the tests pass: only counts calls. */
static void count_log(void *log_ctx, gt_log_level level, const char *event, const char *fields)
{
    (void)log_ctx;
    (void)level;
    (void)event;
    (void)fields;
    log_calls++;
}

/* Open storage on a fresh fake. */
static gt_storage *open_storage(void)
{
    gt_storage *storage = NULL;
    gt_storage_open_args args = { .ops = fake_fs_ops(&fs), .ctx = &fs, .now_us = TODAY_US };
    CHECK_EQ(gt_storage_open_ops(&args, &storage, NULL), GT_OK);
    return storage;
}

/* ---- SCW-01: no storage yet: progress and stall are 0 ---- */
static void test_scw01_no_storage(void)
{
    uint32_t progress = 99, stall_ms = 99;
    gt_storage_beat_values(NULL, PASS_MS, &progress, &stall_ms);
    CHECK_EQ(progress, 0);
    CHECK_EQ(stall_ms, 0);
}

/* ---- SCW-02: no flush pass yet: stall is 0 ---- */
static void test_scw02_no_pass_yet(void)
{
    gt_storage *storage = open_storage();
    uint32_t progress = 99, stall_ms = 99;
    gt_storage_beat_values(storage, PASS_MS, &progress, &stall_ms);
    CHECK_EQ(stall_ms, 0);
    gt_storage_close(storage);
}

/* ---- SCW-03: stall is the time since the last pass ---- */
static void test_scw03_stall_since_pass(void)
{
    gt_storage *storage = open_storage();
    gt_storage_note_flush_pass(storage, PASS_MS);
    uint32_t progress = 0, stall_ms = 0;
    gt_storage_beat_values(storage, PASS_MS + 250u, &progress, &stall_ms);
    CHECK_EQ(stall_ms, 250);
    /* A beat at (or before) the pass's own time is not a stall. */
    gt_storage_beat_values(storage, PASS_MS, &progress, &stall_ms);
    CHECK_EQ(stall_ms, 0);
    gt_storage_close(storage);
}

/* ---- SCW-04: a huge stall is capped, not wrapped ---- */
static void test_scw04_stall_capped(void)
{
    gt_storage *storage = open_storage();
    gt_storage_note_flush_pass(storage, 1);
    uint32_t progress = 0, stall_ms = 0;
    gt_storage_beat_values(storage, (uint64_t)UINT32_MAX + 10u, &progress, &stall_ms);
    CHECK_EQ(stall_ms, UINT32_MAX);
    gt_storage_close(storage);
}

/* ---- SCW-05: progress counts committed records ---- */
static void test_scw05_progress_committed(void)
{
    gt_storage *storage = open_storage();
    const gt_record record = {
        .type = GT_REC_DATA, .sensor_id = GT_SENSOR_SOIL,
        .seq = 1, .timestamp_us = 8000, .value = 900,
    };
    uint8_t wire[GT_REC_SIZE];
    CHECK_EQ(gt_record_encode(&record, wire), GT_OK);
    CHECK_EQ(gt_storage_append(storage, wire, 0, NULL), GT_OK);
    uint32_t progress = 99, stall_ms = 0;
    gt_storage_beat_values(storage, PASS_MS, &progress, &stall_ms);
    CHECK_EQ(progress, 0);   /* pending, not yet committed */
    CHECK_EQ(gt_storage_flush(storage, NULL), GT_OK);
    gt_storage_beat_values(storage, PASS_MS, &progress, &stall_ms);
    CHECK_EQ(progress, 1);
    gt_storage_close(storage);
}

/* ---- SCW-06: clock before the project start is not trusted ---- */
static void test_scw06_clock_plausible(void)
{
    CHECK_EQ(gt_storage_clock_plausible(0), 0);   /* 1970: no network time, no RTC */
    CHECK_EQ(gt_storage_clock_plausible(GT_EARLIEST_VALID_S - 1u), 0);
    CHECK_EQ(gt_storage_clock_plausible(GT_EARLIEST_VALID_S), 1);
    CHECK_EQ(gt_storage_clock_plausible(TODAY_US / 1000000u), 1);
}

/* ---- SCW-07: wait returns at once on a non-empty log ---- */
static void test_scw07_wait_skips_nonempty(void)
{
    char dir[32] = "/tmp/gt-scw-XXXXXX";   /* the X's are filled in by mkdtemp */
    CHECK(mkdtemp(dir) != NULL);
    char segment_path[64];
    snprintf(segment_path, sizeof segment_path, "%s/log-20261026.bin", dir);
    FILE *segment = fopen(segment_path, "w");   /* FILE is C's buffered file handle */
    CHECK(segment != NULL);
    if (segment != NULL) {
        fclose(segment);
    }
    gt_storage_heartbeat heartbeat;
    memset(&heartbeat, 0, sizeof heartbeat);
    heartbeat.log = count_log;
    log_calls = 0;
    gt_storage_wait_for_clock(dir, &heartbeat);
    CHECK_EQ(log_calls, 0);
    unlink(segment_path);
    rmdir(dir);
}

/* ---- SCW-08: wait returns at once if the log can't be listed ---- */
static void test_scw08_wait_skips_unlistable(void)
{
    gt_storage_heartbeat heartbeat;
    memset(&heartbeat, 0, sizeof heartbeat);
    heartbeat.log = count_log;
    log_calls = 0;
    gt_storage_wait_for_clock("/tmp/gt-scw-does-not-exist", &heartbeat);
    CHECK_EQ(log_calls, 0);
}

static const test_case_t tests[] = {
    { "SCW-01", "no storage yet: progress and stall are 0", test_scw01_no_storage },
    { "SCW-02", "no flush pass yet: stall is 0", test_scw02_no_pass_yet },
    { "SCW-03", "stall is the time since the last pass", test_scw03_stall_since_pass },
    { "SCW-04", "a huge stall is capped, not wrapped", test_scw04_stall_capped },
    { "SCW-05", "progress counts committed records", test_scw05_progress_committed },
    { "SCW-06", "clock before project start not trusted", test_scw06_clock_plausible },
    { "SCW-07", "wait returns at once on non-empty log", test_scw07_wait_skips_nonempty },
    { "SCW-08", "wait returns at once if log unlistable", test_scw08_wait_skips_unlistable },
};

int main(void) { return RUN_TESTS(tests); }
