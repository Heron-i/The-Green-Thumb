/* Unit tests for reading the SMS settings file (src/notify/sms_config.c).
 *
 * Purpose: "configurable recipient phone number" and "credentials stored
 * outside the repository". The file is written by hand on the Pi, so a
 * typo must be caught at startup with a message that says which line, and
 * the auth token must never end up in that message or in the log. The
 * rules (sms_config.h): KEY=value lines, comments, blank lines, spaces,
 * CRLF and one pair of quotes allowed; four keys required, API base
 * optional (https only); unknown or repeated keys refused; E.164 phone
 * numbers; a failed parse changes nothing; phone numbers masked for logs.
 * Run under make test / asan / memcheck. Implements SCF-01 through SCF-08. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "ipc.h"
#include "sms_config.h"

#define SID   "AC0123456789abcdef0123456789abcdef"
#define TOKEN "f00dfeedf00dfeedf00dfeedf00dfeed"
#define FROM  "+15550001111"
#define TO    "+15552223333"

#define GOOD_FILE \
    "TWILIO_ACCOUNT_SID=" SID "\n" \
    "TWILIO_AUTH_TOKEN=" TOKEN "\n" \
    "TWILIO_FROM=" FROM "\n" \
    "NOTIFY_TO=" TO "\n"

/* Parse `text` into a config pre-marked with "unchanged" in account_sid;
 * the problem text goes into `problem` (GT_SMS_PROBLEM_MAX bytes). */
static gt_status parse(const char *text, gt_sms_config *config, char *problem)
{
    memset(config, 0, sizeof *config);
    strcpy(config->account_sid, "unchanged");
    problem[0] = '\0';
    return gt_sms_config_parse(text, strlen(text), config, problem, GT_SMS_PROBLEM_MAX);
}

/* ---- SCF-01: a plain good file ----
 * All four values read back, the API base defaults to Twilio's. */
static void test_scf01_good_file(void)
{
    gt_sms_config config;
    char problem[GT_SMS_PROBLEM_MAX];

    CHECK_EQ(parse(GOOD_FILE, &config, problem), GT_OK);
    CHECK(strcmp(config.account_sid, SID) == 0);
    CHECK(strcmp(config.auth_token, TOKEN) == 0);
    CHECK(strcmp(config.from, FROM) == 0);
    CHECK(strcmp(config.to, TO) == 0);
    CHECK(strcmp(config.api_base, GT_SMS_DEFAULT_API) == 0);
}

/* ---- SCF-02: comments, spaces, CRLF, quotes, API base ----
 * A file written by hand on Windows: CRLF ends, a comment, blank lines,
 * spaces around keys and values, quoted values (" and '), no final line
 * end, and an API base whose trailing / is dropped. */
static void test_scf02_hand_written_file(void)
{
    gt_sms_config config;
    char problem[GT_SMS_PROBLEM_MAX];
    const char *text =
        "# Green Thumb SMS\r\n"
        "\r\n"
        "  TWILIO_ACCOUNT_SID = \"" SID "\"\r\n"
        "TWILIO_AUTH_TOKEN='" TOKEN "'\r\n"
        "   \r\n"
        "TWILIO_FROM=" FROM "   \r\n"
        "TWILIO_API_BASE=https://10.255.255.1:8443/\r\n"
        "NOTIFY_TO=" TO;

    CHECK_EQ(parse(text, &config, problem), GT_OK);
    CHECK(strcmp(config.account_sid, SID) == 0);
    CHECK(strcmp(config.auth_token, TOKEN) == 0);
    CHECK(strcmp(config.from, FROM) == 0);
    CHECK(strcmp(config.to, TO) == 0);
    CHECK(strcmp(config.api_base, "https://10.255.255.1:8443") == 0);
}

/* ---- SCF-03: a missing key names the key ----
 * Each required key left out in turn: GT_ERR_INVAL, the problem names
 * that key, and the config keeps its "unchanged" mark. */
