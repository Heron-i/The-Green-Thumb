#ifndef NOTIFY_MSG_H
#define NOTIFY_MSG_H

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"

/* The text messages plant_notify sends, and their wording.
 *
 * A gt_notify_msg is what the notification policy decides to send: a kind
 * plus the numbers its text needs. It is plain fixed-size data, so the
 * outbox can save it and the text is only written when it is sent
 * (gt_notify_msg_format). Every text is plain ASCII and at most
 * GT_NOTIFY_SMS_MAX characters, so it fits one SMS segment. Pure: no
 * clock, no files. */

/* One SMS segment of 7-bit characters. */
#define GT_NOTIFY_SMS_MAX 160u

typedef enum {
    GT_NOTIFY_SOIL_DRY = 0,       /* value raw, value2 dry threshold */
    GT_NOTIFY_SOIL_DRY_CLEARED,   /* value raw */
    GT_NOTIFY_SOIL_WET,           /* value raw, value2 wet threshold, value3 hours */
    GT_NOTIFY_SOIL_WET_CLEARED,   /* value raw */
    GT_NOTIFY_LOW_LIGHT,          /* value lux-hours, value2 threshold; event_us = day end */
    GT_NOTIFY_WATERED,            /* value after_raw, value2 before_raw, back_in_range */
    GT_NOTIFY_SENSOR_OFFLINE,     /* sensor_id, value minutes without data */
    GT_NOTIFY_SENSOR_ONLINE,      /* sensor_id */
    GT_NOTIFY_NO_DATA,            /* value minutes without any new record */
    GT_NOTIFY_DATA_RESUMED,
    GT_NOTIFY_TEST,               /* plant_notify -t: proves delivery works */
    GT_NOTIFY_KIND_COUNT          /* not a kind: how many there are */
} gt_notify_kind;

typedef struct {
    gt_notify_kind kind;
    uint8_t        sensor_id;     /* GT_SENSOR_LIGHT / GT_SENSOR_SOIL for sensor kinds */
    uint64_t       event_us;      /* when it became true (record time; wall time for no-data) */
    uint32_t       value;         /* see each kind above */
    uint32_t       value2;
    uint32_t       value3;
    int            back_in_range; /* watered: the dry soil is back in range too */
} gt_notify_msg;

/* Write `msg`'s text into out (out_size bytes, NUL included).
 *   GT_OK         out holds the text, at most GT_NOTIFY_SMS_MAX characters
 *   GT_ERR_FULL   it doesn't fit out_size (out holds "" then)
 *   GT_ERR_INVAL  NULL msg or out, out_size 0, or an unknown kind or sensor */
gt_status gt_notify_msg_format(const gt_notify_msg *msg, char *out, size_t out_size);

/* The kind's log name ("soil_dry", "watered", ...), or NULL for a kind out
 * of range. */
const char *gt_notify_kind_name(gt_notify_kind kind);

#endif
