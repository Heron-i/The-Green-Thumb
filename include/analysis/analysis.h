#ifndef ANALYSIS_H
#define ANALYSIS_H

#include <stdint.h>
#include "ipc.h"
#include "log_record.h"

/* The plant-care analysis engine (DESIGN.md "Plant-care alert
 * correctness"; SoakTargets.md C3). It reads stored records in log
 * order and raises alerts. Pure logic, like sample_stats: no clock, no
 * files, no printing. Time is each record's timestamp, and alerts go to a
 * callback, so the same records always give the same alerts, and tests
 * (later) can feed scripted records straight in with no log on disk.
 *
 * Alerts (each raised once per crossing, then held until it clears):
 *   soil_dry           soil raw below dry_raw for confirm_readings readings
 *                      in a row (capacitive: drier soil reads lower).
 *                      Raised on the reading that confirms it, so the
 *                      latency is 0 periods after confirmation. Clears
 *                      (soil_dry_cleared) after confirm_readings readings
 *                      above dry_raw + hysteresis_raw. A soil GAP resets
 *                      the run: missing readings never count toward it.
 *   soil_overwatered   soil raw above wet_raw without a break for
 *                      overwatered_us (48 h). Clears below wet_raw -
 *                      hysteresis_raw. Missing readings don't break the
 *                      wet spell (no evidence it dried).
 *   low_light          judged at the end of each complete UTC day (below):
 *                      that day's light total in lux-hours, scaled up for
 *                      the missing readings (at most x1.11 at the default
 *                      90% coverage), below low_light_lux_hours.
 *   analysis_insufficient_data
 *                      instead of low_light, when more than
 *                      insufficient_pct of the day's light readings are
 *                      missing (gaps, sensor offline). value = percent of
 *                      the day covered.
 *
 * Partial days. A day's observation window runs from the later of its
 * midnight and the log's first record to the earlier of its next midnight
 * and the log's end (end_us: the latest time any record covers; a light
 * DATA covers one light period, a soil DATA only its own time, a GAP
 * missed x its sensor's period). A day whose
 * window is within one light period of 24 h is complete and judged as
 * above. Any other day is partial, because the log started or stopped
 * during it: missing readings inside its window are still an outage
 * (analysis_insufficient_data when under 100 - insufficient_pct of the
 * window is covered; value = percent of the window), but otherwise it
 * raises nothing and only counts in partial_days. A total from part of a
 * day is never scaled up to 24 h, so it can't give a false low_light.
 *   sensor_offline     no DATA from a sensor for longer than its timeout
 *                      (the hub's: 3 s light, 180 s soil), or a GAP for it
 *                      covering longer than that. sensor_online when DATA
 *                      comes back.
 *
 * The thresholds marked PLACEHOLDER are guesses until the soil
 * calibration (O6) and the soak's light data replace them; every one is a
 * gt_analysis_cfg field, so the tools take overrides on the command line. */

/* ---- PLACEHOLDER thresholds (2026-12-04): replace after calibration ---- */
#define GT_ANALYSIS_SOIL_DRY_RAW        400u    /* Adafruit's range is ~200 dry .. 2000 wet */
#define GT_ANALYSIS_SOIL_WET_RAW        1200u
#define GT_ANALYSIS_HYSTERESIS_PCT      5u      /* of the dry..wet span */
#define GT_ANALYSIS_LOW_LIGHT_LUX_HOURS 6000.0  /* 1000 lux for 6 h a day */
#define GT_ANALYSIS_INSUFFICIENT_PCT    10u     /* missing > 10% (under 90% covered) */
/* ---- from DESIGN.md ---- */
#define GT_ANALYSIS_CONFIRM_READINGS    3u
#define GT_ANALYSIS_OVERWATERED_US      (48ull * 3600u * 1000000u)   /* wet > 48 h */
#define GT_ANALYSIS_LIGHT_PERIOD_US     1000000ull                    /* 1 s */
#define GT_ANALYSIS_SOIL_PERIOD_US      60000000ull                   /* 60 s */
#define GT_ANALYSIS_LIGHT_TIMEOUT_US    3000000ull                    /* hub: 3 s */
#define GT_ANALYSIS_SOIL_TIMEOUT_US     180000000ull                  /* hub: 180 s */

#define GT_ANALYSIS_DAY_US              (86400ull * 1000000u)

