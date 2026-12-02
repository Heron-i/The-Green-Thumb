#ifndef FAKE_PROC_H
#define FAKE_PROC_H

/* Fake gt_sup_proc_ops for supervisor tests: no fork, no exec, no real
 * children, no waiting.
 *
 * A test declares a fake_proc on the stack, passes fake_proc_ops(&fake)
 * and &fake to gt_sup_init, scripts spawn failures, then inspects what
 * the supervisor did: which children it spawned, in what order, and the
 * pids it was given. The fake is the ctx and is owned by the test.
 * fake_proc_ops() zeroes the fake, so call it before scripting anything.
 *
 * Exits are scripted (step E4b): fake_proc_push_exit queues "this pid
 * exited like this", and reap hands the queued exits out one per call,
 * oldest first, then reports none left. kill never ends a child by
 * itself: it only records the (pid, signal), and the test queues the exit
 * that the kill would cause, when it wants the child reaped. So a test
 * can also leave a killed child unreaped (an unkillable child).
 *
 * Header-only (static inline) for the same reason as fake_sock.h: the
 * Makefile links each test .c with src/ only, and inline keeps unused
 * helpers from tripping -Werror. */
#include <stdint.h>
#include <string.h>

#include "supervisor.h"

/* Enough for every start and restart a test makes: four children, each
 * restarted many times by the E4b tests. */
#define FAKE_PROC_MAX_SPAWNS 64

/* The fake hands out pids from here upwards (1000, 1001, ...), so a test
 * can tell which spawn a pid came from: spawn number N gets 1000 + N. */
#define FAKE_PROC_FIRST_PID 1000u

/* Room for the kills and the queued exits one test makes. */
#define FAKE_PROC_MAX_KILLS 64
#define FAKE_PROC_MAX_EXITS 64

/* One scripted exit, as reap reports it: signal_number 0 means the child
 * exited by itself with exit_code. */
typedef struct {
    uint32_t pid;
    int      exit_code;
    int      signal_number;
} fake_proc_exit;

typedef struct {
    /* spawn(): the next fail_spawns calls return GT_ERR_IO and record
     * nothing, as a failed fork would. */
    int          fail_spawns;
    /* Every spawn that succeeded, in order: the argv it was given (the
     * supervisor's own pointer, so a test can compare it with ==) and the
     * pid handed back. */
    char *const *spawned_argv[FAKE_PROC_MAX_SPAWNS];
    uint32_t     spawned_pid[FAKE_PROC_MAX_SPAWNS];
    int          spawn_count;
    /* Every spawn call, successful or not. */
    int          spawn_calls;
    /* Every kill call, in order: which pid got which signal. */
    uint32_t     killed_pid[FAKE_PROC_MAX_KILLS];
    int          killed_signal[FAKE_PROC_MAX_KILLS];
    int          kill_calls;
    /* Exits waiting to be reaped: exits[next_exit_to_reap .. exit_count-1]
     * are still queued. */
    fake_proc_exit exits[FAKE_PROC_MAX_EXITS];
    int          exit_count;
    int          next_exit_to_reap;
    /* Every reap call, including ones that found nothing. */
    int          reap_calls;
} fake_proc;

/* Queue an exit for reap to report: the child `pid` exited by itself
 * with exit_code (signal_number 0), or was ended by signal_number. A
 * full queue ignores the push, which then shows up as a missing EXIT. */
static inline void fake_proc_push_exit(fake_proc *fake, uint32_t pid, int exit_code,
                                       int signal_number)
{
    if (fake->exit_count >= FAKE_PROC_MAX_EXITS) {
        return;
    }
    fake_proc_exit *queued = &fake->exits[fake->exit_count];
    queued->pid = pid;
    queued->exit_code = exit_code;
    queued->signal_number = signal_number;
    fake->exit_count++;
}

/* Succeed unless a failure is scripted: record argv and hand out the
 * next pid. A spawn past FAKE_PROC_MAX_SPAWNS fails, so a supervisor
 * stuck in a spawn loop ends the test instead of overrunning the arrays. */
static inline gt_status fake_proc_spawn(void *ctx, char *const argv[], uint32_t *pid_out)
{
    fake_proc *fake = ctx;
    fake->spawn_calls++;
    if (fake->fail_spawns > 0) {
        fake->fail_spawns--;
        return GT_ERR_IO;
    }
    if (fake->spawn_count >= FAKE_PROC_MAX_SPAWNS) {
        return GT_ERR_IO;
    }
    uint32_t new_pid = FAKE_PROC_FIRST_PID + (uint32_t)fake->spawn_count;
    fake->spawned_argv[fake->spawn_count] = argv;
    fake->spawned_pid[fake->spawn_count] = new_pid;
    fake->spawn_count++;
    *pid_out = new_pid;
    return GT_OK;
}

/* Record which pid got which signal. The child doesn't end: the test
 * queues its exit with fake_proc_push_exit when it should be reaped. */
static inline gt_status fake_proc_kill(void *ctx, uint32_t pid, int signal_number)
{
    fake_proc *fake = ctx;
    if (fake->kill_calls < FAKE_PROC_MAX_KILLS) {
        fake->killed_pid[fake->kill_calls] = pid;
        fake->killed_signal[fake->kill_calls] = signal_number;
    }
    fake->kill_calls++;
    return GT_OK;
}

/* Hand out the oldest queued exit, or *pid_out = 0 when none is left. */
static inline gt_status fake_proc_reap(void *ctx, uint32_t *pid_out, int *exit_code_out,
                                       int *signal_number_out)
{
    fake_proc *fake = ctx;
    fake->reap_calls++;
    if (fake->next_exit_to_reap >= fake->exit_count) {
        *pid_out = 0;
        *exit_code_out = 0;
        *signal_number_out = 0;
        return GT_OK;
    }
    const fake_proc_exit *reaped = &fake->exits[fake->next_exit_to_reap];
    fake->next_exit_to_reap++;
    *pid_out = reaped->pid;
    *exit_code_out = reaped->exit_code;
    *signal_number_out = reaped->signal_number;
    return GT_OK;
}

/* Reset `fake` and return the ops that route every call to it. Pass
 * `fake` itself as the ctx: gt_sup_init(&supervisor, fake_proc_ops(&fake), &fake). */
static inline const gt_sup_proc_ops *fake_proc_ops(fake_proc *fake)
{
    static const gt_sup_proc_ops ops = {
        .spawn = fake_proc_spawn,
        .kill  = fake_proc_kill,
        .reap  = fake_proc_reap,
    };
    memset(fake, 0, sizeof *fake);
    return &ops;
}

#endif
