/* Unit tests for the supervisor's signal handlers
 * (src/supervisor/supervisor_signals.c): gt_sup_install_signals and
 * gt_sup_clear_signal_fds.
 *
 * Purpose: prove the self-pipe wake-ups supervisor_main's poll() loop
 * relies on. A real child's exit (SIGCHLD) puts a byte in the child-exit
 * pipe, and SIGCHLDs that merge into one byte still let every exit be
 * reaped. SIGTERM / SIGINT put a byte in the stop pipe only. A handler
 * never changes errno under the code it interrupted, even when its write
 * fails. The handlers don't restart poll() (no SA_RESTART), SIGPIPE is
 * ignored, and a child stopped by SIGSTOP wakes the loop but is never
 * reaped as an exit. Uses real pipes (gt_sup_open_wake_pipes) and real
 * short-lived programs (gt_sup_proc_ops_linux). Run under make test /
 * asan / memcheck. Implements SSG-01 through SSG-06.
 *
 * Every wait polls every 10 ms with a 2 s deadline, so a missing wake-up
 * fails the test instead of hanging it. Each test reaps every child it
 * starts and puts the old signal handlers back. Linux only.
 *
 * What these tests cannot prove: the loop itself (supervisor_main.c),
 * which the on-Pi kill -9 / kill -STOP runs check. */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "supervisor.h"
#include "supervisor_signals.h"
#include "supervisor_startup.h"

/* How long a wait keeps polling, and how often. */
#define WAIT_DEADLINE_MS 2000
#define WAIT_POLL_MS     10

/* The four signals gt_sup_install_signals changes, and what each one was
 * set to before, so a test can put them back. `struct sigaction` is the
 * kernel's description of how a signal is handled: the handler function
 * (or SIG_DFL / SIG_IGN) in sa_handler, plus option bits in sa_flags. */
static const int HANDLED_SIGNALS[] = { SIGCHLD, SIGTERM, SIGINT, SIGPIPE };
#define HANDLED_SIGNAL_COUNT (sizeof HANDLED_SIGNALS / sizeof HANDLED_SIGNALS[0])

/* One test's wake pipes and the handlers they replaced. */
typedef struct {
    gt_sup_start_up_fds fds;
    struct sigaction    saved[HANDLED_SIGNAL_COUNT];
} signal_fixture;

/* Save the old handlers, open both wake pipes and install the handlers on
 * them. Returns 1 on success, 0 (CHECK already failed) if the pipes
 * couldn't be made. */
static int fixture_open(signal_fixture *fixture)
{
    memset(fixture, 0, sizeof *fixture);
    fixture->fds.lock_fd = -1;
    fixture->fds.sup_fd = -1;
    fixture->fds.child_exit_pipe[0] = fixture->fds.child_exit_pipe[1] = -1;
    fixture->fds.stop_pipe[0] = fixture->fds.stop_pipe[1] = -1;

    /* Invariant: saved[0..signal_index-1] hold the old handlers. */
    for (size_t signal_index = 0; signal_index < HANDLED_SIGNAL_COUNT; signal_index++) {
        sigaction(HANDLED_SIGNALS[signal_index], NULL, &fixture->saved[signal_index]);
    }
    int opened = gt_sup_open_wake_pipes(&fixture->fds);
    CHECK(opened);
    if (opened) {
        gt_sup_install_signals(fixture->fds.child_exit_pipe[1], fixture->fds.stop_pipe[1]);
    }
    return opened;
}

/* Put the old handlers back, forget the write ends, and close the pipes. */
static void fixture_close(signal_fixture *fixture)
{
    /* Invariant: HANDLED_SIGNALS[0..signal_index-1] are back as they were. */
    for (size_t signal_index = 0; signal_index < HANDLED_SIGNAL_COUNT; signal_index++) {
        sigaction(HANDLED_SIGNALS[signal_index], &fixture->saved[signal_index], NULL);
    }
    gt_sup_clear_signal_fds();
    int *pipe_ends[] = { fixture->fds.child_exit_pipe, fixture->fds.stop_pipe };
    /* Invariant: every pipe end in pipe_ends[0..pipe_index-1] is closed. */
    for (size_t pipe_index = 0; pipe_index < 2; pipe_index++) {
        for (int end_index = 0; end_index < 2; end_index++) {
            if (pipe_ends[pipe_index][end_index] >= 0) {
                close(pipe_ends[pipe_index][end_index]);
            }
        }
    }
}

