/* Unit tests for back-in-range texts in the notification policy
 * (src/notify/notify_policy.c), and folding them into a watering text.
 *
 * Purpose: "soil moisture returning to its recommended range" is texted,
 * but a watering that ends a dry spell should give one text, not two
 * ("watering detected" and "back in range" a minute apart: with the
 * default settings the dry alert clears one reading before the watering is
 * confirmed). The rules (notify_policy.h): soil_dry_cleared asks to CANCEL
 * the dry text, then is held for 10 min of log time; a watering in that
 * window is sent with back_in_range = 1 and the clear is SUPPRESS folded;
 * a clear within 10 min after a texted watering is SUPPRESS folded; a dry
 * text still unsent makes the clear SUPPRESS superseded; soil_dry again
 * while a clear is held drops the clear and the first dry text stands;
 * soil_overwatered_cleared is sent at once. NRC-08 runs the real engine
 * and watering detector into the policy. Run under make test / asan /
 * memcheck. Implements NRC-01 through NRC-08. */
#include <stdint.h>

#include "analysis.h"
#include "check.h"
#include "log_record.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_policy.h"
#include "notify_policy_harness.h"

#define T0_US   POLICY_T0_US
#define HOUR_US POLICY_HOUR_US
#define MIN_US  POLICY_MIN_US
#define FOLD_US GT_NOTIFY_FOLD_WINDOW_US

/* Text a dry spell starting at T0 + 1 h. */
static void start_dry(gt_notify_policy *policy)
{
    policy_alert(policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, T0_US + HOUR_US, 380u));
}

/* ---- NRC-01: a clear is held 10 min, then texted ----
 * Dry texted; cleared at T0 + 2 h (raw 650): CANCEL dry (answered 0:
 * sent), nothing sent yet. Log time 1 us short of 10 min later: still
 * nothing. At 10 min: SEND soil_dry_cleared with raw 650. */
static void test_nrc01_clear_held_then_sent(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    start_dry(&policy);

    uint64_t clear_us = T0_US + 2u * HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL, clear_us, 650u));
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_CANCEL, GT_NOTIFY_SOIL_DRY), 1u);
    policy_advance(&policy, clear_us + FOLD_US - 1u);
    CHECK_EQ(rec.sends, 1u);

    policy_advance(&policy, clear_us + FOLD_US);
    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND,
                                                   GT_NOTIFY_SOIL_DRY_CLEARED, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.value, 650u);
        CHECK_EQ(sent->msg.event_us, clear_us);
    }
    CHECK_EQ(policy.dry_clear_held, 0);
}

/* ---- NRC-02: the held clear folds into the watering that follows ----
 * Dry texted; cleared at T0 + 2 h (held); a watering confirmed a minute
 * later: SEND watered with back_in_range = 1 and the clear SUPPRESS
 * folded. 20 min later still no separate clear text: 2 texts in all. */
static void test_nrc02_clear_folds_into_watering(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    start_dry(&policy);

    uint64_t clear_us = T0_US + 2u * HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL, clear_us, 650u));
    policy_watered(&policy, make_watered(clear_us - 2u * MIN_US, 380u, 900u));

    const gt_notify_decision *watered = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_WATERED, 0);
    CHECK(watered != NULL);
    if (watered != NULL) {
        CHECK_EQ(watered->msg.back_in_range, 1);
    }
    const gt_notify_decision *folded = find_decision(&rec, GT_NOTIFY_SUPPRESS,
                                                     GT_NOTIFY_SOIL_DRY_CLEARED, 0);
    CHECK(folded != NULL);
    if (folded != NULL) {
        CHECK_EQ(folded->reason, GT_NOTIFY_REASON_FOLDED);
    }
    policy_advance(&policy, clear_us + 20u * MIN_US);

    CHECK_EQ(rec.sends, 2u);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_DRY_CLEARED), 0u);
}

/* ---- NRC-03: a clear just after a texted watering is folded ----
 * Dry texted; a watering starting T0 + 2 h is texted (back_in_range 0:
 * nothing had cleared yet); the clear 5 min after the watering started:
 * SUPPRESS folded, and nothing more is sent. */
