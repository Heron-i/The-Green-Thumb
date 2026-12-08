/* Unit tests for running a send as a child process
 * (src/notify/sms_spawn.c), with real short-lived /bin/sh scripts in place
 * of curl (as tests/supervisor/test_sup_reap.c does for the supervisor).
 *
 * Purpose: "SMS delivery must not block or interfere with sensor
 * collection" and "use bounded timeouts". plant_notify must beat its
 * heartbeat every second whatever the network does, so a send must never
 * be waited on, must be killed if it hangs, and must not hold on to the
 * notifier's open files. The rules (sms_spawn.h): start hands the child
 * its standard input in full and returns at once; poll never blocks, keeps
 * what the child printed, reaps it and reports how it ended; a child that
 * runs kill_after_us is SIGKILLed and reported timed out; cancel kills and
 * reaps at once; the child gets no other open files. Run under make test /
 * asan / memcheck. Implements SSP-01 through SSP-07. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "ipc.h"
#include "sms_curl.h"
#include "sms_spawn.h"

#define MS_US       1000ull
#define SEC_US      1000000ull
#define WAIT_MAX_US (5u * SEC_US)   /* a test gives up waiting after this */

/* The monotonic clock in microseconds. */
static uint64_t mono_now_us(void)
{
    struct timespec now;   /* seconds + nanoseconds */
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * SEC_US + (uint64_t)now.tv_nsec / 1000u;
}

/* Sleep 2 ms. */
static void nap(void)
{
    struct timespec pause = { .tv_sec = 0, .tv_nsec = 2000000L };
    nanosleep(&pause, NULL);
}

/* Start `/bin/sh -c script` with `input` on its standard input, killed
 * after kill_after_us. */
static gt_status start_script(gt_sms_child *child, const char *script, const char *input,
                              uint64_t kill_after_us)
{
    char *const argv[] = { (char *)"/bin/sh", (char *)"-c", (char *)script, NULL };
    memset(child, 0, sizeof *child);
    return gt_sms_spawn_start(child, argv, input, strlen(input), mono_now_us(), kill_after_us);
}

/* Poll until the child ends (or WAIT_MAX_US): 1 if it ended. *polls_out
 * counts the polls that said "still running". */
static int run_to_end(gt_sms_child *child, gt_sms_outcome *outcome, uint32_t *polls_out)
{
    uint64_t give_up_us = mono_now_us() + WAIT_MAX_US;
    uint32_t polls = 0;
    /* Invariant: every poll so far said "still running" (polls of them). */
    while (mono_now_us() < give_up_us) {
        if (gt_sms_spawn_poll(child, mono_now_us(), outcome)) {
            if (polls_out != NULL) {
                *polls_out = polls;
            }
            return 1;
        }
        polls++;
        nap();
    }
    gt_sms_spawn_cancel(child);
    return 0;
}

/* 1 if `pid` is no longer a child of this process (it has been reaped). */
static int reaped(pid_t pid)
{
    return waitpid(pid, NULL, WNOHANG) < 0 && errno == ECHILD;
}

/* ---- SSP-01: a send that succeeds ----
 * The script reads its input and prints 201: ended, exited 0, HTTP 201,
 * classified SENT; reaped, pipe closed, not running. */
static void test_ssp01_success(void)
{
    gt_sms_child child;
    gt_sms_outcome outcome;
    memset(&outcome, 0, sizeof outcome);

    CHECK_EQ(start_script(&child, "cat >/dev/null; printf 201", "options", 25u * SEC_US), GT_OK);
    CHECK_EQ(child.running, 1);
    pid_t pid = child.pid;
    CHECK(run_to_end(&child, &outcome, NULL));

    CHECK_EQ(outcome.exited, 1);
    CHECK_EQ(outcome.exit_code, 0);
    CHECK_EQ(outcome.timed_out, 0);
    CHECK_EQ(outcome.http_code, 201);
    CHECK_EQ(gt_sms_classify(&outcome, NULL), GT_OUTBOX_RESULT_SENT);
    CHECK_EQ(child.running, 0);
    CHECK_EQ(child.stdout_fd, -1);
    CHECK(reaped(pid));
}

/* ---- SSP-02: the whole input arrives ----
 * 3000 bytes of input (the options are about 600): the script counts the
 * bytes it got and prints the count. */
static void test_ssp02_input_arrives(void)
{
    static char input[3001];
    memset(input, 'k', 3000u);
    input[3000] = '\0';
    gt_sms_child child;
    gt_sms_outcome outcome;

    CHECK_EQ(start_script(&child, "wc -c | tr -d ' '", input, 25u * SEC_US), GT_OK);
    CHECK(run_to_end(&child, &outcome, NULL));
    CHECK(strcmp(child.output, "3000\n") == 0);
    CHECK_EQ(outcome.http_code, 0);
}

/* ---- SSP-03: a failing exit code is reported ----
 * The script exits 6 (curl's "couldn't resolve host"): exited, code 6,
 * classified RETRY. */
static void test_ssp03_exit_code(void)
{
    gt_sms_child child;
    gt_sms_outcome outcome;

    CHECK_EQ(start_script(&child, "exit 6", "", 25u * SEC_US), GT_OK);
    CHECK(run_to_end(&child, &outcome, NULL));
    CHECK_EQ(outcome.exited, 1);
    CHECK_EQ(outcome.exit_code, 6);
    CHECK_EQ(gt_sms_classify(&outcome, NULL), GT_OUTBOX_RESULT_RETRY);
}

