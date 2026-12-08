/* plant_notify: texts the plant's carer when the plant needs something
 * (soil dry or too wet, too little light, a sensor gone quiet, no data at
 * all), when it is watered, and when things are back to normal.
 *
 * Purpose: the process around notify_runner.c, which does all the work and
 * is tested on fakes. This file only reads the arguments and the SMS
 * settings, opens the two directories, runs the loop with the real clocks,
 * handles signals and prints log lines. It reads the log directory read
 * only (gt_file_ops_linux_readonly) and writes only its own state
 * directory, so it can never disturb storage (Mechanism D); a send runs in
 * a curl child it never waits on, so a dead network can't stall it.
 *
 * Modes:
 *   plant_notify [-c CONFIG] [-n] [-d dry] [-w wet] [-l lux_hours] LOG_DIR STATE_DIR
 *       the service: every GT_NOTIFY_PASS_PERIOD_MS read new records (sooner
 *       while a pass says more are waiting), tick about 10 times a second,
 *       until SIGTERM or SIGINT; then stop (cancel a send in flight, save).
 *       Under the supervisor (supervisor_main -N) it beats on sup.sock as
 *       child "notify" once a second, from the same loop; a pass reads at
 *       most GT_NOTIFY_PASS_RECORDS records, so a beat is never long late.
 *   plant_notify [-c CONFIG] -t
 *       send one test text and exit 0 if Twilio took it, else 1.
 *   plant_notify [-c CONFIG] [-n] [-d/-w/-l] -r LOG_DIR
 *       read a recorded log from its start as if live (record times are
 *       "now"), send (or with -n, log) what it finds, and exit. No state.
 *   -c CONFIG   the SMS settings file (sms_config.h); default
 *               $CREDENTIALS_DIRECTORY/sms (systemd LoadCredential)
 *   -n          dry run: log each text (sms_dry_run) instead of sending
 *   -d/-w/-l    soil dry and wet raw counts, low-light lux-hours, as in
 *               plant_analyze (until calibration sets the defaults)
 *
 * If the settings can't be read the service still runs: it logs
 * notify_config_missing (or notify_config_error) once, keeps analysing
 * and queueing, and every send fails with reason=start, so texts wait (up
 * to 24 h) for a restart with good settings rather than being lost or
 * making the supervisor restart it over and over.
 *
 * Log lines go to stderr in gt_log_format's format, component
 * "plant_notify" (notify_runner.h lists the events). */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "analysis.h"
#include "gt_log.h"
#include "heartbeat.h"
#include "notify_msg.h"
#include "notify_runner.h"
#include "parse_num.h"
#include "sms_config.h"
#include "sms_curl.h"
#include "sms_transport.h"
#include "storage_io.h"

#define GT_NOTIFY_PASS_PERIOD_MS 60000u   /* read new records every 60 s (DESIGN.md) */
#define LOOP_WAIT_MS             100      /* one loop turn at least this often */
#define LOG_LINE_MAX             512      /* room for a dry-run text in a line */
#define TEST_SEND_MAX_MS         30000u   /* -t gives up after this */
#define PATH_MAX_LEN             256

/* The write end of the stop pipe, for the signal handler. */
static int stop_write_fd = -1;

typedef struct {
    const char     *config_path;   /* -c, or NULL */
    int             dry_run;       /* -n */
    int             send_test;     /* -t */
    int             replay_log;    /* -r */
    gt_analysis_cfg analysis_cfg;  /* -d / -w / -l */
    const char     *log_dir;
    const char     *state_dir;
} notify_options;

/* Wall-clock time in us since the epoch. */
static uint64_t wall_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

/* Monotonic time in us (never jumps, even when NTP sets the clock). */
static uint64_t mono_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

/* The log callback: one gt_log_format line on stderr. */
static void log_line(void *log_ctx, gt_log_level level, const char *event, const char *fields)
{
    (void)log_ctx;
    char line[LOG_LINE_MAX];
    gt_log_entry entry = { .timestamp_us = wall_us(), .level = level,
                           .component = "plant_notify", .event = event, .fields = fields };
    if (gt_log_format(line, sizeof line, &entry) == GT_OK) {
        fprintf(stderr, "%s\n", line);
    }
}

/* SIGTERM / SIGINT: wake the loop's poll() by writing one byte to the stop
 * pipe (all a handler may safely do). errno is saved and restored. */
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

