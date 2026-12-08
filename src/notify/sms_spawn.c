/* Running one send (curl) as a child process (see sms_spawn.h).
 *
 * Purpose: the only notifier code that makes process system calls, so a
 * hung network can never stall plant_notify's loop or its heartbeat: the
 * child is started, looked in on without waiting, and killed if it runs
 * too long. The same fork / exec rules as src/supervisor/supervisor_proc.c.
 * Tested with real short-lived /bin/sh scripts (test_sms_spawn.c).
 *
 * Linux only: prctl(PR_SET_PDEATHSIG). */
#include "sms_spawn.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define EXEC_FAILED_CODE 127   /* what a shell reports for "command not found" */
#define CLOSE_FDS_MAX    65536L

/* Close both ends of a pipe that are still open. */
static void close_pipe(int pipe_fds[2])
{
    if (pipe_fds[0] >= 0) {
        close(pipe_fds[0]);
    }
    if (pipe_fds[1] >= 0) {
        close(pipe_fds[1]);
    }
}

/* pipe() with close-on-exec on both ends, so neither leaks into a program
 * this process runs later (POSIX has no pipe2). 1 on success. */
static int make_pipe(int pipe_fds[2])
{
    pipe_fds[0] = pipe_fds[1] = -1;
    if (pipe(pipe_fds) != 0) {
        pipe_fds[0] = pipe_fds[1] = -1;
        return 0;
    }
    if (fcntl(pipe_fds[0], F_SETFD, FD_CLOEXEC) != 0
        || fcntl(pipe_fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        close_pipe(pipe_fds);
        pipe_fds[0] = pipe_fds[1] = -1;
        return 0;
    }
    return 1;
}

/* Write all `len` bytes to fd. The text is at most GT_SMS_STDIN_MAX bytes,
 * far below a pipe's 64 KiB, so this never waits. 1 on success. */
static int write_all(int fd, const char *text, size_t len)
{
    size_t done = 0;
    /* Invariant: text[0..done-1] are written. */
    while (done < len) {
        ssize_t written = write(fd, &text[done], len - done);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return 0;
        }
        done += (size_t)written;
    }
    return 1;
}

/* In the child, between fork and exec: only calls that are safe there,
 * and _exit (never exit) on failure. */
static void run_child(char *const argv[], int stdin_fd, int stdout_fd, pid_t parent_pid)
{
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
    sigset_t no_signals;
    sigemptyset(&no_signals);
    sigprocmask(SIG_SETMASK, &no_signals, NULL);

    /* Die with plant_notify; if it already died, don't start at all. */
    prctl(PR_SET_PDEATHSIG, (unsigned long)SIGKILL, 0UL, 0UL, 0UL);
    if (getppid() != parent_pid) {
        _exit(EXEC_FAILED_CODE);
    }

    int null_fd = open("/dev/null", O_WRONLY);
    if (dup2(stdin_fd, STDIN_FILENO) < 0 || dup2(stdout_fd, STDOUT_FILENO) < 0
        || null_fd < 0 || dup2(null_fd, STDERR_FILENO) < 0) {
        _exit(EXEC_FAILED_CODE);
    }
    /* Every other file (the heartbeat socket, log files ...) stays out of
     * the child, whether or not it was opened close-on-exec. */
    long open_max = sysconf(_SC_OPEN_MAX);
    if (open_max < 0 || open_max > CLOSE_FDS_MAX) {
        open_max = CLOSE_FDS_MAX;
    }
    /* Invariant: descriptors 3..fd-1 are closed. */
    for (long fd = STDERR_FILENO + 1; fd < open_max; fd++) {
        close((int)fd);
    }
    execv(argv[0], argv);
    _exit(EXEC_FAILED_CODE);   /* only reached if execv failed */
}

