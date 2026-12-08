#ifndef SMS_CONFIG_H
#define SMS_CONFIG_H

#include <stddef.h>
#include "ipc.h"

/* The SMS settings: who to text, and the Twilio account to text from.
 *
 * They live in a small KEY=value file outside the repo. On the Pi that is
 * /etc/green-thumb/sms.conf (root only, mode 0600), which systemd hands to
 * the service as the credential "sms" (LoadCredential): the service reads
 * it from $CREDENTIALS_DIRECTORY/sms. plant_notify -c PATH reads another
 * file instead (for trying things out). The file:
 *
 *   # Twilio account (console.twilio.com)
 *   TWILIO_ACCOUNT_SID=AC0123456789abcdef0123456789abcdef
 *   TWILIO_AUTH_TOKEN=...
 *   TWILIO_FROM=+15550001111      the Twilio number texts come from
 *   NOTIFY_TO=+15552223333        your phone
 *   TWILIO_API_BASE=https://...   optional, default https://api.twilio.com
 *
 * Blank lines and lines starting with # are ignored; spaces around the key
 * and value, a Windows line end, and one pair of quotes around the value
 * are allowed. An unknown or repeated key is an error (it is most likely a
 * typo). Phone numbers are E.164: + then 8 to 15 digits. A value may only
 * hold visible ASCII, no spaces, quotes or backslashes.
 *
 * The token is a password. Nothing here ever puts a value into a problem
 * message, and gt_sms_mask_phone keeps numbers out of the log. */

#define GT_SMS_VALUE_MAX    128u    /* bytes per value, NUL included */
#define GT_SMS_PROBLEM_MAX  96u     /* bytes of a problem message, NUL included */
#define GT_SMS_FILE_MAX     4096u   /* a bigger file is refused */
#define GT_SMS_DEFAULT_API  "https://api.twilio.com"
#define GT_SMS_CREDENTIAL   "sms"   /* the file's name in $CREDENTIALS_DIRECTORY */

typedef struct {
    char account_sid[GT_SMS_VALUE_MAX];   /* "AC" + 32 hex digits */
    char auth_token[GT_SMS_VALUE_MAX];
    char from[GT_SMS_VALUE_MAX];          /* E.164 */
    char to[GT_SMS_VALUE_MAX];            /* E.164 */
    char api_base[GT_SMS_VALUE_MAX];      /* https://..., no trailing / */
} gt_sms_config;

/* Parse `len` bytes of file text (needn't end in a NUL).
 *   GT_OK         *config filled in
 *   GT_ERR_INVAL  a bad file, or a NULL argument; *config untouched, and
 *                 problem (if not NULL, problem_size bytes) says what and
 *                 on which line, never with a value in it */
gt_status gt_sms_config_parse(const char *text, size_t len, gt_sms_config *config,
                              char *problem, size_t problem_size);

/* Read and parse the file at `path`.
 *   GT_OK         loaded
 *   GT_ERR_IO     it can't be opened or read (missing: errno ENOENT)
 *   GT_ERR_INVAL  parse refused it, or it is over GT_SMS_FILE_MAX bytes
 * *config is untouched unless GT_OK. */
gt_status gt_sms_config_load(const char *path, gt_sms_config *config, char *problem,
                             size_t problem_size);

/* Which file to read: cli_path if not NULL, else credentials_dir +
 * "/" GT_SMS_CREDENTIAL if credentials_dir is set and not empty.
 *   GT_OK         out holds the path
 *   GT_ERR_INVAL  neither is given (or NULL out / out_size 0)
 *   GT_ERR_FULL   the path doesn't fit out_size (out holds "") */
gt_status gt_sms_config_path(const char *cli_path, const char *credentials_dir, char *out,
                             size_t out_size);

/* A phone number for the log: "***" and its last 4 digits ("***" if it has
 * 4 characters or fewer). out is always NUL-terminated if out_size > 0. */
void gt_sms_mask_phone(const char *phone, char *out, size_t out_size);

#endif
