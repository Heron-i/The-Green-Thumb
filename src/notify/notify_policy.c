/* Which events become a text message (see notify_policy.h).
 *
 * Purpose: turn what the analysis engine and the watering detector find
 * into the few texts the user should get: one per problem, one when it is
 * over, nothing repeated, nothing about old news or a short blip. Pure
 * logic: every time comes in as an argument, every decision goes out
 * through the callback, so tests script any timeline. */
#include "notify_policy.h"

#include <stddef.h>
#include <string.h>

#define DAY_US  (86400ull * 1000000u)
#define HOUR_US (3600ull * 1000000u)
#define MIN_US  (60ull * 1000000u)

static const char *const reason_names[GT_NOTIFY_REASON_COUNT] = {
    "none", "replay", "duplicate", "cooldown", "stale", "superseded", "debounce",
    "not_notified", "not_texted", "folded",
};

const char *gt_notify_reason_name(gt_notify_reason reason)
{
    if ((unsigned)reason >= GT_NOTIFY_REASON_COUNT) {
        return NULL;
    }
    return reason_names[reason];
}

void gt_notify_cfg_default(gt_notify_cfg *cfg, const gt_analysis_cfg *analysis_cfg)
{
    if (cfg == NULL) {
        return;
    }
    gt_analysis_cfg defaults;
    if (analysis_cfg == NULL) {
        gt_analysis_cfg_default(&defaults);
        analysis_cfg = &defaults;
    }
    cfg->cooldown_us = GT_NOTIFY_COOLDOWN_US;
    cfg->stale_us = GT_NOTIFY_STALE_US;
    cfg->offline_hold_us = GT_NOTIFY_OFFLINE_HOLD_US;
    cfg->silent_us = GT_NOTIFY_SILENT_US;
    cfg->fold_window_us = GT_NOTIFY_FOLD_WINDOW_US;
    cfg->soil_dry_raw = analysis_cfg->soil_dry_raw;
    cfg->soil_wet_raw = analysis_cfg->soil_wet_raw;
    cfg->overwatered_hours = (uint32_t)(analysis_cfg->overwatered_us / HOUR_US);
    cfg->low_light_lux_hours = (uint32_t)analysis_cfg->low_light_lux_hours;
}

gt_status gt_notify_policy_init(gt_notify_policy *policy, const gt_notify_cfg *cfg,
                                gt_notify_fn fn, void *ctx, uint64_t mono_now_us)
{
    if (policy == NULL || cfg == NULL || fn == NULL || cfg->cooldown_us == 0
        || cfg->stale_us == 0 || cfg->offline_hold_us == 0 || cfg->silent_us == 0
        || cfg->fold_window_us == 0) {
        return GT_ERR_INVAL;
    }
    memset(policy, 0, sizeof *policy);
    policy->cfg = *cfg;
    policy->fn = fn;
    policy->ctx = ctx;
    policy->last_records_mono_us = mono_now_us;
    return GT_OK;
}

/* ---- decisions out ---- */

static void send(gt_notify_policy *policy, const gt_notify_msg *msg)
{
    gt_notify_decision decision = { .action = GT_NOTIFY_SEND, .reason = GT_NOTIFY_REASON_NONE,
                                    .msg = *msg };
    policy->sent++;
    policy->fn(policy->ctx, &decision);
}

static void suppress(gt_notify_policy *policy, const gt_notify_msg *msg, gt_notify_reason reason)
{
    gt_notify_decision decision = { .action = GT_NOTIFY_SUPPRESS, .reason = reason,
                                    .msg = *msg };
    policy->suppressed[reason]++;
    policy->fn(policy->ctx, &decision);
}

/* Ask the outbox to drop an unsent problem text of `kind` (and sensor).
 * Returns 1 if it did: the user was never told of the problem. */
static int cancel(gt_notify_policy *policy, gt_notify_kind kind, uint8_t sensor_id)
{
    gt_notify_decision decision = { .action = GT_NOTIFY_CANCEL, .reason = GT_NOTIFY_REASON_NONE,
                                    .msg = { .kind = kind, .sensor_id = sensor_id } };
    return policy->fn(policy->ctx, &decision) == 1;
}

/* ---- the rules ---- */

/* 1 if an event stamped event_us is more than stale_us behind the wall
 * clock. A wall clock behind the event (unsynced) is never stale. */
