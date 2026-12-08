/* Unit tests for writing and reading plant_notify's state file
 * (src/notify/notify_state.c: gt_notify_state_write_ops / _read_ops).
 *
 * Purpose: the state file lives on the SD card, and the Pi can lose power
 * at any moment. If a power cut could leave the file half-written, a
 * restart would lose which texts were already sent (and send them again)
 * or which are still owed. The rules (notify_state.h): write goes to
 * notify.state.tmp, fsync, rename over notify.state, fsync the directory,
 * so after a power cut at any point the file is the old one or the new
 * one, whole; a failed write returns GT_ERR_IO and leaves no .tmp behind;
 * read tells a first run (no file) from a damaged or unreadable file and
 * never changes anything unless it loaded. Uses tests/fake_file.h, whose
 * power-cut model keeps only what was fsynced. Run under make test / asan
 * / memcheck. Implements NSF-01 through NSF-08. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "ipc.h"
#include "notify_outbox.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"
#include "notify_state.h"
#include "notify_state_harness.h"

/* The filled state the tests save ("A"), and a second one differing in
 * the cursor offset ("B"). static: kept off the stack. */
static gt_log_cursor    saved_cursor;
static gt_notify_policy saved_policy;
static decision_recorder saved_rec;
static gt_outbox        saved_outbox;

/* What a read loads into. */
static gt_log_cursor    loaded_cursor;
static gt_notify_policy loaded_policy;
static decision_recorder loaded_rec;
static gt_outbox        loaded_outbox;

/* The fake's ops, as fake_fs_ops returned them when the test reset its fake. */
static const gt_file_ops *fake_ops;

#define OFFSET_A 184u
#define OFFSET_B 208u

/* Write state A (state_fill), or B when `second` is set. */
static gt_status write_state(fake_fs *fs, int second)
{
    state_fill(&saved_cursor, &saved_policy, &saved_rec, &saved_outbox);
    if (second) {
        saved_cursor.offset = OFFSET_B;
    }
    return gt_notify_state_write_ops(fake_ops, fs, &saved_cursor, &saved_policy,
                                     &saved_outbox);
}

/* Read into a blank target whose cursor offset is the sentinel 999.
 * *missing_out gets the read's answer. */
static gt_status read_state(fake_fs *fs, int *missing_out)
{
    state_blank(&loaded_cursor, &loaded_policy, &loaded_rec, &loaded_outbox);
    loaded_cursor.offset = 999u;
    *missing_out = -1;
    return gt_notify_state_read_ops(fake_ops, fs, &loaded_cursor, &loaded_policy,
                                    &loaded_outbox, missing_out);
}

/* ---- NSF-01: write then read gives back the state ----
 * One fsync (the .tmp), one rename, one fsync_dir; notify.state is 1132
 * bytes, no .tmp is left, no handle stays open. Read: GT_OK, not missing,
 * every saved field equal. */
static void test_nsf01_write_then_read(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);

    CHECK_EQ(write_state(&fs, 0), GT_OK);
    CHECK_EQ(fs.fsync_calls, 1);
    CHECK_EQ(fs.rename_calls, 1);
    CHECK_EQ(fs.fsync_dir_calls, 1);
    const fake_file *file = fake_fs_file(&fs, GT_NOTIFY_STATE_NAME);
    CHECK(file != NULL);
    if (file != NULL) {
        CHECK_EQ(file->len, GT_NOTIFY_STATE_SIZE);
    }
    CHECK(fake_fs_file(&fs, GT_NOTIFY_STATE_TMP) == NULL);

    int missing = -1;
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(missing, 0);
    check_state_equal(&saved_cursor, &saved_policy, &saved_outbox, &loaded_cursor,
                      &loaded_policy, &loaded_outbox);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
    CHECK_EQ(fs.bad_handle_calls, 0);
}

/* ---- NSF-02: a finished write survives a power cut ----
 * A written, B written, power cut: B is read back. */
