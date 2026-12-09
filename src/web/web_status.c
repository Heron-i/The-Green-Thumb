/* The web dashboard's view of the plant (see web_status.h).
 *
 * Purpose: turn the record stream into what the dashboard shows, reusing
 * the analysis engine and watering detector for every judgement, and one
 * wording (gt_notify_msg_format) for every message, so the page and
 * plant_analyze never disagree. This file adds only what a page
 * needs on top: the newest values, per-day light totals, a history ring
 * and the "what is wrong right now" summary. */
#include "web_status.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "light_sensor.h"   /* gt_light_raw_to_lux */

#define MIN_US  (60ull * 1000000u)
#define HOUR_US (60ull * MIN_US)

/* light_verdict values */
#define VERDICT_NONE         0
#define VERDICT_LOW_LIGHT    1
#define VERDICT_INSUFFICIENT 2

#define ZONE_BLOCK_US (15ull * MIN_US)   /* see zone_block in web_status.h */

static const char *const sensor_state_names[] = { "no_data", "online", "stale", "offline" };
static const char *const plant_state_names[] = {
    "unknown", "ok", "needs_water", "overwatered", "low_light", "sensor_problem",
};
static const char *const day_verdict_names[] = {
    "no_data", "in_progress", "enough", "low", "not_enough_readings",
};

const char *gt_web_day_verdict_name(gt_web_day_verdict verdict)
{
    if ((unsigned)verdict >= sizeof day_verdict_names / sizeof day_verdict_names[0]) {
        return "unknown";
    }
    return day_verdict_names[verdict];
}

/* ---- calendar days ----
 * The two conversions are Howard Hinnant's days_from_civil /
 * civil_from_days: the year is shifted to start in March, so the leap
 * day is the last day of a "year" and every month length is a fixed
 * pattern; an "era" is 400 years (146097 days), after which the
 * Gregorian calendar repeats exactly. */

int64_t gt_web_days_from_civil(int year, unsigned month, unsigned mday)
{
    int64_t shifted_year = (int64_t)year - (month <= 2u ? 1 : 0);
    int64_t era = (shifted_year >= 0 ? shifted_year : shifted_year - 399) / 400;
    int64_t year_of_era = shifted_year - era * 400;                       /* 0..399 */
    int64_t month_from_march = month > 2u ? (int64_t)month - 3 : (int64_t)month + 9;  /* 0..11 */
    int64_t day_of_year = (153 * month_from_march + 2) / 5 + (int64_t)mday - 1;      /* 0..365 */
    int64_t day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return era * 146097 + day_of_era - 719468;   /* 719468: days from 0000-03-01 to 1970-01-01 */
}

void gt_web_civil_from_days(int64_t days, int *year_out, unsigned *month_out, unsigned *mday_out)
{
    int64_t shifted = days + 719468;
    int64_t era = (shifted >= 0 ? shifted : shifted - 146096) / 146097;
    int64_t day_of_era = shifted - era * 146097;                          /* 0..146096 */
    int64_t year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524
                           - day_of_era / 146096) / 365;                  /* 0..399 */
    int64_t day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    int64_t month_from_march = (5 * day_of_year + 2) / 153;               /* 0..11 */
    int64_t mday = day_of_year - (153 * month_from_march + 2) / 5 + 1;    /* 1..31 */
    int64_t month = month_from_march < 10 ? month_from_march + 3 : month_from_march - 9;
    int64_t year = year_of_era + era * 400 + (month <= 2 ? 1 : 0);
    if (year_out != NULL) {
        *year_out = (int)year;
    }
    if (month_out != NULL) {
        *month_out = (unsigned)month;
    }
    if (mday_out != NULL) {
        *mday_out = (unsigned)mday;
    }
}

