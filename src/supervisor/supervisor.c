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

#include <signal.h>
#include <stddef.h>
#include <string.h>

/* Wait before the next start of a child that has failed `failures` times
 * in a row (supervisor.h; Mechanism E step E2, DESIGN.md Failure-mode
 * table, Supervisor rows "Child fails to start" and "Restart storm"). The
 * failure count goes back to 0 once the child stays healthy for 60 s
 * (step E4). The first start (0 failures) is immediate.
 * The degraded check comes first, so the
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
 * 5 min wait in gt_sup_backoff_ms, so the two can never disagree. The
 * supervisor logs child_degraded once, on the failure that first makes
 * this 1. */
int gt_sup_is_degraded(uint32_t failures)
{
    return failures >= GT_SUP_DEGRADED_AFTER;
}

/* Heartbeat deadlines (step E3; DESIGN.md Failure-mode table: "no
 * heartbeat for 5 s", and the Storage fsync_slow row's 30 s allowance).
 * Time is passed in as now_ms, so the tests need no clock, and there is
 * no malloc. last_alive_ms is a uint64_t: a 64-bit ms count never wraps.
 * has_beaten gates the start order (step E4).
 *
 * Start watching a just-forked child (supervisor.h). Every field is set,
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
 * every beat while no child is running. A beat from another pid is
 * typically a killed child's last beat still in the socket. A dropped
 * beat changes nothing. */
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
 * hung even if its last beat also said "stalled". A now_ms earlier than
 * last_alive_ms counts as no time passed, so an unsigned wrap can't cause
 * a false timeout. */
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
 * the child starts on a later gt_sup_step, in child_id order (storage,
 * hub, light, soil). A child never added is skipped, e.g. a run with no
 * soil sensor. */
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

/* Take the next free slot in events[], zeroed (so fields this kind
 * doesn't use read as 0, not whatever was left in the caller's array),
 * with kind and child_id filled in. The caller has checked there is room. */
static gt_sup_event *next_event(gt_sup_event events[], size_t *event_count,
                                gt_sup_event_kind kind, uint8_t child_id)
{
    gt_sup_event *event = &events[(*event_count)++];
    memset(event, 0, sizeof *event);
    event->kind = kind;
    event->child_id = child_id;
    return event;
}

/* Count one more failure in a row for a child and set when it may next
 * start (step E2's backoff). Reports DEGRADED on exactly the failure that
 * makes GT_SUP_DEGRADED_AFTER (== rather than >=, so it is reported once
 * per run of failures). Shared by crashes and spawn errors, so both reach
 * the degraded state the same way. Needs one free slot in events[].
 * Returns the wait until the next start. */
static uint32_t count_failure(gt_sup_child *child, uint8_t child_id, uint64_t now_ms,
                              gt_sup_event events[], size_t *event_count)
{
    child->failures++;
    uint32_t next_start_wait_ms = gt_sup_backoff_ms(child->failures);
    child->next_start_ms = now_ms + next_start_wait_ms;
    if (child->failures == GT_SUP_DEGRADED_AFTER) {
        gt_sup_event *degraded_event = next_event(events, event_count, GT_SUP_EV_DEGRADED, child_id);
        degraded_event->value = child->failures;
    }
    return next_start_wait_ms;
}

/* Most events one start attempt can produce: SPAWN_ERROR and DEGRADED. */
#define EVENTS_PER_START_MAX 2u

/* Try to spawn one child (the caller made sure EVENTS_PER_START_MAX slots
 * are free). Success starts its heartbeat watch (the 5 s grace runs from
 * now) and reports START. A spawn error reports SPAWN_ERROR with the wait
 * until the retry, and counts as a failure like a crash. */
