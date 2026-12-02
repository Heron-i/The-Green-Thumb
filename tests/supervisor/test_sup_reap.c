/* Unit tests for the Linux process ops (src/supervisor/supervisor_proc.c):
 * gt_sup_proc_ops_linux's spawn, kill and reap.
 *
 * Purpose: prove the real ops do what the fake (tests/fake_proc.h)
 * pretends to: spawn runs argv[0] as a new process, an exec failure shows
 * up as exit code 127, kill delivers the signal, reap decodes how a child
 * ended (exit code or signal) and reports "nothing yet" without waiting,
 * and a child gets SIGTERM if the supervisor dies (PR_SET_PDEATHSIG).
 * Runs real short-lived programs (/bin/true, /bin/sh, /bin/sleep). Run
 * under make test / asan / memcheck. Implements SRP-01 through SRP-08.
 *
 * These tests do wait for real processes, but never for long: every wait
 * polls every 10 ms with a 2 s deadline, so a child that never ends fails
 * the test instead of hanging it. Each test reaps every child it starts,
 * so none is left for the next test. Linux only (prctl).
 *
 * What these tests cannot prove: the supervisor's decisions about these
 * results (steps E2-E4c, against the fake), or a run of the real system
 * (steps E8 and E10). */
#include <signal.h>
#include <stdint.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "supervisor.h"

/* How long reap_with_deadline keeps polling, and how often. */
#define REAP_DEADLINE_MS 2000
#define REAP_POLL_MS     10

/* Sleep for `milliseconds`. nanosleep takes a struct timespec: whole
 * seconds in tv_sec plus the rest in nanoseconds (1 ms = 1,000,000 ns)
 * in tv_nsec. */
static void sleep_ms(long milliseconds)
{
    struct timespec pause = { .tv_sec = milliseconds / 1000,
                              .tv_nsec = (milliseconds % 1000) * 1000000L };
    nanosleep(&pause, NULL);
}

/* Poll reap until `expected_pid` is collected or REAP_DEADLINE_MS passes.
 * Returns 1 and fills the exit code and signal if it was collected, else
 * 0. Each test has only one child that can exit at a time, so any other
 * pid reported here is a test bug and fails the CHECK. */
static int reap_with_deadline(const gt_sup_proc_ops *ops, uint32_t expected_pid,
                              int *exit_code_out, int *signal_number_out)
{
    /* Invariant: elapsed_ms ms have passed with expected_pid not reaped. */
    for (long elapsed_ms = 0; elapsed_ms < REAP_DEADLINE_MS; elapsed_ms += REAP_POLL_MS) {
        uint32_t reaped_pid = 0;
        CHECK_EQ(ops->reap(NULL, &reaped_pid, exit_code_out, signal_number_out), GT_OK);
        if (reaped_pid == expected_pid) {
            return 1;
        }
        CHECK_EQ(reaped_pid, 0u);
        sleep_ms(REAP_POLL_MS);
    }
    return 0;
}

/* ---- SRP-01: spawn runs the program; reap collects it ----
 * /bin/true exits at once with code 0. spawn hands back a real pid, and
 * reap reports that pid with exit code 0 and no signal. */
static void test_srp01_spawn_and_reap_true(void)
{
    char *const true_argv[] = { "/bin/true", NULL };
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    uint32_t child_pid = 0;
    int exit_code = -1;
    int signal_number = -1;

    CHECK_EQ(ops->spawn(NULL, true_argv, &child_pid), GT_OK);
    CHECK(child_pid > 0);
    CHECK(reap_with_deadline(ops, child_pid, &exit_code, &signal_number));
    CHECK_EQ(exit_code, 0);
    CHECK_EQ(signal_number, 0);
}

/* ---- SRP-02: the exit code comes through ----
 * The shell exits with code 3. reap reports exactly 3 (not the raw
 * waitpid status, where the code sits in the second byte: 3 << 8). */