static void test_nrc03_clear_after_watering_folded(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    start_dry(&policy);

    uint64_t watered_us = T0_US + 2u * HOUR_US;
    policy_watered(&policy, make_watered(watered_us, 380u, 900u));
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL,
                                     watered_us + 5u * MIN_US, 650u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_FOLDED);
    policy_advance(&policy, watered_us + HOUR_US);

    CHECK_EQ(rec.sends, 2u);
    CHECK_EQ(policy.dry.notified, 0);
}

/* ---- NRC-04: too wet cleared is texted at once ---- */
static void test_nrc04_wet_clear_immediate(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_alert(&policy, make_alert(GT_ALERT_OVERWATERED, GT_SENSOR_SOIL, T0_US + 50u * HOUR_US,
                                     1300u));
    policy_alert(&policy, make_alert(GT_ALERT_OVERWATERED_CLEARED, GT_SENSOR_SOIL,
                                     T0_US + 51u * HOUR_US, 1100u));

    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND,
                                                   GT_NOTIFY_SOIL_WET_CLEARED, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.value, 1100u);
    }
}

/* ---- NRC-05: a clear before the dry text was sent: nothing at all ----
 * The dry text is still in the outbox (CANCEL answered 1): the clear is
 * SUPPRESS superseded, and no clear is texted later. */
static void test_nrc05_clear_supersedes_unsent_dry(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    start_dry(&policy);

    rec.cancel_result = 1;
    uint64_t clear_us = T0_US + HOUR_US + 5u * MIN_US;
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL, clear_us, 650u));
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_SUPERSEDED);
    policy_advance(&policy, clear_us + HOUR_US);

    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_DRY_CLEARED), 0u);
    CHECK_EQ(policy.dry_clear_held, 0);
}

/* ---- NRC-06: dry again while a clear is held ----
 * Dry texted; cleared at T0 + 2 h (held); dry again 3 min later (the
 * reading dipped back): the held clear is SUPPRESS superseded and the new
 * dry is a duplicate of the first text, which stands. 20 min on: no clear
 * texted. A real clear later is held and texted as usual. */
static void test_nrc06_dry_again_drops_held_clear(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    start_dry(&policy);

    uint64_t clear_us = T0_US + 2u * HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL, clear_us, 650u));
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY, GT_SENSOR_SOIL, clear_us + 3u * MIN_US,
                                     390u));
    const gt_notify_decision *dropped = find_decision(&rec, GT_NOTIFY_SUPPRESS,
                                                      GT_NOTIFY_SOIL_DRY_CLEARED, 0);
    CHECK(dropped != NULL);
    if (dropped != NULL) {
        CHECK_EQ(dropped->reason, GT_NOTIFY_REASON_SUPERSEDED);
    }
    CHECK_EQ(last_reason(&rec), GT_NOTIFY_REASON_DUPLICATE);
    CHECK_EQ(policy.dry.notified, 1);
    policy_advance(&policy, clear_us + 20u * MIN_US);
    CHECK_EQ(rec.sends, 1u);

    uint64_t real_clear_us = clear_us + HOUR_US;
    policy_alert(&policy, make_alert(GT_ALERT_SOIL_DRY_CLEARED, GT_SENSOR_SOIL, real_clear_us,
                                     700u));
    policy_advance(&policy, real_clear_us + FOLD_US);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_DRY_CLEARED), 1u);
}

/* ---- NRC-07: a watering with no dry spell: plain watering text ---- */
static void test_nrc07_watering_without_dry(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);

    policy_watered(&policy, make_watered(T0_US + HOUR_US, 700u, 1000u));

    const gt_notify_decision *sent = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_WATERED, 0);
    CHECK(sent != NULL);
    if (sent != NULL) {
        CHECK_EQ(sent->msg.back_in_range, 0);
    }
    CHECK_EQ(rec.total, 1u);
}

/* The real engine and detector feeding the policy, as plant_notify will:
 * each alert and watering goes straight on, with the wall clock at the
 * record time (fresh). */