static void start_child(gt_supervisor *supervisor, uint8_t child_id, uint64_t now_ms,
                        gt_sup_event events[], size_t *event_count)
{
    gt_sup_child *child = &supervisor->children[child_id];
    uint32_t new_pid = 0;

    if (supervisor->ops->spawn(supervisor->ctx, child->argv, &new_pid) != GT_OK) {
        gt_sup_event *spawn_error = next_event(events, event_count, GT_SUP_EV_SPAWN_ERROR, child_id);
        spawn_error->value = count_failure(child, child_id, now_ms, events, event_count);
        return;
    }

    gt_sup_watch_start(&child->watch, new_pid, now_ms);
    child->last_fork_ms = now_ms;
    if (!child->ever_started) {
        child->ever_started = 1;
        child->first_fork_ms = now_ms;
    }
    gt_sup_event *start_event = next_event(events, event_count, GT_SUP_EV_START, child_id);
    start_event->pid = new_pid;
}

/* Most events one reaped exit can produce: EXIT, START_FAILED, DEGRADED.
 * Reaping only goes on while this many slots are free, so an exit is
 * never collected without room to report it. */
#define EVENTS_PER_EXIT_MAX 3u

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

/* Record that a child exited, and report it into events[*event_count...]
 * (the caller made sure EVENTS_PER_EXIT_MAX slots are free). The child is
 * marked stopped. Normally one failure is counted and its restart is
 * scheduled after the backoff; during shutdown the exit is expected, so
 * nothing is counted and EXIT's value is 0 (no restart). */
static void handle_exit(gt_supervisor *supervisor, uint8_t child_id, int exit_code,
                        int signal_number, uint64_t now_ms, gt_sup_event events[],
                        size_t *event_count)
{
    gt_sup_child *child = &supervisor->children[child_id];
    uint32_t exited_pid = child->watch.pid;
    int killed_by_supervisor = child->kill_sent;
    uint64_t run_length_ms = now_ms > child->last_fork_ms ? now_ms - child->last_fork_ms : 0;
    int exec_failed = signal_number == 0 && exit_code == GT_SUP_EXEC_FAILED_CODE;
    int exited_early = run_length_ms < GT_SUP_EARLY_EXIT_MS;

    /* Stopped: a zeroed watch is "not running" (pid 0), and no kill or
     * stop is outstanding any more. */
    memset(&child->watch, 0, sizeof child->watch);
    child->kill_sent = 0;
    child->stop_sent = 0;

    gt_sup_event *exit_event = next_event(events, event_count, GT_SUP_EV_EXIT, child_id);
    exit_event->pid = exited_pid;
    exit_event->exit_code = exit_code;
    exit_event->signal_number = signal_number;
    exit_event->killed_by_supervisor = killed_by_supervisor;
    if (supervisor->shutting_down) {
        return;   /* expected exit: no failure, no restart (value stays 0) */
    }

    /* A child the supervisor killed didn't fail to start: it was hung. */
    if (!killed_by_supervisor && (exec_failed || exited_early)) {
        gt_sup_event *failed_start_event =
            next_event(events, event_count, GT_SUP_EV_START_FAILED, child_id);
        failed_start_event->pid = exited_pid;
    }
    exit_event->value = count_failure(child, child_id, now_ms, events, event_count);
}

/* Phase 1: collect every child that has exited, while there is room to
 * report one more exit. Exits left uncollected wait (as zombies) for the
 * next pass. */
static void reap_exits(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event events[],
                       size_t event_capacity, size_t *event_count)
{
    /* Invariant: every exit reap has handed out so far is reported in
     * events[0..*event_count-1], or belonged to no child. */
    while (event_capacity - *event_count >= EVENTS_PER_EXIT_MAX) {
        uint32_t exited_pid = 0;
        int exit_code = 0;
        int signal_number = 0;
        if (supervisor->ops->reap(supervisor->ctx, &exited_pid, &exit_code, &signal_number) != GT_OK
            || exited_pid == 0) {
            return;   /* nothing left to collect (or reap failed: next pass) */
        }
        uint8_t child_id = child_id_for_pid(supervisor, exited_pid);
        if (child_id != 0) {
            handle_exit(supervisor, child_id, exit_code, signal_number, now_ms, events,
                        event_count);
        }
    }
}

/* Phase 2: look at every running child once.
 *   - Already SIGKILLed and not yet reaped: report UNKILLABLE every
 *     GT_SUP_UNKILLABLE_REPORT_MS, and never kill it twice.
 *   - TIMEOUT or STALLED: SIGKILL it once and report why. It keeps its
 *     pid until reaped, so no replacement starts before then.
 *   - Healthy, has beaten, and up for GT_SUP_HEALTHY_RESET_MS: its run
 *     of failures is over, so the count goes back to 0.
 * A child that needs an event when the array is full is simply looked at
 * again on the next pass. */