gt_status gt_sms_spawn_start(gt_sms_child *child, char *const argv[], const char *stdin_text,
                             size_t stdin_len, uint64_t mono_now_us, uint64_t kill_after_us)
{
    if (child == NULL || child->running || argv == NULL || argv[0] == NULL
        || stdin_len > GT_SMS_STDIN_MAX || (stdin_len > 0 && stdin_text == NULL)
        || kill_after_us == 0) {
        return GT_ERR_INVAL;
    }
    int stdin_pipe[2];
    int stdout_pipe[2];
    if (!make_pipe(stdin_pipe)) {
        return GT_ERR_IO;
    }
    if (!make_pipe(stdout_pipe)) {
        close_pipe(stdin_pipe);
        return GT_ERR_IO;
    }
    /* The whole input goes in first and the write end is closed, so the
     * child reads it all and then end-of-file. */
    int input_ok = write_all(stdin_pipe[1], stdin_text, stdin_len);
    close(stdin_pipe[1]);
    stdin_pipe[1] = -1;
    if (!input_ok || fcntl(stdout_pipe[0], F_SETFL, O_NONBLOCK) != 0) {
        close_pipe(stdin_pipe);
        close_pipe(stdout_pipe);
        return GT_ERR_IO;
    }

    pid_t parent_pid = getpid();
    pid_t child_pid = fork();   /* returns twice: 0 in the child, its pid here */
    if (child_pid < 0) {
        close_pipe(stdin_pipe);
        close_pipe(stdout_pipe);
        return GT_ERR_IO;
    }
    if (child_pid == 0) {
        run_child(argv, stdin_pipe[0], stdout_pipe[1], parent_pid);
    }
    close(stdin_pipe[0]);
    close(stdout_pipe[1]);

    memset(child, 0, sizeof *child);
    child->running = 1;
    child->pid = child_pid;
    child->stdout_fd = stdout_pipe[0];
    child->started_mono_us = mono_now_us;
    child->kill_after_us = kill_after_us;
    return GT_OK;
}

/* Read whatever the child has printed so far, without waiting. Bytes past
 * the output buffer are read and thrown away. */
static void drain_output(gt_sms_child *child)
{
    char chunk[256];
    /* Invariant: everything read so far is kept (up to the buffer) or dropped. */
    for (;;) {
        ssize_t got = read(child->stdout_fd, chunk, sizeof chunk);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            return;   /* nothing more now (EAGAIN), end of file, or an error */
        }
        size_t room = GT_SMS_OUTPUT_MAX - 1u - child->output_len;
        size_t keep = (size_t)got < room ? (size_t)got : room;
        memcpy(&child->output[child->output_len], chunk, keep);
        child->output_len += keep;
        child->output[child->output_len] = '\0';
    }
}

/* The run is over: close the pipe and mark it ended. */
static void finish(gt_sms_child *child)
{
    if (child->stdout_fd >= 0) {
        close(child->stdout_fd);
        child->stdout_fd = -1;
    }
    child->running = 0;
}

int gt_sms_spawn_poll(gt_sms_child *child, uint64_t mono_now_us, gt_sms_outcome *outcome_out)
{
    if (child == NULL || outcome_out == NULL || !child->running) {
        return 0;
    }
    drain_output(child);
    if (!child->killed && mono_now_us >= child->started_mono_us
        && mono_now_us - child->started_mono_us >= child->kill_after_us) {
        kill(child->pid, SIGKILL);
        child->killed = 1;
    }
    int wait_status = 0;
    pid_t waited = waitpid(child->pid, &wait_status, WNOHANG);
    if (waited == 0 || (waited < 0 && errno == EINTR)) {
        return 0;   /* still running */
    }
    drain_output(child);
    finish(child);
    gt_sms_outcome outcome = { .timed_out = child->killed };
    if (waited > 0 && WIFEXITED(wait_status)) {
        outcome.exited = 1;
        outcome.exit_code = WEXITSTATUS(wait_status);
    }
    outcome.http_code = gt_sms_parse_http_code(child->output, child->output_len);
    *outcome_out = outcome;
    return 1;
}

void gt_sms_spawn_cancel(gt_sms_child *child)
{
    if (child == NULL || !child->running) {
        return;
    }
    kill(child->pid, SIGKILL);
    /* SIGKILL can't be caught, so this wait is short. */
    while (waitpid(child->pid, NULL, 0) < 0 && errno == EINTR) {
        /* a signal cut the wait short: wait again */
    }
    finish(child);
}
