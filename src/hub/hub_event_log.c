/* The hub's event-to-log-line module (see hub_event_log.h).
 *
 * Purpose: give every hub, sender, timeout and frame event one log line
 * with its key=value facts, so the rx loop (hub_server.c) only decides
 * what happened and calls one function here. The names and levels come
 * from gt_hub_event_describe / gt_hub_sender_event_describe; this file
 * adds the facts. No sockets, no clocks: only config->log is called (and
 * the sender's stats are read for gt_hub_log_sender_report). */
#include "hub_event_log.h"

#include <stdbool.h>
#include <stdio.h>

/* The key=value text for one log line. The array sits inside a struct so a
 * single pointer carries both the buffer and its size (sizeof
 * fields->text), instead of passing a char pointer and a length as two
 * separate parameters. */
typedef struct {
    char text[128];
} event_fields;

/* The name a sensor_id is logged as. A `switch` jumps straight to the
 * `case` matching the value, or to `default` when none matches. */
const char *gt_hub_sensor_name(uint8_t sensor_id)
{
    switch (sensor_id) {
    case GT_SENSOR_LIGHT:
        return "light";
    case GT_SENSOR_SOIL:
        return "soil";
    default:
        return "unknown";
    }
}

/* Fill *fields for one hub event, so each line carries its facts
 * (expected and got counters, the restart's two times, ...). */
static void hub_event_fields(unsigned flag, const gt_hub_result *result, const gt_msg *message,
                             event_fields *fields)
{
    const char *sensor = gt_hub_sensor_name(message->sensor_id);
    unsigned long counter = (unsigned long)message->counter;
    unsigned long expected = (unsigned long)result->expected_counter;
    size_t text_size = sizeof fields->text;
    if (flag == GT_HUB_EV_READING_INVALID) {
        snprintf(fields->text, text_size, "sensor=%s counter=%lu value=%lu", sensor, counter,
                 (unsigned long)message->value);
    } else if (flag == GT_HUB_EV_DUPLICATE || flag == GT_HUB_EV_SEQ_GAP) {
        snprintf(fields->text, text_size, "sensor=%s expected=%lu got=%lu", sensor, expected,
                 counter);
    } else if (flag == GT_HUB_EV_READ_TIME_INVALID) {
        snprintf(fields->text, text_size, "sensor=%s counter=%lu read_ms=%lu", sensor, counter,
                 (unsigned long)message->read_ms);
    } else if (flag == GT_HUB_EV_SENSOR_RESTART) {
        snprintf(fields->text, text_size, "sensor=%s last_seen_us=%llu first_us=%llu", sensor,
                 (unsigned long long)result->last_seen_us,
                 (unsigned long long)result->record.timestamp_us);
    } else {
        snprintf(fields->text, text_size, "sensor=%s", sensor);
    }
}

/* Log every GT_HUB_EV_* bit in result->events, one line each, lowest bit
 * first (see hub_event_log.h). */
void gt_hub_log_hub_events(const gt_hub_serve_ctx *config, const gt_hub_result *result,
                           const gt_msg *message)
{
    /* Invariant: every set bit below `flag` has been logged. */
    for (unsigned flag = 1u; flag != 0u && flag <= result->events; flag <<= 1) {
        if ((result->events & flag) == 0) {
            continue;   /* this event didn't happen */
        }
        gt_hub_event event;
        if (gt_hub_event_describe(flag, &event) != GT_OK) {
            continue;   /* not a known event: nothing to log it as */
        }
        event_fields fields;
        hub_event_fields(flag, result, message, &fields);
        config->log(config->log_ctx, event.level, event.name, fields.text);
    }
}

/* Fill *fields for one sender event, from the sender's stats: seq_resume
 * says where numbering continued (resume_seq, not next_seq, which the same
 * pump may already have moved past), hub_queue_full how many records have
 * been refused, and a bad reply is marked peer=storage to tell it apart
 * from a sensor's bad frame. Returns false for the other events, which
 * carry no fields. */
