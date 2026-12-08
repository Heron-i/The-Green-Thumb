#ifndef LOG_TAIL_HARNESS_H
#define LOG_TAIL_HARNESS_H

/* Shared setup for the log tail tests (tests/notify/test_log_tail_*.c).
 *
 * The tail (src/notify/log_tail.c) reads segments through gt_file_ops, so
 * a test builds real segments byte by byte in tests/fake_file.h with the
 * real encoders, then changes them between passes the way a live log
 * changes: storage appends records (tail_append), leaves half a record
 * (tail_append_bytes), recovery cuts the file (tail_cut), a byte goes bad
 * (tail_corrupt), a new day's segment appears (tail_put_segment).
 *
 * Records are soil DATA with seq = their number and timestamp
 * TAIL_T0_US + seq seconds, value 500 + seq, so a test can tell from a
 * captured record exactly which one it was.
 *
 * tail_run_pass runs one pass and checks the tail never wrote, cut,
 * renamed or deleted anything and closed every file it opened. The fake
 * filesystem and the capture are file-level statics (a fake_fs is about
 * 70 KB). Header-only (static inline). */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "ipc.h"
#include "log_record.h"
#include "log_tail.h"

#define TAIL_DAY_24 "log-20261024.bin"
#define TAIL_DAY_25 "log-20261025.bin"
#define TAIL_DAY_26 "log-20261026.bin"
#define TAIL_T0_US  (20000ull * 86400ull * 1000000ull)
#define TAIL_RECORD_OFFSET(record_index) (GT_SEG_HEADER_SZ + (uint64_t)(record_index) * GT_REC_SIZE)
#define TAIL_MAX_CAPTURED 200
/* A pass limit larger than any test log, for passes that should read everything. */
#define TAIL_NO_LIMIT     100000u

static fake_fs tail_fs;   /* static: a fake_fs is about 70 KB (see fake_file.h) */

/* Every record the tail handed over (a record is valid only during the
 * callback, so each is copied). stop_after > 0 makes the callback ask to
 * stop once that many records have arrived in total. */
typedef struct {
    gt_record records[TAIL_MAX_CAPTURED];
    size_t    count;
    size_t    stop_after;
} tail_capture;

static tail_capture tail_captured;

/* The gt_log_record_fn for tests: copy the record, then go on or stop. */
static inline int tail_capture_record(void *fn_ctx, const gt_record *record)
{
    tail_capture *capture = fn_ctx;
    if (capture->count < TAIL_MAX_CAPTURED) {
        capture->records[capture->count] = *record;
    }
    capture->count++;
    return capture->stop_after > 0 && capture->count >= capture->stop_after;
}

/* Reset the fake directory and the capture; returns the ops to pass. */
static inline const gt_file_ops *tail_reset(void)
{
    memset(&tail_captured, 0, sizeof tail_captured);
    return fake_fs_ops(&tail_fs);
}

/* The test record numbered `seq`: soil DATA, timestamp T0 + seq s. */
static inline gt_record tail_record(uint32_t seq)
{
    return (gt_record){ .type = GT_REC_DATA, .sensor_id = GT_SENSOR_SOIL, .seq = seq,
                        .timestamp_us = TAIL_T0_US + (uint64_t)seq * 1000000u,
                        .value = 500u + seq };
}

/* The open slot for `name`, or NULL (and a failed check: a test bug). */
static inline fake_file *tail_file(const char *name)
{
    int slot = fake_fs_find_slot(&tail_fs, name);
    CHECK(slot >= 0);
    return slot < 0 ? NULL : &tail_fs.files[slot];
}

/* Append raw bytes to `name` (storage's write, as the reader sees it). */
static inline void tail_append_bytes(const char *name, const uint8_t *bytes, size_t len)
{
    fake_file *file = tail_file(name);
    if (file == NULL || file->len + len > FAKE_FILE_MAX_BYTES) {
        CHECK(0);   /* a test sizing bug */
        return;
    }
    memcpy(&file->data[file->len], bytes, len);
    file->len += len;
}

/* Append records first_seq .. first_seq + count - 1 to `name`. */
static inline void tail_append(const char *name, uint32_t first_seq, uint32_t count)
{
    /* Invariant: records first_seq .. first_seq + record_index - 1 are appended. */
    for (uint32_t record_index = 0; record_index < count; record_index++) {
        uint8_t bytes[GT_REC_SIZE];
        gt_record record = tail_record(first_seq + record_index);
        CHECK_EQ(gt_record_encode(&record, bytes), GT_OK);
        tail_append_bytes(name, bytes, sizeof bytes);
    }
}

