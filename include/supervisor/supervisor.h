#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include <stddef.h>
#include <stdint.h>
#include "gt_log.h"
#include "heartbeat.h"
#include "ipc.h"

/* Restart backoff and the persistently degraded state (Mechanism E, step
 * E2; DESIGN.md Failure-mode table, Supervisor rows "Child fails to
 * start" and "Restart storm"). `failures` is how many times in a row a
 * child has exited or been killed; it goes back to 0 once the child stays
 * healthy for 60 s (step E4). */
#define GT_SUP_BACKOFF_MIN_MS     1000u    /* wait after the 1st failure */
#define GT_SUP_BACKOFF_MAX_MS     30000u   /* the doubling stops here */
#define GT_SUP_DEGRADED_AFTER     10u      /* failures in a row */
#define GT_SUP_DEGRADED_RETRY_MS  300000u  /* 5 min between degraded tries */

/* ms to wait before starting a child that has failed `failures` times in
 * a row: 0 -> 0 (the first start is immediate), then 1000, 2000, 4000 ...
 * capped at 30000; from GT_SUP_DEGRADED_AFTER failures on, 300000. Never
 * overflows, whatever `failures` is. */
uint32_t gt_sup_backoff_ms(uint32_t failures);

/* 1 once a child counts as persistently degraded (failures >=
 * GT_SUP_DEGRADED_AFTER), else 0. The supervisor logs child_degraded
 * once, on the failure that first makes this 1. */
int      gt_sup_is_degraded(uint32_t failures);

/* Heartbeat deadlines (step E3; DESIGN.md Failure-mode table: "no
 * heartbeat for 5 s", and the Storage fsync_slow row's 30 s allowance).
 * One gt_sup_watch per child records when it last proved it was alive;
 * the supervisor asks gt_sup_watch_check on every poll() pass and kills
 * the child on TIMEOUT or STALLED. Time is passed in as now_ms
 * (CLOCK_MONOTONIC), so the tests need no clock. No malloc: a watch
 * filled with zeros (`gt_sup_watch watch = {0};`) means "not running". */
#define GT_SUP_HEARTBEAT_TIMEOUT_MS 5000u   /* no beat for this long = hung */
#define GT_SUP_STALL_MAX_MS         30000u  /* stall_ms over this = stalled */

/* What gt_sup_watch_check decides about one child. */
typedef enum {
    GT_SUP_NOT_RUNNING = 0,   /* no child: never started, or waiting to restart */
    GT_SUP_HEALTHY,           /* beating on time, worker not stalled */
    GT_SUP_TIMEOUT,           /* no beat for 5 s -> heartbeat_timeout, SIGKILL */
    GT_SUP_STALLED            /* stall_ms over 30 s -> heartbeat_stalled, SIGKILL */
} gt_sup_verdict;

typedef struct {
    uint32_t pid;            /* current child's pid; 0 = not running */
    uint64_t last_alive_ms;  /* last accepted beat, or the fork time before
                                the first one (the start-up grace).
                                uint64_t: a 64-bit ms count never wraps */
    int      has_beaten;     /* 1 once the first beat arrives; start order
                                waits on it (step E4) */
    uint32_t progress;       /* from the last accepted beat, for log lines */
    uint32_t stall_ms;       /* from the last accepted beat */
} gt_sup_watch;

/* A child was just forked as `pid`: watch it from now. It gets the same
 * 5 s to send its first beat as it later gets between beats. Clears what
 * was recorded about the previous child (progress, stall_ms, has_beaten).
 * NULL `watch` does nothing. */
void           gt_sup_watch_start(gt_sup_watch *watch, uint32_t pid, uint64_t now_ms);

/* Hand the watch one decoded beat for this child (gt_hb_decode has
 * already checked the bytes).
 *   1  accepted: it came from the current pid, so the 5 s window starts
 *      again from now_ms and progress / stall_ms are recorded
 *   0  dropped: the child isn't running, or the beat is from another pid
 *      (a killed child's last beat still in the socket); the supervisor
 *      logs heartbeat_bad reason=pid. Also 0 for NULL args
 * A dropped beat changes nothing. */
int            gt_sup_watch_beat(gt_sup_watch *watch, const gt_hb *beat, uint64_t now_ms);

