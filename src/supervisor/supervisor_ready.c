/* The child_ready report (SoakTargets.md C4; supervisor.h,
 * gt_sup_take_ready).
 *
 * Purpose: DESIGN.md's restart-time target runs from a kill to the new
 * child's FIRST heartbeat, so the supervisor logs that moment once per
 * start as child_ready, with the ms from fork to first beat. The
 * fault-isolation script (tools/child_faults.sh) joins it with its own
 * kill time.
 *
 * It is a separate call rather than a phase of gt_sup_step, so the events
 * gt_sup_step reports (and the tests that count them) are unchanged.
 * supervisor_main calls it right after each step. The watch records the
 * first beat's time (supervisor_watch.c), so a report that waits for room
 * still carries the exact value. */
#include "supervisor.h"
#include "supervisor_internal.h"

#include <stddef.h>

size_t gt_sup_take_ready(gt_supervisor *supervisor, gt_sup_event events[],
                         size_t event_capacity)
{
    if (supervisor == NULL || events == NULL || event_capacity == 0 ||
        supervisor->shutting_down) {
        return 0;
    }
    gt_sup_event_list list = { .events = events, .capacity = event_capacity, .count = 0 };

    /* Invariant: every child before child_id that was due a report has one
     * in list, unless list filled up (then the loop has stopped). */
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        gt_sup_child *child = &supervisor->children[child_id];
        gt_sup_watch *watch = &child->watch;
        if (child->argv == NULL || watch->pid == 0 || !watch->has_beaten ||
            watch->ready_reported) {
            continue;
        }
        if (list.count == list.capacity) {
            break;   /* no room: reported on a later call */
        }
        gt_sup_event *ready = gt_sup_next_event(&list, GT_SUP_EV_READY, child_id);
        ready->pid = watch->pid;
        ready->value = (uint32_t)gt_sup_elapsed_ms(watch->first_beat_ms, child->last_fork_ms);
        watch->ready_reported = 1;
    }
    return list.count;
}
