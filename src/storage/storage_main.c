/* storage_main: the storage process (DESIGN.md Mechanism D).
 *
 * Purpose: wire the tested pieces together into one long-running process.
 * Every decision lives in the library (storage*.c, storage_server.c,
 * storage_flusher.c, listen_sock.c); this file only orders the start-up,
 * owns the threads and signals, and prints log lines. Start-up order:
 *   1. Take the one-listener lock for the socket path FIRST. It guards the
 *      log as well as the socket: two storage processes recovering and
 *      appending to one segment would corrupt it. A second copy exits
 *      with "already running" and touches nothing. Then make the log
 *      directory if needed and take a second lock inside it,
 *      "<log dir>/.lock" (PF-22): a lock belongs to a file, so deleting
 *      the run directory would let a second storage take a fresh socket
 *      lock, but never this one. It is closed after storage is closed.
 *   2. Open storage. Recovery runs here, before any data can arrive
 *      (DESIGN.md "recovery runs before storage.sock accepts any data").
 *      On an empty log with an unsynced clock it first waits up to 120 s
 *      for the clock, so the first segment isn't named 1970 (PF-20).
 *   3. Bind storage.sock: only now can the hub connect.
 *   4. Start the flush thread, then run the rx loop on this thread.
 * On SIGTERM or SIGINT the handler only sets a flag and writes one byte to
 * a pipe (all a signal handler may safely do); the rx loop wakes, takes the
 * frames already sent and returns; the flush thread is joined; then a
 * clean shutdown (final flush + marker), close, and the socket and lock
 * are released.
 *
 * After the rx loop returns, gt_storage_wake ends the flush thread's wait
 * so it sees the stop at once.
 *
 * -n N and -t T_SECONDS set when a flush is due (default 64 records and
 * 60 s), so DESIGN.md's (N, T) experiment runs on one build (PF-11);
 * storage_start logs them as batch_n and batch_t_s. -c CAP shrinks the
 * pending buffer below 1 MB for the small-test-cap outage run
 * (SoakTargets.md C1); storage_start logs it as cap.
 *
 * Recovery timing (DESIGN.md Recovery time, SoakTargets.md C1):
 * storage_start's recover_ms is the time from process start until open
 * and its recovery returned, and one first_accept line gives the time
 * from start (since_start_ms) and from recovery done (since_scan_ms) to
 * the first record accepted, checked once per rx pass.
 *
 * Log lines go to stderr in gt_log_format's format, component "storage"
 * (the shared sink, PF-18). The heartbeat to sup.sock (Mechanism E, step
 * E7) is off unless the supervisor set GT_SUP_SOCK. The first beat goes
 * out right after the lock, then once a second through the clock wait,
 * then from the rx thread's per-pass hook (PF-10: never the flush thread,
 * which can sit in a slow fsync). Its stall_ms is how long the flush
 * thread has gone without finishing a pass, so the supervisor can tell a
 * slow flush from a stuck one (heartbeat_stalled after 30 s).
 *
 * Usage: storage_main [-n N] [-t T_SECONDS] [-c CAP] /var/lib/plantpi /run/plantpi/storage.sock */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "gt_clock.h"
#include "gt_log.h"
#include "heartbeat.h"
#include "listen_sock.h"
#include "storage.h"
#include "storage_args.h"
#include "storage_clock_wait.h"
#include "storage_run_log.h"
#include "storage_server.h"

#define LISTEN_BACKLOG 4

/* Set by the signal handler, read by both threads. */
static atomic_int stop_requested;
/* The write end of the stop pipe, for the signal handler. */
static int stop_write_fd = -1;

/* The log callback: one gt_log_format line on stderr. */
static void log_line(void *log_ctx, gt_log_level level, const char *event, const char *fields)
{
    (void)log_ctx;
    char line[GT_LOG_LINE_MAX];
    /* Designated initializers: each field is set by name. */
    gt_log_entry entry = { .timestamp_us = gt_wall_us(), .level = level, .component = "storage",
                           .event = event, .fields = fields };
    if (gt_log_format(line, sizeof line, &entry) == GT_OK) {
        fprintf(stderr, "%s\n", line);
    }
}