/* 1 if read_fd has a byte waiting within timeout_ms, else 0. A signal
 * that interrupts poll() (EINTR) is not a failure: poll again. */
static int readable_within(int read_fd, long timeout_ms)
{
    /* Invariant: elapsed_ms ms have passed with nothing to read. */
    for (long elapsed_ms = 0; elapsed_ms <= timeout_ms; elapsed_ms += WAIT_POLL_MS) {
        struct pollfd wait_for = { .fd = read_fd, .events = POLLIN, .revents = 0 };
        if (poll(&wait_for, 1, WAIT_POLL_MS) > 0 && (wait_for.revents & POLLIN)) {
            return 1;
        }
    }
    return 0;
}

/* 1 if read_fd has a byte waiting right now, else 0. */
static int readable_now(int read_fd)
{
    struct pollfd wait_for = { .fd = read_fd, .events = POLLIN, .revents = 0 };
    return poll(&wait_for, 1, 0) > 0 && (wait_for.revents & POLLIN);
}

/* Poll reap until `expected_pid` is collected or WAIT_DEADLINE_MS passes.
 * Returns 1 and fills the exit code and signal if it was collected. */
static int reap_with_deadline(const gt_sup_proc_ops *ops, uint32_t expected_pid,
                              int *exit_code_out, int *signal_number_out)
{
    /* Invariant: elapsed_ms ms have passed with expected_pid not reaped. */
    for (long elapsed_ms = 0; elapsed_ms < WAIT_DEADLINE_MS; elapsed_ms += WAIT_POLL_MS) {
        uint32_t reaped_pid = 0;
        CHECK_EQ(ops->reap(NULL, &reaped_pid, exit_code_out, signal_number_out), GT_OK);
        if (reaped_pid == expected_pid) {
            return 1;
        }
        CHECK_EQ(reaped_pid, 0u);
        poll(NULL, 0, WAIT_POLL_MS);   /* sleep 10 ms (a signal may cut it short) */
    }
    return 0;
}

/* ---- SSG-01: a child exiting writes to the child-exit pipe ----
 * /bin/true exits at once. Its SIGCHLD puts a byte in the child-exit pipe
 * (within 2 s) and none in the stop pipe; reap then collects it. */
static void test_ssg01_child_exit_wakes_loop(void)
{
    char *const true_argv[] = { "/bin/true", NULL };
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    signal_fixture fixture;
    if (!fixture_open(&fixture)) {
        return;
    }
    uint32_t child_pid = 0;
    int exit_code = -1;
    int signal_number = -1;

    CHECK_EQ(ops->spawn(NULL, true_argv, &child_pid), GT_OK);
    CHECK(readable_within(fixture.fds.child_exit_pipe[0], WAIT_DEADLINE_MS));
    CHECK(!readable_now(fixture.fds.stop_pipe[0]));
    CHECK(reap_with_deadline(ops, child_pid, &exit_code, &signal_number));
    CHECK_EQ(exit_code, 0);
    CHECK_EQ(signal_number, 0);
    fixture_close(&fixture);
}

/* How many children SSG-02 starts at once. */
#define BURST_CHILDREN 3

/* ---- SSG-02: three quick exits: one drain, reap gets all 3 ----
 * Three /bin/true children exit close together; Linux may merge their
 * SIGCHLDs. Each time the pipe wakes us, it is drained once and reap is
 * called until it has nothing more, as supervisor_main's loop does. All
 * three pids are collected, each once, and nothing is left afterwards. */
