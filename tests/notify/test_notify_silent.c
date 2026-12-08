/* Unit tests for the no-data alarm in the notification policy
 * (src/notify/notify_policy.c).
 *
 * Purpose: the analysis engine only notices a sensor going offline when
 * some record arrives, so if the hub or storage is down nothing reaches
 * the log and the engine says nothing. The policy times the silence itself
 * on the monotonic clock (immune to NTP steps). The rules (notify_policy.h):
 * no tail pass with records for 10 min since init or the last records:
 * SEND GT_NOTIFY_NO_DATA once (value = minutes); records again: CANCEL it
 * and SEND GT_NOTIFY_DATA_RESUMED (or SUPPRESS superseded if it was never
 * sent); a second silence within 6 h of the last no-data text: SUPPRESS
 * cooldown, and its resume SUPPRESS not_notified. Run under make test /
 * asan / memcheck. Implements NPS-01 through NPS-06. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"

#define T0_US     POLICY_T0_US
#define MONO0_US  POLICY_MONO0_US
#define MIN_US    POLICY_MIN_US
#define HOUR_US   POLICY_HOUR_US
#define SILENT_US GT_NOTIFY_SILENT_US

/* Tick the policy with only the monotonic clock having moved `after_us`
 * past MONO0 (the wall clock moves the same). */
static void tick_after(gt_notify_policy *policy, uint64_t after_us)
{
    gt_notify_policy_tick(policy, T0_US + after_us, MONO0_US + after_us);
}

/* Records arrive at monotonic MONO0 + after_us (stamped the same log time). */
static void records_after(gt_notify_policy *policy, uint64_t after_us)
{
    gt_notify_policy_records(policy, T0_US + after_us, MONO0_US + after_us);
}

/* ---- NPS-01: 10 min with no records after start: one no-data text ----
 * 1 us short of 10 min: nothing. At 10 min: SEND no_data, value 10. */
static void test_nps01_silence_texted(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    tick_after(&policy, SILENT_US - 1u);
    CHECK_EQ(rec.total, 0u);
    tick_after(&policy, SILENT_US);

    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_NO_DATA, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.value, 10u);
    }
    CHECK_EQ(policy.silent, 1);
}

/* ---- NPS-02: a long silence is texted once ----
 * Ticks every minute for 2 h of silence: one no-data text in all. */
static void test_nps02_long_silence_once(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    /* Invariant: ticks at minutes 1 .. minute_index - 1 have been made. */
    for (uint64_t minute_index = 1; minute_index <= 120u; minute_index++) {
        tick_after(&policy, minute_index * MIN_US);
    }

    CHECK_EQ(rec.sends, 1u);
    CHECK_EQ(rec.total, 1u);
}

/* ---- NPS-03: records again: data resumed ----
 * Silence texted at 10 min; records at 30 min: CANCEL no_data (answered
 * 0: it was sent), then SEND data_resumed. */
static void test_nps03_resumed_texted(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    tick_after(&policy, SILENT_US);
    records_after(&policy, 30u * MIN_US);

    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_CANCEL, GT_NOTIFY_NO_DATA), 1u);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_DATA_RESUMED), 1u);
    CHECK_EQ(policy.silent, 0);
    CHECK_EQ(policy.no_data.notified, 0);
}

/* ---- NPS-04: a second silence within 6 h: cooldown ----
 * Silence texted, data resumed at 30 min; silent again from 40 min: at 50
 * min SUPPRESS cooldown; its resume at 70 min: not_notified. */
static void test_nps04_second_silence_cooldown(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    tick_after(&policy, SILENT_US);
    records_after(&policy, 30u * MIN_US);
    records_after(&policy, 40u * MIN_US);
    tick_after(&policy, 50u * MIN_US);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_COOLDOWN);
    records_after(&policy, 70u * MIN_US);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_NOT_NOTIFIED);

    CHECK_EQ(rec.sends, 2u);
}

/* ---- NPS-05: records every minute: never silent ----
 * Records and a tick every minute for 3 h: no decision at all. */
static void test_nps05_steady_records_quiet(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    /* Invariant: minutes 1 .. minute_index - 1 had records and a tick. */
    for (uint64_t minute_index = 1; minute_index <= 180u; minute_index++) {
        policy_advance(&policy, T0_US + minute_index * MIN_US);
    }

    CHECK_EQ(rec.total, 0u);
    CHECK_EQ(policy.log_now_us, T0_US + 3u * HOUR_US);
}

/* ---- NPS-06: data back before the no-data text went out ----
 * The outbox still held the no-data text: the CANCEL drops it (answered
 * 1), and the resume is SUPPRESS superseded. */
static void test_nps06_resume_supersedes_unsent(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    tick_after(&policy, SILENT_US);
    rec.cancel_result = 1;
    records_after(&policy, SILENT_US + MIN_US);

    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_SUPERSEDED);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_DATA_RESUMED), 0u);
}

static const test_case_t tests[] = {
    { "NPS-01", "10 min with no records: one no-data text", test_nps01_silence_texted },
    { "NPS-02", "long silence texted once",                 test_nps02_long_silence_once },
    { "NPS-03", "records again: data resumed texted",       test_nps03_resumed_texted },
    { "NPS-04", "second silence within 6 h: cooldown",      test_nps04_second_silence_cooldown },
    { "NPS-05", "records every minute: never silent",       test_nps05_steady_records_quiet },
    { "NPS-06", "data back before no-data sent: nothing",   test_nps06_resume_supersedes_unsent },
};

int main(void)
{
    return RUN_TESTS(tests);
}
