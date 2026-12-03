#ifndef SUPERVISOR_INTERNAL_H
#define SUPERVISOR_INTERNAL_H

/* The supervisor's private helpers, shared by the files that make up
 * gt_sup_step: supervisor.c (start and restart), supervisor_exit.c
 * (reaping exits), supervisor_health.c (hang kills) and
 * supervisor_shutdown.c (stopping in order). Only those files include
 * this header. Everything else uses the public API in supervisor.h. */
#include <stddef.h>
#include <stdint.h>

#include "supervisor.h"

/* Most events one start attempt can produce: SPAWN_ERROR and DEGRADED. */
#define EVENTS_PER_START_MAX 2u

/* Most events one reaped exit can produce: EXIT, START_FAILED, DEGRADED.
 * Reaping only goes on while this many slots are free, so an exit is
 * never collected without room to report it. */
#define EVENTS_PER_EXIT_MAX 3u

/* Milliseconds from since_ms to now_ms, or 0 if now_ms is not later. Both
 * are unsigned, so a plain subtraction with an earlier now_ms would wrap
 * to a huge number instead of going negative.
 * `static inline` puts a private copy of this tiny function into each
 * .c file that includes the header. `static` keeps those copies from
 * clashing when the files are linked together, and `inline` lets the
 * compiler paste the body in where it is called rather than make a call. */
static inline uint64_t gt_sup_elapsed_ms(uint64_t now_ms, uint64_t since_ms)
{
    return now_ms > since_ms ? now_ms - since_ms : 0;
}

/* The events array one gt_sup_step pass fills: the caller's array, how
 * many slots it has, and how many are used so far. A struct groups these
 * three under one name; helpers take a pointer to it, so they can add an
 * event and bump count without three separate parameters. */
typedef struct {
    gt_sup_event *events;
    size_t        capacity;
    size_t        count;
} gt_sup_event_list;

/* Take the next free slot in list->events, zeroed, with kind and child_id
 * filled in. The caller has checked there is room (supervisor.c). */
gt_sup_event *gt_sup_next_event(gt_sup_event_list *list, gt_sup_event_kind kind,
                                uint8_t child_id);

/* Count one more failure in a row for a child and schedule its next
 * start after the backoff. Reports DEGRADED on the failure that reaches
 * GT_SUP_DEGRADED_AFTER, so it needs one free slot in the list. Returns
 * the wait until the next start (supervisor.c). */
uint32_t gt_sup_count_failure(gt_sup_child *child, uint8_t child_id, uint64_t now_ms,
                              gt_sup_event_list *list);

/* Phase 1 of gt_sup_step: reap every exited child while EVENTS_PER_EXIT_MAX
 * slots are free, report each exit, and schedule restarts
 * (supervisor_exit.c). */
void gt_sup_reap_exits(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event_list *list);

/* Report UNKILLABLE for a SIGKILLed, unreaped child if its next report is
 * due; needs one free slot in the list (supervisor_health.c). */
void gt_sup_report_unkillable(gt_sup_child *child, uint8_t child_id, uint64_t now_ms,
                              gt_sup_event_list *list);

/* SIGKILL a running child and record kill_sent, kill_sent_ms and its
 * first UNKILLABLE deadline. Reports no event (supervisor_health.c). */
void gt_sup_send_sigkill(gt_supervisor *supervisor, gt_sup_child *child, uint64_t now_ms);

/* Phase 2 of gt_sup_step: SIGKILL hung children, report unkillable ones,
 * and reset the failure count of healthy ones (supervisor_health.c). */
void gt_sup_check_health(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event_list *list);

/* The shutdown phase of gt_sup_step, run instead of health checks and
 * starts: move the last running child in start order one stage along
 * (SIGTERM, then SIGKILL, then UNKILLABLE reports) (supervisor_shutdown.c). */
void gt_sup_stop_next_child(gt_supervisor *supervisor, uint64_t now_ms,
                            gt_sup_event_list *list);

#endif /* SUPERVISOR_INTERNAL_H */
