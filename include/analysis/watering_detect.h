#ifndef WATERING_DETECT_H
#define WATERING_DETECT_H

#include <stdint.h>
#include "ipc.h"
#include "log_record.h"

/* Automatic watering detection: notices that the plant was watered from a
 * large rise in soil moisture that stays up. Pure logic like analysis.h:
 * feed records in log order, each detected watering comes out once through
 * a callback, and time is only ever a record's timestamp.
 *
 * soil_summary.h also finds rises, but to measure how fast the sensor
 * responds (every rise of 10% is reported, spikes included). This detector
 * answers a different question, "did someone water the plant?", for a
 * notification, so it is stricter:
 *
 *   baseline   the median of the last baseline_readings soil readings with
 *              no GAP between them. A median (the middle value once
 *              sorted) ignores one odd reading, so a spike can't move it.
 *   candidate  a reading at least rise_pct of the dry..wet span above the
 *              baseline, once the baseline is full. It doesn't join the
 *              baseline.
 *   confirm    the next confirm_readings readings all stay at or above that
 *              threshold: one gt_watered_event is raised on the last of them
 *              (before_raw = the baseline, after_raw = the median of the
 *              confirm readings, start_us = the candidate's time).
 *   spike      a confirm reading below the threshold drops the candidate
 *              (counted in spikes_rejected); nothing is raised.
 *   gap        a soil GAP or a GAP for all sensors empties the baseline and
 *              drops any candidate: a rise across missing readings is never
 *              called a watering (counted in gap_resets).
 *   session    after an event the baseline starts empty and no candidate
 *              can start until lockout_us after the event's start_us, so
 *              one watering (several pours, a slow soak) is one event.
 *              Readings during the lockout rebuild the baseline at the new
 *              wet level.
 *
 * Light records are ignored. Thresholds come from the soil calibration
 * (dry_raw, wet_raw), the same constants the analysis engine uses. */

#define GT_WATERING_RISE_PCT           30u   /* of the dry..wet span, above the baseline */
#define GT_WATERING_BASELINE_READINGS  5u
#define GT_WATERING_CONFIRM_READINGS   3u
#define GT_WATERING_LOCKOUT_US         (2ull * 3600u * 1000000u)   /* 2 h */
/* The most readings the baseline / confirm windows can hold (fixed arrays,
 * no malloc). */
#define GT_WATERING_WINDOW_MAX         9u

typedef struct {
    uint32_t dry_raw;               /* soil calibration: dry < wet */
    uint32_t wet_raw;
    uint32_t rise_pct;              /* 1..100 */
    uint32_t baseline_readings;     /* 1..GT_WATERING_WINDOW_MAX */
    uint32_t confirm_readings;      /* 1..GT_WATERING_WINDOW_MAX */
    uint64_t lockout_us;
} gt_watering_cfg;

/* One detected watering. */
typedef struct {
    uint64_t start_us;              /* the first high reading (when it was watered) */
    uint64_t confirmed_us;          /* the reading that confirmed it */
    uint32_t before_raw;            /* baseline median before the rise */
    uint32_t after_raw;             /* median of the confirm readings */
    uint32_t threshold_raw;         /* before_raw + rise_pct of the span */
} gt_watered_event;

/* Receives each event as it is raised; `event` is valid only during the call. */
typedef void (*gt_watered_fn)(void *ctx, const gt_watered_event *event);

/* The detector's state: public, no malloc, like gt_analysis. Declare one,
 * gt_watering_init it, then feed records. Read the fields; change them only
 * through these functions. */
typedef struct {
    gt_watering_cfg cfg;
    gt_watered_fn   event_fn;
    void           *ctx;
    uint32_t        rise_raw;               /* rise_pct of the span, in raw counts */
    /* baseline: a ring of the latest readings */
    uint32_t        baseline[GT_WATERING_WINDOW_MAX];
    uint32_t        baseline_count;         /* readings held, at most baseline_readings */
    uint32_t        baseline_next;          /* ring slot the next reading goes in */
    /* candidate being confirmed */
    int             candidate;
    gt_watered_event pending;               /* start_us, before_raw, threshold_raw set */
    uint32_t        confirm[GT_WATERING_WINDOW_MAX];
    uint32_t        confirm_count;
    /* session lockout */
    int             locked;                 /* 1 until lockout_until_us */
    uint64_t        lockout_until_us;
    /* totals */
    uint32_t        events;
    uint32_t        spikes_rejected;
    uint32_t        gap_resets;
} gt_watering_detector;

/* Fill *cfg with the defaults above for the calibration dry_raw / wet_raw.
 * NULL is a no-op. */
void gt_watering_cfg_default(gt_watering_cfg *cfg, uint32_t dry_raw, uint32_t wet_raw);

/* Start a detector with `cfg` (copied in) that sends events to event_fn.
 * GT_ERR_INVAL, with *detector untouched, for NULL detector, cfg or
 * event_fn, wet <= dry, rise_pct 0 or over 100, or a window of 0 or over
 * GT_WATERING_WINDOW_MAX readings. */
gt_status gt_watering_init(gt_watering_detector *detector, const gt_watering_cfg *cfg,
                           gt_watered_fn event_fn, void *ctx);

/* Take the next record in log order; only soil DATA and soil / all-sensor
 * GAPs matter. NULL detector or record is a no-op. */
void gt_watering_feed(gt_watering_detector *detector, const gt_record *record);

#endif