/* SIGTERM / SIGINT: set the flag and wake the rx loop's poll(). errno is
 * saved and restored, because write() may change it under the code the
 * signal interrupted. */
static void on_stop_signal(int signum)
{
    (void)signum;
    int saved_errno = errno;
    const char stop_byte = 's';
    atomic_store(&stop_requested, 1);
    if (stop_write_fd >= 0 && write(stop_write_fd, &stop_byte, 1) < 0) {
        /* nothing more a signal handler can do */
    }
    errno = saved_errno;
}

/* The flush thread's start function: pthread_create calls it with the
 * gt_flusher as `arg`. */
static void *flusher_thread(void *arg)
{
    gt_flusher_run(arg, &stop_requested, gt_storage_clock_synced);
    return NULL;
}

/* Install the stop handler for SIGTERM and SIGINT, and ignore SIGPIPE (a
 * second guard, besides MSG_NOSIGNAL, against a dead hub killing
 * storage). `struct sigaction` describes what to do on a signal; no
 * SA_RESTART, so a blocked call returns EINTR and the loops can check
 * the flag. */
static void install_signals(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_stop_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    signal(SIGPIPE, SIG_IGN);
}

/* Start the flush thread with SIGTERM and SIGINT blocked in it, so the
 * signals are always handled on this (the rx) thread: a new thread
 * inherits the signal mask of the one that creates it, so the mask is
 * set, the thread made, and the mask put back. Returns 1 on success. */
static int start_flusher(pthread_t *thread, gt_flusher *flusher)
{
    sigset_t stop_signals, previous;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGTERM);
    sigaddset(&stop_signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &stop_signals, &previous);
    int created = pthread_create(thread, NULL, flusher_thread, flusher) == 0;
    pthread_sigmask(SIG_SETMASK, &previous, NULL);
    return created;
}

/* Say why the one-listener lock wasn't taken: another storage_main holds
 * it, or the lock file itself failed (errno says how). */
static void report_lock_error(const char *sock_path, int already_running)
{
    if (already_running) {
        fprintf(stderr, "storage_main: already running on %s (%s.lock is locked)\n",
                sock_path, sock_path);
        return;
    }
    fprintf(stderr, "storage_main: lock %s.lock: %s\n", sock_path, strerror(errno));
}

/* Start-up step 1b: make the log directory if it isn't there yet (a fresh
 * install), then take the lock inside it, "<log_dir>/.lock" (PF-22). The
 * socket's lock sits in the run directory, and deleting that directory
 * makes a new lock file a second storage could take; this one lives with
 * the log it guards. Returns the lock's fd, or -1 (already reported). */
static int lock_log_dir(const char *log_dir)
{
    if (mkdir(log_dir, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "storage_main: %s: %s\n", log_dir, strerror(errno));
        return -1;
    }
    int dir_lock_fd = -1, already_running = 0;
    if (gt_dir_lock(log_dir, &dir_lock_fd, &already_running) != GT_OK) {
        if (already_running) {
            fprintf(stderr, "storage_main: already running on %s (%s/.lock is locked)\n",
                    log_dir, log_dir);
        } else {
            fprintf(stderr, "storage_main: lock %s/.lock: %s\n", log_dir, strerror(errno));
        }
        return -1;
    }
    return dir_lock_fd;
}

/* What the rx loop's per-pass hook needs: the heartbeat it beats, and the
 * times for the one first_accept line (DESIGN.md Recovery time). Times are
 * gt_monotonic_ms(): start_ms at the top of run_storage, scan_done_ms when
 * open (and its recovery) returned. */
typedef struct {
    gt_storage_heartbeat *heartbeat;
    gt_first_accept_watch watch;
    uint64_t              start_ms;
    uint64_t              scan_done_ms;
} rx_pass_state;