typedef struct {
    uint32_t soil_dry_raw;
    uint32_t soil_wet_raw;          /* must be > soil_dry_raw */
    uint32_t hysteresis_raw;        /* band past a threshold before it clears */
    uint32_t confirm_readings;      /* readings in a row to confirm soil_dry; >= 1 */
    uint64_t overwatered_us;
    double   low_light_lux_hours;   /* double: a 64-bit floating-point number */
    uint32_t insufficient_pct;      /* 0..100 */
    uint64_t light_period_us, soil_period_us;
    uint64_t light_timeout_us, soil_timeout_us;
} gt_analysis_cfg;

typedef enum {
    GT_ALERT_SOIL_DRY = 0,
    GT_ALERT_SOIL_DRY_CLEARED,
    GT_ALERT_OVERWATERED,
    GT_ALERT_OVERWATERED_CLEARED,
    GT_ALERT_LOW_LIGHT,
    GT_ALERT_INSUFFICIENT_DATA,
    GT_ALERT_SENSOR_OFFLINE,
    GT_ALERT_SENSOR_ONLINE,
    GT_ALERT_KIND_COUNT             /* not an alert: how many kinds there are */
} gt_alert_kind;

typedef struct {
    gt_alert_kind kind;
    uint8_t       sensor_id;        /* GT_SENSOR_LIGHT or GT_SENSOR_SOIL */
    uint64_t      timestamp_us;     /* when it became true (record time) */
    uint32_t      value;            /* soil: the raw count; low_light: the day's
                                     * lux-hours; insufficient: % covered;
                                     * offline / online: 0 */
} gt_alert;

/* Receives each alert as it is raised; `alert` is valid only during the call. */
typedef void (*gt_alert_fn)(void *alert_ctx, const gt_alert *alert);

/* One sensor's online/offline tracking. */
typedef struct {
    int      has_data;              /* a DATA has been seen */
    uint64_t last_data_us;
    int      offline;               /* sensor_offline raised, no DATA since */
} gt_analysis_track;

/* The engine's state: a public struct with no malloc, like gt_light_loop.
 * Declare one, gt_analysis_init it, then feed records. Read the fields;
 * change them only through these functions. */
typedef struct {
    gt_analysis_cfg   cfg;
    gt_alert_fn       alert_fn;
    void             *alert_ctx;
    gt_analysis_track light, soil;
    uint32_t          dry_run;      /* soil readings in a row below dry_raw */
    uint32_t          clear_run;    /* soil readings in a row above dry + hysteresis */
    int               dry_active;
    int               wet_spell;    /* 1 while readings stay above wet_raw */
    uint64_t          wet_since_us;
    int               wet_active;
    int               day_open;     /* a UTC day is being totalled */
    uint64_t          day_index;    /* timestamp_us / GT_ANALYSIS_DAY_US */
    double            day_lux_hours;
    uint64_t          day_covered_us;   /* light readings x period this day */
    uint64_t          last_us;      /* newest record time seen */
    int               has_first;    /* a record has been seen: first_us is set */
    uint64_t          first_us;     /* the log's first record time (window start) */
    uint64_t          end_us;       /* latest time any record covers (window end) */
    uint32_t          partial_days; /* days the log only partly covered, sensor fine: not judged */
    uint32_t          alert_counts[GT_ALERT_KIND_COUNT];
} gt_analysis;

/* Fill *cfg with the defaults above (PLACEHOLDER thresholds included);
 * hysteresis_raw = HYSTERESIS_PCT of the dry..wet span. NULL is a no-op. */
void gt_analysis_cfg_default(gt_analysis_cfg *cfg);

/* Start an engine with `cfg` (copied in) that sends alerts to alert_fn.
 * GT_ERR_INVAL, with *analysis untouched, for NULL analysis, cfg or
 * alert_fn, wet <= dry, confirm_readings 0, insufficient_pct over 100, or
 * a 0 period. */
gt_status gt_analysis_init(gt_analysis *analysis, const gt_analysis_cfg *cfg,
                           gt_alert_fn alert_fn, void *alert_ctx);

/* Take the next record in log order. Raises whatever it makes true:
 * offline first (time has moved on), then the end of any UTC day the
 * record has moved past, then the record's own effect. NULL is a no-op. */
void gt_analysis_feed(gt_analysis *analysis, const gt_record *record);

/* The log has ended: judge the open UTC day, with its window ending at
 * end_us. Usually that day is partial, so it only counts in partial_days
 * unless light readings are missing inside it. A second call does
 * nothing. NULL is a no-op. */
void gt_analysis_finish(gt_analysis *analysis);

/* The alert's log name ("soil_dry", "sensor_offline", ...), or NULL for a
 * kind out of range. */
const char *gt_alert_name(gt_alert_kind kind);

#endif
