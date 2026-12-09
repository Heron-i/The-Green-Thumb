/* supervisor_main: the supervisor process (DESIGN.md Mechanism E;
 * Sensor-Pipeline.md, "Mechanism E: supervisor", step E8).
 *
 * Purpose: wire the tested pieces into one long-running process. Every
 * decision lives in the library: supervisor.c decides what to start, kill
 * and restart; supervisor_proc.c does the fork / exec / kill / waitpid;
 * supervisor_log.c words the log lines; heartbeat.c decodes beats;
 * supervisor_options.c reads the command line and builds the paths;
 * supervisor_startup.c opens (and closes) the lock, sup.sock and the wake
 * pipes; supervisor_notify.c decides what systemd is told. This file only
 * orders the start-up, runs the poll() loop and prints.
 *
 * Start-up order:
 *   1. Create RUN_DIR if it is missing (logged as rundir_created): it is
 *      usually /run/plantpi, which is emptied at every boot.
 *   2. Take sup.sock's one-listener lock, so a second supervisor exits
 *      with "already running" and touches nothing.
 *   3. Bind sup.sock (SOCK_DGRAM: each beat is one datagram) and put its
 *      path in GT_SUP_SOCK, which every child inherits.
 *   4. Make two self-pipes: one byte down the SIGCHLD pipe wakes the loop
 *      when a child exits; one down the stop pipe asks for shutdown.
 *   5. Register the children, then loop until shutdown is done.
 * Each pass of the loop: poll() (at most 100 ms), empty the pipes, start
 * shutdown if a stop byte came, hand every waiting beat to the supervisor,
 * run gt_sup_step, and log what it reports, then log child_ready for any
 * child whose first beat just arrived (gt_sup_take_ready).
 *
 * Every descriptor this process opens is close-on-exec, so children don't
 * inherit sup.sock, its lock or the pipes (step E5's note).
 *
 * Under systemd (step E9, tools/green-thumb.service) it also tells systemd
 * how it is doing through NOTIFY_SOCKET (sd_notify.h): READY=1 once every
 * child has started, WATCHDOG=1 about once a second from the loop (if the
 * loop hangs the pings stop and systemd restarts the service), and
 * STOPPING=1 when shutdown begins. Started by hand, none of this happens.
 *
 * Log lines go to stderr in gt_log_format's format, component
 * "supervisor" (the shared sink, PF-18). Children inherit stderr, so under
 * systemd every process's lines land in the same journal.
 *
 * Usage: supervisor_main [-i /dev/i2c-1] [-x light|soil]... [-N NOTIFY_STATE_DIR]
 *                        [-W PORT] [-P PLANT_DIR] BIN_DIR LOG_DIR RUN_DIR
 *   e.g. supervisor_main -N /var/lib/plantpi-notify -W 8080 -P /var/lib/plantpi-web
 *        build /var/lib/plantpi /run/plantpi
 *   -x leaves a child out (e.g. -x soil for a run without the plant).
 *   -N also starts plant_notify (SMS), reading LOG_DIR and keeping its own
 *   state in NOTIFY_STATE_DIR; without -N it isn't started.
 *   -W also starts web_server (the dashboard), last, on TCP PORT, reading
 *   LOG_DIR and serving the page files from BIN_DIR/web; without -W it
 *   isn't started. -P gives it PLANT_DIR to keep the plant profile in;
 *   without -P the page shows readings but can't save a plant. */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gt_clock.h"
#include "gt_log.h"
#include "heartbeat.h"
#include "sd_notify.h"
#include "supervisor.h"
#include "supervisor_notify.h"
#include "supervisor_options.h"
#include "supervisor_signals.h"
#include "supervisor_startup.h"

/* The longest poll() waits: timers (heartbeat deadlines, backoff, the
 * shutdown grace) are checked at least this often. */
#define LOOP_POLL_MS 100

