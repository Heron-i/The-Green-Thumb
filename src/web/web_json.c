/* The dashboard's JSON writer (see web_json.h).
 *
 * Purpose: one place that knows the field names web/app.js reads. Text is
 * built with snprintf into the caller's buffer through a small "json_buf"
 * that remembers if anything didn't fit, so each writer is a straight list
 * of fields and the size check happens once at the end. */
#include "web_json.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* An output buffer being filled. `full` sticks once anything didn't fit. */
typedef struct {
    char  *out;
    size_t size;
    size_t len;
    int    full;
} json_buf;

/* Append printf-style text. vsnprintf never writes past out + size, and
 * its result (the length it wanted) tells us if it was cut short.
 * va_list is C's handle on a function's "..." arguments. */
__attribute__((format(printf, 2, 3)))
static void put(json_buf *buf, const char *format, ...)
{
    if (buf->full) {
        return;
    }
    size_t room = buf->size - buf->len;
    va_list args;
    va_start(args, format);
    int wanted = vsnprintf(buf->out + buf->len, room, format, args);
    va_end(args);
    if (wanted < 0 || (size_t)wanted >= room) {
        buf->full = 1;
        return;
    }
    buf->len += (size_t)wanted;
}

/* Append `text` as a JSON string, quotes included. */
static void put_string(json_buf *buf, const char *text)
{
    put(buf, "\"");
    /* Invariant: every character before `cursor` has been written escaped. */
    for (const unsigned char *cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
        if (*cursor == '"' || *cursor == '\\') {
            put(buf, "\\%c", *cursor);
        } else if (*cursor < 0x20u) {
            put(buf, "\\u%04x", (unsigned)*cursor);
        } else {
            put(buf, "%c", *cursor);
        }
    }
    put(buf, "\"");
}

/* GT_OK with the length, or GT_ERR_FULL with out emptied. */
static gt_status finish(json_buf *buf, size_t *len_out)
{
    if (buf->full) {
        buf->out[0] = '\0';
        return GT_ERR_FULL;
    }
    *len_out = buf->len;
    return GT_OK;
}

static const char *sensor_name(uint8_t sensor_id)
{
    if (sensor_id == GT_SENSOR_LIGHT) {
        return "light";
    }
    return sensor_id == GT_SENSOR_SOIL ? "soil" : "all";
}

static unsigned long long to_ms(uint64_t time_us)
{
    return (unsigned long long)(time_us / 1000u);
}

/* One event object: kind, sensor, time and text. */
static void put_event(json_buf *buf, const gt_web_event *event)
{
    put(buf, "{\"kind\":");
    put_string(buf, event->kind);
    put(buf, ",\"sensor\":\"%s\",\"time_ms\":%llu,\"text\":", sensor_name(event->sensor_id),
        to_ms(event->event_us));
    put_string(buf, event->text);
    put(buf, "}");
}

/* raw, (lux,) last_ms and age_s of a sensor, or nulls with no data. */
static void put_reading(json_buf *buf, const gt_web_sensor_view *view, int with_lux)
{
    if (!view->has_data) {
        put(buf, "\"raw\":null,%s\"last_ms\":null,\"age_s\":null", with_lux ? "\"lux\":null," : "");
        return;
    }
    put(buf, "\"raw\":%lu,", (unsigned long)view->raw);
    if (with_lux) {
        put(buf, "\"lux\":%.1f,", view->lux);
    }
    put(buf, "\"last_ms\":%llu,\"age_s\":%llu", to_ms(view->last_us),
        (unsigned long long)(view->age_us / 1000000u));
}

gt_status gt_web_json_string(const char *text, char *out, size_t out_size, size_t *len_out)
{
    if (text == NULL || out == NULL || out_size == 0 || len_out == NULL) {
        return GT_ERR_INVAL;
    }
    json_buf buf = { .out = out, .size = out_size };
    put_string(&buf, text);
    return finish(&buf, len_out);
}