typedef struct {
    gt_notify_policy    *policy;
    gt_analysis          analysis;
    gt_watering_detector watering;
} live_chain;

static void chain_alert(void *alert_ctx, const gt_alert *alert)
{
    live_chain *chain = alert_ctx;
    gt_notify_policy_alert(chain->policy, alert, alert->timestamp_us, 0);
}

static void chain_watered(void *ctx, const gt_watered_event *event)
{
    live_chain *chain = ctx;
    gt_notify_policy_watered(chain->policy, event, event->confirmed_us, 0);
}

/* ---- NRC-08: real engine + detector: watering dry soil gives 2 texts ----
 * Default thresholds (dry below 400, clear above 440 for 3 readings;
 * watering 240 above the baseline, confirmed by 3 more readings). 10
 * soil readings of 380, then 10 of 900, a minute apart: the engine raises
 * soil_dry, then soil_dry_cleared on the 3rd 900; the detector confirms
 * the watering on the 4th. Texts: dry, then watering with back_in_range
 * (the clear folded in). Nothing else is sent. */
static void test_nrc08_real_chain_two_texts(void)
{
    gt_notify_policy policy;
    decision_recorder rec;
    CHECK_EQ(policy_start(&policy, &rec), GT_OK);
    static live_chain chain;   /* static: keeps the two engines off the stack */
    chain.policy = &policy;
    gt_analysis_cfg analysis_cfg;
    gt_analysis_cfg_default(&analysis_cfg);
    CHECK_EQ(gt_analysis_init(&chain.analysis, &analysis_cfg, chain_alert, &chain), GT_OK);
    gt_watering_cfg watering_cfg;
    gt_watering_cfg_default(&watering_cfg, analysis_cfg.soil_dry_raw, analysis_cfg.soil_wet_raw);
    CHECK_EQ(gt_watering_init(&chain.watering, &watering_cfg, chain_watered, &chain), GT_OK);

    uint64_t reading_us = T0_US;
    /* Invariant: reading_index soil readings went to both; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < 20u; reading_index++) {
        gt_record record = { .type = GT_REC_DATA, .sensor_id = GT_SENSOR_SOIL,
                             .timestamp_us = reading_us,
                             .value = reading_index < 10u ? 380u : 900u };
        gt_analysis_feed(&chain.analysis, &record);
        gt_watering_feed(&chain.watering, &record);
        reading_us += GT_ANALYSIS_SOIL_PERIOD_US;
    }
    policy_advance(&policy, reading_us);

    CHECK_EQ(rec.sends, 2u);
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SEND, GT_NOTIFY_SOIL_DRY), 1u);
    const gt_notify_decision *watered = find_decision(&rec, GT_NOTIFY_SEND, GT_NOTIFY_WATERED, 0);
    CHECK(watered != NULL);
    if (watered != NULL) {
        CHECK_EQ(watered->msg.back_in_range, 1);
        CHECK_EQ(watered->msg.value2, 380u);
        CHECK_EQ(watered->msg.value, 900u);
    }
    CHECK_EQ(count_decisions(&rec, GT_NOTIFY_SUPPRESS, GT_NOTIFY_SOIL_DRY_CLEARED), 1u);
}

static const test_case_t tests[] = {
    { "NRC-01", "clear held 10 min, then texted",           test_nrc01_clear_held_then_sent },
    { "NRC-02", "held clear folds into the watering",       test_nrc02_clear_folds_into_watering },
    { "NRC-03", "clear just after a texted watering folded", test_nrc03_clear_after_watering_folded },
    { "NRC-04", "too wet cleared is texted at once",        test_nrc04_wet_clear_immediate },
    { "NRC-05", "clear before dry text sent: nothing",      test_nrc05_clear_supersedes_unsent_dry },
    { "NRC-06", "dry again while a clear is held",          test_nrc06_dry_again_drops_held_clear },
    { "NRC-07", "watering with no dry spell: plain text",   test_nrc07_watering_without_dry },
    { "NRC-08", "real engine+detector: dry, watered: 2 texts", test_nrc08_real_chain_two_texts },
};

int main(void)
{
    return RUN_TESTS(tests);
}