static void check_health(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event events[],
                         size_t event_capacity, size_t *event_count)
{
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv == NULL || child->watch.pid == 0) {
            continue;   /* not registered, or not running */
        }

        if (child->kill_sent) {
            if (now_ms >= child->next_unkillable_report_ms && *event_count < event_capacity) {
                gt_sup_event *unkillable_event =
                    next_event(events, event_count, GT_SUP_EV_UNKILLABLE, child_id);
                unkillable_event->pid = child->watch.pid;
                unkillable_event->value = (uint32_t)(now_ms - child->kill_sent_ms);
                child->next_unkillable_report_ms += GT_SUP_UNKILLABLE_REPORT_MS;
            }
            continue;
        }

        gt_sup_verdict verdict = gt_sup_watch_check(&child->watch, now_ms);
        if (verdict == GT_SUP_TIMEOUT || verdict == GT_SUP_STALLED) {
            if (*event_count == event_capacity) {
                continue;
            }
            supervisor->ops->kill(supervisor->ctx, child->watch.pid, SIGKILL);
            child->kill_sent = 1;
            child->kill_sent_ms = now_ms;
            child->next_unkillable_report_ms = now_ms + GT_SUP_UNKILLABLE_REPORT_MS;

            gt_sup_event_kind hang_kind =
                verdict == GT_SUP_TIMEOUT ? GT_SUP_EV_TIMEOUT : GT_SUP_EV_STALLED;
            gt_sup_event *hang_event = next_event(events, event_count, hang_kind, child_id);
            hang_event->pid = child->watch.pid;
            hang_event->value = verdict == GT_SUP_TIMEOUT ? child->watch.progress
                                                          : child->watch.stall_ms;
            continue;
        }

        uint64_t run_length_ms = now_ms > child->last_fork_ms ? now_ms - child->last_fork_ms : 0;
        if (child->failures > 0 && child->watch.has_beaten
            && run_length_ms >= GT_SUP_HEALTHY_RESET_MS) {
            child->failures = 0;
        }
    }
}

/* Shutdown phase (step E4c), instead of health checks and starts: find
 * the first child, in reverse start order, that is still running, and
 * move it one stage along:
 *   - not yet signalled: SIGTERM, report STOP;
 *   - SIGTERM sent GT_SUP_STOP_GRACE_MS ago and still running: SIGKILL,
 *     report KILL_FORCED;
 *   - SIGKILL sent and still not reaped: report UNKILLABLE every
 *     GT_SUP_UNKILLABLE_REPORT_MS.
 * Only that one child is handled: the ones before it in start order wait
 * until it has been reaped. A child already SIGKILLed for a hang before
 * shutdown began is treated as killed: it is waited for, not signalled. */
static void stop_next_child(gt_supervisor *supervisor, uint64_t now_ms, gt_sup_event events[],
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
            if (now_ms >= child->next_unkillable_report_ms) {
                gt_sup_event *unkillable_event =
                    next_event(events, event_count, GT_SUP_EV_UNKILLABLE, child_id);
                unkillable_event->pid = running_pid;
                unkillable_event->value = (uint32_t)(now_ms - child->kill_sent_ms);
                child->next_unkillable_report_ms += GT_SUP_UNKILLABLE_REPORT_MS;
            }
        } else if (!child->stop_sent) {
            supervisor->ops->kill(supervisor->ctx, running_pid, SIGTERM);
            child->stop_sent = 1;
            child->stop_sent_ms = now_ms;
            gt_sup_event *stop_event = next_event(events, event_count, GT_SUP_EV_STOP, child_id);
            stop_event->pid = running_pid;
        } else if (now_ms >= child->stop_sent_ms + GT_SUP_STOP_GRACE_MS) {
            supervisor->ops->kill(supervisor->ctx, running_pid, SIGKILL);
            child->kill_sent = 1;
            child->kill_sent_ms = now_ms;
            child->next_unkillable_report_ms = now_ms + GT_SUP_UNKILLABLE_REPORT_MS;
            gt_sup_event *forced_event =
                next_event(events, event_count, GT_SUP_EV_KILL_FORCED, child_id);
            forced_event->pid = running_pid;
            forced_event->value = (uint32_t)(now_ms - child->stop_sent_ms);
        }
        return;   /* only the last running child in start order is handled */
    }
}