/* One gt_log_format line on stderr, component "supervisor". */
static void log_line(gt_log_level level, const char *event, const char *fields)
{
    char line[GT_LOG_LINE_MAX];
    gt_log_entry entry = { .timestamp_us = gt_wall_us(), .level = level, .component = "supervisor",
                           .event = event, .fields = fields };
    if (gt_log_format(line, sizeof line, &entry) == GT_OK) {
        fprintf(stderr, "%s\n", line);
    }
}

/* Start-up step 1: create RUN_DIR if it is missing (DESIGN.md "IPC (all
 * sockets)" row). Returns 1 if it exists afterwards. */
static int ensure_run_dir(const char *run_dir)
{
    if (mkdir(run_dir, 0755) == 0) {
        char fields[GT_SUP_PATH_MAX + 8];
        snprintf(fields, sizeof fields, "dir=%s", run_dir);
        log_line(GT_LOG_INFO, "rundir_created", fields);
        return 1;
    }
    if (errno == EEXIST) {
        return 1;
    }
    fprintf(stderr, "supervisor_main: %s: %s\n", run_dir, strerror(errno));
    return 0;
}

/* Hand every beat waiting on sup.sock to the supervisor. A datagram that
 * isn't a valid beat, or a beat the supervisor drops (a pid it isn't
 * watching), is logged as heartbeat_bad with the reason. Reads one byte
 * past a beat, so an oversized datagram shows up as too long. */
static void take_beats(int sup_fd, gt_supervisor *supervisor, uint64_t now_ms)
{
    uint8_t datagram[GT_HB_SIZE + 1];
    ssize_t length;
    /* Invariant: every datagram read so far was handed over or logged. */
    while ((length = recv(sup_fd, datagram, sizeof datagram, MSG_DONTWAIT)) >= 0) {
        gt_hb beat;
        char fields[96];
        if (length != GT_HB_SIZE || gt_hb_decode(datagram, &beat) != GT_OK) {
            snprintf(fields, sizeof fields, "reason=format len=%ld", (long)length);
            log_line(GT_LOG_WARN, "heartbeat_bad", fields);
        } else if (!gt_sup_beat(supervisor, &beat, now_ms)) {
            snprintf(fields, sizeof fields, "reason=pid child=%s pid=%lu",
                     gt_sup_child_name(beat.child_id), (unsigned long)beat.pid);
            log_line(GT_LOG_WARN, "heartbeat_bad", fields);
        }
    }
}

/* Log each event one gt_sup_step reported, worded by supervisor_log.c. */
static void log_events(const gt_sup_event events[], size_t event_count)
{
    for (size_t event_index = 0; event_index < event_count; event_index++) {
        const gt_sup_event *event = &events[event_index];
        char fields[GT_LOG_LINE_MAX];
        if (gt_sup_event_fields(event, fields, sizeof fields) != GT_OK) {
            fields[0] = '\0';
        }
        log_line(gt_sup_event_level(event), gt_sup_event_name(event->kind), fields);
    }
}

/* Everything after start-up steps 1-4: register the children, run the
 * loop until shutdown is done. The argv arrays live here, for as long as
 * the supervisor that points at them. */
