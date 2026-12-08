/* The web dashboard's view of the plant (see web_status.h).
 *
 * Purpose: turn the record stream into what the dashboard shows, reusing
 * the analysis engine and watering detector for every judgement, and the
 * SMS wording (gt_notify_msg_format) for every message, so the page, the
 * texts and plant_analyze never disagree. This file adds only what a page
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

static const char *const sensor_state_names[] = { "no_data", "online", "stale", "offline" };
static const char *const plant_state_names[] = {
    "unknown", "ok", "needs_water", "overwatered", "low_light", "sensor_problem",
};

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

/* Fill *event from an SMS message: its kind name and its SMS text. */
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

/* The "not enough light readings" event. SMS never sends this one
 * (notify_policy: not_texted), so its wording lives here. */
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

/* Minutes for an offline text, rounded up and at least 1. */
static uint32_t minutes_up(uint64_t span_us)
{
    uint64_t minutes = (span_us + MIN_US - 1u) / MIN_US;
    return minutes == 0 ? 1u : (uint32_t)minutes;
}

/* Turn an analysis alert into the SMS message it would send. Returns 0 for
 * the one kind with no SMS message (insufficient data). */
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

/* The SMS message for a detected watering. */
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
    gt_watering_cfg_default(&watering_cfg, cfg->soil_dry_raw, cfg->soil_wet_raw);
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

/* The overall status, in priority order (web_status.h). */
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
}
