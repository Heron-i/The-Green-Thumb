/* Supervisor event -> log line wording (step E8; supervisor.h, "Event ->
 * log line").
 *
 * Purpose: decide, in one tested place, how each gt_sup_event reads in
 * the log: its name, its level and its key=value fields. supervisor_main
 * only passes the results to gt_log_format and prints. The soak report and
 * the fault-isolation tests (SoakTargets.md C4) search for exactly these
 * names and keys, so they are pinned by tests/supervisor/test_sup_log.c. Pure string
 * building: no I/O.
 *
 * Each line is one gt_log_format line, component "supervisor":
 *   kind          event name          level  fields
 *   START         child_start         INFO   child=hub pid=1001
 *   SPAWN_ERROR   child_start_failed  WARN   child=hub reason=spawn retry_in_ms=V
 *   START_FAILED  child_start_failed  WARN   child=hub pid=N
 *                 (follows that child's EXIT line, which has the code)
 *   EXIT          child_exit          WARN   child=hub pid=N code=C signal=S
 *                                            cause=crash|supervisor|external
 *                                            restart_in_ms=V
 *                 (during shutdown:   INFO   ... cause=shutdown restart_in_ms=0)
 *   TIMEOUT       heartbeat_timeout   WARN   child=hub pid=N progress=V
 *   STALLED       heartbeat_stalled   WARN   child=storage pid=N stall_ms=V
 *   DEGRADED      child_degraded      ERROR  child=hub failures=V
 *   UNKILLABLE    child_unkillable    ERROR  child=hub pid=N since_kill_ms=V
 *   STOP          child_stop          INFO   child=soil pid=N
 *   KILL_FORCED   child_kill_forced   WARN   child=soil pid=N since_term_ms=V
 *   READY         child_ready         INFO   child=hub pid=N since_start_ms=V
 *                 (from gt_sup_take_ready: first beat, V = ms after the fork)
 *
 * EXIT's cause: an EXIT with value 0 happened during shutdown (no restart
 * is ever 0 ms away otherwise), so "shutdown"; else "supervisor" if it
 * sent the SIGKILL; else "external" for a signal 9 it didn't send (the
 * OOM killer, or kill -9 by hand); else "crash". A shutdown exit is INFO,
 * so a clean end of a soak logs no WARN child_exit. */
#include "supervisor.h"

#include <stdio.h>
#include <string.h>

/* Log name for each event kind, indexed by the kind's number. The
 * `[GT_SUP_EV_START] = ...` form (a "designated initializer") puts each
 * string at that index; index 0 has no entry, so C fills it with NULL.
 * `const char *const`: neither the strings nor the table can change. */
static const char *const EVENT_NAMES[] = {
    [GT_SUP_EV_START]        = "child_start",
    [GT_SUP_EV_SPAWN_ERROR]  = "child_start_failed",
    [GT_SUP_EV_EXIT]         = "child_exit",
    [GT_SUP_EV_START_FAILED] = "child_start_failed",
    [GT_SUP_EV_TIMEOUT]      = "heartbeat_timeout",
    [GT_SUP_EV_STALLED]      = "heartbeat_stalled",
    [GT_SUP_EV_DEGRADED]     = "child_degraded",
    [GT_SUP_EV_UNKILLABLE]   = "child_unkillable",
    [GT_SUP_EV_STOP]         = "child_stop",
    [GT_SUP_EV_KILL_FORCED]  = "child_kill_forced",
    [GT_SUP_EV_READY]        = "child_ready",
};

/* How many entries EVENT_NAMES has: the table's total size divided by
 * the size of one entry. */
#define EVENT_NAME_COUNT (sizeof EVENT_NAMES / sizeof EVENT_NAMES[0])

/* The event's log name (supervisor.h). A kind past the end of the table,
 * or one with no entry (like 0), is "unknown_event", never NULL. */
const char *gt_sup_event_name(gt_sup_event_kind kind)
{
    const char *name = NULL;
    /* Cast to unsigned: a negative kind becomes a huge number, so it fails
     * this check too instead of indexing before the table. */
    if ((unsigned)kind < EVENT_NAME_COUNT) {
        name = EVENT_NAMES[kind];
    }
    return name != NULL ? name : "unknown_event";
}

/* The child's name for log lines (supervisor.h). */
const char *gt_sup_child_name(uint8_t child_id)
{
    switch (child_id) {
    case GT_CHILD_STORAGE: return "storage";
    case GT_CHILD_HUB:     return "hub";
    case GT_CHILD_LIGHT:   return "light";
    case GT_CHILD_SOIL:    return "soil";
    case GT_CHILD_NOTIFY:  return "notify";
    case GT_CHILD_WEB:     return "web";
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
    case GT_SUP_EV_READY:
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
    case GT_SUP_EV_READY:
        length = snprintf(fields, sizeof fields, "child=%s pid=%lu since_start_ms=%lu",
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