/* The rx loop's per-pass hook: the heartbeat (PF-10), then, until it has
 * been logged once, a check for the first record accepted since start.
 * Reading the stats takes storage's lock briefly, and stops after the
 * first accept. */
static void on_rx_pass(void *pass_ctx, uint64_t now_ms)
{
    rx_pass_state *pass_state = pass_ctx;
    gt_storage_beat_on_pass(pass_state->heartbeat, now_ms);
    if (pass_state->watch.done) {
        return;
    }
    gt_storage_stats stats;
    if (gt_storage_read_stats(pass_state->heartbeat->storage, &stats) == GT_OK
        && gt_first_accept_due(&pass_state->watch, &stats)) {
        gt_storage_log_first_accept(log_line, NULL,
                                    (unsigned long)(now_ms - pass_state->start_ms),
                                    (unsigned long)(now_ms - pass_state->scan_done_ms),
                                    stats.last_accepted_seq);
    }
}

/* Start-up step 2: open storage (recovery runs here) with a pending buffer
 * of pending_capacity records, log what open found, and set the clock and
 * (N, T) before the flush thread starts. N, T and the capacity were
 * range-checked by the caller (N <= capacity), so set_batch can't fail
 * (PF-11). The
 * log directory exists already (lock_log_dir made it). Records when open
 * returned in pass_state (storage_start's recover_ms, and the start of
 * first_accept's since_scan_ms) and starts its first-accept watch.
 * Returns NULL on failure, already reported. */
static gt_storage *open_storage(const char *log_dir, unsigned long batch_records,
                                unsigned long batch_age_s, unsigned long pending_capacity,
                                gt_storage_heartbeat *heartbeat, rx_pass_state *pass_state)
{
    gt_storage_wait_for_clock(log_dir, heartbeat);
    gt_storage *storage = NULL;
    gt_storage_open_info info;
    gt_status status = gt_storage_open_cap(log_dir, gt_wall_us(), (size_t)pending_capacity,
                                           &storage, &info);
    if (status != GT_OK) {
        char fields[48];
        snprintf(fields, sizeof fields, "status=%d", (int)status);
        log_line(NULL, GT_LOG_ERROR, "storage_open_error", fields);
        return NULL;
    }
    pass_state->scan_done_ms = gt_monotonic_ms();
    gt_first_accept_init(&pass_state->watch, &info);
    gt_storage_log_open_info(log_line, NULL, &info, batch_records, batch_age_s,
                             pending_capacity,
                             (unsigned long)(pass_state->scan_done_ms - pass_state->start_ms));
    gt_storage_set_clock(storage, gt_monotonic_us);
    gt_storage_set_batch(storage, (size_t)batch_records, (unsigned)batch_age_s);
    return storage;
}

/* The whole life of the process after the arguments are read: start-up
 * steps 1-4, the rx loop, then shutdown. Returns the exit code: 0 for a
 * clean stop, 1 for any failure. */