int64_t gt_web_local_day(uint64_t timestamp_us, uint64_t *into_day_us)
{
    time_t seconds = (time_t)(timestamp_us / 1000000u);   /* time_t: seconds since 1970 */
    uint64_t micros = timestamp_us % 1000000u;
    struct tm local;   /* struct tm: a broken-down date and time (year since 1900, month 0-11) */
    int64_t day;
    uint64_t second_of_day;
    if (localtime_r(&seconds, &local) != NULL) {
        day = gt_web_days_from_civil(local.tm_year + 1900, (unsigned)local.tm_mon + 1u,
                                     (unsigned)local.tm_mday);
        second_of_day = (uint64_t)local.tm_hour * 3600u + (uint64_t)local.tm_min * 60u
                        + (uint64_t)(local.tm_sec > 59 ? 59 : local.tm_sec);   /* 60 = leap second */
    } else {
        day = (int64_t)(timestamp_us / GT_ANALYSIS_DAY_US);
        second_of_day = (timestamp_us % GT_ANALYSIS_DAY_US) / 1000000u;
    }
    if (into_day_us != NULL) {
        *into_day_us = second_of_day * 1000000u + micros;
    }
    return day;
}

const char *gt_web_sensor_state_name(gt_web_sensor_state state)
{
    if ((unsigned)state >= sizeof sensor_state_names / sizeof sensor_state_names[0]) {
        return "unknown";
    }
    return sensor_state_names[state];
}

const char *gt_web_plant_state_name(gt_web_plant_state state)
{
    if ((unsigned)state >= sizeof plant_state_names / sizeof plant_state_names[0]) {
        return "unknown";
    }
    return plant_state_names[state];
}

/* ---- events ---- */

/* Fill *event from a notification: its kind name and its text. */
static void event_from_msg(gt_web_event *event, const gt_notify_msg *msg)
{
    const char *kind = gt_notify_kind_name(msg->kind);
    event->kind = kind != NULL ? kind : "unknown";
    event->sensor_id = msg->sensor_id;
    event->event_us = msg->event_us;
    if (gt_notify_msg_format(msg, event->text, sizeof event->text) != GT_OK) {
        event->text[0] = '\0';
    }
}

/* The UTC date (YYYY-MM-DD) of the day that ended at day_end_us. struct tm
 * is the C library's broken-down date (year since 1900, month 0-11). The
 * buffer has room for three full ints, so snprintf can never truncate. */
#define DATE_TEXT_MAX 40
static void day_date(uint64_t day_end_us, char date_out[DATE_TEXT_MAX])
{
    uint64_t day_start_us = day_end_us == 0 ? 0 : (day_end_us - 1u) / GT_ANALYSIS_DAY_US
                                                  * GT_ANALYSIS_DAY_US;
    time_t day_start_s = (time_t)(day_start_us / 1000000u);   /* time_t: seconds since 1970 */
    struct tm date;
    if (gmtime_r(&day_start_s, &date) == NULL) {
        snprintf(date_out, DATE_TEXT_MAX, "an earlier day");
        return;
    }
    snprintf(date_out, DATE_TEXT_MAX, "%04d-%02d-%02d", date.tm_year + 1900, date.tm_mon + 1,
             date.tm_mday);
}

/* The "not enough light readings" event. It has no gt_notify_kind, so
 * its wording lives here. */
static void insufficient_event(gt_web_event *event, uint64_t day_end_us, uint32_t covered_pct)
{
    char date[DATE_TEXT_MAX];
    day_date(day_end_us, date);
    event->kind = "insufficient_data";
    event->sensor_id = GT_SENSOR_LIGHT;
    event->event_us = day_end_us;
    snprintf(event->text, sizeof event->text, "Green Thumb: not enough light readings on %s "
             "(%lu%% of the day covered) to judge its light.", date, (unsigned long)covered_pct);
}

/* Minutes for an offline notification, rounded up and at least 1. */
static uint32_t minutes_up(uint64_t span_us)
{
    uint64_t minutes = (span_us + MIN_US - 1u) / MIN_US;
    return minutes == 0 ? 1u : (uint32_t)minutes;
}

/* Turn an analysis alert into its notification. Returns 0 for the one
 * kind with no gt_notify_kind (insufficient data). */
