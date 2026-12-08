/* Unit tests for stale alerts in the notification policy
 * (src/notify/notify_policy.c).
 *
 * Purpose: "prevent plant-care alerts from being generated using stale
 * sensor data". If the notifier was down for hours and catches up on old
 * records, it must not text "your soil is dry" about a morning that is
 * long over. The rules (notify_policy.h): a plant-care problem or a
 * watering whose record time is more than 2 h behind the wall clock is
 * SUPPRESS stale and counts as not texted; exactly 2 h is still fresh; a
 * wall clock behind the record time (no NTP yet after a boot) is never
 * stale; recoveries aren't judged stale (the user was told of the problem
 * and should hear it is over). Run under make test / asan / memcheck.
 * Implements NSL-01 through NSL-05. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"

#define T0_US    POLICY_T0_US
#define HOUR_US  POLICY_HOUR_US
#define DAY_US   (24u * POLICY_HOUR_US)
#define STALE_US GT_NOTIFY_STALE_US

/* ---- NSL-01: a dry alert over 2 h old is stale; so is its clear ----
 * soil_dry stamped T0 + 1 h, seen at wall time 2 h + 1 us later: SUPPRESS
 * stale, not texted. Its clear later: SUPPRESS not_notified. */
static void test_nsl01_old_dry_is_stale(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    gt_alert dry = make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + HOUR_US, 380u);
    gt_notify_policy_alert(&policy, &dry, dry.timestamp_us + STALE_US + 1u, 0);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_STALE);
    CHECK_EQ(policy.dry.notified, 0);

    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL,
                                     T0_US + 5u * HOUR_US, 600u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_NOT_NOTIFIED);
    CHECK_EQ(rec.sends, 0u);
}

/* ---- NSL-02: exactly 2 h old is still fresh ---- */
static void test_nsl02_two_hours_is_fresh(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    gt_alert dry = make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + HOUR_US, 380u);
    gt_notify_policy_alert(&policy, &dry, dry.timestamp_us + STALE_US, 0);

    CHECK_EQ(rec.sends, 1u);
}

/* ---- NSL-03: a wall clock behind the record is not stale ----
 * (Booted without network time: the wall clock reads a day early.) The
 * alert is texted. */
static void test_nsl03_clock_behind_not_stale(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    gt_alert dry = make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + DAY_US, 380u);
    gt_notify_policy_alert(&policy, &dry, T0_US, 0);

    CHECK_EQ(rec.sends, 1u);
}

/* ---- NSL-04: watering, too wet and low light are judged stale too ----
 * Each seen 3 h after its record time: SUPPRESS stale, nothing texted, and
 * none of them is remembered as texted (the same low-light day can still
 * be texted fresh). */
static void test_nsl04_other_problems_stale(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    uint64_t late_us = 3u * HOUR_US;

    gt_watered_event watered = make_watered(T0_US + HOUR_US, 450u, 950u);
    gt_notify_policy_watered(&policy, &watered, watered.start_us + late_us, 0);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_STALE);
    CHECK_EQ(policy.last_watered_us, 0u);

    gt_alert wet = make_alert(GT_ALERT_OVERWATERED, GT_SENSOR_SOIL, T0_US + 50u * HOUR_US, 1300u);
    gt_notify_policy_alert(&policy, &wet, wet.timestamp_us + late_us, 0);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_STALE);

    gt_alert dark = make_alert(GT_ALERT_LOW_LIGHT, GT_SENSOR_LIGHT, T0_US + 3u * DAY_US, 2500u);
    gt_notify_policy_alert(&policy, &dark, dark.timestamp_us + late_us, 0);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_STALE);
    CHECK_EQ(policy.has_low_light_day, 0);

    CHECK_EQ(rec.sends, 0u);
    policy_alert(&policy, dark);
    CHECK_EQ(rec.sends, 1u);
}

/* ---- NSL-05: a recovery is texted however late ----
 * Too wet texted fresh; its clear seen 5 h after its record time: CANCEL
 * then SEND. */
static void test_nsl05_recovery_never_stale(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_alert(&policy, make_alert(GT_ALERT_OVERWATERED, GT_SENSOR_SOIL, T0_US + 50u * HOUR_US,
                                     1300u));
    gt_alert cleared = make_alert(GT_ALERT_OVERWATERED_CLEARED, GT_SENSOR_SOIL,
                                  T0_US + 60u * HOUR_US, 1100u);
    gt_notify_policy_alert(&policy, &cleared, cleared.timestamp_us + 5u * HOUR_US, 0);

    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_WET_CLEARED), 1u);
}

static const test_case_t tests[] = {
    { "NSL-01", "dry over 2 h old is stale; so is its clear", test_nsl01_old_dry_is_stale },
    { "NSL-02", "exactly 2 h old is still fresh",           test_nsl02_two_hours_is_fresh },
    { "NSL-03", "wall clock behind the record: not stale",  test_nsl03_clock_behind_not_stale },
    { "NSL-04", "watering, wet, low light judged stale",    test_nsl04_other_problems_stale },
    { "NSL-05", "a recovery is texted however late",        test_nsl05_recovery_never_stale },
};

int main(void)
{
    return RUN_TESTS(tests);
}