/* Install the stop handler, and ignore SIGPIPE. SIGCHLD stays at its
 * default: the curl child must be reapable (sms_spawn.h). No SA_RESTART,
 * so poll() returns EINTR and the loop sees the stop byte. */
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
    fprintf(stderr,
            "usage: %s [-c CONFIG] [-n] [-d dry] [-w wet] [-l lux_hours] LOG_DIR STATE_DIR\n"
            "       %s [-c CONFIG] -t                 send one test text\n"
            "       %s [-c CONFIG] [-n] [-d/-w/-l] -r LOG_DIR   replay a recorded log\n",
            program, program, program);
}

/* Read the arguments into *options. Returns 1, or 0 after printing usage. */
static int parse_args(int argc, char **argv, notify_options *options)
{
    memset(options, 0, sizeof *options);
    gt_analysis_cfg_default(&options->analysis_cfg);
    gt_analysis_cfg *cfg = &options->analysis_cfg;
    int option;
    unsigned long value = 0;
    int ok = 1;
    /* Invariant: every option before optind has been applied. */
    while (ok && (option = getopt(argc, argv, "c:ntrd:w:l:")) != -1) {
        switch (option) {
        case 'c': options->config_path = optarg; break;
        case 'n': options->dry_run = 1; break;
        case 't': options->send_test = 1; break;
        case 'r': options->replay_log = 1; break;
        case 'd': ok = gt_parse_ulong(optarg, 0, 65535, &value); cfg->soil_dry_raw = (uint32_t)value; break;
        case 'w': ok = gt_parse_ulong(optarg, 1, 65535, &value); cfg->soil_wet_raw = (uint32_t)value; break;
        case 'l': ok = gt_parse_ulong(optarg, 0, 10000000, &value); cfg->low_light_lux_hours = (double)value; break;
        default:  ok = 0; break;
        }
    }
    int positional = argc - optind;
    if (options->send_test) {
        ok = ok && positional == 0 && !options->replay_log && !options->dry_run;
    } else if (options->replay_log) {
        ok = ok && positional == 1;
    } else {
        ok = ok && positional == 2;
    }
    if (!ok || cfg->soil_wet_raw <= cfg->soil_dry_raw) {
        usage(argv[0]);
        return 0;
    }
    /* The hysteresis band follows the calibration constants, as in plant_analyze. */
    cfg->hysteresis_raw = (cfg->soil_wet_raw - cfg->soil_dry_raw) * GT_ANALYSIS_HYSTERESIS_PCT / 100u;
    if (positional >= 1) {
        options->log_dir = argv[optind];
    }
    if (positional == 2) {
        options->state_dir = argv[optind + 1];
    }
    return 1;
}

/* Load the SMS settings into *config. Returns 1, or 0 after logging why
 * (notify_config_missing or notify_config_error; never a value). */
static int load_config(const notify_options *options, gt_sms_config *config)
{
    char path[PATH_MAX_LEN];
    char problem[GT_SMS_PROBLEM_MAX];
    char fields[PATH_MAX_LEN + GT_SMS_PROBLEM_MAX + 32];   /* room for "path=... problem=..." */
    if (gt_sms_config_path(options->config_path, getenv("CREDENTIALS_DIRECTORY"), path,
                           sizeof path) != GT_OK) {
        log_line(NULL, GT_LOG_ERROR, "notify_config_missing",
                 "why=no_-c_and_no_CREDENTIALS_DIRECTORY");
        return 0;
    }
    gt_status status = gt_sms_config_load(path, config, problem, sizeof problem);
    if (status == GT_OK) {
        char masked[16];
        gt_sms_mask_phone(config->to, masked, sizeof masked);
        snprintf(fields, sizeof fields, "to=%s", masked);
        log_line(NULL, GT_LOG_INFO, "notify_config_loaded", fields);
        return 1;
    }
    snprintf(fields, sizeof fields, "path=%s problem=\"%s\"", path, problem);
    log_line(NULL, GT_LOG_ERROR, status == GT_ERR_IO ? "notify_config_missing"
                                                     : "notify_config_error", fields);
    return 0;
}

/* A transport for a service without settings: every send fails to start
 * (and is retried), so texts wait for a restart with good settings. */
static gt_status unconfigured_start(void *ctx, const char *body, uint64_t mono_now_us)
{
    (void)ctx;
    (void)body;
    (void)mono_now_us;
    return GT_ERR_IO;
}

static int unconfigured_poll(void *ctx, uint64_t mono_now_us, gt_sms_outcome *outcome_out)
{
    (void)ctx;
    (void)mono_now_us;
    (void)outcome_out;
    return 0;
}

static void unconfigured_cancel(void *ctx)
{
    (void)ctx;
}

static const gt_sms_transport_ops unconfigured_ops = {
    .start = unconfigured_start, .poll = unconfigured_poll, .cancel = unconfigured_cancel,
};