static int is_stale(const gt_notify_policy *policy, uint64_t event_us, uint64_t wall_now_us)
{
    return wall_now_us > event_us && wall_now_us - event_us > policy->cfg.stale_us;
}

/* 1 if `cond` was texted less than cooldown_us ago. A wall clock that has
 * gone back past the last text counts as within the cooldown. */
static int in_cooldown(const gt_notify_policy *policy, const gt_notify_cond *cond,
                       uint64_t wall_now_us)
{
    if (cond->last_sent_us == 0) {
        return 0;
    }
    return wall_now_us < cond->last_sent_us
           || wall_now_us - cond->last_sent_us < policy->cfg.cooldown_us;
}

/* A problem that is fresh and not replayed: text it unless it is already
 * texted (duplicate) or in its cooldown. */
static void raise_problem(gt_notify_policy *policy, gt_notify_cond *cond, const gt_notify_msg *msg,
                          uint64_t wall_now_us)
{
    if (cond->notified) {
        suppress(policy, msg, GT_NOTIFY_REASON_DUPLICATE);
    } else if (in_cooldown(policy, cond, wall_now_us)) {
        suppress(policy, msg, GT_NOTIFY_REASON_COOLDOWN);
    } else {
        cond->notified = 1;
        cond->last_sent_us = wall_now_us;
        send(policy, msg);
    }
}

/* A problem is over. Returns 1 if the recovery should be texted: the
 * problem was texted, and the outbox hadn't still got it unsent. Otherwise
 * the recovery has been suppressed here. */
static int end_problem(gt_notify_policy *policy, gt_notify_cond *cond, gt_notify_kind problem_kind,
                       uint8_t sensor_id, const gt_notify_msg *recovery)
{
    if (!cond->notified) {
        suppress(policy, recovery, GT_NOTIFY_REASON_NOT_NOTIFIED);
        return 0;
    }
    cond->notified = 0;
    if (cancel(policy, problem_kind, sensor_id)) {
        suppress(policy, recovery, GT_NOTIFY_REASON_SUPERSEDED);
        return 0;
    }
    return 1;
}

static void dry_alert(gt_notify_policy *policy, const gt_notify_msg *msg, uint64_t wall_now_us)
{
    if (policy->dry_clear_held) {
        /* It dipped back before the clear went out: the first dry text
         * still stands, and the clear is moot. */
        policy->dry_clear_held = 0;
        policy->dry.notified = 1;
        suppress(policy, &policy->dry_clear_msg, GT_NOTIFY_REASON_SUPERSEDED);
    }
    if (is_stale(policy, msg->event_us, wall_now_us)) {
        suppress(policy, msg, GT_NOTIFY_REASON_STALE);
        return;
    }
    raise_problem(policy, &policy->dry, msg, wall_now_us);
}

static void dry_cleared(gt_notify_policy *policy, const gt_notify_msg *msg)
{
    if (!end_problem(policy, &policy->dry, GT_NOTIFY_SOIL_DRY, GT_SENSOR_SOIL, msg)) {
        return;
    }
    uint64_t watered_us = policy->last_watered_us;
    if (watered_us != 0 && msg->event_us >= watered_us
        && msg->event_us - watered_us <= policy->cfg.fold_window_us) {
        suppress(policy, msg, GT_NOTIFY_REASON_FOLDED);   /* the watering text covered it */
        return;
    }
    policy->dry_clear_held = 1;   /* a watering may still follow (fold) */
    policy->dry_clear_msg = *msg;
}

static void low_light(gt_notify_policy *policy, const gt_notify_msg *msg, uint64_t wall_now_us)
{
    uint64_t day = msg->event_us == 0 ? 0 : (msg->event_us - 1u) / DAY_US;
    if (policy->has_low_light_day && day <= policy->low_light_day) {
        suppress(policy, msg, GT_NOTIFY_REASON_DUPLICATE);
    } else if (is_stale(policy, msg->event_us, wall_now_us)) {
        suppress(policy, msg, GT_NOTIFY_REASON_STALE);
    } else {
        policy->has_low_light_day = 1;
        policy->low_light_day = day;
        send(policy, msg);
    }
}