static bool sender_event_fields(unsigned flag, const gt_hub_send_stats *stats,
                                event_fields *fields)
{
    size_t text_size = sizeof fields->text;
    switch (flag) {
    case GT_HUB_SENDER_EV_RESUMED:
        snprintf(fields->text, text_size, "next_seq=%lu", (unsigned long)stats->resume_seq);
        break;
    case GT_HUB_SENDER_EV_QUEUE_FULL:
        snprintf(fields->text, text_size, "refused=%lu", (unsigned long)stats->refused);
        break;
    case GT_HUB_SENDER_EV_BAD_REPLY:
        snprintf(fields->text, text_size, "peer=storage");
        break;
    default:
        return false;
    }
    return true;
}

/* Log every GT_HUB_SENDER_EV_* bit in `events`, one line each, with the
 * fields sender_event_fields gives it (or none). */
void gt_hub_log_sender_events(const gt_hub_serve_ctx *config, unsigned events,
                              const gt_hub_send_stats *stats)
{
    /* Invariant: every set bit below `flag` has been logged. */
    for (unsigned flag = 1u; flag != 0u && flag <= events; flag <<= 1) {
        if ((events & flag) == 0) {
            continue;   /* this event didn't happen */
        }
        gt_hub_event event;
        if (gt_hub_sender_event_describe(flag, &event) != GT_OK) {
            continue;   /* not a known event: nothing to log it as */
        }
        event_fields fields;
        bool has_fields = sender_event_fields(flag, stats, &fields);
        config->log(config->log_ctx, event.level, event.name, has_fields ? fields.text : NULL);
    }
}

/* Log the sender's events with the stats it holds right now. */
void gt_hub_log_sender_report(const gt_hub_serve_ctx *config, unsigned events)
{
    gt_hub_send_stats stats;
    gt_hub_sender_stats(config->sender, &stats);
    gt_hub_log_sender_events(config, events, &stats);
}

/* Log one sensor_duplicate_client line per older connection marked. */
void gt_hub_log_duplicate_clients(const gt_hub_serve_ctx *config, uint8_t sensor_id,
                                  size_t marked_count)
{
    event_fields fields;
    snprintf(fields.text, sizeof fields.text, "sensor=%s", gt_hub_sensor_name(sensor_id));
    for (size_t logged_count = 0; logged_count < marked_count; logged_count++) {
        config->log(config->log_ctx, GT_LOG_WARN, "sensor_duplicate_client", fields.text);
    }
}

/* Log one sensor_timeout line per sensor bit set in timed_out. Logs
 * nothing if the event can't be described, rather than using an unset
 * name and level. */
void gt_hub_log_timeouts(const gt_hub_serve_ctx *config, unsigned timed_out)
{
    gt_hub_event timeout_event;
    if (timed_out == 0 || gt_hub_event_describe(GT_HUB_EV_TIMEOUT, &timeout_event) != GT_OK) {
        return;
    }
    /* Invariant: every timed-out sensor before sensor_id has been logged. */
    for (uint8_t sensor_id = GT_SENSOR_LIGHT; sensor_id <= GT_SENSOR_SOIL; sensor_id++) {
        if (timed_out & (1u << sensor_id)) {
            event_fields fields;
            snprintf(fields.text, sizeof fields.text, "sensor=%s", gt_hub_sensor_name(sensor_id));
            config->log(config->log_ctx, timeout_event.level, timeout_event.name, fields.text);
        }
    }
}

/* Log why a sensor's frame was not decoded: a hang-up (GT_ERR_IO) is a
 * normal goodbye at INFO, anything else a malformed frame at WARN. */
void gt_hub_log_frame_error(const gt_hub_serve_ctx *config, uint8_t sensor_id,
                            gt_status decode_status, long received_len)
{
    event_fields fields;
    snprintf(fields.text, sizeof fields.text, "sensor=%s len=%ld", gt_hub_sensor_name(sensor_id),
             received_len);
    if (decode_status == GT_ERR_IO) {
        config->log(config->log_ctx, GT_LOG_INFO, "sensor_disconnected", fields.text);
    } else {
        config->log(config->log_ctx, GT_LOG_WARN, "ipc_bad_message", fields.text);
    }
}
