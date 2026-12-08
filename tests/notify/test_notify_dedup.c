/* Unit tests for "one text per problem" in the notification policy
 * (src/notify/notify_policy.c), plus its setup.
 *
 * Purpose: the "persistent conditions do not repeatedly send identical
 * notifications" and "restarting does not resend" acceptance criteria. The
 * rules (notify_policy.h): a problem is texted once and the same alert
 * again is SUPPRESS duplicate; low_light at most once per UTC day; a
 * watering once per start time; anything marked replay is SUPPRESS replay
 * and changes nothing; analysis_insufficient_data is SUPPRESS not_texted.
 * NDD-06 drives the real analysis engine into the policy, end to end. Run
 * under make test / asan / memcheck. Implements NDD-01 through NDD-07. */
#include <stdint.h>
#include <string.h>

#include "analysis.h"
#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"

#define T0_US   POLICY_T0_US
#define HOUR_US POLICY_HOUR_US
#define DAY_US  (24u * POLICY_HOUR_US)

/* ---- NDD-01: soil_dry is texted once ----
 * soil_dry at T0 + 1 h (raw 380): SEND with the raw count and the dry
 * threshold. The same alert again an hour later: SUPPRESS duplicate. */
static void test_ndd01_dry_texted_once(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + HOUR_US, 380u));
    CHECK_EQ(rec.sends, 1u);
    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_DRY, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.value, 380u);
        CHECK_EQ(sent->msg.value2, GT_ANALYSIS_SOIL_DRY_RAW);
        CHECK_EQ(sent->msg.event_us, T0_US + HOUR_US);
        CHECK_EQ(sent->reason, GT_NOTIFY_REASON_NONE);
    }

    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + 2u * HOUR_US,
                                     370u));
    CHECK_EQ(rec.sends, 1u);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_DUPLICATE);
    CHECK_EQ(policy.dry.notified, 1);
}

/* ---- NDD-02: a replayed alert is suppressed and changes nothing ----
 * soil_dry marked replay: SUPPRESS replay and dry stays un-texted, so the
 * same condition found live afterwards is still texted. */
static void test_ndd02_replay_changes_nothing(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    gt_alert dry = make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + HOUR_US, 380u);
    gt_notify_policy_alert(&policy, &dry, dry.timestamp_us, 1);
    CHECK_EQ(rec.sends, 0u);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_REPLAY);
    CHECK_EQ(policy.dry.notified, 0);

    gt_watered_event watered = make_watered(T0_US + HOUR_US, 450u, 950u);
    gt_notify_policy_watered(&policy, &watered, watered.confirmed_us, 1);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_REPLAY);
    CHECK_EQ(policy.last_watered_us, 0u);

    policy_alert(&policy, dry);
    CHECK_EQ(rec.sends, 1u);
}

/* ---- NDD-03: low light at most once per UTC day ----
 * low_light for the day ending T0 + 1 day: SEND (lux-hours and threshold).
 * The same day again: duplicate. The next day's: SEND. */
static void test_ndd03_low_light_once_per_day(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    gt_alert first_day = make_alert(GT_ALERT_LOW_LIGHT, GT_SENSOR_LIGHT, T0_US + DAY_US, 2500u);
    policy_alert(&policy, first_day);
    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_LOW_LIGHT, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.value, 2500u);
        CHECK_EQ(sent->msg.value2, (uint32_t)GT_ANALYSIS_LOW_LIGHT_LUX_HOURS);
    }
    policy_alert(&policy, first_day);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_DUPLICATE);

    policy_alert(&policy, make_alert(GT_ALERT_LOW_LIGHT, GT_SENSOR_LIGHT, T0_US + 2u * DAY_US,
                                     3000u));
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_LOW_LIGHT), 2u);
}

/* ---- NDD-04: a watering is texted once per start time ----
 * A watering starting at T0 + 1 h, 450 -> 950: SEND (after, before). The
 * same event again (e.g. replayed after a restart that lost the replay
 * flag): duplicate. A watering 3 h later: SEND. */
static void test_ndd04_watering_once(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    gt_watered_event first = make_watered(T0_US + HOUR_US, 450u, 950u);
    policy_watered(&policy, first);
    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_WATERED, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.value, 950u);
        CHECK_EQ(sent->msg.value2, 450u);
        CHECK_EQ(sent->msg.back_in_range, 0);
    }
    policy_watered(&policy, first);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_DUPLICATE);

    policy_watered(&policy, make_watered(T0_US + 4u * HOUR_US, 500u, 990u));
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_WATERED), 2u);
}

/* ---- NDD-05: insufficient data is logged, never texted ---- */
static void test_ndd05_insufficient_not_texted(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_alert(&policy, make_alert(GT_ALERT_INSUFFICIENT_DATA, GT_SENSOR_LIGHT,
                                     T0_US + DAY_US, 40u));

    CHECK_EQ(rec.sends, 0u);
    CHECK_EQ(rec.suppresses, 1u);
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_NOT_TEXTED);
}

/* The real engine feeding the policy: its alert callback passes each alert
 * straight on, as plant_notify will. */
static void bridge_alert(void *alert_ctx, const gt_alert *alert)
{
    gt_notify_policy_alert(alert_ctx, alert, alert->timestamp_us, 0);
}