static int alert_to_msg(const gt_analysis_cfg *cfg, const gt_alert *alert, gt_notify_msg *msg)
{
    memset(msg, 0, sizeof *msg);
    msg->sensor_id = alert->sensor_id;
    msg->event_us = alert->timestamp_us;
    msg->value = alert->value;
    switch (alert->kind) {
    case GT_ALERT_SOIL_DRY:
        msg->kind = GT_NOTIFY_SOIL_DRY;
        msg->value2 = cfg->soil_dry_raw;
        return 1;
    case GT_ALERT_SOIL_DRY_CLEARED:
        msg->kind = GT_NOTIFY_SOIL_DRY_CLEARED;
        return 1;
    case GT_ALERT_OVERWATERED:
        msg->kind = GT_NOTIFY_SOIL_WET;
        msg->value2 = cfg->soil_wet_raw;
        msg->value3 = (uint32_t)(cfg->overwatered_us / HOUR_US);
        return 1;
    case GT_ALERT_OVERWATERED_CLEARED:
        msg->kind = GT_NOTIFY_SOIL_WET_CLEARED;
        return 1;
    case GT_ALERT_LOW_LIGHT:
        msg->kind = GT_NOTIFY_LOW_LIGHT;
        msg->value2 = (uint32_t)cfg->low_light_lux_hours;
        return 1;
    case GT_ALERT_SENSOR_OFFLINE:
        msg->kind = GT_NOTIFY_SENSOR_OFFLINE;
        msg->value = minutes_up(alert->sensor_id == GT_SENSOR_LIGHT ? cfg->light_timeout_us
                                                                    : cfg->soil_timeout_us);
        return 1;
    case GT_ALERT_SENSOR_ONLINE:
        msg->kind = GT_NOTIFY_SENSOR_ONLINE;
        return 1;
    default:
        return 0;
    }
}

/* Put an event in the ring, overwriting the oldest once it is full. */
static gt_web_event *next_event_slot(gt_web_status *status)
{
    gt_web_event *slot = &status->events[status->event_next];
    status->event_next = (status->event_next + 1u) % GT_WEB_EVENTS_MAX;
    if (status->event_count < GT_WEB_EVENTS_MAX) {
        status->event_count++;
    }
    status->events_total++;
    return slot;
}

/* gt_alert_fn: an analysis alert goes into the history. */
static void on_alert(void *ctx, const gt_alert *alert)
{
    gt_web_status *status = ctx;
    if (alert->kind == GT_ALERT_LOW_LIGHT || alert->kind == GT_ALERT_INSUFFICIENT_DATA) {
        status->light_verdict = alert->kind == GT_ALERT_LOW_LIGHT ? VERDICT_LOW_LIGHT
                                                                  : VERDICT_INSUFFICIENT;
        status->light_verdict_us = alert->timestamp_us;
        status->light_verdict_value = alert->value;
    }
    gt_web_event *slot = next_event_slot(status);
    gt_notify_msg msg;
    if (alert_to_msg(&status->analysis.cfg, alert, &msg)) {
        event_from_msg(slot, &msg);
    } else {
        insufficient_event(slot, alert->timestamp_us, alert->value);
    }
}

/* The notification for a detected watering. */
static gt_notify_msg watered_msg(const gt_watered_event *event)
{
    gt_notify_msg msg = { .kind = GT_NOTIFY_WATERED, .sensor_id = GT_SENSOR_SOIL,
                          .event_us = event->start_us, .value = event->after_raw,
                          .value2 = event->before_raw };
    return msg;
}

/* gt_watered_fn: a detected watering goes into the history. */
static void on_watered(void *ctx, const gt_watered_event *event)
{
    gt_web_status *status = ctx;
    status->has_watered = 1;
    status->last_watered = *event;
    gt_notify_msg msg = watered_msg(event);
    event_from_msg(next_event_slot(status), &msg);
}

const gt_web_event *gt_web_status_event(const gt_web_status *status, uint32_t index)
{
    if (status == NULL || index >= status->event_count) {
        return NULL;
    }
    uint32_t slot = (status->event_next + GT_WEB_EVENTS_MAX - 1u - index) % GT_WEB_EVENTS_MAX;
    return &status->events[slot];
}

/* ---- init and feed ---- */

