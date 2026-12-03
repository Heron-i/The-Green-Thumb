/* The supervisor's Linux process ops (step E5; supervisor.h,
 * gt_sup_proc_ops_linux).
 *
 * Purpose: the only supervisor code that makes process system calls, the
 * same split as src/common/ipc_sock.c for client sockets. src/supervisor/supervisor.c makes
 * every decision against the gt_sup_proc_ops seam and is tested with
 * tests/fake_proc.h; this file only turns the three ops into fork / exec,
 * kill and waitpid, and is tested with real short-lived programs
 * (tests/supervisor/test_sup_reap.c). It keeps no state, so the ctx is unused.
 *
 * Linux only: prctl(PR_SET_PDEATHSIG). */
#include "supervisor.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Start argv[0] as a new child (supervisor.h).
 *
 * fork() makes a copy of this process; it returns twice: 0 in the new
 * child, and the child's pid in the parent (or -1 if no child could be
 * made). The child then replaces itself with the program via execv(). In
 * between, it only uses calls that are safe right after fork(), and
 * leaves with _exit() (not exit(), which would run the supervisor's own
 * clean-up code in the child). */
static gt_status linux_spawn(void *ctx, char *const argv[], uint32_t *pid_out)
{
    (void)ctx;   /* "deliberately unused": these ops keep no state */
    if (argv == NULL || argv[0] == NULL || pid_out == NULL) {
        return GT_ERR_INVAL;
    }
    pid_t supervisor_pid = getpid();

    pid_t child_pid = fork();
    if (child_pid < 0) {
        return GT_ERR_IO;
    }
    if (child_pid == 0) {
        /* In the child. Until execv, it still has the supervisor's signal
         * handlers, and an ignored signal would even stay ignored after
         * exec. Put the four the supervisor handles or ignores back to
         * their default first, so a SIGTERM (including the PDEATHSIG one
         * below) ends the child instead of running a supervisor handler. */
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        sigset_t no_signals;
        sigemptyset(&no_signals);
        sigprocmask(SIG_SETMASK, &no_signals, NULL);

        /* Ask the kernel for SIGTERM when the supervisor dies, so no child
         * outlives a supervisor killed outside systemd (DESIGN.md
         * Supervisor row). If the supervisor already died between fork and
         * here, that request came too late: getppid() is no longer the
         * supervisor, so leave now as if exec had failed. */
        prctl(PR_SET_PDEATHSIG, (unsigned long)SIGTERM, 0UL, 0UL, 0UL);
        if (getppid() != supervisor_pid) {
            _exit(GT_SUP_EXEC_FAILED_CODE);
        }

        execv(argv[0], argv);
        _exit(GT_SUP_EXEC_FAILED_CODE);   /* only reached if execv failed */
    }

    *pid_out = (uint32_t)child_pid;
    return GT_OK;
}

/* Send signal_number to one child (supervisor.h). kill() gives pids of 0
 * and below special meanings (0: this process's whole group; -1: every
 * process it may signal), so a pid that would become one of those as a
 * pid_t is refused before kill() is ever called. */
static gt_status linux_kill(void *ctx, uint32_t pid, int signal_number)
{
    (void)ctx;
    if (pid == 0 || pid > (uint32_t)INT32_MAX) {
        return GT_ERR_INVAL;
    }
    if (kill((pid_t)pid, signal_number) != 0) {
        return GT_ERR_IO;   /* ESRCH: no such process (or EPERM) */
    }
    return GT_OK;
}

/* Collect one exited child without waiting (supervisor.h).
 * waitpid(-1, ..., WNOHANG) means "any child of mine, and don't block":
 * it returns the pid of one that has ended, 0 if none has yet, or -1 with
 * errno ECHILD if there are no children at all. The `status` it fills is
 * packed bits; the W... macros unpack it: WIFEXITED says the child called
 * exit, and WEXITSTATUS gives the code; WIFSIGNALED says a signal ended
 * it, and WTERMSIG gives which. */
static gt_status linux_reap(void *ctx, uint32_t *pid_out, int *exit_code_out,
                            int *signal_number_out)
{
    (void)ctx;
    if (pid_out == NULL || exit_code_out == NULL || signal_number_out == NULL) {
        return GT_ERR_INVAL;
    }
    *pid_out = 0;
    *exit_code_out = 0;
    *signal_number_out = 0;

    int status = 0;
    pid_t reaped_pid;
    /* Invariant: every earlier try was interrupted by a signal (EINTR)
     * before it could collect anything, so trying again loses nothing. */
    do {
        reaped_pid = waitpid(-1, &status, WNOHANG);
    } while (reaped_pid < 0 && errno == EINTR);

    if (reaped_pid == 0 || (reaped_pid < 0 && errno == ECHILD)) {
        return GT_OK;   /* nothing has exited, or no children: pid 0 */
    }
    if (reaped_pid < 0) {
        return GT_ERR_IO;
    }

    *pid_out = (uint32_t)reaped_pid;
    if (WIFEXITED(status)) {
        *exit_code_out = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        *signal_number_out = WTERMSIG(status);
    }
    return GT_OK;
}

/* Summary of the three ops (usage: gt_sup_init(&supervisor,
 * gt_sup_proc_ops_linux(), NULL)):
 *   spawn  fork(); in the child, ask for SIGTERM if the supervisor dies
 *          (prctl PR_SET_PDEATHSIG), unblock all signals, then
 *          execv(argv[0], argv): argv[0] is a path, PATH is not searched.
 *          If exec fails the child exits with 127.
 *   kill   kill(); GT_ERR_IO if there is no such process. GT_ERR_INVAL,
 *          without calling kill(), for pid 0 or a pid above INT32_MAX
 *          (it would be 0 or negative as a pid_t, and kill() treats
 *          those as "a whole group" or "every process").
 *   reap   waitpid(-1, WNOHANG), decoded into exit code or signal, so
 *          the supervisor and the fake never deal with its bit layout;
 *          *pid_out 0 when nothing has exited or there are no children.
 * Pids are uint32_t in the seam, like the heartbeat's pid; these ops
 * convert to and from pid_t.
 *
 * The ops table (supervisor.h). `static const` inside the function: one
 * table, made once, that lives for the whole program, so handing out its
 * address is safe. */
const gt_sup_proc_ops *gt_sup_proc_ops_linux(void)
{
    static const gt_sup_proc_ops linux_ops = {
        .spawn = linux_spawn,
        .kill  = linux_kill,
        .reap  = linux_reap,
    };
    return &linux_ops;
}
