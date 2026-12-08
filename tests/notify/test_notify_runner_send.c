/* Unit tests for plant_notify's work loop, from log records to a text
 * (src/notify/notify_runner.c), on fake files and a fake phone.
 *
 * Purpose: the end-to-end path inside the notifier: readings in the log
 * become an alert, the alert a queued text, the text a send, the send's
 * answer a log line and a saved state. The rules (notify_runner.h): each
 * tick starts the next due text or looks in on the one in flight, one at
 * a time; a failure that may work later is retried after a minute; a 401
 * drops the text and says the credentials are wrong; a dry run logs the
 * text instead of sending it; a pass reads at most pass_records records;
 * the log is only ever read. Run under make test / asan / memcheck.
 * Implements NRN-01 through NRN-08. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "fake_file.h"
#include "fake_sms.h"
#include "ipc.h"
#include "notify_outbox.h"
#include "notify_runner.h"
#include "notify_runner_harness.h"
#include "notify_state.h"

static gt_notify_runner runner;   /* static: large (see notify_runner.h) */

/* Start a runner at minute 0 over the fakes, with a state directory. */
static void start_at_zero(int dry_run)
{
    gt_notify_runner_args args = runner_args(1, dry_run);
    CHECK_EQ(gt_notify_runner_start(&runner, &args, runner_wall(0), runner_mono(0)), GT_OK);
}

/* Readings that make the engine raise soil_dry: 5 of 450, then 15 of 380,
 * at minutes first_minute onwards (default thresholds: dry below 400). */
static void dry_spell_readings(uint32_t first_minute)
{
    runner_soil(first_minute, 5u, 450u);
    runner_soil(first_minute + 5u, 15u, 380u);
}

/* ---- NRN-01: dry soil in the log: one text, sent and saved ----
 * Readings at minutes 1-20 go dry. At minute 21: one alert, one text
 * queued and sent with the dry wording, the outbox empty, and the state
 * file says the dry text went out. */
static void test_nrn01_dry_soil_one_text(void)
{
    runner_reset();
    start_at_zero(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);

    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(fake_sms_count(&runner_sms, "the soil is dry"), 1u);
    CHECK_EQ(runner_log_count("notify_alert"), 1u);
    CHECK_EQ(runner_log_count("notify_queued"), 1u);
    CHECK_EQ(runner_log_count("sms_attempt"), 1u);
    CHECK_EQ(runner_log_count("sms_sent"), 1u);
    CHECK(strstr(runner_log_fields("sms_sent"), "http=201") != NULL);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 0u);
    CHECK_EQ(runner_sms.bad_calls, 0);

    static gt_log_cursor cursor;
    static gt_notify_policy saved;
    static gt_outbox saved_outbox;
    saved = runner.policy;
    saved.dry.notified = 0;
    gt_outbox_init(&saved_outbox);
    int missing = -1;
    CHECK_EQ(gt_notify_state_read_ops(runner_state_ops, &runner_state_fs, &cursor, &saved,
                                      &saved_outbox, &missing), GT_OK);
    CHECK_EQ(saved.dry.notified, 1);
    CHECK_EQ(gt_outbox_count(&saved_outbox), 0u);
    CHECK_EQ(cursor.last_seq, 20u);
}

/* ---- NRN-02: no records for 10 min: the no-data text ---- */
static void test_nrn02_no_records_texted(void)
{
    runner_reset();
    start_at_zero(0);
    runner_settle(&runner, 9u);
    CHECK_EQ(runner_sms.sent_count, 0u);
    runner_settle(&runner, 10u);

    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(fake_sms_count(&runner_sms, "no new readings stored"), 1u);
}

/* ---- NRN-03: a 503 is tried again a minute later, then sent ----
 * The first send answers 503: sms_failed with reason=http and
 * retry_in_s=60, nothing more that minute. At minute 22 the second try is
 * answered 201: sms_sent attempt=2. */
static void test_nrn03_retry_after_503(void)
{
    runner_reset();
    runner_sms.answers[0] = (gt_sms_outcome){ .exited = 1, .http_code = 503 };
    runner_sms.answer_count = 1;
    start_at_zero(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);

    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(runner_log_count("sms_failed"), 1u);
    CHECK(strstr(runner_log_fields("sms_failed"), "reason=http") != NULL);
    CHECK(strstr(runner_log_fields("sms_failed"), "retry_in_s=60") != NULL);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 1u);

    runner_settle(&runner, 22u);
    CHECK_EQ(runner_sms.sent_count, 2u);
    CHECK_EQ(runner_log_count("sms_sent"), 1u);
    CHECK(strstr(runner_log_fields("sms_sent"), "attempt=2") != NULL);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 0u);
}

/* ---- NRN-04: a 401 drops the text and says the credentials are bad ----
 * sms_dropped and notify_config_error (ERROR); nothing is retried an hour
 * later. */
static void test_nrn04_unauthorized_dropped(void)
{
    runner_reset();
    runner_sms.answers[0] = (gt_sms_outcome){ .exited = 1, .http_code = 401 };
    runner_sms.answer_count = 1;
    start_at_zero(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);

    CHECK_EQ(runner_log_count("sms_dropped"), 1u);
    CHECK_EQ(runner_log_count("notify_config_error"), 1u);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 0u);
    runner_soil(21u, 40u, 380u);
    runner_settle(&runner, 61u);
    CHECK_EQ(runner_sms.sent_count, 1u);
}