/* One pass of the poll() loop (supervisor.h): reap exits (phase 1),
 * check health (phase 2), then start children (phase 3). Reaping comes
 * first so a child that has just exited is never "killed" afterwards.
 *
 * Phase 3, walking the children in child_id order:
 *   - first bring-up: a child never started yet may start once every
 *     registered child before it is ready_for_next_child;
 *   - restart: a child that has run before and is now stopped (reaped,
 *     not running) starts again on its own, whatever the others are
 *     doing, so one child's crash never waits on or touches another.
 * Either way only once its backoff wait (next_start_ms) is over. Stops
 * early when `events` is full, so every start is reported.
 *
 * Phase 1 reaps every exited child (EXIT, maybe START_FAILED and
 * DEGRADED) and schedules its restart after the backoff. An exit is only
 * reaped while 3 event slots are free, so one that doesn't fit waits for
 * the next pass instead of being lost.
 * Phase 2 SIGKILLs any running child whose watch says TIMEOUT or STALLED,
 * reports killed children not yet reaped (UNKILLABLE), and resets the
 * failure count of a child healthy for GT_SUP_HEALTHY_RESET_MS.
 *
 * What each event's fields mean (the library never logs, like
 * gt_health_record; supervisor_main turns each event into a log line):
 *   kind          pid             value
 *   START         new pid         -
 *   SPAWN_ERROR   0               ms until the retry
 *   EXIT          the exited pid  ms until the restart (child_backoff)
 *   START_FAILED  the exited pid  -
 *   TIMEOUT       the killed pid  progress from its last beat
 *   STALLED       the killed pid  stall_ms from its last beat
 *   DEGRADED      0               failures in a row (10)
 *   UNKILLABLE    the killed pid  ms since the SIGKILL
 *   STOP          the stopped pid -
 *   KILL_FORCED   the killed pid  ms since the SIGTERM
 * During shutdown an EXIT's value is 0: nothing will be restarted. EXIT
 * also fills exit_code / signal_number (as reap gave them) and
 * killed_by_supervisor (1 if the supervisor sent the SIGKILL), from which
 * supervisor_main writes cause=crash / supervisor / external. */
size_t gt_sup_step(gt_supervisor *supervisor, uint64_t now_ms,
                   gt_sup_event events[], size_t event_capacity)
{
    if (supervisor == NULL || supervisor->ops == NULL || events == NULL || event_capacity == 0) {
        return 0;
    }
    size_t event_count = 0;
    reap_exits(supervisor, now_ms, events, event_capacity, &event_count);
    if (supervisor->shutting_down) {
        stop_next_child(supervisor, now_ms, events, event_capacity, &event_count);
        return event_count;   /* no health kills and no (re)starts */
    }
    check_health(supervisor, now_ms, events, event_capacity, &event_count);

    int earlier_children_ready = 1;
    /* Invariant: earlier_children_ready is 1 exactly when every registered
     * child before child_id has latched ready_for_next_child. */
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv == NULL) {
            continue;   /* not registered: skipped, doesn't hold anyone up */
        }

        update_ready_for_next_child(child, now_ms);
        int stopped = child->watch.pid == 0;   /* a killed child keeps its pid */
        int waiting_to_start = !child->ever_started && stopped && earlier_children_ready;
        int waiting_to_restart = child->ever_started && stopped;
        if ((waiting_to_start || waiting_to_restart) && now_ms >= child->next_start_ms) {
            if (event_capacity - event_count < EVENTS_PER_START_MAX) {
                break;   /* no room to report this start: next pass */
            }
            start_child(supervisor, child_id, now_ms, events, &event_count);
        }
        if (!child->ready_for_next_child) {
            earlier_children_ready = 0;
        }
    }
    return event_count;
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