static int run_storage(const char *log_dir, const char *sock_path,
                       unsigned long batch_records, unsigned long batch_age_s,
                       unsigned long pending_capacity)
{
    /* Process start for recover_ms and first_accept: taken before the
     * lock, so the times include everything storage does before it can
     * take data. */
    rx_pass_state pass_state = { .heartbeat = NULL, .start_ms = gt_monotonic_ms() };

    /* 1. The lock, before anything touches the log. */
    int lock_fd = -1, already_running = 0;
    if (gt_listen_lock(sock_path, &lock_fd, &already_running) != GT_OK) {
        report_lock_error(sock_path, already_running);
        return 1;
    }
    int dir_lock_fd = lock_log_dir(log_dir);
    if (dir_lock_fd < 0) {
        gt_listen_release(sock_path, -1, lock_fd);
        return 1;
    }

    /* The heartbeat: off (and silent) unless the supervisor set
     * GT_SUP_SOCK. The first beat goes out now, before recovery and any
     * clock wait, so a new storage is never mistaken for a hung one. A
     * failed open only costs the beats, never storage. */
    gt_storage_heartbeat heartbeat = { .storage = NULL, .log = log_line };
    if (gt_hb_client_open(&heartbeat.client, GT_CHILD_STORAGE, getenv(GT_HB_SOCK_ENV)) != GT_OK) {
        log_line(NULL, GT_LOG_WARN, "heartbeat_open_error", NULL);
    }
    gt_storage_beat_on_pass(&heartbeat, gt_monotonic_ms());
    pass_state.heartbeat = &heartbeat;

    /* 2. Open storage; recovery runs here. */
    gt_storage *storage = open_storage(log_dir, batch_records, batch_age_s, pending_capacity,
                                       &heartbeat, &pass_state);
    if (storage == NULL) {
        gt_hb_client_close(&heartbeat.client);
        close(dir_lock_fd);
        gt_listen_release(sock_path, -1, lock_fd);
        return 1;
    }
    heartbeat.storage = storage;

    /* 3. Bind storage.sock, and make the stop pipe. */
    int listen_fd = -1;
    int stop_pipe[2] = { -1, -1 };
    if (gt_listen_bind(sock_path, LISTEN_BACKLOG, &listen_fd) != GT_OK || pipe(stop_pipe) != 0) {
        fprintf(stderr, "storage_main: %s: %s\n", sock_path, strerror(errno));
        gt_storage_shutdown(storage, NULL);
        gt_storage_close(storage);
        gt_hb_client_close(&heartbeat.client);
        close(dir_lock_fd);
        gt_listen_release(sock_path, listen_fd, lock_fd);
        return 1;
    }
    stop_write_fd = stop_pipe[1];
    install_signals();

    /* 4. The flush thread, then the rx loop until a stop. */
    gt_flusher flusher;
    gt_flusher_init(&flusher, storage, 0, log_line, NULL);
    pthread_t flush_thread;
    int flusher_running = start_flusher(&flush_thread, &flusher);
    if (!flusher_running) {
        log_line(NULL, GT_LOG_ERROR, "flusher_start_error", NULL);
    }
    gt_storage_serve_hooks hooks = { log_line, NULL, on_rx_pass, &pass_state };
    if (flusher_running
        && gt_storage_serve_with_pass(storage, listen_fd, stop_pipe[0], &hooks) != GT_OK) {
        log_line(NULL, GT_LOG_ERROR, "rx_loop_error", NULL);
    }

    /* Shut down: stop and join the flush thread, then the final flush and
     * the marker, then release everything. */
    atomic_store(&stop_requested, 1);
    gt_storage_wake(storage);   /* the flush thread sees the stop at once (PF-11) */
    if (flusher_running) {
        pthread_join(flush_thread, NULL);
    }
    unsigned events = 0;
    gt_storage_stats stats;
    gt_storage_read_stats(storage, &stats);
    uint64_t commits_before = stats.commits;
    gt_status shutdown_status = gt_storage_shutdown(storage, &events);
    gt_storage_log_events(log_line, NULL, events);
    gt_storage_log_commit(log_line, NULL, storage, commits_before);   /* the final flush */
    /* The flush thread has been joined, so reading the active segment's
     * name is safe. */
    gt_storage_log_stop(log_line, NULL, storage, shutdown_status);

    gt_storage_close(storage);
    gt_hb_client_close(&heartbeat.client);
    stop_write_fd = -1;
    close(stop_pipe[0]);
    close(stop_pipe[1]);
    close(dir_lock_fd);   /* storage is closed: nothing touches the log now */
    gt_listen_release(sock_path, listen_fd, lock_fd);
    return shutdown_status == GT_OK && flusher_running ? 0 : 1;
}

int main(int argc, char **argv)
{
    gt_storage_args args;
    if (!gt_storage_parse_args(argc, argv, &args)) {
        gt_storage_print_usage(stderr, argv[0]);
        return 2;
    }
    return run_storage(args.log_dir, args.sock_path, args.batch_records, args.batch_age_s,
                       args.pending_capacity);
}
