/* Reading the SMS settings file (see sms_config.h).
 *
 * Purpose: turn the hand-written KEY=value file into a checked
 * gt_sms_config, or say clearly which line or key is wrong without ever
 * echoing a value (the auth token is a password). Parsing is pure; only
 * gt_sms_config_load touches the file. */
#include "sms_config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The keys, in the order gt_sms_config holds them. */
enum { KEY_SID = 0, KEY_TOKEN, KEY_FROM, KEY_TO, KEY_API_BASE, KEY_COUNT };
static const char *const key_names[KEY_COUNT] = {
    "TWILIO_ACCOUNT_SID", "TWILIO_AUTH_TOKEN", "TWILIO_FROM", "NOTIFY_TO", "TWILIO_API_BASE",
};

/* Write a problem message, if the caller wants one. */
static void say(char *problem, size_t problem_size, const char *what, const char *key,
                size_t line_number)
{
    if (problem == NULL || problem_size == 0) {
        return;
    }
    if (line_number > 0) {
        snprintf(problem, problem_size, "line %zu: %s", line_number, what);
    } else {
        snprintf(problem, problem_size, "%s: %s", key, what);
    }
}

static int is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\r';
}

/* Visible ASCII but no quote or backslash: all any value needs. */
static int value_char_ok(char character)
{
    return character > ' ' && character < 0x7f && character != '"' && character != '\''
           && character != '\\';
}

static int is_hex(char character)
{
    return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f')
           || (character >= 'A' && character <= 'F');
}

/* "AC" then exactly 32 hex digits. */
static int sid_ok(const char *sid)
{
    if (strlen(sid) != 34u || sid[0] != 'A' || sid[1] != 'C') {
        return 0;
    }
    /* Invariant: sid[2..char_index-1] are hex digits. */
    for (size_t char_index = 2; char_index < 34u; char_index++) {
        if (!is_hex(sid[char_index])) {
            return 0;
        }
    }
    return 1;
}

/* E.164: + then 8 to 15 digits. */
static int phone_ok(const char *phone)
{
    size_t len = strlen(phone);
    if (len < 9u || len > 16u || phone[0] != '+') {
        return 0;
    }
    /* Invariant: phone[1..char_index-1] are digits. */
    for (size_t char_index = 1; char_index < len; char_index++) {
        if (phone[char_index] < '0' || phone[char_index] > '9') {
            return 0;
        }
    }
    return 1;
}

/* Check every value once all lines are read; 1 if all are good. */
static int config_ok(gt_sms_config *config, const int *seen, char *problem, size_t problem_size)
{
    /* Invariant: required keys below key_index were all given. */
    for (int key_index = KEY_SID; key_index <= KEY_TO; key_index++) {
        if (!seen[key_index]) {
            say(problem, problem_size, "missing", key_names[key_index], 0);
            return 0;
        }
    }
    if (!sid_ok(config->account_sid)) {
        say(problem, problem_size, "must be AC and 32 hex digits", key_names[KEY_SID], 0);
        return 0;
    }
    if (!phone_ok(config->from)) {
        say(problem, problem_size, "must be + and 8 to 15 digits", key_names[KEY_FROM], 0);
        return 0;
    }
    if (!phone_ok(config->to)) {
        say(problem, problem_size, "must be + and 8 to 15 digits", key_names[KEY_TO], 0);
        return 0;
    }
    if (!seen[KEY_API_BASE]) {
        strcpy(config->api_base, GT_SMS_DEFAULT_API);
    }
    size_t base_len = strlen(config->api_base);
    if (strncmp(config->api_base, "https://", 8u) != 0 || base_len <= 8u) {
        say(problem, problem_size, "must start with https://", key_names[KEY_API_BASE], 0);
        return 0;
    }
    /* Invariant: api_base[0..base_len-1] is the base so far. */
    while (base_len > 8u && config->api_base[base_len - 1u] == '/') {
        config->api_base[--base_len] = '\0';
    }
    return 1;
}

