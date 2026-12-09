#ifndef NOTIFY_MSG_H
#define NOTIFY_MSG_H

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"

/* The notifications the web dashboard shows, and their wording.
 *
 * A gt_notify_msg is one notification: a kind plus the numbers its text
 * needs. It is plain fixed-size data; the text is only written when the
 * page asks for it (gt_notify_msg_format). Every text is plain ASCII and
 * at most GT_NOTIFY_TEXT_MAX characters, so it fits the page's fixed
 * text buffer (GT_WEB_TEXT_MAX). Pure: no clock, no files. */

/* The longest notification text, in characters (NUL not counted). */
#define GT_NOTIFY_TEXT_MAX 160u

typedef enum {
    GT_NOTIFY_SOIL_DRY = 0,       /* value raw, value2 dry threshold */
    GT_NOTIFY_SOIL_DRY_CLEARED,   /* value raw */
    GT_NOTIFY_SOIL_WET,           /* value raw, value2 wet threshold, value3 hours */
    GT_NOTIFY_SOIL_WET_CLEARED,   /* value raw */
    GT_NOTIFY_LOW_LIGHT,          /* value lux-hours, value2 threshold; event_us = day end */
    GT_NOTIFY_WATERED,            /* value after_raw, value2 before_raw, back_in_range */
    GT_NOTIFY_SENSOR_OFFLINE,     /* sensor_id, value minutes without data */
    GT_NOTIFY_SENSOR_ONLINE,      /* sensor_id */
    GT_NOTIFY_KIND_COUNT          /* not a kind: how many there are */
} gt_notify_kind;

typedef struct {
    gt_notify_kind kind;
    uint8_t        sensor_id;     /* GT_SENSOR_LIGHT / GT_SENSOR_SOIL for sensor kinds */
    uint64_t       event_us;      /* when it became true (record time) */
    uint32_t       value;         /* see each kind above */
    uint32_t       value2;
    uint32_t       value3;
    int            back_in_range; /* watered: the dry soil is back in range too */
} gt_notify_msg;

/* Write `msg`'s text into out (out_size bytes, NUL included).
 *   GT_OK         out holds the text, at most GT_NOTIFY_TEXT_MAX characters
 *   GT_ERR_FULL   it doesn't fit out_size (out holds "" then)
 *   GT_ERR_INVAL  NULL msg or out, out_size 0, or an unknown kind or sensor */
gt_status gt_notify_msg_format(const gt_notify_msg *msg, char *out, size_t out_size);

/* The kind's log name ("soil_dry", "watered", ...), or NULL for a kind out
 * of range. */
const char *gt_notify_kind_name(gt_notify_kind kind);

#endif
