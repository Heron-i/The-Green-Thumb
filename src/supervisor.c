/* Supervisor logic (Mechanism E; Sensor-Pipeline.md -> "Mechanism E:
 * supervisor").
 *
 * Purpose: the decisions the supervisor makes about its children, kept
 * free of real processes, clocks and sockets so they run under make test
 * on a dev machine. So far: how long to wait before restarting a child
 * that keeps failing, and when it counts as persistently degraded (step
 * E2); whether each child's heartbeats say it is alive and working
 * (step E3). Start order (E4) and reaping (E5) are added here step by
 * step; supervisor_main.c (E8) does the real fork / exec / sup.sock
 * work. */
#include "supervisor.h"

#include <stddef.h>

/* Wait before the next start of a child that has failed `failures` times
 * in a row (supervisor.h). The degraded check comes first, so the
 * doubling loop only ever sees a count below GT_SUP_DEGRADED_AFTER, and
 * the loop stops as soon as the wait reaches the cap: the wait never gets
 * past 2 x 30 s, far below what a uint32_t holds, whatever `failures` is.
 * The cap is read from the constants, not worked out by hand, so changing
 * GT_SUP_BACKOFF_MIN_MS or _MAX_MS can't break it. */
uint32_t gt_sup_backoff_ms(uint32_t failures)
{
    if (failures == 0) {
        return 0;
    }
    if (failures >= GT_SUP_DEGRADED_AFTER) {
        return GT_SUP_DEGRADED_RETRY_MS;
    }

    uint32_t wait_ms = GT_SUP_BACKOFF_MIN_MS;
    /* Invariant: wait_ms = 1 s doubled (doubled_for - 1) times. */
    for (uint32_t doubled_for = 1; doubled_for < failures && wait_ms < GT_SUP_BACKOFF_MAX_MS;
         doubled_for++) {
        wait_ms *= 2u;
    }
    return wait_ms < GT_SUP_BACKOFF_MAX_MS ? wait_ms : GT_SUP_BACKOFF_MAX_MS;
}

/* Whether a child that has failed `failures` times in a row is
 * persistently degraded (supervisor.h). Uses the same threshold as the
 * 5 min wait in gt_sup_backoff_ms, so the two can never disagree. */
int gt_sup_is_degraded(uint32_t failures)
{
    return failures >= GT_SUP_DEGRADED_AFTER;
}

/* Start watching a just-forked child (supervisor.h). Every field is set,
 * so nothing recorded about the previous child (its stall, its progress,
 * whether it had beaten) carries over to this one. The fork time stands
 * in for a beat, which is what gives the child its first 5 s. */
void gt_sup_watch_start(gt_sup_watch *watch, uint32_t pid, uint64_t now_ms)
{
    if (watch == NULL) {
        return;
    }
    watch->pid = pid;
    watch->last_alive_ms = now_ms;
    watch->has_beaten = 0;
    watch->progress = 0;
    watch->stall_ms = 0;
}

/* Take one decoded beat for this child (supervisor.h). The pid check is
 * the whole job: a beat counts only if it came from the process now
 * being watched. A not-running watch has pid 0, and a decoded beat never
 * has pid 0 (gt_hb_decode rejects it), so the same comparison also drops
 * every beat while no child is running. */
int gt_sup_watch_beat(gt_sup_watch *watch, const gt_hb *beat, uint64_t now_ms)
{
    if (watch == NULL || beat == NULL) {
        return 0;
    }
    if (watch->pid == 0 || beat->pid != watch->pid) {
        return 0;
    }
    /* Only ever forward: a beat handled with an older now_ms (see check)
     * must not pull the deadline closer. */
    if (now_ms > watch->last_alive_ms) {
        watch->last_alive_ms = now_ms;
    }
    watch->has_beaten = 1;
    watch->progress = beat->progress;
    watch->stall_ms = beat->stall_ms;
    return 1;
}

/* Judge one child at now_ms (supervisor.h). The timeout is checked
 * before the stall, so a child that has stopped beating is reported as
 * hung even if its last beat also said "stalled". */
gt_sup_verdict gt_sup_watch_check(const gt_sup_watch *watch, uint64_t now_ms)
{
    if (watch == NULL || watch->pid == 0) {
        return GT_SUP_NOT_RUNNING;
    }

    /* Subtract only when now_ms is later: both are unsigned, so an earlier
     * now_ms would wrap to a huge "elapsed" instead of going negative. */
    uint64_t silent_ms = now_ms > watch->last_alive_ms ? now_ms - watch->last_alive_ms : 0;
    if (silent_ms >= GT_SUP_HEARTBEAT_TIMEOUT_MS) {
        return GT_SUP_TIMEOUT;
    }
    if (watch->stall_ms > GT_SUP_STALL_MAX_MS) {
        return GT_SUP_STALLED;
    }
    return GT_SUP_HEALTHY;
}
