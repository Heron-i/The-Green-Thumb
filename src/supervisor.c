/* Supervisor logic (Mechanism E; Sensor-Pipeline.md -> "Mechanism E:
 * supervisor").
 *
 * Purpose: the decisions the supervisor makes about its children, kept
 * free of real processes, clocks and sockets so they run under make test
 * on a dev machine. So far (step E2): how long to wait before restarting
 * a child that keeps failing, and when it counts as persistently
 * degraded. Heartbeat deadlines (E3), start order (E4) and reaping (E5)
 * are added here step by step; supervisor_main.c (E8) does the real
 * fork / exec / sup.sock work. */
#include "supervisor.h"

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