static void test_scf03_missing_key(void)
{
    const char *keys[] = { "TWILIO_ACCOUNT_SID", "TWILIO_AUTH_TOKEN", "TWILIO_FROM", "NOTIFY_TO" };
    const char *lines[] = { "TWILIO_ACCOUNT_SID=" SID "\n", "TWILIO_AUTH_TOKEN=" TOKEN "\n",
                            "TWILIO_FROM=" FROM "\n", "NOTIFY_TO=" TO "\n" };
    gt_sms_config config;
    char problem[GT_SMS_PROBLEM_MAX];

    /* Invariant: leaving out any key below left_out was refused, naming it. */
    for (size_t left_out = 0; left_out < 4u; left_out++) {
        char text[512] = "";
        /* Invariant: text holds the lines below line_index except left_out. */
        for (size_t line_index = 0; line_index < 4u; line_index++) {
            if (line_index != left_out) {
                strcat(text, lines[line_index]);
            }
        }
        CHECK_EQ(parse(text, &config, problem), GT_ERR_INVAL);
        CHECK(strstr(problem, keys[left_out]) != NULL);
        CHECK(strcmp(config.account_sid, "unchanged") == 0);
    }
}

/* ---- SCF-04: bad values are refused, the token never shown ----
 * A SID that isn't AC + 32 hex digits; phone numbers without +, too short,
 * too long or with a letter; a token with a space or a backslash; an API
 * base that isn't https://. Each GT_ERR_INVAL; no problem text holds the
 * token. */
static void test_scf04_bad_values(void)
{
    const char *bad_files[] = {
        "TWILIO_ACCOUNT_SID=AB0123456789abcdef0123456789abcdef\nTWILIO_AUTH_TOKEN=" TOKEN
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=" TO "\n",
        "TWILIO_ACCOUNT_SID=AC0123456789abcdef0123456789abcde\nTWILIO_AUTH_TOKEN=" TOKEN
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=" TO "\n",
        "TWILIO_ACCOUNT_SID=AC0123456789abcdef0123456789abcdeg\nTWILIO_AUTH_TOKEN=" TOKEN
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=" TO "\n",
        "TWILIO_ACCOUNT_SID=" SID "\nTWILIO_AUTH_TOKEN=" TOKEN
            "\nTWILIO_FROM=15550001111\nNOTIFY_TO=" TO "\n",
        "TWILIO_ACCOUNT_SID=" SID "\nTWILIO_AUTH_TOKEN=" TOKEN
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=+1234567\n",
        "TWILIO_ACCOUNT_SID=" SID "\nTWILIO_AUTH_TOKEN=" TOKEN
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=+1234567890123456\n",
        "TWILIO_ACCOUNT_SID=" SID "\nTWILIO_AUTH_TOKEN=" TOKEN
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=+1555222333x\n",
        "TWILIO_ACCOUNT_SID=" SID "\nTWILIO_AUTH_TOKEN=" TOKEN " extra"
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=" TO "\n",
        "TWILIO_ACCOUNT_SID=" SID "\nTWILIO_AUTH_TOKEN=" TOKEN "\\"
            "\nTWILIO_FROM=" FROM "\nNOTIFY_TO=" TO "\n",
        GOOD_FILE "TWILIO_API_BASE=http://api.twilio.com\n",
    };
    gt_sms_config config;
    char problem[GT_SMS_PROBLEM_MAX];

    /* Invariant: every bad file below file_index was refused without the token. */
    for (size_t file_index = 0; file_index < sizeof bad_files / sizeof bad_files[0];
         file_index++) {
        CHECK_EQ(parse(bad_files[file_index], &config, problem), GT_ERR_INVAL);
        CHECK(problem[0] != '\0');
        CHECK(strstr(problem, TOKEN) == NULL);
        CHECK(strcmp(config.account_sid, "unchanged") == 0);
    }
}

/* ---- SCF-05: unknown keys, repeats and junk lines name the line ----
 * "NOTIFY_T0" (a zero) on line 5, NOTIFY_TO twice (line 5), a line with no
 * '=' (line 2): GT_ERR_INVAL, the problem says "line N". */
static void test_scf05_bad_lines(void)
{
    gt_sms_config config;
    char problem[GT_SMS_PROBLEM_MAX];

    CHECK_EQ(parse(GOOD_FILE "NOTIFY_T0=" TO "\n", &config, problem), GT_ERR_INVAL);
    CHECK(strstr(problem, "line 5") != NULL);
    CHECK_EQ(parse(GOOD_FILE "NOTIFY_TO=" TO "\n", &config, problem), GT_ERR_INVAL);
    CHECK(strstr(problem, "line 5") != NULL);
    CHECK_EQ(parse("TWILIO_ACCOUNT_SID=" SID "\n" TOKEN "\n", &config, problem), GT_ERR_INVAL);
    CHECK(strstr(problem, "line 2") != NULL);
    CHECK(strstr(problem, TOKEN) == NULL);
    CHECK_EQ(parse("", &config, problem), GT_ERR_INVAL);

    CHECK_EQ(gt_sms_config_parse(NULL, 0, &config, problem, sizeof problem), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_config_parse(GOOD_FILE, strlen(GOOD_FILE), NULL, problem, sizeof problem),
             GT_ERR_INVAL);
    CHECK_EQ(gt_sms_config_parse(GOOD_FILE, strlen(GOOD_FILE), &config, NULL, 0), GT_OK);
}