/* Sleep `ms` milliseconds. */
static void nap_ms(long ms)
{
    struct timespec pause = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&pause, NULL);
}

/* -t: send one test text. Exit code 0 if Twilio took it. */
static int send_test(const notify_options *options)
{
    static gt_sms_curl_transport transport;
    gt_sms_config config;
    if (!load_config(options, &config)) {
        return 1;
    }
    gt_sms_curl_transport_init(&transport, &config);
    const gt_sms_transport_ops *ops = gt_sms_curl_transport_ops();
    gt_notify_msg msg = { .kind = GT_NOTIFY_TEST };
    char body[GT_NOTIFY_SMS_MAX + 1u];
    gt_notify_msg_format(&msg, body, sizeof body);
    if (ops->start(&transport, body, mono_us()) != GT_OK) {
        log_line(NULL, GT_LOG_ERROR, "sms_failed", "kind=test reason=start");
        return 1;
    }
    gt_sms_outcome outcome;
    memset(&outcome, 0, sizeof outcome);
    uint64_t give_up_us = mono_us() + (uint64_t)TEST_SEND_MAX_MS * 1000u;
    int ended = 0;
    /* Invariant: every poll so far said the send is still going. */
    while (!ended && mono_us() < give_up_us) {
        ended = ops->poll(&transport, mono_us(), &outcome);
        if (!ended) {
            nap_ms(50);
        }
    }
    if (!ended) {
        ops->cancel(&transport);
        outcome.timed_out = 1;
    }
    const char *reason = NULL;
    gt_outbox_result result = gt_sms_classify(&outcome, &reason);
    char fields[96];
    snprintf(fields, sizeof fields, "kind=test reason=%s http=%d exit=%d", reason,
             outcome.http_code, outcome.exit_code);
    log_line(NULL, result == GT_OUTBOX_RESULT_SENT ? GT_LOG_INFO : GT_LOG_ERROR,
             result == GT_OUTBOX_RESULT_SENT ? "sms_sent" : "sms_failed", fields);
    return result == GT_OUTBOX_RESULT_SENT ? 0 : 1;
}

/* Fill runner args shared by the service and -r: thresholds, the log,
 * logging, and the transport (curl with settings, the unconfigured one
 * without, or none for -n). */
static void common_args(const notify_options *options, gt_notify_runner_args *args,
                        gt_sms_curl_transport *transport)
{
    memset(args, 0, sizeof *args);
    args->analysis_cfg = options->analysis_cfg;
    args->log = log_line;
    if (options->dry_run) {
        return;   /* no transport: dry run */
    }
    gt_sms_config config;
    if (load_config(options, &config)) {
        gt_sms_curl_transport_init(transport, &config);
        args->transport = gt_sms_curl_transport_ops();
        args->transport_ctx = transport;
    } else {
        args->transport = &unconfigured_ops;
    }
}

/* One summary line when the run ends. */
static void log_stop(const char *event, const gt_notify_runner *runner)
{
    char fields[160];
    snprintf(fields, sizeof fields, "records=%llu alerts=%llu waterings=%llu sent=%lu queued=%lu",
             (unsigned long long)runner->records, (unsigned long long)runner->alerts,
             (unsigned long long)runner->waterings, (unsigned long)runner->outbox.sent,
             (unsigned long)gt_outbox_count(&runner->outbox));
    log_line(NULL, GT_LOG_INFO, event, fields);
}

/* -r: read a recorded log from its start, send what it finds, exit. */
static int replay_log(const notify_options *options)
{
    static gt_notify_runner runner;
    static gt_sms_curl_transport transport;
    gt_notify_runner_args args;
    common_args(options, &args, &transport);
    if (gt_file_ops_linux_readonly(options->log_dir, &args.log_ops, &args.log_dir) != GT_OK) {
        fprintf(stderr, "plant_notify: can't open %s\n", options->log_dir);
        return 1;
    }
    args.from_start = 1;
    int exit_code = 0;
    if (gt_notify_runner_start(&runner, &args, wall_us(), mono_us()) != GT_OK) {
        fprintf(stderr, "plant_notify: bad thresholds\n");
        exit_code = 2;
    } else {
        /* Invariant: every record before the tail's cursor has been fed. */
        while (gt_notify_runner_pass(&runner, wall_us(), mono_us())) {
            gt_notify_runner_tick(&runner, wall_us(), mono_us());
        }
        gt_notify_runner_tick(&runner, wall_us(), mono_us());
        /* Invariant: each turn either finished or advanced a send. */
        while (gt_notify_runner_busy(&runner, wall_us())) {
            gt_notify_runner_tick(&runner, wall_us(), mono_us());
            nap_ms(20);
        }
        log_stop("notify_replay_end", &runner);
    }
    args.log_ops->destroy(args.log_dir);
    return exit_code;
}

