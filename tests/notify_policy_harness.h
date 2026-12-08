#ifndef NOTIFY_POLICY_HARNESS_H
#define NOTIFY_POLICY_HARNESS_H

/* Shared setup for the notification policy tests
 * (tests/notify/test_notify_*.c).
 *
 * The policy (src/notify/notify_policy.c) is pure logic: alerts, waterings
 * and clock ticks go in, decisions (SEND / SUPPRESS / CANCEL) come out
 * through one callback. A test declares a gt_notify_policy and a
 * decision_recorder, calls policy_start, feeds events built with
 * make_alert / make_watered, then checks what the recorder caught.
 *
 * Times: POLICY_T0_US is a UTC midnight (day 20000, 2024-10-04), used as
 * record time. Unless a test is about staleness, the wall clock passed in
 * is the record time itself (the alert is fresh). The monotonic clock
 * starts at POLICY_MONO0_US.
 *
 * The recorder answers every CANCEL with cancel_result (0 = the problem
 * text was already sent, the usual case; 1 = it was still in the outbox
 * and has been dropped). Header-only (static inline). */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "analysis.h"
#include "check.h"
#include "ipc.h"
#include "notify_msg.h"
#include "notify_policy.h"
#include "watering_detect.h"

#define POLICY_T0_US     (20000ull * 86400ull * 1000000ull)
#define POLICY_MONO0_US  1000000000ull                  /* 1000 s after boot */
#define POLICY_MIN_US    (60ull * 1000000u)
#define POLICY_HOUR_US   (3600ull * 1000000u)
#define POLICY_MAX       32

/* Every decision the policy made, in order, plus counts. */
typedef struct {
    gt_notify_decision decisions[POLICY_MAX];
    size_t             total;
    int                overflowed;
    uint32_t           sends;
    uint32_t           suppresses;
    uint32_t           cancels;
    int                cancel_result;   /* what to answer a CANCEL with */
} decision_recorder;

/* The gt_notify_fn callback: keep a copy, answer CANCEL with cancel_result. */
static inline int record_decision(void *ctx, const gt_notify_decision *decision)
{
    decision_recorder *rec = ctx;
    if (rec->total < POLICY_MAX) {
        rec->decisions[rec->total] = *decision;
    } else {
        rec->overflowed = 1;
    }
    rec->total++;
    if (decision->action == GT_NOTIFY_SEND) {
        rec->sends++;
    } else if (decision->action == GT_NOTIFY_SUPPRESS) {
        rec->suppresses++;
    } else {
        rec->cancels++;
        return rec->cancel_result;
    }
    return 0;
}

/* Empty the recorder and start the policy with the defaults (analysis
 * defaults: dry 400, wet 1200, 48 h, 6000 lux-hours), silence timed from
 * POLICY_MONO0_US. Returns gt_notify_policy_init's status. */
static inline gt_status policy_start(gt_notify_policy *policy, decision_recorder *rec)
{
    memset(rec, 0, sizeof *rec);
    gt_notify_cfg cfg;
    gt_notify_cfg_default(&cfg, NULL);
    return gt_notify_policy_init(policy, &cfg, record_decision, rec, POLICY_MONO0_US);
}

/* An engine alert of `kind` from `sensor_id` at record time timestamp_us. */
static inline gt_alert make_alert(gt_alert_kind kind, uint8_t sensor_id, uint64_t timestamp_us,
                                  uint32_t value)
{
    return (gt_alert){ .kind = kind, .sensor_id = sensor_id, .timestamp_us = timestamp_us,
                       .value = value };
}

/* Pass a fresh alert in: the wall clock equals its record time. */
static inline void policy_alert(gt_notify_policy *policy, gt_alert alert)
{
    gt_notify_policy_alert(policy, &alert, alert.timestamp_us, 0);
}

/* A watering that started at start_us, from before_raw to after_raw. */
static inline gt_watered_event make_watered(uint64_t start_us, uint32_t before_raw,
                                            uint32_t after_raw)
{
    return (gt_watered_event){ .start_us = start_us, .confirmed_us = start_us + 3u * POLICY_MIN_US,
                               .before_raw = before_raw, .after_raw = after_raw,
                               .threshold_raw = before_raw + 240u };
}

/* Pass a fresh watering in (wall clock = its confirmation time). */
static inline void policy_watered(gt_notify_policy *policy, gt_watered_event event)
{
    gt_notify_policy_watered(policy, &event, event.confirmed_us, 0);
}

/* Records arrived up to log time log_us, and the policy ticks right after:
 * the wall clock is log_us, the monotonic clock POLICY_MONO0_US + (log_us -
 * POLICY_T0_US), so both move together as they do on a live Pi. */
static inline void policy_advance(gt_notify_policy *policy, uint64_t log_us)
{
    uint64_t mono_us = POLICY_MONO0_US + (log_us - POLICY_T0_US);
    gt_notify_policy_records(policy, log_us, mono_us);
    gt_notify_policy_tick(policy, log_us, mono_us);
}

/* The nth (0 = first) decision with `action` and message `kind`, or NULL. */
static inline const gt_notify_decision *find_decision(const decision_recorder *rec,
                                                      gt_notify_action action,
                                                      gt_notify_kind kind, unsigned nth)
{
    size_t kept = rec->total < POLICY_MAX ? rec->total : POLICY_MAX;
    /* Invariant: `nth` more matches are still to be skipped past decision_index. */
    for (size_t decision_index = 0; decision_index < kept; decision_index++) {
        const gt_notify_decision *decision = &rec->decisions[decision_index];
        if (decision->action == action && decision->msg.kind == kind) {
            if (nth == 0) {
                return decision;
            }
            nth--;
        }
    }
    return NULL;
}

/* How many decisions have `action` and message `kind`. */
static inline unsigned count_decisions(const decision_recorder *rec, gt_notify_action action,
                                       gt_notify_kind kind)
{
    unsigned count = 0;
    /* Invariant: count matches among the decisions before nth. */
    while (find_decision(rec, action, kind, count) != NULL) {
        count++;
    }
    return count;
}

/* The reason of the last decision made (NONE if there is none). */
static inline gt_notify_reason last_reason(const decision_recorder *rec)
{
    if (rec->total == 0 || rec->total > POLICY_MAX) {
        return GT_NOTIFY_REASON_NONE;
    }
    return rec->decisions[rec->total - 1].reason;
}

#endif