/* Judge one child at now_ms. TIMEOUT when 5000 ms or more have passed
 * since last_alive_ms; otherwise STALLED when the last beat's stall_ms is
 * over 30000; otherwise HEALTHY. TIMEOUT wins, because a child that has
 * stopped beating is hung whatever its last beat said. A now_ms earlier
 * than last_alive_ms counts as no time passed (no false timeout from an
 * unsigned wrap). NOT_RUNNING when pid is 0 or `watch` is NULL. */
gt_sup_verdict gt_sup_watch_check(const gt_sup_watch *watch, uint64_t now_ms);

/* Process seam (step E4), the same idea as gt_sock_ops in ipc_sock.h: the
 * supervisor starts, signals and reaps children only through these ops,
 * so tests swap in tests/fake_proc.h and run every start-order, restart
 * and kill path with no real processes. The Linux ops (fork / exec /
 * kill / waitpid) arrive in step E5. Pids are uint32_t here, like the
 * heartbeat's pid; the Linux ops convert to and from pid_t.
 *
 * `char *const argv[]` is the form exec() takes: an array of pointers to
 * strings (argv[0] is the program path), ended by a NULL pointer. `const`
 * after the `*` means the pointers in the array can't be changed. */
typedef struct {
    /* Start a child running argv[0] with argv. GT_OK with *pid_out set,
     * or GT_ERR_IO if the child couldn't be created (fork failed). An
     * exec failure is not seen here: the child exits with status 127,
     * which reaping reports later. */
    gt_status (*spawn)(void *ctx, char *const argv[], uint32_t *pid_out);
    /* Send signal_number (e.g. SIGKILL) to pid. GT_OK or GT_ERR_IO.
     * Used from step E4b. */
    gt_status (*kill)(void *ctx, uint32_t pid, int signal_number);
    /* Collect one child that has exited, without waiting. GT_OK with
     * *pid_out = 0 when none is left to collect. Otherwise exactly one of
     * the two results is meaningful: *signal_number_out is 0 when the
     * child exited by itself with *exit_code_out, or the signal that
     * ended it (e.g. 9 for SIGKILL) with *exit_code_out 0. The Linux ops
     * decode waitpid()'s status for this (step E5), so the supervisor and
     * the fake never deal with its bit layout. Used from step E4b. */
    gt_status (*reap)(void *ctx, uint32_t *pid_out, int *exit_code_out, int *signal_number_out);
} gt_sup_proc_ops;

/* The Linux process ops (step E5, src/supervisor/supervisor_proc.c), the only
 * supervisor code that makes process system calls. They keep no state,
 * so pass NULL as the ctx:
 *   gt_sup_init(&supervisor, gt_sup_proc_ops_linux(), NULL);
 *   spawn  fork(); in the child, ask for SIGTERM if the supervisor dies
 *          (prctl PR_SET_PDEATHSIG), unblock all signals, then
 *          execv(argv[0], argv): argv[0] is a path, PATH is not searched.
 *          If exec fails the child exits with 127.
 *   kill   kill(); GT_ERR_IO if there is no such process. GT_ERR_INVAL,
 *          without calling kill(), for pid 0 or a pid above INT32_MAX
 *          (it would be 0 or negative as a pid_t, and kill() treats
 *          those as "a whole group" or "every process").
 *   reap   waitpid(-1, WNOHANG), decoded into exit code or signal;
 *          *pid_out 0 when nothing has exited or there are no children.
 * Linux only (prctl). */
const gt_sup_proc_ops *gt_sup_proc_ops_linux(void);

/* At start-up, the next child in order may start once the one before it
 * has sent its first beat, or this long after its first fork, whichever
 * comes first. */
#define GT_SUP_READY_AFTER_MS 5000u

/* Restart rules (step E4b; DESIGN.md Failure-mode table, Supervisor rows):
 *   - a child up and beating this long has its failure count reset to 0;
 *   - an exit this soon after fork, or with exit code 127 (exec failed),
 *     is also reported as a failed start;
 *   - a SIGKILLed child not reaped after this long is reported as
 *     unkillable, and again every time this long passes. */
#define GT_SUP_HEALTHY_RESET_MS     60000u
#define GT_SUP_EARLY_EXIT_MS        1000u
#define GT_SUP_EXEC_FAILED_CODE     127
#define GT_SUP_UNKILLABLE_REPORT_MS 5000u

/* Enough room for everything one gt_sup_step can report with all four
 * children running; supervisor_main passes an array this big. */
#define GT_SUP_STEP_EVENTS_MAX 16u

