/* Unit tests for sensor-unavailable texts in the notification policy
 * (src/notify/notify_policy.c).
 *
 * Purpose: the "sensor unavailability and recovery" texts. The engine
 * raises sensor_offline after only 3 s without light data, which a loose
 * cable or a sensor restart does all the time; the user should hear only
 * about a sensor that stays gone. The rules (notify_policy.h):
 * sensor_offline is held for 10 min of log time and sent by a tick once
 * the hold is over; sensor_online sooner is SUPPRESS debounce (nothing
 * sent at all); sensor_online after a texted offline asks to CANCEL it
 * and, if it was already sent, texts the recovery; a recovery with no
 * offline text is SUPPRESS not_notified. Run under make test / asan /
 * memcheck. Implements NOF-01 through NOF-06. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"

#define T0_US   POLICY_T0_US
#define HOUR_US POLICY_HOUR_US
#define MIN_US  POLICY_MIN_US
#define HOLD_US GT_NOTIFY_OFFLINE_HOLD_US

/* ---- NOF-01: a short blip sends nothing ----
 * Soil offline at T0 + 1 h, records keep coming (light), soil back after 5
 * min: no text; the online is SUPPRESS debounce. A tick after 20 min still
 * sends nothing. */
static void test_nof01_short_blip_silent(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    uint64_t offline_us = T0_US + HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_SOIL, offline_us, 0u));
    policy_advance(&policy, offline_us + 5u * MIN_US);
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_ONLINE, GT_SENSOR_SOIL,
                                     offline_us + 5u * MIN_US, 0u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_DEBOUNCE);
    policy_advance(&policy, offline_us + 20u * MIN_US);

    CHECK_EQ(rec.sends, 0u);
    CHECK_EQ(policy.offline_held[GT_SENSOR_SOIL], 0);
}

/* ---- NOF-02: held 10 min: offline texted, then the recovery ----
 * Soil offline at T0 + 1 h. Log time 1 us short of the hold: nothing.
 * At the hold: SEND offline (soil, 10 min). Online later: CANCEL (it was
 * sent: the recorder answers 0), then SEND online. */
static void test_nof02_held_then_texted(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    uint64_t offline_us = T0_US + HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_SOIL, offline_us, 0u));
    policy_advance(&policy, offline_us + HOLD_US - 1u);
    CHECK_EQ(rec.sends, 0u);

    policy_advance(&policy, offline_us + HOLD_US);
    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND,
                                                   GT_NOTIFY_SENSOR_OFFLINE, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.sensor_id, GT_SENSOR_SOIL);
        CHECK_EQ(sent->msg.value, 10u);
        CHECK_EQ(sent->msg.event_us, offline_us);
    }

    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_ONLINE, GT_SENSOR_SOIL,
                                     offline_us + HOUR_US, 0u));
    const gt_notify_decision *cancel = find_decision(&rec, GT_NOTIFY_CANCEL,
                                                     GT_NOTIFY_SENSOR_OFFLINE, 0);
    CHECK(cancel != NULL);
    if (cancel != NULL) {
        CHECK_EQ(cancel->msg.sensor_id, GT_SENSOR_SOIL);
    }
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SENSOR_ONLINE), 1u);
    CHECK_EQ(policy.offline[GT_SENSOR_SOIL].notified, 0);
}

/* ---- NOF-03: offline again while already texted: duplicate ----
 * (After a restart the engine can raise sensor_offline again for the same
 * outage.) Offline texted; another offline alert: SUPPRESS duplicate and
 * nothing more is held or sent. */
static void test_nof03_offline_duplicate(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    uint64_t offline_us = T0_US + HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_LIGHT, offline_us, 0u));
    policy_advance(&policy, offline_us + HOLD_US);
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_LIGHT,
                                     offline_us + HOUR_US, 0u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_DUPLICATE);
    policy_advance(&policy, offline_us + 2u * HOUR_US);

    CHECK_EQ(rec.sends, 1u);
}

/* ---- NOF-04: back online before the offline text went out ----
 * Offline texted (queued), but the outbox still holds it unsent when the
 * sensor comes back: the CANCEL drops it (recorder answers 1), and the
 * recovery is SUPPRESS superseded: the user hears nothing at all. */
static void test_nof04_online_supersedes_unsent(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    uint64_t offline_us = T0_US + HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_SOIL, offline_us, 0u));
    policy_advance(&policy, offline_us + HOLD_US);
    rec.cancel_result = 1;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_ONLINE, GT_SENSOR_SOIL,
                                     offline_us + HOLD_US + MIN_US, 0u));

    CHECK_EQ(rec.cancels, 1u);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_SUPERSEDED);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SENSOR_ONLINE), 0u);
}

/* ---- NOF-05: online with no offline before it ----
 * (After a restart, or a sensor's first data.) SUPPRESS not_notified. */
static void test_nof05_online_without_offline(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_ONLINE, GT_SENSOR_LIGHT, T0_US + HOUR_US, 0u));

    CHECK_EQ(rec.sends, 0u);
    CHECK_EQ(rec.cancels, 0u);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_NOT_NOTIFIED);
}

/* ---- NOF-06: a second outage within 6 h: cooldown, no recovery text ----
 * Light offline texted and recovered. Offline again an hour later, held
 * past 10 min: SUPPRESS cooldown at the tick; its online: not_notified. */
static void test_nof06_offline_cooldown(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    uint64_t first_us = T0_US + HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_LIGHT, first_us, 0u));
    policy_advance(&policy, first_us + HOLD_US);
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_ONLINE, GT_SENSOR_LIGHT,
                                     first_us + 20u * MIN_US, 0u));
    CHECK_EQ(rec.sends, 2u);

    uint64_t second_us = first_us + HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_OFFLINE, GT_SENSOR_LIGHT, second_us, 0u));
    policy_advance(&policy, second_us + HOLD_US);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_COOLDOWN);
    policy_alert(&policy, make_alert(GT_ALERT_SENSOR_ONLINE, GT_SENSOR_LIGHT,
                                     second_us + 20u * MIN_US, 0u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_NOT_NOTIFIED);

    CHECK_EQ(rec.sends, 2u);
}

static const test_case_t tests[] = {
    { "NOF-01", "short blip sends nothing",                 test_nof01_short_blip_silent },
    { "NOF-02", "held 10 min: offline texted, then online", test_nof02_held_then_texted },
    { "NOF-03", "offline again while texted: duplicate",    test_nof03_offline_duplicate },
    { "NOF-04", "back before offline text sent: nothing",   test_nof04_online_supersedes_unsent },
    { "NOF-05", "online with no offline: not_notified",     test_nof05_online_without_offline },
    { "NOF-06", "second outage within 6 h: cooldown",       test_nof06_offline_cooldown },
};

int main(void)
{
    return RUN_TESTS(tests);
}
