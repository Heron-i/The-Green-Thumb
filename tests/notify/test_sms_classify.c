/* Unit tests for sorting how a send ended into sent / give up / try again
 * (src/notify/sms_curl.c: gt_sms_parse_http_code, gt_sms_classify).
 *
 * Purpose: retrying a text that can never go out (a wrong number, a wrong
 * token) wastes a day of attempts; not retrying one that failed only
 * because the Wi-Fi was down loses it. The rules (sms_curl.h): 2xx SENT;
 * 429 and 5xx RETRY; any other 4xx PERMANENT; killed, a curl exit code but
 * 0, no status or a 1xx/3xx RETRY. The status is exactly three digits in
 * curl's output; "000" is none. Run under make test / asan / memcheck.
 * Implements SCL-01 through SCL-04. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "notify_outbox.h"
#include "sms_curl.h"

/* An outcome of a curl that exited with exit_code after printing http_code. */
static gt_sms_outcome exited_with(int exit_code, int http_code)
{
    return (gt_sms_outcome){ .exited = 1, .exit_code = exit_code, .http_code = http_code };
}

/* ---- SCL-01: the HTTP status is three digits ---- */
static void test_scl01_parse_http_code(void)
{
    CHECK_EQ(gt_sms_parse_http_code("201", 3u), 201);
    CHECK_EQ(gt_sms_parse_http_code("429\n", 4u), 429);
    CHECK_EQ(gt_sms_parse_http_code("503 \r\n", 6u), 503);
    CHECK_EQ(gt_sms_parse_http_code("000", 3u), 0);
    CHECK_EQ(gt_sms_parse_http_code("", 0u), 0);
    CHECK_EQ(gt_sms_parse_http_code("20", 2u), 0);
    CHECK_EQ(gt_sms_parse_http_code("2010", 4u), 0);
    CHECK_EQ(gt_sms_parse_http_code("abc", 3u), 0);
    CHECK_EQ(gt_sms_parse_http_code("201x", 4u), 0);
    CHECK_EQ(gt_sms_parse_http_code(NULL, 3u), 0);
}

/* ---- SCL-02: Twilio's answers ----
 * 201 and 200: SENT ("sent"). 400, 401, 403, 404, 422: PERMANENT
 * ("http"). 429, 500, 503: RETRY ("http"). 302, 100: RETRY. */
static void test_scl02_http_answers(void)
{
    const char *reason = NULL;
    gt_sms_outcome outcome = exited_with(0, 201);
    CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_SENT);
    CHECK(reason != NULL && strcmp(reason, "sent") == 0);
    outcome = exited_with(0, 200);
    CHECK_EQ(gt_sms_classify(&outcome, NULL), GT_OUTBOX_RESULT_SENT);

    const int permanent[] = { 400, 401, 403, 404, 422 };
    /* Invariant: each code below code_index was PERMANENT. */
    for (size_t code_index = 0; code_index < sizeof permanent / sizeof permanent[0];
         code_index++) {
        outcome = exited_with(0, permanent[code_index]);
        CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_PERMANENT);
        CHECK(reason != NULL && strcmp(reason, "http") == 0);
    }
    const int retry[] = { 429, 500, 503, 302, 100 };
    /* Invariant: each code below code_index was RETRY. */
    for (size_t code_index = 0; code_index < sizeof retry / sizeof retry[0]; code_index++) {
        outcome = exited_with(0, retry[code_index]);
        CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_RETRY);
        CHECK(reason != NULL && strcmp(reason, "http") == 0);
    }
}

/* ---- SCL-03: no answer at all is tried again ----
 * Killed for time ("timeout"); killed by a signal ("killed"); curl exit 6
 * (no DNS) or 28 (timed out) ("curl_exit"), even with a status printed;
 * exit 0 but no status ("no_http_code"). All RETRY. */
static void test_scl03_no_answer_retries(void)
{
    const char *reason = NULL;
    gt_sms_outcome outcome = { .timed_out = 1 };
    CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_RETRY);
    CHECK(reason != NULL && strcmp(reason, "timeout") == 0);

    outcome = (gt_sms_outcome){ .exited = 0 };
    CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_RETRY);
    CHECK(reason != NULL && strcmp(reason, "killed") == 0);

    outcome = exited_with(6, 0);
    CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_RETRY);
    CHECK(reason != NULL && strcmp(reason, "curl_exit") == 0);
    outcome = exited_with(28, 201);
    CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_RETRY);

    outcome = exited_with(0, 0);
    CHECK_EQ(gt_sms_classify(&outcome, &reason), GT_OUTBOX_RESULT_RETRY);
    CHECK(reason != NULL && strcmp(reason, "no_http_code") == 0);
}

/* ---- SCL-04: a NULL outcome is RETRY ---- */
static void test_scl04_null_outcome(void)
{
    CHECK_EQ(gt_sms_classify(NULL, NULL), GT_OUTBOX_RESULT_RETRY);
}

static const test_case_t tests[] = {
    { "SCL-01", "the HTTP status is three digits",          test_scl01_parse_http_code },
    { "SCL-02", "Twilio's answers: sent, permanent, retry", test_scl02_http_answers },
    { "SCL-03", "no answer at all is tried again",          test_scl03_no_answer_retries },
    { "SCL-04", "a NULL outcome is RETRY",                  test_scl04_null_outcome },
};

int main(void)
{
    return RUN_TESTS(tests);
}
