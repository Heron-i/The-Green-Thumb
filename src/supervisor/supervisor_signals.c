/* The supervisor's signal handlers (supervisor_signals.h).
 *
 * Purpose: turn SIGCHLD, SIGTERM and SIGINT into one byte down a wake
 * pipe, so supervisor_main's poll() loop wakes and does the real work
 * outside the handler. Moved here unchanged from supervisor_main.c so
 * tests/supervisor/test_sup_signals.c can check them with real signals. */
#include "supervisor_signals.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

/* The write ends of the two self-pipes, for the signal handlers. File
 * scope (`static`) because a handler gets only the signal number, so this
 * is the only way to tell it where to write. */
static int child_exit_write_fd = -1;
static int stop_write_fd = -1;

/* Write one byte to `fd` from a signal handler. errno is saved and
 * restored, because write() may change it under the interrupted code. A
 * full pipe already holds a wake-up byte, so a failed write loses nothing. */
static void write_wake_byte(int fd)
{
    int saved_errno = errno;
    const char wake_byte = 'w';
    if (fd >= 0 && write(fd, &wake_byte, 1) < 0) {
        /* nothing more a signal handler can do */
    }
    errno = saved_errno;
}

/* SIGCHLD: a child has exited; wake the loop so it is reaped at once. */
static void on_child_exit_signal(int signum)
{
    (void)signum;
    write_wake_byte(child_exit_write_fd);
}

/* SIGTERM / SIGINT: wake the loop to start the shutdown. */
static void on_stop_signal(int signum)
{
    (void)signum;
    write_wake_byte(stop_write_fd);
}

/* Install the handlers (supervisor_signals.h). No SA_RESTART, so poll()
 * returns EINTR and the loop goes round at once. SIGPIPE is ignored (the
 * supervisor writes to no sockets, but a stray SIGPIPE must never kill
 * it); children get it back to default before exec (supervisor_proc.c). */
void gt_sup_install_signals(int child_exit_fd, int stop_fd)
{
    child_exit_write_fd = child_exit_fd;
    stop_write_fd = stop_fd;

    struct sigaction action;
    memset(&action, 0, sizeof action);
    sigemptyset(&action.sa_mask);
    action.sa_handler = on_child_exit_signal;
    sigaction(SIGCHLD, &action, NULL);
    action.sa_handler = on_stop_signal;
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    signal(SIGPIPE, SIG_IGN);
}

/* Forget both write ends (supervisor_signals.h). */
void gt_sup_clear_signal_fds(void)
{
    child_exit_write_fd = -1;
    stop_write_fd = -1;
}
