/* plant_notify's work loop without its process (see notify_runner.h).
 *
 * Purpose: wire the tested pieces into one flow: the log tail feeds the
 * analysis engine and the watering detector; their findings go to the
 * notification policy; its decisions go to the outbox; the outbox's texts
 * go out through the transport one at a time; and the state file keeps
 * all of it across restarts. Every decision is made in those pieces; this
 * file only orders the calls, picks the clocks, saves, and writes the log
 * lines. */
#include "notify_runner.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "notify_msg.h"
#include "notify_state.h"
#include "storage.h"   /* gt_storage_list_segments */

#define FIELDS_MAX 256

/* ---- log lines ---- */

/* printf-style: build the fields, then hand the line to the log callback.
 * The attribute lets the compiler check the format against the arguments. */
__attribute__((format(printf, 4, 5)))
static void say(const gt_notify_runner *runner, gt_log_level level, const char *event,
                const char *format, ...)
{
    if (runner->args.log == NULL) {
        return;
    }
    char fields[FIELDS_MAX];
    va_list arguments;   /* va_list: the "..." arguments, read by vsnprintf */
    va_start(arguments, format);
    vsnprintf(fields, sizeof fields, format, arguments);
    va_end(arguments);
    runner->args.log(runner->args.log_ctx, level, event, fields);
}

static const char *sensor_name(uint8_t sensor_id)
{
    return sensor_id == GT_SENSOR_LIGHT ? "light" : sensor_id == GT_SENSOR_SOIL ? "soil" : "all";
}

static const char *kind_name(gt_notify_kind kind)
{
    const char *name = gt_notify_kind_name(kind);
    return name != NULL ? name : "unknown";
}

/* ---- saving ---- */

/* Write the state now (if this run keeps one). A failure is logged once
 * per spell; the first good save after one says so. */
static void save_now(gt_notify_runner *runner)
{
    runner->dirty = 0;
    runner->records_unsaved = 0;
    runner->last_save_mono_us = runner->mono_now_us;
    if (runner->args.state_ops == NULL || runner->args.from_start) {
        return;
    }
    gt_status status = gt_notify_state_write_ops(runner->args.state_ops, runner->args.state_dir,
                                                 &runner->tail.cursor, &runner->policy,
                                                 &runner->outbox);
    if (status == GT_OK && runner->save_failing) {
        runner->save_failing = 0;
        say(runner, GT_LOG_INFO, "notify_state_write_ok", "%s", "");
    } else if (status != GT_OK && !runner->save_failing) {
        runner->save_failing = 1;
        say(runner, GT_LOG_WARN, "notify_state_write_error", "status=%d", (int)status);
    }
}

/* ---- the policy's decisions ---- */

static int on_decision(void *ctx, const gt_notify_decision *decision)
{
    gt_notify_runner *runner = ctx;
    const gt_notify_msg *msg = &decision->msg;
    if (decision->action == GT_NOTIFY_SEND) {
        uint32_t id = 0;
        if (gt_outbox_add(&runner->outbox, msg, runner->wall_now_us, &id) == GT_OK) {
            say(runner, GT_LOG_INFO, "notify_queued", "id=%lu kind=%s sensor=%s",
                (unsigned long)id, kind_name(msg->kind), sensor_name(msg->sensor_id));
            runner->dirty = 1;
        } else {
            say(runner, GT_LOG_WARN, "notify_outbox_full", "kind=%s", kind_name(msg->kind));
        }
        return 0;
    }
    if (decision->action == GT_NOTIFY_CANCEL) {
        int dropped = gt_outbox_cancel(&runner->outbox, msg->kind, msg->sensor_id);
        if (dropped) {
            say(runner, GT_LOG_INFO, "notify_cancelled", "kind=%s sensor=%s",
                kind_name(msg->kind), sensor_name(msg->sensor_id));
            runner->dirty = 1;
        }
        return dropped;
    }
    if (decision->reason != GT_NOTIFY_REASON_REPLAY) {   /* replays are counted, not logged */
        const char *reason = gt_notify_reason_name(decision->reason);
        say(runner, GT_LOG_INFO, "notify_suppressed", "kind=%s sensor=%s reason=%s",
            kind_name(msg->kind), sensor_name(msg->sensor_id), reason != NULL ? reason : "?");
    }
    return 0;
}

/* ---- the engine's and the detector's findings ---- */

