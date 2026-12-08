/* curl's options for one Twilio text, and what its answer means (see
 * sms_curl.h).
 *
 * Purpose: keep the secrets off the command line (they go to curl on its
 * standard input) and keep a message body from ever adding a curl option
 * of its own. Pure string work: no processes, no files. */
#include "sms_curl.h"

#include <stdio.h>
#include <string.h>

/* Appends text to a fixed buffer; once anything didn't fit, `full` stays
 * set and nothing more is written. */
typedef struct {
    char  *out;
    size_t size;
    size_t len;
    int    full;
} text_buffer;

static void append(text_buffer *buffer, const char *text)
{
    size_t text_len = strlen(text);
    if (buffer->full || text_len >= buffer->size - buffer->len) {
        buffer->full = 1;
        return;
    }
    memcpy(&buffer->out[buffer->len], text, text_len + 1u);
    buffer->len += text_len;
}

/* Append `value` with " and \ escaped by a backslash. */
static void append_escaped(text_buffer *buffer, const char *value)
{
    /* Invariant: value[0..char_index-1] are appended, escaped. */
    for (size_t char_index = 0; value[char_index] != '\0'; char_index++) {
        char piece[3] = { value[char_index], '\0', '\0' };
        if (value[char_index] == '"' || value[char_index] == '\\') {
            piece[0] = '\\';
            piece[1] = value[char_index];
        }
        append(buffer, piece);
    }
}

/* name = "prefix<value>" and a line end. */
static void append_option(text_buffer *buffer, const char *name, const char *prefix,
                          const char *value)
{
    append(buffer, name);
    append(buffer, " = \"");
    append_escaped(buffer, prefix);
    append_escaped(buffer, value);
    append(buffer, "\"\n");
}

/* 1 if `text` has no control character (below space, or DEL). */
static int no_control_chars(const char *text)
{
    /* Invariant: text[0..char_index-1] have no control characters. */
    for (size_t char_index = 0; text[char_index] != '\0'; char_index++) {
        unsigned char code = (unsigned char)text[char_index];
        if (code < 0x20u || code == 0x7fu) {
            return 0;
        }
    }
    return 1;
}

gt_status gt_sms_curl_config(const gt_sms_config *config, const char *body, char *out,
                             size_t out_size, size_t *len_out)
{
    if (config == NULL || body == NULL || out == NULL || out_size == 0) {
        return GT_ERR_INVAL;
    }
    out[0] = '\0';
    const char *values[] = { config->account_sid, config->auth_token, config->from, config->to,
                             config->api_base, body };
    /* Invariant: values below value_index have no control characters. */
    for (size_t value_index = 0; value_index < sizeof values / sizeof values[0]; value_index++) {
        if (!no_control_chars(values[value_index])) {
            return GT_ERR_INVAL;
        }
    }

    text_buffer buffer = { .out = out, .size = out_size };
    char url[3u * 128u];
    snprintf(url, sizeof url, "%s/2010-04-01/Accounts/%s/Messages.json", config->api_base,
             config->account_sid);
    append_option(&buffer, "url", "", url);
    char user[2u * 128u + 2u];
    snprintf(user, sizeof user, "%s:%s", config->account_sid, config->auth_token);
    append_option(&buffer, "user", "", user);
    append_option(&buffer, "data-urlencode", "To=", config->to);
    append_option(&buffer, "data-urlencode", "From=", config->from);
    append_option(&buffer, "data-urlencode", "Body=", body);
    append_option(&buffer, "proto", "", "=https");
    char limits[64];
    snprintf(limits, sizeof limits, "connect-timeout = %u\nmax-time = %u\n",
             GT_SMS_CONNECT_TIMEOUT_S, GT_SMS_MAX_TIME_S);
    append(&buffer, limits);
    append(&buffer, "silent\n");
    append_option(&buffer, "output", "", "/dev/null");
    append_option(&buffer, "write-out", "", "%{http_code}");

    if (buffer.full) {
        out[0] = '\0';
        return GT_ERR_FULL;
    }
    if (len_out != NULL) {
        *len_out = buffer.len;
    }
    return GT_OK;
}

char *const *gt_sms_curl_argv(void)
{
    static char curl_path[] = GT_SMS_CURL_PATH;
    static char config_flag[] = "-K";
    static char from_stdin[] = "-";
    static char *const argv[] = { curl_path, config_flag, from_stdin, NULL };
    return argv;
}

int gt_sms_parse_http_code(const char *text, size_t len)
{
    if (text == NULL || len < 3u) {
        return 0;
    }
    int code = 0;
    /* Invariant: code is the number made of text[0..digit_index-1]. */
    for (size_t digit_index = 0; digit_index < 3u; digit_index++) {
        if (text[digit_index] < '0' || text[digit_index] > '9') {
            return 0;
        }
        code = code * 10 + (text[digit_index] - '0');
    }
    /* Invariant: text[3..rest_index-1] are whitespace. */
    for (size_t rest_index = 3; rest_index < len; rest_index++) {
        char character = text[rest_index];
        if (character != ' ' && character != '\n' && character != '\r' && character != '\t') {
            return 0;
        }
    }
    return code;
}

gt_outbox_result gt_sms_classify(const gt_sms_outcome *outcome, const char **reason_out)
{
    const char *reason = "killed";
    gt_outbox_result result = GT_OUTBOX_RESULT_RETRY;
    if (outcome == NULL) {
        reason = "killed";
    } else if (outcome->timed_out) {
        reason = "timeout";
    } else if (!outcome->exited) {
        reason = "killed";
    } else if (outcome->exit_code != 0) {
        reason = "curl_exit";
    } else if (outcome->http_code == 0) {
        reason = "no_http_code";
    } else if (outcome->http_code >= 200 && outcome->http_code < 300) {
        reason = "sent";
        result = GT_OUTBOX_RESULT_SENT;
    } else {
        reason = "http";
        int code = outcome->http_code;
        if (code >= 400 && code < 500 && code != 429) {
            result = GT_OUTBOX_RESULT_PERMANENT;   /* Twilio refused this request */
        }
    }
    if (reason_out != NULL) {
        *reason_out = reason;
    }
    return result;
}