gt_status gt_web_status_init(gt_web_status *status, const gt_analysis_cfg *cfg)
{
    if (status == NULL || cfg == NULL) {
        return GT_ERR_INVAL;
    }
    /* Check both configs on scratch copies first, so a refusal leaves
     * *status untouched. The real init below can then not fail. */
    static gt_analysis scratch_analysis;
    static gt_watering_detector scratch_watering;
    gt_watering_cfg watering_cfg;
    /* How far a watering moves the reading depends on the pot, not the
     * plant: the rise is measured against the calibrated dry..wet span,
     * not the plant's alert lines. */
    gt_watering_cfg_default(&watering_cfg, GT_SOIL_CAL_DRY_RAW, GT_SOIL_CAL_WET_RAW);
    if (gt_analysis_init(&scratch_analysis, cfg, on_alert, status) != GT_OK
        || gt_watering_init(&scratch_watering, &watering_cfg, on_watered, status) != GT_OK) {
        return GT_ERR_INVAL;
    }
    memset(status, 0, sizeof *status);
    gt_analysis_init(&status->analysis, cfg, on_alert, status);
    gt_watering_init(&status->watering, &watering_cfg, on_watered, status);
    return GT_OK;
}

/* Before a record moves the analysis into a later UTC day, keep the open
 * day's light total in the day ring. */
static void keep_finished_day(gt_web_status *status, uint64_t timestamp_us)
{
    const gt_analysis *analysis = &status->analysis;
    if (!analysis->day_open || timestamp_us / GT_ANALYSIS_DAY_US <= analysis->day_index) {
        return;
    }
    gt_web_day *day = &status->days[status->day_next];
    day->day_index = analysis->day_index;
    day->lux_hours = analysis->day_lux_hours;
    uint64_t covered_us = analysis->day_covered_us;
    day->covered_pct = covered_us >= GT_ANALYSIS_DAY_US
                           ? 100u : (uint32_t)(covered_us * 100u / GT_ANALYSIS_DAY_US);
    status->day_next = (status->day_next + 1u) % GT_WEB_DAYS;
    if (status->day_count < GT_WEB_DAYS) {
        status->day_count++;
    }
}

void gt_web_status_set_profile(gt_web_status *status, const gt_plant_profile *profile)
{
    if (status == NULL) {
        return;
    }
    status->has_profile = profile != NULL;
    if (profile != NULL) {
        status->profile = *profile;
    } else {
        memset(&status->profile, 0, sizeof status->profile);
    }
}

/* The local day of a record time, looked up once per 15-minute block. */
static int64_t record_local_day(gt_web_status *status, uint64_t timestamp_us)
{
    uint64_t block = timestamp_us / ZONE_BLOCK_US + 1u;
    if (block != status->zone_block) {
        status->zone_block = block;
        status->zone_day = gt_web_local_day(timestamp_us, NULL);
    }
    return status->zone_day;
}

/* Start a new report day in the ring (overwriting the oldest once full). */
static gt_web_day_totals *push_report_day(gt_web_status *status, int64_t day_number)
{
    gt_web_day_totals *slot = &status->report_days[status->report_next];
    memset(slot, 0, sizeof *slot);
    slot->day_number = day_number;
    slot->soil_min = UINT32_MAX;
    status->report_next = (status->report_next + 1u) % GT_WEB_REPORT_DAYS;
    if (status->report_count < GT_WEB_REPORT_DAYS) {
        status->report_count++;
    }
    return slot;
}

/* The totals for day_number: a later day than any held starts a new one;
 * an earlier one is found in the ring, or NULL if it has rolled out. */
static gt_web_day_totals *report_day_for(gt_web_status *status, int64_t day_number)
{
    if (status->report_count == 0) {
        return push_report_day(status, day_number);
    }
    uint32_t newest = (status->report_next + GT_WEB_REPORT_DAYS - 1u) % GT_WEB_REPORT_DAYS;
    if (day_number > status->report_days[newest].day_number) {
        return push_report_day(status, day_number);
    }
    /* Invariant: none of the `back` newest held days is day_number. */
    for (uint32_t back = 0; back < status->report_count; back++) {
        gt_web_day_totals *day = &status->report_days[(newest + GT_WEB_REPORT_DAYS - back)
                                                      % GT_WEB_REPORT_DAYS];
        if (day->day_number == day_number) {
            return day;
        }
    }
    return NULL;
}

