/* Unit tests for the start and stop log lines of a storage run
 * (src/storage/storage_run_log.c): gt_storage_log_open_info and
 * gt_storage_log_stop.
 *
 * Purpose: prove storage_main reports what open found (unclean_shutdown,
 * recovery_event, segment_corrupt, recovery_unlisted, then storage_start
 * with the (N, T) batch settings, PF-11) and where the log ended
 * (storage_stop with the segment and last committed seq, PF-14), with the
 * level and fields DESIGN.md names. Each test passes a log callback that
 * records every call, so the exact lines are checked without stderr. Uses
 * tests/fake_file.h for the storage gt_storage_log_stop reads. Run under
 * make test / asan / memcheck. Implements SPL-01 through SPL-08.
 *
 * What these tests cannot prove: that storage_main calls them at the right
 * moments (checked by running storage_main on the Pi). */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "log_record.h"
#include "storage.h"
#include "storage_run_log.h"

#define TODAY_US      ((uint64_t)(1792972800u + 3600u) * 1000000u)   /* 2026-10-26 01:00 UTC */
#define TODAY_SEGMENT "log-20261026.bin"
#define MAX_LOGGED    8
#define BATCH_N       64
#define BATCH_T_S     60

static fake_fs fs;   /* static: a fake_fs is about 70 KB (see fake_file.h) */

/* Every call the code under test made to the log callback, in order. */
typedef struct {
    size_t       count;
    char         events[MAX_LOGGED][32];
    char         fields[MAX_LOGGED][160];   /* "" when fields was NULL */
    gt_log_level levels[MAX_LOGGED];
} log_record_book;

static log_record_book book;

/* The log callback the tests pass: copies each call into the book. */
static void record_log(void *log_ctx, gt_log_level level, const char *event, const char *fields)
{
    log_record_book *records = log_ctx;
    if (records->count == MAX_LOGGED) {
        return;
    }
    strncpy(records->events[records->count], event, sizeof records->events[0] - 1);
    strncpy(records->fields[records->count], fields != NULL ? fields : "",
            sizeof records->fields[0] - 1);
    records->levels[records->count] = level;
    records->count++;
}

/* A fresh book and an open_info for a clean start on a new segment. */
static gt_storage_open_info fresh_info(void)
{
    memset(&book, 0, sizeof book);
    gt_storage_open_info info;
    memset(&info, 0, sizeof info);
    strcpy(info.active_name, TODAY_SEGMENT);
    info.created = 1;
    return info;
}

/* Open storage on a fresh fake with a fresh log book. */
static gt_storage *open_storage(void)
{
    gt_storage *storage = NULL;
    gt_storage_open_args args = { .ops = fake_fs_ops(&fs), .ctx = &fs, .now_us = TODAY_US };
    CHECK_EQ(gt_storage_open_ops(&args, &storage, NULL), GT_OK);
    memset(&book, 0, sizeof book);
    return storage;
}

/* ---- SPL-01: clean start logs only storage_start ---- */
static void test_spl01_clean_start(void)
{
    gt_storage_open_info info = fresh_info();
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S);
    CHECK_EQ(book.count, 1);
    CHECK(strcmp(book.events[0], "storage_start") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_INFO);
    CHECK(strcmp(book.fields[0], "segment=" TODAY_SEGMENT
                 " created=1 last_seq=none batch_n=64 batch_t_s=60") == 0);
}

/* ---- SPL-02: storage_start carries the last seq ---- */
static void test_spl02_start_with_last_seq(void)
{
    gt_storage_open_info info = fresh_info();
    info.created = 0;
    info.has_last = 1;
    info.last_seq = 41;
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S);
    CHECK_EQ(book.count, 1);
    CHECK(strcmp(book.fields[0], "segment=" TODAY_SEGMENT
                 " created=0 last_seq=41 batch_n=64 batch_t_s=60") == 0);
}

/* ---- SPL-03: unclean shutdown is a WARN before start ---- */
static void test_spl03_unclean_shutdown(void)
{
    gt_storage_open_info info = fresh_info();
    info.unclean_shutdown = 1;
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S);
    CHECK_EQ(book.count, 2);
    CHECK(strcmp(book.events[0], "unclean_shutdown") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_WARN);
    CHECK(strcmp(book.fields[0], "") == 0);
    CHECK(strcmp(book.events[1], "storage_start") == 0);
}

