/* Unit tests for building curl's options for one Twilio text
 * (src/notify/sms_curl.c: gt_sms_curl_config, gt_sms_curl_argv).
 *
 * Purpose: the auth token is a password, so it must never be on curl's
 * command line (anyone can read those with `ps`), and a message body must
 * never be able to smuggle in a curl option of its own. The rules
 * (sms_curl.h): the command line is only "curl -K -"; the options text is
 * pinned; " and \ in values are escaped; a control character anywhere is
 * refused; a text that doesn't fit is GT_ERR_FULL with "" left behind.
 * Run under make test / asan / memcheck. Implements SCA-01 through SCA-05. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "sms_config.h"
#include "sms_curl.h"

#define SID   "AC0123456789abcdef0123456789abcdef"
#define TOKEN "f00dfeedf00dfeedf00dfeedf00dfeed"
#define FROM  "+15550001111"
#define TO    "+15552223333"

/* The settings every case sends with. */
static gt_sms_config test_config(void)
{
    gt_sms_config config;
    memset(&config, 0, sizeof config);
    strcpy(config.account_sid, SID);
    strcpy(config.auth_token, TOKEN);
    strcpy(config.from, FROM);
    strcpy(config.to, TO);
    strcpy(config.api_base, GT_SMS_DEFAULT_API);
    return config;
}

/* ---- SCA-01: the options text is pinned ---- */
static void test_sca01_options_pinned(void)
{
    gt_sms_config config = test_config();
    char text[GT_SMS_CONFIG_TEXT_MAX];
    size_t len = 0;
    const char *expected =
        "url = \"https://api.twilio.com/2010-04-01/Accounts/" SID "/Messages.json\"\n"
        "user = \"" SID ":" TOKEN "\"\n"
        "data-urlencode = \"To=" TO "\"\n"
        "data-urlencode = \"From=" FROM "\"\n"
        "data-urlencode = \"Body=Green Thumb: test message.\"\n"
        "proto = \"=https\"\n"
        "connect-timeout = 10\n"
        "max-time = 20\n"
        "silent\n"
        "output = \"/dev/null\"\n"
        "write-out = \"%{http_code}\"\n";

    CHECK_EQ(gt_sms_curl_config(&config, "Green Thumb: test message.", text, sizeof text, &len),
             GT_OK);
    CHECK(strcmp(text, expected) == 0);
    CHECK_EQ(len, strlen(expected));
}

/* ---- SCA-02: the command line holds no secret ----
 * argv is exactly { /usr/bin/curl, -K, -, NULL }: no token, SID or number. */
static void test_sca02_argv_has_no_secret(void)
{
    char *const *argv = gt_sms_curl_argv();

    CHECK(strcmp(argv[0], "/usr/bin/curl") == 0);
    CHECK(strcmp(argv[1], "-K") == 0);
    CHECK(strcmp(argv[2], "-") == 0);
    CHECK(argv[3] == NULL);
}

/* ---- SCA-03: quotes and backslashes are escaped ----
 * A body with " and \ comes out as \" and \\ inside its quotes. */
static void test_sca03_escaping(void)
{
    gt_sms_config config = test_config();
    char text[GT_SMS_CONFIG_TEXT_MAX];

    CHECK_EQ(gt_sms_curl_config(&config, "say \"hi\" \\o/", text, sizeof text, NULL), GT_OK);
    CHECK(strstr(text, "data-urlencode = \"Body=say \\\"hi\\\" \\\\o/\"\n") != NULL);
}

/* ---- SCA-04: control characters are refused ----
 * A body with a line break (it could start a new curl option, e.g.
 * "\nurl = ..."), a tab, a byte 0x01 or DEL: GT_ERR_INVAL, out "". The
 * same for a line break in a config value. */
static void test_sca04_control_chars_refused(void)
{
    gt_sms_config config = test_config();
    char text[GT_SMS_CONFIG_TEXT_MAX];
    const char *bad_bodies[] = { "hi\nurl = \"http://evil\"", "a\tb", "a\x01" "b", "a\x7f" "b" };

    /* Invariant: each bad body below body_index was refused. */
    for (size_t body_index = 0; body_index < sizeof bad_bodies / sizeof bad_bodies[0];
         body_index++) {
        strcpy(text, "junk");
        CHECK_EQ(gt_sms_curl_config(&config, bad_bodies[body_index], text, sizeof text, NULL),
                 GT_ERR_INVAL);
        CHECK(text[0] == '\0');
    }
    strcpy(config.to, "+1555\n");
    CHECK_EQ(gt_sms_curl_config(&config, "ok", text, sizeof text, NULL), GT_ERR_INVAL);
}

/* ---- SCA-05: too small a buffer, and NULL arguments ----
 * 100 bytes: GT_ERR_FULL, out "". NULL config, body or out, or size 0:
 * GT_ERR_INVAL. */
static void test_sca05_full_and_null(void)
{
    gt_sms_config config = test_config();
    char text[GT_SMS_CONFIG_TEXT_MAX];

    strcpy(text, "junk");
    CHECK_EQ(gt_sms_curl_config(&config, "ok", text, 100u, NULL), GT_ERR_FULL);
    CHECK(text[0] == '\0');
    CHECK_EQ(gt_sms_curl_config(NULL, "ok", text, sizeof text, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_curl_config(&config, NULL, text, sizeof text, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_curl_config(&config, "ok", NULL, sizeof text, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_curl_config(&config, "ok", text, 0u, NULL), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    { "SCA-01", "the options text is pinned",               test_sca01_options_pinned },
    { "SCA-02", "the command line holds no secret",         test_sca02_argv_has_no_secret },
    { "SCA-03", "quotes and backslashes are escaped",       test_sca03_escaping },
    { "SCA-04", "control characters are refused",           test_sca04_control_chars_refused },
    { "SCA-05", "too small a buffer, and NULL arguments",   test_sca05_full_and_null },
};

int main(void)
{
    return RUN_TESTS(tests);
}