/* "Now" for a finding: its own record time under -r, else the wall clock. */
static uint64_t finding_now(const gt_notify_runner *runner, uint64_t record_us)
{
    return runner->args.from_start ? record_us : runner->wall_now_us;
}

static void on_alert(void *alert_ctx, const gt_alert *alert)
{
    gt_notify_runner *runner = alert_ctx;
    if (runner->record_is_replay) {
        runner->replayed_alerts++;
        gt_notify_policy_alert(&runner->policy, alert, runner->wall_now_us, 1);
        return;
    }
    runner->alerts++;
    say(runner, GT_LOG_INFO, "notify_alert", "event=%s sensor=%s value=%lu timestamp_us=%llu",
        gt_alert_name(alert->kind), sensor_name(alert->sensor_id), (unsigned long)alert->value,
        (unsigned long long)alert->timestamp_us);
    gt_notify_policy_alert(&runner->policy, alert, finding_now(runner, alert->timestamp_us), 0);
}

static void on_watered(void *ctx, const gt_watered_event *event)
{
    gt_notify_runner *runner = ctx;
    if (runner->record_is_replay) {
        gt_notify_policy_watered(&runner->policy, event, runner->wall_now_us, 1);
        return;
    }
    runner->waterings++;
    say(runner, GT_LOG_INFO, "watering_detected", "start_us=%llu before=%lu after=%lu",
        (unsigned long long)event->start_us, (unsigned long)event->before_raw,
        (unsigned long)event->after_raw);
    gt_notify_policy_watered(&runner->policy, event, finding_now(runner, event->confirmed_us), 0);
}

/* gt_log_record_fn: one record from the tail. Never asks to stop. */
static int on_record(void *fn_ctx, const gt_record *record)
{
    gt_notify_runner *runner = fn_ctx;
    runner->record_is_replay = runner->has_replay_until
                               && record->timestamp_us <= runner->replay_until_us;
    if (runner->args.from_start) {
        runner->wall_now_us = record->timestamp_us;
    }
    gt_analysis_feed(&runner->analysis, record);
    gt_watering_feed(&runner->watering, record);
    if (runner->record_is_replay) {
        runner->replayed_records++;
    } else {
        runner->records++;
        runner->records_unsaved = 1;
        uint64_t mono_us = runner->args.from_start ? record->timestamp_us : runner->mono_now_us;
        gt_notify_policy_records(&runner->policy, record->timestamp_us, mono_us);
        gt_notify_policy_tick(&runner->policy, runner->wall_now_us, mono_us);
    }
    runner->record_is_replay = 0;
    return 0;
}

/* ---- start ---- */

/* Load the saved state into the runner and log how it went. Returns 1 if
 * it loaded (*cursor_out holds the saved cursor). */
static int load_state(gt_notify_runner *runner, gt_log_cursor *cursor_out)
{
    int missing = 0;
    gt_status status = gt_notify_state_read_ops(runner->args.state_ops, runner->args.state_dir,
                                                cursor_out, &runner->policy, &runner->outbox,
                                                &missing);
    if (status == GT_OK) {
        say(runner, GT_LOG_INFO, "notify_state_loaded", "queued=%lu last_timestamp_us=%llu",
            (unsigned long)gt_outbox_count(&runner->outbox),
            (unsigned long long)cursor_out->last_timestamp_us);
        return 1;
    }
    if (status == GT_ERR_CORRUPT) {
        say(runner, GT_LOG_WARN, "notify_state_invalid", "file=%s", GT_NOTIFY_STATE_NAME);
    } else if (missing) {
        say(runner, GT_LOG_INFO, "notify_state_fresh", "file=%s", GT_NOTIFY_STATE_NAME);
    } else {
        say(runner, GT_LOG_WARN, "notify_state_read_error", "status=%d", (int)status);
    }
    return 0;
}

/* Place the tail GT_NOTIFY_REPLAY_SEGMENTS days back (or at the first
 * segment if there are no more than that, or they can't be listed). */
