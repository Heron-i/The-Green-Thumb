#ifndef SMS_CURL_H
#define SMS_CURL_H

#include <stddef.h>
#include "ipc.h"
#include "notify_outbox.h"
#include "sms_config.h"

/* One text through Twilio's REST API, sent by the curl program.
 *
 * plant_notify doesn't link an HTTP library: it runs `curl -K -` in a
 * child process (sms_spawn.h) and writes curl's options to its standard
 * input. So the auth token and the phone numbers are never on a command
 * line, where any user could read them in `ps`; only "curl -K -" is.
 *
 * The options (curl's config file format, one per line):
 *   url             <api_base>/2010-04-01/Accounts/<sid>/Messages.json
 *   user            <sid>:<token>           HTTP basic auth
 *   data-urlencode  To=, From=, Body=       a POST form, each value encoded
 *   proto           =https                  never anything but HTTPS
 *   connect-timeout 10, max-time 20         seconds; curl gives up after these
 *   silent, output /dev/null                Twilio's reply body is not needed
 *   write-out       %{http_code}            stdout gets only the status, e.g. 201
 * Values are in double quotes, with " and \ escaped by a backslash. A
 * value holding a control character (a line break could add an option of
 * its own) is refused.
 *
 * What happened is sorted into an outbox result by gt_sms_classify:
 *   2xx                        SENT (Twilio answers 201 Created)
 *   429, 5xx                   RETRY (busy or broken at Twilio's end)
 *   other 4xx                  PERMANENT (400 bad number, 401 bad
 *                              credentials, 403, 404 wrong account ...)
 *   killed for taking too long, any curl exit code but 0 (no network,
 *   DNS, TLS ...), no status at all, 1xx/3xx           RETRY
 * Pure: no processes, no files. */

#define GT_SMS_CURL_PATH        "/usr/bin/curl"
#define GT_SMS_CONFIG_TEXT_MAX  1024u   /* bytes of curl options, NUL included */
#define GT_SMS_CONNECT_TIMEOUT_S 10u
#define GT_SMS_MAX_TIME_S        20u

/* How the curl child ended (sms_spawn.h fills this in). */
typedef struct {
    int timed_out;      /* 1: it was killed for running too long */
    int exited;         /* 1: it exited normally (exit_code is valid) */
    int exit_code;      /* curl's exit code; 0 = the request completed */
    int http_code;      /* the HTTP status it printed; 0 = none */
} gt_sms_outcome;

/* Write curl's options for sending `body` to config->to into out.
 *   GT_OK         out holds the text; *len_out (if not NULL) its length
 *   GT_ERR_FULL   it doesn't fit out_size (out holds "")
 *   GT_ERR_INVAL  a NULL argument, out_size 0, or a control character in
 *                 body or a config value */
gt_status gt_sms_curl_config(const gt_sms_config *config, const char *body, char *out,
                             size_t out_size, size_t *len_out);

/* The command line: { GT_SMS_CURL_PATH, "-K", "-", NULL }. */
char *const *gt_sms_curl_argv(void);

/* The HTTP status in curl's output: exactly three digits, then only
 * whitespace. 0 for anything else, and for "000" (curl's "no answer"). */
int gt_sms_parse_http_code(const char *text, size_t len);

/* Sort an outcome into SENT / PERMANENT / RETRY (see above). *reason_out
 * (if not NULL) gets a short name for the log: "sent", "http", "timeout",
 * "killed", "curl_exit" or "no_http_code". NULL outcome is RETRY. */
gt_outbox_result gt_sms_classify(const gt_sms_outcome *outcome, const char **reason_out);

#endif