static void test_nsf02_survives_power_cut(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);

    CHECK_EQ(write_state(&fs, 0), GT_OK);
    CHECK_EQ(write_state(&fs, 1), GT_OK);
    fake_fs_power_cut(&fs);

    int missing = -1;
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(loaded_cursor.offset, OFFSET_B);
}

/* ---- NSF-03: power cut before the directory fsync: old file, whole ----
 * A written; writing B fails at fsync_dir: GT_ERR_IO. Power cut: A is
 * read back whole. */
static void test_nsf03_cut_before_dir_sync(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);

    CHECK_EQ(write_state(&fs, 0), GT_OK);
    fs.fail_fsync_dir_call = fs.fsync_dir_calls + 1;
    CHECK_EQ(write_state(&fs, 1), GT_ERR_IO);
    fake_fs_power_cut(&fs);

    int missing = -1;
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(loaded_cursor.offset, OFFSET_A);
}

/* ---- NSF-04: a torn write of the .tmp leaves the old file ----
 * A written; writing B's bytes stops after 100 (GT_ERR_IO). notify.state
 * still reads as A, the .tmp is gone, no handle is open. */
static void test_nsf04_torn_tmp_write(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);

    CHECK_EQ(write_state(&fs, 0), GT_OK);
    fs.fail_pwrite_call = fs.pwrite_calls + 1;
    fs.pwrite_torn_bytes = 100u;
    CHECK_EQ(write_state(&fs, 1), GT_ERR_IO);

    CHECK(fake_fs_file(&fs, GT_NOTIFY_STATE_TMP) == NULL);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
    int missing = -1;
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(loaded_cursor.offset, OFFSET_A);
}

/* ---- NSF-05: fsync or rename failing leaves the old file ----
 * A written; B's fsync fails: GT_ERR_IO, A read back, also after a power
 * cut. Then B's rename fails: GT_ERR_IO, A read back, no .tmp. */
static void test_nsf05_fsync_or_rename_fails(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);
    int missing = -1;

    CHECK_EQ(write_state(&fs, 0), GT_OK);
    fs.fail_fsync_call = fs.fsync_calls + 1;
    CHECK_EQ(write_state(&fs, 1), GT_ERR_IO);
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(loaded_cursor.offset, OFFSET_A);
    fake_fs_power_cut(&fs);
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(loaded_cursor.offset, OFFSET_A);

    fs.fail_rename_call = fs.rename_calls + 1;
    CHECK_EQ(write_state(&fs, 1), GT_ERR_IO);
    CHECK(fake_fs_file(&fs, GT_NOTIFY_STATE_TMP) == NULL);
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(loaded_cursor.offset, OFFSET_A);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
}

/* ---- NSF-06: no file is a first run; other failures aren't ----
 * Empty directory: GT_ERR_IO, missing = 1. The listing failing: GT_ERR_IO,
 * missing = 0. The open failing: GT_ERR_IO, missing = 0. The target keeps
 * its sentinel each time. */
static void test_nsf06_missing_vs_io_error(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);
    int missing = -1;

    CHECK_EQ(read_state(&fs, &missing), GT_ERR_IO);
    CHECK_EQ(missing, 1);
    CHECK_EQ(loaded_cursor.offset, 999u);

    CHECK_EQ(write_state(&fs, 0), GT_OK);
    fs.fail_list_call = fs.list_calls + 1;
    CHECK_EQ(read_state(&fs, &missing), GT_ERR_IO);
    CHECK_EQ(missing, 0);
    CHECK_EQ(loaded_cursor.offset, 999u);

    fs.fail_open_call = fs.open_calls + 1;
    CHECK_EQ(read_state(&fs, &missing), GT_ERR_IO);
    CHECK_EQ(missing, 0);
    CHECK_EQ(loaded_cursor.offset, 999u);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
}

/* ---- NSF-07: a wrong-size or damaged file is GT_ERR_CORRUPT ----
 * A 100-byte notify.state, then a full-size one with one byte changed:
 * GT_ERR_CORRUPT, missing = 0, target untouched, no handle left open. */