static void test_ssg02_merged_exits_all_reaped(void)
{
    char *const true_argv[] = { "/bin/true", NULL };
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    signal_fixture fixture;
    if (!fixture_open(&fixture)) {
        return;
    }
    uint32_t child_pids[BURST_CHILDREN] = { 0 };
    int collected[BURST_CHILDREN] = { 0 };
    int collected_count = 0;

    /* Invariant: child_pids[0..child_index-1] have been started. */
    for (int child_index = 0; child_index < BURST_CHILDREN; child_index++) {
        CHECK_EQ(ops->spawn(NULL, true_argv, &child_pids[child_index]), GT_OK);
    }

    /* Invariant: collected_count children have been reaped, each once. */
    for (long elapsed_ms = 0; elapsed_ms < WAIT_DEADLINE_MS && collected_count < BURST_CHILDREN;
         elapsed_ms += WAIT_POLL_MS) {
        if (!readable_within(fixture.fds.child_exit_pipe[0], WAIT_POLL_MS)) {
            continue;
        }
        gt_sup_drain_wake_pipe(fixture.fds.child_exit_pipe[0]);
        uint32_t reaped_pid = 0;
        int exit_code = 0;
        int signal_number = 0;
        /* Invariant: every pid reap has handed out so far was counted. */
        while (ops->reap(NULL, &reaped_pid, &exit_code, &signal_number) == GT_OK
               && reaped_pid != 0) {
            for (int child_index = 0; child_index < BURST_CHILDREN; child_index++) {
                if (child_pids[child_index] == reaped_pid) {
                    collected[child_index]++;
                    collected_count++;
                }
            }
        }
    }

    CHECK_EQ(collected_count, BURST_CHILDREN);
    for (int child_index = 0; child_index < BURST_CHILDREN; child_index++) {
        CHECK_EQ(collected[child_index], 1);
    }
    uint32_t leftover_pid = 1;
    int leftover_exit_code = 0;
    int leftover_signal = 0;
    CHECK_EQ(ops->reap(NULL, &leftover_pid, &leftover_exit_code, &leftover_signal), GT_OK);
    CHECK_EQ(leftover_pid, 0u);
    fixture_close(&fixture);
}

/* ---- SSG-03: SIGTERM/SIGINT go to the stop pipe only ----
 * raise() sends a signal to this process. Each of SIGTERM and SIGINT
 * (systemctl stop, Ctrl-C) puts a byte in the stop pipe and none in the
 * child-exit pipe. */
static void test_ssg03_stop_signals_stop_pipe(void)
{
    const int stop_signals[] = { SIGTERM, SIGINT };
    signal_fixture fixture;
    if (!fixture_open(&fixture)) {
        return;
    }

    /* Invariant: every signal in stop_signals[0..signal_index-1] woke the
     * stop pipe only, and the pipe was emptied after it. */
    for (size_t signal_index = 0; signal_index < 2; signal_index++) {
        CHECK_EQ(raise(stop_signals[signal_index]), 0);
        CHECK(readable_within(fixture.fds.stop_pipe[0], WAIT_DEADLINE_MS));
        CHECK(!readable_now(fixture.fds.child_exit_pipe[0]));
        gt_sup_drain_wake_pipe(fixture.fds.stop_pipe[0]);
    }
    fixture_close(&fixture);
}

/* ---- SSG-04: the handlers leave errno unchanged ----
 * errno is the global that system calls set to say why they failed. The
 * stop pipe is filled until a write would block, so the handler's own
 * write fails with EAGAIN. errno is set to EDOM (an arbitrary value
 * nothing here sets), SIGTERM is raised, and errno must still be EDOM
 * afterwards: the handler put it back. A full pipe still counts as woken. */
static void test_ssg04_errno_preserved(void)
{
    signal_fixture fixture;
    if (!fixture_open(&fixture)) {
        return;
    }
    char filler[512];
    memset(filler, 'f', sizeof filler);
    /* Invariant: every write so far fit in the pipe. The pipe end is
     * non-blocking, so the loop ends with EAGAIN once the pipe is full. */
    while (write(fixture.fds.stop_pipe[1], filler, sizeof filler) > 0) {
        /* keep filling */
    }
    /* Invariant: as above; a last gap smaller than filler is filled one
     * byte at a time. */
    while (write(fixture.fds.stop_pipe[1], filler, 1) > 0) {
        /* keep filling */
    }

    errno = EDOM;
    raise(SIGTERM);
    CHECK_EQ(errno, EDOM);
    CHECK(readable_now(fixture.fds.stop_pipe[0]));
    fixture_close(&fixture);
}