/* Shutdown (step E4c): a child sent SIGTERM that is still running this
 * long afterwards gets SIGKILL (DESIGN.md Supervisor row "Child ignores
 * SIGTERM"). Four children at 5 s each fit inside systemd's 30 s stop
 * timeout (step E9). */
#define GT_SUP_STOP_GRACE_MS 5000u

/* Everything the supervisor keeps about one child. */
typedef struct {
    char *const *argv;          /* NULL = this child isn't registered.
                                   Not copied: must outlive the supervisor */
    gt_sup_watch watch;         /* heartbeat deadline (step E3) */
    uint32_t failures;          /* exits / kills / spawn errors in a row
                                   (input to gt_sup_backoff_ms) */
    uint64_t next_start_ms;     /* earliest time the next start may happen */
    int      ever_started;      /* 1 once the first spawn succeeded */
    uint64_t first_fork_ms;     /* when that first spawn happened */
    int      ready_for_next_child; /* latched to 1 by the first beat, or
                                      GT_SUP_READY_AFTER_MS after the first
                                      fork; lets the next child start */
    uint64_t last_fork_ms;      /* when the current (or last) run started */
    int      kill_sent;         /* 1 from the SIGKILL until the child is
                                   reaped; no replacement starts meanwhile */
    uint64_t kill_sent_ms;      /* when that SIGKILL was sent */
    uint64_t next_unkillable_report_ms; /* when to report it unkillable next */
    int      stop_sent;         /* 1 once shutdown has sent it SIGTERM */
    uint64_t stop_sent_ms;      /* when that SIGTERM was sent */
} gt_sup_child;

typedef struct {
    const gt_sup_proc_ops *ops;
    void                  *ctx;   /* passed to every op */
    /* Indexed by gt_child_id, so children[GT_CHILD_HUB] is the hub.
     * Entry 0 is unused because 0 is not a valid child_id. */
    gt_sup_child           children[GT_CHILD_COUNT + 1];
    int                    shutting_down;   /* 1 after gt_sup_begin_shutdown */
} gt_supervisor;

/* What happened during one gt_sup_step; supervisor_main turns each event
 * into a log line (the library never logs, like gt_health_record). */
typedef enum {
    GT_SUP_EV_START = 1,      /* child_start: spawned, pid set */
    GT_SUP_EV_SPAWN_ERROR,    /* child_start_failed: spawn returned an
                                 error; retried after the backoff */
    GT_SUP_EV_EXIT,           /* child_exit: a child was reaped */
    GT_SUP_EV_START_FAILED,   /* child_start_failed: it exited with code
                                 127 or within 1 s of its fork */
    GT_SUP_EV_TIMEOUT,        /* heartbeat_timeout: SIGKILL sent */
    GT_SUP_EV_STALLED,        /* heartbeat_stalled: SIGKILL sent */
    GT_SUP_EV_DEGRADED,       /* child_degraded: 10th failure in a row */
    GT_SUP_EV_UNKILLABLE,     /* child_unkillable: still not reaped */
    GT_SUP_EV_STOP,           /* child_stop: shutdown sent SIGTERM */
    GT_SUP_EV_KILL_FORCED     /* child_kill_forced: still running 5 s
                                 after SIGTERM, so SIGKILL sent */
} gt_sup_event_kind;

/* One event. Which fields mean something depends on `kind`:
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
 * During shutdown an EXIT's value is 0: nothing will be restarted.
 * EXIT also fills exit_code / signal_number (as reap gave them) and
 * killed_by_supervisor (1 if the supervisor sent the SIGKILL), from
 * which supervisor_main writes cause=crash / supervisor / external. */
typedef struct {
    gt_sup_event_kind kind;
    uint8_t           child_id;   /* gt_child_id */
    uint32_t          pid;
    uint32_t          value;
    int               exit_code;
    int               signal_number;
    int               killed_by_supervisor;
} gt_sup_event;

/* Set up an empty supervisor: no children registered, nothing started.
 * The supervisor doesn't own `ctx`; the caller keeps and frees it.
 * NULL `supervisor` does nothing. */
void      gt_sup_init(gt_supervisor *supervisor, const gt_sup_proc_ops *ops, void *ctx);

/* Register one child. Children always start in child_id order (storage,
 * hub, light, soil), whatever order they are added in; a child that is
 * never added is skipped (e.g. a run with no soil sensor).
 *   GT_OK        registered; it starts on a later gt_sup_step
 *   GT_ERR_INVAL NULL supervisor or argv, a child_id outside
 *                1..GT_CHILD_COUNT, or a child already registered */