static void test_nsf07_bad_file_corrupt(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);
    int missing = -1;
    uint8_t bytes[GT_NOTIFY_STATE_SIZE];
    memset(bytes, 0x4E, sizeof bytes);

    CHECK_EQ(fake_fs_put(&fs, GT_NOTIFY_STATE_NAME, bytes, 100u), GT_OK);
    CHECK_EQ(read_state(&fs, &missing), GT_ERR_CORRUPT);
    CHECK_EQ(missing, 0);
    CHECK_EQ(loaded_cursor.offset, 999u);

    fake_ops = fake_fs_ops(&fs);
    state_fill(&saved_cursor, &saved_policy, &saved_rec, &saved_outbox);
    CHECK_EQ(gt_notify_state_encode(&saved_cursor, &saved_policy, &saved_outbox, bytes), GT_OK);
    bytes[500] ^= 0x10u;
    CHECK_EQ(fake_fs_put(&fs, GT_NOTIFY_STATE_NAME, bytes, sizeof bytes), GT_OK);
    CHECK_EQ(read_state(&fs, &missing), GT_ERR_CORRUPT);
    CHECK_EQ(missing, 0);
    CHECK_EQ(loaded_cursor.offset, 999u);
    CHECK_EQ(fake_fs_open_handles(&fs), 0);
}

/* ---- NSF-08: a leftover .tmp is overwritten; NULL args refused ----
 * A 2000-byte junk notify.state.tmp from a crash: the write still works,
 * leaves notify.state at 1132 bytes and no .tmp. NULL arguments to write
 * and read are GT_ERR_INVAL. */
static void test_nsf08_leftover_tmp_and_null_args(void)
{
    static fake_fs fs;
    fake_ops = fake_fs_ops(&fs);
    static uint8_t junk[2000];
    memset(junk, 0xEE, sizeof junk);
    CHECK_EQ(fake_fs_put(&fs, GT_NOTIFY_STATE_TMP, junk, sizeof junk), GT_OK);

    CHECK_EQ(write_state(&fs, 0), GT_OK);
    const fake_file *file = fake_fs_file(&fs, GT_NOTIFY_STATE_NAME);
    CHECK(file != NULL);
    if (file != NULL) {
        CHECK_EQ(file->len, GT_NOTIFY_STATE_SIZE);
    }
    CHECK(fake_fs_file(&fs, GT_NOTIFY_STATE_TMP) == NULL);
    int missing = -1;
    CHECK_EQ(read_state(&fs, &missing), GT_OK);
    CHECK_EQ(loaded_cursor.offset, OFFSET_A);

    const gt_file_ops *ops = fake_ops;
    CHECK_EQ(gt_notify_state_write_ops(NULL, &fs, &saved_cursor, &saved_policy, &saved_outbox),
             GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_write_ops(ops, &fs, NULL, &saved_policy, &saved_outbox),
             GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_read_ops(ops, &fs, &loaded_cursor, &loaded_policy, &loaded_outbox,
                                      NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_state_read_ops(ops, &fs, NULL, &loaded_policy, &loaded_outbox, &missing),
             GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    { "NSF-01", "write then read gives back the state",     test_nsf01_write_then_read },
    { "NSF-02", "a finished write survives a power cut",    test_nsf02_survives_power_cut },
    { "NSF-03", "cut before dir fsync: old file, whole",    test_nsf03_cut_before_dir_sync },
    { "NSF-04", "torn .tmp write leaves the old file",      test_nsf04_torn_tmp_write },
    { "NSF-05", "fsync or rename failing: old file",        test_nsf05_fsync_or_rename_fails },
    { "NSF-06", "no file is a first run; others aren't",    test_nsf06_missing_vs_io_error },
    { "NSF-07", "wrong-size or damaged file: corrupt",      test_nsf07_bad_file_corrupt },
    { "NSF-08", "leftover .tmp overwritten; NULL refused",  test_nsf08_leftover_tmp_and_null_args },
};

int main(void)
{
    return RUN_TESTS(tests);
}