/* Add one DATA reading to its local day's totals. */
static void add_to_report(gt_web_status *status, const gt_record *record)
{
    gt_web_day_totals *day = report_day_for(status, record_local_day(status, record->timestamp_us));
    if (day == NULL) {
        return;   /* older than the report keeps */
    }
    const gt_analysis_cfg *cfg = &status->analysis.cfg;
    if (record->sensor_id == GT_SENSOR_LIGHT) {
        day->lux_hours += gt_light_raw_to_lux(record->value) * ((double)cfg->light_period_us / 3600e6);
        day->light_covered_us += cfg->light_period_us;
        day->light_count++;
        return;
    }
    if (record->value > GT_SOIL_RAW_VALID_MAX) {
        return;   /* not a moisture reading, as in the analysis engine */
    }
    day->soil_count++;
    day->soil_dry += record->value < cfg->soil_dry_raw;
    day->soil_wet += record->value > cfg->soil_wet_raw;
    day->soil_min = record->value < day->soil_min ? record->value : day->soil_min;
    day->soil_max = record->value > day->soil_max ? record->value : day->soil_max;
}

void gt_web_status_feed(gt_web_status *status, const gt_record *record)
{
    if (status == NULL || record == NULL) {
        return;
    }
    status->records++;
    keep_finished_day(status, record->timestamp_us);
    gt_analysis_feed(&status->analysis, record);
    gt_watering_feed(&status->watering, record);
    if (record->type != GT_REC_DATA) {
        return;   /* a GAP is missing readings, never a value */
    }
    gt_web_reading *reading = record->sensor_id == GT_SENSOR_LIGHT ? &status->light
                              : record->sensor_id == GT_SENSOR_SOIL ? &status->soil : NULL;
    if (reading != NULL) {
        reading->has_data = 1;
        reading->raw = record->value;
        reading->last_us = record->timestamp_us;
        add_to_report(status, record);
    }
}

/* ---- snapshot ---- */

/* One sensor's view: no_data, offline (the analysis saw it go quiet),
 * stale (newest reading older than stale_us by wall time) or online. */
static void sensor_view(const gt_web_reading *reading, const gt_analysis_track *track,
                        uint64_t stale_us, uint64_t now_us, gt_web_sensor_view *view)
{
    memset(view, 0, sizeof *view);
    view->has_data = reading->has_data;
    if (!reading->has_data) {
        view->state = GT_WEB_SENSOR_NO_DATA;
        return;
    }
    view->raw = reading->raw;
    view->last_us = reading->last_us;
    view->age_us = now_us > reading->last_us ? now_us - reading->last_us : 0;
    if (track->offline) {
        view->state = GT_WEB_SENSOR_OFFLINE;
    } else if (view->age_us > stale_us) {
        view->state = GT_WEB_SENSOR_STALE;
    } else {
        view->state = GT_WEB_SENSOR_ONLINE;
    }
}

/* The next free slot of the active list, or NULL when it is full. */
static gt_web_event *next_active(gt_web_snapshot *snapshot)
{
    if (snapshot->active_count >= GT_WEB_ACTIVE_MAX) {
        return NULL;
    }
    gt_web_event *slot = &snapshot->active[snapshot->active_count++];
    memset(slot, 0, sizeof *slot);
    return slot;
}

/* A sensor that is not online goes on the active list. */
static void add_sensor_problem(gt_web_snapshot *snapshot, const gt_web_sensor_view *view,
                               uint8_t sensor_id, uint64_t now_us)
{
    if (view->state == GT_WEB_SENSOR_ONLINE) {
        return;
    }
    gt_web_event *slot = next_active(snapshot);
    if (slot == NULL) {
        return;
    }
    if (view->state == GT_WEB_SENSOR_NO_DATA) {
        slot->kind = "sensor_no_data";
        slot->sensor_id = sensor_id;
        slot->event_us = now_us;
        snprintf(slot->text, sizeof slot->text, "Green Thumb: no readings from the %s sensor "
                 "yet. Check its cable.", sensor_id == GT_SENSOR_LIGHT ? "light" : "soil");
        return;
    }
    gt_notify_msg msg = { .kind = GT_NOTIFY_SENSOR_OFFLINE, .sensor_id = sensor_id,
                          .event_us = view->last_us, .value = minutes_up(view->age_us) };
    event_from_msg(slot, &msg);
}

