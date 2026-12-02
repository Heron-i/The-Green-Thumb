/* Supervisor logic (Mechanism E; Sensor-Pipeline.md -> "Mechanism E:
 * supervisor").
 *
 * Purpose: the decisions the supervisor makes about its children, kept
 * free of real processes, clocks and sockets so they run under make test
 * on a dev machine. So far: how long to wait before restarting a child
 * that keeps failing, and when it counts as persistently degraded (step
 * E2); whether each child's heartbeats say it is alive and working
 * (step E3); bringing the children up in dependency order through the
 * gt_sup_proc_ops seam (step E4). Exits, kills and restarts (E4b) are
 * added here next; the real process ops (E5) and supervisor_main.c (E8)
 * do the fork / exec / sup.sock work. */
#include "supervisor.h"

#include <stddef.h>
#include <string.h>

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

/* Empty the supervisor (supervisor.h). memset to 0 gives every child a
 * NULL argv (not registered) and a zeroed watch (not running). */
void gt_sup_init(gt_supervisor *supervisor, const gt_sup_proc_ops *ops, void *ctx)
{
    if (supervisor == NULL) {
        return;
    }
    memset(supervisor, 0, sizeof *supervisor);
    supervisor->ops = ops;
    supervisor->ctx = ctx;
}

/* 1 if child_id names one of the four children (1..GT_CHILD_COUNT).
 * Shared by add_child and beat, so both accept exactly the same ids. */
static int child_id_valid(unsigned child_id)
{
    return child_id >= GT_CHILD_STORAGE && child_id <= GT_CHILD_COUNT;
}

/* Register one child (supervisor.h). Only the argv pointer is stored;
 * the child starts on a later gt_sup_step, in child_id order. */
gt_status gt_sup_add_child(gt_supervisor *supervisor, gt_child_id child_id, char *const argv[])
{
    if (supervisor == NULL || argv == NULL || !child_id_valid((unsigned)child_id)) {
        return GT_ERR_INVAL;
    }
    gt_sup_child *child = &supervisor->children[child_id];
    if (child->argv != NULL) {
        return GT_ERR_INVAL;   /* already registered: keep the first argv */
    }
    child->argv = argv;
    return GT_OK;
}

/* Route one decoded beat to the child it names (supervisor.h). The
 * child's watch then decides whether the pid is the current one. */
int gt_sup_beat(gt_supervisor *supervisor, const gt_hb *beat, uint64_t now_ms)
{
    if (supervisor == NULL || beat == NULL || !child_id_valid(beat->child_id)) {
        return 0;
    }
    gt_sup_child *child = &supervisor->children[beat->child_id];
    if (child->argv == NULL) {
        return 0;
    }
    return gt_sup_watch_beat(&child->watch, beat, now_ms);
}

/* Latch ready_for_next_child once a started child has sent its first
 * beat, or has had GT_SUP_READY_AFTER_MS since its first fork. Once set
 * it stays set: it only gates the first bring-up, never a restart. */
static void update_ready_for_next_child(gt_sup_child *child, uint64_t now_ms)
{
    if (!child->ever_started || child->ready_for_next_child) {
        return;
    }
    uint64_t since_first_fork_ms =
        now_ms > child->first_fork_ms ? now_ms - child->first_fork_ms : 0;
    if (child->watch.has_beaten || since_first_fork_ms >= GT_SUP_READY_AFTER_MS) {
        child->ready_for_next_child = 1;
    }
}

/* Try to spawn one child and describe what happened in *event_out.
 * Success starts its heartbeat watch (the 5 s grace runs from now).
 * A spawn error counts one failure and pushes the next attempt out by
 * the backoff for that many failures in a row (step E2). */
static void start_child(gt_supervisor *supervisor, uint8_t child_id, uint64_t now_ms,
                        gt_sup_event *event_out)
{
    gt_sup_child *child = &supervisor->children[child_id];
    uint32_t new_pid = 0;

    /* Zero the whole event first, so fields this kind doesn't use read as
     * 0 instead of whatever was left in the caller's array. */
    memset(event_out, 0, sizeof *event_out);
    event_out->child_id = child_id;
    if (supervisor->ops->spawn(supervisor->ctx, child->argv, &new_pid) != GT_OK) {
        child->failures++;
        uint32_t retry_wait_ms = gt_sup_backoff_ms(child->failures);
        child->next_start_ms = now_ms + retry_wait_ms;
        event_out->kind = GT_SUP_EV_SPAWN_ERROR;
        event_out->value = retry_wait_ms;   /* ms until the retry */
        return;
    }

    gt_sup_watch_start(&child->watch, new_pid, now_ms);
    child->last_fork_ms = now_ms;
    if (!child->ever_started) {
        child->ever_started = 1;
        child->first_fork_ms = now_ms;
    }
    event_out->kind = GT_SUP_EV_START;
    event_out->pid = new_pid;
}

/* One pass of the poll() loop (supervisor.h). For now (step E4) it only
 * brings children up: walking them in child_id order, a child that has
 * never been started may start once every registered child before it is
 * ready_for_next_child and its own backoff wait (after a spawn error) is
 * over. Stops early when `events` is full, so every start is reported. */
size_t gt_sup_step(gt_supervisor *supervisor, uint64_t now_ms,
                   gt_sup_event events[], size_t event_capacity)
{
    if (supervisor == NULL || supervisor->ops == NULL || events == NULL || event_capacity == 0) {
        return 0;
    }
    size_t event_count = 0;
    int earlier_children_ready = 1;

    /* Invariant: earlier_children_ready is 1 exactly when every registered
     * child before child_id has latched ready_for_next_child. */
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv == NULL) {
            continue;   /* not registered: skipped, doesn't hold anyone up */
        }

        update_ready_for_next_child(child, now_ms);
        int waiting_to_start = !child->ever_started && child->watch.pid == 0;
        if (waiting_to_start && earlier_children_ready && now_ms >= child->next_start_ms) {
            if (event_count == event_capacity) {
                break;
            }
            start_child(supervisor, child_id, now_ms, &events[event_count]);
            event_count++;
        }
        if (!child->ready_for_next_child) {
            earlier_children_ready = 0;
        }
    }
    return event_count;
}
