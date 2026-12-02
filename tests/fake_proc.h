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
 * kill and reap are stubs for now (step E4): kill only counts, and reap
 * always reports that no child has exited. Step E4b scripts exits and
 * records each kill.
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
    /* kill(): only counted until step E4b. */
    int          kill_calls;
} fake_proc;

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

/* Count only, until step E4b records which pid got which signal. Writing
 * `(void)name;` says "deliberately unused": without it, -Wextra warns
 * about an unused parameter and -Werror turns that into a build error. */
static inline gt_status fake_proc_kill(void *ctx, uint32_t pid, int signal_number)
{
    fake_proc *fake = ctx;
    (void)pid;
    (void)signal_number;
    fake->kill_calls++;
    return GT_OK;
}

/* No child ever exits until step E4b scripts exits. */
static inline gt_status fake_proc_reap(void *ctx, uint32_t *pid_out, int *exit_code_out,
                                       int *signal_number_out)
{
    (void)ctx;
    *pid_out = 0;
    *exit_code_out = 0;
    *signal_number_out = 0;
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