/* ---- SSP-04: a hung send is killed, and poll never waited ----
 * The script sleeps 5 s; kill after 200 ms. It ends well inside 5 s,
 * timed out, not exited normally; the polls said "running" in between (so
 * poll returned at once each time); classified RETRY "timeout". */
static void test_ssp04_hung_send_killed(void)
{
    gt_sms_child child;
    gt_sms_outcome outcome;
    uint32_t polls = 0;
    uint64_t started_us = mono_now_us();

    CHECK_EQ(start_script(&child, "exec sleep 5", "", 200u * MS_US), GT_OK);
    pid_t pid = child.pid;
    CHECK(run_to_end(&child, &outcome, &polls));

    uint64_t took_us = mono_now_us() - started_us;
    CHECK(took_us >= 200u * MS_US);
    CHECK(took_us < 3u * SEC_US);
    CHECK(polls > 10u);
    CHECK_EQ(outcome.timed_out, 1);
    CHECK_EQ(outcome.exited, 0);
    const char *reason = NULL;
    CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_RETRY);
    CHECK(reason != NULL && strcmp(reason, "timeout") == 0);
    CHECK(reaped(pid));
}

/* ---- SSP-05: a program that can't be run exits 127 ---- */
static void test_ssp05_missing_program(void)
{
    char *const argv[] = { (char *)"/nonexistent/curl", (char *)"-K", (char *)"-", NULL };
    gt_sms_child child;
    gt_sms_outcome outcome;
    memset(&child, 0, sizeof child);

    CHECK_EQ(gt_sms_spawn_start(&child, argv, "x", 1u, mono_now_us(), 25u * SEC_US), GT_OK);
    CHECK(run_to_end(&child, &outcome, NULL));
    CHECK_EQ(outcome.exited, 1);
    CHECK_EQ(outcome.exit_code, 127);
}

/* ---- SSP-06: cancel kills and reaps at once; the child gets no files ----
 * A sleeping child cancelled: not running, pipe closed, reaped. A file
 * this process has open without close-on-exec is not open in the child:
 * the script prints 1 if it can see that descriptor, 0 if not. */
static void test_ssp06_cancel_and_no_leaked_files(void)
{
    gt_sms_child child;
    CHECK_EQ(start_script(&child, "exec sleep 5", "", 25u * SEC_US), GT_OK);
    pid_t pid = child.pid;
    gt_sms_spawn_cancel(&child);
    CHECK_EQ(child.running, 0);
    CHECK_EQ(child.stdout_fd, -1);
    CHECK(reaped(pid));
    gt_sms_spawn_cancel(&child);   /* again: a no-op */

    int leaked_fd = open("/dev/null", O_RDONLY);   /* no O_CLOEXEC on purpose */
    CHECK(leaked_fd > 2);
    char script[96];
    snprintf(script, sizeof script, "if [ -e /proc/self/fd/%d ]; then printf 1; else printf 0; fi",
             leaked_fd);
    gt_sms_outcome outcome;
    CHECK_EQ(start_script(&child, script, "", 25u * SEC_US), GT_OK);
    CHECK(run_to_end(&child, &outcome, NULL));
    CHECK(strcmp(child.output, "0") == 0);
    close(leaked_fd);
}

/* ---- SSP-07: bad arguments ----
 * start: NULL child or argv, empty argv, input over 4096 bytes, a 0 kill
 * time, or a child already running: GT_ERR_INVAL. poll and cancel on a
 * child not running, or NULL: 0 / nothing. */
static void test_ssp07_bad_args(void)
{
    char *const argv[] = { (char *)"/bin/sh", (char *)"-c", (char *)"exit 0", NULL };
    char *const empty_argv[] = { NULL };
    static char big[GT_SMS_STDIN_MAX + 1u];
    gt_sms_child child;
    gt_sms_outcome outcome;
    memset(&child, 0, sizeof child);
    uint64_t now_us = mono_now_us();

    CHECK_EQ(gt_sms_spawn_start(NULL, argv, "", 0u, now_us, SEC_US), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_spawn_start(&child, NULL, "", 0u, now_us, SEC_US), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_spawn_start(&child, empty_argv, "", 0u, now_us, SEC_US), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_spawn_start(&child, argv, big, sizeof big, now_us, SEC_US), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_spawn_start(&child, argv, "", 0u, now_us, 0u), GT_ERR_INVAL);
    CHECK_EQ(child.running, 0);
    CHECK_EQ(gt_sms_spawn_poll(&child, now_us, &outcome), 0);

    CHECK_EQ(gt_sms_spawn_start(&child, argv, "", 0u, now_us, SEC_US), GT_OK);
    CHECK_EQ(gt_sms_spawn_start(&child, argv, "", 0u, now_us, SEC_US), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_spawn_poll(&child, now_us, NULL), 0);
    CHECK_EQ(gt_sms_spawn_poll(NULL, now_us, &outcome), 0);
    CHECK(run_to_end(&child, &outcome, NULL));
    gt_sms_spawn_cancel(NULL);
}

static const test_case_t tests[] = {
    { "SSP-01", "a send that succeeds",                     test_ssp01_success },
    { "SSP-02", "the whole input arrives",                  test_ssp02_input_arrives },
    { "SSP-03", "a failing exit code is reported",          test_ssp03_exit_code },
    { "SSP-04", "hung send killed; poll never waited",      test_ssp04_hung_send_killed },
    { "SSP-05", "a program that can't run exits 127",       test_ssp05_missing_program },
    { "SSP-06", "cancel reaps at once; no leaked files",    test_ssp06_cancel_and_no_leaked_files },
    { "SSP-07", "bad arguments",                            test_ssp07_bad_args },
};

int main(void)
{
    return RUN_TESTS(tests);
}
