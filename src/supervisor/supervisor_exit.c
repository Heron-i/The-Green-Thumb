/* Supervisor exit handling: phase 1 of gt_sup_step (Mechanism E step
 * E4b; Sensor-Pipeline.md -> "Mechanism E: supervisor").
 *
 * Purpose: collect every child that has exited through the
 * gt_sup_proc_ops reap seam, mark it stopped, report EXIT (and maybe
 * START_FAILED and DEGRADED), and schedule its restart after the backoff.
 * Like the rest of the supervisor library it never logs and touches no
 * real processes, so it runs under make test. */
#include "supervisor.h"
#include "supervisor_internal.h"

#include <stddef.h>
#include <string.h>

/* The registered child whose current pid is `pid`, or 0 if none is (an
 * exit the supervisor doesn't know about: ignored). */
static uint8_t child_id_for_pid(const gt_supervisor *supervisor, uint32_t pid)
{
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        const gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv != NULL && pid != 0 && child->watch.pid == pid) {
            return child_id;
        }
    }
    return 0;
}

/* One exit as the reap seam reported it: which process, and how it ended
 * (exit_code if it exited, signal_number if a signal killed it). A struct
 * groups the three so they travel to handle_exit as one pointer. */
typedef struct {
    uint32_t pid;
    int      exit_code;
    int      signal_number;
} reaped_exit;

/* Record that a child exited, and report it into the event list (the
 * caller made sure EVENTS_PER_EXIT_MAX slots are free). The child is
 * marked stopped. Normally one failure is counted and its restart is
 * scheduled after the backoff; during shutdown the exit is expected, so
 * nothing is counted and EXIT's value is 0 (no restart). */
static void handle_exit(gt_supervisor *supervisor, uint8_t child_id, const reaped_exit *exited,
                        uint64_t now_ms, gt_sup_event_list *list)
{
    gt_sup_child *child = &supervisor->children[child_id];
    uint32_t exited_pid = child->watch.pid;
    int killed_by_supervisor = child->kill_sent;
    uint64_t run_length_ms = gt_sup_elapsed_ms(now_ms, child->last_fork_ms);
    int exec_failed =
        exited->signal_number == 0 && exited->exit_code == GT_SUP_EXEC_FAILED_CODE;
    int exited_early = run_length_ms < GT_SUP_EARLY_EXIT_MS;

    /* Stopped: a zeroed watch is "not running" (pid 0), and no kill or
     * stop is outstanding any more. */
    memset(&child->watch, 0, sizeof child->watch);
    child->kill_sent = 0;
    child->stop_sent = 0;

    gt_sup_event *exit_event = gt_sup_next_event(list, GT_SUP_EV_EXIT, child_id);
    exit_event->pid = exited_pid;
    exit_event->exit_code = exited->exit_code;
    exit_event->signal_number = exited->signal_number;
    exit_event->killed_by_supervisor = killed_by_supervisor;
    if (supervisor->shutting_down) {
        return;   /* expected exit: no failure, no restart (value stays 0) */
    }

    /* A child the supervisor killed didn't fail to start: it was hung. */
    if (!killed_by_supervisor && (exec_failed || exited_early)) {
        gt_sup_event *failed_start_event =
            gt_sup_next_event(list, GT_SUP_EV_START_FAILED, child_id);
        failed_start_event->pid = exited_pid;
    }
    exit_event->value = gt_sup_count_failure(child, child_id, now_ms, list);
}

/* Phase 1 (supervisor_internal.h): collect every child that has exited,
 * while there is room to report one more exit. Exits left uncollected
 * wait (as zombies) for the next pass. */
void gt_sup_reap_exits(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event_list *list)
{
    /* Invariant: every exit reap has handed out so far is reported in
     * list->events[0..list->count-1], or belonged to no child. */
    while (list->capacity - list->count >= EVENTS_PER_EXIT_MAX) {
        reaped_exit exited = { .pid = 0, .exit_code = 0, .signal_number = 0 };
        if (supervisor->ops->reap(supervisor->ctx, &exited.pid, &exited.exit_code,
                                  &exited.signal_number) != GT_OK
            || exited.pid == 0) {
            return;   /* nothing left to collect (or reap failed: next pass) */
        }
        uint8_t child_id = child_id_for_pid(supervisor, exited.pid);
        if (child_id != 0) {
            handle_exit(supervisor, child_id, &exited, now_ms, list);
        }
    }
}
