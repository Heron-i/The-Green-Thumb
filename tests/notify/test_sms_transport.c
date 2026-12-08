/* Unit tests for the curl transport (src/notify/sms_transport.c), with a
 * small shell script standing in for /usr/bin/curl.
 *
 * Purpose: the glue between the options text (sms_curl.c) and the child
 * process (sms_spawn.c) is what plant_notify really sends with; these
 * check that the stand-in "curl" gets the options on its standard input
 * (to, from, body, the user line with the token) and nothing on its
 * command line but "-K -", that its answer comes back through poll, and
 * that a body that can never be sent is refused before any process starts.
 * The script writes a 201 if its input has everything, else 500. Run under
 * make test / asan / memcheck. Implements STR-01 through STR-04. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "ipc.h"
#include "sms_config.h"
#include "sms_curl.h"
#include "sms_transport.h"

#define SID   "AC0123456789abcdef0123456789abcdef"
#define TOKEN "f00dfeedf00dfeedf00dfeedf00dfeed"
#define SEC_US 1000000ull

/* The stand-in curl: checks its arguments are exactly "-K -" and its input
 * holds every option the real one needs. */
#define FAKE_CURL_SCRIPT \
    "#!/bin/sh\n" \
    "[ \"$#\" = 2 ] && [ \"$1\" = -K ] && [ \"$2\" = - ] || { printf 400; exit 0; }\n" \
    "input=$(cat)\n" \
    "for want in 'user = \"" SID ":" TOKEN "\"' 'To=+15552223333' 'From=+15550001111' " \
    "'Body=hello plant' 'max-time = 20'; do\n" \
    "  case \"$input\" in *\"$want\"*) ;; *) printf 500; exit 0;; esac\n" \
    "done\n" \
    "printf 201\n"

static uint64_t mono_now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * SEC_US + (uint64_t)now.tv_nsec / 1000u;
}

/* Write `script` to a new executable temp file; its path into path_out. */
static int write_script(const char *script, char path_out[32])
{
    strcpy(path_out, "/tmp/fake_curl_XXXXXX");
    int fd = mkstemp(path_out);
    if (fd < 0) {
        return 0;
    }
    size_t len = strlen(script);
    int ok = write(fd, script, len) == (ssize_t)len;
    close(fd);
    return ok && chmod(path_out, 0700) == 0;   /* 0700: owner may read, write, run */
}

/* A transport using `script_path` as curl. argv must outlive the transport. */
static void transport_with(gt_sms_curl_transport *transport, char *argv[4], char *script_path)
{
    gt_sms_config config;
    memset(&config, 0, sizeof config);
    strcpy(config.account_sid, SID);
    strcpy(config.auth_token, TOKEN);
    strcpy(config.from, "+15550001111");
    strcpy(config.to, "+15552223333");
    strcpy(config.api_base, GT_SMS_DEFAULT_API);
    gt_sms_curl_transport_init(transport, &config);
    argv[0] = script_path;
    argv[1] = (char *)"-K";
    argv[2] = (char *)"-";
    argv[3] = NULL;
    transport->argv = argv;
}

/* Poll until the send ends (5 s at most). 1 if it ended. */
static int poll_to_end(gt_sms_curl_transport *transport, gt_sms_outcome *outcome)
{
    const gt_sms_transport_ops *ops = gt_sms_curl_transport_ops();
    const struct timespec pause = { 0, 2000000L };
    uint64_t give_up_us = mono_now_us() + 5u * SEC_US;
    /* Invariant: every poll so far said the send is still going. */
    while (mono_now_us() < give_up_us) {
        if (ops->poll(transport, mono_now_us(), outcome)) {
            return 1;
        }
        nanosleep(&pause, NULL);
    }
    ops->cancel(transport);
    return 0;
}

/* ---- STR-01: the options reach "curl" on its input; 201 comes back ---- */
static void test_str01_options_reach_curl(void)
{
    char script[32];
    CHECK(write_script(FAKE_CURL_SCRIPT, script));
    static gt_sms_curl_transport transport;
    char *argv[4];
    transport_with(&transport, argv, script);
    gt_sms_outcome outcome;
    memset(&outcome, 0, sizeof outcome);

    CHECK_EQ(gt_sms_curl_transport_ops()->start(&transport, "hello plant", mono_now_us()), GT_OK);
    CHECK(poll_to_end(&transport, &outcome));
    CHECK_EQ(outcome.exited, 1);
    CHECK_EQ(outcome.http_code, 201);
    CHECK_EQ(gt_sms_classify(&outcome, NULL), GT_OUTBOX_RESULT_SENT);
    unlink(script);
}

/* ---- STR-02: a different body is noticed (the check is real) ----
 * The script wants "Body=hello plant"; sent "goodbye": 500. */
static void test_str02_wrong_body_noticed(void)
{
    char script[32];
    CHECK(write_script(FAKE_CURL_SCRIPT, script));
    static gt_sms_curl_transport transport;
    char *argv[4];
    transport_with(&transport, argv, script);
    gt_sms_outcome outcome;

    CHECK_EQ(gt_sms_curl_transport_ops()->start(&transport, "goodbye", mono_now_us()), GT_OK);
    CHECK(poll_to_end(&transport, &outcome));
    CHECK_EQ(outcome.http_code, 500);
    unlink(script);
}

/* ---- STR-03: a body that can't be sent: GT_ERR_INVAL, no process ----
 * A line break in the body: start refuses, and the child never ran. */
static void test_str03_bad_body_no_process(void)
{
    static gt_sms_curl_transport transport;
    char *argv[4];
    transport_with(&transport, argv, (char *)"/bin/false");
    gt_sms_outcome outcome;

    CHECK_EQ(gt_sms_curl_transport_ops()->start(&transport, "line\nbreak", mono_now_us()),
             GT_ERR_INVAL);
    CHECK_EQ(transport.child.running, 0);
    CHECK_EQ(gt_sms_curl_transport_ops()->poll(&transport, mono_now_us(), &outcome), 0);
}

/* ---- STR-04: cancel stops a hung "curl" at once ---- */
static void test_str04_cancel(void)
{
    char script[32];
    CHECK(write_script("#!/bin/sh\nexec sleep 5\n", script));
    static gt_sms_curl_transport transport;
    char *argv[4];
    transport_with(&transport, argv, script);
    uint64_t started_us = mono_now_us();

    CHECK_EQ(gt_sms_curl_transport_ops()->start(&transport, "hello plant", started_us), GT_OK);
    gt_sms_curl_transport_ops()->cancel(&transport);
    CHECK_EQ(transport.child.running, 0);
    CHECK(mono_now_us() - started_us < 2u * SEC_US);
    unlink(script);
}

static const test_case_t tests[] = {
    { "STR-01", "options reach curl on its input; 201 back", test_str01_options_reach_curl },
    { "STR-02", "a different body is noticed",              test_str02_wrong_body_noticed },
    { "STR-03", "unsendable body: refused, no process",     test_str03_bad_body_no_process },
    { "STR-04", "cancel stops a hung curl at once",         test_str04_cancel },
};

int main(void)
{
    return RUN_TESTS(tests);
}