/* ---- SPL-04: a truncated newest segment is a recovery_event ---- */
static void test_spl04_recovery_truncated(void)
{
    gt_storage_open_info info = fresh_info();
    info.recovered = 1;
    strcpy(info.recovered_name, TODAY_SEGMENT);
    info.recovery.outcome = GT_RECOVER_TRUNCATED;
    info.recovery.bytes_removed = 30;
    info.recovery.records_removed = 1;
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S);
    CHECK_EQ(book.count, 2);
    CHECK(strcmp(book.events[0], "recovery_event") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_WARN);
    CHECK(strcmp(book.fields[0], "segment=" TODAY_SEGMENT
                 " bytes_removed=30 records_removed=1") == 0);
}

/* ---- SPL-05: a clean recovery is INFO, a rename is an ERROR ---- */
static void test_spl05_clean_and_corrupt(void)
{
    gt_storage_open_info info = fresh_info();
    info.recovered = 1;
    strcpy(info.recovered_name, TODAY_SEGMENT);
    info.recovery.outcome = GT_RECOVER_CLEAN;
    info.older_count = 1;
    strcpy(info.older[0].name, "log-20261025.bin");
    info.older[0].report.outcome = GT_RECOVER_RENAMED;
    info.older[0].report.bytes_removed = 7;
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S);
    CHECK_EQ(book.count, 3);
    CHECK(strcmp(book.events[0], "recovery_event") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_INFO);
    CHECK(strcmp(book.events[1], "segment_corrupt") == 0);
    CHECK_EQ(book.levels[1], GT_LOG_ERROR);
    CHECK(strcmp(book.fields[1], "segment=log-20261025.bin bytes=7") == 0);
    CHECK(strcmp(book.events[2], "storage_start") == 0);
}

/* ---- SPL-06: unlisted older segments are counted ---- */
static void test_spl06_recovery_unlisted(void)
{
    gt_storage_open_info info = fresh_info();
    info.older_unlisted = 3;
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S);
    CHECK_EQ(book.count, 2);
    CHECK(strcmp(book.events[0], "recovery_unlisted") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_WARN);
    CHECK(strcmp(book.fields[0], "segments=3") == 0);
}

/* ---- SPL-07: clean stop on an empty log ---- */
static void test_spl07_stop_empty(void)
{
    gt_storage *storage = open_storage();
    gt_storage_log_stop(record_log, &book, storage, GT_OK);
    CHECK_EQ(book.count, 1);
    CHECK(strcmp(book.events[0], "storage_stop") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_INFO);
    CHECK(strcmp(book.fields[0], "clean=1 segment=" TODAY_SEGMENT
                 " last_seq=none committed=0 refused=0") == 0);
    gt_storage_close(storage);
}

/* ---- SPL-08: failed stop is an ERROR with last seq ---- */
static void test_spl08_stop_failed_with_seq(void)
{
    gt_storage *storage = open_storage();
    const gt_record record = {
        .type = GT_REC_DATA, .sensor_id = GT_SENSOR_SOIL,
        .seq = 5, .timestamp_us = 8000, .value = 900,
    };
    uint8_t wire[GT_REC_SIZE];
    CHECK_EQ(gt_record_encode(&record, wire), GT_OK);
    CHECK_EQ(gt_storage_append(storage, wire, 0, NULL), GT_OK);
    CHECK_EQ(gt_storage_flush(storage, NULL), GT_OK);
    gt_storage_log_stop(record_log, &book, storage, GT_ERR_IO);
    CHECK_EQ(book.count, 1);
    CHECK_EQ(book.levels[0], GT_LOG_ERROR);
    CHECK(strcmp(book.fields[0], "clean=0 segment=" TODAY_SEGMENT
                 " last_seq=5 committed=1 refused=0") == 0);
    gt_storage_close(storage);
}

static const test_case_t tests[] = {
    { "SPL-01", "clean start logs only storage_start", test_spl01_clean_start },
    { "SPL-02", "storage_start carries the last seq", test_spl02_start_with_last_seq },
    { "SPL-03", "unclean shutdown is a WARN before start", test_spl03_unclean_shutdown },
    { "SPL-04", "truncated segment is a recovery_event", test_spl04_recovery_truncated },
    { "SPL-05", "clean recovery INFO, rename ERROR", test_spl05_clean_and_corrupt },
    { "SPL-06", "unlisted older segments are counted", test_spl06_recovery_unlisted },
    { "SPL-07", "clean stop on an empty log", test_spl07_stop_empty },
    { "SPL-08", "failed stop is an ERROR with last seq", test_spl08_stop_failed_with_seq },
};

int main(void) { return RUN_TESTS(tests); }