static void sensor_offline(gt_notify_policy *policy, const gt_notify_msg *msg)
{
    uint8_t sensor_id = msg->sensor_id;
    if (policy->offline[sensor_id].notified) {
        suppress(policy, msg, GT_NOTIFY_REASON_DUPLICATE);
        return;
    }
    if (!policy->offline_held[sensor_id]) {
        policy->offline_held[sensor_id] = 1;   /* texted by a tick if it lasts */
        policy->offline_since_us[sensor_id] = msg->event_us;
    }
}

static void sensor_online(gt_notify_policy *policy, const gt_notify_msg *msg)
{
    uint8_t sensor_id = msg->sensor_id;
    if (policy->offline_held[sensor_id]) {
        policy->offline_held[sensor_id] = 0;
        suppress(policy, msg, GT_NOTIFY_REASON_DEBOUNCE);
        return;
    }
    if (end_problem(policy, &policy->offline[sensor_id], GT_NOTIFY_SENSOR_OFFLINE, sensor_id,
                    msg)) {
        send(policy, msg);
    }
}

void gt_notify_policy_alert(gt_notify_policy *policy, const gt_alert *alert,
                            uint64_t wall_now_us, int replay)
{
    if (policy == NULL || alert == NULL) {
        return;
    }
    const gt_notify_cfg *cfg = &policy->cfg;
    gt_notify_msg msg = { .sensor_id = alert->sensor_id, .event_us = alert->timestamp_us,
                          .value = alert->value };
    int sensor_ok = alert->sensor_id == GT_SENSOR_LIGHT || alert->sensor_id == GT_SENSOR_SOIL;
    switch (alert->kind) {
    case GT_ALERT_SOIL_DRY:            msg.kind = GT_NOTIFY_SOIL_DRY;
                                       msg.value2 = cfg->soil_dry_raw; break;
    case GT_ALERT_SOIL_DRY_CLEARED:    msg.kind = GT_NOTIFY_SOIL_DRY_CLEARED; break;
    case GT_ALERT_OVERWATERED:         msg.kind = GT_NOTIFY_SOIL_WET;
                                       msg.value2 = cfg->soil_wet_raw;
                                       msg.value3 = cfg->overwatered_hours; break;
    case GT_ALERT_OVERWATERED_CLEARED: msg.kind = GT_NOTIFY_SOIL_WET_CLEARED; break;
    /* Insufficient data is about light; it is logged under low_light. */
    case GT_ALERT_LOW_LIGHT:
    case GT_ALERT_INSUFFICIENT_DATA:   msg.kind = GT_NOTIFY_LOW_LIGHT;
                                       msg.value2 = cfg->low_light_lux_hours; break;
    case GT_ALERT_SENSOR_OFFLINE:      msg.kind = GT_NOTIFY_SENSOR_OFFLINE;
                                       msg.value = (uint32_t)(cfg->offline_hold_us / MIN_US); break;
    case GT_ALERT_SENSOR_ONLINE:       msg.kind = GT_NOTIFY_SENSOR_ONLINE; break;
    default:                           return;   /* not an alert kind */
    }
    if ((msg.kind == GT_NOTIFY_SENSOR_OFFLINE || msg.kind == GT_NOTIFY_SENSOR_ONLINE) && !sensor_ok) {
        return;
    }
    if (replay) {
        suppress(policy, &msg, GT_NOTIFY_REASON_REPLAY);
        return;
    }
    switch (alert->kind) {
    case GT_ALERT_SOIL_DRY:
        dry_alert(policy, &msg, wall_now_us);
        break;
    case GT_ALERT_SOIL_DRY_CLEARED:
        dry_cleared(policy, &msg);
        break;
    case GT_ALERT_OVERWATERED:
        if (is_stale(policy, msg.event_us, wall_now_us)) {
            suppress(policy, &msg, GT_NOTIFY_REASON_STALE);
        } else {
            raise_problem(policy, &policy->wet, &msg, wall_now_us);
        }
        break;
    case GT_ALERT_OVERWATERED_CLEARED:
        if (end_problem(policy, &policy->wet, GT_NOTIFY_SOIL_WET, GT_SENSOR_SOIL, &msg)) {
            send(policy, &msg);
        }
        break;
    case GT_ALERT_LOW_LIGHT:
        low_light(policy, &msg, wall_now_us);
        break;
    case GT_ALERT_INSUFFICIENT_DATA:
        suppress(policy, &msg, GT_NOTIFY_REASON_NOT_TEXTED);
        break;
    case GT_ALERT_SENSOR_OFFLINE:
        sensor_offline(policy, &msg);
        break;
    default:   /* GT_ALERT_SENSOR_ONLINE: the first switch let nothing else through */
        sensor_online(policy, &msg);
        break;
    }
}

