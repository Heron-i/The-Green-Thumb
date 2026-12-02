#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include <stdint.h>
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

typedef struct gt_supervisor gt_supervisor;

gt_supervisor *gt_sup_create(void);
/* Register a child by argv; started in dependency order. */
gt_status      gt_sup_add_child(gt_supervisor *s, const char *name, char *const argv[]);
/* One poll() iteration: reap SIGCHLD, check heartbeats, restart with backoff. */
gt_status      gt_sup_step(gt_supervisor *s, uint64_t now_ms);
void           gt_sup_destroy(gt_supervisor *s);

#endif