/* Add a soil / light / watering message to the active list. */
static void add_active_msg(gt_web_snapshot *snapshot, const gt_notify_msg *msg)
{
    gt_web_event *slot = next_active(snapshot);
    if (slot != NULL) {
        event_from_msg(slot, msg);
    }
}

/* When the plant is next due for water: the user's every-N-days count,
 * from the newer of the last detected watering and the plant's setup.
 * *base_us_out (if not NULL) gets that start. 0 without a profile. */
static int water_due_at(const gt_web_status *status, uint64_t *due_us_out, uint64_t *base_us_out)
{
    if (!status->has_profile) {
        return 0;
    }
    uint64_t base_us = status->profile.set_us;
    if (status->has_watered && status->last_watered.start_us > base_us) {
        base_us = status->last_watered.start_us;
    }
    *due_us_out = base_us + (uint64_t)status->profile.water_days * GT_ANALYSIS_DAY_US;
    if (base_us_out != NULL) {
        *base_us_out = base_us;
    }
    return 1;
}

/* 1 if the "time to water" reminder holds at now_us: due, and the soil is
 * not too wet (never tell anyone to water a waterlogged plant). */
static int water_due(const gt_web_status *status, uint64_t now_us)
{
    uint64_t due_us = 0;
    return water_due_at(status, &due_us, NULL) && now_us >= due_us
           && !status->analysis.wet_active;
}

/* Add the "time to water" reminder if it holds. Its wording lives here:
 * notify_msg.c doesn't know about the plant profile. */
static void add_water_due(const gt_web_status *status, gt_web_snapshot *snapshot, uint64_t now_us)
{
    uint64_t due_us = 0, base_us = 0;
    if (!water_due(status, now_us) || !water_due_at(status, &due_us, &base_us)) {
        return;
    }
    gt_web_event *slot = next_active(snapshot);
    if (slot == NULL) {
        return;
    }
    char every[24];
    if (status->profile.water_days == 1u) {
        snprintf(every, sizeof every, "every day");
    } else {
        snprintf(every, sizeof every, "every %lu days", (unsigned long)status->profile.water_days);
    }
    slot->kind = "water_due";
    slot->sensor_id = GT_SENSOR_SOIL;
    slot->event_us = due_us;
    snprintf(slot->text, sizeof slot->text, "Green Thumb: time to water %s. It needs water %s "
             "and it has been %lu.", status->profile.name, every,
             (unsigned long)((now_us - base_us) / GT_ANALYSIS_DAY_US));
}

/* The soil, light and watering notifications that hold at now_us, most
 * urgent first (sensor problems are added before this). */
static void add_plant_notifications(const gt_web_status *status, gt_web_snapshot *snapshot,
                                    uint64_t now_us)
{
    const gt_analysis *analysis = &status->analysis;
    const gt_analysis_cfg *cfg = &analysis->cfg;
    if (analysis->dry_active) {
        gt_notify_msg msg = { .kind = GT_NOTIFY_SOIL_DRY, .sensor_id = GT_SENSOR_SOIL,
                              .event_us = status->soil.last_us, .value = status->soil.raw,
                              .value2 = cfg->soil_dry_raw };
        add_active_msg(snapshot, &msg);
    }
    if (analysis->wet_active) {
        gt_notify_msg msg = { .kind = GT_NOTIFY_SOIL_WET, .sensor_id = GT_SENSOR_SOIL,
                              .event_us = status->soil.last_us, .value = status->soil.raw,
                              .value2 = cfg->soil_wet_raw,
                              .value3 = (uint32_t)(cfg->overwatered_us / HOUR_US) };
        add_active_msg(snapshot, &msg);
    }
    add_water_due(status, snapshot, now_us);
    /* A light verdict is news on the day after the one it judged. */
    uint64_t today_start_us = snapshot->today_index * GT_ANALYSIS_DAY_US;
    if (status->light_verdict == VERDICT_LOW_LIGHT && status->light_verdict_us == today_start_us) {
        gt_notify_msg msg = { .kind = GT_NOTIFY_LOW_LIGHT, .sensor_id = GT_SENSOR_LIGHT,
                              .event_us = status->light_verdict_us,
                              .value = status->light_verdict_value,
                              .value2 = (uint32_t)cfg->low_light_lux_hours };
        add_active_msg(snapshot, &msg);
    } else if (status->light_verdict == VERDICT_INSUFFICIENT
               && status->light_verdict_us == today_start_us) {
        gt_web_event *slot = next_active(snapshot);
        if (slot != NULL) {
            insufficient_event(slot, status->light_verdict_us, status->light_verdict_value);
        }
    }
    if (status->has_watered && now_us >= status->last_watered.start_us
        && now_us - status->last_watered.start_us <= GT_WEB_WATERED_SHOW_US) {
        gt_notify_msg msg = watered_msg(&status->last_watered);
        add_active_msg(snapshot, &msg);
    }
}

