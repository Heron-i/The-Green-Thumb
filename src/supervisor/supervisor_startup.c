/* supervisor_startup: the descriptors supervisor_main opens before its
 * loop, and closing them again (see supervisor_startup.h).
 *
 * Purpose: start-up steps 2-4 (lock, sup.sock, wake pipes) and their
 * clean-up, kept apart from supervisor_main.c so they can be tested
 * against a real directory under /tmp. Each step prints why it failed and
 * returns 0; the order they run in stays in supervisor_main.c. */
#include "supervisor_startup.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "heartbeat.h"
#include "listen_sock.h"

/* Make a pipe whose ends are both non-blocking and close-on-exec. fcntl
 * F_SETFL sets the file's status flags (O_NONBLOCK); F_SETFD sets the
 * descriptor's own flags (FD_CLOEXEC). Returns 1 on success. */
static int make_wake_pipe(int pipe_fds[2])
{
    if (pipe(pipe_fds) != 0) {
        return 0;
    }
    /* Invariant: pipe_fds[0..end_index-1] are already non-blocking and
     * close-on-exec. */
    for (int end_index = 0; end_index < 2; end_index++) {
        if (fcntl(pipe_fds[end_index], F_SETFL, O_NONBLOCK) != 0
            || fcntl(pipe_fds[end_index], F_SETFD, FD_CLOEXEC) != 0) {
            return 0;
        }
    }
    return 1;
}

/* A failure leaves any pipe it did make in fds, for release to close. */
int gt_sup_open_wake_pipes(gt_sup_start_up_fds *fds)
{
    int made = make_wake_pipe(fds->child_exit_pipe) && make_wake_pipe(fds->stop_pipe);
    if (!made) {
        fprintf(stderr, "supervisor_main: can't make its pipes (%s)\n", strerror(errno));
    }
    return made;
}

void gt_sup_drain_wake_pipe(int read_fd)
{
    char wake_bytes[64];
    /* Invariant: every byte read so far has been thrown away. */
    while (read(read_fd, wake_bytes, sizeof wake_bytes) > 0) {
    }
}

/* gt_listen_lock leaves lock_fd untouched on failure. */
int gt_sup_take_lock(const char *sup_sock_path, gt_sup_start_up_fds *fds)
{
    int already_running = 0;
    int locked = gt_listen_lock(sup_sock_path, &fds->lock_fd, &already_running) == GT_OK;
    if (!locked) {
        fprintf(stderr, already_running ? "supervisor_main: already running on %s\n"
                                        : "supervisor_main: can't lock %s.lock\n",
                sup_sock_path);
    }
    return locked;
}

/* Delete a previous run's hub.state (see supervisor_startup.h). ENOENT
 * just means there was none, the usual fresh start. */
int gt_sup_remove_stale_state(const char *state_path)
{
    if (unlink(state_path) == 0) {
        return 1;
    }
    return errno == ENOENT ? 0 : -1;
}

/* Bind sup.sock. Call only while holding its lock: the lock proves no
 * other supervisor is alive, so a sup.sock file already there was left by
 * one that died, and is removed. `struct sockaddr_un` is a Unix-socket
 * address: a family field plus the path. Returns the socket, or -1. */
static int bind_sup_sock(const char *sup_sock_path)
{
    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    if (strlen(sup_sock_path) >= sizeof address.sun_path) {
        return -1;
    }
    strcpy(address.sun_path, sup_sock_path);

    unlink(sup_sock_path);   /* a dead supervisor's leftover, if any */
    int sup_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (sup_fd < 0) {
        return -1;
    }
    if (bind(sup_fd, (const struct sockaddr *)&address, sizeof address) != 0) {
        close(sup_fd);
        return -1;
    }
    return sup_fd;
}

/* setenv(name, value, 1) sets an environment variable (1 = replace any
 * old value); children started later inherit it. */
int gt_sup_open_sup_sock(const char *sup_sock_path, gt_sup_start_up_fds *fds)
{
    fds->sup_fd = bind_sup_sock(sup_sock_path);
    int opened = fds->sup_fd >= 0 && setenv(GT_HB_SOCK_ENV, sup_sock_path, 1) == 0;
    if (!opened) {
        fprintf(stderr, "supervisor_main: %s: can't bind (%s)\n", sup_sock_path,
                strerror(errno));
    }
    return opened;
}

/* Pipes first, then gt_listen_release, which closes sup.sock, removes its
 * file and drops the lock last, in that order. */
void gt_sup_release_start_up(const char *sup_sock_path, gt_sup_start_up_fds *fds)
{
    int *pipe_fds[] = { fds->child_exit_pipe, fds->stop_pipe };
    /* Invariant: every pipe end in pipe_fds[0..pipe_index-1] is closed. */
    for (size_t pipe_index = 0; pipe_index < 2; pipe_index++) {
        for (int end_index = 0; end_index < 2; end_index++) {
            if (pipe_fds[pipe_index][end_index] >= 0) {
                close(pipe_fds[pipe_index][end_index]);
            }
        }
    }
    gt_listen_release(sup_sock_path, fds->sup_fd, fds->lock_fd);
}
