/* Unit tests for the same-kind cooldown in the notification policy
 * (src/notify/notify_policy.c).
 *
 * Purpose: soil hovering around a threshold can cross it again and again
 * (each crossing is a new alert, even with hysteresis); the user should
 * not get a text every time. The rules (notify_policy.h): a problem of the
 * same kind texted less than 6 h ago (wall clock) is SUPPRESS cooldown and
 * counts as not texted, so its recovery is SUPPRESS not_notified; exactly
 * 6 h later it is texted again; each kind (and each sensor) has its own
 * cooldown. Run under make test / asan / memcheck. Implements NCD-01
 * through NCD-04. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"

#define T0_US   POLICY_T0_US
#define HOUR_US POLICY_HOUR_US
#define MIN_US  POLICY_MIN_US

/* Text a dry spell from `dry_us` that clears at `clear_us` (the clear sent
 * once its 10 min fold hold is over). */
static void dry_spell(gt_notify_policy *policy, uint64_t dry_us, uint64_t clear_us)
{
    policy_alert(policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, dry_us, 380u));
    policy_alert(policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL, clear_us, 600u));
    policy_advance(policy, clear_us + GT_NOTIFY_FOLD_WINDOW_US);
}

/* ---- NCD-01: dry again within 6 h: cooldown, and no clear text ----
 * Dry at T0 + 1 h, cleared at T0 + 2 h: both texted. Dry again at T0 + 3 h
 * (2 h after the first text): SUPPRESS cooldown. Its clear at T0 + 4 h:
 * SUPPRESS not_notified, and no CANCEL is asked for. */
static void test_ncd01_dry_again_within_cooldown(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    dry_spell(&policy, T0_US + HOUR_US, T0_US + 2u * HOUR_US);
    CHECK_EQ(rec.sends, 2u);
    uint32_t cancels_before = rec.cancels;

    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + 3u * HOUR_US,
                                     380u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_COOLDOWN);
    CHECK_EQ(policy.dry.notified, 0);
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL,
                                     T0_US + 4u * HOUR_US, 600u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_NOT_NOTIFIED);
    policy_advance(&policy, T0_US + 5u * HOUR_US);

    CHECK_EQ(rec.sends, 2u);
    CHECK_EQ(rec.cancels, cancels_before);
}

/* ---- NCD-02: exactly 6 h after the last text, dry is texted again ----
 * Dry texted at T0 + 1 h and cleared; dry again at T0 + 7 h: SEND. */
static void test_ncd02_cooldown_ends_at_six_hours(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    dry_spell(&policy, T0_US + HOUR_US, T0_US + 2u * HOUR_US);
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + 7u * HOUR_US,
                                     370u));

    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_DRY), 2u);
    CHECK_EQ(policy.dry.last_sent_us, T0_US + 7u * HOUR_US);
}

/* ---- NCD-03: too wet has its own cooldown, and its clear isn't held ----
 * Wet at T0 + 50 h: SEND (raw, threshold, 48 h). Cleared at T0 + 51 h:
 * CANCEL then SEND straight away. Wet again at T0 + 52 h: cooldown. */
static void test_ncd03_wet_cooldown(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_alert(&policy, make_alert(GT_ALERT_OVERWATERED, GT_SENSOR_SOIL, T0_US + 50u * HOUR_US,
                                     1300u));
    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_WET, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.value, 1300u);
        CHECK_EQ(sent->msg.value2, 1200u);
        CHECK_EQ(sent->msg.value3, 48u);
    }
    policy_alert(&policy, make_alert(GT_ALERT_OVERWATERED_CLEARED, GT_SENSOR_SOIL,
                                     T0_US + 51u * HOUR_US, 1100u));
    CHECK_EQ(rec.cancels, 1u);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_WET_CLEARED), 1u);

    policy_alert(&policy, make_alert(GT_ALERT_OVERWATERED, GT_SENSOR_SOIL, T0_US + 52u * HOUR_US,
                                     1300u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_COOLDOWN);
    CHECK_EQ(rec.sends, 2u);
}

/* ---- NCD-04: cooldowns are per kind and per sensor ----
 * Dry texted at T0 + 1 h; wet a minute later is still texted. The light
 * sensor offline (held 10 min) is texted, and the soil sensor offline
 * right after is texted too. */
static void test_ncd04_cooldown_per_kind_and_sensor(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + HOUR_US, 380u));
    policy_alert(&policy, make_alert(GT_ALERT_OVERWATERED, GT_SENSOR_SOIL,
                                     T0_US + HOUR_US + MIN_US, 1300u));
    CHECK_EQ(rec.sends, 2u);

    uint64_t offline_us = T0_US + 2u * HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_LIGHT, offline_us, 0u));
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_SOIL,
                                     offline_us + MIN_US, 0u));
    policy_advance(&policy, offline_us + MIN_US + GT_NOTIFY_OFFLINE_HOLD_US);

    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SENSOR_OFFLINE), 2u);
    CHECK_EQ(rec.sends, 4u);
}

static const test_case_t tests[] = {
    { "NCD-01", "dry again within 6 h: cooldown, no clear", test_ncd01_dry_again_within_cooldown },
    { "NCD-02", "6 h after the last text: texted again",    test_ncd02_cooldown_ends_at_six_hours },
    { "NCD-03", "too wet: own cooldown, clear not held",    test_ncd03_wet_cooldown },
    { "NCD-04", "cooldowns are per kind and per sensor",    test_ncd04_cooldown_per_kind_and_sensor },
};

int main(void)
{
    return RUN_TESTS(tests);
}