/* The finished days, oldest first, and today's light so far. */
static void light_days(const gt_web_status *status, gt_web_snapshot *snapshot, uint64_t now_us)
{
    uint32_t oldest = (status->day_next + GT_WEB_DAYS - status->day_count) % GT_WEB_DAYS;
    /* Invariant: days[0..index-1] hold the oldest `index` finished days. */
    for (uint32_t index = 0; index < status->day_count; index++) {
        snapshot->days[index] = status->days[(oldest + index) % GT_WEB_DAYS];
    }
    snapshot->day_count = status->day_count;

    const gt_analysis *analysis = &status->analysis;
    snapshot->today_index = now_us / GT_ANALYSIS_DAY_US;
    if (analysis->day_open && analysis->day_index == snapshot->today_index) {
        snapshot->today_lux_hours = analysis->day_lux_hours;
        uint64_t elapsed_us = now_us - snapshot->today_index * GT_ANALYSIS_DAY_US;
        uint64_t covered_us = analysis->day_covered_us;
        snapshot->today_covered_pct = covered_us >= elapsed_us
                                          ? 100u : (uint32_t)(covered_us * 100u / elapsed_us);
    }
}

/* A share as a whole percent, at most 100; 0 when the whole is 0. */
static uint32_t percent_of(uint64_t part, uint64_t whole)
{
    if (whole == 0) {
        return 0;
    }
    return part >= whole ? 100u : (uint32_t)(part * 100u / whole);
}

/* Judge a finished day's light against the target, as the analysis
 * engine does: too little of the day measured is not a verdict on light. */
static gt_web_day_verdict finished_day_verdict(const gt_web_report_day *day,
                                               const gt_analysis_cfg *cfg)
{
    if (!day->has_light) {
        return GT_WEB_DAY_NO_DATA;
    }
    if (day->covered_pct < 100u - cfg->insufficient_pct) {
        return GT_WEB_DAY_NOT_ENOUGH_READINGS;
    }
    return day->lux_hours < cfg->low_light_lux_hours ? GT_WEB_DAY_LOW : GT_WEB_DAY_ENOUGH;
}

/* The totals held for day_number, or NULL. */
static const gt_web_day_totals *held_day(const gt_web_status *status, int64_t day_number)
{
    /* Invariant: none of the slots before `slot` that are in use hold day_number. */
    for (uint32_t slot = 0; slot < status->report_count; slot++) {
        if (status->report_days[slot].day_number == day_number) {
            return &status->report_days[slot];
        }
    }
    return NULL;
}

/* The 7-day report: the GT_WEB_REPORT_DAYS local days ending with now_us's,
 * oldest first, an empty entry for a day with no readings. */