static void test_srp02_exit_code_passes_through(void)
{
    char *const exit3_argv[] = { "/bin/sh", "-c", "exit 3", NULL };
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    uint32_t child_pid = 0;
    int exit_code = -1;
    int signal_number = -1;

    CHECK_EQ(ops->spawn(NULL, exit3_argv, &child_pid), GT_OK);
    CHECK(reap_with_deadline(ops, child_pid, &exit_code, &signal_number));
    CHECK_EQ(exit_code, 3);
    CHECK_EQ(signal_number, 0);
}

/* ---- SRP-03: a failed exec exits with 127 ----
 * argv[0] doesn't exist. fork still works, so spawn succeeds; the child
 * then fails to exec and exits with 127, which the supervisor reports as
 * a failed start (step E4b). */
static void test_srp03_exec_failure_is_127(void)
{
    char *const missing_argv[] = { "/nonexistent/green_thumb_program", NULL };
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    uint32_t child_pid = 0;
    int exit_code = -1;
    int signal_number = -1;

    CHECK_EQ(ops->spawn(NULL, missing_argv, &child_pid), GT_OK);
    CHECK(reap_with_deadline(ops, child_pid, &exit_code, &signal_number));
    CHECK_EQ(exit_code, GT_SUP_EXEC_FAILED_CODE);
    CHECK_EQ(signal_number, 0);
}

/* Spawn `/bin/sleep 30`: a child that stays running until it is
 * signalled. Returns its pid (0 if spawn failed, which CHECK reports). */
static uint32_t spawn_long_sleep(const gt_sup_proc_ops *ops)
{
    char *const sleep_argv[] = { "/bin/sleep", "30", NULL };
    uint32_t child_pid = 0;
    CHECK_EQ(ops->spawn(NULL, sleep_argv, &child_pid), GT_OK);
    return child_pid;
}

/* Send `signal_number` to a long sleep and check reap reports it as the
 * cause: that signal, and exit code 0 (there was no exit code). */
static void check_signal_ends_sleep(int signal_number)
{
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    uint32_t child_pid = spawn_long_sleep(ops);
    int exit_code = -1;
    int reaped_signal = -1;

    CHECK_EQ(ops->kill(NULL, child_pid, signal_number), GT_OK);
    CHECK(reap_with_deadline(ops, child_pid, &exit_code, &reaped_signal));
    CHECK_EQ(reaped_signal, signal_number);
    CHECK_EQ(exit_code, 0);
}

/* ---- SRP-04: SIGKILL ends a child; reap says signal 9 ----
 * What the supervisor sends a hung child (step E4b). */
static void test_srp04_sigkill_reported(void)
{
    check_signal_ends_sleep(SIGKILL);
}

/* ---- SRP-05: SIGTERM ends a child; reap says signal 15 ----
 * What shutdown sends first (step E4c). /bin/sleep keeps SIGTERM's
 * default action, which ends the process. */
static void test_srp05_sigterm_reported(void)
{
    check_signal_ends_sleep(SIGTERM);
}

/* ---- SRP-06: reap never waits ----
 * With a child still running, reap returns at once with pid 0 ("nothing
 * has exited"), not blocking the supervisor's loop. After that child is
 * killed and collected there are no children at all (waitpid fails with
 * ECHILD), which is also just pid 0 and GT_OK, not an error. */
static void test_srp06_reap_never_waits(void)
{
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    uint32_t reaped_pid = 99;
    int exit_code = -1;
    int signal_number = -1;

    uint32_t child_pid = spawn_long_sleep(ops);
    CHECK_EQ(ops->reap(NULL, &reaped_pid, &exit_code, &signal_number), GT_OK);
    CHECK_EQ(reaped_pid, 0u);

    CHECK_EQ(ops->kill(NULL, child_pid, SIGKILL), GT_OK);
    CHECK(reap_with_deadline(ops, child_pid, &exit_code, &signal_number));

    reaped_pid = 99;
    CHECK_EQ(ops->reap(NULL, &reaped_pid, &exit_code, &signal_number), GT_OK);
    CHECK_EQ(reaped_pid, 0u);
}

