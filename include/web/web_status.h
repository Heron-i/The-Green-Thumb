#ifndef WEB_STATUS_H
#define WEB_STATUS_H

#include <stdint.h>
#include "analysis.h"
#include "ipc.h"
#include "log_record.h"
#include "notify_msg.h"
#include "watering_detect.h"

/* What the web dashboard knows about the plant, built from stored records.
 *
 * Purpose: the dashboard's logic, kept apart from sockets and files so it
 * runs on a dev machine with scripted records (like analysis.h). Feed every
 * record from the log in order; the status keeps
 *   - the newest soil and light reading and when it was taken,
 *   - today's light total (lux-hours) and the last GT_WEB_DAYS full days',
 *   - its own analysis engine and watering detector (the same code
 *     plant_analyze and plant_notify use, so the page and the texts agree),
 *   - a ring of the last GT_WEB_EVENTS_MAX events (alerts and waterings),
 *     each with the same wording as its SMS (gt_notify_msg_format).
 * gt_web_status_snapshot then turns it into what the page shows at a given
 * wall-clock time: each sensor online / stale / offline, the active
 * notifications and one overall plant status.
 *
 * Pure: no clock, no files, no malloc, no printing. The struct is large
 * (about 12 KiB), so declare it static. It holds a pointer to itself (the
 * analysis callbacks), so it must not be copied or moved after init. */

#define GT_WEB_EVENTS_MAX   64u
#define GT_WEB_DAYS         7u
#define GT_WEB_ACTIVE_MAX   6u
#define GT_WEB_TEXT_MAX     (GT_NOTIFY_SMS_MAX + 1u)   /* a text plus its NUL */

/* A sensor whose newest reading is older than this (against wall time) is
 * shown as stale. Looser than the hub's timeouts (3 s / 180 s), because
 * storage only commits to disk about every 60 s. */
#define GT_WEB_LIGHT_STALE_US   (3ull * 60u * 1000000u)    /* 3 min */
#define GT_WEB_SOIL_STALE_US    (5ull * 60u * 1000000u)    /* 5 min */
/* A detected watering stays on the active list this long. */
#define GT_WEB_WATERED_SHOW_US  (24ull * 3600u * 1000000u) /* 24 h */

/* One event for the history list. `kind` points at a constant string
 * ("soil_dry", "watered", "insufficient_data", ...), never NULL. */
typedef struct {
    const char *kind;
    uint8_t     sensor_id;          /* GT_SENSOR_LIGHT / SOIL; ALL if not about one */
    uint64_t    event_us;           /* record time it became true */
    char        text[GT_WEB_TEXT_MAX];
} gt_web_event;

/* One finished UTC day of light. */
typedef struct {
    uint64_t day_index;             /* timestamp_us / GT_ANALYSIS_DAY_US */
    double   lux_hours;             /* as measured, not scaled up */
    uint32_t covered_pct;           /* share of the day with light readings, 0..100 */
} gt_web_day;

/* The newest DATA from one sensor. */
typedef struct {
    int      has_data;
    uint32_t raw;
    uint64_t last_us;               /* that reading's timestamp */
} gt_web_reading;

typedef struct {
    gt_analysis          analysis;
    gt_watering_detector watering;
    gt_web_reading       light, soil;
    /* finished days: a ring, oldest overwritten first */
    gt_web_day           days[GT_WEB_DAYS];
    uint32_t             day_count;     /* held, at most GT_WEB_DAYS */
    uint32_t             day_next;      /* slot the next finished day goes in */
    /* events: a ring, oldest overwritten first */
    gt_web_event         events[GT_WEB_EVENTS_MAX];
    uint32_t             event_count;   /* held, at most GT_WEB_EVENTS_MAX */
    uint32_t             event_next;    /* slot the next event goes in */
    uint64_t             events_total;  /* every event ever added */
    /* the last day judged for light (low_light or insufficient_data) */
    int                  light_verdict;     /* 0 none, 1 low_light, 2 insufficient */
    uint64_t             light_verdict_us;  /* the alert time: the judged day's end */
    uint32_t             light_verdict_value;
    /* the last detected watering */
    int                  has_watered;
    gt_watered_event     last_watered;
    uint64_t             records;       /* records fed */
} gt_web_status;

typedef enum {
    GT_WEB_SENSOR_NO_DATA = 0,      /* never seen a reading */
    GT_WEB_SENSOR_ONLINE,
    GT_WEB_SENSOR_STALE,            /* newest reading older than its stale limit */
    GT_WEB_SENSOR_OFFLINE           /* the analysis engine saw it go quiet */
} gt_web_sensor_state;

typedef enum {
    GT_WEB_PLANT_UNKNOWN = 0,       /* no readings at all yet */
    GT_WEB_PLANT_OK,
    GT_WEB_PLANT_NEEDS_WATER,
    GT_WEB_PLANT_OVERWATERED,
    GT_WEB_PLANT_LOW_LIGHT,
    GT_WEB_PLANT_SENSOR_PROBLEM
} gt_web_plant_state;

/* One sensor as the page shows it. */
typedef struct {
    gt_web_sensor_state state;
    int                 has_data;
    uint32_t            raw;
    uint64_t            last_us;
    uint64_t            age_us;     /* wall now - last_us; 0 if the reading is "ahead" */
    double              lux;        /* light only: raw converted (gt_light_raw_to_lux) */
} gt_web_sensor_view;

/* Everything /api/status reports. Plain data. */
typedef struct {
    uint64_t           now_us;
    gt_web_plant_state plant;
    gt_web_sensor_view light, soil;
    uint64_t           today_index;     /* now_us's UTC day */
    double             today_lux_hours; /* 0 unless the open day is today */
    uint32_t           today_covered_pct;   /* of the day so far */
    gt_web_day         days[GT_WEB_DAYS];   /* finished days, oldest first */
    uint32_t           day_count;
    gt_web_event       active[GT_WEB_ACTIVE_MAX];  /* most urgent first */
    uint32_t           active_count;
    int                has_watered;
    uint64_t           last_watered_us;
    uint32_t           soil_dry_raw, soil_wet_raw;  /* the thresholds in use */
    double             low_light_lux_hours;
} gt_web_snapshot;

/* Start an empty status that analyses with `cfg` (copied in; the watering
 * detector uses its dry/wet calibration). GT_ERR_INVAL, with *status
 * untouched, for NULL args or a cfg gt_analysis_init refuses. */
gt_status gt_web_status_init(gt_web_status *status, const gt_analysis_cfg *cfg);

/* Take the next record in log order. NULL args are a no-op. */
void gt_web_status_feed(gt_web_status *status, const gt_record *record);

/* What the page shows at wall time now_us. NULL args are a no-op. */
void gt_web_status_snapshot(const gt_web_status *status, uint64_t now_us,
                            gt_web_snapshot *snapshot_out);

/* The event `index` places back from the newest (0 = newest), or NULL past
 * the ones held (or for NULL status). */
const gt_web_event *gt_web_status_event(const gt_web_status *status, uint32_t index);

/* Names for the JSON ("online", "needs_water", ...); "unknown" if out of range. */
const char *gt_web_sensor_state_name(gt_web_sensor_state state);
const char *gt_web_plant_state_name(gt_web_plant_state state);

#endif