static void supervise(const gt_sup_options *options, const gt_sup_paths *paths,
                      int sup_fd, int child_exit_read_fd, int stop_read_fd)
{
    /* exec() takes `char *const argv[]`, so the strings are passed as
     * plain `char *`; neither exec nor the supervisor writes to them. */
    char *const storage_argv[] = { (char *)paths->storage_program, (char *)options->log_dir,
                                   (char *)paths->storage_sock, NULL };
    char *const hub_argv[] = { (char *)paths->hub_program, (char *)paths->hub_sock,
                               (char *)paths->storage_sock, (char *)paths->hub_state, NULL };
    char *const light_argv[] = { (char *)paths->light_program, (char *)options->i2c_dev,
                                 (char *)paths->hub_sock, NULL };
    char *const soil_argv[] = { (char *)paths->soil_program, "-d", (char *)options->i2c_dev,
                                (char *)paths->hub_sock, NULL };
    char *const notify_argv[] = { (char *)paths->notify_program, (char *)options->log_dir,
                                  (char *)options->notify_state_dir, NULL };
    char *const web_argv[] = { (char *)paths->web_program, "-p", (char *)options->web_port,
                               (char *)options->log_dir, (char *)paths->web_dir, NULL };
    /* With -P, the same plus "-s PLANT_DIR", so the page can save a plant. */
    char *const web_plant_argv[] = { (char *)paths->web_program, "-p", (char *)options->web_port,
                                     "-s", (char *)options->plant_dir, (char *)options->log_dir,
                                     (char *)paths->web_dir, NULL };

    gt_supervisor supervisor;
    gt_sup_init(&supervisor, gt_sup_proc_ops_linux(), NULL);
    gt_sup_add_child(&supervisor, GT_CHILD_STORAGE, storage_argv);
    gt_sup_add_child(&supervisor, GT_CHILD_HUB, hub_argv);
    if (!options->skip_light) {
        gt_sup_add_child(&supervisor, GT_CHILD_LIGHT, light_argv);
    }
    if (!options->skip_soil) {
        gt_sup_add_child(&supervisor, GT_CHILD_SOIL, soil_argv);
    }
    if (options->notify_state_dir != NULL) {
        gt_sup_add_child(&supervisor, GT_CHILD_NOTIFY, notify_argv);
    }
    if (options->web_port != NULL) {
        gt_sup_add_child(&supervisor, GT_CHILD_WEB,
                         options->plant_dir != NULL ? web_plant_argv : web_argv);
    }

    char fields[GT_LOG_LINE_MAX];
    snprintf(fields, sizeof fields, "bin=%s log=%s run=%s light=%d soil=%d notify=%d web=%s "
             "plant_dir=%s", options->bin_dir, options->log_dir, options->run_dir,
             !options->skip_light, !options->skip_soil, options->notify_state_dir != NULL,
             options->web_port != NULL ? options->web_port : "off",
             options->plant_dir != NULL ? options->plant_dir : "none");
    log_line(GT_LOG_INFO, "sup_start", fields);

    /* systemd's NOTIFY_SOCKET: off (and silent) when started by hand. */
    gt_sup_systemd_link link = { .ready_sent = 0, .stopping_sent = 0, .last_ping_ms = 0 };
    if (gt_sd_notify_open(&link.notifier, getenv(GT_SD_NOTIFY_ENV)) != GT_OK) {
        log_line(GT_LOG_WARN, "sd_notify_open_error", NULL);
    }

    gt_sup_event events[GT_SUP_STEP_EVENTS_MAX];
    /* Invariant: every event reported so far has been logged. */
    while (!gt_sup_shutdown_done(&supervisor)) {
        struct pollfd waits[3] = {
            { .fd = sup_fd,             .events = POLLIN, .revents = 0 },
            { .fd = child_exit_read_fd, .events = POLLIN, .revents = 0 },
            { .fd = stop_read_fd,       .events = POLLIN, .revents = 0 },
        };
        if (poll(waits, 3, LOOP_POLL_MS) < 0 && errno != EINTR) {
            log_line(GT_LOG_ERROR, "poll_error", NULL);
            gt_sup_begin_shutdown(&supervisor);
        }
        gt_sup_drain_wake_pipe(child_exit_read_fd);   /* reaping happens in gt_sup_step */
        if (waits[2].revents & POLLIN) {
            gt_sup_drain_wake_pipe(stop_read_fd);
            if (!supervisor.shutting_down) {
                log_line(GT_LOG_INFO, "sup_shutdown", NULL);
            }
            gt_sup_begin_shutdown(&supervisor);
        }
        uint64_t now_ms = gt_monotonic_ms();
        take_beats(sup_fd, &supervisor, now_ms);
        size_t event_count = gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX);
        log_events(events, event_count);
        /* child_ready for each new child's first beat (restart timing, C4). */
        event_count = gt_sup_take_ready(&supervisor, events, GT_SUP_STEP_EVENTS_MAX);
        log_events(events, event_count);
        gt_sup_tell_systemd(&link, &supervisor, now_ms);
    }
    log_line(GT_LOG_INFO, "sup_stop", NULL);
    gt_sd_notify_close(&link.notifier);
}