/* ---- SSG-05: no SA_RESTART on SIGCHLD; SIGPIPE ignored ----
 * After install, SIGCHLD, SIGTERM and SIGINT each have a real handler
 * (not SIG_DFL or SIG_IGN) without SA_RESTART, so a signal makes poll()
 * return at once (EINTR) instead of waiting out its 100 ms. SIGPIPE is
 * SIG_IGN, so a stray one can never kill the supervisor. */
static void test_ssg05_handler_flags(void)
{
    const int woken_signals[] = { SIGCHLD, SIGTERM, SIGINT };
    signal_fixture fixture;
    if (!fixture_open(&fixture)) {
        return;
    }

    /* Invariant: woken_signals[0..signal_index-1] were set up correctly. */
    for (size_t signal_index = 0; signal_index < 3; signal_index++) {
        struct sigaction current;
        CHECK_EQ(sigaction(woken_signals[signal_index], NULL, &current), 0);
        CHECK(current.sa_handler != SIG_DFL);
        CHECK(current.sa_handler != SIG_IGN);
        CHECK_EQ(current.sa_flags & SA_RESTART, 0);
    }
    struct sigaction pipe_action;
    CHECK_EQ(sigaction(SIGPIPE, NULL, &pipe_action), 0);
    CHECK(pipe_action.sa_handler == SIG_IGN);
    fixture_close(&fixture);
}

/* ---- SSG-06: a SIGSTOPped child wakes the loop, reaps as pid 0 ----
 * The on-Pi hang test stops a child with SIGSTOP. Linux sends SIGCHLD
 * for a stop too (the handler is installed without SA_NOCLDSTOP), so the
 * loop wakes, but reap does not report the stopped child as an exit: the
 * supervisor keeps watching it and the heartbeat timeout kills it. The
 * test then SIGKILLs it and reaps it (signal 9) to clean up. */
static void test_ssg06_stopped_child_not_exit(void)
{
    char *const sleep_argv[] = { "/bin/sleep", "5", NULL };
    const gt_sup_proc_ops *ops = gt_sup_proc_ops_linux();
    signal_fixture fixture;
    if (!fixture_open(&fixture)) {
        return;
    }
    uint32_t child_pid = 0;
    int exit_code = -1;
    int signal_number = -1;

    CHECK_EQ(ops->spawn(NULL, sleep_argv, &child_pid), GT_OK);
    CHECK_EQ(ops->kill(NULL, child_pid, SIGSTOP), GT_OK);
    CHECK(readable_within(fixture.fds.child_exit_pipe[0], WAIT_DEADLINE_MS));
    gt_sup_drain_wake_pipe(fixture.fds.child_exit_pipe[0]);

    uint32_t reaped_pid = 1;
    CHECK_EQ(ops->reap(NULL, &reaped_pid, &exit_code, &signal_number), GT_OK);
    CHECK_EQ(reaped_pid, 0u);

    CHECK_EQ(ops->kill(NULL, child_pid, SIGKILL), GT_OK);
    CHECK(reap_with_deadline(ops, child_pid, &exit_code, &signal_number));
    CHECK_EQ(signal_number, SIGKILL);
    fixture_close(&fixture);
}

static const test_case_t tests[] = {
    {"SSG-01", "a child exit writes to the child-exit pipe", test_ssg01_child_exit_wakes_loop},
    {"SSG-02", "three quick exits: reap collects all 3", test_ssg02_merged_exits_all_reaped},
    {"SSG-03", "SIGTERM/SIGINT go to the stop pipe only", test_ssg03_stop_signals_stop_pipe},
    {"SSG-04", "the handlers leave errno unchanged", test_ssg04_errno_preserved},
    {"SSG-05", "no SA_RESTART; SIGPIPE ignored", test_ssg05_handler_flags},
    {"SSG-06", "a SIGSTOPped child is not reaped as exit", test_ssg06_stopped_child_not_exit},
};

int main(void)
{
    return RUN_TESTS(tests);
}
