/* web_server: the Green Thumb dashboard. Serves a page on the home network
 * showing the plant's soil and light, its status, active notifications
 * and their history, from the stored log.
 *
 * Purpose: the process around web_status.c (what to show), web_json.c
 * (how to send it) and web_server.c (the sockets), which are all tested on
 * their own. This file only reads the arguments, opens the log read only,
 * runs the loop with the real clocks, handles signals and prints log lines.
 *
 * Why it can't disturb the rest of Green Thumb (Mechanism E):
 *   - it reads the log directory with gt_file_ops_linux_readonly and the
 *     log tail (log_tail.h), exactly as plant_notify does: storage stays
 *     the only writer, and the tail copes with a live, growing log.
 *   - it writes no file at all; its history is rebuilt in memory on start
 *     by replaying the last GT_WEB_REPLAY_SEGMENTS days of the log.
 *   - it talks to no other process (no hub.sock / storage.sock), only to
 *     the supervisor's sup.sock for heartbeats.
 *   - it needs no network beyond the LAN and no SMS settings, so the page
 *     keeps working when texts can't be sent.
 * A crash or hang here costs only the page: the supervisor restarts it.
 *
 * Usage: web_server [-p PORT] [-d dry] [-w wet] [-l lux_hours] LOG_DIR WEB_DIR
 *   -p          TCP port (default 8080), on every interface
 *   -d/-w/-l    soil dry and wet raw counts and low-light lux-hours, as in
 *               plant_analyze and plant_notify (until calibration sets
 *               the defaults)
 *   LOG_DIR     storage's log directory (/var/lib/plantpi)
 *   WEB_DIR     the page's files: index.html, app.js, style.css (build/web)
 *
 * Loop: every GT_WEB_PASS_PERIOD_MS read the records stored since the last
 * pass (sooner while a pass says more are waiting; each pass reads at most
 * GT_WEB_PASS_RECORDS, so a beat is never long late), answer whatever
 * clients are ready, beat on sup.sock about once a second, until SIGTERM
 * or SIGINT.
 *
 * Log lines go to stderr in gt_log_format's format, component "web":
 *   web_start, web_stop, web_listen_error, web_log_read_error /
 *   web_log_read_ok, web_client_refused, web_request_bad,
 *   web_write_error, web_accept_error. The client ones are logged at most
 *   once a minute each (with counts), so a noisy client can't flood the
 *   journal. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "analysis.h"
#include "gt_clock.h"
#include "gt_log.h"
#include "heartbeat.h"
#include "http_req.h"
#include "log_tail.h"
#include "parse_num.h"
#include "storage.h"
#include "storage_io.h"
#include "web_json.h"
#include "web_server.h"
#include "web_status.h"

#define GT_WEB_DEFAULT_PORT      8080u
#define GT_WEB_PASS_PERIOD_MS    10000u   /* storage commits about every 60 s */
#define GT_WEB_PASS_RECORDS      20000u   /* as plant_notify: a short pass */
#define GT_WEB_REPLAY_SEGMENTS   7u       /* a week of history on start */
#define GT_WEB_LOG_QUIET_US      (60ull * 1000000u)   /* client events: once a minute */
#define LOOP_WAIT_MS             100
#define PATH_MAX_LEN             256

typedef struct {
    unsigned long   port;
    gt_analysis_cfg analysis_cfg;
    const char     *log_dir;
    const char     *web_dir;
} web_options;

/* Everything respond() needs. */
typedef struct {
    gt_web_status *status;
    const char    *web_dir;
} web_context;

/* The write end of the stop pipe, for the signal handler. */
static int stop_write_fd = -1;

/* One gt_log_format line on stderr, component "web". */
static void log_line(gt_log_level level, const char *event, const char *fields)
{
    char line[GT_LOG_LINE_MAX];
    gt_log_entry entry = { .timestamp_us = gt_wall_us(), .level = level, .component = "web",
                           .event = event, .fields = fields };
    if (gt_log_format(line, sizeof line, &entry) == GT_OK) {
        fprintf(stderr, "%s\n", line);
    }
}

/* SIGTERM / SIGINT: wake the loop's poll() through the stop pipe (all a
 * handler may safely do); errno is saved and restored. */
static void on_stop_signal(int signum)
{
    (void)signum;
    int saved_errno = errno;
    const char stop_byte = 's';
    if (stop_write_fd >= 0 && write(stop_write_fd, &stop_byte, 1) < 0) {
        /* nothing more a signal handler can do */
    }
    errno = saved_errno;
}

