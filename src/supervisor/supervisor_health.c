/* Supervisor health checks: phase 2 of gt_sup_step (Mechanism E step
 * E4b; Sensor-Pipeline.md -> "Mechanism E: supervisor").
 *
 * Purpose: SIGKILL any running child whose heartbeat watch says it is
 * hung (TIMEOUT or STALLED), keep reporting a killed child that never
 * exits (UNKILLABLE), and clear the failure count of a child that has
 * stayed healthy. The two kill helpers here are also used by the
 * shutdown code. Signals go out only through the gt_sup_proc_ops seam,
 * so this runs under make test. */
#include "supervisor.h"
#include "supervisor_internal.h"

#include <signal.h>
#include <stddef.h>

/* Report UNKILLABLE for a child already sent SIGKILL but not yet reaped,
 * once every GT_SUP_UNKILLABLE_REPORT_MS (supervisor_internal.h). The
 * event's value is the time since the SIGKILL. Does nothing before the
 * next report is due. The caller has checked there is one free slot. */
void gt_sup_report_unkillable(gt_sup_child *child, uint8_t child_id, uint64_t now_ms,
                              gt_sup_event events[], size_t *event_count)
{
    if (now_ms < child->next_unkillable_report_ms) {
        return;
    }
    gt_sup_event *unkillable_event =
        gt_sup_next_event(events, event_count, GT_SUP_EV_UNKILLABLE, child_id);
    unkillable_event->pid = child->watch.pid;
    unkillable_event->value = (uint32_t)(now_ms - child->kill_sent_ms);
    child->next_unkillable_report_ms += GT_SUP_UNKILLABLE_REPORT_MS;
}

/* SIGKILL a running child and remember it (supervisor_internal.h). The
 * child keeps its pid until it is reaped, and its first UNKILLABLE report
 * is due GT_SUP_UNKILLABLE_REPORT_MS from now. Reports nothing: the
 * caller adds the event that says why. */
void gt_sup_send_sigkill(gt_supervisor *supervisor, gt_sup_child *child, uint64_t now_ms)
{
    supervisor->ops->kill(supervisor->ctx, child->watch.pid, SIGKILL);
    child->kill_sent = 1;
    child->kill_sent_ms = now_ms;
    child->next_unkillable_report_ms = now_ms + GT_SUP_UNKILLABLE_REPORT_MS;
}

/* A running child's watch says it is hung (TIMEOUT or STALLED): SIGKILL it
 * once and add the event that says why. A TIMEOUT event carries the last
 * progress count; a STALLED one carries how long it has been stalled. The
 * caller has checked there is one free slot. */
static void kill_hung_child(gt_supervisor *supervisor, gt_sup_child *child, uint8_t child_id,
                            gt_sup_verdict verdict, uint64_t now_ms, gt_sup_event events[],
                            size_t *event_count)
{
    gt_sup_send_sigkill(supervisor, child, now_ms);

    gt_sup_event_kind hang_kind =
        verdict == GT_SUP_TIMEOUT ? GT_SUP_EV_TIMEOUT : GT_SUP_EV_STALLED;
    gt_sup_event *hang_event = gt_sup_next_event(events, event_count, hang_kind, child_id);
    hang_event->pid = child->watch.pid;
    hang_event->value = verdict == GT_SUP_TIMEOUT ? child->watch.progress
                                                  : child->watch.stall_ms;
}

/* A healthy child that has beaten and stayed up for
 * GT_SUP_HEALTHY_RESET_MS has ended its run of failures: the count goes
 * back to 0, so its next crash restarts with the shortest backoff. */
static void reset_failures_if_healthy(gt_sup_child *child, uint64_t now_ms)
{
    uint64_t run_length_ms = gt_sup_elapsed_ms(now_ms, child->last_fork_ms);
    if (child->failures > 0 && child->watch.has_beaten
        && run_length_ms >= GT_SUP_HEALTHY_RESET_MS) {
        child->failures = 0;
    }
}

/* One running child's health check: already killed, hung, or healthy (see
 * gt_sup_check_health below). When the events array is full, a child that
 * needs an event is left alone until the next pass. */
static void check_child(gt_supervisor *supervisor, gt_sup_child *child, uint8_t child_id,
                        uint64_t now_ms, gt_sup_event events[], size_t event_capacity,
                        size_t *event_count)
{
    int has_free_slot = *event_count < event_capacity;

    if (child->kill_sent) {
        if (has_free_slot) {
            gt_sup_report_unkillable(child, child_id, now_ms, events, event_count);
        }
        return;
    }

    gt_sup_verdict verdict = gt_sup_watch_check(&child->watch, now_ms);
    if (verdict == GT_SUP_TIMEOUT || verdict == GT_SUP_STALLED) {
        if (has_free_slot) {
            kill_hung_child(supervisor, child, child_id, verdict, now_ms, events, event_count);
        }
        return;
    }

    reset_failures_if_healthy(child, now_ms);
}

/* Phase 2 (supervisor_internal.h): look at every running child once.
 *   - Already SIGKILLed and not yet reaped: report UNKILLABLE every
 *     GT_SUP_UNKILLABLE_REPORT_MS, and never kill it twice.
 *   - TIMEOUT or STALLED: SIGKILL it once and report why. It keeps its
 *     pid until reaped, so no replacement starts before then.
 *   - Healthy, has beaten, and up for GT_SUP_HEALTHY_RESET_MS: its run
 *     of failures is over, so the count goes back to 0.
 * A child that needs an event when the array is full is simply looked at
 * again on the next pass. */
void gt_sup_check_health(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event events[],
                         size_t event_capacity, size_t *event_count)
{
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv == NULL || child->watch.pid == 0) {
            continue;   /* not registered, or not running */
        }
        check_child(supervisor, child, child_id, now_ms, events, event_capacity, event_count);
    }
}
