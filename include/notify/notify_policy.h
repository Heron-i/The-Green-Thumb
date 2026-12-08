#ifndef NOTIFY_POLICY_H
#define NOTIFY_POLICY_H

#include <stdint.h>
#include "analysis.h"
#include "ipc.h"
#include "notify_msg.h"
#include "watering_detect.h"

/* Which events become a text message, and which don't (and why).
 *
 * The analysis engine and the watering detector say what is true about
 * the plant; this decides what the user should be told about it, so they
 * get one text per problem, one when it is over, and nothing repeated.
 * Pure logic like analysis.h: the caller passes the times in (record time
 * from the log, wall-clock time, monotonic time), and every decision goes
 * to one callback: SEND a message, SUPPRESS one (with the reason, for the
 * log), or CANCEL a problem message the outbox may not have sent yet.
 *
 * Rules (the times are gt_notify_cfg fields; defaults below):
 *   problem    soil_dry, soil_overwatered, low_light, a watering, a sensor
 *              offline, no data at all.
 *   once       a problem is texted once; while it stays true, the same
 *              alert again is SUPPRESS duplicate. low_light at most once
 *              per UTC day; a watering once per start time.
 *   cooldown   a problem of the same kind texted less than cooldown_us ago
 *              (wall clock) is SUPPRESS cooldown, and counts as not texted.
 *   stale      a plant-care problem or a watering whose record time is
 *              more than stale_us behind the wall clock is SUPPRESS stale
 *              (e.g. found after a long notifier outage): telling the user
 *              about old news helps nobody. A wall clock behind the record
 *              time (no NTP yet) is never stale.
 *   replay     anything the caller marks as replay (records already
 *              handled before a restart) is SUPPRESS replay and changes
 *              nothing.
 *   recovery   soil_dry_cleared / soil_overwatered_cleared / sensor_online
 *              / data resumed are texted only if their problem was. First a
 *              CANCEL for the problem: if the outbox drops it unsent
 *              (callback returns 1), the user never heard of the problem,
 *              so the recovery is SUPPRESS superseded too.
 *   fold       soil_dry_cleared is held for fold_window_us of log time: a
 *              watering in that window is sent with back_in_range = 1 and
 *              the held clear is SUPPRESS folded (one text, not two). A
 *              clear within fold_window_us after a texted watering is
 *              SUPPRESS folded too. soil_dry again while a clear is held
 *              drops the clear (superseded) and the first dry text stands.
 *   offline    sensor_offline is held for offline_hold_us of log time;
 *              sensor_online sooner is SUPPRESS debounce (a short blip).
 *   no data    no new record for silent_us of monotonic time (the engine
 *              can only notice a sensor offline when some record arrives,
 *              so a dead hub or storage needs this): GT_NOTIFY_NO_DATA,
 *              then GT_NOTIFY_DATA_RESUMED when records come back.
 *   not texted analysis_insufficient_data is SUPPRESS not_texted (logged
 *              only: it says the light can't be judged, not that it's low).
 *
 * Everything in gt_notify_policy except the monotonic times is plain data
 * meant to be saved across restarts (notify_state.c). */

#define GT_NOTIFY_COOLDOWN_US     (6ull * 3600u * 1000000u)   /* 6 h */
#define GT_NOTIFY_STALE_US        (2ull * 3600u * 1000000u)   /* 2 h */
#define GT_NOTIFY_OFFLINE_HOLD_US (10ull * 60u * 1000000u)    /* 10 min */
#define GT_NOTIFY_SILENT_US       (10ull * 60u * 1000000u)    /* 10 min */
#define GT_NOTIFY_FOLD_WINDOW_US  (10ull * 60u * 1000000u)    /* 10 min */

typedef struct {
    uint64_t cooldown_us;
    uint64_t stale_us;
    uint64_t offline_hold_us;
    uint64_t silent_us;
    uint64_t fold_window_us;
    /* thresholds quoted in the texts (from the analysis engine's cfg) */
    uint32_t soil_dry_raw;
    uint32_t soil_wet_raw;
    uint32_t overwatered_hours;
    uint32_t low_light_lux_hours;
} gt_notify_cfg;

typedef enum { GT_NOTIFY_SEND = 0, GT_NOTIFY_SUPPRESS, GT_NOTIFY_CANCEL } gt_notify_action;

