/* supervisor_main: the supervisor process (DESIGN.md Mechanism E;
 * Sensor-Pipeline.md, "Mechanism E: supervisor", step E8).
 *
 * Purpose: wire the tested pieces into one long-running process. Every
 * decision lives in the library: supervisor.c decides what to start, kill
 * and restart; supervisor_proc.c does the fork / exec / kill / waitpid;
 * supervisor_log.c words the log lines; heartbeat.c decodes beats. This
 * file only orders the start-up, runs the poll() loop and prints.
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
 * run gt_sup_step, and log what it reports.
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
 * Usage: supervisor_main [-i /dev/i2c-1] [-x light|soil]... BIN_DIR LOG_DIR RUN_DIR
 *   e.g. supervisor_main build /var/lib/plantpi /run/plantpi
 *   -x leaves a child out (e.g. -x soil for a run without the plant). */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "gt_log.h"
#include "heartbeat.h"
#include "listen_sock.h"
#include "sd_notify.h"
#include "supervisor.h"

/* The longest poll() waits: timers (heartbeat deadlines, backoff, the
 * shutdown grace) are checked at least this often. */
#define LOOP_POLL_MS 100

/* How often systemd's watchdog is pinged. The unit's WatchdogSec=10
 * allows ten times this before systemd steps in. */
#define WATCHDOG_PING_MS 1000

/* Room for one built path or argument ("/run/plantpi/storage.sock" ...).
 * Socket paths must also fit in 108 bytes; bind() and the children check
 * that themselves. */
#define PATH_TEXT_MAX 256

/* The write ends of the two self-pipes, for the signal handlers. */
static int child_exit_write_fd = -1;
static int stop_write_fd = -1;

/* Wall-clock time in us since the epoch, for log lines. */
static uint64_t wall_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

/* Monotonic time in ms, for every supervisor timer. */
static uint64_t mono_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

/* One gt_log_format line on stderr, component "supervisor". */
static void log_line(gt_log_level level, const char *event, const char *fields)
{
    char line[GT_LOG_LINE_MAX];
    gt_log_entry entry = { .timestamp_us = wall_us(), .level = level, .component = "supervisor",
                           .event = event, .fields = fields };
    if (gt_log_format(line, sizeof line, &entry) == GT_OK) {
        fprintf(stderr, "%s\n", line);
    }
}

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

/* Install the handlers. No SA_RESTART, so poll() returns EINTR and the
 * loop goes round at once. SIGPIPE is ignored (the supervisor writes to
 * no sockets, but a stray SIGPIPE must never kill it); children get it
 * back to default before exec (supervisor_proc.c). */
