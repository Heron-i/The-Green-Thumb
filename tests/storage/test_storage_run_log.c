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
 * make test / asan / memcheck. Implements SPL-01 through SPL-12.
 * storage_start also carries cap= (the pending buffer's size, storage_main
 * -c), so an outage run shows which cap it used, and recover_ms= (process
 * start to recovery done). SPL-10 to SPL-12 cover the one-time
 * first_accept line (the first record accepted after start). Together
 * they give DESIGN.md's Recovery time rows (SoakTargets.md C1).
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
#define BATCH_CAP     43690   /* GT_PENDING_MAX_RECORDS, the 1 MB default */
#define RECOVER_MS    12      /* process start to recovery done, in ms */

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
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S, BATCH_CAP,
                             RECOVER_MS);
    CHECK_EQ(book.count, 1);
    CHECK(strcmp(book.events[0], "storage_start") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_INFO);
    CHECK(strcmp(book.fields[0], "segment=" TODAY_SEGMENT
                 " created=1 last_seq=none batch_n=64 batch_t_s=60 cap=43690"
                 " recover_ms=12") == 0);
}

/* ---- SPL-02: storage_start carries the last seq ---- */
static void test_spl02_start_with_last_seq(void)
{
    gt_storage_open_info info = fresh_info();
    info.created = 0;
    info.has_last = 1;
    info.last_seq = 41;
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S, BATCH_CAP,
                             RECOVER_MS);
    CHECK_EQ(book.count, 1);
    CHECK(strcmp(book.fields[0], "segment=" TODAY_SEGMENT
                 " created=0 last_seq=41 batch_n=64 batch_t_s=60 cap=43690"
                 " recover_ms=12") == 0);
}

/* ---- SPL-09: storage_start carries a small test cap ---- */
static void test_spl09_start_with_small_cap(void)
{
    gt_storage_open_info info = fresh_info();
    gt_storage_log_open_info(record_log, &book, &info, 8, 5, 200, 340);
    CHECK_EQ(book.count, 1);
    CHECK(strcmp(book.fields[0], "segment=" TODAY_SEGMENT
                 " created=1 last_seq=none batch_n=8 batch_t_s=5 cap=200"
                 " recover_ms=340") == 0);
}

/* ---- SPL-03: unclean shutdown is a WARN before start ---- */
static void test_spl03_unclean_shutdown(void)
{
    gt_storage_open_info info = fresh_info();
    info.unclean_shutdown = 1;
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S, BATCH_CAP,
                             RECOVER_MS);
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
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S, BATCH_CAP,
                             RECOVER_MS);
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
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S, BATCH_CAP,
                             RECOVER_MS);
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
    gt_storage_log_open_info(record_log, &book, &info, BATCH_N, BATCH_T_S, BATCH_CAP,
                             RECOVER_MS);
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

/* Stats as the rx loop would read them: no record accepted yet, or the
 * newest accepted seq. */
static gt_storage_stats stats_with(int has_last_accepted, uint32_t last_accepted_seq)
{
    gt_storage_stats stats;
    memset(&stats, 0, sizeof stats);
    stats.has_last_accepted = has_last_accepted;
    stats.last_accepted_seq = last_accepted_seq;
    return stats;
}

/* ---- SPL-10: first_accept on an empty log, only once ----
 * Open found no records, so nothing is accepted until has_last_accepted
 * turns 1 (any seq, 0 included); after that it is never due again. */
static void test_spl10_first_accept_empty_log(void)
{
    gt_storage_open_info info = fresh_info();
    gt_first_accept_watch watch;
    gt_first_accept_init(&watch, &info);
    gt_storage_stats none = stats_with(0, 0);
    gt_storage_stats first = stats_with(1, 0);
    gt_storage_stats later = stats_with(1, 7);
    CHECK_EQ(gt_first_accept_due(&watch, &none), 0);
    CHECK_EQ(gt_first_accept_due(&watch, &none), 0);
    CHECK_EQ(gt_first_accept_due(&watch, &first), 1);
    CHECK_EQ(gt_first_accept_due(&watch, &first), 0);
    CHECK_EQ(gt_first_accept_due(&watch, &later), 0);
}

/* ---- SPL-11: first_accept after a restart, only once ----
 * Open found seq 41 on disk, so the stats already say has_last_accepted
 * = 1, last_accepted_seq = 41 before anything new arrives: not due. A new
 * seq (42, or 60 after a GAP) is the first accept; later ones are not. */
static void test_spl11_first_accept_after_restart(void)
{
    gt_storage_open_info info = fresh_info();
    info.has_last = 1;
    info.last_seq = 41;
    gt_first_accept_watch watch;
    gt_first_accept_init(&watch, &info);
    gt_storage_stats on_disk = stats_with(1, 41);
    gt_storage_stats new_after_gap = stats_with(1, 60);
    gt_storage_stats next = stats_with(1, 61);
    CHECK_EQ(gt_first_accept_due(&watch, &on_disk), 0);
    CHECK_EQ(gt_first_accept_due(&watch, &new_after_gap), 1);
    CHECK_EQ(gt_first_accept_due(&watch, &next), 0);
    CHECK_EQ(gt_first_accept_due(NULL, &next), 0);
    CHECK_EQ(gt_first_accept_due(&watch, NULL), 0);
}

/* ---- SPL-12: first_accept line carries both times ---- */
static void test_spl12_first_accept_line(void)
{
    memset(&book, 0, sizeof book);
    gt_storage_log_first_accept(record_log, &book, 350, 20, 42);
    CHECK_EQ(book.count, 1);
    CHECK(strcmp(book.events[0], "first_accept") == 0);
    CHECK_EQ(book.levels[0], GT_LOG_INFO);
    CHECK(strcmp(book.fields[0], "since_start_ms=350 since_scan_ms=20 seq=42") == 0);
    gt_storage_log_first_accept(NULL, &book, 350, 20, 42);   /* NULL log: no-op */
    CHECK_EQ(book.count, 1);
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
    { "SPL-09", "storage_start carries a small test cap", test_spl09_start_with_small_cap },
    { "SPL-10", "first_accept on an empty log, only once", test_spl10_first_accept_empty_log },
    { "SPL-11", "first_accept after a restart, only once", test_spl11_first_accept_after_restart },
    { "SPL-12", "first_accept line carries both times", test_spl12_first_accept_line },
};

int main(void) { return RUN_TESTS(tests); }
