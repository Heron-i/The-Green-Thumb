#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include <stddef.h>
#include <stdint.h>
#include "gt_log.h"
#include "heartbeat.h"
#include "ipc.h"

/* Restart backoff. `failures` = exits/kills in a row; reset after 60 s healthy. */
#define GT_SUP_BACKOFF_MIN_MS     1000u    /* wait after the 1st failure */
#define GT_SUP_BACKOFF_MAX_MS     30000u   /* the doubling stops here */
#define GT_SUP_DEGRADED_AFTER     10u      /* failures in a row */
#define GT_SUP_DEGRADED_RETRY_MS  300000u  /* 5 min between degraded tries */

/* ms to wait before the next start: 0, 1000, 2000, 4000 ... capped at 30000;
 * 300000 once degraded. Never overflows. */
uint32_t gt_sup_backoff_ms(uint32_t failures);

/* 1 once failures >= GT_SUP_DEGRADED_AFTER, else 0. */
int      gt_sup_is_degraded(uint32_t failures);

/* Heartbeat deadlines. One gt_sup_watch per child; checked every poll() pass
 * with now_ms (CLOCK_MONOTONIC). A zero-filled watch ({0}) means "not running". */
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
    uint64_t last_alive_ms;  /* last accepted beat, or fork time before the first */
    int      has_beaten;     /* 1 once the first beat arrives */
    uint32_t progress;       /* from the last accepted beat, for log lines */
    uint32_t stall_ms;       /* from the last accepted beat */
    uint64_t first_beat_ms;  /* when the first beat arrived (valid once has_beaten) */
    int      ready_reported; /* 1 once gt_sup_take_ready reported this pid */
} gt_sup_watch;

/* Start watching a just-forked `pid`: 5 s to send its first beat. Clears what
 * was recorded about the previous child. NULL watch: no-op. */
void           gt_sup_watch_start(gt_sup_watch *watch, uint32_t pid, uint64_t now_ms);

/* Hand the watch one decoded beat. 1 accepted (current pid: deadline restarts);
 * 0 dropped (not running, other pid, or NULL args; log heartbeat_bad reason=pid). */
int            gt_sup_watch_beat(gt_sup_watch *watch, const gt_hb *beat, uint64_t now_ms);

/* TIMEOUT if >= 5000 ms since last_alive_ms, else STALLED if stall_ms > 30000,
 * else HEALTHY. NOT_RUNNING for pid 0 or NULL. A now_ms in the past counts as 0. */
gt_sup_verdict gt_sup_watch_check(const gt_sup_watch *watch, uint64_t now_ms);

/* Process seam, like gt_sock_ops in ipc_sock.h: the supervisor starts, signals
 * and reaps children only through these, so tests use tests/fake_proc.h.
 * `char *const argv[]`: an array of string pointers ended by NULL (argv[0] is
 * the program path); `const` after `*` means the pointers can't be changed. */
typedef struct {
    /* Start argv[0]. GT_OK with *pid_out, or GT_ERR_IO if fork failed.
     * A failed exec shows up later as exit code 127. */
    gt_status (*spawn)(void *ctx, char *const argv[], uint32_t *pid_out);
    /* Send signal_number to pid. GT_OK or GT_ERR_IO. */
    gt_status (*kill)(void *ctx, uint32_t pid, int signal_number);
    /* Collect one exited child without waiting; *pid_out 0 if none. Either
     * *signal_number_out is 0 and *exit_code_out is set, or the signal is set
     * and the exit code is 0. */
    gt_status (*reap)(void *ctx, uint32_t *pid_out, int *exit_code_out, int *signal_number_out);
} gt_sup_proc_ops;

/* The real Linux ops (fork/exec, kill, waitpid). Stateless: pass NULL as ctx.
 * kill refuses pid 0 or > INT32_MAX with GT_ERR_INVAL. Linux only. */
const gt_sup_proc_ops *gt_sup_proc_ops_linux(void);

/* At start-up the next child starts once the previous one has beaten, or
 * this long after its first fork, whichever is first. */
#define GT_SUP_READY_AFTER_MS 5000u

/* Restart rules: */
#define GT_SUP_HEALTHY_RESET_MS     60000u  /* healthy this long: failures = 0 */
#define GT_SUP_EARLY_EXIT_MS        1000u   /* exit sooner = failed start */
#define GT_SUP_EXEC_FAILED_CODE     127     /* exit code = failed start */
#define GT_SUP_UNKILLABLE_REPORT_MS 5000u   /* report unreaped SIGKILLed child this often */

/* Room for everything one gt_sup_step usually reports with all six
 * children, at about two events each (a step stops early rather than
 * overflow it; supervisor.c). */
#define GT_SUP_STEP_EVENTS_MAX 16u

/* Shutdown: SIGKILL a child still running this long after SIGTERM. */
#define GT_SUP_STOP_GRACE_MS 5000u

/* Everything the supervisor keeps about one child. */
typedef struct {
    char *const *argv;          /* NULL = not registered; must outlive the supervisor */
    gt_sup_watch watch;         /* heartbeat deadline */
    uint32_t failures;          /* exits / kills / spawn errors in a row */
    uint64_t next_start_ms;     /* earliest time the next start may happen */
    int      ever_started;      /* 1 once the first spawn succeeded */
    uint64_t first_fork_ms;     /* when that first spawn happened */
    int      ready_for_next_child; /* latched 1 by first beat or READY_AFTER_MS */
    uint64_t last_fork_ms;      /* when the current (or last) run started */
    int      kill_sent;         /* 1 from SIGKILL until reaped; blocks restart */
    uint64_t kill_sent_ms;      /* when that SIGKILL was sent */
    uint64_t next_unkillable_report_ms; /* when to report it unkillable next */
    int      stop_sent;         /* 1 once shutdown has sent it SIGTERM */
    uint64_t stop_sent_ms;      /* when that SIGTERM was sent */
} gt_sup_child;