/* ---- NRN-05: a dry run logs the text instead of sending it ----
 * No transport: sms_dry_run carries the text, sms_sent says dry_run=1,
 * the phone gets nothing. */
static void test_nrn05_dry_run_logs_text(void)
{
    runner_reset();
    start_at_zero(1);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);

    CHECK_EQ(runner_log_count("sms_dry_run"), 1u);
    CHECK(strstr(runner_log_fields("sms_dry_run"), "the soil is dry") != NULL);
    CHECK(strstr(runner_log_fields("sms_sent"), "dry_run=1") != NULL);
    CHECK_EQ(runner_sms.start_calls, 0);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 0u);
}

/* ---- NRN-06: a pass reads at most pass_records records ----
 * pass_records 5 and 20 new records: the first pass handles 5 and says
 * more; four passes in all read them. */
static void test_nrn06_pass_limit(void)
{
    runner_reset();
    gt_notify_runner_args args = runner_args(1, 0);
    args.pass_records = 5u;
    CHECK_EQ(gt_notify_runner_start(&runner, &args, runner_wall(0), runner_mono(0)), GT_OK);
    dry_spell_readings(1u);

    CHECK_EQ(gt_notify_runner_pass(&runner, runner_wall(21), runner_mono(21)), 1);
    CHECK_EQ(runner.records, 5u);
    int passes = 1;
    int more = 1;
    /* Invariant: `passes` passes have run; `more` is what the last one said. */
    while (more && passes < 10) {
        more = gt_notify_runner_pass(&runner, runner_wall(21), runner_mono(21));
        passes++;
    }
    CHECK_EQ(runner.records, 20u);
    CHECK_EQ(passes, 4);
    CHECK_EQ(more, 0);
}

/* ---- NRN-07: the log is only ever read ----
 * After a run that read, queued, sent and saved: the log directory saw no
 * write, cut, sync, rename or delete and has no open handle; the state
 * directory holds only notify.state. */
static void test_nrn07_log_only_read(void)
{
    runner_reset();
    start_at_zero(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);
    gt_notify_runner_stop(&runner, runner_wall(21), runner_mono(21));

    CHECK_EQ(runner_log_fs.pwrite_calls, 0);
    CHECK_EQ(runner_log_fs.ftruncate_calls, 0);
    CHECK_EQ(runner_log_fs.fsync_calls, 0);
    CHECK_EQ(runner_log_fs.fsync_dir_calls, 0);
    CHECK_EQ(runner_log_fs.rename_calls, 0);
    CHECK_EQ(runner_log_fs.unlink_calls, 0);
    CHECK_EQ(fake_fs_open_handles(&runner_log_fs), 0);
    CHECK(fake_fs_file(&runner_state_fs, GT_NOTIFY_STATE_NAME) != NULL);
    CHECK(fake_fs_file(&runner_state_fs, GT_NOTIFY_STATE_TMP) == NULL);
    CHECK_EQ(fake_fs_open_handles(&runner_state_fs), 0);
}

/* ---- NRN-08: a send that can't start is retried; one that never can,
 * dropped ----
 * The phone refuses to start (GT_ERR_IO): sms_failed reason=start, tried
 * again a minute later. A transport answering GT_ERR_INVAL (a text that
 * can never be sent): sms_dropped reason=unsendable. */
static void test_nrn08_start_failures(void)
{
    runner_reset();
    runner_sms.start_status = GT_ERR_IO;
    start_at_zero(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);
    CHECK_EQ(runner_log_count("sms_failed"), 1u);
    CHECK(strstr(runner_log_fields("sms_failed"), "reason=start") != NULL);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 1u);

    runner_sms.start_status = GT_OK;
    runner_settle(&runner, 22u);
    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(runner_log_count("sms_sent"), 1u);

    runner_reset();
    runner_sms.start_status = GT_ERR_INVAL;
    start_at_zero(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);
    CHECK_EQ(runner_log_count("sms_dropped"), 1u);
    CHECK(strstr(runner_log_fields("sms_dropped"), "reason=unsendable") != NULL);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 0u);
}

static const test_case_t tests[] = {
    { "NRN-01", "dry soil: one text, sent and saved",       test_nrn01_dry_soil_one_text },
    { "NRN-02", "no records for 10 min: no-data text",      test_nrn02_no_records_texted },
    { "NRN-03", "a 503 is retried a minute later, then sent", test_nrn03_retry_after_503 },
    { "NRN-04", "a 401 drops the text, says bad credentials", test_nrn04_unauthorized_dropped },
    { "NRN-05", "a dry run logs the text instead",          test_nrn05_dry_run_logs_text },
    { "NRN-06", "a pass reads at most pass_records",        test_nrn06_pass_limit },
    { "NRN-07", "the log is only ever read",                test_nrn07_log_only_read },
    { "NRN-08", "can't start: retried; never can: dropped", test_nrn08_start_failures },
};

int main(void)
{
    return RUN_TESTS(tests);
}