/* Start-up step 0: build every path, or say a directory name is too
 * long. Returns 1 on success, 0 on failure. */
static int paths_built(const gt_sup_options *options, gt_sup_paths *paths)
{
    int built = gt_sup_build_paths(options, paths);
    if (!built) {
        fprintf(stderr, "supervisor_main: a directory name is too long\n");
    }
    return built;
}

/* Start-up steps 0-1: the names, then the run directory they live in.
 * Stops at the first that fails. Returns 1 if both succeeded. */
static int prepare_run_dir(const gt_sup_options *options, gt_sup_paths *paths)
{
    return paths_built(options, paths)                 /* 0. every path */
        && ensure_run_dir(options->run_dir);           /* 1. the run directory */
}

/* Start-up step 2b: delete a previous run's hub.state, so this run's hub
 * starts fresh and only a hub restarted within this run carries on (step 2
 * of SoakTargets.md's lost-reading paths). Logs hub_state_cleared if a
 * file was removed, or hub_state_clear_error if it couldn't be; start-up
 * goes on either way. Always returns 1, so it chains with `&&`. */
static int clear_hub_state(const char *state_path)
{
    char fields[GT_SUP_PATH_MAX + 32];
    int removed = gt_sup_remove_stale_state(state_path);
    if (removed == 1) {
        snprintf(fields, sizeof fields, "path=%s", state_path);
        log_line(GT_LOG_INFO, "hub_state_cleared", fields);
    } else if (removed < 0) {
        snprintf(fields, sizeof fields, "path=%s errno=%d", state_path, errno);
        log_line(GT_LOG_WARN, "hub_state_clear_error", fields);
    }
    return 1;
}

/* Start-up steps 2-4: every file descriptor start-up holds, saved in
 * `fds` as each opens so gt_sup_release_start_up can close what did, with
 * the stale-state clean-up (2b) right after the lock. Stops at the first
 * that fails. Returns 1 if all of them succeeded. */
static int open_start_up_fds(const gt_sup_paths *paths, gt_sup_start_up_fds *fds)
{
    return gt_sup_take_lock(paths->sup_sock, fds)      /* 2. the lock */
        && clear_hub_state(paths->hub_state)           /* 2b. a previous run's hub.state */
        && gt_sup_open_sup_sock(paths->sup_sock, fds)  /* 3. sup.sock */
        && gt_sup_open_wake_pipes(fds);                /* 4. the wake pipes */
}

/* The whole life of the process after the arguments are read. Start-up
 * steps run in order and stop at the first that fails (`&&` skips the
 * rest). Returns the exit code: 0 after a clean shutdown, 1 if start-up
 * failed. */
static int run_supervisor(const gt_sup_options *options)
{
    gt_sup_paths paths;
    gt_sup_start_up_fds fds = { .lock_fd = -1, .sup_fd = -1,
                                .child_exit_pipe = { -1, -1 }, .stop_pipe = { -1, -1 } };
    int started = prepare_run_dir(options, &paths) && open_start_up_fds(&paths, &fds);
    if (started) {
        /* The handlers that write to the wake pipes (supervisor_signals.c). */
        gt_sup_install_signals(fds.child_exit_pipe[1], fds.stop_pipe[1]);

        /* 5. The children and the loop, until shutdown is done. */
        supervise(options, &paths, fds.sup_fd, fds.child_exit_pipe[0], fds.stop_pipe[0]);

        gt_sup_clear_signal_fds();
    }
    gt_sup_release_start_up(paths.sup_sock, &fds);
    return started ? 0 : 1;
}

int main(int argc, char **argv)
{
    gt_sup_options options;
    if (!gt_sup_parse_options(argc, argv, &options)) {
        fprintf(stderr,
                "usage: %s [-i /dev/i2c-1] [-x light|soil]... [-N NOTIFY_STATE_DIR] "
                "[-W PORT] [-P PLANT_DIR] BIN_DIR LOG_DIR RUN_DIR\n"
                "  e.g. %s build /var/lib/plantpi /run/plantpi\n", argv[0], argv[0]);
        return 2;
    }
    return run_supervisor(&options);
}