/* ---- SRP-07: a child gets SIGTERM if the supervisor dies ----
 * A helper process stands in for a supervisor: it spawns a long sleep
 * with the real ops, sends the sleep's pid back through a pipe, waits
 * 200 ms (so the sleep is surely past its prctl), and exits. Because the
 * spawn asked for PR_SET_PDEATHSIG, the sleep must then get SIGTERM.
 *
 * An orphaned process normally goes to init, where this test couldn't
 * collect it. PR_SET_CHILD_SUBREAPER makes this test process take
 * orphans from below it instead, so reap can collect the sleep and show
 * it ended by SIGTERM. The test turns subreaper off again at the end. */
static void test_srp07_parent_death_sends_sigterm(void)
{
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    int pid_pipe[2];   /* [0] read end, [1] write end */
    uint32_t sleep_pid = 0;
    int exit_code = -1;
    int signal_number = -1;

    CHECK_EQ(prctl(PR_SET_CHILD_SUBREAPER, 1L, 0L, 0L, 0L), 0);
    CHECK_EQ(pipe(pid_pipe), 0);

    pid_t helper_pid = fork();
    if (helper_pid == 0) {
        /* The helper ("supervisor that dies"). _exit, not return: the
         * helper must not go on to run the rest of the test suite. */
        close(pid_pipe[0]);
        uint32_t started_pid = spawn_long_sleep(ops);
        ssize_t written = write(pid_pipe[1], &started_pid, sizeof started_pid);
        sleep_ms(200);
        _exit(written == (ssize_t)sizeof started_pid ? 0 : 1);
    }
    CHECK(helper_pid > 0);
    close(pid_pipe[1]);
    CHECK_EQ(read(pid_pipe[0], &sleep_pid, sizeof sleep_pid), (ssize_t)sizeof sleep_pid);
    close(pid_pipe[0]);
    int helper_status = 0;
    CHECK_EQ(waitpid(helper_pid, &helper_status, 0), helper_pid);

    CHECK(sleep_pid > 0);
    CHECK(reap_with_deadline(ops, sleep_pid, &exit_code, &signal_number));
    CHECK_EQ(signal_number, SIGTERM);

    CHECK_EQ(prctl(PR_SET_CHILD_SUBREAPER, 0L, 0L, 0L, 0L), 0);
}

/* ---- SRP-08: kill refuses dangerous or missing pids ----
 * A pid no process has (above Linux's largest, 4194304) is GT_ERR_IO.
 * Two pids must never reach kill() at all, because kill() gives them a
 * special meaning: 0 means "my whole process group", and UINT32_MAX turns
 * into -1 as a pid_t, which means "every process I may signal". Both are
 * GT_ERR_INVAL. Signal 0 is used throughout: it only checks whether the
 * signal could be sent and delivers nothing, so a missing guard fails
 * this test instead of signalling the test run. */
static void test_srp08_kill_refuses_bad_pids(void)
{
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    const uint32_t missing_pid = 0x7FFFFF00u;

    CHECK_EQ(ops->kill(NULL, missing_pid, 0), GT_ERR_IO);
    CHECK_EQ(ops->kill(NULL, 0u, 0), GT_ERR_INVAL);
    CHECK_EQ(ops->kill(NULL, UINT32_MAX, 0), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    {"SRP-01", "spawn runs the program; reap collects it", test_srp01_spawn_and_reap_true},
    {"SRP-02", "the exit code comes through", test_srp02_exit_code_passes_through},
    {"SRP-03", "a failed exec exits with 127", test_srp03_exec_failure_is_127},
    {"SRP-04", "SIGKILL ends a child; reap says signal 9", test_srp04_sigkill_reported},
    {"SRP-05", "SIGTERM ends a child; reap says signal 15", test_srp05_sigterm_reported},
    {"SRP-06", "reap never waits", test_srp06_reap_never_waits},
    {"SRP-07", "a child gets SIGTERM if the supervisor dies",
     test_srp07_parent_death_sends_sigterm},
    {"SRP-08", "kill refuses dangerous or missing pids", test_srp08_kill_refuses_bad_pids},
};

int main(void)
{
    return RUN_TESTS(tests);
}