/* No SA_RESTART, so poll() returns EINTR and the loop sees the stop byte.
 * SIGPIPE is ignored as a second guard (sends already use MSG_NOSIGNAL). */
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

static void usage(const char *program)
{
    fprintf(stderr, "usage: %s [-p PORT] [-d dry] [-w wet] [-l lux_hours] LOG_DIR WEB_DIR\n"
                    "  e.g. %s -p 8080 /var/lib/plantpi build/web\n", program, program);
}

/* Read the arguments into *options. Returns 1, or 0 after printing usage. */
static int parse_args(int argc, char **argv, web_options *options)
{
    memset(options, 0, sizeof *options);
    options->port = GT_WEB_DEFAULT_PORT;
    gt_analysis_cfg_default(&options->analysis_cfg);
    gt_analysis_cfg *cfg = &options->analysis_cfg;
    int option;
    unsigned long value = 0;
    int ok = 1;
    /* Invariant: every option before optind has been applied. */
    while (ok && (option = getopt(argc, argv, "p:d:w:l:")) != -1) {
        switch (option) {
        case 'p': ok = gt_parse_ulong(optarg, 1, 65535, &options->port); break;
        case 'd': ok = gt_parse_ulong(optarg, 0, 65535, &value); cfg->soil_dry_raw = (uint32_t)value; break;
        case 'w': ok = gt_parse_ulong(optarg, 1, 65535, &value); cfg->soil_wet_raw = (uint32_t)value; break;
        case 'l': ok = gt_parse_ulong(optarg, 0, 10000000, &value); cfg->low_light_lux_hours = (double)value; break;
        default:  ok = 0; break;
        }
    }
    if (!ok || argc - optind != 2 || cfg->soil_wet_raw <= cfg->soil_dry_raw) {
        usage(argv[0]);
        return 0;
    }
    /* The hysteresis band follows the calibration constants, as in plant_notify. */
    cfg->hysteresis_raw = (cfg->soil_wet_raw - cfg->soil_dry_raw) * GT_ANALYSIS_HYSTERESIS_PCT / 100u;
    options->log_dir = argv[optind];
    options->web_dir = argv[optind + 1];
    return 1;
}

/* ---- answering requests ---- */