/* ---- SCF-06: which file: -c, then the systemd credential ---- */
static void test_scf06_config_path(void)
{
    char path[64];

    CHECK_EQ(gt_sms_config_path("/home/pi/sms.conf", "/run/credentials/green-thumb.service",
                                path, sizeof path), GT_OK);
    CHECK(strcmp(path, "/home/pi/sms.conf") == 0);
    CHECK_EQ(gt_sms_config_path(NULL, "/run/credentials/green-thumb.service", path, sizeof path),
             GT_OK);
    CHECK(strcmp(path, "/run/credentials/green-thumb.service/sms") == 0);
    CHECK_EQ(gt_sms_config_path(NULL, NULL, path, sizeof path), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_config_path(NULL, "", path, sizeof path), GT_ERR_INVAL);
    CHECK_EQ(gt_sms_config_path(NULL, "/run/credentials/green-thumb.service", path, 20u),
             GT_ERR_FULL);
    CHECK(path[0] == '\0');
    CHECK_EQ(gt_sms_config_path("/x", NULL, NULL, 10u), GT_ERR_INVAL);
}

/* ---- SCF-07: phone numbers are masked for the log ---- */
static void test_scf07_mask_phone(void)
{
    char masked[16];

    gt_sms_mask_phone(TO, masked, sizeof masked);
    CHECK(strcmp(masked, "***3333") == 0);
    gt_sms_mask_phone("+123", masked, sizeof masked);
    CHECK(strcmp(masked, "***") == 0);
    gt_sms_mask_phone(NULL, masked, sizeof masked);
    CHECK(strcmp(masked, "***") == 0);
    gt_sms_mask_phone(TO, masked, 4u);
    CHECK(strcmp(masked, "***") == 0);
}

/* Write `text` to a new temp file; its path goes into path_out (24 bytes). */
static int temp_file(const char *text, size_t len, char *path_out)
{
    strcpy(path_out, "/tmp/sms_conf_XXXXXX");
    int fd = mkstemp(path_out);   /* makes the file and fills in the X's */
    if (fd < 0) {
        return 0;
    }
    int ok = write(fd, text, len) == (ssize_t)len;
    close(fd);
    return ok;
}

/* ---- SCF-08: loading a real file ----
 * A good file loads. A missing one is GT_ERR_IO. A file over 4 KiB (a
 * good file padded with comments) is GT_ERR_INVAL. */
static void test_scf08_load_file(void)
{
    gt_sms_config config;
    char problem[GT_SMS_PROBLEM_MAX];
    char path[24];

    CHECK(temp_file(GOOD_FILE, strlen(GOOD_FILE), path));
    CHECK_EQ(gt_sms_config_load(path, &config, problem, sizeof problem), GT_OK);
    CHECK(strcmp(config.to, TO) == 0);
    unlink(path);
    CHECK_EQ(gt_sms_config_load(path, &config, problem, sizeof problem), GT_ERR_IO);

    static char big[GT_SMS_FILE_MAX + 64u];
    memset(big, '#', sizeof big);
    memcpy(big, GOOD_FILE, strlen(GOOD_FILE));
    CHECK(temp_file(big, sizeof big, path));
    CHECK_EQ(gt_sms_config_load(path, &config, problem, sizeof problem), GT_ERR_INVAL);
    unlink(path);
    CHECK_EQ(gt_sms_config_load(NULL, &config, problem, sizeof problem), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    { "SCF-01", "a plain good file",                        test_scf01_good_file },
    { "SCF-02", "comments, spaces, CRLF, quotes, API base", test_scf02_hand_written_file },
    { "SCF-03", "a missing key names the key",              test_scf03_missing_key },
    { "SCF-04", "bad values refused, token never shown",    test_scf04_bad_values },
    { "SCF-05", "unknown, repeated, junk lines: line N",    test_scf05_bad_lines },
    { "SCF-06", "which file: -c, then systemd credential",  test_scf06_config_path },
    { "SCF-07", "phone numbers masked for the log",         test_scf07_mask_phone },
    { "SCF-08", "loading a real file",                      test_scf08_load_file },
};

int main(void)
{
    return RUN_TESTS(tests);
}