gt_status gt_sup_add_child(gt_supervisor *supervisor, gt_child_id child_id, char *const argv[]);

/* Hand one decoded beat to the child it names (beat->child_id). Returns
 * gt_sup_watch_beat's answer: 1 accepted, 0 dropped (logged as
 * heartbeat_bad reason=pid). Also 0 for NULL args, a child that isn't
 * registered, or a child_id outside 1..GT_CHILD_COUNT. */
int       gt_sup_beat(gt_supervisor *supervisor, const gt_hb *beat, uint64_t now_ms);

/* One pass of the supervisor's poll() loop at now_ms, in this order:
 *   1. reap every child that has exited (EXIT, maybe START_FAILED and
 *      DEGRADED), and schedule its restart after the backoff;
 *   2. SIGKILL any running child whose watch says TIMEOUT or STALLED,
 *      report killed children not yet reaped (UNKILLABLE), and reset the
 *      failure count of a child healthy for GT_SUP_HEALTHY_RESET_MS;
 *   3. start children: the first bring-up in child_id order (step E4),
 *      and restarts of stopped children once their backoff is over.
 * Writes up to `event_capacity` events into `events` and returns how
 * many it wrote. An exit is only reaped while 3 slots are free, so one
 * that doesn't fit waits for the next pass instead of being lost. NULL
 * supervisor, ops or events, or a capacity of 0, returns 0 and does
 * nothing. */
size_t    gt_sup_step(gt_supervisor *supervisor, uint64_t now_ms,
                      gt_sup_event events[], size_t event_capacity);

/* Start shutting down (supervisor_main calls this on SIGTERM / SIGINT).
 * From the next gt_sup_step on, the supervisor:
 *   - keeps reaping and reporting exits, but no longer counts them as
 *     failures and never restarts or starts anything;
 *   - no longer kills children for a missed heartbeat;
 *   - stops one child at a time in reverse start order (soil, light,
 *     hub, storage): SIGTERM (STOP), then SIGKILL (KILL_FORCED) if it is
 *     still running GT_SUP_STOP_GRACE_MS later. The next child is stopped
 *     only once this one has been reaped, so the hub can still hand its
 *     queue to a running storage, and storage stops last and flushes.
 * A killed child that is never reaped is reported as UNKILLABLE every
 * 5 s, and the ones before it in the order keep waiting (systemd's stop
 * timeout ends it, step E9). Calling it again changes nothing. NULL does
 * nothing. */
void      gt_sup_begin_shutdown(gt_supervisor *supervisor);

/* 1 once shutdown has begun and no registered child is running (every
 * one has been reaped, or never started), so supervisor_main may exit.
 * 0 before shutdown begins, while any child still runs, or for NULL. */
int       gt_sup_shutdown_done(const gt_supervisor *supervisor);

/* ---- Event -> log line (step E8) ----
 * supervisor_main logs every gt_sup_event as one gt_log_format line,
 * component "supervisor". These three pure functions decide the line, so
 * the wording is tested (tests/supervisor/test_sup_log.c) and the main only prints.
 *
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
 *
 * EXIT's cause: an EXIT with value 0 happened during shutdown (no restart
 * is ever 0 ms away otherwise), so "shutdown"; else "supervisor" if it
 * sent the SIGKILL; else "external" for a signal 9 it didn't send (the
 * OOM killer, or kill -9 by hand); else "crash". A shutdown exit is INFO,
 * so a clean end of a soak logs no WARN child_exit. */

/* The event's log name ("child_start" ...), or "unknown_event" for a kind
 * outside the enum. Never NULL. */
const char  *gt_sup_event_name(gt_sup_event_kind kind);

/* The event's log level, per the table above (EXIT needs the whole event,
 * to tell a shutdown exit from a failure). NULL gives GT_LOG_ERROR. */
gt_log_level gt_sup_event_level(const gt_sup_event *event);

/* The child's name for log lines: "storage", "hub", "light", "soil", or
 * "unknown" for any other id. Never NULL. */
const char  *gt_sup_child_name(uint8_t child_id);

/* Write the event's "key=value ..." fields (the table above) into
 * buffer, '\0'-terminated.
 *   GT_OK        buffer holds the fields
 *   GT_ERR_INVAL NULL event or buffer, or buffer_size too small for the
 *                whole line; buffer is then left untouched (no cut-off
 *                half line is ever logged) */
gt_status    gt_sup_event_fields(const gt_sup_event *event, char *buffer, size_t buffer_size);

#endif