static void install_signals(void)
{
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

/* Make a pipe whose ends are both non-blocking (a handler's write and the
 * loop's drain never wait) and close-on-exec (children don't inherit it).
 * fcntl F_SETFL sets the file's status flags (O_NONBLOCK); F_SETFD sets
 * the descriptor's own flags (FD_CLOEXEC). Returns 1 on success. */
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

/* Read and throw away every byte waiting in a wake pipe: the byte only
 * meant "wake up", and the loop is awake. */
static void drain_wake_pipe(int read_fd)
{
    char wake_bytes[64];
    /* Invariant: every byte read so far has been thrown away. */
    while (read(read_fd, wake_bytes, sizeof wake_bytes) > 0) {
    }
}

/* Start-up step 1: create RUN_DIR if it is missing (DESIGN.md "IPC (all
 * sockets)" row). Returns 1 if it exists afterwards. */
static int ensure_run_dir(const char *run_dir)
{
    if (mkdir(run_dir, 0755) == 0) {
        char fields[PATH_TEXT_MAX + 8];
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

/* Start-up step 3: bind sup.sock. Call only while holding its lock: the
 * lock proves no other supervisor is alive, so a sup.sock file already
 * there was left by one that died, and is removed. Returns the socket, or
 * -1. */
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

/* 1 once every registered child has been started at least once: the
 * moment to tell systemd READY=1. */
static int all_children_started(const gt_supervisor *supervisor)
{
    for (uint8_t child_id = GT_CHILD_STORAGE; child_id <= GT_CHILD_COUNT; child_id++) {
        const gt_sup_child *child = &supervisor->children[child_id];
        if (child->argv != NULL && !child->ever_started) {
            return 0;
        }
    }
    return 1;
}

/* What the loop tells systemd, and when (sd_notify.h). */
typedef struct {
    gt_sd_notify notifier;
    int          ready_sent;      /* READY=1 has gone out */
    int          stopping_sent;   /* STOPPING=1 has gone out */
    uint64_t     last_ping_ms;    /* when WATCHDOG=1 last went out */
} systemd_link;

/* Once per loop pass: READY=1 the first time every child has started,
 * STOPPING=1 the first pass after shutdown begins, and WATCHDOG=1 at most
 * every WATCHDOG_PING_MS. A failed send is ignored: systemd, if it is
 * there, notices the missing pings on its own. */
static void tell_systemd(systemd_link *link, const gt_supervisor *supervisor, uint64_t now_ms)
{
    if (!link->ready_sent && all_children_started(supervisor)) {
        gt_sd_notify_send(&link->notifier, "READY=1");
        link->ready_sent = 1;
    }
    if (!link->stopping_sent && supervisor->shutting_down) {
        gt_sd_notify_send(&link->notifier, "STOPPING=1");
        link->stopping_sent = 1;
    }
    if (now_ms - link->last_ping_ms >= WATCHDOG_PING_MS) {
        gt_sd_notify_send(&link->notifier, "WATCHDOG=1");
        link->last_ping_ms = now_ms;
    }
}

/* The command-line choices. */
typedef struct {
    const char *i2c_dev;      /* -i, default /dev/i2c-1 */
    int         skip_light;   /* -x light */
    int         skip_soil;    /* -x soil */
    const char *bin_dir;
    const char *log_dir;
    const char *run_dir;
} supervisor_options;

/* Read the options. Returns 1 if they make sense. */
static int parse_options(int argc, char **argv, supervisor_options *options)
{
    memset(options, 0, sizeof *options);
    options->i2c_dev = "/dev/i2c-1";
    int option;
    /* Invariant: every option before optind has been applied. */
    while ((option = getopt(argc, argv, "i:x:")) != -1) {
        if (option == 'i') {
            options->i2c_dev = optarg;
        } else if (option == 'x' && strcmp(optarg, "light") == 0) {
            options->skip_light = 1;
        } else if (option == 'x' && strcmp(optarg, "soil") == 0) {
            options->skip_soil = 1;
        } else {
            return 0;
        }
    }
    if (argc - optind != 3) {
        return 0;
    }
    options->bin_dir = argv[optind];
    options->log_dir = argv[optind + 1];
    options->run_dir = argv[optind + 2];
    return 1;
}

/* Every path and program name the children need, built once from the
 * three directories so the socket paths can't disagree. */
typedef struct {
    char sup_sock[PATH_TEXT_MAX];
    char storage_sock[PATH_TEXT_MAX];
    char hub_sock[PATH_TEXT_MAX];
    char storage_program[PATH_TEXT_MAX];
    char hub_program[PATH_TEXT_MAX];
    char light_program[PATH_TEXT_MAX];
    char soil_program[PATH_TEXT_MAX];
} child_paths;

/* Build "<dir>/<name>" into `out`. Returns 1 if it fit. */
static int join_path(char out[PATH_TEXT_MAX], const char *dir, const char *name)
{
    int length = snprintf(out, PATH_TEXT_MAX, "%s/%s", dir, name);
    return length > 0 && length < PATH_TEXT_MAX;
}

/* Fill every path. Returns 1 if all of them fit. */
static int build_paths(const supervisor_options *options, child_paths *paths)
{
    return join_path(paths->sup_sock, options->run_dir, "sup.sock")
        && join_path(paths->storage_sock, options->run_dir, "storage.sock")
        && join_path(paths->hub_sock, options->run_dir, "hub.sock")
        && join_path(paths->storage_program, options->bin_dir, "storage_main")
        && join_path(paths->hub_program, options->bin_dir, "hub_main")
        && join_path(paths->light_program, options->bin_dir, "light_sensor")
        && join_path(paths->soil_program, options->bin_dir, "soil_sensor");
}

/* Everything after start-up steps 1-4: register the children, run the
 * loop until shutdown is done. The argv arrays live here, for as long as
 * the supervisor that points at them. */
static void supervise(const supervisor_options *options, const child_paths *paths,
                      int sup_fd, int child_exit_read_fd, int stop_read_fd)
{
    /* exec() takes `char *const argv[]`, so the strings are passed as
     * plain `char *`; neither exec nor the supervisor writes to them. */
    char *const storage_argv[] = { (char *)paths->storage_program, (char *)options->log_dir,
                                   (char *)paths->storage_sock, NULL };
    char *const hub_argv[] = { (char *)paths->hub_program, (char *)paths->hub_sock,
                               (char *)paths->storage_sock, NULL };
    char *const light_argv[] = { (char *)paths->light_program, (char *)options->i2c_dev,
                                 (char *)paths->hub_sock, NULL };
    char *const soil_argv[] = { (char *)paths->soil_program, "-d", (char *)options->i2c_dev,
                                (char *)paths->hub_sock, NULL };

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

    char fields[GT_LOG_LINE_MAX];
    snprintf(fields, sizeof fields, "bin=%s log=%s run=%s light=%d soil=%d",
             options->bin_dir, options->log_dir, options->run_dir,
             !options->skip_light, !options->skip_soil);
    log_line(GT_LOG_INFO, "sup_start", fields);

    /* systemd's NOTIFY_SOCKET: off (and silent) when started by hand. */
    systemd_link link = { .ready_sent = 0, .stopping_sent = 0, .last_ping_ms = 0 };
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
        drain_wake_pipe(child_exit_read_fd);   /* reaping happens in gt_sup_step */
        if (waits[2].revents & POLLIN) {
            drain_wake_pipe(stop_read_fd);
            if (!supervisor.shutting_down) {
                log_line(GT_LOG_INFO, "sup_shutdown", NULL);
            }
            gt_sup_begin_shutdown(&supervisor);
        }
        uint64_t now_ms = mono_ms();
        take_beats(sup_fd, &supervisor, now_ms);
        size_t event_count = gt_sup_step(&supervisor, now_ms, events, GT_SUP_STEP_EVENTS_MAX);
        log_events(events, event_count);
        tell_systemd(&link, &supervisor, now_ms);
    }
    log_line(GT_LOG_INFO, "sup_stop", NULL);
    gt_sd_notify_close(&link.notifier);
}

/* Every descriptor start-up opens. Each starts at -1 ("not open"), so
 * release_start_up can tell what to close however far start-up got. */
typedef struct {
    int lock_fd;
    int sup_fd;
    int child_exit_pipe[2];
    int stop_pipe[2];
} start_up_fds;

/* Start-up step 0: build every path, or say a directory name is too
 * long. Returns 1 on success, 0 on failure. */
static int paths_built(const supervisor_options *options, child_paths *paths)
{
    int built = build_paths(options, paths);
    if (!built) {
        fprintf(stderr, "supervisor_main: a directory name is too long\n");
    }
    return built;
}

/* Start-up step 2: take sup.sock's lock, or say why not. On failure
 * gt_listen_lock leaves lock_fd at -1. Returns 1 on success, 0 on failure. */
static int take_lock(const char *sup_sock_path, start_up_fds *fds)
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

/* Start-up step 3: bind sup.sock and put its path in the environment the
 * children inherit, or say why not. setenv runs only if the bind worked.
 * Returns 1 on success, 0 on failure. */
static int open_sup_sock(const char *sup_sock_path, start_up_fds *fds)
{
    fds->sup_fd = bind_sup_sock(sup_sock_path);
    int opened = fds->sup_fd >= 0 && setenv(GT_HB_SOCK_ENV, sup_sock_path, 1) == 0;
    if (!opened) {
        fprintf(stderr, "supervisor_main: %s: can't bind (%s)\n", sup_sock_path,
                strerror(errno));
    }
    return opened;
}

/* Start-up step 4: make both wake pipes, or say why not. Returns 1 on
 * success, 0 on failure. */
static int open_wake_pipes(start_up_fds *fds)
{
    int made = make_wake_pipe(fds->child_exit_pipe) && make_wake_pipe(fds->stop_pipe);
    if (!made) {
        fprintf(stderr, "supervisor_main: can't make its pipes (%s)\n", strerror(errno));
    }
    return made;
}

/* Close whatever start-up opened. Safe after a failure at any step:
 * descriptors still at -1 are skipped, and gt_listen_release removes
 * sup.sock only if this process bound it (sup_fd >= 0), so a failed lock
 * never touches another supervisor's socket. */
static void release_start_up(const child_paths *paths, start_up_fds *fds)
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
    gt_listen_release(paths->sup_sock, fds->sup_fd, fds->lock_fd);   /* closes, removes sup.sock, unlocks */
}

/* The whole life of the process after the arguments are read. Start-up
 * steps run in order and stop at the first that fails (`&&` skips the
 * rest). Returns the exit code: 0 after a clean shutdown, 1 if start-up
 * failed. */
static int run_supervisor(const supervisor_options *options)
{
    child_paths paths;
    start_up_fds fds = { .lock_fd = -1, .sup_fd = -1,
                         .child_exit_pipe = { -1, -1 }, .stop_pipe = { -1, -1 } };
    int started = paths_built(options, &paths)
               && ensure_run_dir(options->run_dir)     /* 1. the run directory */
               && take_lock(paths.sup_sock, &fds)      /* 2. the lock */
               && open_sup_sock(paths.sup_sock, &fds)  /* 3. sup.sock */
               && open_wake_pipes(&fds);               /* 4. the wake pipes */
    if (started) {
        /* The handlers that write to the wake pipes. */
        child_exit_write_fd = fds.child_exit_pipe[1];
        stop_write_fd = fds.stop_pipe[1];
        install_signals();

        /* 5. The children and the loop, until shutdown is done. */
        supervise(options, &paths, fds.sup_fd, fds.child_exit_pipe[0], fds.stop_pipe[0]);

        child_exit_write_fd = -1;
        stop_write_fd = -1;
    }
    release_start_up(&paths, &fds);
    return started ? 0 : 1;
}

int main(int argc, char **argv)
{
    supervisor_options options;
    if (!parse_options(argc, argv, &options)) {
        fprintf(stderr,
                "usage: %s [-i /dev/i2c-1] [-x light|soil]... BIN_DIR LOG_DIR RUN_DIR\n"
                "  e.g. %s build /var/lib/plantpi /run/plantpi\n", argv[0], argv[0]);
        return 2;
    }
    return run_supervisor(&options);
}