typedef enum {
    GT_NOTIFY_REASON_NONE = 0,      /* SEND and CANCEL */
    GT_NOTIFY_REASON_REPLAY,
    GT_NOTIFY_REASON_DUPLICATE,
    GT_NOTIFY_REASON_COOLDOWN,
    GT_NOTIFY_REASON_STALE,
    GT_NOTIFY_REASON_SUPERSEDED,
    GT_NOTIFY_REASON_DEBOUNCE,
    GT_NOTIFY_REASON_NOT_NOTIFIED,  /* a recovery whose problem was never texted */
    GT_NOTIFY_REASON_NOT_TEXTED,    /* logged only, by design */
    GT_NOTIFY_REASON_FOLDED,
    GT_NOTIFY_REASON_COUNT          /* not a reason: how many there are */
} gt_notify_reason;

typedef struct {
    gt_notify_action action;
    gt_notify_reason reason;
    gt_notify_msg    msg;           /* CANCEL: kind and sensor_id of the problem to cancel */
} gt_notify_decision;

/* Receives each decision; `decision` is valid only during the call. For
 * CANCEL, return 1 if an unsent message of that kind (and sensor) was
 * dropped from the outbox, else 0. The return is ignored otherwise. */
typedef int (*gt_notify_fn)(void *ctx, const gt_notify_decision *decision);

/* One problem's texting state. */
typedef struct {
    int      notified;              /* texted, and its recovery not yet */
    uint64_t last_sent_us;          /* wall time of its last text (cooldown); 0 = never */
} gt_notify_cond;

/* The policy's state: public, no malloc, like gt_analysis. */
typedef struct {
    gt_notify_cfg  cfg;
    gt_notify_fn   fn;
    void          *ctx;
    /* saved across restarts */
    gt_notify_cond dry, wet, no_data;
    gt_notify_cond offline[GT_SENSOR_SOIL + 1];     /* by sensor_id; [0] unused */
    int            has_low_light_day;
    uint64_t       low_light_day;                   /* UTC day index of the last text */
    uint64_t       last_watered_us;                 /* start_us of the last watering texted; 0 none */
    int            dry_clear_held;                  /* a soil_dry_cleared waiting (fold) */
    gt_notify_msg  dry_clear_msg;
    int            offline_held[GT_SENSOR_SOIL + 1];
    uint64_t       offline_since_us[GT_SENSOR_SOIL + 1];
    uint64_t       log_now_us;                      /* newest record time seen */
    /* this run only (monotonic clock) */
    int            silent;                          /* GT_NOTIFY_NO_DATA raised */
    uint64_t       last_records_mono_us;
    /* totals */
    uint32_t       sent;
    uint32_t       suppressed[GT_NOTIFY_REASON_COUNT];
} gt_notify_policy;

/* Fill *cfg with the defaults above and the thresholds from `analysis_cfg`
 * (NULL: the analysis defaults). NULL cfg is a no-op. */
void gt_notify_cfg_default(gt_notify_cfg *cfg, const gt_analysis_cfg *analysis_cfg);

/* Start a policy with `cfg` (copied in) sending decisions to fn. Silence is
 * timed from mono_now_us. GT_ERR_INVAL, with *policy untouched, for NULL
 * policy, cfg or fn, or a 0 time in cfg. */
gt_status gt_notify_policy_init(gt_notify_policy *policy, const gt_notify_cfg *cfg,
                                gt_notify_fn fn, void *ctx, uint64_t mono_now_us);

/* An alert from the analysis engine. replay = 1 for records already
 * handled before a restart. NULL args are a no-op. */
void gt_notify_policy_alert(gt_notify_policy *policy, const gt_alert *alert,
                            uint64_t wall_now_us, int replay);

/* A watering from the detector. Same rules. */
void gt_notify_policy_watered(gt_notify_policy *policy, const gt_watered_event *event,
                              uint64_t wall_now_us, int replay);

/* A tail pass handed over records, the newest stamped newest_record_us:
 * moves log time on and ends a no-data spell. */
void gt_notify_policy_records(gt_notify_policy *policy, uint64_t newest_record_us,
                              uint64_t mono_now_us);

/* Time has passed: send held offline alerts and dry clears whose hold is
 * over (log time), and raise no-data after silent_us (monotonic). Call it
 * after every pass and periodically. */
void gt_notify_policy_tick(gt_notify_policy *policy, uint64_t wall_now_us, uint64_t mono_now_us);

/* The reason's log name ("cooldown", ...), or NULL out of range. */
const char *gt_notify_reason_name(gt_notify_reason reason);

#endif