/* Log what gt_hb_client_tick reported (heartbeat.h): a failed spell once,
 * with its errno, and the first good beat after it. As in hub_main.c. */
static void log_heartbeat_events(unsigned events, const gt_hb_client *client)
{
    if (events & GT_HB_EV_SEND_ERROR) {
        char fields[32];
        snprintf(fields, sizeof fields, "errno=%d", client->last_errno);
        log_line(NULL, GT_LOG_WARN, "heartbeat_send_error", fields);
    }
    if (events & GT_HB_EV_RECONNECT) {
        log_line(NULL, GT_LOG_INFO, "heartbeat_reconnect", NULL);
    }
}

/* The service: run until SIGTERM / SIGINT. */
static int serve(const notify_options *options)
{
    static gt_notify_runner runner;
    static gt_sms_curl_transport transport;
    gt_notify_runner_args args;
    common_args(options, &args, &transport);
    if (gt_file_ops_linux_readonly(options->log_dir, &args.log_ops, &args.log_dir) != GT_OK) {
        fprintf(stderr, "plant_notify: can't open log directory %s\n", options->log_dir);
        return 1;
    }
    if (gt_file_ops_linux(options->state_dir, &args.state_ops, &args.state_dir) != GT_OK) {
        fprintf(stderr, "plant_notify: can't open state directory %s\n", options->state_dir);
        args.log_ops->destroy(args.log_dir);
        return 1;
    }
    int stop_pipe[2] = { -1, -1 };
    if (pipe(stop_pipe) != 0
        || gt_notify_runner_start(&runner, &args, wall_us(), mono_us()) != GT_OK) {
        fprintf(stderr, "plant_notify: can't start (pipe or bad thresholds)\n");
        args.log_ops->destroy(args.log_dir);
        args.state_ops->destroy(args.state_dir);
        return 1;
    }
    stop_write_fd = stop_pipe[1];
    install_signals();
    char fields[2 * PATH_MAX_LEN];
    snprintf(fields, sizeof fields, "log_dir=%s state_dir=%s dry_run=%d", options->log_dir,
             options->state_dir, options->dry_run);
    log_line(NULL, GT_LOG_INFO, "notify_start", fields);

    /* Beats to the supervisor; started by hand (no GT_SUP_SOCK) it stays
     * off. A failed open only costs the beats, never the texts. */
    gt_hb_client heartbeat;
    if (gt_hb_client_open(&heartbeat, GT_CHILD_NOTIFY, getenv(GT_HB_SOCK_ENV)) != GT_OK) {
        log_line(NULL, GT_LOG_WARN, "heartbeat_open_error", NULL);
    }

    uint64_t next_pass_us = 0;   /* the first pass at once */
    int stopping = 0;
    /* Invariant: every turn ran a pass if one was due, then a tick and a
     * beat (if one was due). */
    while (!stopping) {
        uint64_t mono_now_us = mono_us();
        if (mono_now_us >= next_pass_us) {
            int more = gt_notify_runner_pass(&runner, wall_us(), mono_now_us);
            next_pass_us = more ? mono_now_us : mono_now_us + GT_NOTIFY_PASS_PERIOD_MS * 1000ull;
        }
        gt_notify_runner_tick(&runner, wall_us(), mono_us());
        /* One thread, so stall_ms is 0; progress is records read (live and replay). */
        uint32_t records_read = (uint32_t)(runner.records + runner.replayed_records);
        log_heartbeat_events(gt_hb_client_tick(&heartbeat, mono_us() / 1000u, records_read, 0),
                             &heartbeat);

        struct pollfd stop_poll = { .fd = stop_pipe[0], .events = POLLIN };
        int ready = poll(&stop_poll, 1, next_pass_us <= mono_us() ? 0 : LOOP_WAIT_MS);
        if (ready > 0 && (stop_poll.revents & POLLIN)) {
            stopping = 1;
        }
    }

    gt_notify_runner_stop(&runner, wall_us(), mono_us());
    log_stop("notify_stop", &runner);
    gt_hb_client_close(&heartbeat);
    stop_write_fd = -1;
    close(stop_pipe[0]);
    close(stop_pipe[1]);
    args.log_ops->destroy(args.log_dir);
    args.state_ops->destroy(args.state_dir);
    return 0;
}

int main(int argc, char **argv)
{
    notify_options options;
    if (!parse_args(argc, argv, &options)) {
        return 2;
    }
    if (options.send_test) {
        return send_test(&options);
    }
    if (options.replay_log) {
        return replay_log(&options);
    }
    return serve(&options);
}