/* Copy WEB_DIR/<name> into body. 0 if it is missing, unreadable or too big. */
static int read_page_file(const char *web_dir, const char *name, char *body, size_t body_max,
                          size_t *length_out)
{
    char path[PATH_MAX_LEN];
    int written = snprintf(path, sizeof path, "%s/%s", web_dir, name);
    if (written < 0 || (size_t)written >= sizeof path) {
        return 0;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    size_t length = 0;
    ssize_t got = 0;   /* ssize_t: a signed size, so -1 can mean an error */
    /* Invariant: body[0..length) holds the file's first length bytes. */
    while (length < body_max && (got = read(fd, body + length, body_max - length)) > 0) {
        length += (size_t)got;
    }
    char extra;
    int too_big = length == body_max && read(fd, &extra, 1) > 0;
    close(fd);
    if (got < 0 || too_big) {
        return 0;
    }
    *length_out = length;
    return 1;
}

/* gt_web_respond_fn: a page file, or the status / history JSON. */
static void respond(void *ctx, gt_web_route route, char *body, size_t body_max,
                    gt_web_response *response)
{
    web_context *context = ctx;
    response->status_code = 200;
    response->content_type = gt_web_route_type(route);
    response->body_len = 0;
    gt_status status = GT_ERR_INVAL;
    const char *file = gt_web_route_file(route);
    if (file != NULL) {
        status = read_page_file(context->web_dir, file, body, body_max, &response->body_len)
                     ? GT_OK : GT_ERR_IO;
    } else if (route == GT_WEB_ROUTE_API_STATUS) {
        static gt_web_snapshot snapshot;   /* static: about 1.5 KiB, kept off the stack */
        gt_web_status_snapshot(context->status, gt_wall_us(), &snapshot);
        status = gt_web_json_status(&snapshot, body, body_max, &response->body_len);
    } else if (route == GT_WEB_ROUTE_API_HISTORY) {
        status = gt_web_json_history(context->status, body, body_max, &response->body_len);
    }
    if (status != GT_OK) {
        response->status_code = 500;   /* web_server.c writes the error text */
        response->body_len = 0;
    }
}

/* ---- reading the log ---- */

/* gt_log_record_fn: one record from the tail. Never asks to stop. */
static int on_record(void *fn_ctx, const gt_record *record)
{
    gt_web_status_feed(fn_ctx, record);
    return 0;
}

/* Place the tail GT_WEB_REPLAY_SEGMENTS days back, or at the first segment
 * if there are no more than that (or they can't be listed). */
static void place_tail(gt_log_tail *tail, const gt_file_ops *ops, void *ctx)
{
    static char segments[GT_FILE_LIST_MAX][GT_FILE_NAME_MAX];   /* static: 4 KiB */
    size_t count = 0;
    int marker = 0;
    gt_status status = gt_storage_list_segments(ops, ctx, segments, &count, &marker);
    if (status != GT_OK || count <= GT_WEB_REPLAY_SEGMENTS) {
        gt_log_tail_init(tail, NULL);
        return;
    }
    gt_log_cursor start;
    memset(&start, 0, sizeof start);
    memcpy(start.segment, segments[count - GT_WEB_REPLAY_SEGMENTS], GT_FILE_NAME_MAX);
    gt_log_tail_init(tail, &start);
}

/* One tail pass into the status. Returns 1 if more records are waiting.
 * A read failure is logged once per spell, and the page keeps showing
 * what it had (it then turns stale on its own). */
static int read_pass(gt_log_tail *tail, const gt_file_ops *ops, void *ctx,
                     gt_web_status *status, int *read_failing)
{
    gt_log_tail_pass pass;
    memset(&pass, 0, sizeof pass);
    gt_status result = gt_log_tail_pass_ops(tail, ops, ctx, GT_WEB_PASS_RECORDS, on_record,
                                            status, &pass);
    if (result != GT_OK) {
        if (!*read_failing) {
            char fields[32];
            snprintf(fields, sizeof fields, "status=%d", (int)result);
            log_line(GT_LOG_WARN, "web_log_read_error", fields);
        }
        *read_failing = 1;
        return 0;
    }
    if (*read_failing) {
        log_line(GT_LOG_INFO, "web_log_read_ok", NULL);
    }
    *read_failing = 0;
    return pass.more;
}

/* ---- logging client events ---- */

/* Log what gt_web_server_handle reported, each kind at most once a minute
 * (with the running totals), so a noisy client can't flood the journal. */
static void log_server_events(unsigned events, const gt_web_server *server, uint64_t mono_now_us)
{
    static uint64_t last_logged_us[5];   /* one per GT_WEB_EV_* bit below */
    static const struct {
        unsigned     bit;
        const char  *event;
        gt_log_level level;
    } kinds[] = {
        { GT_WEB_EV_REFUSED,      "web_client_refused", GT_LOG_WARN },
        { GT_WEB_EV_BAD_REQUEST,  "web_request_bad",    GT_LOG_WARN },
        { GT_WEB_EV_TIMEOUT,      "web_client_timeout", GT_LOG_INFO },
        { GT_WEB_EV_WRITE_ERROR,  "web_write_error",    GT_LOG_INFO },
        { GT_WEB_EV_ACCEPT_ERROR, "web_accept_error",   GT_LOG_WARN },
    };
    /* Invariant: kinds[0..index-1] have been logged if due. */
    for (size_t index = 0; index < sizeof kinds / sizeof kinds[0]; index++) {
        if (!(events & kinds[index].bit)) {
            continue;
        }
        if (last_logged_us[index] != 0 && mono_now_us - last_logged_us[index] < GT_WEB_LOG_QUIET_US) {
            continue;
        }
        last_logged_us[index] = mono_now_us;
        char fields[160];
        snprintf(fields, sizeof fields, "refused=%llu bad=%llu timeouts=%llu write_errors=%llu "
                 "errno=%d", (unsigned long long)server->refused,
                 (unsigned long long)server->bad_requests, (unsigned long long)server->timeouts,
                 (unsigned long long)server->write_errors, server->last_errno);
        log_line(kinds[index].level, kinds[index].event, fields);
    }
}

/* Log what gt_hb_client_tick reported, as plant_notify does. */
static void log_heartbeat_events(unsigned events, const gt_hb_client *client)
{
    if (events & GT_HB_EV_SEND_ERROR) {
        char fields[32];
        snprintf(fields, sizeof fields, "errno=%d", client->last_errno);
        log_line(GT_LOG_WARN, "heartbeat_send_error", fields);
    }
    if (events & GT_HB_EV_RECONNECT) {
        log_line(GT_LOG_INFO, "heartbeat_reconnect", NULL);
    }
}

/* ---- the service ---- */

/* Run until SIGTERM / SIGINT. Returns the exit code. */
static int serve(const web_options *options)
{
    static gt_web_status status;   /* static: about 12 KiB */
    static gt_web_server server;   /* static: room for 8 whole replies */
    static gt_log_tail tail;
    if (gt_web_status_init(&status, &options->analysis_cfg) != GT_OK) {
        fprintf(stderr, "web_server: bad thresholds\n");
        return 2;
    }
    const gt_file_ops *log_ops = NULL;
    void *log_ctx = NULL;
    if (gt_file_ops_linux_readonly(options->log_dir, &log_ops, &log_ctx) != GT_OK) {
        fprintf(stderr, "web_server: can't open log directory %s\n", options->log_dir);
        return 1;
    }
    web_context context = { .status = &status, .web_dir = options->web_dir };
    char fields[2 * PATH_MAX_LEN];
    if (gt_web_server_open(&server, (uint16_t)options->port, 0, respond, &context) != GT_OK) {
        snprintf(fields, sizeof fields, "port=%lu errno=%d", options->port, errno);
        log_line(GT_LOG_ERROR, "web_listen_error", fields);
        log_ops->destroy(log_ctx);
        return 1;
    }
    int stop_pipe[2] = { -1, -1 };
    if (pipe(stop_pipe) != 0) {
        fprintf(stderr, "web_server: can't make the stop pipe\n");
        gt_web_server_close(&server);
        log_ops->destroy(log_ctx);
        return 1;
    }
    stop_write_fd = stop_pipe[1];
    install_signals();
    place_tail(&tail, log_ops, log_ctx);
    snprintf(fields, sizeof fields, "port=%u log_dir=%s web_dir=%s", (unsigned)server.port,
             options->log_dir, options->web_dir);
    log_line(GT_LOG_INFO, "web_start", fields);

    /* Beats to the supervisor; started by hand (no GT_SUP_SOCK) it stays
     * off. A failed open only costs the beats, never the page. */
    gt_hb_client heartbeat;
    if (gt_hb_client_open(&heartbeat, GT_CHILD_WEB, getenv(GT_HB_SOCK_ENV)) != GT_OK) {
        log_line(GT_LOG_WARN, "heartbeat_open_error", NULL);
    }

    uint64_t next_pass_us = 0;   /* the first pass at once */
    int read_failing = 0;
    int stopping = 0;
    /* Invariant: every turn ran a pass if one was due, answered what was
     * ready, and beat if a beat was due. */
    while (!stopping) {
        uint64_t mono_now_us = gt_monotonic_us();
        if (mono_now_us >= next_pass_us) {
            int more = read_pass(&tail, log_ops, log_ctx, &status, &read_failing);
            next_pass_us = more ? mono_now_us : mono_now_us + GT_WEB_PASS_PERIOD_MS * 1000ull;
        }
        /* One thread, so stall_ms is 0; progress is records read. */
        log_heartbeat_events(gt_hb_client_tick(&heartbeat, gt_monotonic_ms(),
                                               (uint32_t)status.records, 0), &heartbeat);

        struct pollfd fds[GT_WEB_POLL_MAX + 1u];
        size_t count = gt_web_server_poll_fds(&server, fds, GT_WEB_POLL_MAX);
        fds[count] = (struct pollfd){ .fd = stop_pipe[0], .events = POLLIN };
        int wait_ms = next_pass_us <= gt_monotonic_us() ? 0 : LOOP_WAIT_MS;
        if (poll(fds, count + 1u, wait_ms) < 0 && errno != EINTR) {
            log_line(GT_LOG_ERROR, "poll_error", NULL);
            stopping = 1;
        }
        if (fds[count].revents & POLLIN) {
            stopping = 1;
        }
        mono_now_us = gt_monotonic_us();
        log_server_events(gt_web_server_handle(&server, fds, count, mono_now_us), &server,
                          mono_now_us);
    }

    snprintf(fields, sizeof fields, "records=%llu events=%llu served=%llu refused=%llu "
             "bad=%llu", (unsigned long long)status.records,
             (unsigned long long)status.events_total, (unsigned long long)server.served,
             (unsigned long long)server.refused, (unsigned long long)server.bad_requests);
    log_line(GT_LOG_INFO, "web_stop", fields);
    gt_hb_client_close(&heartbeat);
    gt_web_server_close(&server);
    stop_write_fd = -1;
    close(stop_pipe[0]);
    close(stop_pipe[1]);
    log_ops->destroy(log_ctx);
    return 0;
}

int main(int argc, char **argv)
{
    web_options options;
    if (!parse_args(argc, argv, &options)) {
        return 2;
    }
    return serve(&options);
}
