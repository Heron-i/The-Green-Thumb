/* Supervisor event -> log line wording (step E8; supervisor.h, "Event ->
 * log line").
 *
 * Purpose: decide, in one tested place, how each gt_sup_event reads in
 * the log: its name, its level and its key=value fields. supervisor_main
 * only passes the results to gt_log_format and prints. The soak report and
 * the fault-isolation tests (SoakTargets.md C4) search for exactly these
 * names and keys, so they are pinned by tests/supervisor/test_sup_log.c. Pure string
 * building: no I/O. */
#include "supervisor.h"

#include <stdio.h>
#include <string.h>

/* The event's log name (supervisor.h). A `switch` picks one `case` by the
 * value of `kind`; any kind not listed falls to `default`. */
const char *gt_sup_event_name(gt_sup_event_kind kind)
{
    switch (kind) {
    case GT_SUP_EV_START:        return "child_start";
    case GT_SUP_EV_SPAWN_ERROR:  return "child_start_failed";
    case GT_SUP_EV_EXIT:         return "child_exit";
    case GT_SUP_EV_START_FAILED: return "child_start_failed";
    case GT_SUP_EV_TIMEOUT:      return "heartbeat_timeout";
    case GT_SUP_EV_STALLED:      return "heartbeat_stalled";
    case GT_SUP_EV_DEGRADED:     return "child_degraded";
    case GT_SUP_EV_UNKILLABLE:   return "child_unkillable";
    case GT_SUP_EV_STOP:         return "child_stop";
    case GT_SUP_EV_KILL_FORCED:  return "child_kill_forced";
    default:                     return "unknown_event";
    }
}

/* The child's name for log lines (supervisor.h). */
const char *gt_sup_child_name(uint8_t child_id)
{
    switch (child_id) {
    case GT_CHILD_STORAGE: return "storage";
    case GT_CHILD_HUB:     return "hub";
    case GT_CHILD_LIGHT:   return "light";
    case GT_CHILD_SOIL:    return "soil";
    default:               return "unknown";
    }
}

/* Why an EXIT happened, in the order supervisor.h gives: value 0 means
 * it came during shutdown (a real restart is never 0 ms away), then a
 * SIGKILL the supervisor sent, then a SIGKILL from anyone else, and any
 * other exit is a crash. 9 is SIGKILL's number on Linux. */
static const char *exit_cause(const gt_sup_event *event)
{
    if (event->value == 0) {
        return "shutdown";
    }
    if (event->killed_by_supervisor) {
        return "supervisor";
    }
    if (event->signal_number == 9) {
        return "external";
    }
    return "crash";
}

/* The event's log level (supervisor.h). */
gt_log_level gt_sup_event_level(const gt_sup_event *event)
{
    if (event == NULL) {
        return GT_LOG_ERROR;
    }
    switch (event->kind) {
    case GT_SUP_EV_START:
    case GT_SUP_EV_STOP:
        return GT_LOG_INFO;
    case GT_SUP_EV_EXIT:
        return event->value == 0 ? GT_LOG_INFO : GT_LOG_WARN;   /* shutdown : failure */
    case GT_SUP_EV_DEGRADED:
    case GT_SUP_EV_UNKILLABLE:
        return GT_LOG_ERROR;
    default:
        return GT_LOG_WARN;   /* the failures the supervisor handles itself */
    }
}

/* Room for any event's fields: the longest, an EXIT, is about 90 bytes. */
#define EVENT_FIELDS_MAX 160

/* Write the event's fields (supervisor.h). They are built in a local
 * buffer first and copied out only if they fit whole, so the caller's
 * buffer is either the full line or untouched. snprintf returns how long
 * the text would have been with unlimited room, which is how a line that
 * didn't fit is spotted. */
gt_status gt_sup_event_fields(const gt_sup_event *event, char *buffer, size_t buffer_size)
{
    if (event == NULL || buffer == NULL || buffer_size == 0) {
        return GT_ERR_INVAL;
    }
    char fields[EVENT_FIELDS_MAX];
    const char *child = gt_sup_child_name(event->child_id);
    unsigned long pid = (unsigned long)event->pid;
    unsigned long value = (unsigned long)event->value;
    int length;

    switch (event->kind) {
    case GT_SUP_EV_EXIT:
        length = snprintf(fields, sizeof fields,
                          "child=%s pid=%lu code=%d signal=%d cause=%s restart_in_ms=%lu",
                          child, pid, event->exit_code, event->signal_number,
                          exit_cause(event), value);
        break;
    case GT_SUP_EV_SPAWN_ERROR:
        length = snprintf(fields, sizeof fields, "child=%s reason=spawn retry_in_ms=%lu",
                          child, value);
        break;
    case GT_SUP_EV_TIMEOUT:
        length = snprintf(fields, sizeof fields, "child=%s pid=%lu progress=%lu",
                          child, pid, value);
        break;
    case GT_SUP_EV_STALLED:
        length = snprintf(fields, sizeof fields, "child=%s pid=%lu stall_ms=%lu",
                          child, pid, value);
        break;
    case GT_SUP_EV_DEGRADED:
        length = snprintf(fields, sizeof fields, "child=%s failures=%lu", child, value);
        break;
    case GT_SUP_EV_UNKILLABLE:
        length = snprintf(fields, sizeof fields, "child=%s pid=%lu since_kill_ms=%lu",
                          child, pid, value);
        break;
    case GT_SUP_EV_KILL_FORCED:
        length = snprintf(fields, sizeof fields, "child=%s pid=%lu since_term_ms=%lu",
                          child, pid, value);
        break;
    default:   /* START, START_FAILED, STOP: just who */
        length = snprintf(fields, sizeof fields, "child=%s pid=%lu", child, pid);
        break;
    }

    /* length + 1 for the '\0' that ends the text. */
    if (length < 0 || (size_t)length + 1 > buffer_size || (size_t)length >= sizeof fields) {
        return GT_ERR_INVAL;
    }
    memcpy(buffer, fields, (size_t)length + 1);
    return GT_OK;
}