static void place_tail_for_replay(gt_notify_runner *runner)
{
    static char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];   /* static: 4 KiB */
    size_t count = 0;
    int marker = 0;
    gt_status status = gt_storage_list_segments(runner->args.log_ops, runner->args.log_dir,
                                                segments, &count, &marker);
    if (status != GT_OK || count <= GT_NOTIFY_REPLAY_SEGMENTS) {
        gt_log_tail_init(&runner->tail, NULL);
        return;
    }
    gt_log_cursor start;
    memset(&start, 0, sizeof start);
    memcpy(start.segment, segments[count - GT_NOTIFY_REPLAY_SEGMENTS], GT_FILE_NAME_MAX);
    gt_log_tail_init(&runner->tail, &start);
}

gt_status gt_notify_runner_start(gt_notify_runner *runner, const gt_notify_runner_args *args,
                                 uint64_t wall_now_us, uint64_t mono_now_us)
{
    if (runner == NULL || args == NULL || args->log_ops == NULL) {
        return GT_ERR_INVAL;
    }
    memset(runner, 0, sizeof *runner);
    runner->args = *args;
    if (runner->args.pass_records == 0) {
        runner->args.pass_records = GT_NOTIFY_PASS_RECORDS;
    }
    runner->wall_now_us = wall_now_us;
    runner->mono_now_us = mono_now_us;
    runner->last_save_mono_us = mono_now_us;

    const gt_analysis_cfg *analysis_cfg = &runner->args.analysis_cfg;
    gt_watering_cfg watering_cfg;
    gt_watering_cfg_default(&watering_cfg, analysis_cfg->soil_dry_raw, analysis_cfg->soil_wet_raw);
    gt_notify_cfg notify_cfg;
    gt_notify_cfg_default(&notify_cfg, analysis_cfg);
    if (gt_analysis_init(&runner->analysis, analysis_cfg, on_alert, runner) != GT_OK
        || gt_watering_init(&runner->watering, &watering_cfg, on_watered, runner) != GT_OK
        || gt_notify_policy_init(&runner->policy, &notify_cfg, on_decision, runner,
                                 mono_now_us) != GT_OK) {
        return GT_ERR_INVAL;
    }
    gt_outbox_init(&runner->outbox);

    if (runner->args.from_start) {
        gt_log_tail_init(&runner->tail, NULL);   /* everything, nothing replay */
        return GT_OK;
    }
    gt_log_cursor saved;
    memset(&saved, 0, sizeof saved);
    int loaded = runner->args.state_ops != NULL && load_state(runner, &saved);
    gt_outbox_entry uncertain;
    /* Invariant: every in-flight entry taken so far has been logged. */
    while (gt_outbox_take_uncertain(&runner->outbox, &uncertain)) {
        say(runner, GT_LOG_WARN, "sms_uncertain", "id=%lu kind=%s attempts=%lu",
            (unsigned long)uncertain.id, kind_name(uncertain.msg.kind),
            (unsigned long)uncertain.attempts);
        runner->dirty = 1;
    }
    runner->has_replay_until = 1;
    runner->replay_until_us = loaded && saved.has_seq ? saved.last_timestamp_us : wall_now_us;
    place_tail_for_replay(runner);
    return GT_OK;
}

/* ---- a pass ---- */

int gt_notify_runner_pass(gt_notify_runner *runner, uint64_t wall_now_us, uint64_t mono_now_us)
{
    if (runner == NULL) {
        return 0;
    }
    runner->wall_now_us = wall_now_us;
    runner->mono_now_us = mono_now_us;
    gt_log_tail_pass pass;
    memset(&pass, 0, sizeof pass);
    gt_status status = gt_log_tail_pass_ops(&runner->tail, runner->args.log_ops,
                                            runner->args.log_dir, runner->args.pass_records,
                                            on_record, runner, &pass);
    if (status != GT_OK) {
        if (!runner->read_failing) {
            runner->read_failing = 1;
            say(runner, GT_LOG_WARN, "notify_log_read_error", "status=%d", (int)status);
        }
        return 0;
    }
    if (runner->read_failing) {
        runner->read_failing = 0;
        say(runner, GT_LOG_INFO, "notify_log_read_ok", "%s", "");
    }
    if (pass.truncated) {
        say(runner, GT_LOG_WARN, "notify_log_truncated", "segment=%s", runner->tail.cursor.segment);
    }
    if (pass.segment_lost) {
        say(runner, GT_LOG_WARN, "notify_segment_lost", "segment=%s", runner->tail.cursor.segment);
    }
    if (pass.bad_records > 0 || pass.torn_tails > 0 || pass.bad_segments > 0) {
        say(runner, GT_LOG_WARN, "notify_bad_records", "bad_records=%lu torn_tails=%lu "
            "bad_segments=%lu", (unsigned long)pass.bad_records, (unsigned long)pass.torn_tails,
            (unsigned long)pass.bad_segments);
    }
    if (!pass.more && runner->has_replay_until && !runner->replay_reported) {
        runner->replay_reported = 1;
        say(runner, GT_LOG_INFO, "notify_replay_done", "records=%llu alerts=%llu",
            (unsigned long long)runner->replayed_records,
            (unsigned long long)runner->replayed_alerts);
    }
    return pass.more;
}

