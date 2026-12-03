/* Supervisor shutdown (Mechanism E step E4c; Sensor-Pipeline.md ->
 * "Mechanism E: supervisor").
 *
 * Purpose: once gt_sup_begin_shutdown is called, stop the children one
 * at a time in reverse start order (soil, light, hub, storage), first
 * with SIGTERM, then with SIGKILL if a child outlives its grace period,
 * and say when they have all gone. gt_sup_step calls stop_next_child in
 * place of the health checks and starts. Signals go out only through the
 * gt_sup_proc_ops seam, so this runs under make test. */
#include "supervisor.h"
#include "supervisor_internal.h"

#include <signal.h>
#include <stddef.h>

/* Shutdown phase (supervisor_internal.h), instead of health checks and
 * starts: find the first child, in reverse start order, that is still
 * running, and move it one stage along:
 *   - not yet signalled: SIGTERM, report STOP;
 *   - SIGTERM sent GT_SUP_STOP_GRACE_MS ago and still running: SIGKILL,
 *     report KILL_FORCED;
 *   - SIGKILL sent and still not reaped: report UNKILLABLE every
 *     GT_SUP_UNKILLABLE_REPORT_MS.
 * Only that one child is handled: the ones before it in start order wait
 * until it has been reaped. A child already SIGKILLed for a hang before
 * shutdown began is treated as killed: it is waited for, not signalled. */
void gt_sup_stop_next_child(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event events[],
                            size_t event_capacity, size_t *event_count)
{
    if (*event_count == event_capacity) {
        return;   /* no room to report anything: try again next pass */
    }
    /* Invariant: every child after child_id in start order is stopped. */
    for (uint8_t child_id = GT_CHILD_COUNT; child_id >= GT_CHILD_STORAGE; child_id--) {
        gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv == NULL || child->watch.pid == 0) {
            continue;   /* not registered, or not running */
        }
        uint32_t running_pid = child->watch.pid;

        if (child->kill_sent) {
            gt_sup_report_unkillable(child, child_id, now_ms, events, event_count);
        } else if (!child->stop_sent) {
            supervisor->ops->kill(supervisor->ctx, running_pid, SIGTERM);
            child->stop_sent = 1;
            child->stop_sent_ms = now_ms;
            gt_sup_event *stop_event =
                gt_sup_next_event(events, event_count, GT_SUP_EV_STOP, child_id);
            stop_event->pid = running_pid;
        } else if (now_ms >= child->stop_sent_ms + GT_SUP_STOP_GRACE_MS) {
            gt_sup_send_sigkill(supervisor, child, now_ms);
            gt_sup_event *forced_event =
                gt_sup_next_event(events, event_count, GT_SUP_EV_KILL_FORCED, child_id);
            forced_event->pid = running_pid;
            forced_event->value = (uint32_t)(now_ms - child->stop_sent_ms);
        }
        return;   /* only the last running child in start order is handled */
    }
}

/* Switch to shutdown (supervisor.h). Only sets the flag: the signals go
 * out from gt_sup_step, so they are reported as events like everything
 * else. A second call changes nothing.
 * From the next gt_sup_step on (step E4c), the supervisor:
 *   - keeps reaping and reporting exits, but no longer counts them as
 *     failures and never restarts or starts anything;
 *   - no longer kills children for a missed heartbeat;
 *   - stops one child at a time in reverse start order (soil, light,
 *     hub, storage): SIGTERM (STOP), then SIGKILL (KILL_FORCED) if it is
 *     still running GT_SUP_STOP_GRACE_MS later (DESIGN.md Supervisor row
 *     "Child ignores SIGTERM"). The next child is stopped only once this
 *     one has been reaped, so the hub can still hand its queue to a
 *     running storage, and storage stops last and flushes.
 * Four children at 5 s each fit inside systemd's 30 s stop timeout (step
 * E9). A killed child that is never reaped is reported as UNKILLABLE
 * every 5 s, and the ones before it in the order keep waiting until
 * systemd's stop timeout ends it. */
void gt_sup_begin_shutdown(gt_supervisor *supervisor)
{
    if (supervisor == NULL) {
        return;
    }
    supervisor->shutting_down = 1;
}

/* Whether shutdown has finished (supervisor.h): it has begun, and no
 * registered child still has a pid. A killed child keeps its pid until
 * it is reaped, so an unkillable child keeps this at 0. */
int gt_sup_shutdown_done(const gt_supervisor *supervisor)
{
    if (supervisor == NULL || !supervisor->shutting_down) {
        return 0;
    }
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        const gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv != NULL && child->watch.pid != 0) {
            return 0;
        }
    }
    return 1;
}
