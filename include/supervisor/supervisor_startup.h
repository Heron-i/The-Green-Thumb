#ifndef SUPERVISOR_STARTUP_H
#define SUPERVISOR_STARTUP_H

/* supervisor_startup: the descriptors supervisor_main opens before its
 * loop starts (Mechanism E, start-up steps 2-4), and closing them again.
 *
 *   2. take sup.sock's one-listener lock (listen_sock.h), so a second
 *      supervisor exits with "already running" and touches nothing;
 *   3. bind sup.sock (SOCK_DGRAM: each heartbeat is one datagram) and put
 *      its path in GT_SUP_SOCK, which every child inherits;
 *   4. make the two wake pipes: a signal handler writes one byte down a
 *      pipe to wake the poll() loop (the "self-pipe" trick).
 *
 * Each step prints why it failed to stderr and returns 0, so the caller can
 * chain them with `&&`. Every descriptor is close-on-exec, so children
 * don't inherit any of them. */

/* Every descriptor start-up opens. A descriptor is a small int the kernel
 * hands out for an open file, socket or pipe; -1 here means "not open".
 * Start every field at -1, so gt_sup_release_start_up can tell what to
 * close however far start-up got. A pipe is two descriptors: [0] is the
 * read end, [1] the write end. */
typedef struct {
    int lock_fd;              /* sup.sock.lock, held for the whole run */
    int sup_fd;               /* sup.sock: heartbeats arrive here */
    int child_exit_pipe[2];   /* SIGCHLD's wake pipe */
    int stop_pipe[2];         /* SIGTERM / SIGINT's wake pipe */
} gt_sup_start_up_fds;

/* Step 2: take sup.sock's lock into fds->lock_fd, or print why not
 * ("already running", or the lock file can't be opened). Returns 1 on
 * success, 0 on failure, leaving lock_fd untouched. */
int  gt_sup_take_lock(const char *sup_sock_path, gt_sup_start_up_fds *fds);

/* Step 2b: delete the hub state file a previous supervisor run left
 * (step 2 of SoakTargets.md's lost-reading paths). A hub restarted within
 * this run loads the state its dead predecessor saved; a new run must not
 * inherit an old run's counters. Call only while holding the lock, so a
 * second supervisor can never delete a running hub's file. Returns 1 if a
 * file was removed, 0 if none was there, -1 if it couldn't be removed
 * (errno says why). It never prints: the caller logs, and carries on
 * either way, because a stale file at worst makes the hub report a
 * sensor_restart its sensors' fresh counters would explain. */
int  gt_sup_remove_stale_state(const char *state_path);

/* Step 3: bind sup.sock into fds->sup_fd and set GT_SUP_SOCK to its path,
 * or print why not. Call only while holding the lock: a sup.sock file
 * already there was left by a supervisor that died, and is removed.
 * setenv runs only if the bind worked. Returns 1 on success, 0 on failure
 * (sup_fd is -1 if the bind failed; open, for release, if setenv did). */
int  gt_sup_open_sup_sock(const char *sup_sock_path, gt_sup_start_up_fds *fds);

/* Step 4: make both wake pipes, every end non-blocking (a handler's write
 * and the loop's drain never wait) and close-on-exec, or print why not.
 * Returns 1 on success, 0 on failure. */
int  gt_sup_open_wake_pipes(gt_sup_start_up_fds *fds);

/* Read and throw away every byte waiting in a wake pipe's read end: the
 * byte only meant "wake up", and the loop is awake. */
void gt_sup_drain_wake_pipe(int read_fd);

/* Close whatever start-up opened. Safe after a failure at any step:
 * descriptors still at -1 are skipped, and sup.sock is removed only if
 * this process bound it (sup_fd >= 0), so a failed lock never touches
 * another supervisor's socket. */
void gt_sup_release_start_up(const char *sup_sock_path, gt_sup_start_up_fds *fds);

#endif