/* ---- sending ---- */

/* The send in flight ended with `outcome`: record it and log it. */
static void finish_send(gt_notify_runner *runner, const gt_sms_outcome *outcome,
                        uint64_t wall_us)
{
    const char *reason = NULL;
    gt_outbox_result result = gt_sms_classify(outcome, &reason);
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);
    gt_outbox_event event = gt_outbox_finish(&runner->outbox, runner->sending_id, result, wall_us,
                                             &entry);
    runner->sending = 0;
    runner->dirty = 1;
    const char *kind = kind_name(entry.msg.kind);
    if (event == GT_OUTBOX_SENT) {
        say(runner, GT_LOG_INFO, "sms_sent", "id=%lu kind=%s attempt=%lu http=%d",
            (unsigned long)entry.id, kind, (unsigned long)entry.attempts, outcome->http_code);
    } else if (event == GT_OUTBOX_RETRYING) {
        unsigned long retry_in_s = entry.next_attempt_us > wall_us
                                       ? (unsigned long)((entry.next_attempt_us - wall_us) / 1000000u)
                                       : 0ul;
        say(runner, GT_LOG_WARN, "sms_failed", "id=%lu kind=%s attempt=%lu reason=%s http=%d "
            "exit=%d retry_in_s=%lu", (unsigned long)entry.id, kind, (unsigned long)entry.attempts,
            reason, outcome->http_code, outcome->exit_code, retry_in_s);
    } else if (event == GT_OUTBOX_DROPPED) {
        say(runner, GT_LOG_ERROR, "sms_dropped", "id=%lu kind=%s reason=%s http=%d",
            (unsigned long)entry.id, kind, reason, outcome->http_code);
        if (outcome->http_code == 401) {
            say(runner, GT_LOG_ERROR, "notify_config_error", "http=401 hint=%s",
                "check_TWILIO_ACCOUNT_SID_and_TWILIO_AUTH_TOKEN");
        }
    }
}

/* A send couldn't even start: GT_ERR_INVAL means never (drop it), anything
 * else may work later (retry). */
static void start_failed(gt_notify_runner *runner, const gt_outbox_entry *started,
                         gt_status status, uint64_t wall_us, const char *why)
{
    gt_outbox_result result = status == GT_ERR_INVAL ? GT_OUTBOX_RESULT_PERMANENT
                                                     : GT_OUTBOX_RESULT_RETRY;
    gt_outbox_entry entry;
    memset(&entry, 0, sizeof entry);
    gt_outbox_event event = gt_outbox_finish(&runner->outbox, started->id, result, wall_us,
                                             &entry);
    runner->dirty = 1;
    if (event == GT_OUTBOX_RETRYING) {
        say(runner, GT_LOG_WARN, "sms_failed", "id=%lu kind=%s attempt=%lu reason=%s "
            "retry_in_s=%lu", (unsigned long)entry.id, kind_name(entry.msg.kind),
            (unsigned long)entry.attempts, why,
            (unsigned long)((entry.next_attempt_us - wall_us) / 1000000u));
    } else {
        say(runner, GT_LOG_ERROR, "sms_dropped", "id=%lu kind=%s reason=%s",
            (unsigned long)entry.id, kind_name(entry.msg.kind), why);
    }
}