/* Append records first_seq .. first_seq + count - 1 to `name`, stamped
 * first_timestamp_us, + 1 s, ... instead of their usual times: readings
 * taken after a reboot that reuse lost seqs. */
static inline void tail_append_at(const char *name, uint32_t first_seq, uint32_t count,
                                  uint64_t first_timestamp_us)
{
    /* Invariant: records first_seq .. first_seq + record_index - 1 are appended. */
    for (uint32_t record_index = 0; record_index < count; record_index++) {
        uint8_t bytes[GT_REC_SIZE];
        gt_record record = tail_record(first_seq + record_index);
        record.timestamp_us = first_timestamp_us + (uint64_t)record_index * 1000000u;
        CHECK_EQ(gt_record_encode(&record, bytes), GT_OK);
        tail_append_bytes(name, bytes, sizeof bytes);
    }
}

/* Create `name` holding a header and records first_seq .. + count - 1. */
static inline void tail_put_segment(const char *name, uint32_t first_seq, uint32_t count)
{
    uint8_t header_bytes[GT_SEG_HEADER_SZ];
    const gt_seg_header header = { .created_at_us = TAIL_T0_US };
    CHECK_EQ(gt_seg_header_encode(&header, header_bytes), GT_OK);
    CHECK_EQ(fake_fs_put(&tail_fs, name, header_bytes, sizeof header_bytes), GT_OK);
    tail_append(name, first_seq, count);
}

/* Cut `name` to `len` bytes (storage recovery's ftruncate). */
static inline void tail_cut(const char *name, size_t len)
{
    fake_file *file = tail_file(name);
    if (file == NULL || len > file->len) {
        CHECK(0);
        return;
    }
    file->len = len;
}

/* XOR one byte of `name`, so a magic or CRC no longer matches. */
static inline void tail_corrupt(const char *name, uint64_t offset, uint8_t xor_mask)
{
    fake_file *file = tail_file(name);
    if (file == NULL || offset >= file->len) {
        CHECK(0);
        return;
    }
    file->data[offset] ^= xor_mask;
}

/* Run one pass that must succeed, and check the tail left the log as it
 * was: nothing written, cut, renamed or deleted; every handle closed. */
static inline gt_log_tail_pass tail_run_pass(gt_log_tail *tail, const gt_file_ops *ops,
                                             uint32_t max_records)
{
    gt_log_tail_pass pass;
    memset(&pass, 0x5A, sizeof pass);
    CHECK_EQ(gt_log_tail_pass_ops(tail, ops, &tail_fs, max_records, tail_capture_record,
                                  &tail_captured, &pass), GT_OK);
    CHECK_EQ(tail_fs.pwrite_calls, 0);
    CHECK_EQ(tail_fs.ftruncate_calls, 0);
    CHECK_EQ(tail_fs.rename_calls, 0);
    CHECK_EQ(tail_fs.unlink_calls, 0);
    CHECK_EQ(tail_fs.fsync_calls, 0);
    CHECK_EQ(tail_fs.fsync_dir_calls, 0);
    CHECK_EQ(fake_fs_open_handles(&tail_fs), 0);
    return pass;
}

/* 1 if captured records [from, from + count) are seqs first_seq, first_seq
 * + 1, ... with their test timestamps and values. */
static inline int tail_captured_run(size_t from, uint32_t first_seq, uint32_t count)
{
    if (from + count > tail_captured.count || from + count > TAIL_MAX_CAPTURED) {
        return 0;
    }
    /* Invariant: captured records from .. from + record_index - 1 matched. */
    for (uint32_t record_index = 0; record_index < count; record_index++) {
        gt_record want = tail_record(first_seq + record_index);
        const gt_record *got = &tail_captured.records[from + record_index];
        if (got->seq != want.seq || got->timestamp_us != want.timestamp_us
            || got->value != want.value || got->type != want.type
            || got->sensor_id != want.sensor_id) {
            return 0;
        }
    }
    return 1;
}

/* 1 if captured records [from, from + count) have seqs first_seq,
 * first_seq + 1, ... and timestamps first_timestamp_us, + 1 s, ... (the
 * records tail_append_at wrote). */
static inline int tail_captured_at(size_t from, uint32_t first_seq, uint32_t count,
                                   uint64_t first_timestamp_us)
{
    if (from + count > tail_captured.count || from + count > TAIL_MAX_CAPTURED) {
        return 0;
    }
    /* Invariant: captured records from .. from + record_index - 1 matched. */
    for (uint32_t record_index = 0; record_index < count; record_index++) {
        const gt_record *got = &tail_captured.records[from + record_index];
        if (got->seq != first_seq + record_index
            || got->timestamp_us != first_timestamp_us + (uint64_t)record_index * 1000000u) {
            return 0;
        }
    }
    return 1;
}

#endif