/* ---- NDD-06: end to end with the real engine: dry soil, one text ----
 * The engine (default thresholds, dry below 400, 3 readings to confirm)
 * gets 5 soil readings of 450, then 30 of 380 a minute apart. It raises
 * soil_dry once; the policy texts it once, and nothing else. */
static void test_ndd06_engine_to_policy(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    gt_analysis_cfg analysis_cfg;
    gt_analysis_cfg_default(&analysis_cfg);
    gt_analysis analysis;
    CHECK_EQ(gt_analysis_init(&analysis, &analysis_cfg, bridge_alert, &policy), GT_OK);

    uint64_t reading_us = T0_US;
    /* Invariant: reading_index soil readings have been fed; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < 35u; reading_index++) {
        gt_record record = { .type = GT_REC_DATA, .sensor_id = GT_SENSOR_SOIL,
                             .timestamp_us = reading_us,
                             .value = reading_index < 5u ? 450u : 380u };
        gt_analysis_feed(&analysis, &record);
        reading_us += GT_ANALYSIS_SOIL_PERIOD_US;
    }

    CHECK_EQ(analysis.alert_counts[GT_ALERT_SOIL_DRY], 1u);
    CHECK_EQ(rec.total, 1u);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_DRY), 1u);
}

/* ---- NDD-07: setup: defaults, bad arguments, reason names ----
 * cfg_default takes the header's times and the analysis thresholds. Init
 * refuses NULL policy, cfg or fn and a 0 time, leaving the policy as it
 * was (pre-filled with 0xAB). */
static void test_ndd07_setup(void)
{
    gt_notify_cfg cfg;
    gt_notify_cfg_default(&cfg, NULL);
    CHECK_EQ(cfg.cooldown_us, GT_NOTIFY_COOLDOWN_US);
    CHECK_EQ(cfg.stale_us, GT_NOTIFY_STALE_US);
    CHECK_EQ(cfg.offline_hold_us, GT_NOTIFY_OFFLINE_HOLD_US);
    CHECK_EQ(cfg.silent_us, GT_NOTIFY_SILENT_US);
    CHECK_EQ(cfg.fold_window_us, GT_NOTIFY_FOLD_WINDOW_US);
    CHECK_EQ(cfg.soil_dry_raw, GT_ANALYSIS_SOIL_DRY_RAW);
    CHECK_EQ(cfg.soil_wet_raw, GT_ANALYSIS_SOIL_WET_RAW);
    CHECK_EQ(cfg.overwatered_hours, 48u);
    CHECK_EQ(cfg.low_light_lux_hours, 6000u);
    gt_notify_cfg_default(NULL, NULL);

    gt_analysis_cfg analysis_cfg;
    gt_analysis_cfg_default(&analysis_cfg);
    analysis_cfg.soil_dry_raw = 560u;
    gt_notify_cfg_default(&cfg, &analysis_cfg);
    CHECK_EQ(cfg.soil_dry_raw, 560u);

    gt_notify_policy policy;
    decision_recorder rec;
    memset(&policy, 0xAB, sizeof policy);
    memset(&rec, 0, sizeof rec);
    CHECK_EQ(gt_notify_policy_init(NULL, &cfg, record_decision, &rec, 0), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_policy_init(&policy, NULL, record_decision, &rec, 0), GT_ERR_INVAL);
    CHECK_EQ(gt_notify_policy_init(&policy, &cfg, NULL, &rec, 0), GT_ERR_INVAL);
    gt_notify_cfg zero_time = cfg;
    zero_time.cooldown_us = 0;
    CHECK_EQ(gt_notify_policy_init(&policy, &zero_time, record_decision, &rec, 0), GT_ERR_INVAL);
    zero_time = cfg;
    zero_time.silent_us = 0;
    CHECK_EQ(gt_notify_policy_init(&policy, &zero_time, record_decision, &rec, 0), GT_ERR_INVAL);
    CHECK_EQ(policy.sent, 0xABABABABu);

    CHECK(strcmp(gt_notify_reason_name(GT_NOTIFY_REASON_COOLDOWN), "cooldown") == 0);
    CHECK(strcmp(gt_notify_reason_name(GT_NOTIFY_REASON_NOT_NOTIFIED), "not_notified") == 0);
    CHECK(gt_notify_reason_name(GT_NOTIFY_REASON_COUNT) == NULL);
}

static const test_case_t tests[] = {
    { "NDD-01", "soil_dry is texted once",                  test_ndd01_dry_texted_once },
    { "NDD-02", "replayed alert suppressed, changes nothing", test_ndd02_replay_changes_nothing },
    { "NDD-03", "low light at most once per UTC day",       test_ndd03_low_light_once_per_day },
    { "NDD-04", "watering texted once per start time",      test_ndd04_watering_once },
    { "NDD-05", "insufficient data logged, never texted",   test_ndd05_insufficient_not_texted },
    { "NDD-06", "real engine to policy: dry soil, one text", test_ndd06_engine_to_policy },
    { "NDD-07", "setup: defaults, bad args, reason names",  test_ndd07_setup },
};

int main(void)
{
    return RUN_TESTS(tests);
}