/* Start the next due text, if any. Expired ones are given up on the way. */
static void start_next(gt_notify_runner *runner, uint64_t wall_us)
{
    gt_outbox_entry entry;
    /* Invariant: every entry begin gave back as EXPIRED has been logged; at
     * most GT_OUTBOX_MAX of them, then one more call to start or go idle. */
    for (uint32_t step = 0; step <= GT_OUTBOX_MAX; step++) {
        memset(&entry, 0, sizeof entry);
        gt_outbox_event event = gt_outbox_begin(&runner->outbox, wall_us, &entry);
        if (event == GT_OUTBOX_EXPIRED) {
            say(runner, GT_LOG_WARN, "sms_gave_up", "id=%lu kind=%s attempts=%lu",
                (unsigned long)entry.id, kind_name(entry.msg.kind), (unsigned long)entry.attempts);
            runner->dirty = 1;
            continue;
        }
        if (event != GT_OUTBOX_STARTED) {
            return;
        }
        save_now(runner);   /* in flight on disk before it can reach the phone */
        char body[GT_NOTIFY_SMS_MAX + 1u];
        if (gt_notify_msg_format(&entry.msg, body, sizeof body) != GT_OK) {
            start_failed(runner, &entry, GT_ERR_INVAL, wall_us, "format");
            return;
        }
        say(runner, GT_LOG_INFO, "sms_attempt", "id=%lu kind=%s attempt=%lu",
            (unsigned long)entry.id, kind_name(entry.msg.kind), (unsigned long)entry.attempts);
        if (runner->args.transport == NULL) {
            say(runner, GT_LOG_INFO, "sms_dry_run", "id=%lu text=\"%s\"",
                (unsigned long)entry.id, body);
            gt_outbox_finish(&runner->outbox, entry.id, GT_OUTBOX_RESULT_SENT, wall_us, NULL);
            say(runner, GT_LOG_INFO, "sms_sent", "id=%lu kind=%s attempt=%lu dry_run=1",
                (unsigned long)entry.id, kind_name(entry.msg.kind),
                (unsigned long)entry.attempts);
            runner->dirty = 1;
            return;
        }
        gt_status status = runner->args.transport->start(runner->args.transport_ctx, body,
                                                         runner->mono_now_us);
        if (status != GT_OK) {
            start_failed(runner, &entry, status, wall_us,
                         status == GT_ERR_INVAL ? "unsendable" : "start");
            return;
        }
        runner->sending = 1;
        runner->sending_id = entry.id;
        return;
    }
}

void gt_notify_runner_tick(gt_notify_runner *runner, uint64_t wall_now_us, uint64_t mono_now_us)
{
    if (runner == NULL) {
        return;
    }
    runner->wall_now_us = wall_now_us;
    runner->mono_now_us = mono_now_us;
    /* Under -r the log's time is "now" (records may be weeks old). */
    uint64_t wall_us = runner->args.from_start ? runner->policy.log_now_us : wall_now_us;
    if (!runner->args.from_start) {
        gt_notify_policy_tick(&runner->policy, wall_now_us, mono_now_us);
    }
    if (runner->sending) {
        gt_sms_outcome outcome;
        memset(&outcome, 0, sizeof outcome);
        if (runner->args.transport->poll(runner->args.transport_ctx, mono_now_us, &outcome)) {
            finish_send(runner, &outcome, wall_us);
        }
    } else {
        start_next(runner, wall_us);
    }
    if (runner->dirty || (runner->records_unsaved
                          && mono_now_us - runner->last_save_mono_us >= GT_NOTIFY_SAVE_EVERY_US)) {
        save_now(runner);
    }
}

int gt_notify_runner_busy(const gt_notify_runner *runner, uint64_t wall_now_us)
{
    if (runner == NULL) {
        return 0;
    }
    if (runner->sending) {
        return 1;
    }
    uint64_t wall_us = runner->args.from_start ? runner->policy.log_now_us : wall_now_us;
    /* Invariant: no waiting entry below slot_index is due. */
    for (uint32_t slot_index = 0; slot_index < GT_OUTBOX_MAX; slot_index++) {
        const gt_outbox_entry *entry = &runner->outbox.entries[slot_index];
        if (entry->state == GT_OUTBOX_WAITING && entry->next_attempt_us <= wall_us) {
            return 1;
        }
    }
    return 0;
}

void gt_notify_runner_stop(gt_notify_runner *runner, uint64_t wall_now_us, uint64_t mono_now_us)
{
    if (runner == NULL) {
        return;
    }
    runner->wall_now_us = wall_now_us;
    runner->mono_now_us = mono_now_us;
    if (runner->sending) {
        runner->args.transport->cancel(runner->args.transport_ctx);
        runner->sending = 0;   /* stays in flight in the state: uncertain at the next start */
    }
    save_now(runner);
}