typedef struct {
    const gt_sup_proc_ops *ops;
    void                  *ctx;   /* passed to every op */
    /* Indexed by gt_child_id; entry 0 is unused (0 is not a valid id). */
    gt_sup_child           children[GT_CHILD_COUNT + 1];
    int                    shutting_down;   /* 1 after gt_sup_begin_shutdown */
} gt_supervisor;

/* What happened during one gt_sup_step; supervisor_main logs each one. */
typedef enum {
    GT_SUP_EV_START = 1,      /* child_start: spawned, pid set */
    GT_SUP_EV_SPAWN_ERROR,    /* child_start_failed: spawn failed; retried after backoff */
    GT_SUP_EV_EXIT,           /* child_exit: a child was reaped */
    GT_SUP_EV_START_FAILED,   /* child_start_failed: exit 127 or within 1 s of fork */
    GT_SUP_EV_TIMEOUT,        /* heartbeat_timeout: SIGKILL sent */
    GT_SUP_EV_STALLED,        /* heartbeat_stalled: SIGKILL sent */
    GT_SUP_EV_DEGRADED,       /* child_degraded: 10th failure in a row */
    GT_SUP_EV_UNKILLABLE,     /* child_unkillable: still not reaped */
    GT_SUP_EV_STOP,           /* child_stop: shutdown sent SIGTERM */
    GT_SUP_EV_KILL_FORCED,    /* child_kill_forced: SIGKILL 5 s after SIGTERM */
    GT_SUP_EV_READY           /* child_ready: first beat (gt_sup_take_ready only) */
} gt_sup_event_kind;

/* One event. What pid and value mean per kind is listed in supervisor.c,
 * above gt_sup_step. exit_code, signal_number and killed_by_supervisor are
 * set for EXIT only. */
typedef struct {
    gt_sup_event_kind kind;
    uint8_t           child_id;   /* gt_child_id */
    uint32_t          pid;
    uint32_t          value;
    int               exit_code;
    int               signal_number;
    int               killed_by_supervisor;
} gt_sup_event;

/* Set up an empty supervisor. The caller keeps and frees ctx. NULL: no-op. */
void      gt_sup_init(gt_supervisor *supervisor, const gt_sup_proc_ops *ops, void *ctx);

/* Register one child. Children start in child_id order whatever the add order;
 * unregistered ones are skipped.
 *   GT_OK, or GT_ERR_INVAL (NULL args, bad child_id, already registered) */
gt_status gt_sup_add_child(gt_supervisor *supervisor, gt_child_id child_id, char *const argv[]);

/* Hand one decoded beat to beat->child_id's watch. 1 accepted, 0 dropped
 * (also for NULL args or an unregistered or invalid child). */
int       gt_sup_beat(gt_supervisor *supervisor, const gt_hb *beat, uint64_t now_ms);

/* One poll() pass: reap exits, kill hung children, start or restart children.
 * Writes up to event_capacity events and returns how many. NULL supervisor,
 * ops or events, or capacity 0: returns 0, does nothing. */
size_t    gt_sup_step(gt_supervisor *supervisor, uint64_t now_ms,
                      gt_sup_event events[], size_t event_capacity);

/* Report READY for each running child whose first beat has arrived and has not
 * been reported yet, in child_id order: pid = the child's pid, value = ms from
 * its fork to that first beat. Once per start. Kept out of gt_sup_step so
 * step's events stay as they were. One that doesn't fit waits for a later call
 * (its value stays exact). Returns how many were written; 0 during shutdown,
 * for NULL supervisor or events, or capacity 0. */
size_t    gt_sup_take_ready(gt_supervisor *supervisor, gt_sup_event events[],
                            size_t event_capacity);

/* Start shutting down (on SIGTERM / SIGINT): from the next step, stop children
 * one at a time in reverse start order, with no restarts. Repeat calls and
 * NULL do nothing. */
void      gt_sup_begin_shutdown(gt_supervisor *supervisor);

/* 1 once shutdown has begun and no registered child is running, else 0 (also NULL). */
int       gt_sup_shutdown_done(const gt_supervisor *supervisor);

/* ---- Event -> log line ----
 * Pure functions that decide each event's log line, so the wording is tested
 * (tests/supervisor/test_sup_log.c). Full table in supervisor_log.c. */

/* The event's log name, or "unknown_event". Never NULL. */
const char  *gt_sup_event_name(gt_sup_event_kind kind);

/* The event's log level. NULL gives GT_LOG_ERROR. */
gt_log_level gt_sup_event_level(const gt_sup_event *event);

/* "storage", "hub", "light", "soil", "notify", or "unknown". Never NULL. */
const char  *gt_sup_child_name(uint8_t child_id);

/* Write the event's "key=value ..." fields into buffer, '\0'-terminated.
 *   GT_OK, or GT_ERR_INVAL (NULL args, or buffer too small; buffer untouched) */
gt_status    gt_sup_event_fields(const gt_sup_event *event, char *buffer, size_t buffer_size);

#endif