void gt_notify_policy_watered(gt_notify_policy *policy, const gt_watered_event *event,
                              uint64_t wall_now_us, int replay)
{
    if (policy == NULL || event == NULL) {
        return;
    }
    gt_notify_msg msg = { .kind = GT_NOTIFY_WATERED, .sensor_id = GT_SENSOR_SOIL,
                          .event_us = event->start_us, .value = event->after_raw,
                          .value2 = event->before_raw };
    if (replay) {
        suppress(policy, &msg, GT_NOTIFY_REASON_REPLAY);
    } else if (policy->last_watered_us != 0 && event->start_us <= policy->last_watered_us) {
        suppress(policy, &msg, GT_NOTIFY_REASON_DUPLICATE);
    } else if (is_stale(policy, event->start_us, wall_now_us)) {
        suppress(policy, &msg, GT_NOTIFY_REASON_STALE);
    } else {
        if (policy->dry_clear_held) {
            /* One text for both: the watering ended the dry spell. */
            policy->dry_clear_held = 0;
            msg.back_in_range = 1;
            suppress(policy, &policy->dry_clear_msg, GT_NOTIFY_REASON_FOLDED);
        }
        policy->last_watered_us = event->start_us;
        send(policy, &msg);
    }
}

void gt_notify_policy_records(gt_notify_policy *policy, uint64_t newest_record_us,
                              uint64_t mono_now_us)
{
    if (policy == NULL) {
        return;
    }
    if (newest_record_us > policy->log_now_us) {
        policy->log_now_us = newest_record_us;
    }
    policy->last_records_mono_us = mono_now_us;
    if (!policy->silent) {
        return;
    }
    policy->silent = 0;
    gt_notify_msg msg = { .kind = GT_NOTIFY_DATA_RESUMED, .event_us = newest_record_us };
    if (end_problem(policy, &policy->no_data, GT_NOTIFY_NO_DATA, GT_SENSOR_ALL, &msg)) {
        send(policy, &msg);
    }
}

void gt_notify_policy_tick(gt_notify_policy *policy, uint64_t wall_now_us, uint64_t mono_now_us)
{
    if (policy == NULL) {
        return;
    }
    const gt_notify_cfg *cfg = &policy->cfg;
    /* Invariant: sensors below sensor_id whose offline hold is over were handled. */
    for (uint8_t sensor_id = GT_SENSOR_LIGHT; sensor_id <= GT_SENSOR_SOIL; sensor_id++) {
        uint64_t since_us = policy->offline_since_us[sensor_id];
        if (policy->offline_held[sensor_id] && policy->log_now_us >= since_us
            && policy->log_now_us - since_us >= cfg->offline_hold_us) {
            policy->offline_held[sensor_id] = 0;
            gt_notify_msg msg = { .kind = GT_NOTIFY_SENSOR_OFFLINE, .sensor_id = sensor_id,
                                  .event_us = since_us,
                                  .value = (uint32_t)(cfg->offline_hold_us / MIN_US) };
            raise_problem(policy, &policy->offline[sensor_id], &msg, wall_now_us);
        }
    }
    if (policy->dry_clear_held && policy->log_now_us >= policy->dry_clear_msg.event_us
        && policy->log_now_us - policy->dry_clear_msg.event_us >= cfg->fold_window_us) {
        policy->dry_clear_held = 0;
        send(policy, &policy->dry_clear_msg);
    }
    if (!policy->silent && mono_now_us >= policy->last_records_mono_us
        && mono_now_us - policy->last_records_mono_us >= cfg->silent_us) {
        policy->silent = 1;
        gt_notify_msg msg = { .kind = GT_NOTIFY_NO_DATA, .event_us = wall_now_us,
                              .value = (uint32_t)(cfg->silent_us / MIN_US) };
        raise_problem(policy, &policy->no_data, &msg, wall_now_us);
    }
}
