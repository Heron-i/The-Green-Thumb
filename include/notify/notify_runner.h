#ifndef NOTIFY_RUNNER_H
#define NOTIFY_RUNNER_H

#include <stdint.h>
#include "analysis.h"
#include "gt_log.h"
#include "ipc.h"
#include "log_tail.h"
#include "notify_outbox.h"
#include "notify_policy.h"
#include "sms_transport.h"
#include "storage_io.h"
#include "watering_detect.h"

/* plant_notify's work, without its process: everything between "new
 * records in the log" and "a text went out", so tests can drive it on
 * fake files, a fake phone and scripted clocks (plant_notify_main.c only
 * adds signals, the heartbeat and the real clocks).
 *
 *   records  each pass of the log tail hands new records to the analysis
 *            engine and the watering detector; their alerts and waterings
 *            go to the policy, whose decisions go to the outbox.
 *   sending  each tick starts the next text due in the outbox through the
 *            transport, or looks in on the one in flight, and records how
 *            it ended. One at a time.
 *   saving   the state file (notify_state.h) is written whenever a text is
 *            queued, cancelled, started or finished, and otherwise at most
 *            every GT_NOTIFY_SAVE_EVERY_US while records keep coming, and at
 *            stop. A save that fails is logged once per spell; the run
 *            carries on (texts still go out; only a restart could repeat
 *            or miss one).
 *   restart  start loads the state (texts left in flight by a crash are
 *            logged sms_uncertain and dropped, never resent), then re-reads
 *            the newest GT_NOTIFY_REPLAY_SEGMENTS days of log so the engine
 *            and detector know the plant's recent history again (the 48 h
 *            too-wet rule needs two days of it). Records up to the saved
 *            cursor's timestamp are replay: their alerts change nothing and
 *            are never texted. With no saved state (a first run), everything
 *            already in the log when it starts is replay, so the first start
 *            never texts about the past.
 *   from_start  (plant_notify -r, for demos and tests on a recorded log)
 *            the whole log from its first record, nothing replay, the
 *            record's own time used as "now", no state file.
 *   dry run  with no transport, a text is logged (sms_dry_run) instead of
 *            sent, and counted as sent.
 *
 * Log events (component plant_notify), each with key=value fields:
 *   notify_state_loaded / notify_state_fresh / notify_state_invalid /
 *   notify_state_read_error, notify_state_write_error (once per spell) /
 *   notify_state_write_ok (the first good save after), notify_replay_done,
 *   notify_alert, watering_detected, notify_queued, notify_suppressed,
 *   notify_cancelled, notify_outbox_full, sms_attempt, sms_sent,
 *   sms_failed, sms_dropped, sms_gave_up, sms_uncertain, sms_dry_run,
 *   notify_config_error (Twilio refused the credentials: 401),
 *   notify_log_read_error (once per spell), notify_log_truncated,
 *   notify_segment_lost, notify_bad_records. */

#define GT_NOTIFY_PASS_RECORDS    20000u                      /* records per pass */
#define GT_NOTIFY_REPLAY_SEGMENTS 4u                          /* days re-read at start */
#define GT_NOTIFY_SAVE_EVERY_US   (10ull * 60u * 1000000u)    /* 10 min */

/* Where log lines go: the same shape as the storage and hub log callbacks. */
typedef void (*gt_notify_log_fn)(void *log_ctx, gt_log_level level, const char *event,
                                 const char *fields);

typedef struct {
    gt_analysis_cfg             analysis_cfg;   /* thresholds (copied in) */
    const gt_file_ops          *log_ops;        /* the live log, read only */
    void                       *log_dir;
    const gt_file_ops          *state_ops;      /* the state directory; NULL: no state */
    void                       *state_dir;
    const gt_sms_transport_ops *transport;      /* NULL: dry run */
    void                       *transport_ctx;
    gt_notify_log_fn            log;            /* NULL: no log lines */
    void                       *log_ctx;
    uint32_t                    pass_records;   /* 0: GT_NOTIFY_PASS_RECORDS */
    int                         from_start;     /* plant_notify -r */
} gt_notify_runner_args;

/* The runner: public, no malloc, like gt_analysis. Large (the engine keeps
 * a day of light readings), so declare it static. */
typedef struct {
    gt_notify_runner_args args;
    gt_analysis           analysis;
    gt_watering_detector  watering;
    gt_notify_policy      policy;
    gt_outbox             outbox;
    gt_log_tail           tail;
    /* replay: records stamped up to replay_until_us are replay */
    int                   has_replay_until;
    uint64_t              replay_until_us;
    int                   replay_reported;      /* notify_replay_done logged */
    int                   record_is_replay;     /* the record being fed */
    /* the call in progress */
    uint64_t              wall_now_us;
    uint64_t              mono_now_us;
    /* sending */
    int                   sending;
    uint32_t              sending_id;
    /* saving */
    int                   dirty;                /* a save is owed now */
    int                   records_unsaved;      /* records handled since the last save */
    uint64_t              last_save_mono_us;
    int                   save_failing;
    int                   read_failing;
    /* totals */
    uint64_t              records, replayed_records, alerts, replayed_alerts, waterings;
} gt_notify_runner;

/* Start: copy args, set up the engine, detector, policy and outbox, load
 * the saved state, drop texts left in flight, and place the tail for the
 * replay (see above). wall_now_us / mono_now_us are the clocks now.
 *   GT_OK, or GT_ERR_INVAL for NULL runner or args, no log_ops, or
 *   thresholds the engine refuses. A missing, damaged or unreadable state
 *   file is not an error: it is logged and the run starts fresh. */
gt_status gt_notify_runner_start(gt_notify_runner *runner, const gt_notify_runner_args *args,
                                 uint64_t wall_now_us, uint64_t mono_now_us);

/* One tail pass: feed up to pass_records new records. Returns 1 if more
 * are waiting (call again soon), else 0. Never sends; tick does. */
int gt_notify_runner_pass(gt_notify_runner *runner, uint64_t wall_now_us, uint64_t mono_now_us);

/* Time has passed: the policy's timers (held alerts, no data), then the
 * sending step, then any save owed. Call often (plant_notify: every loop,
 * about 10 times a second). Never waits. */
void gt_notify_runner_tick(gt_notify_runner *runner, uint64_t wall_now_us, uint64_t mono_now_us);

/* 1 while a text is in flight or due in the outbox at wall_now_us. */
int gt_notify_runner_busy(const gt_notify_runner *runner, uint64_t wall_now_us);

/* Stop: cancel a send in flight (it stays in flight in the saved state:
 * reported uncertain at the next start, never sent twice) and save. */
void gt_notify_runner_stop(gt_notify_runner *runner, uint64_t wall_now_us, uint64_t mono_now_us);

#endif
