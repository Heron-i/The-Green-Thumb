/* Unit tests for plant_notify across restarts (src/notify/notify_runner.c).
 *
 * Purpose: "restarting the service does not resend notifications that were
 * already completed" and "notification state survives restarts". A restart
 * must not text the past again, must not send a text twice even if it died
 * mid-send, must still send a text it owed, and must keep going if it
 * can't save. The rules (notify_runner.h): start re-reads recent days with
 * everything up to the saved cursor marked replay; a first run treats the
 * whole existing log as replay; a text left in flight is sms_uncertain and
 * dropped; a save failure is logged once per spell and the next good save
 * says so; -r (from_start) reads the whole log as live with no state file.
 * Run under make test / asan / memcheck. Implements NRS-01 through NRS-06. */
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

/* Start (or restart) a runner at `minute` over the fakes, with state. */
static void start_at(uint32_t minute)
{
    gt_notify_runner_args args = runner_args(1, 0);
    CHECK_EQ(gt_notify_runner_start(&runner, &args, runner_wall(minute), runner_mono(minute)),
             GT_OK);
}

/* 5 readings of 450 then 15 of 380 from first_minute: soil_dry. */
static void dry_spell_readings(uint32_t first_minute)
{
    runner_soil(first_minute, 5u, 450u);
    runner_soil(first_minute + 5u, 15u, 380u);
}

/* ---- NRS-01: a restart after a dry text doesn't text it again ----
 * Dry texted at minute 21, clean stop. Restart at minute 22: the day is
 * re-read as replay (notify_replay_done), nothing sent; 10 more dry
 * readings: still nothing. */
static void test_nrs01_restart_no_repeat(void)
{
    runner_reset();
    start_at(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);
    CHECK_EQ(runner_sms.sent_count, 1u);
    gt_notify_runner_stop(&runner, runner_wall(21), runner_mono(21));

    runner_clear_log();
    start_at(22u);
    runner_settle(&runner, 22u);
    CHECK_EQ(runner_log_count("notify_state_loaded"), 1u);
    CHECK_EQ(runner_log_count("notify_replay_done"), 1u);
    CHECK(runner.replayed_records >= 20u);
    runner_soil(22u, 10u, 380u);
    runner_settle(&runner, 32u);

    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(runner_log_count("notify_queued"), 0u);
}

/* ---- NRS-02: died mid-send: uncertain, never sent again ----
 * The phone never answers (the send stays in flight); the runner is
 * abandoned without a stop (kill -9). Restart: sms_uncertain once, the
 * text isn't sent again, and the outbox is empty. */
static void test_nrs02_crash_mid_send(void)
{
    runner_reset();
    runner_sms.polls_before_done = 1000u;
    start_at(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);
    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(runner.sending, 1);

    runner_sms.running = 0;   /* the old process and its curl are gone */
    runner_clear_log();
    start_at(23u);
    runner_settle(&runner, 23u);

    CHECK_EQ(runner_log_count("sms_uncertain"), 1u);
    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(gt_outbox_count(&runner.outbox), 0u);
}

/* ---- NRS-03: a first run doesn't text the past; new readings do ----
 * The log already holds a dry spell (minutes 1-20) when the notifier
 * first starts at minute 30 with no state: replay, nothing sent. Then
 * the plant is watered (10 of 900) and dries again (12 of 380): the
 * watering and the new dry spell are texted. */
static void test_nrs03_first_run_ignores_past(void)
{
    runner_reset();
    dry_spell_readings(1u);
    start_at(30u);
    runner_settle(&runner, 30u);
    CHECK_EQ(runner_log_count("notify_state_fresh"), 1u);
    CHECK(runner.replayed_alerts >= 1u);
    CHECK_EQ(runner_sms.sent_count, 0u);

    runner_soil(31u, 10u, 900u);
    runner_soil(41u, 12u, 380u);
    runner_settle(&runner, 53u);
    CHECK_EQ(fake_sms_count(&runner_sms, "watering detected"), 1u);
    CHECK_EQ(fake_sms_count(&runner_sms, "the soil is dry"), 1u);
}

/* ---- NRS-04: a text still owed is sent after a restart ----
 * The phone can't start (network down): the dry text waits for a retry.
 * Clean stop; restart at minute 23 with the phone working: it is sent,
 * once. */
static void test_nrs04_owed_text_sent_after_restart(void)
{
    runner_reset();
    runner_sms.start_status = GT_ERR_IO;
    start_at(0);
    dry_spell_readings(1u);
    runner_settle(&runner, 21u);
    CHECK_EQ(runner_sms.sent_count, 0u);
    gt_notify_runner_stop(&runner, runner_wall(21), runner_mono(21));

    runner_sms.start_status = GT_OK;
    runner_clear_log();
    start_at(23u);
    runner_settle(&runner, 23u);

    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(fake_sms_count(&runner_sms, "the soil is dry"), 1u);
    CHECK_EQ(runner_log_count("sms_sent"), 1u);
}

/* ---- NRS-05: a failing save is logged once; texts still go out ----
 * The save before the send fails (its rename): notify_state_write_error;
 * the text is still sent; the next save works: notify_state_write_ok. */
static void test_nrs05_save_failure_logged(void)
{
    runner_reset();
    start_at(0);
    dry_spell_readings(1u);
    runner_state_fs.fail_rename_call = runner_state_fs.rename_calls + 1;
    runner_settle(&runner, 21u);

    CHECK_EQ(runner_log_count("notify_state_write_error"), 1u);
    CHECK_EQ(runner_log_count("notify_state_write_ok"), 1u);
    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK(fake_fs_file(&runner_state_fs, GT_NOTIFY_STATE_NAME) != NULL);
}

/* ---- NRS-06: -r reads a recorded log as live, with no state ----
 * A dry spell recorded at minutes 1-20; a from_start runner started at
 * minute 600 (the record times, not the clock, are "now"): the dry text is
 * sent, nothing is replay, and no state file is written. */
static void test_nrs06_from_start_mode(void)
{
    runner_reset();
    dry_spell_readings(1u);
    gt_notify_runner_args args = runner_args(0, 0);
    args.from_start = 1;
    CHECK_EQ(gt_notify_runner_start(&runner, &args, runner_wall(600), runner_mono(600)), GT_OK);
    runner_settle(&runner, 600u);

    CHECK_EQ(runner_sms.sent_count, 1u);
    CHECK_EQ(fake_sms_count(&runner_sms, "the soil is dry"), 1u);
    CHECK_EQ(runner.replayed_records, 0u);
    CHECK_EQ(runner_state_fs.open_calls, 0);
    CHECK_EQ(runner_log_count("notify_suppressed"), 0u);
}

static const test_case_t tests[] = {
    { "NRS-01", "restart after a dry text: not texted again", test_nrs01_restart_no_repeat },
    { "NRS-02", "died mid-send: uncertain, never resent",   test_nrs02_crash_mid_send },
    { "NRS-03", "first run ignores the past; new texted",   test_nrs03_first_run_ignores_past },
    { "NRS-04", "a text still owed is sent after restart",  test_nrs04_owed_text_sent_after_restart },
    { "NRS-05", "failing save logged once; texts still go", test_nrs05_save_failure_logged },
    { "NRS-06", "-r reads a recorded log as live, no state", test_nrs06_from_start_mode },
};

int main(void)
{
    return RUN_TESTS(tests);
}
