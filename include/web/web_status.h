#ifndef WEB_STATUS_H
#define WEB_STATUS_H

#include <stdint.h>
#include "analysis.h"
#include "ipc.h"
#include "log_record.h"
#include "notify_msg.h"
#include "plant_profile.h"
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
 *     each with the same wording as its SMS (gt_notify_msg_format),
 *   - each of the last GT_WEB_REPORT_DAYS local calendar days' light total
 *     and soil summary, for the 7-day report,
 *   - the plant profile, if the user has set one up (plant_profile.h).
 * gt_web_status_snapshot then turns it into what the page shows at a given
 * wall-clock time: each sensor online / stale / offline, the active
 * notifications (including "time to water" every N days), one overall
 * plant status, and the 7-day report.
 *
 * Days: the analysis engine (and so the SMS low-light check) counts UTC
 * days. The 7-day report counts the Pi's local days instead (its TZ
 * setting, through localtime_r), so "Mon" on the page is the user's
 * Monday.
 *
 * Pure: no clock, no files, no malloc, no printing; only the local-day
 * functions read the TZ setting. The struct is large (about 13 KiB), so
 * declare it static. It holds a pointer to itself (the analysis
 * callbacks), so it must not be copied or moved after init. */

#define GT_WEB_EVENTS_MAX   64u
#define GT_WEB_DAYS         7u
#define GT_WEB_REPORT_DAYS  7u      /* the report: 6 finished days and today */
#define GT_WEB_ACTIVE_MAX   8u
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

/* One local calendar day's totals, as fed (the report's raw material).
 * int64_t: a signed 64-bit whole number, so days before 1970 are negative. */
typedef struct {
    int64_t  day_number;            /* local days since 1970-01-01 (gt_web_local_day) */
    double   lux_hours;             /* as measured, not scaled up */
    uint64_t light_covered_us;      /* light readings x the light period */
    uint32_t light_count;
    uint32_t soil_count;
    uint32_t soil_dry, soil_wet;    /* readings below dry_raw / above wet_raw */
    uint32_t soil_min, soil_max;
} gt_web_day_totals;

/* How a report day's light went. */
typedef enum {
    GT_WEB_DAY_NO_DATA = 0,             /* a finished day with no light readings */
    GT_WEB_DAY_IN_PROGRESS,             /* today */
    GT_WEB_DAY_ENOUGH,                  /* at or over the target */
    GT_WEB_DAY_LOW,                     /* under the target */
    GT_WEB_DAY_NOT_ENOUGH_READINGS      /* too much of the day unmeasured to judge */
} gt_web_day_verdict;

/* One day of the 7-day report, as the page shows it. */
typedef struct {
    int64_t            day_number;      /* local days since 1970-01-01 */
    int                year;            /* its date, e.g. 2024 */
    unsigned           month, mday;     /* 1..12, 1..31 */
    gt_web_day_verdict verdict;
    int                has_light;       /* 1 if any light reading */
    double             lux_hours;
    uint32_t           covered_pct;     /* of the day (today: of the day so far), 0..100 */
    uint32_t           soil_count;      /* 0: no soil readings; the rest are then 0 */
    uint32_t           soil_min, soil_max;
    uint32_t           dry_pct, wet_pct;    /* share of soil readings, 0..100 */
} gt_web_report_day;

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
    /* report days: a ring by local day, oldest overwritten first */
    gt_web_day_totals    report_days[GT_WEB_REPORT_DAYS];
    uint32_t             report_count;  /* held, at most GT_WEB_REPORT_DAYS */
    uint32_t             report_next;   /* slot the next new day goes in */
    /* the local day of the last 15-minute block looked up (localtime_r is
     * slow next to one reading a second; every time zone's offset is a
     * whole number of 15-minute steps, so a block never spans midnight) */
    uint64_t             zone_block;    /* block number + 1; 0 = none yet */
    int64_t              zone_day;
    /* the plant, if set up */
    int                  has_profile;
    gt_plant_profile     profile;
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
    int                has_profile;
    gt_plant_profile   profile;         /* valid if has_profile */
    gt_web_report_day  report[GT_WEB_REPORT_DAYS];  /* oldest first; the last is today */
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

/* Set the plant (copied in), or clear it with NULL. It changes only the
 * snapshot (name, "time to water" reminder); the light target is the
 * analysis cfg's, which the caller sets from the profile before init.
 * NULL status is a no-op. */
void gt_web_status_set_profile(gt_web_status *status, const gt_plant_profile *profile);

/* Names for the JSON ("online", "needs_water", "enough", ...); "unknown"
 * if out of range. */
const char *gt_web_sensor_state_name(gt_web_sensor_state state);
const char *gt_web_plant_state_name(gt_web_plant_state state);
const char *gt_web_day_verdict_name(gt_web_day_verdict verdict);

/* The local calendar day (days since 1970-01-01, by the TZ setting) that
 * timestamp_us falls in; *into_day_us (if not NULL) gets how far into that
 * day it is. Falls back to the UTC day if the time can't be converted. */
int64_t gt_web_local_day(uint64_t timestamp_us, uint64_t *into_day_us);

/* A calendar date to its day number (1970-01-01 is 0), and back. Works for
 * any date, before 1970 included (the proleptic Gregorian calendar). */
int64_t gt_web_days_from_civil(int year, unsigned month, unsigned mday);
void gt_web_civil_from_days(int64_t days, int *year_out, unsigned *month_out,
                            unsigned *mday_out);

#endif
