/* The SMS texts (see notify_msg.h).
 *
 * Purpose: one place for the wording the user reads, so the policy and the
 * outbox only ever handle numbers. Each text is written with snprintf into
 * the caller's buffer and checked against one SMS segment. */
#include "notify_msg.h"

#include <stdio.h>
#include <time.h>

#define DAY_US (86400ull * 1000000u)

static const char *const kind_names[GT_NOTIFY_KIND_COUNT] = {
    "soil_dry", "soil_dry_cleared", "soil_wet", "soil_wet_cleared", "low_light",
    "watered", "sensor_offline", "sensor_online", "no_data", "data_resumed", "test",
};

const char *gt_notify_kind_name(gt_notify_kind kind)
{
    if ((unsigned)kind >= GT_NOTIFY_KIND_COUNT) {
        return NULL;
    }
    return kind_names[kind];
}

/* "soil" / "light" for a real sensor, NULL otherwise. */
static const char *sensor_word(uint8_t sensor_id)
{
    if (sensor_id == GT_SENSOR_SOIL) {
        return "soil";
    }
    if (sensor_id == GT_SENSOR_LIGHT) {
        return "light";
    }
    return NULL;
}

/* Write the UTC date of the day a low_light alert judged into date_out as
 * YYYY-MM-DD. The alert is stamped at the midnight that ends the day, so
 * the day is the one containing event_us - 1. struct tm is the C library's
 * broken-down date (year since 1900, month 0-11, day 1-31). date_out has
 * room for three full ints, so the compiler can see it never truncates;
 * a real date is 10 characters. */
#define DATE_TEXT_MAX 40
static void judged_date(uint64_t event_us, char date_out[DATE_TEXT_MAX])
{
    uint64_t day_start_us = event_us == 0 ? 0 : (event_us - 1u) / DAY_US * DAY_US;
    time_t day_start_s = (time_t)(day_start_us / 1000000u);   /* time_t: seconds since 1970 */
    struct tm date;
    if (gmtime_r(&day_start_s, &date) == NULL) {
        snprintf(date_out, DATE_TEXT_MAX, "an earlier day");
        return;
    }
    snprintf(date_out, DATE_TEXT_MAX, "%04d-%02d-%02d", date.tm_year + 1900, date.tm_mon + 1,
             date.tm_mday);
}

/* snprintf's result says how long the text would have been; 1 if it fit. */
static int fitted(int written, size_t out_size)
{
    return written >= 0 && (size_t)written < out_size && (size_t)written <= GT_NOTIFY_SMS_MAX;
}

gt_status gt_notify_msg_format(const gt_notify_msg *msg, char *out, size_t out_size)
{
    if (msg == NULL || out == NULL || out_size == 0 || (unsigned)msg->kind >= GT_NOTIFY_KIND_COUNT) {
        return GT_ERR_INVAL;
    }
    unsigned long value = msg->value, value2 = msg->value2, value3 = msg->value3;
    const char *sensor = sensor_word(msg->sensor_id);
    char date[DATE_TEXT_MAX];
    int written = -1;
    switch (msg->kind) {
    case GT_NOTIFY_SOIL_DRY:
        written = snprintf(out, out_size, "Green Thumb: the soil is dry (reading %lu, dry below "
                           "%lu). Time to water your plant.", value, value2);
        break;
    case GT_NOTIFY_SOIL_DRY_CLEARED:
        written = snprintf(out, out_size, "Green Thumb: soil moisture is back in the recommended "
                           "range (reading %lu).", value);
        break;
    case GT_NOTIFY_SOIL_WET:
        written = snprintf(out, out_size, "Green Thumb: the soil has stayed too wet for over %lu h "
                           "(reading %lu, wet above %lu). Hold off watering and check the pot "
                           "drains.", value3, value, value2);
        break;
    case GT_NOTIFY_SOIL_WET_CLEARED:
        written = snprintf(out, out_size, "Green Thumb: the soil is no longer too wet (reading "
                           "%lu). Moisture is back in the recommended range.", value);
        break;
    case GT_NOTIFY_LOW_LIGHT:
        judged_date(msg->event_us, date);
        written = snprintf(out, out_size, "Green Thumb: your plant got too little light on %s "
                           "(%lu lux-hours, needs %lu). Try a brighter spot.", date, value, value2);
        break;
    case GT_NOTIFY_WATERED:
        written = snprintf(out, out_size, "Green Thumb: watering detected (moisture %lu -> %lu).%s",
                           value2, value,
                           msg->back_in_range ? " The soil is back in the recommended range." : "");
        break;
    case GT_NOTIFY_SENSOR_OFFLINE:
        if (sensor == NULL) {
            return GT_ERR_INVAL;
        }
        written = snprintf(out, out_size, "Green Thumb: the %s sensor has sent no data for %lu "
                           "min. Check its cable.", sensor, value);
        break;
    case GT_NOTIFY_SENSOR_ONLINE:
        if (sensor == NULL) {
            return GT_ERR_INVAL;
        }
        written = snprintf(out, out_size, "Green Thumb: the %s sensor is sending data again.",
                           sensor);
        break;
    case GT_NOTIFY_NO_DATA:
        written = snprintf(out, out_size, "Green Thumb: no new readings stored for %lu min. The "
                           "monitor may be down; it restarts itself, so check it if this lasts.",
                           value);
        break;
    case GT_NOTIFY_DATA_RESUMED:
        written = snprintf(out, out_size, "Green Thumb: readings are being stored again.");
        break;
    case GT_NOTIFY_TEST:
        written = snprintf(out, out_size, "Green Thumb: test message. Plant alerts by SMS are "
                           "working.");
        break;
    default:
        return GT_ERR_INVAL;
    }
    if (!fitted(written, out_size)) {
        out[0] = '\0';   /* never hand back half a text */
        return GT_ERR_FULL;
    }
    return GT_OK;
}
