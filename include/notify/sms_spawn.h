#ifndef SMS_SPAWN_H
#define SMS_SPAWN_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "ipc.h"
#include "sms_curl.h"

/* Run one send (curl) as a child process without ever waiting on it.
 *
 * plant_notify must beat its heartbeat every second, and a network call
 * can hang for a long time, so the send runs in a child and the main loop
 * only looks in on it (gt_sms_spawn_poll) between its other work:
 *
 *   start   the curl options go into a pipe that becomes the child's
 *           standard input (they are written in full before the child
 *           even starts, so this never blocks), its standard output is
 *           another pipe, its standard error /dev/null. In the child: the
 *           signal mask emptied and handlers reset, every other open file
 *           closed, and the kernel asked to kill it if plant_notify dies
 *           (prctl PR_SET_PDEATHSIG), then execv(argv[0]).
 *   poll    read what it printed so far, SIGKILL it once it has run
 *           kill_after_us (curl's own max-time should end it first), and
 *           reap it with waitpid(WNOHANG) when it has exited: never blocks.
 *   cancel  SIGKILL and reap at once (plant_notify shutting down).
 *
 * pid_t (from sys/types.h) is the C type of a process id. Linux only. The
 * caller must not set SIGCHLD to SIG_IGN, or the child can't be reaped. */

#define GT_SMS_KILL_AFTER_US   (25ull * 1000000u)   /* 5 s past curl's max-time */
#define GT_SMS_STDIN_MAX       4096u                /* fits a pipe without blocking */
#define GT_SMS_OUTPUT_MAX      16u                  /* bytes of stdout kept, NUL included */

typedef struct {
    int      running;           /* 1 between start and the end of the run */
    pid_t    pid;
    int      stdout_fd;         /* read end of the child's stdout; -1 if closed */
    char     output[GT_SMS_OUTPUT_MAX];   /* what it printed (cut short), NUL-terminated */
    size_t   output_len;
    uint64_t started_mono_us;
    uint64_t kill_after_us;
    int      killed;            /* 1: poll sent SIGKILL for running too long */
} gt_sms_child;

/* Start argv[0] (an absolute path; PATH isn't searched) with stdin_len
 * bytes of stdin_text as its standard input. mono_now_us is the monotonic
 * time now; it is killed once it has run kill_after_us.
 *   GT_OK         started; *child is running
 *   GT_ERR_IO     a pipe or the fork failed (nothing is left open)
 *   GT_ERR_INVAL  NULL child or argv, empty argv, stdin_len over
 *                 GT_SMS_STDIN_MAX, kill_after_us 0, or child already running */
gt_status gt_sms_spawn_start(gt_sms_child *child, char *const argv[], const char *stdin_text,
                             size_t stdin_len, uint64_t mono_now_us, uint64_t kill_after_us);

/* Look in on the child. Returns 1 if it has ended: *outcome_out filled in
 * (the HTTP status parsed from its output), the child reaped, its pipe
 * closed, running 0. Returns 0 while it is still running, or if child
 * isn't running or an argument is NULL. */
int gt_sms_spawn_poll(gt_sms_child *child, uint64_t mono_now_us, gt_sms_outcome *outcome_out);

/* Kill and reap a running child at once, closing its pipe. A no-op if it
 * isn't running or child is NULL. */
void gt_sms_spawn_cancel(gt_sms_child *child);

#endif