/* Handle one line (start..end, no line end). 1 if it is fine. */
static int parse_line(const char *start, const char *end, size_t line_number,
                      gt_sms_config *config, int *seen, char *problem, size_t problem_size)
{
    /* Invariant: [start, end) is the line minus the blanks skipped so far. */
    while (start < end && is_space(*start)) {
        start++;
    }
    while (end > start && is_space(end[-1])) {
        end--;
    }
    if (start == end || *start == '#') {
        return 1;   /* blank or a comment */
    }
    const char *equals = memchr(start, '=', (size_t)(end - start));
    if (equals == NULL) {
        say(problem, problem_size, "expected KEY=value", NULL, line_number);
        return 0;
    }
    const char *key_end = equals;
    while (key_end > start && is_space(key_end[-1])) {
        key_end--;
    }
    const char *value = equals + 1;
    while (value < end && is_space(*value)) {
        value++;
    }
    size_t value_len = (size_t)(end - value);
    if (value_len >= 2u && (*value == '"' || *value == '\'') && end[-1] == *value) {
        value++;   /* one pair of matching quotes */
        value_len -= 2u;
    }

    size_t key_len = (size_t)(key_end - start);
    int key_index = -1;
    /* Invariant: none of key_names[0..candidate-1] matches the key. */
    for (int candidate = 0; candidate < KEY_COUNT && key_index < 0; candidate++) {
        if (strlen(key_names[candidate]) == key_len
            && memcmp(key_names[candidate], start, key_len) == 0) {
            key_index = candidate;
        }
    }
    if (key_index < 0) {
        say(problem, problem_size, "unknown key", NULL, line_number);
        return 0;
    }
    if (seen[key_index]) {
        say(problem, problem_size, "key given twice", NULL, line_number);
        return 0;
    }
    if (value_len == 0 || value_len >= GT_SMS_VALUE_MAX) {
        say(problem, problem_size, "value empty or too long", NULL, line_number);
        return 0;
    }
    /* Invariant: value[0..char_index-1] are allowed characters. */
    for (size_t char_index = 0; char_index < value_len; char_index++) {
        if (!value_char_ok(value[char_index])) {
            say(problem, problem_size, "value has a space, quote, backslash or control "
                "character", NULL, line_number);
            return 0;
        }
    }
    char *fields[KEY_COUNT] = { config->account_sid, config->auth_token, config->from,
                                config->to, config->api_base };
    memcpy(fields[key_index], value, value_len);
    fields[key_index][value_len] = '\0';
    seen[key_index] = 1;
    return 1;
}

gt_status gt_sms_config_parse(const char *text, size_t len, gt_sms_config *config,
                              char *problem, size_t problem_size)
{
    if (problem != NULL && problem_size > 0) {
        problem[0] = '\0';
    }
    if (text == NULL || config == NULL) {
        say(problem, problem_size, "no text", "config", 0);
        return GT_ERR_INVAL;
    }
    gt_sms_config parsed;
    memset(&parsed, 0, sizeof parsed);
    int seen[KEY_COUNT] = { 0 };
    const char *line_start = text;
    const char *text_end = text + len;
    size_t line_number = 1;
    /* Invariant: every line before line_start parsed fine; line_number is line_start's. */
    while (line_start < text_end) {
        const char *line_end = memchr(line_start, '\n', (size_t)(text_end - line_start));
        if (line_end == NULL) {
            line_end = text_end;
        }
        if (!parse_line(line_start, line_end, line_number, &parsed, seen, problem,
                        problem_size)) {
            return GT_ERR_INVAL;
        }
        line_start = line_end + 1;
        line_number++;
    }
    if (!config_ok(&parsed, seen, problem, problem_size)) {
        return GT_ERR_INVAL;
    }
    *config = parsed;
    return GT_OK;
}

gt_status gt_sms_config_load(const char *path, gt_sms_config *config, char *problem,
                             size_t problem_size)
{
    if (path == NULL || config == NULL) {
        say(problem, problem_size, "no path", "config", 0);
        return GT_ERR_INVAL;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        say(problem, problem_size, errno == ENOENT ? "file not found" : "can't open file",
            "config", 0);
        return GT_ERR_IO;
    }
    char text[GT_SMS_FILE_MAX + 1u];   /* one byte more, so a too-big file shows */
    size_t total = 0;
    ssize_t got = 0;   /* ssize_t: a byte count, or -1 on error */
    /* Invariant: text[0..total-1] hold the start of the file. */
    do {
        got = read(fd, &text[total], sizeof text - total);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0) {
            close(fd);
            say(problem, problem_size, "can't read file", "config", 0);
            return GT_ERR_IO;
        }
        total += (size_t)got;
    } while (got != 0 && total < sizeof text);
    close(fd);
    if (total > GT_SMS_FILE_MAX) {
        say(problem, problem_size, "file over 4096 bytes", "config", 0);
        return GT_ERR_INVAL;
    }
    return gt_sms_config_parse(text, total, config, problem, problem_size);
}

gt_status gt_sms_config_path(const char *cli_path, const char *credentials_dir, char *out,
                             size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return GT_ERR_INVAL;
    }
    out[0] = '\0';
    int written;
    if (cli_path != NULL) {
        written = snprintf(out, out_size, "%s", cli_path);
    } else if (credentials_dir != NULL && credentials_dir[0] != '\0') {
        written = snprintf(out, out_size, "%s/%s", credentials_dir, GT_SMS_CREDENTIAL);
    } else {
        return GT_ERR_INVAL;
    }
    if (written < 0 || (size_t)written >= out_size) {
        out[0] = '\0';
        return GT_ERR_FULL;
    }
    return GT_OK;
}

void gt_sms_mask_phone(const char *phone, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return;
    }
    size_t len = phone == NULL ? 0 : strlen(phone);
    if (len <= 4u) {
        snprintf(out, out_size, "***");
        return;
    }
    if (snprintf(out, out_size, "***%s", &phone[len - 4u]) >= (int)out_size) {
        snprintf(out, out_size, "***");   /* never half a number */
    }
}