static void build_report(const gt_web_status *status, gt_web_snapshot *snapshot, uint64_t now_us)
{
    uint64_t into_today_us = 0;
    int64_t today = gt_web_local_day(now_us, &into_today_us);
    const gt_analysis_cfg *cfg = &status->analysis.cfg;
    /* Invariant: report[0..index-1] are filled in. */
    for (uint32_t index = 0; index < GT_WEB_REPORT_DAYS; index++) {
        gt_web_report_day *day = &snapshot->report[index];
        int is_today = index == GT_WEB_REPORT_DAYS - 1u;
        day->day_number = today - (int64_t)(GT_WEB_REPORT_DAYS - 1u - index);
        gt_web_civil_from_days(day->day_number, &day->year, &day->month, &day->mday);
        const gt_web_day_totals *totals = held_day(status, day->day_number);
        if (totals != NULL) {
            day->has_light = totals->light_count > 0;
            day->lux_hours = totals->lux_hours;
            day->covered_pct = percent_of(totals->light_covered_us,
                                          is_today ? into_today_us : GT_ANALYSIS_DAY_US);
            day->soil_count = totals->soil_count;
            if (totals->soil_count > 0) {
                day->soil_min = totals->soil_min;
                day->soil_max = totals->soil_max;
                day->dry_pct = percent_of(totals->soil_dry, totals->soil_count);
                day->wet_pct = percent_of(totals->soil_wet, totals->soil_count);
            }
        }
        day->verdict = is_today ? GT_WEB_DAY_IN_PROGRESS : finished_day_verdict(day, cfg);
    }
}

/* The overall status, in priority order: unknown (no readings at all),
 * sensor problem, needs water (dry soil), overwatered, needs water (the
 * every-N-days reminder), low light, ok. */
static gt_web_plant_state plant_state(const gt_web_status *status, const gt_web_snapshot *snapshot)
{
    if (!snapshot->light.has_data && !snapshot->soil.has_data) {
        return GT_WEB_PLANT_UNKNOWN;
    }
    if (snapshot->light.state != GT_WEB_SENSOR_ONLINE
        || snapshot->soil.state != GT_WEB_SENSOR_ONLINE) {
        return GT_WEB_PLANT_SENSOR_PROBLEM;
    }
    if (status->analysis.dry_active) {
        return GT_WEB_PLANT_NEEDS_WATER;
    }
    if (status->analysis.wet_active) {
        return GT_WEB_PLANT_OVERWATERED;
    }
    if (water_due(status, snapshot->now_us)) {
        return GT_WEB_PLANT_NEEDS_WATER;
    }
    if (status->light_verdict == VERDICT_LOW_LIGHT
        && status->light_verdict_us == snapshot->today_index * GT_ANALYSIS_DAY_US) {
        return GT_WEB_PLANT_LOW_LIGHT;
    }
    return GT_WEB_PLANT_OK;
}

void gt_web_status_snapshot(const gt_web_status *status, uint64_t now_us,
                            gt_web_snapshot *snapshot_out)
{
    if (status == NULL || snapshot_out == NULL) {
        return;
    }
    memset(snapshot_out, 0, sizeof *snapshot_out);
    snapshot_out->now_us = now_us;
    const gt_analysis_cfg *cfg = &status->analysis.cfg;
    snapshot_out->soil_dry_raw = cfg->soil_dry_raw;
    snapshot_out->soil_wet_raw = cfg->soil_wet_raw;
    snapshot_out->low_light_lux_hours = cfg->low_light_lux_hours;

    sensor_view(&status->light, &status->analysis.light, GT_WEB_LIGHT_STALE_US, now_us,
                &snapshot_out->light);
    snapshot_out->light.lux = gt_light_raw_to_lux(snapshot_out->light.raw);
    sensor_view(&status->soil, &status->analysis.soil, GT_WEB_SOIL_STALE_US, now_us,
                &snapshot_out->soil);
    light_days(status, snapshot_out, now_us);

    snapshot_out->plant = plant_state(status, snapshot_out);
    if (snapshot_out->plant != GT_WEB_PLANT_UNKNOWN) {
        add_sensor_problem(snapshot_out, &snapshot_out->light, GT_SENSOR_LIGHT, now_us);
        add_sensor_problem(snapshot_out, &snapshot_out->soil, GT_SENSOR_SOIL, now_us);
    }
    add_plant_notifications(status, snapshot_out, now_us);
    snapshot_out->has_watered = status->has_watered;
    snapshot_out->last_watered_us = status->has_watered ? status->last_watered.start_us : 0;
    snapshot_out->has_profile = status->has_profile;
    snapshot_out->profile = status->profile;
    build_report(status, snapshot_out, now_us);
}