gt_status gt_web_json_status(const gt_web_snapshot *snapshot, char *out, size_t out_size,
                             size_t *len_out)
{
    if (snapshot == NULL || out == NULL || out_size == 0 || len_out == NULL) {
        return GT_ERR_INVAL;
    }
    json_buf buf = { .out = out, .size = out_size };
    put(&buf, "{\"api\":%d,\"now_ms\":%llu,\"plant\":\"%s\",", GT_WEB_JSON_API,
        to_ms(snapshot->now_us), gt_web_plant_state_name(snapshot->plant));

    put(&buf, "\"soil\":{\"state\":\"%s\",", gt_web_sensor_state_name(snapshot->soil.state));
    put_reading(&buf, &snapshot->soil, 0);
    put(&buf, ",\"dry_raw\":%lu,\"wet_raw\":%lu},", (unsigned long)snapshot->soil_dry_raw,
        (unsigned long)snapshot->soil_wet_raw);

    put(&buf, "\"light\":{\"state\":\"%s\",", gt_web_sensor_state_name(snapshot->light.state));
    put_reading(&buf, &snapshot->light, 1);
    put(&buf, "},");

    put(&buf, "\"sunlight\":{\"today_lux_hours\":%.1f,\"today_covered_pct\":%lu,"
        "\"target_lux_hours\":%.0f,\"days\":[", snapshot->today_lux_hours,
        (unsigned long)snapshot->today_covered_pct, snapshot->low_light_lux_hours);
    /* Invariant: days 0..index-1 have been written, comma-separated. */
    for (uint32_t index = 0; index < snapshot->day_count && index < GT_WEB_DAYS; index++) {
        const gt_web_day *day = &snapshot->days[index];
        put(&buf, "%s{\"date_ms\":%llu,\"lux_hours\":%.1f,\"covered_pct\":%lu}",
            index == 0 ? "" : ",", (unsigned long long)day->day_index * 86400000ull,
            day->lux_hours, (unsigned long)day->covered_pct);
    }
    put(&buf, "]},\"active\":[");
    /* Invariant: active events 0..index-1 have been written, comma-separated. */
    for (uint32_t index = 0; index < snapshot->active_count && index < GT_WEB_ACTIVE_MAX; index++) {
        put(&buf, "%s", index == 0 ? "" : ",");
        put_event(&buf, &snapshot->active[index]);
    }
    put(&buf, "],\"watered_ms\":%llu}", to_ms(snapshot->last_watered_us));
    return finish(&buf, len_out);
}

/* One report day: its date, verdict, light and soil (null when none). */
static void put_report_day(json_buf *buf, const gt_web_report_day *day)
{
    put(buf, "{\"date\":\"%04d-%02u-%02u\",\"verdict\":\"%s\",\"light\":", day->year, day->month,
        day->mday, gt_web_day_verdict_name(day->verdict));
    if (day->has_light) {
        put(buf, "{\"lux_hours\":%.1f,\"covered_pct\":%lu}", day->lux_hours,
            (unsigned long)day->covered_pct);
    } else {
        put(buf, "null");
    }
    put(buf, ",\"soil\":");
    if (day->soil_count > 0) {
        put(buf, "{\"count\":%lu,\"min\":%lu,\"max\":%lu,\"dry_pct\":%lu,\"wet_pct\":%lu}",
            (unsigned long)day->soil_count, (unsigned long)day->soil_min,
            (unsigned long)day->soil_max, (unsigned long)day->dry_pct,
            (unsigned long)day->wet_pct);
    } else {
        put(buf, "null");
    }
    put(buf, "}");
}

gt_status gt_web_json_plant(const gt_web_snapshot *snapshot, char *out, size_t out_size,
                            size_t *len_out)
{
    if (snapshot == NULL || out == NULL || out_size == 0 || len_out == NULL) {
        return GT_ERR_INVAL;
    }
    json_buf buf = { .out = out, .size = out_size };
    put(&buf, "{\"api\":%d,\"profile\":", GT_WEB_JSON_API);
    if (snapshot->has_profile) {
        const gt_plant_profile *profile = &snapshot->profile;
        const char *light = gt_plant_light_name(profile->light);
        put(&buf, "{\"name\":");
        put_string(&buf, profile->name);
        put(&buf, ",\"water_days\":%lu,\"light\":\"%s\",\"set_ms\":%llu}",
            (unsigned long)profile->water_days, light != NULL ? light : "indirect",
            to_ms(profile->set_us));
    } else {
        put(&buf, "null");
    }
    put(&buf, ",\"target_lux_hours\":%.0f,\"dry_raw\":%lu,\"wet_raw\":%lu,\"report\":[",
        snapshot->low_light_lux_hours, (unsigned long)snapshot->soil_dry_raw,
        (unsigned long)snapshot->soil_wet_raw);
    /* Invariant: report days 0..index-1 have been written, comma-separated. */
    for (uint32_t index = 0; index < GT_WEB_REPORT_DAYS; index++) {
        put(&buf, "%s", index == 0 ? "" : ",");
        put_report_day(&buf, &snapshot->report[index]);
    }
    put(&buf, "]}");
    return finish(&buf, len_out);
}

gt_status gt_web_json_history(const gt_web_status *status, char *out, size_t out_size,
                              size_t *len_out)
{
    if (status == NULL || out == NULL || out_size == 0 || len_out == NULL) {
        return GT_ERR_INVAL;
    }
    json_buf buf = { .out = out, .size = out_size };
    put(&buf, "{\"api\":%d,\"total\":%llu,\"events\":[", GT_WEB_JSON_API,
        (unsigned long long)status->events_total);
    const gt_web_event *event;
    /* Invariant: events 0..index-1 (newest first) have been written. */
    for (uint32_t index = 0; (event = gt_web_status_event(status, index)) != NULL; index++) {
        put(&buf, "%s", index == 0 ? "" : ",");
        put_event(&buf, event);
    }
    put(&buf, "]}");
    return finish(&buf, len_out);
}
